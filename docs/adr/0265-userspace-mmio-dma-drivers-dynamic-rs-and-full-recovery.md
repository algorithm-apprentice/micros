# ADR-0265: Pure User-Space MMIO/DMA Drivers, Scaled Grants, Dynamic `RS` Drivers, and Full Core-Service Recovery

- Status: Accepted
- Date: 2026-12-18
- Supersedes in part: ADR-0151's kernel `BLK_CONTROL` (`virtio_blk_mmio.c`) transport; ADR-0206's kernel `NET_CONTROL` (`virtio_net_mmio.c`) transport; ADR-0261's and ADR-0262's in-kernel `virtio_rng_mmio.c`, `virtio_9p_mmio.c`, and secondary `virtio_blk_mmio.c` `PLATFORM_CONTROL` handlers
- Refines: ADR-0045, ADR-0150, ADR-0179, ADR-0254, ADR-0264

## Context

Milestones 16 and 17 established parallel 3-shard CI, modular build/VFS
organization, a higher-half relocatable Sv39 kernel (`0xffffffff80000000` +
`192 GiB` direct physmap), a `256 GiB` low-canonical user virtual space, and a
`128 MiB` `VM` dynamic pool. Before Milestone 19 adds physical-board drivers
(`PCIe ECAM`, `NVMe`, `sifive,spi0` SD/MMC, `cdns,macb` GEM) and Milestone 20
removes the remaining Big Kernel Lock, four coupled architectural ceilings must
be closed together in Milestone 18 ([the roadmap](../roadmap.md)):

1. **In-kernel VirtIO device drivers (`1,810` LOC in S-mode)**:
   `kernel/blk/virtio_blk_mmio.c` (`590` LOC), `kernel/net/virtio_net_mmio.c`
   (`574` LOC), `kernel/platform/virtio_rng_mmio.c` (`293` LOC), and
   `kernel/platform/virtio_9p_mmio.c` (`353` LOC) still execute hardware ring
   management and DMA inside supervisor mode via device-specific syscalls
   (`BLK_CONTROL = 17`, `NET_CONTROL = 26`, and `PLATFORM_CONTROL = 27`
   subcommands `2..7`).
2. **Direct grant registry ceiling (`MICROS_GRANT_CAPACITY = 64`)**:
   `include/micros/grant.h` caps direct grants at `64` slots (`6`-bit slot
   index, scalar `uint64_t selected_slots` cancel mask), constraining
   concurrent user-space drivers, storage/filesystem pipelines, and future
   async `VFS` concurrency (Milestone 20).
3. **Static bootstrap slot ceiling (`MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12`)**:
   The unified full-OS manifest already occupies `11/12` static slots, with no
   generic mechanism for `RS` to launch non-bootstrap user-space driver
   processes (`APPLICATION` profile) and delegate revocable MMIO, DMA, and IRQ
   capabilities to them.
4. **Partial core-service fault recovery**:
   [ADR-0254](0254-live-rs-core-service-reincarnation.md) only covers `NET` and
   `SCHED`. A live U-mode hardware fault in `BLK`, `TTY`, or `MFS` still panics
   the kernel; `MFS` and `VM` cache `BLK`'s bootstrap endpoint without `DS`
   rotation and trap on `STALE_GRANT` during `BLK` teardown; `VFS` traps on
   `MFS` or `TTY` `DEAD_ENDPOINT` and lacks `MFS` `open_refs[]`/`swap_pinned_ino`
   resynchronization or `TTY` in-flight console recovery; and `tty_handoff_state`
   plus `diagnostic_reader` are strictly one-shot.

## First-Principles Constraints

1. **Zero post-handoff kernel RAM allocation ([ADR-0045](0045-static-vm-bootstrap-and-handoff.md))**:
   Once `VM_HANDOFF` commits, `VM` is the sole owner of all free physical RAM.
   The kernel must never call `micros_frame_allocator_allocate()` to create
   user-space MMIO page tables or DMA buffers.
