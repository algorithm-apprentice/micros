# ADR-0277: VFS Secondary-Filesystem Decoupling, Budget Reclamation, and User-Space `vfatd` & `p9fsd`

- Status: Accepted
- Date: 2026-12-23
- Context: Milestone 27.1 (VFS Architecture Upgrade Phase 1 - Secondary FS Decoupling & Budget Reclamation)

## Context

Following [ADR-0273](0273-independent-userspace-filesystem-services.md), `micros`
introduced the strictly acyclic `/proc/fs_driver` user-space filesystem bridge
and three `RS`-supervised daemons (`/sbin/iso9660d`, `/sbin/memfsd`,
`/sbin/ext2fsd`). However, the static `micros-vfs-service.elf` binary in the
production 11-service `MICROS_BUILD_FULL_OS` profile remained at
`507 / 512` resident pages (leaving only `5` pages of headroom) for two
concrete, measured reasons:

1. **Monolithic secondary FS backends and VirtIO-9p DMA inside `VFS`**:
   `vfs_ext2.c` + `lib/fs/ext2.c` (including `7 KiB` of unused `ext2_format`
   static BSS), `vfs_vfat.c` + `lib/fs/fat32.c` + `state->vfat_vols`, and
   `vfs_9p.c` + `lib/p9/p9_wire.c` + `lib/virtio/virtio_9p.c` +
   `state->p9_vols` + a `7`-page (`28 KiB`) VirtIO-9p DMA arena were compiled
   into `VFS` even in `MICROS_BUILD_FULL_OS`. Moreover, `VFS` eagerly mapped
   and claimed VirtIO-9p MMIO on boot in `vfs_virtio_periph.c`, preventing an
   independent `RS`-supervised user-space 9P driver from claiming the device
   via `DEVICE_CONTROL`.
2. **Oversized wired in-VFS `tmpfs` pool**:
   `state->tmpfs` statically pinned `148` wired pages (`128` data blocks =
   `512 KiB` plus `256` dirents = `67.6 KiB` plus `128` inodes) inside
   `micros-vfs-service.elf` even though `/sbin/memfsd` now provides full
   decoupled user-space in-memory filesystems with dynamic RAM and SEF Live
   Update.

## First-Principles Constraints

1. **Complete MINIX-3-style secondary FS isolation in `FULL_OS`**:
   - Every secondary interoperable filesystem (`iso9660`, `memfs`, `ext2`,
     `vfat`, `9p`) must have a freestanding, pure user-space, `RS`-supervised
     daemon over the acyclic `/proc/fs_driver` bridge with independent fault
     isolation, SEF Live Update, and `RS` automatic crash reincarnation.
   - VirtIO-9p hardware ownership must follow the exact `DEVICE_CONTROL` model
     established by `/sbin/virtio-rngd` ([ADR-0265](0265-userspace-mmio-dma-drivers-dynamic-rs-and-full-recovery.md))
     and `/sbin/inputd` ([ADR-0272](0272-userspace-fb-input-and-multivt-console.md)):
     `VFS` reads only device metadata (including the 9P mount tag) during early
     platform discovery and leaves the VirtIO-9p MMIO slot unmapped and
     unclaimed so `/sbin/p9fsd` can claim exclusive MMIO + 7-page DMA ownership
     from `RS`.
2. **Zero regression in minimal RAMFS test profiles and host unit suites**:
   - Minimal 6-service RAMFS regression gates (`test-qemu-storage`,
     `test-qemu-virtio-periph`) and host CTests (`vfs-storage-fs`,
     `vfs-9p-platform`) do not boot `RS`. Gating built-in `ext2`/`vfat`/`9p`
     behind `MICROS_VFS_BUILTIN_SECONDARY_FS` (`0` in `MICROS_BUILD_FULL_OS`,
     `1` in minimal RAMFS/host test profiles) keeps every existing gate green
     while completely removing built-in `ext2`/`vfat`/`9p` code, volume tables,
     scratch overlays, and `7`-page 9P DMA storage from the production `VFS`
     binary.
   - Built-in `vfs_mfs_blk.c` (`~3` pages, zero extra DMA) remains enabled so
     direct `mount -t mfs /dev/mapper/vault` encrypted volumes continue working
     unchanged.
3. **Bounded wired `VFS` `tmpfs` and clean freestanding invariants**:
   - Convergence of wired bootstrap `tmpfs` to `32` blocks (`128 KiB`, still
     supporting `VFS_TMPFS_DEFAULT_BYTES = 65536`, two simultaneous `64 KiB`
     mounts, and `128 KiB` max single-file size) and `128` dirents reclaims
     `104` wired pages without breaking any POSIX or container `tmpfs` contract.
   - Zero kernel changes, zero new syscalls, `/usr/include` at `108` headers,
     `/bin` at `169` entries, `lib/bsd/*.c < 5,000` LOC, `/lib/ld.so <= 127`
     pages, and zero implicit RV64 memory libcalls in `lib/fs/`, `lib/p9/`, and
     `lib/virtio/` under `micros_vfatd` and `micros_p9fsd`.

## Decision

