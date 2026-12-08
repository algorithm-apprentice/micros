# ADR-0168: POSIX Termios, Noncanonical VMIN/VTIME Modes, Terminal IOCTL, and Pseudo-Terminals

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 9 / Milestone 10 (`SOM-13`)
- Related:
  [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0145](0145-selected-tty-validation-and-raw-input.md),
  [ADR-0146](0146-tty-output-and-request-lifetimes.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md),
  [ADR-0160](0160-posix-signals-and-asynchronous-delivery.md),
  [ADR-0161](0161-process-groups-sessions-and-job-control.md),
  [ADR-0163](0163-posix-clocks-sleeps-and-interval-timers.md),
  [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)

## Context

`micros` provides an interrupt-driven NS16550A console service (`servers/tty/`)
with fixed canonical line editing and job-control signal delivery
([ADR-0161](0161-process-groups-sessions-and-job-control.md)), but lacks
configurable POSIX terminal attributes (`<termios.h>`), raw / noncanonical
modes including `VMIN`/`VTIME` timers, terminal window-size `ioctl`s, and
pseudo-terminal (PTY) master/slave pairs (`SOM-13`).

## Decision

Deliver the console path first and use the same line discipline for PTYs in a
 follow-up. The console slice implements attribute get/set, input/output
flush, output drain, window-size get/set, and terminal identification.
[ADR-0169](0169-pty-controlling-sessions.md) follows with session binding.
Terminal flow control, modem/baud-rate programming, break generation, and background
attribute-change signaling remain open under `SOM-13`.

### 1. Shared POSIX Terminal Wire Protocol and Line Discipline (`include/micros/termios.h`, `lib/tty/tty_ldisc.c`)

Define compact fixed-size wire structures (`struct micros_termios_wire`,
`struct micros_winsize_wire`) in `include/micros/termios.h` and a single
portable, host-testable POSIX line-discipline state machine
(`lib/tty/tty_ldisc.h`, `lib/tty/tty_ldisc.c`) shared by both the console TTY
server and VFS pseudo-terminals:

- **Input processing (`c_iflag`, `c_lflag`, `c_cc`)**:
  - `ISTRIP`, `IGNCR`, `ICRNL`, `INLCR`;
  - `ISIG` (`VINTR`, `VQUIT`, `VSUSP`, honoring `_POSIX_VDISABLE = 0` and
    `NOFLSH`);
  - Canonical mode (`ICANON`): `VERASE` (plus `\b` when `VERASE == 0x7f`),
    `VKILL`, `VEOF` (zero-byte EOF delimiter without closing the descriptor),
    `VEOL`, `ECHO`/`ECHOE`/`ECHOK`/`ECHONL`;
  - Noncanonical / raw mode (`!ICANON`): immediate byte queueing without line
    editing, optional `ECHO`, and `VMIN`/`VTIME` readiness semantics;
  - Input flushing (`TCIFLUSH`, `TCIOFLUSH`, `TCSAFLUSH`).
- **Output processing (`c_oflag`)**:
  - `OPOST | ONLCR` (`\n` -> `\r\n`) versus raw binary output when `!OPOST` or
    `!ONLCR`; `OPOST | OCRNL` can map a carriage return to a newline.
- **Canonical defaults**:
  - Initial terminal state matches the existing v0.1 canonical console defaults
    (`ICRNL`, `OPOST | ONLCR`, `CS8 | CREAD | CLOCAL`,
    `ISIG | ICANON | ECHO | ECHOE | ECHOK`, `B38400`, `VMIN = 1`, `VTIME = 0`,
    `24 x 80` window), preserving 100% compatibility with all existing TTY,
    shell, and job-control gates.

### 2. Console TTY and VFS Terminal IOCTL Protocol (`include/micros/tty.h`, `include/micros/vfs.h`, `servers/tty/`, `servers/vfs/`)

