# ADR-0257: `/bin/c17` DWARF `.debug_line` Emission, `/lib/ld.so` PIE Rendezvous, and `/bin/mdb` Source-Level Debugging

- Status: Accepted
- Date: 2026-12-16
- Owners: `micros` maintainers

## Context

Through Milestone 14.1 (`ADR-0256`), `/bin/c17` supports the official RISC-V LP64
psABI struct/union ABI, C17 bitfields, nested-designator cursor continuation, and
`-O0`/`-O1` code generation, while `/bin/mdb` (`ADR-0240`) provides live `ptrace`
instruction-level breakpoints, `si`, register inspection, disassembly, and frame
pointer backtraces on static `ET_EXEC` binaries.

However, source-level debugging of `/bin/c17 -g` programs is blocked by three
missing links:

1. **No DWARF `.debug_line` or ELF64 section headers in `/bin/c17` output**:
   `-g` is currently a no-op; `c17_pp.c` does not emit `#line` markers across
   `#include` boundaries, `c17_obj` (`C17O`) carries no source file/line records,
   and `lnk_emit_dyn_elf()` emits `e_shoff = 0, e_shnum = 0` without `.debug_line`,
   `.symtab`, `.strtab`, or `.shstrtab`.
2. **No PIE ASLR rendezvous between `/lib/ld.so` and `/bin/mdb`**:
   `/bin/c17` defaults to ChaCha20-ASLR ELF64 PIE (`ET_DYN` + `PT_INTERP =
   "/lib/ld.so"`, `ADR-0244`). When `/bin/mdb` spawns a PIE binary under
   `PTRACE_TRACEME`, the initial exec `SIGTRAP` stops at `/lib/ld.so`'s `_start`
   before `/lib/ld.so` has mapped or relocated the target PIE image, so `/bin/mdb`
   cannot learn the randomized `load_bias` or install user breakpoints into the
   PIE `.text` segment.
3. **No DWARF `.debug_line` decoder or source-level commands in `/bin/mdb`**:
   `/bin/mdb` has no DWARF line table parser, no `b file:line` / `b line`
   breakpoints, no `list`, no source-level `step` / `next` / `finish`, and no
   `file:line` annotations on `bt` frames or stop notifications.

## Decision

Deliver **Milestone 14.2** across `/bin/c17`, `/lib/ld.so`, `/bin/mdb`, and
`/bin/readelf` with **zero new kernel syscalls and zero new kernel privilege
bits**:

### 1. Source Location Tracking and Standard DWARF v4 `.debug_line` in `/bin/c17`

- **Preprocessor (`user/posix_c17/c17_pp.c`)**:
  - Emit standard C `#line <num> "<file>"` directives at file entry and upon
    returning from every `#include`, and honor input `#line <num> ["<file>"]`
    directives (C17 6.10.4) so line numbers remain exact across headers and
    generated C sources.
- **Lexer and AST (`user/posix_c17/c17_core.h`, `c17_lex_parse.c`)**:
  - Maintain a deduplicated source filename table in `struct c17_tu` (`files`,
    `file_count`, 1-based `file_id`).
  - Parse `#line <num> ["<file>"]` and `# <num> "<file>"` markers at start of
    line in `tokenize()`, attaching `(file_id, line)` to every token, AST node,
    and function definition.
- **Codegen and Peephole Remapping (`user/posix_c17/c17_codegen.c`)**:
  - Add `c17_codegen_ex(..., int opt_level, bool emit_debug, ...)` (wired from
    `-g` / `-g1` / `-g2` / `-g3` in `c17_main.c`; disabled by default and by
    `-g0`).
  - When `emit_debug` is true, record `struct c17_obj_line { offset, file_idx,
    line }` entries at function prologue entry (`fn->line`) and before every
    executable statement in `cg_stmt()` (landing after prologue setup so frame
    pointer `s0` is live for `bt`).
  - Remap `obj->lines[i].offset` through `map[idx] * 4U` in
    `cg_peephole_optimize()` and deduplicate redundant adjacent rows so `-g -O1`
    and `-g -O0` both preserve accurate instruction-to-line mappings.
- **Backwards-Compatible `C17O` Debug Extension (`user/posix_c17/c17_link.c`)**:
  - Use bit `0` (`C17_OBJ_FLAG_DEBUG_LINE = 1U`) of the reserved header word at
    offset `36` in `C17O` to append optional `debug_files` and `lines` tables
    after `strtab`, keeping non-`-g` `.o` files bit-for-bit identical and
    existing v1 `.o`/`.a` files fully readable.
