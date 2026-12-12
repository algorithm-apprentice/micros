# ADR-0235: VFS `chroot(2)` Containment, Kernel-Enforced Sticky-Directory Protections, and `/bin/chroot`

- Status: Accepted
- Date: 2026-12-12

## Context

Through [ADR-0222](0222-multi-user-authentication-and-account-admin-utilities.md) and [ADR-0234](0234-system-operations-syslogd-crond-and-crontab.md), `micros` operates as a multi-user POSIX operating system with sticky world-writable directories (`1777` `/tmp`, `/var/tmp`, and `/var/spool/cron/crontabs`) and per-process `root_vnode` tracking inside `VFS` (`servers/vfs/`). However, two fundamental filesystem security boundaries were still missing:

1. Processes had no `chroot(2)` interface or `/bin/chroot` utility to confine a process tree to a subtree root, and host virtual device paths (`/dev/*`, `/proc/*`, `/dev/console`, `/dev/tty`, `/dev/pts/*`) were matched globally rather than scoped to the unjailed mount root.
2. `VFS` did not enforce kernel-level sticky-directory and hardlink protections (`protected_hardlinks`, `protected_symlinks`, `protected_regular`, and `protected_fifos`), leaving classic Unix hardlink-pinning, `/tmp` symlink-following, and `O_CREAT` file/FIFO squatting attacks reliant solely on userland defensive checks.

## Decision

1. **Per-process `chroot(2)` IPC and VFS containment (`MICROS_VFS_MESSAGE_CHROOT = 0x0004002f`)**:
   - Add `MICROS_VFS_MESSAGE_CHROOT` to `include/micros/vfs.h`, `lib/vfs/vfs_protocol.h`, `servers/vfs/`, `lib/application/client_vfs.c`, `include/posix/unistd.h`, and `lib/posix/posix_unistd.c` (`int chroot(const char *path)`).
   - Restrict `MICROS_VFS_MESSAGE_CHROOT` strictly to `euid == 0` (returning `EPERM` for non-root before resolving paths) with `flags == 0` and `dirfd == 0` (no `AT_DIRFD`), resolve `path` relative to the caller's existing `root_vnode` and `working_directory_vnode`, enforce subtree ancestor containment on both RAMFS and persistent MFS (`mfs_start_within_root` rejecting outside `cwd`, leaked `dirfd`, or rename-out paths with `ERANGE`), require a real directory with `X_OK` search permission, swap `process->root_vnode` with proper vnode reference accounting (inheriting across `fork`/`exec`/`posix_spawn`, releasing on exit, and resetting back to mount root on `MICROS_VFS_CONTROL_QUIESCE` for clean MFS unmount).
   - Scope synthetic host virtual mounts and device nodes (`/dev/*`, `/proc/*`, `/dev/console`, `/dev/tty`, `/dev/ptmx`, `/dev/pts/*`) to unjailed processes (`state->vnodes[process->root_vnode - 1].mount_root`), preventing chrooted processes from escaping to host `/proc` or host `/dev` devices while keeping inherited open descriptors functional.

2. **VFS-enforced sticky-directory and hardlink protections (`servers/vfs/vfs_namespace.c`)**:
   - **`protected_hardlinks`** (in `vfs_namespace_handle_link`): non-root callers may only create a hardlink if `euid == target.uid`, OR the target is a regular file with neither `S_ISUID` nor `S_ISGID` set and the caller holds both `R_OK` and `W_OK` permissions on the target; otherwise return `EPERM`.
   - **`protected_symlinks`** (in `lookup_path_walk` whenever following a symlink): inside a sticky world-writable directory (`(dir.mode & (S_ISVTX | 0002)) == (S_ISVTX | 0002)`), following a symlink is permitted only when `link.uid == caller_uid` or `link.uid == dir.uid`; otherwise return `EACCES`. Non-following operations (`lstat`, `readlink`, `unlink`, `rename`, `open(O_NOFOLLOW)`) remain permitted so administrators can inspect and remove untrusted symlinks.
   - **`protected_regular` & `protected_fifos`** (in `vfs_namespace_handle_open` / `validate_open_target`): when `O_CREAT` without `O_EXCL` resolves an existing regular file or FIFO inside a sticky world-writable directory, deny with `EACCES` if `target.uid != dir.uid && target.uid != process->euid`.

3. **Pure-POSIX `/bin/chroot` utility (`user/posix_tool_utils/tu_chroot.c`)**:
   - Add `/bin/chroot` to `/bin/tutils` (expanding `/bin` from 149 to 150 entries) supporting `chroot [--userspec=USER[:GROUP]] [-a authdir] NEWROOT [COMMAND [ARG...]]`.
   - Resolves `--userspec` user/group IDs and supplementary groups (clamped to `sysconf(_SC_NGROUPS_MAX)`) from `<authdir>/{passwd,group}` before calling `chroot(NEWROOT)`, immediately executes `chdir("/")`, drops privileges via `setgroups`/`setgid`/`setuid` with post-drop verification, and invokes `COMMAND` (default `$SHELL -i` or `/bin/sh -i`, with `/bin/sh` updated in `user/posix_sh/psh_main.c` to accept `-i`) using standard exit codes (`125` chroot failure, `126` exec failure, `127` command not found).

## Consequences

- **Positive**:
  - Enforces filesystem isolation and sticky-directory attack prevention centrally in the `VFS` authority boundary rather than relying on every userland program.
  - Provides real POSIX/Unix `chroot(2)` jails and `/bin/chroot` with privilege drop across both RAMFS and persistent MFS v2.
- **Negative**:
  - `open(O_CREAT)` without `O_EXCL` for root performs component-by-component lookup so parent sticky-directory ownership is verified accurately.
- **Verification**:
  - `vfs-core`, `vfs-service-core`, and `vfs-mfs` host ASan/UBSan suites testing `MICROS_VFS_MESSAGE_CHROOT` wire protocol, privilege checks, `AT_DIRFD` rejection, `..` clamping, symlink containment, MFS ancestor/rename-out/leaked-`dirfd` rejection, nested chroots, `/dev` & `/proc` isolation, `fork`/`exec` inheritance, exit & `QUIESCE` ref cleanup, plus `protected_hardlinks` (RO, SUID, SGID, FIFO, symlink), `protected_symlinks` (final & intermediate), `protected_regular` (including `openat`), and `protected_fifos`.
  - `posix-tool-utils` host ASan/UBSan suite testing `/bin/chroot` CLI parsing, `--userspec` named/numeric/malformed/supplementary-group clamping, privilege-drop failures (`125`), error exit codes (`125`/`126`/`127`), and call ordering.
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying live `protected_hardlinks`, `protected_symlinks`, `protected_regular`, live `/bin/chroot` jails (including `--userspec=alice:dev` UID/GID verification via `/bin/id`, default `chroot NEWROOT` running `/bin/sh -i`, escape refusal, `/proc` & `/dev` isolation, non-root `EPERM`), and `ls /bin | wc -l == 150`.
