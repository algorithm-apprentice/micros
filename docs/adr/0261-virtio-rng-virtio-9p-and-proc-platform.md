# ADR-0261: FDT-Discovered VirtIO-RNG Hardware Entropy, VirtIO-9p (9P2000.L) Host-Guest Directory Sharing, and Live `/proc/platform`

- Status: Accepted
- Date: 2026-12-17
- Refines: ADR-0220, ADR-0231, ADR-0241, ADR-0244, ADR-0250, ADR-0260

## Context

Milestone 15.1 ([ADR-0260](0260-generic-fdt-platform-discovery-and-multi-board-bringup.md))
replaced hardcoded QEMU `virt` platform addresses with single-pass FDT discovery
(`kernel/platform/fdt.c`, `kernel/platform/platform_info.c`), enabling the same
`kernel/micros.elf` binary to boot on both QEMU `virt` and QEMU `sifive_u`.

Three gaps remain for interoperable VirtIO peripherals and live platform
introspection (Milestone 15.2):

1. **Entropy quality**: Both `VM` ASLR (`MICROS_VM_DYNAMIC_READ_ENTROPY` in
   `kernel/vm/vm_dynamic_syscall.c`) and `VFS`'s `/dev/urandom` ChaCha20 CSPRNG
   (`servers/vfs/vfs_virtual.c`) currently seed solely from `riscv_read_time()`,
   hart ID, and endpoint counters. QEMU `virt` provides modern VirtIO-MMIO v2
   `virtio-rng-device` (VirtIO 1.2 device ID `4`), which delivers host hardware
   entropy over a single request virtqueue with zero configuration space.
2. **Host-guest directory sharing**: Exchanging source trees, build artifacts,
   and test fixtures between host and guest currently requires rebuilding an MFS
   disk image or running SCP/HTTP over VirtIO-Net. QEMU `virt` provides modern
   VirtIO-MMIO v2 `virtio-9p-device` (VirtIO 1.2 device ID `9`, 9P2000.L), which
   exposes host directories directly by `mount_tag` over a single request-response
   virtqueue.
3. **Runtime platform observability**: The kernel holds the authoritative FDT
   platform registry (`micros_platform_info()`), including root `model`,
   `compatible`, `timebase-frequency`, Sv39 CPU hart IDs, UART geometry, PLIC
   binding, optional RTC, and `virtio,mmio` slots, but user space has no `/proc`
   interface to inspect the discovered hardware or live probed VirtIO devices.

## Decision

### 1. Shared VirtIO-MMIO v2 definitions and boot-time peripheral discovery

Extract common VirtIO-MMIO v2 register offsets, status bits, split-virtqueue
descriptor structures, and `struct micros_virtio_mmio_ops` into
`include/micros/virtio_mmio.h`, shared across `virtio-blk`, `virtio-net`,
`virtio-rng`, and `virtio-9p`.

Add two pure, host-testable modern VirtIO-MMIO v2 (`version == 2`) drivers in
`kernel/platform/`:

- **`virtio_rng_mmio.{h,c}` (Device ID `4`)**:
  - Negotiates `VIRTIO_F_VERSION_1`, verifies `FEATURES_OK`, configures queue `0`
    (`4`-descriptor split virtqueue), and writes `DRIVER_OK`.
  - `micros_virtio_rng_read_bytes()` submits a single device-writable bounce
    buffer descriptor, loops cleanly across short `used.len` completions per
    VirtIO 1.2 Section 5.4.6 up to a bounded retry limit, tracks cumulative
    `bytes_generated`, and fails closed (`STATUS = 0`, `initialized = false`) on
    timeout or malformed `used.id`/`used.len`.
- **`virtio_9p_mmio.{h,c}` (Device ID `9`)**:
  - Supports up to `MICROS_PLATFORM_MAX_P9_DEVICES = 4` concurrent FDT
    `virtio-9p` shares.
  - Negotiates `VIRTIO_F_VERSION_1` and `VIRTIO_9P_F_MOUNT_TAG` (`bit 0`),
    reads `tag_len` (`uint16_t`) and `tag[tag_len]` from `REG_CONFIG` (`0x100`)
    using a `CONFIG_GENERATION`-verified byte-exact `read8` MMIO retry loop
    (avoiding out-of-bounds 32-bit reads past QEMU's `2 + tag_len` config
    aperture), validates non-empty printable ASCII (`1..31` bytes, no NUL or
    `/`), and configures queue `0` (`8`-descriptor split virtqueue).
  - `micros_virtio_9p_transact()` submits a 2-descriptor request-response chain
    (`[tx_bounce (R), rx_bounce (W)]`), waits for `used.idx`, validates
    `used.id == 0` and `7 <= used.len <= rx_cap`, and fails closed on hardware
    timeout or protocol framing error.
  - The kernel driver performs **zero 9P2000.L protocol parsing or filesystem
    policy**; it provides only a bounded raw VirtIO-MMIO frame transport.

