# ADR-0197: Service-Backed `statvfs`, Process Priority, and Mandatory Base Audit

- Status: Accepted
- Date: 2026-12-10
- Related: [ADR-0081](0081-complete-posix-compatible-system-goal.md),
  [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md),
  [ADR-0149](0149-user-space-scheduler-policy.md),
  [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md),
  [ADR-0196](0196-complete-posix-2024-base-utilities-and-full-conformance.md)

## Context

After ADR-0196 landed all remaining mandatory IEEE Std 1003.1-2024 Base shell
builtins and utilities (`/bin/sh`, `/bin/lutils`, `/bin/butils`), `NYI-07b`
tracked two server-backed gaps for `/bin/butils`:

1. `/bin/butils` `df` used placeholder block totals rather than live filesystem
   capacity reported by the backing storage server (`RAMFS` or `MFS`), because
   neither `<sys/statvfs.h>` (`statvfs()` / `fstatvfs()`) nor VFS/backend
   `STATVFS` protocols existed.
2. `/bin/butils` `nice` and `renice` parsed options and validated target PIDs
   without adjusting process nice values or kernel scheduler priorities, because
   PM and the kernel did not yet expose `nice()`, `getpriority()`, and
   `setpriority()` backed by live scheduler queue placement.

In addition, an independent ADR-0081 audit against the full IEEE Std
1003.1-2024 (Issue 8) Base Specifications identified unconditional mandatory
Base System Interface headers and C library functions that were not yet
enumerated in ADR-0188 (`*at()` directory-relative calls, `<setjmp.h>`,
`<wordexp.h>`, remaining `<stdio.h>` functions such as `scanf`/`getline`, and
remaining Issue 8 headers/utilities such as `<sys/endian.h>`, `<uchar.h>`,
`<nl_types.h>`, `<monetary.h>`, `<net/if.h>`, `realpath`, `pipe2`/`dup3`/`accept4`).

## Decision

Close `NYI-07b` across the kernel, filesystem servers, PM, POSIX libc, and
`/bin/butils`, while retaining honest ADR-0081 tracking
(`conformance_scope: "posix_2024_subprofile_baseline"`,
`SOM-28: "subprofile_verified"`) until the newly audited mandatory Base gaps
(`NYI-10`..`NYI-13`) are also closed:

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
     honest synthetic device statistics for `/dev/console`, `/dev/tty`,
     `/dev/ptmx`, `/dev/pts/N`, anonymous pipes, and unbound sockets.
   - Add `<sys/statvfs.h>` (`ST_RDONLY`, `ST_NOSUID`, `struct statvfs`,
     `statvfs()`, `fstatvfs()`), `fsblkcnt_t`/`fsfilcnt_t` in `<sys/types.h>`,
     application-client helpers, and `lib/posix/posix_statvfs.c`.
   - Update `/bin/butils` `df` to query `statvfs()` directly and compute real,
     overflow-safe total, used, available, and POSIX ceiling-rounded percentage
     values.

2. **Kernel and PM-backed process scheduling priority**:
   - Add `micros_thread_set_priority()` in `kernel/scheduler/` to move a ready
     thread cleanly between priority queues (or update a blocked thread's
     priority in place) without resetting its quantum or clearing `NO_QUANTUM`.
   - Define the application scheduler band `[MICROS_APPLICATION_PRIORITY_MIN (9),
     MICROS_APPLICATION_PRIORITY_MAX (15)]` centered at default priority
     `MICROS_APPLICATION_SCHEDULER_PRIORITY = 12`, strictly below static core
     services (`VM`, `PM`, `TTY`, `RAMFS`/`BLK`, `VFS`, `MFS` at priority `8`),
     so no application (even at `nice = -20`) can preempt `PM` mid-transaction
     or starve OS services.
   - Add `MICROS_PM_CONTROL_SET_PRIORITY` (`26`) allowing `PM` to update any
     live (or `PM_CLAIMED` fault-stopped) `APPLICATION` process strictly within
     `[9, 15]`, applying inherited child priority only after all post-activation
     spawn commits complete and handling racing fault-killed `STATE` returns
     non-fatally.
   - Track per-process `int8_t nice_value` in `[-20, 19]` inside
     `struct micros_pm_process_record` (reusing an existing reserved byte,
     preserving the exact 376-byte record and 44512-byte table sizes), inherit
     `nice_value` across `fork()` and `spawn()`, preserve it across `execve()`,
     and map `nice_value` monotonically across `[9, 15]` (`0 -> 12`, `< 0 ->
     [9, 11]`, `> 0 -> [13, 15]`).
   - Add `MICROS_PM_MESSAGE_PRIORITY` (`0x00010023`) and
     `MICROS_PM_RESULT_DENIED` (`-19` -> `EACCES`) in `PM`, enforcing POSIX
     `PRIO_PROCESS`, `PRIO_PGRP`, and `PRIO_USER` (matching real UID `ruid`),
     `ESRCH`, ownership (`EPERM` against target `euid`), and privilege-to-lower-nice
     (`EACCES`) semantics.
   - Expose `PRIO_PROCESS`, `PRIO_PGRP`, `PRIO_USER`, `getpriority()`, and
     `setpriority()` in `<sys/resource.h>`, `nice()` in `<unistd.h>`, and
     `NZERO` (`20`) in `<limits.h>`.
   - Update `/bin/butils` `nice` and `renice` to use `nice()`, `getpriority()`,
     and `setpriority()` directly with overflow-safe clamping and non-root
     `-u root` protection.

3. **Honest ADR-0081 mandatory Base gap tracking (`NYI-10`..`NYI-13`)**:
   - Remove `NYI-07b` from `docs/conformance/posix-2024-capability-matrix.json`,
     record `<sys/statvfs.h>` and priority symbols in `POSIX-SI-08` and
     `POSIX-SI-16`, and explicitly register the remaining unconditional
     mandatory Base headers and C library surfaces as `NYI-10`..`NYI-13`,
     retaining `conformance_scope: "posix_2024_subprofile_baseline"` and
     `SOM-28: "subprofile_verified"` until `NYI-10`..`NYI-13` are closed.
   - Extend host ASan/UBSan tests (`scheduler-core`, `pm-lifecycle`,
     `pm-coordinator`, `ramfs-core`, `mfs-core`, `vfs-core`, `vfs-mfs`,
     `posix-libc`, `posix-base-utils`), the dual-target unchanged conformance
     workload (`posix-conformance-workload`, `test-qemu-posix-conformance`),
     `test-qemu-posix-base-utils`, and `test-qemu-mfs-root` to verify live
     `statvfs`/`df` block deltas, synthetic `/dev/console` `statvfs`, and live
     negative and positive `nice`/`renice` priority changes end-to-end.

## Consequences

- `NYI-07b` is closed: `/bin/butils` `df`, `nice`, and `renice` are 100%
  backed by real kernel, `PM`, `VFS`, `RAMFS`, and `MFS` interfaces with zero
  stubs and strict service-priority isolation.
- `NYI-10`..`NYI-13` provide a complete, honest, hardest-to-easiest roadmap of
  the remaining unconditional mandatory IEEE Std 1003.1-2024 Base surfaces
  required before promoting `conformance_scope` to `"posix_2024_complete"` and
  `SOM-28` to `"complete"` under ADR-0081.
