# ADR-0171: Terminal Background Access Control, Window-Change Signals, and Software Flow Control

- Status: Accepted
- Date: 2026-12-08
- Refines: [ADR-0161](0161-process-groups-sessions-and-job-control.md),
  [ADR-0168](0168-posix-termios-noncanonical-modes-and-ptys.md),
  [ADR-0169](0169-pty-controlling-sessions.md),
  [ADR-0170](0170-pty-input-signal-delivery.md)
- Milestone: Milestone 9 (`SOM-13`)

## Context

[ADR-0161](0161-process-groups-sessions-and-job-control.md) enforces background
`SIGTTIN` on `/dev/console` reads and `SIGTTOU` on `tcsetpgrp()`, while
[ADR-0168](0168-posix-termios-noncanonical-modes-and-ptys.md) through
[ADR-0170](0170-pty-input-signal-delivery.md) add configurable termios, PTY
pairs, controlling sessions, and PTY input signals. Completing mandatory
POSIX.1-2024 terminal job control and `<termios.h>` requires:

- background `SIGTTIN` on controlling PTY slave reads;
- `TOSTOP` and background `SIGTTOU` on controlling console and PTY slave
  writes, plus background `SIGTTOU` on mutating terminal controls regardless
  of `TOSTOP` (while allowing callers that ignore or block `SIGTTOU` to
  proceed and returning `EIO` to orphaned background groups);
- `SIGWINCH` (`28`, default ignore) delivered to the foreground process group
  when `tcsetwinsize()` or `TIOCSWINSZ` changes the window size;
- public POSIX.1-2024 `tcgetwinsize()`, `tcsetwinsize()`, `tcflow()`, and
  `tcsendbreak()` with `<termios.h>` exposing `struct winsize`; and
- software output flow control (`IXON`, `IXANY`, `VSTART`, `VSTOP`, `TCOOFF`,
  `TCOON`, `TCIOFF`, `TCION`).

In the pinned MINIX baseline (`4db99f4012570a577414fe2a43697b2f239b699e`),
`minix/drivers/tty/tty/tty.c` checks `IXON`/`IXANY` (`VSTOP`/`VSTART`) in
`in_process` before `ISIG` and emits `SIGWINCH` on `TIOCSWINSZ` via `sigchar`.
`micros` preserves the acyclic `PM -> VFS -> TTY` call direction and
notify-only `VFS -> PM` edge without adding kernel syscalls or expanding
service resident page limits.

## Decision

### 1. Signal and Public Libc Surface

- Add `MICROS_SIGWINCH = 28` (`include/micros/signal.h`) with default action
  `MICROS_SIGNAL_DEFAULT_IGNORE`, and `#define SIGWINCH 28` in
  `include/posix/signal.h`.
- Guard `struct winsize` across `include/posix/termios.h` and
  `include/posix/sys/ioctl.h` so either header provides it in any include
  order. Declare `tcgetwinsize`, `tcsetwinsize`, `tcflow`, and `tcsendbreak`
  in `include/posix/termios.h` and implement them in `lib/posix/posix_termios.c`.
- Extend `enum micros_vfs_tty_ioctl_command` in `include/micros/termios.h`
  with `MICROS_VFS_TTY_IOCTL_TCFLOW = 11` and `MICROS_VFS_TTY_IOCTL_TCSBRK = 12`.
- Extend `include/micros/tty.h` with `MICROS_TTY_EVENT_SIGWINCH = 0x20`
  (included in `MICROS_TTY_EVENT_SIGNAL_MASK`) and
  `MICROS_TTY_MESSAGE_FLOW = 0x0002000c`.
- Extend `include/micros/vfs.h` with `MICROS_VFS_PM_EVENT_SIGWINCH = 0x20`,
  `MICROS_VFS_BG_TTIN_REPLY_ALLOW = 3`, and `POP_BG_TTIN` peek flags
  (`MICROS_VFS_BG_JOB_PTY = 0x1`, `MICROS_VFS_BG_JOB_TTOU = 0x2`,
  `MICROS_VFS_BG_JOB_NOT_BG = 0x4`) returned in `output[1]`.

### 2. Window-Size Change Notification (`SIGWINCH`)

- `MICROS_TTY_MESSAGE_SET_WINSIZE` returns `transferred_count = 1` if any
  field of `struct micros_winsize_wire` changed and `0` otherwise. When
  changed on an attached console (`state->ctty_sid != 0`), VFS notifies PM
  with `MICROS_VFS_PM_EVENT_SIGWINCH` before replying to the caller; PM posts
  `MICROS_SIGWINCH` to `(ctty_fg_pgid, ctty_sid)`.
- On a PTY, `TIOCSWINSZ` (from either manager or slave) checks whether any
  field changed; when changed on a session-bound pair, VFS records
  `MICROS_TTY_EVENT_SIGWINCH` in `pair->input_signals` and notifies PM with
  `MICROS_VFS_PM_EVENT_PTY` before replying. Reusing `pair->input_signals`
  preserves exact foreground-group attribution across `tcsetpgrp` and detach.