- Extend `servers/tty/` with direct-grant `MICROS_TTY_MESSAGE_GET_TERMIOS` /
  `SET_TERMIOS` (`TCSANOW`, `TCSADRAIN`, `TCSAFLUSH`), `FLUSH`,
  `GET_WINSIZE` / `SET_WINSIZE`, and `DRAIN`. Drain and drain-before-set check
  both the software output FIFO and the hardware transmitter-idle bit. When
  busy, libc sleeps and retries without parking the VFS or TTY receive loop.
  Keep the existing asynchronous read/write lifetimes and resident page budgets.
- Add `MICROS_VFS_MESSAGE_TTY_IOCTL` (`0x00040022`) to VFS supporting:
  - Console commands: `TCGETS`, `TCSETS`/`TCSETSW`/`TCSETSF`, `TCFLSH`,
    `TCDRAIN`, `TIOCGWINSZ`, `TIOCSWINSZ`, `TCGETSID`, and `TTYNAME`.
    The existing PM calls still implement `tcgetpgrp` and `tcsetpgrp`.
  - PTY manager commands are `GRANTPT` (7), `UNLOCKPT` (14), and `PTSNAME`
    (15). `TIOCSCTTY` follows with session attachment.
- Add `MICROS_VFS_RESULT_NOT_TTY` (`ENOTTY`), `MICROS_VFS_RESULT_TIMED_WAIT`
  (carrying `VTIME` and the absolute hardware deadline), and
  nonblocking and deadline flags on `MICROS_VFS_MESSAGE_READ` so `read()` can
  perform non-blocking inter-byte polls without mutating shared open-file
  `O_NONBLOCK` flags.
- **VMIN/VTIME timing**:
  - `VMIN == 0, VTIME == 0`: immediate non-blocking return (`0` if empty).
  - `VMIN > 0, VTIME == 0`: VFS/TTY blocks natively until
    `available >= min(count, VMIN)` (or EOF / `EINTR`).
  - `VMIN == 0, VTIME > 0`: TTY returns an initial deadline of admission time
    plus `VTIME * 100 ms` when there is no input. Libc uses bounded PM sleeps
    between deadline-checked polls, preserving `EINTR` on signals.
  - `VMIN > 0, VTIME > 0`: blocks natively in VFS/TTY until the first byte
    arrives (no initial timeout), then runs the `VTIME * 100 ms` inter-byte
    timeout loop until `min(count, VMIN)` bytes arrive or the inter-byte timer
    expires. Return a partial count if a caught signal follows copied bytes;
    return `EINTR` if no bytes have been copied. An `O_NONBLOCK` read bypasses
    both timing and the minimum, but still requires a delimiter in canonical mode.
    The console still has one asynchronous operation slot. A distinct console
    data request can report `EBUSY` while that slot is retained; scalar controls
    and the separate synchronous attribute bounce can make progress.

TTY reads the 10 MHz `virt` counter through a scalar `TTY_CONTROL_CLOCK_READ`
command under the existing exact TTY authority. The kernel supplies only the
counter; TTY owns timestamping and read policy. One UART receive callback
captures its available FIFO burst before acknowledgement and assigns that
receive timestamp to the burst. A timed poll consumes a prefix eligible
under its deadline and returns the last accepted arrival. Its fixed
inter-byte interval (zero for a fixed deadline) travels with the deadline.
Buffered input present at initial admission counts as immediately available;
later input keeps its receive timestamp. Late input remains queued.
No general user counter permission or new IPC target is granted.

The console preserves completed input lines; a terminal signal character
discards the unfinished input line unless `NOFLSH` is set. Explicit input
flush discards both cooked input and pending UART
input. Console speeds are stored attributes; the UART's fixed hardware
settings remain in force in this slice.

### 3. VFS Pseudo-Terminals (`servers/vfs/vfs_pty.c`)

- Maintain a bounded pool of `MICROS_VFS_PTY_CAPACITY = 4` master/slave PTY
  pairs inside VFS, within the existing 80-page resident budget.
