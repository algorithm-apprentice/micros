# System Invariants

## Purpose

This document is the single-page engineering constitution for `micros`. It
consolidates every non-negotiable hardware, ABI, concurrency, isolation,
freestanding-runtime, and verification invariant that all future designs,
implementations, and independent reviews must preserve.

When a subsystem detail is needed, follow the linked Accepted ADR; when a
checkable invariant is enforced mechanically, the owning automated gate is
listed beside it.

## 1. Microkernel Trust and Ownership Boundaries

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| The supervisor kernel owns only non-delegable mechanisms (traps, contexts, Sv39 page tables, typed frame ownership, endpoints, IPC, direct grants, IRQ/MMIO/DMA primitives, and bootstrap handoff). Policy belongs in user-space services (`VM`, `PM`, `VFS`, `MFS`, `BLK`, `NET`, `TTY`, `DS`, `RS`, `SCHED`, `RAMFS`). | [ADR-0001](../adr/0001-target-platform.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | `kernel-objects`, `test-qemu-shell`, `test-qemu-os-full-*` |
| Zero hardware device drivers (VirtIO, PCIe, NVMe, NIC, SD/MMC) reside in `kernel/`. All device drivers execute in isolated user-space domains using least-privilege `DEVICE_CONTROL` (syscall `28`) and `IRQ_CONTROL` (syscall `20`). | [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | `device-control`, `test-qemu-virtio-periph`, `test-qemu-storage`, `test-qemu-os-full-*` |
| Active engineering focuses strictly on `kernel/`, `servers/`, user-space hardware drivers, and the minimal ABI/sysroot glue. `user/posix_*` expansion (including `/bin/c17` and `/bin/mdb`) is frozen; external NetBSD userland and upstream C packages stay strictly segregated from `kernel/` and `servers/`. Never copy MINIX, Linux, or BSD source into `kernel/` or `servers/`. | [ADR-0267](../adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md) | Independent review, `tools/check_docs.py` |
| Keep `process`, `thread`, `endpoint`, and `hart` objects structurally distinct; single-hart / single-thread limits in v0.1 are checked profile policy, never structural equivalence. Never introduce a global `current_process` or `current_thread`. | [ADR-0011](../adr/0011-process-thread-and-hart-model.md) | `kernel-objects`, `smp-core`, `test-qemu-smp` |

## 2. RISC-V64 ISA, ABI, and Multi-Hart Topology

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| Canonical v1.x/v2.0 ABI is locked to `RV64IMAC` (`-march=rv64imac_zicsr_zifencei -mabi=lp64`) soft-float across kernel, services, `/lib/crt0.elf`, `/lib/ld.so`, and userland. Hardware FPU stays off (`sstatus.FS = 0`, `VS = 0`, `XS = 0`), and all ELF loaders reject `(e_flags & ~EF_RISCV_RVC) != 0`. | [ADR-0259](../adr/0259-lock-rv64imac-lp64-soft-float-abi.md) | `tools/check_elf_sections.py`, `tools/check_user_elf.py`, `tools/check_application_elf.py`, `posix-dlfcn`, `vfs-aslr-interp` |
| Never conflate the three distinct CPU/IRQ indices: (1) kernel table slot `hart_slot` (`0..MICROS_HART_CAPACITY-1`), (2) hardware `mhartid` (`hart->hardware_id`), and (3) FDT S-mode PLIC context ID (`hart_s_contexts[i]`). Never assume `boot_hart_id == 0` (OpenSBI boots on arbitrary harts, and `sifive_u` hart 0 has no Sv39 MMU or S-mode PLIC context). | [ADR-0260](../adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md), [ADR-0263](../adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md) | `fdt-parser`, `test-qemu-smp`, `test-qemu-smp-sifive-u`, `test-qemu-os-full-*` |
| Kernel image must remain position-independent (`boot.S` + secondary trampoline) and boot unmodified via OpenSBI / U-Boot `booti` at arbitrary 2 MiB-aligned physical DRAM bases, including `> 4 GiB`. | [ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md) | `test-qemu-board-image` (`0x80200000`, `0x90200000`, `0x100200000`) |

## 3. Sv39 Virtual Memory, W^X, and Device MMIO/DMA Isolation

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| Higher-half kernel maps strictly in `0xffffffff80000000+` with `kernel_root->entries[0..255] == 0`. Linear direct physmap (`0xffffffc000000000`, `192 GiB`) excludes the kernel physical image so no writable alias of kernel `.text`/`.rodata` exists (strict W^X). | [ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md) | `kernel-memory-map`, `tools/check_elf_sections.py`, `test-qemu-mmu` |
| User virtual address space spans the low canonical Sv39 half (`0x10000..0x4000000000`, `256 GiB`) with strict W^X, `fence.i` after `mprotect(..., PROT_EXEC)`, prepared-address-space sealing, and zero overlap with supervisor VA space. | [ADR-0244](../adr/0244-chacha20-aslr-pie-executables-and-dynamic-linker.md), [ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md) | `test-qemu-user-address-space`, `vm-region`, `test-qemu-os-full-core` |
| `DEVICE_CONTROL` (syscall `28`) maps authorized unmanaged MMIO strictly into `[0x7fe00000, 0x7ff00000)` of the static stack L0 table with **zero post-handoff kernel RAM allocation**, pins bounded user DMA frames, and executes deterministic hardware quiesce before unmapping/unpinning on teardown or crash. | [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | `device-control`, `test-qemu-blk`, `test-qemu-net`, `test-qemu-virtio-periph`, `test-qemu-storage`, `test-qemu-os-full-*` |

## 4. Interrupts and RISC-V PLIC 1.0 Hardware Contract

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| Every FDT S-mode PLIC context must satisfy `enable_offset + stride <= PLIC_CONTEXT_OFFSET` (guaranteeing `priority_page < enable_pages < context_pages` with no Sv39 mapping alias), unique `hart_id` (including `boot_hart_id`), and unique `supervisor_context`. | [ADR-0260](../adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md) | `fdt-parser`, `test-qemu-mmu` |
| Never enable the same PLIC source on two S-mode contexts simultaneously. Each hart claims strictly from its own S-mode PLIC context (`claim_on_hart`). | [ADR-0179](../adr/0179-dynamic-irq-routing-and-shared-interrupts.md) | `tty-core` (`plic_test.c`), `irq-core`, `test-qemu-irq-routing`, `test-qemu-os-full-net` (`PLIC_SMP=1`) |
| Per RISC-V PLIC 1.0 Sections 6-7, completion must be written to the **exact context that claimed the source** while that source is enabled on that context. When completing an `IN_SERVICE` source whose affinity migrated to another hart, temporarily raise `complete_ctx` `threshold = 1` before setting `enable[complete_ctx]`, write `claim_complete`, restore `enable[complete_ctx]`, then restore `threshold = 0` and arm `target_ctx`. | [ADR-0179](../adr/0179-dynamic-irq-routing-and-shared-interrupts.md) | `tty-core` (`plic_test.c`), `irq-core` |
| Under SMP, absorb external interrupt traps that race with disabling the last PLIC source as spurious once `!micros_plic_has_enabled_sources()`, and keep `sie.SEIE` synchronized across all online harts while any PLIC source is armed. | [ADR-0179](../adr/0179-dynamic-irq-routing-and-shared-interrupts.md) | `test-qemu-smp`, `test-qemu-os-full-net` |

## 5. IPC, Direct Grants, and Authority Isolation

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| IPC messages are pure data (64-byte message, 48-byte payload), never cross-process pointer authority. Cross-address-space data transfers use direct grants (`MICROS_GRANT_CAPACITY = 256`) with explicit direction, bounds, generation checks, and non-transitive service hops. | [ADR-0038](../adr/0038-kernel-managed-direct-grant-registry.md), [ADR-0039](../adr/0039-page-bounded-checked-grant-copy.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | `grant-*`, `ipc-model`, `test-qemu-grant-*`, `test-qemu-vfs` |
| Every syscall and IPC path preserves endpoint generation checks, privilege profile checks, one-shot reply-token ownership, and reserved-zero syscall register checks. | [ADR-0030](../adr/0030-minix-baseline-blocking-ipc.md), [ADR-0041](../adr/0041-unified-risc-v-grant-syscalls.md) | `endpoint-profile`, `ipc-model`, `test-qemu-ipc-*` |
| Never expose direct application access to `RAMFS`, `MFS`, `BLK`, `NET`, `TTY`, `SCHED`, privileged `VM` management/bootstrap controls, raw MMIO, or IRQs; applications interact only through `PM`, `VFS`, and `VM` user protocols (plus RS-authorized `DEVICE_CONTROL` for user-space drivers). | [ADR-0047](../adr/0047-tty-console-handoff-and-serial-protocol.md)..[ADR-0049](../adr/0049-vfs-service-and-application-io-protocol.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | `endpoint-profile`, `vfs-model`, `test-qemu-shell` |

## 6. SMP Concurrency and Strict Lock Rank Ordering

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| Every SMP kernel lock acquisition obeys the strict 7-rank total order `OBJECTS (1) < MM (2) < {GRANT, IRQ} (3) < {FUTEX, IPC} (4) < RQ[0..7] (5, ascending slot) < PERF (6)` with the legacy Big Kernel Lock (`KERNEL (0)`) retired (`acquisitions == 0` on all runtime paths). Distinct non-RQ locks at the same rank may never nest, and trap/idle/user returns assert `held_mask == 0`. | [ADR-0249](../adr/0249-fine-grained-smp-locks-and-cpu-affinity.md), [ADR-0253](../adr/0253-bkl-free-grant-and-ipc-fast-path-concurrency.md) | `smp-lock`, runtime `/proc/lockstat` (`kernel acquisitions == 0`, `order_violations 0`) |
| No quadratic or full-capacity scans on ordinary runtime hot paths (`O(1)` or `O(owned)` grant reclaim pin checks, hashed vnode lookup, bitmap CLOCK reclaim, head-only sender queues). | [ADR-0080](../adr/0080-minix-structural-and-algorithmic-baseline.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | `work-counts`, `vm-swap`, `vfs-core` |

## 7. Parse-Don't-Validate, Freestanding Runtime, and Naming Hygiene

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| **Parse, Don't Validate**: parse untrusted inputs (syscall registers, IPC wire bytes, FDT blobs, ELF images, disk/network wire bytes) **once** at the entry boundary into canonical typed structs/resolved handles. Do not re-validate trusted internal structs, pass redundant `NULL` checks on static singletons, or run whole-table invariant scanners on ordinary runtime hot paths. | [ADR-0266](../adr/0266-parse-dont-validate-and-defensive-bloat-removal.md) | Independent review, host ASan/UBSan suites |
| **Zero implicit freestanding RV64 memory libcalls**: compiled objects under `arch/`, `kernel/`, `servers/`, `lib/virtio/`, `lib/pcie/`, `lib/nvme/`, `lib/ahci/`, `lib/spi/`, `lib/net_hw/`, `lib/xhci/`, `lib/fb/`, and `lib/fs/` must emit **zero** `R_RISCV_CALL` / `R_RISCV_CALL_PLT` relocations to `memcpy`, `memset`, `memmove`, or `memcmp` under `-ffreestanding -fno-builtin -mno-save-restore`. | [ADR-0266](../adr/0266-parse-dont-validate-and-defensive-bloat-removal.md) | `tools/check_no_libcalls.py` (enforced in CI `qemu-core` and `qemu-os-full`) |
| **Self-alias-safe copy helpers**: any helper delegating to `restrict`-qualified `micros_runtime_memcpy` must guard `if (dst != src)` first, and static helper names across linked service `.obj` files must not collide with library static symbol names (`check_user_elf.py` rejects duplicate defined local symbols). | [ADR-0266](../adr/0266-parse-dont-validate-and-defensive-bloat-removal.md) | Host UBSan, `tools/check_user_elf.py` |
| **Bounded stack frames**: every kernel and service function stays strictly within its `-Wframe-larger-than` bound (never placing multi-KiB structs on kernel or emergency trap stacks). | [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) | Clang `-Werror -Wframe-larger-than=...` |
| **Subsystem naming (no internal codename prefix)**: `micros` is the OS project codename, not an internal identifier prefix. New and refactored internal types, functions, macros, and variables in `kernel/`, `servers/`, and drivers use concise subsystem prefixes (`plic_`, `irq_`, `smp_`, `ipc_`, `vm_`, `pm_`, `vfs_`, `mfs_`, `blk_`, `net_`, `tty_`, `nvme_`, `pcie_`) rather than `micros_`/`MICROS_`. Reserve `micros_`/`MICROS_` strictly for public cross-boundary ABI headers/runtime shims (`include/micros/`, `lib/runtime/`) where symbol isolation from host glibc/ASan or NetBSD libc is required. | [ADR-0267](../adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md) | Independent review |

## 8. Fault Isolation, Degraded I/O, and Zero-Leak Baselines

| Invariant | Owning ADRs | Automated enforcement |
| --- | --- | --- |
| Live `RS` reincarnation must transparently recover `BLK`, `TTY`, `MFS`, `NET`, and `SCHED` without corrupting persistent storage or leaking frames, grants, endpoints, or vnodes. | [ADR-0254](../adr/0254-live-rs-core-service-reincarnation.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | `test-qemu-os-full-core` (Stage N21), `test-qemu-os-full-net` (Stage N15) |
| Transient or fatal backend storage I/O failures propagate explicit `EIO` (`MICROS_MFS_RESULT_IO` / `MICROS_VFS_RESULT_IO`) and unwind open vnode references (`PUTNODE`) cleanly rather than trapping VFS with `BACKEND_INVARIANT`. Non-I/O protocol errors continue to fail closed. | [ADR-0152](../adr/0152-persistent-minix-filesystem-and-durable-recovery.md) | `vfs-mfs` (`test_mfs_failed_volume_putnode_io_no_invariant`), `blk-control` |
| Every QEMU end-to-end gate must exit with exact `resources=baseline` (zero leaked frames, grants, endpoints, processes, threads, open files, or vnodes) and clean two-boot disk durability (`e2fsck -fn` zero errors on `ext2`, `FAT1 == FAT2` on `FAT32`). | [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), [ADR-0262](../adr/0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md) | `test-qemu-shell`, `test-qemu-smp`, `test-qemu-storage`, `test-qemu-os-full-{core,net,toolchain}` |
