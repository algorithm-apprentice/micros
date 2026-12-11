# ADR-0227: Full 79-Header Real /usr/include SDK Compatibility and C17 Self-Hosting in /bin/c17

- Status: Accepted
- Date: 2026-12-12
- Deciders: micros maintainers
- Related ADRs: [ADR-0215](0215-native-riscv64-c17-compiler-and-self-hosting.md), [ADR-0219](0219-scaled-mfs-v2-block-cache-and-sdk.md), [ADR-0221](0221-binary-toolchain-archives-and-shared-libraries.md), [ADR-0225](0225-c17-ieee754-floating-point-and-math-exports.md)

## Context

`micros` ships all 79 real POSIX.1-2024 headers in `/usr/include` on disk, plus
a native RISC-V64 C17 compiler (`/bin/c17`, `/bin/cc`) and W^X target runtime
loader (`/lib/crt0.elf`). However, auditing `/bin/c17` against all 79 real
`include/posix/*.h` headers and against `micros`'s own pure-POSIX C17 utility
sources uncovered three concrete self-hosting gaps:

1. **Real SDK header parsing gaps**:
   - 11 of 79 real `include/posix/*.h` headers failed to parse because `/bin/c17`
     lacked `_Noreturn`, `__attribute__((...))`, C99/C17 array-parameter
     qualifiers (`[restrict]`, `[const]`, `[volatile]`, `[static N]`), and
     predefined RV64 LP64 compiler type macros (`__UINT64_TYPE__`,
     `__CHAR16_TYPE__`, `__CHAR32_TYPE__`, `__WCHAR_TYPE__`, `__SIZE_TYPE__`,
     etc.), while `include/posix/sys/sysinfo.h` depended on
     `"micros/load_info.h"` which was not installed under `/usr/include`.
2. **Real SDK runtime ABI symbol gaps**:
   - Real `/usr/include/errno.h` expands `errno` to
     `(*__micros_errno_location())` and real `/usr/include/stdio.h` declares
     `extern FILE *stdin, *stdout, *stderr;`, whereas `/lib/crt0.elf` only
     exported `__c17_stdin`/`__c17_stdout`/`__c17_stderr`/`__c17_errno` for the
     built-in stub headers and lacked data-symbol exports (`stdin`, `stdout`,
     `stderr`, `environ`, `optarg`, `optind`, `opterr`, `optopt`) and several
     POSIX runtime functions (`__micros_assert_fail`, `fcntl`, `ioctl`,
     `tcgetattr`/`tcsetattr`, `sigaction`, `pthread_cond_*`/`barrier`/`rwlock`,
     `inet_pton`/`inet_ntop`/`htons`/`htonl`, `getopt`, `setjmp`/`longjmp`,
     etc.).
3. **Modern C17 language constructs needed to compile real `micros` C17 code**:
   - Compiling unmodified pure-POSIX C17 utilities (such as `user/posix_tool_utils/`
     and `/bin/c17` itself) requires designated initializers (`.field = val`,
     `[idx] = val`), compound literals (`(struct T){...}`), `_Static_assert`,
     `__func__`, and automatic default `/usr/include` search on target.

## Decision

1. **Preprocessor and Default System Include Path (`user/posix_c17/c17_pp.c`, `c17_main.c`)**:
   - Predefine standard RV64 LP64 type and target macros (`__INT8_TYPE__` ..
     `__UINT64_TYPE__`, `__SIZE_TYPE__`, `__PTRDIFF_TYPE__`, `__INTPTR_TYPE__`,
     `__UINTPTR_TYPE__`, `__INTMAX_TYPE__`, `__UINTMAX_TYPE__`,
     `__WCHAR_TYPE__`, `__WINT_TYPE__`, `__CHAR16_TYPE__`, `__CHAR32_TYPE__`,
     `__SIG_ATOMIC_TYPE__`, `_LP64`, `__CHAR_BIT__`, `__SIZEOF_POINTER__`,
     `__SIZEOF_LONG__`, `__SIZEOF_INT__`, `__BYTE_ORDER__`,
     `__ORDER_LITTLE_ENDIAN__`, `__ORDER_BIG_ENDIAN__`).
   - Automatically append `/usr/include` as the default system include directory
     in `c17_main.c` after explicit `-I` paths when running on the `micros`
     target (`access("/lib/crt0.elf", R_OK) == 0 && access("/usr/include/stdio.h", R_OK) == 0`),
     keeping built-in virtual headers as fallback.
   - Install `include/micros/load_info.h` to `/usr/include/micros/load_info.h` in
     the MFS v2 full-OS image via `--add-file` in `tools/generate_mfs_root_image.py`
     so `#include <sys/sysinfo.h>` resolves cleanly on target.

