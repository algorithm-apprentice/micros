#include "lib/posix/posix_core.h"
#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_issue8_core.h"
#include "lib/posix/posix_libintl_core.h"

#include <ctype.h>
#include <dirent.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <monetary.h>
#include <net/if.h>
#include <nl_types.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <uchar.h>
#include <unistd.h>
#include <wchar.h>

/* ---- <endian.h> ---- */

uint16_t htobe16(uint16_t v) { return micros_htobe16(v); }
uint16_t htole16(uint16_t v) { return micros_htole16(v); }
uint16_t be16toh(uint16_t v) { return micros_be16toh(v); }
uint16_t le16toh(uint16_t v) { return micros_le16toh(v); }
uint32_t htobe32(uint32_t v) { return micros_htobe32(v); }
uint32_t htole32(uint32_t v) { return micros_htole32(v); }
uint32_t be32toh(uint32_t v) { return micros_be32toh(v); }
uint32_t le32toh(uint32_t v) { return micros_le32toh(v); }
uint64_t htobe64(uint64_t v) { return micros_htobe64(v); }
uint64_t htole64(uint64_t v) { return micros_htole64(v); }
uint64_t be64toh(uint64_t v) { return micros_be64toh(v); }
uint64_t le64toh(uint64_t v) { return micros_le64toh(v); }

/* ---- <uchar.h> ---- */

static mbstate_t i8_mbrtoc16_st;
static mbstate_t i8_c16rtomb_st;
static mbstate_t i8_mbrtoc32_st;
static mbstate_t i8_c32rtomb_st;

static void i8_mb_to_core(const mbstate_t *src, struct micros_mbstate *dst)
{
    dst->codepoint = src->__codepoint;
    dst->expected = src->__expected;
    dst->seen = src->__seen;
    dst->min_bytes = src->__min_bytes;
    dst->reserved = src->__reserved;
}

static void i8_mb_from_core(const struct micros_mbstate *src, mbstate_t *dst)
{
    dst->__codepoint = src->codepoint;
    dst->__expected = src->expected;
    dst->__seen = src->seen;
    dst->__min_bytes = src->min_bytes;
    dst->__reserved = src->reserved;
}

size_t mbrtoc16(
    char16_t *restrict pc16,
    const char *restrict s,
    size_t n,
    mbstate_t *restrict ps
)
{
    struct micros_mbstate core;
    uint16_t out = 0;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &i8_mbrtoc16_st;
    }
    i8_mb_to_core(ps, &core);
    rc = micros_mbrtoc16_core(&out, s, n, &core, micros_posix_locale_is_utf8(), &err);
    i8_mb_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
        return (size_t)-1;
    }
    if (rc != (size_t)-2 && s != NULL && pc16 != NULL) {
        *pc16 = (char16_t)out;
    }
    return rc;
}

size_t c16rtomb(char *restrict s, char16_t c16, mbstate_t *restrict ps)
{
    struct micros_mbstate core;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &i8_c16rtomb_st;
    }
    i8_mb_to_core(ps, &core);
    rc = micros_c16rtomb_core(s, (uint16_t)c16, &core, micros_posix_locale_is_utf8(), &err);
    i8_mb_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
    }
    return rc;
}

size_t mbrtoc32(
    char32_t *restrict pc32,
    const char *restrict s,
    size_t n,
    mbstate_t *restrict ps
)
{
    struct micros_mbstate core;
    uint32_t out = 0;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &i8_mbrtoc32_st;
    }
    i8_mb_to_core(ps, &core);
    rc = micros_mbrtoc32_core(&out, s, n, &core, micros_posix_locale_is_utf8(), &err);
    i8_mb_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
        return (size_t)-1;
    }
    if (rc != (size_t)-2 && s != NULL && pc32 != NULL) {
        *pc32 = (char32_t)out;
    }
    return rc;
}

size_t c32rtomb(char *restrict s, char32_t c32, mbstate_t *restrict ps)
{
    struct micros_mbstate core;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &i8_c32rtomb_st;
    }
    i8_mb_to_core(ps, &core);
    rc = micros_c32rtomb_core(s, (uint32_t)c32, &core, micros_posix_locale_is_utf8(), &err);
    i8_mb_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
    }
    return rc;
}

/* ---- <monetary.h> ---- */

