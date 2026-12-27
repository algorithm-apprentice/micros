# TTY Output and Request Lifetimes

## Status and scope

This is the Accepted TTY02 contract under
[ADR-0146](../adr/0146-tty-output-and-request-lifetimes.md), following
TTY01 #292 and GRANT03 #264. Independent design review is clean.
The separate design is merged as #293. The implementation and current
evidence owners are described below.

Own B09-F004/F005/F006: one physical-output FIFO, refillable writes and
their cancellation/lifetime, full canonical admission, and opaque request
IDs. The [fixed study](../archive/research/minix-tty-output-and-request-lifetimes.md)
owns reference and current-source evidence.

Keep TTY01's raw input, selected validation, successful per-claim
acknowledgment and kernel authority. Do not change kernel IRQ/PTE policy,
signals, termios, raw mode, modem/CTS policy, recovery, concurrency or
public syscall numbering. TTY03 still owns general movement-provider
migration; this task removes obsolete output storage rather than
preserving a redundant self-copy solely for that later task.

## Representation and owners

Keep the existing separate static service and UART objects.

| Owner | State |
| --- | --- |
| Terminal core | Existing canonical input and selected read staging, line counts and saturating receive/input/echo-drop counters |
| UART | Existing raw input ring plus one 40,960-byte physical-output ring, each with independent head/tail/count; initialization and IER/MCR shadows |
| Service | Exact self/VFS endpoints and ownership; one pending read, one pending write and separate read/write completions |
| Existing service I/O context | Grant-copy callback/context plus explicit pointers to the actual UART and bus; no retained cross-process pointer or validation certificate |
| Diagnostic owner | Existing static snapshot, sampled cursor, pending flag and spool offset; no VFS request/completion ownership |

Remove the separate echo ring, linear source-write array/cursor, pending-LF
selection lane and physical-write retry flag. `MICROS_TTY_WRITE_CAPACITY`
continues to bound source request size at 4,096; it no longer denotes a
resident source array. The obsolete separate echo-capacity constant and
core write/output-selection APIs are removed with their callers.

The output ring stores only final physical bytes. All cell values are
valid; inactive cells are neither cleared nor scanned. Metadata checks
require bounded indexes/counts and head equal to tail advanced by count
modulo capacity. The TX-enable shadow agrees with nonempty physical output.
There is no capacity-sized automatic ring or source copy.

The terminal core returns an at-most-three-source-byte echo description
from input processing. Ordinary echo describes one byte, newline describes
one LF, and erase describes three separate backspace/space/backspace bytes.
The UART owner performs physical expansion and FIFO insertion for each
description element. Echo loss never undoes accepted canonical input.
Count dropped physical bytes through the existing saturating echo-drop
counter, including two bytes for a rejected CR/LF expansion.

## Writable spans and reference output processing

The UART owner provides checked operations with these roles:

- `micros_tty_uart_output_span`: borrow the first contiguous free output
  span; return null/zero when full; leave metadata and outputs unchanged
  on failure.
- `micros_tty_uart_commit_output`: process an already copied, nonzero
  source prefix within that span; return consumed source bytes, published
  physical bytes and errors observed by its bounded transmitter-start
  sample.
- `micros_tty_uart_echo`: perform one source-character append through the
  same processing/start mechanism; report zero progress when it cannot
  admit that character.

Null/bus/output arguments are checked first, then current metadata, then
copied-count bounds. A copied count beyond the selected free span is an
argument failure before metadata stores or MMIO. A metadata failure is
not a full/empty observation.

A span is private TTY memory, not grant authority. No receive callback,
output pop, other append or unrelated UART mutation may intervene between
selection, copy and commit. One TTY thread establishes that lifetime;
a newly queued kernel IRQ notification does not mutate either user ring.
The checked kernel copy independently validates the local destination and
remote grant. No physical kernel plan is retained across user operations.

Follow the fixed in-place `out_process` algorithm:

1. Copy no more than free contiguous output cells and remaining source.
2. Process ordinary bytes unchanged.
3. At the first LF, publish CR/LF only when two physical cells are free,
   wrapping at the ring end when necessary, then stop processing this span.
