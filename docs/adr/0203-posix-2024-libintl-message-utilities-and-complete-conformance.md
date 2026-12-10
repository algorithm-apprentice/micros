# ADR-0203: POSIX.1-2024 `<libintl.h>`, Base Message Utilities, Final Mandatory Surfaces, and Complete Conformance Promotion

- Status: Accepted
- Date: 2026-12-10
- Related: ADR-0081, ADR-0188, ADR-0195, ADR-0196, ADR-0201, ADR-0202

## Context

Under [ADR-0081](0081-complete-posix-compatible-system-goal.md) and
[ADR-0188](0188-posix-2024-conformance-matrix-and-workload-gate.md), `micros`
refuses to claim full POSIX.1-2024 conformance (`conformance_scope:
"posix_2024_complete"`, `SOM-28: "complete"`) while any mandatory IEEE Std
1003.1-2024 Base interface or utility remains unimplemented.

After closing `NYI-13` (ADR-0201), `NYI-14` (ADR-0202), and `NYI-15` (wide
formatted I/O, `open_wmemstream`, and wide `*_l` helpers), only one audited
mandatory gap (`NYI-16`) remains:

1. Issue 8 `<libintl.h>` message-catalog runtime (`gettext`, `dgettext`,
   `dcgettext`, `ngettext`, `dngettext`, `dcngettext`, their `*_l` variants,
   `textdomain`, `bindtextdomain`, and `bind_textdomain_codeset`);
2. The five mandatory Base message utilities (`gencat`, `gettext`, `ngettext`,
   `msgfmt`, `xgettext`);
3. Remaining mandatory Base System Interfaces:
   - `psiginfo()` and `psignal()` in `<signal.h>`;
   - `strftime_l()` in `<time.h>`;
   - `getsubopt()` in `<stdlib.h>`;
   - Remaining `<errno.h>` Base error constants (`ETXTBSY`, `EIDRM`, `ENOLINK`,
     `EPROTO`, `EMULTIHOP`, `EBADMSG`, `ENETRESET`, `ESTALE`, `EDQUOT`);
   - Issue 8 programming-environment constants `_POSIX_V8_*`, `_SC_V8_*`,
     `_CS_POSIX_V8_*`, and `_CS_V8_ENV` in `<unistd.h>`;
   - `<netdb.h>` database iterators (`sethostent`/`gethostent`/`endhostent`,
     `setnetent`/`getnetent`/`getnetbyname`/`getnetbyaddr`/`endnetent`,
     `setprotoent`/`getprotoent`/`endprotoent`, `setservent`/`getservent`/
     `endservent`, plus `IPPORT_RESERVED`).

## Decision

Close `NYI-16` completely with zero private kernel/service ABI changes and
promote `micros` to `conformance_scope: "posix_2024_complete"` and
`SOM-28: "complete"` once all native, conformance-matrix, and RV64 QEMU gates
pass:

1. **Issue 8 `<libintl.h>` and `.mo` binary catalog runtime**:
   - Add `include/posix/libintl.h` (67th public POSIX header) declaring all 15
     Issue 8 `<libintl.h>` functions while preserving `<libintl.h>` namespace
     hygiene via `_MICROS_LOCALE_T_DEFINED`.
   - Implement a portable, host-testable `.mo` binary message-object parser and
     plural-expression evaluator in `lib/posix/posix_libintl_core.{h,c}`
     supporting both little-endian (`0x950412de`) and byte-swapped big-endian
     (`0xde120495`) `.mo` catalogs, strict bounds/overflow/NUL validation,
     sorted binary search (with unsorted fallback), `msgctxt` context keys, and
     a bounded recursive-descent C plural-form expression evaluator for
     `Plural-Forms: nplurals=N; plural=<expr>`.
   - Implement `lib/posix/posix_libintl.c` with domain/directory/codeset
     bindings, a bounded `.mo` cache invalidated on rebinding, strict `errno`
     preservation across all `gettext*`/`ngettext*` calls, pass-through behavior
     in the `"C"` / `"POSIX"` locale per IEEE Std 1003.1-2024, and
     `<dirname>/<locale>/<category>/<domain>.mo` lookup in `"C.UTF-8"` (both
     process/thread locale and explicit `locale_t` for `*_l`).

