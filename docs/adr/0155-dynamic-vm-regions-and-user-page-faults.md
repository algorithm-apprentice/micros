# ADR-0155: Dynamic VM Regions, User Page Faults, and Demand-Zero Mappings

- Status: Accepted
- Date: 2026-12-06
- Refines: ADR-0006, ADR-0011, ADR-0021, ADR-0045, ADR-0046, ADR-0050, ADR-0154
- Supersedes in part:
  - Treating every unprivileged application Sv39 page fault as a fatal kernel
    panic (ADR-0050);
  - Restricting active application memory exclusively to the fixed ELF, stack,
    and single file-page slots after activation (ADR-0050, ADR-0154).

## Context

Milestone 8 completed persistent block storage, journaled MFS, and an
asynchronous single-page file-backed VM transport. Entering Milestone 9
(Step 18, POSIX system semantics), applications still lack dynamic virtual
memory (`mmap`, `munmap`, `mprotect`), demand paging, and fault containment:
every unprivileged Sv39 page fault currently panics the entire kernel, and
every application is confined to its static ELF image, one stack page, and one
reserved file slot.

From first principles, dynamic virtual memory and kernel-to-VM page-fault
resolution are the shared foundation required before copy-on-write `fork`
(`SOM-06`), general POSIX `mmap`/`mprotect`/`msync` (`SOM-14`), dynamic user
heaps in `libc` (`SOM-17`), and fault signal delivery (`SOM-09`). Following
MINIX 3 (`SOM-04`, ADR-0080), the kernel owns only trap interception, thread
fault parking, asynchronous notification, checked Sv39 page-table mutation,
and frame-ownership enforcement; VM owns region policy, physical frame
allocation, reference counting, and page-fault decisions in user space.

## Decision

### 1. Dynamic user virtual address window and Sv39 layout

Every Sv39 user address space covers `0x40000000..0x7fffffff` (1 GiB) under
one level-one middle table (`table_frames[1]`):

- `middle_index = 0` (`0x40000000..0x401fffff`): static ELF image and the
  ADR-0154 reserved file-page slot (`0x40010000`) in `table_frames[2]`.
- `middle_index = 1..510` (`0x40200000..0x7fdfffff`): dynamic user virtual
  memory window (1,020 MiB, 510 dynamic level-zero page tables, 261,120
  4 KiB pages).
- `middle_index = 511` (`0x7fe00000..0x7fffffff`): static application stack in
  `table_frames[3]`.

Dynamic mappings are strictly disjoint from static ELF, stack, and ADR-0154
slots. Dynamic level-zero page tables are allocated by VM on first resident
leaf within a 2 MiB window and reclaimed when their resident leaf count returns
to zero.

### 2. Kernel-to-VM asynchronous page-fault pipeline

Add `MICROS_THREAD_RTS_PAGEFAULT` (`0x40`) to the thread runtime flags and
two disjoint kernel-origin notification bits:

- `MICROS_KERNEL_EVENT_VM_PAGEFAULT` (`0x40`) delivered to VM;
- `MICROS_KERNEL_EVENT_PM_FAULT_EXIT` (`0x80`) delivered to PM.

When an active `MICROS_PRIVILEGE_PROFILE_APPLICATION` thread traps in U-mode
with an Sv39 instruction, load, or store page fault (`scause` = 12, 13, or 15)
after bootstrap is sealed and VM handoff is complete:

1. The kernel captures the thread's exact execution context (with `sepc`
   pointing to the faulting instruction), sets `MICROS_THREAD_RTS_PAGEFAULT`,
   records `(endpoint, fault_token, fault_address, fault_cause, fault_pc)` in a
   bounded per-process FIFO queue, injects `MICROS_KERNEL_EVENT_VM_PAGEFAULT`
   to VM, and reschedules.
2. Faults originating from static services (launcher, VM, PM, TTY, RAMFS, VFS,
   BLK, MFS, DS, SCHED, RS) remain fatal kernel panics.
