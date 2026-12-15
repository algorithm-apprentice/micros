# ADR-0251: Network Namespaces, Virtual Ethernet Pairs, L3 Forwarding, and Stateful NAT

- Status: Accepted
- Date: 2026-12-15
- Deciders: `micros` maintainers

## Context

Stage N11 (ADR-0248) introduced OS containers with UTS (`CLONE_NEWUTS`), PID
(`CLONE_NEWPID`), and Mount (`CLONE_NEWNS`) namespaces plus cgroups v2, while
Stage N6 (ADR-0242) added LPM IPv4 routing and stateful packet filtering inside
the isolated user-space `NET` service. However, every container still shares a
single global network stack (`netns 0`):

1. Containers cannot isolate `127.0.0.1`/`::1` loopback or bind the same TCP/UDP
   ports (`0.0.0.0:8080`) without colliding with the host or sibling containers.
2. There is no virtual point-to-point link (`veth`) for connecting isolated
   network namespaces to the host or to each other.
3. `NET` drops non-local IPv4 packets instead of performing L3 forwarding or
   stateful SNAT/masquerading and DNAT port forwarding between isolated
   namespaces and the external VirtIO-Net link (`eth0`).
4. Userland lacks a standard pure-POSIX `/bin/ip` utility and `unshare -n`
   support for administering network namespaces, `veth` pairs, addresses, routes,
   and NAT rules.

## Decision

Introduce **Stage N14**: first-principles container network isolation
(`CLONE_NEWNET`), virtual Ethernet (`veth`) pairs, L3 IPv4 forwarding, stateful
SNAT/masquerade and DNAT port forwarding inside `NET`, namespace-scoped
`/proc/net/*` observability (`/proc/net/netns`, `/proc/net/nat`), `unshare -n`,
and pure-POSIX `/bin/ip`.

### 1. Acyclic Microkernel Ownership (Zero New Kernel Syscalls)

- Zero new kernel syscalls and zero new service-graph edges: container
  network-namespace lifecycle follows the existing strictly acyclic path
  `App -> PM -> VFS -> NET`.
- `include/posix/sched.h` defines `CLONE_NEWNET` (`0x40000000`).
- `PM` validates root privilege (`euid == 0`), coordinates `CLONE_NEWNET` in
  `unshare(2)` and `setns(2)` alongside `CLONE_NEWUTS`/`CLONE_NEWPID`/
  `CLONE_NEWNS` with full multi-flag rollback on error, and propagates `net_ns`
  across `fork`/`exec`.
- `VFS` owns `net_ns_used_mask` (`MICROS_NET_NS_CAPACITY = 4`: `0` = host root,
  `1..3` = dynamic container network namespaces), pins each `net_ns` while any
  active process OR any open `NET` socket references it, notifies `NET` via
  `MICROS_NET_CFG_NETNS_CREATE` / `MICROS_NET_CFG_NETNS_DESTROY`, and tags
  every `NET` socket-create, info-snapshot, and `/proc/net/ctl` config request
  with the caller's `net_ns`.
- `/proc/<pid>/ns` exposes `net:[N]` alongside `uts:[N]`, `pid:[N]`, and
  `mnt:[N]`.

### 2. Per-Namespace Isolated Network Stacks & Virtual Ethernet (`veth`)

- Inside `NET`, every active `net_ns` (`0..3`) owns:
  - an isolated loopback interface (`lo`, `127.0.0.1/8`, `::1/128`) with
    independent RX/TX counters;
  - an isolated `MICROS_NET_ROUTE_CAPACITY` (16-entry) IPv4 LPM routing table;
  - isolated TCP/UDP/RAW socket matching and ephemeral port allocation (sockets
    retain the `net_ns` active at `socket(2)` creation time);
  - independent per-namespace interface naming (`eth0`/`wg0` belong exclusively
    to `netns 0`; container `veth` endpoints may be named e.g. `eth0` or
    `veth0p` without colliding with `netns 0`).
- `NET` supports `MICROS_NET_VETH_PAIR_CAPACITY = 4` `veth` pairs (`8`
  endpoints, `MICROS_NET_IFACE_VETH_BASE = 16..23`) with configurable IPv4/IPv6
  addresses, prefix lengths, MTU, UP/DOWN link state, deterministic locally
  administered MACs + EUI-64 IPv6 link-local addresses, and live RX/TX/drop
  counters.
