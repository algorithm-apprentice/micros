# Selected PM Validation and Indexes

## Status and outcome

This is the Accepted PM01 contract under
[ADR-0141](../adr/0141-selected-pm-validation-and-indexes.md).
Its actual predecessors are BOOT02, OBJ01, IPC01, GRANT01 and VM01.
VM06 #282 is the preceding completed preferred outcome, not another edge.
The [fixed study](../archive/research/minix-selected-pm-validation.md) owns the MINIX
trace, current call census and representation constraints.

Close B08-F001/F002/F003 only. Ordinary PM operations must not run a complete
table audit, caller lookup must use the kernel endpoint slot directly, and
record allocation must retain its cyclic search origin.
Kernel process reservation must retain its own independent cyclic origin;
rotating user PM slots alone does not close B08-F003.
Independent design review is clean; implementation follows separately
merged design #283. The [current evidence owners](#current-implementation-and-evidence)
below identify its runtime and validation boundaries.

PM02's [ordering contract](pm-wait-ordering.md) supersedes the wait-order
clauses retained by this PM01 outcome; the selected-admission and protected
staging requirements below remain. PM03's
[kernel command contract](selected-kernel-pm-control.md) now supersedes the
kernel complete-validation cadence deliberately retained by this PM01 outcome.
PM04's [shared movement contract](pm-memory-transfers.md) separately owns
byte movement; LIFE01 still owns broader cross-service plan composition.

## Responsibility owners

`pm_core.h` owns the table metadata and bounded public admission declaration;
`pm_validation.c` owns both selected predicates and complete diagnostics,
without transitions or recursive parent validation.
`pm_internal.h` carries only the required selected-scope declarations.
`pm_core.c` owns the shared `pm_common_*` identity, record, and byte primitives alongside the public facade (consolidated from `pm_common.c` under ADR-0266 Phase S4b).

The existing spawn, rollback, exit and wait owners maintain their own index
and lifecycle transitions. The coordinator retains peer sequencing and
private commit-plan composition. Service adapters use the portable metadata
interface, not `pm_internal.h`. No new production source file, sibling-handler dependency
or generic validation-mode switch is required.

The kernel portion stays in the existing PM-control owners:
`pm_control_core.h` owns its cursor, `pm_control_core.c` initializes it,
`pm_control_validation.c` bounds it, and `pm_control_reservation.c` owns
cyclic selection and commit advancement. Existing abort/activation/exit
owners retain it. Generic object allocation and PM03's validator cadence
remain outside this correction.

## Owned state

Keep all existing PM record fields and all user/syscall wire objects.
Add only these fields to the one owned `micros_pm_table`:

| Field | Representation and invariant |
| --- | --- |
| Allocation origin | One `uint64_t` in `[0, MICROS_PM_PROCESS_CAPACITY)`; the first slot examined by the next search. |
| Spawning record | One existing PM slot/reserved/generation handle; NONE iff no record is SPAWNING. |
| Endpoint owners | 64 `uint16_t` entries indexed by kernel endpoint slot; zero means absent, otherwise PM record slot plus one. |

The user-table addition is exactly 144 bytes. The 200-byte record and
64-record capacity remain; no per-record link, table copy, heap, free-list framework, dirty bit,
validation epoch or cached success is added.

An endpoint-owner entry represents RUNNING or EXITING/STOPPED only.
SPAWNING's prepared endpoint is hidden and is not published in that index.
After detach, a record has no endpoint-index entry. Zombies retain no
endpoint authority.

At most one published endpoint generation may occupy a kernel slot.
The existing concrete-endpoint encoding remains mandatory. A conflicting
generation is not an alternative owner, overwrite or fallback lookup.
PM record slot/generation, kernel endpoint slot/generation, PID and tokens
remain distinct; the index explicitly maps between the two slot spaces.

The current native fixtures with concurrent published generations in one
kernel slot require the narrow identity adaptation identified in the study.
Preserve their logical cases and assertions using distinct live kernel
slots, and add explicit collision/stale-generation rejection.

Separately add one `uint64_t` reservation origin in the owned
`micros_pm_control_state`, bounded by `MICROS_PROCESS_CAPACITY`.
This kernel-only state grows from 208 to 216 bytes; the PM01 production
addition totals 152 bytes. It is not copied from the PM-record cursor and
does not add a user-selected destination slot to operation 13.
The existing reservation/output wire objects and prevalidated plan shape
remain unchanged.

## Admission layers

### Bounded table metadata

