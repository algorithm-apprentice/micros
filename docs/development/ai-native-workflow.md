# AI-Native Development Workflow

## Purpose

`micros` is developed AI-natively: repository state, architectural decisions,
task boundaries, verification, and review evidence are structured so a human
or AI agent can discover the same constraints and produce the same acceptance
evidence.

AI-native does not mean autonomous code generation without controls. It means
that correctness-relevant context is versioned, discoverable, executable where
possible, and reviewed independently.

## Principles

### First-principles analysis and evidence discipline

Every engineering decision starts from first principles (hardware/ISA
semantics, privilege and ownership boundaries, concurrency/failure invariants,
and global dependency topology) rather than greedy local patches. Before
editing, inspect the live source, all build/test consumers, and empirical
measurements (profiles, sizes, CI timings, or real QEMU behavior). Every
diagnosis, design trade-off, and completion claim must be backed by concrete
code or executed-command evidence, never memory, guesswork, or unrun checks.

### Canonical context

Architecture is not reconstructed from chat history. Accepted ADRs and the
architecture documents are the durable source of truth. Agent instruction
files remain small and point to those sources rather than copying them.

For a MINIX-derived subsystem, canonical context includes the fixed-reference
data structures, algorithms, and complexity ledger required by ADR-0080.
Behavior-only notes are not sufficient implementation authority.

### Bounded tasks

Every implementation task has one outcome and a known position in the
development DAG. A task is ready only when all predecessor tasks are merged.
Separate tasks are not developed in parallel.

### Small green commits

A pull request represents one task outcome, but it is implemented as a sequence
of small commits. Each commit:

- has one purpose that can be explained in one sentence;
- preserves applicable build and test gates;
- leaves ownership and invariants internally consistent;
- is useful for review, rollback, and `git bisect`;
- avoids unrelated cleanup.

The TDD Red state is demonstrated locally and recorded in the pull request. It
does not require preserving a permanently broken commit. When the test alone
would make history red, commit the test together with the smallest Green
implementation. Separate later refactoring into another green commit.

Meaningful green commits remain visible on the pull-request branch during
review. The accepted pull request is squash-merged into one task-outcome
commit on `main`, as defined by ADR-0028.

### Executable feedback

Acceptance criteria are represented by tests or deterministic build checks.
Prose explains why behavior is required; executable feedback demonstrates that
the repository currently provides it.

