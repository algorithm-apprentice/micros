# ADR-0238: Live `/proc/net/{arp,route}` Telemetry and Network Administration Suite (`/bin/arp`, `/bin/route`, `/bin/dig`, `/bin/ntpdate`)

- Status: Accepted
- Date: 2026-12-13

## Context

`micros` provides an isolated user-space dual-stack TCP/IPv4/IPv6/RAW/DNS `NET` service (`servers/net/`) with `/proc/net/{dev,tcp,udp}`, `ifconfig`, `netstat`, `ping`, `host`, `nc`, `httpget`, `httpd`, `rlogind`, `certgen`, and SSH-2/SFTP v3. However, operators still lacked:

1. Live introspection of the `NET` service's ARP neighbor cache and IPv4 routing table (`/proc/net/arp` and `/proc/net/route`, plus `/bin/arp` and `/bin/route`).
2. A raw RFC 1035 DNS inspection utility (`/bin/dig`) supporting `A`, `AAAA`, `CNAME`, `MX`, `TXT`, `NS`, `PTR` (`-x`), `@server`, `-p port`, `+short`, `+tcp` (and automatic TCP retry on UDP truncation).
3. Network time synchronization (`/bin/ntpdate`, RFC 5905 SNTP v4 over UDP port 123) wired to `clock_settime(CLOCK_REALTIME, ...)`.

## Decision

1. **Extend `struct micros_net_info_snapshot` and VFS `procfs` with `/proc/net/arp` and `/proc/net/route` (`include/micros/net.h`, `servers/net/net_core.c`, `servers/vfs/vfs_core.h`, `servers/vfs/vfs_virtual.c`)**:
   - Add `struct micros_net_arp_info` (16 bytes) and `arp[MICROS_NET_ARP_SNAP_CAPACITY]` (16 slots = 256 bytes) plus `arp_count` to `struct micros_net_info_snapshot` (total size `1568` bytes, still well within one 4 KiB grant page, reusing `MICROS_NET_MESSAGE_INFO` with zero new IPC message IDs).
   - Sweep expired ARP entries in `net_l2_tick()` (invoked before snapshot generation in `servers/net/net_service.c`) and populate live resolved ARP entries in `micros_net_fill_info_snapshot()`.
   - Add `MICROS_VFS_VIRT_PROC_NET_ARP = 0x001c` and `MICROS_VFS_VIRT_PROC_NET_ROUTE = 0x001d` to VFS `procfs` (so `/proc/net` exposes `arp`, `dev`, `route`, `tcp`, and `udp`).

2. **Add `/bin/arp` and `/bin/route` (`user/posix_net_utils/nu_netstat.c`)**:
   - `/bin/arp [-n] [-a] [host]`: reads `/proc/net/arp` and prints either tabular Linux-style output or BSD `-a` format, with optional host filtering.
   - `/bin/route [-n]`: reads `/proc/net/route` and prints the live IPv4 routing table (`Destination`, `Gateway`, `Genmask`, `Flags`, `Metric`, `Ref`, `Use`, `Iface`).

3. **Add RFC 1035 `/bin/dig` and RFC 5905 SNTP v4 `/bin/ntpdate` (`user/posix_net_utils/nu_dig_ntp.c`)**:
   - `/bin/dig [@server] [-p port] [-t type] [-x ipv4] [+short] [+tcp] [name] [type]`: constructs and parses RFC 1035 DNS queries/responses over UDP (retrying over TCP with 2-byte framing if `TC=1` or `+tcp` is requested), decoding `A`, `AAAA`, `CNAME`, `MX`, `TXT`, `NS`, `PTR` with bounded compression-pointer hop limits (`<= 16`) and strict bounds checks; defaults to the first `nameserver` in `/etc/resolv.conf`.
   - `/bin/ntpdate [-q] [-p port] [-t timeout] [-4] <server>`: exchanges 48-byte RFC 5905 SNTP v4 packets over UDP port 123, verifies server mode (`4`), version (`3` or `4`), `LI != 3`, `Stratum 1..15`, and exact 8-byte originate timestamp echo, computes pure-integer signed microsecond offset and round-trip delay, and either prints the query result (`-q`) or steps `CLOCK_REALTIME` via `clock_settime()` (root-only).
   - Wire `/bin/arp`, `/bin/route`, `/bin/dig`, and `/bin/ntpdate` as hardlinks to `/bin/nutils` (`CMakeLists.txt`), expanding `/bin` from 153 to 157 entries.

4. **Extend Layer-2 QEMU peer (`tools/qemu_smoke_net_peer.py`)**:
   - Add `TXT`, `MX`, `NS`, `CNAME`, and `PTR` DNS records on `10.0.2.3:53` and a deterministic Stratum-1 RFC 5905 SNTP v4 server on `10.0.2.2:123`.

## Consequences

- **Positive**:
  - Completes live L2/L3 network introspection (`/proc/net/{arp,route}`, `arp`, `route`), raw DNS diagnostics (`dig`), and RFC 5905 network time synchronization (`ntpdate`) in pure POSIX C17.
- **Negative**:
  - Increases `struct micros_net_info_snapshot` from 1312 to 1568 bytes and adds one C module (`nu_dig_ntp.c`) to `/bin/nutils`.
- **Verification**:
  - Host ASan/UBSan suites: `net-core` & `vfs-core` (ARP expiration/snapshot & `/proc/net/{arp,route}` rendering) and `posix-net-utils` (`arp`, `route`, `dig` wire codecs + loopback UDP/TCP DNS tests, `ntpdate` wire codecs + offset math + loopback UDP NTP tests + `EPERM`/spoof/`LI=3` rejections).
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying live `ls /proc/net` (`5` files), `arp -n`, `route -n`, `dig +short` (`A`, `AAAA`, `TXT`, `MX`, `-x` `PTR`), `ntpdate -q`, non-root `ntpdate` `EPERM`, root `ntpdate` live `CLOCK_REALTIME` sync (`date +%Y == 2026`), and `ls /bin | wc -l == 157`.
