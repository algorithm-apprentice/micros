# ADR-0248: OS Containers -- PID/UTS/Mount Namespaces, Hierarchical Cgroups, and `/bin/unshare` + `/bin/cgctl`

- Status: Accepted
- Date: 2026-12-14
- Owners: `micros` architecture
- Related ADRs: ADR-0147, ADR-0160, ADR-0161, ADR-0162, ADR-0220, ADR-0235, ADR-0239, ADR-0241, ADR-0245, ADR-0247

## Context

After Stage N10 (`ADR-0247`), `micros` runs an 11-service 4-hart SMP microkernel
OS with persistent MFS v2 storage, dual-stack networking + WireGuard VPN, dynamic
VFS mounts (`tmpfs`, `MS_BIND`, security flags), ChaCha20 ASLR + PIE,
`pledge`/`unveil` sandboxing, and elastic virtual memory (`VM -> BLK` swap,
Sv39 Clock reclamation, `mlock`, and deterministic OOM killer).

However, all processes still share one global hostname (`"micros"`), one global
PID space (where every process can see host PIDs in `/bin/ps` and `/proc`), one
global mount table (where a mounted filesystem is visible to every process on
the system), and only per-process `RLIMIT_*` limits (without group-wide process,
memory, or CPU ceilings across a multi-process subtree). Modern production
operating systems provide **OS-level containers** built on two orthogonal
primitives: **namespaces** (isolation of what processes can see and name) and
**cgroups** (accounting and hard resource caps across a process group).

## Decision

Implement Stage N11 OS containers cleanly across `PM`, `VFS`, `VM`, POSIX libc,
and `/bin/tutils` while preserving strict IPC acyclicity (`App -> PM`,
`PM -> VFS`, `PM -> VM`; zero `VFS -> PM`, `VM -> PM`, or `VM -> VFS` calls).

### 1. Bounded Namespaces (UTS, PID, Mount)

- **Capacities**:
  - `MICROS_UTS_NS_CAPACITY = 8` (namespace `0` = host root UTS namespace,
    default hostname `"micros"`).
  - `MICROS_PID_NS_CAPACITY = 8` (namespace `0` = host root PID namespace).
  - `MICROS_MNT_NS_CAPACITY = 8` (namespace `0` = host root mount namespace;
    `MICROS_VFS_MOUNT_CAPACITY` lifted from `8` to `16`).
- **Namespace Flags** (matching Linux ABI constants in `<sched.h>`):
  - `CLONE_NEWNS  = 0x00020000`
  - `CLONE_NEWUTS = 0x04000000`
  - `CLONE_NEWPID = 0x20000000`
- **UTS Namespace (`CLONE_NEWUTS`)**:
  - Owned authoritatively by `PM` (synced one-way to `VFS` via
    `MICROS_VFS_CONTROL_SYNC_CONTAINER`).
  - `uname(2).nodename`, `gethostname(2)`, and `/proc/sys/kernel/hostname`
    return the caller's UTS namespace hostname.
  - `sethostname(2)` (`euid == 0`, `MICROS_PLEDGE_ADMIN`, length `1..63`
    printable ASCII) mutates only the caller's UTS namespace.
- **PID Namespace (`CLONE_NEWPID`)**:
  - Owned authoritatively by `PM`.
  - `unshare(CLONE_NEWPID)` (`euid == 0`, `MICROS_PLEDGE_ADMIN`) allocates an
    empty PID namespace slot (`1..7`) and sets `pending_pid_ns` on the caller;
    the caller keeps its existing PID in its current namespace.
  - The first `fork()`/`spawn()` child enters `pending_pid_ns` as **PID 1
    (container init)** (`ns_pid = 1`, `ppid = 0` inside the namespace).
    Subsequent descendants inherit `pid_ns` and receive sequential `ns_pid`
    values (`2, 3, ...`) while retaining globally unique `PM` PIDs.
  - Visibility & isolation:
    - Host root (`pid_ns == 0`) sees all processes by global PID and can signal
      or inspect container processes.
    - Processes in `pid_ns != 0` see only processes in their own `pid_ns`
      addressed by `ns_pid` across `getpid`, `getppid`, `kill`, `sigqueue`,
      `waitpid`, `setpgid`/`getpgid`/`getsid`, `ptrace`, `PROCESS_LIST`
      (`/bin/ps`), and `/proc/<pid>/*`. Attempts to signal/inspect host or
      sibling-container PIDs return `ESRCH` / `ENOENT`.
  - **Container init semantics**:
    - Orphans inside a non-root `pid_ns` reparent to that namespace's PID 1.
    - When PID 1 of a non-root `pid_ns` exits or is terminated, `PM` marks the
      namespace `dead` (rejecting further forks with `ENOMEM`) and delivers
      uncatchable `SIGKILL` to every remaining process in that namespace.