ssize_t strfmon(char *restrict s, size_t maxsize, const char *restrict format, ...)
{
    va_list ap;
    int err = 0;
    int64_t rc;

    va_start(ap, format);
    rc = micros_vstrfmon_core(s, maxsize, format, ap, &err);
    va_end(ap);
    if (rc < 0 && err != 0) {
        errno = err;
    }
    return (ssize_t)rc;
}

ssize_t strfmon_l(
    char *restrict s,
    size_t maxsize,
    locale_t locale,
    const char *restrict format,
    ...
)
{
    va_list ap;
    int err = 0;
    int64_t rc;

    (void)locale;
    va_start(ap, format);
    rc = micros_vstrfmon_core(s, maxsize, format, ap, &err);
    va_end(ap);
    if (rc < 0 && err != 0) {
        errno = err;
    }
    return (ssize_t)rc;
}

/* ---- <nl_types.h> ---- */

static int i8_open_catalog_file(const char *path)
{
    return open(path, O_RDONLY | O_CLOEXEC);
}

nl_catd catopen(const char *name, int oflag)
{
    int fd = -1;
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    struct micros_cat_db *db;
    int err = 0;

    if (name == NULL || name[0] == '\0') {
        errno = EINVAL;
        return (nl_catd)-1;
    }
    if (strchr(name, '/') != NULL) {
        fd = i8_open_catalog_file(name);
    } else {
        const char *nlspath = secure_getenv("NLSPATH");
        const char *loc = (oflag & NL_CAT_LOCALE) != 0
            ? setlocale(LC_MESSAGES, NULL)
            : getenv("LANG");

        if (nlspath != NULL && nlspath[0] != '\0') {
            const char *p = nlspath;

            while (fd < 0) {
                const char *colon = strchr(p, ':');
                size_t tlen = colon != NULL ? (size_t)(colon - p) : strlen(p);
                char cand[PATH_MAX];

                if (micros_nlspath_expand_core(p, tlen, name, loc, cand, sizeof(cand))) {
                    fd = i8_open_catalog_file(cand);
                }
                if (colon == NULL) {
                    break;
                }
                p = colon + 1;
            }
        }
        if (fd < 0) {
            fd = i8_open_catalog_file(name);
        }
    }
    if (fd < 0) {
        return (nl_catd)-1;
    }

    for (;;) {
        char chunk[128];
        ssize_t n = read(fd, chunk, sizeof(chunk));

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = errno;
            free(buf);
            (void)close(fd);
            errno = err;
            return (nl_catd)-1;
        }
        if (n == 0) {
            break;
        }
        if (len + (size_t)n > 65536U) {
            free(buf);
            (void)close(fd);
            errno = EFBIG;
            return (nl_catd)-1;
        }
        if (len + (size_t)n > cap) {
            size_t ncap = cap == 0 ? 512U : cap * 2U;
            char *grown;

            while (ncap < len + (size_t)n) {
                ncap *= 2U;
            }
            grown = (char *)realloc(buf, ncap);
            if (grown == NULL) {
                free(buf);
                (void)close(fd);
                errno = ENOMEM;
                return (nl_catd)-1;
            }
            buf = grown;
            cap = ncap;
        }
        memcpy(buf + len, chunk, (size_t)n);
        len += (size_t)n;
    }
    (void)close(fd);
    db = micros_cat_parse_core(buf != NULL ? buf : "", len, &err);
    free(buf);
    if (db == NULL) {
        errno = err != 0 ? err : ENOMEM;
        return (nl_catd)-1;
    }
    return (nl_catd)db;
}

char *catgets(nl_catd catd, int set_id, int msg_id, const char *s)
{
    const char *found;

    if (catd == NULL || catd == (nl_catd)-1) {
        errno = EBADF;
        return (char *)s;
    }
    found = micros_cat_lookup_core((const struct micros_cat_db *)catd, set_id, msg_id);
    if (found == NULL) {
        errno = ENOMSG;
        return (char *)s;
    }
    return (char *)found;
}

int catclose(nl_catd catd)
{
    if (catd == NULL || catd == (nl_catd)-1) {
        errno = EBADF;
        return -1;
    }
    micros_cat_free_core((struct micros_cat_db *)catd);
    return 0;
}

/* ---- <net/if.h> ---- */

