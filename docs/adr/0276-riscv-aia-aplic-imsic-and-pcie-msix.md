# ADR-0276: RISC-V `AIA` (`APLIC` + `IMSIC`) Per-Hart Direct MSI Interrupt Controller and PCIe `MSI-X`

- Status: Accepted
- Date: 2026-12-22
- Refines: ADR-0001, ADR-0012, ADR-0179, ADR-0260, ADR-0265, ADR-0271, ADR-0275

## Context

Legacy RISC-V platforms route all external interrupts through a centralized
`PLIC` (`sifive,plic-1.0.0` / `riscv,plic0`) whose global claim/complete MMIO
registers serialize multi-hart interrupt handling and cannot accept direct
PCIe Message Signaled Interrupts (`MSI` / `MSI-X`).

Modern RISC-V64 silicon (RISC-V Advanced Interrupt Architecture v1.0,
`Ssaia`, emulated by `qemu-system-riscv64 -machine virt,aia=aplic-imsic`)
replaces the centralized `PLIC` with a split two-stage architecture:

1. **Supervisor `IMSIC` (`riscv,imsics`)**: each hart owns a private 4 KiB
   MMIO interrupt file (`seteipnum_le` at offset `0x000`) and hart-local
   indirect CSRs (`siselect = 0x150`, `sireg = 0x151`, `stopei = 0x15c`).
   Claiming and clearing the highest-priority pending external interrupt takes
   a single `csrrwi rd, stopei, 0` CSR instruction with zero MMIO latency or
   cross-hart lock contention.
2. **Supervisor `APLIC` (`riscv,aplic`)**: converts wired platform interrupts
   (console UART, VirtIO-MMIO, PCIe legacy `INTx`) into MSIs directed to a
   selected hart's `IMSIC` (`target[src] = (hart_file_idx << 18) | eiid`),
   while PCIe devices write `MSI-X` messages directly to the target hart's
   `IMSIC` MMIO page without traversing `APLIC`.

## Decision

1. **FDT `AIA` (`APLIC` + `IMSIC`) Discovery & `#interrupt-cells = 2` Support**:
   - `kernel/platform/fdt.c` parses `riscv,imsics` (selecting the Supervisor
     IMSIC domain whose `interrupts-extended` entries all target
     `FDT_RISCV_IRQ_S_EXT = 9`, resolving each CPU's `hart_imsic_file[c]`
     page index via `cpu_intc_phandles[c]`) and `riscv,aplic` (selecting the
     Supervisor APLIC whose `msi-parent` matches the S-mode IMSIC phandle).
   - `kernel/platform/fdt.c` parses PCIe `interrupt-map` entries for both
     `#interrupt-cells = 1` (`24` bytes/entry on `PLIC`) and
     `#interrupt-cells = 2` (`28` bytes/entry on `APLIC`), and records
     `pcie.has_msi` when PCIe `msi-parent` matches the S-mode IMSIC phandle.
   - `kernel/platform/platform_info.c` selects `AIA` automatically when
     both S-mode `APLIC` and S-mode `IMSIC` are valid (no overlap with RAM,
     UART, or other buses), retaining `PLIC` seamlessly on legacy boards
     (`virt` default, `sifive_u`).
   - `kernel/memory/address_space.c` and
     `kernel/memory/address_space_validation.c` map S-mode `APLIC` and `IMSIC`
     MMIO pages via the higher-half physmap when `platform_has_aia()` is true
     instead of `PLIC` pages.

2. **Portable `AIA` Controller Core & Unified Runtime Dispatch**:
   - `arch/riscv64/aia.h` provides S-mode `IMSIC` CSR accessors using numeric
     CSR encodings (`0x150`, `0x151`, `0x15c`), keeping `-march` locked to
     `ADR-0259` (`rv64imac_zicsr_zifencei`).
   - `kernel/platform/aia_core.{h,c}` implements the portable, host-testable
     `APLIC` (MSI delivery mode `domaincfg = 0x104`, `SM = Level1 (6)` for
     wired sources `1..num_sources`) + `IMSIC` state machine:
     - Boot hart and every OpenSBI HSM secondary hart (`smp_secondary_main`)
       initialize their private IMSIC file (`eidelivery = 1`, `eithreshold = 0`,
       `eie0/2/4/6` enabled for identities `1..num_ids`), allowing remote
       affinity migration and MSI allocation without cross-hart IPIs.
     - Wired sources `1..aplic_num_sources` (`<= 127`, strictly disjoint from
       the MSI-X pool) map 1:1 to IMSIC identity `eiid = source`. Upon
       claiming a wired source via `stopei`, `APLIC` masks that source
       (`clrienum = source`, absorbing any masked/unconfigured or duplicate
       in-flight wired MSI as spurious) until `complete(source)` checks
       `in_clrip[]`, writes `setipnum = source` while still masked if the
       level line remains high, and then unmasks via `setienum = source`
       (preserving exact level-triggered handshaking without duplicate MSIs);
       keeping a claimed source masked or unconfiguring it uses
       `complete_masked(source)` with zero `setipnum`/`setienum` writes.
     - Pure PCIe `MSI-X` vectors occupy the disjoint identity pool
       `[128, 128 + AIA_MSI_CAPACITY)` (`16` vectors), claimed directly from
       `stopei` with zero `APLIC` MMIO access on the interrupt hot path.
   - `kernel/platform/plic.c` dispatches transparently to either `aia_core`
     (when `platform_has_aia()`) or `plic_core` (when `PLIC` is active).

