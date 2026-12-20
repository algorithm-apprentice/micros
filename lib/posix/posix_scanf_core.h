#ifndef PLIBC_LIB_POSIX_SCANF_CORE_H
#define PLIBC_LIB_POSIX_SCANF_CORE_H

#include "lib/posix/posix_softfp_core.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>

struct plibc_scanf_ops {
    void *ctx;
    int (*getc_fn)(void *ctx);
    int (*ungetc_fn)(void *ctx, int ch);
    bool utf8;
    struct plibc_fenv_state *fenv;
};

int plibc_scanf_run(
    const struct plibc_scanf_ops *ops,
    const char *fmt,
    va_list ap,
    int *err_out
);

#endif
