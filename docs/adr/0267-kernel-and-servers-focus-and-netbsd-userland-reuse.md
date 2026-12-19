# ADR-0267: MINIX-Style Kernel/Servers Focus and NetBSD Userland Ecosystem Reuse

- Status: Accepted
- Date: 2026-12-19
- Refines: ADR-0081, ADR-0215, ADR-0240, ADR-0258

## Context

In the real MINIX 3 architecture, the OS project focuses its engineering budget
on the microkernel, isolated user-space core OS services (`VM`, `PM`, `VFS`,
`MFS`, `DS`, `RS`, `SCHED`, `TTY`, `BLK`, `NET`), and device drivers, while
reusing the **NetBSD** userland (`sh`, utilities, `bmake`, and `pkgsrc`) and
mature upstream compilers (Clang/GCC) rather than authoring and maintaining a
complete compiler, debugger, SSH suite, and shell/utility ecosystem from
scratch.

During `micros` v1.0 (Milestones 9-14), [ADR-0081](0081-complete-posix-compatible-system-goal.md)
defaulted to independent implementation until an explicit provenance, licensing,
and architecture decision authorized permissively licensed third-party userland
(`ADR-0081`, lines 115-117). Because no provenance ADR was authored at that
stage, `micros` accumulated a large self-authored userland alongside its
microkernel and servers. Empirical audit of `main` (`e89bee9c`, immediately
after completing [ADR-0266](0266-parse-dont-validate-and-defensive-bloat-removal.md)
Phases S0-S4c) shows:

- `kernel/` production code: `269` files, `87,700` LOC (`461` files / `123,648`
  LOC including `kernel/tests/`);
- `servers/` (microkernel OS subsystems): `194` files, `128,625` LOC;
- `lib/posix/` (freestanding POSIX.1-2024 + XSI runtime): `106` files,
  `56,122` LOC;
- `user/` (self-authored userland): `141` files, `102,556` LOC, including a
  custom C compiler (`user/posix_c17/`, `11,978` LOC), custom shell
  (`user/posix_sh/`, `10,103` LOC), custom SSH/SFTP suite (`user/posix_ssh/`,
  `7,611` LOC), and custom debugger/disassembler (`user/posix_dbg_utils/`,
  `7,437` LOC).

The previously planned Milestone 21 would have invested further in custom
userland toolchain engineering (ELF `.o` emission, linear-scan `-O2` register
allocation, and `<stdatomic.h>` in `/bin/c17`, plus DWARF `.debug_info` parsing
in `/bin/mdb`). From first principles, that direction delivers negative leverage
for an operating-system kernel project:

1. Time spent optimizing a private C compiler or debugger subtracts directly
   from core OS problems (SMP concurrency, BKL removal, asynchronous VFS,
   physical bus/storage/NIC drivers, and fault isolation).
2. Running self-authored userland only tests our own assumptions; cross-compiling
   and running **unmodified external BSD userland** over standard Clang/LLD is a
   much stronger proof of kernel/service POSIX and ELF ABI soundness.

Empirical audit of `main` also identifies two concrete OS-layer physical
ceilings that must be lifted before a real BSD root filesystem can run cleanly:

1. **Root filesystem capacity and filename ceiling**: root `/` is fixed to
   `MFS v2` with `MICROS_MFS_INODE_CAPACITY = 1024` and
   `MICROS_MFS_NAME_MAX = 56` (`include/micros/mfs.h:11,34`), and VFS enforces
   `MICROS_VFS_NAME_MAX = 60` (`include/micros/vfs.h:63`). Real BSD root trees
   and upstream C packages require far more than `1,024` inodes and POSIX
   `255`-byte filenames. Our interoperable Rev 0/1 `ext2` read/write VFS backend
   ([ADR-0262](0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md)) already
   passes Linux `e2fsck -fn` and can serve as a native `root=ext2` filesystem.
2. **SMP concurrency ceiling**: the kernel still serializes blocking IPC,
   faults, and several syscalls under the remaining Big Kernel Lock, PLIC IRQs
   route to a single hart, and `VFS` allows only one blocking operation in
   flight (`MICROS_VFS_PENDING_OPERATION_CAPACITY = 1`,
   `servers/vfs/vfs_core.h:41`).

