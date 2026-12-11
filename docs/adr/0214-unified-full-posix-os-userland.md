# ADR-0214: Unified Full-POSIX Persistent-MFS OS Userland

- Status: Accepted
- Date: 2026-12-11
- Deciders: micros architecture
- Tags: full-os, posix, mfs, hardlinks, shell, userland

## Context

`ADR-0207` introduced the unified 8-service RISC-V64 OS image
(`build-os-full-image` / `test-qemu-os-full`) combining 4-hart SMP
(`ADR-0204`), 1:1 kernel-scheduled `<pthread.h>` (`ADR-0205`), VirtIO-Net
dual-stack TCP/IPv4/IPv6/RAW/DNS (`ADR-0206`), lifted ELF/spawn limits, and a
4 MiB persistent MFS root filesystem.

However, `build-os-full-image` still booted the minimal v0.1 demo shell
(`user/shell/shell.c`, which rejects `/bin/sh -c`) and only packaged v0.1
`echo`/`cat`/`ls`/`ps` plus a pre-staged `/bin/dutils` (`ADR-0213`). The
complete IEEE Std 1003.1-2024 shell (`user/posix_sh/`, `POSIX-SH-01`) and all
five pure-POSIX multi-call utility suites (`/bin/putils`, `/bin/xutils`,
`/bin/butils`, `/bin/lutils`, `/bin/dutils`, totaling 95 external applets) were
verified only in isolated single-hart RAMFS QEMU tests and were not unified
into the bootable persistent-MFS OS disk image.

## Decision

Unify the complete POSIX.1-2024 userland into `build-os-full-image` and
`test-qemu-os-full` on the 4 MiB persistent MFS root filesystem:

1. **MFS root image hardlink packaging (`tools/generate_mfs_root_image.py`)**:
   - Extend `generate_mfs_root_image.py` (`build_image` and CLI) with
     `--add-hardlink <link>=<target>` and
     `--add-hardlinks <target>=<link1>,<link2>,...`.
   - Enforce POSIX hardlink invariants at image generation time: target must
     exist and be a regular file (never a directory), link paths must be valid
     non-duplicate absolute paths, parent directories are created/validated
     within `INODE_COUNT`, directory size stays within the 32-block MFS limit,
     and each target inode's on-disk `nlink` equals the exact total directory
     reference count so `servers/mfs/mfs_recovery.c` validates clean mounts
     and crash recovery without repair churn.

2. **Full-POSIX `/bin/sh` and multi-call utility hardlinks in `MICROS_BUILD_FULL_OS`**:
   - Build `/bin/sh` in `MICROS_BUILD_FULL_OS` from `user/posix_sh/`
     (`POSIX-SH-01`, compiled with `-Oz -mno-outline`) instead of the legacy
     v0.1 demo shell.
   - Keep the intermediate RAMFS seed compact (`init`, `sh`, `ps`, `/etc/motd`)
     while packaging all five pure-POSIX multi-call ELF suites directly into
     the 4 MiB MFS disk image:
     - `/bin/putils` (`user/posix_utils/`, 30 core utilities)
     - `/bin/xutils` (`user/posix_ext_utils/`, 6 extended utilities)
     - `/bin/butils` (`user/posix_base_utils/`, 48 base utilities)
     - `/bin/lutils` (`user/posix_lang_utils/`, 8 language/message utilities)
     - `/bin/dutils` (`user/posix_dev_utils/`, 3 development/editor utilities)
   - Create `/bin/<applet>` hardlinks for all 95 multi-call applets pointing to
     their owning suite inode so every standard POSIX command (`ls`, `cat`,
     `cp`, `mv`, `rm`, `mkdir`, `grep`, `sed`, `awk`, `find`, `sort`, `wc`,
     `diff`, `patch`, `pax`, `ed`, `bc`, `m4`, `make`, `vi`, `ex`, `uname`,
     `df`, `du`, `printf`, `expr`, `date`, etc.) is directly executable via
     `PATH=/bin` with zero extra file-data blocks and ~25/128 total inodes
     used (~700 KiB total binary footprint out of 4 MiB).
   - Populate standard POSIX directories and configuration files on the MFS
     root: `/persist`, `/tmp`, `/usr/bin`, `/var/tmp`, `/etc/resolv.conf`,
     `/etc/passwd`, `/etc/group`, `/etc/hostname`, and `/etc/profile`.

3. **End-to-End 4-Hart SMP + Persistent-MFS + VirtIO-Net Verification (`test-qemu-os-full`)**:
   - Upgrade `tools/run_qemu_os_full.py` and `tests/qemu/init_shell_protocol.h`
     so `test-qemu-os-full` boots the unified OS image twice across cold reboot
     on 4 harts with VirtIO-Net and verifies all 7 POSIX userland suites
     together with SMP, networking, and persistence:
     - Boot 1: `/bin/sh` pipelines/redirections/builtins, `/bin/uname`
       (`butils`), `/sbin/osfulltest boot1` (4-hart SMP `pthread`, large ELF,
       28x24 spawn, persistent MFS `mmap`/`msync`, VirtIO-Net IPv4/IPv6/DNS),
       `make` (`dutils`) executing `/bin/sh -c` recipes invoking `sed` and `awk`
       (`xutils`) onto `/persist`, `ex` (`dutils`) editing the built file on
       `/persist`, `bc` (`lutils`), multi-block `/bin` enumeration via
       `ls /bin | wc -l` (`putils`), `ps`, and clean exit with
       `resources=baseline`.
     - Boot 2 (cold reboot on the mutated MFS disk): `/bin/uname`,
       `/sbin/osfulltest boot2` (persisted binary check + TCP echo), verifying
       the `make`/`sed`/`awk`/`ex` build artifact persisted across reboot via
       `cat` (`putils`) and `make -q` (persisted mtime check), `find /etc` +
       `sort` (`xutils` + `putils`), `bc` (`lutils`), `ls /bin | wc -l`
       (`putils`), `ps`, and clean exit with `resources=baseline`.

## Consequences

- `build-os-full-image` is now a self-contained, bootable 4-hart SMP +
  persistent-MFS + VirtIO-Net POSIX.1-2024 operating system shipping `/bin/sh`,
  `/bin/ps`, and all 95 external POSIX utilities as direct `/bin/<cmd>`
  executables.
- Multi-block MFS directories (104 entries spanning 2 blocks in `/bin`) and
  high-fanout hardlinks (`nlink` up to 49) are exercised and crash-recovery
  validated on every `test-qemu-os-full` run.
- Existing single-hart v0.1 (`test-qemu-shell`, `test-qemu-mfs-root`) and
  per-suite POSIX conformance gates remain unchanged and independent.
