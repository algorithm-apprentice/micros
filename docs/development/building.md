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
  Reset;
- Initialized Git submodules (`git clone --recursive` or
  `git submodule update --init --recursive`) for the pinned upstream
  `third_party/zlib` (`v1.3.1`) self-hosting test corpus.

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
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --test test_check_posix_conformance.PosixConformanceMatrixTest.test_repository_matrix_passes
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --tier full --list
```

Focused selection may repeat `--test`; it does not establish PR coverage.
Listing executes no test or source proof. The runner reports each selected
test's start, outcome and duration, then the slowest ten. Workflow execution
forwards those records live while retaining exact raw logs and source-drift
checks. Only explicit receipt modes collect reusable profiles.

Direct `python -m unittest` remains available for isolated host Python tests
and cold-path diagnosis. No host test result substitutes for the affected QEMU
component or cross-service integration gate.

Under [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), the
retired pre-v0.1 lexical-offset `selected_*` observation orchestrators and
frozen source-layout locks were replaced by direct contract-first CTests
(`endpoint-profile`, `ipc-model`, `grant-ext`, `bootstrap-control`,
`vm-core`, `pm-coordinator`, `tty-core`, `vfs-core`, `net-ns-nat`, etc.) and
compiler-native `-Wframe-larger-than=` frame bounds. The EV02 work-count
regression CTests remain part of `test-unit-fast` and `test-unit`:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target work_counts_test work_observation_disabled_test
ctest --test-dir build/host-debug --output-on-failure -R '^(work-counts|work-observation-disabled)$'
```

## Validation planning

Contract-first native CTests cover every kernel and service subsystem directly
(111 CTests total: 105 fast + 6 slow randomized models). Build and run focused
native subsets during iteration, and run full `test-unit` plus the affected
QEMU workflows before review:

```bash
cmake --preset host-debug
cmake --build build/host-debug
ctest --test-dir build/host-debug --output-on-failure -R '^(endpoint-profile|vm-core|pm-coordinator|tty-core|vfs-core|vfs-net|net-ns-nat|container)$'
```

For VM bootstrap geometry and canonical page transport boundaries:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target vm_bootstrap_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^vm-bootstrap$'
```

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

Use the supported explicit environment and the contract-first native/QEMU gates
([ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md)):

```bash
cmake --preset host-debug
cmake --build build/host-debug --target runtime_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^user-runtime$'
cmake --workflow --preset test-qemu-user-runtime
```

## Bootstrap allocation work and authority evidence

MEM01's [Accepted allocation contract](../architecture/bootstrap-allocation.md)
owns lowest-address selection, range safety and cursor coherence, verified by
the native allocator/ownership CTests and the real QEMU allocator gate:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target frame_allocator_test frame_ownership_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^(frame-allocator|frame-ownership)$'
cmake --workflow --preset test-qemu-frame-allocator
```

## Kernel mapping work and authority evidence

MEM02 retains largest legal leaves, checked table identities, and real
128/256 MiB MMU evidence under its
[Accepted contract](../architecture/kernel-mapping-topology.md):

```bash
cmake --preset host-debug
cmake --build build/host-debug --target sv39_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^sv39-encoding$'
cmake --workflow --preset test-qemu-mmu
```

## Selected ownership work and authority evidence

Under [ADR-0147](../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md), the
retired lexical-offset `selected_*` observation orchestrators were replaced by
the direct contract-first kernel/scheduler/VM/PM/VFS CTests and QEMU component
gates:

