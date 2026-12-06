# ADR-0152: Persistent MINIX-Style Filesystem Server (MFS) and Durable Recovery Boundaries

- Status: Accepted
- Date: 2026-12-06
- Deciders: micros maintainers
- Milestone: Milestone 8 (Node U: persistent storage, part 2)

## Context

With [ADR-0151](0151-virtio-block-layer-and-user-block-service.md), `micros`
provides a durable VirtIO-MMIO v2 block layer and user-space `BLK` service
(`MICROS_PRIVILEGE_PROFILE_BLK = 11`). Milestone 8 next requires a persistent
POSIX-capable filesystem with metadata, link, rename, truncate, advisory
locking, and `fsync` semantics plus explicit durable mount and crash-recovery
boundaries that survive cold reboot scenarios.

## Decision

Introduce a standalone, zero-kernel-privilege user-space filesystem server
`MFS` (`servers/mfs/`, `micros-mfs-service.elf`) backed by `BLK` over typed IPC
and exact-direction grants.

### 1. Privilege profile and trust boundary

- Define `MICROS_PRIVILEGE_PROFILE_MFS = 12` (`"MFS"`) with
  `kernel_operations = 0`, `operations = RECEIVE | CALL | REPLY | REPLY_RECEIVE`,
  `send_targets = 0`, `notify_targets = 0`, and `call_targets` restricted to
  `BOOTSTRAP_LAUNCHER` plus installed `BLK` and optional installed `DS` / `RS`.
- Allow `VFS` (and `PM` in test topologies) to include optional `MFS` in
  `call_targets` when `MFS` is installed. `APPLICATION` never holds direct
  `MFS` authority.
- `MFS` never touches hardware or physical memory directly; all disk I/O flows
  through `BLK` (`MICROS_BLK_MESSAGE_*`) using bounded non-transitive grants.

### 2. On-disk 4 KiB MINIX-inspired layout (`include/micros/mfs.h`)

All on-disk structures are fixed-size little-endian structs aligned to 4 KiB
blocks (`total_blocks >= 16`):

- **Block 0 (Superblock, 4096 bytes)**: `magic = 0x3153464d` (`"MFS1"`),
  `version = 1`, `block_size = 4096`, `total_blocks`, `inode_count = 128`,
  `imap_block = 1`, `zmap_block = 2`, `inode_table_block = 3`,
  `first_data_block = 7`, `mount_state` (`CLEAN = 1`, `DIRTY = 2`),
  `mount_generation`, `commit_seq`, and a 64-bit FNV-1a checksum over bytes
  `[0..4087]` at `[4088..4095]`.
- **Block 1 (Inode Bitmap)**: allocation bitmap for inodes `1..127` (inode `0`
  reserved; inode `1` is root `/`).
- **Block 2 (Zone Bitmap)**: allocation bitmap for 4 KiB blocks
  `0..total_blocks-1` (metadata blocks `0..6` permanently allocated).
- **Blocks 3..6 (Inode Table)**: 128 x 128-byte `struct micros_mfs_disk_inode`
  entries containing `mode` (file type `REG`/`DIR`/`SYMLINK` + 12-bit POSIX
  permissions), `generation`, `uid`, `gid`, `nlink`, `flags`, `size`, `atime`,
  `mtime`, `ctime`, `direct[8]` (32 KiB inline), and `indirect` (single
  indirect 4 KiB block holding up to 1024 `uint32_t` block indices).
- **Directory Blocks**: arrays of 64-byte `struct micros_mfs_dirent` records
  (`inode`, `name_len` `1..56`, `file_type`, `name[56]`; 64 entries per block).

### 3. Durable mount, write ordering, and dirty-mount crash recovery

- **Write ordering**: new data blocks, indirect blocks, and initialized inodes
  are written before the directory entry referencing them; unlinked directory
  entries are removed before freeing unreferenced inode/data blocks.
- **Open-unlinked POSIX semantics**: unlinking an inode with active open
  references (`open_refs > 0`) removes its directory entry and decrements
  `nlink`, deferring inode/block reclamation until `PUTNODE` drops the last
  reference.
