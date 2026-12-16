# ADR-0258: On-Target Stage-1 -> Stage-2 -> Stage-3 `/bin/c17` Self-Hosting and Unmodified Upstream `zlib 1.3.1` Ecosystem Build

- Status: Accepted
- Date: 2026-12-16
- Owners: `micros` maintainers

## Context

Through Milestone 14.2 (`ADR-0256`, `ADR-0257`), `/bin/c17` implements the
official RISC-V LP64 psABI struct/union ABI, C17 bitfields, nested-designator
cursor continuation, `-O0`/`-O1` code generation with RV64 peephole
optimization, and standards-compliant DWARF v4 `.debug_line` debugging with
`/bin/mdb`.

Empirical testing of **true on-target self-hosting** (compiling all 5 source
files of `/bin/c17`, ~9,500 lines of C17, inside RISC-V64 QEMU) and compiling
**unmodified upstream `zlib 1.3.1`** surfaced three concrete, real-world gaps
that small synthetic workloads never triggered:

1. **Userland allocator region exhaustion and quadratic free-list scan
   (`lib/posix/posix_alloc.c`)**: `PA_CHUNK_SIZE` was fixed at `16 KiB` and
   all free blocks lived in a single unsorted linked list (`free_head`). Multi-MiB
   compiler translation units (`145 KiB` `c17_lex_parse.c`) exhausted
   `MICROS_VM_REGION_CAPACITY = 256` at ~`2.4 MiB` of heap while spending
   O(N^2) time scanning thousands of small free blocks on every allocation.
2. **Tight 32 KiB main user stack for self-hosted recursive descent
   (`lib/posix/posix_crt.c`)**: While Clang `-Oz` compiles `c17` into tight
   frames, a self-hosted Stage-2 `/bin/c17` binary (compiled without register
   allocation or cross-block stack-slot sharing) needs more than 32 KiB of
   demand-paged recursion headroom on deeply nested expressions.
3. **Missing ISO C17 multi-line function-like macro invocations
   (`user/posix_c17/c17_pp.c`)**: Upstream `zlib 1.3.1` (`deflate.c`,
   `inffast.c`, `inflate.c`, `trees.c`) invokes function-like macros such as
   `Tracevv((...))`, `ZALLOC(...)`, and `Assert(...)` across multiple source
   lines (C17 6.10.3p10), whereas `c17_pp.c` expanded only single physical lines.

## Decision

Deliver **Milestone 14.3** with **zero new kernel syscalls and zero new kernel
privilege bits**:

### 1. Scalable O(1) Segregated Allocator & Demand-Paged 256 KiB Main Stack

- **Allocator (`lib/posix/posix_core.h`, `lib/posix/posix_alloc.c`)**:
  - Replace the single flat free list with `10` power-of-two segregated free
    bins (`16, 32, 64, 128, 256, 512, 1024, 2048, 4096, >4096` bytes) indexed
    by a `uint32_t free_mask` bitmask so common allocations are O(1) without
    linear scans; validate all bin invariants in `micros_posix_alloc_validate()`.
  - Use geometric chunk growth (`16 KiB -> 32 KiB -> 64 KiB -> 256 KiB ->
    512 KiB` as `mapped_bytes` grows, with clean fallback down to `16 KiB` on
    `mmap` failure under tight `RLIMIT_AS`), keeping tiny utilities at `16 KiB`
    while allowing multi-MiB compiler heaps within ~20 `VM` regions.
  - Support in-place forward-coalescing growth in `realloc()`.
- **Main user stack (`lib/posix/posix_crt.c`)**:
  - Pivot `main()` onto a `256 KiB` (`64` demand-paged RW pages + `1` `4 KiB`
    `PROT_NONE` guard page) stack, falling back cleanly to `32 KiB` (`8` pages)
    if `RLIMIT_AS` rejects `256 KiB`, preserving zero extra physical frame cost
    for small processes under Sv39 demand paging.

### 2. ISO C17 Multi-Line Function-Like Macro Invocations in `/bin/c17`

- In `user/posix_c17/c17_pp.c` (`pp_process_text()`), detect when an active
  non-directive source line ends with an unclosed function-like macro
  invocation (tracking string/char literals and nested parentheses while
  ignoring non-macro identifiers).
- Join subsequent physical lines (separated by spaces) until parentheses balance
  (bounded by `PP_MAX_MULTILINE_MACRO_LINES = 64`), expand the complete
  invocation, and emit a `#line` marker afterwards so DWARF line numbers
  remain exact on all following lines. Unterminated invocations reaching EOF
  still emit the exact diagnostic error on the opening line.

### 3. On-Target Sources, Unmodified Upstream `zlib 1.3.1`, and 3-Stage Verification

- Vendor unmodified upstream **zlib 1.3.1** (zlib License, `third_party/zlib/`,
  exact upstream release `v1.3.1` core library sources + official
  `test/example.c` + `LICENSE` + SHA-256 provenance manifest in
  `third_party/zlib/README.txt`, zero project-private source patches).
- Expand the full-OS MFS root seed image (`CMakeLists.txt`) to `4096` blocks
  (`16 MiB`) and populate:
  - `/usr/src/c17/` with the live `user/posix_c17/{c17_core.h,c17_pp.c,
    c17_lex_parse.c,c17_codegen.c,c17_link.c,c17_main.c}` sources;
  - `/usr/src/zlib/` with the unmodified `third_party/zlib/` sources.
- Verify in host ASan/UBSan tests (`posix-libc`, `posix-c17`) and two-boot
  4-hart QEMU **Stage N19** (`tools/run_qemu_os_full.py`):
  1. **True 3-stage `/bin/c17` self-hosting**: Stage 1 (`/bin/c17`) compiles
     all 5 `/usr/src/c17/*.c` files into `/persist/c17_s2`; Stage 2
     (`/persist/c17_s2`) recompiles all 5 `/usr/src/c17/*.c` files into
     `/tmp/c17_s3`; `cmp /persist/c17_s2 /tmp/c17_s3` proves a **bit-for-bit
     identical Stage-2 == Stage-3 fixed point** natively inside QEMU.
  2. **Unmodified upstream `zlib 1.3.1` native build & test**: `/persist/c17_s2`
     compiles all unmodified `zlib 1.3.1` library files into `/persist/libz.a`
     via `/bin/ar`, builds unmodified `test/example.c` into
     `/persist/zlib_example`, and runs it on target (Boot 1 and after cold
     reboot in Boot 2).

## Consequences

- `micros` achieves a true, reproducible, bit-for-bit 3-stage compiler
  bootstrap (`Stage 1 -> Stage 2 == Stage 3`) of its own 9,500-line RISC-V64
  C17 compiler natively inside 4-hart QEMU.
- Real unmodified upstream POSIX C libraries (`zlib 1.3.1`) compile, archive,
  link, and pass their upstream test suites natively on `micros` without
  project-private patches, closing Milestone 14.3.
