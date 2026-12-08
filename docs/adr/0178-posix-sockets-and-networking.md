# ADR-0178: POSIX Sockets, Unix Domain Rights Passing, and Loopback Networking

- Status: Accepted
- Date: 2026-12-08
- Refines: [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md),
  [ADR-0159](0159-vfs-namespace-mutations-and-named-fifos.md),
  [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md),
  [ADR-0174](0174-posix-clofork-and-poll-select.md),
  [ADR-0177](0177-posix-threads-and-synchronization.md)
- Milestone: Milestone 9 (`SOM-16`)

## Context

`SOM-16` in the staged-omission manifest is the final unimplemented subsystem of
Milestone 9 (POSIX system semantics): POSIX.1-2024 sockets and networking
interfaces (`<sys/socket.h>`, `<sys/un.h>`, `<sys/uio.h>`, `<netinet/in.h>`,
`<netinet/tcp.h>`, `<arpa/inet.h>`, and `<netdb.h>`).

From first principles, POSIX sockets cannot be emulated purely in user-space
libc:

1. Sockets are first-class file descriptors that must survive `fork()` (sharing
   the underlying socket object and reference count) and `exec()` (when
   `FD_CLOEXEC` is clear), work with `read()`, `write()`, `close()`, `dup()`,
   `dup2()`, `fcntl()` (`O_NONBLOCK`, `FD_CLOEXEC`, `FD_CLOFORK`), and `fstat()`
   (`S_IFSOCK`).
2. `poll()`, `ppoll()`, `select()`, and `pselect()` must multiplex pipes,
   FIFOs, PTYs, console descriptors, and sockets inside a single blocking
   `MICROS_VFS_MESSAGE_POLL` wait and wake immediately on peer state changes or
   `EINTR`.
3. `AF_UNIX` bound sockets create real `S_IFSOCK` directory entries visible to
   `stat()`, `lstat()`, `chmod()`, `chown()`, `unlink()`, and `readdir()` across
   both `RAMFS` and durable `MFS`, and `SCM_RIGHTS` ancillary messages transfer
   live open-file references across process boundaries.
4. The production MFS root manifest already uses all seven static bootstrap
   service slots (`MICROS_BOOTSTRAP_SERVICE_CAPACITY = 7`), keeping
   `MICROS_VM_BOOT_INFO_SIZE = 364704` fixed.

Placing the bounded socket subsystem inside VFS (`MICROS_VFS_OBJECT_SOCKET`)
preserves the seven-service bootstrap ABI, exact-direction single-hop grants,
acyclic IPC, `EINTR` cancellation, `poll`/`select` multiplexing, and exact
`resources=baseline` teardown, while leaving an explicit extension point for a
future VirtIO-net external packet driver once dynamic IRQ routing (`SOM-03`) is
added.

## Decision

### 1. Filesystem `S_IFSOCK` Support (`RAMFS` and `MFS`)

- Define `MICROS_VFS_MODE_SOCK = 0x0000c000`, `MICROS_RAMFS_MODE_SOCKET =
  0x0000c000`, `MICROS_MFS_MODE_SOCKET = 0x0000c000`, and
  `MICROS_MFS_DTYPE_SOCK = 5`.
- Add `MICROS_RAMFS_MESSAGE_MKSOCK = 0x00030012` and
  `MICROS_MFS_MESSAGE_MKSOCK = 0x000a0018`, mirroring `MKFIFO` in both backends
  with `size == 0` and full journaled recovery validation in `MFS`.
- Opening an `S_IFSOCK` node via `open()` fails with
  `MICROS_VFS_RESULT_NO_DEVICE` (`ENXIO`); `truncate()` fails with
  `MICROS_VFS_RESULT_NOT_SEEKABLE`; `stat()`, `lstat()`, `chmod()`, `chown()`,
  `unlink()`, `rename()`, `link()`, and `getdents()` operate normally on both
  `RAMFS` and `MFS`.

### 2. VFS Socket Subsystem and Resident Page Limit