1. **Expand `/proc/fs_driver` concurrent slot capacity (`include/micros/userfs.h`)**:
   - Increase `USERFS_SLOT_MAX` from `4` to `6`, `VFS_USERFS_HANDLE_CAP` from
     `24` to `32`, and `VFS_USERFS_CWD_CAP` from `8` to `12` so all five
     decoupled FS daemons (`iso9660d`, `memfsd`, `ext2fsd`, `vfatd`, `p9fsd`)
     can run and mount simultaneously with spare capacity.
   - Define control sockets `VFAT_SOCKET_PATH` (`/var/run/vfat.sock`) and
     `P9FS_SOCKET_PATH` (`/var/run/p9fs.sock`).
2. **Pure user-space FAT32 + VFAT LFN service (`lib/fs/vfat_fs.{h,c}`, `/sbin/vfatd`)**:
   - Freestanding read-write Microsoft FAT32 + VFAT LFN engine over generic
     byte I/O callbacks (`vfat_fs_io`) reusing `lib/fs/fat32.c`.
   - Stable on-disk `node_id` encoding (directory cluster with bit 47 clear;
     `(dir_cluster, entry_index)` with bit 47 set for files) so live mounts and
     open file descriptors survive both SEF Live Update and `RS` `kill -9`
     reincarnation seamlessly.
3. **Pure user-space VirtIO-9p + 9P2000.L service (`lib/fs/p9_fs.{h,c}`, `/sbin/p9fsd`)**:
   - Freestanding 9P2000.L engine over generic `p9_fs_io.transact` callback
     reusing `lib/p9/p9_wire.c`, with sequential-index-to-64-bit-cookie
     `Treaddir` pagination (safe on Linux host `ext4` HTree 64-bit cookies),
     LRU-bounded open fid cache, transient clunked path-op fids, and compact
     SEF Live Update handle serialization (`p9_fs_serialize`/`p9_fs_deserialize`)
     that re-walks open paths after hardware handoff.
   - `/sbin/p9fsd` claims its VirtIO-9p MMIO window and 7-page DMA arena
     exclusively from `RS` via `DEVICE_CONTROL`, discovers the hardware mount
     tag, registers `("9p", tag)` on `/proc/fs_driver`, and cleanly resets/
     unmaps/unpins hardware before SEF Live Update handoff.
4. **Production `VFS` decoupling & budget reclamation**:
   - Introduce `MICROS_VFS_BUILTIN_SECONDARY_FS` (`0` in `MICROS_BUILD_FULL_OS`,
     `1` otherwise), removing `vfs_ext2.c`, `vfs_vfat.c`, `vfs_9p.c`,
     `lib/fs/ext2.c`, `lib/fs/fat32.c`, `lib/p9/p9_wire.c`,
     `lib/virtio/virtio_9p.c`, their volume tables, scratch overlays, and the
     7-page VirtIO-9p DMA arena from production `micros-vfs-service.elf`.
   - Probe VirtIO-9p mount tags metadata-only in `vfs_virtio_periph.c` when
     `MICROS_VFS_BUILTIN_SECONDARY_FS == 0` so `/proc/platform` continues to
     report `(9p) tag=...` while leaving the device unclaimed for `/sbin/p9fsd`.
   - Trim wired in-VFS `tmpfs` to `VFS_TMPFS_BLOCK_CAPACITY = 32` (`128 KiB`)
     and `VFS_TMPFS_DIRENT_CAPACITY = 128`, reclaiming `128` wired pages
     (`512 KiB`) in `micros-vfs-service.elf` (`507 -> 379 / 512` pages).

## Verification

- Host ASan/UBSan CTests: `vfatfs-core`, `p9fs-core`, `iso9660-core`,
  `memfs-core`, `ext2fs-core`, `vfs-core`, `vfs-storage-fs`, `vfs-9p-platform`,
  `blk-crypt`, `container`, `sandbox`, plus Python tests
  `test_build_netbsd_os_image` and `test_check_no_libcalls`.
- `tools/check_no_libcalls.py` enforcing zero implicit RV64 memory libcalls in
  `micros_vfatd` (`lib/fs`) and `micros_p9fsd` (`lib/fs`, `lib/p9`, `lib/virtio`).
- `micros-vfs-service.elf` resident page count verified well below `400 / 512`.
- Real 4-hart QEMU E2E gate (`test-qemu-userfs`):
  - Simultaneous `RS` supervision & `/bin/mount` of all 5 decoupled FS servers
    (`/sbin/iso9660d`, `/sbin/memfsd`, `/sbin/ext2fsd`, `/sbin/vfatd`,
    `/sbin/p9fsd` with live VirtIO-9p `-M/-D 7` delegation);
  - Full read/write/LFN/mkdir/rename/truncate/unlink/chmod/symlink/statvfs
    workloads on `/mnt/vfat` and `/mnt/9p`, verified directly on the host
    shared directory and extracted FAT32 image;
  - Zero-downtime SEF Live Update of `/sbin/vfatd` and `/sbin/p9fsd` (preserving
    live mounts and open shell fds across handoff) plus hard `kill -9` crash
    isolation and `RS` automatic reincarnation;
  - Regression pass on `test-qemu-storage`, `test-qemu-virtio-periph`,
    `test-qemu-os-full-core`, and host `e2fsck -fn` (0 errors).
