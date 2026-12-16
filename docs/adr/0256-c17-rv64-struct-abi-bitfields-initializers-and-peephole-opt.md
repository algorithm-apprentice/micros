# ADR-0256: `/bin/c17` RISC-V LP64 Struct-by-Value ABI, Bitfields, Nested Designator Continuation, and RV64 Peephole Optimization

- Status: Accepted
- Date: 2026-12-16
- Owners: `micros` maintainers
- Related ADRs: [ADR-0215](0215-native-riscv64-c17-compiler-and-self-hosting.md), [ADR-0225](0225-c17-ieee754-floating-point-and-math-exports.md), [ADR-0227](0227-c17-full-sdk-selfhosting-and-c17-features.md), [ADR-0244](0244-chacha20-aslr-pie-executables-and-dynamic-linker.md)

## Context

Through [ADR-0227](0227-c17-full-sdk-selfhosting-and-c17-features.md) and
[ADR-0244](0244-chacha20-aslr-pie-executables-and-dynamic-linker.md), `/bin/c17`
compiles multi-file pure-POSIX C17 programs against the real `/usr/include` SDK
into ELF64 PIE dynamic executables (`DT_NEEDED`, Full RELRO). However, Milestone
14 (true stage-2 self-hosting and unmodified third-party POSIX C workloads)
requires closing four remaining C17 language and codegen gaps:

1. **Passing and returning `struct`/`union` by value**: `/bin/c17` rejected
   aggregate parameters and return types (`returning/passing struct/union by
   value is not supported`), blocking standard C17/POSIX interfaces (`div`,
   `ldiv`, `lldiv`, `imaxdiv`) and real third-party C libraries.
2. **Bitfields**: `struct` and `union` declarations rejected `: width`
   bitfield members, zero-width `: 0` alignment directives, and bitfield
   read/write/compound-assignment/initializer semantics.
3. **Undesignated initializers after nested designators (ISO C17 6.7.9p17-20)**:
   both local and global initializer parsers rejected positional elements
   following nested `.a.b = v` or `[i].b = v` designators (such as
   `struct B b = { .p[0].y = 10, 20, 30 };` or `int m[2][3] = { [0][1] = 5, 6, 7 };`).
4. **Codegen efficiency**: `/bin/c17` emitted unoptimized stack-machine code for
   every local variable access, assignment, and binary operation regardless of
   `-O` flags, inflating `.text` size and execution time for self-hosted builds.

## Decision

Implement Milestone 14.1 in `user/posix_c17/` with full binary ABI
interoperability against LLVM/Clang `riscv64 -march=rv64imac -mabi=lp64`
(`/lib/ld.so`, `/lib/crt0.elf`, `libmicros_posix`):

### 1. Official RISC-V LP64 psABI Aggregate Calling Convention

Follow the standard RISC-V ELF psABI integer (`lp64`, `XLEN = 64`) rules for
`TY_STRUCT` and `TY_UNION` of byte size `S` and alignment `A`:

- **Return values**:
  - `S == 0`: no register payload.
  - `1 <= S <= 8`: returned packed little-endian in `a0`.
  - `9 <= S <= 16`: returned packed little-endian in `a0` (bytes `0..7`) and
    `a1` (bytes `8..S-1`).
  - `S > 16`: caller allocates an aligned return buffer in its stack frame and
    passes its address as an implicit hidden first argument (`sret`) in `a0`,
    shifting explicit arguments to start at `a1`. On `return expr;`, callee
    copies `S` bytes into `*sret` (and leaves `sret` in `a0`); caller always
    resolves the returned temporary via its own frame slot so calls into
    external Clang-compiled functions remain ABI-exact even when the callee
    clobbers `a0`.
  - Parser allocates an anonymous frame temporary (`call->ret_var`) for every
    `ND_CALL` returning an aggregate so `div(17, 5).quot`, chained member
    access (`make().inner.x`), aggregate assignment, ternary selection
    (`c ? f() : g()`), and nested pass-by-value (`g(f())`) all evaluate cleanly
    without exposing non-lvalue temporaries to `&`.
- **Parameters**:
  - `S == 0`: consumes zero register/stack slots.
  - `1 <= S <= 8`: passed in one 8-byte slot (`a0..a7`, then outgoing stack).
  - `9 <= S <= 16`: passed in two consecutive 8-byte slots (`word0`, `word1`);
    per the official RV64 LP64 psABI, when `A >= 16`:
    - fixed (non-variadic) register arguments are **not** padded to even
      registers (e.g., `a1:a2`, or split across `a7` and `0(sp)` at `slot == 7`),
      and are aligned to a 16-byte stack boundary once `slot >= 8` (skipping odd
      stack slots);
    - variadic (`...`) arguments **are** aligned to an even 8-byte slot in both
      registers and stack (`a1 -> a2:a3`, `a7 -> 0(sp):8(sp)`, odd stack slot ->
      next even stack slot).
    For fixed arguments when only `a7` remains (`slot == 7`), `word0` is passed
    in `a7` and `word1` at `0(sp)` (matching the RV64 psABI split-argument rule
    and contiguous variadic register-save layout `[s0-64..s0-8]` + `[s0+0..]`).
  - `S > 16`: caller copies the aggregate into a private caller-stack temporary
    (preserving value semantics) and passes a pointer to that copy in one 8-byte
    slot; callee copies `S` bytes from that pointer into its local parameter
    slot during prologue.
- **Variadic `va_start` / `va_arg`**:
  - `fn->va_start_slots` counts total fixed 8-byte argument slots (including
    hidden `sret` and 2-slot `9..16`-byte structs).
  - `va_arg(ap, struct T)` handles `1..8` B (1 slot), `9..16` B (2 slots,
    16-byte aligned if `A >= 16`), and `>16` B (dereference 1-slot pointer).
