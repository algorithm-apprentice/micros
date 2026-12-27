# Documentation

Start with the guide for the question you need to answer. Each fact has one
canonical owner; detailed history and retired pre-ADR-0147 process records live
in Git history (`git show 655a4c24:docs/...`) rather than duplicated guides.

## Reading map and ownership

| Question | Canonical document | Keep elsewhere |
| --- | --- | --- |
| What is the project? | [Repository README](../README.md) | Detailed architecture, complete command catalogs |
| What is delivered and what remains? | [Roadmap](roadmap.md#current-status) and [POSIX.1-2024 capability matrix](conformance/posix-2024-capability-matrix.md) | Individual PR restart stories |
| What invariants must every change preserve? | [System invariants](architecture/system-invariants.md) | Per-PR notes or informal chat checklists |
| How do components and authorities interact? | [System overview](architecture/system-overview.md) | Implementation history and CLI instructions |
| Which dependencies gate implementation? | [Development DAG](architecture/development-dag.md) | A second runtime/state-machine specification |
| How do I build and execute checks? | [Build guide](development/building.md) and [physical board bring-up guide](development/physical-board-bringup.md) | Repeated architecture and test transcripts |
| What evidence and QEMU/model workflows are required? | [Testing strategy](testing-strategy.md) | Per-PR run IDs, durations, and reviews |
| How are tasks designed, validated, and reviewed? | [AI-native workflow](development/ai-native-workflow.md) | Duplicated rules in prompts or new instruction files |
| Why was a decision made? | [ADR index](adr/README.md) | Silent edits to an Accepted decision |

[AGENTS.md](../AGENTS.md) is the agent entry point and defines the required
context order. [CONTRIBUTING.md](../CONTRIBUTING.md) is the human entry point.
All committed project content is English (and pure ASCII in Markdown).

## Architecture and runtime contracts

- [System invariants](architecture/system-invariants.md): single-page
  engineering constitution (ABI, isolation, SMP lock hierarchy, Parse-Don't-Validate,
  zero implicit freestanding libcalls).
- [System overview](architecture/system-overview.md): trust boundaries,
  bootstrap sequence, IPC/grant/VM/PM/VFS/driver architecture, and source layout.
- [Development DAG](architecture/development-dag.md): cycle-breaking
  dependency graph and milestone sequencing.
- [Production init and shell (v0.1)](architecture/init-shell.md): v0.1
  regression baseline contract.
- [CPython 3.15 host runtime](architecture/python-host-runtime.md): closed
  host automation environment ([ADR-0075](adr/0075-cpython-3-15-host-automation-floor.md)).
- Subsystem ABI and architectural contracts live in their Accepted ADRs in the
  [ADR index](adr/README.md) and public headers under `include/micros/`.

## Reference research and conformance

- [MINIX dependency analysis](research/minix-dependency-analysis.md): cyclic
  11-node runtime dependency graph and cycle-breaking bootstrap adaptations.
- [POSIX staged-omission manifest](research/posix-staged-omission-manifest.md):
  exactly-once closure ledger for all 28 deferred MINIX/POSIX mechanisms.
- [POSIX.1-2024 capability matrix](conformance/posix-2024-capability-matrix.md)
  ([JSON source](conformance/posix-2024-capability-matrix.json)): versioned
  machine-checked conformance matrix (`tools/check_posix_conformance.py`).

## Historical records

Accepted architectural decisions are never silently rewritten; later ADRs
explicitly refine or supersede earlier ones. Pre-ADR-0147 process-ceremony
artifacts (completed MINIX audit ledgers, frozen file-list source-organization
locks, lexical-offset observation/evidence studies, superseded macOS CI design
logs, and retired ceremony ADRs) were removed from the live working tree under
[ADR-0280](adr/0280-occams-razor-simplification-program.md) Phase P4 and remain
preserved verbatim in Git history at commit `655a4c24`.
