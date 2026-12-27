# MINIX TTY Output and Request Lifetimes

## Scope and fixed sources

This study supports TTY02 / B09-F004/F005/F006 after TTY01 #292.
The inspected `micros` base is
`243a998830e36de61ff119384d4b0e30fa6e5e34`, tree
`b90c98dd9e9dbf14fe1bf3394115f7670c0c47ce`.
Its actual predecessors are TTY01 and GRANT03 #264.

The local MINIX checkout at `/Users/alephling/Repo/minix` was verified
read-only at `4db99f4012570a577414fe2a43697b2f239b699e`, with unchanged
tracked source and index. Reference code is evidence, not copied source.
No executable design prototype was authored.

TTY01's raw receive ring, selected checks and per-claim acknowledgment
remain the starting point. TTY03 owns general movement-provider migration.
TTY02 necessarily removes the obsolete linear write/echo representation,
but does not use that removal to claim all B09-F007 movement is corrected.

## Reference mechanisms

| MINIX source | Actual mechanism |
| --- | --- |
| `minix/drivers/tty/tty/arch/earm/rs232.c:23-113` | Separate 40,960-byte input and physical-output rings, with distinct head/tail/count state |
| `rs232.c:202-287` | `rs_write` retains caller, ID, grant, cumulative source count and remaining source bytes; it copies available grant spans and replies only when every source byte has entered resident output |
| `rs232.c:289-310` | `rs_echo` appends one source character at the same physical-output ring head and uses the same output processing and start operation |
| `rs232.c:670-677` | `rs_ostart` sets queued state, samples transmitter readiness once and invokes the one-character transmitter if ready |
| `rs232.c:795-825` | `write_chars` emits one physical byte; empty output signals an event and disables TX interrupts; its nonempty branch compares **input** count with the nominal output-low-water constant |
| `minix/drivers/tty/tty/tty.c:538-581` | One pending write per terminal; source caller/ID/grant/count are retained through blocking output |
| `tty.c:778-815` | Cancellation matches exact caller plus opaque ID. Write cancellation clears the pending remnant but does not call `rs_ocancel` or discard already queued physical bytes |
| `tty.c:901-942` | An event pass processes input, then pending output, repeats if another event arose, then performs final read transfer |
| `tty.c:1012-1171` | Canonical input accepts the 256th ordinary byte; reaching full capacity attempts input transfer immediately, while later bytes are dropped if the queue stays full |
| `tty.c:1241-1275` | Erase echo consists of separate backspace, space and backspace operations, not one atomic three-byte ring reservation |
| `tty.c:1319-1402` | `out_process` processes in-place source bytes and stops at the first translated LF, which overwrites the following unpublished source cell |
| `minix/lib/libchardriver/chardriver.c:129-145,255-260,397-410` | Request IDs are opaque; native cancellation replies to the original data request rather than to a separate `micros` cancellation-control call |

### FIFO and completion are distinct

The output ring contains physical bytes, including CR/LF expansion.
Later echo cannot overtake bytes already resident in that ring. A write
may complete while its physical bytes remain queued; another write can
then fill remaining space. A blocked write retains its grant and source
cursor rather than retaining a second complete source snapshot.

Newline expansion needs two free physical cells and is atomic. The three
erase characters are separate append/start operations. They can be partly
admitted near capacity, and a ready transmitter can free a cell between
those operations. Discarding an entire erase sequence would preserve the
current divergence.

### Preserve the actual refill trigger

The fixed `write_chars` nonempty branch tests:

```text
input count == 10240
```

It does not test output count, nor a transition below an output threshold.
Empty output always signals an event. Receive events and an explicit
accepted read/write also cause an event pass that can retry pending output.

Changing the input-count comparison to the comment's apparent intended
output-count comparison is an algorithm change, not literal baseline
parity. TTY02 must either preserve the actual comparison or explicitly
justify an Accepted exception. It cannot silently repair it.

### Newline-heavy source transport is not linear

`rs_write` first copies a source span into unused output cells.
`out_process` stops at the first LF because expansion overwrites the next
unpublished source byte. Only the consumed source prefix advances the
grant cursor; the remaining source is copied again on the next pass.

For `w` source bytes, all-LF input with adequate ring space can therefore
copy `w + (w-1) + ... + 1` source bytes. Physical enqueue work is linear
in produced bytes, but reference grant transport can be quadratic in `w`.
An attempt with one free cell and a leading LF can copy one byte without
publishing progress. Repeated external events contribute their own
bounded attempted-work term.

This is not permission to call the whole operation linear merely because
`w <= 4096`. Conversely, caching the whole source or prescanning through a
new transport would be a different algorithm/lifetime. General byte/word
movement remains a separate TTY03 concern.

### Failure and readiness adaptations need explicit decisions

The reference returns from `rs_write` after a failed safe-copy without
finishing the pending request. Existing `micros` promises explicit checked
grant failure, not a success-shaped or indefinitely retained request.
A new design must define initial versus late failure, already published
output, and grant release without inventing rollback of transmitted bytes.

The reference start routine only enables TX through a successful
`write_chars` path. A newly queued output stream with TX disabled and an
unready transmitter has no such enable in `rs_ostart`. The NS16550A design
must keep a guaranteed interrupt-enabled route to later progress, while
retaining one bounded readiness sample and no unready THR write. This is
a liveness/safety adaptation to document, not a polling loop or a larger
deadline.

That readiness sample also reads LSR's error bits. The output-start
adaptation must account for the consumed snapshot without reading RHR
or losing an error before the later receive callback.

## Inspected pre-TTY02 `micros` boundaries

### Terminal and UART

