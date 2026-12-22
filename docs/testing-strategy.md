# Testing Strategy

## Objective

No test suite can prove that a general-purpose kernel is free of defects. The
`micros` strategy builds confidence through independent layers:

- compiler and static checks;
- fast native unit and property tests;
- QEMU kernel component tests;
- multi-service integration tests;
- end-to-end shell scenarios;
- assertions and ownership invariants;
- deterministic stress and fuzz testing.

For a small protocol with order-sensitive transitions, a bounded state model
can replay reachable transitions against production code. The pipe model
uses ordinary C and the native sanitizer build. Its evidence is bounded by
the modeled participants and requests; target IPC and end-to-end behavior
still require QEMU.

## Test-first development protocol

Behavior changes use Red-Green-Refactor at the layer that can measure the real
requirement:

1. write a failing native, QEMU, integration, or end-to-end test;
2. confirm that it fails for the expected missing behavior rather than a broken
   harness;
3. implement the smallest production change that makes it pass;
4. refactor while the relevant suite remains green;
5. retain the test as regression coverage.

Privileged and hardware behavior is not forced into a host unit test. Its Red
step is a failing QEMU component or acceptance test. Documentation-only changes
do not require an invented runtime test. Exploratory spikes are not merged.

The full task and review loop is defined in
[the AI-native development workflow](development/ai-native-workflow.md).

## Current validation policy

[ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) establishes
contract-first verification across `micros`:

- **Keep and expand**: compiler warnings and sanitizers, native C unit and
  property tests, persistent randomized state-machine reference models,
  ELF section/user/application checkers, RAMFS/fixture generators,
  documentation checks (`tools/check_docs.py`), and all real RISC-V64 QEMU
  component, cross-service integration, and end-to-end shell tests.
- **Retire**: lexical-offset C source rewriting (`native_observations.json`
  and Python `selected_*` observation orchestrators), frozen file-list / AST
  source-layout locks (`test_*_source_layout.py`), and the custom Python
  static stack prover (`stack_bound_*.py`), replacing stack enforcement with
  compiler-native frame bounds (`-Wframe-larger-than=`) and `-fstack-usage`
  inspection when needed.

The [build guide](development/building.md) owns tool setup, invocation, and
standalone-image commands. This document owns evidence policy and layer
selection.

| Layer | Establishes | Required use |
| --- | --- | --- |
| Compiler/static checks | Warnings, ABI, freestanding, stack frame bounds, and ELF permission closure | Every applicable build |
| Native unit/property tests | Portable algorithms, state, authority, bounds, and failure atomicity | Fast development loop and PR gate |
| Persistent independent models | Mixed transition/state agreement with replayable seeds | Affected subsystem changes and full native gate |
| QEMU components | Real traps, privilege, MMU/fences, registers, interrupts, and context switches | Applicable hardware/mechanism change |
| Cross-service integration | Composed IPC/grants, publication, rollback, and resource lifetime | Real QEMU integration (`test-qemu-elf-spawn`, service tests) |
| End-to-end | User-visible complete system behavior | Interactive shell (`test-qemu-shell`) and later POSIX scenarios |
| Documentation checks | ASCII Markdown, relative links, ADR index, and DAG integrity | Every PR (`tools/check_docs.py`) |

A host test cannot certify target hardware, and a passing unit test does not
substitute for an affected QEMU scenario. Test observable contracts and
invariants rather than private source spelling or lexical loop positions.

## Structural and algorithmic baseline evidence

For MINIX-derived work, follow [ADR-0080](adr/0080-minix-structural-and-algorithmic-baseline.md).
Before implementation, trace the fixed reference's behavior, authority,
logical data structures, mutation order, average/worst/amortized work where
relevant, auxiliary space, stack and hot paths. Classify every adaptation.

Deterministic evidence includes topology/membership, primitive comparisons,
probes, traversals and movement, boundary/adversarial inputs, independent
models and storage bounds. Analyze the logical input/capacity; a fixed array
does not make a linear or quadratic algorithm constant-time.
Elapsed time and model action coverage are not operation-count oracles.

[Operation-count evidence](architecture/operation-count-evidence.md) owns
passive test-only annotations, exact placement, complete composition,
overflow failure and ordinary collector absence. Current reference fields
retain their fixed independent provenance; candidate output cannot define
its own expected behavior or loosen a work bound.

Stack frame bounds are enforced directly by the RISC-V compiler
(`-Wframe-larger-than=`) across applications, static services, kernel code,
and emergency-stack panic/fault translation units, replacing the retired
Python static stack prover under
[ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md).

Module boundaries, public ABI, and private dependency directions remain
engineering invariants enforced in code review and compilation rather than
frozen file-list or AST-spelling test locks.

## Validation tiers and cadence

| Intent | Required coverage |
| --- | --- |
| Focused iteration | Smallest relevant unit/model or QEMU check; not final PR evidence |
| Fast | Nonslow native CTests and the explicit small Python set |
| PR | Planner-selected current coverage; implementation changes include complete native validation, with target ownership and shared/unknown-input escalation |
| Full/milestone | Complete native discovery, all selected current QEMU/image workflows, documentation and diff checks |
| Documentation only | Documentation/structure plus staged, worktree and branch-range checks |

Use the authoritative planner's union of committed, staged, unstaged and
untracked changes; explicit paths may not hide a changed input.
Actual Red and focused Green precede one sufficient final plan.
That same actual result can satisfy an affected audit unit: do not run a
second B01-B12/B14 retirement transaction solely to duplicate it.
After a correction, carry forward only demonstrably ownership-disjoint
evidence under [ADR-0034](adr/0034-author-validation-before-review.md).

Default/`--fresh` execution never reuses prior success and does not collect
optional reusable profiles or publish new receipts. It still invalidates an
old receipt before a fresh attempt and rejects execution, source-drift,
log-finalization and publication failures. Explicit reuse/producer/recording
follow the [closed-profile contract](architecture/validation-evidence.md);
they cannot lower selected coverage or substitute for independent review.
Ordinary runtime work does not need a separate receipt ceremony.

Feedback budgets remain review signals: incremental `test-unit-fast` normally
below six seconds, QEMU smoke normally below ten seconds, and integrations
short enough for applicable PRs. Persistent models stay outside the fast
loop without reducing their seeds, transition counts or PR coverage.
[Measured costs](research/current-validation-overhead.md) are diagnostic;
do not hide coverage, sleep, retry a failed guest or raise a deadline to
manufacture a timing pass.

### Persistent model commands

Run a selected persistent model separately when it is the affected layer:

```bash
cmake --workflow --preset test-ipc-model
cmake --workflow --preset test-tty-model
cmake --workflow --preset test-ramfs-model
cmake --workflow --preset test-vfs-model
cmake --workflow --preset test-elf-spawn-model
```

These named models keep their complete transition counts and seeds.
They are also included by `test-unit`; selecting one is development
evidence, not a substitute for the PR plan.

## Native unit tests

Code should run natively when its correctness does not depend on actual
privilege levels or device behavior. Target and host builds use the same
implementation source where practical.

Initial native test subjects include:

- intrusive lists, queues, bitmaps, and ring buffers;
- endpoint packing, generation changes, and special endpoint rejection;
- process/thread ownership and one-thread-per-process enforcement;
- reply-token allocation, matching, one-shot use, and cancellation;
- scheduler queue selection;
- physical range insertion, allocation, release, and coalescing;
- FDT memory-node iteration, multiple `reg` tuples, reservations, and malformed
  bounds;
- IPC transition and deadlock-detection models;
- immutable bootstrap-manifest parsing, profile/image resolution, explicit
  prerequisite topology, and launcher lifecycle transitions;
- permission masks;
- grant bounds, direction, lifetime, and overflow checks;
- user-runtime wrapper register marshalling, stable result propagation, and
  grant-token output preservation through a host raw-syscall stub;
- freestanding `memcpy` and `memset` semantics without a hosted libc;
- page-table index and flag calculations;
- allocatable ELF section closure against linker permission ranges;
- kernel and standalone user ELF header, program-header, relocation, symbol,
  and section-permission validation;
- RAMFS directories, inode lifetime, and path traversal;
- protocol message validation.

Unit tests do not replace target tests for trap assembly, page-table activation,
TLB behavior, context switching, or interrupt delivery.

## Property and model-based tests

Examples of required properties:

- allocated physical ranges never overlap;
- free plus allocated frames equals the managed frame total;
- each runnable context occurs in exactly one run queue;
- every thread has exactly one owning process;
- every current-thread pointer belongs to one hart-local object;
- a stale generation never resolves to a reused process slot;
- a stale generation never validates, activates, mutates, or destroys a reused
  process address space;
- a stale thread generation never prepares, inspects, detaches, or enters a
  reused execution-context slot;
- every running thread is current on exactly one hart, while every inactive
  thread is current on none;
- failed object-table operations preserve both registry state and output
  arguments;
- an allocator bit is set exactly when the corresponding typed owner is not
  free;
- stale process generations cannot release, adopt, or reclassify frames;
- a failed ownership or handoff operation preserves allocator, ledger, plan,
  counts, and output arguments;
- the ownership handoff changes every planned class and the phase atomically;
- a reply token wakes exactly one blocked caller thread and cannot be reused;
- an IPC transition preserves exactly one blocked or runnable state;
- a bootstrap service is hidden before release, has exactly one starting and
  ready transition, and cannot release a dependent before every prerequisite
  is ready;
- a failed prepublication bootstrap transition preserves complete manifest,
  profile, endpoint, scheduler, deadline, and launcher state;
- sealed bootstrap authority cannot be reintroduced;
- a grant cannot authorize bytes outside its declared range;
- RAMFS link and open-reference counts never become negative;
- failed spawn steps restore every resource acquired by earlier steps.

Randomized tests use explicit seeds. A failure prints the seed and operation
sequence so the exact case can be replayed.

## QEMU kernel component tests

Use actual RISC-V execution for register-preserving trap/return, timer and
preemption, distinct user roots, privilege/isolation, executable permissions,
translation invalidation, `fence.i`, stack ownership, nested emergency entry,
IPC blocking/wakeup and checked grant copies. Panic/corruption scenarios use
their isolated configurations. Native multithreaded/hart models complement the
4-hart SMP QEMU gates (`test-qemu-smp`, `test-qemu-pthread`, `test-qemu-os-full`)
with deterministic randomized state exploration.

