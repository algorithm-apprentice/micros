# ADR-0260: Generic FDT Platform Discovery, Multi-UART Console Handoff, Dynamic PLIC Context Binding, and Second-Platform (`sifive_u`) Bring-Up

- Status: Accepted
- Date: 2026-12-17
- Refines: ADR-0001, ADR-0005, ADR-0007, ADR-0043, ADR-0047, ADR-0151, ADR-0179, ADR-0204, ADR-0206

## Context

Through Milestones 0-14, `micros` targeted QEMU `virt` (`virt,aia=none`) with
minimal FDT parsing limited to physical RAM ranges, reservations, and raw CPU
`reg` hart IDs (`kernel/platform/fdt.c`). Every hardware peripheral address,
interrupt line, PLIC context offset, and timer frequency remained hardcoded to
QEMU `virt`:

- `arch/riscv64/platform.h` and `arch/riscv64/uart.c` assumed an 8-bit
  `ns16550a` UART at `0x10000000`, PLIC at `0x0c000000` with hart-0 S-mode
  context 1 (`0x0c002080`, `0x0c201000`), and 8 contiguous `virtio,mmio` slots
  at `0x10001000..0x10008000` with IRQs `1..8`.
- `kernel/boot/main.c` wrote `MICROS_BOOT` to `0x10000000` before parsing FDT.
- `kernel/memory/address_space.c` and `address_space_validation.c` mapped fixed
  UART, VirtIO, and PLIC context-1 pages regardless of the board's FDT.
- `kernel/platform/plic_core.c` hardcoded `MICROS_TTY_UART_IRQ_SOURCE = 10` and
  a single 32-bit enable word (`MICROS_PLIC_SOURCE_MAX = 31`).
- `kernel/smp/smp_runtime.c` assumed every FDT CPU node supports S-mode Sv39
  and required hardware hart 0 to own PLIC context 1.
- `include/micros/pm.h` and kernel time conversions hardcoded
  `MICROS_CLOCK_TIMEBASE_HZ = 10000000` (`100 ns/tick`).
- Console handoff across bootstrap launcher, VM, and TTY (`ADR-0047`) checked
  compile-time `0x10000000` / IRQ `10` constants, and `servers/tty/tty_service.c`
  assumed 8-bit `ns16550a` MMIO.

Empirically dumping and booting a second real RISC-V64 SoC platform modeled by
QEMU -- `sifive_u` (SiFive HiFive Unleashed FU540-C000) -- exposes every one of
those assumptions immediately:

1. `0x10000000` on FU540 is `sifive,fu540-c000-prci` (the SoC clock/PLL
   controller), while `/chosen/stdout-path` is `/soc/serial@10010000`, a 32-bit
   `sifive,uart0` at `0x10010000` on PLIC IRQ `4`.
2. `cpus/cpu@0` is an E51 M-mode monitor core with no `mmu-type` and only
   M-mode PLIC context 0; OpenSBI enters `micros` on hart 1 (U54 Sv39/Sv48),
   whose S-mode PLIC context is **context 2** (`0x0c002100`, `0x0c202000`), not
   context 1 (`0x0c002080`, `0x0c201000`, which is hart 1 M-mode).
3. `cpus/timebase-frequency` is `1000000` Hz (`1000 ns/tick`), not `10000000` Hz.
4. There are zero `virtio,mmio` devices in the FU540 device tree.
5. Real RISC-V64 boards such as StarFive JH7110 (VisionFive 2) additionally
   use `snps,dw-apb-uart` with `reg-shift = <2>`, `reg-io-width = <4>`, and
   PLIC UART IRQ `32` (in enable word 1, past source 31).

Milestone 15 requires eliminating hardcoded board tables so QEMU `virt` and a
second platform/device tree boot the same binary through one FDT discovery and
privilege-profile mechanism.

## Decision

### 1. Single-pass FDT platform discovery before early console I/O

Extend `include/micros/fdt.h` and `kernel/platform/fdt.c` with
`micros_fdt_parse_platform()` (keeping `micros_fdt_parse_memory_map()` fully
backward-compatible for existing tests and callers). In a single bounded
read-only pass over the OpenSBI-supplied FDT blob, the parser extracts:

- root `model` and `compatible` identification strings;
- `cpus/timebase-frequency`;
- per-CPU `reg` (hart ID), availability (`status`), `mmu-type` Sv39-family
  capability (`riscv,sv39`, `riscv,sv48`, `riscv,sv57`), and child
  `interrupt-controller` `phandle`;
- `/chosen/stdout-path` (stripping optional `:options` baud suffixes and
  resolving `/aliases` names per Devicetree Specification sections 3.3 and 3.6);
- available console UART nodes matching `"ns16550a"`, `"ns16550"`,
  `"snps,dw-apb-uart"`, or `"sifive,uart0"`, capturing physical page base,
  in-page byte offset, page-rounded mapped length, PLIC `interrupts` source,
  `reg-shift`, `reg-io-width`, and `clock-frequency`, selecting the node
  matching `/chosen/stdout-path` (or the first available compatible UART if
  `stdout-path` is absent);
