#include "user/posix_net_utils/nu_core.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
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
#include <time.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<crypt.h>)
#include <crypt.h>
#endif
#endif

enum {
    NU_RLOGIND_MAX_SESSIONS = 4,
    NU_RLOGIND_MAX_REAP = 16,
    NU_RLOGIND_MAX_ATTEMPTS = 3,
    NU_RLOGIND_AUTH_TIMEOUT_SECS = 30,
    NU_RLOGIND_EOF_GRACE_SECS = 20,
    NU_RLOGIND_REAP_KILL_SECS = 2,
    NU_RLOGIND_N2P_CAP = 512,
    NU_RLOGIND_P2N_CAP = 2048,
    NU_RLOGIND_MAX_GROUPS = 32
};

static volatile sig_atomic_t rlogind_stop_flag = 0;
static volatile sig_atomic_t rlogind_chld_flag = 0;

static void rlogind_on_term(int sig)
{
    (void)sig;
    rlogind_stop_flag = 1;
}

static void rlogind_on_chld(int sig)
{
    (void)sig;
    rlogind_chld_flag = 1;
}

void nu_telnet_filter_init(struct nu_telnet_filter *f)
{
    if (f == NULL) return;
    f->state = NU_TEL_DATA;
    f->saw_cr = false;
    f->saw_iac = false;
}

size_t nu_telnet_filter_feed(
    struct nu_telnet_filter *f,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap
)
{
    if (f == NULL || (in_len > 0U && in == NULL) || (out_cap > 0U && out == NULL)) {
        return 0U;
    }
    size_t w = 0U;

    for (size_t i = 0U; i < in_len; ++i) {
        uint8_t b = in[i];
        switch (f->state) {
        case NU_TEL_DATA:
            if (b == 0xffU) {
                f->state = NU_TEL_IAC;
                continue;
            }
            if (f->saw_cr) {
                f->saw_cr = false;
                if (b == '\n' || b == '\0') {
                    continue;
                }
            }
            if (b == '\r') {
                f->saw_cr = true;
                if (w < out_cap) out[w++] = (uint8_t)'\n';
                continue;
            }
            if (w < out_cap) out[w++] = b;
            break;
        case NU_TEL_IAC:
            if (b == 0xffU) {
                f->state = NU_TEL_DATA;
                f->saw_cr = false;
                if (w < out_cap) out[w++] = 0xffU;
            } else if (b == 0xfbU || b == 0xfcU || b == 0xfdU || b == 0xfeU) {
                f->saw_iac = true;
                f->state = NU_TEL_OPT;
            } else if (b == 0xfaU) {
                f->saw_iac = true;
                f->state = NU_TEL_SB;
            } else {
                f->saw_iac = true;
                f->state = NU_TEL_DATA;
            }
            break;
        case NU_TEL_OPT:
            f->state = NU_TEL_DATA;
            break;
        case NU_TEL_SB:
            if (b == 0xffU) {
                f->state = NU_TEL_SB_IAC;
            }
            break;
        case NU_TEL_SB_IAC:
            if (b == 0xf0U) {
                f->state = NU_TEL_DATA;
            } else {
                f->state = NU_TEL_SB;
            }
            break;
        }
    }
    return w;
}

struct rlogind_account {
    char name[64];
    char pw_field[128];
    uint32_t uid;
    uint32_t gid;
    char home[256];
    char shell[128];
};

enum rlogind_sess_state {
    RLOG_FREE = 0,
    RLOG_AUTH_USER,
    RLOG_AUTH_PASS,
    RLOG_RELAY
};

struct rlogind_session {
    enum rlogind_sess_state state;
    int client_fd;
    int pty_fd;
    pid_t child_pid;
    bool child_exited;
    bool client_rx_eof;
    bool sent_eof;
    bool pty_eof;
    bool counted;
    bool line_overflow;
    uint8_t attempts;
    time_t auth_deadline;
    time_t eof_deadline;

    struct nu_telnet_filter tfilter;
    char user[64];
    char line[128];
    size_t line_len;

    uint8_t n2p[NU_RLOGIND_N2P_CAP];
    size_t n2p_len;
    uint8_t p2n[NU_RLOGIND_P2N_CAP];
    size_t p2n_len;
};

struct rlogind_pending_reap {
    pid_t pid;
    time_t kill_deadline;
    bool killed;
};

struct rlogind_server {
    int listen_fd;
    const char *auth_dir;
    bool quiet;
    uint32_t max_sessions;
    uint32_t completed_sessions;
    struct rlogind_session sessions[NU_RLOGIND_MAX_SESSIONS];
    struct rlogind_pending_reap pending_reap[NU_RLOGIND_MAX_REAP];
    struct rlogind_account scratch_acct;
    gid_t scratch_groups[NU_RLOGIND_MAX_GROUPS];
    char scratch_pts[64];
    char scratch_path[192];
    char scratch_line[384];
    char scratch_stored[128];
    uint8_t scratch_raw[256];
    uint8_t scratch_clean[256];
    char scratch_e_home[300];
    char scratch_e_user[96];
    char scratch_e_logname[96];
    char scratch_e_shell[160];
    char scratch_arg0[80];
    char scratch_tmp[256];
};