static size_t net_load_ifaces(char names[MICROS_NET_DEV_IFACE_CAP][MICROS_NET_DEV_NAME_CAP])
{
    int saved_errno = errno;
    int fd = open("/proc/net/dev", O_RDONLY | O_CLOEXEC);

    if (fd >= 0) {
        enum { NET_DEV_BUF_CAP = 4096 };
        char *buf = (char *)malloc(NET_DEV_BUF_CAP);
        size_t count = 0U;

        if (buf != NULL) {
            size_t total = 0U;

            while (total + 1U < NET_DEV_BUF_CAP) {
                ssize_t n = read(fd, buf + total, NET_DEV_BUF_CAP - 1U - total);

                if (n < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    break;
                }
                if (n == 0) {
                    break;
                }
                total += (size_t)n;
            }
            buf[total] = '\0';
            count = micros_parse_proc_net_dev_ifaces_core(
                buf, total, names, MICROS_NET_DEV_IFACE_CAP
            );
            free(buf);
        }
        (void)close(fd);
        errno = saved_errno;
        if (count > 0U) {
            return count;
        }
    }
    errno = saved_errno;
    memcpy(names[0], "lo", 3U);
    return 1U;
}

unsigned int if_nametoindex(const char *ifname)
{
    if (ifname == NULL || ifname[0] == '\0') {
        return 0U;
    }
    char names[MICROS_NET_DEV_IFACE_CAP][MICROS_NET_DEV_NAME_CAP];
    size_t count = net_load_ifaces(names);

    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(names[i], ifname) == 0) {
            return (unsigned int)(i + 1U);
        }
    }
    return 0U;
}

char *if_indextoname(unsigned int ifindex, char *ifname)
{
    if (ifname == NULL) {
        errno = EINVAL;
        return NULL;
    }
    char names[MICROS_NET_DEV_IFACE_CAP][MICROS_NET_DEV_NAME_CAP];
    size_t count = net_load_ifaces(names);

    if (ifindex >= 1U && (size_t)ifindex <= count) {
        size_t nlen = strlen(names[ifindex - 1U]);

        if (nlen >= IF_NAMESIZE) {
            nlen = IF_NAMESIZE - 1U;
        }
        memcpy(ifname, names[ifindex - 1U], nlen);
        ifname[nlen] = '\0';
        return ifname;
    }
    errno = ENXIO;
    return NULL;
}

struct if_nameindex *if_nameindex(void)
{
    char names[MICROS_NET_DEV_IFACE_CAP][MICROS_NET_DEV_NAME_CAP];
    size_t count = net_load_ifaces(names);
    struct if_nameindex *list = (struct if_nameindex *)calloc(count + 1U, sizeof(*list));

    if (list == NULL) {
        errno = ENOBUFS;
        return NULL;
    }
    for (size_t i = 0U; i < count; ++i) {
        size_t nlen = strlen(names[i]);
        char *copy = (char *)malloc(nlen + 1U);

        if (copy == NULL) {
            if_freenameindex(list);
            errno = ENOBUFS;
            return NULL;
        }
        memcpy(copy, names[i], nlen + 1U);
        list[i].if_index = (unsigned int)(i + 1U);
        list[i].if_name = copy;
    }
    list[count].if_index = 0U;
    list[count].if_name = NULL;
    return list;
}

void if_freenameindex(struct if_nameindex *ptr)
{
    if (ptr == NULL) {
        return;
    }
    for (size_t i = 0; ptr[i].if_name != NULL || ptr[i].if_index != 0U; ++i) {
        free(ptr[i].if_name);
    }
    free(ptr);
}

/* ---- <unistd.h>: confstr & getentropy ---- */

size_t confstr(int name, char *buf, size_t len)
{
    const char *val = NULL;

    switch (name) {
    case _CS_PATH:
        val = "/bin:/sbin";
        break;
    case _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS:
        val = "POSIX_V8_LP64_OFF64\nPOSIX_V8_LPBIG_OFFBIG";
        break;
    case _CS_POSIX_V8_LP64_OFF64_CFLAGS:
    case _CS_POSIX_V8_LP64_OFF64_LDFLAGS:
    case _CS_POSIX_V8_LP64_OFF64_LIBS:
    case _CS_POSIX_V8_LPBIG_OFFBIG_CFLAGS:
    case _CS_POSIX_V8_LPBIG_OFFBIG_LDFLAGS:
    case _CS_POSIX_V8_LPBIG_OFFBIG_LIBS:
    case _CS_POSIX_V8_THREADS_CFLAGS:
    case _CS_POSIX_V8_THREADS_LDFLAGS:
    case _CS_V8_ENV:
        val = "";
        break;
    case _CS_POSIX_V8_ILP32_OFF32_CFLAGS:
    case _CS_POSIX_V8_ILP32_OFF32_LDFLAGS:
    case _CS_POSIX_V8_ILP32_OFF32_LIBS:
    case _CS_POSIX_V8_ILP32_OFFBIG_CFLAGS:
    case _CS_POSIX_V8_ILP32_OFFBIG_LDFLAGS:
    case _CS_POSIX_V8_ILP32_OFFBIG_LIBS:
        /* Valid name, unsupported programming environment: return 0 without setting errno. */
        return 0;
    default:
        errno = EINVAL;
        return 0;
    }
    {
        size_t need = strlen(val) + 1U;

        if (buf != NULL && len > 0) {
            size_t copy = len < need ? len - 1U : need - 1U;

            memcpy(buf, val, copy);
            buf[copy] = '\0';
        }
        return need;
    }
}

