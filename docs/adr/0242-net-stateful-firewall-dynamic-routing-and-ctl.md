# ADR-0242: User-Space Stateful Packet Filter, Dynamic L3 Routing, and Network Control Plane

- Status: Accepted
- Date: 2026-12-13
- Related:
  - [ADR-0206](0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md)
  - [ADR-0218](0218-posix-networking-utilities-suite.md)
  - [ADR-0220](0220-vfs-character-devices-and-procfs.md)
  - [ADR-0230](0230-proc-net-and-system-introspection-utilities.md)
  - [ADR-0235](0235-vfs-chroot-and-sticky-directory-protections.md)
  - [ADR-0238](0238-proc-net-arp-route-dig-and-ntpdate.md)

## Context

`micros` runs a dual-stack IPv4/IPv6 TCP/UDP/ICMP networking stack inside the
isolated user-space `NET` server (`ADR-0206`) and exposes read-only telemetry
under `/proc/net/{dev,tcp,udp,arp,route}` (`ADR-0230`, `ADR-0238`). However:

1. Interface parameters (`eth0` administrative `up`/`down`, IPv4 address,
   netmask, MTU, DNS) are immutable after boot/DHCP, and `ifconfig` is
   read-only.
2. IPv4 forwarding uses a single hardcoded on-link check and single default
   gateway rather than a dynamic longest-prefix-match (LPM) routing table, and
   `route` is read-only.
3. ARP neighbor entries are strictly dynamic with no static/permanent entries
   (`CM`), no ARP-spoofing protection for static entries, and no `arp -s`/`-d`/
   flush control.
4. `NET` accepts and emits every IPv4 and IPv6 packet with no packet filtering,
   no default-deny ingress policy, no stateful connection tracking, and no
   firewall inspection or administration utility.

Keeping packet filtering, routing, and interface control entirely inside the
unprivileged `NET` server (with zero new kernel syscalls) preserves the
microkernel privilege boundary while providing production-grade host network
security and administration.

## Decision

### 1. Versioned `VFS` <-> `NET` Control and Extended Telemetry Protocol

Extend `include/micros/net.h` (keeping `MICROS_NET_PROTOCOL_VERSION = 1` and
`MICROS_NET_RESIDENT_PAGE_LIMIT = 96` unchanged):

- Keep `struct micros_net_info_snapshot` (`1568` bytes) layout-compatible; add
  `MICROS_NET_ARP_FLAG_PERM = 0x0004` (`CM` permanent static ARP entry),
  `MICROS_NET_MTU_MIN = 576`, `MICROS_NET_MTU_MAX = 1500`,
  `MICROS_NET_ROUTE_CAPACITY = 16`, `MICROS_NET_FW_RULE_CAPACITY = 32`, and
  `MICROS_NET_CONNTRACK_CAPACITY = 32`.
- Extend `MICROS_NET_MESSAGE_INFO` (`0x000c0004`) via `payload[12]` subkind:
  - `0` (`MICROS_NET_INFO_SUBKIND_MAIN`): `struct micros_net_info_snapshot`
    (`1568` bytes, reporting live `cfg.mtu` and ARP `PERM` flags);
  - `1` (`MICROS_NET_INFO_SUBKIND_ROUTES`): `struct micros_net_route_snapshot`
    (`400` bytes, up to `16` IPv4 routes with flags, metric, MTU, and `use_count`);
  - `2` (`MICROS_NET_INFO_SUBKIND_FW`): `struct micros_net_fw_snapshot`
    (`2368` bytes: `enabled`, `in_policy`, `out_policy`, `skip_lo`, default
    chain packet/byte counters, `reject_sent`, `conntrack_count`, and up to `32`
    ordered firewall rules with live packet/byte counters);
  - `3` (`MICROS_NET_INFO_SUBKIND_CONNTRACK`):
    `struct micros_net_conntrack_snapshot` (`2064` bytes: up to `32` active
    stateful conntrack flows with remaining TTL, state, and packet/byte
    counters).
- Activate `MICROS_NET_MESSAGE_CONFIG` (`0x000c0005`) carrying a read-granted
  `128`-byte `struct micros_net_config_req` for `12` validated control commands:
  `IFACE_SET`, `ROUTE_ADD`, `ROUTE_DEL`, `ARP_SET`, `ARP_DEL`, `ARP_FLUSH`,
  `FW_SET_STATE`, `FW_RULE_ADD`, `FW_RULE_DEL`, `FW_FLUSH`, `FW_ZERO`, and
  `CT_FLUSH`. All validation failures return explicit `MICROS_VFS_RESULT_*`
  error codes.

### 2. Dynamic L3 Routing, Interface Control, and Static ARP (`servers/net/net_route.c`)

- Replace the hardcoded single-gateway check with a bounded static+dynamic IPv4
  routing table (`16` entries) supporting longest-prefix-match (LPM) lookup
  ordered by descending `prefix_len` and ascending `metric`:
  - System-managed entries track `lo` (`127.0.0.0/8`, protected against
    deletion), the connected `eth0` subnet (`ip & mask / pfx`, metric `0`), and
    the DHCP/default gateway (`0.0.0.0/0`, metric `100`).
  - Static routes validate contiguous netmasks, canonicalize `dest &= mask`,
    mark `/32` routes with `H` (`0x0004`), reject duplicates (`EEXIST`), and
    increment `use_count` on every outbound lookup.
  - Routes bound to `eth0` are skipped when `eth0` is administratively `DOWN`.