4. If that LF has only one free cell, stop without consuming it.
5. Advance the source cursor only by the consumed prefix. Any copied but
   unpublished suffix remains inactive and is copied again from its grant
   on a later pass.

Do not add a whole-source cache, newline prescan, reverse expansion or
another transport algorithm. The reference's newline-heavy repeated-copy
cost is explicit in the work ledger below. No column tracking, tab
expansion or configurable output mode is added.

Publish byte contents and coherent output head/count before starting
hardware work. Newline admission is atomic as two physical bytes.
Erase's three source characters are independent append/start operations;
partial erase echo at capacity is valid reference behavior.

## One-byte transmission and liveness

Every low-level TX invocation writes at most one THR byte. Remove the
sixteen-byte software fill loop, not the NS16550A hardware FIFO.
The IRQ callback still uses its one IIR and retained first LSR snapshot;
eligible TX for cause `0x06` remains supported.

Each successful foreground output append performs the reference's bounded
start attempt: sample LSR once and transmit one byte only if THRE is set.
There is no poll to manufacture readiness.

Unlike the reference's missing-enable path when this start sample is
unready, `micros` arms TX whenever output is nonempty. Do this before the
bounded start attempt, retaining the enabled route when unready and
disabling TX only after output becomes empty. This explicit liveness
adaptation prevents a newly queued stream from waiting forever for an
interrupt that was never enabled.

A foreground start sample can consume read-clear LSR error bits.
Return those error observations to the owning foreground operation and
account each snapshot once through TTY01's saturating status operation.
Do not read RHR, discard a byte, or run input processing from an output
start attempt. The ordinary IRQ path likewise keeps one accounting of
its retained first sample, not a second TX readiness read.

Preserve the fixed reference's event condition: after a one-byte TX,
empty output signals foreground work; nonempty output signals it when
the **raw input count equals 10,240**. This is not an output-count
low-water test. Receive work and an accepted read/write also cause the
applicable foreground event pass. Do not refill on every ordinary TX
notification merely to improve throughput.

## Pending write and failure lifetime

A pending write retains exact request ID, VFS grant, original offset,
total source count and cumulative consumed source count. While active:

```text
0 <= consumed < total <= 4096
grant != NONE
offset + total does not overflow
```

Inactive request fields are clear. A successful completed write has all
source bytes in resident physical output, not necessarily in the UART
transmitter. Its pending grant fields are cleared and its existing
completion records the original source count.
Each direction's pending request and completion are mutually exclusive.
Inactive completion fields retain the existing clear representation.

Submission keeps envelope/caller/ownership/ID/count/slot precedence.
Probe the complete requested grant extent with the existing zero-length
copy-from check at `offset + total`, before publishing a pending request.
This is bounds admission, not a mapping lease: each actual span copy is
still checked.

Use one bounded automatic candidate for the initial write attempt.
Repeatedly select free spans, copy and publish consumed prefixes until
all source is resident or no progress can be made. Do not retain the
candidate or a borrowed span across return to receive.

| Boundary | Result and retained state |
| --- | --- |
| Invalid initial extent or first copy rejected before any prefix is published | Existing `SUBMIT_WRITE/GRANT`, no accepted ID, pending record, completion or notification |
| Valid request cannot currently publish all source | `SUBMIT_WRITE/OK` acknowledges acceptance only; retain grant/cursor/remnant |
| All source becomes resident during submission | `SUBMIT_WRITE/OK` plus the existing completion-after-reply notification |
| Later copy rejection, or rejection after a published initial prefix | Clear the remaining request/grant and publish `COLLECT/GRANT` with zero transferred count; already queued/transmitted bytes are not rolled back |
| Structural/backend invariant failure | Existing terminal failure, not a retried grant rejection or silent success |

A zero-progress leading LF with one free cell is backpressure, not
failure. The first-LF stop rule never authorizes an unbounded retry loop
without progress in one foreground pass.

The explicit error completion replaces the reference's indefinitely
retained safe-copy failure. It does not claim that a late failed write
has no physical prefix. VFS retains its existing fatal treatment of an
unexpected TTY grant error under its stronger valid-grant lifetime;
complete POSIX short-write/error semantics remain later work.

