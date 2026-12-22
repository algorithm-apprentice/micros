# ADR-0271: Pure User-Space PCIe `AHCI` (SATA), `Intel e1000` (GbE), and `xHCI` (USB 3.0) Drivers

- Status: Accepted
- Date: 2026-12-22
- Context: Milestone 24.1 (MINIX 3 parity Phase 2 - Real PCIe Hardware Drivers)

## Context

Milestone 23 delivered `RS` Live Update with SEF state transfer
([ADR-0269](0269-rs-live-update-sef-state-transfer-and-rollback.md)) and
independent `MIB` (`sysctl`), `PCI` (`/sbin/pcid`), and `goldfish-rtc`
services ([ADR-0270](0270-independent-mib-pci-services-and-goldfish-rtc.md)).
To achieve full MINIX 3 hardware-driver parity on RISC-V64 QEMU `virt` and
physical PCIe boards, `micros` needs real, end-to-end verified user-space
drivers for the three standard PCIe peripheral classes:

1. **SATA storage (`AHCI` 1.3.1)**: QEMU `ich9-ahci` (`8086:2922`, class
   `01:06:01`, ABAR in PCIe **BAR5** `0x24`), enabling native ext2 root boot
   and live `BLK` `RS` crash recovery over real SATA DMA hardware.
2. **Gigabit Ethernet (`Intel e1000` / 82540EM)**: QEMU `e1000` (`8086:100e`,
   class `02:00:00`, MMIO in **BAR0** `0x10`, 128 KiB), enabling DHCP/IPv4/IPv6
   networking and live `NET` `RS` crash recovery over PCIe Ethernet.
3. **USB 3.0 Host Controller (`xHCI` 1.0+)**: QEMU `qemu-xhci` (`1b36:000d`,
   class `0c:03:30`, 64-bit MMIO in **BAR0** `0x10`, 16 KiB), demonstrating
   true MINIX 3 least-privilege PCIe delegation: `/sbin/pcid` owns ECAM and
   enables BAR0, while a dynamic `RS`-supervised `/sbin/xhcid` daemon receives
   *only* its 16 KiB BAR0 MMIO window + bounded DMA pages, enumerates real
   USB devices (`usb-kbd`, `usb-storage`) via xHCI Command/Event/Transfer TRBs,
   and serves `/sbin/lsusb` over `/var/run/usb.sock`.

## First-Principles Constraints

1. **Zero new kernel syscalls and zero new bootstrap manifest slots**:
   - `DEVICE_BUS_PCIE_ECAM` and `DEVICE_BUS_PCIE_MMIO` are already registered
     in `kernel/device/device_runtime.c`.
   - `AHCI` and `e1000` plug into the existing multi-backend `BLK` (`union
     blk_dma_pool`) and `NET` (`union net_dma_pool`) bootstrap services with
     zero BSS DMA-pool expansion (`AHCI_DMA_PAGE_COUNT = 5 <= NVME_DMA_PAGE_COUNT = 9`;
     `E1000_DMA_PAGE_COUNT = 9 == CADENCE_GEM_DMA_PAGE_COUNT`).
   - `xHCI` runs as an ordinary dynamic `RS`-supervised `APPLICATION` service
     (`/sbin/xhcid`), consuming zero bootstrap manifest slots and zero ECAM
     authority, with full `<micros/sef.h>` Live Update support.
2. **Collision-free multi-service PCIe BAR allocation**:
   - Generalize `lib/pcie/pcie.c` with `pcie_assign_bar_and_enable(..., bar_index, ...)`
     (supporting BAR0..BAR5, 32-bit and 64-bit, preserving valid warm-restart
     BAR addresses) and `pcie_bdf_mmio32_slot()` assigning each PCIe function
     `(bus, dev, func)` a deterministic disjoint slice inside FDT `mmio32`
     (on 1 GiB+ apertures: bus 0 gets 2 MiB per `(dev, func)` / 16 MiB naturally
     aligned per `dev` in the first 512 MiB, and secondary buses 1..3 get
     512 KiB per `(dev, func)` in the next 384 MiB; on 256 MiB..1 GiB apertures:
     512 KiB on bus 0 and 128 KiB on buses 1..3), preventing physical BAR overlap
     when `BLK`, `NET`, and `/sbin/pcid`/`/sbin/xhcid` manage distinct PCIe
     devices simultaneously across root and secondary buses.