Repeated verification of development history is not another independent
experiment. The [owned host runner](building.md#native-unit-tests) has explicit
fast/full selection, current-source snapshots and live per-test feedback.
Focused success is not a replacement for the minimum PR gate.

[Current-contract validation](../architecture/current-contract-validation.md),
Accepted under ADR-0123, removes
historical source catalogs, metadata-only naming prerequisites and duplicate
recertification executions. Preserve real Red, independent expectations,
current input/observation checks and the required native, target, integration
and stack evidence. Run one sufficient final planner gate and obtain
independent review; do not recreate the retired author protocol.

### Independent review

The authoring persona does not serve as the only reviewer. A separate review
persona reads the complete diff, reports only substantive findings, and is
re-run after justified corrections until no substantive issue remains.

### Durable handoff

The next contributor should be able to continue from the repository, issue,
and pull request without needing private prompt history.

## Context discovery

An agent begins with [AGENTS.md](../../AGENTS.md), then follows its required
context order. Path-specific files under `.github/instructions` add local
constraints when relevant.

The [documentation reading map](../README.md#reading-map-and-ownership)
identifies each fact's canonical owner. Keep current delivery status in the
roadmap, finding closure in the correction register, architecture in its
contract, runnable commands in the build guide, and exact execution/review
history in the task PR. Link to those owners instead of appending the same
PR chronology to every document.

The repository uses:

- `AGENTS.md` as the tool-neutral agent contract;
- `.github/copilot-instructions.md` as the Copilot repository adapter;
- `.github/instructions/*.instructions.md` for path-specific constraints;
- Accepted ADRs for durable decisions;
- the development DAG and roadmap for task readiness;
- pull requests for change evidence and review history.

Instruction files must not become a second architecture. If an instruction
needs extensive explanation, put the decision in an ADR or architecture
document and reference it.

## Agent roles

### Author

The author researches, updates design, writes tests, implements, validates,
commits, and prepares the pull request. It may merge only after an independent
review reports no substantive issue.

### Independent reviewer

The reviewer is a separate read-only persona. It reads the complete current
change and canonical context, validates acceptance evidence, and reports only
substantive findings. It does not edit, commit, push, merge, implement fixes,
start the next task, or request another review.

Repository and path-specific instructions apply to both roles, so their wording
states invariants rather than assuming the recipient is an author. The explicit
review role overrides authoring workflow steps during a review.

## Task contract

Before implementation, record:

- task ID and milestone;
- predecessor that makes the task ready;
- one measurable outcome;
- scope and explicit non-goals;
- relevant ADRs and invariants;
- fixed-reference data structures, algorithms, and complexity bounds;
- the final replacement point for every staged MINIX/POSIX omission;
- expected files or interfaces;
- source-module ownership and applicable review signals;
- failing test or acceptance scenario;
- exact completion gate.

If these fields cannot be stated, the task is not ready to implement.

## Documentation-first and test-first sequence

Under [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), one
coherent outcome is delivered in **one pull request by default**. Separate
design-only pull requests and new ADRs are reserved for major cross-service
ABI, privilege-boundary, or multi-subsystem architectural changes.

### Standard single-PR delivery loop

1. Create a branch from current `main` for one coherent, dependency-ready
   outcome.
2. When introducing a major architectural or ABI boundary, draft or update the
   relevant ADR/architecture doc (a separate design PR is optional).
3. Plan small, green, bisectable commits.
4. Use test-first development at the correct layer (native unit/model tests
   for portable logic; real QEMU component/integration/end-to-end tests for
   hardware, privilege, or cross-service flows).
5. If implementation exposes a minor design refinement, update the design doc
   and code together in the same pull request rather than abandoning the branch.
6. Run the applicable checks (`tools/check_docs.py`, native unit/model tests,
   and affected QEMU workflows) and record exact commands and results.
7. Obtain an independent review for substantive changes, address justified
   findings, re-verify, and squash-merge into one outcome commit on `main`.

### Optional separate design phase (major architectural changes only)

When an outcome introduces a major cross-service protocol, new privilege
boundary, or milestone-spanning contract that benefits from review before code
is written, a separate design-only PR may precede implementation. It records
ownership, invariants, failure boundaries, and acceptance criteria without
requiring a separate ADR for every routine follow-up change.

## TDD by layer

| Change type | Red step | Green evidence |
| --- | --- | --- |
| Pure algorithm or state machine | Native unit/property test | Native test passes under normal and sanitizer builds |
| Parser or untrusted input | Native malformed-input/property test | Valid corpus passes and invalid corpus fails explicitly |
| Trap, MMU, context switch, IRQ, assembly | QEMU component test or expected-failure image | Machine-readable target result passes |
| IPC or grant rule | Native transition model plus negative cases | Model and target IPC tests pass |
| Cross-service protocol before every peer exists | Native protocol/transition model | Message, ownership, rollback, and error rules pass without pulling in a successor |
| Cross-service protocol after every peer exists | QEMU integration scenario | Expected messages, ownership, rollback, and errors observed end to end |
| Boot/toolchain behavior | Automated smoke command expecting a marker/exit | Clean build and deterministic QEMU result |
| Bug fix | Regression test reproducing the bug | Test fails without and passes with the fix |
| Documentation only | Link/structure checks when available | No implementation test is invented |

For a MINIX-derived portable algorithm, the Red step also demonstrates the
required structure or work bound with deterministic comparison, probe, link,
or record-visit counts. Wall-clock timing is not the parity oracle.

Current metadata and test ownership evolve with the correction that needs
them. No catalog-key or historical-source retirement prerequisite is required.
An independent oracle must still distinguish the real defect, and changing
that oracle invalidates the Red claim that depended on it. Expected behavior,
work bounds and finite source/machine contracts cannot be replaced with
candidate-derived success values.

The Red step may require first creating a test harness. The harness itself must
have an observable failure mode and cannot report success merely because the
target did not respond.

## TDD boundaries

- Do not force hardware behavior into a misleading host mock when QEMU is the
  correct test layer.
- Do not test private implementation details when an invariant or public
  protocol can be tested.
- Do not use sleeps as synchronization or correctness evidence.
- Do not add production generality solely to make a unit test convenient.
- Exploratory executable code is allowed only during implementation as a
  disposable spike; design work may inspect code and run existing probes but
  does not author executable spikes.
- Documentation-only changes do not require fictional runtime tests.

## Review protocol

The independent reviewer receives:

- complete task context and non-goals;
- the full branch diff, including untracked files when applicable;
- relevant ADRs and acceptance criteria;
- commands already run;
- a request to separate correctness findings from preferences.

The reviewer remains read-only and does not commit, merge, implement fixes, or
request another reviewer.

Before review starts, the author supplies exact current commands and results
for every phase-required check. Missing or stale evidence blocks review; the
reviewer does not run the missing suite on the author's behalf.

The reviewer does not routinely repeat native suites, persistent models,
builds, QEMU workflows, or documentation gates. A minimal targeted
reproduction is allowed only for a concrete suspected defect that static
evidence cannot establish. The review records the hypothesis, command, and
result.

For every finding, the authoring persona:

1. verifies the evidence;
2. accepts or rejects the finding with technical reasoning;
3. applies the smallest justified correction;
4. runs affected checks and updates the author evidence;
5. asks the reviewer to re-read the current files.

Re-review inspects the corrected diff and updated evidence without repeating
the author's suite. Review ends only when no substantive issue remains.

## Pull request and merge

The pull request template records the single coherent outcome, scope,
non-goals, relevant ADRs (with a new ADR only when an architectural or ABI
boundary changes), test-first/regression evidence, exact verification commands
and results, and independent review outcome. "Tests pass" without commands is
insufficient.

After required checks and independent review are clean, squash-merge the pull
request into one outcome commit on `main`. Separate design-only PRs remain
optional for major cross-service ABI or security-boundary changes under
[ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md).

## Preventing stale AI context

- Do not store changing task status in agent instruction files.
- Do not copy full ADR text into prompts or instruction files.
- Do not leave acceptance criteria only in chat.
- Do not preserve generated plans after the repository has a newer canonical
  plan.
- Update references in the same pull request as a moved or renamed document.
- Prefer one stable verification command per intent over agent-specific command
  sequences.

Default and full execution remain fresh. Optional exact-candidate receipt
reuse and producer readiness follow the
[validation contract](../architecture/validation-evidence.md) and
[build guide](building.md#optional-exact-context-receipts). They never narrow
the required plan or replace independent review. Routine runtime work does
not acquire another receipt ceremony merely because that feature exists.

## Evolution

Hosted GitHub Actions validation is governed by
[ADR-0252](../adr/0252-hosted-linux-github-actions-ci.md) (superseding the
historical pre-ADR-0147 macOS contracts in
[github-actions-ci.md](github-actions-ci.md) and
[parallel-ci-validation.md](parallel-ci-validation.md)). CI supplements, and
does not replace, local test-first verification and independent review.
Ordinary runtime author-validation obligations are unchanged.

Existing deterministic presets, test targets and machine-readable results
remain governed by the same Accepted ADRs and task contract. Hosted-CI status
is in [the roadmap](../roadmap.md#current-status); an accepted design is not
operational acceptance.

Use the [documented planner](building.md#validation-planning) for the applicable
gate, including its [documentation-only form](building.md#documentation-only-checks).
Before review, staged content must match the clean tracked worktree,
untracked task-file output must be empty, and the evidence must identify
`HEAD` and `git write-tree`. Whitespace checks are separate from cleanliness.
After committing, run the branch-range check against the complete PR diff.
