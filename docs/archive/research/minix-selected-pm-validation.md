# MINIX Selected PM Validation and Index Study

## Fixed evidence

```text
micros source: 2eaa101661183a5be33ef567069e84b5469f4559
micros tree:   e5fa89d21a041df458612338178c0cb92acf6f45
MINIX source: 4db99f4012570a577414fe2a43697b2f239b699e
```

VM06 #282 is the preceding preferred outcome. PM01's actual prerequisites
are BOOT02 #268, OBJ01 #243, IPC01 #251, GRANT01 #259 and VM01 #272.
The Accepted [current contract](../../architecture/selected-pm-validation.md)
owns the correction, not this fixed-source description.

The [B08 audit](minix-complete-baseline-b08-pm-spawn.md) assigns
B08-F001/F002/F003 to PM01. F003 explicitly includes both PM-record and
kernel-process allocation. PM02 owns wait selection/completion ordering,
PM03 owns kernel operation-13 validation, and PM04 owns movement.

## Reference mechanisms

`minix/servers/pm/main.c:73-87` obtains the kernel-written endpoint,
calls `pm_isokendpt`, selects `mproc[who_p]`, and drops delayed calls from
exiting processes. `utility.c:108-121` extracts the endpoint slot, bounds it,
compares the complete endpoint against that slot's `mp_endpoint`, and
requires `IN_USE`. It does not search all PM records or first validate the
entire process table.

`mproc.h` separates the kernel endpoint from semantic PID, parent, wait,
exit and collaboration flags. Ordinary handlers inspect their selected
records and necessary relations. A complete diagnostic is not a prerequisite
for each local flag/token update.

`forkexit.c:45-81` retains `next_child` across calls. After capacity policy,
it advances before examining each slot and wraps at `NR_PROCS`; a free slot
must exist under that reference precondition. The selected cursor is not
rewound when `vm_fork` fails. The later child setup publishes exact kernel
endpoint and PM lifecycle fields. PID selection and the broader fork,
credential, signal and scheduler policies are separate mechanisms.

The current `micros` trusted init is dynamically reserved rather than seeded
as a MINIX boot-table entry. An initial search origin of zero therefore
selects init's PM slot zero; subsequent reservations continue after the last
selected slot. This is the same rotating search, not lowest-free restart.
Exhaustion returns the existing explicit capacity error instead of relying
on the reference's separate process-count precondition.

MINIX selects the one kernel process destination as `next_child` before
`vm_fork`. `micros` deliberately has separate PM record and kernel process
allocation, so both search origins must rotate. Fixing only the PM record
would leave kernel generations concentrated in low free slots.

MINIX's first-slot wait and original-parent-before-init completion differ
from current `micros`. They remain the separately assigned PM02 outcome.
Removing validation repetition must not silently implement that ordering
change.

## Current operation and validation census

The current application table has 64 distinct PM record slots. Each record
is 200 bytes; the table is 12,832 bytes. A PM slot/generation, kernel
endpoint slot/generation, PID and lifecycle token remain different identities.
The current table stores no endpoint index, allocation origin or singleton
spawning-record index.

`pm_common.c:66-80` already bounds concrete endpoints to the accepted kernel
encoding. `pm_core.c:75-117` nevertheless scans all 64 records after complete
validation to resolve one running caller. `pm_spawn.c` restarts free-slot
search at zero, scans for the singleton spawning record, and scans published
endpoints during execution preparation and activation.

There are 26 direct complete-table validation call sites:

| Owner | Ordinary sites | Retained cold/diagnostic sites |
| --- | ---: | --- |
| `pm_core.c` | 2: public handle and endpoint queries | Runtime-enable event |
| `pm_spawn.c` | 9: init/spawn reservation, six forward steps and activation preparation | None |
| `pm_rollback.c` | 2: begin and acknowledgment | None |
| `pm_exit.c` | 4: begin preparation, detach, VM release and process release | None |
| `pm_wait.c` | 3: begin, resume and reply completion | None |
| `pm_coordinator.c` | Instance admission reached by ordinary requests and parent loss | One-shot initialization |
| `pm_service_requests.c` | Post-dispatch table check | None |
| `pm_service.c`, `pm_service_self_test.c` | None | Initial service check and explicit self-test result |

