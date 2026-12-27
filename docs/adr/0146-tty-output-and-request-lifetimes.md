# ADR-0146: TTY Output and Request Lifetimes

- Status: Accepted
- Date: 2026-11-15
- Refines: ADR-0005, ADR-0012, ADR-0047, ADR-0049, ADR-0050, ADR-0070,
  ADR-0071, ADR-0080, ADR-0083, ADR-0084, ADR-0093, ADR-0123, ADR-0131
  and ADR-0145
- Supersedes only after Acceptance and separate design merge:
  ADR-0047's separate echo/source-write storage, sixteen-byte software TX
  batching, no pending-write/cancellation support, reserved LF slot and
  global request-ID order; ADR-0049's immediate write-grant revocation
  and obsolete writable retry/drain-probe assumptions; and the directly
  dependent TTY01 output/effect and diagnostic enqueue interfaces

## Context

TTY01 #292 is independently reviewed and merged. It restores raw receive
buffering and selected/per-claim IRQ boundaries, but deliberately leaves
output, canonical admission and request identity with TTY02.
GRANT03 supplies its other actual predecessor.

The [fixed study](../archive/research/minix-tty-output-and-request-lifetimes.md)
finds a shared physical FIFO, retained write grant/remnant, one-byte TX,
full canonical admission and opaque IDs in MINIX. It also identifies
non-obvious reference behavior: the nominal output-low-water branch tests
input count, and in-place LF expansion stops a span and recopies the
unpublished source suffix.

Current VFS revokes a TTY write grant on submission acknowledgment and
assumes completion is already available. That would make deferred refill
unsafe. The existing invalid-grant drain probe would also stop proving
that output is empty. Those client/evidence boundaries must change with
their TTY owner, not through a later repair.

## Decision

After independent review, Acceptance and separate merge, implement the
[TTY output/lifetime contract](../architecture/tty-output-and-request-lifetimes.md).
This phase authors documentation only.

### Restore the shared device FIFO

Put one 40,960-byte physical-output ring in the existing UART owner beside
the independent raw-input ring. Remove the separate echo and linear
source-write storage. Core input produces bounded echo descriptions;
the device owner applies shared FIFO ordering, atomic CR/LF expansion
and independent erase-character admission.

Use the reference's contiguous grant spans and first-LF stop algorithm.
Retain its actual input-count refill condition rather than silently
correcting it to output count. Disclose the possible quadratic source
copying cost; a source cache or different expansion algorithm is not
part of this baseline outcome.

Transmit one byte per low-level invocation. Foreground append makes one
bounded readiness/start attempt, never a readiness poll. Explicitly arm
TX for nonempty output even when the start sample is unready, closing
the reference's missing-enable liveness path. Account read-clear errors
from that sample once without consuming input or duplicating the IRQ's
retained LSR observation.

### Retain real pending authority and selected checks

One pending write owns its exact VFS grant, offset, total and consumed
source count. Submission acknowledges acceptance; completion proves the
source is resident. Cancellation abandons only the pending remnant and
keeps queued physical bytes.

Preserve bounded metadata, selected spans and preflight before publication.
Initial rejection with no published prefix leaves the request unaccepted.
A rejection after acceptance publishes an explicit grant-error completion,
without pretending to roll back earlier physical output or to have
completed the full write. Structural/backend invariants remain fatal.

Allow all 256 canonical entries and attempt pending-read transfer at
the actual full boundary. Keep TTY01's input-copy failure safety.
Replace historical ID ordering with exact uniqueness among the four
pending/completion slots; released IDs may be reused. Accepted-reply
completion release remains checked.

### Correct the actual client and diagnostic lifetime

VFS must retain its existing bounce page/grant until write collection or
cancellation. Preserve one global asynchronous operation and completion-
notification debt, and use exact cancel-versus-completed handling for
write cleanup. Remove the now-obsolete production physical-writable retry
states rather than carrying compatibility machinery for the old lane.
Do not change VFS's lookup/validation/movement algorithms.

Diagnostic output uses the same FIFO behind already resident bytes.
It retains its snapshot/cursor/storage contract and waits behind an
uncopied VFS remnant, preventing starvation of a writer needing two LF
cells. An uncollected completion alone does not block diagnostics.

### Keep real target evidence

Replace only the invalidated test drain probe with the contract's narrow
test-only queue-empty rendezvous in the existing four guest families.
It adds no production command, buffer, grant or public terminal feature.
Retain final route/resource/THRE-TEMT checks and original input scripts,
diagnostic transcripts and deadlines.

The startup retained-claim fixture may mask sampled THRE in its existing
deferred wrapper to exercise unready-start progress. The eventual PLIC
claim, acknowledgment and ready-race evidence must remain actual hardware.

Keep genuine current Red, independent native work/semantics, original
model budgets and actual linked callback/stack proof. Update current
source/recipe/import/observation ownership with this outcome under
ADR-0123; do not add a historical or metadata-only prerequisite.

## Resources, phase and non-goals

The canonical contract bounds the two rings, reduced terminal/service
state and automatic descriptors. No heap, source snapshot, larger user
stack, relaxed image limit or longer deadline is introduced.
Other services' fixed limits and complete 44-configuration/113-ELF/
ten-observed-scope coverage remain; B13 stays blocked.

This design closes no finding and authorizes no executable design
prototype. Implementation stays pending separate review, Acceptance and
merge. Fresh independent implementation review still precedes its first
permanent code commit.

Non-goals are TTY03 general movement, kernel IRQ/PTE changes, new production
syscalls or terminal drain operations, signals, termios, modem/CTS, multiple
clients, recovery, concurrency, general verification/configuration
frameworks, hosted-CI acceptance, node Q and complete POSIX admission.

## Alternatives

- Keep the linear source lane: preserves FIFO overtaking and
  physical-drain backpressure.
- Copy the entire request into a second staging buffer: changes retained
  grant authority and masks later source failures.
- Fix the `icount` refill condition or optimize LF transport silently:
  substitutes another algorithm before baseline completion.
- Revoke VFS's grant on `SUBMIT_WRITE/OK`: unsafe before deferred copies.
- Keep an invalid-grant production special case for the old drain test:
  makes test convenience a new public behavior.
- Add public `tcdrain`, generic ioctl or telemetry machinery: exceeds the
  current dependency-ready outcome.
- Preserve whole-state validation around each byte: reopens TTY01 rather
  than protecting selected state.

## Design review disposition

Fresh independent read-only GPT-6.1 Sol review inspected the complete
six-document proposal, relevant Accepted contracts, fixed/current source
and exact four-command documentation evidence at Proposed tree
`3b40dd0294f4cdcf44ed7c825c70edebd62da572`.
It reported no substantive design issue remaining, with High confidence.
Targeted reproduction: None.

Acceptance records that design result, not an implemented correction or
finding closure. The separate design merge still precedes implementation.

## References

- [Canonical TTY output/lifetime contract](../architecture/tty-output-and-request-lifetimes.md)
- [Fixed MINIX/current study](../archive/research/minix-tty-output-and-request-lifetimes.md)
- [Selected TTY/raw input](../architecture/selected-tty-input.md)
- [Correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
