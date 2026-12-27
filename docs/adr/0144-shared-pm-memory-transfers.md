# ADR-0144: Shared PM Memory Transfers

- Status: Accepted
- Date: 2026-11-15
- Refines: ADR-0046, ADR-0050, ADR-0056, ADR-0058, ADR-0080, ADR-0083,
  ADR-0084, ADR-0090, ADR-0123, ADR-0134, ADR-0139, ADR-0141,
  ADR-0142 and ADR-0143
- Supersedes only after Acceptance and separate design merge: the nine
  PM-owned byte-movement implementations identified by this decision

## Context

PM03 #288 is independently reviewed and merged. PM04 owns B08-F006 and
has its actual COPY01, BOOT03, VM05 and PM01 predecessors.
The [fixed study](../archive/research/minix-pm-memory-transfers.md) identifies
eight helpers with 90 direct PM-family calls and one guarded coordinator
snapshot loop in six translation units.

These paths still move one byte per iteration even though the accepted
shared provider is already in kernel and PM images. The current table
is 12,976 bytes, not the original audit's pre-PM01 12,832-byte object.
Snapshot self-copy avoidance, complete zeroing, retained output chunks
and lifecycle publication are meaningful contracts, not redundant work
that can be discarded to improve counts.

## Decision

After independent review, Acceptance and separate merge, implement the
[PM transfer contract](../architecture/pm-memory-transfers.md).
This phase contains documentation only.

### Delegate the existing movement

Keep the eight helper interfaces and every call site. Copies use
`micros_runtime_memcpy`; clears use zero-valued `micros_runtime_memset`;
the conditional service fill passes its existing unsigned-byte value.
Replace the coordinator's inner copy loop directly, without a new
production wrapper, and keep its non-self condition and following tail clear.

Use the existing provider/private header. Do not change its eight-/four-byte
word rules, short threshold, differing-residue fallback, exact access
footprint, compiler adaptations or ABI. No provider copy, forwarding symbol,
assembly, vector feature, optimization flag or writable state is added.

### Preserve input shapes, authority and lifecycle

Keep valid RAM and nonoverlap as the copy-provider preconditions.
The internal snapshot entry accepts disjoint stable input or its exact
resident base; existing trusted-init and public-grant callers respectively
supply those shapes. Preserve exact-base copy avoidance. Partial overlap
is not a new supported shape, runtime error or fallback algorithm.
Private zero-length movement remains no-access.

Keep decode/layout before snapshot publication, whole-page grant-failure
cleanup, exact used prefix/unused tail and later PID/token consumption.
Keep captured self-member bindings before coordinator initialization.
Do not confuse the request object's 4-KiB capacity with the separate
2-KiB stack-layout acceptance limit.

Preserve full object/padding clears, generation/sentinel restoration,
conditional snapshot/canary behavior and all original stores. Keep complete
two-chunk output preflight and its retained per-chunk publication without
retranslation or coalescing. PM03's selected authority, count bounds,
complete child certificate, context/fence and teardown order remain.

No local pointer gains grant, process, endpoint, frame or syscall authority.
PM01 allocation, PM02 wait ordering and LIFE01's separate plan ownership
are unchanged. Byte predicates, wire codecs and scalar/structure assignments
are outside this correction.

### Measure actual movement without another execution family

Extend the existing PM ordinary/observed pair, preserving all 51 cases
and every original model. Native Red counts each old executed byte store
as one unit and one byte. Green counts only the actual shared provider,
using independent geometry-based expectations for both owner locations.
Neither a zero old-owner column nor a loop-comparison count is sufficient.

Move the provider from support into the measured set and admit RUNTIME
once. Use the existing explicit pure-helper subset/facade pattern for
target-only helper bodies; do not replace them with handwritten routines
or successful authority stubs. Preserve ordinary/support observer absence,
complete current source/product and closing-input checks.

Cover all helper boundaries, zero/short/residue/tail cases, real table/page/
context extents, snapshot self/non-self paths, rejected snapshots and
retained output chunks. Reuse COPY01's exhaustive provider tests instead
of duplicating their matrix for every wrapper.

Add the already existing prefixed provider once to `pm_coordinator_test`.
Other native consumers keep their existing provider and disjoint observation
policy, including MEM03 aggregate-only runtime observation.

### Reuse the original guests and proof engines

After the original PM-component and ELF-spawn guests pass, use their actual
kernel and PM images for every helper/provider edge, conditional membership,
the guarded snapshot site, unique provider ownership and actual wide
transfers. Preserve compiler/source/dependency/object/map and closing checks.
No new guest, telemetry or globally observed target memory provider is needed.

Real old linked movement must fail that algorithm requirement before runtime
changes. Missing APIs, failed compilation, source-identity errors, panics
and timeouts do not count as Red. Preserve PM03's existing ordinary call
closure and complete independent stack proof.

## Phase, resources and non-goals

Independent design review is clean and this decision is Accepted.
Implementation stays pending the separate design merge. No code, tests,
models, harnesses, build scaffolding or executable prototypes are authored
in this phase.

No new production buffer, plan, cache or layout; keep the current table,
control state, request page and service contexts. Keep PM's 32-page image,
4-KiB user stack and all other image/stack/deadline limits, all 44 static
configurations, 113 ELFs and ten observed scopes, with B13 blocked.

No `memmove`, general transfer dispatcher, alias recovery, partial clear,
new memory algorithm, public ABI, allocator/wait/validation policy,
cross-service plan, snapshot reclamation, recovery, concurrency,
hosted-CI acceptance, production node Q or POSIX-completion claim.

Current observation/source/recipe upkeep belongs to PM04 under ADR-0123.
Actual Red, focused Green, one sufficient current author plan and fresh
independent implementation review precede the first permanent code commit.
There is no metadata-only prerequisite or historical recertification run.

## Alternatives

- Add another PM word implementation: duplicates the already accepted provider.
- Convert codecs or remove complete clears: changes semantics instead of
  correcting general movement.
- Always copy the resident snapshot onto itself: violates the shared
  nonoverlap contract and adds work.
- Add overlap handling or another request buffer: no current caller needs it.
- Count wrapper calls or only old-owner work: does not measure actual
  delegated primitives.
- Add a new guest or broad machine verifier: existing current-source and
  artifact proof engines already supply the required boundary.

## Design review disposition

Fresh independent read-only GPT-6.1 Sol review inspected the complete
six-document proposal, relevant Accepted contracts, current/fixed MINIX
source and exact four-command documentation evidence at Proposed tree
`bb0d36fcb74406c93ddd0b54288fa5aa4d25731c`.
It reported no substantive design issue remaining, with High confidence.
Targeted reproduction: None.

Acceptance records that design result, not an implemented movement change
or B08-F006 closure. The separate design merge still precedes implementation.

## References

- [PM transfer contract](../architecture/pm-memory-transfers.md)
- [Fixed MINIX/current study](../archive/research/minix-pm-memory-transfers.md)
- [Shared memory provider](../architecture/runtime-memory-primitives.md)
- [Correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
