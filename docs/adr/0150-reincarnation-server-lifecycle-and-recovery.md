# ADR-0150: Reincarnation Server (RS) Service Lifecycle, Heartbeat, and Recovery Control Plane

- Status: Accepted
- Date: 2026-12-06
- Advances: Milestone 7 / Step 16 (`Node T`, `SOM-01`, `SOM-27` foundation)

## Context

With [ADR-0148](0148-data-store-service-registry.md) (`Node R`: DS service
registry) and [ADR-0149](0149-user-space-scheduler-policy.md) (`Node S`:
user-space `SCHED` policy server) merged, Milestone 7 advances to its closing
node, `Node T`: the Reincarnation Server (`RS`), modeled on MINIX `servers/rs`
and SEF lifecycle coordination.

Before `Node T`, static bootstrap services were launched once by the sealed
bootstrap launcher with fatal failure on service loss, and no control-plane
server coordinated service identity rotation, DS stale-endpoint invalidation,
SCHED policy transfer, heartbeat monitoring, bounded crash-loop restarts, or
dependency restart notifications. Under `docs/roadmap.md`, `RS` must deliver:

1. dynamic service identity changes that invalidate stale endpoints;
2. controlled dependency restart notifications;
3. injected restart tests that preserve or explicitly discard service state
   according to each service's declared contract; and
4. zero reintroduction of bootstrap-only kernel authority.

## Decision

### 1. Privilege profile and zero-kernel-privilege boundary

- Add canonical privilege profile `MICROS_PRIVILEGE_PROFILE_RS = 10` (`"RS"`):
  - `operations = RECEIVE | CALL | REPLY | REPLY_RECEIVE | NOTIFY`;
  - `call_targets = BOOTSTRAP_LAUNCHER` plus optional `DS`, `SCHED`, `PM`, and
    `VFS`;
  - `send_targets = 0`;
  - `notify_targets != 0`, excluding `BOOTSTRAP_LAUNCHER` and `RS` itself;
  - `kernel_operations = 0`.
- `RS` introduces **zero new kernel syscalls** and **zero kernel privileges**.
  The static bootstrap launcher remains sealed and irreversibly revoked after
  bootstrap completion.
- `RS` acts as the control-plane controller of `DS` (`REPLACE_OWNER` /
  `PURGE_OWNER`) and `SCHED` (`START` / `STOP`), as planned in ADR-0148 and
  ADR-0149.
- When `DS` and/or `RS` profiles are installed in the endpoint registry,
  `MICROS_PRIVILEGE_PROFILE_APPLICATION` may include optional `DS` and/or `RS`
  call targets (validated identically in `bootstrap_manifest_profiles.c` and
  `pm_control_validation.c`) so dynamically spawned services/applications can
  report SEF readiness/heartbeats to `RS` and retrieve state from `DS`.

### 2. Service lifecycle model and state recovery contracts

- `RS` manages up to `MICROS_RS_SERVICE_CAPACITY = 32` named services (labels
  `1..31` ASCII bytes `[A-Za-z0-9._-]`) indexed in `O(1)` by open-addressed hash
  table on label, `O(1)` reverse lookup by process slot, and an `O(N_active)`
  dense active list for heartbeat sweeps, plus up to
  `MICROS_RS_DEPENDENCY_CAPACITY = 64` densely packed dependency subscriptions
  (automatically purged when a managed subscriber endpoint crashes or goes
  `DOWN`).

Each managed service slot tracks:

- `state`: `EMPTY`, `STARTING`, `RUNNING`, `RESTARTING`, `STOPPED`, `FAILED`;
- `endpoint`: current exact-generation kernel endpoint (`micros_endpoint_t`);
- `instance_id`: monotonically increasing incarnation counter (`1, 2, ...`);
- `state_policy`:
  - `MICROS_RS_POLICY_DISCARD` (`0`): on restart/recovery, `RS` explicitly
    discards `"state.<label>"` in `DS` and resets `checkpoint = 0` so the new
    incarnation starts cleanly without stale state;
  - `MICROS_RS_POLICY_PRESERVE` (`1`): `RS` persists `"state.<label>"`
    (`MICROS_DS_TYPE_U64`, `MICROS_DS_FLAG_PUBLIC`, owned by `RS`) in `DS`
    across `READY`/`HEARTBEAT` updates and preserves it intact across restarts
    so the reincarnated instance restores its exact checkpoint;
