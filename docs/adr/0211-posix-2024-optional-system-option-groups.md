# ADR-0211: POSIX.1-2024 Optional System Option Groups (CPT, TCT, SIO, ML, MLR, SPN)

- Status: Accepted
- Date: 2026-12-11
- Deciders: `micros` maintainers
- Supersedes: None
- Superseded by: None

## Context

With [ADR-0203](0203-posix-2024-libintl-message-utilities-and-complete-conformance.md),
`micros` reached full mandatory IEEE Std 1003.1-2024 (Issue 8) Base conformance
(`posix_2024_complete`, 28/28 SOMs), and [ADR-0204](0204-multi-hart-smp-microkernel-foundation.md)
through [ADR-0210](0210-lifecycle-plan-reuse-and-streaming-elf-loader.md) delivered
multi-hart SMP, 1:1 kernel-scheduled pthreads, VirtIO-Net TCP/IPv4/IPv6/RAW/DNS,
a unified 8-service OS image, and 72/72 B01-B12 MINIX baseline closure.

Several high-value optional IEEE Std 1003.1-2024 System Option Groups remained
unclaimed (`-1` in `<unistd.h>` and `sysconf()`):

1. `CPT` (`_POSIX_CPUTIME`) and `TCT` (`_POSIX_THREAD_CPUTIME`):
   `clock_getcpuclockid()` and `pthread_getcpuclockid()`, plus multi-threaded
   process CPU-time accounting (previously `micros_pm_control_runtime_clock_read()`
   assumed `process->live_thread_count == 1`).
2. `SIO` (`_POSIX_SYNCHRONIZED_IO`):
   `fdatasync()`, `O_DSYNC`, `O_RSYNC`, end-to-end `O_SYNC`/`O_DSYNC`/`O_RSYNC`
   persistence and enforcement in VFS/MFS, and `aio_fsync(O_DSYNC, ...)`.
3. `ML` (`_POSIX_MEMLOCK`) and `MLR` (`_POSIX_MEMLOCK_RANGE`):
   `mlock()`, `munlock()`, `mlockall()`, `munlockall()`, `MCL_CURRENT`, and
   `MCL_FUTURE` backed by genuine VM range validation, eager page residency and
   COW splitting, and future-mapping auto-population.
4. `SPN` (`_POSIX_SPAWN`):
   Full IEEE Std 1003.1-2024 `<spawn.h>` including Issue 8 additions
   (`POSIX_SPAWN_SETSID`, `posix_spawn_file_actions_addchdir()`,
   `posix_spawn_file_actions_addfchdir()`).

## Decision

Implement and verify all six optional POSIX.1-2024 system option groups across
the kernel, PM, VFS, VM, application client, and POSIX libc without breaking
microkernel authority separation:

### 1. `CPT` and `TCT` (`_POSIX_CPUTIME = 202405L`, `_POSIX_THREAD_CPUTIME = 202405L`)

- **Kernel (`struct micros_process`, `pm_control_runtime.c`, `thread_control_*`)**:
  - Track `exited_thread_cpu_ticks` on `struct micros_process` and accumulate
    exited/destroyed worker threads' `cpu_counter_ticks` into it so process CPU
    time remains strictly monotonic across thread exits.
  - Update `micros_pm_control_runtime_clock_read()` to sum
    `exited_thread_cpu_ticks`, all live threads' `cpu_counter_ticks`, and any
    in-flight elapsed ticks for threads currently accounted on a hart (removing
    the stale `live_thread_count == 1` restriction).
  - Add `MICROS_THREAD_CONTROL_CPUTIME` (`9`) to the thread-control syscall
    allowing an active application to query its own (`token == 0`) or a
    same-process sibling thread's (`token != 0`) monotonic CPU time in
    nanoseconds in `O(1)` time with process-ownership verification.
- **PM (`pm_protocol.c`, `pm_coordinator_timer.c`)**:
  - Define dynamic clock ID tags in `include/micros/pm.h`:
    `MICROS_CLOCK_PID_TAG` (`0x40000000`) for process CPU clocks and
    `MICROS_CLOCK_THREAD_TAG` (`0x80000000`) for per-thread CPU clocks.
  - Add `MICROS_PM_CLOCK_GETCPUCLOCKID` (`4`) under `MICROS_PM_MESSAGE_CLOCK`
    resolving `pid == 0` (calling process) or a live `RUNNING`/`STOPPED` process
    with standard credential authorization (`ESRCH` when missing, `EPERM` when
    unauthorized).
  - Accept tagged PID clock IDs in `MICROS_PM_CLOCK_GETTIME` and
    `MICROS_PM_CLOCK_GETRES`, returning `EINVAL` (`MICROS_PM_RESULT_MALFORMED`)
    once the target process has exited or been reaped.
- **POSIX libc (`<time.h>`, `<pthread.h>`, `posix_time.c`, `posix_pthread.c`)**:
  - Provide `clock_getcpuclockid(pid_t, clockid_t *)` and
    `pthread_getcpuclockid(pthread_t, clockid_t *)` returning error numbers
    directly as mandated by POSIX.1-2024.
  - Route `CLOCK_THREAD_CPUTIME_ID` and dynamic thread clock IDs through
    `MICROS_THREAD_CONTROL_CPUTIME`, validating live thread generation in
    `pthread_slots`.
  - Extend `timer_create()` / `timer_settime()` / `timer_gettime()` /
    `timer_getoverrun()` / `timer_delete()` to support CPU-time clocks
    (`CLOCK_PROCESS_CPUTIME_ID`, `CLOCK_THREAD_CPUTIME_ID`, and dynamic
    `CPT`/`TCT` clock IDs) with `SIGEV_NONE`, `SIGEV_SIGNAL`, and `SIGEV_THREAD`.

