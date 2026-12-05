# ADR-0147: Pragmatic Delivery, Contract-First Verification, and v0.1 Unblocking

- Status: Accepted
- Date: 2026-12-05
- Refines: ADR-0013, ADR-0031, ADR-0032, ADR-0080, ADR-0081, ADR-0123
- Supersedes:
  - Mandatory two-PR (design-PR then implementation-PR) splitting for routine
    outcomes (ADR-0033);
  - Mandatory branch abandonment and restart upon discovering minor design
    refinements during implementation (ADR-0033);
  - Requiring a new ADR for every localized refactor, transfer helper swap, or
    micro-optimization;
  - Blocking v0.1 (`Node Q`) behind the remaining pre-`BASE01` micro-correction
    nodes (`TTY03`, `RAM01`-`RAM05`, `VFS01`-`VFS05`, `LIFE01`-`LIFE02`),
    `BASE01`, `STACK13`, and `RECERT01` acceptance barriers (ADR-0080);
  - Lexical-offset C source rewriting (`native_observations.json` and its
    Python observation orchestrators), frozen file-list / AST source-layout
    tests (`test_*_source_layout.py`), and the custom Python static stack
    prover (`stack_bound_*.py`) as ordinary development gates
    (ADR-0051 through ADR-0073, ADR-0083, ADR-0084, ADR-0085, ADR-0086).

## Context

Between 2026-10-05 and 2026-10-15, `micros` progressed rapidly from an empty
repository to a working RISC-V64 microkernel with Sv39 page tables, preemption,
generation-safe IPC, direct grants, a static bootstrap launcher, VM, PM, TTY,
RAMFS, VFS, and six-service dynamic ELF spawn (`test-qemu-elf-spawn`).

Between 2026-10-18 and 2026-11-16, over 130 pull requests merged without
delivering a single new user-visible operating system capability onto `main`.
While the completed 37 correction nodes (`COPY01` through `TTY02`) genuinely
eliminated the severe hot-path full-table validation bottlenecks in the kernel,
VM, PM, and TTY, repository-wide measurements at commit `b071820` showed that
process and white-box test overhead had eclipsed the operating system itself:

- Total repository size: 1,681 files, 507,468 lines.
- Production OS code (`arch/`, `include/`, `lib/`, production `kernel/`,
  `servers/`): ~100,601 lines (19.8%).
- Non-production overhead (`tests/`, `kernel/tests/`, `docs/`, `tools/`,
  `CMakeLists.txt`): ~406,867 lines (80.2%), including 146 ADRs, an 8,231-line
  root `CMakeLists.txt`, a 34,921-line `tests/host/native_observations.json`
  pinning exact lexical token offsets inside C functions, 14,451 lines of
  `*_source_layout.py` file-list/AST locks, and 18,016 lines of custom Python
  stack-graph proof machinery.

Any substantive feature work -- including completing v0.1 (`init`, `sh`,
`echo`, `cat`, `ls`, `ps`) or moving into Milestone 7 (DS/RS) and Milestone 8
(VirtIO block and persistent storage) -- breaks thousands of lines of brittle
white-box assertions tied to exact file lists, struct sizes, and token offsets.
Continuing under the two-PR-per-micro-node model would require roughly 38 more
pull requests merely to reach v0.1, and thousands of pull requests to reach the
later milestones.

## Decision

### 1. Single-PR delivery by default

One coherent outcome is delivered in one pull request by default, combining
the required design updates, tests, and implementation in small, bisectable
green commits.

A separate design-only PR remains appropriate (and optional) only when a change
introduces a major cross-service ABI, a new security/authority boundary, or a
multi-milestone architectural shift.

If implementation reveals a minor specification gap or adjustment, update the
design document and code together in the same PR and review the resulting diff.
Do not abandon the branch and restart from scratch for routine refinements.

### 2. ADRs are reserved for durable architectural decisions

Write a new ADR only when establishing or changing a durable architectural
boundary, cross-service protocol/ABI, privilege/isolation model, or major
project policy. Routine refactors, localized performance fixes, helper
deduplication, and test maintenance do not require an ADR or three companion
design/research documents.

### 3. Unblock v0.1 (`Node Q`) immediately

The 37 completed baseline corrections (`COPY01`, `PLAT01`-`PLAT03`,
`MEM01`-`MEM05`, `OBJ01`-`OBJ02`, `IPC01`-`IPC04`, `GRANT01`-`GRANT03`,
`BOOT01`-`BOOT03`, `VM01`-`VM06`, `PM01`-`PM04`, `TTY01`-`TTY02`) already
fixed the critical kernel, memory, IPC, VM, PM, and TTY hot paths.

Production `init`, `sh`, `echo`, `cat`, `ls`, and `ps` (`Node Q` / Step 15)
are immediately unblocked and proceed directly to complete v0.1:

- Implement the accepted Node-Q contract (`docs/architecture/init-shell.md`)
  while directly fixing all seven real B13 findings (`B13-F001` through
  `B13-F007`), including iterative bounded three-way quicksort
  (`micros_bounded_sort`), alias-safe stage-once `micros_application_write_all`
  for `cat`, streaming `echo`, adjacent duplicate checking in `ls`, binary
  parent lookup in `ps`, and non-quadratic PM snapshot publication.
- Reclassify the remaining unmerged B09-B12 baseline items (`TTY03`,
  `RAM01`-`RAM05`, `VFS01`-`VFS05`, `LIFE01`-`LIFE02`) and the `BASE01`,
  `STACK13`, and `RECERT01` acceptance-only ceremonies from v0.1 blockers to
  non-blocking backlog items to address opportunistically or when measured
  bottlenecks require them.

### 4. Contract-first verification instead of white-box source freezing

Keep all high-value behavioral, model, artifact, and target verification:

- Native C unit and property tests (with ASan/UBSan on host);
- Persistent randomized state-machine reference models (`ipc`, `tty`, `ramfs`,
  `vfs`, `elf-spawn`, `pm`, `scheduler`, `grant`, `kernel-objects`);
- Real RISC-V64 QEMU component, integration, and end-to-end tests;
- ELF section/permission, user-ELF, and application-ELF static checkers;
- RAMFS seed and service-fixture generators and their unit tests;
- Documentation and graph integrity checks (`tools/check_docs.py`).

Retire the brittle white-box layers that lock C source spelling, file layouts,
and lexical token offsets:

1. **Retire lexical-offset source rewriting**: remove
   `tests/host/native_observations.json`, `native_observations.py`,
   `work_count_*.py`, and the Python-driven `selected_*` / `check_selected_*`
   source-rewriting orchestrators. Algorithmic properties and complexity
   regressions are tested directly in native C unit tests with explicit inputs
   or simple test-only counters, never by matching lexical loop offsets in JSON.
2. **Retire frozen file-list / AST layout tests**: remove
   `tests/host/test_*_source_layout.py` and companion source-spelling parsers.
   Module boundaries remain engineering guidance enforced during code review,
   not brittle filename-tuple locks.
3. **Replace the custom Python stack prover and GDB-coupled white-box
   controllers with compiler-native bounds and ordinary QEMU tests**:
   retire `tools/stack_bound_*.py`, `tools/stack_artifact_*.py`,
   `tools/check_stack_evidence.py`, `tests/stack/*`, and the two GDB-coupled
   white-box controllers (`tools/check_terminal_failures.py` /
   `test-qemu-terminal-failure` and `tools/check_panic_traces.py` /
   `test-qemu-panic-trace`) that depended directly on the stack-prover and
   source-binding modules. Panic, UART console handoff/seizure, and panic
   stack-trace behavior remain covered by `test-qemu-panic`,
   `test-qemu-uart-console`, `panic-control`, and `panic-trace`. Enforce
   bounded stack frames directly through the RISC-V compiler
   (`-Wframe-larger-than=`, with tighter bounds on applications, static
   services, and emergency-stack panic/fault translation units) and
   `-fstack-usage` inspection when needed.

### 5. Vertical slices for Milestones 7 through 11

After v0.1 reaches a clean, automated QEMU interactive shell, later milestones
(DS/RS, VirtIO block and persistent filesystem, POSIX system semantics, and
POSIX shell/utilities) proceed in vertical user-visible slices. Modularize the
root `CMakeLists.txt` once v0.1 is green to keep build maintenance fast.

## Consequences

- Architectural guardrails remain unchanged: RISC-V64 QEMU `virt`, OpenSBI,
  Sv39, distinct process/thread/endpoint/hart objects, direct grants,
  non-transitive data paths, generation checks, privilege profiles, one-shot
  reply tokens, and deterministic native + QEMU testing.
- Test runs become fast, readable, and resilient to normal refactoring and
  feature development.
- v0.1 (`init`, `sh`, `echo`, `cat`, `ls`, `ps`) can be delivered and verified
  in QEMU immediately rather than waiting behind dozens of mechanical patch PRs.
- Historical ADRs (`0001` through `0146`) and audit records remain preserved in
  Git and `docs/` for provenance; they are not silently rewritten.

## References

- [ADR-0033](0033-reviewed-design-before-implementation.md)
- [ADR-0079](0079-production-init-shell-and-basic-commands.md)
- [ADR-0080](0080-minix-structural-and-algorithmic-baseline.md)
- [ADR-0123](0123-current-contract-validation.md)
- [Roadmap](../roadmap.md)
- [Testing strategy](../testing-strategy.md)
- [AI-native workflow](../development/ai-native-workflow.md)