3. **Crash DMA quiesce and freestanding invariants**:
   - Every BAR MMIO mapping registers a kernel crash-quiesce rule (`AHCI`:
     `GHC = AE | HR`; `e1000`: `CTRL = CTRL_RST`; `xHCI`: `USBCMD = 0`) so
     hardware DMA halts immediately if a driver crashes.
   - All freestanding driver libraries (`lib/pcie/`, `lib/ahci/`, `lib/net_hw/`,
     `lib/xhci/`) emit zero implicit RV64 memory libcalls
     (`tools/check_no_libcalls.py`).

## Decision

1. **Multi-BAR PCIe helper (`lib/pcie/pcie.{h,c}`)**: add
   `pcie_assign_bar_and_enable()`, `pcie_bdf_mmio32_slot()`, and AHCI/Ethernet/xHCI
   class constants while keeping `pcie_assign_bar0_and_enable()` compatible.
2. **`AHCI` SATA driver (`lib/ahci/ahci.{h,c}`, `servers/blk/blk_service.c`)**:
   implement HBA/port init, Register H2D FIS, PRDT scatter-gather DMA,
   `IDENTIFY DEVICE (0xec)`, `READ DMA EXT (0x25)`, `WRITE DMA EXT (0x35)`, and
   `FLUSH CACHE EXT (0xea)` as `BLK_HW_AHCI`.
3. **`Intel e1000` GbE driver (`lib/net_hw/e1000.{h,c}`, `servers/net/net_service.c`)**:
   implement 82540EM reset, EEPROM/RAL MAC read, 16-entry RX / 8-entry TX legacy
   descriptor rings, PLIC INTx interrupt handling (`ICR`/`IMS`), and TX/RX
   Ethernet framing as `NET_HW_E1000`.
4. **`xHCI` USB 3.0 driver (`lib/xhci/xhci.{h,c}`, `user/drivers/xhcid.c`, `user/lsusb/lsusb_main.c`)**:
   implement xHCI `HCRST`, DCBAA/ERST/Command/Event/EP0 rings, optional
   scratchpad buffers, root-hub port reset, `ENABLE_SLOT`, `ADDRESS_DEVICE`,
   and real `GET_DESCRIPTOR` (`DEVICE`, `CONFIGURATION`, `STRING`) Control
   Transfers; ship dynamic `RS`-supervised `/sbin/xhcid` (`/var/run/usb.sock`,
   `SIGPIPE`-safe, `poll()`-bounded, `SO_PEERCRED` host-root-admin auth on
   rescan, SEF Live Update) and `/sbin/lsusb`.

## Verification

- Host ASan/UBSan CTests: `pcie-nvme`, `ahci-core`, `e1000-core`, `xhci-core`,
  `pci-bus`, plus full suite (`120/120`).
- `tools/check_no_libcalls.py` (0 forbidden implicit memory libcalls).
- Real 4-hart QEMU verification:
  - `test-qemu-ahci-ext2-root` (`--ahci` + `--e1000`): full 2-boot standalone
    NetBSD 10 ext2 root on real `ich9-ahci` SATA + real `e1000` IPv4/IPv6
    DHCP/ping/HTTP + live `RS` `crash blk` & `crash net` recovery + `e2fsck -fn`
    0 errors + `resources=baseline`.
  - Real `qemu-xhci` + `usb-kbd` + `usb-storage` enumeration through
    `/sbin/pcid` BAR0 delegation -> `/sbin/xhcid` -> `/sbin/lsusb` + SEF Live
    Update (`service update xhci /sbin/xhcid`).
