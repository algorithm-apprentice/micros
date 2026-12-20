#include "lib/posix/posix_internal.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <unistd.h>

#include "lib/runtime/memory.h"

struct micros_posix_allocator micros_posix_heap;
static uint32_t sym_heap_lock_word;
static uint32_t sym_env_lock_word;

static void sym_spin_lock(uint32_t *lk)
{
    for (uint32_t spins = 0;;) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                lk, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static void sym_spin_unlock(uint32_t *lk)
{
    __atomic_store_n(lk, 0U, __ATOMIC_RELEASE);
}

void micros_posix_heap_lock(void)
{
    sym_spin_lock(&sym_heap_lock_word);
}

void micros_posix_heap_unlock(void)
{
    sym_spin_unlock(&sym_heap_lock_word);
}

void micros_posix_libc_atfork_prepare(void)
{
    sym_spin_lock(&sym_env_lock_word);
    sym_spin_lock(&sym_heap_lock_word);
}

void micros_posix_libc_atfork_parent(void)
{
    sym_spin_unlock(&sym_heap_lock_word);
    sym_spin_unlock(&sym_env_lock_word);
}

void micros_posix_libc_atfork_child(void)
{
    __atomic_store_n(&sym_heap_lock_word, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&sym_env_lock_word, 0U, __ATOMIC_RELAXED);
}

char *optarg;
int optind = 1;
int opterr = 1;
int optopt;
int optreset;
static int sym_getopt_subind;
static int sym_getopt_last_optind;
static const char *sym_getopt_last_arg;
static char *sym_strtok_saved;
static uint32_t sym_rand_state = 1U;
static char **sym_env_storage;
static uint8_t *sym_env_entry_owned;
static size_t sym_env_cap;
static size_t sym_env_count;
static bool sym_env_owned;

static void *sym_page_alloc(void *ctx, size_t size)
{
    struct micros_application_vm_result res = {0};
    size_t aligned;

    (void)ctx;
    if (size == 0 || size > SIZE_MAX - 4095U) {
        return NULL;
    }
    aligned = (size + 4095U) & ~(size_t)4095U;
    if (
        micros_application_mmap(
            0, aligned, VM_PROT_READ | VM_PROT_WRITE,
            VM_MAP_PRIVATE | VM_MAP_ANONYMOUS, &res
        ) != MICROS_APPLICATION_CLIENT_OK
        || res.result != VM_USER_RESULT_OK
    ) {
        return NULL;
    }
    return (void *)(uintptr_t)res.address;
}

static int sym_page_free(void *ctx, void *addr, size_t size)
{
    struct micros_application_vm_result res = {0};
    size_t aligned;

    (void)ctx;
    if (addr == NULL || size == 0 || size > SIZE_MAX - 4095U) {
        return -1;
    }
    aligned = (size + 4095U) & ~(size_t)4095U;
    return (
        micros_application_munmap((uint64_t)(uintptr_t)addr, aligned, &res)
            == MICROS_APPLICATION_CLIENT_OK
        && res.result == VM_USER_RESULT_OK
    ) ? 0 : -1;
}

void micros_posix_heap_init(void)
{
    micros_posix_alloc_init(&micros_posix_heap, sym_page_alloc, sym_page_free, NULL);
}

void micros_posix_env_init(char **envp)
{
    static char *empty_env[1] = {NULL};

    environ = envp != NULL ? envp : empty_env;
    sym_env_storage = NULL;
    sym_env_entry_owned = NULL;
    sym_env_cap = 0;
    sym_env_count = 0;
    sym_env_owned = false;
}

/* Allocator */
void *malloc(size_t size)
{
    void *p;

    micros_posix_heap_lock();
    p = micros_posix_alloc_malloc(&micros_posix_heap, size);
    micros_posix_heap_unlock();
    if (p == NULL) {
        errno = ENOMEM;
    }
    return p;
}

void *calloc(size_t nmemb, size_t size)
{
    void *p;

    micros_posix_heap_lock();
    p = micros_posix_alloc_calloc(&micros_posix_heap, nmemb, size);
    micros_posix_heap_unlock();
    if (p == NULL) {
        errno = ENOMEM;
    }
    return p;
}

void *realloc(void *ptr, size_t size)
{
    void *p;

    micros_posix_heap_lock();
    p = micros_posix_alloc_realloc(&micros_posix_heap, ptr, size);
    micros_posix_heap_unlock();
    if (p == NULL && size != 0) {
        errno = ENOMEM;
    }
    return p;
}

void free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    micros_posix_heap_lock();
    micros_posix_alloc_free(&micros_posix_heap, ptr);
    micros_posix_heap_unlock();
}

