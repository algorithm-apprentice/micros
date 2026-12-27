# ADR-0140: Page-Bounded VM Snapshot Transport

- Status: Accepted
- Date: 2026-11-15
- Refines: ADR-0021, ADR-0043, ADR-0045, ADR-0053, ADR-0055, ADR-0060,
  ADR-0077, ADR-0078, ADR-0080, ADR-0083, ADR-0084, ADR-0107, ADR-0114,
  ADR-0123 and ADR-0135 through ADR-0139
- Supersedes only after Acceptance and separate design merge: the permanent
  kernel boot-snapshot object, its borrowed-pointer result, and comparison
  against that retained object at the prepared-VM boundary

## Context

VM05 #280 is independently reviewed and merged. VM06 has its actual
BOOT02 #268, VM03 #276 and VM05 #280 predecessors and owns B07-F006.

The [fixed study](../archive/research/minix-vm-snapshot-lifetime.md) confirms that
the kernel's 364,704-byte snapshot has no post-handoff authoritative use.
The VM transport object and existing allocator/ledger/PTE mirrors already
retain the required state.

Simply clearing the kernel object would not reclaim its permanent BSS.
Late freeing of a new linker region would change pristine allocation,
MEM02's exact table-ordinal relation, mapping domains and handoff ownership.
A temporary VM-root/SUM window would add a privilege exception. Neither is
necessary to transport one fixed boot object.

Ordinary mapping inventory holds exclusive validation scratch while invoking
its visitor, whereas the checked transport sinks require idle scratch for
translation. Streaming inside that existing visitor would therefore fail
with `BUSY`; SIE-clear execution alone does not resolve the lease conflict.

## Decision

After independent review, Acceptance and separate merge, implement the
[bounded transport contract](../architecture/vm-snapshot-lifetime.md).
This phase contains documentation only.

### Keep the VM object; eliminate the kernel duplicate

Generate the exact existing boot wire image through one page-bounded
automatic buffer into the already prepared, held VM object's mappings.
Do not allocate another complete object, change the wire layout or repurpose
kernel image frames.

Retain the existing compact kernel handoff summary and identity.
The snapshot result no longer lends a pointer to kernel storage.
The bootstrap context's redundant `prepared_vm_snapshot` record is removed;
prepared validation obtains the exact process/root/image/VA/size/summary
from the existing authoritative handoff state.

### Derive every expected byte from kernel authority

Complete source, identity, geometry, frame-owner, mapping and destination
preflight precedes the first destination store. The producer uses actual
kernel facts, not VM-provided counts, permissions, frame classes or pointers.

One bounded metadata plan records the header and at most seven address-space
descriptors. Mapping records are emitted from one complete ordered inventory
per pass, not an inventory restart for each output page. Frame bytes are
derived from the real typed ledger and its wired handoff targets.

Reuse the current header/frame-class/canonical-digest semantics rather than
create another wire dialect or candidate-derived oracle. Common pure
derivation helpers may be shared with the existing contiguous constructor.
The VM's public contiguous validator and its complete diagnostic behavior
remain unchanged.

### Separate validation scratch from snapshot callbacks

Keep ordinary inventory and all mutation guards unchanged. Use its complete
preflight/counting pass before page emission and let that call release its
scratch lease. A snapshot-only, memory-owned prevalidated traversal then
reuses the existing read-only mapping walk without holding validation scratch
across callbacks.

It must bind the actual process generation/root and expected count from that
same protected preflight, require idle scratch and retain the SIE-clear epoch.
Its closed snapshot callbacks may write only admitted destination payload
bytes or compare them; they may not mutate PTEs, owners, allocator or process
bindings, recurse into inventory, or retain traversal state.
Source/callback qualification must establish that complete effect boundary.
This is not a general inventory mode or a tuple-based authority cache.

### Preserve write, readback and handoff boundaries