2. **Zero-allocation MMIO window using the existing static stack L0 table**:
   Every process in `micros` (both static bootstrap services and `VM`-loaded
   `APPLICATION` processes) already owns a wired L0 leaf table covering
   `[0x7fe00000, 0x80000000)` (`VPN2 = 1, VPN1 = 511`), which is already an
   excluded static hole in `VM`'s dynamic VA allocator ([ADR-0264](0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md))
   and uses only `0x7ffff000` (static stack) and `0x7fffe000` (TTY UART0 /
   launcher manifest). Reserving `[0x7fe00000, 0x7ff00000)` (`256` pages =
   `1 MiB`, leaving a `1 MiB - 8 KiB` guard below `0x7fffe000`) as the
   kernel-managed user MMIO aperture requires **zero** page-table frame
   allocations, introduces **zero** shared page tables with `VM`, and preserves
   bit-for-bit `resources=baseline` snapshots across both dynamic driver exit
   and static core-service reincarnation.
3. **DMA pinning without stealing frames from `VM`**:
   User drivers allocate DMA rings and bounce buffers in their own `R | W`
   `VM_WIRED` memory (static `.bss` or faulted anonymous `mmap`) and pin
   4 KiB-aligned pages via `DEVICE_CONTROL_DMA_PIN`, receiving exact 64-bit
   physical addresses (compatible with `> 4 GiB` RAM and VirtIO 1.2 split
   virtqueues with scatter-gather `VIRTQ_DESC_F_NEXT`). While pinned, the
   kernel refuses `VM` reclaim, unmap, permission downgrade, replacement, and
   CoW sharing on those pages.
4. **Hardware quiesce before frame reuse (no DMA use-after-free)**:
   Every mapped MMIO window carries an optional generic quiesce write rule
   `(quiesce_offset, quiesce_value)` (e.g., `0x70 = 0` for VirtIO-MMIO v2
   `REG_STATUS`, or `0x14 = 0` for NVMe `CC` in Milestone 19) with zero
   device-specific protocol code in the kernel. On `MMIO_UNMAP`, policy
   revocation, process exit (`EXIT_DETACH`), `exec`, or core-service fault
   teardown/reincarnation, the kernel strictly executes:
   1. detach PLIC IRQ hooks (`micros_irq_runtime_detach_endpoint`),
   2. execute the generic MMIO quiesce write + `fence iorw, iorw` + MMIO readback,
   3. clear MMIO Sv39 leaf PTEs + 4-hart TLB shootdown,
   4. release DMA pins.
   Only after hardware DMA is halted may `VM` or `bootstrap_reincarnate` clear
   or reuse the driver's RAM frames.
5. **Preserved v0.1 and panic-test contracts**:
   Post-seal fault containment for `BLK`, `TTY`, `MFS`, `NET`, and `SCHED` is
   enabled strictly when `bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED`
   and an `RS` service binding is present in the manifest. Non-`RS` profiles
   (`test-qemu-shell`, `test-qemu-tty-owner-fault`, `test-qemu-mfs-root`, etc.)
   retain exact fatal-panic semantics.

## Decision

### 1. Scale Direct Grant Registry (`MICROS_GRANT_CAPACITY: 64 -> 256`)

- Update `include/micros/grant.h`:
  - `MICROS_GRANT_CAPACITY = 256`
  - `MICROS_GRANT_SLOT_BITS = 8`
  - `MICROS_GRANT_GENERATION_MAX = UINT32_C(0x00ffffff)` (`24`-bit generation
    preserving `(MICROS_GRANT_GENERATION_MAX << 8) | 255 == MICROS_GRANT_NONE`)
  - `MICROS_GRANT_MASK_WORDS = MICROS_GRANT_CAPACITY / 64` (`4` words)
  - Replace scalar `uint64_t selected_slots` in `struct micros_grant_cancel_plan`
    with `uint64_t selected_slots[MICROS_GRANT_MASK_WORDS]` and update
    `_Static_assert` size bounds accordingly.
- Convert all 64-bit slot bitmasks in `kernel/grant/grant.c` and
  `kernel/tests/spawn/elf_spawn_test_compare.c` to multi-word mask helpers.
- Optimize `target_page_is_reclaim_pinned_locked()` in
  `kernel/vm/vm_dynamic_syscall.c` to walk only the target process's
  `grants->participants[slot]` intrusive chains instead of scanning all 256
  grant slots on the page-reclaim hot path.