static bool parse_u32_col(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] == '\0') return false;
    uint64_t v = 0U;
    for (const char *p = s; *p != '\0'; ++p) {
        if (!isdigit((unsigned char)*p)) return false;
        v = v * 10U + (uint64_t)(*p - '0');
        if (v > UINT32_MAX) return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool valid_username(const char *u)
{
    if (u == NULL || u[0] == '\0') return false;
    size_t len = strlen(u);
    if (len >= 64U) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)u[i];
        if (c < 0x21U || c >= 0x7fU || c == ':' || c == '/') return false;
    }
    return true;
}

static bool lookup_passwd_file(struct rlogind_server *srv, const char *user)
{
    int pn = snprintf(srv->scratch_path, sizeof(srv->scratch_path), "%s/passwd", srv->auth_dir);
    if (pn < 0 || (size_t)pn >= sizeof(srv->scratch_path)) return false;
    FILE *fp = fopen(srv->scratch_path, "r");
    if (fp == NULL) return false;

    bool found = false;
    while (fgets(srv->scratch_line, sizeof(srv->scratch_line), fp) != NULL) {
        size_t ll = strlen(srv->scratch_line);
        while (ll > 0U && (srv->scratch_line[ll - 1U] == '\n' || srv->scratch_line[ll - 1U] == '\r')) {
            srv->scratch_line[--ll] = '\0';
        }
        if (ll == 0U || srv->scratch_line[0] == '#') continue;

        char *fields[7];
        char *p = srv->scratch_line;
        int nf = 0;
        while (nf < 7) {
            fields[nf++] = p;
            char *col = strchr(p, ':');
            if (col == NULL) break;
            *col = '\0';
            p = col + 1;
        }
        if (nf != 7 || strcmp(fields[0], user) != 0) continue;

        uint32_t uid = 0U;
        uint32_t gid = 0U;
        if (!parse_u32_col(fields[2], &uid) || !parse_u32_col(fields[3], &gid)) continue;

        struct rlogind_account *out = &srv->scratch_acct;
        memset(out, 0, sizeof(*out));
        (void)snprintf(out->name, sizeof(out->name), "%s", fields[0]);
        (void)snprintf(out->pw_field, sizeof(out->pw_field), "%s", fields[1]);
        out->uid = uid;
        out->gid = gid;
        (void)snprintf(out->home, sizeof(out->home), "%s", fields[5][0] != '\0' ? fields[5] : "/");
        (void)snprintf(out->shell, sizeof(out->shell), "%s",
                       fields[6][0] != '\0' ? fields[6] : "/bin/sh");
        found = true;
        break;
    }
    nu_zero_mem(srv->scratch_line, sizeof(srv->scratch_line));
    (void)fclose(fp);
    return found;
}

static bool lookup_shadow_hash(struct rlogind_server *srv, const char *user)
{
    int pn = snprintf(srv->scratch_path, sizeof(srv->scratch_path), "%s/shadow", srv->auth_dir);
    if (pn < 0 || (size_t)pn >= sizeof(srv->scratch_path)) return false;
    FILE *fp = fopen(srv->scratch_path, "r");
    if (fp == NULL) return false;

    bool found = false;
    while (fgets(srv->scratch_line, sizeof(srv->scratch_line), fp) != NULL) {
        size_t ll = strlen(srv->scratch_line);
        while (ll > 0U && (srv->scratch_line[ll - 1U] == '\n' || srv->scratch_line[ll - 1U] == '\r')) {
            srv->scratch_line[--ll] = '\0';
        }
        if (ll == 0U || srv->scratch_line[0] == '#') continue;
        char *c1 = strchr(srv->scratch_line, ':');
        if (c1 == NULL) continue;
        *c1 = '\0';
        if (strcmp(srv->scratch_line, user) != 0) continue;
        char *h = c1 + 1;
        char *c2 = strchr(h, ':');
        if (c2 != NULL) *c2 = '\0';
        if (strlen(h) >= sizeof(srv->scratch_stored)) break;
        memcpy(srv->scratch_stored, h, strlen(h) + 1U);
        found = true;
        break;
    }
    nu_zero_mem(srv->scratch_line, sizeof(srv->scratch_line));
    (void)fclose(fp);
    return found;
}

static size_t collect_user_groups(struct rlogind_server *srv, const char *user, gid_t primary_gid)
{
    long ng_max = sysconf(_SC_NGROUPS_MAX);
    size_t max_groups = ng_max > 0 ? (size_t)ng_max : 8U;
    if (max_groups > NU_RLOGIND_MAX_GROUPS) {
        max_groups = NU_RLOGIND_MAX_GROUPS;
    }

    size_t n = 0U;
    if (max_groups > 0U) {
        srv->scratch_groups[n++] = primary_gid;
    }
    int pn = snprintf(srv->scratch_path, sizeof(srv->scratch_path), "%s/group", srv->auth_dir);
    if (pn < 0 || (size_t)pn >= sizeof(srv->scratch_path)) return n;
    FILE *fp = fopen(srv->scratch_path, "r");
    if (fp == NULL) return n;

    while (n < max_groups && fgets(srv->scratch_line, sizeof(srv->scratch_line), fp) != NULL) {
        size_t ll = strlen(srv->scratch_line);
        while (ll > 0U && (srv->scratch_line[ll - 1U] == '\n' || srv->scratch_line[ll - 1U] == '\r')) {
            srv->scratch_line[--ll] = '\0';
        }
        if (ll == 0U || srv->scratch_line[0] == '#') continue;
        char *fields[4];
        char *p = srv->scratch_line;
        int nf = 0;
        while (nf < 4) {
            fields[nf++] = p;
            char *col = strchr(p, ':');
            if (col == NULL) break;
            *col = '\0';
            p = col + 1;
        }
        if (nf < 4) continue;
        uint32_t gid_u = 0U;
        if (!parse_u32_col(fields[2], &gid_u)) continue;

        const char *m = fields[3];
        bool member = false;
        while (*m != '\0') {
            const char *comma = strchr(m, ',');
            size_t mlen = comma != NULL ? (size_t)(comma - m) : strlen(m);
            if (mlen == strlen(user) && memcmp(m, user, mlen) == 0) {
                member = true;
                break;
            }
            if (comma == NULL) break;
            m = comma + 1;
        }
        if (!member) continue;
        bool dup = false;
        for (size_t i = 0U; i < n; ++i) {
            if (srv->scratch_groups[i] == (gid_t)gid_u) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            srv->scratch_groups[n++] = (gid_t)gid_u;
        }
    }
    (void)fclose(fp);
    return n;
}

