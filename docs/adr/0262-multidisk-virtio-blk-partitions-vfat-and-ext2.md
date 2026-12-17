# ADR-0262: Multi-Disk VirtIO-Blk, MBR/GPT Partition Discovery, FAT32 (`vfat`), and ext2 Storage

- Status: Accepted
- Date: 2026-12-17
- Deciders: `micros` maintainers

## Context

`micros` currently supports persistent `MFS v2` on a single root VirtIO-Blk
device (`BLK -> MFS -> VFS`), dynamic `tmpfs`/`MS_BIND` mounts (ADR-0241),
file-backed loopback devices (`/dev/loop0..3`), `MCRYPT1` encrypted volumes
(`/dev/mapper/*`), secondary `mount -t mfs` (ADR-0250), and host-guest
`virtio-9p` directory sharing over `PLATFORM_CONTROL` (ADR-0261).

To complete **Milestone 15.3** (interoperable on-disk storage and multi-disk
block layer), `micros` needs:

1. **Multi-disk VirtIO-Blk**: attaching secondary VirtIO-Blk drives alongside
   the primary root disk without disrupting `BLK -> MFS` root ownership or
   creating IPC cycles.
2. **MBR and GPT partition discovery**: standard disk partitioning
   (`/dev/vdb1..4`, `/dev/loop0p1..4`) with strict bounds, overlap, and GPT
   CRC32 verification entirely in user space.
3. **Standard interoperable `FAT32` (`mount -t vfat`) and `ext2` (`mount -t ext2`)**:
   read/write VFS filesystem backends and user-space formatters
   (`/bin/mkfs.vfat`, `/bin/mkfs.ext2`) interoperable with Linux (`mkfs.ext2`,
   `e2fsck -fn`, `debugfs`, and standard Microsoft FAT32 + VFAT LFN tooling),
   verified across cold reboots over both loopback and secondary VirtIO-Blk
   devices.

## Decision

Deliver **Milestone 15.3** with strict microkernel privilege separation (pure
hardware mechanism in the kernel; 100% of partition parsing, filesystem codecs,
and formatters in user space) and zero new kernel syscall numbers.

### 1. Deterministic Primary-vs-Secondary VirtIO-Blk Ownership

- **Descending FDT slot scan for primary `BLK`**: QEMU `virt` assigns `-device`
  instances to `virtio-mmio` buses from highest base address (`0x10008000`)
  downward (`0x10001000`), while `fdt.c` sorts `platform->virtio_slots[]` in
  ascending base-address order. `micros_virtio_blk_probe_and_init_slots()`
  scans FDT slots in descending order (`slot_count - 1` down to `0`), so the
  first `-device virtio-blk-device` passed on the QEMU command line (`hd0`, the
  root MFS image) always binds as the primary `BLK` disk regardless of how many
  secondary VirtIO-Blk drives are attached. Single-disk configurations bind the
  exact same disk in any slot.
- **Explicit MMIO ownership exclusion**: `blk_control` exposes
  `micros_blk_control_claimed_mmio_base()`, returning the MMIO base address
  bound by the `BLK` service (or `0` when no `BLK` service bound a disk).
  `PLATFORM_CONTROL` skips that exact MMIO base when discovering secondary
  VirtIO-Blk devices, and `BLK` skips slots already bound by `PLATFORM_CONTROL`,
  making dual-driver slot aliasing structurally impossible.

### 2. Pure-Mechanism Secondary VirtIO-Blk in `PLATFORM_CONTROL` (Syscall `27`)

Reuse `MICROS_SYSCALL_ABI_PLATFORM_CONTROL` (`27`, gated exclusively to
`MICROS_PRIVILEGE_PROFILE_VFS` via `MICROS_KERNEL_OPERATION_PLATFORM_CONTROL`,
serialized under `MICROS_LOCK_DOMAIN_KERNEL`) with three pure-mechanism
commands (up to `MICROS_PLATFORM_MAX_BLK_DEVICES = 4` secondary disks,
reusing `micros_virtio_blk_device` and `micros_virtio_blk_dma` in kernel BSS):

- `MICROS_PLATFORM_CONTROL_BLK_INFO = 5`: `(a1 = dev_index, a2 = user_out_ptr)`.
  Lazily probes unbound modern VirtIO-MMIO v2 `device_id == 2` slots in
  descending FDT order (skipping `micros_blk_control_claimed_mmio_base()`) on
  first invocation, returning `struct micros_platform_blk_info` (48 bytes:
  `version`, `device_index`, `slot_index`, `irq_source`, `flags` including
  `RO`/`FLUSH`/`PRIMARY_PRESENT`, `sector_size = 512`, `max_transfer_sectors = 8`,
  `mmio_base`, `capacity_sectors`).