- the PLIC node (`"sifive,plic-1.0.0"` or `"riscv,plic0"`), capturing `reg`,
  `riscv,ndev`, and parsing `interrupts-extended` `(intc_phandle, irq_type)`
  pairs to bind every CPU hart to its exact S-mode (`irq_type == 9`) PLIC
  context index;
- all available `"virtio,mmio"` nodes (up to `MICROS_FDT_MAX_VIRTIO_SLOTS = 16`),
  capturing `(base, size, irq_source)` and sorting deterministically by `base`
  ascending;
- optional `"google,goldfish-rtc"` metadata.

`kernel_main()` runs `boot_discover_platform()` before `boot_initialize_objects()`,
binding `arch/riscv64/uart.c` to the FDT-discovered console UART before emitting
`MICROS_BOOT`. If FDT parsing itself fails before any UART is discovered, the
kernel emits `MICROS_TEST_FAILURE fdt-<error>` via OpenSBI Debug Console
(`SBI_EXT_DBCN = 0x4442434E`, FID 2, with legacy `0x01` fallback) and shuts
down via OpenSBI System Reset without touching any unverified MMIO address.
Normal boot output order (`MICROS_BOOT`, `MICROS_OBJECTS_READY`,
`MICROS_TRAP_READY`, `MICROS_FDT_MEMORY`, ..., `MICROS_FDT_READY`) remains
unchanged.

### 2. Authoritative runtime platform registry (`platform_info`)

Add `include/micros/platform_info.h` and `kernel/platform/platform_info.c`
holding the active runtime `struct micros_platform_info`:

- Populated on target boot exclusively from FDT (`micros_platform_info_apply_fdt()`)
  for `boot_hart_id`, with zero hardcoded board-name dispatch tables.
- Default-initialized to the documented QEMU `virt` baseline solely for
  standalone host unit tests that exercise kernel core logic without an FDT
  blob, with explicit setter/reset helpers for multi-board host tests.
- Provides overflow-safe `micros_platform_ticks_to_ns()` and
  `micros_platform_ns_to_ticks_ceil()` derived from FDT `timebase-frequency`
  for `PM` clocks/timers/rusage, `SCHED`/load accounting, `perf`, `NET` ms
  timestamps, SMP timeouts, and `TTY` `CLOCK_READ` normalization.

### 3. Dynamic Sv39 MMIO mapping, multi-word PLIC, SMP hart filtering, and FDT VirtIO binding

- **Sv39 kernel address space** (`kernel/memory/address_space.c`,
  `address_space_validation.c`): map and validate only the FDT-discovered
  console UART page, the `0..N` discovered `virtio,mmio` pages, and the exact
  three PLIC pages for `boot_hart_id`'s S-mode PLIC context (`priority_page`,
  `enable_page`, `context_page`). Boards without VirtIO map zero VirtIO pages.
- **Multi-word PLIC controller** (`kernel/platform/plic_core.{h,c}`,
  `kernel/platform/plic.c`): parameterize `tty_source` and `source_count` up to
  `MICROS_PLIC_MAX_SOURCES = 127` across four 32-bit enable words (`0..3`),
  binding the controller to `boot_hart_id`'s FDT-resolved S-mode PLIC context.
- **SMP hart bring-up** (`kernel/smp/smp_runtime.c`): start only secondary FDT
  CPUs that advertise an Sv39-compatible `mmu-type`, skipping M-mode-only
  monitor cores (such as FU540 E51 `cpu@0`), and verify that the PLIC target
  hart (`boot_hart_id`) is online rather than assuming hardware hart 0.
- **VirtIO-BLK and VirtIO-NET probing** (`kernel/blk/`, `kernel/net/`): probe
  the FDT-discovered `virtio,mmio` slot table directly and bind `info.irq_source`
  from each node's FDT `interrupts` property rather than `slot_index + 1`.
  Compute `virtio_irq_mask` dynamically from FDT-discovered VirtIO IRQ sources
  when validating `BLK` and `NET` privilege profiles.
