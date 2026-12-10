#ifndef MICROS_LIB_POSIX_WSTDIO_CORE_H
#define MICROS_LIB_POSIX_WSTDIO_CORE_H

#include "lib/posix/posix_softfp_core.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Wide growing memory stream (open_wmemstream) ---- */

struct micros_wmstream_state {
    wchar_t **user_bufp;
    size_t *user_sizep;
    wchar_t *buf;
    size_t cap;
    size_t pos;
    size_t len;
    bool has_saved;
    size_t saved_pos;
    wchar_t saved_wc;
};

struct micros_wmstream_state *micros_wmstream_create(
    wchar_t **bufp,
    size_t *sizep,
    int *err_out
);
int micros_wmstream_putwc(struct micros_wmstream_state *st, wchar_t wc, int *err_out);
int64_t micros_wmstream_seek(
    struct micros_wmstream_state *st,
    int64_t offset,
    int whence,
    int *err_out
);
int micros_wmstream_flush(struct micros_wmstream_state *st);
int micros_wmstream_close(struct micros_wmstream_state *st);
void micros_wmstream_destroy(struct micros_wmstream_state *st);

/* ---- Wide formatted output (fwprintf / wprintf / swprintf family) ---- */

struct micros_wprintf_ops {
    void *ctx;
    /* Returns 0 on success, -1 on write error / buffer overflow. */
    int (*putwc_fn)(void *ctx, wchar_t wc);
    bool utf8;
    struct micros_fenv_state *fenv;
};

int micros_wprintf_run(
    const struct micros_wprintf_ops *ops,
    const wchar_t *fmt,
    va_list ap,
    int *err_out
);

/* ---- Wide formatted input (fwscanf / wscanf / swscanf family) ---- */

struct micros_wscanf_ops {
    void *ctx;
    /* Returns wide char value or -1 for WEOF. */
    int64_t (*getwc_fn)(void *ctx);
    /* Pushes back one wide char; returns wc or -1 on failure. */
    int64_t (*ungetwc_fn)(void *ctx, wchar_t wc);
    /* Optional: returns true if an underlying stream error (e.g. EILSEQ/EIO) occurred. */
    bool (*ferror_fn)(void *ctx);
    bool utf8;
    struct micros_fenv_state *fenv;
};

int micros_wscanf_run(
    const struct micros_wscanf_ops *ops,
    const wchar_t *fmt,
    va_list ap,
    int *err_out
);

#endif