- **Standard DWARF v4 `.debug_line` + Non-`SHF_ALLOC` ELF64 Sections
  (`user/posix_c17/c17_link.c`)**:
  - Encode merged `.o` line entries into a standards-compliant DWARF Version 4
    `.debug_line` section (DWARF4 6.2: `version = 4`, `min_insn_len = 2`,
    `max_ops_per_insn = 1`, `default_is_stmt = 1`, `line_base = -5`,
    `line_range = 14`, `opcode_base = 13`, ULEB128/SLEB128, `DW_LNE_set_address`,
    `DW_LNS_set_file`, `DW_LNS_advance_line`, `DW_LNS_advance_pc`, `DW_LNS_copy`,
    `DW_LNE_end_sequence`) validated against `llvm-dwarfdump --debug-line`.
  - Append non-`SHF_ALLOC` sections after all `PT_LOAD` segments in
    `lnk_emit_dyn_elf()` (`.debug_line` when debug entries exist, `.symtab` +
    `.strtab` covering both global and `static` functions/objects, `.shstrtab`,
    and ELF64 section header table `e_shoff`/`e_shnum`/`e_shstrndx`), keeping
    runtime `PT_LOAD` mapping, W^X, and Full RELRO completely unchanged.

### 2. `/lib/ld.so` PIE ASLR Rendezvous (`_dl_debug_state`)

- Export a `noinline` SVR4/GDB-style rendezvous function in
  `lib/posix/posix_dlfcn.c`:
  ```c
  void _dl_debug_state(uintptr_t load_bias, uintptr_t entry_addr);
  ```
- Invoke `_dl_debug_state(dl_objects[root_slot].load_bias, entry_addr)` in
  `micros_dl_exec_pie()` immediately after relocation, W^X/RELRO `mprotect`,
  and RISC-V `fence.i` (before constructors and `pie_main`).
- Preserve `_dl_debug_state` in stripped userland symbols via
  `--keep-symbol=_dl_debug_state` in `CMakeLists.txt`.
- When `/bin/mdb` runs or starts an `ET_DYN` PIE binary carrying `PT_INTERP`,
  it loads the interpreter ELF, plants a one-shot temporary `c.ebreak` at
  `_dl_debug_state`, captures `load_bias = a0` and `entry_addr = a1`, removes
  the temporary trap, relocates all pending symbol and `file:line` breakpoints
  by `+ load_bias`, and proceeds either to `entry_addr` (`start`) or directly
  into program execution (`run`).

### 3. DWARF `.debug_line` Decoder and Source-Level `/bin/mdb` + `/bin/readelf`

- Add a self-contained DWARF v2/v3/v4 `.debug_line` decoder
  (`user/posix_dbg_utils/dbg_dwarf.c`) invoked automatically by
  `dbg_elf_parse()`, storing sorted `(addr, file_idx, line, is_stmt, end_seq)`
  rows and filename tables in `struct dbg_elf` with binary-search lookup
  (`dbg_elf_find_line_by_addr`) and exact/basename `file:line` resolution
  (`dbg_elf_find_addr_by_line`).
- Add `dbg_rv64_is_call()` in `user/posix_dbg_utils/dbg_rv64_disas.c` to
  recognize RV64IMAC call instructions (`jal ra, ...`, `jalr ra, ...`,
  `c.jalr ...`).
- Extend `/bin/mdb` (`user/posix_dbg_utils/dbg_mdb.c`) with:
  - `b <file>:<line>` and `b <line>` source-level breakpoints (working both
    before and after `run`/`start`, on static `ET_EXEC` and ASLR PIE `ET_DYN`);
  - `list` / `l` (`list`, `list <line>`, `list <file>:<line>`, `list <sym>`)
    displaying source context with `=>` current-line and `*` breakpoint markers;
  - `step` / `s` (source-line step-into) and `next` / `n` (recursion-safe
    source-line step-over using `sp >= caller_sp` on call return addresses);
  - `finish` / `fin` (run until current frame returns to caller);
  - `file:line` annotations in stop notifications, `info break`, `regs`, and
    every `bt` stack frame (`#0 0x... <helper+0x14> at demo.c:12`).
- Extend `/bin/readelf` (`user/posix_dbg_utils/dbg_elf.c`) with `-wL` /
  `--debug-dump=decodedline` to inspect decoded `.debug_line` tables on target.

## Consequences

- `/bin/c17 -g` produces standard DWARF v4 `.debug_line` and `.symtab` sections
  interoperable with both `/bin/mdb`, `/bin/readelf`, and external LLVM/GNU
  tools (`llvm-dwarfdump`).
- `/bin/mdb` supports full source-level debugging (`b file:line`, `list`,
  `step`, `next`, `finish`, `file:line` `bt`) on default ASLR PIE executables
  compiled natively on `micros` inside RISC-V64 QEMU, satisfying Milestone 14.2.
