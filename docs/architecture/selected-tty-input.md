# Selected TTY Validation and Raw Input

## Status, outcome and dependencies

This is the Accepted TTY01 contract under
[ADR-0145](../adr/0145-selected-tty-validation-and-raw-input.md).
The current implementation follows separately reviewed and merged design
#291. The implementation and evidence owners are recorded below; design
alone closes no finding.

Own B09-F001/F002/F003: remove ordinary terminal/IRQ population audits,
restore the raw receive ring and acknowledge the handled device callback
before its foreground line/grant/notification work.
Actual merged predecessors are PLAT02, MEM04, OBJ01, IPC01, BOOT02 and VM01.
PM04 #290 is preceding preferred work, not an added edge.

The [fixed study](../research/minix-selected-tty-input.md) owns reference
and current-source evidence. TTY02 retains output FIFO/backpressure,
sixteen-byte transmit batching, canonical full-queue admission/transfer
and request-ID policy. TTY03 retains byte movement and write self-copy.
This is not complete TTY/POSIX certification.

## Selected terminal and service admission

### Metadata is not a population audit

Add `micros_tty_state_validate_metadata` in the existing terminal owner.
It checks initialization, ring indexes/counts, staged/read/write bounds,
resident-write/LF/retry relationships and transmit-enable agreement without
reading canonical entries or staging bytes.

Include the scalar relationships consumed by mutation: current-line and
completed-line counts fit the input count, empty input has neither, an
input queue with no completed line is its current line, and a staged
prefix fits before the current incomplete suffix. Check prospective count
increments/decrements before stores, not only current bounds.
Do not reconstruct exact line counts from the whole queue in this helper.

Retain `micros_tty_state_validate` as complete diagnosis. Reuse metadata
admission, then keep the original entry-flag, exact line-count and staged-
prefix checks. Inactive raw/input/echo bytes do not become new invariants.

Add `micros_tty_service_validate_metadata` by retaining all existing fixed
pending-read/completion/endpoint/ID/ownership shape checks and using
terminal metadata rather than its complete queue scan. One pending read
and two completion slots are fixed protocol metadata, not a population.
Complete service validation still adds complete terminal diagnosis.

Add `micros_tty_uart_validate_metadata` for UART/raw-ring/IER agreement
and terminal metadata. Complete UART validation still includes complete
terminal diagnosis.

### Keep the operation's consumed proof

Replace the ordinary full calls, not their real preconditions:

| Operation | Selected proof before mutation |
| --- | --- |
| Receive | Metadata and selected append slot; erase additionally checks the actual incomplete tail, excludes an EOL/staged prefix and checks decrements before clearing it |
| Error/drop accounting | Metadata and saturating counter arithmetic only |
| Read stage | Nonempty completed-line metadata, then only the requested prefix through its first EOL; validate every consumed flag before copying or publishing staging |
| Read discard/commit | Exact staged length, selected prefix flags/bytes, no EOL before the last staged entry, and valid post-consumption counts; preflight the whole selected prefix before clearing entries |
| Write accept/arm retry | Original argument/busy order, metadata and write/echo publication footprint; retain the existing copy and supported same-array case |
| Output take | Metadata, actual echo/write/LF source and post-decrement/reuse state; no unrelated input/staging scan |
| Service request/reply/completion | Existing envelope/caller/phase/ID/slot/grant order plus fixed metadata and the selected terminal operation |
| Diagnostic progress | Existing diagnostic-object checks plus terminal metadata, including the no-work path |

Read stage may stop at the requested count before an unvisited EOL.
The maintained completed-line count supplies readiness, as in the
reference; unrelated continuation corruption remains complete-diagnostic
scope. If the operation reaches the end of all input without its required
EOL, it has consumed the inconsistency and must reject before publication.
Read commit/discard must not accept a mismatched staged prefix.
Discard still clears only the staging length, preserving input and staging
bytes. Commit clears only its consumed input entries, advances the existing
head/count and resets the staging length; inactive staging bytes remain.

