# ADR-0182: Delegated, Wildcard, Fault-Marked, and Vectored Grants (SOM-25)

- Status: Accepted
- Date: 2026-12-09
- Deciders: micros maintainers
- Related: [ADR-0005](0005-direct-memory-grants.md),
  [ADR-0038](0038-kernel-managed-direct-grant-registry.md),
  [ADR-0039](0039-page-bounded-checked-grant-copy.md),
  [ADR-0041](0041-unified-risc-v-grant-syscalls.md),
  [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [Staged omission manifest](../research/posix-staged-omission-manifest.md),
  [B05 grant audit](../archive/research/minix-complete-baseline-b05-grants-user-execution.md)

## Context

`SOM-25` in [the staged-omission manifest](../research/posix-staged-omission-manifest.md)
and `B05-O04`/`B05-O06`/`B05-E007` in
[the B05 grant audit](../archive/research/minix-complete-baseline-b05-grants-user-execution.md)
track the remaining MINIX 3 safe-copy grant mechanisms beyond the direct
non-transitive grant baseline:

1. **Indirect grant delegation** (`CPF_INDIRECT`) with bounded resolution depth
   (`<= 5`), cycle prevention, and non-escalating permission/range narrowing.
2. **Trusted magic grants** (`CPF_MAGIC`) allowing privileged system services
   to grant a third party direct copy access to another endpoint's buffer
   without intermediate bounce buffers.
3. **Wildcard grantee authority** (`MICROS_ENDPOINT_ANY`) gated by explicit
   least-privilege profile authority.
4. **Persistent `CPF_TRY` soft-fault markers** recording remote copy faults in
   the grant entry and surfacing `GRANT_FAULTED` to the grantor upon revoke or
   inspection.
5. **Vectored safe copy** (`SYS_VSAFECOPY`) processing an ordered batch of
   heterogeneous direct/extended copy entries with deterministic partial
   progress on entry failure.

The existing direct grant registry (`struct micros_grant_registry` in
`include/micros/grant.h`, 64 slots, 32-bit `micros_grant_t` with 26-bit
generation up to `0x03ffffff`) has strict size assertions (`<= 5144` bytes) and
is heavily used by every v0.1/Milestone 7-9 server. Extending grants via a
dedicated sidecar registry and 64-bit tagged token namespace preserves 100%
compatibility with direct grants while keeping all storage statically bounded.

## Decision

### 1. Syscall ABI and 64-Bit Tagged Grant Tokens

- Add `MICROS_SYSCALL_ABI_GRANT_EXT = 24` in `include/micros/syscall_abi.h`
  (`a0 = command`, `a1..a6 = command arguments`).
- Introduce `typedef uint64_t micros_grant_ext_t;` in
  `include/micros/grant_ext.h`:
  - `MICROS_GRANT_EXT_TAG = UINT64_C(1) << 32` (`0x0000000100000000`):
    - Low 32 bits (`bits 0..5` = slot `0..63`, `bits 6..31` = generation
      `1..0x03ffffff` with terminal quarantine at `0x03ffffff`), bit 32 = `1`,
      bits `33..63` = `0`.
    - Every valid extended grant token is strictly positive when represented as
      `int64_t`, so `CREATE` returns the token directly in `a0` without
      colliding with negative `MICROS_SYSCALL_ABI_*` error codes.
  - Seamless interoperability with existing 32-bit direct `micros_grant_t`:
    - Any `uint64_t` grant reference with `(token >> 32) == 0` names a direct
      grant in `struct micros_grant_registry`; `(token >> 32) == 1` names an
      extended grant in `struct micros_grant_ext_registry`.
    - Both `INDIRECT.parent_grant` and `VSAFECOPY` vector entries accept either
      direct or extended grants transparently.

### 2. Least-Privilege Authority Bits

- Add two `kernel_operations` bits in `include/micros/bootstrap.h` (keeping
  `sizeof(struct micros_privilege_profile) == 64`):
  - `MICROS_KERNEL_OPERATION_GRANT_MAGIC = UINT64_C(0x200)`: required to create
    a `MICROS_GRANT_EXT_KIND_MAGIC` grant on behalf of a third-party owner
    endpoint.
  - `MICROS_KERNEL_OPERATION_GRANT_WILDCARD = UINT64_C(0x400)`: required to
    create any grant naming `grantee = MICROS_ENDPOINT_ANY`.
- Existing v0.1 profiles carry neither bit and automatically receive
  `MICROS_SYSCALL_ABI_UNAUTHORIZED` on magic or wildcard creation.
- Ordinary active processes may create `DIRECT` and `INDIRECT` extended grants
  with exact grantees, use `CPF_TRY`, and invoke `VSAFECOPY` / `VALIDATE`,
  because `INDIRECT` delegation can never escalate permissions or expand range
  beyond the ancestor grants already held.

### 3. Wire Structures, Limits, and Commands (`include/micros/grant_ext.h`)

- Limits:
  - `MICROS_GRANT_EXT_ABI_VERSION = 1`
  - `MICROS_GRANT_EXT_CAPACITY = 64` (global extended grant pool)
  - `MICROS_GRANT_EXT_SLOT_BITS = 6`
  - `MICROS_GRANT_EXT_GENERATION_MAX = UINT32_C(0x03ffffff)`
  - `MICROS_GRANT_EXT_MAX_DEPTH = 5` (maximum indirect hops, matching MINIX 3)
  - `MICROS_GRANT_EXT_VECT_MAX = 8` (maximum entries per `VSAFECOPY` call)
- Kinds:
  - `MICROS_GRANT_EXT_KIND_DIRECT = 1`
  - `MICROS_GRANT_EXT_KIND_INDIRECT = 2`
  - `MICROS_GRANT_EXT_KIND_MAGIC = 3`
- Flags:
  - `MICROS_GRANT_EXT_FLAG_TRY = UINT32_C(0x1)` (input/state: record soft faults)
  - `MICROS_GRANT_EXT_FLAG_FAULTED = UINT32_C(0x2)` (kernel output bit: a `TRY`
    copy targeting this grant encountered a memory fault)
  - `MICROS_GRANT_EXT_COPY_FLAG_TRY = UINT32_C(0x1)` (per-entry `VSAFECOPY`
    try flag)
- Revoke status return values (`>= 0`):
  - `MICROS_GRANT_EXT_REVOKE_OK = 0` (revoked cleanly, no fault recorded)
  - `MICROS_GRANT_EXT_REVOKE_FAULTED = 1` (revoked, `FAULTED` bit was set)
- Wire structs (zero padding, compile-time `_Static_assert` verified):
  - `struct micros_grant_ext_create` (48 bytes, 8-byte aligned): `kind`,
    `permissions`, `flags`, `grantee`, `target_endpoint`, `reserved`,
    `parent_grant`, `base_or_offset`, `length`.
  - `struct micros_grant_ext_info` (48 bytes, 8-byte aligned): `version`,
    `kind`, `permissions`, `flags`, `grantee`, `target_endpoint`,
    `parent_grant`, `base_or_offset`, `length`.
  - `struct micros_grant_vec_entry` (56 bytes, 8-byte aligned):
    `remote_endpoint`, `direction` (`COPY_FROM = 1`, `COPY_TO = 2`), `flags`,
    `reserved`, `grant`, `grant_offset`, `local_address`, `length`, `result`.
- Commands (`a0`):
  1. `MICROS_GRANT_EXT_CREATE = 1`: `a1 = create_ptr` (8-byte aligned),
     `a2..a6 = 0`. Validates Sv39 `READ` span, arguments, privilege bits,
     non-self endpoints, and TTY device exclusion (for `DIRECT`/`MAGIC`); pops
     slot in `O(1)` and returns `micros_grant_ext_t` (`> 0`) in `a0`.
  2. `MICROS_GRANT_EXT_REVOKE = 2`: `a1 = grant`, `a2..a6 = 0`. Enforces exact
     grantor ownership, reclaims slot in `O(1)` (quarantining at
     `GENERATION_MAX`), and returns `0` (`REVOKE_OK`) or `1`
     (`REVOKE_FAULTED`).
  3. `MICROS_GRANT_EXT_INSPECT = 3`: `a1 = grant`, `a2 = info_ptr` (8-byte
     aligned), `a3..a6 = 0`. Enforces exact grantor ownership, copies
     `struct micros_grant_ext_info` via Sv39 `WRITE` span, returns `OK`.
  4. `MICROS_GRANT_EXT_VSAFECOPY = 4`: `a1 = entries_ptr` (8-byte aligned),
     `a2 = count` (`1..8`), `a3..a6 = 0`. Validates Sv39 `READ | WRITE` spans
     upfront, processes `entries[0..count-1]` strictly in order, performs
     failure-atomic per-entry authority + Sv39 range + TTY device + non-overlap
     checks and copy commit, records `FAULTED` on `TRY`-eligible extended
     grants when a copy hits `MEMORY_FAULT`, stops on the first failing entry
     (recording its negative ABI error in `entries[i].result` and leaving
     `entries[i+1..count-1]` untouched), writes updated `entries` back to user
     memory, and returns `completed_count` (`0..count`) in `a0`.
  5. `MICROS_GRANT_EXT_VALIDATE = 5`: `a1 = remote_endpoint`, `a2 = grant`,
     `a3 = grant_offset`, `a4 = length`, `a5 = required_permissions`, `a6 = 0`.
     Resolves direct or extended chains up to depth 5 without copying bytes or
     mutating `FAULTED` state.

### 4. Bounded Indirect Resolution, Bitmask Indexing, and Endpoint Close

- Indirect resolution walks up to `MICROS_GRANT_EXT_MAX_DEPTH = 5` hops,
  tracking visited extended slots in a `uint64_t visited_mask` so cycles fail
  closed with `STATE`, depth > 5 fails closed with `STATE`, every hop checks
  live active grantor/grantee match (exact or wildcard `ANY`), intersects
  `permissions`, and composes optional `[sub_offset, sub_length)` narrowing
  with overflow-safe bounds checks against the terminal `DIRECT` or `MAGIC`
  window.
- `struct micros_grant_ext_registry` (~5.1 KB static storage) maintains an
  `O(1)` free list (`free_head`) and per-endpoint 64-bit participant bitmasks
  `endpoint_slots[MICROS_PROCESS_CAPACITY]` indexing `grantor`, exact `grantee`,
  and `MAGIC`/`INDIRECT` `target_endpoint`:
  - `micros_grant_ext_close_endpoint()` runs in `O(1)` when `mask == 0` and
    `O(owned)` otherwise, automatically revoking grants on
    `PM_CONTROL_EXIT_BEGIN`, `PM_CONTROL_KILL_BEGIN`, `PM_CONTROL_EXIT_DETACH`,
    `PM_CONTROL_EXEC_BEGIN`, and `PM_CONTROL_EXEC_FINISH` (preserving ADR-0157
    transactional `exec()` revocation across image/privilege replacement),
    while bootstrap completion rejects sealing the launcher endpoint into
    `SOURCE_ONLY` if any active extended grant references it.

## Consequences

- Closes `SOM-25` and `B05-E007` with complete MINIX 3 delegated, trusted
  magic, wildcard, `CPF_TRY` fault-marked, and `SYS_VSAFECOPY` vectored grant
  semantics.
- Preserves existing 32-bit direct grant structures, `_Static_assert` bounds,
  and all v0.1/Milestone 7-9 server behavior unchanged.

## Verification

- Native ASan/UBSan test `grant-ext` (`tests/host/grant_ext_test.c`): unit
  tests covering `DIRECT`/`INDIRECT`/`MAGIC`/`WILDCARD`, depth 5 pass & depth 6
  fail, cycle rejection, permission & sub-range narrowing, `GRANT_MAGIC` /
  `GRANT_WILDCARD` privilege checks, `CPF_TRY` fault marking + `INSPECT` +
  `REVOKE_FAULTED` (`1`) vs clean (`0`), `VSAFECOPY` ordering & partial-progress
  semantics across mixed direct/extended grants, `GENERATION_MAX` quarantine,
  endpoint close teardown, and a 3,000-step randomized independent reference
  model with replayable seed and operation trace.
- Native wrapper test `user-runtime` (`tests/host/runtime_wrapper_test.c`).
- Real RISC-V64 QEMU integration gate `test-qemu-grant-ext`
  (`kernel/tests/grant/grant_ext_test.c`, `tests/qemu/grant_ext_probe.c`):
  four isolated Sv39 U-mode processes verifying privilege gating, indirect
  delegation (1-hop, 5-hop, 6-hop fail, cycle fail, narrowing), trusted magic
  and wildcard grants, real Sv39 unmapped/read-only `CPF_TRY` fault marking and
  `REVOKE_FAULTED`, mixed `VSAFECOPY` full completion and mid-vector partial
  progress, endpoint-close reclamation, and exact frame/object baseline cleanup.
