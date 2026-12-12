# ADR-0237: `#!` Shebang Execution, Multi-Stage `/etc/rc` Boot Orchestration, and Graceful `/bin/shutdown`

- Status: Accepted
- Date: 2026-12-12

## Context

`micros` ships an 11-service persistent MFS v2 full-POSIX operating system with `RS`-supervised daemons (`syslogd`, `crond`, `sshd`, `httpd`), but lacked three core Unix runtime and lifecycle mechanisms:

1. `execve(2)` only accepted ELF64 binaries and returned `ENOEXEC` on `#!` interpreter scripts, and `execvp(3)` did not fall back to `/bin/sh` on `ENOEXEC` for executable scripts without a shebang.
2. PID 1 (`/sbin/init`) spawned the interactive `/bin/sh` directly without checking for or running a `/etc/rc` multi-stage boot script, and the root filesystem shipped no `/etc/rc`, `/etc/rc.conf`, `/etc/rc.shutdown`, or `/etc/rc.d/*` service control scripts.
3. Power management (`/bin/reboot`, `/bin/poweroff`, `/bin/halt`) had no graceful `/bin/shutdown` orchestrator supporting timed/immediate shutdowns, `-k` dry-run audit notices, syslog alerting, or `/etc/rc.shutdown` reverse-order service teardown prior to `sync()` and `reboot(2)`.

## Decision

1. **Native `#!` shebang dispatch in `execve(2)` and `ENOEXEC` `/bin/sh` fallback in `execvp(3)` and `/bin/sh` (`lib/posix/posix_str.c`, `lib/posix/posix_unistd.c`, `user/posix_sh/psh_exec.c`)**:
   - Add a portable parser `micros_posix_parse_shebang()` (strictly 1-line up to 127 bytes, rejecting embedded NULs, empty interpreters, and truncation without newline when over-length, trimming optional single interpreter argument whitespace).
   - When `micros_application_exec()` returns `MICROS_PM_RESULT_EXECUTABLE` (`ENOEXEC`) in `execve()`, verify execute access (`faccessat(AT_FDCWD, pathname, X_OK, AT_EACCESS)`), open with `O_RDONLY | O_CLOEXEC | O_NONBLOCK`, validate `fstat(fd, &st)` is `S_ISREG`, read its `#!` line (retrying `EINTR`), and perform a single non-recursive `micros_application_exec()` of `{interp, [opt_arg], pathname, argv[1..n-1]}` (respecting `MICROS_SPAWN_ARGUMENT_CAPACITY` / `E2BIG` and never elevating setuid/setgid bits on scripts).
   - In `execvp()` and `user/posix_sh/psh_exec.c`, when `execve()` fails with `ENOEXEC` on an executable file, fall back to executing `/bin/sh` with `{"sh", ["--",] resolved_path, argv[1..n-1]}` (inserting `"--"` if `resolved_path[0] == '-'`) per IEEE Std 1003.1-2024.

2. **PID 1 `/etc/rc` boot phase (`user/init/init_policy.c`)**:
   - Once on the first `micros_init_run_session()` (after `micros_init_checkpoint_baseline()`), probe `/etc/rc` via `micros_application_lstat(client, "/etc/rc", &rc_stat)` (`MICROS_VFS_STAT_NOFOLLOW`).
   - If `/etc/rc` is absent, skip cleanly with zero extra spawns (preserving all minimal RAMFS/MFS test images unchanged).
   - If `/etc/rc` is a root-owned (`uid == 0`), non-group/world-writable (`(mode & 0022) == 0`) regular file, spawn `/bin/sh /etc/rc` with `PATH=/bin:/sbin`, wait for completion, reap orphans, and proceed to spawn the interactive `/bin/sh` (even on non-zero `/etc/rc` exit for single-user recovery). Refuse symlinked, non-root, or group/world-writable `/etc/rc` files without execution.

3. **Declarative `/etc/rc`, `/etc/rc.conf`, `/etc/rc.shutdown`, and `RS`-backed `/etc/rc.d/{syslogd,crond,sshd,httpd}` (`user/rc/*`, `CMakeLists.txt`)**:
   - Ship version-controlled POSIX shell scripts in `user/rc/` installed into the unified MFS root image (`/etc/rc`, `/etc/rc.shutdown`, `/etc/rc.d/{syslogd,crond,sshd,httpd}` with mode `0755`, and `/etc/rc.conf` with mode `0644`).
   - `/etc/rc` loads `/etc/rc.conf` and `/etc/hostname`, writes `/var/run/rc.booted`, and starts enabled `rc.d` services via `/sbin/service up` (`RS`).
   - `/etc/rc.shutdown` stops running `rc.d` services in reverse order (`httpd`, `sshd`, `crond`, `syslogd`) and removes `/var/run/rc.booted`.

4. **Pure-POSIX `/bin/shutdown` utility (`user/posix_tool_utils/tu_sys.c`, `CMakeLists.txt`)**:
   - Add `/bin/shutdown` to `/bin/tutils` (expanding `/bin` from 152 to 153 entries) supporting `shutdown [-h | -H | -p | -r] [-k] [-n] [-q] <now | +m> [message...]`.
   - Enforces root-only execution (`geteuid() == 0`), sanitizes optional broadcast messages, emits an `LOG_AUTH | LOG_ALERT` syslog audit record, sleeps for `+m` minutes when `m > 0` and not `-k`, executes `/etc/rc.shutdown` via `/bin/sh` (refusing symlinks, non-root, or group/world-writable scripts via `lstat()`) unless `-k` or `-n` is specified, calls `sync()`, and invokes `reboot(mode)` (`RB_POWER_OFF`, `RB_HALT_SYSTEM`, or `RB_AUTOBOOT`).

## Consequences

- **Positive**:
  - Enables native `#!` executable scripts across the entire OS (`sh`, `awk`, `sed`, `rc.d/*`, user scripts) and POSIX `execvp()` script fallback.
  - Gives `micros` authentic Unix multi-stage PID-1 boot orchestration, declarative service management backed by `RS`, and audited graceful shutdown teardown.
- **Negative**:
  - Adds one boot-phase process (`sh /etc/rc`) before the interactive shell on images shipping `/etc/rc`, shifting interactive shell PID from 2 to 3 on `os-full`.
- **Verification**:
  - Host ASan/UBSan tests in `posix-libc` (`micros_posix_parse_shebang` edge cases), `init-shell-user` (`/etc/rc` absent/present/untrusted/non-zero/one-shot tests), and `posix-tool-utils` (`/bin/shutdown` flags, permissions, `+m`, `-k`, `-n`, untrusted `/etc/rc.shutdown` refusal, execution ordering, message sanitization).
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying automatic PID-1 `/etc/rc` execution and `/etc/rc.conf` persistence across cold reboot, direct `#!/bin/sh` and `#!/bin/awk -f` `#!` execution plus no-shebang `execvp` fallback, `/etc/rc.d/{syslogd,httpd}` `start|status|restart|stop`, `/etc/rc.shutdown` reverse-order teardown, `/bin/shutdown -k` audit + non-root `EPERM`, and `ls /bin | wc -l == 153`.
