#include "user/posix_c17/c17_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------- Shared buffer & binary helpers ---------- */

bool c17_buf_reserve(struct c17_buf *b, size_t extra)
{
    if (extra > SIZE_MAX - b->len - 1U) {
        return false;
    }
    size_t need = b->len + extra + 1U;

    if (need <= b->cap) {
        return true;
    }
    size_t ncap = b->cap == 0U ? 128U : b->cap * 2U;

    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    uint8_t *nb = (uint8_t *)realloc(b->data, ncap);

    if (nb == NULL) {
        return false;
    }
    b->data = nb;
    if (b->len == 0U) {
        b->data[0] = 0U;
    }
    b->cap = ncap;
    return true;
}

bool c17_buf_append(struct c17_buf *b, const void *src, size_t n)
{
    if (!c17_buf_reserve(b, n)) {
        return false;
    }
    if (n > 0U && src != NULL) {
        memcpy(b->data + b->len, src, n);
        b->len += n;
    }
    b->data[b->len] = 0U;
    return true;
}

bool c17_buf_puts(struct c17_buf *b, const char *s)
{
    return s != NULL ? c17_buf_append(b, s, strlen(s)) : true;
}

bool c17_buf_putc(struct c17_buf *b, uint8_t ch)
{
    return c17_buf_append(b, &ch, 1U);
}

bool c17_buf_put_u16(struct c17_buf *b, uint16_t v)
{
    uint8_t tmp[2] = {(uint8_t)(v & 0xffU), (uint8_t)((v >> 8) & 0xffU)};
    return c17_buf_append(b, tmp, 2U);
}

bool c17_buf_put_u32(struct c17_buf *b, uint32_t v)
{
    uint8_t tmp[4] = {
        (uint8_t)(v & 0xffU),
        (uint8_t)((v >> 8) & 0xffU),
        (uint8_t)((v >> 16) & 0xffU),
        (uint8_t)((v >> 24) & 0xffU),
    };
    return c17_buf_append(b, tmp, 4U);
}

bool c17_buf_put_u64(struct c17_buf *b, uint64_t v)
{
    uint8_t tmp[8];

    for (size_t i = 0U; i < 8U; ++i) {
        tmp[i] = (uint8_t)((v >> (i * 8U)) & 0xffU);
    }
    return c17_buf_append(b, tmp, 8U);
}

bool c17_buf_align(struct c17_buf *b, size_t align)
{
    if (align <= 1U) {
        return true;
    }
    size_t rem = b->len % align;

    if (rem == 0U) {
        return true;
    }
    size_t pad = align - rem;

    if (!c17_buf_reserve(b, pad)) {
        return false;
    }
    memset(b->data + b->len, 0, pad);
    b->len += pad;
    b->data[b->len] = 0U;
    return true;
}

void c17_buf_free(struct c17_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0U;
    b->cap = 0U;
}

char *c17_strndup(const char *s, size_t n)
{
    char *copy = (char *)malloc(n + 1U);

    if (copy == NULL) {
        return NULL;
    }
    if (n > 0U && s != NULL) {
        memcpy(copy, s, n);
    }
    copy[n] = '\0';
    return copy;
}

char *c17_strdup(const char *s)
{
    return s != NULL ? c17_strndup(s, strlen(s)) : NULL;
}

uint16_t c17_read_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t c17_read_u32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

uint64_t c17_read_u64(const uint8_t *p)
{
    return (uint64_t)c17_read_u32(p) | ((uint64_t)c17_read_u32(p + 4) << 32);
}

void c17_write_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

void c17_write_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

void c17_write_u64(uint8_t *p, uint64_t v)
{
    for (size_t i = 0U; i < 8U; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xffU);
    }
}

uint8_t *c17_read_file(const char *path, size_t *size_out)
{
    FILE *fp = fopen(path, "rb");

    if (fp == NULL) {
        return NULL;
    }
    struct c17_buf b = {0};
    uint8_t chunk[256];

    for (;;) {
        size_t n = fread(chunk, 1U, sizeof(chunk), fp);

        if (n > 0U && !c17_buf_append(&b, chunk, n)) {
            c17_buf_free(&b);
            (void)fclose(fp);
            return NULL;
        }
        if (n < sizeof(chunk)) {
            if (ferror(fp)) {
                c17_buf_free(&b);
                (void)fclose(fp);
                return NULL;
            }
            break;
        }
    }
    (void)fclose(fp);
    if (b.data == NULL && !c17_buf_reserve(&b, 1U)) {
        return NULL;
    }
    if (size_out != NULL) {
        *size_out = b.len;
    }
    return b.data;
}

bool c17_write_file(const char *path, const uint8_t *data, size_t size, int mode)
{
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, (mode_t)mode);

    if (fd < 0) {
        return false;
    }
    size_t off = 0U;

    while (off < size) {
        ssize_t n = write(fd, data + off, size - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return false;
        }
        if (n == 0) {
            (void)close(fd);
            return false;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0) {
        return false;
    }
    (void)chmod(path, (mode_t)mode);
    return true;
}

/* ---------- Built-in Standard C17 / POSIX Virtual Headers ---------- */

struct c17_builtin_hdr {
    const char *name;
    const char *body;
};

