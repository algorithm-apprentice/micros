#include "user/posix_ssh/ssh_proto.h"
#include "user/posix_ssh/ssh_sftp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__has_include)
#if __has_include(<crypt.h>)
#include <crypt.h>
#endif
#endif

enum {
    SSHD_MAX_WORKERS = 8,
    SSHD_DEFAULT_WORKERS = 4,
    SSHD_AUTH_MAX_TRIES = 5,
    SSHD_AUTH_MAX_REQS = 20,
    SSHD_MAX_GROUPS = 16,
    SSHD_HANDSHAKE_TIMEOUT_MS = 20000,
};

static volatile sig_atomic_t sshd_stop_flag;
static volatile sig_atomic_t sshd_chld_flag;

static void sshd_on_term(int sig)
{
    (void)sig;
    sshd_stop_flag = 1;
}

static void sshd_on_chld(int sig)
{
    (void)sig;
    sshd_chld_flag = 1;
}

struct sshd_acct {
    char name[64];
    char home[192];
    char shell[128];
    uid_t uid;
    gid_t gid;
};

struct sshd_cfg {
    const char *auth_dir;
    const char *auth_keys_override;
    uint8_t host_pk[32];
    uint8_t host_sk[64];
    bool quiet;
};

struct sshd_worker {
    struct ssh_conn conn;
    struct sshd_acct acct;
    const char *auth_dir;
    char locked_user[64];
    gid_t groups[SSHD_MAX_GROUPS];
    size_t ngroups;
    bool authed;
    bool chan_open;
    uint32_t local_chan;
    uint32_t peer_chan;
    uint32_t local_win;
    uint32_t peer_win;
    uint32_t peer_max_pkt;
    bool want_pty;
    uint32_t pty_cols;
    uint32_t pty_rows;
    char term_name[64];
    int pty_master;
    int child_in_fd;
    int child_out_fd;
    int child_err_fd;
    pid_t child_pid;
    bool child_exited;
    int child_exit_code;
    bool sent_eof;
    bool sent_close;
    bool client_eof;
    uint8_t *in_q;
    size_t in_q_off;
    size_t in_q_len;
    uint8_t pkt_out[SSH_CHAN_MAX_PACKET + 64];
    uint8_t io_tmp[4096];
};

static bool parse_u32_str(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

static __attribute__((noinline)) bool lookup_passwd(
    const char *auth_dir,
    const char *username,
    struct sshd_acct *out
)
{
    if (username == NULL || username[0] == '\0' || strchr(username, ':') != NULL) {
        return false;
    }
    char path[192];

    (void)snprintf(path, sizeof(path), "%s/passwd", auth_dir);
    FILE *fp = fopen(path, "r");

    if (fp == NULL) {
        return false;
    }
    char line[256];
    bool found = false;

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) {
            line[--l] = '\0';
        }
        char *f[7];
        size_t nf = 0U;
        char *p = line;

        while (nf < 7U) {
            f[nf++] = p;
            char *col = strchr(p, ':');

            if (col == NULL) break;
            *col = '\0';
            p = col + 1;
        }
        if (nf == 7U && strcmp(f[0], username) == 0) {
            uint32_t uid = 0U, gid = 0U;

            if (parse_u32_str(f[2], &uid) && parse_u32_str(f[3], &gid)) {
                memset(out, 0, sizeof(*out));
                (void)snprintf(out->name, sizeof(out->name), "%s", f[0]);
                out->uid = (uid_t)uid;
                out->gid = (gid_t)gid;
                (void)snprintf(out->home, sizeof(out->home), "%s", f[5][0] != '\0' ? f[5] : "/");
                (void)snprintf(out->shell, sizeof(out->shell), "%s", f[6][0] != '\0' ? f[6] : "/bin/sh");
                found = true;
            }
            break;
        }
    }
    (void)fclose(fp);
    return found;
}

static __attribute__((noinline)) bool lookup_shadow_hash(
    const char *auth_dir,
    const char *username,
    char *hash_out,
    size_t hash_cap
)
{
    char path[192];

    (void)snprintf(path, sizeof(path), "%s/shadow", auth_dir);
    FILE *fp = fopen(path, "r");

    if (fp == NULL) {
        return false;
    }
    char line[256];
    bool found = false;

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) {
            line[--l] = '\0';
        }
        char *c1 = strchr(line, ':');

        if (c1 == NULL) continue;
        *c1 = '\0';
        if (strcmp(line, username) != 0) continue;
        char *hp = c1 + 1;
        char *c2 = strchr(hp, ':');

        if (c2 != NULL) *c2 = '\0';
        (void)snprintf(hash_out, hash_cap, "%s", hp);
        found = true;
        break;
    }
    ssh_zero_mem(line, sizeof(line));
    (void)fclose(fp);
    return found;
}

static __attribute__((noinline)) bool account_is_locked(const char *auth_dir, const char *username)
{
    char hash[160];

    if (!lookup_shadow_hash(auth_dir, username, hash, sizeof(hash))) {
        return true;
    }
    bool locked = (hash[0] == '\0' || hash[0] == '!' || hash[0] == '*');

    ssh_zero_mem(hash, sizeof(hash));
    return locked;
}

static __attribute__((noinline)) size_t collect_user_groups(
    const char *auth_dir,
    const char *username,
    gid_t primary_gid,
    gid_t out[SSHD_MAX_GROUPS]
)
{
    size_t n = 0U;

    out[n++] = primary_gid;
    char path[192];

    (void)snprintf(path, sizeof(path), "%s/group", auth_dir);
    FILE *fp = fopen(path, "r");

    if (fp == NULL) {
        return n;
    }
    char line[256];

    while (n < SSHD_MAX_GROUPS && fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) {
            line[--l] = '\0';
        }
        char *f[4];
        size_t nf = 0U;
        char *p = line;

        while (nf < 4U) {
            f[nf++] = p;
            char *col = strchr(p, ':');

            if (col == NULL) break;
            *col = '\0';
            p = col + 1;
        }
        uint32_t gid_u = 0U;

        if (nf != 4U || !parse_u32_str(f[2], &gid_u)) continue;
        char *m = f[3];

        while (*m != '\0') {
            char *cm = strchr(m, ',');

            if (cm != NULL) *cm = '\0';
            if (strcmp(m, username) == 0) {
                gid_t g = (gid_t)gid_u;
                bool dup = false;

                for (size_t i = 0U; i < n; ++i) {
                    if (out[i] == g) { dup = true; break; }
                }
                if (!dup && n < SSHD_MAX_GROUPS) {
                    out[n++] = g;
                }
                break;
            }
            if (cm == NULL) break;
            m = cm + 1;
        }
    }
    (void)fclose(fp);
    return n;
}

