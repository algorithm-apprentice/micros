# MINIX VM Snapshot-Lifetime Study

## Fixed evidence

```text
micros source: 5ee2e54002be02555a97d655e953ea9acbffae9a
micros tree:   cdccdde9388b59a8ffc23407818a8c3e6699b2a6
MINIX source: 4db99f4012570a577414fe2a43697b2f239b699e
```

VM05 #280 is the preceding merged outcome. VM06's actual predecessors are
BOOT02 #268, VM03 #276 and VM05 #280.
The [Accepted contract](../../architecture/vm-snapshot-lifetime.md) defines the
selected bounded transport correction. No executable prototype was authored
for this study.

## Fixed MINIX lifetime

`minix/servers/vm/main.c:428-455` imports `kernel_boot_info` and obtains the
available memory chunks. `minix/servers/vm/utility.c:42-79` copies the bounded
kernel memory map into VM's local chunk representation and rounds it to pages.

`minix/servers/vm/main.c:466-520` initializes VM's physical database and
page-table state, accounts for boot modules/kernel memory, loads the remaining
boot processes, then returns each consumed boot-file blob through `free_mem`.
The existing [VM baseline](minix-vm-bootstrap-and-handoff.md) traces those
allocator and wired-working-set owners.

The reference has bounded kernel bootstrap inputs and VM-owned final memory
state. It does not retain a second full per-frame wire database in privileged
permanent storage. Reproducing that ownership/lifetime does not require
copying its ABI, changing the accepted `micros` boot format, or introducing
post-handoff recovery.

## Current complete trace

| Current owner | Role and lifetime |
| --- | --- |
| `kernel/vm/vm_snapshot.c` | Owns one aligned static 364,704-byte object; stages wired mappings, collects every static space/leaf, builds the complete object and publishes a borrowed `info` pointer plus summary/index. |
| `kernel/boot/bootstrap_preparation.c:prepare_vm_snapshot` | Copies that object into the checked VM image, compares the complete destination, prepares kernel VM handoff state and retains `prepared_vm_snapshot`. |
| `kernel/boot/bootstrap_runtime_validation.c:micros_bootstrap_runtime_validate_vm_prepared` | Requires PREPARED, validates the kernel copy, re-inventories live authority, compares the summary and compares the actual VM bytes against the retained copy. |
| `kernel/vm/vm_handoff_syscall_boot.c:micros_vm_handoff_syscall_handle_ready` | Owns complete ready-time validation and summary matching before the non-failing wired handoff and VM phase commit. |
| `kernel/boot/bootstrap_preparation_rollback.c` | Clears the borrowed result during reset/rollback; it does not release the snapshot's permanent BSS. |
| `kernel/tests/memory/address_space_handoff_test_snapshot.c` | Uses the real producer and validator in the synthetic handoff component, including a retained-allocation stale-snapshot control. |

The permanent object has no post-handoff authoritative consumer. The
existing phase gate already excludes prepared validation after handoff.
Kernel allocator/owner/PTE mirrors and the compact handoff state retain
ordinary authority. Clearing or forgetting the pointer alone would leave the
same privileged pages reserved.

## Why direct page emission is the smaller correction

The destination already exists: the checked, page-aligned VM object lies
inside its prepared RW/NX image. Existing bootstrap range helpers translate
and access exact process-owned RAM in bounded chunks. VM05 already supplies
the shared movement provider.

The producer can derive exactly the same serialized values from kernel facts,
emit through one page buffer, perform a complete final readback, and retain
only the existing compact summary/identity. At ready, exact regeneration and
comparison re-establishes authority from current kernel facts rather than
treating a VM hash or pointer as authority.

The stream must remain one fixed boot format and a fixed number of complete
passes. Restarting the whole mapping/frame inventory for each emitted page
would exchange a storage defect for a work defect.

## Verified mapping-inventory composition constraint

Independent design review identified a real lease conflict in the first
proposal. Current `user_address_space_mapping.c:687-713` keeps full validation
scratch across `micros_user_address_space_visit_mappings_locked` and its
visitors. `user_address_space_runtime.c:232` enters FULL mode, while
`micros_user_address_space_require_idle` rejects it with `BUSY`.
Both existing bootstrap writing/comparison sinks call ordinary translation.

