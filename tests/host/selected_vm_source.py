"""Current VM primitive/site closure, separate from semantic/work expectations."""

from tests.host.c_source_records import function_records, tokens
from tests.host.native_observations import bind_sites, declarations
from tests.host.work_count_lexical import (
    compound_layout, enclosing_regions, matching_tokens, positional_tokens, region_header,
)


INDEX_FIELDS = frozenset((
    "mapping_records", "mappings", "managed_ranges", "frame_states", "free_bitmap", "free_page_cache",
    "entries", "table_frames", "data_frames", "pages", "segments", "arguments", "environment",
    "keys32", "keys64", "key_partitions",
    "owners", "handoff_targets", "allocated_bitmap", "owner_counts",
    "owner_links", "process_frames", "bitmap", "words", "positions",
    "frame_indices", "data_frame_indices", "table_frame_indices",
))
MOVEMENT_HELPERS = {
    "servers/vm/vm_core.c": {
        "vm_core_copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "copy_core"),
        "vm_core_zero_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_core"),
    },
    "servers/vm/vm_image.c": {
        "vm_image_copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "copy_image"),
        "vm_image_zero_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_image"),
    },
    "servers/vm/vm_service_protocol.c": {
        "vm_service_clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_protocol"),
    },
    "kernel/vm/vm_handoff_core.c": {
        "micros_vm_handoff_copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "copy_handoff"),
        "micros_vm_handoff_clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_handoff"),
    },
    "kernel/vm/vm_handoff_syscall_runtime.c": {
        "micros_vm_handoff_syscall_copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "copy_syscall"),
        "micros_vm_handoff_syscall_clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_syscall"),
    },
    "kernel/vm/vm_handoff_runtime.c": {
        "clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_runtime"),
    },
    "kernel/vm/vm_snapshot.c": {
        "copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "copy_snapshot"),
        "clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_snapshot"),
    },
    "kernel/vm/vm_bootstrap.c": {
        "copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "copy_bootstrap"),
        "clear_bytes": ("CLEAR_UNIT", "CLEARED_BYTE", "clear_bootstrap"),
    },
    "lib/vm/vm_boot_validate.c": {
        "vm_boot_copy_bytes": ("COPY_UNIT", "COPIED_BYTE", "copy_summary"),
    },
}


def validate_movement_helper(record, unit):
    parameters = tuple(tokens(part)[-1] for part in record.signature.split("(", 1)[1].rsplit(")", 1)[0].split(","))
    if unit == "COPY_UNIT" and len(parameters) == 3:
        provider, arguments = "micros_runtime_memcpy", parameters
    elif unit == "CLEAR_UNIT" and len(parameters) == 2:
        provider, arguments = "micros_runtime_memset", (parameters[0], "0", parameters[1])
    else:
        raise ValueError("VM05 transfer helper changed its argument contract")
    if tokens(record.body) != tokens("(void)" + provider + "(" + ", ".join(arguments) + ");"):
        raise ValueError("VM05 helper must delegate its exact original extent once")


def validate_native_sites(root, path, text):
    from tests.host.selected_vm_evidence import NATIVE_SUBSETS

    records = function_records(text)
    if path in NATIVE_SUBSETS:
        records = {name: records[name] for name in NATIVE_SUBSETS[path]}
    family = declarations(root)["families"]["VM01"]
    declared = family["sites"].get(path, {})
    if declared.keys() != records.keys():
        raise ValueError("VM01 declarations omit a compiled function: " + path)
    if path == "lib/runtime/memory.c":
        from tests.host.runtime_memory_evidence import validate_green_source

        if any(declared.values()):
            raise ValueError("VM05 cannot double-count the existing memory provider")
        validate_green_source(text)
        return
    for name, record in records.items():
        if name in MOVEMENT_HELPERS.get(path, {}):
            validate_movement_helper(record, MOVEMENT_HELPERS[path][name][0])
        if any(tuple(channels) != ("work",) for channels, _ in declared[name]):
            raise ValueError("VM01 primitive belongs to another observation channel")
        sites = tuple(site for _, site in declared[name])
        bound = bind_sites(record.body, sites)
        positions = positional_tokens(record.body)
        values = tuple(item.value for item in positions)
        stacks, closings = compound_layout(values)
        for index, value in enumerate(values):
            if value == "{":
                first = region_header(values, index)
                if values[first] in ("for", "while"):
                    scope = enclosing_regions(values, stacks, closings, (*stacks[index], index))
                    if not any(site[1] == "insert" and site[5] == "entry" and site[7] == scope for site in sites):
                        raise ValueError("VM01 loop lost its executing primitive: " + name)
            if value != "[" or index < 3 or values[index - 1] not in INDEX_FIELDS:
                continue
            if values[index - 2] not in (".", "->"):
                continue
            end = matching_tokens(values, index)
            extent = (positions[index + 1].start, positions[end - 1].end)
            if sum(site[1] == "wrap" and site[3] == "INDEX_PROBE" and observation[5:7] == extent
                   for site, observation in zip(sites, bound, strict=True)) != 1:
                raise ValueError("VM01 indexed record lost its primitive: " + name)
