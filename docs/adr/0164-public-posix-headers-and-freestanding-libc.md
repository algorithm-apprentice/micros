# ADR-0164: Public POSIX Headers and Freestanding POSIX libc

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 9 (POSIX System Interfaces, Slice 10, `SOM-17`)
- Related:
  [ADR-0155](0155-dynamic-vm-regions-and-user-page-faults.md),
  [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md),
  [ADR-0157](0157-transactional-exec-image-replacement.md),
  [ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md),
  [ADR-0159](0159-vfs-namespace-mutations-and-named-fifos.md),
  [ADR-0160](0160-posix-signals-and-asynchronous-delivery.md),
  [ADR-0161](0161-process-groups-sessions-and-job-control.md),
  [ADR-0162](0162-posix-credentials-permissions-and-access-control.md),
  [ADR-0163](0163-posix-clocks-sleeps-and-interval-timers.md)

## Context

After [ADR-0155](0155-dynamic-vm-regions-and-user-page-faults.md) through
[ADR-0163](0163-posix-clocks-sleeps-and-interval-timers.md), `micros` exposes
complete microkernel-backed implementations for dynamic VM, POSIX descriptors,
pipes, named FIFOs, namespace mutations, transactional `exec`, copy-on-write
`fork`, asynchronous signals, process groups/sessions/job control, credentials
and discretionary access control, and clocks/sleeps/interval timers. However,
user applications still program against project-private `micros/*.h` clients
and `micros_application_main()` instead of standard POSIX headers, `errno`,
and `main(int argc, char *argv[])` (`SOM-17`).

Delivering an independently authored, freestanding C17 public POSIX header set
and libc layer over the stable service client ABI unlocks unchanged POSIX C
applications and sets the foundation for Milestone 10 (POSIX shell and
mandatory utilities).

## Decision

### 1. Public Header Surface (`include/posix/`)

Provide standards-visible POSIX.1-2024 headers in `include/posix/`, added to
POSIX application builds via `-isystem include/posix` alongside Clang's
freestanding compiler headers (`<stddef.h>`, `<stdint.h>`, `<stdbool.h>`,
`<stdarg.h>`):

- `<errno.h>`, `<limits.h>`, `<inttypes.h>`, `<assert.h>`, `<ctype.h>`,
  `<string.h>`, `<strings.h>`, `<stdlib.h>`, `<stdio.h>`
- `<sys/types.h>`, `<sys/stat.h>`, `<sys/wait.h>`, `<sys/mman.h>`,
  `<sys/time.h>`
- `<unistd.h>`, `<fcntl.h>`, `<signal.h>`, `<time.h>`, `<dirent.h>`

### 2. Freestanding Runtime Adapter and Service Client Layer (`lib/posix/`)

- `lib/posix/posix_crt.c` provides `micros_application_main(argc, argv, envp)`
  (preserving the existing application ELF policy without modifying
  `tools/application_elf_policy.py` or kernel/VM loaders), initializes
  `environ`, `errno`, and `stdin`/`stdout`/`stderr`, invokes standard C
  `main(argc, argv)`, runs `atexit` handlers in LIFO order, flushes `stdio`
  streams, and exits via `_exit()`.
- Error mapping (`lib/posix/posix_err.c`) performs exhaustive `-Wswitch`
  translation from `micros_pm_result`, `micros_vfs_result`,
  `micros_vm_user_result`, and `micros_application_client_error` to standard
  `errno` values (`ENOENT`, `EACCES`, `EEXIST`, `EBADF`, `EINVAL`, `EINTR`,
  `ENOTTY`, `EPIPE`, `ECHILD`, `ESRCH`, `ENOTDIR`, `EISDIR`, `ENOTEMPTY`,
  `EPERM`, `ENOMEM`, `EAGAIN`, `ENOSPC`, `ERANGE`, `EIO`, `ENOSYS`).
- Portable libc cores (`posix_alloc.c`, `posix_fmt.c`, `posix_str.c`,
  `posix_err.c`) are decoupled from target syscalls so they are verified on the
  host with ASan/UBSan (including randomized allocator stress testing for
  splitting, coalescing, `realloc`, `calloc` overflow, and complete page
  reclamation via `munmap`).
- Target wrappers (`posix_unistd.c`, `posix_fcntl.c`, `posix_stat.c`,
  `posix_wait.c`, `posix_signal.c`, `posix_time.c`, `posix_mman.c`,
  `posix_stdio.c`, `posix_dirent.c`) translate standard POSIX APIs onto the
  existing `lib/application/` client wrappers:
  - `sigaction` routes through a single C17-strict dispatch trampoline that
    saves/restores `errno`, supports both `sa_handler` and `SA_SIGINFO`, and
    explicitly rejects unsupported `SA_RESTART` with `EINVAL`;
  - `malloc`/`calloc`/`realloc`/`free` allocate 16-byte-aligned blocks over
    `mmap`/`munmap` anonymous pages and unmap empty chunks;
  - `stdio` provides buffered `FILE` streams (`stdin`, `stdout`, `stderr`,
    `fopen`/`fdopen`/`fclose`/`fflush`/`fread`/`fwrite`/`fgets`/`fseek`/
    `ftell`/`printf`/`fprintf`/`snprintf`/`dprintf`/`perror`);
  - `execvp`/`execlp` resolve `PATH` from `environ`; `getppid` queries PM's
    authoritative live process snapshot; `isatty` checks `S_ISCHR` via `fstat`.

### 3. Build Integration and Verification

- Add `micros_add_posix_application(target output_name ...)` in
  `CMakeLists.txt` with `-ffunction-sections -fdata-sections -Wl,--gc-sections`
  so POSIX applications link cleanly within the 15-page application ELF image
  budget while using dynamic `mmap` for heap allocations.
- Verify portable libc cores with host ASan/UBSan `posix-libc` CTest and verify
  an unchanged standard POSIX C program (`tests/qemu/posix_libc_probe.c`, zero
  `micros/*.h` includes) end-to-end on RISC-V64 QEMU `virt` via
  `test-qemu-posix-libc` with exact `resources=baseline` teardown.

## Consequences

- Unchanged standard POSIX C applications compile and execute natively on
  `micros` without project-private headers or runtime entry points.
- Milestone 10 POSIX shell (`SOM-18`) and mandatory utilities (`SOM-19`) can be
  authored directly against the public `include/posix/` headers and
  `lib/posix/` library.
- Remaining deferred libc families (threads `pthread_*`, sockets, locale/regex/
  `pwd`/`grp` databases) will extend `include/posix/` and `lib/posix/` as their
  underlying services (`SOM-08`, `SOM-16`, `SOM-20`) land.
