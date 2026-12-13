# ADR-0244: ChaCha20 ASLR, ELF64 PIE Executables, Dynamic Linker (`ld.so`), and `ldd`

- Status: Accepted
- Date: 2026-12-14
- Owners: `micros` maintainers

## Context

Through Stage N6 (ADR-0243), `micros` provides multi-hart RISC-V64 SMP, Sv39
demand-paged dynamic memory (`mmap`, `mprotect`, `munmap`, COW `fork`), a
self-hosting C17 compiler (`/bin/c17`) capable of emitting `-shared -fPIC`
ELF64 `ET_DYN` plugins for `dlopen(3)`, multi-user security (`chroot`, sticky
directory protections, setuid/setgid), and live debugging/profiling tools.

However, two major production OS security and execution gaps remain:

1. **Deterministic virtual memory layout (zero ASLR)**: Every process initializes
   its `VM` dynamic allocation hint (`next_hint`) deterministically at
   `MICROS_VM_DYNAMIC_BASE` (`0x40200000`). Consequently, every process's libc
   bounce buffer, pivoted 32 KiB main user stack, `malloc` heap arena, `dlopen`
   shared libraries, and `c17`-compiled images appear at predictable virtual
   addresses. There is also no `/proc/<pid>/maps` interface to inspect process
   address-space layout or `/proc/sys/kernel/randomize_va_space` sysctl control.
2. **No standard ELF64 PIE (`ET_DYN` + `PT_INTERP`) execution or `DT_NEEDED`
   dynamic linking**: `/bin/c17` packages executables by copying the entire
   ~170 KiB `/lib/crt0.elf` wrapper around a custom `C17B` blob, cannot link
   against `.so` shared libraries via `-L`/`-l`/`-Wl,-rpath`, and cannot produce
   standard RISC-V64 ELF64 PIE executables with `PT_INTERP` (`/lib/ld.so`),
   `PT_DYNAMIC`, `DT_NEEDED`, and `PT_GNU_RELRO` Full RELRO. There is no
   runtime dynamic linker (`/lib/ld.so`) or dependency inspector (`/bin/ldd`).

## Decision

Implement **Stage N7** across `VM`, `VFS`, `PM`, `libmicros_posix`, `/lib/ld.so`,
`/bin/c17`, and `/bin/ldd` with **zero new kernel syscall numbers and zero new
kernel privilege bits**.

### 1. VM Cryptographic ChaCha20 ASLR (`servers/vm/vm_aslr.{h,c}`)

- Add a portable RFC 8439 ChaCha20 fast-key-erasure CSPRNG inside `VM`, seeded
  from RISC-V `rdtime`, physical frame inventory, `VM` endpoint identity,
  process slot, PID, and mapping generation.
- Support three standard Linux/BSD ASLR modes controlled by `store->aslr_mode`
  (default `2` on the live RISC-V64 `VM` server; `0` in default-initialized
  host unit-test stores so existing deterministic VM unit tests stay unchanged
  unless testing ASLR explicitly):
  - `0` (disabled): deterministic `MICROS_VM_DYNAMIC_BASE` with zero gap jitter.
  - `1` (conservative/base ASLR): randomize per-process initial `next_hint`
    across Sv39 dynamic L0 window slots `[4, 480]` (477 distinct 2 MiB windows,
    keeping low fixed hint windows `[1..3]` clear) and page offsets `[0, 383]`
    inside that slot (`183,168` page-aligned positions, ~17.5 bits of entropy),
    preserving compact L0 page-table usage within `MICROS_VM_DYNAMIC_TABLE_CAPACITY`.
  - `2` (full ASLR, default): randomized per-process base (~17.5 bits) **plus**
    per-unhinted-`mmap(NULL, ...)` inter-region random gap jitter of `1..15`
    pages (`4 KiB .. 60 KiB`, +4 bits per mapping), creating unmapped random
    guard gaps between bounce buffers, pivoted main stack, heap, PIE executable,
    and each `DT_NEEDED` shared library while falling back cleanly to exact
    `micros_vm_region_find_gap()` without spurious `ENOMEM`.
- In `lib/posix/posix_crt.c`, apply 4-bit 16-byte-aligned sub-page stack
  randomization (`0..240` bytes) on the pivoted 32 KiB main user stack whenever
  ASLR is active (`stack_res.address != MICROS_VM_DYNAMIC_BASE + 2 * 4096`),
  preserving exact determinism when `randomize_va_space == 0`.

### 2. Acyclic `VFS -> VM` Layout & ASLR Control IPC

Extend the `VFS`-only `VM` IPC channel (`is_vfs_endpoint`-gated, no new syscall
or privilege bit):

