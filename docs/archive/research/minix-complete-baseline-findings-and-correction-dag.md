# Complete MINIX Baseline Findings Register and Correction DAG

## Status

```text
micros audit commit:      da0bd95148f2704d5347c2af4c64085b90132746
micros audit tree:        3b90c7716d69efd68930b3f8ab86a32813bdd6c3
MINIX commit:             4db99f4012570a577414fe2a43697b2f239b699e
audit units:              B01-B14 complete
audited finding records:  80 (55 High, 25 Medium)
pre-node blocking:        79 (54 High, 25 Medium)
post-node staged:         1 (B04-F005 under SOM-24)
correction nodes:         59
correction edges:         155
result:                   consolidated; correction queue defined; baseline not certified
```

This document is the canonical post-audit register created under ADR-0080.
Under [ADR-0147](../../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md):

- The 37 completed correction nodes through `TTY02` (#294) closed the critical
  kernel, memory, IPC, grant, bootstrap, VM, PM, and TTY hot-path findings.
- Production v0.1 (`Node Q`: `init`, `sh`, `echo`, `cat`, `ls`, `ps`) is
  complete (`test-qemu-shell`) and fixed all seven B13 findings (`B13-F001`
  through `B13-F007`) directly.
- All 72 pre-node-Q B01-B12 baseline findings (`TTY03` and `RAM01`-`RAM05` under
  [ADR-0208](../../adr/0208-tty-and-ramfs-hot-path-baseline-closure.md),
  `VFS01`-`VFS05` under [ADR-0209](../../adr/0209-vfs-hot-path-and-endpoint-indexing-closure.md),
  and `LIFE01`-`LIFE02` under [ADR-0210](../../adr/0210-lifecycle-plan-reuse-and-streaming-elf-loader.md))
  plus the post-node staged finding `B04-F005` (`IPC05` / `SOM-24` under
  [ADR-0181](../../adr/0181-receiver-owned-ipc-filters-and-timed-receive.md)) are
  now closed (**80/80 audited runtime findings closed**); only the three
  acceptance-only barriers (`BASE01`, `STACK13`, `RECERT01`) remain
  non-blocking historical backlog items under ADR-0147's single-PR delivery model.

## Current correction progress

The counts in the fixed audit block above describe the original audit, not
the remaining work. This table is the current closure record through LIFE02
(ADR-0210) and validation simplification #248. Each listed runtime outcome
completes its required evidence and independent review before merge.

| Outcome | Accepted implementation/barrier | Finding closure | Contract or evidence |
| --- | --- | --- | --- |
| EV01-EV04 | #177, #179, #184, #189 | B14-F001/F002/F003 foundations; B13 remains a future admission | [Foundation record](../../research/evidence-foundations-recertification.md) |
| COPY01 | #191 | B05-F006 | [Runtime memory](../../architecture/runtime-memory-primitives.md) |
| PLAT01 | #199 | B01-F002 | [Diagnostic histories](../../architecture/diagnostic-history.md) |
| PLAT02 | #201 | B01-F001/F003/F005 | [Terminal failure](../../architecture/terminal-failure.md) |
| PLAT03 | #204 | B01-F004 | [Panic trace](../../architecture/panic-stack-trace.md) |
| MEM01 | #210 | B01-F006, B02-F001 | [Allocation](../../architecture/bootstrap-allocation.md) |
| MEM02 | #212 | B02-F003/F004 | [Kernel mapping](../../architecture/kernel-mapping-topology.md) |
| MEM03 | #219 | B02-F002 | [Selected ownership](../../architecture/selected-frame-ownership.md) |
| MEM04 | #228 | B02-F005 | [Selected address spaces](../../architecture/selected-user-address-space.md) |
| MEM05 | #236 | B02-F006/F007 | [Release and handoff](../../architecture/selected-release-and-wired-handoff.md) |
| OBJ01 | #243 | B03-F001/F003/F004 | [Object/hart acceptance](../../architecture/selected-object-and-hart-validation.md#implementation-acceptance) |
| OBJ02 | #246 | B03-F002/F005 | [Common-return acceptance](../../architecture/common-scheduler-return.md#implementation-acceptance) |
| IPC01 | #251 | B03-F006, B04-F001/F002 | [Selected IPC implementation](../../architecture/selected-ipc-validation.md#current-implementation-and-evidence) |
| IPC02 | #253 | B04-F003 | [Linear dependency implementation](../../architecture/linear-ipc-deadlock.md#current-implementation-and-evidence-owners) |
| IPC03 | #255 | B04-F004 | [Direct reply binding implementation](../../architecture/direct-reply-token-binding.md#current-implementation-and-evidence-owners) |
| IPC04 | #257 | B04-F006 | [Head-only sender implementation](../../architecture/head-only-ipc-sender-queues.md#current-implementation-and-evidence-owners) |
| GRANT01 | #259 | B05-F001/F002 | [Selected grant evidence](../../architecture/selected-grant-validation.md#current-executable-evidence) |
| GRANT02 | #262 | B05-F003/F004 | [Indexed lifetime evidence](../../architecture/grant-free-lists-and-targeted-cancellation.md#current-implementation-and-evidence-owners) |
| GRANT03 | #264 | B05-F005 | [Retained copy spans](../../architecture/grant-copy-spans.md) |
| BOOT01 | #266 | B06-F001 | [Indexed bootstrap transitions](../../architecture/indexed-bootstrap-transitions.md) |
| BOOT02 | #268 | B06-F002/F003 | [Selected bootstrap commands](../../architecture/selected-bootstrap-command-validation.md) |
| BOOT03 | #270 | B06-F004 | [Shared bootstrap transfers](../../architecture/bootstrap-memory-transfers.md) |
| VM01 | #272 | B07-F001 | [Selected VM validation](../../architecture/selected-vm-validation.md#current-implementation-and-evidence-owners) |
| VM02 | #274 | B02-F008/F009, B07-F004 | [Mapping-plan uniqueness](../../architecture/vm-mapping-plan-uniqueness.md) |
| VM03 | #276 | B07-F002 | [Retained load plan](../../architecture/retained-vm-load-plan.md) |
| VM04 | #278 | B07-F003 | [Frame allocation](../../architecture/vm-frame-allocation.md) |
| VM05 | #280 | B07-F005 | [Shared VM transfers](../../architecture/vm-memory-transfers.md) |
| VM06 | [Implementation and evidence owners](../../architecture/vm-snapshot-lifetime.md#current-implementation-and-evidence), following design #281 | B07-F006 | [Bounded snapshot transport](../../architecture/vm-snapshot-lifetime.md) |
| PM01 | #284, following design #283 | B08-F001/F002/F003 | [Selected PM validation and indexes](../../architecture/selected-pm-validation.md) |
| PM02 | [Implementation and evidence](../../architecture/pm-wait-ordering.md#current-implementation-and-evidence), following design #285 | B08-F004 | [Wait and exit-completion order](../../architecture/pm-wait-ordering.md) |
| PM03 | [Implementation and evidence](../../architecture/selected-kernel-pm-control.md#current-implementation-and-evidence), following design #287 | B08-F005 | [Selected kernel PM control](../../architecture/selected-kernel-pm-control.md) |
| PM04 | [Implementation and evidence](../../architecture/pm-memory-transfers.md#current-implementation-and-evidence), following design #289 | B08-F006 | [Shared PM transfers](../../architecture/pm-memory-transfers.md) |
| TTY01 | [Implementation and evidence](../../architecture/selected-tty-input.md#current-implementation-and-evidence), following design #291 | B09-F001/F002/F003 | [Selected TTY validation and raw input](../../architecture/selected-tty-input.md) |
| TTY02 | [Implementation and evidence](../../architecture/tty-output-and-request-lifetimes.md#current-implementation-and-evidence), following design #293 | B09-F004/F005/F006 | [TTY output and request lifetimes](../../architecture/tty-output-and-request-lifetimes.md) |
| TTY03, RAM01-RAM05 | [ADR-0208](../../adr/0208-tty-and-ramfs-hot-path-baseline-closure.md) | B09-F007, B10-F001..F006 | Shared TTY/RAMFS runtime block transfers, O(1) RAMFS hot-path header checks, per-directory child lists, retained allocation origins, MINIX error precedence, and O(e log e) seed duplicate validation (`tty-core`, `tty-service-core`, `ramfs-seed`, `ramfs-core`, `ramfs-model`, `test-qemu-tty`, `test-qemu-ramfs`, `test-qemu-shell`) |
| VFS01-VFS05 | [ADR-0209](../../adr/0209-vfs-hot-path-and-endpoint-indexing-closure.md) | B11-F001..F006 | Diagnostic-only full VFS validation with O(1) runtime header checks, direct endpoint-slot process indexing, MINIX release-time `> 256` vnode ref cleanup, shared runtime block movement and exact spawn-buffer clears, linear O(A)/O(D+M) spawn/fork descriptor preparation, and release-before-publish `chdir`/`fchdir` order (`vfs-core`, `vfs-model`, `vfs-service-core`, `vfs-mfs`, `vfs-net`, `elf-spawn-model`, `test-qemu-vfs`, `test-qemu-shell`, `test-qemu-os-full`) |
| LIFE01-LIFE02 | [ADR-0210](../../adr/0210-lifecycle-plan-reuse-and-streaming-elf-loader.md) | B12-F001, B12-F002 | Retained VFS spawn descriptor-action plan without stage re-decoding, single-pass VM stack build, header-only 232-byte ELF planning, and reusable 4 KiB page-streaming VM ELF loader eliminating VM's 512 KiB duplicate executable buffer (`spawn-abi`, `vm-core`, `vfs-core`, `elf-spawn-model`, `test-qemu-elf-spawn`, `test-qemu-exec`, `test-qemu-fork`, `test-qemu-shell`, `test-qemu-os-full`) |
| NODE00-NODE03 | [ADR-0147](../../adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) / v0.1 `Node Q` | B13-F001..F007 | Production `init`, `sh`, `echo`, `cat`, `ls`, `ps` fixing all 7 B13 findings (`micros_bounded_sort`, stage-once `write_all`, streaming `echo`, adjacent-dup `ls`, binary parent lookup `ps`, non-quadratic PM snapshot; `bounded-sort`, `init-shell-user`, `shell-resource`, `test-qemu-shell`) |
| IPC05 (`SOM-24`) | [ADR-0181](../../adr/0181-receiver-owned-ipc-filters-and-timed-receive.md) | B04-F005 | Receiver-owned blacklist/whitelist `IPC_FILTER` (syscall 23) and per-endpoint receive alarms (`micros_runtime_receive_timed`; `ipc-filter`, `user-runtime`, `endpoint-profile`, `ipc-async`, `ipc-model`, `test-qemu-ipc-filter`) |

Of the original 80 audited finding records (79 pre-node + 1 post-node `B04-F005`),
these outcomes close **all 80/80 runtime findings**: three evidence-foundation
records (`B14`), sixty-nine B01-B12 runtime records, all seven B13 records
(closed in production v0.1 `Node Q`), and `B04-F005` (`IPC05` / `SOM-24`,
closed in [ADR-0181](../../adr/0181-receiver-owned-ipc-filters-and-timed-receive.md)).
Zero open runtime findings remain.

All nine B02 findings, all B04 findings (including `B04-F005`/`SOM-24` closed
by [ADR-0181](../../adr/0181-receiver-owned-ipc-filters-and-timed-receive.md)),
six B05, four B06, six B07, six B08, all seven B09, all six B10, all six B11,
both B12, and all seven B13 runtime findings are closed. VM06 removes the permanent kernel transport duplicate
without changing the VM wire, memory policy or handoff authority. PM01
removes repeated ordinary PM audits and linear caller lookup, and rotates
both independent reservation allocators without changing wait policy. PM02
restores first-slot wait scans and the direct original-parent exit offer
before init, including shared-parent priority and independent reply
restoration. PM03 removes repeated whole-system operation-13 admission while
retaining selected slot resources, the complete child certificate and
publication/teardown order. PM04 delegates PM request, state, context and
plan movement to the shared word primitives while retaining complete zeroing,
snapshot input shapes and output plans. TTY01 restores the raw receive ring
and per-claim acknowledgment boundary, with selected terminal and kernel IRQ
checks and retained complete diagnostics. TTY02 restores shared physical
output, retained write grants/cancellation, full canonical admission and
opaque request identity, including the dependent VFS lifetime. TTY03 and
RAM01-RAM05 (ADR-0208) close the remaining TTY byte-serial transfers and all
six B10 RAMFS hot-path findings. VFS01-VFS05 (ADR-0209) close all six B11
VFS hot-path findings. LIFE01-LIFE02 (ADR-0210) close both B12 lifecycle
findings by retaining VFS's validated descriptor-action plan across spawn
stages, removing duplicate VM stack-plan re-decoding, validating ELF images
from their 232-byte header prefix alone, and streaming exact non-BSS segment
pages through a single reusable 4 KiB VM buffer (freeing ~508 KiB / 127
resident pages in VM). All B01-B12 baseline runtime corrections are now
complete.

Validation simplification #248 follows separate design #247 / ADR-0123.
It changes no runtime finding, node or edge. Current contracts replace the
retired EV01 catalog/provider/journal machinery and metadata-only naming
prerequisites. Actual Red, independent expectations, complete current
native/target/integration/stack evidence and review remain mandatory;
one final planner execution may also supply affected-unit evidence.

The node register and diagrams below retain the original 59 nodes and
155 edges. Historical source-retirement details in completed-node rows
describe their original acceptance, not ceremonies to repeat today.
Detailed prerequisite/restart investigations remain in their linked
subsystem contracts, research records and original PRs; the former repeated
status narrative is preserved in Git history.

Hosted CI remains separately unaccepted and adds no runtime-DAG edge.
Optional platform work and later POSIX milestones are in
[the roadmap](../../roadmap.md), not silently included in these audit counts.

## Consolidation invariants

- All 80 B01-B14 finding records appear exactly once in the register and
  exactly one finding-owning node.
- B04-F005 is an accepted staged substitution under SOM-24. It remains mapped
  to its post-node replacement point and does not block `BASE01` or
  `RECERT01`.
- Barrier, post-node prerequisite, and prerequisite feature nodes own no
  finding.
- Every prerequisite edge points from an earlier requirement to a later
  consumer; the 59-node, 155-edge graph is acyclic.
- `EV01` through `EV04` close the evidence-authority gate before production
  correction work. `EV03` closes current B01-B12 stack proof and installs the
  future B13 admission rule.
  Accepted [ADR-0087](../../adr/0087-phase-bounded-vm-load-temporaries.md)
  admits only the demonstrated VM preparation temporary-lifetime repair
  inside EV03 after its separate design merge. It changes no finding
  ownership, node/edge, validation cadence or runtime algorithm; ordinary
  VM01-VM06 work remains behind EV04 and its existing prerequisites.
- `BASE01` requires every pre-node B01-B12 blocking correction branch to be
  merged and affected units re-certified before node-Q implementation.
- `NODE00` through `NODE03` partition core, client/command, snapshot/sort, and
  complete integration outcomes without future-consumer evidence.
- `STACK13` closes B13-E007 only after node-Q production exists.
- `RECERT01` requires the 79 pre-node blocking findings and complete B01-B14
  current-scope evidence to be closed before Step 16 resumes.
- `EXT01` and `IPC05` remain at the SOM-24 manifest-defined post-node
  replacement point.
- Accepted ADRs remain authoritative until the owning correction design
  explicitly supersedes them.

## Consolidated findings register

Titles, severity and pre/post-node disposition describe the fixed audit.
[Current correction progress](#current-correction-progress) records closure;
a historical `Pre-node blocking` label does not reopen a merged correction.

| Finding | Severity | Disposition | Title | Correction node | Source audit |
| --- | --- | --- | --- | --- | --- |
| `B01-F001` | High | Pre-node blocking | UART polling is unbounded | `PLAT02` | [B01](minix-complete-baseline-b01-platform.md) |
| `B01-F002` | High | Pre-node blocking | The MINIX diagnostic buffers are absent | `PLAT01` | [B01](minix-complete-baseline-b01-platform.md) |
| `B01-F003` | High | Pre-node blocking | Panic has no recursive-entry guard | `PLAT02` | [B01](minix-complete-baseline-b01-platform.md) |
| `B01-F004` | Medium | Pre-node blocking | Panic omits the reference stack trace | `PLAT03` | [B01](minix-complete-baseline-b01-platform.md) |
| `B01-F005` | High | Pre-node blocking | Corrupt console metadata hard-spins before panic output | `PLAT02` | [B01](minix-complete-baseline-b01-platform.md) |
| `B01-F006` | High | Pre-node blocking | Successful bootstrap validation rescans every frame | `MEM01` | [B01](minix-complete-baseline-b01-platform.md) |
| `B02-F001` | High | Pre-node blocking | Bootstrap allocation restarts a per-frame scan | `MEM01` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F002` | High | Pre-node blocking | Complete ownership validation is on ordinary valid paths | `MEM03` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F003` | High | Pre-node blocking | Kernel bootstrap omits the reference large-page map | `MEM02` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F004` | High | Pre-node blocking | Kernel mapping and validation linearly search table frames | `MEM02` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F005` | High | Pre-node blocking | Lookup, translation, and root activation run complete validation | `MEM04` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F006` | High | Pre-node blocking | Page release and process destruction scan full capacity | `MEM05` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F007` | High | Pre-node blocking | Wired handoff repeats the full owner scan per process | `MEM05` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F008` | High | Pre-node blocking | VM mapping transactions validate every process root | `VM02` | [B02](minix-complete-baseline-b02-memory.md) |
| `B02-F009` | Medium | Pre-node blocking | VM frame plans use pairwise duplicate searches | `VM02` | [B02](minix-complete-baseline-b02-memory.md) |
| `B03-F001` | High | Pre-node blocking | Complete registry validation precedes ordinary scheduler operations | `OBJ01` | [B03](minix-complete-baseline-b03-objects-scheduler.md) |
| `B03-F002` | High | Pre-node blocking | Common return rebuilds complete queue state | `OBJ02` | [B03](minix-complete-baseline-b03-objects-scheduler.md) |
| `B03-F003` | Medium | Pre-node blocking | Stack-disjointness validation is pairwise | `OBJ01` | [B03](minix-complete-baseline-b03-objects-scheduler.md) |
| `B03-F004` | High | Pre-node blocking | Hot current-hart/thread ownership scans every hart | `OBJ01` | [B03](minix-complete-baseline-b03-objects-scheduler.md) |
| `B03-F005` | High | Pre-node blocking | Common return repeats complete memory/context validation | `OBJ02` | [B03](minix-complete-baseline-b03-objects-scheduler.md) |
| `B03-F006` | High | Pre-node blocking | Deferred IPC completion repeats global validation | `IPC01` | [B03](minix-complete-baseline-b03-objects-scheduler.md) |
| `B04-F001` | High | Pre-node blocking | Complete endpoint/object validation is on every IPC path | `IPC01` | [B04](minix-complete-baseline-b04-endpoint-ipc.md) |
| `B04-F002` | High | Pre-node blocking | Resolution and authorization repeatedly revalidate immutable state | `IPC01` | [B04](minix-complete-baseline-b04-endpoint-ipc.md) |
| `B04-F003` | High | Pre-node blocking | Deadlock projection is quadratic in thread capacity | `IPC02` | [B04](minix-complete-baseline-b04-endpoint-ipc.md) |
| `B04-F004` | High | Pre-node blocking | Reply tokens have no direct binding index | `IPC03` | [B04](minix-complete-baseline-b04-endpoint-ipc.md) |
| `B04-F005` | High | Staged substitution (SOM-24) | Receiver-owned MINIX IPC filters are absent | `IPC05` | [B04](minix-complete-baseline-b04-endpoint-ipc.md) |
| `B04-F006` | Medium | Pre-node blocking | Sender tail indexing is a pre-baseline optimization | `IPC04` | [B04](minix-complete-baseline-b04-endpoint-ipc.md) |
| `B05-F001` | High | Pre-node blocking | Complete grant relation validation precedes ordinary operations | `GRANT01` | [B05](minix-complete-baseline-b05-grants-user-execution.md) |
| `B05-F002` | High | Pre-node blocking | Grant syscalls validate the complete runtime twice | `GRANT01` | [B05](minix-complete-baseline-b05-grants-user-execution.md) |
| `B05-F003` | Medium | Pre-node blocking | Grant allocation replaces the MINIX free list with a full scan | `GRANT02` | [B05](minix-complete-baseline-b05-grants-user-execution.md) |
| `B05-F004` | Medium | Pre-node blocking | Endpoint grant cancellation visits every grant slot | `GRANT02` | [B05](minix-complete-baseline-b05-grants-user-execution.md) |
| `B05-F005` | High | Pre-node blocking | Checked copy commits one byte at a time | `GRANT03` | [B05](minix-complete-baseline-b05-grants-user-execution.md) |
| `B05-F006` | High | Pre-node blocking | Runtime copy and fill are volatile byte loops | `COPY01` | [B05](minix-complete-baseline-b05-grants-user-execution.md) |
| `B06-F001` | Medium | Pre-node blocking | Runtime service lookup and transitions are capacity-linear | `BOOT01` | [B06](minix-complete-baseline-b06-static-bootstrap.md) |
| `B06-F002` | High | Pre-node blocking | Every bootstrap control command runs whole-system validation | `BOOT02` | [B06](minix-complete-baseline-b06-static-bootstrap.md) |
| `B06-F003` | High | Pre-node blocking | Successful commands repeat complete validation before and after commit | `BOOT02` | [B06](minix-complete-baseline-b06-static-bootstrap.md) |
| `B06-F004` | Medium | Pre-node blocking | Bootstrap copy and clear operations are byte loops | `BOOT03` | [B06](minix-complete-baseline-b06-static-bootstrap.md) |
| `B07-F001` | High | Pre-node blocking | Complete kernel and service VM validation precedes ordinary transitions | `VM01` | [B07](minix-complete-baseline-b07-vm.md) |
| `B07-F002` | High | Pre-node blocking | One application load multiplies complete validation per page | `VM03` | [B07](minix-complete-baseline-b07-vm.md) |
| `B07-F003` | High | Pre-node blocking | Frame allocation does not reproduce the MINIX bitmap/cache allocator | `VM04` | [B07](minix-complete-baseline-b07-vm.md) |
| `B07-F004` | High | Pre-node blocking | VM mapping uniqueness is established by pairwise searches | `VM02` | [B07](minix-complete-baseline-b07-vm.md) |
| `B07-F005` | High | Pre-node blocking | VM image/state movement lacks the MINIX word/block copy family | `VM05` | [B07](minix-complete-baseline-b07-vm.md) |
| `B07-F006` | Medium | Pre-node blocking | The kernel permanently reserves a duplicate complete VM snapshot | `VM06` | [B07](minix-complete-baseline-b07-vm.md) |
| `B08-F001` | High | Pre-node blocking | Complete quadratic PM-table validation precedes ordinary operations | `PM01` | [B08](minix-complete-baseline-b08-pm-spawn.md) |
| `B08-F002` | High | Pre-node blocking | One coordinator operation reruns complete PM validation many times | `PM01` | [B08](minix-complete-baseline-b08-pm-spawn.md) |
| `B08-F003` | Medium | Pre-node blocking | PM lacks the MINIX caller index and rotating free-slot cursor | `PM01` | [B08](minix-complete-baseline-b08-pm-spawn.md) |
| `B08-F004` | Medium | Pre-node blocking | Wait selection and cross-parent reply order differ from MINIX | `PM02` | [B08](minix-complete-baseline-b08-pm-spawn.md) |
| `B08-F005` | High | Pre-node blocking | Every operation-13 command validates whole-system PM state | `PM03` | [B08](minix-complete-baseline-b08-pm-spawn.md) |
| `B08-F006` | Medium | Pre-node blocking | PM request and state movement uses byte-at-a-time loops | `PM04` | [B08](minix-complete-baseline-b08-pm-spawn.md) |
| `B09-F001` | High | Pre-node blocking | Complete terminal validation is multiplied per byte and request | `TTY01` | [B09](minix-complete-baseline-b09-tty.md) |
| `B09-F002` | High | Pre-node blocking | Every IRQ dispatch and completion validates whole-system TTY state | `TTY01` | [B09](minix-complete-baseline-b09-tty.md) |
| `B09-F003` | High | Pre-node blocking | The raw receive ring is absent and the PLIC claim spans higher-level work | `TTY01` | [B09](minix-complete-baseline-b09-tty.md) |
| `B09-F004` | High | Pre-node blocking | Output storage changes FIFO order, backpressure, and cancellation | `TTY02` | [B09](minix-complete-baseline-b09-tty.md) |
| `B09-F005` | Medium | Pre-node blocking | Canonical admission reserves a newline slot that MINIX does not | `TTY02` | [B09](minix-complete-baseline-b09-tty.md) |
| `B09-F006` | Medium | Pre-node blocking | Accepted request IDs are globally ordered instead of opaque | `TTY02` | [B09](minix-complete-baseline-b09-tty.md) |
| `B09-F007` | Medium | Pre-node blocking | TTY state movement is byte-serial and accepted writes self-copy | `TTY03` | [B09](minix-complete-baseline-b09-tty.md) |
| `B10-F001` | High | Pre-node blocking | Complete filesystem validation surrounds every ordinary request | `RAM01` | [B10](minix-complete-baseline-b10-ramfs.md) |
| `B10-F002` | High | Pre-node blocking | Namespace operations use global scans and a full ancestry prewalk | `RAM02` | [B10](minix-complete-baseline-b10-ramfs.md) |
| `B10-F003` | High | Pre-node blocking | Node and block allocation restart from zero instead of retained search origins | `RAM02` | [B10](minix-complete-baseline-b10-ramfs.md) |
| `B10-F004` | Medium | Pre-node blocking | File and scratch movement is byte-at-a-time and capacity-wide | `RAM04` | [B10](minix-complete-baseline-b10-ramfs.md) |
| `B10-F005` | Medium | Pre-node blocking | Path/name and component failure precedence differs from MINIX | `RAM03` | [B10](minix-complete-baseline-b10-ramfs.md) |
| `B10-F006` | Medium | Pre-node blocking | Seed acceptance and initialization use quadratic and byte-serial algorithms | `RAM05` | [B10](minix-complete-baseline-b10-ramfs.md) |
| `B11-F001` | High | Pre-node blocking | Complete VFS validation surrounds every ordinary transition | `VFS01` | [B11](minix-complete-baseline-b11-vfs.md) |
| `B11-F002` | High | Pre-node blocking | VFS scans process records instead of using endpoint-slot identity | `VFS01` | [B11](minix-complete-baseline-b11-vfs.md) |
| `B11-F003` | Medium | Pre-node blocking | Backend vnode references are cleaned at a different threshold and phase | `VFS02` | [B11](minix-complete-baseline-b11-vfs.md) |
| `B11-F004` | Medium | Pre-node blocking | VFS state and large retained buffers use byte-at-a-time movement | `VFS03` | [B11](minix-complete-baseline-b11-vfs.md) |
| `B11-F005` | Medium | Pre-node blocking | Public spawn descriptor preparation rescans prior actions | `VFS04` | [B11](minix-complete-baseline-b11-vfs.md) |
| `B11-F006` | Medium | Pre-node blocking | Chdir publishes the new cwd before releasing the old reference | `VFS05` | [B11](minix-complete-baseline-b11-vfs.md) |
| `B12-F001` | High | Pre-node blocking | Cross-owner lifecycle stages multiply complete validators | `LIFE01` | [B12](minix-complete-baseline-b12-elf-lifecycle.md) |
| `B12-F002` | High | Pre-node blocking | VFS and VM retain complete duplicate executable snapshots | `LIFE02` | [B12](minix-complete-baseline-b12-elf-lifecycle.md) |
| `B13-F001` | Medium | Pre-node blocking | Archived echo retains the complete logical output | `NODE01` | [B13](minix-complete-baseline-b13-node-q.md) |
| `B13-F002` | Medium | Pre-node blocking | Archived ls performs quadratic duplicate checks during collection | `NODE02` | [B13](minix-complete-baseline-b13-node-q.md) |
| `B13-F003` | High | Pre-node blocking | Archived ls uses whole-range insertion sort and moves full names | `NODE02` | [B13](minix-complete-baseline-b13-node-q.md) |
| `B13-F004` | High | Pre-node blocking | Archived PM snapshot uses selection sort | `NODE02` | [B13](minix-complete-baseline-b13-node-q.md) |
| `B13-F005` | Medium | Pre-node blocking | Archived ps validates each parent with a prefix scan | `NODE02` | [B13](minix-complete-baseline-b13-node-q.md) |
| `B13-F006` | High | Pre-node blocking | Archived snapshot publication inherits quadratic PM validation | `NODE02` | [B13](minix-complete-baseline-b13-node-q.md) |
| `B13-F007` | High | Pre-node blocking | Archived cat corrupts aliased partial-write retries | `NODE01` | [B13](minix-complete-baseline-b13-node-q.md) |
| `B14-F001` | High | Corrected by EV01 | Historical source-identity oracles are not MINIX baseline oracles | `EV01` | [B14](minix-complete-baseline-b14-evidence.md) |
| `B14-F002` | High | Corrected by EV02 tooling | The executable suite does not prove audited operation or complexity bounds | `EV02` | [B14](minix-complete-baseline-b14-evidence.md) |
| `B14-F003` | High | Pre-node blocking | Resident-page checks do not prove runtime stack bounds | `EV03` | [B14](minix-complete-baseline-b14-evidence.md) |

## Correction-node register

Each pre-node finding-owning row identifies one design/implementation outcome.
Completed outcomes are listed above; remaining rows still require their own pair.
`EV04`, `BASE01`, `STACK13`, and `RECERT01` are acceptance-only barriers.
`NODE00` and `NODE03` are prerequisite/integration outcomes that own no
archived-candidate finding. `EXT01` and `IPC05` execute only at the existing
SOM-24 replacement point after `RECERT01`; they are not part of the pre-node
blocking queue.

| Node | Type | Findings | Prerequisites | Smallest correction boundary | Required acceptance evidence |
| --- | --- | --- | --- | --- | --- |
| `EV01` | Evidence foundation | `B14-F001` | - | Define and implement [ADR-0082](../../adr/0082-evidence-authority-transition.md), preserving ownership/recipe invariants while replacing only invalidated historical body identities. | Complete current authority inventory, typed fail-closed transition state, independent synthetic positive/negative evidence, and B14 recertification. |
| `EV02` | Evidence foundation | `B14-F002` | `EV01` | Define and implement [ADR-0083](../../adr/0083-test-only-operation-count-evidence.md) and the [operation-count evidence contract](../../architecture/operation-count-evidence.md): typed test-only primitive counters, complete composition, and finite observational transport projection. | Deterministic boundary/adversarial cases; failure-atomic captures and composition; retained transport identities; counters absent from production images. |
| `EV03` | Evidence foundation | `B14-F003` | - | Implementation #184 is merged after designs #180/#181/#182/#183. The [stack-bound contract](../../architecture/stack-bound-evidence.md) covers all ten current B01-B12 scopes and future B13 admission; ADR-0087's exact preparation-lifetime repair preserves the original 4 KiB limit. | Static and target stack-budget reports for all current 4 KiB/16 KiB paths; explicit blocked B13 report until production code exists. |
| `EV04` | Evidence barrier | - | `EV02`, `EV03` | Acceptance-only barrier: no runtime correction node starts until EV01-EV03 are merged and [re-certified](../../research/evidence-foundations-recertification.md); the exact ADR-0087 storage exception belongs solely to EV03. | Current-candidate evidence tooling and clean independent review. |
| `COPY01` | Runtime correction | `B05-F006` | `EV04` | Implementation #191 follows [Accepted ADR-0090](../../adr/0090-minix-word-based-runtime-memory.md) and the [runtime memory contract](../../architecture/runtime-memory-primitives.md): the generic MINIX word family is implemented, freestanding semantics are preserved, and only the exact invalidated transport assertion is retired. | Aligned, unaligned, short, page, overlap-policy and exact work-count cases; current full author gate and independent review complete. |
| `PLAT01` | Runtime correction | `B01-F002` | `EV04` | Implementation #199 follows Accepted ADR-0093/0094: both exact history roles, TTY transfer/notification and panic replay preserve separate physical ownership. | Actual primitive/native/target Red-Green, granular twenty-key retirement, thirteen-unit recertification, complete fresh author/stack evidence and independent review complete. |
| `PLAT02` | Runtime correction | `B01-F001`, `B01-F003`, `B01-F005` | `PLAT01` | Implementation #201 under Accepted ADR-0095 bounds actual early/panic polls, claims first entry/reset independently and repairs only terminal console fields. | Actual twelve-case baseline/current evidence, complete fresh author/stack gate, journal-free prior authority and independent review complete. |
| `PLAT03` | Runtime correction | `B01-F004` | `PLAT02` | Implementation #204 follows Accepted ADR-0096/0097 and the [trace contract](../../architecture/panic-stack-trace.md). | Actual eighteen-case Red/Green, complete version-four fault/stack evidence, all 50 fresh author commands, journal-free prior authority and independent review complete. |
| `MEM01` | Runtime correction | `B01-F006`, `B02-F001` | `EV04` | Implementation #210 follows design #209 and the [Accepted allocation contract](../../architecture/bootstrap-allocation.md): canonical geometry, lower-bound search progress and whole-interval/word validity. | Actual three-oracle Red/Green, exact rollback/mutation guards, six-key retirement, full current acceptance and independent review complete. |
| `MEM02` | Runtime correction | `B02-F003`, `B02-F004` | `MEM01` | Implementation #212 follows design #211 and the Accepted [kernel-map contract](../../architecture/kernel-mapping-topology.md): largest legal leaves and direct checked table/owner identities. | Actual native/target Red-Green, retained MMU guards, exact three-key retirement, full current recertification and independent review complete. |
| `MEM03` | Runtime correction | `B02-F002` | `MEM01` | Accepted [selected ownership contract](../../architecture/selected-frame-ownership.md): metadata and selected/whole-active operation preflight, with explicit complete audit boundaries. Designs #215/#216 and validation prerequisite #218 are merged; the fresh restart retains the fixed runtime and adds checked-view/full-only evidence integration. | Actual active/inactive/bitmap/object work, failure-atomic selected transitions, complete diagnostics and the exact 40-key authority transition; no borrowed interrupted acceptance. |
| `MEM04` | Runtime correction | `B02-F005` | `MEM02`, `MEM03` | Use fixed-level lookup/translation/allocation-prefix walks and selected root/context/owner preparation instead of complete state validation. | Exact PTE-level, owner, activation, fault-path and allocation-compensation evidence. |
| `MEM05` | Runtime correction | `B02-F006`, `B02-F007` | `MEM04` | Implementation #236 follows the Accepted [selected release/handoff contract](../../architecture/selected-release-and-wired-handoff.md), with coherent owner indexing, selected-word sets and protected release/handoff plans. | Actual native/target Red-Green, exact 82-key transition, thirteen-unit recertification, full current acceptance and independent review complete. |
| `OBJ01` | Runtime correction | `B03-F001`, `B03-F003`, `B03-F004` | `MEM04` | Independently reviewed implementation #243 is merged; [acceptance and exact publication](../../architecture/selected-object-and-hart-validation.md#implementation-acceptance) follow Accepted ADR-0119/0120. | Actual object/hart/stack work, consumed-state failure atomicity, complete diagnostics, ninety-five-key transition, all affected units and complete current acceptance passed; journal-free authority reaches 280 retirements. |
| `OBJ02` | Runtime correction | `B03-F002`, `B03-F005` | `OBJ01`, `MEM04` | Independently reviewed implementation #246 follows the [common-return contract](../../architecture/common-scheduler-return.md) and [fixed-source study](minix-common-scheduler-return.md); bounded queue/link deltas and protected same-thread context reuse. | Queue-shift, zero-quantum, plan-compare, commit-store and actual target validation traces; complete current acceptance and independent review passed. |
| `IPC01` | Runtime correction | `B03-F006`, `B04-F001`, `B04-F002` | `OBJ01`, `OBJ02`, `MEM04` | Independently reviewed implementation #251 follows the [selected IPC contract](../../architecture/selected-ipc-validation.md). | Actual native and same-guest zero-audit/translation evidence, complete diagnostics, full current acceptance and independent review passed. |
| `IPC02` | Runtime correction | `B04-F003` | `IPC01` | Independently reviewed implementation #253 follows the [linear projection contract](../../architecture/linear-ipc-deadlock.md). | Actual linear hop/index/bitmap work, complete portable/PM index lifetime, explicit cold repair, current layout/stack and full acceptance passed. |
| `IPC03` | Runtime correction | `B04-F004` | `IPC01` | Independently reviewed implementation #255 follows the [direct reply binding contract](../../architecture/direct-reply-token-binding.md). | Zero token-table visits, exact phase/receiver lifetime, actual return/close authority, independent models, current layout/stack and full acceptance passed. |
| `IPC04` | Runtime correction | `B04-F006` | `IPC01` | Independently reviewed implementation #257 follows the [head-only sender contract](../../architecture/head-only-ipc-sender-queues.md). | Exact linear append, selected/null-terminated splice, full-capacity close, independent models, current target/stack and full acceptance passed. |
| `GRANT01` | Runtime correction | `B05-F001`, `B05-F002` | `IPC01` | [Accepted selected-grant contract](../../architecture/selected-grant-validation.md): local readiness, selected record/participants and denial-only committed-device inspection; implementation #259 is merged. | Actual grant/endpoint/TTY audit and lookup work, preserved syscall/authority/failure semantics and complete current acceptance. |
| `GRANT02` | Runtime correction | `B05-F003`, `B05-F004` | `GRANT01`, `IPC03` | Independently reviewed implementation #262 follows the [free-list/cancellation contract](../../architecture/grant-free-lists-and-targeted-cancellation.md) and [quiescent resource-witness correction](../../adr/0130-quiescent-grant-resource-equivalence.md). | Exact LIFO/index/model and sparse close work, malformed inventory controls, actual composed resources and complete current acceptance passed. |
| `GRANT03` | Runtime correction | `B05-F005` | `GRANT01`, `COPY01`, `MEM04` | Independently reviewed implementation #264 follows the [retained-span contract](../../architecture/grant-copy-spans.md), reusing the unchanged COPY01 provider after complete physical preflight. | Independent exact span/work and byte evidence, actual same-guest kernel artifact proof, preserved composition and complete current acceptance passed. |
| `BOOT01` | Runtime correction | `B06-F001` | `EV04` | Independently reviewed implementation #266 follows the [indexed-transition contract](../../architecture/indexed-bootstrap-transitions.md), with distinct indices and selected plans; command audit cadence and copy primitives remain separately owned. | Independent lookup/transition and actual deadline evidence, original model, composed workflows and complete current acceptance passed. |
| `BOOT02` | Runtime correction | `B06-F002`, `B06-F003` | `BOOT01`, `MEM04`, `OBJ01`, `OBJ02`, `IPC01`, `GRANT01` | Independently reviewed implementation #268 follows the [selected-command contract](../../architecture/selected-bootstrap-command-validation.md), preserving complete diagnostics and required lifecycle barriers. | Native selected/corrupt relations, actual same-guest zero-audit command evidence, rollback/roles/deadlines and complete current acceptance passed. |
| `BOOT03` | Runtime correction | `B06-F004` | `COPY01` | Independently reviewed implementation #270 follows the [shared-transfer contract](../../architecture/bootstrap-memory-transfers.md), preserving caller extents and lifecycle behavior. | Actual byte/unit and linked helper/provider evidence, original models and complete current acceptance passed. |
| `VM01` | Runtime correction | `B07-F001` | `BOOT02`, `MEM04`, `GRANT01` | Independently reviewed implementation #272 follows the [selected-validation contract](../../architecture/selected-vm-validation.md), retaining complete diagnostics and consumed service/kernel/PM/memory authority. | Actual native and same-guest zero ordinary audits, pre-backend/failure/corruption evidence and all inherited target/composed/stack gates passed. |
| `VM02` | Runtime correction | `B02-F008`, `B02-F009`, `B07-F004` | `VM01`, `MEM04` | Independently reviewed implementation #274 follows the [mapping-plan contract](../../architecture/vm-mapping-plan-uniqueness.md): selected root/owner indexes, bounded ordered uniqueness and direct load-record selection. | Actual root/frame/identity work, exact errors/owners, adversarial plans and complete target/stack acceptance passed. |
| `VM03` | Runtime correction | `B07-F002` | `VM01`, `VM02` | Independently reviewed implementation #276 follows the [retained-plan contract](../../architecture/retained-vm-load-plan.md), preserving exact selected and destructive boundaries. | Native equivalent-page/prefix work, actual same-guest planner/decoder counts and complete model/target/stack acceptance passed. |
| `VM04` | Runtime correction | `B07-F003` | `MEM01`, `VM03` | Independently reviewed implementation #278 follows the [allocation contract](../../architecture/vm-frame-allocation.md): current bitmap, LIFO cache, descending search, retained origin and failure-atomic reservation. | Native allocator/reference, original mixed model, same-guest cache/search/resource and full target/stack acceptance passed. |
| `VM05` | Runtime correction | `B07-F005` | `COPY01`, `GRANT03`, `BOOT03`, `VM03` | Independently reviewed implementation #280 follows the [shared-transfer contract](../../architecture/vm-memory-transfers.md), delegating fifteen helpers while preserving all original caller boundaries. | Actual native byte/unit Red-Green, all 108 VM cases, original model/guest/resource evidence, linked helper/provider proof and full stack acceptance passed. |
| `VM06` | Runtime correction | `B07-F006` | `BOOT02`, `VM03`, `VM05` | [Bounded transport implementation](../../architecture/vm-snapshot-lifetime.md#current-implementation-and-evidence) follows merged design #281: one automatic page buffer, complete readback/ready authority and no full permanent kernel copy. | Existing native/target owners cover canonical bytes, scratch composition, sink failures, identity/phase rejection and original lifecycle cases; the complete author and independent-review gates own final acceptance. |
| `PM01` | Runtime correction | `B08-F001`, `B08-F002`, `B08-F003` | `BOOT02`, `OBJ01`, `IPC01`, `GRANT01`, `VM01` | [Selected PM implementation](../../architecture/selected-pm-validation.md#current-implementation-and-evidence) follows design #283: local admission, maintained endpoint/singleton indexes and independent cyclic PM/kernel reservation. | Actual native work, independent seeded models, original-guest linked/allocation proof and failure/resource controls; complete author and independent-review gates own final acceptance. |
| `PM02` | Runtime correction | `B08-F004` | `PM01` | [Ordering implementation](../../architecture/pm-wait-ordering.md#current-implementation-and-evidence) follows design #285: first-slot scans and direct original-parent exit offer before init, with retained post-cleanup authority. | Actual native selection/work Red, distinct/shared-parent and reply-failure controls, complete independent models and original target lifecycle evidence; complete author and independent-review gates own final acceptance. |
| `PM03` | Runtime correction | `B08-F005` | `PM01`, `MEM04`, `OBJ01`, `IPC01`, `GRANT01`, `BOOT02`, `VM01`, `GRANT02`, `VM02` | [Selected command implementation](../../architecture/selected-kernel-pm-control.md#current-implementation-and-evidence) follows design #287: exact slot/command admission, complete selected child certificate and unchanged publication/teardown. | Actual 51-case native and same-guest linked Red/Green, complete failure/resource/model evidence; current full author and independent-review gates own final acceptance. |
| `PM04` | Runtime correction | `B08-F006` | `COPY01`, `BOOT03`, `VM05`, `PM01` | [Shared transfer implementation](../../architecture/pm-memory-transfers.md#current-implementation-and-evidence) follows design #289: eight helpers and guarded snapshot copy retain complete clears, input shapes and publication. | Actual 84-case native and same-guest artifact Red/Green, short/page/table/context work, lifecycle zeroing, original models and full current author/review gates. |
| `TTY01` | Runtime correction | `B09-F001`, `B09-F002`, `B09-F003` | `PLAT02`, `MEM04`, `OBJ01`, `IPC01`, `BOOT02`, `VM01` | [Selected-input implementation](../../architecture/selected-tty-input.md#current-implementation-and-evidence) follows design #291: one static raw ring, acknowledgment before foreground work and selected terminal/IRQ checks, preserving TTY02/TTY03. | Actual native Red and 31-case Green, same-guest audit/order evidence, raw-ring/watermark/error/phase controls, original model and current full author/review gates. |
| `TTY02` | Runtime correction | `B09-F004`, `B09-F005`, `B09-F006` | `TTY01`, `GRANT03` | [Output/lifetime implementation](../../architecture/tty-output-and-request-lifetimes.md#current-implementation-and-evidence) follows design #293: shared FIFO, retained grants, full input admission and opaque IDs, with exact VFS lifetime and private test-drain corrections. | Actual FIFO/overlap/ID/batching Red, 61-case native work/semantics, retained models and same-guest linked start/IRQ evidence; complete author/stack/review gates own acceptance. |
| `TTY03` | Runtime correction | `B09-F007` | `COPY01`, `BOOT03`, `VM05`, `PM04`, `TTY02` | Replace remaining byte-serial TTY movement with the shared span/block family; TTY02 already removes the obsolete source-write self-copy. | Transfer counts, alias cases, partial completions, and target UART contents. |
| `RAM01` | Runtime correction | `B10-F001` | `GRANT01`, `BOOT02` | Keep complete filesystem validation diagnostic-only and use request-specific node/reference/block plans. | Vram/Vram* counts and failure-atomic request transitions. |
| `RAM02` | Runtime correction | `B10-F002`, `B10-F003` | `RAM01` | Use selected-directory entries, incremental root handling, inode/zone search origins, and physical slot semantics. | Deep/sparse lookup, create, getdents, sequential/fragmented allocation and traversal counts. |
| `RAM03` | Runtime correction | `B10-F005` | `RAM02` | Reproduce the audited invalid-grant/node/capacity/name/component error order. | Cross-product malformed create/lookup matrices and no-mutation checks. |
| `RAM04` | Runtime correction | `B10-F004` | `COPY01`, `BOOT03`, `VM05`, `PM04`, `TTY03`, `RAM01` | Move mapped block spans with shared word/block primitives instead of byte/divide/capacity loops. | Sparse read/write, scratch, aligned/unaligned, and block-boundary transfer counts. |
| `RAM05` | Runtime correction | `B10-F006` | `RAM02`, `RAM04` | Remove pairwise name checks and byte-serial clears/copies using indexed declarations and span movement. | Seed name/comparison, zero, payload, corruption, and initialization counts. |
| `VFS01` | Runtime correction | `B11-F001`, `B11-F002` | `PM01`, `PM03`, `RAM01`, `GRANT01`, `COPY01` | Use endpoint-derived process slots and selected state plans; keep complete VFS audits diagnostic-only. | Vvfs, zero-byte, process/vnode/reference-user, lookup and allocation counts. |
| `VFS02` | Runtime correction | `B11-F003` | `VFS01`, `RAM02` | Match MINIX release-time threshold and cleanup phase without eager acquisition-time cleanup. | Acquisition/release threshold traces, rollback, and final-reference cases. |
| `VFS03` | Runtime correction | `B11-F004` | `RAM04`, `RAM05`, `VFS01` | Use shared word/block movement for state, spawn buffers, pages, and records. | Transfer counts across regular, directory, console, spawn, and cleanup paths. |
| `VFS04` | Runtime correction | `B11-F005` | `VFS01`, `PM01` | Build one indexed descriptor/reference action plan without rescanning prior actions. | Action-comparison counts, duplicate/cycle errors, rollback, and publication order. |
| `VFS05` | Runtime correction | `B11-F006` | `VFS01`, `VFS02` | Retain the new reference, release the old reference, then publish cwd with same-vnode correctness. | Exact backend calls/order, failure preservation, and same-vnode cases. |
| `LIFE01` | Runtime correction | `B12-F001` | `GRANT01`, `BOOT02`, `VM01`, `VM03`, `PM01`, `PM03`, `RAM01`, `VFS01` | Compose generation-bound PM/VFS/VM/kernel subplans once across success, rollback, activation, exit, and wait. | Exact composed counters and traces for public/trusted-init success, latest rollback, activation, exit, and wait. |
| `LIFE02` | Runtime correction | `B12-F002` | `GRANT03`, `VM05`, `VFS03`, `LIFE01` | Retain one canonical request and stream exact ELF spans through a reusable page/block buffer instead of duplicate complete snapshots. | Transfer/storage high-water counts, segment/BSS/stack contents, rollback, and nontransitive authority. |
| `BASE01` | Acceptance barrier | - | `PLAT03`, `MEM05`, `OBJ02`, `IPC02`, `IPC03`, `IPC04`, `GRANT02`, `GRANT03`, `BOOT02`, `BOOT03`, `VM04`, `VM06`, `PM02`, `PM03`, `PM04`, `TTY03`, `RAM03`, `RAM05`, `VFS02`, `VFS03`, `VFS04`, `VFS05`, `LIFE01`, `LIFE02` | Acceptance-only barrier: recertify every affected B01-B12 unit and the B14 foundation evidence after all 72 foundation blocking findings are corrected, before node-Q work. | B01-B12 unit ledgers and B14 foundation evidence clean, required inherited gaps updated, complete cross-owner author evidence, and independent review. |
| `NODE00` | Node-Q implementation | - | `BASE01` | Implement B13-O01-O03 and the spawn/wait subset of O04: production init creation, exact shell-session ownership, bounded shell parser/path/foreground state machine, and canonical request builder. Exclude production shell I/O clients, command algorithms, PM snapshot metadata, and B13-O10 integration. | Native parser/builder/session models plus a target init lifecycle using a trivial checked `/bin/sh` child fixture to prove exact spawn/wait/restart/fatal boundaries; no production shell target image yet. |
| `NODE01` | Node-Q implementation | `B13-F001`, `B13-F007` | `NODE00` | Complete B13-O04 data-plane clients plus B13-O06/O07: production shell VFS/PM I/O, stage-once alias-safe application I/O, sequential echo, and reusable-page cat. | Client grant/copy counts, monotonic spans, repeated one-byte completions, checked production shell/echo/cat images, and a minimal init/shell seed with prompt/read/exit/restart target evidence. |
| `NODE02` | Node-Q implementation | `B13-F002`, `B13-F003`, `B13-F004`, `B13-F005`, `B13-F006` | `NODE01` | Implement B13-O05/O08/O09: PM command metadata/snapshot, the shared MINIX/NetBSD sort family, ls order vectors/adjacent duplicates, and ps binary parent lookup. | Exact comparator/pivot/partition/order traces, O(n log n) expected counts, worst bounds, duplicates, and snapshot publication counts. |
| `NODE03` | Node-Q implementation | - | `NODE02` | Own B13-O10 complete seed, five-command serial transcript, aggregate TTY drain, physical UART empty check, shutdown, and resource-baseline comparison after NODE00-NODE02 exist. | Authenticated end-to-end echo/cat/ls/ps transcript, init/shell restart, final resource equality, drain, and bounded shutdown. |
| `STACK13` | Acceptance barrier | - | `EV03`, `NODE03` | Apply the accepted stack tooling to init, shell, application client, PM snapshot/sort, and command paths before final recertification. | B13-E007 static call-chain and target high-water reports within every 4 KiB application/service budget. |
| `RECERT01` | Acceptance barrier | - | `NODE03`, `STACK13` | Acceptance-only barrier: re-run B01-B14 certification on the corrected pre-node baseline plus complete node-Q implementation, while retaining B04-F005 as the accepted SOM-24 staged substitution. | Zero pre-node blocking findings, all current required evidence gaps closed, B13 complete, B14 regenerated, clean independent review, and explicit Step 16 readiness. |
| `EXT01` | Post-node prerequisite expansion | - | `RECERT01` | At the manifest-defined later steps, complete the separately reviewed SOM-01 recovery, SOM-10 timer, and SOM-23 asynchronous-transport prerequisites required by SOM-24. | Each owning design/implementation pair and recertification; this node owns no B01-B14 finding. |
| `IPC05` | Post-node staged implementation | `B04-F005` | `IPC01`, `EXT01` | Implement install/match/clear/timed-receive ownership at the receiver with exact lifecycle cleanup. | Filter ordering, timeout, close/restart, malformed, and target IPC evidence. |

## Acyclic correction graph

```mermaid
flowchart TD
    EV01["EV01: Replacing historical source-identity authority"]
    EV02["EV02: Adding operation-count evidence"]
    EV03["EV03: Establishing stack-bound evidence tooling"]
    EV04["EV04: Opening the correction evidence gate"]
    COPY01["COPY01: Reproducing word/block copy and fill primitives"]
    PLAT01["PLAT01: Adding MINIX diagnostic history buffers"]
    PLAT02["PLAT02: Bounding UART and hardening panic entry"]
    PLAT03["PLAT03: Adding panic stack traces"]
    MEM01["MEM01: Correcting bootstrap range allocation"]
    MEM02["MEM02: Restoring kernel mapping topology"]
    MEM03["MEM03: Removing ownership validation from ordinary paths"]
    MEM04["MEM04: Correcting translation and root activation"]
    MEM05["MEM05: Correcting release and wired handoff plans"]
    OBJ01["OBJ01: Correcting object and hart validation"]
    OBJ02["OBJ02: Correcting common scheduler return"]
    IPC01["IPC01: Correcting IPC completion and validation boundaries"]
    IPC02["IPC02: Correcting deadlock projection"]
    IPC03["IPC03: Adding direct reply-token binding"]
    IPC04["IPC04: Restoring MINIX sender queue structure"]
    GRANT01["GRANT01: Correcting grant validation boundaries"]
    GRANT02["GRANT02: Restoring grant free lists and targeted cancellation"]
    GRANT03["GRANT03: Correcting checked copy spans"]
    BOOT01["BOOT01: Adding direct bootstrap service indexing"]
    BOOT02["BOOT02: Correcting bootstrap command validation"]
    BOOT03["BOOT03: Correcting bootstrap copy and clear"]
    VM01["VM01: Correcting VM validation boundaries"]
    VM02["VM02: Correcting VM mapping-plan uniqueness"]
    VM03["VM03: Correcting per-page load transactions"]
    VM04["VM04: Restoring the MINIX frame allocator family"]
    VM05["VM05: Correcting VM image and state movement"]
    VM06["VM06: Reclaiming the duplicate kernel VM snapshot"]
    PM01["PM01: Correcting PM validation and indexes"]
    PM02["PM02: Restoring MINIX wait ordering"]
    PM03["PM03: Correcting operation-13 validation"]
    PM04["PM04: Correcting PM request and state movement"]
    TTY01["TTY01: Restoring raw UART rings and IRQ boundaries"]
    TTY02["TTY02: Restoring output, backpressure, line admission, and request identity"]
    TTY03["TTY03: Correcting TTY movement"]
    RAM01["RAM01: Correcting RAMFS validation boundaries"]
    RAM02["RAM02: Restoring directory indexes and retained allocation origins"]
    RAM03["RAM03: Restoring path and component failure precedence"]
    RAM04["RAM04: Correcting RAMFS data movement"]
    RAM05["RAM05: Correcting seed validation and initialization"]
    VFS01["VFS01: Correcting VFS validation and process indexing"]
    VFS02["VFS02: Restoring vnode backend-reference cleanup"]
    VFS03["VFS03: Correcting VFS state and buffer movement"]
    VFS04["VFS04: Making descriptor preparation linear"]
    VFS05["VFS05: Restoring chdir mutation order"]
    LIFE01["LIFE01: Adding retained cross-owner lifecycle plans"]
    LIFE02["LIFE02: Streaming executable load data"]
    BASE01["BASE01: Recertifying the corrected B01-B12 baseline"]
    NODE00["NODE00: Implementing production init and shell core"]
    NODE01["NODE01: Implementing streaming application clients, echo, and cat"]
    NODE02["NODE02: Implementing bounded sort, ls, PM snapshot, and ps"]
    NODE03["NODE03: Integrating the complete node-Q shell scenario"]
    STACK13["STACK13: Closing node-Q stack evidence"]
    RECERT01["RECERT01: Recertifying the complete baseline and reopening feature work"]
    EXT01["EXT01: Completing SOM-24 prerequisites at the staged replacement point"]
    IPC05["IPC05: Implementing staged receiver-owned IPC filters"]
    EV01 --> EV02
    EV02 --> EV04
    EV03 --> EV04
    EV04 --> COPY01
    EV04 --> PLAT01
    PLAT01 --> PLAT02
    PLAT02 --> PLAT03
    EV04 --> MEM01
    MEM01 --> MEM02
    MEM01 --> MEM03
    MEM02 --> MEM04
    MEM03 --> MEM04
    MEM04 --> MEM05
    MEM04 --> OBJ01
    OBJ01 --> OBJ02
    MEM04 --> OBJ02
    OBJ01 --> IPC01
    OBJ02 --> IPC01
    MEM04 --> IPC01
    IPC01 --> IPC02
    IPC01 --> IPC03
    IPC01 --> IPC04
    IPC01 --> GRANT01
    GRANT01 --> GRANT02
    IPC03 --> GRANT02
    GRANT01 --> GRANT03
    COPY01 --> GRANT03
    MEM04 --> GRANT03
    EV04 --> BOOT01
    BOOT01 --> BOOT02
    MEM04 --> BOOT02
    OBJ01 --> BOOT02
    OBJ02 --> BOOT02
    IPC01 --> BOOT02
    GRANT01 --> BOOT02
    COPY01 --> BOOT03
    BOOT02 --> VM01
    MEM04 --> VM01
    GRANT01 --> VM01
    VM01 --> VM02
    MEM04 --> VM02
    VM01 --> VM03
    VM02 --> VM03
    MEM01 --> VM04
    VM03 --> VM04
    COPY01 --> VM05
    GRANT03 --> VM05
    BOOT03 --> VM05
    VM03 --> VM05
    BOOT02 --> VM06
    VM03 --> VM06
    VM05 --> VM06
    BOOT02 --> PM01
    OBJ01 --> PM01
    IPC01 --> PM01
    GRANT01 --> PM01
    VM01 --> PM01
    PM01 --> PM02
    PM01 --> PM03
    MEM04 --> PM03
    OBJ01 --> PM03
    IPC01 --> PM03
    GRANT01 --> PM03
    BOOT02 --> PM03
    VM01 --> PM03
    GRANT02 --> PM03
    VM02 --> PM03
    COPY01 --> PM04
    BOOT03 --> PM04
    VM05 --> PM04
    PM01 --> PM04
    PLAT02 --> TTY01
    MEM04 --> TTY01
    OBJ01 --> TTY01
    IPC01 --> TTY01
    BOOT02 --> TTY01
    VM01 --> TTY01
    TTY01 --> TTY02
    GRANT03 --> TTY02
    COPY01 --> TTY03
    BOOT03 --> TTY03
    VM05 --> TTY03
    PM04 --> TTY03
    TTY02 --> TTY03
    GRANT01 --> RAM01
    BOOT02 --> RAM01
    RAM01 --> RAM02
    RAM02 --> RAM03
    COPY01 --> RAM04
    BOOT03 --> RAM04
    VM05 --> RAM04
    PM04 --> RAM04
    TTY03 --> RAM04
    RAM01 --> RAM04
    RAM02 --> RAM05
    RAM04 --> RAM05
    PM01 --> VFS01
    PM03 --> VFS01
    RAM01 --> VFS01
    GRANT01 --> VFS01
    COPY01 --> VFS01
    VFS01 --> VFS02
    RAM02 --> VFS02
    RAM04 --> VFS03
    RAM05 --> VFS03
    VFS01 --> VFS03
    VFS01 --> VFS04
    PM01 --> VFS04
    VFS01 --> VFS05
    VFS02 --> VFS05
    GRANT01 --> LIFE01
    BOOT02 --> LIFE01
    VM01 --> LIFE01
    VM03 --> LIFE01
    PM01 --> LIFE01
    PM03 --> LIFE01
    RAM01 --> LIFE01
    VFS01 --> LIFE01
    GRANT03 --> LIFE02
    VM05 --> LIFE02
    VFS03 --> LIFE02
    LIFE01 --> LIFE02
    PLAT03 --> BASE01
    MEM05 --> BASE01
    OBJ02 --> BASE01
    IPC02 --> BASE01
    IPC03 --> BASE01
    IPC04 --> BASE01
    GRANT02 --> BASE01
    GRANT03 --> BASE01
    BOOT02 --> BASE01
    BOOT03 --> BASE01
    VM04 --> BASE01
    VM06 --> BASE01
    PM02 --> BASE01
    PM03 --> BASE01
    PM04 --> BASE01
    TTY03 --> BASE01
    RAM03 --> BASE01
    RAM05 --> BASE01
    VFS02 --> BASE01
    VFS03 --> BASE01
    VFS04 --> BASE01
    VFS05 --> BASE01
    LIFE01 --> BASE01
    LIFE02 --> BASE01
    BASE01 --> NODE00
    NODE00 --> NODE01
    NODE01 --> NODE02
    NODE02 --> NODE03
    EV03 --> STACK13
    NODE03 --> STACK13
    NODE03 --> RECERT01
    STACK13 --> RECERT01
    RECERT01 --> EXT01
    IPC01 --> IPC05
    EXT01 --> IPC05
```

## Preferred sequential execution order

Rows through `RECERT01` are the mandatory pre-node baseline queue and one
valid topological order. `EXT01` and `IPC05` are shown afterward only to keep
the staged SOM-24 replacement edge explicit; the roadmap activates them at
their manifest-defined later steps, not immediately after `RECERT01`. A task
does not become active merely because it is earlier in the list: every named
prerequisite must be merged and re-certified first.

| Order | Node | Outcome |
| ---: | --- | --- |
| 1 | `EV01` | Replacing historical source-identity authority |
| 2 | `EV02` | Adding operation-count evidence |
| 3 | `EV03` | Establishing stack-bound evidence tooling |
| 4 | `EV04` | Opening the correction evidence gate |
| 5 | `COPY01` | Reproducing word/block copy and fill primitives |
| 6 | `PLAT01` | Adding MINIX diagnostic history buffers |
| 7 | `PLAT02` | Bounding UART and hardening panic entry |
| 8 | `PLAT03` | Adding panic stack traces |
| 9 | `MEM01` | Correcting bootstrap range allocation |
| 10 | `MEM02` | Restoring kernel mapping topology |
| 11 | `MEM03` | Removing ownership validation from ordinary paths |
| 12 | `MEM04` | Correcting translation and root activation |
| 13 | `MEM05` | Correcting release and wired handoff plans |
| 14 | `OBJ01` | Correcting object and hart validation |
| 15 | `OBJ02` | Correcting common scheduler return |
| 16 | `IPC01` | Correcting IPC completion and validation boundaries |
| 17 | `IPC02` | Correcting deadlock projection |
| 18 | `IPC03` | Adding direct reply-token binding |
| 19 | `IPC04` | Restoring MINIX sender queue structure |
| 20 | `GRANT01` | Correcting grant validation boundaries |
| 21 | `GRANT02` | Restoring grant free lists and targeted cancellation |
| 22 | `GRANT03` | Correcting checked copy spans |
| 23 | `BOOT01` | Adding direct bootstrap service indexing |
| 24 | `BOOT02` | Correcting bootstrap command validation |
| 25 | `BOOT03` | Correcting bootstrap copy and clear |
| 26 | `VM01` | Correcting VM validation boundaries |
| 27 | `VM02` | Correcting VM mapping-plan uniqueness |
| 28 | `VM03` | Correcting per-page load transactions |
| 29 | `VM04` | Restoring the MINIX frame allocator family |
| 30 | `VM05` | Correcting VM image and state movement |
| 31 | `VM06` | Reclaiming the duplicate kernel VM snapshot |
| 32 | `PM01` | Correcting PM validation and indexes |
| 33 | `PM02` | Restoring MINIX wait ordering |
| 34 | `PM03` | Correcting operation-13 validation |
| 35 | `PM04` | Correcting PM request and state movement |
| 36 | `TTY01` | Restoring raw UART rings and IRQ boundaries |
| 37 | `TTY02` | Restoring output, backpressure, line admission, and request identity |
| 38 | `TTY03` | Correcting TTY movement |
| 39 | `RAM01` | Correcting RAMFS validation boundaries |
| 40 | `RAM02` | Restoring directory indexes and retained allocation origins |
| 41 | `RAM03` | Restoring path and component failure precedence |
| 42 | `RAM04` | Correcting RAMFS data movement |
| 43 | `RAM05` | Correcting seed validation and initialization |
| 44 | `VFS01` | Correcting VFS validation and process indexing |
| 45 | `VFS02` | Restoring vnode backend-reference cleanup |
| 46 | `VFS03` | Correcting VFS state and buffer movement |
| 47 | `VFS04` | Making descriptor preparation linear |
| 48 | `VFS05` | Restoring chdir mutation order |
| 49 | `LIFE01` | Adding retained cross-owner lifecycle plans |
| 50 | `LIFE02` | Streaming executable load data |
| 51 | `BASE01` | Recertifying the corrected B01-B12 baseline |
| 52 | `NODE00` | Implementing production init and shell core |
| 53 | `NODE01` | Implementing streaming application clients, echo, and cat |
| 54 | `NODE02` | Implementing bounded sort, ls, PM snapshot, and ps |
| 55 | `NODE03` | Integrating the complete node-Q shell scenario |
| 56 | `STACK13` | Closing node-Q stack evidence |
| 57 | `RECERT01` | Recertifying the complete baseline and reopening feature work |
| 58 | `EXT01` | Completing SOM-24 prerequisites at the staged replacement point |
| 59 | `IPC05` | Implementing staged receiver-owned IPC filters |

## Re-certification and completion

For each implementation outcome, applying ADR-0123's one-plan rule:

1. run actual Red and focused Green, then the current planner's required
   structural/operation/stack, semantic and target evidence once; the same
   actual result may satisfy its affected unit without a second transaction;
2. update every source B-unit ledger named by the task findings;
3. re-certify any downstream unit whose accepted mechanism, complexity
   expression, or evidence mapping changed;
4. update this register only through a separately reviewed documentation
   correction if task ownership or an edge changes; and
5. squash-merge only after the exact staged tree has clean independent
   implementation review.

`BASE01` may close only when all 72 foundation blocking findings assigned to
B01-B12 and B14 are corrected, all inherited evidence gaps required by those
findings are closed, and the complete cross-owner lifecycle is re-certified.
`RECERT01` may close only when the seven B13 blocking findings and the
complete accepted B13
production init/shell/command scope is implemented from current `main`,
`STACK13` has closed B13-E007, B14 is regenerated against the corrected tree,
the 79 pre-node blocking findings are closed, B04-F005 remains explicitly
staged under SOM-24, and an independent reviewer reports no substantive
current-scope baseline issue.

## Mechanical closure proof

```text
audited_finding_rows=80
audited_finding_rows_high=55
audited_finding_rows_medium=25
pre_node_blocking_findings=79
pre_node_blocking_high=54
pre_node_blocking_medium=25
foundation_blocking_findings=72
node_q_blocking_findings=7
post_node_staged_findings=1
finding_owners=80
duplicate_finding_owners=[]
missing_finding_owners=[]
correction_nodes=59
finding_owning_nodes=52
barrier_external_or_prerequisite_nodes=7
correction_edges=155
correction_graph_acyclic=true
preferred_order_nodes=59
```

## References

- [ADR-0080](../../adr/0080-minix-structural-and-algorithmic-baseline.md)
- [ADR-0081](../../adr/0081-complete-posix-compatible-system-goal.md)
- [Complete audit contract](minix-complete-baseline-audit.md)
- [Staged-omission manifest](../../research/posix-staged-omission-manifest.md)
- [B14 executable-evidence audit](minix-complete-baseline-b14-evidence.md)
- [Development DAG](../../architecture/development-dag.md)
- [Roadmap](../../roadmap.md)
- [AI-native workflow](../../development/ai-native-workflow.md)
