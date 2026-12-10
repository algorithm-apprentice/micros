# ADR-0202: POSIX.1-2024 Service and Runtime Issue 8 Base Interfaces

- Status: Accepted
- Date: 2026-12-10
- Supersedes: None
- Related: ADR-0081, ADR-0148, ADR-0164, ADR-0165, ADR-0174, ADR-0182, ADR-0188, ADR-0189, ADR-0201

## Context

Under ADR-0081 and ADR-0201, `NYI-14` tracks the final service- and
runtime-level unconditional mandatory IEEE Std 1003.1-2024 Issue 8 Base
System Interfaces that require coordinated VFS, PM, dynamic linker, and libc
extensions:

1. Open file description (OFD) record locks (`F_OFD_GETLK`, `F_OFD_SETLK`,
   `F_OFD_SETLKW`) in VFS and `<fcntl.h>`.
2. Close-on-fork propagation for `AF_UNIX` `SCM_RIGHTS` (`MSG_CMSG_CLOFORK`)
   in VFS sockets and `<sys/socket.h>`.
3. Variable-length directory reading (`posix_getdents()`, `struct posix_dent`,
   `reclen_t`, `DT_BLK`, `DT_SOCK`) in VFS and `<dirent.h>`.
4. Descriptor-based image replacement (`fexecve()`) across PM, VFS, and
   `<unistd.h>`.
5. Generalized child-state waiting (`waitid()`, `idtype_t`, `P_ALL`, `P_PID`,
   `P_PGID`, `WEXITED`, `WSTOPPED`, `WNOWAIT`, `CLD_*`) in PM and
   `<sys/wait.h>` / `<signal.h>`.
6. Real/effective/saved credential inspection and mutation (`getresuid()`,
   `getresgid()`, `setresuid()`, `setresgid()`) over PM's existing credential
   protocol.
7. Loaded-object and dynamic-symbol reverse lookup (`dladdr()`, `Dl_info_t`)
   in the POSIX dynamic loader (`lib/posix/posix_dlfcn*.c`).
8. Terminal initialization open flag (`O_TTY_INIT`) and restart-free close
   (`posix_close()`, `POSIX_CLOSE_RESTART`).

## Decision

1. **VFS Open File Description Locks (`F_OFD_*`)**:
   - Extend `enum micros_vfs_flock_command` with
     `MICROS_VFS_FLOCK_OFD_GETLK = 4`, `MICROS_VFS_FLOCK_OFD_SETLK = 5`, and
     `MICROS_VFS_FLOCK_OFD_SETLKW = 6`.
   - Reuse 1 reserved byte in `struct micros_vfs_flock_entry` (`is_ofd`) and
     3 reserved bytes in `struct micros_vfs_lock_waiter` (`open_file`,
     `is_ofd`) with zero growth in struct size (`24` and `48` bytes).
   - Process locks (`is_ofd == 0`) are owned by `process_slot + 1` and released
     on any `close()` / `dup2()` of a descriptor for `(process, vnode)`.
     OFD locks (`is_ofd == 1`) are owned by `open_file_slot + 1`, conflict with
     every other open file description (including another `open()` in the same
     process) and with every process lock, are shared across `dup*()` /
     `fork()` / `SCM_RIGHTS`, and are released only when the open file
     description's `reference_count` drops to zero in
     `vfs_release_open_file_reference()`.
   - In `fcntl()`, `F_OFD_*` requires `fl->l_pid == 0` on input (`EINVAL`
     otherwise). Any `F_GETLK` or `F_OFD_GETLK` conflict caused by an OFD lock
     reports `l_pid = (pid_t)-1` (encoded as `uid = UINT32_MAX, gid = UINT32_MAX`).
   - `F_OFD_SETLKW` does not raise spurious `EDEADLK` errors, and `F_SETLKW`
     deadlock detection traverses only process-owned lock edges.

2. **VFS `SCM_RIGHTS` `MSG_CMSG_CLOFORK`**:
   - Add `MICROS_VFS_MSG_CMSG_CLOFORK = 0x0800` to `MICROS_VFS_MSG_RECV_MASK`
     and `MSG_CMSG_CLOFORK = 0x0800` to `<sys/socket.h>`.
   - Record `clofork` alongside `cloexec` in `struct socket_recv_plan` and
     apply `MICROS_VFS_FD_CLOFORK` independently of `MICROS_VFS_FD_CLOEXEC`
     when installing received descriptors.

