# ADR-0232: Pure-POSIX TLS 1.3 (RFC 8446), X.509v3 Ed25519 PKI, and HTTPS (`httpget`, `httpd`, `certgen`)

- Status: Accepted
- Date: 2026-12-12

## Context

[ADR-0231](0231-chacha20-csprng-and-modern-ssh2-suite.md) upgraded `/dev/urandom` to a 256-bit ChaCha20 CSPRNG and established a zero-dependency, constant-time, pure-POSIX cryptographic foundation (SHA-256/512, ChaCha20-Poly1305 AEAD, X25519, Ed25519) for SSH-2, while HTTP traffic (`httpget` and `httpd` from [ADR-0218](0218-posix-networking-utilities-suite.md) and [ADR-0224](0224-network-daemons-httpd-and-rlogind.md)) remained cleartext-only.

Delivering authenticated, encrypted HTTPS and standards-compliant PKI on `micros` requires:

1. A zero-dependency, pure-POSIX **TLS 1.3 (RFC 8446)** protocol engine reusing the audited SHA-256, ChaCha20-Poly1305, X25519, and Ed25519 primitives with zero code duplication;
2. Strict **ASN.1/DER** parsing and encoding for **X.509v3 (RFC 5280)** certificate chains, **PKCS#8 Ed25519 (RFC 8410)** keys, and **RFC 6125 / RFC 9525** SAN hostname/IP verification;
3. End-to-end HTTPS support in `/bin/httpget` and `/bin/httpd`, plus a native `/bin/certgen` PKI utility persisted under `/etc/ssl`, interoperable on the wire with real OpenSSL 3.x (`openssl s_client`, `openssl s_server`, `openssl verify`).

## Decision

1. **Pure-POSIX TLS 1.3 & X.509v3 modules (`user/posix_net_utils/nu_tls*.{h,c}`)**:
   - Author the TLS 1.3 and X.509v3 modules inside the verified `user/posix_net_utils` pure-POSIX target (zero `micros/*` includes, zero `__micros__` guards, `-Wframe-larger-than=768` clean) and link them alongside the shared `user/posix_ssh/ssh_hash.c` and `user/posix_ssh/ssh_curve25519.c` crypto core into `micros_posix_net_utils` (`/bin/nutils`).
   - **HKDF & Key Schedule (`nu_tls_hkdf.c`)**: Implement RFC 2104 HMAC-SHA256, RFC 5869 HKDF-Extract/Expand, RFC 8446 Section 7.1 `HKDF-Expand-Label` / `Derive-Secret`, and `KeyUpdate` traffic-secret ratcheting with explicit secret wiping (`ssh_zero_mem`).
   - **Strict X.509v3 & PKCS#8 Codec (`nu_tls_x509.c`)**:
     - Strict DER parser rejecting non-minimal lengths, indefinite encodings, trailing bytes, non-Ed25519 OIDs, and unrecognized critical extensions (RFC 5280 Section 4.2).
     - Full X.509v3 chain validator (`<= 4` certificates) enforcing issuer/subject DER chaining, `BasicConstraints` (`CA:TRUE` + `pathLenConstraint`), `KeyUsage` (`keyCertSign`), `UTCTime`/`GeneralizedTime` validity bounds, Ed25519 signature verification at each link, and RFC 6125/9525 SAN matching (IPv4/IPv6 `iPAddress` literals without CN fallback; case-insensitive `dNSName` and leftmost-label wildcard matching; CN fallback only when no SANs exist).
     - PKCS#8 Ed25519 (`OID 1.3.101.112`) PEM key reader/writer (`O_NOFOLLOW` + `fstat` regular-file and `0077` mode enforcement) and RFC 5280/8410 X.509v3 CA and leaf certificate generator.
   - **TLS 1.3 Record Layer & Handshake (`nu_tls_record.c`, `nu_tls_handshake.c`)**:
     - Cipher suite `TLS_CHACHA20_POLY1305_SHA256` (`0x1303`), `x25519` (`0x001d`) key exchange, `ed25519` (`0x0807`) signatures, SNI (`server_name`, omitted for IP literals), ALPN (`http/1.1`), RFC 8446 Section 4.1.3 downgrade sentinel verification, middlebox `ChangeCipherSpec` compatibility, `NewSessionTicket` tolerance, `KeyUpdate` support, fail-closed record sequence-number ceiling (`2^32`), encrypted `close_notify` alerts, and immediate erasure of all ephemeral and handshake secrets.

2. **PKI Utility & HTTPS Integration (`/bin/certgen`, `/bin/httpget`, `/bin/httpd`, `/etc/ssl`)**:
   - Ship `/bin/certgen` (hardlinked to `/bin/nutils`, expanding `/bin` from 143 to 144 entries) and `/etc/ssl` (`0755`) on the unified persistent MFS v2 image for generating Root CAs, CA-signed/self-signed SAN server certificates, inspecting certificates, and verifying certificate chains.
   - Extend `/bin/httpget` (`user/posix_net_utils/nu_nc_http.c`) to accept `https://` URLs (default port `443`), `--cacert <pem>` (default `/etc/ssl/ca.pem`), and `-k`/`--insecure` (still requiring TLS 1.3 encryption and `CertificateVerify` proof of possession).
   - Extend `/bin/httpd` (`user/posix_net_utils/nu_httpd.c`) with `--tls`, `--cert <pem>` (default `/etc/ssl/server.pem`), and `--key <pem>` (default `/etc/ssl/server.key`), using bounded fork-per-connection TLS 1.3 workers (`NU_HTTPD_MAX_CLIENTS = 8`) that verify cert/key match at startup, wipe the private key in each worker immediately after handshake, and serve full HTTP/1.1 (`GET`/`HEAD`, keep-alive, `Range`, `ETag`, directory listings) over TLS 1.3.

## Consequences

- **Positive**:
  - Closes the cleartext HTTP gap with standards-compliant TLS 1.3 (`0x1303`), strict X.509v3 Ed25519 PKI, and zero external dependencies.
  - Reuses the audited pure-POSIX cryptographic core from ADR-0231 without duplicating SHA-256, ChaCha20-Poly1305, X25519, or Ed25519.
  - Verified bidirectionally on the wire against real OpenSSL 3.0.13 (`openssl s_client`, `openssl s_server`, `openssl verify`, `openssl req`) on host and across cold reboots on 4-hart RISC-V64 QEMU.
- **Negative**:
  - Increases `/bin/nutils` footprint on the 8 MiB MFS v2 image by linking the shared crypto and TLS 1.3 modules.
- **Verification**:
  - `posix-tls-utils` host ASan/UBSan suite covering RFC 5869 HKDF vectors, RFC 8448 TLS 1.3 key-schedule vectors, strict X.509v3 DER/chain/SAN negative tests, live bidirectional OpenSSL 3.0.13 interoperability (`s_client`, `s_server`, `verify`, `req`), and end-to-end `certgen`/`httpd --tls`/`httpget https://` tests (including MITM/hostname/CA rejection, multi-record >32 KiB transfers, and `KeyUpdate`).
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying persisted `/etc/ssl/{ca.pem,ca.key,server.pem,server.key}`, `certgen`, live `httpd --tls`, `httpget https://` (explicit and default `/etc/ssl/ca.pem` CA verification, hostname mismatch rejection, `netstat -lnt`), and `ls /bin | wc -l == 144`.
