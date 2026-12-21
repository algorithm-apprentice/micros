# Physical RISC-V64 Board Bring-Up Guide

This guide documents how to build, package, verify, and boot `micros` on
OpenSBI + Sv39 RISC-V64 boards and multi-board QEMU targets under
[ADR-0260](../adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md),
[ADR-0263](../adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md),
and
[ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md).

## Platform prerequisites

`micros` discovers platform hardware from the Flattened Device Tree (FDT)
passed by OpenSBI in `a1` (with boot hart ID in `a0`) and requires:

- **ISA and ABI**: `RV64IMAC` with `Zicsr` and `Zifencei` (LP64 soft-float,
  [ADR-0259](../adr/0259-lock-rv64imac-lp64-soft-float-abi.md)), Sv39 MMU
  (`mmu-type = "riscv,sv39"` or `"riscv,sv48"` / `"riscv,sv57"` configured in
  Sv39 mode). Non-MMU monitor cores (such as the SiFive FU540/FU740 E51 core)
  are excluded automatically.
- **Firmware**: OpenSBI v1.x S-mode handoff with legacy/standard `TIME`, `sIPI`,
  `RFENCE`, `HSM`, and `SRST` extensions.
- **Interrupt controller**: `sifive,plic-1.0.0` (or `riscv,plic0`) with up to
  `255` external IRQ sources (`MICROS_PLIC_MAX_SOURCES = 255`, `8` enable
  words) and per-hart S-mode contexts in `interrupts-extended` (up to `16`
  FDT CPUs parsed, up to `8` Sv39 runtime harts).
- **Serial console**: `chosen/stdout-path` (up to `8` UART candidates) matching
  one of:
  - `ns16550a` (8-bit contiguous or strided/32-bit `reg-shift` /
    `reg-io-width = 4`; firmware baud divisor is preserved automatically on
    strided or 32-bit physical SoC `ns16550a` UARTs),
  - `snps,dw-apb-uart` (Synopsys DesignWare APB UART with Busy Detect USR
    handling and firmware baud preservation), or
  - `sifive,uart0` / `sifive,fu540-c000-uart`.
- **Physical memory**: `/memory` banks of any size (including `2 GiB`, `4 GiB`,
  `8 GiB`, or multi-bank layouts with high banks above `4 GiB`). The kernel
  clips ranges to the `192 GiB` Sv39 direct physmap ceiling
  (`MICROS_KERNEL_PHYSMAP_SIZE`) and windows managed frames to
  `MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES` (`262,144` frames = `1 GiB`),
  reporting `ram_fdt_bytes`, `ram_managed_bytes`, and `ram_clamped_bytes` in
  `/proc/platform`.

## Packaging a reproducible board bundle

Build and package the unified 11-service OS image (`micros.elf`, flat `booti`
`micros.Image`, `rootfs.img`, `extlinux/extlinux.conf`, `uEnv.txt`,
`manifest.json`, and `SHA256SUMS`):

```bash
cmake --workflow --preset package-board-image
```

To build and package the standalone **NetBSD 10 native `ext2`** OS bundle
(`build/riscv64-os-full/netbsd-board-image/` with `rootfs.img` built from
scratch via `tools/build_netbsd_os_image.py`, zero `mfs-root.seed.img` overlay):

```bash
cmake --workflow --preset package-netbsd-board-image
```

Boot the standalone `netbsd-board-image` bundle directly on 4-hart QEMU `virt`
(even without attaching a NIC; `micros-net-service` cleanly falls back to
loopback-only networking when no VirtIO-Net or Cadence GEM device is present):

```bash
cp build/riscv64-os-full/netbsd-board-image/rootfs.img /tmp/micros-root.img
qemu-system-riscv64 -machine virt,aia=none -cpu rv64 -smp 4 -m 256M \
  -nographic -bios default \
  -kernel build/riscv64-os-full/netbsd-board-image/micros.Image \
  -global virtio-mmio.force-legacy=false \
  -drive file=/tmp/micros-root.img,if=none,format=raw,id=hd0 \
  -device virtio-blk-device,drive=hd0
```

