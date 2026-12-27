# Checked Stack-Bound Evidence

## Status, outcome, and non-goals

EV03 is the stack-evidence foundation following merged EV02 #179.
This Accepted contract supplies the implementation boundary for B14-F003
under [ADR-0084](../adr/0084-checked-stack-bound-evidence.md).
The fixed-reference mapping is in
[the MINIX study](../archive/research/minix-stack-bound-evidence.md).

The outcome is a fail-closed static stack certificate plus authenticated
target high-water observations for the ten current B01-B12 path families.
It installs mandatory future B13 admission without claiming production
init/shell already exists.

Designs #180, #181, and #182 are merged. The later uncommitted implementation
closed the fatal-call cycle through the finite qualification below, then
rejected an observed VM service stack bound of 4,240 bytes against 4,096.
It was preserved and abandoned before the separate
[Accepted ADR-0087](../adr/0087-phase-bounded-vm-load-temporaries.md) merge
as #183. The restarted implementation #184 is separately reviewed and merged
as `4668f47bafd9fe6f9e4791fe104a511c499547e6`.
The [measured evidence](../research/vm-load-temporary-stack-evidence.md)
does not certify the abandoned implementation.
The [EV04 acceptance record](../research/evidence-foundations-recertification.md)
re-certifies the merged infrastructure and preserves its current/future scope.

Non-goals are runtime algorithm changes, larger stacks, new allocation or
guard-page policy, storage promotion, general recursion proofs, LTO,
SMP, fault recovery, profiling in production, telemetry IPC, node-Q code,
and later POSIX features.

The sole production exception is the phase-bounded temporary lifetime
described below. No other runtime correction is admitted within EV03.

## Current path and scenario register

Each row requires a static certificate and nonempty target evidence. The
existing workflow names below retain their original semantics; their
separate observation variants now feed the explicit aggregate stack gate.
Current admission still requires the complete same-candidate run and review.

| Gap | Current path family | Observation scenario | Stack owners |
| --- | --- | --- | --- |
| B03-E006 | Object, queue, checked scheduler return, completion, idle | `test-qemu-scheduler` | Thread supervisor and hart primary/idle |
| B04-E006 | Immediate/blocked IPC, reply/receive, notification, close, syscall | `test-qemu-ipc-syscall` | Thread supervisor and user callers |
| B05-E006 | Grant syscall, checked copy, context and nested validation | `test-qemu-grant-syscall` | Thread supervisor and user callers |
| B06-E005 | Bootstrap operation 11, readiness, IPC and scheduler | `test-qemu-bootstrap-launcher` | Boot, thread supervisor, launcher/probe user |
| B07-E005 | VM import, load/freeze, scratch and kernel validation | `test-qemu-vm-scratch-preemption` | VM user, thread supervisor and idle |
| B08-E006 | PM coordinator, prepare/abort, activation, exit/wait | `test-qemu-pm-service` | PM/VM/application user and thread supervisor |
| B09-E009 | TTY IRQ, control, UART, grant and request nesting | `test-qemu-tty` | TTY/peer user, thread supervisor and primary |
| B10-E008 | RAMFS seed initialization, namespace/I/O/grant requests | `test-qemu-ramfs` | RAMFS/peer user and thread supervisor |
| B11-E006 | VFS namespace, console, spawn control and cleanup | `test-qemu-vfs` | VFS/peer/backend user and thread supervisor |
| B12-E007 | Composed spawn, rollback, startup, exit and wait | `test-qemu-elf-spawn` | Each PM/VM/VFS/RAMFS/conditional-TTY/application user producer and thread supervisor |

Static closure also includes boot, panic, emergency, and all directly or
indirectly reachable platform/memory functions. It checks every currently
declared QEMU build variant, not only the ten success variants, and every
linked user image of those variants. It also checks every current standalone
image configuration and its checked full-link/seeded-runtime outputs.
Expected-panic images need static
closure even when no high-water success scenario is selected for them.

The additional static-only configurations are
`riscv64-tty-service-image`, `riscv64-ramfs-service-image`,
`riscv64-vfs-service-image`, and `riscv64-application-images`, selected by
the four existing image workflows. In particular, production VFS without
`MICROS_BUILD_VFS_SERVICE_TEST` or `MICROS_BUILD_ELF_SPAWN_TEST` is a distinct
required variant; neither fixture certificate substitutes for it. Static
membership must equal the union of the current QEMU and image workflow
inventories, including the option-free kernel and all their declared ELF
outputs. Identical bytes may share decoding work, not omit an image identity.
The ten dynamic scenarios remain unchanged.

Each current row binds its exact root functions, images, machine-call sites,
and expected live producer roles in a finite declaration. The initial
root inventory contains `_start`, `kernel_main`, `micros_trap_dispatch`,
`micros_trap_nested_panic`, `micros_panic_report`, scheduler idle/select
entries, `micros_service_main`, and application startup/entry/exit entries
where present. The declaration must equal the observed active root set;
a name absent from a variant is not an invented zero-cost root.

## Budgets and stack epochs

| Stack | Capacity | Initial occupancy included in proof |
| --- | ---: | --- |
| Boot | 16,384 | Actual boot-entry frame, then the C boot chain |
| Hart primary/idle | 16,384 | Regular S-origin trap frame when applicable |
| Each thread supervisor | 16,384 | 288-byte regular trap frame plus the complete active C/assembly chain |
| Hart emergency | 4,096 | Emergency-entry and nested-fatal chain; no abandoned primary frames |
| Each static-service/probe user | 4,096 | Startup assembly and the full live user chain |
| Each application user | 4,096 | At most 2,048 startup bytes plus the runtime chain below initial `sp` |

All comparisons are unsigned checked byte arithmetic. An exactly full
budget is not overflow, but a bound exceeding it is a failure. Reports show
capacity, initial occupancy, static use, observed use, and remaining bytes;
they do not invent an additional stack allowance or subtract observer cost.

Calls retain their caller frame. Sequential callees share space and
contribute the largest child bound. Verified tail transfers may release a
caller frame only after machine evidence proves restoration; otherwise
retaining it is the conservative rule.

