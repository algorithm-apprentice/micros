# MINIX Selected Kernel PM-Control Baseline

## Scope and fixed sources

This is PM03's B08-F005 study under
[ADR-0080](../../adr/0080-minix-structural-and-algorithmic-baseline.md).
Its design is [ADR-0143](../../adr/0143-selected-kernel-pm-control-validation.md);
the [command contract](../../architecture/selected-kernel-pm-control.md) owns
the replacement, not this historical observation.

```text
micros source: a001bea0c28f45cc1029714fff5233bbffd3f186
micros tree:   1cdfebd4bf5ad5b099e85f23ab4915e75596d6c5
MINIX source:  4db99f4012570a577414fe2a43697b2f239b699e
```

The local reference is `/Users/alephling/Repo/minix`; its HEAD and clean
tracked/index state were checked before reading. No web copy or reference
source is imported. PM02 #286 is the preceding preferred outcome.

## Fixed MINIX mechanism

| Source | Observed behavior, structure and work |
| --- | --- |
| `minix/kernel/system.c:95-161` | `kernel_call_dispatch` checks one call number and the captured caller's kernel-call mask before one vector dispatch. `kernel_call` copies one message and replaces its source with the real caller endpoint. Neither audits all processes, mappings or privileges. |
| `minix/kernel/proc.c:1828-1864` | `isokendpt_f` decodes one slot, bounds it, requires nonempty state and compares the complete endpoint generation. This is direct selection, not a table search. |
| `minix/kernel/system/do_fork.c:26-135` | `do_fork` validates the parent and selected empty child, requires the parent's receiving state, copies one process record, advances endpoint generation and resets child state. Scheduling, privilege and optional VM inhibition prevent early execution. The copied record/FPU state is fixed mechanism storage, not a population audit. |
| `minix/kernel/system/do_privctl.c:27-196` | Exact caller privilege and selected target admission precede allow/disallow or privilege installation. User installation selects the shared user privilege record. System installation has separate privilege allocation, mask and resource work; it is not repeated for every process command. |
| `minix/kernel/system/do_exec.c:20-59` | `do_exec` resolves one endpoint, updates one context and diagnostic name, removes old receive blocking and resets FPU state. The bounded name copy is not executable policy or an all-root validation. |
| `minix/kernel/system/do_schedctl.c:7-45`, `do_schedule.c:9-30` | Scheduling uses a selected process and, for `do_schedule`, its exact scheduler caller. |
| `minix/kernel/system.c:642-704`, `minix/kernel/proc.c:1595-1640` | `sched_proc` checks policy and changes the selected process; enqueue appends through the assigned CPU/priority head and tail. Updating an already runnable process can also dequeue it. |
| `minix/kernel/system/do_runctl.c:17-77` | Stop/resume resolves one target and changes its inhibition, with explicit delayed-stop behavior for sending/tracing. The normal reply-blocked exit does not need a ready-queue removal. |
| `minix/kernel/system/do_clear.c:17-77`, `minix/kernel/system.c:540-612` | Final clear releases mechanisms, checks IRQ hooks and removes IPC references. `clear_ipc_refs` really enumerates the process table and may remove dependent senders from queues. This is affected-lifetime work, not evidence that complete teardown is constant. |

Common dispatch, endpoint selection, context installation and tail enqueue
have constant selected-record work, apart from the fixed message/context
copies. Ready-queue removal can visit a queue prefix. Final clear adds IRQ,
process, asynchronous-message and queue cleanup; repeated sender unlinking
can cost a process-by-queue term. No average/amortized claim removes that
worst case. The routines use bounded local records/pointers, not a new
population-sized validation snapshot.

MINIX's generation wrap, shared kernel process/thread representation,
destructive exec, mutable privilege installation and broader asynchronous/
signal/IRQ cleanup are not imported. Accepted `micros` identity, direct
spawn, immutable profiles and token-bound owner boundaries govern.

## Current operation-13 trace

`kernel/pm/pm_control_syscall.c` first rejects malformed trusted arguments,
decodes the register request and runs
`micros_pm_control_syscall_authority_resolve`. The latter resolves the
captured process/thread before exact PM role/profile/binding classification.
BOOT01 already made the bounded service lookup direct.

Only an authorized caller reaches `runtime_state_is_valid`, which invokes:

```text
micros_bootstrap_runtime_validate
micros_vm_handoff_runtime_validate
micros_pm_control_runtime_validate
micros_grant_runtime_validate
```

The subsequent phase gate requires sealed bootstrap and both handoffs.
The PM runtime audit also walks every managed frame's process-bound owner.
Its complete reservation branch reenters object and VM validation. The
independent `micros_pm_control_runtime_validate_vm_command` path already
provides selected PM-peer admission for VM; it is not PM syscall authority.