static bool authenticate_user(struct rlogind_server *srv, const char *user, const char *pass)
{
    static const char dummy_salt[] = "$5$00000000$0000000000000000000000000000000000000000000";
    bool ok = false;

    nu_zero_mem(srv->scratch_stored, sizeof(srv->scratch_stored));
    nu_zero_mem(srv->scratch_acct.pw_field, sizeof(srv->scratch_acct.pw_field));
    if (!valid_username(user) || pass == NULL || !lookup_passwd_file(srv, user)) {
        (void)crypt(pass != NULL ? pass : "", dummy_salt);
        nu_zero_mem(srv->scratch_acct.pw_field, sizeof(srv->scratch_acct.pw_field));
        return false;
    }
    bool have_hash = false;
    if (strcmp(srv->scratch_acct.pw_field, "x") == 0) {
        have_hash = lookup_shadow_hash(srv, user);
    } else if (srv->scratch_acct.pw_field[0] != '\0') {
        (void)snprintf(srv->scratch_stored, sizeof(srv->scratch_stored), "%s",
                       srv->scratch_acct.pw_field);
        have_hash = true;
    }
    nu_zero_mem(srv->scratch_acct.pw_field, sizeof(srv->scratch_acct.pw_field));

    if (!have_hash || srv->scratch_stored[0] == '\0'
        || srv->scratch_stored[0] == '!' || srv->scratch_stored[0] == '*') {
        (void)crypt(pass, dummy_salt);
        nu_zero_mem(srv->scratch_stored, sizeof(srv->scratch_stored));
        return false;
    }
    char *computed = crypt(pass, srv->scratch_stored);
    if (computed != NULL && computed[0] != '\0' && computed[0] != '*') {
        ok = nu_ct_eq(computed, srv->scratch_stored);
    }
    nu_zero_mem(srv->scratch_stored, sizeof(srv->scratch_stored));
    return ok;
}

static void buf_queue_p2n(struct rlogind_session *s, const void *data, size_t len)
{
    if (len == 0U || s->p2n_len >= sizeof(s->p2n)) return;
    size_t avail = sizeof(s->p2n) - s->p2n_len;
    size_t n = len < avail ? len : avail;
    memcpy(s->p2n + s->p2n_len, data, n);
    s->p2n_len += n;
}

static void buf_queue_n2p(struct rlogind_session *s, const void *data, size_t len)
{
    if (len == 0U || s->n2p_len >= sizeof(s->n2p)) return;
    size_t avail = sizeof(s->n2p) - s->n2p_len;
    size_t n = len < avail ? len : avail;
    memcpy(s->n2p + s->n2p_len, data, n);
    s->n2p_len += n;
}