- `MICROS_PLATFORM_CONTROL_BLK_TRANSFER = 6`:
  `(a1 = dev_index, a2 = direction [READ=1|WRITE=2], a3 = lba, a4 = sector_count [1..8], a5 = user_buf_ptr)`.
  Validates bounds, read-only flag, and 2-span Sv39 user page translation
  before issuing a synchronous polled `micros_virtio_blk_transfer()`.
- `MICROS_PLATFORM_CONTROL_BLK_FLUSH = 7`: `(a1 = dev_index)`. Issues
  `micros_virtio_blk_flush()` when `FLUSH` is negotiated (no-op success
  otherwise).

`struct micros_platform_snapshot` keeps its exact `1504`-byte ABI size by
repurposing `reserved0` into `blk_device_count`, and `/proc/platform` reports
bound secondary VirtIO-Blk slots cleanly.

### 3. Unified VFS Block Layer & Freestanding MBR/GPT Partition Parser

- **Freestanding parser (`include/micros/blk_part.h`, `lib/blk/blk_part.c`)**:
  parses both standard **MBR** (512-byte sector 0, `0x55AA` signature, 4
  primary entries) and **GPT** (protective MBR `0xEE`, LBA 1 `"EFI PART"`
  header with IEEE 802.3 CRC32 verification of both header and partition entry
  array, up to `MICROS_BLK_PART_MAX = 4` partitions per disk). Rejects
  zero-length, out-of-bounds, overlapping, or CRC-mismatched tables fail-closed.
- **Device naming & unified I/O (`servers/vfs/vfs_blk.c`)**:
  - When `BLK` owns the primary root disk (`PRIMARY_PRESENT`), secondary
    VirtIO-Blk disks appear as `/dev/vdb`..`/dev/vde` (and
    `/dev/vda`..`/dev/vdd` when no primary `BLK` disk is claimed).
  - Discovered partitions appear as `/dev/vd[a-e][1-4]` and
    `/dev/loop[0-3]p[1-4]`, all `S_IFBLK` `0600 root:root`.
  - VFS probes secondary VirtIO-Blk disks and their partitions once during root
    mount (before `init` signals ready), keeping monotonic I/O counters outside
    the baseline-compared `micros_vfs_state` metadata slice so post-init
    resource equality holds cleanly.
  - `MICROS_BLKCTL_RESCAN` (`8`) allows root to re-parse partitions on an
    idle, unmounted whole disk or loopback device.
  - Parent/child busy pinning enforces `EBUSY` if a whole disk is mounted or
    detached while any partition is open/mounted, or if a partition is mounted
    while the whole disk is mounted.
  - VFS exposes unified 512-byte sector (`vfs_blk_read_sectors` /
    `vfs_blk_write_sectors`), 4096-byte block, and flush I/O across loop,
    crypt, secondary VirtIO-Blk, and partition devices.

### 4. Interoperable `FAT32` (`mount -t vfat`) and `/bin/mkfs.vfat`

- **Freestanding codec (`include/micros/fat32.h`, `lib/fs/fat32.c`) & VFS
  backend (`servers/vfs/vfs_vfat.c`, `MICROS_VFS_MOUNT_KIND_VFAT = 6`, up to 2
  concurrent mounts)**:
  - Strictly validates FAT32 BPB (`BytsPerSec == 512`, `SecPerClus` power of 2
    in `1..64`, `RootEntCnt == 0`, `FATSz16 == 0`, `FATSz32 > 0`, `NumFATs` in
    `1..2`, `RootClus >= 2`, `0x55AA` signature, device capacity bounds) and
    reads/updates `FSInfo` (`0x41615252`/`0x61417272`/`0xAA550000`) on sync and
    unmount.
  - Mirrors every FAT mutation across all `NumFATs` copies (`FAT1 == FAT2`),
    masks entries to 28 bits preserving top 4 reserved bits, avoids bad cluster
    `0x0FFFFFF7`, and bounds every chain walk to `data_clusters` to fail closed
    (`EIO`) on circular FAT corruption.
  - Full **VFAT Long File Names (LFN)** + canonical collision-free **8.3 short
    name** generation (`~1`..`~999999`) with exact 8.3 checksum verification,
    case-insensitive lookup preserving exact LFN case on disk, `.`/`..`
    directory initialization (`.. = 0` for children of root per spec),
    cross-directory `RENAME` with cycle protection, `TRUNCATE`, `ATTR_READ_ONLY`
    via `CHMOD`, `STATVFS`, and explicit `ENOTSUP` for symlinks/hardlinks/FIFOs.
