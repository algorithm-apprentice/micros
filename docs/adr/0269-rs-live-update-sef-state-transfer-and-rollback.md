# ADR-0269: `RS` Live Update, SEF State Transfer, Hardware Policy Handoff, and Automatic Rollback

- Status: Accepted
- Date: 2026-12-22
- Refines: ADR-0150, ADR-0228, ADR-0254, ADR-0265

## Context

In [ADR-0150](0150-reincarnation-server-lifecycle-and-recovery.md),
[ADR-0228](0228-live-rs-self-healing-service-supervision.md),
[ADR-0254](0254-live-rs-core-service-reincarnation.md), and
[ADR-0265](0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md),
`micros` delivered crash detection, automatic reincarnation, and least-privilege
`DEVICE_CONTROL` / `IRQ_CONTROL` policy isolation across both static core
services and dynamic `RS`-supervised user-space hardware drivers
(`/sbin/virtio-rngd`). However, updating a running service still requires
tearing down the running instance (`service restart` or `service down` + `up`),
which discards in-memory runtime state and cannot roll back cleanly if a new
binary fails initialization, rejects transferred state, crashes, or hangs.

In MINIX 3, **Live Update (LU)** with **SEF State Transfer** (`service update`)
is the defining microkernel upgrade mechanism: a candidate replacement starts
alongside the live instance, the live instance reaches a quiescent point and
hands off its state (and hardware authority) while staying parked in memory,
and the system either commits atomically (with zero `DS` discovery gap and
zero crash-restart penalty) or rolls back automatically to the untouched live
instance.

## First-Principles Constraints

1. **Zero new kernel syscalls and strictly acyclic IPC graph**:
   Applications and dynamic `RS`-supervised drivers keep
   `PRIVILEGE_PROFILE_APPLICATION` (`CALL` only to `PM`, `VFS`, `VM`), and
   `App -> PM -> {VM, VFS, RS}`, `RS -> {DS, SCHED}` remains acyclic. All
   live-update state transfers use bounded direct grants through `PM` (`<= 4096`
   bytes per transfer, stored in `PM`'s static `coordinator->lu.state_buf` with
   zero kernel or service heap allocation).
2. **Exclusive MMIO/DMA handoff without DMA use-after-free**:
   `DEVICE_CONTROL` ([ADR-0265](0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md))
   enforces exclusive physical MMIO ownership. Therefore, `S_new` must wait in
   `LU_AWAIT` *before* mapping hardware MMIO, `S_old` quiesces and unmaps
   hardware *before* calling `LU_HANDOFF`, `RS` executes
   `RS_MESSAGE_UPDATE_TRANSFER` (revoking `S_old`'s policy, which also runs the
   kernel hardware quiesce barrier, then applying `new_hw_policy` to `S_new`),
   and on any abort/rollback `RS` revokes `S_new`'s policy and re-applies
   `S_old`'s original policy before `PM` wakes `S_old` with
   `PM_LU_OUTCOME_ROLLBACK`.
3. **Zero `DS` discovery gap on commit**:
   During `RS_MESSAGE_UPDATE_COMMIT`, `RS` publishes `DS` `"service.<label>"`
   pointing to `new_endpoint` (`DS_FLAG_REPLACE_OWNER`) *before* purging
   remaining keys owned by `old_endpoint`, so concurrent lookups never observe
   `DS_RESULT_NOT_FOUND`.
4. **Deterministic event-driven timeouts and clean retirement**:
   `PM` arms `coordinator->lu.deadline_ns` through the existing kernel monotonic
   timer sweep (`pm_coordinator_timer.c`, mirroring `shutdown_deadline_ns`).
   Wait/timeout rollback requires zero busy-polling or test sleeps. After
   `LU_COMMIT(1)`, `S_new` enters active service immediately, `PM` wakes `S_old`
   with `PM_LU_OUTCOME_COMMITTED` to exit cleanly, reaps `S_old` silently (zero
   crash report, zero `restart_count` increment, `update_count` incremented),
   and replies `PM_RESULT_OK` to the admin `service update` caller once `S_old`
   is retired (with a bounded force-kill fallback if `S_old` fails to exit).