All ordinary guests require the shared ordered boot/object/trap/FDT/allocator/
MMU/ownership records before the expected pass or panic, complete scenario
witnesses and clean firmware termination. Exact markers, ordering, memory-size
variants and timeout arguments are executable contracts in
[CMake](../CMakeLists.txt) and the QEMU runner. Missing, duplicate, malformed
or partial evidence is not success. Under
[ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), panic, UART
seizure, and panic stack-trace coverage are provided by `test-qemu-panic`,
`test-qemu-uart-console`, `panic-control`, and `panic-trace`.

### Required QEMU matrix

The planner checks this complete matrix against the registered workflows.
Run a row with the [build guide's tool environment](development/building.md#tool-discovery).
Each command configures, builds and executes its own target; do not borrow
another configuration's result. The actual recipe and exact markers remain
in [CMakePresets.json](../CMakePresets.json) and [CMakeLists.txt](../CMakeLists.txt).

| Command | Evidence |
| --- | --- |
| `cmake --workflow --preset test-qemu-smoke` | Ordered boot and clean firmware shutdown |
| `cmake --workflow --preset test-qemu-panic` | Intentional complete panic, seeded history and actual BSS storage |
| `cmake --workflow --preset test-qemu-trap` | Register-preserving expected exception return |
| `cmake --workflow --preset test-qemu-timer` | Accepted delivery, rearm/disarm and interrupt-state preservation |
| `cmake --workflow --preset test-qemu-uart-console` | UART drain, two-phase ownership, real PLIC claim/completion and panic seizure |
| `cmake --workflow --preset test-qemu-frame-allocator` | Real FDT allocation/release at both required RAM sizes |
| `cmake --workflow --preset test-qemu-trap-panic` | Unexpected exception with captured context |
| `cmake --workflow --preset test-qemu-mmu` | Permissions/faults, large leaves, table identities and load probes at both RAM sizes |
| `cmake --workflow --preset test-qemu-object-model` | Generation-safe object reuse and per-hart identity |
| `cmake --workflow --preset test-qemu-endpoint` | Publication, privileges, generations and baseline cleanup |
| `cmake --workflow --preset test-qemu-grant` | Exact participants, direction, cross-page copy and atomic denial |
| `cmake --workflow --preset test-qemu-grant-syscall` | Actual operations 7-10, stable results, registers and teardown |
| `cmake --workflow --preset test-qemu-user-runtime` | Independent checked ELF/startup/raw ecall/wrappers and actual linked memory transfers |
| `cmake --workflow --preset test-qemu-bootstrap-launcher` | Held preparation, ordered release/readiness and sealed authority |
| `cmake --workflow --preset test-qemu-vm-handoff` | Independent database validation, irreversible handoff and wired grant exchange |
| `cmake --workflow --preset test-qemu-pm-service` | Reserve/abort/prepare/activate/exit/release, checked application, no leaked resources, linked operation-13 work closure and PM/kernel shared transfers in the same guest |
| `cmake --workflow --preset test-qemu-vm-scratch-preemption` | Real root switch/reactivation and stale scratch-load fault after commit |
| `cmake --workflow --preset test-qemu-tty` | Marker-paced canonical input, deferred IRQs, grant I/O, diagnostic forwarding, physical drain and the same guest's selected IRQ/completion and acknowledgment closure |
| `cmake --workflow --preset test-qemu-ramfs` | Seed, mount, sparse I/O, cursor, balanced references and zero live grants |
| `cmake --workflow --preset test-qemu-vfs` | Application descriptors, namespace, translated directories and two-hop file/console I/O |
| `cmake --workflow --preset test-qemu-elf-spawn` | Real dynamic test PID 1/child, post-freeze rollback, argv/env/I/O, exit/wait, resource equality, selected VM work, linked PM/kernel command closure and shared transfers |
| `cmake --workflow --preset test-qemu-shell` | Production `init`, interactive `sh`, foreground `echo`, `cat`, `ls`, `ps`, `exit`, and resource-baseline proof |
| `cmake --workflow --preset test-qemu-ds` | Dynamic endpoint/memory publication, exact-direction grants, ownership isolation, async kernel notifications, `REPLACE_OWNER` invalidation, and `PURGE_OWNER` cleanup |
| `cmake --workflow --preset test-qemu-sched` | User-space `SCHED` policy server: DS `"service.sched"` discovery, policy takeover (`START`), real `NO_QUANTUM` decay/renewal, `SET_NICE`, periodic `BALANCE` promotion, `STOP` release, and syscall/IPC authorization enforcement |
| `cmake --workflow --preset test-qemu-rs` | Reincarnation Server (`RS`) lifecycle and recovery: DS discovery, dynamic `PM_CONTROL`/`VM_CONTROL` worker spawn/reap and endpoint rotation, `PRESERVE` and `DISCARD` state contracts, heartbeat watchdog, `max_restarts` `FAILED` bounds, async DS/RS notifications, and zero RS kernel authority |
| `cmake --workflow --preset test-qemu-blk` | VirtIO-blk two-boot persistence gate: modern v2 VirtIO-MMIO discovery in pure user-space `lib/virtio/virtio_blk.c` over `DEVICE_CONTROL` (syscall 28), DS `"service.blk"` discovery, 64-block LRU dirty eviction, unaligned multi-block FUA/FLUSH, byte-exact cold-reboot durability across two QEMU runs on one disk image, and range/grant checks |
| `cmake --workflow --preset test-qemu-irq-routing` | Dynamic IRQ routing and shared interrupt ownership gate ([ADR-0179](adr/0179-dynamic-irq-routing-and-shared-interrupts.md)): seven-service RISC-V64 QEMU `virt` system verifying static `irq_mask` enforcement, dynamic `RS` `IRQ_CONTROL_SET_POLICY` grant and mid-service revocation, real shared VirtIO-MMIO PLIC interrupts fanned out to two drivers with joint `pending_acks` barrier and storm-free completion, live UART0 PLIC source `10` (`TTY`) coexistence, post-revocation interrupt delivery without PLIC wedging, stale/foreign handle rejection, and full kernel router/PLIC invariant checks |
| `cmake --workflow --preset test-qemu-mfs` | A marker-driven QEMU power cut and cold boot with real MFS/BLK verify sparse data, persisted metadata and rename, open-unlinked inode and block reclamation, balanced grants, and clean unmount/remount |
| `cmake --workflow --preset test-qemu-mfs-root` | Two cold boots of the production shell on a shared disk copy verify MFS pathname and descriptor I/O, persistence of bytes and mode, and asynchronous read-only file mappings with correct offsets, zero-fill, grant-capacity recovery, unmap, and exit cleanup |
| `cmake --workflow --preset test-qemu-vm-fault` | Boots the production shell and verifies multi-L0 demand-zero `mmap`, direct grants over dynamically mapped pages, `mprotect` (`RW -> PROT_NONE -> R` byte preservation, W^X rejection), partial `munmap`, fault containment (`NULL`, `RO` write, `PROT_NONE` read, `NX` execute terminating children via `MICROS_PM_EXIT_FAULT` without kernel panic), normal exit cleanup, and zero resource leaks |
| `cmake --workflow --preset test-qemu-vfs-posix` | Verifies descriptor and pipe semantics across production spawn, direct grants, reply tokens, and process exit; compares the post-init resource baseline |
| `cmake --workflow --preset test-qemu-exec` | Verifies transactional `exec` image replacement: failed `exec` rollback, dynamic `mmap`/`PROT_NONE` teardown, `FD_CLOEXEC` closure waking blocked pipe readers, preserved PID/descriptors/seek offset, chained `exec` updating `ps` command name, and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-fork` | Verifies transactional copy-on-write `fork`: parent/child PID separation, static data/stack isolation, dynamic COW sharing (`MICROS_FRAME_OWNER_VM_SHARED`) with store-fault split and sole-owner in-place promotion, demand-zero and `PROT_NONE` hidden COW splits, shared VFS seek offsets, `fork` + `pipe` + `dup2` + `FD_CLOEXEC` + `exec` (`/bin/echo`), nested `fork`, read-only COW write fault containment (`MICROS_PM_EXIT_FAULT`), and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-signals` | Verifies POSIX signals ([ADR-0160](adr/0160-posix-signals-and-asynchronous-delivery.md)): `sigaction` (`SA_RESETHAND`, `SIGKILL`/`SIGSTOP` rejection), `sigprocmask`/pending unmasking, nested signal frame push and `sigreturn`, `sigsuspend` with mask restoration, `EINTR` interruption of blocked VFS pipe reads and PM `wait`, `SIGSTOP`/`SIGCONT` with `WUNTRACED`/`WCONTINUED` and execution pause/resume, `SIGCHLD`, PID 1 default-signal protection, async `SIGKILL` teardown, `fork`/`exec` inheritance and reset, caught hardware `SIGILL` and `SIGSEGV` recovery, and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-job-control` | Verifies POSIX process groups, sessions, and job control ([ADR-0161](adr/0161-process-groups-sessions-and-job-control.md)): `setpgid`/`getpgid`/`setsid`/`getsid`, `setpgid` `EACCES` after `exec`, `tcgetpgrp`/`tcsetpgrp` (`EBADF`/`ENOTTY`, background `SIGTTOU`), process-group `kill` and `wait`, background console `read()` `SIGTTIN` stop, orphaned process group `SIGHUP`/`SIGCONT` and orphaned `EIO`, real UART `Ctrl-Z` (`SIGTSTP`) and `Ctrl-C` (`SIGINT`) delivered strictly to the foreground process group, init orphan reaping, and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-credentials` | Verifies POSIX credentials, permissions, and access control ([ADR-0162](adr/0162-posix-credentials-permissions-and-access-control.md)): real/effective/saved UID/GID and supplementary groups, `setuid`/`seteuid`/`setreuid`/`setgid`/`setgroups` drops and saved-ID restoration, `umask`, `chmod`/`fchmod`, `chown`/`fchown` (including `ISUID`/`ISGID` clearing), `access` real vs effective IDs, directory traversal/write/SGID/sticky-bit enforcement, real set-UID/set-GID `exec` elevation, cross-process `kill` authorization, and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-timers` | Verifies POSIX clocks, sleeps, interval timers, and process CPU clocks ([ADR-0163](adr/0163-posix-clocks-sleeps-and-interval-timers.md)): `clock_getres`/`clock_gettime`/`clock_settime` (`REALTIME`, `MONOTONIC`, `PROCESS_CPUTIME_ID`, `THREAD_CPUTIME_ID`, root authorization), relative and `TIMER_ABSTIME` `nanosleep`/`clock_nanosleep`, signal `EINTR` with remaining time, periodic `setitimer(ITIMER_REAL)` and `alarm` preservation across `exec` vs non-inheritance across `fork`, POSIX `timer_create`/`timer_settime`/`timer_gettime`/`timer_getoverrun`/`timer_delete` chronological expiration ordering, and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-termios` | Exercises console and PTY termios and all four `VMIN`/`VTIME` timed-read combinations, PTY paired I/O, cross-process `EINTR`, `TIOCSCTTY` and `/dev/tty`, foreground input and `SIGWINCH` signals, session hangup, background `SIGTTIN`/`SIGTTOU` (`TOSTOP`, mutating controls, `SIG_IGN` allow, orphaned `EIO`), software flow control (`IXON`/`tcflow`), `tcsendbreak`, and exact post-init resource restoration ([ADR-0168](adr/0168-posix-termios-noncanonical-modes-and-ptys.md), [ADR-0169](adr/0169-pty-controlling-sessions.md), [ADR-0170](adr/0170-pty-input-signal-delivery.md), [ADR-0171](adr/0171-terminal-background-control-sigwinch-and-flow.md)) |
| `cmake --workflow --preset test-qemu-pthread` | Verifies 1:1 kernel-scheduled POSIX threads and kernel futex synchronization (`<pthread.h>`, `<sched.h>`, [ADR-0177](adr/0177-posix-threads-and-synchronization.md), [ADR-0205](adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md)) using `/sbin/pthreadtest` (`tests/qemu/pthread_probe.c`, pure standard POSIX C): lifecycle (`pthread_create`/`join`/`exit`/`detach`), custom/guarded stacks, per-thread `errno`, `pthread_once`, generation-safe TLS keys and multi-pass destructors, `NORMAL`/`ERRORCHECK`/`RECURSIVE`/timed and `PTHREAD_PROCESS_SHARED` mutexes and condvars, producer/consumer ring buffer, writer-preferring rwlocks, multi-round barriers, spinlocks, cancellation + LIFO cleanup handlers during `pthread_cond_wait`, thread-aware blocking pipe I/O and sleeps, `pthread_sigmask`/`pthread_kill`, `pthread_atfork` + child thread reset, and exact post-init resource restoration |
| `cmake --workflow --preset test-qemu-sockets` | Verifies POSIX sockets and networking (`<sys/socket.h>`, `<sys/un.h>`, `<sys/uio.h>`, `<netinet/in.h>`, `<netinet/tcp.h>`, `<arpa/inet.h>`, `<netdb.h>`, [ADR-0178](adr/0178-posix-sockets-and-networking.md)) using `/sbin/socktest` (`tests/qemu/sockets_probe.c`, pure standard POSIX C): `AF_UNIX` `socketpair`, `S_IFSOCK` bound paths, `SCM_RIGHTS` FD passing across `fork` (`MSG_CMSG_CLOEXEC`, `MSG_CTRUNC`), `SO_PEERCRED`, `SOCK_DGRAM` `MSG_TRUNC`/`EMSGSIZE`, `AF_INET` loopback TCP (`SO_REUSEADDR`, `TCP_NODELAY`, nonblocking `EINPROGRESS`/`SO_ERROR`, 3 KiB streaming, half-close `shutdown`, `ECONNRESET`, `SIGPIPE`/`MSG_NOSIGNAL`, surviving `fork`+`exec` socket), UDP (`SO_RCVTIMEO`), `<arpa/inet.h>`/`<netdb.h>`, mixed `poll`/`select`, `EINTR` on blocked `accept`, multithreaded `<pthread.h>` TCP echo server/client, and exact post-init resource restoration |
| `cmake --workflow --preset test-qemu-ptrace-coredump` | Verifies process tracing, resource usage, CPU interval timers, and ELF64 core dumps (`<sys/ptrace.h>`, `<sys/resource.h>`, `<sys/times.h>`, `<sys/wait.h>`, [ADR-0183](adr/0183-process-tracing-resource-usage-and-core-dumps.md)) using `/sbin/ptracetest` (`tests/qemu/ptrace_coredump_probe.c`, pure standard POSIX C): `PTRACE_TRACEME` + `SIGSTOP` + real RISC-V64 `ebreak` (`SIGTRAP`) + `GETREGS`/`SETREGS`/`PEEKDATA`/`POKEDATA`/`CONT` + `exec` `SIGTRAP`, `PTRACE_ATTACH`/`DETACH`/`KILL`, negative authority (`self`/`pid 1`/`ESRCH`/unmapped `EIO`), tracer-exit auto-detach cleanup, cumulative `getrusage(SELF/CHILDREN)`/`times()`/`wait4()`, `ITIMER_VIRTUAL`/`ITIMER_PROF` (`SIGVTALRM`/`SIGPROF`), real `SIGSEGV` ELF64 `ET_CORE` (`PT_NOTE` `NT_PRSTATUS` + `PT_LOAD` stack sentinel) with `WCOREDUMP`, `RLIMIT_CORE = 0` suppression, symlink `O_NOFOLLOW` refusal, non-root `rlim_max` rejection, non-dumpable set-UID refusal, and exact post-init resource restoration |
| `cmake --workflow --preset test-qemu-shutdown` | Verifies production shutdown and live OpenSBI cold reboot (`<sys/reboot.h>`, `<unistd.h>` `sync()`, [ADR-0184](adr/0184-production-shutdown-and-reboot-policy.md)) using `/sbin/shutdowntest` (`tests/qemu/shutdown_probe.c`, pure standard POSIX C) and `tools/run_qemu_shutdown.py`: non-root `EPERM` rejection, invalid mode `EINVAL` rejection, `sync()`, orderly `RB_POWER_OFF` with graceful `SIGTERM` handler exit and `SIG_IGN` grace-timer -> `SIGKILL` escalation, VFS/TTY quiesce, OpenSBI `SBI_RESET_TYPE_SHUTDOWN` clean poweroff, plus live `RB_AUTOBOOT | RB_NOSYNC` triggering OpenSBI `SBI_RESET_TYPE_COLD_REBOOT` through a full second QEMU boot and clean second-boot poweroff |
| `cmake --workflow --preset test-qemu-sysinfo` | Verifies runnable-load accounting, 64-slot load history, and system-wide process/service inspection (`<sys/sysinfo.h>`, `<stdlib.h>` `getloadavg()`, `/bin/ps -e/-ef/-p/-o`, [ADR-0185](adr/0185-load-accounting-and-system-inspection.md)) using `/sbin/sysinfotest` (`tests/qemu/sysinfo_probe.c`, pure standard POSIX C): negative `EFAULT`/`EINVAL` validation, baseline `getloadinfo()`/`sysinfo()`, deterministic 2-child CPU load burst advancing `sample_count`, `history[]`, `current_runnable`, and `avg_1m`/`getloadavg()` and returning to baseline on exit, coherent `/bin/ps -e`/`-ef`/`-p 1 -o` listing live system services (`[vm]`, `[pm]`, `[tty]`, `[ramfs]`, `[vfs]`) alongside user processes, unchanged 0-arg `/bin/ps`, and exact post-init resource restoration |
| `cmake --workflow --preset test-qemu-smp` | Verifies multi-hart RISC-V64 SMP bring-up, synchronization, remote Sv39 TLB shootdowns, work-stealing scheduling, and 1:1 multi-hart kernel-scheduled POSIX threads ([ADR-0204](adr/0204-multi-hart-smp-microkernel-foundation.md), [ADR-0205](adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md)) on QEMU `virt -smp 4` using `/sbin/smptest` (`tests/qemu/smp_probe.c`, pure standard POSIX C): OpenSBI HSM secondary hart bring-up (`MICROS_SMP_READY harts=0x...04 online=0x...04`) from FDT `/cpus`, `sysconf(_SC_NPROCESSORS_CONF/_ONLN) == 4` and `getloadinfo().online_harts == 4`, true 4-hart parallel `MAP_SHARED` atomic barrier + 4000-handoff pure-spin ring ping-pong + 200,000 contended `amoadd` stress, concurrent `fork()` + COW store-fault + `mprotect()` remote Sv39 TLB shootdowns (`sbi_remote_sfence_vma`), cross-hart `setpriority()` + `SIGUSR1` + `SIGKILL` quiescing of a hot U-mode spinner, true 4-hart parallel in-process pthread pure-spin barrier + 4000-handoff ring + 200k `amoadd`, 4-hart kernel-futex mutex/barrier/semaphore + concurrent `malloc`/`free` + simultaneous demand-zero page faults + concurrent `VFS`/`PM` calls, multi-threaded `execve()` (failed `ENOENT` preserving siblings + successful `execve` terminating siblings), multi-threaded `setpriority()`/`SIGKILL`, `main()` `pthread_exit()` with live worker, and exact post-init resource restoration |
| `cmake --workflow --preset test-qemu-smp-sifive-u` | Boots the unmodified `riscv64-smp-test` kernel on QEMU `sifive_u -smp 5 -m 2G` (SiFive HiFive Unleashed FU540: E51 monitor core excluded, all 4 U54 Sv39 harts online, SiFive UART + PLIC, `2 GiB` physical RAM windowed to `1 GiB` = `0x40000` managed frames) and runs the full `/sbin/smptest` multi-hart SMP/pthread/TLB-shootdown suite ([ADR-0263](adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md)) |
| `cmake --workflow --preset test-qemu-board-image` | Packages `build/riscv64-smp-test/board-image/` via `tools/package_board_image.py` (verifying `llvm-objcopy -O binary` parity, the 64-byte RISC-V Linux `booti` v0.2 `RSC\x05` header, `extlinux/extlinux.conf`, `uEnv.txt`, `manifest.json`, and `SHA256SUMS`) and boots the **flat `micros.Image` binary** directly on both QEMU `virt -smp 4 -m 2G` and QEMU `sifive_u -smp 5 -m 2G` through `/sbin/smptest` ([ADR-0263](adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md)) |
| `cmake --workflow --preset test-qemu-net` | Verifies VirtIO-Net MMIO v2, isolated user-space `NET` TCP/IPv4/IPv6/RAW service, VFS delegation, and RFC 1035 DNS resolution ([ADR-0206](adr/0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md)) on QEMU `virt` (`-global virtio-mmio.force-legacy=false -netdev dgram|user -device virtio-net-device`) using `/sbin/nettest` (`tests/qemu/net_probe.c`, pure standard POSIX C) and deterministic Layer-2 peer `tools/qemu_smoke_net_peer.py` (plus real QEMU SLIRP `-netdev user --slirp` verification): `<net/if.h>` dynamic `lo`/`eth0`/`wg0`, real DHCPv4 lease acquisition (`10.0.2.16` verified via `getsockname()`), ARP + UDPv4 echo, TCPv4 3-way handshake/streaming/`poll`/half-close `shutdown(SHUT_WR)`/EOF/`ECONNREFUSED`, RFC 1035 UDP DNS A+AAAA `getaddrinfo()`/`getnameinfo()` + `EAI_NONAME`, IPv6 NDP + UDPv6 + TCPv6 + `::1` loopback + `IPV6_V6ONLY`/`IPV6_UNICAST_HOPS`, `SOCK_RAW` ICMPv4 (`IP_TTL`) and ICMPv6 pings + non-root `EPERM`, `AF_UNIX` coexistence, and exact post-init resource restoration (also verified under `-smp 4` and `-netdev user` SLIRP) |
| `cmake --workflow --preset test-qemu-shell-sifive-u` | Boots the **exact same `riscv64-shell-test` `kernel/micros.elf` binary** on QEMU `sifive_u -smp 2` (SiFive HiFive Unleashed FU540: E51 monitor core excluded, Boot HART 1, `sifive,uart0` at `0x10010000` IRQ 4, PLIC S-mode context 2, `1 MHz` timebase, zero VirtIO slots) via FDT discovery ([ADR-0260](adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md)) and verifies the complete interactive shell transcript (`echo`, `cat`, `ls`, `ps`, `exit`) and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-virtio-periph` | Verifies FDT-discovered modern VirtIO-MMIO v2 `virtio-rng` hardware entropy, `virtio-9p` (9P2000.L) host-guest directory sharing (`mount -t 9p`), and live `/proc/platform` FDT/VirtIO inventory ([ADR-0261](adr/0261-virtio-rng-virtio-9p-and-proc-platform.md)) on QEMU `virt` (`-device virtio-rng-device` + `-device virtio-9p-device,mount_tag=hostshare`) using `/sbin/virtioperiphtest` (`tests/qemu/virtio_periph_probe.c`) and host-side share verification (`tools/run_qemu_virtio_periph.py`): `/proc/platform` fields, `/dev/urandom` & `/dev/random` hardware RNG byte-counter growth, non-root `mount` `EPERM`, bidirectional host-guest read/create/write/`fsync`/`chmod`/`stat`/`mkdir`/nested/`symlink`/`readlink`/`truncate`/`rename`/`unlink`/`readdir`/`statvfs`/remount-`ro` `EROFS`/`umount`, host-filesystem byte-for-byte verification after exit, and exact post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-storage` | Verifies multi-disk secondary VirtIO-Blk, MBR + CRC32-verified GPT partition discovery, interoperable `FAT32` + VFAT LFN (`mount -t vfat`, `mkfs.vfat`), `ext2` Rev 0/1 (`mount -t ext2`, `mkfs.ext2`), and loopback storage ([ADR-0262](adr/0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md)) across two cold QEMU `virt` boots (`tools/run_qemu_storage.py`, `/sbin/storagetest` in `tests/qemu/storage_probe.c`): GPT `/dev/vda1` (host-seeded FAT32) + `/dev/vda2` (real Linux `mkfs.ext2` ext2), MBR `/dev/vdb1` + `/dev/vdb2` (formatted on-guest with `mkfs.vfat` & `mkfs.ext2`), `/dev/loop0` + MBR `/dev/loop0p1` (with `EBUSY` detach pinning), non-root `EPERM`/`EACCES`, whole-disk `EBUSY`, `ro`-remount `EROFS`, cross-reboot durability of LFNs/multi-cluster/indirect/hardlink/fast+slow symlinks/FIFOs, post-reboot host verification (`FAT1 == FAT2`, `FSInfo`, real Linux `e2fsck -fn` zero errors, `debugfs` payload verification), and exact post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-os-full` | Verifies the lifted application ELF (127 pages / 512 KiB), spawn (32 args / 32 envs), 11-service resilient bootstrap limits (`MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12`), standalone NetBSD 10 native `ext2` full-OS userland (`build-netbsd-os-test-image`, `netbsd-os-test-root.ext2.img`), live `DS`/`SCHED`/`RS` control plane (`/proc/services`), and host Clang/LLD RV64IMAC PIE/shared-library execution (`launcher`, `vm` + `VM_FILE`, `pm`, `tty`, `blk`, `vfs`, `mfs`, `net`, `ds`, `sched`, `rs`; unmodified NetBSD 10 `/lib/libedit.so.0` + interactive `/bin/sh` + 78 coreutils + `/lib/libz.so.1` + `bmake-20260912` [95 NetBSD `/bin` commands], standalone `/bin/mount`+`/bin/umount` [`user/mount/mount.c`], `/bin/ps`, retained `micros`-specific OS suites `/bin/nutils`, `/bin/tutils`, `4755` `/bin/autils`, `/bin/sshutils`, `/bin/dbgutils` totaling 169 `/bin` entries, `/lib/ld.so` from `lib/ldso/`, and host Clang/LLD precompiled RV64IMAC probes/libraries under `/usr/libexec/osfull/`; [ADR-0207](adr/0207-lifted-elf-spawn-limits-and-unified-os-image.md)..[ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) across two cold boots on 4-hart QEMU `virt -smp 4 -m 256M` with a shared persistent `64 MiB` native Linux `ext2` root disk (O(1) 512-slot MFS block cache, 512-vnode hashed VFS with `/dev` & `/proc`, `0600` `/etc/shadow`, `1777` sticky `/tmp`, verified by host `e2fsck -fn` 0 errors after both boots) and 5 pure user-space VirtIO devices: `/sbin/osfulltest` (4-hart SMP pthreads, persistent `MAP_SHARED` `mmap`+`msync` & `<ndbm.h>`, VirtIO-Net DNS/TCPv4/UDPv6/RAW ICMPv4, XSI `_XOPEN_UNIX` + `crypt()`, runtime `sysconf(_SC_SPAWN/_SC_IPV6/_SC_RAW_SOCKETS)`), interactive NetBSD 10 `/bin/sh` pipelines/redirections exercising `uname`, `ar`/`nm`/`strings`/`strip`, precompiled Clang/LLD RV64IMAC static archive `/usr/libexec/osfull/libcalc.a`, `-shared -fPIC` plugins `libplug.so`/`libfplug.so`/`libbase.so`/`libmid.so`, `dlhost`, IEEE-754 soft-float `fpcalc`, multi-threaded/networked/sysinfo `sdkapp`, and `dynapp`/`dynapp_norp`, multi-user authentication & privilege boundaries (`groupadd`, `useradd -m`, `passwd`, `su -`, `0600` `/etc/shadow`, sticky `/tmp`, persisted `login alice`, `userdel -r`), dual-stack IPv4/IPv6 `host`/`ping`/`nc`/`httpget`, live `httpd` and authenticated TCP-to-PTY `rlogind` (with NetBSD `libedit` `set -o emacs` VT100 editing + `fc -l` over live PTY), the `108`-file on-disk `/usr/include` SDK, live `/dev` & `/proc`, cross-service `RLIMIT_*` + `ulimit`, `ps -e` across all 10 runtime microkernel servers, `gzip`/`gunzip`/`zcat`/`tar`/`pax`/`sha256sum`/`base64`, `ls /bin | wc -l` (`169` entries), network namespaces + `veth` + L2 bridges + IPv4/IPv6 forwarding + stateful SNAT/DNAT, loopback & `MCRYPT1` ChaCha20-Poly1305 AEAD encrypted volumes, fine-grained BKL-free SMP locks (`/proc/lockstat` zero order violations and zero BKL acquisitions) + CPU affinity (`/bin/taskset`), OS containers + cgroups v2, elastic virtual memory (`128 MiB` VM pool, `48 MiB` concurrent RAM, `64/128 GiB` high-VA COW `fork`, `> 9 MiB` streaming PIE `bigpie.gz`, chunked swap + Clock reclaim + `mlock` + OOM), WireGuard L3 VPN (`wg0`), `pledge`/`unveil`/`NO_NEW_PRIVS` sandboxing (including PIE `LDSO_BOOTSTRAP` + irreversible `SEAL_LDSO`) + `sudo`/`visudo`, ChaCha20 ASLR + PIE `/lib/ld.so`, dynamic VFS mounts, `readelf`/`objdump`/`strace`/`mdb` DWARF v4 PIE + `ET_CORE`, `vmstat`/`perf`/`top`, SSH-2/SFTP v3, TLS 1.3 HTTPS + X.509v3 PKI, `RS`-supervised `syslogd` + `crontab`/`crond`, `chroot` + sticky protections, `mkfs.mfs`/`fsck.mfs` (with `dd conv=notrunc`), `#!` shebangs + `/etc/rc`, Stage N21 live 5-service core `RS` fault recovery (`BLK`/`TTY`/`MFS`/`NET`/`SCHED`) + dynamic `/sbin/virtio-rngd` + Stage N23.1 `RS` Live Update with SEF state transfer & automatic rollback ([ADR-0269](adr/0269-rs-live-update-sef-state-transfer-and-rollback.md)) + Stage N23.2 `goldfish-rtc`, `PCI` (`pcid`/`lspci`), and `MIB` (`mibd`/`sysctl`) services ([ADR-0270](adr/0270-independent-mib-pci-services-and-goldfish-rtc.md)), cold-reboot durability, and exact post-init resource baseline restoration |
| `cmake --workflow --preset test-qemu-os-full-core` | Parallel two-boot `core` domain shard of `test-qemu-os-full` (`--suite core`, Milestone 16) covering core kernel/service/VM/auth/container/recovery full-OS assertions (`tests/host/test_run_qemu_os_full.py`) with exact post-init zero-leak `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-os-full-net` | Parallel two-boot `net` domain shard of `test-qemu-os-full` (`--suite net`, Milestone 16) covering dual-stack IPv4/IPv6/DNS/HTTP/TLS/SSH/SFTP/WireGuard/netns/NAT full-OS assertions (`tests/host/test_run_qemu_os_full.py`) with exact post-init zero-leak `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-os-full-toolchain` | Parallel two-boot `toolchain` domain shard of `test-qemu-os-full` (`--suite toolchain`, Milestone 16) covering sysroot PIE/shared-library/ASLR/DWARF `mdb`/`strace`/`perf`/`vmstat`/`ldd` full-OS assertions (`tests/host/test_run_qemu_os_full.py`) with exact post-init zero-leak `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-ext2-root` | Two cold boots of the 4-hart 11-service full-POSIX OS directly on a Linux `mkfs.ext2 -b 4096 -N 4096 -d` root image (`tools/generate_ext2_root_image.py`, `tools/run_qemu_ext2_root.py`, Milestone 19.1): verifies auto-detected native `ext2` root in `servers/mfs/ext2_root.c` (`/proc/mounts` = `ext2 / ext2 rw 0 0`), 255-byte filenames and 256-byte rejection, >1024 simultaneous inodes (1050 files), hardlinks, fast + slow symlinks, cross-directory directory `mv`, 4 KiB VM swap (`mkswap`/`swapon`/`swapoff`), live RS hardware-fault `mfs` crash recovery with `REOPEN` + `REPIN_SWAP`, post-boot Linux `e2fsck -fn` (0 errors) and `debugfs` payload verification across both boots, and exact post-init resource baseline restoration |
| `cmake --workflow --preset test-qemu-nvme-ext2-root` | Two cold boots of the 4-hart 11-service full-POSIX OS directly on a QEMU `virt -device nvme` PCIe NVMe SSD (`lib/pcie/`, `lib/nvme/`, `servers/blk/`, `tools/run_qemu_ext2_root.py --nvme`, Milestone 19.3) with zero `virtio-blk-device`: verifies user-space PCIe ECAM enumeration, 64-bit BAR0 allocation into the FDT 32-bit MMIO aperture, NVMe Admin/I/O queues + multi-page PRP transfers, native `ext2` root persistence, live RS hardware-fault crash recovery of both `mfs` and `blk` (kernel `CC=0` DMA quiesce + warm BAR0 reuse + NVMe re-init), Linux `e2fsck -fn` (0 errors) + `debugfs` verification across both boots, and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-ahci-ext2-root` | Two cold boots of the 4-hart 11-service full-POSIX OS on zero-VirtIO QEMU `virt` PCIe (`ich9-ahci` SATA + `e1000` GbE + `qemu-xhci` USB 3.0 with `usb-kbd` and `usb-storage`, `tools/run_qemu_ext2_root.py --ahci`, Milestone 24.1 / ADR-0271): verifies collision-free BDF MMIO32 BAR allocation (`BAR5` + `BAR0`), native `ext2` root persistence over AHCI DMA, `Intel e1000` Ethernet over PLIC INTx (DHCPv4, ICMPv4/ICMPv6, DNS, TCP echo, HTTP), live RS hardware-fault crash recovery of `mfs`, `blk` (`GHC=AE\|HR`), and `net` (`CTRL=CTRL_RST`), least-privilege `/sbin/pcid` BAR0 delegation to dynamic `RS`-supervised `/sbin/xhcid` (`usb-kbd` `0627:0001` + `usb-storage` `46f4:0001` via `/sbin/lsusb`, non-root rescan rejection, SEF Live Update `lu_transfers=1`), Linux `e2fsck -fn` (0 errors) + `debugfs`, and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-fb-input-vt` | 4-hart 11-service full-POSIX OS on QEMU `virt` with PCIe `bochs-display,romfile=` (`1234:1111`), VirtIO-MMIO `virtio-keyboard-device` (`id=18`), and live host QMP socket (`tools/run_qemu_fb_input_vt.py`, Milestone 24.2 / ADR-0272): verifies multi-BAR `/sbin/pcid` BAR0+BAR2 delegation to dynamic `RS`-supervised `/sbin/fbd` (`640x400x32` + live `320x240x32` `FBIOPUT_VSCREENINFO` mode switch + `/dev/fb0` `pwrite`/`pread` verified via real host QMP `screendump` PPM RGB pixels), dynamic `/sbin/inputd` receiving real QMP `send-key` hardware events (`/dev/input/event0` `EVIOCGNAME` + 24-byte `struct input_event`), multi-VT `/dev/tty0..tty4` + hardware `Alt+F2` VT switch (`VT_WAITACTIVE`, `/sbin/chvt`, QMP `screendump` VT2 banner + glyph pixel redraw), non-root `EPERM` enforcement, flicker-free SEF Live Update of both `/sbin/fbd` and `/sbin/inputd` (`lu_transfers=1`), Linux `e2fsck -fn` (0 errors), and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-userfs` | 4-hart 11-service full-POSIX OS on QEMU `virt` (`tools/run_qemu_userfs.py`, Milestone 24.3 / ADR-0273): verifies simultaneous `RS` supervision and standard `/bin/mount` of all three decoupled user-space filesystem servers over the acyclic `/proc/fs_driver` bridge (`/sbin/iso9660d` ECMA-119 + Rock Ridge `NM`/`PX`/`SL` read-only + 5000-byte multi-chunk read + `EROFS`, `/sbin/memfsd` read-write in-memory POSIX FS + hardlinks/symlinks/rename/`EXDEV`/`cd`/`pwd`/`df`/`unveil` + compact SEF Live Update tree transfer `<= 4 KiB`, and `/sbin/ext2fsd` independent read-write Linux ext2 Rev 0/1 over POSIX `pread`/`pwrite`/`fsync` + open shell fd preserved across SEF Live Update + `kill -9` crash with `RS` automatic reincarnation & zero-remount reattach), non-root `EPERM` on `/proc/fs_driver`, Linux `e2fsck -fn` (0 errors) + `debugfs` verification on both root disk and extracted `ext2fsd` image, and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-sifive-u-ext2-root` | Two cold boots of the 4-U54-hart 11-service full-POSIX OS on QEMU `sifive_u` (`-smp 5`, zero VirtIO devices, `lib/spi/`, `lib/net_hw/`, `servers/blk/`, `servers/net/`, `tools/run_qemu_ext2_root.py --sifive-u`, Milestone 19.4): verifies user-space `sifive,spi0` SD/MMC native `ext2` root persistence, `cdns,macb` Cadence GEM Ethernet over PLIC IRQ 53 (DHCPv4, ICMPv4/ICMPv6 NDP multicast, DNS, TCP echo, HTTP), live RS hardware-fault crash recovery of `mfs`, `blk` (SPI CS quiesce + warm SD reset), and `net` (`NWCTRL=0` DMA quiesce + GEM re-init), Linux `e2fsck -fn` (0 errors) + `debugfs` verification across both boots, and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-sysroot-pie` | Cross-compiles a real RV64IMAC `-shared -fPIC` shared library (`libcalc.so`) and `-fPIE -pie` executable (`sysroot_probe`) using upstream Clang/LLD via `build/riscv64-os-full-test/sysroot/bin/micros-rv64-cc` (`include/posix/`, `include/bsd/`, `lib/bsd/`, `usr/lib/libc.so`, `usr/lib/crt0.o`, `lib/ldso/` `/lib/ld.so`, Milestones 21.1-22.1), installs them onto a native `ext2` root image, boots 4-hart QEMU `virt`, and verifies `DT_NEEDED` resolution, `DT_INIT_ARRAY` constructors, soft-float `<math.h>`, 4-hart `pthread_create`/`pthread_mutex`, `dlopen`/`dlsym`, `fts_open`/`fts_read`, `getopt_long`, `getprogname`/`errx`/`asprintf`/`strtonum`, `<sys/queue.h>`, `LC_C_LOCALE`, `SA_RESTART` + `siginterrupt`, `SIGINFO` default-ignore/`sig2str`/`str2sig`, atomic `lchmod`, `<libintl.h>` `.mo` catalogs + `Plural-Forms` + `*_l` + per-category isolation, remaining `<errno.h>` Base macros, `psignal`/`psiginfo`, `strftime_l`, `getsubopt`, `_POSIX_V8_*`/`_SC_V8_*`/`_CS_POSIX_V8_*`, `<netdb.h>` iterators, `e2fsck -fn` (0 errors), and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-upstream-pkgs` | Fetches and SHA-256-verifies unmodified upstream `zlib 1.3.1` (`third_party/zlib`), `Lua 5.4.7`, and `SQLite 3.49.1` via `ports/upstream.json` + `tools/fetch_upstream.py`, cross-compiles `/lib/libz.so.1`, `/bin/zlib_example`, `/bin/lua` (`-rdynamic`), `/lib/ltest.so`, `/lib/libsqlite3.so` (`SQLITE_THREADSAFE=1`, `FTS5`, `JSON1`), and `/bin/sqlite3` with upstream Clang/LLD via `micros-rv64-cc` (Milestone 21.2), and executes a two-boot 4-hart QEMU `virt` native `ext2` root test verifying zlib compression/gzio, Lua soft-float/coroutines/`pcall` (`_setjmp`/`_longjmp`)/`package.loadlib` dynamic C extension, SQLite ACID transactions + rollback + FTS5 + JSON1 + `PRAGMA integrity_check` persisted across cold reboot, `e2fsck -fn` (0 errors) after both boots, and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-netbsd-userland` | Fetches exact pinned unmodified **NetBSD 10** (`lib/libedit`, `lib/libterminfo` + `share/terminfo`, `lib/libcurses`, `external/bsd/bzip2`, `external/bsd/nvi`, `external/bsd/mdocml`, `bin/sh`, 78 `/bin` core utilities + `true`/`false`, and 20 `/usr/bin` terminal/developer utilities from `NetBSD/src` commit `867ccd5d`), **zlib 1.3.1**, and **NetBSD `bmake-20260912`** via `ports/upstream.json` + `tools/fetch_upstream.py`, cross-compiles `/lib/libedit.so.0`, `/lib/libterminfo.so.2` (`libtermcap.so.0`) + `/usr/share/misc/terminfo.cdb`, `/lib/libcurses.so.9`, `/lib/libbz2.so.1`, `/lib/libz.so.1`, full interactive `/bin/sh` (`-ledit`), `/bin/bmake`, standalone `/bin/mount`+`/bin/umount` (`user/mount/mount.c`), 78 NetBSD 10 `/bin` core utilities (`awk`/`nawk`..`yes`, with `/bin/less` linked `-lterminfo`, 95 NetBSD `/bin` commands, 169 total `/bin` entries), `/usr/bin/vi` (`ex`, `view`), `/usr/bin/mandoc` (`man`), 20 additional `/usr/bin` utilities (`tic`, `infocmp`, `tput`, `clear`, `tabs`, `bzip2`/`bunzip2`/`bzcat`, `yacc`, `flex`/`lex`, `bc`, `m4`, `column`, `ctags`, `flock`, `getopt`, `jot`, `lam`, `look`, `tsort`, `unvis`, `whereis`), and 14 authentic NetBSD 10 man pages under `/usr/share/man/man1/` as RV64IMAC soft-float PIEs/DSOs via `micros-rv64-cc`, assembles a standalone `64 MiB` native `ext2` root image directly from scratch via `tools/build_netbsd_os_image.py` (Milestones 22 & 25.1, [ADR-0267](adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md), [ADR-0268](adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)), and executes a two-boot 4-hart QEMU `virt` test verifying `/etc/rc` + `/bin/mount -a`, retained OS daemons/tools (`ps`, `free`, `ifconfig`, `readelf`), interactive `libedit` history/editing (`set -o emacs`/`fc -l`), full NetBSD coreutils, a multi-target `bmake` pipeline, `libterminfo.so.2` + `terminfo.cdb` (`tput`, `infocmp`, `tic`, `tabs`, `clear`), live PTY `libcurses.so.9` + full-screen interactive `vi` (`nvi`) editing persisted across cold reboot, `ex`, `bzip2`/`bunzip2`/`bzcat`, `bc`, `m4`, `yacc`, `flex`, `mandoc`/`man`, deterministic `flock` mutual exclusion, `tsort`/`column`/`ctags`/`getopt`/`jot`/`lam`/`look`/`unvis`/`whereis`, `bmake -q` incremental verification, `e2fsck -fn` (0 errors) after both boots, and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-pkg` | Two-boot 4-hart QEMU `virt` end-to-end verification of the NetBSD/MINIX 3-compatible binary package manager (`lib/pkg/`, `/sbin/pkg` hardlinked as `/sbin/{pkg_create,pkg_add,pkg_info,pkg_delete,pkg_admin,pkgin}`, `tools/run_qemu_pkg.py`, Milestone 25.2 / [ADR-0274](adr/0274-binary-package-management-and-pkgin.md)): packages real cross-compiled unmodified upstream RV64 binaries (`libsqlite3-3.49.1`, `sqlite3-3.49.1`, `lua-5.4.7`, `zlib-tools-1.3.1`, `pkgdemo-1.0`/`2.0`, plus tampered `pkgbad-1.0`) into `.tgz` archives with `pkg_summary.gz`, serves them inside the guest over live `RS`-supervised HTTP and CA-verified TLS 1.3 HTTPS `/bin/httpd`, and verifies `pkgin update/search/install/upgrade/remove/autoremove`, transitive dependency auto-install (`sqlite3` -> `libsqlite3`), direct `/usr/pkg/bin` execution of `lua` (+ dynamic `ltest.so`), `sqlite3` (`DT_RUNPATH=/usr/pkg/lib`), `zlib_example`, and `pkgdemo`, tampered `FILE_SHA256` rejection, non-root `EPERM` write enforcement + read-only query allowance, reverse-dependency `+REQUIRED_BY` deletion guard, on-target `pkg_create`/`pkg_info -X`/`pkg_add`/`pkg_admin check`/`pkg_delete`, cold-reboot persistence, `e2fsck -fn` (0 errors) after both boots, and exact `resources=baseline` restoration |
| `cmake --workflow --preset test-qemu-sv48-zicbom` | 4-hart QEMU `virt` verification of runtime-adaptive `Sv48` four-level paging and `Zicbom` hardware DMA cache maintenance (`tools/run_qemu_sv48_zicbom.py`, Milestone 26.1 / [ADR-0275](adr/0275-runtime-adaptive-sv48-and-zicbom-dma.md)): boots two cold sessions with `-cpu rv64,sv48=on,zicbom=on,cbom_blocksize=64` and PCIe NVMe `ext2` root verifying `MICROS_MMU_READY mode=sv48`, `/proc/platform` `mmu_mode : sv48` and `cbom_block_size : 64`, live `DEVICE_CONTROL_DMA_SYNC` (`cbo.clean`/`cbo.inval`/`cbo.flush`) across NVMe reads/writes and cold-reboot SHA-256 verification, followed by a third boot with `-cpu rv64,sv48=off,zicbom=off` verifying automatic `mode=sv39` and `cbom_block_size : 0` fallback, `e2fsck -fn` (0 errors), and `resources=baseline` |
| `cmake --workflow --preset test-qemu-aia-msix` | 4-hart QEMU `virt` verification of RISC-V `AIA` (`APLIC` + `IMSIC`) and PCIe `MSI-X` (`tools/run_qemu_aia_msix.py`, Milestone 26.2 / [ADR-0276](adr/0276-riscv-aia-aplic-imsic-and-pcie-msix.md)): boots two cold sessions with `-machine virt,aia=aplic-imsic` and PCIe NVMe `ext2` root verifying `irq_controller : aia-aplic-imsic`, wired console UART via `APLIC -> IMSIC`, live hardware NVMe PCIe `MSI-X` deliveries (`msi_active=1`, `msi_delivered > 0`) on a secondary hart, `BLK` crash + `RS` reincarnation re-allocating MSI-X cleanly, cold-reboot SHA-256 persistence, `e2fsck -fn` (0 errors), and `resources=baseline` |
| `cmake --workflow --preset test-qemu-posix-libc` | Verifies public POSIX headers (`include/posix/`) and freestanding POSIX libc (`lib/posix/`, [ADR-0164](adr/0164-public-posix-headers-and-freestanding-libc.md), [ADR-0167](adr/0167-posix-locale-regex-glob-databases-and-sysconf.md)) using unchanged standard POSIX C applications (`tests/qemu/posix_libc_probe.c` and `tests/qemu/posix_sysdb_probe.c`, zero `micros/*.h` includes): `malloc`/`calloc`/`realloc`/`free`, `mmap`/`mprotect`/`munmap`, `stdio`, `open`/`read`/`write`/`pipe`/`fcntl`/`stat`/`opendir`/`readdir`, `errno`, `fork`/`execvp`/`waitpid`/`kill`, `sigaction(SA_SIGINFO | SA_RESTART)`, `clock_gettime`/`nanosleep`/`timer_*`, `setenv`/`getenv`, `atexit`, `<locale.h>`, `<sys/utsname.h>`, `sysconf`/`pathconf`/`fpathconf`/`gethostname`, `<fnmatch.h>`, `<glob.h>`, `<regex.h>` (BRE/ERE with captures), `<pwd.h>`, `<grp.h>`, and post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-posix-conformance` | Verifies the unchanged dual-target representative POSIX.1-2024 multi-subsystem workload (`/sbin/conftest` from `tests/qemu/posix_conformance_workload.c`, zero `micros/*.h` includes and zero `__micros__` branches, also passing identically as the host ASan/UBSan `posix-conformance-workload` CTest; [ADR-0188](adr/0188-posix-2024-conformance-matrix-and-workload-gate.md)): multithreaded `<pthread.h>` `AF_INET` loopback TCP + pipe service with `poll()` and `SIGPIPE` isolation, multiprocess COW `fork()` + `shm_open()`/`MAP_SHARED` `mmap()` + named `<semaphore.h>` + cross-process `fcntl(F_SETLKW)` record locks + `getrusage(RUSAGE_CHILDREN)`, `<mqueue.h>` priority queue round-trip, `<regex.h>`/`<fnmatch.h>`, `CLOCK_MONOTONIC`/`nanosleep`, compile-time `_POSIX_*` vs runtime `sysconf(_SC_*)` consistency across all claimed and unclaimed options, and exact post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-dlfcn` | Verifies the POSIX.1-2024 dynamic linker (`<dlfcn.h>`, [ADR-0189](adr/0189-posix-dynamic-linker-dlfcn.md), [ADR-0202](adr/0202-posix-2024-service-runtime-issue8-interfaces.md)) using `/sbin/dltest` (`tests/qemu/dlfcn_probe.c`, pure standard POSIX C17) loading real Clang/LLD `-fPIC -shared` RISC-V64 `.so` libraries (`/lib/libdl_a.so`, `/lib/libdl_b.so`, `/lib/libdl_override.so`) over W^X Sv39 dynamic VM pages with RELRO and `fence.i`: `DT_NEEDED` recursive loading, dependency-first `DT_INIT_ARRAY` constructors, PLT/GOT cross-library and libc calls, `RTLD_LOCAL` isolation and `RTLD_GLOBAL` promotion with `(dev, ino)` deduplication, `RTLD_DEFAULT`/`RTLD_NEXT` symbol interposition, `dladdr()`/`Dl_info_t` reverse lookup, thread-local `dlerror()`, reverse-order `DT_FINI_ARRAY` destructors on `dlclose()`, stale-handle rejection, and exact post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-math` | Verifies IEEE-754 binary32/binary64 soft-float arithmetic, per-thread `<fenv.h>`, `<math.h>`, `strtod`/`strtof`/`strtold`/`atof`, `snprintf` `%f`/`%F`/`%e`/`%E`/`%g`/`%G`/`%a`/`%A` ([ADR-0190](adr/0190-posix-math-fenv-and-ieee754-softfp.md)), RV64 float/UTF-8 `*scanf`, `getdelim`, `open_memstream` `EMFILE` ([ADR-0200](adr/0200-complete-posix-stdio-scanf-memstreams.md)), and Issue 8 Base headers and libc utilities (`<endian.h>`, `<sys/endian.h>`, `<uchar.h>`, `<nl_types.h>`, `<monetary.h>`, `<net/if.h>`, `<tar.h>`, `<cpio.h>`, `<tgmath.h>`, `realpath`, `mkstemp`/`mkostemp`/`mkdtemp`, `confstr`, `getentropy`, `strlcpy`/`strlcat`, `memmem`, `stpcpy`/`stpncpy`, `strsignal`, `sig2str`/`str2sig`, `memccpy`, `strcoll`/`strxfrm`, `reallocarray`, `qsort_r`, `posix_memalign`/`aligned_alloc`, `at_quick_exit`/`quick_exit`, `scandir`/`alphasort`, [ADR-0201](adr/0201-posix-2024-issue8-headers-utilities-and-complete-conformance.md)) on RV64IMAC using `/sbin/mathtest` (`tests/qemu/math_fenv_probe.c`, pure standard POSIX C17) with exact post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-rt-signals` | Verifies POSIX.1-2024 realtime signals (`SIGRTMIN..SIGRTMAX`, `sigqueue`, `sigpending`, `sigwait`, `sigwaitinfo`, `sigtimedwait`, `SA_SIGINFO`), `SIGEV_THREAD` for POSIX timers and message queues, robust mutexes (`PTHREAD_MUTEX_ROBUST`, `EOWNERDEAD`, `ENOTRECOVERABLE`, `pthread_mutex_consistent`), `system()`/`popen()`/`pclose()` ([ADR-0191](adr/0191-posix-realtime-signals-sigev-thread-robust-mutex-and-shell-libc.md)), `<setjmp.h>`/`<wordexp.h>` ([ADR-0199](adr/0199-nonlocal-jumps-and-word-expansion.md)), and service/runtime Issue 8 Base interfaces (`F_OFD_*` OFD locks, `MSG_CMSG_CLOFORK`, `posix_getdents`/`struct posix_dent`, `fexecve`, `waitid`/`WNOWAIT`/`CLD_*`, `getres*id`/`setres*id`, `O_TTY_INIT`, `posix_close`, [ADR-0202](adr/0202-posix-2024-service-runtime-issue8-interfaces.md)) using `/sbin/rttest` (`tests/qemu/rt_signals_probe.c`, pure standard POSIX C17) with exact post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-aio` | Verifies POSIX.1-2024 Asynchronous I/O (`<aio.h>`: `aio_read`, `aio_write`, `aio_fsync(O_SYNC)`, `aio_error`, `aio_return`, `aio_cancel`, `aio_suspend`, `lio_listio` `LIO_WAIT`/`LIO_NOWAIT`, `SIGEV_SIGNAL` `SI_ASYNCIO`, `SIGEV_THREAD`, `O_APPEND`, concurrent pipe I/O, and `fork()` reset) ([ADR-0192](adr/0192-posix-asynchronous-io.md)) and `<wchar.h>` wide formatted I/O (`fwprintf`/`wprintf`/`vfwprintf`/`vwprintf`, `fwscanf`/`wscanf`/`swscanf`/`vfwscanf`/`vwscanf`/`vswscanf`, `open_wmemstream`, `wcscoll_l`/`wcsxfrm_l`/`wcscasecmp_l`/`wcsncasecmp_l`) using `/sbin/aiotest` (`tests/qemu/aio_probe.c`, pure standard POSIX C17) with exact post-init resource baseline equality |
| `cmake --workflow --preset test-qemu-vm-ready-early` | Exact pre-handoff readiness rejection |
| `cmake --workflow --preset test-qemu-vm-self-fault` | Running-phase VM fault and fatal bootstrap ordering |
| `cmake --workflow --preset test-qemu-vm-self-fault-sealed` | Sealed-phase VM fault without revived bootstrap failure |
| `cmake --workflow --preset test-qemu-bootstrap-ready-timeout` | Guest-owned missing-ready deadline |
| `cmake --workflow --preset test-qemu-bootstrap-manifest-panic` | Invalid manifest rejection before publication |
| `cmake --workflow --preset test-qemu-ipc` | Blocking, tokens, notify, deadlock, close and baseline restoration |
| `cmake --workflow --preset test-qemu-ipc-ecall-core` | Real trap routing, guard commit/rollback and registers |
| `cmake --workflow --preset test-qemu-ipc-syscall` | Complete six-operation cross-address-space acceptance and actual selected syscall/completion work |
| `cmake --workflow --preset test-qemu-ipc-async` | Asynchronous and nonblocking microkernel IPC gate ([ADR-0180](adr/0180-asynchronous-and-nonblocking-microkernel-ipc.md)): four isolated Sv39 U-mode processes verifying `SENDNB` (operation 21: immediate wake, `WOULD_BLOCK`, `UNAUTHORIZED`, `ARGUMENT`, `MEMORY_FAULT`, `DEAD_ENDPOINT`), `SENDA` (operation 22: immediate wake with strict priority preemption, mixed batch, `DONT_QUEUE`, `CAPACITY` backpressure, `CANCEL`/`CANCEL_DEST`, unauthorized/stale/foreign handle rejection, `STATUS`), notification-over-async FIFO precedence, selective source receive, `REPLY_RECEIVE` async pop, endpoint-close reclamation, and exact frame/object baseline cleanup |
| `cmake --workflow --preset test-qemu-ipc-filter` | Receiver-owned IPC blacklist/whitelist filter and timed selective receive gate ([ADR-0181](adr/0181-receiver-owned-ipc-filters-and-timed-receive.md)): four isolated Sv39 U-mode processes (`RS`, `PEER`, `NOISE`, `UNPRIV`) verifying `IPC_FILTER` (operation 23: `UNAUTHORIZED` rejection across all 5 commands, argument/alignment/Sv39 `MEMORY_FAULT`/mixed-mode `STATE`/`CAPACITY` limits), blacklist and whitelist chains across `SEND`, `SENDNB`, `SENDA`, and `NOTIFY`, unfiltered `REPLY` bypass, `micros_runtime_receive_timed()` timely match and real hardware-timer `TIMED_OUT` (-14) expiry with zero lost noise messages, endpoint-close filter/alarm reclamation, and exact frame/object baseline cleanup |
| `cmake --workflow --preset test-qemu-grant-ext` | Delegated, wildcard, fault-marked, and vectored grant gate ([ADR-0182](adr/0182-delegated-wildcard-fault-marked-and-vectored-grants.md)): four isolated Sv39 U-mode processes (`OWNER`, `DELEGATOR`, `TRUSTED`, `WORKER`) verifying `GRANT_EXT` (operation 24: `GRANT_MAGIC` and `GRANT_WILDCARD` privilege enforcement, alignment/Sv39 `MEMORY_FAULT` checks, indirect delegation with permission/sub-range narrowing, depth-5 pass, depth-6 `STATE`, 2-node cycle `STATE`, trusted `MAGIC` and `ANY` wildcard grants with self-copy prevention, real Sv39 unmapped/read-only `CPF_TRY` remote-fault marking with local-fault anti-spoof isolation and `REVOKE_FAULTED` = 1 vs clean 0, full 4-entry and partial-progress `VSAFECOPY` batches, endpoint-close reclamation, and exact frame/object baseline cleanup) |
| `cmake --workflow --preset test-qemu-ipc-syscall-panic` | Revoked accepted receive mapping fails before return commit |
| `cmake --workflow --preset test-qemu-nested-trap` | Per-hart emergency-stack route |
| `cmake --workflow --preset test-qemu-frame-ownership` | Typed generation authority and failure-atomic handoff |
| `cmake --workflow --preset test-qemu-user-address-space` | Isolation, selected paths, release/rollback and complete cleanup |
| `cmake --workflow --preset test-qemu-address-space-handoff` | Wired/index obligations and handed-off grant/return behavior |
| `cmake --workflow --preset test-qemu-user-execution` | Real U-mode round trip, isolation, registers and stack ownership |
| `cmake --workflow --preset test-qemu-scheduler` | Queue/accounting/preemption/idle behavior and exact common-return work witnesses |
| `cmake --workflow --preset test-qemu-scheduler-invalid-outgoing` | Invalid outgoing context panics before plan mutation |
| `cmake --workflow --preset test-qemu-scheduler-invalid-next` | Invalid selected context panics before plan mutation |

## Integration tests

Before every participating service is dependency-ready, use a native protocol/
transition model without pulling a successor into the task. The first
applicable PR or milestone where all peers exist requires real QEMU
integration. Keep generation/permission failures, rollback and cleanup at
their actual authority boundaries.

| Boundary | Required evidence and detailed contract |
| --- | --- |
| Bootstrap and VM | Exact manifest/profile release, ready ordering, irreversible wired handoff, early-ready rejection, running/sealed VM fault classification and launcher sealing: [ADR-0043](adr/0043-static-bootstrap-launcher.md), [ADR-0045](adr/0045-static-vm-bootstrap-and-handoff.md) |
| PM | Hidden reservation, stale generations/tokens, byte-preserving rejection, reverse rollback, exit/zombie/wait/reparenting; the initial empty reserve/abort fixture is not successful spawn: [ADR-0046](adr/0046-pm-process-lifecycle-and-spawn-metadata.md), [coordinator](architecture/pm-spawn-coordinator.md) |
| TTY | Console begin -> exact VM mapping -> release -> commit -> ready, one unextended guest deadline, retained source-10 claim and explicit completion, grant-backed canonical input/output and physical drain: [ADR-0047](adr/0047-tty-console-handoff-and-serial-protocol.md) |
| RAMFS | Seed/ELF budget, mount, generation-safe namespace, sparse grant-backed I/O, complete-record cursor, balanced references and zero live grants: [ADR-0048](adr/0048-ramfs-service-and-vfs-filesystem-protocol.md) |
| VFS | Process/descriptor/open-file/vnode ownership, preflight before consuming reads, independent grant hops, translated directory records, asynchronous TTY completion/cancel/retry and resource cleanup: [ADR-0049](adr/0049-vfs-service-and-application-io-protocol.md) |
| Executable lifecycle | Real PM/VFS/VM/kernel forward and reverse transactions, prepared mapping seal, lower-priority activation, source-only exit detach, release and wait: [ADR-0050](adr/0050-post-handoff-elf-spawn.md), [integration map](architecture/elf-spawn-integration.md) |
| VM scratch preemption | Real timer switch to another root, inactive scratch validity, ASID-zero reactivation, commit and exact stale-load page fault: [ADR-0050](adr/0050-post-handoff-elf-spawn.md) |
| Application runtime | Checked ELF, canonical argv/env/auxv, independent startup bytes, non-result registers and normal-return PM exit: [runtime map](architecture/application-runtime.md) |
| Complete validators | Retain boundary/corruption and Clang-AST work-shape controls, including every inactive field, exact bitmap bounds and count domination: [ADR-0076](adr/0076-bounded-complete-frame-ownership-validation.md), [ADR-0077](adr/0077-bounded-complete-vm-boot-database-validation.md), [valid VM cases](adr/0078-valid-vm-boot-database-boundary-evidence.md) |

The actual current VM boot object has twelve-address-space capacity and
364,864 bytes ([ADR-0223](adr/0223-unified-11-service-resilient-control-plane.md));
the service configuration is 160 bytes and the boot manifests have six
(RAMFS), seven (MFS or NET), or eleven (unified full-OS) active services.
Earlier six-, seven-, and eight-slot sizes are historical, not alternative
accepted current layouts.

Serial input is driven by exact ready lines/prompts, never sleeps.
Unrelated workflows keep stdin disconnected. Guests retain their own
readiness deadlines and the host absolute timeout. Timeout, premature exit,
an unexpected host kill, or a pass marker without the required final boundary
is failure. `test-qemu-mfs` explicitly accepts only its own first-boot kill
after the complete durable-cut marker; the recovery boot must shut down cleanly.

## End-to-end tests

The v0.1 shell MVP end-to-end gate (`cmake --workflow --preset test-qemu-shell`)
boots the full six-service image into production `/sbin/init` and interactive
`/bin/sh` over the real TTY/VFS serial console and verifies:

1. versioned init and shell readiness markers;
2. `echo hello micros`;
3. `cat /etc/motd` from seeded RAMFS;
4. `ls /bin` sorted directory output;
5. `ps` application process snapshot;
6. `exit`, shell reaping, post-init resource-baseline equality, bounded TTY
   drain, and clean SBI shutdown.

The Milestone 7 Node-R DS integration gate
(`cmake --workflow --preset test-qemu-ds`) boots a seven-service image with
production `micros-ds-service.elf` and independent controller and subscriber
peers, verifying dynamic endpoint/memory publication, exact-direction grants,
ownership isolation, asynchronous kernel notification delivery, `REPLACE_OWNER`
stale-endpoint invalidation, `PURGE_OWNER` cleanup, zero leaked grants, and
clean SBI shutdown.

The Milestone 7 Node-S SCHED integration gate
(`cmake --workflow --preset test-qemu-sched`) boots a seven-service image with
production `micros-ds-service.elf` and `micros-sched-service.elf`, verifying
dynamic `"service.sched"` publication and discovery through DS, kernel
`SCHED_CONTROL` and IPC authorization enforcement, policy takeover (`START`),
real timer-driven `RTS_NO_QUANTUM` notification with priority decay and quantum
renewal, `SET_NICE`, periodic `BALANCE` priority promotion, `STOP` release back
to kernel round-robin, scheduler/IPC/grant/bootstrap validation, and clean SBI
shutdown.

The Milestone 7 Node-T RS integration gate
(`cmake --workflow --preset test-qemu-rs`) boots a seven-service image with
production `micros-ds-service.elf`, `micros-sched-service.elf`, and
`micros-rs-service.elf` alongside controller (`PM`) and dependency (`VFS`) peers,
dynamically spawning and reaping four real RISC-V64 `APPLICATION` worker
processes through `PM_CONTROL` + `VM_CONTROL` to verify DS `"service.sched"` /
`"service.rs"` discovery, real endpoint rotation and stale-endpoint rejection,
`SCHED` policy transfer across crashes, `PRESERVE` vs `DISCARD` recovery
contracts, heartbeat watchdog timeout detection, bounded crash-loop `FAILED`
transitions, asynchronous DS + RS kernel notifications, zero RS kernel
operations, zero leaked grants or dynamic processes, and clean SBI shutdown.

The Milestone 8 VirtIO block persistence gate
(`cmake --workflow --preset test-qemu-blk`) boots a five-service image
(`bootstrap-launcher`, `vm`, `pm` client, `ds`, `blk`) twice against the same
256 KiB raw VirtIO-MMIO v2 backing disk image: Boot 1 verifies DS discovery,
user-space `DEVICE_CONTROL` authorization enforcement, 20-block dirty LRU eviction, unaligned
multi-block FUA writes, and explicit `FLUSH` barriers; Boot 2 cold-boots a
fresh QEMU VM on the same disk file and verifies byte-exact reboot durability,
cache hits, out-of-range LBA rejection, exact-direction grant enforcement,
sealed bootstrap integrity, zero leaked grants, and clean SBI shutdown.

`mfs-core` tests the service protocol, references, sparse I/O, metadata, and
locks. `mfs-model` additionally interrupts a cross-directory rename at each
write/flush boundary and checks a seeded mixed file model across cold mounts.
`test-qemu-mfs` uses a six-service image (`launcher`, `VM`, `PM` test client,
`DS`, `BLK`, `MFS`). Its first guest leaves an open-unlinked inode on a dirty
volume; the recovery boot checks reclaimed inode and block counts, byte-exact
direct/indirect data, metadata, then a clean remount.

Later POSIX work may use differential tests against MINIX or another reference
system. Differential tests compare documented results, return values, and
`errno`; they do not require identical scheduling or IPC traces.

## POSIX conformance evidence

[ADR-0081](adr/0081-complete-posix-compatible-system-goal.md) and
[ADR-0188](adr/0188-posix-2024-conformance-matrix-and-workload-gate.md) govern
the versioned [POSIX.1-2024 capability matrix](conformance/posix-2024-capability-matrix.md)
([JSON source](conformance/posix-2024-capability-matrix.json)).
`tools/check_posix_conformance.py` and `tests/host/test_check_posix_conformance.py`
enforce on every fast host test run that every claimed row maps to Accepted
ADRs, real `include/posix/` headers and declared symbols, matching `<unistd.h>`
`_POSIX_*` / `sysconf(_SC_*)` definitions, live CTests and RISC-V64 QEMU
workflows, zero private-header leaks across pure-POSIX targets, and honest
ADR-0081 classification (`SOM-28` cannot claim complete conformance while any
`not_yet_implemented` mandatory Base row or option `subprofile_gaps` remain).
With all mandatory Base gaps closed (`NYI-01`..`NYI-16`), zero
`not_yet_implemented` rows remain (`conformance_scope: "posix_2024_complete"`,
`SOM-28: "complete"`), while unclaimed optional/XSI option groups, normative
ISO C conditional surfaces, and future platform extensions remain enumerated
explicitly rather than hidden.

The unchanged representative C17 workload (`tests/qemu/posix_conformance_workload.c`)
executes identically under host ASan/UBSan (`posix-conformance-workload`) and
RISC-V64 QEMU (`test-qemu-posix-conformance`), verifying POSIX.1-2024
conformance alongside the
[staged-omission manifest](research/posix-staged-omission-manifest.md).

## Machine-readable output

Test images emit TAP-compatible serial output:

```text
TAP version 13
ok 1 - user cannot read a supervisor page
ok 2 - stale endpoint is rejected
not ok 3 - write-only grant accepted a read
```

Boot and service diagnostics use stable event names plus human-readable data.
The host harness must distinguish:

- successful completion;
- explicit test failure;
- kernel panic;
- unexpected QEMU exit;
- timeout.

QEMU exits through a documented test-only mechanism or SBI system reset after
the final result is flushed.

## Assertions and observability

Debug assertions and explicit diagnostics verify the invariants below.
Selected ordinary-path checks and complete-audit boundaries follow their
Accepted subsystem contracts; this does not restore global scans to every
operation:

- run-queue and IPC-queue membership;
- process/thread ownership and hart-local current-thread state;
- process state transitions;
- endpoint slot/generation consistency;
- physical frame ownership and reference counts;
- disjoint kernel and VM frame pools;
- grant owner, grantee, permission, offset, and lifetime;
- request/reply identifier matching;
- one-shot reply-token lifetime;
- VFS descriptor and RAMFS inode reference counts.

An invariant failure stops immediately. Panic output includes at least:

- build identifier;
- hart and privilege state;
- exception cause and fault address;
- program counter and stack pointer;
- current process slot and endpoint;
- current IPC peer and message type where applicable;
- source file and line for explicit assertions.

Broad catches, silent retries, and success-shaped fallback results are not
acceptable.

## Sanitizers, fuzzing, and static checks

Native tests should use compiler warnings as errors and support ASan and UBSan.
Freestanding target builds use only sanitizer checks that are explicitly
supported without a hosted runtime.

Host fuzz targets should cover:

- ELF parsing;
- protocol decoders;
- path parsing;
- RAMFS image parsing;
- IPC and grant transition sequences.

Static analysis is introduced only when its configuration is reproducible and
its findings are actionable. A large unaudited warning baseline is not an
acceptable substitute for enforcement.

## Pull request gate

Each implementation pull request must provide:

- native tests for portable logic;
- QEMU coverage for changed privilege or hardware behavior;
- native protocol/transition coverage for changed cross-service behavior when
  a peer is not yet dependency-ready;
- QEMU integration coverage in the first applicable pull request where all
  participating services exist;
- explicit negative tests for permissions and invalid input;
- updated documentation when an interface or invariant changes.

Pure documentation changes run the documented documentation/structure and
diff checks. They do not require native suites, target builds or invented
runtime Reds. Exact current author evidence and independent review remain
mandatory at the applicable phase.
