# ADR-0177: POSIX Threads, Synchronization, TLS, Cancellation, and Signals

- Status: Accepted
- Date: 2026-12-08
- Refines: ADR-0011, ADR-0149, ADR-0160, ADR-0163, ADR-0164, ADR-0174, ADR-0175, ADR-0176

## Context

`SOM-08` in the staged-omission manifest tracks mandatory POSIX.1-2024 threads
(`<pthread.h>` and `<sched.h>`): thread lifecycle and attributes, mutexes,
condition variables, read-write locks, barriers, spinlocks, one-time
initialization, thread-specific data (TLS keys with destructor passes),
deferred cancellation and cleanup handlers, per-thread `errno`, per-thread
signal masks (`pthread_sigmask`, `pthread_kill`), and `pthread_atfork`.

On the single-hart RISC-V64 QEMU `virt` baseline (`ADR-0001`), the kernel,
`PM`, `VFS` (`79/80` resident pages on MFS), `VM` (`196/200` resident pages on
MFS), and `SCHED` (`SCHED_CONTROL` v1) enforce the checked one-kernel-thread
per-process policy (`ADR-0019`, `ADR-0125`, `ADR-0149`), matching MINIX 3's
microkernel design where POSIX threads (`libmthread`) are implemented as an
M:1 user-space threading runtime over the stable single-thread process ABI.

Implementing `SOM-08` as a MINIX-style M:1 user-space threading runtime in
`lib/posix/` over demand-paged `mmap`/`mprotect` guarded stacks, a 14-register
RISC-V64 context switcher, RISC-V `A`-extension atomic synchronization state
machines, `poll()`/clock-multiplexed blocking points, and zero-overhead hooks
for single-threaded binaries delivers the full mandatory POSIX.1-2024
`<pthread.h>` interface with zero kernel or service footprint growth while
keeping every public synchronization layout ABI-ready for a future multi-hart
1:1 kernel-thread backend.

## Decision

### 1. Execution Model, Stacks, and Context Switching

- Provide a bounded per-process thread table (`PTHREAD_THREADS_MAX = 16`, slot
  0 reserved for the initial main thread) with generation-tagged `pthread_t`
  handles (`(generation << 8) | slot`, `generation >= 1`) so slot reuse never
  aliases stale handles (`ESRCH`).
- Implement `micros_pthread_ctx_switch` in `lib/posix/posix_pthread_ctx.S`,
  saving and restoring the RISC-V64 LP64 callee-saved ABI registers (`ra`,
  `sp`, `s0`-`s11`, 112 bytes) while keeping `gp`/`tp` untouched as enforced by
  `tools/check_application_elf.py` and tracking the active thread control block
  (TCB) via `pthread_current`.
- Allocate default stacks via `mmap(MAP_PRIVATE | MAP_ANONYMOUS)`
  (`PTHREAD_STACK_MIN = 8192`, default stack `16384`, default guard `4096`
  protected `PROT_NONE` via `mprotect`). Caller-supplied stacks via
  `pthread_attr_setstack()` are marked non-owned and are never unmapped on
  teardown.
- Reclaim stacks safely off-stack:
  - Joinable threads retain their stack and return value until `pthread_join()`
    (which rejects self-join with `EDEADLK` and detached/already-joined targets
    with `EINVAL`), then unmap owned stacks and release the TCB slot.
  - Detached threads transition to `ZOMBIE_DETACHED` and switch out; the
    scheduler reaps and unmaps owned zombie stacks after switching away from
    the dying stack.
  - Calling `pthread_exit()` from `main()` while sibling threads remain live
    keeps the process running until the final live thread exits, which flushes
    `stdio` and terminates cleanly with status `0`.
- Single-threaded applications that never reference `<pthread.h>` link zero
  pthread code via `--gc-sections` and null-checked hooks in `posix_crt.c`,
  `posix_signal.c`, `posix_time.c`, `posix_unistd.c`, `posix_poll.c`,
  `posix_sem.c`, and `posix_mq.c`, preserving the 15-page application ELF limit.

### 2. Portable Atomic Synchronization and TLS Core (`lib/posix/posix_pthread_core.{h,c}`)