static __attribute__((noinline)) bool verify_password(
    const char *auth_dir,
    const char *username,
    const char *password
)
{
    static const char k_dummy_hash[] =
        "$5$microsdummy00001$0000000000000000000000000000000000000000000";
    char hash[160];
    bool usable = lookup_shadow_hash(auth_dir, username, hash, sizeof(hash))
        && hash[0] != '\0' && hash[0] != '!' && hash[0] != '*';
    const char *target = usable ? hash : k_dummy_hash;
    char *got = crypt(password, target);
    bool ok = false;

    if (usable && got != NULL && got[0] != '\0' && got[0] != '*') {
        size_t hl = strlen(hash);
        size_t gl = strlen(got);

        if (hl > 0U && hl == gl) {
            ok = ssh_ct_eq((const uint8_t *)got, (const uint8_t *)hash, hl);
        }
    }
    ssh_zero_mem(hash, sizeof(hash));
    return ok;
}

static __attribute__((noinline)) bool verify_user_authorized_key(
    const struct sshd_cfg *cfg,
    const struct sshd_acct *acct,
    const uint8_t pk[32]
)
{
    if (cfg->auth_keys_override != NULL) {
        return ssh_authorized_keys_match(cfg->auth_keys_override, pk, acct->uid);
    }
    struct stat st;

    if (stat(acct->home, &st) != 0 || !S_ISDIR(st.st_mode)
        || (st.st_mode & 0022) != 0
        || (st.st_uid != acct->uid && st.st_uid != 0)) {
        return false;
    }
    const char *hp = (strcmp(acct->home, "/") == 0) ? "" : acct->home;
    char path[256];

    (void)snprintf(path, sizeof(path), "%s/.ssh", hp);
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)
        || (st.st_mode & 0022) != 0
        || (st.st_uid != acct->uid && st.st_uid != 0)) {
        return false;
    }
    (void)snprintf(path, sizeof(path), "%s/.ssh/authorized_keys", hp);
    return ssh_authorized_keys_match(path, pk, acct->uid);
}

static bool send_userauth_failure(struct ssh_conn *c)
{
    uint8_t buf[64];
    struct ssh_buf b;

    ssh_wbuf_init(&b, buf, sizeof(buf));
    ssh_put_u8(&b, SSH_MSG_USERAUTH_FAILURE);
    ssh_put_cstr(&b, "publickey,password");
    ssh_put_bool(&b, false);
    return !b.err && ssh_conn_send_packet(c, buf, b.len, SSHD_HANDSHAKE_TIMEOUT_MS);
}

static __attribute__((noinline)) bool run_userauth(
    struct sshd_worker *w,
    const struct sshd_cfg *cfg
)
{
    size_t rlen = 0U;

    if (!ssh_conn_recv_packet(&w->conn, &rlen, SSHD_HANDSHAKE_TIMEOUT_MS)
        || rlen < 5U || w->conn.pkt_buf[0] != SSH_MSG_SERVICE_REQUEST) {
        return false;
    }
    struct ssh_buf rb;
    char svc[32];

    ssh_rbuf_init(&rb, w->conn.pkt_buf + 1U, rlen - 1U);
    if (!ssh_get_cstr_copy(&rb, svc, sizeof(svc)) || strcmp(svc, "ssh-userauth") != 0) {
        ssh_conn_send_disconnect(&w->conn, SSH_DISCONNECT_PROTOCOL_ERROR, "unsupported service");
        return false;
    }
    uint8_t acc[32];
    struct ssh_buf wb;

    ssh_wbuf_init(&wb, acc, sizeof(acc));
    ssh_put_u8(&wb, SSH_MSG_SERVICE_ACCEPT);
    ssh_put_cstr(&wb, "ssh-userauth");
    if (wb.err || !ssh_conn_send_packet(&w->conn, acc, wb.len, SSHD_HANDSHAKE_TIMEOUT_MS)) {
        return false;
    }

    struct sshd_acct *cand = (struct sshd_acct *)calloc(1U, sizeof(*cand));

    if (cand == NULL) {
        return false;
    }
    int failures = 0;
    int reqs = 0;
    bool authed = false;

    w->locked_user[0] = '\0';
    while (failures < SSHD_AUTH_MAX_TRIES && reqs < SSHD_AUTH_MAX_REQS) {
        if (!ssh_conn_recv_packet(&w->conn, &rlen, SSHD_HANDSHAKE_TIMEOUT_MS) || rlen < 1U) {
            break;
        }
        ++reqs;
        if (w->conn.pkt_buf[0] != SSH_MSG_USERAUTH_REQUEST) {
            break;
        }
        char user[64], req_svc[32], method[32];

        ssh_rbuf_init(&rb, w->conn.pkt_buf + 1U, rlen - 1U);
        if (!ssh_get_cstr_copy(&rb, user, sizeof(user))
            || !ssh_get_cstr_copy(&rb, req_svc, sizeof(req_svc))
            || !ssh_get_cstr_copy(&rb, method, sizeof(method))) {
            break;
        }
        /* RFC 4252 Section 5: lock username to the first auth request on this connection. */
        if (w->locked_user[0] == '\0') {
            (void)snprintf(w->locked_user, sizeof(w->locked_user), "%s", user);
        } else if (strcmp(w->locked_user, user) != 0) {
            ssh_conn_send_disconnect(&w->conn, SSH_DISCONNECT_PROTOCOL_ERROR, "username changed");
            break;
        }
        if (strcmp(req_svc, "ssh-connection") != 0) {
            if (!send_userauth_failure(&w->conn)) break;
            ++failures;
            continue;
        }
        if (strcmp(method, "none") == 0) {
            if (!send_userauth_failure(&w->conn)) break;
            continue;
        }
        if (strcmp(method, "publickey") == 0) {
            bool has_sig = false;
            char alg[32];
            const uint8_t *pblob = NULL;
            size_t pblen = 0U;

            if (!ssh_get_bool(&rb, &has_sig)
                || !ssh_get_cstr_copy(&rb, alg, sizeof(alg))
                || !ssh_get_str(&rb, &pblob, &pblen)) {
                break;
            }
            uint8_t pk[32];
            bool key_ok = (strcmp(alg, "ssh-ed25519") == 0)
                && ssh_ed25519_decode_pubblob(pblob, pblen, pk)
                && lookup_passwd(cfg->auth_dir, user, cand)
                && !account_is_locked(cfg->auth_dir, user)
                && verify_user_authorized_key(cfg, cand, pk);

            if (!has_sig) {
                if (key_ok) {
                    struct ssh_buf okb;

                    ssh_wbuf_init(&okb, w->pkt_out, 128U);
                    ssh_put_u8(&okb, SSH_MSG_USERAUTH_PK_OK);
                    ssh_put_cstr(&okb, "ssh-ed25519");
                    ssh_put_str(&okb, pblob, pblen);
                    if (okb.err || !ssh_conn_send_packet(&w->conn, w->pkt_out, okb.len, SSHD_HANDSHAKE_TIMEOUT_MS)) {
                        break;
                    }
                    continue;
                }
                if (!send_userauth_failure(&w->conn)) break;
                continue;
            }

            const uint8_t *sigb = NULL;
            size_t sigblen = 0U;

            if (!ssh_get_str(&rb, &sigb, &sigblen)) {
                break;
            }
            bool sig_ok = false;

            if (key_ok) {
                struct ssh_buf sb;
                const uint8_t *salg = NULL, *sraw = NULL;
                size_t salgl = 0U, srawl = 0U;
                size_t sdlen = 0U;

                ssh_rbuf_init(&sb, sigb, sigblen);
                if (ssh_get_str(&sb, &salg, &salgl) && ssh_get_str(&sb, &sraw, &srawl)
                    && salgl == 11U && memcmp(salg, "ssh-ed25519", 11U) == 0 && srawl == 64U
                    && ssh_build_pubkey_auth_sigdata(w->conn.session_id, user, pk, w->io_tmp, sizeof(w->io_tmp), &sdlen)) {
                    sig_ok = ssh_ed25519_verify(sraw, w->io_tmp, sdlen, pk);
                }
            }
            if (sig_ok) {
                w->acct = *cand;
                w->authed = true;
                uint8_t okm = SSH_MSG_USERAUTH_SUCCESS;

                authed = ssh_conn_send_packet(&w->conn, &okm, 1U, SSHD_HANDSHAKE_TIMEOUT_MS);
                break;
            }
            ++failures;
            if (!send_userauth_failure(&w->conn)) break;
            continue;
        }
        if (strcmp(method, "password") == 0) {
            bool chg = false;
            char pass[128];

            if (!ssh_get_bool(&rb, &chg) || chg || !ssh_get_cstr_copy(&rb, pass, sizeof(pass))) {
                ssh_zero_mem(w->conn.pkt_buf, rlen);
                ssh_zero_mem(pass, sizeof(pass));
                ++failures;
                if (!send_userauth_failure(&w->conn)) break;
                continue;
            }
            /* Immediately wipe decrypted password from pkt_buf before crypt/fork. */
            ssh_zero_mem(w->conn.pkt_buf, rlen);
            bool have_acct = lookup_passwd(cfg->auth_dir, user, cand);
            bool pw_ok = verify_password(cfg->auth_dir, have_acct ? user : "", pass);
            bool ok = have_acct && pw_ok;

            ssh_zero_mem(pass, sizeof(pass));
            if (ok) {
                w->acct = *cand;
                w->authed = true;
                uint8_t okm = SSH_MSG_USERAUTH_SUCCESS;

                authed = ssh_conn_send_packet(&w->conn, &okm, 1U, SSHD_HANDSHAKE_TIMEOUT_MS);
                break;
            }
            ++failures;
            if (!send_userauth_failure(&w->conn)) break;
            continue;
        }
        ++failures;
        if (!send_userauth_failure(&w->conn)) break;
    }
    if (!authed && (failures >= SSHD_AUTH_MAX_TRIES || reqs >= SSHD_AUTH_MAX_REQS)) {
        ssh_conn_send_disconnect(&w->conn, SSH_DISCONNECT_NO_MORE_AUTH_METHODS, "too many authentication failures");
    }
    free(cand);
    return authed;
}

