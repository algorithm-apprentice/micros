# ADR-0229: Modern Unix Essentials (`/bin/tar`, `/bin/sha256sum`, `/bin/base64`, `/bin/free`, `/bin/reboot`/`poweroff`/`halt`) and Live Physical Memory Telemetry

- Status: Accepted
- Date: 2026-12-12
- Deciders: `micros` maintainers
- Related:
  - [ADR-0184](0184-production-shutdown-and-reboot-policy.md)
  - [ADR-0185](0185-load-accounting-and-system-inspection.md)
  - [ADR-0221](0221-binary-toolchain-archives-and-shared-libraries.md)
  - [ADR-0226](0226-gzip-deflate-and-shell-line-editing.md)
  - [ADR-0228](0228-live-rs-self-healing-service-supervision.md)

## Context

With 4-hart SMP, full POSIX.1-2024 + XSI conformance, native self-hosting C17
with all 79 `/usr/include` headers, RFC 1951/1952 `gzip`/`gunzip`/`zcat`,
multi-user authentication, network daemons (`httpd`, `rlogind`), and live
self-healing service supervision (`/sbin/service`), `micros` is now an
interactive multi-core self-hosting microkernel OS.

However, two practical daily-driver gaps remained:

1. **Real physical memory reporting in `sysinfo(2)`**: `lib/posix/posix_sysinfo.c`
   set `si.mem_unit = 4096` but left `si.totalram = 0` and `si.freeram = 0`
   because `struct micros_load_info` did not yet carry the kernel frame
   allocator's `managed_frame_count` and `free_frame_count`.
2. **Everyday modern Unix CLI utilities**: `/bin` lacked `tar` (with native
   `-z` gzip compression/extraction), `sha256sum`, `base64`, `free`, and
   `reboot`/`poweroff`/`halt` CLI frontends over `lib/posix/posix_reboot.c`.

## Decision

1. **ABI-Compatible Live Physical Memory Telemetry (Zero New Syscalls)**:
   - Repurpose `reserved1[0..1]` in `struct micros_load_info`
     (`include/micros/load_info.h`, preserving `sizeof == 256` and
     `offsetof(history) == 128`) as `uint64_t total_frames;` and
     `uint64_t free_frames;`.
   - Populate `info.total_frames` and `info.free_frames` from
     `ownership->allocator->managed_frame_count` and `free_frame_count` in both
     `kernel/pm/pm_control_syscall_trace.c` (`MICROS_PM_CONTROL_QUERY_LOAD`) and
     `kernel/scheduler/sched_control_syscall.c` (`MICROS_SCHED_CONTROL_QUERY_LOAD`).
   - Populate `info->totalram = (unsigned long)li.total_frames;` and
     `info->freeram = (unsigned long)li.free_frames;` in
     `lib/posix/posix_sysinfo.c` (`sysinfo()`).
   - Keep the microkernel IPC call graph strictly acyclic: `/bin/free` reads
     physical RAM via `sysinfo()` (`App -> PM -> kernel`) and optionally reads
     VFS counters from `/proc/meminfo` (`App -> VFS`), without adding any
     `VFS -> PM` edge.

