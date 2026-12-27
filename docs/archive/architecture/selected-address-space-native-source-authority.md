# Granular Selected Address-Space Native Source Authority

## Status and outcome

This is the Accepted EV01-C06 contract under
[ADR-0112](../../adr/0112-granular-selected-address-space-native-source-authority.md).
The [fixed-source study](../../research/selected-address-space-native-source-authority-gap.md)
identifies missing names for existing MEM04 source and observation clauses.
MEM05 design remains blocked; its implementation is pending.
Independent complete correction and Acceptance-only design reviews are clean.
The separate design #229 merged as
`e98f92290e88d928ba6ff4478dd6e33d00718d46`, with identical reviewed and squash
tree `0fbefc0997e873c2b02f1e904d626c05baa0b4ba`.
The metadata implementation follows that merged contract; it does not start
MEM05 runtime work.

```text
policy commit:  8bd33e58a8e661cff78a8e4aad9d6cbc6a406120
policy tree:    fb74bc2458a4a3bf4fce45b4e396fa7fb0cde465
MEM04 runtime:  f28377decc0d20533e05330f2f2211db3f230910
runtime tree:   4b56076479ac53092c4c83d9c9b52829b66139ba
```

The outcome names **477 already enforced clauses**, not 477 tests or new
runtime operations. It changes no runtime source/observation comparison
and retires no identity. Historical catalog comparisons are separated from
complete current-catalog validation as specified below. The original
aggregate declaration records remain distinct.

## Preserved authority

Preserve all 4,782 complete predecessor facts, twenty family fingerprints,
six committed claims and 103 retired keys. Keep the eight MEM04 records and
all earlier native-source declarations unchanged.

Retain every source-stage, byte/signature/guard/body/call-set/definition/
skeleton comparison, fixed native member/mode check, generated-byte and
stable-read check, primitive/compound binding, observation inverse, actual
native control and target oracle. The 523-reference/529-current corpus,
thirty current guards, 27-owner/14-kind collector, complete diagnostics and
twenty residual audit boundaries remain.

Stack predicates, three frozen stack-input declarations, current budgets,
checked source-view semantics, transition rules and immutable/candidate
overlap rejection do not change. Fast/full membership and complete author
acceptance remain mandatory.

## One closed literal declaration

After separate design merge, add exactly:

```text
owner:  tests/host/selected_address_space_native_source_bindings.py
family: selected-address-space-native-admission
```

Permit only an optional module docstring and two literal assignments:
`BINDING_REFERENCE` and `NATIVE_SOURCE_BINDINGS`. No imports, executable
registration, function, class, call, comprehension or filesystem discovery
belongs in this declaration.

The reference tuple contains exactly:

```text
("policy", fixed #228 commit, fixed #228 tree)
("MEM04", fixed #221 runtime commit)
```

The binding tuple contains exactly 477 unique rows, sorted by scope.
Each is `(scope, subject, assertion_owners, comparison_contract)`, using
only types already admitted by the checked literal reader.
Every row's assertion-owner tuple is exactly:

```text
tests/host/selected_address_space_source.py
```

Read the ordinary declaration through existing checked AST/literal helpers,
never import it. Existing `test_evidence_authority.py` owns focused coverage
and the closed import-discovery reference. No new executable, CTest,
workflow, command owner or generalized registration API is added.

Independently freeze all rows and complete facts from the fixed references
before any extractor or regression edit. Counts or a digest computed from
the candidate cannot substitute for complete expected equality.

## Canonical fact shape

| Field | Value |
| --- | --- |
| `key` | `tests/host/selected_address_space_native_source_bindings.py:native-source-admission:<scope>` |
| `family` | `selected-address-space-native-admission` |
| `owner_path` | The single literal declaration above |
| `kind` | `native-source-admission` |
| `scope` | Exact unique scope below |
| `authority_class` | `TRANSPORT_IDENTITY` |
| `primary_unit` | `B02` |
| `consumer_units` | `B01` through `B12`, then `B14` |
| `payload_paths` | Sorted unique declaration owner, one subject and the source assertion owner |
| `evidence_value` | Existing canonical `digest()` of `(reference, scope, subject, assertion_owners, comparison_contract)` |

Every fact has three payload paths. Shared C inspectors, work/stack policy,
recipes and design documents are not payloads merely because they interpret
a clause. B13 retains its blocked admission.

Existing checked ordinary-file rules apply to declaration, subject and
assertion owner, including parent directories. Reject noncanonical,
absolute, parent-relative, missing, symbolic-link, hard-link or ambiguous
paths. Neither mutable `main` nor current runtime text supplies authority.

## Current function clauses: 218

Use scope:

```text
MEM04/function/<physical-C-path>/<function-name>
```

