# ADR-0169: Pseudo-Terminal Controlling Sessions

- Status: Accepted
- Date: 2026-12-08
- Refines: [ADR-0161](0161-process-groups-sessions-and-job-control.md),
  [ADR-0168](0168-posix-termios-noncanonical-modes-and-ptys.md)
- Milestone: Milestone 9 (`SOM-13`)

## Context

VFS owns PTY descriptors and pair lifetimes. PM owns session and process-group
identity. A controlling terminal must follow the session across fork and exec,
without allowing a descriptor number, a reused pair slot, or a terminal path
to stand in for a live session. PM can call VFS; VFS cannot call PM.

In the pinned MINIX baseline, `minix/servers/vfs/cdev.c` (`cdev_map`,
`cdev_open`) selects `/dev/tty` through the caller's controlling device and
gates acquisition by session ownership. `minix/drivers/tty/pty/tty.c`
(`TIOCSCTTY`, `sigchar`) keeps a tty's signal target; `pty.c`
(`pty_master_close`) generates hangup. `minix/servers/vfs/misc.c` (`free_proc`,
`pm_setsid`) clears terminal references on session-leader exit or `setsid`.

## Decision

- A session leader obtains a live, readable PTY slave explicitly with
  `ioctl(slave, TIOCSCTTY, 0)`. Opening a terminal never attaches it, regardless
  of `O_NOCTTY`. An existing controlling terminal in the caller's session,
  another session's binding, and attempting to attach as a non-leader are
  rejected. A write-only descriptor cannot acquire a readable session alias.
  The initial foreground group is the leader's group. The console
  keeps its existing boot-time session assignment.
- The libc attach request goes to PM with a descriptor, not an endpoint,
  process-group ID, or PTY index. PM resolves its exact caller and authorizes
  leadership. `MICROS_VFS_CONTROL_PTY_JOB` selects the live slave through that
  caller's descriptor and publishes the binding once. PM validates group
  membership and existing background `SIGTTOU` rules for `tcsetpgrp`; its VFS
  update rechecks the exact descriptor and session. VFS keeps the pair's
  session and group as part of the device, a required adaptation of the MINIX
  `fp_tty` and tty target to the existing PM/VFS authority split.
- The PM attach message `0x0001001b` carries `[4..7]` descriptor, with zero
  tail. VFS control command 15 uses word 1 as the operation (attach 1, set
  foreground 2, pop hangup 3), word 2 as endpoint and descriptor (low/high
  halves), word 3 as session, word 4 as foreground group, and word 5 as zero.
  A pop has zero inputs after word 1. Successful `CHECK_TTY` for a bound
  slave returns `(sid, fg_pgid)` in words 2 and 3. A nonempty pop uses those
  fields for `(sid, target_group)`, where group zero selects the leader.
  A console check, empty pop, or successful update has zero output words.
- `/dev/tty` resolves through the authenticated caller's current session at
  open, stat, or access; an unattached caller receives `ENXIO`. The resulting
  descriptor names the underlying console or slave. It needs no new grants.
  The alias grants the members of the controlling session read/write access
  even if direct pathname DAC would deny them. `fork` and `exec` preserve
  session membership; `setsid` changes the membership only for its caller.
- The last manager close or the controlling session leader's exit detaches
  the binding. VFS retains the exact former session and optional foreground
  group and signals PM with the existing notify-only authority. PM sends
  `SIGHUP` to the live session leader on last manager close (POSIX.1-2024
  `close()`, XSI), or to the former foreground group within the session on
  leader exit (`_Exit()`). A pair cannot be rebound or recycled while a hangup
  record remains uncollected. PID/session IDs are not reused. A detach leaves
  ordinary slave descriptors owned by their existing processes and preserves
  peer close I/O semantics. Last slave close does not detach a live pair.
- Paths and descriptors select a single terminal; session lookup and pending
  hangup selection scan only the PTY table (`O(PTY capacity)`), never all VFS
  processes or open files. Binding, detach of a selected pair, and hangup
  publication use constant additional storage/work per pair; PM reuses its
  process-group signal scan. No new kernel work or service capability is needed.

PTY signal characters follow in [ADR-0170](0170-pty-input-signal-delivery.md).
Background reads/writes and attribute changes, timed reads, window-change
signals, and remaining physical terminal controls follow under `SOM-13`.

## Verification

Native ASan/UBSan tests exercise exact descriptor and session authorization,
foreground changes, alias selection, detach, hangup collection and slot reuse.
`test-qemu-termios` exercises a public C application using `setsid`,
`TIOCSCTTY`, `/dev/tty`, and foreground group queries and changes. It checks
hangup to the leader on last manager close and to a distinct foreground
group when the leader exits with the manager still open. Peer EOF and exact
post-init `resources=baseline` restoration are verified as well.
