#define _XOPEN_SOURCE 700

#include "user/posix_tool_utils/tu_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

enum {
    CROND_MAX_JOBS = 8,
    CROND_MAX_GROUPS = 16,
    CROND_MAX_ENTRIES = 64,
    CROND_LINE_MAX = 512,
    CROND_FILE_MAX = 32768,
};

static volatile sig_atomic_t crond_stop_flag;

static void crond_on_stop(int sig)
{
    (void)sig;
    crond_stop_flag = 1;
}

/* ==================== POSIX / Vixie Cron Expression Engine ==================== */

static bool ci_eq(const char *a, size_t n, const char *b)
{
    if (strlen(b) != n) return false;
    for (size_t i = 0U; i < n; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

static bool parse_cron_atom(
    const char *s,
    size_t len,
    int min_v,
    int max_v,
    bool is_mon,
    bool is_dow,
    bool norm_dow7,
    int *out
)
{
    static const char *k_mons[12] = {
        "jan", "feb", "mar", "apr", "may", "jun",
        "jul", "aug", "sep", "oct", "nov", "dec"
    };
    static const char *k_dows[7] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};

    if (len == 0U) return false;
    if (is_mon && len == 3U) {
        for (int i = 0; i < 12; ++i) {
            if (ci_eq(s, 3U, k_mons[i])) { *out = i + 1; return true; }
        }
    }
    if (is_dow && len == 3U) {
        for (int i = 0; i < 7; ++i) {
            if (ci_eq(s, 3U, k_dows[i])) { *out = i; return true; }
        }
    }
    int acc = 0;
    int hi_lim = is_dow ? 7 : max_v;

    for (size_t i = 0U; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        acc = acc * 10 + (int)(s[i] - '0');
        if (acc > hi_lim) return false;
    }
    if (is_dow && acc == 7 && norm_dow7) {
        acc = 0;
    }
    if (acc < min_v || acc > hi_lim) return false;
    *out = acc;
    return true;
}

static bool parse_cron_field(
    const char *s,
    size_t len,
    int min_v,
    int max_v,
    bool is_mon,
    bool is_dow,
    uint64_t *mask_out,
    bool *is_star_out
)
{
    if (len == 0U || s[len - 1U] == ',') return false;
    uint64_t mask = 0U;
    bool star_only = (len == 1U && s[0] == '*');
    const char *p = s;
    const char *end = s + len;

    while (p < end) {
        const char *cm = memchr(p, ',', (size_t)(end - p));
        const char *item_end = (cm != NULL) ? cm : end;
        size_t ilen = (size_t)(item_end - p);

        if (ilen == 0U) return false;
        const char *sl = memchr(p, '/', ilen);
        int step = 1;
        size_t range_len = ilen;

        if (sl != NULL) {
            const char *sp = sl + 1;
            size_t slen = (size_t)(item_end - sp);

            if (slen == 0U) return false;
            int sv = 0;

            for (size_t i = 0U; i < slen; ++i) {
                if (sp[i] < '0' || sp[i] > '9') return false;
                sv = sv * 10 + (int)(sp[i] - '0');
                if (sv > max_v + 1) return false;
            }
            if (sv <= 0) return false;
            step = sv;
            range_len = (size_t)(sl - p);
        }
        int lo = 0, hi = 0;

        if (range_len == 1U && p[0] == '*') {
            lo = min_v;
            hi = max_v;
        } else {
            const char *dash = memchr(p, '-', range_len);

            if (dash != NULL) {
                if (!parse_cron_atom(p, (size_t)(dash - p), min_v, max_v, is_mon, is_dow, false, &lo)) {
                    return false;
                }
                const char *hp = dash + 1;
                size_t hlen = (size_t)((p + range_len) - hp);

                if (!parse_cron_atom(hp, hlen, min_v, max_v, is_mon, is_dow, false, &hi)) {
                    return false;
                }
                /* Allow "fri-sun" where sun=0 maps to 7 for range upper bound; keep "0-7" & "5-7" intact */
                if (is_dow && hi == 0 && lo > 0 && ci_eq(hp, hlen, "sun")) {
                    hi = 7;
                }
                if (is_dow && lo == 7 && hi == 7) {
                    lo = 0;
                    hi = 0;
                }
                if (lo > hi) return false;
            } else {
                if (!parse_cron_atom(p, range_len, min_v, max_v, is_mon, is_dow, true, &lo)) {
                    return false;
                }
                hi = (sl != NULL) ? max_v : lo;
            }
        }
        for (int v = lo; v <= hi; v += step) {
            int bit = (is_dow && v == 7) ? 0 : v;

            mask |= (UINT64_C(1) << (unsigned)bit);
        }
        p = (cm != NULL) ? (cm + 1) : end;
    }
    if (mask == 0U) return false;
    *mask_out = mask;
    if (is_star_out != NULL) *is_star_out = star_only;
    return true;
}

bool tu_cron_parse_line(const char *line, struct tu_cron_entry *out)
{
    if (line == NULL || out == NULL) return false;
    memset(out, 0, sizeof(*out));
    const char *p = line;

    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0' || *p == '#' || *p == '\n' || *p == '\r') return false;

    if (*p == '@') {
        const char *st = p;

        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') ++p;
        size_t sl = (size_t)(p - st);

        if (ci_eq(st, sl, "@reboot")) {
            out->is_reboot = true;
        } else if (ci_eq(st, sl, "@hourly")) {
            out->min_mask = UINT64_C(1) << 0;
            out->hour_mask = (UINT32_C(1) << 24) - 1U;
            out->dom_mask = ((UINT32_C(1) << 31) - 1U) << 1;
            out->mon_mask = (uint16_t)(((1U << 12) - 1U) << 1);
            out->dow_mask = 0x7fU;
            out->dom_star = true;
            out->dow_star = true;
        } else if (ci_eq(st, sl, "@daily") || ci_eq(st, sl, "@midnight")) {
            out->min_mask = UINT64_C(1) << 0;
            out->hour_mask = UINT32_C(1) << 0;
            out->dom_mask = ((UINT32_C(1) << 31) - 1U) << 1;
            out->mon_mask = (uint16_t)(((1U << 12) - 1U) << 1);
            out->dow_mask = 0x7fU;
            out->dom_star = true;
            out->dow_star = true;
        } else if (ci_eq(st, sl, "@weekly")) {
            out->min_mask = UINT64_C(1) << 0;
            out->hour_mask = UINT32_C(1) << 0;
            out->dom_mask = ((UINT32_C(1) << 31) - 1U) << 1;
            out->mon_mask = (uint16_t)(((1U << 12) - 1U) << 1);
            out->dow_mask = 1U;
            out->dom_star = true;
            out->dow_star = false;
        } else if (ci_eq(st, sl, "@monthly")) {
            out->min_mask = UINT64_C(1) << 0;
            out->hour_mask = UINT32_C(1) << 0;
            out->dom_mask = UINT32_C(1) << 1;
            out->mon_mask = (uint16_t)(((1U << 12) - 1U) << 1);
            out->dow_mask = 0x7fU;
            out->dom_star = false;
            out->dow_star = true;
        } else if (ci_eq(st, sl, "@yearly") || ci_eq(st, sl, "@annually")) {
            out->min_mask = UINT64_C(1) << 0;
            out->hour_mask = UINT32_C(1) << 0;
            out->dom_mask = UINT32_C(1) << 1;
            out->mon_mask = (uint16_t)(1U << 1);
            out->dow_mask = 0x7fU;
            out->dom_star = false;
            out->dow_star = true;
        } else {
            return false;
        }
    } else {
        const char *f[5];
        size_t fl[5];

        for (int k = 0; k < 5; ++k) {
            while (*p == ' ' || *p == '\t') ++p;
            if (*p == '\0' || *p == '\n' || *p == '\r') return false;
            f[k] = p;
            while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') ++p;
            fl[k] = (size_t)(p - f[k]);
        }
        uint64_t m0 = 0U, m1 = 0U, m2 = 0U, m3 = 0U, m4 = 0U;

        if (!parse_cron_field(f[0], fl[0], 0, 59, false, false, &m0, NULL)
            || !parse_cron_field(f[1], fl[1], 0, 23, false, false, &m1, NULL)
            || !parse_cron_field(f[2], fl[2], 1, 31, false, false, &m2, &out->dom_star)
            || !parse_cron_field(f[3], fl[3], 1, 12, true, false, &m3, NULL)
            || !parse_cron_field(f[4], fl[4], 0, 6, false, true, &m4, &out->dow_star)) {
            return false;
        }
        out->min_mask = m0;
        out->hour_mask = (uint32_t)m1;
        out->dom_mask = (uint32_t)m2;
        out->mon_mask = (uint16_t)m3;
        out->dow_mask = (uint8_t)m4;
    }

    while (*p == ' ' || *p == '\t') ++p;
    size_t clen = strlen(p);

    while (clen > 0U && (p[clen - 1U] == '\n' || p[clen - 1U] == '\r')) {
        --clen;
    }
    if (clen == 0U || clen >= sizeof(out->cmd)) return false;
    memcpy(out->cmd, p, clen);
    out->cmd[clen] = '\0';
    return true;
}

bool tu_cron_match_tm(const struct tu_cron_entry *e, const struct tm *tm)
{
    if (e == NULL || tm == NULL || e->is_reboot) return false;
    if (tm->tm_min < 0 || tm->tm_min > 59 || tm->tm_hour < 0 || tm->tm_hour > 23
        || tm->tm_mday < 1 || tm->tm_mday > 31 || tm->tm_mon < 0 || tm->tm_mon > 11
        || tm->tm_wday < 0 || tm->tm_wday > 6) {
        return false;
    }
    if ((e->min_mask & (UINT64_C(1) << (unsigned)tm->tm_min)) == 0U) return false;
    if ((e->hour_mask & (UINT32_C(1) << (unsigned)tm->tm_hour)) == 0U) return false;
    if ((e->mon_mask & (uint16_t)(1U << (unsigned)(tm->tm_mon + 1))) == 0U) return false;

    bool dom_ok = (e->dom_mask & (UINT32_C(1) << (unsigned)tm->tm_mday)) != 0U;
    bool dow_ok = (e->dow_mask & (uint8_t)(1U << (unsigned)tm->tm_wday)) != 0U;

    /* Vixie/POSIX cron rule: if both DOM and DOW are restricted, match if EITHER matches. */
    if (!e->dom_star && !e->dow_star) {
        return dom_ok || dow_ok;
    }
    return dom_ok && dow_ok;
}

/* ==================== Account & Privilege Helpers ==================== */

struct cron_acct {
    char name[64];
    uid_t uid;
    gid_t gid;
    char home[128];
    char shell[64];
};

static bool valid_username(const char *u)
{
    if (u == NULL || u[0] == '\0' || strlen(u) >= 64U) return false;
    if (strcmp(u, ".") == 0 || strcmp(u, "..") == 0) return false;
    for (const char *p = u; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;

        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

static bool parse_u32_simple(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

static FILE *cron_fopen_nofollow(const char *path, int *err_out)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) {
        if (err_out != NULL) *err_out = errno;
        return NULL;
    }
    struct stat sb;

    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        (void)close(fd);
        if (err_out != NULL) *err_out = EINVAL;
        return NULL;
    }
    FILE *fp = fdopen(fd, "r");

    if (fp == NULL) {
        int e = errno;

        (void)close(fd);
        if (err_out != NULL) *err_out = e;
        return NULL;
    }
    if (err_out != NULL) *err_out = 0;
    return fp;
}

static uint64_t cron_nonce(uint32_t attempt)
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
    v = ((uint64_t)ts.tv_sec * UINT64_C(1000000007)) ^ (uint64_t)ts.tv_nsec
        ^ ((uint64_t)getpid() << 17) ^ ((uint64_t)attempt * UINT64_C(0x9e3779b97f4a7c15));
    return v;
}

