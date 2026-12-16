#ifndef MICROS_LIB_POSIX_CORE_H
#define MICROS_LIB_POSIX_CORE_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"

enum {
    MICROS_POSIX_EPERM = 1,
    MICROS_POSIX_ENOENT = 2,
    MICROS_POSIX_ESRCH = 3,
    MICROS_POSIX_EINTR = 4,
    MICROS_POSIX_EIO = 5,
    MICROS_POSIX_ENXIO = 6,
    MICROS_POSIX_E2BIG = 7,
    MICROS_POSIX_ENOEXEC = 8,
    MICROS_POSIX_EBADF = 9,
    MICROS_POSIX_ECHILD = 10,
    MICROS_POSIX_EAGAIN = 11,
    MICROS_POSIX_ENOMEM = 12,
    MICROS_POSIX_EACCES = 13,
    MICROS_POSIX_EFAULT = 14,
    MICROS_POSIX_EBUSY = 16,
    MICROS_POSIX_EEXIST = 17,
    MICROS_POSIX_EXDEV = 18,
    MICROS_POSIX_ENODEV = 19,
    MICROS_POSIX_ENOTDIR = 20,
    MICROS_POSIX_EISDIR = 21,
    MICROS_POSIX_EINVAL = 22,
    MICROS_POSIX_ENFILE = 23,
    MICROS_POSIX_EMFILE = 24,
    MICROS_POSIX_ENOTTY = 25,
    MICROS_POSIX_ETXTBSY = 26,
    MICROS_POSIX_EFBIG = 27,
    MICROS_POSIX_ENOSPC = 28,
    MICROS_POSIX_ESPIPE = 29,
    MICROS_POSIX_EROFS = 30,
    MICROS_POSIX_EMLINK = 31,
    MICROS_POSIX_EPIPE = 32,
    MICROS_POSIX_EDOM = 33,
    MICROS_POSIX_ERANGE = 34,
    MICROS_POSIX_EDEADLK = 35,
    MICROS_POSIX_ENAMETOOLONG = 36,
    MICROS_POSIX_ENOLCK = 37,
    MICROS_POSIX_ENOSYS = 38,
    MICROS_POSIX_ENOTEMPTY = 39,
    MICROS_POSIX_ELOOP = 40,
    MICROS_POSIX_ENOMSG = 42,
    MICROS_POSIX_EIDRM = 43,
    MICROS_POSIX_ENOLINK = 67,
    MICROS_POSIX_EPROTO = 71,
    MICROS_POSIX_EMULTIHOP = 72,
    MICROS_POSIX_EBADMSG = 74,
    MICROS_POSIX_EOVERFLOW = 75,
    MICROS_POSIX_EILSEQ = 84,
    MICROS_POSIX_ENOTSOCK = 88,
    MICROS_POSIX_EDESTADDRREQ = 89,
    MICROS_POSIX_EMSGSIZE = 90,
    MICROS_POSIX_EPROTOTYPE = 91,
    MICROS_POSIX_ENOPROTOOPT = 92,
    MICROS_POSIX_EPROTONOSUPPORT = 93,
    MICROS_POSIX_ESOCKTNOSUPPORT = 94,
    MICROS_POSIX_ENOTSUP = 95,
    MICROS_POSIX_EAFNOSUPPORT = 97,
    MICROS_POSIX_EADDRINUSE = 98,
    MICROS_POSIX_EADDRNOTAVAIL = 99,
    MICROS_POSIX_ENETDOWN = 100,
    MICROS_POSIX_ENETUNREACH = 101,
    MICROS_POSIX_ENETRESET = 102,
    MICROS_POSIX_ECONNABORTED = 103,
    MICROS_POSIX_ECONNRESET = 104,
    MICROS_POSIX_ENOBUFS = 105,
    MICROS_POSIX_EISCONN = 106,
    MICROS_POSIX_ENOTCONN = 107,
    MICROS_POSIX_ETIMEDOUT = 110,
    MICROS_POSIX_ECONNREFUSED = 111,
    MICROS_POSIX_EHOSTUNREACH = 113,
    MICROS_POSIX_EALREADY = 114,
    MICROS_POSIX_EINPROGRESS = 115,
    MICROS_POSIX_ESTALE = 116,
    MICROS_POSIX_EDQUOT = 122,
    MICROS_POSIX_ECANCELED = 125,
    MICROS_POSIX_EOWNERDEAD = 130,
    MICROS_POSIX_ENOTRECOVERABLE = 131,
};