static const struct c17_builtin_hdr c17_builtin_headers[] = {
    {"stddef.h",
     "#ifndef _C17_STDDEF_H\n#define _C17_STDDEF_H\n"
     "typedef unsigned long size_t;\n"
     "typedef long ptrdiff_t;\n"
     "typedef int wchar_t;\n"
     "#define NULL ((void *)0)\n"
     "#define offsetof(t, m) ((size_t)&(((t *)0)->m))\n"
     "#endif\n"},
    {"stdbool.h",
     "#ifndef _C17_STDBOOL_H\n#define _C17_STDBOOL_H\n"
     "#define bool _Bool\n#define true 1\n#define false 0\n"
     "#endif\n"},
    {"stdint.h",
     "#ifndef _C17_STDINT_H\n#define _C17_STDINT_H\n"
     "typedef signed char int8_t;\n"
     "typedef unsigned char uint8_t;\n"
     "typedef short int16_t;\n"
     "typedef unsigned short uint16_t;\n"
     "typedef int int32_t;\n"
     "typedef unsigned int uint32_t;\n"
     "typedef long int64_t;\n"
     "typedef unsigned long uint64_t;\n"
     "typedef long intptr_t;\n"
     "typedef unsigned long uintptr_t;\n"
     "typedef long intmax_t;\n"
     "typedef unsigned long uintmax_t;\n"
     "typedef int8_t int_least8_t; typedef uint8_t uint_least8_t;\n"
     "typedef int16_t int_least16_t; typedef uint16_t uint_least16_t;\n"
     "typedef int32_t int_least32_t; typedef uint32_t uint_least32_t;\n"
     "typedef int64_t int_least64_t; typedef uint64_t uint_least64_t;\n"
     "typedef int8_t int_fast8_t; typedef uint8_t uint_fast8_t;\n"
     "typedef int64_t int_fast16_t; typedef uint64_t uint_fast16_t;\n"
     "typedef int64_t int_fast32_t; typedef uint64_t uint_fast32_t;\n"
     "typedef int64_t int_fast64_t; typedef uint64_t uint_fast64_t;\n"
     "#define INT8_MIN (-128)\n#define INT8_MAX 127\n#define UINT8_MAX 255\n"
     "#define INT16_MIN (-32768)\n#define INT16_MAX 32767\n#define UINT16_MAX 65535\n"
     "#define INT32_MIN (-2147483647-1)\n#define INT32_MAX 2147483647\n#define UINT32_MAX 4294967295U\n"
     "#define INT64_MIN (-9223372036854775807L-1)\n#define INT64_MAX 9223372036854775807L\n"
     "#define UINT64_MAX 18446744073709551615UL\n"
     "#define INTPTR_MIN INT64_MIN\n#define INTPTR_MAX INT64_MAX\n#define UINTPTR_MAX UINT64_MAX\n"
     "#define INTMAX_MIN INT64_MIN\n#define INTMAX_MAX INT64_MAX\n#define UINTMAX_MAX UINT64_MAX\n"
     "#define PTRDIFF_MIN INT64_MIN\n#define PTRDIFF_MAX INT64_MAX\n"
     "#define WCHAR_MIN INT32_MIN\n#define WCHAR_MAX INT32_MAX\n"
     "#define WINT_MIN 0U\n#define WINT_MAX UINT32_MAX\n"
     "#define SIZE_MAX UINT64_MAX\n"
     "#define _C17_CAT2(a, b) a ## b\n"
     "#define _C17_CAT(a, b) _C17_CAT2(a, b)\n"
     "#define INT8_C(x) (x)\n#define UINT8_C(x) (x)\n"
     "#define INT16_C(x) (x)\n#define UINT16_C(x) (x)\n"
     "#define INT32_C(x) (x)\n#define UINT32_C(x) _C17_CAT(x, U)\n"
     "#define INT64_C(x) _C17_CAT(x, L)\n#define UINT64_C(x) _C17_CAT(x, UL)\n"
     "#define INTMAX_C(x) _C17_CAT(x, L)\n#define UINTMAX_C(x) _C17_CAT(x, UL)\n"
     "#endif\n"},
    {"limits.h",
     "#ifndef _C17_LIMITS_H\n#define _C17_LIMITS_H\n"
     "#define CHAR_BIT 8\n"
     "#define SCHAR_MIN (-128)\n#define SCHAR_MAX 127\n#define UCHAR_MAX 255\n"
     "#define SHRT_MIN (-32768)\n#define SHRT_MAX 32767\n#define USHRT_MAX 65535\n"
     "#define INT_MIN (-2147483647-1)\n#define INT_MAX 2147483647\n#define UINT_MAX 4294967295U\n"
     "#define LONG_MIN (-9223372036854775807L-1)\n#define LONG_MAX 9223372036854775807L\n"
     "#define ULONG_MAX 18446744073709551615UL\n"
     "#define PATH_MAX 256\n"
     "#endif\n"},
    {"stdarg.h",
     "#ifndef _C17_STDARG_H\n#define _C17_STDARG_H\n"
     "typedef char *va_list;\n"
     "#define va_start(ap, last) __builtin_va_start(ap, last)\n"
     "#define va_arg(ap, type) __builtin_va_arg(ap, type)\n"
     "#define va_end(ap) ((void)(ap))\n"
     "#define va_copy(dst, src) ((dst) = (src))\n"
     "#endif\n"},
    {"stdio.h",
     "#ifndef _C17_STDIO_H\n#define _C17_STDIO_H\n"
     "#include <stddef.h>\n#include <stdarg.h>\n"
     "typedef struct _c17_file FILE;\n"
     "extern FILE *__c17_stdin(void);\n"
     "extern FILE *__c17_stdout(void);\n"
     "extern FILE *__c17_stderr(void);\n"
     "#define stdin (__c17_stdin())\n"
     "#define stdout (__c17_stdout())\n"
     "#define stderr (__c17_stderr())\n"
     "#define EOF (-1)\n"
     "#define SEEK_SET 0\n#define SEEK_CUR 1\n#define SEEK_END 2\n"
     "extern int printf(const char *fmt, ...);\n"
     "extern int fprintf(FILE *fp, const char *fmt, ...);\n"
     "extern int sprintf(char *buf, const char *fmt, ...);\n"
     "extern int snprintf(char *buf, size_t n, const char *fmt, ...);\n"
     "extern int vprintf(const char *fmt, va_list ap);\n"
     "extern int vfprintf(FILE *fp, const char *fmt, va_list ap);\n"
     "extern int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);\n"
     "extern int puts(const char *s);\n"
     "extern int fputs(const char *s, FILE *fp);\n"
     "extern int putchar(int c);\n"
     "extern int fputc(int c, FILE *fp);\n"
     "extern int getchar(void);\n"
     "extern int fgetc(FILE *fp);\n"
     "extern int ungetc(int c, FILE *fp);\n"
     "extern char *fgets(char *buf, int n, FILE *fp);\n"
     "extern FILE *fopen(const char *path, const char *mode);\n"
     "extern int fclose(FILE *fp);\n"
     "extern size_t fread(void *ptr, size_t sz, size_t nm, FILE *fp);\n"
     "extern size_t fwrite(const void *ptr, size_t sz, size_t nm, FILE *fp);\n"
     "extern int fseek(FILE *fp, long off, int whence);\n"
     "extern long ftell(FILE *fp);\n"
     "extern void rewind(FILE *fp);\n"
     "extern int fflush(FILE *fp);\n"
     "extern int feof(FILE *fp);\n"
     "extern int ferror(FILE *fp);\n"
     "extern void clearerr(FILE *fp);\n"
     "extern int fileno(FILE *fp);\n"
     "extern void perror(const char *s);\n"
     "extern int remove(const char *p);\n"
     "extern int rename(const char *o, const char *n);\n"
     "extern int scanf(const char *fmt, ...);\n"
     "extern int sscanf(const char *s, const char *fmt, ...);\n"
     "extern int fscanf(FILE *fp, const char *fmt, ...);\n"
     "extern FILE *popen(const char *cmd, const char *mode);\n"
     "extern int pclose(FILE *fp);\n"
     "#endif\n"},
    {"stdlib.h",
     "#ifndef _C17_STDLIB_H\n#define _C17_STDLIB_H\n"
     "#include <stddef.h>\n"
     "#define EXIT_SUCCESS 0\n#define EXIT_FAILURE 1\n"
     "extern void *malloc(size_t n);\n"
     "extern void *calloc(size_t nm, size_t sz);\n"
     "extern void *realloc(void *p, size_t n);\n"
     "extern void free(void *p);\n"
     "extern int atoi(const char *s);\n"
     "extern long atol(const char *s);\n"
     "extern long long atoll(const char *s);\n"
     "extern long strtol(const char *s, char **end, int base);\n"
     "extern unsigned long strtoul(const char *s, char **end, int base);\n"
     "extern double strtod(const char *s, char **end);\n"
     "extern float strtof(const char *s, char **end);\n"
     "extern double atof(const char *s);\n"
     "extern int abs(int x);\n"
     "extern long labs(long x);\n"
     "extern void qsort(void *base, size_t nm, size_t sz, int (*cmp)(const void *, const void *));\n"
     "extern void *bsearch(const void *k, const void *b, size_t nm, size_t sz, int (*cmp)(const void *, const void *));\n"
     "extern int rand(void);\n"
     "extern void srand(unsigned int seed);\n"
     "extern void exit(int code);\n"
     "extern void abort(void);\n"
     "extern char *getenv(const char *name);\n"
     "extern int setenv(const char *name, const char *val, int ovr);\n"
     "extern int unsetenv(const char *name);\n"
     "extern int system(const char *cmd);\n"
     "#endif\n"},
    {"string.h",
     "#ifndef _C17_STRING_H\n#define _C17_STRING_H\n"
     "#include <stddef.h>\n"
     "extern void *memcpy(void *d, const void *s, size_t n);\n"
     "extern void *memmove(void *d, const void *s, size_t n);\n"
     "extern void *memset(void *d, int c, size_t n);\n"
     "extern int memcmp(const void *a, const void *b, size_t n);\n"
     "extern void *memchr(const void *s, int c, size_t n);\n"
     "extern size_t strlen(const char *s);\n"
     "extern size_t strnlen(const char *s, size_t m);\n"
     "extern int strcmp(const char *a, const char *b);\n"
     "extern int strncmp(const char *a, const char *b, size_t n);\n"
     "extern char *strcpy(char *d, const char *s);\n"
     "extern char *strncpy(char *d, const char *s, size_t n);\n"
     "extern char *strcat(char *d, const char *s);\n"
     "extern char *strncat(char *d, const char *s, size_t n);\n"
     "extern char *strchr(const char *s, int c);\n"
     "extern char *strrchr(const char *s, int c);\n"
     "extern char *strstr(const char *h, const char *n);\n"
     "extern size_t strspn(const char *s, const char *a);\n"
     "extern size_t strcspn(const char *s, const char *r);\n"
     "extern char *strpbrk(const char *s, const char *a);\n"
     "extern char *strtok(char *s, const char *d);\n"
     "extern char *strdup(const char *s);\n"
     "extern char *strndup(const char *s, size_t n);\n"
     "extern char *strerror(int err);\n"
     "#endif\n"},
    {"ctype.h",
     "#ifndef _C17_CTYPE_H\n#define _C17_CTYPE_H\n"
     "extern int isalpha(int c);\nextern int isdigit(int c);\n"
     "extern int isalnum(int c);\nextern int isspace(int c);\n"
     "extern int isupper(int c);\nextern int islower(int c);\n"
     "extern int isxdigit(int c);\nextern int isprint(int c);\n"
     "extern int ispunct(int c);\nextern int iscntrl(int c);\n"
     "extern int toupper(int c);\nextern int tolower(int c);\n"
     "#endif\n"},
    {"errno.h",
     "#ifndef _C17_ERRNO_H\n#define _C17_ERRNO_H\n"
     "extern int *__c17_errno(void);\n"
     "#define errno (*__c17_errno())\n"
     "#define EPERM 1\n#define ENOENT 2\n#define ESRCH 3\n#define EINTR 4\n"
     "#define EIO 5\n#define EBADF 9\n#define ECHILD 10\n#define EAGAIN 11\n"
     "#define ENOMEM 12\n#define EACCES 13\n#define EEXIST 17\n#define ENOTDIR 20\n"
     "#define EISDIR 21\n#define EINVAL 22\n#define ENOSPC 28\n#define EPIPE 32\n"
     "#define ERANGE 34\n"
     "#endif\n"},
    {"sys/types.h",
     "#ifndef _C17_SYS_TYPES_H\n#define _C17_SYS_TYPES_H\n"
     "#include <stddef.h>\n"
     "typedef long ssize_t;\n"
     "typedef long off_t;\n"
     "typedef long pid_t;\n"
     "typedef unsigned long ino_t;\n"
     "typedef unsigned int uid_t;\n"
     "typedef unsigned int gid_t;\n"
     "typedef unsigned int mode_t;\n"
     "typedef long time_t;\n"
     "#endif\n"},
    {"unistd.h",
     "#ifndef _C17_UNISTD_H\n#define _C17_UNISTD_H\n"
     "#include <sys/types.h>\n"
     "#define STDIN_FILENO 0\n#define STDOUT_FILENO 1\n#define STDERR_FILENO 2\n"
     "#define F_OK 0\n#define X_OK 1\n#define W_OK 2\n#define R_OK 4\n"
     "extern ssize_t read(int fd, void *buf, size_t n);\n"
     "extern ssize_t write(int fd, const void *buf, size_t n);\n"
     "extern int close(int fd);\n"
     "extern off_t lseek(int fd, off_t off, int whence);\n"
     "extern int dup(int fd);\nextern int dup2(int o, int n);\n"
     "extern int pipe(int fds[2]);\n"
     "extern int unlink(const char *p);\nextern int rmdir(const char *p);\n"
     "extern int chdir(const char *p);\nextern char *getcwd(char *b, size_t n);\n"
     "extern int access(const char *p, int m);\n"
     "extern pid_t fork(void);\nextern pid_t getpid(void);\nextern pid_t getppid(void);\n"
     "extern uid_t getuid(void);\nextern gid_t getgid(void);\n"
     "extern int execv(const char *p, char *const argv[]);\n"
     "extern int execvp(const char *p, char *const argv[]);\n"
     "extern int execve(const char *p, char *const argv[], char *const envp[]);\n"
     "extern void _exit(int code);\n"
     "extern int isatty(int fd);\n"
     "extern unsigned int sleep(unsigned int sec);\n"
     "#endif\n"},
    {"fcntl.h",
     "#ifndef _C17_FCNTL_H\n#define _C17_FCNTL_H\n"
     "#include <sys/types.h>\n"
     "#define O_RDONLY 0\n#define O_WRONLY 1\n#define O_RDWR 2\n"
     "#define O_CREAT 0100\n#define O_EXCL 0200\n#define O_TRUNC 01000\n#define O_APPEND 02000\n"
     "extern int open(const char *path, int flags, ...);\n"
     "#endif\n"},
    {"sys/stat.h",
     "#ifndef _C17_SYS_STAT_H\n#define _C17_SYS_STAT_H\n"
     "#include <sys/types.h>\n"
     "struct timespec { time_t tv_sec; long tv_nsec; };\n"
     "struct stat { unsigned long st_dev; unsigned long st_ino; mode_t st_mode; unsigned int st_nlink; uid_t st_uid; gid_t st_gid; unsigned long st_rdev; off_t st_size; long st_blksize; long st_blocks; struct timespec st_atim; struct timespec st_mtim; struct timespec st_ctim; };\n"
     "#define S_IFMT 0170000\n#define S_IFREG 0100000\n#define S_IFDIR 0040000\n"
     "#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)\n"
     "#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)\n"
     "extern int stat(const char *p, struct stat *st);\n"
     "extern int lstat(const char *p, struct stat *st);\n"
     "extern int fstat(int fd, struct stat *st);\n"
     "extern int mkdir(const char *p, mode_t m);\n"
     "extern int chmod(const char *p, mode_t m);\n"
     "#endif\n"},
    {"sys/wait.h",
     "#ifndef _C17_SYS_WAIT_H\n#define _C17_SYS_WAIT_H\n"
     "#include <sys/types.h>\n"
     "#define WNOHANG 1\n"
     "#define WIFEXITED(s) (((s) & 0x7f) == 0)\n"
     "#define WEXITSTATUS(s) (((s) >> 8) & 0xff)\n"
     "extern pid_t wait(int *st);\n"
     "extern pid_t waitpid(pid_t pid, int *st, int opt);\n"
     "#endif\n"},
    {"time.h",
     "#ifndef _C17_TIME_H\n#define _C17_TIME_H\n"
     "#include <sys/types.h>\n"
     "#define CLOCK_REALTIME 0\n#define CLOCK_MONOTONIC 1\n"
     "extern time_t time(time_t *t);\n"
     "#endif\n"},
    {"signal.h",
     "#ifndef _C17_SIGNAL_H\n#define _C17_SIGNAL_H\n"
     "#include <sys/types.h>\n"
     "#define SIGINT 2\n#define SIGKILL 9\n#define SIGTERM 15\n"
     "extern int kill(pid_t pid, int sig);\n"
     "extern int raise(int sig);\n"
     "#endif\n"},
    {"pthread.h",
     "#ifndef _C17_PTHREAD_H\n#define _C17_PTHREAD_H\n"
     "#include <stddef.h>\n"
     "typedef unsigned long pthread_t;\n"
     "extern int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg);\n"
     "extern int pthread_join(pthread_t t, void **ret);\n"
     "#endif\n"},
    {"dirent.h",
     "#ifndef _C17_DIRENT_H\n#define _C17_DIRENT_H\n"
     "#include <sys/types.h>\n"
     "#define DT_UNKNOWN 0\n#define DT_DIR 4\n#define DT_REG 8\n#define DT_LNK 10\n"
     "struct dirent { ino_t d_ino; unsigned char d_type; char d_name[256]; };\n"
     "typedef struct _c17_dir DIR;\n"
     "extern DIR *opendir(const char *name);\n"
     "extern struct dirent *readdir(DIR *d);\n"
     "extern int closedir(DIR *d);\n"
     "#endif\n"},
    {"assert.h",
     "#ifndef _C17_ASSERT_H\n#define _C17_ASSERT_H\n"
     "#include <stdio.h>\n#include <stdlib.h>\n"
     "#define assert(expr) ((expr) ? (void)0 : (fprintf(stderr, \"assertion failed: %s\\n\", #expr), abort()))\n"
     "#endif\n"},
    {"dlfcn.h",
     "#ifndef _C17_DLFCN_H\n#define _C17_DLFCN_H\n"
     "#define RTLD_LAZY 1\n#define RTLD_NOW 2\n"
     "#define RTLD_LOCAL 0\n#define RTLD_GLOBAL 256\n"
     "#define RTLD_DEFAULT ((void *)0)\n#define RTLD_NEXT ((void *)-1)\n"
     "typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } Dl_info;\n"
     "typedef Dl_info Dl_info_t;\n"
     "extern void *dlopen(const char *file, int mode);\n"
     "extern void *dlsym(void *handle, const char *name);\n"
     "extern int dlclose(void *handle);\n"
     "extern char *dlerror(void);\n"
     "extern int dladdr(const void *addr, Dl_info *info);\n"
     "#endif\n"},
    {"float.h",
     "#ifndef _C17_FLOAT_H\n#define _C17_FLOAT_H\n"
     "#define FLT_RADIX 2\n"
     "#define FLT_MANT_DIG 24\n#define DBL_MANT_DIG 53\n"
     "#define FLT_DIG 6\n#define DBL_DIG 15\n"
     "#define FLT_MIN_EXP (-125)\n#define DBL_MIN_EXP (-1021)\n"
     "#define FLT_MAX_EXP 128\n#define DBL_MAX_EXP 1024\n"
     "#define FLT_EPSILON 1.19209290e-7f\n#define DBL_EPSILON 2.2204460492503131e-16\n"
     "#define FLT_MIN 1.17549435e-38f\n#define DBL_MIN 2.2250738585072014e-308\n"
     "#define FLT_MAX 3.40282347e+38f\n#define DBL_MAX 1.7976931348623157e+308\n"
     "#endif\n"},
    {"math.h",
     "#ifndef _C17_MATH_H\n#define _C17_MATH_H\n"
     "typedef float float_t;\n"
     "typedef double double_t;\n"
     "#define HUGE_VAL (__builtin_huge_val())\n"
     "#define HUGE_VALF (__builtin_huge_valf())\n"
     "#define HUGE_VALL (__builtin_huge_vall())\n"
     "#define INFINITY (__builtin_inff())\n"
     "#define NAN (__builtin_nanf(\"\"))\n"
     "#define FP_NAN 0\n#define FP_INFINITE 1\n#define FP_ZERO 2\n#define FP_SUBNORMAL 3\n#define FP_NORMAL 4\n"
     "#define M_E 2.71828182845904523536\n"
     "#define M_LN2 0.69314718055994530942\n"
     "#define M_LN10 2.30258509299404568402\n"
     "#define M_PI 3.14159265358979323846\n"
     "#define M_PI_2 1.57079632679489661923\n"
     "#define M_SQRT2 1.41421356237309504880\n"
     "extern int __micros_fpclassifyf(float x);\n"
     "extern int __micros_fpclassifyd(double x);\n"
     "extern int __micros_signbitf(float x);\n"
     "extern int __micros_signbitd(double x);\n"
     "#define fpclassify(x) _Generic((x), float: __micros_fpclassifyf, default: __micros_fpclassifyd)(x)\n"
     "#define isfinite(x) (fpclassify(x) > FP_INFINITE)\n"
     "#define isinf(x) (fpclassify(x) == FP_INFINITE)\n"
     "#define isnan(x) (fpclassify(x) == FP_NAN)\n"
     "#define isnormal(x) (fpclassify(x) == FP_NORMAL)\n"
     "#define signbit(x) _Generic((x), float: __micros_signbitf, default: __micros_signbitd)(x)\n"
     "static inline int __micros_isunorderedf(float x, float y) { return __micros_fpclassifyf(x) == FP_NAN || __micros_fpclassifyf(y) == FP_NAN; }\n"
     "static inline int __micros_isunorderedd(double x, double y) { return __micros_fpclassifyd(x) == FP_NAN || __micros_fpclassifyd(y) == FP_NAN; }\n"
     "static inline int __micros_isgreaterf(float x, float y) { return !__micros_isunorderedf(x, y) && x > y; }\n"
     "static inline int __micros_isgreaterd(double x, double y) { return !__micros_isunorderedd(x, y) && x > y; }\n"
     "static inline int __micros_isgreaterequalf(float x, float y) { return !__micros_isunorderedf(x, y) && x >= y; }\n"
     "static inline int __micros_isgreaterequald(double x, double y) { return !__micros_isunorderedd(x, y) && x >= y; }\n"
     "static inline int __micros_islessf(float x, float y) { return !__micros_isunorderedf(x, y) && x < y; }\n"
     "static inline int __micros_islessd(double x, double y) { return !__micros_isunorderedd(x, y) && x < y; }\n"
     "static inline int __micros_islessequalf(float x, float y) { return !__micros_isunorderedf(x, y) && x <= y; }\n"
     "static inline int __micros_islessequald(double x, double y) { return !__micros_isunorderedd(x, y) && x <= y; }\n"
     "static inline int __micros_islessgreaterf(float x, float y) { return !__micros_isunorderedf(x, y) && (x < y || x > y); }\n"
     "static inline int __micros_islessgreaterd(double x, double y) { return !__micros_isunorderedd(x, y) && (x < y || x > y); }\n"
     "#define isunordered(x, y) _Generic((x) + (y), float: __micros_isunorderedf, default: __micros_isunorderedd)((x), (y))\n"
     "#define isgreater(x, y) _Generic((x) + (y), float: __micros_isgreaterf, default: __micros_isgreaterd)((x), (y))\n"
     "#define isgreaterequal(x, y) _Generic((x) + (y), float: __micros_isgreaterequalf, default: __micros_isgreaterequald)((x), (y))\n"
     "#define isless(x, y) _Generic((x) + (y), float: __micros_islessf, default: __micros_islessd)((x), (y))\n"
     "#define islessequal(x, y) _Generic((x) + (y), float: __micros_islessequalf, default: __micros_islessequald)((x), (y))\n"
     "#define islessgreater(x, y) _Generic((x) + (y), float: __micros_islessgreaterf, default: __micros_islessgreaterd)((x), (y))\n"
     "#include <_c17_math_decls.h>\n"
     "#endif\n"},
    {"_c17_math_decls.h",
     "extern double fabs(double x); extern float fabsf(float x);\n"
     "extern double copysign(double x, double y); extern float copysignf(float x, float y);\n"
     "extern double ceil(double x); extern float ceilf(float x);\n"
     "extern double floor(double x); extern float floorf(float x);\n"
     "extern double trunc(double x); extern float truncf(float x);\n"
     "extern double round(double x); extern float roundf(float x);\n"
     "extern double fmod(double x, double y); extern float fmodf(float x, float y);\n"
     "extern double fmin(double x, double y); extern float fminf(float x, float y);\n"
     "extern double fmax(double x, double y); extern float fmaxf(float x, float y);\n"
     "extern double fma(double x, double y, double z); extern float fmaf(float x, float y, float z);\n"
     "extern double sqrt(double x); extern float sqrtf(float x);\n"
     "extern double cbrt(double x); extern float cbrtf(float x);\n"
     "extern double hypot(double x, double y); extern float hypotf(float x, float y);\n"
     "extern double pow(double x, double y); extern float powf(float x, float y);\n"
     "extern double exp(double x); extern float expf(float x);\n"
     "extern double exp2(double x); extern float exp2f(float x);\n"
     "extern double expm1(double x); extern float expm1f(float x);\n"
     "extern double log(double x); extern float logf(float x);\n"
     "extern double log2(double x); extern float log2f(float x);\n"
     "extern double log10(double x); extern float log10f(float x);\n"
     "extern double log1p(double x); extern float log1pf(float x);\n"
     "extern double sin(double x); extern float sinf(float x);\n"
     "extern double cos(double x); extern float cosf(float x);\n"
     "extern double tan(double x); extern float tanf(float x);\n"
     "extern double asin(double x); extern float asinf(float x);\n"
     "extern double acos(double x); extern float acosf(float x);\n"
     "extern double atan(double x); extern float atanf(float x);\n"
     "extern double atan2(double y, double x); extern float atan2f(float y, float x);\n"
     "extern double sinh(double x); extern float sinhf(float x);\n"
     "extern double cosh(double x); extern float coshf(float x);\n"
     "extern double tanh(double x); extern float tanhf(float x);\n"
     "extern double ldexp(double x, int e); extern float ldexpf(float x, int e);\n"
     "extern double frexp(double x, int *e); extern float frexpf(float x, int *e);\n"
     "extern double modf(double x, double *i); extern float modff(float x, float *i);\n"
     "extern double scalbn(double x, int n); extern float scalbnf(float x, int n);\n"
     "extern int ilogb(double x); extern int ilogbf(float x);\n"
     "extern double logb(double x); extern float logbf(float x);\n"
     "extern double nan(const char *s); extern float nanf(const char *s);\n"},
};

