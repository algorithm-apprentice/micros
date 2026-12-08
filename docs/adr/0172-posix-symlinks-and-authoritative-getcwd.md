# ADR-0172: POSIX Symbolic Links, O_NOFOLLOW/lstat/readlink, and Authoritative getcwd

- Status: Accepted
- Date: 2026-12-08
- Refines: [ADR-0152](0152-persistent-minix-filesystem-and-durable-recovery.md),
  [ADR-0153](0153-vfs-mfs-root-filesystem.md),
  [ADR-0159](0159-vfs-namespace-mutations-and-named-fifos.md),
  [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)
- Milestone: Milestone 9 (`SOM-12`)

## Context

`MFS` already stores durable symbolic links (`MICROS_MFS_MESSAGE_SYMLINK`,
`MICROS_MFS_MESSAGE_READLINK`), while `RAMFS` and `VFS` did not expose symbolic
link creation, reading, or path-resolution traversal, `lstat()` simply called
`stat()`, and `getcwd()` returned a process-local string cache that did not
survive `exec()` or directory `rename()`. Completing POSIX.1-2024 symbolic
links and `getcwd()` under `SOM-12` requires:

- uniform symbolic link creation (`symlink()`), inspection (`lstat()`,
  `readlink()`), and path traversal (including `O_NOFOLLOW`, `O_CREAT | O_EXCL`
  on dangling links, `O_CREAT` creating through dangling links, trailing-slash
  directory enforcement, and bounded `ELOOP` detection) across both `RAMFS` and
  `MFS`; and
- authoritative `getcwd()` resolving the live physical working directory by
  walking parent directories (`..`) without stale process-local path caches.

## Decision

### 1. RAMFS and VFS Protocol Surface

- Extend `include/micros/ramfs.h` with `MICROS_RAMFS_MODE_SYMLINK = 0x0000a000`,
  `MICROS_RAMFS_SYMLINK_MAX = 256`, `MICROS_RAMFS_MESSAGE_SYMLINK = 0x00030010`,
  `MICROS_RAMFS_MESSAGE_READLINK = 0x00030011`, and
  `MICROS_RAMFS_RESULT_SYMLINK = -16` (returned when multi-component `LOOKUP`
  encounters a symlink so VFS falls back to its unified component walker).
  A `RAMFS` symlink occupies one node and one data block storing `1..256`
  non-NUL target bytes with mode `MICROS_RAMFS_MODE_SYMLINK | 0777`.
- Extend `include/micros/vfs.h` with:
  - `MICROS_VFS_OPEN_NOFOLLOW = 0x00000400` (in `MICROS_VFS_OPEN_DEFINED_MASK`),
  - `MICROS_VFS_STAT_NOFOLLOW = 0x00000001` (valid in `request->flags` for
    `MICROS_VFS_MESSAGE_STAT`),
  - `MICROS_VFS_SYMLINK_MAX = 256` and `MICROS_VFS_SYMLOOP_MAX = 8`,
  - `MICROS_VFS_MESSAGE_SYMLINK = 0x00040023` (two-path READ grant payload
    matching `RENAME`/`LINK`: `target\0` of `path_length` followed by
    `linkpath\0` of `count`),
  - `MICROS_VFS_MESSAGE_READLINK = 0x00040024` (READ|WRITE grant payload:
    `path\0` of `path_length` read by VFS, up to `count` target bytes written
    back without a NUL terminator and reported in `transferred_count`), and
  - `MICROS_VFS_RESULT_LOOP = -29` (mapped to `ELOOP`).
- Bridge `MICROS_VFS_RAMFS_SYMLINK` and `MICROS_VFS_RAMFS_READLINK` to both
  `RAMFS` (`servers/vfs/vfs_service_core.c`) and `MFS` (`servers/vfs/vfs_mfs.c`).

### 2. Unified VFS Symlink Resolution

