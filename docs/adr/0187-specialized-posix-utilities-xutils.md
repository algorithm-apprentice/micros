# ADR-0187: Specialized POSIX.1-2024 Utilities Multi-Call Suite (SOM-19)

- Status: Accepted
- Date: 2026-12-09
- Milestone: Milestone 10 (POSIX Shell and Utilities, `SOM-19` completion)
- Related:
  - [ADR-0081](0081-complete-posix-compatible-system-goal.md)
  - [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md)
  - [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)
  - [ADR-0166](0166-mandatory-posix-utilities-suite.md)
  - [ADR-0167](0167-posix-locale-regex-glob-databases-and-sysconf.md)
  - [ADR-0186](0186-complete-posix-shell-and-31-page-application-images.md)
  - [Staged-omission manifest](../research/posix-staged-omission-manifest.md) (`SOM-19`, `SOM-28`)

## Context

[ADR-0166](0166-mandatory-posix-utilities-suite.md) delivered the core
multi-call POSIX utilities suite (`user/posix_utils/` -> `/bin/putils`, 30
applets including `mkdir`, `rmdir`, `rm`, `cp`, `mv`, `ln`, `touch`, `chmod`,
`ls`, `cat`, `wc`, `head`, `tail`, `grep`, `sort`, `uniq`, `cut`, `tr`, `tee`,
`cmp`, `basename`, `dirname`, `id`, `env`, `sleep`, `echo`, `pwd`, `true`,
`false`, and `uptime`), while explicitly leaving the six specialized POSIX
text-processing, traversal, comparison, and archive utilities (`sed`, `awk`,
`find`, `xargs`, `diff`, `pax`) staged under `SOM-19`.

Two architectural constraints govern delivery of these six utilities on
`micros`:

1. **Zero `micros/*.h` authority boundary**: Every utility must compile
   strictly against `include/posix/` and `lib/posix/` (and identically against
   host POSIX libc under ASan/UBSan) so it validates the public POSIX surface
   without private kernel/service shortcuts.
2. **RV64IMAC `-nostdlib` + 31-page ELF + 64-block RAMFS budgets**:
   - The RISC-V64 target (`-march=rv64imac_zicsr_zifencei -nostdlib`) has no
     hardware FPU and no soft-float runtime library (`libgcc`), so `awk`
     arithmetic must avoid `float`/`double` and `__divti3` operations.
   - `putils.elf` already occupies 15 static pages (77 KiB / 19 RAMFS blocks)
     and `sh.elf` occupies 25 RAMFS blocks (97 KiB). Bundling `sed`, `awk`,
     `find`, `xargs`, `diff`, and `pax` into `putils.elf` would exhaust both
     the 31-page ELF ceiling and the 64-block bootstrap RAMFS seed budget.

## Decision

### 1. Standalone Multi-Call Binary `user/posix_ext_utils/` (`/bin/xutils`)

Deliver the six specialized POSIX.1-2024 utilities as an independently authored,
pure standard POSIX C17 multi-call binary `user/posix_ext_utils/` linked into
`/bin/xutils` (zero `micros/*.h` includes), dispatching either by
`basename(argv[0])` (`sed`, `awk`, `find`, `xargs`, `diff`, `pax`) or via
`xutils <applet> [args...]`:

- `xu_core.h` / `xu_common.c`: dynamic byte buffers (`struct xu_buf`), line
  readers, path joining, and applet dispatch declarations.
