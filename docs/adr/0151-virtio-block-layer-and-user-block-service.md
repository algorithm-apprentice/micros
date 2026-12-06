# ADR-0151: VirtIO Block Layer and User-Space Block Service (BLK)

- Status: Accepted
- Date: 2026-12-06
- Deciders: micros maintainers
- Milestone: Milestone 8 (Node U: persistent storage, part 1)

## Context

`micros` v0.1 and Milestone 7 (`DS`, `SCHED`, `RS`) run entirely from volatile
RAMFS and embedded seeds. Milestone 8 (`Node U`) requires persistent storage on
RISC-V64 QEMU `virt`: a VirtIO block layer, a persistent POSIX filesystem,
durable mount/recovery boundaries, and an asynchronous file-backed VM protocol.

On RISC-V64 QEMU `virt` without an IOMMU, VirtIO-MMIO block devices
(`0x10001000..0x10008000`, `virtio-blk-device`, VirtIO-MMIO modern version 2)
perform DMA using raw guest-physical addresses. Allowing an arbitrary user
service to supply physical DMA addresses would violate Sv39 isolation. At the
same time, keeping block caching, request protocols, statistics, and service
discovery outside supervisor mode is required by the `micros` microkernel
architecture.

## Decision

Split the VirtIO block layer cleanly across the kernel/user trust boundary:

### 1. Bounded kernel mechanism (`kernel/blk/`, syscall 17)

- Map the eight QEMU `virt` VirtIO-MMIO device slots (`0x10001000..0x10008000`,
  8 pages) as supervisor-only R/W leaves inside the existing `0x10000000` L0
  page table (zero additional kernel page-table frames).
- Define privilege profile `MICROS_PRIVILEGE_PROFILE_BLK = 11` (`"BLK"`) with
  exclusive `kernel_operations = MICROS_KERNEL_OPERATION_BLK_CONTROL` (`0x20`),
  `operations = RECEIVE | CALL | REPLY | REPLY_RECEIVE`, `send_targets = 0`,
  `notify_targets = 0`, and `call_targets` restricted to `BOOTSTRAP_LAUNCHER`
  plus optional installed `DS` and/or `RS`.
- Allow `VFS` (and `PM` in test topologies) to include optional `BLK` in
  `call_targets` when `BLK` is installed. `APPLICATION` never holds direct
  `BLK` authority.
- Add `MICROS_SYSCALL_ABI_BLK_CONTROL = 17` callable strictly by
  `MICROS_PRIVILEGE_PROFILE_BLK` with three bounded mechanism commands:
  - `MICROS_BLK_CONTROL_IDENTIFY` (`1`): probe and initialize the first
    VirtIO-MMIO modern v2 block device (`DeviceID == 2`), negotiate
    `VIRTIO_F_VERSION_1`, `VIRTIO_BLK_F_FLUSH`, and `VIRTIO_BLK_F_RO`, and
    return a versioned 32-byte `struct micros_blk_device_info` into validated
    user memory.
  - `MICROS_BLK_CONTROL_TRANSFER` (`2`): execute one synchronous bounded
    `READ` (`1`) or `WRITE` (`2`) of `1..8` contiguous 512-byte sectors
    (`512..4096` bytes) between a validated user buffer (failure-atomic Sv39
    span translation) and the VirtIO-blk device via one kernel-owned,
    page-aligned, isolated physical DMA bounce page and virtqueue. Writes to a
    read-only device or out-of-range LBAs fail before touching hardware.
  - `MICROS_BLK_CONTROL_FLUSH` (`3`): submit a durable `VIRTIO_BLK_T_FLUSH`
    barrier to the VirtIO-blk device so committed writes survive cold reboot.

No block cache, filesystem layout, request policy, or IPC policy resides in the
kernel.

### 2. User-space block service (`servers/blk/`, `include/micros/blk.h`)

- `BLK` runs as a standalone freestanding RISC-V64 service ELF
  (`micros-blk-service.elf`, resident budget `48` pages,
  `-Wframe-larger-than=1792`), optionally publishes `"service.blk"`
  (`MICROS_DS_TYPE_ENDPOINT`, `MICROS_DS_FLAG_PUBLIC`) in `DS`, and serves
  version-`1` 48-byte typed IPC messages (`0x00090001..0x00090006`):