Add `micros_pm_table_validate_metadata(const struct micros_pm_table *)`
to the portable core interface so service adapters need not import
`pm_internal.h`. It is read-only and returns the existing model invariant
error for malformed metadata. It is not a complete-table certificate.

Check the existing magic, scalar/reserved/PID history rules and the new cursor
bound. Resolve non-NONE reaper and spawning roots with checked PM slot,
generation and reserved fields. Check their local state/identity shape and
reciprocal root identity. A known non-init spawning root requires a live
reaper; an init-candidate root cannot coexist with a published reaper.
Known active roots require runtime enable.
Root checks do not recursively admit parents or scan child sets.

No endpoint-array or record-table enumeration is performed here.
An omitted unrelated record/index entry remains a complete-diagnostic issue
until an operation actually consumes that relation.

### Selected records and relations

Ordinary public APIs keep their argument and valid-state error ordering,
then admit only metadata, selected record and consumed relations.
Bound a slot and compare the exact PM generation before dereference or
publication. Validate local reserved fields, PID range, state, mapping-token
pair, spawn/exit/wait shape and the selected index/root backlinks.

Reuse the current pure shape predicates where appropriate, but do not call
the complete validator or its existential child scans indirectly.
Local wait shape and exact ready-result backlinks are different from
proving that some matching child exists.

Consumed parent/reaper and pending-child relations use fixed direct lookups.
They do not recursively validate the parent graph or certify global PID
uniqueness. An invalid consumed relation is an invariant error; it is not
an absent caller, capacity result or successful fallback.

Complete diagnostics retain all current PID/endpoint uniqueness, released
shape, wait existence, parent, reaper and global-count checks. They also
cross-check every endpoint entry and the singleton spawning root against the
independent record population, including missing and orphan index entries.
They diagnose rather than repair corruption.

### Scoped corruption precedence

Removing complete ordinary validation intentionally changes only diagnosis
of unrelated corrupt state. A point operation may now return its normal
result or selected stale/argument error without inspecting an unrelated bad
record. That bad state is still invalid and complete diagnosis must reject it.

All consumed slots, types, generations, identities, tokens,
reserved fields and reciprocal links remain checked before use.
No legitimate mutation may publish an invalid complete state.
Tests must distinguish an unconsumed omission from a consumed bad index,
foreign pending child or malformed free candidate.

## Operation map

| Operation | Required selected scope |
| --- | --- |
| Handle resolution | Table metadata, exact selected record and fixed consumed relations; no table scan. |
| Running caller lookup | One decoded endpoint slot, checked index entry, current published record and exact complete endpoint equality; EXITING or stale generation remains STALE. |
| Init/spawn reservation | Metadata, reaper/parent as applicable, singleton spawning exclusion, PID capacity and cyclic free candidate. |
| Forward spawn stage | Exact indexed SPAWNING record, stage, rollback flags and supplied token; only execution/activation additionally consume endpoint occupancy. |
| Rollback begin/ack | Exact indexed SPAWNING record, original stage/reply/token/resource shape and pending action; preserve complete reverse order. |
| Activation preparation | Exact child/stage/prepared endpoint, free published endpoint slot, mapping identity and retained output plan before kernel activation. |
| Exit-begin preparation | Exact running non-reaper, hidden-child exclusion, pending-wait backlink and every matching child that the following commit may reparent. |
| Detach/VM release | Exact exiting record/stage/token, endpoint-index ownership at detach and retained mapping pair through VM release. |
| Zombie publication | Exact empty-process exit record, reaper/original parent and all child/wait state that either post-publication selection can consume. |
| Wait begin/resume | Exact running parent and wait shape, then bounded matching-child/zombie scans only where the operation needs them. |
| Wait reply completion | Exact parent/token/pending child generation, zombie mark, parent backlink and selector; no child-table scan. |
| Coordinator/service admission | Coordinator scalar/binding state and bounded table metadata plus the operation's selected scope, not complete-table validation. |

The 22 ordinary complete-audit sites identified in the study are removed,
including the service post-dispatch site. The latter uses bounded metadata
admission after the already checked handler, not another complete audit.
Keep the four explicit cold/diagnostic sites: runtime enable, coordinator
initialization, initial service validation and the synthetic self-test's
complete check. Native models' explicit diagnostics remain.

Malformed client decoding, source-to-caller binding, runtime phase, grant
copy, canonical request/stack validation, capacity and collaborator result
precedence remain in their existing owners. Kernel operation 13 and peer
authorization are not replaced by PM-local metadata.

## Direct endpoint lookup and occupancy

