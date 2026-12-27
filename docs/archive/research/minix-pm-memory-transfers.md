# MINIX PM Memory-Transfer Baseline

## Scope and fixed sources

This study supports PM04 / B08-F006 after PM03 #288. The inspected `micros`
base is `0608e9b8a11d0d625df6cdc3cb3df1fb1f245926`, tree
`ad150a91693e6db554a4bf601919042afdcd5b3d`. The local MINIX checkout is
`4db99f4012570a577414fe2a43697b2f239b699e`; its tracked worktree and index
were clean when these sources were read. No executable prototype or new
runtime experiment was authored during design.

COPY01 #191, BOOT03 #270, VM05 #280 and PM01 #284 are the actual merged
predecessors. PM03 is preceding preferred work, not another dependency.
PM04 changes movement primitives, not PM allocation, wait ordering,
selected command validation or LIFE01 cross-service plans.

## Reference behavior and authority

| Fixed MINIX source | Observed mechanism |
| --- | --- |
| `minix/servers/pm/main.c:74-106` | Validate the source endpoint, select its PM record and dispatch the operation before replying. Memory pointers do not establish caller authority. |
| `minix/servers/pm/forkexit.c:55-124` | Check capacity, select the child and complete VM creation before copying the parent record and signal-action storage. Restore child-specific identities and construct a zeroed VFS message afterward. |
| `minix/servers/pm/exec.c:37-79` | Clear an outgoing message with `memset`; separately authorize VFS/RS and use `sys_datacopy` for a cross-address-space input object. Local memory movement is not a substitute for that authority. |
| `minix/kernel/system/do_fork.c:41-99` | Check parent/child and blocked-call state before copying the process context, restore identity and hold the child until scheduling. |
| `minix/lib/libc/sys/stack_utils.c:140-165` | Move each argument/environment string through `memcpy`, with explicit scalar pointer encoding and final padding outside the general copy operation. |
| `common/lib/libc/string/memcpy.c:3-4`, `bcopy.c:61-167` | Select the generic copy specialization, use alignment-compatible `long` words, and retain byte prefixes, tails and differing-residue fallback. |
| `common/lib/libc/string/memset.c:59-165` | Use a three-`u_int` short-fill threshold, one replicated byte pattern, alignment prefix, complete words and tail. |

The [COPY01 study](minix-runtime-memory-primitives.md) owns the generic
versus ARM comparison and compiler adaptation. PM04 reuses that Accepted
provider rather than copying reference code or translating ARM assembly.
Its LP64 copy width is eight bytes; generic fill remains four bytes.
The shared reference `bcopy` body's overlap and backward-copy breadth does
not add `memmove` semantics to the existing `restrict` provider.

MINIX's process inheritance, signals, destructive exec, generation wrap
and cross-process pointer protocols are not imported. The existing
generation-safe, PM-directed hidden spawn and direct-grant contracts remain.
Native C structure assignments and wire encoders are not byte-loop
implementations to replace.

## Exact current movement census

Eight helpers in five source files have 90 direct calls within the current
PM production/source family, including its conditional target adapters.
One additional copy loop is embedded in the coordinator snapshot function.
Thus there are nine movement boundaries in six translation units, not nine
new APIs. Counts describe this fixed source; they are not a new historical
source-freeze registry.

| Source and location | Boundary | Direct calls |
| --- | --- | ---: |
| `kernel/pm/pm_control_core.c:30-52` | `micros_pm_control_clear_bytes`, `micros_pm_control_copy_bytes` | 19 clear, 13 copy |
| `kernel/pm/pm_control_syscall_core.c:6-19` | Private `copy_bytes` | 1, inside the retained output-chunk traversal |
| `kernel/pm/pm_control_runtime.c:14-22` | Private `clear_bytes` | 2 reset paths |
| `servers/pm/pm_common.c:3-11` | `pm_common_zero_bytes` | 37 |
| `servers/pm/pm_service_fixture.c:15-74` | `pm_service_clear_bytes`, conditional `pm_service_copy_bytes` and `pm_service_fill_bytes` | 15 clear, 1 copy, 2 fill |
| `servers/pm/pm_coordinator.c:75-107` | Non-self copy inside `pm_coordinator_prepare_snapshot` | 1 embedded loop; the function has trusted-init and already-staged public callers |

The two `MICROS_PM_SERVICE_TEST` helpers remain conditional. Their copy
captures the process table in distinct `initial_table` storage; their
nonzero fills initialize output canaries. They are present in the PM
component, not ordinary ELF-spawn's PM service.

The original B08 audit's 12,832-byte table predates PM01. The current table
is 12,976 bytes, including the accepted indexes and cursor; PM-control
state is 216 bytes. This correction must not shrink either object or
clear only its currently live prefix.

### Kernel candidates, contexts and output

Portable decode, preparation, activation, abort and exit construct separate
local candidates before copying them to caller plans. Execution preparation
copies the selected 264-byte context into its thread; the context-normalizing
diagnostic also uses separate local storage. Complete thread, endpoint,
prepared and exit clears preserve padding, generation capture and all
current store order, including overlapping extents of successive clears.

The output owner first prepares the entire 32-byte user result as at most
two translated chunks. Its publication traverses those retained addresses,
sizes and source offsets without translating again. Exact user-owned RAM
is disjoint from the kernel result object; the memory primitive does not
validate that relation or provide authority.

The target runtime's reset checks remain outside its private clear helper.
Service-ID-zero reset and valid idle reset still clear the entire owned
state; malformed or active lifecycle state retains its existing rejection.

### PM table and coordinator

