# ADR-0259: Permanent Lock of the `RV64IMAC` `LP64` Soft-Float ABI for `micros` v1.x

- Status: Accepted
- Date: 2026-12-16
- Owners: `micros` maintainers
- Related:
  - [ADR-0001](0001-target-platform.md)
  - [ADR-0190](0190-posix-math-fenv-and-ieee754-softfp.md)
  - [ADR-0225](0225-c17-ieee754-floating-point-and-math-exports.md)
  - [ADR-0244](0244-chacha20-aslr-pie-executables-and-dynamic-linker.md)
  - [ADR-0256](0256-c17-rv64-struct-abi-bitfields-initializers-and-peephole-opt.md)
  - [ADR-0257](0257-c17-dwarf-debug-line-and-mdb-source-debugging.md)
  - [ADR-0258](0258-c17-stage2-self-hosting-and-third-party-zlib-ecosystem.md)

## Context

Milestone 14.4 requires an explicit, durable architectural decision between:

1. **Implementing hardware RISC-V `F`/`D` FPU context switching**
   (`RV64IMAFDC` / `-mabi=lp64d`, `sstatus.FS` lazy or eager save/restore)
   across the kernel, `PM`, `VFS`, `VM`, libc, `/lib/ld.so`, `/bin/c17`, and
   `/bin/mdb`; or
2. **Permanently locking `RV64IMAC` (`-march=rv64imac_zicsr_zifencei -mabi=lp64`)
   soft-float ABI** as the canonical `micros` v1.x ABI and closing every
   build-time and runtime ELF ABI enforcement gap.

Empirical audit of the live `micros` codebase reveals why an explicit decision
and defense-in-depth enforcement are required:

- **Complete IEEE-754 compliance already exists on `RV64IMAC` `LP64`**:
  - `ADR-0190` delivers a pure-integer IEEE-754 binary32/binary64 soft-float
    engine (`lib/posix/posix_softfp_core.c`, `posix_softfp.c`), per-thread
    `<fenv.h>` rounding/exception state (`posix_fenv.c`), mandatory `<math.h>`
    (`posix_math.c`), and pure-integer float formatting/parsing
    (`posix_fpfmt_core.c`), verified differentially against the host x86_64
    hardware FPU and glibc `libm`.
  - `ADR-0225` and `ADR-0256` deliver full `LP64` soft-float and RISC-V psABI
    struct/union codegen in `/bin/c17`, exporting all 42 compiler-rt soft-float
    helpers and `<math.h>` symbols through `/lib/crt0.elf` and `/lib/ld.so`.
  - `ADR-0258` proves native 3-stage `/bin/c17` self-hosting and unmodified
    upstream `zlib 1.3.1` compilation and execution natively on `RV64IMAC`
    `LP64`.
- **Cost of switching to `RV64IMAFDC` / `LP64D` outweighs benefits for v1.x**:
  - `LP64D` is a **breaking binary ABI change** (passing/returning `float`,
    `double`, and floating-point aggregates in `fa0..fa7` instead of `a0..a7`).
  - It doubles `struct micros_user_context` (`264 -> 528` bytes across every
    kernel thread slot), requires either eager 264-byte FPU save/restore on
    every trap/context switch or SMP lazy-FPU ownership tracking with
    cross-hart IPI flush before migration/`fork`/`ptrace`/`exit`, and forces
    simultaneous ABI changes across `arch/riscv64/{trap,user_entry,scheduler}.S`,
    `kernel/execution/user_execution_validation.c`, `lib/posix/posix_setjmp.S`,
    `servers/pm/pm_signal.c`, `include/posix/sys/ptrace.h`,
    `user/posix_dbg_utils/{dbg_rv64_disas.c,dbg_mdb.c}`, and `/bin/c17`.
  - Requiring hardware `F`/`D` excludes FPU-less `RV64IMAC` embedded/FPGA
    silicon in Milestone 15, whereas `RV64IMAC` `LP64` binaries run identically
    on both `RV64IMAC` and `RV64GC` (`RV64IMAFDC`) silicon.
- **Concrete enforcement gaps in the current tree**:
  1. `CMakeLists.txt` duplicated `-march=rv64imac_zicsr_zifencei` and
     `-mabi=lp64` across 9 separate target blocks instead of a single canonical
     policy variable.
  2. `tools/check_elf_sections.py` validated kernel section permissions and
     symbols, but did not check `e_flags` on `kernel/micros.elf`.
  3. `servers/vfs/vfs_elf_interp.c` and `lib/posix/posix_dlfcn_core.c` did not
     validate RISC-V ELF `e_flags` (`EF_RISCV_FLOAT_ABI_*`), allowing a
     hard-float `ET_DYN` PIE or `.so` (`e_flags & ~EF_RISCV_RVC != 0`) to pass
     loading and crash only later with `SIGILL` at its first FP instruction.

## Decision

**Permanently lock `RV64IMAC` (`-march=rv64imac_zicsr_zifencei -mabi=lp64`)
soft-float as the canonical `micros` v1.x ABI**, enforced consistently across
four defense-in-depth layers with zero new kernel syscalls:

### 1. Single Canonical Build Policy (`CMakeLists.txt`)

