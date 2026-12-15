# ADR-0253: BKL-Free Kernel GRANT and Fast-Path IPC SMP Concurrency

- Status: Accepted
- Date: 2026-12-15
- Deciders: micros maintainers
- Related ADRs: [ADR-0204](0204-multi-hart-smp-microkernel-foundation.md), [ADR-0205](0205-kernel-scheduled-threads-and-multi-hart-pthreads.md), [ADR-0249](0249-fine-grained-smp-locks-and-cpu-affinity.md)

## Context

[ADR-0249](0249-fine-grained-smp-locks-and-cpu-affinity.md) introduced a
rank-ordered SMP kernel lock hierarchy (`kernel(0) < mm(1) < grant(2) <
futex(3) < rq0..7(4) < perf(5)`), `/proc/lockstat`, and BKL-free fast paths
for `THREAD_CONTROL` (`GETCPU`, `GET_AFFINITY`, uncontended private
`FUTEX_WAKE`) and non-boot-hart local timer ticks.

However, in a microkernel where every POSIX system call crosses isolated
user-space services (`VFS`, `MFS`, `BLK`, `NET`, `VM`, `PM`, `TTY`), the true
hot paths are **checked memory grants** (`GRANT_CREATE`, `GRANT_REVOKE`,
`GRANT_COPY_FROM`, `GRANT_COPY_TO`, `GRANT_VALIDATE`) and **non-blocking or
immediately-completing IPC** (`NOTIFY`, `REPLY`, `SENDNB`, immediate `SEND`,
and immediate pending-notification `RECEIVE`). All of those still acquired
`MICROS_LOCK_DOMAIN_KERNEL` (the Big Kernel Lock) in `kernel/trap/trap.c`,
serializing multi-hart service traffic.

## Decision

1. **Extend the Rank-Ordered SMP Lock Hierarchy and `/proc/lockstat` (`MICROS_LOCKSTAT_VERSION = 2`)**:
   - Add `MICROS_LOCK_DOMAIN_IPC` at rank `MICROS_LOCK_RANK_IPC = 3` (equal to
     `MICROS_LOCK_RANK_FUTEX = 3`; the lock-order validator forbids nesting
     distinct non-RQ locks at the same rank, guaranteeing `IPC` and `FUTEX`
     can never nest or deadlock).
   - Strict global acquisition order across all harts:
     `KERNEL (0) < MM (1) < GRANT (2) < {FUTEX, IPC} (3) < RQ[0..7] (4, ascending slot) < PERF (5)`.
   - Add `bkl_bypass_grants` and `bkl_bypass_ipc` counters to
     `struct micros_lockstat_snapshot` (`528` bytes) and expose `ipc` plus both
     counters in `/proc/lockstat`.

2. **BKL-Free Direct `GRANT` Fast Path (`micros_grant_try_bkl_free_ecall`)**:
   - Active strictly when `micros_smp_is_active()` and post-bootstrap-seal
     (`bootstrap->phase == SEALED`, `handoff->phase == HANDED_OFF`,
     `ledger->phase == HANDED_OFF`), leaving single-hart v0.1 paths untouched.
   - Falls back cleanly to the BKL path whenever the calling thread is traced
     (`syscall_trace_flags != 0`), has a pending signal frame, is quiesced,
     encounters an invariant error, or touches the TTY UART device leaf (whose
     validation acquires scratch `MM` internally).
   - `GRANT_CREATE` and `GRANT_REVOKE` execute under `MICROS_LOCK_DOMAIN_GRANT`
     (rank 2), re-verifying caller liveness and quiesce state under the lock.
   - `GRANT_COPY_FROM`, `GRANT_COPY_TO`, and `GRANT_VALIDATE` execute under
     `MICROS_LOCK_DOMAIN_MM` (rank 1) -> `MICROS_LOCK_DOMAIN_GRANT` (rank 2),
     re-verifying caller state, resolving grant authority, translating both
     Sv39 spans via lock-free `micros_user_address_space_translate()`, and
     completing the `<= 4 KiB` copy linearly without acquiring `KERNEL`.
   - Synchronize every BKL-side grant/endpoint/MM mutation and reader:
     `grant_copy.c` (`KERNEL -> GRANT` on BKL copy, `MM -> GRANT` on BKL-free
     copy/validate), `grant_ext_syscall.c` (`GRANT` held across non-TTY
     `VSAFECOPY`), `vm_handoff_syscall_{load,release,exec,freeze,fork}.c` (`MM`
     around frame-ownership + VM commits), `vm_dynamic_syscall.c` reclaim aging
     and eviction (`MM -> GRANT -> IPC` atomically across
     `target_page_is_reclaim_pinned_locked()` and leaf PTE clear, releasing
     `IPC` and `GRANT` before TLB shootdown), and `pm_control` endpoint
     preflight/publication/teardown + grant cancellation (`GRANT -> IPC -> RQ`).