- `max_restarts` (`0..16`) and `restart_count`: crash-loop protection; if a
  crash or hang exceeds `max_restarts`, `RS` purges DS/SCHED state, transitions
  the service to `MICROS_RS_STATE_FAILED`, and notifies dependencies with
  `MICROS_RS_EVENT_FAILED`;
- optional `SCHED` policy (`sched_max_priority`, `sched_initial_priority`,
  `sched_quantum_ticks`) applied on startup and transferred to the new
  generation on every restart;
- optional heartbeat watchdog (`heartbeat_limit`, `missed_heartbeats`).

### 3. IPC protocol (`include/micros/rs.h`, `0x00080001..0x00080009`)

`RS` runs as a standalone freestanding RISC-V64 service ELF
(`micros-rs-service.elf`, resident budget `48` pages,
`-Wframe-larger-than=1792`), publishes `"service.rs"` (`MICROS_DS_TYPE_ENDPOINT`,
`MICROS_DS_FLAG_PUBLIC`) in `DS` at startup, and serves version-`1` 48-byte
typed IPC messages:

| Message | Value | Caller | Purpose |
| --- | --- | --- | --- |
| `MICROS_RS_MESSAGE_UP` | `0x00080001` | Admin | Register service label, initial endpoint, state policy, restart bound, optional SCHED policy, and heartbeat limit (`STARTING`) |
| `MICROS_RS_MESSAGE_READY` | `0x00080002` | Live instance | SEF readiness handshake (`instance_id`, `init_status`, optional checkpoint) -> `RUNNING`, DS publication, SCHED start, dependency notify (`UP`/`RESTART`) |
| `MICROS_RS_MESSAGE_HEARTBEAT` | `0x00080003` | Live instance | Reset `missed_heartbeats = 0` and optionally update checkpoint (persisted to DS `"state.<label>"`) |
| `MICROS_RS_MESSAGE_CRASH_REPORT` | `0x00080004` | Admin | Report/inject crash of exact `crashed_endpoint` with optional `replacement_endpoint`: purges old DS owner, stops old SCHED policy, applies `PRESERVE` vs `DISCARD`, rotates to new generation or transitions to `FAILED` if `restart_count > max_restarts` |
| `MICROS_RS_MESSAGE_HEARTBEAT_TICK` | `0x00080005` | Admin | Advance watchdogs on all `RUNNING` services (`O(N_active)`): hung services (`missed >= heartbeat_limit`) are purged and moved to `RESTARTING` (or `FAILED`) |
| `MICROS_RS_MESSAGE_DOWN` | `0x00080006` | Admin | Stop service cleanly: `SCHED STOP`, unpublish `"service.<label>"` and `"state.<label>"` in DS, purge old owner, notify `MICROS_RS_EVENT_DOWN`, mark `STOPPED` |
| `MICROS_RS_MESSAGE_SUBSCRIBE_DEP` | `0x00080007` | Any client | Subscribe calling endpoint to lifecycle notifications (`UP`, `RESTART`, `DOWN`, `FAILED`) for a service label or wildcard `"*"` |
| `MICROS_RS_MESSAGE_QUERY` | `0x00080008` | Any caller | Read-only inspection of state, current endpoint, instance ID, restart count, policy, missed heartbeats, and checkpoint |
| `MICROS_RS_MESSAGE_RESULT` | `0x00080009` | RS | Uniform 48-byte typed response |

Label strings are passed via non-transitive exact-direction `READ` grants
validated and copied through `micros_runtime_grant_copy_from()` before any
state mutation. All unused/reserved trailing payload bytes must be zero.