- **Byte-exact partial word transfers**: loads and stores of odd-sized
  aggregates (`3, 5, 6, 7, 9..15` B) never over-read or over-write past byte
  `S - 1`.
- **Runtime exports**: export `div`, `ldiv`, `lldiv`, and `imaxdiv` in
  `user/posix_c17/c17_crt0.c` so `/bin/c17`-compiled programs invoke real
  Clang-compiled libc struct-returning functions across `/lib/ld.so`.

### 2. C17 Bitfields (`struct` / `union`)

Match RV64 LP64 Clang/GCC bitfield layout and semantics:

- Extend `struct c17_member` with `is_bitfield`, `bit_offset`, and `bit_width`.
- Layout in `parse_struct_union()`:
  - Track bit cursor `bit_off`; align non-bitfield members to `align_sz((bit_off + 7) / 8, ma)`.
  - For bitfields of integer type `T` (`unit_bits = sizeof(T) * 8`), validate
    `0 <= width <= unit_bits` and reject named zero-width bitfields.
  - Zero-width `: 0` advances `bit_off = align_sz(bit_off, unit_bits)` without
    increasing struct alignment or emitting an initializable member.
  - Unnamed bitfields do not increase struct alignment (`max_align`) and are
    skipped by positional initializers (C17 6.7.9p9).
  - Named bitfields contribute `T->align` to `max_align`; when a bitfield does
    not fit in the remaining bits of the current `T`-sized aligned storage unit,
    advance `bit_off` to the next `unit_bits` boundary.
  - Union bitfields all start at `offset = 0, bit_offset = 0`.
- Semantics:
  - Reject `&obj.bf` and `sizeof(obj.bf)` with diagnostic errors (C17
    6.5.3.2p1, 6.5.3.4p1).
  - Read via storage-unit load + shift extraction (`slli` + `srli`/`srai` for
    unsigned/signed, `(v >> bit_offset) & 1` for `_Bool`).
  - Write via read-modify-write on the storage unit, returning the converted
    stored bitfield value (C17 6.5.16p3).
  - Compound assignment (`+=`, `-=`, `|=`, etc.) and `++`/`--` evaluate the
    enclosing struct/union address once into a temporary pointer and read/write
    the bitfield member through it.
  - Support bitfields in both local and constant global initializers.

### 3. C17 Nested Designator Cursor Continuation (C17 6.7.9p17-20)

Replace the ad-hoc `prev_nested` rejection in both `parse_local_init_rec()` and
`parse_global_init_rec()` with an explicit bounded subobject cursor stack
(`depth <= 32`) for braced aggregate initializers:

- A designator chain (`.` / `[idx]`, including descent through anonymous nested
  `struct`/`union`s) resets the cursor to the enclosing braced aggregate and
  pushes every traversed aggregate frame down to the designated subobject.
- After initializing the current subobject, the cursor advances to the next
  initializable subobject in C17 6.7.9p17-20 order (stepping array index,
  skipping unnamed bitfields in structs, popping completed arrays/structs/unions
  out to the enclosing aggregate).
- Subsequent undesignated initializers initialize the cursor's current
  subobject, descending into nested unbraced aggregates when appropriate (while
  preserving compatible local struct/union value initializers and string
  literals for `char[]`), and updating incomplete outer array bounds.

### 4. `-O` Direct-Operand Fast Paths and Basic-Block RV64 Peephole Pass

- Parse `-O0` (level `0`), `-O` / `-O1` / `-O2` / `-O3` / `-Os` (level `1`) in
  `c17_main.c` and expose `c17_codegen_opt(..., int opt_level, ...)` (defaulting
  `c17_codegen()` and CLI invocations without `-O0` to `opt_level = 1`).
- At `opt_level >= 1`:
  - **Direct-operand codegen**: emit single-instruction frame loads (`ld/lw/...
    a0, off(s0)`) and direct frame stores (`sd/sw/... a0, off(s0)`) for scalar
    local variables within 12-bit signed offset; avoid stack push/pop on binary
    operations with pure `ND_NUM` immediates (using `addi`/`addiw`,
    `slli`/`srli`/`srai`, `andi`/`ori`/`xori`, power-of-2 shift multiply, or
    direct `mv t0, a0; li t1, imm`) and simple local scalar RHS variables.
  - **Post-emission basic-block RV64 peephole pass** (before jump backpatching,
    strictly respecting label, symbol, relocation-pair, and branch barriers,
    remapping all offsets via an exact `old_idx -> new_idx` table): remove
    no-op `addi rd, rd, 0`, fold `addi sp, sp, -16; sd rs, 0(sp); ld rd, 0(sp);
    addi sp, sp, 16` into `mv`/nothing, eliminate redundant 64-bit frame reload
    immediately after matching frame store (`sd rs, off(s0); ld rs, off(s0)`),
    fold consecutive `addi sp` adjustments, drop
    redundant `sext.w` (`addiw rd, rd, 0`) after sign-extending 32-bit
    instructions, and remove fall-through tail jumps (`j L` where `L` is the
    next instruction).

## Consequences

- `/bin/c17` supports the complete RV64 LP64 aggregate ABI, bitfields, and C17
  6.7.9 nested-designator continuation, interoperating cleanly with Clang-built
  `/lib/ld.so` libc functions (`div`/`ldiv`/`lldiv`/`imaxdiv`) and unblocking
  Milestone 14.2 (DWARF `.debug_line` + `/bin/mdb`) and Milestone 14.3 (on-target
  stage-2 self-hosting and third-party POSIX C libraries).
- `-O1` meaningfully shrinks `.text` size and removes redundant stack traffic
  while `-O0` preserves unoptimized codegen for debugging and differential tests.
