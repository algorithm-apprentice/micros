# ADR-0206: VirtIO-Net MMIO, Isolated User-Space NET TCP/IP Server, IPv6, and Raw Sockets

- Status: Accepted
- Date: 2026-12-10
- Refines: [ADR-0151](0151-virtio-block-layer-and-user-block-service.md),
  [ADR-0178](0178-posix-sockets-and-networking.md),
  [ADR-0179](0179-dynamic-irq-routing-and-shared-interrupts.md),
  [ADR-0181](0181-receiver-owned-ipc-filters-and-timed-receive.md)
- Milestone: Post-POSIX-2024 Stage B (`FUT-01`, `OPT-03`)

## Context

With full IEEE Std 1003.1-2024 Base conformance (`posix_2024_complete`),
multi-hart SMP ([ADR-0204](0204-multi-hart-smp-microkernel-foundation.md)), and
true 1:1 kernel-scheduled threads
([ADR-0205](0205-kernel-scheduled-threads-and-multi-hart-pthreads.md)) in
place, the next foundational capability required for a general-purpose OS is
real hardware networking over QEMU `virt` VirtIO-Net (`FUT-01`) together with
POSIX IPv6 and Raw Sockets (`OPT-03`).

From first principles in a microkernel:

1. Physical DMA buffers and VirtIO-MMIO register accesses belong behind a
   minimal, profile-authorized kernel mechanism (`MICROS_SYSCALL_ABI_NET_CONTROL`,
   mirroring `MICROS_SYSCALL_ABI_BLK_CONTROL` in ADR-0151) so user-space
   processes never handle raw physical addresses or bypass Sv39 isolation.
2. All protocol state machines (Ethernet, ARP, DHCPv4, IPv4, ICMPv4, IPv6,
   NDP, ICMPv6, UDP, TCP, and raw sockets) belong in an isolated user-space
   `NET` server (`servers/net/`, `MICROS_PRIVILEGE_PROFILE_NET = 13`) woken by
   PLIC VirtIO IRQs (`SOM-03`) and kernel IPC timed receive (`SOM-24`).
3. `VFS` remains the sole owner of POSIX file descriptors (`dup`, `fcntl`,
   `fork`, `exec`, `FD_CLOEXEC`/`FD_CLOFORK`, `poll`/`select` multiplexing,
   `EINTR`, and `AF_UNIX` + `SCM_RIGHTS`), forwarding external/IPv6/raw socket
   operations to `NET` via acyclic `App -> VFS -> NET` IPC plus non-blocking
   `NET --(notify)--> VFS` readiness events.

## Decision

### 1. Kernel Mechanism Layer (`MICROS_SYSCALL_ABI_NET_CONTROL = 26`)

- Add `MICROS_SYSCALL_ABI_NET_CONTROL = 26`,
  `MICROS_KERNEL_OPERATION_NET_CONTROL = UINT64_C(0x800)`, and
  `MICROS_PRIVILEGE_PROFILE_NET = 13`.
- Provide six mechanism-only commands in `include/micros/net.h`:
  - `MICROS_NET_CONTROL_IDENTIFY = 1`: probes QEMU `virt` VirtIO-MMIO slots
    `0..7` (`0x10001000..0x10008000`) for modern VirtIO-MMIO v2
    `virtio-net-device` (`DeviceID = 1`), negotiates `VIRTIO_F_VERSION_1`,
    `VIRTIO_NET_F_MAC`, and `VIRTIO_NET_F_STATUS`, initializes RX (`16`
    pre-posted descriptors) and TX (`8` descriptors) virtqueues with 12-byte
    `virtio_net_hdr_v1` framing, and returns `struct micros_net_device_info`
    (32 bytes: MAC address, MTU, link flags, IRQ source).
  - `MICROS_NET_CONTROL_TX = 2`: validates user frame span
    (`14 <= len <= 1514`), copies into kernel TX DMA buffer, submits to
    `transmitq`, and completes synchronously with strict DMA memory barriers.
  - `MICROS_NET_CONTROL_RX = 3`: drains the next completed RX frame from
    `receiveq`, strips the 12-byte VirtIO-Net header, copies the Ethernet frame
    into caller memory, re-posts the RX descriptor, acknowledges ISR, and
    returns `MICROS_SYSCALL_ABI_WOULD_BLOCK` when empty.
  - `MICROS_NET_CONTROL_IRQ_INFO = 4`: returns the PLIC IRQ source
    (`1 + slot_index`) for dynamic registration via `IRQ_CONTROL`.
  - `MICROS_NET_CONTROL_LINK_STATUS = 5`: reads current VirtIO-Net link flags.
  - `MICROS_NET_CONTROL_CLOCK_MS = 6`: returns monotonic milliseconds from the
    platform `mtime` counter for protocol timers (`scounteren` does not expose
    `rdtime` to U-mode).
- Implement `kernel/net/virtio_net_mmio.{h,c}` and
  `kernel/net/net_control_core.{h,c}` as portable C17 over
  `struct micros_virtio_mmio_ops` for ASan/UBSan host testing.

