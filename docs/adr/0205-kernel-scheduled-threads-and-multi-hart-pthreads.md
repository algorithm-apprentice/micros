# ADR-0205: True 1:1 Preemptive Kernel-Scheduled Threads and Multi-Hart POSIX Pthreads

- Status: Accepted
- Date: 2026-12-10
- Supersedes: None (extends [ADR-0177](0177-posix-threads-and-synchronization.md) and [ADR-0204](0204-multi-hart-smp-microkernel-foundation.md))

## Context

[ADR-0177](0177-posix-threads-and-synchronization.md) implemented POSIX.1-2024 `<pthread.h>`
using a cooperative M:1 user-space coroutine scheduler inside `lib/posix/posix_pthread.c`
because the kernel enforced a single-thread-per-process cap (`max_threads_per_process = 1`)
and single-hart execution. [ADR-0204](0204-multi-hart-smp-microkernel-foundation.md) lifted
the kernel to true multi-hart SMP execution across up to 8 harts (`-smp 2..8`) with OpenSBI
HSM/sIPI/RFENCE, remote TLB and instruction-cache shootdowns, cross-hart preemption, and
work-stealing.

With SMP active, M:1 user-space threads cannot execute sibling threads of the same process
in parallel across harts, cannot preempt CPU-bound sibling threads on timer interrupts, and
require nonblocking poll workarounds for blocking I/O and timed sleeps. Meanwhile, the
kernel object model (`struct micros_process`, `struct micros_thread`), per-thread IPC reply
tokens, per-thread kernel stacks, and per-hart scheduler queues already distinguish
processes from threads.

## Decision

### 1. Kernel Multi-Thread Policy and Lifecycle

1. Early boot retains `max_threads_per_process = 1` through `MICROS_OBJECTS_READY` and
   bootstrap service startup so every privileged microkernel service (`VM`, `PM`, `TTY`,
   `RAMFS`, `VFS`, `DS`, `SCHED`, `RS`) remains single-threaded and existing bootstrap
   invariants remain unchanged.
2. When bootstrap transitions to `MICROS_BOOTSTRAP_PHASE_SEALED`, the kernel raises
   `objects->max_threads_per_process` to `MICROS_PROCESS_MAX_THREADS` (`32`), bounded by
   `MICROS_THREAD_CAPACITY` (`128`).
3. Only active application processes (`MICROS_PRIVILEGE_PROFILE_APPLICATION`) with an
   active VM mapping may create or manage additional kernel threads.
4. `struct micros_thread` gains a new blocking runtime flag `MICROS_THREAD_RTS_FUTEX`
   (`0x00000100`, included in `MICROS_THREAD_RTS_DEFINED_MASK`).

### 2. Thread-Control Syscall ABI (`MICROS_SYSCALL_ABI_THREAD_CONTROL = 25`)

A single bounded kernel syscall (`MICROS_SYSCALL_ABI_THREAD_CONTROL = 25`, `a7 = 25`,
subcommand in `a0`) exposes 1:1 thread lifecycle and futex primitives to application
processes:

- `MICROS_THREAD_CONTROL_CREATE (1)`: creates a new `struct micros_thread` owned by the
  calling application process, initializes its dedicated kernel stack and canonical U-mode
  `struct micros_user_context` (`sepc`, `sp`, `a0`, `tp`, inherited `gp` and `sstatus`),
  admits it to an idle or load-balanced online hart at the caller's priority and quantum,
  sends an `SSIP` IPI if SMP is active, and optionally writes a 64-bit generation-checked
  thread token to user memory.
- `MICROS_THREAD_CONTROL_EXIT (2)`: exits the calling thread when `live_thread_count > 1`,
  optionally atomically clearing a 4-byte-aligned `clear_tid` user word to `0` and waking
  all kernel futex waiters on that address after the thread has permanently left U-mode,
  detaches and releases the thread object (restoring `process->sole_thread` when
  `live_thread_count` drops to `1`), and switches directly to the next scheduled thread.
- `MICROS_THREAD_CONTROL_YIELD (3)`: voluntarily rotates the calling thread to the tail of
  its ready queue (`voluntary_switches++`) and reschedules.
- `MICROS_THREAD_CONTROL_FUTEX_WAIT (4)`: atomically verifies `*uaddr == expected` under
  the kernel lock (returning `MICROS_SYSCALL_ABI_WOULD_BLOCK` on mismatch), then blocks
  the thread with `MICROS_THREAD_RTS_FUTEX` and an optional relative nanosecond timeout.
  `MICROS_FUTEX_PRIVATE (0)` keys on `(process_slot, process_generation, uaddr)`;
  `MICROS_FUTEX_SHARED (1)` keys on the translated physical address so `PTHREAD_PROCESS_SHARED`
  primitives block and wake across processes.
- `MICROS_THREAD_CONTROL_FUTEX_WAKE (5)`: wakes up to `max_wake` matching waiters in FIFO
  order, clearing `MICROS_THREAD_RTS_FUTEX`, issuing `SSIP` IPIs to idle harts, and
  optionally writing the woken count.
- `MICROS_THREAD_CONTROL_SELF (6)`: writes the caller's kernel thread token and owning
  process `live_thread_count`.
- `MICROS_THREAD_CONTROL_TERMINATE_SIBLINGS (7)`: serialized per process; quiesces and
  cleanly terminates all sibling threads of the calling process (canceling futex waits,
  IPC queues/reply states, and page-fault waits, then releasing thread objects) so the
  calling thread becomes `process->sole_thread` prior to `_exit()`.
