# ADR-0279: Unified `VM` Page Cache and Cross-Process Read-Only ELF `.text` Sharing

- Status: Accepted
- Date: 2026-12-23
- Milestone: Milestone 28
- Related: ADR-0240, ADR-0244, ADR-0247, ADR-0264, ADR-0277

## Context

Prior to Milestone 28, `micros` maintained `vm_shared_object` and
`vm_object_page` tables inside `VM` solely for active `MAP_SHARED` file
mappings (`servers/vm/vm_dynamic.c`):

1. As soon as the last `MAP_SHARED` mapping of a file was unmapped, `VM`
   immediately destroyed the `vm_shared_object` and freed all its frames.
2. Ordinary `read()` / `pread()` calls in `VFS` bypassed `VM` completely and
   issued repeated `MFS` / `BLK` disk transfers, and `write()` calls did not
   update cached `MAP_SHARED` frames in-place.
3. File-backed `MAP_PRIVATE` mappings (`lib/posix/posix_mman.c`) and ELF PIE /
   shared-library loader mappings (`lib/posix/posix_dlfcn.c`) allocated fresh
   anonymous private frames and streamed copies via `pread()`, duplicating
   identical read-only `.text` and `.rodata` physical RAM across every process
   running the same executable or loading `/lib/libc.so`.
4. Clock page reclamation (`servers/vm/vm_dynamic.c`) only ran when swap was
   active and only targeted private anonymous pages.

## Decision

Elevate `VM`'s `vm_shared_object` / `vm_object_page` structures into a
persistent, Clock-reclaimable **unified `VM` page cache** serving `VFS`
`read()` / `write()`, `MAP_SHARED`, `MAP_PRIVATE`, and cross-process shared
read-only ELF `.text` / `.rodata`, while preserving the strictly acyclic
microkernel IPC graph (`VFS -> VM`, `PM -> VM`, never `VM -> VFS` or
`VM -> PM`):

1. **Minimal Pure-Mechanism Kernel Primitives (`kernel/`)**:
   - Extend `frame_ownership_runtime_shared_split_{preflight,commit}`
     (`kernel/memory/bootstrap_memory.c`) to split `FRAME_OWNER_VM_SHARED_RW`
     frames in addition to `FRAME_OWNER_VM_SHARED`, and add
     `frame_ownership_runtime_pcache_create_commit` (`FREE ->
     FRAME_OWNER_VM_SHARED_RW`, `generation = 1`).
   - Add three `VM`-only frame-copy commands in `kernel/vm/vm_dynamic_syscall.c`
     (`VM_DYNAMIC_PCACHE_LOAD`, `VM_DYNAMIC_PCACHE_READ`,
     `VM_DYNAMIC_PCACHE_OVERWRITE`) so `VM` can populate, read, and update
     unmapped or mapped cache frames from its scratch page with zero policy in
     the kernel.
   - Add `VM_DYNAMIC_COW_PTRACE_MAPPED` to `VM_DYNAMIC_COW_SPLIT` so `VM` can
     COW-split a stopped tracee's read-only executable (`R|X`) shared `.text`
     page into a private `FRAME_OWNER_VM_WIRED` frame without requiring
     `VM_PROT_WRITE` (preserving W^X).

2. **Persistent Unified Page Cache & Swapless Clock Reclaim (`servers/vm/`)**:
   - Expand `VM_SHARED_OBJECT_CAPACITY` (`64 -> 128`), add `VM_OBJ_FLAG_CACHED`,
     and store `owner_obj` and `VM_OBJ_PAGE_CLOCK_REF` inside the existing
     16-byte `struct vm_object_page` layout (`0` bytes struct growth).
   - Keep file-backed cached objects (`backing_key != 0`, `VM_OBJ_FLAG_CACHED`)
     resident after `ref_count` drops to `0` across `munmap` / `exit`.
   - Add `reclaim_one_pcache_page` (2-pass Clock over clean unmapped
     `phys_block.ref_count == 1` cache pages) and `reclaim_one_pcache_object`
     ahead of anonymous swap-out in `ensure_reclaim_budget`, enabling
     deterministic memory reclamation even when swap is disabled.
   - Add `VM_MESSAGE_PCACHE` (`VFS -> VM`):
     - `VM_PCACHE_OP_READ`: serve 4 KiB cache hit into VFS grant (`CLOCK_REF`
       set, `pcache_hits` incremented; `NOT_MAPPED` on miss);
     - `VM_PCACHE_OP_INSERT`: insert or overwrite full 4 KiB cache page;
     - `VM_PCACHE_OP_UPDATE_SLICE`: patch `[off_in_page, off_in_page + len)`
       in-place on an existing cached frame (maintaining byte-exact `write()`
       <-> `MAP_SHARED` <-> `read()` coherence in one IPC);
     - `VM_PCACHE_OP_INVALIDATE`: drop pages `>= start_page_index` (releasing
       unmapped frames immediately while allowing any still-mapped process PTEs
       to hold their frame ref until unmap);
     - `VM_PCACHE_OP_DROP_CLEAN`: evict all clean unmapped cache pages.
   - Add `VM_POPULATE_TRY_CACHE` to `VM_MESSAGE_POPULATE_PAGE` so `VFS`
     attaches already-cached frames directly to mapping processes with zero
     `MFS`/`BLK` I/O and zero data copy.

