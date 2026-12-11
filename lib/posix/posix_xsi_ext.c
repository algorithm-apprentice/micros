#include "lib/posix/posix_xsi_ext_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <fmtmsg.h>
#include <libgen.h>
#include <math.h>
#include <search.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---- *rand48 ---- */
static struct micros_rand48_state g_r48 = {
    .x = {0x330eU, 0xabcdU, 0x1234U},
    .a = {0xe66dU, 0xdeecU, 0x0005U},
    .c = 0x000bU,
};

double erand48(unsigned short xsubi[3]) { return micros_erand48_core(&g_r48, xsubi); }
double drand48(void) { return micros_erand48_core(&g_r48, g_r48.x); }
long nrand48(unsigned short xsubi[3]) { return micros_nrand48_core(&g_r48, xsubi); }
long lrand48(void) { return micros_nrand48_core(&g_r48, g_r48.x); }
long jrand48(unsigned short xsubi[3]) { return micros_jrand48_core(&g_r48, xsubi); }
long mrand48(void) { return micros_jrand48_core(&g_r48, g_r48.x); }
void srand48(long seedval) { micros_srand48_core(&g_r48, seedval); }
unsigned short *seed48(unsigned short seed16v[3]) { return micros_seed48_core(&g_r48, seed16v); }
void lcong48(unsigned short param[7]) { micros_lcong48_core(&g_r48, param); }

/* ---- random/srandom/initstate/setstate ---- */
static struct micros_random_state g_rnd;

long random(void) { return micros_random_core(&g_rnd); }
void srandom(unsigned int seed) { micros_srandom_core(&g_rnd, seed); }
char *initstate(unsigned int seed, char *state, size_t size)
{
    char *old = micros_initstate_core(&g_rnd, seed, state, size);
    if (old == NULL) errno = EINVAL;
    return old;
}
char *setstate(char *state)
{
    char *old = micros_setstate_core(&g_rnd, state);
    if (old == NULL) errno = EINVAL;
    return old;
}

/* ---- a64l/l64a ---- */
long a64l(const char *s) { return micros_a64l_core(s); }
char *l64a(long value)
{
    static char buf[8];
    return micros_l64a_core(value, buf);
}

/* ---- crypt ---- */
char *crypt(const char *key, const char *salt)
{
    static char out[80];
    if (micros_crypt_core(key, salt, out, sizeof(out)) != 0) {
        errno = EINVAL;
        return NULL;
    }
    return out;
}

/* ---- <libgen.h> ---- */
char *basename(char *path) { return micros_basename_core(path); }
char *dirname(char *path) { return micros_dirname_core(path); }

/* ---- <search.h> ---- */
static ENTRY *g_ht_slots = NULL;
static size_t g_ht_cap = 0U;
static size_t g_ht_used = 0U;

static uint64_t xsi_ht_hash(const char *s)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        h ^= (uint64_t)*p;
        h *= UINT64_C(1099511628211);
    }
    return h;
}

int hcreate(size_t nel)
{
    hdestroy();
    size_t want = nel < 8U ? 16U : nel;
    if (want > SIZE_MAX / 4U) {
        errno = ENOMEM;
        return 0;
    }
    size_t cap = 16U;
    while (cap < want + want / 2U + 4U) {
        if (cap > SIZE_MAX / 2U) {
            errno = ENOMEM;
            return 0;
        }
        cap *= 2U;
    }
    g_ht_slots = (ENTRY *)calloc(cap, sizeof(ENTRY));
    if (g_ht_slots == NULL) {
        errno = ENOMEM;
        return 0;
    }
    g_ht_cap = cap;
    g_ht_used = 0U;
    return 1;
}

void hdestroy(void)
{
    free(g_ht_slots);
    g_ht_slots = NULL;
    g_ht_cap = 0U;
    g_ht_used = 0U;
}