3. VM dequeues pending faults asynchronously, resolves each against the
   process's region tree, and either installs/restores the needed Sv39 mapping
   and resumes the exact `(endpoint, fault_token)` so `sret` re-executes
   `sepc`, or rejects the fault through `FAULT_KILL`.
4. `FAULT_KILL` marks the faulted thread `RTS_PAGEFAULT | RTS_INACTIVE`,
   enqueues `(endpoint, fault_cause)` for PM, and injects
   `MICROS_KERNEL_EVENT_PM_FAULT_EXIT` to PM. VM immediately returns to its
   receive loop without synchronously calling PM.
5. PM dequeues pending fault exits via `MICROS_PM_CONTROL_FAULT_DEQUEUE` (9)
   and runs the standard four-phase exit teardown (`VFS_EXIT_PROCESS`,
   `PM_CONTROL_EXIT_DETACH`, `VM_CONTROL_EXIT_RELEASE`,
   `PM_CONTROL_RELEASE_EXITED_PROCESS`), recording `MICROS_PM_EXIT_FAULT` with
   `exit_code = fault_cause` and waking any waiting parent without panicking
   the kernel.

### 3. Frame ownership and checked VM kernel ABI

Add `MICROS_FRAME_OWNER_VM_HIDDEN` to `enum micros_frame_owner_kind` as a
process-qualified owner class for resident dynamic frames currently protected
with `PROT_NONE` (unmapped in hardware so user loads, stores, and fetches
fault, while preserving page bytes across `PROT_NONE` to readable transitions).
The complete address-space validator enforces that `VM_WIRED` frames are
reachable in the process's page table while `VM_HIDDEN` frames are strictly
absent from the page table.

Add VM-only kernel operation `MICROS_SYSCALL_ABI_VM_DYNAMIC` (19), authorized
by VM's existing `MICROS_KERNEL_OPERATION_VM_HANDOFF` privilege and bound VM
identity:

1. `FAULT_DEQUEUE` (1): claim oldest pending application page fault into a
   wired VM buffer (`struct micros_vm_page_fault_info`).
2. `FAULT_RESUME` (2): wake exact `(endpoint, fault_token)` thread to retry
   `sepc`.
3. `FAULT_KILL` (3): mark exact `(endpoint, fault_token)` thread fault-killed
   and notify PM asynchronously.
4. `INSTALL_TABLE` (4): install a zeroed `FREE -> PROCESS_PAGE_TABLE` L0 frame
   at `middle_index` `1..510` in an inactive/faulted application root.
5. `REMOVE_TABLE` (5): verify an L0 table at `middle_index` `1..510` is empty,
   clear its middle PTE, shoot down TLB, and return `PROCESS_PAGE_TABLE -> FREE`.
6. `MAP_PAGE` (6): install a dynamic leaf in `[0x40200000, 0x7fe00000)` with
   W^X-checked Sv39 user permissions (`R`, `R|W`, `X`, or `R|X`), either
   zero-filling a `FREE -> VM_WIRED` frame or restoring a preserved
   `VM_HIDDEN -> VM_WIRED` frame without zeroing, then executing `sfence.vma`
   (and `fence.i` when executable).
7. `PROTECT_PAGE` (7): update leaf permissions in place (`sfence.vma`, plus
   `fence.i` when adding execute), or hide a resident leaf to `VM_HIDDEN` with
   `*leaf = 0` for `PROT_NONE`.
8. `UNMAP_PAGE` (8): remove a mapped (`VM_WIRED -> FREE`) or hidden
   (`VM_HIDDEN -> FREE`) dynamic page for an inactive/faulted application.
9. `EXIT_UNMAP_PAGE` (9) and `EXIT_REMOVE_TABLE` (10): token-verified
   (`exit_token`, `load_token`, `mapping_generation`) teardown of dynamic pages
   and L0 tables during `EXIT_DETACHED` before `MICROS_VM_EXIT_RELEASE`.

