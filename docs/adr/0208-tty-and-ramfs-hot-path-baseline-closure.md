# ADR-0208: TTY and RAMFS Hot-Path Baseline Closure (TTY03, RAM01-RAM05)

- Status: Accepted
- Date: 2026-12-11
- Supersedes: Narrow hot-path validation, scan, movement, and error-precedence details of ADR-0048 (`RAM01`-`RAM05`) and byte-serial TTY helpers (`TTY03`)

## Context

Under [ADR-0080](0080-minix-structural-and-algorithmic-baseline.md) and the
[MINIX baseline findings register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md),
37 correction nodes through `TTY02` were closed before v0.1, leaving 15
post-v0.1 hot-path findings across B09-B12 (`TTY03`, `RAM01`-`RAM05`,
`VFS01`-`VFS05`, `LIFE01`-`LIFE02`).

In particular:
- Remaining TTY service and kernel control/handoff helpers still used
  byte-serial clear/copy loops (`B09-F007` / `TTY03`).
- Every ordinary RAMFS request executed two full-state validations scanning
  all 64 nodes, reverse block maps, and 256 KiB of free blocks, plus
  mid-operation validations (`B10-F001` / `RAM01`).
- RAMFS namespace lookup, empty-dir checks, and `getdents` scanned the global
  64-node table and performed an ancestry prewalk even for the real root, while
  node and block allocators restarted from index zero (`B10-F002`, `B10-F003` /
  `RAM02`).
- RAMFS lookup pre-validated all path components before traversal and checked
  allocation capacity before duplicate/reserved names (`B10-F005` / `RAM03`).
- RAMFS read/write performed per-byte block/modulo indexing and 4 KiB
  capacity-wide scratch clears (`B10-F004` / `RAM04`), and RAMFS seed
  validation used quadratic sibling scans and byte loops (`B10-F006` / `RAM05`).

## Decision

Close `TTY03` and `RAM01`-`RAM05` while preserving all generation checks,
ownership boundaries, and failure atomicity:

1. **TTY03 (`B09-F007`)**: Route all remaining TTY service, TTY core, UART
   console, and kernel TTY control/handoff clear and copy helpers through
   `micros_runtime_memset` and `micros_runtime_memcpy`.
2. **RAM01 (`B10-F001`)**: Retain `micros_ramfs_state_validate()` as the
   complete startup and diagnostic audit; ordinary `micros_ramfs_handle_call()`
   transitions check `ramfs_state_header_is_valid()` (`O(1)`) and selected
   request/node/block invariants instead of scanning the entire filesystem
   multiple times per call.
3. **RAM02 (`B10-F002`, `B10-F003`)**:
   - Maintain per-directory doubly-linked child lists (`first_child`,
     `next_sibling`, `prev_sibling`) in ascending slot order so `find_child`
     and `getdents` visit only the target directory's children (`O(D)`) while
     preserving exact physical slot cursors, and `directory_has_children` runs
     in `O(1)`.
   - Maintain validated `node_search` and `block_search` origins in
     `struct micros_ramfs_state`, advancing on allocation and reclaiming freed
     indices for `O(1)` amortized allocation.
   - Skip the ancestry prewalk on `lookup` when `root_slot == 0` or
     `start_slot == root_slot`, retaining full confinement validation for
     non-root `chroot` lookups.
4. **RAM03 (`B10-F005`)**: Align RAMFS lookup and creation failure precedence
   with MINIX and POSIX:
   - Validate each lookup component length (`<= MICROS_RAMFS_NAME_MAX`)
     incrementally when reached (so `/missing/<overlong>` returns `NOT_FOUND`).
   - On `CREATE`/`MKDIR`/`MKFIFO`/`MKSOCK`/`SYMLINK`, copy the staged name
     first, return `MICROS_RAMFS_RESULT_EXISTS` for `.` and `..` and for
     existing sibling names before checking node/block capacity (`NO_SPACE`).
5. **RAM04 (`B10-F004`)**: Replace byte-at-a-time RAMFS I/O loops and
   capacity-wide scratch clears with block-span `micros_runtime_memcpy` /
   `micros_runtime_memset` and exact-span scratch zeroing.
6. **RAM05 (`B10-F006`)**: Replace `O(e^2 * m)` seed sibling-duplicate checks
   in `servers/ramfs/ramfs_seed.c` with `micros_bounded_sort()` followed by a
   single linear adjacent-pair check, and use block copy/fill during seed plan
   and state initialization.

## Consequences

- `TTY03` and `RAM01`-`RAM05` (7 of the 15 remaining B09-B12 baseline findings)
  are closed.
- Ordinary RAMFS operations eliminate repeated full-table and 256 KiB free-block
  scans (measured >10x host test speedup in `ramfs-core`), while complete
  state/child-list validation remains enforced at startup and in differential
  model/diagnostic checks.
- Remaining B11-B12 baseline items (`VFS01`-`VFS05`, `LIFE01`-`LIFE02`) follow
  in subsequent PRs.
