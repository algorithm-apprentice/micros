# ADR-0186: Complete POSIX Shell Language and 31-Page Static Application Images (SOM-18)

- Status: Accepted
- Date: 2026-12-09
- Milestone: Milestone 10 (POSIX Shell and Utilities, `SOM-18` completion)
- Related:
  - [ADR-0050](0050-post-handoff-elf-spawn.md)
  - [ADR-0081](0081-complete-posix-compatible-system-goal.md)
  - [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md)
  - [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)
  - [ADR-0165](0165-posix-shell-language-and-job-control.md)
  - [Staged-omission manifest](../research/posix-staged-omission-manifest.md) (`SOM-18`, `SOM-19`, `SOM-28`)

## Context

[ADR-0165](0165-posix-shell-language-and-job-control.md) delivered the pure
standard POSIX C shell (`user/posix_sh/`, zero `micros/*.h` includes) covering
quoting, variables, `IFS` splitting, globbing, redirections, pipelines, lists,
subshells, `if`/`while`/`until`/`for`, interactive job control, traps, and
POSIX builtins, leaving command substitution (`$(...)` and backticks),
arithmetic expansion (`$((...))`), here-documents (`<<` and `<<-`), `case`,
brace groups (`{ ...; }`), shell functions (`name() body` and `return`), and
pattern-stripping/assign/error parameter modifiers explicitly deferred under
`SOM-18`.

Measuring `applications/sh.elf` shows it already occupies all 15 static image
pages allowed by the early v0.1 ADR-0050 limit (`MICROS_APPLICATION_IMAGE_PAGE_MAX
= 15`, 60 KiB: 13 pages `.text`, 1 page `.rodata`, 1 page `.data/.bss`), with
only 104 bytes remaining in `.rodata` and 1,200 bytes in `.text`, while
`applications/putils.elf` also sits at 15/15 pages. Meanwhile:

- `MICROS_APPLICATION_EXECUTABLE_SIZE_MAX` is already `131072` bytes (128 KiB,
  32 pages);
- `MICROS_VM_DYNAMIC_BASE` begins at `0x0000000040200000`, leaving the entire
  first Sv39 L0 leaf page table (`0x40000000..0x401fffff`, 512 pages) dedicated
  to the static ELF image with zero extra page-table frames; and
- completing `SOM-18`, specialized `SOM-19` utilities (`sed`, `awk`, `find`,
  `xargs`, `diff`, `pax`), and representative unchanged Milestone 11 (`SOM-28`)
  applications statically linked against `lib/posix/` (~28 KiB) requires more
  than 32 KiB of application code above libc.

## Decision

### 1. Align Static Application Image Capacity to 31 Pages (`124 KiB`)

Raise the static application ELF image ceiling from 15 to 31 pages, aligning it
with the existing 128 KiB executable file limit and single Sv39 L0 image page
table:

- `include/micros/spawn.h`:
  - `MICROS_APPLICATION_IMAGE_PAGE_MAX = 31` (`0x40000000..0x4001f000`, 124 KiB)
  - `MICROS_APPLICATION_RESIDENT_PAGE_MAX = 32` (31 image pages + 1 initial stack
    page = 128 KiB; `MICROS_APPLICATION_EXECUTABLE_SIZE_MAX = 131072` unchanged)
- `include/micros/vm.h` and `servers/vm/vm_core.h`:
  - `MICROS_VM_FORK_CLONE_PLAN_SIZE = 320` (reflecting `data_frames[32]`)
  - `MICROS_VM_MAPPING_RECORD_SIZE = 896` (36 entries per process record, keeping
    `struct micros_vm_state` within 56 pages and `micros-vm-server.elf` within
    its unchanged 200-page resident budget)
- `include/micros/vm_file.h`:
  - Relocate `MICROS_VM_FILE_ADDRESS` from `0x40010000` (ADR-0154) to
    `0x40020000` so the asynchronous file-backed VM slot remains cleanly above
    the 31-page static ELF window (`0x40000000..0x4001f000`) while staying in
    the same 2 MiB Sv39 L0 leaf page table (`0x40000000..0x40200000`).
- `lib/runtime/application.ld`:
  - `ASSERT(__micros_user_image_end <= 0x000000004001f000, "application image exceeds thirty-one pages")`
- `tools/application_elf_policy.py`:
  - `IMAGE_PAGE_MAX = 31`
