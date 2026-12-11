# ADR-0223: Unified 11-Service Resilient Microkernel OS (`DS` + `SCHED` + `RS` Control Plane and `/proc/services`)

- Status: Accepted
- Date: 2026-12-11

## Context

In [ADR-0207](0207-lifted-elf-spawn-limits-and-unified-os-image.md), `micros`
raised `MICROS_BOOTSTRAP_SERVICE_CAPACITY` from `7` to `8` to boot an
8-service unified full-POSIX OS image (`bootstrap-launcher`, `vm`, `pm`, `tty`,
`blk`, `vfs`, `mfs`, `net`). Meanwhile, the three MINIX3-style control-plane
servers -- `DS` ([ADR-0148](0148-data-store-service-registry.md)), `SCHED`
([ADR-0149](0149-user-space-scheduler-policy.md)), and `RS`
([ADR-0150](0150-reincarnation-server-lifecycle-and-recovery.md)) -- only ran
in standalone QEMU component tests (`test-qemu-ds`, `test-qemu-sched`,
`test-qemu-rs`) and were not yet active in the unified 4-hart production OS.

Bringing `DS`, `SCHED`, and `RS` into the unified production OS closes the
control-plane architecture gap so the live 4-hart SMP + persistent MFS v2 +
VirtIO-Net OS runs all 11 isolated user-space services concurrently, with live
user-space scheduling policy balancing, dynamic service registration, and
reincarnation supervision.

## Decision

1. **Lift Bootstrap Service Capacity to 12**:
   - Raise `MICROS_BOOTSTRAP_SERVICE_CAPACITY` in `include/micros/bootstrap.h`
     from `8` to `12` (`64 + 12 * 192 = 2368 <= 4096` bytes, keeping the
     bootstrap manifest within one 4 KiB page; `struct micros_bootstrap_service_config`
     grows from `128` to `160` bytes with `manifest_view_address` at offset `120`
     and `reserved[4]` at offset `128`) and update
     `MICROS_VM_BOOT_INFO_SIZE` in `include/micros/vm_bootstrap.h` and
     `tools/generate_bootstrap_fixture.py` from `364736` to `364864`
     (`+4 * 32` bytes for 4 additional static address-space slots).
   - Relax `servers/net/net_service.c` config validation from
     `service_count != MICROS_NET_CONFIGURED_SERVICE_ID` to
     `service_count < MICROS_NET_CONFIGURED_SERVICE_ID || service_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY`
     (with trailing zero-entry validation), matching `blk`, `mfs`, `ds`,
     `sched`, and `rs`.

2. **Unified 11-Service Bootstrap Topology (`MICROS_BUILD_FULL_OS`)**:
   - Preserve services `1..8` unchanged (`1=bootstrap-launcher`, `2=vm`,
     `3=pm`, `4=tty`, `5=blk`, `6=vfs`, `7=mfs`, `8=net`) and append:
     - `9`: `ds` (`MICROS_PRIVILEGE_PROFILE_DS`, prerequisite `net`,
       controller `rs`, resident page limit `64`);
     - `10`: `sched` (`MICROS_PRIVILEGE_PROFILE_SCHED`, prerequisite `ds`,
       controller `rs`, `DS` peer `9`, priority `4`, attaches live to kernel
       `sched_control`, publishes `service.sched`, `sched.load.runnable`, and
       `sched.load.samples` into `DS`, resident page limit `32`);
     - `11`: `rs` (`MICROS_PRIVILEGE_PROFILE_RS`, prerequisites `ds | sched`,
       admin `pm`, `DS` peer `9`, `SCHED` peer `10`, publishes `service.rs`
       into `DS`, resident page limit `48`).
   - Permit `VFS` to call `DS` and `RS` when present under `mfs_root` in
     `kernel/boot/bootstrap_manifest_profiles.c` (matching the existing
     non-`mfs_root` rule) and wire `MICROS_INIT_SHELL_SERVICE_COUNT = 11`
     under `MICROS_BUILD_FULL_OS`.

3. **Live Control-Plane Introspection via `/proc/services`**:
   - Extend `micros_vfs_service_validate_full_os_configuration()` to bind
     optional `ds` (service 9) and `rs` (service 11) endpoints on
     `struct micros_vfs_service_endpoints`.
   - Add `/proc/services` (mode `0444`, listed in `/proc`) in
     `servers/vfs/vfs_virtual.c` backed by an optional `query_control_plane`
     callback on `struct micros_vfs_io`. On read, `VFS` performs live IPC
     queries to `DS` (`MICROS_DS_MESSAGE_RETRIEVE` for `service.sched`,
     `service.rs`, `sched.load.samples`, and `sched.load.runnable`) and `RS`
     (`MICROS_RS_MESSAGE_LIST`) using short-lived, immediately revoked grants,
     reporting `ds`, `sched`, and `rs` live status, endpoints, load sample
     counts, and RS-managed service counts.

4. **Verification**:
   - Update host ABI/manifest/generator tests (`bootstrap-manifest`,
     `vm-bootstrap`, `vfs-core`, `vfs-service-core`,
     `test_generate_vm_handoff_fixture.py`, `test_stage_c_full_os_generators.py`).
   - Verify on 4-hart RISC-V64 QEMU (`test-qemu-os-full`, both cold boots):
     - All 11 bootstrap services boot, pass full kernel validation, and reach
       `READY`.
     - `/bin/ps -e` lists all 10 live user-space services (`[vm]`, `[pm]`,
       `[tty]`, `[blk]`, `[vfs]`, `[mfs]`, `[net]`, `[ds]`, `[sched]`, `[rs]`).
     - `cat /proc/services` reports live `ds online`, `sched online` (with
       `load_samples` actively published by `SCHED` into `DS`), and `rs online`
       (verified via both `DS` lookup and live `RS` IPC list query).
     - Exact post-init resource baseline restoration (`MICROS_FULL_OS_TEST_PASS`)
       holds with all 11 services running on 4 harts.

## Consequences

- The unified `micros` production OS image runs all 11 MINIX3-architecture
  microkernel servers (`bootstrap-launcher`, `vm`, `pm`, `tty`, `blk`, `vfs`,
  `mfs`, `net`, `ds`, `sched`, `rs`) concurrently on 4 RISC-V64 harts.
- Standard POSIX utilities (`ps -e`, `cat /proc/services`) can inspect live
  `DS`, `SCHED`, and `RS` health and telemetry with zero private headers.
