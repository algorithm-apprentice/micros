# ADR-0188: Versioned POSIX.1-2024 Capability Matrix, Subprofile Baseline, and Unchanged Workload Gate (SOM-28)

- Status: Accepted
- Date: 2026-12-09
- Milestone: Milestone 11 (POSIX Conformance Infrastructure and Subprofile Baseline, `SOM-28`)
- Related:
  - [ADR-0080](0080-minix-structural-and-algorithmic-baseline.md)
  - [ADR-0081](0081-complete-posix-compatible-system-goal.md)
  - [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md)
  - [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)
  - [ADR-0186](0186-complete-posix-shell-and-31-page-application-images.md)
  - [ADR-0187](0187-specialized-posix-utilities-xutils.md)
  - [Staged-omission manifest](../research/posix-staged-omission-manifest.md) (`SOM-01`..`SOM-28`)

## Context

With `SOM-01` through `SOM-27` completed across Milestones 7-10, `micros`
delivers the microkernel, dynamic control-plane services (`DS`, `SCHED`, `RS`,
`IRQ`), persistent `BLK`/`MFS` storage, Milestone 9 POSIX System Interfaces
(`fork`/`_Fork` COW, `exec`, signals, job control, credentials, clocks and CPU
timers, descriptors/locks/symlinks/`poll`/`select`, termios/PTYs,
`mmap`/`shm_open`, semaphores/mqueues, `<pthread.h>`, `AF_UNIX`/`AF_INET`
sockets, `ptrace`/`rusage`/ELF64 core dumps, production shutdown/reboot, load
accounting and system inspection), the pure-POSIX shell (`user/posix_sh/`),
core (`user/posix_utils/`) and specialized (`user/posix_ext_utils/`) POSIX
utilities suites, and `/bin/ps`.

[ADR-0081](0081-complete-posix-compatible-system-goal.md) requires replacing
prose status claims with a versioned, machine-audited POSIX.1-2024
(`IEEE Std 1003.1-2024` / Base Specifications Issue 8) capability matrix that:

1. links every verified capability row to real headers, symbols, implementation
   paths, Accepted ADRs, native tests, and RISC-V64 QEMU workflows;
2. explicitly marks every unimplemented mandatory Base interface or bounded
   limit as `not_yet_implemented` (never disguising mandatory Base gaps as
   optional or conditionally inapplicable);
3. explicitly distinguishes verified subprofile conformance from full ADR-0081
   complete-POSIX exit, which remains gated on closing every remaining
   `not_yet_implemented` mandatory Base row; and
4. proves representative unchanged standard POSIX C17 applications (zero
   project-private includes, zero `#ifdef __micros__` branches) compile and
   execute identically on both host Linux and RISC-V64 `micros` under QEMU.

## Decision

### 1. Explicit POSIX.1-2024 Feature-Test Macros, `sysconf()` Queries, and Missing Core Symbols

Extend `include/posix/` and `lib/posix/` with:

- Standard POSIX.1-2024 feature-test macros in `include/posix/unistd.h` and
  matching `sysconf(_SC_*)` handlers in `lib/posix/posix_sysconf.c`:
  - 23 positive profile macros (`_POSIX_VERSION = 202405L`,
    `_POSIX2_VERSION = 202405L`, `_POSIX_JOB_CONTROL = 1`,
    `_POSIX_SAVED_IDS = 1`, `_POSIX_THREADS = 202405L`,
    `_POSIX_THREAD_ATTR_STACKADDR = 202405L`,
    `_POSIX_THREAD_ATTR_STACKSIZE = 202405L`,
    `_POSIX_THREAD_PROCESS_SHARED = 202405L`, `_POSIX_TIMERS = 202405L`,
    `_POSIX_MONOTONIC_CLOCK = 202405L`, `_POSIX_CLOCK_SELECTION = 202405L`,
    `_POSIX_TIMEOUTS = 202405L`, `_POSIX_MAPPED_FILES = 202405L`,
    `_POSIX_MEMORY_PROTECTION = 202405L`, `_POSIX_SHARED_MEMORY_OBJECTS = 202405L`,
    `_POSIX_SEMAPHORES = 202405L`, `_POSIX_MESSAGE_PASSING = 202405L`,
    `_POSIX_FSYNC = 202405L`, `_POSIX_BARRIERS = 202405L`,
    `_POSIX_SPIN_LOCKS = 202405L`, `_POSIX_READER_WRITER_LOCKS = 202405L`,
    `_POSIX_REGEXP = 1`, `_POSIX_SHELL = 1`), and
  - 12 explicit `(-1)` macros whose `sysconf(_SC_*)` queries return `-1`
    without modifying `errno` (`_POSIX_THREAD_SAFE_FUNCTIONS`, `_POSIX_CPUTIME`,
    `_POSIX_THREAD_CPUTIME`, `_POSIX_REALTIME_SIGNALS`,
    `_POSIX_ASYNCHRONOUS_IO`, `_POSIX_PRIORITIZED_IO`,
    `_POSIX_SYNCHRONIZED_IO`, `_POSIX_RAW_SOCKETS`, `_POSIX_IPV6`,
    `_POSIX_SPAWN`, `_POSIX_MEMLOCK`, `_POSIX_TYPED_MEMORY_OBJECTS`), while
    leaving `_XOPEN_UNIX` undefined and returning `-1` with `errno = EINVAL`
    for unknown `_SC_*` names.
