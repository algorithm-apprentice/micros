#define _XOPEN_SOURCE 700

#include "user/posix_tool_utils/tu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum {
    SYSLOGD_MAX_RULES = 32,
    SYSLOGD_MAX_TARGETS = 16,
    SYSLOGD_DEFAULT_ROTATE = 65536,
    SYSLOGD_DGRAM_MAX = 1536,
};

static volatile sig_atomic_t syslogd_stop_flag;
static volatile sig_atomic_t syslogd_reload_flag;

static void syslogd_on_stop(int sig)
{
    (void)sig;
    syslogd_stop_flag = 1;
}

static void syslogd_on_hup(int sig)
{
    (void)sig;
    syslogd_reload_flag = 1;
}

static bool ci_eq_len(const char *a, size_t alen, const char *b)
{
    if (strlen(b) != alen) return false;
    for (size_t i = 0U; i < alen; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

static int lookup_facility(const char *s, size_t len)
{
    static const struct { const char *name; int code; } k_fac[] = {
        {"kern", 0}, {"user", 1}, {"mail", 2}, {"daemon", 3},
        {"auth", 4}, {"syslog", 5}, {"lpr", 6}, {"news", 7},
        {"uucp", 8}, {"cron", 9}, {"authpriv", 10}, {"ftp", 11},
        {"local0", 16}, {"local1", 17}, {"local2", 18}, {"local3", 19},
        {"local4", 20}, {"local5", 21}, {"local6", 22}, {"local7", 23},
    };

    for (size_t i = 0U; i < sizeof(k_fac) / sizeof(k_fac[0]); ++i) {
        if (ci_eq_len(s, len, k_fac[i].name)) return k_fac[i].code;
    }
    return -1;
}

static int lookup_severity(const char *s, size_t len)
{
    static const struct { const char *name; int code; } k_sev[] = {
        {"emerg", 0}, {"panic", 0}, {"alert", 1}, {"crit", 2},
        {"err", 3}, {"error", 3}, {"warning", 4}, {"warn", 4},
        {"notice", 5}, {"info", 6}, {"debug", 7}, {"*", 7},
    };

    if (ci_eq_len(s, len, "none")) return -2;
    for (size_t i = 0U; i < sizeof(k_sev) / sizeof(k_sev[0]); ++i) {
        if (ci_eq_len(s, len, k_sev[i].name)) return k_sev[i].code;
    }
    return -1;
}

bool tu_syslog_parse_pri(
    const char *msg,
    size_t len,
    int *fac_out,
    int *sev_out,
    const char **body_out
)
{
    if (msg == NULL || fac_out == NULL || sev_out == NULL || body_out == NULL) {
        return false;
    }
    *fac_out = 1; /* LOG_USER */
    *sev_out = 5; /* LOG_NOTICE */
    *body_out = msg;
    if (len < 3U || msg[0] != '<') {
        return true;
    }
    size_t i = 1U;
    unsigned pri = 0U;

    while (i < len && i <= 4U && isdigit((unsigned char)msg[i])) {
        pri = pri * 10U + (unsigned)(msg[i] - '0');
        ++i;
    }
    if (i > 1U && i < len && msg[i] == '>' && pri <= 191U) {
        *fac_out = (int)(pri >> 3);
        *sev_out = (int)(pri & 7U);
        *body_out = msg + i + 1U;
    }
    return true;
}

bool tu_syslog_parse_conf_line(const char *line, struct tu_syslog_rule *out)
{
    if (line == NULL || out == NULL) return false;
    memset(out, 0, sizeof(*out));
    const char *p = line;

    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0' || *p == '#' || *p == '\n' || *p == '\r') return false;

    /* Parse selector token */
    const char *sel = p;

    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') ++p;
    size_t sel_len = (size_t)(p - sel);

    while (*p == ' ' || *p == '\t') ++p;
    const char *dst = p;

    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '#') ++p;
    size_t dst_len = (size_t)(p - dst);

    if (sel_len == 0U || dst_len == 0U || dst[0] != '/' || dst_len >= sizeof(out->target)) {
        return false;
    }
    /* Reject path traversal segments in target path */
    for (size_t i = 0U; i + 1U < dst_len; ++i) {
        if (dst[i] == '.' && dst[i + 1U] == '.'
            && (i == 0U || dst[i - 1U] == '/')
            && (i + 2U == dst_len || dst[i + 2U] == '/')) {
            return false;
        }
    }

    const char *dot = memchr(sel, '.', sel_len);

    if (dot == NULL || dot == sel || dot + 1 == sel + sel_len) {
        return false;
    }
    const char *sev_p = dot + 1;
    size_t sev_len = (size_t)((sel + sel_len) - sev_p);
    int sev = lookup_severity(sev_p, sev_len);

    if (sev == -1) return false;
    out->max_sev = (sev == -2) ? -1 : sev;

    const char *fp = sel;
    const char *fend = dot;
    uint32_t mask = 0U;

    if (fend == fp || fend[-1] == ',') return false;
    while (fp < fend) {
        const char *cm = memchr(fp, ',', (size_t)(fend - fp));
        const char *tok_end = (cm != NULL) ? cm : fend;
        size_t tlen = (size_t)(tok_end - fp);

        if (tlen == 1U && fp[0] == '*') {
            mask = UINT32_C(0x00ffffff);
        } else {
            int f = lookup_facility(fp, tlen);

            if (f < 0 || f > 23) return false;
            mask |= (UINT32_C(1) << (unsigned)f);
        }
        fp = (cm != NULL) ? (cm + 1) : fend;
    }
    if (mask == 0U) return false;
    out->fac_mask = mask;
    memcpy(out->target, dst, dst_len);
    out->target[dst_len] = '\0';
    return true;
}

struct syslogd_target {
    char path[256];
    int fd;
};

struct syslogd_state {
    struct tu_syslog_rule rules[SYSLOGD_MAX_RULES];
    size_t nrules;
    struct syslogd_target targets[SYSLOGD_MAX_TARGETS];
    size_t ntargets;
    uint64_t rotate_bytes;
    char hostname[64];
    char dgram[SYSLOGD_DGRAM_MAX];
    char out_line[SYSLOGD_DGRAM_MAX + 160];
    char tmp_path[280];
};

static void syslogd_close_targets(struct syslogd_state *st)
{
    for (size_t i = 0U; i < st->ntargets; ++i) {
        if (st->targets[i].fd >= 0) {
            (void)close(st->targets[i].fd);
            st->targets[i].fd = -1;
        }
    }
    st->ntargets = 0U;
}

static __attribute__((noinline)) void syslogd_load_hostname(struct syslogd_state *st)
{
    (void)snprintf(st->hostname, sizeof(st->hostname), "micros");
    int fd = open("/etc/hostname", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) return;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);

    (void)close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    size_t l = (size_t)n;

    while (l > 0U && (buf[l - 1U] == '\n' || buf[l - 1U] == '\r' || buf[l - 1U] == ' ')) {
        buf[--l] = '\0';
    }
    if (l > 0U) {
        (void)snprintf(st->hostname, sizeof(st->hostname), "%s", buf);
    }
}