2. **Pure-POSIX Modern Unix Essentials in `/bin/tutils` (`user/posix_tool_utils/`)**:
   Add seven pure standard POSIX C17 applets (zero `micros/*.h` includes, zero
   `__micros__` guards, `-Wframe-larger-than=768`) hardlinked into `/bin`
   (expanding `/bin` from 129 to 136 commands):
   - **`/bin/tar` (`user/posix_tool_utils/tu_tar.c`)**:
     - USTAR + PAX extended headers (`'x'`/`'g'`, arbitrarily long paths and
       linkpaths > 255 bytes) + GNU `'L'`/`'K'` read compatibility.
     - Operations `-c`/`-x`/`-t` (including classic bare BSD flag clusters such
       as `tar czf`), `-f ARCHIVE` (or `-`/omitted for stdin/stdout), `-z`
       native streaming gzip via `tu_gzip_compress()`/`tu_gzip_decompress()`
       plus automatic gzip magic (`0x1f 0x8b`) detection on `-x`/`-t`, `-v`,
       `-p`, `-h`, `-k`, `-C DIR`, `--strip-components=N`, regular files,
       directories, symlinks, hardlinks, permissions, and mtimes.
     - Fail-closed extraction security: strips leading `/`/`./`, rejects `..`
       components in paths and hardlink targets, and validates via `lstat()`
       that parent directories are real directories rather than symlinks.
   - **`/bin/sha256sum` (`user/posix_tool_utils/tu_sha256.c`)**:
     - FIPS 180-4 SHA-256 hashing over files and stdin (`-`), `-b`/`-t` modes,
       and `-c`/`--check` verification with `-q`/`--quiet`, `-s`/`--status`,
       and `-w`/`--warn`.
   - **`/bin/base64` (`user/posix_tool_utils/tu_base64.c`)**:
     - RFC 4648 Base64 encoding (`-w COLS`, default 76, `0` disables wrapping)
       and strict decoding (`-d`, `-i` ignore garbage) over files and stdin.
   - **`/bin/free` (`user/posix_tool_utils/tu_sys.c`)**:
     - Displays live kernel physical memory (`Mem:` total/used/free, `Swap:`,
       optional `Total:` with `-t`, optional `VFS:` summary from `/proc/meminfo`
       with `-v`) in `-b`/`-k`/`-m`/`-g`/`-h` units using `sysinfo(2)`.
   - **`/bin/reboot`, `/bin/poweroff`, `/bin/halt` (`user/posix_tool_utils/tu_sys.c`)**:
     - Mode `0755` (non-setuid; kernel/PM enforces `euid == 0` with `EPERM` for
       unprivileged callers) wrappers over `<sys/reboot.h>` `reboot()` and
       `sync()`, supporting `-f` (`RB_NOSYNC` immediate shutdown), `-n` (no
       `sync()`), and `-p` (`RB_POWER_OFF`).

## Verification

- Host ASan/UBSan/LSan unit tests:
  - `load-accounting`: verifies `struct micros_load_info` ABI offsets
    (`total_frames` at 96, `free_frames` at 104, `sizeof == 256`).
  - `posix-tool-utils`: verifies FIPS 180-4 SHA-256 vectors (including the
    1,000,000-byte `'a'` vector) and `-c`/`-q`/`-s` verification, RFC 4648
    Base64 vectors + wrapping + strict malformed rejection + `-i`, `tar`
    USTAR/PAX >260-char paths, `-czf`/`-xzf`/`-tzf`, auto-gzip detection,
    `-C`, `--strip-components`, hardlinks, symlinks, and `..` traversal
    rejection, `free` unit formatting, and `reboot`/`poweroff`/`halt` flags and
    `EPERM` handling via injectable hooks.
- QEMU verification:
  - `test-qemu-sysinfo`: asserts live `total_frames > 0`, `0 < free_frames <= total_frames`,
    and `sysinfo()` `totalram`/`freeram` match live kernel frame counts.
  - `test-qemu-shutdown`: verifies live OpenSBI cold reboot and poweroff.
  - 4-hart two-boot `test-qemu-os-full`: exercises `tar -czf`/`-tzf`/`-xzf`/
    auto-gzip `-xf`/stdin-stdout pipe, `sha256sum` + `-c` across cold reboot,
    `base64` encode/decode, live `free -k`/`-m -t`/`-h -v`, non-root `alice`
    `EPERM` denial on `reboot`/`poweroff`/`halt`, and `ls /bin | wc -l == 136`.

## Consequences

- `micros` exposes real physical RAM usage through standard `sysinfo(2)` and
  `/bin/free` with zero new syscalls and zero ABI break.
- The 86 KiB `/bin/tutils` multi-call binary now delivers 14 pure-POSIX
  toolchain, compression, archive, checksum, encoding, memory, and power
  control utilities (136 total `/bin` commands).
