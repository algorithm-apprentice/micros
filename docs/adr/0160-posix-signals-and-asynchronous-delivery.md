# ADR-0160: POSIX Signals and Asynchronous Delivery

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 9 (POSIX system semantics - SOM-09)
- Related ADRs: [ADR-0081](0081-complete-posix-compatible-system-goal.md), [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md), [ADR-0155](0155-dynamic-vm-regions-and-user-page-faults.md), [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md), [ADR-0157](0157-transactional-exec-image-replacement.md), [ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md), [ADR-0159](0159-vfs-namespace-mutations-and-named-fifos.md)

## Context

`micros` now supports dynamic VM regions and page faults (ADR-0155), POSIX
shared descriptors and pipes (ADR-0156), transactional `exec` (ADR-0157),
copy-on-write `fork` (ADR-0158), and VFS namespace mutations and named FIFOs
(ADR-0159). Under the [staged-omission manifest](../research/posix-staged-omission-manifest.md),
the next foundational POSIX system mechanism is `SOM-09`: signals and
asynchronous delivery.

Today, hardware faults terminate applications fatally with no signal state,
masks, handlers, `kill`, `sigaction`, `sigprocmask`, `sigsuspend`, `SIGCHLD`,
stop/continue job-control signals, or `EINTR` interruption of blocking PM and
VFS operations.

## Decision

Keep all POSIX signal policy inside PM while adding the minimal,
generation-safe kernel mechanism needed to stage user signal frames, restore
architectural user context on `sigreturn`, stop/continue threads, force-stop
asynchronously killed applications for teardown, and forward non-page-fault
application exceptions to PM.

### 1. Signal Numbers, Masks, and Default Actions (`include/micros/signal.h`)

- Standard POSIX signals `1..31` are represented in a 64-bit signal mask
  (`MICROS_SIGNAL_BIT(sig) = UINT64_C(1) << ((sig) - 1)`), reserving bits
  `31..63` as zero for future real-time signals without an ABI break.
- `MICROS_SIGKILL` (`9`) and `MICROS_SIGSTOP` (`19`) form
  `MICROS_SIGNAL_UNCATCHABLE_MASK`; they cannot be caught, ignored, or blocked.
- Default actions follow POSIX:
  - Ignore: `SIGCHLD` (`17`), `SIGURG` (`23`), and `SIGCONT` (`18`) when running.
  - Stop: `SIGSTOP` (`19`), `SIGTSTP` (`20`), `SIGTTIN` (`21`), `SIGTTOU` (`22`).
  - Continue: `SIGCONT` (`18`) resumes a stopped process immediately (even if
    blocked or ignored) before any caught `SIGCONT` handler runs.
  - Terminate: all other signals `1..31` (including `SIGHUP`, `SIGINT`,
    `SIGQUIT`, `SIGILL`, `SIGTRAP`, `SIGABRT`, `SIGBUS`, `SIGFPE`, `SIGKILL`,
    `SIGUSR1`, `SIGSEGV`, `SIGUSR2`, `SIGPIPE`, `SIGALRM`, `SIGTERM`).
- `sigaction` dispositions are `MICROS_SIG_DFL` (`0`), `MICROS_SIG_IGN` (`1`),
  and `MICROS_SIG_CATCH` (`2`), with defined flags `MICROS_SA_NODEFER` (`0x01`),
  `MICROS_SA_RESETHAND` (`0x02`), and `MICROS_SA_NOCLDSTOP` (`0x04`).

### 2. Minimal Kernel Mechanism (`kernel/pm/`, `kernel/scheduler/`, `kernel/trap/`)

- **Stop state**: Add `MICROS_THREAD_RTS_SIGNAL_STOP` (`0x00000080`) to
  `struct micros_thread.runtime_flags`. Setting or clearing this flag reuses
  existing scheduler ready-queue transitions without colliding with
  `MICROS_THREAD_RTS_INACTIVE` or `MICROS_THREAD_RTS_PAGEFAULT`.
- **Kernel signal frame ABI**: Define 16-byte aligned `struct micros_signal_frame`
  (`304` bytes) holding `magic` (`MICROS_SIGNAL_FRAME_MAGIC`), `version` (`1`),
  `signo`, `saved_mask`, `flags`, and the full `struct micros_user_context`
  (`33` 64-bit architectural registers).