static __attribute__((noinline)) void syslogd_load_conf(struct syslogd_state *st, const char *conf_path)
{
    syslogd_close_targets(st);
    st->nrules = 0U;
    int fd = open(conf_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat sb;

    if (fd >= 0 && fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode)) {
        FILE *fp = fdopen(fd, "r");

        if (fp != NULL) {
            while (st->nrules < SYSLOGD_MAX_RULES
                   && fgets(st->dgram, (int)sizeof(st->dgram), fp) != NULL) {
                if (tu_syslog_parse_conf_line(st->dgram, &st->rules[st->nrules])) {
                    ++st->nrules;
                }
            }
            (void)fclose(fp);
            fd = -1;
        }
    }
    if (fd >= 0) (void)close(fd);
    if (st->nrules == 0U) {
        /* Safe fallback if /etc/syslog.conf is absent */
        st->rules[0].fac_mask = UINT32_C(0x00ffffff);
        st->rules[0].max_sev = 7;
        (void)snprintf(st->rules[0].target, sizeof(st->rules[0].target), "/var/log/messages");
        st->nrules = 1U;
    }
}

static int syslogd_open_target_fd(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0640);

    if (fd < 0) return -1;
    struct stat sb;

    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static void syslogd_write_target(struct syslogd_state *st, const char *path, const char *line, size_t len)
{
    size_t idx = st->ntargets;

    for (size_t i = 0U; i < st->ntargets; ++i) {
        if (strcmp(st->targets[i].path, path) == 0) {
            idx = i;
            break;
        }
    }
    if (idx == st->ntargets) {
        if (st->ntargets >= SYSLOGD_MAX_TARGETS) return;
        (void)snprintf(st->targets[idx].path, sizeof(st->targets[idx].path), "%s", path);
        st->targets[idx].fd = -1;
        ++st->ntargets;
    }
    if (st->targets[idx].fd < 0) {
        st->targets[idx].fd = syslogd_open_target_fd(path);
        if (st->targets[idx].fd < 0) return;
    }
    if (st->rotate_bytes > 0U) {
        struct stat sb;

        if (fstat(st->targets[idx].fd, &sb) == 0 && sb.st_size > 0
            && (uint64_t)sb.st_size + (uint64_t)len > st->rotate_bytes) {
            int rn = snprintf(st->tmp_path, sizeof(st->tmp_path), "%s.1", path);

            (void)close(st->targets[idx].fd);
            st->targets[idx].fd = -1;
            if (rn > 0 && (size_t)rn < sizeof(st->tmp_path)) {
                (void)rename(path, st->tmp_path);
            }
            st->targets[idx].fd = syslogd_open_target_fd(path);
            if (st->targets[idx].fd < 0) return;
        }
    }
    (void)tu_write_fd(st->targets[idx].fd, (const uint8_t *)line, len);
}