Reply commit must preflight fixed service metadata and its exact
`NONE`/`READ`/`WRITE` release discriminator and selected completion before
clearing a record or action. An unknown discriminator is not a write-release
alias. Actual kernel reply acceptance remains the existing caller's
responsibility; no new proof token is introduced.

Every independently callable core operation remains checked and preserves
its existing failure/output contract. Service APIs retain their deliberate
action clearing and `*notification = 0` initialization; do not falsely
promise unchanged output bytes where the current interface initializes them.
Do not move metadata checks ahead of an existing returning malformed,
foreign-caller, phase, ID or grant error.

Keep complete UART initialization, service ownership commit, explicit
diagnostics/models and the startup retained-IRQ fixture as cold boundaries.
Remove ordinary complete checks in UART effects/drain, service transitions,
`handle_irq` and `micros_tty_diagnostic_progress`. Kernel diagnostic reader
registration/notification and bounded retained-binding readback remain
their existing separate contracts.

## Raw receive state

Extend the existing static `micros_tty_uart_state`, not terminal or service
state, with this fixed layout:

```text
uint64 initialization identity
uint8  interrupt-enable shadow
uint8  modem-control shadow
uint16 raw head
uint16 raw tail
uint16 raw count
uint8  raw input[40960]
```

The scalar header is sixteen bytes and the whole object is 40,976 bytes.
It replaces the current sixteen-byte UART object, adding exactly 40,960
production bytes. No second ring, automatic ring clone, epoch, cached
validation flag or dynamically allocated object is added.

Indexes are below 40,960; count is at most that capacity; head equals tail
advanced by count modulo capacity. All raw bytes are valid data. Inactive
cells may retain old bytes and are neither cleared nor scanned. Initialization
sets metadata before readiness; each insertion writes its cell before
publishing head/count. Full input drops newly read bytes without overwrite.

Use the fixed reference watermarks:

```text
high = 30720
low  = 10240
```

MCR retains DTR. Initial/ready value is `DTR | RTS` (`0x03`); stopped value
is DTR alone (`0x01`). Do not import OMAP OUT2 or new CTS/carrier/termios
policy. An insertion that exactly reaches high water drops RTS once.
After consuming a contiguous span, raise RTS only if stopped and the new
count is strictly below low water. At low water it stays stopped.
Between thresholds either history-consistent state is valid.
Receive-data and line-status IER bits stay enabled even when RTS is low.

Two checked UART-owner interfaces expose this algorithm:

- `micros_tty_uart_input_span`: validate UART/raw metadata, return the first
  contiguous tail span, or null/zero for empty input; failure preserves
  outputs and state.
- `micros_tty_uart_consume_input`: validate metadata/bus and a count no larger
  than that contiguous span, then advance tail/count and apply the exact
  low-water transition. Zero consumes nothing; invalid count is `ARGUMENT`
  before any store or MMIO.

The span is borrowed only until its matching consumption. No receive,
new device callback or unrelated raw-owner mutation may intervene.
Single-threaded TTY and kernel-only notification queuing establish that
protected user-space lifetime; this is not a cross-process pointer or
future concurrency guarantee.

## One device callback, then foreground processing

Keep `micros_tty_uart_drain` as the checked current entry, but change its
ordinary meaning from all-cause drain to one IIR-snapshot callback.
Initialization alone retains its existing bounded stale-state drain.

The callback:

1. Validates arguments and selected UART/terminal metadata before MMIO.
2. Reads IIR exactly once. No-pending returns zero effects. Unknown encoded
   causes remain invariant failures; the supported causes are modem, TX,
   receive, line status and receive timeout.
3. For a supported pending cause, reads LSR once and retains that snapshot.
   Receive-bit causes consume available RHR bytes, using the first snapshot
   before subsequent LSR reads. No-data is a valid raced observation.
4. Counts each observed LSR error snapshot once and still retains the byte
   read from RHR. Raw-full input continues hardware reads but records drops.
   No canonical input, echo or client operation is performed here.
5. Reads modem status once without adding modem policy. For the snapshot's
   transmit bit, sampled THRE and pending output, performs the existing
   at-most-sixteen-byte TX operation. This includes the reference's eligible
   TX path for line-status cause `0x06`; no second IIR poll is introduced.
