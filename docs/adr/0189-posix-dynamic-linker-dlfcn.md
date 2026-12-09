# ADR-0189: POSIX Dynamic Linker (`<dlfcn.h>`) over W^X Dynamic VM Regions

- Status: Accepted
- Date: 2026-12-09
- Milestone: Milestone 11 (POSIX.1-2024 Mandatory Base Closure - `<dlfcn.h>`)
- Related:
  - [ADR-0081](0081-complete-posix-compatible-system-goal.md)
  - [ADR-0155](0155-dynamic-vm-regions-and-user-page-faults.md)
  - [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)
  - [ADR-0175](0175-posix-shared-memory-and-file-backed-mmap.md)
  - [ADR-0186](0186-complete-posix-shell-and-31-page-application-images.md)
  - [ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md)

## Context

[ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md) recorded
`<dlfcn.h>` (`dlopen`, `dlsym`, `dlclose`, `dlerror`) under `NYI-06` as one of
the mandatory IEEE Std 1003.1-2024 Base interfaces remaining before complete
POSIX conformance.

Although `micros` launches applications as static fixed-address ELF64 images
(`ADR-0186`), the VM server (`servers/vm/vm_dynamic.c`) and kernel
(`kernel/vm/vm_dynamic_syscall.c`) already provide strict W^X dynamic user
address-space regions supporting `PROT_READ | PROT_WRITE` mappings, page-level
`mprotect()` transitions to `PROT_READ` and `PROT_READ | PROT_EXEC`, and clean
`munmap()` teardown. That allows implementing a genuine, strictly W^X user-space
RISC-V64 ELF64 `ET_DYN` dynamic loader entirely in `lib/posix/` with zero kernel
or VM ABI changes.

## Decision

### 1. Public `<dlfcn.h>` Contract

Add `include/posix/dlfcn.h` exporting the standard IEEE Std 1003.1-2024
constants and functions:

- `RTLD_LAZY`, `RTLD_NOW`, `RTLD_GLOBAL`, `RTLD_LOCAL`, `RTLD_NEXT`,
  `RTLD_DEFAULT`
- `void *dlopen(const char *file, int mode);`
- `void *dlsym(void *restrict handle, const char *restrict name);`
- `int dlclose(void *handle);`
- `char *dlerror(void);`

### 2. Portable ELF64 Core and Runtime Separation

Split the dynamic linker cleanly into two layers:

1. **Portable host-testable core (`lib/posix/posix_dlfcn_core.{h,c}`)**:
   - Validates ELF64 little-endian RISC-V64 (`EM_RISCV = 243`) `ET_DYN`
     headers, `PT_LOAD`, `PT_DYNAMIC`, and `PT_GNU_RELRO` program headers with
     overflow-safe bounds checks and strict W^X rejection (forbidding any
     `PT_LOAD` segment with both `PF_W` and `PF_X`).
   - Parses `PT_DYNAMIC` (`DT_SYMTAB`, `DT_SYMENT`, `DT_STRTAB`, `DT_STRSZ`,
     `DT_HASH`, `DT_GNU_HASH`, `DT_RELA`, `DT_RELASZ`, `DT_RELAENT`,
     `DT_JMPREL`, `DT_PLTRELSZ`, `DT_PLTREL`, `DT_NEEDED`, `DT_SONAME`,
     `DT_RPATH`, `DT_RUNPATH`, `DT_INIT`, `DT_FINI`, `DT_INIT_ARRAY`,
     `DT_INIT_ARRAYSZ`, `DT_FINI_ARRAY`, `DT_FINI_ARRAYSZ`, `DT_FLAGS`).
   - Performs cycle-safe, bounds-checked symbol lookup across both `.gnu.hash`
     and SysV `.hash` tables.
   - Applies RISC-V64 `RELA` relocations (`R_RISCV_NONE`, `R_RISCV_64`,
     `R_RISCV_RELATIVE`, `R_RISCV_COPY`, `R_RISCV_JUMP_SLOT`,
     `R_RISCV_IRELATIVE`) with strict destination-bounds checks and `STB_WEAK`
     undefined resolution to `0`.
   - Computes exact per-page final protection runs (including `PT_GNU_RELRO`
     downgrade to `PROT_READ`).
2. **Target runtime (`lib/posix/posix_dlfcn.c`)**:
   - Maintains a bounded 16-slot generation-checked object registry (stale or
     forged handles fail cleanly in `dlerror()` without dereferencing freed
     memory).
   - Loads ELF segments into a single contiguous `MAP_PRIVATE | MAP_ANONYMOUS`
     `PROT_READ | PROT_WRITE` mapping, resolves `DT_NEEDED` dependencies
     recursively (deduplicated by `(st_dev, st_ino)` across `DT_RPATH`,
     `LD_LIBRARY_PATH`, `DT_RUNPATH`, `/lib`, `/usr/lib`, and loader
     directory), applies all relocations eagerly (POSIX explicitly permits
     resolving all symbols on `RTLD_LAZY` as well as `RTLD_NOW`, while
     rejecting modes that specify neither flag), applies final W^X + RELRO
     `mprotect()` runs, issues RISC-V `fence.i` for instruction-cache
     coherence, and invokes `DT_INIT` / `DT_INIT_ARRAY` constructors in
     dependency-first order.
   - Supports transactional rollback on any load, dependency, relocation, or
     protection failure (`munmap` + refcount rollback).
   - Supports `RTLD_LOCAL` -> `RTLD_GLOBAL` promotion on repeated `dlopen()`,
     `dlopen(NULL, ...)` and `RTLD_DEFAULT` via a built-in POSIX libc export
     table (pruned by `--gc-sections` for binaries not using `<dlfcn.h>`),
     `RTLD_NEXT` via caller return-address lookup, reference-counted
     `dlclose()` running `DT_FINI_ARRAY` / `DT_FINI` destructors in reverse
     order before `munmap()`, and thread-local `dlerror()` storage.

### 3. Verification

- **Host ASan/UBSan unit and fuzz tests (`posix-dlfcn`)**: validate ELF64
  header/segment/dynamic/hash/relocation/RELRO/scope invariants and fuzz
  corrupted ELF images for zero out-of-bounds memory accesses, overflows, or
  infinite loops.
- **RISC-V64 QEMU integration gate (`test-qemu-dlfcn`)**: compiles real
  Clang/LLD `-fPIC -shared` RISC-V64 `.so` libraries (`libdl_b.so`,
  `libdl_a.so` depending on `libdl_b.so` via `DT_NEEDED` with constructors,
  destructors, global data, PLT calls, and libc calls, plus `libdl_override.so`
  exercising `RTLD_NEXT`), embeds them under `/lib/` via
  `tools/generate_userland_seed.py --shared-lib`, and executes the pure
  standard POSIX C17 probe `tests/qemu/dlfcn_probe.c` (`/sbin/dltest`)
  verifying all `<dlfcn.h>` semantics and exact `resources=baseline`.

## Consequences

- Closes `<dlfcn.h>` from `NYI-06` in `docs/conformance/posix-2024-capability-matrix.json`
  while keeping zero kernel or VM ABI changes and zero static-binary size
  impact on applications that do not reference `<dlfcn.h>`.
- Shared objects run strictly under W^X Sv39 page permissions with hardware
  `fence.i` synchronization and deterministic cleanup on `dlclose()` or process
  exit.
