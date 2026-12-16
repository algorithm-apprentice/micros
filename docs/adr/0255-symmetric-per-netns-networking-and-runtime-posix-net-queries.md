# ADR-0255: Symmetric Per-Netns Networking (L2 Bridges, IPv6 L3 Forwarding, Per-Netns Stateful Firewall) and Runtime POSIX Network Option Queries

- Status: Accepted
- Date: 2026-12-16
- Deciders: `micros` maintainers

## Context

[ADR-0251](0251-network-namespaces-veth-and-stateful-nat.md) delivered network
namespaces (`CLONE_NEWNET`), `veth` pairs, IPv4 L3 forwarding, and stateful
SNAT/DNAT NAT inside the isolated user-space `NET` service, while
[ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md) and
[ADR-0206](0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md) kept
`_POSIX_IPV6` and `_POSIX_RAW_SOCKETS` permanently `-1` in `<unistd.h>` and
`sysconf()` even when the live `NET` service provides full IPv6 and RAW socket
transport.

Four concrete gaps remain in Milestone 13.4:

1. **No L2 virtual bridge**: Containers connected via multiple `veth` pairs on
   the same host subnet cannot communicate directly at L2 without enabling L3
   IP forwarding and distinct subnets per container.
2. **No IPv6 L3 forwarding or per-netns IPv6 routing table**: `net_ipv6_rx()`
   silently drops all non-local IPv6 packets, preventing multi-subnet IPv6
   container routing across `veth`, bridges, `wg0`, and `eth0`.
3. **Asymmetric per-netns control-plane policy**: `NET` currently enforces a
   single global `state->fw` firewall and conntrack table only in `netns 0`
   while blocking `fwctl` inside container namespaces (`netns 1..3`), and the
   distinction between symmetric per-netns capabilities versus intentional
   physical-NIC (`netns 0`) authority boundaries (`eth0` ARP, `wg0`, `eth0`
   SNAT/DNAT) was not yet systematically closed and documented.
4. **Static `-1` compile-time/runtime POSIX network option queries**:
   `<unistd.h>` defines `_POSIX_IPV6 (-1)` and `_POSIX_RAW_SOCKETS (-1)` and
   `sysconf(_SC_IPV6)` / `sysconf(_SC_RAW_SOCKETS)` always return `-1`, even
   on the 11-service full-OS profile where `NET` is live and serves both IPv6
   and RAW sockets.

## Decision

Introduce **Stage N16**: symmetric per-netns networking inside `NET` + `VFS` +
`/bin/{ip,fwctl}` and IEEE Std 1003.1-2024 three-state runtime `sysconf()`
reporting for `_POSIX_IPV6` and `_POSIX_RAW_SOCKETS`, with zero new kernel
syscalls and zero new service-graph edges.

### 1. L2 Virtual Bridges with FDB Learning (`servers/net/net_ns_nat.c`)

- Support `MICROS_NET_BRIDGE_CAPACITY = 2` virtual Ethernet bridges
  (`MICROS_NET_IFACE_BRIDGE_BASE = 24..25`) owned per-`netns` (`0..3`), each
  with its own locally administered MAC, EUI-64 IPv6 link-local address,
  configurable IPv4/IPv6 addresses, MTU, `link_up` state, RX/TX/drop/FDB-hit/
  flood counters, and a `MICROS_NET_BRIDGE_FDB_CAPACITY = 16` MAC forwarding
  database aged out after `30` seconds in `net_ns_nat_tick()`.
- Any `veth` endpoint in the same `netns` may be enslaved to a bridge via
  `MICROS_NET_VETH_SET_MASTER` (`ip link set <veth> master <br>`) or detached
  via `MICROS_NET_VETH_DEL_MASTER` (`ip link set <veth> nomaster`).
