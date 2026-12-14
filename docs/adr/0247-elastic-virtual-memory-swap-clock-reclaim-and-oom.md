# ADR-0247: Elastic Virtual Memory -- Microkernel Demand-Paged Swap (`VM -> BLK`), Clock Page Reclamation, True `mlock` Pinning, and OOM Killer

- Status: Accepted
- Date: 2026-12-14
- Deciders: `micros` architecture and engineering workflow

## Context

After Stage N9 (`ADR-0246`), `micros` runs 11 user-space services on 4-hart
RISC-V64 SMP with Sv39 demand-zero `mmap`, copy-on-write `fork`, W^X `mprotect`,
ChaCha20 ASLR, ELF64 PIE dynamic linking, and `MAP_SHARED` file-backed mappings.
However, virtual memory still has a hard physical ceiling:

1. `VM` (`servers/vm/vm_region.h`) caps dynamic physical pages at
   `MICROS_VM_PHYS_BLOCK_CAPACITY = 2048` (`8 MiB`) with **zero page
   reclamation or swapping**. Once physical frames or dynamic block slots fill
   up, allocations fail immediately with `ENOMEM`.
2. `mlock(2)` / `mlockall(2)` (`ADR-0211`) materialize pages up front, but have
   no real eviction policy to defend against.
3. `sysinfo(2)`, `/proc/meminfo`, and `/bin/free` report zero swap (`Swap: 0`).
4. Exhausting memory during a demand page fault has no dedicated OOM kill path
   distinct from a normal `SIGSEGV` access fault.

From first principles, virtual memory is incomplete until logical working sets
can exceed physical RAM through deterministic, hardware-observed page
reclamation and backing-store paging -- while preserving `micros`'s strict
acyclic microkernel IPC graph and 4-hart SMP TLB coherence.

## Decision

Implement **Stage N10** across the kernel (`VM_DYNAMIC`, bootstrap manifest),
`MFS`, `VM`, `PM`, `VFS`, `libmicros_posix`, and `/bin/tutils`:

### 1. Deadlock-Free Acyclic Microkernel Swap Topology (`VM -> BLK`)

- Preserve strict IPC acyclicity:
  - Control path (`swapon`/`swapoff`): `App -> VFS -> MFS` (validate & pin file
    extents) and `App -> VFS -> VM` (register/release physical disk-block table).
  - Runtime paging hot path: **`VM -> BLK` directly** via per-transfer disjoint
    grant-checked 4 KiB `MICROS_BLK_MESSAGE_READ` / `MICROS_BLK_MESSAGE_WRITE`
    IPC (revoking each swap grant immediately on completion so idle kernel
    grant count remains zero). `VM` **never** calls `VFS` or `MFS`, and `BLK`
    is a pure leaf server.
- Grant `MICROS_PRIVILEGE_PROFILE_VM` optional `TARGET(BLK)` call authority
  when `BLK` is present in the MFS-root / full-OS bootstrap manifest.
- Swap capacity: up to `MICROS_VM_SWAP_MAX_SLOTS = 512` 4 KiB swap pages
  (`2 MiB` of disk-backed swap on the existing 8 MiB MFS v2 root disk, zero
  repartitioning required).
- On-disk swapfile v1 header (block 0, 4096 bytes):
  - Bytes `0..31`: `magic_ver = 1`, `page_size = 4096`, `swap_pages`,
    `flags = 0`, `uint64_t checksum` (FNV-1a 64-bit over header fields).
  - Bytes `4086..4095`: signature `"MICROSSWP1"` (10 bytes).
  - Blocks `1..swap_pages`: non-sparse, physically allocated MFS data blocks.
- `MFS` adds `MICROS_MFS_MESSAGE_SWAP_MAP` (`0x000a001a`) and
  `MICROS_MFS_MESSAGE_SWAP_UNPIN` (`0x000a001b`): verifies every block
  `1..swap_pages` is allocated (zero sparse holes), pins `swap_pinned_ino`
  against `unlink`, `truncate`, `write`, `rename`-over, and `unmount`
  (`MICROS_MFS_RESULT_BUSY`), flushes metadata, and returns the exact
  `uint32_t disk_blocks[swap_pages]` LBA array to `VFS`.