- Define `MICROS_RISCV_MARCH` (`rv64imac_zicsr_zifencei`),
  `MICROS_RISCV_MABI` (`lp64`), and `MICROS_RISCV_ARCH_FLAGS`
  (`-march=${MICROS_RISCV_MARCH}`, `-mabi=${MICROS_RISCV_MABI}`) once in
  `CMakeLists.txt` and reference `${MICROS_RISCV_ARCH_FLAGS}` across the
  kernel, all bootstrap services, `/lib/crt0.elf`, `/lib/ld.so`, all userland
  applications, and shared-library test fixtures.

### 2. Build-Time ELF ABI Verification (`tools/`)

- Retain `(e_flags & ~EF_RISCV_RVC) == 0` enforcement on all static user
  service and application ELFs in `tools/user_elf_structure.py`.
- Extend `tools/check_elf_sections.py` (`validate_riscv_softfp_elf_header()`)
  to verify that `kernel/micros.elf` is little-endian ELF64 `EM_RISCV` with
  `(e_flags & ~EF_RISCV_RVC) == 0` (rejecting `EF_RISCV_FLOAT_ABI_SINGLE`,
  `EF_RISCV_FLOAT_ABI_DOUBLE`, `EF_RISCV_FLOAT_ABI_QUAD`, and any unsupported
  extension flags).

### 3. Runtime Loader ABI Enforcement (`VM`, `VFS`, `/lib/ld.so`)

- **Static `ET_EXEC` (`servers/vm/vm_elf.c`)**: retain
  `(e_flags & ~EF_RISCV_RVC) == 0` rejection (`MICROS_VM_ELF_ERROR_EXECUTABLE`).
- **Dynamic `ET_DYN` `PT_INTERP` (`servers/vfs/vfs_elf_interp.c`)**: validate
  `e_flags = rd_u32_le(&bytes[48])` in `vfs_elf_parse_interp()` and return
  `VFS_ELF_INTERP_INVALID` (`ENOEXEC`) when `(e_flags & ~ELF_FLAG_RISCV_RVC) != 0`,
  failing fast before spawning `/lib/ld.so`.
- **Dynamic Linker & `dlopen()` (`lib/posix/posix_dlfcn_core.c`)**: validate
  `e_flags = read_u32_le(file_bytes + 48)` in `micros_dl_parse_elf()` and fail
  explicitly with `"incompatible RISC-V ABI flags (expected LP64 soft-float)"`
  whenever `(e_flags & ~ELF_FLAG_RISCV_RVC) != 0`.
- **W^X I-cache coherency (`lib/posix/posix_mman.c`)**: emit `fence.i` after a
  successful `mprotect(..., PROT_EXEC)` transition so newly executable code
  pages are coherent on both QEMU TCG and physical RISC-V64 silicon.

### 4. Kernel Hardware Trap Boundary (`sstatus.FS = Off`)

- Retain `sstatus.FS = 0` (`Off`), `sstatus.VS = 0`, `sstatus.XS = 0`, and
  `sstatus.SD = 0` in `kernel/execution/user_execution_validation.c` so any
  stray hardware floating-point instruction executed in U-mode traps
  deterministically (`scause = 2`, illegal instruction) and delivers `SIGILL`.

### 5. Verification

- **Host unit tests**:
  - `tests/host/test_check_elf_sections.py`: verify kernel ELF header check
    accepts `e_flags = 0` and `EF_RISCV_RVC (0x1)` while rejecting
    `EF_RISCV_FLOAT_ABI_SINGLE (0x2)`, `DOUBLE (0x4)`, `QUAD (0x6)`, and
    `EF_RISCV_RVE (0x8)`.
  - `tests/host/vfs_aslr_interp_test.c`: verify `vfs_elf_parse_interp()`
    accepts `0x0`/`0x1` and rejects `0x2`/`0x4`/`0x6`.
  - `tests/host/posix_dlfcn_test.c`: verify `micros_dl_parse_elf()` accepts
    `0x0`/`0x1` and rejects `0x2`/`0x4`/`0x6` with explicit diagnostics.
- **4-hart QEMU verification (`tests/qemu/os_full_probe.c`, `test-qemu-os-full`)**:
  - Boot 1 & Boot 2: fork a child that maps an RW page, writes RV64D
    `fadd.d f0, f0, f0` (`0x02000053`) + `ret` (`0x00008067`), calls
    `mprotect(..., PROT_READ | PROT_EXEC)`, and invokes it, proving `sstatus.FS
    == Off` delivers `SIGILL` cleanly on QEMU `virt` (`rv64imafdch` hardware).
  - Boot 2: copy persisted `/persist/libfplug.so` and `/persist/hello` to
    `/tmp/` with `e_flags |= EF_RISCV_FLOAT_ABI_DOUBLE (0x4)` and prove
    `dlopen()` rejects the hard-float `.so` with `"incompatible RISC-V ABI"`
    and `execve()` rejects the hard-float PIE with `ENOEXEC`.

## Consequences

- `micros` v1.x has a single, unambiguous, uniformly enforced RISC-V64 binary
  ABI (`rv64imac_zicsr_zifencei` / `lp64` soft-float) across the kernel,
  services, libc, dynamic linker, `/bin/c17`, debugger, and build system.
- Zero kernel trap-frame bloat (`264`-byte `struct micros_user_context`) and
  zero cross-hart lazy-FPU IPI complexity; every `micros` binary runs on both
  FPU-less `RV64IMAC` cores and `RV64GC` hardware.
- Any future hardware FPU / vector profile (`RV64IMAFDC` / `LP64D`) remains a
  clean, opt-in Milestone 15+ v2 ABI decision requiring a new ADR without
  destabilizing the v1.x baseline.
- Closes Milestone 14 completely.