- The dependency-ready PTY data slice follows the console slice. MINIX's
  pinned `minix/drivers/tty/pty/pty.c` uses a table indexed by paired device
  numbers (`get_free_pty`, `pty_master_open`), a cooked slave input queue,
  a shared output ring for echo and slave writes (`pty_slave_write`,
  `pty_slave_echo`, `pty_start`), and pending operations completed or cancelled
  by the selected pair (`pty_slave_read`, `pty_master_cancel`, close paths).
  `minix/fs/ptyfs/node.c` publishes and clears the index's slave metadata.
  VFS owns both synthetic views and copies through non-transitive application
  grants. Each pair has four FIFO wait lists (read and write at each end)
  linked through an indexed record per process. A wake checks the head of
  each list and removes only completed requests. Each blocked call retains
  the exact source endpoint, grant, descriptor, and one-shot reply token.
  Blocking writes retain a committed count and finish the suffix as space
  opens; interruption, a rejected suffix copy or a close returns an already
  committed prefix. With no progress, each reports its corresponding error.
  Duplication and fork share open descriptions and do not create a new mate.
- Handle synthetic character-device paths in VFS without mutating RAMFS/MFS.
  The console slice provides `open`, `stat`, and `access` for the exact
  `/dev/console` path as a root-owned `0600` device. A descriptor inherited
  across a credential change remains usable. The following PTY paths are
  added with the PTY pool:
  - `/dev/ptmx` (`posix_openpt`): allocates a locked PTY pair and returns a
    `MICROS_VFS_OBJECT_PTY_MASTER` descriptor. Clone resource exhaustion is
    `EAGAIN`; descriptor and open-file table exhaustion are `EMFILE` and
    `ENFILE` (`MICROS_VFS_RESULT_DESCRIPTOR_LIMIT` and `OPEN_FILE_LIMIT`).
  - `/dev/pts/0` .. `/dev/pts/3`: opens the unlocked slave as
    `MICROS_VFS_OBJECT_PTY_SLAVE` (rejected while locked or when master has no
    open references). `grantpt` publishes the slave for the caller's real UID
    and effective group with owner-read/write and group-write permissions.
    Only a manager descriptor authorizes `grantpt` and `unlockpt`; a writable
    manager is required for `unlockpt`. Publication and unlocking are separate.
    The slave path disappears on last manager close. The last slave close
    resets its line discipline; a new slave open on the same live pair starts
    with the defaults. The slot is unavailable for reuse until both sides close.
  - `/dev/tty`: opens the caller's controlling terminal (console or PTY slave,
    or `ENXIO` if detached).
  - `/dev/console`: opens the system console.
- Support `grantpt`/`unlockpt`/`ptsname`/`ttyname`/`isatty`, master<->slave
  canonical and raw I/O with echo, `ONLCR`, blocking and `O_NONBLOCK` waiters
  with `EINTR` cancellation, `TIOCSCTTY` controlling-terminal binding,
  per-PTY `tcgetpgrp`/`tcsetpgrp`, `ISIG` signal routing to the PTY foreground
  process group via PM, master/slave close EOF/`EIO` wakeups, and full teardown
  on close/exit to exact `resources=baseline`.