static __attribute__((noinline)) bool cron_lookup_passwd(
    const char *auth_dir,
    const char *user,
    struct cron_acct *out
)
{
    if (!valid_username(user)) return false;
    char path[192];

    if (snprintf(path, sizeof(path), "%s/passwd", auth_dir) >= (int)sizeof(path)) return false;
    FILE *fp = cron_fopen_nofollow(path, NULL);

    if (fp == NULL) return false;
    char line[256];
    bool found = false;

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) line[--l] = '\0';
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
        uint32_t uid = 0U, gid = 0U;

        if (nf == 7U && strcmp(f[0], user) == 0
            && parse_u32_simple(f[2], &uid) && parse_u32_simple(f[3], &gid)) {
            memset(out, 0, sizeof(*out));
            (void)snprintf(out->name, sizeof(out->name), "%s", f[0]);
            out->uid = (uid_t)uid;
            out->gid = (gid_t)gid;
            (void)snprintf(out->home, sizeof(out->home), "%s", f[5][0] ? f[5] : "/");
            (void)snprintf(out->shell, sizeof(out->shell), "%s", f[6][0] ? f[6] : "/bin/sh");
            found = true;
            break;
        }
    }
    (void)fclose(fp);
    return found;
}

static __attribute__((noinline)) bool cron_account_locked(const char *auth_dir, const char *user)
{
    /* Root starts with "!" on fresh boot; permit root cronjobs. */
    if (strcmp(user, "root") == 0) return false;
    char path[192];

    if (snprintf(path, sizeof(path), "%s/shadow", auth_dir) >= (int)sizeof(path)) return true;
    int open_err = 0;
    FILE *fp = cron_fopen_nofollow(path, &open_err);

    if (fp == NULL) {
        /* Fail closed for root crond; permit unprivileged crond only on EACCES. */
        return !(geteuid() != 0 && open_err == EACCES);
    }
    char line[256];
    bool locked = false;

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        char *c1 = strchr(line, ':');

        if (c1 == NULL) continue;
        *c1 = '\0';
        if (strcmp(line, user) == 0) {
            char *h = c1 + 1;
            char *c2 = strchr(h, ':');

            if (c2 != NULL) *c2 = '\0';
            if (h[0] == '\0' || h[0] == '!' || h[0] == '*') {
                locked = true;
            }
            break;
        }
    }
    (void)fclose(fp);
    return locked;
}

