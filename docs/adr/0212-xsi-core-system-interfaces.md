# ADR-0212: XSI Core System Interfaces (SysV IPC, ftw, syslog, utmpx)

- Status: Accepted
- Date: 2026-12-11
- Deciders: `micros` maintainers
- Supersedes: None
- Superseded by: None

## Context

With [ADR-0203](0203-posix-2024-libintl-message-utilities-and-complete-conformance.md)
and [ADR-0211](0211-posix-2024-optional-system-option-groups.md), `micros`
provides complete mandatory IEEE Std 1003.1-2024 Base conformance plus 32
claimed optional system option groups (`CPT`, `TCT`, `SIO`, `ML`, `MLR`, `SPN`,
and all 26 earlier groups).

In real-world POSIX and Unix software, seven X/Open System Interfaces (XSI)
headers appear frequently across daemons, build tools, databases, and system
utilities:

1. System V IPC: `<sys/ipc.h>`, `<sys/shm.h>`, `<sys/sem.h>`, `<sys/msg.h>`.
2. File tree traversal: `<ftw.h>` (`ftw()`, `nftw()`).
3. System logging: `<syslog.h>` (`openlog()`, `syslog()`, `closelog()`,
   `setlogmask()`).
4. User accounting database: `<utmpx.h>` (`getutxent()`, `getutxid()`,
   `getutxline()`, `pututxline()`, `setutxent()`, `endutxent()`).

Implementing these seven headers natively over `micros`'s existing VFS,
`MAP_SHARED`, and kernel `MICROS_FUTEX_SHARED` primitives delivers the core XSI
runtime surface with zero kernel ABI expansion while keeping `_XOPEN_UNIX`
honestly unclaimed until all remaining niche XSI interfaces (`<ndbm.h>`,
`<fmtmsg.h>`, `<search.h>`, `crypt()`) are also present.

## Decision

### 1. System V IPC (`<sys/ipc.h>`, `<sys/shm.h>`, `<sys/sem.h>`, `<sys/msg.h>`)

- Add `typedef int32_t key_t;` to `<sys/types.h>` (re-exported by
  `<sys/ipc.h>`).
- Implement portable state machines in `lib/posix/posix_sysv_core.{h,c}` and
  cross-process runtime bindings in `lib/posix/posix_sysv.c`:
  - **Shared registry (`/.sysv_reg`)**: an 8 KiB `MAP_SHARED` VFS file guarded
    by an atomic spinlock with `sched_yield` backoff, storing bounded generation-
    tagged descriptor tables for 16 shared-memory segments, 16 semaphore sets
    (up to 16 semaphores each), and 16 message queues.
  - **`ftok(path, id)`**: derives a deterministic non-zero, non-`-1` `key_t`
    from `stat(path)` (`st_dev`, `st_ino`) and `id & 0xff`.
  - **Shared Memory (`shmget`, `shmat`, `shmdt`, `shmctl`)**:
    - Backed by per-segment VFS files (`/.sysv_shm_<id>`) mapped `MAP_SHARED`
      via `mmap()`.
    - Enforces `IPC_CREAT`, `IPC_EXCL`, `IPC_PRIVATE`, `IPC_STAT`, `IPC_SET`,
      `IPC_RMID`, `SHM_RDONLY`, `SHM_RND`, and `ipc_perm` access checks.
    - Supports deferred unlink on `IPC_RMID` when `shm_nattch > 0` (unlinking
      when the last `shmdt()` or process exit drops `shm_nattch` to `0`).
    - On `fork()`/`_Fork()`, increments `shm_nattch` for inherited attachments;
      on `exit()`/`_Exit()`, decrements `shm_nattch` via
      `micros_posix_sysv_exit_hook`.
  - **Semaphore Sets (`semget`, `semop`, `semctl`)**:
    - Performs all `nsops` operations in a single `semop()` call atomically
      (supporting `+n`, `-n`, `0`-wait, `IPC_NOWAIT`, `SEM_UNDO`, `ERANGE`
      checks against `SEMVMX = 32767`).
    - Blocks cross-process and multi-hart waiters on `&set->wait_seq` via
      kernel `MICROS_FUTEX_SHARED`, waking on `semop()`, `SETVAL`, `SETALL`,
      and `IPC_RMID` (`EIDRM`), and returning `EINTR` on unmasked signal
      delivery.
    - Tracks per-process `SEM_UNDO` adjustments (cleared in forked children per
      XSI, applied and waiters woken on process exit).
    - Supports `IPC_STAT`, `IPC_SET`, `IPC_RMID`, `GETVAL`, `SETVAL`, `GETPID`,
      `GETNCNT`, `GETZCNT`, `GETALL`, and `SETALL`.
  - **Message Queues (`msgget`, `msgsnd`, `msgrcv`, `msgctl`)**:
    - Backed by per-queue 8 KiB `MAP_SHARED` ring files (`/.sysv_msg_<id>`).
    - Supports `msgtyp == 0` (FIFO), `msgtyp > 0` (exact type), `msgtyp < 0`
      (lowest `mtype <= -msgtyp`), `MSG_NOERROR` truncation (else `E2BIG`),
      `IPC_NOWAIT` (`EAGAIN` / `ENOMSG`), `IPC_STAT`, `IPC_SET`, and `IPC_RMID`
      (`EIDRM` wakeup via `MICROS_FUTEX_SHARED`).