Reject malformed endpoint arguments as today. After metadata admission,
extract the bounded kernel slot and consume exactly that endpoint-owner
entry. Zero gives the existing stale result with unchanged outputs.

For a nonzero entry, bound its PM slot before reading the record.
Require current local publication shape, index backlink and exact slot
relation. Only then compare the full endpoint generation and require
RUNNING for caller lookup. A stale generation or closing record is not a
new caller; malformed index ownership is an invariant error.

Execution preparation and activation use the same checked occupancy owner.
A free slot or the explicitly excluded record is available; another
published record, including another generation in that slot, conflicts.
Preserve the existing argument error at execution preparation and state
error at activation for a conflict. Corrupt consumed occupancy must remain
an invariant error, so a Boolean-only capacity/collision helper must not
silently collapse corruption into ordinary rejection.

Complete diagnostics enforce one possible published kernel generation per
slot. No hidden endpoint becomes a running caller merely because preparation
has returned it.

## Cyclic user PM record allocation

Initialize the origin to zero. A read-only search examines at most 64 slots,
starting at that origin and wrapping once. It neither restarts at zero nor
advances persistent state while probing.

Every consumed eligibility discriminator is bounded. A selected FREE record
must satisfy its released shape and have an available next generation.
Malformed consumed state, a FREE record at exhausted generation, or invalid
cursor is an invariant failure, not capacity or silent quarantine.
QUARANTINED records are never selected.

After all existing reservation checks succeed, one non-failing commit:

1. consumes the selected PM generation and next PID;
2. publishes the existing hidden record and exact singleton spawning handle;
3. advances the origin to the slot after the selected one, wrapping at 64; and
4. publishes the original child/PID outputs.

Failures before that commit preserve the origin, indexes and outputs.
Rollback, wait collection and quarantine do not rewind it. A committed
reservation followed by peer rejection consumes the same PID/generation
history as today and retains the advanced origin.

Keep public-spawn capacity-before-busy/token ordering. Its initial read-only
capacity query may repeat the bounded selection in reservation; at most two
whole cyclic passes are permitted. A tri-state/error-returning private query
must distinguish a malformed candidate from exhausted capacity.
No general free-list or reusable candidate cache is needed.

## Independent kernel process reservation

Initialize the kernel reservation origin to zero in the existing state
preparation. Bound it in the existing complete PM-control state validator.
An out-of-range cursor is an invariant error, never silently reduced modulo
capacity or repaired. Existing bootstrap-only reset semantics may clear the
whole state; no runtime operation gains reset/recovery authority.

`micros_pm_control_reserve_preflight` retains its current plan-pointer,
complete state/object validation, phase and transaction-exhaustion order.
After those checks, examine at most `MICROS_PROCESS_CAPACITY` process slots
cyclically from the captured kernel origin. Keep the current free-slot
predicate, `micros_process_next_generation` eligibility and selected empty
process/sole-thread rules. Skip non-free and generation-ineligible slots
without changing them; do not change quarantine or generic object allocation.

Publish the existing exact process generation, transaction and output plan
only on successful preflight. Preflight, including repeated successful
preflight without commit, does not advance the cursor. Capacity, bad state,
stale phase/token and output-admission failures preserve both cursor and
caller output.

The existing void reservation commit creates the empty process and consumes
its transaction as today. In that same non-failing commit, set the kernel
origin to the slot after the selected kernel process, wrapping at capacity.
The selected slot is already in the plan; no new fallible lookup or
capacity-sized plan is needed. The existing protected syscall epoch and
retained output-write plan remain authoritative.

Abort-reserved, prepared rollback, activation, normal exit and process
release do not rewind or reset this origin. Preserve consumed process
generations, terminal-generation quarantine and monotonic transaction
history exactly. The next reservation uses the next cyclic eligible
kernel slot even if the most recently selected slot is free again.

The two cursors advance only at their own commits. If a PM record is
reserved but kernel reservation fails, only the user PM cursor has advanced.
If kernel reservation commits and a later peer fails, both retain their
advanced origins after reverse rollback. They never select one another's
slot or substitute for exact generation/token authority.

This section corrects F003's independent kernel allocator only.
All operation-13 authorization, complete-validator invocation, result
precedence, execution/mapping policy and publication/teardown ordering
remain for PM03 and their existing owners.

## Mutation and protected lifetimes