A new epoch requires the exact stack-switch binding below. A user `ecall`
and kernel entry have different stack owners; IPC does not merge their
chains. A returning S-origin handler preserves its interrupted continuation.
Direct panic adds its 48-byte context and reporter to the live caller chain.
The emergency pivot starts from the emergency top. Idle and first-user
pivots abandon their old C chain and enter the named new owner.

## Artifact and function authority

The implementation uses a finite compiler/build mode:

| Mode | C additions | Observer | Purpose |
| --- | --- | --- | --- |
| Ordinary | None | Absent | Existing production and acceptance behavior |
| Metadata | `-fstack-usage -fstack-size-section` | Absent | Exact fixed frames without allocatable-byte changes |
| Observed | Metadata flags plus `-finstrument-functions-after-inlining` | Test-only leaf | Independent actual-SP observations with its own static proof |

Only the selected RV64 Clang family and existing non-LTO configuration are
admitted initially. Unsupported metadata or a different compiler fails
explicitly. Tool spelling, resolved executable/version, source identity,
complete compile/link argv, generated inputs, objects, and linked image
identities are part of the artifact manifest.

Each function key is `(variant, image, translation-unit, machine-symbol)`.
Local names never resolve across translation units. Global linkage resolves
through the linked image's actual symbol table, not a filename heuristic.
Inlining is represented by the final emitted caller frame; omitted or
garbage-collected functions do not acquire imaginary frames.

The compiler emits `.su` and non-allocatable `.stack_sizes` records. The
parser requires fixed unsigned sizes and `static` classification, joins
every retained C function to both artifacts, and checks agreement. The
identity prefix in `.su` is parsed against that exact translation unit and
its machine symbols; unrestricted suffix matching is forbidden.
Assembly functions have explicit external contracts instead of fabricated
`.su` rows.

Object call relocations and machine instructions identify the call sites.
Linked disassembly/symbols establish their final targets. Every retained
call-like instruction must be either a resolved direct call, a completely
bound indirect call, a verified return, or an explicit assembly/epoch edge.
Unknown `jalr`, cross-function jump, unresolved symbol, hidden helper,
unsupported instruction, or unexplained stack-pointer write fails.

Metadata-only images must have identical allocatable segment bytes, entry,
permissions, and retained runtime symbol values to their ordinary
counterparts from the same source/recipe. Non-allocatable metadata is
additional evidence only. This equality is checked, not assumed from flag
names.

### Complete-ELF artifact boundary

The first uncommitted implementation exposed metadata entering complete-ELF
seed payloads and consequently changing RAMFS and kernel loaded bytes.
That implementation was blocked pending the separate corrective design in
[Accepted ADR-0085](../adr/0085-stack-metadata-artifact-boundary.md).
[The measured artifact path](../research/stack-metadata-artifact-boundary.md)
records the failure; no passivity check is waived.

The correction defines exact same-candidate ordinary/metadata leaf
canonicalization after existing ELF validation and before complete-file
copies/seeds. Both object frame sources remain required. Observed code is
never replaced by an ordinary artifact. Restarted implementation and its
current acceptance remain separate from the abandoned reference.

## Indirect-call closure

### MEM04 kernel-visitor extension admission