3. **Shared Read-Only `MAP_PRIVATE` & ELF `.text` Physical Sharing + `PTRACE` COW Break**:
   - File-backed `MAP_PRIVATE` mappings (`backing_key != 0`) attach to
     `vm_shared_object(backing_key)` and map the same `FRAME_OWNER_VM_SHARED_RW`
     frames with hardware `VM_PROT_WRITE` stripped (`page_needs_ro_pte` enforced
     across `mmap`, `populate`, `mprotect`, `fork`, and fault restore).
   - Store faults on writable `MAP_PRIVATE` regions transparently COW-split into
     private `FRAME_OWNER_VM_WIRED` frames without mutating the page cache.
   - `lib/posix/posix_dlfcn.c` maps page-aligned full-page prefixes of
     non-writable (`(p_flags & PF_W) == 0`) ELF `PT_LOAD` segments via
     `mmap(..., MAP_PRIVATE | MAP_FIXED, fd, seg->file_offset)` (falling back to
     streaming reads on non-cacheable mounts), sharing `.text` and `.rodata`
     physical frames across all processes executing the same binary or loading
     shared libraries (`/lib/libc.so`, etc.).
   - Add `VM_CONTROL_COW_BREAK` (`PM -> VM`): when `PTRACE_POKETEXT` or
     `PTRACE_POKEDATA` (`servers/pm/pm_coordinator_ptrace.c`) encounters
     `SYSCALL_ABI_MEMORY_FAULT` on a shared `.text` or unsplit COW frame, `PM`
     requests `VM_CONTROL_COW_BREAK` for the target page(s) and retries the
     kernel trace write, isolating debugger breakpoints per process while
     preserving W^X and shared `.text` for sibling processes.

4. **`VFS` Integration, Shutdown Baseline, and Telemetry (`servers/vfs/`)**:
   - Integrate `VM_MESSAGE_PCACHE` into root-FS (`mount_id == 0`, non-`tmpfs`)
     `read()` / `pread()` (sync and async `MFS` completion), `write()` /
     `pwrite()`, `truncate()` / `ftruncate()` / `O_TRUNC`, `unlink()` /
     overwrite `rename()`, and `VFS_MAP_IO_{AUTH_PIN,POPULATE}`.
   - Issue `VM_PCACHE_OP_DROP_CLEAN` during `VFS_CONTROL_QUIESCE`,
     `VFS_TEST_MESSAGE_DRAIN`, `MFS` crash recovery (`vfs_recover_mfs`), and
     when the last active user process exits (`vfs_process_exit`) so
     `resources=baseline` (`owner_counts[FRAME_OWNER_VM_SHARED_RW] == 0`) holds
     deterministically at clean exit.
   - Expose `Cached:` in `/proc/meminfo`, `nr_pcache_pages` / `pcache_hits` /
     `pcache_misses` / `pcache_reclaims` / `pcache_invalidations` in
     `/proc/vmstat`, and root-only writable `/proc/sys/vm/drop_caches`.

## Consequences

- Eliminates redundant disk reads for repeated file reads, `mmap`, and
  executable/DSO launches while keeping `read()`, `write()`, and `MAP_SHARED`
  fully coherent on one physical frame per `(inode, page_index)`.
- Physically shares read-only ELF `.text` and `.rodata` frames across processes
  with W^X-safe per-process `PTRACE_POKETEXT` breakpoint isolation.
- Preserves strict acyclic IPC (`VFS -> VM`, `PM -> VM`), zero kernel policy,
  swapless Clock memory reclamation, and `resources=baseline`.
