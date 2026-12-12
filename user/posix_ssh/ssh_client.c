#include "user/posix_ssh/ssh_proto.h"
#include "user/posix_ssh/ssh_sftp.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

static volatile sig_atomic_t ssh_cli_stop;

static void ssh_cli_on_sig(int sig)
{
    (void)sig;
    ssh_cli_stop = 1;
}

static bool cli_parse_u32(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

static bool write_all_std(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

static __attribute__((noinline)) int connect_tcp(
    const char *host,
    uint16_t port,
    int family
)
{
    struct addrinfo hints, *res = NULL;
    char port_s[16];

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    (void)snprintf(port_s, sizeof(port_s), "%u", (unsigned)port);
    if (getaddrinfo(host, port_s, &hints, &res) != 0 || res == NULL) {
        return -1;
    }
    int sock = -1;

    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6) continue;
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);

        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            sock = fd;
            break;
        }
        (void)close(fd);
    }
    freeaddrinfo(res);
    return sock;
}

static __attribute__((noinline)) bool check_known_hosts(
    const char *kh_path,
    const char *host,
    uint16_t port,
    const uint8_t server_pk[32],
    int strict_mode,
    bool quiet
)
{
    if (kh_path == NULL || strcmp(kh_path, "/dev/null") == 0) {
        return strict_mode != SSH_STRICT_YES;
    }
    char *scratch = (char *)malloc(512U);

    if (scratch == NULL) {
        return false;
    }
    char host_key[192];

    if (port == 22U) {
        (void)snprintf(host_key, sizeof(host_key), "%s", host);
    } else {
        (void)snprintf(host_key, sizeof(host_key), "[%s]:%u", host, (unsigned)port);
    }

    FILE *fp = fopen(kh_path, "r");
    bool matched = false;
    bool mismatched = false;

    if (fp != NULL) {
        while (fgets(scratch, 512, fp) != NULL) {
            char *p = scratch;

            while (*p == ' ' || *p == '\t') ++p;
            if (*p == '\0' || *p == '#' || *p == '\n') continue;
            char *sp = p;

            while (*sp != '\0' && *sp != ' ' && *sp != '\t') ++sp;
            if (*sp == '\0') continue;
            *sp = '\0';
            if (strcmp(p, host_key) != 0) continue;
            uint8_t cand[32];

            if (ssh_parse_openssh_pubkey_line(sp + 1, cand, NULL, 0U)) {
                if (ssh_ct_eq(cand, server_pk, 32U)) {
                    matched = true;
                } else {
                    mismatched = true;
                }
            }
        }
        (void)fclose(fp);
    }
    if (matched) {
        free(scratch);
        return true;
    }
    if (mismatched) {
        (void)fprintf(
            stderr,
            "ssh: REMOTE HOST IDENTIFICATION HAS CHANGED for %s! Connection aborted.\n",
            host_key
        );
        free(scratch);
        return false;
    }
    if (strict_mode == SSH_STRICT_YES) {
        char fprint[64];

        ssh_ed25519_fingerprint(server_pk, fprint);
        (void)fprintf(
            stderr,
            "ssh: host key verification failed for %s (%s)\n",
            host_key, fprint
        );
        free(scratch);
        return false;
    }
    if (strict_mode == SSH_STRICT_ACCEPT_NEW) {
        const char *sl = strrchr(kh_path, '/');

        if (sl != NULL && sl > kh_path && (size_t)(sl - kh_path) < 400U) {
            size_t dl = (size_t)(sl - kh_path);

            memcpy(scratch, kh_path, dl);
            scratch[dl] = '\0';
            (void)mkdir(scratch, 0700);
        }
        int fd = open(kh_path, O_WRONLY | O_CREAT | O_APPEND, 0600);

        if (fd >= 0) {
            uint8_t blob[SSH_ED25519_PUBBLOB_LEN];
            char b64[128];

            ssh_ed25519_encode_pubblob(server_pk, blob);
            (void)ssh_b64_encode(blob, sizeof(blob), b64, sizeof(b64), true);
            int n = snprintf(scratch, 512U, "%s ssh-ed25519 %s\n", host_key, b64);

            if (n > 0) (void)write_all_std(fd, (const uint8_t *)scratch, (size_t)n);
            (void)close(fd);
            if (!quiet) {
                (void)fprintf(stderr, "Warning: Permanently added '%s' (ED25519) to known hosts.\n", host_key);
            }
        }
    }
    free(scratch);
    return true;
}

