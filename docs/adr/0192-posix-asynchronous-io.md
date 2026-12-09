# ADR-0192: POSIX.1-2024 Asynchronous I/O (`<aio.h>`)

- Status: Accepted
- Date: 2026-12-09
- Related: [ADR-0081](0081-complete-posix-compatible-system-goal.md), [ADR-0177](0177-posix-threads-and-synchronization.md), [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md), [ADR-0191](0191-posix-realtime-signals-sigev-thread-robust-mutex-and-shell-libc.md)

## Context

Under [ADR-0081](0081-complete-posix-compatible-system-goal.md) and
[ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md), IEEE Std
1003.1-2024 mandates Asynchronous I/O (`<aio.h>`, `_POSIX_ASYNCHRONOUS_IO =
202405L`, Base option group `AIO`, matrix item `NYI-01`).

With [ADR-0177](0177-posix-threads-and-synchronization.md) (cooperative M:1
POSIX threads with non-blocking I/O yield hooks) and
[ADR-0191](0191-posix-realtime-signals-sigev-thread-robust-mutex-and-shell-libc.md)
(realtime signals `SIGRTMIN..SIGRTMAX`, `MICROS_SI_ASYNCIO`, `sigqueue`, and
`SIGEV_THREAD`), all kernel and PM primitives needed for standard POSIX
asynchronous I/O are already present and verified on RISC-V64 QEMU.

## Decision

Implement complete IEEE Std 1003.1-2024 Base Asynchronous I/O (`<aio.h>`) in
user-space libc with zero kernel, PM, or VFS ABI changes:

1. **Public POSIX surface (`include/posix/aio.h`, `errno.h`, `fcntl.h`,
   `limits.h`, `unistd.h`, `lib/posix/posix_sysconf.c`)**:
   - Define `struct aiocb`, `AIO_ALLDONE`, `AIO_CANCELED`, `AIO_NOTCANCELED`,
     `LIO_NOP`, `LIO_READ`, `LIO_WRITE`, `LIO_NOWAIT`, `LIO_WAIT`, and
     prototypes for `aio_read()`, `aio_write()`, `aio_fsync()`, `aio_error()`,
     `aio_return()`, `aio_cancel()`, `aio_suspend()`, and `lio_listio()`.
   - Add `ECANCELED` (`125`) in `include/posix/errno.h`, `lib/posix/posix_core.h`,
     and `lib/posix/posix_err.c`.
   - Define `O_SYNC` in `include/posix/fcntl.h` for `aio_fsync(O_SYNC, aiocbp)`
     while keeping optional `_POSIX_SYNCHRONIZED_IO = -1` (`OPT-01`) honestly
     unclaimed.
   - Define `_POSIX_AIO_LISTIO_MAX = 2`, `_POSIX_AIO_MAX = 1`,
     `AIO_LISTIO_MAX = 16`, `AIO_MAX = 32`, `AIO_PRIO_DELTA_MAX = 0`,
     `_POSIX_ASYNCHRONOUS_IO = 202405L`, and corresponding `_SC_*` queries in
     `sysconf()`.

2. **Two-layer implementation (`lib/posix/posix_aio_core.{h,c}` +
   `lib/posix/posix_aio.c`)**:
   - `posix_aio_core.{h,c}` implements the pure portable C17 bounded queue
     (`AIO_MAX = 32` slots, `AIO_LISTIO_MAX = 16` LIO batch trackers), FIFO
     dequeue, cancellation transitions (`QUEUED -> CANCELED` returning
     `AIO_CANCELED` with `ECANCELED`, `IN_PROGRESS -> AIO_NOTCANCELED`,
     `DONE/CANCELED -> AIO_ALLDONE`), single-consumption `aio_return()`
     reaping, and `aio_suspend()` completion predicates. This core is verified
     with host ASan/UBSan unit and randomized model tests.
   - `posix_aio.c` runs queued operations asynchronously on a lazy, bounded
     2-worker detached pthread pool (`AIO_WORKERS_MAX = 2`) that parks briefly
     on a condition variable and exits automatically when idle so worker
     threads do not permanently consume `PTHREAD_THREADS_MAX` slots.
   - Regular-file `aio_read`/`aio_write` use `pread`/`pwrite` in bounded
     transfers without modifying the file descriptor offset, except when
     `O_APPEND` is set on the file description (where `aio_write` appends per
     POSIX.1-2024). Non-seekable descriptors (pipes, FIFOs, sockets, TTYs) use
     `read`/`write` (which yield cooperatively through `pt_io_wait_hook`), so
     blocking pipe reads do not starve concurrent AIO writes on the second
     worker.
   - `aio_fsync(O_SYNC, aiocbp)` calls `fsync()` asynchronously; unsupported
     operations fail with `EINVAL`.
   - Completion and cancellation notifications support `SIGEV_NONE`,
     `SIGEV_SIGNAL` (queued via `micros_application_sigqueue` with
     `MICROS_SI_ASYNCIO` and `sigev_value`), and `SIGEV_THREAD` (detached
     callback pthread), always delivered after releasing the AIO mutex.
   - `aio_suspend()` is a pthread cancellation point, wakes promptly on any
     matching completion, returns `EAGAIN` on timeout expiration, and returns
     `EINTR` if a caught signal interrupts the wait.
   - `lio_listio()` supports both `LIO_WAIT` (blocking until all entries finish
     and returning `-1`/`EIO` if any entry failed) and `LIO_NOWAIT` (delivering
     the batch `sigevent` once all submitted entries finish or cancel).
   - Register `micros_posix_aio_atfork_child_hook` so `_Fork()` and `fork()`
     reset AIO queue and worker state in the child process without inheriting
     parent worker threads or requests.

3. **Verification and conformance matrix**:
   - Add host unit and randomized model tests in `tests/host/posix_libc_test.c`.
   - Add pure standard POSIX C17 QEMU probe `tests/qemu/aio_probe.c`
     (`/sbin/aiotest`) and workflow `test-qemu-aio`.
   - Update `docs/conformance/posix-2024-capability-matrix.json` to add
     `POSIX-SI-20`, promote `_POSIX_ASYNCHRONOUS_IO = 202405L` and option group
     `AIO` to `"complete"`, and remove `NYI-01`.

## Consequences

- Closes mandatory Base item `NYI-01` (`_POSIX_ASYNCHRONOUS_IO = 202405L`,
  option group `AIO`) with zero kernel, PM, or VFS ABI changes.
- Only four mandatory Base items remain in the POSIX.1-2024 matrix (`NYI-04`,
  `NYI-06`, `NYI-07`, `NYI-08`).
- Because `_POSIX_PRIORITIZED_IO` (`OPT-01`) remains `-1`, `AIO_PRIO_DELTA_MAX`
  is `0` and `aio_reqprio != 0` is rejected with `EINVAL`.