static __attribute__((noinline)) void syslogd_route_dgram(struct syslogd_state *st, size_t n)
{
    st->dgram[n] = '\0';
    int fac = 1, sev = 5;
    const char *body = st->dgram;

    (void)tu_syslog_parse_pri(st->dgram, n, &fac, &sev, &body);
    size_t blen = (size_t)((st->dgram + n) - body);

    while (blen > 0U && (body[blen - 1U] == '\n' || body[blen - 1U] == '\r' || body[blen - 1U] == '\0')) {
        --blen;
    }
    time_t now = time(NULL);
    struct tm tmb;

    memset(&tmb, 0, sizeof(tmb));
    (void)gmtime_r(&now, &tmb);
    int hlen = snprintf(
        st->out_line, sizeof(st->out_line) - 2U,
        "%04d-%02d-%02d %02d:%02d:%02d %s ",
        tmb.tm_year + 1900, tmb.tm_mon + 1, tmb.tm_mday,
        tmb.tm_hour, tmb.tm_min, tmb.tm_sec,
        st->hostname
    );

    if (hlen < 0) return;
    size_t pos = (size_t)hlen;

    for (size_t i = 0U; i < blen && pos + 2U < sizeof(st->out_line); ++i) {
        unsigned char ch = (unsigned char)body[i];

        st->out_line[pos++] = (ch >= 0x20U && ch < 0x7fU) ? (char)ch : ' ';
    }
    st->out_line[pos++] = '\n';
    st->out_line[pos] = '\0';

    /* Deduplicate per-target writes so a message matching multiple rules is written once per file. */
    uint32_t fbit = (fac >= 0 && fac <= 23) ? (UINT32_C(1) << (unsigned)fac) : 0U;
    const char *written[SYSLOGD_MAX_TARGETS];
    size_t nwritten = 0U;

    for (size_t i = 0U; i < st->nrules; ++i) {
        if ((st->rules[i].fac_mask & fbit) == 0U) continue;
        if (st->rules[i].max_sev < 0 || sev > st->rules[i].max_sev) continue;
        bool suppressed = false;

        for (size_t s = 0U; s < st->nrules; ++s) {
            if (st->rules[s].max_sev < 0
                && (st->rules[s].fac_mask & fbit) != 0U
                && strcmp(st->rules[s].target, st->rules[i].target) == 0) {
                suppressed = true;
                break;
            }
        }
        if (suppressed) continue;
        bool dup = false;

        for (size_t w = 0U; w < nwritten; ++w) {
            if (strcmp(written[w], st->rules[i].target) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        syslogd_write_target(st, st->rules[i].target, st->out_line, pos);
        if (nwritten < SYSLOGD_MAX_TARGETS) {
            written[nwritten++] = st->rules[i].target;
        }
    }
}

static uint64_t syslogd_nonce(uint32_t attempt)
{
    uint64_t v = 0U;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

    if (fd >= 0) {
        ssize_t n = read(fd, &v, sizeof(v));

        (void)close(fd);
        if (n == (ssize_t)sizeof(v)) return v ^ ((uint64_t)attempt << 32);
    }
    struct timespec ts;

    memset(&ts, 0, sizeof(ts));
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((uint64_t)ts.tv_sec * UINT64_C(1000000007)) ^ (uint64_t)ts.tv_nsec
        ^ ((uint64_t)getpid() << 17) ^ ((uint64_t)attempt * UINT64_C(0x9e3779b97f4a7c15));
}

static bool write_pidfile_safe(const char *pidfile, char *tmp, size_t tmp_cap)
{
    if (pidfile == NULL || pidfile[0] == '\0') return true;
    int fd = -1;

    for (uint32_t attempt = 0U; attempt < 16U; ++attempt) {
        uint64_t nonce = syslogd_nonce(attempt);
        int tn = snprintf(
            tmp, tmp_cap, "%s.tmp.%lu.%08lx",
            pidfile, (unsigned long)getpid(), (unsigned long)(nonce & 0xffffffffUL)
        );

        if (tn < 0 || (size_t)tn >= tmp_cap) return false;
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) return false;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%lu\n", (unsigned long)getpid());
    bool ok = n > 0 && tu_write_fd(fd, (const uint8_t *)buf, (size_t)n);

    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, pidfile) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

static bool parse_u64_str(const char *s, uint64_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

int tu_cmd_syslogd(int argc, char **argv)
{
    const char *sock_path = "/var/run/log";
    const char *conf_path = "/etc/syslog.conf";
    const char *pidfile = NULL;
    uint64_t rotate_bytes = SYSLOGD_DEFAULT_ROTATE;
    uint64_t max_msgs = 0U;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            conf_path = argv[++i];
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-R") == 0 && i + 1 < argc) {
            if (!parse_u64_str(argv[++i], &rotate_bytes)) {
                (void)fprintf(stderr, "syslogd: invalid -R size\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            if (!parse_u64_str(argv[++i], &max_msgs)) {
                (void)fprintf(stderr, "syslogd: invalid -n count\n");
                return 2;
            }
        } else {
            (void)fprintf(
                stderr,
                "usage: syslogd [-s sock] [-f conf] [-P pidfile] [-R rotate_bytes] [-n max] [-q]\n"
            );
            return 2;
        }
    }

    struct sockaddr_un sa;
    size_t splen = strlen(sock_path);

    if (splen == 0U || splen >= sizeof(sa.sun_path)) {
        (void)fprintf(stderr, "syslogd: invalid socket path\n");
        return 1;
    }
    struct stat sst;

    if (lstat(sock_path, &sst) == 0) {
        if (!S_ISSOCK(sst.st_mode)) {
            (void)fprintf(stderr, "syslogd: refusing to overwrite non-socket '%s'\n", sock_path);
            return 1;
        }
        (void)unlink(sock_path);
    }

    int sfd = socket(AF_UNIX, SOCK_DGRAM, 0);

    if (sfd < 0) {
        (void)fprintf(stderr, "syslogd: socket failed: %s\n", strerror(errno));
        return 1;
    }
    (void)fcntl(sfd, F_SETFD, FD_CLOEXEC);
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, sock_path, splen + 1U);
    mode_t prev_umask = umask(0111);
    int bind_rc = bind(sfd, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa));
    int bind_err = errno;

    (void)umask(prev_umask);
    if (bind_rc != 0) {
        (void)fprintf(stderr, "syslogd: bind '%s' failed: %s\n", sock_path, strerror(bind_err));
        (void)close(sfd);
        return 1;
    }

    struct syslogd_state *st = (struct syslogd_state *)calloc(1U, sizeof(*st));

    if (st == NULL) {
        (void)close(sfd);
        (void)unlink(sock_path);
        return 1;
    }
    st->rotate_bytes = rotate_bytes;
    syslogd_load_hostname(st);
    syslogd_load_conf(st, conf_path);

    syslogd_stop_flag = 0;
    syslogd_reload_flag = 0;
    struct sigaction sa_sig;

    memset(&sa_sig, 0, sizeof(sa_sig));
    sa_sig.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &sa_sig, NULL);
    sa_sig.sa_handler = syslogd_on_stop;
    (void)sigaction(SIGTERM, &sa_sig, NULL);
    (void)sigaction(SIGINT, &sa_sig, NULL);
    sa_sig.sa_handler = syslogd_on_hup;
    (void)sigaction(SIGHUP, &sa_sig, NULL);

    if (!write_pidfile_safe(pidfile, st->tmp_path, sizeof(st->tmp_path))) {
        (void)fprintf(stderr, "syslogd: failed writing pidfile\n");
        syslogd_close_targets(st);
        free(st);
        (void)close(sfd);
        (void)unlink(sock_path);
        return 1;
    }
    if (!quiet) {
        (void)fprintf(stdout, "syslogd: listening %s rules=%zu\n", sock_path, st->nrules);
        (void)fflush(stdout);
    }

    uint64_t processed = 0U;

    while (!syslogd_stop_flag) {
        if (syslogd_reload_flag) {
            syslogd_reload_flag = 0;
            syslogd_load_hostname(st);
            syslogd_load_conf(st, conf_path);
        }
        if (max_msgs > 0U && processed >= max_msgs) {
            break;
        }
        struct pollfd pfd = {.fd = sfd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1U, 200);

        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0 || (pfd.revents & POLLIN) == 0) {
            continue;
        }
        ssize_t n = recv(sfd, st->dgram, sizeof(st->dgram) - 1U, 0);

        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (n == 0) {
            continue;
        }
        syslogd_route_dgram(st, (size_t)n);
        ++processed;
    }

    syslogd_close_targets(st);
    free(st);
    (void)close(sfd);
    (void)unlink(sock_path);
    if (pidfile != NULL && pidfile[0] != '\0') {
        (void)unlink(pidfile);
    }
    return 0;
}
