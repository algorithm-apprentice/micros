# ADR-0201: POSIX.1-2024 Issue 8 Base Headers, Libc Utilities, and Final Mandatory Audit

- Status: Accepted
- Date: 2026-12-10
- Supersedes: None
- Related: ADR-0081, ADR-0164, ADR-0188, ADR-0190, ADR-0195, ADR-0198, ADR-0199, ADR-0200

## Context

Under ADR-0081 and the machine-audited POSIX.1-2024 capability matrix
(`docs/conformance/posix-2024-capability-matrix.json`), `NYI-13` tracks the
remaining audited Issue 8 Base headers (`<endian.h>`, `<sys/endian.h>`,
`<uchar.h>`, `<nl_types.h>`, `<monetary.h>`, `<net/if.h>`, `<tar.h>`,
`<cpio.h>`, `<tgmath.h>`) and libc utilities (`realpath`,
`mkstemp`/`mkdtemp`/`mkostemp`, `confstr`, `getentropy`, `strlcpy`/`strlcat`,
`memmem`, `stpcpy`/`stpncpy`, `strsignal`, `memccpy`, `strcoll`/`strxfrm`,
`reallocarray`, `qsort_r`).

An adversarial ISO C17 / IEEE Std 1003.1-2024 Base audit conducted during the
`NYI-13` review also identified:
- compile-time C17 conditional feature macros (`__STDC_NO_COMPLEX__=1` and
  `__STDC_NO_THREADS__=1`) must be defined explicitly by the POSIX build target
  so `<complex.h>` (`COND-01`) and `<threads.h>` (`COND-03`) are genuinely
  inapplicable to portable C17 code; and
- three remaining groups of unconditional mandatory Issue 8 Base surfaces
  (`NYI-14`..`NYI-16`) must be implemented and verified before honestly
  promoting `conformance_scope` to `posix_2024_complete` and `SOM-28` to
  `complete` under ADR-0081.

## Decision

1. **Issue 8 Base headers (`include/posix/`)**:
   - `<endian.h>` and `<sys/endian.h>`: `LITTLE_ENDIAN`, `BIG_ENDIAN`,
     `BYTE_ORDER`, and linkable byte-order conversion functions
     `htobe{16,32,64}`, `htole{16,32,64}`, `be{16,32,64}toh`, and
     `le{16,32,64}toh`.
   - `<uchar.h>`: `char16_t`, `char32_t`, `mbrtoc16`, `c16rtomb`, `mbrtoc32`,
     and `c32rtomb` with full UTF-16 surrogate-pair state handling over
     `mbstate_t` (including `mbsinit()` awareness of pending surrogates and
     C17 `s == NULL` equivalence) and UTF-32 conversion.
   - `<nl_types.h>`: `nl_catd`, `nl_item`, `NL_SETD`, `NL_CAT_LOCALE`,
     `catopen()` (using `secure_getenv("NLSPATH")`), `catgets()`, and
     `catclose()` supporting `NLSPATH` expansion (`%N`, `%L`, `%l`, `%t`, `%c`,
     `%%`) and POSIX `$set`/`$quote` message catalogs.
   - `<monetary.h>`: `strfmon()` and `strfmon_l()` implementing POSIX format
     specifications (`=f`, `^`, `+`, `(`, `!`, `-`, width, `#n`, `.p`, `i`,
     `n`, `%%`, `Inf`/`NaN` handling, `E2BIG`) over pure-integer
     `micros_fpfmt_format_f64()`.
   - `<net/if.h>`: `IF_NAMESIZE`, `struct if_nameindex`, `if_nametoindex()`,
     `if_indextoname()`, `if_nameindex()` (`ENOBUFS` on allocation failure),
     and `if_freenameindex()` exposing loopback (`index=1`, `"lo"`).
   - `<tar.h>` and `<cpio.h>`: complete POSIX ustar and cpio archive constants.
   - `<tgmath.h>`: C17 `_Generic` real type-generic math dispatch over
     `<math.h>` honoring ISO C17 Section 7.25p3 integer-to-`double` promotion.
   - `<inttypes.h>`: complete LP64 ISO C17 `PRI*` and `SCN*` format macros
     (exact, `LEAST`, `FAST`, `MAX`, `PTR`), `imaxabs`, `imaxdiv`, `wcstoimax`,
     and `wcstoumax`.
   - Define `-D__STDC_NO_COMPLEX__=1` and `-D__STDC_NO_THREADS__=1` in
     `micros_add_posix_application` so `COND-01` and `COND-03` hold at compile
     time.