static uint64_t i8_entropy_seq;

static uint64_t i8_splitmix64(uint64_t *state)
{
    uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));

    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

int getentropy(void *buffer, size_t length)
{
    struct timespec mono = {0};
    struct timespec real = {0};
    uint64_t seq;
    uint64_t state;
    uint8_t *dst = (uint8_t *)buffer;
    size_t off = 0;

    if (length > GETENTROPY_MAX) {
        errno = EIO;
        return -1;
    }
    if (length == 0) {
        return 0;
    }
    if (buffer == NULL) {
        errno = EFAULT;
        return -1;
    }
    (void)clock_gettime(CLOCK_MONOTONIC, &mono);
    (void)clock_gettime(CLOCK_REALTIME, &real);
    seq = __atomic_add_fetch(&i8_entropy_seq, UINT64_C(1), __ATOMIC_RELAXED);
    state = (uint64_t)mono.tv_nsec ^ ((uint64_t)mono.tv_sec << 32)
        ^ ((uint64_t)real.tv_nsec << 17) ^ (uint64_t)real.tv_sec
        ^ ((uint64_t)(uint32_t)getpid() << 16) ^ (uint64_t)(uint32_t)getppid()
        ^ (uint64_t)(uintptr_t)buffer ^ (seq * UINT64_C(0x9e3779b97f4a7c15));
    (void)i8_splitmix64(&state);
    while (off < length) {
        uint64_t w = i8_splitmix64(&state);
        size_t take = (length - off) < sizeof(w) ? (length - off) : sizeof(w);

        memcpy(dst + off, &w, take);
        off += take;
    }
    return 0;
}

/* ---- <stdlib.h>: reallocarray, aligned_alloc, posix_memalign, qsort_r, lldiv, quick_exit, secure_getenv ---- */

void *reallocarray(void *ptr, size_t nelem, size_t elsize)
{
    if (elsize != 0 && nelem > SIZE_MAX / elsize) {
        errno = ENOMEM;
        return NULL;
    }
    return realloc(ptr, nelem * elsize);
}

void *aligned_alloc(size_t alignment, size_t size)
{
    void *p;

    if (alignment == 0 || (alignment & (alignment - 1U)) != 0) {
        errno = EINVAL;
        return NULL;
    }
    micros_posix_heap_lock();
    p = micros_posix_alloc_aligned(&micros_posix_heap, alignment, size);
    micros_posix_heap_unlock();
    if (p == NULL) {
        errno = ENOMEM;
    }
    return p;
}

int posix_memalign(void **memptr, size_t alignment, size_t size)
{
    void *p;

    if (memptr == NULL || alignment < sizeof(void *) || (alignment & (alignment - 1U)) != 0) {
        return EINVAL;
    }
    micros_posix_heap_lock();
    p = micros_posix_alloc_aligned(&micros_posix_heap, alignment, size);
    micros_posix_heap_unlock();
    if (p == NULL) {
        return ENOMEM;
    }
    *memptr = p;
    return 0;
}

void qsort_r(
    void *base,
    size_t nel,
    size_t width,
    int (*compar)(const void *, const void *, void *),
    void *arg
)
{
    micros_posix_qsort_r(base, nel, width, compar, arg);
}

lldiv_t lldiv(long long numer, long long denom)
{
    lldiv_t res = {.quot = numer / denom, .rem = numer % denom};

    return res;
}

