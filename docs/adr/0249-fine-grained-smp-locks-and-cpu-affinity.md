# ADR-0249: Fine-Grained SMP Kernel Lock Decomposition, BKL-Free Fast Paths, and CPU Affinity

- Status: Accepted
- Date: 2026-12-15
- Deciders: `micros` maintainers

## Context

`micros` boots and runs across 4 RISC-V64 harts on QEMU `virt` (`-smp 4`) with
per-hart `ready_head`/`ready_tail` queues and work-stealing, but all kernel
traps and syscalls still enter through a single global Big Kernel Lock
(`smp_kernel_lock`). As a result:

1. Read-only hart-local syscalls, uncontended private futex wakes (pthread
   mutex unlock), and non-preempting per-hart local timer ticks serialize behind
   a single ticket lock across all 4 harts.
2. Kernel lock contention, wait spins, and lock-ordering discipline have no
   runtime instrumentation or `/proc` visibility.
3. Threads and processes have no CPU affinity mask (`cpu_affinity_mask`), so
   the scheduler, idle-hart selector, and work-stealer cannot pin workloads to
   specific harts, and userspace lacks `sched_getcpu(3)`,
   `sched_setaffinity(2)`/`sched_getaffinity(2)`, and `/bin/taskset`.

## Decision

Introduce **Stage N12**: a strict rank-ordered kernel lock hierarchy with real
BKL-free multi-hart fast paths, first-class per-thread and per-process CPU
affinity across scheduling and work-stealing, `/proc/lockstat` observability,
and POSIX/Linux `<sched.h>` + `/bin/taskset` support.

### 1. Hierarchical Kernel Lock Domains & Deadlock Freedom

Replace unstructured BKL-only locking with six strictly ranked lock domains
implemented in `kernel/smp/smp_lock.{h,c}` (portable host-testable core plus
RISC-V64 SMP runtime):

| Rank | Domain | Scope |
| --- | --- | --- |
| 0 | `MICROS_LOCK_KERNEL` | Cross-subsystem object lifecycle, IPC rendezvous, PM/VM/TTY/BLK/NET handoffs, multi-thread quiesce |
| 1 | `MICROS_LOCK_MM` | Address-space shootdowns and frame/TLB synchronization |
| 2 | `MICROS_LOCK_GRANT` | Grant table mutations and copy validation |
| 3 | `MICROS_LOCK_FUTEX` | Futex wait queue registration, wake, and timeout expiry |
| 4 | `MICROS_LOCK_RQ[0..7]` | Per-hart runqueue operations; locking two harts always acquires `min(a, b)` before `max(a, b)` |
| 5 | `MICROS_LOCK_PERF` | Leaf lock for perf sample ring and telemetry updates |

- Each hart tracks its held rank bitmask and held runqueue slot bitmask.
  Out-of-order acquisition or self-reentry increments `order_violations` and
  traps immediately in kernel runtime, making lock-order inversions impossible
  to hide.
- Every lock tracks atomic `acquisitions`, `contentions`, and `max_spins`
  exposed read-only via `MICROS_SCHED_CONTROL_LOCKSTAT = 9` /
  `MICROS_SCHED_MESSAGE_LOCKSTAT = 0x0007000aU` and `/proc/lockstat`
  (preserving strict acyclic `App -> VFS -> SCHED -> Kernel`).

### 2. True BKL-Free Multi-Hart Fast Paths

When `micros_smp_is_active()` is true, `kernel/trap/trap.c` dispatches hot
user traps concurrently across all harts **without** acquiring
`MICROS_LOCK_KERNEL`:

1. **`MICROS_THREAD_CONTROL_GETCPU` (`sched_getcpu`)**: completely lock-free,
   reading the logical hart slot (`0..online_harts-1`) directly from the
   hart-local `struct micros_hart *`.
2. **`MICROS_THREAD_CONTROL_GET_AFFINITY` (self)**: acquires only
   `MICROS_LOCK_RQ[hart_slot]` to read the caller's effective CPU affinity mask.
