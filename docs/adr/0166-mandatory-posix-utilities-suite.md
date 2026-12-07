# ADR-0166: Mandatory POSIX Utilities and Text-Processing Suite

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 10 (POSIX Shell and Utilities, Slice 2, `SOM-19`)
- Related:
  [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [ADR-0159](0159-vfs-namespace-mutations-and-named-fifos.md),
  [ADR-0162](0162-posix-credentials-permissions-and-access-control.md),
  [ADR-0163](0163-posix-clocks-sleeps-and-interval-timers.md),
  [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md),
  [ADR-0165](0165-posix-shell-language-and-job-control.md)

## Context

Milestone 10 Slice 1 ([ADR-0165](0165-posix-shell-language-and-job-control.md))
delivered a pure standard POSIX C shell (`user/posix_sh/`) built strictly
against `include/posix/` and `lib/posix/`. However, the userland utility set
still contains only the four v0.1 bounded commands (`echo`, `cat`, `ls`, `ps`),
lacking mandatory POSIX filesystem, text-processing, and system utilities
(`SOM-19`).

Because each standalone freestanding POSIX ELF links `lib/posix/` (~28 KiB),
packaging 20+ separate ELF binaries would exceed the 64-block (256 KiB) RAMFS
seed budget while duplicating identical libc code across every binary.

## Decision

### 1. Independently Authored Pure Standard POSIX C Multi-Call Suite (`user/posix_utils/`)

Implement a cohesive, independently authored multi-call POSIX utilities suite
(`putils`) under `user/posix_utils/` with **zero `micros/*.h` includes**,
compiled strictly against `include/posix/` and `lib/posix/` via
`micros_add_posix_application()` within the unchanged 15-page application ELF
policy (`MICROS_APPLICATION_IMAGE_PAGE_MAX = 15`):

- **Dispatch**: `pu_main.c` dispatches on the basename of `argv[0]` (supporting
  standard POSIX hard-linked paths such as `/bin/rm`, `/bin/grep`, `/bin/wc`)
  and also supports direct invocation as `putils <utility> [args...]`.
- **Portable host-tested algorithms (`pu_core.h`, `pu_algo.c`)**:
  - POSIX Basic Regular Expression matcher (`pu_bre_match`: `^`, `$`, `.`, `*`,
    `[...]`/`[^...]` ranges, `\x`, case-insensitive `-i`).
  - `chmod` octal and symbolic mode parser (`pu_parse_mode`: `[ugoa]*[+-=][rwx]+`).
  - `basename` / `dirname` path transformers (`pu_basename`, `pu_dirname`).
  - `tr` character-set expander (`pu_expand_tr_set`: `a-z` ranges, `\n`, `\t`,
    `\r`, `\\`).
  - `cut` range-list parser and line extractor (`pu_parse_cut_ranges`).
  - `ls` mode formatter (`pu_format_ls_mode`) and `sort` line comparator
    (`pu_compare_lines`: lexical, numeric `-n`, fold-case `-f`, reverse `-r`).
- **Filesystem utilities (`pu_fs.c`)**:
  `mkdir` (`-p`, `-m`), `rmdir` (`-p`), `rm` (`-f`, `-r`/`-R`), `cp` (`-r`/`-R`,
  `-p`), `mv` (`-f`), `ln` (`-f`), `touch` (`-c`), `chmod` (octal + symbolic),
  `ls` (`-a`, `-l`, `-1`, `-d`), `cat` (`-u`).
- **Text-processing utilities (`pu_text.c`)**:
  `wc` (`-l`, `-w`, `-c`), `head` (`-n`, `-N`), `tail` (`-n`, `-n +N`, `-n -N`),
  `grep` (`-i`, `-v`, `-n`, `-c`, `-q`, `-F`, `-l`, `-e`), `sort` (`-r`, `-n`,
  `-u`, `-f`), `uniq` (`-c`, `-d`, `-u`, `-i`), `cut` (`-d`, `-f`, `-c`, `-b`,
  `-s`), `tr` (`-d`, `-s`), `tee` (`-a`, `-i`), `cmp` (`-s`).
- **Path, identity, and process utilities (`pu_sys.c`)**:
  `basename`, `dirname`, `id` (`-u`, `-g`, `-r`), `env` (`-i`, `NAME=VAL`),
  `sleep` (integer and fractional seconds via `nanosleep`), `echo` (`-n`),
  `pwd`, `true`, `false`.

### 2. Provenance Policy

All utilities under `user/posix_utils/` are independently authored in clean
C17 against the repository's public POSIX headers (`include/posix/`), matching
the repository's provenance exclusion in the
[staged-omission manifest](../research/posix-staged-omission-manifest.md) (no
copied MINIX or NetBSD source text).

### 3. Build and Verification Integration

- Keep all existing v0.1 and Milestone 9-10 Slice 1 presets untouched.
- Add `MICROS_BUILD_POSIX_UTILS_TEST` (`riscv64-posix-utils-test` /
  `test-qemu-posix-utils`), which seeds `/sbin/init`, `/bin/sh`
  (`user/posix_sh/`), and `/bin/putils` (`user/posix_utils/`) in place of the
  four standalone v0.1 binaries (`echo`, `cat`, `ls`, `ps`) so both the POSIX
  shell and the full utility suite (plus runtime copy space) fit comfortably
  inside the 64-block RAMFS seed.
- Verify portable algorithms under host ASan/UBSan (`posix-utils` CTest,
  including randomized BRE/sort/tr/cut/chmod stress testing with replayable
  seed) and verify real multi-utility shell pipelines, `argv[0]` basename
  dispatch (via `/etc/w/wc` copied with `cp -p` on RAMFS; hard-linked via `ln`
  on MFS), filesystem mutations, text processing, and recursive `rm -rf`
  teardown on RISC-V64 QEMU `virt` with exact `resources=baseline` equality.

## Consequences

- `micros` gains 29 independently authored POSIX utilities running unchanged
  over `include/posix/` and `lib/posix/` alongside the POSIX shell, with zero
  kernel, server, or ELF policy relaxations.
- Remaining specialized POSIX utilities (`sed`, `awk`, `find`, `xargs`, `diff`,
  `patch`, `tar`/`pax`) and deferred system interfaces (`pthread_*`, `termios`,
  sockets, locale/regex/`pwd`/`grp`) remain tracked in `SOM-19` and `SOM-08`..`SOM-28`.