- Keep `MICROS_GRANT_EXT_CAPACITY = 64` unchanged (`320` total concurrent
  grants across direct + extended registries).

### 2. Least-Privilege `DEVICE_CONTROL` Syscall (`28`)

Add `MICROS_SYSCALL_ABI_DEVICE_CONTROL = 28` (`include/micros/syscall_abi.h`),
`include/micros/device_control.h`, and two capability bits in
`include/micros/bootstrap.h` (preserving `sizeof(struct micros_privilege_profile) == 64`):

- `MICROS_KERNEL_OPERATION_DEVICE_CONTROL = UINT64_C(0x2000)` (static profile
  authority for bootstrap drivers `BLK`, `NET`, `VFS` to map FDT-discovered
  non-console MMIO slots and pin bounded DMA pages);
- `MICROS_KERNEL_OPERATION_DEVICE_POLICY = UINT64_C(0x4000)` (`RS`-only
  authority to grant and revoke dynamic per-endpoint MMIO windows and DMA page
  budgets for arbitrary live `APPLICATION` driver endpoints).

Implement pure host-testable policy/state core in `kernel/device/device_core.{h,c}`,
runtime hooks in `kernel/device/device_runtime.{h,c}`, and syscall entry in
`kernel/device/device_syscall.{h,c}` with eight pure-mechanism commands:

1. `MICROS_DEVICE_CONTROL_QUERY_SLOTS (1)`: returns a fixed-size snapshot of
   FDT-discovered MMIO device slots (`base`, `size`, `irq_source`, `bus_kind`,
   and read-only `claimed` bit) to authorized callers (`DEVICE_CONTROL`,
   `DEVICE_POLICY`, or dynamic policy holders).
2. `MICROS_DEVICE_CONTROL_SET_POLICY (2)`: `DEVICE_POLICY`-only (`RS`); binds
   up to `MICROS_DEVICE_POLICY_MAX_WINDOWS = 4` unmanaged FDT-backed MMIO
   ranges `(pa_base, length, quiesce_offset, quiesce_value)` and a
   `max_dma_pages` budget (`0..32`) to an exact live generation-tagged
   `target_endpoint`. Setting a narrower/empty policy immediately quiesces,
   unmaps, and unpins any revoked windows/pins.
3. `MICROS_DEVICE_CONTROL_QUERY_POLICY (3)`: allows an endpoint with a dynamic
   `RS` policy (or static `DEVICE_CONTROL`) to inspect its own assigned MMIO
   windows and DMA budget.
4. `MICROS_DEVICE_CONTROL_MMIO_MAP (4)`: maps one authorized, page-aligned,
   exclusively-available unmanaged physical MMIO window (strictly excluding
   managed RAM, PLIC, and TTY UART0) as `R | W | U` (NX) into
   `[0x7fe00000, 0x7ff00000)` of the caller's existing stack L0 page table with
   4-hart TLB shootdown, recording `(quiesce_offset, quiesce_value)` and
   returning the mapped user VA.
5. `MICROS_DEVICE_CONTROL_MMIO_UNMAP (5)`: executes the quiesce write, unmaps
   the window's PTEs with 4-hart TLB shootdown, and releases exclusive
   ownership.
6. `MICROS_DEVICE_CONTROL_DMA_PIN (6)`: validates `1..16` 4 KiB-aligned
   caller-owned `R | W` `VM_WIRED` RAM pages within the caller's remaining
   DMA budget (`<= 32` pages total per endpoint), pins them against `VM`
   mutation/reclaim/CoW, and writes their 64-bit physical addresses to user
   memory.
7. `MICROS_DEVICE_CONTROL_DMA_UNPIN (7)`: releases caller-owned DMA pin(s).
8. `MICROS_DEVICE_CONTROL_CLOCK_MS (8)`: returns monotonic platform uptime in
   milliseconds (`riscv_read_time() * 1000 / timebase_hz`).

