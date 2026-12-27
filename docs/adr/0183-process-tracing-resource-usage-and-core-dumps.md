# ADR-0183: Process Tracing, Resource Usage, and Core-Dump Lifecycle (SOM-26)

- Status: Accepted
- Date: 2026-12-09
- Related:
  - [ADR-0081](0081-complete-posix-compatible-system-goal.md)
  - [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md)
  - [ADR-0157](0157-transactional-exec-image-replacement.md)
  - [ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md)
  - [ADR-0160](0160-posix-signals-and-asynchronous-delivery.md)
  - [ADR-0162](0162-posix-credentials-permissions-and-access-control.md)
  - [ADR-0163](0163-posix-clocks-sleeps-and-interval-timers.md)
  - [POSIX and MINIX Staged-Omission Manifest](../research/posix-staged-omission-manifest.md)
  - [B08 PM and Spawn Audit](../archive/research/minix-complete-baseline-b08-pm-spawn.md)
  - [B12 ELF Lifecycle Audit](../archive/research/minix-complete-baseline-b12-elf-lifecycle.md)

## Context

`SOM-26` (and `B08-E007`, plus the `ITIMER_VIRTUAL`/`ITIMER_PROF` cross-reference
from `SOM-10`) tracks three closely coupled MINIX / POSIX process-lifecycle
mechanisms that share the same kernel inspection, stop/resume, credential,
wait-status, and exit-teardown boundaries:

1. **Process tracing (`ptrace`)**: tracer/tracee relationships (`PTRACE_TRACEME`,
   `PTRACE_ATTACH`, `PTRACE_DETACH`, `PTRACE_CONT`, `PTRACE_KILL`), signal and
   `exec()`/`ebreak` (`SIGTRAP`) interception, traced stop/resume/exit wait
   states, register inspection and modification (`PTRACE_GETREGS`,
   `PTRACE_SETREGS`), and target virtual memory inspection and patching
   (`PTRACE_PEEKDATA`/`PEEKTEXT`, `PTRACE_POKEDATA`/`POKETEXT`).
2. **Resource usage and limits (`rusage`, `times`, `wait4`, `rlimit`,
   `ITIMER_VIRTUAL`/`ITIMER_PROF`)**: real kernel user-mode and system-mode CPU
   time, peak resident set size (`maxrss`), page faults, voluntary and
   involuntary context switches, cumulative reaped-child accounting across
   `wait`/`waitpid`/`wait4`, `RLIMIT_CORE` enforcement, and virtual/profile
   CPU interval timers (`SIGVTALRM`, `SIGPROF`).
3. **VFS-assisted ELF64 core-dump lifecycle (`WCOREDUMP`)**: writing a valid
   RISC-V64 ELF64 `ET_CORE` image (`PT_NOTE` with `NT_PRSTATUS` register dump
   plus `PT_LOAD` stack snapshot) in the crashing process's working directory
   on unhandled core-generating signals, gated by `RLIMIT_CORE`, dumpability
   (non-set-UID/set-GID credentials), and safe `O_NOFOLLOW` regular-file-only
   VFS creation.

Keeping all policy in `PM` (and filesystem policy in `VFS`) while adding only
narrow, PM-exclusive kernel inspection/resume mechanisms under `PM_CONTROL`
(operation 13) preserves the microkernel privilege boundary.

## Decision

### 1. Kernel Thread Accounting and `PM_CONTROL` Commands (19..22)

- Extend `struct micros_thread` with explicit per-thread accounting counters
  (cleared and validated alongside `cpu_counter_ticks` in
  `kernel/objects/kernel_object_state.c`):
  - `sys_counter_ticks`: kernel/syscall handling ticks attributed when
    returning to the thread in `micros_scheduler_account_enter_thread()`.
  - `page_faults`: minor/dynamic page faults counted in
    `micros_vm_dynamic_handle_user_page_fault()`.
  - `voluntary_switches`: incremented on voluntary IPC blocking in
    `micros_scheduler_commit_ipc_block()`.
  - `involuntary_switches`: incremented on quantum exhaustion preemption in
    `micros_scheduler_account_user_trap()`.
  - `maxrss_kib`: monotonic high-water mark of `ownership->process_frames[slot].count * 4`.
