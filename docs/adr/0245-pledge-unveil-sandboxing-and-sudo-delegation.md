# ADR-0245: Process Sandboxing (`pledge`, `unveil`, `NO_NEW_PRIVS`) and Delegated Administration (`sudo`, `/etc/sudoers`, `visudo`, `/bin/sandbox`)

- Status: Accepted
- Date: 2026-12-14
- Owners: `micros` maintainers

## Context

Through Stage N7 (ADR-0244), `micros` delivers multi-hart RISC-V64 SMP, ChaCha20
ASLR (`mode 0/1/2`), ELF64 PIE dynamic executables with Full RELRO + W^X,
chroot/sticky-directory isolation, stateful firewalling, TLS 1.3, SSH/SFTP, and
multi-user `/etc/passwd` + `/etc/shadow` authentication (`su`, `login`,
`passwd`).

Two fundamental production security boundaries remain unaddressed:

1. **Ambient process authority (no fine-grained sandboxing)**: Every user
   process retains full ambient authority over all IPC services (`PM`, `VFS`,
   `VM`, `NET`) available to its UID. A compromised parser, network client, or
   untrusted binary can open arbitrary files, bind/connect sockets, spawn
   shells, map executable pages (`PROT_EXEC`), or invoke setuid binaries to
   attempt privilege escalation. There is no irreversible `NO_NEW_PRIVS` flag,
   no operation-class sandboxing (`pledge`), and no symlink/dotdot-proof
   filesystem path restriction (`unveil`).
2. **All-or-nothing administrative privilege (`su root` only)**: Non-root users
   have no way to execute delegated administrative commands using their own
   credentials under a declarative, auditable policy (`/etc/sudoers`). Sharing
   root's password via `su root` violates least-privilege administration.

## Decision

Implement **Stage N8** across `PM`, `VFS`, `VM`, `libmicros_posix`,
`/bin/autils` (`sudo`, `visudo`), and `/bin/dbgutils` (`sandbox`) with **zero
new kernel syscall numbers, zero new kernel privilege bits, and zero new
server IPC cycles**.

### 1. Shared Sandbox ABI (`include/micros/sandbox.h` and `include/posix/sys/sandbox.h`)

- Define an 18-bit `MICROS_PLEDGE_*` operation-class bitmask (`stdio`, `rpath`,
  `wpath`, `cpath`, `dpath`, `tmppath`, `inet`, `unix`, `proc`, `exec`,
  `prot_exec`, `id`, `tty`, `flock`, `fattr`, `vminfo`, `admin`, `error`),
  sandbox state flags (`MICROS_SANDBOX_FLAG_NO_NEW_PRIVS`, `PLEDGE_ACTIVE`,
  `EXEC_PLEDGE_ACTIVE`, `UNVEIL_ACTIVE`, `UNVEIL_LOCKED`,
  `UNVEIL_PERSIST_EXEC`), and `MICROS_UNVEIL_{READ,WRITE,EXEC,CREATE}` masks.
- Expose `<sys/sandbox.h>` (installed into `/usr/include/sys/sandbox.h` and
  exported via `/lib/ld.so`) with:
  - `pledge(const char *promises, const char *execpromises)`
  - `unveil(const char *path, const char *permissions)`
  - `unveil_flags(const char *path, const char *permissions, unsigned int flags)`
  - `prctl(int option, ...)` supporting `PR_SET_NO_NEW_PRIVS` (`38`) and
    `PR_GET_NO_NEW_PRIVS` (`39`), plus `micros_set_no_new_privs()` and
    `micros_get_no_new_privs()`.

### 2. Authoritative `PM -> {VFS, VM}` Acyclic Sandbox Coordination

