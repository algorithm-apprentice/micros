# ADR-0275: Runtime-Adaptive `Sv48` Four-Level Paging and `Zicbom` Hardware DMA Cache Maintenance

- Status: Accepted
- Date: 2026-12-22
- Refines: ADR-0018, ADR-0260, ADR-0264, ADR-0265

## Context

Milestones 17 through 25 delivered a higher-half relocatable `Sv39` microkernel
(`0xffffffff80000000` kernel image, `0xffffffc000000000` 192 GiB linear physmap,
`0x0000000000010000..0x0000004000000000` 256 GiB user VA) and pure user-space
MMIO/DMA drivers (`DEVICE_CONTROL`, `NVMe`, `AHCI`, `e1000`, `xHCI`, `FB`,
`INPUT`, `VirtIO`, `SPI-SD`, `Cadence GEM`).

Two foundational RISC-V64 architectural limits remain for modern physical
RISC-V64 silicon and multi-hundred-GiB systems:

1. **Hardcoded 3-level `Sv39` paging**:
   - `arch/riscv64/boot.S`, `arch/riscv64/mmu.S`, `kernel/memory/address_space.c`,
     `kernel/memory/user_address_space*.c`, and `kernel/execution/` hardcode
     `satp.MODE = 8` (`Sv39`, 3 levels, 256 GiB kernel VA ceiling).
   - Modern RISC-V64 cores (QEMU `virt` default `rv64`, SiFive P550/P670,
     SpacemiT, SG2042) natively support 4-level `Sv48` (`satp.MODE = 9`, 48-bit
     canonical VA), while embedded/older cores (`sifive_u` U54, `-cpu rv64,sv48=off`)
     implement only `Sv39`.
2. **Cache-coherent DMA assumption**:
   - Physical RISC-V64 SoCs (e.g., StarFive JH7110, T-Head C910/C906, SiFive
     non-coherent PCIe root complexes) require explicit Cache-Block Management
     Operations (`Zicbom`: `cbo.clean`, `cbo.inval`, `cbo.flush`) around DMA
     transfers. Currently `DEVICE_CONTROL` exposes `DMA_PIN` / `DMA_UNPIN` but
     has no DMA cache-maintenance primitive and FDT parsing ignores
     `riscv,cbom-block-size` and `zicbom`.

## Decision

1. **Runtime-Adaptive `Sv48` / `Sv39` Boot & Zero-Allocation Per-Process L3 Roots**:
   - `arch/riscv64/boot.S` builds both `early_boot_l2` (identical to `ADR-0264`)
     and a 4 KiB `early_boot_l3` in `.bss` (`early_boot_l3[511] -> early_boot_l2`
     covering `0xffffff8000000000..0xffffffffffffffff`, including the entire
     existing `0xffffffc000000000` physmap and `0xffffffff80000000` kernel image,
     plus temporary identity slot `early_boot_l3[P >> 39] -> early_boot_l2`).
   - Using the RISC-V Privileged Spec WARL `satp` contract, `boot.S` attempts
     `satp = (9 << 60) | (early_boot_l3 >> 12)` and reads `satp` back. If
     `MODE == 9` sticks, `riscv_mmu_mode_active = 9` (`Sv48`) is latched for the
     boot hart and all OpenSBI HSM secondary harts; otherwise it seamlessly
     activates `satp = (8 << 60) | (early_boot_l2 >> 12)` with
     `riscv_mmu_mode_active = 8` (`Sv39`).
   - Post-boot, `kernel/memory/mmu_runtime.c` maintains static `.bss` L3 root
     tables (`1` kernel L3 + `PROCESS_CAPACITY` per-process L3s + `1` test
     fallback L3 = `264 KiB` total, **zero post-handoff frame allocations**,
     preserving the `frame_ownership` seal and `VM_LOAD_PAGE_TABLE_FRAME_COUNT`
     unchanged):
     - Kernel L3: `L3[511] = table_pte(kernel_l2_pa)`, `L3[0..510] = 0`.
     - Process `slot` L3: `L3[0] = table_pte(proc_l2_pa)`,
       `L3[511] = table_pte(kernel_l2_pa)`, resolved lock-free in `O(1)` via
       atomic loads from the `frame_ownership` ledger's `owners[]` table.
       Under `Sv48`, `proc_l2->entries[256..511]` stays zeroed so the kernel
       higher half is never aliased into lower canonical VA
       `[0x4000000000, 0x8000000000)`.
     - Every process owns a unique hardware `satp.PPN`, and `L3[0]` is cleared
       on bootstrap destroy, post-handoff process teardown, and `execve` root
       swap (`riscv_mmu_clear_process_l3`).
   - `include/micros/sv39.h` and `kernel/memory/sv39.c` gain portable `Sv48`
     4-level primitives (`sv48_virtual_address_is_canonical`, `sv48_vpn_index`,
     `SV48_LEVEL_COUNT = 4`), and `MICROS_MMU_READY` reports `mode=sv48` or
     `mode=sv39` honestly.