static void track_pending_reap(struct rlogind_server *srv, pid_t pid, time_t now)
{
    for (size_t i = 0U; i < NU_RLOGIND_MAX_REAP; ++i) {
        if (srv->pending_reap[i].pid <= 0) {
            srv->pending_reap[i].pid = pid;
            srv->pending_reap[i].kill_deadline = now + NU_RLOGIND_REAP_KILL_SECS;
            srv->pending_reap[i].killed = false;
            return;
        }
    }
    /* Table full: escalate immediately to avoid leaking an untracked child. */
    (void)kill(-pid, SIGKILL);
    (void)kill(pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
}

static void session_close(struct rlogind_server *srv, struct rlogind_session *s, bool send_hup, time_t now)
{
    if (s->pty_fd >= 0) {
        (void)close(s->pty_fd);
        s->pty_fd = -1;
    }
    if (s->client_fd >= 0) {
        (void)shutdown(s->client_fd, SHUT_WR);
        (void)close(s->client_fd);
        s->client_fd = -1;
    }
    if (s->child_pid > 0 && !s->child_exited) {
        if (send_hup) {
            (void)kill(-s->child_pid, SIGHUP);
            (void)kill(s->child_pid, SIGHUP);
        }
        int status = 0;
        pid_t wp = waitpid(s->child_pid, &status, WNOHANG);
        if (wp == 0) {
            if (!send_hup) {
                (void)kill(-s->child_pid, SIGHUP);
                (void)kill(s->child_pid, SIGHUP);
            }
            track_pending_reap(srv, s->child_pid, now);
        }
        s->child_exited = true;
    }
    if (s->counted) {
        ++srv->completed_sessions;
        s->counted = false;
    }
    nu_zero_mem(s->line, sizeof(s->line));
    nu_zero_mem(s->user, sizeof(s->user));
    s->line_len = 0U;
    s->line_overflow = false;
    s->n2p_len = 0U;
    s->p2n_len = 0U;
    s->child_pid = -1;
    s->child_exited = false;
    s->client_rx_eof = false;
    s->sent_eof = false;
    s->pty_eof = false;
    s->state = RLOG_FREE;
}

static bool spawn_pty_shell(struct rlogind_server *srv, struct rlogind_session *s)
{
    const struct rlogind_account *acct = &srv->scratch_acct;
    int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    if (master_fd < 0) return false;
    (void)fcntl(master_fd, F_SETFD, FD_CLOEXEC);
    if (grantpt(master_fd) != 0 || unlockpt(master_fd) != 0) {
        (void)close(master_fd);
        return false;
    }
    const char *pts_ptr = ptsname(master_fd);
    if (pts_ptr == NULL || pts_ptr[0] == '\0') {
        (void)close(master_fd);
        return false;
    }
    int pn = snprintf(srv->scratch_pts, sizeof(srv->scratch_pts), "%s", pts_ptr);
    if (pn < 0 || (size_t)pn >= sizeof(srv->scratch_pts)) {
        (void)close(master_fd);
        return false;
    }
    size_t ngroups = collect_user_groups(srv, acct->name, (gid_t)acct->gid);

    pid_t pid = fork();
    if (pid < 0) {
        (void)close(master_fd);
        return false;
    }
    if (pid == 0) {
        struct sigaction dfl;
        memset(&dfl, 0, sizeof(dfl));
        dfl.sa_handler = SIG_DFL;
        (void)sigaction(SIGPIPE, &dfl, NULL);
        (void)sigaction(SIGTERM, &dfl, NULL);
        (void)sigaction(SIGINT, &dfl, NULL);
        (void)sigaction(SIGCHLD, &dfl, NULL);
        (void)sigaction(SIGHUP, &dfl, NULL);

        if (srv->listen_fd >= 0) (void)close(srv->listen_fd);
        for (size_t i = 0U; i < NU_RLOGIND_MAX_SESSIONS; ++i) {
            if (srv->sessions[i].client_fd >= 0) (void)close(srv->sessions[i].client_fd);
            if (srv->sessions[i].pty_fd >= 0) (void)close(srv->sessions[i].pty_fd);
        }
        (void)close(master_fd);

        if (setsid() < 0) _exit(126);
        int slave_fd = open(srv->scratch_pts, O_RDWR | O_NOCTTY);
        if (slave_fd < 0) _exit(126);
        if (ioctl(slave_fd, TIOCSCTTY, 0) != 0) _exit(126);

        if (geteuid() == 0U) {
            if (fchown(slave_fd, (uid_t)acct->uid, (gid_t)acct->gid) != 0) _exit(126);
            if (setgroups(ngroups, srv->scratch_groups) != 0) _exit(126);
            if (setgid((gid_t)acct->gid) != 0) _exit(126);
            if (setuid((uid_t)acct->uid) != 0) _exit(126);
            if (getuid() != (uid_t)acct->uid || geteuid() != (uid_t)acct->uid
                || getgid() != (gid_t)acct->gid || getegid() != (gid_t)acct->gid) {
                _exit(126);
            }
        } else if ((uid_t)acct->uid != geteuid() || (gid_t)acct->gid != getegid()) {
            _exit(126);
        }

        if (dup2(slave_fd, STDIN_FILENO) < 0
            || dup2(slave_fd, STDOUT_FILENO) < 0
            || dup2(slave_fd, STDERR_FILENO) < 0) {
            _exit(126);
        }
        if (slave_fd > STDERR_FILENO) (void)close(slave_fd);

        if (chdir(acct->home) != 0) {
            (void)chdir("/");
        }

        (void)snprintf(srv->scratch_e_home, sizeof(srv->scratch_e_home), "HOME=%s", acct->home);
        (void)snprintf(srv->scratch_e_user, sizeof(srv->scratch_e_user), "USER=%s", acct->name);
        (void)snprintf(srv->scratch_e_logname, sizeof(srv->scratch_e_logname), "LOGNAME=%s", acct->name);
        (void)snprintf(srv->scratch_e_shell, sizeof(srv->scratch_e_shell), "SHELL=%s", acct->shell);
        (void)snprintf(srv->scratch_arg0, sizeof(srv->scratch_arg0), "-%s", nu_basename_ptr(acct->shell));

        char *const argv_sh[] = {srv->scratch_arg0, NULL};
        char *const envp_sh[] = {
            srv->scratch_e_home,
            srv->scratch_e_user,
            srv->scratch_e_logname,
            srv->scratch_e_shell,
            "PATH=/bin:/usr/bin",
            "TERM=vt100",
            NULL
        };
        (void)execve(acct->shell, argv_sh, envp_sh);
        _exit(127);
    }

    int fl = fcntl(master_fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(master_fd, F_SETFL, fl | O_NONBLOCK);
    s->pty_fd = master_fd;
    s->child_pid = pid;
    s->child_exited = false;
    s->pty_eof = false;
    s->sent_eof = false;
    s->state = RLOG_RELAY;
    return true;
}

static void session_process_auth_bytes(
    struct rlogind_server *srv,
    struct rlogind_session *s,
    const uint8_t *bytes,
    size_t len
)
{
    for (size_t i = 0U; i < len; ++i) {
        if (s->state == RLOG_RELAY) {
            buf_queue_n2p(s, bytes + i, len - i);
            return;
        }
        if (s->state == RLOG_FREE) return;
        uint8_t ch = bytes[i];
        if (ch == '\b' || ch == 0x7fU) {
            if (!s->line_overflow && s->line_len > 0U) {
                s->line[--s->line_len] = '\0';
            }
            continue;
        }
        if (ch == '\n') {
            s->line[s->line_len] = '\0';
            if (s->state == RLOG_AUTH_USER) {
                if (!s->line_overflow && s->line_len == 0U) {
                    buf_queue_p2n(s, "login: ", 7U);
                    continue;
                }
                if (s->line_overflow) {
                    s->user[0] = '\0';
                } else {
                    (void)snprintf(s->user, sizeof(s->user), "%s", s->line);
                }
                nu_zero_mem(s->line, sizeof(s->line));
                s->line_len = 0U;
                s->line_overflow = false;
                s->state = RLOG_AUTH_PASS;
                buf_queue_p2n(s, "Password: ", 10U);
            } else if (s->state == RLOG_AUTH_PASS) {
                bool ok = !s->line_overflow && s->user[0] != '\0'
                    && authenticate_user(srv, s->user, s->line);
                nu_zero_mem(s->line, sizeof(s->line));
                s->line_len = 0U;
                s->line_overflow = false;

                if (ok) {
                    if (!spawn_pty_shell(srv, s)) {
                        buf_queue_p2n(s, "\r\nSession unavailable\r\n", 23U);
                        s->client_rx_eof = true;
                        s->pty_eof = true;
                        return;
                    }
                    if (!srv->quiet) {
                        (void)fprintf(stdout, "rlogind: login %s (uid=%u)\n",
                                      srv->scratch_acct.name, (unsigned)srv->scratch_acct.uid);
                        (void)fflush(stdout);
                    }
                    if (i + 1U < len) {
                        buf_queue_n2p(s, bytes + i + 1U, len - (i + 1U));
                    }
                    return;
                }
                ++s->attempts;
                buf_queue_p2n(s, "\r\nLogin incorrect\r\n", 19U);
                nu_zero_mem(s->user, sizeof(s->user));
                if (s->attempts >= NU_RLOGIND_MAX_ATTEMPTS) {
                    s->client_rx_eof = true;
                    s->pty_eof = true;
                    return;
                }
                s->state = RLOG_AUTH_USER;
                buf_queue_p2n(s, "login: ", 7U);
            }
            continue;
        }
        if (ch >= 0x20U && ch < 0x7fU) {
            size_t lim = (s->state == RLOG_AUTH_USER) ? (sizeof(s->user) - 1U) : (sizeof(s->line) - 1U);
            if (s->line_len < lim) {
                s->line[s->line_len++] = (char)ch;
            } else {
                s->line_overflow = true;
            }
        }
    }
}

static void session_read_client(struct rlogind_server *srv, struct rlogind_session *s, time_t now)
{
    size_t want = sizeof(srv->scratch_raw);

    if (s->state == RLOG_RELAY) {
        if (s->n2p_len >= sizeof(s->n2p)) return;
        size_t avail = sizeof(s->n2p) - s->n2p_len;
        if (avail < want) want = avail;
    }
    ssize_t n = recv(s->client_fd, srv->scratch_raw, want, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
        session_close(srv, s, true, now);
        return;
    }
    if (n == 0) {
        s->client_rx_eof = true;
        if (s->state != RLOG_RELAY) {
            if (s->p2n_len == 0U) {
                session_close(srv, s, false, now);
            } else {
                s->pty_eof = true;
            }
        } else if (s->eof_deadline == 0) {
            s->eof_deadline = now + NU_RLOGIND_EOF_GRACE_SECS;
        }
        return;
    }
    size_t clen = nu_telnet_filter_feed(
        &s->tfilter, srv->scratch_raw, (size_t)n, srv->scratch_clean, sizeof(srv->scratch_clean)
    );
    if (s->state == RLOG_RELAY) {
        buf_queue_n2p(s, srv->scratch_clean, clen);
    } else {
        session_process_auth_bytes(srv, s, srv->scratch_clean, clen);
    }
    nu_zero_mem(srv->scratch_raw, (size_t)n);
    nu_zero_mem(srv->scratch_clean, clen);
}

static void session_flush_p2n(struct rlogind_server *srv, struct rlogind_session *s, time_t now)
{
    while (s->p2n_len > 0U) {
        ssize_t w = send(s->client_fd, s->p2n, s->p2n_len, 0);
        if (w < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
            session_close(srv, s, true, now);
            return;
        }
        if (w == 0) {
            session_close(srv, s, true, now);
            return;
        }
        if ((size_t)w < s->p2n_len) {
            memmove(s->p2n, s->p2n + w, s->p2n_len - (size_t)w);
        }
        s->p2n_len -= (size_t)w;
    }
}

static void session_flush_n2p(struct rlogind_session *s)
{
    while (s->n2p_len > 0U && s->pty_fd >= 0 && !s->pty_eof) {
        ssize_t w = write(s->pty_fd, s->n2p, s->n2p_len);
        if (w < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
            s->pty_eof = true;
            return;
        }
        if (w == 0) {
            s->pty_eof = true;
            return;
        }
        if ((size_t)w < s->n2p_len) {
            memmove(s->n2p, s->n2p + w, s->n2p_len - (size_t)w);
        }
        s->n2p_len -= (size_t)w;
    }
}

static void session_read_pty(struct rlogind_session *s)
{
    while (s->pty_fd >= 0 && !s->pty_eof && s->p2n_len < sizeof(s->p2n)) {
        ssize_t n = read(s->pty_fd, s->p2n + s->p2n_len, sizeof(s->p2n) - s->p2n_len);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
            s->pty_eof = true;
            return;
        }
        if (n == 0) {
            s->pty_eof = true;
            return;
        }
        s->p2n_len += (size_t)n;
    }
}

static void reap_exited_children(struct rlogind_server *srv, time_t now)
{
    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) break;
        for (size_t i = 0U; i < NU_RLOGIND_MAX_SESSIONS; ++i) {
            if (srv->sessions[i].state != RLOG_FREE && srv->sessions[i].child_pid == pid) {
                srv->sessions[i].child_exited = true;
            }
        }
        for (size_t i = 0U; i < NU_RLOGIND_MAX_REAP; ++i) {
            if (srv->pending_reap[i].pid == pid) {
                srv->pending_reap[i].pid = -1;
                srv->pending_reap[i].killed = false;
            }
        }
    }
    for (size_t i = 0U; i < NU_RLOGIND_MAX_REAP; ++i) {
        pid_t pid = srv->pending_reap[i].pid;
        if (pid > 0 && !srv->pending_reap[i].killed && now >= srv->pending_reap[i].kill_deadline) {
            (void)kill(-pid, SIGKILL);
            (void)kill(pid, SIGKILL);
            srv->pending_reap[i].killed = true;
        }
    }
}

