#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_memstream_core.h"
#include "lib/posix/posix_wstdio_core.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

/* ---- Wide memory stream backend (open_wmemstream) ---- */

static int pw_whence_to_core(int whence)
{
    if (whence == SEEK_SET) return MICROS_MEM_SEEK_SET;
    if (whence == SEEK_CUR) return MICROS_MEM_SEEK_CUR;
    if (whence == SEEK_END) return MICROS_MEM_SEEK_END;
    return -1;
}

static ssize_t pw_wmstream_read(void *ctx, uint8_t *dst, size_t len)
{
    (void)ctx;
    (void)dst;
    (void)len;
    errno = EBADF;
    return -1;
}

static ssize_t pw_wmstream_write(void *ctx, const uint8_t *src, size_t len)
{
    (void)ctx;
    (void)src;
    (void)len;
    errno = EBADF;
    return -1;
}

static off_t pw_wmstream_seek(void *ctx, off_t offset, int whence)
{
    int err = 0;
    int64_t rc = micros_wmstream_seek(
        (struct micros_wmstream_state *)ctx, (int64_t)offset, pw_whence_to_core(whence), &err
    );

    if (rc < 0) {
        errno = err != 0 ? err : EINVAL;
        return (off_t)-1;
    }
    return (off_t)rc;
}

static int pw_wmstream_flush(void *ctx)
{
    return micros_wmstream_flush((struct micros_wmstream_state *)ctx);
}

static int pw_wmstream_close(void *ctx)
{
    return micros_wmstream_close((struct micros_wmstream_state *)ctx);
}

static int pw_wmstream_putwc(void *ctx, int32_t wc)
{
    int err = 0;
    int rc = micros_wmstream_putwc((struct micros_wmstream_state *)ctx, (wchar_t)wc, &err);

    if (rc != 0 && err != 0) {
        errno = err;
    }
    return rc;
}

static const struct micros_stdio_backend pw_wmstream_backend = {
    .read = pw_wmstream_read,
    .write = pw_wmstream_write,
    .seek = pw_wmstream_seek,
    .flush = pw_wmstream_flush,
    .close = pw_wmstream_close,
    .putwc = pw_wmstream_putwc,
};

FILE *open_wmemstream(wchar_t **bufp, size_t *sizep)
{
    int err = 0;
    struct micros_wmstream_state *st = micros_wmstream_create(bufp, sizep, &err);
    FILE *fp;

    if (st == NULL) {
        errno = err != 0 ? err : EINVAL;
        return NULL;
    }
    /* POSIX.1-2024: open_wmemstream() streams are wide-oriented. */
    fp = micros_posix_stdio_open_backend(MICROS_STDIO_OPEN_WRITE, 1, &pw_wmstream_backend, st);
    if (fp == NULL) {
        int saved = errno;

        micros_wmstream_destroy(st);
        errno = saved;
        return NULL;
    }
    (void)micros_wmstream_flush(st);
    return fp;
}

/* ---- Wide formatted output (vfwprintf / fwprintf / vwprintf / wprintf) ---- */

static int pw_file_putwc(void *ctx, wchar_t wc)
{
    return micros_posix_fputwc_unlocked((int32_t)wc, (FILE *)ctx) == (uint32_t)WEOF ? -1 : 0;
}