/* ctype */
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isblank(int c) { return c == ' ' || c == '\t'; }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
int iscntrl(int c) { return (c >= 0 && c < 0x20) || c == 0x7f; }
int isprint(int c) { return c >= 0x20 && c <= 0x7e; }
int isgraph(int c) { return c > 0x20 && c <= 0x7e; }
int ispunct(int c) { return isgraph(c) && !isalnum(c); }
int tolower(int c) { return isupper(c) ? c + ('a' - 'A') : c; }
int toupper(int c) { return islower(c) ? c - ('a' - 'A') : c; }
int isascii(int c) { return (c & ~0x7f) == 0; }
int toascii(int c) { return c & 0x7f; }

/* Memory & string operations (memcpy/memset provided by lib/runtime/memory_symbols.c) */
void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    if (d == s || n == 0) {
        return dst;
    }
    if ((uintptr_t)d < (uintptr_t)s) {
        for (size_t i = 0; i < n; ++i) {
            d[i] = s[i];
        }
    } else {
        for (size_t i = n; i > 0; --i) {
            d[i - 1] = s[i - 1];
        }
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;

    for (size_t i = 0; i < n; ++i) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = (const uint8_t *)s;
    uint8_t target = (uint8_t)c;

    for (size_t i = 0; i < n; ++i) {
        if (p[i] == target) {
            return (void *)(p + i);
        }
    }
    return NULL;
}

size_t strlen(const char *s)
{
    size_t n = 0;

    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

size_t strnlen(const char *s, size_t maxlen)
{
    size_t n = 0;

    while (n < maxlen && s[n] != '\0') {
        ++n;
    }
    return n;
}

char *strcpy(char *restrict dst, const char *restrict src)
{
    size_t i = 0;

    do {
        dst[i] = src[i];
    } while (src[i++] != '\0');
    return dst;
}

char *strncpy(char *restrict dst, const char *restrict src, size_t n)
{
    size_t i = 0;

    while (i < n && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    while (i < n) {
        dst[i++] = '\0';
    }
    return dst;
}

char *strcat(char *restrict dst, const char *restrict src)
{
    size_t len = strlen(dst);

    (void)strcpy(dst + len, src);
    return dst;
}

char *strncat(char *restrict dst, const char *restrict src, size_t n)
{
    size_t len = strlen(dst);
    size_t i = 0;

    while (i < n && src[i] != '\0') {
        dst[len + i] = src[i];
        ++i;
    }
    dst[len + i] = '\0';
    return dst;
}

int strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
    }
    return 0;
}

int strcasecmp(const char *a, const char *b)
{
    while (*a != '\0' && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);

        if (ca != cb || a[i] == '\0') {
            return ca - cb;
        }
    }
    return 0;
}

int ffs(int value)
{
    unsigned int u = (unsigned int)value;

    if (u == 0) {
        return 0;
    }
    for (int bit = 1; bit <= 32; ++bit) {
        if ((u & 1U) != 0) {
            return bit;
        }
        u >>= 1;
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    char target = (char)c;

    for (;;) {
        if (*s == target) {
            return (char *)s;
        }
        if (*s == '\0') {
            return NULL;
        }
        ++s;
    }
}

char *strrchr(const char *s, int c)
{
    char target = (char)c;
    const char *last = NULL;

    for (;;) {
        if (*s == target) {
            last = s;
        }
        if (*s == '\0') {
            return (char *)last;
        }
        ++s;
    }
}

char *strstr(const char *haystack, const char *needle)
{
    size_t nlen = strlen(needle);

    if (nlen == 0) {
        return (char *)haystack;
    }
    for (; *haystack != '\0'; ++haystack) {
        if (*haystack == *needle && strncmp(haystack, needle, nlen) == 0) {
            return (char *)haystack;
        }
    }
    return NULL;
}

size_t strspn(const char *s, const char *accept)
{
    size_t n = 0;

    while (s[n] != '\0' && strchr(accept, (unsigned char)s[n]) != NULL) {
        ++n;
    }
    return n;
}

size_t strcspn(const char *s, const char *reject)
{
    size_t n = 0;

    while (s[n] != '\0' && strchr(reject, (unsigned char)s[n]) == NULL) {
        ++n;
    }
    return n;
}

char *strpbrk(const char *s, const char *accept)
{
    while (*s != '\0') {
        if (strchr(accept, (unsigned char)*s) != NULL) {
            return (char *)s;
        }
        ++s;
    }
    return NULL;
}

char *strtok_r(char *restrict str, const char *restrict delim, char **restrict saveptr)
{
    char *p = str != NULL ? str : *saveptr;
    char *start;

    if (p == NULL) {
        return NULL;
    }
    p += strspn(p, delim);
    if (*p == '\0') {
        *saveptr = p;
        return NULL;
    }
    start = p;
    p += strcspn(p, delim);
    if (*p != '\0') {
        *p++ = '\0';
    }
    *saveptr = p;
    return start;
}

char *strtok(char *restrict str, const char *restrict delim)
{
    return strtok_r(str, delim, &sym_strtok_saved);
}

char *strdup(const char *s)
{
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1U);

    if (copy != NULL) {
        (void)micros_runtime_memcpy(copy, s, len + 1U);
    }
    return copy;
}

