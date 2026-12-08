# ADR-0179: Dynamic IRQ Routing and Shared Interrupt Ownership (SOM-03)

- Status: Accepted
- Date: 2026-12-08
- Deciders: micros maintainers
- Milestone: Milestone 7 / Driver Discovery Architecture (`SOM-03`)

## Context

Under [ADR-0012](0012-console-and-irq-handoff.md) and
[ADR-0047](0047-tty-console-handoff-and-serial-protocol.md), external interrupt
routing in `micros` is hardcoded to a single manifest-bound PLIC source
(`MICROS_TTY_UART_IRQ_SOURCE = 10`) owned exclusively by the `TTY` service. Any
other external interrupt source causes `micros_tty_interrupt_dispatch()` to
panic, and the kernel PLIC driver only tracks one source priority register and
one enable bit.

`SOM-03` in the
[staged-omission manifest](../research/posix-staged-omission-manifest.md)
requires replacing this single-source substitute with a MINIX-inspired dynamic
IRQ routing mechanism before adding additional interrupt-driven device drivers
(such as interrupt-driven VirtIO block or VirtIO network drivers):

- bounded per-source IRQ hook chains supporting both exclusive and shared
  interrupt ownership;
- privilege-profile IRQ authorization masks plus dynamic per-endpoint IRQ
  policy delegation/revocation by a policy service such as `RS`;
- level-triggered PLIC claim, mask, driver notification, explicit driver
  reenable, and PLIC completion only once every notified live owner has drained
  its device and reenabled (or detached);
- generation-tagged IRQ hook handles and automatic endpoint-close / process-exit
  teardown so a crashed or restarted driver never leaks routes, retains stale
  authority, or starves a co-owner on a shared source;
- full coexistence with existing `TTY` console handoff (PLIC source `10`) and
  fatal panic PLIC seizure.

## Decision

### 1. Multi-source PLIC controller extension (`kernel/platform/plic_core.{h,c}`, `kernel/platform/plic.{h,c}`)

- Extend `struct micros_plic_registers` with an optional `volatile uint32_t *priority_base`
  pointing at the already-mapped Sv39 PLIC priority page
  (`MICROS_RISCV_PLIC_PRIORITY_PAGE_BASE = 0x0c000000`, zero extra page-table
  frames). Single-source legacy fixtures leaving `priority_base == NULL`
  continue to work unchanged.
- Track `dynamic_priority_mask` and `dynamic_enabled_mask` across PLIC external
  sources `1..31` (supervisor enable word 0 at `0x0c002080`), while keeping
  `TTY` source `10` tracked independently by the existing `phase` state
  machine.
- Provide explicit source primitives (`configure_source`, `unconfigure_source`,
  `mask_source`, `unmask_source`, `complete`) and update
  `micros_plic_controller_validate()`, `claim()`, `complete()` (enforcing
  RISC-V PLIC Section 7 by rejecting completion of disabled sources with
  `MICROS_PLIC_ERROR_STATE`), and `panic_disable()` to cover both `TTY` and
  active dynamic IRQ sources.
- Enable RISC-V supervisor external interrupts (`SIE.SEIE`) whenever either the
  `TTY` route or any dynamic IRQ source is enabled, and disable `SIE.SEIE` when
  no external IRQ source remains enabled or during panic seizure.

### 2. Privilege-profile IRQ masks and dynamic per-endpoint IRQ policy

- Add `uint32_t irq_mask` to `struct micros_privilege_profile` (occupying 4
  bytes of existing alignment padding before `kernel_operations`, preserving
  `sizeof(struct micros_privilege_profile) == 64`). Bit `0` is forbidden
  (source `0` is PLIC "no interrupt"), and a nonzero `irq_mask` requires
  `MICROS_PRIVILEGE_OPERATION_RECEIVE`.
- Add kernel operation bits in `include/micros/bootstrap.h`:
  - `MICROS_KERNEL_OPERATION_IRQ_CONTROL = UINT64_C(0x80)` (register,
    unregister, reenable, mask, and query authorized IRQ routes);
  - `MICROS_KERNEL_OPERATION_IRQ_POLICY = UINT64_C(0x100)` (grant and revoke
    per-endpoint allowed IRQ bitmasks dynamically, optionally permitted on
    `RS`).