6. Publishes only bounded scalar effects: writable, receive errors and raw
   drops. Metadata/argument rejection has no effects; after MMIO, an
   invariant failure is terminal and cannot promise hardware rollback.

No-data/not-ready conditions skip the corresponding work, rather than
inventing data or polling for readiness. Unknown causes and corrupted
consumed metadata are not converted to success. The unchanged output
selection still prioritizes already queued echo and pending LF; new RX
echo does not exist until foreground processing.

`handle_irq` has the following mandatory order:

```text
one device callback
-> successful IRQ_COMPLETE for this delivered notification
-> saturating receive-error/raw-drop accounting
-> contiguous raw spans through checked canonical-byte/effect operations
-> consume each completed raw span and update RTS
-> pending-read completion and writable/completion notification
-> bounded final metadata checks
```

Add `micros_tty_record_receive_status(state, errors, drops)` as a bounded
terminal-owner counter operation. Existing single-error recording delegates
with `(1, 0)` and retains its interface. Counters remain saturating;
input-drop accounting now also includes raw-full loss. No extra persistent
counter or diagnostic wire field is needed.

Foreground input uses the current canonical policy. It consumes ignored
or canonically dropped bytes just as the current canonical operation does.
It does not introduce TTY02's full-queue transfer callback, new admission
policy or a physical output FIFO. Failure of a later checked foreground
step is fatal to the service, not a recoverable partially processed IRQ.
Each individual checked core operation keeps its own preflight boundary.

The guarantee is **per acknowledged callback**, not global route idleness.
A newer source may be claimed immediately after completion and wait as a
coalesced notification during foreground work. Do not add a global-IDLE
requirement, notification-count inference, repeated completion, source
masking or user PLIC access to prevent that legitimate race.

Diagnostic-only events complete no IRQ. Combined IRQ/diagnostic delivery
handles this IRQ sequence first, then retains PLAT01 diagnostic progress.

## Selected kernel IRQ owner

Keep operation-14 decode/captured caller/presence/profile classification,
including impossible-caller `INVARIANT` versus non-owner `UNAUTHORIZED`.
Do not use a data pointer or a user-supplied validated Boolean as authority.

Add `micros_tty_handoff_runtime_validate_selected` in the existing handoff
validation owner. It uses actual authoritative context and:

- admits existing object/scheduler and endpoint registry metadata;
- requires the actual bound bootstrap object and fixed TTY identity;
- uses BOOT02's running selector during `RUNNING` and sealed selector during
  `SEALED`, never a whole bootstrap audit;
- retains exact manifest, process/thread/endpoint/root/profile, scheduler,
  console/route and readiness-deadline relations through the existing TTY
  predicates; and
- preserves `OWNED` with a still-starting TTY and retained claim before
  readiness, as well as ready TTY during running or sealed bootstrap.

No IRQ requires the interrupted process to be TTY. The recipient remains
the independently resolved exact TTY thread/endpoint. Keep the checked
one-hart policy without equating process, thread, service and hart indexes.
Selections are borrowed only for this SIE-clear kernel operation.

For the IRQ path, replace complete UART-root validation with existing
`micros_user_address_space_inspect_bootstrap_tty_uart(process, root, true)`.
Its exact selected path, table owners, device permissions and active-root
support remain unchanged. Do not cache a mapping certificate, call a
destructive VM preflight or clone PTE interpretation in TTY.

### Claim and completion

Preserve claim ordering:

```text
PLIC claim
-> zero: existing spurious result without selecting a TTY owner
-> nonzero: exact source/selected owner/route/PTE/PLIC checks
-> existing claim-state commit
-> existing IPC notification prepare/commit
-> local planned-route and fixed hardware postconditions
```

Wrong source or a failure after a hardware claim is fatal and leaves it
uncompleted. Preserve the existing claim-state publication before
notification and its diagnostic state on notification failure.
That unavoidable hardware boundary is not a recoverable transaction.

