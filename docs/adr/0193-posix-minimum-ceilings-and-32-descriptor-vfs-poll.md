# ADR-0193: POSIX.1-2024 Minimum Constant Ceilings and 32-Descriptor VFS Poll

- Status: Accepted
- Date: 2026-12-09
- Related: [ADR-0081](0081-complete-posix-compatible-system-goal.md), [ADR-0174](0174-posix-clofork-and-poll-select.md), [ADR-0176](0176-posix-semaphores-and-message-queues.md), [ADR-0177](0177-posix-threads-and-synchronization.md), [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md)

## Context

Under [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md),
matrix item `NYI-08` tracks bounded educational table capacities that remained
below IEEE Std 1003.1-2024 `_POSIX_*` minimum ceilings:

- `OPEN_MAX = 16` (`< _POSIX_OPEN_MAX = 20`)
- `_SC_CHILD_MAX = 16` (`< _POSIX_CHILD_MAX = 25`)
- `SEM_NSEMS_MAX = 8` (`< _POSIX_SEM_NSEMS_MAX = 256`)
- `PTHREAD_KEYS_MAX = 32` (`< _POSIX_THREAD_KEYS_MAX = 128`)
- `PTHREAD_THREADS_MAX = 16` (`< _POSIX_THREAD_THREADS_MAX = 64`)
- `HOST_NAME_MAX = 64` (`< _POSIX_HOST_NAME_MAX = 255`)

In addition, [ADR-0174](0174-posix-clofork-and-poll-select.md) packed VFS
`MICROS_VFS_MESSAGE_POLL` descriptor bitmasks as 16-bit integers (`0..15`),
which must widen to 32-bit bitmasks when per-process descriptor capacity
increases to 32.

## Decision

1. **Raise per-process descriptor capacity from 16 to 32**:
   - Set `MICROS_SPAWN_DESCRIPTOR_CAPACITY = 32` (`include/micros/spawn.h`),
     `MICROS_VFS_DESCRIPTOR_CAPACITY = 32` (`servers/vfs/vfs_core.h`,
     `MICROS_VFS_OPEN_FILE_CAPACITY = 64 * 32 = 2048`), `OPEN_MAX = 32`
     (`include/posix/limits.h`), and `FOPEN_MAX = 32` (`include/posix/stdio.h`).
   - Keep `MICROS_SPAWN_REQUEST_HEADER_SIZE = 256` and
     `MICROS_VFS_RESIDENT_PAGE_LIMIT = 128` unchanged (VFS image remains below
     the 128-page budget).

2. **Widen `MICROS_VFS_MESSAGE_POLL` to 32-bit descriptor masks**:
   - Request payload (`48` bytes): `payload[0..3]` version, `payload[4..7]`
     flags, `payload[8..11]` `want_in` (`uint32_t`, `command`),
     `payload[12..15]` `want_out` (`uint32_t`, `argument`), `payload[16..19]`
     `check_valid` (`uint32_t`, `count`), `payload[20..47]` zero.
   - Reply payload (`MICROS_VFS_MESSAGE_RESULT`): `position` (`uint64_t`) packs
     `got_in | ((uint64_t)got_out << 32)`, `transferred_count` (`uint64_t`)
     packs `got_hup | ((uint64_t)got_err << 32)`, `mode` (`uint32_t`) carries
     `got_nval`, and `descriptor = uid = gid = 0`.
   - `struct micros_vfs_poll_waiter` stores three `uint32_t` masks while
     preserving its 48-byte static size assertion.
   - Update `micros_application_poll()`, `lib/posix/posix_poll.c`, and
     `lib/posix/posix_pthread.c` (`pt_io_wait_hook`) to use 32-bit descriptor
     masks across `0..31`.

3. **Raise remaining POSIX minimum ceilings and per-thread/PM limits**:
   - `_SC_CHILD_MAX = 48` (`>= _POSIX_CHILD_MAX = 25`, backed by
     `MICROS_PROCESS_CAPACITY = 64` minus bootstrap services).
   - PM `RLIMIT_NOFILE` default and ceiling raised from `16` to
     `MICROS_SPAWN_DESCRIPTOR_CAPACITY` (`32`, matching `OPEN_MAX` and
     `_SC_OPEN_MAX`).
   - `SEM_NSEMS_MAX = 256` (`>= _POSIX_SEM_NSEMS_MAX = 256`, heap-allocated in
     `lib/posix/posix_sem.c`): removes the 8-entry `EMFILE` table cap and backs
     `>= 256` simultaneous unnamed (`sem_init`) semaphores; distinct file-backed
     named `sem_open` instances remain bounded by `MICROS_VFS_MAP_PIN_CAPACITY
     = 8` / VM shared-object limits (`ENOMEM`).
   - `PTHREAD_KEYS_MAX = 128` (`MICROS_PTHREAD_KEYS_MAX = 128`,
     `>= _POSIX_THREAD_KEYS_MAX = 128`) and `PTHREAD_THREADS_MAX = 64`
     (`>= _POSIX_THREAD_THREADS_MAX = 64`). Allocate per-thread TLS value arrays
     (`struct micros_pthread_tls_values *tls`) lazily on first non-NULL
     `pthread_setspecific()` so 64 TCB slots occupy only 4 pages until TLS is
     used; widen per-thread `<fenv.h>` (`MICROS_FENV_SLOTS`) and `<dlfcn.h>`
     error tables (`MICROS_DL_MAX_ERR_SLOTS`, lazily allocated) to
     `PTHREAD_THREADS_MAX` (64) so threads in slots `16..63` stay isolated.
   - `HOST_NAME_MAX = 255` (`== _POSIX_HOST_NAME_MAX`), `TIMER_MAX = 32`,
     `DELAYTIMER_MAX = 32`, `TTY_NAME_MAX = 64`.
   - Export all corresponding `_POSIX_*` minimum macros in
     `include/posix/limits.h` and `_SC_*` queries in `include/posix/unistd.h`
     and `lib/posix/posix_sysconf.c`.

4. **Verification**:
   - Update host VFS, spawn, PM, and POSIX libc tests (including polling live
     descriptors at bit 31 `fd == 31` across `POLLIN`/`POLLOUT`/`POLLHUP`/
     `POLLERR`/`POLLNVAL`/blocking wake, opening `>= 24` simultaneous FDs,
     creating all 128 TLS keys with `EAGAIN` on the 129th, and verifying
     `RLIMIT_NOFILE = 32`).
   - Extend `tests/qemu/posix_conformance_workload.c` (dual-target host and
     RISC-V64 QEMU) to verify all raised POSIX.1-2024 minimum constants,
     `getrlimit(RLIMIT_NOFILE)`, `24` open FDs + `poll()` on `fd >= 20`, `128`
     TLS keys, `256` unnamed semaphores, and `18` concurrent threads with
     `<fenv.h>` rounding isolation across slots `>= 16`.
   - Remove `NYI-08` from `docs/conformance/posix-2024-capability-matrix.json`.

## Consequences

- Closes mandatory Base item `NYI-08` cleanly; every `<limits.h>`, `sysconf()`,
  and `RLIMIT_NOFILE` ceiling meets or exceeds IEEE Std 1003.1-2024 minimums
  (with named `sem_open` explicitly bounded by `MICROS_VFS_MAP_PIN_CAPACITY`).
- Only three mandatory Base items remain (`NYI-04`, `NYI-06`, `NYI-07`).