- No change to Sv39 page-table depth, `MICROS_VM_DYNAMIC_BASE` (`0x40200000`),
  `MICROS_APPLICATION_STACK_TOP` (`0x80000000`), `PT_LOAD` W^X / 3-segment
  policy, or kernel/VM/PM/VFS authority boundaries.

### 2. 32 KiB Demand-Paged Guarded Main Stack, Signal-Stack Fault Forwarding, and Static-Stack `fork()` Trampoline

Static application startup provides a single 4 KiB initial stack page
(`0x7ffff000..0x80000000`), leaving ~3.5 KiB below `argv`/`envp`/`auxv` --
insufficient for nested recursive command substitution (`$(...)` inside
recursive shell functions) or deep recursive POSIX C programs. Meanwhile,
kernel `fork()` (`prepare_fork`) validates `sp` and writes the child `pid=0`
IPC reply into the private writable static stack page cloned during Phase 2
(`FORK_STATIC`) before dynamic COW regions are cloned in Phase 5
(`FORK_DYNAMIC`), and kernel signal delivery (`scheduler_runtime_deliver_staged_signal`)
writes the user `sigframe` onto `sp` directly from S-mode.

To lift the 4 KiB stack ceiling for all POSIX applications cleanly with zero
extra physical memory for shallow programs:

- `lib/posix/posix_crt.c` allocates a 36 KiB anonymous `mmap` region at startup
  (1 `PROT_NONE` 4 KiB guard page + 8 demand-paged RW stack pages = 32 KiB
  usable main stack), checks `mprotect()` status (unmapping and falling back to
  the static stack on failure), records the idle lower portion of the static
  stack page as `crt_static_fork_sp`, touches only the top stack page, and
  pivots `sp` via `micros_posix_pivot_stack()` in `lib/posix/posix_pthread_ctx.S`
  before invoking `main(argc, argv)`.
- `lib/posix/posix_unistd.c` `fork()` invokes `micros_posix_fork_call()`, which
  checks the caller's live `sp` and, only when running outside
  `[MICROS_APPLICATION_STACK_BASE, MICROS_APPLICATION_STACK_TOP]` (preserving
  async-signal safety if `fork()` is called on the static stack), temporarily
  switches `sp` onto `crt_static_fork_sp` via `micros_posix_call_on_stack()`
  across `micros_application_fork()`, then restores the caller's dynamic `sp` in
  both parent and child (also enabling `fork()` from `pthread_create()` stacks).
- `kernel/vm/vm_dynamic_syscall.c` and `kernel/scheduler/scheduler_return.c`:
  when `scheduler_runtime_deliver_staged_signal()` translates a dynamic-range
  stack address (`[MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_LIMIT)`) that is
  not yet resident (demand-zero) or is read-only (post-`fork()` COW), the kernel
  forwards a `MICROS_EXCEPTION_STORE_PAGE_FAULT` notification to VM via
  `micros_vm_dynamic_enqueue_vm_fault()`, preserves `thread->signal_frame_pending`
  and `runtime->selected_context`, and retries signal-frame delivery after VM
  resolves the page (while VM still kills the process with `SIGSEGV` if the
  address is unmapped or hits the `PROT_NONE` guard page).

### 3. Complete the POSIX.1-2024 Shell Command Language (`user/posix_sh/`, `SOM-18`)

Complete all remaining POSIX.1-2024 Shell Command Language constructs strictly
against `include/posix/` and `lib/posix/` (zero `micros/*.h` includes):

- **Lexer (`user/posix_sh/psh_lexer.c`)**:
  - Operators `;;` (`PSH_TOK_DSEMI`), `<<` (`PSH_TOK_DLESS`), `<<-`
    (`PSH_TOK_DLESSDASH`), and `<>` (`PSH_TOK_LESSGREAT`).
  - Balanced word scanning across nested `$(...)` (respecting inner quotes,
    comments, and `case` clause `)` tokens), `$((...))`, and legacy `` `...` ``
    backtick substitutions.
  - Multi-here-document collection queued across physical newlines in
    left-to-right order, distinguishing quoted (verbatim) vs unquoted
    (expandable) delimiters and stripping leading `<tab>` characters for `<<-`.
