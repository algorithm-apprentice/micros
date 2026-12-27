# Page-Bounded VM Snapshot Transport

## Status and outcome

This is the Accepted VM06 contract under
[ADR-0140](../adr/0140-page-bounded-vm-snapshot-transport.md).
BOOT02 #268, VM03 #276 and VM05 #280 satisfy its actual predecessors.
The [fixed study](../archive/research/minix-vm-snapshot-lifetime.md) owns provenance,
current lifetime and the alternatives.
Design #281 is merged. The implementation and its current evidence owners
are recorded below; the implementation PR owns exact execution and review
records.

Close B07-F006 only: remove the complete permanent kernel transport copy
while preserving construction, full readback and exact VM-ready authority.
The VM's existing 364,704-byte object remains its sole imported database.
Ordinary post-handoff authority remains with the current kernel
allocator/ledger/PTE and handoff state, not serialized boot bytes.

## Ownership and interfaces

`kernel/vm/vm_snapshot.c` remains the production snapshot orchestrator.
Its permanent aligned `snapshot` object is removed. The snapshot family
owns a bounded metadata preflight, page emission, complete comparison and
compact result; it does not acquire allocator or mapping policy.

The production preparation caller supplies the exact checked VM image
descriptor as well as the manifest/bindings. The snapshot owner independently
matches the unique VM role, image ID, process generation, endpoint and root,
and uses that image's fixed boot-object VA/size. Neither a message payload nor
a numeric address alone authorizes access.

The private snapshot result retains only the existing summary and selected
binding index, with a zero reserved tail. It has no `info` pointer or
address of an automatic object. Related private C call sites change together;
no shared VM wire structure, syscall or service message changes.

`bootstrap_runtime_context.prepared_vm_snapshot` is no longer needed and is
removed. Its assignment/reset/rollback clearing is removed with it.
`micros_vm_handoff_runtime_prepare` accepts the compact result at the same
publication boundary. The existing handoff state already retains the
authoritative process/thread/endpoint/root, checked image, boot VA/size and
summary; no second persistent descriptor or ready Boolean is added.

`micros_bootstrap_runtime_validate_vm_prepared` keeps its PREPARED phase gate,
real participant checks and exact summary comparison. Its complete transport
check regenerates and compares the destination rather than borrowing the
removed kernel object.

## Protected source and destination

### Production write admission

Preparation runs in the existing SIE-clear, one-hart, prepublication epoch.
The VM image/root/context is prepared but held; no VM code can run while its
object is being initialized. Preserve the original manifest/profile/image
validation and reverse-cleanup ownership.

Before the first destination store:

1. bound every manifest/binding/range/frame/mapping count and every arithmetic
   operation;
2. find exactly one manifest-bound VM identity and match the checked image;
3. perform the existing complete wired-handoff preparation and real root/
   allocator/ledger authority checks;
4. validate the complete exact boot-object destination as VM-owned readable
   and writable RAM under the bound root, excluding device, foreign,
   transferable and aliased storage; and
5. collect the bounded header/address-space metadata and validate the complete
   frame-class/count relation needed to emit the canonical image.

The existing complete kernel mapping inventory establishes actual leaves and
owners in the preflight/counting pass. It is not replaced by a callback that
simply declares successful authority.
Destination preflight retains no capacity-sized physical span array.
The unchanged protected epoch and checked per-chunk access preserve lifetime.

### Compact operation-local plan

The metadata plan contains the existing header values, at most seven
address-space descriptors and only the scalar identity/cursor/reference data
needed during this call. Metadata and stream state together are at most
512 bytes, excluding the one page buffer. It may borrow actual kernel
allocator/ledger/binding objects only until the synchronous call returns.

The first complete inventory pass obtains each address space's exact root,
mapping count and cumulative mapping offset. It returns and releases its
validation scratch before emission begins. Emission revisits each selected
root once through the snapshot-specific boundary below, in existing binding
order and increasing mapping order, checking the original counts.

There is no inventory restart for each output block and no retained
4,096-entry mapping array or 262,144-entry frame array.
The plan is descriptive data under a protected lifetime, not authority that
can survive an epoch or replace current ready-time preflight.

### Snapshot-only memory traversal

