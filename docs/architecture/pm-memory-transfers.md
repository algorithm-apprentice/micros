# Shared PM Memory Transfers

## Status and outcome

This is the Accepted PM04 contract under
[ADR-0144](../adr/0144-shared-pm-memory-transfers.md), following separately
merged design #289. The current implementation/evidence owners are below;
complete author validation and independent implementation review still
precede publication.

Own B08-F006 only: replace PM-owned byte movement with the existing COPY01
provider while preserving every caller's extent, authority and state
transition. Actual merged predecessors are COPY01 #191, BOOT03 #270,
VM05 #280 and PM01 #284. PM03 #288 is the preceding preferred outcome,
not an additional edge.

The [fixed study](../archive/research/minix-pm-memory-transfers.md) owns the
MINIX/current-source and call-site census. Existing
[PM lifecycle](../adr/0046-pm-process-lifecycle-and-spawn-metadata.md),
[coordinator](pm-spawn-coordinator.md),
[wait ordering](pm-wait-ordering.md) and
[kernel command](selected-kernel-pm-control.md) contracts remain authoritative.

## Exact movement boundaries

Keep these eight helper names, signatures, visibility and original callers:

| Owner | Helper | Delegation |
| --- | --- | --- |
| `kernel/pm/pm_control_core.c` | `micros_pm_control_copy_bytes` | Existing destination/source/size to `micros_runtime_memcpy` |
| Same | `micros_pm_control_clear_bytes` | Existing storage/size to zero-valued `micros_runtime_memset` |
| `kernel/pm/pm_control_syscall_core.c` | Private `copy_bytes` | Existing destination/source/size to `micros_runtime_memcpy` |
| `kernel/pm/pm_control_runtime.c` | Private `clear_bytes` | Existing storage/size to zero-valued `micros_runtime_memset` |
| `servers/pm/pm_core.c` | `pm_common_zero_bytes` / `pm_common_copy_bytes` | Existing storage/size to zero-valued `micros_runtime_memset` / `micros_runtime_memcpy` (consolidated from `pm_common.c` under ADR-0266 Phase S4b) |
| `servers/pm/pm_service_fixture.c` | `pm_service_clear_bytes` | Existing storage/size to zero-valued `micros_runtime_memset` |
| Same, `MICROS_PM_SERVICE_TEST` only | `pm_service_copy_bytes` | Existing destination/source/size to `micros_runtime_memcpy` |
| Same, `MICROS_PM_SERVICE_TEST` only | `pm_service_fill_bytes` | Existing storage, unsigned-byte value and size to `micros_runtime_memset`, preserving argument order |

Each helper becomes one provider call; discard the returned destination to
preserve its void interface. Do not replace one byte implementation with
another local word loop or retain an alternate size-specific implementation.

The ninth boundary is the inner copy loop in
`servers/pm/pm_coordinator.c` / `pm_coordinator_prepare_snapshot`.
Replace only that loop with one `micros_runtime_memcpy` of the original
`size`. Retain the existing `bytes != coordinator->request_bytes` branch,
prior decode/layout checks and following tail clear. No new production
wrapper or generic transfer dispatcher is needed.

Only these six production translation units need the existing private
memory header. All other callers keep their original expressions and order.
Wire codecs, zero/equality predicates, allocation/child/index scans,
scalar/structure assignments and `lib/spawn` parsing/layout are not changed.

## Input and authority contract

The memory provider is stateless mechanism, not validation or authority.
Keep its [existing contract](runtime-memory-primitives.md): accessible RAM,
exact requested range, arbitrary alignment, nonoverlapping nonzero copy
ranges, and zero-length no-access behavior including null private-helper
arguments. No rounded reads, MMIO, recovery, `memmove`, pointer-order policy
or new error result is added.

Kernel candidate/context sources and their publication targets are distinct
owned objects. Retained output destinations are already validated user RAM,
disjoint from the kernel result object. Movement still occurs in the same
protected operation; it cannot survive a context switch or acquire a new
permission by retaining a pointer.

The internal coordinator snapshot input has two supported shapes:
a stable range disjoint from its destination, or the exact resident
`request_bytes` base. Current trusted-init callers use the former; public
grant capture uses the latter. The exact-base branch does not invoke the
`restrict` provider. Partial overlap is outside this internal C contract,
not a new user-visible rejection or a supported overlapping-copy fallback.
The input remains valid through decode, layout and the copy.

Public applications still provide a bounded direct grant. Do not bypass
grant validation, forward it to another service, or borrow application
pointers as local snapshot authority.

## State and publication invariants

### Complete local objects

Preserve complete table, record, coordinator, message, plan, context,
thread, endpoint and phase-record clears, including padding and inactive
tails. Keep original sizes and successive clear operations; this is not a
redundant-store elimination or buffer-lifetime task.

Record release saves its generation before clearing and restores the
existing state/generation/sentinels afterward. Coordinator initialization
captures its binding input before clearing, including self-member aliases.
Token histories, allocation origins, endpoint indexes and wait ownership
retain their original lifecycle rules.

