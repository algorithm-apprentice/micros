# Development Dependency DAG

## Why this graph exists

The stable runtime architecture of a microkernel system is cyclic. For
example, process creation may involve PM, VFS, and VM; service recovery may
involve nearly every core server. A cyclic runtime graph cannot be used as an
implementation order.

This document defines a separate development graph. Each edge means that the
predecessor must have a tested, stable interface before work starts on the
successor. Bootstrap substitutions intentionally break the runtime cycles.

## Graph

```mermaid
flowchart TD
    A[Documentation and accepted ADRs]
    B[Toolchain and image layout]
    C[OpenSBI entry FDT and serial]
    D[Traps and timer]
    E[Bootstrap physical memory and typed ownership]
    F[Page tables and user mode]
    G[Process thread and hart objects plus kernel scheduler]
    H[IPC endpoints and privileges]
    I[Direct grants grant syscalls wired handoff reads then user runtime]
    J[Static bootstrap launcher]
    K[VM server and one-way handoff]
    L[PM spawn exit and wait]
    M[TTY server]
    N[RAMFS server]
    O[VFS server]
    P[ELF spawn path]
    Q[Init shell and basic commands]
    R[DS service registry]
    S[User-space scheduler policy]
    T[RS lifecycle and recovery]
    U[Block layer and persistent filesystem]
    V[POSIX kernel and service semantics]
    W[POSIX shell utilities userland evaluation and conformance]

    A --> B
    B --> C
    C --> D
    C --> E
    D --> F
    E --> F
    F --> G
    G --> H
    H --> I
    I --> J
    J --> K
    K --> L
    L --> M
    M --> N
    N --> O
    O --> P
    K --> P
    L --> P
    P --> Q
    M --> Q
    Q --> R
    R --> S
    S --> T
    K --> T
    L --> T
    O --> T
    O --> U
    Q --> V
    U --> V
    V --> W
```

The graph deliberately serializes the first implementation even where some
engineering work could be performed independently. This keeps reviews and
failures attributable to one coherent change.

## Certification overlay

