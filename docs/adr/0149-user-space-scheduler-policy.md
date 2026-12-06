# ADR-0149: User-Space Scheduler Policy Server (SCHED) and Kernel Control ABI

- Status: Accepted
- Date: 2026-12-06
- Advances: Milestone 7 / Step 16 (`Node S`, `SOM-02`)

## Context

Under [ADR-0026](0026-minix-baseline-kernel-scheduler.md), the `micros` kernel
implements MINIX's priority-queue scheduling mechanism (`16` priority levels
`0..15`, independent `runtime_flags` including `MICROS_THREAD_RTS_NO_QUANTUM`,
elapsed counter-tick accounting, and `micros_thread_install_policy()`), while
temporarily using fixed-priority kernel round-robin renewal as a staged policy
substitution (`SOM-02`).

With [ADR-0148](0148-data-store-service-registry.md) (`Node R`: DS service
registry) merged, Milestone 7 advances to `Node S`: separating scheduling
policy into an unprivileged-IPC user-space `SCHED` server (modeled on MINIX
`servers/sched`) that publishes its endpoint via DS, performs policy takeover,
handles asynchronous `NO_QUANTUM` notifications with MINIX priority decay and
quantum renewal, performs periodic `balance_queues()` priority promotion, and
preserves failure agreement back to kernel round-robin if `SCHED` detaches or
fails.

## Decision

### 1. Kernel mechanism vs. user-space policy boundary

- The kernel retains ready queues, elapsed-tick accounting, context switching,
  and next-thread selection.
- Each `micros_thread` carries two bounded mechanism flags:
  - `bool sched_managed`: false by default (kernel bootstrap round-robin
    renewal). Core services (`bootstrap-launcher`, `SCHED` itself, and
    unmanaged threads) never depend on `SCHED` to run, preventing policy-server
    self-deadlock.
  - `bool sched_event_queued`: deduplicates pending `NO_QUANTUM` events per
    thread so the bounded `MICROS_PROCESS_CAPACITY` event ring cannot overflow
    for live v0.1 single-threaded processes.
- On U-mode trap return (`select_user_return`, and after captured blocking
  IPC syscalls in `trap_handle_user_ecall` where `hart->current_thread` was
  cleared before return selection), when `SCHED` is attached and the outgoing
  thread has `sched_managed && remaining_counter_ticks == 0 && (runtime_flags
  & (MICROS_THREAD_RTS_INACTIVE | MICROS_THREAD_RTS_NO_QUANTUM)) == 0`, the
  kernel:
  1. compacts stale dead/unmanaged entries if the ring is full, failing closed
     to fallback rather than stalling a live thread if space cannot be secured;
  2. prepares `MICROS_KERNEL_EVENT_SCHED_NO_QUANTUM` (`0x10`) notification for
     `SCHED` via `micros_ipc_prepare_kernel_notification()`;
  3. sets `MICROS_THREAD_RTS_NO_QUANTUM` (dequeuing the thread if runnable)
     and enqueues one `struct micros_sched_quantum_event` (32 bytes);
  4. commits the notification.
- Periodic balance ticks (`MICROS_KERNEL_EVENT_SCHED_BALANCE`, `0x20`) advance
  on U-mode timer interrupts (consumed in `select_user_return` **after**
  quantum-exhaustion handling so `NO_QUANTUM` always precedes `BALANCE`),
  S-mode idle timer interrupts, and deadline-expired `select_user_return`
  boundaries (preventing syscall-heavy workloads from starving balance ticks).
- **Failure agreement**: if kernel notification preparation fails because
  `SCHED`'s endpoint is dead/closing/unauthorized (or `SCHED` invokes
  `MICROS_SCHED_CONTROL_DETACH`), the kernel atomically detaches `SCHED`,
  clears `sched_managed` and `sched_event_queued` on all live threads, refills
  zeroed quanta, and clears `MICROS_THREAD_RTS_NO_QUANTUM` (converting a
  current thread with `RTS_NO_QUANTUM` to `RTS_PREEMPTED` so return planning
  re-enqueues it safely) so threads resume smoothly under kernel round-robin.
