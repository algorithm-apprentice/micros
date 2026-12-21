# ADR-0270: Independent `MIB` (`sysctl`) and `PCI` Bus Services and `goldfish-rtc` Wall Clock

- Status: Accepted
- Date: 2026-12-22
- Context: Milestone 23.2 (MINIX 3 parity Phase 1)

## Context

With `RS` Live Update, SEF state transfer, and automatic rollback delivered in
[ADR-0269](0269-rs-live-update-sef-state-transfer-and-rollback.md), the next
step toward full MINIX 3 microkernel parity is decoupling three foundational
platform subsystems into independent, `RS`-supervised user-space services
without growing the kernel or consuming bootstrap manifest slots:

1. **System parameter tree (`MIB` / `sysctl`)**: MINIX 3 runs an independent
   `MIB` service so `sysctl(3)`/`sysctlbyname(3)` and `/sbin/sysctl` query and
   update a unified hierarchical OID/name tree instead of ad-hoc libc stubs.
   Today `lib/bsd/bsd_util.c` only hardcodes two read-only OIDs
   (`USER_CS_PATH` and `HW_MACHINE_ARCH`) and returns `ENOSYS` for everything
   else.
2. **PCIe bus enumeration and delegation (`PCI`)**: MINIX 3 runs an independent
   `PCI` bus server that owns configuration space, enumerates functions, assigns
   BARs, and grants exclusive BDF ownership to device drivers. Today `micros`
   already parses `pci-host-ecam-generic` in FDT (`kernel/platform/fdt.c`),
   registers `DEVICE_BUS_PCIE_ECAM` and `DEVICE_BUS_PCIE_MMIO` slots in
   `DEVICE_CONTROL` (`kernel/device/device_runtime.c`), and provides
   `lib/pcie/pcie.c`, but has no independent `PCI` bus manager or `/sbin/lspci`.
3. **Hardware wall-clock RTC (`google,goldfish-rtc`)**: QEMU `virt` provides a
   `google,goldfish-rtc` MMIO clock already parsed by `kernel/platform/fdt.c`
   into `plat->rtc` and displayed in `/proc/platform`, yet `DEVICE_CONTROL`
   does not register a `DEVICE_BUS_RTC` slot and no user-space driver syncs
   `PM`'s `CLOCK_REALTIME` from hardware.

## First-Principles Constraints

1. **Zero new kernel syscalls and zero new bootstrap slots**:
   - `PRIVILEGE_PROFILE_APPLICATION` deliberately restricts raw microkernel
     `CALL` targets to `{PM, VFS, VM}` (`kernel/boot/init_shell_bootstrap.c`).
   - `servers/vfs/vfs_socket.c` already implements `AF_UNIX` `SOCK_STREAM` with
     VFS-authenticated `SO_PEERCRED` (`struct ucred`: `pid`, `uid`, `gid`).
   - Running `/sbin/mibd` (`/var/run/mib.sock`) and `/sbin/pcid`
     (`/var/run/pci.sock`) as dynamic `RS`-supervised services over `AF_UNIX` +
     `SO_PEERCRED` gives every application access with unforgeable root write
     authentication, zero new kernel syscalls, zero bootstrap manifest slots,
     and full `<micros/sef.h>` Live Update support.
   - Using `/var/run/*.sock` rather than `/run/*.sock` ensures services remain
     reachable even if tmpfs `/run` is unmounted during shutdown or tests.
2. **Board-agnostic FDT discovery**:
   - Extend `struct platform_snapshot` with `PLATFORM_SNAPSHOT_FLAG_PCIE_PRESENT`
     and FDT `pcie_ecam_base`/`size` + `pcie_mmio32_base`/`size` and print a
     `pcie` line in `/proc/platform`, matching existing `rtc` and `rng` lines.
   - Register `plat->rtc` as `DEVICE_BUS_RTC (6)` in
     `kernel/device/device_runtime.c` (with core UART/PLIC overlap guards).
3. **Exclusive MMIO and clean SEF Live Update**:
   - `/sbin/pcid` receives an `RS` `DEVICE_CONTROL` policy covering the FDT
     `DEVICE_BUS_PCIE_ECAM` range (`quiesce_offset = DEVICE_QUIESCE_NONE`,
     `max_dma_pages = 0`) and maps at most one 4 KiB BDF config page at a time
     during probing, unmapping immediately afterward.
   - `/sbin/goldfish-rtcd` receives an `RS` `DEVICE_CONTROL` policy for the
     4 KiB `DEVICE_BUS_RTC` page, reads atomic 64-bit nanosecond epoch time
     (`TIME_LOW` latch followed by `TIME_HIGH`), syncs `PM`'s `CLOCK_REALTIME`
     via `clock_settime(CLOCK_REALTIME, ...)`, and supports full SEF Live
     Update with MMIO detach/re-attach.