| Message | Exact 48-byte little-endian payload layout |
| --- | --- |
| `MICROS_RS_MESSAGE_UP` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] label_grant`, `[12..15] label_len`, `[16..19] initial_endpoint`, `[20] state_policy`, `[21] max_restarts`, `[22] sched_max_prio`, `[23] sched_init_prio`, `[24..31] sched_quantum`, `[32..35] heartbeat_limit`, `[36..47] zero` |
| `MICROS_RS_MESSAGE_READY` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] instance_id`, `[12..15] init_status`, `[16..23] initial_checkpoint`, `[24..47] zero` |
| `MICROS_RS_MESSAGE_HEARTBEAT` | `[0..3] version=1`, `[4..7] flags` (`0` or `MICROS_RS_HEARTBEAT_FLAG_CHECKPOINT`), `[8..11] instance_id`, `[12..15] zero`, `[16..23] checkpoint`, `[24..47] zero` |
| `MICROS_RS_MESSAGE_CRASH_REPORT` | `[0..3] version=1`, `[4..7] reason` (`1..3`), `[8..11] label_grant`, `[12..15] label_len`, `[16..19] crashed_endpoint`, `[20..23] replacement_endpoint`, `[24..47] zero` |
| `MICROS_RS_MESSAGE_HEARTBEAT_TICK` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ticks` (`1..64`), `[12..47] zero` |
| `MICROS_RS_MESSAGE_DOWN` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] label_grant`, `[12..15] label_len`, `[16..47] zero` |
| `MICROS_RS_MESSAGE_SUBSCRIBE_DEP` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] label_grant`, `[12..15] label_len` (`"*"` or service label), `[16..47] zero` |
| `MICROS_RS_MESSAGE_QUERY` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] label_grant`, `[12..15] label_len`, `[16..47] zero` |
| `MICROS_RS_MESSAGE_RESULT` | `[0..3] version=1`, `[4..7] request_type`, `[8..11] result` (`int32_t`), `[12] state`, `[13] state_policy`, `[14] restart_count`, `[15] missed_heartbeats`, `[16..19] endpoint`, `[20..23] instance_id`, `[24..31] checkpoint`, `[32..35] aux0` (restart flag / triggered count / dependency count), `[36..47] zero` |

To prevent cross-process DS key squatting on `"state.<label>"` and guarantee
authoritative rollback of `"service.<label>"` (which is published with owner
`svc->endpoint`), `RS` issues `DS_PUBLISH` for `"state.<label>"` with
`MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_REPLACE_OWNER` (`target_owner = RS`)
and issues `DS_UNPUBLISH` with `MICROS_DS_FLAG_REPLACE_OWNER`.

### 4. Recovery and failure atomicity

- Stale `CRASH_REPORT`, `READY`, or `HEARTBEAT` calls referencing an old
  endpoint generation or mismatched `instance_id` are rejected without mutating
  active service state.
- On service identity rotation (`old_ep -> new_ep`):
  1. `SCHED STOP(old_ep)` releases the dead generation (ignoring `DEAD_ENDPOINT`
     / `NOT_FOUND`);
  2. `DS PURGE_OWNER(old_ep)` removes all keys owned by the dead generation;
  3. under `MICROS_RS_POLICY_DISCARD`, `DS UNPUBLISH("state.<label>")` removes
     prior state and resets `checkpoint = 0`; under `MICROS_RS_POLICY_PRESERVE`,
     RS retains its `"state.<label>"` checkpoint and returns it to the new
     incarnation on `READY`;
  4. `DS PUBLISH("service.<label>", new_ep, PUBLIC | REPLACE_OWNER)` atomically
     invalidates stale endpoint references and delivers asynchronous DS
     subscription notifications;
  5. `SCHED START(new_ep, ...)` applies scheduling policy to the replacement
     generation;
  6. RS delivers asynchronous `MICROS_RS_EVENT_RESTART` notifications to all
     matching dependency subscribers.
- Non-admin callers attempting `UP`, `DOWN`, `CRASH_REPORT`, or
  `HEARTBEAT_TICK` are rejected with `MICROS_RS_RESULT_ACCESS`.

## Consequences

- Completes Milestone 7 (`Node R` DS + `Node S` SCHED + `Node T` RS) with a
  coherent, zero-kernel-privilege user-space resilient control plane.
- Real RISC-V64 QEMU gate (`test-qemu-rs`) proves dynamic process spawning and
  destruction through `PM_CONTROL` + `VM_CONTROL` with real kernel endpoint
  rotation across 4 distinct dynamically spawned and reaped worker processes
  plus stale-endpoint rejection, real `DS` publication/purge/notification, real
  `SCHED` policy transfer, both `PRESERVE` and `DISCARD` restart contracts,
  heartbeat watchdog detection, crash-loop `FAILED` bounds, and sealed
  bootstrap integrity.
- Later milestones (`SOM-05` storage drivers, `SOM-27` production shutdown) can
  plug directly into `RS`, `DS`, and `SCHED` without adding bootstrap privileges.

## References

- [ADR-0043](0043-static-bootstrap-launcher.md)
- [ADR-0050](0050-post-handoff-elf-spawn.md)
- [ADR-0148](0148-data-store-service-registry.md)
- [ADR-0149](0149-user-space-scheduler-policy.md)
- [Development DAG](../architecture/development-dag.md)
- [Roadmap](../roadmap.md)
- [Staged-Omission Manifest](../research/posix-staged-omission-manifest.md)