### Direct and transitive replacement boundaries

| Current owner | Ordinary complete work to replace |
| --- | --- |
| `pm_control_syscall.c:runtime_state_is_valid` | Four complete runtime audits before dispatch. |
| `pm_control_runtime_core.c:micros_pm_control_runtime_reserve_preflight`, `micros_pm_control_runtime_abort_preflight` | Complete VM validation before phase/token work; busy branches also reach complete activated-pending and shallow-exit wrappers. |
| `pm_control_runtime_core.c:exit_vm_state_is_shallow_valid` | Complete VM validation in the shared reserve/abort stopped/detached phase check. |
| `pm_control_reservation.c:micros_pm_control_reserve_preflight`, `micros_pm_control_abort_preflight` | Complete PM/object admission before selected process work. |
| `pm_control_execution.c:prepare_environment_is_valid` | Complete objects, endpoint/object, VM and scheduler admission before frozen-child preparation. |
| `pm_control_validation.c:micros_pm_control_validate_prepared_shape` | Complete PM/object, endpoint/object, VM and scheduler admission for prepared abort and activation. |
| `pm_control_exit.c:micros_pm_control_exit_begin_preflight`, `validate_stopped_exit` | The same complete composition before selected exit-begin/detach work. |
| `pm_control_exit.c:micros_pm_control_release_exited_preflight` | Complete PM/object and VM validation before selected release. |
| `user_execution.c:prepare_post_handoff_binding` | Complete objects after selecting the new thread, stack and hart. |
| `user_execution_validation.c:micros_user_execution_prepare_post_handoff_context` | Calls `validate_address_space_context`, which enters generic complete root validation before PC/SP checks. |

Keep complete `micros_pm_control_runtime_validate_reservation`,
`micros_pm_control_state_validate_objects` and runtime/VM diagnostic
wrappers for their explicit full callers. Change the ordinary call edges,
not their complete semantics. The generic context validator still serves
bootstrap preparation. The PM-control scalar validator inspects one
216-byte object and remains a required bounded guard.

The explicit complete target PM callers include the PM component report,
ELF-spawn snapshot and VM scratch-preemption setup/report. They are not
ordinary operation-13 admission and must remain.

### Command and mutation order

| Command | Current command-local order after common admission |
| --- | --- |
| `RESERVE` | VM/reservation phase -> retained output -> cyclic process/counter capacity -> reserve commit -> output. |
| `ABORT_RESERVED` | VM/reservation phase -> exact reservation/token/generation -> abort commit. |
| `PREPARE_EXECUTION` | Retained output -> frozen PM/VM/endpoint/thread plan -> target context/stack preflight -> stack clear -> PM prepare commit -> `fence.i` -> output. |
| `ABORT_PREPARED` | Prepared token/shape -> thread generation disposition -> non-failing rollback to frozen. |
| `ACTIVATE` | Prepared token/shape -> endpoint/mapping/runnable publication and reservation consumption. |
| `EXIT_BEGIN` | Retained output -> active application and blocked PM call -> source-only preflight -> permanent stop/exit token -> output. |
| `EXIT_DETACH` | Stopped token/shape -> grant plan -> checked IPC close -> grant commit -> thread/context detach and VM detached marker. |
| `RELEASE_EXITED_PROCESS` | Detached token -> empty process/VM record -> generation disposition -> process release and exit clear. |

Process reservation rotates independently from PM records. Thread preparation
still searches from slot zero. `resolve_sole_application_thread` scans all
128 thread slots even though OBJ01's maintained `sole_thread` is available.
That search and the implicit validation preconditions must not be confused
with the genuinely necessary IPC reference scan.

## Reusable mechanisms and necessary adaptations

| Mechanism | Current source and implication |
| --- | --- |
| Selected static PM binding | `bootstrap_control_core.c:micros_bootstrap_control_select_sealed_service` preserves the full binding/runtime/object relation, but returns `STATE` for known non-sealed phases. Do not blindly convert that result to fatal corruption. |
| Selected PM/VM relation | `pm_control_runtime_core.c:micros_pm_control_runtime_validate_vm_reservation` handles empty, loading, frozen, prepared, activated-pending and exit relations without a world audit. Its record bounds precede entry traversal. |
| Registry/thread/hart/queue admission | `scheduler_core.c` and `scheduler_core_queue.c` own selected metadata, context, current and queue-end checks. First-time scheduler admission is unsuitable for an already assigned prepared thread. |
| Selected slot absence | MEM05's `ownership->process_frames[slot]` and GRANT02's `grants->participants[slot]` expose canonical empty roots. Together with exact endpoint/VM rows they replace a global search for resources of a reused slot. |
| Grant readiness/cancellation | `grant.c:micros_grant_preflight_context` checks metadata through actual endpoint/object owners; GRANT02 cancellation already validates only incident records and the post-close plan. |
| Complete selected child mapping | `user_address_space_validation.c:micros_user_address_space_validate_vm_table_plan_locked` checks four actual tables, exact planned leaves, owner membership/count equality and the kernel root through selected scratch. VM02 owns this implementation. |
| Wrong reusable entry | VM teardown requires the active root to be VM's root and creates a destructive plan. PM is current during execution preparation, so reuse its certificate, not that wrapper. |