- `MICROS_VM_MESSAGE_QUERY_MAPS` (`0x0005001c`): returns `struct micros_vm_maps_snapshot`
  into a `VFS` write grant, listing contiguous static ELF segments (`[image]`),
  sorted dynamic AVL regions (permissions `rwxp`/`rwxs`, `[guard]` for
  `PROT_NONE`, `[anon]`, `[file]`), and the static bootstrap stack (`[stack]`).
- `MICROS_VM_MESSAGE_ASLR_CTL` (`0x0005001d`): queries (`op = 0`) or sets
  (`op = 1`, `mode in {0, 1, 2}`) `VM`'s `aslr_mode`.

Expose two procfs interfaces in `VFS`:

- `/proc/<pid>/maps` (mode `0400`, owned by the target process's `uid`/`gid`):
  readable only by `root` (`euid == 0`) or a caller with `euid == target_uid`,
  preventing cross-user ASLR layout leaks (`EACCES`).
- `/proc/sys/kernel/randomize_va_space` (under `0555` directories `/proc/sys`
  and `/proc/sys/kernel`, file mode `0644`): world-readable (`0\n`, `1\n`, or
  `2\n`), writable only by `root` outside `chroot` (`EACCES` otherwise, `EINVAL`
  on invalid values).

### 3. Server-Side `PT_INTERP` PIE Execution (`VFS` + `PM`)

- In `servers/vfs/vfs_elf_interp.{h,c}` and `servers/vfs/vfs_spawn.c`, when
  `PREPARE_IMAGE` reads a target executable that is a valid RISC-V64 ELF64
  `ET_DYN` image with non-zero `e_entry` and a valid absolute `PT_INTERP`
  string (such as `/lib/ld.so`):
  1. Resolve the interpreter path relative to the caller's `root_vnode` (so
     `chroot` jails resolve `<jail>/lib/ld.so`, never the host interpreter),
     checking `S_ISREG`, `!MS_NOEXEC`, and `X_OK`.
  2. Reject recursive `PT_INTERP` interpreters with `EXECUTABLE` (`ENOEXEC`).
  3. Preserve the target PIE binary's `executable_vnode` and `exec_mount_id` in
     `state->spawn` so `setuid`/`setgid` and `MS_NOSUID` policy apply to the
     target executable rather than `/lib/ld.so`.
  4. Compute `AT_SECURE` (`secure_mode`) whenever `setuid`/`setgid` elevates
     privileges on a non-`MS_NOSUID` mount or `ruid != euid || rgid != egid`.
     When `secure_mode` is true, strip `LD_LIBRARY_PATH`, `LD_PRELOAD`, and
     `LD_DEBUG` from the rewritten environment and pass `--exec-secure` instead
     of `--exec` to the interpreter.
  5. Rewrite `state->spawn_request_bytes` cleanly (preserving all
     `descriptor_actions`, zeroing trailing bytes) to invoke
     `[interp, "--exec"|"--exec-secure", target_path, "--", orig_argv[0], ...]`,
     and pass the exact rewritten `expected_stack` in `PREPARE_IMAGE`
     `output[3]`. For `fexecve` (`by_fd`), support non-`O_CLOEXEC` readable fds
     via `--exec-fd` / `--exec-fd-secure` and reject `O_CLOEXEC` `PT_INTERP`
     fds explicitly with `ENOEXEC`.
- In `servers/pm/pm_coordinator_{protocol,exec,spawn}.c`:
  - When `VFS` returns `output[3] == 0` (ordinary `ET_EXEC`), keep the exact
    existing strict checks on `request_size` and `expected_stack`.
  - When `VFS` returns a validated non-zero `output[3]` (`PT_INTERP` rewrite),
    validate `prepared_request_size` bounds and require `VM`'s frozen stack
    pointer to match `output[3]` exactly.

### 4. Unified Dynamic Linker `/lib/ld.so` and `dlfcn` Integration

- Extend `lib/posix/posix_dlfcn_core.{h,c}` to record `e_entry`, `PT_INTERP`,
  `DT_FLAGS_1` (`DF_1_NOW`, `DF_1_PIE`), and safe `$ORIGIN` / `${ORIGIN}`
  expansion (blocked in `secure_mode`).