ENTRY *hsearch(ENTRY item, ACTION action)
{
    if (g_ht_slots == NULL || g_ht_cap == 0U || item.key == NULL) {
        return NULL;
    }
    size_t mask = g_ht_cap - 1U;
    size_t idx = (size_t)(xsi_ht_hash(item.key) & (uint64_t)mask);
    for (size_t probe = 0U; probe < g_ht_cap; ++probe) {
        ENTRY *slot = &g_ht_slots[(idx + probe) & mask];
        if (slot->key == NULL) {
            if (action != ENTER || g_ht_used + 1U >= g_ht_cap) {
                if (action == ENTER) errno = ENOMEM;
                return NULL;
            }
            *slot = item;
            ++g_ht_used;
            return slot;
        }
        if (strcmp(slot->key, item.key) == 0) {
            return slot;
        }
    }
    if (action == ENTER) errno = ENOMEM;
    return NULL;
}

void insque(void *element, void *pred) { micros_insque_core(element, pred); }
void remque(void *element) { micros_remque_core(element); }

void *lfind(
    const void *key,
    const void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
)
{
    return micros_lfind_core(key, base, nelp, width, compar);
}

void *lsearch(
    const void *key,
    void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
)
{
    return micros_lsearch_core(key, base, nelp, width, compar);
}

void *tsearch(const void *key, void **rootp, int (*compar)(const void *, const void *))
{
    return micros_tsearch_core(key, rootp, compar);
}

void *tfind(const void *key, void *const *rootp, int (*compar)(const void *, const void *))
{
    return micros_tfind_core(key, rootp, compar);
}

void *tdelete(const void *restrict key, void **restrict rootp, int (*compar)(const void *, const void *))
{
    return micros_tdelete_core(key, rootp, compar);
}

struct twalk_ctx {
    void (*fn)(const void *, VISIT, int);
};

static void twalk_bridge(const void *node, int v, int depth, void *ctx)
{
    struct twalk_ctx *tc = (struct twalk_ctx *)ctx;
    if (tc != NULL && tc->fn != NULL) {
        tc->fn(node, (VISIT)v, depth);
    }
}

void twalk(const void *root, void (*action)(const void *, VISIT, int))
{
    struct twalk_ctx tc = {.fn = action};
    micros_twalk_core(root, twalk_bridge, &tc);
}

/* ---- <fmtmsg.h> ---- */
int fmtmsg(
    long classification,
    const char *label,
    int severity,
    const char *text,
    const char *action,
    const char *tag
)
{
    if ((classification & (MM_PRINT | MM_CONSOLE)) == 0L) {
        return MM_OK;
    }
    char buf[512];
    if (micros_fmtmsg_format(
            label, severity, text, action, tag,
            getenv("MSGVERB"), getenv("SEV_LEVEL"),
            buf, sizeof(buf)
        ) != 0) {
        return MM_NOTOK;
    }
    int rc = MM_OK;
    size_t len = strlen(buf);
    if ((classification & MM_PRINT) != 0L) {
        if (len > 0U && fwrite(buf, 1U, len, stderr) != len) {
            rc |= MM_NOMSG;
        }
    }
    if ((classification & MM_CONSOLE) != 0L) {
        int cfd = open("/dev/console", O_WRONLY);
        if (cfd >= 0) {
            if (len > 0U && write(cfd, buf, len) != (ssize_t)len) {
                rc |= MM_NOCON;
            }
            (void)close(cfd);
        } else {
            rc |= MM_NOCON;
        }
    }
    if ((rc & (MM_NOMSG | MM_NOCON)) == (MM_NOMSG | MM_NOCON)) {
        return MM_NOTOK;
    }
    return rc;
}

/* ---- <time.h> strptime / getdate ---- */
int getdate_err = 0;

char *strptime(const char *restrict buf, const char *restrict format, struct tm *restrict tm)
{
    return micros_strptime_core(buf, format, tm);
}

struct tm *getdate(const char *string)
{
    static struct tm result;
    const char *mask_path = getenv("DATEMSK");
    if (mask_path == NULL || mask_path[0] == '\0') {
        getdate_err = 1;
        return NULL;
    }
    struct stat st;
    if (stat(mask_path, &st) != 0) {
        getdate_err = (errno == ENOENT || errno == EACCES) ? 2 : 3;
        return NULL;
    }
    if (!S_ISREG(st.st_mode)) {
        getdate_err = 4;
        return NULL;
    }
    FILE *fp = fopen(mask_path, "r");
    if (fp == NULL) {
        getdate_err = 2;
        return NULL;
    }
    time_t now = time(NULL);
    struct tm base_tm;
    memset(&base_tm, 0, sizeof(base_tm));
    (void)localtime_r(&now, &base_tm);

