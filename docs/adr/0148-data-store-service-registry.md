# ADR-0148: Data Store (DS) Service Registry and Subscription Protocol

- Status: Accepted
- Date: 2026-12-06
- Advances: Milestone 7 / Step 16 (`Node R`, `SOM-01`)

## Context

`micros` v0.1 (`Node Q`) boots a fixed six-service static chain (`launcher`,
`vm`, `pm`, `tty`, `ramfs`, `vfs`) and runs production `init`, `sh`, `echo`,
`cat`, `ls`, and `ps`. Every inter-service peer endpoint in v0.1 is discovered
solely through the static bootstrap configuration page.

Milestone 7 (Resilient Control Plane: `Node R` DS -> `Node S` user-space
scheduler policy -> `Node T` RS lifecycle and recovery) requires a dedicated,
unprivileged user-space Data Store (DS) service that decouples service
discovery from fixed endpoints, invalidates stale endpoints when a service
restarts or terminates, and delivers non-blocking change notifications to
dependent services. MINIX `servers/ds` provides the engineering reference.

## Decision

### 1. Unprivileged standalone DS service

DS runs as a standalone freestanding user-space service ELF
(`micros-ds-service.elf`) with zero privileged kernel operations:

- Privilege profile: `MICROS_PRIVILEGE_PROFILE_DS = 8` (`"DS"`), with
  `operations = RECEIVE | CALL | REPLY | REPLY_RECEIVE | NOTIFY`,
  `call_targets = BOOTSTRAP_LAUNCHER`, `send_targets = 0`,
  `kernel_operations = 0`, and `notify_targets` covering authorized subscriber
  profiles (excluding `BOOTSTRAP_LAUNCHER` and `DS` itself).
- Production manifest assignment: `MICROS_DS_SERVICE_ID = 7`,
  `MICROS_DS_PROCESS_SLOT = 6` (fitting within
  `MICROS_BOOTSTRAP_SERVICE_CAPACITY = 7`).
- Resident page budget: `MICROS_DS_RESIDENT_PAGE_LIMIT = 64` pages (256 KiB),
  checked by `build-ds-service-image` and `tools/check_user_elf.py`.
- Configured control-plane peer: DS resolves one configured controller endpoint
  from `micros_bootstrap_service_config` (PM until RS takes over in Node T).

### 2. Typed key-value and endpoint store (`include/micros/ds.h`)

DS uses message namespace `0x00060001..0x00060008` with protocol version `1`:

| Message | Value | Purpose |
| --- | --- | --- |
| `MICROS_DS_MESSAGE_PUBLISH` | `0x00060001` | Publish, update (`OVERWRITE`), or controller-rebind (`REPLACE_OWNER`) a typed entry |
| `MICROS_DS_MESSAGE_RETRIEVE` | `0x00060002` | Retrieve a visible entry by canonical key |
| `MICROS_DS_MESSAGE_UNPUBLISH` | `0x00060003` | Remove an entry owned by caller (or any entry by controller with `REPLACE_OWNER`) |
| `MICROS_DS_MESSAGE_SUBSCRIBE` | `0x00060004` | Subscribe to an exact key or trailing-`*` prefix pattern |
| `MICROS_DS_MESSAGE_UNSUBSCRIBE` | `0x00060005` | Remove one generation-safe subscription handle owned by caller |
| `MICROS_DS_MESSAGE_CHECK` | `0x00060006` | Pop one coalesced change event from caller's pending queue |
| `MICROS_DS_MESSAGE_PURGE_OWNER` | `0x00060007` | Atomically remove all entries and subscriptions of one owner (self or controller) |
| `MICROS_DS_MESSAGE_RESULT` | `0x00060008` | Uniform 48-byte typed response payload |

Supported entry types:

- `MICROS_DS_TYPE_ENDPOINT` (`1`): canonical generation-safe endpoint value
  (`slot < MICROS_PROCESS_CAPACITY`, `1 <= generation <= MICROS_ENDPOINT_GENERATION_MAX`,
  neither `NONE` nor `ANY`).
- `MICROS_DS_TYPE_U32` (`2`): unsigned 32-bit scalar (high 32 bits must be 0).
- `MICROS_DS_TYPE_U64` (`3`): unsigned 64-bit scalar.
- `MICROS_DS_TYPE_MEM` (`4`): bounded byte payload (`1..256` bytes), transferred
  via exact-direction direct grants (`READ` on `PUBLISH`, `WRITE` on `RETRIEVE`).

Canonical key names are `1..63` ASCII bytes from `[A-Za-z0-9._-]`. Subscription
patterns are either an exact key or a prefix followed by a single trailing `*`
(including `"*"` for all visible keys).

#### Request and reply 48-byte IPC payload layout

All fields are little-endian and naturally aligned; every unspecified/reserved
byte must be zero (nonzero reserved bytes return `MICROS_DS_RESULT_MALFORMED`):

- `PUBLISH`: `[0..3]` version, `[4..7]` entry_type, `[8..11]` flags,
  `[12..15]` key_grant (`READ`), `[16..19]` key_length, `[20..23]` value_grant
  (`READ` for `MEM`, `MICROS_GRANT_NONE` otherwise), `[24..27]` value_length,
  `[28..31]` target_owner, `[32..39]` scalar_value, `[40..47]` zero.
- `RETRIEVE`: `[0..3]` version, `[4..7]` flags (0), `[8..11]` key_grant
  (`READ`), `[12..15]` key_length, `[16..19]` value_grant (`WRITE` or
  `MICROS_GRANT_NONE`), `[20..23]` value_capacity, `[24..47]` zero.
