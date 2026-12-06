# ADR-0156: VFS POSIX Descriptors, Pipes, Seek, and File Metadata

- Status: Accepted
- Date: 2026-12-06
- Refines: ADR-0049, ADR-0050, ADR-0153, ADR-0154

## Context

Milestone 9 Slice 1 (ADR-0155) delivered dynamic virtual memory regions,
asynchronous user page faults, and fault containment (`SOM-04`). Before
implementing copy-on-write `fork` and `exec` (`SOM-06`), VFS needs POSIX
descriptor-table and inter-process stream semantics (`SOM-12`):

- `pipe()` with blocking multi-process backpressure, exact EOF when the last
  writer closes or exits, and `BROKEN_PIPE` (`EPIPE`) when the last reader
  closes or exits;
- `dup`, `dup2`, and `fcntl` (`F_GETFD`/`F_SETFD` for `FD_CLOEXEC`, `F_GETFL`)
  sharing underlying open-file descriptions and reference counts;
- `lseek` updating shared open-file offsets on regular files while rejecting
  non-seekable streams (pipes and console); and
- `fstat` and `stat` exposing mode, size, and node identity for regular files,
  directories, pipes, and the synthetic console.

Delivering these pure user-space VFS mechanisms before `fork` and `exec`
ensures that process cloning inherits reference-counted open-file descriptions
and pipe ends cleanly and honors `FD_CLOEXEC` from day one without rework,
while immediately enabling multi-process streaming pipelines over existing
spawn descriptor duplication.

## Decision

### 1. Open-file model and per-descriptor flags

Add `MICROS_VFS_OBJECT_PIPE` to `enum micros_vfs_object_kind` and enforce
exhaustive `switch` dispatch (no catch-all `default:` silently dropping an
object kind) across VFS open-file handlers.

Each `struct micros_vfs_process_record` retains `descriptors[16]` referencing
shared `open_files[]` slots and adds `descriptor_flags[16]` storing
per-descriptor `MICROS_VFS_FD_CLOEXEC` (`0x1`). Duplicating a descriptor via
`DUP`, `DUP2`, or spawn `descriptor_actions` shares the underlying
`open_files[]` entry (`++reference_count`), preserves a single shared file
offset, and initializes the new descriptor's flags explicitly (`0` unless
`MICROS_VFS_FD_CLOEXEC` is requested).

### 2. In-memory blocking POSIX pipes

VFS manages a fixed-capacity table of `MICROS_VFS_PIPE_CAPACITY = 8` pipes,
each with a `MICROS_VFS_PIPE_BUFFER_SIZE = 4096`-byte circular buffer, exact
`reader_count` and `writer_count`, and a bounded FIFO queue of
`MICROS_VFS_PIPE_WAITER_CAPACITY = 16` blocked application requests.

- `PIPE` allocates one pipe slot, one read-only open file (`reader_count = 1`),
  one write-only open file (`writer_count = 1`), and the two lowest free
  descriptors in the caller.
- Reading from a pipe returns `min(count, buffered)` bytes immediately if the
  buffer is non-empty and wakes eligible blocked writers in FIFO order. If the
  buffer is empty and `writer_count == 0`, it returns `OK` with `count = 0`
  (EOF). Otherwise VFS retains the caller's reply token and direct write grant
  in the pipe's FIFO waiter queue without blocking other processes.
- Writing to a pipe returns `MICROS_VFS_RESULT_BROKEN_PIPE` (`-17`) when
  `reader_count == 0`. Otherwise VFS loops copying bytes from the caller's
  direct read grant into available ring-buffer space and waking blocked readers
  in FIFO order until either all `count` bytes are transferred (replied
  immediately) or the buffer is full with no waiting readers (parked in the
  FIFO writer queue with `transferred` progress preserved).
- Closing a descriptor (`CLOSE`), overwriting an active target descriptor
  (`DUP2`), or process termination (`VFS_CONTROL_EXIT_PROCESS`) decrements the
  open file's `reference_count`. When `reference_count` reaches zero, the pipe
  decrements `reader_count` or `writer_count`:
  - `writer_count == 0` immediately wakes all blocked readers with EOF (`0`);
  - `reader_count == 0` immediately wakes all blocked writers with
    `MICROS_VFS_RESULT_BROKEN_PIPE`;
  - `reader_count == 0 && writer_count == 0` reclaims the pipe slot.
- Process exit also removes any waiter owned by the exiting endpoint before
  releasing descriptors so no orphaned reply token or pipe slot can remain.
