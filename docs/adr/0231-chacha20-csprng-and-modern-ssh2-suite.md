# ADR-0231: ChaCha20 CSPRNG (`/dev/urandom`) and Modern Pure-POSIX SSH-2 Suite (`ssh`, `sshd`, `ssh-keygen`)

- Status: Accepted
- Date: 2026-12-12

## Context

Through [ADR-0224](0224-network-daemons-httpd-and-rlogind.md) and [ADR-0230](0230-proc-net-and-system-introspection-utilities.md), `micros` shipped dual-stack VirtIO-Net networking, plaintext remote login (`rlogind`), and `/proc/net` introspection, while `/dev/urandom` in `servers/vfs/vfs_virtual.c` still backed reads with a non-cryptographic 64-bit SplitMix64 generator (`prng_state`).

Providing authenticated, encrypted remote shell access and cryptographic key management requires both:

1. A cryptographically strong, backtracking-resistant CSPRNG backing `/dev/urandom` and `/dev/random` inside `VFS` without adding kernel syscalls or external dependencies; and
2. A modern, constant-time, zero-dependency pure-POSIX SSH-2 implementation interoperable with real OpenSSH 9.x clients and key tools.

## Decision

1. **Fast-Key-Erasure 256-bit ChaCha20 CSPRNG in `VFS` (`servers/vfs/`)**:
   - Replace `prng_state` in `struct micros_vfs_state` with `csprng_key[8]`, `csprng_counter`, and `csprng_seeded` (validated zero in `MICROS_VFS_PHASE_READY_UNMOUNTED`).
   - Implement a 20-round RFC 8439 ChaCha20 fast-key-erasure CSPRNG in `servers/vfs/vfs_virtual.c`: every `/dev/urandom` or `/dev/random` read mixes monotonic ticks, caller PID, and monotonic counter into a 96-bit nonce, overwrites `csprng_key` from block 0 immediately for forward secrecy, generates output from remaining blocks, and wipes local keystream buffers after copying to the user grant.
   - Writing to `/dev/urandom` or `/dev/random` absorbs caller entropy into `csprng_key` via 32-byte XOR chunks followed by a full ChaCha20 block permutation.

2. **Pure-POSIX constant-time modern cryptography core (`user/posix_ssh/`)**:
   - Author standalone, zero-dependency pure-POSIX C17 cryptographic primitives (registered in `pure_posix_targets` and compliant with `-Wframe-larger-than=768`):
     - FIPS 180-4 **SHA-256** and **SHA-512**;
     - RFC 8439 **ChaCha20**, **Poly1305** (26-bit limbs using standard `uint64_t`), **AEAD_CHACHA20_POLY1305**, and OpenSSH **`chacha20-poly1305@openssh.com`** packet encryption/authentication;
     - RFC 7748 **X25519** constant-time Montgomery ladder over GF(2^255 - 19) with all-zero low-order shared-secret rejection;
     - RFC 8032 **Ed25519** key generation, signing, and verification with strict canonical `S < L` and canonical point checks;
     - Explicit `volatile` erasure (`ssh_zero_mem`) of all secret buffers and workspaces on exit.

3. **Pure-POSIX SSH-2 multi-call suite (`/bin/sshutils`: `/bin/ssh`, `/bin/sshd`, `/bin/ssh-keygen`)**:
   - Implement RFC 4251-4254 + RFC 8709 (`ssh-ed25519`) + RFC 8731 (`curve25519-sha256` / `curve25519-sha256@libssh.org`) + OpenSSH `kex-strict` + `chacha20-poly1305@openssh.com` + `openssh-key-v1` key serialization.
   - `/bin/ssh-keygen`: generates `0600` OpenSSH-format Ed25519 private keys and `0644` `.pub` files (`-t ed25519 -f ... -C ... -N ""`), prints public keys (`-y`), and computes OpenSSH `SHA256:` fingerprints (`-l`).
   - `/bin/sshd`: fork-per-session SSH-2 daemon with immediate host-private-key erasure after KEX, `publickey` (`~/.ssh/authorized_keys`, refusing world-writable files) and `password` (`/etc/shadow` constant-time `crypt()`) authentication, locked-account rejection, `"session"` channel (`pty-req`, `window-change`, `shell`, `exec`, stdout/stderr data, `exit-status`), privilege drop when running as root, atomic PID file, and clean `SIGTERM` shutdown.
   - `/bin/ssh`: SSH-2 client supporting IPv4/IPv6, `known_hosts` (`accept-new`, `yes`, `no`, fail-closed MITM mismatch rejection), Ed25519 `publickey` (`-i`) and `password` auth, remote `exec` with exact exit status propagation, and interactive `-t` PTY sessions with signal-safe `termios` restoration.
   - Ship `/bin/sshutils` with hardlinks `/bin/ssh`, `/bin/sshd`, `/bin/ssh-keygen` and `/etc/ssh` on the unified persistent MFS v2 image (expanding `/bin` from 139 to 143 entries).

## Consequences

- **Positive**:
  - Upgrades `/dev/urandom` across the entire OS to a forward-secret 256-bit ChaCha20 CSPRNG.
  - Delivers real encrypted, authenticated remote execution and interactive PTY login (`curve25519-sha256` + `ssh-ed25519` + `chacha20-poly1305@openssh.com`) verified directly against real OpenSSH 9.6p1 (`ssh` and `ssh-keygen`) on host and self-hosted across cold reboots in 4-hart QEMU.
  - Establishes a reusable pure-POSIX C17 cryptographic core for future TLS 1.3 transport security.
- **Negative**:
  - Adds one `106 KiB` multi-call binary (`/bin/sshutils`) to the 8 MiB MFS v2 disk image and `40` bytes to `struct micros_vfs_state`.
- **Verification**:
  - `vfs-core` ChaCha20 CSPRNG multi-block and forward-secrecy rekey tests under ASan/UBSan.
  - `posix-ssh-utils` host ASan/UBSan suite verifying FIPS 180-4 / RFC 7748 / RFC 8032 / RFC 8439 vectors, OpenSSH `chacha20-poly1305@openssh.com`, bidirectional `/usr/bin/ssh-keygen` interop, live `ssh`/`sshd` (`publickey`, `password`, locked account, unauthorized key, MITM `known_hosts`, PTY `-t`), and live real OpenSSH 9.6p1 `/usr/bin/ssh` -> `micros` `sshd` interoperability.
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying persisted `/etc/ssh/ssh_host_ed25519_key`, `ssh-keygen`, `sshd`, `ssh` (`publickey`, `password`, `-t` PTY, unauthorized key rejection, exact exit status, persisted `known_hosts` `StrictHostKeyChecking=yes`), and `ls /bin | wc -l == 143`.
