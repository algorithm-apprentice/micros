# Selected Kernel PM-Control Validation

## Status, outcome and dependencies

This is the PM03 contract under
[Accepted ADR-0143](../adr/0143-selected-kernel-pm-control-validation.md).
Implementation follows separately merged design #287.
The [fixed study](../archive/research/minix-selected-kernel-pm-control.md)
owns reference evidence and the old call ledger.

Own B08-F005 only: prepare one exact operation-13 command without repeating
whole-system admission. Keep the eight commands, their authority and
publication order, complete diagnostics, PM01 allocation and PM02 wait
behavior. PM04 movement and LIFE01 cross-service plans remain separate.

Actual predecessors are PM01, MEM04, OBJ01, IPC01, GRANT01, BOOT02, VM01,
GRANT02 and VM02. The final two are explicit refinements for already merged
incident-root and four-table-certificate providers, not new prerequisite
PRs. PM02 is preceding preferred work, not a new dependency edge.

## Authority and protected lifetime

The captured syscall context, never a request pointer or token alone, names
the caller. Preserve the existing argument/decode and authority classifiers:

1. Null trusted hart/frame/context/arguments or impossible captured identity
   is fatal.
2. Malformed command/register shape returns `ARGUMENT` without acquiring a
   lifecycle resource or writing output.
3. Exact non-PM identity or role/profile/binding disagreement retains the
   existing `UNAUTHORIZED` classification.
4. Acquire actual PM/bootstrap/endpoint/object/VM/ownership/grant owners and
   admit bounded metadata through their existing owning predicates.
5. Known non-ready bootstrap/handoff phases return `STATE`. Unknown phases,
   missing authoritative owners and malformed consumed metadata are fatal.
   Detailed sealed-service and ready-transaction checks are not run under
   a deliberately wrong phase and then misreported as corruption.
6. On the ready path, admit BOOT02's exact sealed PM service and PM's selected
   VM/ownership relation before dispatching the command.

The PM scalar state, object counts/policies, endpoint/grant readiness,
ownership geometry/phase and VM active header/record bounds remain checked.
Do not duplicate their magic constants or clone a validator. Raw authority
classification still precedes these checks; an unrelated corrupt record
must not change an already determined unauthorized result.

The ready PM relation includes the exact live process/thread/root/endpoint,
manifest/runtime backlinks, immutable operation bit and PM role, prepared
context where present, and the existing empty/loading/frozen/prepared/
activated-pending/stopped/detached PM/VM relations. Numeric root or token
agreement alone is insufficient. The VM peer-admission API retains its
existing caller and semantics; share read-only relations, not authority.

One SIE-clear non-mutating epoch covers selection, retained output planning,
command preflight and its non-failing publication. Nested save/restore
returns to that same disabled state. No plan survives user return, SIE
enable, a context switch or another owner mutation. The existing per-call
runtime view is borrowed automatic data, not a cache or reusable permission.

## Selected storage and index rules

### Object admission

Keep complete `micros_pm_control_state_validate` on the fixed 216-byte state
as scalar admission: magic, fixed PM identity, token history, phase shapes,
zero inactive subrecords and the cyclic origin are all relevant.
It does not iterate a population.

Use the object/scheduler owner's bounded metadata checks before counts,
policy or slots are consumed. Resolve every live process/thread/hart by
its complete typed handle. Check directly consumed reciprocal sole-thread
ownership, context, scheduler policy, current relation and IPC state.
One live child thread is a checked policy, not equality of process/thread
slot numbers.

Reservation and thread selection inspect only their declared search prefix.
Validate the eligibility state and generation of each inspected slot.
A selected free slot must have canonical empty owned fields. Quarantined
storage has its terminal generation and clear resources. Do not turn a
malformed free/exhausted slot into a skipped candidate or capacity result.
Unconsumed fields of an unavailable live slot remain diagnostic scope.
Check selected count consistency and every increment/decrement bound before
mutation; exact unrelated aggregate equality remains full-diagnostic work.

### Cross-owner empty slots

After the relevant portable preflight selects an identity, but before any
authoritative commit, its runtime composition checks:

| Owner | Required selected absence |
| --- | --- |
| Endpoint | The exact slot is `FREE`, with the original canonical empty row. |
| Kernel VM | The exact process-slot mapping record is entirely inactive/zero where the command requires no mapping. |
| Frame ownership | The existing process-slot index has `head == 0` and `count == 0`, across generations. |
| Grants | The existing participant root has endpoint `MICROS_ENDPOINT_NONE` and head `MICROS_GRANT_NONE`. |

