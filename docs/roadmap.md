# Roadmap

## Delivery model

Work proceeds in coherent vertical outcomes under
[ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) and the
[AI-native workflow](development/ai-native-workflow.md). By default, one outcome
is delivered in one pull request with small green commits and contract-first
native and QEMU tests. Separate design-only PRs and new ADRs are reserved for
major architectural, ABI, or privilege-boundary changes. Accepted ADRs control
behavior, the [development DAG](architecture/development-dag.md) controls
ordering, and the milestone exit criteria below control completion.

## Current status

Milestones 0 through 28 plus [ADR-0266](adr/0266-parse-dont-validate-and-defensive-bloat-removal.md)
(Phases S0-S4c across `kernel/` and `servers/`) and the Occam's Razor simplification program (Phases P0-P4) of
[ADR-0280](adr/0280-occams-razor-simplification-program.md) are **complete**
and verified by `129` host ASan/UBSan CTests, `tools/check_docs.py` (`194`
active ADRs), `tools/check_posix_conformance.py` (`26` pure-POSIX targets),
hosted Ubuntu 24.04 Linux GitHub Actions CI, and RISC-V64 QEMU gates across
`virt` and `sifive_u` from the single-hart v0.1 shell baseline
(`test-qemu-shell`, `test-qemu-shell-sifive-u`) through multi-GiB SMP and flat
`booti` `Image` boot across standard and relocated physical DRAM bases
(`test-qemu-smp`, `test-qemu-smp-sifive-u`, `test-qemu-board-image` at
`0x80200000`, `0x90200000`, and `0x100200000`), the two-boot 4-hart
11-service persistent full-POSIX OS (`test-qemu-os-full-{core,net,toolchain}`,
`-m 256M`, standalone `64 MiB` native Linux `ext2` root with unmodified NetBSD 10
interactive `/bin/sh` + `/lib/libedit.so.0` + 78 coreutils + `/lib/libz.so.1` +
`bmake-20260912`, 5 pure user-space VirtIO devices, dynamic
`RS`-spawned `/sbin/virtio-rngd`, and live 5-service core fault recovery),
and the Clang/LLD RV64 `--sysroot`, upstream `zlib`/`Lua`/`SQLite`, and
NetBSD 10 native `ext2` root
gates (`test-qemu-sysroot-pie`, `test-qemu-upstream-pkgs`,
`test-qemu-netbsd-userland`). All `28/28` staged omissions (`SOM-01`..`SOM-28`)
and all `80/80` audited MINIX baseline runtime findings are closed. Under
[ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md) and
[ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md),
ongoing v2.0 engineering focuses strictly on `kernel/`, `servers/`, and
user-space hardware drivers while retiring duplicated self-authored
`user/posix_*` suites (Stages 1 and 2 complete) and reusing unmodified
**NetBSD** userland + upstream Clang/LLD.

Detailed per-PR history and interface specs remain in Git history and the
Accepted [ADRs](adr/README.md); this table tracks the live architectural
boundaries and owning verification gates.

