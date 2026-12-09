# ADR-0197: Service-Backed `statvfs`, Process Priority, and Complete POSIX.1-2024 Conformance

- Status: Accepted
- Date: 2026-12-10
- Related: [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [ADR-0149](0149-user-space-scheduler-policy.md),
  [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md),
  [ADR-0196](0196-complete-posix-2024-base-utilities-and-full-conformance.md)

## Context

After ADR-0196 landed all remaining mandatory IEEE Std 1003.1-2024 Base shell
builtins and utilities (`/bin/sh`, `/bin/lutils`, `/bin/butils`), a single
narrowly scoped mandatory gap (`NYI-07b`) remained before `micros` could
honestly satisfy ADR-0081 full mandatory Base conformance:

1. `/bin/butils` `df` used placeholder block totals rather than live filesystem
   capacity reported by the backing storage server (`RAMFS` or `MFS`), because
   neither `<sys/statvfs.h>` (`statvfs()` / `fstatvfs()`) nor VFS/backend
   `STATVFS` protocols existed.
2. `/bin/butils` `nice` and `renice` parsed options and validated target PIDs
   without adjusting process nice values or kernel scheduler priorities, because
   PM and the kernel did not yet expose `nice()`, `getpriority()`, and
   `setpriority()` backed by live scheduler queue placement.

## Decision

Close `NYI-07b` across the kernel, filesystem servers, PM, POSIX libc, and
`/bin/butils`, then promote `micros` to honest `posix_2024_complete` conformance
(`SOM-28: complete`):

1. **Service-backed filesystem statistics (`<sys/statvfs.h>`)**:
   - Add `MICROS_RAMFS_MESSAGE_STATVFS` (`0x00030013`) in `RAMFS` returning live
     block size (`4096`), total/free blocks (`64` / `64 - allocated_block_count`),
     total/free nodes (`64` / `64 - node_count`), `namemax` (`60`), and `fsid`.
   - Add `MICROS_MFS_MESSAGE_STATVFS` (`0x000a0019`) in `MFS` counting live free
     data blocks from the zone bitmap (`[FIRST_DATA_BLOCK, data_end)`) and free
     inodes from the inode bitmap (`[1, inode_count)`), returning block size,
     total/free data blocks, total/free inodes, `namemax` (`56`), and `fsid`.
   - Add `MICROS_VFS_MESSAGE_STATVFS` (`0x0004002a`) and
     `MICROS_VFS_MESSAGE_FSTATVFS` (`0x0004002b`) in `VFS` returning a fixed
     96-byte `struct micros_vfs_statvfs` over the caller's grant page, querying
     the mounted `RAMFS` or `MFS` backend for filesystem objects and reporting
     honest synthetic device statistics for virtual console, PTY, anonymous
     pipe, and unbound socket objects.
   - Add `<sys/statvfs.h>` (`ST_RDONLY`, `ST_NOSUID`, `struct statvfs`,
     `statvfs()`, `fstatvfs()`), `fsblkcnt_t`/`fsfilcnt_t` in `<sys/types.h>`,
     application-client helpers, and `lib/posix/posix_statvfs.c`.
   - Update `/bin/butils` `df` to query `statvfs()` directly and compute real
     total, used, available, and POSIX ceiling-rounded percentage values.

2. **Kernel and PM-backed process scheduling priority**:
   - Add `micros_thread_set_priority()` in `kernel/scheduler/` to move a ready
     thread cleanly between priority queues (or update a blocked thread's
     priority in place) without resetting its quantum or clearing `NO_QUANTUM`.
   - Add `MICROS_PM_CONTROL_SET_PRIORITY` (`26`) allowing `PM` to set the kernel
     scheduler priority of any live `APPLICATION` process strictly within the
     user priority band `[MICROS_SCHED_USER_PRIORITY_MIN (5),
     MICROS_SCHED_USER_PRIORITY_MAX (15)]`, never entering server priorities
     (`0..4`).
   - Track per-process `int8_t nice_value` in `[-20, 19]` inside
     `struct micros_pm_process_record` (reusing an existing reserved byte,
     preserving the exact 376-byte record and 44512-byte table sizes), inherit
     `nice_value` across `fork()` and `spawn()`, preserve it across `execve()`,
     and map `nice_value` monotonically to kernel user priority with `nice == 0`
     mapping to `MICROS_APPLICATION_SCHEDULER_PRIORITY` (`9`), `nice < 0` to
     `[5, 8]`, and `nice > 0` to `[10, 15]`.
   - Add `MICROS_PM_MESSAGE_PRIORITY` (`0x00010023`) and
     `MICROS_PM_RESULT_DENIED` (`-19` -> `EACCES`) in `PM`, enforcing POSIX
     `PRIO_PROCESS`, `PRIO_PGRP`, and `PRIO_USER` matching, `ESRCH`, ownership
     (`EPERM`), and privilege-to-lower-nice (`EACCES`) semantics.
   - Expose `PRIO_PROCESS`, `PRIO_PGRP`, `PRIO_USER`, `getpriority()`, and
     `setpriority()` in `<sys/resource.h>`, `nice()` in `<unistd.h>`, and
     `NZERO` (`20`) in `<limits.h>`.
   - Update `/bin/butils` `nice` and `renice` to use `nice()`, `getpriority()`,
     and `setpriority()` directly (supporting `-p`, `-g`, and `-u` with numeric
     UID or username resolution).

3. **Full POSIX.1-2024 mandatory Base conformance closure (`SOM-28`)**:
   - Remove `NYI-07b` from `docs/conformance/posix-2024-capability-matrix.json`
     (leaving zero `not_yet_implemented` rows and zero `subprofile_gaps`),
     record `<sys/statvfs.h>` and priority symbols in the matrix, and promote
     `conformance_scope` to `"posix_2024_complete"`, `conformance_adr` to
     `"0197"`, and `SOM-28` to `"complete"`.
   - Extend host ASan/UBSan tests (`pm-control`, `pm-coordinator`, `ramfs-core`,
     `mfs-core`, `vfs-core`, `posix-libc`, `posix-base-utils`), the dual-target
     unchanged conformance workload (`posix-conformance-workload`,
     `test-qemu-posix-conformance`), and `test-qemu-posix-base-utils` to verify
     live `statvfs`/`df` block deltas and live `nice`/`getpriority`/`setpriority`/`renice`
     behavior end-to-end.

## Consequences

- `micros` satisfies the complete mandatory Base IEEE Std 1003.1-2024
  (POSIX.1-2024) System Interfaces and Shell & Utilities profile with zero
  mandatory `not_yet_implemented` rows and zero option `subprofile_gaps`, while
  retaining honest documentation of unclaimed optional groups (`OPT-01`..`OPT-05`),
  XSI (`XSI-01`), ISO C conditional items (`COND-01`..`COND-02`), and future
  platform extensions (`FUT-01`) per ADR-0081.
- `SOM-01`..`SOM-28` are all complete.