Thus 22 ordinary call sites multiply the complete validator, even though
one request may reach several of them. The four retained sites are not
permission to retain another complete audit through a renamed helper.
Native models' explicit after-operation diagnostics also remain.

`pm_validation.c` separates scalar header, local record shape, pairwise
identity, wait/parent relations and global counts. Its complete cost is
`O(p^2 + p*b)`, for record capacity `p` and fixed record bytes `b`.
In particular, a blocked wait's matching-child check can introduce another
table scan. Reusing that complete wait predicate inside a point lookup would
leave a hidden linear path even after removing the top-level audit.

## Independent kernel reservation

`kernel/pm/pm_control_reservation.c:41-64` starts at kernel process slot
zero on every `RESERVE`. It skips non-free slots and candidates rejected by
`micros_process_next_generation`, then publishes one plan. The void commit
creates the exact empty process generation and consumes the transaction.
Abort releases that process without undoing its consumed generation.

The current kernel PM-control state is 208 bytes. A separate eight-byte
reservation origin belongs there, not in the user PM table or generic
kernel object registry. Initialization starts at zero. Read-only preflight
selects cyclically; only the successful reservation commit advances it.
Abort, activation and normal exit retain it. Existing complete state/object
validation, phase/token checks, generation eligibility/quarantine and
retained output plans remain, with one additional cursor range check.

`pm_control_reservation_test.c:228-237` currently expects abort followed by
immediate reuse of slot three at generation two. Preserve the first reserve,
empty-process, stale-token and failure-preservation cases, then independently
expect the next cyclic eligible slot. Extend wrap, sparse/full/quarantined
and asymmetric PM/kernel failure coverage instead of copying the new
implementation's selected slot.

The original ELF-spawn guest already reserves init, a failed child and a
successful child. Existing process-generation snapshots can distinguish
kernel rotation from repeated low-slot reuse before the new cursor field
exists, providing genuine target Red without a new API or telemetry.
The final resource comparison must range-check the kernel cursor as well
as the user PM cursor and retain their independent consumed histories.

This is F003's allocator correction, not PM03's complete-validator removal.
Supplying an exact user-selected kernel destination would require a larger
operation-13 contract change and is unnecessary.

`pm_coordinator_frontend.c:35-83` decodes, validates the coordinator/table,
then invokes the public endpoint lookup, which validates the table again.
Each following public lifecycle transition repeats it.
`pm_service_requests.c:115` performs an additional complete audit after the
handler. Ordinary native coordinator tests alone do not exercise that
service-loop site.

## Consumed relations and non-failing boundaries

The existing local activation and exit-begin plans remain useful boundaries.
Activation preparation validates the child, prepared endpoint and endpoint
exclusion before kernel publication. The following PM commit cannot discover
a bad index or perform another fallible lookup.

Exit-begin clears an exact pending wait mark and reparents every matching
running, exiting or zombie child. Selected preparation must validate those
consumed records and backlinks before kernel stop/local mutation. Validating
only the exiting record is insufficient.

`pm_wait_stage_result` directly indexes its parent and publishes a selected
zombie mark. `pm_exit_release_process` calls it after zombie publication.
The replacement must preflight each affected parent's wait scope, including
matching existing children, before that first store. The already validated
exiting record may then become a valid zombie in the same nonmutating
synchronous interval. No prospective full-table copy is needed.

Keeping bounded preflight and commit scans is linear. Adding a complete
parent/child existence scan to each scanned record would be quadratic again.
No relation validator may recurse through the parent graph.

## Endpoint-domain adaptation

The real kernel has at most one live process generation in a slot.
Published PM endpoints must describe that same possible kernel population.
A direct endpoint-slot index cannot represent two simultaneously published
generations of the same kernel slot.

