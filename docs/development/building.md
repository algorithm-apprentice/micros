# Building and Testing

Run commands from the repository root. This guide owns prerequisites,
executable workflows, artifacts and troubleshooting boundaries.
[Testing strategy](../testing-strategy.md) owns evidence policy;
[the roadmap](../roadmap.md#current-status) owns delivery status.
Historical author journals and baseline modes are not current commands.

## Prerequisites

The build requires:

- CMake 3.25 or newer;
- Ninja;
- GIL-enabled CPython 3.15 final, version 3.15.0 or newer within the 3.15
  family;
- Clang with the `riscv64-unknown-elf` target plus `llvm-nm` and
  `llvm-readelf`;
- LLD;
- QEMU 7.0 or newer with `qemu-system-riscv64`, the `virt,aia=none`
  machine option, and default OpenSBI firmware providing SBI TIME and System
  Reset.

On macOS, the supported Homebrew packages are `cmake`, `ninja`, `qemu`, `llvm`,
`lld` and `python@3.15`. Linux installations may provide equivalent packages
through their distribution.

## Tool discovery

The RISC-V toolchain file discovers Clang in this order:

1. `MICROS_CLANG`;
2. `${MICROS_LLVM_ROOT}/bin/clang`;
3. `brew --prefix llvm` on macOS;
4. `clang` on `PATH`.

It discovers LLD in this order:

1. `MICROS_LD_LLD`;
2. `${MICROS_LLD_ROOT}/bin/ld.lld`;
3. `brew --prefix lld` on macOS;
4. `ld.lld` on `PATH`.

CMake selects GIL-enabled CPython 3.15 final in this order:

1. the `MICROS_PYTHON` CMake cache entry;
2. inherited `MICROS_PYTHON`;
3. `${MICROS_PYTHON_ROOT}/bin/python3.15`;
4. `brew --prefix python@3.15` on macOS;
5. `python3.15` on `PATH`.

An invalid explicit selection stops configuration rather than falling through.
Every invocation uses `-E -S -B`. Supported execution also requires
`OPENSSL_CONF=/dev/null`, `SSL_CERT_FILE=/dev/null`, and
`SSL_CERT_DIR=/dev/null`. QEMU remains discoverable on `PATH`. Both tools may
be selected in an explicit configure step:

```bash
cmake --preset riscv64-debug \
  -DMICROS_PYTHON=/absolute/path/to/python3.15 \
  -DMICROS_QEMU=/absolute/path/to/qemu-system-riscv64
```

Missing tools stop configuration with an explicit error. The build never
falls back to a hosted C library or a host linker.

Before running workflows, select the supported tools and disable mutable
OpenSSL/compiler configuration inputs. Use existing absolute executable
paths; the versioned paths avoid silently changing tools during evidence:

```bash
export MICROS_PYTHON=/absolute/path/to/python3.15
export OPENSSL_CONF=/dev/null
export SSL_CERT_FILE=/dev/null
export SSL_CERT_DIR=/dev/null
export CLANG_NO_DEFAULT_CONFIG=1
export MICROS_CLANG=/absolute/path/to/clang
export MICROS_LD_LLD=/absolute/path/to/ld.lld
```

## Build

From a clean checkout, configure and build with one command:

```bash
cmake --workflow --preset build-riscv64-debug
```

The primary artifacts are:

```text
build/riscv64-debug/kernel/micros.elf
build/riscv64-debug/kernel/micros.map
```

The dedicated runtime acceptance workflow additionally produces:

```text
build/riscv64-user-runtime-test/user-runtime/micros-user-runtime-service.elf
build/riscv64-user-runtime-test/user-runtime/micros-user-runtime-service.map
build/riscv64-user-runtime-test/kernel/micros.elf
```

The ELF uses the `rv64imac_zicsr_zifencei` and `lp64` baseline, contains no
host startup objects or libc, and preserves the OpenSBI boot arguments in `a0`
and `a1` until `kernel_main`. Every target link runs
`tools/check_elf_sections.py`; the build fails if an allocatable output section
is unexpected, crosses a permission boundary, lies outside the kernel ranges,
or has write/execute flags inconsistent with its linker-defined range.
It also rejects the superseded standalone `micros_trap_hart_id` and
`timer_state` symbols.

## Native unit tests

The fast target runs nonslow native CTests and the closed, small Python unit
set defined by [bounded validation feedback](../architecture/validation-feedback.md).
The full target retains every CTest/model and complete Python discovery.
Source-heavy checks share one invocation-owned snapshot of actual current
bytes. Opening it does not reconstruct historical authority. Final success
follows complete namespace/input closing checks; this is not unchecked or
cross-invocation caching. See the
[current-contract validation map](../architecture/current-contract-validation.md).

Run the fast native development loop with:

```bash
cmake --workflow --preset test-unit-fast
```

For an affected persistent model, use its command in the
[required model list](../testing-strategy.md#persistent-model-commands).
All models remain included by complete native acceptance.

The complete native milestone gate remains:

```bash
cmake --workflow --preset test-unit
```

The host portion is also directly available from the repository root:

```bash
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --tier fast
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --tier full
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --test test_kernel_address_space_source_layout.KernelAddressSpaceSourceLayoutTest.test_current_scratch_storage_has_one_owner
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --tier full --list
```

Focused selection may repeat `--test`; it does not establish PR coverage.
Listing executes no test or source proof. The runner reports each selected
test's start, outcome and duration, then the slowest ten. Workflow execution
forwards those records live while retaining exact raw logs and source-drift
checks. Only explicit receipt modes collect reusable profiles.

Direct `python -m unittest` remains available for isolated proof-engine tests
and cold-path diagnosis. Use the owned runner for a source-heavy selected
suite when its shared checked view is intended. No test result substitutes
for the affected QEMU component or cross-service integration gate.

The COPY01 native fixture also requires the explicit compiler environment
documented under [runtime memory evidence](#runtime-memory-work-and-authority-evidence).

The EV02 native evidence has two focused targets. Configure the existing host
graph, build both variants, and select their CTests with:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target work_counts_test work_observation_disabled_test
ctest --test-dir build/host-debug --output-on-failure -R '^(work-counts|work-observation-disabled)$'
"${MICROS_PYTHON}" -E -S -B -m unittest tests.host.test_work_count_evidence
```

Both tests remain part of `test-unit-fast` and complete `test-unit`; targeted
iteration is not final author validation.

For selected endpoint/IPC validation, build the ordinary/observed pair and
the existing endpoint/IPC semantic cases:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target endpoint_test selected_ipc_validation_ordinary selected_ipc_validation_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^(endpoint-profile|selected-ipc-validation)$'
```

The selected-IPC work pair is included by complete `test-unit`, not the fast
loop. Its current-source, collector, semantic and work checks do not replace
the independent IPC model or actual syscall/completion target evidence.
The same pair includes IPC02 chain/index-lifetime cases. Add `--verbose` to
that focused CTest command to see the validated `MICROS_IPC02_WORK` hop,
bitmap, index and cold-repair summaries; no second producer is required.
`MICROS_IPC03_WORK` in that same output reports direct token-related table
visits and selected indexed reads. It uses the same native pair, not a new
workflow.
`MICROS_IPC04_WORK` reports actual head-only sender append, bounded malformed
walk, selected receive and full-capacity close work, with scheduler request
records shown separately from endpoint/IPC records.

For selected grant validation, use the existing observation engine's dedicated
ordinary/observed pair:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target selected_grant_validation_ordinary selected_grant_validation_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^selected-grant-validation$'
```

This pair is included by complete `test-unit`, not the fast loop. It retains
current-source and executable identity, independent semantic/work checks and
ordinary/observed agreement; it does not replace the grant model or real
grant, syscall, device and cross-service evidence.
It executes the actual captured C adapter and copy/TTY orchestration, with
native-only IRQ, memory-boundary and panic backends. Add `--verbose` to the
CTest command for per-case audit, grant/index-record and indexed-read work.
The same pair includes GRANT02 free-head allocation and sparse cancellation
prepare/commit cases, including exact poisoned-witness preservation and
commit after endpoint close. It adds no separate workflow.

GRANT03 adds retained-span geometry and primitive transfer records under
`MICROS_GRANT03_WORK_SUMMARY`, including real maximum-length copy and
no-copy failure cases. The existing `test-qemu-grant` workflow also runs
the grant driver's closed `--target` artifact check after its accepted
guest. That check proves the actual kernel's linked word-copy provider and
prints `MICROS_GRANT03_TARGET_PASS`; it launches no additional guest.
After that build, an artifact-only diagnostic can be repeated directly:

```bash
"${MICROS_PYTHON}" -E -S -B tools/check_selected_grant_validation.py --target
```

This checks only the fixed grant kernel and does not replace the guest's
behavioral acceptance or the complete PR plan.

For indexed bootstrap lookup/transition work, use the same observation
engine's ordinary/observed pair:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target indexed_bootstrap_ordinary indexed_bootstrap_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^indexed-bootstrap$'
```

The pair belongs to complete `test-unit`, not the fast loop. It measures
selected bootstrap lookup/copy and audit-free ordinary control work;
explicit complete diagnostics retain positive audit controls.
Transfer summaries compose BOOT and RUNTIME primitive units and bytes,
so delegation to the shared provider cannot turn a byte check into zero.
It also runs the actual deadline/diagnostic code with injected counter
values, real TTY deadline predicates and bounded output/panic backends.
It does not replace the original bootstrap model or actual launcher,
deadline, service-composition and stack gates.

The existing `test-qemu-bootstrap-launcher` and `test-qemu-tty` workflows
also report their actual captured bootstrap command work from the same
guest, after their original semantic completion. They require zero complete
command audits and exact selected context/UART query counts; scalar memory
geometry admission is measured separately. Native address-space cases
exercise the actual read-only UART path and selected VM/TTY role boundaries.
The bootstrap-launcher workflow additionally binds all seven bootstrap
copy/clear helpers to their actual linked shared provider and proves its
non-stack eight-byte copy and four-byte fill transfers. This uses the same
accepted guest and existing artifact proof engines. The provider remains
uninstrumented in that kernel; BOOT02's separate command collector stays
within its existing scope.

TTY01's slow current-source ordinary/observed pair, extended by TTY02,
remains part of complete `test-unit`:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target selected_tty_ordinary selected_tty_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^selected-tty$'
```

Add `--verbose` for its per-case audit, canonical probe, loop, IIR/LSR,
THR, grant-copy and pre-acknowledgment summaries. The 61 cases cover actual
IRQ orchestration, both rings, selected failures, first-LF transport and
request lifetimes; the pair does not replay the
original TTY model or replace hardware evidence. `test-qemu-tty` additionally
checks the same accepted guest's linked IRQ/completion, acknowledgment and
bounded transmitter-start closure after the original bootstrap witness,
without another guest or deadline. See the
[selected TTY contract](../architecture/selected-tty-input.md) and
[output/lifetime evidence](../architecture/tty-output-and-request-lifetimes.md#current-implementation-and-evidence).

## Validation planning

The [PM01 selected-admission contract](../architecture/selected-pm-validation.md)
has one slow native ordinary/observed pair. It measures actual PM lifecycle,
coordinator and service-admission code, plus kernel command preparation.
[PM03](../architecture/selected-kernel-pm-control.md) extends its actual
measured closure to all portable PM-control owners and complete-auditor
providers; scalar metadata and selected work remain separate from diagnosis:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target selected_pm_ordinary selected_pm_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^selected-pm$'
```

PM02 extends this same pair with first-slot and direct original-parent
ordering. `MICROS_PM01_WORK_SUMMARY` adds `wait_selector_visits`, distinct
from selected record/endpoint probes and the retained affected-scope
preflight. No new native executable or target telemetry is introduced.
PM03 retains those cases while verifying zero ordinary world audits, exact
allocation prefixes and direct sole-thread selection, with positive complete-
diagnostic controls. [PM04](../architecture/pm-memory-transfers.md#current-implementation-and-evidence)
adds actual shared copy/fill cases to the same pair; its contract owns the
current source/capture inventory.
The summary keeps `kernel_metadata_probes`, `kernel_selection` and
`kernel_world_audits` separate rather than relabeling metadata as search work.
`copied_bytes`, `cleared_bytes`, `copy_units` and `clear_units` report actual
primitive movement; wrapper estimates and extra-owner movement are rejected.

The original `test-qemu-elf-spawn` guest also checks real kernel allocation
history and the actual linked PM/backend ordinary call closure. It retains
the existing VM report and resource scenarios, with no additional guest or
target telemetry. Both `test-qemu-pm-service` and `test-qemu-elf-spawn` also
check their actual linked kernel operation-13 closure after the original
guest evidence passes. The existing memory fixture covers the new
read-only complete child certificate; none of these checks launches a
second guest.
Those same PM/kernel images also prove PM04's actual delegated helper edges
and wide provider. The PM component additionally checks its conditional
service copy/fill helpers without adding them to ordinary ELF-spawn.

The VM corrections' focused full-tier native pair uses the existing complete
VM fixtures and actual service/kernel C, with ordinary/observed agreement
and independent selected-page, prefix, stack and whole-set work bounds:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target selected_vm_ordinary selected_vm_test
ctest --test-dir build/host-debug --output-on-failure -R '^selected-vm$'
```

That same pair includes [VM05 movement](../architecture/vm-memory-transfers.md):
all fifteen helper boundaries, full-page/128-KiB/boot-object spans, exact
RUNTIME-owned units/bytes, zero lengths, canaries and incompatible-residue
fallback. Add `--verbose` to the CTest command for the actual copy/clear
unit and byte fields in `MICROS_VM01_WORK_SUMMARY`.

The existing `test-qemu-elf-spawn` workflow also owns VM01's dynamic
operation-12 and VM-service work capture. Its two complete producer
snapshots come from that same guest, after the original rollback,
exit/wait and resource checks; no second guest is launched.
The host requires all seven kernel and four service command classes,
zero ordinary complete VM/BOOT/PM audits, VM02's five selected root
certificates without root enumeration, and VM03's one ELF plan plus three
constant stack decode/plan passes per load. Actual linked planner/decoder
entries supply the latter counts. Cold handoff/TTY validation is
outside that capture. Source/producer ownership and the original stack,
image and serial boundaries remain required.
Its same-guest artifact check also proves VM05's actual helper/provider
edges and eight-/four-byte transfers in both kernel and VM images.
The shared provider stays uninstrumented in that target; no second guest
or global runtime work collector is introduced.

VM04 reuses these same producers for current-bitmap/cache allocation.
The original three minimal loads require 24 cache entries and no fallback
search-word visits. Native boundary/maximal bitmap cases separately
exercise actual descending word search, and the composed reference retains
its full mixed transition count. Allocator hints may change on release;
the resource oracle still compares exact frame availability, mappings,
inputs and boot state and rejects malformed consumed hints.

For VM06's canonical page transport and failure boundaries:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target vm_bootstrap_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^vm-bootstrap$'
```

This existing suite checks minimum/maximal geometry, exact bytes/digest,
write/backpatch/readback failures and final-page canaries.
The existing selected-address-space suite owns the real native scratch
composition and binding guards. `test-qemu-address-space-handoff` supplies
real multi-block destination/ownership, corruption and phase evidence;
`test-qemu-vm-handoff` and `test-qemu-elf-spawn` retain their original guests.
ELF-spawn's same-guest artifact check additionally rejects any persistent
writable storage in the snapshot source family. No new guest or CTest is
introduced.

Generate a changed-path plan with:

```bash
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier fast
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier pr
```

Add `--execute` to run the commands. Unknown target paths and shared QEMU
infrastructure fail closed to complete `test-unit` and the complete QEMU
matrix. Implementation changes require complete `test-unit` in the PR tier;
a documentation-only plan needs only documentation/diff checks. Fast is
an iteration tier. Explicit paths are unioned with repository changes, and
execution requires every untracked file to be staged first.

Fresh execution is still the default. These explicit forms never reuse prior
command results, collect reusable profiles or publish new receipts:

```bash
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier pr --execute --fresh
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier full --execute --fresh
```

On macOS, keep the host awake during long target runs. Maintenance sleep
can cross a guest readiness deadline even though the kernel made no
progress during that interval. A command-scoped assertion avoids changing
global power settings or any guest/test deadline:

```bash
caffeinate -i -s "${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier full --execute --fresh
```

The system-sleep assertion requires AC power and lasts only for that
command. Do not treat it as a guest-clock or timeout override. A changed
launcher environment may invalidate an older execution receipt; keep the
exact-context check and run fresh rather than weakening the fingerprint.

Hosted execution status is tracked in the [roadmap](../roadmap.md#current-status);
the [Actions contract](github-actions-ci.md) is not evidence that a workflow
has been accepted or is operational. Local validation does not claim hosted
acceptance.

## Optional exact-context receipts

Use the [tool-discovery environment](#tool-discovery) above for every command
in this section.

When a task additionally requires reusable receipts from the same complete
fresh invocation, use producer mode:

```bash
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py \
  --tier pr --base origin/main --execute --producer
```

Producer mode computes the unchanged required plan, then checks every reusable
workflow already selected by that plan before opening the evidence store or
running a planned command. A blocked profile leaves every command `NOT_RUN`
and prints either a fixed canonical preparation command for an exact generated
output/dependency condition or an unsupported-profile reason. It never runs
preparation automatically. A ready producer executes the complete plan fresh
and succeeds only when every selected reusable workflow publishes a receipt
under the invocation's one run ID.

Before that explicit producer, build all native products with
`cmake --build build/host-debug` until Ninja reports no work. Generated fixture
headers are validation inputs; a later generation/relink would invalidate
receipt identity. Ordinary runtime work does not require a separate producer/
reuse ceremony unless it changes that feature or explicitly needs receipts.

The opt-in local ledger follows
[ADR-0064](../adr/0064-fail-closed-validation-evidence-reuse.md),
[ADR-0065](../adr/0065-closed-tool-default-configuration-for-validation.md)
and the [closed-profile contract](../architecture/validation-evidence.md).
The initial reusable workflows are complete `test-unit`, `test-qemu-smoke`
and `build-tty-service-image` on the declared Darwin arm64/Ninja profile.
Other workflows still execute fresh; a receipt never removes a required gate.
Explicit full tier rejects `--reuse`. Documentation and all three diff
checks always execute fresh.

`test-unit` includes the kernel-layout native/target preprocessing fixture.
Its reusable identity therefore fingerprints the selected target Clang,
versioned LLVM installation and compiler-configuration alias in addition to
the native compiler. Reusable collection requires explicit `MICROS_CLANG` or
`MICROS_LLVM_ROOT`; automatic discovery is fresh-only. Invalid explicit
compiler overrides fail closed rather than selecting a fallback.

For the supported Homebrew CPython/Xcode configuration, use the same explicit
environment for configuration, producer, and consumer. Python and compiler
spellings must match the configured cache, not merely resolve to the same
executable:

```bash
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier pr --execute --reuse
```

Missing, stale, unsupported or corrupt evidence prints a `MISS` reason and
runs the command fresh. A valid `REUSED` result names its original producer,
HEAD/tree and complete-log digest; it is not a new execution. No environment
normalization, dependency installation or cross-tree reuse occurs.
The ignored ledger and complete logs live in `build/validation-evidence/v1/`.
`VALIDATION_REPORT` binds the required command sequence and outcomes to the
current candidate. Producer reports additionally contain the ordered readiness
records, barrier result, shared run ID, complete-publication result, and fixed
failure code defined by ADR-0074. Non-producer reports omit that object.

For validation-tooling changes only, after a complete producer succeeds,
this focused exercise verifies its three actual reusable profiles without
executing the other workflows again. It calls the same strict consumption
path as `--reuse`, fails on any miss, and is **not final author validation**:

```bash
"${MICROS_PYTHON}" -E -S -B - <<'PY'
from pathlib import Path
from tools.validation_context import PROFILES, capture_candidate
from tools.validation_evidence import EvidenceStore
from tools.validation_execution import _profile, _reuse

root = Path.cwd()
candidate = capture_candidate(root)
assert candidate.clean
producers = set()
with EvidenceStore(root, PROFILES) as store:
    for name in PROFILES:
        profile, error = _profile(root, name, candidate)
        assert profile is not None, (name, error)
        entry = {}
        reused, reason = _reuse(root, name, candidate, profile, store, entry)
        assert reused and entry["status"] == "REUSED", (name, reason)
        producers.add(entry["producer"]["run_id"])
assert len(producers) == 1
assert capture_candidate(root) == candidate
print("REUSE-ONLY: three profiles; verify this run ID against the complete producer report")
PY
```

Use the same actual launcher as the producer, including `caffeinate -i -s`
when it was used there; even the inherited shell `_` entry is fingerprinted.
The reported producer ID must equal the successful full report's ID.
No current runtime task needs this extra exercise merely to merge.

One exact canonical workflow can also be executed and recorded fresh:

```bash
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --record-workflow test-unit
```

This is **gate-only, not final author validation**; it cannot select paths,
lower a required plan or authorize review. Reuse and gate-only recording
require the exact clean staged candidate. Ordinary dirty tracked fresh
iteration remains supported, but cannot publish reusable or final evidence.
The final author still supplies the complete plan, clean tracked/index state,
no untracked task files and independent review.
Nonempty sanitizer option/symbolizer overrides are outside the initial reuse
profile; their external option/suppression files are not silently ignored.
They remain unchanged for fresh iteration. Ordinary unstaged tracked
deletions are likewise fresh-only iteration, not reusable or final evidence.

## QEMU smoke test

```bash
cmake --workflow --preset test-qemu-smoke
```

The harness launches one RV64 hart with 128 MiB on `virt,aia=none`, default
OpenSBI, serial standard I/O, and no monitor or network. The eight-second
smoke gate requires exact ordered boot/object/trap/FDT/allocator/MMU/ownership
records, matching nonzero counts, valid firmware reservations and natural
exit zero. Missing/duplicate/malformed records, panic, explicit failure,
unexpected exit and timeout cannot become success.

The host emits TAP and an outcome:

```text
TAP version 13
ok 1 - QEMU smoke test observed expected pass
# outcome: pass
# expected outcome: pass
```

## QEMU workflow catalog

The [complete required matrix](../testing-strategy.md#required-qemu-matrix)
is kept in the planner's existing documentation owner, the testing strategy.
Run the command for the affected mechanism; every workflow configures and
builds its own target. Do not retry until success, raise a deadline, borrow
another image's result or infer hardware evidence from a unit test.
The focused commands below complement rather than replace that matrix.

## Runtime memory work and authority evidence

The current native checks compile the actual runtime implementation and retain
semantic, boundary, canary, typed-object, protected-page, work and compiler/IR
evidence. Historical byte-loop execution and the COPY01 author journal are
retired by [ADR-0123](../adr/0123-current-contract-validation.md).

Use the supported explicit environment and the existing native compiler cache:

```bash
cmake --preset host-debug
"${MICROS_PYTHON}" -E -S -B -m unittest tests.host.test_runtime_memory
cmake --workflow --preset test-qemu-user-runtime
```

The user-runtime workflow also proves the actual linked memory object,
ELF/map/recipe identity and non-stack wide transfers. It uses its existing
guest result, not a second guest. The current evidence ownership and retained
finite source/machine bindings are documented in
[current-contract validation](../architecture/current-contract-validation.md).

## Bootstrap allocation work and authority evidence

MEM01's current native fixture uses actual current source and retains its
semantic, rollback, work-bound and ordinary/observed agreement checks.
The [Accepted allocation contract](../architecture/bootstrap-allocation.md)
still owns lowest-address selection, range safety and cursor coherence.
There is no historical-source build, author selector or retirement journal.

```bash
cmake --preset host-debug
cmake --build build/host-debug --target frame_allocator_test frame_ownership_test bootstrap_allocation_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^(frame-allocator|frame-ownership|bootstrap-allocation)$'
"${MICROS_PYTHON}" -E -S -B -m unittest tests.host.test_bootstrap_allocation
cmake --workflow --preset test-qemu-frame-allocator
```

Generated observations remain test-only, primitive-bound and reversible.
Ordinary products contain no collector. Source, generated inputs, executables
and tools are checked before and after the current execution.

## Kernel mapping work and authority evidence

MEM02 retains largest legal leaves, checked table identities, independent
native work/semantic oracles and real 128/256 MiB MMU evidence under its
[Accepted contract](../architecture/kernel-mapping-topology.md).
The ordinary MMU workflow now owns its required mapping records and actual
ELF/load-probe proof, including the original faults and clean shutdown.

```bash
cmake --preset host-debug
cmake --build build/host-debug --target kernel_mapping_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^kernel-mapping$'
"${MICROS_PYTHON}" -E -S -B -m unittest tests.host.test_kernel_mapping
cmake --workflow --preset test-qemu-mmu
```

The current native product is not paired with an ancestor implementation.
Required current cases, ordinary collector absence, primitive coverage,
work bounds and input/product drift rejection remain.

## Selected ownership work and authority evidence

The five selected-memory/object/return orchestrators retain their complete
current cases and channels:

| CTest | Current executions |
| --- | --- |
| `selected-ownership` | Five observation slices and one ordinary control |
| `selected-address-space` | Three observation slices and one ordinary control |
| `selected-release-handoff` | Four observation slices and one ordinary control |
| `object-hart-validation` | Two observation channels and one ordinary control; 171 cases |
| `common-scheduler-return` | Work and ordinary controls; 180 records |

Build the native graph before selecting them:

```bash
cmake --preset host-debug
cmake --build build/host-debug
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^(selected-ownership|selected-address-space|selected-release-handoff|object-hart-validation|common-scheduler-return)$'
```

These are full-tier evidence, not additions to the fast loop. They execute
actual current products and preserve semantic/error, output-preservation,
complete-audit, work/storage, collector-linkage and composition checks.
Independent fixed-reference fields retain their provenance without compiling
old implementations or replaying predecessor claims.

The corresponding user-address-space, address-space-handoff and scheduler
workflows validate the required current witnesses from their existing guest
results. The scheduler retains its exact 1/2/1 context-validation counts.
The pre-exec Python-launcher regression remains directly runnable:

```bash
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --test test_selected_ownership.SelectedOwnershipNativeTest.test_launcher_rejects_consumed_environment_before_interpreter_exec
```

Actual Red and focused Green still precede one sufficient final planner run.
Do not invoke the retired `--red`, `--green` or `--recertify` interfaces or run
a second B01-B12/B14 transaction for evidence already supplied by that plan.

## Standalone images and v0.1 shell

Run the command in each row. These are distinct from
fixture guests; a test image cannot substitute for its production-image
artifact checks.

| Command | Output and checks |
| --- | --- |
| `cmake --workflow --preset build-tty-service-image` | Real TTY ELF, startup and freestanding service contract |
| `cmake --workflow --preset build-ramfs-service-image` | Canonical seed plus real RAMFS ELF; complete load footprint and external stack within 192 pages |
| `cmake --workflow --preset build-vfs-service-image` | Real VFS ELF and private adapters; complete footprint and external stack within 336 pages |
| `cmake --workflow --preset build-ds-service-image` | Real DS (Data Store) ELF; complete footprint and external stack within 64 pages |
| `cmake --workflow --preset test-qemu-ds` | Boots seven-service RISC-V64 system with real DS, controller, and subscriber peers; verifies dynamic endpoint/MEM publication, exact-direction grants, ownership isolation, async kernel notifications, `REPLACE_OWNER` invalidation, and `PURGE_OWNER` cleanup |
| `cmake --workflow --preset build-sched-service-image` | Real SCHED (user-space scheduler policy) ELF; complete footprint and external stack within 32 pages |
| `cmake --workflow --preset test-qemu-sched` | Boots seven-service RISC-V64 system with real DS and SCHED servers; verifies DS `"service.sched"` discovery, policy takeover, real `NO_QUANTUM` priority decay/renewal, `SET_NICE`, periodic `BALANCE` promotion, `STOP` release, and authorization enforcement |
| `cmake --workflow --preset build-rs-service-image` | Real RS (Reincarnation Server) ELF; complete footprint and external stack within 48 pages |
| `cmake --workflow --preset test-qemu-rs` | Boots seven-service RISC-V64 system with real DS, SCHED, and RS servers; dynamically spawns and reaps four real `APPLICATION` workers to verify endpoint rotation, `PRESERVE`/`DISCARD` recovery, heartbeat watchdog, `max_restarts` `FAILED` bounds, async DS/RS notifications, and zero RS kernel privilege |
| `cmake --workflow --preset build-blk-service-image` | Real BLK (VirtIO block driver/cache) ELF; complete footprint and external stack within 48 pages |
| `cmake --workflow --preset test-qemu-blk` | Boots five-service RISC-V64 system twice against one shared raw VirtIO-MMIO v2 disk image; verifies DS discovery, `BLK_CONTROL` authorization, LRU dirty eviction, FUA/FLUSH durability across cold QEMU reboot, cache hits, and range/grant checks |
| `cmake --workflow --preset test-qemu-irq-routing` | Boots seven-service RISC-V64 system with real `TTY` (UART0 PLIC source 10), `RS` (`IRQ_POLICY`), `BLK` (`IRQ_CONTROL` + VirtIO-MMIO PLIC source `1..8`), and a zero-privilege peer; verifies shared hardware interrupts, joint re-enable barrier, live UART coexistence, mid-service policy revocation, post-revocation IRQ delivery, and clean unrouting |
| `cmake --workflow --preset test-qemu-ipc-async` | Boots four isolated Sv39 U-mode processes to verify `SENDNB` (operation 21) and bounded kernel `SENDA` (operation 22: mixed batches, `DONT_QUEUE`, `CAPACITY` backpressure, `CANCEL`/`CANCEL_DEST`, `STATUS`, notification/sync/async receive precedence, `REPLY_RECEIVE` async pop, endpoint-close reclamation, and exact baseline cleanup) |
| `cmake --workflow --preset test-qemu-ipc-filter` | Boots four isolated Sv39 U-mode processes (`RS`, `PEER`, `NOISE`, `UNPRIV`) to verify `IPC_FILTER` (operation 23: privilege enforcement, blacklist/whitelist chains across sync `SEND`/`SENDNB`, `SENDA`, and `NOTIFY`, unfiltered `REPLY` bypass, `micros_runtime_receive_timed()` timely match and real hardware-timer `TIMED_OUT` expiry, endpoint-close filter/alarm reclamation, and exact baseline cleanup) |
| `cmake --workflow --preset test-qemu-grant-ext` | Boots four isolated Sv39 U-mode processes (`OWNER`, `DELEGATOR`, `TRUSTED`, `WORKER`) to verify `GRANT_EXT` (operation 24: `GRANT_MAGIC`/`GRANT_WILDCARD` privilege gating, depth-5 indirect delegation and cycle detection, `MAGIC`/`ANY` grants, real Sv39 `CPF_TRY` remote-fault marking and `REVOKE_FAULTED`, full and partial-progress `VSAFECOPY`, endpoint-close reclamation, and exact baseline cleanup) |
| `cmake --workflow --preset build-mfs-service-image` | Standalone `micros-mfs-service.elf`; complete footprint and external stack within 64 pages |
| `cmake --workflow --preset test-qemu-mfs` | Stops the first RISC-V64 QEMU instance at the guest's durable dirty-volume marker; boots a second on the same image to check data and metadata, orphan recovery, and clean unmount/remount |
| `cmake --workflow --preset build-mfs-root-image` | Builds the bootable seven-service kernel, checked service and application ELFs, and the initial MFS disk |
| `cmake --workflow --preset test-qemu-mfs-root` | Rejects a blank disk without formatting it, checks descriptor I/O and private file mappings through VFS, and verifies persistence and ownership balance across two cold boots |
| `cmake --workflow --preset build-os-full-image` | Builds the unified 11-service resilient kernel (`launcher`, `vm`, `pm`, `tty`, `blk`, `vfs`, `mfs`, `net`, `ds`, `sched`, `rs`), checked service ELFs, and the 8 MiB persistent MFS v2 root disk (1024 inodes, double-indirect files, LRU block cache, 256-vnode hashed VFS) shipping `/bin/sh` (`user/posix_sh/`), `/bin/ps`, all eleven multi-call POSIX suites (`/bin/putils`, `/bin/xutils`, `/bin/butils`, `/bin/lutils`, `/bin/dutils`, `/bin/lyutils`, `/bin/nutils`, `/bin/tutils`, `4755` `/bin/autils`, `/bin/sshutils`, `/bin/dbgutils`) with all 182 `/bin/<cmd>` entries/hardlinks, the native RISC-V64 C17 compiler (`/bin/c17`, `/bin/cc`, `/lib/ld.so`, `/lib/crt0.elf`), all 79 real `/usr/include/*.h` POSIX.1-2024 headers plus `<sys/blkdev.h>`, `<sys/cgroup.h>`, `<sys/mount.h>`, `<sys/sandbox.h>`, and `<sys/swap.h>`, `/dev`, `/proc`, `/mnt`, and `/run` mountpoints (`devfs`/`procfs` including ChaCha20 CSPRNG `/dev/urandom`, `/dev/loop0..3`, `/dev/mapper/*`, live `/proc/blk`, `/proc/mounts`, `/proc/<pid>/maps`, `/proc/sys/kernel/randomize_va_space`, `/proc/sys/vm/reclaim_limit`, `/proc/swaps`, `/proc/stat`, `/proc/vmstat`, `/proc/perf/{stat,samples,ctl}`, `/proc/services`, and `/proc/net/{arp,conntrack,ctl,dev,fw,nat,netns,route,tcp,udp,wg}`, plus `/etc/fstab`-mounted quota-bounded `tmpfs` on `/run`), `0600` `/etc/shadow`, `0440` `/etc/sudoers`, `/etc/ssh`, `/etc/ssl`, `/etc/wireguard`, `/etc/fstab`, `/etc/syslog.conf`, `/etc/rc`, `/etc/rc.conf`, `/etc/rc.shutdown`, `/etc/rc.d/*`, `/var/{log,run,spool/cron/crontabs}`, `1777` `/tmp`, and standard `/etc` configuration files ([ADR-0207](../adr/0207-lifted-elf-spawn-limits-and-unified-os-image.md), [ADR-0214](../adr/0214-unified-full-posix-os-userland.md), [ADR-0215](../adr/0215-native-riscv64-c17-compiler-and-self-hosting.md), [ADR-0216](../adr/0216-posix-lex-and-yacc-utilities.md), [ADR-0218](../adr/0218-posix-networking-utilities-suite.md), [ADR-0219](../adr/0219-scaled-mfs-v2-block-cache-and-sdk.md), [ADR-0220](../adr/0220-vfs-character-devices-and-procfs.md), [ADR-0221](../adr/0221-binary-toolchain-archives-and-shared-libraries.md), [ADR-0222](../adr/0222-multi-user-authentication-and-account-admin-utilities.md), [ADR-0223](../adr/0223-unified-11-service-resilient-control-plane.md), [ADR-0224](../adr/0224-network-daemons-httpd-and-rlogind.md), [ADR-0225](../adr/0225-c17-ieee754-floating-point-and-math-exports.md), [ADR-0226](../adr/0226-gzip-deflate-and-shell-line-editing.md), [ADR-0227](../adr/0227-c17-full-sdk-selfhosting-and-c17-features.md), [ADR-0228](../adr/0228-live-rs-self-healing-service-supervision.md), [ADR-0229](../adr/0229-modern-unix-essentials-and-live-memory-telemetry.md), [ADR-0230](../adr/0230-proc-net-and-system-introspection-utilities.md), [ADR-0231](../adr/0231-chacha20-csprng-and-modern-ssh2-suite.md), [ADR-0232](../adr/0232-pure-posix-tls13-x509-and-https.md), [ADR-0233](../adr/0233-pure-posix-sftp-v3-and-scp.md), [ADR-0234](../adr/0234-system-operations-syslogd-crond-and-crontab.md), [ADR-0235](../adr/0235-vfs-chroot-and-sticky-directory-protections.md), [ADR-0236](../adr/0236-mfs-v2-administration-mkfs-and-fsck.md), [ADR-0237](../adr/0237-shebang-exec-rc-boot-and-graceful-shutdown.md), [ADR-0238](../adr/0238-proc-net-arp-route-dig-and-ntpdate.md), [ADR-0239](../adr/0239-cross-service-rlimit-enforcement-and-ulimit.md), [ADR-0240](../adr/0240-live-syscall-tracing-wx-text-patching-and-debugging-toolchain.md), [ADR-0241](../adr/0241-dynamic-vfs-mounts-tmpfs-bind-and-mount-security.md), [ADR-0242](../adr/0242-net-stateful-firewall-dynamic-routing-and-ctl.md), [ADR-0243](../adr/0243-kernel-perf-profiler-and-live-vm-sched-telemetry.md), [ADR-0244](../adr/0244-chacha20-aslr-pie-executables-and-dynamic-linker.md), [ADR-0245](../adr/0245-pledge-unveil-sandboxing-and-sudo-delegation.md), [ADR-0246](../adr/0246-wireguard-l3-vpn-tunnel-and-wg-utility.md), [ADR-0247](../adr/0247-elastic-virtual-memory-swap-clock-reclaim-and-oom.md), [ADR-0248](../adr/0248-os-containers-namespaces-and-cgroups.md), [ADR-0249](../adr/0249-fine-grained-smp-locks-and-cpu-affinity.md), [ADR-0250](../adr/0250-loopback-block-devices-and-authenticated-encrypted-volumes.md), [ADR-0251](../adr/0251-network-namespaces-veth-and-stateful-nat.md)) |
| `cmake --workflow --preset test-qemu-os-full` | Boots the unified 11-service self-hosting full-POSIX OS image twice on 4-hart QEMU `virt -smp 4` with a shared 8 MiB persistent MFS v2 disk and VirtIO-Net peer; verifies lifted 127-page ELF loading (`/sbin/osfulltest`), 28-arg/24-env `fork`+`execve`, 4-hart concurrent SMP pthreads + MFS `MAP_SHARED` & `<ndbm.h>` persistence + VirtIO-Net dual-stack TCPv4/UDPv6/RAW ICMP/DNS/HTTP, all 14 POSIX shell/utility/compiler/generator/networking/toolchain/auth/SSH/debugging suites (including multi-file `make` + `c17`/`cc`, `yacc -d` + `lex` + `c17 -ly -ll`, `ar`/`nm`/`strings`/`strip` + `-shared -fPIC` `dlopen`, `readelf`/`objdump`/`strace`/`mdb`/`perf`/`vmstat`/`ldd`/`sandbox` live breakpoint+single-step, `ET_CORE` crash analysis, ChaCha20 ASLR + ELF64 PIE `/lib/ld.so` + `DT_NEEDED`/Full RELRO/`AT_SECURE` verification, `pledge`/`unveil`/`NO_NEW_PRIVS` sandboxing + `sudo`/`visudo` `/etc/sudoers` delegation, and 4-hart statistical CPU/VM/syscall profiling, `useradd`/`passwd`/`su`/`sudo`/`visudo`/`login`, `host`/`ping`/`nc`/`httpget`/`ifconfig`/`netstat`/`arp`/`route`/`dig`/`ntpdate`/`fwctl`/`wg` over IPv4 & IPv6 (including encrypted WireGuard `wg0` L3 VPN tunnels), live multi-client `httpd` and authenticated TCP-to-PTY `rlogind` over both loopback and external VirtIO-Net, and live encrypted SSH-2 & SFTP v3 `ssh-keygen`/`sshd`/`ssh`/`sftp`/`scp` with persisted Ed25519 keys and `known_hosts` plus TLS 1.3 HTTPS `certgen`/`httpd --tls`/`httpget https://` with persisted X.509v3 Ed25519 CA and leaf certificates, plus `RS`-supervised `syslogd`, `logger`, `crontab`, and `crond` over `/var/run/log`, plus VFS `chroot(2)` jails and sticky-directory hardlink/symlink/regular protections, plus on-target `mkfs.mfs`/`fsck.mfs` volume formatting, corruption detection, and repair, plus native `#!` shebang execution, PID-1 `/etc/rc` boot orchestration, `/etc/rc.d/*` services, `/etc/rc.shutdown`, and `/bin/shutdown`), the 79-header on-disk `/usr/include` SDK, live `/dev` (`null`/`zero`/`full`/`urandom`) and `/proc` (`version`/`mounts`/`meminfo`/`swaps`/`sys/vm/reclaim_limit`/`stat`/`vmstat`/`perf/*`/`services`/`self/status`/`self/limits`), elastic virtual memory (`/bin/mkswap`/`/bin/swapon`/`/bin/swapoff`, `>8 MiB` `VM -> BLK` swapfile overcommit, Sv39 Clock hot/cold reclamation, true `mlock` pinning, zero-I/O `fork()` of swapped pages, `SIGKILL` OOM killer, and reboot persistence), OS containers (UTS/PID/Mount namespaces, cgroup v2 `pids.max`/`memory.max` OOM/`cpu.weight`, `/bin/hostname`, `/bin/unshare`, `/bin/cgctl`, `<sys/cgroup.h>`), cross-service enforced POSIX resource limits (`RLIMIT_NOFILE`, `RLIMIT_FSIZE`/`SIGXFSZ`, `RLIMIT_AS`, `RLIMIT_DATA`, `RLIMIT_CPU`/`SIGXCPU`) and `/bin/sh` `ulimit`, + `ps -e` verification of `DS`/`SCHED`/`RS`, reboot binary + mtime (`make -q`) persistence, and exact resource baseline restoration |
| `cmake --workflow --preset test-qemu-vm-fault` | Boots the production shell and verifies multi-L0 demand-zero `mmap`, grants over mapped buffers, `mprotect`/`PROT_NONE` preservation, partial `munmap`, fatal user fault containment (`MICROS_PM_EXIT_FAULT`), and baseline resource equality |
| `cmake --workflow --preset test-qemu-vfs-posix` | Boots production init and shell, streams 8 KiB through a child's pipe-backed stdout, checks EOF, broken pipe, descriptor flags, seek and metadata, and compares the resource baseline |
| `cmake --workflow --preset test-qemu-exec` | Boots production init and shell, runs `/sbin/exectest` to verify failed `exec` rollback, dynamic `mmap`/`PROT_NONE` teardown, `FD_CLOEXEC` pipe EOF, preserved PID/descriptors/offset, chained `exec` into `/bin/ps` with updated command name, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-fork` | Boots production init and shell, runs `/sbin/forktest` to verify copy-on-write `fork` across static/dynamic/hidden/demand-zero pages, hardware store-fault COW split and sole-owner promotion, shared VFS seek offsets, `fork` + `pipe` + `dup2` + `FD_CLOEXEC` + `exec` (`/bin/echo`), nested `fork`, read-only COW write fault containment, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-signals` | Boots production init and shell, runs `/sbin/signals` to verify `sigaction`/`sigprocmask`/`sigsuspend`/`sigreturn`, nested handlers, `EINTR` on blocked VFS pipe read and PM `wait`, `SIGSTOP`/`SIGCONT` (`WUNTRACED`/`WCONTINUED`), `SIGCHLD`, PID 1 protection, async `SIGKILL`, `fork`/`exec` inheritance, caught hardware `SIGILL`/`SIGSEGV`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-job-control` | Boots production init and shell, runs `/sbin/jobtest` to verify `setpgid`/`getpgid`/`setsid`/`getsid`, `EACCES` after `exec`, `tcgetpgrp`/`tcsetpgrp` and background `SIGTTOU`, process-group `kill`/`wait`, background `SIGTTIN` and orphaned pgrp `SIGHUP`/`SIGCONT`/`EIO`, real UART `Ctrl-Z`/`Ctrl-C` foreground job signaling, init orphan reaping, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-credentials` | Boots production init and shell, runs `/sbin/credtest` to verify UID/GID/supplementary-group transitions, `umask`, `chmod`/`fchmod`, `chown`/`fchown`, `access` real vs effective IDs, directory traversal/SGID/sticky-bit enforcement, set-UID/set-GID `exec`, cross-process `kill` authorization, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-timers` | Boots production init and shell, runs `/sbin/timertest` to verify `clock_gettime`/`clock_settime`/`clock_getres`, per-process CPU time, relative and absolute `nanosleep`/`clock_nanosleep` with `EINTR` remainder, periodic `setitimer`/`alarm` (`exec` preservation, `fork` clearing), POSIX `timer_*` expiration ordering, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-termios` | Runs `/sbin/termiostest` from the production shell and checks UART termios and timed reads, PTY paired I/O, `/dev/tty`, foreground input signals, session hangup, and exact baseline restoration |
| `cmake --workflow --preset test-qemu-pthread` | Boots production init and shell, runs `/sbin/pthreadtest` to verify POSIX threads (`pthread_create`/`join`/`exit`/`detach`, custom/guarded stacks, per-thread `errno`, `pthread_once`, TLS keys and multi-pass destructors, `NORMAL`/`ERRORCHECK`/`RECURSIVE`/timed and `PTHREAD_PROCESS_SHARED` mutexes, condvars, rwlocks, reusable barriers, spinlocks, cancellation + LIFO cleanup handlers, thread-aware pipe I/O and sleeps, `pthread_sigmask`/`pthread_kill`, `pthread_atfork`, and exact baseline resource restoration) |
| `cmake --workflow --preset test-qemu-sockets` | Boots production init and shell, runs `/sbin/socktest` (pure standard POSIX C) to verify `AF_UNIX` (`socketpair`, `S_IFSOCK`, `SCM_RIGHTS` FD passing across `fork`, `SOCK_DGRAM`), `AF_INET` loopback TCP/UDP (nonblocking `EINPROGRESS`/`SO_ERROR`, `SO_REUSEADDR`, `TCP_NODELAY`, 3 KiB streaming, half-close, `ECONNRESET`, `SIGPIPE`/`MSG_NOSIGNAL`, `fork`+`exec` inheritance, `SO_RCVTIMEO`), `<arpa/inet.h>`/`<netdb.h>`, mixed `poll`/`select`, `EINTR` on `accept`, multithreaded `<pthread.h>` TCP server/client, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-ptrace-coredump` | Boots production init and shell, runs `/sbin/ptracetest` (pure standard POSIX C) to verify `PTRACE_TRACEME`/`ATTACH`/`DETACH`/`CONT`/`KILL`/`PEEKDATA`/`POKEDATA`/`GETREGS`/`SETREGS` across real RISC-V64 `ebreak` and `exec` `SIGTRAP` stops, tracer-exit auto-detach cleanup, cumulative `getrusage`/`times`/`wait4`, `ITIMER_VIRTUAL`/`ITIMER_PROF` (`SIGVTALRM`/`SIGPROF`), real `SIGSEGV` RISC-V64 ELF64 `ET_CORE` (`PT_NOTE` `NT_PRSTATUS` + `PT_LOAD` stack snapshot) and `WCOREDUMP`, `RLIMIT_CORE = 0`, symlink `O_NOFOLLOW` refusal, non-root `rlim_max` and non-dumpable set-UID checks, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-shutdown` | Boots production init and shell, runs `/sbin/shutdowntest` (pure standard POSIX C) across two QEMU runs to verify non-root `EPERM` and invalid `EINVAL` rejection, `sync()`, orderly `RB_POWER_OFF` (`SIGTERM` graceful exit + `SIG_IGN` grace-timer `SIGKILL` escalation + VFS/TTY quiesce + OpenSBI `SBI_RESET_TYPE_SHUTDOWN`), and live `RB_AUTOBOOT | RB_NOSYNC` (`SBI_RESET_TYPE_COLD_REBOOT` cold-resetting QEMU into a verified second boot and clean poweroff) |
| `cmake --workflow --preset test-qemu-sysinfo` | Boots production init and shell, runs `/sbin/sysinfotest` (pure standard POSIX C) to verify live `getloadinfo()`, `sysinfo()`, and soft-float-free `getloadavg()` across a deterministic 2-child CPU load burst (verifying `current_runnable`, `sample_count`, `history[]`, and 1m/5m/15m load averages), coherent system-wide `/bin/ps -e`/`-ef`/`-p 1 -o` listing live bootstrap services and user processes alongside unchanged 0-arg `/bin/ps`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-smp` | Boots production init and shell on 4 RISC-V64 harts (`-smp 4`, OpenSBI HSM/sIPI/RFENCE) and runs `/sbin/smptest` (pure standard POSIX C) to verify `sysconf(_SC_NPROCESSORS_*) == 4`, true 4-hart parallel atomic barrier + 4000-handoff ring ping-pong + 200,000 contended `amoadd`, concurrent `fork()`/COW/`mprotect()` remote Sv39 TLB shootdowns, cross-hart `SIGUSR1`/`SIGKILL` quiescing of a hot U-mode spinner, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-libc` | Boots production init and shell, runs `/sbin/posixtest` and `/sbin/sysdbtest` (pure standard POSIX C with zero `micros/*.h` includes) to verify public POSIX headers, `errno`, `malloc`/`mmap`, `stdio`, VFS/dir/fcntl/stat, `fork`/`execvp`/`waitpid`, `sigaction(SA_SIGINFO)`, clocks/timers, `<locale.h>`, `<sys/utsname.h>`, `sysconf`/`pathconf`/`gethostname`, `<fnmatch.h>`, `<glob.h>`, `<regex.h>`, `<pwd.h>`, `<grp.h>`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-shell` | Boots production init with the pure standard POSIX C shell (`user/posix_sh/`) as `/bin/sh` and verifies quoting, expansions, pipelines, redirections, control flow, globbing, subshells, scripts/`-c`, `read`, `trap`, background jobs/`wait`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-utils` | Boots production init with `user/posix_sh/` as `/bin/sh` and `user/posix_utils/` as `/bin/putils`, verifies the multi-call POSIX utilities suite across filesystem mutations, text-processing pipelines, `argv[0]` basename dispatch, identity/env/sleep, recursive `rm -rf`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-ext-utils` | Boots production init and shell with `user/posix_ext_utils/` as `/bin/xutils` and runs `/sbin/xutilstest` (pure standard POSIX C17) to verify `sed`, `awk`, `find`, `xargs`, `diff`, `pax` (`ustar` and `cpio`), symlink `argv[0]` basename dispatch, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-conformance` | Boots production init and shell and runs `/sbin/conftest` (`tests/qemu/posix_conformance_workload.c`, unchanged pure standard POSIX C17 also run on host Linux via `posix-conformance-workload` CTest) to verify multithreaded TCP/pipe service, multiprocess COW `fork` + `shm_open`/`mmap` + named semaphores + `fcntl(F_SETLKW)` locks + `getrusage`, priority `<mqueue.h>`, `<regex.h>`/`<fnmatch.h>`, `CLOCK_MONOTONIC`/`nanosleep`, `_POSIX_*`/`sysconf(_SC_*)` consistency, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-dlfcn` | Boots production init and shell with real RISC-V64 `.so` shared libraries under `/lib/` and runs `/sbin/dltest` (pure standard POSIX C17) to verify `<dlfcn.h>` (`dlopen`, `dlsym`, `dlclose`, `dlerror`, `dladdr`) over W^X Sv39 VM pages with `DT_NEEDED`, RELRO, `fence.i`, constructors/destructors, `RTLD_LOCAL`/`RTLD_GLOBAL`/`RTLD_DEFAULT`/`RTLD_NEXT`, thread-local `dlerror()`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-math` | Boots production init and shell and runs `/sbin/mathtest` (pure standard POSIX C17) to verify RV64IMAC IEEE-754 soft-float arithmetic, per-thread `<fenv.h>` rounding modes and exception flags, `<math.h>`, `strtod`/`strtof`, `snprintf` `%f`/`%e`/`%g`/`%a`, `*scanf`, and Issue 8 Base headers/libc utilities with exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-rt-signals` | Boots production init and POSIX `/bin/sh` and runs `/sbin/rttest` (pure standard POSIX C17) to verify realtime signals (`SIGRTMIN..SIGRTMAX`, `sigqueue`, `sigpending`, `sigwait*`, `SA_SIGINFO`), `SIGEV_THREAD` timers and message queues, robust mutexes (`EOWNERDEAD`/`ENOTRECOVERABLE`), `system()`/`popen()`/`pclose()`, `<setjmp.h>`/`<wordexp.h>`, and Issue 8 service/runtime interfaces (`F_OFD_*`, `MSG_CMSG_CLOFORK`, `posix_getdents`, `fexecve`, `waitid`, `getres*id`/`setres*id`, `O_TTY_INIT`, `posix_close`) with exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-aio` | Boots production init and shell and runs `/sbin/aiotest` (pure standard POSIX C17) to verify `<aio.h>` (`aio_read`/`aio_write`/`aio_fsync`/`aio_cancel`/`aio_suspend`/`lio_listio`, `SI_ASYNCIO`, `SIGEV_THREAD`, `O_APPEND`, concurrent pipe I/O, `fork()` safety), `<wchar.h>` wide formatted I/O (`fwprintf`/`wprintf`/`fwscanf`/`wscanf`/`swscanf`, `open_wmemstream`, `wcscoll_l`/`wcsxfrm_l`/`wcscasecmp_l`/`wcsncasecmp_l`), and exact baseline resource restoration |
| `cmake --workflow --preset build-application-images` | Checked standalone ELFs for production `init`, `sh`, `echo`, `cat`, `ls`, `ps`, runtime probes, and `userland-seed.bin` / `application-seed.bin` / `elf-spawn-seed.bin` |
| `cmake --workflow --preset test-qemu-shell` | Boots the full six-service v0.1 system into production `/sbin/init` and `/bin/sh`, executes `echo`, `cat /etc/motd`, `ls /bin`, `ps`, and `exit`, verifies baseline resource equality, and shuts down cleanly |

Application outputs are under `build/riscv64-application-images/`, including
`applications/userland-seed.bin`, `applications/application-seed.bin`, and
`applications/elf-spawn-seed.bin`. Exact image/startup limits are in
[the runtime map](../architecture/application-runtime.md) and
[the shell contract](../architecture/init-shell.md).

### Booting the persistent root

After `build-mfs-root-image`, copy the generated seed to a new writable image.
Attach that writable image again on later boots to retain changes. The
build can regenerate the seed and does not use the writable copy.

```bash
cp -n build/riscv64-mfs-root/mfs-root.seed.img micros-root.img
qemu-system-riscv64 -machine virt,aia=none -m 128M -smp 1 -nographic \
    -bios default -kernel build/riscv64-mfs-root/kernel/micros.elf \
    -global virtio-mmio.force-legacy=false \
    -drive file=micros-root.img,if=none,format=raw,id=hd0 \
    -device virtio-blk-device,drive=hd0
```

The boot image expects a preformatted [MFS volume](../adr/0153-vfs-mfs-root-filesystem.md).
After `exit`, init starts a new shell. Use QEMU's `Ctrl-a x` to leave QEMU.

## Stack bounds

Under [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), stack
frame limits are enforced directly during RISC-V compilation with
`-Wframe-larger-than=` (768 bytes for applications, 1,792 bytes for static
services, 5,632 bytes for the debug kernel, and 1,024 bytes for
emergency-stack panic and fault translation units). The earlier Python static
stack prover (`test-stack-evidence`) and GDB-coupled panic/terminal
controllers (`test-qemu-terminal-failure`, `test-qemu-panic-trace`) are
retired; panic, UART seizure, and panic stack-trace coverage remain in
`test-qemu-panic`, `test-qemu-uart-console`, `panic-control`, and
`panic-trace`.

## Documentation-only checks

After staging the complete documentation change, use the same authoritative
planner rather than manually substituting a smaller plan:

```bash
git add <intended-files>
git diff --quiet
git ls-files --others --exclude-standard
git write-tree
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier pr --base origin/main --execute --fresh
```

For a pure documentation diff, the plan runs `tools/check_docs.py` and the
staged, worktree and branch-range whitespace checks. Native, QEMU and stack
executions are N/A, not missing author evidence. The documentation gate checks
links, formatting, instruction files, ADR status and the development/runtime
graphs. Review exact changed links and anchors as well as that output.