static __attribute__((noinline)) size_t cron_collect_groups(
    const char *auth_dir,
    const char *user,
    gid_t primary_gid,
    gid_t out[CROND_MAX_GROUPS]
)
{
    long sys_max = sysconf(_SC_NGROUPS_MAX);
    size_t cap = (sys_max <= 0)
        ? 8U
        : ((sys_max < (long)CROND_MAX_GROUPS) ? (size_t)sys_max : (size_t)CROND_MAX_GROUPS);
    size_t n = 0U;

    out[n++] = primary_gid;
    char path[192];

    if (snprintf(path, sizeof(path), "%s/group", auth_dir) >= (int)sizeof(path)) return n;
    FILE *fp = cron_fopen_nofollow(path, NULL);

    if (fp == NULL) return n;
    char line[256];

    while (n < cap && fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) line[--l] = '\0';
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

        if (nf != 4U || !parse_u32_simple(f[2], &gid_u)) continue;
        char *m = f[3];

        while (*m != '\0') {
            char *cm = strchr(m, ',');

            if (cm != NULL) *cm = '\0';
            if (strcmp(m, user) == 0) {
                gid_t g = (gid_t)gid_u;
                bool dup = false;

                for (size_t i = 0U; i < n; ++i) {
                    if (out[i] == g) { dup = true; break; }
                }
                if (!dup && n < cap) out[n++] = g;
                break;
            }
            if (cm == NULL) break;
            m = cm + 1;
        }
    }
    (void)fclose(fp);
    return n;
}

