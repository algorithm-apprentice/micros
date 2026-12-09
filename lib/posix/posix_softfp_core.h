#ifndef MICROS_LIB_POSIX_SOFTFP_CORE_H
#define MICROS_LIB_POSIX_SOFTFP_CORE_H

#include <stdbool.h>
#include <stdint.h>

enum {
    MICROS_FE_INEXACT = 0x01U,
    MICROS_FE_UNDERFLOW = 0x02U,
    MICROS_FE_OVERFLOW = 0x04U,
    MICROS_FE_DIVBYZERO = 0x08U,
    MICROS_FE_INVALID = 0x10U,
    MICROS_FE_ALL_EXCEPT = 0x1fU,
};

enum {
    MICROS_FE_TONEAREST = 0U,
    MICROS_FE_TOWARDZERO = 1U,
    MICROS_FE_DOWNWARD = 2U,
    MICROS_FE_UPWARD = 3U,
};

struct micros_fenv_state {
    uint32_t round;
    uint32_t excepts;
};

/* Binary64 (IEEE-754 double) operations */
uint64_t micros_sfp_f64_add(uint64_t a, uint64_t b, struct micros_fenv_state *env);
uint64_t micros_sfp_f64_sub(uint64_t a, uint64_t b, struct micros_fenv_state *env);
uint64_t micros_sfp_f64_mul(uint64_t a, uint64_t b, struct micros_fenv_state *env);
uint64_t micros_sfp_f64_div(uint64_t a, uint64_t b, struct micros_fenv_state *env);
uint64_t micros_sfp_f64_sqrt(uint64_t a, struct micros_fenv_state *env);
uint64_t micros_sfp_f64_fma(uint64_t a, uint64_t b, uint64_t c, struct micros_fenv_state *env);
uint64_t micros_sfp_f64_round_pack(
    uint64_t sign, int exp, uint64_t sig, struct micros_fenv_state *env
);

/* Returns -1 (<), 0 (==), +1 (>), or 2 (unordered). Raises FE_INVALID if signaling or quiet_invalid. */
int micros_sfp_f64_cmp(uint64_t a, uint64_t b, bool signal_on_qnan, struct micros_fenv_state *env);
bool micros_sfp_f64_unord(uint64_t a, uint64_t b, struct micros_fenv_state *env);

int32_t micros_sfp_f64_to_i32(uint64_t a, struct micros_fenv_state *env);
uint32_t micros_sfp_f64_to_u32(uint64_t a, struct micros_fenv_state *env);
int64_t micros_sfp_f64_to_i64(uint64_t a, struct micros_fenv_state *env);
uint64_t micros_sfp_f64_to_u64(uint64_t a, struct micros_fenv_state *env);
uint64_t micros_sfp_i32_to_f64(int32_t v, struct micros_fenv_state *env);
uint64_t micros_sfp_u32_to_f64(uint32_t v, struct micros_fenv_state *env);
uint64_t micros_sfp_i64_to_f64(int64_t v, struct micros_fenv_state *env);
uint64_t micros_sfp_u64_to_f64(uint64_t v, struct micros_fenv_state *env);

/* Binary32 (IEEE-754 float) operations */
uint32_t micros_sfp_f32_add(uint32_t a, uint32_t b, struct micros_fenv_state *env);
uint32_t micros_sfp_f32_sub(uint32_t a, uint32_t b, struct micros_fenv_state *env);
uint32_t micros_sfp_f32_mul(uint32_t a, uint32_t b, struct micros_fenv_state *env);
uint32_t micros_sfp_f32_div(uint32_t a, uint32_t b, struct micros_fenv_state *env);
uint32_t micros_sfp_f32_sqrt(uint32_t a, struct micros_fenv_state *env);
uint32_t micros_sfp_f32_fma(uint32_t a, uint32_t b, uint32_t c, struct micros_fenv_state *env);
uint32_t micros_sfp_f32_round_pack(
    uint32_t sign, int exp, uint32_t sig, struct micros_fenv_state *env
);
int micros_sfp_f32_cmp(uint32_t a, uint32_t b, bool signal_on_qnan, struct micros_fenv_state *env);
bool micros_sfp_f32_unord(uint32_t a, uint32_t b, struct micros_fenv_state *env);

int32_t micros_sfp_f32_to_i32(uint32_t a, struct micros_fenv_state *env);
uint32_t micros_sfp_f32_to_u32(uint32_t a, struct micros_fenv_state *env);
int64_t micros_sfp_f32_to_i64(uint32_t a, struct micros_fenv_state *env);
uint64_t micros_sfp_f32_to_u64(uint32_t a, struct micros_fenv_state *env);
uint32_t micros_sfp_i32_to_f32(int32_t v, struct micros_fenv_state *env);
uint32_t micros_sfp_u32_to_f32(uint32_t v, struct micros_fenv_state *env);
uint32_t micros_sfp_i64_to_f32(int64_t v, struct micros_fenv_state *env);
uint32_t micros_sfp_u64_to_f32(uint64_t v, struct micros_fenv_state *env);

/* Precision conversions */
uint64_t micros_sfp_f32_to_f64(uint32_t a, struct micros_fenv_state *env);
uint32_t micros_sfp_f64_to_f32(uint64_t a, struct micros_fenv_state *env);

#endif
