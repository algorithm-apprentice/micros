# ADR-0142: PM Wait and Exit-Completion Order

- Status: Accepted
- Date: 2026-11-15
- Refines: ADR-0033, ADR-0034, ADR-0046, ADR-0050, ADR-0058,
  ADR-0080, ADR-0083, ADR-0084, ADR-0123 and ADR-0141
- Supersedes only after Acceptance and separate design merge: minimum-PID
  zombie selection, init-first completion and unconditional combined
  same-parent selection in ADR-0046/ADR-0050; ADR-0141's explicitly
  temporary preservation of that PM02-owned ordering

## Context

PM01 #284 is complete and PM02 is the next dependency-ready outcome.
B08-F004 records two remaining ordering divergences: PM wait scans select
minimum PID rather than first physical slot, and exit completion stages
init before the exiting process's original parent.

The [fixed study](../archive/research/minix-pm-wait-ordering.md) shows an important
distinction. MINIX's wait call scans physical slots, but exit first offers
the particular exiting child to its original parent before considering
adopted zombies for init. Swapping two global scans is not equivalent.
With PM01 rotation, an adopted zombie can have a lower slot than its
exiting parent; a combined first-slot scan would incorrectly let that
adopted child displace the original-parent notification.

## Decision

After independent review, Acceptance and separate design merge, implement
[the PM02 contract](../architecture/pm-wait-ordering.md).
This phase contains documentation only.

### First physical slot for scans

Immediate/resumed wait and init reevaluation scan PM slots from zero and
return the first eligible, not-reap-pending zombie with exact parent and
selector. PIDs do not rank candidates. PM/kernel slots remain distinct;
the allocation origins do not become wait cursors.

Keep existing metadata, selected and affected-child preflight. An early
selector return does not remove that safety work or make the complete
operation constant-time.

### Original parent's own child before init

Keep resource-complete zombie publication and all preceding teardown.
Preflight both affected scopes before any authoritative local mutation.
Then publish the zombie, offer that exact child to its original parent's
matching not-ready wait, and only afterward reevaluate init's complete
current child set using first-slot discovery.

If original parent and init are the same, the direct matching offer wins
even over an adopted lower-slot zombie. A nonmatching direct offer may
still be followed by a matching init selection, but one parent receives
at most one staged outcome and reply attempt.

The existing post-cleanup complete init reevaluation is retained explicitly
as ADR-0050's compatible extension, not attributed to MINIX's earlier
per-adoption loop. No adoption-history structure or early reply is added.

### Preserve independent acceptance and failure

Use the existing fixed outcome bundle and coordinator order. Each reply
acceptance or expected failure changes only its exact parent/selected
zombie. An expected failure does not suppress another distinct parent's
attempt; it does not trigger a second same-parent attempt.
Unexpected failure remains fatal.

Keep PM01's checked scopes, non-failing publication intervals, full
diagnostics, endpoint/spawning indexes, both cyclic allocators, exact
layouts and point/composed work bounds. PM03 validation and PM04 movement
remain untouched.

### Require independent current evidence

Use real API-produced nonmonotonic slot/PID histories for native Red,
actual selector-loop observations for early-return work, and independent
two-parent/shared-parent ordering cases.
The existing PM and composed reference models must predict the new
decisions independently without reducing their seeds or transition
budgets.

Retain original target lifecycle/resource scenarios and all current
image/stack gates. A single-child guest is not a multi-zombie policy
oracle; the portable actual-C cases and independent models provide that
distinguishing proof. No new target telemetry, historical replay or
metadata-prerequisite PR is required.

## Phase and non-goals

Independent design review is clean and this decision is Accepted.
Implementation remains pending the separate design merge. This document
does not close B08-F004 or claim code/tests exist.

No public wire-format/signature/layout change or new persistent state, allocator change,
early zombie/status, broader wait/signal/tracer/credential policy,
kernel operation-13 rewrite, movement rewrite, generic queue/plan
framework, recovery, concurrency, larger budget, hosted CI, node Q or
complete POSIX claim.

## Design review disposition

Fresh independent read-only GPT-6.1 Sol review inspected the complete
six-document proposal, relevant current/Accepted contracts, fixed local
MINIX evidence and exact four-command documentation evidence at staged
tree `a178669b0ea5296ede146db20b0147bb74986672`.
It reported no substantive design issue remaining and confirmed that the
proposal addresses B08-F004 without expanding PM02's scope.
Confidence: High. Targeted reproduction: None.
Acceptance records that design result, not implementation or finding closure.

## Alternatives

- Keep minimum PID because it is deterministic: it is the non-baseline
  choice this outcome owns.
- Swap init and original-parent scans only: it still misses the direct
  notification priority when init is the original parent.
- Notify before resource release: contradicts the Accepted stronger
  lifecycle boundary.
- Retain an adoption bitmap or notification queue: unnecessary to
  preserve the direct original-parent offer and existing post-cleanup
  init reevaluation.
- Prove ordering only with the original one-child guest: it cannot
  distinguish the competing portable policies.

## References

- [PM02 contract](../architecture/pm-wait-ordering.md)
- [Fixed MINIX/current study](../archive/research/minix-pm-wait-ordering.md)
- [PM01 admission and indexes](../architecture/selected-pm-validation.md)
- [Directed coordinator](../architecture/pm-spawn-coordinator.md)
- [Correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
