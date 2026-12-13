# ADR-0241: Dynamic VFS Mount Table, Quota-Bounded `tmpfs`, Bind Mounts, and Per-Mount Security Enforcement

- Status: Accepted
- Date: 2026-12-13
- Related:
  - [ADR-0049](0049-vfs-service-and-application-io-protocol.md)
  - [ADR-0175](0175-posix-shared-memory-and-file-backed-mmap.md)
  - [ADR-0219](0219-scaled-mfs-v2-block-cache-and-sdk.md)
  - [ADR-0220](0220-vfs-character-devices-and-procfs.md)
  - [ADR-0235](0235-vfs-chroot-and-sticky-directory-protections.md)
  - [ADR-0237](0237-shebang-exec-rc-boot-and-graceful-shutdown.md)

## Context

`micros` supports a single root filesystem (`MFS` or `RAMFS`) plus static
synthetic overlays for `/dev` and `/proc` (`ADR-0220`), with `/proc/mounts`
hardcoded to three static lines. Administrators and applications have no
`mount(2)`/`umount(2)` interface, no in-memory temporary filesystem (`tmpfs`)
with byte quotas, no directory bind mounts (`MS_BIND`) for read-only `chroot`
jails, no runtime per-mount security enforcement (`MS_RDONLY`, `MS_NOSUID`,
`MS_NOEXEC`, `MS_NODEV`, `MS_REMOUNT`), and no `/etc/fstab` or `/bin/mount` /
`/bin/umount` utilities.

## Decision

### 1. Public `<sys/mount.h>` and VFS Mount Protocol

- Export standard public header `include/posix/sys/mount.h` (also shipped in
  `/usr/include/sys/mount.h`) declaring:
  - `MS_RDONLY` (`0x0001`), `MS_NOSUID` (`0x0002`), `MS_NODEV` (`0x0004`),
    `MS_NOEXEC` (`0x0008`), `MS_REMOUNT` (`0x0020`), `MS_BIND` (`0x1000`);
  - `MNT_FORCE` (`0x0001`), `MNT_DETACH` (`0x0002`);
  - `mount(source, target, fstype, flags, data)`, `umount(target)`, and
    `umount2(target, flags)`.
- Extend `include/micros/vfs.h` with:
  - `MICROS_VFS_MESSAGE_MOUNT = 0x00040030` carrying a read-granted
    `struct micros_vfs_mount_wire` (`328` bytes: flags, lengths, `fstype[16]`,
    `source[128]`, `target[128]`, `options[32]`);
  - `MICROS_VFS_MESSAGE_UMOUNT = 0x00040031` carrying a read-granted `target`
    path and `flags` (only `flags == 0` is accepted; unknown or unsupported
    flags fail explicitly);
  - `MICROS_VFS_RESULT_EXDEV = -57` mapped to `EXDEV` for cross-mount
    `rename(2)` and `link(2)`;
  - `MICROS_VFS_MAP_IO_AUTH_EXEC = 0x00000004` so `mmap(..., PROT_EXEC)`
    verifies `MS_NOEXEC` against VFS for both `MAP_PRIVATE` and `MAP_SHARED`
    file mappings;
  - raise `MICROS_VFS_RESIDENT_PAGE_LIMIT` from `240` to `336` pages
    (`1,344 KiB`) to house the static quota-bounded `tmpfs` pool and mount table
    within VFS's deterministic resident budget.

### 2. Dynamic VFS Mount Table (`servers/vfs/vfs_mount.c`)

- Maintain a bounded mount table (`MICROS_VFS_MOUNT_CAPACITY = 8`) in
  `struct micros_vfs_state`:
  - Slot `0` is always the mounted root filesystem (`mfs` or `ramfs`, mutable
    via `MS_REMOUNT`).
  - Slots `1..7` hold dynamic `MICROS_VFS_MOUNT_TMPFS` and
    `MICROS_VFS_MOUNT_BIND` mounts, each pinning both its covered
    `mountpoint_vnode` and its mounted `root_vnode` in `state->vnodes[]` and
    accounted in `vfs_vnode_user_count()`.
- Authorization and lifecycle:
  - `mount(2)` and `umount(2)` require `euid == 0` and a non-chrooted caller
    (otherwise `EPERM`).
  - Mounting over synthetic virtual paths (`/dev`, `/proc`), non-directories,
    or already-mounted targets (without `MS_REMOUNT`) is rejected explicitly.
  - `MS_REMOUNT` updates flags (`MS_RDONLY`, `MS_NOSUID`, `MS_NOEXEC`,
    `MS_NODEV`) and optional `tmpfs` `size=` quota atomically on an active mount
    (including `/`); transitioning `rw -> ro` fails with `EBUSY` if any open
    file on that mount holds write access or any writable `map_pin` targets it.
  - `umount(2)` rejects root `/` with `EBUSY`, non-mountpoints with `EINVAL`,
    and any dynamic mount with active open files, process `cwd`/`root`,
    `map_pins`, active spawn descriptors, or nested child mounts with `EBUSY`.