Wire `micros_device_runtime_classify_mmio_leaf()` into
`kernel/memory/user_address_space_validation.c` and
`kernel/memory/user_address_space_mapping.c` (treating mapped device MMIO
leaves as exceptional non-RAM leaves identical to TTY UART0), reject grants
intersecting `[0x7fe00000, 0x7ff00000)` in `kernel/grant/grant_copy_range.c`,
forbid `VM_DYNAMIC` unmap/protect/evict/fork-share/replace on DMA-pinned pages
in `kernel/vm/vm_dynamic_syscall.c`, and invoke
`micros_device_runtime_detach_endpoint()` on `PM_CONTROL_EXIT_DETACH`,
`PM_CONTROL_EXEC_BEGIN`/`PM_CONTROL_EXEC_FINISH`, and `bootstrap_reincarnate`.

### 3. Migrate All Four VirtIO Drivers Out of `kernel/` into `lib/virtio/`

- Create pure C17 user-space VirtIO-MMIO v2 driver library `lib/virtio/`:
  - `virtio_mmio_user.h` (U-mode MMIO register accessors with `fence iorw, iorw`
    and mockable `struct micros_virtio_mmio_ops` for host ASan/UBSan testing),
  - `virtio_blk.{h,c}` (4 KiB single-page virtqueue + scatter-gather `[hdr, data, status]`
    transfers, supporting both synchronous polling and async IRQ submit/complete),
  - `virtio_net.{h,c}` (4 KiB single-page RX/TX virtqueues + packet buffers),
  - `virtio_rng.{h,c}` (4 KiB single-page virtqueue + entropy bounce buffer),
  - `virtio_9p.{h,c}` (4 KiB single-page virtqueue + 3-page `8208`-byte
    scatter-gather TX/RX descriptor chains).
- Migrate all four drivers to user space:
  - `servers/blk/` runs `lib/virtio/virtio_blk.c` over `DEVICE_CONTROL`;
  - `servers/net/` runs `lib/virtio/virtio_net.c` over `DEVICE_CONTROL` + `IRQ_CONTROL`;
  - `servers/vfs/` runs `lib/virtio/{virtio_rng,virtio_9p,virtio_blk}.c` over
    `DEVICE_CONTROL` for standalone/RAMFS profiles (`test-qemu-virtio-periph`,
    `test-qemu-storage`) and overlays live user-space VirtIO inventory onto
    `/proc/platform` (with dynamic `"service.rng"` delegation when an
    `RS`-spawned driver owns the RNG slot);
  - `tests/qemu/irq_routing_blk.c` uses `lib/virtio/virtio_blk.c` +
    `DEVICE_CONTROL` + `IRQ_CONTROL` for real shared-IRQ hardware testing.
- **Delete all kernel VirtIO drivers**:
  - Remove `kernel/blk/` (`virtio_blk_mmio.{h,c}`, `blk_control_*`),
  - Remove `kernel/net/` (`virtio_net_mmio.{h,c}`, `net_control_*`),
  - Remove `kernel/platform/virtio_rng_mmio.{h,c}` and `kernel/platform/virtio_9p_mmio.{h,c}`,
  - Strip VirtIO probing/drivers from `kernel/platform/platform_control_{core,syscall}.{h,c}`,
    retaining `PLATFORM_CONTROL_QUERY_INFO` strictly as a read-only FDT
    metadata snapshot,
  - Retire syscalls `17` (`BLK_CONTROL`) and `26` (`NET_CONTROL`) in
    `kernel/trap/syscall.c` (returning `MICROS_SYSCALL_ABI_ARGUMENT`).

### 4. Dynamic `RS`-Spawned Hardware Driver Model (`/sbin/virtio-rngd`)

- Grant `RS` `MICROS_KERNEL_OPERATION_DEVICE_POLICY | MICROS_KERNEL_OPERATION_IRQ_POLICY`
  in `os-full` (`init_shell_bootstrap.c` + `bootstrap_manifest_profiles.c`).
- Extend `PM` `MICROS_PM_MESSAGE_SERVICE` (`OP_UP`), `RS` `MICROS_RS_MESSAGE_UP`,
  and `/sbin/service up` (`-M <pa>:<len>[:<qoff>:<qval>] -D <dma_pages> [-I <irq>]`)
  to attach an optional hardware capability descriptor to any dynamically
  spawned `APPLICATION` service (consuming zero bootstrap manifest slots).