Invoke `micros_platform_control_probe_devices()` once in
`kernel/boot/boot_foundation.c` immediately after `boot_enable_mmu()` (after all
FDT `virtio,mmio` slots are Sv39-mapped and before secondary harts start):

- Perform read-only identification register reads (`MAGIC_VALUE`, `VERSION`,
  `DEVICE_ID`, `VENDOR_ID`) across all FDT `virtio,mmio` slots without resetting
  `virtio-blk` or `virtio-net` slots so `BLK` and `NET` initialize independently.
- Initialize the first modern `virtio-rng` slot and up to `4` modern `virtio-9p`
  slots.

### 2. Least-privilege `PLATFORM_CONTROL` kernel syscall (`27`)

Add syscall `MICROS_SYSCALL_ABI_PLATFORM_CONTROL = 27`
(`include/micros/syscall_abi.h`) and privilege bit
`MICROS_KERNEL_OPERATION_PLATFORM_CONTROL = UINT64_C(0x1000)`
(`include/micros/bootstrap.h`, keeping `sizeof(struct micros_privilege_profile) == 64`
and `MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12` unchanged).

Authorization (`kernel/platform/platform_control_core.c`) requires:
- `process->privilege_profile == MICROS_PRIVILEGE_PROFILE_VFS`, and
- `(profile->kernel_operations & MICROS_KERNEL_OPERATION_PLATFORM_CONTROL) != 0`.

`kernel/boot/bootstrap_manifest_profiles.c` allows `VFS` to hold either `0`
(preserving all existing minimal manifest fixtures) or
`MICROS_KERNEL_OPERATION_PLATFORM_CONTROL` (enabled in
`kernel/boot/init_shell_bootstrap.c` across shell, net, MFS, and full-OS
profiles). All other profiles (including `APPLICATION`) are rejected with
`MICROS_SYSCALL_ABI_UNAUTHORIZED`.

Four pure-mechanism commands (`include/micros/platform_control.h`) execute under
`MICROS_LOCK_DOMAIN_KERNEL` (preserving rank-ordered SMP locks and
`sizeof(struct micros_lockstat_snapshot) == 528`):

1. `MICROS_PLATFORM_CONTROL_QUERY_INFO (1)`: writes a versioned, fixed-size
   `struct micros_platform_snapshot` (FDT board/CPU/UART/PLIC/RTC metadata, live
   VirtIO slot inventory, RNG status/bytes, and 9P mount tags) to validated user
   memory.
2. `MICROS_PLATFORM_CONTROL_READ_ENTROPY (2)`: reads `1..64` bytes from the
   probed `virtio-rng` device into validated user memory; returns
   `MICROS_SYSCALL_ABI_STATE` explicitly when no hardware RNG is present (no
   silent fallback in the kernel).
3. `MICROS_PLATFORM_CONTROL_P9_INFO (3)`: writes `struct micros_p9_device_info`
   for `device_index` (`0..3`) to validated user memory.
4. `MICROS_PLATFORM_CONTROL_P9_TRANSACT (4)`: validates all user spans (`tx`,
   `rx`, `rx_len_out`) up front for failure atomicity (`7..8208` bytes) and
   executes one synchronous VirtIO-9p virtqueue RPC.

Additionally, `MICROS_VM_DYNAMIC_READ_ENTROPY`
(`kernel/vm/vm_dynamic_syscall.c`) mixes 8 bytes of `virtio-rng` hardware
entropy (when present) with `riscv_read_time() ^ hart_mix`, automatically
upgrading `VM` ASLR to hardware-backed entropy while preserving fallback on
platforms without `virtio-rng` (such as `sifive_u`).

### 3. Hardware-seeded `/dev/urandom` and `/proc/platform` in `VFS`

Extend `struct micros_vfs_io` (`servers/vfs/vfs_core.h`) with four optional
callbacks wired in `servers/vfs/vfs_service.c` to `PLATFORM_CONTROL`:
`query_platform_info`, `read_hw_entropy`, `p9_info`, and `p9_transact`.

- **Hardware-seeded CSPRNG (`servers/vfs/vfs_virtual.c`)**:
  - `csprng_seed_if_needed()` requests 32 bytes (256 bits) via
    `io->read_hw_entropy` and mixes them into `state->csprng_key` alongside
    timer/endpoint state before wiping temporary stack buffers.
  - Periodic reseeding (`every 64 reads` for `/dev/urandom`, and every read for
    `/dev/random` when hardware entropy is available) continues mixing fresh
    `virtio-rng` bytes without blocking or failing when hardware RNG is absent.
- **`/proc/platform` (`MICROS_VFS_VIRT_PROC_PLATFORM = 0x0036`)**:
  - Read-only (`0444`) virtual file listed in `/proc`, formatted from
    `io->query_platform_info` with deterministic key-value lines covering
    `model`, `compatible`, `source`, `timebase_hz`, `boot_hart`, `online_harts`,
    `sv39_cpus`, `uart`, `plic`, `rtc`, `rng`, `virtio_slots`, and each probed
    `virtio[i]` entry (including `id`, human-readable kind, and 9P `tag`).

