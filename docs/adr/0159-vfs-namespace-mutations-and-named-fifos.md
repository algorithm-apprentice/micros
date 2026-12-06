# ADR-0159: VFS Namespace Mutations, File Status Flags, Truncation, and Named FIFOs

- Status: Accepted
- Date: 2026-12-07
- Refines: ADR-0049, ADR-0152, ADR-0153, ADR-0156

## Context

Milestone 9 Slices 1 through 4 delivered dynamic VM regions and page faults
(ADR-0155), VFS shared descriptors and blocking anonymous pipes (ADR-0156),
transactional `exec` image replacement (ADR-0157), and copy-on-write `fork`
(ADR-0158).

To advance `SOM-12` (complete descriptors, metadata, links, pipes, FIFOs,
truncation, and durable file operations) across both the in-memory RAMFS root
and the persistent MFS root without touching the kernel, VFS and its
filesystem backends need:

- namespace mutations (`unlink`, `rmdir`, `rename`, `link`, `mkfifo`);
- regular-file truncation (`truncate`, `ftruncate`, and `O_TRUNC` on `open`);
- persistent open-file status flags (`O_APPEND`, `O_NONBLOCK`) and
  `fcntl(F_SETFL)` toggling them;
- durable synchronization (`fsync`); and
- named FIFOs (`S_IFIFO`) backed by VFS's bounded stream ring pool with POSIX
  blocking open rendezvous, `O_NONBLOCK` semantics (`ENXIO` on no-reader write
  open, `EAGAIN` on empty read or full write), and unlink-while-open lifetime.

MFS already implements journaled `LINK`, `UNLINK`, `RMDIR`, `RENAME`,
`TRUNCATE`, and `FSYNC` internally; extending RAMFS with `UNLINK`, `RMDIR`,
`RENAME`, `TRUNCATE`, and `MKFIFO` and adding `MKFIFO` to MFS gives both roots
one unified VFS contract.

## Decision

### 1. Open-file status flags and `fcntl(F_SETFL)`

Extend `include/micros/vfs.h` open flags (version 1):

- `MICROS_VFS_OPEN_TRUNC` (`0x00000040`): truncates an existing regular file
  to zero bytes during `OPEN`. Requires `MICROS_VFS_OPEN_WRITE` on regular
  files (otherwise returns `MICROS_VFS_RESULT_ACCESS`) and is ignored on
  FIFOs and the synthetic console.
- `MICROS_VFS_OPEN_APPEND` (`0x00000080`): stored in `open_file.open_flags`.
  Every regular-file `WRITE` atomically positions the write offset at the
  vnode's current size before writing and updates `open_file.position` to the
  post-write offset.
- `MICROS_VFS_OPEN_NONBLOCK` (`0x00000100`): stored in `open_file.open_flags`.
  Controls nonblocking FIFO `OPEN` and nonblocking pipe/FIFO `READ`/`WRITE`.

Define `MICROS_VFS_STATUS_SETTABLE_MASK` as
`MICROS_VFS_OPEN_APPEND | MICROS_VFS_OPEN_NONBLOCK`.

Extend `enum micros_vfs_fcntl_command` with `MICROS_VFS_FCNTL_SETFL = 4`:

- `SETFL` accepts arguments whose bits are a subset of
  `MICROS_VFS_ACCESS_DEFINED_MASK | MICROS_VFS_STATUS_SETTABLE_MASK`, ignores
  access-mode bits (matching POSIX `F_SETFL`), and replaces only the
  `MICROS_VFS_STATUS_SETTABLE_MASK` bits in `open_file.open_flags`.
- `GETFL` returns `open_file.open_flags`
  (`access | (open_flags & MICROS_VFS_STATUS_SETTABLE_MASK)`).

### 2. New VFS result codes and wire messages (version 1)

Extend `enum micros_vfs_result`:

- `MICROS_VFS_RESULT_NOT_EMPTY = -19` (`ENOTEMPTY`);
- `MICROS_VFS_RESULT_AGAIN = -20` (`EAGAIN` / `EWOULDBLOCK`);
- `MICROS_VFS_RESULT_NO_DEVICE = -21` (`ENXIO`);
- `MICROS_VFS_RESULT_NOT_SUPPORTED = -22` (`ENOTSUP`).