### 2. File Tree Walk (`<ftw.h>`)

- Implement `ftw()` and `nftw()` in `lib/posix/posix_ftw.c` with all standard
  types (`FTW_F`, `FTW_D`, `FTW_DNR`, `FTW_DP`, `FTW_NS`, `FTW_SL`, `FTW_SLN`)
  and flags (`FTW_PHYS`, `FTW_MOUNT`, `FTW_DEPTH`, `FTW_CHDIR`).
- Maintain heap-allocated path and `(st_dev, st_ino)` ancestor stacks for cycle
  detection and bounded descriptor usage under `fd_limit`, preserving small
  RISC-V64 user stack frames.

### 3. System Logging (`<syslog.h>`)

- Implement `openlog()`, `syslog()`, `closelog()`, and `setlogmask()` in
  `lib/posix/posix_syslog.c` supporting standard facilities, severities,
  `LOG_MASK`/`LOG_UPTO`, `LOG_PID`/`LOG_NDELAY`/`LOG_ODELAY`/`LOG_PERROR`/
  `LOG_CONS`, and `%m` (`strerror(saved_errno)`) expansion, appending to
  `MICROS_SYSLOG_PATH` or `/tmp/syslog` (matching `/bin/butils` `logger`).

### 4. User Accounting Database (`<utmpx.h>`)

- Implement `setutxent()`, `endutxent()`, `getutxent()`, `getutxid()`,
  `getutxline()`, and `pututxline()` in `lib/posix/posix_utmpx.c` over
  `fcntl(F_SETLKW)`-locked fixed-size binary `struct utmpx` records stored at
  `MICROS_UTMPX_PATH` or `/tmp/utmpx`.

## Consequences

- `micros` expands from 68 to 75 public POSIX/XSI headers and from 26 to 27
  verified System Interfaces rows (`POSIX-SI-26`), verified by host ASan/UBSan
  unit tests (`posix-xsi`), `posix-conformance-workload`, and RISC-V64 QEMU
  (`test-qemu-posix-conformance`).
- Zero kernel syscalls or server ABI changes are required: cross-process SysV
  IPC runs cleanly over VFS, `MAP_SHARED`, and kernel `MICROS_FUTEX_SHARED`.
- `_XOPEN_UNIX` remains honestly unclaimed (`xopen_unix_claimed: false`) while
  narrowing `XSI-01` to the remaining minor XSI headers (`<ndbm.h>`,
  `<fmtmsg.h>`, `<search.h>`, `crypt()`).