Successful cancellation matches only an active exact ID, clears its
remaining request/grant state, and keeps every queued physical byte.
It returns the existing `CANCEL/OK` control acknowledgment with zero
count and creates no hidden completion. It does not report a successful
full data write. A completed/uncollected ID returns `CANCEL/REQUEST`,
requiring exact collection instead. Read cancellation keeps its existing
input-preserving cleanup semantics; no signal-driven flush is imported.

## Canonical admission and foreground order

Allow an ordinary byte whenever canonical input count is below 256.
A full unterminated line is valid: current-line length may equal 256.
While full, later bytes including LF are drained/dropped until editing or
transfer frees space.

After each accepted byte that makes canonical count exactly 256, attempt
the existing pending read transfer before processing another raw byte.
Do not repeatedly attempt transfer merely because a dropped byte found an
already full queue. Retain selected staging, successful-copy-before-input-
consumption, rejected-grant preservation and the final line-bounded transfer.

The IRQ sequence is:

```text
one device callback -> successful acknowledgment of this claim
-> status accounting
-> raw/canonical/echo work, including transfers at full canonical capacity
-> applicable pending-write event pass
-> final pending-read completion
-> coalesced completion notification and bounded metadata checks
```

Each published output prefix may perform its bounded start attempt.
Any newer claim queued during foreground work is handled later; TTY01
does not require global route idleness throughout this work.
An accepted read/write may perform the corresponding foreground pass;
an earlier rejected request does not cause unrelated progress.

## Opaque IDs and completion release

Remove `last_accepted_request_id`. IDs remain nonzero 64-bit data.
An ID may be lower than an earlier ID, equal to `UINT64_MAX`, or reused
after its earlier request has been cancelled or collected.

Check exact uniqueness among the pending read, pending write, read
completion and write completion. Reuse while any of those retains the
same ID returns `REQUEST`, because direction-free cancel/collect would
otherwise be ambiguous. This fixed four-slot comparison is not a history
table or monotonic sequence.

Retain ID-zero/duplicate checks before count and grant admission.
An occupied direction's pending/completion slot returns `BUSY`; FIFO
occupancy alone does not reject a new available write slot. No grant or
ID is retained for an unaccepted request.

Completion collection and its accepted-reply release remain separate.
Keep TTY01's metadata, exact discriminator and selected-completion
preflight before clearing a record or action. No reply proof token,
completion queue or multi-client policy is added.

## Directly dependent VFS correction

`SUBMIT_WRITE/OK` no longer proves a complete source copy.
VFS retains its existing backend bounce page and exact TTY read grant
through `TTY_WRITE_WAIT_COMPLETION`, just as it retains a read grant while
waiting for a TTY read. Revoke/free only after successful exact collection
or cancellation. Application write success still requires the complete
submitted source count, not physical drain.

For accepted-write cleanup:

1. Send exact `CANCEL` before revoking the grant.
2. `CANCEL/OK` resolves the pending request; revoke/free and clear it.
3. `CANCEL/REQUEST` requires exact `COLLECT/OK` and the submitted count,
   then revoke/free and enter the existing completion-notice debt.
4. Preserve the original fatal handling of every other result/identity/
   count combination.

The global VFS asynchronous slot prevents submitting another data request
while one is pending or a notification debt remains. FIFO fullness now
produces an accepted pending write, not an unaccepted writable retry.
Remove the obsolete production `TTY_WRITE_WAIT_WRITABLE`, writable-notice
debt and retry path; unexpected `BUSY` from TTY while this client has no
outstanding operation is an invariant failure. Keep completion-notice
debt and the test-only drain wait described below.

Reuse the existing grant/count/page fields; no VFS buffer, queue or
production BSS is added. Its monotonic local request-ID allocator may
remain: that is its own allocation policy, not TTY authority to reject
otherwise free opaque IDs. Do not alter VFS lookup, validation cadence,
filesystem policy or generic movement algorithms.

## Diagnostic output

The diagnostic owner keeps its unchanged snapshot protocol, storage,
sampled cursor and pending-notification rules. It feeds local source
prefixes through the same physical FIFO processing/start mechanism and
advances its spool offset only by consumed source bytes.

