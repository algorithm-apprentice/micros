# ADR-0234: Production System Operations Daemons (`syslogd`, `crond`, `crontab`), `/var/run/log` `syslog(3)` Transport, and `logger` Integration

- Status: Accepted
- Date: 2026-12-12

## Context

Through [ADR-0228](0228-live-rs-self-healing-service-supervision.md) and [ADR-0231](0231-chacha20-csprng-and-modern-ssh2-suite.md)-[ADR-0233](0233-pure-posix-sftp-v3-and-scp.md), `micros` gained self-healing service supervision (`RS` + `/sbin/service`) and a complete modern encrypted networking triad (SSH-2, TLS 1.3/HTTPS, and SFTP v3/SCP). However, `lib/posix/posix_syslog.c` and `/bin/logger` still wrote directly to flat `/tmp/syslog` files with no centralized logging daemon, facility/severity routing, or log rotation, and the OS lacked a scheduled job daemon (`crond`) and user crontab manager (`crontab`).

## Decision

1. **Live `AF_UNIX` `SOCK_DGRAM` `/var/run/log` transport in `lib/posix/posix_syslog.c` and `/bin/logger`**:
   - When `MICROS_SYSLOG_PATH` is not explicitly set (and ignoring both `MICROS_SYSLOG_PATH` and `MICROS_SYSLOG_SOCK` in setuid/setgid processes), `syslog(3)` first attempts to transmit the RFC 3164 `<PRI>ident[pid]: message` datagram over a nonblocking `AF_UNIX` `SOCK_DGRAM` socket (`O_CLOEXEC`, `MSG_NOSIGNAL`) to `MICROS_SYSLOG_SOCK` or `/var/run/log`, with automatic `EBADF`/`ENOTSOCK` descriptor recovery.
   - If the daemon socket is absent or unavailable, `syslog(3)` falls back cleanly to the existing regular-file backing (`/tmp/syslog`, opened with `O_NOFOLLOW` and `S_ISREG` verification) so standalone tests and early boot remain 100% compatible.
   - Extend `/bin/logger` (`user/posix_base_utils/bu_sys.c`) with standard `-t tag` and `-p facility.level` flags and route through `openlog`/`syslog`/`closelog` when `MICROS_LOG_FILE` is not set.

2. **Pure-POSIX centralized logging daemon (`/bin/syslogd`, `user/posix_tool_utils/tu_syslogd.c`)**:
   - Binds an `AF_UNIX` `SOCK_DGRAM` socket at `/var/run/log` (or `-s <path>`, refusing symlinks/non-sockets via `lstat` before stale-socket unlink, using `umask(0111)` around `bind()` to create `0666` atomically without a post-bind `chmod` race), ignoring 0-byte datagrams, with randomized `O_EXCL | O_NOFOLLOW` PID file (`-P`), `SIGHUP` configuration reload + log reopen, and clean `SIGTERM`/`SIGINT` cleanup.
   - Parses `/etc/syslog.conf` (or `-f <conf>`) facility/severity selector rules (`*.*`, `auth,authpriv.*`, `cron.*`, `daemon.*`, `user.*`, `kern.*`, `local0..7.*`, severities `emerg..debug` and `.none` target suppression), sanitizes control characters to prevent log/terminal injection, prefixes UTC timestamp and `/etc/hostname`, opens targets with `O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC` (`0640`), and performs atomic size-based rotation (`-R <max_bytes>`, renaming non-empty `<log>` to `<log>.1`).

