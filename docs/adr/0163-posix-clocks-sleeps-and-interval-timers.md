# ADR-0163: POSIX Clocks, Sleeps, Interval Timers, and Process CPU Clocks

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 9 (POSIX System Semantics, Slice 9, `SOM-10`)
- Related:
  [ADR-0149](0149-user-space-scheduler-policy.md),
  [ADR-0157](0157-transactional-exec-image-replacement.md),
  [ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md),
  [ADR-0160](0160-posix-signals-and-asynchronous-delivery.md),
  [ADR-0161](0161-process-groups-sessions-and-job-control.md),
  [ADR-0162](0162-posix-credentials-permissions-and-access-control.md)

## Context

After [ADR-0162](0162-posix-credentials-permissions-and-access-control.md),
`micros` supports dynamic VM, POSIX descriptors/pipes/FIFOs, transactional
`exec`, copy-on-write `fork`, signals, process groups/sessions/job control, and
credentials/permissions, but user applications still have no POSIX clocks,
sleeps, interval timers, or per-process CPU clocks (`SOM-10`).

To deliver real POSIX timekeeping and timer semantics while keeping the
microkernel small, acyclic, and overhead-free at idle:

1. The kernel owns only hardware time reading (`rdtime` on RISC-V64 QEMU `virt`
   at 10 MHz / 100 ns per tick), per-thread user CPU tick accounting during
   scheduler traps, and a single one-shot wakeup deadline for PM.
2. PM owns POSIX clock policy (`CLOCK_REALTIME` wall-clock offset,
   `CLOCK_MONOTONIC`, `CLOCK_PROCESS_CPUTIME_ID`, `CLOCK_THREAD_CPUTIME_ID`),
   deferred-reply sleeps (`nanosleep`/`clock_nanosleep`), `alarm`/`setitimer`/
   `getitimer` (`ITIMER_REAL`), and POSIX per-process `timer_*` interval timers.
3. No new kernel syscall numbers, static services, or IPC privilege edges are
   introduced: PM extends its existing `PM_CONTROL` syscall with two minimal
   operations and receives a coalesced one-shot `MICROS_KERNEL_EVENT_PM_TIMER`
   notification strictly when a timer or sleep deadline is armed and reached.

## Decision

### 1. Kernel Timekeeping, CPU Accounting, and One-Shot PM Wakeup

- Add `uint64_t cpu_counter_ticks` to `struct micros_thread`, zero-initialized
  on thread creation/reclaim (so `fork` children start at `0` and `exec`
  preserves accumulated CPU time) and incremented with saturation by `delta`
  inside `micros_scheduler_account_user_trap()`.
- Add `MICROS_KERNEL_EVENT_PM_TIMER` (`UINT64_C(0x100)`) to
  `include/micros/bootstrap.h`.
- Extend `MICROS_SYSCALL_ABI_PM_CONTROL` (`include/micros/pm.h`) with two
  PM-only commands:
  - `MICROS_PM_CONTROL_CLOCK_READ` (`17`): writes a 32-byte
    `struct micros_pm_clock_info` (`version = 1`, `size = 32`, `monotonic_ns`,
    `process_cpu_ns`, `reserved`) derived from `riscv_read_time()` relative to
    boot (`100 ns` per tick at the 10 MHz QEMU `virt` timebase). When a
    canonical process endpoint is supplied, `process_cpu_ns` reports that
    process's sole thread `cpu_counter_ticks` converted to nanoseconds.
  - `MICROS_PM_CONTROL_TIMER_ARM` (`18`): sets (`deadline_ns > 0`, ceiling
    converted to hardware ticks so wakeups never fire early) or disarms
    (`deadline_ns == 0`) the kernel's single one-shot PM wakeup deadline. If
    the requested deadline is already reached, the kernel disarms and
    immediately injects `MICROS_KERNEL_EVENT_PM_TIMER`.
- On supervisor timer ticks (`micros_scheduler_handle_supervisor_timer()`) and
  before user return (`micros_scheduler_return_to_user()`), the kernel calls
  `micros_pm_control_runtime_check_timer(riscv_read_time())`. When disarmed,
  this is a single false boolean check with zero notifications or scheduler
  perturbation. When armed and expired, the kernel disarms and injects
  `MICROS_KERNEL_EVENT_PM_TIMER` to PM.

### 2. PM Clock, Sleep, and Timer Protocol

Add four scalar PM application messages (48-byte payloads, zero grants):