The write pass emits the complete 364,704-byte image with its digest field
logically zero, then publishes the computed eight-byte digest at its existing
header offset. It preserves zero tails and the last page's unrelated suffix.

After all writes, a separate complete comparison pass regenerates the expected
bytes from the same protected kernel facts and checks the actual destination.
Per-chunk immediate checks alone are not a substitute for that final readback.
Only then may the compact result and kernel PREPARED state be published.

At `VM_READY`, retain complete bootstrap/participant authority checks.
Regenerate the expected image from actual current kernel facts, require its
summary and digest to match the retained kernel summary, and compare every
VM byte before the existing non-failing wired handoff.
The digest is not sufficient authority by itself.

Any write/readback failure returns before result publication and enters the
existing reverse preparation cleanup. A transferred prefix is not reported as
success or repaired by retry. Ready-time comparison is read-only.
After handoff, preparation/revalidation must reject before destination access;
no transport object or workspace is retained or reconstructed for ordinary
commands, diagnostics, reset or recovery.

### Keep the workspace phase-bounded

One private emission/comparison helper owns at most one 4,096-byte automatic
byte buffer. Its accompanying metadata/stream state is at most 512 bytes.
Full source preflight occurs before this helper is entered; the buffer's real
function lifetime ends before result publication, caller rollback, fatal
reporting or handoff commit.

No heap, VLA, full-object automatic, persistent page buffer, generalized
streaming framework, mapping cache, new PTE window, SUM/satp policy,
allocator geometry, table-index offset or ownership kind is introduced.
Actual compiler/linked evidence, not size arithmetic, must prove every
16-KiB kernel and four-KiB VM stack limit.

### Preserve current evidence

Establish actual old compiled/linked snapshot-storage Red, not an absent API
or compiler failure. Native byte/phase/sink controls and the existing
VM-handoff, address-space-handoff and ELF-spawn guests must prove the same
canonical contents, late mismatch/failure behavior and resource lifetime.

Keep all existing cases, model seeds/counts, VM03/VM04/VM05 work rules,
scratch/fence and bootstrap fatal scenarios. Adapt the synthetic handoff
fixture to the real destination contract without replacing authority with a
success stub or claiming a test-owned capture buffer is production storage.

No complete kernel transport object or persistent emission buffer may remain
in ordinary linked products. All current 44 configurations, 113 ELFs,
ten observed stack scopes and budgets remain, with B13 explicitly blocked.
Current source/recipe/primitive/callback upkeep belongs here under ADR-0123.

## Phase and non-goals

Independent design review is clean and this decision is Accepted.
Implementation remains pending the separate design merge; design closes no
finding.

No VM wire or public syscall change; no altered allocation, frame ownership,
mapping or kernel-image reservation policy; no new memory primitive, digest
algorithm, guest or telemetry transport; no LIFE01/LIFE02, VM restart, recovery,
paging, COW, concurrency, larger budget, hosted-CI or node-Q/POSIX acceptance.

## Design review disposition

Fresh independent read-only GPT-6.1 Sol review inspected the complete
eight-document proposal, relevant Accepted contracts, current kernel paths
and exact four-command author evidence. It identified one substantive
inventory-scratch/translation composition gap.

The author verified that finding and defined the snapshot-only prevalidated
traversal, protected nonmutating callback epoch and real-sink evidence above.
Re-review of corrected Proposed tree
`80830cb907f77dd87a299b186b973c1f8e9374c1` reported the finding resolved and no
substantive design issue remaining, with High confidence.
Targeted reproduction: None.

Acceptance records that design result, not implemented transport, reclaimed
storage or B07-F006 closure. Separate design merge still precedes code.

## References

- [Bounded snapshot transport](../architecture/vm-snapshot-lifetime.md)
- [Fixed MINIX/current study](../archive/research/minix-vm-snapshot-lifetime.md)
- [Existing VM handoff](0045-static-vm-bootstrap-and-handoff.md)
- [Shared VM movement](../architecture/vm-memory-transfers.md)
- [Correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