The kernel tracks exact `dynamic_page_count`, `dynamic_table_count`, and
`hidden_page_count` on each application's mapping record and rejects
`MICROS_VM_EXIT_RELEASE` until all three reach zero.

### 4. MINIX-baseline VM region engine and user protocol

VM maintains three per-process AVL trees backed by bounded static pools:

- **Region tree**: disjoint `[base, base + length)` intervals in
  `[0x40200000, 0x7fe00000)` supporting `O(log R)` lookup, insert, remove,
  split, and free-gap selection.
- **Resident page tree**: sparse `O(log P)` index of materialized pages (both
  mapped and `PROT_NONE`-hidden) backed by a reference-counted `phys_block`
  pool ready for copy-on-write sharing in the next slice. Range operations
  (`munmap`, `mprotect`, `exit`) touch only actually resident pages in
  `O(log P + k)` time.
- **Dynamic L0 table tree**: `O(log T)` index by `middle_index` tracking
  resident leaf counts so empty L0 tables are reclaimed immediately.

Applications receive VM's endpoint in `MICROS_AT_VM_ENDPOINT` (5) in `auxv`
(`MICROS_APPLICATION_AUXV_COUNT = 6`), and production application profiles
grant `CALL` permission to VM. Applications call VM directly with version-1
48-byte payloads for:

- `MICROS_VM_MESSAGE_MMAP` (`0x00050010`): anonymous private mappings
  (`MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS`, optional `FIXED` and
  `POPULATE`), zero frames allocated up front unless `POPULATE` is requested.
- `MICROS_VM_MESSAGE_MUNMAP` (`0x00050011`): full or partial range unmapping
  with automatic boundary splitting and frame/table reclamation.
- `MICROS_VM_MESSAGE_MPROTECT` (`0x00050012`): full or partial range protection
  updates requiring complete region coverage, W^X enforcement, and data
  preservation across `PROT_NONE`.

Existing PM and VFS control messages to VM continue to reject non-PM / non-VFS
callers with `CALLER`.

## Scope and verification

This slice delivers dynamic anonymous VM regions, kernel-to-VM page faults,
fault-safe application termination (`MICROS_PM_EXIT_FAULT`), and `mmap`,
`munmap`, and `mprotect`. Copy-on-write `fork` (`SOM-06`), multi-page demand
file-backed `mmap`/`msync` (`SOM-14`), signals (`SOM-09`), and public POSIX
headers/libc (`SOM-17`) build directly on this foundation in subsequent slices.

Verification covers:

- Native unit and randomized AVL/region/dynamic-VM model tests under ASan/UBSan
  checking balance invariants, `O(log R)` lookup bounds, splits, `PROT_NONE`
  hide/restore, fault resolution, OOM rollback, and complete teardown;
- Native kernel frame-ownership and PM fault-exit control regressions;
- Real RISC-V64 QEMU end-to-end verification (`test-qemu-vm-fault`) exercising
  multi-L0 demand-zero `mmap`, grants over faulted `mmap` buffers, `mprotect`
  `RW -> R` and `RW -> PROT_NONE -> RW` data preservation, W^X rejection,
  partial `munmap`/`mprotect` splits, fatal faults (NULL, unmapped, write to
  read-only, `PROT_NONE`, execute non-exec) cleanly terminating children with
  `MICROS_PM_EXIT_FAULT` without kernel panic, normal exit cleanup, and zero
  resource leaks back to baseline.

## References

- [VM bootstrap and handoff](0045-static-vm-bootstrap-and-handoff.md)
- [Post-handoff ELF spawn and exit](0050-post-handoff-elf-spawn.md)
- [MINIX structural and algorithmic baseline](0080-minix-structural-and-algorithmic-baseline.md)
- [Asynchronous file-backed VM page](0154-asynchronous-file-backed-vm.md)
- [Staged omissions](../research/posix-staged-omission-manifest.md)