This absence is mandatory for new process reservation, empty reservation
abort and final exited-process release. Preparation separately requires
endpoint/grant absence while preserving its nonempty exact frozen mapping
and owner set. The PM owner may inspect these public state rows after their
owner's metadata admission; do not add another index or absence cache.

Nonempty, malformed or generation-conflicting consumed roots are invariant
failures, not permission to choose another slot or clear someone else's
resources. The selected tuple is not published if this check fails.
Indexed absence does not certify an orphan omitted from the index; full
owner/endpoint/grant diagnostics retain that independent rejection.

### Retained output

Preserve the existing 32-byte, 8-byte-aligned objects and at-most-two physical
chunks. Use exact PM wired translation, excluding MMIO and transferable
scratch. Complete translation precedes all authoritative stores. A second
chunk fault preserves the first chunk, every state object and token history.
Commit writes only the retained chunks and never translates again.

## Per-command contract

The common ready admission above is followed by this command-specific order.
An existing checked portable preflight remains independently callable; it
must not silently assume its caller previously ran a global validator.
Composition may fill private automatic candidates before a later check;
it does not publish a combined plan or caller output on rejection. Each
checked API still preserves its own caller-visible output on failure.

| Command | Selected preparation and failure boundary | Existing non-failing publication |
| --- | --- | --- |
| `RESERVE` | Preserve VM-load/reservation phase before output, then cyclic process and token capacity. Validate the selected free process/count and all empty-slot roots. | Create one empty generation, advance only the kernel origin and transaction, bind reservation, then write the retained output. |
| `ABORT_RESERVED` | Preserve VM-load phase before exact reservation token. Require the exact live empty process/count, no prepared/exit state and all empty-slot roots; compute free/quarantined disposition. | Release the process and clear active reservation without rewinding either allocator or token history. |
| `PREPARE_EXECUTION` | Output first; exact reservation/load/mapping tuple, selected frozen record/process, exact application profile, empty endpoint/grant root, first eligible free thread and count capacity. Then the target mapping/context/stack preflight below. | Clear the slot-derived stack, commit held thread/reserved endpoint/profile/context and prepared VM/PM state, execute `fence.i`, then write output. |
| `ABORT_PREPARED` | All four tokens, exact prepared process/sole thread/hart/context/reserved endpoint/frozen load, local unlinked shape and assigned-hart non-current relation, valid count decrement and thread disposition. | Clear only held execution/endpoint state, retain the frozen root/owners and reservation, consume prepared state. |
| `ACTIVATE` | Same prepared authority, then the actual destination queue and hart/current write footprint. | Existing endpoint activation, activated-pending VM marker, priority-9 tail insertion and reservation/prepared consumption. |
| `EXIT_BEGIN` | Output first; exact active application, idle load and empty PM lifecycle singleton, direct sole thread, returned one-shot PM reply relation, source-only endpoint preflight and exit-token capacity. | Source-only endpoint, permanent inactive flag, bound stopped-exit state, then output. |
| `EXIT_DETACH` | Exact stopped-exit token/endpoint/VM relation and selected thread/count/disposition; prepare the real grant plan; checked IPC close preflights all its own references before its first store. | IPC close, exact grant-plan commit, thread/context/scheduler detach, VM detached marker and PM detached phase. |
| `RELEASE_EXITED_PROCESS` | Exact detached token, rootless/threadless/endpointless process, cleared VM record, retired matching thread generation, all empty-slot roots and valid process count/disposition. | Release the empty process, retain consumed generation/origin/history and clear exit state. |

Keep exact reserved versus source-only versus active endpoint distinctions.
Prepared abort cannot follow activation. A busy VM load, including
activated-pending-commit, cannot be bypassed to reserve another process.
Token exhaustion retains the current invariant classification; stale or
duplicate user tokens retain their existing `STATE` result and cannot
become idempotent success.

For `EXIT_BEGIN`, the selected thread remains reply-blocked on exact PM,
with `RETURNED` reply phase, no staged request receiver, no queue/message
residue, a valid aligned receive buffer and the exact fixed application
policy. Check these facts explicitly when the full object audit disappears.
The existing source-only preflight still owns its actual lifetime checks.

`EXIT_DETACH` does not trust a VFS token. Successful VFS cleanup is the
existing PM caller's responsibility. Preserve the grant plan's exact
registry/set/generation/topology checks and one-use consumption after IPC
close, with no intervening grant mutation. Do not add a recoverable check
after that destructive boundary or ignore a newly fallible VM transition.
The existing prevalidated VM marker must remain guaranteed by the preceding
selected tuple/record proof.

## Complete selected mapping and execution preparation

