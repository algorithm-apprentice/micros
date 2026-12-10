# ADR-0201: POSIX.1-2024 Issue 8 Base Headers, Libc Utilities, and Complete Base Conformance

- Status: Accepted
- Date: 2026-12-10
- Supersedes: None
- Related: ADR-0081, ADR-0164, ADR-0188, ADR-0190, ADR-0195, ADR-0198, ADR-0199, ADR-0200

## Context

Under ADR-0081 and the machine-audited POSIX.1-2024 capability matrix
(`docs/conformance/posix-2024-capability-matrix.json`), `NYI-13` is the sole
remaining `not_yet_implemented` unconditional mandatory Base item after
closing `NYI-01`..`NYI-12`. Closing `NYI-13` completes all unconditional
mandatory ISO C17 and IEEE Std 1003.1-2024 (Issue 8) Base headers and System
Interfaces, enabling honest promotion of `conformance_scope` to
`posix_2024_complete` and `SOM-28` to `complete` while preserving explicit
classifications for unclaimed optional option groups (`OPT-01`..`OPT-05`),
XSI (`XSI-01`), normative ISO C conditional surfaces (`COND-01`..`COND-02`),
and non-prerequisite platform extensions (`FUT-01`).

## Decision

1. **Remaining mandatory Issue 8 Base headers (`include/posix/`)**:
   - `<endian.h>` and `<sys/endian.h>`: `LITTLE_ENDIAN`, `BIG_ENDIAN`,
     `BYTE_ORDER`, and linkable byte-order conversion functions
     `htobe{16,32,64}`, `htole{16,32,64}`, `be{16,32,64}toh`, and
     `le{16,32,64}toh`.
   - `<uchar.h>`: `char16_t`, `char32_t`, `mbrtoc16`, `c16rtomb`, `mbrtoc32`,
     and `c32rtomb` with full UTF-16 surrogate-pair state handling over
     `mbstate_t` and UTF-32 conversion over `micros_mbrtowc_core()` /
     `micros_wcrtomb_core()`.
   - `<nl_types.h>`: `nl_catd`, `nl_item`, `NL_SETD`, `NL_CAT_LOCALE`,
     `catopen()`, `catgets()`, and `catclose()` supporting `NLSPATH` expansion
     (`%N`, `%L`, `%l`, `%t`, `%c`, `%%`) and POSIX `$set` message catalogs.
   - `<monetary.h>`: `strfmon()` and `strfmon_l()` implementing POSIX format
     specifications (`=f`, `^`, `+`, `(`, `!`, `-`, width, `#n`, `.p`, `i`,
     `n`, `%%`, `E2BIG`) over pure-integer `micros_fpfmt_format_f64()`.
   - `<net/if.h>`: `IF_NAMESIZE`, `struct if_nameindex`, `if_nametoindex()`,
     `if_indextoname()`, `if_nameindex()`, and `if_freenameindex()` exposing
     the loopback interface (`index=1`, `"lo"`) consistent with ADR-0178.
   - `<tar.h>` and `<cpio.h>`: complete POSIX ustar and cpio archive constants.
   - `<tgmath.h>`: C17 `_Generic` real type-generic math dispatch over
     `<math.h>` honoring ISO C17 Section 7.25p3 integer-to-`double` promotion
     without requiring `<complex.h>` (`COND-01`).
2. **Remaining mandatory Issue 8 Base libc utilities (`lib/posix/posix_issue8_core.{h,c}`, `lib/posix/posix_issue8.c`, `lib/posix/posix_alloc.c`, `lib/posix/posix_str.c`)**:
   - `<stdlib.h>`: `realpath()` (symlink-resolving canonicalizer with `ELOOP`,
     `ENOTDIR`, `ENOENT`, and `resolved_name == NULL` allocation), `mkstemp()`,
     `mkostemp()` (`O_APPEND`/`O_CLOEXEC`/`O_CLOFORK`/`O_SYNC`), `mkdtemp()`,
     `reallocarray()` (overflow-checked without freeing on failure),
     `qsort_r()` ($O(n \log n)$ in-place heapsort with user context),
     `posix_memalign()`, `aligned_alloc()` (native power-of-two `PA_FLAG_LARGE`
     allocations in `micros_posix_alloc_aligned()`), `lldiv()`/`lldiv_t`,
     `at_quick_exit()`/`quick_exit()`, and `secure_getenv()`.
   - `<unistd.h>` / `<limits.h>`: `GETENTROPY_MAX` (`256`), `_CS_PATH`,
     `confstr()`, and `getentropy()` (rejecting `length > GETENTROPY_MAX` with
     `EIO` and mixing monotonic/wall clocks, process IDs, addresses, and an
     atomic sequence counter through SplitMix64 avalanche rounds).
   - `<string.h>` / `<strings.h>` / `<ctype.h>`: `strlcpy()`, `strlcat()`,
     `memmem()`, `stpcpy()`, `stpncpy()`, `strsignal()`, `memccpy()`,
     `strcoll()`, `strcoll_l()`, `strxfrm()`, `strxfrm_l()`, `strerror_l()`,
     `strcasecmp_l()`, `strncasecmp_l()`, and `<ctype.h>` `*_l()` variants.
   - `<signal.h>`, `<inttypes.h>`, `<dirent.h>`, `<errno.h>`: `SIG2STR_MAX`,
     `sig2str()`, `str2sig()`, `imaxdiv_t`, `imaxabs()`, `imaxdiv()`,
     `wcstoimax()`, `wcstoumax()`, `SCN*` macros, `alphasort()`, `scandir()`,
     and `ENOMSG`.
   - Separate translation units (`posix_issue8_core.c`, `posix_issue8.c`) allow
     `--gc-sections` to add zero bytes to existing static binaries within the
     31-page ELF budget.
3. **Audited ADR-0081 complete conformance closure**:
   - Promote `conformance_scope` to `posix_2024_complete` and `SOM-28` to
     `complete` in `docs/conformance/posix-2024-capability-matrix.{json,md}`
     and canonical status documents after host ASan/UBSan (`posix-issue8`,
     `posix-libc`, `posix-conformance-workload`) and RISC-V64 QEMU
     (`test-qemu-math`, `test-qemu-posix-conformance`, `test-qemu-posix-libc`,
     `test-qemu-posix-base-utils`) verification.

## Consequences

- Closes `NYI-13` and achieves zero `not_yet_implemented` mandatory Base rows
  and `28/28` complete SOM items (`SOM-01`..`SOM-28`) under ADR-0081.
- Unclaimed optional POSIX option groups (`OPT-01`..`OPT-05`), XSI (`XSI-01`),
  normative ISO C conditional surfaces (`COND-01`..`COND-02`), and platform
  extensions (`FUT-01`) remain explicitly documented and machine-checked.