Native and target conditional table snapshots remain distinct storage.
Nonzero service test fills retain the exact supplied `uint8_t` value and
surrounding bytes; they are not silently replaced with zero fill.

### Request snapshots

Preserve this sequence:

1. Public spawn clears its complete resident page and performs the existing
   authorized grant copy. Expected grant failure clears that page again.
2. Snapshot preparation performs canonical decode and complete stack-layout
   planning before request publication. Preserve existing error/rejection
   outputs; malformed or too-big input leaves the request buffer untouched.
3. Disjoint trusted input copies exactly the accepted size. Exact-base input
   skips copying. Both clear exactly the remaining buffer capacity.
4. PID/token consumption and the directed collaborator transaction remain
   at their existing positions. Returning completion/rollback retains its
   complete request clear and parent-loss semantics.

A maximum-size encoded object may fail the separate initial-stack limit.
Do not enlarge that limit or move a copy before validation to obtain a
4-KiB movement witness.

### Kernel plans and teardown

Keep independently callable checked preflights and all PM03 scalar,
selected-resource, post-decrement count and complete-child-certificate
checks. Plan publication, prepared sealing, context installation, complete
slot-derived stack clear, `fence.i` and final output keep their order.

The 32-byte output still uses at most two prevalidated chunks. Delegate
each chunk with its unchanged physical address, source offset and length.
No retranslation, merging, size rounding or new check follows the first
committed store. A second-chunk preflight fault still preserves the whole
output and all authoritative state.

Exit retains stop, VFS cleanup, prepared grant cancellation, IPC close,
grant commit, execution detach, VM release, process release and zombie/wait
publication. Empty/idle runtime resets retain their complete state clear;
invalid/busy resets retain their original error and unchanged state.

## Work and storage

COPY01 alone owns eight-byte compatible-residue copying, four-byte fill,
the twelve-byte fill threshold, byte prefix/tail and differing-residue
fallback. Its compiler builtins, ABI and production flags remain unchanged.

For each actual requested span of `n` bytes, independently derive the
number `q` of complete admitted words and require:

```text
bytes = n
units = q + n - word_width*q
```

Zero length has zero units/bytes. Exact-base snapshot input has no copy
units/bytes, but retains its required tail fill. Counts for multiple output
chunks are the sum of their actual geometries, not the geometry of a
coalesced 32-byte range.

Aligned 64-byte spans require eight copy or sixteen clear units.
Page spans require 512 or 1,024. The current 12,976-byte table requires
1,622 aligned copy or 3,244 clear units; a 264-byte context copy requires 33.
The original byte loops must fail these bounds without failing semantics.
No elapsed-time threshold or candidate-derived expected count is used.

Average, worst and amortized work remain linear in requested bytes, with
constant auxiliary storage and no retained state. Add no production
backing buffer, cache, plan, VLA, heap, writable global or new provider.
Keep the 12,976-byte PM table, 216-byte PM-control state, existing service
contexts and request page. Preserve every image/stack/deadline bound,
including PM's 32 resident pages and one 4-KiB user stack.

## Evidence ownership

### Existing native pair

Extend `selected-pm`, not a new executable family or full model.
Preserve all 51 pre-PM04 cases, exact ordinary/observed semantic agreement,
PM01/PM02/PM03 selector/audit bounds and byte-preserving rejection checks.

Add actual copy/clear units and bytes at every executing old byte assignment,
including the snapshot's guarded loop. Loop-comparison counts alone are
not movement evidence. In Green, only the actual provider's existing
RUNTIME annotations count delegated movement; wrappers do not double-count.
Keep old PM/KERNEL_PM movement and new RUNTIME movement in the independent
oracle so migration cannot produce a vacuous zero.

Move `lib/runtime/memory.c` from uninstrumented support to the measured
source set and add RUNTIME to the exact owner mask. Do not inject another
copy of its existing annotations. Keep the ordinary product and remaining
support archive observer-free.

Use the existing current-source pure-helper/facade pattern for
`pm_control_runtime.c`'s private clear and the three service-fixture movers.
Only their exact current functions enter those two explicit native subsets;
no target singleton or successful authority stub is synthesized.
Together with the existing sources and provider this is 37 C inputs and
the existing observed inline header. Full-source/compiled-subset identity,
generated bytes, include closure and closing checks remain required.

Focused new evidence must cover:

| Case | Required independent observation |
| --- | --- |
| Every one of the eight helper boundaries | Zero-length no access and aligned 64-byte semantic/unit agreement; nonzero fill preserves its value |
| Actual table, page and context extents | Exact bytes/canaries and the independent wide counts; complete lifecycle clearing remains exercised |
| Representative matching unaligned copy, differing residues, short fill and tail | Exact COPY01 geometry, with existing exhaustive provider tests retained rather than repeated for every helper |
| Disjoint validated snapshot | Exact copied prefix, cleared tail, layout/rejection semantics and preserved non-request coordinator state |
| Exact resident-base snapshot | Zero copy work, exact tail clear and no self-alias call to the provider |
| Malformed and stack-too-big snapshot | No snapshot movement or token/PID consumption; existing rejection outputs remain |
| Retained two-chunk output | Exact chunk bytes and summed movement, no retranslation; retain whole-output preflight-failure preservation |

