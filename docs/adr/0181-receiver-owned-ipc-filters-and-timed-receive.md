# ADR-0181: Receiver-Owned IPC Blacklist/Whitelist Filters and Timed Selective Receive (SOM-24)

- Status: Accepted
- Date: 2026-12-09
- Deciders: micros maintainers
- Related: [ADR-0004](0004-ipc-and-endpoint-abi.md),
  [ADR-0030](0030-minix-baseline-blocking-ipc.md),
  [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [ADR-0180](0180-asynchronous-and-nonblocking-microkernel-ipc.md),
  [Staged omission manifest](../research/posix-staged-omission-manifest.md)

## Context

`SOM-24` in [the staged-omission manifest](../research/posix-staged-omission-manifest.md)
and `B04-F005` in [the B04 endpoint/IPC audit](../archive/research/minix-complete-baseline-b04-endpoint-ipc.md)
track the MINIX 3 receiver-owned IPC filter mechanism (`SYS_STATECTL` filter
install/clear, `CANRECEIVE` matching across synchronous, notification, and
asynchronous delivery, and RS timed selective receive).

With `SOM-01` (RS/DS), `SOM-10` (clocks and kernel timer notifications), and
`SOM-23` ([ADR-0180](0180-asynchronous-and-nonblocking-microkernel-ipc.md)
asynchronous and nonblocking IPC) all merged, `SOM-24` is now dependency-ready.

A receiver-owned filter mechanism must satisfy six architectural constraints:

1. **Zero dynamic allocation and bounded per-message cost**: static fixed-size
   kernel filter pool with `O(1)` free-list allocation/reclamation, bounded
   per-receiver chain length and element count, and an `O(1)` fast path when a
   receiver has no installed filters.
2. **Unambiguous blacklist/whitelist semantics**: homogeneous per-receiver chains
   matching MINIX 3 (`BLACKLIST` rejects on first matching rule and defaults to
   allow; `WHITELIST` accepts on first matching rule and defaults to reject;
   mixing modes in one chain fails closed with `STATE` until cleared).
3. **Complete delivery-path coverage**: identical acceptance predicate across
   immediate and queued synchronous `SEND`/`CALL`/`SENDNB`, immediate and
   pending user/kernel `NOTIFY`, and immediate and queued asynchronous `SENDA`,
   while preserving non-matching messages untouched in FIFO/coalesced state and
   keeping token-bound `REPLY` delivery unfiltered so filtered services never
   self-deadlock on outbound RPC calls.
4. **Least-privilege authorization**: dedicated privilege operation bit
   (`MICROS_PRIVILEGE_OPERATION_IPC_FILTER`) without enlarging
   `struct micros_privilege_profile` (64 bytes) and without granting new
   authority to existing unprivileged v0.1 profiles.
5. **Timed selective receive**: a bounded per-endpoint one-shot kernel alarm
   (`MICROS_KERNEL_EVENT_IPC_ALARM`) tracked by a 64-bit `armed_bitmap`
   (`O(1)` when idle, `O(armed)` on tick) so RS and privileged services can
   compose a temporary whitelist with an alarm notification for race-free timed
   selective receive.
6. **Fail-closed teardown and validation**: automatic filter and alarm cleanup
   when an endpoint is sealed (`EXIT_BEGIN`/`KILL_BEGIN`) or detached
   (`EXIT_DETACH`), plus filter-aware matchable-work invariant validation across
   endpoint, async, and filter registries.

## Decision

### 1. Syscall ABI and Error Code

- Add `MICROS_SYSCALL_ABI_IPC_FILTER = 23` in `include/micros/syscall_abi.h`:
  - `a0 = command`, `a1..a4 = command arguments`, `a5..a6 = 0`.
  - All five commands enforce `MICROS_PRIVILEGE_OPERATION_IPC_FILTER` before
    inspecting pool slots, chains, or alarm state.
- Add `MICROS_SYSCALL_ABI_TIMED_OUT = -14` in `include/micros/syscall_abi.h`
  (and `MICROS_IPC_ABI_TIMED_OUT = -14` in `include/micros/ipc_abi.h`) so
  timed selective receive distinguishes timeout from nonblocking `WOULD_BLOCK`
  (`-13`).
- Add `MICROS_IPC_TYPE_KERNEL_ALARM = (MICROS_IPC_TYPE_KERNEL_MASK | 0x2)` in
  `include/micros/ipc.h` and `MICROS_KERNEL_EVENT_IPC_ALARM = UINT64_C(0x200)`
  in `include/micros/bootstrap.h`. Receive alarms use their own kernel message
  type and per-endpoint `alarm_pending` flag rather than sharing
  `pending_kernel_events` / `MICROS_IPC_TYPE_KERNEL_NOTIFICATION`, so
  whitelisting `MICROS_IPC_TYPE_KERNEL_ALARM` isolates timed selective receive
  completely from unrelated kernel-origin notifications (IRQs, `PM_TIMER`,
  `SCHED_*`, `VM_PAGEFAULT`, `DIAGNOSTIC`) with zero unmatched `OK` delivery
  and zero event-bit loss.

### 2. Privilege Profile Authority

- Add `MICROS_PRIVILEGE_OPERATION_IPC_FILTER = UINT32_C(0x00000100)` in
  `include/micros/endpoint.h` (`MICROS_PRIVILEGE_OPERATION_DEFINED_MASK`
  updated accordingly; `sizeof(struct micros_privilege_profile)` remains 64
  bytes).
- Existing v0.1 profiles remain unchanged and automatically receive
  `UNAUTHORIZED` on every `IPC_FILTER` command.
- Permit `MICROS_PRIVILEGE_PROFILE_RS` in `bootstrap_manifest_profiles.c` to
  optionally include `MICROS_PRIVILEGE_OPERATION_IPC_FILTER`.

### 3. Wire Structures and Limits (`include/micros/ipc_filter.h`)

- `MICROS_IPC_FILTER_ABI_VERSION = 1`
- `MICROS_IPC_FILTER_POOL_CAPACITY = 32` (global kernel filter slot pool)
- `MICROS_IPC_FILTER_MAX_ELEMENTS = 8` (rules per filter)
- `MICROS_IPC_FILTER_PER_ENDPOINT_MAX = 4` (max chained filters per endpoint,
  at most 32 total rules per receiver)
- Filter modes (`enum micros_ipc_filter_type`):
  - `MICROS_IPC_FILTER_TYPE_NONE = 0`
  - `MICROS_IPC_FILTER_TYPE_BLACKLIST = 1`
  - `MICROS_IPC_FILTER_TYPE_WHITELIST = 2`
- Match flags:
  - `MICROS_IPC_FILTER_MATCH_SOURCE = UINT32_C(0x1)`
  - `MICROS_IPC_FILTER_MATCH_TYPE = UINT32_C(0x2)`
- `struct micros_ipc_filter_element` (16 bytes, 4-byte aligned, zero padding):
  - `uint32_t flags` (must be non-zero subset of `MATCH_SOURCE | MATCH_TYPE`)
  - `micros_endpoint_t source` (when `MATCH_SOURCE` is set: `MICROS_ENDPOINT_NONE`
    for kernel-origin notifications or a syntactically canonical endpoint,
    rejecting `MICROS_ENDPOINT_ANY`; when `MATCH_SOURCE` is clear: must be `0`)
  - `uint32_t msg_type` (when `MATCH_TYPE` is set: exact message type,
    including `MICROS_IPC_TYPE_KERNEL_NOTIFICATION`; when `MATCH_TYPE` is clear:
    must be `0`)
  - `uint32_t reserved` (must be `0`)
- `struct micros_ipc_filter_status` (24 bytes, 4-byte aligned, zero padding):
  - `version`, `filter_type`, `active_filters`, `active_elements`, `pool_used`,
    `pool_capacity`
- Commands (`a0`):
  - `MICROS_IPC_FILTER_ADD_BLACKLIST = 1`: `a1 = elements_ptr` (4-byte
    aligned), `a2 = element_count` (`1..8`), `a3..a4 = 0`. Validates all
    elements via Sv39 `READ` span translation, rejects with `STATE` if the
    caller already holds a `WHITELIST` chain or has any blocked receiver on
    `receiver_head`, rejects with `CAPACITY` if the global pool or per-endpoint
    chain is full, and appends the filter in installation order. Returns `OK`.
  - `MICROS_IPC_FILTER_ADD_WHITELIST = 2`: symmetric whitelist append.
  - `MICROS_IPC_FILTER_CLEAR = 3`: `a1..a4 = 0`. Rejects with `STATE` if the
    caller has any blocked receiver on `receiver_head`; otherwise reclaims
    every filter in the caller's chain in `O(chain)`, resets mode to `NONE`,
    and returns the number of filters cleared (`>= 0`).
  - `MICROS_IPC_FILTER_STATUS = 4`: `a1 = status_out_ptr` (4-byte aligned),
    `a2..a4 = 0`. Copies `struct micros_ipc_filter_status` via Sv39 `WRITE`
    span translation and returns `OK`.
  - `MICROS_IPC_FILTER_SET_ALARM = 5`: `a1 = timeout_ns`, `a2..a4 = 0`.
    Clears any stale unconsumed `alarm_pending` state on the caller's filter
    endpoint without modifying `pending_kernel_events`; if `timeout_ns == 0`,
    disarms the caller's alarm; otherwise arms a one-shot deadline
    `now + max(1, ceil(timeout_ns / ns_per_tick))` (saturating at `UINT64_MAX`)
    in `armed_bitmap`. Returns `OK`.

### 4. Matching Semantics Across All Four Delivery Paths

For a receiver endpoint `R` and candidate message `(src, type)`:

- If `R` has no active filters (`head == 0`), `micros_ipc_filter_allows()`
  returns `true` in `O(1)`.
- Otherwise, each filter in `R`'s chain is scanned in installation order and
  each element `0..element_count-1` matches iff all enabled match criteria
  (`MATCH_SOURCE`, `MATCH_TYPE`) match exactly:
  - `BLACKLIST`: first matching element returns `false`; if none match, returns
    `true`.
  - `WHITELIST`: first matching element returns `true`; if none match, returns
    `false`.

Delivery behavior:

1. **Immediate sync `SEND` / `CALL` / `SENDNB`**: checks `micros_ipc_filter_allows()`
   against the receiver before matching `receiver_head`. Rejected `SEND`/`CALL`
   proceeds to deadlock check and queues on `sender_head`; rejected `SENDNB`
   returns `WOULD_BLOCK`.
2. **Queued sync `SEND` / `CALL` in `RECEIVE` / `REPLY_RECEIVE`**: skips
   filtered senders on `sender_head` without reordering; they remain deliverable
   once the filter changes or is cleared.
3. **Immediate and pending `NOTIFY` (user and kernel-origin) and receive
   alarms**: notifications are tested with
   `type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION` and `source = notifier_ep` (or
   `MICROS_ENDPOINT_NONE` for kernel-origin notifications); per-endpoint
   receive alarms are tested with `type = MICROS_IPC_TYPE_KERNEL_ALARM` and
   `source = MICROS_ENDPOINT_NONE`. Rejected immediate notifications coalesce
   into `pending_events` / `pending_kernel_events` and rejected immediate
   alarms set per-endpoint `alarm_pending = 1` rather than being dropped or
   mutating `pending_kernel_events`; pending scan during `RECEIVE` /
   `REPLY_RECEIVE` skips filtered pending alarms and notifications and
   continues scanning remaining sources before falling through to sync senders
   and async messages.
4. **Immediate and queued async `SENDA`**: rejected immediate `SENDA` either
   returns per-entry `WOULD_BLOCK` (if `DONT_QUEUE`) or enqueues into the
   bounded async pool; `micros_ipc_async_find_pending_with_filter()` skips
   filtered inbound async slots without reordering.
5. **Token-bound `REPLY`**: unaffected by inbound receive filters so filtered
   services can issue synchronous `CALL` requests without self-deadlocking.

### 5. Dedicated Pool, Runtime Hooks, and Timed Selective Receive

- Dedicated sidecar registry `struct micros_ipc_filter_registry` lives in
  `kernel/ipc/ipc_filter.{h,c}` (6,168 bytes / ~6.0 KB static storage; zero
  growth to `struct micros_endpoint_registry` or `struct micros_thread`).
- `kernel/ipc/ipc_filter_runtime.{h,c}` initializes and binds the authoritative
  filter registry alongside `ipc_async_runtime` inside
  `micros_ipc_runtime_initialize()`, binds the filter predicate into
  `micros_endpoint_bind_runtime_message_filter()` so all endpoint validators
  (including TTY, grant, bootstrap, and IPC runtime validation) respect active
  filters without coupling `kernel/endpoint/` to `kernel/ipc/`, checks expired
  alarms in `O(1)` idle / `O(armed)` active from `scheduler_return.c` and
  `scheduler_interrupt.c`, and reclaims filters + armed/pending alarms on
  `PM_CONTROL_EXIT_BEGIN`, `PM_CONTROL_KILL_BEGIN`, and `PM_CONTROL_EXIT_DETACH`.
- User-space helpers in `include/micros/runtime.h` and `lib/runtime/runtime.c`:
  `micros_runtime_ipc_filter_add()`, `micros_runtime_ipc_filter_clear()`,
  `micros_runtime_ipc_filter_status()`, `micros_runtime_ipc_filter_set_alarm()`,
  and `micros_runtime_receive_timed()` (composing a temporary whitelist,
  one-shot alarm, `RECEIVE(ANY)`, and unconditional cleanup).

## Consequences

- Closes `SOM-24` and `B04-F005` with complete MINIX 3 filter semantics across
  synchronous, notification, and asynchronous IPC plus RS timed selective
  receive.
- Preserves strict layering: `kernel/endpoint/` accepts an optional filter
  callback without depending on `kernel/ipc/`.
- Existing v0.1 services incur only a single `head == 0` branch on receive/send
  paths and zero overhead on timer ticks when `armed_bitmap == 0`.

## Verification

- Native ASan/UBSan test `ipc-filter` (`tests/host/ipc_filter_test.c`): unit
  tests covering blacklist/whitelist rules, chain ordering, mixed-mode
  rejection, pool/per-endpoint capacity limits, all 4 delivery paths, `REPLY`
  bypass, alarm arm/fire/cancel/stale-clear, endpoint close reclamation, and a
  3,000-step randomized independent reference model with replayable seed and
  operation trace.
- Native wrapper test `user-runtime` (`tests/host/runtime_wrapper_test.c`) and
  `endpoint-profile` / `ipc-async` / `ipc-model` regression tests.
- Real RISC-V64 QEMU integration gate `test-qemu-ipc-filter`
  (`kernel/tests/ipc/ipc_filter_test.c`, `tests/qemu/ipc_filter_probe.c`):
  four isolated Sv39 U-mode processes (`RS_RECV`, `PEER`, `NOISE`, `UNPRIV`)
  verifying privilege enforcement, blacklist/whitelist chains across sync,
  `SENDNB`, `SENDA`, and `NOTIFY`, `REPLY` bypass under whitelist, real
  hardware-timer `micros_runtime_receive_timed()` (both timely match and real
  timer expiry `TIMED_OUT`), endpoint close teardown, and exact frame/object
  baseline cleanup.
