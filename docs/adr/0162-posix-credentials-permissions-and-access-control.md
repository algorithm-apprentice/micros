# ADR-0162: POSIX Credentials, Permissions, and Access Control

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 9 (POSIX System Semantics, Slice 8, `SOM-11`)
- Related:
  [ADR-0152](0152-persistent-minix-filesystem-and-durable-recovery.md),
  [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md),
  [ADR-0157](0157-transactional-exec-image-replacement.md),
  [ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md),
  [ADR-0159](0159-vfs-namespace-mutations-and-named-fifos.md),
  [ADR-0160](0160-posix-signals-and-asynchronous-delivery.md),
  [ADR-0161](0161-process-groups-sessions-and-job-control.md)

## Context

After [ADR-0161](0161-process-groups-sessions-and-job-control.md), `micros`
supports dynamic VM faults, POSIX descriptors, pipes and named FIFOs,
transactional `exec`, copy-on-write `fork`, namespace mutations, asynchronous
signals, and process groups/sessions/job control, but all processes still run
with a fixed implicit root identity and VFS does not enforce POSIX discretionary
access control (`SOM-11`).

To deliver real POSIX user/group identity and permission enforcement cleanly
within the microkernel architecture:

1. PM must remain the authoritative owner of process credentials (`ruid`,
   `euid`, `suid`, `rgid`, `egid`, `sgid`, and supplementary groups) and
   enforce cross-process signaling authorization (`kill`).
2. VFS must mirror effective/real process credentials, own per-process `umask`,
   enforce POSIX discretionary access control on path traversal, file/directory
   operations, sticky-bit directory deletion, and executable checks, and expose
   `umask`, `chmod`/`fchmod`, `chown`/`fchown`, `access`, and `uid`/`gid` in
   `stat`/`fstat`.
3. Both RAMFS and MFS must persist and report per-node `(uid, gid)` and full
   12-bit POSIX mode bits (`07777`, including `ISUID`, `ISGID`, and `ISVTX`).
4. Service IPC directionality must remain strictly acyclic: PM pushes credential
   changes synchronously to VFS (`PM -> CALL -> VFS`) with zero new kernel
   operations or privilege-profile edges.

## Decision

### 1. Shared Credential & Mode Definitions

- User and group identifiers are `uint32_t`, with:
  - `MICROS_CRED_UID_ROOT = 0`, `MICROS_CRED_GID_ROOT = 0`;
  - `MICROS_CRED_NO_CHANGE = UINT32_MAX` (sentinel for unchanged arguments in
    `setreuid`/`setresuid`/`setregid`/`setresgid`/`chown`/`fchown`);
  - `MICROS_CRED_GROUPS_MAX = 8` (satisfies `_POSIX_NGROUPS_MAX == 8`).
- Extend RAMFS permission bits (`MICROS_RAMFS_MODE_PERMISSIONS`) from `0x01ff`
  to `0x0fff` (matching `MICROS_MFS_MODE_PERMISSIONS`), adding
  `MICROS_RAMFS_MODE_ISUID` / `MICROS_VFS_MODE_ISUID` (`0x0800`, `04000`),
  `MICROS_RAMFS_MODE_ISGID` / `MICROS_VFS_MODE_ISGID` (`0x0400`, `02000`), and
  `MICROS_RAMFS_MODE_ISVTX` / `MICROS_VFS_MODE_ISVTX` (`0x0200`, `01000`).
- Define `access()` flags in `include/micros/vfs.h`: `MICROS_VFS_F_OK` (`0`),
  `MICROS_VFS_X_OK` (`1`), `MICROS_VFS_W_OK` (`2`), `MICROS_VFS_R_OK` (`4`),
  and `MICROS_VFS_ACCESS_EACCESS` (`0x10`, effective-ID check for
  `faccessat(AT_EACCESS)`).

### 2. PM Credential State, Protocol, Set-ID Exec, and Signal Authorization

- Each `struct micros_pm_process_record` stores:
  - `ruid`, `euid`, `suid`, `rgid`, `egid`, `sgid` (`uint32_t`);
  - `ngroups` (`uint8_t`, `0..MICROS_CRED_GROUPS_MAX`) and
    `groups[MICROS_CRED_GROUPS_MAX]` (`uint32_t`).