- **Deferred user-return frame delivery**: Each `struct micros_thread` carries
  `signal_frame_pending` and a 32-byte `struct micros_pm_signal_delivery`.
  Inside `kernel/scheduler/scheduler_return.c`, immediately after
  `scheduler_runtime_commit_completion_or_panic` flushes any pending IPC
  completion into the thread's buffer and `a0`, if `signal_frame_pending` is
  set:
  - The kernel computes `frame_sp = (sp - sizeof(struct micros_signal_frame)) & ~15ULL`,
    translates `[frame_sp, frame_sp + sizeof(struct micros_signal_frame))` in
    the target Sv39 address space with write permission, writes the complete
    `struct micros_signal_frame`, and redirects `user_context` to
    `sepc = handler_pc`, `ra = restorer_pc`, `sp = frame_sp`, `a0 = signo`,
    `a1 = frame_sp`, `a2 = 0`.
  - If the user stack range is unmapped or not writable, the kernel never
    panics: it clears `signal_frame_pending`, marks the thread fault-killed
    (`MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE`), enqueues a
    PM fault exit (`MICROS_EXCEPTION_STORE_PAGE_FAULT`), and re-runs
    scheduler selection.
- **PM-only `PM_CONTROL` commands** (exact PM profile/endpoint gated):
  - `MICROS_PM_CONTROL_SIGNAL_STAGE` (`13`): stage one `struct micros_pm_signal_delivery`
    on an active application thread (also allowed to clear a `PM_CLAIMED` fault
    record and wake `PAGEFAULT | INACTIVE` when delivering a caught fault signal
    such as `SIGSEGV` or `SIGILL`). Rejects threads currently queued in
    `IPC_SEND` to PM or mid-flight in an unclaimed VM page fault with
    `MICROS_SYSCALL_ABI_STATE` so async signals stay pending until safe delivery.
    Deferred signal-frame push requires a resident private writable stack page
    (the static stack page is always eagerly copied as private writable on
    `fork`); if `[frame_sp, frame_sp + 304)` is unmapped or non-writable, the
    kernel enqueues `MICROS_FAULT_CAUSE_SIGNAL_STACK` onto PM's fault-exit queue
    and PM unconditionally terminates the process with `MICROS_SIGSEGV` so a
    corrupt stack with `SA_NODEFER` cannot livelock.
  - `MICROS_PM_CONTROL_SIGNAL_RETURN` (`14`): validate a caller blocked in
    `IPC_REPLY` to PM, read and validate `struct micros_signal_frame` from
    `frame_sp` in the caller's Sv39 address space, force canonical user
    `sstatus`, restore `user_context`, clear `IPC_REPLY` to make the thread
    runnable, and write `saved_mask` to PM's output buffer. Rejecting a bad
    frame returns `MICROS_SYSCALL_ABI_MEMORY_FAULT` or `ARGUMENT` so PM
    terminates non-init callers with `SIGSEGV` (or replies
    `MICROS_PM_RESULT_MALFORMED` to PID 1).
  - `MICROS_PM_CONTROL_SIGNAL_STOP` (`15`): set (`1`) or clear (`0`)
    `MICROS_THREAD_RTS_SIGNAL_STOP` on an active application thread.
  - `MICROS_PM_CONTROL_KILL_BEGIN` (`16`): asynchronously stop an active
    application thread (whether runnable, stopped, in `IPC_REPLY` to a non-VM
    service, or `PM_CLAIMED` fault; rejecting threads queued in `IPC_SEND` or
    `IPC_RECEIVE`, waiting on VM, or mid-flight in a VM page fault with
    `MICROS_SYSCALL_ABI_STATE`, and marking in-flight VM page faults
    `MICROS_VM_FAULT_FLAG_KILL_PENDING` so `FAULT_RESUME` routes directly to PM
    fault-exit teardown) into the existing `MICROS_PM_CONTROL_EXIT_STOPPED`
    teardown transaction so `EXIT_PROCESS`, `EXIT_DETACH`, `EXIT_RELEASE`, and
    `RELEASE_EXITED_PROCESS` execute unchanged.
- **Non-page-fault application exceptions**: Application traps for
  `ILLEGAL_INSTRUCTION`, `BREAKPOINT`, and misaligned/access faults enqueue
  directly onto the PM fault-exit queue instead of triggering a kernel panic.

### 3. PM Signal Policy and Wire Protocol (`include/micros/pm.h`, `servers/pm/`)

