# ADR-0274: NetBSD/MINIX 3-Compatible Binary Package Management (`pkg_*` and `pkgin`)

- Status: Accepted
- Date: 2026-12-22
- Refines: ADR-0267, ADR-0268, ADR-0273

## Context

Milestones 22 through 25.1 delivered a standalone native `ext2` `micros` OS with
unmodified NetBSD 10 interactive `/bin/sh`, 78 `/bin` coreutils, `bmake`,
`/lib/libterminfo.so.2` + `/usr/share/misc/terminfo.cdb`, `/lib/libcurses.so.9`,
`/lib/libbz2.so.1`, `/usr/bin/vi` (`nvi`), `/usr/bin/mandoc` (`man`), and 20
`/usr/bin` terminal/developer utilities, alongside all MINIX 3 microkernel,
control-plane (`RS` SEF Live Update, `MIB`, `PCI`), driver (`NVMe`, `AHCI`,
`e1000`, `xHCI`, `FB`, `INPUT`, multi-VT), and decoupled user-space filesystem
services (`iso9660d`, `memfsd`, `ext2fsd`).

To complete MINIX 3 userland ecosystem parity (Phase 3, Milestone 25.2), `micros`
needs a real binary package manager (`pkg_create`, `pkg_add`, `pkg_info`,
`pkg_delete`, `pkg_admin`, and `pkgin`) capable of creating, verifying,
installing, upgrading, auditing, and removing `.tgz` binary packages both
locally and over live HTTP/HTTPS repositories.

Direct inspection of NetBSD 10 `external/bsd/pkg_install` shows that its
upstream build hard-links OpenSSL (`libssl`, `libcrypto`), `libarchive`,
`libfetch`, `libnetpgpverify`, `liblzma`, `libbz2`, and `libpthread`
(~800k LOC of external dependencies). Pulling those dependencies into our
`64 MiB` root image solely to unpack gzipped tar archives would violate our
minimalism, build-time, and security-surface goals.

## Decision

1. **Interoperable NetBSD `pkgsrc` / MINIX 3 layout and metadata formats**:
   - Install prefix: `/usr/pkg` (`/usr/pkg/bin`, `/usr/pkg/lib`, `/usr/pkg/share`),
     added to full-OS `PATH` (`/bin:/sbin:/usr/bin:/usr/pkg/bin`) in
     `user/init/init_policy.c` and `/etc/profile` while preserving `PATH=/bin`
     on the single-hart v0.1 shell baseline.
   - Package database: `/var/db/pkg/<pkgbase>-<version>/` storing `+CONTENTS`,
     `+COMMENT`, `+DESC`, `+BUILD_INFO`, `+REQUIRED_BY`, and `+AUTOMATIC`,
     serialized by an advisory `flock(2)` lock at `/var/db/pkg/.pkg.lock`.
   - Repository metadata cache: `/var/db/pkgin/pkg_summary` (NetBSD
     `pkg_summary(5)` format, plain or `.gz`) and `/var/db/pkgin/cache/*.tgz`.
   - Package tools live at `/sbin/pkg` hardlinked as `/sbin/pkg_create`,
     `/sbin/pkg_add`, `/sbin/pkg_info`, `/sbin/pkg_delete`, `/sbin/pkg_admin`,
     and `/sbin/pkgin`, cross-compiled via `micros-rv64-cc` as an `RV64IMAC`
     soft-float PIE linked against unmodified `/lib/libz.so.1`.
   - Preserves zero kernel/syscall changes, `VFS <= 512` pages, `ld.so <= 127`
     pages, `lib/bsd/*.c < 5,000` LOC, `/usr/include = 108`, `/bin = 169`, and
     `/etc = 18` (`pkgin` reads repository URLs from `-R`, `PKG_REPOS`, or
     `/var/db/pkgin/repositories.conf`).

2. **In-process Parse-Don't-Validate `.tgz` engine (`lib/pkg/pkg_core.h`, `lib/pkg/pkg_internal.h`, `lib/pkg/pkg_archive.c`, `lib/pkg/pkg_db.c`)**:
   - Streams gzip-compressed POSIX `ustar` archives directly in-process via
     `libz.so.1` (`gzopen`/`gzread`/`gzwrite`) and FIPS 180-4 SHA-256 with zero
     shell invocations (`system`/`popen`).
   - Enforces strict archive invariants before touching `<prefix>`: rejects
     absolute paths, `..`, backslashes, NUL bytes, duplicate paths, special
     device/FIFO entries, setuid/setgid bits, symlink/hardlink escapes outside
     `@cwd`, truncated headers, undeclared payload files, and SHA-256 mismatches.
   - Implements NetBSD Dewey version comparison (`1.2 < 1.10`, `alpha < beta < rc`,
     `nbN` revisions) and compound constraint matching (`>=`, `>`, `<=`, `<`,
     `==`, `!=`, `*`).
   - Stages installs into a private temporary directory under `<prefix>`,
     validates dependencies (`@pkgdep`), conflicts (`@pkgcfl`), and file
     ownership, and performs transactional rollback (including restoring backed
     up files during `-u` upgrades) on any mid-install error.
   - Enforces root-only (`geteuid() == 0`) mutation on system `/var/db/pkg` and
     `/usr/pkg` while permitting unprivileged read-only queries (`pkg_info`,
     `pkg_admin check`, `pkgin avail/search/list`) and custom `-K`/`-p` user
     prefixes.

3. **Remote HTTP/HTTPS repository client (`pkgin`)**:
   - Supports `file://`, `http://`, and `https://` (TLS 1.3 via safe
     `fork()` + `execv("/bin/httpget", ...)`, zero shell).
   - Performs cycle-checked topological dependency resolution (`pkgin install`),
     reverse-dependency-preserving upgrades (`pkgin upgrade`), dependency-safe
     removal (`pkgin remove`), and orphan cleanup (`pkgin autoremove`),
     verifying `FILE_SHA256` on every downloaded `.tgz` before extraction.

## Verification

- Native host ASan/UBSan CTest `pkg-core` (`tests/host/pkg_test.c`) exercising
  Dewey version comparisons, archive creation/extraction, adversarial path
  traversal & symlink escape & SHA-256 tamper rejection, atomic staging and
  rollback, dependency/conflict/upgrade/autoremove solver, and `pkg_admin check`.
- Two-boot 4-hart QEMU end-to-end gate `test-qemu-pkg` (`tools/run_qemu_pkg.py`)
  serving real cross-compiled unmodified upstream `.tgz` packages (`libsqlite3-3.49.1`,
  `sqlite3-3.49.1`, `lua-5.4.7`, `zlib-tools-1.3.1`, `pkgdemo-1.0`/`2.0`, and
  tampered `pkgbad-1.0`) over live `RS`-supervised HTTP and CA-verified TLS 1.3
  HTTPS `/bin/httpd`, verifying `pkgin update/avail/search/install/upgrade/remove/autoremove`,
  `pkg_create/add/info/delete/admin check`, non-root `EPERM`, tamper rejection,
  cold-reboot persistence, `e2fsck -fn` 0 errors, and `resources=baseline`.
