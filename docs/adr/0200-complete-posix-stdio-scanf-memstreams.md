# ADR-0200: Complete POSIX.1-2024 `<stdio.h>` (`*scanf`, Memory Streams, `freopen`, `tmpfile`, `getdelim`, `asprintf`, `fgetpos`)

- Status: Accepted
- Date: 2026-12-10
- Supersedes: None
- Related: ADR-0081, ADR-0164, ADR-0188, ADR-0194, ADR-0195, ADR-0198, ADR-0199

## Context

Under ADR-0081 and the POSIX.1-2024 conformance matrix, `NYI-12` tracks the
remaining unconditional mandatory ISO C17 and IEEE Std 1003.1-2024 Base
`<stdio.h>` interfaces not yet implemented in `lib/posix/`:

- formatted input (`scanf`, `fscanf`, `sscanf`, `vscanf`, `vfscanf`, `vsscanf`);
- dynamic line input (`getline`, `getdelim`) and allocating formatted output
  (`asprintf`, `vasprintf`, plus `%n` in `printf`);
- stream reopening (`freopen`), anonymous temporary files (`tmpfile`, `tmpnam`),
  controlling terminal path (`ctermid`), and opaque file positioning (`fpos_t`,
  `fgetpos`, `fsetpos`);
- memory-backed streams (`fmemopen`, `open_memstream`);
- mandatory `<stdio.h>` macros (`L_ctermid`, `L_tmpnam`, `TMP_MAX`).

At the same time, static RV64IMAC POSIX application binaries (`butils.elf`,
`conftest.elf`) operate at a 31-page image budget (ADR-0186), so adding
`<stdio.h>` features must not bloat binaries that do not call `*scanf` or
memory streams.

## Decision

1. **Optional `FILE` backend vtable (`struct micros_stdio_backend`)**:
   - Extend `struct __micros_file` in `lib/posix/posix_stdio.c` with an
     optional `const struct micros_stdio_backend *backend` and `void *backend_ctx`
     (`NULL` for regular file-descriptor streams).
   - All open streams (file-descriptor and memory-backed) remain in the
     existing `FOPEN_MAX` table so `fflush(NULL)`, exit-time flushing,
     `flockfile`/`funlockfile`, cancellation guards, `ungetc`/`ungetwc`,
     `fwide`, `fgetpos`/`fsetpos`, `getdelim`, and `vfscanf` work uniformly.
   - `fileno()` fails with `EBADF` when `stream->fd < 0` (memory streams).
   - `fmemopen()` and `open_memstream()` live in separate translation units
     (`lib/posix/posix_memstream_core.c` and `lib/posix/posix_memstream.c`),
     so `--gc-sections` omits them completely from binaries that do not use
     memory streams.
2. **Host-testable `scanf` and memory-stream cores**:
   - Implement `micros_scanf_run()` in `lib/posix/posix_scanf_core.{h,c}`
     using caller-supplied `getc`/`ungetc` callbacks, supporting all ISO C17
     and POSIX.1-2024 conversions (`d`, `i`, `o`, `u`, `x`, `X`, `a`, `A`, `e`,
     `E`, `f`, `F`, `g`, `G`, `c`, `s`, `[...]`, `p`, `n`, `%`), all length
     modifiers (`hh`, `h`, `l`, `ll`, `j`, `z`, `t`, `L`), field widths,
     assignment suppression (`*`), POSIX `%m` dynamic allocation, wide
     conversions (`%lc`, `%ls`, `%l[...]`) via `micros_mbrtowc_core()`,
     IEEE-754 float parsing via `micros_fpfmt_strto{f,d}_bits()`, POSIX `%n$`
     numbered arguments, single-character pushback (`<= 1` `ungetc`) for all
     standard and ASCII-scanset conversions, and a 4-byte LIFO pushback stack
     in `struct __micros_file` for non-ASCII UTF-8 `%l[...]` scansets.
   - Implement `fmemopen` and `open_memstream` buffer state machines in
     `lib/posix/posix_memstream_core.{h,c}`, including `size == 0`,
     caller-supplied and auto-allocated buffers, `open_memstream()` backward
     seek + `fflush()` NUL-termination with non-destructive byte save/restore,
     and forward seek zero-fill on write.
   - Verify both cores under host ASan + UBSan (`posix-scanf` CTest).
3. **Stream lifecycle and POSIX.1-2024 contracts**:
   - `fpos_t` is `typedef struct __micros_fpos { off_t __offset; } fpos_t;`;
     `fgetpos()`/`fsetpos()` delegate to locked `ftello()`/`fseeko()`.
   - `freopen()` flushes and closes the original stream first (reusing the
     `FILE` slot in place and clearing orientation, EOF, error, and pushback),
     supports `pathname == NULL` mode changes on fd-backed streams, and releases
     non-static stream slots cleanly under the table lock on failure.
   - `tmpfile()` creates an exclusive `0600` file (`O_RDWR | O_CREAT | O_EXCL`)
     under `/tmp` (falling back to `/` on minimal RAMFS images without `/tmp`)
     and immediately `unlink()`s it, relying on ADR-0198 `st_nlink == 0`
     lifecycle reclamation on `fclose()` or process exit.
   - `getdelim()`/`getline()` preserve embedded NUL bytes and grow buffers via
     `realloc()` with `SSIZE_MAX` overflow checks (`EOVERFLOW`).
   - `asprintf()`/`vasprintf()` measure with `micros_posix_vsnprintf(NULL, 0, ...)`
     and allocate exact-sized buffers (setting `*ptr = NULL` on error).

## Consequences

- Closes `NYI-12`, completing 100% of unconditional mandatory ISO C17 and
  IEEE Std 1003.1-2024 Base `<stdio.h>` macros, types, and functions.
- Adds zero code size to static binaries that do not reference `*scanf` or
  memory streams.
- Leaves only `NYI-13` open before full POSIX.1-2024 Base conformance.
