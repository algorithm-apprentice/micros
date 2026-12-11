# ADR-0220: First-Class VFS Character Devices (`/dev`) and Virtual `/proc` Filesystem (`procfs`)

- Status: Accepted
- Date: 2026-12-11

## Context

After [ADR-0219](0219-scaled-mfs-v2-block-cache-and-sdk.md), `micros` provides
a scaled persistent MFS v2 root filesystem (1024 inodes, double-indirect files,
LRU block cache), a 256-vnode O(1) hashed VFS cache, and an on-disk
`/usr/include` SDK. However, VFS only synthesizes console/PTY paths
(`/dev/console`, `/dev/tty`, `/dev/ptmx`, `/dev/pts/<n>`):

1. Standard POSIX byte-sink, zero-source, full-disk, and entropy character
   devices (`/dev/null`, `/dev/zero`, `/dev/full`, `/dev/urandom`,
   `/dev/random`) and browsable `/dev` and `/dev/pts` directories do not exist.
   Shell redirections such as `cmd >/dev/null 2>&1`, `dd if=/dev/zero`, and
   `wordexp()` without `WRDE_SHOWERR` fail or require synthetic fallbacks.
2. There is no `/proc` virtual filesystem exposing live system version, mount
   table, monotonic uptime, processor/architecture info, VFS resource usage,
   or per-process status (`/proc/self`, `/proc/<pid>/status`) through ordinary
   POSIX file operations (`cat`, `ls`, `grep`, `readlink`, `stat`).

## Decision

Extend `servers/vfs/` with a dedicated virtual device and procfs module
(`servers/vfs/vfs_virtual.c`) adding two VFS open-file object kinds with zero
growth to `struct micros_vfs_open_file` (reusing its existing `uint16_t`
object-slot union as `uint16_t special`) and zero ABI changes to
`include/micros/vfs.h`:

1. **First-Class Character Devices (`MICROS_VFS_OBJECT_CHARDEV`)**:
   - `/dev/null` (`0666 | S_IFCHR`): `read()` returns EOF (`0`), `write()`
     discards all bytes and returns `count`.
   - `/dev/zero` (`0666 | S_IFCHR`): `read()` fills `count` zero bytes,
     `write()` discards all bytes and returns `count`.
   - `/dev/full` (`0666 | S_IFCHR`): `read()` fills `count` zero bytes,
     `write()` fails with `MICROS_VFS_RESULT_NO_SPACE` (`ENOSPC`).
   - `/dev/urandom` and `/dev/random` (`0666 | S_IFCHR`): `read()` fills
     `count` bytes from an internal 64-bit SplitMix64/xorshift PRNG mixed with
     monotonic TTY clock ticks, caller PID, and read counter; `write()` mixes
     caller bytes into the PRNG pool and returns `count`.
   - All five devices accept `O_CREAT` and `O_TRUNC` during `open()` (so POSIX
     shell redirections `> /dev/null` succeed cleanly), reject `O_CREAT | O_EXCL`
     with `EEXIST`, reject `O_DIRECTORY` with `ENOTDIR`, reject `O_EXEC` with
     `EACCES`, report `POLLIN | POLLOUT` ready in `poll()`, and return `0` from
     `lseek()`.

2. **Virtual Directories and `/proc` Filesystem (`MICROS_VFS_OBJECT_VIRTUAL`)**:
   - `/dev` (`0755 | S_IFDIR`) lists `.`, `..`, `console`, `tty`, `null`,
     `zero`, `full`, `urandom`, `random`, `ptmx`, and `pts`.
   - `/dev/pts` (`0755 | S_IFDIR`) lists `.`, `..`, and active PTY slave
     indices `0..N-1`.
   - `/proc` (`0555 | S_IFDIR`) lists `.`, `..`, `version`, `mounts`, `uptime`,
     `cpuinfo`, `meminfo`, `self`, and one numeric directory `<pid>` for each
     active process registered with VFS.
   - Read-only virtual regular files (`0444 | S_IFREG`) generated on demand
     without extra IPC or persistent storage:
     - `/proc/version`: OS name, version, architecture, and POSIX/XSI banner.
     - `/proc/mounts`: active root filesystem (`mfs` or `ramfs`), `devfs /dev`,
       and `proc /proc`.
     - `/proc/uptime`: monotonic uptime queried from TTY clock ticks (`sec.cs`).
     - `/proc/cpuinfo`: RISC-V64 ISA/MMU/endianness summary.
     - `/proc/meminfo`: live VFS vnode, open-file, process, pipe, and socket
       counts.
     - `/proc/<pid>` (`0555 | S_IFDIR`) listing `.`, `..`, and `status`.
     - `/proc/<pid>/status` (`0444 | S_IFREG`): authoritative `Pid`, `Pgid`,
       `Sid`, `Uid`, `Gid`, `Umask`, `OpenFds`, and `HasCtty` fields.
   - `/proc/self` (`0777 | S_IFLNK`) resolves to the caller's `semantic_pid`
     for `readlink()`, `lstat()`, `stat()`, `open()`, and `/proc/self/status`
     traversal.
   - Virtual directories support both legacy 80-byte and POSIX variable-length
     `getdents()` plus `lseek(fd, 0, SEEK_SET)` rewind; virtual files support
     `read()`, `lseek()`, `fstat()`, `stat()`, `access()`, `statvfs()`, and
     `poll()`, while write and mutating namespace requests fail closed with
     `ACCESS`/`READ_ONLY`.
   - Existing `/dev/console`, `/dev/tty`, `/dev/ptmx`, and `/dev/pts/<n>` paths
     remain handled by `vfs_console.c` and `vfs_pty.c` without behavioral
     changes.

3. **Full-OS Mountpoint Packaging (`CMakeLists.txt`, `tools/run_qemu_os_full.py`)**:
   - Pre-create `/dev` and `/proc` directories in the MFS root image of
     `build-os-full-image` so `ls /` displays them cleanly as mountpoints.
   - Verify live `/dev/null`, `/dev/zero`, `/dev/urandom`, `/dev/full`,
     `ls /dev`, `cat /proc/version`, `cat /proc/mounts`, `cat /proc/uptime`,
     `cat /proc/self/status`, and `readlink /proc/self` in `test-qemu-os-full`.

## Consequences

- Standard POSIX shell redirections (`>/dev/null 2>&1`), `wordexp()` without
  `WRDE_SHOWERR`, `dd if=/dev/zero`, and `/dev/urandom` consumers work natively
  across both RAMFS and persistent MFS images.
- `/proc` provides standard, zero-overhead live introspection of mounts,
  uptime, VFS objects, and process status via ordinary POSIX utilities.
- `struct micros_vfs_open_file` remains 24 bytes and `micros_vfs_state_validate()`
  enforces canonical invariants for both new object kinds.
