# ADR-0236: Pure-POSIX MFS v2 Administration Suite (`/bin/mkfs.mfs` and `/bin/fsck.mfs`)

- Status: Accepted
- Date: 2026-12-12

## Context

`micros` uses MFS v2 (`include/micros/mfs.h`, `servers/mfs/`) as its persistent block-backed POSIX filesystem (4096-byte blocks, 1024 inodes, direct + single-indirect + double-indirect block trees, 64-byte directory entries, FNV-1a 64-bit checksummed superblock, and a 12-slot redo journal). Until now, formatting MFS v2 images required the host Python build script or the server-internal `MICROS_MFS_MESSAGE_MKFS` IPC, and `micros` had no userland filesystem formatter, offline/image consistency verifier, or repair utility.

## Decision

1. **Pure-POSIX MFS v2 formatter (`/bin/mkfs.mfs`, `user/posix_tool_utils/tu_mfs.c`)**:
   - Add `/bin/mkfs.mfs` to `/bin/tutils` supporting `mkfs.mfs [-b blocks] [-f] [-q] <image>`.
   - Validates block count in `[64, 32768]` (`MICROS_MFS_MIN_TOTAL_BLOCKS..MICROS_MFS_MAX_TOTAL_BLOCKS`; defaulting to existing regular-file size / 4096 if `-b` is omitted), refuses overwriting an image with a non-zero superblock unless `-f` is supplied, initializes the inode bitmap (inodes `0` and `1`), zone bitmap (metadata blocks `0..34`, root data block `35`, and journal blocks `total_blocks - 13 .. total_blocks - 1`), 32-block inode table (root inode `1` with mode `040755`, `generation = 1`, `nlink = 2`, `size = 4096`), root directory block (`"."` and `".."`), and zeroed journal header, flushes via `fsync()`, and commits the FNV-1a 64-bit checksummed superblock (`magic = 0x3153464d`, `version = 2`, `mount_state = CLEAN`, `commit_seq = 1`) as the final step.

2. **Pure-POSIX MFS v2 consistency checker and repairer (`/bin/fsck.mfs`, `user/posix_tool_utils/tu_mfs.c`)**:
   - Add `/bin/fsck.mfs` to `/bin/tutils` supporting `fsck.mfs [-n | -y | -p] [-v] [-q] <image>` with standard exit codes (`0` = clean, `1` = errors repaired, `4` = errors left uncorrected, `8` = operational/usage error).
   - Performs five deterministic verification and repair passes over an MFS v2 volume image (heap-allocated working state so all RV64IMAC stack frames remain `< 768` bytes):
     1. **Superblock & Redo Journal**: verifies magic, version 2, geometry, zero reserved bytes, `commit_seq`, and FNV-1a checksum; replays valid committed `MFJ1` redo-journal transactions (verifying header and per-slot FNV-1a checksums) or clears torn/corrupt journal headers.
     2. **Directory Graph Walk**: BFS from root inode `1` validating `.` and `..`, unused zero slots, valid names, duplicate-name elimination, cycle / multi-parent directory breaking, dangling-dirent removal, and `file_type` reconciliation against target inode modes.
     3. **Orphan Reconciliation**: reconnects unreachable valid allocated regular files (`nlink > 0`) into `/lost+found/ino_<N>` (creating `/lost+found` if needed) and reclaims dead zero-link / non-canonical free inodes while preserving generation counters.
     4. **Block Tree, Cross-Link Resolution & Bitmap Rebuild**: validates direct, single-indirect, and double-indirect pointers against `[35, data_end)` and file extent, clones cross-linked data blocks shared by multiple inodes, reconciles `inode->nlink`, and rebuilds exact `imap` and `zmap` bitmaps (with zero tail padding).
     5. **Clean Commit**: writes repaired blocks, zeroes the journal header, sets `mount_state = MICROS_MFS_STATE_CLEAN`, updates `commit_seq` and FNV-1a `checksum`, and calls `fsync()`. In `-n` mode, opens read-only (`O_RDONLY`) and never mutates the image.

3. **Unified OS filesystem layout (`CMakeLists.txt`)**:
   - Add `user/posix_tool_utils/tu_mfs.c` to `posix_tool_utils_test` and `micros_posix_tool_utils`, and add `/bin/mkfs.mfs` and `/bin/fsck.mfs` hardlinks to `/bin/tutils` (expanding `/bin` from 150 to 152 entries).

## Consequences

- **Positive**:
  - Provides native on-target and host-portable MFS v2 formatting, read-only auditing, committed journal replay, bitmap/link repair, cross-link cloning, and `/lost+found` orphan recovery byte-for-byte compatible with `servers/mfs/`.
- **Negative**:
  - Adds one pure-POSIX C module (`tu_mfs.c`) to `/bin/tutils`.
- **Verification**:
  - `posix-tool-utils` host ASan/UBSan suite verifying `mkfs.mfs` formatting & overwrite guard, `fsck.mfs -n` strict read-only verification, repair of 10 distinct corruption classes (dirty state, bad checksum, committed journal replay, torn journal, zmap leak/missing bit, drifted `nlink`, bad dirent `file_type` / duplicates / dangling entries, orphan file `/lost+found` reconnection, dead orphan reclamation, and cross-linked block cloning), and real `servers/mfs/` `MOUNT` interoperability of both `mkfs.mfs`-formatted and `fsck.mfs`-repaired images (`mfs-core`).
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying on-target `mkfs.mfs`, corruption injection, `fsck.mfs -n` detection, `fsck.mfs -y` repair, cold-reboot persistence, overwrite guard, and `ls /bin | wc -l == 152`.
