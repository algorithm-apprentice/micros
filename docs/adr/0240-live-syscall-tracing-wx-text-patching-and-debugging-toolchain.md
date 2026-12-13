# ADR-0240: Live Syscall Tracing, W^X-Safe Text Breakpoint Patching, and Self-Hosting RISC-V64 Debugging Toolchain

- Status: Accepted
- Date: 2026-12-13
- Related:
  - [ADR-0183](0183-process-tracing-resource-usage-and-core-dumps.md)
  - [ADR-0215](0215-native-riscv64-c17-compiler-and-self-hosting.md)
  - [ADR-0221](0221-binary-toolchain-archives-and-shared-libraries.md)
  - [ADR-0239](0239-cross-service-rlimit-enforcement-and-ulimit.md)

## Context

`micros` ships a self-hosting RISC-V64 C17 compiler (`/bin/c17`), archive/symbol
tools (`ar`, `nm`, `strings`, `strip`), basic `ptrace(2)` (`TRACEME`/`ATTACH`/
`DETACH`/`CONT`/`KILL`/`PEEK*`/`POKE*`/`GETREGS`/`SETREGS`), and ELF64 `ET_CORE`
dump generation (`ADR-0183`), yet lacks the kernel/PM primitives and userland
toolchain required for live execution observability and debugging:

1. **No syscall-boundary interception**: `micros` had no `PTRACE_SYSCALL`,
   `PTRACE_SETOPTIONS` (`PTRACE_O_TRACESYSGOOD`), or `PTRACE_GETEVENTMSG`
   entry/exit classification, making live syscall and microkernel IPC tracing
   (`strace`) impossible.
2. **`PTRACE_POKETEXT` blocked by W^X `.text` PTEs**: `MICROS_PM_CONTROL_TRACE_MEM`
   required `MICROS_SV39_PERMISSION_WRITE` on all target writes, causing software
   breakpoint patching (`c.ebreak`/`ebreak`) into privately-owned `R+X` code
   pages to fail with `EIO`.
3. **No binary inspection, disassembly, or interactive/core debugger**:
   developers inside `micros` had no `readelf`, `objdump`, `strace`, or live +
   post-mortem `ET_CORE` debugger (`mdb`).

## Decision

### 1. Kernel Syscall-Stop Mechanism and W^X-Safe `PTRACE_POKETEXT`

- **W^X-safe `MICROS_PM_CONTROL_TRACE_MEM` (`21`)**:
  - Extend `a2` (`trace_write`) to three explicit modes:
    `MICROS_PM_TRACE_MEM_READ = 0`, `MICROS_PM_TRACE_MEM_WRITE_DATA = 1`, and
    `MICROS_PM_TRACE_MEM_WRITE_TEXT = 2`.
  - Mode `1` (`PTRACE_POKEDATA`) preserves exact existing behavior (requires
    `MICROS_SV39_PERMISSION_WRITE`, rejects `MICROS_FRAME_OWNER_VM_SHARED`).
  - Mode `2` (`PTRACE_POKETEXT`) additionally permits kernel-side physical
    patching of non-writable `R+X` pages (`MICROS_SV39_PERMISSION_READ |
    MICROS_SV39_PERMISSION_EXECUTE`) strictly when frame ownership proves the
    backing physical frame is exclusively owned by the target process
    (`MICROS_FRAME_OWNER_PROCESS_USER` or `MICROS_FRAME_OWNER_VM_WIRED` with
    matching owner slot and generation). Shared (`VM_SHARED`/`VM_SHARED_RW`),
    read-only non-executable (`.rodata`), unmapped, and device frames remain
    strictly rejected with `MEMORY_FAULT`. User-mode Sv39 PTEs remain W^X
    (`R+X`, never writable), and any executable-page write SMP-quiesces all
    target threads around the copy and calls
    `micros_riscv_publish_instructions()` (`fence.i` + SMP `sbi_remote_fence_i`).
