# ADR-0176: POSIX Semaphores and Message Queues

- Status: Accepted
- Date: 2026-12-08
- Refines: ADR-0160, ADR-0163, ADR-0164, ADR-0175

## Context

`SOM-15` in the staged-omission manifest tracks mandatory POSIX.1-2024
semaphores (`<semaphore.h>`: `sem_init`, `sem_destroy`, `sem_open`,
`sem_close`, `sem_unlink`, `sem_wait`, `sem_trywait`, `sem_timedwait`,
`sem_clockwait`, `sem_post`, `sem_getvalue`) and message queues (`<mqueue.h>`:
`mq_open`, `mq_close`, `mq_unlink`, `mq_getattr`, `mq_setattr`, `mq_send`,
`mq_timedsend`, `mq_receive`, `mq_timedreceive`, `mq_notify`).

ADR-0175 (`SOM-14`) delivered kernel writable shared frames
(`MICROS_FRAME_OWNER_VM_SHARED_RW`), VFS-authenticated `MAP_SHARED` file
mappings, and sparse VFS backing files with unlinked-open lifetime and exact
teardown, while RISC-V64 (`rv64imac`) provides hardware atomic instructions
(`A` extension). Building `SOM-15` cleanly over `MAP_SHARED` memory, RISC-V
atomics, POSIX signals, and POSIX clocks avoids adding any new kernel syscalls
or bloating the MFS VFS (`80`-page) and VM (`200`-page) resident budgets while
remaining directly compatible with future POSIX threads (`SOM-08`).

## Decision

### 1. Portable atomic core (`lib/posix/posix_ipc_core.{h,c}`)

- Implement the semaphore and message-queue shared-memory state machines and
  strict POSIX IPC name validation (`/<single-component>`, `<= 50` characters,
  rejecting missing leading `/`, embedded `/`, `/.`, `/..`) in a portable C17
  module tested directly on host under ASan/UBSan.
- Add `EMSGSIZE` (`90`) and `ETIMEDOUT` (`110`) to `include/posix/errno.h`,
  `lib/posix/posix_core.h`, and `lib/posix/posix_err.c`, and add
  `SEM_VALUE_MAX` (`32767`), `SEM_NSEMS_MAX` (`8`), `MQ_PRIO_MAX` (`32`), and
  `MQ_OPEN_MAX` (`8`) to `include/posix/limits.h`. Named semaphores, open
  message queues, and file-backed `MAP_SHARED` mappings share the per-process
  8-pin VFS map-pin budget (`MICROS_VFS_MAP_PIN_CAPACITY = 8`, ADR-0175).

### 2. POSIX semaphores (`include/posix/semaphore.h`, `lib/posix/posix_sem.c`)

- Unnamed semaphores (`sem_init`, `sem_destroy`) store their atomic counter,
  waiter count, magic tag, and `pshared` flag directly in caller-supplied
  `sem_t` storage (process-local or in `MAP_SHARED` memory when `pshared != 0`).
  `sem_destroy()` fails with `EBUSY` if `waiters != 0`.
- Named semaphores (`sem_open`, `sem_close`, `sem_unlink`) map `"/<name>"` to
  sparse VFS file `"/.sem_<name>"` (`4096` bytes via `ftruncate` + `MAP_SHARED`,
  opened with `O_CLOEXEC | O_NOFOLLOW` and closed immediately after `mmap`).
  - A per-process table keyed by `st_ino` guarantees POSIX idempotency:
    repeated `sem_open()` calls on the same un-unlinked name return the exact
    same `sem_t *` pointer with refcounted `sem_close()` teardown.
  - `sem_unlink()` removes the VFS directory entry immediately while existing
    open handles remain usable until closed, `exec()`ed, or exited; subsequent
    `sem_open(O_CREAT | O_EXCL)` creates a distinct inode.
- `sem_trywait()`, `sem_post()` (enforcing `EOVERFLOW` at `SEM_VALUE_MAX`), and
  `sem_getvalue()` use lock-free `__atomic_*` operations (`sem_post()` is
  async-signal-safe).
