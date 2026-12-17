# ADR-0263: Physical RISC-V64 Board Readiness, Multi-GiB RAM Windowing, Demand-Driven Capacity Scaling, Multi-Hart `sifive_u` SMP Validation, and Reproducible OpenSBI Bring-Up Packaging

- Status: Accepted
- Date: 2026-12-17
- Refines: ADR-0006, ADR-0043, ADR-0151, ADR-0204, ADR-0206, ADR-0207, ADR-0260, ADR-0261, ADR-0262

## Context

Milestones 15.1-15.3 ([ADR-0260](0260-generic-fdt-platform-discovery-and-multi-board-bringup.md),
[ADR-0261](0261-virtio-rng-virtio-9p-and-proc-platform.md),
[ADR-0262](0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md)) established
generic FDT platform discovery, multi-UART console handoff, dynamic PLIC
context binding, VirtIO-RNG/VirtIO-9p, and multi-disk GPT/MBR FAT32+ext2
storage.

Empirical testing against larger QEMU memory/SMP profiles (`virt -m 2G`,
`sifive_u -smp 5 -m 2G`) and auditing physical OpenSBI + Sv39 RISC-V64 boards
(SiFive HiFive Unleashed FU540 8 GiB, SiFive HiFive Unmatched FU740 16 GiB,
StarFive VisionFive 2 JH7110 4-8 GiB, Microchip PolarFire SoC Icicle Kit 2 GiB)
identified four concrete remaining gaps to complete Milestone 15:

1. **Multi-GiB physical RAM panic**: `MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES`
   is bounded to `262,144` frames (`1 GiB` of 4 KiB pages) so the static kernel
   frame-ownership ledger (`~4.3 MiB`) and VM boot info (`364 KiB`) remain fast
   and compact on 128 MiB targets. Empirically booting either `virt -m 2G` or
   `sifive_u -smp 5 -m 2G` panics immediately at `boot_foundation.c`
   (`MICROS_PANIC reason=frame-allocator-init`) because
   `micros_bootstrap_memory_initialize()` passes unclamped multi-GiB FDT
   `/memory` ranges directly to `micros_frame_allocator_initialize()`, which
   rejects >`262,144` managed frames with `ERROR_CAPACITY`. Multi-bank boards
   can also declare high DRAM banks above the `256 GiB` Sv39 low canonical
   identity limit.
2. **Physical SoC FDT, PLIC, and UART limits**:
   - `MICROS_PLIC_MAX_SOURCES = 127` (4 enable words) is smaller than physical
     SoC PLIC source counts (`riscv,ndev = 136` on StarFive JH7110, `186` on
     Microchip PolarFire SoC).
   - `MICROS_FDT_MAX_CPUS = 8` and `FDT_MAX_UART_CANDIDATES = 4` are too tight
     for 16-core systems and 6-UART SoCs such as StarFive JH7110 where
     `/chosen/stdout-path` can name a UART beyond the first four FDT nodes.
   - `servers/tty/tty_uart_bus.c` and `arch/riscv64/uart.c` preserve OpenSBI /
     U-Boot firmware baud divisors on `SIFIVE` and `DW_APB` UARTs, but still
     overwrite `DLL = 2, DLM = 0` on strided/32-bit `NS16550A` physical SoC
     UARTs (`reg-shift != 0` or `reg-io-width == 4`, e.g. PolarFire SoC),
     which scrambles the serial baud rate on non-QEMU clocks.
3. **Demand-driven service capacity ceilings**: under realistic multi-service
   and physical-storage workloads, `BLK` (`16` cache blocks = 64 KiB), `MFS`
   (`16` data cache slots = 64 KiB, `64` locks), `VFS` (`256` vnodes, `8`
   pipes, `16` Unix sockets, `64`-block tmpfs, `32` VFAT/9P node cache), and
   `NET` (`24` sockets, `16` IPv4 / `8` IPv6 routes, `32` firewall/conntrack/NAT
   entries, `16` ARP/NDP/bridge FDB entries) are unnecessarily tight relative
   to available RAM while still fitting cleanly inside single-page (`<= 4096`-B)
   IPC snapshots and `/proc/net/*` buffers.
4. **Bootable physical-board packaging and multi-hart `sifive_u` SMP gate**:
   - `arch/riscv64/boot.S` starts directly with `la sp, __boot_stack_top`, so a
     raw binary extracted with `llvm-objcopy -O binary` lacks the standard
     64-byte RISC-V Linux `booti` v0.2 header (`magic2 = "RSC\x05"`) required
     by U-Boot `booti` on physical RISC-V64 SBCs.
   - CI currently validates single-hart `sifive_u` (`test-qemu-shell-sifive-u`)
     but does not yet run a heterogeneous multi-hart `sifive_u` SMP + multi-GiB
     RAM gate (`-machine sifive_u -smp 5 -m 2G`: 1 E51 M-mode core + 4 U54 Sv39
     harts) or verify booting a packaged flat `micros.Image` binary end-to-end.