**Historical admission rule:** ADR-0123 replaces the whole-header and
five-helper-name exceptions below with the
[current narrow proof boundary](current-contract-validation.md#narrow-proof-critical-source-qualifications).
Unrelated ordinary prototypes and callback-free helpers no longer need a
metadata prerequisite. Callback type/carrier, constructor/provider, actual
source/machine inventory, qualified origin and unknown-indirect rejection
remain mandatory.

This is the Accepted exception under
[ADR-0110](../adr/0110-kernel-visitor-extension-admission.md), separately
merged as design #226. Its two existing implementation owners are frozen
with the restarted MEM04 scaffold; native admission success alone is not
a complete stack certificate.
The [observed header conflict](../archive/research/minix-selected-user-address-space.md#kernel-visitor-header-certificate-gap)
blocked the uncommitted MEM04 full gate after native, QEMU and standalone
image acceptance passed.

The header admission applies only to the existing registered `kernel-visitor`
group. Preserve its complete original token sequence, or admit the
same sequence with the exact Accepted `micros_user_address_space_prepare_activation`
declaration immediately before the final outer include-guard terminator.
Its return type, name, two parameter types/names and pointer shape are exactly
those in ADR-0110. The expected extension is constructed from the unchanged
fixed EV03 source, never by filtering or rehashing candidate declarations.

Use the existing tokenization/whitespace policy and keep regular-file checks.
Reject all other changes to the complete header. Admit no second prototype,
definition, conditional version, callback field or unrelated API.
An identical original header remains valid for historical/Red inputs;
MEM04's actual current header must independently satisfy its full byte-level
interface contract and target compilation.

The group must be the exact existing registered declaration, not just a
caller-supplied object named `kernel-visitor`. All other seven groups retain
their original rule. `AUTHORITY_COMMIT`, `reference_source()`, callback group
data, providers/constructors, occurrence matching, body/compound anchors,
linked targets and source-machine validation below remain unchanged.

The same group also needs exact admission for five new callback-free
functions, all in `kernel/memory/user_address_space_mapping.c`:
`selected_slot_is_required`, `selected_table_is_distinct`,
`micros_user_address_space_select_path`, `prepare_selected_path` and
`read_selected_leaf`. The header repair alone does not satisfy the existing
unconditional historical-function lookup. ADR-0110 independently freezes
their complete signatures, including storage class and parameter names.

For each retained helper, require its exact qualified unit and identical
actual source origin, an ordinary non-symlink source, one matching unguarded
function record and the independently declared signature. Existing
whole-unit callback-type scope checks still run; neither visitor types nor
recognized callback expressions may occur in these helpers.
Do not exempt the mapping unit or its existing callback-bearing functions.
Other new functions still fail the original historical-source boundary.

Use the complete catalog to locate the actual object and symbol. Reject
pending indirect sites and independently decode machine instructions to
reject an indirect call or tail transfer under the existing call/switch
rules, even if the supplied pending list is empty. Source-only absence
cannot substitute for this machine check. Direct calls and every frame
remain in the complete graph; this rule adds no callback target or edge
waiver. Existing diagnostic and VM lifetime exceptions are unchanged.

Implementation changes only these two admissions in
`tools/stack_bound_bindings.py` and focused cases in
`tests/host/test_stack_bound_evidence.py`. Freeze those exact adapters with
the MEM04 scaffold before renewed actual Red. No new stack authority family,
retirement or mutable production input is introduced.

Native cases must reject altered visitor signatures, extra or changed APIs,
duplicate/wrong/misplaced preparation declarations, changed guards/includes,
non-file/symlink headers and extension attempts in other or foreign groups.
Real compiled linked-catalogue cases must exercise the complete binding
entry point, all five helpers, wrong signatures/guards, foreign names or
origins, added callback types/occurrences, absent objects/symbols and an
actual indirect site hidden from the pending inventory. Keep machine
decoding real and include this existing module in B14 before the final
stack matrix.
Retain the original callback constructor/provider and machine-call cases.
After separate design merge, narrow iteration uses:

```bash
"${MICROS_PYTHON}" -E -S -B -m unittest tests.host.test_stack_bound_evidence
```

The complete `test-stack-evidence` workflow still certifies every current
ordinary/metadata/observed configuration and unchanged stack budget.
Passing these admission predicates does not certify a complete call graph
or stack bound.

### Unchanged callback binding obligations

A binding names image/variant, caller function, exact machine-call
occurrence, source call expression, callback type/member, and the complete
target set. Source anchors include the whole enclosing compound chain and
the exact initializer/argument providers; moving a call or changing a
provider invalidates the binding. Machine and source call occurrences must
agree after inlining/optimization. Ambiguous joins fail rather than choose
the first matching call.

The current callback groups are:

| Group | Source authority to close |
| --- | --- |
| Kernel user-mapping visitor | `include/micros/user_address_space.h` and all compiled visitor providers in `kernel/memory/user_address_space_mapping.c` consumers |
| VM snapshot sinks | Current protected phase/effect family, `kernel/vm/vm_snapshot_transport.h`, the stream's exact sink member and the write/backpatch argument |
| PM output translation | `kernel/pm/pm_control_syscall_core.h` and exact runtime/native-target providers |
| PM coordinator backend | All thirteen members in `servers/pm/pm_coordinator.h`; production table in `servers/pm/pm_service_backend.c` |
| VM service backend | All nine members in `servers/vm/vm_service_core.h`; production table in `servers/vm/vm_service_backend.c` |
| VFS I/O backend | All six members in `servers/vfs/vfs_core.h`; production table in `servers/vfs/vfs_service.c` |
| TTY UART bus | Both members in `servers/tty/tty_uart.h`; production bus and exact deferred-write test bus in `servers/tty/tty_service.c` |
| TTY service copy | `servers/tty/tty_service_core.h` and actual service/test provider |
| RAMFS copy | `servers/ramfs/ramfs_core.h` and actual service/test provider |

This table is not permission to accept every function with a matching type.
The implementation declaration enumerates the actual finite providers in
each compiled variant and checks complete observed/declaration equality.
New callback fields, assignments, escaping callback values, casts,
provider mutations, and unbound sites fail. Conditional target-test
providers remain separate from production providers.

The production provider declaration retains the EV02 groups and incorporates
the VM06 snapshot refinement:

| Source | Member or argument to exact provider mapping |
| --- | --- |
| `kernel/vm/vm_snapshot_validation.c` | Full-preflight mapping visitor: `count_mapping` |
| `kernel/vm/vm_snapshot_emit.c` | Prevalidated mapping visitor: `vm_snapshot_stream_mapping` in `vm_snapshot_transport.c` |
| `kernel/vm/vm_snapshot.c`, `kernel/vm/vm_snapshot_validation.c` | Snapshot sinks: `write_chunk` and `vm_snapshot_compare_chunk` |
| `kernel/tests/memory/address_space_handoff_test_tty.c` | Target-only mapping visitor: `handoff_test_record_managed_mapping` |
| `kernel/pm/pm_control_syscall_runtime.c` | Output translator: `translate_output` |
| `servers/pm/pm_service_backend.c` | `reserve -> service_backend_reserve`; `abort_reserved -> service_backend_abort_reserved`; `prepare_execution -> service_backend_prepare`; `abort_prepared -> service_backend_abort_prepared`; `activate -> service_backend_activate`; `exit_begin -> service_backend_exit_begin`; `exit_detach -> service_backend_exit_detach`; `release_exited_process -> service_backend_release`; `grant_create -> service_backend_grant_create`; `grant_revoke -> service_backend_grant_revoke`; `grant_copy_from -> service_backend_grant_copy`; `call -> service_backend_call`; `reply -> service_backend_reply` |
| `servers/vm/vm_service_backend.c` | `copy_from -> vm_backend_copy`; `load_begin -> vm_backend_begin`; `scratch_map -> vm_backend_map`; `scratch_page -> vm_backend_scratch`; `scratch_commit -> vm_backend_scratch_commit`; `freeze -> vm_backend_freeze`; `abort_load -> vm_backend_abort`; `commit_load -> vm_backend_commit`; `exit_release -> vm_backend_exit` |
| `servers/vfs/vfs_service.c` | `client_validate`, `client_copy`, `backend_grant_create`, `backend_grant_revoke`, `ramfs_call`, and `tty_call` each bind the same-named provider |
| `servers/tty/tty_service.c` | UART `read -> uart_read`, `write -> uart_write`; copy `service_copy`; target-only deferred UART `read -> read_deferred_uart`, `write -> defer_uart_write` |
| `servers/ramfs/ramfs_service.c` | Copy `service_copy` in its own translation unit |

The finite target-test provider additions are validated only in the variant
that actually compiles them. Native-only backend doubles are not silently
added to an RV64 target set. Observation support's additional call sites
bind only the two exact compiler hooks and their declared zero-frame
assembly; they cannot authorize another callback target.

VM06's current function/type qualifications cover source preflight,
already-disabled interrupts, idle-scratch traversal, payload-only sinks,
complete readback and automatic workspace lifetime. They are current
proof-critical bindings, updated with the owning change under ADR-0123,
not a historical source-reconstruction chain. Native backend doubles remain
outside the RV64 provider set. The real member/argument load, every indirect
occurrence, complete linked targets and stack graph still require machine
proof.

A kernel configuration retaining only prepared-state comparison need not
retain the snapshot writer. VM06 admits that garbage collection only when
the writer and preparation constructor disappear together and the comparison
provider matches the remaining preparation/comparison constructors. Missing
one half, an orphan provider or an incomplete live target set still fails.

All possible admitted targets contribute their maximum bound. A
null-check does not supply a target or waive a missing edge.

## Assembly closure

An assembly declaration binds exact source and expanded include identities,
compile definitions, symbol/range, local stack maximum, calls/branches,
return behavior, and stack-owner transitions. Constants derive from
Accepted layout/ownership contracts, not candidate disassembly estimates.
Machine bytes must satisfy the declared stack and control-flow pattern.

The initial production bindings are:

- `arch/riscv64/boot.S`: establish boot top, call `kernel_main`, terminal loop;
- `arch/riscv64/trap.S`: regular 288-byte entry on selected primary,
  dispatch, exact return, and separate emergency pivot;
- `arch/riscv64/panic.S`: both public entries share the same 48-byte common
  allocation; the first entry's jump across symbol ranges must not hide it;
- `arch/riscv64/user_entry.S`: zero local allocation and the exact user pivot;
- `arch/riscv64/scheduler.S`: zero local allocation, exact idle pivot,
  interrupt window, selector/panic calls, and repeat within the idle epoch;
- `arch/riscv64/mmu.S`: declared zero-local-stack MMU operations;
- `lib/runtime/start.S` and `raw_syscall.S`: external user-stack startup and
  zero-stack syscall boundary;
- `lib/runtime/application_start.S`, where compiled: the actual application
  startup pivot and C entry under ADR-0050.

All compiled target-test `.S` sources receive separate finite declarations
for their saved-state/stack roles. The compiled assembly-source set must
equal the declaration; the list above is not an open exclusion for tests.
An added or changed assembly member is blocked until independently bound.

The complete existing target-test assembly-source inventory is:

```text
arch/riscv64/address_space_handoff_test.S
arch/riscv64/grant_syscall_test.S
arch/riscv64/ipc_ecall_test.S
arch/riscv64/ipc_syscall_panic_test.S
arch/riscv64/ipc_syscall_test.S
arch/riscv64/mmu_test.S
arch/riscv64/nested_trap_test.S
arch/riscv64/scheduler_test.S
arch/riscv64/trap_test.S
arch/riscv64/user_address_space_test.S
arch/riscv64/user_execution_test.S
arch/riscv64/user_runtime_test.S
tests/qemu/bootstrap_probe.S
tests/qemu/elf_spawn_report.S
tests/qemu/pm_service_report.S
tests/qemu/ramfs_service_report.S
tests/qemu/tty_service_claim_wait.S
tests/qemu/tty_service_report.S
tests/qemu/user_runtime_probe.S
tests/qemu/vfs_service_report.S
tests/qemu/vm_handoff_probe.S
tests/qemu/vm_scratch_preemption_peer.S
tests/qemu/vm_scratch_preemption_vm.S
tests/qemu/vm_self_fault.S
```

There are nine production/startup and 24 target-test assembly sources at
this base. Per-variant compiled membership is a subset of this exact
33-source set, not a wildcard for future sources. The target raw-register
probe in `tests/qemu/user_runtime_probe.S` retains its 128-byte local frame;
`tty_service_claim_wait.S` retains its 16-byte frame. Register-pattern
tests that deliberately select a test stack require the corresponding
owner/epoch binding, not an ordinary zero-stack leaf classification.

The trap-register fixture has separate 256-byte entry and return-snapshot
buffers. Its 32 returned-register stores cover exactly `[-256, 0)` below
the snapshot top; these bytes are not an allocation on the retained C
caller's stack. Object and linked symbols prove the disjoint storage,
and the fixed C context publisher's actual store binds `frame->sp` to the
exact snapshot top. Both entry and returned-snapshot epochs are recorded.
The panic variant's retained but uncalled assembly range has no invented
C return owner; an incoming call without that owner is rejected.

Inline assembly is likewise inventoried. CSR/barrier/MMIO operations with
no stack effect are distinct from saved supervisor `sp`/continuation
operations. Unsupported stack writes or control transfers fail.

## Static composition and publication

For a function with fixed local frame `F`, its conservative same-epoch
bound is `F + max(child bounds)`, or `F` without children. Calls across a
verified epoch produce a separately checked root, not another same-stack
sum. Add trap/panic/startup occupancy only once on its actual owner.

Use a checked iterative graph traversal and longest-path calculation;
host recursion is unnecessary. Work and storage are `O(V + E)` after
bounded artifact decoding. Any cycle within a stack epoch, arithmetic
overflow, missing root, missing frame, incomplete target set, or exceeded
budget fails before executing an observation image.

A certificate has:

- format version and exact candidate/tool/build identities;
- exact current scope and gap ID;
- image, stack owner, root and witness chain;
- local frames, edge kinds, initial occupancy and checked total;
- Accepted budget and remaining bytes; and
- explicit `PASS`, `BLOCKED`, or `FAIL` outcome.

Only a complete successful certificate is publishable. Failed attempts
retain diagnostics and never replace a prior record with success-shaped
partial data. A changed source, index, tool, recipe, object, callback,
assembly contract, or image invalidates the certificate.

### Finite fatal context

The current PLAT02 implementation follows Accepted
[ADR-0095](../adr/0095-bounded-uart-and-terminal-panic.md) and the
[terminal source/machine contract](terminal-failure.md#finite-source-and-machine-proof).
Its version-three certificate proves UART readiness and panic ownership
separately, composes their four fixed combinations and records exactly
four guarded sites. All actual frames, including both recursive capture
frames, remain live. The original ADR-0086/0093 rules below are the
historical foundation, not a second current two-qualifier contract.

The rules below describe the implemented ADR-0086 boundary. Accepted
[ADR-0093](../adr/0093-minix-diagnostic-histories.md) defines a separate
[diagnostic formatting extension](diagnostic-history.md#finite-fatal-source-and-machine-proof):
the same two qualifiers, three exact source/machine exclusions, closed
read-only history formatting and a bounded test-only counter effect.
It changes no current certificate or budget before its separately reviewed
implementation is accepted.

Accepted ADR-0086 refines only the current kernel UART panic cycle. It does
not add a general predicate solver, remove ordinary panic calls, change a
stack epoch or implement `PLAT02`.

Actual function keys and frame artifacts remain unchanged. The host analysis
node is `(function-key, qualifier)`, with exactly `UNQUALIFIED` and
`UART_PANIC_READY`. The latter means the exact `uart_console_state` in
`arch/riscv64/uart.c` has valid initialization magic, owner `PANIC` and
`quiesced=true`, with SIE and SEIE clear. It is derived only from the
normal-return and preservation proof below.

#### MEM04 fatal TTY header extension

**Historical admission rule:** ADR-0123 replaces the exact ordinary-prototype
exception below with current proof-relevant declarations and per-function
source/machine qualification. Unrelated APIs and helper bodies no longer
freeze the complete header/module. Storage, types, macros, CSR operations,
fatal effects, all stack epochs and budgets remain unchanged; see the
[current proof boundary](current-contract-validation.md#narrow-proof-critical-source-qualifications).

[Accepted ADR-0111](../adr/0111-fatal-tty-header-extension.md) addresses the
[next observed source-unit rejection](../archive/research/minix-selected-user-address-space.md#fatal-tty-header-certificate-gap)
after the repaired visitor binding passed in a fresh ordinary/metadata
image pair. The corrective design separately merged as #227. Its existing
fatal predicate and regression owner join the fresh immutable scaffold;
complete current stack certification remains required.

Only the existing `kernel/tty/tty_handoff_runtime.h` source-unit entry may
admit either its original fixed header or the exact ordinary
`micros_tty_handoff_runtime_inspect_device_binding` prototype specified in
ADR-0111, immediately before the final outer include-guard terminator.
Construct the expected extension from the unchanged fixed EV03 source.
Keep complete comparison outside that one declaration, current tokenization
and owned-source checks. A duplicate, relocated, conditional, changed or
extra declaration must fail; no other header gains an extension rule.

Only the existing predicate in `tools/stack_bound_fatal.py` and focused
cases in `tests/host/test_stack_bound_evidence.py` may change. The fatal
tool becomes the third immutable MEM04 stack-admission input alongside the
ADR-0110 binding/test owners, never another mutable production subject.
The failure diagnostic may identify the offending source path.

Retain the complete source-unit set, terminal-control declarations,
diagnostic storage/layout, observer-source guards and every source/machine
and fatal-context obligation below. No function anchor, effect, qualifier,
edge, frame, epoch or stack budget changes.

After separate design merge, native tests exercise the public source-unit
guard and its positive/negative controls in the existing stack evidence
module. A fresh complete one-configuration ordinary/metadata proof follows
actual MEM04 Green before recertification and the full producer. It is not
a substitute for all 44 configurations, 113 ELFs and ten observed scopes.

#### Closed source and effect register

| Site or function | Permitted proof role |
| --- | --- |
| `kernel/tty/uart_console_core.c:micros_uart_console_panic` | Exact magic check, success stores and stable result; failure has no ready return effect |
| `arch/riscv64/uart.c:uart_panic_seize` | Clear SIE/SEIE, exact console-state argument, failure halt, normal-return UART initialization and state guarantee |
| `kernel/diagnostic/panic.c:micros_panic_seize` | Only its normal continuation after `uart_panic_seize` may qualify subsequent seizure-diagnostic calls |
| `kernel/diagnostic/panic.c:micros_panic_report` | Only its normal continuation after `micros_panic_seize` may qualify subsequent formatting calls |
| `arch/riscv64/uart.c:uart_write` | Preserve ready state through the predicate and MMIO writer; prove only its ownership-failure panic edge infeasible |
| `arch/riscv64/uart.c:uart_write_hex64` | Preserve ready state through its exact `uart_write` prefix and MMIO character calls |
| `arch/riscv64/uart.c:uart_write_character` | Fixed UART MMIO only; no console-state or interrupt-enable mutation |
| `arch/riscv64/uart.c:uart_flush` | MMIO status reads only; preserve console metadata and SIE/SEIE on every normal return, without claiming bounded polling |
| `arch/riscv64/sbi.c:sbi_system_reset` at the reporter's exact reset site | Bind SRST EID/FID/scalar arguments and the pinned SEE normal-return effects below; retain its actual wrapper/caller frames and required returning-call failure continuation |
| `kernel/tty/uart_console_core.c:micros_uart_console_output_allowed` and `micros_uart_console_validate` | Exact read-only predicate over the bound console state |
| `arch/riscv64/interrupt.h` operations used by these functions | Actual CSR/barrier semantics and no hidden UART-state write |
| The two declared compiler observer hooks, in observed mode only | Existing zero-stack ABI, observer-only writes and interrupt/state preservation |

The implementation declaration names every actual source-stage function,
source primitive, whole compound chain, occurrence and machine-call/branch
site. The source stage is the independently reviewed reference, not a
candidate-derived body or measured output. Ordinary and observed site
inventories are separately complete after compiler instrumentation.

PLIC/TTY mirror calls before UART seizure remain unqualified ordinary edges
with all their frames and failure paths. Their success is not UART-state
authority. Failure diagnostics after UART seizure may use the guarantee
because the UART transition is independently proved, not because another
mirror succeeded.

The current console-state fields, owner values and validation branch come
from the exact `kernel/tty/uart_console_core.h`/`.c` contract. The implementation
must bind the actual linked object address and pointer argument; another
same-shaped state cannot provide the fact.

#### Establishment, dominance and preservation

Source ordering is insufficient. Actual object and linked control flow must
prove that each qualified call is dominated by the transition's normal-return
continuation. No incoming branch, switch target, tail transfer or other
entry may bypass it. The transition failure path cannot reach that
continuation. Its unchanged complete source/body/control declaration and
machine register/argument ownership remain required.

Only the named post-transition calls and their exact formatting descendants
may carry ready context. Every intervening call/operation is inventoried.
The proof rejects a console-state write, alias escape, SIE/SEIE enable,
unbound effect or new callee; it never assumes an unknown operation preserves
the fact. Standard entry/exit compiler hooks receive no exception unless their
already required observer-only leaf proof succeeds.

The seizure wrapper's optional diagnostic flush, the reporter's pre-reset
flush, System Reset return continuation, fallback `uart_write`, final flush
and fatal `wfi` loop are part of that complete inventory. A nonreturning
success contract cannot erase the required returning-call failure path.

#### Pinned System Reset return contract

The initial SEE proof is limited to native S-mode on the already selected
one-hart QEMU `virt` platform and its exact default OpenSBI image. The
independent upstream artifact, source pin and inspected effects are recorded
in [the research evidence](../research/fatal-stack-context-evidence.md#system-reset-return-preservation).
The firmware is 275928 bytes with SHA-256
`894e2aef99590fc07ec6c60ab00282b8bc5d5d5bb2a1d0c6ada0c52df24274c0`.
This is an upstream artifact expectation, not a digest learned from the
candidate or a generic compatibility promise.

The proof requires exact existing `sbi_system_reset` register binding:
EID `0x53525354`, FID zero, shutdown type zero, system-failure reason one,
and no supervisor buffer or console-state pointer argument. Its normal
return is to the wrapper's exact `ecall + 4` continuation. The scoped SEE
contract preserves the bound supervisor console metadata, SIE and SEIE;
only the ABI result registers may change. Firmware private M-mode frames
are distinct from the preserved supervisor stack. The actual C wrapper
and every live supervisor caller frame still count.

The fixed OpenSBI return path saves/restores `mstatus` (including SIE),
preserves the relevant supervisor interrupt-enable bits, and updates the
saved return PC/result registers rather than supervisor console storage.
This additionally requires the current closed SBI inventory and no enabled
Supervisor Software Events: OpenSBI's post-ecall event-injection path is not
generic preservation authority. The current kernel uses TIME/SRST, not SSE
registration/enable; a changed inventory, SEE, boot context or injected/
redirected return is unsupported until independently bound.

Resolve and recheck the actual configured default firmware through the
existing closed QEMU data/configuration boundary. No user firmware override,
unsealed file, same-version filename, different bytes or missing proof can
substitute for the pinned image. Unknown/changed firmware or memory/CSR
effects fail before qualifying the fallback; they do not skip a required
stack row or authorize rebaselining the expected artifact.

Model both nonreturning success and every normal-return failure continuation.
Do not condition preservation on the ignored error/result value or treat an
unexpected success-shaped return as a pass. The unchanged
`MICROS_TEST_FAILURE sbi-system-reset-returned` output, final flush and fatal
wait remain mandatory and cannot become successful QEMU completion.

Native state evidence covers valid magic with each ordinary owner and
quiescence state, invalid owner values, and invalid magic. Only the exact
normal-return success relation establishes ready fields. The existing
failure spin is recorded as nonreturning, not as a successful reset or proof
of bounded polling.

#### Exact edge disposition and composition

In `UART_PANIC_READY`, the complete predicate must prove that the exact
`console-owner-violation` branch in `uart_write` cannot reach its call to
`micros_panic_entry`. Record that single source/machine site as infeasible
with its proof references. In `UNQUALIFIED`, retain that edge unchanged.
No other direct/indirect/assembly edge is removed by this rule.

Use the existing fixed frame for each qualified node and retain callers across
both ordinary and qualified invocations. A qualifier transition is not
`RESET`. In particular, an ownership failure may retain an ordinary
`uart_write` frame through panic and a second ready-context `uart_write`.
The 48-byte panic context remains live exactly once per actual invocation.

Compute the same conservative longest path over the finite qualified graph.
With at most two nodes per actual function, work/storage remain `O(V + E)`.
Every remaining same-epoch cycle, unknown frame/edge, overflow, budget excess
or undeclared qualifier still fails.

Native source/machine/ABI controls cover a returning reset with preserved
state, missing flush/reset effects, changed console writes or SIE/SEIE,
different EID/FID/arguments, changed firmware bytes or origin, SSE/injected
return and bypassed transition dominance. Retain both live UART frames and
the fallback chain; a rejected firmware contract must never silently switch
to an unqualified cyclic success certificate.

Each certificate additionally records qualifiers, exact establishing sites,
preservation/guard evidence and the complete infeasible-edge disposition.
Observed/declaration equality rejects omitted, extra, duplicated or borrowed
proofs. No partial certificate publishes successfully.

This closes neither recursive-panic runtime ownership nor corrupt-console,
stuck-UART, trace or shutdown findings. Those remain at their existing
`PLAT02`/`PLAT03` outcomes. All ten current stack rows, both metadata/observed
graphs, future B13 admission and the complete ordinary author gate remain
mandatory after restart.

## Phase-bounded VM preparation

Accepted ADR-0087 addressed the observed 4,240-byte VM chain without changing
the 4 KiB budget or either compiler mode. Its private preparation-helper
lifetime remains authoritative.
[ADR-0135](../adr/0135-selected-vm-validation.md) refines ordinary validation
cadence, not that storage boundary.

`micros_vm_load_prepare` keeps its existing public signature. Its preflight
is null checks, `vm_core_validate_selected_state`, the IDLE check, and
`prepare_source_shape_is_valid`, in that
order. It retains only input parameters and the scalar error needed to
propagate results.

`vm_load_prepare_transaction` takes the same eight arguments and owns the
existing transaction candidate, ELF plan, application-stack plan,
`table_frames` and `data_frames`, including their initial zeroing and
temporary scalar work. It executes the preparation interval from
`prepare_binary_plans` through publication of `MICROS_VM_LOADER_INPUT_COPIED`.
It propagates preparation errors, including the selected invariant guards
defined by VM01. Success returns `OK` to the facade, which returns `OK`
without a complete post-transition audit. Staged-input aliasing, expected
failure cleanup and success publication remain at their original owners.

The helper cannot call complete state validation, recurse, publish pointers
to its workspace, introduce static/heap/TLS storage, or change cleanup,
frame selection, copying, field assignment or phase order. The facade cannot
retain the aggregate workspace. Local initializations may move only with
the declarations into the helper, before their first read.

Current source evidence checks the public/private signatures, aggregate
ownership, sole helper call and argument forwarding, selected preflight,
normal success return and finite preparation callees. The old full-body
reconstruction remains historical EV03 evidence under ADR-0123; it is not
re-hashed from the candidate. Native semantic evidence owns values, cleanup
and publication. Compiler `.su` and `.stack_sizes`, actual linked call/return
instructions, and the full graph independently prove the initial preflight
dominates the helper and its fixed frame is released before the facade
continues. Both frames remain counted while preparation is active.

Native load/staged-input/capacity/rollback cases preserve the original result
and complete state. Both compiler-mode graphs, all current variants,
ordinary image passivity against its same-candidate metadata counterpart,
and all ten observed scenarios remain required. No observation cost is
subtracted. An excess on any other chain remains a blocker.

EV03's original storage correction did not close VM01-VM06. VM01 retains
this lifetime evidence while making only its separately Accepted invocation
changes; VM02-VM06 remain separate outcomes.

## Target high-water observations

The RV64 observer supplies only the compiler's entry/exit hook ABI in
explicit observed images. Entry uses caller-saved registers only, does no
stack allocation, and performs bounded unsigned maximum/count updates in
test BSS. Exit is a zero-effect leaf. Both hooks are uninstrumented, have
no C/runtime dependency, and cannot alter interrupt or continuation custody.

Supervisor classification uses the fixed boot/primary/emergency intervals
and direct thread-slot arithmetic. User classification uses that
executable's exact external stack interval. A range/alignment violation or
counter overflow is sticky failure. Recording cannot repair the stack.
No live stack bytes are overwritten with a paint or canary pattern.

Every observer-producing image has its own data object. Executing shared
runtime code in PM and VM does not share one observation. The kernel's
record distinguishes each actual supervisor stack slot. Before reuse,
target evidence closes the old generation and starts a new producer label;
it may not silently combine two generations into one live owner.

Scenario producer identities remain independent expected data in
`tools/stack_bound_scope.py`. They combine with current linked stack intervals
and actual static bounds, not frozen whole-file lifetime implementations.
Current attachment/detachment authentication and complete report comparison
retain generation, reuse, missing/duplicate-owner and failure rejection.

Each dynamic record binds scenario, executable identity, exact process or
thread generation where applicable, stack interval, sample count, observed
use, and the separately computed static bound. At least one sample is
required for each declared live producer. Observed use must fit both its
physical interval and the observed image's static upper bound. The host
does not infer an expected maximum from current observation output.

Assembly-only peaks are accounted statically. A sample proves only the
actual `sp` at its compiler hook; it does not claim every instruction or
every branch was sampled. Current scenarios exercise nested C paths whose
ancestor assembly allocations are included in the samples.

Target reports are captured only at declared quiescent fixture boundaries.
Service user records are inspected through the kernel fixture's existing
privileged, generation-checked address-resolution mechanism, using the
checked ELF's observation-object offset. The offset is data, not user
authority. Children that exit must be captured before execution/mapping
teardown; their records are then immutable retained evidence. Reused slots,
partial reads, wrong ELF identity, missing producers, and post-teardown
lookup fail.

The existing semantic scenario, grants, reply ownership, cleanup,
readiness deadlines, markers, serial ordering, UART drain, and shutdown
remain required. Observation records appear outside exact legacy record
groups. Timeout, panic, unexpected exit, malformed or absent reports, and
nonzero exit cannot become a high-water pass. There are no timing sleeps,
automatic retries, deadline increases, or host-kill success.

## Build, transport, and command boundary

Implementation adds the single explicit aggregate workflow
`test-stack-evidence`. Its fixed dispatcher:

1. captures and rechecks the exact clean staged candidate;
2. builds ordinary and metadata-only variants for every current declared
   QEMU and standalone-image configure preset and all their declared
   kernel/user/full-link/seeded-runtime ELF outputs in separate directories;
3. validates artifact/edge closure, byte equality, and all current budgets;
4. builds separately declared observed variants for the ten scenario rows;
5. checks their static closure before launching each exact QEMU command;
6. authenticates complete target records and legacy scenario acceptance; and
7. publishes the ten current outcomes and blocked future B13 record.

The dispatcher accepts scope selection only from its closed declaration,
not arbitrary commands, extra compiler flags, hand-authored success files,
or a path subset that hides an active variant.
It invokes existing target recipes with explicit evidence mode only; it
does not borrow stale output from another build directory or share a
mutable cache with ordinary workflows.

The existing planner remains the coverage authority. Full/milestone and
affected stack/assembly/callback changes select the aggregate gate.
Unknown/shared changes remain full-tier. Host parser/graph/observer tests
join existing native discovery. Ordinary workflows, the old recipe
checksums, and their current reusable profiles remain required.

Any new CMake module or compile-time fixture/report hooks have an exact
independent artifact/finite transport declaration. Projection removes
only the declared evidence additions; it cannot erase a runtime edit or
regenerate an old expected hash. Observer absence is checked in ordinary
kernel, service and application outputs.

The private build helpers always configure with `cmake --fresh` and build
with `--clean-first`. Ordinary workflow directories are not reused or
modified. `stack-build-seal.json` binds actual compiler argv, source and
compiler dependencies, generation tools and runtime, complete Ninja commands,
generated inputs, objects, maps, images and seed bytes. Content, kind, mode
and size checks do not trust timestamps. Static and observed proof retains
the original seal identity; a newer valid seal cannot replace the artifacts
that produced an earlier proof or guest transcript.
Every ordinary/metadata pair also compares complete compile/link recipes
and source/generated inputs. Only the two metadata flags and declared build
directory spellings may differ. The bound QEMU executable, default
configuration and pinned firmware are rechecked before/after the guest and
complete publication, not inferred from an unchanged executable filename.

The aggregate accepts no subset, arbitrary command or supplied success
record. It checks the closed 43-configuration/112-output declaration, all
ten live-producer scopes, and current candidate/artifact identities before
and after atomic publication of `build/stack-evidence/current.json`.
Publication failure restores the prior complete record rather than leaving
a new success-shaped partial result. The prior record is never current
evidence for a different source/tool/artifact identity.

The host-only CMake include, aggregate module and workflow steps have an
independent finite declaration in `tests/host/stack_recipe.py`. Its exact
projection retains the original root recipe and planner authorities;
ordinary gate selection and all existing reusable profiles remain active.

## B13 admission and downstream use

The Accepted [parallel CI contract](../development/parallel-ci-validation.md)
defines separate same-run producer and aggregate transport for hosted
validation. It does not change this local command's full scope, global phase
ordering, artifact verification or publication authority. Its attempted
implementation #188 is closed without merge after two hosted observed guests
timed out; the EV04 record documents that separate unresolved CI boundary.

Current scope emits exactly one `BLOCKED` B13-E007 record with reason
`production-node-q-absent` and completion barrier `STACK13`. It cannot be
treated as a B13 certificate or as a missing current path.

After NODE03, the same gate's separately selected node-Q scope requires
actual init/shell/command roots, compiler/indirect/sort-recursion contracts,
PM snapshot/client paths, application startup occupancy, and complete
target command evidence. Unknown or unbounded sort recursion still fails;
its later Accepted algorithm design must supply a finite depth contract.
`STACK13` and `RECERT01` cannot pass with the blocked record.

Every subsequent correction changing frame size, call depth, callbacks,
assembly, entry occupancy, or stack ownership reruns the affected stack
rows and their downstream composed consumers. A certificate does not
survive a changed graph merely because an older scenario passed.

## Implementation slices and acceptance

The ADR-0087 corrective design is separately merged as #183. The restarted
implementation first demonstrated the missing lifetime separation, then
introduced the exact private helper and preserved original source semantics,
native VM behavior, and machine frame-return evidence. Those narrow checks
alone do not constitute all-current stack certification.

The previously failing observed VM service now has a 3,744-byte static bound,
within the unchanged 4,096-byte capacity. Its real observed TTY scenario
passes with every required user/supervisor record and original serial
contract. That result does not substitute for the other current scopes.

1. Native Red/Green: artifact identity and fixed-frame graph composition,
   including sequential-versus-nested work, recursion, missing edges,
   dynamic frames, overflow, duplicate local names and epoch negatives.
2. Native/target Red/Green: exact indirect and assembly closure, real RV64
   metadata/byte-equality checks, the exact phase-bounded VM preparation
   correction, leaf observer ABI and default absence.
3. Target Red/Green: all current rows, pre-teardown producer capture,
   authenticated complete reports, blocked future admission, aggregate
   build/planner integration, and complete current author gates.

Focused negative tests must fail without the implemented guard. Existing
linters, compiler warnings, native suites, image checks, QEMU gates,
documentation and staged/worktree/branch-range checks remain required.
Independent implementation review inspects the exact complete validated
tree and does not routinely rerun those gates.

If current code exceeds a budget, record the concrete witness and block
EV04. Do not waive the proof or enlarge EV03 with an unreviewed runtime
correction. No current gap is closed before its static and dynamic
evidence passes on the final implementation.

### Current implementation boundaries

The restarted host evidence includes fixed compiler frames, exact relocated
linked bytes, finite callbacks and source-owned command tables, assembly
epochs and saved-supervisor continuations, and source-bound fatal contexts.
Its observed-only leaves, lifecycle capture and catalog additions were
reintroduced only after fresh native and real missing-observation Reds.
Historical target results do not certify this restarted candidate.

`tests/host/test_vm_load_stack_lifetime.py` checks the current finite
preparation/storage contract above. The separate
`tools/stack_bound_vm_lifetime.py` proves actual fixed frames, preflight
dominance and the helper's normal-return continuation. Historical EV02
body identities and EV03 authority-family bookkeeping remain in their
original records, not current ordinary acceptance.

The existing VM semantic test and source check are documented in
[the testing strategy](../testing-strategy.md). Focused stack implementation
checks are:

```bash
"${MICROS_PYTHON}" -E -S -B -m unittest tests.host.test_stack_bound_evidence tests.host.test_stack_artifact_boundary tests.host.test_stack_test_tables tests.host.test_stack_fatal_bindings tests.host.test_stack_assembly tests.host.test_stack_observer_abi tests.host.test_stack_observer_state tests.host.test_stack_source_projection tests.host.test_stack_user_images tests.host.test_stack_manifest tests.host.test_stack_reports tests.host.test_stack_publication tests.host.test_stack_workflow tests.host.test_vm_load_stack_lifetime
```

The real observed component keeps the selected original scenario and its
unchanged command, markers, input, deadline and shutdown checks. It requires
static closure before executing an observed image, then checks per-owner
records against physical and static limits:

```bash
export MICROS_STACK_TEST_BUILD=/absolute/path/to/configured/stack-evidence/variant/observed
"${MICROS_PYTHON}" -E -S -B -m unittest tests.stack.test_observer_qemu
```

The aggregate dispatcher, complete image-proof/report composition and
failure-atomic publisher are implemented. A complete run publishes all ten
current certificates plus the blocked B13 record; no individual component
run can produce that aggregate success. Independent implementation review
remains a separate mandatory merge gate.

`tools/stack_bound_scope.py` declares all 43 configurations and 112 ELF
outputs, including runtime copies and the compiled-but-unexecuted application
probe. The live-producer inventory is separate: PM's aborted/reprepared
thread and the full spawn path's consumed child-process generation retain
their distinct identities. Those generation expectations bind the unchanged
fixture/lifecycle source, not observed output.

`tools/stack_bound_reports.py` rejects every omitted, extra, duplicated,
unterminated, malformed, zero-sample, wrong-generation or out-of-bound
observation. `tools/stack_bound_run.py` keeps all legacy acceptance before the
appended report group and rechecks candidate/image identity after execution.
No regex subset or prior successful rows can hide a malformed report.

## References

- [Accepted ADR-0084](../adr/0084-checked-stack-bound-evidence.md)
- [Accepted VM temporary-lifetime correction](../adr/0087-phase-bounded-vm-load-temporaries.md)
- [VM stack failure evidence](../research/vm-load-temporary-stack-evidence.md)
- [Fixed MINIX study](../archive/research/minix-stack-bound-evidence.md)
- [B14 evidence](../archive/research/minix-complete-baseline-b14-evidence.md)
- [Correction DAG](../archive/research/minix-complete-baseline-findings-and-correction-dag.md)
- [Testing strategy](../testing-strategy.md)
- [Authoring workflow](../development/ai-native-workflow.md)
