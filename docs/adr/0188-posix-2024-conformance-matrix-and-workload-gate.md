# ADR-0188: Versioned POSIX.1-2024 Conformance Matrix, Profile, and Unchanged Workload Gate (SOM-28)

- Status: Accepted
- Date: 2026-12-09
- Milestone: Milestone 11 (Complete POSIX Conformance, `SOM-28`)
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
`IRQ`), persistent `BLK`/`MFS` storage, full Milestone 9 POSIX System
Interfaces (`fork` COW, `exec`, signals, job control, credentials, clocks and
CPU timers, descriptors/locks/symlinks/`poll`/`select`, termios/PTYs,
`mmap`/`shm_open`, semaphores/mqueues, `<pthread.h>`, `AF_UNIX`/`AF_INET`
sockets, `ptrace`/`rusage`/ELF64 core dumps, production shutdown/reboot,
load accounting and system inspection), the complete POSIX.1-2024 shell
(`user/posix_sh/`), and both core (`user/posix_utils/`) and specialized
(`user/posix_ext_utils/`) POSIX utilities suites.

[ADR-0081](0081-complete-posix-compatible-system-goal.md) requires that
Milestone 11 (`SOM-28`) replace prose summaries with:

1. a versioned POSIX.1-2024 (`IEEE Std 1003.1-2024` / Base Specifications
   Issue 8) capability matrix linking every claimed capability row to real
   headers, implementation files, Accepted ADRs, native tests, and RISC-V64
   QEMU gates;
2. an explicit conformance profile naming claimed option groups and honestly
   marking unimplemented optional, XSI, or future extension surfaces without
   unsupported claims;
3. compile-time `<unistd.h>` `_POSIX_*` feature-test macros and runtime
   `sysconf(_SC_*)` queries matching the declared conformance profile; and
4. representative unchanged standard POSIX C17 applications (zero `micros/*.h`
   includes, zero `#ifdef __micros__` branches) that compile and execute
   identically on both host Linux and RISC-V64 `micros` under QEMU.

## Decision

### 1. Explicit POSIX.1-2024 Feature-Test Macros and `sysconf()` Queries

Extend `include/posix/unistd.h` and `lib/posix/posix_sysconf.c` with the
standard POSIX.1-2024 feature-test macros matching every completely implemented
option group (`_POSIX_VERSION = 202405L`, `_POSIX2_VERSION = 202405L`,
`_POSIX_JOB_CONTROL = 1`, `_POSIX_SAVED_IDS = 1`, `_POSIX_THREADS = 202405L`,
`_POSIX_THREAD_ATTR_STACKADDR = 202405L`,
`_POSIX_THREAD_ATTR_STACKSIZE = 202405L`,
`_POSIX_THREAD_PROCESS_SHARED = 202405L`, `_POSIX_TIMERS = 202405L`,
`_POSIX_MONOTONIC_CLOCK = 202405L`, `_POSIX_CLOCK_SELECTION = 202405L`,
`_POSIX_TIMEOUTS = 202405L`, `_POSIX_MAPPED_FILES = 202405L`,
`_POSIX_MEMORY_PROTECTION = 202405L`, `_POSIX_SHARED_MEMORY_OBJECTS = 202405L`,
`_POSIX_SEMAPHORES = 202405L`, `_POSIX_MESSAGE_PASSING = 202405L`,
`_POSIX_FSYNC = 202405L`, `_POSIX_BARRIERS = 202405L`,
`_POSIX_SPIN_LOCKS = 202405L`, `_POSIX_READER_WRITER_LOCKS = 202405L`,
`_POSIX_REGEXP = 1`, `_POSIX_SHELL = 1`) and explicit `-1` macros and matching
`sysconf(_SC_*)` queries (returning `-1` without setting `errno`) for unclaimed
or partial optional groups (`_POSIX_THREAD_SAFE_FUNCTIONS`, `_POSIX_CPUTIME`,
`_POSIX_THREAD_CPUTIME`, `_POSIX_REALTIME_SIGNALS`, `_POSIX_ASYNCHRONOUS_IO`,
`_POSIX_PRIORITIZED_IO`, `_POSIX_SYNCHRONIZED_IO`, `_POSIX_RAW_SOCKETS`,
`_POSIX_IPV6`, `_POSIX_SPAWN`, `_POSIX_MEMLOCK`,
`_POSIX_TYPED_MEMORY_OBJECTS`), without defining `_XOPEN_UNIX`.

Every claimed option group is audited against its exact IEEE Std 1003.1-2024
required function set: partially implemented optional groups (for example,
`CLOCK_PROCESS_CPUTIME_ID`/`CLOCK_THREAD_CPUTIME_ID` without
`clock_getcpuclockid`/`pthread_getcpuclockid`, or reentrant `*_r` lookup/string
functions without calendar `gmtime_r`/`localtime_r` and `flockfile`) remain
explicitly `-1` rather than overclaimed.

