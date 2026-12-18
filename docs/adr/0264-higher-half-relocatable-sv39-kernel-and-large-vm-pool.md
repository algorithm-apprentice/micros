# ADR-0264: Higher-Half Relocatable Sv39 Kernel, Full 256 GiB User Virtual Space, and Large-Memory VM Pool

- Status: Accepted
- Date: 2026-12-18
- Refines: ADR-0018, ADR-0021, ADR-0101, ADR-0155, ADR-0158, ADR-0204, ADR-0244, ADR-0247, ADR-0263
- Supersedes in part: ADR-0018's identity-mapped kernel layout (`0x80200000`); ADR-0021's single-slot (`VPN2 = 1`, `1 GiB`) user virtual window (`[0x40000000, 0x80000000)`); ADR-0247's 512-slot (`2 MiB`) single-page `SWAP_MAP`/`SWAP_CTL_ON` ceiling

## Context

Milestone 16 completed the v2.0 engineering foundation (`CMakeLists.txt`
modularization, VFS module decomposition, and 3-way parallel `test-qemu-os-full`
CI). Milestone 17 in [the roadmap](../roadmap.md) resolves three coupled memory
architecture ceilings identified in the v1.0 audit:

1. **Identity-mapped non-PIE `0x80200000` kernel linkage**:
   - `arch/riscv64/kernel.ld` links the supervisor kernel at physical address
     `0x80200000`, `kernel/memory/address_space.c` builds identity mappings
     (`VA == PA`), and `kernel/memory/bootstrap_memory.c` reserves
     `[0, __kernel_end)`.
   - On physical RISC-V64 boards whose DRAM begins at `0x0`, `0x40000000`
     (StarFive JH7110 VisionFive 2), `0x90000000`, or above 4 GiB, U-Boot
     `booti` loads `micros.Image` at `DRAM_BASE + 0x200000`. An identity-mapped
     non-PIE kernel linked at `0x80200000` cannot execute at any other physical
     address, and any board with RAM in `[0x40000000, 0x80000000)` collides
     with Sv39 root slot `1` (`MICROS_USER_ADDRESS_SPACE_USER_ROOT_INDEX = 1`).
2. **1 GiB single-slot user virtual address ceiling**:
   - Because kernel identity RAM (`VPN2 >= 2`) and MMIO (`VPN2 = 0`) occupied
     lower canonical Sv39 slots, user processes were confined to `VPN2 = 1`
     (`[0x40000000, 0x80000000)`), with dynamic `VM` mappings confined to
     `[0x40200000, 0x7fe00000)` (`~1020 MiB`) under a single fixed L1 page
     table (`table_frames[LEVEL_ONE]`), limiting ChaCha20 ASLR to ~17.5 bits
     and preventing multi-GiB sparse mappings or high-VA placement.
3. **8 MiB `VM` dynamic physical pool, 2 MiB swap cap, and 4 MiB PIE cap**:
   - `servers/vm/vm_region.h` bounds system-wide dynamic physical memory to
     `MICROS_VM_PHYS_BLOCK_CAPACITY = 2048` (`8 MiB`), resident/COW/swapped
     page records to `3072` (`12 MiB`), regions to `256`, dynamic page tables
     to `256`, and swap slots to `MICROS_VM_SWAP_MAX_SLOTS = 512` (`2 MiB`)
     with an `O(N^2)` duplicate-block check in `servers/vm/vm_dynamic.c`.
   - `lib/posix/posix_dlfcn_core.h` caps PIE/shared-object executables at
     `MICROS_DL_MAX_IMAGE_SIZE = 4 MiB` and `dl_read_entire_fd()` buffers the
     entire file on the heap before copying into `mmap()`ed segments, doubling
     peak memory usage.

These three ceilings are tightly coupled: moving the kernel cleanly into the
Sv39 higher half frees all 256 lower-half `VPN2` slots (`256 GiB`) for user
space, eliminates physical/virtual collisions at any `DRAM_BASE`, and unlocks
large dynamic `VM` pools, large swapfiles, and large executables without
violating the `128 MiB` v0.1 baseline budget or zero-leak resource invariants.