- Add `MICROS_PM_MESSAGE_SANDBOX` (`0x00010025`) with sub-operations:
  - `GET`: query caller's `(flags, promises, exec_promises)`.
  - `SET_NO_NEW_PRIVS`: irreversibly set `NO_NEW_PRIVS` on caller.
  - `PLEDGE`: parse/validate monotonic subset reduction of `promises` and/or
    `exec_promises`. Any attempt to widen an active `promises` or
    `exec_promises` mask returns `EPERM` (`MICROS_PM_RESULT_ACCESS`).
    Enabling `pledge` on a non-root process automatically latches
    `NO_NEW_PRIVS` to prevent confused-deputy setuid escalation.
  - `KILL_SELF`: internal unblockable `SIGSYS` self-termination path used when
    `VM` rejects a strict `PROT_EXEC` violation (`MICROS_VM_USER_RESULT_SANDBOX`).
- `PM` synchronously propagates sandbox state downward along the existing
  acyclic control edges using `MICROS_VFS_CONTROL_SYNC_SANDBOX` (`20`) and
  `MICROS_VM_CONTROL_SYNC_SANDBOX` (`10`) on every mutation, `fork`, `spawn`,
  and `exec` commit.
- **`NO_NEW_PRIVS` & setuid suppression**: When `NO_NEW_PRIVS` or persistent
  sandbox restrictions (`PLEDGE_ACTIVE`, `EXEC_PLEDGE_ACTIVE`, or
  `UNVEIL_PERSIST_EXEC`) are active, both `VFS` `PREPARE_IMAGE` and `PM`
  `pm_cred_apply_exec_setid()` unconditionally suppress `S_ISUID` and `S_ISGID`
  elevation.
- **Inheritance**:
  - `fork()`: child inherits `flags`, `promises`, `exec_promises`, and the full
    `VFS` `unveil` table.
  - `execve()` / `posix_spawn()`: `NO_NEW_PRIVS` always persists; if
    `EXEC_PLEDGE_ACTIVE` is set, child enters with `promises = exec_promises`
    and retains `exec_promises` across chained `exec`s; if `PLEDGE_ACTIVE` is
    set without `EXEC_PLEDGE_ACTIVE`, child inherits `promises` (never
    silently drops pledge). `VFS` `unveil` entries are cleared on `exec`
    unless `MICROS_SANDBOX_FLAG_UNVEIL_PERSIST_EXEC` is set (used by
    `/bin/sandbox`).
- **Violation enforcement (`SIGSYS` vs `error`)**:
  - When `MICROS_PLEDGE_ERROR` is set, violating requests return `EPERM`
    (for `PM` and `VFS`) or `EACCES` (for `VM` `PROT_EXEC` via
    `MICROS_VM_USER_RESULT_ACCESS`) without side effects.
  - Otherwise (default strict mode):
    - `PM` immediately terminates the offending process with uncatchable,
      unblockable `MICROS_SIGSYS` (`31`).
    - `VFS` refuses the operation with `MICROS_VFS_RESULT_SANDBOX`, sets
      `sandbox.killed = 1` (rejecting all subsequent VFS requests), and signals
      `PM` asynchronously via non-blocking `MICROS_VFS_PM_EVENT_SANDBOX` (`0x40`)
      so `PM` drains the killed endpoint and terminates it with uncatchable
      `MICROS_SIGSYS` (zero IPC cycles).
    - `VM` unconditionally refuses `PROT_EXEC` `mmap`/`mprotect` requests with
      `MICROS_VM_USER_RESULT_SANDBOX`, and `libmicros_posix` triggers `PM`
      `KILL_SELF` (`SIGSYS`).

### 3. Symlink-, `..`-, and `openat`-Proof `unveil(2)` in `VFS`

- Add `MICROS_VFS_MESSAGE_UNVEIL` (`0x00040032`) backed by a compact global
  pool (`128` entries x `64` bytes = `8 KiB`, up to `16` entries per process)
  requiring zero additional vnode references:
  - Existing directories are anchored by `(mount_id, node)`.
  - Regular/non-directory files (existing or not-yet-created) are anchored by
    resolved `(parent_mount_id, parent_node, final_name)` after symlink and
    `..` resolution.
  - Virtual paths (`/dev/*`, `/proc/*`) are anchored by normalized canonical
    virtual prefix.
