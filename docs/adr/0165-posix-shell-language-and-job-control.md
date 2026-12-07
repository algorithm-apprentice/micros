# ADR-0165: POSIX Shell Language and Interactive Job-Control Shell

- Status: Accepted
- Date: 2026-12-07
- Milestone: Milestone 10 (POSIX Shell and Utilities, Slice 1, `SOM-18`)
- Related:
  - [ADR-0079](0079-production-init-shell-and-basic-commands.md)
  - [ADR-0081](0081-complete-posix-compatible-system-goal.md)
  - [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md)
  - [ADR-0156](0156-vfs-posix-descriptors-and-pipes.md)
  - [ADR-0157](0157-transactional-exec-image-replacement.md)
  - [ADR-0158](0158-copy-on-write-fork-and-shared-vm-frames.md)
  - [ADR-0160](0160-posix-signals-and-asynchronous-delivery.md)
  - [ADR-0161](0161-process-groups-sessions-and-job-control.md)
  - [ADR-0164](0164-public-posix-headers-and-freestanding-libc.md)
  - [Staged-omission manifest](../research/posix-staged-omission-manifest.md) (`SOM-18`)

## Context

Milestone 9 delivered the POSIX system substrate (dynamic VM, descriptors and
pipes, transactional `exec`, copy-on-write `fork`, VFS namespace mutations and
FIFOs, signals, process groups and job control, credentials, clocks and timers,
and public POSIX headers plus freestanding C17 libc under ADR-0164).

The v0.1 `/bin/sh` (`user/shell/`) remains a bounded simple-command foreground
spawner without quoting, variables, redirection, pipelines, control flow,
subshells, scripting, or job control (`SOM-18`). Milestone 10 requires a real
POSIX command language shell implemented strictly against the public POSIX
headers (`include/posix/`) and freestanding libc (`lib/posix/`).

## Decision

### 1. Pure Standard POSIX C Shell (`user/posix_sh/`)

Implement a POSIX command-language shell in `user/posix_sh/` with **zero
`micros/*.h` includes**, built via `micros_add_posix_application()` against
`include/posix/` and `lib/posix/`:

- **Portable host-tested frontend (`psh_core.h`, `psh_lexer.c`, `psh_parse.c`,
  `psh_expand.c`)**:
  - POSIX lexical quoting (`'...'`, `"..."`, `\`), comments (`#`), assignment
    words (`NAME=VALUE`), reserved words (`if`, `then`, `elif`, `else`, `fi`,
    `while`, `until`, `do`, `done`, `for`, `in`, `!`), and operators (`|`,
    `||`, `&&`, `&`, `;`, `(`, `)`, `<`, `>`, `>>`, `>|`, `<&`, `>&`, optional
    leading fd digits).
  - Recursive-descent AST parser covering simple commands, redirections,
    multi-stage pipelines with optional `!` negation, `&&`/`||` AND-OR lists,
    `;`/newline sequential lists, `&` asynchronous lists, subshells `(...)`,
    and compound commands (`if`/`elif`/`else`/`fi`, `while`/`until`, `for`).
  - Word expansion covering `$NAME`, `${NAME}`, `${NAME:-word}`,
    `${NAME-word}`, `${NAME:+word}`, `${NAME+word}`, `${#NAME}`, `$?`, `$$`,
    `$!`, `$#`, `$0`..`$9`, `$*`, `$@`, tilde expansion (`~`), `IFS` field
    splitting of unquoted expansions, quote removal, and wildcard globbing
    (`*`, `?`, `[...]`) via `psh_glob_match()` and `<dirent.h>`.
- **Target runtime (`psh_vars.c`, `psh_jobs.c`, `psh_builtins.c`, `psh_exec.c`,
  `psh_main.c`)**:
  - Shell-local and `export`ed variables, per-command temporary assignments,
    positional parameters (`$1..$N`), and shell options (`-e`, `-u`, `-x`).
  - Redirections (`<`, `>`, `>>`, `>|`, `N<&M`, `N>&M`, `N>&-`, `N<&-`) with
    descriptor save/restore (`F_DUPFD_CLOEXEC`) for builtins.
  - Multi-stage pipelines via `pipe()`/`fork()`/`dup2()`/`execve()`, `PATH`
    resolution (exit status `127` on `ENOENT`, `126` on `EACCES`), subshells,
    and compound-command control flow (`break`, `continue`).
  - Interactive job control (`setpgid`, `tcsetpgrp`, `waitpid(..., WUNTRACED)`,
    `SIGINT`/`SIGQUIT`/`SIGTSTP`/`SIGTTIN`/`SIGTTOU` handling, `jobs`, `fg`,
    `bg`, `wait`) and signal `trap` actions (`EXIT`, `INT`, `TERM`, `HUP`,
    `USR1`, `USR2`).
  - Builtins: `:`, `true`, `false`, `exit`, `cd`, `pwd`, `echo`, `export`,
    `unset`, `set`, `shift`, `break`, `continue`, `eval`, `.`, `umask`, `exec`,
    `test`/`[`, `read`, `kill`, `jobs`, `fg`, `bg`, `wait`, `trap`.
  - Invocation modes: interactive TTY prompt (`PS1`, default `micros$ `),
    `-c command_string`, script file execution (`sh script [args...]`), and
    non-interactive stdin.

### 2. Dynamic `mmap` Bounce-Client Allocation in `lib/posix/posix_crt.c`

To keep POSIX applications including the full POSIX shell cleanly within the
existing 15-page application ELF image policy (`MICROS_APPLICATION_IMAGE_PAGE_MAX
= 15`) without relaxing VM or ELF policy, `lib/posix/posix_crt.c` allocates its
two 4096-byte async-signal-safe bounce client pages via anonymous `mmap()` at
startup in `micros_application_main()` rather than pinning 4096-byte-aligned
static `.bss` pages inside the ELF image. `micros_posix_acquire_client()`
touches the claimed bounce page before any grant creation so copy-on-write
children always split the bounce page writable prior to service write-grants.

### 3. Build and Verification Integration

- Keep v0.1 `/bin/sh` (`user/shell/`) intact for `test-qemu-shell` and the
  existing Milestone 9 probe images.
- Add `MICROS_BUILD_POSIX_SHELL_TEST` (`riscv64-posix-shell-test` /
  `test-qemu-posix-shell`), which replaces `/bin/sh` in the userland seed with
  the POSIX shell (`user/posix_sh/`) so production `init` (PID 1) directly
  spawns it as the foreground interactive shell on QEMU `virt`.
- Verify the portable parser, lexer, expander, and glob matcher under host
  ASan/UBSan (`posix-shell` CTest, including randomized stress testing with
  zero leaks) and verify real interactive pipelines, redirections, quoting,
  variables, control flow, subshells, globbing, traps, background jobs,
  scripts, and `-c` execution on RISC-V64 QEMU with `resources=baseline`.

## Consequences

- `micros` gains a genuine, pure standard POSIX C shell exercising the full
  Milestone 9 kernel/PM/VFS/VM/TTY/libc stack with zero private `micros/*.h`
  dependencies and zero changes to kernel or ELF security policy.
- Remaining POSIX shell language features (command substitution `$(...)`,
  arithmetic expansion `$((...))`, here-documents `<<`, `case`, and shell
  functions) remain explicitly tracked under `SOM-18` for incremental expansion
  alongside Milestone 10 utilities (`SOM-19`).