The ordinary `micros_user_address_space_inventory` cannot be the emitting
iterator: it holds `SCRATCH_FULL` across visitor callbacks, and both checked
bootstrap sinks invoke `micros_user_address_space_translate`, which requires
idle scratch. A multi-block mapping inventory would otherwise fail at its
first in-visitor flush.

Add one narrow, memory-owned snapshot traversal entry around the existing
read-only mapping walk. It consumes the complete preflight established above
within the same uninterrupted SIE-clear epoch, not a caller-supplied
validation Boolean. The existing address-space descriptors already retain
the needed process generation, root and mapping count; no new per-page plan
or persistent proof object is added.

Before any callback, the memory owner re-resolves the actual process/root
binding, checks the expected identity/count bounds and requires idle scratch.
Interrupts must already be disabled on entry; starting a fresh protected
epoch cannot redeem an old preflight.
It neither acquires validation scratch for its traversal nor calls the
ordinary full inventory from inside emission. It preserves ordered PTE
decoding, device/scratch exclusions, count overflow/error handling, and the
success-only output rules of the existing walk.

Only the qualified snapshot emission/comparison visitors may use this
prevalidated boundary. Their complete callback graph may translate the
already admitted destination and change only its payload bytes, or compare
those bytes. It may not change PTEs, typed ownership, allocation, process/root
bindings or serialized kernel facts; reenter inventory/snapshot construction;
retain a block/view; or restore interrupts. Actual owner checks ensure the
destination cannot alias page tables or kernel source metadata.

The caller keeps the whole source-preflight/traversal sequence in one
protected epoch. Ordinary inventory retains its original scratch lease and
`BUSY` behavior; ordinary translation and every mutation guard retain their
current semantics. Do not make `SCRATCH_FULL` globally equivalent to idle,
introduce a generic unchecked-inventory switch, buffer all mappings to delay
flushes, or restart the full walk per output page.

Callback failure stops traversal and preserves unpublished count/root
outputs. Success requires the observed root/count to agree with the captured
preflight. Neither success nor failure leaves a scratch lease or new
traversal authority behind. Real source/callback and machine qualifications
must establish this lifetime/effect composition, not only a mock sink.

## Exact canonical emission

The stream is the existing wire image, in its existing order:

```text
header
memory ranges, including zero unused entries
reserved ranges, including zero unused entries
managed ranges, including zero unused entries
address spaces, including zero unused entries
ordered mappings, including zero unused entries
active frame-state bytes, then the complete zero inactive tail
```

Use existing ABI `sizeof`/`offsetof` and checked extents. Preserve every
reserved byte, count, role, permission, generation, frame classification and
zero tail. A record may cross a block boundary; no record is rounded up,
reordered or omitted to make emission easier.

Reuse the existing header, authoritative frame-class and canonical FNV
derivation. Pure helpers may be shared with the current contiguous
constructor/validator through declarations-only private contracts.
Do not duplicate a full independent production serializer or change the
public contiguous VM validator's meaning.

One private function owns a 4,096-byte automatic buffer and a monotonically
advancing absolute byte offset. It accumulates exact spans and flushes at
most one page at a time. The boot VA is already page aligned.
The final block has exactly the remaining object bytes: the unrelated
suffix of its mapped page is untouched.

The sink is a narrow synchronous boundary for this one fixed-format image.
Production has only writing and comparison sinks, both backed by the existing
checked bootstrap user-range mechanisms and shared movement primitives.
Mapping emission invokes them only through the scratch-free snapshot walk,
after complete memory preflight has returned.
Native evidence may collect into test-owned storage. A sink neither retains
the borrowed block nor modifies it, acquires authority, retries, selects an
arbitrary format or publishes a partial result.
Every actual indirect target remains qualified by the existing stack tools.

### Write and digest publication

The write pass emits the header with its digest field zero and processes
exactly the canonical byte sequence with the existing FNV rules. Movement
uses COPY01/VM05 primitives; FNV is not relabelled as copy work.

Only after all 364,704 bytes have been emitted successfully is the computed
digest written at the existing eight-byte header field. This one bounded
backpatch is the only non-monotonic output operation. It adds no general seek
or write API and touches no neighboring byte.