Do not consume or create a VFS request/completion for diagnostics.
Defer diagnostic enqueue while a VFS write still has an uncopied remnant;
otherwise a stream of one-byte diagnostics could indefinitely deny the
two cells needed by that writer's next LF. An uncollected write completion
does not block diagnostics. Already queued bytes retain FIFO order.
Snapshot acceptance may still occur while enqueue is deferred, as in
the existing diagnostic contract.

## Required test-only adaptations

The old invalid-grant drain probe is no longer an emptiness proof.
Replace it with one narrowly test-only queue-empty rendezvous in the
existing TTY, RAMFS, VFS and ELF-spawn guest builds. It is absent from
ordinary standalone/production TTY and introduces no production syscall,
terminal drain operation or invalid-grant special case.
Use one compile-only `MICROS_TEST_TTY_OUTPUT_DRAIN=1` definition on the
TTY images of those four existing fixtures, including their metadata and
observed variants. It is not a runtime switch or a production option;
the helper, test-owned latch and handler are absent without that definition.

Use test message `0x0002ff01`, version 1 and one nonzero opaque query ID.
The request has no grant, byte count or pointer authority. Its exact
fixed VFS endpoint and canonical request/reply-token shape are required.
Payload offsets follow the ordinary TTY envelope: version at bytes 0-3,
zero flags at 4-7, query ID at 8-15 and zero bytes 16-47. The reply token
must be nonzero and is used only for this immediate reply.

The test-only response uses `MICROS_TTY_MESSAGE_RESULT` and the existing
result layout: version at 0-3, echoed test request type at 4-7, signed
result at 8-11, zero at 12-15, query ID at 16-23 and zero transferred count
and tail at 24-47. It returns `OK` or `BUSY`; bad version/reserved shape/
zero ID, foreign caller or wrong service phase use the existing
`BAD_VERSION`/`MALFORMED`, `CALLER` or `STATE` classes without arming state.
An impossible reply token remains an invariant, not manufactured reply
authority. Production decoding does not admit this test request type.

One test-owned Boolean may arm an empty notification; no request token,
grant, pointer or source buffer is retained. The query requires ordinary
read/write requests and completions already resolved. `OK` requires an
empty physical FIFO and completed current diagnostic spool; otherwise
`BUSY` arms the existing writable event used by the test wait. An already
armed query stays `BUSY` until the end-of-iteration notification consumes
that latch; a duplicate probe does not create another notification.

Check and clear the armed condition only at the end of the ordinary
foreground iteration, after write refill and diagnostic progress, then
notify exact VFS. Do not signal an intermediate empty FIFO that is
immediately refilled. Keep the existing test VFS drain wait, reporter
authentication, idle route, claim/completion equality, zero grants,
bounded THRE/TEMT check and successful shutdown.

The pre-ready retained-claim fixture must also survive the new start
attempt. Its existing deferred UART wrapper may clear only sampled THRE
for that startup test phase while retaining other observed status bits,
and defer the one TX-enable write as before. This exercises unready-start
liveness while the eventual hardware claim, S11 token, ready acceptance
and explicit completion remain real. Do not change the input script,
diagnostic transcript or deadline to manufacture success.

## Work, resources and acceptance

Keep O(1) queue metadata per byte/slot, one THR write per TX invocation,
and TTY01's selected input/read work. Preserve the reference's first-LF
stop and actual input-count refill condition. Its grant-byte work can be
O(w^2), with explicit event/no-progress attempts; do not present timing
or a fixed 4,096-byte request limit as a linear-work oracle.

Use one additional 40,960-byte output array while deleting the old echo/
source-write arrays. UART state is bounded by 81,952 bytes; terminal state
by 4,672 bytes and complete service state by 5,120 bytes. Echo descriptions
fit eight automatic bytes, output/IRQ effects each fit 32, and an initial
write candidate fits 64. The existing I/O context gains only the two
explicit UART/bus pointers. No automatic ring, full source clone, heap,
cache, validation epoch or generic transaction framework is added.

Keep the existing diagnostic object, one-page user stack, image validation,
derived TTY manifest quotas, other services' fixed limits and all original
deadlines. Require all 44 static configurations, 113 ELFs and ten observed
scopes; B13 remains blocked.

