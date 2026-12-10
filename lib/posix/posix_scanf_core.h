#ifndef MICROS_LIB_POSIX_SCANF_CORE_H
#define MICROS_LIB_POSIX_SCANF_CORE_H

#include "lib/posix/posix_softfp_core.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>

struct micros_scanf_ops {
    void *ctx;
    int (*getc_fn)(void *ctx);
    int (*ungetc_fn)(void *ctx, int ch);
    bool utf8;
    struct micros_fenv_state *fenv;
};

int micros_scanf_run(
    const struct micros_scanf_ops *ops,
    const char *fmt,
    va_list ap,
    int *err_out
);

#endif