## Decision

### 1. Multi-GiB Physical RAM Windowing & `/proc/platform` RAM Telemetry

- Preserve `micros_frame_allocator_initialize()`'s strict capacity contract so
  standalone allocator unit tests continue verifying `ERROR_CAPACITY` on raw
  oversized inputs.
- Add a pure, portable, host-testable helper
  `micros_frame_allocator_window_ranges()` in
  `kernel/memory/frame_allocator.c` (declared in
  `include/micros/frame_allocator.h`) invoked by
  `kernel/memory/bootstrap_memory.c` before
  `micros_frame_allocator_initialize()`:
  - Clips every FDT `/memory` range to the Sv39 low canonical identity-mappable
    ceiling (`< 256 GiB`, `1ULL << 38`).
  - Subtracts all FDT `/memreserve/`, `/reserved-memory`, and `0 .. __kernel_end`
    reservations and windows the remaining available physical memory to at most
    `MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES` (`262,144` frames = `1 GiB`
    usable managed RAM), leaving excess RAM cleanly untouched and unmapped.
  - Records exact `struct micros_memory_window_summary` (`fdt_ram_bytes`,
    `managed_ram_bytes`, `clamped_ram_bytes`) and exposes those three `uint64_t`
    fields in `struct micros_platform_snapshot` (growing `micros_platform_snapshot`
    from `1504` to `1592` bytes alongside `MICROS_FDT_MAX_CPUS = 16`) and
    `/proc/platform` (`ram_fdt_bytes`, `ram_managed_bytes`, `ram_clamped_bytes`).

### 2. Physical SoC FDT, PLIC, and UART Readiness

- Raise `MICROS_PLIC_MAX_SOURCES`, `MICROS_PLATFORM_PLIC_MAX_SOURCES`, and
  `MICROS_CONSOLE_CONFIG_MAX_IRQ` from `127` (`4` enable words) to **`255`**
  (`8` 32-bit enable words) to cover physical SoCs including StarFive JH7110
  (`136`) and Microchip PolarFire SoC (`186`).
- Raise `MICROS_FDT_MAX_CPUS` from `8` to **`16`** and `FDT_MAX_UART_CANDIDATES`
  from `4` to **`8`** (still gracefully ignoring excess CPU nodes beyond `16`
  and starting up to `MICROS_HART_CAPACITY = 8` Sv39 harts).
- Preserve OpenSBI/U-Boot firmware baud divisors on strided or 32-bit `NS16550A`
  physical SoC UARTs (`reg_shift != 0 || reg_io_width == 4`) in both
  `servers/tty/tty_uart_bus.c` and `arch/riscv64/uart.c` (`uart_panic_seize()`
  and `uart_console_panic_is_active()`), keeping QEMU `virt`'s 8-bit
  (`reg_shift == 0 && reg_io_width == 1`) behavior unchanged.

### 3. Demand-Driven Service Capacity Scaling

Scale bounded static capacity tables across `BLK`, `MFS`, `VFS`, and `NET`
while keeping every binary IPC snapshot strictly within one `4096`-byte page
(largest snapshot `3520` B), raising `VFS_VIRTUAL_TEXT_CAP` to `12288` B
(streamed cleanly across multi-chunk `read()` offsets) so even saturated
IPv6 `/proc/net/{fw,conntrack,nat,bridge}` dumps never truncate rows, and
keeping `MICROS_PROCESS_CAPACITY = 64`, `MICROS_THREAD_CAPACITY = 128`,
`MICROS_HART_CAPACITY = 8`, and `MICROS_VFS_DESCRIPTOR_CAPACITY = 32`
(`ulimit -n` baseline) unchanged:

- **`BLK` (`include/micros/blk.h`)**:
  - `MICROS_BLK_CACHE_BLOCK_CAPACITY`: `16 -> 64` (256 KiB cache),
    `MICROS_BLK_CACHE_HASH_CAPACITY`: `32 -> 128`,
    `MICROS_BLK_RESIDENT_PAGE_LIMIT`: `48 -> 96`.
- **`MFS` (`include/micros/mfs.h`)**:
  - `MICROS_MFS_DATA_CACHE_SLOTS`: `16 -> 64` (256 KiB cache),
    `MICROS_MFS_LOCK_CAPACITY`: `64 -> 128`,
    `MICROS_MFS_RESIDENT_PAGE_LIMIT`: `128 -> 192`.
- **`VFS` (`servers/vfs/vfs_core.h`, `include/micros/vfs.h`)**:
  - `MICROS_VFS_VNODE_CAPACITY`: `256 -> 512`,
    `MICROS_VFS_VNODE_HASH_BUCKETS`: `512 -> 1024`,
    `MICROS_VFS_PIPE_CAPACITY`: `8 -> 16`,
    `MICROS_VFS_SOCKET_CAPACITY`: `16 -> 32`,
    `MICROS_VFS_TMPFS_INODE_CAPACITY`: `64 -> 128`,
    `MICROS_VFS_TMPFS_DIRENT_CAPACITY`: `128 -> 256`,
    `MICROS_VFS_TMPFS_BLOCK_CAPACITY`: `64 -> 128` (512 KiB tmpfs pool),
    `MICROS_VFS_VFAT_NODE_CAPACITY`: `32 -> 64`,
    `MICROS_VFS_9P_NODE_CAPACITY`: `32 -> 64`,
    `MICROS_VFS_RESIDENT_PAGE_LIMIT`: `416 -> 512`.