### 2. SMP-Safe Kernel Eviction Mechanism (`MICROS_VM_DYNAMIC_EVICT_PAGE = 16`)

- Extend the `VM`-exclusive `VM_DYNAMIC` kernel syscall with one mechanism-only
  command, `MICROS_VM_DYNAMIC_EVICT_PAGE = 16`, plus cross-process Clock aging
  support for `MICROS_VM_DYNAMIC_PROTECT_PAGE` with `MICROS_VM_PROT_NONE`:
  1. Target must be an active `APPLICATION` process not in `EXEC` or `EXIT`
     teardown.
  2. **Reclaim-pin safety**: skip pages pinned by active kernel state by
     returning `MICROS_SYSCALL_ABI_WOULD_BLOCK` when `[va, va+4096)` overlaps:
     - any active grant in `micros_grant_registry` for the victim endpoint;
     - any live victim thread's pending `ipc_receive_buffer`; or
     - the active stack page (`user_context.sp`) of a victim thread currently
       blocked in `MICROS_THREAD_RTS_PAGEFAULT`.
     In user space, `lib/application/` pins granted buffers *after* creating the
     kernel grant (eliminating the pre-touch-to-grant race window) and retries
     `IPC_CALL` on transient `MICROS_SYSCALL_ABI_MEMORY_FAULT` after faulting
     the message's dynamic stack page back in.
  3. **Strict SMP shootdown order**: clear the Sv39 leaf PTE first, execute
     `micros_riscv_publish_page_table()` (local `sfence.vma` + remote
     `sbi_remote_sfence_vma` across all online harts), copy the now-quiescent
     4096 bytes from the physical frame into `VM`'s validated transfer buffer,
     zero the freed physical frame, and transition ownership
     `VM_WIRED | VM_HIDDEN -> FREE`.
  4. If `BLK` write fails in user-space `VM`, `VM` restores the exact page bytes
     back into the victim via `MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE` (lossless
     rollback).

### 3. Hardware-Assisted Clock / Second-Chance Reclamation & True `mlock`

- Extend `struct micros_vm_resident_page_node` (keeping it 24 bytes, zero
  per-node growth) with `uint16_t swap_slot` and bit flags (`IN_USE`,
  `CLOCK_REF`, `MLOCKED`), and lift `MICROS_VM_RESIDENT_PAGE_CAPACITY` from
  `2048` to `3072` so active processes can hold resident + swapped pages beyond
  the `2048`-block (`8 MiB`) dynamic physical frame ceiling.
- **Eligible victims**: private, unshared (`ref_count == 1`), non-file-backed,
  non-executable (`(prot & PROT_EXEC) == 0`), non-`mlock`ed anonymous dynamic
  pages.
- **Sv39 Hardware-Observed Clock Algorithm** (works on every RV64 Sv39 CPU
  without requiring `Svadu`):
  - Newly materialized pages start mapped with `CLOCK_REF = 1`.
  - Under memory pressure (`free_frames <= 32`, `block_free_count == 0`, or
    configured `reclaim_limit` reached), the global Clock cursor sweeps active
    application page nodes (1 revolution under soft `reclaim_limit` pressure so
    newly aged hot pages get a true second chance before eviction; up to 2
    revolutions under hard physical pressure to avoid spurious OOM):
    - If `CLOCK_REF == 1` and mapped: clear `CLOCK_REF = 0` and soft-hide the
      page via `MICROS_VM_DYNAMIC_PROTECT_PAGE(..., PROT_NONE)` (`VM_WIRED ->
      VM_HIDDEN` + 4-hart TLB shootdown). If the application actually touches
      the page before the Clock hand returns, the Sv39 MMU fires a minor fault
      and `VM` immediately restores the resident frame via
      `MICROS_VM_DYNAMIC_MAP_RESTORE_HIDDEN` (`CLOCK_REF = 1`,
      `pgrefault_minor++`, zero disk I/O).
    - If `CLOCK_REF == 0` and still soft-hidden (provably cold by hardware
      MMU): allocate a free swap slot, call `MICROS_VM_DYNAMIC_EVICT_PAGE`,
      write to `BLK`, free the physical frame, set `phys_block = NONE`,
      `swap_slot = slot`, `swap_refcount[slot] = 1`, and increment `pswpout`.