static void cron_audit_log(const char *sock_path, const char *user, const char *cmd)
{
    const char *sp = sock_path;

    if (sp == NULL || sp[0] == '\0') {
        sp = getenv("MICROS_SYSLOG_SOCK");
    }
    if (sp == NULL || sp[0] == '\0') {
        sp = "/var/run/log";
    }
    struct sockaddr_un sa;
    size_t splen = strlen(sp);

    if (splen > 0U && splen < sizeof(sa.sun_path)) {
        int s = socket(AF_UNIX, SOCK_DGRAM, 0);

        if (s >= 0) {
            (void)fcntl(s, F_SETFD, FD_CLOEXEC);
            int fl = fcntl(s, F_GETFL, 0);

            if (fl >= 0) {
                (void)fcntl(s, F_SETFL, fl | O_NONBLOCK);
            }
            char msg[384];
            int n = snprintf(
                msg, sizeof(msg), "<%d>crond[%lu]: (%s) CMD (%s)\n",
                LOG_CRON | LOG_INFO, (unsigned long)getpid(), user, cmd
            );

            memset(&sa, 0, sizeof(sa));
            sa.sun_family = AF_UNIX;
            memcpy(sa.sun_path, sp, splen + 1U);
            if (n > 0) {
                size_t len = (size_t)n >= sizeof(msg) ? sizeof(msg) - 1U : (size_t)n;
                int sflags = 0;
#ifdef MSG_NOSIGNAL
                sflags |= MSG_NOSIGNAL;
#endif
#ifdef MSG_DONTWAIT
                sflags |= MSG_DONTWAIT;
#endif
                ssize_t w = sendto(s, msg, len, sflags, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa));

                if (w == (ssize_t)len) {
                    (void)close(s);
                    return;
                }
            }
            (void)close(s);
        }
    }
    openlog("crond", LOG_PID, LOG_CRON);
    syslog(LOG_CRON | LOG_INFO, "(%s) CMD (%s)", user, cmd);
    closelog();
}

/* ==================== /bin/crontab CLI ==================== */

static bool is_blank_or_comment(const char *line)
{
    while (*line == ' ' || *line == '\t') ++line;
    return *line == '\0' || *line == '#' || *line == '\n' || *line == '\r';
}

static __attribute__((noinline)) uint8_t *cron_read_bounded_fd(
    int fd,
    size_t max_bytes,
    size_t *sz_out,
    bool *too_big_out
)
{
    *sz_out = 0U;
    *too_big_out = false;
    size_t cap = 512U;
    uint8_t *buf = (uint8_t *)malloc(cap);

    if (buf == NULL) return NULL;
    size_t total = 0U;

    for (;;) {
        if (total + 1U >= cap) {
            size_t nc = cap * 2U;

            if (nc > max_bytes + 2U) nc = max_bytes + 2U;
            if (nc <= cap) {
                *too_big_out = true;
                free(buf);
                return NULL;
            }
            uint8_t *nb = (uint8_t *)realloc(buf, nc);

            if (nb == NULL) {
                free(buf);
                return NULL;
            }
            buf = nb;
            cap = nc;
        }
        size_t want = cap - 1U - total;
        ssize_t n = read(fd, buf + total, want);

        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return NULL;
        }
        if (n == 0) break;
        total += (size_t)n;
        if (total > max_bytes) {
            *too_big_out = true;
            free(buf);
            return NULL;
        }
    }
    buf[total] = '\0';
    *sz_out = total;
    return buf;
}