- **Narrow kernel syscall-stop state machine (`MICROS_PM_CONTROL_TRACE_SYSCALL = 27`)**:
  - Add synthetic non-fatal fault causes `MICROS_FAULT_CAUSE_SYSCALL_ENTRY`
    (`0x10000010`) and `MICROS_FAULT_CAUSE_SYSCALL_EXIT` (`0x10000011`) to
    `include/micros/signal.h`.
  - Add a 4-bit `uint8_t syscall_trace_flags` field to `struct micros_thread`
    (`ARMED`, `ENTRY_STOP`, `IN_CALL`, `EXIT_PENDING`), validated and cleared on
    thread initialization, `exec_begin`, `exit_begin`, and `kill_begin`; newly
    created sibling pthreads (`handle_thread_create`) inherit `ARMED`.
  - Add PM-exclusive command `MICROS_PM_CONTROL_TRACE_SYSCALL = 27`
    (`a1 = endpoint`, `a2 = 0 | 1`) to arm `ARMED` (or clear all 4 trace bits
    when disarmed) on all live threads of an active application process.
  - On user `ecall` in `kernel/trap/syscall.c` before `frame->sepc += 4`:
    - If `IN_CALL` is set, clear `IN_CALL`, arm `EXIT_PENDING` if `ARMED` is
      still set, and execute the syscall normally.
    - Otherwise if `ARMED` is set, enqueue `MICROS_FAULT_CAUSE_SYSCALL_ENTRY`
      via `micros_vm_dynamic_enqueue_pm_fault()` (returning `false` without
      marking `KILL_PENDING` if the fault slot is already busy), set
      `ENTRY_STOP`, and return `MICROS_SYSCALL_RETURN_NORMAL` with `sepc`
      un-advanced so `PTRACE_GETREGS` observes `a0..a7` and the `ecall` PC.
  - On `MICROS_PM_CONTROL_TRACE_RESUME`, if `ENTRY_STOP` is set, clear
    `ENTRY_STOP` and (only while `ARMED` remains set) set `IN_CALL` so the
    re-executed `ecall` dispatches once. Modifying `sepc` via `TRACE_REGS`
    clears `ENTRY_STOP | IN_CALL | EXIT_PENDING`, and delivering a signal via
    `SIGNAL_STAGE` unconditionally clears `ENTRY_STOP | IN_CALL` (and clears
    `EXIT_PENDING` when `clear_fault` is set), while preserving `ARMED`.
  - Extend `MICROS_PM_CONTROL_EXEC_FINISH` with an optional boolean `a5`
    (`stop_on_entry = 0 | 1`): when `1` (used by `PM` for traced processes),
    `EXEC_FINISH` atomically leaves the newly exec'd thread stopped with
    `MICROS_THREAD_RTS_SIGNAL_STOP` instead of enqueuing it on a ready queue,
    eliminating the multi-hart SMP race where another hart could execute past
    `_start` before `PM`'s post-exec `SIGTRAP` stop took effect.
  - On scheduler user return in both `kernel/scheduler/scheduler_return.c` and
    `kernel/scheduler/scheduler_idle.c` (via shared helper
    `scheduler_runtime_deliver_syscall_exit_stop()`) right after
    `scheduler_runtime_commit_completion_or_panic()` (so asynchronous IPC
    replies and `a0` return values are already committed to user memory and
    registers across both trap-return and idle-hart wakeup paths, before
    signal-frame delivery), if `EXIT_PENDING` is set, clear `EXIT_PENDING`,
    sync `selected_context` to `thread->user_context`, enqueue
    `MICROS_FAULT_CAUSE_SYSCALL_EXIT`, and continue scheduling.

### 2. PM and Public `<sys/ptrace.h>` Extensions

- Extend `MICROS_PM_MESSAGE_PTRACE` and `<sys/ptrace.h>` with:
  - `PTRACE_SYSCALL = 11`: arm kernel syscall tracing and resume stopped tracee
    (with optional signal in `data`).
  - `PTRACE_SETOPTIONS = 12`: configure tracee option mask (`PTRACE_O_TRACESYSGOOD
    = 0x00000001` reports syscall stops as `SIGTRAP | 0x80` in `WSTOPSIG`;
    unknown option bits fail with `EINVAL`).
  - `PTRACE_GETEVENTMSG = 13`: read per-stop `uint64_t` event tag into `*data`
    (`PTRACE_SYSCALL_INFO_NONE = 0`, `PTRACE_SYSCALL_INFO_ENTRY = 1`,
    `PTRACE_SYSCALL_INFO_EXIT = 2`).
