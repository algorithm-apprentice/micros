#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_scanf_core.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>

static int ps_file_getc(void *ctx)
{
    return getc_unlocked((FILE *)ctx);
}

static int ps_file_ungetc(void *ctx, int ch)
{
    return micros_posix_stdio_ungetc_unlocked(ch, (FILE *)ctx);
}

int vfscanf(FILE *restrict stream, const char *restrict fmt, va_list ap)
{
    struct __micros_pthread_cleanup_node guard;
    struct micros_scanf_ops ops;
    int err = 0;
    int rc;

    if (stream == NULL) {
        errno = EBADF;
        return EOF;
    }
    if (fmt == NULL) {
        errno = EINVAL;
        return EOF;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    if (!micros_posix_stdio_is_readable_unlocked(stream)) {
        micros_posix_stdio_set_err_unlocked(stream);
        micros_posix_stdio_lock_leave(stream, &guard, true);
        errno = EBADF;
        return EOF;
    }
    micros_posix_stdio_set_byte_orient_unlocked(stream);
    ops = (struct micros_scanf_ops){
        .ctx = stream,
        .getc_fn = ps_file_getc,
        .ungetc_fn = ps_file_ungetc,
        .utf8 = micros_posix_locale_is_utf8(),
        .fenv = micros_posix_fenv_current(),
    };
    rc = micros_scanf_run(&ops, fmt, ap, &err);
    if (err == EILSEQ) {
        micros_posix_stdio_set_err_unlocked(stream);
    }
    micros_posix_stdio_lock_leave(stream, &guard, true);
    if (err != 0) {
        errno = err;
    }
    return rc;
}

int fscanf(FILE *restrict stream, const char *restrict fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vfscanf(stream, fmt, ap);
    va_end(ap);
    return rc;
}

int vscanf(const char *restrict fmt, va_list ap)
{
    return vfscanf(stdin, fmt, ap);
}

int scanf(const char *restrict fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vfscanf(stdin, fmt, ap);
    va_end(ap);
    return rc;
}

struct ps_str_cursor {
    const char *start;
    const char *cur;
};

static int ps_str_getc(void *ctx)
{
    struct ps_str_cursor *sc = (struct ps_str_cursor *)ctx;

    if (*sc->cur == '\0') {
        return EOF;
    }
    return (unsigned char)(*sc->cur++);
}

static int ps_str_ungetc(void *ctx, int ch)
{
    struct ps_str_cursor *sc = (struct ps_str_cursor *)ctx;

    if (ch == EOF || sc->cur <= sc->start) {
        return EOF;
    }
    --sc->cur;
    return (unsigned char)ch;
}

int vsscanf(const char *restrict s, const char *restrict fmt, va_list ap)
{
    struct ps_str_cursor cur;
    struct micros_scanf_ops ops;
    int err = 0;
    int rc;

    if (s == NULL || fmt == NULL) {
        errno = EINVAL;
        return EOF;
    }
    cur = (struct ps_str_cursor){.start = s, .cur = s};
    ops = (struct micros_scanf_ops){
        .ctx = &cur,
        .getc_fn = ps_str_getc,
        .ungetc_fn = ps_str_ungetc,
        .utf8 = micros_posix_locale_is_utf8(),
        .fenv = micros_posix_fenv_current(),
    };
    rc = micros_scanf_run(&ops, fmt, ap, &err);
    if (err != 0) {
        errno = err;
    }
    return rc;
}

int sscanf(const char *restrict s, const char *restrict fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vsscanf(s, fmt, ap);
    va_end(ap);
    return rc;
}
