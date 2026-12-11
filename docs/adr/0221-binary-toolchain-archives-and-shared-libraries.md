# ADR-0221: Pure-POSIX Binary/Archive Utilities (`/bin/tutils`), Static Archive Linking, and Native `-shared` ELF64 Libraries

- Status: Accepted
- Date: 2026-12-11

## Context

After [ADR-0215](0215-native-riscv64-c17-compiler-and-self-hosting.md),
[ADR-0216](0216-posix-lex-and-yacc-utilities.md), and
[ADR-0219](0219-scaled-mfs-v2-block-cache-and-sdk.md), `micros` compiles and
links multi-file C17 programs natively on RISC-V64 QEMU using `/bin/c17`,
`/bin/make`, `/bin/lex`, and `/bin/yacc`, and carries all 79 POSIX.1-2024
headers under `/usr/include/`.

However, three essential IEEE Std 1003.1-2024 Software Development (`SD`) and
self-hosting toolchain capabilities remain missing:

1. **Binary & archive utilities (`ar`, `nm`, `strings`, `strip`)**: `micros`
   has no POSIX archiver (`ar`) to package relocatable `.o` objects into
   standard UNIX `.a` static libraries, nor `nm`, `strings`, or `strip` to
   inspect and trim object, archive, and ELF64 files.
2. **Static archive linking in `/bin/c17`**: `/bin/c17` ignores `-L` and
   non-`l`/`y` `-l` flags and cannot link `.a` static libraries via fixed-point
   selective member extraction.
3. **Native shared-library compilation (`c17 -shared -fPIC`)**: Although
   `lib/posix/posix_dlfcn.c` implements an audited W^X ELF64 RISC-V64 dynamic
   loader (`dlopen`/`dlsym`/`dlclose`/`dladdr`), `/bin/c17` can only emit
   standalone `crt0.elf`-wrapped executables and cannot emit standard ELF64
   `ET_DYN` shared libraries loadable by `dlopen()`.

## Decision

1. **Pure-POSIX Binary & Archive Utilities Suite (`/bin/tutils`, `user/posix_tool_utils/`, `POSIX-UT-10`)**:
   - Author a pure standard POSIX C17 multi-call binary `/bin/tutils` packaged
     onto the persistent MFS root with hardlinks `/bin/ar`, `/bin/nm`,
     `/bin/strings`, and `/bin/strip`:
     - `ar`: standard UNIX `!<arch>\n` archive creation and maintenance
       (`-r`, `-c`, `-s`, `-t`, `-x`, `-d`, `-p`, `-q`, `-u`, `-v`, supporting
       both POSIX dashed options and traditional key-letter syntax, GNU `//`
       long filenames, SVR4 `/` symbol table index over `C17O` and ELF64
       `ET_REL` members, and atomic replace via temp file + `rename()`).
     - `nm [-g] [-u] [-P] [-p] [-n] file...`: inspects `C17O` relocatable
       objects, UNIX `.a` archives, and ELF64 (`ET_REL`/`ET_EXEC`/`ET_DYN`
       `.symtab`/`.dynsym`) binaries.
     - `strings [-a] [-n number] [-t d|o|x] [file...]`: printable-string
       extractor across files or standard input.
     - `strip [-o out] file...`: strips trailing non-allocated section headers
       and debug/symbol tables from ELF64 `ET_EXEC`/`ET_DYN` binaries while
       preserving all `PT_LOAD`/`PT_DYNAMIC` segments and valid ELF headers.
   - Register `user/posix_tool_utils` in `pure_posix_targets` and `POSIX-UT-10`
     in `docs/conformance/posix-2024-capability-matrix.json` (audited by
     `tools/check_posix_conformance.py` for zero private headers).

2. **Static Archive Linking and Real `/usr/include` Search in `/bin/c17` (`user/posix_c17/`)**:
   - Accept `.a` archives directly and via `-L <dir>` / `-L<dir>` +
     `-l <name>` / `-l<name>` (searching `-L` directories, `/lib`, and
     `/usr/lib` for `lib<name>.a`).
   - Extract `C17O` archive members using standard iterative fixed-point
     resolution: pull only members defining at least one currently-undefined
     symbol, repeating until convergence.
   - Search `/usr/include` as the default system include fallback in `c17_pp.c`
     when a `<header.h>` is not satisfied by explicit `-I` paths or built-in
     compiler stubs, and add `<dlfcn.h>` declarations plus `dlopen`/`dlsym`/
     `dlclose`/`dlerror`/`dladdr` runtime exports in `c17_crt0.c`.

3. **Native RISC-V64 ELF64 `ET_DYN` Shared Library Emission (`c17 -shared -fPIC`)**:
   - Leverage `/bin/c17`'s position-independent PC-relative RV64IM codegen
     (`auipc` + `addi`/`jalr`) and GOT+PLT stubs to emit a valid W^X 3-`PT_LOAD`
     + `PT_DYNAMIC` ELF64 `ET_DYN` shared library:
     - `PT_LOAD[0]` (`PF_R | PF_X`): ELF64 header, 4 program headers, merged
       `.text`, and PC-relative PLT stubs.
     - `PT_LOAD[1]` (`PF_R`): merged `.rodata`, `.dynsym`, `.dynstr`, SysV
       `DT_HASH`, `.rela.dyn`, and `.dynamic`.
     - `PT_LOAD[2]` (`PF_R | PF_W`): merged `.data`, external `.got` slots, and
       `.bss`.
     - Relocations: `R_RISCV_RELATIVE` (type 3) for internal `C17_REL_ABS64`
       data pointers and `R_RISCV_64` (type 2) for external GOT slots and
       external data pointers, directly consumable by `lib/posix/posix_dlfcn.c`
       (`dlopen`/`dlsym`/`dlclose`/`dladdr`).

4. **Verification**:
   - Native host ASan/UBSan CTest `posix-tool-utils` (`tests/host/posix_tool_utils_test.c`)
     covering `ar`, `nm`, `strings`, and `strip`.
   - Extended host ASan/UBSan CTest `posix-c17` (`tests/host/posix_c17_test.c`)
     verifying static `.a` archive linking and validating `c17 -shared` output
     through `lib/posix/posix_dlfcn_core.c` (`micros_dl_parse_elf`,
     `micros_dl_load_segments`, `micros_dl_parse_dynamic`,
     `micros_dl_apply_relocations`, `micros_dl_lookup_symbol`).
   - Live 4-hart RISC-V64 QEMU verification (`test-qemu-os-full`): build
     `/persist/libcalc.a` via `c17 -c` + `ar rcs`, inspect with `nm`, build
     `/persist/libplug.so` via `c17 -shared -fPIC` (calling libc `strlen`),
     inspect with `nm` and `strings`, link `/persist/dlhost` against
     `-L/persist -lcalc`, execute `/persist/dlhost` calling
     `dlopen("/persist/libplug.so", RTLD_NOW)` + `dlsym()` live on RISC-V64
     and surviving cold reboot, and verify `strip` + `ar x` + ELF `nm` on Boot 2.

## Consequences

- `micros` ships 117 commands under `/bin` across 11 pure-POSIX suites,
  including IEEE Std 1003.1-2024 `ar`, `nm`, `strings`, and `strip`.
- Self-hosting builds on `micros` can now compile, archive, inspect, strip,
  statically link `.a` libraries, and compile + dynamically load native
  RISC-V64 `.so` plugins via `dlopen()`/`dlsym()` completely on-target.
