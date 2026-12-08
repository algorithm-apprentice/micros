# ADR-0173: POSIX Advisory Byte-Range Record Locking

- Status: Accepted
- Date: 2026-12-08
- Refines: [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md),
  [ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md),
  [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md),
  [ADR-0172](0172-posix-symlinks-and-authoritative-getcwd.md)
- Milestone: Milestone 9 (`SOM-12`)

## Context

`SOM-12` requires complete POSIX.1-2024 descriptor, metadata, link, pipe/FIFO,
sync, `getcwd()`, and advisory record-locking semantics. With ADR-0156,
ADR-0159, and ADR-0172 merged, advisory byte-range record locking (`fcntl()`
commands `F_GETLK`, `F_SETLK`, `F_SETLKW` with `struct flock`) completes the
filesystem record-locking contract under `SOM-12` (leaving only `O_CLOFORK` and
`select`/`poll` multiplexing deferred under `SOM-12` as noted in ADR-0168).

Implementing POSIX advisory record locks cleanly inside `VFS` must:

- preserve the `80`-page MFS `micros-vfs-service.elf` resident-page limit and
  `15`-page application ELF limit;
- require zero kernel grants per lock request by fitting the full lock
  descriptor in the 48-byte IPC payload;
- enforce exact POSIX.1-2024 byte-range splitting, coalescing, upgrade/downgrade,
  open-mode checking, wait-for-graph deadlock detection (`EDEADLK`), blocking
  FIFO wakeup and signal interruption (`EINTR`), close-any-descriptor release,
  non-inheritance across `fork()`, and preservation across `exec()` for
  non-`FD_CLOEXEC` descriptors; and
- maintain complete VFS state-validator invariants and exact `resources=baseline`
  restoration.

## Decision

### 1. VFS Wire Protocol and Error Mapping

- Add `MICROS_VFS_MESSAGE_FLOCK = 0x00040025` to `include/micros/vfs.h`, with:
  - commands `MICROS_VFS_FLOCK_GETLK = 1`, `MICROS_VFS_FLOCK_SETLK = 2`,
    `MICROS_VFS_FLOCK_SETLKW = 3`;
  - lock types `MICROS_VFS_LOCK_RD = 1`, `MICROS_VFS_LOCK_WR = 2`,
    `MICROS_VFS_LOCK_UN = 3`; and
  - result codes `MICROS_VFS_RESULT_DEADLK = -30` (`EDEADLK`),
    `MICROS_VFS_RESULT_NO_LOCKS = -31` (`ENOLCK`), and
    `MICROS_VFS_RESULT_OVERFLOW = -32` (`EOVERFLOW`).
- Request payload layout (48 bytes, zero grants):
  - `[0..3]`: `MICROS_VFS_PROTOCOL_VERSION`
  - `[4..7]`: `flags` (`0`)
  - `[8..11]`: `descriptor`
  - `[12..15]`: `command` (`GETLK`, `SETLK`, or `SETLKW`)
  - `[16..19]`: `argument` (`(whence << 16) | lock_type`, where `whence` is
    `MICROS_VFS_SEEK_SET/CUR/END`)
  - `[20..23]`: `0`
  - `[24..31]`: `l_start` (signed 64-bit little-endian)
  - `[32..39]`: `l_len` (signed 64-bit little-endian)
  - `[40..47]`: `0`
- Reply payload layout on `MICROS_VFS_RESULT_OK`:
  - For `SETLK` and `SETLKW`: all result fields (`descriptor`, `mode`, `count`,
    `position`, `uid`, `gid`) are `0`.
  - For `GETLK`: `descriptor` carries the conflicting lock type
    (`MICROS_VFS_LOCK_UN` when no conflict exists, or `RD`/`WR`), `mode` is `0`,
    `position` carries the `SEEK_SET`-relative `l_start`, `count` carries
    `l_len` (`0` meaning to-EOF), and `uid`/`gid` (`payload[40..47]`) carry the
    64-bit conflicting `l_pid` (all zero when unlocked).

### 2. VFS State Packing and Lock Table Ownership

- Pack `struct micros_vfs_open_file` from 32 bytes to 24 bytes (storing `state`,
  `kind`, and `access` in 1-byte fields and `open_flags` in `uint16_t`),
  freeing 8,192 bytes of `.bss` inside `struct micros_vfs_state` without
  reducing any capacity.
- Add `struct micros_vfs_flock_entry locks[MICROS_VFS_LOCK_CAPACITY]`
  (`MICROS_VFS_LOCK_CAPACITY = 128`, 24 bytes each = 3,072 bytes) inside
  `struct micros_vfs_state`, reducing overall `struct micros_vfs_state` size by
  one 4,096-byte page (`0x38000`) and keeping MFS VFS within `<= 79/80`
  resident pages.
- Add `uint64_t semantic_pid` to `struct micros_vfs_process_record` (populated
  on `COMMIT_HIDDEN` and `FORK_PROCESS`) and reuse the existing 4-byte
  `reserved1` in `struct micros_vfs_vnode` for per-vnode FIFO lock-waiter links
  `lock_waiter_first`/`lock_waiter_last`.