static __attribute__((noinline)) bool read_password_prompt(
    const char *user,
    const char *host,
    char *out,
    size_t out_cap
)
{
    int pfd = STDIN_FILENO;
    struct termios saved;
    bool noecho = false;
    struct sigaction old_int, old_term, old_hup;
    bool sig_i = false, sig_t = false, sig_h = false;

    ssh_cli_stop = 0;
    if (isatty(pfd) && tcgetattr(pfd, &saved) == 0) {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = ssh_cli_on_sig;
        (void)sigemptyset(&sa.sa_mask);
        sig_i = sigaction(SIGINT, &sa, &old_int) == 0;
        sig_t = sigaction(SIGTERM, &sa, &old_term) == 0;
        sig_h = sigaction(SIGHUP, &sa, &old_hup) == 0;
        struct termios t = saved;

        t.c_lflag &= (tcflag_t)~ECHO;
        if (tcsetattr(pfd, TCSANOW, &t) == 0) {
            noecho = true;
        }
    }
    if (isatty(pfd)) {
        (void)fprintf(stderr, "%s@%s's password: ", user, host);
        (void)fflush(stderr);
    }
    size_t pos = 0U;
    bool got_any = false;

    while (!ssh_cli_stop && pos + 1U < out_cap) {
        char ch = 0;
        ssize_t r = read(pfd, &ch, 1U);

        if (r < 0) {
            if (errno == EINTR) {
                if (ssh_cli_stop) break;
                continue;
            }
            break;
        }
        if (r == 0) break;
        got_any = true;
        if (ch == '\n') break;
        if (ch != '\r') {
            out[pos++] = ch;
        }
    }
    out[pos] = '\0';
    if (noecho) {
        (void)tcsetattr(pfd, TCSANOW, &saved);
        (void)fprintf(stderr, "\n");
    }
    if (sig_i) (void)sigaction(SIGINT, &old_int, NULL);
    if (sig_t) (void)sigaction(SIGTERM, &old_term, NULL);
    if (sig_h) (void)sigaction(SIGHUP, &old_hup, NULL);
    if (ssh_cli_stop) {
        ssh_zero_mem(out, out_cap);
        return false;
    }
    return got_any;
}

static bool recv_userauth_reply(struct ssh_conn *c, size_t *rlen_out, int timeout_ms)
{
    for (int i = 0; i < 8; ++i) {
        if (!ssh_conn_recv_packet(c, rlen_out, timeout_ms) || *rlen_out < 1U) {
            return false;
        }
        if (c->pkt_buf[0] == SSH_MSG_USERAUTH_BANNER) {
            continue;
        }
        return true;
    }
    return false;
}