- Reserve kernel notification event bits `16..47`
  (`MICROS_KERNEL_EVENT_IRQ_MASK = UINT64_C(0xffffffff) << 16`) for dynamic IRQ
  deliveries, completely disjoint from existing kernel events (`bits 0..8`).
- Allow `BLK` profiles to optionally hold
  `MICROS_KERNEL_OPERATION_BLK_CONTROL | MICROS_KERNEL_OPERATION_IRQ_CONTROL`
  with `irq_mask` restricted to QEMU `virt` VirtIO-MMIO sources `1..8`
  (`MICROS_IRQ_VIRTIO_MASK = UINT32_C(0x000001fe)`), and allow `RS` profiles to
  optionally hold `MICROS_KERNEL_OPERATION_IRQ_POLICY`. All existing manifest
  topologies with `irq_mask == 0` remain valid unchanged.

### 3. Kernel IRQ router and `MICROS_SYSCALL_ABI_IRQ_CONTROL` (syscall 20)

- Implement portable router core in `kernel/irq/irq_core.{h,c}` with:
  - `MICROS_IRQ_SOURCE_MAX = 31` per-source descriptors (`UNROUTED`, `ARMED`,
    `MASKED`, `IN_SERVICE`);
  - `MICROS_IRQ_HOOK_CAPACITY = 16` bounded hook records (`FREE`, `ENABLED`,
    `MASKED`, `AWAITING_REENABLE`) with `MICROS_IRQ_SHARED_LIMIT = 4` routes
    per source and generation-tagged `micros_irq_hook_t` handles
    (`(generation << 8) | slot`, `generation >= 1`);
  - intrusive per-source and per-owner doubly-linked hook chains so interrupt
    dispatch (`O(k)`, `k <= 4`) and endpoint teardown (`O(owned)`) perform zero
    full-capacity scans;
  - per-endpoint dynamic policy slots bound to exact generation-tagged
    `micros_endpoint_t` values.
- Add `MICROS_SYSCALL_ABI_IRQ_CONTROL = 20` (`include/micros/irq.h`) with six
  commands:
  1. `MICROS_IRQ_CONTROL_REGISTER (1)`: authorize caller for `source` (static
     `profile->irq_mask` with `IRQ_CONTROL` or dynamic endpoint policy), reject
     active `TTY` source `10`, enforce `SHARED` vs `EXCLUSIVE` compatibility
     and unique `(owner, source, notify_bit)`, write generation-tagged handle
     to validated user memory, and arm PLIC unless `START_MASKED`.
  2. `MICROS_IRQ_CONTROL_UNREGISTER (2)`: verify exact owner and live hook
     generation, detach hook, complete/re-arm PLIC if `pending_acks` reaches
     zero, and disable PLIC source when the last route detaches.
  3. `MICROS_IRQ_CONTROL_REENABLE (3)`: verify exact owner and live generation;
     accept `AWAITING_REENABLE` (decrementing `pending_acks` and writing PLIC
     `complete(source)` + unmasking only when `pending_acks == 0`) or `MASKED`
     (unmasking and re-arming PLIC if source was `MASKED`). Reject duplicate
     reenable on an already-`ENABLED` hook with `MICROS_SYSCALL_ABI_STATE`.
  4. `MICROS_IRQ_CONTROL_MASK (4)`: verify exact owner and live generation;
     mask hook, release any pending ack (completing PLIC if `pending_acks == 0`
     without re-enabling if no other hook is `ENABLED`), and mask PLIC when all
     hooks on the source are masked.
  5. `MICROS_IRQ_CONTROL_SET_POLICY (5)`: require `IRQ_POLICY` authority and a
     live target endpoint whose profile permits `RECEIVE`; update that
     endpoint's dynamic `allowed_irq_mask` and immediately detach any existing
     hooks on newly revoked sources (completing/re-arming PLIC cleanly).
  6. `MICROS_IRQ_CONTROL_QUERY (6)`: write a versioned 32-byte
     `struct micros_irq_source_info` snapshot into validated user memory.
