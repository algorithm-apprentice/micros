# ADR-0219: Scaled Journaled MFS v2, LRU Data-Block Cache, Lifted VFS Vnode Index, and On-Disk POSIX SDK

- Status: Accepted
- Date: 2026-12-11

## Context

After [ADR-0214](0214-unified-full-posix-os-userland.md) through
[ADR-0218](0218-posix-networking-utilities-suite.md), `micros` boots an
8-service, 4-hart SMP, persistent-MFS, VirtIO-Net RISC-V64 operating system
carrying `/bin/sh`, 112 POSIX/development/networking commands, `/bin/c17`, and
full IEEE Std 1003.1-2024 + XSI (`_XOPEN_UNIX = 1`) libraries.

Three structural storage and VFS ceilings now block scaling `micros` into a
general-purpose on-disk development operating system:

1. **MFS 128-inode ceiling**: [ADR-0152](0152-persistent-minix-filesystem-and-durable-recovery.md)
   fixed `MICROS_MFS_INODE_CAPACITY = 128` (`4` inode-table blocks, `uint8_t`
   volume-walk indices in `servers/mfs/mfs_recovery.c`). Installing the 79 real
   POSIX.1-2024 public headers under `/usr/include/` alongside `/bin`, `/sbin`,
   `/lib`, `/etc`, and user build artifacts immediately exceeds 127 usable
   inodes.
2. **Single-indirect file limit and uncached data reads**: MFS v1 only supports
   8 direct + 1024 single-indirect blocks (4.03 MiB maximum file size) and
   reads every data/indirect block directly through VirtIO-BLK without a data
   cache, multiplying IPC and DMA traffic across repeated ELF loads, directory
   scans, and header reads.
3. **VFS 64-vnode ceiling with linear lookup**: `servers/vfs/vfs_core.h`
   coupled `MICROS_VFS_VNODE_CAPACITY` to `MICROS_RAMFS_NODE_CAPACITY` (64)
   and scanned the full vnode array on every `vfs_find_vnode_by_node()` lookup.

## Decision

1. **MFS On-Disk Format v2 (`include/micros/mfs.h`, `servers/mfs/`)**:
   - Advance `MICROS_MFS_ONDISK_VERSION` to `2`.
   - Lift `MICROS_MFS_INODE_CAPACITY` from `128` to `1024`
     (`MICROS_MFS_INODE_TABLE_BLOCKS = 32`, preserving the exact 32-bit
     `pending_atime` bitmask across all 32 inode-table blocks) and move
     `MICROS_MFS_FIRST_DATA_BLOCK` to `35` (`MICROS_MFS_MIN_TOTAL_BLOCKS = 64`).
   - Repurpose `reserved[0]` of the 128-byte `struct micros_mfs_disk_inode` as
     `uint32_t dindirect` (double-indirect root block pointer, leaving
     `reserved[8]` zeroed and keeping `sizeof(struct micros_mfs_disk_inode) == 128`).
     Lift `MICROS_MFS_FILE_SIZE_MAX` from 4.03 MiB to the full 128 MiB volume
     ceiling (`MICROS_MFS_MAX_TOTAL_BLOCKS * MICROS_MFS_BLOCK_SIZE`).
   - Support full sparse and dense read, write, truncate, block counting, and
     dirty-mount/fsck verification across direct, single-indirect, and
     double-indirect trees while staying strictly within `MICROS_MFS_JOURNAL_SLOTS = 12`
     (worst-case allocate/truncate/reclaim touches at most 8 blocks; completely
     freed L2 indirect blocks are read and released in `zmap` without taking
     journal slots).
   - Move `struct volume_walk` from the 4 KiB service stack into
     `struct micros_mfs_state` with `uint16_t` `parent`/`queue` indices
     supporting up to 65535 inodes.
   - Lift `MICROS_MFS_RESIDENT_PAGE_LIMIT` from `64` to `128` (512 KiB) across
     `include/micros/mfs.h`, `CMakeLists.txt`, and bootstrap fixture generators.

2. **Crash-Safe Bounded LRU Data-Block Cache (`servers/mfs/`)**:
   - Add a 16-slot (`64 KiB`, `MICROS_MFS_DATA_CACHE_SLOTS = 16`) LRU
     data-block cache inside `struct micros_mfs_state`.
   - `mfs_read_block()` checks active uncommitted journal edits first, then
     resident metadata blocks, then the data-block cache (copying into caller
     scratch on hit to eliminate eviction aliasing), and populates the LRU slot
     on `backend->read_block()` miss.
   - `install_edits()` refreshes cached data blocks only after journal commit,
     home-block writes, flush, and journal-header clear succeed.
   - `micros_mfs_state_initialize()`, `mkfs`, `mount`, `unmount`, and explicit
     `micros_mfs_invalidate_cache()` clear all cache slots so recovery and
     remount paths never observe stale cached data.

3. **Lifted VFS Vnode Cache and O(1) Hash Lookup (`servers/vfs/`)**:
   - Decouple `MICROS_VFS_VNODE_CAPACITY` from `MICROS_RAMFS_NODE_CAPACITY`,
     lifting VFS vnode capacity from `64` to `256`.
   - Maintain a 512-bucket chained hash index (`vnode_hash_head[512]` and
     `vnode_hash_next[256]`) inside `struct micros_vfs_state` so
     `vfs_find_vnode_by_node()` runs in O(1) expected time instead of linear
     capacity scans, and enforce exact hash-index consistency in
     `micros_vfs_state_validate()`.

4. **On-Disk `/usr/include` POSIX.1-2024 SDK (`tools/generate_mfs_root_image.py`, `CMakeLists.txt`)**:
   - Upgrade `tools/generate_mfs_root_image.py` to MFS v2 (`ONDISK_VERSION = 2`,
     `INODE_COUNT = 1024`, `FIRST_DATA = 35`, double-indirect file allocation)
     and add `--add-tree GUEST_DIR=HOST_DIR` for deterministic recursive
     directory packaging.
   - Expand the `build-os-full-image` persistent MFS root volume to `2048`
     blocks (`8 MiB`) and install all 79 real `include/posix/*.h` public
     headers (including `sys/`, `netinet/`, `arpa/`, `net/`) under
     `/usr/include/`.

## Consequences

- `micros` persistent MFS volumes now support up to 1023 live files/directories,
  files up to 128 MiB via double-indirect blocks, and cached block reads with
  unchanged journaled crash atomicity (`mfs-core`, `mfs-model`, `test-qemu-mfs`,
  `test-qemu-mfs-root`).
- VFS supports 256 concurrently active vnodes with O(1) node-to-vnode resolution
  (`vfs-core`, `vfs-model`, `vfs-mfs`).
- The unified full-POSIX OS image (`build-os-full-image`, `test-qemu-os-full`)
  ships the complete on-disk `/usr/include` POSIX.1-2024 header tree on an
  8 MiB persistent MFS volume, unblocking native on-target compilation against
  real system headers and static/shared libraries in subsequent stages.