- Raise `MICROS_VFS_RESIDENT_PAGE_LIMIT` from `80` to `128` pages (512 KiB,
  below `RAMFS`'s 192-page and `VM`'s 200-page limits) across
  `include/micros/vfs.h`, `tools/generate_init_shell_fixture.py`, and
  `tools/generate_vfs_service_fixture.py`.
- Add `MICROS_VFS_OBJECT_SOCKET = 6` to `enum micros_vfs_object_kind`, sharing
  the 16-bit handle union in `struct micros_vfs_open_file` (still 24 bytes), and
  add `MICROS_VFS_WAITER_SOCKET = 6` plus 48-byte
  `struct micros_vfs_socket_waiter` inside `union micros_vfs_waiter` (still 48
  bytes).
- Maintain a bounded pool of `MICROS_VFS_SOCKET_CAPACITY = 16` sockets in
  `struct micros_vfs_state`, each with:
  - a 2,048-byte receive ring buffer (`MICROS_VFS_SOCKET_BUF_SIZE = 2048`);
  - up to `MICROS_VFS_SOCKET_DGRAM_MAX = 8` queued datagram headers (storing
    length, sender address, and attached rights count);
  - up to `MICROS_VFS_SOCKET_RIGHTS_MAX = 8` in-flight `SCM_RIGHTS`
    `open_files[]` references, audited by `vfs_descriptor_user_count()` so no
    in-flight descriptor can leak or dangle on close/exit;
  - up to `MICROS_VFS_SOCKET_BACKLOG_MAX = 8` pending incoming connections on
    listening sockets;
  - bounded `AF_UNIX` path (`108` bytes) and generation-tagged `bound_node`, or
    `AF_INET` loopback IPv4 (`127.0.0.1` / `0.0.0.0`) and 16-bit port with
    ephemeral port allocation (`49152..65535`) and `SO_REUSEADDR`;
  - bounded 7-state socket lifecycle (`FREE`, `UNBOUND`, `BOUND`, `LISTENING`,
    `CONNECTING`, `CONNECTED`, `CLOSED_PEER`) with independent directional
    half-close (`SHUT_RD`, `SHUT_WR`, `SHUT_RDWR`), peer-reset tracking,
    `SO_ERROR` async error reporting, `ECONNRESET` on close with unread bytes
    or unaccepted queued connections, immediate slot reclamation on final
    close, and per-socket `SO_RCVTIMEO` / `SO_SNDTIMEO` / `SO_LINGER` /
    `TCP_NODELAY`.
- Add `MICROS_VFS_MESSAGE_SOCKET = 0x00040028` with 13 sub-commands (`CREATE`,
  `PAIR`, `BIND`, `LISTEN`, `ACCEPT`, `CONNECT`, `SEND`, `RECV`, `SHUTDOWN`,
  `GETSOCKNAME`, `GETPEERNAME`, `GETSOCKOPT`, `SETSOCKOPT`) using a fixed
  192-byte `struct micros_vfs_socket_wire` header over exact single-direction
  grants (`READ` for `BIND`/`CONNECT`/`SEND`/`SETSOCKOPT`; `WRITE` for
  `ACCEPT`/`RECV`/`GETSOCKNAME`/`GETPEERNAME`/`GETSOCKOPT`; zero grant for
  `CREATE`/`PAIR`/`LISTEN`/`SHUTDOWN`) and 21 POSIX socket result codes in
  `enum micros_vfs_result`.
- Integrate `MICROS_VFS_OBJECT_SOCKET` into `vfs_io.c` (`read`/`write`/`close`),
  `vfs_descriptor.c` (`dup`/`dup2`/`fcntl`/`fstat`/`lseek`), `vfs_poll.c`
  (`POLLIN`/`POLLOUT`/`POLLHUP`/`POLLERR` and immediate `vfs_poll_wake()`),
  `vfs_process.c` (`EXIT_PROCESS`/`detach` and `INTERRUPT_PROCESS` `EINTR`),
  and `vfs_state.c` full invariant validation.

### 3. Public POSIX Networking Headers and Libc