static const char *pp_find_builtin_header(const char *name)
{
    for (size_t i = 0U; i < sizeof(c17_builtin_headers) / sizeof(c17_builtin_headers[0]); ++i) {
        if (strcmp(c17_builtin_headers[i].name, name) == 0) {
            return c17_builtin_headers[i].body;
        }
    }
    return NULL;
}

/* ---------- Preprocessor State & Macro Table ---------- */

enum {
    PP_MAX_INCLUDE_DEPTH = 24,
    PP_MAX_COND_DEPTH = 64,
    PP_MAX_EXPAND_DEPTH = 32,
};

struct pp_macro {
    char *name;
    char *body;
    char **params;
    size_t param_count;
    bool is_func;
    bool is_variadic;
    bool expanding;
};

struct pp_cond {
    bool parent_active;
    bool this_active;
    bool any_taken;
    bool seen_else;
};

struct pp_state {
    struct pp_macro *macros;
    size_t macro_count;
    size_t macro_cap;
    const struct c17_pp_opt *opt;
    struct pp_cond conds[PP_MAX_COND_DEPTH];
    size_t cond_depth;
    char *err_buf;
    size_t err_cap;
    bool failed;
};

static void pp_error(struct pp_state *pp, const char *file, int line, const char *msg)
{
    if (!pp->failed && pp->err_buf != NULL && pp->err_cap > 0U) {
        (void)snprintf(pp->err_buf, pp->err_cap, "%s:%d: preprocessor error: %s",
                       file != NULL ? file : "<input>", line, msg);
    }
    pp->failed = true;
}

