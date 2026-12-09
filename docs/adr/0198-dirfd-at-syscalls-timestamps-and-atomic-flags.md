# ADR-0198: Directory-Relative `*at()` VFS Interfaces, File Timestamps, `fchdir`, and Atomic Flag Syscalls

- Status: Accepted
- Date: 2026-12-10
- Supersedes: none
- Related ADRs: ADR-0081, ADR-0156, ADR-0172, ADR-0174, ADR-0197

## Context

Under ADR-0081 and ADR-0197, `NYI-10` tracks the unconditional mandatory IEEE Std 1003.1-2024 Base directory-relative `*at()` system interfaces (`openat`, `fstatat`, `unlinkat`, `mkdirat`, `renameat`, `faccessat`, `fchmodat`, `fchownat`, `linkat`, `symlinkat`, `readlinkat`, `mkfifoat`, `utimensat`, `futimens`, `AT_FDCWD`), `fchdir`, `lchown`, and atomic descriptor/status flag creation interfaces (`pipe2`, `dup3`, `accept4`; `fdopendir` and `dirfd` already exist in `lib/posix/posix_dirent.c`, and `accept4` already exists in `lib/posix/posix_socket.c`).

Emulating `*at()` in userspace via `chdir()` is racy, fails in multi-threaded processes, cannot traverse directories lacking a path back to `/` or opened before rename/unlink, and violates POSIX.1-2024 atomicity. Likewise, `utimensat()` and `futimens()` require real backend timestamp persistence and retrieval through `stat()`/`lstat()`/`fstat()`/`fstatat()` without breaking the acyclic runtime SCC (`PM` calls `VFS`, so `VFS` must never synchronously call `PM`).

## Decision

1. **Uniform VFS directory-descriptor path resolution (`dirfd` / `dirfd2`)**:
   - Extend `request->flags` (`payload[4..7]`) on VFS path-taking messages with:
     - `MICROS_VFS_PATH_NOFOLLOW` (`0x00000001`, aliasing `MICROS_VFS_STAT_NOFOLLOW`) on `STAT`, `CHMOD`, `CHOWN`, `LINK`, and `UTIMENS`;
     - `MICROS_VFS_PATH_AT_DIRFD` (`0x00000010`) on single-path messages (`OPEN`, `STAT`, `MKDIR`, `MKFIFO`, `UNLINK`, `RMDIR`, `READLINK`, `CHMOD`, `CHOWN`, `ACCESS`, `CHDIR`, `TRUNCATE`, `STATVFS`, `UTIMENS`) and the first path of `RENAME` and `LINK`;
     - `MICROS_VFS_PATH_AT_DIRFD2` (`0x00000020`) on the second path of `RENAME`, `LINK`, and `SYMLINK`.
   - Decode `dirfd` from `payload[40..43]` (required zero when `MICROS_VFS_PATH_AT_DIRFD` is clear) and `dirfd2` from `payload[44..47]` (required zero when `MICROS_VFS_PATH_AT_DIRFD2` is clear). Because every existing VFS path message leaves `payload[40..47]` zero, all existing callers remain wire-compatible.
   - Inside VFS path lookup: if `path[0] == '/'`, resolve from `process->root_vnode` and ignore `dirfd` (per POSIX.1-2024). Otherwise, if `AT_DIRFD` is set, validate `dirfd` (`MICROS_VFS_RESULT_DESCRIPTOR` -> `EBADF` if closed/out-of-range; `MICROS_VFS_RESULT_NOT_DIRECTORY` -> `ENOTDIR` if non-directory or non-filesystem object) and start traversal from that directory vnode, preserving existing `X_OK` search permission enforcement.
   - `CHMOD` with `MICROS_VFS_PATH_NOFOLLOW` rejects symbolic link targets with `MICROS_VFS_RESULT_NOT_SUPPORTED` (`ENOTSUP` / `EOPNOTSUPP`) and applies mode changes to non-symlink targets. `CHOWN` with `MICROS_VFS_PATH_NOFOLLOW` updates the symbolic link's own ownership (`lchown`, `fchownat`). `LINK` with `MICROS_VFS_PATH_NOFOLLOW` resolves the old path without following a trailing symbolic link (`linkat(..., 0)`), while `LINK` without `NOFOLLOW` follows symlinks (`link()`, `linkat(..., AT_SYMLINK_FOLLOW)`).

2. **`MICROS_VFS_MESSAGE_FCHDIR` (`0x0004002c`)**:
   - Takes `descriptor` at `payload[8..11]` with `payload[12..47]` zero.
   - Validates `descriptor` (`EBADF`), verifies it references an active filesystem directory vnode (`ENOTDIR`), checks `X_OK` search permission (`EACCES`), increments the target vnode's `local_reference_count`, switches `process->working_directory_vnode`, and releases the prior CWD vnode reference.