## Decision

Realign `micros` v2.0 explicitly with the **MINIX 3 ownership model**: keep all
active engineering focused on the **microkernel, core user-space OS servers, and
device drivers**, freeze self-authored userland/toolchain expansion, and reuse
the **NetBSD** userland ecosystem compiled with upstream **Clang/LLD**.

### 1. Ownership and Provenance Boundary

- **Core independently authored OS (`micros` owned, zero copied upstream OS
  source)**:
  - `kernel/` (supervisor microkernel mechanisms);
  - `servers/` (`VM`, `PM`, `VFS`, `MFS`, `BLK`, `NET`, `TTY`, `DS`, `RS`,
    `SCHED`, `RAMFS`);
  - user-space hardware drivers (`lib/virtio/`, `user/drivers/`, and future
    PCIe/NVMe/SoC drivers);
  - minimal runtime / ABI sysroot glue (`include/micros/`, `lib/application/`,
    `include/posix/`, `lib/posix/`, `/lib/crt0.elf`, `/lib/ld.so`).
  - Copying MINIX, Linux, or BSD kernel or server source into `kernel/` or
    `servers/` remains a permanent non-goal.
- **Permissively licensed third-party BSD userland (`NetBSD`)**:
  - Exercises the explicit provenance pathway reserved in `ADR-0081`.
  - **NetBSD** is selected over FreeBSD and OpenBSD because NetBSD is the only
    BSD whose userland and cross-OS package system (`pkgsrc` / `bmake`) are
    historically proven over a MINIX 3 microkernel, provide mature RISC-V64
    support, and avoid deep monolithic-kernel coupling (`capsicum`/`libxo` in
    FreeBSD; `pinsyscalls`/`mimmutable`/kernel-coupled `sysctl` in OpenBSD).
  - External NetBSD and upstream C userland sources must remain strictly
    segregated from `kernel/` and `servers/` (built via reproducible external
    source manifests/recipes or isolated third-party ports directories with
    explicit BSD-2-Clause / BSD-3-Clause license attribution).

### 2. Immediate Freeze and Staged Retirement of Self-Authored `user/posix_*`

- **Freeze immediately**: stop adding features to `user/posix_*`, including
  `user/posix_c17` (custom C compiler) and `user/posix_dbg_utils` (custom
  debugger/disassembler). Only minimal maintenance fixes needed to keep existing
  regression gates green are permitted.
- **Do not delete prematurely**: retain existing `user/posix_*` targets and
  `test-qemu-os-full-{core,net,toolchain}` as our end-to-end kernel/server
  regression harness while executing BKL removal (Milestone 20) and `ext2` root
  + physical drivers (Milestone 19), so kernel concurrency and storage changes
  are verified against an unchanged userland baseline.
- **Staged retirement (Milestone 21+)**: once unmodified NetBSD userland boots
  natively on `ext2` root and covers the kernel/server integration assertions,
  retire duplicated self-authored `user/posix_*` suites in bisectable PRs,
  leaving only minimal `micros`-specific boot/diagnostic helpers and probes.

### 3. Two-Phase Sysroot / `libc` Convergence

- **Phase 1 (Milestone 21: Clang/LLD RV64 Sysroot + NetBSD Userland)**:
  - Export a standard cross-compilation Clang/LLD `--sysroot` backed by our
    already-verified `include/posix/` + `lib/posix/` + `/lib/crt0.elf` +
    `/lib/ld.so` on the locked `RV64IMAC` `LP64` soft-float ABI
    ([ADR-0259](0259-lock-rv64imac-lp64-soft-float-abi.md)), avoiding a multi-month
    libc rewrite before booting the first NetBSD binary.
  - Add only the small, bounded BSD compatibility header/helper surface needed
    by NetBSD utilities (`<sys/cdefs.h>`, `<sys/queue.h>`, `<err.h>`,
    `<fts.h>`, `strlcpy`/`strlcat`/`asprintf`/`getprogname`, etc.).
  - Cross-compile and boot unmodified **NetBSD userland** (`sh`, core
    utilities, `bmake`, etc.) plus unmodified upstream C packages (`zlib`,
    `Lua 5.4`, `SQLite 3`) with upstream **Clang/LLD** onto a native `ext2`
    root filesystem on 4-hart QEMU.