Carry a `const` pointer to the already admitted authoritative VM record
through `micros_user_execution_preflight_post_handoff` and its private
context-preparation helper. The operation adapter derives it only from the
checked `prepare.process` slot. It is data borrowed in the protected epoch,
not a user pointer, new token or success flag.

Add one narrow kernel-private read-only memory entry for PM execution
mapping validation. Its public-query orchestration belongs in the existing
address-space mapping owner; reusable table checks remain in the existing
validation owner. Use the existing VM table-plan builder and certificate,
not another PTE decoder, uniqueness algorithm or owner walk.

The entry must establish:

- bounded active mapping shape, exact process generation and `FROZEN`
  record, nonzero load/mapping identities and PC/SP agreement;
- the selected live process is still threadless/endpointless, with its exact
  attached root, and that child root is inactive;
- the record's root is its planned root table;
- exact four-table geometry, every planned user leaf/permission and absence
  of unplanned leaves, including non-PC/SP leaves;
- exact allocated process-generation table and `VM_WIRED` owners, no device
  or transferable leaf, and exact indexed owner-set equality; and
- canonical shared kernel entries through the actual memory owner.

The captured PM root is current. Do not reuse the VM teardown wrapper's
active-root-equals-VM condition or construct/discard a teardown action.
The memory entry uses selected scratch, touches/clears only its published
selection, releases it on every error/success and returns no retained
mutation lease. It writes no PTE, owner, process, mapping or hardware root.

The execution helper then retains its actual selected PC/SP access checks,
canonical zero general registers and live-status derivation. Target binding
checks exact free thread/next generation, actual boot hart 0 and the fixed
slot-derived 16-KiB stack range before any stack clearing. Existing pool
geometry supplies disjoint legitimate target slots; unrelated corrupt
stacks remain full-diagnostic scope. Generic bootstrap context preparation,
arbitrary portable context attachment and complete object/root diagnostics
retain their current interfaces and behavior.

Only the PM-only kernel C signatures gain the borrowed record input.
No service/raw syscall ABI, output layout, initial context layout, token
representation or user-selectable execution field changes.

## Scheduler publication

A prepared thread already has a scheduler assignment. Do not invoke
`micros_thread_scheduler_admit_preflight`, which correctly rejects that
shape, or reimplement its checks in PM.

Use existing selected registry/thread/hart checks. Expose the scheduler's
existing queue-end preflight through `scheduler_core_internal.h` rather
than duplicating its private declaration or predicates. Activation consumes
the actual priority-9 head/tail and immediate successor checked by that
helper, including generation, assigned hart, priority, runnable state and
tail termination. The selected child must remain held, unlinked and
non-current until commit.

Keep the existing manual activation store order and its fixed no-preemption
policy. No full ready-queue population audit or new scheduler plan is
required. Shared prepared-shape checks do not force prepared abort to
inspect an unrelated destination queue. Every rejected queue/hart/child
preflight preserves endpoints, PM/VM state, queues, flags and outputs.

## Diagnostics and error precedence

Keep complete PM-control/system and component validators at explicit
diagnostic/cold boundaries, including current native and target snapshot
callers. Complete object count/ownership/stack/queue, endpoint/profile/IPC,
grant membership, VM mapping and frame-owner checks retain their original
corruption coverage.

The intentional scope change is that an ordinary command checks its consumed
metadata, relations and planned writes, not unrelated state. This includes
an earlier `ARGUMENT`, `UNAUTHORIZED`, non-ready `STATE` or output fault that
terminates before a later candidate is selected. Preserve the original
corrupt input in diagnostic tests and add the explicit selected result;
do not simply delete a negative assertion.

Malformed consumed handles, bounds, index roots, stored tokens, mappings or
queue links fail before indexing or mutation. Missing public identities
retain the original stale/state classification where applicable; corrupt
stored authority is not reclassified as user absence. No fallback scan,
repair, silent retry or partial success is introduced.

## Work and storage

Separate metadata and real affected work from whole-system auditing:

| Path | Required work domain |
| --- | --- |
| Common admission | Fixed selected static-role/PM/object/endpoint/profile relations, VM active relation and selected slot owners; inherited active geometry, but no all-process, all-thread, all-grant or managed-frame audit. |
| Reserve | One cyclic process prefix, at most 64 slots, plus constant selected resource roots and original output translation. |
| Prepare | One first-free thread prefix, at most 128 slots, selected frozen record/owners, one complete four-table certificate and fixed stack clear. |
| Prepared abort / activation | Selected process/thread/hart/endpoint/record; activation additionally consumes bounded queue endpoints/successor. No sole-thread search. |
| Exit begin | Direct sole-thread selection plus the unchanged source-only endpoint lifetime preflight. |
| Detach | Existing IPC reference/queue-plan work plus `O(I+1)` incident-grant cancellation and selected detach state. |
| Final release | Exact selected absence and retired identity; no frame, grant, process or thread census. |

