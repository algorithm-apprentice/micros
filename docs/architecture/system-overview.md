# System Overview

## Purpose

This document explains the system, not its delivery history.
[The roadmap](../roadmap.md#current-status) owns current status; the linked
subsystem contracts own exact interfaces and acceptance.

`micros` is an educational operating system that uses a small privileged
kernel and isolated user-space services. It independently reimplements the
verified logical structures, algorithms, and behavior of MINIX 3 without
attempting source compatibility, binary compatibility, or a line-by-line
translation.

The first complete product increment is a shell-capable system running under
QEMU. It should be small enough that one developer can trace a process from a
user request through IPC, memory management, filesystem lookup, and back.

A complete POSIX-compatible operating system is the final product goal. The
shell increment (`v0.1`) is the first integrated checkpoint; all `28/28`
staged-omission mechanisms (process/thread/signal/credential/terminal/storage/
networking/libc/shell/utilities) are now implemented and verified in the full
POSIX.1-2024 + XSI system (`test-qemu-os-full`).

## Design principles

1. Keep policy outside supervisor mode unless moving it would create an
   unresolved bootstrap cycle.
2. Introduce one new dependency layer at a time.
3. Prefer explicit protocols and ownership over shared writable state.
4. Make stale identities, invalid transitions, and ownership violations fail
   immediately.
5. Reproduce the dependency-ready MINIX logical structures, algorithm family,
   complexity envelope, and behavior before selecting another mechanism.
6. Defer compatibility, migration, and recovery machinery until a working
   system creates a concrete need for them.
7. Keep implementation provenance clear: MINIX defines structural,
   algorithmic, and behavioral evidence, not source to copy.
8. Preserve explicit extension boundaries for foreseeable features without
   implementing those features before they are needed.
9. Optimize or redesign structures, algorithms, or semantics only after the
   corresponding baseline works end to end.
10. Organize source modules by cohesive authority, resource lifecycle,
    protocol layer, or algorithm rather than accumulating unrelated behavior
    in central core files.

The current structural, algorithmic, and behavioral research gate is defined
by [ADR-0080](../adr/0080-minix-structural-and-algorithmic-baseline.md), which
supersedes the earlier behavioral-only rule in ADR-0025.
Accepted subsystem ADRs remain authoritative until explicitly superseded.
The source-organization rules and current VFS module map are defined by
[ADR-0051](../adr/0051-responsibility-based-source-modules.md) and
[Responsibility-Based Source Organization](source-organization.md).

## Target environment

The accepted v0.1 target is:

- RISC-V 64-bit, little-endian.
- QEMU `virt`.
- OpenSBI firmware.
- One hart.
- One user thread per process.
- Sv39 virtual memory.
- PLIC interrupt delivery with QEMU AIA disabled.
- Minimal FDT parsing for physical memory and reserved ranges.
- Supervisor-mode kernel and user-mode services.
- C17 with a small amount of RISC-V assembly.
- LLVM/Clang, LLD, CMake, and Ninja.

The precise decision is defined by
[ADR-0001](../adr/0001-target-platform.md) and
[ADR-0002](../adr/0002-language-and-toolchain.md).

## Trust boundary

The kernel is the only supervisor-mode `micros` component. It owns mechanisms
that cannot safely be delegated:

- trap and interrupt entry;
- thread execution contexts and context switching;
- page-table activation and validated map/unmap operations;
- physical-frame availability plus typed bootstrap ownership and reservations
  required by the kernel itself;
- endpoint identity and IPC queues;
- IPC permission enforcement;
- direct memory grants and checked cross-address-space copies;
- interrupt routing;
- the initial round-robin scheduling mechanism;
- bootstrap operations required before the first servers are available.

The kernel does not own filesystem namespaces, pathname lookup, process
semantics, executable policy, terminal policy, dynamic service discovery, or
service recovery.

## Components

| Component | Mode | Initial responsibility |
| --- | --- | --- |
| Kernel | Supervisor | Traps, process/thread objects, page-table mechanism, IPC, grants, IRQ routing, bootstrap memory, initial scheduling |
| Bootstrap launcher | User | Release exact manifest-bound services one at a time, acknowledge readiness, then surrender bootstrap authority |
| VM server | User | User-frame ownership, address-space policy across the `256 GiB` low-canonical Sv39 user half (`0x10000..0x4000000000`, unified L1/L0 dynamic tables, 25.6-bit ChaCha20 ASLR), `128 MiB` dynamic physical frame pool (`32768` frames), page-fault decisions, chunked `64 MiB` `MFS -> VFS -> VM -> BLK` demand-paged swapfile overcommit, bitmap-indexed Sv39 Clock reclamation, true `mlock` pinning, and deterministic `SIGKILL` OOM killer ([ADR-0247](../adr/0247-elastic-virtual-memory-swap-clock-reclaim-and-oom.md), [ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)) |
| PM server | User | Process identity, parent/child relationships, spawn, `fork`, `exec`, signals ([ADR-0160](../adr/0160-posix-signals-and-asynchronous-delivery.md)), process groups/sessions/job control ([ADR-0161](../adr/0161-process-groups-sessions-and-job-control.md)), credentials ([ADR-0162](../adr/0162-posix-credentials-permissions-and-access-control.md)), clocks/sleeps/interval timers ([ADR-0163](../adr/0163-posix-clocks-sleeps-and-interval-timers.md)), `ptrace`/core dumps/rlimits ([ADR-0183](../adr/0183-process-tracing-resource-usage-and-core-dumps.md), [ADR-0239](../adr/0239-cross-service-rlimit-enforcement-and-ulimit.md), [ADR-0240](../adr/0240-live-syscall-tracing-wx-text-patching-and-debugging-toolchain.md)), production shutdown/reboot ([ADR-0184](../adr/0184-production-shutdown-and-reboot-policy.md)), load/system inspection ([ADR-0185](../adr/0185-load-accounting-and-system-inspection.md)), `pledge`/`NO_NEW_PRIVS` ([ADR-0245](../adr/0245-pledge-unveil-sandboxing-and-sudo-delegation.md)), OS container namespaces & cgroups (`unshare`/`setns`/`sethostname`/`cgroup_*`, `CLONE_NEWNET`, [ADR-0248](../adr/0248-os-containers-namespaces-and-cgroups.md), [ADR-0251](../adr/0251-network-namespaces-veth-and-stateful-nat.md)), exit, and wait |
| TTY server | User | Serial terminal buffering and character-device protocol |
| RAMFS server | User | Volatile files, directories, and file data |
| VFS server | User | File descriptors, pathname routing, dynamic mount table with quota-bounded `tmpfs`, `MS_BIND`, secondary `mount -t mfs`, and per-mount security enforcement (`MS_RDONLY`/`MS_NOEXEC`/`MS_NOSUID`/`MS_NODEV`/`MS_REMOUNT`, [ADR-0241](../adr/0241-dynamic-vfs-mounts-tmpfs-bind-and-mount-security.md)), first-class `/dev` character/loop/crypt devices and `/proc` procfs ([ADR-0220](../adr/0220-vfs-character-devices-and-procfs.md), [ADR-0250](../adr/0250-loopback-block-devices-and-authenticated-encrypted-volumes.md)), `chroot(2)`/sticky-directory protections ([ADR-0235](../adr/0235-vfs-chroot-and-sticky-directory-protections.md)), `unveil`/`pledge` ([ADR-0245](../adr/0245-pledge-unveil-sandboxing-and-sudo-delegation.md)), mount & network namespace views ([ADR-0248](../adr/0248-os-containers-namespaces-and-cgroups.md), [ADR-0251](../adr/0251-network-namespaces-veth-and-stateful-nat.md)), permissions/access control ([ADR-0162](../adr/0162-posix-credentials-permissions-and-access-control.md)), and filesystem protocol |
| Init | User | Start the initial user environment |
| Shell | User | Interactive command parsing and process launch |
| POSIX libc | User library | Public POSIX headers (`include/posix/`) and freestanding C17 libc (`lib/posix/`) translating standard System Interfaces, `errno`, `stdio`, and `malloc` over PM/VFS/VM clients ([ADR-0164](../adr/0164-public-posix-headers-and-freestanding-libc.md)) |
| POSIX shell | User application | Pure standard POSIX C command-language and interactive job-control shell (`user/posix_sh/`) with quoting, variables, redirections, pipelines, control flow, subshells, globs, traps, VT100/Emacs interactive line editing, tab completion, command history (`history`/`fc`), `ulimit`, and builtins ([ADR-0165](../adr/0165-posix-shell-language-and-job-control.md), [ADR-0226](../adr/0226-gzip-deflate-and-shell-line-editing.md), [ADR-0239](../adr/0239-cross-service-rlimit-enforcement-and-ulimit.md)) |
| POSIX utilities | User application | Independently authored pure standard POSIX C17 multi-call utilities suites: core utilities (`user/posix_utils/`, `putils`, [ADR-0166](../adr/0166-mandatory-posix-utilities-suite.md)), specialized utilities (`user/posix_ext_utils/`, `xutils`: `sed`/`awk`/`find`/`xargs`/`diff`/`pax`, [ADR-0187](../adr/0187-specialized-posix-utilities-xutils.md)), base utilities (`user/posix_base_utils/`, `butils`, [ADR-0196](../adr/0196-complete-posix-2024-base-utilities-and-full-conformance.md), [ADR-0197](../adr/0197-statvfs-process-priority-and-complete-posix-2024-conformance.md), [ADR-0241](../adr/0241-dynamic-vfs-mounts-tmpfs-bind-and-mount-security.md)), programmable/message utilities (`user/posix_lang_utils/`, `lutils`: `ed`/`bc`/`m4`/`gencat`/`msgfmt`/`xgettext`/`gettext`/`ngettext`, [ADR-0196](../adr/0196-complete-posix-2024-base-utilities-and-full-conformance.md), [ADR-0203](../adr/0203-posix-2024-libintl-message-utilities-and-complete-conformance.md)), development/editor utilities (`user/posix_dev_utils/`, `dutils`: `make`/`vi`/`ex`, [ADR-0213](../adr/0213-posix-optional-dev-and-editor-utilities.md)), native RISC-V64 C17 compiler (`user/posix_c17/`, `/bin/c17`, `/bin/cc`, `/lib/crt0.elf`, `/lib/ld.so` with IEEE-754 `float`/`double` soft-float codegen, `<math.h>` exports, `.a` static archive linking, `-shared -fPIC` ELF64 `ET_DYN` shared-library emission, and default PIE + `DT_NEEDED` + Full RELRO, [ADR-0215](../adr/0215-native-riscv64-c17-compiler-and-self-hosting.md), [ADR-0221](../adr/0221-binary-toolchain-archives-and-shared-libraries.md), [ADR-0225](../adr/0225-c17-ieee754-floating-point-and-math-exports.md), [ADR-0227](../adr/0227-c17-full-sdk-selfhosting-and-c17-features.md), [ADR-0244](../adr/0244-chacha20-aslr-pie-executables-and-dynamic-linker.md)), `lex`/`yacc` compiler-generator suite (`user/posix_lex_yacc/`, `/bin/lyutils`, `/bin/lex`, `/bin/yacc`, [ADR-0216](../adr/0216-posix-lex-and-yacc-utilities.md)), dual-stack networking utilities, TLS 1.3/HTTPS, X.509v3 PKI, VPN, netns/NAT & daemons (`user/posix_net_utils/`, `/bin/nutils`, `/bin/ping`, `/bin/host`, `/bin/nc`, `/bin/httpget`, `/bin/httpd`, `/bin/rlogind`, `/bin/ifconfig`, `/bin/netstat`, `/bin/certgen`, `/bin/arp`, `/bin/route`, `/bin/dig`, `/bin/ntpdate`, `/bin/fwctl`, `/bin/wg`, `/bin/ip`, [ADR-0218](../adr/0218-posix-networking-utilities-suite.md), [ADR-0224](../adr/0224-network-daemons-httpd-and-rlogind.md), [ADR-0230](../adr/0230-proc-net-and-system-introspection-utilities.md), [ADR-0232](../adr/0232-pure-posix-tls13-x509-and-https.md), [ADR-0238](../adr/0238-proc-net-arp-route-dig-and-ntpdate.md), [ADR-0242](../adr/0242-net-stateful-firewall-dynamic-routing-and-ctl.md), [ADR-0246](../adr/0246-wireguard-l3-vpn-tunnel-and-wg-utility.md), [ADR-0251](../adr/0251-network-namespaces-veth-and-stateful-nat.md)), binary/archive, compression, container, affinity, block-crypto, and modern Unix utilities & system daemons (`user/posix_tool_utils/`, `/bin/tutils`, `/bin/ar`, `/bin/nm`, `/bin/strings`, `/bin/strip`, `/bin/gzip`, `/bin/gunzip`, `/bin/zcat`, `/bin/tar`, `/bin/sha256sum`, `/bin/base64`, `/bin/free`, `/bin/reboot`, `/bin/poweroff`, `/bin/halt`, `/bin/top`, `/bin/syslogd`, `/bin/crond`, `/bin/crontab`, `/bin/chroot`, `/bin/mkfs.mfs`, `/bin/fsck.mfs`, `/bin/shutdown`, `/bin/mkswap`, `/bin/swapon`, `/bin/swapoff`, `/bin/hostname`, `/bin/unshare`, `/bin/nsenter`, `/bin/cgctl`, `/bin/taskset`, `/bin/losetup`, `/bin/cryptsetup`, [ADR-0221](../adr/0221-binary-toolchain-archives-and-shared-libraries.md), [ADR-0226](../adr/0226-gzip-deflate-and-shell-line-editing.md), [ADR-0229](../adr/0229-modern-unix-essentials-and-live-memory-telemetry.md), [ADR-0230](../adr/0230-proc-net-and-system-introspection-utilities.md), [ADR-0234](../adr/0234-system-operations-syslogd-crond-and-crontab.md), [ADR-0235](../adr/0235-vfs-chroot-and-sticky-directory-protections.md), [ADR-0236](../adr/0236-mfs-v2-administration-mkfs-and-fsck.md), [ADR-0237](../adr/0237-shebang-exec-rc-boot-and-graceful-shutdown.md), [ADR-0247](../adr/0247-elastic-virtual-memory-swap-clock-reclaim-and-oom.md), [ADR-0248](../adr/0248-os-containers-namespaces-and-cgroups.md), [ADR-0249](../adr/0249-fine-grained-smp-locks-and-cpu-affinity.md), [ADR-0250](../adr/0250-loopback-block-devices-and-authenticated-encrypted-volumes.md), [ADR-0251](../adr/0251-network-namespaces-veth-and-stateful-nat.md)), and multi-user authentication & account admin utilities (`user/posix_auth_utils/`, `4755` `/bin/autils`, `/bin/login`, `/bin/passwd`, `/bin/su`, `/bin/sudo`, `/bin/visudo`, `/bin/useradd`, `/bin/userdel`, `/bin/groupadd` over `0600` `/etc/shadow` SHA-256 `crypt()` and `0440` `/etc/sudoers`, [ADR-0222](../adr/0222-multi-user-authentication-and-account-admin-utilities.md), [ADR-0245](../adr/0245-pledge-unveil-sandboxing-and-sudo-delegation.md)), plus modern pure-POSIX SSH-2 & SFTP v3 suite (`user/posix_ssh/`, `/bin/sshutils`, `/bin/ssh`, `/bin/sshd`, `/bin/ssh-keygen`, `/bin/sftp`, `/bin/scp` with X25519, Ed25519, and `chacha20-poly1305@openssh.com` over ChaCha20 CSPRNG `/dev/urandom`, [ADR-0231](../adr/0231-chacha20-csprng-and-modern-ssh2-suite.md), [ADR-0233](../adr/0233-pure-posix-sftp-v3-and-scp.md)), and pure-POSIX RISC-V64 debugging, binary analysis, dynamic-dependency inspection, statistical profiling, and sandboxing suite (`user/posix_dbg_utils/`, `/bin/dbgutils`, `/bin/strace`, `/bin/readelf`, `/bin/objdump`, `/bin/mdb`, `/bin/perf`, `/bin/vmstat`, `/bin/ldd`, `/bin/sandbox` over `PTRACE_SYSCALL`, W^X-safe `PTRACE_POKETEXT`, RV64IMAC disassembly, ELF64 `ET_CORE`/`PT_DYNAMIC`/`PT_GNU_RELRO` inspection, live kernel/VM/scheduler `/proc/{stat,vmstat,perf/*,self/maps,sys/kernel/randomize_va_space}` telemetry, and `pledge`/`unveil`/`NO_NEW_PRIVS` sandboxing, [ADR-0240](../adr/0240-live-syscall-tracing-wx-text-patching-and-debugging-toolchain.md), [ADR-0243](../adr/0243-kernel-perf-profiler-and-live-vm-sched-telemetry.md), [ADR-0244](../adr/0244-chacha20-aslr-pie-executables-and-dynamic-linker.md), [ADR-0245](../adr/0245-pledge-unveil-sandboxing-and-sudo-delegation.md)), unified with `/bin/sh` (`user/posix_sh/`), `/lib/ld.so`, all 185 `/bin/<cmd>` entries/hardlinks, ChaCha20 ASLR, ELF64 PIE (`ET_DYN` + `PT_INTERP`) execution with `DT_NEEDED` and Full RELRO, `#!` shebang execution, `/etc/rc` + `/etc/rc.conf` + `/etc/rc.shutdown` + `/etc/rc.d/*` + `/etc/fstab` boot orchestration and dynamic VFS mounts (`/bin/mount`, `/bin/umount`, multi-mount `/bin/df`, quota-bounded `tmpfs` at `/run`, `MS_BIND`, secondary `mount -t mfs`, and `MS_RDONLY`/`MS_NOEXEC`/`MS_NOSUID`/`MS_NODEV`/`MS_REMOUNT` enforcement), sticky `1777` `/tmp`, VFS-enforced `chroot(2)` containment and sticky-directory hardlink/symlink/regular/FIFO protections, first-class VFS `/dev` character/block devices (`/dev/null`, `/dev/zero`, `/dev/full`, ChaCha20 CSPRNG `/dev/urandom`, `/dev/random`, `/dev/loop0..3`, `/dev/mapper/*`) and `/proc` virtual filesystem (`procfs`, including live `/proc/blk`, `/proc/lockstat`, `/proc/cgroups`, `/proc/<pid>/{status,limits,maps,ns,cgroup}`, `/proc/sys/kernel/{hostname,randomize_va_space}`, `/proc/mounts`, `/proc/stat`, `/proc/vmstat`, `/proc/swaps`, `/proc/sys/vm/reclaim_limit`, `/proc/perf/{stat,samples,ctl}`, `/proc/services` live `DS`/`SCHED`/`RS` control-plane telemetry and `/proc/net/{arp,conntrack,ctl,dev,fw,nat,netns,route,tcp,udp,wg}` live `NET` telemetry and control plane), and all 84 `include/posix/` headers (76 POSIX.1-2024/XSI + 8 `sys/*` extension headers; 85 files installed in `/usr/include` including `micros/load_info.h`) on the 32 MiB persistent MFS v2 root (1024 inodes, double-indirect, 64-slot LRU block cache, 512-vnode hashed VFS) of the 11-service `build-os-full-image` ([ADR-0214](../adr/0214-unified-full-posix-os-userland.md)..[ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)) |
| POSIX system libraries (`SOM-20`) | User library (`include/posix/`, `lib/posix/`) | Freestanding `<locale.h>`, `<sys/utsname.h>`, `<fnmatch.h>`, `<glob.h>`, `<regex.h>` (BRE/ERE PikeVM with capture groups), `<pwd.h>`, `<grp.h>`, and `sysconf`/`pathconf`/`fpathconf`/`gethostname` ([ADR-0167](../adr/0167-posix-locale-regex-glob-databases-and-sysconf.md)) |
| POSIX terminals (`SOM-13`) | TTY / VFS / `lib/posix/` | `/dev/console` and four VFS-owned manager/slave PTY pairs share `lib/tty/tty_ldisc.c` for canonical/raw modes, editing, echo, output processing, all four noncanonical `VMIN`/`VTIME` timed-read regimes, foreground-group signals (`SIGINT`/`SIGQUIT`/`SIGTSTP`/`SIGWINCH`), background `SIGTTIN`/`SIGTTOU` job control, and software flow control (`IXON`/`IXANY`/`tcflow`). See [ADR-0168](../adr/0168-posix-termios-noncanonical-modes-and-ptys.md), [ADR-0169](../adr/0169-pty-controlling-sessions.md), [ADR-0170](../adr/0170-pty-input-signal-delivery.md), and [ADR-0171](../adr/0171-terminal-background-control-sigwinch-and-flow.md). |
| POSIX sockets (`SOM-16`) | VFS / `RAMFS` / `MFS` / `lib/posix/` | VFS-owned `AF_UNIX` (`SOCK_STREAM`/`SOCK_DGRAM`, `S_IFSOCK` nodes, `SCM_RIGHTS` FD passing) and `AF_INET` loopback TCP/UDP sockets integrated with `poll`/`select`, `EINTR`, `fork`/`exec`, `<pthread.h>`, and public networking headers (`<sys/socket.h>`, `<sys/un.h>`, `<sys/uio.h>`, `<netinet/in.h>`, `<netinet/tcp.h>`, `<arpa/inet.h>`, `<netdb.h>`), delegating dual-stack IPv4/IPv6/RAW/DNS sockets to `NET` when present. See [ADR-0178](../adr/0178-posix-sockets-and-networking.md) and [ADR-0206](../adr/0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md). |
| POSIX conformance matrix (`SOM-28`) | `docs/conformance/`, `tools/`, `tests/qemu/` | Machine-audited [POSIX.1-2024 capability matrix](../conformance/posix-2024-capability-matrix.md) (`conformance_scope: "posix_2024_complete"`, `_XOPEN_UNIX = 1`, `28/28` SOMs complete, 84 `include/posix/` headers / 85 installed in `/usr/include`, 28 System Interfaces families, 35 option groups including `XSI`/`XSI_CRYPT`/`XSI_SHM`, 12 shell/utility matrix rows covering retained Stage-2 `user/posix_*` suites + `/bin/ps`, upstream Clang/LLD `--sysroot` + `/lib/ld.so`, and unmodified NetBSD 10 `/bin/sh` + 45 coreutils + `bmake-20260912`, 30 verified pure-POSIX targets), `<unistd.h>` / `sysconf()` profile, zero-private-header checker (`tools/check_posix_conformance.py`), and dual-target unchanged representative workload (`tests/qemu/posix_conformance_workload.c`; [ADR-0188](../adr/0188-posix-2024-conformance-matrix-and-workload-gate.md)..[ADR-0268](../adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) |
| POSIX dynamic linker (`<dlfcn.h>`) | `include/posix/dlfcn.h`, `lib/posix/posix_dlfcn*.c` | User-space RISC-V64 ELF64 `ET_DYN` streaming dynamic loader (`dlopen`, `dlsym`, `dlclose`, `dlerror`, direct-to-`mmap` segment loading up to `32 MiB`) over W^X Sv39 VM pages with RELRO, `fence.i`, `DT_NEEDED`, `.gnu.hash`/`.hash`, `DT_INIT_ARRAY`/`DT_FINI_ARRAY`, `RTLD_LOCAL`/`RTLD_GLOBAL`/`RTLD_DEFAULT`/`RTLD_NEXT`, and thread-local `dlerror()` ([ADR-0189](../adr/0189-posix-dynamic-linker-dlfcn.md), [ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)) |
| POSIX math and fenv (`<math.h>`, `<fenv.h>`) | `include/posix/{math,fenv}.h`, `lib/posix/posix_{softfp,fenv,math,fpfmt,strtod}*.c` | Self-contained RV64IMAC IEEE-754 binary32/binary64 soft-float runtime, per-thread `<fenv.h>` rounding/exceptions, `<math.h>`, `strtod`/`strtof`/`strtold`, and pure-integer `%f`/`%e`/`%g`/`%a` formatting ([ADR-0190](../adr/0190-posix-math-fenv-and-ieee754-softfp.md)) |
| POSIX realtime signals, `SIGEV_THREAD`, robust mutexes, and shell libc | `servers/pm/pm_{signal,coordinator_signal,coordinator_timer}.c`, `lib/posix/posix_{signal,time,mq,pthread*,system}.c` | Realtime signals `SIGRTMIN..SIGRTMAX` with PM FIFO `sigqueue`/`sigtimedwait`/`SA_SIGINFO`, `sigpending`/`sigwait`, `SIGEV_THREAD` timers and message queues, in-process/cross-process `PTHREAD_MUTEX_ROBUST`, and `system()`/`popen()`/`pclose()` ([ADR-0191](../adr/0191-posix-realtime-signals-sigev-thread-robust-mutex-and-shell-libc.md)) |
| POSIX asynchronous I/O (`<aio.h>`) | `include/posix/aio.h`, `lib/posix/posix_aio_{core.h,core.c}`, `lib/posix/posix_aio.c` | Bounded 2-worker cooperative-pthread `<aio.h>` engine (`aio_read`/`aio_write`/`aio_fsync`/`aio_error`/`aio_return`/`aio_cancel`/`aio_suspend`/`lio_listio`) with `SI_ASYNCIO`, `SIGEV_THREAD`, `O_APPEND`, and `_Fork`/`fork` reset ([ADR-0192](../adr/0192-posix-asynchronous-io.md)) |
| DS server | User | Dynamic service name, typed key-value/endpoint publication, and async change notifications ([ADR-0148](../adr/0148-data-store-service-registry.md)) |
| Scheduler server | User | Scheduling policy (`START`/`STOP`/`SET_NICE`/`QUERY`, `NO_QUANTUM` decay/renewal, periodic priority balancing) decoupled from the kernel scheduler mechanism ([ADR-0149](../adr/0149-user-space-scheduler-policy.md)) |
| RS server | User | Service lifecycle (`UP`/`READY`/`HEARTBEAT`/`CRASH_REPORT`/`DOWN`/`QUERY`/`SUBSCRIBE`), crash-loop bounds, `PRESERVE`/`DISCARD` state recovery, live 5-service core reincarnation (`BLK`/`TTY`/`MFS`/`NET`/`SCHED`), and async dependency notifications with zero kernel operations by default ([ADR-0150](../adr/0150-reincarnation-server-lifecycle-and-recovery.md)), plus optional `IRQ_POLICY` and `DEVICE_POLICY` authority in full-OS profiles to delegate revocable per-endpoint MMIO, DMA, and IRQ capabilities to dynamically spawned `APPLICATION` drivers such as `/sbin/virtio-rngd` ([ADR-0179](../adr/0179-dynamic-irq-routing-and-shared-interrupts.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)) |
| BLK server | User | Pure user-space block service (`servers/blk/` + `lib/virtio/virtio_blk.c`) with `O(1)` LRU write-back cache, exact-direction grant I/O, FUA/FLUSH barriers, DS publication, live `RS` reincarnation, and VirtIO-MMIO v2 transport over `DEVICE_CONTROL` syscall 28 ([ADR-0151](../adr/0151-virtio-block-layer-and-user-block-service.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)), supporting both `MFS` durable storage and `VM -> BLK` FUA demand-paged swap ([ADR-0247](../adr/0247-elastic-virtual-memory-swap-clock-reclaim-and-oom.md)); file-backed loopback devices (`/dev/loop0..3`) and `MCRYPT1` ChaCha20-Poly1305 AEAD encrypted volumes (`/dev/mapper/*`) are layered in `VFS` ([ADR-0250](../adr/0250-loopback-block-devices-and-authenticated-encrypted-volumes.md)) |
| MFS server | User | Persistent files and directories, inode references, POSIX metadata and link operations, journal recovery over BLK grants, transparent `BLK` rotation recovery via `DS`/`RS`, and `REOPEN`/`REPIN_SWAP` resynchronization across live `MFS` reincarnation ([ADR-0152](../adr/0152-persistent-minix-filesystem-and-durable-recovery.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)) |
| NET server | User | Isolated dual-stack TCP/IPv4/IPv6/RAW network service (`servers/net/` + `lib/virtio/virtio_net.c`) over pure user-space VirtIO-Net MMIO v2 (`DEVICE_CONTROL` syscall 28 + `IRQ_CONTROL` PLIC IRQ notifications), implementing Ethernet, ARP (dynamic + static permanent), DHCPv4, NDP, ICMPv4/v6, UDPv4/v6, 11-state TCPv4/v6, `SOCK_RAW`, dynamic L3 LPM routing, live interface control (`up`/`down`/IPv4/MTU), stateful dual-stack packet filter and conntrack (`/proc/net/{fw,conntrack,ctl}`), native WireGuard L3 encrypted VPN tunnel (`wg0`, `Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s`, TAI64N + RFC 6479 2048-bit anti-replay, Cryptokey Routing, `/proc/net/wg`, `/bin/wg`), network namespaces (`CLONE_NEWNET`, `netns 0..3`), `veth` virtual Ethernet pairs, L3 IPv4 forwarding, stateful SNAT/masquerading & DNAT port forwarding (`/proc/net/{netns,nat}`, `/bin/ip`), and acyclic `App -> VFS -> NET` grant-checked delegation with `NET -> VFS` readiness notifications and RFC 1035 UDP DNS A/AAAA resolution ([ADR-0206](../adr/0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md), [ADR-0242](../adr/0242-net-stateful-firewall-dynamic-routing-and-ctl.md), [ADR-0246](../adr/0246-wireguard-l3-vpn-tunnel-and-wg-utility.md), [ADR-0251](../adr/0251-network-namespaces-veth-and-stateful-nat.md), [ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)) |

The kernel represents processes, schedulable threads, endpoints, and harts as
distinct objects. PM represents semantic process relationships. VM represents
address-space policy. v0.1 enforces one thread per process and one hart, while
the full-OS SMP profile runs 4 harts with rank-ordered fine-grained kernel locks
and 1:1 preemptive kernel-scheduled threads ([ADR-0204](../adr/0204-multi-hart-smp-microkernel-foundation.md),
[ADR-0205](../adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md),
[ADR-0249](../adr/0249-fine-grained-smp-locks-and-cpu-affinity.md)). See
[ADR-0011](../adr/0011-process-thread-and-hart-model.md). The implemented
identity substrate uses fixed-capacity process, thread, and hart tables with
typed slot/generation handles, deterministic reuse, stale-reference rejection,
and quarantine before a generation can wrap or become an endpoint-reserved
value.

## Boot sequence

### Phase 1: firmware and platform entry

OpenSBI enters supervisor mode with the boot hart ID and FDT address.
The kernel establishes its boot stack, clears BSS, initializes the object
registry, registers the boot hart, installs primary/emergency trap stacks
and the direct-mode vector, then begins serial output.

### Phase 2: kernel bootstrap

Position-independent early assembly in `arch/riscv64/boot.S` builds a temporary
Sv39 root table mapping the kernel image at `0xffffffff80000000` (from whatever
2 MiB-aligned physical base OpenSBI/U-Boot loaded it at) and jumps to the
higher half before invoking C bootstrap ([ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)).
The kernel validates the complete FDT memory/reservation map, excludes
firmware, the zero page (`[0, 4096)`), and the physical kernel image
(`[kernel_phys_start, kernel_phys_end)`), and reclaims the consumed FDT blob. A bitmap allocator and typed ledger own every managed frame.
[Bootstrap allocation](bootstrap-allocation.md) uses retained search progress;
[kernel mapping](kernel-mapping-topology.md) selects the largest legal Sv39
leaf while preserving exact supervisor RX, R and RW/NX domains at
`0xffffffff80000000`, builds the `192 GiB` linear direct physmap at
`0xffffffc000000000` (excluding the kernel physical image to prevent W^X
aliases), and leaves the entire lower canonical half (`kernel_root->entries[0..255] == 0`,
`256 GiB`) exclusively for user virtual space.
Only the required UART, PLIC, and VirtIO-MMIO device pages are mapped.

Selected memory/object/scheduler/PM-control operations retain operation-local checks;
complete diagnostics remain at their explicit owning boundaries. The exact
contracts are [frame ownership](selected-frame-ownership.md),
[address spaces](selected-user-address-space.md),
[release/handoff](selected-release-and-wired-handoff.md),
[objects/harts](selected-object-and-hart-validation.md) and
[common return](common-scheduler-return.md), and
[kernel PM control](selected-kernel-pm-control.md).

Every trap frame carries its registered hart. Outside dispatch `sscratch`
names that hart's stack anchor; during dispatch it is the nested-trap sentinel
and kernel `tp` identifies the same hart. Nested faults use the emergency
stack. OpenSBI timer state is embedded in the hart, not standalone globals.

### Phase 3: process, IPC, and static image preparation

Before mutation, the kernel validates the pointer-free manifest, profiles,
resource bounds, generated checked images and lowest-ID topological order.
It prepares every static process/root/image/stack/thread/context/endpoint
before VM handoff. Only the launcher starts active and runnable; other
endpoints remain reserved, profiles uninstalled and threads held.

The RAMFS boot manifest contains launcher, VM, PM, TTY, RAMFS and VFS (6 active
entries). The [persistent root manifest](../adr/0153-vfs-mfs-root-filesystem.md)
selects BLK and MFS in place of RAMFS (7 active entries), and the unified
full-OS manifest runs 11 active entries within the 12-entry bootstrap ABI
(`MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12`, [ADR-0223](../adr/0223-unified-11-service-resilient-control-plane.md)).
Readiness uses exact endpoint generations and one-shot reply tokens; see
[ADR-0043](../adr/0043-static-bootstrap-launcher.md).

### Phase 4: VM handoff

VM independently validates its fixed pointer-free boot database before
requesting the one-way ownership commit. The kernel completely preflights
the summary, roots, allocator and typed ownership while mutation is quiesced,
then commits the planned wired owners without partial publication.
VM readiness is accepted only after `HANDED_OFF`.

Static user mappings retain exact process-generation `VM_WIRED` ownership.
Only VM owns subsequent frame policy; privileged mechanisms remain checked
kernel mirrors. The sole device exception is the exact TTY UART leaf.
The separate token-bound executable-loading protocol owns VM's temporary
scratch mapping; handoff does not reopen generic bootstrap mutation or
execution-context preparation. VM-originated faults are fatal.

See [ADR-0045](../adr/0045-static-vm-bootstrap-and-handoff.md),
[the wired read boundary](../adr/0040-post-handoff-wired-address-space-resolution.md)
and [ADR-0050](../adr/0050-post-handoff-elf-spawn.md).

### Phase 5: core user services

The launcher releases PM and TTY, then the filesystem dependencies, then
VFS. Release publishes
the exact profile, endpoint, guest-owned deadline and runnable state together.
Ready acknowledgment is generation- and token-bound. Malformed, foreign,
early, duplicate, missing or expired readiness is fatal, not recoverable
through a skipped dependency or alternative profile.

TTY release follows console begin and VM's exact UART mapping; readiness
follows console commit. One unextended deadline covers that whole sequence.
RAMFS validates its seed before readiness. In the persistent root image BLK
and MFS start in that order, and VFS mounts the preformatted disk before
readiness. VFS binds the synthetic console in both topologies. After the
final acknowledgment the launcher is held,
its controller binding is cleared and bootstrap authority is irreversibly
sealed. The retained launcher endpoint/profile do not restore authority.

PM consumes the kernel-origin `BOOTSTRAP_SEALED` event before application
lifecycle work. Static services remain outside the application PID/parent/
zombie tree. [The coordinator](pm-spawn-coordinator.md),
[application runtime](application-runtime.md) and
[ELF-spawn integration](elf-spawn-integration.md) define the ordinary
post-seal spawn, rollback, exit and wait path.

### Phase 6: first user environment

v0.1 (`Node Q`) is implemented under [ADR-0079](../adr/0079-production-init-shell-and-basic-commands.md),
[ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), and its
[shell contract](init-shell.md): PM creates parentless `/sbin/init` (PID 1)
through ordinary spawn, VFS supplies console descriptors 0/1/2, and init
persists as the application reaper while restarting one foreground `/bin/sh`.
The shell uses bounded simple-command parsing and direct spawn/wait, not fork.
Separate `echo`, `cat`, `ls`, and `ps` applications do not gain bootstrap
authority; `ps` observes PM-owned applications only.

## Runtime interactions

### IPC

Synchronous fixed-size IPC is the control plane. The kernel validates endpoint
generations, sender privilege profiles, receiver selection, reply tokens, and
blocking thread transitions. A call receives a kernel-generated one-shot reply
token so a future multithreaded process can have several concurrent calls
without reply ambiguity. Pointers inside a message have no cross-process
meaning.

One RISC-V `ecall` namespace exposes synchronous IPC operations 1 through 6,
grant create/revoke/copy-from/copy-to/validate as operations 7 through 10 and
15, nonblocking rendezvous send (`SENDNB`) as operation 21 (`WOULD_BLOCK` when
no matching receiver is blocked), bounded kernel asynchronous batch IPC
(`SENDA`: `SUBMIT`/`CANCEL`/`STATUS`/`CANCEL_DEST`, [ADR-0180](../adr/0180-asynchronous-and-nonblocking-microkernel-ipc.md))
as operation 22, receiver-owned blacklist/whitelist IPC filters with
one-shot receive alarms (`IPC_FILTER`: `ADD_BLACKLIST`/`ADD_WHITELIST`/`CLEAR`/
`STATUS`/`SET_ALARM`, [ADR-0181](../adr/0181-receiver-owned-ipc-filters-and-timed-receive.md))
as operation 23, and extended grants (`GRANT_EXT`: `CREATE`/`REVOKE`/`INSPECT`/
`VSAFECOPY`/`VALIDATE`, supporting bounded indirect delegation up to depth 5,
privileged `MAGIC` and wildcard `ANY` grants, persistent `CPF_TRY` remote-fault
markers, and ordered partial-progress `VSAFECOPY` batches,
[ADR-0182](../adr/0182-delegated-wildcard-fault-marked-and-vectored-grants.md))
as operation 24. Privileged service/mechanism control operations occupy 11-14
(`BOOTSTRAP_CONTROL`, `VM_HANDOFF`, `PM_CONTROL`, `TTY_CONTROL`), 16 and 18-20
(`SCHED_CONTROL`, `VM_FILE`, `VM_DYNAMIC`, `IRQ_CONTROL`), 25
(`THREAD_CONTROL` for 1:1 threads, futexes, and CPU affinity), 27 (read-only
`PLATFORM_CONTROL` `QUERY_INFO` FDT metadata snapshot), and 28
(`DEVICE_CONTROL` for least-privilege user-space MMIO mapping, DMA pinning,
`RS` hardware policy delegation, and monotonic clock; legacy driver syscalls 17
`BLK_CONTROL` and 26 `NET_CONTROL` are retired under
[ADR-0265](../adr/0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md)).
`RECEIVE` and `REPLY_RECEIVE` honor MINIX 3 delivery
precedence: notifications first, queued synchronous senders second, queued
asynchronous messages third (FIFO), and blocking wait last, skipping
receiver-filtered messages without dropping or reordering them while keeping
token-bound `REPLY` delivery unfiltered. Existing IPC
register layouts and results remain unchanged. Grant create returns one
nonnegative opaque token in `a0`; every failure is one stable negative result.
The kernel ABI remains independent from user-language startup and wrapper
policy.

### User-service runtime

[ADR-0042](../adr/0042-freestanding-user-service-runtime.md)
defines the implemented first freestanding user-side layer.

An initial service is a fixed-address, non-PIE ELF64 RISC-V executable whose
entry is `_start` at `0x40000000`. Page-separated load segments are RX, R, and
RW/NX. The external image owner copies file-backed bytes, zeroes every
remaining segment byte, maps a separate zero-filled stack ending at
`0x80000000`, performs instruction-fetch synchronization, and prepares the
thread context. The runtime does not relocate itself or clear BSS.

`_start` sets `gp` and `tp` to zero, preserves the supplied aligned stack, and
calls `void micros_service_main(void)`. It provides no arguments,
environment, constructors, TLS, heap, libc, or process-exit path. An
accidental return executes a labeled user breakpoint and cannot fall through
into arbitrary image bytes.

One raw RV64 function consumes `a0` through `a7`, executes `ecall`, and returns
the signed `a0` result. Stateless C wrappers expose operations 1 through 10
plus non-copying grant validation operation 15, return stable results directly
without `errno`, and publish a created grant token only after success. The only
compiler support is `memcpy` and `memset`.

Launcher release, manifest privileges, readiness, VM handoff, service
initialization, and recovery remain above this boundary. The runtime itself
owns no lifecycle or protocol authority.

### Static bootstrap launcher

The phase-3/5 sequence above is the bootstrap lifecycle.
[ADR-0043](../adr/0043-static-bootstrap-launcher.md) owns the exact manifest,
operation-11 and readiness formats. Configuration records are startup data,
not authority: the kernel resolves every image/profile and never derives
privileges from names, payload pointers or source order.

### Bulk data

Direct memory grants are the initial data plane. A grant identifies a bounded
region, an authorized endpoint, and read/write permissions. Grants are
non-transitive: a grantee cannot forward the grant to another service. VFS
therefore uses resident page-sized bounce buffers for application-to-filesystem
and application-to-TTY transfers. The kernel performs checked copies; user
services never map arbitrary memory from another process.

TTY uses short `SUBMIT_READ`, `SUBMIT_WRITE`, `CANCEL`, and `COLLECT` calls
rather than retaining VFS's only thread for a canonical read. Completion is a
coalesced TTY-to-VFS notification. Each direction owns one pending request
or completion; nonzero IDs need only be unique among those live slots.
Applications never call TTY directly.

Write acceptance may retain an uncopied grant remnant. Completion means all
source bytes are resident in the shared physical-output FIFO, not physically
drained. VFS keeps its bounce page and grant until collection or cancellation;
cancellation preserves already queued bytes. The
[TTY output/lifetime contract](tty-output-and-request-lifetimes.md) owns
refill, echo ordering, one-byte transmission and exact failure boundaries.

The grantor alone creates or revokes its direct grants (operations 7-10, 15).
The exact grantee invokes copy-from or copy-to with both the grantor endpoint
and opaque token; no user grant-table registration exists. Extended grants
(`GRANT_EXT`, operation 24, [ADR-0182](../adr/0182-delegated-wildcard-fault-marked-and-vectored-grants.md))
additionally provide owner-scoped `INSPECT`, bounded indirect delegation,
privileged `MAGIC`/`ANY` grants, `CPF_TRY` fault marking, and `VSAFECOPY` batches.

### Process creation

PM coordinates process creation. It first reserves one PM record and
never-reused PID, then one hidden kernel process object. The reserved kernel
process has no root, thread, endpoint, profile, or runnable state. VFS then
copies the canonical request, resolves and buffers the executable, and exposes
its resident executable and request snapshots to VM through separate read-only
direct grants. VM validates the bounded static ELF, creates the initial
argv/env/auxv stack, maps one selected destination frame at a time into a
VM-only scratch window, initializes it, removes the scratch alias, and asks
the kernel to atomically build and freeze the exact private child mappings.
The returned load token binds the mapping generation, entry point, and stack
pointer. VM cannot publish or run the child.

PM is the sole caller of the kernel preparation transition. It presents the
reservation and load-complete token. In one hidden transition, the kernel
creates the first thread and reserved endpoint, installs only the immutable
`APPLICATION` profile, performs the required local `fence.i`, initializes the
token-bound context, and seals the validated mapping generation. VM mapping
changes are then rejected. After PM and VFS commit their hidden state, PM
invokes final activation, which revalidates that generation before making the
endpoint visible and the thread runnable. VM commits the activated mapping
into its persistent process table and VFS releases its image transaction
before PM reports success. Activation consumes the singleton hidden-process
reservation, so the running child does not block a later sequential spawn.
Every earlier failure releases opaque resources in reverse order. This
directed transaction avoids the PM/VFS/VM cycles found in MINIX.

PM separately owns exit and wait semantics. Accepted exit first makes the
thread permanently non-runnable and binds one exit transaction. PM then moves
the record to `EXITING`, clears its wait state, and reparents every live,
exiting, or zombie child to init before VFS cleanup. A PM-only detach
transition atomically closes endpoint, IPC, grants, profile,
scheduler/context, and thread state and leaves one exact VM-release-pending
process. VM presents the same transaction to release mappings, root, and
frames before PM releases the empty process. Only afterward does the PM
record become a zombie. PM first offers that exact newly exited child to its
original parent's matching wait, then reevaluates init's complete current
child set. Wait scans choose the first eligible physical PM slot, not minimum
PID. When init is also the original parent, the direct matching offer wins
and no second result is staged. At most two distinct parents receive one
independently accepted/restored status each.
[PM wait ordering](pm-wait-ordering.md) owns the exact policy.

Dynamic applications use a separate startup ABI from static services. Their
single initial stack page contains `argc`, `argv`, `envp`, and a bounded auxv
carrying kernel- and service-derived PM endpoint, VFS endpoint, PID, page
size, and VM endpoint values. The aligned initial frame may occupy at most the
upper 2,048 bytes, preserving at least 2,048 bytes below initial `sp` for the
downward-growing runtime stack. A normal `micros_application_main` return
becomes a PM `EXIT` call. Applications receive no bootstrap
service-configuration mapping and retain authority only to PM, VFS, and VM.
Under [ADR-0155](../adr/0155-dynamic-vm-regions-and-user-page-faults.md) and
[ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md),
applications request anonymous and file-backed `mmap`/`munmap`/`mprotect`
regions from VM across `[0x00200000, 0x3fffe00000)` (`256 GiB` low canonical
half, excluding the static image `[0x40000000, 0x40200000)` and static stack
`[0x7fe00000, 0x80000000)` holes); U-mode Sv39 page faults are forwarded asynchronously
to VM, which either maps/restores pages and resumes execution or kills the
offending process through PM (`MICROS_PM_EXIT_FAULT`) without panicking the
kernel. Static service faults remain fatal. Under
[ADR-0186](../adr/0186-complete-posix-shell-and-31-page-application-images.md)
and [ADR-0207](../adr/0207-lifted-elf-spawn-limits-and-unified-os-image.md),
static application images scale up to 127 pages (`0x40000000..0x4007f000`, 508
KiB within the single static Sv39 L0 leaf table with a 512 KiB executable file
cap and `MICROS_VM_FILE_ADDRESS = 0x401ff000`), and the POSIX CRT
(`lib/posix/posix_crt.c`) pivots `main()` onto a 32 KiB demand-paged dynamic
stack with a `PROT_NONE` guard page and static-stack `fork()` trampoline.

The v0.1 application thread is fixed to hart 0, a 1,000,000-counter-tick
quantum, preemptible scheduling, and default priority 12 within the bounded
application priority band `[9..15]` (with POSIX `nice` in `[-20, 19]` mapped
monotonically across `[9..15]`). Static services remain at priority 8, so
neither activation nor any `nice < 0` application can preempt PM before
mandatory post-activation commits or starve core OS services, while any ready
service can preempt application work.

The complete bounded transaction, wire formats, ELF subset, stack ABI,
rollback, and normal-exit ordering are fixed by
[ADR-0050](../adr/0050-post-handoff-elf-spawn.md).

### File I/O

Applications call VFS. VFS owns descriptors and routes requests to the
configured root filesystem, RAMFS or MFS.
Backend transfers use two checked grant hops through resident VFS storage.
A VFS-owned synthetic console
object routes descriptors 0, 1, and 2 to TTY without adding RAMFS device nodes
or dynamic driver discovery. RAMFS does not communicate with block drivers in
the shell MVP.

PTYs are VFS-owned stream objects. The PTY manager and slave exchange data
through bounded VFS queues and direct application grants. A pending call
retains its exact endpoint and reply token without occupying the console's
asynchronous request slot.
PM authorizes a session leader to attach a PTY slave. VFS owns the live pair
binding and resolves `/dev/tty` through the calling session. On detach it
notifies PM to collect the former session and group for hangup delivery. PTY
input signals retain their foreground target across a group change. See
[ADR-0169](../adr/0169-pty-controlling-sessions.md) and
[ADR-0170](../adr/0170-pty-input-signal-delivery.md).

RAMFS owns one volatile rooted namespace, generation-safe node identities,
regular-file data, namespace links, and backend references. Its initial state
comes from a validated pointer-free seed blob but becomes writable in a fixed
BSS arena before readiness. Open and close are represented by referenced
lookup/create results and counted putnode release. Reads are short at EOF,
sparse holes read as zero, writes commit one complete page-bounded request,
and directory enumeration returns complete fixed backend records plus a
continuation cursor. VFS later translates those records and owns every
application-visible file position and descriptor.

[ADR-0156](../adr/0156-vfs-posix-descriptors-and-pipes.md) adds shared-offset
duplication and seek, per-descriptor close-on-exec flags, and metadata queries
for both roots. Anonymous pipes are VFS-owned stream objects: the two ends are
shared open files, bytes stay in a resident ring, and only the application-to-VFS
grant is needed. A deferred pipe request retains its one-shot reply token until
data, space, or final end closure makes it ready.

[ADR-0159](../adr/0159-vfs-namespace-mutations-and-named-fifos.md) extends VFS,
RAMFS, and MFS with namespace mutations (`unlink`, `rmdir`, `rename`, `link`,
`mkfifo`), truncation (`truncate`, `ftruncate`, `O_TRUNC`), persistent file
status flags (`O_APPEND`, `O_NONBLOCK`, `fcntl(F_SETFL)`), `fsync`, unlink-while-open
lifetime, and named FIFOs with blocking open rendezvous and nonblocking stream I/O.

[ADR-0157](../adr/0157-transactional-exec-image-replacement.md) adds
transactional `exec` image replacement (`MICROS_PM_MESSAGE_EXEC`). PM stages the
new executable image and Sv39 page tables into a hidden staging slot before any
mutation touches the caller, rolling back cleanly on error. Once frozen, PM,
VFS, VM, and the kernel commit non-failingly: closing `FD_CLOEXEC` descriptors
(waking blocked pipe peers), tearing down old file/dynamic/static mappings,
rebinding the staged frames to the caller with a fresh slot-encoded load token,
revoking old grants, and resetting the caller's sole thread to the new entry
point without replying to the old `exec` call.

[ADR-0158](../adr/0158-copy-on-write-fork-and-shared-vm-frames.md) adds
transactional copy-on-write `fork` (`MICROS_PM_MESSAGE_FORK`). PM reserves a
child slot, VM clones the parent's static image and stack pages via
`MICROS_VM_FORK_CLONE_STATIC`, the kernel prepares the child's execution
context and writes its `pid = 0` reply directly into the child's cloned reply
buffer via `MICROS_PM_CONTROL_PREPARE_FORK`, VFS clones open descriptor
references (sharing open-file offsets and pipe ends while preserving
`FD_CLOEXEC`), and VM clones dynamic regions by sharing resident and hidden
pages copy-on-write under kernel-refcounted `MICROS_FRAME_OWNER_VM_SHARED`
frames (always mapped non-writable in Sv39 and split or promoted in place on
store page faults via `MICROS_VM_DYNAMIC_COW_SPLIT`).

[ADR-0183](../adr/0183-process-tracing-resource-usage-and-core-dumps.md)
(`SOM-26`) completes process tracing, resource-usage accounting, virtual/profile
CPU interval timers, and ELF64 core dumps without adding policy to the kernel.
The kernel maintains per-thread user/system CPU ticks, voluntary/involuntary
context-switch counts, and minor-fault counts, and exposes four PM-exclusive
`PM_CONTROL` (operation 13) commands: `RUSAGE_READ` (19), `TRACE_REGS` (20,
canonicalizing `sstatus` and checking `sepc`), `TRACE_MEM` (21, checked Sv39
copy excluding TTY device pages and rejecting RO/COW writes, issuing `fence.i`
on executable writes), and `TRACE_RESUME` (22, resuming `PM_CLAIMED`
fault-stopped threads). PM owns tracer/tracee relationships (`PTRACE_TRACEME`,
`ATTACH`, `DETACH`, `CONT`, `KILL`, `PEEKDATA`, `POKEDATA`, `GETREGS`,
`SETREGS`), `exec` and `ebreak` `SIGTRAP` stops, tracer-exit auto-detach
cleanup, cumulative `getrusage`/`times`/`wait4` accounting, `getrlimit`/
`setrlimit`, `ITIMER_VIRTUAL`/`ITIMER_PROF`, and RISC-V64 ELF64 `ET_CORE`
generation (`PT_NOTE` `NT_PRSTATUS` + `PT_LOAD` stack snapshot) persisted via
VFS `MICROS_VFS_CONTROL_WRITE_CORE` (16) with `O_NOFOLLOW`, regular-file,
non-dumpable credential, and `0600 & ~umask` enforcement.

[ADR-0184](../adr/0184-production-shutdown-and-reboot-policy.md) (`SOM-27`)
adds production shutdown and reboot authority without moving policy into the
kernel. Root (`euid == 0`) callers invoke `reboot()` (`<sys/reboot.h>`) via
`MICROS_PM_MESSAGE_SHUTDOWN` (`0x0001001f`). PM rejects non-root callers with
`EPERM` and duplicate requests or concurrent `spawn`/`fork` with `EBUSY`, fans
out `SIGTERM` with a bounded hardware-timer grace period (escalating stubborn
processes to `SIGKILL`), invokes `MICROS_VFS_CONTROL_QUIESCE` (17) to drain
TTY, lock VFS read-only (`EROFS`), and cleanly unmount MFS (`MICROS_MFS_STATE_CLEAN`
+ `BLK_FLUSH`), and finishes through PM-exclusive post-seal
`MICROS_PM_CONTROL_SHUTDOWN` (23), which disables timer/PLIC interrupts,
flushes UART, and invokes OpenSBI SRST (`SHUTDOWN`, `COLD_REBOOT`, or masked
`HALT`). RS independently supports admin-authorized `MICROS_RS_MESSAGE_SHUTDOWN`
(`0x0008000a`) to stop managed services in reverse dependency order and
suppress restarts.

[ADR-0185](../adr/0185-load-accounting-and-system-inspection.md) (`SOM-21`,
`SOM-22`) completes runnable-load accounting and system-wide process/service
inspection. The kernel maintains an O(1) `ready_count` per hart and samples a
64-slot circular load-history ring (`struct micros_load_info`) with Q16.16
integer 1m/5m/15m load averages on timer ticks, exported post-seal via
`MICROS_SCHED_CONTROL_QUERY_LOAD` (5) and `MICROS_PM_CONTROL_QUERY_LOAD` (24).
`SCHED` publishes live load metrics to `DS` on balance ticks and serves
`MICROS_SCHED_MESSAGE_QUERY_LOAD`; `RS` serves `MICROS_RS_MESSAGE_LIST`
(`0x0008000b`) to enumerate managed services; and `PM` serves
`MICROS_PM_MESSAGE_LOAD_INFO` (`0x00010020`) plus
`MICROS_PM_PROCESS_LIST_FLAG_SYSTEM` over `MICROS_PM_CONTROL_SYSTEM_SNAPSHOT`
(25), merging live kernel/bootstrap services and PM-owned user processes for
`<sys/sysinfo.h>` (`sysinfo()`, `getloadinfo()`), `<stdlib.h>` `getloadavg()`,
`uptime`, and `/bin/ps` (`-e`/`-A`/`-f`/`-l`/`-p`/`-o`).

On MFS, VFS walks individual components and releases each temporary inode
reference as it goes. MFS uses separate grants to BLK and journals each
mutation before acknowledging it. Applications keep the same descriptor and
directory-record formats and do not hold authority over the filesystem or
block endpoints.

The MFS profile can also map one private file page into an active application
from a readable descriptor. VFS sends a short admission request to VM, then
services VM's notification from its receive loop. VM stays available to PM
while VFS reads the page. Separate grants carry the bytes into VM, which
selects the frame and asks the kernel to install a read-only, non-executable
leaf. `UNMAP_FILE` or normal exit releases it. See
[ADR-0154](../adr/0154-asynchronous-file-backed-vm.md) for the retained
identity, page budget, and cleanup rules.

### Interrupts

The boot hart timer uses OpenSBI TIME absolute deadlines. The kernel owns
per-hart timer mechanism state, enables `sie.STIE` independently from global
`sstatus.SIE`, rejects stale pending delivery before counting a tick, and
rearms relative to the current counter. Scheduling and preemption policy are
separate consumers added only after thread and hart objects exist.

Before TTY starts, the kernel owns a polled transmit-only early console. The
launcher begins handoff by asking the kernel to stop ordinary console output
before exact VM authority maps one user R/W, non-executable UART page into the
held TTY root. TTY initializes the UART, commits ownership through authorized
operation 14, and only then reports ready.

The kernel maps no PLIC page into user space. For each supervisor-external
interrupt the unified PLIC dispatcher claims the pending source (`1..31`).
Sources with dynamic routes registered via `IRQ_CONTROL` (operation 20,
[ADR-0179](../adr/0179-dynamic-irq-routing-and-shared-interrupts.md)) are
masked in PLIC, fanned out to all enabled shared owners via source-`NONE`
kernel notifications (`bits 16..47`), and completed (with enable-before-complete
to satisfy RISC-V PLIC semantics) only once all awaiting owners re-enable,
mask, unregister, are revoked by `RS` (`SET_POLICY`), or exit. Unrouted source
10 continues to dispatch directly to exact TTY: the kernel records the source
in service, injects or coalesces one source-`NONE` event to exact TTY, and does
not complete the source until TTY drains one IIR snapshot and invokes exact
`IRQ_COMPLETE(10)` before foreground line processing, grant-backed reads, and
notifications. The kernel checks the selected owner,
device path and in-service state before PLIC completion. A newer condition
may already be claimed while that foreground work proceeds; the ordering
guarantee is per handled claim. The [selected TTY contract](selected-tty-input.md)
defines the raw ring and diagnostic boundaries. A fatal kernel panic disables external delivery and may
seize UART permanently in polled mode.
The claimed report emits a [bounded current-kernel stack trace](panic-stack-trace.md)
before replaying diagnostic history; it never follows user or older trap epochs.

## Architectural invariants

- An endpoint is valid only while both its slot and generation match.
- Every thread belongs to exactly one process.
- v0.1 permits at most one live thread in a process.
- Process and thread slot reuse advances a nonzero generation; stale handles
  never resolve, and exhausted generations quarantine the slot.
- A thread is present in at most one run queue and at most one IPC wait queue.
- A running thread is current on exactly one hart, and an inactive thread is
  current on none.
- The current thread, trap stacks, nested-trap route, and timer mechanism state
  are hart-local, never standalone global execution state.
- IPC payloads never authorize memory access by themselves.
- A reply token is one-shot and resolves to exactly one blocked caller thread.
- Endpoint close atomically removes every exact-generation IPC reference,
  wakes exact foreign dependents with a dead-endpoint result, and leaves
  unrelated `ANY` receivers blocked. A later close may discard its own staged
  dead-endpoint result, but a successfully staged message or notification must
  be drained before close.
- Every cross-address-space copy is bounded by an active grant.
- A direct grant is never forwarded across a second service boundary.
- Executable bytes are followed by a local instruction-fetch synchronization
  before the new thread can run.
- A VM load-complete token is bound to one child mapping generation, and only
  PM may consume it to prepare and activate that spawn transaction.
- A PM spawn reservation names one hidden kernel process generation with no
  root, thread, endpoint, profile, grant, scheduler state, or process-owned
  frame.
- A prepared address space is kernel-sealed; activation revalidates its mapping
  generation, and changes require aborting and repeating load preparation.
- The allocator bitmap answers availability, while the typed frame ledger is
  the authoritative semantic owner for every allocated managed frame.
- Process-bound frame owners carry the exact live process slot and generation;
  stale generations cannot release or reclassify them.
- Every process root is a private `PROCESS_PAGE_TABLE` frame. Its user subtree
  occupies `[0x40000000, 0x80000000)`, while every other root entry exactly
  matches the immutable kernel root.
- Process-root mutation and destruction are rejected while that root is
  active except for the exact token-bound VM scratch leaf; that transition
  runs with SIE clear and performs a local per-page invalidation. ASID-zero
  activation otherwise performs complete local invalidation.
- During `BOOTSTRAP`, every user leaf resolves one distinct exact
  `PROCESS_USER` owner, and every process-owned table or user frame is
  reachable in the matching role.
- Trap entry preserves interrupted SUM in the saved frame but clears live SUM
  before arming the nested sentinel or entering C.
- Every attached thread context uses the exact 264-byte integer ABI shared with
  the trap frame and one pairwise-disjoint slot-derived kernel stack.
- A hart running U-mode names exactly one runnable current thread, selects that
  thread's stack in its stable trap anchor, and activates the matching process
  root before entry.
- U-mode return status fixes SPP/SIE/SUM/MXR/UBE and extension state, requires
  RV64 UXL, canonicalizes the derived SD summary, and revalidates executable
  PC plus writable aligned stack mappings.
- User-managed frames and kernel-reserved frames never overlap.
- Kernel text is RX, read-only data is R, writable kernel state and managed RAM
  are RW/NX, and none of those mappings has the user bit.
- Every reachable bootstrap page-table frame remains allocated, is represented
  by the live allocator bitmap, and has exact `KERNEL_PAGE_TABLE` ownership;
  all three independent counts agree.
- Bootstrap ownership handoff is staged, failure-atomic, and irreversible;
  allocation, release, and plan mutation are rejected after sealing.
- Every user leaf reachable at handoff has an exact `VM_WIRED` target for the
  same process generation; after handoff, read-only address resolution
  requires that exact wired owner.
- The sole post-handoff device exception is the exact TTY UART leaf at
  `0x7fffe000`; it names no managed frame and cannot back an IPC buffer, grant,
  PM output, or managed mapping inventory entry.
- The sole live user `VM_TRANSFERABLE` exception is one exact VM-root scratch
  leaf at `0x7fffe000`, bound to one load token while VM fills the frame.
  Complete root validation recognizes it in VM's attached root whether that
  root is active or temporarily inactive, while ordinary user lookup, IPC,
  grants, PM output, and managed inventory reject it. The immutable
  supervisor direct map remains present but grants no user authority. No
  child mapping contains a transferable frame; frozen and active child leaves
  use exact process-generation `VM_WIRED` ownership.
- Generic execution-context preparation is unavailable after handoff; existing
  prepared threads may return, while new preparation requires the PM-only
  load-complete-token transition.
- Only VM may request user mapping changes after the handoff.
- VM's fault-handling working set is wired, and a VM-originated fault is fatal.
- Only PM publishes process lifecycle state.
- PM PIDs, PM record handles, kernel process handles, thread handles,
  endpoints, service IDs, and spawn tokens are distinct identities.
- PID zero is invalid, init is the sole application reaper, and a consumed PID
  is not reused in v0.1.
- A spawned application is invisible until final endpoint activation, and
  every earlier failure rolls back the exact acquired resources in reverse
  order.
- An exited application releases all kernel, VM, VFS, IPC, and grant resources
  before becoming a PM-only zombie; its PM record remains until one successful
  matching wait.
- PM runtime process creation remains disabled until the exact kernel-origin
  bootstrap-sealed event.
- A spawned process receives exactly one immutable application privilege
  profile before its endpoint becomes visible or its first thread runs.
- Only VFS publishes file-descriptor and namespace state.
- Exact VFS is the sole RAMFS client, and RAMFS accepts exactly one mount.
- A RAMFS node handle resolves only when its slot and nonzero generation
  match one live node.
- Every linked non-root RAMFS node has one live directory parent and one unique
  sibling name; directory link counts equal two plus live child directories.
- RAMFS reference counts never underflow, the root retains its mount pin, and
  directory records do not acquire references.
- Every RAMFS data block has at most one file owner; sparse holes read as zero,
  and a write publishes all requested bytes and metadata or none.
- RAMFS retains no VFS grant after a reply, and every grant direction matches
  the exact path, name, read, write, or getdents data flow.
- Every VFS descriptor belongs to one exact application process record and
  names one live shared open-file description.
- VFS local vnode references and backend references remain separate; final
  local release balances the exact backend count while the root keeps its
  mount pin.
- Absolute application paths start at the process root, relative paths start
  at its working directory, and both remain confined to that root.
- Application file and terminal data cross two separately authorized grant
  hops through resident VFS pages; no application grant becomes backend
  authority.
- A consuming console read begins only after VFS validates the complete
  application destination grant and mapping.
- Application directory records contain no RAMFS node handle or pointer.
- Init receives descriptors 0, 1, and 2 from one VFS-owned synthetic console
  object, and children receive them only through explicit descriptor actions.
- Console begin, exact VM mapping, TTY release, console commit, and TTY
  readiness occur in that order once.
- One absolute manifest-bounded TTY deadline covers that complete sequence and
  is not restarted at release.
- PLIC source 10 has one exact TTY endpoint-generation owner, and a claim is
  completed exactly once after that owner's low-level device callback and
  before its foreground input/completion work.
- Direct application access to TTY, UART, PLIC, or IRQ completion is
  impossible under the immutable profiles.
- Bootstrap-only privileges become unavailable after their transition point.
- The immutable bootstrap manifest is versioned, pointer-free, stores at most
  12 entries (`MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12`,
  [ADR-0223](../adr/0223-unified-11-service-resilient-control-plane.md)),
  and is completely validated before manifest-directed service mutation; the
  RAMFS, MFS/NET, and unified full-OS boot manifests have 6, 7, and 11
  active entries, respectively.
- Service IDs, process slots, thread handles, image IDs, profile IDs, and
  endpoint generations remain distinct identities.
- Every static service image, stack, and execution context exists before the
  VM ownership handoff.
- A non-launcher endpoint remains reserved and hidden until exact profile
  installation, endpoint activation, starting state, deadline, and exact
  scheduler admission commit together.
- At most one static service is starting, and one exact endpoint generation
  may complete one ready transition.
- A service is not released until all development-DAG prerequisites have
  passed their readiness gate.
- VM readiness implies the ownership handoff has committed; TTY readiness
  implies console ownership has committed.
- Bootstrap failure after publication is fatal and never rolls a service back
  to a hidden endpoint.
- Sealed bootstrap state has no controller binding, runnable launcher thread,
  deadline, or operation that can restore authority; the retained launcher
  endpoint is source-only for already staged acknowledgments and rejects every
  new IPC destination.
- The initial user image has one fixed `_start`, no relocation or
  dynamic-loader state, and no allocatable page with both write and execute
  permission.
- The service runtime does not retain syscall authority or results and does
  not initialize service readiness, process lifecycle, heap, TLS, arguments,
  or environment state.

## Source layout

The current responsibility-oriented hierarchy is:

```text
arch/riscv64/       RISC-V entry, traps, context switch, and platform code
kernel/             Architecture-independent privileged mechanisms
include/micros/     Shared microkernel and service ABI headers
include/posix/      Public POSIX.1-2024 / XSI and extension headers (84 files)
lib/posix/          Freestanding POSIX.1-2024 + XSI C library
lib/runtime/        Freestanding user-service runtime (plus lib/{application,blk,spawn,tty,vfs,vm,algorithm}/)
servers/            VM, PM, VFS, RAMFS, TTY, DS, SCHED, RS, BLK, MFS, and NET services
user/               Init, shell, 13 pure-POSIX utility/compiler/daemon suites, and system commands
tests/host/         Native unit, sanitizer, and randomized model tests (111 CTests + Python suites)
tests/qemu/         Kernel, integration, conformance, and full-OS QEMU scenarios
tools/              Build-time image, conformance, documentation, and test utilities
cmake/              Cross-compilation and build helpers
docs/               Architecture, research, conformance matrix, decisions, and plans
```

## Scope boundary for the first shell milestone

The shell MVP includes isolated address spaces, separate process/thread/hart
objects, preemption, generation-aware IPC, one-shot reply rights, privileges,
direct grants, VM, PM, TTY, RAMFS, VFS, executable loading, init, and a shell.

It excludes thread creation, `fork`, signals, persistent filesystems, dynamic
drivers, DS, user-space scheduling policy, RS recovery, networking, SMP, and
NetBSD userland compatibility.

Those exclusions describe v0.1 ordering only. Accepted ADR-0081 makes complete
POSIX compatibility the long-term goal and requires an explicit replacement
point for every deferred MINIX/POSIX mechanism. MINIX source/binary
compatibility and copied source remain permanent non-goals.