- Enforce `eth0` administrative `up`/`down` state and configurable MTU
  (`[576, 1500]`) across `micros_net_rx_frame()`, `net_eth_send()`,
  `net_ipv4_tx()`, `net_ipv4_tx_raw_packet()`, `net_ipv6_tx()`, and TCP MSS
  clamping while leaving loopback (`lo`, `127.0.0.0/8`, `::1`) operational.
- Support permanent static ARP entries (`arp -s`), single-entry deletion
  (`arp -d`), and dynamic/full flush (`arp -F`). Static entries never expire in
  `net_l2_tick()` and cannot be overwritten by unsolicited network ARP frames.

### 3. Stateful Packet Filter and Connection Tracker (`servers/net/net_fw.c`)

- Implement a `pf`-style stateful dual-stack IPv4/IPv6 packet filter inside
  `NET` evaluated on `INPUT` (`net_ipv4_rx()`, `net_ipv6_rx()`, before raw
  socket and L4 delivery) and `OUTPUT` (`net_ipv4_tx()`,
  `net_ipv4_tx_raw_packet()`, `net_ipv6_tx()`):
  - Disabled by default at boot (`enabled = 0`, `in_policy = allow`,
    `out_policy = allow`, `skip_lo = 1`) for zero overhead when inactive.
  - When enabled, exempts loopback (`lo`) while `skip_lo = 1`, IPv6 NDP
    (ICMPv6 types `133..136`), active DHCPv4 negotiation responses, and
    synthetic `REJECT` replies (`fw_sending_reject` guard prevents recursion).
  - Maintains a `32`-entry bidirectional conntrack table keyed by `(family,
    proto, src, dst, sport, dport)` (using Echo ID for ICMP/ICMPv6 Echo) with
    `NEW` -> `ESTABLISHED` -> `CLOSING` transitions and bounded timeouts (TCP
    `30s`/`300s`/`5s`, UDP `30s`/`60s`, ICMP `15s`).
  - First-match ordered rule list (`32` rules) matching direction (`in`/`out`),
    address family (`any`/`ipv4`/`ipv6`), protocol (`any`/`icmp`/`tcp`/`udp`/
    `icmpv6`), interface (`any`/`eth0`/`lo`), source/destination CIDR prefixes,
    source/destination port ranges, and optional `syn` / `nostate` flags.
  - Actions: `ALLOW` (creates conntrack state unless `nostate`), `DROP`
    (silent drop + counter), and `REJECT` (drops and, on `INPUT`, emits a
    synthetic TCP `RST` or ICMPv4 Type 3 Code 13 / ICMPv6 Type 1 Code 1
    Administratively Prohibited reply).
  - Outbound `ALLOW` (rule or default policy) creates conntrack state so
    established return traffic passes automatically under `INPUT policy DROP`.

### 4. Root-Only `/proc/net/ctl` and Live `/proc/net/{fw,conntrack}` in `VFS`

- Expose `/proc/net/fw` (`0444`), `/proc/net/conntrack` (`0444`), and
  `/proc/net/ctl` (`0200`, `root:root`) in `servers/vfs/vfs_virtual.c` and
  `servers/vfs/vfs_net_ctl.c`:
  - `/proc/net/ctl` enforces `euid == 0` on both `open(2)` (`EACCES`) and
    `write(2)` (`EPERM`), parses canonical single-line ASCII commands into
    `struct micros_net_config_req`, and forwards them to `NET` via
    `MICROS_NET_MESSAGE_CONFIG`.
  - Chrooted processes remain isolated from `/proc` per `ADR-0235`.
  - `/proc/net/route` renders the full live routing table from
    `MICROS_NET_INFO_SUBKIND_ROUTES`.

### 5. Pure-POSIX Administration Utilities (`user/posix_net_utils/`)

- Add `/bin/fwctl` (`user/posix_net_utils/nu_fwctl.c`, hardlinked to
  `/bin/nutils`, expanding `/bin` from `164` to `165` utilities) supporting
  `status`/`list`, `enable`, `disable`, `skip-lo on|off`,
  `policy in|out allow|drop|reject`, `add`, `insert`, `del`, `flush`, `zero`,
  and `conntrack [list|flush]`.
- Upgrade `/bin/ifconfig` (`up`/`down`, IPv4/netmask, `mtu`), `/bin/route`
  (`add`/`del` for `default`, `-net`, `-host`), and `/bin/arp` (`-s`, `-d`,
  `-F`, plus `CM` flag display) to issue root-only mutations via `/proc/net/ctl`
  while keeping all existing read-only flags and outputs compatible.

## Consequences

- **Positive**:
  - `micros` gains production-grade stateful host firewalling, LPM static
    routing, live interface administration, and ARP neighbor control with zero
    kernel ABI or syscall changes.
  - Pure-POSIX utilities remain decoupled from internal IPC and are fully
    unit-testable on host under ASan/UBSan.
  - All `NET` and `VFS` data structures remain statically bounded within their
    existing resident page limits (`96` and `336` pages).
- **Trade-offs**:
  - Static tables cap active routes at `16`, firewall rules at `32`, and
    concurrent conntrack flows at `32`; sufficient for single-host workloads
    and easily scalable later without changing the protocol.
  - Packet filtering covers host `INPUT` and `OUTPUT` chains (not multi-NIC
    `FORWARD`/NAT, since `micros` currently operates one external NIC `eth0`).