static bool pp_is_ident_start(int ch)
{
    return isalpha((unsigned char)ch) || ch == '_';
}

static bool pp_is_ident_char(int ch)
{
    return isalnum((unsigned char)ch) || ch == '_';
}

static struct pp_macro *pp_find_macro(struct pp_state *pp, const char *name, size_t len)
{
    for (size_t i = 0U; i < pp->macro_count; ++i) {
        if (strlen(pp->macros[i].name) == len && memcmp(pp->macros[i].name, name, len) == 0) {
            return &pp->macros[i];
        }
    }
    return NULL;
}

static void pp_free_macro_fields(struct pp_macro *m)
{
    free(m->name);
    free(m->body);
    for (size_t i = 0U; i < m->param_count; ++i) {
        free(m->params[i]);
    }
    free(m->params);
    memset(m, 0, sizeof(*m));
}

static bool pp_define_macro(
    struct pp_state *pp,
    const char *name,
    size_t nlen,
    bool is_func,
    bool is_variadic,
    char **params,
    size_t param_count,
    const char *body
)
{
    char *ncopy = c17_strndup(name, nlen);
    char *bcopy = c17_strdup(body != NULL ? body : "");

    if (ncopy == NULL || bcopy == NULL) {
        free(ncopy);
        free(bcopy);
        for (size_t i = 0U; i < param_count; ++i) free(params[i]);
        free(params);
        return false;
    }
    struct pp_macro *m = pp_find_macro(pp, name, nlen);

    if (m != NULL) {
        pp_free_macro_fields(m);
    } else {
        if (pp->macro_count >= pp->macro_cap) {
            size_t ncap = pp->macro_cap == 0U ? 64U : pp->macro_cap * 2U;
            struct pp_macro *nm = (struct pp_macro *)realloc(pp->macros, ncap * sizeof(*nm));

            if (nm == NULL) {
                free(ncopy);
                free(bcopy);
                for (size_t i = 0U; i < param_count; ++i) free(params[i]);
                free(params);
                return false;
            }
            pp->macros = nm;
            pp->macro_cap = ncap;
        }
        m = &pp->macros[pp->macro_count++];
        memset(m, 0, sizeof(*m));
    }
    m->name = ncopy;
    m->body = bcopy;
    m->params = params;
    m->param_count = param_count;
    m->is_func = is_func;
    m->is_variadic = is_variadic;
    return true;
}

static void pp_undef_macro(struct pp_state *pp, const char *name, size_t nlen)
{
    for (size_t i = 0U; i < pp->macro_count; ++i) {
        if (strlen(pp->macros[i].name) == nlen && memcmp(pp->macros[i].name, name, nlen) == 0) {
            pp_free_macro_fields(&pp->macros[i]);
            if (i + 1U < pp->macro_count) {
                pp->macros[i] = pp->macros[pp->macro_count - 1U];
            }
            --pp->macro_count;
            return;
        }
    }
}

static bool pp_active(const struct pp_state *pp)
{
    if (pp->cond_depth == 0U) {
        return true;
    }
    return pp->conds[pp->cond_depth - 1U].this_active;
}

/* Strip line splices (\\\n) and C/C++ comments cleanly (preserving newlines and string literals). */
static char *pp_clean_source(const char *src)
{
    struct c17_buf b = {0};
    const char *p = src;

    while (*p != '\0') {
        if (p[0] == '\\' && p[1] == '\r' && p[2] == '\n') {
            p += 3;
            continue;
        }
        if (p[0] == '\\' && p[1] == '\n') {
            p += 2;
            continue;
        }
        if (*p == '"' || *p == '\'') {
            char q = *p++;

            if (!c17_buf_putc(&b, (uint8_t)q)) {
                c17_buf_free(&b);
                return NULL;
            }
            while (*p != '\0') {
                if (p[0] == '\\' && p[1] == '\n') {
                    p += 2;
                    continue;
                }
                if (*p == '\\' && p[1] != '\0') {
                    if (!c17_buf_putc(&b, (uint8_t)p[0]) || !c17_buf_putc(&b, (uint8_t)p[1])) {
                        c17_buf_free(&b);
                        return NULL;
                    }
                    p += 2;
                    continue;
                }
                char c = *p++;

                if (!c17_buf_putc(&b, (uint8_t)c)) {
                    c17_buf_free(&b);
                    return NULL;
                }
                if (c == q) {
                    break;
                }
            }
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            p += 2;
            while (*p != '\0' && *p != '\n') {
                if (p[0] == '\\' && p[1] == '\n') {
                    p += 2;
                } else {
                    ++p;
                }
            }
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            if (!c17_buf_putc(&b, ' ')) {
                c17_buf_free(&b);
                return NULL;
            }
            while (*p != '\0') {
                if (p[0] == '*' && p[1] == '/') {
                    p += 2;
                    break;
                }
                if (*p == '\n' && !c17_buf_putc(&b, '\n')) {
                    c17_buf_free(&b);
                    return NULL;
                }
                ++p;
            }
            continue;
        }
        if (*p == '\r') {
            ++p;
            continue;
        }
        if (!c17_buf_putc(&b, (uint8_t)*p++)) {
            c17_buf_free(&b);
            return NULL;
        }
    }
    if (b.data == NULL && !c17_buf_reserve(&b, 1U)) {
        return NULL;
    }
    return (char *)b.data;
}

static bool pp_expand_line(
    struct pp_state *pp,
    const char *text,
    const char *file,
    int line,
    int depth,
    struct c17_buf *out
);

static char *pp_stringify(const char *s)
{
    struct c17_buf b = {0};

    while (*s == ' ' || *s == '\t') ++s;
    size_t len = strlen(s);

    while (len > 0U && (s[len - 1U] == ' ' || s[len - 1U] == '\t')) --len;
    (void)c17_buf_putc(&b, '"');
    for (size_t i = 0U; i < len; ++i) {
        if (s[i] == '"' || s[i] == '\\') {
            (void)c17_buf_putc(&b, '\\');
        }
        (void)c17_buf_putc(&b, (uint8_t)s[i]);
    }
    (void)c17_buf_putc(&b, '"');
    return (char *)b.data;
}