- Missing Issue 8 symbols closing gaps in the verified option groups:
  - `S_TYPEISMQ(buf)`, `S_TYPEISSEM(buf)`, and `S_TYPEISSHM(buf)` in
    `include/posix/sys/stat.h`;
  - `pthread_rwlock_clockrdlock()` and `pthread_rwlock_clockwrlock()` in
    `include/posix/pthread.h` and `lib/posix/posix_pthread_sync.c`; and
  - async-signal-safe `_Fork()` in `include/posix/unistd.h` and
    `lib/posix/posix_unistd.c`.

Within the 21 positive option groups, 17 (`JOB`, `SAVED_IDS`, `TSA`, `TSS`,
`TSH`, `MON`, `CS`, `TMO`, `MF`, `MPR`, `SHM`, `SEM`, `FSC`, `BAR`, `SPI`,
`RWL`, `REGEXP`) are symbol-complete in the subprofile, while 4 (`THR`, `TMR`,
`MSG`, `SHELL`) carry explicitly enumerated `subprofile_gaps` (`sigwait` and
robust mutexes for `THR`, `SIGEV_THREAD` for `TMR`/`MSG`, and libc `system()`/
`popen()`/`pclose()` for `SHELL`) recorded directly in the capability matrix.

### 2. Machine-Auditable Versioned Capability Matrix (`docs/conformance/`)

Commit the canonical machine-readable capability matrix and synchronized
pure-ASCII Markdown report:

- `docs/conformance/posix-2024-capability-matrix.json` (schema version `1.0`,
  `conformance_scope: "posix_2024_subprofile_baseline"`)
- `docs/conformance/posix-2024-capability-matrix.md` (rendered deterministically
  from the JSON source)
- `tools/check_posix_conformance.py` and
  `tests/host/test_check_posix_conformance.py` (wired into both `--tier fast`
  and `tools/validation_plan.py` `HOST_UNIT_ONLY_INPUTS`): programmatically
  verify on every run that:
  - every cited ADR exists in `docs/adr/README.md` with status `Accepted`;
  - every `.h` file under `include/posix/` is covered by at least one
    `system_interfaces` row and declares every claimed symbol/macro;
  - every `_POSIX_*`/`_POSIX2_*` feature-test macro in `include/posix/unistd.h`
    (excluding `_POSIX_VDISABLE`) is accounted for in `profile` with exact
    compile-time values, matching `sysconf(_SC_*)` return values, no `errno`
    mutation on known `_SC_*` queries, and `errno = EINVAL` on `default`;
  - every evidence list (`adrs`, `headers`, `required_symbols`,
    `implementations`, `native_tests`, `qemu_workflows`, `applets`) is
    non-empty and resolves to live files, CTests in `CMakeLists.txt`, and QEMU
    workflows in `CMakePresets.json` and `tools/validation_plan.py`;
  - zero project-private `#include` paths or `__micros__` target guards appear
    in any listed pure-POSIX target (`user/posix_sh/`, `user/posix_utils/`,
    `user/posix_ext_utils/`, and the pure-POSIX QEMU probes/workloads);
  - the **ADR-0081 honesty invariant** holds: neither `conformance_scope` nor
    `SOM-28` may claim `"posix_2024_complete"` / `"complete"` while any
    `not_yet_implemented` mandatory Base row or `subprofile` option gap exists;
    and
  - `docs/conformance/posix-2024-capability-matrix.md` matches the rendered
    JSON output byte-for-byte.

### 3. Honest Conformance Boundary Under ADR-0081

Per [ADR-0081](0081-complete-posix-compatible-system-goal.md), the matrix
strictly separates five non-verified classifications without mislabeling
mandatory Base items as optional:

- **`not_yet_implemented` (mandatory IEEE Std 1003.1-2024 Base surfaces
  remaining before complete ADR-0081 exit, `NYI-01`..`NYI-08`)**: `<aio.h>`,
  realtime signals (`sigqueue`/`sigtimedwait`/`sigwaitinfo`/`SIGRTMIN..MAX`),
  remaining Base thread/signal/timer/shell-libc gaps (`sigpending`, `sigwait`,
  `SIGEV_THREAD`, robust mutexes, `system`, `popen`/`pclose`), broken-down
  calendar time (`struct tm`/`gmtime_r`/`localtime_r`/`mktime`/`strftime`/
  `tzset`) and stdio stream locking (`flockfile`/`getc_unlocked`/`rand_r`/
  `getlogin_r`), floating-point math/environment (`<math.h>`, `<fenv.h>`,
  `%f`/`%e`/`%g`), `<dlfcn.h>`/`<iconv.h>`/`<wchar.h>`/`<wctype.h>`, remaining
  mandatory Base utilities beyond `/bin/sh`, `/bin/putils`, `/bin/xutils`, and
  `/bin/ps` (`ed`, `bc`, `m4`, `lp`, `mailx`, `dd`, `od`, `expr`, `printf`,
  `date`, `chown`, `chgrp`, `uname`, `tty`, `stty`, `nohup`, `nice`, `df`,
  `du`, `comm`, `join`, `paste`, `fold`, `split`, `expand`, `unexpand`,
  `cksum`, `getconf`, `patch`, `realpath`, `readlink`, `file`, `pr`, `tsort`,
  `locale`, `logger`, `mkfifo`, `pathchk`, etc.), and bounded educational limits
  below POSIX minimums (`OPEN_MAX=16`, `_SC_CHILD_MAX=16`, `SEM_NSEMS_MAX=8`,
  `PTHREAD_KEYS_MAX=32`, `PTHREAD_THREADS_MAX=16`).
- **`unclaimed_optional` (`OPT-01`..`OPT-05`)**: genuinely optional Option
  Groups (`PIO`, `SIO`, `SPN`, `ML`, `TYM`, `IP6`, `RS`, `CPT`, `TCT`, and
  `SD`/`CD`/`UP`/`BE` utilities `c17`/`make`/`lex`/`yacc`/`vi`/`uucp`).
- **`unclaimed_xsi` (`XSI-01`)**: X/Open System Interfaces (`_XOPEN_UNIX`
  undefined).
- **`conditionally_inapplicable` (`COND-01`..`COND-02`)**: strictly limited to
  normative ISO C17 / IEEE Std 1003.1-2024 optional conditions
  (`__STDC_NO_COMPLEX__` for `<complex.h>` and ISO C Annex F
  `__STDC_IEC_559__`).
- **`future_platform_extension` (`FUT-01`)**: external VirtIO/physical NIC
  driver beyond loopback and multi-hart SMP / 1:1 kernel threads (permanent
  non-prerequisites per ADR-0081).

### 4. Dual-Target Unchanged Representative Workload (`posix-conformance-workload` & `test-qemu-posix-conformance`)

Add a representative, unchanged standard POSIX C17 multi-subsystem application
`tests/qemu/posix_conformance_workload.c` (zero project-private includes, zero
`#ifdef __micros__` branches) that compiles and passes identically on **both**:

1. host Linux under ASan/UBSan (`posix-conformance-workload` CTest), and
2. RISC-V64 `micros` under QEMU (`test-qemu-posix-conformance`, verifying
   exact `resources=baseline`).

The workload exercises:

1. **Multithreaded loopback TCP + pipe service**: `<pthread.h>` server/client
   exchanging framed FNV-1a checksummed messages over `AF_INET` loopback TCP
   (`socket`/`bind`/`listen`/`accept`/`connect`/`poll`) with mutex/condvar
   coordination, `SIGPIPE`/`EPIPE` isolation with disposition save/restore, and
   `pthread_rwlock_clockrdlock`/`pthread_rwlock_clockwrlock` when
   `_POSIX_VERSION >= 202405L`.
2. **Multiprocess COW worker pool with shared memory, named semaphores, and
   advisory record locks**: `fork()` and `_Fork()` workers coordinating through
   `shm_open()` + `MAP_SHARED` `mmap()`, named `<semaphore.h>`, `fcntl(F_SETLKW)`
   cross-process byte-range locks with full 50-byte record content verification,
   `S_TYPEISSHM`/`S_TYPEISSEM`/`S_TYPEISMQ`, `waitpid()`, and
   `getrusage(RUSAGE_CHILDREN)` field validation.
3. **POSIX profile, IPC, regex/glob, and timer runtime check**: `<mqueue.h>`
   priority message queue round-trip, `<regex.h>` ERE capture + `<fnmatch.h>`
   matching, `<time.h>` `clock_gettime`/`nanosleep` with `EINTR` remainder
   retry, and compile-time `_POSIX_*` vs runtime `sysconf(_SC_*)` consistency
   across all 35 profile macros.

## Consequences

- Establishes Milestone 11's machine-audited POSIX.1-2024 capability matrix,
  verified subprofile baseline (`SOM-28: subprofile_verified`), and unchanged
  dual-target workload gate without making an unsupported complete-POSIX claim
  under [ADR-0081](0081-complete-posix-compatible-system-goal.md).
- Any future removal or regression of a claimed header symbol, profile macro,
  CTest, QEMU workflow, pure-POSIX boundary, or Markdown sync fails
  `test_check_posix_conformance.py` automatically, and full ADR-0081 completion
  cannot be declared until `NYI-01`..`NYI-08` and all option `subprofile_gaps`
  are resolved.
- Zero changes to kernel, VM, PM, VFS, TTY, RAMFS, or MFS ABI boundaries.