- Enforcement runs directly inside `lookup_path_walk()` and virtual path
  dispatch:
  - Relative lookups compute initial inherited permissions from the nearest
    unveiled ancestor up to `root`.
  - Each directory traversal updates permissions to more-specific entries;
    `..` traversal and absolute symlinks reset to the new node's nearest
    ancestor, preventing `..`, `openat`, and symlink escapes.
  - Existing entries may only narrow permissions (widening returns `EPERM`).
  - `unveil(NULL, NULL)` irreversibly locks the table (`UNVEIL_LOCKED`).
  - Unmatched paths fail with `ENOENT`; matched paths lacking required
    `r`/`w`/`x`/`c` fail with `EACCES`.
- `/proc/<pid>/status` exposes `NoNewPrivs:` and `Sandbox:` lines for live
  introspection.

### 4. Delegated Privilege Administration (`sudo`, `/etc/sudoers`, `visudo`) and `/bin/sandbox`

- Seed `/etc/sudoers` (mode `0440`, owned by `root:root`) with
  `Defaults secure_path="/sbin:/bin"`, `root ALL=(ALL:ALL) ALL`, and
  `%wheel ALL=(ALL:ALL) ALL`.
- Add `sudo` and `visudo` applets to `/bin/autils` (`04755`, hardlinked as
  `/bin/sudo` and `/bin/visudo`):
  - `sudo` verifies `euid == 0` (cleanly fails under `NO_NEW_PRIVS` or
    `MS_NOSUID`), verifies `/etc/sudoers` is a regular `root`-owned file with
    `(mode & 0027) == 0`, evaluates user/`%group` + host + `(runas_user[:group])`
    + `NOPASSWD:`/`PASSWD:` + command/argument allowlists (last matching rule
    wins), authenticates the **caller's own password** via `$5$` salted
    iterated SHA-256 `crypt()` against `/etc/shadow`, sanitizes the environment
    (stripping all `LD_*`, `IFS`,
    `ENV`, `CDPATH`, `MICROS_CRT0` and resetting `PATH` to `secure_path`), logs
    decisions via `syslog(LOG_AUTH, ...)`, and transitions via
    `setgroups`/`setgid`/`setuid` before `execv`. Supports `-u`, `-g`, `-l`,
    `-v`, `-n`, `-s`, `-i`, `-E`, `-H`, `--`.
  - `visudo` supports `-c [-q] [-f path]` syntax and permission validation
    (dropping privileges to caller's real UID/GID before opening non-default
    `-f` paths) and root-only safe atomic editing.
- Add non-setuid pure-POSIX `/bin/sandbox` hardlinked to `/bin/dbgutils`
  (`0755`, expanding `/bin` from `168` to `171` utilities):
  - `sandbox [-N] [-e] [-p promises] [-u path:perms]... [--] <command> [args...]`
  - Resolves `<command>` via `PATH`, latches `NO_NEW_PRIVS`, configures
    exec-persistent `unveil` entries and locks them, installs `execpromises`
    via `pledge`, and `execv`s the target.

## Consequences

- `micros` gains defense-in-depth process containment (`NO_NEW_PRIVS`,
  `pledge`, `unveil`, `/bin/sandbox`) and auditable least-privilege delegation
  (`sudo`, `/etc/sudoers`, `visudo`) with zero kernel ABI expansion and an
  acyclic `PM -> {VFS, VM}` / `VFS -> VM` IPC graph.
- Dynamically linked PIE binaries invoked under `execpromises` require `rpath`
  and `prot_exec` for `/lib/ld.so` startup (or can call `pledge()` themselves
  in `main()`), matching OpenBSD `pledge(2)` semantics.