char *strndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char *copy = (char *)malloc(len + 1U);

    if (copy != NULL) {
        if (len > 0) {
            (void)micros_runtime_memcpy(copy, s, len);
        }
        copy[len] = '\0';
    }
    return copy;
}

char *strerror(int errnum)
{
    return (char *)micros_posix_strerror_text(errnum);
}

int strerror_r(int errnum, char *buf, size_t buflen)
{
    const char *msg = micros_posix_strerror_text(errnum);
    size_t len = strlen(msg);

    if (buf == NULL || buflen == 0 || len + 1U > buflen) {
        return ERANGE;
    }
    (void)micros_runtime_memcpy(buf, msg, len + 1U);
    return 0;
}

/* Number parsing, math, sort, search */
long strtol(const char *restrict nptr, char **restrict endptr, int base)
{
    int err = 0;
    long v = micros_posix_strtol(nptr, endptr, base, &err);

    if (err != 0) {
        errno = err;
    }
    return v;
}

unsigned long strtoul(const char *restrict nptr, char **restrict endptr, int base)
{
    int err = 0;
    unsigned long v = micros_posix_strtoul(nptr, endptr, base, &err);

    if (err != 0) {
        errno = err;
    }
    return v;
}

long long strtoll(const char *restrict nptr, char **restrict endptr, int base)
{
    int err = 0;
    long long v = micros_posix_strtoll(nptr, endptr, base, &err);

    if (err != 0) {
        errno = err;
    }
    return v;
}

unsigned long long strtoull(const char *restrict nptr, char **restrict endptr, int base)
{
    int err = 0;
    unsigned long long v = micros_posix_strtoull(nptr, endptr, base, &err);

    if (err != 0) {
        errno = err;
    }
    return v;
}

intmax_t strtoimax(const char *restrict nptr, char **restrict endptr, int base)
{
    return (intmax_t)strtoll(nptr, endptr, base);
}

uintmax_t strtoumax(const char *restrict nptr, char **restrict endptr, int base)
{
    return (uintmax_t)strtoull(nptr, endptr, base);
}

int atoi(const char *nptr) { return (int)strtol(nptr, NULL, 10); }
long atol(const char *nptr) { return strtol(nptr, NULL, 10); }
long long atoll(const char *nptr) { return strtoll(nptr, NULL, 10); }

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }

div_t div(int numer, int denom)
{
    div_t r = {.quot = numer / denom, .rem = numer % denom};

    return r;
}

ldiv_t ldiv(long numer, long denom)
{
    ldiv_t r = {.quot = numer / denom, .rem = numer % denom};

    return r;
}

void qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *))
{
    micros_posix_qsort(base, nmemb, size, compar);
}

void *bsearch(
    const void *key,
    const void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
)
{
    return micros_posix_bsearch(key, base, nmemb, size, compar);
}

int rand_r(unsigned int *seed)
{
    if (seed == NULL) {
        return 0;
    }
    *seed = *seed * UINT32_C(1103515245) + UINT32_C(12345);
    return (int)((*seed >> 16) & UINT32_C(0x7fff));
}

int rand(void)
{
    return rand_r(&sym_rand_state);
}

void srand(unsigned int seed)
{
    sym_rand_state = seed;
}