No compact result, handoff PREPARED state or successful return is published
before complete final readback.

### Complete final readback

After the final digest write, invoke a separate complete comparison pass.
It regenerates the expected bytes from the same protected kernel facts,
now with the computed digest in the header, and compares the complete actual
VM object through its real mappings.

Checking only each block immediately after its write is insufficient.
The final comparison must cover the state after all writes and detect a
corrupted earlier block, final block, digest or unused byte.
It also recomputes the canonical digest with the digest field logically zero
and requires exact agreement with the planned result.

The write helper's buffer lifetime ends before this comparison helper starts.
Only one page buffer may be live. Both helpers return before compact result
publication or any caller cleanup/fatal path.

## VM-ready validation and retirement

At the existing `VM_READY` boundary:

1. retain exact VM/BOOT participant, phase and privilege validation;
2. derive a fresh bounded plan from authoritative current kernel
   allocator/ledger/PTE/binding state;
3. require the exact destination identity and every summary/count relation
   to match the existing retained kernel handoff state;
4. regenerate and compare every destination byte, including all inactive
   entries, reserved fields and the digest; and
5. require the independently regenerated digest to match the retained kernel
   digest before the unchanged complete wired handoff and VM phase commit.

VM bytes supply no counts, pointer authority or physical ownership to the
producer. Complete byte comparison is against canonical kernel facts, not a
second read of the same untrusted source and not merely its claimed hash.

The existing API sequence does not mutate serialized kernel facts between
preparation and ready: held-image construction precedes launch; ordinary
launcher release changes only its existing endpoint/profile/thread state.
Unexpected kernel allocation/mapping changes must fail the retained
summary/digest or full byte comparison, as the current stale-snapshot
component requires. Restoring those facts may restore the valid pre-handoff
comparison; no validation cache remembers an earlier failure or success.

After handoff, both snapshot preparation and prepared revalidation reject
before destination I/O or emission. The same applies after launcher sealing,
on a stale generation, and on reset/reprepare attempts in the completed
lifetime. Ordinary VM/PM operations and complete post-handoff diagnostics
must not re-create a transport copy or enter the producer.

Only the existing compact handoff summary/identity remains. The page buffer,
metadata plan, borrowed pointers and sink state have returned and cannot be
accessed by later code. No recovery or VM restart is introduced.

## Failure boundaries

Argument/source/destination failures found by complete preflight precede
destination writes and leave the compact output unchanged.
The original wired-target preparation retains its existing atomicity and
parent rollback contract.

A failing write or readback sink stops immediately. A written prefix may
exist, as with the original checked whole-range copy, but the held VM image
is not published and the existing parent preparation rollback releases all
acquired resources in reverse order. Do not claim byte-preserving failure
for an already transferred private prefix.

Result publication is success-only. Ready-time validation is read-only and
keeps original fatal diagnostic ownership/ordering for mismatched accepted
state. No fallible transport work occurs after wired handoff begins.
Emitters return errors rather than invoking a fatal reporter with a page
buffer still live.

## Work, storage and evidence

Let `n` be the fixed wire length, `m` active managed frames, `l` active mapping
entries, `s` active static address spaces, and `p` the actual root/PTE inventory
work. The bounded plan is `O(s)`; emission/comparison is `O(n + m + l + p)`,
with the existing source-preflight costs separately retained. There is a
fixed number of whole passes, not a page count multiplying a whole inventory.
No repeated complete-prefix validation is introduced.

One page plus at most 512 bytes of metadata/stream state is live during a
pass. No complete-object/kernel BSS replacement, permanent page buffer, heap,
VLA, mapping vector or frame vector is allowed. The buffer has a real private
function lifetime, not merely a lexical block inside a larger preflight frame.

Current VM05 observed kernel bounds are 7,520/16,384 bytes for boot and
11,264/16,384 for supervisor/trap dispatch. Those observations identify room
for the bounded implementation but do not certify its future stack.
Actual ordinary/metadata/observed compiler, linked and hardware evidence
must retain every existing budget. VM's own 3,744/4,096-byte bound is not
spent on this kernel workspace.

The linked snapshot owner must have no 364,704-byte object or equivalent
relocated/static/heap copy. Report actual kernel BSS/linker-end/frame effects;
do not promise exactly ninety more free frames while ignoring text and
alignment changes.

