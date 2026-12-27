# Architecture Decision Records

## Status meanings

- **Proposed**: drafted for review; implementation must not depend on it
  irreversibly.
- **Accepted**: reviewed and approved as the current project decision.
- **Rejected**: reviewed but not selected.
- **Superseded**: replaced by a later ADR.

Changing an Accepted decision requires a new ADR that explains the new evidence
and explicitly supersedes the old record. Existing ADR history is not edited
to make the project appear more consistent than it was.

## Initial decision set

| ADR | Title | Status |
| --- | --- | --- |
| [0001](0001-target-platform.md) | Target platform | Accepted |
| [0002](0002-language-and-toolchain.md) | Language and toolchain | Accepted |
| [0003](0003-kernel-responsibility-boundary.md) | Kernel responsibility boundary | Accepted |
| [0004](0004-ipc-and-endpoint-abi.md) | IPC and endpoint ABI | Accepted |
| [0005](0005-direct-memory-grants.md) | Direct memory grants | Accepted |
| [0006](0006-vm-bootstrap-and-handoff.md) | VM bootstrap and handoff | Accepted |
| [0007](0007-static-launcher-before-rs.md) | Static launcher before recovery services | Accepted |
| [0008](0008-ramfs-first-filesystem.md) | RAMFS-first filesystem | Accepted |
| [0009](0009-spawn-before-fork.md) | Spawn before fork | Accepted |
| [0010](0010-testing-and-observability.md) | Testing and observability | Superseded |
| [0011](0011-process-thread-and-hart-model.md) | Process, thread, and hart model | Accepted |
| [0012](0012-console-and-irq-handoff.md) | Console and IRQ handoff | Accepted |
| [0013](0013-ai-native-test-first-development.md) | AI-native test-first development | Accepted |
| [0014](0014-panic-diagnostics.md) | Panic diagnostics | Accepted |
| [0015](0015-supervisor-trap-entry.md) | Supervisor trap entry | Accepted |
| [0016](0016-supervisor-timer-interrupts.md) | Supervisor timer interrupts | Accepted |
| [0017](0017-bootstrap-physical-frame-allocator.md) | Bootstrap physical frame allocator | Accepted |
| [0018](0018-sv39-kernel-address-space.md) | Sv39 kernel address space | Accepted |
| [0019](0019-kernel-object-identity-and-ownership.md) | Kernel object identity and ownership | Accepted |
| [0020](0020-typed-bootstrap-frame-ownership.md) | Typed bootstrap frame ownership | Accepted |
| [0021](0021-generation-safe-user-address-spaces.md) | Generation-safe user address spaces | Accepted |
| [0022](0022-user-execution-contexts-and-u-mode-entry.md) | User execution contexts and U-mode entry | Accepted |
| [0023](0023-canonical-user-status-summary-bits.md) | Canonical user status summary bits | Accepted |
| [0024](0024-preemptive-round-robin-scheduler.md) | Preemptive round-robin scheduler | Superseded |
| [0025](0025-minix-behavioral-baseline-before-optimization.md) | MINIX behavioral baseline before optimization | Superseded |
| [0026](0026-minix-baseline-kernel-scheduler.md) | MINIX-baseline kernel scheduler | Accepted |
| [0027](0027-return-boundary-timer-rearming.md) | Return-boundary timer rearming | Accepted |
| [0028](0028-squash-merge-task-pull-requests.md) | Squash-merge task pull requests | Accepted |
| [0029](0029-endpoint-and-privilege-substrate.md) | Endpoint and privilege substrate | Accepted |
| [0030](0030-minix-baseline-blocking-ipc.md) | MINIX-baseline blocking IPC | Accepted |
| [0031](0031-tiered-native-validation.md) | Tiered native validation | Accepted |
| [0032](0032-fail-closed-change-aware-validation.md) | Fail-closed change-aware validation | Accepted |
| [0033](0033-reviewed-design-before-implementation.md) | Reviewed design before implementation | Accepted |
| [0034](0034-author-validation-before-review.md) | Author validation before review | Accepted |
| [0035](0035-riscv-ipc-syscall-and-bootstrap-buffers.md) | RISC-V IPC syscall and bootstrap buffers | Accepted |
| [0036](0036-reply-authority-begins-at-request-return.md) | Reply authority begins at request return | Accepted |
| [0037](0037-kernel-origin-ipc-notification-injection.md) | Kernel-origin IPC notification injection | Accepted |
| [0038](0038-kernel-managed-direct-grant-registry.md) | Kernel-managed direct grant registry | Accepted |
| [0039](0039-page-bounded-checked-grant-copy.md) | Page-bounded checked grant copy | Accepted |
| [0040](0040-post-handoff-wired-address-space-resolution.md) | Post-handoff wired address-space resolution | Accepted |
| [0041](0041-unified-risc-v-grant-syscalls.md) | Unified RISC-V grant syscalls | Accepted |
| [0042](0042-freestanding-user-service-runtime.md) | Freestanding user-service runtime | Accepted |
| [0043](0043-static-bootstrap-launcher.md) | Static bootstrap launcher and embedded manifest | Accepted |
| [0044](0044-bootstrap-failure-detail-encoding.md) | Bootstrap failure detail encoding | Accepted |
| [0045](0045-static-vm-bootstrap-and-handoff.md) | Static VM bootstrap and one-way handoff | Accepted |
| [0046](0046-pm-process-lifecycle-and-spawn-metadata.md) | PM process lifecycle and spawn metadata | Accepted |
| [0047](0047-tty-console-handoff-and-serial-protocol.md) | TTY console handoff and serial protocol | Accepted |
| [0048](0048-ramfs-service-and-vfs-filesystem-protocol.md) | RAMFS service and VFS filesystem protocol | Accepted |
| [0049](0049-vfs-service-and-application-io-protocol.md) | VFS service and application I/O protocol | Accepted |
| [0050](0050-post-handoff-elf-spawn.md) | Post-handoff ELF spawn and normal exit | Accepted |
| [0051](0051-responsibility-based-source-modules.md) | Responsibility-based source modules | Accepted |
| [0052](0052-vfs-test-source-decomposition.md) | VFS test source decomposition | Accepted |
| [0053](0053-kernel-address-space-source-decomposition.md) | Kernel address-space source decomposition | Accepted |
| [0054](0054-frame-ownership-source-decomposition.md) | Frame-ownership source decomposition | Accepted |
| [0055](0055-kernel-vm-handoff-source-decomposition.md) | Kernel VM-handoff source decomposition | Accepted |
| [0056](0056-kernel-pm-control-source-decomposition.md) | Kernel PM-control source decomposition | Accepted |
| [0057](0057-vm-service-source-decomposition.md) | VM service source decomposition | Accepted |
| [0058](0058-pm-service-source-decomposition.md) | PM service source decomposition | Accepted |
| [0059](0059-kernel-ipc-source-decomposition.md) | Kernel IPC source decomposition | Accepted |
| [0060](0060-kernel-bootstrap-source-decomposition.md) | Kernel bootstrap source decomposition | Accepted |
| [0061](0061-trap-and-syscall-source-decomposition.md) | Trap and syscall source decomposition | Accepted |
| [0062](0062-kernel-scheduler-source-decomposition.md) | Kernel scheduler source decomposition | Accepted |
| [0063](0063-user-elf-checker-source-decomposition.md) | User ELF checker source decomposition | Accepted |
| [0064](0064-fail-closed-validation-evidence-reuse.md) | Fail-closed validation evidence reuse | Accepted |
| [0065](0065-closed-tool-default-configuration-for-validation.md) | Closed tool default configuration for validation | Accepted |
| [0066](0066-ramfs-source-decomposition.md) | RAMFS source decomposition | Accepted |
| [0067](0067-kernel-endpoint-source-decomposition.md) | Kernel endpoint source decomposition | Accepted |
| [0068](0068-kernel-object-source-decomposition.md) | Kernel object source decomposition | Accepted |
| [0069](0069-grant-data-plane-source-decomposition.md) | Grant data-plane source decomposition | Accepted |
| [0070](0070-tty-function-and-evidence-decomposition.md) | TTY function and evidence decomposition | Accepted |
| [0071](0071-tty-model-validation-reference-dependency.md) | TTY model validation reference dependency | Accepted |
| [0072](0072-qemu-runner-source-decomposition.md) | QEMU runner source decomposition | Accepted |
| [0073](0073-kernel-directory-layout.md) | Kernel directory layout | Accepted |
| [0074](0074-fail-fast-validation-producer-readiness.md) | Fail-fast validation producer readiness | Accepted |
| [0075](0075-cpython-3-15-host-automation-floor.md) | CPython 3.15 host automation floor | Accepted |
| [0076](0076-bounded-complete-frame-ownership-validation.md) | Bounded complete frame-ownership validation | Accepted |
| [0077](0077-bounded-complete-vm-boot-database-validation.md) | Bounded complete VM boot-database validation | Accepted |
| [0078](0078-valid-vm-boot-database-boundary-evidence.md) | Valid VM boot-database boundary evidence | Accepted |
| [0079](0079-production-init-shell-and-basic-commands.md) | Production init, shell, and basic commands | Accepted |
| [0080](0080-minix-structural-and-algorithmic-baseline.md) | MINIX structural and algorithmic baseline | Accepted |
| [0081](0081-complete-posix-compatible-system-goal.md) | Complete POSIX-compatible system goal | Accepted |
| [0082](0082-evidence-authority-transition.md) | Evidence authority transition | Accepted |
| [0083](0083-test-only-operation-count-evidence.md) | Test-only operation-count evidence | Accepted |
| [0084](0084-checked-stack-bound-evidence.md) | Checked stack-bound evidence | Accepted |
| [0085](0085-stack-metadata-artifact-boundary.md) | Stack metadata artifact boundary | Accepted |
| [0086](0086-finite-fatal-stack-context.md) | Finite fatal-stack context | Accepted |
| [0087](0087-phase-bounded-vm-load-temporaries.md) | Phase-bounded VM load temporaries | Accepted |
| [0088](0088-github-actions-validation.md) | GitHub Actions validation | Superseded |
| [0089](0089-parallel-github-actions-validation.md) | Parallel GitHub Actions validation | Superseded |
| [0090](0090-minix-word-based-runtime-memory.md) | MINIX word-based runtime copy and fill | Accepted |
| [0091](0091-packed-evidence-identity-coverage.md) | Packed evidence identity coverage | Accepted |
| [0092](0092-relocated-evidence-payload-bindings.md) | Relocated evidence payload bindings | Accepted |
| [0093](0093-minix-diagnostic-histories.md) | MINIX diagnostic histories | Accepted |
| [0094](0094-retrigger-safe-diagnostic-probe.md) | Retrigger-safe diagnostic probe | Accepted |
| [0095](0095-bounded-uart-and-terminal-panic.md) | Bounded UART and terminal panic | Accepted |
| [0096](0096-bounded-kernel-panic-stack-trace.md) | Bounded kernel panic stack trace | Accepted |
| [0097](0097-panic-trace-link-rejection-precedence.md) | Panic-trace link rejection precedence | Accepted |
| [0098](0098-standalone-frame-validator-evidence-binding.md) | Standalone frame-validator evidence binding | Accepted |
| [0099](0099-panic-trace-execution-scopes.md) | Panic-trace author and current execution scopes | Accepted |
| [0100](0100-minix-bootstrap-allocation.md) | MINIX bootstrap allocation and range validation | Accepted |
| [0101](0101-minix-kernel-mapping-topology.md) | MINIX kernel mapping topology and direct table identity | Accepted |
| [0102](0102-granular-memory-native-source-authority.md) | Granular memory-native source authority | Accepted |
| [0103](0103-selected-frame-ownership-validation.md) | Selected frame-ownership validation | Accepted |
| [0104](0104-precise-complete-validator-token-authority.md) | Precise complete-validator token authority | Accepted |
| [0105](0105-bounded-validation-feedback.md) | Bounded validation feedback | Accepted |
| [0106](0106-granular-selected-ownership-native-source-authority.md) | Granular selected-ownership native source authority | Accepted |
| [0107](0107-selected-user-address-space-validation.md) | Selected user address-space validation | Accepted |
| [0108](0108-qemu-accepted-transcript-reporting.md) | QEMU accepted transcript reporting | Accepted |
| [0109](0109-handoff-preflight-error-ownership.md) | Handoff preflight error ownership | Accepted |
| [0110](0110-kernel-visitor-extension-admission.md) | Kernel visitor extension admission | Accepted |
| [0111](0111-fatal-tty-header-extension.md) | Fatal TTY header extension | Accepted |
| [0112](0112-granular-selected-address-space-native-source-authority.md) | Granular selected address-space native source authority | Accepted |
| [0113](0113-granular-selected-ownership-observation-authority.md) | Granular selected-ownership observation authority | Accepted |
| [0114](0114-selected-release-and-wired-handoff-plans.md) | Selected release and wired-handoff plans | Accepted |
| [0115](0115-selected-count-generation-evidence-scope.md) | Selected-count generation evidence scope | Accepted |
| [0116](0116-handed-off-leaf-fixture-coherence.md) | Handed-off leaf fixture coherence | Accepted |
| [0117](0117-granular-selected-release-handoff-native-source-authority.md) | Granular selected release/handoff native source authority | Accepted |
| [0118](0118-precise-object-and-panic-source-authority.md) | Precise object and panic source authority | Accepted |
| [0119](0119-selected-object-and-hart-validation.md) | Selected object and hart validation | Accepted |
| [0120](0120-obj01-complete-source-authority.md) | Complete OBJ01 source-authority closure | Accepted |
| [0121](0121-bounded-common-scheduler-return.md) | Bounded common scheduler return | Accepted |
| [0122](0122-obj02-evidence-consumer-scope.md) | Complete OBJ02 evidence consumer scope | Accepted |
| [0123](0123-current-contract-validation.md) | Current-contract validation | Accepted |
| [0124](0124-selected-ipc-validation.md) | Selected IPC validation | Accepted |
| [0125](0125-linear-ipc-deadlock.md) | Linear IPC deadlock projection | Accepted |
| [0126](0126-direct-reply-token-binding.md) | Direct reply-token binding | Accepted |
| [0127](0127-head-only-ipc-sender-queues.md) | Head-only IPC sender queues | Accepted |
| [0128](0128-selected-grant-validation.md) | Selected grant validation | Accepted |
| [0129](0129-grant-free-lists-and-targeted-cancellation.md) | Grant free lists and targeted cancellation | Accepted |
| [0130](0130-quiescent-grant-resource-equivalence.md) | Quiescent grant resource equivalence | Accepted |
| [0131](0131-retained-grant-copy-spans.md) | Retained grant copy spans | Accepted |
| [0132](0132-indexed-bootstrap-transitions.md) | Indexed bootstrap transitions | Accepted |
| [0133](0133-selected-bootstrap-command-validation.md) | Selected bootstrap command validation | Accepted |
| [0134](0134-shared-bootstrap-memory-transfers.md) | Shared bootstrap memory transfers | Accepted |
| [0135](0135-selected-vm-validation.md) | Selected VM validation | Accepted |
| [0136](0136-vm-mapping-plan-uniqueness.md) | VM mapping-plan uniqueness | Accepted |
| [0137](0137-retained-vm-load-plan.md) | Retained VM load plan | Accepted |
| [0138](0138-minix-vm-frame-allocation.md) | MINIX VM frame allocation | Accepted |
| [0139](0139-shared-vm-memory-transfers.md) | Shared VM memory transfers | Accepted |
| [0140](0140-page-bounded-vm-snapshot-transport.md) | Page-bounded VM snapshot transport | Accepted |
| [0141](0141-selected-pm-validation-and-indexes.md) | Selected PM validation and indexes | Accepted |
| [0142](0142-pm-wait-and-exit-completion-order.md) | PM wait and exit-completion order | Accepted |
| [0143](0143-selected-kernel-pm-control-validation.md) | Selected kernel PM-control validation | Accepted |
| [0144](0144-shared-pm-memory-transfers.md) | Shared PM memory transfers | Accepted |
| [0145](0145-selected-tty-validation-and-raw-input.md) | Selected TTY validation and raw input | Accepted |
| [0146](0146-tty-output-and-request-lifetimes.md) | TTY output and request lifetimes | Accepted |
| [0147](0147-pragmatic-delivery-and-v0-1-unblocking.md) | Pragmatic delivery, contract-first verification, and v0.1 unblocking | Accepted |
| [0148](0148-data-store-service-registry.md) | Data Store (DS) service registry and subscription protocol | Accepted |
| [0149](0149-user-space-scheduler-policy.md) | User-space scheduler policy server (SCHED) and kernel control ABI | Accepted |
| [0150](0150-reincarnation-server-lifecycle-and-recovery.md) | Reincarnation Server (RS) service lifecycle, heartbeat, and recovery control plane | Accepted |
| [0151](0151-virtio-block-layer-and-user-block-service.md) | VirtIO block layer and user-space block service (BLK) | Accepted |
| [0152](0152-persistent-minix-filesystem-and-durable-recovery.md) | Persistent MINIX-style filesystem server (MFS) and durable recovery boundaries | Accepted |
| [0153](0153-vfs-mfs-root-filesystem.md) | Static MFS root filesystem through VFS | Accepted |
| [0154](0154-asynchronous-file-backed-vm.md) | Asynchronous file-backed VM page | Accepted |
| [0155](0155-dynamic-vm-regions-and-user-page-faults.md) | Dynamic VM regions, user page faults, and demand-zero mappings | Accepted |
| [0156](0156-vfs-posix-descriptors-and-pipes.md) | VFS POSIX descriptors, pipes, seek, and file metadata | Accepted |
| [0157](0157-transactional-exec-image-replacement.md) | Transactional `exec` image replacement and `FD_CLOEXEC` enforcement | Accepted |
| [0158](0158-copy-on-write-fork-and-shared-vm-frames.md) | Copy-on-write `fork` and shared VM frames | Accepted |
| [0159](0159-vfs-namespace-mutations-and-named-fifos.md) | VFS namespace mutations, file status flags, truncation, and named FIFOs | Accepted |
| [0160](0160-posix-signals-and-asynchronous-delivery.md) | POSIX signals and asynchronous delivery | Accepted |
| [0161](0161-process-groups-sessions-and-job-control.md) | Process groups, sessions, controlling terminal, and job control | Accepted |
| [0162](0162-posix-credentials-permissions-and-access-control.md) | POSIX credentials, permissions, and access control | Accepted |
| [0163](0163-posix-clocks-sleeps-and-interval-timers.md) | POSIX clocks, sleeps, interval timers, and process CPU clocks | Accepted |
| [0164](0164-public-posix-headers-and-freestanding-libc.md) | Public POSIX headers and freestanding POSIX libc | Accepted |
| [0165](0165-posix-shell-language-and-job-control.md) | POSIX shell language and interactive job-control shell | Accepted |
| [0166](0166-mandatory-posix-utilities-suite.md) | Mandatory POSIX utilities and text-processing suite | Accepted |
| [0167](0167-posix-locale-regex-glob-databases-and-sysconf.md) | POSIX locale, regular expressions, glob/fnmatch, system databases, and configuration queries | Accepted |
| [0168](0168-posix-termios-noncanonical-modes-and-ptys.md) | POSIX termios, noncanonical VMIN/VTIME modes, terminal ioctl, and pseudo-terminals | Accepted |
| [0169](0169-pty-controlling-sessions.md) | Pseudo-terminal controlling sessions | Accepted |
| [0170](0170-pty-input-signal-delivery.md) | Pseudo-terminal input signal delivery | Accepted |
| [0171](0171-terminal-background-control-sigwinch-and-flow.md) | Terminal background access control, window-change signals, and software flow control | Accepted |
| [0172](0172-posix-symlinks-and-authoritative-getcwd.md) | POSIX symbolic links, O_NOFOLLOW/lstat/readlink, and authoritative getcwd | Accepted |
| [0173](0173-posix-advisory-byte-range-record-locks.md) | POSIX advisory byte-range record locking | Accepted |
| [0174](0174-posix-clofork-and-poll-select.md) | POSIX O_CLOFORK and poll/ppoll/select/pselect I/O multiplexing | Accepted |
| [0175](0175-posix-shared-memory-and-file-backed-mmap.md) | POSIX shared memory, file-backed mmap, msync, and shm_open/shm_unlink | Accepted |
| [0176](0176-posix-semaphores-and-message-queues.md) | POSIX semaphores and message queues | Accepted |
| [0177](0177-posix-threads-and-synchronization.md) | POSIX threads, synchronization, TLS, cancellation, and signals | Accepted |
| [0178](0178-posix-sockets-and-networking.md) | POSIX sockets, Unix domain rights passing, and loopback networking | Accepted |
| [0179](0179-dynamic-irq-routing-and-shared-interrupts.md) | Dynamic IRQ routing and shared interrupt ownership (SOM-03) | Accepted |
| [0180](0180-asynchronous-and-nonblocking-microkernel-ipc.md) | Asynchronous and nonblocking microkernel IPC (SOM-23) | Accepted |
| [0181](0181-receiver-owned-ipc-filters-and-timed-receive.md) | Receiver-owned IPC blacklist/whitelist filters and timed selective receive (SOM-24) | Accepted |
| [0182](0182-delegated-wildcard-fault-marked-and-vectored-grants.md) | Delegated, wildcard, fault-marked, and vectored grants (SOM-25) | Accepted |
| [0183](0183-process-tracing-resource-usage-and-core-dumps.md) | Process tracing, resource usage, and core-dump lifecycle (SOM-26) | Accepted |
| [0184](0184-production-shutdown-and-reboot-policy.md) | Production shutdown and reboot policy (SOM-27) | Accepted |
| [0185](0185-load-accounting-and-system-inspection.md) | Runnable-load accounting, history, and system-wide process/service inspection (SOM-21, SOM-22) | Accepted |
| [0186](0186-complete-posix-shell-and-31-page-application-images.md) | Complete POSIX shell language and 31-page static application images (SOM-18) | Accepted |
| [0187](0187-specialized-posix-utilities-xutils.md) | Specialized POSIX.1-2024 utilities multi-call suite (SOM-19) | Accepted |
| [0188](0188-posix-2024-conformance-matrix-and-workload-gate.md) | Versioned POSIX.1-2024 capability matrix, subprofile baseline, and unchanged workload gate (SOM-28) | Accepted |
| [0189](0189-posix-dynamic-linker-dlfcn.md) | POSIX dynamic linker (`<dlfcn.h>`) over W^X dynamic VM regions | Accepted |
| [0190](0190-posix-math-fenv-and-ieee754-softfp.md) | IEEE-754 soft-float runtime, `<fenv.h>`, `<math.h>`, and float formatting on RV64IMAC | Accepted |
| [0191](0191-posix-realtime-signals-sigev-thread-robust-mutex-and-shell-libc.md) | POSIX realtime signals, synchronous signal waits, `SIGEV_THREAD`, robust mutexes, and shell libc wrappers | Accepted |
| [0192](0192-posix-asynchronous-io.md) | POSIX.1-2024 Asynchronous I/O (`<aio.h>`) | Accepted |
| [0193](0193-posix-minimum-ceilings-and-32-descriptor-vfs-poll.md) | POSIX.1-2024 minimum constant ceilings and 32-descriptor VFS poll | Accepted |
| [0194](0194-posix-calendar-time-stdio-locking-and-thread-safe-functions.md) | POSIX.1-2024 calendar broken-down time, stdio stream locking, and thread-safe functions | Accepted |
| [0195](0195-posix-wchar-wctype-iconv-and-utf8-locale.md) | POSIX.1-2024 wide/multibyte characters, wide character classification, character-set conversion, and C.UTF-8 locale | Accepted |
| [0196](0196-complete-posix-2024-base-utilities-and-full-conformance.md) | Complete POSIX.1-2024 Base utilities and full conformance milestone | Accepted |
| [0197](0197-statvfs-process-priority-and-complete-posix-2024-conformance.md) | Service-backed `statvfs`, process priority, and mandatory Base audit | Accepted |
| [0198](0198-dirfd-at-syscalls-timestamps-and-atomic-flags.md) | Directory-relative `*at()` VFS interfaces, file timestamps, `fchdir`, and atomic flag syscalls | Accepted |
| [0199](0199-nonlocal-jumps-and-word-expansion.md) | Non-local jumps (`<setjmp.h>`) and shell word expansion (`<wordexp.h>`) | Accepted |
| [0200](0200-complete-posix-stdio-scanf-memstreams.md) | Complete POSIX.1-2024 `<stdio.h>` (`*scanf`, memory streams, `freopen`, `tmpfile`, `getdelim`, `asprintf`, `fgetpos`) | Accepted |
| [0201](0201-posix-2024-issue8-headers-utilities-and-complete-conformance.md) | POSIX.1-2024 Issue 8 Base headers, libc utilities, and final mandatory audit | Accepted |
| [0202](0202-posix-2024-service-runtime-issue8-interfaces.md) | POSIX.1-2024 service and runtime Issue 8 Base interfaces | Accepted |
| [0203](0203-posix-2024-libintl-message-utilities-and-complete-conformance.md) | POSIX.1-2024 `<libintl.h>`, Base message utilities, final mandatory surfaces, and complete conformance promotion | Accepted |
| [0204](0204-multi-hart-smp-microkernel-foundation.md) | Multi-hart SMP microkernel foundation (OpenSBI HSM/sIPI/RFENCE, kernel spinlock, remote TLB shootdown, and work-stealing) | Accepted |
| [0205](0205-kernel-scheduled-threads-and-multi-hart-pthreads.md) | True 1:1 preemptive kernel-scheduled threads and multi-hart POSIX pthreads | Accepted |
| [0206](0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md) | VirtIO-Net MMIO, isolated user-space NET TCP/IP server, IPv6, and raw sockets | Accepted |
| [0207](0207-lifted-elf-spawn-limits-and-unified-os-image.md) | Lifted ELF/spawn limits (127 pages, 32 args/envs), 8-service bootstrap, and unified persistent-MFS + NET OS image | Accepted |
| [0208](0208-tty-and-ramfs-hot-path-baseline-closure.md) | TTY and RAMFS hot-path baseline closure (`TTY03`, `RAM01`-`RAM05`) | Accepted |
| [0209](0209-vfs-hot-path-and-endpoint-indexing-closure.md) | VFS hot-path, direct endpoint indexing, and mutation-order closure (`VFS01`-`VFS05`) | Accepted |
| [0210](0210-lifecycle-plan-reuse-and-streaming-elf-loader.md) | Cross-owner lifecycle plan reuse and streaming VM ELF loader (`LIFE01`, `LIFE02`) | Accepted |
| [0211](0211-posix-2024-optional-system-option-groups.md) | POSIX.1-2024 optional system option groups (`CPT`, `TCT`, `SIO`, `ML`, `MLR`, `SPN`) | Accepted |
| [0212](0212-xsi-core-system-interfaces.md) | XSI core system interfaces (SysV IPC, `<ftw.h>`, `<syslog.h>`, `<utmpx.h>`) | Accepted |
| [0213](0213-posix-optional-dev-and-editor-utilities.md) | Optional POSIX development and user-portability utilities (`make`, `vi`, `ex`) | Accepted |
| [0214](0214-unified-full-posix-os-userland.md) | Unified full-POSIX persistent-MFS OS userland (`/bin/sh` and all 95 POSIX utilities via MFS hardlinks) | Accepted |
| [0215](0215-native-riscv64-c17-compiler-and-self-hosting.md) | Native RISC-V64 C17 compiler (`/bin/c17`) and self-hosting runtime (`/lib/crt0.elf`) | Accepted |
| [0216](0216-posix-lex-and-yacc-utilities.md) | Pure-POSIX `lex` and `yacc` utilities (`/bin/lyutils`) and Software Development (`SD`) closure | Accepted |
| [0217](0217-full-xsi-xopen-unix-closure.md) | Complete X/Open System Interfaces (`_XOPEN_UNIX`) closure (`XSI-01`) | Accepted |
| [0218](0218-posix-networking-utilities-suite.md) | Pure-POSIX networking utilities suite (`/bin/nutils`: `ping`, `host`, `nc`, `httpget`) | Accepted |
| [0219](0219-scaled-mfs-v2-block-cache-and-sdk.md) | Scaled journaled MFS v2 (`1024` inodes, double-indirect, LRU block cache), lifted VFS vnode index (`256`), and on-disk `/usr/include` SDK | Accepted |
| [0220](0220-vfs-character-devices-and-procfs.md) | First-class VFS character devices (`/dev/null`, `/dev/zero`, `/dev/full`, `/dev/urandom`) and virtual `/proc` filesystem (`procfs`) | Accepted |
| [0221](0221-binary-toolchain-archives-and-shared-libraries.md) | Pure-POSIX binary/archive utilities (`/bin/tutils`: `ar`, `nm`, `strings`, `strip`), static `.a` linking, and native `c17 -shared` ELF64 `.so` libraries | Accepted |
| [0222](0222-multi-user-authentication-and-account-admin-utilities.md) | Multi-user authentication, `/etc/shadow` separation, and account administration utilities (`/bin/autils`: `login`, `passwd`, `su`, `useradd`, `userdel`, `groupadd`) | Accepted |
| [0223](0223-unified-11-service-resilient-control-plane.md) | Unified 11-service resilient microkernel OS (`DS` + `SCHED` + `RS` integrated into production OS and live `/proc/services`) | Accepted |
| [0224](0224-network-daemons-httpd-and-rlogind.md) | Pure-POSIX multi-client HTTP/1.1 server (`httpd`) and authenticated TCP-to-PTY remote login daemon (`rlogind`) | Accepted |
| [0225](0225-c17-ieee754-floating-point-and-math-exports.md) | Native `/bin/c17` IEEE-754 `float`/`double` code generation and `<math.h>` exports in `/lib/crt0.elf` and `dlopen()` | Accepted |
| [0226](0226-gzip-deflate-and-shell-line-editing.md) | Pure-POSIX RFC 1951/1952 `gzip`/`gunzip`/`zcat` and interactive `/bin/sh` line editing, completion, and history | Accepted |
| [0227](0227-c17-full-sdk-selfhosting-and-c17-features.md) | Full 79-header real `/usr/include` SDK compatibility, C17 designated initializers/compound literals, and `/bin/c17` self-compilation | Accepted |
| [0228](0228-live-rs-self-healing-service-supervision.md) | Live self-healing microkernel service supervision (`PM` <-> `RS` crash-recovery bridge, managed `/proc/services`, and `/sbin/service`) | Accepted |
| [0229](0229-modern-unix-essentials-and-live-memory-telemetry.md) | Modern Unix essentials (`/bin/tar`, `/bin/sha256sum`, `/bin/base64`, `/bin/free`, `/bin/reboot`/`poweroff`/`halt`) and live physical memory telemetry | Accepted |
| [0230](0230-proc-net-and-system-introspection-utilities.md) | Live network procfs (`/proc/net`) and system introspection utilities (`/bin/ifconfig`, `/bin/netstat`, `/bin/top`) | Accepted |
| [0231](0231-chacha20-csprng-and-modern-ssh2-suite.md) | ChaCha20 CSPRNG (`/dev/urandom`) and modern pure-POSIX SSH-2 suite (`/bin/sshutils`: `ssh`, `sshd`, `ssh-keygen`) | Accepted |
| [0232](0232-pure-posix-tls13-x509-and-https.md) | Pure-POSIX TLS 1.3 (RFC 8446), X.509v3 Ed25519 PKI, and HTTPS (`/bin/certgen`, `httpget https://`, `httpd --tls`) | Accepted |
| [0233](0233-pure-posix-sftp-v3-and-scp.md) | Pure-POSIX SFTP v3 (`subsystem sftp`), `/bin/sftp`, and `/bin/scp` | Accepted |
| [0234](0234-system-operations-syslogd-crond-and-crontab.md) | Production system operations daemons (`syslogd`, `crond`, `crontab`), `/var/run/log` `syslog(3)` transport, and `logger` integration | Accepted |
| [0235](0235-vfs-chroot-and-sticky-directory-protections.md) | VFS `chroot(2)` containment, kernel-enforced sticky-directory protections, and `/bin/chroot` | Accepted |
| [0236](0236-mfs-v2-administration-mkfs-and-fsck.md) | Pure-POSIX MFS v2 administration suite (`/bin/mkfs.mfs` and `/bin/fsck.mfs`) | Accepted |
| [0237](0237-shebang-exec-rc-boot-and-graceful-shutdown.md) | `#!` shebang execution, multi-stage `/etc/rc` boot orchestration, and graceful `/bin/shutdown` | Accepted |
| [0238](0238-proc-net-arp-route-dig-and-ntpdate.md) | Live `/proc/net/{arp,route}` telemetry and `/bin/arp`, `/bin/route`, `/bin/dig`, `/bin/ntpdate` | Accepted |
| [0239](0239-cross-service-rlimit-enforcement-and-ulimit.md) | Cross-service POSIX resource limit enforcement (`RLIMIT_NOFILE`, `RLIMIT_FSIZE`, `RLIMIT_AS`, `RLIMIT_DATA`, `RLIMIT_CPU`), `SIGXFSZ`/`SIGXCPU`, `/proc/<pid>/limits`, and `/bin/sh` `ulimit` | Accepted |
| [0240](0240-live-syscall-tracing-wx-text-patching-and-debugging-toolchain.md) | Live syscall tracing (`PTRACE_SYSCALL`), W^X-safe `PTRACE_POKETEXT` breakpoint patching, and pure-POSIX debugging toolchain (`/bin/strace`, `/bin/readelf`, `/bin/objdump`, `/bin/mdb`) | Accepted |
| [0241](0241-dynamic-vfs-mounts-tmpfs-bind-and-mount-security.md) | Dynamic VFS mount table, quota-bounded in-memory `tmpfs`, directory bind mounts (`MS_BIND`), per-mount security enforcement (`MS_RDONLY`/`MS_NOEXEC`/`MS_NOSUID`/`MS_NODEV`/`MS_REMOUNT`), `/etc/fstab`, and `/bin/mount` + `/bin/umount` | Accepted |
| [0242](0242-net-stateful-firewall-dynamic-routing-and-ctl.md) | User-space stateful packet filter (`fwctl`), dynamic L3 LPM routing, live `ifconfig`/`route`/`arp` control, and root-only `/proc/net/ctl` in `NET` | Accepted |
| [0243](0243-kernel-perf-profiler-and-live-vm-sched-telemetry.md) | Multi-hart kernel statistical profiler (`perf`), live kernel/VM/scheduler telemetry (`/proc/stat`, `/proc/vmstat`, `/proc/perf/*`), and `vmstat` | Accepted |
| [0244](0244-chacha20-aslr-pie-executables-and-dynamic-linker.md) | ChaCha20 ASLR, `/proc/<pid>/maps`, `/proc/sys/kernel/randomize_va_space`, ELF64 PIE (`ET_DYN` + `PT_INTERP`) execution, `/lib/ld.so`, `c17` `DT_NEEDED` + Full RELRO linking, and `/bin/ldd` | Accepted |
| [0245](0245-pledge-unveil-sandboxing-and-sudo-delegation.md) | Process sandboxing (`pledge`, `unveil`, `NO_NEW_PRIVS`, `/bin/sandbox`) and delegated administration (`sudo`, `/etc/sudoers`, `visudo`) | Accepted |
| [0246](0246-wireguard-l3-vpn-tunnel-and-wg-utility.md) | Native WireGuard L3 encrypted VPN tunnel (`wg0`, `Noise_IKpsk2`, `/proc/net/wg`) and pure-POSIX `/bin/wg` | Accepted |
| [0247](0247-elastic-virtual-memory-swap-clock-reclaim-and-oom.md) | Elastic virtual memory: microkernel demand-paged swap (`VM -> BLK`), Clock page reclamation, true `mlock` pinning, OOM killer, and `/bin/{mkswap,swapon,swapoff}` | Accepted |
| [0248](0248-os-containers-namespaces-and-cgroups.md) | OS containers: PID/UTS/Mount namespaces, resource-bounded cgroups (`pids.max`, `memory.max`, `cpu.weight`), and `/bin/{hostname,unshare,cgctl}` | Accepted |
| [0249](0249-fine-grained-smp-locks-and-cpu-affinity.md) | Fine-grained SMP kernel lock hierarchy, BKL-free multi-hart fast paths, `/proc/lockstat`, per-thread/process CPU affinity (`sched_setaffinity`/`sched_getaffinity`/`sched_getcpu`), and `/bin/taskset` | Accepted |
| [0250](0250-loopback-block-devices-and-authenticated-encrypted-volumes.md) | Loopback block devices (`/dev/loop*`), authenticated `MCRYPT1` encrypted volumes (`/dev/mapper/*`), secondary `mount -t mfs`, `/proc/blk`, and `/bin/{losetup,cryptsetup}` | Accepted |
| [0251](0251-network-namespaces-veth-and-stateful-nat.md) | Network namespaces (`CLONE_NEWNET`), virtual Ethernet (`veth`) pairs, L3 IPv4 forwarding, stateful SNAT/DNAT NAT, `/proc/net/{netns,nat}`, and `/bin/ip` | Accepted |
| [0252](0252-hosted-linux-github-actions-ci.md) | Hosted Ubuntu 24.04 Linux GitHub Actions CI (supersedes `ADR-0088` and `ADR-0089`) | Accepted |
| [0253](0253-bkl-free-grant-and-ipc-fast-path-concurrency.md) | BKL-free kernel `GRANT` and fast-path `IPC` SMP concurrency (`MICROS_LOCK_DOMAIN_IPC`, `bkl_bypass_grants`/`bkl_bypass_ipc`) | Accepted |
| [0254](0254-live-rs-core-service-reincarnation.md) | Live `RS` reincarnation of core static services (`NET`, `SCHED`) with `DS` endpoint rotation and transparent `VFS` reconnect | Accepted |
| [0255](0255-symmetric-per-netns-networking-and-runtime-posix-net-queries.md) | Symmetric per-netns networking (L2 virtual bridges, IPv6 L3 forwarding, per-netns stateful firewall) and runtime POSIX `sysconf(_SC_IPV6/_SC_RAW_SOCKETS)` | Accepted |
| [0256](0256-c17-rv64-struct-abi-bitfields-initializers-and-peephole-opt.md) | `/bin/c17` RISC-V LP64 struct-by-value ABI, bitfields, nested designator continuation, and RV64 peephole optimization | Accepted |
| [0257](0257-c17-dwarf-debug-line-and-mdb-source-debugging.md) | `/bin/c17` DWARF v4 `.debug_line` emission, `/lib/ld.so` `_dl_debug_state` PIE ASLR rendezvous, and `/bin/mdb` source-level debugging | Accepted |
| [0258](0258-c17-stage2-self-hosting-and-third-party-zlib-ecosystem.md) | On-target Stage-1 -> Stage-2 -> Stage-3 `/bin/c17` self-hosting, scalable userland allocator, multi-line macros, and unmodified `zlib 1.3.1` build | Accepted |
| [0259](0259-lock-rv64imac-lp64-soft-float-abi.md) | Permanent lock of the `RV64IMAC` `LP64` soft-float ABI for `micros` v1.x and defense-in-depth `EF_RISCV_FLOAT_ABI` enforcement | Accepted |
| [0260](0260-generic-fdt-platform-discovery-and-multi-board-bringup.md) | Generic FDT platform discovery, multi-UART console handoff, dynamic PLIC context binding, and second-platform (`sifive_u`) bring-up | Accepted |
| [0261](0261-virtio-rng-virtio-9p-and-proc-platform.md) | FDT-discovered VirtIO-RNG hardware entropy, VirtIO-9p (9P2000.L) host-guest directory sharing, and live `/proc/platform` | Accepted |
| [0262](0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md) | Multi-disk VirtIO-Blk, MBR/GPT partition discovery, FAT32 (`vfat`), and ext2 storage | Accepted |
| [0263](0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md) | Physical RISC-V64 board readiness, multi-GiB RAM windowing, demand-driven capacity scaling, multi-hart `sifive_u` SMP validation, and reproducible OpenSBI bring-up packaging | Accepted |
| [0264](0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md) | Higher-half relocatable Sv39 kernel, full 256 GiB user virtual space, and large-memory VM pool | Accepted |
| [0265](0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md) | Pure user-space MMIO/DMA drivers (`DEVICE_CONTROL`), 256-slot grants, dynamic `RS` drivers, and full 5-service core recovery | Accepted |
| [0266](0266-parse-dont-validate-and-defensive-bloat-removal.md) | Parse, don't validate boundary discipline and defensive-bloat removal across `kernel/` and `servers/` | Accepted |
| [0267](0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md) | MINIX-style kernel/servers focus, userland freeze, and NetBSD userland ecosystem reuse | Accepted |
| [0268](0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md) | Phase-2 NetBSD `libc` evaluation (retain audited `lib/posix/` + `lib/bsd/` sysroot) and staged self-authored `user/posix_*` retirement | Accepted |
| [0269](0269-rs-live-update-sef-state-transfer-and-rollback.md) | `RS` Live Update, SEF state transfer, hardware policy handoff, and automatic rollback (`service update`) | Accepted |
| [0270](0270-independent-mib-pci-services-and-goldfish-rtc.md) | Independent `MIB` (`sysctl`) and `PCI` bus services and `goldfish-rtc` hardware wall clock | Accepted |
| [0271](0271-pcie-ahci-e1000-and-xhci-userspace-drivers.md) | Pure user-space PCIe `AHCI` (SATA), `Intel e1000` (GbE), and `xHCI` (USB 3.0) drivers | Accepted |
| [0272](0272-userspace-fb-input-and-multivt-console.md) | Pure user-space framebuffer (`FB`), input (`INPUT`), and multi-VT console | Accepted |
| [0273](0273-independent-userspace-filesystem-services.md) | Independent `RS`-supervised user-space filesystem services decoupled from monolithic `VFS` (`/proc/fs_driver`, `iso9660d`, `memfsd`, `ext2fsd`) | Accepted |
| [0274](0274-binary-package-management-and-pkgin.md) | NetBSD/MINIX 3-compatible binary package management (`pkg_create`, `pkg_add`, `pkg_info`, `pkg_delete`, `pkg_admin`, `pkgin`) over `.tgz` archives and live HTTP/HTTPS repositories | Accepted |
| [0275](0275-runtime-adaptive-sv48-and-zicbom-dma.md) | Runtime-adaptive `Sv48` four-level paging and `Zicbom` hardware DMA cache maintenance (`DEVICE_CONTROL_DMA_SYNC`) | Accepted |
| [0276](0276-riscv-aia-aplic-imsic-and-pcie-msix.md) | RISC-V `AIA` (`APLIC` + `IMSIC`) per-hart direct MSI interrupt controller and PCIe `MSI-X` | Accepted |
| [0277](0277-vfs-decoupling-and-userspace-vfat-9p-services.md) | `VFS` secondary-filesystem decoupling, wired budget reclamation, and pure user-space `/sbin/vfatd` & `/sbin/p9fsd` | Accepted |
| [0278](0278-generic-multi-inflight-per-mount-async-vfs.md) | Generic multi-inflight per-mount async `VFS` transaction engine (`max_inflight <= 4`, FIFO barrier ordering, pipelined `memfsd`) | Accepted |
| [0279](0279-unified-vm-page-cache-and-shared-elf-text.md) | Unified `VM` page cache, swapless Clock clean-cache reclaim, cross-process shared ELF `.text`/`.rodata`, and `PM -> VM` `PTRACE_POKETEXT` COW break | Accepted |
| [0280](0280-occams-razor-simplification-program.md) | Occam's Razor simplification program (tooling retirement, uniform upstream `zlib`, filesystem deduplication, kernel TCB slimming, and userland/docs convergence) | Accepted |
