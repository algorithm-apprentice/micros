# ADR-0268: Phase-2 NetBSD libc Evaluation and Staged Self-Authored Userland Retirement

- Status: Accepted
- Date: 2026-12-21
- Refines: ADR-0267, ADR-0215, ADR-0216, ADR-0213, ADR-0196

## Context

[ADR-0267](0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md) established
a two-phase convergence plan for Milestone 21:

1. **Phase 1 (Clang/LLD RV64 `--sysroot` + unmodified upstream/NetBSD userland)**:
   Delivered in Milestones 21.1-21.3 and expanded in Milestone 21.4a. Standard
   upstream Clang/LLD (`tools/micros-rv64-cc`) now cross-compiles unmodified
   `zlib 1.3.1`, `Lua 5.4.7`, `SQLite 3.49.1`, `bmake-20260912`, and **46
   unmodified NetBSD 10 binaries** (`/bin/sh` plus 45 NetBSD 10 core utilities)
   as `RV64IMAC` `LP64` soft-float PIEs against `micros`'s freestanding sysroot
   and boots them natively on a 4-hart QEMU `ext2` root image with zero resource
   leaks (`resources=baseline`).
2. **Phase 2 evaluation & staged retirement (Milestone 21.4)**:
   With unmodified NetBSD userland running cleanly on `micros`, two concrete
   decisions are due:
   - Whether replacing `lib/posix/` internals with NetBSD `src/lib/libc` over
     thin `PM`/`VFS`/`VM` IPC stubs yields a net maintainability and correctness
     win over retaining our audited freestanding `lib/posix/` + `lib/bsd/`
     sysroot.
   - How to retire duplicated frozen `user/posix_*` suites without regressing
     kernel/server integration coverage or the `tools/check_posix_conformance.py`
     contract.

### Empirical Audit of `lib/posix/` + `lib/bsd/` vs NetBSD `src/lib/libc`

Direct measurement of the live repository (`main` + Milestone 21.4a) shows:

| Dimension | Current `lib/posix/` + `lib/bsd/` + `lib/ldso/` | Porting NetBSD `src/lib/libc` |
| --- | --- | --- |
| Codebase footprint | `106` files / `62,011` LOC (`lib/posix/`), `6` files / `2,464` LOC (`lib/bsd/`), `1` file / `337` LOC (`lib/ldso/`) | `~350,000+` LOC across `src/lib/libc`, `src/lib/libm`, `src/lib/libpthread`, `src/lib/libutil` |
| Microkernel IPC coupling | `635` `app_*` references (`211` direct `PM`/`VFS`/`VM` IPC calls); zero kernel syscall ABI translation shim | Requires a full BSD `syscall(2)` compatibility shim translating `kevent`, `sysctl` MIB trees, `ioctl`, `statvfs`, `fcntl`, `sigaltstack`, `lwp_*`, and NetBSD `ucontext_t` into `PM`/`VFS`/`VM` IPC |
| Native host sanitizer coverage | `42` portable `*_core.{c,h}` modules (`23,978` LOC) verified directly under host Clang ASan/UBSan (`122/122` CTests: `116` fast + `6` slow model) | Would require either dropping host ASan/UBSan core unit tests or maintaining a parallel NetBSD host build harness |
| Runtime binary budget | `/lib/ld.so` (`crt0.elf`) holds the entire POSIX.1-2024 + XSI + BSD runtime (`~1,243` exports) in `~107/127` pages (`< 430 KiB`) | NetBSD `libc` + `libm` + `libpthread` + `jemalloc` + `rpc`/`yp`/`hesiod`/`nsdispatch` significantly exceeds the current static `crt0.elf` image ceiling and introduces `soft-fp` / TLS / `r_debug` coupling |
| Empirical BSD compat cost to boot 46 unmodified NetBSD 10 binaries + `bmake-20260912` + zlib/Lua/SQLite | `2,464` LOC in `lib/bsd/` + small standard additions in `include/posix/` (100% ASan/UBSan tested) | Multi-month port and ongoing upstream merge burden before unlocking any additional kernel or driver capability |

