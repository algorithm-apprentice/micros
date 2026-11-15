"""Current PM probe and loop placement, independent of the work bounds."""

from tests.host.c_source_records import function_records, tokens
from tests.host.native_observations import bind_sites, declarations, direct_calls
from tests.host.work_count_lexical import (
    compound_layout, enclosing_regions, matches_at, matching_tokens, positional_tokens, region_header,
)


TABLE_FIELDS = frozenset((
    "records", "endpoint_owners", "processes", "threads", "harts", "endpoints", "profiles",
    "mappings", "entries", "participants", "process_frames", "ready_head", "ready_tail",
    "binding_slots", "bindings", "grants",
))
INDEX_FIELDS = frozenset(("endpoint_owners", "participants", "process_frames", "binding_slots"))
PM_TABLE_FIELDS = frozenset(("records", "endpoint_owners"))
AUDITS = frozenset((
    "micros_pm_table_validate", "micros_pm_control_state_validate_objects",
    "micros_pm_control_runtime_validate_reservation", "micros_kernel_objects_validate",
    "micros_scheduler_core_validate", "micros_endpoint_registry_validate_objects",
    "micros_vm_handoff_state_validate", "micros_grant_registry_validate",
))
METADATA = "micros_pm_control_state_validate"
KERNEL_SELECTOR = "micros_pm_control_reserve_preflight"
WAIT_SELECTOR = "find_first_matching_zombie"
KERNEL_SCANS = frozenset((KERNEL_SELECTOR, "select_prepare_thread", "resolve_sole_application_thread"))
MOVEMENT_HELPERS = {
    "kernel/pm/pm_control_core.c": {
        "micros_pm_control_copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "core_copy"),
        "micros_pm_control_clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "core_clear"),
    },
    "kernel/pm/pm_control_syscall_core.c": {
        "copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "output_copy"),
    },
    "kernel/pm/pm_control_runtime.c": {
        "clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "runtime_clear"),
    },
    "servers/pm/pm_common.c": {
        "pm_common_zero_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "common_clear"),
    },
    "servers/pm/pm_service_fixture.c": {
        "pm_service_clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "service_clear"),
        "pm_service_copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "service_copy"),
        "pm_service_fill_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "service_fill"),
    },
}
SNAPSHOT_SOURCE = "servers/pm/pm_coordinator.c"
SNAPSHOT_FUNCTION = "pm_coordinator_prepare_snapshot"


def validate_movement_helper(record, unit):
    parameters = tuple(tokens(part)[-1] for part in record.signature.split("(", 1)[1].rsplit(")", 1)[0].split(","))
    if unit == "COPY_UNIT" and len(parameters) == 3:
        provider, arguments = "micros_runtime_memcpy", parameters
    elif unit == "CLEAR_UNIT" and len(parameters) == 2:
        provider, arguments = "micros_runtime_memset", (parameters[0], "0", parameters[1])
    elif unit == "CLEAR_UNIT" and len(parameters) == 3 and record.name == "pm_service_fill_bytes":
        provider, arguments = "micros_runtime_memset", (parameters[0], parameters[2], parameters[1])
    else:
        raise ValueError("PM04 movement helper changed its argument contract")
    if tokens(record.body) != tokens("(void)" + provider + "(" + ", ".join(arguments) + ");"):
        raise ValueError("PM04 movement helper must delegate its exact arguments once")


def validate_snapshot_movement(record):
    values = tokens(record.body)
    fragments = (
        "micros_spawn_request_decode(bytes, size, &request)",
        "micros_spawn_stack_layout_plan(&request, layout)",
        "if (bytes != coordinator->request_bytes) {"
        "(void)micros_runtime_memcpy(coordinator->request_bytes, bytes, size); }",
        "pm_common_zero_bytes(&coordinator->request_bytes[size], sizeof(coordinator->request_bytes) - size);",
    )
    positions = tuple(tuple(matches_at(values, tokens(fragment), 0, len(values))) for fragment in fragments)
    if (any(len(matches) != 1 for matches in positions)
        or tuple(matches[0] for matches in positions) != tuple(sorted(matches[0] for matches in positions))
        or direct_calls(record.body) != tuple(sorted((
            "micros_spawn_request_decode", "micros_spawn_stack_layout_plan",
            "micros_runtime_memcpy", "pm_common_zero_bytes",
        )))):
        raise ValueError("PM04 snapshot lost its validated, non-self, exact-extent movement order")