static __attribute__((noinline)) bool client_authenticate(
    struct ssh_conn *c,
    const char *user,
    const char *host,
    const char *keyfile,
    bool allow_password,
    bool batch_mode,
    int timeout_ms
)
{
    uint8_t sreq[32];
    struct ssh_buf b;

    ssh_wbuf_init(&b, sreq, sizeof(sreq));
    ssh_put_u8(&b, SSH_MSG_SERVICE_REQUEST);
    ssh_put_cstr(&b, "ssh-userauth");
    if (b.err || !ssh_conn_send_packet(c, sreq, b.len, timeout_ms)) {
        return false;
    }
    size_t rlen = 0U;

    if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen < 1U || c->pkt_buf[0] != SSH_MSG_SERVICE_ACCEPT) {
        return false;
    }

    /* 1. Try Ed25519 publickey if identity file exists */
    if (keyfile != NULL && keyfile[0] != '\0') {
        uint8_t pk[32], sk[64];

        if (ssh_load_openssh_privkey(keyfile, pk, sk, NULL, 0U, true)) {
            uint8_t pubblob[SSH_ED25519_PUBBLOB_LEN];
            uint8_t *buf = (uint8_t *)malloc(512U);
            uint8_t *sdata = (uint8_t *)malloc(512U);

            if (buf != NULL && sdata != NULL) {
                ssh_ed25519_encode_pubblob(pk, pubblob);
                ssh_wbuf_init(&b, buf, 512U);
                ssh_put_u8(&b, SSH_MSG_USERAUTH_REQUEST);
                ssh_put_cstr(&b, user);
                ssh_put_cstr(&b, "ssh-connection");
                ssh_put_cstr(&b, "publickey");
                ssh_put_bool(&b, false);
                ssh_put_cstr(&b, "ssh-ed25519");
                ssh_put_str(&b, pubblob, sizeof(pubblob));
                if (!b.err && ssh_conn_send_packet(c, buf, b.len, timeout_ms)
                    && recv_userauth_reply(c, &rlen, timeout_ms)) {
                    if (c->pkt_buf[0] == SSH_MSG_USERAUTH_PK_OK) {
                        size_t sdlen = 0U;
                        uint8_t sig[64];
                        uint8_t sigblob[96];
                        struct ssh_buf sb;

                        if (ssh_build_pubkey_auth_sigdata(c->session_id, user, pk, sdata, 512U, &sdlen)
                            && ssh_ed25519_sign(sig, sdata, sdlen, sk)) {
                            ssh_wbuf_init(&sb, sigblob, sizeof(sigblob));
                            ssh_put_cstr(&sb, "ssh-ed25519");
                            ssh_put_str(&sb, sig, 64U);

                            ssh_wbuf_init(&b, buf, 512U);
                            ssh_put_u8(&b, SSH_MSG_USERAUTH_REQUEST);
                            ssh_put_cstr(&b, user);
                            ssh_put_cstr(&b, "ssh-connection");
                            ssh_put_cstr(&b, "publickey");
                            ssh_put_bool(&b, true);
                            ssh_put_cstr(&b, "ssh-ed25519");
                            ssh_put_str(&b, pubblob, sizeof(pubblob));
                            ssh_put_str(&b, sigblob, sb.len);
                            if (!b.err && ssh_conn_send_packet(c, buf, b.len, timeout_ms)
                                && recv_userauth_reply(c, &rlen, timeout_ms)
                                && c->pkt_buf[0] == SSH_MSG_USERAUTH_SUCCESS) {
                                ssh_zero_mem(sk, sizeof(sk));
                                ssh_zero_mem(sdata, 512U);
                                free(buf);
                                free(sdata);
                                return true;
                            }
                        }
                    }
                }
            }
            ssh_zero_mem(sk, sizeof(sk));
            if (sdata != NULL) ssh_zero_mem(sdata, 512U);
            free(buf);
            free(sdata);
        }
    }

    /* 2. Password authentication fallback */
    if (!allow_password || batch_mode) {
        return false;
    }
    char *pass = (char *)calloc(1U, 128U);
    uint8_t *pbuf = (uint8_t *)malloc(320U);

    if (pass == NULL || pbuf == NULL) {
        free(pass); free(pbuf);
        return false;
    }
    bool pw_ok = false;

    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!read_password_prompt(user, host, pass, 128U)) {
            break;
        }
        ssh_wbuf_init(&b, pbuf, 320U);
        ssh_put_u8(&b, SSH_MSG_USERAUTH_REQUEST);
        ssh_put_cstr(&b, user);
        ssh_put_cstr(&b, "ssh-connection");
        ssh_put_cstr(&b, "password");
        ssh_put_bool(&b, false);
        ssh_put_cstr(&b, pass);
        ssh_zero_mem(pass, 128U);
        if (b.err || !ssh_conn_send_packet(c, pbuf, b.len, timeout_ms)) {
            break;
        }
        ssh_zero_mem(pbuf, 320U);
        if (!recv_userauth_reply(c, &rlen, timeout_ms)) {
            break;
        }
        if (c->pkt_buf[0] == SSH_MSG_USERAUTH_SUCCESS) {
            pw_ok = true;
            break;
        }
        if (c->pkt_buf[0] != SSH_MSG_USERAUTH_FAILURE) {
            break;
        }
    }
    ssh_zero_mem(pass, 128U);
    ssh_zero_mem(pbuf, 320U);
    free(pass);
    free(pbuf);
    return pw_ok;
}

static void consume_local_window(
    struct ssh_conn *c,
    uint32_t peer_chan,
    uint32_t *local_win,
    size_t dl,
    uint8_t *out_pkt
)
{
    if (*local_win >= (uint32_t)dl) *local_win -= (uint32_t)dl;
    else *local_win = 0U;
    if (*local_win < SSH_CHAN_WINDOW_INIT / 2U) {
        uint32_t add = SSH_CHAN_WINDOW_INIT - *local_win;
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, out_pkt, 16U);
        ssh_put_u8(&wb, SSH_MSG_CHANNEL_WINDOW_ADJUST);
        ssh_put_u32(&wb, peer_chan);
        ssh_put_u32(&wb, add);
        if (ssh_conn_send_packet(c, out_pkt, wb.len, 2000)) {
            *local_win += add;
        }
    }
}

