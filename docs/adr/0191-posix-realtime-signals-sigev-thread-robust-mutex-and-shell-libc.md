# ADR-0191: POSIX Realtime Signals, Synchronous Signal Waits, SIGEV_THREAD, Robust Mutexes, and Shell Libc Wrappers

- Status: Accepted
- Date: 2026-12-09
- Related: [ADR-0081](0081-posix-compatibility-and-conformance-target.md), [ADR-0160](0160-posix-signals-and-asynchronous-delivery.md), [ADR-0163](0163-posix-clocks-sleeps-and-interval-timers.md), [ADR-0176](0176-posix-semaphores-and-message-queues.md), [ADR-0177](0177-posix-threads-and-synchronization.md), [ADR-0186](0186-complete-posix-shell-and-31-page-application-images.md), [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md)

## Context

Under [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md),
the versioned POSIX.1-2024 capability matrix tracks two coupled mandatory Base
closures (`NYI-02` and `NYI-03`) along with all four remaining `subprofile`
option-group gaps (`THR`, `TMR`, `MSG`, and `SHELL`):

1. `NYI-02` (`_POSIX_REALTIME_SIGNALS` currently `-1`): realtime signal range
   `SIGRTMIN..SIGRTMAX`, queued signal delivery with `union sigval` payloads
   (`sigqueue`), and synchronous `siginfo_t` consumption (`sigwaitinfo`,
   `sigtimedwait`).
2. `NYI-03` and `THR` subprofile gaps: `sigpending`, `sigwait`, and robust
   mutexes (`PTHREAD_MUTEX_ROBUST`, `PTHREAD_MUTEX_STALLED`,
   `pthread_mutexattr_getrobust`, `pthread_mutexattr_setrobust`,
   `pthread_mutex_consistent`, `EOWNERDEAD`, `ENOTRECOVERABLE`).
3. `TMR` and `MSG` subprofile gaps: `SIGEV_THREAD` delivery for POSIX
   per-process timers (`timer_create`) and message queues (`mq_notify`).
4. `SHELL` subprofile gap: libc `system()` and `popen()`/`pclose()` wrappers
   over `/bin/sh`.

Delivering these surfaces together closes `NYI-02`, `NYI-03`, and every
remaining `subprofile` gap across all 22 claimed POSIX.1-2024 option groups
while establishing the realtime-signal and `SIGEV_THREAD` substrate needed by
asynchronous I/O (`NYI-01`).

## Decision

### 1. Expand Signal Range to 1..63 and Propagate `siginfo_t` Through PM and Kernel

- Expand the signal domain from `1..31` to `1..63` inside the existing 64-bit
  `sigset_t` (`MICROS_SIGNAL_MIN = 1`, `MICROS_SIGNAL_MAX = 63`,
  `MICROS_SIGRTMIN = 32`, `MICROS_SIGRTMAX = 63`, `NSIG = 64`,
  `MICROS_SIGNAL_ALL_MASK = 0x7fffffffffffffff`). Signals `32..63` have default
  action `MICROS_SIGNAL_DEFAULT_TERMINATE`.
- Widen `micros_pm_sigaction_entry.sa_mask` to `uint64_t` so `SA_MASK` covers
  realtime signals.
- Add a bounded PM realtime signal queue (`MICROS_PM_SIGQUEUE_CAPACITY = 64`,
  per-process cap `MICROS_PM_SIGQUEUE_PER_PROCESS_MAX = 32` matching
  `_POSIX_SIGQUEUE_MAX`) storing `(owner_slot, signo, si_code, seq, sender_pid,
  sender_uid, si_value)`.
  - Delivery priority chooses the lowest deliverable signal number first and
    dequeues same-signal entries in strict FIFO (`seq`) order.
  - Pending bit `MICROS_SIGNAL_BIT(signo)` remains set while additional queued
    entries for `signo` exist.
  - Queued entries are freed on process exit and are not inherited across
    `fork()` (POSIX.1-2024).