The output directory `build/riscv64-os-full/board-image/` (or
`build/riscv64-os-full/netbsd-board-image/` for `package-netbsd-board-image`)
contains:

| File | Purpose |
| --- | --- |
| `micros.Image` | Flat RISC-V binary with standard 64-byte Linux `booti` v0.2 header (`RSC\x05`, `text_offset = 0x200000`, `image_size = __kernel_end - __kernel_start`) |
| `micros.elf` | Full ELF64 kernel image (for JTAG/GDB/OpenSBI ELF payload loading) |
| `rootfs.img` | Persistent MFS v2 root filesystem seed image (`package-board-image`, when `MICROS_BUILD_MFS_ROOT=ON`) or standalone `64 MiB` native Linux `ext2` NetBSD 10 OS root image (`package-netbsd-board-image`) |
| `extlinux/extlinux.conf` | U-Boot Distro Boot (`sysboot`) menu entry loading `/micros.Image` |
| `uEnv.txt` | U-Boot environment snippet for manual or scripted `fatload` + `booti` |
| `manifest.json` | Deterministic JSON header metadata and SHA-256 inventory (no timestamps) |
| `SHA256SUMS` | `sha256sum -c` manifest covering every file in the bundle |

To package an arbitrary kernel build (for example, a RAM-backed SMP shell image
that does not require disk drivers on initial bring-up) with an explicit board
DTB filename:

```bash
"${MICROS_PYTHON}" -E -S -B tools/package_board_image.py \
  --elf build/riscv64-smp-test/kernel/micros.elf \
  --output-dir build/riscv64-smp-test/board-image \
  --profile riscv64-smp-test \
  --fdt-name my-board.dtb \
  --objcopy /usr/lib/llvm-18/bin/llvm-objcopy
(cd build/riscv64-smp-test/board-image && sha256sum -c SHA256SUMS)
```

## RISC-V Linux `booti` v0.2 header contract

`arch/riscv64/boot.S` places the standard 64-byte RISC-V Linux `Image` header
at position-independent `_start` (default ELF LMA `0x80200000`, relocated into
the higher-half Sv39 VMA `0xffffffff80000000` before entering C code):

- `0x00` `code0`: uncompressed `jal x0, _start_entry` (`0x0400006f`, jumping
  `+64` bytes with `a0`/`a1` untouched)
- `0x04` `code1`: `0`
- `0x08` `text_offset`: `0x200000` (`2 MiB`)
- `0x10` `image_size`: `__kernel_end - __kernel_start` (page-aligned total
  footprint including `.bss`, boot stack, thread kernel stacks, and trap stacks
  so U-Boot never places the FDT inside kernel BSS)
- `0x18` `flags`: `0` (little-endian)
- `0x20` `version`: `0x00000002` (v0.2)
- `0x30` `magic`: `"RISCV\0\0\0"` (v0.1 compatibility)
- `0x38` `magic2`: `"RSC\x05"` (v0.2 magic)

## Booting with U-Boot and OpenSBI

### Option 1: U-Boot Distro Boot (`extlinux/extlinux.conf`)

Copy `micros.Image` and `extlinux/extlinux.conf` (and optionally your board
`.dtb` if referenced with `--fdt-name`) to the FAT32 boot partition (`mmc 0:1`).
U-Boot `sysboot` detects `/extlinux/extlinux.conf`, loads `/micros.Image`, and
transfers control via OpenSBI in S-mode with the board DTB (`$fdtcontroladdr`
or the selected `FDT` file).

### Option 2: Manual U-Boot `booti` over SD or TFTP

`micros.Image` is position-independent and boots directly at any 2 MiB-aligned
`DRAM_BASE + 0x200000` (for example `0x80200000` on QEMU `virt`, SiFive HiFive
Unleashed/Unmatched, and Microchip PolarFire SoC Icicle Kit; `0x40200000` on
StarFive VisionFive 2 JH7110; or `> 4 GiB` such as `0x100200000`):