/* Environment */
static bool sym_env_ensure_owned(void)
{
    size_t n = 0;
    size_t cap;
    char **arr;
    uint8_t *owned;

    if (sym_env_owned && environ == sym_env_storage) {
        return true;
    }
    if (environ != NULL) {
        while (environ[n] != NULL) {
            ++n;
        }
    }
    cap = n + 8U;
    arr = (char **)calloc(cap, sizeof(char *));
    owned = (uint8_t *)calloc(cap, sizeof(uint8_t));
    if (arr == NULL || owned == NULL) {
        free(arr);
        free(owned);
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        arr[i] = environ[i];
    }
    sym_env_storage = arr;
    sym_env_entry_owned = owned;
    sym_env_cap = cap;
    sym_env_count = n;
    sym_env_owned = true;
    environ = arr;
    return true;
}

static bool sym_env_grow(void)
{
    size_t new_cap = sym_env_cap * 2U;
    char **grown;
    uint8_t *grown_owned;

    if (new_cap < sym_env_cap || new_cap > SIZE_MAX / sizeof(char *)) {
        return false;
    }
    grown = (char **)realloc(sym_env_storage, new_cap * sizeof(char *));
    if (grown == NULL) {
        return false;
    }
    sym_env_storage = grown;
    environ = grown;
    grown_owned = (uint8_t *)realloc(sym_env_entry_owned, new_cap * sizeof(uint8_t));
    if (grown_owned == NULL) {
        return false;
    }
    sym_env_entry_owned = grown_owned;
    sym_env_cap = new_cap;
    return true;
}

char *getenv(const char *name)
{
    size_t nlen;
    char *found = NULL;

    if (name == NULL || name[0] == '\0' || strchr(name, '=') != NULL) {
        return NULL;
    }
    nlen = strlen(name);
    sym_spin_lock(&sym_env_lock_word);
    if (environ != NULL) {
        for (size_t i = 0; environ[i] != NULL; ++i) {
            if (strncmp(environ[i], name, nlen) == 0 && environ[i][nlen] == '=') {
                found = environ[i] + nlen + 1U;
                break;
            }
        }
    }
    sym_spin_unlock(&sym_env_lock_word);
    return found;
}