The eleven regular owners are the exact `.c` members of fixed policy
`SOURCE_ROLES["production_paths"]` excluding its one
`dependent_production_paths` member. Their 199 original functions come from
#221; fixed policy removes three and adds 22, leaving 218 current functions.
The [census](../../research/selected-address-space-native-source-authority-gap.md#closed-clause-census)
lists each owner. Removed names belong only to definition-set evidence.

Each contract has exactly `comparison`, `signature`, `guards` and `content`.
`comparison` is `function`. Encode the existing `validate_retained_source()`
conditions, not a stronger or weaker rule:

- Original signatures use fixed `compact(original.signature)`, except the
  eighteen mutable originals use fixed `_current_signature()`. Preserve the
  original preprocessing-owner tuple and linkage.
- The 178 nonmutable originals use
  `("body-bytes-sha256", SHA256(original.body.encode("utf-8")))`.
  Their comparison is raw body equality, not compact or lexical equality.
- Nine mutable originals use `("calls", sorted_call_tuple)`, derived with
  fixed `_current_calls(name, original.body)`.
- Nine mutable originals require both that call set and fixed
  `_dependent_body(path, name, original.body)`. Encode
  `("calls-and-compact-body-sha256", sorted_call_tuple, SHA256(expected.encode("utf-8")))`.
  The expected dependent body is already compact; do not insert another
  lexical normalization or discard the simultaneous call-set obligation.
- The 22 helpers use the exact compact signature, empty guard tuple and
  `("calls", sorted_call_tuple)` from fixed `_helper_contracts()`.

All expected content derives from fixed source and policy, not from hashing
the current production body. Nine owners are compiled in the native bundle;
TTY mapping and VM scratch are author-envelope consumers rather than native
compiled owners. Their existing guards are still real clauses.

## Definition sets and skeletons: 22

For each regular owner add:

```text
MEM04/definitions/<physical-C-path>
MEM04/skeleton/<physical-C-path>
```

Both contracts have only `comparison` and `expected`.
The definition comparison is `definition-set`; its value is the sorted
original names minus the fixed removed names plus fixed added helpers.

The skeleton comparison is `compact-skeleton-sha256`. Hash the UTF-8 result
of fixed `_extended_skeleton(path, original)`. It admits the exact existing
allocator-pointer/cursor fields and two include additions, removes complete
function fragments once and applies the existing `compact()` policy.
Keep ambiguity rejection. Do not substitute a different lexer.

These identities do not authorize a different function, header, body,
include, type or storage change.

## Byte-exact current headers: five

Use `MEM04/header/<physical-path>` for:

```text
include/micros/user_address_space.h
kernel/memory/user_address_space_internal.h
kernel/tty/tty_handoff_runtime.h
kernel/vm/vm_handoff_core.h
kernel/vm/vm_handoff_runtime.h
```

Each contract contains only `comparison: file-bytes-sha256` and `expected`.
Construct the expected complete header with fixed `extended_header()` from
#221. Hash its UTF-8 bytes without compacting: MEM04's actual comparison is
byte equality, unlike MEM03's compact-header clause.

Retain the exact outer guard, private TTY include and two walker signature
adaptations. This names an existing extension, not a generic header policy.

## Exact dependent handoff file: one

Use:

```text
MEM04/dependent-file/kernel/memory/user_address_space_handoff.c
```

The contract has only `comparison: file-bytes-sha256` and `expected`, the
SHA256 of fixed `extend_handoff_preflight(original)` UTF-8 bytes.
That policy makes only the two independently specified STATE assignments.

The guard checks this complete file and returns before regular function
processing. Do not manufacture function, definition or skeleton records for
this branch. The file is not a compiled native input: the ordinary
`check_native_products()` dependency check and author envelope invoke its
existing source guard explicitly. No prior MEM03 retirement is duplicated.

## Fixed native inputs: 198

Use `MEM04/native-input/<physical-path>`.
Membership is the fixed generator's 56 C members plus 156 headers under
`arch/`, `include/` and `kernel/` at #221. Subtract the fourteen members also
in the MEM04 production set: nine C files and five headers. The remainder
is exactly **47 C files and 151 headers**.

Each contract contains only `comparison: file-bytes-sha256` and `expected`,
the original complete bytes' SHA256.

Unlike MEM03, the MEM04 generator calls `source_bytes()` for every current
input, and that function invokes the source guard for both C and headers.
The generator's additional mode and stable-read equality is not a second
fixed-source comparison. Both generation and the ordinary four-product
gate use this same clause through `source_bundle()`. Do not add a duplicate
generator assertion owner or claim an absent consumer split.

## Current observation shapes: 33

Use:

```text
MEM04/observation/<physical-C-path>/<function-name>
```

Enumerate only live current comparisons in fixed `observation_sites()`.
For each regular C owner compiled in `NATIVE_SOURCE_MEMBERS`, select the
fixed `NATIVE_FUNCTION_SUBSETS` or its complete current definition set,
including the one explicit VM-runtime helper addition. Intersect with the
fixed added/mutable function names. This yields exactly 33 functions.

Each contract has exactly `comparison`, `automatic` and `explicit`.
`comparison` is `current-observation-shape`.

- `automatic` is the exact ordered tuple from fixed
  `SOURCE_PROJECTION["current_automatic_primitives"].get(name, ())`.
  Preserve each mode, channel, kind, normalized fragment and compound/
  occurrence tuple exactly as the existing comparison observes it.
- `explicit` is the exact ordered tuple from fixed
  `SOURCE_PROJECTION["current_extra_primitives"].get(name, ())`, retaining
  each identifier, mode, channel, kind, fragment and region tuple.

Five automatic inventories are nonempty; the other 28 empty comparisons
still reject newly introduced observed work and must not disappear.
Four functions have five explicit sites.
Do not invent automatic identifiers omitted by the existing equality.

These records name source-dependent shape and anchor expectations.
The shared lexer, compound resolution, unique occurrence, valid comparison,
counter dimension/placement rules, actual observation, passive inverse and
independent work bounds remain mandatory. No baseline/reference source
observation is retired by this metadata addition.

## Conservation, failure and future use

The complete current catalog becomes 5,259 facts in twenty-one families.
Preserve all 4,782 prior records, twenty fingerprints, six committed claims
and 103 retired keys. Advance only explicit current totals and membership;
never filter an old complete comparison to conceal new or unknown rows.

Reject incomplete/extra/duplicate declarations or rows, executable data,
unknown scopes/owners/subjects, borrowed functions, changed references or
comparison semantics, wrong path/consumer membership and a record without
an actual existing assertion. There is no aggregate fallback or current-tree
discovery in the literal owner.

This prerequisite installs no selector, journal, waiver or retirement.
A later correction must name every affected function/file/observation key,
preserve unrelated clauses and all independent policy, bind real current
source to new observations and complete actual Red/Green/recertification.
Compiling historical bodies as current is not an inverse.

## Historical catalog and scaffold boundaries

The original MEM04 authority compares the full non-MEM04 catalog with its
4,774-record predecessor digest. Its historical test also compares that
family map and expects exactly eight additional MEM04 records.
Those are historical obligations, not complete-current cardinality rules.
Adding the new family must not make valid committed MEM04 authority fail.

Permit only this bounded adaptation in existing
`tests/host/selected_address_space_authority.py`:

1. Materialize and validate the **complete current inventory** through the
   unchanged inventory rules. Every currently registered family, including
   the complete EV01-C06 addition, remains validated; undeclared or malformed
   current facts/families fail before a historical projection is used.
2. Read the fixed #227 inventory's `DECLARED_FAMILY_FACT_DIGESTS` through
   existing fixed-Git and checked literal helpers. This is the exact
   nineteen-family predecessor register, not a current-file discovery or
   a caller-supplied exclusion list.
3. Require all nineteen original families and their original fingerprints
   in the validated current catalog. Positively select their complete
   records and require the unchanged 4,774 count and
   `SOURCE_PROJECTION["predecessor_facts_sha256"]` value.
4. Keep the original 33 affected records, their digest, closure, dependency,
   commands and committed claim checks unchanged. Pass the original full
   current inventory, never this projected record tuple, to transition
   validation and ordinary current consumers.

The projection does not license unregistered future families. Future
additions still require the existing closed declaration/materialization,
complete-current validation and reviewed authority. The fixed historical
register is never extended or rehashed to conceal a predecessor change.
No new projection framework, selector, journal or configurable exception
is introduced.

Update the existing historical comparison in
`tests/host/test_selected_address_space.py` consistently. Its original
predecessor/affected digests and fingerprints remain unchanged; its
eight-record check concerns only the original MEM04 family.
Independent current-catalog tests in `test_evidence_authority.py` still
require every one of the 5,259 records, exact equality with all 4,782 frozen
predecessors and the independent 477-record addition. A historical view
must never be reported as a complete current comparison.

The same existing MEM04 test module calls the author-only
`validate_scaffold()` to reject changed stack inputs. That predicate
correctly requires MEM04's original registration-file bytes, so it must not
be relaxed for the later metadata outcome. For this historical negative
test only, supply the exact #228 bytes for all seven fixed
`SOURCE_PROJECTION["registration_paths"]` through a bounded fixture.
Do not derive expected bytes by stripping the current extension.
First require the unmodified historical fixture to pass; then mutate each
of the three stack inputs and require its specific stack-input rejection.
Keep current ordinary-file and other source checks real outside that
fixed registration overlay. Current expanded registration is verified
separately by the complete-catalog tests above.

Required negatives include missing/changed predecessor facts or family
fingerprints, invalid/undeclared current additions, and historical scaffold
changes that fail at a different boundary. Journal-free current authority
must succeed with the new catalog, not borrow an author selector.

## Implementation boundary and acceptance

After separate design merge, change only the new literal declaration,
its closed materialization/fingerprint in existing
`tests/host/evidence_authority_inventory.py`, focused regressions/current
totals in existing `tests/host/test_evidence_authority.py`, the bounded
historical catalog check in existing
`tests/host/selected_address_space_authority.py`, historical comparison/
scaffold regressions in existing
`tests/host/test_selected_address_space.py`, and directly related documentation.

Leave source guards, native generation, fixtures, counters, shared parsers,
transition/checked-view logic, recipes, workflows and production untouched.
The historical test overlay above is the only fixture adaptation; it does
not alter a runtime/native corpus or production scaffold predicate.

Demonstrate actual missing-identity Red for fixed destruction source,
dependent release body, current header, whole handoff file and current
observation clauses. First prove their existing guards reject the relevant
in-memory mutation. For observation coverage, changing the selected PTE
subscript from `index` to `(index)` retains the function signature/call set
but fails the existing primitive/compound inventory. Do not let the earlier
function guard masquerade as this distinct failure.

Green requires complete independently frozen record equality, all prior
conservation, exact consumers, normalization fidelity and malformed
schema/path/value cases. Exercise narrow synthetic EV01 closure with shared
policy disjoint and actual subject/declaration overlap rejected.

Focused iteration after implementation is:

```bash
"${MICROS_PYTHON}" -E -S -B tools/run_host_tests.py --test test_evidence_authority --test test_selected_address_space
```

The existing owned runner selects the same complete module case inventory
while supplying ADR-0105's checked source view and live per-test progress.
Direct unscoped discovery must not repeatedly reconstruct authority for this
multi-module iteration. No test or closing-input check is removed.

Before independent first-commit review run:

```bash
"${MICROS_PYTHON}" -E -S -B tools/validation_plan.py --tier full --execute --producer
```

Retain all fifty commands, 44 CTests, complete Python discovery, forty QEMU
workflows, four standalone-image workflows, 44 static configurations,
113 ELFs, ten observed scopes, blocked B13 and the three current reusable
profiles. Fast membership remains unchanged.

Bind exact HEAD/tree/results to a clean staged candidate with no untracked
task files. Publish only identical reviewed/committed/remote/preview/squash
content, verify all six prior authorities without journals, and clean
completed refs. Only then resume MEM05 design; EV01-C06 closes no runtime
finding.

## Implementation map

The one new declaration contains only the two permitted literal assignments.
Before any declaration, extractor or test edit, the author independently
retained all 4,782 old records, twenty fingerprints, six claims and
103 retired keys, and froze all 477 expected rows and complete facts from
the fixed policy/runtime. The new family fingerprint is:

```text
eae7b3d815f8f239094921fe2cd97b2508ada96b0e53eff394f84a9359477f88
```

The existing inventory owner checks the literal-only schema, scope/type/
consumer mapping, exact cardinalities and complete frozen fingerprint.
Subjects and assertion owners must remain ordinary unlinked files; their
current contents cannot replace a fixed expectation.

Existing inventory regressions independently reconstruct the complete
expected records from fixed Git policy and runtime, compare all fields and
predecessors, distinguish raw/compact/byte comparisons, and exercise
malformed declarations, reference/value drift, path ownership and synthetic
closure overlap. Seven actual coverage failures followed the original
guards' rejections before registration; the observation case passed its
function guard before failing its distinct shape check.

The existing MEM04 authority uses `historical_predecessor_records()` only
after complete current-inventory validation. It selects the fixed
nineteen-family register and retains the old count/digest checks. Current
transition validation still receives all 5,259 records.
Historical regression inputs use the exact seven #228 registration files,
prove the unmodified positive fixture, then reject each changed stack input.
Current-catalog negatives reject invalid additions and rebaselined
predecessors rather than hiding them in that historical view.

Complete direct comparison with the pre-edit freeze preserves every old
record/fingerprint/claim/retirement and matches every new fact.
Only the five specified executable owners change. Production, source
guards, native generation, observations, collector, stack, build and
transition/view policy remain unchanged. The full current author gate and
independent implementation review remain required before publication.

Implementation #230 has completed those requirements and merged as
`5748ec20dcdb568a5ccfca2eccfcda09c6dd3f8c`, with exact reviewed and squash
tree `21b1b87ca2a5053d2d909d84cfd3507499949fd6`.
All fifty commands, same-run receipts, complete current stack coverage,
independent review, journal-free committed/main checks and protected
completed-ref cleanup passed.
The resumed MEM05 study found the separate
[MEM03 observation prerequisite](../../architecture/selected-ownership-observation-authority.md).
It does not change or rebaseline this 477-record family.