3. **Pure-POSIX scheduled job daemon & crontab utility (`/bin/crond`, `/bin/crontab`, `user/posix_tool_utils/tu_cron.c`)**:
   - Implement a full 5-field Vixie/POSIX cron schedule parser (`minute hour dom mon dow` with `*`, ranges `a-b` including `0-7`/`fri-sun`, steps `*/n` and `a-b/n`, lists, month/day names, `@reboot`/`@hourly`/`@daily`/`@midnight`/`@weekly`/`@monthly`/`@yearly`, and exact `dom`/`dow` union semantics when both are restricted).
   - `/bin/crontab`: supports `-u user` (root-only, validated against `passwd`), `-l`, `-r`, `<file>`/`-`, and `-c <spooldir>` (default `/var/spool/cron/crontabs`), strictly validating bounded inputs (`<= 32768` bytes, `<= 64` entries, `< 511`-byte lines, no NUL bytes) before atomically installing `0600` per-user crontabs via randomized `O_CREAT | O_EXCL | O_NOFOLLOW`, checked `fchown()`, and `rename()`.
   - `/bin/crond`: scans per-user crontabs under `<spooldir>` using `O_RDONLY | O_NOFOLLOW` + `fstat` (`S_ISREG`, `st_nlink == 1`, `(mode & 0077) == 0`, `st_uid == acct.uid`), skips locked `/etc/shadow` accounts (fail-closed for root), enforces bounded concurrent jobs (`CROND_MAX_JOBS = 8`), clamps supplementary groups to `sysconf(_SC_NGROUPS_MAX)`, drops privileges per user via `setsid` + `/dev/null` stdio + `setgroups` + `setgid` + `setuid` with post-drop UID/GID verification and explicit `execve("/bin/sh", ..., envp)` sanitized environment, emits nonblocking execution audit records to `/var/run/log`, reaps zombies, and supports `-1` (single deterministic evaluation pass with optional `-T <unix_ts>`) and `-b` (`@reboot`).

4. **Unified OS filesystem layout (`CMakeLists.txt`)**:
   - Seed `/var/log`, `/var/run`, `/var/spool/cron/crontabs`, and `/etc/syslog.conf` (`auth,authpriv.* /var/log/auth.log`, `cron.* /var/log/cron.log`, `*.* /var/log/messages`).
   - Add `/bin/syslogd`, `/bin/crond`, and `/bin/crontab` hardlinks to `/bin/tutils` (expanding `/bin` from 146 to 149 entries).

## Consequences

- **Positive**:
  - Replaces ad-hoc flat log writes with real `AF_UNIX` `SOCK_DGRAM` centralized logging, facility routing, log rotation, and `SIGHUP` reload under `RS` supervision.
  - Adds multi-user privilege-dropped scheduled job execution (`crond` + `crontab`) integrated end-to-end with `syslogd`.
- **Negative**:
  - Adds two pure-POSIX C modules to `/bin/tutils` and standard `/var/{log,run,spool}` directories on the 8 MiB MFS v2 image.
- **Verification**:
  - `posix-tool-utils` host ASan/UBSan suite covering `syslogd` config parsing, facility/severity routing, `.none` suppression, 0-byte datagram resilience, atomic `0666` socket mode, control-char sanitization, size-based `.1` log rotation, live `SIGHUP` rule reload, symlink refusal, cron expression parser/matcher edge cases (including `dom`/`dow` union, `0-7`/`fri-sun`, steps, ranges, `@reboot`, invalid syntax rejection), `crontab` atomic install/list/remove/validation, and `crond` execution (hardlink/permission/locked-account/overlong-line rejection, clean `execve` environment, `syslogd` audit delivery).
  - `posix-base-utils` host ASan/UBSan suite verifying `/bin/logger` `-t` / `-p` parsing and error handling.
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying `RS`-supervised `syslogd` (with `/var/run/syslogd.pid`), `syslog(3)` `/var/run/log` `AF_UNIX` `SOCK_DGRAM` delivery (`logger -t ... -p auth.warn` -> `/var/log/auth.log` + `/var/log/messages`) AND `/tmp/syslog` file fallback when `syslogd` is stopped, `crontab` + `crond -1` running as `alice` with `/var/log/cron.log` audit trail persisted across cold reboot, and `ls /bin | wc -l == 149`.