static __attribute__((noinline)) int run_client_session(
    struct ssh_conn *c,
    const char *remote_cmd,
    bool want_pty,
    int timeout_ms
)
{
    uint8_t *out_pkt = (uint8_t *)malloc(SSH_CHAN_MAX_PACKET + 64U);
    uint8_t *in_buf = (uint8_t *)malloc(4096U);

    if (out_pkt == NULL || in_buf == NULL) {
        free(out_pkt); free(in_buf);
        return 255;
    }

    /* Open "session" channel */
    struct ssh_buf b;

    ssh_wbuf_init(&b, out_pkt, 64U);
    ssh_put_u8(&b, SSH_MSG_CHANNEL_OPEN);
    ssh_put_cstr(&b, "session");
    ssh_put_u32(&b, 0U);
    ssh_put_u32(&b, SSH_CHAN_WINDOW_INIT);
    ssh_put_u32(&b, SSH_CHAN_MAX_PACKET);
    if (b.err || !ssh_conn_send_packet(c, out_pkt, b.len, timeout_ms)) {
        free(out_pkt); free(in_buf);
        return 255;
    }

    size_t rlen = 0U;
    uint32_t peer_chan = 0U, peer_win = 0U, peer_max = 0U, local_win = SSH_CHAN_WINDOW_INIT;
    bool opened = false;

    while (!opened) {
        if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen < 1U) {
            free(out_pkt); free(in_buf);
            return 255;
        }
        if (c->pkt_buf[0] == SSH_MSG_GLOBAL_REQUEST) {
            struct ssh_buf gr;
            char gn[64];
            bool wr = false;

            ssh_rbuf_init(&gr, c->pkt_buf + 1U, rlen - 1U);
            if (ssh_get_cstr_copy(&gr, gn, sizeof(gn)) && ssh_get_bool(&gr, &wr) && wr) {
                uint8_t rf = SSH_MSG_REQUEST_FAILURE;

                (void)ssh_conn_send_packet(c, &rf, 1U, timeout_ms);
            }
            continue;
        }
        if (c->pkt_buf[0] != SSH_MSG_CHANNEL_OPEN_CONFIRMATION) {
            free(out_pkt); free(in_buf);
            return 255;
        }
        struct ssh_buf rb;
        uint32_t rcpt = 0U;

        ssh_rbuf_init(&rb, c->pkt_buf + 1U, rlen - 1U);
        if (!ssh_get_u32(&rb, &rcpt) || !ssh_get_u32(&rb, &peer_chan)
            || !ssh_get_u32(&rb, &peer_win) || !ssh_get_u32(&rb, &peer_max)) {
            free(out_pkt); free(in_buf);
            return 255;
        }
        opened = true;
    }

    if (want_pty) {
        const char *term = getenv("TERM");
        struct winsize ws;

        memset(&ws, 0, sizeof(ws));
        if (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0U || ws.ws_row == 0U) {
            ws.ws_col = 80;
            ws.ws_row = 24;
        }
        ssh_wbuf_init(&b, out_pkt, 256U);
        ssh_put_u8(&b, SSH_MSG_CHANNEL_REQUEST);
        ssh_put_u32(&b, peer_chan);
        ssh_put_cstr(&b, "pty-req");
        ssh_put_bool(&b, true);
        ssh_put_cstr(&b, (term != NULL && term[0] != '\0') ? term : "vt100");
        ssh_put_u32(&b, (uint32_t)ws.ws_col);
        ssh_put_u32(&b, (uint32_t)ws.ws_row);
        ssh_put_u32(&b, 0U);
        ssh_put_u32(&b, 0U);
        ssh_put_str(&b, (const uint8_t *)"\0", 1U);
        if (b.err || !ssh_conn_send_packet(c, out_pkt, b.len, timeout_ms)) {
            free(out_pkt); free(in_buf);
            return 255;
        }
        if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen < 1U || c->pkt_buf[0] != SSH_MSG_CHANNEL_SUCCESS) {
            free(out_pkt); free(in_buf);
            return 255;
        }
    }

    ssh_wbuf_init(&b, out_pkt, SSH_CHAN_MAX_PACKET);
    ssh_put_u8(&b, SSH_MSG_CHANNEL_REQUEST);
    ssh_put_u32(&b, peer_chan);
    if (remote_cmd != NULL) {
        ssh_put_cstr(&b, "exec");
        ssh_put_bool(&b, true);
        ssh_put_cstr(&b, remote_cmd);
    } else {
        ssh_put_cstr(&b, "shell");
        ssh_put_bool(&b, true);
    }
    if (b.err || !ssh_conn_send_packet(c, out_pkt, b.len, timeout_ms)) {
        free(out_pkt); free(in_buf);
        return 255;
    }

    /* Put local TTY into raw mode if PTY interactive session */
    struct termios saved_tio;
    bool raw_tty = false;
    struct sigaction old_int, old_term, old_hup;
    bool sig_i = false, sig_t = false, sig_h = false;

    ssh_cli_stop = 0;
    if (want_pty && isatty(STDIN_FILENO)) {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = ssh_cli_on_sig;
        (void)sigemptyset(&sa.sa_mask);
        sig_i = sigaction(SIGINT, &sa, &old_int) == 0;
        sig_t = sigaction(SIGTERM, &sa, &old_term) == 0;
        sig_h = sigaction(SIGHUP, &sa, &old_hup) == 0;
        if (tcgetattr(STDIN_FILENO, &saved_tio) == 0) {
            struct termios raw = saved_tio;

            raw.c_iflag &= (tcflag_t)~(ICRNL | IXON);
            raw.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG);
            raw.c_cc[VMIN] = 1;
            raw.c_cc[VTIME] = 0;
            if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
                raw_tty = true;
            }
        }
    }

    int exit_status = 255;
    bool got_exit_status = false;
    bool stdin_open = true;
    bool sent_close = false;

    while (!ssh_cli_stop) {
        struct pollfd pfds[2];
        nfds_t nfds = 0U;
        int idx_net = (int)nfds;

        pfds[nfds++] = (struct pollfd){.fd = c->fd, .events = POLLIN, .revents = 0};
        int idx_in = -1;

        if (stdin_open && peer_win > 0U) {
            idx_in = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
        }
        int pr = poll(pfds, nfds, 200);

        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (idx_in >= 0 && peer_win > 0U && (pfds[idx_in].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            size_t want = 4096U;

            if (want > peer_win) want = peer_win;
            ssize_t n = read(STDIN_FILENO, in_buf, want);

            if (n > 0) {
                size_t lim = peer_max > 32U ? (peer_max - 32U) : 1024U;

                if (lim > SSH_CHAN_MAX_PACKET - 32U) lim = SSH_CHAN_MAX_PACKET - 32U;
                size_t off = 0U;
                bool send_ok = true;

                while (off < (size_t)n) {
                    size_t chunk = (size_t)n - off;

                    if (chunk > lim) chunk = lim;
                    ssh_wbuf_init(&b, out_pkt, SSH_CHAN_MAX_PACKET + 64U);
                    ssh_put_u8(&b, SSH_MSG_CHANNEL_DATA);
                    ssh_put_u32(&b, peer_chan);
                    ssh_put_str(&b, in_buf + off, chunk);
                    if (b.err || !ssh_conn_send_packet(c, out_pkt, b.len, timeout_ms)) {
                        send_ok = false;
                        break;
                    }
                    if (peer_win >= (uint32_t)chunk) peer_win -= (uint32_t)chunk;
                    else peer_win = 0U;
                    off += chunk;
                }
                if (!send_ok) break;
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                stdin_open = false;
                ssh_wbuf_init(&b, out_pkt, 16U);
                ssh_put_u8(&b, SSH_MSG_CHANNEL_EOF);
                ssh_put_u32(&b, peer_chan);
                (void)ssh_conn_send_packet(c, out_pkt, b.len, 2000);
            }
        }
        if (idx_net >= 0 && (pfds[idx_net].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen < 1U) {
                break;
            }
            uint8_t mt = c->pkt_buf[0];
            struct ssh_buf rb;

            ssh_rbuf_init(&rb, c->pkt_buf + 1U, rlen - 1U);
            if (mt == SSH_MSG_CHANNEL_SUCCESS) {
                continue;
            } else if (mt == SSH_MSG_CHANNEL_FAILURE) {
                exit_status = 255;
                break;
            } else if (mt == SSH_MSG_CHANNEL_WINDOW_ADJUST) {
                uint32_t rcpt = 0U, adj = 0U;

                if (ssh_get_u32(&rb, &rcpt) && ssh_get_u32(&rb, &adj) && rcpt == 0U) {
                    if (adj > UINT32_MAX - peer_win) peer_win = UINT32_MAX;
                    else peer_win += adj;
                }
            } else if (mt == SSH_MSG_CHANNEL_DATA) {
                uint32_t rcpt = 0U;
                const uint8_t *dp = NULL;
                size_t dl = 0U;

                if (ssh_get_u32(&rb, &rcpt) && ssh_get_str(&rb, &dp, &dl) && rcpt == 0U) {
                    if (dl > 0U) (void)write_all_std(STDOUT_FILENO, dp, dl);
                    consume_local_window(c, peer_chan, &local_win, dl, out_pkt);
                }
            } else if (mt == SSH_MSG_CHANNEL_EXTENDED_DATA) {
                uint32_t rcpt = 0U, dtype = 0U;
                const uint8_t *dp = NULL;
                size_t dl = 0U;

                if (ssh_get_u32(&rb, &rcpt) && ssh_get_u32(&rb, &dtype) && ssh_get_str(&rb, &dp, &dl) && rcpt == 0U) {
                    if (dl > 0U) (void)write_all_std(STDERR_FILENO, dp, dl);
                    consume_local_window(c, peer_chan, &local_win, dl, out_pkt);
                }
            } else if (mt == SSH_MSG_CHANNEL_REQUEST) {
                uint32_t rcpt = 0U;
                char rt[32];
                bool wr = false;

                if (ssh_get_u32(&rb, &rcpt) && ssh_get_cstr_copy(&rb, rt, sizeof(rt))
                    && ssh_get_bool(&rb, &wr) && rcpt == 0U) {
                    if (strcmp(rt, "exit-status") == 0) {
                        uint32_t code = 0U;

                        if (ssh_get_u32(&rb, &code)) {
                            exit_status = (int)(code & 0xffU);
                            got_exit_status = true;
                        }
                    }
                    if (wr) {
                        ssh_wbuf_init(&b, out_pkt, 16U);
                        ssh_put_u8(&b, SSH_MSG_CHANNEL_FAILURE);
                        ssh_put_u32(&b, peer_chan);
                        (void)ssh_conn_send_packet(c, out_pkt, b.len, 2000);
                    }
                }
            } else if (mt == SSH_MSG_CHANNEL_CLOSE) {
                uint32_t rcpt = 0U;

                if (!ssh_get_u32(&rb, &rcpt) || rcpt != 0U) {
                    continue;
                }
                if (!got_exit_status) {
                    exit_status = 0;
                }
                if (!sent_close) {
                    sent_close = true;
                    ssh_wbuf_init(&b, out_pkt, 16U);
                    ssh_put_u8(&b, SSH_MSG_CHANNEL_CLOSE);
                    ssh_put_u32(&b, peer_chan);
                    (void)ssh_conn_send_packet(c, out_pkt, b.len, 2000);
                }
                break;
            }
        }
    }

    if (raw_tty) {
        (void)tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio);
    }
    if (sig_i) (void)sigaction(SIGINT, &old_int, NULL);
    if (sig_t) (void)sigaction(SIGTERM, &old_term, NULL);
    if (sig_h) (void)sigaction(SIGHUP, &old_hup, NULL);
    free(out_pkt);
    free(in_buf);
    return exit_status;
}