2. **FDT `Zicbom` Discovery & `DEVICE_CONTROL_DMA_SYNC` (Command `9`)**:
   - `kernel/platform/fdt.c` parses `/cpus/cpu@*` `mmu-type` (`riscv,sv48` /
     `riscv,sv57`), `riscv,cbom-block-size` (validated power-of-two `16..4096`),
     and `riscv,isa` / `riscv,isa-extensions` (`zicbom`), recording
     `has_sv48`, `has_zicbom`, and `cbom_block_size` in `struct platform_info`,
     `struct platform_snapshot` (`/proc/platform`), and
     `struct device_slot_snapshot`.
   - `arch/riscv64/mmu.S` provides `riscv_cbo_clean_line`,
     `riscv_cbo_flush_line`, `riscv_cbo_inval_line`, and `riscv_cbo_fence`
     using exact `.word` encodings (`0x0015200f`, `0x0025200f`, `0x0005200f`,
     keeping `-march` locked to `ADR-0259` `rv64imac_zicsr_zifencei`), wrapped
     by `riscv_dma_sync_phys_range()` in `kernel/memory/mmu_runtime.c`.
   - `DEVICE_CONTROL_DMA_SYNC` (`a0=9, a1=user_va, a2=len, a3=direction`)
     verifies that every 4 KiB page in `[user_va, user_va + len)` (`1..65536`
     bytes) is actively DMA-pinned by the calling `(process, endpoint)`, maps
     each pinned physical range via kernel physmap, and executes:
     - `DEVICE_DMA_SYNC_TO_DEVICE (1)`: `cbo.clean` + `fence rw,rw`;
     - `DEVICE_DMA_SYNC_FROM_DEVICE (2)`: `cbo.flush` on unaligned edge cache
       lines (preserving adjacent dirty bytes in shared cache lines) +
       `cbo.inval` on full aligned interior cache lines + `fence rw,rw`;
     - `DEVICE_DMA_SYNC_BIDIRECTIONAL (3)`: `cbo.flush` + `fence rw,rw`;
     - When `cbom_block_size == 0`, executes `fence rw,rw` without trapping.
   - User-space DMA drivers (`servers/blk/blk_service.c`, `lib/runtime/runtime.c`)
     automatically invoke `DEVICE_CONTROL_DMA_SYNC` around DMA I/O whenever
     `cbom_block_size != 0` (zero syscall overhead on coherent systems).

## Verification

- Native host ASan/UBSan CTests:
  - `sv39-encoding` (`tests/host/sv39_test.c`): `Sv48` 48-bit canonical checks and
    4-level VPN0..VPN3 extraction alongside `Sv39`.
  - `fdt-parser` (`tests/host/fdt_test.c`): `riscv,sv48`, `riscv,isa`
    (`zicbom`), `riscv,isa-extensions`, and `riscv,cbom-block-size` parsing and
    malformed block-size rejection.
  - `device-control` (`tests/host/device_control_test.c`): `DMA_SYNC` pinned-page
    authority, cross-process rejection, range validation, and safe edge-flush
    planning.
- Real QEMU verification:
  - Default QEMU `virt` gates (`test-qemu-mmu`, `test-qemu-shell`,
    `test-qemu-board-image`, `test-qemu-os-full`) boot in hardware **`Sv48`**
    (`MICROS_MMU_READY mode=sv48`); `sifive_u` gates (`test-qemu-shell-sifive-u`,
    `test-qemu-sifive-u-ext2-root`) automatically fall back to **`Sv39`**.
  - Dedicated 4-hart QEMU gate `test-qemu-sv48-zicbom`
    (`tools/run_qemu_sv48_zicbom.py`) verifies: (a) 4-hart `virt` with
    `-cpu rv64,sv48=on,zicbom=on,cbom_blocksize=64` + NVMe ext2 root (`mode=sv48`,
    `/proc/platform` reports `mmu_mode : sv48` and `cbom_block_size : 64`, live
    `Zicbom` DMA sync on every NVMe read/write across reboot, `e2fsck -fn` 0
    errors, `resources=baseline`), and (b) explicit fallback verification with
    `-cpu rv64,sv48=off,zicbom=off` (`mode=sv39`, `cbom_block_size : 0`).
