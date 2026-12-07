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
    `!ONLCR`.
- **Canonical defaults**:
  - Initial terminal state matches the existing v0.1 canonical console defaults
    (`ICRNL`, `OPOST | ONLCR`, `CS8 | CREAD | CLOCAL`,
    `ISIG | ICANON | ECHO | ECHOE | ECHOK`, `B38400`, `VMIN = 1`, `VTIME = 0`,
    `24 x 80` window), preserving 100% compatibility with all existing TTY,
    shell, and job-control gates.

### 2. Console TTY and VFS Terminal IOCTL Protocol (`include/micros/tty.h`, `include/micros/vfs.h`, `servers/tty/`, `servers/vfs/`)

- Extend `servers/tty/` with direct-grant `MICROS_TTY_MESSAGE_GET_TERMIOS` /
  `SET_TERMIOS` (`TCSANOW`, `TCSADRAIN`, `TCSAFLUSH`), `FLUSH`, and
  `GET_WINSIZE` / `SET_WINSIZE`, while keeping the existing async read/write
  protocol and resident page budget intact.
- Add `MICROS_VFS_MESSAGE_TTY_IOCTL` (`0x00040022`) to VFS supporting:
  - `TCGETS`, `TCSETS`/`TCSETSW`/`TCSETSF`, `TCFLSH`, `TCDRAIN`, `TCSBRK`,
    `TCFLOW`, `TIOCGWINSZ`, `TIOCSWINSZ`, `TIOCSCTTY`, `TIOCGPGRP`,
    `TIOCSPGRP`, `UNLOCKPT`, `PTSNAME`, `TTYNAME`, and `ISATTY`.
- Add `MICROS_VFS_RESULT_NOT_TTY` (`ENOTTY`), `MICROS_VFS_RESULT_TIMED_WAIT`
  (carrying `(VMIN, VTIME)` metadata for noncanonical `VTIME > 0` reads), and
  `MICROS_VFS_READ_FLAG_NONBLOCK` on `MICROS_VFS_MESSAGE_READ` so `read()` can
  perform non-blocking inter-byte polls without mutating shared open-file
  `O_NONBLOCK` flags.
- **VMIN/VTIME timing**:
  - `VMIN == 0, VTIME == 0`: immediate non-blocking return (`0` if empty).
  - `VMIN > 0, VTIME == 0`: VFS/TTY blocks natively until
    `available >= min(count, VMIN)` (or EOF / `EINTR`).
  - `VMIN == 0, VTIME > 0`: timed wait up to `VTIME * 100 ms` via
    `CLOCK_MONOTONIC` + bounded `nanosleep` + `MICROS_VFS_READ_FLAG_NONBLOCK`
    in `lib/posix/posix_unistd.c` (preserving `EINTR` on signals).
  - `VMIN > 0, VTIME > 0`: blocks natively in VFS/TTY until the first byte
    arrives (no initial timeout), then runs the `VTIME * 100 ms` inter-byte
    timeout loop until `min(count, VMIN)` bytes arrive or the inter-byte timer
    expires.

### 3. VFS Pseudo-Terminals (`servers/vfs/vfs_pty.c`)

- Maintain a bounded pool of `MICROS_VFS_PTY_CAPACITY = 4` master/slave PTY
  pairs inside VFS (staying well within `MICROS_VFS_RESIDENT_PAGE_LIMIT = 80`).
- Handle synthetic character-device paths in VFS without mutating RAMFS/MFS:
  - `/dev/ptmx` (`posix_openpt`): allocates a locked PTY pair and returns a
    `MICROS_VFS_OBJECT_PTY_MASTER` descriptor.
  - `/dev/pts/0` .. `/dev/pts/3`: opens the unlocked slave as
    `MICROS_VFS_OBJECT_PTY_SLAVE` (rejected while locked or when master has no
    open references).
  - `/dev/tty`: opens the caller's controlling terminal (console or PTY slave,
    or `ENXIO` if detached).
  - `/dev/console`: opens the system console.
- Support `grantpt`/`unlockpt`/`ptsname`/`ttyname`/`isatty`, master<->slave
  canonical and raw I/O with echo, `ONLCR`, blocking and `O_NONBLOCK` waiters
  with `EINTR` cancellation, `TIOCSCTTY` controlling-terminal binding,
  per-PTY `tcgetpgrp`/`tcsetpgrp`, `ISIG` signal routing to the PTY foreground
  process group via PM, master/slave close EOF/`EIO` wakeups, and full teardown
  on close/exit to exact `resources=baseline`.

### 4. Public POSIX Headers and Libc (`include/posix/`, `lib/posix/`)

- Add `include/posix/termios.h` (`struct termios`, `tcgetattr`, `tcsetattr`,
  `tcsendbreak`, `tcdrain`, `tcflush`, `tcflow`, `cfgetispeed`, `cfgetospeed`,
  `cfsetispeed`, `cfsetospeed`, `cfmakeraw`, `tcgetsid`) and
  `include/posix/sys/ioctl.h` (`struct winsize`, `TIOCGWINSZ`, `TIOCSWINSZ`,
  `TIOCSCTTY`, `TIOCGPGRP`, `TIOCSPGRP`, `ioctl`).
- Extend `include/posix/stdlib.h` (`posix_openpt`, `grantpt`, `unlockpt`,
  `ptsname`, `ptsname_r`), `include/posix/unistd.h` (`ttyname`, `ttyname_r`),
  and `include/posix/fcntl.h` (`O_NOCTTY`).
- Implement freestanding wrappers in `lib/posix/posix_termios.c` and integrate
  `VTIME` read handling in `lib/posix/posix_unistd.c`.

### 5. Verification

- Host ASan/UBSan unit and replayable-seed randomized model test
  `tests/host/tty_ldisc_test.c` (`tty-ldisc` CTest) covering every `termios`
  flag, canonical/raw editing, `VEOF`, `ISIG`, `ONLCR`, and `VMIN`/`VTIME`
  readiness invariant.
- Host ASan/UBSan VFS tests covering PTY lifecycle, locking, `/dev/pts/N`,
  `/dev/tty`, master<->slave I/O, and teardown.
- Real RISC-V64 QEMU integration gate `test-qemu-termios`
  (`MICROS_BUILD_TERMIOS_TEST` -> `/sbin/termiostest`, pure standard POSIX C
  with zero `micros/*.h` includes) exercising console `termios`/`winsize`,
  PTY open/unlock/slave open, canonical echo & `VEOF`, all four `VMIN`/`VTIME`
  noncanonical regimes, `ONLCR` vs raw output, `TCIFLUSH`, `TIOCSCTTY` +
  `/dev/tty` + `ISIG` `SIGINT` delivery, EOF on master close, and exact
  `resources=baseline`.

## Consequences

- `micros` satisfies `SOM-13` POSIX terminal, `termios`, noncanonical
  `VMIN`/`VTIME`, `ioctl`/`winsize`, and PTY semantics across both the real
  UART console and VFS pseudo-terminals with zero kernel changes and unchanged
  application ELF and service resident-page policies.
- Interactive login daemons (`getty`/`login`) remain optional user-space
  programs outside mandatory POSIX System Interfaces.