- Carry `(si_code, si_pid, si_uid, si_value)` from PM through
  `MICROS_PM_CONTROL_SIGNAL_STAGE` (`a2` packs `signo`, signed 8-bit `si_code`,
  16-bit `si_pid`, `flags`, and 24-bit `si_uid`; unused register `a6` carries
  the full 64-bit `si_value`, keeping `si_code=0, si_pid=0, si_uid=0,
  si_value=0` bit-identical to the prior ABI).
- Extend `struct micros_signal_frame` from 304 to 320 bytes (16-byte aligned,
  preserving offsets `0..295`) with `si_code`, `si_pid`, `si_uid`, `reserved`
  (checked zero on `sigreturn`), and `si_value`. User-space
  `sig_dispatch_trampoline` populates `siginfo_t` from the kernel signal frame
  for `SA_SIGINFO` handlers.
- Raise the PM bootstrap service page limit from 32 to 40 pages in the fixture
  generators to accommodate the realtime signal queue and widened `sa_mask`.

### 2. Add `SIGQUEUE`, `SIGTIMEDWAIT`, and `sigpending`

- Add `MICROS_PM_MESSAGE_SIGQUEUE` (`0x00010021`) enforcing the same target
  credential authorization as `kill()`, populating authoritative `sender_pid`
  and `sender_uid` inside PM, and returning `EAGAIN` when the per-process or
  pool queue capacity is reached.
- Add `MICROS_PM_MESSAGE_SIGTIMEDWAIT` (`0x00010022`) backing `sigwait()`,
  `sigwaitinfo()`, and `sigtimedwait()`.
  - Immediate consumption dequeues the lowest pending signal in `wait_set`
    (with its FIFO `siginfo_t` payload) without invoking a handler.
  - Blocking waits reuse `signals.sigsuspend_saved_mask` (holding `wait_set`),
    `signals.sigsuspend_reply_token`, and optional monotonic `sleep_deadline_ns`
    tagged by `MICROS_PM_SIGNAL_FLAG_SIGWAIT` and
    `MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT`, adding zero bytes to
    `micros_pm_process_record`.
  - When a matching signal arrives, PM wakes the waiter directly with its
    `siginfo_t`; an unblocked caught signal outside `wait_set` interrupts the
    waiter with `EINTR`; timeout expiry returns `EAGAIN`.
  - Under M:1 pthreads with `pthread_live_count > 1`, `sigwait*` checks
    per-thread `sig_pending` (from `pthread_kill`) and polls PM non-blockingly
    while yielding cooperatively and honoring cancellation points.
- Implement `sigpending()` over the existing `MICROS_SIG_QUERY` path of
  `MICROS_PM_MESSAGE_SIGPROCMASK` (which already returns `pending_mask`),
  ORed with the current M:1 thread's `sig_pending` mask.
- Propagate 64-bit `sigev_value` in `MICROS_PM_TIMER_CREATE` and `mq_notify`
  so `SIGEV_SIGNAL` timer expirations and message-queue notifications deliver
  authoritative `SI_TIMER` and `SI_MESGQ` `siginfo_t` values.
- Claim `_POSIX_REALTIME_SIGNALS = 202405L`, `RTSIG_MAX = 32`, and
  `SIGQUEUE_MAX = 32` in `<unistd.h>`, `<limits.h>`, and `sysconf()`.

### 3. `SIGEV_THREAD` for Timers (`TMR`) and Message Queues (`MSG`)

- Define `pthread_attr_t` in `<sys/types.h>` (per POSIX.1-2024) and add
  `SIGEV_THREAD`, `sigev_notify_function`, and `sigev_notify_attributes` to
  `struct sigevent` in `<signal.h>`.
- For `timer_create(..., SIGEV_THREAD, ...)`: allocate a bounded user-space
  thread-timer slot with a disjoint synthetic `timer_t` (`>= 0x1000`), track
  deadline/interval/overruns/generation, and run a cooperative watcher pthread
  using `clock_nanosleep(clockid, TIMER_ABSTIME, ...)` that spawns a detached
  notification pthread (honoring `sigev_notify_attributes`) invoking
  `sigev_notify_function(sigev_value)` on each expiration. `timer_delete()`
  bumps the generation and tears down the watcher cleanly.