void ssh_client_opts_init(struct ssh_client_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->port = 22U;
    o->timeout_s = 20U;
    o->family = AF_UNSPEC;
    o->strict_mode = SSH_STRICT_ACCEPT_NEW;
    o->allow_password = true;
}

bool ssh_client_parse_opt_o(const char *prog, const char *opt, struct ssh_client_opts *o)
{
    if (strncmp(opt, "StrictHostKeyChecking=", 22U) == 0) {
        const char *v = opt + 22U;

        if (strcmp(v, "no") == 0) o->strict_mode = SSH_STRICT_NO;
        else if (strcmp(v, "yes") == 0) o->strict_mode = SSH_STRICT_YES;
        else if (strcmp(v, "accept-new") == 0) o->strict_mode = SSH_STRICT_ACCEPT_NEW;
        else {
            (void)fprintf(stderr, "%s: bad StrictHostKeyChecking value '%s'\n", prog, v);
            return false;
        }
    } else if (strncmp(opt, "UserKnownHostsFile=", 19U) == 0) {
        o->kh_path = opt + 19U;
    } else if (strncmp(opt, "BatchMode=", 10U) == 0) {
        const char *v = opt + 10U;

        if (strcmp(v, "yes") == 0) o->batch_mode = true;
        else if (strcmp(v, "no") == 0) o->batch_mode = false;
        else {
            (void)fprintf(stderr, "%s: bad BatchMode value '%s'\n", prog, v);
            return false;
        }
    } else if (strncmp(opt, "PasswordAuthentication=", 23U) == 0) {
        const char *v = opt + 23U;

        if (strcmp(v, "yes") == 0) o->allow_password = true;
        else if (strcmp(v, "no") == 0) o->allow_password = false;
        else {
            (void)fprintf(stderr, "%s: bad PasswordAuthentication value '%s'\n", prog, v);
            return false;
        }
    } else if (strncmp(opt, "ConnectTimeout=", 15U) == 0) {
        if (!cli_parse_u32(opt + 15U, &o->timeout_s) || o->timeout_s == 0U || o->timeout_s > 600U) {
            (void)fprintf(stderr, "%s: invalid ConnectTimeout\n", prog);
            return false;
        }
    } else {
        (void)fprintf(stderr, "%s: unsupported -o option '%s'\n", prog, opt);
        return false;
    }
    return true;
}