static __attribute__((noinline)) bool validate_crontab_text(const char *text, size_t len)
{
    if (memchr(text, '\0', len) != NULL) {
        (void)fprintf(stderr, "crontab: binary NUL byte not permitted\n");
        return false;
    }
    struct tu_cron_entry *ent = (struct tu_cron_entry *)malloc(sizeof(*ent));
    char *lbuf = (char *)malloc(CROND_LINE_MAX);

    if (ent == NULL || lbuf == NULL) {
        free(ent); free(lbuf);
        return false;
    }
    size_t pos = 0U;
    size_t lno = 0U;
    size_t nentries = 0U;
    bool ok = true;

    while (pos < len) {
        ++lno;
        size_t start = pos;

        while (pos < len && text[pos] != '\n') ++pos;
        size_t ll = pos - start;

        if (pos < len && text[pos] == '\n') ++pos;
        if (ll >= (size_t)CROND_LINE_MAX - 1U) {
            (void)fprintf(stderr, "crontab: line %zu too long\n", lno);
            ok = false;
            break;
        }
        memcpy(lbuf, text + start, ll);
        lbuf[ll] = '\0';
        if (is_blank_or_comment(lbuf)) continue;
        if (!tu_cron_parse_line(lbuf, ent)) {
            (void)fprintf(stderr, "crontab: syntax error on line %zu\n", lno);
            ok = false;
            break;
        }
        ++nentries;
        if (nentries > (size_t)CROND_MAX_ENTRIES) {
            (void)fprintf(stderr, "crontab: too many entries (max %d)\n", CROND_MAX_ENTRIES);
            ok = false;
            break;
        }
    }
    free(ent);
    free(lbuf);
    return ok;
}

