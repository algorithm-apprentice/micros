# ADR-0217: Complete X/Open System Interfaces (`_XOPEN_UNIX`) Closure (`XSI-01`)

- Status: Accepted
- Date: 2026-12-11
- Deciders: micros architecture
- Tags: posix, xsi, xopen, ndbm, search, fmtmsg, libgen, crypt, strptime, bessel

## Context

`micros` achieved complete mandatory IEEE Std 1003.1-2024 Base conformance
(`ADR-0203`), optional system option groups (`CPT`, `TCT`, `SIO`, `ML`, `MLR`,
`SPN`; `ADR-0211`), core XSI interfaces (SysV IPC `<sys/ipc.h>`, `<sys/shm.h>`,
`<sys/sem.h>`, `<sys/msg.h>`, `<ftw.h>`, `<syslog.h>`, `<utmpx.h>`;
`ADR-0212`), and the complete self-hosting POSIX Software Development (`SD`)
and C-Language Development (`CD`) toolchain (`make`, `vi`, `ex`, `c17`, `lex`,
`yacc`; `ADR-0213`..`ADR-0216`).

The capability matrix (`docs/conformance/posix-2024-capability-matrix.json`)
retained a single unclaimed XSI entry (`XSI-01`) and `xopen_unix_claimed:
false` because the remaining IEEE Std 1003.1-2024 Issue 8 XSI headers and
library interfaces were not yet implemented: `<ndbm.h>`, `<search.h>`,
`<fmtmsg.h>`, `<libgen.h>`, `crypt()`, `swab()`, `lockf()`, `gethostid()`,
`drand48()`/`random()`/`a64l()`/`l64a()`, `strptime()`/`getdate()`, Bessel
functions (`j0`/`j1`/`jn`/`y0`/`y1`/`yn`), `ffsl()`/`ffsll()`, and the
`_XOPEN_VERSION`/`_XOPEN_UNIX`/`_XOPEN_CRYPT` feature macros and `sysconf()`
queries.

## Decision

Implement the complete remaining IEEE Std 1003.1-2024 Issue 8 XSI surface in
user-space `lib/posix/` with zero kernel ABI changes, promote `micros` to claim
`_XOPEN_UNIX = 1`, `_XOPEN_VERSION = 800`, and `_XOPEN_CRYPT = 1`, and close
`XSI-01`:

1. **Public XSI Headers (`include/posix/`)**:
   - `include/posix/ndbm.h`: `datum`, `DBM`, `DBM_INSERT`, `DBM_REPLACE`,
     `dbm_open`, `dbm_close`, `dbm_fetch`, `dbm_store`, `dbm_delete`,
     `dbm_firstkey`, `dbm_nextkey`, `dbm_error`, `dbm_clearerr`.
   - `include/posix/search.h`: `ENTRY`, `ACTION` (`FIND`, `ENTER`), `VISIT`
     (`preorder`, `postorder`, `endorder`, `leaf`), `hcreate`, `hdestroy`,
     `hsearch`, `tsearch`, `tfind`, `tdelete`, `twalk`, `lsearch`, `lfind`,
     `insque`, `remque`.
   - `include/posix/fmtmsg.h`: `MM_HARD`, `MM_SOFT`, `MM_FIRM`, `MM_APPL`,
     `MM_UTIL`, `MM_OPSYS`, `MM_RECOVER`, `MM_NRECOV`, `MM_PRINT`,
     `MM_CONSOLE`, `MM_HALT`, `MM_ERROR`, `MM_WARNING`, `MM_INFO`, `MM_NOSEV`,
     `MM_NULLLBL`, `MM_NULLSEV`, `MM_NULLMC`, `MM_NULLTXT`, `MM_NULLACT`,
     `MM_NULLTAG`, `MM_OK`, `MM_NOTOK`, `MM_NOMSG`, `MM_NOCON`, `fmtmsg`.
   - `include/posix/libgen.h`: `basename`, `dirname`.
   - Extend existing headers:
     - `include/posix/unistd.h`: `_XOPEN_VERSION` (`800`), `_XOPEN_UNIX` (`1`),
       `_XOPEN_CRYPT` (`1`), `_XOPEN_SHM` (`1`), `_SC_XOPEN_VERSION`,
       `_SC_XOPEN_UNIX`, `_SC_XOPEN_CRYPT`, `_SC_XOPEN_SHM`, `F_ULOCK`,
       `F_LOCK`, `F_TLOCK`, `F_TEST`, `lockf`, `swab`, `crypt`, `gethostid`,
       `setpgrp`.
     - `include/posix/stdlib.h`: `drand48`, `erand48`, `lrand48`, `nrand48`,
       `mrand48`, `jrand48`, `srand48`, `seed48`, `lcong48`, `random`,
       `srandom`, `initstate`, `setstate`, `a64l`, `l64a`.
     - `include/posix/time.h`: `strptime`, `getdate`, `getdate_err`.
     - `include/posix/math.h`: `j0`, `j1`, `jn`, `y0`, `y1`, `yn`.
     - `include/posix/strings.h`: `ffsl`, `ffsll`.