bool ssh_client_connect_and_auth(
    const char *prog,
    const struct ssh_client_opts *o,
    const char *user_host,
    struct ssh_conn **conn_out,
    int *sock_out
)
{
    char user_buf[64], host_buf[160];
    const char *at = strchr(user_host, '@');

    if (at != NULL) {
        size_t ul = (size_t)(at - user_host);

        if (ul == 0U || ul >= sizeof(user_buf)) {
            (void)fprintf(stderr, "%s: invalid username\n", prog);
            return false;
        }
        memcpy(user_buf, user_host, ul);
        user_buf[ul] = '\0';
        (void)snprintf(host_buf, sizeof(host_buf), "%s", at + 1);
    } else {
        (void)snprintf(host_buf, sizeof(host_buf), "%s", user_host);
        if (o->opt_user != NULL && o->opt_user[0] != '\0') {
            (void)snprintf(user_buf, sizeof(user_buf), "%s", o->opt_user);
        } else {
            const char *eu = getenv("USER");

            if (eu != NULL && eu[0] != '\0') {
                (void)snprintf(user_buf, sizeof(user_buf), "%s", eu);
            } else {
                struct passwd *pw = getpwuid(getuid());

                (void)snprintf(user_buf, sizeof(user_buf), "%s",
                    (pw != NULL && pw->pw_name != NULL) ? pw->pw_name : "root");
            }
        }
    }
    if (host_buf[0] == '\0') {
        (void)fprintf(stderr, "%s: empty hostname\n", prog);
        return false;
    }

    const char *home = getenv("HOME");

    if (home == NULL || home[0] == '\0') {
        struct passwd *pw = getpwuid(getuid());

        home = (pw != NULL && pw->pw_dir != NULL && pw->pw_dir[0] != '\0') ? pw->pw_dir : "/";
    }
    const char *hprefix = (strcmp(home, "/") == 0) ? "" : home;
    char *def_paths = (char *)malloc(512U);

    if (def_paths == NULL) return false;
    const char *keyfile = o->keyfile;
    const char *kh_path = o->kh_path;

    if (keyfile == NULL) {
        (void)snprintf(def_paths, 256U, "%s/.ssh/id_ed25519", hprefix);
        keyfile = def_paths;
    }
    if (kh_path == NULL) {
        (void)snprintf(def_paths + 256U, 256U, "%s/.ssh/known_hosts", hprefix);
        kh_path = def_paths + 256U;
    }

    int sock = connect_tcp(host_buf, (uint16_t)o->port, o->family);

    if (sock < 0) {
        free(def_paths);
        (void)fprintf(stderr, "%s: connect to %s port %u failed\n", prog, host_buf, (unsigned)o->port);
        return false;
    }

    struct ssh_conn *conn = (struct ssh_conn *)calloc(1U, sizeof(*conn));

    if (conn == NULL || !ssh_conn_init(conn, sock, false)) {
        free(conn);
        free(def_paths);
        (void)close(sock);
        return false;
    }
    int timeout_ms = (int)(o->timeout_s * 1000U);
    uint8_t server_pk[32];

    conn->stop_flag = &ssh_cli_stop;
    ssh_cli_stop = 0;

    if (o->verbose) (void)fprintf(stderr, "%s: connected to %s:%u\n", prog, host_buf, (unsigned)o->port);
    if (!ssh_conn_exchange_banners(conn, timeout_ms)
        || !ssh_conn_kex_client(conn, server_pk, timeout_ms)) {
        (void)fprintf(stderr, "%s: key exchange failed\n", prog);
        goto fail;
    }
    if (!check_known_hosts(kh_path, host_buf, (uint16_t)o->port, server_pk, o->strict_mode, o->quiet)) {
        ssh_conn_send_disconnect(conn, SSH_DISCONNECT_KEY_EXCHANGE_FAILED, "host key rejected");
        goto fail;
    }
    if (!client_authenticate(conn, user_buf, host_buf, keyfile, o->allow_password, o->batch_mode, timeout_ms)) {
        (void)fprintf(stderr, "%s: permission denied (%s@%s)\n", prog, user_buf, host_buf);
        goto fail;
    }
    free(def_paths);
    *conn_out = conn;
    *sock_out = sock;
    return true;

fail:
    ssh_conn_cleanup(conn);
    free(conn);
    (void)close(sock);
    free(def_paths);
    return false;
}