- `vfs_namespace_lookup_path_checked` remains the single symlink-resolution
  engine for both root (`uid == 0`) and non-root callers on both `RAMFS` and
  `MFS`. The `uid == 0` single-hop fast path still runs for symlink-free paths;
  if the backend signals `MICROS_RAMFS_RESULT_SYMLINK` or returns a symlink
  that must be followed, lookup falls through cleanly to the component walker.
- Whenever a traversed component resolves to a symlink (and is not a final
  non-trailing-slash component with `lookup_final_symlink == true`), VFS
  increments the hop counter (failing with `MICROS_VFS_RESULT_LOOP` beyond
  `MICROS_VFS_SYMLOOP_MAX = 8`), reads the target via `MICROS_VFS_RAMFS_READLINK`
  using the backend bounce buffer, splices the target and remaining suffix
  in-place in the mutable working path buffer (failing with `RANGE` if the
  expanded path would reach `MICROS_VFS_PATH_MAX`), and continues from `/` for
  absolute targets or from the symlink's parent directory for relative targets.
- Trailing slashes force following the final symlink and require the resolved
  target to be a directory (`ENOTDIR` otherwise).
- `open()` passes `lookup_final_symlink` when `O_CREAT | O_EXCL` or `O_NOFOLLOW`
  is set: `O_CREAT | O_EXCL` rejects any existing final symlink (including
  dangling) with `EEXIST`, and `O_NOFOLLOW` rejects a final symlink with
  `ELOOP`. `open(..., O_CREAT)` without `O_EXCL`/`O_NOFOLLOW` follows a
  dangling symlink and creates the expanded target path.
- `stat()` follows the final symlink; `lstat()` sets `MICROS_VFS_STAT_NOFOLLOW`
  to inspect the symlink itself (unless a trailing slash forces traversal).
- `readlink()` resolves without following the final component, rejects
  non-symlinks with `EINVAL`, and copies `min(target_len, bufsize)` bytes with
  no NUL terminator.
- `unlink()`, `rmdir()`, `rename()`, `mkdir()`, `mkfifo()`, and `symlink()`
  resolve intermediate symlink directories and operate on the final component
  name without following a final symlink; `link()` follows `oldpath` and
  operates on `newpath` without following a final symlink.

### 3. Public POSIX Libc and Authoritative `getcwd()`

- Expose `O_NOFOLLOW` in `include/posix/fcntl.h` and `symlink()`/`readlink()`
  in `include/posix/unistd.h`.
- Implement `lstat()` via `MICROS_VFS_STAT_NOFOLLOW`, `symlink()` and
  `readlink()` via the VFS client in `lib/posix/`, and map
  `MICROS_VFS_RESULT_LOOP` to `ELOOP` in `lib/posix/posix_err.c`.
- Replace the cached-string `getcwd()` in `lib/posix/posix_unistd.c` with an
  authoritative parent-directory walk (`stat(".")`, `stat("..")`, `opendir("..")`,
  `readdir()`, `lstat()` matching `st_ino` until root) so `getcwd()` returns
  the canonical physical directory across `chdir()`, `exec()`, directory
  `rename()`, and symlinks without adding VFS state.

## Verification

- Native ASan/UBSan tests in `ramfs-core`, `vfs-core`, `vfs-service-core`,
  `vfs-mfs`, and `posix-libc` exercise symlink creation/readlink/unlink/rename,
  absolute/relative/chained symlinks, `ELOOP`, `lstat` vs `stat` (with and
  without trailing slash), `O_NOFOLLOW`, `O_CREAT | O_EXCL` and `O_CREAT` on
  dangling symlinks, active-spawn/long-path lookups, and RAMFS/MFS reference
  and block cleanup.
- Real RISC-V64 QEMU `test-qemu-posix-libc` and `test-qemu-mfs-root` verify
  `symlink()`, `readlink()`, `lstat()`, `stat()`, `O_NOFOLLOW`, `ELOOP`,
  dangling `O_CREAT`/`O_EXCL`, `getcwd()` across `chdir()` + `exec()` and
  directory `rename()`, persistent MFS symlinks across reboot, `80/80` MFS VFS
  resident pages, and exact `resources=baseline` restoration.