| Transition | Required metadata maintenance |
| --- | --- |
| Initialize | Zero endpoint owners and spawning handle; origin zero. |
| Reserve record | Set exact spawning handle and advance origin in the existing commit. |
| Prepare execution/hidden commit | Keep endpoint unpublished; retain spawning root and original token stages. |
| Activate | Install the exact endpoint owner and clear spawning in the non-failing PM publication commit. |
| Complete rollback | Clear spawning with record release; keep consumed origin/PID/generation history. |
| Exit begin | Retain endpoint ownership while the exact record is EXITING/STOPPED. |
| Detach | Remove the checked endpoint owner together with clearing the record endpoint. |
| VM/process release and wait collection | No endpoint authority remains; preserve original mapping/token/status and record-release rules. |

Prepare activation/exit before their irreversible kernel transitions.
Index bounds, collisions and all later write targets must be checked before
the first authoritative store; no new fallible lookup follows publication.

For exit/reparent and wait staging, perform an explicit linear preflight of
the affected scope, then retain the existing non-failing commit scans.
Before zombie publication, validate both affected parent scopes, including
matching existing children and the already checked exiting record.
The subsequent transition of that record to ZOMBIE and the
[PM02-ordered staging](pm-wait-ordering.md) operate on the same protected
facts. No prospective table clone or child vector is needed.

PM remains single-threaded and performs no receive, callback or collaborator
call between a local preflight and its matching stores except the existing
exact kernel activation/exit-begin call. Those existing backend contracts
cannot mutate PM table facts or reenter PM lifecycle while a plan is borrowed.
The existing parent-loss input may still update only coordinator reply-loss
state at its documented points. It remains valid after local activation or
completed rollback while `spawn_pending` is still being finalized; do not
equate that flag with the table's SPAWNING root.

Plans expire with the synchronous operation. No pointer, validation result
or command authority is cached for a later request.

## Work and storage contract

For user PM work, let `p=64`, `b=200` record bytes, `k` executed lifecycle stages and `c`
matching children.

- Metadata, caller/handle lookup, stage/rollback step, activation admission,
  detach, VM release and wait-reply completion have no table-capacity loop.
  One isolated point operation uses at most eight record probes and four
  endpoint-index probes across its fixed metadata/related-record scope.
- A free search examines at most `p` slots and at most `p+12` record probes
  including admission. Public spawn may perform two such searches while
  preserving result precedence.
- Wait selection, exit/reparent and two-parent zombie staging remain
  `O(p)` with constant-sized state. Their complete preflight/commit paths
  use at most `32*p+64` record probes; no scanned record invokes another
  matching-child/table scan.
- Ordinary composition has zero complete-table validator calls and
  `O(k + p)` record work, with fixed local-record checks and existing
  canonical request movement/decoding and peer work stated separately.
- Explicit complete diagnostics remain `O(p^2+p*b)` and certify every
  original invariant plus the new indexes.

Count actual executing probes/visits and the complete composed helper
closure, not wrapper estimates or renamed audits. Dense, sparse, unrelated
population and cursor-edge cases must distinguish these bounds.

Kernel reservation separately performs its unchanged complete state/object
preflight plus one cyclic selection pass of at most
`MICROS_PROCESS_CAPACITY` slot inspections. Account for that inherited
validation cost explicitly; PM01 does not claim the entire kernel command
is constant-time or audit-free.

The only new production storage is 144 user-table bytes plus eight
kernel-state bytes. Preserve the
32-page PM resident image, four-KiB PM stack, sixteen-KiB kernel stacks,
all current configurations/scopes and B13's explicit blocked state.
Actual compiler, object, linked and observed evidence is required; the
baseline headroom in the study is not future acceptance.

## Evidence owners and phase sequence

After the design merge, add one slow ordinary/observed native PM work pair
using actual lifecycle, coordinator, service-admission and kernel reservation
code. Retain the existing PM/coordinator/kernel-control suites and both
persistent models. The new family uses existing PM_SERVICE, KERNEL_PM and
LIB_SPAWN observation owners; no collector
ABI, runtime memory primitive or historical-source replay is introduced.

The PM reference must predict cyclic selection before the production call.
The composed reference does the same independently. Preserve all existing
semantic cases, seeds, draws, fixed mixed-step counts, prelude, complete drain,
stage/operation coverage and failure/output controls. Record changed opaque
handles and trace totals rather than deriving expectations from the candidate.

Required cases include nonidentical PM/kernel slots, sparse callers, stale
generations, hidden/closing callers, malformed/omitted/foreign index entries,
published-slot conflicts, cursor wrap, sparse/quarantined candidates, full
capacity, PID/generation exhaustion, rollback without cursor rewind, exact
pending-child backlinks, malformed consumed child scopes and unrelated
corruption diagnosed only by the complete validator.