Keep all original PM/coordinator/composed models, seeds, draws and transition
counts. Their successful lifecycle behavior does not replace the movement
oracles.

`pm_coordinator_test` gains exactly one prefixed provider; `pm_test` and
`elf_spawn_model_test` already have it. MEM03's shared PM core consumes the
same provider under its existing aggregate-only observation policy;
its four disjoint component channels remain unchanged. Retain all 99
MEM03 cases and the other current native families.

### Same-guest target evidence

Retain both original `test-qemu-pm-service` and `test-qemu-elf-spawn` guests,
scenarios, markers, resource baselines, instruction synchronization and
deadlines. Extend their existing PM artifact owner after ordinary guest
acceptance; do not add a second guest or another telemetry ABI.

Use existing compiler/source/object/link proof engines to verify one linked
provider per image and its real non-stack eight-/four-byte transfers.
The kernel image covers all four kernel helpers; the PM service covers
common clear, snapshot movement and service clear. The component's PM
image additionally covers the two conditional copy/fill helpers; the
ordinary ELF-spawn image must not gain those test-only helpers.

Each simple helper must have its unique reachable call with the original
arguments, including the nonzero fill value. Snapshot preparation instead
has one reachable copy-provider edge in its original non-self branch;
retain its other decode/layout/tail-clear calls. Qualify that exact source
site and argument/extent expression without inventing a general C verifier
or adding a production wrapper solely for the checker.

Keep actual source/header/recipe, compiler/dependency, object/map/image and
closing-input identities. Shared provider observation stays disabled in
both target images, independent of existing VM command collection.
PM03's complete ordinary-call closure, selected certificate and finite
fatal qualifications remain; work-only fatal cuts do not shorten stack
closure.

Before runtime edits, each original successful guest's actual old mover
objects must reject the delegated-word requirement. A source/hash mismatch,
missing API, compiler failure, generic panic or timeout is not that Red.
Native execution separately proves the old and new primitive quantities.

## Sequential acceptance

After the separate design merge, establish real native and same-guest
artifact Red, delegate the nine boundaries with directly dependent
provider/source upkeep, and obtain focused Green. Then run one sufficient
current PR plan and obtain fresh independent implementation review before
the first permanent implementation commit.

Complete native discovery, original models, all 44 static configurations,
113 ELFs and ten observed scopes remain required; B13 stays explicitly
blocked until production node Q and STACK13. Current metadata, recipe and
primitive maintenance belongs here under ADR-0123, not another prerequisite
PR or duplicate recertification run.

No new memory algorithm, public ABI, overlap mechanism, PM policy,
validation cache, cross-service plan, snapshot reclamation, recovery,
concurrency, hosted-CI acceptance, node-Q or complete-POSIX claim is included.

## Current implementation and evidence

All nine named movement boundaries now delegate to the unchanged COPY01
provider. The eight helpers preserve their interfaces, including the
conditional nonzero fill; the coordinator keeps its original non-self
branch, decode/layout order and exact tail clear. All other caller
expressions, complete clears, aliases, state and publication rules remain.

| Evidence | Current owner |
| --- | --- |
| Shared PM native work | Existing `selected-pm` pair: 37 C inputs, two explicit pure-helper subsets, one observed inline header and 84 captures, retaining all 51 earlier cases |
| Exact movement and access | Thirty-three added captures cover every helper's zero/word path, table/page/context extents, residues/short/tails, valid/self/malformed/too-big snapshots and retained output chunks |
| Observation integrity | Independent totals include every collector owner and separately require exact RUNTIME ownership; delegated helpers reject injected wrapper observations |
| Native consumer composition | `pm_coordinator_test` links one prefixed provider; existing PM and composed-model products retain theirs; MEM03 keeps all 99 cases and aggregate-only provider observation |
| Real target behavior | The original PM-component and ELF-spawn guests retain lifecycle, contents, rollback, exit/wait, fences and resource witnesses |
| Actual linked movement | `pm_target_evidence.py` checks four kernel boundaries, the PM component's five service boundaries and ordinary ELF-spawn's three service boundaries, including unique wide providers and conditional-helper absence |

Old native execution agreed semantically in all 84 captures but used byte
units for aligned work. Both original guests also passed their scenarios
before the old linked kernel/PM movers failed the delegated-word check.
Current execution reaches the expected 33 context-copy units, 3,244 table-
clear units, 1,622 table-copy units and four retained-output copy units.
The resident-base snapshot retains zero copy units and its exact tail fill.

The implementation adds no production source file or backing state.
Current source/primitive/recipe maintenance accompanies the same change;
no historical reconstruction or separate metadata/recertification task
is involved. The implementation PR owns exact commands, trees, artifacts
and independent review.
