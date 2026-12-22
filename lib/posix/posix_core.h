#ifndef PLIBC_LIB_POSIX_CORE_H
#define PLIBC_LIB_POSIX_CORE_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"

enum {
    PLIBC_EPERM = 1,
    PLIBC_ENOENT = 2,
    PLIBC_ESRCH = 3,
    PLIBC_EINTR = 4,
    PLIBC_EIO = 5,
    PLIBC_ENXIO = 6,
    PLIBC_E2BIG = 7,
    PLIBC_ENOEXEC = 8,
    PLIBC_EBADF = 9,
    PLIBC_ECHILD = 10,
    PLIBC_EAGAIN = 11,
    PLIBC_ENOMEM = 12,
    PLIBC_EACCES = 13,
    PLIBC_EFAULT = 14,
    PLIBC_EBUSY = 16,
    PLIBC_EEXIST = 17,
    PLIBC_EXDEV = 18,
    PLIBC_ENODEV = 19,
    PLIBC_ENOTDIR = 20,
    PLIBC_EISDIR = 21,
    PLIBC_EINVAL = 22,
    PLIBC_ENFILE = 23,
    PLIBC_EMFILE = 24,
    PLIBC_ENOTTY = 25,
    PLIBC_ETXTBSY = 26,
    PLIBC_EFBIG = 27,
    PLIBC_ENOSPC = 28,
    PLIBC_ESPIPE = 29,
    PLIBC_EROFS = 30,
    PLIBC_EMLINK = 31,
    PLIBC_EPIPE = 32,
    PLIBC_EDOM = 33,
    PLIBC_ERANGE = 34,
    PLIBC_EDEADLK = 35,
    PLIBC_ENAMETOOLONG = 36,
    PLIBC_ENOLCK = 37,
    PLIBC_ENOSYS = 38,
    PLIBC_ENOTEMPTY = 39,
    PLIBC_ELOOP = 40,
    PLIBC_ENOMSG = 42,
    PLIBC_EIDRM = 43,
    PLIBC_ENOLINK = 67,
    PLIBC_EPROTO = 71,
    PLIBC_EMULTIHOP = 72,
    PLIBC_EBADMSG = 74,
    PLIBC_EOVERFLOW = 75,
    PLIBC_EILSEQ = 84,
    PLIBC_ENOTSOCK = 88,
    PLIBC_EDESTADDRREQ = 89,
    PLIBC_EMSGSIZE = 90,
    PLIBC_EPROTOTYPE = 91,
    PLIBC_ENOPROTOOPT = 92,
    PLIBC_EPROTONOSUPPORT = 93,
    PLIBC_ESOCKTNOSUPPORT = 94,
    PLIBC_ENOTSUP = 95,
    PLIBC_EAFNOSUPPORT = 97,
    PLIBC_EADDRINUSE = 98,
    PLIBC_EADDRNOTAVAIL = 99,
    PLIBC_ENETDOWN = 100,
    PLIBC_ENETUNREACH = 101,
    PLIBC_ENETRESET = 102,
    PLIBC_ECONNABORTED = 103,
    PLIBC_ECONNRESET = 104,
    PLIBC_ENOBUFS = 105,
    PLIBC_EISCONN = 106,
    PLIBC_ENOTCONN = 107,
    PLIBC_ETIMEDOUT = 110,
    PLIBC_ECONNREFUSED = 111,
    PLIBC_EHOSTUNREACH = 113,
    PLIBC_EALREADY = 114,
    PLIBC_EINPROGRESS = 115,
    PLIBC_ESTALE = 116,
    PLIBC_EDQUOT = 122,
    PLIBC_ECANCELED = 125,
    PLIBC_EOWNERDEAD = 130,
    PLIBC_ENOTRECOVERABLE = 131,
};

int plibc_errno_from_pm(enum pm_result result);
int plibc_errno_from_vfs(enum vfs_result result);
int plibc_errno_from_vm(enum vm_user_result result);
int plibc_errno_from_client(enum app_client_error error);
const char *plibc_strerror_text(int errnum);

typedef void *(*plibc_page_alloc_fn)(void *context, size_t size);
typedef int (*plibc_page_free_fn)(void *context, void *address, size_t size);

struct plibc_alloc_chunk;
struct plibc_alloc_block;

enum {
    PLIBC_ALLOC_BINS = 10,
};

struct plibc_allocator {
    plibc_page_alloc_fn page_alloc;
    plibc_page_free_fn page_free;
    void *context;
    struct plibc_alloc_chunk *chunks;
    struct plibc_alloc_block *free_bins[PLIBC_ALLOC_BINS];
    uint32_t free_mask;
    size_t mapped_bytes;
    size_t active_allocations;
};

void plibc_alloc_init(
    struct plibc_allocator *alloc,
    plibc_page_alloc_fn page_alloc,
    plibc_page_free_fn page_free,
    void *context
);
void *plibc_alloc_malloc(struct plibc_allocator *alloc, size_t size);
void *plibc_alloc_calloc(struct plibc_allocator *alloc, size_t nmemb, size_t size);
void *plibc_alloc_aligned(
    struct plibc_allocator *alloc,
    size_t alignment,
    size_t size
);
void *plibc_alloc_realloc(struct plibc_allocator *alloc, void *ptr, size_t size);
void plibc_alloc_free(struct plibc_allocator *alloc, void *ptr);
bool plibc_alloc_validate(const struct plibc_allocator *alloc);

int plibc_vsnprintf_ex(
    char *restrict dst,
    size_t size,
    const char *restrict fmt,
    va_list ap,
    bool write_n
);
int plibc_vsnprintf(
    char *restrict dst,
    size_t size,
    const char *restrict fmt,
    va_list ap
);
int plibc_snprintf(char *restrict dst, size_t size, const char *restrict fmt, ...);

long long plibc_strtoll(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);
unsigned long long plibc_strtoull(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);
long plibc_strtol(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);
unsigned long plibc_strtoul(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
);

void plibc_qsort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);
void plibc_qsort_r(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *, void *),
    void *arg
);
void *plibc_bsearch(
    const void *key,
    const void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
);
char *plibc_strcasestr(const char *haystack, const char *needle);

struct plibc_getopt_state {
    char *optarg;
    int optind;
    int opterr;
    int optopt;
    int subind;
    int last_optind;
    const char *last_arg;
};

int plibc_getopt(
    int argc,
    char *const argv[],
    const char *optstring,
    struct plibc_getopt_state *state
);

bool plibc_normalize_path(
    const char *base_cwd,
    const char *path,
    char *out,
    size_t out_size
);

bool plibc_parse_shebang(
    const char *buf,
    size_t len,
    bool truncated,
    char *interp,
    size_t interp_cap,
    char *arg,
    size_t arg_cap,
    bool *has_arg
);

uint64_t plibc_q16_to_f64_bits(uint32_t fixed);

#endif