`pm_common_zero_bytes` clears table/record/wait state, protocol candidates,
coordinator storage and temporary transaction/response objects. Record
release captures the generation, clears the complete record, then restores
generation/state and endpoint sentinels. Coordinator initialization captures
bindings before clearing itself, including the supported self-member
binding input. No copy optimization may remove that capture.

Public spawn first clears the complete 4,096-byte request buffer, then
copies the authorized parent grant into that same resident storage.
Expected grant failure clears it again. Successful decode/layout validation
passes the exact resident base to snapshot preparation, which deliberately
skips self-copy and clears only the unused tail.

Trusted init supplies a separate stable request. The current target caller
in `tests/qemu/elf_spawn_pm.c:5-22` builds it in a local array; coordinator
and composed-model fixtures use distinct request members. Snapshot
preparation decodes and plans before copying, then clears the exact
remaining capacity. PID/spawn-token consumption follows that preparation.
Malformed or stack-too-big input must not publish a request snapshot.

The current call census has only disjoint input and exact-resident-base
input. The [PM04 contract](../../architecture/pm-memory-transfers.md) explicitly
requires those internal C input shapes when delegating to the nonoverlap
provider. Partial overlap is not an accepted new feature, error result or
fallback path. Public applications still supply grants, not these pointers.

A 4,096-byte encoded request is not necessarily acceptable to the separate
2,048-byte initial-stack layout limit. Page-sized movement evidence must
not turn a valid `TOO_BIG` rejection into snapshot publication merely to
exercise a full-page copy. Generic helpers and complete buffer clears
separately exercise the page extent.

### Deliberately retained byte work

PM and spawn little-endian codecs, canonical strings, zero/equality
predicates, record/index traversals and C aggregate assignments remain.
`lib/spawn/spawn_request.c` and `spawn_stack_layout.c` contain parsing,
validation and layout work, not another explicit general copy/fill loop.
PM03's scalar, selected-resource, complete-child-certificate and
post-decrement count checks remain unchanged.

## Work, storage and hot paths

For `n` requested bytes and `q` complete words selected by COPY01:

```text
transferred bytes = n
transfer units = q + n - w*q
```

Copy uses `w=8` only for compatible residues; fill uses `w=4` after its
twelve-byte threshold. Prefix/tail bytes remain individual units.
At aligned extents, 64 bytes need eight copy or sixteen fill units;
4,096 bytes need 512 or 1,024. A 12,976-byte table clear needs 3,244
fill units, and its conditional snapshot needs 1,622 copy units.
A 264-byte aligned context copy needs 33 units. Old movers use one unit
per byte in every case.

Best, average, worst and amortized movement stay `O(n)`; there is no
retained cross-call state. Auxiliary and stack usage are `O(1)` scalar
cursors and the existing four-byte fill pattern. The actual complete
caller chain, not that asymptotic statement, must meet the existing stack
gate. Hot paths are per-message clearing, every spawn request, plan/context
publication and lifecycle cleanup; full-table clearing is initialization.

No buffer, persistent index, validation lease, new provider, VLA or heap is
required. PM's 32-resident-page and one-user-stack-page limits remain.
No timing or hosted-CI improvement is claimed by this design.

## Current evidence and integration consequences

The current `selected-pm` pair measures 34 C sources and one inline header,
but its loops record comparisons, not complete copy/fill units and bytes.
The shared provider is presently uninstrumented support. Move it into the
measured set rather than accepting zero work after delegation.

Use the existing VM/BOOT current-source pure-helper/facade mechanism for
the otherwise target-only runtime-clear and service-fixture helpers.
This adds their actual bodies and the provider to the same PM pair:
37 source inputs with explicit subsets for those two helper-only owners.
It does not link privileged state owners into native tests or fabricate
successful runtime authority.

`pm_coordinator_test` currently lacks the prefixed provider and needs it
once; `pm_test` and `elf_spawn_model_test` already link it. MEM03 already
measures `pm_control_core.c` and admits the provider only in aggregate;
keep that disjoint channel rule and all existing cases. Other source,
include, recipe and compiler ownership updates belong to PM04 under
ADR-0123, without another prerequisite PR.

Existing `pm_target_evidence.py` reads the actual PM/kernel images after
the original PM-component and ELF-spawn guests. BOOT03/VM05 already supply
source, compiler, object/link and wide-provider proof machinery. Extend
those current owners to the nine PM boundaries, including the retained
self-copy guard and the conditional component-only helpers. Do not launch
another guest or enable a shared global target memory observer.

## Difference classification

| Dimension | PM04 mapping | Classification |
| --- | --- | --- |
| Local bytes, complete zeroing, exact extent and publication position | Preserve every current caller effect | Baseline parity |
| Alignment-compatible words and byte remainder | Reuse the existing generic MINIX-compatible provider | Baseline parity |
| RV64 object representation and exact access footprint | Keep COPY01's closed Clang adaptation and no-overread rule | Required adaptation |
| Isolated processes, typed generations, direct grants and hidden spawn | Retain existing Accepted lifecycle authority; do not import MINIX fork/exec pointer protocols | Required adaptation |
| Exact resident-base snapshot input | Preserve the no-self-copy branch before entering the nonoverlap provider | Compatible extension |
| Complete failure-state, canary and real primitive evidence | Extend the current pair and same-guest artifact checks | Compatible extension |
| PM fork, signal, credential and recovery breadth | Remains at its documented POSIX replacement points | Staged substitution |
| Byte-only aligned PM movement | The nine identified boundaries await separately reviewed implementation | Divergence requiring correction |

The [architecture contract](../../architecture/pm-memory-transfers.md) owns the
implementation and acceptance rules. Historical source transport remains
retired; this study records current evidence, not another frozen code copy.
