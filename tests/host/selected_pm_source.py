"""Current PM probe and loop placement, independent of the work bounds."""

from tests.host.c_source_records import function_records
from tests.host.native_observations import bind_sites, declarations
from tests.host.work_count_lexical import (
    compound_layout, enclosing_regions, matching_tokens, positional_tokens, region_header,
)


TABLE_FIELDS = frozenset(("records", "endpoint_owners"))
AUDITS = frozenset((
    "micros_pm_table_validate", "micros_pm_control_state_validate",
    "micros_pm_control_state_validate_objects",
))
KERNEL_SELECTOR = "micros_pm_control_reserve_preflight"
WAIT_SELECTOR = "find_first_matching_zombie"


def validate_native_sites(root, path, text):
    records = function_records(text)
    declared = declarations(root)["families"]["PM01"]["sites"].get(path, {})
    if declared.keys() != records.keys():
        raise ValueError("PM01 declarations omit a compiled function: " + path)
    for name, record in records.items():
        if any(tuple(channels) != ("work",) for channels, _ in declared[name]):
            raise ValueError("PM01 primitive has a foreign observation channel")
        sites = tuple(site for _, site in declared[name])
        bound = bind_sites(record.body, sites)
        if sum(site[3] == "COMPLETE_VALIDATOR_CALL" for site in sites) != (name in AUDITS):
            raise ValueError("PM01 complete diagnostic lost its entry observation: " + name)
        positions = positional_tokens(record.body)
        values = tuple(item.value for item in positions)
        stacks, closings = compound_layout(values)
        for index, value in enumerate(values):
            if value == "{":
                first = region_header(values, index)
                if values[first] in ("for", "while"):
                    scope = enclosing_regions(values, stacks, closings, (*stacks[index], index))
                    kind = ("INDEX_PROBE" if name == KERNEL_SELECTOR
                            else "RANGE_VISIT" if name == WAIT_SELECTOR else "COMPARISON")
                    if sum(site[1] == "insert" and site[3] == kind and site[5] == "entry"
                           and site[7] == scope for site in sites) != 1:
                        raise ValueError("PM01 loop lost its executing primitive: " + name)
            if value not in TABLE_FIELDS or not index or values[index - 1] not in (".", "->"):
                continue
            if values[index + 1:index + 2] != ("[",):
                raise ValueError("PM01 table array has an unmeasured alias: " + name)
            end = matching_tokens(values, index + 1)
            extent = (positions[index + 2].start, positions[end - 1].end)
            kind = "RECORD_VISIT" if value == "records" else "INDEX_PROBE"
            if sum(site[1] == "wrap" and site[3] == kind and observation[5:7] == extent
                   for site, observation in zip(sites, bound, strict=True)) != 1:
                raise ValueError("PM01 table/index access lost its executing probe: " + name)