    const char *in = string != NULL ? string : "";
    while (*in != '\0' && isspace((unsigned char)*in)) {
        ++in;
    }

    char line[256];
    bool matched = false;
    bool invalid_date = false;
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t ll = strlen(line);
        while (ll > 0U && (line[ll - 1U] == '\n' || line[ll - 1U] == '\r')) {
            line[--ll] = '\0';
        }
        if (ll == 0U) continue;
        struct tm cand = base_tm;
        cand.tm_sec = 0;
        cand.tm_min = 0;
        cand.tm_hour = 0;
        char *endp = strptime(in, line, &cand);
        if (endp != NULL) {
            while (*endp != '\0' && isspace((unsigned char)*endp)) ++endp;
            if (*endp == '\0') {
                int want_y = cand.tm_year;
                int want_m = cand.tm_mon;
                int want_d = cand.tm_mday;
                cand.tm_isdst = -1;
                if (mktime(&cand) == (time_t)-1
                    || cand.tm_year != want_y
                    || cand.tm_mon != want_m
                    || cand.tm_mday != want_d) {
                    invalid_date = true;
                    break;
                }
                result = cand;
                matched = true;
                break;
            }
        }
    }
    bool io_err = ferror(fp) != 0;
    (void)fclose(fp);
    if (io_err) {
        getdate_err = 5;
        return NULL;
    }
    if (invalid_date) {
        getdate_err = 8;
        return NULL;
    }
    if (!matched) {
        getdate_err = 7;
        return NULL;
    }
    getdate_err = 0;
    return &result;
}

/* ---- <math.h> Bessel ---- */
double j0(double x) { return micros_j0_core(x); }
double j1(double x) { return micros_j1_core(x); }
double jn(int n, double x) { return micros_jn_core(n, x); }
double y0(double x)
{
    double res = micros_y0_core(x);
    if (x < 0.0) errno = EDOM;
    else if (x == 0.0 || isinf(res)) errno = ERANGE;
    return res;
}
double y1(double x)
{
    double res = micros_y1_core(x);
    if (x < 0.0) errno = EDOM;
    else if (x == 0.0 || isinf(res)) errno = ERANGE;
    return res;
}
double yn(int n, double x)
{
    double res = micros_yn_core(n, x);
    if (x < 0.0) errno = EDOM;
    else if (x == 0.0 || isinf(res)) errno = ERANGE;
    return res;
}

/* ---- <unistd.h> / <strings.h> XSI ---- */
void swab(const void *restrict src, void *restrict dest, ssize_t nbytes)
{
    micros_swab_core(src, dest, (ptrdiff_t)nbytes);
}

int lockf(int fildes, int function, off_t size)
{
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_whence = SEEK_CUR;
    fl.l_start = 0;
    fl.l_len = size;

    switch (function) {
    case F_ULOCK:
        fl.l_type = F_UNLCK;
        return fcntl(fildes, F_SETLK, &fl);
    case F_LOCK:
        fl.l_type = F_WRLCK;
        return fcntl(fildes, F_SETLKW, &fl);
    case F_TLOCK:
        fl.l_type = F_WRLCK;
        return fcntl(fildes, F_SETLK, &fl);
    case F_TEST:
        fl.l_type = F_WRLCK;
        if (fcntl(fildes, F_GETLK, &fl) < 0) {
            return -1;
        }
        if (fl.l_type == F_UNLCK) {
            return 0;
        }
        errno = EACCES;
        return -1;
    default:
        errno = EINVAL;
        return -1;
    }
}

long gethostid(void)
{
    char host[64];
    if (gethostname(host, sizeof(host)) != 0) {
        return 0x007f0101L;
    }
    host[sizeof(host) - 1U] = '\0';
    uint32_t h = UINT32_C(2166136261);
    for (size_t i = 0U; host[i] != '\0'; ++i) {
        h ^= (uint32_t)(unsigned char)host[i];
        h *= UINT32_C(16777619);
    }
    return (long)(h & 0x7fffffffU);
}

pid_t setpgrp(void)
{
    (void)setpgid(0, 0);
    return getpgrp();
}

int ffsl(long value) { return micros_ffsl_core(value); }
int ffsll(long long value) { return micros_ffsll_core(value); }