## Decision

### 1. Sv39 Higher-Half Virtual Address Layout

Every supervisor mapping moves exclusively into the Sv39 upper canonical half
(`VPN2 256..511`, `[0xffffffc000000000, 0xffffffffffffffff]`, `U = 0`):

```text
Lower canonical half (User Space, 256 GiB, VPN2 0..255):
  0x0000000000000000 .. 0x000000000000ffff : Unmapped null-pointer guard (64 KiB)
  0x0000000000010000 .. 0x0000003fffffffff : Private per-process user space
    - 0x0000000040000000                   : Static service / app ELF base (unchanged ABI)
    - 0x000000007fffe000                   : TTY UART / VM scratch virtual page (unchanged)
    - 0x000000007ffff000 .. 0x80000000     : Initial static stack page (unchanged)
    - [0x0000000000200000, 0x3fffe00000)   : Dynamic VM region space (excluding static
                                             [0x40000000, 0x40200000) and [0x7fe00000, 0x80000000))
  Invariant: kernel_root->entries[0..255] == 0 unconditionally.

Upper canonical half (Kernel Space, 256 GiB, VPN2 256..511, U = 0):
  0xffffffc000000000 .. 0xffffffefffffffff : Linear direct physmap (192 GiB, VPN2 256..447)
    - VA = MICROS_KERNEL_PHYSMAP_BASE + PA for authorized ranges with PA < 192 GiB
    - Maps ONLY allocator-managed RAM ranges (R|W, 1 GiB / 2 MiB / 4 KiB leaves)
    - Maps ONLY FDT-authorized platform MMIO pages (UART, PLIC, VirtIO: R|W, 4 KiB leaves,
      adjacent guard pages strictly unmapped)
    - Kernel image physical range [kernel_phys_base, kernel_phys_end) is reserved out of
      managed RAM, guaranteeing zero writable physmap alias of kernel RX/R pages
  0xfffffff000000000 .. 0xffffffff7fffffff : Reserved kernel dynamic/MMIO window (62 GiB,
                                             VPN2 448..509; reserved for high-PA PCIe/ioremap)
  0xffffffff80000000 .. 0xffffffffffffffff : Higher-half kernel image (2 GiB, VPN2 510..511)
    - Linked at VMA = 0xffffffff80000000 (-mcmodel=medany, default ELF LMA = 0x80200000)
    - Loaded at any 2 MiB-aligned runtime physical address P = micros_kernel_phys_base
    - Exact W^X mappings: .text (R|X), .rodata (R), .data/.bss/stacks (R|W/NX)
    - Leaf selection checks BOTH (va | pa) alignment for 1 GiB / 2 MiB / 4 KiB leaves
```

### 2. Position-Independent Early Boot and Secondary-Hart Trampoline

- `arch/riscv64/boot.S` retains the exact 64-byte RISC-V Linux `booti` v0.2
  header (`RSC\x05`, `text_offset = 0x200000`, `image_size = __kernel_end - __kernel_start`)
  at `_start`.
- Before activating Sv39, `_start_entry` uses PC-relative `la` (`auipc + addi`
  under `-mcmodel=medany`) to discover its exact runtime physical load address
  `P = micros_kernel_phys_base`, zeroes `.bss` at physical `[P + bss_start_off, P + bss_end_off)`,
  and constructs a minimal static 2-page early Sv39 page table in `.bss`
  (`micros_early_boot_l2` + `micros_early_boot_l1`):
  - maps `[0xffffffff80000000, 0xffffffff80000000 + aligned_kernel_size) -> [P, ...)`
    using 2 MiB leaves (supporting kernels up to 1 GiB with 1 L1 table);
  - maps the 192 GiB early linear physmap (`VPN2 256..447`, 1 GiB RW/NX leaves)
    so FDT parsing (`micros_phys_to_virt(fdt_pa)`), early UART MMIO, and final
    page-table construction use identical higher-half virtual addresses before
    and after `micros_kernel_address_space_initialize()`;
  - temporarily installs 1 GiB identity leaf(s) covering `[P, P + kernel_size)`
    solely for the `csrw satp; sfence.vma; jr higher_half` transition.