The certificate retains VM02's fixed-width plan uniqueness, four actual
512-entry table comparisons, selected owner enumeration and selected scratch
cleanup. Do not count its legitimate complete selected-root work as a world
audit or hide it behind a constant-time label. Existing VM-command
certificate observations retain their five-certificate guest scope;
PM execution is a distinct caller, not another VM-command capture.

All variable loops must belong to the declared allocation prefixes, selected
record/owner/table work, fixed owned byte extents or actual endpoint/IPC/grant
lifetimes. Source/site checks reject an unmeasured or newly hidden population
walk. Observed counters must be placed at the executing primitive, not
estimated by multiplying caller counts.

No production BSS, index, control or object layout grows. The PM state remains
216 bytes and the service table remains 12,976 bytes. The per-call pointer
view may add one actual grant-registry pointer and stays at most 96 bytes.
Keep existing command and 40-byte output plans and the 288-byte grant plan.
The certificate uses only existing bounded mapping/table-plan types and
existing scratch/workspace, not a capacity-sized automatic or persistent
snapshot. Preserve all image, 16-KiB supervisor, 4-KiB emergency/user and
application-startup stack budgets.

## Acceptance

### Actual native Red and Green

Extend the existing `selected-pm` ordinary/observed pair and its current
source/product checks; do not introduce another executable family.
Retain all 38 existing PM01/PM02 cases and the real PM, coordinator and
composed model budgets/seeds. The existing `pm_test` command cases remain.

Add the remaining portable PM command, runtime-agreement and caller/output
sources to the actual measured set. Instrument the real complete-auditor
providers that remain reachable in Red; measured sources must not also be
silently supplied by the uninstrumented support archive. Keep any remaining
support explicitly uninstrumented, verify actual product/source ownership
and require no observer in ordinary products.

Classify the fixed PM scalar guard as metadata observation, not a whole-
system audit; preserve its checks and measure allocation loops separately.
The same classification and independent oracle apply to old-production
Red and Green. Do not obtain Red merely by renaming or omitting a source.

Require:

- actual old complete-audit calls in reserve, prepare/prepared abort,
  activation, exit begin/detach and release before accepting zero ordinary
  world audits in their replacement;
- exact independently predicted process/thread allocation prefixes,
  unchanged origins/generation/quarantine and no population sole-thread
  discovery;
- sparse/dense unrelated-state controls with identical selected authority,
  retained complete-diagnostic rejection and bounded selected work;
- failed whole-output translation, stale/foreign tokens and busy phases with
  exact output/plan/state preservation;
- malformed selected free storage/counts, endpoint/VM rows, frame/grant roots
  and both generation-conflict and index-omitted-orphan controls;
- late prepared-context, current/hart, head/tail/successor and returned-reply
  defects rejected before publication; and
- original checked IPC/grant close and post-close one-use behavior, including
  failure before close and no successful partial detach.

Use existing execution fixtures and independent logical state comparisons.
Native-only addresses may be normalized only after exact range/ownership
checks; padding is not a semantic oracle. Within each product, rejected
operations still preserve complete actual object bytes, output canaries,
queues, frame/VM/grant state and history.

Extend the existing selected-memory certificate fixture for the new read-only
PM entry. Cover minimum/maximum child pages, a current PM rather than VM root,
an unplanned or altered non-PC/SP leaf, late table/owner/identity corruption,
busy scratch and complete scratch/output/state restoration. Exercise the
actual existing certificate, not a validation-success backend.

### Actual target boundary

Keep `test-qemu-pm-service` and `test-qemu-elf-spawn` and every original
scenario, marker, allocation/resource witness, hardware fence and deadline.
After original guest acceptance, extend the existing PM target evidence
owner to check each actual kernel image from
`micros_pm_control_handle_captured_user_ecall`, covering all command adapters.

Old linked code must expose a real ordinary path to the whole-system
auditors. Green rejects direct or indirect reachability to complete
bootstrap/VM/PM/grant/object/endpoint/scheduler audits and the generic
complete address-space entry. Keep the scalar PM guard and named selected
four-table certificate allowed. Prove complete finite callback targets,
including the actual PM output translator, with existing artifact machinery.

Only actual qualified nonreturning fatal entry tails may end this work
closure. Do not infer fatality from a name, exclude a returning validator,
or add a stack-graph exclusion. Compiler-derived stack evidence retains all
fatal frames, indirect and assembly edges independently.

