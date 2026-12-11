# ADR-0215: Native RISC-V64 C17 Compiler (`/bin/c17`) and Self-Hosting Runtime (`/lib/crt0.elf`)

- Status: Accepted
- Date: 2026-12-11
- Deciders: micros architecture
- Tags: posix, c17, compiler, riscv64, self-hosting, cd

## Context

With the unified 4-hart SMP + persistent-MFS + VirtIO-Net full-POSIX OS image
(`ADR-0214`) shipping `/bin/sh`, `/bin/ps`, all 95 POSIX utilities, `make`,
`vi`, and `ex`, the remaining barrier to genuine on-target software
development (POSIX C-Language Development `CD`, `OPT-05`) is a native C17
compiler (`c17`) capable of compiling C programs into executable RISC-V64
binaries directly inside `micros`.

Two constraints govern a clean microkernel design:

1. **Zero kernel or VM ABI changes**: `servers/vm/vm_elf.c` enforces strict
   three-segment, contiguous, page-aligned, W^X `ET_EXEC` ELF64 images
   (`PF_R|PF_X`, `PF_R`, `PF_R|PF_W`) starting at `0x40000000` within 127
   pages (508 KiB).
2. **Compact MFS inode and disk footprint**: `micros` MFS volumes carry 128
   inodes; shipping 75 separate headers and dozens of static `.o` archive
   members would exhaust inodes unnecessarily.

## Decision

Introduce a self-contained, pure-POSIX C17 native RISC-V64 (`RV64IM`) compiler
**`/bin/c17`** under `user/posix_c17/` paired with a compact W^X target
runtime loader **`/lib/crt0.elf`**:

1. **Pure-POSIX C17 Compiler (`user/posix_c17/`)**:
   - Contains zero project-private kernel or `micros` headers and zero target
     `#ifdef __micros__` guards; compiles identically on host Linux (ASan/UBSan
     CTest `posix-c17`) and RISC-V64 `micros` (`micros_posix_c17`,
     `-Wframe-larger-than=768`).
   - **Preprocessor (`c17_pp.c`)**: line splicing, comment stripping,
     `-D`/`-U`/`-I`, `#define` (object- and function-like macros, `#`/`##`,
     hide-set recursion guard), `#undef`, `#ifdef`/`#ifndef`/`#if`/`#elif`/
     `#else`/`#endif`, `#include "..."` and `#include <...>` with built-in
     standard C17/POSIX virtual headers (`<stdio.h>`, `<stdlib.h>`,
     `<string.h>`, `<stdint.h>`, `<stdbool.h>`, `<stddef.h>`, `<stdarg.h>`,
     `<ctype.h>`, `<errno.h>`, `<limits.h>`, `<unistd.h>`, `<fcntl.h>`,
     `<sys/types.h>`, `<sys/stat.h>`, `<sys/wait.h>`, `<time.h>`, `<signal.h>`,
     `<pthread.h>`, `<dirent.h>`, `<assert.h>`), and `-E`.
   - **Lexer, Type System, and Parser (`c17_lex_parse.c`)**: integer and
     pointer C17 subset on RV64 LP64 (floating-point types and struct/union
     by-value argument passing/returning are rejected with explicit
     diagnostics): `_Bool`, signed/unsigned 8/16/32/64-bit integers, pointers,
     function pointers, multi-dimensional arrays, `struct`/`union` with exact
     natural alignment and padding, `enum`, `typedef`, `static`/`extern`/
     `const`, complete C17 expression grammar (including pointer arithmetic,
     `sizeof`, casts, short-circuit `&&`/`||`, ternary, compound assignments,
     variadic calls), global/local initializers, and full C17 control flow
     (`if`/`else`, `while`, `do`/`while`, `for`, `switch`/`case`/`default`,
     `break`, `continue`, `goto`/labels, `return`, block-scoped declarations).
   - **Native RISC-V64 (`RV64IM`) Code Generator (`c17_codegen.c`)**: emits
     position-independent RV64IM machine code (`-c` relocatable `C17O` object
     files) and human-readable RISC-V64 assembly (`-S`), following the RISC-V
     LP64 calling convention (`a0..a7` arguments, 16-byte aligned frames,
     long-branch relaxation, and variadic register save area).
   - **Multi-Object Linker & ELF64 Builder (`c17_link.c`, `c17_main.c`)**:
     merges one or more `C17O` objects (supporting multi-file `make` builds
     with `c17 -c` and `c17 a.o b.o -o app`), resolves internal PC-relative
     references (`auipc`/`addi`/`ld`/`jalr`/`jal`), allocates GOT slots for
     external libc symbols, and packages the linked `C17B` payload onto the
     end of Segment 2 of `/lib/crt0.elf` (or `MICROS_CRT0`), updating the
     anchor metadata and Segment 2 `p_filesz`/`p_memsz` while preserving zero
     `.bss` initialization and strict 3-segment W^X ELF64 invariants.

2. **Compact W^X Target Runtime (`/lib/crt0.elf`, `user/posix_c17/c17_crt0.c`)**:
   - Compiled as a standard `micros` POSIX application (~102 KiB, 1 MFS inode)
     containing a `.data` anchor (`MICROS_C17_ANCH`) and a ~120-entry table
     of live POSIX libc symbols (`stdio`, `stdlib`, `string`, `ctype`,
     `unistd`, `fcntl`, `stat`, `wait`, `dirent`, `time`, `signal`, `mman`,
     `pthread`, `socket`, `regex`, plus `stdin`/`stdout`/`stderr`/`errno`
     accessors).
   - At startup, `crt0.elf` maps the `C17B` payload into fresh anonymous pages
     with `mmap(PROT_READ | PROT_WRITE)`, applies internal pointer and GOT
     relocations (zero text relocations), switches `.text` to
     `PROT_READ | PROT_EXEC` and `.rodata` to `PROT_READ` via `mprotect` +
     `fence.i`, invokes compiled `main(argc, argv)`, flushes `stdio`, unmaps
     the region, and returns the exact exit status.

3. **Packaging and Verification**:
   - Host ASan/UBSan CTest `posix-c17` (`tests/host/posix_c17_test.c`)
     including a self-contained host RV64IM bytecode verifier executing
     compiled C17 programs end-to-end (preprocessor, arithmetic, structs,
     pointers, arrays, recursion, `switch`, function pointers, `goto`,
     multi-file `.o` linking, varargs, `-S` assembly, and ELF64 template
     patching).
   - Ship `/bin/c17` (with `/bin/cc` hardlink) and `/lib/crt0.elf` on the
     4 MiB persistent MFS root of `build-os-full-image` and verify genuine
     on-target self-hosting compilation in `test-qemu-os-full`: `make`
     automatically invokes `c17 -c` and `c17 -o` on a multi-file C17 project
     on `/persist`, executes the freshly compiled native RISC-V64 ELF64 binary
     in Boot 1, and re-executes the persisted binary after cold reboot in
     Boot 2 with `resources=baseline`.
   - Register capability-matrix suite `POSIX-UT-07` (`/bin/c17`) and narrow
     `OPT-05` to the remaining unclaimed optional utilities (`lex`, `yacc`,
     `uucp`).

## Consequences

- `micros` becomes a self-hosting RISC-V64 operating system: users can edit C
  sources with `vi`/`ex`, build multi-file projects via `make` + `c17`, and
  run the resulting native W^X RISC-V64 ELF64 executables directly on
  4-hart SMP `micros` with full POSIX libc access.
- Zero kernel, VM, PM, VFS, or MFS ABI changes are required.
- `OPT-05` narrows cleanly to `lex`, `yacc`, and `uucp`.