2. **Portable Host-Testable Cores and Target Wrappers (`lib/posix/`)**:
   - `lib/posix/posix_ndbm_core.{h,c}` + `lib/posix/posix_ndbm.c`:
     Self-contained binary key-value database engine persisted across
     `<file>.dir` (header/metadata) and `<file>.pag` (variable-length record
     store with magic/checksum/bounds validation and compaction on update),
     backed by POSIX file I/O on VFS/MFS.
   - `lib/posix/posix_xsi_ext_core.{h,c}` + `lib/posix/posix_xsi_ext.c`:
     - `<search.h>`: open-addressing hash table (`hcreate`/`hsearch`/
       `hdestroy`), binary search tree (`tsearch`/`tfind`/`tdelete`/`twalk`),
       linear search (`lsearch`/`lfind`), and doubly-linked queue
       (`insque`/`remque`).
     - `<fmtmsg.h>`: `fmtmsg()` honoring `MSGVERB` component selection,
       `SEV_LEVEL` custom severity definitions, and `MM_PRINT`/`MM_CONSOLE`.
     - `<libgen.h>`: in-place POSIX `basename()` and `dirname()`.
     - `<stdlib.h>` XSI: exact IEEE Std 1003.1-2024 48-bit LCG (`*rand48`),
       nonlinear additive-feedback `random()`/`initstate()`/`setstate()`, and
       radix-64 `a64l()`/`l64a()`.
     - `<unistd.h>` XSI: self-contained SHA-256 salted `crypt()` supporting
       both 2-character POSIX salts (13-char `[./0-9A-Za-z]` output preserving
       the 2-char salt prefix) and `$5$salt$` SHA-256 salts; `swab()`,
       `lockf()` layered on `fcntl(F_SETLK/F_SETLKW/F_GETLK)`, `gethostid()`,
       and `setpgrp()`.
     - `<time.h>` XSI: `strptime()` covering all POSIX.1-2024 conversion
       specifiers and `getdate()`/`getdate_err` over `DATEMSK` template files.
     - `<math.h>` XSI: double-precision Bessel functions `j0`, `j1`, `jn`,
       `y0`, `y1`, `yn` (power series + Hankel asymptotic expansions + upward/
       Miller downward recurrence).
     - `<strings.h>` Issue 8: `ffsl()` and `ffsll()`.
   - `lib/posix/posix_sysconf.c`: handle `_SC_XOPEN_VERSION` (`800`),
     `_SC_XOPEN_UNIX` (`1`), and `_SC_XOPEN_CRYPT` (`1`).

3. **Conformance Matrix and Verification**:
   - Promote `profile.xopen_unix_claimed` to `true`, add `_XOPEN_VERSION`,
     `_XOPEN_UNIX`, `_XOPEN_CRYPT`, and `_XOPEN_SHM` to
     `profile.claimed_macros`, register option groups `XSI`, `XSI_CRYPT`, and
     `XSI_SHM`, add `POSIX-SI-27`, and remove `XSI-01` from
     `unclaimed_and_conditional`.
   - Strengthen `tools/check_posix_conformance.py` to verify `_XOPEN_UNIX`
     symmetrically when `xopen_unix_claimed` is `true` and handle
     `_XOPEN_VERSION` alongside `_POSIX_VERSION` / `_POSIX2_VERSION`.
   - Verify all portable cores under host ASan/UBSan in `posix-xsi`
     (`tests/host/posix_xsi_test.c`), verify cross-platform XSI interfaces on
     both host Linux and RISC-V64 QEMU in `posix-conformance-workload` /
     `test-qemu-posix-conformance`, and verify persistent MFS `<ndbm.h>`
     databases and `crypt()` across a cold reboot on 4-hart QEMU `virt` in
     `test-qemu-os-full` (`tests/qemu/os_full_probe.c`).

## Consequences

- `micros` now claims and verifies full IEEE Std 1003.1-2024 Base + XSI
  (`_XOPEN_UNIX = 1`, `_XOPEN_VERSION = 800`, `_XOPEN_CRYPT = 1`) conformance.
- Zero unclaimed XSI rows remain in the capability matrix (`XSI-01` closed).
- Zero kernel or server ABI changes are required.