- On initial `UP` and every automatic `CRASH_REPORT` respawn, `RS` applies
  `DEVICE_CONTROL_SET_POLICY` and `IRQ_CONTROL_SET_POLICY` to the live driver
  endpoint; on `DOWN` or terminal `FAILED`, `RS` revokes both policies.
- Ship `/sbin/virtio-rngd` (`user/drivers/virtio_rngd.c`), an isolated dynamic
  U-mode VirtIO-RNG driver running as an ordinary `APPLICATION` process
  (`CALL`-only `PM | VFS | VM`, preserving acyclic IPC) that queries its
  assigned policy via `DEVICE_CONTROL_QUERY_POLICY`, maps the real
  `virtio-rng` MMIO window, pins its DMA page, waits for `RS` to publish
  `"service.rng"` in `DS`, writes its pidfile atomically (`<pidfile>.tmp` +
  `rename`, retrying `EBUSY`), and feeds hardware entropy into `VFS`'s 512-byte ring pool through
  root-only `0600` `/proc/rng_driver` (validated against `DS` `"service.rng"`
  ownership), surviving `kill -9` + automatic `RS` respawn and clean
  `service down` (falling back seamlessly to `VFS` on-demand `virtio-rng`).

### 5. Extend Live `RS` Core-Service Reincarnation to `BLK`, `TTY`, and `MFS`

- Expand the post-seal `RS`-present recoverable core-service allowlist from
  `{NET, SCHED}` to `{BLK, TTY, MFS, NET, SCHED}` across
  `kernel/vm/vm_dynamic_syscall.c`, `kernel/boot/bootstrap_reincarnate.c`,
  `kernel/boot/bootstrap_control_core.c`, and
  `kernel/tests/spawn/elf_spawn_test_compare.c`.
- **Kernel `TTY` recovery hooks**:
  - On `TTY` fault teardown/reincarnation: complete any in-service PLIC TTY
    IRQ, disable PLIC TTY routing, reset `tty_handoff_state` to
    `STARTING / DISABLED`, reset `diagnostic_reader` registration, preserve
    FDT console config in `config.reserved[1..2]` alongside
    `config.reserved[0] = MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED`, and
    atomically rotate `tty_handoff_state.{process,thread,endpoint}` with
    `frame_ownership_rotate_process_generation()`.
  - `servers/tty/tty_service.c` accepts `REINCARNATED`, re-commits `TTY_CONTROL`,
    re-registers its diagnostic buffer, skips launcher `READY`, and notifies
    `VFS` with dedicated `MICROS_TTY_EVENT_REINCARNATED` (`0x40`).
- **PM <-> RS <-> DS supervision**:
  - `PM` registers `"blk"`, `"tty"`, and `"mfs"` alongside `"net"` and `"sched"`
    (`is_core_service = true`, `max_restarts = 4`, `ADMIN_READY`), publishing
    `"service.{blk,tty,mfs,net,sched}"` in `DS`.
  - When `PM` reincarnates `"blk"`, `PM` pushes the rotated `BLK` endpoint to
    `VM` via `MICROS_VM_CONTROL_UPDATE_BLK` (`12`, reusing the existing
    `PM -> VM` edge) BEFORE `RS` publishes the rotated `"service.blk"` to `DS`.
