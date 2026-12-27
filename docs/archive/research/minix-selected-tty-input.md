# MINIX Selected TTY Validation and Raw Input

## Scope and fixed references

This study supports TTY01 / B09-F001, B09-F002 and B09-F003 after PM04
#290. The inspected `micros` base is
`e499ff4e129d878afa3646619307439b987c2b29`, tree
`e2149a11cf907487305fab6320a0a00458b85f15`.
The local MINIX reference is
`4db99f4012570a577414fe2a43697b2f239b699e`; its tracked source and index
were verified unchanged. Research used actual local source and existing
artifact reports, not executable prototypes.

Actual predecessors are PLAT02 #201, MEM04 #228, OBJ01 #243, IPC01 #251,
BOOT02 #268 and VM01 #272. PM04 is prior preferred work, not another edge.
TTY02 still owns physical-output FIFO/backpressure, transmit batching,
canonical admission and request IDs. TTY03 owns general copy/fill and
accepted-write self-copy.

## Fixed reference mechanisms

| MINIX source | Behavior, authority and algorithm |
| --- | --- |
| `minix/kernel/interrupt.c:116-173` | Mask the selected IRQ, mark each hook active, notify through its handler, and leave it retained until the owning hook is reenabled. |
| `minix/kernel/system/do_irqctl.c:42-52,143-171` | Require the exact hook owner for reenable; validate the recipient endpoint and accumulate a notification bit rather than treating notification count as device state. |
| `minix/drivers/tty/tty/arch/earm/rs232.c:23-55,65-113` | Separate 40,960-byte raw input/output rings; input head, tail, count and RTS state; high watermark 30,720 and low watermark 10,240. |
| `rs232.c:589-602` | Handle the selected device callback, then reenable that exact IRQ before returning to higher-level TTY event processing. |
| `rs232.c:631-668` | Offer a contiguous raw-input tail span to `in_process`, consume only its returned count, wrap at the buffer end, and restart RTS strictly below low water. |
| `rs232.c:730-792` | Read one IIR snapshot, then line status. Capture receive bytes in the raw ring, service modem state and eligible transmit work. Continue reading when the ring is full, without overwriting retained bytes. |
| `minix/drivers/tty/tty/tty.c:157-165,901-940` | Run pending device events before receiving another message; line processing and input transfer are a separate event pass. |
| `tty.c:1012-1171` | Process canonical bytes linearly, including edit/echo, consume discarded canonical bytes, and attempt transfer when the canonical queue fills. Noncanonical backpressure is a different policy. |

The input high-water transition is exact equality after insertion.
`istop` drops RTS; `istart` raises it only after consumption leaves the
count strictly below low water. DTR remains asserted. A peer that ignores
RTS cannot force an overwrite: the driver continues reading and drops
new bytes once capacity is exhausted.

The pinned handler tests IIR receive/transmit bits in one snapshot.
Line-status cause `0x06` can therefore enter both paths when the sampled
LSR permits them. Its receive routine preserves bytes read from RHR even
when reporting errors. The `status` parameter is unused there, and another
LSR read performs overrun accounting. TTY01 does not copy that redundant
read: its explicit diagnostic adaptation accounts for each consumed error
snapshot once, including the first read-clear LSR value, without discarding
the byte.

Dynamic IRQ hooks, multiple UARTs, OMAP register spacing, CTS/carrier,
termios, XON/XOFF and signals remain outside this fixed NS16550A outcome.
The PLIC and exact process/thread/endpoint/root tuple are existing required
platform/isolation adaptations, not reasons to retain high-level work
inside the delivered IRQ callback.

## Current implementation and deficits

### Terminal and service admission

`servers/tty/tty_core.c:298-400` checks scalar state, scans all active
canonical entries, reconstructs completed/current-line counts and compares
the staged prefix. Its eight ordinary mutators call that complete
validator, including receive/error/output byte operations.

`tty_uart.c` nests terminal validation in UART validation, effect
application and drain entry/exit. Receive and transmit helpers invoke
those layers for individual bytes. `tty_service_validate.c` adds fixed
pending/completion shape checks but calls the same complete terminal scan.
Read, write, cancel, collect and reply paths repeatedly invoke it.

There is another current caller absent from the original audit snapshot:
PLAT01's `tty_diagnostic.c:micros_tty_diagnostic_progress` validates the
complete terminal before its no-work fast path. The service calls this
after every ordinary event. Removing only the older UART/service calls
would retain a queue scan per event.

