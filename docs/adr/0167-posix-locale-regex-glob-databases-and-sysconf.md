# ADR-0167: POSIX Locale, Regular Expressions, Glob/Fnmatch, System Databases, and Configuration Queries

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 10 (POSIX Shell and Utilities, Slice 3, `SOM-20`)
- Related:
  [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [ADR-0162](0162-posix-credentials-permissions-and-access-control.md),
  [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md),
  [ADR-0165](0165-posix-shell-language-and-job-control.md),
  [ADR-0166](0166-mandatory-posix-utilities-suite.md)

## Context

[ADR-0164](0164-public-posix-headers-and-freestanding-libc.md) established the
freestanding POSIX.1-2024 public header surface (`include/posix/`) and libc
(`lib/posix/`), while [ADR-0165](0165-posix-shell-language-and-job-control.md)
and [ADR-0166](0166-mandatory-posix-utilities-suite.md) delivered the pure
POSIX shell and 29 mandatory utilities. Several mandatory POSIX.1-2024
user-space library families tracked under `SOM-20` remain absent from
`include/posix/` and `lib/posix/`:

- POSIX locale queries (`<locale.h>`: `setlocale`, `localeconv`);
- System identification and configuration queries (`<sys/utsname.h>`: `uname`;
  `<unistd.h>`: `sysconf`, `pathconf`, `fpathconf`, `gethostname`);
- Pathname pattern matching (`<fnmatch.h>`: `fnmatch`; `<glob.h>`: `glob`,
  `globfree`);
- POSIX regular expressions (`<regex.h>`: `regcomp`, `regexec`, `regerror`,
  `regfree` for both Basic and Extended Regular Expressions with subexpression
  capture groups);
- User and group database queries (`<pwd.h>` and `<grp.h>`: `getpwnam`,
  `getpwuid`, `getpwnam_r`, `getpwuid_r`, `setpwent`/`getpwent`/`endpwent`,
  `getgrnam`, `getgrgid`, `getgrnam_r`, `getgrgid_r`,
  `setgrent`/`getgrent`/`endgrent`).

All of these families are independently authorable in pure C17 over the
existing freestanding `lib/posix/` runtime without any kernel, server, or
15-page application ELF policy changes.

## Decision

### 1. Public POSIX.1-2024 Headers (`include/posix/`)

Add seven freestanding public headers (zero `micros/*.h` leakage) and extend
`include/posix/unistd.h` and `include/posix/limits.h` with `_SC_*` / `_PC_*`
constants, limits (`LINE_MAX`, `LOGIN_NAME_MAX`, `HOST_NAME_MAX`, `RE_DUP_MAX`),
and declarations:

- `include/posix/locale.h`: `LC_ALL`, `LC_COLLATE`, `LC_CTYPE`, `LC_MONETARY`,
  `LC_NUMERIC`, `LC_TIME`, `LC_MESSAGES`, `struct lconv`, `setlocale`,
  `localeconv`.
- `include/posix/sys/utsname.h`: `struct utsname`, `uname`.
- `include/posix/fnmatch.h`: `FNM_NOMATCH`, `FNM_PATHNAME`, `FNM_PERIOD`,
  `FNM_NOESCAPE`, `fnmatch`.
- `include/posix/glob.h`: `glob_t`, `GLOB_APPEND`, `GLOB_DOOFFS`, `GLOB_ERR`,
  `GLOB_MARK`, `GLOB_NOCHECK`, `GLOB_NOESCAPE`, `GLOB_NOSORT`, `GLOB_ABORTED`,
  `GLOB_NOMATCH`, `GLOB_NOSPACE`, `glob`, `globfree`.
- `include/posix/regex.h`: `regex_t`, `regmatch_t`, `regoff_t`, `REG_EXTENDED`,
  `REG_ICASE`, `REG_NOSUB`, `REG_NEWLINE`, `REG_NOTBOL`, `REG_NOTEOL`, all
  standard `REG_*` error codes, `regcomp`, `regexec`, `regerror`, `regfree`.
- `include/posix/pwd.h` and `include/posix/grp.h`: `struct passwd`,
  `struct group`, and standard lookup, reentrant (`*_r`), and enumeration APIs.
- `include/posix/unistd.h`: `_SC_*`, `_PC_*`, `sysconf`, `pathconf`,
  `fpathconf`, `gethostname`.

### 2. Independently Authored Freestanding Implementations (`lib/posix/`)

Implement each family in its own cleanly separated translation unit under
`lib/posix/` so `-ffunction-sections -fdata-sections -Wl,--gc-sections`
incurs zero size impact on applications that do not link them:

- **`lib/posix/posix_locale.c`**: POSIX `"C"` / `"POSIX"` / `""` locale support
  with deterministic `struct lconv` values and `NULL` return on unsupported
  locale names.
- **`lib/posix/posix_sysconf.c`**: `uname` (`sysname="micros"`,
  `nodename="micros"`, `release="0.1.0"`, `version="micros 0.1.0"`,
  `machine="riscv64"`), `gethostname`, `sysconf` (reporting actual `micros`
  limits such as `_SC_PAGESIZE = 4096`, `_SC_OPEN_MAX`, `_SC_NGROUPS_MAX`,
  `_SC_CLK_TCK`, `_SC_VERSION = 202405L`, `_SC_NPROCESSORS_ONLN = 1`),
  `pathconf`, and `fpathconf` (validating path/descriptor existence before
  reporting filesystem limits).
- **`lib/posix/posix_fnmatch.c`**: Iterative non-exponential POSIX `fnmatch`
  supporting `*`, `?`, `\x`, `[...]` / `[!...]` / `[^...]` ranges, POSIX
  character classes (`[:alpha:]`, `[:digit:]`, `[:alnum:]`, `[:space:]`,
  `[:upper:]`, `[:lower:]`, `[:xdigit:]`, `[:punct:]`, `[:print:]`,
  `[:graph:]`, `[:cntrl:]`, `[:blank:]`), `FNM_PATHNAME`, `FNM_PERIOD`, and
  `FNM_NOESCAPE`.
- **`lib/posix/posix_glob.c`**: Multi-segment pathname expansion over
  `opendir`/`readdir`/`stat`/`lstat`/`fnmatch` supporting `GLOB_APPEND`,
  `GLOB_DOOFFS`, `GLOB_ERR`, `GLOB_MARK`, `GLOB_NOCHECK`, `GLOB_NOESCAPE`,
  `GLOB_NOSORT`, and explicit rollback on allocation failure (`GLOB_NOSPACE`).
- **`lib/posix/posix_regex.c`**: Bounded PikeVM / Thompson NFA compiler and
  executor supporting both POSIX BRE and ERE (`REG_EXTENDED`): anchors
  (`^`/`$`, including `REG_NEWLINE`, `REG_NOTBOL`, `REG_NOTEOL`), `.`,
  bracket expressions with POSIX character classes, quantifiers (`*`, `+`, `?`,
  `{m,n}` / `\{m,n\}`), alternation (`|`), capture groups (`(...)` / `\(...\)`,
  `re_nsub`, `regmatch_t` leftmost-longest full-match `pmatch[0]` with PikeVM
  leftmost-first subexpression captures `pmatch[1..]` within bounded instruction
  and capture budgets, iterative $O(1)$ C-stack compiler), `REG_ICASE`,
  `REG_NOSUB`, `regerror`, and clean `regfree`.
- **`lib/posix/posix_pwdgrp.c`**: Colon-delimited parser for `/etc/passwd` and
  `/etc/group` (supporting comma-separated `gr_mem` arrays, reentrant `*_r`
  with exact `ERANGE` handling, enumeration via `set/get/end{pw,gr}ent`, and
  built-in `root` UID/GID `0` fallback when `/etc/passwd` or `/etc/group` is
  absent).

### 3. Host Portability and Verification

- Expose pure portable core logic (`lib/posix/posix_sysdb_core.h` / compiled
  cleanly under host ASan+UBSan via `micros_posix_*` test-hook entry points
  where host libc defines colliding names) in a dedicated native CTest suite
  `posix-sysdb` (`tests/host/posix_sysdb_test.c`), including replayable-seed
  randomized stress testing of `fnmatch`, BRE/ERE `regcomp`/`regexec`, and
  `/etc/passwd` + `/etc/group` parsing.
- Add a pure standard POSIX C probe `tests/qemu/posix_sysdb_probe.c`
  (`/sbin/sysdbtest`, zero `micros/*.h` includes, 10 pages within the unchanged
  15-page application ELF policy) executed alongside `/sbin/posixtest` in
  `test-qemu-posix-libc` to verify every `SOM-20` public header and runtime
  interface on real RISC-V64 QEMU `virt` with exact `resources=baseline`.

## Consequences

- `SOM-20` mandatory POSIX.1-2024 interfaces (`<locale.h>`, `<sys/utsname.h>`,
  `<fnmatch.h>`, `<glob.h>`, `<regex.h>`, `<pwd.h>`, `<grp.h>`, `sysconf`,
  `pathconf`, `fpathconf`, `gethostname`) are available to any unchanged
  standard POSIX C application compiled against `include/posix/` and
  `lib/posix/`.
- Zero changes to kernel, VM, PM, VFS, TTY, RAMFS, MFS, v0.1 presets, or the
  15-page application ELF policy.
- Remaining deferred families (`SOM-08` threads, `SOM-13` termios/PTYs,
  `SOM-14` file-backed/shared `mmap` and `shm_open`, `SOM-15` semaphores/MQs,
  `SOM-16` sockets, BRE backreferences `\1`..`\9`, `FNM_IGNORECASE`,
  `locale_t`/`newlocale`/`uselocale`, and Milestone 11 `SOM-28` conformance
  matrix) proceed in subsequent slices.