- Extend `lib/posix/posix_dlfcn.c` with `micros_dl_register_host_exports()` and
  `micros_dl_exec_pie()`:
  - Maps the PIE executable via `mmap(NULL, ...)` at a ChaCha20-ASLR-randomized
    base address, registers it as the pinned global main object, and loads the
    full transitive `DT_NEEDED` graph with BFS `search_order`, dependency-first
    `init_order`, `(dev, ino)` and `DT_SONAME` deduplication, and SysV search
    order (`DT_RPATH` when `DT_RUNPATH` absent -> `LD_LIBRARY_PATH` if not
    secure -> `DT_RUNPATH` -> `--library-path` if not secure -> `/lib` ->
    `/usr/lib`).
  - Relocates all loaded objects together (supporting diamond and mutual
    dependencies), enforces strict W^X and page-aligned `PT_GNU_RELRO`
    (`mprotect` to `PROT_READ`) plus RISC-V `fence.i`, executes `DT_INIT` /
    `DT_INIT_ARRAY` in dependency-first order, transfers control to `e_entry`,
    and runs `DT_FINI_ARRAY` / `DT_FINI` on `exit()`.
  - Shares the live object table with `dlopen`/`dlsym`/`dladdr`/`dlclose` so
    `dlsym(RTLD_DEFAULT, ...)`, `dlsym(NULL, ...)`, and runtime plugins see
    both the PIE main binary and all `DT_NEEDED` libraries.
- Unify `/lib/ld.so` and `/lib/crt0.elf` as a single hardlinked binary on
  `mfs-root` (zero duplicate 170 KiB image cost), registering the complete
  POSIX.1-2024/XSI/math/pthread/socket/regex/dlfcn/soft-float symbol table.
  Direct invocation supports `/lib/ld.so [--library-path D] [--list] [--verify]
  [--] <pie> [args...]`.

### 5. `/bin/c17` ELF64 PIE, `DT_NEEDED`, and Full RELRO Linking

- Extend `user/posix_c17/c17_{core.h,link.c,main.c}` to emit standard RISC-V64
  ELF64 PIE executables (`ET_DYN`, `PT_PHDR`, `PT_INTERP = "/lib/ld.so"`,
  `PT_LOAD` RX/R/RW, `PT_DYNAMIC`, `PT_GNU_RELRO`, `DT_FLAGS = DF_BIND_NOW`,
  `DT_FLAGS_1 = DF_1_NOW | DF_1_PIE`, non-zero `e_entry`), placing all GOT
  entries in a dedicated page-aligned RELRO prefix at the start of the RW
  `PT_LOAD` segment.
- Support `-pie`, `-no-pie`, `-static`, `-fPIC`, `-fPIE`, `-rpath`, `-soname`,
  and `-Wl,-rpath,...` / `-Wl,-soname,...` / `-Wl,-z,relro` / `-Wl,-z,now`.
- Resolve `-l<name>` to `lib<name>.so` before `lib<name>.a` (unless `-static`),
  accept direct `*.so` inputs, extract `DT_SONAME`, and emit `DT_NEEDED` and
  `DT_RUNPATH` in both PIE executables and `-shared` libraries.
- Default `c17` executables to ELF64 PIE when neither `-shared`, `-no-pie`,
  `-static`, nor explicit `--crt0` / `MICROS_CRT0` is specified.

### 6. `/bin/ldd` and `readelf -d`

- Add pure-POSIX `/bin/ldd` (`user/posix_dbg_utils/dbg_ldd.c`, hardlinked to
  `/bin/dbgutils`, expanding `/bin` from 167 to 168 utilities) inspecting
  transitive `DT_NEEDED` graphs, `PT_INTERP`, `$ORIGIN`, `DT_RPATH`,
  `LD_LIBRARY_PATH`, `DT_RUNPATH`, `/lib`, `/usr/lib`, missing dependencies,
  and `-v` hardening attributes (`PIE`, `RELRO`, `BIND_NOW`).
- Extend `/bin/readelf` (`user/posix_dbg_utils/dbg_elf.c`) with `-d`
  (`--dynamic`), `GNU_RELRO` decoding, and `PT_INTERP` path display under `-l`.

## Consequences

- Every process on `micros` automatically gains cryptographic ChaCha20 ASLR
  across `mmap` regions, pivoted main stacks, heap arenas, PIE executables, and
  shared libraries, tunable at runtime via `/proc/sys/kernel/randomize_va_space`
  and observable with strict per-user isolation via `/proc/<pid>/maps`.
- Self-hosted `c17` executables shrink from ~174 KiB static wrappers to compact
  ~12-20 KiB standard ELF64 PIE binaries with Full RELRO, dynamic `DT_NEEDED`
  shared-library linking, and full inspection via `ldd`, `readelf -h -l -d`,
  `objdump -d`, and `nm`.
- Kernel syscall count, privilege profiles, and Sv39 static freeze invariants
  remain completely unchanged.
