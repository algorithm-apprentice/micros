# ADR-0195: POSIX.1-2024 Wide/Multibyte Characters, Wide Character Classification, Character-Set Conversion, and C.UTF-8 Locale

- Status: Accepted
- Date: 2026-12-10
- Related: ADR-0081, ADR-0164, ADR-0188, ADR-0194

## Context

After closing `NYI-04` (ADR-0194), only two mandatory POSIX.1-2024 Base items
remain in `docs/conformance/posix-2024-capability-matrix.json`: `NYI-06`
(`<wchar.h>`, `<wctype.h>`, `<iconv.h>`, and multibyte `<stdlib.h>` / locale
support) and `NYI-07` (remaining mandatory Base utilities).

`micros` previously provided only single-byte `"C"`/`"POSIX"` locale support
in `lib/posix/posix_locale.c` and omitted `EILSEQ`, `MB_LEN_MAX`/`MB_CUR_MAX`,
`<langinfo.h>`, `<wchar.h>`, `<wctype.h>`, and `<iconv.h>`. IEEE Std
1003.1-2024 mandates the `C.UTF-8` locale alongside `C`/`POSIX`, restartable
and stateless multibyte/wide conversion routines, wide string/memory/stdio
formatting functions, wide character classification and case mapping, and
`<iconv.h>` character-set conversion.

## Decision

1. **Error code, locale, and `<langinfo.h>` foundation**:
   - Define `EILSEQ = 84` (`MICROS_POSIX_EILSEQ = 84`) in
     `include/posix/errno.h`, `lib/posix/posix_core.h`, and
     `lib/posix/posix_err.c` (`"Invalid or incomplete multibyte or wide character"`).
   - Define `MB_LEN_MAX = 4` in `include/posix/limits.h` and
     `MB_CUR_MAX` (`__micros_mb_cur_max()`) in `include/posix/stdlib.h`.
   - Extend `include/posix/locale.h` and `lib/posix/posix_locale.c` to support
     both `"C"`/`"POSIX"` (`MB_CUR_MAX = 1`, codeset `"US-ASCII"`) and
     `"C.UTF-8"` (`MB_CUR_MAX = 4`, codeset `"UTF-8"`), honoring `LC_ALL` /
     `LC_CTYPE` / `LANG` when `setlocale(cat, "")` is called, plus POSIX
     `locale_t` objects (`newlocale`, `duplocale`, `freelocale`, `uselocale`,
     `LC_GLOBAL_LOCALE`).
   - Add `include/posix/langinfo.h` (`nl_langinfo`, `nl_langinfo_l`,
     `CODESET`, `D_T_FMT`, `D_FMT`, `T_FMT`, `AM_STR`, `PM_STR`, weekday/month
     names, `RADIXCHAR`, `THOUSEP`, `YESEXPR`, `NOEXPR`).