static bool send_chan_reply(struct sshd_worker *w, uint8_t msg_type)
{
    uint8_t buf[8];
    struct ssh_buf b;

    ssh_wbuf_init(&b, buf, sizeof(buf));
    ssh_put_u8(&b, msg_type);
    ssh_put_u32(&b, w->peer_chan);
    return ssh_conn_send_packet(&w->conn, buf, b.len, 5000);
}

static bool send_chan_data(struct sshd_worker *w, bool is_stderr, const uint8_t *data, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        size_t chunk = len - off;
        size_t lim = w->peer_max_pkt > 32U ? (w->peer_max_pkt - 32U) : 1024U;

        if (lim > SSH_CHAN_MAX_PACKET - 32U) lim = SSH_CHAN_MAX_PACKET - 32U;
        if (chunk > lim) chunk = lim;
        struct ssh_buf b;

        ssh_wbuf_init(&b, w->pkt_out, sizeof(w->pkt_out));
        ssh_put_u8(&b, is_stderr ? SSH_MSG_CHANNEL_EXTENDED_DATA : SSH_MSG_CHANNEL_DATA);
        ssh_put_u32(&b, w->peer_chan);
        if (is_stderr) {
            ssh_put_u32(&b, 1U); /* SSH_EXTENDED_DATA_STDERR */
        }
        ssh_put_str(&b, data + off, chunk);
        if (b.err || !ssh_conn_send_packet(&w->conn, w->pkt_out, b.len, 10000)) {
            return false;
        }
        if (w->peer_win >= (uint32_t)chunk) {
            w->peer_win -= (uint32_t)chunk;
        } else {
            w->peer_win = 0U;
        }
        off += chunk;
    }
    return true;
}

static bool send_chan_eof_exit_close(struct sshd_worker *w)
{
    if (!w->sent_eof) {
        w->sent_eof = true;
        if (!send_chan_reply(w, SSH_MSG_CHANNEL_EOF)) return false;
    }
    if (w->child_exited && !w->sent_close) {
        uint8_t buf[48];
        struct ssh_buf b;

        ssh_wbuf_init(&b, buf, sizeof(buf));
        ssh_put_u8(&b, SSH_MSG_CHANNEL_REQUEST);
        ssh_put_u32(&b, w->peer_chan);
        ssh_put_cstr(&b, "exit-status");
        ssh_put_bool(&b, false);
        ssh_put_u32(&b, (uint32_t)w->child_exit_code);
        (void)ssh_conn_send_packet(&w->conn, buf, b.len, 5000);

        w->sent_close = true;
        return send_chan_reply(w, SSH_MSG_CHANNEL_CLOSE);
    }
    return true;
}