- **Phase 2 (Optional future evaluation)**:
  - Once NetBSD userland runs cleanly on `micros`, evaluate whether replacing
    `lib/posix/` internals with NetBSD `libc` over thin `PM`/`VFS`/`VM` IPC
    stubs (full MINIX 3 convergence) provides a net maintainability win over
    keeping our audited freestanding sysroot.

### 4. Revised v2.0 Dependency Order (`M16 -> M17 -> M18 -> ADR-0266 -> M20 -> M19 -> M21`)

1. **Milestone 20 first** (BKL-free SMP microkernel, per-hart PLIC IRQ routing,
   and asynchronous multi-pending `VFS` `1 -> 32`):
   - Executes directly on the freshly simplified `ADR-0266` `kernel/` and
     `servers/vfs/` codebase while keeping userland constant (isolating
     concurrency regressions cleanly).
   - Ensures every new Milestone 19 physical hardware driver (`NVMe`,
     `sifive,spi0`, `cdns,macb`) is born BKL-free with per-hart IRQ routing and
     asynchronous VFS rather than written twice.
2. **Milestone 19 second** (native `ext2` root boot + `VFS_NAME_MAX` lifted to
   `255`, plus pure user-space `PCIe ECAM`/`NVMe` and SiFive `sifive_u`
   `SPI-SD` + `Cadence GEM` drivers):
   - Eliminates the `1024`-inode / `60`-byte-name `MFS` root ceiling so a full
     NetBSD root filesystem fits cleanly on a standard Linux-interoperable
     `ext2` image, while delivering real non-VirtIO bus and board drivers.
3. **Milestone 21 third** (standard Clang/LLD RV64 `--sysroot`, NetBSD userland
   boot on `ext2` root, upstream `zlib`/`Lua 5.4`/`SQLite 3` compiled with
   Clang/LLD, and staged retirement of duplicated `user/posix_*` suites).

## Consequences

- **Positive**: Engineering effort returns 100% to microkernel OS fundamentals
  (lock-free/fine-grained SMP, async VFS, real hardware drivers, real `ext2`
  root) while gaining a battle-tested NetBSD userland and upstream Clang/LLD
  toolchain instead of maintaining a private compiler and 100k+ LOC of custom
  userland tools.
- **Trade-offs**: Existing `user/posix_*` targets remain temporarily in-tree as
  frozen regression baselines until Milestone 21 replaces their integration
  coverage with NetBSD userland gates. Adding BSD compatibility headers to the
  sysroot must preserve strict `tools/check_posix_conformance.py` discipline
  for pure-POSIX conformance probes.

## Alternatives Considered

### Continue expanding `/bin/c17` and `/bin/mdb` in Milestone 21

Rejected. Building a production optimizing compiler and DWARF debugger from
scratch diverts major effort away from kernel and microkernel-server
engineering and contradicts the MINIX 3 model of reusing mature external
toolchains and BSD userland.

### Delete `user/posix_*` immediately before NetBSD userland boots

Rejected. Removing `user/posix_*` ahead of Milestones 20 and 19 would destroy
end-to-end 4-hart SMP, swap, container, networking, and 5-service `RS` recovery
regression coverage right before removing the Big Kernel Lock and introducing
native `ext2` root boot.

### Replace `lib/posix/` with NetBSD `libc` before booting NetBSD utilities

Rejected as Phase 1. Rewriting an already-verified, ASan/UBSan-tested
POSIX.1-2024 + XSI libc before lifting the `ext2` root ceiling and running the
first NetBSD binaries introduces high upfront churn with delayed feedback;
Phase 2 preserves the option after NetBSD userland is already running.

## Verification

- `tools/check_docs.py` and `tools/check_posix_conformance.py` pass with
  `ADR-0267` indexed and `docs/roadmap.md`, `README.md`, and `AGENTS.md`
  synchronized.
- Subsequent implementation milestones (M20, M19, M21) each ship with their own
  native ASan/UBSan unit/model tests, RISC-V64 QEMU gates, zero-leak
  `resources=baseline` checks, and independent review.