2. **Issue 8 Base libc utilities (`lib/posix/posix_issue8_core.{h,c}`, `lib/posix/posix_issue8.c`, `lib/posix/posix_alloc.c`, `lib/posix/posix_str.c`)**:
   - `<stdlib.h>`: `realpath()` (symlink-resolving canonicalizer with `ELOOP`,
     `ENOTDIR`, `ENOENT`, truncated `readlink()` `ENAMETOOLONG` detection, and
     `resolved_name == NULL` allocation), `mkstemp()`, `mkostemp()`
     (`O_APPEND`/`O_CLOEXEC`/`O_CLOFORK`; `[SIO]` `O_SYNC` remains unclaimed
     under `OPT-01` and rejected with `EINVAL` before mutating `template`),
     `mkdtemp()`, `reallocarray()`, `qsort_r()`, `posix_memalign()`,
     `aligned_alloc()` (C17 DR 460 arbitrary sizes over native `PA_FLAG_LARGE`
     allocations in `micros_posix_alloc_aligned()`), `lldiv()`/`lldiv_t`,
     spinlock-synchronized `at_quick_exit()`/`quick_exit()`, and
     `secure_getenv()`.
   - `<unistd.h>` / `<limits.h>`: `GETENTROPY_MAX` (`256`), `_CS_PATH`,
     `confstr()`, and `getentropy()` (rejecting `length > GETENTROPY_MAX` with
     `EIO` and mixing clocks, PIDs, addresses, and an atomic counter through
     SplitMix64 avalanche rounds).
   - `<string.h>` / `<strings.h>` / `<ctype.h>` / `<signal.h>` / `<dirent.h>`:
     `strlcpy()`, `strlcat()`, `memmem()`, `stpcpy()`, `stpncpy()`,
     `strsignal()`, `memccpy()`, `strcoll()`, `strcoll_l()`, `strxfrm()`,
     `strxfrm_l()`, `strerror_l()`, `strcasecmp_l()`, `strncasecmp_l()`,
     `<ctype.h>` `*_l()`, `SIG2STR_MAX`, `sig2str()`, `str2sig()`,
     `alphasort()`, `scandir()`, and `ENOMSG`.
3. **Honest ADR-0081 tracking of remaining audited Issue 8 Base gaps (`NYI-14`..`NYI-16`)**:
   - Keep `conformance_scope: "posix_2024_subprofile_baseline"` and
     `SOM-28: "subprofile_verified"` while explicitly tracking:
     - `NYI-14`: service/runtime Issue 8 Base interfaces (`F_OFD_*` OFD locks,
       `MSG_CMSG_CLOFORK`, `posix_getdents`/`struct posix_dent`, `fexecve`,
       `waitid`, `getresuid`/`getresgid`/`setresuid`/`setresgid`, `dladdr`,
       `O_TTY_INIT`, `posix_close`/`POSIX_CLOSE_RESTART`);
     - `NYI-15`: remaining `<wchar.h>` wide formatted I/O and locale helpers
       (`fwprintf`/`wprintf`/`vfwprintf`/`vwprintf`,
       `fwscanf`/`wscanf`/`swscanf`/`vfwscanf`/`vwscanf`/`vswscanf`,
       `open_wmemstream`, `wcscoll_l`, `wcsxfrm_l`, `wcscasecmp_l`,
       `wcsncasecmp_l`);
     - `NYI-16`: `<libintl.h>` + message utilities (`gencat`, `gettext`,
       `ngettext`, `msgfmt`, `xgettext`), `psiginfo`/`psignal`, `strftime_l`,
       `getsubopt`, remaining `<errno.h>` Base macros, `_CS_V8_*`/`_POSIX_V8_*`,
       and `<netdb.h>` database iterators.

## Consequences

- Closes `NYI-13` with 66 verified public headers (`include/posix/`) and zero
  code bloat in static binaries that do not call Issue 8 utilities.
- Enforces `COND-01` (`__STDC_NO_COMPLEX__=1`) and `COND-03`
  (`__STDC_NO_THREADS__=1`) at compile time.
- Preserves strict ADR-0081 honesty until `NYI-14`..`NYI-16` are closed.
