# ADR-0218: Pure-POSIX Networking Utilities Suite (`/bin/nutils`: `ping`, `host`, `nc`, `httpget`)

- Status: Accepted
- Date: 2026-12-11
- Deciders: micros architecture
- Tags: posix, networking, utilities, virtio-net, dns, icmp, tcp, udp, http

## Context

With VirtIO-Net MMIO v2 and the isolated user-space `NET` dual-stack
TCP/IPv4/IPv6/RAW/DNS server (`ADR-0206`), the unified 8-service 4-hart
persistent-MFS full-POSIX OS image (`ADR-0207`, `ADR-0214`), the complete
self-hosting development toolchain (`make`, `vi`/`ex`, `c17`, `lex`, `yacc`;
`ADR-0213`, `ADR-0215`, `ADR-0216`), and complete IEEE Std 1003.1-2024 Base +
XSI (`_XOPEN_UNIX = 1`; `ADR-0217`) conformance, `micros` provides full
programmatic POSIX sockets but still lacked interactive command-line
networking utilities in `/bin`.

Interactive diagnostics, name lookup, raw TCP/UDP stream/datagram plumbing,
and HTTP retrieval should be pure standard POSIX C17 applications layered
entirely on `<sys/socket.h>`, `<netdb.h>`, `<arpa/inet.h>`, `<poll.h>`, and
`<time.h>`, with zero private kernel or `micros` headers.

## Decision

Introduce a dedicated pure-POSIX C17 multi-call binary **`/bin/nutils`** under
`user/posix_net_utils/` (hardlinked at `/bin/ping`, `/bin/host`, `/bin/nc`,
and `/bin/httpget`, registered as capability-matrix suite `POSIX-UT-09`):

1. **Multi-call dispatcher and protocol helpers (`nu_core.h`, `nu_main.c`)**:
   - Dispatches via `argv[0]` basename (`ping`, `host`, `nc`, `httpget`) or
     explicit `/bin/nutils <applet> [args...]`.
   - Provides reusable, unit-testable RFC 1071 Internet checksum, ICMPv4/ICMPv6
     Echo build/verify helpers, strict `http://` URL parser (rejecting control
     characters / CRLF injection and supporting bracketed IPv6 literals), and
     RFC 9112 HTTP/1.1 response header + `Transfer-Encoding: chunked` decoder.

2. **`ping` and `host` (`nu_ping_host.c`)**:
   - `ping [-4 | -6] [-q] [-c count] [-W timeout_ms] host`: resolves `host` via
     `getaddrinfo()`, sends ICMPv4 (type 8) or ICMPv6 (type 128) Echo Requests
     over `SOCK_RAW`, matches replies by ID and sequence under `poll()`,
     measures RTT via `CLOCK_MONOTONIC`, prints standard packet-loss summary,
     and exits `0` iff at least one echo reply is received.
   - `host [-4 | -6] name`: resolves A and AAAA records through `getaddrinfo()`
     (using `/etc/resolv.conf`) and prints deduplicated canonical address lines.

3. **`nc` and `httpget` (`nu_nc_http.c`)**:
   - `nc [-4 | -6] [-u] [-l] [-w timeout_s] [host] port`: dual-stack TCP and
     UDP client and `-l` listen mode, using `poll()` for bidirectional
     `stdin`/`stdout` relay and clean TCP half-close (`SHUT_WR`) on `stdin`
     EOF.
   - `httpget [-4 | -6] [-i] [-o file] [-w timeout_s] url`: dual-stack
     HTTP/1.1 `GET` client supporting `Content-Length`, `Transfer-Encoding:
     chunked`, and close-delimited responses, optional header display (`-i`),
     and file output (`-o`), returning `0` on `2xx` status.

4. **Packaging and Verification**:
   - Package `/bin/nutils` plus hardlinks `/bin/ping`, `/bin/host`, `/bin/nc`,
     and `/bin/httpget` onto `mfs-root.seed.img` in `build-os-full-image`.
   - Extend `tools/qemu_smoke_net_peer.py` with a deterministic in-process
     HTTP/1.1 responder on TCP port `80` (`10.0.2.2:80` and `[fd00::2]:80`).
   - Verify natively with ASan/UBSan host CTest `posix-net-utils`
     (`tests/host/posix_net_utils_test.c`) covering protocol parsers and live
     loopback `host`, `nc` TCP (`-l` server + client), `nc -u` UDP, and
     `httpget` (`Content-Length`, chunked, `404`, `-i`, `-o`).
   - Verify end-to-end from `/bin/sh` over VirtIO-Net on 4-hart QEMU `virt` in
     `test-qemu-os-full` (`host peer.micros.test`, `ping -c 1 10.0.2.2`,
     `echo "hello-net" | nc 10.0.2.2 8080`, `httpget http://peer.micros.test/hello`).

## Consequences

- `micros` ships practical interactive networking tools (`/bin/ping`,
  `/bin/host`, `/bin/nc`, `/bin/httpget`) operating directly over the isolated
  user-space `NET` service and VirtIO-Net MMIO v2.
- Zero kernel, server, or POSIX libc ABI changes are required.
