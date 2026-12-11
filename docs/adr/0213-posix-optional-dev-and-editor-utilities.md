# ADR-0213: Optional POSIX Development and User-Portability Utilities (`make`, `vi`, `ex`)

- Status: Accepted
- Date: 2026-12-11
- Deciders: micros architecture
- Tags: posix, utilities, make, vi, ex, sd, up

## Context

With mandatory IEEE Std 1003.1-2024 Base conformance (`ADR-0203`), optional
system option groups (`CPT`, `TCT`, `SIO`, `ML`, `MLR`, `SPN`, `ADR-0211`), and
XSI core system interfaces (`ADR-0212`) complete, the remaining practical
workflow gap for building and editing projects directly on `micros` is the
pair of foundational optional POSIX utilities from the Software Development
(`SD`) and User Portability (`UP`) option groups:

1. **`make`** (`SD`): dependency-graph build automation over standard
   Makefiles.
2. **`vi` and `ex`** (`UP`): interactive full-screen VT100/ANSI visual editor
   and scriptable extended line editor over POSIX `termios` and PTYs.

Both utilities depend purely on standard POSIX.1-2024 libc, `/bin/sh`,
`<termios.h>`, `<regex.h>`, and VFS file metadata. Keeping them in a dedicated
pure-POSIX multi-call binary avoids bloating the existing mandatory Base suites
(`/bin/putils`, `/bin/xutils`, `/bin/butils`, `/bin/lutils`) and allows
shipping them both in a dedicated QEMU integration workflow and inside the
unified 4-hart persistent-MFS OS image (`ADR-0207`).

## Decision

Introduce a dedicated pure-POSIX C17 multi-call utility suite **`/bin/dutils`**
under `user/posix_dev_utils/` providing the `make`, `vi`, and `ex` applets
(registered as capability-matrix suite `POSIX-UT-06`), with zero private kernel
or `micros` headers:

1. **Multi-call dispatcher (`user/posix_dev_utils/du_core.h`, `du_main.c`)**:
   - Dispatches via `argv[0]` basename (`make`, `vi`, `ex`) or explicit
     `/bin/dutils <applet> [args...]` invocation.
   - Compiles unchanged on both host Linux (ASan/UBSan CTest `posix-dev-utils`)
     and RISC-V64 `micros` (`micros_posix_dev_utils`).

2. **POSIX `make` (`user/posix_dev_utils/du_make.c`)**:
   - Supports `-f makefile` (repeatable, `-f -` stdin, default `makefile` then
     `Makefile`), `-C dir` (Issue 8), `-n`, `-s`, `-i`, `-k`, `-q`, `-t`, `-e`,
     `-r`, `-p`, command-line `NAME=VALUE` overrides, and positional targets.
   - Implements full POSIX.1-2024 macro syntax: deferred `=`, immediate `:=` /
     `::=` (Issue 8), conditional `?=` (Issue 8), append `+=`, shell-execution
     `!=` (Issue 8), `$(VAR)` / `${VAR}` / `$X` / `$$`, suffix substitution
     `$(VAR:s1=s2)`, and internal macros `$@`, `$(@D)`, `$(@F)`, `$<`, `$*`,
     `$?`, `$^`, with bounded macro recursion detection and `include` /
     `-include`.
   - Implements target rules, double-colon (`::`) rules, special targets
     (`.PHONY`, `.SILENT`, `.IGNORE`, `.PRECIOUS`, `.SUFFIXES`, `.DEFAULT`),
     single- and double-suffix inference rules, 3-color DFS circular-dependency
     detection, nanosecond `stat()` mtime incremental rebuilds, recipe prefixes
     (`@`, `-`, `+`), and `/bin/sh -c` execution.

3. **POSIX `vi` and `ex` (`user/posix_dev_utils/du_vi.c`)**:
   - Shared dynamic line-buffer, undo snapshot, yank register, mark (`a`-`z`),
     and POSIX BRE `<regex.h>` engine.
   - CLI options: `-c command` (repeatable), `+command`, `-R` (read-only), `-s`
     (silent batch `ex`), `-r`, and multi-file argument list (`:n`, `:rew`,
     `:args`).
   - Full `ex` command mode (`p`, `l`, `n`, `=`, `a`, `i`, `c`, `d`, `y`, `pu`,
     `m`, `t`/`co`, `j`, `s/pat/repl/[g][p]`, `g/re/cmd`, `v/re/cmd`, `r`,
     `w`/`w!`, `wq`/`x`, `q`/`q!`, `e`/`e!`, `f`, `u`, `set`, `!cmd`, `vi`).
   - Full-screen VT100/ANSI `vi` visual mode over `termios` raw mode and
     `TIOCGWINSZ`: Normal-mode motions (`h/j/k/l`, arrows, `0/^/$`, `w/b/e`,
     `G/gg/H/M/L`, `Ctrl-F/B/D/U`, `%`, `f/F/t/T`, numeric counts), Insert /
     Replace modes (`i/I/a/A/o/O/s/S/R`), editing operators (`x/X/r/~/J`,
     `dd`/`d<motion>`/`D`, `cc`/`c<motion>`/`C`, `yy`/`Y`/`p`/`P`, `u`, `.`,
     `>>`/`<<`), marks, `/`/`?`/`n`/`N` search, `:` ex prompt, `ZZ`/`ZQ`, and
     clean terminal restoration on exit.

4. **Packaging and Verification**:
   - Host native CTest `posix-dev-utils` (`tests/host/posix_dev_utils_test.c`)
     testing `make`, `ex`, and real-PTY interactive `vi` under ASan/UBSan.
   - Dedicated RISC-V64 QEMU workflow `test-qemu-posix-dev-utils` pairing
     `/bin/dutils` with `/bin/sh` (`user/posix_sh/`) to exercise `make`
     (inference rules, `!=`, `-C`, `-q`, `-k`), `ex -s` batch editing,
     `vi -c` scripting, and live raw-mode VT100 interactive `vi` editing over
     the RISC-V64 console TTY with `resources=baseline`.
   - Pre-stage `/bin/dutils` (`make`, `vi`, `ex`) on the 4 MiB persistent-MFS
     root of `build-os-full-image` (`test-qemu-os-full`); runtime `make`
     recipe execution via `/bin/sh -c` and live interactive `vi` are verified
     by `test-qemu-posix-dev-utils` (until `build-os-full-image` unifies
     `/bin/sh` with `user/posix_sh/` in a follow-up stage).
   - Update `docs/conformance/posix-2024-capability-matrix.{json,md}` to add
     `POSIX-UT-06` and narrow `OPT-05` to the remaining unclaimed optional
     utilities (`c17`, `lex`, `yacc`, `uucp`).

## Consequences

- `micros` ships genuine, self-contained POSIX `make`, `vi`, and `ex` utilities
  both in standalone verification and in the unified persistent-MFS OS image.
- Zero kernel or service ABI changes are required; `make` exercises `fork`,
  `exec`, `waitpid`, `pipe`, `popen`, `stat`, and `/bin/sh`, while `vi`
  exercises `termios` raw mode, `TIOCGWINSZ`, PTYs, and `<regex.h>` end to end.
- `OPT-05` narrows honestly to the remaining optional compiler/generator/legacy
  utilities (`c17`, `lex`, `yacc`, `uucp`).