static __attribute__((noinline)) bool spawn_session_child(
    struct sshd_worker *w,
    const char *exec_cmd, /* NULL for interactive shell or sftp */
    bool is_sftp
)
{
    int pty_m = -1;
    char slave_name[64];
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    int err_p[2] = {-1, -1};
    bool use_pty = w->want_pty && !is_sftp;

    slave_name[0] = '\0';
    if (use_pty) {
        pty_m = posix_openpt(O_RDWR | O_NOCTTY);
        if (pty_m < 0 || grantpt(pty_m) != 0 || unlockpt(pty_m) != 0) {
            if (pty_m >= 0) (void)close(pty_m);
            return false;
        }
        const char *sn = ptsname(pty_m);

        if (sn == NULL) {
            (void)close(pty_m);
            return false;
        }
        (void)snprintf(slave_name, sizeof(slave_name), "%s", sn);
        if (w->pty_rows > 0U && w->pty_cols > 0U) {
            struct winsize ws;

            memset(&ws, 0, sizeof(ws));
            ws.ws_row = (unsigned short)w->pty_rows;
            ws.ws_col = (unsigned short)w->pty_cols;
            (void)ioctl(pty_m, TIOCSWINSZ, &ws);
        }
    } else {
        if (pipe(in_p) != 0 || pipe(out_p) != 0 || pipe(err_p) != 0) {
            if (in_p[0] >= 0) { (void)close(in_p[0]); (void)close(in_p[1]); }
            if (out_p[0] >= 0) { (void)close(out_p[0]); (void)close(out_p[1]); }
            if (err_p[0] >= 0) { (void)close(err_p[0]); (void)close(err_p[1]); }
            return false;
        }
    }

    w->ngroups = collect_user_groups(w->auth_dir, w->acct.name, w->acct.gid, w->groups);
    pid_t pid = fork();

    if (pid < 0) {
        if (pty_m >= 0) (void)close(pty_m);
        if (in_p[0] >= 0) { (void)close(in_p[0]); (void)close(in_p[1]); }
        if (out_p[0] >= 0) { (void)close(out_p[0]); (void)close(out_p[1]); }
        if (err_p[0] >= 0) { (void)close(err_p[0]); (void)close(err_p[1]); }
        return false;
    }
    if (pid == 0) {
        /* Child: restore default signals, attach stdio, drop privilege, exec */
        struct sigaction dsa;

        memset(&dsa, 0, sizeof(dsa));
        dsa.sa_handler = SIG_DFL;
        (void)sigaction(SIGINT, &dsa, NULL);
        (void)sigaction(SIGTERM, &dsa, NULL);
        (void)sigaction(SIGPIPE, &dsa, NULL);
        (void)sigaction(SIGCHLD, &dsa, NULL);

        (void)close(w->conn.fd);
        /* Scrub and release all SSH transport keys, session_id, and packet buffers in child. */
        ssh_conn_cleanup(&w->conn);
        if (w->in_q != NULL) {
            ssh_zero_mem(w->in_q, SSH_CHAN_WINDOW_INIT);
            free(w->in_q);
            w->in_q = NULL;
        }
        if (use_pty) {
            (void)close(pty_m);
            (void)setsid();
            int sfd = open(slave_name, O_RDWR);

            if (sfd < 0) _exit(126);
            if (geteuid() == 0) {
                struct stat pst;

                if (fchown(sfd, w->acct.uid, w->acct.gid) != 0) {
                    _exit(126);
                }
                if (fstat(sfd, &pst) == 0 && (pst.st_mode & 0777) != 0620) {
                    if (fchmod(sfd, 0620) != 0) {
                        _exit(126);
                    }
                }
            }
            (void)ioctl(sfd, TIOCSCTTY, 0);
            (void)dup2(sfd, STDIN_FILENO);
            (void)dup2(sfd, STDOUT_FILENO);
            (void)dup2(sfd, STDERR_FILENO);
            if (sfd > STDERR_FILENO) (void)close(sfd);
        } else {
            (void)close(in_p[1]);
            (void)close(out_p[0]);
            (void)close(err_p[0]);
            (void)dup2(in_p[0], STDIN_FILENO);
            (void)dup2(out_p[1], STDOUT_FILENO);
            (void)dup2(err_p[1], STDERR_FILENO);
            if (in_p[0] > STDERR_FILENO) (void)close(in_p[0]);
            if (out_p[1] > STDERR_FILENO) (void)close(out_p[1]);
            if (err_p[1] > STDERR_FILENO) (void)close(err_p[1]);
        }

        if (geteuid() == 0) {
            if (setgroups(w->ngroups, w->groups) != 0
                || setgid(w->acct.gid) != 0
                || setuid(w->acct.uid) != 0
                || getuid() != w->acct.uid || geteuid() != w->acct.uid
                || getgid() != w->acct.gid || getegid() != w->acct.gid) {
                _exit(126);
            }
        } else if (w->acct.uid != geteuid() || w->acct.gid != getegid()) {
            _exit(126);
        }
        if (chdir(w->acct.home) != 0) {
            (void)chdir("/");
        }
        if (is_sftp) {
            _exit(ssh_sftp_server_run(STDIN_FILENO, STDOUT_FILENO));
        }
        (void)setenv("HOME", w->acct.home, 1);
        (void)setenv("USER", w->acct.name, 1);
        (void)setenv("LOGNAME", w->acct.name, 1);
        (void)setenv("SHELL", w->acct.shell, 1);
        (void)setenv("PATH", "/usr/bin:/bin:/sbin", 1);
        (void)setenv("TERM", w->term_name[0] != '\0' ? w->term_name : "vt100", 1);

        if (exec_cmd != NULL) {
            char *av[4];

            av[0] = w->acct.shell;
            av[1] = (char *)(uintptr_t)"-c";
            av[2] = (char *)(uintptr_t)exec_cmd;
            av[3] = NULL;
            (void)execv(w->acct.shell, av);
        } else {
            char *av[2];

            av[0] = w->acct.shell;
            av[1] = NULL;
            (void)execv(w->acct.shell, av);
        }
        _exit(127);
    }

    w->child_pid = pid;
    if (use_pty) {
        int fl = fcntl(pty_m, F_GETFL, 0);

        if (fl >= 0) (void)fcntl(pty_m, F_SETFL, fl | O_NONBLOCK);
        w->pty_master = pty_m;
        w->child_in_fd = pty_m;
        w->child_out_fd = pty_m;
        w->child_err_fd = -1;
    } else {
        (void)close(in_p[0]);
        (void)close(out_p[1]);
        (void)close(err_p[1]);
        int fl0 = fcntl(in_p[1], F_GETFL, 0);
        int fl1 = fcntl(out_p[0], F_GETFL, 0);
        int fl2 = fcntl(err_p[0], F_GETFL, 0);

        if (fl0 >= 0) (void)fcntl(in_p[1], F_SETFL, fl0 | O_NONBLOCK);
        if (fl1 >= 0) (void)fcntl(out_p[0], F_SETFL, fl1 | O_NONBLOCK);
        if (fl2 >= 0) (void)fcntl(err_p[0], F_SETFL, fl2 | O_NONBLOCK);
        w->pty_master = -1;
        w->child_in_fd = in_p[1];
        w->child_out_fd = out_p[0];
        w->child_err_fd = err_p[0];
    }
    return true;
}

