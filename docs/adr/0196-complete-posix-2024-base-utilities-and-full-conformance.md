# ADR-0196: Complete POSIX.1-2024 Base Utilities and Full Conformance Milestone

- Status: Accepted
- Date: 2026-12-10
- Related: ADR-0081, ADR-0165, ADR-0166, ADR-0186, ADR-0187, ADR-0188, ADR-0195

## Context

After closing `NYI-01` through `NYI-06` and `NYI-08` (ADRs 0189-0195), all 21
mandatory POSIX.1-2024 System Interfaces rows (`POSIX-SI-01`..`POSIX-SI-21`)
and all 24 claimed Option Groups (including `THR`, `TMR`, `MSG`, `SHELL`,
`RTS`, `AIO`, `TSF`) are verified complete. Only one mandatory Base item
remained open in `docs/conformance/posix-2024-capability-matrix.json`:
`NYI-07` (remaining mandatory Base Shell & Utilities beyond `/bin/sh`,
`/bin/putils`, `/bin/xutils`, and `/bin/ps`).

Because static RISC-V64 application ELF images are bounded by
`MICROS_APPLICATION_IMAGE_PAGE_MAX = 31` pages (ADR-0186) and ramfs test seeds
are bounded by 64 4 KiB blocks (ADR-0048), expanding `/bin/putils` or
`/bin/xutils` monotonically would overflow per-binary page limits. Organizing
the remaining utilities into focused pure-POSIX multi-call suites preserves clean
size margins and isolated host and QEMU verification.

## Decision

1. **Complete `/bin/sh` Base builtins (`POSIX-SH-01`)**:
   - Add `getopts` (POSIX option parsing updating `OPTIND`, `OPTARG`, and the
     named variable with silent `:optstring` error mode), `times` (special
     builtin reporting shell and child user/system CPU times via `times()` and
     `_SC_CLK_TCK`), `type`, `hash`, `alias`, and `unalias` (with command-position
     alias expansion and recursion guard) to `user/posix_sh/`.

2. **Add `/bin/lutils` (`POSIX-UT-05`, `user/posix_lang_utils/`) for programmable Base utilities**:
   - `ed`: standard POSIX line editor (`lu_ed.c`) with `.`, `$`, `n`, `+`/`-`,
     `,`, `;`, `/re/`, `?re?`, `'a..z` marks, `a`/`i`/`c`/`d`/`p`/`n`/`l`/`=`,
     `s/re/repl/[g|p|n|N]` with `&` and `\1..\9` captures, `m`/`t`/`j`,
     `g`/`v`, `w`/`W`/`r`/`e`/`E`/`f`/`u`/`q`/`Q`/`H`/`h`, `-s`, `-p`.
   - `bc`: arbitrary-precision decimal calculator language (`lu_bc.c`) with
     `scale`, `ibase`, `obase`, scalar variables and arrays, full arithmetic/
     comparison/assignment operators, `if`/`while`/`for`/`break`/`return`/
     `quit`, user-defined `define` functions with `auto` locals, `sqrt()`,
     `length()`, `scale()`, and `-l` math library (`s`, `c`, `e`, `l`, `a`,
     `j`).
   - `m4`: POSIX macro processor (`lu_m4.c`) with `define`/`undefine`/`defn`/
     `pushdef`/`popdef`, `$0..$9`/`$#`/`$*`/`$@`, `ifdef`/`ifelse`/`shift`/
     `dnl`/`changequote`/`changecom`, `divert`/`undivert`/`divnum`, `eval`/
     `incr`/`decr`, `len`/`index`/`substr`/`translit`, `include`/`sinclude`,
     `syscmd`/`sysval`, `maketemp`, `errprint`, `m4exit`, `m4wrap`, `-D`/`-U`.

3. **Add `/bin/butils` (`POSIX-UT-04`, `user/posix_base_utils/`) for remaining Base utilities**:
   - Text, formatting, and binary/conversion utilities (`bu_text.c`, `bu_fmt.c`):
     `comm`, `join`, `paste`, `fold`, `split`, `expand`, `unexpand`, `pr`,
     `tsort`, `patch`, `cksum` (IEEE POSIX CRC-32), `od`, `dd`, `iconv`,
     `printf`, `expr`, `date`, `test`, `[`.
   - System, filesystem, terminal, locale, and spool/mail utilities
     (`bu_sys.c`): `chown`, `chgrp`, `uname`, `tty`, `stty`, `nohup`, `nice`,
     `renice`, `timeout`, `kill`, `df`, `du`, `getconf`, `realpath`,
     `readlink`, `file`, `locale`, `localedef`, `logname`, `logger`, `mkfifo`,
     `pathchk`, `tabs`, `tput`, `time`, `who`, `newgrp`, `lp`, `mailx`.
   - Add missing `<sys/stat.h>` `S_IFBLK` / `S_ISBLK` definitions alongside
     existing file-type predicates.
   - All new utilities compile strictly against `include/posix/` with zero
     project-private headers and stay within the 31-page static ELF budget
     (`/bin/lutils`: 22 pages, `/bin/butils`: 30 pages).

4. **Dedicated native and RISC-V64 QEMU verification and honest ADR-0081 tracking**:
   - Add host ASan/UBSan CTest targets `posix_lang_utils_test`
     (`posix-lang-utils`) and `posix_base_utils_test` (`posix-base-utils`),
     and expand `posix_shell_test` (`posix-shell`) to test all new `/bin/sh`
     builtins and alias expansion under ASan/UBSan.
   - Add RISC-V64 QEMU workflows `test-qemu-posix-lang-utils` (`/bin/lutils` +
     `/sbin/lutilstest`, 22/31 pages) and `test-qemu-posix-base-utils`
     (`/bin/butils` + `/sbin/butilstest`, 30/31 pages), verifying exact
     transcripts and `resources=baseline`.
   - Replace the broad `NYI-07` entry in
     `docs/conformance/posix-2024-capability-matrix.json` with a narrowly
     scoped `NYI-07b` row tracking the remaining server-backed system calls
     needed for full non-stub `df` (`<sys/statvfs.h>` over VFS/RAMFS/MFS) and
     `nice`/`renice` (PM/SCHED `SET_NICE` + `nice`/`getpriority`/`setpriority`),
     honestly retaining `conformance_scope: "posix_2024_subprofile_baseline"`
     and `SOM-28: "subprofile_verified"` per ADR-0081 until `NYI-07b` closes.

## Consequences

- All mandatory POSIX.1-2024 Base shell builtins and userland utilities exist
  in pure standard POSIX C17 suites (`/bin/sh`, `/bin/putils`, `/bin/xutils`,
  `/bin/lutils`, `/bin/butils`) plus `/bin/ps`, verified by host ASan/UBSan
  tests and RISC-V64 QEMU end-to-end workflows.
- `NYI-07b` isolates the final server/libc dependency (`statvfs` + scheduling
  priority) required before promoting `conformance_scope` to
  `"posix_2024_complete"` and `SOM-28` to `"complete"`.
