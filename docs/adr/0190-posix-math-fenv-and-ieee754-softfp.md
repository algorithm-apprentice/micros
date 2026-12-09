# ADR-0190: IEEE-754 Soft-Float Runtime, `<fenv.h>`, `<math.h>`, and Float Formatting on RV64IMAC

- Status: Accepted
- Date: 2026-12-09
- Milestone: Milestone 11 (POSIX.1-2024 Mandatory Base Closure - `<math.h>`, `<fenv.h>`, `strtod`, `%f`/`%e`/`%g`/`%a`)
- Related:
  - [ADR-0001](0001-target-platform.md)
  - [ADR-0081](0081-complete-posix-compatible-system-goal.md)
  - [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)
  - [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md)

## Context

[ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md) tracked
`<math.h>`, `<fenv.h>`, floating-point string conversion (`strtod`/`strtof`),
and `printf` `%f`/`%e`/`%g`/`%a` conversions under `NYI-05` as mandatory
ISO C17 / IEEE Std 1003.1-2024 Base surfaces omitted on the RV64IMAC
`-nostdlib` target (`ADR-0001`).

Enabling hardware FPU instructions (`rv64imafdc`) would require altering kernel
and user trap frames, `sstatus.FS` validation, signal frames, `ptrace` register
layouts, and M:1 pthread context switches across dozens of existing kernel
gates, while still requiring software `<math.h>` and decimal float formatting.
Instead, implementing a self-contained, host-verifiable IEEE-754 binary32 and
binary64 soft-float engine directly wired into per-thread `<fenv.h>` state
preserves the exact `ADR-0001` RV64IMAC kernel/ABI boundary, requires zero
external `libgcc`/`compiler-rt` runtime libraries, and lets `--gc-sections`
exclude all soft-float and `<math.h>` code from integer-only binaries such as
`/bin/sh`, `/bin/putils`, and `/bin/xutils`.

## Decision

### 1. Public `<fenv.h>`, `<math.h>`, and `<stdlib.h>` Contracts

- Add `include/posix/fenv.h` defining `FE_INVALID`, `FE_DIVBYZERO`,
  `FE_OVERFLOW`, `FE_UNDERFLOW`, `FE_INEXACT`, `FE_ALL_EXCEPT`,
  `FE_TONEAREST`, `FE_TOWARDZERO`, `FE_DOWNWARD`, `FE_UPWARD`, `fexcept_t`,
  `fenv_t`, `FE_DFL_ENV`, and all 11 standard `fe*` functions.
- Add `include/posix/math.h` defining `float_t`, `double_t`, `HUGE_VAL*`,
  `INFINITY`, `NAN`, `FP_*`, `MATH_ERRNO`, `MATH_ERREXCEPT`,
  `math_errhandling`, POSIX `M_*` constants, C17 type-generic classification
  and comparison macros (`fpclassify`, `isfinite`, `isinf`, `isnan`,
  `isnormal`, `signbit`, `isgreater`, `isgreaterequal`, `isless`,
  `islessequal`, `islessgreater`, `isunordered`), and the mandatory POSIX.1-2024
  `double` and `float` math functions (`fabs`, `copysign`, `nextafter`, `nan`,
  `frexp`, `ldexp`, `scalbn`, `scalbln`, `ilogb`, `logb`, `modf`, `ceil`,
  `floor`, `trunc`, `round`, `lround`, `llround`, `rint`, `lrint`, `llrint`,
  `nearbyint`, `fmod`, `remainder`, `remquo`, `fmin`, `fmax`, `fdim`, `fma`,
  `sqrt`, `cbrt`, `hypot`, `pow`, `exp`, `exp2`, `expm1`, `log`, `log2`,
  `log10`, `log1p`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`,
  `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh`, `erf`, `erfc`, `lgamma`,
  `tgamma`, and `signgam`).
- Extend `include/posix/stdlib.h` with `strtod`, `strtof`, `strtold`, and
  `atof`.

### 2. IEEE-754 Soft-Float Core and Per-Thread `<fenv.h>` Integration

- `lib/posix/posix_softfp_core.{h,c}`: portable pure-integer IEEE-754 binary32
  and binary64 arithmetic (`add`, `sub`, `mul`, `div`, `sqrt`, `fma`,
  comparisons, integer/float conversions) using 32/64-bit integer limbs (zero
  128-bit compiler-rt division/multiplication calls), honoring all four
  `<fenv.h>` rounding modes (`FE_TONEAREST` tie-to-even, `FE_TOWARDZERO`,
  `FE_DOWNWARD`, `FE_UPWARD`) and raising exact IEEE-754 sticky exception flags
  (`FE_INVALID`, `FE_DIVBYZERO`, `FE_OVERFLOW`, `FE_UNDERFLOW`, `FE_INEXACT`).
- `lib/posix/posix_fenv.c`: per-thread `<fenv.h>` state table keyed by the
  generation-bearing `thread_key_hook` (key `0` for main thread across
  `pthread_create()`, generation-tagged `pthread_t` for worker threads).
- `lib/posix/posix_softfp.c`: RV64IMAC compiler-rt ABI entry points (`__adddf3`,
  `__subdf3`, `__muldf3`, `__divdf3`, comparisons, conversions for `sf`/`df`,
  plus binary128 `tf` compatibility wrappers bridged through binary64).

### 3. Pure-Integer Float Formatting and Parsing

- `lib/posix/posix_fpfmt_core.{h,c}`: pure-integer IEEE-754 binary64 decimal
  and hexadecimal formatter (`%f`/`%F`, `%e`/`%E`, `%g`/`%G`, `%a`/`%A` with
  all standard flags, width, and precision) and parser (`strtod`/`strtof`/
  `strtold`/`atof` supporting decimal, scientific, hexadecimal `0x...p...`,
  `inf`/`infinity`, `nan`, and `ERANGE`).
- Because `posix_fpfmt_core.c` uses zero floating-point operations, integrating
  `%f`/`%e`/`%g`/`%a` into `lib/posix/posix_fmt.c` does not pull soft-float
  code into integer-only applications (`/bin/sh`, `/bin/putils`, `/bin/xutils`).

### 4. Verification

- **Host ASan/UBSan differential test (`posix-math`)**: compares
  `posix_softfp_core`, `posix_math`, and `posix_fpfmt_core` directly against
  the host x86_64 FPU, glibc `libm`, `snprintf`, and `strtod` across normal,
  subnormal, signed-zero, `Inf`, `NaN`, all four `<fenv.h>` rounding modes,
  and boundary cases.
- **RISC-V64 QEMU integration gate (`test-qemu-math`)**: executes the pure
  standard POSIX C17 probe `tests/qemu/math_fenv_probe.c` (`/sbin/mathtest`)
  exercising native C `double`/`float` expressions, `<fenv.h>` rounding modes
  and exception flags across pthreads, `<math.h>` functions, `strtod`/`strtof`,
  `snprintf` `%f`/`%e`/`%g`/`%a`, and exact `resources=baseline`.

## Consequences

- Closes `NYI-05` completely in
  `docs/conformance/posix-2024-capability-matrix.json`.
- Preserves the RV64IMAC kernel/service ABI (`ADR-0001`) with zero kernel
  modifications and negligible impact on integer-only application ELF sizes.