def source_owner(path):
    if path == "lib/runtime/memory.c":
        return "RUNTIME"
    if path.startswith("kernel/"):
        return {"pm": "KERNEL_PM", "objects": "KERNEL_OBJECTS", "scheduler": "KERNEL_SCHEDULER",
                "endpoint": "KERNEL_ENDPOINT", "vm": "KERNEL_VM", "grant": "KERNEL_GRANT",
                "boot": "KERNEL_BOOT"}[path.split("/")[1]]
    return "LIB_SPAWN" if path.startswith("lib/") else "PM_SERVICE"


def loop_kind(name):
    return "RANGE_VISIT" if name in KERNEL_SCANS or name == WAIT_SELECTOR else "COMPARISON"


def table_fields(path):
    return TABLE_FIELDS if path.startswith("kernel/") else PM_TABLE_FIELDS


def validate_native_sites(root, path, text):
    from tests.host.selected_pm_evidence import NATIVE_SUBSETS

    records = function_records(text)
    if path in NATIVE_SUBSETS:
        records = {name: records[name] for name in NATIVE_SUBSETS[path]}
    declared = declarations(root)["families"]["PM01"]["sites"].get(path, {})
    if declared.keys() != records.keys():
        raise ValueError("PM01 declarations omit a compiled function: " + path)
    if path == "lib/runtime/memory.c":
        from tests.host.runtime_memory_evidence import validate_green_source

        if any(declared.values()):
            raise ValueError("PM04 cannot double-count the existing memory provider")
        validate_green_source(text)
        return
    for name, record in records.items():
        if name in MOVEMENT_HELPERS.get(path, {}):
            validate_movement_helper(record, MOVEMENT_HELPERS[path][name][0])
        if (path, name) == (SNAPSHOT_SOURCE, SNAPSHOT_FUNCTION):
            validate_snapshot_movement(record)
        if declared[name] and (
            name in MOVEMENT_HELPERS.get(path, {}) or (path, name) == (SNAPSHOT_SOURCE, SNAPSHOT_FUNCTION)
        ):
            raise ValueError("PM04 delegated movement gained an estimated wrapper observation")
        if any(tuple(channels) != ("work",) for channels, _ in declared[name]):
            raise ValueError("PM01 primitive has a foreign observation channel")
        sites = tuple(site for _, site in declared[name])
        bound = bind_sites(record.body, sites)
        if sum(site[3] == "COMPLETE_VALIDATOR_CALL" for site in sites) != (name in AUDITS):
            raise ValueError("PM01 complete diagnostic lost its entry observation: " + name)
        if sum(site[1] == "insert" and site[3] == "INDEX_PROBE" and site[5] == "entry"
               and not site[7] for site in sites) != (name == METADATA):
            raise ValueError("PM03 scalar metadata lost its entry observation: " + name)
        positions = positional_tokens(record.body)
        values = tuple(item.value for item in positions)
        stacks, closings = compound_layout(values)
        for index, value in enumerate(values):
            if value == "{":
                first = region_header(values, index)
                if values[first] in ("for", "while"):
                    scope = enclosing_regions(values, stacks, closings, (*stacks[index], index))
                    kind = loop_kind(name)
                    if sum(site[1] == "insert" and site[3] == kind and site[5] == "entry"
                           and site[7] == scope for site in sites) != 1:
                        raise ValueError("PM01 loop lost its executing primitive: " + name)
            if value not in table_fields(path) or not index or values[index - 1] not in (".", "->"):
                continue
            if values[index + 1:index + 2] != ("[",):
                if not path.startswith("kernel/"):
                    raise ValueError("PM01 table array has an unmeasured alias: " + name)
                continue
            end = matching_tokens(values, index + 1)
            extent = (positions[index + 2].start, positions[end - 1].end)
            kind = "INDEX_PROBE" if value in INDEX_FIELDS else "RECORD_VISIT"
            if sum(site[1] == "wrap" and site[3] == kind and observation[5:7] == extent
                   for site, observation in zip(sites, bound, strict=True)) != 1:
                raise ValueError("PM01 table/index access lost its executing probe: " + name)