Before production edits, demonstrate real old FIFO/overlap/admission/ID/
batching Red with existing observable APIs and the original successful
TTY guest's actual TX closure. Missing new APIs, broken fakes, hash drift
and timeouts are not those counterexamples.

Extend the existing 31-case TTY pair, preserving every unaffected case
and explicitly updating only superseded expectations. Add full/wrapped
FIFO, leading/multiple LF, partial erase, kick readiness/error accounting,
pending grant/remnant, cancellation, copy-failure, full-input transfer and
opaque-ID cases with independent work bounds. Include a positive complete
diagnostic and ordinary/observed agreement.

Keep original native model seeds, workload counts, scripted steps, draw
mechanisms and final drains. Their expected mechanisms change only for
the accepted output/admission/ID and dependent VFS lifetime corrections;
record actual resulting traces instead of manufacturing old hash equality.
Retain original UART/TTY/RAMFS/VFS/ELF-spawn scenarios, resource and
diagnostic evidence. Prove private drain support absent from production.

Bind actual source/compiler/object/map/image identity, one-byte callback
and start work, complete callback/stack closure and closing inputs through
the existing proof engines. Current scope/primitive/import/recipe upkeep
belongs here under ADR-0123. One sufficient current author plan and fresh
independent implementation review precede the first permanent code commit.

## Current implementation and evidence

The existing UART owns both rings; the canonical core now returns small
echo descriptions, and the service write owner retains the exact grant
cursor. The actual target objects are 81,944 bytes for UART, 4,816 for the
service and the unchanged 12,288 for diagnostics. No ring is automatic.
The private drain latch is one byte in its four fixture TTY images only.

| Evidence owner | Current responsibility |
| --- | --- |
| `tests/host/selected_tty_test.c` and `selected_tty_evidence.py` | The original cases plus FIFO, first-LF, kick/error, partial erase, pending/cancel/failure, full-input and opaque-ID cases: 61 ordinary/observed cases with independent semantics and work bounds |
| Existing UART, service and diagnostic native tests | Exact spans, wrap/full boundaries, refill and grant-error publication, cancellation, diagnostic priority and selected rejection preservation |
| Existing TTY model | Independent physical FIFO and pending-write reference, retaining the original 8,192-step workload, twenty scripted steps, seed/draw mechanisms and complete final drain |
| Existing VFS core/service/model tests | Real retained grant/page ownership, deferred completion, cancellation-before-revoke and completion-notice debt, without the obsolete writable retry |
| `tests/qemu/tty_output_drain.c` and its native tests | Strict no-grant private query, immediate reply, already-armed behavior and one end-of-iteration notification after ordinary requests and diagnostic output resolve |
| `tests/host/tty_target_evidence.py` | Same-guest selected IRQ closure, successful acknowledgment domination, unique nonrepeating THR call and armed single-sample foreground start |
| Existing stack certifier | Actual callback/header/constructor qualifications and private-drain image confinement, including absence from ordinary standalone TTY |
| Existing ELF-spawn resource oracle | Clear pending-write authority and independently empty/bounded output cursors; inactive FIFO bytes are not live resources |

Grant transport observations count actual successful copied bytes, separately
from attempted calls and physical output. The first-LF cases require
`6+4+1`, `4+3+2+1` and `16+...+1` copied bytes, not one source copy or a
candidate-derived linear bound. Native negative controls retain the actual
primitive-site/unit checks and reject altered counts and source placement.

The one-byte final model drain can outlast the original random workload.
Its trace storage is therefore `8192 + 40960 + 2*32 + 1` records: the
unchanged workload, one full physical FIFO, at most one remaining 32-byte
source after expansion, and a final guard. This is test storage, not extra
random work, a shortened drain, a new timeout or an expected trace hash.
Exact resulting traces remain in the implementation PR's author evidence.

The original QEMU TTY, UART, RAMFS, VFS and ELF-spawn scenarios retain their
scripts, diagnostic forwarding, actual retained-ready claim, final
route/resource/THRE-TEMT gates and deadlines. The complete author plan owns
all current configurations and observed scopes. Commands are in the
[build guide](../development/building.md); exact Red/Green, reviewed tree,
complete validation and independent review are recorded in the implementation
PR. TTY03 still owns general movement-provider migration.
