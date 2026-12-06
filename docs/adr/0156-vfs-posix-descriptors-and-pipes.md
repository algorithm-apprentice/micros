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
- `stat` and `fstat` exposing mode, size, and node identity for files and
  directories, with `fstat` also supporting pipes and the synthetic console.

Delivering these pure user-space VFS mechanisms before `fork` and `exec`
ensures that process cloning inherits reference-counted open-file descriptions
and pipe ends cleanly and honors `FD_CLOEXEC` from day one without rework,
while immediately enabling multi-process streaming pipelines over existing
spawn descriptor duplication.

## Decision

### 1. Open-file model and per-descriptor flags

`MICROS_VFS_OBJECT_PIPE` is a third VFS open-file kind. Object dispatch
enumerates the kinds explicitly and is checked with `-Wswitch-enum`.

Each `struct micros_vfs_process_record` retains `descriptors[16]` referencing
shared `open_files[]` slots and adds `descriptor_flags[16]` storing
per-descriptor `MICROS_VFS_FD_CLOEXEC` (`0x1`). Duplicating a descriptor via
`DUP`, `DUP2`, or an explicit spawn descriptor action shares the underlying
open file and its single offset. The new descriptor starts with flags zero
unless `DUP` or `DUP2` requests `MICROS_VFS_FD_CLOEXEC`. Spawn actions explicitly
select their source and destination; they may duplicate a flagged parent
descriptor and the child copy starts unflagged. `OPEN` accepts
`MICROS_VFS_OPEN_CLOEXEC` (`0x20`) and sets only the new descriptor's flag.
`F_GETFL` reports the open-file access mode; open-time controls (`O_CREAT`,
`O_EXCL`, `O_DIRECTORY`, `O_CLOEXEC`) are not file status flags. Applying the
flag at image replacement belongs to the `exec` slice.

### 2. In-memory blocking POSIX pipes

VFS owns eight anonymous pipe objects. Each has a 4096-byte ring
(`MICROS_VFS_PIPE_BUF`), direct references to its two open-file descriptions,
and a FIFO of parked callers. An end lives until its last shared descriptor
reference is released. One indexed waiter per VFS process record matches the
one-application-thread policy. Each waiter binds an exact endpoint, reply token,
descriptor, byte count, and direct grant. The queue has a single direction at
each message boundary: readers wait for an empty ring, or writers wait for the
head write to fit. An empty ring with a live read end can fit any admitted write.

- `PIPE` reserves one pipe slot, a read-only and a write-only open file, and
  the two lowest free descriptors before publishing any of them.
- Reading from a pipe returns `min(count, buffered)` bytes immediately if the
  buffer is non-empty and wakes eligible blocked writers in FIFO order. If the
  buffer is empty and the last writer has closed, it returns `OK` with `count = 0`
  (EOF). Otherwise VFS retains the caller's reply token and direct write grant
  in the pipe's FIFO waiter queue without blocking other processes.
- A nonempty write with no read end returns `MICROS_VFS_RESULT_BROKEN_PIPE`
  (`-17`). Otherwise a write transfers the whole request once enough space is
  available and cannot overtake an older writer. Every wire request is at most
  `PIPE_BUF`, so no request publishes a partial write. Applications can stream
  more through multiple requests. A succeeding write wakes eligible readers
  in FIFO order. A rejected grant at admission or wakeup transfers no bytes;
  a grant offset is never a pointer. `SIGPIPE` delivery is staged under `SOM-09`.
- Closing a descriptor (`CLOSE`), overwriting an active target descriptor
  (`DUP2`), or process termination (`VFS_CONTROL_EXIT_PROCESS`) decrements the
  open file's `reference_count`. `DUP2` may replace a console descriptor while
  another descriptor owns an outstanding TTY request. The pipe drops the
  corresponding end when the reference count reaches zero. The last writer
  wakes waiting readers with EOF
  (or readers drain remaining data before observing EOF). The last reader
  wakes waiting writers with `BROKEN_PIPE`. Closing both ends reclaims the pipe.
- Process exit removes the exiting process's waiter before releasing its
  descriptors; a following writer may become eligible once the canceled head
  is gone. Wakeups use the existing one-shot reply syscall. PM and other
  clients may continue making calls while a pipe request is parked. Pipes also
  remain usable while a TTY request owns the backend page.
- All pipe data transfers use existing direct application-to-VFS grants and
  VFS's resident ring buffers. A transfer that wraps the ring uses the VFS
  client page for one checked copy. Pipe dispatch and wakeups use existing
  kernel IPC and grant mechanisms.

The fixed MINIX reference separates descriptor entries, `filp` lifetimes, a
pipe object, and suspended I/O; it checks available space before an atomic
write and handles EOF and broken pipes when the opposite end is absent.
`micros` keeps the same ownership roles and combines PipeFS's bounded buffer
with VFS. In place of MINIX's scan of blocked processes, enqueue, cancellation,
and end lookup take constant work; wakeup visits the released prefix and at
most one ineligible head. These paths validate only the selected pipe and
touched waiter links; complete waiter-table validation is an explicit audit.
Data copies take time proportional to bytes moved.
The eight rings and the per-process waiter slots are resident, within the
existing 80-page VFS image limit. No buffer is allocated per waiter.

