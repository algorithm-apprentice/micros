# ADR-0180: Asynchronous and Nonblocking Microkernel IPC (SOM-23)

- Status: Accepted
- Date: 2026-12-08
- Deciders: micros maintainers
- Related: [ADR-0004](0004-ipc-and-endpoint-abi.md),
  [ADR-0030](0030-minix-baseline-blocking-ipc.md),
  [ADR-0035](0035-riscv-ipc-syscall-and-bootstrap-buffers.md),
  [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [Staged omission manifest](../research/posix-staged-omission-manifest.md)

## Context

`micros` currently supports six synchronous microkernel IPC primitives
(`SEND`, `RECEIVE`, `CALL`, `REPLY`, `REPLY_RECEIVE`, `NOTIFY`) over
64-byte canonical messages. While `NOTIFY` is nonblocking, it carries only a
coalesced 64-bit bitmap rather than distinct 64-byte messages.

Under `SOM-23` (MINIX asynchronous and nonblocking microkernel IPC), servers
and drivers require:

1. **Nonblocking rendezvous send (`SENDNB`)**: deliver a full 64-byte message
   immediately if a matching receiver is already blocked in `RECEIVE`, or fail
   immediately with explicit nonblocking backpressure (`WOULD_BLOCK`) without
   blocking or risking deadlock.
2. **Bounded asynchronous batch send (`SENDA`)**: submit a bounded batch of
   asynchronous messages that either deliver immediately to waiting receivers
   or enqueue in bounded kernel storage with explicit per-entry status,
   per-sender and per-destination backpressure limits, generation-safe
   cancellation handles, status inspection, and fail-closed cleanup on endpoint
   close.
3. **Strict isolation and `O(1)` hot paths**: unlike MINIX 3's raw user-space
   `asynmsg_t *` table pointers that are dereferenced later from another
   process's `receive()` trap (which would violate `micros` address-space
   isolation and create cross-process page-fault/TOCTOU hazards), `micros`
   must snapshot user entries synchronously during the caller's syscall and hold
   queued messages solely in bounded kernel storage.

## Decision

### 1. Syscall ABI and Privilege Bits

- Add two syscall operations in `include/micros/syscall_abi.h`:
  - `MICROS_SYSCALL_ABI_SENDNB = 21`: nonblocking one-way send matching `SEND`
    register layout (`a0 = destination`, `a1 = message_ptr`, `a2..a3 = 0`).
  - `MICROS_SYSCALL_ABI_SENDA = 22`: asynchronous batch IPC and control
    (`a0 = command`, `a1..a4 = command arguments`, `a5..a6 = 0`). All four
    `SENDA` commands (`SUBMIT`, `CANCEL`, `STATUS`, `CANCEL_DEST`) enforce
    `MICROS_PRIVILEGE_OPERATION_SENDA` before touching pool slots or counters.
- Add `MICROS_SYSCALL_ABI_WOULD_BLOCK = -13` (`MICROS_IPC_ABI_WOULD_BLOCK`,
  `MICROS_IPC_ERROR_WOULD_BLOCK`) and map `MICROS_IPC_ERROR_CAPACITY` to
  `MICROS_SYSCALL_ABI_CAPACITY = -10` (`MICROS_IPC_ABI_CAPACITY`).
- Add two fine-grained privilege operation bits in `include/micros/endpoint.h`
  (leaving `sizeof(struct micros_privilege_profile) == 64` unchanged):
  - `MICROS_PRIVILEGE_OPERATION_SENDNB = UINT32_C(0x00000040)`;
  - `MICROS_PRIVILEGE_OPERATION_SENDA = UINT32_C(0x00000080)`.
  Both authorize destination profiles through the existing `send_targets`
  bitmask. `endpoint_canonicalize_profile()` permits a nonzero `send_targets`
  whenever any of `SEND`, `SENDNB`, or `SENDA` is set in `operations`. Existing
  v0.1 profiles remain unchanged and automatically receive `UNAUTHORIZED` if
  they invoke `SENDNB` or `SENDA`.

### 2. Nonblocking Send (`SENDNB`)

- Validates caller thread state, active destination endpoint,
  `MICROS_PRIVILEGE_OPERATION_SENDNB` + `send_targets` authorization, and
  canonical message shape (`(type & MICROS_IPC_TYPE_KERNEL_MASK) == 0`,
  8-byte alignment).
- If a matching receiver is queued on `destination->receiver_head`, delivers
  immediately via `ipc_deliver_selected_sender(..., reply_token=0,
  reply_buffer=0)`, wakes the receiver, stages immediate `OK` completion on the
  sender, returns `MICROS_SYSCALL_RETURN_CAPTURED`, and runs
  `micros_scheduler_select_captured_user_return()` for immediate priority
  preemption.