`servers/tty/tty_core.h` still contains separate 256-byte echo and
4,096-byte source-write arrays. `micros_tty_output_take` chooses pending LF,
then echo, then older source bytes. A resident write prevents another
accepted write even after its completion is collected.

`servers/tty/tty_uart.c:transmit_available` still fills up to sixteen
physical FIFO slots per cause. TTY01 intentionally left that batching and
output selection with TTY02. Its raw input and acknowledgment boundary are
already implemented and must not be regressed.

The canonical admission still reserves one slot for LF:
ordinary input is dropped at count 255. Foreground input completes a read
only after the raw-span loop, not immediately when canonical capacity is
reached.

### Request and grant lifetime

`tty_service_validate_submit` requires a nonzero ID greater than one
global `last_accepted_request_id`. The service has no pending-write record;
an accepted write is completely copied before its completion is published.
`CANCEL` selects only the pending read.

The existing asynchronous submit/collect split is a required one-threaded
service adaptation. Once IDs become reusable, they still cannot be
ambiguous among live read/write requests and completions because `COLLECT`
and `CANCEL` carry no direction field. Exact active-ID uniqueness is
different from ordering all historical IDs.

The existing read-cancellation control acknowledges cleanup without
discarding canonical input. That differs from MINIX's signal-driven
`tty_icancel`; TTY02 must not silently import signal/flush policy into the
current VFS process-cleanup operation.

### VFS is a mandatory directly dependent client

`servers/vfs/vfs_console.c:publish_console_write` and `retry_tty_write`
currently revoke the TTY grant immediately on `SUBMIT_WRITE/OK`, release
the backend page and enter `TTY_WRITE_WAIT_COMPLETION` with no live TTY
grant. That is valid only while submission proves a complete source copy.

Refillable TTY writes invalidate that premise. VFS must retain the exact
grant and backend page until completion collection or successful
cancellation. Cleanup of an accepted write can no longer assume an
immediate successful `COLLECT`; it needs the same exact cancel-versus-
completion distinction already used for reads.

These are required TTY02 call-site corrections, not VFS01 validation or
VFS03 movement work. The one global asynchronous VFS slot, non-transitive
bounce path, process/reply ownership and cleanup-before-kernel-teardown
boundaries remain.

### Existing drain evidence depends on the removed representation

The TTY test peer, RAMFS test peer and VFS/ELF-spawn test drain paths submit
an invalid-grant one-byte write. In the current representation,
`BUSY` means resident source output still drains; eventual `GRANT` means
that old lane is empty.

A shared FIFO can accept another write while older output remains, and a
full FIFO retains a pending write rather than necessarily returning
`BUSY`. The invalid-grant probe is therefore no longer an emptiness proof.
Adding a production invalid-grant special case solely to preserve that
test would distort the corrected contract.

The existing kernel test finishers separately require an idle route,
claim/completion equality where applicable, zero live grants, sealed
bootstrap and bounded THRE/TEMT drain. They cannot consume a pass marker
before the user-space output queue has actually emptied.

TTY02 must replace the obsolete test probe while preserving those real
finish conditions, original guests/input scripts and deadlines. The
[Accepted contract](../../architecture/tty-output-and-request-lifetimes.md)
uses a narrowly test-only queue-empty rendezvous, absent from ordinary
production images rather than becoming a public terminal feature.

## Work and storage ledger

Let `q <= 256` be canonical input, `r` raw received bytes, `w <= 4096`
requested write-source bytes, `o <= 40960` queued physical output,
`s <= 256` a selected read prefix and `e` explicit device/event attempts.

| Mechanism | Reference/current-correction bound |
| --- | --- |
| Physical FIFO append/pop and exact ID selection | Constant selected metadata per byte/record |
| One low-level TX invocation | At most one THR store, not sixteen |
| Canonical processing including full-queue transfer | Linear in input and actually transferred prefixes, plus checked grant work |
| Pending write physical processing | Linear in consumed source/physical bytes |
| Pending write safe-copy transport | Up to quadratic in `w` under the first-LF stop rule, plus explicit no-progress attempts |
| Complete diagnosis | Retained separately; not an ordinary byte/request population scan |
| Auxiliary state | Existing typed objects and bounded descriptors; no automatic ring or full source clone |

The inspected baseline's checked standalone TTY ELF has 23 mapped image pages plus its
one-page stack. Its retained objects are 9,136-byte service state,
40,976-byte UART state and the unchanged 12,288-byte initialized diagnostic
snapshot owner. The current B09 user-chain bound is 1,456 of 4,096 bytes.
These are feasibility observations, not future acceptance.

One 40,960-byte physical-output ring replaces the old echo/write storage.
The exact new metadata and storage bounds belong in the design contract.
TTY manifest page counts must continue to derive from the checked image;
existing VM/RAMFS/VFS limits, user-stack size, complete 44-configuration/
113-ELF/ten-observed-scope stack coverage and B13 block remain.

## Evidence required by this investigation

Before implementation, actual old behavior can expose FIFO overtaking,
post-collection resident-write `BUSY`, 255/256 admission, lower/reused-ID
rejection and sixteen-byte TX without naming a missing new API.
Extend the existing current TTY work pair rather than adding another
recertification producer.

Green must additionally cover pending grant/cursor lifetime, queued-prefix
cancellation, initial and late copy rejection, read transfer at full
canonical capacity, partial erase/atomic LF, correct event-driven refill,
one-byte callback and start behavior, and VFS grant/page retention and
cleanup races.

Keep the original native model budgets, seeds and independent reference
mechanisms, allowing only the deliberately changed output/admission/ID
semantics to change their observed traces. Same-guest artifact evidence
must establish actual one-byte TX work without replacing the original
hardware, diagnostic, resource, ready-race or physical-drain requirements.
