# ADR-0161: Process Groups, Sessions, Controlling Terminal, and Job Control

- Status: Accepted
- Date: 2026-12-07

## Context

Milestone 9 Slices 1 through 6 delivered dynamic VM and page faults
([ADR-0155](0155-dynamic-vm-regions-and-user-page-faults.md)), VFS shared
descriptors and pipes ([ADR-0156](0156-vfs-posix-descriptors-and-pipes.md)),
transactional `exec` ([ADR-0157](0157-transactional-exec-image-replacement.md)),
copy-on-write `fork` ([ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md)),
VFS namespace mutations and named FIFOs
([ADR-0159](0159-vfs-namespace-mutations-and-named-fifos.md)), and POSIX signals
([ADR-0160](0160-posix-signals-and-asynchronous-delivery.md)).

To satisfy `SOM-07` in
[the staged-omission manifest](../research/posix-staged-omission-manifest.md),
`micros` now needs POSIX.1-2024 process groups, sessions, controlling terminal
foreground process groups, process-group signaling and waiting, orphaned
process group handling, background terminal read/write job control (`SIGTTIN`
and `SIGTTOU`), and hardware terminal signal generation (`Ctrl-C` -> `SIGINT`,
`Ctrl-\` -> `SIGQUIT`, `Ctrl-Z` -> `SIGTSTP`).

In the `micros` microkernel architecture, PM owns process lifecycle,
parent/child trees, and signal policy; VFS owns per-process file descriptors
and console routing; and TTY owns the NS16550A UART driver and canonical line
discipline. To preserve deadlock freedom across the service graph, PM may call
VFS synchronously, while VFS never makes synchronous IPC calls to PM and
communicates asynchronous terminal/job events to PM strictly via non-blocking
notifications.

## Decision

### 1. PM Process Group, Session, and Controlling Terminal Model (`include/micros/pm.h`, `servers/pm/`)

- Extend each live `struct micros_pm_process_record` with:
  - `pgid` (process group ID, positive integer);
  - `sid` (session ID, positive integer);
  - `has_execd` (`bool`, set on successful `exec`, cleared on `spawn`/`fork`);
  - `has_ctty` (`bool`, true when the process's session controls `/dev/console`).
- Extend `struct micros_pm_table` with controlling-terminal state for the
  single system console (`/dev/console`):
  - `ctty_sid` (session ID currently controlling `/dev/console`, initially `1`);
  - `ctty_fg_pgid` (foreground process group ID on `/dev/console`, initially `1`).
- PID 1 (`init`) initializes with `pid = 1`, `pgid = 1`, `sid = 1`,
  `has_ctty = true`, `has_execd = false`. Both `spawn` and `fork` inherit the
  parent's `pgid`, `sid`, and `has_ctty` while initializing `has_execd = false`.
  `exec` preserves `pgid`, `sid`, and `has_ctty` and sets `has_execd = true`.
- Add six fixed-payload PM application messages (no grants required) and result
  code `MICROS_PM_RESULT_NOT_TTY = -17`:
  - `MICROS_PM_MESSAGE_SETPGID` (`0x0001000d`): `pid` (`0` = caller), `pgid`
    (`0` = target PID). Enforces POSIX rules: target must be caller or a child
    of caller in the same session, child must not have called `exec`
    (`MICROS_PM_RESULT_ACCESS`), target must not be a session leader
    (`MICROS_PM_RESULT_STATE`), and if `new_pgid != target->pid` a process in
    the same session with `pgid == new_pgid` must already exist
    (`MICROS_PM_RESULT_STATE`).
  - `MICROS_PM_MESSAGE_GETPGID` (`0x0001000e`): returns target's `pgid` in the
    reply `pid` field (`0` = caller, `NOT_FOUND` if missing).
  - `MICROS_PM_MESSAGE_SETSID` (`0x0001000f`): fails with `STATE` if any
    existing (`RUNNING`, `EXITING`, or `ZOMBIE`) process has `pgid == caller->pid`;
    otherwise sets `sid = pgid = caller->pid`, `has_ctty = false`, and returns
    `sid`.
  - `MICROS_PM_MESSAGE_GETSID` (`0x00010010`): returns target's `sid` in the
    reply `pid` field (`0` = caller, `NOT_FOUND` if missing).
  - `MICROS_PM_MESSAGE_TCGETPGRP` (`0x00010011`): validates `fd` via VFS
    `MICROS_VFS_CONTROL_CHECK_TTY`, checks `caller->has_ctty && caller->sid ==
    ctty_sid`, and returns `ctty_fg_pgid` (`DESCRIPTOR` for closed `fd`,
    `NOT_TTY` for non-terminal `fd` or no controlling terminal).
  - `MICROS_PM_MESSAGE_TCSETPGRP` (`0x00010012`): validates `fd` via VFS
    `MICROS_VFS_CONTROL_CHECK_TTY`, checks controlling terminal membership and
    that `pgid` is an existing process group in `caller->sid`. If caller is a
    background process (`caller->pgid != ctty_fg_pgid`) and `MICROS_SIGTTOU` is
    neither ignored nor blocked by caller, returns `MICROS_PM_RESULT_IO` if
    caller's process group is orphaned, or replies `MICROS_PM_RESULT_INTERRUPTED`
    and delivers `MICROS_SIGTTOU` to caller's process group. Otherwise updates
    `ctty_fg_pgid` and synchronizes it to VFS.
- Extend `MICROS_PM_MESSAGE_WAIT` and `MICROS_PM_MESSAGE_KILL` in a backwards-compatible
  way:
  - `MICROS_PM_WAIT_PGID` (`0x00000008`) on `WAIT`: when set, `selector == 0`
    matches any child with `child->pgid == caller->pgid` (POSIX `waitpid(0, ...)`)
    and `selector > 0` matches any child with `child->pgid == selector`
    (POSIX `waitpid(-pgid, ...)`). When clear, existing `selector == 0` (any
    child) and `selector > 0` (exact PID) semantics remain unchanged.
  - Target scope field `[16..19]` on `KILL`:
    - `MICROS_PM_KILL_TARGET_PID = 0` (existing default: `0` = self, `> 0` = exact PID);
    - `MICROS_PM_KILL_TARGET_PGID = 1` (`0` = caller's `pgid`, `> 0` = specified `pgid`,
      delivering to every member in that process group and returning `NOT_FOUND`
      if no member exists);
    - `MICROS_PM_KILL_TARGET_ALL = 2` (`target_pid == 0`, delivering to all
      running processes except PID 1).
- **Orphaned process groups and session-leader exit (POSIX.1-2024)**:
  - A process group `G` in session `S` is orphaned if no running member of `G`
    has a parent in session `S` belonging to a different process group.
  - Whenever a process exits, calls `setpgid`, or calls `setsid`, if any
    affected process group becomes newly orphaned and contains at least one
    stopped process, PM delivers `MICROS_SIGHUP` followed by `MICROS_SIGCONT`
    to every running member of that process group.
  - When the controlling session leader (`has_ctty && pid == ctty_sid`) exits,
    PM detaches `/dev/console` from the session (`ctty_sid = 0`, `ctty_fg_pgid = 0`,
    clears `has_ctty` on all members of that session, synchronizes to VFS) and
    delivers `MICROS_SIGHUP` to every running member of the former foreground
    process group.

### 2. TTY Signal Characters (`include/micros/tty.h`, `servers/tty/`)

- Add three non-blocking TTY-to-VFS notification bits:
  - `MICROS_TTY_EVENT_SIGINT` (`0x4`) for `Ctrl-C` (`0x03`);
  - `MICROS_TTY_EVENT_SIGQUIT` (`0x8`) for `Ctrl-\` (`0x1c`);
  - `MICROS_TTY_EVENT_SIGTSTP` (`0x10`) for `Ctrl-Z` (`0x1a`).
- In canonical input (`micros_tty_receive_byte`), receiving `0x03`, `0x1c`, or
  `0x1a` discards the current partial input line, echoes `^C\n`, `^\`+`\n`, or
  `^Z\n`, and reports `signal_event` so `tty_service` notifies VFS immediately
  without waiting for a pending read request.

### 3. VFS Job-Control Coordination and Non-Blocking `VFS -> PM` Notification (`kernel/boot/`, `include/micros/vfs.h`, `servers/vfs/`)

- Permit optional `MICROS_PRIVILEGE_OPERATION_NOTIFY` targeting
  `MICROS_PRIVILEGE_PROFILE_PM` on `MICROS_PRIVILEGE_PROFILE_VFS` in
  `kernel/boot/bootstrap_manifest_profiles.c`, enabled in the production
  init/shell manifest (`kernel/boot/init_shell_bootstrap.c`). No synchronous
  `VFS -> PM` call edge is added, preserving deadlock freedom.
- Define non-blocking VFS-to-PM notification bits in `include/micros/vfs.h`:
  - `MICROS_VFS_PM_EVENT_SIGINT` (`0x1`);
  - `MICROS_VFS_PM_EVENT_SIGQUIT` (`0x2`);
  - `MICROS_VFS_PM_EVENT_SIGTSTP` (`0x4`);
  - `MICROS_VFS_PM_EVENT_BG_TTIN` (`0x8`).
- Extend `MICROS_VFS_CONTROL_INTERRUPT_PROCESS` (`10`) with
  `MICROS_VFS_INTERRUPT_ALL` (`0`) vs `MICROS_VFS_INTERRUPT_CONSOLE_ONLY` (`1`)
  so stopping a non-caller process cancels pending console I/O and releases
  VFS's singleton pending slot without waking pipe waiters.
- Add three PM-only `MICROS_VFS_MESSAGE_PM_CONTROL` commands:
  - `MICROS_VFS_CONTROL_CHECK_TTY` (`11`): checks whether `fd` on
    `child_endpoint` is an open console descriptor (`OK`, `DESCRIPTOR`, or
    `STATE` for non-TTY).
  - `MICROS_VFS_CONTROL_SYNC_JOB_STATE` (`12`): updates VFS's mirror of
    `(ctty_sid, ctty_fg_pgid)` and optionally a process's `(pgid, sid, has_ctty)`.
  - `MICROS_VFS_CONTROL_POP_BG_TTIN` (`13`): lets PM drain parked background
    console readers (`MICROS_VFS_BG_TTIN_PEEK`, `MICROS_VFS_BG_TTIN_REPLY_IO`,
    `MICROS_VFS_BG_TTIN_REPLY_EINTR`).
- When a background process (`has_ctty && ctty_sid != 0 && sid == ctty_sid &&
  pgid != ctty_fg_pgid`) calls console `read()`, VFS records the parked
  background read on that process slot (never occupying the foreground TTY
  pending slot) and notifies PM with `MICROS_VFS_PM_EVENT_BG_TTIN`. PM drains
  the request and either completes it with `MICROS_VFS_RESULT_IO` (if `SIGTTIN`
  is ignored/blocked or the process group is orphaned) or completes it with
  `MICROS_VFS_RESULT_INTERRUPTED` and delivers `MICROS_SIGTTIN` to the
  background process group.

### 4. Application Client API and Verification

- Add application client wrappers in `include/micros/application_client.h` and
  `lib/application/client_pm.c` for `setpgid`, `getpgid`, `setsid`, `getsid`,
  `tcgetpgrp`, `tcsetpgrp`, `kill_group`, `kill_all`, and `wait_pgid`.
- Verify through:
  1. Host ASan/UBSan unit and model tests across TTY (`tty-core`,
     `tty-service-core`, `tty-model`), VFS (`vfs-core`, `vfs-service-core`,
     `vfs-model`), PM (`pm-lifecycle`, `pm-coordinator`, `pm-service-requests`,
     `elf-spawn-model`), bootstrap manifest validation, and `application-client`.
  2. Real RISC-V64 QEMU end-to-end gate `test-qemu-job-control` exercising
     `setpgid`/`getpgid`/`setsid`/`getsid`, `EACCES` after `exec`,
     `tcgetpgrp`/`tcsetpgrp` (`ENOTTY`, `EBADF`, background `SIGTTOU`),
     process-group `kill` and `wait`, orphaned process group `SIGHUP`/`SIGCONT`,
     background console `read()` `SIGTTIN` and orphaned `EIO`, real UART
     hardware `Ctrl-C` -> `SIGINT` and `Ctrl-Z` -> `SIGTSTP` delivered strictly
     to the foreground process group, and exact `resources=baseline`
     restoration.

## Consequences

- `SOM-07` core kernel/PM/VFS/TTY job-control mechanisms are complete without
  adding any kernel policy or synchronous cross-service IPC cycles.
- Interactive shell job-control syntax (`&`, `fg`, `bg`, `jobs`) and
  configurable `termios` (`ISIG`, `TOSTOP`, `VMIN`/`VTIME`, PTYs) build directly
  on these interfaces in `SOM-13`, `SOM-17`, and `SOM-18`.
- PM and VFS remain strictly within their standalone resident page budgets.
