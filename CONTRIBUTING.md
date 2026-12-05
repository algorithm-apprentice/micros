# Contributing to micros

`micros` uses the same engineering contract for human contributors and AI
agents, governed by [AGENTS.md](AGENTS.md) and
[ADR-0147](docs/adr/0147-pragmatic-delivery-and-v0-1-unblocking.md).

## Before changing the repository

Start with [AGENTS.md](AGENTS.md) and the
[documentation map](docs/README.md#reading-map-and-ownership).

Accepted ADRs are the architectural source of truth. Do not silently edit an
Accepted decision to change its meaning; add a superseding ADR when a durable
architectural decision changes.

## Development rules

- Keep each pull request focused on one coherent outcome.
- Deliver design updates, tests, and implementation in one pull request by
  default. Reserve separate design-only PRs and new ADRs for major
  cross-service ABI, privilege-boundary, or multi-subsystem changes.
- Split work into small, bisectable, green commits.
- Use test-first development at the right layer:
  - native unit/model tests (with sanitizers) for portable logic;
  - real QEMU component tests for privileged or hardware behavior;
  - QEMU integration and end-to-end tests for multi-service flows;
  - a regression test before fixing a bug.
- Test observable contracts, invariants, and real execution rather than private
  source spelling or file-list layout.
- Keep all source, identifiers, comments, diagnostics, tests, documentation,
  commit messages, and pull requests in English (ASCII in Markdown).
- Do not copy MINIX or NetBSD source into the repository without an explicit
  dependency and license decision.

## Validation commands

Use the [build guide](docs/development/building.md) for toolchain setup and
commands. Typical checks:

```bash
"${MICROS_PYTHON}" -E -S -B tools/check_docs.py
cmake --workflow --preset test-unit-fast
cmake --workflow --preset test-unit
cmake --workflow --preset test-qemu-smoke
cmake --workflow --preset test-qemu-elf-spawn
```

Run the affected QEMU component/integration workflows whenever touching kernel,
assembly, server, or userland code.

## Pull requests

Use the repository pull request template. Record:

- goal, scope, and non-goals;
- relevant ADRs (and any new ADR only when an architectural boundary changes);
- test-first / regression evidence;
- exact commands run and their results;
- review outcome.