static bool pp_substitute_func_macro(
    struct pp_state *pp,
    struct pp_macro *m,
    char **args,
    size_t arg_count,
    const char *file,
    int line,
    int depth,
    struct c17_buf *out
)
{
    struct c17_buf sub = {0};
    const char *p = m->body;
    bool prev_paste = false;

    while (*p != '\0') {
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            prev_paste = false;

            (void)c17_buf_putc(&sub, (uint8_t)q);
            while (*p != '\0') {
                if (*p == '\\' && p[1] != '\0') {
                    (void)c17_buf_putc(&sub, (uint8_t)p[0]);
                    (void)c17_buf_putc(&sub, (uint8_t)p[1]);
                    p += 2;
                    continue;
                }
                char c = *p++;
                (void)c17_buf_putc(&sub, (uint8_t)c);
                if (c == q) break;
            }
            continue;
        }
        if (p[0] == '#' && p[1] == '#') {
            /* Token pasting: trim trailing spaces before ## and leading spaces after ##. */
            while (sub.len > 0U && (sub.data[sub.len - 1U] == ' ' || sub.data[sub.len - 1U] == '\t')) {
                sub.data[--sub.len] = 0U;
            }
            p += 2;
            while (*p == ' ' || *p == '\t') ++p;
            prev_paste = true;
            continue;
        }
        if (*p == '#') {
            prev_paste = false;
            const char *q = p + 1;

            while (*q == ' ' || *q == '\t') ++q;
            if (pp_is_ident_start(*q)) {
                const char *id = q;

                while (pp_is_ident_char(*q)) ++q;
                size_t idl = (size_t)(q - id);
                int pidx = -1;

                for (size_t i = 0U; i < m->param_count; ++i) {
                    if (strlen(m->params[i]) == idl && memcmp(m->params[i], id, idl) == 0) {
                        pidx = (int)i;
                        break;
                    }
                }
                if (pidx >= 0) {
                    const char *av = (size_t)pidx < arg_count ? args[pidx] : "";
                    char *qs = pp_stringify(av);

                    if (qs != NULL) {
                        (void)c17_buf_puts(&sub, qs);
                        free(qs);
                    }
                    p = q;
                    continue;
                }
            }
            (void)c17_buf_putc(&sub, (uint8_t)*p++);
            continue;
        }
        if (pp_is_ident_start(*p)) {
            const char *id = p;

            while (pp_is_ident_char(*p)) ++p;
            size_t idl = (size_t)(p - id);
            bool was_paste = prev_paste;
            prev_paste = false;

            if (m->is_variadic && idl == 11U && memcmp(id, "__VA_ARGS__", 11U) == 0) {
                for (size_t i = m->param_count; i < arg_count; ++i) {
                    if (i > m->param_count) (void)c17_buf_puts(&sub, ", ");
                    (void)c17_buf_puts(&sub, args[i]);
                }
                continue;
            }
            int pidx = -1;

            for (size_t i = 0U; i < m->param_count; ++i) {
                if (strlen(m->params[i]) == idl && memcmp(m->params[i], id, idl) == 0) {
                    pidx = (int)i;
                    break;
                }
            }
            if (pidx >= 0) {
                const char *av = (size_t)pidx < arg_count ? args[pidx] : "";
                /* Check if adjacent to ## (before or after); if so, trim & paste verbatim. */
                const char *after = p;
                while (*after == ' ' || *after == '\t') ++after;
                if (was_paste || (after[0] == '#' && after[1] == '#')) {
                    const char *s = av;
                    while (*s == ' ' || *s == '\t') ++s;
                    size_t sl = strlen(s);
                    while (sl > 0U && (s[sl - 1U] == ' ' || s[sl - 1U] == '\t')) --sl;
                    (void)c17_buf_append(&sub, s, sl);
                } else {
                    (void)pp_expand_line(pp, av, file, line, depth + 1, &sub);
                }
                continue;
            }
            (void)c17_buf_append(&sub, id, idl);
            continue;
        }
        if (*p != ' ' && *p != '\t') {
            prev_paste = false;
        }
        (void)c17_buf_putc(&sub, (uint8_t)*p++);
    }
    m->expanding = true;
    bool ok = pp_expand_line(pp, sub.data != NULL ? (const char *)sub.data : "", file, line, depth + 1, out);

    m->expanding = false;
    c17_buf_free(&sub);
    return ok;
}

static bool pp_expand_line(
    struct pp_state *pp,
    const char *text,
    const char *file,
    int line,
    int depth,
    struct c17_buf *out
)
{
    if (depth > PP_MAX_EXPAND_DEPTH) {
        return c17_buf_puts(out, text);
    }
    const char *p = text;

    while (*p != '\0') {
        if (*p == '"' || *p == '\'') {
            char q = *p++;

            if (!c17_buf_putc(out, (uint8_t)q)) return false;
            while (*p != '\0') {
                if (*p == '\\' && p[1] != '\0') {
                    if (!c17_buf_putc(out, (uint8_t)p[0]) || !c17_buf_putc(out, (uint8_t)p[1])) return false;
                    p += 2;
                    continue;
                }
                char c = *p++;
                if (!c17_buf_putc(out, (uint8_t)c)) return false;
                if (c == q) break;
            }
            continue;
        }
        if (pp_is_ident_start(*p)) {
            const char *id = p;

            while (pp_is_ident_char(*p)) ++p;
            size_t idl = (size_t)(p - id);

            if (idl == 8U && memcmp(id, "__LINE__", 8U) == 0) {
                char nb[32];
                (void)snprintf(nb, sizeof(nb), "%d", line);
                if (!c17_buf_puts(out, nb)) return false;
                continue;
            }
            if (idl == 8U && memcmp(id, "__FILE__", 8U) == 0) {
                char *qs = pp_stringify(file != NULL ? file : "<input>");
                bool ok = qs != NULL && c17_buf_puts(out, qs);
                free(qs);
                if (!ok) return false;
                continue;
            }
            struct pp_macro *m = pp_find_macro(pp, id, idl);

            if (m != NULL && !m->expanding) {
                if (!m->is_func) {
                    m->expanding = true;
                    bool ok = pp_expand_line(pp, m->body, file, line, depth + 1, out);
                    m->expanding = false;
                    if (!ok) return false;
                    continue;
                }
                const char *q = p;

                while (*q == ' ' || *q == '\t') ++q;
                if (*q == '(') {
                    ++q;
                    char **args = NULL;
                    size_t ac = 0U;
                    size_t acap = 0U;
                    int paren = 1;
                    struct c17_buf cur = {0};

                    while (*q != '\0' && paren > 0) {
                        if (*q == '"' || *q == '\'') {
                            char qc = *q++;
                            (void)c17_buf_putc(&cur, (uint8_t)qc);
                            while (*q != '\0') {
                                if (*q == '\\' && q[1] != '\0') {
                                    (void)c17_buf_putc(&cur, (uint8_t)q[0]);
                                    (void)c17_buf_putc(&cur, (uint8_t)q[1]);
                                    q += 2;
                                    continue;
                                }
                                char c = *q++;
                                (void)c17_buf_putc(&cur, (uint8_t)c);
                                if (c == qc) break;
                            }
                            continue;
                        }
                        if (*q == '(') {
                            ++paren;
                            (void)c17_buf_putc(&cur, (uint8_t)*q++);
                        } else if (*q == ')') {
                            --paren;
                            if (paren == 0) {
                                ++q;
                                break;
                            }
                            (void)c17_buf_putc(&cur, (uint8_t)*q++);
                        } else if (*q == ',' && paren == 1) {
                            char *acopy = c17_strdup(cur.data != NULL ? (const char *)cur.data : "");
                            if (acopy == NULL) {
                                c17_buf_free(&cur);
                                for (size_t i = 0U; i < ac; ++i) free(args[i]);
                                free(args);
                                return false;
                            }
                            if (ac >= acap) {
                                size_t nc = acap == 0U ? 8U : acap * 2U;
                                char **na = (char **)realloc(args, nc * sizeof(*na));
                                if (na == NULL) {
                                    free(acopy);
                                    c17_buf_free(&cur);
                                    for (size_t i = 0U; i < ac; ++i) free(args[i]);
                                    free(args);
                                    return false;
                                }
                                args = na;
                                acap = nc;
                            }
                            args[ac++] = acopy;
                            cur.len = 0U;
                            if (cur.data != NULL) cur.data[0] = 0U;
                            ++q;
                        } else {
                            (void)c17_buf_putc(&cur, (uint8_t)*q++);
                        }
                    }
                    if (paren > 0) {
                        c17_buf_free(&cur);
                        for (size_t i = 0U; i < ac; ++i) free(args[i]);
                        free(args);
                        pp_error(pp, file, line, "unterminated macro invocation");
                        return false;
                    }
                    if (m->param_count > 0U || m->is_variadic || cur.len > 0U || ac > 0U) {
                        char *acopy = c17_strdup(cur.data != NULL ? (const char *)cur.data : "");
                        if (acopy == NULL) {
                            c17_buf_free(&cur);
                            for (size_t i = 0U; i < ac; ++i) free(args[i]);
                            free(args);
                            return false;
                        }
                        if (ac >= acap) {
                            size_t nc = acap == 0U ? 8U : acap * 2U;
                            char **na = (char **)realloc(args, nc * sizeof(*na));
                            if (na == NULL) {
                                free(acopy);
                                c17_buf_free(&cur);
                                for (size_t i = 0U; i < ac; ++i) free(args[i]);
                                free(args);
                                return false;
                            }
                            args = na;
                            acap = nc;
                        }
                        args[ac++] = acopy;
                    }
                    c17_buf_free(&cur);
                    bool ok = pp_substitute_func_macro(pp, m, args, ac, file, line, depth, out);
                    for (size_t i = 0U; i < ac; ++i) free(args[i]);
                    free(args);
                    if (!ok) return false;
                    p = q;
                    continue;
                }
            }
            if (!c17_buf_append(out, id, idl)) return false;
            continue;
        }
        if (!c17_buf_putc(out, (uint8_t)*p++)) return false;
    }
    return true;
}

/* ---------- #if constant expression evaluator ---------- */

struct pp_expr {
    const char *p;
};

static void ppe_ws(struct pp_expr *e)
{
    while (*e->p == ' ' || *e->p == '\t') ++e->p;
}

static int64_t ppe_ternary(struct pp_expr *e);

