# ADR-0273: Independent User-Space Filesystem Services Decoupled from Monolithic `VFS`

- Status: Accepted
- Date: 2026-12-22
- Context: Milestone 24.3 (MINIX 3 parity Phase 2 - Independent User-Space FS Services)

## Context

In MINIX 3, `VFS` acts as a thin mount-table, descriptor, path-resolution, and
permission multiplexer while individual filesystems (`mfs`, `ext2`, `isofs`,
in-memory FS, etc.) execute as isolated, `RS`-supervised user-space servers
with independent fault domains and SEF Live Update.

`micros` already runs its root filesystem (`MFS` / native `ext2`) in an
isolated `MFS` server process, while secondary mounts (`tmpfs`, `vfat`, `ext2`,
`9p`, secondary `mfs`) were compiled inside `servers/vfs/` (bringing
`micros-vfs-service.elf` to `507 / 512` resident pages). Adding further
filesystems (such as ECMA-119 ISO 9660) directly into `VFS` would exhaust the
`512`-page `VFS` budget and defeat microkernel fault isolation.

## First-Principles Constraints

1. **Strictly acyclic IPC graph (zero VFS deadlock)**:
   - A dynamic `RS`-supervised user-space filesystem server runs as a normal
     POSIX process that performs standard VFS syscalls (`open`, `pread`,
     `pwrite`, `fsync`, pidfile/statefile I/O, Unix control sockets) on its
     backing image file or block device (`/dev/vdb*`, `/dev/loop*`, `.iso`,
     `.img`).
   - Therefore `VFS` must **never** issue a synchronous blocking `CALL` to a
     dynamic user-space FS server. Instead, `VFS` uses a **driver-pulled async
     bridge** (`/proc/fs_driver`, root-only `0600`, same acyclic model as
     `/proc/fb_driver` in [ADR-0272](0272-userspace-fb-input-and-multivt-console.md)):
     - Each FS daemon opens `/proc/fs_driver`, registers `(fs_type, tag,
       root_node_id, readonly)` into one of `USERFS_SLOT_MAX = 4` concurrent
       channels, and polls its fd in a standard event loop.
     - Standard POSIX `mount -t <fs_type> <tag> <target>` binds the registered
       channel as `VFS_MOUNT_KIND_USERFS` in `state->mounts[]` (visible in
       `/proc/mounts`, respecting `mnt_ns`, `MS_RDONLY`, `MS_NOEXEC`,
       `MS_NOSUID`, `chroot`, `unveil`, `pledge`, and `EXDEV` cross-mount
       checks).
     - When any client performs a path or descriptor operation under a
       `USERFS` mount, `VFS` parks **only** that client (`VFS_WAITER_USERFS`,
       48 B inside `union vfs_waiter`), wakes the matching FS daemon, and
       immediately continues servicing all other processes (including the FS
       daemon's own `pread`/`pwrite` backing I/O).
     - Open descriptors (`VFS_OBJECT_VIRTUAL` with `VFS_VIRT_SUB_USERFS`) carry
       stable daemon-owned `node_id`s so `close()`, `exit()`, `detach()`, and
       `umount` (even after driver crash) never block on the FS daemon.
2. **Fault isolation, `RS` crash recovery, and zero-downtime SEF Live Update**:
   - If a user-space FS daemon crashes (`kill -9`) or disconnects, `VFS`
     immediately wakes any parked clients on that slot with `EIO` without
     affecting `VFS`, root `/`, or any other mounted FS daemon.
   - Re-registering the same `(fs_type, tag)` on `/proc/fs_driver` after `RS`
     reincarnation or SEF Live Update (`service update`) atomically re-attaches
     the live mount slot while preserving mounted paths, `cwd`, and open file
     descriptors.
3. **Zero kernel changes and bounded `VFS` resident budget (`<= 512` pages)**:
   - Unify the four mutually-exclusive, single-threaded secondary FS static
     scratch arenas in `VFS` (`vfs_ext2.c`, `vfs_9p.c`, `vfs_mfs_blk.c`,
     `vfs_vfat.c`, with `vfs_blk.c` already forbidding loop/crypt backing on
     secondary FS mounts) into one shared `union vfs_fs_scratch`, reclaiming
     `~8` pages inside `micros-vfs-service.elf` before adding `vfs_userfs.c`.
   - Preserve zero kernel changes, zero new syscalls, `/usr/include` at `108`
     headers, `/bin` at `169` entries, `lib/bsd/*.c < 5,000` LOC,
     `/lib/ld.so <= 127` pages, and zero implicit RV64 memory libcalls in
     `lib/fs/` (`tools/check_no_libcalls.py`).

## Decision

1. **VFS scratch arena unification & `include/micros/userfs.h`**:
   - Overlay mutually-exclusive single-threaded VFS secondary FS scratch
     buffers into `union vfs_fs_scratch`.
   - Define the `/proc/fs_driver` binary protocol (`USERFS_OP_*`,
     `USERFS_DRV_OP_REGISTER`, `struct userfs_req`, `struct userfs_resp`,
     `struct userfs_dirent`, `USERFS_SLOT_MAX = 4`).
2. **Freestanding pure user-space FS engines (`lib/fs/`)**:
   - `lib/fs/iso9660.{h,c}`: ECMA-119 ISO 9660 + Rock Ridge (`NM`/`PX`/`SL`)
     read-only filesystem engine (`iso9660-core` CTest).
   - `lib/fs/memfs.{h,c}`: full read-write in-memory POSIX filesystem engine
     with SEF Live Update state serialization (`memfs-core` CTest).
   - `lib/fs/ext2_fs.{h,c}`: independent read-write Linux ext2 Rev 0/1 engine
     over generic `pread`/`pwrite`/`fsync` callbacks (`ext2fs-core` CTest).
3. **Acyclic `VFS` `VFS_MOUNT_KIND_USERFS` bridge (`servers/vfs/vfs_userfs.c`)**:
   - Root-only `/proc/fs_driver` (`0600`), up to 4 simultaneous mounted FS
     servers, full POSIX path/fd/dir/symlink/hardlink/rename/chmod/chown/
     truncate/statvfs/fsync/chdir/fchdir semantics, central `chroot`/`unveil`/
     `pledge`/`MS_RDONLY`/`EXDEV` enforcement, instant crash `EIO` wake, and
     transparent `REATTACH` across SEF Live Update and `RS` crash recovery.
4. **Three dynamic `RS`-supervised user-space FS daemons**:
   - `/sbin/iso9660d` (`iso9660`), `/sbin/memfsd` (`memfs`), and
     `/sbin/ext2fsd` (`ext2fsd`), all supporting `/sbin/service up|update|down`
     and SEF Live Update.

## Verification

- Host ASan/UBSan CTests: `iso9660-core`, `memfs-core`, `ext2fs-core`,
  `vfs-core`, `sandbox`, plus full suite (`125/125`).
- `tools/check_no_libcalls.py` enforcing `lib/fs/` objects under
  `micros_iso9660d`, `micros_memfsd`, and `micros_ext2fsd`.
- Real 4-hart QEMU E2E gate (`test-qemu-userfs`):
  - Simultaneous `/sbin/iso9660d` (`/mnt/iso`), `/sbin/memfsd` (`/mnt/mem`),
    and `/sbin/ext2fsd` (`/mnt/ext2`) mounted via standard `/bin/mount`;
  - Real ECMA-119 + Rock Ridge `.iso` read/readdir/symlink/`EROFS` checks;
  - Full read/write/mkdir/rename/symlink/hardlink/chmod/truncate/cd/pwd/df/tar
    workloads on `/mnt/mem` and `/mnt/ext2`;
  - Non-root `EPERM` on `/proc/fs_driver` and `mount`, `EXDEV` cross-mount
    `mv`, and `unveil` isolation;
  - Zero-downtime SEF Live Update (`lu_transfers=1`) of all three daemons
    preserving live mounts, `memfsd` files, and an open fd across `ext2fsd`
    live update;
  - Live `kill -9` crash isolation & `RS` automatic reincarnation of
    `/sbin/ext2fsd` while `/mnt/iso`, `/mnt/mem`, and `/` remain unaffected;
  - Clean `umount`, `resources=baseline`, and host `e2fsck -fn` (0 errors) on
    both the OS root disk and the `ext2fsd`-modified ext2 volume image.
