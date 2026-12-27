# ADR-0280: Occam's Razor Simplification Program (Tooling, Filesystem Deduplication, Kernel TCB Slimming, and Userland/Docs Convergence)

- Status: Accepted
- Date: 2026-12-27
- Refines: ADR-0032, ADR-0064, ADR-0065, ADR-0074, ADR-0123, ADR-0147, ADR-0188, ADR-0252, ADR-0258, ADR-0266, ADR-0267, ADR-0268, ADR-0277

## Context

Following Milestone 28 ([ADR-0279](0279-unified-vm-page-cache-and-shared-elf-text.md)),
`micros` delivers the complete 4-hart BKL-free SMP microkernel, adaptive
`Sv39`/`Sv48` paging, `PLIC`/`AIA` + `MSI-X`, pure user-space `MMIO`/`DMA`
drivers, `RS` Live Update and fault recovery, decoupled user-space filesystem
services, unified `VM` page cache with shared ELF `.text`, and unmodified
NetBSD 10 userland + `pkgin` over Clang/LLD `--sysroot`.

An empirical repository audit at `32c8338a` (`1,014,836` lines across `2,726`
tracked files) identified substantial **dual-track transition debt** left behind
by incremental migrations:

1. **Retired change-impact planner & vendored `zlib` submodule (`~94k` LOC)**:
   - `tools/validation_*.py` (`8` files, `6,365` LOC) and
     `tests/host/test_validation_*.py` (`5` files, `4,688` LOC) are no longer
     invoked by `.github/workflows/ci.yml`; their only external consumer is
     `tools/check_posix_conformance.py` reading workflow names already authored
     in `CMakePresets.json`.
   - `third_party/zlib` (`258` files, `83,121` LOC) remains the sole Git
     submodule even though `Lua`, `SQLite`, `bmake`, and `NetBSD 10` are all
     fetched and SHA-256-verified on demand via `ports/upstream.json` and
     `tools/fetch_upstream.py`.
2. **Duplicated filesystem engines (`~16k` LOC)**:
   - Three parallel `ext2` engines (`servers/mfs/ext2_root.c`,
     `servers/vfs/vfs_ext2.c`, `lib/fs/ext2_fs.c`) plus duplicated built-in
     `VFS` backends (`servers/vfs/vfs_vfat.c`, `servers/vfs/vfs_9p.c`)
     alongside `lib/fs/{vfat_fs,p9_fs}.c` keep `servers/vfs/` at `71,042` LOC
     with `37` `#if MICROS_VFS_BUILTIN_SECONDARY_FS` branches.
3. **Production microkernel TCB bloat & preset proliferation**:
   - Eleven whole-table `*_validation.c` / `*_validate.c` scanners (`7,297`
     LOC) remain linked into production `micros` kernel binaries alongside
     over-fragmented thin-wrapper directories (`kernel/diagnostic/` 17 files /
     1,589 LOC; `kernel/tty/` 18 files / 2,298 LOC), `work_observation` hooks,
     and `88` non-CI legacy single-purpose presets out of `114` total workflows
     in `CMakePresets.json`.