int ssh_cmd_ssh(int argc, char **argv)
{
    struct ssh_client_opts o;
    bool force_pty = false;
    bool disable_pty = false;
    int pos_idx = argc;

    ssh_client_opts_init(&o);
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            pos_idx = i + 1;
            break;
        }
        if (argv[i][0] != '-' || argv[i][1] == '\0') {
            pos_idx = i;
            break;
        }
        if (strcmp(argv[i], "-4") == 0) {
            o.family = AF_INET;
        } else if (strcmp(argv[i], "-6") == 0) {
            o.family = AF_INET6;
        } else if (strcmp(argv[i], "-t") == 0) {
            force_pty = true;
        } else if (strcmp(argv[i], "-T") == 0) {
            disable_pty = true;
        } else if (strcmp(argv[i], "-q") == 0) {
            o.quiet = true;
        } else if (strcmp(argv[i], "-v") == 0) {
            o.verbose = true;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            if (!cli_parse_u32(argv[++i], &o.port) || o.port == 0U || o.port > 65535U) {
                (void)fprintf(stderr, "ssh: invalid port\n");
                return 255;
            }
        } else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            o.opt_user = argv[++i];
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            o.keyfile = argv[++i];
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            if (!ssh_client_parse_opt_o("ssh", argv[++i], &o)) {
                return 255;
            }
        } else {
            (void)fprintf(
                stderr,
                "usage: ssh [-46tTqv] [-p port] [-l user] [-i keyfile] [-o Opt=Val] [user@]host [command...]\n"
            );
            return 255;
        }
    }
    if (pos_idx >= argc) {
        (void)fprintf(stderr, "usage: ssh [-46tTqv] [-p port] [-l user] [-i keyfile] [-o Opt=Val] [user@]host [command...]\n");
        return 255;
    }

    const char *dest = argv[pos_idx++];
    char *remote_cmd = NULL;

    if (pos_idx < argc) {
        size_t total = 0U;

        for (int i = pos_idx; i < argc; ++i) {
            total += strlen(argv[i]) + 1U;
        }
        remote_cmd = (char *)malloc(total + 1U);
        if (remote_cmd == NULL) {
            return 255;
        }
        size_t p = 0U;

        for (int i = pos_idx; i < argc; ++i) {
            if (i > pos_idx) remote_cmd[p++] = ' ';
            size_t l = strlen(argv[i]);

            memcpy(remote_cmd + p, argv[i], l);
            p += l;
        }
        remote_cmd[p] = '\0';
    }

    struct sigaction old_pipe, ign_pipe;
    bool pipe_saved = false;

    memset(&ign_pipe, 0, sizeof(ign_pipe));
    ign_pipe.sa_handler = SIG_IGN;
    (void)sigemptyset(&ign_pipe.sa_mask);
    pipe_saved = (sigaction(SIGPIPE, &ign_pipe, &old_pipe) == 0);

    struct ssh_conn *conn = NULL;
    int sock = -1;
    int rc = 255;

    if (ssh_client_connect_and_auth("ssh", &o, dest, &conn, &sock)) {
        bool want_pty = !disable_pty && (force_pty || (remote_cmd == NULL && isatty(STDIN_FILENO)));

        rc = run_client_session(conn, remote_cmd, want_pty, (int)(o.timeout_s * 1000U));
        if (o.verbose) (void)fprintf(stderr, "ssh: session exit=%d\n", rc);
        ssh_conn_cleanup(conn);
        free(conn);
        (void)close(sock);
    }

    if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
    free(remote_cmd);
    return rc;
}