For `IRQ_COMPLETE`, keep argument and authority order, then selected
agreement, exact phase/source and scalar tuple checks, existing PLIC
completion and handoff-state commit. Duplicate/early/wrong-source results
remain unchanged. The postcondition checks the planned route/source and
unchanged delivery flags; it does not redo the population/root audit or
obtain another mapping lease.

Move the existing common **complete** gate into the cold console-COMMIT
branch at its original position before phase/tuple preparation.
Preserve that branch's full pre/post validation and SEIE/STIE/SIE ordering.
Diagnostic commands keep their existing dispatch and authority. Their full
registration or conditional notification work is not claimed as zero-cost
IRQ work; readback retains its current bounded physical bindings.

## Failure and diagnostic scope

Selected operations reject consumed invalid bounds, flags, indexes,
backlinks, staged bytes, count arithmetic, IER/MCR history, identities and
write targets before their software mutation. They do not audit unrelated
queue tails, unused slots or global object/root populations.
Complete diagnostics retain rejection of the same unconsumed corruption.

Preserve existing argument, protocol, caller, phase, ID, busy, grant and
reply-acceptance rules except the explicitly changed UART callback/error
behavior. Do not remove, repair or silently ignore malformed state.
Do not introduce fallible validation after an already accepted normal
prevalidated commit; terminal hardware/IRQ failure remains explicit.

## Work, storage and acceptance

Metadata checks are bounded scalar work. One callback performs one IIR
read and `O(R + T)` actual device work; foreground performs `O(N)` selected
canonical operations. Prefix staging/verification/commit is `O(S)`, with
`S <= 256`. There is no `R * (q + s)` or `T * (q + s)` validation term.
Kernel IRQ-specific work uses selected owner/notification checks and one
device path, with inherited active-geometry costs disclosed separately.

Only the 40,960-byte raw backing array grows production storage.
Its UART header remains sixteen bytes; IRQ effects fit within 32 automatic
bytes. Keep service, diagnostic, canonical and physical-write buffers and
all existing stack/image/manifest/deadline limits. No automatic raw-ring
snapshot is allowed. Preserve all 44 static configurations, 113 ELFs, ten
observed scopes and the explicit future B13 block.

### Native evidence

Add one current ordinary/observed TTY work pair to complete `test-unit`,
using actual terminal/UART/service code and the existing source/subset
materialization and EV02 collector. This is new required evidence, not
another recertification command or duplicate of every existing unit case.
Bind the actual `handle_irq` phase orchestration through the existing
current-source test-only facade pattern if native hardware adaptation is
needed; do not rewrite its algorithm as a test oracle.

Require genuine old-runtime Red for:

- full-validator work and queue-length dependence in receive, transmit,
  effects, requests and ordinary diagnostic no-work progress;
- canonical/echo/grant/notification effects before acknowledgment;
- multiple IIR reads in one callback; and
- loss of line-error bytes that the reference retains.

An old code build need not mention a new raw-ring field to demonstrate
those failures. Missing APIs, compiler errors, strict fake-read-script
exhaustion, panics or host timeout are not the intended Red.

Green additionally proves raw-ring wrap/full/no-overwrite, exact high/low
crossings, ignored RTS, empty spans, selected corruption/unchanged failures,
late invalid read-prefix rejection before stores, prospective count bounds,
and correct same-callback versus newer-claim ordering.
Native actual metadata/byte/ring observations must remain independent of
expected counts and absent from ordinary products. Full diagnostics need
positive controls; uninstrumented hardware/authority doubles cannot be
called measured kernel auditors.

Keep all original TTY/IRQ/control/grant/diagnostic cases. The independent
model retains its seed, 8,192 total steps including the first twenty
scripted steps, original extra write draws, final drain and trace capacity.
Add reference raw/phase observations without production-private prediction.

### Actual target and publication gates

Retain `test-qemu-tty`, its original input script, readiness-retained-claim
race, diagnostic transcript, physical drain and claim/completion equality.
Keep the original UART component and VFS/ELF-spawn integrations.
No new guest, ordinary polling mode or production telemetry ABI is needed.