PM03 therefore needs GRANT02 and VM02 as explicit additional predecessors.
Both are already merged. The correction adds no new prerequisite outcome;
MEM05 is already a transitive predecessor through OBJ01.

## Difference classification

| Difference or retained mechanism | Classification | Reason and bound |
| --- | --- | --- |
| Captured caller, direct endpoint and selected operation checks | Baseline parity | Same dispatch/selection family; no unrelated population audit. |
| Separate generation-safe process/thread/endpoint/hart objects | Required adaptation | Accepted isolation and future policy separation; exact handles remain distinct. |
| Direct hidden spawn rather than fork/destructive exec | Staged substitution | SOM-06 remains the later replacement; no process-copy or exec policy is added here. |
| Immutable application privilege and kernel bootstrap scheduling policy | Staged substitution | Existing bounded policy remains until the accepted scheduler/privilege outcomes; PM cannot select another profile or priority. |
| Non-wrapping tokens, quarantine and failure-atomic command plans | Compatible extension | Fixed identity/state work and bounded automatic plans; no persistent validation lease. |
| Complete selected child mapping and slot-derived stack proof | Required adaptation | Privileged PTE construction/sealing and RV64 execution need exact mapping/owner evidence. Work belongs to the selected load, not all physical memory or other applications. |
| Endpoint/IPC reference cleanup and indexed incident grants | Required adaptation | Preserve exact non-transitive kernel-owned lifetime cleanup; disclose actual reference/prefix and incident work. |
| Repeated complete system audits and sole-thread rediscovery | Divergence requiring correction | They add unrelated process/thread/frame/registry work to local commands. PM03 replaces precisely these boundaries. |
| Explicit full diagnostics and adversarial corruption checks | Compatible extension | Remain outside ordinary admission; no global invariant is legalized or silently repaired. |

## Time and storage

Let `P=64`, `T=128`, `M<=16` child data pages, `A=4` child table frames,
`S` be selected slot-owner nodes, `I` incident grants, and `Cipc` the actual
existing close/reference-plan work. Also retain MEM03's geometry term.

The old common lower bound is the B08 audit's
`Vboot + Vvmrt + Vpmrt + Vgrant`, before the additional rows above.
`Vpmrt` includes a managed-frame sweep; complete object, VM and root work
can be repeated by nested owners. These are present on healthy commands.

The replacement keeps:

- at most one cyclic `P`-slot search for reserve and one `T`-slot search for
  first-thread preparation, with early termination and unchanged policies;
- direct selected process/thread/endpoint/profile/VM-record checks;
- `O(S)` exact slot-owner relations, not a managed-frame sweep;
- one selected four-table certificate for preparation, including the
  existing fixed-width VM02 plan uniqueness and actual table-entry work;
- `Cipc + O(I+1)` detach work, not a false constant-time exit claim; and
- fixed 16-KiB new-thread stack clearing and existing byte movement.

No randomized average or amortization is needed: these are deterministic
worst-case domains. Busy and malformed paths terminate at their declared
preflight boundary, without publication.

Persistent PM control remains 216 bytes. Existing command/output/grant
plans remain bounded automatic state; the existing per-call pointer view
may add one grant-registry pointer and remains at most 96 bytes. Certificate
adaptation uses existing at-most-16 mapping and table-plan types, selected
scratch and the existing VM02 workspace, not a new frame/process-capacity
buffer. All actual compiler and target stack budgets remain authoritative.

## Evidence consequence

The current `selected-pm` pair measures 23 sources, including only three
kernel PM sources, and deliberately links uninstrumented kernel support.
Its positive kernel audit expectation preserves PM01's former boundary.
That is insufficient evidence for PM03.

Expand its real measured kernel/preflight and whole-auditor closure, while
retaining ordinary/observed agreement and all 38 existing cases. Distinguish
the scalar PM metadata guard from a population audit and observe allocation
prefixes independently. Preserve the full original models and guest
resource scenarios.

The new target work check belongs after the original PM component and
ELF-spawn guest acceptance. It uses actual linked machine calls, complete
finite callback bindings and owned inputs. It does not infer work from
timing, claim a static edge is a dynamic count, launch a second guest or
replace complete stack closure with a work-graph fatal cut.