int vfwprintf(FILE *restrict stream, const wchar_t *restrict format, va_list arg)
{
    struct __micros_pthread_cleanup_node guard;
    int8_t *orient = NULL;
    uint32_t *flags = NULL;
    uint32_t err_flag = 0;
    uint32_t write_flag = 0;
    struct micros_wprintf_ops ops;
    int err = 0;
    int rc;

    if (stream == NULL) {
        errno = EBADF;
        return -1;
    }
    if (format == NULL) {
        errno = EINVAL;
        return -1;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    if (
        !micros_posix_stdio_wide_state(
            stream, &orient, NULL, &flags, NULL, &err_flag, NULL, &write_flag
        )
        || (*flags & write_flag) == 0
    ) {
        if (flags != NULL) {
            *flags |= err_flag;
        }
        micros_posix_stdio_lock_leave(stream, &guard, true);
        errno = EBADF;
        return -1;
    }
    if (*orient == 0) {
        *orient = 1;
    }
    ops = (struct micros_wprintf_ops){
        .ctx = stream,
        .putwc_fn = pw_file_putwc,
        .utf8 = micros_posix_locale_is_utf8(),
        .fenv = micros_posix_fenv_current(),
    };
    rc = micros_wprintf_run(&ops, format, arg, &err);
    if (rc < 0 && err != 0) {
        *flags |= err_flag;
    }
    micros_posix_stdio_lock_leave(stream, &guard, true);
    if (err != 0) {
        errno = err;
    }
    return rc;
}

int fwprintf(FILE *restrict stream, const wchar_t *restrict format, ...)
{
    va_list ap;
    int rc;

    va_start(ap, format);
    rc = vfwprintf(stream, format, ap);
    va_end(ap);
    return rc;
}

int vwprintf(const wchar_t *restrict format, va_list arg)
{
    return vfwprintf(stdout, format, arg);
}

int wprintf(const wchar_t *restrict format, ...)
{
    va_list ap;
    int rc;

    va_start(ap, format);
    rc = vfwprintf(stdout, format, ap);
    va_end(ap);
    return rc;
}

/* ---- Wide formatted input (vfwscanf / fwscanf / vwscanf / wscanf / vswscanf / swscanf) ---- */

static int64_t pw_file_getwc(void *ctx)
{
    uint32_t wc = micros_posix_fgetwc_unlocked((FILE *)ctx);

    return wc == (uint32_t)WEOF ? -1 : (int64_t)wc;
}

static int64_t pw_file_ungetwc(void *ctx, wchar_t wc)
{
    uint32_t rc = micros_posix_ungetwc_unlocked((uint32_t)wc, (FILE *)ctx);

    return rc == (uint32_t)WEOF ? -1 : (int64_t)rc;
}

static bool pw_file_ferror(void *ctx)
{
    uint32_t *flags = NULL;
    uint32_t err_flag = 0;

    return micros_posix_stdio_wide_state(
               (FILE *)ctx, NULL, NULL, &flags, NULL, &err_flag, NULL, NULL
           )
        && (*flags & err_flag) != 0;
}

int vfwscanf(FILE *restrict stream, const wchar_t *restrict format, va_list arg)
{
    struct __micros_pthread_cleanup_node guard;
    int8_t *orient = NULL;
    uint32_t *flags = NULL;
    uint32_t err_flag = 0;
    struct micros_wscanf_ops ops;
    int err = 0;
    int rc;

    if (stream == NULL) {
        errno = EBADF;
        return EOF;
    }
    if (format == NULL) {
        errno = EINVAL;
        return EOF;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    if (
        !micros_posix_stdio_wide_state(
            stream, &orient, NULL, &flags, NULL, &err_flag, NULL, NULL
        )
        || !micros_posix_stdio_is_readable_unlocked(stream)
    ) {
        if (flags != NULL) {
            *flags |= err_flag;
        }
        micros_posix_stdio_lock_leave(stream, &guard, true);
        errno = EBADF;
        return EOF;
    }
    if (*orient == 0) {
        *orient = 1;
    }
    ops = (struct micros_wscanf_ops){
        .ctx = stream,
        .getwc_fn = pw_file_getwc,
        .ungetwc_fn = pw_file_ungetwc,
        .ferror_fn = pw_file_ferror,
        .utf8 = micros_posix_locale_is_utf8(),
        .fenv = micros_posix_fenv_current(),
    };
    rc = micros_wscanf_run(&ops, format, arg, &err);
    if (err == EILSEQ) {
        *flags |= err_flag;
    }
    micros_posix_stdio_lock_leave(stream, &guard, true);
    if (err != 0) {
        errno = err;
    }
    return rc;
}

int fwscanf(FILE *restrict stream, const wchar_t *restrict format, ...)
{
    va_list ap;
    int rc;

    va_start(ap, format);
    rc = vfwscanf(stream, format, ap);
    va_end(ap);
    return rc;
}

int vwscanf(const wchar_t *restrict format, va_list arg)
{
    return vfwscanf(stdin, format, arg);
}

int wscanf(const wchar_t *restrict format, ...)
{
    va_list ap;
    int rc;

    va_start(ap, format);
    rc = vfwscanf(stdin, format, ap);
    va_end(ap);
    return rc;
}

struct pw_wstr_cursor {
    const wchar_t *start;
    const wchar_t *cur;
};

static int64_t pw_wstr_getwc(void *ctx)
{
    struct pw_wstr_cursor *sc = (struct pw_wstr_cursor *)ctx;

    if (*sc->cur == L'\0') {
        return -1;
    }
    return (int64_t)(uint32_t)(*sc->cur++);
}

static int64_t pw_wstr_ungetwc(void *ctx, wchar_t wc)
{
    struct pw_wstr_cursor *sc = (struct pw_wstr_cursor *)ctx;

    if (sc->cur <= sc->start) {
        return -1;
    }
    --sc->cur;
    return (int64_t)(uint32_t)wc;
}

int vswscanf(const wchar_t *restrict ws, const wchar_t *restrict format, va_list arg)
{
    struct pw_wstr_cursor cur;
    struct micros_wscanf_ops ops;
    int err = 0;
    int rc;

    if (ws == NULL || format == NULL) {
        errno = EINVAL;
        return EOF;
    }
    cur = (struct pw_wstr_cursor){.start = ws, .cur = ws};
    ops = (struct micros_wscanf_ops){
        .ctx = &cur,
        .getwc_fn = pw_wstr_getwc,
        .ungetwc_fn = pw_wstr_ungetwc,
        .utf8 = micros_posix_locale_is_utf8(),
        .fenv = micros_posix_fenv_current(),
    };
    rc = micros_wscanf_run(&ops, format, arg, &err);
    if (err != 0) {
        errno = err;
    }
    return rc;
}

int swscanf(const wchar_t *restrict ws, const wchar_t *restrict format, ...)
{
    va_list ap;
    int rc;

    va_start(ap, format);
    rc = vswscanf(ws, format, ap);
    va_end(ap);
    return rc;
}