| Area | Status | Current boundary and key ADRs | Executable gates | Detailed owner |
| --- | --- | --- | --- | --- |
| Kernel, memory, IPC, grants & IRQ | Complete | Higher-half relocatable Sv39 kernel (`0xffffffff80000000` + `192 GiB` direct physmap at `0xffffffc000000000`, PIE `boot.S` + secondary-hart trampoline, zero W^X physmap alias), typed frame ownership, generation-safe endpoints, sync/async IPC (`SENDNB`/`SENDA`), receiver-owned `IPC_FILTER` + timed receive, `256`-slot direct grants and delegated/wildcard/`CPF_TRY`/`VSAFECOPY` grants, least-privilege `DEVICE_CONTROL` (syscall `28`) MMIO/DMA capability mechanism with zero VirtIO drivers in `kernel/`, dynamic multi-source PLIC IRQ routing (`1..31`), and all 80/80 MINIX baseline runtime findings closed ([ADR-0179](adr/0179-dynamic-irq-routing-and-shared-interrupts.md)..[ADR-0182](adr/0182-delegated-wildcard-fault-marked-and-vectored-grants.md), [ADR-0208](adr/0208-tty-and-ramfs-hot-path-baseline-closure.md)..[ADR-0210](adr/0210-lifecycle-plan-reuse-and-streaming-elf-loader.md), [ADR-0264](adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md), [ADR-0265](adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)) | `kernel-objects`, `kernel-memory-map`, `scheduler-core`, `ipc-async`, `ipc-filter`, `grant-ext`, `irq-core`, `device-control`, `test-qemu-mmu`, `test-qemu-board-image`, `test-qemu-ipc-*`, `test-qemu-grant-ext`, `test-qemu-irq-routing` | [System overview](architecture/system-overview.md) |
| Static services, v0.1 shell & control plane | Complete | Six-service v0.1 RAMFS stack (`init`, `sh`, `echo`, `cat`, `ls`, `ps`), scaled to the 12-slot bootstrap ABI / 11-service full-OS manifest (`DS`, `SCHED`, `RS`, `BLK`, `MFS`, `NET`), runnable-load accounting, system-wide `ps`, production shutdown/reboot, dynamic `RS`-spawned hardware drivers (`/sbin/service up -M -D -I`, `/sbin/virtio-rngd`), and live `PM <-> RS` self-healing across user daemons and all 5 recoverable core services (`BLK`, `TTY`, `MFS`, `NET`, `SCHED`) ([ADR-0148](adr/0148-data-store-service-registry.md)..[ADR-0150](adr/0150-reincarnation-server-lifecycle-and-recovery.md), [ADR-0184](adr/0184-production-shutdown-and-reboot-policy.md), [ADR-0185](adr/0185-load-accounting-and-system-inspection.md), [ADR-0223](adr/0223-unified-11-service-resilient-control-plane.md), [ADR-0228](adr/0228-live-rs-self-healing-service-supervision.md), [ADR-0265](adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)) | `ds-core`, `sched-core`, `rs-core`, `pm-coordinator`, `test-qemu-shell`, `test-qemu-ds`, `test-qemu-sched`, `test-qemu-rs`, `test-qemu-sysinfo`, `test-qemu-shutdown`, `test-qemu-os-full-core` | [Node-Q contract](architecture/init-shell.md) and [ADR-0050](adr/0050-post-handoff-elf-spawn.md) |
| Storage, VFS, dynamic mounts & encrypted volumes | Complete | VirtIO-MMIO `BLK` (`64`-block LRU cache), scaled journaled `MFS` v2 + native Linux `ext2` root (`512`-slot O(1) hashed LRU block cache in full-OS profile, `/bin/{mkfs,fsck}.mfs`), hashed `512`-vnode `VFS` with `/dev` and `/proc`, dynamic mounts (`tmpfs`, `MS_BIND`, secondary `mount -t mfs`, `MS_RDONLY`/`NOEXEC`/`NOSUID`/`NODEV`/`REMOUNT`), `chroot(2)` & sticky-dir hardening, loopback devices (`/dev/loop0..3`), and `MCRYPT1` ChaCha20-Poly1305 AEAD encrypted volumes (`/dev/mapper/*`, `/bin/{losetup,cryptsetup}`) ([ADR-0151](adr/0151-virtio-block-layer-and-user-block-service.md)..[ADR-0154](adr/0154-asynchronous-file-backed-vm.md), [ADR-0219](adr/0219-scaled-mfs-v2-block-cache-and-sdk.md), [ADR-0220](adr/0220-vfs-character-devices-and-procfs.md), [ADR-0235](adr/0235-vfs-chroot-and-sticky-directory-protections.md), [ADR-0236](adr/0236-mfs-v2-administration-mkfs-and-fsck.md), [ADR-0241](adr/0241-dynamic-vfs-mounts-tmpfs-bind-and-mount-security.md), [ADR-0250](adr/0250-loopback-block-devices-and-authenticated-encrypted-volumes.md), [ADR-0263](adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md)) | `blk-core`, `blk-crypt`, `mfs-core`, `vfs-core`, `vfs-mfs`, `test-qemu-blk`, `test-qemu-mfs`, `test-qemu-mfs-root`, `test-qemu-os-full` | [System overview](architecture/system-overview.md) |
| POSIX.1-2024 + XSI conformance | Complete | `conformance_scope: "posix_2024_complete"`, `_XOPEN_UNIX = 1`, `28/28` SOMs complete, `84` `include/posix/` headers (`76` POSIX/XSI + `8` `sys/*` extensions; `108` files installed in `/usr/include` including BSD and `micros/load_info.h`), `28` System Interfaces families, `35` complete Option Groups (zero `subprofile_gaps`, zero `not_yet_implemented` rows), `10` shell/utility matrix rows (unmodified NetBSD 10 interactive `/bin/sh` + 78 coreutils + `bmake-20260912` [95 NetBSD `/bin` commands], standalone `/bin/mount`+`/bin/umount`, `/bin/ps`, retained `micros` OS tool/daemon suites, and upstream Clang/LLD `--sysroot` + `/lib/ld.so`), and `26` verified pure-POSIX targets ([ADR-0081](adr/0081-complete-posix-compatible-system-goal.md), [ADR-0155](adr/0155-dynamic-vm-regions-and-user-page-faults.md)..[ADR-0203](adr/0203-posix-2024-libintl-message-utilities-and-complete-conformance.md), [ADR-0211](adr/0211-posix-2024-optional-system-option-groups.md)..[ADR-0217](adr/0217-full-xsi-xopen-unix-closure.md), [ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md), [ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) | `check_posix_conformance.py`, `posix-*`, `bsd-compat`, `test-qemu-posix-conformance`, `test-qemu-posix-libc`, `test-qemu-{dlfcn,math,rt-signals,aio,termios,pthread,sockets,sysroot-pie,netbsd-userland,os-full}` | [Capability matrix](conformance/posix-2024-capability-matrix.md) and [Staged omissions](research/posix-staged-omission-manifest.md) |
| Multi-hart SMP, elastic VM & containers | Complete | 4-hart OpenSBI HSM/IPI/RFENCE SMP, 1:1 preemptive kernel-scheduled pthreads & futexes, 6-rank kernel lock hierarchy with BKL-free `THREAD_CONTROL`, direct `GRANT`, fast-path `IPC` (`NOTIFY`/`REPLY`/`SENDNB`/immediate `SEND`/`RECEIVE`), and timer paths (`/proc/lockstat` v2), CPU affinity (`/bin/taskset`), `256 GiB` low-canonical user VA with unified L1/L0 tables and 25.6-bit ChaCha20 ASLR, `128 MiB` `VM` dynamic physical pool with bitmap-indexed Sv39 Clock reclaim, `64 MiB` chunked `MFS -> VFS -> VM -> BLK` swapfile overcommit, `32 MiB` streaming PIE loader, `mlock` pinning, deterministic OOM killer (`/bin/{mkswap,swapon,swapoff}`), UTS/PID/Mount/Network namespaces, and cgroups v2 (`pids.max`, `memory.max`, `cpu.weight`, `/bin/{hostname,unshare,nsenter,cgctl}`) ([ADR-0204](adr/0204-multi-hart-smp-microkernel-foundation.md), [ADR-0205](adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md), [ADR-0247](adr/0247-elastic-virtual-memory-swap-clock-reclaim-and-oom.md)..[ADR-0249](adr/0249-fine-grained-smp-locks-and-cpu-affinity.md), [ADR-0251](adr/0251-network-namespaces-veth-and-stateful-nat.md), [ADR-0253](adr/0253-bkl-free-grant-and-ipc-fast-path-concurrency.md), [ADR-0264](adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)) | `smp-core`, `smp-lock`, `thread-control`, `vm-region`, `vm-dynamic`, `vm-swap`, `posix-dlfcn`, `container`, `test-qemu-smp`, `test-qemu-pthread`, `test-qemu-os-full-core` | [System overview](architecture/system-overview.md) |
| Networking, VPN, NetNS & security services | Complete | VirtIO-Net MMIO v2 + isolated user-space `NET` dual-stack IPv4/IPv6/TCP/UDP/RAW/DNS server, per-netns stateful firewall + conntrack (`fwctl`), dynamic IPv4/IPv6 L3 routing & RFC 4443 IPv6 forwarding, WireGuard L3 VPN (`wg0`, `Noise_IKpsk2`, `/bin/wg`), network namespaces (`CLONE_NEWNET`), `veth` pairs, L2 virtual bridges + FDB (`/proc/net/bridge`), stateful SNAT/DNAT NAT (`/bin/ip`), live runtime `sysconf(_SC_IPV6/_SC_RAW_SOCKETS)`, TLS 1.3 + X.509v3 (`certgen`, `httpd --tls`, `httpget https://`), SSH-2 + SFTP v3 + `scp` (`/bin/sshutils`), `rlogind`, `syslogd`/`crond`, multi-user `/etc/shadow` + `sudo`/`visudo`, and `pledge`/`unveil`/`NO_NEW_PRIVS` (`/bin/sandbox`) ([ADR-0206](adr/0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md), [ADR-0218](adr/0218-posix-networking-utilities-suite.md), [ADR-0222](adr/0222-multi-user-authentication-and-account-admin-utilities.md), [ADR-0224](adr/0224-network-daemons-httpd-and-rlogind.md), [ADR-0230](adr/0230-proc-net-and-system-introspection-utilities.md)..[ADR-0234](adr/0234-system-operations-syslogd-crond-and-crontab.md), [ADR-0238](adr/0238-proc-net-arp-route-dig-and-ntpdate.md), [ADR-0242](adr/0242-net-stateful-firewall-dynamic-routing-and-ctl.md), [ADR-0245](adr/0245-pledge-unveil-sandboxing-and-sudo-delegation.md), [ADR-0246](adr/0246-wireguard-l3-vpn-tunnel-and-wg-utility.md), [ADR-0251](adr/0251-network-namespaces-veth-and-stateful-nat.md), [ADR-0255](adr/0255-symmetric-per-netns-networking-and-runtime-posix-net-queries.md)) | `net-control`, `net-core`, `net-wg`, `net-ns-nat`, `net-model`, `vfs-net`, `sandbox`, `posix-{net,tls,ssh,auth,tool}-utils`, `test-qemu-net`, `test-qemu-os-full` | [System overview](architecture/system-overview.md) |
| Clang/LLD sysroot, NetBSD userland, ASLR/PIE & debugging | Complete | Upstream Clang/LLD RV64IMAC LP64 soft-float `--sysroot` (`micros-rv64-cc`, `lib/ldso/` `/lib/ld.so`, `include/bsd/`, `lib/bsd/`, `usr/lib/libc.so`, `usr/lib/crt0.o`), ELF64 PIE + `DT_NEEDED` + `$ORIGIN` + Full RELRO under ChaCha20 ASLR, unmodified upstream `zlib 1.3.1`/`Lua 5.4.7`/`SQLite 3.49.1`, unmodified NetBSD 10 interactive `/bin/sh` (`/lib/libedit.so.0`) + 78 coreutils + `/lib/libz.so.1` + `bmake-20260912` (95 NetBSD `/bin` commands, 169 total `/bin` entries) on standalone native `ext2` root, Stage-1 & Stage-2 retirement of self-authored `user/posix_{c17,lex_yacc,dev_utils,lang_utils,sh,utils,ext_utils,base_utils}`, `ar`/`nm`/`strings`/`strip`/`gzip`/`tar`, `#!` + `/etc/rc` boot, cross-service `rlimit`/`ulimit`, `PTRACE_SYSCALL`/W^X `PTRACE_POKETEXT`, statistical `perf` profiler, and `/bin/{strace,readelf,objdump,mdb,perf,vmstat,ldd}` ([ADR-0221](adr/0221-binary-toolchain-archives-and-shared-libraries.md), [ADR-0237](adr/0237-shebang-exec-rc-boot-and-graceful-shutdown.md), [ADR-0239](adr/0239-cross-service-rlimit-enforcement-and-ulimit.md), [ADR-0240](adr/0240-live-syscall-tracing-wx-text-patching-and-debugging-toolchain.md), [ADR-0243](adr/0243-kernel-perf-profiler-and-live-vm-sched-telemetry.md), [ADR-0244](adr/0244-chacha20-aslr-pie-executables-and-dynamic-linker.md), [ADR-0259](adr/0259-lock-rv64imac-lp64-soft-float-abi.md), [ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md), [ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) | `bsd-compat`, `posix-dbg-utils`, `posix-dlfcn`, `vfs-aslr-interp`, `perf-core`, `vfs-perf`, `test-qemu-ptrace-coredump`, `test-qemu-sysroot-pie`, `test-qemu-upstream-pkgs`, `test-qemu-netbsd-userland`, `test-qemu-os-full` | [Testing strategy](testing-strategy.md) |
| MINIX baseline & verification model | Complete | All 80/80 audited baseline findings (69 B01-B12 + 3 B14 + 7 B13 + B04-F005) are closed; only three acceptance-only barrier nodes (`BASE01`, `STACK13`, `RECERT01`) remain non-blocking historical backlog under [ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), which retired brittle lexical-offset probes and replaced the custom stack prover with compiler-native `-Wframe-larger-than` | `check_docs.py`, `test-unit` (`129/129` CTests + host Python suites) | [ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), [ADR-0208](adr/0208-tty-and-ramfs-hot-path-baseline-closure.md)..[ADR-0210](adr/0210-lifecycle-plan-reuse-and-streaming-elf-loader.md) |
| Milestone 13 (CI, SMP, RS recovery & symmetric net) | Complete | 1. Hosted Ubuntu 24.04 Linux GitHub Actions CI ([ADR-0252](adr/0252-hosted-linux-github-actions-ci.md)); 2. BKL-free `GRANT` and IPC fast-path SMP concurrency ([ADR-0253](adr/0253-bkl-free-grant-and-ipc-fast-path-concurrency.md)); 3. Live `RS` reincarnation of core static services (`NET`/`SCHED`) with transparent `VFS` reconnect ([ADR-0254](adr/0254-live-rs-core-service-reincarnation.md)); 4. Symmetric per-netns L2 bridges/FW/IPv6 forwarding and live `sysconf(_SC_IPV6/_SC_RAW_SOCKETS)` ([ADR-0255](adr/0255-symmetric-per-netns-networking-and-runtime-posix-net-queries.md)) | `.github/workflows/ci.yml`, `smp-lock`, `net-ns-nat`, `test-qemu-smp`, `test-qemu-net`, `test-qemu-posix-conformance`, `test-qemu-os-full` | [Milestone 13](#milestone-13-engineering-gates-bkl-free-microkernel-concurrency-core-service-recovery-and-symmetric-networking) |
| Milestone 14 (Self-hosting, DWARF/mdb, zlib & ABI lock) | Complete | 1. Historical `/bin/c17` RV64 LP64 struct-by-value ABI, bitfields, nested designator continuation, and `-O1` peephole optimizer ([ADR-0256](adr/0256-c17-rv64-struct-abi-bitfields-initializers-and-peephole-opt.md)); 2. DWARF `.debug_line` + `/lib/ld.so` PIE ASLR rendezvous + `/bin/mdb` source-level debugging ([ADR-0257](adr/0257-c17-dwarf-debug-line-and-mdb-source-debugging.md)); 3. True 3-stage `/bin/c17` self-hosting fixed point + unmodified upstream `zlib 1.3.1` build/test ([ADR-0258](adr/0258-c17-stage2-self-hosting-and-third-party-zlib-ecosystem.md), superseded by upstream Clang/LLD `--sysroot` in M21.4b per [ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md)); 4. Permanent `RV64IMAC` `LP64` soft-float ABI lock and defense-in-depth ELF/FPU enforcement ([ADR-0259](adr/0259-lock-rv64imac-lp64-soft-float-abi.md)) | `posix-dbg-utils`, `posix-dlfcn`, `vfs-aslr-interp`, `test-qemu-os-full`, `test-qemu-sysroot-pie`, `test-qemu-upstream-pkgs` | [Milestone 14](#milestone-14-true-stage-2-self-hosting-source-level-debugging-third-party-c-ecosystem-and-fpu-decision) |
| Milestone 15 (FDT, interoperable storage & board readiness) | Complete | 1. Generic FDT platform discovery (`ns16550a`/`dw-apb`/`sifive,uart0`, dynamic PLIC contexts, `sifive_u` bring-up, [ADR-0260](adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md)); 2. VirtIO-RNG, VirtIO-9p (`mount -t 9p`), `PLATFORM_CONTROL`, and `/proc/platform` ([ADR-0261](adr/0261-virtio-rng-virtio-9p-and-proc-platform.md)); 3. Multi-disk VirtIO-Blk, MBR/GPT partitions, and interoperable `FAT32`/`ext2` ([ADR-0262](adr/0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md)); 4. Multi-GiB RAM windowing, `255`-IRQ PLIC, `16`-CPU/`8`-UART FDT, `BLK`/`MFS`/`VFS`/`NET` capacity scaling, 64-byte RISC-V `booti` v0.2 header + reproducible `package_board_image.py`, and `sifive_u` 5-hart `2 GiB` + flat `Image` gates ([ADR-0263](adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md)) | `fdt-parser`, `frame-allocator`, `virtio-periph`, `p9-wire`, `blk-part`, `fat32-ext2`, `vfs-9p-platform`, `vfs-storage-fs`, `test-qemu-shell-sifive-u`, `test-qemu-virtio-periph`, `test-qemu-storage`, `test-qemu-smp-sifive-u`, `test-qemu-board-image`, `test-qemu-os-full` | [Milestone 15](#milestone-15-generic-fdt-device-framework-interoperable-storage-and-physical-risc-v64-hardware) |
| Milestone 16 (Engineering foundation & parallel CI sharding) | Complete | Codified First-Principles & Evidence Discipline (`AGENTS.md`), modularized `12,037`-line `CMakeLists.txt` into `608`-line root + 6 `cmake/*.cmake` modules with `tools/cmake_sources.py`, decomposed `vfs_virtual.c` (`6,344` LOC -> 4 modules) and `vfs_namespace.c` (`5,500` LOC -> 3 modules), decoupled `MICROS_BUILD_FULL_OS` from global PID `888` while keeping strict zero-leak baseline checks, and sharded `test-qemu-os-full` into 3 parallel CI domains (`core`, `net`, `toolchain`) with `<= 254`-byte TTY line-budget regression tests | `check_docs.py`, `check_posix_conformance.py`, `test_run_qemu_os_full`, `test-qemu-os-full-{core,net,toolchain}` | [Milestone 16](#milestone-16-engineering-foundation-buildvfs-modularity-and-parallel-ci-sharding) |
| Milestone 17 (Higher-half relocatable kernel & large VM) | Complete | Higher-half relocatable Sv39 kernel (`0xffffffff80000000` + `192 GiB` direct physmap at `0xffffffc000000000`, PIE `boot.S` + secondary-hart trampoline, `run_qemu_reloc_boot.py` verified at `0x90200000` and `0x100200000` > `4 GiB`), full `256 GiB` low-canonical user VA (`0x10000..0x4000000000`, unified L1/L0 `table_key`, 64-bit `RLIMIT_AS`, 25.6-bit ChaCha20 ASLR), `128 MiB` `VM` dynamic pool (`32768` phys blocks, `49152` resident pages, bitmap CLOCK reclaim), `64 MiB` chunked swap (`16384` slots, `O(N log N)` heapsort dedup), and `32 MiB` direct-to-`mmap` streaming PIE loader ([ADR-0264](adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)) | `kernel-memory-map`, `vm-region`, `vm-dynamic`, `vm-swap`, `mfs-core`, `vfs-mfs`, `posix-dlfcn`, `test-qemu-mmu`, `test-qemu-user-address-space`, `test-qemu-board-image`, `test-qemu-os-full-{core,net,toolchain}` | [Milestone 17](#milestone-17-higher-half-relocatable-sv39-kernel-and-large-memory-vm-pool) |
| Milestone 18 (Pure user-space drivers & full recovery) | Complete | Scaled direct grants (`MICROS_GRANT_CAPACITY: 64 -> 256` with `O(owned)` reclaim pin checks), least-privilege `DEVICE_CONTROL` (syscall `28`) mapping unmanaged MMIO into `[0x7fe00000, 0x7ff00000)` of the static stack L0 table with zero post-handoff kernel RAM allocation, DMA pinning, and hardware quiesce before unmap/unpin, pure user-space `lib/virtio/` drivers deleting all `1,810` lines of VirtIO drivers from `kernel/` (retiring syscalls `17`/`26`, `PLATFORM_CONTROL` read-only), dynamic `RS`-delegated hardware driver model (`/sbin/service up -M -D -I`, `/sbin/virtio-rngd` + `/proc/rng_driver`), and live `RS` reincarnation across all 5 recoverable core services (`BLK`, `TTY`, `MFS`, `NET`, `SCHED`) with `VM` `UPDATE_BLK`, `MFS` `REOPEN`/`REPIN_SWAP`, `VFS` transparent reconnect + `termios`/pending-I/O retry, `/proc/service_ctl`, and Stage N21 two-boot `resources=baseline` gate ([ADR-0265](adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)) | `device-control`, `grant-*`, `blk-core`, `net-core`, `virtio-periph`, `rs-core`, `pm-coordinator`, `mfs-core`, `vfs-mfs`, `vm-swap`, `test-qemu-{shell,blk,net,tty,mfs,mfs-root,rs,irq-routing,virtio-periph,storage}`, `test-qemu-os-full-{core,net,toolchain}` | [Milestone 18](#milestone-18-pure-user-space-mmiodma-drivers-dynamic-rs-drivers-and-full-fault-recovery) |
| Milestone 20 (BKL-free SMP, per-hart PLIC & async VFS) | Complete | 1. Per-hart S-mode PLIC IRQ affinity routing over FDT `hart_s_contexts[]` (PR #434); 2. Full Big Kernel Lock retirement (`kernel` lock acquisitions `== 0`, 7-rank lock hierarchy, per-thread stack handoff, `/proc/lockstat` v3, VFS `/proc` chunked snapshot cache, PR #442); 3. Asynchronous multi-pending `VFS` (`VFS_PENDING_OPERATION_CAPACITY: 1 -> 32`, decoupled `tty_page`, 8-slot `SENDA` `VFS <-> MFS` async disk pipeline, SMP idle-hart round-robin wake & work-conservation fix, and deterministic 1-hart vs 4-hart speedup + `/proc/lockstat` zero-BKL benchmark suite) | `smp-lock`, `irq-core`, `bootstrap-manifest`, `vfs-core`, `vfs-model`, `vfs-mfs`, `test-qemu-{shell,smp,irq-routing}`, `test-qemu-os-full-{core,net,toolchain}` | [Milestone 20](#milestone-20-bkl-free-smp-microkernel-per-hart-plic-routing-and-async-vfs-concurrency) |
| Milestone 19 (Physical buses, native drivers & `ext2` root) | Complete | 1. `VFS_NAME_MAX`/`NAME_MAX` lifted to POSIX `255` bytes (PR #447); 2. Auto-detected native Linux `ext2` root boot (`servers/mfs/ext2_root.c`, `test-qemu-ext2-root`, PR #448); 3. FDT PCIe/SPI/GEM discovery, 64-source `IRQ_CONTROL` (`1..63`), and `DEVICE_CONTROL` bus windows (PR #449); 4. User-space PCIe ECAM + NVMe 1.4 block driver (`lib/pcie/`, `lib/nvme/`, `test-qemu-nvme-ext2-root`, PR #450); 5. User-space SiFive `sifive,spi0` SD/MMC + `cdns,macb` Cadence GEM Ethernet verified on zero-VirtIO QEMU `sifive_u` (`lib/spi/`, `lib/net_hw/`, `test-qemu-sifive-u-ext2-root`) | `pcie-nvme`, `spi-gem`, `fdt-parser`, `device-control`, `irq-core`, `test-qemu-ext2-root`, `test-qemu-nvme-ext2-root`, `test-qemu-sifive-u-ext2-root` | [Milestone 19](#milestone-19-physical-board-buses-native-io-drivers-and-ext2-root-boot) |
| Milestone 21 (Clang/LLD RV64 `--sysroot`, NetBSD userland & retirement) | Complete | 1. Installable Clang/LLD RV64IMAC LP64 `--sysroot` (`micros-rv64-cc`, `lib/ldso/` `/lib/ld.so`, `include/bsd/`, `lib/bsd/`, `test-qemu-sysroot-pie`); 2. Unmodified upstream `zlib 1.3.1`, `Lua 5.4.7`, and `SQLite 3.49.1` on native `ext2` root (`test-qemu-upstream-pkgs`); 3. Unmodified NetBSD 10 `/bin/sh` + 45 coreutils + `bmake-20260912` on native `ext2` root (`test-qemu-netbsd-userland`); 4. Phase-2 NetBSD `libc` evaluation ([ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) and Stage-1 retirement of `user/posix_{c17,lex_yacc,dev_utils,lang_utils}` (`30,787` LOC) with host Clang/LLD precompiled `test-qemu-os-full` probes ([ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md)) | `bsd-compat`, `test-qemu-sysroot-pie`, `test-qemu-upstream-pkgs`, `test-qemu-netbsd-userland`, `test-qemu-os-full-{core,net,toolchain}` | [Milestone 21](#milestone-21-clanglld-rv64-sysroot-netbsd-userland-reuse-and-self-authored-userland-retirement) |
| Milestone 22 (Standalone bootable NetBSD 10 `ext2` OS & Stage-2 retirement) | Complete | 1. M22.1 (Complete): POSIX `SA_RESTART`/`REG_STARTEND`/`FNM_CASEFOLD`, BSD `vis`/`termcap`/`kqueue` (`lib/bsd/` under 5k LOC), unmodified NetBSD 10 `/lib/libedit.so.0` + full interactive `/bin/sh` + 73 coreutils + `/lib/libz.so.1` + `bmake-20260912` on `64 MiB` `ext2` root; 2. M22.2 (Complete): First-class standalone `build-netbsd-os-image` + `package-netbsd-board-image` (`tools/build_netbsd_os_image.py`, standalone `user/mount/mount.c`, zero `mfs-root.seed.img` overlay) and SMP quiescent-window yield fix; 3. M22.3 (Complete): Rank-ordered SMP lock + 64-bit resource capture fix, O(1) 512-slot MFS block cache + batched ext2 unlink/full-block write path, 5 more NetBSD 10 utilities (`expr`/`getconf`/`logger`/`nice`/`renice` -> 78 coreutils / 95 NetBSD `/bin` commands / 169 total `/bin` entries), PM/VM/VFS/ld.so `SANDBOX_FLAG_LDSO_BOOTSTRAP` + `SEAL_LDSO`, multi-chunk POSIX `write`/`pread`/`pwrite`, multi-page VFS/PM/BLK/MFS/NET bootstrap stacks, full migration of `build-os-full-image` and all full-OS QEMU gates (`core`, `net`, `toolchain`, `ext2-root`, `nvme-ext2-root`, `sifive-u-ext2-root`, `sysroot-pie`, `upstream-pkgs`, `netbsd-userland`) onto standalone NetBSD 10 native `ext2` root, and ADR-0268 Stage-2 retirement of `user/posix_{sh,utils,ext_utils,base_utils}` (`29,453` LOC) | `sandbox`, `mfs-core`, `bsd-compat`, `shell-resource`, `test_build_netbsd_os_image`, `test-qemu-rt-signals`, `test-qemu-os-full-{core,net,toolchain}`, `test-qemu-{ext2,nvme-ext2,sifive-u-ext2}-root`, `test-qemu-{sysroot-pie,upstream-pkgs,netbsd-userland}`, `build-os-full-image`, `build-netbsd-os-image`, `package-netbsd-board-image` | [Milestone 22](#milestone-22-standalone-bootable-netbsd-10-ext2-os-and-stage-2-retirement) |
| Milestone 23 (MINIX 3 parity Phase 1: `RS` Live Update, `MIB`/`PCI` services & `goldfish-rtc`) | Complete | 1. M23.1: `RS` Live Update (`service update`), Grant-based SEF state transfer (`include/micros/sef.h`, `lib/application/sef_lu.c`), exclusive `DEVICE_CONTROL` hardware policy handoff & restoration, zero-gap `DS` endpoint rotation, deterministic `PM` timer rollback, `/proc/services` `updating`/`updates=` telemetry, and SEF-capable `/sbin/virtio-rngd` ([ADR-0269](adr/0269-rs-live-update-sef-state-transfer-and-rollback.md)); 2. M23.2: Independent `MIB` (`sysctl`) service (`/sbin/mibd`, `/sbin/sysctl`, `sysctl`/`sysctlbyname`/`sysctlnametomib`), independent `PCI` bus service (`/sbin/pcid`, `/sbin/lspci`), and `google,goldfish-rtc` hardware wall-clock driver (`DEVICE_BUS_RTC`, `/sbin/goldfish-rtcd`) with full SEF Live Update ([ADR-0270](adr/0270-independent-mib-pci-services-and-goldfish-rtc.md)) | `rs-core`, `rs-model`, `pm-coordinator`, `application-client`, `goldfish-rtc`, `pci-bus`, `mib-core`, `bsd-compat`, `test-qemu-os-full-core` | [Milestone 23](#milestone-23-minix-3-parity-phase-1-rs-live-update-mibpci-services-and-goldfish-rtc) |
| Milestone 24 (MINIX 3 parity Phase 2: PCIe drivers, `FB`/`INPUT`/VT & FS services) | Complete | 1. M24.1 (Complete): Multi-BAR collision-free PCIe allocation (`lib/pcie/`), pure user-space `AHCI` 1.3.1 SATA (`lib/ahci/`, `BLK_HW_AHCI`), `Intel e1000` GbE (`lib/net_hw/e1000.c`, `NET_HW_E1000`), and `xHCI` USB 3.0 (`lib/xhci/`, dynamic `RS`-supervised `/sbin/xhcid` via `/sbin/pcid` BAR0 delegation + `/sbin/lsusb` + SEF Live Update, [ADR-0271](adr/0271-pcie-ahci-e1000-and-xhci-userspace-drivers.md)); 2. M24.2 (Complete): Multi-window `RS` HW policy & `/sbin/lspci --enable-bar`, pure user-space `bochs-display` `FB` (`/dev/fb0`, `/sbin/fbd`, `/sbin/fbctl`, `lib/fb/`), VirtIO-Input `INPUT` (`/dev/input/event0`, `/sbin/inputd`, `lib/virtio/virtio_input.c`), and 4-VT console (`/dev/tty0..tty4`, `/dev/vtm0..vtm4`, `/proc/vt`, `/sbin/chvt`, [ADR-0272](adr/0272-userspace-fb-input-and-multivt-console.md)); 3. M24.3 (Complete): Acyclic `/proc/fs_driver` bridge (`VFS_MOUNT_KIND_USERFS`, `union vfs_fs_scratch`) and three decoupled `RS`-supervised user-space FS servers (`/sbin/iso9660d`, `/sbin/memfsd`, `/sbin/ext2fsd`, `lib/fs/`) with SEF Live Update & crash reincarnation ([ADR-0273](adr/0273-independent-userspace-filesystem-services.md)) | `pcie-nvme`, `pci-bus`, `ahci-core`, `e1000-core`, `xhci-core`, `bochs-fb`, `virtio-input`, `iso9660-core`, `memfs-core`, `ext2fs-core`, `test-qemu-ahci-ext2-root`, `test-qemu-fb-input-vt`, `test-qemu-userfs` | [Milestone 24](#milestone-24-minix-3-parity-phase-2-pcie-drivers-fbinputvt-and-fs-services) |
| Milestone 25 (MINIX 3 parity Phase 3: NetBSD `libterminfo`/`libcurses`/`nvi`/tools & package management) | Complete | 1. M25.1 (Complete): BSD `flock(2)` (`VFS_FLOCK_BSD_SETLK`/`SETLKW`), `openpty(3)`, `strcasestr(3)`, and unmodified NetBSD 10 `/lib/libterminfo.so.2` + `/usr/share/misc/terminfo.cdb`, `/lib/libcurses.so.9`, `/lib/libbz2.so.1`, `/usr/bin/vi` (`nvi`: `ex`/`view`), `/usr/bin/mandoc` (`man`), 20 additional `/usr/bin` utilities (`tic`, `infocmp`, `tput`, `clear`, `tabs`, `bzip2`/`bunzip2`/`bzcat`, `yacc`, `flex`/`lex`, `bc`, `m4`, `column`, `ctags`, `flock`, `getopt`, `jot`, `lam`, `look`, `tsort`, `unvis`, `whereis`), and 14 authentic NetBSD 10 man pages under `/usr/share/man/man1/`; 2. M25.2 (Complete): NetBSD/MINIX 3-compatible binary package manager (`lib/pkg/`, `/sbin/pkg` hardlinked as `pkg_create`, `pkg_add`, `pkg_info`, `pkg_delete`, `pkg_admin`, `pkgin`) with `/usr/pkg` prefix, `/var/db/pkg` metadata, in-process zlib+ustar+SHA-256 verification, atomic staging & rollback, Dewey version solver, and live HTTP + TLS 1.3 HTTPS repository installs/upgrades of real cross-compiled upstream packages ([ADR-0274](adr/0274-binary-package-management-and-pkgin.md)) | `vfs-core`, `posix-libc`, `bsd-compat`, `init-shell-user`, `pkg-core`, `test_build_netbsd_os_image`, `test-qemu-netbsd-userland`, `test-qemu-pkg` | [Milestone 25](#milestone-25-minix-3-parity-phase-3-netbsd-terminfo-curses-nvi-tools-and-package-management) |
| Milestone 26 (Modern RISC-V64 hardware architecture: `Sv48`, `Zicbom`, `AIA` & `MSI-X`) | Complete (M26.1 and M26.2 delivered) | 1. M26.1 (Complete): Runtime-adaptive WARL `Sv48` four-level paging (`satp.MODE=9`, zero post-handoff allocs via static per-process L3 roots, automatic fallback to `Sv39` on `Sv39`-only silicon such as `sifive_u`), FDT `riscv,sv48`/`zicbom`/`riscv,cbom-block-size` discovery, `DEVICE_CONTROL_DMA_SYNC` (`cbo.clean`/`cbo.inval`/`cbo.flush` with safe unaligned edge flush), and live `BLK` DMA sync ([ADR-0275](adr/0275-runtime-adaptive-sv48-and-zicbom-dma.md)); 2. M26.2 (Complete): RISC-V `AIA` (`APLIC` + `IMSIC`) per-hart direct MSI interrupts (`siselect`/`sireg`/`stopei`), `IRQ_CONTROL_{ALLOC,FREE}_MSI`, and PCIe `MSI-X` capability/table programming on live NVMe ([ADR-0276](adr/0276-riscv-aia-aplic-imsic-and-pcie-msix.md)) | `sv39-encoding`, `fdt-parser`, `aia-core`, `irq-core`, `device-control`, `pcie-nvme`, `virtio-periph`, `test-qemu-mmu`, `test-qemu-shell`, `test-qemu-shell-sifive-u`, `test-qemu-sv48-zicbom`, `test-qemu-aia-msix` | [Milestone 26](#milestone-26-modern-riscv64-hardware-architecture-sv48-zicbom-aia-and-msi-x) |
| Milestone 27 (Decoupled `VFS` & generic multi-inflight async `VFS`) | Complete (M27.1 and M27.2 delivered) | 1. M27.1 (Complete): Decoupled secondary FS backends (`ext2`, `vfat`, `9p` + 7-page 9P DMA) out of `FULL_OS` `VFS` (`MICROS_VFS_BUILTIN_SECONDARY_FS=0`), converged wired in-VFS `tmpfs` (`32` blocks, reclaiming `128` pages in `micros-vfs-service.elf`: `507 -> 379 / 512`), expanded `/proc/fs_driver` to `6` slots, and added `RS`-supervised `/sbin/vfatd` (`lib/fs/vfat_fs.{h,c}`) and `/sbin/p9fsd` (`lib/fs/p9_fs.{h,c}`, exclusive VirtIO-9p MMIO + 7-page DMA via `DEVICE_CONTROL`, SEF Live Update & crash reincarnation, [ADR-0277](adr/0277-vfs-decoupling-and-userspace-vfat-9p-services.md)); 2. M27.2 (Complete): Generic multi-inflight per-mount async `VFS` transaction engine (`max_inflight <= 4`, 24-slot shared pool, FIFO anti-starvation barriers, pipelined `memfsd`, [ADR-0278](adr/0278-generic-multi-inflight-per-mount-async-vfs.md)) | `vfatfs-core`, `p9fs-core`, `vfs-core`, `vfs-storage-fs`, `vfs-9p-platform`, `test-qemu-userfs`, `test-qemu-storage`, `test-qemu-virtio-periph`, `test-qemu-os-full-core` | [Milestone 27](#milestone-27-decoupled-vfs-and-generic-multi-inflight-async-vfs) |
| Milestone 28 (Unified `VM` page cache & shared ELF `.text`) | Complete | Persistent Clock-reclaimable unified `VM` page cache (`VFS` `read`/`write`, `MAP_SHARED`, `MAP_PRIVATE`), cross-process read-only ELF `.text`/`.rodata` sharing, `PM -> VM` `PTRACE_POKETEXT` COW break preserving W^X, `/proc/meminfo` `Cached:`, `/proc/vmstat`, and `/proc/sys/vm/drop_caches` ([ADR-0279](adr/0279-unified-vm-page-cache-and-shared-elf-text.md)) | `vm-dynamic`, `vfs-core`, `posix-dlfcn`, `test-qemu-os-full-core`, `test-qemu-os-full-toolchain` | [Milestone 28](#milestone-28-unified-vm-page-cache-and-cross-process-read-only-elf-text-sharing) |

Milestone checklists below are acceptance requirements, not claims that a
milestone is complete because code or a design exists. Milestones 0 through 28
have passed their acceptance gates and remain retained regression baselines.
Exact historical commands, trees and reviews remain in Git history and the
original PRs.

## v0.1 completion goal

Current validation policy is defined by the
[testing strategy](testing-strategy.md), not by earlier task-specific
producer or retirement ceremonies.

`micros` v0.1 is complete when a clean checkout builds with the documented
LLVM/LLD/CMake/Ninja toolchain, boots under RISC-V64 QEMU `virt` through
OpenSBI, and reaches a shell that runs `echo`, `cat`, `ls`, and `ps`.

The system must enforce user isolation and preemption and must include
generation-aware IPC, one-shot reply rights, privilege profiles, direct grants,
the static launcher, VM, PM, TTY, RAMFS, VFS, ELF spawn, init, and automated
native/QEMU/end-to-end tests.

Although v0.1 runs one user thread per process on one hart, process, thread,
endpoint, and hart state must remain distinct. No v0.1 implementation may make
multithreading or SMP require replacing the process identity, scheduler object
model, IPC reply model, or global current-execution representation.

## Long-term completion goal

Accepted
[ADR-0081](adr/0081-complete-posix-compatible-system-goal.md) defines the final
product as a complete POSIX-compatible operating system comparable in breadth
to MINIX. v0.1 remains the first integrated checkpoint, not the final feature
boundary.

Every v0.1 omission of process, thread, signal, credential, terminal, storage,
memory, IPC, networking, libc, shell-language, or utility behavior is a staged
future outcome. A mandatory requirement is conditionally inapplicable only
when POSIX itself says so and the exact condition does not hold. MINIX remains
the internal mechanism baseline; POSIX.1-2024 defines the final portable
interface and behavior.

The closed
[staged-omission manifest](research/posix-staged-omission-manifest.md) owns
every current deferral exactly once.

## Milestone 0: design baseline

### Deliverables

- architecture overview;
- MINIX dependency analysis;
- development DAG;
- testing strategy;
- initial ADR set;
- repository documentation index.

### Exit criteria

- every initial ADR is reviewed and either Accepted, revised, or Rejected;
- the shell MVP boundary is unambiguous;
- the implementation order contains no dependency cycle;
- no implementation files are committed before this gate.

## Milestone 1: reproducible boot

### Deliverables

- RISC-V cross-compilation configuration;
- linker script and boot image;
- OpenSBI/QEMU launch command;
- bounded FDT parser for memory and reserved ranges;
- UART output;
- panic path;
- deterministic test shutdown.

### Exit criteria

- a clean checkout builds with one documented command;
- QEMU prints a versioned boot marker;
- an intentional panic prints location and machine state;
- the host gates distinguish success, explicit failure, panic, unexpected exit,
  and timeout.

## Milestone 2: privileged kernel mechanisms

### Deliverables

- trap entry and exception decoding;
- timer interrupts;
- bootstrap frame allocator;
- typed bootstrap frame ownership and atomic handoff classification;
- kernel and user page tables;
- user-mode entry;
- separate process, thread, endpoint, and hart objects;
- thread execution contexts;
- preemptive round-robin scheduler.

### Exit criteria

- allocator and typed-ownership invariants pass randomized host tests;
- expected exceptions return safely;
- U-mode cannot access kernel-only pages;
- two user threads can be preempted repeatedly without register corruption.

## Milestone 3: protected communication

### Deliverables

- process slots and generation-aware endpoints;
- immutable privilege profiles;
- one-shot reply tokens bound to caller threads;
- blocking send, receive, call, reply/receive, and notification;
- deadlock-chain detection;
- direct grants and safe-copy operations;
- unified user grant syscalls;
- wired post-handoff address resolution for initial services;
- one fixed standalone service ELF and freestanding user-service runtime.

### Exit criteria

- stale endpoints and unauthorized IPC are rejected;
- every blocking transition has a tested wakeup path;
- deadlock tests terminate deterministically;
- grant direction, bounds, overflow, endpoint, and lifetime checks pass;
- real U-mode grant create, revoke, and both copy directions preserve stable
  results and non-result registers;
- wired service roots retain activation, IPC-buffer, and checked-copy access
  after the irreversible ownership handoff;
- one independent user ELF has exact RX, R, and RW/NX load closure, no
  relocation or hosted-libc dependency, loader-zeroed BSS, and an external
  aligned stack;
- startup establishes the reviewed `gp`/`tp` policy, enters the no-argument C
  service function, and traps deterministically if that function returns;
- host-stub tests cover typed wrappers for operations 1 through 10, and one
  real QEMU image proves those production operations through the standalone
  runtime while preserving registers, stack state, initialized data, BSS, and
  read-only data;
- no protocol relies on raw pointers crossing an address space.

## Milestone 4: bootstrap and memory service

### Deliverables

- pointer-free, versioned embedded service manifest with seven-entry storage
  and an exact six-entry production chain;
- generated immutable references to already checked service images;
- deterministic explicit-prerequisite topology and cycle rejection;
- kernel preparation of every static root, image, stack, context, reserved
  endpoint, and held thread before launcher entry;
- bootstrap launcher with manifest-bound release authority only;
- atomic exact-profile installation, endpoint publication, and thread release;
- one exact-generation readiness call and token-bound acknowledgment;
- guest-owned readiness deadlines and stable fatal diagnostics;
- exact manifest privilege, UART-page, and IRQ-source assignments;
- irreversible launcher authority revocation after the last static service;
- VM server;
- one-way ownership handoff from bootstrap memory to VM.

### Exit criteria

- manifest validation rejects unknown versions, malformed entries, missing
  profiles or images, invalid resource fields, missing prerequisites, and
  cycles before manifest-directed service mutation;
- capacity-seven consumers agree on the exact 128-byte service configuration
  and 364,704-byte VM boot-information offsets, active counts, zero tails, and
  digest extent;
- launcher order is deterministic and independent from source array order;
- unreleased endpoints remain hidden and held services remain off ready queues;
- release installs only the exact named immutable profile and publishes one
  endpoint generation atomically with exact scheduler admission;
- malformed, foreign, early, duplicate, and stale readiness cannot release a
  dependent;
- a missing readiness response fails inside the guest with the exact service
  identity and no host-timeout dependence;
- failure before publication preserves or rolls back hidden state, while
  failure after publication is fatal with no recovery fallback;
- VM's generic ready transition follows the irreversible ownership handoff;
- TTY release and readiness retain the ADR-0012 begin/commit gates;
- final completion holds the launcher, clears the exact controller binding,
  and makes bootstrap authority impossible to reintroduce while its retained
  source-only endpoint rejects new destinations until later teardown;
- every usable physical frame has exactly one owner;
- user mapping changes after handoff require VM authority;
- VM's complete fault-handling working set remains wired;
- VM failure while launcher bootstrap is running is a fatal bootstrap error;
  after launcher sealing, VM self-fault uses its exact non-bootstrap fatal
  diagnostic and never recurses into VM.

## Milestone 5: core user-space services

### Deliverables

- PM with application identity, hidden process reservation, spawn metadata,
  exit, zombie, wait, and rollback;
- interrupt-driven TTY with early-console and PLIC handoff;
- RAMFS;
- VFS with descriptors, a synthetic console object, pathname routing, and a
  root mount.

### Exit criteria

- PM starts through the static launcher after VM handoff and receives one
  exact bootstrap-sealed runtime event;
- semantic PIDs, parent/child relationships, init reparenting, zombie
  retention, exact-child and any-child wait, and one-shot wait replies pass a
  deterministic native model;
- PM's initial kernel authority can reserve and abort only one empty hidden
  process, releases every live reservation resource without changing
  endpoint/scheduler/ownership state, and leaves exactly one consumed process
  generation and transaction stale;
- no Milestone 5 PM outcome claims a successful spawn or allocates post-handoff
  user memory before the reviewed VM mapping protocol;
- TTY release follows console begin and one exact VM-installed UART device
  leaf, while TTY readiness follows ownership commit;
- one guest-owned manifest deadline covers the complete console begin through
  readiness sequence without a pre-release timeout gap;
- PLIC source 10 remains in service from kernel claim through exact TTY
  acknowledgment after its low-level callback and before foreground
  input/completion work;
- deterministic QEMU input and output prove canonical CR/LF and erase
  processing, empty-to-nonempty transmit start, interrupt-driven
  receive/transmit, and no routine kernel UART output after begin;
- service protocols reject malformed types and payload lengths;
- client termination releases server-owned state;
- terminal data and file data use exact-direction grants;
- non-transitive data paths use bounded resident bounce buffers;
- init receives working descriptors 0, 1, and 2 without RAMFS device nodes;
- RAMFS validates a reproducible seed before readiness and accepts one exact
  VFS mount;
- RAMFS generation, parent/name, link/reference, block ownership, sparse-file,
  capacity, and failure-atomic invariants pass deterministic native tests;
- a replayable RAMFS model covers at least 8,192 mixed mount, namespace, I/O,
  directory-cursor, release, malformed, stale, capacity, and grant-failure
  transitions;
- one QEMU integration proves the real RAMFS service's seed lookup, writable
  sparse file, complete-record directory cursor, exact grants, balanced
  references, VFS readiness, launcher sealing, and TTY-routed pass marker;
- VFS resolves absolute and relative paths and enforces exact process-local
  descriptor ownership;
- shared open-file descriptions own regular-file offsets and directory
  cursors, while vnode-local and RAMFS reference counts remain balanced;
- application read destinations are completely prevalidated before a
  consuming TTY hop;
- non-copying grant validation preserves checked-copy error precedence, and
  global second-hop grant exhaustion returns `NO_SPACE` without backend
  submission;
- file and terminal data cross application-to-VFS and VFS-to-backend grants
  through resident pages without transitive authority;
- complete RAMFS directory records become complete fixed application records
  with no exposed backend handle;
- pending console reads/writes, completions and cancellation leave
  the VFS receive loop available, including exact
  `CANCEL/REQUEST -> COLLECT/OK` cleanup;
- a replayable VFS model covers at least 8,192 mixed lifecycle, descriptor,
  path, I/O, directory, console, malformed, capacity, and injected-failure
  transitions; and
- one isolated QEMU application probe proves both grant hops, descriptor
  access, absolute/relative routing, translated directories, canonical console
  input, TTY output, a no-authority resident-output drain barrier, zero live
  grants, and clean launcher sealing without claiming production spawn.

## Milestone 6: shell MVP

Milestone 6 is internally gated. The ELF spawn path is implemented and
reviewed first with an isolated dynamic PID-1 fixture and child application.
Production init, shell policy, and commands begin only after that fixture
proves failed-spawn rollback, successful activation, normal exit, wait, and
complete child-resource release.

### Deliverables

- ELF-spawn gate:
  - bounded static RISC-V ELF loading;
  - post-handoff VM allocation, scratch initialization, mapping, freeze,
    rollback, and release for one reserved child;
  - target-proven VM scratch preemption, inactive-root validation,
    reactivation, and stale-translation removal;
  - PM/VFS/VM spawn transaction with explicit descriptor duplication and
    complete preactivation rollback;
  - PM-only thread, endpoint, application-profile, context, and activation
    transitions;
  - separate argv/env application startup and normal-return exit;
  - RISC-V instruction-fetch synchronization before a child runs; and
  - deterministic dynamic-parent/child QEMU resource-baseline proof;
- shell gate:
  - production init;
  - interactive shell;
  - `echo`, `cat`, `ls`, and `ps`; and
  - automated serial end-to-end scenario.

Accepted
[ADR-0079](adr/0079-production-init-shell-and-basic-commands.md) and the
[node-Q architecture](architecture/init-shell.md) define this shell gate.
The bounded outcome uses the existing direct spawn/wait path: PM creates PID 1
after bootstrap sealing, init restarts one console shell, the shell executes
foreground application commands, and PM publishes an application-only process
snapshot for `ps`. Fork, signals, getty/login, full shell grammar, pipes,
redirection, job control, and static-service enumeration remain later work.

### Exit criteria

- the ELF-spawn gate proves one post-freeze failed spawn leaves no resource,
  one valid child receives exact argv/env and descriptors, and child
  exit/wait returns to the post-init baseline;
- a QEMU component preempts VM with the scratch leaf present, activates a
  distinct Sv39 root, reactivates VM through the ordinary scheduler path, and
  proves `SCRATCH_COMMIT` removes both the PTE and usable translation;
- the complete system boots from a clean build;
- the required command scenario succeeds without manual timing assumptions;
- process exit and wait leave no process, frame, descriptor, or inode leak;
- repeated scenario runs produce the same externally visible result.

## Milestone 7: resilient control plane

### Deliverables

- DS endpoint publication;
- user-space scheduler policy;
- RS lifecycle management;
- service crash injection and restart.

### Exit criteria

- service identity changes invalidate stale endpoints;
- dependencies observe a controlled restart notification;
- injected restart tests preserve or explicitly discard state according to the
  service contract;
- bootstrap-only authority is not reintroduced.

## Milestone 8: persistent storage

### Deliverables

- VirtIO block layer;
- persistent filesystem with POSIX metadata and link semantics;
- durable mount and recovery boundaries;
- [asynchronous file-backed VM interface](adr/0154-asynchronous-file-backed-vm.md).

### Exit criteria

- file data and metadata survive deterministic reboot scenarios;
- pathname, permission, link, timestamp, locking, and descriptor behavior map
  to the POSIX capability matrix;
- VFS/VM file-backed cycles use an explicit asynchronous protocol.

## Milestone 9: POSIX system semantics

### Deliverables

- `fork`, complete `exec`, process groups, sessions, and job control;
- MINIX-baseline copy-on-write fork mappings and write-fault separation;
- POSIX threads and synchronization;
- signals, clocks, timers, credentials, users, and groups;
- pipes, FIFOs, shared memory, memory mapping, and required IPC;
- complete terminal and pseudo-terminal behavior; and
- sockets and required networking interfaces;
- public POSIX headers, libc entry points, error/`errno` behavior, and ABI
  wrappers delivered with each interface family.

### Exit criteria

- every unconditional mandatory System Interfaces row has deterministic
  evidence, and every conditionally mandatory row passes when its
  standard-defined condition holds;
- deferred v0.1 substitutions are removed without weakening the MINIX
  structural/algorithmic baseline;
- fork copy-on-write sharing, write-fault isolation, and release pass native
  and target evidence;
- representative multithreaded and multiprocess applications run unchanged.

## Milestone 10: POSIX shell and utilities

### Deliverables

- complete POSIX shell language;
- mandatory utilities;
- remaining shell/utility-facing libc and userland support;
- explicitly reviewed userland provenance and maintenance policy.

### Exit criteria

- shell grammar, expansion, redirection, pipelines, jobs, and scripts pass
  conformance evidence;
- mandatory utilities pass their capability-matrix rows;
- representative third-party POSIX source builds without project-private
  source changes.

## Milestone 11: complete POSIX conformance

### Deliverables

- versioned POSIX.1-2024 capability matrix;
- claimed option-group profile;
- complete native, QEMU, integration, shell/utility, and application evidence.

### Exit criteria

- every unconditional mandatory row, every applicable conditionally mandatory
  row, and every claimed optional/XSI group passes;
- no required behavior exists only in prose;
- independent review finds no unsupported complete-compatibility claim.

## Milestone 12: multi-hart SMP, 11-service full-POSIX OS, and modern system stack

Status: **Complete** ([ADR-0204](adr/0204-multi-hart-smp-microkernel-foundation.md)
through [ADR-0251](adr/0251-network-namespaces-veth-and-stateful-nat.md)).

### Deliverables

- 4-hart RISC-V64 SMP kernel foundation, rank-ordered fine-grained lock
  hierarchy, `/proc/lockstat`, CPU affinity, and 1:1 preemptive
  kernel-scheduled multi-hart POSIX threads and futexes;
- isolated user-space `NET` dual-stack TCP/IPv4/IPv6/RAW/DNS server over
  VirtIO-Net MMIO v2 with stateful firewall/conntrack, dynamic L3 routing,
  WireGuard L3 VPN (`wg0`), network namespaces (`CLONE_NEWNET`), `veth` pairs,
  and stateful SNAT/DNAT NAT;
- unified 11-service persistent full-POSIX OS image (`DS`, `SCHED`, `RS`, `BLK`,
  `MFS` v2, `NET`, `VM`, `PM`, `TTY`, `VFS`, launcher) with `/dev`, `/proc`,
  dynamic VFS mounts (`tmpfs`, `MS_BIND`, secondary `mount -t mfs`), `chroot(2)`,
  loopback block devices, `MCRYPT1` ChaCha20-Poly1305 encrypted volumes, elastic
  swap/Clock reclaim/OOM, OS containers (UTS/PID/Mount/Net namespaces + cgroups
  v2), and `pledge`/`unveil`/`NO_NEW_PRIVS` sandboxing + `sudo`/`visudo`;
- native RISC-V64 C17 compiler (`/bin/c17`, `/lib/crt0.elf`, `/lib/ld.so`) with
  ELF64 PIE, `DT_NEEDED`, Full RELRO, and ChaCha20 ASLR, complete XSI
  (`_XOPEN_UNIX = 1`), SSH-2/SFTP v3/TLS 1.3/HTTPS daemons, and live debugging
  and statistical profiling tools (`strace`, `mdb`, `readelf`, `objdump`,
  `perf`, `vmstat`, `ldd`), totaling `183` `/bin` entries and `84`
  `include/posix/` headers (`85` installed files in `/usr/include`).

### Exit criteria

- `tools/check_docs.py`, `tools/check_posix_conformance.py`, and all `111/111`
  host ASan/UBSan CTests pass;
- two-boot 4-hart RISC-V64 QEMU `test-qemu-os-full` verifies persistence,
  self-hosted compilation, networking, VPN, netns/NAT, containers, swap/OOM,
  encrypted volumes, sandboxing, and `resources=baseline` teardown across both
  cold boots.

## Milestone 13: engineering gates, BKL-free microkernel concurrency, core-service recovery, and symmetric networking

Status: **Complete** ([ADR-0252](adr/0252-hosted-linux-github-actions-ci.md)
through [ADR-0255](adr/0255-symmetric-per-netns-networking-and-runtime-posix-net-queries.md)).

### Deliverables

1. **Hosted Linux GitHub Actions CI (Complete, [ADR-0252](adr/0252-hosted-linux-github-actions-ci.md))**:
   superseded pre-ADR-0147 `ADR-0088` and `ADR-0089` with an Ubuntu
   24.04 Linux `.github/workflows/ci.yml` running docs/conformance checks, all
   `111` host ASan/UBSan CTests + fast Python host suite, core RISC-V64 QEMU
   gates, and `test-qemu-os-full` on pull requests and `main` pushes.
2. **BKL-free `GRANT` and IPC fast-path SMP concurrency (Complete, [ADR-0253](adr/0253-bkl-free-grant-and-ipc-fast-path-concurrency.md))**:
   extended the 6-rank SMP lock hierarchy ([ADR-0249](adr/0249-fine-grained-smp-locks-and-cpu-affinity.md))
   with `MICROS_LOCK_DOMAIN_IPC` (rank 3) so direct `GRANT` syscalls and
   non-blocking / immediately-completing `IPC` paths (`NOTIFY`, `REPLY`,
   `SENDNB`, immediate `SEND`, immediate pending-notification `RECEIVE`) execute
   concurrently across harts without acquiring the Big Kernel Lock, verified
   via `bkl_bypass_grants`, `bkl_bypass_ipc`, and `order_violations 0` in
   `/proc/lockstat` on 4-hart QEMU.
3. **Live `RS` reincarnation of static core services (Complete, [ADR-0254](adr/0254-live-rs-core-service-reincarnation.md))**:
   extended `RS` + `DS` + `PM` + `VFS` + kernel post-seal fault containment
   (`MICROS_PM_CONTROL_SERVICE_REINCARNATE`) beyond dynamic user daemons
   (`/sbin/service up`, [ADR-0228](adr/0228-live-rs-self-healing-service-supervision.md))
   to perform live U-mode Sv39 crash injection, `RS` automatic reincarnation
   and rolling restarts, `DS` endpoint generation rotation, and transparent
   `VFS` reconnection with `ECONNRESET` stale-socket reset for isolated core
   services `NET` and `SCHED` without kernel reboot or sibling service loss.
4. **Symmetric per-netns networking and runtime POSIX network queries (Complete, [ADR-0255](adr/0255-symmetric-per-netns-networking-and-runtime-posix-net-queries.md))**:
   added L2 virtual bridges with 16-entry FDB aging (`/proc/net/bridge`,
   `/bin/ip link add ... type bridge`, `master`/`nomaster`, `ip bridge`),
   per-netns IPv6 LPM routing + RFC 4443 IPv6 L3 forwarding (`/proc/net/ipv6_route`,
   `/bin/ip -6 route`, `ip nat forward6`), symmetric per-netns stateful firewall
   and conntrack (`fwctl` with arbitrary `veth`/`bridge` names while keeping
   host `eth0` ARP, `wg0`, and `eth0` NAT host-only), and runtime-determined
   `_POSIX_IPV6 0` / `_POSIX_RAW_SOCKETS 0` + live `sysconf(_SC_IPV6/_SC_RAW_SOCKETS)`
   via `MICROS_PM_LOAD_INFO_FLAG_SYSCONF` (allowed under `pledge("stdio")`).

### Exit criteria

- GitHub Actions CI passes green on pull requests and `main` pushes with pinned
  official actions and `contents: read`;
- 4-hart QEMU `/proc/lockstat` demonstrates non-zero BKL-free `GRANT`/`IPC`
  completions under multi-hart load with `order_violations 0` and clean host
  SMP model tests;
- an automated QEMU crash-injection test kills live `NET`, verifies `RS`
  reincarnates it with a fresh endpoint generation in `DS`, and confirms active
  networking resumes cleanly through `VFS` with zero leaked frames or grants;
- multi-container L2 bridge / IPv6 forwarding and dynamic `sysconf` network
  option queries pass host and QEMU tests.

## Milestone 14: true stage-2 self-hosting, source-level debugging, third-party C ecosystem, and FPU decision

Status: **Complete** ([ADR-0256](adr/0256-c17-rv64-struct-abi-bitfields-initializers-and-peephole-opt.md),
[ADR-0257](adr/0257-c17-dwarf-debug-line-and-mdb-source-debugging.md),
[ADR-0258](adr/0258-c17-stage2-self-hosting-and-third-party-zlib-ecosystem.md),
[ADR-0259](adr/0259-lock-rv64imac-lp64-soft-float-abi.md)).

### Deliverables

- **1. `/bin/c17` language and codegen closure (Complete, [ADR-0256](adr/0256-c17-rv64-struct-abi-bitfields-initializers-and-peephole-opt.md))**:
  implemented official RISC-V LP64 psABI pass/return `struct`/`union` by value
  (`1..8` B in `a0`, `9..16` B in `a0:a1` with `a7`/stack split and `_Alignas(16)`
  alignment, `>16` B hidden `sret` + caller copy, variadic `va_arg` aggregates,
  and `div`/`ldiv`/`lldiv`/`imaxdiv` exports in `/lib/crt0.elf`), C17 bitfields
  (RV64 LP64 layout, signed/unsigned/`_Bool`/`:0`/unnamed, compound assign,
  local/global initializers), C17 6.7.9p17-20 cursor-stack undesignated
  initializers after nested designators, and `-O0`/`-O1` direct-operand +
  basic-block RV64 peephole optimization;
- **2. DWARF `.debug_line` emission and `/bin/mdb` source-level debugging (Complete, [ADR-0257](adr/0257-c17-dwarf-debug-line-and-mdb-source-debugging.md))**:
  implemented preprocessor `#line` emission/handling, `C17O` debug-line
  serialization with peephole-remapped statement offsets, standards-compliant
  DWARF v4 `.debug_line` + `.symtab`/`.strtab`/`.shstrtab` ELF64 section
  emission under `/bin/c17 -g`, `/lib/ld.so` `_dl_debug_state` PIE ASLR
  rendezvous, DWARF v2/v3/v4 `.debug_line` decoding (`readelf -wL` and
  `/bin/mdb`), and source-level `b file:line`, `list`, `step`, `next`,
  `finish`, and `file:line` `bt` on default ASLR PIE binaries;
- **3. On-target 3-stage `/bin/c17` self-hosting and unmodified upstream `zlib 1.3.1` build/test (Complete, [ADR-0258](adr/0258-c17-stage2-self-hosting-and-third-party-zlib-ecosystem.md))**:
  implemented O(1) 10-bin segregated allocator with geometric chunk growth and
  in-place `realloc()` (`lib/posix/posix_alloc.c`), `256 KiB` demand-paged
  guarded main user stack (`lib/posix/posix_crt.c`), ISO C17 multi-line
  function-like macro invocations (`user/posix_c17/c17_pp.c`), compact
  slab-allocated AST/token arenas (`c17_core.h`, `c17_lex_parse.c`), and VFS
  `4 KiB` `PT_INTERP` header-prefix probing (`servers/vfs/vfs_spawn.c`) for
  dynamic PIE executables larger than `512 KiB`; vendored unmodified upstream
  `zlib 1.3.1` (`third_party/zlib` Git submodule) and expanded full-OS `mfs-root.seed.img`
  to `16 MiB` with `/usr/src/c17` and `/usr/src/zlib`, proving a bit-for-bit
  identical Stage-1 -> Stage-2 == Stage-3 `/bin/c17` fixed point and building
  and passing unmodified upstream `zlib 1.3.1` (`libz.a` + `example.c`)
  natively inside 4-hart QEMU (Stage N19);
- **4. Hardware FPU vs `RV64IMAC` architectural decision (Complete, [ADR-0259](adr/0259-lock-rv64imac-lp64-soft-float-abi.md))**:
  permanently locked `RV64IMAC` (`-march=rv64imac_zicsr_zifencei -mabi=lp64`)
  soft-float as the canonical `micros` v1.x ABI, centralized
  `MICROS_RISCV_ARCH_FLAGS` in `CMakeLists.txt`, closed `EF_RISCV_FLOAT_ABI`
  ELF validation across `tools/check_elf_sections.py`,
  `servers/vfs/vfs_elf_interp.c`, and `lib/posix/posix_dlfcn_core.c`, added
  `fence.i` on `mprotect(..., PROT_EXEC)`, and verified hard-float `.so`/PIE
  rejection plus `sstatus.FS == Off` `SIGILL` delivery on real 4-hart QEMU.

### Exit criteria

- `/bin/c17` compiles and executes struct-by-value, bitfield, and third-party
  POSIX C workloads natively inside RISC-V64 QEMU without project-private
  patches;
- `/bin/mdb` sets a `file:line` breakpoint and prints source-mapped stack
  frames on a `/bin/c17 -g` binary inside QEMU;
- the hardware-FPU vs `RV64IMAC` architectural decision is recorded in an
  Accepted ADR and reflected consistently in `CMakeLists.txt` and tests.

## Milestone 15: generic FDT device framework, interoperable storage, and physical RISC-V64 hardware

Status: **Complete** ([ADR-0260](adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md)
through [ADR-0263](adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md)).

### Deliverables

- **1. Generic FDT platform discovery, multi-UART console handoff, dynamic PLIC context binding, and second-platform (`sifive_u`) bring-up (Complete, [ADR-0260](adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md))**:
  replace hardcoded QEMU `virt` MMIO addresses, UART/PLIC IRQ numbers, PLIC
  context offsets, `10 MHz` timebase assumptions, and VirtIO-MMIO slot arrays
  with single-pass FDT discovery (`ns16550a`, `snps,dw-apb-uart`,
  `sifive,uart0`, multi-word PLIC `interrupts-extended` per-hart S-mode
  contexts, Sv39 CPU `mmu-type` filtering, and FDT VirtIO-MMIO slot/IRQ
  binding), booting the exact same `kernel/micros.elf` binary into the
  interactive POSIX shell on both QEMU `virt` and QEMU `sifive_u`;
- **2. Interoperable VirtIO peripherals (Complete, [ADR-0261](adr/0261-virtio-rng-virtio-9p-and-proc-platform.md))**:
  FDT-discovered modern VirtIO-MMIO v2 `virtio-rng` hardware entropy feeding
  `VM` ASLR and `/dev/urandom` CSPRNG, `virtio-9p` (9P2000.L) host-guest
  directory sharing (`mount -t 9p`), least-privilege `PLATFORM_CONTROL` syscall
  (`27`), and live `/proc/platform` FDT and VirtIO device inventory
  (`test-qemu-virtio-periph` and 4-VirtIO 4-hart `test-qemu-os-full` coexistence);
- **3. Interoperable on-disk storage and multi-disk block layer (Complete, [ADR-0262](adr/0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md))**:
  multi-disk secondary VirtIO-Blk (`/dev/vda`..`/dev/vde` via `PLATFORM_CONTROL`
  with deterministic primary-vs-secondary MMIO ownership exclusion), user-space
  MBR and CRC32-verified GPT partition discovery (`/dev/vd*[1-4]`,
  `/dev/loop*p[1-4]`), interoperable `FAT32` + VFAT LFN (`mount -t vfat`,
  `/bin/mkfs.vfat`) and `ext2` Rev 0/1 (`mount -t ext2`, `/bin/mkfs.ext2`)
  verified across cold reboots and against Linux `mkfs.ext2`, `e2fsck -fn`,
  `debugfs`, and `FAT1 == FAT2` (`test-qemu-storage` and 5-VirtIO
  `test-qemu-os-full` coexistence);
- **4. Physical RISC-V64 board readiness, capacity scaling, and bring-up packaging (Complete, [ADR-0263](adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md))**:
  multi-GiB physical RAM windowing (`micros_frame_allocator_window_ranges()`
  clipping above the `256 GiB` Sv39 low canonical ceiling and windowing
  post-reservation ranges to `1 GiB` managed RAM with `/proc/platform`
  `ram_fdt_bytes`/`ram_managed_bytes`/`ram_clamped_bytes` telemetry),
  `255`-source PLIC (`8` enable words), `16`-CPU / `8`-UART FDT parsing,
  strided/32-bit `ns16550a` firmware baud preservation, demand-driven capacity
  scaling across `BLK` (`64` cache blocks), `MFS` (`64` cache slots, `128`
  locks), `VFS` (`512` vnodes, `16` pipes, `32` sockets, `128`/`256`/`128`
  tmpfs, `64` vfat/9p nodes), and `NET` (`32` sockets/ARP/NDP/routes/FDB,
  `16` IPv6 routes, `48` fw/conntrack/NAT) within single-page IPC snapshots,
  standard 64-byte RISC-V Linux `booti` v0.2 (`RSC\x05`) header in
  `arch/riscv64/boot.S`, reproducible `tools/package_board_image.py`
  (`package-board-image`) + [bring-up guide](development/physical-board-bringup.md),
  and CI gates `test-qemu-smp-sifive-u` (5-hart `2 GiB`) and
  `test-qemu-board-image` (flat `micros.Image` boot on `virt` + `sifive_u`).

### Exit criteria

- QEMU `virt` and a second platform/device tree boot through the same FDT
  discovery and privilege-profile mechanism without hardcoded board tables;
- interoperable storage mounts and passes read/write durability tests;
- physical RISC-V64 board bring-up passes documented serial boot and shell
  acceptance tests.

## v2.0 master plan (Milestones 16-21)

The v1.0 baseline (Milestones 0-15) proved a complete POSIX.1-2024 + XSI
4-hart microkernel OS, but empirical audit of `main` exposed six coupled
structural ceilings that cannot be solved greedily in isolation:

1. monolithic build/VFS files (`12,037`-line `CMakeLists.txt`, `6,344`-line
   `vfs_virtual.c`, `5,500`-line `vfs_namespace.c`) and a serial `26`-minute
   `test-qemu-os-full` CI gate coupled to a global exact PID (`888`);
2. non-PIE identity-mapped `0x80200000` kernel linkage, `1 GiB` user VA
   (`0x40000000..0x80000000`), `8 MiB` system-wide `VM` dynamic physical pool
   (`MICROS_VM_PHYS_BLOCK_CAPACITY = 2048`), `2 MiB` swap cap, and `512 KiB`
   static executable cap;
3. `1,810` lines of VirtIO device drivers still residing in S-mode kernel
   (`BLK_CONTROL`, `NET_CONTROL`, `PLATFORM_CONTROL`), `MICROS_GRANT_CAPACITY = 64`,
   `MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12` (`11/12` full), and `RS` core
   reincarnation limited to `NET` and `SCHED`;
4. zero non-VirtIO physical storage/NIC drivers (`sifive,spi0` SD/MMC,
   `cdns,macb` GEM Ethernet, `PCIe ECAM` + `NVMe`) and root `/` fixed to
   `1024`-inode `MFS` with `60`-byte `VFS_NAME_MAX`;
5. remaining Big Kernel Lock serialization on blocking IPC, VM/PM/device
   syscalls, faults, and external interrupts, single-hart PLIC routing, and
   single-in-flight `VFS` (`MICROS_VFS_PENDING_OPERATION_CAPACITY = 1`);
6. `102,556` LOC of custom self-authored `user/` suites (including private
   `/bin/c17` and `/bin/mdb`) with no standard Clang/LLD cross-compile
   `--sysroot` or external BSD userland integration, diverging from the MINIX 3
   model of focusing on the microkernel/servers and reusing **NetBSD** userland
   ([ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md)).

Dependency order is fixed by coupling
(`M16 -> M17 -> M18 -> ADR-0266 -> M20 -> M19 -> M21`):
engineering velocity and CI sharding (`M16`) first; higher-half relocatable
kernel and expanded VM memory pool (`M17`) before large workloads or arbitrary
`DRAM_BASE` boards; generic user-space MMIO/DMA driver primitives and dynamic
`RS`-spawned drivers (`M18`) plus Parse-Don't-Validate simplification
([ADR-0266](adr/0266-parse-dont-validate-and-defensive-bloat-removal.md))
before removing the remaining BKL and making `VFS` asynchronous (`M20`), so
every new physical hardware driver in `M19` is born BKL-free with per-hart
PLIC IRQ routing and async `VFS`; lifting `MFS`'s `1024`-inode / `60`-byte-name
root ceiling via native `ext2` root (`M19`) before booting unmodified NetBSD
userland and retiring duplicated self-authored `user/posix_*` suites (`M21`).

Explicit v2.0 non-goals: Linux ABI/binary compatibility, copying MINIX/Linux/BSD
source into `kernel/` or `servers/`, further feature expansion of custom
`/bin/c17` or `/bin/mdb`, breaking the locked `RV64IMAC` LP64 soft-float ABI
([ADR-0259](adr/0259-lock-rv64imac-lp64-soft-float-abi.md)), or weakening
zero-leak resource-baseline gates. Segregated third-party NetBSD userland and
upstream C ecosystem builds are explicitly authorized under
[ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md).

### Milestone 16: engineering foundation, build/VFS modularity, and parallel CI sharding

Status: **Complete**.

#### Deliverables

- Codify First-Principles Analysis and Evidence Discipline in `AGENTS.md` and
  `docs/development/ai-native-workflow.md`;
- Modularize the `12,037`-line `CMakeLists.txt` into cohesive `cmake/*.cmake`
  modules with tool-aware CMake scanning (`tools/cmake_sources.py`);
- Decompose `servers/vfs/vfs_virtual.c` (`6,344` LOC) and
  `servers/vfs/vfs_namespace.c` (`5,500` LOC) by responsibility while
  preserving `micros_vfs_service` resident page limits and all host tests;
- Decouple `MICROS_BUILD_FULL_OS` from global exact PID `888` (retaining full
  zero-leak kernel and service baseline verification), shard
  `tools/run_qemu_os_full.py` into 3 parallel CI domains (`core`, `net`,
  `toolchain`, plus `--suite all`), and add host regression tests enforcing
  shard completeness and the `<= 254`-byte console TTY line-length budget.

#### Exit criteria

- Root `CMakeLists.txt` and split VFS files stay cleanly modularized;
- `tools/check_docs.py`, `tools/check_posix_conformance.py`, all host ASan/UBSan
  CTests, and the fast Python suite pass;
- GitHub Actions CI runs `test-qemu-os-full-{core,net,toolchain}` in parallel
  and reduces full-OS CI wall-clock time from `~26` minutes to `~10` minutes
  with zero dropped assertions or resource leaks.

### Milestone 17: higher-half relocatable Sv39 kernel and large-memory VM pool

Status: **Complete** ([ADR-0264](adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)).

#### Deliverables

- Position-independent early `boot.S` + secondary-hart trampoline and Sv39
  higher-half kernel mapping (`0xffffffff80000000` VMA + `192 GiB` linear direct
  physmap at `0xffffffc000000000` excluding the kernel physical image for zero
  W^X alias, `kernel_root->entries[0..255] == 0`), booting unmodified
  `micros.Image` via U-Boot `booti` at arbitrary 2 MiB-aligned physical bases
  (`test-qemu-board-image` verified at `0x80200000` on `virt`/`sifive_u`,
  `0x90200000`, and `0x100200000` above `4 GiB`);
- Expanded user virtual address space across the full Sv39 low canonical half
  (`256 GiB`, `0x10000..0x4000000000`) with unified 32-bit L1/L0 `table_key`,
  64-bit `RLIMIT_AS`, VA-sorted `/proc/<pid>/maps`, and 25.6-bit ChaCha20 ASLR
  across `VPN2 2..254`;
- Scaled `VM` dynamic physical memory pool to `128 MiB` (`32768` phys blocks,
  `49152` resident pages, `1024` regions, `2048` dynamic tables, `4096` object
  pages, bitmap-indexed `O(used_pages)` CLOCK reclaim), chunked `MFS -> VFS -> VM`
  swap capacity to `64 MiB` (`16384` slots in `1024`-slot chunks with iterative
  `O(N log N)` heapsort deduplication), and direct-to-`mmap` streaming PIE
  loading up to `32 MiB` (`test-qemu-os-full-core` Stage N20 verifying
  concurrent `48 MiB` multi-process RAM, `64 GiB`/`128 GiB` `MAP_FIXED` + COW
  `fork`, `> 9 MiB` on-disk PIE via `/lib/ld.so`, and multi-chunk `6 MiB` swap
  with `32 MiB` MFS v2 root disk on `-m 256M`, while keeping `test-qemu-shell`
  green at `128M`).

#### Exit criteria

- Unmodified `micros.Image` boots on non-`0x80000000` DRAM layouts (including
  `> 4 GiB`) and runs multi-process `> 32 MiB` resident workloads (`48 MiB`)
  cleanly with zero frame leaks (`resources=baseline`).

### Milestone 18: pure user-space MMIO/DMA drivers, dynamic RS drivers, and full fault recovery

Status: **Complete** ([ADR-0265](adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)).

#### Deliverables

- Least-privilege user-space MMIO + bounded DMA capability syscall
  (`DEVICE_CONTROL`, syscall `28`, mapping authorized unmanaged MMIO into
  `[0x7fe00000, 0x7ff00000)` of the static stack L0 table with zero
  post-handoff kernel RAM allocation and deterministic hardware quiesce) and
  scaled direct grant registry (`MICROS_GRANT_CAPACITY: 64 -> 256` with
  `O(owned)` reclaim pin checks);
- Dynamic `RS`-spawned hardware driver model (`DEVICE_POLICY | IRQ_POLICY`,
  `/sbin/service up -M -D -I`, `/sbin/virtio-rngd` + `/proc/rng_driver`)
  removing reliance on fixed `MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12` slots for
  non-bootstrap drivers;
- Migrated all `1,810` lines of kernel VirtIO drivers (Blk, Net, RNG, 9p) into
  pure user-space `lib/virtio/` drivers, retiring syscalls `17` (`BLK_CONTROL`)
  and `26` (`NET_CONTROL`) and reducing `PLATFORM_CONTROL` (`27`) strictly to
  read-only `QUERY_INFO`;
- Extended live `RS` core-service reincarnation from `NET`/`SCHED` to `BLK`,
  `TTY`, and `MFS` with `VM` `UPDATE_BLK` + FUA swap, `MFS` `REOPEN`/`REPIN_SWAP`,
  `VFS` transparent grant-rebind reconnect and `TTY` `termios`/pending-I/O retry,
  root-only `/proc/service_ctl`, and Stage N21 two-boot `resources=baseline`
  verification.

#### Exit criteria

- Zero VirtIO device drivers remain in `kernel/`;
- Automated QEMU fault-injection kills live `BLK`, `TTY`, `MFS`, `NET`, and
  `SCHED` in turn and verifies transparent recovery with zero data corruption
  or leaked frames/grants.

### Milestone 20: BKL-free SMP microkernel, per-hart PLIC routing, and async VFS concurrency

Status: **Complete** (per [ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md)).

#### Deliverables

- Retire the remaining Big Kernel Lock (`smp_kernel_lock_acquire`
  removed from syscall, fault, and interrupt paths);
- Per-hart S-mode PLIC IRQ affinity routing using FDT `hart_s_contexts[]`;
- Asynchronous multi-pending `VFS` (`VFS_PENDING_OPERATION_CAPACITY:
  1 -> 32`) with decoupled `tty_page` and 8-slot `SENDA` `VFS <-> MFS` async
  disk I/O allowing concurrent multi-hart disk, network, and pipe I/O;
- Deterministic multi-hart throughput and lock-contention benchmark suite.

#### Exit criteria

- Zero BKL acquisitions on runtime paths (`/proc/lockstat` `kernel` acquisitions
  `== 0` and `order_violations == 0`);
- 4-hart parallel I/O and workload benchmarks demonstrate measurable multi-hart
  speedup over 1-hart baseline with zero leaks (`resources=baseline`).

### Milestone 19: physical-board buses, native I/O drivers, and `ext2` root boot

Status: **Complete**.

#### Deliverables

- Native `ext2` root filesystem boot (`root=ext2`) interoperable with Linux
  `mkfs.ext2`, `e2fsck`, and `debugfs`, plus lifting `MICROS_VFS_NAME_MAX`
  from `60` to POSIX `255` bytes to host full NetBSD root trees;
- User-space `PCIe ECAM` bus enumerator (`pci-host-ecam-generic`, BAR
  allocation, INTx routing) and user-space **NVMe** block driver verified
  on QEMU `virt -device nvme`;
- User-space SiFive FU540/FU740 **`sifive,spi0` SD/MMC** block driver and
  **`cdns,macb` / Cadence GEM** Gigabit Ethernet driver verified on QEMU
  `sifive_u` (booting the full persistent OS on `sifive_u` with zero VirtIO).

#### Exit criteria

- Persistent full-OS boots and passes two-boot durability on both QEMU
  `virt` (PCIe NVMe + `ext2` root) and QEMU `sifive_u` (SPI-SD + Cadence GEM).

### Milestone 21: Clang/LLD RV64 sysroot, NetBSD userland reuse, and self-authored userland retirement

Status: **Complete** (M21.1 Clang/LLD RV64 `--sysroot` + BSD compat layer, M21.2 unmodified upstream `zlib 1.3.1` / `Lua 5.4.7` / `SQLite 3.49.1`, M21.3-M21.4a `lib/ldso/` decoupling + unmodified NetBSD 10 `/bin/sh` + 45 coreutils + `bmake-20260912` on native `ext2` root + Phase-2 NetBSD `libc` evaluation [ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md), and M21.4b Stage-1 retirement of `user/posix_{c17,lex_yacc,dev_utils,lang_utils}` + host Clang/LLD precompiled `test-qemu-os-full` probes delivered per [ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md)).

#### Deliverables

- Standard installable **Clang/LLD RV64 `--sysroot`** (`include/posix/` +
  `lib/posix/` + `usr/lib/crt0.o` + `usr/lib/libc.so` + `lib/ldso/` `/lib/ld.so`
  + minimal BSD compatibility headers `include/bsd/` and `lib/bsd/` providing
  `<sys/cdefs.h>`, `<sys/queue.h>`, `<err.h>`, `<fts.h>`, and helpers
  `strlcpy`/`strlcat`/`asprintf`/`getprogname`) locked to `RV64IMAC` `LP64`
  soft-float ([ADR-0259](adr/0259-lock-rv64imac-lp64-soft-float-abi.md));
- Reproducible, provenance-isolated external build recipes cross-compiling
  unmodified **NetBSD 10 userland** (`/bin/sh`, 45 core utilities,
  `bmake-20260912`) plus unmodified upstream **zlib 1.3.1**, **Lua 5.4.7**, and
  **SQLite 3.49.1** with upstream Clang/LLD onto a native `ext2` root image;
- Automated 4-hart QEMU end-to-end boot and verification of the NetBSD
  userland root image with zero resource leaks (`resources=baseline`);
- Phase-2 NetBSD `libc` evaluation ([ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md))
  and Stage-1 retirement of `user/posix_{c17,lex_yacc,dev_utils,lang_utils}`
  (`30,787` LOC) while cross-compiling all `test-qemu-os-full` runtime probes
  via host `micros-rv64-cc` into `/usr/libexec/osfull/` (Stage-2 retirement of
  remaining `user/posix_*` suites deferred until NetBSD rootfs coverage expands).

#### Exit criteria

- Standard upstream Clang/LLD cross-compiles unmodified NetBSD userland and
  upstream `zlib 1.3.1`, `Lua 5.4`, and `SQLite 3` against `micros`'s
  `--sysroot`;
- 4-hart QEMU boots the `ext2` NetBSD userland root image cleanly, passes
  upstream test suites, and exits with `resources=baseline`.

### Milestone 22: Standalone bootable NetBSD 10 `ext2` OS and Stage-2 retirement

Status: **Complete** (**M22.1, M22.2, and M22.3 Complete** per [ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md) and [ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)).

#### Deliverables

- **M22.1 (Complete)**: Complete unmodified NetBSD 10 core userland on native `ext2` root (`64 MiB`):
  - POSIX libc upgrades in `lib/posix/`: per-thread `SA_RESTART` + `siginterrupt(sig, 0)` across `read`/`write`/`waitpid`/`waitid`/`wait4`, `REG_STARTEND`, `FNM_CASEFOLD`, `d_namlen`, `st_flags`/`st_birthtim`, NetBSD-compatible `struct statvfs` with `/proc/mounts` matching, and `TIOCGLINED`/`TIOCGQSIZE` TTY ioctls;
  - BSD compatibility expansion in `lib/bsd/` (staying under ADR-0268's `5,000` LOC ceiling): `vis(3)` (`lib/bsd/bsd_vis.c`), VT100/ANSI/dumb `termcap`+`terminfo` (`lib/bsd/bsd_termcap.c`), poll-backed `kqueue`/`kevent` (`lib/bsd/bsd_kqueue.c`), and BSD helpers (`lib/bsd/bsd_ext.c`);
  - Unmodified NetBSD 10 `/lib/libedit.so.0` + full interactive `/bin/sh` (`-ledit`), `/lib/libz.so.1`, `bmake-20260912`, and `73` compiled unmodified NetBSD 10 core utilities plus NetBSD `true`/`false` and `13` standard multi-name symlinks (`90` `/bin` commands), verified across two cold 4-hart QEMU boots (`test-qemu-netbsd-userland`, `e2fsck -fn` 0 errors, `resources=baseline`).
- **M22.2 (Complete)**: Standalone from-scratch OS image, board packaging, SMP quiescent-yield fix, and inventory sync:
  - First-class `build-netbsd-os-image` and `package-netbsd-board-image` CMake targets/presets (`tools/build_netbsd_os_image.py`, `user/mount/mount.c`, `tests/host/test_build_netbsd_os_image.py`) assembling the complete `64 MiB` native Linux `ext2` OS rootfs directly from scratch (zero `mfs-root.seed.img` overlay, zero `putils`/`xutils`/`butils`/`user/posix_sh`), with `micros-net-service` (`servers/net/net_service.c`) cleanly falling back to loopback-only mode when no NIC is attached so flat `booti` `micros.Image` + `rootfs.img` boots standalone out of the box, and `test-qemu-netbsd-userland` verifying `/etc/rc` + `/bin/mount -a` + retained OS tools (`ps`, `free`, `ifconfig`, `readelf`) alongside NetBSD 10;
  - Fixed the 4-hart SMP `shell-test-final-resources detail=0x8/0xa` quiescent-window race in `kernel/tests/shell/shell_test_report.c` by yielding `self`'s ready queue (`smp_rq_lock`, `remaining_counter_ticks = 0`, `reschedule_pending = true`) instead of busy-spinning in S-mode, extending the quiescent deadline to `2 s`, and adding `elf_spawn_kernel_resource_diff_mask` failure diagnostics;
  - Synchronized `tools/validation_plan.py` (`QEMU_WORKFLOWS`, `IMAGE_WORKFLOWS`, `GATE_INPUTS`, `IMAGE_INPUTS`) and `docs/development/building.md` so `test_validation_plan.py` authoritative inventory checks pass completely.
- **M22.3 (Complete)**: Full-OS verification on standalone native `ext2` NetBSD 10 root and ADR-0268 Stage-2 retirement:
  - Fixed SMP `shell-test-final-resources` (`detail=0x070a`) with rank-ordered `OBJECTS -> MM -> GRANT -> IPC -> RQ` locking and 64-bit resource capture;
  - Upgraded `servers/mfs/mfs_storage.c` to an O(1) Fibonacci-hash + intrusive-LRU `512`-slot (`2 MiB`) block cache, added 64-bit `e2r_find_free_bit()`, per-group batched `e2r_free_indirect_tree()`, and full-block overwrite zero-skip in `servers/mfs/ext2_root.c`, and added `FTS_NOSTAT` `d_type` fast path in `lib/bsd/bsd_fts.c`;
  - Added 5 more unmodified NetBSD 10 utilities (`expr` via host-built NetBSD `byacc`, `getconf`, `logger`, `nice`, `renice`) plus full `dd conv=` support (`conv_tab.c`), bringing the standalone image to `78` NetBSD coreutils (`95` NetBSD `/bin` commands, `169` total `/bin` entries);
  - Added PM/VM/VFS/ld.so `SANDBOX_FLAG_LDSO_BOOTSTRAP` + `PM_SANDBOX_OP_SEAL_LDSO` + `SANDBOX_UNVEIL_FLAG_SEAL_LDSO` for PIE execution under `pledge`/`unveil`, fixed multi-chunk POSIX `write`/`pread`/`pwrite` across `VFS_TRANSFER_MAX` (`4096` B) in `lib/posix/posix_unistd.c`, and expanded bootstrap service stacks (`vfs=16 KiB`, `pm`/`blk`/`mfs`/`net=8 KiB`) in `tools/generate_init_shell_fixture.py`;
  - Migrated `build-os-full-image`, `package-board-image`, `test-qemu-os-full-{core,net,toolchain}`, `test-qemu-{ext2,nvme-ext2,sifive-u-ext2}-root`, `test-qemu-sysroot-pie`, and `test-qemu-upstream-pkgs` onto standalone NetBSD 10 native `ext2` root (`build-netbsd-os-image` / `build-netbsd-os-test-image`, `e2fsck -fn` 0 errors and `resources=baseline` across all boots);
  - Executed ADR-0268 Stage-2 retirement deleting `user/posix_{sh,utils,ext_utils,base_utils}` (`29,453` LOC) and their obsolete host/QEMU targets while keeping `test-qemu-rt-signals` offline via `tests/qemu/rt_signals_sh.c` and preserving `posix_2024_complete` conformance (`28/28` SOMs, `35` option groups, `10` shell/utility rows, `26` pure-POSIX targets).

#### Exit criteria

- Standalone `micros` + unmodified NetBSD 10 `ext2` OS image builds and boots directly on QEMU `virt`, NVMe, and `sifive_u` with interactive `libedit` `/bin/sh`, full coreutils, `e2fsck -fn` (0 errors), and `resources=baseline`;
- Duplicated Stage-2 self-authored `user/posix_{sh,utils,ext_utils,base_utils}` suites are retired without regressing POSIX.1-2024 + XSI conformance or the v0.1 `test-qemu-shell` baseline.

### Milestone 23: MINIX 3 parity Phase 1 (`RS` Live Update, `MIB`/`PCI` services, and `goldfish-rtc`)

Status: **Complete** (**M23.1** per [ADR-0269](adr/0269-rs-live-update-sef-state-transfer-and-rollback.md); **M23.2** per [ADR-0270](adr/0270-independent-mib-pci-services-and-goldfish-rtc.md)).

#### Deliverables

- **M23.1**: `RS` Live Update (`service update`), Grant-based SEF state transfer (`include/micros/sef.h`, `lib/application/sef_lu.c`), exclusive `DEVICE_CONTROL` hardware policy transfer & restore, zero-gap `DS` endpoint rotation, deterministic `PM` timer-driven automatic rollback, `/proc/services` `updating`/`updates=` telemetry, and SEF-capable `/sbin/virtio-rngd` verified on 4-hart QEMU;
- **M23.2**: Independent `MIB` (`sysctl`) service (`/sbin/mibd` + `/sbin/sysctl` + live `sysctl`/`sysctlbyname`/`sysctlnametomib`), independent `PCI` bus enumeration/delegation service (`/sbin/pcid` + `/sbin/lspci`), and `google,goldfish-rtc` pure user-space hardware wall-clock driver (`DEVICE_BUS_RTC`, `/sbin/goldfish-rtcd`) with `SO_PEERCRED` root enforcement and SEF Live Update verified on 4-hart QEMU.

#### Exit criteria

- Dynamic `RS`-supervised hardware drivers (`/sbin/virtio-rngd`) upgrade live with state transfer and zero crash restarts, automatically roll back with hardware policy restoration on candidate rejection/crash/timeout, and pass host ASan/UBSan + 4-hart QEMU gates (`e2fsck -fn` 0 errors, `resources=baseline`).

### Milestone 24: MINIX 3 parity Phase 2 (PCIe drivers, `FB`/`INPUT`/VT, and FS services)

Status: **Complete** (**M24.1** complete per [ADR-0271](adr/0271-pcie-ahci-e1000-and-xhci-userspace-drivers.md); **M24.2** complete per [ADR-0272](adr/0272-userspace-fb-input-and-multivt-console.md); **M24.3** complete per [ADR-0273](adr/0273-independent-userspace-filesystem-services.md)).

#### Deliverables

- **M24.1 (Complete)**: Multi-BAR collision-free PCIe allocation (`lib/pcie/pcie.c`, `pcie_assign_bar_and_enable`, `pcie_bdf_mmio32_slot`), pure user-space `AHCI` 1.3.1 SATA driver (`lib/ahci/`, `BLK_HW_AHCI`), pure user-space `Intel e1000` Gigabit Ethernet driver (`lib/net_hw/e1000.c`, `NET_HW_E1000`), and pure user-space `xHCI` USB 3.0 Host Controller driver (`lib/xhci/`, dynamic `RS`-supervised `/sbin/xhcid` receiving scoped BAR0 via `/sbin/pcid` + `/sbin/lsusb` + SEF Live Update), verified simultaneously in `test-qemu-ahci-ext2-root`;
- **M24.2 (Complete)**: Multi-window `struct rs_hw_policy` + `/sbin/lspci --enable-bar`, pure user-space Bochs VBE DISPI framebuffer (`lib/fb/`, `/sbin/fbd`, `/sbin/fbctl`, acyclic `/proc/fb_driver` -> `/dev/fb0`), pure user-space VirtIO-Input keyboard driver (`lib/virtio/virtio_input.c`, `/sbin/inputd`, `/proc/input_driver` -> `/dev/input/event0`), and 4-VT POSIX console (`/dev/tty0..tty4`, `/dev/vtm0..vtm4`, `/proc/vt`, `/sbin/chvt`, `Alt+F1..F4`, `80x25` ANSI framebuffer rendering + flicker-free SEF Live Update), verified with live host QMP `send-key` + `screendump` PPM pixel checks in `test-qemu-fb-input-vt`;
- **M24.3 (Complete)**: Unified `union vfs_fs_scratch` (`VFS <= 512` pages), strictly acyclic `/proc/fs_driver` user-space FS bridge (`VFS_MOUNT_KIND_USERFS`, `include/micros/userfs.h`), and three decoupled `RS`-supervised user-space filesystem servers (`/sbin/iso9660d` ECMA-119 + Rock Ridge `NM`/`PX`/`SL`, `/sbin/memfsd` read-write in-memory POSIX FS with `<= 4 KiB` SEF tree serialization, and `/sbin/ext2fsd` independent read-write Linux ext2 Rev 0/1 over POSIX `pread`/`pwrite`/`fsync`) with SEF Live Update and zero-remount `RS` crash reincarnation, verified in `test-qemu-userfs`.

#### Exit criteria

- `test-qemu-ahci-ext2-root` passes two cold 4-hart QEMU boots with zero VirtIO devices (`ich9-ahci` native ext2 root, `e1000` IPv4/IPv6/DNS/TCP/HTTP + live `crash blk`/`crash net` recovery, `qemu-xhci` `usb-kbd` + `usb-storage` enumeration via `/sbin/pcid` -> `/sbin/xhcid` -> `/sbin/lsusb` + SEF Live Update, `e2fsck -fn` 0 errors, `resources=baseline`);
- `test-qemu-fb-input-vt` passes 4-hart QEMU QMP verification (`bochs-display` BAR0+BAR2 delegation -> `/sbin/fbd` -> `/dev/fb0` + mode switch verified via QMP `screendump` PPM pixels, `virtio-keyboard-device` -> `/sbin/inputd` -> real QMP `send-key` -> `/dev/input/event0` + `/dev/tty1..tty2` + `Alt+F2` VT redraw, non-root `EPERM`, flicker-free SEF Live Update of both daemons, `e2fsck -fn` 0 errors, `resources=baseline`);
- `test-qemu-userfs` passes 4-hart QEMU verification (simultaneous `iso9660d` + `memfsd` + `ext2fsd` mounts via `/bin/mount`, Rock Ridge + multi-chunk read + `EROFS`, full RW CRUD + hardlinks/symlinks/`EXDEV`/`cd`/`pwd`/`df`/`unveil`, SEF Live Update of all three daemons including `memfsd` tree transfer and open shell fd across `ext2fsd` LU, `kill -9` crash + `RS` reincarnation of `ext2fsd`, non-root `EPERM` on `/proc/fs_driver`, host `e2fsck -fn` 0 errors on both root disk and extracted `ext2fsd` image, `resources=baseline`).

### Milestone 25: MINIX 3 parity Phase 3 (NetBSD terminfo, curses, `nvi`, tools, and package management)

Status: **Complete** (**M25.1** and **M25.2** delivered).

#### Deliverables

- **M25.1 (Complete)**: Unmodified NetBSD 10 terminal/screen libraries, `nvi`, and developer utilities on standalone native `ext2` root:
  - Authentic BSD `flock(2)` (`VFS_FLOCK_BSD_SETLK`/`VFS_FLOCK_BSD_SETLKW` in `servers/vfs/vfs_flock.c` supporting OFD locks on `O_RDONLY` files and directories), `openpty(3)` (`lib/posix/posix_termios.c`), `strcasestr(3)` (`lib/posix/posix_str.c`), `SIG_HOLD`, `TIMER_RELTIME`, and full-OS `/sbin/init` `PATH=/bin:/sbin:/usr/bin:/usr/pkg/bin` while preserving `lib/bsd/*.c < 5,000` LOC (`4,990`), `/usr/include` (`108`), and `/bin` (`169`);
  - Unmodified NetBSD 10 `/lib/libterminfo.so.2` (`libtermcap.so.0`) + full `/usr/share/misc/terminfo.cdb` (`tic -ax`), full widechar `/lib/libcurses.so.9`, `/lib/libbz2.so.1`, `/bin/less` linked against `-lterminfo`, `/usr/bin/vi` (`nvi` + NetBSD DB1, symlinks `ex`/`view`, `/var/tmp/vi.recover`), `/usr/bin/mandoc` (`man`), 20 additional `/usr/bin` utilities (`tic`, `infocmp`, `tput`, `clear`, `tabs`, `bzip2`/`bunzip2`/`bzcat`, `yacc`, `flex`/`lex`, `bc`, `m4`, `column`, `ctags`, `flock`, `getopt`, `jot`, `lam`, `look`, `tsort`, `unvis`, `whereis`), and 14 authentic unmodified NetBSD 10 man pages under `/usr/share/man/man1/`.
- **M25.2 (Complete)**: MINIX 3 / NetBSD-compatible binary package manager (`lib/pkg/`, `user/pkg/pkg_main.c`, `/sbin/pkg` hardlinked as `/sbin/{pkg_create,pkg_add,pkg_info,pkg_delete,pkg_admin,pkgin}`, [ADR-0274](adr/0274-binary-package-management-and-pkgin.md)):
  - Interoperable NetBSD `pkgsrc` `.tgz` format (`+CONTENTS`/`+COMMENT`/`+DESC`/`+BUILD_INFO`/`+REQUIRED_BY`/`+AUTOMATIC`, `@cwd`, `@pkgdep`, `@pkgcfl`, `@mode`, `@comment SHA256:`, `@comment SYMLINK:`) with `/usr/pkg` prefix, `/var/db/pkg` database (`flock`-serialized), and `/var/db/pkgin` repository cache;
  - In-process `libz.so.1` + POSIX `ustar` + FIPS 180-4 SHA-256 engine with zero shell-out, strict path/symlink/setuid/CRC32 validation, Dewey version comparison, cycle-checked topological dependency solver, transactional staging and rollback, root-only system mutation enforcement, and live HTTP + TLS 1.3 HTTPS repository sync via safe `fork`+`execv("/bin/httpget", ...)`.

#### Exit criteria

- `test-qemu-netbsd-userland` passes two cold 4-hart QEMU boots verifying `libterminfo.so.2` + `terminfo.cdb` (`tput`, `infocmp`, `tic`, `tabs`, `clear`, `less`), live PTY `libcurses.so.9` + full-screen interactive `vi` (`nvi`) editing persisted across reboot, `ex`, `bzip2`/`bunzip2`/`bzcat`, `bc`, `m4`, `yacc`, `flex`, `mandoc`/`man`, deterministic `flock` mutual exclusion, `tsort`/`column`/`ctags`/`getopt`/`jot`/`lam`/`look`/`unvis`/`whereis`, `e2fsck -fn` 0 errors, and `resources=baseline`.
- Host ASan/UBSan `pkg-core` CTest and two-boot 4-hart QEMU `test-qemu-pkg` pass verifying `pkgin update/search/install/upgrade/remove/autoremove` over live `RS`-supervised HTTP and CA-verified TLS 1.3 HTTPS repositories serving real cross-compiled unmodified upstream `.tgz` packages (`libsqlite3-3.49.1`, `sqlite3-3.49.1`, `lua-5.4.7`, `zlib-tools-1.3.1`, `pkgdemo-1.0`/`2.0`), tampered `FILE_SHA256` rejection, non-root `EPERM` write block + read-only query allowance, reverse-dependency protection, on-target `pkg_create`/`pkg_info -X`/`pkg_add`/`pkg_admin check`/`pkg_delete`, cold-reboot persistence, `e2fsck -fn` 0 errors, and `resources=baseline`.

## Further platform milestones

### Milestone 26: modern RISC-V64 hardware architecture (`Sv48`, `Zicbom`, `AIA`, and `MSI-X`)

Status: **Complete** (**M26.1** and **M26.2** delivered).

#### Deliverables

- **M26.1 (Complete)**: Runtime-adaptive `Sv48` four-level paging and `Zicbom` hardware DMA cache maintenance ([ADR-0275](adr/0275-runtime-adaptive-sv48-and-zicbom-dma.md)):
  - WARL `satp` probe in `arch/riscv64/boot.S` activating 4-level `Sv48` (`satp.MODE=9`, zero post-handoff allocs via static per-process L3 roots in `kernel/memory/mmu_runtime.c`) on `Sv48`-capable cores with seamless fallback to 3-level `Sv39` (`satp.MODE=8`) on `Sv39`-only silicon (`sifive_u`, `-cpu rv64,sv48=off`), plus portable `sv48_virtual_address_is_canonical` / `sv48_vpn_index` primitives;
  - Uniform-CPU FDT discovery of `riscv,sv48`, `zicbom`, and `riscv,cbom-block-size`, `DEVICE_CONTROL_DMA_SYNC` (command `9`) executing `cbo.clean`/`cbo.inval`/`cbo.flush` with safe unaligned edge flushes, `/proc/platform` reporting `mmu_mode` and `cbom_block_size`, and automatic `BLK` driver DMA sync when `cbom_block_size != 0`.
- **M26.2 (Complete)**: RISC-V `AIA` (`APLIC` + `IMSIC`) per-hart direct MSI interrupt delivery and PCIe `MSI-X` ([ADR-0276](adr/0276-riscv-aia-aplic-imsic-and-pcie-msix.md)):
  - FDT discovery of Supervisor `APLIC` (`riscv,aplic`) and Supervisor `IMSIC` (`riscv,imsics`), per-hart phandle file-index mapping, `#interrupt-cells = 2` PCIe `interrupt-map`, and `msi-parent` matching, with automatic `PLIC` fallback on legacy boards;
  - Portable `kernel/platform/aia_core.{h,c}` + `arch/riscv64/aia.h` (`siselect`/`sireg`/`stopei`), secondary-hart IMSIC bringup, wired level-source claim-mask + `setipnum` completion, disjoint `MSI-X` identity pool (`128..143`), `IRQ_CONTROL_{ALLOC,FREE}_MSI`, `lib/pcie` `MSI-X` capability/table programming, and live NVMe `MSI-X` delivery in `servers/blk/blk_service.c`.

#### Exit criteria

- `sv39-encoding`, `fdt-parser`, `aia-core`, `irq-core`, `device-control`, `pcie-nvme`, `test-qemu-mmu`, `test-qemu-shell` (`mode=sv48`), `test-qemu-shell-sifive-u` (`mode=sv39`), `test-qemu-sv48-zicbom` (4-hart `virt` with `-cpu rv64,sv48=on,zicbom=on,cbom_blocksize=64` + NVMe ext2 persistence across cold reboot, plus `-cpu rv64,sv48=off,zicbom=off` `Sv39` fallback, `e2fsck -fn` 0 errors, `resources=baseline`), and `test-qemu-aia-msix` (4-hart `virt` with `-machine virt,aia=aplic-imsic` + PCIe NVMe `MSI-X` direct secondary-hart IMSIC delivery + `BLK` crash/RS recovery + cold reboot, `e2fsck -fn` 0 errors, `resources=baseline`) all pass.

### Milestone 27: decoupled `VFS` and generic multi-inflight async `VFS`

Status: **Complete** (**M27.1** delivered per [ADR-0277](adr/0277-vfs-decoupling-and-userspace-vfat-9p-services.md); **M27.2** delivered per [ADR-0278](adr/0278-generic-multi-inflight-per-mount-async-vfs.md)).

#### Deliverables

- **M27.1 (Complete)**: Secondary-filesystem decoupling, wired `VFS` budget reclamation, and pure user-space `/sbin/vfatd` & `/sbin/p9fsd` ([ADR-0277](adr/0277-vfs-decoupling-and-userspace-vfat-9p-services.md)):
  - Freestanding FAT32 + VFAT LFN engine (`lib/fs/vfat_fs.{h,c}`, `/sbin/vfatd`, `vfatfs-core`) with stable on-disk `node_id`s surviving SEF Live Update and `RS` crash reincarnation;
  - Freestanding 9P2000.L engine (`lib/fs/p9_fs.{h,c}`, `/sbin/p9fsd`, `p9fs-core`) with exclusive VirtIO-9p MMIO + 7-page DMA delegation from `RS` (`DEVICE_CONTROL`), sequential-index-to-64-bit-cookie `Treaddir` pagination, and SEF Live Update open-handle path serialization;
  - Production `MICROS_VFS_BUILTIN_SECONDARY_FS=0` removing built-in `ext2`/`vfat`/`9p` and 7-page 9P DMA from `FULL_OS` `VFS` (with metadata-only `/proc/platform` 9P tag discovery), wired bootstrap `tmpfs` converged to `32` blocks / `128` dirents (`micros-vfs-service.elf` reduced from `507` to `379 / 512` pages), and `/proc/fs_driver` expanded to `6` concurrent slots (`USERFS_SLOT_MAX = 6`).
- **M27.2 (Complete)**: Generic multi-inflight per-mount async `VFS` transaction engine ([ADR-0278](adr/0278-generic-multi-inflight-per-mount-async-vfs.md)):
  - Upgraded `servers/vfs/vfs_userfs.c` from single-inflight `EBUSY` to a 24-slot shared async transaction pool (`USERFS_SLOT_QUEUE_MAX = 8`, `USERFS_SLOT_INFLIGHT_MAX = 4`) with sibling-mount starvation protection, out-of-order `req_id` completion, FIFO anti-starvation per-node & per-mount barrier ordering, dispatch-time `O_APPEND`/sequential offset refresh, cross-handle size coherence, and clean `QUEUED`/`DISPATCHED` cancellation & crash/LU draining;
  - Upgraded `/sbin/memfsd` (`user/fs/memfsd.c`) to negotiate `max_inflight = 4` with `O_NONBLOCK` pipelined batch draining and out-of-order response delivery.

#### Exit criteria

- `vfatfs-core`, `p9fs-core`, `vfs-core` (including `userfs_multi_inflight_async_engine_is_exact`), `vfs-storage-fs`, `vfs-9p-platform`, `check_no_libcalls.py`, `test-qemu-storage`, `test-qemu-virtio-periph`, and 4-hart `test-qemu-userfs` (all 5 simultaneous `RS`-supervised FS daemons `iso9660d` + `memfsd` + `ext2fsd` + `vfatd` + `p9fsd`, 4-hart parallel `O_APPEND`/RW stress with zero `EBUSY`, open-fd SEF Live Update and `kill -9` `RS` reincarnation, host FAT32 + host 9P + `e2fsck -fn` 0-error verification, `resources=baseline`) all pass.

### Milestone 28: unified `VM` page cache and cross-process read-only ELF `.text` sharing

Status: **Complete** ([ADR-0279](adr/0279-unified-vm-page-cache-and-shared-elf-text.md)).

#### Deliverables

- **Persistent Unified `VM` Page Cache & Swapless Clock Reclaim**:
  - Extended `VM`'s `vm_shared_object` (`64 -> 128` objects) and `vm_object_page` (`4096` pages, `16 MiB` unified cache with O(1) `owner_obj` and `CLOCK_REF` in existing 16-byte layout) to persist clean file-backed pages across `munmap`/`exit`;
  - Added pure-mechanism `VM`-only kernel primitives (`VM_DYNAMIC_PCACHE_{LOAD,READ,OVERWRITE}` and `FRAME_OWNER_VM_SHARED_RW` COW split) and strictly acyclic `VFS -> VM` `VM_MESSAGE_PCACHE` (`READ`, `INSERT`, `UPDATE_SLICE`, `INVALIDATE`, `DROP_CLEAN`) + `VM_POPULATE_TRY_CACHE`;
  - Added 2-pass Clock clean-cache reclamation (`reclaim_one_pcache_page`, `reclaim_one_pcache_object`) ahead of anonymous swap-out so clean page cache frames reclaim deterministically even without swap.
- **Cross-Process Shared Read-Only ELF `.text`/`.rodata` & `PTRACE` COW Break**:
  - Attached file-backed `MAP_PRIVATE` mappings (`lib/posix/posix_mman.c`) and non-writable page-aligned ELF `PT_LOAD` segments (`lib/posix/posix_dlfcn.c`) to the unified `VM` page cache with hardware read-only/R+X PTEs and transparent store-fault COW split;
  - Added `PM -> VM` `VM_CONTROL_COW_BREAK` + `VM_DYNAMIC_COW_PTRACE_MAPPED` so `PTRACE_POKETEXT`/`PTRACE_POKEDATA` splits shared `.text`/COW pages per tracee while preserving W^X and unmodified `.text` in sibling processes;
  - Added `/proc/sys/vm/drop_caches`, `Cached:` in `/proc/meminfo`, `nr_pcache_pages` / `pcache_*` in `/proc/vmstat`, and clean shutdown `VM_PCACHE_OP_DROP_CLEAN` for deterministic `resources=baseline`.

#### Exit criteria

- `vm-region`, `vm-dynamic`, `vm-swap`, `vfs-core`, `pm-coordinator`, `check_no_libcalls.py`, `test-qemu-ptrace-coredump`, and 4-hart `test-qemu-os-full-core` / `test-qemu-os-full-toolchain` (verifying `read()`/`write()`/`MAP_SHARED` coherence, `truncate`/`unlink` invalidation, cross-process shared ELF `.text` physical frames, `PTRACE_POKETEXT` COW isolation across concurrent instances, swapless Clock clean-cache reclamation, `e2fsck -fn` 0 errors, and `resources=baseline`) all pass.

Tracked in [v2.0 master plan (Milestones 16-21)](#v20-master-plan-milestones-16-21), [Milestone 22](#milestone-22-standalone-bootable-netbsd-10-ext2-os-and-stage-2-retirement), [Milestone 23](#milestone-23-minix-3-parity-phase-1-rs-live-update-mibpci-services-and-goldfish-rtc), [Milestone 24](#milestone-24-minix-3-parity-phase-2-pcie-drivers-fbinputvt-and-fs-services), [Milestone 25](#milestone-25-minix-3-parity-phase-3-netbsd-terminfo-curses-nvi-tools-and-package-management), [Milestone 26](#milestone-26-modern-riscv64-hardware-architecture-sv48-zicbom-aia-and-msi-x), [Milestone 27](#milestone-27-decoupled-vfs-and-generic-multi-inflight-async-vfs), and [Milestone 28](#milestone-28-unified-vm-page-cache-and-cross-process-read-only-elf-text-sharing).
Physical RISC-V hardware and board-specific drivers remain outside the core
QEMU `virt` POSIX conformance prerequisite ([ADR-0081](adr/0081-complete-posix-compatible-system-goal.md)).

## Major risks

| Risk | Consequence | Mitigation |
| --- | --- | --- |
| Hidden bootstrap cycle | A service cannot start without one of its successors | Validate explicit manifest prerequisites, reject cycles, and release in one deterministic topological order |
| ABI churn | Every service changes at once | Accept endpoint, message, and grant ADRs before service code |
| Assembly bugs | Corruption appears far from the cause | Dedicated QEMU context and trap tests with known register patterns |
| Memory ownership ambiguity | Leaks or double allocation | Central ownership ledger and assertions before/after VM handoff |
| Slow feedback | Kernel bugs become expensive to isolate | Keep pure logic host-testable and QEMU smoke tests short |
| Unbounded or accidental baseline scope | One task imports unrelated architecture or later POSIX breadth | Reproduce complete structures/algorithms through the sequential DAG; treat milestone omissions as staged, not as permission for one broad change |
| Future concurrency requires redesign | Thread or SMP work replaces process and IPC foundations | Separate process/thread/hart objects, rank-ordered SMP locks, and incremental BKL elimination in Milestone 13 |
| Silent service failure | Boot hangs without a diagnosis | Use one guest-owned counter deadline, exact service identity, stable fatal bootstrap records, and `RS` core-service recovery in Milestone 13 |
| Unmonitored regressions across host/target | Image budget or platform regressions slip into `main` | Enforce hosted Linux GitHub Actions CI as the opening Milestone 13 deliverable alongside local ASan/UBSan and QEMU gates |