- Extend `enum micros_vfs_waiter_kind` with `MICROS_VFS_WAITER_FLOCK = 4` and
  add `struct micros_vfs_lock_waiter flock` inside `union micros_vfs_waiter`
  (48 bytes, zero additional per-process `.bss`).

### 3. POSIX.1-2024 Lock Semantics

- Only active regular-file vnodes (`MICROS_VFS_OBJECT_RAMFS` with
  `MICROS_RAMFS_MODE_REGULAR`) support advisory locks; non-regular descriptors
  fail with `EINVAL`.
- `F_SETLK` and `F_SETLKW` require `READ` access for `F_RDLCK` and `WRITE`
  access for `F_WRLCK` (failing with `EBADF` otherwise); `F_GETLK` accepts
  `F_RDLCK` or `F_WRLCK` on any valid regular-file descriptor; `F_UNLCK` is
  valid on `F_SETLK`/`F_SETLKW` (rejected with `EINVAL` on `F_GETLK`).
- Byte ranges normalize relative to `SEEK_SET` (`0`), `SEEK_CUR`
  (`file->position`), or `SEEK_END` (`vnode->size`):
  - `l_len > 0`: `[pos, pos + l_len - 1]`
  - `l_len == 0`: `[pos, INT64_MAX]` (inclusive to-EOF)
  - `l_len < 0`: `[pos + l_len, pos - 1]`
  Signed addition overflow returns `EOVERFLOW`; resulting negative start returns
  `EINVAL`.
- Same-process locks never conflict; setting or unlocking a range atomically
  trims, splits, replaces, and coalesces adjacent same-type segments owned by
  the caller on that vnode, pre-checking free lock-table slots so exhaustion
  fails with `ENOLCK` without partial mutation.
- On conflict from another process:
  - `F_GETLK` returns the first conflicting lock (`SEEK_SET`, `l_start`,
    `l_len`, `l_pid`);
  - `F_SETLK` returns `EAGAIN`;
  - `F_SETLKW` traverses the bounded wait-for graph (visited bitmask over at
    most 64 processes) and returns `EDEADLK` if the caller is reachable, else
    parks in the vnode's FIFO lock-waiter queue.
- Closing any descriptor referring to a vnode (`close()`, `dup2()` target
  replacement, `exec()` `FD_CLOEXEC` closure, or `EXIT_PROCESS`) releases all
  locks held by that process on that vnode and wakes eligible `F_SETLKW` waiters
  in FIFO order (repeating passes while wakeups downgrade existing locks).
  `fork()` does not inherit locks; non-`FD_CLOEXEC` descriptors preserve locks
  across `exec()`. `MICROS_VFS_CONTROL_INTERRUPT_PROCESS`
  (`MICROS_VFS_INTERRUPT_ALL`) cancels a parked `F_SETLKW` waiter with `EINTR`.

### 4. Public POSIX Libc Surface

- Add `EDEADLK = 35` and `ENOLCK = 37` to `include/posix/errno.h`,
  `lib/posix/posix_core.h`, and `lib/posix/posix_err.c` (mapping
  `MICROS_VFS_RESULT_DEADLK`, `MICROS_VFS_RESULT_NO_LOCKS`, and
  `MICROS_VFS_RESULT_OVERFLOW`).
- Add `F_GETLK`, `F_SETLK`, `F_SETLKW`, `F_RDLCK`, `F_WRLCK`, `F_UNLCK`,
  `SEEK_SET`/`SEEK_CUR`/`SEEK_END`, and `struct flock` to
  `include/posix/fcntl.h`, and dispatch them in `lib/posix/posix_fcntl.c` via
  `micros_application_flock()` in `lib/application/client_vfs.c`.

## Verification

- Native ASan/UBSan tests in `vfs-core`, `vfs-service-core`, `elf-spawn-model`,
  and `posix-libc` exercise byte-range normalization (including negative
  `l_len`, `l_len == 0`, `SEEK_CUR`/`SEEK_END`, overflow), split/coalesce,
  upgrade/downgrade, `ENOLCK` atomicity, `F_GETLK` PID reporting, `F_SETLK`
  `EAGAIN`, `F_SETLKW` FIFO wakeup, cascading downgrade wakeup, 2-process and
  3-process `EDEADLK` cycles, `EINTR` cancellation, close-any-fd release
  (`dup`/`close`), `fork()` non-inheritance, `exec()` preservation vs
  `FD_CLOEXEC` release, exit cleanup, and randomized lock-range model
  equivalence.
- Real RISC-V64 QEMU `test-qemu-posix-libc` verifies cross-process `F_GETLK`,
  `F_SETLK`, blocking `F_SETLKW` with wakeup on unlock/close, `EDEADLK`,
  signal-interrupted `F_SETLKW` (`EINTR`), close-any-fd release, and
  `fork()` non-inheritance with exact `resources=baseline` restoration and
  MFS VFS `<= 80` resident pages.