- `xu_sed.c` (`sed`): POSIX stream editor with `-n`, `-e`, `-f`, `-E`,
  0/1/2-address ranges (line numbers, `$` via 1-line lookahead, `/re/`,
  `\%re%`, empty-regex reuse, `!` negation), `{ ... }` blocks, labels/branches
  (`:`, `b`, `t`), pattern/hold space (`h`/`H`/`g`/`G`/`x`), `d`/`D`,
  `p`/`P`, `n`/`N`, `q`, `s///[gpN i w]` with `&` and `\1..\9`, `y///`,
  `a\`/`i\`/`c\`, `=`, `l`, `r`, and `w`.
- `xu_awk.c` (`awk`): POSIX pattern-scanning and text-processing interpreter
  with `-F`, `-v`, `-f`, `BEGIN`/`END`/pattern/range rules, user-defined
  `function`, associative arrays (`arr[k]`, multi-dimensional `SUBSEP`,
  `for (k in arr)`, `in`, `delete`), built-in variables (`FS`, `OFS`, `ORS`,
  `RS`, `NR`, `FNR`, `NF`, `FILENAME`, `SUBSEP`, `RSTART`, `RLENGTH`, `ARGC`,
  `ARGV`, `ENVIRON`), ERE matching (`~`/`!~`), redirections (`>`, `>>`, `|`),
  `getline`, `print`/`printf`/`sprintf`, string/regex builtins (`length`,
  `substr`, `index`, `split`, `sub`, `gsub`, `match`, `tolower`, `toupper`,
  `int`, `system`, `close`), and a soft-float-free 64-bit scaled fixed-point
  decimal numeric engine (`scale = 10^6`, exact integer and 6-decimal
  arithmetic without `float`, `double`, or `__divti3`).
- `xu_find.c` (`find`): directory hierarchy traversal with `-H`/`-L` (and
  `(dev, ino)` symlink cycle detection), expression grammar (`( )`, `!`,
  implicit/explicit `-a`, `-o`), primaries (`-name`, `-path`, `-type`, `-perm`,
  `-size`, `-links`, `-user`, `-group`, `-newer`, `-mtime`/`-atime`/`-ctime`,
  `-maxdepth`, `-mindepth`, `-depth`, `-prune`), and actions (`-print`,
  `-print0`, `-exec ... {} ;`, batched `-exec ... {} +`, `-ok ... {} ;`).
- `xu_xargs.c` (`xargs`): POSIX argument-list builder with `-n`, `-s`, `-I`,
  `-L`, `-E`, `-0`, `-d`, `-t`, `-p`, `-x`, `-r`, POSIX whitespace/quote/escape
  tokenization, and normative exit status mapping (`0`, `123`, `124`, `125`,
  `126`, `127`).
- `xu_diff.c` (`diff`): Myers shortest-edit-script (SES) LCS line comparison
  supporting normal, unified (`-u`/`-U`), context (`-c`/`-C`), `ed` (`-e`),
  brief (`-q`), whitespace/case flags (`-b`, `-w`, `-i`), stdin (`-`),
  recursive directory diff (`-r`), and normative exit codes (`0`/`1`/`2`).
- `xu_pax.c` (`pax`): POSIX portable archive interchange supporting list,
  read/extract (`-r`), write/create (`-w`), and copy (`-r -w`) modes,
  canonical POSIX.1-2024 `ustar` (512-byte header blocks with `prefix`
  splitting and checksum verification) and POSIX `cpio` (`070707` octal ASCII
  `odc`) formats with format auto-detection on read, regular/directory/symlink/
  hardlink/FIFO entries, `-f`, `-x`, `-v`, `-d`, `-k`, `-u`, `-p`, and `-s`
  regex filename substitution with path-traversal hardening.
- `xu_main.c`: multi-call driver matching `pu_main.c`.

### 2. Dedicated Validation Gate (`posix-ext-utils` & `test-qemu-posix-ext-utils`)

- Host ASan/UBSan CTest target `posix-ext-utils` (`tests/host/posix_ext_utils_test.c`)
  verifying every applet, parser/evaluator edge case, Myers diff invariants,
  `ustar`/`cpio` round-trip fidelity, path-traversal rejection, and
  deterministic randomized fuzzing for `sed`, `awk`, and `diff`.
- Dedicated RISC-V64 QEMU integration workflow `test-qemu-posix-ext-utils`
  seeding `/sbin/init`, `/bin/sh`, `/bin/xutils` (28 static ELF pages), and
  `/sbin/xutilstest` (`tests/qemu/posix_ext_utils_probe.c`, pure standard POSIX
  C17 with zero `micros/*.h` includes) within the 64-block bootstrap RAMFS
  budget, verifying all six utilities end-to-end including symlink `argv[0]`
  basename dispatch (`/etc/xu/sed`, `/etc/xu/find`, `/etc/xu/awk`,
  `/etc/xu/pax -> /bin/xutils`), `ustar` and `cpio` round-trips, and exact
  `resources=baseline` reclamation.
- On persistent MFS root disks (Milestone 11 / `SOM-28`), `/bin/putils` and
  `/bin/xutils` coexist cleanly alongside `/bin/sh`.

## Consequences

- Closes `SOM-19` completely, leaving only `SOM-28` (Milestone 11 versioned
  POSIX.1-2024 conformance capability matrix and representative workload suite)
  remaining in the staged-omission manifest.
- Zero changes to kernel, VM, PM, VFS, TTY, RAMFS, or MFS ABI boundaries.
- Zero soft-float dependencies on RV64IMAC `-nostdlib`.