The current pure PM validator compares full endpoint words only. Two native
fixtures exploit that permissiveness without exercising a possible kernel
population:

- `pm_exit_wait_test.c:291-316` creates the nested parent chain using
  `0x2001`, `0x3001` and `0x4001` concurrently;
- `pm_exit_wait_test.c:471-496` creates a parent and child using
  `0x2001` and `0x3001` concurrently.

The proposal explicitly rejects that incoherent published-slot population.
Those fixtures retain their full lifecycle, reparenting, two-parent ordering,
reply-failure and status assertions, but use distinct live kernel slots.
New negative controls retain stale-generation lookup and reject a conflicting
published generation without changing state or outputs.
This is an explicit domain refinement, not a claim of identical results for
the previously permissive synthetic inputs.

PM record slots must not be changed to equal kernel slots. Existing coordinator
fixtures already publish PM slots zero/one at kernel slots six/seven.
New sparse/permuted-index cases must preserve that distinction.

A generation-chain, hash or radix structure solely to retain impossible
simultaneously live kernel generations would add unneeded compatibility
machinery. Overwriting the previous index owner or falling back to a table
scan would instead silently lose authority or the required bound.

## Reference and resource evidence changes

The 4,096-step PM model currently takes `child.slot` from the implementation
and only then chooses its reference record in `pm_model_operations.c:26`.
It therefore cannot independently establish rotating selection. The new
reference must predict the slot and next cursor before invoking production,
then compare generation, PID and every existing lifecycle field.

The 8,192-step composed model already predicts its child slot independently
in `elf_spawn_model_reference.c:25`. Its reference changes from lowest-free
to the fixed rotating algorithm. Preserve seeds, random draws, all mixed
steps, nested prelude, drain, operation/stage coverage and oracle self-tests.
Opaque handles and recorded traces may change through that independently
specified algorithm; no candidate output becomes the expected selection.

The target resource comparator currently allows consumed PID and free-record
generation history. The new cursor is likewise a bounded search hint, not a
live resource. Compare the endpoint and spawning indexes exactly at
quiescence; permit cursor variation only after checking its valid range.
Keep explicit corrupt-index/cursor controls rather than zeroing unchecked
metadata before comparison.

The current ELF-spawn PM image has 14 mapped image pages plus its stack,
within the unchanged 32-page budget. Its complete observed stack bound is
2,288/4,096 bytes and observed use is 2,192. These are baseline facts from
VM06's complete certificate, not acceptance of future PM code.
The Accepted metadata design adds exactly 144 bytes to the owned user table and
eight bytes to the independent kernel PM-control state, 152 bytes total.
No capacity-sized automatic storage is added.

## Adaptation ledger

| Choice | Classification | Reason |
| --- | --- | --- |
| Selected source, record and operation-local relation checks | Baseline parity | Match handler-local MINIX validation instead of repeated whole-table diagnosis. |
| Endpoint-slot index to an independent PM record slot | Required adaptation | Preserve distinct PM/kernel identities while retaining direct lookup. |
| Reject concurrent published generations in one kernel slot | Required adaptation | Make the native PM population represent the existing kernel live-slot invariant. |
| Retained cyclic allocation origin | Baseline parity | Match remembered child-slot search; retain consumed history after rollback. |
| Separate kernel reservation origin | Required adaptation | Two distinct allocators must reproduce rotation without conflating their slots or changing the syscall. |
| Dynamically allocated init at the initial origin | Required adaptation | `micros` starts its application reaper through the accepted spawn path. |
| Singleton spawning handle and reciprocal index diagnostics | Compatible extension | Preserve the existing serialized lifecycle without global ordinary discovery. |
| Generation, token, failure-atomic and complete diagnostic checks | Compatible extension | Retain accepted safety without worsening ordinary asymptotic bounds. |
| Lowest-PID/init-first waits, operation-13 validation and byte movement | Staged substitution | Their explicit PM02/PM03/PM04 owners remain unchanged here. |

This study contains no executable prototype, test, model or build scaffold.