The fixed service slots themselves are bounded metadata: one pending read
and two completions. They do not require a new index or transaction
framework. Read staging/commit still needs the selected input prefix;
erase needs its actual tail; output needs its selected source/cursor.
Those consumed checks cannot disappear with the full scan.
In particular, reply commit currently diagnoses service state after its
release stores; the replacement must preflight the consumed scalar state,
release discriminator and completion before mutation rather than retaining
that late failure boundary.

### Raw input and IRQ ordering

Current `micros_tty_uart_state` has only an initialization word and IER
shadow, occupying 16 bytes. It has no raw ring or watermark state.
`receive_available` immediately performs canonical processing and echo.
`handle_line_status` counts and discards a received error byte.
`micros_tty_uart_drain` loops over up to 256 IIR causes.

`tty_service.c:handle_irq` then completes a pending grant-backed read and
notifies VFS before calling `micros_tty_control_irq_complete`.
Thus the delivered claim explicitly covers canonical scans, echo, checked
grant transfer and IPC notification.

The new ordering must be stated per handled claim. After successful
completion, a later UART condition can immediately be claimed while TTY
is executing foreground work. MINIX reenable has the same asynchronous
possibility. Requiring the global route to stay `IDLE` throughout every
subsequent grant or line operation would be incorrect and would encourage
new polling or masking. The required guarantee is acknowledgment of this
callback's claim before its foreground work begins.

### Kernel dispatch and completion

`kernel/tty/tty_interrupt.c:micros_tty_interrupt_dispatch` performs:

```text
claim -> full bootstrap/TTY/root checks -> claim-state commit
-> notification prepare/commit -> full TTY recheck
```

`tty_control_syscall.c` runs a common complete bootstrap/TTY/root gate
before deciding between console commit and IRQ completion. Completion
then repeats the full TTY validator after its PLIC/state stores.
The one-shot console commit is a legitimate cold boundary; treating its
full checks as an ordinary completion prerequisite is not.

The existing providers already supply the needed replacement:

| Provider | Reusable current contract |
| --- | --- |
| `micros_bootstrap_control_select_service` | Indexed selected relation during `RUNNING`, including `STARTING` or `READY` shape |
| `micros_bootstrap_control_select_sealed_service` | Exact ready-service relation after sealing |
| Existing object/scheduler and endpoint metadata leaves | Bounds and selected identities without population audits |
| Existing TTY live-binding/phase predicates | Exact manifest tuple, scheduler assignment, ownership and retained readiness deadline |
| `micros_user_address_space_inspect_bootstrap_tty_uart(..., true)` | Actual three-level selected device path and typed owners, accepting an active mapped TTY root |
| Existing PLIC validate/claim/complete operations | Fixed-register checks and ordering, not a population audit |
| IPC01 notification preparation/commit | Selected recipient and consumed scheduler/queue effects |

The mapping inspector's `mapped == false` branch requires an inactive
root; the existing `true` branch does not. It performs selected binding
and path checks without the complete root certificate. No new mapping
API, PTE decoder, persistent validated flag or borrowed VM-current-root
assumption is needed.

TTY can own its UART and receive a retained IRQ before `READY_ACK`.
A selector that always requires sealed bootstrap or ready TTY would break
the existing retained-claim readiness race. Running/starting and
running/ready/sealed/ready cases require distinct admission.

Keep the diagnostic boundaries precise. Kernel diagnostic **registration**
retains its complete bootstrap/TTY/root checks. Readback uses its existing
retained physical bindings, not another complete root walk. Pending
diagnostic notification has its own full TTY check and an actual no-pending
early return. These are separate diagnostic work, not zero-cost IRQ work.
TTY01 changes only the ordinary terminal guard in user diagnostic progress.

## Data, work and storage mapping

Use one 40,960-byte raw ring inside the existing static UART object.
The old padding accommodates a modem-control shadow and three 16-bit
indexes/counts: a 16-byte scalar header plus 40,960 byte cells, 40,976 bytes
total. There is no second ring copy or capacity-sized automatic plan.
All raw byte values are valid; inactive cells need not be cleared or scanned.

The IRQ result carries bounded scalar writable/error/drop effects.
Foreground processing applies saturating statistics and consumes contiguous
raw spans only after successful acknowledgment. Canonical input remains the
existing separate 256-entry flagged queue.