3. **VFS `posix_getdents()` (`MICROS_VFS_GETDENTS_POSIX`)**:
   - Define `reclen_t` (`uint16_t`) in `<sys/types.h>`, `DT_BLK` / `DT_SOCK`
     and `struct posix_dent` (`d_ino`, `d_reclen`, `d_type`, `d_name[]`) in
     `<dirent.h>`, and `MICROS_VFS_GETDENTS_POSIX = 0x1` in `include/micros/vfs.h`.
   - Keep existing `MICROS_VFS_MESSAGE_GETDENTS` (`flags == 0`) and
     `MICROS_MFS_MESSAGE_GETDENTS` (`flags == 0`) wire formats completely
     unchanged. When `flags == MICROS_VFS_GETDENTS_POSIX`, VFS queries MFS with
     `MICROS_MFS_GETDENTS_FLAG_EXT = 0x1` (72-byte `struct micros_mfs_dirent_ext`
     carrying each entry's live 32-bit inode generation so `d_ino == st_ino`
     holds even after inode slot reuse and vnode eviction), packs 8-byte-aligned
     `struct posix_dent` records (max `72` bytes each) directly into
     `client_page` with exact `d_ino` and `d_type`, and replies with
     `mode == MICROS_VFS_GETDENTS_POSIX`.
   - To preserve exact directory cursor position on both RAMFS and MFS without
     dropping entries, VFS requests `min(max_batch, count / 72)` backend
     entries when `count >= 72`, or `1` entry when `count < 72`, advancing
     `open_file->position` only when the returned entry fits and returning
     `MICROS_VFS_RESULT_RANGE` (`EINVAL`) without advancing otherwise.

4. **PM + VFS `fexecve()`**:
   - Add `MICROS_PM_EXEC_FLAG_FD = 0x1` on `MICROS_PM_MESSAGE_EXEC` carrying
     `uint32_t exec_fd` in `payload[16..19]`, and
     `MICROS_VFS_PREPARE_IMAGE_BY_FD = UINT64_C(0x8000000000000000)` on
     `MICROS_VFS_CONTROL_PREPARE_IMAGE` `payload[40..47]`.
   - VFS resolves `exec_fd` in the calling process, requires a regular file
     opened with `O_EXEC` or read access (`EBADF` on write-only/invalid fd;
     `EACCES` on non-regular or non-executable file), reads from offset `0`
     without mutating `open_file->position`, and increments
     `vnode->local_reference_count` directly without taking an extra backend
     reference. `FD_CLOEXEC` descriptors (including `exec_fd` itself) are
     closed in Phase 6 (`MICROS_VFS_CONTROL_EXEC_COMMIT`) after VM image load
     succeeds.

5. **PM `waitid()` (`WEXITED`, `WSTOPPED`, `WNOWAIT`, `CLD_*`, `si_uid`)**:
   - Add `MICROS_PM_WAIT_NOEXITED = 0x20`, `MICROS_PM_WAIT_NOWAIT = 0x40`,
     and `MICROS_PM_WAIT_WAITID = 0x80` to `include/micros/pm.h`.
   - `MICROS_PM_WAIT_NOEXITED` excludes zombie/exited children from matching.
   - `MICROS_PM_WAIT_NOWAIT` leaves matched zombies unreaped and preserves
     unreported stop/continue flags on both immediate and blocked wait paths
     without violating `pm_validation` `reap_pending` invariants.
   - When `MICROS_PM_WAIT_WAITID` is set on a successful non-empty wait reply,
     PM appends `child->ruid` in `payload[32..35]` and a traced-stop indicator
     in `payload[36..39]`, leaving all existing `wait()`/`waitpid()`/`wait4()`
     reply bytes unchanged.

6. **Remaining `NYI-14` Libc Interfaces**:
   - Expose `getresuid()`, `getresgid()`, `setresuid()`, and `setresgid()` in
     `<unistd.h>` over PM's existing `GETCRED` and `SET_RESUID`/`SET_RESGID`
     protocol.
   - Implement `dladdr()` and `Dl_info_t` in `<dlfcn.h>` and
     `lib/posix/posix_dlfcn*.c` with portable `micros_dl_lookup_addr()` symbol
     matching across loaded ELF shared objects and main-image exports without
     mutating `dlerror()` state.
   - Define `O_TTY_INIT = 0x400000` in `<fcntl.h>` (accepted by `open()` /
     `openat()`, not returned by `F_GETFL`, rejected by `mkostemp()`) and
     `POSIX_CLOSE_RESTART = 0` plus `posix_close()` in `<unistd.h>`.

## Consequences

- Closes `NYI-14` with bounded fixed-size VFS and PM state and full backward
  compatibility for all existing VFS/PM tests and static ELF page budgets.
- Leaves only `NYI-15` (wide stdio) and `NYI-16` (`<libintl.h>`, message
  utilities, and remaining Base helpers) before full ADR-0081 POSIX.1-2024
  Base conformance.
