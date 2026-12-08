# ADR-0174: POSIX O_CLOFORK and poll/ppoll/select/pselect I/O Multiplexing

- Status: Accepted
- Date: 2026-12-08
- Refines: [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md),
  [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md),
  [ADR-0168](0168-posix-termios-noncanonical-modes-and-ptys.md),
  [ADR-0173](0173-posix-advisory-byte-range-record-locks.md)
- Milestone: Milestone 9 (`SOM-12`)

## Context

Two mandatory POSIX.1-2024 items remained in `SOM-12` after ADR-0173:

1. `O_CLOFORK`, `FD_CLOFORK`, and `F_DUPFD_CLOFORK` (newly standardized in
   POSIX.1-2024 and tracked under `SOM-12` in ADR-0168); and
2. `poll()`, `ppoll()`, `select()`, and `pselect()` descriptor I/O multiplexing
   across pipes, named FIFOs, PTYs, `/dev/console`, and regular files.

Completing both closes `SOM-12` completely while preserving the `80`-page MFS
`micros-vfs-service.elf` limit, the `15`-page application ELF limit, zero-grant
multiplexing IPC, and exact `resources=baseline` restoration.

## Decision

### 1. Close-on-Fork Descriptor Flag (`O_CLOFORK`, `FD_CLOFORK`, `F_DUPFD_CLOFORK`)

- Extend `include/micros/vfs.h` with `MICROS_VFS_FD_CLOFORK = 0x00000002` (in
  `MICROS_VFS_FD_DEFINED_MASK`) and `MICROS_VFS_OPEN_CLOFORK = 0x00000800` (in
  `MICROS_VFS_OPEN_DEFINED_MASK`).
- Strip `MICROS_VFS_OPEN_CLOFORK` from stored `open_file->open_flags` (like
  `MICROS_VFS_OPEN_CLOEXEC`) and record `MICROS_VFS_FD_CLOFORK` in
  `process->descriptor_flags[fd]` across regular/directory, FIFO, console, and
  PTY opens, `MICROS_VFS_MESSAGE_PIPE`, `MICROS_VFS_MESSAGE_DUP`/`DUP2`, and
  `MICROS_VFS_FCNTL_SETFD`.
- In `vfs_spawn_fork_process()` (`MICROS_VFS_CONTROL_FORK_PROCESS`), omit any
  parent descriptor with `MICROS_VFS_FD_CLOFORK` set from the child descriptor
  table (and omit it from open-file reference counts).
- In `EXEC_COMMIT`, close descriptors with `MICROS_VFS_FD_CLOEXEC` set and
  clear `MICROS_VFS_FD_CLOFORK` on every surviving open descriptor per
  POSIX.1-2024; clear both flags on plain `dup()`/`dup2()` and `F_DUPFD`.
- Expose `O_CLOFORK`, `FD_CLOFORK`, and `F_DUPFD_CLOFORK` in
  `include/posix/fcntl.h`, `lib/posix/posix_fcntl.c`, and `posix_openpt()` in
  `lib/posix/posix_termios.c`.

### 2. Zero-Grant VFS and TTY Readiness Multiplexing (`MICROS_VFS_MESSAGE_POLL`)

- Add `MICROS_TTY_MESSAGE_POLL = 0x0002000e` to `include/micros/tty.h` and
  `servers/tty/`, returning `1` when console input is immediately readable
  (`read_staging_length != 0 || read_staging_eof || micros_tty_ldisc_read_ready`)
  and `0` otherwise.
- Add `MICROS_VFS_MESSAGE_POLL = 0x00040026` and `MICROS_VFS_POLL_BLOCK = 1`
  to `include/micros/vfs.h`. Request payload (48 bytes, zero grants):
  - `[0..3]`: `MICROS_VFS_PROTOCOL_VERSION`
  - `[4..7]`: `flags` (`0` for nonblocking probe, `MICROS_VFS_POLL_BLOCK` to
    wait until any watched pipe/PTY becomes ready)
  - `[8..11]`: `(want_out << 16) | want_in` (16-bit fd masks for `0..15`)
  - `[12..15]`: `check_valid` (16-bit fd mask of all polled fds in `0..15`)
  - `[16..47]`: `0`
- Reply payload on `MICROS_VFS_RESULT_OK`:
  - `position` (`uint64_t`):
    `got_in | (got_out << 16) | (got_hup << 32) | (got_err << 48)`
  - `count` (`uint64_t`): `got_nval` (16-bit mask of invalid/closed fds)
  - `descriptor == 0`, `mode == 0`, `uid == 0`, `gid == 0`
