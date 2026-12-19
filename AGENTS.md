# Agent Contract

This file is the stable entry point for AI agents working in `micros`. Human
contributors follow the same engineering contract.

## Mission

Deliver a clean, POSIX-compatible RISC-V64 microkernel operating system using
MINIX structures and algorithms as the engineering reference. Both the v0.1
single-hart shell baseline (`test-qemu-shell`: `init`, `sh`, `echo`, `cat`,
`ls`, `ps`) and the complete v1.0 IEEE Std 1003.1-2024 + XSI 4-hart 11-service
full-OS + multi-board FDT/storage/packaging system (Milestones 0-15) are
delivered and retained as regression baselines; active v2.0 work focuses on
`kernel/`, `servers/`, and user-space drivers while freezing self-authored
`user/posix_*` expansion and transitioning userland to **NetBSD** + upstream
Clang/LLD per [ADR-0267](docs/adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md)
and [the roadmap](docs/roadmap.md).

## First-principles and evidence discipline

Every design, refactor, bug fix, and review in `micros` must obey two
non-negotiable engineering rules:

- **First-principles analysis**: derive designs from fundamental hardware/ISA
  contracts (RISC-V64, OpenSBI, Sv39, PLIC, MMIO/DMA), authority and ownership
  boundaries, concurrency invariants, and global dependency topology. Plan
  coherent capability sets across milestones rather than choosing work greedily
  or patching symptoms in isolation.
- **Evidence discipline**: verify every assumption against the live codebase,
  callers, build/test consumers, and empirical measurements before editing.
  Substantiate every design claim, bug diagnosis, and completion report with
  exact file paths, symbols, commands, and observed outputs. Never infer
  behavior from memory when source or hardware/QEMU can be checked directly,
  and never report success for a check that was not executed.

## Active role

Determine the role before acting.

### Authoring role

An authoring agent researches, designs, implements, tests, commits, and opens
pull requests following [ADR-0147](docs/adr/0147-pragmatic-delivery-and-v0-1-unblocking.md)
and the work loop below.

### Independent review role

An independent reviewer is read-only:

- read the complete current change and relevant canonical context;
- verify architecture, correctness, authority, ownership, failure handling,
  test evidence, and scope;
- report only substantive findings with evidence and the smallest correction;
- distinguish correctness issues from optional preferences;
- never edit, commit, push, merge, or start implementation work;
- state explicitly when no substantive issue remains.

Reviewer instructions take precedence over the authoring work loop when the
current task is a review.

## Required context order

Before planning or editing:

1. Read [README.md](README.md).
2. Read [the system invariants](docs/architecture/system-invariants.md).
3. Read [the system overview](docs/architecture/system-overview.md).
4. Read [the development DAG](docs/architecture/development-dag.md).
5. Read [the roadmap](docs/roadmap.md).
6. Read [the ADR index](docs/adr/README.md) and ADRs relevant to the touched
   subsystem (including [ADR-0147](docs/adr/0147-pragmatic-delivery-and-v0-1-unblocking.md)).
7. Read [the testing strategy](docs/testing-strategy.md).
8. Read [the AI-native workflow](docs/development/ai-native-workflow.md).

Do not infer architecture from MINIX when an Accepted `micros` ADR defines a
different choice.

## Source-of-truth order

When documents disagree, use this order:

1. Accepted ADRs
2. Architecture documents
3. Current milestone and development DAG
4. Task or issue acceptance criteria
5. Pull request description

Update contradictory documentation in the same pull request.

## Authoring work loop

Under [ADR-0147](docs/adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), one
coherent outcome is delivered in **one pull request by default**.

1. Branch from current `main` for one coherent, dependency-ready outcome.
2. When introducing a major cross-service ABI, privilege boundary, or
   architectural policy change, record the decision in an ADR (a separate
   design-only PR is optional and reserved for large architectural shifts).
   Routine features, refactors, optimizations, and bug fixes do not require a
   new ADR.
3. Implement in small, green, bisectable commits using test-first development:
   - write a failing native unit/model test or QEMU test at the right layer;
   - implement the clean minimum behavior to make it pass;
   - keep design docs and code updated together in the same PR when minor
     details evolve (do not abandon branches over routine refinements).
4. Run the applicable checks (`tools/check_docs.py`, native unit/model tests,
   and affected QEMU tests) and record exact commands and results.
5. Obtain an independent review for substantive changes, fix technically
   justified findings, and re-verify before merging.

## Test-first and verification rules

- Test observable contracts, invariants, and real hardware/QEMU behavior rather
  than brittle private source spelling or lexical token offsets.
- Portable algorithms and state machines start with native unit or randomized
  model tests (built with sanitizers on host).
- Traps, MMU behavior, privilege transitions, context switching, interrupts,
  and target assembly require real QEMU component or integration tests.
- Every bug fix starts with a regression test reproducing the failure.
- Tests must be deterministic. Do not use sleeps to establish correctness.
- Randomized tests print a replayable seed and operation trace.
- Never claim success for a command that was not run.
- Do not add new lexical-offset observation bindings, frozen file-list layout
  tests, or redundant documentation ceremonies.

## Architectural guardrails

- Target RISC-V64 QEMU `virt`, OpenSBI, and Sv39 (preserving the single-hart
  v0.1 baseline alongside the 4-hart SMP full-OS profile).
- Use C17 plus narrowly scoped RISC-V assembly.
- Keep process, thread, endpoint, and hart objects distinct.
- Keep privileged policy out of the kernel unless an Accepted ADR defines a
  bounded bootstrap exception.
- Treat IPC payloads as data, never as cross-process pointer authority.
- Use direct grants and the documented non-transitive data paths.
- Preserve generation checks, privilege profiles, reply-token ownership, and
  prepared-address-space sealing.
- Keep v0.1 single-thread / single-hart limits as checked profile policy, not
  structural equivalence, and preserve rank-ordered SMP lock invariants on
  multi-hart profiles.
- Avoid quadratic or full-capacity scans on ordinary runtime hot paths.
- Follow **Parse, Don't Validate** ([ADR-0266](docs/adr/0266-parse-dont-validate-and-defensive-bloat-removal.md)):
  parse untrusted inputs (syscall registers, IPC payloads, FDT, ELF, disk/net
  wire bytes) once at the entry boundary into canonical typed structs/resolved
  handles; never re-validate trusted internal structs, pass redundant `NULL`
  checks on static singletons, or run whole-table invariant scanners on
  ordinary runtime paths.
- Enforce all [system invariants](docs/architecture/system-invariants.md),
  including zero implicit freestanding RV64 memory libcalls in `arch/`,
  `kernel/`, `servers/`, and `lib/virtio/` (`tools/check_no_libcalls.py`), and
  use concise subsystem prefixes (never `micros_`/`MICROS_`) for new or
  refactored internal symbols outside the public cross-boundary ABI.

## Repository behavior

- All committed project content is English (and pure ASCII in Markdown files).
- Keep durable architectural decisions in ADRs, not only in chat or comments.
- Keep build and validation commands discoverable from version-controlled
  documentation.
- Update directly related documentation in the same pull request.
- Prefer explicit errors over silent fallback or success-shaped failure.
- Preserve unrelated working-tree changes.

## Author completion report

At task completion, report:

- outcome;
- files or interfaces changed;
- exact validation performed;
- review result (if reviewed);
- remaining work belonging to a later documented task.