static void (*i8_quick_exit_fns[ATEXIT_MAX])(void);
static size_t i8_quick_exit_count;
static bool i8_quick_exit_running;
static int i8_quick_exit_lock;

static void i8_qe_lock(void)
{
    while (__atomic_test_and_set(&i8_quick_exit_lock, __ATOMIC_ACQUIRE)) {
    }
}

static void i8_qe_unlock(void)
{
    __atomic_clear(&i8_quick_exit_lock, __ATOMIC_RELEASE);
}

int at_quick_exit(void (*func)(void))
{
    int rc = -1;

    if (func == NULL) {
        return -1;
    }
    i8_qe_lock();
    if (!i8_quick_exit_running && i8_quick_exit_count < ATEXIT_MAX) {
        i8_quick_exit_fns[i8_quick_exit_count++] = func;
        rc = 0;
    }
    i8_qe_unlock();
    return rc;
}

_Noreturn void quick_exit(int status)
{
    i8_qe_lock();
    i8_quick_exit_running = true;
    while (i8_quick_exit_count > 0) {
        void (*fn)(void) = i8_quick_exit_fns[--i8_quick_exit_count];

        i8_qe_unlock();
        if (fn != NULL) {
            fn();
        }
        i8_qe_lock();
    }
    i8_qe_unlock();
    _Exit(status);
}

char *secure_getenv(const char *name)
{
    if (getuid() != geteuid() || getgid() != getegid()) {
        return NULL;
    }
    return getenv(name);
}

/* ---- <stdlib.h>: realpath, mkstemp, mkostemp, mkdtemp ---- */

static bool i8_rp_getcwd(void *ctx, char *buf, size_t cap, int *err_out)
{
    (void)ctx;
    if (getcwd(buf, cap) == NULL) {
        if (err_out != NULL) *err_out = errno;
        return false;
    }
    return true;
}

static int i8_rp_lstat(void *ctx, const char *path, enum micros_rp_kind *kind_out, int *err_out)
{
    struct stat st;

    (void)ctx;
    if (lstat(path, &st) != 0) {
        if (err_out != NULL) *err_out = errno;
        return -1;
    }
    if (S_ISLNK(st.st_mode)) {
        *kind_out = MICROS_RP_SYMLINK;
    } else if (S_ISDIR(st.st_mode)) {
        *kind_out = MICROS_RP_DIR;
    } else {
        *kind_out = MICROS_RP_FILE;
    }
    return 0;
}

static int64_t i8_rp_readlink(void *ctx, const char *path, char *buf, size_t cap, int *err_out)
{
    ssize_t n;

    (void)ctx;
    n = readlink(path, buf, cap);
    if (n < 0) {
        if (err_out != NULL) *err_out = errno;
        return -1;
    }
    return (int64_t)n;
}

char *realpath(const char *restrict file_name, char *restrict resolved_name)
{
    static const struct micros_realpath_ops ops = {
        .ctx = NULL,
        .getcwd_fn = i8_rp_getcwd,
        .lstat_fn = i8_rp_lstat,
        .readlink_fn = i8_rp_readlink,
    };
    int err = 0;
    char *res = micros_realpath_core(file_name, resolved_name, PATH_MAX, &ops, &err);

    if (res == NULL && err != 0) {
        errno = err;
    }
    return res;
}

static bool i8_fill_template_suffix(char *tmpl, size_t len)
{
    static const char alphabet[] =
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    uint8_t rnd[6];

    if (getentropy(rnd, sizeof(rnd)) != 0) {
        return false;
    }
    for (size_t i = 0; i < 6U; ++i) {
        tmpl[len - 6U + i] = alphabet[rnd[i] % (sizeof(alphabet) - 1U)];
    }
    return true;
}

int mkostemp(char *template, int flags)
{
    size_t len;
    const int allowed = O_APPEND | O_CLOEXEC | O_CLOFORK;

    if (template == NULL || (flags & ~allowed) != 0) {
        errno = EINVAL;
        return -1;
    }
    len = strlen(template);
    if (len < 6U || memcmp(template + len - 6U, "XXXXXX", 6U) != 0) {
        errno = EINVAL;
        return -1;
    }
    for (unsigned int attempt = 0; attempt < 256U; ++attempt) {
        int fd;

        if (!i8_fill_template_suffix(template, len)) {
            return -1;
        }
        fd = open(template, O_RDWR | O_CREAT | O_EXCL | flags, 0600);
        if (fd >= 0) {
            return fd;
        }
        if (errno != EEXIST) {
            return -1;
        }
    }
    errno = EEXIST;
    return -1;
}

