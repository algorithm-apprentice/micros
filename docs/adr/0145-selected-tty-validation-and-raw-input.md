# ADR-0145: Selected TTY Validation and Raw Input

- Status: Accepted
- Date: 2026-11-15
- Refines: ADR-0012, ADR-0047, ADR-0070, ADR-0071, ADR-0080, ADR-0083,
  ADR-0084, ADR-0093, ADR-0095, ADR-0107, ADR-0111, ADR-0119, ADR-0123,
  ADR-0124, ADR-0132, ADR-0133 and ADR-0135
- Supersedes only after Acceptance and separate design merge:
  ADR-0047's ordinary complete terminal/service/UART and IRQ-completion
  validation; its all-IIR runtime drain and error-byte discard; and
  ADR-0012/0047's no-pending completion gate and ADR-0047's
  foreground-before-completion service order

## Context

PM04 #290 is complete. TTY01 owns B09-F001/F002/F003 and has its actual
PLAT02, MEM04, OBJ01, IPC01, BOOT02 and VM01 predecessors.

The [fixed study](../archive/research/minix-selected-tty-input.md) identifies
repeated complete canonical/staging scans in byte, UART, service and
ordinary diagnostic progress. Kernel IRQ dispatch/completion also repeat
whole bootstrap, TTY and root admission.

The current UART has no raw ring. It canonicalizes and echoes each receive
byte, may perform a grant transfer and VFS notification, and only then
completes the claim. Fixed MINIX instead captures into a 40,960-byte raw
ring, reenables its exact IRQ after one device callback and processes
foreground events afterward.

This change must preserve selected safety and startup races, not simply
delete validators or move one syscall past unvalidated data.

## Decision

After independent review, Acceptance and separate merge, implement the
[selected TTY contract](../architecture/selected-tty-input.md).
This phase contains documentation only.

### Separate selected admission from diagnosis

Add terminal, UART and service metadata admission at their existing owners.
Keep all fixed scalar/request/completion checks, selected erase/output
state and complete consumed read-prefix verification. Check prospective
count bounds before mutation. Ordinary operations do not scan unrelated
canonical entries or staged bytes.

Keep the complete validators and their original diagnostic coverage,
startup/ownership gates and independent model calls. Preserve existing
argument/protocol/caller/ID/slot/grant ordering and output initialization.
The ordinary terminal guard in PLAT01 diagnostic progress also becomes
metadata-only; diagnostic protocol, storage, registration and retained
readback are unchanged.

No validation epoch, cached success flag, generic transaction framework or
new index is introduced.

### Restore the fixed raw receive mechanism

Add the reference's 40,960-byte raw input array to the existing static UART
object, with a sixteen-byte scalar header containing identity, IER/MCR and
head/tail/count. The complete object is 40,976 bytes; there is no automatic
copy or second backing array.

Use the exact 30,720 high and 10,240 low watermarks. Drop RTS on reaching
high water and raise it only after a consumed contiguous span leaves fewer
than low-water bytes. DTR and receive/line-status interrupts stay enabled.
Retain the platform's existing MCR bit values rather than importing OMAP
OUT2 or configurable modem/termios policy. This narrowly adds fixed
receive-backpressure mechanism to ADR-0047's former no-flow-control scope.

When full, continue reading hardware but never overwrite retained data.
Expose checked borrowed tail spans and counted consumption through the
UART owner. Inactive raw cells are not a zeroing or validation workload.

### Acknowledge this callback before foreground work

Ordinary drain inspects IIR once, reuses its first LSR snapshot, captures
available receive bytes, reads modem status and performs eligible existing
TX work. Preserve bytes observed with line errors. Count each consumed
error snapshot once, including read-clear status, and report raw drops
through bounded effects and the existing saturating terminal counters.
This is an explicit diagnostic adaptation, not imported redundant LSR reads.

The service requires successful `IRQ_COMPLETE` before applying receive
statistics, canonical processing/echo, grant-backed completion or VFS
notification for that callback. Startup stale-state draining remains its
existing bounded cold operation.

A newer condition may be claimed immediately after completion while
foreground work proceeds. The guarantee is per acknowledged callback,
not global route idleness; no polling, extra completion, masking protocol
or user PLIC mapping is added.

No-data/not-ready observations skip corresponding device work. Unknown
causes and corrupt consumed state remain failures. The existing transmit
batch and selection policy remain with TTY02; delaying creation of RX
echo does not implement a shared physical output FIFO.

### Select the actual kernel owner and device path