- **Parser and AST Ownership (`user/posix_sh/psh_parse.c`)**:
  - `case word in [ ( ] pat | pat ) compound_list ;; ... esac [redirs]`
    (`PSH_NODE_CASE`).
  - Brace compound group `{ compound_list; } [redirs]` (`PSH_NODE_BRACE`).
  - Function definition `name() compound_command [redirs]`
    (`PSH_NODE_FUNCDEF`), supporting any compound command body (`{ ...; }`,
    `(...)`, `if`, `while`, `until`, `for`, `case`).
  - Here-document redirections (`PSH_REDIR_HEREDOC`, `PSH_REDIR_HEREDOC_LIT`)
    and read-write redirection (`PSH_REDIR_RW`, `<>`).
  - Deep AST cloning (`psh_node_clone()`) so defined shell functions own an
    independent copy of their body AST that safely outlives temporary `eval` or
    command-line parses.
- **Portable Arithmetic Evaluator (`user/posix_sh/psh_arith.c`)**:
  - Host-tested 64-bit signed integer recursive-descent evaluator for `$((...))`
    supporting comma `,`, right-associative assignment (`=`, `+=`, `-=`, `*=`,
    `/=`, `%=`, `<<=`, `>>=`, `&=`, `^=`, `|=`), short-circuit ternary `?:`,
    short-circuit `||`/`&&`, bitwise `|`/`^`/`&`, equality `==`/`!=`,
    relational `<`/`<=`/`>`/`>=`, shifts `<<`/`>>`, additive `+`/`-`,
    multiplicative `*`/`/`/`%`, unary `+`/`-`/`!`/`~`, parentheses,
    decimal/octal/hex literals, shell variable lookup/assignment, explicit
    division/modulo-by-zero rejection, and unsigned overflow-safe arithmetic
    (zero undefined behavior under UBSan).
- **Expander (`user/posix_sh/psh_expand.c`)**:
  - Command substitution `$(...)` and `` `...` `` (stripping trailing newlines,
    propagating exit status, applying `IFS` field splitting and globbing only
    when unquoted).
  - Arithmetic expansion `$((...))` (performing inner parameter/command
    expansion prior to `psh_eval_arith()`).
  - Here-document body expansion (`psh_expand_heredoc()`): expands `$var`,
    `${...}`, `$(...)`, `` `...` ``, `$((...))`, and backslash escapes before
    `$`, `` ` ``, `\`, and newline while keeping single and double quotes
    literal.
  - Complete POSIX parameter modifiers: `${VAR:=word}`, `${VAR=word}`,
    `${VAR:?word}`, `${VAR?word}`, `${VAR#pattern}`, `${VAR##pattern}`,
    `${VAR%pattern}`, `${VAR%%pattern}`, plus POSIX multi-word `"$@"` field
    preservation.
- **Runtime and Builtins (`user/posix_sh/psh_exec.c`, `psh_builtins.c`, `psh_vars.c`)**:
  - Command substitution execution via `pipe()` + `fork()` + `psh_eval_string()`
    in child + `waitpid()` status capture.
  - Deadlock-free here-document pipe delivery (direct write when body is at
    most 2048 bytes; forked writer child for larger bodies).
  - Function registry (`sh->funcs`) with bounded call depth, saved/restored
    positional parameters (`$1..$N`, `$#`, `$*`, `$@`), `return [n]` unwinding,
    `unset [-v|-f]`, `command [-v]` (bypassing shell functions), and
    `readonly` variable protection.

### 4. Verification

- Host ASan/UBSan tests (`posix-shell`, `spawn-abi`, `vm-core`, `vm-handoff`,
  `frame-ownership`, `elf-spawn-model`, `test_check_application_elf.py`)
  covering the 31-page ELF boundary and every new shell lexer, parser,
  arithmetic, expansion, AST-clone, and randomized fuzz invariant.
- Live RISC-V64 QEMU integration gate (`test-qemu-posix-shell`) exercising
  nested `$(...)`, backticks, `$((...))` with variable mutation, `<<` / `<<-` /
  quoted here-docs, `case`, `{ ...; }`, recursive shell functions with `return`
  and `unset -f`, `command -v`, `readonly`, `${#}`/`${##}`/`${%}`/`${%%}`/
  `${:=}`, `"$@"`, and exact `resources=baseline` teardown, alongside full VM,
  fork, exec, and shell QEMU regression gates.

## Consequences

- `SOM-18` reaches complete POSIX.1-2024 Shell Command Language coverage in pure
  standard POSIX C17 with zero kernel or private-API changes.
- Static POSIX applications gain up to 31 image pages (124 KiB), unblocking
  `SOM-18`, specialized `SOM-19` utilities, and Milestone 11 (`SOM-28`)
  conformance suites and representative unchanged applications while preserving
  the single-L0-table Sv39 layout and W^X ELF policy.