3. **BKL-Free Fast-Path `IPC` (`kernel/ipc/ipc_fast_path.c`, `micros_ipc_try_bkl_free_ecall`)**:
   - Active strictly post-seal under SMP for non-blocking / immediately
     completing calls where the calling thread stays running on its own hart
     (no context switch, no detachment of `hart->current_thread`):
     - `MICROS_IPC_ABI_NOTIFY`: under `IPC (3)` (coalescing pending bitmask),
       or `IPC (3) -> RQ[target] (4)` when waking a blocked receiver (sending a
       reschedule sIPI if `target != self` after unlock).
     - `MICROS_IPC_ABI_REPLY`: snapshot 64-byte message under `MM (1)`, then
       under `IPC (3) -> RQ[caller] (4)` validate the reply token, stage
       delivery, wake the caller onto its runqueue, and send a remote sIPI.
     - `MICROS_IPC_ABI_SENDNB` and immediate `MICROS_IPC_ABI_SEND`: snapshot
       64-byte message under `MM (1)`, then under `IPC (3)` return
       `WOULD_BLOCK` immediately for `SENDNB` when no receiver is ready, or
       under `IPC (3) -> RQ[receiver] (4)` deliver and wake a waiting receiver.
     - Immediate `MICROS_IPC_ABI_RECEIVE`: when no kernel alarm is pending and
       a pending notification matches `source` + filter, acquire `MM (1) ->
       IPC (3)`, validate the writable user buffer, consume the notification,
       and commit the 64-byte message directly to the caller's buffer.
   - Falls back cleanly to the BKL path for blocking waits, `CALL`,
     `REPLY_RECEIVE`, traced/signaled/quiesced callers, pending alarms, or
     same-hart wakes of a strictly higher-priority thread (preserving exact
     priority preemption), and re-validates `target->scheduler_hart`, quiesce
     state (packed atomic 64-bit `(generation, refcount)` with release/acquire
     ordering), and `target_hart->accounting_owner` after acquiring
     `RQ[target]`.
   - Synchronize every BKL-side IPC/endpoint/filter/async/thread/runqueue
     mutation (`ipc_syscall.c`, `ipc_async_syscall.c`, `ipc_filter_syscall.c`,
     `ipc_filter_runtime.c`, `thread_control_syscall.c`, `scheduler_completion.c`,
     `scheduler_{interrupt,return,idle,context}.c`, `sched_control_syscall.c`,
     `pm_control_syscall_*.c`, single-victim locked `micros_smp_try_steal_for_hart`,
     and all post-seal kernel-notification injections in `irq_runtime.c`,
     `tty_interrupt.c`, `pm_control_runtime.c`, `vm_dynamic_syscall.c`, and
     `diagnostic_control.c`) under `MICROS_LOCK_DOMAIN_IPC` (rank 3) and
     ascending per-hart `RQ[0..7]` locks (rank 4).

## Consequences

- Multi-hart microkernel `GRANT` data transfers and non-blocking / immediate
  `IPC` operations execute concurrently with BKL-held syscalls on other harts.
- Every lock acquisition across the entire kernel obeys a strict total rank
  order (`0 < 1 < 2 < 3 < 4 (ascending slot) < 5`), making deadlock impossible
  and verifiable live via `order_violations 0` in `/proc/lockstat`.
- Single-hart v0.1 profiles experience zero behavioral or work-count change.