```text
fatload mmc 0:1 ${kernel_addr_r} micros.Image
booti ${kernel_addr_r} - ${fdtcontroladdr}
```

Or with explicit `0x80200000` addresses and an external DTB over TFTP:

```text
tftpboot 0x80200000 micros.Image
tftpboot 0x88000000 board.dtb
booti 0x80200000 - 0x88000000
```

## Board-specific notes and current scope boundaries

1. **Higher-half relocatable Sv39 kernel (`0xffffffff80000000`) and `256 GiB` user window**:
   Under [ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md),
   `arch/riscv64/kernel.ld` links the kernel VMA at `0xffffffff80000000` (with
   default ELF LMA `0x80200000`), and position-independent `arch/riscv64/boot.S`
   discovers its runtime physical base via `auipc`, builds an early Sv39 boot
   page table (plus a secondary-hart trampoline for OpenSBI HSM), and switches
   to the higher half before entering C. The permanent kernel Sv39 root leaves
   the entire lower canonical half (`kernel_root->entries[0..255] == 0`,
   `256 GiB`) exclusively for user virtual space and maps physical RAM through a
   `192 GiB` linear direct physmap at `0xffffffc000000000` (excluding the kernel
   physical image to prevent W^X aliases). Unmodified `micros.Image` therefore
   boots directly via U-Boot `booti` at any 2 MiB-aligned physical address below
   `192 GiB`, including `0x40200000` (VisionFive 2 JH7110), `0x80200000`
   (`virt`/`sifive_u`/PolarFire), `0x90200000`, and `0x100200000` (`> 4 GiB`,
   all verified by `test-qemu-board-image`).
2. **Initial bring-up without physical storage drivers**:
   Milestone 15 provides FDT discovery, multi-UART, 255-IRQ PLIC, multi-GiB RAM
   windowing, and VirtIO-MMIO drivers (`virtio-blk`, `virtio-net`, `virtio-rng`,
   `virtio-9p`). Native board-specific SD/MMC, PCIe, and Ethernet MAC drivers
   are outside Milestone 15 scope. For physical-board serial and SMP bring-up,
   start with a RAM-backed profile (`riscv64-shell-test` or `riscv64-smp-test`)
   which embeds the full root filesystem in `ramfs` and requires only OpenSBI,
   FDT, PLIC, and UART.
3. **Verifying flat `Image` boot and multi-GiB SMP in QEMU first**:
   Before flashing an SD card, validate both `virt` and `sifive_u` multi-GiB
   SMP and flat `Image` boots locally:

   ```bash
   cmake --workflow --preset test-qemu-smp-sifive-u
   cmake --workflow --preset test-qemu-board-image
   ```

## Expected serial bring-up markers

On a `115200 8N1` serial console, a healthy multi-hart `2 GiB` boot prints:

```text
MICROS_BOOT 0.1.0
MICROS_FDT_READY ...
MICROS_FRAME_ALLOCATOR_READY managed=0x0000000000040000 free=0x0000000000040000 ...
MICROS_KERNEL_MAP vbase=0xffffffff80000000 pbase=0x0000000080200000 physmap=0xffffffc000000000
MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004
MICROS_INIT_TEST_READY pid=1
micros shell 0.1.0
micros$
```

If boot halts early:
- No output at all: confirm OpenSBI hands off to the 2 MiB-aligned `booti` load
  address in S-mode and that `chosen/stdout-path` points to a supported UART
  compatible string.
- `MICROS_PANIC reason=fdt-platform`: check that the DTB has a valid
  `sifive,plic-1.0.0` node with `interrupts-extended` entries for the boot hart
  S-mode context and `riscv,ndev >= uart_irq`.
- `MICROS_PANIC reason=frame-allocator-init`: verify `/memory` declares at
  least one usable range below the `192 GiB` direct physmap ceiling
  (`0x30_0000_0000`).