- **COW / `fork()` / `munmap()` / `mlock()` / `swapoff()` coherence**:
  - `fork()` shares swapped-out slots cleanly by incrementing
    `swap_refcount[slot]` (zero disk I/O during `fork()`).
  - Faulting on a swapped-out page allocates/reclaims a physical frame, reads
    from `BLK`, loads via `MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE`, decrements
    `swap_refcount[slot]` (freeing when `0`), and increments `pswpin`.
  - `mlock()` / `mlockall(MCL_CURRENT | MCL_FUTURE)` faults in any swapped-out
    pages in range and sets `VM_PAGE_FLAG_MLOCKED`, pinning them permanently
    against Clock eviction until `munlock()` / `munlockall()`.
  - `swapoff()` swaps every swapped-out page across all processes back into RAM
    before deactivating swap (returning `ENOMEM` with swap intact if RAM is
    insufficient).

### 4. Deterministic OOM Killer

- Add `MICROS_FAULT_CAUSE_OOM = UINT32_C(0x10000012)` in
  `include/micros/signal.h`.
- When a demand fault cannot obtain a physical frame even after Clock
  reclamation (no swap, swap exhausted, or all resident pages `mlock`ed), `VM`
  increments `oom_kills` and invokes `fault_kill(..., MICROS_FAULT_CAUSE_OOM)`.
- `PM` translates `MICROS_FAULT_CAUSE_OOM` to uncatchable `SIGKILL` (exit
  status `137`, no core dump), reclaiming all resources of the runaway process
  without ever harming bootstrap services or PID 1.

### 5. Public POSIX / Unix Surface, Telemetry, and Utilities

- New public header `include/posix/sys/swap.h` (`swapon(2)`, `swapoff(2)`,
  `SWAP_FLAG_PREFER`), implemented in `lib/posix/posix_unistd.c` with `VFS`
  messages `MICROS_VFS_MESSAGE_SWAPON` (`0x00040033`) /
  `MICROS_VFS_MESSAGE_SWAPOFF` (`0x00040034`) requiring `euid == 0`,
  `!chrooted`, and `MICROS_PLEDGE_ADMIN`. `MICROS_VFS_CONTROL_QUIESCE` disables
  active swap before unmounting MFS so clean `reboot`/`poweroff` works with
  swap enabled.
- Extend `struct micros_vm_stats_snapshot` (zero breakage, updated
  `_Static_assert`), `/proc/vmstat` (`nr_swap_total`, `nr_swap_used`,
  `nr_mlocked_pages`, `pswpin`, `pswpout`, `pgscan_clock`, `pgrefault_minor`,
  `oom_kill`), `/proc/meminfo` (`SwapTotal`, `SwapFree`, `Mlocked`), new
  `0444 /proc/swaps`, and `0644 /proc/sys/vm/reclaim_limit` (root-writable
  reclaim watermark for deterministic testing and memory-pressure tuning).
- Update `sysinfo(2)` so `/bin/free` displays live `Swap: total used free`.
- Add pure-POSIX `/bin/mkswap`, `/bin/swapon`, and `/bin/swapoff` to
  `/bin/tutils` (`user/posix_tool_utils/tu_swap.c`, expanding `/bin` from `172`
  to `175` utilities).

## Consequences

- `micros` completes its virtual memory architecture: working sets can cleanly
  overcommit beyond the `8 MiB` dynamic RAM pool onto persistent MFS swapfiles,
  hot pages stay resident via hardware-observed Sv39 Clock aging, `mlock()`
  genuinely pins pages, `fork()` preserves swapped pages without thrashing, and
  unrecoverable exhaustion triggers clean `SIGKILL` OOM termination.
- `VM -> BLK` adds zero IPC cycles and leaves `micros-vm-server.elf` well
  within its `384`-page resident limit (`~235/384` pages) and `1`-page stack.
- Verified with host ASan/UBSan tests (`vm_swap_test`, `mfs_core_test`,
  `vfs_mfs_test`, `posix_tool_utils_test`), `test-qemu-vm-fault`,
  `test-qemu-mfs-root`, and two-boot 4-hart `test-qemu-os-full` (including live
  `>8 MiB` physical dynamic-pool overcommit, hot-vs-cold Clock verification,
  `mlock` pinning, swapped `fork()`, `swapoff`, and OOM `SIGKILL` exit `137`).