| Message | Value | Exact 48-byte little-endian payload layout |
| --- | --- | --- |
| `MICROS_BLK_MESSAGE_INFO` | `0x00090001` | `[0..3] version=1`, `[4..47] zero` |
| `MICROS_BLK_MESSAGE_READ` | `0x00090002` | `[0..3] version=1`, `[4..7] flags=0`, `[8..15] lba` (512-byte sector), `[16..19] sector_count` (`1..8`), `[20..23] data_grant` (`WRITE`), `[24..47] zero` |
| `MICROS_BLK_MESSAGE_WRITE` | `0x00090003` | `[0..3] version=1`, `[4..7] flags` (`0` or `MICROS_BLK_WRITE_FLAG_FUA`), `[8..15] lba`, `[16..19] sector_count` (`1..8`), `[20..23] data_grant` (`READ`), `[24..47] zero` |
| `MICROS_BLK_MESSAGE_FLUSH` | `0x00090004` | `[0..3] version=1`, `[4..47] zero` |
| `MICROS_BLK_MESSAGE_STATS` | `0x00090005` | `[0..3] version=1`, `[4..47] zero` |
| `MICROS_BLK_MESSAGE_RESULT` | `0x00090006` | `[0..3] version=1`, `[4..7] request_type`, `[8..11] result` (`int32_t`), `[12..15] aux0`, `[16..23] val0`, `[24..31] val1`, `[32..39] val2`, `[40..47] val3` |

- `MICROS_BLK_MESSAGE_INFO` result fields: `aux0 = flags` (`bit 0 = read_only`,
  `bit 1 = flush_supported`), `val0 = capacity_sectors`,
  `val1 = sector_size` (`512`), `val2 = block_size` (`4096`),
  `val3 = cache_blocks` (`16`).
- `MICROS_BLK_MESSAGE_READ` / `WRITE` result fields: `aux0 = transferred_sectors`,
  `val0 = lba`, `val1 = transferred_bytes`, `val2 = 0`, `val3 = 0`.
- `MICROS_BLK_MESSAGE_FLUSH` result fields: `aux0 = flushed_blocks`,
  `val0..val3 = 0`.
- `MICROS_BLK_MESSAGE_STATS` result fields: `aux0 = dirty_blocks`,
  `val0 = read_ops`, `val1 = write_ops`, `val2 = cache_hits`,
  `val3 = cache_misses`.
- All data transfers between clients and `BLK` use non-transitive exact-direction
  grants (`WRITE` grant for `READ`, `READ` grant for `WRITE`) copied through
  `BLK`'s bounded 4 KiB resident bounce buffer.
- `BLK` maintains an `O(1)` 16-block (64 KiB) 4 KiB-aligned LRU write-back block
  cache indexed by a 32-slot open-addressed hash table with an intrusive
  doubly-linked LRU list. Unaligned or multi-block sector transfers (`1..8`
  sectors) span at most two 4 KiB blocks and are handled atomically with respect
  to caller grants (a failed grant copy never mutates cached or disk state).
  `MICROS_BLK_WRITE_FLAG_FUA` and `MICROS_BLK_MESSAGE_FLUSH` flush dirty blocks
  and issue a hardware `MICROS_BLK_CONTROL_FLUSH` barrier.

## Consequences

- Sv39 isolation is strictly preserved: user space never constructs or supplies
  physical DMA addresses.
- Block caching, dirty eviction, grant validation, and DS discovery live in
  portable user-space C verified by native unit (`blk-core`, `blk-control`) and
  16,384-step randomized differential (`blk-model`) tests with sanitizers.
- Real two-boot RISC-V64 QEMU integration (`test-qemu-blk`) proves end-to-end
  persistence across separate cold QEMU boots on the same backing raw disk image
  through `virtio-blk-device`, providing the durable substrate for the
  persistent filesystem (`MFS`) and file-backed VM protocols in Milestone 8.

## References

- [ADR-0043](0043-static-bootstrap-launcher.md)
- [ADR-0047](0047-tty-console-handoff-and-serial-protocol.md)
- [ADR-0148](0148-data-store-service-registry.md)
- [ADR-0149](0149-user-space-scheduler-policy.md)
- [Roadmap](../roadmap.md)
- [Development DAG](../architecture/development-dag.md)
