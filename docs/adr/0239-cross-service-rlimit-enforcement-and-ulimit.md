# ADR-0239: Cross-Service POSIX Resource Limit Enforcement (`RLIMIT_NOFILE`, `RLIMIT_FSIZE`, `RLIMIT_AS`, `RLIMIT_DATA`, `RLIMIT_CPU`), `SIGXFSZ`/`SIGXCPU`, `/proc/<pid>/limits`, and `/bin/sh` `ulimit`

- Status: Accepted
- Date: 2026-12-13

## Context

`micros` implemented `getrlimit(2)` and `setrlimit(2)` in `PM` under [ADR-0183](0183-process-tracing-resource-usage-and-core-dumps.md) for `RLIMIT_CORE`, `RLIMIT_NOFILE`, `RLIMIT_STACK`, and `RLIMIT_AS`. However, only `RLIMIT_CORE` was actively enforced (during `PM` core-dump emission):

1. `RLIMIT_NOFILE` was stored in `PM` but never synchronized to `VFS`, so `open()`, `pipe()`, `dup()`, `dup2()`, `fcntl(F_DUPFD*)`, `socket()`, `socketpair()`, `accept()`, and `recvmsg(SCM_RIGHTS)` ignored lowered soft descriptor limits.
2. `RLIMIT_AS` was stored in `PM` but never synchronized to `VM`, so `mmap()` ignored lowered virtual address-space limits.
3. Three mandatory POSIX.1-2024 `<sys/resource.h>` resources (`RLIMIT_FSIZE`, `RLIMIT_DATA`, `RLIMIT_CPU`) and their companion signals (`SIGXFSZ`, `SIGXCPU`) were absent.
4. Operators lacked both live `/proc/<pid>/limits` inspection and the POSIX `/bin/sh` `ulimit` builtin.

## Decision

1. **Complete all seven POSIX.1-2024 `RLIMIT_*` resources and add `SIGXCPU`/`SIGXFSZ` (`include/micros/signal.h`, `include/posix/signal.h`, `include/micros/pm.h`, `include/posix/sys/resource.h`, `lib/posix/`)**:
   - Define `MICROS_SIGXCPU = 24` (`SIGXCPU = 24`) and `MICROS_SIGXFSZ = 25` (`SIGXFSZ = 25`), both with default action terminate + core dump (`micros_signal_default_generates_core`), and register `"XCPU"` / `"XFSZ"` in `sig2str()`, `str2sig()`, `strsignal()`, and `/bin/sh` (`user/posix_sh/psh_jobs.c`).
   - Define `MICROS_PM_RLIMIT_FSIZE = 4` (`RLIMIT_FSIZE`), `MICROS_PM_RLIMIT_DATA = 5` (`RLIMIT_DATA`), and `MICROS_PM_RLIMIT_CPU = 6` (`RLIMIT_CPU`), all defaulting to `RLIM_INFINITY` (`UINT64_MAX`) on `init` and inherited across `fork`, `spawn`, and `exec`.
   - Extend `struct micros_pm_process_ext` with `rlim_fsize_{cur,max}`, `rlim_data_{cur,max}`, `rlim_cpu_{cur,max}`, and `rlim_cpu_warn_count`, preserving zero unnamed padding.

2. **Acyclic `PM -> VFS` and `PM -> VM` synchronization (`include/micros/vfs.h`, `include/micros/vm_service.h`, `servers/pm/`)**:
   - Add `MICROS_VFS_CONTROL_SYNC_RLIMIT = 19` (`args[0] = (endpoint << 32) | resource`, `args[1] = rlim_cur`, `args[2] = rlim_max`) and `MICROS_VFS_RESULT_FILE_TOO_LARGE = -56` (mapped to `EFBIG`).
   - Add `MICROS_VM_CONTROL_SYNC_RLIMIT = 9` (`args[0] = endpoint`, `args[1] = rlim_as_cur`, `args[2] = rlim_data_cur`).
   - On `MICROS_PM_RLIMIT_SET`, `PM` synchronizes the updated limit to `VFS` (for all seven resources, keeping enforcement and `/proc/<pid>/limits` authoritative without any `VFS -> PM` IPC) and to `VM` (for `RLIMIT_AS` and `RLIMIT_DATA`) before committing the `PM` record. On `spawn`, `PM` synchronizes non-default `RLIMIT_AS`/`RLIMIT_DATA` to `VM` for the frozen child before activation (closing any SMP race window, and `VM` resets limits on `ABORT_LOAD`); on `fork` and `exec`, `VFS` and `VM` natively inherit or preserve limits with zero extra IPCs.