### 2. Isolated User-Space `NET` Server (`servers/net/`)

- Privilege profile `NET` (`id = 13`):
  - Operations: `RECEIVE | CALL | REPLY | REPLY_RECEIVE | NOTIFY | IPC_FILTER`.
  - Call targets: `BOOTSTRAP_LAUNCHER` (and optional `DS`, `RS`).
  - Notify targets: `VFS` (`MICROS_VFS_NET_EVENT_READY`).
  - Kernel operations: `MICROS_KERNEL_OPERATION_NET_CONTROL |
    MICROS_KERNEL_OPERATION_IRQ_CONTROL` with `irq_mask = MICROS_IRQ_VIRTIO_MASK`.
- Implements a bounded, zero-malloc, deterministic dual-stack protocol engine
  (`servers/net/net_core.{h,c}`):
  - Ethernet II (`0x0800` IPv4, `0x0806` ARP, `0x86DD` IPv6);
  - ARP cache (16 entries + 8 pending TX frames) and IPv4 routing/checksum;
  - Optional DHCPv4 client (`DISCOVER`/`OFFER`/`REQUEST`/`ACK`) alongside
    static fallback (`10.0.2.15/24`, gateway `10.0.2.2`, DNS `10.0.2.3`);
  - ICMPv4 Echo Reply responder and error propagation;
  - IPv6 with EUI-64 link-local (`fe80::...`), configurable ULA/global
    (`fd00::15/64`, gateway `fd00::2`), loopback (`::1`), NDP Neighbor
    Solicitation/Advertisement/Router Advertisement cache (16 entries + 8
    pending frames), and ICMPv6 Echo Reply responder;
  - Dual-stack UDP (`AF_INET`, `AF_INET6`, IPv4-mapped IPv6, `IPV6_V6ONLY`);
  - Dual-stack RFC 9293 TCP (full 11-state FSM, active/passive open, sliding
    windows, retransmission timer with exponential backoff, `RST`, half-close
    `FIN`, `TIME_WAIT`, `TCP_NODELAY`, `SO_ERROR`);
  - Dual-stack raw sockets (`SOCK_RAW` with `IPPROTO_ICMP`, `IPPROTO_ICMPV6`,
    `IPPROTO_RAW`, `IP_HDRINCL`, requiring `euid == 0`).
- Uses `MICROS_NET_MESSAGE_*` (`0x000c0001..0x000c0010`) IPC with `VFS`.
  All `VFS -> NET` calls are non-blocking (returning `WOULD_BLOCK` when waiting
  for network I/O) so `VFS` never stalls; `NET` sends
  `MICROS_VFS_NET_EVENT_READY` whenever RX packets or timer ticks change any
  socket's readiness bitmap, and `VFS` wakes blocked `ACCEPT`/`CONNECT`/`SEND`/
  `RECV`/`POLL` waiters cleanly.

### 3. VFS and POSIX Libc Extensions

- Preserve `sizeof(struct micros_vfs_socket_addr_wire) == 124` and
  `sizeof(struct micros_vfs_socket_wire) == 192` by storing `AF_INET6`
  16-byte addresses in `addr.path[0..15]`, `sin6_flowinfo` in `addr.ipv4`, and
  `sin6_scope_id` in `addr.reserved`.
- Keep existing in-VFS `AF_UNIX` + `SCM_RIGHTS` and standalone `AF_INET`
  loopback unchanged when `NET` is absent; delegate `AF_INET`, `AF_INET6`, and
  `SOCK_RAW` sockets to `NET` when `NET` is configured in the bootstrap
  manifest (service 7, slot 6 alongside RAMFS, keeping
  `MICROS_BOOTSTRAP_SERVICE_CAPACITY = 7`).
- Extend `<sys/socket.h>`, `<netinet/in.h>`, `lib/posix/posix_socket.c`,
  `lib/posix/posix_netdb.c` (real UDP RFC 1035 DNS A/AAAA queries plus numeric
  IPv6 literals and `localhost` `::1`/`127.0.0.1`), and `<net/if.h>` (`lo`,
  `eth0`).

## Consequences

- `micros` gains real hardware Ethernet, ARP, DHCPv4, IPv4, ICMPv4, IPv6, NDP,
  ICMPv6, UDP, TCP, raw sockets, and DNS resolution over QEMU `virt` VirtIO-Net
  with full microkernel isolation, zero kernel protocol parsing, and full
  `poll`/`select`/`fork`/`exec`/`EINTR` interoperability.
- Delivers `FUT-01` (hardware networking) and `OPT-03` (IPv6 and raw socket
  transport) in the `NET`-enabled bootstrap topology while keeping `_POSIX_IPV6`
  and `_POSIX_RAW_SOCKETS` honestly `-1` in the 6-service loopback-only
  conformance image until unified MFS+NET bootstrap promotes them globally.
- Existing non-network boot profiles and all 40+ existing QEMU tests remain
  unchanged and regression-free.