- Add four PM-exclusive `PM_CONTROL` commands (operation 13, callable only by
  the bound `PM` service):
  1. `MICROS_PM_CONTROL_RUSAGE_READ = 19`: reads a 64-byte
     `struct micros_pm_rusage_snapshot` (`version`, `size`, `utime_ns`,
     `stime_ns`, `maxrss_kib`, `minflt`, `majflt`, `nvcsw`, `nivcsw`) for an
     active or `EXIT_STOPPED` application endpoint.
  2. `MICROS_PM_CONTROL_TRACE_REGS = 20`: reads (`write = 0`) or writes
     (`write = 1`) the 264-byte `struct micros_user_context` of a stopped
     application thread (`RTS_SIGNAL_STOP` or `PM_CLAIMED` fault; read-only is
     also permitted during `EXIT_STOPPED` for core-dump capture). Writes
     canonicalize `sstatus` (preventing privilege escalation), require a
     canonical 2-byte-aligned user `sepc`, and validate via
     `micros_user_execution_validate_context()`.
  3. `MICROS_PM_CONTROL_TRACE_MEM = 21`: reads (`write = 0`) or writes
     (`write = 1`) `1..2048` bytes of a stopped application's Sv39 address
     space (`MICROS_USER_VIRTUAL_BASE..END`), rejecting TTY device range
     intersections and failing cleanly with `MEMORY_FAULT` on unmapped or
     non-writable (including read-only/COW) pages; issues `fence.i` when
     writing executable pages. Read-only is also permitted during `EXIT_STOPPED`
     for core-dump stack capture.
  4. `MICROS_PM_CONTROL_TRACE_RESUME = 22`: resumes an application thread
     frozen in `MICROS_VM_FAULT_STATE_PM_CLAIMED` (`RTS_PAGEFAULT | RTS_INACTIVE`),
     clearing the fault slot and re-admitting the thread to the scheduler at its
     current (possibly tracer-modified) `user_context.sepc`.

### 2. PM Tracer State, Resource Accounting, Limits, and CPU Interval Timers

- **Signals (`include/micros/signal.h`)**:
  - Add `MICROS_SIGVTALRM = 26`, `MICROS_SIGPROF = 27`, and `MICROS_SIGSYS = 31`.
  - Distinguish core-generating default signals via
    `micros_signal_default_generates_core(signo)`: `SIGQUIT`, `SIGILL`,
    `SIGTRAP`, `SIGABRT`, `SIGBUS`, `SIGFPE`, `SIGSEGV`, and `SIGSYS`.
  - Encode `MICROS_PM_EXIT_FLAG_COREDUMP = 0x80` in `exit_code` when
    `exit_kind == MICROS_PM_EXIT_SIGNALED` and a core dump was written, matching
    POSIX `WCOREDUMP(s)` (`((s) & 0x80) != 0`).
