# ADR-0199: Non-Local Jumps (`<setjmp.h>`) and Shell Word Expansion (`<wordexp.h>`)

- Status: Accepted
- Date: 2026-12-10
- Supersedes: none
- Related ADRs: ADR-0081, ADR-0160, ADR-0177, ADR-0197, ADR-0198

## Context

Under ADR-0081 and ADR-0197, `NYI-11` tracks two unconditional mandatory ISO C17 / IEEE Std 1003.1-2024 Base surfaces:

1. Non-local jumps (`<setjmp.h>`: `jmp_buf`, `sigjmp_buf`, `setjmp`, `longjmp`, `sigsetjmp`, `siglongjmp`).
2. Shell-like word expansion (`<wordexp.h>`: `wordexp_t`, `WRDE_*`, `wordexp`, `wordfree`).

Both belong purely in user-space libc (`lib/posix/`): `micros` targets RV64IMAC soft-float (`lp64`) with stateless PM signal delivery (`MICROS_PM_MESSAGE_SIGRETURN` restores only the user register frame and `rec->signals.mask`), and already provides `sigprocmask()` (delegating to per-thread masks when M:1 pthreads are active), `/bin/sh -c`, `glob()`, and `fnmatch()`.

## Decision

1. **RV64IMAC `<setjmp.h>` ABI and signal-mask handling**:
   - Define `struct __micros_jmp_buf_storage` (128 bytes, 8-byte aligned) containing `uint64_t __regs[14]` (offsets `0..104` for callee-saved `ra`, `sp`, `s0..s11`), `uint64_t __saved_mask` (offset `112`), and `uint64_t __has_mask` (offset `120`). Define `jmp_buf` and `sigjmp_buf` as 1-element array typedefs of this storage type.
   - Annotate `setjmp` and `sigsetjmp` with `__attribute__((returns_twice))` (plus `#define setjmp(env) setjmp(env)` per ISO C17 7.13) and `longjmp`/`siglongjmp` with `_Noreturn`.
   - Implement `setjmp`, `longjmp`, and `sigsetjmp` in RV64 assembly (`lib/posix/posix_setjmp.S`) with `.option norelax` and per-symbol `.text.<name>` sections for `--gc-sections`.
   - When `savemask != 0`, `sigsetjmp` saves all 14 callee-saved registers and tail-calls `__micros_sigsetjmp_tail` in `lib/posix/posix_setjmp.c`, which queries `sigprocmask(SIG_SETMASK, NULL, &mask)` (preserving `errno`), stores `__saved_mask`/`__has_mask`, and returns `0` directly to the caller without creating a dead frame for `siglongjmp`.
   - `siglongjmp` restores `sigprocmask(SIG_SETMASK, &mask, NULL)` (preserving `errno`) before restoring registers via `longjmp`, mapping `val == 0` to `1` and cleanly supporting jumps out of both kernel-delivered signal handlers and M:1 pthread signal handlers.

2. **Host-testable `<wordexp.h>` engine**:
   - Implement the pure word-expansion state machine in `lib/posix/posix_wordexp_core.{h,c}` with injected environment, passwd-home, command-execution, `glob`, and `fnmatch` callbacks so every stage is tested natively under ASan/UBSan (`posix-wordexp` CTest).
   - Follow IEEE Std 1003.1-2024 Shell Command Language section 2.6 in order: unquoted metacharacter rejection (`WRDE_BADCHAR` for `\n`, `|`, `&`, `;`, `<`, `>`, `(`, `)`, `{`, `}`), quoting (`'...'`, `"..."`, `\`), tilde expansion (`~`, `~user`), parameter expansion (`$var`, `${var}`, `${#var}`, `:-`/`-`/`:=`/`=`/`:+`/`+`/`:?`/`?`/`#`/`##`/`%`/`%%` with `WRDE_UNDEF` -> `WRDE_BADVAL`), command substitution (`$(...)` and backticks, respecting `WRDE_NOCMD` -> `WRDE_CMDSUB` and `WRDE_SHOWERR`), 64-bit signed arithmetic expansion (`$((...))` with overflow-safe evaluation and division-by-zero -> `WRDE_SYNTAX`), `IFS` field splitting on unquoted expansion results only, pathname expansion via `glob()` on unquoted metacharacters, and quote removal.
   - Bind `wordexp()` and `wordfree()` in `lib/posix/posix_wordexp.c` using `getenv`, `setenv`, `getpwnam`, `pipe2`/`fork`/`dup2`/`execl("/bin/sh", "sh", "-c", ...)`, `glob`, and `fnmatch`.
   - Keep `wordexp()` atomic on error (pre-scanning all words for `WRDE_BADCHAR`/`WRDE_SYNTAX` before any command substitution or assignment and staging words before mutating `pwordexp`), and store the active `WRDE_DOOFFS` offset in a private prefix slot before `we_wordv` so `WRDE_APPEND` and `wordfree()` remain safe even when callers populate `we_wordv[0..we_offs-1]` or leave `we_offs` uninitialized on non-`WRDE_DOOFFS` calls.

## Consequences

- Closes `NYI-11` with zero kernel or server ABI changes and zero binary size overhead for applications that do not reference `<setjmp.h>` or `<wordexp.h>` (`--gc-sections`).
- `NYI-12` and `NYI-13` remain explicitly tracked under ADR-0081 until implemented and verified.