- **OpenSBI shutdown fallback** (`kernel/boot/boot_foundation.c`): call
  `sbi_system_reset(SBI_RESET_TYPE_SHUTDOWN, ...)` and fall back to
  `SBI_RESET_TYPE_COLD_REBOOT` if the platform firmware only exposes a restart
  device (such as `sifive_u`'s `gpio-restart` under QEMU `-no-reboot`).

### 4. Zero-ABI-break platform-aware console handoff and multi-UART TTY

Preserve exact bootstrap ABI struct sizes (`sizeof(micros_bootstrap_service_config)
== 160`, `sizeof(micros_bootstrap_manifest_entry) == 192`):

- At `micros_bootstrap_runtime_launch()`, bind the runtime copy of the
  `CONSOLE_OWNER` manifest entry, expected service record, and `BLK`/`NET`
  `irq_mask` profiles to the active FDT-discovered platform values before
  running full manifest validation against `micros_platform_*()`.
- Pack the discovered console descriptor (`uart_physical_base` in `reserved[1]`,
  and `(irq_source, uart_kind, reg_shift, reg_io_width, page_offset,
  mapped_pages)` in `reserved[2]`) into `micros_bootstrap_service_config` for
  only the three console-handoff participants (`CONTROLLER`, `VM`, and
  `CONSOLE_OWNER`) when a `CONSOLE_OWNER` entry is present. All other services
  retain zeroed `reserved[]` fields (except `RS` reincarnation flags in
  `reserved[0]`).
- `bootstrap_launcher`, `vm_server`, and `tty_service` read the console tuple
  from `micros_bootstrap_service_config.reserved[1..2]` (defaulting cleanly to
  the v0.1 `ns16550a` tuple if `reserved[1] == 0` in standalone legacy fixtures),
  and validate every handoff and syscall tuple strictly against it.
- Both `arch/riscv64/uart.c` and `servers/tty/tty_service.c` support:
  - `ns16550a` / `ns16550` (8-bit or 32-bit MMIO, arbitrary `reg-shift`);
  - `snps,dw-apb-uart` (32-bit `reg-shift = 2` with DesignWare USR busy-detect
    clear);
  - `sifive,uart0` (32-bit `TXDATA`/`RXDATA`/`TXCTRL`/`RXCTRL`/`IE`/`IP`
    register interface behind `struct micros_tty_uart_bus`, preserving the
    entire verified `servers/tty/tty_uart.c` ring/watermark/line-discipline
    state machine unchanged).

## Consequences

### Positive

- The **exact same compiled `kernel/micros.elf` binary** boots through OpenSBI,
  FDT, Sv39 MMU, PLIC, bootstrap launcher, VM handoff, PM, TTY, RAMFS, VFS,
  `/sbin/init`, and interactive `/bin/sh` (`echo`, `cat`, `ls`, `ps`, `exit`)
  on both QEMU `virt` (`virt,aia=none`, `ns16550a` @ `0x10000000` IRQ 10,
  `10 MHz`, PLIC context 1) and QEMU `sifive_u` (SiFive HiFive Unleashed FU540,
  `sifive,uart0` @ `0x10010000` IRQ 4, `1 MHz`, Boot HART 1, E51 monitor core
  excluded, PLIC context 2, zero VirtIO slots).
- Eliminates all hardcoded QEMU `virt` MMIO addresses, IRQ numbers, PLIC
  context assumptions, and `10 MHz` timebase assumptions from runtime kernel
  and console-handoff paths.
- Establishes the generic FDT VirtIO-MMIO and multi-word PLIC foundation
  required for Milestone 15.2 (VirtIO-RNG and VirtIO-9p), Milestone 15.3
  (interoperable FAT32/ext2 storage), and Milestone 15.4 (physical RISC-V64
  board bring-up).

### Tradeoffs and Constraints

- Non-empty `ranges` address translation on nested `simple-bus` bridges (beyond
  standard empty `ranges` 1:1 SoC buses used by QEMU `virt`, FU540, FU740, and
  JH7110) is explicitly validated and deferred until a concrete target DTB
  requires bus offset translation.
- PLIC dynamic IRQ routing (`include/micros/irq.h`) retains its 32-bit
  `allowed_mask` policy ABI (`1..31`) in this stage while `plic_core.c`
  already supports sources `1..127` across 4 enable words so console UART IRQs
  above 31 (such as JH7110 IRQ 32) work immediately.

## Verification

- Host ASan/UBSan unit tests (`fdt-platform`, `plic`, `tty-uart`, plus full
  host CTest & Python suites): validate FDT parsing for synthetic QEMU `virt`,
  SiFive `sifive_u` (E51 exclusion, `/aliases` `stdout-path`, PLIC context 2,
  1 MHz timebase, zero VirtIO), and StarFive JH7110 (`snps,dw-apb-uart`
  `reg-shift=2`, IRQ 32 multi-word PLIC), plus `sifive,uart0` TTY bus adapter
  init/RX/TX/quiesce behavior.
- Real RISC-V64 QEMU gates:
  - Existing QEMU `virt` gates (`test-qemu-smoke`, `test-qemu-shell`,
    `test-qemu-posix-conformance`, `test-qemu-net`, `test-qemu-smp`, and
    two-boot 4-hart `test-qemu-os-full`) remain 100% green.
  - New `test-qemu-shell-sifive-u` gate boots the exact `riscv64-shell-test`
    `kernel/micros.elf` on `qemu-system-riscv64 -machine sifive_u -smp 2` and
    verifies the complete interactive shell transcript and zero-leak baseline.