- Readiness rules per object kind:
  - Closed descriptor (`check_valid` bit set): `POLLNVAL` (`got_nval`).
  - Regular file / directory: immediately ready for requested `POLLIN` and
    `POLLOUT`.
  - Pipe / named FIFO: `POLLIN` when `count > 0` (on `READ` end), `POLLHUP`
    when `writer_count == 0` (on `READ` end), `POLLERR` when `reader_count == 0`
    (on `WRITE` end), `POLLOUT` when `count < MICROS_VFS_PIPE_BUF` and
    `reader_count > 0` (on `WRITE` end).
  - PTY master: `POLLIN` when `!output_stopped && output_count > 0`; `POLLHUP`
    when `slave_closed && slave_refs == 0` (mutually exclusive with `POLLOUT`);
    otherwise `POLLOUT` when `line.input_count < MICROS_TTY_LDISC_INPUT_CAPACITY`.
  - PTY slave: when `!master_open`, reports `POLLHUP` (mutually exclusive with
    `POLLOUT`) plus `POLLIN` if readable buffered input remains; otherwise
    `POLLIN` when `micros_tty_ldisc_read_ready(&pty->line, 1, ...)` is true and
    `POLLOUT` when `output_count < MICROS_VFS_PTY_OUTPUT_CAPACITY`.
  - Console: `POLLOUT` ready on `WRITE` end; `POLLIN` queries TTY via
    `MICROS_TTY_MESSAGE_POLL`.
- Blocking waits:
  - Add `MICROS_VFS_WAITER_POLL = 5` and `struct micros_vfs_poll_waiter poll`
    inside `union micros_vfs_waiter` (48 bytes, zero extra `.bss`), plus
    `uint8_t poll_waiter_count` packed inside `struct micros_vfs_state`'s
    existing 2-byte `reserved` slot.
  - When `MICROS_VFS_POLL_BLOCK` is set and nothing is immediately ready: if
    console `POLLIN` is watched, VFS returns `MICROS_VFS_RESULT_AGAIN` so libc
    yields via interruptible `nanosleep()` ticks; otherwise VFS parks the
    process in `MICROS_VFS_WAITER_POLL` and wakes it immediately whenever a
    pipe or PTY changes state (`vfs_poll_wake`), cancelling with
    `MICROS_VFS_RESULT_INTERRUPTED` (`EINTR`) on
    `MICROS_VFS_CONTROL_INTERRUPT_PROCESS` (`MICROS_VFS_INTERRUPT_ALL`) and
    unlinking cleanly on `EXIT_PROCESS`/`detach`.

### 3. Public POSIX `<poll.h>` and `<sys/select.h>`

- Add `include/posix/poll.h` (`struct pollfd`, `nfds_t`, `POLLIN`, `POLLPRI`,
  `POLLOUT`, `POLLERR`, `POLLHUP`, `POLLNVAL`, `POLLRDNORM`, `POLLRDBAND`,
  `POLLWRNORM`, `POLLWRBAND`, `poll()`, `ppoll()`) and
  `include/posix/sys/select.h` (`FD_SETSIZE`, `fd_set`, `FD_ZERO`, `FD_SET`,
  `FD_CLR`, `FD_ISSET`, `select()`, `pselect()`).
- Implement `lib/posix/posix_poll.c` over `micros_application_poll()`:
  - Handles negative fds (`revents = 0`), out-of-range fds (`POLLNVAL` for
    `poll`, `EBADF` for `select`), duplicate `pollfd` entries, `nfds == 0`
    pure-sleep mode (using `sigsuspend()` for infinite `ppoll()` with
    `sigmask`), finite timeouts via `CLOCK_MONOTONIC` + interruptible
    `clock_nanosleep()`, infinite blocking via VFS `MICROS_VFS_POLL_BLOCK`, and
    signal-mask swap/restore with `micros_posix_signal_epoch` tracking for
    `ppoll()`/`pselect()`.

## Verification

- Native ASan/UBSan tests in `tty-service-core`, `vfs-core`, and
  `vfs-service-core` verify `O_CLOFORK`/`FD_CLOFORK`/`F_DUPFD_CLOFORK` across
  `fork()`, `exec()` (clearing `FD_CLOFORK` on surviving fds), `dup()`/`dup2()`,
  `MICROS_TTY_MESSAGE_POLL`, `MICROS_VFS_MESSAGE_POLL` nonblocking/blocking
  readiness, `POLLHUP`, `POLLERR`, `POLLNVAL`, PTY master/slave readiness
  (including `POLLHUP`/`POLLOUT` mutual exclusion and hung-up slave unread
  `POLLIN | POLLHUP`), `EINTR` cancellation, and parked-waiter exit cleanup.
- Real RISC-V64 QEMU `test-qemu-posix-libc` verifies `O_CLOFORK` /
  `F_DUPFD_CLOFORK` / `posix_openpt(O_CLOFORK)` across `fork()`, `poll()` /
  `ppoll()` / `select()` / `pselect()` across pipes, blocking wakeups,
  `POLLHUP`, `POLLERR`, `POLLNVAL`, finite timeouts, already-pending unblocked
  signal `EINTR` with mask restore, and `resources=baseline` with MFS VFS
  `<= 80` resident pages.
