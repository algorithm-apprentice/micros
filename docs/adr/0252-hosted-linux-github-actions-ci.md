# ADR-0252: Hosted Linux GitHub Actions CI

- Status: Accepted
- Date: 2026-12-15
- Deciders: micros maintainers
- Supersedes: [ADR-0088](0088-github-actions-validation.md), [ADR-0089](0089-parallel-github-actions-validation.md)
- Related ADRs: [ADR-0075](0075-cpython-3-15-host-automation-floor.md), [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md)

## Context

[ADR-0088](0088-github-actions-validation.md) and
[ADR-0089](0089-parallel-github-actions-validation.md) specified a `macos-26`
Homebrew GitHub Actions workflow bound to the pre-ADR-0147 custom Python stack
prover (`ADR-0084`, 42 configurations, 111 static ELF outputs). Both
implementation PRs (#186 and #188) timed out on hosted runners and were closed
without merge, leaving `main` without any versioned `.github/workflows/` CI.

Subsequently, [ADR-0147](0147-pragmatic-delivery-and-v0-1-unblocking.md) retired
the custom Python stack prover in favor of compiler-native
`-Wframe-larger-than` checks and pragmatic contract-first testing, while
Milestones 7-12 expanded `micros` to `111` host ASan/UBSan CTests and a
4-hart 11-service persistent full-POSIX OS (`test-qemu-os-full`). Without
automated hosted CI on pull requests and `main`, cross-target regressions (such
as RAMFS image budget exhaustion in `test-qemu-posix-conformance`) can enter
`main` unnoticed.

## Decision

Supersede `ADR-0088` and `ADR-0089` with a pragmatic, parallel, read-only
Ubuntu 24.04 Linux GitHub Actions workflow in `.github/workflows/ci.yml`:

1. **Triggers, Security, and Action Pinning**:
   - Run on `pull_request` to `main`, `push` to `main`, and `workflow_dispatch`.
   - Grant strictly `permissions: contents: read`; never use secrets, write
     tokens, `pull_request_target`, or self-hosted runners.
   - Use concurrency cancellation for superseded pull-request runs
     (`cancel-in-progress: ${{ github.event_name == 'pull_request' }}`) without
     canceling in-flight `main` pushes.
   - Pin every external action to a verified full commit SHA:
     - `actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1` (`v7.0.1`,
       with `persist-credentials: false`),
     - `astral-sh/setup-uv@36300bab3f61b84e19f32b6bd26b7897f3c7e951` (`v10.4.2`),
     - `actions/upload-artifact@cf430e030ddbb5b0abf93d22962f4752f3646cd9`
       (`v7.0.2`, failure diagnostics only, 7-day retention).

2. **Host Runtime and Toolchain Closure (`ubuntu-24.04`)**:
   - Install `clang-18`, `lld-18`, `llvm-18`, `cmake`, and `ninja-build` from
     Ubuntu 24.04 packages (plus `libclang-rt-18-dev` for ASan/UBSan in
     `host-tests`, and `qemu-system-misc` + `opensbi` in QEMU jobs).
   - Install GIL-enabled final CPython 3.15 via `uv python install 3.15
     --managed-python` and bind its resolved path to `MICROS_PYTHON`.
   - Set `OPENSSL_CONF=/dev/null`, `SSL_CERT_FILE=/dev/null`, and
     `SSL_CERT_DIR=/dev/null` strictly on validation steps (after package and
     Python installation), plus `CLANG_NO_DEFAULT_CONFIG=1`,
     `MICROS_CLANG=/usr/lib/llvm-18/bin/clang`,
     `MICROS_LD_LLD=/usr/lib/llvm-18/bin/ld.lld`, and
     `CC=/usr/lib/llvm-18/bin/clang` on the three build/QEMU jobs, and verify
     the interpreter via `tools/python_host_runtime.py --metadata`.

3. **Four Parallel Validation Jobs** (independent top-level jobs; a failure in
   one does not cancel siblings):
   - `docs-and-conformance` (15 min): `git diff --check`, `tools/check_docs.py`,
     and `tools/check_posix_conformance.py`.
   - `host-tests` (30 min): `cmake --preset host-debug`, build all host
     ASan/UBSan test executables, run all `111/111` CTests via
     `ctest --test-dir build/host-debug --output-on-failure`, and run
     `tools/run_host_tests.py --tier fast` (`89/89` fast host Python tests with
     zero platform skips on Linux).
   - `qemu-core` (30 min): `test-qemu-smoke`, `test-qemu-shell` (v0.1 baseline),
     `test-qemu-posix-conformance` (RAMFS + unchanged POSIX workload gate),
     `test-qemu-net` (VirtIO-Net + `NET` + live `<net/if.h>`), and
     `test-qemu-smp` (4-hart SMP + 1:1 kernel-scheduled threads).
   - `qemu-os-full` (60 min): `test-qemu-os-full` (two-boot 4-hart 11-service
     persistent full-POSIX OS end-to-end gate).

4. **Live Hosted Proof**:
   - Operational status is claimed only after an actual GitHub Actions run
     passes all four jobs on the implementation PR.

## Consequences

- `ADR-0088` and `ADR-0089` are marked `Superseded`; their historical design
  documents (`docs/development/github-actions-ci.md` and
  `docs/development/parallel-ci-validation.md`) remain retained for historical
  provenance with a header pointer to this ADR.
- Every pull request and `main` commit receives automated documentation,
  POSIX capability matrix, full `111`-test ASan/UBSan host CTest, core QEMU,
  and two-boot 4-hart full-OS verification on standard GitHub-hosted Linux
  runners.
- CI supplements, and does not replace, local test-first development and
  independent review under [AGENTS.md](../../AGENTS.md).