4. **Sysroot and NetBSD boundary preservation ([ADR-0268](0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md))**:
   - Extend existing `include/bsd/sys/sysctl.h` (keeping `/usr/include` at
     `108` headers) and keep `lib/bsd/*.c` well under the `5,000` LOC ceiling.
   - Install new dynamic service daemons and utilities under `/sbin/`
     (`goldfish-rtcd`, `pcid`, `lspci`, `mibd`, `sysctl`), keeping `/bin`
     (`169`), `/etc` (`18`), and `/etc/rc.d` (`4`) unchanged.

## Decision

### 1. Platform Discovery and `google,goldfish-rtc` Driver

- Add `DEVICE_BUS_RTC = 6` to `include/micros/device_control.h` and register
  `plat->rtc` in `kernel/device/device_runtime.c`.
- Add `PLATFORM_SNAPSHOT_FLAG_PCIE_PRESENT` and PCIe ECAM/MMIO32 window fields
  to `struct platform_snapshot` (`include/micros/platform_control.h`,
  `kernel/platform/platform_control_core.c`) and render a `pcie` line in
  `/proc/platform` (`servers/vfs/vfs_proc_sys.c`).
- Add portable `google,goldfish-rtc` MMIO library
  (`include/micros/goldfish_rtc.h`, `lib/rtc/goldfish_rtc.c`) and dynamic
  `RS`-supervised user-space driver `/sbin/goldfish-rtcd`
  (`user/drivers/goldfish_rtcd.c`) with `<micros/sef.h>` Live Update.

### 2. Independent `PCI` Bus Service and `/sbin/lspci`

- Add portable PCI bus manager core (`include/micros/pci_bus.h`,
  `lib/pci_bus/pci_bus_core.c`) supporting bus enumeration via `lib/pcie/pcie.c`,
  BAR0 MMIO32 allocation, exclusive driver BDF claim/release, read-only config
  word inspection, framed binary wire protocol, and `< 4096` B SEF binary state
  transfer.
- Add dynamic `RS`-supervised `/sbin/pcid` (`user/services/pcid.c`) serving
  `/var/run/pci.sock` with `SO_PEERCRED` root enforcement on mutations and
  SEF Live Update preserving driver claims and BAR allocation cursor.
- Add `/sbin/lspci` (`user/lspci/lspci_main.c`) supporting standard listing,
  `-n`, `-v`, `-x`, and administrative `--claim`/`--release`/`--enable-bar0`.

### 3. Independent `MIB` (`sysctl`) Service, `libc` Support, and `/sbin/sysctl`

- Add portable hierarchical MIB core (`include/micros/mib.h`,
  `lib/mib/mib_core.c`) implementing NetBSD/MINIX OID & dotted-name namespaces
  (`kern.*`, `vm.*`, `hw.*`, `user.*`, `minix.*`), typed read/write nodes,
  subtree listing, framed binary wire protocol, and `< 4096` B SEF binary state
  transfer.
- Add dynamic `RS`-supervised `/sbin/mibd` (`user/services/mibd.c`) serving
  `/var/run/mib.sock` with live `/proc` + POSIX telemetry, `SO_PEERCRED` root
  write enforcement (`kern.hostname`, `vm.reclaim_limit`, `vm.aslr`,
  `minix.debug_level`), and SEF Live Update preserving tunable values and query
  counters.
- Extend `include/bsd/sys/sysctl.h` and `lib/bsd/bsd_util.c` with live
  `sysctl()`, `sysctlbyname()`, and `sysctlnametomib()` backed by
  `/var/run/mib.sock` with built-in early-boot fallback, and ship
  `/sbin/sysctl` (`user/sysctl/sysctl_main.c`).

## Verification

- Host ASan/UBSan CTests: `device-control`, `virtio-periph`, `goldfish-rtc`,
  `pci-bus`, `mib-core`, `bsd-compat`, plus full suite (`117/117`).
- `tools/check_no_libcalls.py` (0 forbidden implicit memory libcalls).
- 4-hart QEMU `test-qemu-os-full-core` Stage N23.2: real `goldfish-rtc`
  wall-clock sync (`date +%Y >= 2026`), real QEMU `virt` PCIe host-bridge
  enumeration + `SO_PEERCRED` claim/release via `/sbin/pcid` & `/sbin/lspci`,
  live `/sbin/mibd` & `/sbin/sysctl` queries/writes/auth, SEF Live Update
  (`service update`) across all three services, `e2fsck -fn` 0 errors, and
  `resources=baseline`.