Let `R` be received hardware bytes, `T <= 16` the currently admitted transmit
batch, `N` raw bytes processed, and `S <= 256` the selected staged/read prefix.

| Boundary | Required work |
| --- | --- |
| Raw push, span selection/consume and watermark update | Constant per byte/span; no ring-capacity scan |
| One ordinary IRQ callback | One IIR read, actual LSR/RHR work, one modem observation and currently bounded TX work: `O(R + T)` |
| Foreground canonical input | `O(N)` selected byte operations, not `O(N * (q + s))` |
| Read stage/discard/commit | `O(S)` consumed-prefix checks/movement with preflight before stores |
| Ordinary service/UART metadata | Constant scalar/slot checks |
| Kernel dispatch/completion | Selected role/identity/notification work and one mapped-device path, including inherited active geometry; no object/endpoint/root population audit |
| Complete terminal diagnostics | Retain `O(q + s)` and original corruption detection |

There is no cross-call amortization or hidden larger algorithm. Auxiliary
storage is scalar or existing bounded prefix/output state. A receive stream
may keep hardware work busy; the design does not manufacture a real-time
bound independent of received bytes or claim lossless input from a peer
that ignores flow control.

The current standalone TTY ELF has twelve mapped image pages plus its
one-page stack. Existing B09 stack evidence bounds its user chain at
1,456 of 4,096 bytes. These are baseline observations, not promised future
certificates. The added raw ring is static storage, not a user-stack array.
Existing image/manifest limits, the complete 44-configuration/113-ELF/
ten-observed-scope stack gate and B13 block remain.

## Staged boundaries and evidence

TTY01 preserves echo-first selection among already queued bytes, the
resident write lane and retry/completion policy, sixteen-byte transmit
batches, the reserved newline slot and globally increasing request IDs.
Deferring creation of new RX echo until after acknowledgment necessarily
changes its timing; that does not implement TTY02's shared physical FIFO.
Canonical full-queue transfer/admission remains TTY02. Raw capacity alone
does not promise that all bytes survive later canonical overflow.

The current mixed model performs **8,192 total steps**, including its first
twenty scripted steps, followed by its original final output drain.
Keep seed `0x4d4943524f535454`, outer/per-write draws and trace capacity;
do not mistakenly add or subtract a second 8,192-step sequence.
Extend its reference and bus with explicit capture/acknowledgment/event
observations without predicting from production-private state.

Existing native IRQ/control tests are ordered protocol tests with explicit
hardware/owner doubles. They cannot be relabelled as measured complete
kernel work. New native work must execute actual terminal/UART/service
owners and observe their real primitives; actual linked IRQ/command
closure supplies the no-world-audit kernel bound.

Use the original TTY guest, its retained-claim readiness race and
claim/completion hooks, UART component, and composed integrations.
Native phase tests plus source-qualified linked acknowledgment domination
prove ordering without a new telemetry ABI or a second guest. Whole
kernel operation-14 reachability cannot simply ban full validators:
cold console commit and diagnostic registration legitimately retain them.
The completion branch and its shared decode/authority prefix need their
own exact source/machine qualification.

## Difference classification

| Dimension | TTY01 disposition | Classification |
| --- | --- | --- |
| Raw ring, contiguous spans, exact watermarks and no overwrite | Reproduce the fixed receive mechanism | Baseline parity |
| One IIR snapshot and reenable before foreground work | Reproduce per-callback ordering | Baseline parity |
| Fixed NS16550A/PLIC and distinct generation-safe owners | Retain the accepted platform/isolation mechanism | Required adaptation |
| RTS output values | Preserve QEMU's existing DTR/RTS bits; do not import OMAP OUT2/register spacing or modem policy | Required adaptation |
| Read-clear error observations and saturated statistics | Count each observed status once and retain the received byte; report raw drops without changing wire behavior | Compatible extension |
| Selected corruption/metadata and complete diagnostics | Validate consumed state without repeated population scans | Compatible extension |
| Output FIFO/batching, canonical admission, opaque IDs and byte movement | Remain with TTY02/TTY03 and their existing finding ownership | Staged substitution |
| Per-byte full scans, whole-system IRQ gates, no raw buffer and pre-acknowledgment line/grant work | Correct only through the separately reviewed implementation | Divergence requiring correction |

The [canonical TTY01 contract](../../architecture/selected-tty-input.md)
owns exact interfaces, transitions, failure boundaries and acceptance.