int tu_cmd_crontab(int argc, char **argv)
{
    const char *spooldir = "/var/spool/cron/crontabs";
    const char *authdir = "/etc";
    const char *target_user = NULL;
    bool mode_list = false;
    bool mode_remove = false;
    const char *in_file = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-l") == 0) {
            mode_list = true;
        } else if (strcmp(argv[i], "-r") == 0) {
            mode_remove = true;
        } else if (strcmp(argv[i], "-u") == 0 && i + 1 < argc) {
            target_user = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            spooldir = argv[++i];
        } else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
            authdir = argv[++i];
        } else if (strcmp(argv[i], "-") == 0 || argv[i][0] != '-') {
            in_file = argv[i];
        } else {
            (void)fprintf(stderr, "usage: crontab [-u user] [-c spooldir] [-l | -r | file | -]\n");
            return 1;
        }
    }
    if ((mode_list && mode_remove) || ((mode_list || mode_remove) && in_file != NULL)) {
        (void)fprintf(stderr, "crontab: conflicting options\n");
        return 1;
    }

    char user_buf[64];

    if (target_user != NULL) {
        if (!valid_username(target_user)) {
            (void)fprintf(stderr, "crontab: invalid username\n");
            return 1;
        }
        if (geteuid() != 0) {
            struct passwd *self = getpwuid(getuid());

            if (self == NULL || self->pw_name == NULL || strcmp(self->pw_name, target_user) != 0) {
                (void)fprintf(stderr, "crontab: must be privileged to use -u\n");
                return 1;
            }
        }
        (void)snprintf(user_buf, sizeof(user_buf), "%s", target_user);
    } else {
        struct passwd *pw = getpwuid(getuid());

        if (pw == NULL || pw->pw_name == NULL || !valid_username(pw->pw_name)) {
            (void)fprintf(stderr, "crontab: cannot resolve current user\n");
            return 1;
        }
        (void)snprintf(user_buf, sizeof(user_buf), "%s", pw->pw_name);
    }

    char *cpath = (char *)malloc(320U);
    char *tpath = (char *)malloc(352U);

    if (cpath == NULL || tpath == NULL) {
        free(cpath); free(tpath);
        return 1;
    }
    int cn = snprintf(cpath, 320U, "%s/%s", spooldir, user_buf);

    if (cn < 0 || cn >= 320) {
        free(cpath); free(tpath);
        return 1;
    }

    int rc = 1;

    if (mode_list) {
        int fd = open(cpath, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

        if (fd < 0) {
            (void)fprintf(stderr, "crontab: no crontab for %s\n", user_buf);
            goto done;
        }
        struct stat lst;

        if (fstat(fd, &lst) != 0 || !S_ISREG(lst.st_mode)
            || (geteuid() != 0 && lst.st_uid != getuid())) {
            (void)close(fd);
            (void)fprintf(stderr, "crontab: permission denied for %s\n", user_buf);
            goto done;
        }
        size_t sz = 0U;
        uint8_t *data = tu_read_fd(fd, &sz);

        (void)close(fd);
        if (data != NULL) {
            rc = tu_write_fd(STDOUT_FILENO, data, sz) ? 0 : 1;
            free(data);
        }
        goto done;
    }
    if (mode_remove) {
        if (unlink(cpath) != 0) {
            (void)fprintf(stderr, "crontab: cannot remove crontab for %s: %s\n", user_buf, strerror(errno));
            goto done;
        }
        rc = 0;
        goto done;
    }

    /* Install crontab from file or stdin */
    struct cron_acct *target_acct = (struct cron_acct *)calloc(1U, sizeof(*target_acct));

    if (target_acct == NULL) {
        goto done;
    }
    bool have_acct = cron_lookup_passwd(authdir, user_buf, target_acct);

    if (target_user != NULL && !have_acct) {
        (void)fprintf(stderr, "crontab: unknown user '%s'\n", user_buf);
        free(target_acct);
        goto done;
    }

    size_t sz = 0U;
    bool too_big = false;
    uint8_t *data = NULL;

    if (in_file == NULL || strcmp(in_file, "-") == 0) {
        data = cron_read_bounded_fd(STDIN_FILENO, CROND_FILE_MAX, &sz, &too_big);
    } else {
        int ifd = open(in_file, O_RDONLY | O_CLOEXEC);

        if (ifd >= 0) {
            data = cron_read_bounded_fd(ifd, CROND_FILE_MAX, &sz, &too_big);
            (void)close(ifd);
        }
    }
    if (data == NULL) {
        if (too_big) {
            (void)fprintf(stderr, "crontab: input exceeds %d byte limit\n", CROND_FILE_MAX);
        } else {
            (void)fprintf(stderr, "crontab: failed reading input\n");
        }
        free(target_acct);
        goto done;
    }
    if (!validate_crontab_text((const char *)data, sz)) {
        free(data);
        free(target_acct);
        goto done;
    }

    int fd = -1;

    for (uint32_t attempt = 0U; attempt < 16U; ++attempt) {
        uint64_t nonce = cron_nonce(attempt);
        int tn = snprintf(
            tpath, 352U, "%s/.tmp.%s.%lu.%08lx",
            spooldir, user_buf, (unsigned long)getpid(), (unsigned long)(nonce & 0xffffffffUL)
        );

        if (tn < 0 || tn >= 352) {
            fd = -1;
            errno = ENAMETOOLONG;
            break;
        }
        fd = open(tpath, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) {
            break;
        }
    }
    if (fd < 0) {
        (void)fprintf(stderr, "crontab: cannot create temp file: %s\n", strerror(errno));
        free(data);
        free(target_acct);
        goto done;
    }
    bool ok = (fchmod(fd, 0600) == 0) && tu_write_fd(fd, data, sz);

    free(data);
    if (ok && geteuid() == 0 && have_acct) {
        if (fchown(fd, target_acct->uid, target_acct->gid) != 0) {
            ok = false;
        }
    }
    free(target_acct);
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tpath, cpath) != 0) {
        (void)unlink(tpath);
        (void)fprintf(stderr, "crontab: failed installing crontab for %s\n", user_buf);
        goto done;
    }
    rc = 0;

done:
    free(cpath);
    free(tpath);
    return rc;
}

/* ==================== /bin/crond Daemon ==================== */

struct crond_state {
    const char *spooldir;
    const char *authdir;
    const char *syslog_sock;
    bool quiet;
    pid_t jobs[CROND_MAX_JOBS];
    struct tu_cron_entry entries[CROND_MAX_ENTRIES];
    char tmp_path[320];
    char line_buf[CROND_LINE_MAX];
    char env_home[160];
    char env_user[96];
    char env_logname[96];
};