### 2. Machine-Auditable Versioned Capability Matrix (`docs/conformance/`)

Commit the canonical machine-readable capability matrix and synchronized
human-readable report:

- `docs/conformance/posix-2024-capability-matrix.json` (schema version `1.0`,
  targeting `IEEE Std 1003.1-2024`, Issue 8)
- `docs/conformance/posix-2024-capability-matrix.md` (pure ASCII rendered table
  covering System Interfaces, Option Groups, Shell & Utilities, Unclaimed
  Optional/XSI/Future Surfaces, and `SOM-01`..`SOM-28` closure mapping)
- `tools/check_posix_conformance.py` and
  `tests/host/test_check_posix_conformance.py`: programmatically verify on
  every host test run that:
  - every claimed ADR exists and is `Accepted`;
  - every claimed public header exists under `include/posix/` and declares
    every claimed symbol/macro;
  - every claimed `_POSIX_*` / `_SC_*` option constant in the profile matches
    `include/posix/unistd.h` and `lib/posix/posix_sysconf.c`;
  - every claimed implementation path, native CTest (in `CMakeLists.txt`), and
    QEMU workflow (in `CMakePresets.json` and `tools/validation_plan.py`)
    actually exists;
  - every `SOM-01`..`SOM-28` entry is accounted for in the manifest and matrix;
  - zero `micros/*.h` includes appear in the pure-POSIX userland suites or
    unchanged POSIX probes/workloads; and
  - the Markdown report stays synchronized with the JSON matrix.

### 3. Honest Conformance Boundary (Zero Unsupported Claims)

Per [ADR-0081](0081-complete-posix-compatible-system-goal.md), the capability
matrix explicitly separates:

- **Verified Implemented Rows**: every mandatory microkernel/service/libc/shell/
  utility family and claimed POSIX.1-2024 option group backed by live native
  and RISC-V64 QEMU evidence.
- **Conditionally Inapplicable / Unclaimed Optional & XSI Surfaces**:
  explicitly enumerated with normative IEEE Std 1003.1-2024 conditions/option
  codes (including `<math.h>`/`<fenv.h>` floating-point math on RV64IMAC
  without FPU/soft-float, `<dlfcn.h>` dynamic linking, `<aio.h>`/`<spawn.h>`/
  `<iconv.h>`, IPv6 and external NIC packet transport beyond loopback,
  non-`C`/`POSIX` multibyte locales, XSI-only utilities such as `vi`/`ed`/`m4`/
  `make`/`c17`, and multi-hart SMP). These remain tracked as optional/future
  extensions rather than hidden omissions.

### 4. Dual-Target Unchanged Representative Workload (`posix-conformance-workload` & `test-qemu-posix-conformance`)

Add a representative, unchanged standard POSIX C17 multi-subsystem application
`tests/qemu/posix_conformance_workload.c` (zero `micros/*.h`, zero target
`#ifdef`s) that compiles and passes identically on **both**:

1. host Linux under ASan/UBSan (`posix-conformance-workload` CTest), and
2. RISC-V64 `micros` under QEMU (`test-qemu-posix-conformance`, verifying
   exact `resources=baseline`).

The workload exercises three integrated real-world application patterns:

1. **Multithreaded loopback TCP + pipe service**: `<pthread.h>` worker and
   client threads exchanging framed messages over `AF_INET` loopback TCP
   (`socket`/`bind`/`listen`/`accept`/`connect`/`poll`) with `pthread_mutex_t`
   and `pthread_cond_t` coordination and `SIGPIPE` isolation.
2. **Multiprocess COW worker pool with shared memory, named semaphores, and
   advisory record locks**: `fork()` workers coordinating through `shm_open()`
   + `MAP_SHARED` `mmap()`, named `<semaphore.h>` (`sem_open`/`sem_wait`/
   `sem_post`/`sem_unlink`), `fcntl(F_SETLKW)` cross-process byte-range locks
   on a shared ledger file, `waitpid()`, and `getrusage(RUSAGE_CHILDREN)`.
3. **POSIX profile, IPC, regex/glob, and timer runtime check**: `<mqueue.h>`
   priority message queue round-trip, `<regex.h>` ERE capture + `<fnmatch.h>`
   matching, `<time.h>` `clock_gettime`/`nanosleep`, and runtime `sysconf()`
   verification of all claimed POSIX.1-2024 option queries.

## Consequences

- Closes `SOM-28` and completes Milestone 11's machine-audited POSIX.1-2024
  conformance matrix and unchanged cross-platform workload evidence.
- Any future removal or regression of a claimed header symbol, CTest, QEMU
  workflow, or pure-POSIX boundary fails `test_check_posix_conformance.py`
  automatically.
- Zero changes to kernel, VM, PM, VFS, TTY, RAMFS, or MFS ABI boundaries.