### 2. `SIO` (`_POSIX_SYNCHRONIZED_IO = 202405L`)

- **VFS (`include/micros/vfs.h`, `servers/vfs/vfs_io.c`)**:
  - Add `MICROS_VFS_OPEN_DSYNC` (`0x00002000`), `MICROS_VFS_OPEN_SYNC`
    (`0x00004000`), and `MICROS_VFS_OPEN_RSYNC` (`0x00008000`) to
    `MICROS_VFS_OPEN_DEFINED_MASK`, preserving them on open file descriptions
    and reporting them in `F_GETFL`.
  - Enforce synchronized I/O on MFS-backed regular files by issuing
    `MICROS_VFS_RAMFS_FSYNC` immediately after writes when
    `MICROS_VFS_OPEN_SYNC | MICROS_VFS_OPEN_DSYNC` is set, and before reads when
    `MICROS_VFS_OPEN_RSYNC` is combined with `MICROS_VFS_OPEN_SYNC` or
    `MICROS_VFS_OPEN_DSYNC`.
- **POSIX libc (`<fcntl.h>`, `<unistd.h>`, `posix_fcntl.c`, `posix_unistd.c`, `posix_aio.c`)**:
  - Define `O_DSYNC` (`0x001000`) and `O_RSYNC` (`0x002000`) alongside `O_SYNC`
    (`0x101000`), translating all three through VFS `open`/`openat` and `F_GETFL`.
  - Implement `fdatasync(int fd)` via VFS `MICROS_VFS_MESSAGE_FSYNC`.
  - Extend `aio_fsync()` to accept `O_DSYNC` in addition to `O_SYNC`.

### 3. `ML` and `MLR` (`_POSIX_MEMLOCK = 202405L`, `_POSIX_MEMLOCK_RANGE = 202405L`)

- **VM (`include/micros/vm_dynamic.h`, `lib/vm/vm_dynamic_protocol.c`, `servers/vm/vm_dynamic.c`, `servers/vm/vm_dynamic_runtime.c`)**:
  - Add `MICROS_VM_MESSAGE_MLOCK` (`0x00050017`), `MICROS_VM_MESSAGE_MUNLOCK`
    (`0x00050018`), `MICROS_VM_MESSAGE_MLOCKALL` (`0x00050019`), and
    `MICROS_VM_MESSAGE_MUNLOCKALL` (`0x0005001a`).
  - Validate ranges across both static ELF/stack mappings (via
    `backend->static_range_is_mapped`) and dynamic regions, returning
    `MICROS_VM_USER_RESULT_NOT_MAPPED` (`ENOMEM`) if any page is unmapped.
  - Because `micros` does not swap pages to backing storage, resident physical
    frames stay pinned in RAM; `MLOCK` and `MLOCKALL(MCL_CURRENT)` eagerly
    materialize all non-resident dynamic pages and split writable COW pages in
    the target range (returning `ENOMEM` if frames are exhausted), while
    `MCL_FUTURE` automatically populates all subsequent `mmap()` regions.
  - Clear `mcl_flags` on `fork()` (POSIX mandates locks are not inherited across
    `fork()`) and `exec()`/`exit()`.
- **POSIX libc (`<sys/mman.h>`, `<unistd.h>`, `posix_mman.c`, `posix_sysconf.c`)**:
  - Define `MCL_CURRENT`, `MCL_FUTURE`, `mlock()`, `munlock()`, `mlockall()`,
    `munlockall()`, `_POSIX_MEMLOCK`, `_POSIX_MEMLOCK_RANGE`, and
    `_SC_MEMLOCK_RANGE`.

### 4. `SPN` (`_POSIX_SPAWN = 202405L`)

- **POSIX libc (`<spawn.h>`, `lib/posix/posix_spawn_core.{h,c}`, `lib/posix/posix_spawn.c`)**:
  - Provide the complete IEEE Std 1003.1-2024 `<spawn.h>` API:
    `posix_spawn()`, `posix_spawnp()`, `posix_spawnattr_*`, and
    `posix_spawn_file_actions_*` including Issue 8 `POSIX_SPAWN_SETSID`,
    `posix_spawn_file_actions_addchdir()`, and
    `posix_spawn_file_actions_addfchdir()`.
  - Mask parent signals across `fork()`, propagate child attribute/file-action/
    `exec` errors synchronously via a self-relocating `O_CLOEXEC` error pipe,
    clear `FD_CLOEXEC` on `adddup2(fd, fd)` as required by POSIX.1-2024, and
    reap failed children before returning the error number to the caller.

## Consequences

- `micros` advances from 26 to 32 claimed and verified POSIX.1-2024 option
  groups, closing `OPT-04` completely and narrowing `OPT-01` (to `PIO`) and
  `OPT-02` (to `TYM`).
- Multi-threaded processes now have accurate, strictly monotonic process and
  per-thread CPU-time clocks across single-hart and 4-hart SMP execution.
- `mlock`/`mlockall` guarantee zero demand-paging minor faults on locked regions,
  directly observable through `getrusage(RUSAGE_SELF, ...)`.
- Standard POSIX software using `<spawn.h>`, `fdatasync`/`O_DSYNC`,
  `mlock`/`mlockall`, and `clock_getcpuclockid`/`pthread_getcpuclockid` builds
  and executes unchanged on `micros`.