int setenv(const char *name, const char *value, int overwrite)
{
    size_t nlen;
    size_t vlen;
    char *entry;

    if (name == NULL || name[0] == '\0' || strchr(name, '=') != NULL || value == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    nlen = strlen(name);
    vlen = strlen(value);
    sym_spin_lock(&sym_env_lock_word);
    if (!sym_env_ensure_owned()) {
        sym_spin_unlock(&sym_env_lock_word);
        return micros_posix_set_errno(ENOMEM);
    }
    for (size_t i = 0; i < sym_env_count; ++i) {
        if (strncmp(sym_env_storage[i], name, nlen) == 0 && sym_env_storage[i][nlen] == '=') {
            if (!overwrite) {
                sym_spin_unlock(&sym_env_lock_word);
                return 0;
            }
            entry = (char *)malloc(nlen + vlen + 2U);
            if (entry == NULL) {
                sym_spin_unlock(&sym_env_lock_word);
                return micros_posix_set_errno(ENOMEM);
            }
            (void)micros_runtime_memcpy(entry, name, nlen);
            entry[nlen] = '=';
            (void)micros_runtime_memcpy(entry + nlen + 1U, value, vlen + 1U);
            if (sym_env_entry_owned[i] != 0) {
                free(sym_env_storage[i]);
            }
            sym_env_storage[i] = entry;
            sym_env_entry_owned[i] = 1U;
            sym_spin_unlock(&sym_env_lock_word);
            return 0;
        }
    }
    if (sym_env_count + 1U >= sym_env_cap && !sym_env_grow()) {
        sym_spin_unlock(&sym_env_lock_word);
        return micros_posix_set_errno(ENOMEM);
    }
    entry = (char *)malloc(nlen + vlen + 2U);
    if (entry == NULL) {
        sym_spin_unlock(&sym_env_lock_word);
        return micros_posix_set_errno(ENOMEM);
    }
    (void)micros_runtime_memcpy(entry, name, nlen);
    entry[nlen] = '=';
    (void)micros_runtime_memcpy(entry + nlen + 1U, value, vlen + 1U);
    sym_env_storage[sym_env_count] = entry;
    sym_env_entry_owned[sym_env_count] = 1U;
    ++sym_env_count;
    sym_env_storage[sym_env_count] = NULL;
    sym_env_entry_owned[sym_env_count] = 0U;
    sym_spin_unlock(&sym_env_lock_word);
    return 0;
}

int unsetenv(const char *name)
{
    size_t nlen;

    if (name == NULL || name[0] == '\0' || strchr(name, '=') != NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    nlen = strlen(name);
    sym_spin_lock(&sym_env_lock_word);
    if (!sym_env_ensure_owned()) {
        sym_spin_unlock(&sym_env_lock_word);
        return micros_posix_set_errno(ENOMEM);
    }
    for (size_t i = 0; i < sym_env_count; ) {
        if (strncmp(sym_env_storage[i], name, nlen) == 0 && sym_env_storage[i][nlen] == '=') {
            if (sym_env_entry_owned[i] != 0) {
                free(sym_env_storage[i]);
            }
            for (size_t j = i; j < sym_env_count; ++j) {
                sym_env_storage[j] = sym_env_storage[j + 1U];
                sym_env_entry_owned[j] = sym_env_entry_owned[j + 1U];
            }
            --sym_env_count;
        } else {
            ++i;
        }
    }
    sym_spin_unlock(&sym_env_lock_word);
    return 0;
}

int putenv(char *string)
{
    char *eq;
    size_t nlen;

    if (string == NULL || (eq = strchr(string, '=')) == NULL || eq == string) {
        return micros_posix_set_errno(EINVAL);
    }
    nlen = (size_t)(eq - string);
    sym_spin_lock(&sym_env_lock_word);
    if (!sym_env_ensure_owned()) {
        sym_spin_unlock(&sym_env_lock_word);
        return micros_posix_set_errno(ENOMEM);
    }
    for (size_t i = 0; i < sym_env_count; ++i) {
        if (strncmp(sym_env_storage[i], string, nlen) == 0 && sym_env_storage[i][nlen] == '=') {
            if (sym_env_entry_owned[i] != 0) {
                free(sym_env_storage[i]);
            }
            sym_env_storage[i] = string;
            sym_env_entry_owned[i] = 0U;
            sym_spin_unlock(&sym_env_lock_word);
            return 0;
        }
    }
    if (sym_env_count + 1U >= sym_env_cap && !sym_env_grow()) {
        sym_spin_unlock(&sym_env_lock_word);
        return micros_posix_set_errno(ENOMEM);
    }
    sym_env_storage[sym_env_count] = string;
    sym_env_entry_owned[sym_env_count] = 0U;
    ++sym_env_count;
    sym_env_storage[sym_env_count] = NULL;
    sym_env_entry_owned[sym_env_count] = 0U;
    sym_spin_unlock(&sym_env_lock_word);
    return 0;
}

/* getopt */
int getopt(int argc, char *const argv[], const char *optstring)
{
    if (optreset != 0) {
        optreset = 0;
        sym_getopt_subind = 0;
        sym_getopt_last_optind = 0;
        sym_getopt_last_arg = NULL;
        if (optind <= 0) {
            optind = 1;
        }
    }
    struct micros_posix_getopt_state st = {
        .optarg = optarg,
        .optind = optind,
        .opterr = opterr,
        .optopt = optopt,
        .subind = sym_getopt_subind,
        .last_optind = sym_getopt_last_optind,
        .last_arg = sym_getopt_last_arg,
    };
    int ret = micros_posix_getopt(argc, argv, optstring, &st);

    optarg = st.optarg;
    optind = st.optind;
    optopt = st.optopt;
    sym_getopt_subind = st.subind;
    sym_getopt_last_optind = st.last_optind;
    sym_getopt_last_arg = st.last_arg;
    return ret;
}

/* Formatter public wrappers */
int vsnprintf(char *restrict str, size_t size, const char *restrict fmt, va_list ap)
{
    return micros_posix_vsnprintf(str, size, fmt, ap);
}

int snprintf(char *restrict str, size_t size, const char *restrict fmt, ...)
{
    va_list ap;
    int ret;

    va_start(ap, fmt);
    ret = micros_posix_vsnprintf(str, size, fmt, ap);
    va_end(ap);
    return ret;
}

int vsprintf(char *restrict str, const char *restrict fmt, va_list ap)
{
    return micros_posix_vsnprintf(str, (size_t)INT32_MAX, fmt, ap);
}

int sprintf(char *restrict str, const char *restrict fmt, ...)
{
    va_list ap;
    int ret;

    va_start(ap, fmt);
    ret = micros_posix_vsnprintf(str, (size_t)INT32_MAX, fmt, ap);
    va_end(ap);
    return ret;
}