```bash
cmake --preset host-debug
cmake --build build/host-debug --target frame_ownership_test kernel_objects_test scheduler_test
ctest --test-dir build/host-debug --output-on-failure --no-tests=error -R '^(frame-ownership|kernel-objects|scheduler-core)$'
```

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
| `cmake --workflow --preset test-qemu-blk` | Boots five-service RISC-V64 system twice against one shared raw VirtIO-MMIO v2 disk image; verifies DS discovery, pure user-space `lib/virtio/virtio_blk.c` + `DEVICE_CONTROL` authorization, LRU dirty eviction, FUA/FLUSH durability across cold QEMU reboot, cache hits, and range/grant checks |
| `cmake --workflow --preset test-qemu-irq-routing` | Boots seven-service RISC-V64 system with real `TTY` (UART0 PLIC source 10), `RS` (`IRQ_POLICY`), `BLK` (`IRQ_CONTROL` + VirtIO-MMIO PLIC source `1..8`), and a zero-privilege peer; verifies shared hardware interrupts, joint re-enable barrier, live UART coexistence, mid-service policy revocation, post-revocation IRQ delivery, and clean unrouting |
| `cmake --workflow --preset test-qemu-ipc-async` | Boots four isolated Sv39 U-mode processes to verify `SENDNB` (operation 21) and bounded kernel `SENDA` (operation 22: mixed batches, `DONT_QUEUE`, `CAPACITY` backpressure, `CANCEL`/`CANCEL_DEST`, `STATUS`, notification/sync/async receive precedence, `REPLY_RECEIVE` async pop, endpoint-close reclamation, and exact baseline cleanup) |
| `cmake --workflow --preset test-qemu-ipc-filter` | Boots four isolated Sv39 U-mode processes (`RS`, `PEER`, `NOISE`, `UNPRIV`) to verify `IPC_FILTER` (operation 23: privilege enforcement, blacklist/whitelist chains across sync `SEND`/`SENDNB`, `SENDA`, and `NOTIFY`, unfiltered `REPLY` bypass, `micros_runtime_receive_timed()` timely match and real hardware-timer `TIMED_OUT` expiry, endpoint-close filter/alarm reclamation, and exact baseline cleanup) |
| `cmake --workflow --preset test-qemu-grant-ext` | Boots four isolated Sv39 U-mode processes (`OWNER`, `DELEGATOR`, `TRUSTED`, `WORKER`) to verify `GRANT_EXT` (operation 24: `GRANT_MAGIC`/`GRANT_WILDCARD` privilege gating, depth-5 indirect delegation and cycle detection, `MAGIC`/`ANY` grants, real Sv39 `CPF_TRY` remote-fault marking and `REVOKE_FAULTED`, full and partial-progress `VSAFECOPY`, endpoint-close reclamation, and exact baseline cleanup) |
| `cmake --workflow --preset build-mfs-service-image` | Standalone `micros-mfs-service.elf`; complete footprint and external stack within 128 pages |
| `cmake --workflow --preset test-qemu-mfs` | Stops the first RISC-V64 QEMU instance at the guest's durable dirty-volume marker; boots a second on the same image to check data and metadata, orphan recovery, and clean unmount/remount |
| `cmake --workflow --preset build-mfs-root-image` | Builds the bootable seven-service kernel, checked service and application ELFs, and the initial MFS disk |
| `cmake --workflow --preset test-qemu-mfs-root` | Rejects a blank disk without formatting it, checks descriptor I/O and private file mappings through VFS, and verifies persistence and ownership balance across two cold boots |
| `cmake --workflow --preset test-qemu-net` | Boots the isolated user-space `NET` service over VirtIO-Net MMIO v2 and Layer-2 peer (`tools/qemu_smoke_net_peer.py`), verifying `<net/if.h>` live interface indices (`lo`/`eth0`/`wg0`), DHCPv4, ARP, dual-stack TCP/UDP/RAW IPv4/IPv6, RFC 1035 DNS, and exact baseline restoration ([ADR-0206](../adr/0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md)) |
| `cmake --workflow --preset test-qemu-shell-sifive-u` | Boots the unmodified RISC-V64 shell binary on QEMU `sifive_u` (`-machine sifive_u`, SiFive UART + PLIC) using generic FDT platform discovery ([ADR-0260](../adr/0260-generic-fdt-platform-discovery-and-multi-board-bringup.md)) |
| `cmake --workflow --preset test-qemu-virtio-periph` | Boots QEMU `virt` with VirtIO-RNG and VirtIO-9p (`hostshare`), verifying `/proc/platform`, hardware RNG entropy, bidirectional `9P2000.L` host-guest directory sharing (`mount -t 9p`), and exact baseline restoration ([ADR-0261](../adr/0261-virtio-rng-virtio-9p-and-proc-platform.md)) |
| `cmake --workflow --preset test-qemu-storage` | Boots QEMU `virt` twice with two secondary VirtIO-Blk disks (host-seeded GPT FAT32+ext2 and guest-formatted MBR FAT32+ext2) plus loopback MBR `/dev/loop0p1`, verifying cold-reboot durability, host `FAT1 == FAT2`/LFN checks, Linux `e2fsck -fn` zero errors, `debugfs` payload verification, and exact baseline restoration ([ADR-0262](../adr/0262-multidisk-virtio-blk-partitions-vfat-and-ext2.md)) |
| `cmake --workflow --preset build-os-full-image` | Builds the unified 11-service resilient kernel (`launcher`, `vm`, `pm`, `tty`, `blk`, `vfs`, `mfs`, `net`, `ds`, `sched`, `rs`), checked service ELFs, and the 32 MiB persistent MFS v2 root disk (1024 inodes, double-indirect files, 64-slot LRU block cache, 512-vnode hashed VFS) shipping `/bin/sh` (`user/posix_sh/`), `/bin/ps`, all eight retained multi-call POSIX suites (`/bin/putils`, `/bin/xutils`, `/bin/butils`, `/bin/nutils`, `/bin/tutils`, `4755` `/bin/autils`, `/bin/sshutils`, `/bin/dbgutils`) with 167 `/bin/<cmd>` entries/hardlinks, `/lib/ld.so` (`lib/ldso/`), all 84 `include/posix/` headers (76 POSIX.1-2024/XSI + 8 `sys/*` extension headers; 85 files installed in `/usr/include` including `micros/load_info.h`), `/dev`, `/proc`, `/mnt`, and `/run` mountpoints (`devfs`/`procfs` including ChaCha20 CSPRNG `/dev/urandom`, `/dev/random`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, `/dev/loop0..3`, `/dev/mapper/*`, `/dev/vd*`, live `/proc/blk`, `/proc/platform`, `/proc/lockstat`, `/proc/cgroups`, `/proc/version`, `/proc/uptime`, `/proc/cpuinfo`, `/proc/meminfo`, `/proc/mounts`, `/proc/<pid>/{status,limits,maps,ns,cgroup}`, `/proc/sys/kernel/{hostname,randomize_va_space}`, `/proc/sys/vm/reclaim_limit`, `/proc/swaps`, `/proc/stat`, `/proc/vmstat`, `/proc/perf/{stat,samples,ctl}`, `/proc/services`, and `/proc/net/{arp,conntrack,ctl,dev,fw,nat,netns,route,tcp,udp,wg}`, plus `/etc/fstab`-mounted quota-bounded `tmpfs` on `/run`), `0600` `/etc/shadow`, `0440` `/etc/sudoers`, `/etc/ssh`, `/etc/ssl`, `/etc/wireguard`, `/etc/fstab`, `/etc/syslog.conf`, `/etc/rc`, `/etc/rc.conf`, `/etc/rc.shutdown`, `/etc/rc.d/*`, `/var/{log,run,spool/cron/crontabs}`, `1777` `/tmp`, and standard `/etc` configuration files, plus dynamic `RS` driver `/sbin/virtio-rngd`, `/proc/rng_driver`, and `/proc/service_ctl` ([ADR-0207](../adr/0207-lifted-elf-spawn-limits-and-unified-os-image.md)..[ADR-0268](../adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) |
| `cmake --workflow --preset test-qemu-os-full` | Boots the unified 11-service full-POSIX OS image twice on 4-hart QEMU `virt -smp 4 -m 256M` with 5 pure user-space VirtIO devices (primary 32 MiB MFS v2 root disk, secondary MBR disk `/dev/vdb` + `/dev/vdb1`, VirtIO-Net peer, VirtIO-RNG, and VirtIO-9p); verifies lifted 127-page ELF loading (`/sbin/osfulltest`), 28-arg/24-env `fork`+`execve`, 4-hart concurrent SMP pthreads + MFS `MAP_SHARED` & `<ndbm.h>` persistence + VirtIO-Net dual-stack TCPv4/UDPv6/RAW ICMP/DNS/HTTP, the retained Stage-2 POSIX suites (`167` `/bin` entries including `/bin/mkfs.vfat` and `/bin/mkfs.ext2`) plus host Clang/LLD precompiled RV64IMAC probes/shared libraries under `/usr/libexec/osfull/` (`ar`/`nm`/`strings`/`strip` + `-shared -fPIC` `dlopen`, `readelf`/`objdump`/`strace`/`mdb` on DWARF v4 PIE/`perf`/`vmstat`/`ldd`/`sandbox`, `useradd`/`passwd`/`su`/`sudo`/`visudo`/`login`, `host`/`ping`/`nc`/`httpget`/`ifconfig`/`netstat`/`arp`/`route`/`dig`/`ntpdate`/`fwctl`/`wg`/`ip`, live `httpd` + `rlogind`, SSH-2/SFTP v3, TLS 1.3 HTTPS, `RS`-supervised `syslogd`/`crond`, `chroot`, `mkfs.mfs`/`fsck.mfs`, `#!` shebang + `/etc/rc` boot), the 84-header `include/posix/` on-disk `/usr/include` SDK (85 installed files), live `/dev` and `/proc` (`blk`, `platform`, `rng_driver`, `service_ctl`, `lockstat`, `cgroups`, `net/*`, `perf/*`, `stat`, `vmstat`, `swaps`, `services`, `<pid>/*`), elastic virtual memory (`128 MiB` VM pool, concurrent `48 MiB` multi-process RAM, `64 GiB`/`128 GiB` high-VA COW `fork`, `> 9 MiB` streaming PIE `bigpie.gz` via `/lib/ld.so`, chunked `mkswap`/`swapon`/`swapoff`, Sv39 Clock reclaim, `mlock`, OOM), OS containers & network namespaces (`CLONE_NEWNS`/`NEWUTS`/`NEWPID`/`NEWNET`, `veth`, L2 bridges, L3 IPv4/IPv6 forwarding, stateful SNAT/DNAT, cgroups v2, `/bin/{hostname,unshare,nsenter,cgctl,ip}`), fine-grained rank-ordered BKL-free SMP locks & CPU affinity (`/proc/lockstat`, `/bin/taskset`), loopback & `MCRYPT1` ChaCha20-Poly1305 AEAD encrypted volumes (`/dev/loop0`, `/dev/mapper/vault`, secondary `mount -t mfs`, `/bin/{losetup,cryptsetup}`), cross-service `rlimit`/`ulimit`, Stage N21 live 5-service `RS` fault recovery (`BLK`/`TTY`/`MFS`/`NET`/`SCHED`) and dynamic `/sbin/virtio-rngd` hardware driver lifecycle, cold-reboot persistence, and exact resource baseline restoration |
| `cmake --workflow --preset test-qemu-os-full-core` | Runs the `core` parallel two-boot domain shard of `test-qemu-os-full` with full post-init zero-leak resource baseline verification (GitHub Actions CI, Milestone 16) |
| `cmake --workflow --preset test-qemu-os-full-net` | Runs the `net` parallel two-boot domain shard of `test-qemu-os-full` with full post-init zero-leak resource baseline verification (GitHub Actions CI, Milestone 16) |
| `cmake --workflow --preset test-qemu-os-full-toolchain` | Runs the `toolchain` parallel two-boot domain shard of `test-qemu-os-full` with full post-init zero-leak resource baseline verification (GitHub Actions CI, Milestone 16) |
| `cmake --workflow --preset build-netbsd-os-image` | Builds the standalone bootable `micros` + unmodified NetBSD 10 OS (`build/riscv64-os-full/kernel/micros.elf`, Clang/LLD RV64 `--sysroot`, and from-scratch `64 MiB` native Linux `ext2` root `build/riscv64-os-full/netbsd-os-root.ext2.img` via `tools/build_netbsd_os_image.py`, zero `mfs-root.seed.img` overlay, zero legacy `putils`/`xutils`/`butils`/`user/posix_sh`) shipping `/lib/ld.so`, `/lib/libedit.so.0`, `/lib/libz.so.1`, interactive NetBSD `/bin/sh` (`-ledit`), 73 NetBSD 10 coreutils, `bmake-20260912`, standalone `/bin/mount`+`/bin/umount` (`user/mount/mount.c`), retained `micros` OS daemons/tools (`/bin/ps`, `/bin/nutils`, `/bin/tutils`, `4755` `/bin/autils`, `/bin/sshutils`, `/bin/dbgutils`), `/etc/rc*` + `ext2` `/etc/fstab`, and `/usr/include` SDK ([ADR-0267](../adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md), [ADR-0268](../adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) |
| `cmake --workflow --preset package-netbsd-board-image` | Packages a reproducible standalone `micros` + unmodified NetBSD 10 RISC-V64 board bring-up bundle (`build/riscv64-os-full/netbsd-board-image/`: `micros.elf`, flat `booti` v0.2 `micros.Image`, standalone native `ext2` `rootfs.img`, `extlinux/extlinux.conf`, `uEnv.txt`, `manifest.json`, `SHA256SUMS`) |
| `cmake --workflow --preset test-qemu-vm-fault` | Boots the production shell and verifies multi-L0 demand-zero `mmap`, grants over mapped buffers, `mprotect`/`PROT_NONE` preservation, partial `munmap`, fatal user fault containment (`MICROS_PM_EXIT_FAULT`), and baseline resource equality |
| `cmake --workflow --preset test-qemu-vfs-posix` | Boots production init and shell, streams 8 KiB through a child's pipe-backed stdout, checks EOF, broken pipe, descriptor flags, seek and metadata, and compares the resource baseline |
| `cmake --workflow --preset test-qemu-exec` | Boots production init and shell, runs `/sbin/exectest` to verify failed `exec` rollback, dynamic `mmap`/`PROT_NONE` teardown, `FD_CLOEXEC` pipe EOF, preserved PID/descriptors/offset, chained `exec` into `/bin/ps` with updated command name, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-fork` | Boots production init and shell, runs `/sbin/forktest` to verify copy-on-write `fork` across static/dynamic/hidden/demand-zero pages, hardware store-fault COW split and sole-owner promotion, shared VFS seek offsets, `fork` + `pipe` + `dup2` + `FD_CLOEXEC` + `exec` (`/bin/echo`), nested `fork`, read-only COW write fault containment, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-signals` | Boots production init and shell, runs `/sbin/signals` to verify `sigaction`/`sigprocmask`/`sigsuspend`/`sigreturn`, nested handlers, `EINTR` on blocked VFS pipe read and PM `wait`, `SIGSTOP`/`SIGCONT` (`WUNTRACED`/`WCONTINUED`), `SIGCHLD`, PID 1 protection, async `SIGKILL`, `fork`/`exec` inheritance, caught hardware `SIGILL`/`SIGSEGV`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-job-control` | Boots production init and shell, runs `/sbin/jobtest` to verify `setpgid`/`getpgid`/`setsid`/`getsid`, `EACCES` after `exec`, `tcgetpgrp`/`tcsetpgrp` and background `SIGTTOU`, process-group `kill`/`wait`, background `SIGTTIN` and orphaned pgrp `SIGHUP`/`SIGCONT`/`EIO`, real UART `Ctrl-Z`/`Ctrl-C` foreground job signaling, init orphan reaping, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-credentials` | Boots production init and shell, runs `/sbin/credtest` to verify UID/GID/supplementary-group transitions, `umask`, `chmod`/`fchmod`, `chown`/`fchown`, `access` real vs effective IDs, directory traversal/SGID/sticky-bit enforcement, set-UID/set-GID `exec`, cross-process `kill` authorization, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-timers` | Boots production init and shell, runs `/sbin/timertest` to verify `clock_gettime`/`clock_settime`/`clock_getres`, per-process CPU time, relative and absolute `nanosleep`/`clock_nanosleep` with `EINTR` remainder, periodic `setitimer`/`alarm` (`exec` preservation, `fork` clearing), POSIX `timer_*` expiration ordering, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-termios` | Runs `/sbin/termiostest` from the production shell and checks UART termios and timed reads, PTY paired I/O, `/dev/tty`, foreground input signals, session hangup, and exact baseline restoration |
| `cmake --workflow --preset test-qemu-pthread` | Boots production init and shell, runs `/sbin/pthreadtest` to verify 1:1 kernel-scheduled POSIX threads and kernel futexes ([ADR-0205](../adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md): `pthread_create`/`join`/`exit`/`detach`, custom/guarded stacks, per-thread `errno`, `pthread_once`, TLS keys and multi-pass destructors, `NORMAL`/`ERRORCHECK`/`RECURSIVE`/timed and `PTHREAD_PROCESS_SHARED` mutexes, condvars, rwlocks, reusable barriers, spinlocks, cancellation + LIFO cleanup handlers, thread-aware pipe I/O and sleeps, `pthread_sigmask`/`pthread_kill`, `pthread_atfork`, and exact baseline resource restoration) |
| `cmake --workflow --preset test-qemu-sockets` | Boots production init and shell, runs `/sbin/socktest` (pure standard POSIX C) to verify `AF_UNIX` (`socketpair`, `S_IFSOCK`, `SCM_RIGHTS` FD passing across `fork`, `SOCK_DGRAM`), `AF_INET` loopback TCP/UDP (nonblocking `EINPROGRESS`/`SO_ERROR`, `SO_REUSEADDR`, `TCP_NODELAY`, 3 KiB streaming, half-close, `ECONNRESET`, `SIGPIPE`/`MSG_NOSIGNAL`, `fork`+`exec` inheritance, `SO_RCVTIMEO`), `<arpa/inet.h>`/`<netdb.h>`, mixed `poll`/`select`, `EINTR` on `accept`, multithreaded `<pthread.h>` TCP server/client, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-ptrace-coredump` | Boots production init and shell, runs `/sbin/ptracetest` (pure standard POSIX C) to verify `PTRACE_TRACEME`/`ATTACH`/`DETACH`/`CONT`/`KILL`/`PEEKDATA`/`POKEDATA`/`GETREGS`/`SETREGS` across real RISC-V64 `ebreak` and `exec` `SIGTRAP` stops, tracer-exit auto-detach cleanup, cumulative `getrusage`/`times`/`wait4`, `ITIMER_VIRTUAL`/`ITIMER_PROF` (`SIGVTALRM`/`SIGPROF`), real `SIGSEGV` RISC-V64 ELF64 `ET_CORE` (`PT_NOTE` `NT_PRSTATUS` + `PT_LOAD` stack snapshot) and `WCOREDUMP`, `RLIMIT_CORE = 0`, symlink `O_NOFOLLOW` refusal, non-root `rlim_max` and non-dumpable set-UID checks, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-shutdown` | Boots production init and shell, runs `/sbin/shutdowntest` (pure standard POSIX C) across two QEMU runs to verify non-root `EPERM` and invalid `EINVAL` rejection, `sync()`, orderly `RB_POWER_OFF` (`SIGTERM` graceful exit + `SIG_IGN` grace-timer `SIGKILL` escalation + VFS/TTY quiesce + OpenSBI `SBI_RESET_TYPE_SHUTDOWN`), and live `RB_AUTOBOOT | RB_NOSYNC` (`SBI_RESET_TYPE_COLD_REBOOT` cold-resetting QEMU into a verified second boot and clean poweroff) |
| `cmake --workflow --preset test-qemu-sysinfo` | Boots production init and shell, runs `/sbin/sysinfotest` (pure standard POSIX C) to verify live `getloadinfo()`, `sysinfo()`, and soft-float-free `getloadavg()` across a deterministic 2-child CPU load burst (verifying `current_runnable`, `sample_count`, `history[]`, and 1m/5m/15m load averages), coherent system-wide `/bin/ps -e`/`-ef`/`-p 1 -o` listing live bootstrap services and user processes alongside unchanged 0-arg `/bin/ps`, and exact baseline resource restoration |
| `cmake --workflow --preset package-board-image` | Packages a reproducible RISC-V64 physical-board bring-up bundle (`build/riscv64-os-full/board-image/`: `micros.elf`, flat `booti` v0.2 `micros.Image`, `rootfs.img`, `extlinux/extlinux.conf`, `uEnv.txt`, `manifest.json`, `SHA256SUMS`); see [the physical board bring-up guide](physical-board-bringup.md) ([ADR-0263](../adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md)) |
| `cmake --workflow --preset test-qemu-smp` | Boots production init and shell on 4 RISC-V64 harts (`-smp 4`, OpenSBI HSM/sIPI/RFENCE) and runs `/sbin/smptest` (pure standard POSIX C) to verify `sysconf(_SC_NPROCESSORS_*) == 4`, true 4-hart parallel atomic barrier + 4000-handoff ring ping-pong + 200,000 contended `amoadd`, concurrent `fork()`/COW/`mprotect()` remote Sv39 TLB shootdowns, 4-hart in-process 1:1 kernel-scheduled pthreads & kernel-futex synchronization ([ADR-0205](../adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md)), cross-hart `SIGUSR1`/`SIGKILL` quiescing of a hot U-mode spinner, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-smp-sifive-u` | Boots the unmodified `riscv64-smp-test` kernel on QEMU `sifive_u -smp 5 -m 2G` (E51 excluded, 4 U54 Sv39 harts online, 2 GiB RAM windowed to 1 GiB) and verifies `/sbin/smptest` and baseline restoration ([ADR-0263](../adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md)) |
| `cmake --workflow --preset test-qemu-board-image` | Packages `build/riscv64-smp-test/board-image/` (`micros.Image` + `extlinux/extlinux.conf` + `uEnv.txt` + `manifest.json` + `SHA256SUMS`) and boots the flat `booti` v0.2 `micros.Image` binary on QEMU `virt -smp 4 -m 2G`, QEMU `sifive_u -smp 5 -m 2G`, and relocated physical DRAM bases `0x90200000` and `0x100200000` (`> 4 GiB`) via `tools/run_qemu_reloc_boot.py` ([ADR-0263](../adr/0263-physical-board-readiness-capacity-scaling-and-bringup-packaging.md), [ADR-0264](../adr/0264-higher-half-relocatable-sv39-kernel-and-large-vm-pool.md)) |
| `cmake --workflow --preset test-qemu-posix-libc` | Boots production init and shell, runs `/sbin/posixtest` and `/sbin/sysdbtest` (pure standard POSIX C with zero `micros/*.h` includes) to verify public POSIX headers, `errno`, `malloc`/`mmap`, `stdio`, VFS/dir/fcntl/stat, `fork`/`execvp`/`waitpid`, `sigaction(SA_SIGINFO)`, clocks/timers, `<locale.h>`, `<sys/utsname.h>`, `sysconf`/`pathconf`/`gethostname`, `<fnmatch.h>`, `<glob.h>`, `<regex.h>`, `<pwd.h>`, `<grp.h>`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-shell` | Boots production init with the pure standard POSIX C shell (`user/posix_sh/`) as `/bin/sh` and verifies quoting, expansions, pipelines, redirections, control flow, globbing, subshells, scripts/`-c`, `read`, `trap`, background jobs/`wait`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-utils` | Boots production init with `user/posix_sh/` as `/bin/sh` and `user/posix_utils/` as `/bin/putils`, verifies the multi-call POSIX utilities suite across filesystem mutations, text-processing pipelines, `argv[0]` basename dispatch, identity/env/sleep, recursive `rm -rf`, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-ext-utils` | Boots production init and shell with `user/posix_ext_utils/` as `/bin/xutils` and runs `/sbin/xutilstest` (pure standard POSIX C17) to verify `sed`, `awk`, `find`, `xargs`, `diff`, `pax` (`ustar` and `cpio`), symlink `argv[0]` basename dispatch, and exact baseline resource restoration |
| `cmake --workflow --preset test-qemu-posix-base-utils` | Boots production init and shell with `user/posix_base_utils/` as `/bin/butils` to verify the 50 mandatory Base utilities including service-backed `df`/`nice`/`renice`/`mount`/`umount` and exact baseline resource restoration ([ADR-0196](../adr/0196-complete-posix-2024-base-utilities-and-full-conformance.md), [ADR-0197](../adr/0197-statvfs-process-priority-and-complete-posix-2024-conformance.md), [ADR-0241](../adr/0241-dynamic-vfs-mounts-tmpfs-bind-and-mount-security.md)) |
| `cmake --workflow --preset test-qemu-sysroot-pie` | Cross-compiles RV64IMAC PIEs and shared libraries with upstream Clang/LLD via `micros-rv64-cc` + `/lib/ld.so` (`lib/ldso/`, `lib/bsd/`) onto native `ext2` root, verifying `DT_NEEDED`, constructors, pthreads, `dlopen`, BSD helpers, `LC_C_LOCALE`, `SA_RESTART` + `siginterrupt`, `SIGINFO`, atomic `lchmod`, `<libintl.h>`, V8 `sysconf`/`confstr`, and `<netdb.h>` iterators ([ADR-0267](../adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md), [ADR-0268](../adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) |
| `cmake --workflow --preset test-qemu-upstream-pkgs` | Cross-compiles and two-boot tests unmodified upstream `zlib 1.3.1`, `Lua 5.4.7`, and `SQLite 3.49.1` on 4-hart QEMU native `ext2` root ([ADR-0267](../adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md)) |
| `cmake --workflow --preset test-qemu-netbsd-userland` | Cross-compiles and two-boot tests unmodified NetBSD 10 `/lib/libedit.so.0` + interactive `/bin/sh` + 73 coreutils + `/lib/libz.so.1` + `bmake-20260912` (90 `/bin` commands) on 4-hart QEMU native `ext2` root ([ADR-0267](../adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md), [ADR-0268](../adr/0268-phase2-netbsd-libc-evaluation-and-staged-userland-retirement.md)) |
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