3. **Authoritative `VFS` enforcement (`RLIMIT_NOFILE`, `RLIMIT_FSIZE`) and `/proc/<pid>/limits` (`servers/vfs/`)**:
   - `VFS` maintains a per-process 7-resource limit table (`state->process_rlimits[slot][MICROS_PM_RLIMIT_COUNT]`, leaving `struct micros_vfs_process_record` unchanged and validated in `micros_vfs_state_validate()`), initialized on `attach_console`/`init`, inherited on `fork`/`spawn`, preserved across `exec`, and cleared on exit.
   - `vfs_find_free_descriptor()` bounds allocation to `state->process_rlimits[slot][MICROS_PM_RLIMIT_NOFILE].cur`, enforcing `RLIMIT_NOFILE` across `open`/`openat`, `pipe`/`pipe2`, `dup`/`fcntl(F_DUPFD*)`, `socket`, `socketpair`, `accept`, FIFO opens/wakeups, and `recvmsg(SCM_RIGHTS)` (`MSG_CTRUNC`), returning `MICROS_VFS_RESULT_DESCRIPTOR_LIMIT` (`EMFILE`) for descriptor exhaustion and `MICROS_VFS_RESULT_OPEN_FILE_LIMIT` (`ENFILE`) for open-file table exhaustion. `dup2`/`dup3` rejects `target >= rlim_nofile_cur` with `MICROS_VFS_RESULT_DESCRIPTOR` (`EBADF`), and `F_DUPFD*` rejects `arg >= rlim_nofile_cur` (including `arg == 0` when `rlim_nofile_cur == 0`) with `MICROS_VFS_RESULT_RANGE` (`EINVAL`). Already-open descriptors `>= rlim_nofile_cur` remain usable and closeable.
   - `vfs_io_handle_regular_write()` and `map_io_pwrite()` (user `pwrite(2)`) enforce `RLIMIT_FSIZE`: writes starting at or above `rlim_fsize_cur` fail with `MICROS_VFS_RESULT_FILE_TOO_LARGE` (`EFBIG`); writes straddling `rlim_fsize_cur` are clamped to `rlim_fsize_cur - write_offset` per POSIX.1-2024. `truncate(2)` and `ftruncate(2)` reject target lengths exceeding `rlim_fsize_cur` with `MICROS_VFS_RESULT_FILE_TOO_LARGE`. In `lib/posix/posix_unistd.c`, `MICROS_VFS_RESULT_FILE_TOO_LARGE` synchronously raises `SIGXFSZ` before returning `-1` with `errno = EFBIG` (matching the existing `SIGPIPE` pattern).
   - Expose `/proc/<pid>/limits` (and `/proc/self/limits`, listed alongside `status` in `/proc/<pid>/`) in standard tabular format (`Limit`, `Soft Limit`, `Hard Limit`, `Units`).

4. **Authoritative `O(1)` `VM` enforcement (`RLIMIT_AS`, `RLIMIT_DATA`) (`servers/vm/`)**:
   - Track incremental `virtual_page_count` and `private_anon_page_count` on `struct micros_vm_process_dynamic` across insert, remove, split, and tail shrink (verified by `micros_vm_region_store_validate()`).
   - Enforce `RLIMIT_AS` (static ELF/stack pages + dynamic virtual pages minus any `MAP_FIXED_REPLACE` overlap) and `RLIMIT_DATA` (private anonymous dynamic pages minus any `MAP_FIXED_REPLACE` overlap) in `handle_mmap()` before destructive unmap, returning `MICROS_VM_USER_RESULT_NO_SPACE` (`ENOMEM`).

5. **Authoritative `PM` enforcement (`RLIMIT_CPU`) (`servers/pm/pm_coordinator_timer.c`)**:
   - Extend `PM`'s periodic CPU-watch sweep (shared with `ITIMER_VIRTUAL`/`ITIMER_PROF`) to monitor every running process with a finite `RLIMIT_CPU` soft or hard limit: deliver `SIGKILL` when `utime_ns + stime_ns` exceeds `rlim_cpu_max`, and deliver `SIGXCPU` once per second starting at `rlim_cpu_cur` while incrementing `rlim_cpu_warn_count`.

6. **POSIX `/bin/sh` `ulimit` builtin (`user/posix_sh/psh_builtins.c`)**:
   - Add the `ulimit [-H|-S] [-a|-c|-d|-f|-n|-s|-t|-v] [limit]` shell builtin supporting soft/hard selection, `"unlimited"`, `"soft"`, `"hard"`, POSIX 512-byte blocks (`-f`, `-c`), 1024-byte KiB (`-d`, `-s`, `-v`), seconds (`-t`), descriptor counts (`-n`), and `-a` full listing.

## Consequences

- **Positive**:
  - Closes the cross-service resource isolation gap: all seven POSIX.1-2024 `RLIMIT_*` resources are now real, kernel/service-enforced boundaries across `PM`, `VFS`, and `VM`, observable via `/proc/<pid>/limits` and configurable via `/bin/sh`'s `ulimit` builtin.
  - Preserves the strict acyclic IPC hierarchy (`PM -> VFS`, `PM -> VM`) and `O(1)` `VM` hot-path accounting.
- **Negative**:
  - Adds `56` bytes per process slot to `struct micros_pm_process_ext` (`3584` bytes total in `PM`), `112` bytes per process slot to `struct micros_vfs_state` (`7168` bytes total in `VFS`), and `24` bytes per process slot to `struct micros_vm_process_dynamic`.
- **Verification**:
  - Host ASan/UBSan suites: `pm-protocol`, `pm-coordinator-exit-wait` (all 7 resources, `PM -> VFS`/`PM -> VM` sync, `RLIMIT_CPU` `SIGXCPU`/`SIGKILL`), `vfs-core` & `vfs-model` (`RLIMIT_NOFILE`, `RLIMIT_FSIZE` partial-write clamp + `EFBIG`, `/proc/<pid>/limits`, `fork`/`spawn`/`exec`), `vm-region` & `vm-dynamic` (`RLIMIT_AS`, `RLIMIT_DATA`, `MAP_FIXED_REPLACE`, `fork`/`exec` inheritance, store invariants), `posix-issue8` (`SIGXCPU`/`SIGXFSZ`), and `posix-shell` (`ulimit`).
  - Real RISC-V64 4-hart QEMU verification: `test-qemu-os-full` (two-boot `ulimit`, `/proc/self/limits`, subshell `EMFILE`, `RLIMIT_FSIZE` `EFBIG`/`SIGXFSZ`, `RLIMIT_AS`/`RLIMIT_DATA` `ENOMEM`, `RLIMIT_CPU` `SIGXCPU`), `test-qemu-ptrace-coredump`, `test-qemu-posix-shell`, `test-qemu-vfs-posix`, and `test-qemu-vm-fault`.
