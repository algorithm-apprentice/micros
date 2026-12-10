# ADR-0207: Lifted ELF/Spawn Limits, 8-Service Bootstrap, and Unified OS Image

- Status: Accepted
- Date: 2026-12-10
- Relates to: ADR-0151, ADR-0152, ADR-0158, ADR-0186, ADR-0204, ADR-0205, ADR-0206

## Context

`micros` now has full IEEE Std 1003.1-2024 Base conformance (`posix_2024_complete`,
28/28 SOMs), 4-hart RISC-V64 SMP (ADR-0204), 1:1 preemptive kernel-scheduled
multi-hart POSIX threads (ADR-0205), persistent MINIX filesystem root (`MFS` over
VirtIO-Blk, ADR-0151/0152), and hardware networking (`NET` dual-stack
TCP/IPv4/IPv6/RAW/DNS over VirtIO-Net, ADR-0206).

Three structural bootstrap/ABI limits inherited from v0.1 prevented booting a
single unified general-purpose OS image and running larger POSIX programs with
real command lines:

1. **Application ELF limit (`31` image pages / `128 KiB`)**: complex POSIX
   workloads (`mathtest.elf`, `conftest.elf`, multi-call utility suites, and
   upcoming developer utilities such as `make` and `vi`) sat at 31 pages, leaving
   no headroom for growth.
2. **Spawn request limit (`8` argv / `8` envp entries)**: real shell scripts,
   `xargs`, `make`, and POSIX utilities routinely pass more than 8 arguments or
   environment variables.
3. **Bootstrap service capacity (`7` slots)**: `MICROS_BOOTSTRAP_SERVICE_CAPACITY
   = 7` forced choosing either persistent storage (`BLK` + `MFS`, 7 services) or
   hardware networking (`RAMFS` + `NET`, 7 services), preventing a single OS
   image from booting with both persistent disk and networking simultaneously.

## Decision

### 1. Lift Application ELF Limits to 127 Pages / 512 KiB

- Update `include/micros/spawn.h`:
  - `MICROS_APPLICATION_IMAGE_PAGE_MAX = 127` (508 KiB virtual image footprint
    inside `[0x40000000, 0x4007f000)`, still within the single 2 MiB ELF L0
    Sv39 page table `[0x40000000, 0x40200000)` with zero extra page tables);
  - `MICROS_APPLICATION_RESIDENT_PAGE_MAX = 128` (+1 initial stack page);
  - `MICROS_APPLICATION_EXECUTABLE_SIZE_MAX = 524288` (512 KiB max ELF file).
- Relocate `MICROS_VM_FILE_ADDRESS` in `include/micros/vm_file.h` from
  `0x40020000` to `0x401ff000` (the top page of the same 2 MiB ELF L0 table,
  directly below `MICROS_VM_DYNAMIC_BASE = 0x40200000`) so it never overlaps
  127-page application ELFs.
- Update `MICROS_VM_FORK_CLONE_PLAN_SIZE` in `include/micros/vm.h` to `1088`
  bytes (`64 + 128 * 8`), `lib/runtime/application.ld` to `0x4007f000`, and
  `tools/application_elf_policy.py` to `FILE_SIZE_MAX = 524288` and
  `IMAGE_PAGE_MAX = 127`.
- Move `struct micros_vm_elf_plan` and `data_frames[128]` scratch storage in
  `servers/vm/vm_load.c` from stack into `struct micros_vm_state` BSS so `VM`
  stays well under `-Wframe-larger-than=1792`.
- Raise `VM` and `VFS` static resident page limits (`VM: 384`, `VFS: 240`) to
  accommodate the 512 KiB executable staging buffer in each service, expanded
  64 x 3200-byte VM mapping records, and the 8704-entry VM key workspace.

### 2. Lift Spawn Argument and Environment Capacity to 32 / 32