- `UNPUBLISH`: `[0..3]` version, `[4..7]` flags (`0` or `REPLACE_OWNER`),
  `[8..11]` key_grant (`READ`), `[12..15]` key_length, `[16..47]` zero.
- `SUBSCRIBE`: `[0..3]` version, `[4..7]` flags
  (`MICROS_DS_SUB_INITIAL` | `MICROS_DS_SUB_NOTIFY`), `[8..11]` pattern_grant
  (`READ`), `[12..15]` pattern_length, `[16..47]` zero. `SUB_INITIAL` enqueues
  existing visible matches and returns the queued count synchronously in
  `aux1` without emitting a kernel notification.
- `UNSUBSCRIBE`: `[0..3]` version, `[4..7]` flags (0), `[8..11]`
  subscription_id, `[12..47]` zero.
- `CHECK`: `[0..3]` version, `[4..7]` flags (0), `[8..11]` key_grant (`WRITE`),
  `[12..15]` key_capacity, `[16..47]` zero.
- `PURGE_OWNER`: `[0..3]` version, `[4..7]` flags (0), `[8..11]` target_owner,
  `[12..47]` zero.
- `RESULT`: `[0..3]` version, `[4..7]` request_type, `[8..11]` result
  (`int32_t`), `[12..15]` aux0 (`entry_type` / `subscription_id` / `event_kind`
  / `removed_entries`), `[16..19]` aux1 (`flags` / `initial_queued` /
  `entry_type` / `removed_subscriptions`), `[20..23]` aux2 (`value_length` /
  `key_length`), `[24..27]` owner_endpoint, `[28..31]` aux3 (`remaining` low
  16 bits + `MICROS_DS_CHECK_FLAG_OVERFLOW` bit 16 on `CHECK`), `[32..39]`
  revision, `[40..47]` scalar_value.

### 3. Ownership, visibility, and stale-endpoint invalidation

- Every entry records `owner_endpoint`, `flags` (`PUBLIC`), `type`, and a
  globally monotonic 64-bit `revision` (starting at `1`, never reused).
- Entries without `MICROS_DS_FLAG_PUBLIC` are readable and observable only by
  their owner and the configured controller endpoint.
- Only the current owner may update (`MICROS_DS_FLAG_OVERWRITE`) or unpublish
  its entry. Non-owners receive `MICROS_DS_RESULT_ACCESS`.
- Only the configured controller endpoint may use `MICROS_DS_FLAG_REPLACE_OWNER`
  (atomically rebinding owner + value and bumping `revision` to invalidate stale
  endpoints during service restart) or call `DS_PURGE_OWNER` for another
  endpoint.

### 4. Bounded coalescing subscriptions and non-blocking notifications

- DS never blocks calling or sending to a subscriber. When a visible key
  changes (`PUBLISHED`, `UPDATED`, `OWNER_REPLACED`, or `UNPUBLISHED`), DS
  coalesces the event by key into each matching subscriber's bounded FIFO queue
  (`32` events per subscriber across up to `16` subscribers) and emits at most
  one coalesced non-blocking `micros_ipc_notify` per subscriber until its queue
  is drained via `DS_CHECK`.
- Unpublishing an entry frees its entry slot immediately while retaining the
  key name and final `revision` inside affected subscribers' event queues,
  avoiding tombstone table exhaustion.
- If a subscriber allows more than `32` distinct keys to change without calling
  `DS_CHECK`, DS sets an explicit `MICROS_DS_CHECK_FLAG_OVERFLOW` bit delivered
  on the next `DS_CHECK` rather than silently discarding notifications.
- `DS_CHECK` is failure-atomic: an undersized buffer (`TOO_BIG`, returning the
  exact required `key_length`) or grant-copy failure (`GRANT`) leaves the head
  event queued.

### 5. Non-quadratic internal data structures

- Key lookup uses an intrusive 128-bucket FNV-1a hash table over the 64-entry
  pool (`O(1)` average lookup/insert/delete) and an `O(1)` free list.
- Per-owner entries are chained in an intrusive per-process-slot doubly linked
  list so `DS_PURGE_OWNER` visits only that owner's entries.
- Active subscribers are indexed densely so change dispatch touches only active
  subscribers.

## Consequences

- Services and future Milestone 7 components (`SCHED`, `RS`, dynamic drivers)
  gain a real generation-safe endpoint directory with asynchronous restart
  notifications and zero kernel policy changes.
- Existing v0.1 six-service workflows remain unchanged while `build-ds-service-image`
  and `test-qemu-ds` validate the standalone DS ELF, exact-direction grants,
  ownership isolation, `REPLACE_OWNER` invalidation, `PURGE_OWNER` teardown,
  and real kernel notification delivery on RISC-V64 QEMU.
- Test-only profiles (`MICROS_VFS_TEST_APPLICATION_PROFILE_ID`,
  `MICROS_PM_TEST_PROBE_PROFILE_ID`, and
  `MICROS_VM_SCRATCH_PREEMPTION_DRIVER_PROFILE_ID`) move from `8` to `24` so
  profile IDs `1..23` remain reserved for production profiles.

## References

- [Roadmap](../roadmap.md)
- [Development DAG](../architecture/development-dag.md)
- [ADR-0004](0004-ipc-and-endpoint-abi.md)
- [ADR-0005](0005-direct-memory-grants.md)
- [ADR-0042](0042-freestanding-user-service-runtime.md)
- [ADR-0043](0043-static-bootstrap-launcher.md)
- [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md)
