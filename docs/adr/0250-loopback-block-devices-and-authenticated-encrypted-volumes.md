# ADR-0250: Loopback Block Devices, Authenticated Encrypted Volumes, and Secondary MFS Mounts

- Status: Accepted
- Date: 2026-12-15
- Deciders: `micros` maintainers

## Context

`micros` provides persistent MFS v2 storage over VirtIO-Blk (`BLK` -> `MFS` ->
`VFS`), dynamic VFS mounts (`tmpfs` and `MS_BIND` per ADR-0241), and MFS v2
administration tools (`/bin/mkfs.mfs` and `/bin/fsck.mfs` per ADR-0236), but it
lacks:

1. File-backed loopback block devices (`/dev/loop0`..`/dev/loop3`) for
   attaching disk images as real `S_IFBLK` devices.
2. Authenticated disk encryption (`/dev/mapper/<name>`) protecting data at rest
   against both confidentiality compromise and offline ciphertext tampering.
3. Live secondary `mount -t mfs` support over `/dev/loop*` and `/dev/mapper/*`,
   plus standard administration utilities (`/bin/losetup` and
   `/bin/cryptsetup`).

## Decision

Introduce **Stage N13**: pure user-space loopback block devices, LUKS-inspired
authenticated encrypted volumes (`MCRYPT1`), secondary MFS v2 mounting over
block devices, `/proc/blk` observability, `<sys/blkdev.h>`, and pure-POSIX
`/bin/losetup` + `/bin/cryptsetup`.

### 1. Acyclic Microkernel Placement (Zero New Kernel Syscalls)

- All loopback block attachment, encrypted volume mapping, key zeroization,
  and secondary MFS v2 volume mounting reside in user-space (`VFS` + portable
  `lib/blk/blk_crypt.c`), preserving the strict acyclic service graph
  `App -> VFS -> MFS -> BLK` with zero new kernel syscalls and zero cycles.
- Root-only (`euid == 0`) control operations arrive over a dedicated,
  grant-checked `MICROS_VFS_MESSAGE_BLKCTL` (`0x00040035`) message (with public
  C wrappers in `<sys/blkdev.h>` exported from `/lib/crt0.elf`).
- Non-root callers, chrooted callers, and `pledge`-sandboxed callers are
  explicitly rejected with `EPERM`.

### 2. Loopback Block Devices (`/dev/loop0`..`/dev/loop3`)

- VFS exposes 4 loopback block devices (`/dev/loop0`..`/dev/loop3`, `S_IFBLK`,
  mode `0600`, `root:root`) under `/dev`.
- Attaching a backing regular file (`size >= 4096` bytes; capacity rounded down
  to whole 4 KiB blocks) pins its VFS vnode so the backing file cannot be
  unlinked, renamed, or truncated (`EBUSY`) while attached, and rejects
  duplicate attachment of the same file (`EBUSY`).
- Detaching fails with `EBUSY` if any open file descriptor, active crypt
  mapping, or active secondary MFS mount references the loop device.
- Standard `open`, `read`, `write`, `pread`, `pwrite`, `lseek`, `fstat`/`stat`,
  and `fsync` operate at arbitrary byte offsets with bounds and read-only
  (`EROFS`) enforcement.

### 3. Authenticated Encrypted Volumes (`MCRYPT1` & `/dev/mapper/<name>`)

- `lib/blk/blk_crypt.{h,c}` implements the freestanding, constant-time
  **`MCRYPT1`** authenticated encrypted block format:
  - **Cipher**: RFC 8439 ChaCha20-Poly1305 AEAD per 4096-byte plaintext block.
  - **KDF**: PBKDF2-HMAC-BLAKE2s-256 (RFC 7693) with 256-bit per-keyslot CSPRNG
    salt and configurable iteration count (default `1024`, max `65536`).
  - **Block 0 (`MCRYPT1` header, 4096 B)**: magic `"MCRYPT1\0"`, version `1`,
    128-bit CSPRNG `volume_uuid`, geometry (`tag_blocks`, `data_blocks`), 2
    independent AEAD-wrapped master-key slots (`luksFormat`, `luksAddKey`,
    `luksKillSlot`), and a 256-bit keyed BLAKE2s header MAC.
  - **Blocks `1 .. tag_blocks`**: 32-byte per-block metadata records
    (`tag[16]`, monotonic `nonce_counter`, `reserved`), 128 records per 4 KiB
    block.
  - **Blocks `1 + tag_blocks ..`**: encrypted 4 KiB data blocks. Each block `i`
    derives a unique subkey `BLAKE2s-256(master_key, "MCRYPT1-BLK-KEY" || uuid || le64(i))`,
    uses nonce `le32(0) || le64(nonce_counter)` (`counter >= 1`), and binds AAD
    `uuid || le64(i) || le64(nonce_counter)` to prevent block-swapping and
    cross-volume replay attacks.
  - Uninitialized blocks (`counter == 0`) are accepted as all-zero plaintext
    only if both tag and ciphertext are all-zero; any 1-bit ciphertext, tag,
    swap, or header modification fails closed with `EIO` and increments
    `auth_fails` in `/proc/blk`.
- `CRYPT_OPEN` unwraps the master key inside VFS and immediately zeroizes the
  passphrase buffer; the master key never leaves VFS, never appears in
  `/proc/blk`, and is volatile-zeroized on `CRYPT_CLOSE` and system quiesce.
- Active mappings appear as `/dev/mapper/<name>` (`S_IFBLK`, `0600 root:root`,
  capacity `data_blocks * 4096`).

### 4. Secondary `mount -t mfs` Over Block Devices & Utilities

- VFS extends its dynamic mount table with `MICROS_VFS_MOUNT_KIND_MFS_BLK` (up
  to 2 concurrent secondary MFS v2 mounts over `/dev/loop*` or
  `/dev/mapper/*`), implementing bit-for-bit on-disk compatible MFS v2
  (`0x3153464d`, version 2, FNV-1a superblock checksum, direct/indirect/
  double-indirect blocks, `CLEAN`/`DIRTY` mount state) so `/bin/mkfs.mfs` and
  `/bin/fsck.mfs` work directly on `/dev/loop*` and `/dev/mapper/*`.
- `/bin/tutils` gains pure-POSIX `/bin/losetup` and `/bin/cryptsetup`
  (`181` `/bin` utilities), and `/bin/mkfs.mfs` + `/bin/fsck.mfs` accept both
  `S_ISREG` and `S_ISBLK`.

## Consequences

- Full encrypted persistent storage works live on 4-hart QEMU across cold
  reboots: `losetup` -> `cryptsetup luksFormat/luksOpen` -> `mkfs.mfs` ->
  `mount -t mfs` -> POSIX file workloads -> `umount` -> `fsck.mfs` ->
  `cryptsetup luksClose` -> `losetup -d` with exact baseline resource cleanup.
- Tampered ciphertext or headers are cryptographically detected and rejected
  with `EIO` rather than silently corrupting mounted filesystems.