On the same actual TTY guest artifacts, prove the IRQ dispatch and selected
completion closure cannot reach ordinary complete auditors. Qualify the
actual operation-14 completion branch and its decode/authority prefix:
the whole facade also contains legitimately complete cold operations, so
an unqualified graph cut or a renamed validator is insufficient.

Prove that the actual completion call dominates foreground input/read/
notification work. Bind its successful-return guard to the current source
and native negative-return phase test, and retain actual object/linked CFG
and dependency checks. This is a narrow use of existing proof engines,
not a general C verifier or an assumption that every later hardware claim
has disappeared. Only qualified nonreturning fatal tails may end the
ordinary-work graph; complete stack proof keeps all live/fatal frames.

Before runtime changes, the original successful guest must expose the old
ordinary audit/order counterexample. Preserve exact source/compiler/object/
map/image and closing-input identity. Then obtain focused Green, one
sufficient current author plan and fresh independent implementation review
before the first permanent code commit.

TTY01 does not change TTY02/TTY03 policy, PLAT02 fatal behavior, diagnostic
protocol/storage, public wire commands, VM policy, recovery, concurrency,
hosted-CI acceptance, node Q or complete POSIX admission. Current metadata
and source/proof upkeep belongs in this outcome under ADR-0123.

## Current implementation and evidence

The existing terminal, UART and service owners implement the metadata,
consumed-prefix and per-callback rules above. The raw-span interfaces are:

```c
enum micros_tty_uart_error micros_tty_uart_input_span(
    const struct micros_tty_uart_state *uart,
    const uint8_t **bytes,
    size_t *count
);

enum micros_tty_uart_error micros_tty_uart_consume_input(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    size_t count
);
```

Their admission uses the UART owner's scalar state; borrowing a span does
not validate or mutate terminal state. `handle_irq` owns the protected
span/foreground/consumption sequence. The kernel handoff validator reuses
the running/sealed bootstrap selectors, scheduler/endpoint metadata and
existing live-binding predicates. IRQ dispatch and completion use the
existing mapped-device inspector; cold COMMIT and diagnostic owners keep
their complete checks.

| Evidence owner | Current responsibility |
| --- | --- |
| `tests/host/selected_tty_test.c` and `selected_tty_evidence.py` | One 31-case ordinary/observed pair covering actual selected core/service/IRQ work, failed acknowledgment, immediate reassertion, error-byte retention, raw-span/watermark/drop work and reply-release preservation |
| `selected_tty_source.py`, `native_observations.json` and `tools/generate_selected_tty_fixture.py` | Nine actual C inputs, the explicit real `notify_vfs`/`handle_irq` subset, complete unit-weight primitive placement, passive generation and closing input/product identity |
| Existing core/UART/service and kernel IRQ/control tests | Consumed-prefix preflight, ring wrap/full/no-overwrite, exact high/low transitions, raced observations, selected owner/deadline/generation checks and original protocol/error ordering |
| Existing `tty_model_*` owners | Original random/scripted workload and independent reference, with explicit raw capture, acknowledgment and foreground phases; grant callbacks reject pre-acknowledgment access |
| `tty_target_evidence.py` and the existing `tty-bootstrap-command` scope | Same successful guest's actual linked IRQ/completion closure, qualified cold dispatch exclusion, successful acknowledgment guard and machine domination |
| Existing stack owners | Complete ordinary/metadata/observed image and stack closure, including the new static UART object and unchanged budgets |

The model retains the original seed, 8,192-step workload and final drain.
Its observed report remains `steps=8194 trace=0xd962296c803b3115`, matching
the preceding implementation rather than defining a new expected result.
The native pair's work oracle comes from the contract, not that trace.
Explicit complete terminal diagnosis remains a positive measured control.
Shared address-space, release and grant native fixtures retain their
original cases and use the actual running/sealed bootstrap selector
definitions needed by the new TTY owner; no authority-success stub is added.

The [build guide](../development/building.md) owns commands. Exact Red,
current Green, complete author evidence and independent implementation
review belong to the implementation PR; one final planner result supplies
the affected-unit evidence. TTY02/TTY03 and complete TTY/POSIX admission
remain separate outcomes.