Extend the 48-byte version-1 VFS IPC envelope with:

- `MICROS_VFS_MESSAGE_UNLINK` (`0x00040014`): `[8..11] grant`,
  `[12..15] path_length`, `[16..23] grant_offset`, `[24..47] zero`. Removes a
  non-directory (regular file, FIFO, or MFS symlink) at `path`. Rejects
  directories with `IS_DIRECTORY`.
- `MICROS_VFS_MESSAGE_RMDIR` (`0x00040015`): same layout as `UNLINK`. Removes
  an empty directory at `path`. Rejects non-directories with `NOT_DIRECTORY`,
  non-empty directories with `NOT_EMPTY`, and root/dot entries with
  `BUSY`/`ACCESS`/`MALFORMED`.
- `MICROS_VFS_MESSAGE_RENAME` (`0x00040016`): `[8..11] grant`,
  `[12..15] old_path_length`, `[16..23] grant_offset`,
  `[24..27] new_path_length`, `[28..47] zero`. The single read grant carries
  NUL-terminated `old_path` followed immediately by NUL-terminated `new_path`
  with `old_path_length + new_path_length <= MICROS_VFS_TRANSFER_MAX`. Enforces
  POSIX same-type replacement, non-empty destination directory rejection
  (`NOT_EMPTY`), ancestor-cycle rejection (`RANGE`), and same-object no-op.
- `MICROS_VFS_MESSAGE_TRUNCATE` (`0x00040017`): `[8..11] grant`,
  `[12..15] path_length`, `[16..23] grant_offset`, `[24..31] new_size`,
  `[32..47] zero`. Truncates or sparsely zero-extends a regular file by path.
- `MICROS_VFS_MESSAGE_FTRUNCATE` (`0x00040018`): `[8..11] descriptor`,
  `[12..15] zero`, `[16..23] new_size`, `[24..47] zero`. Truncates or sparsely
  zero-extends a writable regular-file descriptor.
- `MICROS_VFS_MESSAGE_LINK` (`0x00040019`): same single-grant packed layout as
  `RENAME`. Creates a hard link to an existing non-directory on MFS
  (`IS_DIRECTORY` on directories); returns `MICROS_VFS_RESULT_NOT_SUPPORTED` on
  single-link RAMFS.
- `MICROS_VFS_MESSAGE_MKFIFO` (`0x0004001a`): `[8..11] grant`,
  `[12..15] path_length`, `[16..23] grant_offset`, `[24..27] mode` (permission
  bits only), `[28..47] zero` (same layout as `MKDIR`). Creates a named FIFO
  node (`MICROS_VFS_MODE_FIFO | mode`) on either RAMFS or MFS.
- `MICROS_VFS_MESSAGE_FSYNC` (`0x0004001b`): `[8..11] descriptor`,
  `[12..47] zero`. Flushes a regular-file or directory descriptor (no-op `OK`
  on RAMFS; forwards `MICROS_MFS_MESSAGE_FSYNC` on MFS); rejects console, pipe,
  and FIFO descriptors with `MICROS_VFS_RESULT_NOT_SEEKABLE`.

Any truncation (`TRUNCATE`, `FTRUNCATE`, or `OPEN` with `O_TRUNC`) updates the
cached VFS vnode size immediately so subsequent `STAT`, `FSTAT`, `LSEEK`,
`O_APPEND` writes, and vnode integration remain consistent with the backend.

### 3. RAMFS and MFS backend contracts

Extend RAMFS (`include/micros/ramfs.h`, version 1):

- Add `MICROS_RAMFS_MODE_FIFO` (`0x00001000`), `MICROS_RAMFS_RESULT_NOT_EMPTY`
  (`-15`), and messages `UNLINK` (`0x0003000a`), `RMDIR` (`0x0003000b`),
  `RENAME` (`0x0003000c`), `TRUNCATE` (`0x0003000d`), and `MKFIFO`
  (`0x0003000e`).
- Support POSIX unlink-while-open: unlinking or removing a referenced node
  (`reference_count > 0`) detaches it from its parent directory (`link_count = 0`,
  `parent = 0`, `name_length = 0`) while keeping its handle live until the
  final `PUTNODE` drops `reference_count` to zero, at which point all data
  blocks are zeroed and returned and the slot becomes reusable with a strictly
  greater monotonic `generation` (so stale handles never match).