Bind current sources/headers/CMake, compiler commands and identity, owned
Ninja dependencies, linked objects, maps and image bytes, with closing
drift checks. A missing symbol, unresolved edge, stale artifact, generic
panic, timeout or broken checker is not the required old-work Red.
No new telemetry syscall, transport, collector ABI or second guest is needed.

### Final acceptance and implementation sequence

Proceed in coherent Green slices: selected portable admission and slot
preflight; target common/memory/scheduler composition; complete current
work, corruption and target evidence. No permanent implementation commit
precedes the required independent review.

Run the smallest affected native/memory/source/guest checks, then one
sufficient current PR planner execution. Preserve complete native discovery,
all inherited models, 44 static configurations, 113 ELFs and ten observed
stack scopes with B13 blocked. Current helper/observation/CMake/callback and
residual-call ownership updates belong in this same implementation under
ADR-0123. Do not reopen historical reconstruction, create a metadata-only
predecessor or run a duplicate recertification ceremony.

Independent design review is clean; the complete current author and fresh
independent implementation review gates still precede publication.

## Current implementation and evidence

The existing kernel PM owners now distinguish bounded scalar/selected
admission from complete diagnostics. Process reservation and first-thread
selection retain their original policies and validate consumed free or
quarantined storage. The object owner supplies one shared empty-thread
resource predicate to both complete diagnosis and selected preparation/
retirement. No persistent layout or capacity changes.

The captured facade admits actual metadata and the exact sealed PM relation
before command dispatch. Its borrowed runtime view is 88 bytes. The
`runtime_endpoint_slot_is_empty` and `runtime_slot_is_empty` predicates
consume that admitted metadata; their Boolean results are local data checks,
not user authority or a cached validation flag. Exit-begin additionally
checks the newly selected active child's exact mapping/owner set before
source-only stop.

Prepared rollback keeps local thread/hart checks without reading an
unconsumed destination queue. Activation uses the scheduler-owned queue-end
preflight. Exit follows the maintained sole-thread handle and validates the
returned PM reply relation. A regression also makes the independently
callable reserved-abort preflight reject prepared execution with unchanged
output/state; the existing syscall phase gate already rejected that command.
Reserved abort and final process release also check that the post-decrement
process count can accommodate the retained thread count under the admitted
policy. Both reject a consumed inconsistent count before publishing a plan,
preserve all input/output bytes and keep stale-token `STATE` precedence.

The PM-only execution interfaces carry the actual selected VM record.
`micros_user_address_space_validate_pm_execution_mapping` reuses the
existing table-plan builder and complete selected certificate, with an
inactive child root and selected scratch. PC/SP/status, disjoint consumed
supervisor-stack ranges, complete stack clearing and instruction
synchronization remain separately checked. Generic bootstrap preparation
and complete root validators are unchanged.

| Evidence | Current owner and boundary |
| --- | --- |
| Actual portable command work and passive agreement | PM03's 51 captures remain in the [current shared PM pair](pm-memory-transfers.md#current-implementation-and-evidence), retaining all 38 earlier PM cases. Full-auditor providers are measured explicitly rather than borrowed from uninstrumented support. |
| Metadata, tokens, slot resources and late failures | Existing PM-control suites and the expanded pair retain byte-preserving rejection, direct/selected/full distinctions, prepared-abort, queue/current, reply-phase, frame/grant-root and orphan controls. |
| Complete selected child certificate | The existing five-product memory fixture retains its 128 original cases and adds six PM-entry guards for size limits, non-PC/SP leaves, late ownership, identity and busy scratch. Its declared mask includes the newly reached real VM-key owner. |
| Real privileged and composed behavior | Original PM-component and ELF-spawn guests retain application execution, rollback, fences, exit/wait, resource equality and clean termination. |
| Actual kernel work closure | The same guest's linked kernel is checked from the operation-13 entry, with exact PM translation bindings, qualified terminal fatal cuts and a complete rooted counterexample check. This is linked reachability evidence, not a fabricated dynamic counter. |
| Full lifecycle and stack acceptance | Existing independent models and complete current native, target, image and stack gates remain required, with B13 blocked. |

Native Red exposed complete object/scheduler/endpoint/VM/PM calls in the
existing preflights and a 128-slot sole-thread search. Both original guests
also completed successfully before their old linked command path failed
the no-world-audit rule. Current proof traverses bounded frame-runtime
metadata normally; it does not incorrectly classify that guard as a world
audit or cut it from the graph.

The implementation PR records exact current commands, trees, results and
independent review. One sufficient author plan owns final acceptance;
there is no additional historical recertification or metadata-only PR.