static void check_reap_child(struct sshd_worker *w)
{
    if (w->child_pid <= 0 || w->child_exited) {
        return;
    }
    int st = 0;
    pid_t r = waitpid(w->child_pid, &st, WNOHANG);

    if (r == w->child_pid) {
        w->child_exited = true;
        if (WIFEXITED(st)) {
            w->child_exit_code = WEXITSTATUS(st);
        } else if (WIFSIGNALED(st)) {
            w->child_exit_code = 128 + WTERMSIG(st);
        } else {
            w->child_exit_code = 1;
        }
    }
}

static void sshd_replenish_local_win(struct sshd_worker *w)
{
    size_t used = w->in_q_len - w->in_q_off;
    uint32_t target = (used < SSH_CHAN_WINDOW_INIT)
        ? (uint32_t)(SSH_CHAN_WINDOW_INIT - used) : 0U;

    if (target > w->local_win && (target - w->local_win) >= SSH_CHAN_WINDOW_INIT / 2U) {
        uint32_t add = target - w->local_win;
        uint8_t wb_buf[16];
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, wb_buf, sizeof(wb_buf));
        ssh_put_u8(&wb, SSH_MSG_CHANNEL_WINDOW_ADJUST);
        ssh_put_u32(&wb, w->peer_chan);
        ssh_put_u32(&wb, add);
        if (ssh_conn_send_packet(&w->conn, wb_buf, wb.len, 5000)) {
            w->local_win += add;
        }
    }
}

static void sshd_drain_in_q(struct sshd_worker *w)
{
    if (w->child_in_fd < 0) {
        w->in_q_off = 0U;
        w->in_q_len = 0U;
        sshd_replenish_local_win(w);
        return;
    }
    while (w->in_q_off < w->in_q_len && !sshd_stop_flag) {
        size_t rem = w->in_q_len - w->in_q_off;
        size_t chunk = rem > 4096U ? 4096U : rem;
        bool wrote = false;

        while (chunk > 0U) {
            ssize_t wr = write(w->child_in_fd, w->in_q + w->in_q_off, chunk);

            if (wr > 0) {
                w->in_q_off += (size_t)wr;
                wrote = true;
                break;
            }
            if (wr < 0 && errno == EINTR) {
                continue;
            }
            if (wr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                /* Halve chunk to fit partial nonblocking pipe space (e.g. 4 KiB VFS pipe). */
                if (chunk > 1U) {
                    chunk /= 2U;
                    continue;
                }
                break;
            }
            /* Non-transient write error (e.g. EPIPE): close stdin pipe and drop buffered input. */
            if (w->pty_master < 0) {
                (void)close(w->child_in_fd);
                w->child_in_fd = -1;
            }
            w->in_q_off = 0U;
            w->in_q_len = 0U;
            break;
        }
        if (!wrote) {
            break;
        }
    }
    if (w->in_q_off == w->in_q_len) {
        w->in_q_off = 0U;
        w->in_q_len = 0U;
        if (w->client_eof && w->pty_master < 0 && w->child_in_fd >= 0) {
            (void)close(w->child_in_fd);
            w->child_in_fd = -1;
        }
    }
    sshd_replenish_local_win(w);
}