Under [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), the
37 initial baseline corrections (`COPY01` through `TTY02`) unblocked Step 15
(`Node Q`: production `init`, `sh`, `echo`, `cat`, `ls`, `ps`), which is
complete and fixed all seven B13 findings in place. The remaining 13 runtime
correction nodes in the
[B01-B14 audit and correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
(`TTY03` and `RAM01`-`RAM05` in [ADR-0208](../adr/0208-tty-and-ramfs-hot-path-baseline-closure.md),
`VFS01`-`VFS05` in [ADR-0209](../adr/0209-vfs-hot-path-and-endpoint-indexing-closure.md),
and `LIFE01`-`LIFE02` in [ADR-0210](../adr/0210-lifecycle-plan-reuse-and-streaming-elf-loader.md))
as well as `B04-F005`/`SOM-24` ([ADR-0181](../adr/0181-receiver-owned-ipc-filters-and-timed-receive.md))
are now merged and closed; only the three acceptance-only barrier nodes
(`BASE01`, `STACK13`, `RECERT01`) remain non-blocking historical backlog.

## Cycle-breaking substitutions

| MINIX runtime cycle | Initial `micros` substitution | Later transition |
| --- | --- | --- |
| Kernel and VM depend on each other | Kernel bootstrap allocator, typed ownership ledger, and static mappings | One-way VM ownership handoff |
| RS coordinates VM, PM, scheduler, and services | Static manifest plus bootstrap launcher | RS adopts the stable service protocol (`SOM-01`) |
| PM, VFS, and VM coordinate fork/exec | PM-directed `spawn` transaction | Add `exec`, then `fork` and copy-on-write (`SOM-06`) |
| VFS, filesystem servers, drivers, and DS discover each other | Fixed RAMFS endpoint and static mount | DS publication and dynamic drivers (`SOM-01`, `SOM-03`) |
| Kernel scheduler mechanism calls user scheduling policy | Kernel round-robin policy | User scheduler receives policy events (`SOM-02`) |
| File-backed VM calls VFS while VFS calls VM | Resident anonymous memory and RAMFS executable reads | Explicit asynchronous file-backed mapping protocol (`SOM-04`) |

## Topological implementation sequence

| Step | Deliverable | Required proof before the next step |
| --- | --- | --- |
| 1 | Documentation and ADR package | Decisions reviewed; DAG and scope internally consistent |
| 2 | Toolchain, linker layout, QEMU launch | Reproducible ELF build and deterministic QEMU exit |
| 3 | OpenSBI entry, FDT, UART, panic | Memory and reservations parsed; boot marker and panic diagnostics visible |
| 4 | Traps, timer, bootstrap allocator, typed frame ownership | Expected exception recovery, timer ticks, allocator/owner invariants, and atomic handoff classification |
| 5 | Page tables, process/thread/hart objects, user mode | U-mode isolation and repeated thread context switches |
| 6 | Scheduler, endpoints, IPC | Blocking, wakeup, reply-token, stale endpoint, privilege, and deadlock tests |
| 7 | Grants, grant syscalls, wired handoff reads, then user runtime | First prove real U-mode grant lifecycle and copies before and after handoff for wired service pages; then prove one standalone freestanding ELF, startup path, raw `ecall`, and C wrappers for operations 1 through 10 |
| 8 | Bootstrap launcher | Immutable manifest validation, deterministic topology, held-image preparation, exact profile/publication release, token-bound readiness, internal timeout failure, and irreversible authority revocation verified |
| 9 | VM handoff | Frame ownership is disjoint and the VM working set remains wired |
| 10 | PM | PM identity, hidden process reservation, spawn metadata, exit, wait, and failure rollback verified |
| 11 | TTY | Two-phase console handoff, deferred PLIC completion, input, and output verified |
| 12 | RAMFS | Directory, file, and direct VFS-facing grant protocol tests pass |
| 13 | VFS | Descriptor, console binding, pathname, mount, routing, and complete two-hop I/O verified |
| 14 | ELF spawn path | A bounded dynamic application loads, activates, exits, waits, rolls back failed spawn, and returns to the post-init resource baseline |
| 15 | Init and shell | Structural/algorithmic parity is certified; instruction synchronization remains valid and the shell runs the required commands |
| 16 | DS, scheduler server, RS | Discovery and injected service recovery verified |
| 17 | Block layer and persistent filesystem | Durable file data, metadata, crash boundaries, and file-backed VM interfaces pass |
| 18 | POSIX kernel and service semantics | Process/thread, signal, credential, terminal, time, memory, IPC, and networking matrices pass |
| 19 | POSIX shell, utilities, and userland evaluation | Mandatory shell/utility behavior passes; any reused userland has accepted provenance |
| 20 | Complete POSIX conformance | Every unconditional mandatory row, every applicable conditionally mandatory row, and every claimed optional/XSI group has executable evidence |

Steps 17 through 20 are the internal sequence of graph nodes U, V, and W.
They do not add parallel work or another runtime dependency edge.

### Internal sequencing and owning contracts

The steps above remain sequential even when an outcome needs several PRs.
Detailed state transitions belong to their contracts, not another copy in
this graph:

| Step | Required internal order and source of truth |
| --- | --- |
| 7 | Endpoint/IPC -> grant identity/lifetime -> checked copies -> wired post-handoff reads -> unified operations 1-10 -> [standalone service runtime](../adr/0042-freestanding-user-service-runtime.md) -> nonblocking `SENDNB` and bounded kernel asynchronous `SENDA` (`SOM-23`, [ADR-0180](../adr/0180-asynchronous-and-nonblocking-microkernel-ipc.md), `ipc-async`, `test-qemu-ipc-async`) -> receiver-owned blacklist/whitelist `IPC_FILTER` and timed selective receive (`SOM-24`, [ADR-0181](../adr/0181-receiver-owned-ipc-filters-and-timed-receive.md), `ipc-filter`, `test-qemu-ipc-filter`) -> delegated, wildcard, `CPF_TRY` fault-marked, and `VSAFECOPY` vectored grants (`SOM-25`, [ADR-0182](../adr/0182-delegated-wildcard-fault-marked-and-vectored-grants.md), `grant-ext`, `test-qemu-grant-ext`). A callable test payload is not runtime completion. |
| 8 | Validate manifest -> prepare all held static images -> run launcher only -> exact profile/endpoint/scheduler release -> token-bound ready acknowledgment -> next dependency -> irreversible seal. [Bootstrap contract](../adr/0043-static-bootstrap-launcher.md). |
| 9 | Build and validate the pointer-free database -> stage wired owners -> VM independently validates -> exact VM-only handoff commit -> post-handoff return -> VM ready -> launcher seal. [VM contract](../adr/0045-static-vm-bootstrap-and-handoff.md). No general mapping or non-VM fault protocol is implied. |
| 10 | PM identity/lifecycle model -> bootstrap-sealed gate -> exact empty process reserve/abort -> protocol/rollback evidence. Successful dynamic spawn waits for step 14. [PM contract](../adr/0046-pm-process-lifecycle-and-spawn-metadata.md). |
| 11 | Console begin/deadline -> VM installs fixed device leaf -> TTY release/init -> console commit -> ready -> retained PLIC claim -> explicit TTY completion. [TTY contract](../adr/0047-tty-console-handoff-and-serial-protocol.md). |
| 12 | Seed validation -> generation-safe namespace/storage -> VFS-only grant protocol -> independent mixed model -> real RAMFS with test VFS peer. [RAMFS contract](../adr/0048-ramfs-service-and-vfs-filesystem-protocol.md). |
| 13 | Grant destination preflight and bootstrap ABI (scaled to capacity 12 in [ADR-0223](../adr/0223-unified-11-service-resilient-control-plane.md)) -> VFS ownership/namespace/I/O -> RAMFS mount/console binding -> asynchronous TTY completion -> independent model -> seven-process fixture. The RAMFS production chain has six services. [VFS contract](../adr/0049-vfs-service-and-application-io-protocol.md). |
| 14 | Reviewed [post-handoff transaction](../adr/0050-post-handoff-elf-spawn.md), [coordinator](pm-spawn-coordinator.md), [application runtime](application-runtime.md), actual VM scratch-preemption component, then [dynamic PID-1 integration](elf-spawn-integration.md). Test PID 1 is not production init. |
| 15 | Production `init`, `sh`, `echo`, `cat`, `ls`, and `ps` (fixing all seven B13 findings) pass native tests and the automated QEMU serial shell scenario (`test-qemu-shell`). See [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) and [node-Q contract](init-shell.md). |
| 16 | Milestone 7 complete: Node R (DS service registry, [ADR-0148](../adr/0148-data-store-service-registry.md), `test-qemu-ds`), Node S (user-space scheduler policy server SCHED, [ADR-0149](../adr/0149-user-space-scheduler-policy.md), `test-qemu-sched`), Node T (Reincarnation Server RS, [ADR-0150](../adr/0150-reincarnation-server-lifecycle-and-recovery.md), `rs-core`, `rs-model`, `build-rs-service-image`, `test-qemu-rs`), and dynamic IRQ/driver routing with shared interrupts (`SOM-03`, [ADR-0179](../adr/0179-dynamic-irq-routing-and-shared-interrupts.md), `irq-core`, `test-qemu-irq-routing`) are implemented and verified. |
| 17 | VirtIO and `BLK` ([ADR-0151](../adr/0151-virtio-block-layer-and-user-block-service.md), `test-qemu-blk`) -> journaled `MFS` and dirty-mount recovery ([ADR-0152](../adr/0152-persistent-minix-filesystem-and-durable-recovery.md), `test-qemu-mfs`) -> production VFS persistent root ([ADR-0153](../adr/0153-vfs-mfs-root-filesystem.md)) -> asynchronous file-backed VM ([ADR-0154](../adr/0154-asynchronous-file-backed-vm.md)). `test-qemu-mfs-root` exercises the last two stages. |
| 18 | Dynamic VM regions, user fault containment, and demand-zero mappings ([ADR-0155](../adr/0155-dynamic-vm-regions-and-user-page-faults.md), `test-qemu-vm-fault`) -> shared descriptor and anonymous pipe semantics ([ADR-0156](../adr/0156-vfs-posix-descriptors-and-pipes.md), `test-qemu-vfs-posix`) -> transactional `exec` image replacement ([ADR-0157](../adr/0157-transactional-exec-image-replacement.md), `test-qemu-exec`) -> copy-on-write `fork` ([ADR-0158](../adr/0158-copy-on-write-fork-and-shared-vm-frames.md), `test-qemu-fork`) -> VFS namespace mutations and named FIFOs ([ADR-0159](../adr/0159-vfs-namespace-mutations-and-named-fifos.md), `test-qemu-vfs-posix`, `test-qemu-mfs-root`) -> POSIX signals and asynchronous delivery ([ADR-0160](../adr/0160-posix-signals-and-asynchronous-delivery.md), `test-qemu-signals`) -> process groups, sessions, and job control ([ADR-0161](../adr/0161-process-groups-sessions-and-job-control.md), `test-qemu-job-control`) -> credentials, permissions, and access control ([ADR-0162](../adr/0162-posix-credentials-permissions-and-access-control.md), `test-qemu-credentials`) -> clocks, sleeps, and interval timers ([ADR-0163](../adr/0163-posix-clocks-sleeps-and-interval-timers.md), `test-qemu-timers`) -> public POSIX headers and freestanding POSIX libc ([ADR-0164](../adr/0164-public-posix-headers-and-freestanding-libc.md), `test-qemu-posix-libc`) -> termios/PTYs ([ADR-0168](../adr/0168-posix-termios-noncanonical-modes-and-ptys.md)..[ADR-0171](../adr/0171-terminal-background-control-sigwinch-and-flow.md), `test-qemu-termios`) -> symlinks/locks/poll/select ([ADR-0172](../adr/0172-posix-symlinks-and-authoritative-getcwd.md)..[ADR-0174](../adr/0174-posix-clofork-and-poll-select.md)) -> shared memory/file-backed mmap and semaphores/mqueues ([ADR-0175](../adr/0175-posix-shared-memory-and-file-backed-mmap.md), [ADR-0176](../adr/0176-posix-semaphores-and-message-queues.md)) -> POSIX threads ([ADR-0177](../adr/0177-posix-threads-and-synchronization.md), `test-qemu-pthread`) -> POSIX sockets and loopback networking ([ADR-0178](../adr/0178-posix-sockets-and-networking.md), `test-qemu-sockets`) -> process tracing, resource usage, virtual/profile CPU timers, and ELF64 core dumps (`SOM-26`, [ADR-0183](../adr/0183-process-tracing-resource-usage-and-core-dumps.md), `pm-coordinator`, `posix-libc`, `test-qemu-ptrace-coredump`) -> production shutdown, VFS/MFS/RS quiesce, and OpenSBI poweroff/cold-reboot (`SOM-27`, [ADR-0184](../adr/0184-production-shutdown-and-reboot-policy.md), `pm-coordinator`, `vfs-mfs`, `rs-core`, `test-qemu-shutdown`) -> runnable-load accounting, 64-slot history, `getloadavg()`/`sysinfo()`, and system-wide process/service inspection (`SOM-21`, `SOM-22`, [ADR-0185](../adr/0185-load-accounting-and-system-inspection.md), `load-accounting`, `pm-service-requests`, `rs-core`, `test-qemu-sysinfo`). |
| 19 | Milestone 10 complete: pure standard POSIX C17 shell (`user/posix_sh/`, [ADR-0165](../adr/0165-posix-shell-language-and-job-control.md), [ADR-0186](../adr/0186-complete-posix-shell-and-31-page-application-images.md), [ADR-0196](../adr/0196-complete-posix-2024-base-utilities-and-full-conformance.md), `posix-shell`, `test-qemu-posix-shell`) -> pure standard POSIX C17 multi-call utilities suites (`user/posix_utils/`, [ADR-0166](../adr/0166-mandatory-posix-utilities-suite.md), `posix-utils`, `test-qemu-posix-utils`; `user/posix_ext_utils/`, [ADR-0187](../adr/0187-specialized-posix-utilities-xutils.md), `posix-ext-utils`, `test-qemu-posix-ext-utils`; `user/posix_lang_utils/` and `user/posix_base_utils/`, [ADR-0196](../adr/0196-complete-posix-2024-base-utilities-and-full-conformance.md), `posix-lang-utils`, `posix-base-utils`, `test-qemu-posix-lang-utils`, `test-qemu-posix-base-utils`) -> POSIX locale, wide/iconv, regex, glob/fnmatch, passwd/group, and sysconf/uname libraries ([ADR-0167](../adr/0167-posix-locale-regex-glob-databases-and-sysconf.md), [ADR-0195](../adr/0195-posix-wchar-wctype-iconv-and-utf8-locale.md), `posix-sysdb`, `posix-wchar-iconv`, `test-qemu-posix-libc`, `test-qemu-posix-conformance`). |
| 20 | Milestone 11 complete (`SOM-28: complete`, `conformance_scope: "posix_2024_complete"`, `_XOPEN_UNIX = 1`, [ADR-0081](../adr/0081-complete-posix-compatible-system-goal.md), [ADR-0188](../adr/0188-posix-2024-conformance-matrix-and-workload-gate.md)..[ADR-0203](../adr/0203-posix-2024-libintl-message-utilities-and-complete-conformance.md), [ADR-0211](../adr/0211-posix-2024-optional-system-option-groups.md)..[ADR-0251](../adr/0251-network-namespaces-veth-and-stateful-nat.md)): versioned [POSIX.1-2024 capability matrix](../conformance/posix-2024-capability-matrix.md) (`posix-2024-capability-matrix.json`) mapping all 84 `include/posix/` headers (85 files installed in `/usr/include`), 28 System Interfaces families, all 35 claimed option groups including `XSI`/`XSI_CRYPT`/`XSI_SHM` (`complete`, zero `subprofile_gaps`, zero `not_yet_implemented` rows, `XSI-01` closed), 14 shell/utility matrix rows (13 pure-POSIX `user/posix_*` suites `/bin/sh`, `/bin/putils`, `/bin/xutils`, `/bin/butils`, `/bin/lutils`, `/bin/dutils`, `/bin/c17`, `/bin/lyutils`, `/bin/nutils`, `/bin/tutils`, `/bin/autils`, `/bin/sshutils`, `/bin/dbgutils` plus `/bin/ps`, 183 `/bin` entries), automated verifier (`tools/check_posix_conformance.py`, `test_check_posix_conformance.py`, 35 verified pure-POSIX targets), and dual-target unchanged representative workload (`posix-conformance-workload`, `posix-spawn`, `posix-xsi`, `posix-dev-utils`, `posix-c17`, `posix-tool-utils`, `posix-auth-utils`, `posix-lex-yacc`, `posix-net-utils`, `posix-tls-utils`, `posix-ssh-utils`, `posix-dbg-utils`, `posix-libintl`, `posix-lang-utils`, `test-qemu-posix-conformance`, `test-qemu-posix-lang-utils`, `test-qemu-posix-base-utils`, `test-qemu-posix-dev-utils`, `test-qemu-os-full`, `test-qemu-math`, `test-qemu-rt-signals`, `test-qemu-dlfcn`, `test-qemu-aio`). |

The [source-module audit](../archive/architecture/source-module-audit.md) retains its before-next-touch
responsibility rules. Completed decompositions do not create new runtime
edges or require replaying their historical source transport. A new
behavioral/authority decision still needs its own Accepted design.

Later DS, scheduler-server, recovery and storage work follows its actual
graph dependencies; do not invent an edge between independent control-plane
and storage branches merely because execution is serialized.

## Phase gates

### Mechanism gate

Before the first user server, the kernel must demonstrate:

- user/supervisor memory isolation;
- preemption;
- distinct process, thread, endpoint, and hart objects;
- repeatable context switching;
- generation-aware endpoint rejection;
- exact reply-token matching to a blocked thread;
- IPC permission enforcement;
- finite deadlock-chain detection;
- bounded direct grants.

### Runtime gate

Before the static launcher, the user runtime must demonstrate:

- one standalone fixed-address ELF with exact RX, R, and RW/NX closure;
- loader-owned BSS zeroing and an external aligned writable stack;
- a C-ABI-preserving raw `ecall` boundary;
- typed wrappers for every stable operation 1 through 10;
- exact stable results without `errno`;
- no relocation, hosted libc, heap, TLS, constructors, arguments, or service
  readiness policy.

### Service gate

Before executable loading, VM, PM, TTY, RAMFS, and VFS must each:

- start from the static launcher;
- perform one exact-generation, versioned readiness call and receive its
  token-bound acknowledgment;
- reject malformed requests;
- survive ordinary client termination without leaking owned state;
- expose enough diagnostics to identify the current request and peer endpoint.

### Shell MVP gate

The first MVP is complete when a clean build boots under QEMU and an automated
serial session can:

1. observe the init and shell readiness markers;
2. run `echo`;
3. read a seeded RAMFS file with `cat`;
4. list a directory with `ls`;
5. list processes with `ps`;
6. terminate a child and collect it through `wait`;
7. shut down QEMU with a successful test result.

## Rules for changing the graph

- A new predecessor requires an ADR or a documented correction to an existing
  dependency.
- A runtime cycle must not be introduced into the development graph.
- Work on a successor does not begin while its predecessor pull request is
  awaiting review.
- Deferred components cannot be pulled into the shell MVP merely to emulate
  MINIX more closely.
