# ADR-0209: VFS Hot-Path, Direct Endpoint Indexing, and Mutation-Order Closure (VFS01-VFS05)

- Status: Accepted
- Date: 2026-12-11
- Supersedes: Narrow hot-path validation, process-slot placement, eager threshold cleanup, descriptor-preparation, and chdir publication-order details of ADR-0049 and ADR-0050 (`VFS01`-`VFS05`)

## Context

Following [ADR-0208](0208-tty-and-ramfs-hot-path-baseline-closure.md), eight
pre-node-Q MINIX baseline findings remained across B11 (VFS) and B12 (ELF
lifecycle), including all six B11 VFS findings (`B11-F001` through `B11-F006`,
units `VFS01`-`VFS05`):

- **B11-F001 (`VFS01`)**: Every ordinary VFS request, PM control command, TTY
  notification, and file-mapping operation executed complete VFS validation
  before and after dispatch (`vfs_state_validate_runtime` /
  `micros_vfs_state_validate`), scanning all 64 processes, 2,048 open-file
  descriptions (and recomputing every descriptor reference count), 64 vnodes,
  4 KiB spawn request bytes, and 512 KiB spawn executable bytes twice per call.
- **B11-F002 (`VFS01`)**: VFS performed linear `O(P)` process lookups
  (`vfs_find_process`) and lowest-free scans (`vfs_find_free_process`), and
  provisionally reserved a process slot during `PREPARE_DESCRIPTORS` before
  `COMMIT_HIDDEN` supplied the kernel child endpoint.
- **B11-F003 (`VFS02`)**: VFS eagerly flushed backend vnode references during
  lookup/open acquisition when `backend_reference_count == 256`, instead of
  following MINIX's release-time cleanup when `backend_reference_count > 256`
  during `put_vnode`.
- **B11-F004 (`VFS03`)**: VFS state initialization, spawn buffer release,
  service helpers, directory translation, and socket/PTY rings used byte-serial
  loops and full-capacity 512 KiB spawn-buffer zeroes on every failure/release.
- **B11-F005 (`VFS04`)**: Public spawn descriptor preparation (`O(A^2)`) and
  fork descriptor/pin preparation (`O(D^2 + M^2)`) rescanned prior actions to
  detect reference-count overflow.
- **B11-F006 (`VFS05`)**: `chdir`, `fchdir`, and quiesce published the new
  `working_directory_vnode` before releasing the old directory vnode reference.

## Decision

Close `VFS01`-`VFS05` (`B11-F001`..`B11-F006`) with zero wire ABI changes
while preserving generation safety, fail-closed invariant checking, and
failure atomicity:

1. **VFS01 (`B11-F001`, `B11-F002`)**:
   - Retain `micros_vfs_state_validate()` as the complete startup and
     diagnostic audit (called at VFS service startup before readiness and by
     diagnostic/model tests). Ordinary entry and exit boundaries in
     `servers/vfs/vfs_core.c` and `servers/vfs/vfs_file.c` check the `O(1)`
     `vfs_state_header_is_valid()` invariant plus selected per-operation checks.
   - Adopt MINIX direct endpoint-slot placement: every active VFS process
     occupies `state->processes[vfs_endpoint_slot(endpoint)]`, where
     `vfs_endpoint_slot(ep) = ep & ((1U << MICROS_ENDPOINT_SLOT_BITS) - 1U)`.
   - `vfs_find_process()` indexes directly into `state->processes[slot]` and
     checks active state plus complete endpoint generation equality in `O(1)`.
   - `vfs_find_free_process()` and `spawn.child_process_reference` (now zero
     `reserved1`) are removed. `PREPARE_DESCRIPTORS` retains only the
     descriptor/root/cwd plan; `COMMIT_HIDDEN` and `FORK_PROCESS` validate that
     the supplied `child_endpoint`'s slot is free and publish directly there;
     conflicting generations on an occupied kernel slot are rejected atomically
     (`MICROS_VFS_TRUSTED_BUSY` in `attach_console`,
     `MICROS_VFS_CONTROL_RESULT_STATE` in `COMMIT_HIDDEN`/`FORK_PROCESS`).
   - `validate_processes()` enforces `vfs_endpoint_slot(process->endpoint) ==
     process_slot` in `O(P)`, structurally guaranteeing endpoint uniqueness.
2. **VFS02 (`B11-F003`)**:
   - Remove eager acquisition-time `PUTNODE` at `backend_reference_count == 256`
     from `vfs_namespace_integrate_vnode()` (preserving MFS single-ref release).
   - Perform MINIX release-time cleanup inside `vfs_release_vnode_reference()`
     when `local_reference_count != 0` and `backend_reference_count > 256`,
     sending `PUTNODE(node, backend_reference_count - 1)` and resetting
     `backend_reference_count = 1` (failing closed with
     `MICROS_VFS_CORE_ERROR_INVARIANT` on backend release failure).
3. **VFS03 (`B11-F004`)**:
   - Delegate `vfs_zero_bytes`, `vfs_copy_bytes`, and VFS service clear helpers
     to `micros_runtime_memset` / `micros_runtime_memcpy`, and optimize
     `vfs_bytes_are_zero` with aligned 64-bit word scans.
   - Route directory translation, namespace staging, credential copies, and
     socket/PTY ring transfers through `vfs_copy_bytes`, and bound spawn buffer
     clears to exact dirtied `request_size` and `executable_written` spans.
4. **VFS04 (`B11-F005`)**:
   - Replace quadratic descriptor-action rescans in
     `reserve_public_spawn_descriptors()` and `vfs_spawn_fork_process()` with
     single-pass linear `O(A)` / `O(D + M)` validation and atomic rollback on
     any descriptor or reference-count overflow failure.
5. **VFS05 (`B11-F006`)**:
   - Handle same-vnode `chdir` explicitly (preserving metadata and release-time
     `> 256` cleanup without redundant local refcount churn).
   - For distinct-vnode `chdir`, `fchdir`, and quiesce, retain the new vnode
     reference, release the old `working_directory_vnode` first, and store the
     new `working_directory_vnode` as the final non-failing mutation.

## Consequences

- All six B11 VFS baseline findings (`B11-F001`..`B11-F006`) are closed;
  70 of the 79 pre-node baseline records are now closed, leaving only
  `LIFE01`-`LIFE02` (`B12-F001`, `B12-F002`) before full B01-B12 baseline
  closure.
- Eliminating twice-per-RPC full-state and 512 KiB spawn-buffer scans removes
  the dominant VFS CPU bottleneck on both host tests and RISC-V64 QEMU.
- Direct endpoint-slot placement matches MINIX `fproc[_ENDPOINT_P(ep)]` and
  PM01's kernel live-slot invariant with zero additional persistent memory.
