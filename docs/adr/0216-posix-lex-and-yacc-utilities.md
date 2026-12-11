# ADR-0216: Pure-POSIX `lex` and `yacc` Utilities (`/bin/lyutils`) and Software Development (`SD`) Closure

- Status: Accepted
- Date: 2026-12-11
- Deciders: micros architecture
- Tags: posix, utilities, lex, yacc, sd, self-hosting

## Context

With POSIX `make` and `vi`/`ex` (`ADR-0213`), unified full-POSIX persistent-MFS
packaging (`ADR-0214`), and the native RISC-V64 C17 compiler `/bin/c17` + W^X
runtime `/lib/crt0.elf` (`ADR-0215`), the only remaining POSIX.1-2024 Software
Development (`SD`) utilities absent from `micros` are **`lex`** (lexical
analyzer generator) and **`yacc`** (LALR(1) parser generator).

Adding `lex` and `yacc` directly into `/bin/dutils` would risk pushing
`dutils.elf` past the fixed 256 KiB RAMFS seed ceiling used by the standalone
`test-qemu-posix-dev-utils` workflow. Meanwhile, the unified 4 MiB persistent
MFS root image (`build-os-full-image`) already hosts all multi-call suites and
`/bin/c17` with over 3 MiB free.

## Decision

Introduce a dedicated pure-POSIX C17 multi-call binary **`/bin/lyutils`** under
`user/posix_lex_yacc/` (hardlinked at `/bin/lex` and `/bin/yacc`, registered as
capability-matrix suite `POSIX-UT-08`) with zero kernel or private `micros`
dependencies, and integrate it cleanly with `/bin/make` and `/bin/c17`:

1. **Multi-call dispatcher (`user/posix_lex_yacc/ly_core.h`, `ly_main.c`)**:
   - Dispatches via `argv[0]` basename (`lex`, `yacc`) or explicit
     `/bin/lyutils <lex|yacc> [args...]`.
   - Compiles identically on host Linux (ASan/UBSan CTest `posix-lex-yacc`) and
     RISC-V64 `micros` (`micros_posix_lex_yacc`).

2. **POSIX `lex` (`user/posix_lex_yacc/ly_lex.c`)**:
   - CLI: `lex [-t] [-n | -v] [file...]` writing `lex.yy.c` (or `stdout` with
     `-t`) and optional statistics on `stderr` with `-v`.
   - Supports all three `%%`-delimited sections, `%{ ... %}` and indented
     verbatim C blocks, named definitions `{NAME}` (with cycle detection),
     inclusive (`%s`/`%S`) and exclusive (`%x`/`%X`) start conditions,
     `%array`/`%pointer`, POSIX table-size directives (`%p`, `%n`, `%a`, `%e`,
     `%o`, `%k`), full `lex` ERE syntax (literals, C escapes, quoted strings,
     `.`, `[...]`/`[^...]` with POSIX classes `[:alpha:]` etc., `*`, `+`, `?`,
     `{m}`, `{m,}`, `{m,n}`, grouping, alternation), `^` BOL anchors, `$` EOL
     anchors, general `r1/r2` trailing context, `<sc>`/`<*>` start-condition
     filters, `<<EOF>>`, `|` fall-through actions, and default `ECHO`.
   - Compiles rules via Thompson NFA construction, byte equivalence-class
     compression (`yy_ec[256]`), and subset construction into a compact
     deterministic finite automaton enforcing POSIX longest-match and
     earliest-rule priority in linear time.
   - Generated C17 scanner provides `yylex`, `yyin`, `yyout`, `yytext`,
     `yyleng`, `yylineno`, `ECHO`, `BEGIN`, `INITIAL`, `input()`, `unput()`,
     `output()`, `yyless()`, `yymore()`, `REJECT`, and `yywrap()`.

3. **POSIX `yacc` (`user/posix_lex_yacc/ly_yacc.c`)**:
   - CLI: `yacc [-dltv] [-b file_prefix] [-p sym_prefix] grammar` writing
     `<prefix>.tab.c`, optional `<prefix>.tab.h` (`-d`), optional
     `<prefix>.output` (`-v`), `#line` omission (`-l`), `YYDEBUG` enablement
     (`-t`), and external symbol prefix remapping (`-p`).
   - Supports `%{ ... %}`, `%token`, `%left`, `%right`, `%nonassoc`, `%type`,
     `%start`, `%union`, explicit token numbers, character-literal tokens,
     empty productions, `%prec`, mid-rule actions, typed/untyped `$$`/`$n`/
     `$<tag>$`/`$<tag>n` and negative stack references (`$0`, `$-1`, ...),
     default `$$ = $1` actions, and POSIX `error` recovery (`yyerrok`,
     `yyclearin`, `YYACCEPT`, `YYABORT`, `YYERROR`).
   - Constructs a true **LALR(1)** automaton using canonical LR(0) item-set
     kernels plus spontaneous lookahead discovery and fixed-point lookahead
     propagation, resolving shift/reduce conflicts by `%left`/`%right`/
     `%nonassoc`/`%prec` precedence (defaulting to shift) and reduce/reduce
     conflicts by earlier grammar rule order, reporting unresolved conflict
     counts to `stderr`.
   - Emits compact row-indexed sparse ACTION/GOTO tables and a stack-safe
     `yyparse()` (200-slot stack fast path with automatic heap growth up to
     `YYMAXDEPTH` freed on exit) that compiles cleanly under both host C17
     compilers and native `/bin/c17`.

4. **Toolchain interoperability (`user/posix_dev_utils/du_make.c`, `user/posix_c17/`)**:
   - Extend `/bin/make` built-in macros (`LEX = lex`, `YACC = yacc`) and
     POSIX inference rules (`.y.c`, `.y.o`, `.l.c`, `.l.o`) alongside `.c.o`.
   - Support POSIX `-ll` and `-ly` in `/bin/c17` (synthesizing standard
     default `yywrap`/`yyerror`/`main` definitions only when absent from user
     objects, so user-defined overrides always win).

5. **Packaging and Verification**:
   - Package `/bin/lyutils` plus hardlinks `/bin/lex` and `/bin/yacc` onto
     `mfs-root.seed.img` in `build-os-full-image`.
   - Verify natively with ASan/UBSan host CTest `posix-lex-yacc` (compiling
     and executing generated scanners/parsers via `/bin/c17`'s RV64IM
     compiler+interpreter as well as testing CLI options, conflicts, error
     recovery, trailing context, start conditions, `%union`, mid-rule actions,
     `REJECT`, and `-p`/`-b`/`-d`/`-v`/`-t`/`-l`).
   - Verify end-to-end on 4-hart QEMU `virt` in `test-qemu-os-full` by running
     `yacc -d` + `lex` + `c17` natively on `/persist` to build and execute an
     expression calculator both before and after a cold reboot.
   - Narrow capability-matrix item `OPT-05` to the remaining obsolete batch
     utility (`uucp`).

## Consequences

- `micros` now ships the complete self-hosting POSIX.1-2024 Software
  Development (`SD`) and C-Language Development (`CD`) userland toolchain
  (`make`, `vi`, `ex`, `c17`/`cc`, `lex`, `yacc`) with zero kernel or ABI
  changes.
- `/bin/dutils` stays comfortably within the 256 KiB RAMFS seed limit for
  `test-qemu-posix-dev-utils`.
- `OPT-05` is narrowed from `(lex, yacc, uucp)` to `(uucp)`.