2. **Five Base Message Utilities in `/bin/lutils` (`user/posix_lang_utils/`)**:
   - Implement `gencat`, `msgfmt`, `xgettext`, `gettext`, and `ngettext` in
     pure standard POSIX C17 (`user/posix_lang_utils/lu_msg.c`) dispatched via
     symlink `argv[0]` basenames under `/bin/lutils` (`test-qemu-posix-lang-utils`
     and host `posix-lang-utils`):
     - `gencat` merges `$set`/`$delset`/`$quote`/message/deletion/escape
       directives and writes canonical catalog files read directly by
       `catopen()`/`catgets()`.
     - `msgfmt` compiles POSIX `.po` files (`msgid`, `msgid_plural`, `msgstr`,
       `msgstr[N]`, `msgctxt`, `domain`, `#, fuzzy`, C escapes, string
       concatenation) into standard binary `.mo` catalogs.
     - `xgettext` extracts `gettext`/`dgettext`/`dcgettext`/`ngettext`/
       `dngettext`/`dcngettext` (and `*_l` / `-k` / `-a`) calls from C sources
       into valid `.po` files.
     - `gettext` and `ngettext` query `.mo` catalogs through `<libintl.h>`
       using `TEXTDOMAIN`, `TEXTDOMAINDIR`, `-d`, `-e`, `-n`, and `-s`.

3. **Remaining Mandatory Base System Interfaces**:
   - Add all 9 remaining Base `<errno.h>` macros (`ETXTBSY`, `EIDRM`,
     `ENOLINK`, `EPROTO`, `EMULTIHOP`, `EBADMSG`, `ENETRESET`, `ESTALE`,
     `EDQUOT`) and matching `strerror()` strings in `lib/posix/posix_err.c`.
   - Implement `psignal()` and `psiginfo()` in `<signal.h>` / `lib/posix/posix_issue8.c`.
   - Implement `strftime_l()` in `<time.h>` / `lib/posix/posix_time.c`.
   - Implement `getsubopt()` in `<stdlib.h>` / `lib/posix/posix_libintl_core.c` + `posix_issue8.c`.
   - Add `_POSIX_V8_ILP32_OFF32 (-1)`, `_POSIX_V8_ILP32_OFFBIG (-1)`,
     `_POSIX_V8_LP64_OFF64 1`, `_POSIX_V8_LPBIG_OFFBIG 1`, corresponding
     `_SC_V8_*` queries in `sysconf()`, and `_CS_POSIX_V8_*` + `_CS_V8_ENV`
     queries in `confstr()`.
   - Add `IPPORT_RESERVED` and complete `<netdb.h>` iterators/lookups
     (`sethostent`/`gethostent`/`endhostent`, `setnetent`/`getnetent`/
     `getnetbyname`/`getnetbyaddr`/`endnetent`, `setprotoent`/`getprotoent`/
     `endprotoent`, `setservent`/`getservent`/`endservent`) in
     `lib/posix/posix_netdb.c` backed by `lib/posix/posix_net_core.c`.

4. **Honest ADR-0081 Promotion to `posix_2024_complete` / `SOM-28: complete`**:
   - With `NYI-16` closed, zero `not_yet_implemented` rows and zero option
     `subprofile_gaps` remain in `docs/conformance/posix-2024-capability-matrix.json`.
   - Unclaimed optional option groups (`OPT-01`..`OPT-05`), optional XSI
     extensions (`XSI-01`), ISO C conditionally inapplicable headers
     (`COND-01`..`COND-03`: `__STDC_NO_COMPLEX__=1`, `__STDC_NO_THREADS__=1`,
     non-Annex-F FP), and non-POSIX platform extensions (`FUT-01`: external NIC
     driver, SMP) remain explicitly documented and truthfully reported as `-1`
     or undefined in `<unistd.h>` / `sysconf()`.
   - `conformance_scope` is promoted to `"posix_2024_complete"` and `SOM-28` to
     `"complete"`, verified automatically by `tools/check_posix_conformance.py`.

## Consequences

- `micros` provides 67 public POSIX headers, 25 verified System Interfaces
  families, 26 complete claimed Option Groups (including `V8_LP64_OFF64` and
  `V8_LPBIG_OFFBIG`), and 5 pure-POSIX shell/utility suites (`/bin/sh`,
  `/bin/putils`, `/bin/xutils`, `/bin/butils`, `/bin/lutils`) plus `/bin/ps`
  covering every mandatory IEEE Std 1003.1-2024 Base interface and utility.
- All new `<libintl.h>` and `<netdb.h>` runtime modules are `--gc-sections`
  isolated so existing static POSIX images remain within the 31-page and
  64-block RAMFS seed budgets.
- Every future change to `<unistd.h>`, `include/posix/`, `sysconf()`, or the
  capability matrix remains automatically guarded by `tools/check_posix_conformance.py`.