5. **Fail-closed authentication and rollback**:
   - `PM_SERVICE_OP_UPDATE` requires `euid == 0` in the root namespaces
     (`pid_ns == 0 && mnt_ns == 0 && net_ns == 0`) and rejects self-updates
     (`caller == slot->current_process`).
   - `PM_SERVICE_LU_FLAG_STATELESS` is rejected (`PM_RESULT_STATE` /
     `RS_RESULT_STATE`) on hardware-policy services because exclusive MMIO/DMA
     ownership requires cooperative `S_old` quiesce and unmap before handoff.
   - `PM_SERVICE_OP_LU_AWAIT` and `PM_SERVICE_OP_LU_COMMIT` accept calls
     strictly from the exact live `lu.candidate_process` handle.
   - `PM_SERVICE_OP_LU_HANDOFF` and `PM_SERVICE_OP_LU_REFUSE` accept calls
     strictly from the exact live `lu.old_process` handle.
   - Any spawn failure, candidate crash, explicit rejection (`LU_COMMIT(0)`),
     old-instance refusal (`LU_REFUSE`), state-size mismatch, `RS` backend
     failure, or deadline timeout aborts the update: `PM` executes
     `RS_MESSAGE_UPDATE_ABORT` and terminates/reaps `S_new` synchronously while
     `S_new` remains parked in `CALL(PM)` (eliminating SMP MMIO teardown races),
     restores `S_old`'s hardware policy and `RS_STATE_RUNNING`, and wakes
     parked `S_old` with `PM_LU_OUTCOME_ROLLBACK`.

## Decision

### 1. `RS` Live-Update Protocol Extensions (`include/micros/rs.h`, `servers/rs/`)

- Add `RS_STATE_UPDATING = 6` to `enum rs_service_state`.
- Add `RS_EVENT_UPDATE = UINT64_C(0x00000010)` dependency notification event.
- Add `RS_LU_FLAG_HW_POLICY = UINT32_C(0x00000001)` and
  `RS_LU_FLAG_STATELESS = UINT32_C(0x00000002)`.
- Replace `uint16_t reserved0` in `struct rs_service_info` with
  `uint16_t update_count` (preserving `sizeof(struct rs_service_info) == 64`
  and ABI version `1`), and expose `(uint32_t)svc->update_count` in
  `RS_MESSAGE_RESULT` `payload[36..39]`.
- Add four admin-only (`PM`) message types:
  1. `RS_MESSAGE_UPDATE_BEGIN (0x0008000c)`: validates `RUNNING`,
     `old_endpoint == svc->endpoint`, canonical unbound `new_endpoint`, and
     optional `rs_hw_policy`; transitions `svc->state = RS_STATE_UPDATING` and
     stages `update_endpoint`/`update_hw_policy` without disturbing `S_old`.
  2. `RS_MESSAGE_UPDATE_TRANSFER (0x0008000d)`: revokes `hw_policy` from
     `old_endpoint` and applies `update_hw_policy` to `new_endpoint` (restoring
     `old_endpoint` on backend failure).
  3. `RS_MESSAGE_UPDATE_COMMIT (0x0008000e)`: performs deferred HW transfer if
     stateless, publishes `DS` `"service.<label>" -> new_endpoint`
     (`REPLACE_OWNER`), starts `SCHED` on `new_endpoint`, stops `SCHED` on
     `old_endpoint`, purges `old_endpoint`'s remaining `DS` keys, binds
     `new_endpoint`, increments `instance_id` and `update_count` (leaving
     `restart_count` unchanged), sets `RS_STATE_RUNNING`, and fires
     `RS_EVENT_UPDATE`.
  4. `RS_MESSAGE_UPDATE_ABORT (0x0008000f)`: if HW was transferred, revokes
     `new_endpoint`'s policy and re-applies `svc->hw_policy` to `old_endpoint`;
     clears staged update fields and restores `RS_STATE_RUNNING` with `S_old`'s
     original endpoint, instance, and counters intact.
- Extend `rs_stop_service_slot()` (`DOWN` / `SHUTDOWN`) to revoke any staged
  `update_endpoint` hardware policy cleanly if stopped mid-update.

