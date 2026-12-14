# ADR-0246: Native WireGuard L3 Encrypted VPN Tunnel (`wg0`) and Pure-POSIX `/bin/wg`

- Status: Accepted
- Date: 2026-12-14
- Deciders: micros architecture
- Tags: net, vpn, wireguard, noise, crypto, security, posix

## Context

`micros` provides an isolated user-space dual-stack TCP/IPv4/IPv6/RAW `NET`
server ([ADR-0206](0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md)), dynamic
L3 LPM routing, a stateful packet filter (`fwctl`), and a root-only
`/proc/net/ctl` control plane
([ADR-0242](0242-net-stateful-firewall-dynamic-routing-and-ctl.md)), together
with application-layer cryptography for SSH-2/SFTP
([ADR-0231](0231-chacha20-csprng-and-modern-ssh2-suite.md),
[ADR-0233](0233-pure-posix-sftp-v3-and-scp.md)) and TLS 1.3/HTTPS
([ADR-0232](0232-pure-posix-tls13-x509-and-https.md)).

To protect arbitrary IPv4 and IPv6 traffic transparently at Layer 3 (ICMP, UDP,
TCP, raw sockets) without modifying applications, `micros` needs a native,
standards-compatible encrypted L3 VPN tunnel interface inside `NET` paired with
a pure-POSIX administration utility.

## Decision

Implement a standards-compatible WireGuard L3 VPN tunnel interface (`wg0`)
inside `servers/net/` and a pure-POSIX `/bin/wg` utility in `/bin/nutils`, with
**zero new kernel syscalls, zero new IPC message types, and zero new IPC
cycles**.

### 1. WireGuard Cryptography & Wire Protocol (`servers/net/net_wg_crypto.{h,c}`, `servers/net/net_wg.c`)

- Implement freestanding, constant-time, zero-allocation primitives inside
  `servers/net/net_wg_crypto.{h,c}`:
  - **BLAKE2s-256 / BLAKE2s-128** (RFC 7693), **HMAC-BLAKE2s**, and WireGuard
    **HKDF** (`KDF1`, `KDF2`, `KDF3`);
  - **Curve25519 / X25519** (RFC 7748) scalar multiplication with standard
    clamping and all-zero shared-secret rejection;
  - **ChaCha20-Poly1305 AEAD** (RFC 8439) with constant-time tag verification;
  - **ChaCha20 CSPRNG** seeded from boot MAC, monotonic clock, private key
    material, and explicit 256-bit `/dev/urandom` entropy fed by `/bin/wg` over
    `/proc/net/ctl`.
- Implement the exact WireGuard **`Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s`**
  protocol (Jason Donenfeld, WireGuard whitepaper Section 5):
  - `CONSTRUCTION = "Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s"`
  - `IDENTIFIER = "WireGuard v1 zx2c4 Jason@zx2c4.com"`
  - `LABEL_MAC1 = "mac1----"`
  - **Type 1 -- Handshake Initiation (`148` bytes)**: `sender_index`,
    ephemeral `E_i`, AEAD-encrypted static `S_i`, AEAD-encrypted 12-byte
    **TAI64N** timestamp (strictly monotonic anti-replay per peer), and
    `BLAKE2s-128` `mac1` authentication.
  - **Type 2 -- Handshake Response (`92` bytes)**: `sender_index`,
    `receiver_index`, ephemeral `E_r`, PSK mixing (`KDF3` with pre-shared key
    or 32 zero bytes), AEAD-encrypted empty payload, and `mac1`.
  - **Type 4 -- Transport Data (`16 + padded_len + 16` bytes)**:
    `receiver_index`, 64-bit LE nonce counter, AEAD ciphertext over 16-byte
    zero-padded inner IPv4/IPv6 packet (or 0-byte encrypted keepalive).
  - **RFC 6479 2048-bit sliding anti-replay window** per receiving session key.
  - **Both Initiator and Responder roles**, `current` + `next` (unconfirmed
    responder) + `previous` symmetric keypair rotation, automatic handshake
    initiation on first routed packet with
    1-packet staging and immediate flush upon Type 2 completion, handshake retry
    (`5s`), rekey-after-time (`120s`), reject-after-time (`180s`), optional
    `persistent_keepalive`, and explicit volatile zeroing of all secrets on
    rekey, peer removal, and flush.