static bool has_pending_reap(const struct rlogind_server *srv)
{
    for (size_t i = 0U; i < NU_RLOGIND_MAX_REAP; ++i) {
        if (srv->pending_reap[i].pid > 0) return true;
    }
    return false;
}

static void drain_all_pending_reap(struct rlogind_server *srv)
{
    for (int round = 0; round < 10 && has_pending_reap(srv); ++round) {
        reap_exited_children(srv, time(NULL));
        if (!has_pending_reap(srv)) return;
        (void)poll(NULL, 0U, 20);
    }
    for (size_t i = 0U; i < NU_RLOGIND_MAX_REAP; ++i) {
        pid_t pid = srv->pending_reap[i].pid;
        if (pid <= 0) continue;
        (void)kill(-pid, SIGKILL);
        (void)kill(pid, SIGKILL);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        srv->pending_reap[i].pid = -1;
        srv->pending_reap[i].killed = false;
    }
}

static bool rlogind_write_pidfile(const char *pidfile, char *tmp, size_t tmp_cap)
{
    if (pidfile == NULL || pidfile[0] == '\0') return true;
    int n = snprintf(tmp, tmp_cap, "%s.tmp.%ld", pidfile, (long)getpid());
    if (n < 0 || (size_t)n >= tmp_cap) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    char line[32];
    int ln = snprintf(line, sizeof(line), "%ld\n", (long)getpid());
    bool ok = ln > 0 && write(fd, line, (size_t)ln) == ln;
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, pidfile) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