### 4. User-space 9P2000.L wire codec and VFS `mount -t 9p`

Keep 100% of 9P2000.L protocol handling in user space:

- **Pure wire codec (`include/micros/p9_wire.h`, `lib/p9/p9_wire.c`)**:
  - Portable C17 encoders and strictly bounds-checked decoders for 9P2000.L:
    `Tversion`/`Rversion` (`"9P2000.L"`), `Tattach`/`Rattach`, `Twalk`/`Rwalk`,
    `Tlopen`/`Rlopen`, `Tlcreate`/`Rlcreate`, `Tmkdir`/`Rmkdir`,
    `Tsymlink`/`Rsymlink`, `Treadlink`/`Rreadlink`, `Tlink`/`Rlink`,
    `Tread`/`Rread`, `Twrite`/`Rwrite`, `Treaddir`/`Rreaddir` (plus entry
    iterator), `Tgetattr`/`Rgetattr`, `Tsetattr`/`Rsetattr`, `Tstatfs`/`Rstatfs`,
    `Tfsync`/`Rfsync`, `Tunlinkat`/`Runlinkat`, `Trenameat`/`Rrenameat`,
    `Tclunk`/`Rclunk`, and `Rlerror` (explicit Linux errno translation).
- **VFS 9P mount backend (`servers/vfs/vfs_9p.c`, `MICROS_VFS_MOUNT_KIND_9P = 5`)**:
  - Supports up to `MICROS_VFS_9P_CAPACITY = 2` concurrent 9P mounts, matched
    by `mount_tag` passed as the `source` argument to
    `mount -t 9p <tag> <target>` (accepting standard `ro`/`rw`/`nosuid`/`nodev`/
    `noexec` flags and optional `trans=virtio,version=9p2000.L` data options in
    both `VFS` and `/bin/mount`).
  - Uses `MICROS_VFS_TMPFS_NODE_TAG` tagged handles with a bounded per-mount
    active node/FID table (`32` nodes per mount, `8208`-byte wire scratch
    buffers exceeding QEMU's `8192`-byte `msize` threshold, raising
    `MICROS_VFS_RESIDENT_PAGE_LIMIT` from `336` to `352`): each active node owns an
    unopened `walk_fid` (safe for `Twalk`/`Tgetattr`/`Tsetattr`/`Tunlinkat`/
    `Trenameat`) and a lazily cloned `io_fid` (for `Tread`/`Twrite`/`Treaddir`/
    `Tfsync`), deduplicated by `(qid.path, qid.type)` to preserve POSIX inode
    identity.
  - Matches VFS `LOOKUP`/`CREATE` (+1) and `PUTNODE` (-count) reference counts
    exactly so unused FIDs are immediately `Tclunk`ed and `umount` clunks every
    remaining FID cleanly.
  - Translates host-opaque `Treaddir` `d_off` cookies into strictly monotonic
    0-based VFS directory cursors with an `O(1)` sequential `(index, p9_offset)`
    cache per directory node, ensuring compatibility with arbitrary host ext4/
    tmpfs `d_off` encodings.
  - Enforces all VFS mount security flags (`MS_RDONLY`, `MS_NOEXEC`, `MS_NOSUID`,
    `MS_NODEV`), mount namespaces, `chroot`, and `pledge`/`unveil` sandboxing
    uniformly with `tmpfs` and `mfs`.

## Consequences

- **Positive**:
  - `VM` ASLR and `/dev/urandom` receive real host hardware entropy whenever
    FDT exposes a modern `virtio-rng` device, while platforms without
    `virtio-rng` (including `sifive_u`) continue functioning cleanly without
    regressions.
  - Guest processes can share live host directories via standard POSIX
    `mount -t 9p <tag> <dir>` without adding a 12th bootstrap service ELF or
    placing filesystem policy inside the kernel.
  - `/proc/platform` makes FDT and VirtIO hardware discovery directly inspectable
    on every supported platform (`virt` and `sifive_u`).
  - Both kernel VirtIO-MMIO v2 drivers, the 9P2000.L wire codec, and the VFS 9P/
    platform integration are fully unit-tested under host ASan/UBSan and
    end-to-end verified on real QEMU `virt` (`test-qemu-virtio-periph`).
- **Trade-offs**:
  - `VFS` receives a narrowly scoped `MICROS_KERNEL_OPERATION_PLATFORM_CONTROL`
    capability for read-only platform metadata, hardware RNG bytes, and raw
    VirtIO-9p frame transport rather than introducing a 12th bootstrap server;
    all 9P protocol parsing and filesystem policy remain in user-space `VFS`,
    and moving the raw transport into a standalone `P9` service later requires
    replacing only the two `io->p9_*` callbacks in `servers/vfs/vfs_service.c`.
  - VirtIO-9p uses synchronous polled completions under `MICROS_LOCK_DOMAIN_KERNEL`
    with an `8208`-byte max message size (`msize`), prioritizing simplicity,
    determinism, and bounded static kernel BSS (~28 KiB including page-aligned
    DMA bounce buffers) over asynchronous pipelined 9P I/O.