### 2. L3 Virtual Interface `wg0`, Cryptokey Routing, and Firewall Integration

- Add `MICROS_NET_IFACE_WG0 = 3` (`wg0`, default MTU `1420`, bounded
  `576..1420`) with up to `4` peers and `4` IPv4/IPv6 allowed-IPs CIDRs per
  peer.
- **LPM Routing**: configuring `wg0` IPv4/netmask installs a system route on
  `MICROS_NET_IFACE_WG0`; explicit `route add ... dev wg0` and IPv6 tunnel
  prefixes (`fd10:200::/64`, etc.) route seamlessly into `wg0`.
- **Cryptokey Routing**:
  - Egress selects the unique peer with the longest matching `allowed_ips`
    prefix for the inner packet's destination IP.
  - Ingress strictly verifies that the decrypted inner packet's source IP
    matches one of the authenticated sender peer's `allowed_ips` prefixes
    (dropping spoofed inner packets before delivery).
- **Non-Recursive Encapsulation & Decapsulation**:
  - Outer encrypted WireGuard UDP datagrams always transmit directly on `eth0`
    (guarded by `wg_encapsulating`), preventing any routing loop.
  - Decrypted inner IPv4/IPv6 packets enter `net_ipv4_rx()` / `net_ipv6_rx()`
    tagged with `MICROS_NET_IFACE_WG0` so `fwctl` firewall rules can filter
    `iface wg0` cleanly alongside `eth0` and `lo`.
  - Incoming UDP datagrams matching `wg0.listen_port` while `wg0` is up are
    intercepted in `net_udp_rx_v4()` / `net_udp_rx_v6()` before user sockets.

### 3. Zero-Growth Control Plane, `/proc/net/wg`, and Pure-POSIX `/bin/wg`

- Reuse the existing 128-byte `struct micros_net_config_req` (carving
  `uint8_t key_a[32]` from `reserved[48]`, preserving `sizeof == 128`) with
  subcommands:
  - `MICROS_NET_CFG_WG_SET_IFACE` (`13`), `MICROS_NET_CFG_WG_SET_PEER` (`14`),
    `MICROS_NET_CFG_WG_SET_PEER_PSK` (`15`),
    `MICROS_NET_CFG_WG_ADD_ALLOWED_IP` (`16`), `MICROS_NET_CFG_WG_DEL_PEER`
    (`17`), `MICROS_NET_CFG_WG_FLUSH` (`18`), plus `MICROS_NET_CFG_IFACE_SET`
    extended for `MICROS_NET_IFACE_WG0`.
- Add `MICROS_NET_INFO_SUBKIND_WG = 4` returning `struct micros_net_wg_snapshot`
  (public metadata only -- **private keys and preshared keys are write-only and
  never exported**), exposed in `VFS` as read-only `/proc/net/wg` (`0444`,
  expanding `/proc/net` from `8` to `9` entries) and controlled via root-only
  `0200 /proc/net/ctl` (guarded by `euid == 0` and `MICROS_PLEDGE_ADMIN`).
- Add pure-POSIX `/bin/wg` (`user/posix_net_utils/nu_wg.c`, hardlinked to
  `/bin/nutils`, expanding `/bin` from `171` to `172` utilities):
  - `wg genkey`, `wg pubkey`, `wg genpsk`, `wg show [wg0]`, `wg set wg0 ...`,
    `wg setconf wg0 <file>`;
  - Extend `ifconfig`, `route`, and `fwctl` to support `wg0`.

## Consequences

- `micros` gains a real, cryptographically authenticated, standards-compatible
  Layer-3 WireGuard VPN tunnel capable of carrying encrypted ICMPv4/ICMPv6,
  UDPv4/UDPv6, and TCPv4/TCPv6/HTTP traffic across untrusted networks.
- `micros-net-service.elf` remains well within its 96-page resident budget and
  single-page (4 KiB) stack limit by keeping crypto scratch buffers in
  `micros_net_state` BSS.
- Independent interoperability is proven on both host (RFC 7693/7748/8439 +
  Noise_IKpsk2 unit/model tests under ASan/UBSan) and real 4-hart RISC-V64 QEMU
  against an independently written pure-Python WireGuard peer in
  `tools/qemu_smoke_net_peer.py`.