### Empirical Audit of Frozen `user/posix_*` Suites

With `/lib/ld.so` decoupled from `user/posix_c17/` into `lib/ldso/ldso_main.c`
(Milestone 21.4a), the frozen `user/posix_*` directories fall cleanly into two
tiers:

- **Stage 1 (Duplicated self-authored compiler and development toolchain,
  `30,787` LOC)**:
  - `user/posix_c17/` (`6` files, `11,932` LOC): custom RV64 C17 compiler,
    superseded by upstream Clang/LLD `--sysroot` (`tools/micros-rv64-cc`).
  - `user/posix_lex_yacc/` (`4` files, `5,242` LOC): custom `lex`/`yacc`
    paired exclusively with on-target `c17` compilation.
  - `user/posix_dev_utils/` (`4` files, `6,038` LOC): custom `make`/`vi`/`ex`,
    where `make` is superseded by unmodified NetBSD `bmake`.
  - `user/posix_lang_utils/` (`6` files, `7,575` LOC): custom `ed`/`bc`/`m4`/
    `gettext`, where `ed` is superseded by unmodified NetBSD `ed`.
- **Stage 2 (Retained temporarily for `test-qemu-os-full-{core,net}` kernel and
  server regression coverage)**:
  - `user/posix_sh/`, `user/posix_utils/`, `user/posix_ext_utils/`,
    `user/posix_base_utils/`: used by the MFS-rooted `test-qemu-os-full`
    scripts while NetBSD 10 already replaces `/bin/sh` + 45 coreutils on the
    `ext2` NetBSD root image.
  - `user/posix_net_utils/`, `user/posix_tool_utils/`, `user/posix_auth_utils/`,
    `user/posix_ssh/`, `user/posix_dbg_utils/`: house `micros`-specific control
    and diagnostic utilities (`/bin/fwctl`, `/bin/wg`, `/bin/ip`, `/bin/cgctl`,
    `/bin/losetup`, `/bin/cryptsetup`, `/bin/mkfs.mfs`, `/bin/fsck.mfs`,
    `/bin/sandbox`, `/bin/perf`, `/bin/vmstat`, `/bin/mdb`, `/bin/strace`,
    `/bin/top`, `/bin/shutdown`, `/bin/reboot`) that test microkernel `/proc`,
    `ptrace`, `pledge`/`unveil`, swap, containers, WireGuard, NAT, and `RS`
    reincarnation.

## Decision

### 1. Retain `lib/posix/` + `lib/bsd/` + `lib/ldso/` as the Phase-2 Sysroot `libc`

Do **not** replace `lib/posix/` internals with NetBSD `src/lib/libc` at this
stage. Keep our audited, ASan/UBSan-verified freestanding `lib/posix/` +
`lib/bsd/` + `lib/ldso/` runtime as the permanent `micros` `--sysroot` C
library, subject to two quantitative revisit triggers:

1. **Bounded BSD compat ceiling**: If porting required unmodified NetBSD
   utilities or `pkgsrc` packages ever pushes `lib/bsd/` past `5,000` LOC (more
   than 2x its current `2,464` LOC), re-evaluate adopting targeted NetBSD `libc`
   submodules (such as `lib/libc/gen` or `lib/libc/stdlib`) rather than
   reimplementing large BSD subsystems.
2. **Dynamic linker separation**: `/lib/ld.so` lives permanently under
   `lib/ldso/ldso_main.c`, owned by the runtime layer independently of any
   retired `user/posix_*` directory.

### 2. Execute Staged Retirement of Frozen `user/posix_*` Suites

