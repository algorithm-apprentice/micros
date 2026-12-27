# ADR-0143: Selected Kernel PM-Control Validation

- Status: Accepted
- Date: 2026-11-15
- Refines: ADR-0019, ADR-0021, ADR-0022, ADR-0029, ADR-0033, ADR-0034,
  ADR-0046, ADR-0050, ADR-0053, ADR-0056, ADR-0062, ADR-0080, ADR-0083,
  ADR-0084, ADR-0107, ADR-0114, ADR-0119, ADR-0123, ADR-0124, ADR-0129,
  ADR-0133, ADR-0135, ADR-0136 and ADR-0141
- Supersedes only after Acceptance and separate design merge: complete
  system audits as ordinary operation-13 preconditions, their unconsumed-
  corruption precedence, the PM-only execution preparation's complete
  generic root/object audits, and the corresponding residual caller rules

## Context

PM02 #286 is complete. PM03 owns B08-F005, not PM04 movement or LIFE01
cross-service plans. The [fixed study](../archive/research/minix-selected-kernel-pm-control.md)
traces all eight kernel commands and their actual dependencies.

The facade audits bootstrap, VM, PM and grants before dispatch. Portable
preflights repeat object, endpoint, VM and scheduler audits. Execution
preparation additionally enters generic complete address-space validation,
whose scratch and exception getters reopen unrelated state, and ends with
another complete object audit.

Those checks also establish real preconditions: a reusable slot has no
indexed resources, a new thread is genuinely free, an activated thread can
be appended safely, and the complete child mapping is sealed. Removing
only the visible calls would lose those guarantees.

## Decision

After independent review, Acceptance and separate merge, implement
[the selected command contract](../architecture/selected-kernel-pm-control.md).
This phase contains documentation only.

### Preserve authority and prepare one command

Keep the captured operation-13 decode and caller classification, including
the distinction between unauthorized input and impossible captured identity.
Acquire the actual runtime owners, check their bounded metadata and preserve
the known-not-ready `STATE` result. A sealed-only selector must not turn a
legitimate pre-seal call into an invariant failure.

On the ready path, use BOOT02's exact sealed-service relation and the PM
owner's VM01 selected reservation/mapping/ownership relation. PM authority
is established independently; a VM peer validator, data pointer or memory
description cannot authorize PM.

Each existing command prepares its actual process/thread/endpoint, mapping,
queue, output and teardown scope before publication. Keep standalone checked
portable preflights. Constant local guard repetition is not a reason to
introduce a generic transaction or a caller-supplied validated flag.
No borrowed selection survives SIE enable, user return, a context switch or
an unrelated owner mutation.

### Check the slot that will be published or released

Keep PM01's cyclic process reservation and the existing lowest-free thread
selection. Validate consumed eligibility and canonical free/quarantined
storage; a malformed free slot is not capacity or permission to skip ahead.
Check count increments/decrements before stores.

For reserve, reserved abort and final release, prove the selected slot's
resource emptiness from the exact endpoint row, VM record, frame-owner
head/count and grant participant root. Frame head/count must both be zero;
grant absence is the exact endpoint-`NONE`/grant-`NONE` pair, not zero bytes.
Check the same absence before installing a previously nonexistent child
endpoint. No global search, fallback repair or new index is introduced.

An index omitted orphan remains full-diagnostic corruption, not a new
success certificate. Selected roots, generations, neighbors and write
targets that are actually consumed must still fail before mutation.

### Retain the complete child certificate without the world audit

The PM-only post-handoff execution path carries the already selected
immutable kernel VM mapping record with the existing process, thread and
initial context. This changes only kernel-internal C plumbing, not a user
ABI or token representation.

A narrow read-only memory entry reuses VM02's actual table-plan builder and
four-table certificate. It checks the attached inactive child root, exact
process generation, complete planned leaves and permissions, all four table
owners, exact indexed owner-set equality and canonical shared kernel entries.
It uses selected scratch and releases it on every path.

This is not a PC/SP-only substitute, a call to teardown to obtain a disposable
destructive plan, or permission to treat the current PM root as VM's root.
No PTE, frame, mapping generation, stack or lifecycle state is mutated.
The existing PC/SP checks and canonical status derivation follow this proof.
The generic bootstrap preparation and complete root APIs remain unchanged.

At the execution owner, replace the final whole-object audit with selected
free-thread/generation, exact boot-hart and slot-derived stack checks.
Retain complete 16-KiB stack clearing, context commit, PM prepare commit,
local `fence.i` and output publication in their original order.

### Preserve scheduler and teardown ownership

Use the maintained sole-thread handle with exact reciprocal process ownership,
not a thread-table search to rediscover the application thread.
Retain the exact returned PM reply token, blocked state and endpoint relation.