- Immediately upon reaching higher-half `_start_high`, `boot.S` clears the
  temporary lower-half identity entries from `micros_early_boot_l2`, executes
  `sfence.vma x0, x0`, loads the higher-half `__boot_stack_top`, and invokes
  `kernel_main(hart_id, fdt_pa)`.
- For SMP bring-up (`kernel/smp/smp_runtime.c`), `micros_smp_initialize()`
  temporarily restores the `[P, P + kernel_size)` identity slot in
  `micros_early_boot_l2`, invokes `sbi_hart_start()` with the physical entry
  `micros_kernel_virt_to_phys(micros_secondary_hart_entry)` and higher-half
  `struct micros_hart *` opaque pointer, waits for all secondary harts to pivot
  to the higher half and switch `satp` to the final W^X `micros_smp_kernel_root_pa`,
  and clears the temporary identity slot again.
- `kernel/memory/bootstrap_memory.c` reserves `[0, 4096)` (protecting the null
  physical sentinel on `DRAM_BASE = 0x0` boards) and
  `[kernel_phys_start, kernel_phys_end)` rather than `[0, __kernel_end)`, and
  clips FDT `/memory` ranges to the 192 GiB physmap ceiling (`MICROS_KERNEL_PHYSMAP_SIZE`).
- `include/micros/kernel_memory_map.h` centralizes `micros_phys_to_virt()`,
  `micros_phys_to_virt_const()`, `micros_mmio_phys_to_virt()`, and
  `micros_kernel_virt_to_phys()` (evaluating to direct physmap/kernel offsets on
  RISC-V64 target builds and identity no-ops on x86_64 host unit tests where
  `physical_address` holds host pointers). All kernel page-table, IPC, grant,
  syscall copy, VirtIO DMA, PLIC, UART, and diagnostic physical dereferences
  route through this single boundary.
- `tools/package_board_image.py` accepts higher-half kernel ELFs where
  `e_entry == lowest_p_vaddr` (while preserving compatibility with identity ELFs
  where `e_entry == lowest_p_paddr`), flattens segments by `p_paddr`, and emits
  a position-independent `micros.Image` bootable via `booti` at any `DRAM_BASE`.
- After `MICROS_MMU_READY` (kept unchanged for existing parsers), boot emits:
  `MICROS_KERNEL_MAP vbase=0xffffffff80000000 pbase=0x... physmap=0xffffffc000000000`.

### 3. Full 256 GiB Sv39 Low Canonical User Virtual Space

- `include/micros/user_address_space.h` separates overall user virtual space
  from the fixed static image base:
  - `MICROS_USER_VIRTUAL_BASE = 0x0000000000010000` (64 KiB null guard)
  - `MICROS_USER_VIRTUAL_END  = 0x0000004000000000` (256 GiB, full low half)
  - `MICROS_USER_IMAGE_BASE   = 0x0000000040000000` (static service / app base)
  - `MICROS_USER_STACK_TOP    = 0x0000000080000000` (static service / app stack)
- `kernel/memory/user_address_space*.c` replaces the single `VPN2 = 1` root slot
  with full lower-half ownership (`VPN2 0..255`):
  - every process root copies `kernel_root->entries[256..511]` and requires
    `kernel_root->entries[0..255] == 0`;
  - page-table creation, lookup, validation, visitor walks, and destruction
    operate across all 256 user root slots (`0..255`) with full 39-bit VA
    reconstruction `((root << 30) | (middle << 21) | (leaf << 12))`.