### 2. `PM` Live-Update State Machine (`include/micros/pm.h`, `servers/pm/`)

- Add `PM_SERVICE_OP_UPDATE (5)`, `PM_SERVICE_OP_LU_AWAIT (6)`,
  `PM_SERVICE_OP_LU_HANDOFF (7)`, `PM_SERVICE_OP_LU_REFUSE (8)`, and
  `PM_SERVICE_OP_LU_COMMIT (9)` under `PM_MESSAGE_SERVICE`.
- Define `PM_SERVICE_LU_STATE_MAX = 4096`, `PM_SERVICE_LU_TIMEOUT_MIN_MS = 100`,
  `PM_SERVICE_LU_TIMEOUT_DEFAULT_MS = 5000`,
  `PM_SERVICE_LU_TIMEOUT_MAX_MS = 30000`, `enum pm_lu_outcome`
  (`PM_LU_OUTCOME_COMMITTED = 1`, `PM_LU_OUTCOME_ROLLBACK = 2`), and
  `enum pm_lu_abort_reason`.
- Expose `aux0` (`payload[36..39]`) and `aux1` (`payload[40..43]`) in
  `PM_MESSAGE_SERVICE` replies (zero for non-LU replies when `update_count == 0`).
- Implement the state machine in `servers/pm/pm_coordinator_liveupdate.c` with
  a single active live-update transaction (`coordinator->lu`, bounded static
  `state_buf[4096]`), supporting both stateful SEF updates (spawning `S_new`
  with `MICROS_RS_LU=1`, signaling `S_old` with `SIGUSR2`, tolerating any
  4-hart ordering between `LU_AWAIT` and `LU_HANDOFF`) and optional
  `PM_SERVICE_LU_FLAG_STATELESS` rolling updates.
- Wire `coordinator->lu.deadline_ns` into `pm_coordinator_timer.c` and
  process-exit/shutdown hooks into `pm_coordinator_service.c`.
- Render `RS_STATE_UPDATING` as `updating` in `/proc/services`
  (`servers/vfs/vfs_proc_sys.c`) and append ` updates=<N>` whenever
  `update_count > 0` (preserving exact existing line format when `0`).

### 3. Reusable SEF Library, `/sbin/service update`, and `/sbin/virtio-rngd`

- Add `include/micros/sef.h` and `lib/application/sef_lu.c` providing
  `sef_lu_is_candidate()`, `sef_lu_init()`, `sef_lu_requested()`,
  `sef_lu_receive_state()`, `sef_lu_handoff()`, `sef_lu_refuse()`, and
  `sef_lu_commit()`, backed by `app_service_update_hw()` and
  `app_service_lu_*()` in `lib/application/client_pm.c`.
- Add `/sbin/service update [-t MS] [-s] [-M ...] [-D ...] [-I ...] <label> <binary> [args...]`
  in `user/service/service_main.c`.
- Upgrade `/sbin/virtio-rngd` (`user/drivers/virtio_rngd.c`) to use `<micros/sef.h>`:
  transfers live binary counters (`struct virtio_rng_lu_state`), proves real
  VirtIO-RNG MMIO/DMA health before `sef_lu_commit(true)`, and cleanly re-maps
  hardware on `SEF_LU_ROLLBACK`.

## Verification

- Host ASan/UBSan CTests: `rs-core`, `rs-model`, `pm-coordinator`,
  `pm-service-requests`, `application-client`, `sandbox`, `vfs-core` covering
  commit, out-of-order 4-hart handshake, rejection rollback, crash rollback,
  refusal rollback, deterministic timer-tick timeout rollback, bad-binary
  rejection, auth enforcement, and stateless rolling update.
- Real 4-hart QEMU verification (`test-qemu-os-full-core`): live stateful
  update of `/sbin/virtio-rngd` preserving transferred state across processes
  with zero restarts, post-handoff rollback on a test-image-only probe
  (`/usr/libexec/osfull/lufail`), crash rollback, timeout rollback, bad-binary
  rejection, live `/dev/random` hardware entropy continuity, `e2fsck -fn` (0
  errors), and exact `resources=baseline`.
