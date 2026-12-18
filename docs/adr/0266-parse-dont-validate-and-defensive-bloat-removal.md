# ADR-0266: Parse, Don't Validate Boundary Discipline and Defensive-Bloat Removal

- Status: Accepted
- Date: 2026-12-18
- Refines: ADR-0051, ADR-0147

## Context

Empirical audit of `main` following Milestone 18 (`8217e7a0`) showed a stark
structural split between subsystems authored in early v0.1/v1.0 milestones
(Milestones 0-12) and recent pragmatic subsystems:

- Recent subsystems are compact and direct: `kernel/device/` (`6` files, `1,650`
  LOC), `kernel/perf/` (`4` files, `785` LOC), `servers/blk/` (`3` files,
  `1,338` LOC), `servers/mfs/` (`11` files, `4,173` LOC), and `servers/rs/`
  (`3` files, `2,853` LOC) contain near-zero redundant validation layers.
- Early subsystems accumulated heavy over-defensive boilerplate: `kernel/`
  production code (`328` files, `99,601` LOC) contains `1,967` `validate` /
  `is_valid` / `preflight` / `prevalidated` references and `1,237`
  `ERROR_INVARIANT` / `ERROR_ARGUMENT` branches, while `servers/` (`137,715`
  LOC) contains `1,240` `ERROR_INVARIANT` / `BACKEND_INVARIANT` branches.
  Single-device or single-table mechanisms such as `kernel/diagnostic/` (`17`
  files, `1,816` LOC), `kernel/tty/` (`20` files, `3,384` LOC),
  `kernel/endpoint/` (`12` files, `3,374` LOC, `41%` validation files), and
  `kernel/objects/` (`12` files, `2,961` LOC, `24%` validation) are split
  across 4-6 wrapper layers that repeatedly re-validate internal state owned
  exclusively by the kernel or server itself.

This defensive duplication obscures real authority boundaries, inflates code
size and review cost, slows runtime paths with repeated checks, and creates
artificial `ERROR_INVARIANT` propagation trees.

## Decision

Adopt **"Parse, Don't Validate"** as an explicit engineering discipline across
`kernel/` and `servers/`, and simplify early over-defensive subsystems in
incremental, green, bisectable PRs (Phases S1-S4) ahead of Milestone 19:

### 1. Explicit Untrusted Input Boundaries (Parse Once)

All untrusted external inputs enter `micros` through exactly five boundaries:

1. U-mode syscall entry (`a0..a7` registers and user virtual addresses);
2. User-space IPC wire payloads (`struct micros_ipc_message` received by a
   service);
3. Firmware FDT blobs at boot;
4. ELF executables and shared libraries;
5. Persistent storage, filesystem, and network wire bytes (`MFS`, `FAT32`,
   `ext2`, `9p`, `NET`, `MCRYPT1`).

At each untrusted boundary, a single parser converts raw registers, wire bytes,
or raw handles into a canonical, strongly typed, already-resolved internal
representation (e.g., typed request structs and resolved `struct micros_process *`
/ `struct micros_thread *` / `struct micros_endpoint_record *`), rejecting
malformed, unauthorized, stale, or out-of-range inputs immediately with explicit
ABI errors.

### 2. Trusted Internal Code (Preserve Invariants by Construction)

Once input has been parsed at the boundary:

- Internal functions accept parsed typed requests and resolved pointers/handles
  directly and do **not** re-parse raw wire fields, re-check `_Alignof` on
  stack-allocated C structs, re-check `!= NULL` on static kernel/service
  singletons, or re-validate kernel-constructed identity structs.
- Eliminate redundant `prepare_*` / `*_plan` / `*_prevalidated` dual entrypoints
  whenever a direct state transition preserves invariants without partial
  failure. Retain explicit two-phase preflight/commit only where partial
  multi-resource failure is genuinely possible (e.g., multi-page translation,
  multi-frame allocation, or cross-lock teardown).
- Do **not** run whole-table `*_validate()` scans on ordinary runtime syscall
  or IPC hot paths. Whole-table invariant scanners belong in host unit/model
  tests or explicit debug/test-gate verification (`resources=baseline`), not
  repeated per-byte or per-syscall in production logic.
- Consolidate trivial 20-80 line `*_core.{h,c}` + `*.{h,c}` boilerplate splits
  where they exist solely to wrap one small state machine in redundant layers,
  while keeping portable logic host-testable under ASan/UBSan.

### 3. Non-Negotiable Safety Preservation

Simplification must **never** weaken:

- U-mode syscall argument decoding, reserved-zero-register checks, or user
  pointer/range/permission translation;
- privilege profile checks, endpoint/grant generation checks, reply-token
  ownership, or W^X / Sv39 / DMA / MMIO isolation;
- rank-ordered SMP lock invariants or `resources=baseline` zero-leak gates;
- observable POSIX/ABI error semantics or emergency-stack `-Wframe-larger-than`
  bounds.

### 4. Incremental Execution Sequence (Phases S1-S4)

Deliver simplification in small, green, bisectable PRs with before/after LOC,
file-count, and `.text` evidence on every PR:

- **S1**: `kernel/diagnostic/` and `kernel/tty/`, then `kernel/objects/` and
  `kernel/endpoint/`;
- **S2**: `kernel/ipc/`, `kernel/grant/`, and `kernel/scheduler/`;
- **S3**: `kernel/pm/`, `kernel/vm/`, `kernel/memory/`, and `kernel/boot/`;
- **S4**: `servers/tty/`, `servers/vm/`, `servers/pm/`, and `servers/vfs/`.

## Consequences

- **Positive**: Substantially smaller, clearer, faster kernel and server code
  where every check maps directly to a real trust boundary or failure mode,
  making Milestones 19-21 (physical board drivers, full BKL removal, async VFS,
  and open-source ecosystem integration) much easier to reason about and audit.
- **Trade-offs**: Legacy host tests that explicitly injected impossible `NULL`
  pointers or corrupted internal kernel singletons solely to assert synthetic
  `ERROR_INVARIANT` returns are updated alongside each subsystem to test real
  observable boundary contracts and state-machine invariants instead.

## Verification

- Every simplification PR must pass `tools/check_docs.py`,
  `tools/check_posix_conformance.py`, all fast host ASan/UBSan CTests,
  `tools/run_host_tests.py --tier fast`, all affected RISC-V64 QEMU component
  and `test-qemu-os-full-{core,net,toolchain}` gates, and independent review.