- For `mq_notify(..., SIGEV_THREAD)`: record a thread-notification registration
  and 64-bit `sigev_value` in the existing reserved header fields of
  `struct micros_posix_mq_shm` (preserving the 128-byte shm ABI and single
  registrant `EBUSY` invariant across processes). When `mq_send` transitions
  the queue from empty to non-empty with zero blocked receivers, it atomically
  consumes the registration and bumps `notify_thread_seq`; the registering
  process's watcher pthread observes the transition, spawns a detached
  notification pthread invoking `sigev_notify_function(sigev_value)`, and exits.

### 4. Robust Mutexes (`THR`)

- Add `EOWNERDEAD` (`130`) and `ENOTRECOVERABLE` (`131`) to `<errno.h>` and
  `strerror()`, and `PTHREAD_MUTEX_STALLED` (`0`), `PTHREAD_MUTEX_ROBUST` (`1`),
  `pthread_mutexattr_getrobust`, `pthread_mutexattr_setrobust`, and
  `pthread_mutex_consistent` to `<pthread.h>`.
- Pack `destroyed` (`uint16_t`), `robust` (`uint8_t`), and `robust_state`
  (`uint8_t`: `CONSISTENT`, `OWNERDEAD`, `NOTRECOVERABLE`) inside the existing
  32-byte `struct micros_pthread_mutex_state` with zero ABI size change and
  zero-initialized `PTHREAD_MUTEX_INITIALIZER` compatibility.
- On lock acquisition of a robust mutex held by another owner:
  - In-process owners are checked in O(1) via generation-tagged TCB liveness.
  - Cross-process (`PTHREAD_PROCESS_SHARED`) owners are checked via
    `kill(owner_pid, 0) == -1 && errno == ESRCH`.
  - If the owner is dead, the caller acquires ownership, sets
    `robust_state = OWNERDEAD`, and receives `EOWNERDEAD`.
  - Calling `pthread_mutex_consistent()` transitions `OWNERDEAD` back to
    `CONSISTENT`; unlocking without marking consistent transitions the mutex to
    `NOTRECOVERABLE`, causing all subsequent locks to return `ENOTRECOVERABLE`.

### 5. `system()`, `popen()`, and `pclose()` (`SHELL`)

- Provide `system()` in `<stdlib.h>` and `popen()`/`pclose()` in `<stdio.h>`
  in a standalone compilation unit (`lib/posix/posix_system.c`) so non-callers
  incur zero code growth.
- `system(NULL)` probes `access("/bin/sh", X_OK) == 0`; `system(cmd)` ignores
  `SIGINT`/`SIGQUIT`, blocks `SIGCHLD`, flushes stdio, forks, restores signal
  state in the child, executes `/bin/sh -c cmd` (exiting 127 on `exec` failure),
  and waits with `EINTR` retry before restoring parent signal state.
- `popen(cmd, mode)` validates `"r"`, `"w"`, `"re"`, and `"we"` (supporting
  POSIX.1-2024 `FD_CLOEXEC`), creates a pipe, tracks active popen descriptors
  so child processes close inherited popen parent descriptors, executes
  `/bin/sh -c cmd`, and wraps the parent pipe end via `fdopen()`. `pclose()`
  closes the stream and reaps the associated child via `waitpid()`.

## Consequences

- Closes `NYI-02` and `NYI-03` in
  `docs/conformance/posix-2024-capability-matrix.json`, adds `POSIX-SI-19`, and
  promotes all four remaining `subprofile` option groups (`THR`, `TMR`, `MSG`,
  `SHELL`) to `complete` while keeping `conformance_scope` at
  `posix_2024_subprofile_baseline` until `NYI-01`, `NYI-04`, `NYI-06`, `NYI-07`,
  and `NYI-08` are also closed.
- Verified by native ASan/UBSan tests (`pm-coordinator`, `pm-lifecycle`,
  `posix-libc`, `application-client`) and a new pure standard POSIX C17
  RISC-V64 QEMU workflow (`test-qemu-rt-signals`) with exact post-init resource
  baseline checks.