Activation checks its selected hart/current relation and actual priority-9
head, tail and consumed successor before its existing non-failing stores.
Reuse the scheduler's selected helpers through its internal contract;
do not copy queue predicates or use first-time admission for an already
assigned prepared thread. Prepared rollback does not acquire an unrelated
ready-queue audit.

Exit keeps source-only stop, VFS cleanup, prepared grant cancellation,
checked IPC close, grant commit, thread/context detach, VM release and empty
process release. IPC close retains all references and queue rewrites it
actually consumes. Grant cancellation keeps its exact one-use plan and
post-close commit. No VFS proof token or new cross-service plan is added.

### Keep full diagnosis and disclose the remaining work

Retain complete PM/system, object, endpoint, grant, VM and root validators
and their explicit diagnostic callers. Keep the 216-byte PM-control scalar
validator as bounded metadata admission; it is not a population audit.
Do not disguise a complete scan in a newly named selected helper.

Known argument, authority, phase, token, output and capacity behavior remains.
Unconsumed corruption, including state not reached after an earlier returning
failure, no longer dominates that result. Consumed malformed state is not
converted to stale, absence or success. Full diagnostics still reject it.

Reservation retains an at-most-64 cyclic search; preparation retains an
at-most-128 thread search and one complete selected child certificate.
Actual endpoint/IPC reference work and incident-grant cancellation remain.
No claim is made that every command or complete exit is constant-time.
The [contract](../architecture/selected-kernel-pm-control.md#work-and-storage)
separates those terms and their storage.

### Record the actual provider dependencies

Retain PM03's seven registered predecessors. Add the already merged GRANT02
and VM02 providers: the former owns incident-root absence, the latter the
selected four-table certificate. These are real mechanism dependencies,
not new prerequisite PRs. MEM05 is already transitive through OBJ01.
PM02 remains the preceding preferred outcome, not an invented dependency.

### Independent evidence, not another historical ceremony

Extend the existing actual ordinary/observed PM pair to the portable kernel
command and consumed validator closure. Its former uninstrumented support
cannot stand in for measured kernel work. Preserve all existing PM01/PM02
cases and independent models; normalize only checked native addresses and
nonsemantic padding, never byte-preserving failure checks.

Require real old-work Red, selected/full corruption and complete no-mutation
controls, allocation-prefix and direct-thread evidence, late queue/resource
failures and the full selected-root certificate. Keep expected results and
work domains independent of candidate output.

Use the existing PM component and ELF-spawn guests. After each original
scenario passes, prove the actual linked operation-13 call closure contains
no ordinary whole-system auditor. Retain exact compiler/source/object/map,
finite indirect and closing-input checks. Only qualified nonreturning fatal
tails may terminate this work graph; that does not exclude them from stack
evidence. No new guest, telemetry protocol or collector ABI is required.

Current source/observation/callback upkeep belongs here under ADR-0123.
One sufficient final author plan and fresh independent implementation review
precede the first permanent implementation commit.

## Phase and non-goals

Independent design review is clean and this decision is Accepted.
Implementation remains pending the separate design merge.
No code, tests, models, harnesses, build scaffolding or executable prototypes
are authored in this phase. Design alone does not close B08-F005.

No production BSS or persistent state-layout increase, persistent cache, validation
epoch, new index, public syscall/wire/profile change, allocator or PM02
ordering change, PM04 transfer migration, generic cross-service transaction,
VM policy change, recovery, concurrency, larger image/stack/deadline budget,
historical replay, hosted-CI acceptance, node Q or complete POSIX claim.

## Design review disposition

Fresh independent read-only GPT-6.1 Sol review inspected the complete
six-document proposal, relevant Accepted authority and current/fixed MINIX
source, and exact four-command documentation evidence at Proposed tree
`5a7b00732a6f28d14f004ab2d404c3caf37020c2`.
It reported no substantive design issue remaining, with High confidence.
Targeted reproduction: None.

Acceptance records that design result, not runtime Green or B08-F005 closure.
The separate design merge still precedes implementation.

## Alternatives

- Delete the facade's four calls only: retains nested world audits and loses
  their implicit selected preconditions.
- Reuse generic root validation unchanged: retains capacity-shaped scratch
  and complete VM/TTY authority in an ordinary PM command.
- Check only PC and SP: does not certify the complete mapping being sealed.
- Invoke VM teardown preflight as a read check: requires VM's active root,
  manufactures a destructive plan and obscures ownership.
- Add a persistent validated bit or pass a success Boolean: introduces stale
  authority rather than one protected command.
- Preserve global scans to avoid using merged indexes: keeps the finding.
- Rewrite IPC close or cross-service cleanup here: exceeds PM03's boundary.

## References

- [Selected command contract](../architecture/selected-kernel-pm-control.md)
- [Fixed MINIX/current study](../archive/research/minix-selected-kernel-pm-control.md)
- [Kernel PM source ownership](../archive/architecture/kernel-pm-control-source-organization.md)
- [Correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