- **Per-process & cumulative child `rusage` + `rlimit` (`servers/pm/`)**:
  - Track per-process self usage (refreshed live via `PM_CONTROL_RUSAGE_READ`
    and snapshotted on exit), cumulative reaped-children usage (accumulated
    atomically on zombie reap, using `max` for `maxrss_kib` and saturating
    sums for time/counters, including grandchildren already accumulated in the
    reaped child), and `RLIMIT_CORE` (`cur`, `max`, defaulting to `cur = 0`,
    `max = 65536` bytes matching POSIX `ulimit -c 0`, enabled by `setrlimit`,
    and inherited across `fork` and `exec`; only root `euid == 0` may raise
    `max`).
  - Add PM IPC messages:
    - `MICROS_PM_MESSAGE_GETRUSAGE` (`0x0001001c`): `RUSAGE_SELF` (0) or
      `RUSAGE_CHILDREN` (-1), returning the 64-byte `rusage` snapshot via
      direct write grant (or inline summary for `times()`).
    - `MICROS_PM_MESSAGE_RLIMIT` (`0x0001001d`): `getrlimit`/`setrlimit` for
      `RLIMIT_CORE`, `RLIMIT_NOFILE`, `RLIMIT_STACK`, and `RLIMIT_AS`.
    - `MICROS_PM_MESSAGE_PTRACE` (`0x0001001e`): `PTRACE_TRACEME`,
      `PTRACE_ATTACH`, `PTRACE_DETACH`, `PTRACE_CONT`, `PTRACE_KILL`,
      `PTRACE_PEEKDATA`/`PEEKTEXT`, `PTRACE_POKEDATA`/`POKETEXT`,
      `PTRACE_GETREGS`, and `PTRACE_SETREGS`.
    - `MICROS_PM_WAIT_RUSAGE` (`0x00000010`) flag on `MICROS_PM_MESSAGE_WAIT`:
      when set with a caller write grant, atomically copies the reaped child's
      combined `rusage` into caller memory for `wait4()`/`wait3()`.
  - Extend `MICROS_PM_MESSAGE_ITIMER` (`servers/pm/pm_coordinator_timer.c`) to
    support `MICROS_ITIMER_VIRTUAL = 1` (decrementing against process
    `utime_ns`, delivering `SIGVTALRM`) and `MICROS_ITIMER_PROF = 2`
    (decrementing against `utime_ns + stime_ns`, delivering `SIGPROF`),
    evaluated against live `PM_CONTROL_RUSAGE_READ` snapshots on PM timer ticks.
- **Tracer relationships and negative authority**:
  - `PTRACE_TRACEME` binds `tracer = parent` (rejected with `ACCESS`/`EPERM` if
    already traced or reaper). Subsequent `exec()` stops the tracee with
    `SIGTRAP` when traced.
  - `PTRACE_ATTACH` rejects self, `pid == 1` (reaper), already-traced targets,
    tracer-graph cycles, and non-matching credentials (requires `euid == 0` or
    identical real/effective/saved UID and GID between tracer and target). On
    success, posts `SIGSTOP` to stop the tracee for the tracer.
  - While traced, signals (other than `SIGKILL` and the single signal explicitly
    forwarded by `PTRACE_CONT(sig)`) and hardware faults (`ebreak`/`SIGTRAP`,
    `SIGSEGV`, `SIGILL`, `SIGBUS`) stop the tracee and notify the tracer via
    `waitpid()`/`wait4()` (`WIFSTOPPED(s)`, even without `WUNTRACED`).
  - `PTRACE_DETACH`, `PTRACE_CONT`, `PTRACE_GETREGS`, `PTRACE_SETREGS`,
    `PTRACE_PEEK*`, and `PTRACE_POKE*` require the caller to be the exact active
    `tracer` and the tracee to be trace-stopped.
  - If a tracer exits before detaching, `PM` automatically detaches and resumes
    all of its tracees (or proceeds with fault termination for fault-stopped
    tracees) so no tracee is ever stranded.

### 3. VFS-Assisted RISC-V64 ELF64 `ET_CORE` Core-Dump Lifecycle

- When a process terminates via a core-generating signal and passes policy
  checks (`rlim_core_cur > 0`, `!reaper`, and dumpable credentials
  `ruid == euid == suid && rgid == egid == sgid`), `PM` captures the frozen
  process's `user_context` (`PM_CONTROL_TRACE_REGS`) and bounded stack window
  (`PM_CONTROL_TRACE_MEM`) after `EXIT_BEGIN`/`KILL_BEGIN` and before
  `VFS_CONTROL_EXIT_PROCESS` / `EXIT_DETACH` / `VM_EXIT_RELEASE`.
