# ADR-0225: Native `/bin/c17` IEEE-754 `float`/`double` Code Generation and `<math.h>` Exports

- Status: Accepted
- Date: 2026-12-12

## Context

`/bin/c17` (`user/posix_c17/`, `ADR-0215`, `ADR-0221`) compiles pure C17
integer, pointer, struct, union, variadic, archive, and `-shared -fPIC`
shared-library programs natively on RISC-V64 `micros`. Meanwhile, `micros`
already ships a complete IEEE-754 binary32/binary64 soft-float runtime
(`lib/posix/posix_softfp.c`, `ADR-0190`), `<math.h>` (`lib/posix/posix_math.c`),
`strtod`/`strtof`/`atof` (`lib/posix/posix_strtod.c`), and soft-float `printf`
formatting (`%f`/`%e`/`%g`/`%a`), all linked into `/lib/crt0.elf` under the
RV64IMAC `-mabi=lp64` soft-float calling convention.

However, `/bin/c17` does not yet parse or emit code for `float`/`double`
types, floating-point literals, `_Generic` selection expressions (used by real
`/usr/include/math.h`), or FP builtin constants (`INFINITY`, `NAN`, `HUGE_VAL`),
and `/lib/crt0.elf` / `posix_dlfcn.c` do not yet export the soft-float ABI
helpers or `<math.h>` symbols to natively compiled executables and `.so`
plugins.

## Decision

1. **Extend `/bin/c17` Lexer, Preprocessor, and Type System (`c17_core.h`,
   `c17_pp.c`, `c17_lex_parse.c`)**:
   - Add `TY_FLOAT` (`size = 4`, `align = 4`) and `TY_DOUBLE` (`size = 8`,
     `align = 8`) to `enum c17_type_kind` (`long double` declarations map to
     `TY_DOUBLE` so standard headers such as `/usr/include/math.h` parse
     cleanly within the binary32/binary64 soft-float ABI).
   - Parse decimal and hexadecimal C17 floating-point literals (including
     leading-dot `.5`, exponents `1e-3` / `0x1.8p+1`, and `f`/`F`/`l`/`L`
     suffixes) via `strtod()`, storing exact IEEE-754 binary32/binary64 bit
     patterns directly in `ND_NUM`.
   - Support C17 `_Generic(ctrl, type: expr, ..., default: expr)` selection
     expressions and FP builtin constants (`__builtin_huge_val`,
     `__builtin_huge_valf`, `__builtin_huge_vall`, `__builtin_inf`,
     `__builtin_inff`, `__builtin_nan`, `__builtin_nanf`) so real
     `/usr/include/math.h` macros (`isnan`, `isinf`, `isfinite`, `signbit`,
     `fpclassify`, `isgreater`, etc.) work natively.
   - Implement C17 usual arithmetic conversions (`ty_common`: `double` >
     `float` > integer), explicit and implicit conversions across assignments,
     compound assignments (`+=`, `-=`, `*=`, `/=`, `++`, `--`), ternary
     branches, returns, prototyped calls, and variadic default argument
     promotion (`float` -> `double` for `printf("%f", ...)`).
   - Reject bitwise/shift/modulo operators (`%`, `<<`, `>>`, `&`, `^`, `|`,
     `~`) on floating-point operands.
   - Support compile-time FP constant expressions in global/static scalar,
     array, and struct initializers (`double`, `float`, and `(int)fp` casts).
   - Add `<math.h>` and `<float.h>` built-in virtual headers (and `strtod`,
     `strtof`, `atof` in `<stdlib.h>`) to `c17_pp.c` while keeping `-I` and
     `/usr/include/math.h` fully supported.