- `include/micros/vm_dynamic.h` expands dynamic user space across the full low
  canonical half:
  - `MICROS_VM_DYNAMIC_MIN   = 0x0000000000200000` (2 MiB)
  - `MICROS_VM_DYNAMIC_BASE  = 0x0000000040200000` (default non-ASLR hint, unchanged)
  - `MICROS_VM_DYNAMIC_LIMIT = 0x0000003fffe00000` (`256 GiB - 2 MiB`)
  - Static windows `[0x40000000, 0x40200000)` (`VPN2 = 1, VPN1 = 0`) and
    `[0x7fe00000, 0x80000000)` (`VPN2 = 1, VPN1 = 511`) remain reserved static
    holes rejected by dynamic region validation and skipped by gap search.
- Dynamic page-table management in `VM` and `kernel/vm/vm_dynamic_syscall.c`
  uses a unified 32-bit `table_key` without adding new syscall numbers:
  - L0 table at `(root_index, middle_index)`: `table_key = (root_index << 9) | middle_index` (`0..131071`);
  - L1 table at `root_index` (`0..255`, `root_index != 1`):
    `table_key = MICROS_VM_TABLE_KEY_L1_FLAG | root_index` (`0x80000000 | root_index`).
  - `VM` installs L1 tables before child L0 tables (and in `fork()` clones L1
    before L0), tracks child L0 count in the L1 node's `leaf_count`, and tears
    down empty L0 tables before empty L1 tables so `mapping->dynamic_table_count`
    returns strictly to `0` on exit.
- ChaCha20 ASLR (`servers/vm/vm_aslr.c`) randomizes across `VPN2 2..254`
  (`253 * 512 * 384 = 49,741,824` positions, ~25.6 bits of entropy), keeping
  low hints and non-ASLR deterministic placement intact.

### 4. Large-Memory VM Pool, Chunked 64 MiB Swap, and 32 MiB Streaming Executables

- **Scaled `VM` dynamic pool (`servers/vm/vm_region.h`)** -- keeping all AVL
  indices in `uint16_t` (`< UINT16_MAX`) and keeping `micros_vm_server` well
  within 128 MiB baseline budgets (`--resident-page-limit 896`, ~2.8 MiB actual):
  - `MICROS_VM_PHYS_BLOCK_CAPACITY`: `2048 -> 32768` (**128 MiB** dynamic physical RAM, 16x);
  - `MICROS_VM_RESIDENT_PAGE_CAPACITY`: `3072 -> 49152` (**192 MiB** mapped/COW/swapped pages, 16x);
  - `MICROS_VM_REGION_CAPACITY`: `256 -> 1024` (4x);
  - `MICROS_VM_DYNAMIC_TABLE_CAPACITY`: `256 -> 2048` (8x, 4 GiB concurrent active L0 windows);
  - `MICROS_VM_SHARED_OBJECT_CAPACITY`: `32 -> 64` (2x);
  - `MICROS_VM_OBJECT_PAGE_CAPACITY`: `512 -> 4096` (**16 MiB** shared/file pages, 8x).
  - All 11 static services total ~1,940 pages, remaining comfortably below
    `MICROS_VM_MAX_STATIC_MAPPINGS = 4096` (`MICROS_VM_BOOT_INFO_SIZE` unchanged).
- **64 MiB chunked swap protocol (`MICROS_VM_SWAP_MAX_SLOTS = 16384`, 32x)**:
  - `MICROS_MFS_MESSAGE_SWAP_MAP` extends its zero-reserved payload bytes
    `[28..35]` with `(start_slot, total_slots)` so `MFS` maps up to `1024`
    block numbers (`4096` B) per IPC call using its existing single bounce page,
    pinning the inode when the final chunk completes (while remaining 100%
    backwards-compatible when `start_slot == 0 && total_slots == 0`).
  - `MICROS_VM_MESSAGE_SWAP_CTL` adds chunked commands
    `MICROS_VM_SWAP_CTL_LOAD_CHUNK` (`5`), `MICROS_VM_SWAP_CTL_ACTIVATE` (`6`),
    and `MICROS_VM_SWAP_CTL_ABORT` (`7`) while retaining `MICROS_VM_SWAP_CTL_ON`
    (`1`) for small single-grant callers (`<= 512` slots). `VFS` streams chunks
    through its existing 4 KiB `backend_page` (removing the old static 2 KiB
    `vm_req` scratch from `VFS` BSS).
  - `VM` replaces the `O(N^2)` swap duplicate-block scan with an `O(N log N)`
    heapsort duplicate check over a bounded scratch index array.
  - `user/posix_tool_utils/tu_swap.c` (`mkswap`) raises `TU_SWAP_MAX_PAGES` to
    `16384` (`64 MiB`).