- Add freestanding public POSIX.1-2024 headers in `include/posix/`:
  - `<sys/uio.h>` (`struct iovec`, `readv`, `writev`);
  - `<sys/socket.h>` (`socklen_t`, `sa_family_t`, `struct sockaddr`,
    `struct sockaddr_storage`, `struct msghdr`, `struct cmsghdr`, `CMSG_*`,
    `SCM_RIGHTS`, `struct linger`, `SOL_SOCKET`, `SO_*`, `AF_*`, `PF_*`,
    `SOCK_*`, `MSG_*`, `SHUT_*`, and all mandatory socket functions);
  - `<sys/un.h>` (`struct sockaddr_un`);
  - `<netinet/in.h>` and `<netinet/tcp.h>` (`struct in_addr`,
    `struct sockaddr_in`, `struct in6_addr`, `struct sockaddr_in6`,
    `IPPROTO_*`, `INADDR_*`, `TCP_NODELAY`);
  - `<arpa/inet.h>` (`htons`, `htonl`, `ntohs`, `ntohl`, `inet_addr`,
    `inet_ntoa`, `inet_pton`, `inet_ntop`);
  - `<netdb.h>` (`struct addrinfo`, `struct hostent`, `struct servent`,
    `struct protoent`, `AI_*`, `NI_*`, `EAI_*`, `getaddrinfo`, `freeaddrinfo`,
    `gai_strerror`, `getnameinfo`, `getservbyname`, `getservbyport`,
    `getprotobyname`, `getprotobynumber`).
- Extend `include/posix/errno.h`, `include/posix/sys/stat.h` (`S_IFSOCK`,
  `S_ISSOCK`), `lib/posix/posix_core.h`, and `lib/posix/posix_err.c` with all
  POSIX socket error numbers and descriptions.
- Implement `lib/posix/posix_socket.c` and `lib/posix/posix_netdb.c` over
  `lib/application/client_vfs.c`, including `SIGPIPE` delivery on broken stream
  sends (suppressed by `MSG_NOSIGNAL`), `SO_RCVTIMEO`/`SO_SNDTIMEO` bounded
  waits, and cooperative `micros_posix_pthread_hooks->io_wait_hook()` yielding
  for multithreaded network servers and clients.

## Verification

- Native ASan/UBSan tests in `ramfs-core`, `mfs-core`, `vfs-core`,
  `vfs-service-core`, `vfs-mfs`, and `posix-libc` verify `S_IFSOCK` creation,
  recovery, and open rejection; `AF_UNIX` stream/dgram/socketpair and
  `SCM_RIGHTS` transfer/truncation/close-cleanup; `AF_INET` loopback TCP/UDP
  lifecycle, ephemeral ports, `SO_REUSEADDR`, nonblocking `connect` +
  `SO_ERROR`, half-close, `ECONNRESET`, `poll`/`EINTR`, a replayable randomized
  socket state-machine model, and host `inet_pton`/`inet_ntop`/`getaddrinfo`/
  `getnameinfo`/`CMSG_*`/`strerror` unit tests.
- Real RISC-V64 QEMU `test-qemu-sockets` (`/sbin/socktest`, pure standard POSIX
  C) verifies `AF_UNIX` (`socketpair`, bound `S_IFSOCK`, `SCM_RIGHTS` across
  `fork`, `SOCK_DGRAM`), `AF_INET` loopback TCP and UDP (blocking and
  nonblocking `connect`, `SO_REUSEADDR`, `readv`/`writev`, half-close,
  `ECONNRESET`, `SIGPIPE`/`MSG_NOSIGNAL`, `fork`+`exec` inheritance), mixed
  `poll`/`select` and signal `EINTR`, `<arpa/inet.h>`/`<netdb.h>`, a
  multithreaded `<pthread.h>` TCP echo server/client, and exact post-init
  `resources=baseline` restoration.
- Real RISC-V64 QEMU `test-qemu-mfs-root` verifies `micros-vfs-service.elf`
  within the 128-page budget and durable MFS compatibility.