- `PM` handles `MICROS_FAULT_CAUSE_SYSCALL_ENTRY` / `EXIT` explicitly:
  - When traced with `MICROS_PM_TRACE_FLAG_SYSCALL` active, records the stop
    event tag, marks `MICROS_PM_TRACE_FLAG_SYSCALL_STOP`, and notifies the
    tracer with `SIGTRAP` (or `SIGTRAP | 0x80` when `PTRACE_O_TRACESYSGOOD` is
    active).
  - If untraced or `MICROS_PM_TRACE_FLAG_SYSCALL` is inactive (e.g., concurrent
    detach/exit or freshly attached tracer without `PTRACE_SYSCALL`), disarms
    syscall tracing and resumes the process without killing it.
  - On `PTRACE_CONT`, `PTRACE_DETACH`, `PTRACE_KILL`, and tracer exit, `PM`
    disarms kernel syscall tracing; on tracer exit while a tracee is held at a
    syscall stop, `PM` cleanly resumes the tracee instead of killing it.
  - `PTRACE_POKETEXT` dispatches `MICROS_PM_TRACE_MEM_WRITE_TEXT`; `PTRACE_POKEDATA`
    continues dispatching `MICROS_PM_TRACE_MEM_WRITE_DATA`.

### 3. Pure-POSIX Debugging & Binary Analysis Suite (`/bin/dbgutils`)

- Add `user/posix_dbg_utils/` built as pure standard POSIX C17 (zero private
  `micros/*.h` headers, audited in `pure_posix_targets`) linked as
  `/bin/dbgutils` with hardlinks `/bin/strace`, `/bin/readelf`, `/bin/objdump`,
  and `/bin/mdb`:
  - **`/bin/strace`**: spawns or attaches (`-p pid`), enables
    `PTRACE_O_TRACESYSGOOD`, tracks `PTRACE_SYSCALL` entry/exit stops via
    `PTRACE_GETEVENTMSG`, decodes microkernel syscalls and `PM`/`VFS`/`VM` IPC
    messages (with grant-cached path/buffer previews via `PTRACE_PEEKDATA`), and
    supports `-c` summaries, `-e` filtering, `-n` event caps, and `-o` output.
  - **`/bin/readelf`**: inspects ELF64 headers (`-h`), program headers (`-l`),
    sections (`-S`), symbols (`-s`), notes including `ET_CORE` `NT_PRSTATUS`
    register dumps (`-n`), and all (`-a`).
  - **`/bin/objdump`**: full RV64IMAC (32-bit I/M/A/Zicsr/SYSTEM + 16-bit RVC)
    disassembler (`-d`) with symbol labels plus `-f`, `-h`, `-t`, and `-s`.
  - **`/bin/mdb`**: interactive and batch (`-b`, `-ex`) RISC-V64 debugger
    supporting live execution (`b`/`del` software `c.ebreak` breakpoints via
    `PTRACE_POKETEXT`, `si` software single-stepping via RV64IMAC next-PC
    evaluation, `c`, `regs`, `set $reg=val`, `x/...`, `disas`, `bt`, `detach`,
    `kill`) and post-mortem `ET_CORE` crash analysis (`mdb <prog> <core>`).

## Consequences

- Kernel policy stays minimal: syscall/IPC decoding, RV64IMAC instruction
  decoding, software single-stepping, and symbol resolution live entirely in
  pure-POSIX userland while the kernel enforces W^X and ownership isolation.
- Developers inside `micros` can compile, inspect, disassemble, syscall-trace,
  live-debug with breakpoints and single-stepping, and post-mortem analyze core
  dumps natively on 4-hart RISC-V64 hardware/QEMU.