- **L2 Bridge Forwarding Semantics**:
  - When an IPv4 or IPv6 packet arrives at a bridged `veth` port `in_slot`:
    1. If the master bridge is `DOWN`, drop and increment `br->rx_drops`.
    2. Learn `(src_mac = peer(in_slot).mac) -> in_slot` in `br->fdb[]`.
    3. If the destination IP matches the bridge's own local address (or another
       local address in `br->net_ns`), deliver to `br->net_ns` with
       `rx_iface = br_iface`.
    4. If another `UP` member port `p != in_slot` owns the destination IP on
       the bridge segment, look up `peer(p).mac` in `br->fdb[]`: on FDB hit,
       unicast-forward strictly to that port (`++br->fdb_hits`); on FDB miss,
       flood to all other `UP` member ports with strict split-horizon (`p !=
       in_slot`, `++br->flood_packets`) without modifying IP TTL/hop-limit or
       requiring `ip_forward`.
    5. Otherwise (off-subnet destination routed via the bridge gateway),
       deliver to `br->net_ns` with `rx_iface = br_iface` so L3 IPv4/IPv6
       forwarding and NAT handle it seamlessly.
  - Host/namespace TX out a bridge interface checks `br->fdb[]` for unicast
    delivery (`++br->fdb_hits`) and falls back to flooding all `UP` member
    ports (`++br->flood_packets`).
  - Deleting a `veth`, moving a `veth` across `netns`, deleting a bridge, or
    destroying a `netns` cleanly detaches enslaved ports, purges FDB entries,
    and removes connected routes.
- Wire protocol extensions (preserving `sizeof(struct micros_net_config_req) ==
  128`):
  - `MICROS_NET_CFG_BRIDGE_ADD = 29`, `MICROS_NET_CFG_BRIDGE_DEL = 30`,
    `MICROS_NET_CFG_BRIDGE_SET = 31`;
  - `MICROS_NET_VETH_SET_MASTER = 0x80`, `MICROS_NET_VETH_DEL_MASTER = 0x100`;
  - `MICROS_NET_INFO_SUBKIND_BRIDGE = 7` (`struct micros_net_bridge_snapshot`),
    exposed via `/proc/net/bridge` and `/proc/net/dev`, plus `/bin/ip link add
    <br> type bridge`, `ip link del <br>`, `ip link set <veth> master <br> |
    nomaster`, and `ip bridge [show]`.

### 2. Per-Netns IPv6 LPM Routing and RFC 4443 IPv6 L3 Forwarding

- Add a per-namespace IPv6 LPM routing table (`MICROS_NET_ROUTE6_CAPACITY = 8`
  entries per `netns`), automatically populated with connected IPv6 prefixes
  (`::1/128` on `lo`, `eth0`/`wg0` in `netns 0`, `veth`, and `bridge`
  interfaces), plus static user routes via `MICROS_NET_CFG_ROUTE6_ADD = 32` /
  `MICROS_NET_CFG_ROUTE6_DEL = 33` (`ip -6 route show|add|del`), exposed via
  `MICROS_NET_INFO_SUBKIND_ROUTES6 = 8` (`/proc/net/ipv6_route`).
- Add per-namespace `ipv6_forward` (and per-namespace `ip_forward`), disabled
  by default and toggleable via `ip nat forward6 {on|off}` (and `ip nat forward
  {on|off}`), with live `ipv6_forward`, `v6_fwd_pkts`, `v6_fwd_bytes`, and
  `v6_fwd_drops` counters in `/proc/net/nat`.
- In `net_ipv6_rx()`: when `state->netns[ns].ipv6_forward` is enabled and a
  non-local, non-link-local, non-multicast unicast IPv6 packet arrives on a
  non-`lo` interface:
  1. Reject unspecified/loopback/link-local/multicast/local-source addresses.
  2. If `hop_limit <= 1`, increment `v6_fwd_drops`, emit RFC 4443 ICMPv6 Time
     Exceeded (Type 3, Code 0) back to `src`, and drop.
  3. Decrement `hop_limit`, run IPv6 LPM lookup in `ns`, reject same-interface
     or `lo` egress, check egress MTU (emitting RFC 4443 ICMPv6 Packet Too Big
     Type 2, Code 0 if oversized), evaluate per-netns outbound firewall
     (`net_fw_check_v6`), and transmit out `veth`, `bridge`, `wg0`, or `eth0`
     (via NDP).

### 3. Symmetric Per-Netns Control-Plane Authority Boundary (`FW` / `ARP` / `WG` / `NAT`)