### 3. Wire ABI extensions (version 1)

Extend the existing version-1 48-byte VFS message envelope with:

- `MICROS_VFS_MESSAGE_PIPE` (`0x0004000d`): `[8..11] flags` (`FD_CLOEXEC`
  or zero). Reply sets
  `descriptor = read_fd`, `mode = write_fd`.
- `MICROS_VFS_MESSAGE_DUP` (`0x0004000e`): `[8..11] old_fd`, `[12..15] min_fd`,
  `[16..19] flags` (`FD_CLOEXEC` or zero). Allocates the lowest free fd
  `>= min_fd` (covering `dup` and `F_DUPFD`). Reply sets `descriptor = new_fd`.
- `MICROS_VFS_MESSAGE_DUP2` (`0x0004000f`): `[8..11] old_fd`, `[12..15] new_fd`,
  `[16..19] flags` (`FD_CLOEXEC` or zero). Returns `new_fd` unchanged when
  `old_fd == new_fd` and valid; otherwise closes `new_fd` if open and duplicates
  `old_fd` into `new_fd`. Reply sets `descriptor = new_fd`.
- `MICROS_VFS_MESSAGE_FCNTL` (`0x00040010`): `[8..11] fd`, `[12..15] cmd`
  (`GETFD = 1`, `SETFD = 2`, `GETFL = 3`), `[16..19] arg`. Reply sets
  `descriptor = value`.
- `MICROS_VFS_MESSAGE_LSEEK` (`0x00040011`): `[8..11] fd`, `[12..15] whence`
  (`SET = 0`, `CUR = 1`, `END = 2`), `[16..23] signed int64 offset`. Rejects
  pipes and console with `MICROS_VFS_RESULT_NOT_SEEKABLE` (`-18`), directories
  with `IS_DIRECTORY`, and targets outside `[0, INT64_MAX]` with `RANGE`.
  Seek past EOF is permitted without growing the file. A later sparse write
  exposes zeros in the gap, including the previously unused tail of an
  allocated MFS block. Reply sets `position = new_offset`.
- `MICROS_VFS_MESSAGE_FSTAT` (`0x00040012`): `[8..11] fd`. Reply sets
  `mode`, `transferred_count = size`, `position = node_id`.
- `MICROS_VFS_MESSAGE_STAT` (`0x00040013`): `[8..11] grant`,
  `[12..15] path_length`, `[16..23] grant_offset`. Resolves path, immediately
  releases temporary backend node references, and returns `mode`,
  `transferred_count = size`, `position = node_id`.

Reserved request and result bytes stay zero. Pipe and console `FSTAT` return
`MICROS_VFS_MODE_FIFO` (`0x1000`) or `MICROS_VFS_MODE_CHAR` (`0x2000`) with
`0600` permissions and size zero. Synthetic IDs occupy the backend generation
zero namespace, share an identity across both pipe ends, and can be reused
after the pipe is reclaimed. Directory size is the existing VFS logical zero;
pathname metadata uses the existing root lookup rules. Filesystem mutations
(`unlink`, `link`, `rename`, `truncate`, `fsync`), named FIFOs, locking, and
broader status flags remain `SOM-12` follow-ups.

## Verification

1. **Finite-state interleavings** (`vfs-model`, ASan/UBSan): replay bounded
   two-process schedules against the production C core and an independent
   two-unit stream model. Compare immediate and deferred results, atomic
   writes, byte order, and endpoint closures. A failure prints the exact trace.
2. **Native C tests** (`vfs-core`, `vfs-service-core`, ASan/UBSan): exercise
   FIFO order across multiple waiters, ring wrap, a rejected deferred grant,
   exit cancellation, `DUP2` closing an end, descriptor flags, shared offsets,
   `FSTAT`/`STAT`, and exact wire decoding and encoding.
3. **Real RISC-V64 QEMU end-to-end gate** (`test-qemu-vfs-posix`): boots
   production `init` and `sh`, streams 8 KiB through a redirected child stdout
   in two atomic writes, verifies the byte stream, EOF, `BROKEN_PIPE`, and
   descriptor operations, and restores `resources=baseline`. The MFS root gate
   also checks `stat`, `fstat`, and seek past EOF on persistent data.

## References

- [VFS service protocol](0049-vfs-service-and-application-io-protocol.md)
- [Post-handoff ELF spawn and exit](0050-post-handoff-elf-spawn.md)
- [Dynamic VM regions and user page faults](0155-dynamic-vm-regions-and-user-page-faults.md)
- [Fixed MINIX VFS pipe reference](https://github.com/Stichting-MINIX-Research-Foundation/minix/blob/4db99f4012570a577414fe2a43697b2f239b699e/minix/servers/vfs/pipe.c)
- [POSIX write and PIPE_BUF](https://pubs.opengroup.org/onlinepubs/9799919799/functions/write.html)
- [Staged omissions](../research/posix-staged-omission-manifest.md)