- PID 1 (`init`) starts with all IDs `0` and `ngroups = 0`. `fork` and `spawn`
  inherit exact credentials from the parent.
- Add four PM messages (all scalar, zero grants, fitting in 48-byte IPC
  payloads):
  - `MICROS_PM_MESSAGE_GETCRED` (`0x00010013`): returns `ruid`, `euid`, `suid`,
    `rgid`, `egid`, `sgid`, and `ngroups` in a single `MICROS_PM_MESSAGE_RESULT`.
  - `MICROS_PM_MESSAGE_SETUID` (`0x00010014`): supports `SET_UID` (`setuid`),
    `SET_EUID` (`seteuid`), `SET_REUID` (`setreuid`), and `SET_RESUID`
    (`setresuid`) with POSIX.1-2024 privilege and saved-ID rules.
  - `MICROS_PM_MESSAGE_SETGID` (`0x00010015`): symmetric `SET_GID`, `SET_EGID`,
    `SET_REGID`, and `SET_RESGID` rules.
  - `MICROS_PM_MESSAGE_GROUPS` (`0x00010016`): `GET` returns `ngroups` and
    `groups[0..7]` in `payload[12..47]`; `SET` requires `euid == 0` (else
    `MICROS_PM_RESULT_ACCESS`) and updates `ngroups` and `groups[0..count-1]`.
- Every credential change synchronizes PM -> VFS via
  `MICROS_VFS_CONTROL_SYNC_CRED` (`14`, sub-actions `MICROS_VFS_SYNC_CRED_IDS`
  and `MICROS_VFS_SYNC_CRED_GROUPS`).
- Set-UID / Set-GID execution:
  - During `MICROS_VFS_CONTROL_PREPARE_IMAGE`, VFS checks execute permission
    (`X_OK`) for non-trusted callers.
  - During `MICROS_VFS_CONTROL_EXEC_COMMIT` and `MICROS_VFS_CONTROL_COMMIT_HIDDEN`,
    when the executable vnode has `ISUID` or `ISGID` set (and the spawn is not
    `trusted_init`), VFS returns the active set-ID mask (`output[0]`) and
    `(exec_uid | exec_gid << 32)` (`output[1]`).
  - PM updates `euid`/`suid` and `egid`/`sgid` accordingly (and always sets
    `suid = euid; sgid = egid;` on `exec`), synchronizing updated effective IDs
    to VFS via `SYNC_CRED`.
- Cross-process `kill` authorization (`PID`, `PGID`, `ALL`):
  - Permitted if `caller->euid == 0`, or `caller->ruid`/`caller->euid` matches
    `target->ruid`/`target->suid`, or `signo == MICROS_SIGCONT && caller->sid == target->sid`.
  - Single-PID unauthorized returns `MICROS_PM_RESULT_ACCESS`. Group/all `kill`
    signals all permitted targets and returns `OK` if at least one matched
    target was permitted, `MICROS_PM_RESULT_ACCESS` if targets matched but none
    were permitted, or `MICROS_PM_RESULT_NOT_FOUND` if no targets matched.

### 3. RAMFS and MFS Metadata Extensions

- RAMFS nodes store `uid` and `gid` (`uint32_t`, defaulting to `0` for seed
  entries). `CREATE`/`MKDIR`/`MKFIFO` accept `(uid, gid)` in previously zero
  payload bytes `[36..43]`. `MOUNT`/`LOOKUP`/`CREATE`/`SETATTR` return
  `(uid | gid << 32)` in `position` (`payload[32..39]`, which remains `0` for
  root-owned nodes), while `MKDIR`/`MKFIFO` retain all-zero result payloads.
- Add `MICROS_RAMFS_MESSAGE_SETATTR` (`0x0003000f`) supporting
  `MICROS_RAMFS_SETATTR_MODE`, `UID`, and `GID` updates.
- MFS `reply_with_node` reports `(inode->uid | inode->gid << 32)` in
  `reply.value[1]` (`payload[32..39]`), matching RAMFS; `vfs_mfs.c` forwards
  `(uid, gid)` on `CREATE`/`MKDIR`/`MKFIFO` and routes `SETATTR` to the
  existing `MICROS_MFS_MESSAGE_SETATTR`.