3. **Uncontended private `MICROS_THREAD_CONTROL_FUTEX_WAKE`**: validates the
   user futex address under `MICROS_LOCK_MM` and checks the futex table under
   `MICROS_LOCK_FUTEX`; when no waiter is registered for that private futex
   key, returns `0` immediately without touching `MICROS_LOCK_KERNEL`.
4. **Non-preempting per-hart local timer tick**: acquires only
   `MICROS_LOCK_RQ[hart_slot]` (and leaf `MICROS_LOCK_PERF` if sampling) when
   the running thread still has remaining quantum, is allowed on `hart_slot`,
   has no pending reschedule or higher-priority runnable peer, no futex
   timeout waiters are armed, and no PM timer is due on the boot hart.

All BKL-free completions increment `bkl_bypass_syscalls`,
`bkl_bypass_futex_wakes`, and `bkl_bypass_timers` in `/proc/lockstat`.

### 3. Per-Thread & Per-Process CPU Affinity

- Add `uint64_t cpu_affinity_mask` to `struct micros_thread` and
  `uint64_t default_cpu_affinity` to `struct micros_process` (`0` = canonical
  unrestricted all-online-harts default, preserving zero-initialized object
  and baseline-resource invariants).
- Affinity is inherited automatically across `fork()`, `spawn()`, `execve()`,
  and `pthread_create()` (`MICROS_THREAD_CONTROL_CREATE`).
- `micros_smp_select_target_hart_for_mask`, `micros_smp_select_idle_hart`,
  `micros_smp_select_steal_candidate_filtered`, `micros_smp_notify_runnable_thread`,
  `micros_smp_dispatch_pending_work`, and `micros_scheduler_select_user_return`
  all enforce `cpu_affinity_mask`:
  - Work-stealing never steals a thread onto a disallowed hart.
  - Setting affinity (`MICROS_THREAD_CONTROL_SET_AFFINITY = 11` for self,
    `MICROS_PM_CONTROL_SET_AFFINITY = 28` / `MICROS_PM_CONTROL_GET_AFFINITY = 29`
    via `PM` `MICROS_PM_MESSAGE_AFFINITY = 0x00010027U` for target PIDs)
    validates `(mask & online_slot_mask) != 0` (`EINVAL` otherwise), enforces
    PID-namespace visibility and `euid == 0 || caller.euid == target.euid || caller.ruid == target.euid`
    (`EPERM` / `ESRCH`), and immediately migrates any thread currently assigned
    to a disallowed hart via pair-locked runqueue transfer (`min`, `max`) plus
    reschedule IPI.
  - User return hard-checks affinity before `sret`, guaranteeing a thread never
    executes user instructions on a disallowed hart.

### 4. Public POSIX Surface, `/lib/crt0.elf`, and `/bin/taskset`

- Extend `include/posix/sched.h` with `cpu_set_t`, `CPU_SETSIZE`, `CPU_ZERO`,
  `CPU_SET`, `CPU_CLR`, `CPU_ISSET`, `CPU_COUNT`, `sched_getcpu(void)`,
  `sched_setaffinity(pid_t, size_t, const cpu_set_t *)`, and
  `sched_getaffinity(pid_t, size_t, cpu_set_t *)`.
- Export `sched_getcpu`, `sched_setaffinity`, and `sched_getaffinity` in
  `/lib/crt0.elf`.
- Add pure-POSIX `/bin/taskset` to `/bin/tutils` (expanding `/bin` from `178`
  to `179` utilities), supporting hex masks, `-c` CPU lists/ranges/strides,
  `-p <pid>` inspect/modify, and command execution with inherited affinity.

## Consequences

- Multi-hart `micros` achieves real BKL-free parallel execution on hot syscalls,
  uncontended pthread mutex wakes, and local timer ticks under an enforced,
  deadlock-free lock hierarchy visible in `/proc/lockstat`.
- Workloads and administrators can pin threads and process trees to specific
  RISC-V64 harts via `<sched.h>` or `/bin/taskset`, with deterministic hardware
  verification on 4-hart QEMU.