- Path traversal and cross-mount invariants:
  - Track `mount_id` on process `root`/`cwd`, open files, spawn transactions,
    and `map_pins` without increasing wire or per-process table sizes.
  - Component-by-component lookup crosses forward from `mountpoint_node` to
    `mount->root_node`, crosses backward on `..` from `mount->root_node` to
    `mount->mountpoint_node` before stepping to the parent directory (preserving
    `chroot` confinement and authoritative `getcwd()`), and propagates
    `mount_id` through `open`, `chdir`, `fchdir`, `chroot`, `statvfs`, and
    `execve`.
  - `rename(2)` and `link(2)` across distinct `mount_id`s fail with `EXDEV`.
  - `unlink(2)`, `rmdir(2)`, and `rename(2)` targeting an active mountpoint
    fail with `EBUSY`.
- Live `/proc/mounts`: dynamically rendered from `state->mounts[]` (showing
  source, target, fstype, and active options `rw`/`ro`, `nosuid`, `nodev`,
  `noexec`, `size=...k`) alongside `devfs` (`/dev`) and `proc` (`/proc`).

### 3. Quota-Bounded In-Memory `tmpfs` (`servers/vfs/vfs_tmpfs.c`)

- Back up to `4` concurrent `tmpfs` mounts with a deterministic static pool in
  VFS BSS: `64` inodes (`32` direct 4 KiB blocks per file, `128 KiB` max file
  size), `128` directory entries, and `64` x 4 KiB data blocks (`256 KiB` total
  data pool).
- Tag `tmpfs` node handles with bit 63 (`MICROS_VFS_TMPFS_NODE_TAG`) and mount
  ID in bits `48..50`, cleanly disjoint from `MFS` and `RAMFS` node handles, and
  dispatch them through a single `vfs_backend_call()` seam speaking the existing
  `struct micros_vfs_ramfs_request` protocol with zero IPC/grant overhead.
- Enforce per-mount `size=` byte quotas (default `64 KiB`, configurable up to
  `256 KiB` in 4 KiB blocks), unlink-while-open reference tracking, `statvfs`
  accounting, and complete resource reclamation on `umount(2)`.

### 4. Per-Mount Security Enforcement

- **`MS_RDONLY`**: mutating operations (`open` with write/create/trunc,
  `mkdir`, `rmdir`, `unlink`, `rename`, `link`, `symlink`, `mkfifo`, `truncate`,
  `ftruncate`, `chmod`, `fchmod`, `chown`, `fchown`, `utimens`, `futimens`,
  `AF_UNIX` `bind`, and `access(W_OK)`) fail with `EROFS`.
- **`MS_NOEXEC`**: `execve`/`spawn`, `open(..., O_EXEC)`, non-directory
  `access(..., X_OK)`, and `mmap(..., PROT_EXEC)` fail with `EACCES`.
- **`MS_NOSUID`**: `execve`/`spawn` suppresses `S_ISUID`/`S_ISGID` elevation
  and `statvfs` sets `ST_NOSUID`.
- **`MS_NODEV`**: opening character devices on a `nodev` mount fails with
  `EACCES`.

### 5. Pure-POSIX Administration Utilities, `/etc/fstab`, and `/etc/rc`

- Add pure-POSIX `/bin/mount` and `/bin/umount` in `user/posix_base_utils/`
  (`bu_mount.c`, hardlinked to `/bin/butils`, expanding `/bin` from `162` to
  `164` entries):
  - `mount` lists live `/proc/mounts`;
  - `mount [-t fstype] [-o opts] [--bind] source target` parses `ro`/`rw`,
    `noexec`/`exec`, `nosuid`/`suid`, `nodev`/`dev`, `remount`, `bind`, and
    `size=<N>[kKmM]`;
  - `mount -a` mounts entries from `/etc/fstab` (skipping `noauto`, comments,
    and already-mounted targets);
  - `umount target ...` unmounts mounted targets cleanly.
- Update `/bin/df` (`user/posix_base_utils/bu_sys.c`) to iterate `/proc/mounts`
  when invoked without path arguments so `mfs`, `tmpfs`, and bind mounts report
  accurate live usage.
- Seed `/etc/fstab` (`mfs /`, `proc /proc`, `devfs /dev`, and
  `tmpfs /run tmpfs rw,nosuid,nodev,noexec,size=64k 0 0`), create `/mnt` and
  `/run`, and invoke `mount -a` during `/etc/rc` boot initialization.

## Consequences

- `micros` gains a true multi-mount VFS namespace with quota-enforced RAM
  filesystems (`tmpfs`), container-grade read-only bind mounts inside `chroot`
  jails, and kernel/VFS-enforced `ro`/`noexec`/`nosuid`/`nodev`/`remount`
  security policies.
- VFS remains fully bounded in resident memory (`<= 336` pages) with exact
  vnode/open-file/mount-pin ownership invariants verified by native host and
  multi-hart QEMU tests.