- **Single-thread identity staging (refines [ADR-0026](0026-minix-baseline-kernel-scheduler.md))**:
  while `micros_thread` keeps scheduling metadata distinct from `micros_process`
  and `SCHED_CONTROL` verifies `live_thread_count == 1`, protocol/control
  version `1` names targets by generation-safe `micros_endpoint_t` for v0.1 /
  Milestone 7 single-threaded processes. When multithreading (`SOM-08`) lifts
  the one-thread-per-process limit, `SCHED_CONTROL` and `SCHED` IPC bump to
  version `2` carrying explicit generation-safe thread handles.
- **Bootstrap seal and PM exit coordination**: `MICROS_SCHED_CONTROL_SET_POLICY`
  is gated on `MICROS_BOOTSTRAP_PHASE_SEALED` (matching `bootstrap_control_core`
  policy checks), resolves target endpoints via `micros_endpoint_resolve_active()`
  (mapping `SOURCE_ONLY` to `ENDPOINT_CLOSING` and `RESERVED` to `DEAD_ENDPOINT`),
  and clears any stale queued event for the target thread on policy install.
  Dynamic PM-spawned applications managed by `SCHED` exit cleanly via
  `PM_CONTROL_EXIT_BEGIN` (`blocked_exit_thread_is_valid` accepts valid managed
  priority/quantum and `RTS_NO_QUANTUM`, clearing `RTS_NO_QUANTUM` and
  `sched_managed` on commit).

### 2. Narrow kernel control syscall (`MICROS_SYSCALL_ABI_SCHED_CONTROL = 16`)

- Privilege profile: `MICROS_PRIVILEGE_PROFILE_SCHED = 9` (`"SCHED"`), with
  `operations = RECEIVE | CALL | REPLY | REPLY_RECEIVE`,
  `call_targets = BOOTSTRAP_LAUNCHER` (plus optional `DS`),
  `send_targets = 0`, `notify_targets = 0`, and
  `kernel_operations = MICROS_KERNEL_OPERATION_SCHED_CONTROL` (`0x10`).
- Supported commands (`include/micros/sched.h`):
  - `MICROS_SCHED_CONTROL_ATTACH` (`1`, `a1 = balance_interval_ticks`): binds
    the calling active `SCHED` process (which must run at priority `< 5`) as
    the active policy server.
  - `MICROS_SCHED_CONTROL_SET_POLICY` (`2`, `a1 = target_endpoint`,
    `a2 = priority`, `a3 = quantum_counter_ticks`, `a4 = flags`): gated on
    `MICROS_BOOTSTRAP_PHASE_SEALED`, resolves `target_endpoint` via
    `micros_endpoint_resolve_active()`, rejects targeting `SCHED` itself or
    the bootstrap launcher, sets/clears `sched_managed` (`MANAGE`/`UNMANAGE`),
    invokes `micros_thread_install_policy()`, and purges any stale queued
    `NO_QUANTUM` event for `target_endpoint`.
  - `MICROS_SCHED_CONTROL_POLL_EVENT` (`3`, `a1 = user_buffer`,
    `a2 = sizeof(struct micros_sched_quantum_event)`): failure-atomically
    resolves all writable spans (at most two 4 KiB pages) before writing the
    head `NO_QUANTUM` event into `SCHED`'s buffer and popping it; returns
    `MICROS_SYSCALL_ABI_STATE` when empty or `MICROS_SYSCALL_ABI_MEMORY_FAULT`
    without popping on read-only/unmapped user addresses.
  - `MICROS_SCHED_CONTROL_DETACH` (`4`): cleanly detaches `SCHED` and returns
    all managed threads to kernel round-robin.

### 3. User-space `SCHED` server protocol (`include/micros/sched.h`)

`SCHED` runs as a standalone freestanding user-space service ELF
(`micros-sched-service.elf`, resident budget `32` pages, `-Wframe-larger-than=1792`),
uses message namespace `0x00070001..0x00070005` (protocol version `1`), and
publishes `"service.sched"` (`MICROS_DS_TYPE_ENDPOINT`, `MICROS_DS_FLAG_PUBLIC`)
to DS immediately after `ATTACH`:

| Message | Value | Purpose |
| --- | --- | --- |
| `MICROS_SCHED_MESSAGE_START` | `0x00070001` | Policy takeover (`target_endpoint`, `max_priority`, `initial_priority`, `quantum_ticks`) |
| `MICROS_SCHED_MESSAGE_STOP` | `0x00070002` | Release process back to kernel scheduling and remove from `SCHED` |
| `MICROS_SCHED_MESSAGE_SET_NICE` | `0x00070003` | Adjust managed process priority (`max_priority`, `current_priority`, optional quantum) |
| `MICROS_SCHED_MESSAGE_QUERY` | `0x00070004` | Inspect managed process policy and counters (`no_quantum_count`, `balance_boost_count`) |
| `MICROS_SCHED_MESSAGE_RESULT` | `0x00070005` | Uniform 48-byte typed response payload |

#### 48-byte IPC payload layout (little-endian, reserved bytes zero)

- `START`: `[0..3]` version, `[4..7]` flags (0), `[8..11]` target_endpoint,
  `[12]` max_priority, `[13]` initial_priority, `[14..15]` zero,
  `[16..23]` quantum_ticks, `[24..47]` zero.
- `STOP`: `[0..3]` version, `[4..7]` flags (0), `[8..11]` target_endpoint,
  `[12..47]` zero.
- `SET_NICE`: `[0..3]` version, `[4..7]` flags (0), `[8..11]` target_endpoint,
  `[12]` new_max_priority, `[13]` new_priority, `[14..15]` zero,
  `[16..23]` quantum_ticks (`0` keeps existing quantum), `[24..47]` zero.
- `QUERY`: `[0..3]` version, `[4..7]` flags (0), `[8..11]` target_endpoint,
  `[12..47]` zero.
- `RESULT`: `[0..3]` version, `[4..7]` request_type, `[8..11]` result
  (`int32_t`), `[12]` max_priority, `[13]` current_priority, `[14..15]` zero,
  `[16..23]` quantum_ticks, `[24..31]` no_quantum_count,
  `[32..39]` balance_boost_count, `[40..47]` zero.

#### MINIX policy algorithms

- **O(1) slot table + dense active list**: indexed directly by endpoint slot
  with exact endpoint generation matching; periodic balancing iterates only
  actively managed slots (`O(N_managed)`).
- **Priority decay (`do_noquantum`)**: when `current_priority < 15`, increment
  `current_priority` by `1` (lower urgency), increment `no_quantum_count`, and
  renew quantum via `SCHED_CONTROL_SET_POLICY`.
- **Priority balance (`balance_queues`)**: on `MICROS_KERNEL_EVENT_SCHED_BALANCE`,
  for every active managed slot with `current_priority > max_priority`,
  decrement `current_priority` by `1` (higher urgency), increment
  `balance_boost_count`, and push the updated priority via
  `SCHED_CONTROL_SET_POLICY`.
- **Authorization**: only the configured controller endpoint (PM / future RS)
  may issue `START`, `STOP`, or `SET_NICE`; any authorized caller may `QUERY`.
  Managed priorities are bounded to `[MICROS_SCHED_USER_PRIORITY_MIN (5) .. 15]`
  so managed processes cannot preempt `SCHED` (priority `4`).

## Consequences

- User-space scheduling policy (`SOM-02`) is decoupled cleanly from the kernel
  scheduler mechanism while preserving 100% compatibility with v0.1 and
  existing Milestone 1-6 gates.
- `SCHED` consumes DS (`Node R`) dynamically via `"service.sched"`, directly
  validating the `R --> S` dependency edge on real RISC-V64 QEMU (`test-qemu-sched`).
- RS (`Node T`) can later adopt `SCHED` and DS cleanly without kernel policy changes.

## References

- [ADR-0026](0026-minix-baseline-kernel-scheduler.md)
- [ADR-0037](0037-kernel-origin-ipc-notification-injection.md)
- [ADR-0148](0148-data-store-service-registry.md)
- [Development DAG](../architecture/development-dag.md)
- [Staged-Omission Manifest](../research/posix-staged-omission-manifest.md)