- `PM` constructs a standard little-endian RISC-V64 ELF64 `ET_CORE` image
  (capped at `min(rlim_core_cur, 4096)` bytes inside PM's scratch page):
  - `Elf64_Ehdr` (`\x7fELF`, `ELFCLASS64`, `ELFDATA2LSB`, `ET_CORE = 4`,
    `EM_RISCV = 243`, `e_phoff = 64`, `e_phentsize = 56`).
  - `PT_NOTE`: `NT_PRSTATUS` (`type = 1`, name `"CORE"`) recording `pid`,
    `ppid`, `pgid`, `sid`, `signo`, `utime_ns`, `stime_ns`, and all 33 64-bit
    registers of `struct micros_user_context`.
  - `PT_LOAD` (when stack bytes are readable and fit within `rlim_core_cur`):
    page-aligned/stack virtual address window containing the crashing stack
    bytes (`PF_R | PF_W`).
- `PM` sends `MICROS_VFS_CONTROL_WRITE_CORE` (`target_endpoint`, `pm_grant`,
  `core_size`) to `VFS`. `VFS` verifies write/search access on the process's
  working directory, enforces `O_NOFOLLOW` and regular-file-only rules on
  `"core"` (refusing symlinks, directories, FIFOs, sockets, or foreign files),
  creates/truncates `"core"` with mode `0600 & ~umask` owned by `(euid, egid)`,
  and writes the ELF64 core bytes through the active RAMFS or MFS backend.
- Any core-dump refusal or I/O error is non-fatal: `WCOREDUMP` remains unset
  and process exit proceeds normally.

### 4. Public POSIX Headers and Libc Surface

- Add `include/posix/sys/resource.h` (`RUSAGE_SELF`, `RUSAGE_CHILDREN`,
  `struct rusage`, `RLIMIT_CORE`, `RLIMIT_NOFILE`, `RLIMIT_STACK`, `RLIMIT_AS`,
  `RLIM_INFINITY`, `struct rlimit`, `getrusage`, `getrlimit`, `setrlimit`).
- Add `include/posix/sys/times.h` (`struct tms`, `times`).
- Add `include/posix/sys/ptrace.h` (`PTRACE_*`, `struct ptrace_regs`, `ptrace`).
- Extend `include/posix/sys/wait.h` (`WCOREDUMP`, `wait4`, `wait3`),
  `include/posix/sys/time.h` (`ITIMER_VIRTUAL`, `ITIMER_PROF`), and
  `include/posix/signal.h` (`SIGVTALRM`, `SIGPROF`, `SIGSYS`).

## Consequences

- Closes `SOM-26`, `B08-E007`, and the `ITIMER_VIRTUAL`/`ITIMER_PROF`
  cross-reference from `SOM-10`.
- Preserves microkernel privilege separation: `PM` owns tracing policy,
  credentials, cumulative `rusage`, and ELF64 core-image formatting; `VFS` owns
  filesystem path/permission/symlink enforcement; the kernel exposes only
  PM-exclusive stopped-thread register/memory inspection, fault resume, and
  hardware counter reads.

## Verification

- Native ASan/UBSan tests covering kernel thread accounting & `PM_CONTROL`
  commands `19..22`, `VFS_CONTROL_WRITE_CORE` (regular create/overwrite,
  symlink refusal, read-only dir refusal), `PM` ptrace/rusage/rlimit/core-dump
  state machine (attach, traceme, stop/resume/kill/detach, cycles, credentials,
  tracer-exit cleanup, cumulative child rusage, `ITIMER_VIRTUAL`/`PROF`, ELF64
  `ET_CORE` encoding), and POSIX libc wrappers (`posix-libc`).
- Real RISC-V64 QEMU end-to-end integration gate `test-qemu-ptrace-coredump`:
  boots the full production microkernel + VM + PM + VFS + RAMFS stack and runs
  real U-mode POSIX processes verifying `PTRACE_TRACEME` + `exec` `SIGTRAP`,
  hardware `ebreak` breakpoint + `GETREGS`/`SETREGS`/`PEEKDATA`/`POKEDATA` +
  `PTRACE_CONT`, `PTRACE_ATTACH`/`DETACH`/`KILL` + negative authority +
  tracer-exit cleanup, cumulative `getrusage`/`times`/`wait4`, `ITIMER_VIRTUAL`/
  `ITIMER_PROF`, ELF64 `ET_CORE` generation + `WCOREDUMP` + `RLIMIT_CORE = 0` +
  symlink refusal + set-UID non-dumpability, and exact baseline cleanup.