3. **Kernel `IRQ_CONTROL` MSI Allocation & User-Space PCIe `MSI-X`**:
   - `include/micros/irq.h`, `kernel/irq/irq_core.{h,c}`,
     `kernel/irq/irq_syscall.c`, and `lib/runtime/runtime.c` add:
     - `IRQ_CONTROL_ALLOC_MSI (9)`: authorized for callers holding non-zero
       `IRQ_CONTROL` profile or `RS`-installed IRQ policy; allocates an
       exclusive `MSI-X` vector (`eiid = 128..143`) bound to `(process,
       endpoint, notify_bit, target_hart)` (`IRQ_AFFINITY_AUTO` distributes
       round-robin across secondary harts on SMP) and returns a 32-byte
       `struct irq_msi_info` (`vector_id`, physical `msi_address`,
       `msi_data`, `target_hart_id`, opaque `handle`). Returns
       `SYSCALL_ABI_STATE` on non-AIA (`PLIC`) platforms.
     - `IRQ_CONTROL_FREE_MSI (10)`: releases an owned MSI handle; process/
       endpoint exit or `RS` crash cleanup (`irq_runtime_detach_endpoint`)
       automatically frees all MSI handles owned by the endpoint.
   - `lib/pcie/pcie.{h,c}` adds PCIe `MSI-X` capability discovery
     (`PCIE_CAP_ID_MSIX = 0x11`), table entry programming (`msg_addr_lo`,
     `msg_addr_hi`, `msg_data`, `vector_ctrl`), and safe masked enable/disable.
   - `servers/blk/blk_service.c` probes NVMe PCIe `MSI-X`, allocates a kernel
     MSI vector when `AIA` is active, programs MSI-X table entry 0 in NVMe
     BAR0, enables MSI-X with legacy `INTx` disabled, and initializes NVMe
     with `use_irq = true` so live NVMe completions deliver hardware PCIe
     `MSI-X` directly into the target secondary hart's `IMSIC`.
   - `struct platform_snapshot` (`/proc/platform`) reports
     `irq_controller : aia-aplic-imsic` (or `plic`), `aplic` / `imsic` MMIO
     bases, `ids`, live `msi_active`, and live `msi_delivered` count.

## Verification

- Native host ASan/UBSan CTests:
  - `fdt-parser` (`tests/host/fdt_platform_test.c`): S-mode vs M-mode `APLIC`
    and `IMSIC` disambiguation, per-hart phandle file-index mapping, 28-byte
    `#interrupt-cells = 2` PCIe `interrupt-map`, and `msi-parent` matching.
  - `aia-core` (`tests/host/aia_core_test.c`): `APLIC` MSI-mode register
    programming, level-sensitive claim-mask + `setipnum` completion, affinity
    migration, `MSI-X` vector allocation/free/recycle, and panic disable.
  - `irq-core` (`tests/host/irq_core_test.c`): `IRQ_CONTROL_ALLOC_MSI` /
    `FREE_MSI` authorization, unprivileged rejection, auto-affinity, direct
    MSI dispatch, and endpoint teardown cleanup.
  - `pcie-nvme` (`tests/host/pcie_nvme_test.c`): PCIe `MSI-X` capability walk
    (with cycle guard), table entry programming, and enable/disable control.
- Real QEMU verification:
  - Dedicated 4-hart QEMU gate `test-qemu-aia-msix`
    (`tools/run_qemu_aia_msix.py`): boots 4-hart QEMU `virt` with
    `-machine virt,aia=aplic-imsic` and PCIe NVMe `ext2` root across two cold
    boots verifying `Sv48` + `irq_controller : aia-aplic-imsic`, console UART
    interactive I/O through `APLIC -> IMSIC`, real hardware NVMe PCIe
    `MSI-X` deliveries (`msi_active=1`, `msi_delivered > 0`) on a secondary
    hart, `BLK` crash + `RS` reincarnation re-allocating MSI-X cleanly,
    cold-reboot SHA-256 persistence, `e2fsck -fn` (0 errors), and
    `resources=baseline`.