- **`NET` (`include/micros/net.h`, `servers/net/net_core.h`)**:
  - `MICROS_NET_SOCKET_CAPACITY`: `24 -> 32` (`32` worst-case IPv6 rows =
    `4033 <= 4096` B in `/proc/net/tcp`), `MICROS_NET_POLL_CAPACITY`: `24 -> 32`,
    `MICROS_NET_ARP_CAPACITY` / `MICROS_NET_ARP_SNAP_CAPACITY` /
    `MICROS_NET_NDP_CAPACITY`: `16 -> 32` (`micros_net_info_snapshot`: `2208` B),
    `MICROS_NET_ROUTE_CAPACITY`: `16 -> 32` (`784` B),
    `MICROS_NET_ROUTE6_CAPACITY`: `8 -> 16` (`784` B),
    `MICROS_NET_FW_RULE_CAPACITY`: `32 -> 48` (`3520` B),
    `MICROS_NET_CONNTRACK_CAPACITY`: `32 -> 48` (`3088` B),
    `MICROS_NET_NAT_ENTRY_CAPACITY`: `32 -> 48` (`3288` B),
    `MICROS_NET_BRIDGE_FDB_CAPACITY`: `16 -> 32` (`1304` B),
    `MICROS_NET_RESIDENT_PAGE_LIMIT`: `112 -> 160`.

### 4. Standard RISC-V `booti` `Image` Header & Reproducible Bring-Up Packaging

- Embed the official 64-byte **RISC-V Linux `booti` v0.2 Image header** at
  `_start` in `arch/riscv64/boot.S` (`code0 = j _start_entry`,
  `text_offset = 0x200000`, `image_size = __kernel_end - __kernel_start`,
  `flags = 0`, `version = 0x00000002`, `magic = "RISCV\0\0\0"`,
  `magic2 = "RSC\x05"`). Both ELF loaders (`-kernel micros.elf`, U-Boot
  `bootelf`) and flat-binary `Image` loaders (U-Boot `booti`, OpenSBI
  `FW_PAYLOAD`, QEMU `-kernel micros.Image`) execute the exact same build
  unmodified.
- Add `tools/package_board_image.py` (with host unit tests in
  `tests/host/test_package_board_image.py` and CMake preset
  `package-board-image`) generating a reproducible physical-board bundle:
  `micros.elf`, verified flat `micros.Image`, optional `rootfs.img`,
  `extlinux/extlinux.conf`, `uEnv.txt`, `manifest.json`, and `SHA256SUMS`.
- Document exact OpenSBI + U-Boot + serial-console bring-up and acceptance
  procedures in `docs/development/physical-board-bringup.md`.

### 5. CI Validation Gates

- **`test-qemu-smp-sifive-u`**: boots unmodified `riscv64-smp-test` kernel on
  `qemu-system-riscv64 -machine sifive_u -smp 5 -m 2G` (skipping E51 hart 0,
  bringing all 4 U54 Sv39 harts online, windowing 2 GiB physical DRAM to 1 GiB
  managed RAM, running full `/sbin/smptest`, and asserting `resources=baseline`).
- **`test-qemu-board-image`**: runs `package-board-image` (`tools/package_board_image.py`)
  on `riscv64-smp-test` (verifying `llvm-objcopy -O binary` parity, the 64-byte
  `RSC\x05` `booti` v0.2 header, and `SHA256SUMS` generation), and boots the
  flat raw `micros.Image` binary directly through OpenSBI on both
  `virt -smp 4 -m 2G` and `sifive_u -smp 5 -m 2G` through `/sbin/smptest`
  (`resources=baseline`).

## Consequences

- `micros` boots cleanly without panicking on real multi-GiB physical RISC-V64
  boards (`2 GiB`-`64 GiB`+ DRAM), multi-UART/high-IRQ SoCs (`<= 255` PLIC
  sources, `<= 16` FDT CPU nodes, `<= 8` UART candidates), and both ELF and
  standard U-Boot `booti` flat `Image` loaders.
- Storage (`BLK`/`MFS` 4x caches), `VFS` (2x vnodes/pipes/sockets/tmpfs/VFAT/9P),
  and `NET` (1.33x-2x sockets/routes/firewall/conntrack/NAT/ARP/FDB) scale to
  larger workloads while preserving all single-page IPC snapshot invariants and
  the `128 MiB` baseline memory budget.
- Completes Milestone 15 in [the roadmap](../roadmap.md).