- If no matching receiver is waiting, performs no state mutation and returns
  `MICROS_SYSCALL_ABI_WOULD_BLOCK` immediately. `SENDNB` never blocks and never
  triggers deadlock detection.

### 3. Bounded Kernel Async IPC Pool (`SENDA`)

A dedicated `struct micros_ipc_async_registry` (`kernel/ipc/ipc_async.{h,c}`)
owns all asynchronous message state without enlarging
`struct micros_endpoint_registry`:

- **Bounded capacity and fairness**:
  - `MICROS_IPC_ASYNC_POOL_CAPACITY = 64` total slots with an `O(1)` intrusive
    free list (`free_head`);
  - `MICROS_IPC_ASYNC_BATCH_MAX = 8` entries per `SENDA_SUBMIT` call;
  - `MICROS_IPC_ASYNC_PER_SENDER_LIMIT = 8` maximum queued outbound messages
    per sender endpoint;
  - `MICROS_IPC_ASYNC_PER_DEST_LIMIT = 8` maximum queued inbound messages per
    destination endpoint.
- **Generation-checked async handles**:
  - `micros_ipc_async_id_t` (`uint64_t`) packs
    `((uint64_t)generation << 8) | slot_index`. `generation` starts at `1`,
    increments on delivery, cancellation, or endpoint close, and quarantines
    the slot at `UINT32_MAX` to prevent handle reuse.
- **Intrusive doubly-linked queues**:
  - Each queued slot belongs to both `destination.inbound_head/tail` (FIFO
    delivery order) and `sender.outbound_head/tail` (`O(1)` unlink on delivery
    or cancellation, `O(owned)` teardown on endpoint close).
- **Wire structures (`include/micros/ipc_async.h`)**:
  - `struct micros_ipc_async_entry` (88 bytes, 8-byte aligned): `destination`,
    `flags` (input: `MICROS_IPC_ASYNC_FLAG_VALID = 0x1`,
    `MICROS_IPC_ASYNC_FLAG_DONT_QUEUE = 0x2`; output: `..._DONE = 0x10`,
    `..._QUEUED = 0x20`, `..._ERROR = 0x40`), `result`, `async_id`, and
    64-byte `message`.
  - `struct micros_ipc_async_status` (32 bytes, 4-byte aligned): `version`,
    `outbound_queued`, `inbound_queued`, `pool_used`, `pool_capacity`,
    `delivered_count`, `canceled_count`, `dead_endpoint_count`.