static void crond_reap(struct crond_state *st, bool block_all)
{
    for (;;) {
        int active = 0;

        for (size_t i = 0U; i < CROND_MAX_JOBS; ++i) {
            if (st->jobs[i] > 0) ++active;
        }
        if (active == 0) break;
        int wstatus = 0;
        pid_t p = waitpid(-1, &wstatus, block_all ? 0 : WNOHANG);

        if (p < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (p == 0) break;
        for (size_t i = 0U; i < CROND_MAX_JOBS; ++i) {
            if (st->jobs[i] == p) {
                st->jobs[i] = 0;
                break;
            }
        }
    }
}

static __attribute__((noinline)) bool crond_spawn_job(
    struct crond_state *st,
    const struct cron_acct *acct,
    const char *cmd
)
{
    int slot = -1;

    for (int i = 0; i < CROND_MAX_JOBS; ++i) {
        if (st->jobs[i] <= 0) { slot = i; break; }
    }
    if (slot < 0) return false;

    gid_t groups[CROND_MAX_GROUPS];
    size_t ngroups = cron_collect_groups(st->authdir, acct->name, acct->gid, groups);

    (void)snprintf(st->env_home, sizeof(st->env_home), "HOME=%s", acct->home);
    (void)snprintf(st->env_user, sizeof(st->env_user), "USER=%s", acct->name);
    (void)snprintf(st->env_logname, sizeof(st->env_logname), "LOGNAME=%s", acct->name);

    cron_audit_log(st->syslog_sock, acct->name, cmd);
    pid_t pid = fork();

    if (pid < 0) return false;
    if (pid == 0) {
        struct sigaction dsa;

        memset(&dsa, 0, sizeof(dsa));
        dsa.sa_handler = SIG_DFL;
        (void)sigaction(SIGINT, &dsa, NULL);
        (void)sigaction(SIGTERM, &dsa, NULL);
        (void)sigaction(SIGPIPE, &dsa, NULL);
        (void)sigaction(SIGCHLD, &dsa, NULL);
        (void)setsid();

        int dn = open("/dev/null", O_RDWR);

        if (dn < 0) {
            _exit(126);
        }
        if (geteuid() == 0) {
            if (setgroups(ngroups, groups) != 0
                || setgid(acct->gid) != 0
                || setuid(acct->uid) != 0
                || getuid() != acct->uid || geteuid() != acct->uid
                || getgid() != acct->gid || getegid() != acct->gid) {
                _exit(126);
            }
        } else if (acct->uid != geteuid() || acct->gid != getegid()) {
            _exit(126);
        }
        if (chdir(acct->home) != 0) {
            (void)chdir("/");
        }
        if (dup2(dn, STDIN_FILENO) < 0
            || dup2(dn, STDOUT_FILENO) < 0
            || dup2(dn, STDERR_FILENO) < 0) {
            _exit(126);
        }
        if (dn > STDERR_FILENO) (void)close(dn);

        char *envp[6];

        envp[0] = st->env_home;
        envp[1] = st->env_user;
        envp[2] = st->env_logname;
        envp[3] = (char *)(uintptr_t)"SHELL=/bin/sh";
        envp[4] = (char *)(uintptr_t)"PATH=/bin:/sbin:/usr/bin";
        envp[5] = NULL;

        char *sh_argv[4];

        sh_argv[0] = (char *)(uintptr_t)"/bin/sh";
        sh_argv[1] = (char *)(uintptr_t)"-c";
        sh_argv[2] = (char *)(uintptr_t)cmd;
        sh_argv[3] = NULL;
        (void)execve("/bin/sh", sh_argv, envp);
        _exit(127);
    }
    st->jobs[slot] = pid;
    return true;
}

static __attribute__((noinline)) size_t crond_load_user_crontab(
    struct crond_state *st,
    const struct cron_acct *acct
)
{
    int n = snprintf(st->tmp_path, sizeof(st->tmp_path), "%s/%s", st->spooldir, acct->name);

    if (n < 0 || (size_t)n >= sizeof(st->tmp_path)) return 0U;
    int fd = open(st->tmp_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) return 0U;
    struct stat sb;

    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)
        || sb.st_nlink != 1
        || (sb.st_mode & 0077) != 0
        || sb.st_uid != acct->uid) {
        (void)close(fd);
        return 0U;
    }
    FILE *fp = fdopen(fd, "r");

    if (fp == NULL) {
        (void)close(fd);
        return 0U;
    }
    size_t count = 0U;

    while (count < CROND_MAX_ENTRIES
           && fgets(st->line_buf, (int)sizeof(st->line_buf), fp) != NULL) {
        size_t ll = strlen(st->line_buf);

        if (ll == sizeof(st->line_buf) - 1U && st->line_buf[ll - 1U] != '\n') {
            int ch;

            while ((ch = fgetc(fp)) != EOF && ch != '\n') {}
            continue;
        }
        if (tu_cron_parse_line(st->line_buf, &st->entries[count])) {
            ++count;
        }
    }
    (void)fclose(fp);
    return count;
}