- **Transparent client reconnection and in-flight I/O retry**:
  - **`MFS -> BLK`**: grant `MFS` `DS | RS` call authority in `os-full`; tolerate
    `STALE_GRANT` on dead-endpoint revoke; refresh `BLK` via `DS`/`RS` and
    transparently retry `READ`/`WRITE`/`FLUSH` without latching `state->failed`.
  - **`VM -> BLK`**: pass `MICROS_BLK_WRITE_FLAG_FUA` on swap writes so swapped-out
    pages are durable before RAM reuse; tolerate `STALE_GRANT` on revoke;
    accept `PM`'s rotated `BLK` endpoint and retry swap-in faults cleanly via
    `fault_resume` when `BLK` rotates mid-read.
  - **`VFS -> MFS`**: tolerate `DEAD_ENDPOINT`/`STALE_GRANT`; resolve rotated
    `"service.mfs"` via `DS`/`RS`; update all three cached `MFS` endpoints;
    automatically send `MICROS_MFS_MESSAGE_MOUNT` (replaying the durable MFS v2
    journal), resynchronize every active root-MFS vnode's `open_refs[]` and
    `swap_pinned_ino` via `MICROS_MFS_MESSAGE_REOPEN` / `REPIN_SWAP`, and
    transparently retry the in-flight filesystem operation.
  - **`VFS -> TTY`**: tolerate `DEAD_ENDPOINT`/`STALE_GRANT`; resolve rotated
    `"service.tty"` via `DS`/`RS`; accept slot-matched rotated `TTY`
    notifications; clean up and transparently retry any in-flight
    `state->pending` console read/write while replaying cached `termios`
    settings to the reincarnated `TTY`.
- **Controlled fault injection**:
  - Add host-root-only (`euid == 0`, non-chrooted, root PID/MNT/NET namespaces)
    `0200` `/proc/service_ctl` accepting `crash blk`, `crash tty`, `crash mfs`,
    `crash net`, and `crash sched`, triggering genuine U-mode Sv39 store page
    faults (`sw 0xdeadc0de, 0(x0)`) in the target service.

## Consequences

- **Positive**:
  - Zero VirtIO device drivers remain anywhere in `kernel/`, shrinking the
    privileged TCB by ~2,800 lines of driver and control-syscall code.
  - `DEVICE_CONTROL` + `IRQ_CONTROL` + dynamic `RS` policies establish the
    exact reusable user-space driver foundation required by Milestone 19
    (`PCIe ECAM`, `NVMe`, `sifive,spi0`, `cdns,macb`) without growing
    `MICROS_BOOTSTRAP_SERVICE_CAPACITY`.
  - Scaling `MICROS_GRANT_CAPACITY` to `256` with `O(owned)` reclaim pin checks
    removes the 64-grant bottleneck ahead of Milestone 20 async `VFS`.
  - Live hardware crashes in `BLK`, `TTY`, `MFS`, `NET`, `SCHED`, and dynamic
    `RS` drivers recover transparently with zero data corruption and exact
    `resources=baseline` zero-leak verification.
- **Trade-offs**:
  - `struct micros_grant_registry` grows from `5,144` B to `~19` KiB and
    `struct micros_grant_cancel_plan` grows from `288` B to `1,080` B (well
    within `-Wframe-larger-than=5632` and the 16 KiB kernel thread stack).
  - `VM` ASLR entropy (`MICROS_VM_DYNAMIC_READ_ENTROPY`) drops its direct
    kernel `virtio-rng` call in favor of `riscv_read_time() ^ hart_mix`, while
    `/dev/urandom` and `/dev/random` continue pulling hardware `virtio-rng`
    entropy in user space.

## Verification

- `tools/check_docs.py` and `tools/check_posix_conformance.py`;
- Native host ASan/UBSan CTests including new `device-control` (`device_control_test.c`),
  updated `grant-*` (`256`-slot direct grants + randomized model), `lib/virtio/*`
  tests (`blk-control`, `net-control`, `virtio-periph`), `mfs-core`, `vfs-mfs`,
  `vm-swap`, `rs-core`, and `pm-coordinator`;
- Real RISC-V64 QEMU gates: `test-qemu-shell` (v0.1 128M), `test-qemu-grant`,
  `test-qemu-grant-syscall`, `test-qemu-blk`, `test-qemu-net`,
  `test-qemu-irq-routing`, `test-qemu-virtio-periph`, `test-qemu-storage`,
  `test-qemu-mfs`, `test-qemu-mfs-root`, `test-qemu-board-image`, and
  `test-qemu-os-full-{core,net,toolchain}` including Stage N21 live fault
  injection across `BLK`, `TTY`, `MFS`, `NET`, `SCHED`, and dynamic
  `RS`-spawned `/sbin/virtio-rngd` with two-boot durability and
  `resources=baseline`.