static int64_t ppe_primary(struct pp_expr *e)
{
    ppe_ws(e);
    if (*e->p == '(') {
        ++e->p;
        int64_t v = ppe_ternary(e);
        ppe_ws(e);
        if (*e->p == ')') ++e->p;
        return v;
    }
    if (*e->p == '\'') {
        ++e->p;
        int64_t v = 0;
        if (*e->p == '\\' && e->p[1] != '\0') {
            ++e->p;
            if (*e->p == 'n') v = '\n';
            else if (*e->p == 't') v = '\t';
            else if (*e->p == 'r') v = '\r';
            else if (*e->p == '0') v = '\0';
            else v = (unsigned char)*e->p;
            ++e->p;
        } else if (*e->p != '\0') {
            v = (unsigned char)*e->p++;
        }
        if (*e->p == '\'') ++e->p;
        return v;
    }
    if (isdigit((unsigned char)*e->p)) {
        char *end = NULL;
        unsigned long long uv = strtoull(e->p, &end, 0);
        e->p = end;
        while (*e->p == 'u' || *e->p == 'U' || *e->p == 'l' || *e->p == 'L') ++e->p;
        return (int64_t)uv;
    }
    if (pp_is_ident_start(*e->p)) {
        while (pp_is_ident_char(*e->p)) ++e->p;
        return 0; /* Unexpanded identifier evaluates to 0 per C17. */
    }
    return 0;
}

static int64_t ppe_unary(struct pp_expr *e)
{
    ppe_ws(e);
    if (*e->p == '+') { ++e->p; return ppe_unary(e); }
    if (*e->p == '-') { ++e->p; return (int64_t)(0ULL - (uint64_t)ppe_unary(e)); }
    if (*e->p == '~') { ++e->p; return (int64_t)(~(uint64_t)ppe_unary(e)); }
    if (*e->p == '!') { ++e->p; return !ppe_unary(e); }
    return ppe_primary(e);
}

static int64_t ppe_mul(struct pp_expr *e)
{
    int64_t v = ppe_unary(e);
    for (;;) {
        ppe_ws(e);
        if (*e->p == '*') { ++e->p; v = (int64_t)((uint64_t)v * (uint64_t)ppe_unary(e)); }
        else if (*e->p == '/') {
            ++e->p;
            int64_t r = ppe_unary(e);
            if (r == 0) v = 0;
            else if (v == INT64_MIN && r == -1) v = INT64_MIN;
            else v = v / r;
        } else if (*e->p == '%') {
            ++e->p;
            int64_t r = ppe_unary(e);
            if (r == 0 || (v == INT64_MIN && r == -1)) v = 0;
            else v = v % r;
        } else break;
    }
    return v;
}

static int64_t ppe_add(struct pp_expr *e)
{
    int64_t v = ppe_mul(e);
    for (;;) {
        ppe_ws(e);
        if (*e->p == '+') { ++e->p; v = (int64_t)((uint64_t)v + (uint64_t)ppe_mul(e)); }
        else if (*e->p == '-') { ++e->p; v = (int64_t)((uint64_t)v - (uint64_t)ppe_mul(e)); }
        else break;
    }
    return v;
}

static int64_t ppe_shift(struct pp_expr *e)
{
    int64_t v = ppe_add(e);
    for (;;) {
        ppe_ws(e);
        if (e->p[0] == '<' && e->p[1] == '<') {
            e->p += 2;
            uint64_t sh = (uint64_t)ppe_add(e) & 63U;
            v = (int64_t)((uint64_t)v << sh);
        } else if (e->p[0] == '>' && e->p[1] == '>') {
            e->p += 2;
            uint64_t sh = (uint64_t)ppe_add(e) & 63U;
            if (v < 0) {
                v = (int64_t)(~((~(uint64_t)v) >> sh));
            } else {
                v = (int64_t)((uint64_t)v >> sh);
            }
        } else break;
    }
    return v;
}

static int64_t ppe_rel(struct pp_expr *e)
{
    int64_t v = ppe_shift(e);
    for (;;) {
        ppe_ws(e);
        if (e->p[0] == '<' && e->p[1] == '=') { e->p += 2; v = v <= ppe_shift(e); }
        else if (e->p[0] == '>' && e->p[1] == '=') { e->p += 2; v = v >= ppe_shift(e); }
        else if (e->p[0] == '<' && e->p[1] != '<') { ++e->p; v = v < ppe_shift(e); }
        else if (e->p[0] == '>' && e->p[1] != '>') { ++e->p; v = v > ppe_shift(e); }
        else break;
    }
    return v;
}

static int64_t ppe_eq(struct pp_expr *e)
{
    int64_t v = ppe_rel(e);
    for (;;) {
        ppe_ws(e);
        if (e->p[0] == '=' && e->p[1] == '=') { e->p += 2; v = v == ppe_rel(e); }
        else if (e->p[0] == '!' && e->p[1] == '=') { e->p += 2; v = v != ppe_rel(e); }
        else break;
    }
    return v;
}

static int64_t ppe_band(struct pp_expr *e)
{
    int64_t v = ppe_eq(e);
    for (;;) {
        ppe_ws(e);
        if (e->p[0] == '&' && e->p[1] != '&') { ++e->p; v &= ppe_eq(e); }
        else break;
    }
    return v;
}

static int64_t ppe_bxor(struct pp_expr *e)
{
    int64_t v = ppe_band(e);
    for (;;) {
        ppe_ws(e);
        if (*e->p == '^') { ++e->p; v ^= ppe_band(e); }
        else break;
    }
    return v;
}

static int64_t ppe_bor(struct pp_expr *e)
{
    int64_t v = ppe_bxor(e);
    for (;;) {
        ppe_ws(e);
        if (e->p[0] == '|' && e->p[1] != '|') { ++e->p; v |= ppe_bxor(e); }
        else break;
    }
    return v;
}

static int64_t ppe_land(struct pp_expr *e)
{
    int64_t v = ppe_bor(e);
    for (;;) {
        ppe_ws(e);
        if (e->p[0] == '&' && e->p[1] == '&') { e->p += 2; int64_t r = ppe_bor(e); v = (v && r) ? 1 : 0; }
        else break;
    }
    return v;
}

static int64_t ppe_lor(struct pp_expr *e)
{
    int64_t v = ppe_land(e);
    for (;;) {
        ppe_ws(e);
        if (e->p[0] == '|' && e->p[1] == '|') { e->p += 2; int64_t r = ppe_land(e); v = (v || r) ? 1 : 0; }
        else break;
    }
    return v;
}

static int64_t ppe_ternary(struct pp_expr *e)
{
    int64_t c = ppe_lor(e);
    ppe_ws(e);
    if (*e->p == '?') {
        ++e->p;
        int64_t t = ppe_ternary(e);
        ppe_ws(e);
        if (*e->p == ':') ++e->p;
        int64_t f = ppe_ternary(e);
        return c ? t : f;
    }
    return c;
}

static bool pp_eval_if(struct pp_state *pp, const char *expr, const char *file, int line)
{
    /* First replace defined(X) / defined X before macro expansion. */
    struct c17_buf pre = {0};
    const char *p = expr;

    while (*p != '\0') {
        if (pp_is_ident_start(*p)) {
            const char *id = p;
            while (pp_is_ident_char(*p)) ++p;
            size_t idl = (size_t)(p - id);

            if (idl == 7U && memcmp(id, "defined", 7U) == 0) {
                while (*p == ' ' || *p == '\t') ++p;
                bool paren = false;
                if (*p == '(') {
                    paren = true;
                    ++p;
                    while (*p == ' ' || *p == '\t') ++p;
                }
                const char *mn = p;
                while (pp_is_ident_char(*p)) ++p;
                size_t mnl = (size_t)(p - mn);
                if (paren) {
                    while (*p == ' ' || *p == '\t') ++p;
                    if (*p == ')') ++p;
                }
                bool is_def = pp_find_macro(pp, mn, mnl) != NULL;
                (void)c17_buf_putc(&pre, is_def ? '1' : '0');
                continue;
            }
            (void)c17_buf_append(&pre, id, idl);
            continue;
        }
        (void)c17_buf_putc(&pre, (uint8_t)*p++);
    }
    struct c17_buf exp = {0};
    (void)pp_expand_line(pp, pre.data != NULL ? (const char *)pre.data : "", file, line, 0, &exp);
    c17_buf_free(&pre);
    struct pp_expr e = {.p = exp.data != NULL ? (const char *)exp.data : ""};
    int64_t v = ppe_ternary(&e);
    c17_buf_free(&exp);
    return v != 0;
}

/* ---------- Directive Processing ---------- */

static bool pp_process_text(
    struct pp_state *pp,
    const char *file,
    const char *raw_src,
    int depth,
    struct c17_buf *out
);

