# Documentation

Start with the guide for the question you need to answer. General guides
describe the current system and workflow; subsystem contracts provide the
exact details. Historical research and accepted decision records are not
repeated as status narratives in every guide.

## Reading map and ownership

| Question | Canonical document | Keep elsewhere |
| --- | --- | --- |
| What is the project? | [Repository README](../README.md) | Detailed architecture, complete command catalogs |
| What is delivered and what remains? | [Roadmap](roadmap.md#current-status) and [POSIX.1-2024 capability matrix](conformance/posix-2024-capability-matrix.md) | Individual PR restart stories |
| Which audit findings are closed and which correction is next? | [Correction register](archive/research/minix-complete-baseline-findings-and-correction-dag.md#current-correction-progress) | Copied finding counts in several guides |
| What invariants must every change preserve? | [System invariants](architecture/system-invariants.md) | Per-PR notes or informal chat checklists |
| How do components and authorities interact? | [System overview](architecture/system-overview.md) | Implementation history and CLI instructions |
| Which dependencies gate implementation? | [Development DAG](architecture/development-dag.md) | A second runtime/state-machine specification |
| How do I build and execute checks? | [Build guide](development/building.md) and [physical board bring-up guide](development/physical-board-bringup.md) | Repeated architecture and test transcripts |
| What evidence and QEMU/model workflows are required? | [Testing strategy](testing-strategy.md) | Per-PR run IDs, durations and reviews |
| How are tasks designed, validated and reviewed? | [AI-native workflow](development/ai-native-workflow.md) | Duplicated rules in prompts or new instruction files |
| Why was a decision made? | [ADR index](adr/README.md) | Silent edits to an Accepted decision |
| What proved one outcome? | Its original PR and linked subsystem acceptance record | Growing chronological appendices in general guides |

[AGENTS.md](../AGENTS.md) remains the agent entry point and defines the
required context order. [CONTRIBUTING.md](../CONTRIBUTING.md) is the human
entry point. All committed project content is English.

## Architecture

### Runtime and subsystem contracts

| Area | Contracts |
| --- | --- |
| Platform and failure diagnostics | [Diagnostic histories](architecture/diagnostic-history.md), [terminal failure](architecture/terminal-failure.md), [panic stack trace](architecture/panic-stack-trace.md) |
| Physical memory and kernel mappings | [Bootstrap allocation](architecture/bootstrap-allocation.md), [mapping topology](architecture/kernel-mapping-topology.md), [selected ownership](architecture/selected-frame-ownership.md) |
| User roots and ownership lifecycle | [Selected address spaces](architecture/selected-user-address-space.md), [release and wired handoff](architecture/selected-release-and-wired-handoff.md) |
| Objects and scheduling | [Selected object/hart validation](architecture/selected-object-and-hart-validation.md), [common scheduler return](architecture/common-scheduler-return.md) |
| IPC and grants | [Blocking IPC](adr/0030-minix-baseline-blocking-ipc.md), [selected IPC validation](architecture/selected-ipc-validation.md), [linear deadlock](architecture/linear-ipc-deadlock.md), [direct reply binding](architecture/direct-reply-token-binding.md), [head-only sender queues](architecture/head-only-ipc-sender-queues.md), [grant registry](adr/0038-kernel-managed-direct-grant-registry.md), [selected grant validation](architecture/selected-grant-validation.md), [checked copies](adr/0039-page-bounded-checked-grant-copy.md), [unified syscall ABI](adr/0041-unified-risc-v-grant-syscalls.md) |
| Static startup and VM | [Service runtime](adr/0042-freestanding-user-service-runtime.md), [launcher](adr/0043-static-bootstrap-launcher.md), [indexed transitions](architecture/indexed-bootstrap-transitions.md), [selected command validation](architecture/selected-bootstrap-command-validation.md), [VM handoff](adr/0045-static-vm-bootstrap-and-handoff.md), [selected VM validation](architecture/selected-vm-validation.md), [mapping-plan uniqueness](architecture/vm-mapping-plan-uniqueness.md), [Retained load plan](architecture/retained-vm-load-plan.md), [Frame allocation](architecture/vm-frame-allocation.md), [Snapshot lifetime](architecture/vm-snapshot-lifetime.md) |
| PM and executable lifecycle | [PM model](adr/0046-pm-process-lifecycle-and-spawn-metadata.md), [post-handoff spawn](adr/0050-post-handoff-elf-spawn.md), [coordinator](architecture/pm-spawn-coordinator.md), [application runtime](architecture/application-runtime.md), [ELF-spawn integration](architecture/elf-spawn-integration.md) |
| TTY, RAMFS and VFS | [TTY protocol](adr/0047-tty-console-handoff-and-serial-protocol.md), [selected TTY/raw-input design](architecture/selected-tty-input.md), [RAMFS protocol](adr/0048-ramfs-service-and-vfs-filesystem-protocol.md), [VFS protocol](adr/0049-vfs-service-and-application-io-protocol.md) |
| Accepted TTY output design | [Output FIFO and request lifetimes](architecture/tty-output-and-request-lifetimes.md), implemented in #294 |
| Production user environment (v0.1) | [Init and shell](architecture/init-shell.md), unblocked by [ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) |
| Runtime compiler primitives | [Memory primitives](architecture/runtime-memory-primitives.md), [bootstrap transfers](architecture/bootstrap-memory-transfers.md), [VM transfers](architecture/vm-memory-transfers.md), [PM transfers](architecture/pm-memory-transfers.md) |

### Source ownership

[Responsibility-based organization](archive/architecture/source-organization.md)
defines module boundaries and review signals.
[The source-module audit](archive/architecture/source-module-audit.md) records
the decomposition outcomes and before-next-touch obligations.

| Family | Current ownership maps |
| --- | --- |
| Memory and VM boundary | [Address spaces](archive/architecture/kernel-address-space-source-organization.md), [frame ownership](archive/architecture/frame-ownership-source-organization.md), [kernel VM handoff](archive/architecture/kernel-vm-handoff-source-organization.md), [PM control](archive/architecture/kernel-pm-control-source-organization.md) |
| Kernel control | [Bootstrap](archive/architecture/kernel-bootstrap-source-organization.md), [trap/syscall](archive/architecture/trap-syscall-source-organization.md), [scheduler](archive/architecture/kernel-scheduler-source-organization.md), [objects](archive/architecture/kernel-object-source-organization.md) |
| Communication | [Endpoints](archive/architecture/kernel-endpoint-source-organization.md), [IPC](archive/architecture/kernel-ipc-source-organization.md), [grants](archive/architecture/grant-data-plane-source-organization.md) |
| Services and evidence | [VM](archive/architecture/vm-service-source-organization.md), [PM](archive/architecture/pm-service-source-organization.md), [TTY](archive/architecture/tty-source-organization.md), [RAMFS](archive/architecture/ramfs-source-organization.md), [VFS tests](archive/architecture/vfs-test-source-organization.md) |
| Host tools and physical layout | [ELF checker](archive/architecture/user-elf-checker-source-organization.md), [QEMU runner](archive/architecture/qemu-runner-source-organization.md), [kernel directories](architecture/kernel-directory-layout.md) |

Completed decomposition records retain their original migration evidence.
Current private dependencies, state/ABI ownership and independent models
remain authoritative; obsolete whole-body transport follows ADR-0123's
supersession boundary, not the original historical freeze.

## Validation and development

| Intent | Contract |
| --- | --- |
| Current validation owners, retained cases and failure boundaries | [Current-contract validation](architecture/current-contract-validation.md) |
| Primitive counters and observation integrity | [Operation-count evidence](architecture/operation-count-evidence.md) |
| Static/observed stack closure and future B13 admission | [Stack-bound evidence](architecture/stack-bound-evidence.md) |
| Optional exact-context receipts and build classification | [Validation evidence](architecture/validation-evidence.md) |
| Supported interpreter and closed host runtime | [Python runtime](architecture/python-host-runtime.md) |
| Hosted Linux GitHub Actions CI (`ADR-0252`) and superseded historical designs | [ADR-0252](adr/0252-hosted-linux-github-actions-ci.md), [historical macOS design](development/github-actions-ci.md), [historical parallel design](development/parallel-ci-validation.md) |
| Measurements and diagnosed cost | [Current overhead](research/current-validation-overhead.md), [earlier feedback cost](research/validation-feedback-cost.md) |

## Research

### Baseline, audit and remaining scope

- [MINIX dependency analysis](research/minix-dependency-analysis.md):
  fixed reference, cyclic runtime dependencies and bootstrap adaptations.
- [Structural/algorithmic baseline](adr/0080-minix-structural-and-algorithmic-baseline.md)
  and [transition study](archive/research/minix-structural-algorithm-transition.md).
- [Complete audit contract](archive/research/minix-complete-baseline-audit.md),
  [findings and correction DAG](archive/research/minix-complete-baseline-findings-and-correction-dag.md):
  fixed audit rows, links to all B01-B14 studies and current closure.
- [Staged-omission manifest](research/posix-staged-omission-manifest.md):
  exactly-once replacement points for deferred MINIX/POSIX mechanisms.
- [Complete POSIX goal](adr/0081-complete-posix-compatible-system-goal.md):
  final external behavior, distinct from the first shell milestone.
- [Evidence-foundation acceptance](research/evidence-foundations-recertification.md):
  EV04 and the separately unaccepted hosted-CI outcome.

### Mechanism studies

| Family | Fixed-reference research |
| --- | --- |
| Platform | [Diagnostic history](archive/research/minix-diagnostic-history.md), [UART/failure](archive/research/minix-terminal-failure-baseline.md), [trace](archive/research/minix-panic-stack-trace.md) |
| Memory | [Allocation](archive/research/minix-bootstrap-allocation.md), [kernel mapping](archive/research/minix-kernel-mapping-topology.md), [ownership](archive/research/minix-selected-frame-ownership.md), [address spaces](archive/research/minix-selected-user-address-space.md), [release/handoff](archive/research/minix-selected-release-and-wired-handoff.md) |
| Objects/scheduler | [Original scheduler](archive/research/minix-scheduler-and-context-switch.md), [selected object/hart](archive/research/minix-selected-object-and-hart-validation.md), [common return](archive/research/minix-common-scheduler-return.md) |
| IPC/grants | [Endpoints/IPC](archive/research/minix-endpoint-and-ipc.md), [selected IPC validation](archive/research/minix-selected-ipc-validation.md), [linear deadlock](archive/research/minix-linear-ipc-deadlock.md), [direct reply binding](archive/research/minix-direct-reply-token-binding.md), [head-only sender queues](archive/research/minix-head-only-ipc-sender-queues.md), [IRQ notification](archive/research/minix-irq-notification.md), [grants/safe copy](archive/research/minix-direct-grants-and-safecopy.md), [selected grant validation](archive/research/minix-selected-grant-validation.md), [wired resolution](archive/research/minix-post-handoff-wired-address-resolution.md), [user syscalls](archive/research/minix-user-grant-syscall-boundary.md) |
| Startup/services | [User runtime](archive/research/minix-user-service-runtime.md), [RS/SEF](archive/research/minix-rs-sef-bootstrap.md), [bootstrap indices](archive/research/minix-indexed-bootstrap-transitions.md), [selected bootstrap commands](archive/research/minix-selected-bootstrap-command-validation.md), [VM](archive/research/minix-vm-bootstrap-and-handoff.md), [selected VM validation](archive/research/minix-selected-vm-validation.md), [VM mapping-plan uniqueness](archive/research/minix-vm-mapping-plan-uniqueness.md), [Retained VM load plan](archive/research/minix-retained-vm-load-plan.md), [VM frame allocation](archive/research/minix-vm-frame-allocation.md), [VM snapshot lifetime](archive/research/minix-vm-snapshot-lifetime.md), [PM](archive/research/minix-pm-process-lifecycle.md), [TTY raw input](archive/research/minix-selected-tty-input.md), [filesystem protocol](archive/research/minix-vfs-mfs-filesystem-protocol.md), [VFS routing](archive/research/minix-vfs-process-descriptor-and-device-routing.md) |
| Evidence and primitives | [Driver](archive/research/minix-validation-driver-baseline.md), [operation counts](archive/research/minix-operation-count-evidence.md), [stack bounds](archive/research/minix-stack-bound-evidence.md), [copy/fill](archive/research/minix-runtime-memory-primitives.md), [bootstrap transfers](archive/research/minix-bootstrap-memory-transfers.md), [VM transfers](archive/research/minix-vm-memory-transfers.md), [PM transfers](archive/research/minix-pm-memory-transfers.md) |

Source-organization studies are linked from their corresponding ownership
maps above. The full [research directory](research/) preserves audit manifests,
measured reproductions and historical correction investigations.

## Historical records and decisions

Do not delete or silently rewrite Accepted ADRs to hide superseded decisions.
The [ADR index](adr/README.md) records status; later ADRs define exact
supersession. An ADR's design-time statement that implementation has not
started is a historical phase record, not today's project status.

ADR-0123 retires the operational catalog/binding/journal protocols in
[EV01](architecture/evidence-authority-transition.md),
[packed identities](architecture/packed-evidence-identities.md),
[relocated payloads](architecture/relocated-evidence-payloads.md),
[standalone validator binding](architecture/standalone-frame-validator-binding.md),
[memory-native bindings](archive/architecture/memory-native-source-authority.md),
[selected-ownership bindings](archive/architecture/selected-ownership-native-source-authority.md),
[address-space bindings](archive/architecture/selected-address-space-native-source-authority.md),
[ownership observations](architecture/selected-ownership-observation-authority.md),
[release/handoff bindings](archive/architecture/selected-release-handoff-native-source-authority.md),
[object/panic bindings](archive/architecture/object-and-panic-source-authority.md),
[old source-view providers](architecture/validation-feedback.md) and
[historical trace execution scopes](architecture/panic-trace-execution-scopes.md).
Those records remain available for provenance, not as prerequisites to replay.
Their independent runtime, observation and machine obligations remain where
the current validation contract explicitly retains them.

When updating documentation, change the owner of the fact and link to it.
Keep current status concise, exact contracts in their subsystem document,
and per-attempt commands/trees/reviews in the PR. Git history retains removed
duplicate prose; do not create another archive copy or status registry just
to preserve repeated narration.