- Cross-namespace packet delivery reuses `NET`'s bounded iterative delivery
  queue (`loop_queue` generalized with `(dst_ns, rx_iface, is_v6)` and a hard
  per-drain step cap) so `veth` TX -> peer RX never recurses on `NET`'s 4 KiB
  service stack.
- Destroying a `net_ns` automatically reaps orphaned sockets, routes, NAT
  translations, and any `veth` pair attached to that namespace (including its
  host-side peer and routes), guaranteeing baseline resource restoration.

### 3. L3 IPv4 Forwarding and Stateful SNAT / DNAT (`servers/net/net_ns_nat.c`)

- Disabled by default (`ip_forward = 0`, `masquerade = 0`); toggleable only by
  host root (`euid == 0 && caller_net_ns == 0`).
- **L3 Forwarding**: non-local IPv4 packets arriving in `netns 0` when
  `ip_forward` is enabled decrement IPv4 TTL (emitting RFC 792 ICMPv4 Time
  Exceeded and dropping if `ttl <= 1`), recompute IPv4 header checksum, perform
  LPM lookup in `netns 0`, apply outbound firewall filtering, and forward across
  `veth`, `eth0`, or `wg0`.
- **Stateful SNAT / Masquerading**: outbound forwarded TCP, UDP, and ICMPv4 Echo
  packets leaving `eth0` when `masquerade` is enabled allocate a unique external
  port/ID in `[56000..65534]` (disjoint from active host sockets and active NAT
  entries), rewrite source IP/port/ICMP-ID with full IPv4 + L4 checksum
  recomputation, and transparently reverse-translate return traffic arriving on
  `eth0` back into the originating container namespace.
- **Stateful DNAT Port Forwarding**: static host-only DNAT rules
  (`MICROS_NET_DNAT_RULE_CAPACITY = 16`) match inbound TCP/UDP packets on `eth0`
  destined for `eth0`'s IPv4 address and configured external port, rewrite
  destination IP/port to the target container IP/port, track reverse translation
  entries (`MICROS_NET_NAT_ENTRY_CAPACITY = 32` shared with SNAT, with bounded
  TCP/UDP/ICMP timeouts), and reverse-translate replies back out `eth0`.

### 4. Namespace-Scoped `/proc/net/*`, `/bin/ip`, and `unshare -n`

- `/proc/net/dev`, `/proc/net/route`, `/proc/net/tcp`, `/proc/net/udp`, and
  `/proc/net/netns` are scoped to the reader's `net_ns`; `/proc/net/nat`,
  `/proc/net/arp`, `/proc/net/fw`, `/proc/net/conntrack`, and `/proc/net/wg`
  expose host state only to `net_ns == 0`.
- `/proc/net/ctl` accepts `veth {add|del|set}`, `nat {forward|masq|dnat|flush}`,
  and arbitrary per-namespace interface names in `iface` / `route` commands;
  `NET` enforces host-only (`caller_net_ns == 0`) authorization for `veth`
  creation/namespace-move, `eth0`/`wg0`/ARP/firewall/WG mutations, and all NAT
  controls.
- `user/posix_net_utils/nu_ip.c` provides pure-POSIX `/bin/ip` (`link`, `addr`,
  `route`, `netns`, `nat`) linked into `/bin/nutils` (`182` `/bin` utilities),
  and `/bin/unshare` adds `-n` / `--net`.

## Consequences

- `micros` containers gain full 4-namespace isolation (`UTS` + `PID` + `Mount` +
  `Net`) with real inter-container L3 routing, outbound Internet masquerading,
  and inbound port forwarding.
- Existing `NET` wire structures (`micros_net_info_snapshot`,
  `micros_net_route_snapshot`, `micros_net_config_req`) keep exact backward-
  compatible sizes (`1568`, `400`, `128` bytes).
- Verification covers host ASan/UBSan unit and randomized NAT/veth/netns model
  tests (`net-ns-nat`, `container`, `posix-net-utils`, `vfs-net`),
  `tools/check_docs.py`, `tools/check_posix_conformance.py`, and two-boot
  4-hart RISC-V64 QEMU `test-qemu-os-full` tests exercising real TCP/UDP/ICMP/
  HTTP traffic across isolated namespaces, `veth` (IPv4 & IPv6), SNAT to
  `10.0.2.2`, and DNAT from `10.0.2.2` to a container `httpd`.