2. **C17 Frontend Enhancements (`user/posix_c17/c17_lex_parse.c`)**:
   - Add `_Noreturn`, `_Static_assert(const_expr, msg)`, `_Alignas(...)`,
     `__func__`, and `__attribute__((...))` (skipped safely in declspecs,
     declarators, and post-declarator positions).
   - Accept C99/C17 array-parameter qualifiers (`restrict`, `const`, `volatile`,
     `static`) inside `[...]`.
   - Implement C99/C17 designated initializers (`.member = val`, `[idx] = val`,
     and nested designator chains) in both local and global initializers.
   - Implement C99/C17 compound literals (`(type-name){ init-list }`) in both
     function scope (anonymous zero-initialized temp local via statement
     expression) and file scope (anonymous static global).
   - Permit C17-compliant redefinition of identical `typedef` names and
     anonymous nested `struct`/`union` members.

3. **Real-SDK Target Runtime Exports (`user/posix_c17/c17_crt0.c`, `lib/posix/posix_dlfcn.c`)**:
   - Export real data-symbol addresses (`stdin`, `stdout`, `stderr`, `environ`,
     `optarg`, `optind`, `opterr`, `optopt`) and real SDK helper functions
     (`__micros_errno_location`, `__micros_assert_fail`) alongside expanded
     POSIX interfaces (`fcntl`, `ioctl`, `tcgetattr`/`tcsetattr`, `sigaction`/
     `sigemptyset`/`sigaddset`/`sigprocmask`, `getopt`, `usleep`/`nanosleep`,
     `gmtime_r`/`localtime_r`/`strftime`, `inet_pton`/`inet_ntop`/`htons`/
     `htonl`/`ntohs`/`ntohl`, `shutdown`/`getsockname`/`getpeername`/
     `getsockopt`, `pthread_cond_*`/`barrier`/`rwlock`/`self`/`exit`,
     `sched_yield`, `ftruncate`/`truncate`/`symlink`/`readlink`/`realpath`/
     `chown`/`fchown`/`fchmod`/`umask`, `geteuid`/`getegid`, `strcasecmp`/
     `strncasecmp`, `fdopen`/`freopen`/`setvbuf`/`getline`/`dprintf`,
     `mkstemp`/`mkdtemp`, `sysinfo`/`getloadinfo`, `setjmp`/`longjmp`).

4. **Verification**:
   - Host ASan/UBSan `posix-c17` CTest:
     - Parse and compile every single one of the **79/79 real `include/posix/*.h`
       headers** cleanly via `-I include/posix -I include`;
     - Test designated initializers, compound literals, `_Static_assert`,
       `_Noreturn`, `__attribute__`, `[restrict]`/`[static]` array parameters,
       anonymous nested `struct`/`union`, and `__func__`;
     - Compile real production `micros` pure-POSIX C17 sources
       (`user/posix_tool_utils/tu_deflate.c` with a self-contained driver AND
       all 5 modules of `user/posix_c17/*.c` itself) natively with `/bin/c17`
       against real `include/posix/*.h`, and execute the `c17`-compiled RV64IM
       DEFLATE/CRC-32 machine code in the host RV64IM emulator!
   - 4-hart two-boot QEMU `test-qemu-os-full`:
     - Compile and run a real multi-threaded, real-`/usr/include` POSIX C17
       application using bare `c17 /persist/sdkapp.c -lpthread -o /persist/sdkapp`
       (zero `-I` flag!) exercising real `<errno.h>`, `<assert.h>`, `<stdio.h>`
       (`stderr`/`stdout`), `<pthread.h>` (`pthread_create`/`pthread_join`),
       `<arpa/inet.h>` (`htons`/`inet_pton`), `<sys/sysinfo.h>`, designated
       initializers, and compound literals across both cold boots.

## Consequences

- `/bin/c17` is a genuine self-hosting RISC-V64 C17 compiler over the complete
  79-header real `/usr/include` POSIX.1-2024 SDK, capable of compiling real
  multi-threaded/networked POSIX programs and `micros`'s own pure-POSIX C17
  utilities and compiler sources without stubs or `-I` workarounds.