- `sem_wait()`, `sem_timedwait()` (`CLOCK_REALTIME`), and `sem_clockwait()`
  (`CLOCK_REALTIME` or `CLOCK_MONOTONIC`) attempt the lock-free fast path first
  (not failing on invalid `abstime` when immediately lockable per POSIX.1-2024),
  then wait with `waiters` tracking, bounded `clock_nanosleep(CLOCK_MONOTONIC)`
  slices, `micros_posix_signal_epoch` `EINTR` handling, and `ETIMEDOUT`.

### 3. POSIX message queues (`include/posix/mqueue.h`, `lib/posix/posix_mq.c`)

- Named message queues (`mq_open`, `mq_close`, `mq_unlink`) map `"/<name>"` to
  sparse VFS file `"/.mq_<name>"` sized dynamically to `1..4` 4 KiB pages
  (`4096..16384` bytes; default `mq_maxmsg = 10`, `mq_msgsize = 256` fits in a
  single 4 KiB page) via `MAP_SHARED`.
- Under a short atomic spinlock inside the shared header (never held across
  blocking waits), slots store `(in_use, prio, len, seq, payload[])`:
  - `mq_receive()` / `mq_timedreceive()` dequeue the highest-priority message,
    breaking ties by lowest monotonic `seq` (strict priority-descending FIFO).
  - `mq_send()` / `mq_timedsend()` enforce `O_WRONLY`/`O_RDWR` access
    (`EBADF`), `prio < MQ_PRIO_MAX` (`EINVAL`), `msg_len <= mq_msgsize`
    (`EMSGSIZE`), `O_NONBLOCK` (`EAGAIN`), and `CLOCK_REALTIME` `ETIMEDOUT` /
    `EINTR` when full.
  - `mq_receive()` / `mq_timedreceive()` enforce `O_RDONLY`/`O_RDWR` access
    (`EBADF`), `msg_len >= mq_msgsize` (`EMSGSIZE`), `O_NONBLOCK` (`EAGAIN`),
    and `CLOCK_REALTIME` `ETIMEDOUT` / `EINTR` when empty.
- `mq_getattr()` and `mq_setattr()` expose and update only per-descriptor
  `O_NONBLOCK` (`mq_flags`).
- `mq_notify()` supports `SIGEV_NONE` and `SIGEV_SIGNAL`:
  - Rejects duplicate registration with `EBUSY` (reclaiming stale registrations
    if the previous registrant PID no longer exists via `kill(pid, 0) == ESRCH`).
  - Fires and atomically clears registration when `mq_send()` transitions the
    queue from empty (`curmsgs == 0`) to non-empty (`curmsgs == 1`) with zero
    blocked receivers (`recv_waiters == 0`), delivering the registered signal
    via `kill(pid, signo)`.
  - `mq_close()` clears registration only when both `notify_pid == getpid()`
    and `notify_owner_token` match (preserving POSIX non-inheritance across
    `fork()`).

## Verification

- Native ASan/UBSan tests in `posix-libc` (`tests/host/posix_libc_test.c`)
  verify `sem_*` and `mq_*` atomic state machines, `strerror` for `EMSGSIZE`
  and `ETIMEDOUT`, error boundaries (`EBUSY`, `EOVERFLOW`, `EMSGSIZE`,
  `EINVAL`, `ENAMETOOLONG`, `EAGAIN`), notification suppression when receivers
  wait, owner vs non-owner deregistration, stale-registrant PID reclaim, and a
  1,000-step replayable randomized priority-queue model against a reference
  oracle.
- Real RISC-V64 QEMU `test-qemu-posix-libc` verifies unnamed `pshared`
  semaphores in `MAP_SHARED` memory across `fork()`, named `sem_open` /
  `sem_close` / `sem_unlink` (idempotency, `O_CREAT|O_EXCL`, unlink-while-open,
  cross-process `fork`+`exec` post/wait, `sem_timedwait` `CLOCK_REALTIME` and
  `sem_clockwait` `CLOCK_MONOTONIC` `ETIMEDOUT`), and `mq_*`
  (priority-descending FIFO across `fork`+`exec`, `O_NONBLOCK`,
  `mq_getattr`/`mq_setattr`, `EMSGSIZE`, `mq_timedreceive` `ETIMEDOUT`,
  `mq_notify(SIGEV_SIGNAL)` delivery + `EBUSY` + auto-clear re-registration +
  `NULL` deregistration, `mq_unlink` lifetime, and `resources=baseline`).