int mkstemp(char *template)
{
    return mkostemp(template, 0);
}

char *mkdtemp(char *template)
{
    size_t len;

    if (template == NULL) {
        errno = EINVAL;
        return NULL;
    }
    len = strlen(template);
    if (len < 6U || memcmp(template + len - 6U, "XXXXXX", 6U) != 0) {
        errno = EINVAL;
        return NULL;
    }
    for (unsigned int attempt = 0; attempt < 256U; ++attempt) {
        if (!i8_fill_template_suffix(template, len)) {
            return NULL;
        }
        if (mkdir(template, 0700) == 0) {
            return template;
        }
        if (errno != EEXIST) {
            return NULL;
        }
    }
    errno = EEXIST;
    return NULL;
}

/* ---- <string.h>, <strings.h>, <ctype.h>, <signal.h>, <inttypes.h>, <dirent.h> ---- */

size_t strlcpy(char *restrict dst, const char *restrict src, size_t dstsize)
{
    return micros_strlcpy_core(dst, src, dstsize);
}

size_t strlcat(char *restrict dst, const char *restrict src, size_t dstsize)
{
    return micros_strlcat_core(dst, src, dstsize);
}

void *memmem(const void *haystack, size_t haystacklen, const void *needle, size_t needlelen)
{
    return micros_memmem_core(haystack, haystacklen, needle, needlelen);
}

char *stpcpy(char *restrict s1, const char *restrict s2)
{
    return micros_stpcpy_core(s1, s2);
}

char *stpncpy(char *restrict s1, const char *restrict s2, size_t n)
{
    return micros_stpncpy_core(s1, s2, n);
}

void *memccpy(void *restrict s1, const void *restrict s2, int c, size_t n)
{
    return micros_memccpy_core(s1, s2, c, n);
}

int strcoll(const char *s1, const char *s2)
{
    return strcmp(s1, s2);
}

int strcoll_l(const char *s1, const char *s2, locale_t locale)
{
    (void)locale;
    return strcmp(s1, s2);
}

size_t strxfrm(char *restrict s1, const char *restrict s2, size_t n)
{
    size_t len = strlen(s2);

    if (s1 != NULL && n > 0) {
        size_t copy = len < n - 1U ? len : n - 1U;

        if (copy > 0) {
            memcpy(s1, s2, copy);
        }
        s1[copy] = '\0';
    }
    return len;
}

size_t strxfrm_l(char *restrict s1, const char *restrict s2, size_t n, locale_t locale)
{
    (void)locale;
    return strxfrm(s1, s2, n);
}

char *strerror_l(int errnum, locale_t locale)
{
    (void)locale;
    return strerror(errnum);
}

char *strsignal(int signum)
{
    static char rt_buf[32];

    return (char *)micros_strsignal_core(signum, rt_buf, sizeof(rt_buf));
}

int sig2str(int signum, char *str)
{
    return micros_sig2str_core(signum, str);
}

int str2sig(const char *restrict str, int *restrict pnum)
{
    return micros_str2sig_core(str, pnum);
}

void psignal(int signum, const char *message)
{
    int saved = errno;
    char rt_buf[32];
    const char *desc = micros_strsignal_core(signum, rt_buf, sizeof(rt_buf));

    if (message != NULL && message[0] != '\0') {
        (void)fprintf(stderr, "%s: %s\n", message, desc);
    } else {
        (void)fprintf(stderr, "%s\n", desc);
    }
    errno = saved;
}

void psiginfo(const siginfo_t *pinfo, const char *message)
{
    int saved = errno;
    char rt_buf[32];
    int signo = pinfo != NULL ? pinfo->si_signo : -1;
    const char *desc = micros_strsignal_core(signo, rt_buf, sizeof(rt_buf));

    if (message != NULL && message[0] != '\0') {
        (void)fprintf(stderr, "%s: %s\n", message, desc);
    } else {
        (void)fprintf(stderr, "%s\n", desc);
    }
    errno = saved;
}

int getsubopt(char **optionp, char *const *keylistp, char **valuep)
{
    return micros_getsubopt_core(optionp, keylistp, valuep);
}

int strcasecmp_l(const char *a, const char *b, locale_t locale)
{
    (void)locale;
    return strcasecmp(a, b);
}