Independently predict kernel slot/generation choices before invoking the
actual reservation code. Cover first selection, repeated reserve/abort
distribution, wrap, sparse live/quarantined/ineligible slots, exhaustion,
unchanged failed/repeated preflight, retained origin through activation/exit
and asymmetric PM/kernel failure. Measure the kernel selection loop
separately from its intentionally retained complete validators.
The old-code Red uses existing plan/process-generation outputs, not access
to a cursor field that has not yet been implemented.

Use the original ELF-spawn guest for target behavior and actual compiled/
linked PM-owned call-closure evidence. After its original semantic/resource
success, the old linked ordinary paths must fail the no-complete-audit
requirement. Green checks the complete PM-owned helper closure and its actual
existing backend providers, not only immediate call-site spelling.
Keep the original VM command report, hardware/fatal guests and transport;
no new target telemetry protocol or duplicate guest is required.

The same guest's existing init, failed-child and successful-child reservations
must also prove actual kernel rotation through independent slot/generation
expectations. Keep the original PM-service component's single-reservation
history and all existing kernel-control cases; do not replace them with a
success stub or silently retain lowest-slot assumptions in the new reference.

The target resource owners compare endpoint/spawning metadata exactly.
They admit each independent allocation-origin variation only after range validation, and
retains all original lifecycle/resource assertions and negative controls.
The new work family and current source/recipe/callback/artifact declarations
belong in this implementation under ADR-0123.

Implement in three local test-first slices: independent work/index Red;
selected admission plus maintained indexes and lifecycle composition;
then full current native/target/model/stack evidence and fresh independent
review before the first permanent implementation commit.
The authoritative planner remains the final gate. No separate historical
recertification or metadata-prerequisite PR is added.

## Current implementation and evidence

PM01 implements this contract in the existing PM and kernel PM-control
owners after design #283. Compile-time storage checks retain the 200-byte
record, 12,976-byte user table and 216-byte kernel control state. The ordinary
paths use metadata/local admission; the four cold/diagnostic complete-audit
sites remain.

| Evidence | Current owner |
| --- | --- |
| Actual ordinary/observed PM, coordinator, service admission and kernel reservation work | `tests/host/selected_pm_test.c`, `selected_pm_evidence.py`, `selected_pm_source.py` and the existing current observation declarations |
| Index omission/corruption, distinct slots, conflicts, cursor wrap, released-generation policy and failure preservation | Existing PM lifecycle and kernel-control suites |
| Pending-child authority and complete affected-scope preflight before reparenting/zombie publication | `tests/host/pm_exit_wait_test.c`, including both independently affected parents |
| Independent allocation prediction and complete lifecycle agreement | Existing 4,096-step PM and 8,192-step composed models |
| Actual kernel generation distribution and original rollback/exit/wait resource checks | Existing ELF-spawn guest and `kernel/tests/spawn/elf_spawn_test_report.c` |
| Complete ordinary PM machine-call closure, including real backend providers | Same-guest `tests/host/pm_target_evidence.py`; no second guest or target telemetry |
| Exact endpoint/spawning metadata and bounded independent cursor variation | Existing ELF-spawn resource comparators and native negative controls |

PM01 contributed 36 captures to the shared native pair, including dense/sparse
callers, full capacity, an unrelated corrupt record, a ready-wait point lookup, dense
reparenting, wrap/quarantine and both asymmetric reservation histories.
PM03 extends the same pair to selected kernel preflight, keeping scalar
metadata, complete diagnostics and selector visits distinct.
PM04 adds [actual shared-movement evidence](pm-memory-transfers.md#current-implementation-and-evidence)
without replacing those captures or models.
`selected-pm` is slow-tier evidence in complete `test-unit`, not
another fast-loop or historical recertification command.

In the existing ELF-spawn stack scope, the failed reservation consumes
process 7 without creating a thread. The successful child's user stack is
therefore bound to process 8/generation 1, while its supervisor stack remains
thread 7/generation 1. Old process 7/generation 2 observations are rejected.

The target checker queries compiler dependencies only for objects actually
linked into the PM image. Unrelated retired Ninja rows cannot invalidate
that proof; a stale owned row, missing object, unresolved edge, changed
callback carrier or changed source/product still fails. Default complete
stack dependency collection retains its original scope.

The [build guide](../development/building.md#validation-planning) owns
invocations. The implementation PR owns exact Red/Green, complete author,
stack and independent-review results; those gates still precede merge.
PM02 extends that same pair for ordering, and PM03 supplies the separate
kernel command correction. PM04 supplies movement; node Q and B13 remain
later outcomes.