static __attribute__((noinline)) void run_connection_loop(struct sshd_worker *w)
{
    int close_wait_ticks = 0;

    while (!sshd_stop_flag) {
        check_reap_child(w);
        if (w->child_exited && w->pty_master >= 0 && w->peer_win > 0U) {
            /* Drain remaining PTY output while respecting peer channel window. */
            bool drained = false;

            while (w->peer_win > 0U) {
                size_t want = sizeof(w->io_tmp);

                if (want > w->peer_win) want = w->peer_win;
                ssize_t n = read(w->pty_master, w->io_tmp, want);

                if (n > 0) {
                    if (!send_chan_data(w, false, w->io_tmp, (size_t)n)) {
                        sshd_stop_flag = 1;
                        break;
                    }
                    continue;
                }
                if (n < 0 && errno == EINTR) continue;
                drained = true;
                break;
            }
            if (drained) {
                (void)close(w->pty_master);
                w->pty_master = -1;
                w->child_in_fd = -1;
                w->child_out_fd = -1;
            }
            if (sshd_stop_flag) break;
        }
        if (w->child_exited && w->child_out_fd < 0 && w->child_err_fd < 0 && !w->sent_close) {
            if (!send_chan_eof_exit_close(w)) {
                break;
            }
        }

        struct pollfd pfds[4];
        nfds_t nfds = 0U;
        int idx_net = -1, idx_out = -1, idx_err = -1, idx_in = -1;

        idx_net = (int)nfds;
        pfds[nfds++] = (struct pollfd){.fd = w->conn.fd, .events = POLLIN, .revents = 0};
        if (w->child_out_fd >= 0 && w->peer_win > 0U) {
            idx_out = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = w->child_out_fd, .events = POLLIN, .revents = 0};
        }
        if (w->child_err_fd >= 0 && w->peer_win > 0U) {
            idx_err = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = w->child_err_fd, .events = POLLIN, .revents = 0};
        }
        if (w->child_in_fd >= 0 && w->in_q_off < w->in_q_len) {
            idx_in = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = w->child_in_fd, .events = POLLOUT, .revents = 0};
        }

        int pr = poll(pfds, nfds, 100);

        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            if (w->sent_close && ++close_wait_ticks >= 20) {
                break;
            }
            continue;
        }
        if (idx_in >= 0 && (pfds[idx_in].revents & (POLLOUT | POLLHUP | POLLERR)) != 0) {
            sshd_drain_in_q(w);
        }
        if (idx_out >= 0 && w->peer_win > 0U && (pfds[idx_out].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            size_t want = sizeof(w->io_tmp);

            if (want > w->peer_win) want = w->peer_win;
            ssize_t n = read(w->child_out_fd, w->io_tmp, want);

            if (n > 0) {
                if (!send_chan_data(w, false, w->io_tmp, (size_t)n)) break;
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                if (w->pty_master >= 0) {
                    (void)close(w->pty_master);
                    w->pty_master = -1;
                    w->child_in_fd = -1;
                    w->child_out_fd = -1;
                } else {
                    (void)close(w->child_out_fd);
                    w->child_out_fd = -1;
                }
            }
        }
        if (idx_err >= 0 && w->peer_win > 0U && (pfds[idx_err].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            size_t want = sizeof(w->io_tmp);

            if (want > w->peer_win) want = w->peer_win;
            ssize_t n = read(w->child_err_fd, w->io_tmp, want);

            if (n > 0) {
                if (!send_chan_data(w, true, w->io_tmp, (size_t)n)) break;
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                (void)close(w->child_err_fd);
                w->child_err_fd = -1;
            }
        }
        if (idx_net >= 0 && (pfds[idx_net].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            size_t rlen = 0U;

            if (!ssh_conn_recv_packet(&w->conn, &rlen, 5000) || rlen < 1U) {
                break;
            }
            uint8_t mt = w->conn.pkt_buf[0];
            struct ssh_buf rb;

            ssh_rbuf_init(&rb, w->conn.pkt_buf + 1U, rlen - 1U);

            if (mt == SSH_MSG_GLOBAL_REQUEST) {
                char rname[64];
                bool want_reply = false;

                if (ssh_get_cstr_copy(&rb, rname, sizeof(rname)) && ssh_get_bool(&rb, &want_reply) && want_reply) {
                    uint8_t rf = SSH_MSG_REQUEST_FAILURE;

                    (void)ssh_conn_send_packet(&w->conn, &rf, 1U, 5000);
                }
            } else if (mt == SSH_MSG_CHANNEL_OPEN) {
                char ctype[32];
                uint32_t schan = 0U, swin = 0U, smax = 0U;

                if (!ssh_get_cstr_copy(&rb, ctype, sizeof(ctype))
                    || !ssh_get_u32(&rb, &schan) || !ssh_get_u32(&rb, &swin) || !ssh_get_u32(&rb, &smax)) {
                    break;
                }
                if (strcmp(ctype, "session") != 0 || w->chan_open) {
                    uint8_t fb[64];
                    struct ssh_buf wb;

                    ssh_wbuf_init(&wb, fb, sizeof(fb));
                    ssh_put_u8(&wb, SSH_MSG_CHANNEL_OPEN_FAILURE);
                    ssh_put_u32(&wb, schan);
                    ssh_put_u32(&wb, w->chan_open ? SSH_OPEN_RESOURCE_SHORTAGE : SSH_OPEN_UNKNOWN_CHANNEL_TYPE);
                    ssh_put_cstr(&wb, "unsupported channel");
                    ssh_put_cstr(&wb, "");
                    (void)ssh_conn_send_packet(&w->conn, fb, wb.len, 5000);
                } else {
                    w->chan_open = true;
                    w->local_chan = 0U;
                    w->peer_chan = schan;
                    w->local_win = SSH_CHAN_WINDOW_INIT;
                    w->peer_win = swin;
                    w->peer_max_pkt = smax;
                    uint8_t cb[32];
                    struct ssh_buf wb;

                    ssh_wbuf_init(&wb, cb, sizeof(cb));
                    ssh_put_u8(&wb, SSH_MSG_CHANNEL_OPEN_CONFIRMATION);
                    ssh_put_u32(&wb, w->peer_chan);
                    ssh_put_u32(&wb, w->local_chan);
                    ssh_put_u32(&wb, w->local_win);
                    ssh_put_u32(&wb, SSH_CHAN_MAX_PACKET);
                    if (!ssh_conn_send_packet(&w->conn, cb, wb.len, 5000)) break;
                }
            } else if (mt == SSH_MSG_CHANNEL_REQUEST && w->chan_open) {
                uint32_t rcpt = 0U;
                char rtype[32];
                bool want_reply = false;

                if (!ssh_get_u32(&rb, &rcpt) || !ssh_get_cstr_copy(&rb, rtype, sizeof(rtype))
                    || !ssh_get_bool(&rb, &want_reply)) {
                    break;
                }
                if (rcpt != w->local_chan) {
                    if (want_reply && !send_chan_reply(w, SSH_MSG_CHANNEL_FAILURE)) {
                        break;
                    }
                    continue;
                }
                bool req_ok = false;

                if (strcmp(rtype, "pty-req") == 0 && w->child_pid <= 0) {
                    uint32_t cols = 80U, rows = 24U;

                    if (ssh_get_cstr_copy(&rb, w->term_name, sizeof(w->term_name))
                        && ssh_get_u32(&rb, &cols) && ssh_get_u32(&rb, &rows)) {
                        w->want_pty = true;
                        w->pty_cols = cols;
                        w->pty_rows = rows;
                        req_ok = true;
                    }
                } else if (strcmp(rtype, "window-change") == 0) {
                    uint32_t cols = 0U, rows = 0U;

                    if (ssh_get_u32(&rb, &cols) && ssh_get_u32(&rb, &rows)) {
                        w->pty_cols = cols;
                        w->pty_rows = rows;
                        if (w->pty_master >= 0) {
                            struct winsize ws;

                            memset(&ws, 0, sizeof(ws));
                            ws.ws_col = (unsigned short)cols;
                            ws.ws_row = (unsigned short)rows;
                            (void)ioctl(w->pty_master, TIOCSWINSZ, &ws);
                        }
                        req_ok = true;
                    }
                } else if (strcmp(rtype, "env") == 0) {
                    char ename[32], eval[64];

                    if (ssh_get_cstr_copy(&rb, ename, sizeof(ename))
                        && ssh_get_cstr_copy(&rb, eval, sizeof(eval))
                        && strcmp(ename, "TERM") == 0) {
                        (void)snprintf(w->term_name, sizeof(w->term_name), "%s", eval);
                        req_ok = true;
                    }
                } else if (strcmp(rtype, "shell") == 0 && w->child_pid <= 0) {
                    req_ok = spawn_session_child(w, NULL, false);
                } else if (strcmp(rtype, "exec") == 0 && w->child_pid <= 0) {
                    if (ssh_get_cstr_copy(&rb, (char *)w->io_tmp, sizeof(w->io_tmp))) {
                        req_ok = spawn_session_child(w, (const char *)w->io_tmp, false);
                    }
                } else if (strcmp(rtype, "subsystem") == 0 && w->child_pid <= 0 && !w->want_pty) {
                    char subsys[32];

                    if (ssh_get_cstr_copy(&rb, subsys, sizeof(subsys)) && strcmp(subsys, "sftp") == 0) {
                        req_ok = spawn_session_child(w, NULL, true);
                    }
                }
                if (want_reply) {
                    if (!send_chan_reply(w, req_ok ? SSH_MSG_CHANNEL_SUCCESS : SSH_MSG_CHANNEL_FAILURE)) {
                        break;
                    }
                }
            } else if (mt == SSH_MSG_CHANNEL_WINDOW_ADJUST && w->chan_open) {
                uint32_t rcpt = 0U, adj = 0U;

                if (ssh_get_u32(&rb, &rcpt) && ssh_get_u32(&rb, &adj) && rcpt == w->local_chan) {
                    if (adj > UINT32_MAX - w->peer_win) {
                        w->peer_win = UINT32_MAX;
                    } else {
                        w->peer_win += adj;
                    }
                }
            } else if (mt == SSH_MSG_CHANNEL_DATA && w->chan_open) {
                uint32_t rcpt = 0U;
                const uint8_t *dp = NULL;
                size_t dl = 0U;

                if (ssh_get_u32(&rb, &rcpt) && ssh_get_str(&rb, &dp, &dl) && rcpt == w->local_chan) {
                    if (w->local_win >= (uint32_t)dl) {
                        w->local_win -= (uint32_t)dl;
                    } else {
                        w->local_win = 0U;
                    }
                    if (w->child_in_fd >= 0 && dl > 0U && w->in_q != NULL) {
                        if (w->in_q_off > 0U && w->in_q_len > w->in_q_off) {
                            memmove(w->in_q, w->in_q + w->in_q_off, w->in_q_len - w->in_q_off);
                            w->in_q_len -= w->in_q_off;
                            w->in_q_off = 0U;
                        } else if (w->in_q_off == w->in_q_len) {
                            w->in_q_off = 0U;
                            w->in_q_len = 0U;
                        }
                        if (dl > SSH_CHAN_WINDOW_INIT - w->in_q_len) {
                            /* Peer violated our advertised local_win */
                            break;
                        }
                        memcpy(w->in_q + w->in_q_len, dp, dl);
                        w->in_q_len += dl;
                        sshd_drain_in_q(w);
                    } else {
                        sshd_replenish_local_win(w);
                    }
                }
            } else if (mt == SSH_MSG_CHANNEL_EOF && w->chan_open) {
                uint32_t rcpt = 0U;

                if (ssh_get_u32(&rb, &rcpt) && rcpt == w->local_chan) {
                    w->client_eof = true;
                    if (w->in_q_off == w->in_q_len && w->pty_master < 0 && w->child_in_fd >= 0) {
                        (void)close(w->child_in_fd);
                        w->child_in_fd = -1;
                    }
                }
            } else if (mt == SSH_MSG_CHANNEL_CLOSE && w->chan_open) {
                uint32_t rcpt = 0U;

                if (!ssh_get_u32(&rb, &rcpt) || rcpt != w->local_chan) {
                    continue;
                }
                if (!w->sent_close) {
                    w->sent_close = true;
                    (void)send_chan_reply(w, SSH_MSG_CHANNEL_CLOSE);
                }
                break;
            }
        }
    }
}

static __attribute__((noinline)) int run_session_worker(int client_fd, struct sshd_cfg *cfg)
{
    struct sshd_worker *w = (struct sshd_worker *)calloc(1U, sizeof(*w));

    if (w == NULL) {
        ssh_zero_mem(cfg->host_sk, sizeof(cfg->host_sk));
        (void)close(client_fd);
        return 1;
    }
    w->auth_dir = cfg->auth_dir;
    w->pty_master = -1;
    w->child_in_fd = -1;
    w->child_out_fd = -1;
    w->child_err_fd = -1;
    w->child_pid = -1;
    w->in_q = (uint8_t *)malloc(SSH_CHAN_WINDOW_INIT);

    if (w->in_q == NULL || !ssh_conn_init(&w->conn, client_fd, true)) {
        ssh_zero_mem(cfg->host_sk, sizeof(cfg->host_sk));
        free(w->in_q);
        free(w);
        (void)close(client_fd);
        return 1;
    }
    w->conn.stop_flag = &sshd_stop_flag;
    bool kex_ok = ssh_conn_exchange_banners(&w->conn, SSHD_HANDSHAKE_TIMEOUT_MS)
        && ssh_conn_kex_server(&w->conn, cfg->host_pk, cfg->host_sk, SSHD_HANDSHAKE_TIMEOUT_MS);

    /* Immediately erase server host private key from session worker memory */
    ssh_zero_mem(cfg->host_sk, sizeof(cfg->host_sk));

    if (kex_ok && run_userauth(w, cfg)) {
        run_connection_loop(w);
    }

    if (w->pty_master >= 0) {
        (void)close(w->pty_master);
    } else {
        if (w->child_in_fd >= 0) (void)close(w->child_in_fd);
        if (w->child_out_fd >= 0) (void)close(w->child_out_fd);
        if (w->child_err_fd >= 0) (void)close(w->child_err_fd);
    }
    if (w->child_pid > 0 && !w->child_exited) {
        (void)kill(w->child_pid, SIGHUP);
        (void)kill(w->child_pid, SIGTERM);
        int st = 0;

        while (waitpid(w->child_pid, &st, 0) < 0 && errno == EINTR) {}
    }
    ssh_conn_cleanup(&w->conn);
    if (w->in_q != NULL) {
        ssh_zero_mem(w->in_q, SSH_CHAN_WINDOW_INIT);
        free(w->in_q);
    }
    (void)close(client_fd);
    free(w);
    return 0;
}

static __attribute__((noinline)) int bind_listen_tcp(
    const char *bind_addr,
    uint16_t port,
    bool ipv6,
    uint16_t *bound_port_out
)
{
    int fam = ipv6 ? AF_INET6 : AF_INET;
    int fd = socket(fam, SOCK_STREAM, 0);

    if (fd < 0) return -1;
    int one = 1;

    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof(one));
    if (!ipv6) {
        struct sockaddr_in sa;

        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        if (bind_addr == NULL) {
            sa.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, bind_addr, &sa.sin_addr) != 1) {
            (void)close(fd);
            return -1;
        }
        if (bind(fd, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)) != 0) {
            (void)close(fd);
            return -1;
        }
    } else {
        struct sockaddr_in6 sa6;

        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        sa6.sin6_port = htons(port);
        if (bind_addr == NULL) {
            sa6.sin6_addr = in6addr_any;
        } else if (inet_pton(AF_INET6, bind_addr, &sa6.sin6_addr) != 1) {
            (void)close(fd);
            return -1;
        }
        if (bind(fd, (const struct sockaddr *)&sa6, (socklen_t)sizeof(sa6)) != 0) {
            (void)close(fd);
            return -1;
        }
    }
    if (listen(fd, SSHD_MAX_WORKERS) != 0) {
        (void)close(fd);
        return -1;
    }
    if (bound_port_out != NULL) {
        struct sockaddr_storage ss;
        socklen_t sl = (socklen_t)sizeof(ss);

        if (getsockname(fd, (struct sockaddr *)&ss, &sl) == 0) {
            if (ss.ss_family == AF_INET) {
                struct sockaddr_in s4;

                memcpy(&s4, &ss, sizeof(s4));
                *bound_port_out = ntohs(s4.sin_port);
            } else if (ss.ss_family == AF_INET6) {
                struct sockaddr_in6 s6;

                memcpy(&s6, &ss, sizeof(s6));
                *bound_port_out = ntohs(s6.sin6_port);
            }
        }
    }
    return fd;
}