- Add five fixed-payload PM application messages (no grants required):
  - `MICROS_PM_MESSAGE_KILL` (`0x00010008`): send signal `1..31` (or probe
    existence with `0`) to `target_pid` (`0` = caller). PID 1 (`init`) ignores
    unhandled default-terminate and default-stop signals while remaining able
    to install explicit handlers for catchable signals.
  - `MICROS_PM_MESSAGE_SIGACTION` (`0x00010009`): install and/or query
    disposition, flags, mask, handler, and restorer trampoline.
  - `MICROS_PM_MESSAGE_SIGPROCMASK` (`0x0001000a`): query (`how = 0`),
    `BLOCK` (`1`), `UNBLOCK` (`2`), or `SETMASK` (`3`), returning both
    `old_mask` and `pending_mask`.
  - `MICROS_PM_MESSAGE_SIGSUSPEND` (`0x0001000b`): atomically install a
    temporary mask and block until a deliverable signal arrives; caught signals
    reply `MICROS_PM_RESULT_INTERRUPTED` (`-16`) and restore the original mask
    on `sigreturn`.
  - `MICROS_PM_MESSAGE_SIGRETURN` (`0x0001000c`): invoke
    `PM_CONTROL_SIGNAL_RETURN`, restore `signal_mask`, and immediately deliver
    any newly unblocked pending signal.
- Keep PM within its existing 32-page resident limit by storing per-process
  signal bitmasks (`mask`, `pending`, `ignored`, `caught`) inline and storing
  caught handler records in a fixed-capacity pool
  (`MICROS_PM_SIGNAL_HANDLER_CAPACITY = 128`) in `struct micros_pm_table`.
- Wait and lifecycle integration:
  - Extend `enum micros_pm_exit_kind` with `MICROS_PM_EXIT_SIGNALED` (`3`),
    `MICROS_PM_EXIT_STOPPED` (`4`), and `MICROS_PM_EXIT_CONTINUED` (`5`), and
    `WAIT` flags with `MICROS_PM_WAIT_UNTRACED` (`0x2`) and
    `MICROS_PM_WAIT_CONTINUED` (`0x4`). Unhandled hardware faults preserve
    `MICROS_PM_EXIT_FAULT` with the hardware `scause`.
  - `fork` inherits signal mask and dispositions and clears pending signals.
  - `exec` preserves signal mask, pending signals, and `SIG_IGN` dispositions,
    while resetting `SIG_CATCH` dispositions to `SIG_DFL`.
  - Child exit, stop, and continue generate `SIGCHLD` on the parent (respecting
    `SA_NOCLDSTOP` for stop/continue and completing matching `WAIT` calls
    before delivering `SIGCHLD`).

### 4. VFS Wait Interruption (`include/micros/vfs.h`, `servers/vfs/`)

- Add `MICROS_VFS_RESULT_INTERRUPTED` (`-23`) and PM-only trusted control
  command `MICROS_VFS_CONTROL_INTERRUPT_PROCESS` (`10`).
- When PM delivers a caught signal to a process that may be blocked in VFS,
  PM invokes `MICROS_VFS_CONTROL_INTERRUPT_PROCESS(endpoint)`. VFS cancels any
  blocking pipe I/O waiter, FIFO open waiter, or console wait for that endpoint
  and replies `MICROS_VFS_RESULT_INTERRUPTED` (or completes an already-collected
  console read), allowing the thread to return to user mode and immediately
  enter its signal handler.

### 5. Application Runtime Support (`lib/application/`)

- Provide a minimal RISC-V assembly restorer trampoline
  (`micros_application_sigreturn_trampoline`) that passes the untouched
  `frame_sp` to PM via `MICROS_PM_MESSAGE_SIGRETURN`, plus typed C client
  wrappers in `include/micros/application_client.h` and
  `lib/application/client_pm.c`.

## Consequences

- `SOM-09` core signal delivery, masks, `sigaction`, `kill`, `sigsuspend`,
  `SIGCHLD`, stop/continue, `EINTR`, fault catching, and `fork`/`exec` signal
  inheritance work end-to-end on RISC-V64 QEMU `virt`.
- Process-group signal broadcast (`kill(-pgid, sig)`), terminal-generated
  `SIGINT`/`SIGTSTP`/`SIGHUP`, `SIGALRM`/timers, thread-directed signals, and
  public `<signal.h>` libc wrappers remain cleanly decoupled for `SOM-07`,
  `SOM-08`, `SOM-10`, `SOM-13`, and `SOM-17`.
