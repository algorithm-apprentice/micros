# ADR-0224: Pure-POSIX Multi-Client HTTP/1.1 Server (`httpd`) and Authenticated TCP-to-PTY Remote Login Daemon (`rlogind`)

- Status: Accepted
- Date: 2026-12-12

## Context

With the unified 11-service 4-hart SMP microkernel OS (`ADR-0223`), VirtIO-Net
dual-stack TCP/IPv4/IPv6 server (`ADR-0206`), POSIX PTY subsystem (`ADR-0168`..
`ADR-0171`), and multi-user `/etc/shadow` authentication (`ADR-0222`) in place,
`micros` can run real inbound network services serving persistent MFS v2 files
and interactive authenticated remote shells over VirtIO-Net and loopback.

Currently, `/bin/nutils` (`user/posix_net_utils/`, `ADR-0218`) only provides
outbound networking clients (`ping`, `host`, `nc`, `httpget`). There are no
network servers exercising inbound `bind`/`listen`/`accept`/`poll` over
VirtIO-Net or bridging external TCP clients to authenticated `/dev/pts/N`
remote shells.

## Decision

1. **Extend Pure-POSIX `/bin/nutils` (`user/posix_net_utils/`, `POSIX-UT-09`)
   with `httpd` and `rlogind`**:
   - Keep `user/posix_net_utils/` 100% pure standard POSIX C17 (zero
     `micros/*.h` includes, zero `__micros__` branches), non-setuid (`0755`),
     and install `/bin/httpd` and `/bin/rlogind` as hardlinks to `/bin/nutils`
     (bringing `/bin` to `126` commands).
   - Provide `fchown(2)` ownership transfer for `MICROS_VFS_OBJECT_PTY_SLAVE` in
     `servers/vfs/vfs_cred.c` so root-run login daemons can transfer
     `/dev/pts/N` slave ownership (`pair->uid`, `pair->gid`) cleanly to the
     authenticated user before dropping privileges.

2. **`httpd` -- Event-Driven Multi-Client HTTP/1.1 Server (`nu_httpd.c`)**:
   - Single-process non-blocking `poll(2)` loop serving up to `8` concurrent
     TCP clients over IPv4 or dual-stack IPv6 (`-p port`, `-b bind_addr`,
     `-d docroot`, `-6`, `-n max_requests`, `-P pidfile`, `-q`).
   - Supports `GET` and `HEAD`, `HTTP/1.1` persistent keep-alive and `HTTP/1.0`
     connections, `Host:` enforcement on `HTTP/1.1`, `Range: bytes=...` (`206`
     / `416`), `ETag` / `If-None-Match` (`304 Not Modified`), MIME types,
     `index.html` + HTML-escaped directory listings, `400`/`403`/`404`/`405`/
     `416`/`431`/`501` status handling, and strict canonical path + `realpath()`
     confinement rejecting `%00`, `..`, and symlink escapes outside `docroot`.
   - Writes `-P pidfile` atomically strictly after `listen()` succeeds and
     shuts down cleanly on `SIGTERM`/`SIGINT` (`SIGPIPE` ignored).

3. **`rlogind` -- Authenticated Multi-Session TCP-to-PTY Remote Login Daemon
   (`nu_rlogind.c`)**:
   - Single-process non-blocking `poll(2)` daemon managing up to `4` concurrent
     remote login sessions (`-p port`, `-b bind_addr`, `-6`, `-n max_sessions`,
     `-P pidfile`, `-A auth_dir`, `-q`), requiring only one child process per
     authenticated shell session.
   - Implements non-blocking interactive `login:` / `Password:` authentication
     with RFC 854 Telnet IAC sequence stripping (compatible with both plain
     `nc` and `telnet`), `crypt(3)` + constant-time verification against
     `/etc/shadow` + `/etc/passwd` (rejecting locked `!`/`*` and empty
     passwords, scrubbing password buffers, up to 3 attempts per connection).
   - On authentication success, allocates a POSIX PTY (`posix_openpt`,
     `grantpt`, `unlockpt`, `ptsname`), forks the session child, creates a
     new session (`setsid`) with controlling terminal (`TIOCSCTTY`), transfers
     PTY ownership (`fchown`), drops privileges (`setgroups`, `setgid`,
     `setuid`, failing closed when running as root), resets environment
     (`HOME`/`USER`/`LOGNAME`/`SHELL`/`PATH`/`TERM`), changes to `$HOME`, and
     execs the user's login shell (`-sh`).
   - Relays TCP <-> PTY master bidirectionally via `poll(2)` with bounded
     non-blocking buffers, drains final PTY output on shell exit before TCP
     FIN, terminates/reaps children on client disconnect or `SIGTERM`/`SIGINT`,
     and leaves zero leaked processes, PTYs, or sockets.

4. **Verification**:
   - Host ASan/UBSan CTest (`posix-net-utils`): unit tests for HTTP request
     parsing, percent-decoding/traversal rejection, Range/ETag handling, Telnet
     IAC stripping, plus live loopback multi-client `httpd` (concurrent
     requests, keep-alive, `HEAD`, `Range`, `304`, directory listing, symlink
     escape `403`, `405`) and live `rlogind` (wrong password, locked user,
     Telnet IAC, valid login -> real PTY `tty`/`echo`/`exit`, concurrent
     sessions, clean `SIGTERM` shutdown).
   - Host `vfs-core` CTest: `fchown()` on PTY slave FD (root succeeds,
     `MICROS_CRED_NO_CHANGE` preserves owner, non-root owner GID change
     restricted to member groups, non-root UID/non-owner change rejected
     `MICROS_VFS_RESULT_ACCESS`/`EACCES`, ownership reflected in `fstat()`).
   - 4-hart QEMU `test-qemu-os-full`: runs live `httpd` and `rlogind` on
     `micros`, verified from BOTH guest loopback (`httpget`, `nc`) AND external
     Layer-2 VirtIO-Net peer (`10.0.2.2 -> 10.0.2.16:8080` keep-alive HTTP/1.1
     + traversal `403`, and `10.0.2.2 -> 10.0.2.16:2323` failed password +
     valid `alice` PTY shell over VirtIO-Net), followed by clean `SIGTERM`
     shutdown and exact post-init resource baseline restoration.

## Consequences

- `micros` becomes a real networked multi-user Unix host serving static web
  content and authenticated remote interactive PTY login sessions over
  VirtIO-Net with zero kernel changes and zero private-header dependencies.
- `servers/vfs/vfs_cred.c` gains POSIX `fchown()` support on PTY slave
  descriptors, strengthening multi-user PTY isolation.