static bool pp_handle_include(
    struct pp_state *pp,
    const char *phys_file,
    const char *diag_file,
    int line,
    const char *arg,
    int depth,
    struct c17_buf *out
)
{
    if (depth >= PP_MAX_INCLUDE_DEPTH) {
        pp_error(pp, diag_file, line, "include depth exceeded");
        return false;
    }
    while (*arg == ' ' || *arg == '\t') ++arg;
    bool angled = false;
    char endc = '"';

    if (*arg == '<') {
        angled = true;
        endc = '>';
        ++arg;
    } else if (*arg == '"') {
        ++arg;
    } else {
        pp_error(pp, diag_file, line, "malformed #include");
        return false;
    }
    const char *end = strchr(arg, endc);

    if (end == NULL || end == arg) {
        pp_error(pp, diag_file, line, "unterminated #include");
        return false;
    }
    char *iname = c17_strndup(arg, (size_t)(end - arg));

    if (iname == NULL) {
        return false;
    }

    char *loaded = NULL;
    char *resolved = NULL;

    /* 1. For "..." try directory of physical current source file first (unaffected by #line). */
    if (!angled && phys_file != NULL) {
        const char *sl = strrchr(phys_file, '/');
        struct c17_buf pathb = {0};

        if (sl != NULL) {
            (void)c17_buf_append(&pathb, phys_file, (size_t)(sl - phys_file + 1));
        }
        (void)c17_buf_puts(&pathb, iname);
        if (pathb.data != NULL) {
            size_t sz = 0U;
            loaded = (char *)c17_read_file((const char *)pathb.data, &sz);
            if (loaded != NULL) {
                resolved = (char *)pathb.data;
            } else {
                c17_buf_free(&pathb);
            }
        }
    }
    /* 2. Try -I search directories. */
    if (loaded == NULL && pp->opt != NULL) {
        for (size_t i = 0U; i < pp->opt->inc_count; ++i) {
            struct c17_buf pathb = {0};
            (void)c17_buf_puts(&pathb, pp->opt->inc_dirs[i]);
            (void)c17_buf_putc(&pathb, '/');
            (void)c17_buf_puts(&pathb, iname);
            if (pathb.data != NULL) {
                size_t sz = 0U;
                loaded = (char *)c17_read_file((const char *)pathb.data, &sz);
                if (loaded != NULL) {
                    resolved = (char *)pathb.data;
                    break;
                }
                c17_buf_free(&pathb);
            }
        }
    }
    /* 3. Try built-in virtual standard headers. */
    if (loaded == NULL) {
        const char *vh = pp_find_builtin_header(iname);

        if (vh != NULL) {
            bool ok = pp_process_text(pp, iname, vh, depth + 1, out);
            free(iname);
            return ok;
        }
    }
    /* 4. Try default on-disk system include directory /usr/include. */
    if (loaded == NULL) {
        struct c17_buf pathb = {0};

        (void)c17_buf_puts(&pathb, "/usr/include/");
        (void)c17_buf_puts(&pathb, iname);
        if (pathb.data != NULL) {
            size_t sz = 0U;

            loaded = (char *)c17_read_file((const char *)pathb.data, &sz);
            if (loaded != NULL) {
                resolved = (char *)pathb.data;
            } else {
                c17_buf_free(&pathb);
            }
        }
    }
    if (loaded == NULL) {
        char msg[192];
        (void)snprintf(msg, sizeof(msg), "header not found: %s", iname);
        pp_error(pp, diag_file, line, msg);
        free(iname);
        return false;
    }
    bool ok = pp_process_text(pp, resolved != NULL ? resolved : iname, loaded, depth + 1, out);
    free(loaded);
    free(resolved);
    free(iname);
    return ok;
}

static bool pp_handle_define(struct pp_state *pp, const char *file, int line, const char *p)
{
    while (*p == ' ' || *p == '\t') ++p;
    if (!pp_is_ident_start(*p)) {
        pp_error(pp, file, line, "invalid #define macro name");
        return false;
    }
    const char *ns = p;
    while (pp_is_ident_char(*p)) ++p;
    size_t nlen = (size_t)(p - ns);

    bool is_func = false;
    bool is_var = false;
    char **params = NULL;
    size_t pc = 0U;
    size_t pcap = 0U;

    if (*p == '(') {
        is_func = true;
        ++p;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != ')') {
            for (;;) {
                while (*p == ' ' || *p == '\t') ++p;
                if (p[0] == '.' && p[1] == '.' && p[2] == '.') {
                    is_var = true;
                    p += 3;
                    while (*p == ' ' || *p == '\t') ++p;
                    if (*p == ')') ++p;
                    break;
                }
                if (!pp_is_ident_start(*p)) {
                    pp_error(pp, file, line, "invalid macro parameter");
                    for (size_t i = 0U; i < pc; ++i) free(params[i]);
                    free(params);
                    return false;
                }
                const char *ps = p;
                while (pp_is_ident_char(*p)) ++p;
                char *pcopy = c17_strndup(ps, (size_t)(p - ps));
                if (pcopy == NULL) {
                    for (size_t i = 0U; i < pc; ++i) free(params[i]);
                    free(params);
                    return false;
                }
                if (pc >= pcap) {
                    size_t nc = pcap == 0U ? 8U : pcap * 2U;
                    char **np = (char **)realloc(params, nc * sizeof(*np));
                    if (np == NULL) {
                        free(pcopy);
                        for (size_t i = 0U; i < pc; ++i) free(params[i]);
                        free(params);
                        return false;
                    }
                    params = np;
                    pcap = nc;
                }
                params[pc++] = pcopy;
                while (*p == ' ' || *p == '\t') ++p;
                if (*p == ',') {
                    ++p;
                    continue;
                }
                if (*p == ')') {
                    ++p;
                    break;
                }
                pp_error(pp, file, line, "unterminated macro parameter list");
                for (size_t i = 0U; i < pc; ++i) free(params[i]);
                free(params);
                return false;
            }
        } else {
            ++p;
        }
    }
    while (*p == ' ' || *p == '\t') ++p;
    size_t blen = strlen(p);
    while (blen > 0U && (p[blen - 1U] == ' ' || p[blen - 1U] == '\t')) --blen;
    char *body = c17_strndup(p, blen);

    if (body == NULL) {
        for (size_t i = 0U; i < pc; ++i) free(params[i]);
        free(params);
        return false;
    }
    bool ok = pp_define_macro(pp, ns, nlen, is_func, is_var, params, pc, body);
    free(body);
    return ok;
}

static bool pp_has_open_func_macro(struct pp_state *pp, const char *s, const char *next_line)
{
    if (s == NULL) return false;
    const char *p = s;

    while (*p != '\0') {
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (*p != '\0' && *p != q) {
                if (*p == '\\' && p[1] != '\0') ++p;
                ++p;
            }
            if (*p == q) ++p;
            continue;
        }
        if (pp_is_ident_start(*p)) {
            const char *id = p;
            while (pp_is_ident_char(*p)) ++p;
            const struct pp_macro *m = pp_find_macro(pp, id, (size_t)(p - id));
            if (m != NULL && m->is_func) {
                const char *q = p;
                while (*q == ' ' || *q == '\t') ++q;
                if (*q == '\0' && next_line != NULL) {
                    const char *nq = next_line;
                    while (*nq == ' ' || *nq == '\t' || *nq == '\n') ++nq;
                    if (*nq == '(') {
                        return true;
                    }
                }
                if (*q == '(') {
                    int depth = 1;
                    ++q;
                    while (*q != '\0' && depth > 0) {
                        if (*q == '"' || *q == '\'') {
                            char qc = *q++;
                            while (*q != '\0' && *q != qc) {
                                if (*q == '\\' && q[1] != '\0') ++q;
                                ++q;
                            }
                            if (*q == qc) ++q;
                            continue;
                        }
                        if (*q == '(') ++depth;
                        else if (*q == ')') --depth;
                        ++q;
                    }
                    if (depth > 0) {
                        return true;
                    }
                    p = q;
                    continue;
                }
            }
            continue;
        }
        ++p;
    }
    return false;
}

static bool pp_emit_line_marker(struct c17_buf *out, int line, const char *file)
{
    char nb[32];
    const char *fn = file != NULL ? file : "<input>";

    if (line < 1) line = 1;
    (void)snprintf(nb, sizeof(nb), "#line %d \"", line);
    if (!c17_buf_puts(out, nb)) return false;
    for (const char *p = fn; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '"') {
            if (!c17_buf_putc(out, '\\')) return false;
        }
        if (!c17_buf_putc(out, (uint8_t)*p)) return false;
    }
    return c17_buf_puts(out, "\"\n");
}