- **`/bin/mkfs.vfat`** (in `tutils`): formats any `S_ISREG` or `S_ISBLK` target
  `>= 256 KiB` with spec-compliant BPB, FSInfo, backup boot sector (sector 6),
  mirrored FAT1/FAT2, and clean root directory cluster.

### 5. Interoperable `ext2` (`mount -t ext2`) and `/bin/mkfs.ext2`

- **Freestanding codec (`include/micros/ext2.h`, `lib/fs/ext2.c`) & VFS backend
  (`servers/vfs/vfs_ext2.c`, `MICROS_VFS_MOUNT_KIND_EXT2 = 7`, up to 2
  concurrent mounts)**:
  - Supports Linux ext2 **Rev 0 and Rev 1 (`EXT2_DYNAMIC_REV`)** with `1024`,
    `2048`, and `4096`-byte block sizes (`s_first_data_block == 1` for 1 KiB
    blocks, `0` for 2/4 KiB), `128`- and `256`-byte inodes, and multi-block-group
    volumes.
  - Fail-closed feature negotiation: supports `INCOMPAT_FILETYPE` (`0x0002`),
    `RO_COMPAT_SPARSE_SUPER` (`0x0001`), `RO_COMPAT_LARGE_FILE` (`0x0002`),
    `RO_COMPAT_BTREE_DIR` (`0x0004`); rejects unknown `incompat` features
    (`ENOTSUP`) and restricts unknown `ro_compat` features to read-only mounts.
  - Full POSIX file types (`REG`, `DIR`, `SYMLINK`, `FIFO`, `SOCK`), 32-bit
    UID/GID (`osd2.linux2` high halves), `07777` mode bits, direct + single +
    double indirect block trees (covering `>64 MiB` even at 1 KiB blocks) with
    sparse hole reads, inline fast
    symlinks (`<= 60` bytes) and block-backed slow symlinks (`61..255` bytes),
    hardlinks (`LINK`), `ext2_dir_entry_2` CRUD with `rec_len` coalescing,
    accurate `i_blocks` (512-byte sectors), `bg_free_*_count` /
    `bg_used_dirs_count` / `s_free_*_count` accounting, open-then-unlink
    deferred reclamation, `STATVFS`, and `s_state` (`VALID_FS`) clean unmount.
- **`/bin/mkfs.ext2`** (in `tutils`): formats any `S_ISREG` or `S_ISBLK` target
  `>= 256 KiB` with Rev 1 `EXT2_DYNAMIC_REV` + `INCOMPAT_FILETYPE` + CSPRNG
  UUID passing Linux `e2fsck -fn` with zero errors.

### 6. Resource Budget & Validation

- Raise `MICROS_VFS_RESIDENT_PAGE_LIMIT` from `352` to `416` (`1664 KiB` out of
  `>100 MiB` free RAM) to accommodate the FAT32 and ext2 backends and bounded
  static scratch buffers without touching VFS's 4 KiB stack frame.
- Add host ASan/UBSan tests (`blk-part`, `fat32-ext2`, `vfs-storage-fs`, plus
  multi-disk cases in `virtio-rng-9p-mmio`) and a two-boot real RISC-V64 QEMU
  durability & host-interoperability CI gate (`test-qemu-storage`) verifying
  GPT + MBR partitioned secondary VirtIO-Blk disks, loopback disks, host-seeded
  Linux `mkfs.ext2` + FAT32 images, guest-formatted `mkfs.vfat` + `mkfs.ext2`
  images, cross-reboot persistence, `FAT1 == FAT2`, and host `e2fsck -fn` zero
  errors, plus 5-VirtIO coexistence (`blk0 + blk1 + net + rng + 9p`) in
  `test-qemu-os-full`.

## Consequences

- `micros` can exchange persistent disk images and physical/virtual partitioned
  storage volumes bidirectionally with Linux, macOS, and Windows hosts over
  both `FAT32` and `ext2`.
- All partition and filesystem parsing stays strictly in user-space `VFS` and
  freestanding `lib/` codecs; kernel attack surface grows by only 3 bounded
  pure-mechanism sector I/O commands on the existing `VFS`-only
  `PLATFORM_CONTROL` syscall.
- Multi-disk VirtIO-Blk coexists deterministically with root `BLK -> MFS`,
  `virtio-net`, `virtio-rng`, and `virtio-9p` without slot conflicts or IPC
  cycles.