2. **RV64IMAC LP64 Soft-Float Code Generation (`c17_codegen.c`)**:
   - Under RV64 `-mabi=lp64`, `float` values live in low 32 bits of GP
     registers (loaded via `lwu`, stored via `sw`) and `double` values live in
     64-bit GP registers (loaded via `ld`, stored via `sd`).
   - Emit direct calls to standard compiler-rt / libgcc soft-float ABI symbols
     backed by `lib/posix/posix_softfp.c`:
     - Binary ops: `__adddf3`/`__subdf3`/`__muldf3`/`__divdf3` and
       `__addsf3`/`__subsf3`/`__mulsf3`/`__divsf3`;
     - Unary negation: IEEE-754 sign-bit flip (`__negdf2`/`__negsf2` semantics
       preserving `-0.0` and `-NaN`);
     - Comparisons: `__eqdf2`/`__nedf2`/`__ltdf2`/`__ledf2` and
       `__eqsf2`/`__nesf2`/`__ltsf2`/`__lesf2` (handling `NaN` unordered
       comparisons and `-0.0 == +0.0` per IEEE-754);
     - Boolean truthiness (`if`/`while`/`for`/`do`/`?:`/`!`/`&&`/`||`/`_Bool`):
       compare against `+0.0` via `__nedf2`/`__nesf2` so `-0.0` is false and
       `NaN` is true;
     - Conversions: `__extendsfdf2`, `__truncdfsf2`, `__floatsidf`,
       `__floatunsidf`, `__floatdidf`, `__floatundidf`, `__floatsisf`,
       `__floatunsisf`, `__floatdisf`, `__floatundisf`, `__fixdfsi`,
       `__fixunsdfsi`, `__fixdfdi`, `__fixunsdfdi`, `__fixsfsi`,
       `__fixunssfsi`, `__fixsfdi`, `__fixunssfdi`.

3. **Runtime Exports in `/lib/crt0.elf` and `lib/posix/posix_dlfcn.c`**:
   - Export all 42 binary32/binary64 soft-float ABI helpers, `strtod`/
     `strtof`/`atof`, and the `<math.h>` function table (including
     `__micros_fpclassifyf`/`__micros_fpclassifyd`/`__micros_signbitf`/
     `__micros_signbitd`, `fabs`/`copysign`/`floor`/`ceil`/`trunc`/`round`/
     `fmod`/`fmin`/`fmax`/`fma`/`sqrt`/`cbrt`/`hypot`/`pow`/`exp`/`exp2`/
     `expm1`/`log`/`log2`/`log10`/`log1p`/`sin`/`cos`/`tan`/`asin`/`acos`/
     `atan`/`atan2`/`sinh`/`cosh`/`tanh`/`ldexp`/`frexp`/`modf`/`scalbn`/
     `ilogb`/`logb`/`nan` and `f` variants) from `user/posix_c17/c17_crt0.c`
     and `lib/posix/posix_dlfcn.c`.

4. **Verification**:
   - Host ASan/UBSan `posix-c17` CTest: extend the built-in RV64IM interpreter
     with soft-float and `<math.h>` traps (`%f` printf formatting) and verify
     `float`/`double` arithmetic, mixed int/float/double casts, IEEE-754
     `-0.0`/`NaN`/`Inf` comparisons & truthiness, `_Generic`, global/struct/
     array FP initializers, variadic `float -> double` promotion, `<math.h>`
     calls, real `-Iinclude/posix` `<math.h>` parsing, and compile-time
     rejection of invalid FP bitwise/modulo ops.
   - 4-hart QEMU `test-qemu-os-full`: natively compile and execute a C17
     floating-point + `<math.h>` program (`/persist/fpcalc`) with `c17 -lm`
     using real `/usr/include/math.h` (exercising `double`/`float`, `sqrt`,
     `sin`/`cos`, `pow`, `isnan`/`isinf`/`signbit`, `-0.0` truthiness, and
     `printf("%.4f")`), plus a `-shared -fPIC` floating-point `.so` plugin
     loaded via `dlopen()`, surviving across both cold boots with exact
     baseline resource restoration.

## Consequences

- `micros` achieves full IEEE-754 `float`/`double` and `<math.h>` self-hosting
  in `/bin/c17`, `/lib/crt0.elf`, and `dlopen()` shared libraries with zero
  hardware FPU dependency and zero kernel changes.