static bool pp_process_text(
    struct pp_state *pp,
    const char *file,
    const char *raw_src,
    int depth,
    struct c17_buf *out
)
{
    char *clean = pp_clean_source(raw_src);

    if (clean == NULL) {
        pp_error(pp, file, 1, "out of memory");
        return false;
    }
    char *cur_file = c17_strdup(file != NULL ? file : "<input>");
    if (cur_file == NULL) {
        free(clean);
        pp_error(pp, file, 1, "out of memory");
        return false;
    }
    const char *p = clean;
    int line_no = 1;

    if (!pp_emit_line_marker(out, line_no, cur_file)) {
        free(cur_file);
        free(clean);
        pp->failed = true;
        return false;
    }

    while (*p != '\0' && !pp->failed) {
        const char *ls = p;
        const char *nl = strchr(p, '\n');
        size_t llen = nl != NULL ? (size_t)(nl - ls) : strlen(ls);
        char *lcopy = c17_strndup(ls, llen);

        if (lcopy == NULL) {
            free(cur_file);
            free(clean);
            return false;
        }
        const char *t = lcopy;
        while (*t == ' ' || *t == '\t') ++t;

        if (*t == '#') {
            bool emitted_nl = false;
            ++t;
            while (*t == ' ' || *t == '\t') ++t;
            const char *ds = t;
            while (pp_is_ident_char(*t)) ++t;
            size_t dl = (size_t)(t - ds);

            if (dl == 5U && memcmp(ds, "ifdef", 5U) == 0) {
                if (pp->cond_depth >= PP_MAX_COND_DEPTH) {
                    pp_error(pp, cur_file, line_no, "conditional nesting too deep");
                } else {
                    while (*t == ' ' || *t == '\t') ++t;
                    const char *ns = t;
                    while (pp_is_ident_char(*t)) ++t;
                    bool par = pp_active(pp);
                    bool cond = par && pp_find_macro(pp, ns, (size_t)(t - ns)) != NULL;
                    pp->conds[pp->cond_depth++] = (struct pp_cond){
                        .parent_active = par, .this_active = cond, .any_taken = cond, .seen_else = false
                    };
                }
            } else if (dl == 6U && memcmp(ds, "ifndef", 6U) == 0) {
                if (pp->cond_depth >= PP_MAX_COND_DEPTH) {
                    pp_error(pp, cur_file, line_no, "conditional nesting too deep");
                } else {
                    while (*t == ' ' || *t == '\t') ++t;
                    const char *ns = t;
                    while (pp_is_ident_char(*t)) ++t;
                    bool par = pp_active(pp);
                    bool cond = par && pp_find_macro(pp, ns, (size_t)(t - ns)) == NULL;
                    pp->conds[pp->cond_depth++] = (struct pp_cond){
                        .parent_active = par, .this_active = cond, .any_taken = cond, .seen_else = false
                    };
                }
            } else if (dl == 2U && memcmp(ds, "if", 2U) == 0) {
                if (pp->cond_depth >= PP_MAX_COND_DEPTH) {
                    pp_error(pp, cur_file, line_no, "conditional nesting too deep");
                } else {
                    bool par = pp_active(pp);
                    bool cond = par && pp_eval_if(pp, t, cur_file, line_no);
                    pp->conds[pp->cond_depth++] = (struct pp_cond){
                        .parent_active = par, .this_active = cond, .any_taken = cond, .seen_else = false
                    };
                }
            } else if (dl == 4U && memcmp(ds, "elif", 4U) == 0) {
                if (pp->cond_depth == 0U || pp->conds[pp->cond_depth - 1U].seen_else) {
                    pp_error(pp, cur_file, line_no, "unexpected #elif");
                } else {
                    struct pp_cond *c = &pp->conds[pp->cond_depth - 1U];
                    if (c->parent_active && !c->any_taken && pp_eval_if(pp, t, cur_file, line_no)) {
                        c->this_active = true;
                        c->any_taken = true;
                    } else {
                        c->this_active = false;
                    }
                }
            } else if (dl == 4U && memcmp(ds, "else", 4U) == 0) {
                if (pp->cond_depth == 0U || pp->conds[pp->cond_depth - 1U].seen_else) {
                    pp_error(pp, cur_file, line_no, "unexpected #else");
                } else {
                    struct pp_cond *c = &pp->conds[pp->cond_depth - 1U];
                    c->seen_else = true;
                    c->this_active = c->parent_active && !c->any_taken;
                    c->any_taken = true;
                }
            } else if (dl == 5U && memcmp(ds, "endif", 5U) == 0) {
                if (pp->cond_depth == 0U) {
                    pp_error(pp, cur_file, line_no, "unexpected #endif");
                } else {
                    --pp->cond_depth;
                }
            } else if (pp_active(pp)) {
                if (dl == 6U && memcmp(ds, "define", 6U) == 0) {
                    (void)pp_handle_define(pp, cur_file, line_no, t);
                } else if (dl == 5U && memcmp(ds, "undef", 5U) == 0) {
                    while (*t == ' ' || *t == '\t') ++t;
                    const char *ns = t;
                    while (pp_is_ident_char(*t)) ++t;
                    pp_undef_macro(pp, ns, (size_t)(t - ns));
                } else if (dl == 7U && memcmp(ds, "include", 7U) == 0) {
                    if (pp_handle_include(pp, file, cur_file, line_no, t, depth, out)) {
                        if (!pp_emit_line_marker(out, line_no + 1, cur_file)) {
                            pp->failed = true;
                        }
                        emitted_nl = true;
                    }
                } else if (dl == 4U && memcmp(ds, "line", 4U) == 0) {
                    struct c17_buf exp = {0};
                    if (pp_expand_line(pp, t, cur_file, line_no, 0, &exp)) {
                        const char *q = exp.data != NULL ? (const char *)exp.data : "";
                        while (*q == ' ' || *q == '\t') ++q;
                        char *ep = NULL;
                        long nl_val = strtol(q, &ep, 10);
                        if (ep != q && nl_val >= 1 && nl_val <= 2000000000L) {
                            q = ep;
                            while (*q == ' ' || *q == '\t') ++q;
                            if (*q == '"') {
                                ++q;
                                struct c17_buf fb = {0};
                                while (*q != '\0' && *q != '"') {
                                    if (*q == '\\' && q[1] != '\0') ++q;
                                    (void)c17_buf_putc(&fb, (uint8_t)*q++);
                                }
                                if (*q == '"' && fb.len > 0U && c17_buf_putc(&fb, 0U)) {
                                    free(cur_file);
                                    cur_file = (char *)fb.data;
                                    fb.data = NULL;
                                }
                                c17_buf_free(&fb);
                            }
                            line_no = (int)nl_val - 1;
                            if (!pp_emit_line_marker(out, (int)nl_val, cur_file)) {
                                pp->failed = true;
                            }
                            emitted_nl = true;
                        }
                    }
                    c17_buf_free(&exp);
                } else if (dl == 5U && memcmp(ds, "error", 5U) == 0) {
                    while (*t == ' ' || *t == '\t') ++t;
                    pp_error(pp, cur_file, line_no, *t != '\0' ? t : "#error");
                }
            }
            if (!emitted_nl) {
                (void)c17_buf_putc(out, '\n');
            }
        } else if (pp_active(pp)) {
            const char *next_ln = (nl != NULL && nl[1] != '\0') ? (nl + 1) : NULL;
            if (pp_has_open_func_macro(pp, lcopy, next_ln)) {
                struct c17_buf acc = {0};
                int start_line = line_no;
                int joined = 0;

                if (!c17_buf_puts(&acc, lcopy)) {
                    pp->failed = true;
                }
                while (!pp->failed && nl != NULL && nl[1] != '\0' && joined < 64
                       && pp_has_open_func_macro(pp, (const char *)acc.data, nl + 1)) {
                    const char *ns = nl + 1;
                    const char *nt = ns;
                    while (*nt == ' ' || *nt == '\t') ++nt;
                    if (*nt == '#') {
                        break;
                    }
                    const char *nnl = strchr(ns, '\n');
                    size_t nlen = nnl != NULL ? (size_t)(nnl - ns) : strlen(ns);
                    if (!c17_buf_putc(&acc, ' ') || !c17_buf_append(&acc, ns, nlen)) {
                        pp->failed = true;
                        break;
                    }
                    p = ns;
                    nl = nnl;
                    ++line_no;
                    ++joined;
                }
                if (!pp->failed) {
                    if (!pp_expand_line(pp, acc.data != NULL ? (const char *)acc.data : "",
                                        cur_file, start_line, 0, out)
                        || !c17_buf_putc(out, '\n')) {
                        pp->failed = true;
                    } else if (joined > 0 && !pp_emit_line_marker(out, line_no + 1, cur_file)) {
                        pp->failed = true;
                    }
                }
                c17_buf_free(&acc);
            } else if (!pp_expand_line(pp, lcopy, cur_file, line_no, 0, out)
                       || !c17_buf_putc(out, '\n')) {
                pp->failed = true;
            }
        } else {
            (void)c17_buf_putc(out, '\n');
        }
        free(lcopy);
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
        ++line_no;
    }
    free(cur_file);
    free(clean);
    return !pp->failed;
}

char *c17_preprocess(
    const char *src_path,
    const char *src_text,
    const struct c17_pp_opt *opt,
    char *err_buf,
    size_t err_cap
)
{
    struct pp_state *pp = (struct pp_state *)calloc(1U, sizeof(*pp));

    if (pp == NULL) {
        return NULL;
    }
    pp->opt = opt;
    pp->err_buf = err_buf;
    pp->err_cap = err_cap;

    /* Predefined standard C17 + RV64 LP64 macros. */
    static const struct { const char *name; const char *val; } predefs[] = {
        {"__STDC__", "1"},
        {"__STDC_VERSION__", "201710L"},
        {"__STDC_HOSTED__", "1"},
        {"__STDC_NO_COMPLEX__", "1"},
        {"__STDC_NO_THREADS__", "1"},
        {"__riscv", "1"},
        {"__riscv_xlen", "64"},
        {"__LP64__", "1"},
        {"_LP64", "1"},
        {"__CHAR_BIT__", "8"},
        {"__SIZEOF_POINTER__", "8"},
        {"__SIZEOF_LONG__", "8"},
        {"__SIZEOF_INT__", "4"},
        {"__SIZEOF_SHORT__", "2"},
        {"__SIZEOF_LONG_LONG__", "8"},
        {"__BYTE_ORDER__", "1234"},
        {"__ORDER_LITTLE_ENDIAN__", "1234"},
        {"__ORDER_BIG_ENDIAN__", "4321"},
        {"__INT8_TYPE__", "signed char"},
        {"__UINT8_TYPE__", "unsigned char"},
        {"__INT16_TYPE__", "short"},
        {"__UINT16_TYPE__", "unsigned short"},
        {"__INT32_TYPE__", "int"},
        {"__UINT32_TYPE__", "unsigned int"},
        {"__INT64_TYPE__", "long"},
        {"__UINT64_TYPE__", "unsigned long"},
        {"__SIZE_TYPE__", "unsigned long"},
        {"__PTRDIFF_TYPE__", "long"},
        {"__INTPTR_TYPE__", "long"},
        {"__UINTPTR_TYPE__", "unsigned long"},
        {"__INTMAX_TYPE__", "long"},
        {"__UINTMAX_TYPE__", "unsigned long"},
        {"__WCHAR_TYPE__", "int"},
        {"__WINT_TYPE__", "unsigned int"},
        {"__CHAR16_TYPE__", "unsigned short"},
        {"__CHAR32_TYPE__", "unsigned int"},
        {"__SIG_ATOMIC_TYPE__", "int"},
    };
    for (size_t pi = 0U; pi < sizeof(predefs) / sizeof(predefs[0]); ++pi) {
        (void)pp_define_macro(
            pp, predefs[pi].name, strlen(predefs[pi].name), false, false, NULL, 0U, predefs[pi].val
        );
    }

    if (opt != NULL) {
        for (size_t i = 0U; i < opt->op_count; ++i) {
            const char *arg = opt->ops[i].arg;

            if (opt->ops[i].is_undef) {
                pp_undef_macro(pp, arg, strlen(arg));
            } else {
                const char *eq = strchr(arg, '=');

                if (eq != NULL) {
                    (void)pp_define_macro(pp, arg, (size_t)(eq - arg), false, false, NULL, 0U, eq + 1);
                } else {
                    (void)pp_define_macro(pp, arg, strlen(arg), false, false, NULL, 0U, "1");
                }
            }
        }
    }

    struct c17_buf out = {0};
    bool ok = pp_process_text(pp, src_path, src_text, 0, &out);

    if (ok && pp->cond_depth != 0U) {
        pp_error(pp, src_path, 1, "unterminated #if/#ifdef");
        ok = false;
    }
    for (size_t i = 0U; i < pp->macro_count; ++i) {
        pp_free_macro_fields(&pp->macros[i]);
    }
    free(pp->macros);
    free(pp);

    if (!ok) {
        c17_buf_free(&out);
        return NULL;
    }
    if (out.data == NULL && !c17_buf_reserve(&out, 1U)) {
        return NULL;
    }
    return (char *)out.data;
}