- Implement portable C17 atomic state machines (verified directly on host under
  ASan/UBSan and usable in both `PTHREAD_PROCESS_PRIVATE` and `MAP_SHARED`
  `PTHREAD_PROCESS_SHARED` memory with `(pid << 32) | tid` owner IDs):
  - **Mutexes** (`pthread_mutex_t`, 32 bytes, all-zero
    `PTHREAD_MUTEX_INITIALIZER`): `NORMAL`, `ERRORCHECK` (`EDEADLK`, `EPERM`),
    `RECURSIVE` (`EAGAIN` on overflow), `DEFAULT`, `trylock` (`EBUSY`),
    `timedlock` / `clocklock` (`ETIMEDOUT`, never `EINTR`), `destroy` (`EBUSY`
    when locked or waiters exist).
  - **Condition variables** (`pthread_cond_t`, 32 bytes, all-zero
    `PTHREAD_COND_INITIALIZER`): sequence-tagged `signal` credit and
    `broadcast` generation counters under a short atomic spinlock preventing
    lost wakeups and signal stealing by later arrivals, supporting
    `CLOCK_REALTIME` and `CLOCK_MONOTONIC` (`pthread_condattr_setclock`,
    `pthread_cond_wait`, `pthread_cond_timedwait`, `pthread_cond_clockwait`,
    never `EINTR`), and `destroy` (`EBUSY` when waiters exist).
  - **Read-write locks** (`pthread_rwlock_t`, 32 bytes, all-zero
    `PTHREAD_RWLOCK_INITIALIZER`): writer-preference fairness, concurrent
    readers, `EDEADLK` on recursive writer lock, `EPERM` on invalid unlock,
    `timedrdlock` / `timedwrlock`, and `destroy` (`EBUSY` when active/waiting).
  - **Barriers** (`pthread_barrier_t`, 32 bytes): multi-generation reusable
    barriers returning `PTHREAD_BARRIER_SERIAL_THREAD` (`-1`) to exactly one
    thread per generation and `0` to all others, with `EBUSY` on `destroy`
    while arrivals are in progress.
  - **Spinlocks** (`pthread_spinlock_t`, 8 bytes): atomic lock yielding on
    contention to prevent single-hart livelock.
  - **One-time init** (`pthread_once_t`, 8 bytes, `PTHREAD_ONCE_INIT`):
    3-state atomic init with cancellation cleanup rollback if the executing
    thread is canceled inside `init_routine`.
  - **TLS keys** (`PTHREAD_KEYS_MAX = 32`, `PTHREAD_DESTRUCTOR_ITERATIONS = 4`):
    generation-tagged key slots so deleting and recreating a key never exposes
    stale values from live threads; `pthread_exit()` runs non-null destructors
    for up to `PTHREAD_DESTRUCTOR_ITERATIONS` passes.

### 3. Cancellation, Thread-Aware Blocking, Signals, and `fork()`

- **Cancellation & cleanup**: `pthread_cancel`, `pthread_setcancelstate`
  (`PTHREAD_CANCEL_ENABLE`/`DISABLE`), `pthread_setcanceltype`
  (`PTHREAD_CANCEL_DEFERRED`/`ASYNCHRONOUS`), `pthread_testcancel`, and
  stack-allocated LIFO `pthread_cleanup_push`/`pthread_cleanup_pop` unwind on
  exit or cancellation (`PTHREAD_CANCELED`). `pthread_cond_wait` /
  `pthread_cond_timedwait` / `pthread_cond_clockwait` re-acquire the associated
  mutex before unwinding cleanup handlers on cancellation.
- **Per-thread `errno`**: `__micros_errno_location()` and
  `micros_posix_set_errno()` route through the active thread's `thread_errno`
  when pthreads are active.
- **Thread-aware blocking points**: when more than one thread is live,
  `clock_nanosleep`, `nanosleep`, `sleep`, `poll`, `select`, `sem_wait`,
  `mq_send`/`mq_receive`, and blocking non-`O_NONBLOCK` `read`/`write`
  (pre-checked via non-blocking VFS `poll`) yield immediately to runnable
  sibling threads and sleep bounded slices only when no sibling thread is
  runnable, preventing intra-process pipe/timer deadlocks without modifying
  VFS or PM.
- **Per-thread signals**: `pthread_sigmask()` maintains a per-thread mask
  synchronized with PM `sigprocmask()` across context switches;
  `pthread_kill()` validates liveness (`ESRCH`) and delivers or queues
  thread-directed signals to the target thread's context using the process-wide
  `sigaction` handler table.
- **`pthread_atfork()`**: executes registered `prepare` handlers LIFO before
  `fork()`, `parent` handlers FIFO in the parent, and in the child resets the
  thread table to the sole calling thread (unmapping cloned non-self owned
  stacks to avoid VM leaks) before executing `child` handlers FIFO.

## Verification

- Native ASan/UBSan tests in `posix-libc` (`tests/host/posix_libc_test.c`)
  verify mutex (`NORMAL`/`ERRORCHECK`/`RECURSIVE`/`EBUSY`/`EDEADLK`/`EPERM`),
  condvar (signal/broadcast/no-signal-stealing/waiter-clamping), rwlock
  (writer preference, `EDEADLK`, `EPERM`), multi-generation barriers, spinlocks,
  generation-safe TLS key reuse, and a 1,000-step replayable randomized
  synchronization model with seed/step failure reporting.
- Real RISC-V64 QEMU `test-qemu-pthread` (`/sbin/pthreadtest`,
  `tests/qemu/pthread_probe.c`) verifies thread lifecycle/attributes/custom
  stacks/detached reaping, per-thread `errno` isolation, `pthread_once`, TLS
  keys and multi-pass destructors, `NORMAL`/`ERRORCHECK`/`RECURSIVE`/timed and
  cross-process `PTHREAD_PROCESS_SHARED` mutexes, multi-thread and
  cross-process `PTHREAD_PROCESS_SHARED` condvars + timed waits, rwlocks,
  multi-round barriers, spinlocks, cancellation + LIFO cleanup handlers during
  `pthread_cond_wait`, thread-aware blocking pipe `read`/`write` and
  `clock_nanosleep`, `pthread_sigmask`/`pthread_kill`, `pthread_atfork` +
  post-`fork()` child thread reset, and exact `resources=baseline` restoration.