- Update `include/micros/spawn.h` while preserving the single-page
  `MICROS_SPAWN_REQUEST_SIZE_MAX = 4096` transfer:
  - `MICROS_SPAWN_ARGUMENT_CAPACITY = 32`
  - `MICROS_SPAWN_ENVIRONMENT_CAPACITY = 32`
  - `MICROS_SPAWN_ARGUMENT_REFERENCES_OFFSET = 32`
  - `MICROS_SPAWN_ENVIRONMENT_REFERENCES_OFFSET = 288`
  - `MICROS_SPAWN_DESCRIPTOR_ACTIONS_OFFSET = 544`
  - `MICROS_SPAWN_HEADER_RESERVED_OFFSET = 608`
  - `MICROS_SPAWN_REQUEST_HEADER_SIZE = 640` (leaving `3456` bytes for string
    payloads in the 4 KiB request buffer).

### 3. Raise `MICROS_BOOTSTRAP_SERVICE_CAPACITY` to 8 and Add Unified OS Image (`test-qemu-os-full`)

- Update `include/micros/bootstrap.h`: `MICROS_BOOTSTRAP_SERVICE_CAPACITY = 8`,
  reducing `struct micros_bootstrap_service_config.reserved` from `uint64_t[5]`
  to `uint64_t[4]` so `sizeof(struct micros_bootstrap_service_config)` stays
  exactly `128` bytes (`manifest_view_address` at offset `88`, `reserved` at
  offset `96`).
- Update `MICROS_VM_BOOT_INFO_SIZE` in `include/micros/vm_bootstrap.h` and
  `tools/generate_bootstrap_fixture.py` from `364704` to `364736` (`+32` bytes
  for the 8th static address space, well within the 90-page boot-info ceiling).
- Add the unified 8-service OS topology (`MICROS_BUILD_FULL_OS`, preset
  `riscv64-os-full-test`, workflow `test-qemu-os-full`):
  1. `bootstrap-launcher` (1)
  2. `vm` (2) - dynamic `MAP_SHARED`/`MAP_PRIVATE` VM regions plus single-page
     read-only private `VM_FILE` slot (`0x401ff000`)
  3. `pm` (3)
  4. `tty` (4)
  5. `blk` (5) - VirtIO-Blk MMIO v2
  6. `vfs` (6) - persistent `MFS` root (service 7) + `NET` delegation (service 8)
  7. `mfs` (7) - persistent MINIX filesystem over `BLK`
  8. `net` (8) - VirtIO-Net MMIO v2 dual-stack TCP/IPv4/IPv6/RAW/DNS server
- Verify the unified image on QEMU `virt -smp 4` with both a 4 MiB persistent
  VirtIO-Blk MFS root disk (carrying `/sbin/init`, `/bin/sh`, `/bin/echo`,
  `/bin/cat`, `/bin/ls`, `/bin/ps`, `/sbin/osfulltest`, `/persist`, and
  `/etc/resolv.conf`) and a VirtIO-Net Layer-2 peer across two cold boots:
  206 KiB / 55-page pure POSIX `/sbin/osfulltest` ELF execution, 28-arg/24-env
  `fork` + `execve`, 4 concurrent 1:1 preemptive pthreads across 4 harts
  performing SMP compute, persistent MFS `MAP_SHARED` `mmap`+`msync` writeback,
  and live VirtIO-Net DNS A+AAAA (`/etc/resolv.conf` on MFS) + DHCPv4/TCPv4 +
  UDPv6 + RAW ICMPv4, cold-reboot persistence and reboot networking,
  interactive shell commands, and exact baseline resource restoration.

## Consequences

- `micros` now boots one unified 4-hart SMP, persistent-disk, networked POSIX OS
  image with 4x larger application ELF capacity (508 KiB / 127 pages) and 4x
  larger spawn argument/environment capacity (32 / 32).
- All existing 6-service and 7-service topologies remain supported and
  regression-free.