Thus a flush inside a mapping visitor cannot simply call either sink under
ordinary inventory. SIE-clear execution and earlier destination preflight do
not release that scratch lease.

The corrected design retains ordinary inventory for complete preflight and
counting, ends that scratch lifetime, then uses a snapshot-only memory-owned
prevalidated read-only traversal in the same protected epoch. Its qualified
callbacks may write only the admitted payload or compare it, not mutate
mapping/owner/process/allocator metadata or recurse into inventory.
Ordinary inventory, translation and mutation guards remain unchanged.
Native/target evidence must exercise actual in-visitor multi-block flushes
through both real sinks, not an always-successful substitute.

## Rejected alternatives and concrete costs

### Reclaim a linker-tail snapshot region

This could preserve contiguous construction, but is not a local free:

- `bootstrap_memory.c` excludes all `[0, __kernel_end)` and validates that
  every managed interval starts after it;
- typed-owner initialization requires a pristine free allocator;
- MEM02 requires a pristine mapper entry, and actual table slot `i` equals
  compact managed-frame index `i`;
- kernel-map validation requires the complete allocated set to be exactly
  its page tables;
- kernel writable and managed RAM domains are deliberately disjoint; and
- the boot serializer rejects `KERNEL_TEMPORARY`, while complete handoff
  requires none and changes classifications without freeing frames.

A reclaimable prefix would therefore require new reservation/owner lifetime,
table-index offsets, mapping-domain and future-free snapshot semantics, plus
an integrated temporary release commit and zero-size/unlinked-image rules.
That is more authority and initialization change than needed for B07-F006.

### Share physical linker storage with the VM object

This additionally changes static-image page adoption and reverse cleanup.
The partial last boot-object page may also contain unrelated VM BSS.
It would need an exact process-generation transfer rather than an unchecked
physical alias, and the kernel copy would no longer be an independent shadow.
Avoid those new loader/owner rules.

### Temporarily activate VM's root and SUM

It gives a contiguous view without duplicate storage, but adds an unnecessary
privilege/activation exception. The current checked physical range mechanism
already transports the same bytes without trusting a user pointer.

### Keep a permanent smaller snapshot arena

A new BSS page/arena would still outlive its only required phase and add a
borrow protocol. Use a real automatic function lifetime if the unchanged
kernel stack gate permits it; do not allocate a full object on the stack.

## Resource and complexity evidence

The VM05 complete certificate records observed kernel boot roots at
7,520/16,384 bytes and supervisor/trap-dispatch roots at 11,264/16,384.
The existing `micros_vm_snapshot_prepare` and prepared validator frames are
208 and 128 bytes respectively; the snapshot-current validator is 256 bytes.
VM's own graph bound and observed use are 3,744/4,096.

These are measured baselines, not approval of an unbuilt function.
The selected design caps the extra transport working set at one 4-KiB
automatic block plus 512 bytes of metadata/stream state, with full preflight
outside that frame's lifetime. Every actual compiler/linked/target bound
must still pass.

For serialized length `n`, active frames `m`, leaves `l` and actual inventory
work `p`, a fixed number of complete emission/compare passes is
`O(n + m + l + p)` work with page-bounded storage. Full current authority
preflight remains separately counted. There is no per-page whole-prefix
multiplier, full mapping/frame staging array or retained pointer.

## Adaptation ledger

| Choice | Classification | Reason |
| --- | --- | --- |
| Final memory database owned by VM, no full privileged transport retained | Baseline parity | Match the fixed bootstrap-input/final-owner lifetime. |
| Existing 364,704-byte pointer-free VM wire object | Required adaptation | Preserve accepted RISC-V/static-bootstrap, typed identity and complete import semantics. |
| Page-bounded emission through checked physical ranges | Required adaptation | Initialize the existing isolated destination without a full kernel copy or new pointer authority. |
| Full post-write and ready-time regeneration/comparison | Compatible extension | Preserve complete byte and kernel-authority evidence with linear whole-pass work. |
| Phase-bounded kernel automatic workspace and linked proof | Compatible extension | Establish actual storage lifetime without increasing an architectural budget. |
| VM restart, paging, file-backed mappings and broader snapshots | Staged substitution | Their existing SOM/LIFE owners remain; no transport object is retained speculatively for them. |

Independent design review is clean after correction of the scratch-lifetime
finding. The separate design merge still precedes implementation.