- **32 MiB streaming PIE/dynamic executable loader (`lib/posix/posix_dlfcn*.{h,c}`)**:
  - Raise `MICROS_DL_MAX_IMAGE_SIZE` from `4 MiB` to **`32 MiB`** (`32 * 1024 * 1024`),
    well above the `8 MiB+` Milestone 17 target.
  - Stream `PT_LOAD` segment bytes from the executable descriptor directly into
    the `mmap()`ed target pages after reading only the ELF header and program
    header table (`<= 4 KiB`), eliminating the duplicate full-file heap buffer
    so an `8-32 MiB` PIE executable loads in 1x RAM without exhausting heap.
  - Keep `MICROS_APPLICATION_EXECUTABLE_SIZE_MAX = 512 KiB` for the v0.1 direct
    static `VFS -> VM` spawn fast path so `VFS`/`VM`/kernel static tables stay
    compact on 128 MiB targets; all native `/bin/c17` executables default to
    `ET_DYN` PIE + `PT_INTERP = /lib/ld.so` and scale seamlessly up to `32 MiB`.

### 5. Verification Gates

- Host ASan/UBSan CTests: new `kernel-memory-map` tests (VA/PA translation,
  physmap bounds, alignment-aware leaf selection, relocatable reservation
  including `DRAM_BASE = 0x0`), extended `user-address-space` / `vm-dynamic` /
  `vm-swap` / `posix-dlfcn` tests covering 256 GiB multi-L1 tables, 25.6-bit
  ASLR, 128 MiB pool, 64 MiB chunked swap with `O(N log N)` dedup, and `> 8 MiB`
  streaming PIE loading.
- `test-qemu-mmu`: proves higher-half W^X faults (`0xffffffff80000000`),
  physmap (`0xffffffc000000000`), zero lower-half kernel entries
  (`root->entries[0..255] == 0`), and large-leaf topology on real QEMU Sv39.
- `test-qemu-board-image`: boots the exact same unmodified `micros.Image` on
  `virt` (`0x80200000`), `sifive_u` (`0x80200000`), AND via a position-independent
  `booti` relocation harness at non-`0x80000000` DRAM bases (`0x90000000` /
  `0x90200000` and above-4-GiB `0x100000000` / `0x100200000`) with 4-hart SMP
  and `resources=baseline`.
- `test-qemu-os-full` (`core` shard, `-m 256M`): exercises a multi-process
  `48 MiB` (`> 32 MiB`, 3 x 16 MiB concurrent children) resident memory stress
  test, 64 GiB and 128 GiB high-VA `mmap` + COW `fork`, native execution of an
  `> 8 MiB` (`9 MiB`) PIE binary via `/lib/ld.so`, chunked swap
  `mkswap`/`swapon`/`swapoff`, and zero-leak `resources=baseline` teardown.

## Consequences

- Unmodified `micros.Image` boots through OpenSBI and U-Boot `booti` at any
  2-MiB-aligned physical address and any `DRAM_BASE` `< 192 GiB` (`0x0`,
  `0x40000000`, `0x80000000`, `0x90000000`, `0x100000000`, ...).
- The lower 256 GiB of Sv39 virtual space belongs strictly to U-mode processes;
  any stray kernel dereference of a raw physical address faults immediately.
- User workloads gain `128 MiB` of dynamic physical RAM, `64 MiB` of swap,
  `256 GiB` of virtual space with ~25.6-bit ASLR, and `32 MiB` streaming PIE
  executables, unblocking Milestone 18 user-space drivers and Milestone 21 large
  third-party C builds (`Lua 5.4`, `SQLite 3`).
- Completes Milestone 17 in [the roadmap](../roadmap.md).