- Dispatch external interrupts in `kernel/trap/trap_interrupt.c` through a
  unified PLIC claim path: `source == 0` is spurious; `TTY`-owned source `10`
  uses `micros_tty_interrupt_dispatch_claimed()`; dynamically routed sources
  mask the source in PLIC, mark `IN_SERVICE`, deliver
  `MICROS_IPC_TYPE_KERNEL_NOTIFICATION` with each enabled hook's `notify_bit`
  to live owners, and hold PLIC completion until all notified hooks reenable,
  mask, unregister, or detach.
- Hook `micros_irq_runtime_detach_endpoint()` into PM endpoint exit teardown
  (`kernel/pm/pm_control_syscall_exit.c`) so driver death never leaks hooks,
  retains policy, or stalls co-owners on shared sources.

### 4. Async VirtIO-blk IRQ commands for real hardware verification

- Extend `MICROS_SYSCALL_ABI_BLK_CONTROL` (`include/micros/blk.h`) with three
  additive commands while preserving `struct micros_blk_device_info` and all
  existing synchronous `IDENTIFY`/`TRANSFER`/`FLUSH` behavior:
  - `MICROS_BLK_CONTROL_IRQ_INFO (4)`: return the discovered VirtIO-MMIO
    device's hardware PLIC IRQ source (`1..8`);
  - `MICROS_BLK_CONTROL_SUBMIT_READ (5)`: submit one bounded `1..8`-sector
    VirtIO-blk read without polling or acknowledging `INTERRUPT_ACK`, allowing
    QEMU `virt` to assert the real level-triggered PLIC IRQ line;
  - `MICROS_BLK_CONTROL_COMPLETE_READ (6)`: verify ring completion, copy sector
    data to validated user memory, and acknowledge `VIRTIO_MMIO_REG_INTERRUPT_ACK`.

## Consequences

- `micros` completes `SOM-03`, removing the single-source hardcoded PLIC limit
  and enabling interrupt-driven user-space device drivers (VirtIO-blk, future
  VirtIO-net, and shared PCI/MMIO sources) without violating Sv39 or capability
  isolation.
- Existing `TTY` console handoff, panic seizure, `BLK`, `MFS`, and shell tests
  retain exact backward compatibility.

## Verification

- Native host ASan/UBSan tests:
  - `plic_test` extended for multi-source PLIC priority/enable/mask/complete
    and panic disable invariants;
  - `irq_core_test` (`irq-core` CTest) covering registration, shared/exclusive
    rules, claim/mask/notify/reenable/complete, stale-handle and wrong-owner
    rejection, dynamic `SET_POLICY` grant/revoke mid-service, endpoint-close
    teardown mid-service without starving co-owners, and a 2,000-step
    randomized model test verified against an independent reference model;
  - `blk-control` and `bootstrap-manifest` extended for async VirtIO-blk IRQ
    commands and optional `IRQ_CONTROL`/`IRQ_POLICY` profile checks.
- Real RISC-V64 QEMU integration test `test-qemu-irq-routing`:
  - Boots a 7-service topology (`bootstrap-launcher`, `VM`, `PM` acting as
    zero-privilege co-owner Driver B via `irq_routing_peer.c`, `TTY` owning
    real UART0 PLIC source `10`, `VFS` acting as test orchestrator via
    `irq_routing_client.c`, `RS` holding `IRQ_POLICY` via `irq_routing_rs.c`,
    and `BLK` holding `BLK_CONTROL | IRQ_CONTROL` on VirtIO sources `1..8` as
    Driver A via `irq_routing_blk.c`) with a real VirtIO-blk disk on QEMU
    `virt`;
  - Verifies real multi-source PLIC coexistence (`TTY` source `10` + VirtIO-blk
    source `1..8`), real shared-source level-triggered interrupt delivery to two
    drivers with explicit storm-free `REENABLE` ordering and hardware
    `INTERRUPT_ACK`, consecutive re-armed interrupts, `RS` dynamic `SET_POLICY`
    grant and mid-service revocation without starving Driver A, unauthorized /
    stale-handle / wrong-owner / TTY-conflict / exclusive-conflict rejections,
    and clean PLIC teardown back to baseline.
