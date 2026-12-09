# ADR-0194: POSIX.1-2024 Calendar Broken-Down Time, Stdio Stream Locking, and Thread-Safe Functions

- Status: Accepted
- Date: 2026-12-09
- Related: ADR-0081, ADR-0163, ADR-0164, ADR-0177, ADR-0188, ADR-0193

## Context

After closing `NYI-08` (ADR-0193), mandatory POSIX.1-2024 Base item `NYI-04`
remained open for two related surfaces:

1. **Calendar broken-down time (`<time.h>`)**: `micros` implemented POSIX
   clocks, sleeps, and timers (`clock_gettime`, `nanosleep`, `timer_*`,
   `time`), but lacked `struct tm`, `tzset`, `tzname`/`timezone`/`daylight`,
   `gmtime`/`gmtime_r`, `localtime`/`localtime_r`, `mktime`/`timegm`,
   `strftime`, `asctime`/`asctime_r`, `ctime`/`ctime_r`, `difftime`, and
   `clock`.
2. **Thread-safe functions (`_POSIX_THREAD_SAFE_FUNCTIONS`, `TSF`)**:
   reentrant database, string, and terminal helpers (`getpwnam_r`,
   `getpwuid_r`, `getgrnam_r`, `getgrgid_r`, `strerror_r`, `strtok_r`,
   `ttyname_r`, `ptsname_r`) were already verified, but `<stdio.h>` stream
   locking (`flockfile`, `ftrylockfile`, `funlockfile`, `getc_unlocked`,
   `getchar_unlocked`, `putc_unlocked`, `putchar_unlocked`), `rand_r`, and
   `getlogin`/`getlogin_r` were still missing, keeping
   `_POSIX_THREAD_SAFE_FUNCTIONS` and `_SC_THREAD_SAFE_FUNCTIONS` at `-1`.

## Decision

1. **Portable calendar time and POSIX `TZ` engine (`lib/posix/posix_time_core.{h,c}`)**:
   - Implement exact 64-bit O(1) civil-calendar conversion (supporting negative
     pre-1970 timestamps, leap/non-leap centuries, post-Y2038 dates, and
     `EOVERFLOW` detection when `tm_year` exceeds `int`).
   - Implement a zero-allocation POSIX.1-2024 `TZ` parser supporting
     `std offset[dst[offset][,start[/time],end[/time]]]`, angle-bracket quoted
     zone names, `hh[:mm[:ss]]` offsets (positive west of UTC per POSIX), `Jn`,
     `n`, and `Mm.w.d` transition rules, signed `/[+-]hh[:mm[:ss]]` transition
     times, and both northern- and southern-hemisphere DST intervals.
   - Export `struct tm` (including POSIX.1-2024 `tm_gmtoff` and `tm_zone`),
     `CLOCKS_PER_SEC`, `tzname`, `timezone`, `daylight`, `tzset`, `gmtime`,
     `gmtime_r`, `localtime`, `localtime_r`, `mktime`, `timegm`, `strftime`
     (all C/POSIX conversion specifiers including `%G`/`%g`/`%V` ISO-8601 week
     numbers, `%s`, `%z`, `%Z`, and `%E`/`%O` modifiers), `asctime`,
     `asctime_r`, `ctime`, `ctime_r`, `difftime`, and `clock` from
     `include/posix/time.h` and `lib/posix/posix_time.c`.
   - Export `_POSIX_TZNAME_MAX = 6`, `TZNAME_MAX = 31`, and `_SC_TZNAME_MAX`
     in `include/posix/limits.h`, `include/posix/unistd.h`, and
     `lib/posix/posix_sysconf.c`.

2. **Cooperative recursive `<stdio.h>` stream locking without single-threaded link bloat**:
   - Add per-stream recursive ownership (`lock_owner`, `lock_count`) to
     `struct __micros_file` and a table lock for `sio_streams[]` slot
     allocation/deallocation in `lib/posix/posix_stdio.c`.
   - Derive thread ownership through `micros_posix_pthread_hooks->thread_key_hook`
     and block contended acquirers via `micros_posix_pthread_hooks->wait_step_hook`
     so single-threaded utilities avoid linking `posix_pthread.c` while
     multithreaded programs get full cooperative mutual exclusion.
   - Register `micros_posix_stdio_atfork_child_hook` so `fork()`/`_Fork()`
     releases stream locks owned by dead threads in the child while preserving
     locks held by the calling thread.
   - Export `flockfile`, `ftrylockfile`, `funlockfile`, `getc_unlocked`,
     `getchar_unlocked`, `putc_unlocked`, and `putchar_unlocked` from
     `include/posix/stdio.h`, and wrap standard `FILE *` operations with
     recursive stream locks.

3. **Complete `_POSIX_THREAD_SAFE_FUNCTIONS = 202405L` (`TSF`)**:
   - Implement `rand_r(unsigned int *seed)` in `include/posix/stdlib.h` and
     `lib/posix/posix_libc_symbols.c`.
   - Implement `getlogin()` and `getlogin_r(char *name, size_t namesize)` in
     `include/posix/unistd.h` and `lib/posix/posix_pwdgrp.c` backed by
     `getpwuid_r(getuid(), ...)` with `LOGNAME` fallback and `ERANGE`
     validation.
   - Promote `_POSIX_THREAD_SAFE_FUNCTIONS` to `202405L` in
     `include/posix/unistd.h`, return `_POSIX_THREAD_SAFE_FUNCTIONS` from
     `sysconf(_SC_THREAD_SAFE_FUNCTIONS)`, claim option group `TSF` as
     `complete`, and remove `NYI-04` from
     `docs/conformance/posix-2024-capability-matrix.json`.

4. **Verification**:
   - Add native ASan/UBSan host unit test target `posix_time_test`
     (`posix-time`) exercising calendar edge cases, POSIX `TZ` rules, DST
     transitions, `mktime` normalization/gap/fold handling, `asctime`, and all
     `strftime` specifiers.
   - Extend `tests/qemu/posix_conformance_workload.c` (dual-target host and
     RISC-V64 QEMU) to verify calendar time, `TZ`/DST, `strftime`, recursive
     and cross-thread `flockfile`/`ftrylockfile`/`funlockfile`/`*_unlocked`,
     `rand_r`, `getlogin_r`, and `_POSIX_THREAD_SAFE_FUNCTIONS`.

## Consequences

- Closes mandatory Base item `NYI-04` and claims `TSF` as `complete`
  (`_POSIX_THREAD_SAFE_FUNCTIONS = 202405L`).
- Only two mandatory Base items remain (`NYI-06` and `NYI-07`).