4. **Remaining duplicated `user/posix_*` suites (`47,375` LOC), `lib/bsd/`
   ceiling (`4,990 / 5,000` LOC), and historical documentation drift**:
   - Duplicated non-OS userland tools (`posix_ssh`, custom TLS/httpd/rlogind,
     duplicated archivers/compressors, frozen `mdb`/disassembler) remain inside
     multi-call suites alongside small `micros`-native OS control utilities.
   - `lib/bsd/` reached `4,990` LOC (at ADR-0268's `5,000` LOC revisit trigger).
   - Pre-ADR-0147 historical audit ledgers (`91` `docs/research/minix-*` files)
     and retired source-authority docs inflate `docs/` (`483` files, `137.9k`
     LOC) while live status surfaces (`docs/roadmap.md`, `ci.yml`) drifted.

## Decision

Execute a six-phase, green, bisectable **Occam's Razor simplification program**
that removes accidental dual-track complexity without weakening any microkernel
isolation boundary, POSIX/ABI contract, host sanitizer suite, or CI QEMU gate:

- **Phase P0 (Tooling, Upstream Uniformity, and Status Sync)**:
  - Retire `tools/validation_*.py`, `tests/host/test_validation_*.py`, and
    `tests/host/evidence_records.py`; keep `tests/host/source_snapshot.py`
    self-contained; validate POSIX conformance workflows directly against
    `CMakePresets.json`.
  - Migrate `zlib 1.3.1` from the `third_party/zlib` Git submodule to an
    HTTPS SHA-256-verified archive entry in `ports/upstream.json` consumed by
    `tools/fetch_upstream.py`, `cmake/host_tests.cmake`, and
    `tools/build_netbsd_os_image.py`, removing `.gitmodules` and `third_party/`.
  - Sync `docs/roadmap.md`, `docs/development/building.md`,
    `docs/development/ai-native-workflow.md`, and `docs/testing-strategy.md`
    with Milestone 28 and direct-workflow validation.
- **Phase P1 (Single-Source-of-Truth Secondary Filesystems)**:
  - Delete duplicated built-in `servers/vfs/vfs_{ext2,vfat,9p}.c` (`7,216` LOC)
    and `VFS_MOUNT_KIND_{EXT2,VFAT,9P}`, routing minimal RAMFS/host test builds
    (`MICROS_VFS_BUILTIN_SECONDARY_FS=1`) through a thin synchronous `USERFS`
    bridge (`servers/vfs/vfs_builtin_fs.c`) directly over the single-source-of-truth
    `lib/fs/{ext2_fs,vfat_fs,p9_fs}.c` engines (zero bytes in `FULL_OS`).
  - Keep `servers/mfs/ext2_root.c`'s root-FS protocol, O(1) 512-slot LRU block
    cache, open-then-unlink `open_table`, and VM swap pinning decoupled from
    `USERFS` path resolution (with on-disk `ext2` core logic unified in Phase P5).
- **Phase P2 (Microkernel TCB Slimming & Preset Convergence)**:
  - Gate 19 whole-table kernel invariant validators (object/scheduler/endpoint,
    async/filter IPC, grant/grant-ext, frame-ownership, user-address-space,
    PM/VM/TTY/bootstrap control, and PLIC scanners) behind
    `MICROS_ENABLE_KERNEL_VALIDATORS=0` in `FULL_OS` production kernels
    (retaining `1` in all 129 host ASan/UBSan CTests and kernel component
    tests), cutting `~21 KiB` of whole-table scanner code from production
    `micros.elf`.
  - Fold `kernel/diagnostic/panic_history.c` into `panic.c`, delete dead
    `terminal_failure_kernel` / `panic_trace_kernel` stubs (`6` files,
    `~1.0k` LOC), and retire `12` non-CI legacy single-scenario presets plus
    `53` exclusive kernel/QEMU test files (`-12.5k` LOC) while preserving all
    CI gates and POSIX conformance workflows.
- **Phase P3 (Dead Userland Removal, `lib/bsd/` Budget Gate, & Docs Archival)**:
  - Retire dead self-authored `user/posix_tool_utils/tu_{deflate,gzip,tar}.c`
    and `tu_cmd_hostname` (`-4.0k` LOC) already superseded by unmodified
    NetBSD 10 `gzip`/`gunzip`/`zcat`/`tar`/`hostname` (`POSIX-UT-06`) while
    retaining all `micros`-native OS control/diagnostic suites verified by
    `test-qemu-os-full-{core,net,toolchain}`.
  - Enforce ADR-0268's `5,000` LOC ceiling on `lib/bsd/` automatically via
    `tools/check_docs.py` (`check_lib_bsd_budget`) with unit test coverage.
  - Archive `115` completed pre-ADR-0147 historical audit ledgers (`90`
    `docs/research/minix-*.md`) and source-decomposition specs (`25`
    `docs/architecture/*-source-*.md`) under `docs/archive/` (`871` relative
    links rewritten, `tools/check_docs.py` 100% green).
- **Phase P4 (Documentation Occam's Razor)**:
  - Delete `docs/archive/` (`116` files, `41,749` LOC), `48` pre-ADR-0147
    per-PR ceremony logs in `docs/architecture/` (`24,581` LOC), `23` obsolete
    pre-ADR-0147 gap/evidence studies in `docs/research/` (`4,182` LOC), `2`
    already-superseded macOS CI logs in `docs/development/` (`544` LOC), and
    `86` retired pre-ADR-0147 process-ceremony / source-decomposition /
    evidence-protocol ADRs in `docs/adr/` (`16,230` LOC), removing `275`
    obsolete files (`87,286` LOC) while preserving every byte verbatim in Git
    history at commit `655a4c24` and keeping all `194` durable architectural
    ADRs (`0001`-`0050`, `0075`, `0079`-`0081`, `0090`, `0093`, `0095`-`0096`,
    `0145`-`0280`) with monotonic numbering (next ADR `0281`).
  - Streamline `docs/README.md`, `docs/development/building.md`,
    `docs/testing-strategy.md`, `docs/development/ai-native-workflow.md`,
    `docs/architecture/system-overview.md`, and
    `docs/architecture/development-dag.md` so every remaining Markdown document
    in `docs/` reflects the live v2.0 system with zero dead links or retired
    ceremony instructions.
- **Phase P5 (Single-Source-of-Truth On-Disk `ext2` Engine)**:
  - Extract the shared freestanding `ext2` Rev 0/1 volume core into
    `lib/fs/ext2_core.{h,c}` (cached `bgds[]`, 64-bit word bitmap allocator,
    unified iterative direct/single/double/triple-indirect `bmap` with failure
    rollback, batched indirect-tree truncation, inode reclamation, shared data
    read/write, and variable-length directory record operations over caller
    `struct ext2_vol_io` callbacks).
  - Refactor both `servers/mfs/ext2_root.c` (root filesystem over MFS's O(1)
    512-slot LRU page cache, open-then-unlink table, and VM swap pinning) and
    `lib/fs/ext2_fs.c` (`USERFS` path-based `/sbin/ext2fsd` and builtin VFS
    test bridge) onto `lib/fs/ext2_core.c`, removing the last duplicated on-disk
    `ext2` engine (`-525` net LOC across `ext2` sources) while upgrading
    `/sbin/ext2fsd` to triple-indirect support and 64-bit bitmap allocation.

## Non-Negotiable Preservation Rules

- Preserve all microkernel trust boundaries, 7-rank lock-ordered SMP,
  `Sv39`/`Sv48`, `PLIC`/`AIA`, `DEVICE_CONTROL`, `RS` Live Update/recovery,
  unified `VM` page cache, and acyclic IPC topology.
- Retain audited freestanding `lib/posix/` + `lib/ldso/` (`ADR-0268`).
- Retain zero implicit RV64 memory libcalls (`tools/check_no_libcalls.py`),
  full host ASan/UBSan CTest coverage, and all GitHub Actions CI QEMU gates.

## Verification

Each phase ships as an independent, green, bisectable pull request passing
`tools/check_docs.py`, `tools/check_posix_conformance.py`, all host ASan/UBSan
CTests, `tools/run_host_tests.py --tier fast`, all affected RISC-V64 QEMU gates,
full GitHub Actions CI, and independent read-only review.
