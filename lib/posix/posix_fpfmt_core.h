#ifndef PLIBC_LIB_POSIX_FPFMT_CORE_H
#define PLIBC_LIB_POSIX_FPFMT_CORE_H

#include "lib/posix/posix_softfp_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PLIBC_FPFMT_MINUS = 1U << 0,
    PLIBC_FPFMT_PLUS = 1U << 1,
    PLIBC_FPFMT_SPACE = 1U << 2,
    PLIBC_FPFMT_HASH = 1U << 3,
    PLIBC_FPFMT_ZERO = 1U << 4,
};

typedef void (*plibc_fpfmt_emit_fn)(void *ctx, char ch);

/*
 * Format IEEE-754 binary64 `bits` for printf conversion `spec`
 * ('f','F','e','E','g','G','a','A') using pure integer arithmetic.
 */
void plibc_fpfmt_format_f64(
    uint64_t bits,
    char spec,
    int precision,
    unsigned int flags,
    int width,
    plibc_fpfmt_emit_fn emit,
    void *ctx
);

/* Pure-integer IEEE binary128 <-> binary64 conversions for printf/scanf %L conversions. */
uint64_t plibc_fpfmt_f128_to_f64_bits(uint64_t lo, uint64_t hi);
void plibc_fpfmt_f64_to_f128_bits(uint64_t bits, uint64_t *lo_out, uint64_t *hi_out);

/*
 * Parse a C17/POSIX floating-point string into IEEE-754 binary64 or binary32 bits
 * using pure integer arithmetic. Sets *end_out and *erange_out on overflow/underflow.
 */
uint64_t plibc_fpfmt_strtod_bits(
    const char *nptr,
    const char **end_out,
    bool *erange_out,
    struct plibc_fenv_state *env
);

uint32_t plibc_fpfmt_strtof_bits(
    const char *nptr,
    const char **end_out,
    bool *erange_out,
    struct plibc_fenv_state *env
);

#endif
