"""Current TTY source/primitive qualification, separate from expected behavior."""

from tests.host.c_source_records import function_records
from tests.host.native_observations import bind_sites, declarations
from tests.host.work_count_lexical import (
    compound_layout, enclosing_regions, matching_tokens, positional_tokens, region_header,
)


AUDITS = frozenset(("micros_tty_state_validate", "micros_tty_service_validate", "micros_tty_uart_validate"))
ARRAYS = frozenset(("input", "echo", "read_staging", "write", "raw_input", "output"))


def validate_native_sites(root, path, text):
    from tests.host.selected_tty_evidence import NATIVE_SUBSETS

    records = function_records(text)
    if path in NATIVE_SUBSETS:
        records = {name: records[name] for name in NATIVE_SUBSETS[path]}
    declared = declarations(root)["families"]["TTY01"]["sites"].get(path, {})
    if declared.keys() != records.keys():
        raise ValueError("TTY01 declarations omit a compiled function: " + path)
    for name, record in records.items():
        if any(tuple(channels) != ("work",) for channels, _ in declared[name]):
            raise ValueError("TTY01 primitive belongs to another observation channel")
        sites = tuple(site for _, site in declared[name])
        bound = bind_sites(record.body, sites)
        if any(site[2] != "TTY_SERVICE" or type(site[4]) is not int or site[4] != 1 for site in sites):
            raise ValueError("TTY01 primitive changed its actual owner or unit")
        if sum(site[3] == "COMPLETE_VALIDATOR_CALL" for site in sites) != (name in AUDITS):
            raise ValueError("TTY01 complete diagnostic lost its entry observation")
        for site in sites:
            if site[3] == "COMPLETE_VALIDATOR_CALL" and (
                site[1] != "insert" or site[5:] != ("entry", "", (), 0, 0)
            ):
                raise ValueError("TTY01 complete diagnostic observation left its entry")
        expected_count = int(name in AUDITS)
        positions = positional_tokens(record.body)
        values = tuple(item.value for item in positions)
        stacks, closings = compound_layout(values)
        for index, value in enumerate(values):
            if value == "{" and values[region_header(values, index)] in ("for", "while"):
                expected_count += 1
                scope = enclosing_regions(values, stacks, closings, (*stacks[index], index))
                if sum(site[1] == "insert" and site[3] == "RANGE_VISIT"
                       and site[5:8] == ("entry", "", scope) and site[8:] == (0, 0) for site in sites) != 1:
                    raise ValueError("TTY01 loop lost its executing range observation: " + name)
            if value not in ARRAYS or index == 0 or values[index - 1] not in (".", "->"):
                continue
            if values[index + 1:index + 2] != ("[",):
                continue
            end = matching_tokens(values, index + 1)
            expected_count += 1
            extent = positions[index + 2].start, positions[end - 1].end
            kind = "RECORD_VISIT" if value == "input" else "INDEX_PROBE"
            if sum(site[1] == "wrap" and site[3] == kind and site[5] == "value" and observation[5:7] == extent
                   for site, observation in zip(sites, bound, strict=True)) != 1:
                raise ValueError("TTY01 array access lost its selected primitive: " + name)
        if len(sites) != expected_count:
            raise ValueError("TTY01 contains an observation without an actual primitive: " + name)
