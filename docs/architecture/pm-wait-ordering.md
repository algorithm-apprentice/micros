# PM Wait and Exit-Completion Order

## Status and scope

This is the Accepted PM02 contract under
[ADR-0142](../adr/0142-pm-wait-and-exit-completion-order.md).
PM01 #284 is its sole runtime predecessor. PM02 owns B08-F004 only.
The [fixed study](../archive/research/minix-pm-wait-ordering.md) distinguishes
MINIX's physical-slot wait scan from its event-bound original-parent offer.

Independent design review is clean and separate design #285 is merged.
The [current implementation and evidence](#current-implementation-and-evidence)
below implement the ordering contract; the implementation's complete author
and independent-review gates precede merge.

The outcome changes which eligible zombie is chosen by a wait scan and
the order/identity of exit-triggered completion. It does not change
resource-release timing, exact parent/child authority, endpoint indexes,
either allocation cursor, wire objects, public signatures, kernel
operation 13, PM03 validation, PM04 movement or LIFE composition.

## Authoritative state and owners

PM remains the semantic lifecycle owner. A candidate is identified by its
PM slot/generation, not its PID or kernel slot. PIDs are used only as exact
selectors and result data; they do not rank eligible zombies.

Keep the current record/table/control layouts and the fixed two-entry,
zero-tail wait outcome bundle. No list, sorting vector, adoption bitmap,
per-parent scan cursor, cached result, heap or new persistent state is added.
Both PM01 reservation origins retain their existing history.

`pm_wait.c` owns first-slot discovery, the direct-child staging leaf and
wait result construction. `pm_exit.c` owns the ordered post-cleanup offer
and init reevaluation. The coordinator still consumes outcomes in their
published order and completes each reply independently.
Only the required declarations belong in `pm_internal.h`; no new
production source file or sibling-handler dependency is needed.

## First-slot wait discovery

After the existing argument, metadata, selected-parent and affected-child
admission, inspect PM record slots from zero through capacity minus one.
The first record satisfying all of these conditions is selected:

- state is ZOMBIE;
- no reap-pending result already owns it;
- exact parent handle equals the requested parent; and
- selector is any child or equals that record's PID.

Stop at that first match. Do not compare qualifying PIDs, sort records,
start from an allocation origin, search kernel endpoint order or retain
a position for another wait.

This rule applies to immediate wait discovery, explicit wait resume and
the post-cleanup init reevaluation below. It does not replace the direct
event-bound original-parent offer with a global zombie search.

Retain exact-child filtering, no-child errors, zero-result `NOHANG`,
duplicate-wait handling, output preservation and one-shot pending-child
ownership. A missing match does not publish an arbitrary slot.
An already result-ready parent is never overwritten.

## Exit completion: original child first, then init

Keep the existing exit begin, reparent, VFS cleanup, kernel detach, VM
release and empty-process release order. No waitable zombie or reply is
published before those resources are gone.

The existing selected release preflight captures the exiting record's exact
current parent. In the normal serialized lifecycle this is its retained
original parent; a stale historical parent is never authority.
Before the first authoritative store, admit that parent and init, their
pending-child relations, and both complete affected child scopes.
Deduplicate validation when both parent handles are equal. Preflight order
is not reply order and must not acquire side effects.

After that preflight, one non-failing local commit:

1. changes the exact empty-process exit record to resource-free ZOMBIE;
2. offers that particular newly published child to its exact original
   parent's outstanding, not-result-ready matching wait;
3. reevaluates init's outstanding, not-result-ready wait using first-slot
   discovery over init's complete current child set; and
4. publishes only the staged outcomes, in that order, with a zero tail.

The first offer does not search for another zombie belonging to the
original parent. A previously restored or unrelated zombie must not
displace the child that triggered this exit completion.
Init reevaluation retains ADR-0050's complete post-cleanup scope, including
adopted and otherwise eligible retained zombies. It does not invent an
adoption-history transport.

### When the original parent is init

Do not replace the two logical opportunities with an unconditional
combined first-slot scan.

If init is waiting for any child or exactly the newly exited child, the
direct offer stages that child first, even when an adopted zombie occupies
a lower PM slot. The resulting ready flag prevents a second outcome.
If init's selector does not match that child, init reevaluation can still
select a matching adopted/retained zombie.

There is at most one staged result and one reply attempt for this shared
parent. An expected failure of that attempt restores its original pending
wait/selected zombie; it does not cause a second same-token attempt within
this exit completion. A later explicit resume again uses first-slot
discovery.

### Distinct parents

Stage at most one result for the original parent and at most one for init.
For `init -> C -> A -> B`, with B zombie, init waiting for any child and C
waiting for A, completion of A stages A for C before B for init.
If either wait is absent, already ready or nonmatching, it contributes no
new outcome and does not suppress the other opportunity.

## Staging and protected lifetime

Use one private non-failing staging boundary for an already admitted parent
and exact selected child. It sets the same reap-pending mark, ready flag and
pending-child handle and constructs the existing result. Both direct offer
and first-slot discovery use that same publication contract.

A Boolean "nothing staged" result means only no matching available wait or
candidate. It is not an invariant error converted to success. Malformed
consumed state is rejected by the existing preflight before zombie or
pending-result mutation.

No callback, receive or collaborator call enters the interval between
preflight and local staging. No new fallible resolution, table certificate,
allocation or callback is performed after the commit's first store.
The original-parent and init scopes must both be admitted before either
gets a pending result, preserving PM01's late-child corruption controls.

The coordinator performs each existing `reply` and matching
`micros_pm_wait_reply_complete` before moving to the next entry.
Successful acceptance frees only that selected zombie. Expected
reply-token/dead/closing-endpoint failure restores only that parent's
selection and does not prevent a distinct parent's attempt. Unexpected
reply failure or impossible local completion remains fatal; there is no
successful fallback or rollback of an already accepted peer result.

Do not introduce `reply_receive` before a selected result's local
acceptance has been recorded. Ordinary receive resumes only after the
whole fixed bundle has been handled.

## Work and storage

For `p=64`, first-slot discovery executes exactly `q+1` selector inspections
when its first match is slot `q`, or `p` when no candidate qualifies.
The direct original-parent offer has no table-capacity search.
It may be followed by one init selector, not another original-parent scan.

Retain PM01's separate metadata/selected admission, complete affected-scope
preflight and composed `32*p+64` record-probe bound. Whole wait/exit work
remains `O(p)` even when a selector stops early; it must not be advertised
as a constant-time complete operation. Ordinary complete-table audits
remain zero, and unaffected point-operation bounds remain unchanged.

Auxiliary state stays constant-sized. Preserve ADR-0141's exact layouts,
the 32-page PM image, four-KiB PM stack and sixteen-KiB kernel stacks.
PM01's measured ELF-spawn PM bound of 2,432/4,096 bytes is baseline
headroom, not acceptance of future code.

## Independent evidence

### Native ordering and work

Extend existing PM tests and the current ordinary/observed `selected-pm`
pair, not another executable family.

Required distinguishing cases are:

- valid reservation/reap/rollback history producing a lower-slot,
  later-PID zombie alongside a higher-slot, earlier-PID zombie;
- first and last eligible slots, full no-zombie scans, exact selectors and
  unchanged no-child/`NOHANG` behavior;
- direct original-parent completion before init for the nested two-parent
  case, with independent successful and expected-failed replies;
- shared parent init with an adopted lower-slot zombie: the newly exited
  matching child wins its direct offer, while an exact adopted-child
  selector is still served by the subsequent reevaluation;
- a restored/previously ready result that is not overwritten or attempted
  twice; and
- the existing malformed pending-child and both-parent late-corruption
  cases, preserving complete state/output on rejection.

Do not invent expectations from the returned production handle or PID.
Construct the nonmonotonic slot/PID case through existing lifecycle APIs;
PM01's cyclic allocation and consumed histories remain independent oracles.

Use the existing `PM_SERVICE/RANGE_VISIT` work dimension for each actual
selector-loop iteration. Keep it separate from record/endpoint probes,
complete-audit calls and byte work. Current source/primitive declarations
bind its complete loop placement. The old full minimum-PID scan must fail
the early-match count as well as the selection regression.
No collector ABI or target telemetry changes are required.

### Models and target lifetime

The independent PM and composed references separately implement first-slot
scans and event-bound original-parent offers. Preserve their 4,096/8,192
mixed-step budgets, seeds, draws, existing nested prelude, complete drain,
operation/stage coverage and oracle controls. Update obsolete minimum-PID
or init-first expectations, not unrelated semantics. Record legitimately
changed traces rather than setting expected values from candidate output.

Keep the original PM component, ELF-spawn integration and complete stack
matrix. The original ELF-spawn checkpoints prove rollback, exact-child
wait/exit, consumed allocation history, resource equality and actual
target lifecycle sequencing. Its single-child scenario is not claimed as
an independent multi-zombie ordering experiment; native actual-C cases
and reference models supply that proof at the portable policy layer.
No replacement guest or shortened existing scenario is authorized.

All 44 static configurations, 113 ELFs and ten observed scopes remain;
B13-E007 stays blocked. PM01's distinct child process/thread producer
identities and all budgets remain unchanged.

## Phase sequence and non-goals

This design phase commits documentation only and closes no finding.
After independent design review, Acceptance and separate merge:

1. record real old-code native slot-selection/count and cross-parent-order
   Red, with the shared-parent direct-offer regression already present;
2. implement first-slot discovery and the bounded ordered local staging,
   then update the independent models and current declarations; and
3. run focused Green and one complete current planner gate, obtain a fresh
   independent implementation review before the first permanent Green
   commit, then squash-merge the outcome.

No PID or slot allocator change, early zombie/reply, signal/tracer/group
wait policy, public ABI, new resource or adoption-history state, kernel
validation rewrite, movement rewrite, recovery, concurrent task development,
historical source replay, metadata-only prerequisite PR, extra
recertification run, hosted-CI acceptance, node Q or POSIX-completion claim.

## Current implementation and evidence

PM02 uses `find_first_matching_zombie` for scans and `pm_wait_stage_child`
for the direct event-bound offer. Both use one non-failing
`stage_wait_outcome` publication leaf. `micros_pm_exit_release_process`
retains both complete affected-scope preflights before publishing the
zombie, offers the original child first, then invokes init reevaluation.
The coordinator's ordered reply/acceptance loop is unchanged.

The existing native fixtures construct genuine wrapped slot/PID histories
through reserve, rollback, exit and collection APIs. They distinguish
slot 1/generation 2/PID 65 from slot 2/generation 1/PID 3, test shared-parent
causal priority and an exact adopted-child selector, and preserve an
already-ready result without another outcome. Three coordinator cases
exercise both successes and expected failure of either ordered reply.

The shared `selected-pm` pair now has 38 captures. Actual selector work
includes an early eligible slot reached in two visits, a final-slot match
in 64 visits and a direct matching exit offer with zero selector visits.
Complete affected-scope preflight remains separately counted.
The independent 4,096-step PM and 8,192-step composed models retain their
budgets, seeds, draws and complete lifecycle coverage.

No public object, layout, kernel mechanism, allocation cursor or target
scenario changes. Current source/primitive ownership is updated with this
outcome. The [build guide](../development/building.md#validation-planning)
owns commands; the implementation PR owns exact Red/Green, complete
author/stack and independent-review records.