Keep captured caller/presence/profile classification and the zero-claim
spurious path. Use actual owner metadata, BOOT02's running or sealed
selector, existing TTY identity/deadline predicates and the existing mapped
device-path inspector. Do not require sealed bootstrap for a valid
owned-but-starting TTY with its retained pre-ready claim.

IRQ-specific preparation and postconditions do not call full bootstrap,
object/endpoint population, TTY runtime or user-root audits. Keep exact
source, route, generation, profile, PLIC/delivery and notification checks.
Retain original state-before-notification publication and fatal,
uncompleted-claim behavior after an irreversible hardware claim.

Cold console commit keeps its full gate at the original pre-phase point,
plus original enabling/postconditions. Diagnostic registration and
conditional diagnostic notification retain their separate owning checks;
readback keeps its already bounded retained-binding path.

No persistent route certificate, new token ABI, PTE decoder, destructive VM
preflight or authority from a borrowed pointer is introduced.

### Keep independent current evidence

Require actual old-byte/queue-scan native Red and original-guest ordinary
IRQ audit/order Red before implementation. New raw-field compile failures,
fake-script exhaustion, source/hash mismatches, panics or timeouts are not
those counterexamples.

Use one required current native ordinary/observed TTY pair, existing
protocol/model/IRQ tests and the original TTY/UART/composed guests.
Observe actual code, not successful authority stubs or wrapper estimates.
Prove exact ring/watermark/overflow and line-error behavior, selected
failure preservation, one-IIR work, per-callback acknowledgment ordering
and positive full diagnostics.

Qualify the actual completion branch and decode/authority prefix in linked
artifacts; cold operations legitimately retain audits. Bind completion
domination and its successful-return guard with existing CFG/source
machinery and native negative-return tests. No new telemetry ABI, second
guest or general C verifier is needed. Fatal work cuts do not shorten
complete stack closure.

## Phase, resources and non-goals

Independent design review is clean and this decision is Accepted.
Implementation remains pending the separate design merge. No code, tests,
models, harnesses, build scaffolding or executable prototypes are authored
here.

Only the 40,960-byte raw array increases production storage; its metadata
uses the previous UART header's padding. IRQ effects fit within 32
automatic bytes. Preserve all existing image/manifest/stack/deadline limits
and complete 44-configuration, 113-ELF, ten-observed-scope evidence, with B13
blocked. Existing artifact headroom is feasibility evidence, not acceptance.

Keep the model's exact seed, 8,192 total steps including twenty scripted
steps, write-specific draws, final drain and trace capacity.

No TTY02 FIFO/backpressure/TX-batch/admission/ID correction, TTY03 movement
or self-copy correction, configurable termios, signals, carrier/CTS policy,
multiple terminals, dynamic routing, recovery, concurrency, diagnostic
protocol change, hosted-CI acceptance, node Q or complete-POSIX claim.

Current source/observation/callback/recipe upkeep belongs here under
ADR-0123. Real Red, focused Green, one sufficient current author plan and
fresh independent implementation review precede permanent implementation
commit and merge; no historical or metadata-only prerequisite is added.

## Alternatives

- Remove validators without selected checks: loses consumed-prefix and
  count/publication safety.
- Retain one full scan per IRQ or diagnostic no-work event: leaves the
  queue-dependent ordinary-path defect.
- Use a smaller convenient ring or an automatic snapshot: loses the fixed
  reference capacity or exceeds the existing user-stack contract.
- Complete before device work: permits the same unhandled level condition
  to retrigger without the required callback.
- Drain all IIR causes before acknowledgment: retains the audited scheduling
  difference instead of the reference callback boundary.
- Require global PLIC idle throughout foreground work: rejects legitimate
  immediate reassertion and invents another synchronization protocol.
- Fix all output/admission policies here: expands into TTY02/TTY03.

## Design review disposition

Fresh independent read-only GPT-6.1 Sol review inspected the complete
six-document proposal, relevant Accepted authority, actual current/fixed
MINIX source and exact four-command documentation evidence at Proposed
tree `dd463c7decbacfdb71c7852d6c4d2ee801b32357`.
It reported no substantive design issue remaining, with High confidence.
Targeted reproduction: None.

Acceptance records the design result, not implemented raw buffering,
selected validation or B09 finding closure. Separate design merge still
precedes implementation.

## References

- [Selected TTY contract](../architecture/selected-tty-input.md)
- [Fixed MINIX/current study](../archive/research/minix-selected-tty-input.md)
- [Original console and IRQ contract](0012-console-and-irq-handoff.md)
- [Original TTY protocol](0047-tty-console-handoff-and-serial-protocol.md)
- [Correction register](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