- **Mount Namespace (`CLONE_NEWNS`)**:
  - Owned by `VFS` and coordinated via `PM -> VFS`
    (`MICROS_VFS_CONTROL_SYNC_CONTAINER`).
  - Each `struct micros_vfs_mount` carries an 8-bit `ns_mask` (keeping
    `sizeof(struct micros_vfs_mount) == 128`).
  - `unshare(CLONE_NEWNS)` (`euid == 0`, `!chrooted`, `MICROS_PLEDGE_ADMIN`)
    allocates a free `mnt_ns` (`1..7`) and copies visibility bits from the
    caller's current namespace onto all active mounts in `O(16)`.
  - Mounts created inside `mnt_ns` set only `ns_mask = (1u << mnt_ns)` and are
    invisible to the host and sibling containers in path lookup and
    `/proc/mounts`.
  - `umount` clears only the caller's namespace bit; the mount slot and tmpfs
    backing are released only when `ns_mask == 0`. Non-root mount namespaces
    cannot `MS_REMOUNT` a mount still shared with another namespace (`EPERM`).
  - When the last process in a non-root `mnt_ns` exits, `VFS` clears its bit
    from all mounts and automatically frees any private mounts and vnodes with
    zero resource leaks.

### 2. Resource-Bounded Cgroups

- Up to `MICROS_CGROUP_CAPACITY = 8` cgroups (`0` = root `"/"`, unlimited;
  `1..7` = named container cgroups).
- Owned authoritatively by `PM`, synced one-way to `VM`
  (`MICROS_VM_CONTROL_SYNC_CGROUP = 11`) and `VFS`
  (`MICROS_VFS_CONTROL_SYNC_CONTAINER = 21`).
- Mutation operations (`create`, `delete`, `set_limit`, `attach`) require
  `euid == 0`, host `pid_ns == 0`, and `MICROS_PLEDGE_ADMIN`.
- Enforced cross-service controllers:
  1. **`pids.max`** (`PM`): rejects `fork()`/`spawn()` with `EAGAIN` once
     `pids_current >= pids_max`, incrementing `pids_events`.
  2. **`memory.max`** (`VM`): tracks exact per-cgroup dynamic pages
     (`cgroup_pages_used[8]` = sum of mapped + hidden + swapped pages across all
     member processes, checked by `micros_vm_region_store_validate`). When a
     demand fault would exceed `cgroup_pages_max[c]`, `VM` increments
     `cgroup_oom_kills[c]` and `stat_oom_kills` and delivers
     `MICROS_FAULT_CAUSE_OOM` -> `SIGKILL` (exit `137`) without harming host
     memory.
  3. **`cpu.weight`** (`PM`): configurable scheduling weight `1..10000`
     (default `100`), mapped onto process nice/priority bias on attach and
     fork, alongside cumulative `cpu.usage_ns` accounting aggregated on process
     exit/query.

### 3. Public POSIX / Unix Surface, `/proc` Introspection, and Utilities

- Extend `<sched.h>` with `CLONE_NEWNS`, `CLONE_NEWUTS`, `CLONE_NEWPID`,
  `unshare(int flags)`, and `setns(int ns_id, int nstype)`.
- Extend `<unistd.h>` with `sethostname(const char *name, size_t len)`.
- Add public header `include/posix/sys/cgroup.h` (`cgroup_create`,
  `cgroup_delete`, `cgroup_set_limit`, `cgroup_attach`, `cgroup_stat`).
- Export all new functions from `/lib/crt0.elf` for self-hosted `c17` binaries.
- Add `/proc/sys/kernel/hostname`, `/proc/self/ns`, `/proc/self/cgroup`,
  `/proc/cgroups`, and PID-namespace-aware `/proc/<pid>/*` resolution in `VFS`.
- Add pure-POSIX `/bin/hostname`, `/bin/unshare`, and `/bin/cgctl` to
  `/bin/tutils` (`user/posix_tool_utils/tu_container.c`, expanding `/bin` from
  `175` to `178` utilities).

## Consequences

- `micros` supports real isolated OS containers (private PID 1, private
  hostname, private mount views, and hard per-cgroup `pids.max`, `memory.max`
  OOM isolation, and `cpu.weight` accounting) without adding kernel policy or
  introducing IPC cycles.
- All container resources (namespaces, private mounts, tmpfs instances, cgroup
  counters, and member processes) clean up deterministically on container exit,
  preserving exact post-init baseline resource equality.
- Host ASan/UBSan tests (`container-test`, `vfs-mfs`, `vm-swap`,
  `posix-tool-utils`) and two-boot 4-hart QEMU E2E (`test-qemu-os-full`) verify
  every namespace, cgroup controller, permission boundary, and cleanup path.