- Replace RAMFS's append-only `parent_slot < index` validation check with an
  acyclic root-reachability check so renamed directories and reused slots stay
  strictly canonical. Reject creating children inside detached directories.
- `TRUNCATE` frees blocks beyond `new_size`, zeroes tail bytes in the new last
  allocated block, and supports sparse zero extension up to
  `MICROS_RAMFS_FILE_SIZE_MAX`.

Extend MFS (`include/micros/mfs.h`, version 1):

- Add `MICROS_MFS_MODE_FIFO` (`0x00001000`), `MICROS_MFS_DTYPE_FIFO = 4`, and
  `MICROS_MFS_MESSAGE_MKFIFO` (`0x000a0017`) creating a zero-size, block-free
  journaled FIFO inode with full recovery validation.
- Extend `servers/vfs/vfs_mfs.c` to translate VFS `UNLINK`, `RMDIR`, `RENAME`,
  `LINK`, `TRUNCATE`, `MKFIFO`, and `FSYNC` directly to MFS's journaled
  operations.

### 4. Named FIFOs and nonblocking streams in VFS

Generalize `struct micros_vfs_pipe` from single `reader`/`writer` open-file
pointers to active open-file reference counts `reader_count` and
`writer_count`, plus optional `vnode` (`0` for anonymous pipes, 1-based VFS
vnode reference for named FIFOs) and a separate FIFO open-rendezvous waiter
queue (`open_waiter_first`/`open_waiter_last`) using the existing per-process
`pipe_waiters[]` storage:

- Active FIFO pipes hold one `local_reference_count` pin on their vnode until
  `reader_count == 0 && writer_count == 0 && open_waiter_first == 0`, keeping
  an unlinked-while-open FIFO alive until its final opener/reader/writer exits.
- `OPEN` on a FIFO vnode:
  - rejects `O_DIRECTORY` with `NOT_DIRECTORY`;
  - `O_WRONLY | O_NONBLOCK` returns `MICROS_VFS_RESULT_NO_DEVICE` (`ENXIO`) if
    neither an active reader nor a blocked `O_RDONLY` opener exists;
  - `O_RDONLY | O_NONBLOCK` and `O_RDWR` succeed immediately without blocking;
  - blocking `O_RDONLY` parks on `open_waiter_*` until a writer arrives;
    blocking `O_WRONLY` parks until a reader arrives;
  - arriving opposite-end opens wake matching blocked openers in FIFO order via
    `io->reply_application`, allocating their descriptor and open file.
- `READ` and `WRITE` on any pipe or FIFO honor `MICROS_VFS_OPEN_NONBLOCK`:
  empty read with active writers and full write with active readers return
  `MICROS_VFS_RESULT_AGAIN` immediately instead of parking. EOF (`writer_count
  == 0`) and `BROKEN_PIPE` (`reader_count == 0`) behave identically regardless
  of `O_NONBLOCK`.
- `STAT` and `FSTAT` on named FIFOs report `MICROS_VFS_MODE_FIFO | perms`,
  `count = 0`, and backend node identity (`(position >> 32) != 0`); `FSTAT` on
  anonymous pipes retains `MICROS_VFS_MODE_FIFO | 0600` and local pipe ID.
- Process exit cancels any parked `OPEN`, `READ`, or `WRITE` waiter cleanly and
  reclaims the pipe and its vnode pin when no ends or openers remain.

## Consequences

- Zero kernel changes are required; all new operations run entirely in user
  space over existing IPC and direct grants.
- RAMFS, MFS, and VFS invariants remain verifiable with deterministic ASan/UBSan
  host unit and randomized model tests, plus real RISC-V64 QEMU end-to-end
  tests exercising namespace mutations, unlink-while-open, truncation, `O_APPEND`,
  `O_NONBLOCK`, `fcntl(SETFL)`, `fsync`, and cross-process named FIFO
  rendezvous across `fork` with exact `resources=baseline` restoration.
- Remaining `SOM-12` items after this slice are VFS advisory byte-range locking
  wrappers (`fcntl(F_GETLK/F_SETLK/F_SETLKW)`) and symlink resolution/creation
  wrappers (`symlink`/`readlink`/`lstat`) plus `getcwd`, which layer directly
  on top of this protocol.