static __attribute__((noinline)) void crond_run_tick(
    struct crond_state *st,
    const struct tm *tm,
    bool run_reboot
)
{
    DIR *dp = opendir(st->spooldir);

    if (dp == NULL) return;
    struct dirent *de;

    while ((de = readdir(dp)) != NULL) {
        if (!valid_username(de->d_name) || de->d_name[0] == '.') continue;
        struct cron_acct acct;

        if (!cron_lookup_passwd(st->authdir, de->d_name, &acct)) continue;
        if (cron_account_locked(st->authdir, acct.name)) continue;
        size_t nent = crond_load_user_crontab(st, &acct);

        for (size_t i = 0U; i < nent; ++i) {
            bool fire = run_reboot
                ? st->entries[i].is_reboot
                : tu_cron_match_tm(&st->entries[i], tm);

            if (fire) {
                crond_reap(st, false);
                (void)crond_spawn_job(st, &acct, st->entries[i].cmd);
            }
        }
    }
    (void)closedir(dp);
}

static bool write_crond_pidfile(const char *pidfile, char *tmp, size_t cap)
{
    if (pidfile == NULL || pidfile[0] == '\0') return true;
    int fd = -1;

    for (uint32_t attempt = 0U; attempt < 16U; ++attempt) {
        uint64_t nonce = cron_nonce(attempt);
        int tn = snprintf(
            tmp, cap, "%s.tmp.%lu.%08lx",
            pidfile, (unsigned long)getpid(), (unsigned long)(nonce & 0xffffffffUL)
        );

        if (tn < 0 || (size_t)tn >= cap) return false;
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

int tu_cmd_crond(int argc, char **argv)
{
    const char *spooldir = "/var/spool/cron/crontabs";
    const char *authdir = "/etc";
    const char *syslog_sock = NULL;
    const char *pidfile = NULL;
    bool once = false;
    bool run_reboot = false;
    bool quiet = false;
    bool has_fixed_ts = false;
    time_t fixed_ts = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-1") == 0) {
            once = true;
        } else if (strcmp(argv[i], "-b") == 0) {
            run_reboot = true;
        } else if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            spooldir = argv[++i];
        } else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
            authdir = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            syslog_sock = argv[++i];
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-T") == 0 && i + 1 < argc) {
            const char *arg = argv[++i];
            char *end = NULL;

            errno = 0;
            long long v = strtoll(arg, &end, 10);

            if (arg[0] == '\0' || arg[0] < '0' || arg[0] > '9'
                || errno == ERANGE || end == arg || *end != '\0' || v < 0) {
                (void)fprintf(stderr, "crond: invalid -T timestamp\n");
                return 2;
            }
            fixed_ts = (time_t)v;
            has_fixed_ts = true;
        } else {
            (void)fprintf(
                stderr,
                "usage: crond [-c spooldir] [-a authdir] [-s syslog_sock] [-P pidfile] [-1] [-b] [-T unix_ts] [-q]\n"
            );
            return 2;
        }
    }

    struct crond_state *st = (struct crond_state *)calloc(1U, sizeof(*st));

    if (st == NULL) return 1;
    st->spooldir = spooldir;
    st->authdir = authdir;
    st->syslog_sock = syslog_sock;
    st->quiet = quiet;

    crond_stop_flag = 0;
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = crond_on_stop;
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);

    if (!write_crond_pidfile(pidfile, st->tmp_path, sizeof(st->tmp_path))) {
        (void)fprintf(stderr, "crond: failed writing pidfile\n");
        free(st);
        return 1;
    }
    if (!quiet) {
        (void)fprintf(stdout, "crond: started spool=%s\n", spooldir);
        (void)fflush(stdout);
    }

    if (run_reboot) {
        struct tm ztm;

        memset(&ztm, 0, sizeof(ztm));
        crond_run_tick(st, &ztm, true);
    }
    if (once) {
        time_t now = has_fixed_ts ? fixed_ts : time(NULL);
        struct tm tmb;

        memset(&tmb, 0, sizeof(tmb));
        (void)gmtime_r(&now, &tmb);
        if (!run_reboot || has_fixed_ts) {
            crond_run_tick(st, &tmb, false);
        }
        crond_reap(st, true);
    } else {
        int64_t last_min = -1;

        while (!crond_stop_flag) {
            time_t now = time(NULL);
            int64_t cur_min = (int64_t)now / 60;

            if (cur_min != last_min) {
                struct tm tmb;

                memset(&tmb, 0, sizeof(tmb));
                (void)gmtime_r(&now, &tmb);
                crond_run_tick(st, &tmb, false);
                last_min = cur_min;
            }
            crond_reap(st, false);
            (void)poll(NULL, 0U, 500);
        }
        crond_reap(st, false);
    }

    if (pidfile != NULL && pidfile[0] != '\0') {
        (void)unlink(pidfile);
    }
    free(st);
    return 0;
}