static int rlogind_bind_listen(const char *bind_addr, uint16_t port, bool ipv6, uint16_t *bound_port)
{
    int fam = ipv6 ? AF_INET6 : AF_INET;
    int fd = socket(fam, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (ipv6 && (bind_addr == NULL || strcmp(bind_addr, "::") == 0)) {
        int zero = 0;
        (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof(zero));
    }

    if (!ipv6) {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        if (bind_addr == NULL || bind_addr[0] == '\0') {
            sa.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, bind_addr, &sa.sin_addr) != 1) {
            (void)close(fd);
            return -1;
        }
        if (bind(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) {
            (void)close(fd);
            return -1;
        }
    } else {
        struct sockaddr_in6 sa6;
        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        sa6.sin6_port = htons(port);
        if (bind_addr == NULL || bind_addr[0] == '\0') {
            sa6.sin6_addr = in6addr_any;
        } else if (inet_pton(AF_INET6, bind_addr, &sa6.sin6_addr) != 1) {
            (void)close(fd);
            return -1;
        }
        if (bind(fd, (const struct sockaddr *)&sa6, sizeof(sa6)) != 0) {
            (void)close(fd);
            return -1;
        }
    }
    if (listen(fd, NU_RLOGIND_MAX_SESSIONS) != 0) {
        (void)close(fd);
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    if (bound_port != NULL) {
        struct sockaddr_storage ss;
        socklen_t sslen = sizeof(ss);
        if (getsockname(fd, (struct sockaddr *)&ss, &sslen) == 0) {
            if (ss.ss_family == AF_INET) {
                *bound_port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
            } else if (ss.ss_family == AF_INET6) {
                *bound_port = ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
            }
        }
    }
    return fd;
}

int nu_cmd_rlogind(int argc, char **argv)
{
    uint32_t port_u32 = 2323U;
    uint32_t max_sess = 0U;
    const char *bind_addr = NULL;
    const char *pidfile = NULL;
    const char *auth_dir = "/etc";
    bool ipv6 = false;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-6") == 0) {
            ipv6 = true;
        } else if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            if (!nu_parse_u32_range(argv[++i], 0U, 65535U, &port_u32)) {
                (void)fprintf(stderr, "rlogind: invalid port\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            bind_addr = argv[++i];
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            if (!nu_parse_u32_range(argv[++i], 0U, 1000000U, &max_sess)) {
                (void)fprintf(stderr, "rlogind: invalid max sessions\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-A") == 0 && i + 1 < argc) {
            if (getuid() != geteuid()) {
                (void)fprintf(stderr, "rlogind: -A forbidden when setuid\n");
                return 2;
            }
            auth_dir = argv[++i];
        } else {
            (void)fprintf(
                stderr,
                "usage: rlogind [-p port] [-b addr] [-6] [-n max] [-P pidfile] [-A auth_dir] [-q]\n"
            );
            return 2;
        }
    }

    struct rlogind_server *srv = (struct rlogind_server *)calloc(1U, sizeof(*srv));
    if (srv == NULL) {
        (void)fprintf(stderr, "rlogind: out of memory\n");
        return 1;
    }
    srv->listen_fd = -1;
    srv->auth_dir = auth_dir;
    srv->quiet = quiet;
    srv->max_sessions = max_sess;
    for (size_t i = 0U; i < NU_RLOGIND_MAX_SESSIONS; ++i) {
        srv->sessions[i].client_fd = -1;
        srv->sessions[i].pty_fd = -1;
        srv->sessions[i].child_pid = -1;
    }
    for (size_t i = 0U; i < NU_RLOGIND_MAX_REAP; ++i) {
        srv->pending_reap[i].pid = -1;
    }

    uint16_t bound_port = (uint16_t)port_u32;
    srv->listen_fd = rlogind_bind_listen(bind_addr, (uint16_t)port_u32, ipv6, &bound_port);
    if (srv->listen_fd < 0) {
        (void)fprintf(stderr, "rlogind: bind/listen failed\n");
        free(srv);
        return 1;
    }

    rlogind_stop_flag = 0;
    rlogind_chld_flag = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = rlogind_on_term;
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = rlogind_on_chld;
    (void)sigaction(SIGCHLD, &sa, NULL);

    if (!rlogind_write_pidfile(pidfile, srv->scratch_tmp, sizeof(srv->scratch_tmp))) {
        (void)fprintf(stderr, "rlogind: failed writing pidfile\n");
        (void)close(srv->listen_fd);
        free(srv);
        return 1;
    }
    if (!quiet) {
        (void)fprintf(
            stdout, "rlogind: listening %s:%u\n",
            bind_addr != NULL ? bind_addr : (ipv6 ? "::" : "0.0.0.0"),
            (unsigned)bound_port
        );
        (void)fflush(stdout);
    }

    while (!rlogind_stop_flag) {
        time_t loop_now = time(NULL);
        if (rlogind_chld_flag || has_pending_reap(srv)) {
            rlogind_chld_flag = 0;
            reap_exited_children(srv, loop_now);
        }

        struct pollfd pfds[1 + NU_RLOGIND_MAX_SESSIONS * 2];
        int map_slot[1 + NU_RLOGIND_MAX_SESSIONS * 2];
        bool map_is_pty[1 + NU_RLOGIND_MAX_SESSIONS * 2];
        nfds_t nfds = 0U;
        size_t active = 0U;

        for (size_t i = 0U; i < NU_RLOGIND_MAX_SESSIONS; ++i) {
            if (srv->sessions[i].state != RLOG_FREE) ++active;
        }
        bool accept_more = (srv->max_sessions == 0U
                            || (srv->completed_sessions + active) < srv->max_sessions);
        if (srv->max_sessions > 0U && srv->completed_sessions >= srv->max_sessions && active == 0U) {
            break;
        }
        if (accept_more && active < NU_RLOGIND_MAX_SESSIONS) {
            pfds[nfds].fd = srv->listen_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            map_slot[nfds] = -1;
            map_is_pty[nfds] = false;
            ++nfds;
        }

        for (size_t i = 0U; i < NU_RLOGIND_MAX_SESSIONS; ++i) {
            struct rlogind_session *s = &srv->sessions[i];
            if (s->state == RLOG_FREE) continue;

            short cev = 0;
            if (!s->client_rx_eof && (s->state != RLOG_RELAY || s->n2p_len < sizeof(s->n2p))) {
                cev |= POLLIN;
            }
            if (s->p2n_len > 0U) {
                cev |= POLLOUT;
            }
            /* Always watch client_fd so POLLERR/POLLHUP are detected even after client_rx_eof. */
            pfds[nfds].fd = s->client_fd;
            pfds[nfds].events = cev;
            pfds[nfds].revents = 0;
            map_slot[nfds] = (int)i;
            map_is_pty[nfds] = false;
            ++nfds;

            if (s->state == RLOG_RELAY && s->pty_fd >= 0 && !s->pty_eof) {
                short pev = 0;
                if (s->p2n_len < sizeof(s->p2n)) pev |= POLLIN;
                if (s->n2p_len > 0U) pev |= POLLOUT;
                if (pev != 0) {
                    pfds[nfds].fd = s->pty_fd;
                    pfds[nfds].events = pev;
                    pfds[nfds].revents = 0;
                    map_slot[nfds] = (int)i;
                    map_is_pty[nfds] = true;
                    ++nfds;
                }
            }
        }

        int pr = poll(pfds, nfds, 100);
        time_t now = time(NULL);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        for (nfds_t k = 0U; k < nfds; ++k) {
            short ev = pfds[k].revents;
            if (ev == 0) continue;
            if (map_slot[k] < 0) {
                for (;;) {
                    int free_idx = -1;
                    size_t cur_active = 0U;
                    for (int idx = 0; idx < NU_RLOGIND_MAX_SESSIONS; ++idx) {
                        if (srv->sessions[idx].state == RLOG_FREE) {
                            if (free_idx < 0) free_idx = idx;
                        } else {
                            ++cur_active;
                        }
                    }
                    if (free_idx < 0
                        || (srv->max_sessions > 0U
                            && (srv->completed_sessions + cur_active) >= srv->max_sessions)) {
                        break;
                    }
                    int cfd = accept(srv->listen_fd, NULL, NULL);
                    if (cfd < 0) break;
                    (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
                    int fl = fcntl(cfd, F_GETFL, 0);
                    if (fl >= 0) (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
                    struct rlogind_session *ns = &srv->sessions[free_idx];
                    memset(ns, 0, sizeof(*ns));
                    ns->state = RLOG_AUTH_USER;
                    ns->client_fd = cfd;
                    ns->pty_fd = -1;
                    ns->child_pid = -1;
                    ns->counted = true;
                    ns->auth_deadline = now + NU_RLOGIND_AUTH_TIMEOUT_SECS;
                    nu_telnet_filter_init(&ns->tfilter);
                    buf_queue_p2n(ns, "micros remote login\r\nlogin: ", 28U);
                    session_flush_p2n(srv, ns, now);
                }
            } else {
                struct rlogind_session *s = &srv->sessions[map_slot[k]];
                if (s->state == RLOG_FREE) continue;
                if (!map_is_pty[k]) {
                    if ((ev & POLLERR) != 0) {
                        session_close(srv, s, true, now);
                        continue;
                    }
                    if ((ev & (POLLIN | POLLHUP)) != 0 && !s->client_rx_eof) {
                        session_read_client(srv, s, now);
                        if (s->state == RLOG_FREE) continue;
                    }
                    if (s->state == RLOG_RELAY && s->n2p_len > 0U) {
                        session_flush_n2p(s);
                    }
                    if (s->p2n_len > 0U) {
                        session_flush_p2n(srv, s, now);
                        if (s->state == RLOG_FREE) continue;
                    }
                } else {
                    if ((ev & (POLLIN | POLLHUP | POLLERR)) != 0) {
                        size_t prev_p2n = s->p2n_len;

                        session_read_pty(s);
                        if (s->p2n_len > prev_p2n && s->eof_deadline != 0) {
                            s->eof_deadline = now + NU_RLOGIND_EOF_GRACE_SECS;
                        }
                        if (s->p2n_len > 0U) {
                            session_flush_p2n(srv, s, now);
                            if (s->state == RLOG_FREE) continue;
                        }
                    }
                    if ((ev & POLLOUT) != 0 && s->n2p_len > 0U) {
                        session_flush_n2p(s);
                    }
                }
            }
        }

        reap_exited_children(srv, now);
        for (size_t i = 0U; i < NU_RLOGIND_MAX_SESSIONS; ++i) {
            struct rlogind_session *s = &srv->sessions[i];
            if (s->state == RLOG_FREE) continue;
            if (s->state == RLOG_RELAY && s->client_rx_eof && s->n2p_len == 0U
                && !s->sent_eof && !s->pty_eof && s->pty_fd >= 0) {
                static const uint8_t eof_ch = 0x04U; /* Canonical VEOF */
                buf_queue_n2p(s, &eof_ch, 1U);
                s->sent_eof = true;
                if (s->eof_deadline == 0) {
                    s->eof_deadline = now + NU_RLOGIND_EOF_GRACE_SECS;
                }
                session_flush_n2p(s);
            }
            if (s->state == RLOG_RELAY && s->child_exited && !s->pty_eof && s->pty_fd >= 0) {
                session_read_pty(s);
            }
            if (s->p2n_len > 0U) {
                session_flush_p2n(srv, s, now);
                if (s->state == RLOG_FREE) continue;
            }
            if (s->pty_eof && s->p2n_len == 0U) {
                session_close(srv, s, false, now);
                continue;
            }
            if (s->state == RLOG_RELAY && s->client_rx_eof && s->eof_deadline != 0
                && now >= s->eof_deadline) {
                session_close(srv, s, true, now);
                continue;
            }
            if ((s->state == RLOG_AUTH_USER || s->state == RLOG_AUTH_PASS)
                && now >= s->auth_deadline) {
                session_close(srv, s, false, now);
            }
        }
    }

    time_t end_now = time(NULL);
    for (size_t i = 0U; i < NU_RLOGIND_MAX_SESSIONS; ++i) {
        if (srv->sessions[i].state != RLOG_FREE) {
            session_close(srv, &srv->sessions[i], true, end_now);
        }
    }
    drain_all_pending_reap(srv);
    if (srv->listen_fd >= 0) {
        (void)close(srv->listen_fd);
    }
    if (pidfile != NULL && pidfile[0] != '\0') {
        (void)unlink(pidfile);
    }
    free(srv);
    return 0;
}