1. **Stage 1 (Milestone 21.4b)**:
   - Migrate the small on-target C probes in `tools/run_qemu_os_full.py`
     (`swapdemo`, `cgdemo`, `smpdemo`, `blkdemo`, `sbdemo`, `crasher`,
     `dynapp`/`libbase.so`/`libmid.so`, `sdkapp`, `fpcalc`, `dlhost`/`libplug.so`)
     from on-target `/bin/c17` compilation to host cross-compilation with
     upstream Clang/LLD (`micros-rv64-cc`) so `test-qemu-os-full` exercises real
     Clang/LLD RV64 PIEs and shared libraries directly.
   - Retire and delete `user/posix_c17/`, `user/posix_lex_yacc/`,
     `user/posix_dev_utils/`, and `user/posix_lang_utils/` (`30,787` LOC plus
     their obsolete host tests and CMake/preset entries), and remove the legacy
     `MICROS_C17_BIN01` / `c17_anchor` path from `lib/ldso/ldso_main.c`.
   - Update `docs/conformance/posix-2024-capability-matrix.json` and
     `tools/check_posix_conformance.py` so POSIX Software Development (`SD`) and
     C-Language Development (`CD`) optional groups explicitly reference the
     upstream Clang/LLD `--sysroot` + NetBSD `bmake` deliverables rather than
     the retired custom compiler.
2. **Stage 2 (Post-Milestone 21, optional follow-up)**:
   - Keep `user/posix_{sh,utils,ext_utils,base_utils,net_utils,tool_utils,auth_utils,ssh,dbg_utils}`
     frozen as kernel/server regression fixtures while `test-qemu-os-full`
     continues exercising SMP, swap, containers, networking, and `RS` recovery.
   - Retire `user/posix_sh/`, `user/posix_utils/`, and `user/posix_ext_utils/`
     in a future PR once `test-qemu-os-full` switches its shell and core
     utilities onto the native `ext2` NetBSD 10 root image, leaving only minimal
     `micros`-specific boot/admin/diagnostic utilities (`init`, `ps`, `service`,
     `/proc`-backed control tools).

## Consequences

- **Positive**:
  - Preserves `122/122` host ASan/UBSan CTests (`116` fast + `6` slow model),
    `< 430 KiB` `/lib/ld.so` footprint, `0` forbidden implicit RV64 memory
    libcalls in audited `arch/`/`kernel/`/`servers/`/`lib/virtio/` objects, and
    direct `PM`/`VFS`/`VM` IPC simplicity without absorbing `350k+` LOC of
    monolithic BSD `libc` code.
  - Removes `30,787` LOC of dead custom compiler/lex/yacc/make/ed code in
    Stage 1 while increasing QEMU test fidelity (real Clang/LLD PIEs in
    `test-qemu-os-full`) and cutting QEMU test wall-clock time.
  - Keeps 46 unmodified NetBSD 10 binaries (`/bin/sh` + 45 coreutils) plus
    `bmake-20260912`, `zlib 1.3.1`, `Lua 5.4.7`, and `SQLite 3.49.1`
    continuously verified in GitHub Actions CI on 4-hart QEMU `ext2` root.
- **Trade-offs**:
  - `micros` continues maintaining `lib/posix/` (`62k` LOC) and bounded
    `lib/bsd/` helpers (`2.5k` LOC) as new upstream ports expose minor BSD
    compatibility gaps (bounded by the `5,000` LOC revisit trigger).
  - POSIX optional `CD`/`SD` on-target compilation (`c17`/`lex`/`yacc`) shifts
    to the standard cross-compilation Clang/LLD `--sysroot` + on-target NetBSD
    `bmake` model used by MINIX 3 / NetBSD cross-builds.

## Verification

- `tools/check_docs.py` and `tools/check_posix_conformance.py` pass with
  `ADR-0268` indexed.
- `bsd-compat` host ASan/UBSan CTest exercises all added `lib/bsd/` helpers
  (`lchmod`, `undelete`, `strmode`, `reallocarr`, `setbuffer`, `user_from_uid`,
  `group_from_gid`, `getgrouplist`, `sysctl(CTL_HW, HW_MACHINE_ARCH)`).
- Two-boot 4-hart QEMU `test-qemu-netbsd-userland` compiles and verifies 46
  unmodified NetBSD 10 binaries (`/bin/sh` + 45 coreutils) plus
  `bmake-20260912` on native `ext2` root with `e2fsck -fn` (0 errors) and
  `resources=baseline`.
- `tools/check_no_libcalls.py` reports `0` forbidden implicit memory libcalls.