- All pipe data transfers use existing direct application-to-VFS grants and
  VFS's resident ring buffers; no kernel changes are required.

### 3. Wire ABI extensions (version 1)

Extend the existing version-1 48-byte VFS message envelope with:

- `MICROS_VFS_MESSAGE_PIPE` (`0x0004000d`): `[8..11] flags`. Reply sets
  `descriptor = read_fd`, `mode = write_fd`.
- `MICROS_VFS_MESSAGE_DUP` (`0x0004000e`): `[8..11] old_fd`, `[12..15] min_fd`,
  `[16..19] flags`. Allocates lowest free fd `>= min_fd` (covering `dup` and
  `F_DUPFD`). Reply sets `descriptor = new_fd`.
- `MICROS_VFS_MESSAGE_DUP2` (`0x0004000f`): `[8..11] old_fd`, `[12..15] new_fd`,
  `[16..19] flags`. Returns `new_fd` unchanged when `old_fd == new_fd` and
  valid; otherwise closes `new_fd` if open and duplicates `old_fd` into
  `new_fd`. Reply sets `descriptor = new_fd`.
- `MICROS_VFS_MESSAGE_FCNTL` (`0x00040010`): `[8..11] fd`, `[12..15] cmd`
  (`GETFD = 1`, `SETFD = 2`, `GETFL = 3`), `[16..19] arg`. Reply sets
  `descriptor = value`.
- `MICROS_VFS_MESSAGE_LSEEK` (`0x00040011`): `[8..11] fd`, `[12..15] whence`
  (`SET = 0`, `CUR = 1`, `END = 2`), `[16..23] signed int64 offset`. Rejects
  pipes and console with `MICROS_VFS_RESULT_NOT_SEEKABLE` (`-18`), directories
  with `IS_DIRECTORY`, and negative or out-of-range targets with `RANGE`.
  Reply sets `position = new_offset`.
- `MICROS_VFS_MESSAGE_FSTAT` (`0x00040012`): `[8..11] fd`. Reply sets
  `mode`, `transferred_count = size`, `position = node_id`.
- `MICROS_VFS_MESSAGE_STAT` (`0x00040013`): `[8..11] grant`,
  `[12..15] path_length`, `[16..23] grant_offset`. Resolves path, immediately
  releases temporary backend node references, and returns `mode`,
  `transferred_count = size`, `position = node_id`.

Add `MICROS_VFS_MODE_FIFO` (`0x1000`) and `MICROS_VFS_MODE_CHAR` (`0x2000`)
for pipe and console `fstat` modes. `unlink`, `rename`, `truncate`, and
filesystem-backend mutation extensions remain a focused follow-up slice.

## Verification

1. **Exhaustive BFS finite-state protocol model** (`test_vfs_pipe_bfs_model.py`,
   zero external dependencies): exhausts 100% of reachable multi-process
   `READ`/`WRITE`/`DUP`/`CLOSE`/`EXIT` interleavings (including multi-chunk
   writes larger than the pipe buffer) proving FIFO byte conservation, exact
   endpoint refcounts, no stranded reader with buffered data or EOF, no
   stranded writer with free space or `EPIPE`, and complete quiescence.
2. **Native C tests** (`vfs-pipe` under ASan/UBSan): direct unit and
   randomized tests covering blocking multi-chunk pipes, FIFO waiter wakeup,
   `DUP`/`DUP2` overwrite wakeup, `FCNTL`, `LSEEK` shared offsets and `ESPIPE`,
   `FSTAT`/`STAT`, and `micros_vfs_state_validate` invariants.
3. **Real RISC-V64 QEMU end-to-end gate** (`test-qemu-vfs-posix`): boots
   production `init` and `sh`, spawns a child writing 8 KiB (> 4 KiB pipe
   buffer) to stdout redirected into a pipe while parent concurrently reads all
   8 KiB to EOF, verifies `BROKEN_PIPE`, `dup`/`dup2`/`fcntl`/`lseek`/`stat`/
   `fstat`, and restores exact `resources=baseline`.

## References

- [VFS service protocol](0049-vfs-service-and-application-io-protocol.md)
- [Post-handoff ELF spawn and exit](0050-post-handoff-elf-spawn.md)
- [Dynamic VM regions and user page faults](0155-dynamic-vm-regions-and-user-page-faults.md)
- [Staged omissions](../research/posix-staged-omission-manifest.md)