static __attribute__((noinline)) bool write_pidfile(const char *pidfile)
{
    if (pidfile == NULL || pidfile[0] == '\0') {
        return true;
    }
    char tmp[280];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", pidfile);

    if (tn < 0 || (size_t)tn >= sizeof(tmp)) {
        return false;
    }
    (void)unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);

    if (fd < 0) return false;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%lu\n", (unsigned long)getpid());
    bool ok = (n > 0 && write(fd, buf, (size_t)n) == (ssize_t)n);

    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, pidfile) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

int ssh_cmd_sshd(int argc, char **argv)
{
    uint32_t port_u32 = 22U;
    uint32_t max_workers = SSHD_DEFAULT_WORKERS;
    const char *bind_addr = NULL;
    const char *host_key_path = "/etc/ssh/ssh_host_ed25519_key";
    const char *auth_dir = "/etc";
    const char *auth_keys_override = NULL;
    const char *pidfile = NULL;
    bool ipv6 = false;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                (void)fprintf(stderr, "sshd: unexpected operand '%s'\n", argv[i + 1]);
                return 2;
            }
            break;
        }
        if (strcmp(argv[i], "-D") == 0) {
            /* foreground is always used */
        } else if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-6") == 0) {
            ipv6 = true;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            if (!parse_u32_str(argv[++i], &port_u32) || port_u32 > 65535U) {
                (void)fprintf(stderr, "sshd: invalid port\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            bind_addr = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 && i + 1 < argc) {
            host_key_path = argv[++i];
        } else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
            auth_dir = argv[++i];
        } else if (strcmp(argv[i], "-k") == 0 && i + 1 < argc) {
            auth_keys_override = argv[++i];
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            if (!parse_u32_str(argv[++i], &max_workers) || max_workers == 0U || max_workers > SSHD_MAX_WORKERS) {
                (void)fprintf(stderr, "sshd: invalid -m max sessions\n");
                return 2;
            }
        } else {
            (void)fprintf(
                stderr,
                "usage: sshd [-D] [-q] [-6] [-p port] [-b addr] [-h host_key] [-a auth_dir] [-k auth_keys] [-P pidfile] [-m max]\n"
            );
            return 2;
        }
    }

    struct sshd_cfg cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.auth_dir = auth_dir;
    cfg.auth_keys_override = auth_keys_override;
    cfg.quiet = quiet;
    if (!ssh_load_openssh_privkey(host_key_path, cfg.host_pk, cfg.host_sk, NULL, 0U, true)) {
        (void)fprintf(stderr, "sshd: cannot load Ed25519 host key '%s'\n", host_key_path);
        return 1;
    }

    uint16_t bound_port = (uint16_t)port_u32;
    int listen_fd = bind_listen_tcp(bind_addr, (uint16_t)port_u32, ipv6, &bound_port);

    if (listen_fd < 0) {
        ssh_zero_mem(&cfg, sizeof(cfg));
        (void)fprintf(stderr, "sshd: bind/listen failed\n");
        return 1;
    }

    sshd_stop_flag = 0;
    sshd_chld_flag = 0;
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = sshd_on_term;
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = sshd_on_chld;
    (void)sigaction(SIGCHLD, &sa, NULL);

    if (!write_pidfile(pidfile)) {
        (void)close(listen_fd);
        ssh_zero_mem(&cfg, sizeof(cfg));
        (void)fprintf(stderr, "sshd: failed writing pidfile\n");
        return 1;
    }
    if (!quiet) {
        (void)fprintf(
            stdout, "sshd: listening %s:%u\n",
            bind_addr != NULL ? bind_addr : (ipv6 ? "::" : "0.0.0.0"),
            (unsigned)bound_port
        );
        (void)fflush(stdout);
    }

    pid_t workers[SSHD_MAX_WORKERS];

    for (size_t i = 0U; i < SSHD_MAX_WORKERS; ++i) workers[i] = -1;

    while (!sshd_stop_flag) {
        size_t active = 0U;

        for (size_t i = 0U; i < max_workers; ++i) {
            if (workers[i] > 0) {
                int st = 0;

                if (waitpid(workers[i], &st, WNOHANG) == workers[i]) {
                    workers[i] = -1;
                } else {
                    ++active;
                }
            }
        }
        sshd_chld_flag = 0;

        struct pollfd pfd = {
            .fd = listen_fd,
            .events = (active < max_workers) ? POLLIN : 0,
            .revents = 0,
        };
        int pr = poll(&pfd, 1U, 200);

        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr > 0 && (pfd.revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd < 0) continue;
            size_t slot = max_workers;

            for (size_t i = 0U; i < max_workers; ++i) {
                if (workers[i] <= 0) {
                    slot = i;
                    break;
                }
            }
            if (slot >= max_workers) {
                (void)close(cfd);
                continue;
            }
            pid_t wp = fork();

            if (wp < 0) {
                (void)close(cfd);
                continue;
            }
            if (wp == 0) {
                (void)close(listen_fd);
                int wrc = run_session_worker(cfd, &cfg);

                _exit(wrc);
            }
            (void)close(cfd);
            workers[slot] = wp;
        }
    }

    for (size_t i = 0U; i < max_workers; ++i) {
        if (workers[i] > 0) {
            (void)kill(workers[i], SIGTERM);
            int st = 0;

            while (waitpid(workers[i], &st, 0) < 0 && errno == EINTR) {}
        }
    }
    (void)close(listen_fd);
    if (pidfile != NULL && pidfile[0] != '\0') {
        (void)unlink(pidfile);
    }
    ssh_zero_mem(&cfg, sizeof(cfg));
    return 0;
}