2. **Portable wide/multibyte and classification core (`lib/posix/posix_wchar_core.{h,c}`)**:
   - Implement strict RFC 3629 UTF-8 incremental `mbstate_t` decoding and
     encoding for `C.UTF-8` (rejecting overlong sequences, UTF-16 surrogates
     `U+D800..U+DFFF`, and code points `> U+10FFFF` with `EILSEQ`) alongside
     single-byte `0x00..0xFF` mapping for `C`/`POSIX`.
   - Export `<wchar.h>` (`wchar_t`, `wint_t`, `WEOF`, `WCHAR_MIN`, `WCHAR_MAX`,
     `mbstate_t`, `mbsinit`, `btowc`, `wctob`, `mbrtowc`, `wcrtomb`, `mbrlen`,
     `mbsrtowcs`, `mbsnrtowcs`, `wcsrtombs`, `wcsnrtombs`, `wcslen`, `wcsnlen`,
     `wcscpy`, `wcsncpy`, `wcpcpy`, `wcpncpy`, `wcscat`, `wcsncat`, `wcscmp`,
     `wcsncmp`, `wcscoll`, `wcsxfrm`, `wcscasecmp`, `wcsncasecmp`, `wcschr`,
     `wcsrchr`, `wcsstr`, `wcspbrk`, `wcsspn`, `wcscspn`, `wcstok`, `wcsdup`,
     `wmemcpy`, `wmemmove`, `wmemset`, `wmemcmp`, `wmemchr`, `wcstol`,
     `wcstoul`, `wcstoll`, `wcstoull`, `wcstod`, `wcstof`, `wcstold`,
     `wcwidth`, `wcswidth`, `swprintf`, `vswprintf`, `wcsftime`, and locked
     wide stdio `fgetwc`, `getwc`, `getwchar`, `fputwc`, `putwc`, `putwchar`,
     `ungetwc`, `fgetws`, `fputws`, `fwide`) and `<stdlib.h>` multibyte
     routines (`mblen`, `mbtowc`, `wctomb`, `mbstowcs`, `wcstombs`).
   - Export `<wctype.h>` (`wctype_t`, `wctrans_t`, `iswalnum`, `iswalpha`,
     `iswblank`, `iswcntrl`, `iswdigit`, `iswgraph`, `iswlower`, `iswprint`,
     `iswpunct`, `iswspace`, `iswupper`, `iswxdigit`, `towlower`, `towupper`,
     `wctype`, `iswctype`, `wctrans`, `towctrans`) covering ASCII, Latin-1
     Supplement case/classification, and Unicode printable/wide/combining
     ranges compactly.

3. **Portable character-set conversion core (`lib/posix/posix_iconv_core.{h,c}`, `include/posix/iconv.h`, `lib/posix/posix_iconv.c`)**:
   - Implement bidirectional Unicode-pivoted `iconv_open`, `iconv`, and
     `iconv_close` supporting `UTF-8`, `US-ASCII`/`ASCII`, `ISO-8859-1`
     (`LATIN1`), `ISO-8859-15` (`LATIN9`), `UTF-16`/`UTF-16BE`/`UTF-16LE`
     (with BOM detection/emission and full surrogate-pair validation),
     `UTF-32`/`UTF-32BE`/`UTF-32LE`/`UCS-4*`, and `UCS-2*`, plus optional
     `//IGNORE` and `//TRANSLIT` suffixes.
   - Enforce POSIX error contracts strictly: `EINVAL` for unsupported codesets
     or truncated trailing multibyte input, `EILSEQ` for invalid input or
     unrepresentable output (without `//IGNORE`/`//TRANSLIT`), `E2BIG` when
     output capacity is exhausted without consuming the pending character, and
     `EBADF` for invalid or closed descriptors.

4. **Verification**:
   - Add host ASan/UBSan test target `posix_wchar_iconv_test`
     (`posix-wchar-iconv`) covering UTF-8 incremental state machines, malformed
     sequences, wide strings/numbers/formatting/classification, and every
     `iconv` encoding pair and error path.
   - Extend `tests/qemu/posix_conformance_workload.c` (dual-target host and
     RISC-V64 QEMU) with `workload_wchar_wctype_iconv()` exercising `C`/`C.UTF-8`
     locales, `nl_langinfo(CODESET)`, `<wchar.h>`, `<wctype.h>`, wide stdio,
     and `<iconv.h>` live on RISC-V64 QEMU.
   - Remove `NYI-06` from `docs/conformance/posix-2024-capability-matrix.json`.

## Consequences

- Closes mandatory Base item `NYI-06` with zero code-size penalty on binaries
  that do not reference wide/iconv symbols (via `-ffunction-sections` and
  `--gc-sections`).
- Only one mandatory Base item (`NYI-07`: remaining mandatory Base utilities)
  remains before flipping `conformance_scope` to `"posix_2024_complete"` and
  `SOM-28` to `"complete"`.
