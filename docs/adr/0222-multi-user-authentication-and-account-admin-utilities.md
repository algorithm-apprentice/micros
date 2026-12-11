# ADR-0222: Multi-User Authentication, Shadow Passwords, and Account Administration (`/bin/autils`)

- Status: Accepted
- Date: 2026-12-11

## Context

`micros` already implements the full kernel, `PM`, `VFS`, `MFS v2`, and POSIX
libc foundations required for multi-user operation:

- Process credentials (`ruid`, `euid`, `suid`, `rgid`, `egid`, `sgid`,
  supplementary groups `setgroups()`/`getgroups()`) and `S_ISUID`/`S_ISGID`
  execution in `PM` and `VFS` ([ADR-0162](0162-posix-credentials-permissions-and-access-control.md)).
- VFS discretionary access control (`vfs_cred_check_permission`, sticky-bit
  deletion checks `vfs_cred_sticky_allows_delete`), persistent `07777` permission
  bits on MFS v2 ([ADR-0219](0219-scaled-mfs-v2-block-cache-and-sdk.md)), and
  `/dev/urandom` entropy ([ADR-0220](0220-vfs-character-devices-and-procfs.md)).
- FIPS 180-4 SHA-256 salted `$5$` `crypt()` ([ADR-0217](0217-full-xsi-xopen-unix-closure.md)),
  `termios` `ECHO` control ([ADR-0168](0168-posix-termios-noncanonical-modes-and-ptys.md)),
  and `<pwd.h>`/`<grp.h>` database parsing ([ADR-0167](0167-posix-locale-regex-glob-databases-and-sysconf.md)).

However, the unified OS image ships only a single placeholder `root:x:0:0:...`
entry in `/etc/passwd`, lacks `/etc/shadow` (`0600`) and sticky `/tmp` (`1777`),
and has no userland tools to create accounts, set or verify passwords, or switch
user identities across privilege boundaries.

## Decision

1. **Shadow Password Separation and Multi-User MFS Root Modes**:
   - Extend `tools/generate_mfs_root_image.py` with `--set-mode <path>=<octal>`
     (validating `0000..7777` while preserving file-type bits).
   - Seed the unified OS MFS root with:
     - `/etc/shadow` (mode `0600`, root-owned, initial locked entry
       `root:!:0:0:99999:7:::`), keeping `/etc/passwd` world-readable (`0644`)
       with `"x"` in the password field;
     - `/home` (mode `0755`);
     - `/tmp` and `/var/tmp` (mode `1777`, world-writable sticky directories);
     - `/bin/autils` (mode `4755`, setuid-root) with hardlinks `/bin/login`,
       `/bin/passwd`, `/bin/su`, `/bin/useradd`, `/bin/userdel`, and
       `/bin/groupadd`.

2. **Pure-POSIX Authentication & Account Administration Suite (`/bin/autils`, `user/posix_auth_utils/`, `POSIX-UT-11`)**:
   - Author a pure standard POSIX C17 multi-call binary (zero project-private
     headers, zero `__micros__` branches, audited by
     `tools/check_posix_conformance.py`):
     - **Hardcoded production database paths**: `/etc/passwd`, `/etc/shadow`,
       `/etc/group` (never configurable via environment variables under
       setuid-root).
     - **Cryptographic password handling**: generate 16-character radix-64
       salts from `/dev/urandom`, hash via FIPS 180-4 SHA-256 `$5$` `crypt()`,
       compare hashes in constant time, reject locked (`!`/`*`) or empty hashes,
       and scrub plaintext buffers with `volatile` writes before release.
     - **Byte-by-byte password input**: read password lines byte-by-byte with
       `read()` (disabling `termios` `ECHO` and prompting on interactive TTYs,
       and never over-reading buffered pipe bytes intended for a spawned shell).
     - **Atomic, umask-independent updates**: create temp files in `/etc` with
       `O_EXCL` + explicit `fchmod()` (`0600` for `/etc/shadow`, `0644` for
       `/etc/passwd` and `/etc/group`) before atomic `rename()`.
     - **Strict privilege enforcement**:
       - `useradd`, `userdel`, `groupadd`, `login`: require real UID
         `getuid() == 0` (rejecting non-root callers even under setuid-root
         `/bin/autils`).
       - `passwd [-l|-u|-S] [user]`: root (`getuid() == 0`) may change, lock,
         unlock, or inspect any account; non-root callers may only change their
         own password after verifying their current password via `crypt()`.
       - `su [-|-l] [-s shell] [-c command] [user]`: root switches directly;
         non-root callers must verify the target user's password via `crypt()`
         (and cannot override `-s` shell); both drop supplementary groups,
         primary GID, and UID (`setgroups` -> `setgid` -> `setuid`) in strict
         fail-closed order before `execv()`.
       - `login [-f] [-p] [user]`: authenticates via `crypt()` (unless `-f`),
         drops credentials fail-closed, resets environment (unless `-p`),
         `chdir()`s to `pw_dir`, and `execv()`s the user's shell.
   - Register `user/posix_auth_utils` in `pure_posix_targets` and `POSIX-UT-11`
     in `docs/conformance/posix-2024-capability-matrix.json`.

3. **Verification**:
   - Native host ASan/UBSan CTest `posix-auth-utils`
     (`tests/host/posix_auth_utils_test.c`) verifying `groupadd`, `useradd`,
     `userdel`, `passwd` (`-l`/`-u`/`-S`, self-change, mismatch, injection
     rejection), `$5$` SHA-256 `crypt()` verification, and `su`/`login`
     authentication paths.
   - Host Python tests for `--set-mode` in `tools/generate_mfs_root_image.py`.
   - Live 4-hart RISC-V64 QEMU verification (`test-qemu-os-full` across two
     cold boots): create group `dev` and user `alice` with `/home/alice`, set
     password with `passwd`, verify non-root privilege drop via `su - alice`,
     verify `0600` `/etc/shadow` `EACCES` denial and non-root `useradd` denial,
     verify non-root self-service `passwd` change and setuid `su root` password
     authentication (wrong password denied, correct password succeeds), verify
     account/shadow/home persistence across cold reboot, verify `login alice`
     authentication + shell execution, and verify `passwd -l/-u/-S` and
     `userdel -r`.

## Consequences

- `micros` ships 124 commands under `/bin` across 12 pure-POSIX suites and
  supports genuine multi-user accounts, `0600` shadow passwords, setuid-root
  `passwd`/`su`, and sticky `/tmp` persistence across reboots on 4-hart RISC-V64.