- `MICROS_PM_MESSAGE_CLOCK` (`0x00010017`):
  - Supports `MICROS_PM_CLOCK_GETTIME` (`1`), `MICROS_PM_CLOCK_SETTIME` (`2`),
    and `MICROS_PM_CLOCK_GETRES` (`3`) for `MICROS_CLOCK_REALTIME` (`0`),
    `MICROS_CLOCK_MONOTONIC` (`1`), `MICROS_CLOCK_PROCESS_CPUTIME_ID` (`2`),
    and `MICROS_CLOCK_THREAD_CPUTIME_ID` (`3`).
  - `GETRES` reports `100 ns` (`MICROS_CLOCK_RESOLUTION_NS`) for valid clocks.
  - `SETTIME` accepts only `MICROS_CLOCK_REALTIME`, requires root
    (`caller->euid == 0`, else `MICROS_PM_RESULT_ACCESS`), updates PM's signed
    `realtime_offset_ns`, and immediately re-evaluates/re-arms active
    `CLOCK_REALTIME` absolute sleeps and timers without disturbing
    `CLOCK_MONOTONIC` or relative sleeps.
- `MICROS_PM_MESSAGE_NANOSLEEP` (`0x00010018`):
  - Supports `CLOCK_REALTIME` and `CLOCK_MONOTONIC` with relative (`flags = 0`)
    or absolute (`MICROS_TIMER_ABSTIME = 1`) deadlines.
  - Per POSIX.1-2024, relative sleeps are tracked against `CLOCK_MONOTONIC` so
    `clock_settime(CLOCK_REALTIME)` does not alter them; `TIMER_ABSTIME` sleeps
    on `CLOCK_REALTIME` track wall-clock time.
  - Blocking sleeps defer PM's IPC reply (`sleep_reply_token != 0`). If a
    non-ignored unblocked signal arrives while sleeping, PM replies
    `MICROS_PM_RESULT_INTERRUPTED` with exact remaining `(sec, nsec)` (for
    relative sleeps; `(0, 0)` for `TIMER_ABSTIME`) before staging the signal.
- `MICROS_PM_MESSAGE_ITIMER` (`0x00010019`):
  - Supports `MICROS_PM_ITIMER_GET` (`1`), `MICROS_PM_ITIMER_SET` (`2`), and
    `MICROS_PM_ITIMER_ALARM` (`3`) for `MICROS_ITIMER_REAL` (`0`), delivering
    `MICROS_SIGALRM`.
  - Cleared on `fork` and process exit; preserved across `exec` per POSIX.
- `MICROS_PM_MESSAGE_TIMER` (`0x0001001a`):
  - Supports `MICROS_PM_TIMER_CREATE` (`1`), `MICROS_PM_TIMER_SETTIME` (`2`),
    `MICROS_PM_TIMER_GETTIME` (`3`), `MICROS_PM_TIMER_GETOVERRUN` (`4`), and
    `MICROS_PM_TIMER_DELETE` (`5`) over a bounded 32-entry timer pool
    (`MICROS_PM_TIMER_CAPACITY = 32`, `CLOCK_REALTIME` or `CLOCK_MONOTONIC`,
    signal `1..31` defaulting to `SIGALRM`, or `MICROS_TIMER_SIGEV_NONE`).
  - Periodic expirations advance in `O(1)` arithmetic and record missed
    expirations in `overruns` (clamped to `INT32_MAX`).
  - Not inherited across `fork`, deleted on `exec`, and cleaned on exit.
- On `MICROS_KERNEL_EVENT_PM_TIMER` (and after `CLOCK_SETTIME`), PM reads
  authoritative time once, processes all expired sleeps and timers in strict
  chronological deadline order, and re-arms the kernel one-shot timer to the
  earliest remaining monotonic deadline (or `0` to disarm when none remain).

### 3. Resident Budget & Scope

- Storing sleep fields (`16` new bytes + `2` bytes in existing reserved pad per
  process record) and the 32-entry timer pool (`1024` bytes) keeps
  `micros-pm-service.elf` within its 32-page resident limit in both production
  and self-test builds.
- Public `<time.h>` / `<sys/time.h>` / `<unistd.h>` libc wrappers remain with
  `SOM-17`, and virtual/profile CPU interval timers (`ITIMER_VIRTUAL`/
  `ITIMER_PROF`) remain deferred until profiler/rusage accounting (`SOM-26`).

## Consequences

- Applications gain real POSIX clocks, sleeps, `alarm`/`setitimer`, periodic
  `timer_*` with overruns, signal interruption (`EINTR`), and per-process CPU
  time measurement on RISC-V64 QEMU `virt`.
- When no sleep or timer is armed, PM receives zero timer notifications and
  kernel/PM state matches the quiescent idle baseline byte-for-byte.
