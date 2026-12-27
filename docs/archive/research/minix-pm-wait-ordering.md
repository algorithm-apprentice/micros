# MINIX PM Wait and Exit-Completion Order Study

## Fixed evidence

```text
micros source: 81ebfb6d3f1beb16d2dee4bd418cf0ff43f4e891
micros tree:   491fb10e09910d491e9adec892f74869100bfae2
MINIX source: 4db99f4012570a577414fe2a43697b2f239b699e
```

PM01 #284 is merged. PM02 is dependency-ready and owns only
[B08-F004](minix-complete-baseline-b08-pm-spawn.md#b08-f004-wait-selection-and-cross-parent-reply-order-differ-from-minix).
The [Accepted contract](../../architecture/pm-wait-ordering.md) owns the future
correction. This study is fixed evidence, not implementation or finding
closure.

## Two reference mechanisms, not one global ordering rule

### A wait call scans physical slots

`minix/servers/pm/forkexit.c:475-563` implements `do_wait4`.
It walks `mproc` from its first physical slot to its end, excludes unused or
already-told records, checks parent/tracer and selector, and returns on the
first qualifying zombie. It does not compare qualifying PIDs to find a
minimum or retain a scan cursor across calls.

Only matching live children produce zero for `WNOHANG` or one retained
waiting selector; no matching child produces `ECHILD`.
The broader process-group and tracing branches are deferred POSIX scope,
not part of this correction.

`mproc.h:28-34,66-94` keeps semantic PID/selector, parent slot and lifecycle
flags separate. `WAITING`, `ZOMBIE` and `TOLD_PARENT` describe lifecycle and
collection; none orders records by PID.

### An exit first offers its own child identity to the original parent

`forkexit.c:312-385` stops the process, starts VFS cleanup, records exit
status and invokes `zombify` for a normal exit.
`zombify` and `check_parent` at `590-665` first consider that particular
exiting child and its current original parent. `wait_test` at `570-587`
checks the parent's retained selector. This is a direct event-bound offer,
not another complete search for the lowest PID or first zombie.

Only afterward does `exit_proc`, at `388-409`, walk children in physical
slot order, change their parent to init, and notify init about qualifying
adopted zombies. `exit_restart:418-469` completes the remaining scheduler,
kernel and VM cleanup.

`tell_parent:670-727` preserves the child's identity on a failing resource-
usage copy. Successful notification clears the parent's waiting flag,
marks the child told and prevents a second status delivery; final cleanup
also waits for the independent resource-release condition.

Thus "first slot" applies to a wait scan, while "original parent first"
also gives the just-exited child the first matching notification opportunity.
Merely swapping two complete-parent scans misses this distinction.

## Current micros owners

`servers/pm/pm_wait.c:9-40` scans all 64 PM records, retains a minimum PID,
and publishes the selected slot only at the end. Both wait begin and
`pm_wait_stage_result` use that selector.
The latter stages an exact pending-child handle and reap mark; reply
acceptance later releases the record, while an expected reply failure
restores its zombie/wait state.

`servers/pm/pm_exit.c:216-289` retains PM01's metadata, selected-record and
complete affected-parent preflight before changing the empty-process exit
record to ZOMBIE. It then stages init's complete child set before the
original parent's complete child set, deduplicating when they are the same.

`servers/pm/pm_coordinator_wait.c:11-46` attempts that fixed outcome bundle
in array order. Expected token/dead/closing-endpoint reply failures restore
only their selected child and do not suppress another parent's attempt.
Unexpected failures remain fatal. This ordering consumer does not need a
new protocol or callback interface.

The small PM reference uses `pm_model_find_zombie`; the composed reference
uses `reference_lowest_zombie` and an init-first affected-parent array in
`elf_reference_apply_exit`. All three reference decisions must change
independently with the Accepted contract, rather than adopting production
choices after a call.

## A shared-parent edge exposed by rotating allocation

PM record order no longer implies PID order after PM01.
A valid API-only fixture can:

1. create and collect a temporary child in slot 1;
2. keep parent A in slot 2;
3. consume slots 3 through 63 with rolled-back reservations;
4. allocate A's child B in the now-free slot 1; and
5. leave B zombie, init waiting for any direct child, then complete A's exit.

B has a later PID but a lower PM slot. An unconditional combined first-slot
scan after A's children have been reparented would deliver B to init before
A. In the fixed MINIX sequence, A is first offered to its original parent
init; only afterward are adopted zombies considered.

The correction therefore needs a direct original-parent offer followed by
init reevaluation. If init's selector does not match A but does match B,
the second phase may deliver B. If the first phase stages A, it must not
stage a second result for the same waiting parent.
No adoption bitmap, child-history vector or new persistent state is needed.

## Preserved adaptations

`micros` still reparents before releasing resources and publishes a waitable
zombie only after VFS/kernel/VM/process cleanup. Moving a reply earlier to
copy MINIX's timing would violate Accepted ADR-0050.

PM02 keeps the complete post-cleanup init-child reevaluation established by
ADR-0050. It does not attempt to reconstruct MINIX's earlier per-adoption
notification loop or add adoption-history state. That reevaluation also
retains the current explicit reply-failure/restoration behavior. It is an
existing compatible lifecycle extension, not evidence that MINIX rescans
all of init's children at this point.

Selected preflight remains before every authoritative store under
ADR-0141. Its full affected-scope scan may precede an early-return selector;
that safety work is not hidden by claiming the whole wait operation is
constant-time.

| Mechanism | Classification |
| --- | --- |
| Ascending physical-slot wait scan and first eligible return | Baseline parity |
| Direct just-exited-child offer to its exact original parent before init consideration | Baseline parity |
| Independent PM handles/slots, kernel endpoints and one-shot reply tokens | Required adaptation |
| Resource-complete zombie publication and complete post-cleanup init reevaluation | Compatible extension retained from ADR-0050 |
| Preflight of selected/affected facts and independent reply acceptance/restoration | Compatible extension retained from ADR-0141/ADR-0050 |
| Process groups, tracing, signals, accounting and broad POSIX wait interfaces | Staged substitution under their existing owners |

## Complexity, storage and evidence

For capacity `p=64`, a wait selector performs `q+1` record inspections when
the first eligible physical slot is `q`, and `p` when none qualifies.
Best selector work is `O(1)`, worst `O(p)`. Conditional on a match, expected
inspections are `E[q]+1`; no workload distribution is assumed for acceptance.
There is no cross-call amortized cursor credit.

The direct original-parent offer has constant work. Init reevaluation has
at most one first-slot search. PM01's complete affected-scope preflight and
existing reparent work keep the composed path `O(p)`, including cases whose
selector returns early. Fixed handles and the existing two-entry outcome
bundle keep auxiliary storage `O(1)`.

Use the existing native work pair to count actual selector iterations in
the existing `PM_SERVICE/RANGE_VISIT` dimension, separately from table
probes, endpoint probes, full audits and byte work. Expected visit counts
come from independently constructed eligible slots, not elapsed time or
the returned production slot.

Preserve the 4,096-step PM model and 8,192-step composed model, seeds,
draws, prelude, drain and operation/stage coverage. The unchanged original
ELF-spawn checkpoints remain target lifecycle/resource evidence; they do
not alone distinguish multi-zombie policy. Native ordering regressions and
independent models own that distinction. Keep all existing static/observed
stack scopes and image limits.

This design research authors no executable prototype, test, harness or
build scaffold.