- **Commands on syscall 22 (`MICROS_SYSCALL_ABI_SENDA`)**:
  - `MICROS_IPC_SENDA_SUBMIT = 1`: `a1 = entries_ptr`, `a2 = count` (`1..8`),
    `a3 = 0`. Pre-validates readable+writable user spans for all `count`
    entries before mutating kernel state, snapshots entries, checks top-level
    caller `MICROS_PRIVILEGE_OPERATION_SENDA`, and processes each `VALID` entry
    independently:
    - Target unauthorized / dead / closing / invalid message type: marks
      `DONE | ERROR` with exact ABI error and continues the batch.
    - Waiting matching receiver on destination: wakes receiver via
      `micros_scheduler_commit_ipc_wake()`, unlinks receiver, stages canonical
      message (`source = sender_endpoint`, `reply_token = 0`), marks `DONE`,
      `result = OK`, `async_id = 0`, increments `delivered_count` and
      `accepted_count`.
    - No waiting receiver and `DONT_QUEUE`: marks `DONE | ERROR`,
      `result = WOULD_BLOCK`, `async_id = 0`.
    - No waiting receiver and any pool/sender/dest limit full: marks
      `DONE | ERROR`, `result = CAPACITY`, `async_id = 0`.
    - Otherwise: allocates from `free_head` in `O(1)`, links into destination
      inbound FIFO and sender outbound list, packs `async_id`, marks `QUEUED`,
      `result = OK`, increments `accepted_count`.
    Captures the caller via `micros_user_execution_store_context` and
    `micros_scheduler_begin_current_ipc` before executing the batch, writes
    updated entries back to the caller's user buffer, records `a0 =
    accepted_count` in the captured user context, wakes and commits the caller's
    IPC guard, and returns `MICROS_SYSCALL_RETURN_CAPTURED` so any
    higher-priority woken receiver preempts immediately.
  - `MICROS_IPC_SENDA_CANCEL = 2`: `a1 = async_id`. Enforces
    `MICROS_PRIVILEGE_OPERATION_SENDA`, validates handle shape, live state +
    generation (`STATE` if stale/already delivered), and exact sender ownership
    (`UNAUTHORIZED` if foreign); unlinks in `O(1)`, increments
    `canceled_count`, reclaims slot, returns `OK`.
  - `MICROS_IPC_SENDA_STATUS = 3`: `a1 = status_out_ptr` (4-byte aligned).
    Enforces `MICROS_PRIVILEGE_OPERATION_SENDA` and populates
    `struct micros_ipc_async_status` for the caller's endpoint (`OK`).
  - `MICROS_IPC_SENDA_CANCEL_DEST = 4`: `a1 = destination` (or
    `MICROS_ENDPOINT_ANY` for all outbound entries owned by caller). Enforces
    `MICROS_PRIVILEGE_OPERATION_SENDA`, unlinks all matching outbound entries
    in `O(owned)`, and returns the count canceled.

### 4. Receive Precedence and Endpoint Close

- `RECEIVE` and `REPLY_RECEIVE` enforce MINIX 3 precedence through
  `ipc_select_receive_with_async()`:
  1. Pending notifications (`pending_kernel_events`, then user
     `pending_notification_sources`);
  2. Queued synchronous senders (`sender_head`, FIFO);
  3. Queued asynchronous messages (`inbound_head` matching `ANY` or exact
     `source`, FIFO; popped after scheduler transition preflight succeeds,
     incrementing the sender's `delivered_count` and reclaiming the slot);
  4. Deadlock check and receive wait (`IPC_RECEIVE`).
- `micros_ipc_async_close_endpoint(async_reg, closing_endpoint)` runs on
  endpoint sealing and close (`PM_CONTROL_EXIT_BEGIN`, `PM_CONTROL_KILL_BEGIN`,
  and idempotently at `PM_CONTROL_EXIT_DETACH` and runtime teardown):
  - `O(1)` fast path when the endpoint has no queued inbound or outbound
    entries;
  - Unlinks and reclaims every queued inbound message targeting the closing
    endpoint (incrementing each surviving sender's `dead_endpoint_count`) and
    every queued outbound message sent by the closing endpoint, then clears the
    closing endpoint's async record, guaranteeing zero stale or `SOURCE_ONLY`
    endpoint references across the async pool.

## Consequences

- `micros` closes `SOM-23` with explicit, bounded, address-space-isolated
  nonblocking and asynchronous IPC while preserving exact backward
  compatibility for all existing synchronous IPC syscalls, models, and v0.1
  service profiles.
- Sets the foundation for `SOM-24` (receiver-owned IPC filters across
  synchronous, notification, and asynchronous delivery).

## Verification

- Native host ASan/UBSan tests:
  - `ipc_async_test` (`ipc-async` CTest): unit tests covering `SENDNB`
    immediate delivery / `WOULD_BLOCK` / authorization / malformed inputs,
    `SENDA` mixed batches / immediate wake / FIFO queueing / `DONT_QUEUE` /
    per-sender and per-dest and global-pool `CAPACITY` backpressure /
    notification-over-sync-over-async precedence / selective `source` receive /
    `REPLY_RECEIVE` integration / `CANCEL` and `CANCEL_DEST` / stale and
    foreign handle rejection / generation quarantine / sender and destination
    `endpoint_close` teardown, plus a 3,000-step randomized test verified
    against an independent reference model printing seed and trace on failure;
  - `user-runtime` (`runtime_wrapper_test.c`) verifying register marshalling
    and NULL checks for `micros_runtime_sendnb`, `micros_runtime_senda`,
    `micros_runtime_senda_cancel`, `micros_runtime_senda_cancel_dest`, and
    `micros_runtime_senda_status`;
  - Existing `endpoint-profile` and `ipc-model` regression gates.
- Real RISC-V64 QEMU integration test `test-qemu-ipc-async`:
  - Exercises real isolated Sv39 U-mode processes issuing `ecall` `SENDNB` (21),
    `SENDA` (22), `RECEIVE`, and `REPLY_RECEIVE` across address spaces,
    verifying nonblocking `WOULD_BLOCK`, immediate wake, mixed batch status
    writeback, backpressure `CAPACITY`, receive precedence, `CANCEL` /
    `CANCEL_DEST` / stale & foreign handle rejection, `MEMORY_FAULT` on bad
    buffers, `STATUS` accounting, and endpoint-close reclamation with full
    `micros_ipc_async_validate()` + `micros_ipc_runtime_validate()` checks.