Implementation evidence must include:

- actual old linked/compiled storage Red with successful original semantics,
  not a missing new API or a build failure;
- native canonical-byte agreement with independently retained fixtures,
  all-zero tails, digest handling, short/final blocks and record boundaries;
- late write, digest-patch and complete-readback failures with unchanged
  compact output and original parent rollback;
- a real multi-block mapping inventory that flushes through both production
  sinks while its visitor is active, with successful actual translation and
  idle validation scratch; retain the ordinary inventory visitor's `BUSY`
  control and reject stale/forged snapshot traversal bindings;
- absence of workspace/pointer escape and post-handoff emission;
- current VM/handoff/model cases, source/primitive/callback qualifications,
  valid minimum/maximal geometry and the original stale-snapshot controls;
- real VM-handoff/address-space-handoff/ELF-spawn contents, readiness,
  rollback, restart rejection and original early/sealed VM fatal scenarios;
  and
- all 44 static configurations, 113 ELFs and ten observed scopes, preserving
  current image/stack/deadline limits and B13's blocked status.

The synthetic address-space-handoff fixture must provide a real owned
destination and keep its original cases. A test-owned capture buffer may
support independent inspection, but is not production storage and cannot
replace real destination/owner/PTE authority with success stubs.

After separate design merge, implement in three local test-first slices:
storage/byte Red; bounded producer and prepared/ready integration; then full
current evidence and fresh independent review before the first permanent
implementation commit. ADR-0123 keeps current metadata with this outcome
and forbids a second historical replay or duplicate recertification gate.

The separate design phase contained documentation only. Allocator/KPT indexing,
linker reservation semantics, SUM/satp, scratch mappings, VM04 policy,
VM05 primitives, LIFE01/LIFE02, recovery, paging, concurrency, hosted CI
and node-Q/POSIX completion remain outside this outcome.
The snapshot-only prevalidated traversal is a consumed memory dependency,
not a new mapping policy, ordinary-inventory change or separate task.

## Current implementation and evidence

`vm_snapshot_validation.c` captures the bounded plan from real kernel
authority and owns complete destination preflight/comparison.
`vm_snapshot_emit.c` owns the automatic stream lifetime and the fixed
write/backpatch/readback sequence. `vm_snapshot_transport.c` frames the
existing canonical bytes using the shared header, frame-class and FNV
helpers. The orchestrator publishes only the compact result.

The ordinary inventory still holds FULL scratch. The memory-owned
`micros_user_address_space_snapshot_visit_prevalidated` instead consumes
the earlier full preflight in the same SIE-clear epoch, rebinding the actual
generation/root/count and requiring idle scratch. Its source, constructor,
provider and machine qualifications remain closed. The snapshot callback
family qualifies the current phase/effect boundary without reconstructing
historical source.

The existing `vm-bootstrap` suite covers small, 257-mapping, maximal
frame/mapping and minimum geometry, X-only VM/service mappings, complete byte/digest agreement,
zero-digest writing, exact eight-byte backpatch, final-page canaries,
write/patch/readback failures and post-write corruption.
Its mapping backend supplies retained native fixture records; it does not
claim target memory authority. The existing selected-address-space suite
separately exercises real native memory ownership, ordinary visitor BUSY
and the prevalidated traversal's binding/phase guards.

The address-space-handoff component provides 257 additional real owned
mappings, forcing in-visitor flushes through both production sinks.
It preserves the original handoff cases and adds complete-destination
preflight, compact-output preservation, foreign endpoint rejection,
final-page suffix and complete corruption/restoration controls.
Its failed preparation's staged targets are reset through existing checked
APIs only to isolate the next component case; production still unwinds the
hidden preparation rather than retrying.

The unchanged ELF-spawn guest owns the actual compiled/linked
snapshot-family writable-storage check. The old 364,704-byte backing fails;
the current family has none. Exact whole-image BSS, linker-end, managed-frame
and complete stack results belong in the implementation PR, not an assumed
ninety-frame saving. Existing VM/handoff/fatal/model scenarios and every
44-configuration, 113-ELF and ten-observed-scope gate remain required.
