# ADR-0170: Pseudo-Terminal Input Signal Delivery

- Status: Accepted
- Date: 2026-12-08
- Refines: [ADR-0168](0168-posix-termios-noncanonical-modes-and-ptys.md),
  [ADR-0169](0169-pty-controlling-sessions.md)
- Milestone: Milestone 9 (`SOM-13`)

## Context

The shared line discipline already recognizes `VINTR`, `VQUIT`, and `VSUSP`
under `ISIG`. MINIX's pinned `minix/drivers/tty/pty/tty.c` (`in_process`,
`sigchar`) consumes the selected character, handles echo and flush, and signals
the target attached to that terminal. `micros` keeps that selection in VFS
and delivers through PM's session-scoped process-group authority.

## Decision

- VFS consumes PTY input characters through the shared line discipline. `ISIG`
  recognizes the configured, enabled special characters in either input mode.
  Unless `NOFLSH` is set, the signal action discards unread slave input and
  manager-bound output before echoing the character. A terminal without a
  controlling session has no signal recipient.
- The first pending signal on a pair notifies PM using the existing notify-only
  edge. Each pending bit is bound to the pair's current session and foreground
  group. Signals of the same kind coalesce. A foreground change takes the old
  pending mask and its target in the same VFS operation that installs the new
  group. PM completes the committed `tcsetpgrp` reply before delivering that
  mask to the old group, since delivery can stop or terminate the caller.
  It then retries any deliverable pending signals on the surviving caller.
  Default job-control stops are discarded for orphaned groups; caught stops
  and uncatchable `SIGSTOP` keep their existing behavior. During one group
  dispatch PM rechecks a selected qualifying parent or continues the same
  scan if delivery has removed it. The dispatch does not admit new parent
  relationships, so the total scan is linear in process-table capacity plus
  recipients. A later deferred delivery starts with current membership.
  Target selection follows the MINIX model across asynchronous IPC.
- Use `MICROS_VFS_PTY_POP_EVENT` (operation 3, replacing `POP_HANGUP`). VFS
  results for `PTY_JOB` carry session and target group in words 2 and 3 and an
  event mask (TTY signal bits) in word 4. Zero mask with nonzero session is a
  hangup as in ADR-0169. Empty pop and attach results have zero output words.
  `SET_FOREGROUND` can return a displaced input signal record as well.
  The last manager close and leader exit retain any pending signal record
  before the hangup record; delivery never follows a reused pair slot.
- No kernel operation or IPC capability is added. Posting a signal adds
  constant work and per-pair storage beyond flushing the selected queues.
  PM pops from the bounded pair pool and reuses its existing group signal path.
  A signal character next in the write stream is processed even when the
  input queue is full.

## Verification

Native tests cover full queues, `NOFLSH`, captured targets across foreground
change, and input-before-hangup collection. `test-qemu-termios` checks public
POSIX signal delivery to the foreground PTY group, exclusion of the leader
in a different group, and exact `resources=baseline`. Background read/write and
attribute policy, timed PTY reads, and remaining terminal controls follow
under `SOM-13`.