### 4. VFS Permission Enforcement, `umask`, `chmod`/`chown`, and `access`

- Each `struct micros_vfs_process_record` mirrors `(ruid, euid, rgid, egid,
  ngroups, groups[8])` and owns `umask` (initialized to `0022`, masked to
  `0777`, inherited across `fork`/`spawn`/`exec`). Each `struct micros_vfs_vnode`
  caches `(uid, gid)` alongside `(mode, size)`.
- Compile `micros_vfs_service` with `-Os` (matching `micros_pm_service`) so
  both RAMFS-root and MFS-root VFS service images remain well within the
  80-page resident budget (`MICROS_VFS_RESIDENT_PAGE_LIMIT`).
- Add six VFS application messages:
  - `MICROS_VFS_MESSAGE_UMASK` (`0x0004001c`);
  - `MICROS_VFS_MESSAGE_CHMOD` (`0x0004001d`) and `MICROS_VFS_MESSAGE_FCHMOD`
    (`0x0004001e`);
  - `MICROS_VFS_MESSAGE_CHOWN` (`0x0004001f`) and `MICROS_VFS_MESSAGE_FCHOWN`
    (`0x00040020`);
  - `MICROS_VFS_MESSAGE_ACCESS` (`0x00040021`).
- Extend `STAT`/`FSTAT` replies (`MICROS_VFS_MESSAGE_RESULT`) to report
  `uid` in `payload[40..43]` and `gid` in `payload[44..47]` (zero for root-owned
  objects).
- Enforce POSIX discretionary access control on:
  - path component directory traversal (`X_OK`) and `chdir` (`X_OK`);
  - `open` (`R_OK`/`W_OK`, creation `W_OK|X_OK` on parent, `(mode & ~umask) & 0777`,
    and parent `ISGID` group inheritance);
  - `mkdir` and `mkfifo` (`W_OK|X_OK` on parent, `umask`, and parent `ISGID`
    propagation to subdirectories);
  - `unlink`, `rmdir`, and `rename` (`W_OK|X_OK` on parent(s), plus sticky-bit
    `ISVTX` restricted deletion check `euid == 0 || euid == parent->uid || euid == target->uid`);
  - `link` (`W_OK|X_OK` on target parent), `truncate` (`W_OK` on target), and
    `PREPARE_IMAGE` (`X_OK` on executable);
  - `chmod`/`fchmod` (`euid == 0 || euid == node->uid`, clearing `ISGID` for
    non-root non-member groups);
  - `chown`/`fchown` (root may change owner/group; non-root owner may only
    change group to `egid` or a supplementary group; clears `ISUID`/`ISGID`
    when owner/group changes on regular files or by non-root);
  - `access` (real IDs by default, effective IDs when `MICROS_VFS_ACCESS_EACCESS`
    is set; root bypasses `R`/`W` and requires at least one `0111` bit for `X`
    on non-directories).

### 5. Application Client & Verification

- Add typed application client wrappers in `include/micros/application_client.h`,
  `lib/application/client_pm.c`, and `lib/application/client_vfs.c`.
- Verify via ASan/UBSan host unit/model tests (RAMFS, MFS, VFS, PM,
  application client) and real RISC-V64 QEMU gate `test-qemu-credentials`
  proving UID/GID/group transitions, `umask`, `chmod`/`fchmod`, `chown`/`fchown`,
  `access` real vs effective IDs, directory traversal/write/sticky-bit/ISGID
  enforcement, real setuid/setgid `exec`, cross-process `kill` authorization,
  and exact `resources=baseline` restoration.

## Consequences

- Closes the core PM/VFS/RAMFS/MFS credential and discretionary access control
  portion of `SOM-11`. Public `<unistd.h>`/`<sys/stat.h>`/`<pwd.h>`/`<grp.h>`
  wrappers and user/group database parsing remain with `SOM-17` and `SOM-20`.
- Preserves the acyclic microkernel service call graph and all existing
  endpoint, grant, and resident-page invariants.