- `MICROS_THREAD_CONTROL_INTERRUPT (8)`: cancels a sibling thread's active
  `MICROS_THREAD_RTS_FUTEX` wait with `MICROS_SYSCALL_ABI_INTERRUPTED` (`-15`) and sends
  an `SSIP` IPI so `pthread_cancel()` and `pthread_kill()` wake blocked siblings immediately.

### 3. Multi-Thread Integration Across Kernel Subsystems

- **IPC and Deadlock Detection**: Per-thread IPC reply tokens already route concurrent
  `CALL`/`REPLY` RPCs from sibling threads to the exact calling thread. `ipc_deadlock.c`
  recognizes multi-threaded processes (`live_thread_count > 1`) without treating them as
  single-thread invariant errors.
- **VM Dynamic Syscalls and Concurrent Page Faults**: `struct micros_vm_fault_record`
  records the faulting `fault_thread`. If sibling threads fault while a fault for the same
  process is already pending or claimed by `VM`, they block in `MICROS_THREAD_RTS_PAGEFAULT`
  and are all woken when `VM` resumes the fault (avoiding re-faults on the same page and
  serializing distinct page faults). `resolve_active_target` and `vm_file_syscall` accept
  any live thread of the process blocked on `VM`/`VFS`/`PM`, and `handle_fault_kill`
  quiesces and stops all live threads of the faulting process.
- **PM Lifecycle (`fork`, `exec`, `exit`, `kill`, signals, `rusage`, priority)**:
  - `fork()` clones the exact calling thread blocked on `PM`, giving the child a single
    thread per POSIX.
  - `exec_begin` quiesces and terminates sibling threads only at the point of no return
    (after binary validation and staging address-space freeze), so failed `execve()` calls
    leave sibling threads intact.
  - `exit_begin` and `kill_begin` quiesce and terminate sibling threads into a single
    survivor before PM's existing single-thread teardown pipeline runs, guaranteeing zero
    leaked threads, frames, grants, or endpoints (`resources=baseline`).
  - `signal_stop` stops/resumes all live threads; `signal_stage` selects an eligible live
    thread (canceling any futex wait with `INTERRUPTED`); `set_priority` and `SCHED` policy
    updates apply across all live threads; `rusage` and `ps` aggregate across all live
    threads.
- **SMP Quiescing**: `micros_smp_quiesce_process()` / `micros_smp_unquiesce_set()` extend
  cross-hart quiescing from `sole_thread` to every live thread of a target process.

### 4. Multi-Hart Thread-Safe POSIX User-Space Runtime (`lib/posix/`)

1. **Per-Thread TCB via RISC-V `tp` (`x4`)**: Each thread's `struct micros_pthread_tcb *`
   lives in the RISC-V ABI `tp` register, giving O(1) lock-free `pthread_self()`,
   `__micros_errno_location()`, `micros_posix_signal_epoch_location()`, TLS, and cleanup
   stack access across all harts.
2. **Thread-Safe Libc Internals**:
   - Dedicated per-thread 4 KiB bounce client pages (bundled in the stack mapping for
     default-stack threads) plus an atomic CAS shared pool for main/signal/custom-stack
     threads eliminate bounce-page races and blocking-I/O deadlocks.
   - Atomic spin/futex locks guard the heap allocator (`malloc`/`calloc`/`realloc`/`free`/
     `aligned_alloc`/`posix_memalign`), `environ`, `atexit`, `pthread_slots`, TLS keys,
     and `atfork` tables, with coordinated `fork()` lock prepare/parent/child reset.
   - `stdio` recursive locks (`flockfile`/`ftrylockfile`), timezone locks, `dlerror`,
     `uselocale`, and `fenv` slots use atomic synchronization instead of non-atomic
     check-then-set.
3. **1:1 `<pthread.h>` and Kernel-Futex Synchronization**:
   - `pthread_create()` spawns a real kernel thread via `MICROS_THREAD_CONTROL_CREATE`.
   - `pthread_exit()` terminates via `MICROS_THREAD_CONTROL_EXIT(&self->kernel_alive)`
     after running cleanup handlers and TLS destructors; `pthread_join()` and detached
     reaping wait on `kernel_alive == 0` via futex before `munmap()`ing the thread stack.
   - `pthread_mutex_*` (including `PTHREAD_PROCESS_SHARED` and `PTHREAD_MUTEX_ROBUST`),
     `pthread_cond_*`, `pthread_rwlock_*`, `pthread_barrier_wait`, `pthread_once`, and
     `sem_*` block and wake through kernel futexes with zero polling lag.
   - Blocking `read`/`write`/`clock_nanosleep` block only the calling kernel thread.

## Consequences

- Multi-threaded POSIX applications execute genuinely in parallel across all online RISC-V64
  harts (`-smp 2..8`) and preemptively time-slice on `-smp 1`.
- Pure-spin barriers, contended `pthread_mutex`/`cond`/`rwlock`/`barrier`/`sem`, concurrent
  `malloc`/page-faults/`VFS` I/O, and multi-threaded `fork`/`exec`/`kill` are verified on
  4-hart QEMU (`test-qemu-smp`) in addition to single-hart `test-qemu-pthread`.
- Privileged microkernel services remain single-threaded, preserving deterministic service
  state machines and small kernel complexity.
