# ADR-0230: Live Network Procfs (`/proc/net`) and System Introspection Utilities (`ifconfig`, `netstat`, `top`)

- Status: Accepted
- Date: 2026-12-12

## Context

Following [ADR-0228](0228-live-rs-self-healing-service-supervision.md) (live `RS` service supervision) and [ADR-0229](0229-modern-unix-essentials-and-live-memory-telemetry.md) (live physical memory telemetry and modern Unix essentials), `micros` runs a unified 11-service, 4-hart SMP, multi-user, networked OS image with live `httpd` and `rlogind` daemons. However, operators and scripts inside the guest still lacked live visibility into the isolated `NET` server's interface configuration, DHCP lease state, RX/TX byte and packet counters, and active TCP/UDP socket table, as well as a unified live task/memory/load monitor.

Meanwhile, `include/micros/net.h` already reserved `MICROS_NET_MESSAGE_INFO = 0x000c0004`, and VFS already maintains a single acyclic `VFS -> NET` IPC edge. Exposing network introspection through `/proc/net` over that existing edge avoids adding any new kernel syscall, avoids breaking the microkernel privilege boundary, and keeps all userland introspection commands pure portable POSIX C.

## Decision

1. **Bounded `MICROS_NET_MESSAGE_INFO` snapshot protocol (`include/micros/net.h`, `servers/net/`)**:
   - Promote `enum micros_net_tcp_state` to `include/micros/net.h` and define fixed-layout, 8-byte-aligned `struct micros_net_socket_info` (`48` bytes) and `struct micros_net_info_snapshot` (`1312` bytes, verified by `_Static_assert`).
   - Track 64-bit RX/TX/drop frame and byte counters on VirtIO-Net (`eth0`) plus loopback (`lo`) RX/TX packet and byte counters in `struct micros_net_state`.
   - Implement `micros_net_fill_info_snapshot()` to export interface link/DHCP flags, MTU, MAC, IPv4/netmask/gateway/DNS, IPv6 global/link-local/gateway addresses, interface counters, and active sockets (filtering out internal unaccepted backlog children and closed orphans).
   - Handle `MICROS_NET_MESSAGE_INFO` exclusively from the VFS endpoint (`msg.source == vfs_ep`), writing the snapshot via a VFS-owned `MICROS_GRANT_PERMISSION_WRITE` grant from the aligned static `net_xfer_buf` (zero additional stack or BSS growth on `NET`'s single-page stack).

2. **VFS `procfs` `/proc/net` subtree (`servers/vfs/`)**:
   - Add `query_net_info` to `struct micros_vfs_io` (`servers/vfs/vfs_core.h`), implemented in `servers/vfs/vfs_service.c` via `MICROS_NET_MESSAGE_INFO` over a single grant revoked immediately on return.
   - Add virtual directory `/proc/net` (`0555`) and read-only virtual files (`0444`) `/proc/net/dev`, `/proc/net/tcp`, and `/proc/net/udp` in `servers/vfs/vfs_virtual.c` using static scratch storage (`vfs_net_info_scratch`), `VFS_VIRTUAL_TEXT_CAP = 4096` (fitting all 24 worst-case IPv6 socket rows), and line-atomic row emission.
   - Expose deterministic, whitespace-delimited, script-friendly tables:
     - `/proc/net/dev`: `lo` and (when `NET` is online) `eth0` state, MTU, MAC, IPv4/netmask/gateway/DNS, IPv6 global/link-local, and RX/TX packet/byte/drop counters;
     - `/proc/net/tcp`: `tcp`/`tcp6` local/remote endpoints, TCP state (`LISTEN`, `ESTABLISHED`, `TIME_WAIT`, etc.), and RX/TX queue depths;
     - `/proc/net/udp`: `udp`/`udp6` local/remote endpoints, `ESTABLISHED`/`UNCONN` state, and RX/TX queue depths.

3. **Pure-POSIX introspection utilities (`/bin/ifconfig`, `/bin/netstat`, `/bin/top`)**:
   - Add `/bin/ifconfig` and `/bin/netstat` to `user/posix_net_utils/` (`/bin/nutils`, hardlinked into `/bin`):
     - `ifconfig [-a] [-s] [iface]`: parses `/proc/net/dev` to display active (or all with `-a`, compact table with `-s`, or specific named) interfaces with flags, MTU, MAC, IPv4/netmask/gateway/DNS, IPv6 addresses, and RX/TX counters; returns non-zero on missing interface or invalid options.
     - `netstat [-a] [-l] [-t] [-u] [-n] [-i]`: parses `/proc/net/tcp`, `/proc/net/udp`, and `/proc/net/dev` to display active connections, listening sockets (`-l`), all sockets (`-a`), protocol filters (`-t`/`-u`), wildcarded zero peer ports on listeners, and interface statistics (`-i`).
   - Add `/bin/top` to `user/posix_tool_utils/` (`/bin/tutils`, hardlinked into `/bin`):
     - `top [-b] [-n count] [-d seconds] [-p pid]`: combines `sysinfo(2)` (uptime, 1/5/15-minute load averages, total/used/free KiB physical RAM, task count), `/proc/services` (online control-plane and managed service counts), and `/proc/<pid>/status` (sorted PID, PGID, SID, UID, open FD count, controlling TTY).
     - Defaults to single-shot batch output when stdout/stdin is not a TTY or `-b` is given, and interactive VT100 refresh with raw-mode `'q'`/`Ctrl-C` exit and termios restoration on a TTY.
   - Both utilities stay in `pure_posix_targets` (zero `micros/*.h` headers, zero `__micros__` conditionals, `-Wframe-larger-than=768` compliant) and expand `/bin` in the unified OS image from 136 to 139 commands.

## Consequences

- **Positive**:
  - Operators and shell scripts can inspect live VirtIO-Net DHCP leases, IPv6 addresses, RX/TX counters, live TCP/UDP listening and established sockets, and combined load/memory/process/service health directly from the guest OS.
  - Zero new kernel syscalls, zero new privilege edges, and zero stack growth in `VFS` or `NET`.
- **Negative**:
  - Adds one static `1312`-byte snapshot scratch buffer in `VFS` BSS and expands `VFS_VIRTUAL_TEXT_CAP` from `1536` to `4096` bytes.
- **Verification**:
  - Host ASan/UBSan tests in `net-core`, `vfs-core`, `posix-net-utils`, and `posix-tool-utils`.
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying `/proc/net/{dev,tcp,udp}`, `ifconfig`, `ifconfig -s`, live `netstat -lnt` against active `httpd` (`:8080`) and `rlogind` (`:2323`), `top -b -n 1`, `top -bn1 -p 1`, and `ls /bin | wc -l == 139`.
