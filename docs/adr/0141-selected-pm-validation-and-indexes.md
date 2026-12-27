# ADR-0141: Selected PM Validation and Indexes

- Status: Accepted
- Date: 2026-11-15
- Refines: ADR-0011, ADR-0019, ADR-0029, ADR-0033, ADR-0034, ADR-0046,
  ADR-0050, ADR-0051, ADR-0056, ADR-0058, ADR-0080, ADR-0083, ADR-0084 and ADR-0123
- Supersedes only after Acceptance and separate design merge: complete PM
  table audits on the named ordinary paths, lowest-free PM-record and
  kernel-process reservation restart,
  linear published-endpoint lookup, and permissive synthetic populations
  with concurrent published generations in one kernel slot

## Context

VM06 #282 is complete. PM01 has its actual BOOT02, OBJ01, IPC01, GRANT01
and VM01 predecessors and owns B08-F001/F002/F003.

The [fixed study](../archive/research/minix-selected-pm-validation.md) identifies
22 ordinary complete-audit sites, including the service post-dispatch check.
The complete validator is quadratic; a coordinator request reaches it many
times. Caller lookup also scans the table, and allocation restarts at zero.
MINIX instead checks the selected endpoint/record and retains its child-slot
search position.

F003 also names the independent kernel reservation allocator. Rotating PM
record slots alone cannot distribute kernel generation consumption because
those identities are deliberately distinct.

Removing the visible audit alone is insufficient. Local wait predicates can
still scan child sets, and existing non-failing commits assume their complete
write targets have been preflighted. A direct caller index also requires an
explicit kernel-slot population invariant and independent allocation evidence:
some native fixtures use impossible concurrent endpoint generations, while
the small PM model currently adopts the implementation's chosen slot.

## Decision

After independent design review, Acceptance and separate merge, implement
the [selected PM contract](../architecture/selected-pm-validation.md).
This phase contains documentation only.

### Separate ordinary admission from complete diagnosis

Keep the complete validator and its original invariants as explicit
diagnostic evidence, including native model checks and the four named cold
boundaries. Ordinary queries, lifecycle/coordinator transitions and the
service post-dispatch boundary instead use bounded metadata and selected
record/relation admission.

Check consumed state before use, including every pending-child/index
backlink and every write target of activation, reparenting and wait staging.
Use linear affected-scope preflight before the existing non-failing scans;
do not introduce recursive relation validation or a table-sized temporary.
Unrelated corrupt records no longer precede a selected result, but remain
invalid and detectable by complete diagnosis.

### Maintain one small index set

Add exactly 144 bytes to the owned table: one 64-bit allocation origin,
one PM spawning handle and 64 compact endpoint-owner entries.
Keep PM record and kernel endpoint slot/generation identities distinct.
Add a separate eight-byte reservation origin to the kernel PM-control state,
for 152 bytes total new production state and no wire-object change.

Use direct endpoint-slot lookup followed by complete endpoint equality and
current publication-state checks. At most one published kernel generation
occupies a slot. Reject conflicting generations; never overwrite an index
owner or fall back to a scan.

This explicitly refines previously permissive pure-model populations that
cannot exist under the accepted kernel live-slot invariant. Adapt only the
identified native fixture endpoint values while retaining their full logical
cases; preserve and extend stale/conflicting-generation rejection.

Allocate from the remembered cyclic origin and advance it only with a
committed PM reservation. Rollback and collection retain the advanced origin,
just as consumed PID/generation history is retained. Preserve public
capacity-before-busy ordering and distinguish corrupt candidates from
ordinary exhaustion.

Maintain the singleton and endpoint indexes at their existing publication,
rollback and detach commits. No cached validation result or recovery/rebuild
mechanism is introduced.

### Rotate the independent kernel reservation

Keep operation 13's existing complete validation, authority, phase,
generation/quarantine, transaction and output-preflight rules.
After that preflight, search cyclically from the kernel-owned origin.
Preflight never advances it; only the existing non-failing reservation commit
advances past the selected kernel slot.

Abort, activation and exit retain that origin. PM and kernel cursors advance
only at their own commits, including asymmetric failure and rollback cases.
No user-selected destination slot, generic object-allocator rewrite or
PM03 validation-cadence change is introduced.

### Preserve lifecycle and authority

PM remains the user-space semantic lifecycle owner. Kernel operations,
VM/VFS policy, grants, typed tokens and the sole activation boundary do not
change. Preserve every healthy-state result, PID/generation rule, reverse
rollback, parent-loss input and one-shot reply boundary.

Retain current lowest-PID wait selection, init-first two-parent staging and
independent acceptance/restoration. PM02 must separately supersede those
choices. Do not move PM03's kernel validation or PM04's byte movement here.

### Keep independent and bounded evidence

Require actual old native work/index Red and original-guest linked ordinary
audit Red, not a missing API, build failure or substituted test body.
The PM reference predicts its slot before calling production; the composed
model retains its independent prediction and complete seeded operation
budget. Preserve original semantic and hardware scenarios.

Use the same ELF-spawn guest and existing backend/call-closure evidence
without a new target telemetry protocol. Keep current source, primitive,
recipe and machine qualifications with this outcome under ADR-0123.
Independently predict both allocators, and use existing kernel
plan/process-generation outputs to demonstrate old low-slot reuse without
requiring an unimplemented cursor field. The original guest's repeated
reservations must prove real kernel rotation. Range-check both origins
before admitting their non-resource variation in resource comparisons.
Preserve all image/stack/deadline limits and the complete 44-configuration,
113-ELF, ten-observed-scope gate with B13 blocked.

## Phase and non-goals

Independent design review is clean and this decision is Accepted.
The design closes no finding; its separate merge still precedes implementation.

No public wire/syscall/profile change, identity conflation, PID reuse,
wait-order correction, kernel operation-13 validation rewrite, movement rewrite,
cross-service plan framework, new scheduler/VM/VFS policy, fork/signals/
credentials/recovery, heap, concurrency, larger budget, historical source
replay, hosted-CI acceptance, node Q or POSIX completion.

## Design review disposition

Fresh independent read-only GPT-6.1 Sol review inspected the complete
six-document proposal, relevant Accepted contracts, fixed MINIX/current
source and exact four-command documentation evidence.
It identified one substantive omission: F003 also requires rotation of
independent kernel process reservation.

The author verified the finding against the original audit and kernel
preflight/commit/abort paths, then specified the separate kernel cursor,
unchanged validation/generation authority and independent resource evidence.
Re-review of corrected Proposed tree
`c94dccf3eeaad79b18e9aec34b4222b0fc092dbe` reported no substantive design
issue remaining, with High confidence. Targeted reproduction: None.
Acceptance records that design result, not implementation or finding closure.

## References

- [Selected PM contract](../architecture/selected-pm-validation.md)
- [Fixed MINIX/current study](../archive/research/minix-selected-pm-validation.md)
- [PM lifecycle](0046-pm-process-lifecycle-and-spawn-metadata.md)
- [Directed coordinator](../architecture/pm-spawn-coordinator.md)
- [Correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