int micros_posix_errno_from_pm(enum micros_pm_result result);
int micros_posix_errno_from_vfs(enum micros_vfs_result result);
int micros_posix_errno_from_vm(enum micros_vm_user_result result);
int micros_posix_errno_from_client(enum micros_application_client_error error);
const char *micros_posix_strerror_text(int errnum);

typedef void *(*micros_posix_page_alloc_fn)(void *context, size_t size);
typedef int (*micros_posix_page_free_fn)(void *context, void *address, size_t size);

struct micros_posix_alloc_chunk;
struct micros_posix_alloc_block;

enum {
    MICROS_POSIX_ALLOC_BINS = 10,
};

struct micros_posix_allocator {
    micros_posix_page_alloc_fn page_alloc;
    micros_posix_page_free_fn page_free;
    void *context;
    struct micros_posix_alloc_chunk *chunks;
    struct micros_posix_alloc_block *free_bins[MICROS_POSIX_ALLOC_BINS];
    uint32_t free_mask;
    size_t mapped_bytes;
    size_t active_allocations;
};

void micros_posix_alloc_init(
    struct micros_posix_allocator *alloc,
    micros_posix_page_alloc_fn page_alloc,
    micros_posix_page_free_fn page_free,
    void *context
);
void *micros_posix_alloc_malloc(struct micros_posix_allocator *alloc, size_t size);
void *micros_posix_alloc_calloc(struct micros_posix_allocator *alloc, size_t nmemb, size_t size);
void *micros_posix_alloc_aligned(
    struct micros_posix_allocator *alloc,
    size_t alignment,
    size_t size
);
void *micros_posix_alloc_realloc(struct micros_posix_allocator *alloc, void *ptr, size_t size);
void micros_posix_alloc_free(struct micros_posix_allocator *alloc, void *ptr);
bool micros_posix_alloc_validate(const struct micros_posix_allocator *alloc);

int micros_posix_vsnprintf_ex(
    char *restrict dst,
    size_t size,
    const char *restrict fmt,
    va_list ap,
    bool write_n
);
int micros_posix_vsnprintf(
    char *restrict dst,
    size_t size,
    const char *restrict fmt,
    va_list ap
);
int micros_posix_snprintf(char *restrict dst, size_t size, const char *restrict fmt, ...);

long long micros_posix_strtoll(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);
unsigned long long micros_posix_strtoull(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);
long micros_posix_strtol(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);
unsigned long micros_posix_strtoul(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);

void micros_posix_qsort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);
void micros_posix_qsort_r(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *, void *),
    void *arg
);
void *micros_posix_bsearch(
    const void *key,
    const void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);

struct micros_posix_getopt_state {
    char *optarg;
    int optind;
    int opterr;
    int optopt;
    int subind;
    int last_optind;
    const char *last_arg;
};

int micros_posix_getopt(
    int argc,
    char *const argv[],
    const char *optstring,
    struct micros_posix_getopt_state *state
);

bool micros_posix_normalize_path(
    const char *base_cwd,
    const char *path,
    char *out,
    size_t out_size
);

bool micros_posix_parse_shebang(
    const char *buf,
    size_t len,
    bool truncated,
    char *interp,
    size_t interp_cap,
    char *arg,
    size_t arg_cap,
    bool *has_arg
);

uint64_t micros_posix_q16_to_f64_bits(uint32_t fixed);

#endif