- **Symmetric per-netns (`0..3`, root inside owning `netns`)**:
  - **Stateful firewall and conntrack**: promote `state->fw` to
    `state->fw[MICROS_NET_NS_MAX]` so every `netns` owns an isolated stateful
    firewall, default policies, counters, rules, and conntrack table.
    `fwctl` and `/proc/net/{fw,conntrack}` operate symmetrically on
    `caller_ns`, accept arbitrary per-namespace interface names (`veth`,
    `bridge`, `lo`, plus `eth0`/`wg0` in `netns 0`), and wipe `state->fw[ns]`
    cleanly on `netns` teardown.
  - **Bridges, IPv4/IPv6 routes, and L3 forwarding flags (`ip_forward`,
    `ipv6_forward`)**: symmetric across all active namespaces so container
    routers can switch or route between their own interfaces without affecting
    other namespaces.
- **Explicitly host-`netns 0` only (intentional physical-NIC security boundary)**:
  - `eth0` hardware interface & **`ARP` neighbor table** (`eth0` is the sole
    physical VirtIO-Net NIC; blocking non-root `netns` from reading/mutating
    `eth0` ARP prevents cross-container host ARP poisoning).
  - **`wg0` WireGuard VPN** (outer UDP transport and key material belong
    exclusively to host `netns 0`).
  - **`eth0` SNAT masquerading and DNAT port forwarding** (`masquerade`,
    `dnat add/del/flush` rewrite external `eth0` traffic in `netns 0`).
  - Cross-namespace `veth` creation (`netns <id>`) and `veth set netns <id>`.
- Increase `MICROS_NET_RESIDENT_PAGE_LIMIT` from `96` to `112` (448 KiB) to
  accommodate per-netns `fw[4]`, `bridges[2]`, and `ns_routes_v6[4][8]`.

### 4. Runtime POSIX.1-2024 `_POSIX_IPV6` and `_POSIX_RAW_SOCKETS` Queries

- Follow IEEE Std 1003.1-2024 `<unistd.h>` three-state feature-test semantics:
  - Set `#define _POSIX_RAW_SOCKETS 0` and `#define _POSIX_IPV6 0` in
    `include/posix/unistd.h`, signalling that support is runtime-determined via
    `sysconf()`.
  - Reuse `reserved1[0]` in `struct micros_load_info` (`include/micros/load_info.h`,
    keeping `sizeof == 256` and `offsetof(history) == 128` unchanged) as
    `uint64_t runtime_features` with `MICROS_RUNTIME_FEATURE_NET_IPV6` (bit 0)
    and `MICROS_RUNTIME_FEATURE_NET_RAW_SOCKETS` (bit 1).
  - `PM` populates those bits dynamically in `MICROS_PM_MESSAGE_LOAD_INFO`
    based on live `NET` service presence (`bindings.net != 0` and, when
    `RS`-supervised, the `"net"` core-service slot is `active`). Adding
    `MICROS_PM_LOAD_INFO_FLAG_SYSCONF` (`0x1`) permits `pledge("stdio")`
    callers to query only static/capability metadata (`version`, `size`,
    `fixed_scale`, `history_capacity`, `online_harts`, `runtime_features`)
    with all dynamic system telemetry zeroed, while full load telemetry
    (`flags == 0`) continues to require `MICROS_PLEDGE_VMINFO`.
  - `lib/posix/posix_sysconf.c` implements `_SC_IPV6` and `_SC_RAW_SOCKETS`
    via `psc_runtime_net_option()` (calling `micros_application_sysconf_info()`):
    returns `_POSIX_VERSION` (`202405L`) when `NET` is live, returns `-1`
    without modifying `errno` on 6-service loopback-only images or after
    terminal `NET` failure, works for unprivileged users, and stays allowed
    under `pledge("stdio")` with zero new syscalls.
  - Extend `tools/check_posix_conformance.py` and
    `docs/conformance/posix-2024-capability-matrix.{json,md}` to validate
    `runtime_macros` (`value == 0`, runtime `sysconf()` helper, zero `errno`
    mutation).

## Consequences

- Multi-container L2 bridged subnets (IPv4 + IPv6) and multi-subnet IPv6 L3
  routing work end-to-end inside `NET` with zero kernel changes and strict
  per-netns teardown.
- Container namespaces gain symmetric per-netns stateful firewalling (`fwctl`)
  while preserving strong host isolation for `eth0` ARP, `wg0`, and `eth0` NAT.
- Standard POSIX applications and `/bin/getconf` dynamically observe
  `sysconf(_SC_IPV6) == 202405L` and `sysconf(_SC_RAW_SOCKETS) == 202405L` on
  `NET`-enabled profiles and `-1` (`errno == 0`) on minimal 6-service profiles.