- Setting an identical window size produces no `SIGWINCH`.

### 3. Background Terminal Access Control (`SIGTTIN` and `SIGTTOU`)

- Preserve `MICROS_TERMIOS_TOSTOP` in `lib/tty/tty_ldisc.c`. VFS mirrors the
  console's `TOSTOP` bit in `state->console_tostop` after each successful
  console `SET_TERMIOS`, keeping foreground console writes at zero extra IPC.
- A process is background on `file` when `file` is its controlling terminal
  (console with `vfs_has_console`, or PTY slave with `pair->session == proc->sid`)
  and `proc->pgid != fg_pgid`. PTY managers and non-controlling terminals are
  never gated.
- Background `READ` on either console or controlling PTY slave parks as a
  `BG_TTIN` job and notifies PM. Background `WRITE` (when `TOSTOP` is set) or
  mutating terminal `TTY_IOCTL` (`TCSETS*`, `TCFLSH`, `TCDRAIN`, `TIOCSWINSZ`,
  `TCFLOW`, `TCSBRK`) validates request shape, descriptor, access mode, and
  grant bounds first, then parks the exact request fields in
  `state->bg_jobs[process_slot]` (fitting within existing `vfs_state`
  alignment padding with zero page growth) and notifies PM. Background console
  `TOSTOP` writes do not require the singleton console pending slot to be free
  before parking.
- On `MICROS_VFS_PM_EVENT_BG_TTIN`, PM peeks each parked job:
  - For `BG_TTIN`: if no longer background, replies `REPLY_EINTR` without
    signal; if `SIGTTIN` is ignored, blocked, or the group is orphaned,
    replies `REPLY_IO`; otherwise replies `REPLY_EINTR` and posts `MICROS_SIGTTIN`
    to `(pgid, sid)`.
  - For `BG_TTOU`: if no longer background or `SIGTTOU` is ignored or blocked,
    replies `REPLY_ALLOW` so VFS executes the parked write or ioctl and
    replies directly (or parks asynchronously if needed); else if orphaned,
    replies `REPLY_IO`; otherwise replies `REPLY_EINTR` and posts
    `MICROS_SIGTTOU` to `(pgid, sid)`.
- Read-only terminal queries (`TCGETS`, `TIOCGWINSZ`, `TTYNAME`, `TCGETSID`)
  and manager-only controls (`GRANTPT`, `UNLOCKPT`, `PTSNAME`) are never
  delayed by `SIGTTOU`.

### 4. Software Flow Control and `tcsendbreak`

- Preserve `MICROS_TERMIOS_IXON`, `MICROS_TERMIOS_IXANY`, `VSTART`, and
  `VSTOP` in `lib/tty/tty_ldisc.c` and track `bool output_stopped` on the line
  discipline. Under `IXON`, `VSTOP` suspends output and `VSTART` resumes it
  (both discarded without echo and processed even when the input queue is
  full); under `IXANY`, any other byte resumes stopped output before normal
  processing.
- On PTYs, `output_stopped` suspends master reads of queued slave output until
  resumed by `TCOON`, `VSTART`, `IXANY`, or last slave close; `TCIOFF`/`TCION`
  and `tcsendbreak()` succeed after validation and background `SIGTTOU` checks.
- On `/dev/console`, `MICROS_TTY_MESSAGE_FLOW` applies `TCOOFF`/`TCOON` to
  `uart->output_stopped` (gating TX-empty interrupts and transmission without
  dropping buffered output, and resuming pending writes on `TCOON`), and queues
  raw `VSTOP`/`VSTART` bytes for `TCIOFF`/`TCION` when enabled. `tcsendbreak()`
  validates the terminal, enforces background `SIGTTOU`, and drains queued
  output; physical RS-232 250-500 ms line-break timing and hardware baud
  divisor programming remain deferred hardware serial controls rather than
  exposing a kill-wedgable break bit to user space.

## Verification

- Native ASan/UBSan tests in `tty-ldisc`, `tty-uart`, `tty-service-core`,
  `vfs-core`, `vfs-service-core`, and `pm-coordinator` exercise `TOSTOP`,
  `IXON`/`IXANY`, UART TX pause/resume, `SIGWINCH` changed vs unchanged,
  background PTY `SIGTTIN`, background console and PTY `SIGTTOU` (stop,
  ignored/blocked allow, orphaned `EIO`), and `POP_BG_TTIN` protocol bounds.
- Real RISC-V64 QEMU `test-qemu-termios` exercises `tcgetwinsize`/`tcsetwinsize`
  with `SIGWINCH` (changed vs unchanged), `tcflow` + `IXON`/`VSTOP`/`VSTART`
  on PTY, `tcsendbreak`, background PTY `SIGTTIN` and `SIGTTOU` (both `TOSTOP`
  write and `tcsetattr`, including `SIG_IGN` allow and orphaned `EIO`), and
  exact `resources=baseline` restoration.
