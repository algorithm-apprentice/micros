# ADR-0278: Generic Multi-Inflight Per-Mount Async `VFS` Transaction Engine

- Status: Accepted
- Date: 2026-12-23
- Milestone: Milestone 27.2
- Related: ADR-0267, ADR-0273, ADR-0277

## Context

[ADR-0273](0273-independent-userspace-filesystem-services.md) and
[ADR-0277](0277-vfs-decoupling-and-userspace-vfat-9p-services.md) decoupled
secondary filesystems (`iso9660d`, `memfsd`, `ext2fsd`, `vfatd`, `p9fsd`) out
of `VFS` behind the strictly acyclic `/proc/fs_driver` bridge, reclaiming `128`
wired pages in `micros-vfs-service.elf` (`379 / 512` pages).

However, the initial `VFS` bridge (`servers/vfs/vfs_userfs.c`) kept only a
single pending request slot per mount (`req_active` / `req_dispatched` /
`req_waiter_slot` / `req_id` and `vfs_userfs_pending_reqs[USERFS_SLOT_MAX]`).
Under 4-hart SMP workloads where multiple processes concurrently access the
same user-space mount, any second concurrent request immediately failed with
`VFS_RESULT_BUSY` (`EBUSY`), forcing single-client serialization even for
concurrent reads or sequential daemons that could smoothly drain a bounded FIFO
queue.

## Decision

Upgrade `servers/vfs/vfs_userfs.c` from single-inflight `EBUSY` into a generic
multi-inflight per-mount asynchronous transaction engine while preserving the
strictly acyclic `VFS <- /proc/fs_driver` protocol and zero-reentrancy
guarantees:

1. **Bounded Shared Transaction Pool with Per-Mount Starvation Protection**:
   - Define `USERFS_SLOT_INFLIGHT_MAX = 4`, `USERFS_SLOT_QUEUE_MAX = 8`,
     `USERFS_TXN_POOL_CAP = 24`, and `USERFS_TXN_NONE = 0xffff` in
     `include/micros/userfs.h`.
   - Store lightweight transaction metadata (`struct vfs_userfs_txn_meta`, `24`
     bytes each, `576` bytes total) in `struct vfs_state` so
     `vfs_state_initialize` / `vfs_mount_init_root` zero-initializes all queues
     deterministically, and store the `24`
     `struct userfs_req` payload buffers (`16` pages) in static `VFS` BSS
     (`micros-vfs-service.elf` remains well below the `512`-page wired budget).
   - Each mount slot holds an intrusive FIFO queue of up to
     `USERFS_SLOT_QUEUE_MAX = 8` transactions (`queued_count + dispatched_count`).
     Allocation reserves at least one free pool slot for every other connected
     idle mount slot so a burst on one mount cannot starve sibling mounts.

2. **Negotiated Per-Daemon In-Flight Dispatch Window (Backward Compatible)**:
   - Reuse the existing `uint32_t` padding field in `struct userfs_resp` as
     `max_inflight` during `USERFS_DRV_OP_REGISTER` (`sizeof(struct userfs_resp)`
     unchanged).
   - `max_inflight == 0` defaults to `1` (backward-compatible sequential daemons
     such as `iso9660d`, `ext2fsd`, `vfatd`, `p9fsd`, which still benefit from
     8-deep per-mount queueing and zero `EBUSY` under 4-hart concurrency).
   - `1 <= max_inflight <= USERFS_SLOT_INFLIGHT_MAX` enables up to `4`
     concurrent dispatched requests with out-of-order completion matched by
     `resp->req_id`; values `> USERFS_SLOT_INFLIGHT_MAX` are rejected with
     `VFS_RESULT_MALFORMED`.

3. **FIFO Anti-Starvation Barrier & Per-Node Mutation Ordering**:
   - Classify each request into five ordering classes:
     - `UFS_BARRIER_SHARED_PATH`: read-only path lookups (`STAT`, `READLINK`,
       `STATVFS`, read-only `OPEN`);
     - `UFS_BARRIER_SHARED_NODE`: positional read / `FSTAT` on a `node_id`;
     - `UFS_BARRIER_OPEN_FILE`: sequential `READ` / `GETDENTS` advancing
       `open_file->position`;
     - `UFS_BARRIER_NODE`: node mutations (`WRITE`, `FSYNC`, fd `TRUNCATE` /
       `SETATTR` on `node_id != 0`);
     - `UFS_BARRIER_MOUNT`: namespace mutations (`OPEN(CREATE|TRUNC)`, `MKDIR`,
       `UNLINK`, `RMDIR`, `RENAME`, `SYMLINK`, `LINK`, path `TRUNCATE` /
       `SETATTR`).
   - A queued transaction `C` is dispatchable iff `dispatched_count < max_inflight`
     and `C` does not conflict with any strictly earlier transaction `P` (whether
     `DISPATCHED` or `QUEUED`) in the mount's FIFO queue:
     - `UFS_BARRIER_MOUNT` conflicts with all transactions on that mount;
     - `UFS_BARRIER_NODE` conflicts with `UFS_BARRIER_SHARED_PATH` (preserving
       linearizable `stat(path)` vs `write(fd)`) and with any transaction on the
       same `node_id`;
     - `UFS_BARRIER_OPEN_FILE` conflicts with another `UFS_BARRIER_OPEN_FILE` on
       the same `(node_id, open_file_ref)`.
   - Checking conflicts against earlier `QUEUED` transactions prevents writer
     and namespace-barrier starvation while allowing parallel reads and parallel
     writes to distinct files to run concurrently at full `max_inflight`.

4. **Dispatch-Time Offset Refresh & Cross-Handle Size Coherence**:
   - For queued non-positional `READ`, `GETDENTS`, and `WRITE` (including
     `O_APPEND`), `VFS` refreshes `req->offset` from the settled
     `open_file->position` or `handle->size` at dispatch time and re-checks
     `MFS_FILE_SIZE_MAX` and `RLIMIT_FSIZE`, so concurrent sequential reads or
     `O_APPEND` writes never overwrite each other.
   - On `WRITE`, `TRUNCATE`, and `OPEN(O_TRUNC)` completion, `VFS` synchronizes
     `handle->size` across all active handles matching `(mount_id, node_id)`.

5. **Clean Cancellation, Live Update, Crash Recovery, and Pipelined `memfsd`**:
   - Canceling a `QUEUED` waiter unlinks and frees it immediately and wakes the
     driver if a barrier was removed; canceling a `DISPATCHED` waiter marks it
     `canceled = 1` so mutation ordering holds until the late daemon reply is
     silently discarded.
   - Driver crash (`on_close`), `DETACH_LU`, and `umount` fail all `QUEUED` and
     `DISPATCHED` waiters on that slot with `VFS_RESULT_IO` and free all
     transaction slots cleanly; `vfs_userfs_mount_is_busy` also checks
     `queued_count + dispatched_count != 0`.
   - Upgrade `/sbin/memfsd` (`user/fs/memfsd.c`) to register `max_inflight = 4`
     with `O_NONBLOCK` batch draining on `/proc/fs_driver` and report
     `batch_max` in its statefile.

## Consequences

- Eliminates single-inflight `EBUSY` errors across all `6` `/proc/fs_driver`
  mount slots under multi-hart SMP concurrency.
- Enables true multi-inflight pipelining (`<= 4` concurrent requests, out-of-order
  completion) while maintaining strict POSIX linearizability and zero writer
  starvation.
- Adds `13` net wired pages to `micros-vfs-service.elf` (`379 -> 392 / 512`
  pages, `120` pages below the `512`-page wired limit).