- **Dirty-mount crash recovery (`mount_state == DIRTY`)**: if a prior session
  terminated without clean `UNMOUNT`, `MOUNT` traverses the reachable directory
  tree from root inode `1`, reconciles `nlink` counts, rebuilds the authoritative
  inode and zone bitmaps, reclaims orphaned unreferenced inodes and blocks
  (including open-unlinked orphans left across a crash), writes repaired
  metadata, flushes through `BLK`, and reports `(recovered_inodes,
  recovered_blocks)` in the `MOUNT` reply.
- **Clean `UNMOUNT` and `FSYNC`**: `FSYNC` commits dirty metadata/data via
  `BLK FLUSH` and updates `commit_seq`; `UNMOUNT` flushes all state and writes
  `mount_state = CLEAN` with a final `BLK FLUSH`.

### 4. IPC protocol (`include/micros/mfs.h`, `0x000a0001..0x000a0016`)

`MFS` serves version-`1` 48-byte little-endian typed IPC messages (all unused
trailing bytes must be zero; all path/data/stat payloads pass via exact-
direction grants):

| Message | Value | Exact 48-byte little-endian payload layout |
| --- | --- | --- |
| `MICROS_MFS_MESSAGE_MKFS` | `0x000a0001` | `[0..3] version=1`, `[4..7] flags=0`, `[8..15] timestamp`, `[16..47] zero` |
| `MICROS_MFS_MESSAGE_MOUNT` | `0x000a0002` | `[0..3] version=1`, `[4..7] flags=0`, `[8..47] zero` |
| `MICROS_MFS_MESSAGE_UNMOUNT` | `0x000a0003` | `[0..3] version=1`, `[4..7] flags=0`, `[8..47] zero` |
| `MICROS_MFS_MESSAGE_LOOKUP` | `0x000a0004` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] dir_ino`, `[12..15] dir_gen`, `[16..19] name_grant` (`READ`), `[20..23] name_len`, `[24..47] zero` |
| `MICROS_MFS_MESSAGE_CREATE` | `0x000a0005` | `[0..3] version=1`, `[4..7] mode`, `[8..11] dir_ino`, `[12..15] dir_gen`, `[16..19] name_grant` (`READ`), `[20..23] name_len`, `[24..27] uid`, `[28..31] gid`, `[32..39] timestamp`, `[40..47] zero` |
| `MICROS_MFS_MESSAGE_MKDIR` | `0x000a0006` | Same layout as `CREATE` |
| `MICROS_MFS_MESSAGE_SYMLINK` | `0x000a0007` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] dir_ino`, `[12..15] dir_gen`, `[16..19] name_grant` (`READ`), `[20..23] name_len`, `[24..27] target_grant` (`READ`), `[28..31] target_len`, `[32..35] uid`, `[36..39] gid`, `[40..47] timestamp` |
| `MICROS_MFS_MESSAGE_READLINK` | `0x000a0008` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ino`, `[12..15] gen`, `[16..19] buf_grant` (`WRITE`), `[20..23] buf_len`, `[24..47] zero` |
| `MICROS_MFS_MESSAGE_LINK` | `0x000a0009` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] dir_ino`, `[12..15] dir_gen`, `[16..19] target_ino`, `[20..23] target_gen`, `[24..27] name_grant` (`READ`), `[28..31] name_len`, `[32..39] timestamp`, `[40..47] zero` |
| `MICROS_MFS_MESSAGE_UNLINK` | `0x000a000a` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] dir_ino`, `[12..15] dir_gen`, `[16..19] name_grant` (`READ`), `[20..23] name_len`, `[24..31] timestamp`, `[32..47] zero` |
| `MICROS_MFS_MESSAGE_RMDIR` | `0x000a000b` | Same layout as `UNLINK` |
| `MICROS_MFS_MESSAGE_RENAME` | `0x000a000c` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] old_dir`, `[12..15] old_dir_gen`, `[16..19] old_name_grant` (`READ`), `[20..23] old_name_len`, `[24..27] new_dir`, `[28..31] new_dir_gen`, `[32..35] new_name_grant` (`READ`), `[36..39] new_name_len`, `[40..47] timestamp` |
| `MICROS_MFS_MESSAGE_READ` | `0x000a000d` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ino`, `[12..15] gen`, `[16..23] offset`, `[24..27] length` (`1..4096`), `[28..31] data_grant` (`WRITE`), `[32..39] timestamp`, `[40..47] zero` |
| `MICROS_MFS_MESSAGE_WRITE` | `0x000a000e` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ino`, `[12..15] gen`, `[16..23] offset`, `[24..27] length` (`1..4096`), `[28..31] data_grant` (`READ`), `[32..39] timestamp`, `[40..47] zero` |
| `MICROS_MFS_MESSAGE_TRUNCATE` | `0x000a000f` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ino`, `[12..15] gen`, `[16..23] new_size`, `[24..31] timestamp`, `[32..47] zero` |
| `MICROS_MFS_MESSAGE_STAT` | `0x000a0010` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ino`, `[12..15] gen`, `[16..19] stat_grant` (`WRITE`), `[20..23] stat_len` (`80`), `[24..47] zero` |
| `MICROS_MFS_MESSAGE_SETATTR` | `0x000a0011` | `[0..3] version=1`, `[4..7] attr_mask`, `[8..11] ino`, `[12..15] gen`, `[16..19] mode`, `[20..23] uid`, `[24..27] gid`, `[28..31] zero`, `[32..39] atime`, `[40..47] mtime` |
| `MICROS_MFS_MESSAGE_GETDENTS` | `0x000a0012` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] dir_ino`, `[12..15] dir_gen`, `[16..19] cursor`, `[20..23] buf_grant` (`WRITE`), `[24..27] buf_len`, `[28..47] zero` |
| `MICROS_MFS_MESSAGE_LOCK` | `0x000a0013` | `[0..3] version=1`, `[4..7] op` (`SETLK`/`GETLK`), `[8..11] ino`, `[12..15] gen`, `[16..19] owner_id`, `[20..23] lock_type` (`RDLCK`/`WRLCK`/`UNLCK`), `[24..31] start`, `[32..39] length` (`0`=to EOF), `[40..47] zero` |
| `MICROS_MFS_MESSAGE_FSYNC` | `0x000a0014` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ino` (`0`=volume), `[12..15] gen`, `[16..47] zero` |
| `MICROS_MFS_MESSAGE_PUTNODE` | `0x000a0015` | `[0..3] version=1`, `[4..7] flags=0`, `[8..11] ino`, `[12..15] gen`, `[16..47] zero` |
| `MICROS_MFS_MESSAGE_RESULT` | `0x000a0016` | `[0..3] version=1`, `[4..7] request_type`, `[8..11] result` (`int32_t`), `[12..15] aux0`, `[16..19] aux1`, `[20..23] aux2`, `[24..31] val0`, `[32..39] val1`, `[40..47] val2` |

## Consequences

- Complete persistent POSIX storage (`MFS -> BLK -> VirtIO-MMIO v2`) executes
  without adding any supervisor-mode filesystem code or privilege.
- Deterministic native unit (`mfs-core`), randomized crash-recovery differential
  model (`mfs-model`), standalone ELF (`build-mfs-service-image`), and two-boot
  dirty-recovery QEMU integration (`test-qemu-mfs`) prove data/metadata
  durability and crash consistency end to end.
- Provides the persistent backing store required by the asynchronous
  file-backed VM interface (Milestone 8 Part 3) and Milestone 9 POSIX semantics.

## References

- [ADR-0048](0048-ramfs-service-and-vfs-filesystem-protocol.md)
- [ADR-0049](0049-vfs-service-and-application-io-protocol.md)
- [ADR-0151](0151-virtio-block-layer-and-user-block-service.md)
- [Roadmap](../roadmap.md)
- [Development DAG](../architecture/development-dag.md)