The PTY data slice exposes the exact absolute clone/slave device paths,
attribute and window control, blocking and nonblocking I/O, signal
interruption of blocked calls, and mate close/reopen behavior. A read drains
available data before reporting EOF after mate close (canonical slave reads
still require a completed line). A write after mate close returns `EIO`.
Master writes apply backpressure when the slave already has readable input
and no room. A canonical line retains up to 255 bytes and its delimiter;
excess input is discarded so the delimiter can always make an overlong line
readable. The output ring stores 512 bytes. `ONLCR` never commits only half
of a conversion; echo that would overflow the ring is discarded as a unit.
In canonical PTY mode, ordinary bytes survive after special-character handling.
Flush input and output refer to the side named by the descriptor, including
the input flush in `TCSAFLUSH`. Drain waits for that side's output: manager
bytes already accepted by the slave line discipline count as transmitted and
survive a manager output flush. An unaccepted write suffix still belongs to
the blocked caller, which may be interrupted independently of flushing.
The slave supports canonical and all four noncanonical `VMIN`/`VTIME` regimes
(reading monotonic hardware ticks synchronously through `MICROS_TTY_MESSAGE_CLOCK`
without kernel or privilege changes, and storing compact per-byte arrival deltas
in `struct micros_vfs_pty` while unifying per-process pipe/PTY/background waiter
slots so `sizeof(struct micros_vfs_state)` stays unchanged).
Signal characters still undergo line processing. Session attachment and
`/dev/tty` are owned by [ADR-0169](0169-pty-controlling-sessions.md).
[ADR-0170](0170-pty-input-signal-delivery.md) defines PTY input signals and
[ADR-0171](0171-terminal-background-control-sigwinch-and-flow.md) defines
background terminal job control, `SIGWINCH`, and software flow control.

### 4. Public POSIX Headers and Libc (`include/posix/`, `lib/posix/`)

- Add `include/posix/termios.h` (`struct termios`, `tcgetattr`, `tcsetattr`,
  `tcdrain`, `tcflush`, `cfgetispeed`, `cfgetospeed`,
  `cfsetispeed`, `cfsetospeed`, `cfmakeraw`, `tcgetsid`) and
  `include/posix/sys/ioctl.h` (`struct winsize`, `TIOCGWINSZ`, `TIOCSWINSZ`,
  `TIOCGPGRP`, `TIOCSPGRP`, `ioctl`), and add `ttyname`/`ttyname_r` to `<unistd.h>`.
- The PTY data slice extends `include/posix/stdlib.h` (`posix_openpt`, `grantpt`,
  `unlockpt`, `ptsname`, `ptsname_r`) and `include/posix/fcntl.h` with `O_NOCTTY`.
  `O_CLOFORK` follows with the general descriptor flag work (`SOM-12`), and
  `TIOCSCTTY` with session attachment in [ADR-0169](0169-pty-controlling-sessions.md).
- Implement freestanding wrappers in `lib/posix/posix_termios.c` and integrate
  `VTIME` read handling in `lib/posix/posix_unistd.c`.

### 5. Verification

- Host ASan/UBSan unit and replayable-seed randomized test
  `tests/host/tty_ldisc_test.c` (`tty-ldisc` CTest) covering the implemented
  flag, canonical/raw editing, `VEOF`, `ISIG`, `ONLCR`, and `VMIN`/`VTIME`
  readiness invariant.
- Real RISC-V64 QEMU integration gate `test-qemu-termios`
  (`MICROS_BUILD_TERMIOS_TEST` -> `/sbin/termiostest`, pure standard POSIX C
  with zero `micros/*.h` includes) exercises console `termios`/`winsize`,
  canonical echo and `VEOF`, all four `VMIN`/`VTIME` noncanonical regimes,
  `O_NONBLOCK`, signal interruption, binary UART input/output, and exact
  `resources=baseline` after restoring the original settings.
- The PTY data slice adds native VFS tests for allocation, locking, I/O,
  cancellation, and all close orders for a duplicated manager and its slave.
  `test-qemu-termios` also exercises `/dev/ptmx`, `/dev/pts/N`, descriptor
  inheritance, `EINTR` on a blocked slave read, peer exit, reopening, and
  `resources=baseline`. The session attachment and hangup tests are specified
  by [ADR-0169](0169-pty-controlling-sessions.md).

## Consequences

- Console and PTY I/O leave the application and service page limits and the
  authority to the TTY service and UART intact, completing `SOM-13` alongside
  [ADR-0169](0169-pty-controlling-sessions.md),
  [ADR-0170](0170-pty-input-signal-delivery.md), and
  [ADR-0171](0171-terminal-background-control-sigwinch-and-flow.md).
- Interactive login daemons (`getty`/`login`) remain optional user-space
  programs outside mandatory POSIX System Interfaces.