3. **Backend timestamps (`RAMFS`, `MFS`), extended `STAT`/`FSTAT`, and `UTIMENS`/`FUTIMENS`**:
   - Add `atime_ns`, `mtime_ns`, and `ctime_ns` (`uint64_t` nanoseconds since Unix epoch) to `struct micros_ramfs_node`.
   - Extend `MICROS_RAMFS_SETATTR_*` with `MICROS_RAMFS_SETATTR_ATIME` (`0x08`) and `MICROS_RAMFS_SETATTR_MTIME` (`0x10`, `ALL_MASK = 0x1f`), matching `MICROS_MFS_SETATTR_*`, carrying `atime_ns` at `payload[32..39]` and `mtime_ns` at `payload[40..47]` (required zero when their respective mask bits are clear).
   - Add `MICROS_RAMFS_MESSAGE_STAT` (`0x00030014`) returning `(atime_ns, mtime_ns, ctime_ns, link_count, mode)` without a grant. In `vfs_mfs.c`, map `MICROS_VFS_RAMFS_STAT_META` to existing `MICROS_MFS_MESSAGE_STAT` and forward `atime_ns`/`mtime_ns` in `MICROS_MFS_MESSAGE_SETATTR`.
   - Extend `MICROS_VFS_MESSAGE_STAT` and `MICROS_VFS_MESSAGE_FSTAT` with an optional 72-byte `struct micros_vfs_stat_info` writeback when `count == sizeof(struct micros_vfs_stat_info)`, reporting real `ino`, `size`, `blocks`, `atime_ns`, `mtime_ns`, `ctime_ns`, `mode`, `nlink`, `uid`, `gid`, and `blksize` while preserving legacy `count == 0` callers unchanged.
   - Add `MICROS_VFS_RESULT_PERM` (`-55`, mapped to `EPERM`), `MICROS_VFS_MESSAGE_UTIMENS` (`0x0004002d`, READ grant carrying 32-byte `struct micros_vfs_utimens` followed by path bytes), and `MICROS_VFS_MESSAGE_FUTIMENS` (`0x0004002e`, inline descriptor, `time_flags`, `atime_ns`, `mtime_ns`, `ctime_ns`).
   - To preserve the acyclic runtime SCC (`VFS` never calls `PM`), `lib/posix` resolves `UTIME_NOW` via `clock_gettime(CLOCK_REALTIME)` before calling `VFS` and passes `MICROS_VFS_UTIME_BOTH_NOW` when `times == NULL` or both elements are `UTIME_NOW`. `VFS` enforces POSIX ownership/permission rules: both `UTIME_OMIT` leaves timestamps unchanged after path/fd validation; `BOTH_NOW` requires root, owner, or `W_OK` (else `EACCES`); explicit or partial timestamp changes require root or owner (else `EPERM`).

4. **Atomic `pipe2()` and `dup3()` flags**:
   - Extend `MICROS_VFS_MESSAGE_PIPE` to decode `open_flags` from `payload[12..15]` allowing `0` or `MICROS_VFS_OPEN_NONBLOCK`, atomically setting `O_NONBLOCK` on both open file descriptions alongside `O_CLOEXEC`/`O_CLOFORK` descriptor flags.
   - Extend `MICROS_VFS_MESSAGE_DUP2` `flags` (`payload[4..7]`) with `MICROS_VFS_DUP2_REJECT_SAME` (`0x00000001`) so `dup3(fd, fd, flags)` atomically checks `fd` validity (`EBADF`) and rejects equal descriptors with `EINVAL` while preserving POSIX `dup2(fd, fd)` semantics when the flag is clear.

5. **Public POSIX headers and libc**:
   - Export `AT_FDCWD`, `AT_SYMLINK_NOFOLLOW`, `AT_REMOVEDIR`, `AT_SYMLINK_FOLLOW`, `AT_EACCESS`, `O_EXEC`, `O_SEARCH`, and `openat` in `<fcntl.h>`; `UTIME_NOW`, `UTIME_OMIT`, `fstatat`, `mkdirat`, `mkfifoat`, `fchmodat`, `utimensat`, and `futimens` in `<sys/stat.h>`; `fchdir`, `faccessat`, `fchownat`, `lchown`, `linkat`, `symlinkat`, `readlinkat`, `unlinkat`, `pipe2`, and `dup3` in `<unistd.h>`; and `renameat` in `<stdio.h>`.

## Consequences

- Closes `NYI-10` with genuine VFS-level directory-relative resolution, real persistent `RAMFS`/`MFS` timestamps and `st_nlink`, real `fchdir`, and atomic `pipe2`/`dup3`/`accept4` flags.
- Preserves full wire compatibility for all existing VFS/RAMFS/MFS callers and keeps the `PM -> VFS -> RAMFS/MFS` runtime dependency graph strictly acyclic.
- `NYI-11` through `NYI-13` remain explicitly tracked under ADR-0081 until implemented and verified.