int strncasecmp_l(const char *a, const char *b, size_t n, locale_t locale)
{
    (void)locale;
    return strncasecmp(a, b, n);
}

int isalnum_l(int c, locale_t loc) { (void)loc; return isalnum(c); }
int isalpha_l(int c, locale_t loc) { (void)loc; return isalpha(c); }
int isblank_l(int c, locale_t loc) { (void)loc; return isblank(c); }
int iscntrl_l(int c, locale_t loc) { (void)loc; return iscntrl(c); }
int isdigit_l(int c, locale_t loc) { (void)loc; return isdigit(c); }
int isgraph_l(int c, locale_t loc) { (void)loc; return isgraph(c); }
int islower_l(int c, locale_t loc) { (void)loc; return islower(c); }
int isprint_l(int c, locale_t loc) { (void)loc; return isprint(c); }
int ispunct_l(int c, locale_t loc) { (void)loc; return ispunct(c); }
int isspace_l(int c, locale_t loc) { (void)loc; return isspace(c); }
int isupper_l(int c, locale_t loc) { (void)loc; return isupper(c); }
int isxdigit_l(int c, locale_t loc) { (void)loc; return isxdigit(c); }
int tolower_l(int c, locale_t loc) { (void)loc; return tolower(c); }
int toupper_l(int c, locale_t loc) { (void)loc; return toupper(c); }

intmax_t imaxabs(intmax_t j)
{
    return j < 0 ? -j : j;
}

imaxdiv_t imaxdiv(intmax_t numer, intmax_t denom)
{
    imaxdiv_t res = {.quot = numer / denom, .rem = numer % denom};

    return res;
}

intmax_t wcstoimax(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    return (intmax_t)wcstoll(nptr, endptr, base);
}

uintmax_t wcstoumax(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    return (uintmax_t)wcstoull(nptr, endptr, base);
}

int alphasort(const struct dirent **d1, const struct dirent **d2)
{
    return strcoll((*d1)->d_name, (*d2)->d_name);
}

static int i8_scandir_cmp(const void *a, const void *b, void *ctx)
{
    int (*compar)(const struct dirent **, const struct dirent **) =
        *(int (**)(const struct dirent **, const struct dirent **))ctx;

    return compar((const struct dirent **)a, (const struct dirent **)b);
}

int scandir(
    const char *dir,
    struct dirent ***namelist,
    int (*sel)(const struct dirent *),
    int (*compar)(const struct dirent **, const struct dirent **)
)
{
    DIR *dp;
    struct dirent **list = NULL;
    size_t count = 0;
    size_t cap = 0;
    struct dirent *ent;

    if (dir == NULL || namelist == NULL) {
        errno = EINVAL;
        return -1;
    }
    dp = opendir(dir);
    if (dp == NULL) {
        return -1;
    }
    for (;;) {
        int saved_errno = errno;

        errno = 0;
        ent = readdir(dp);
        if (ent == NULL) {
            if (errno != 0) {
                int rerr = errno;

                for (size_t i = 0; i < count; ++i) {
                    free(list[i]);
                }
                free(list);
                (void)closedir(dp);
                errno = rerr;
                return -1;
            }
            errno = saved_errno;
            break;
        }
        errno = saved_errno;
        if (sel != NULL && sel(ent) == 0) {
            continue;
        }
        {
            struct dirent *copy = (struct dirent *)malloc(sizeof(*copy));

            if (copy == NULL) {
                for (size_t i = 0; i < count; ++i) {
                    free(list[i]);
                }
                free(list);
                (void)closedir(dp);
                errno = ENOMEM;
                return -1;
            }
            memcpy(copy, ent, sizeof(*copy));
            if (count == cap) {
                size_t ncap = cap == 0 ? 8U : cap * 2U;
                struct dirent **grown = (struct dirent **)reallocarray(list, ncap, sizeof(*grown));

                if (grown == NULL) {
                    free(copy);
                    for (size_t i = 0; i < count; ++i) {
                        free(list[i]);
                    }
                    free(list);
                    (void)closedir(dp);
                    errno = ENOMEM;
                    return -1;
                }
                list = grown;
                cap = ncap;
            }
            list[count++] = copy;
        }
    }
    (void)closedir(dp);
    if (compar != NULL && count > 1U) {
        qsort_r(list, count, sizeof(*list), i8_scandir_cmp, (void *)&compar);
    }
    *namelist = list;
    return (int)count;
}
