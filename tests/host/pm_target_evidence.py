"""Actual PM call closure and shared movement from the existing successful guests."""

import hashlib
import os
from pathlib import Path
import shlex

from tests.host.c_source_records import function_records, tokens
from tests.host.runtime_memory_evidence import runtime_compile_commands, validate_green_source, wide_data_transfers
from tests.host.selected_pm_source import (
    MOVEMENT_HELPERS, SNAPSHOT_FUNCTION, SNAPSHOT_SOURCE, validate_movement_helper, validate_snapshot_movement,
)
from tools.stack_artifact_files import read_regular
from tools.stack_bound_bindings import (
    anchored_function, group_provider_targets, parameter_names,
    configured_callback_flags, require_callback_type_scope, source_callback_occurrences,
)
from tools.stack_bound_callback_contracts import GROUPS
from tools.stack_bound_callbacks import require_callback_argument
from tools.stack_bound_collect import compiler_dependencies, image_map_text
from tools.stack_bound_flow import function_flow, reachable_instructions
from tools.stack_bound_link import text_owners
from tools.stack_bound_machine import is_return
from tools.stack_bound_manifest import owned_artifact
from tools.stack_bound_objects import function_symbols, load_object
from tools.stack_bound_relocations import verify_linked_object
from tools.stack_bound_types import FunctionKey
from tools.user_elf_parse import load_elf
from tools.validation_context import compiler_version, target_compiler, validate_environment
from tools.validation_inputs import _file_identity, _run


IMAGE = "bootstrap/micros-pm-service.elf"
VARIANT = "riscv64-elf-spawn-test"
ROOTS = (
    ("servers/pm/pm_service_requests.c", "pm_service_serve_request"),
    ("servers/pm/pm_coordinator.c", "micros_pm_coordinator_spawn_init"),
)
AUDIT = ("servers/pm/pm_validation.c", "micros_pm_table_validate")
KERNEL_VARIANTS = ("riscv64-pm-service-test", "riscv64-elf-spawn-test")
SERVICE_MOVEMENT_VARIANT = "riscv64-pm-service-test"
KERNEL_ROOT = ("kernel/pm/pm_control_syscall.c", "micros_pm_control_handle_captured_user_ecall")
KERNEL_AUDITS = frozenset((
    "micros_bootstrap_runtime_validate", "micros_bootstrap_control_validate",
    "micros_vm_handoff_runtime_validate", "micros_vm_handoff_state_validate",
    "micros_pm_control_runtime_validate", "micros_pm_control_runtime_validate_reservation",
    "micros_pm_control_state_validate_objects", "micros_grant_runtime_validate",
    "micros_grant_registry_validate", "micros_kernel_objects_validate",
    "micros_kernel_objects_validate_base", "micros_scheduler_core_validate",
    "micros_endpoint_registry_validate", "micros_endpoint_registry_validate_objects",
    "micros_frame_ownership_validate", "micros_frame_ownership_validate_active",
    "micros_frame_ownership_runtime_validate",
    "micros_user_address_space_validate", "micros_user_address_space_validate_locked",
    "micros_user_address_space_validate_all_process_roots_locked",
))
FATAL_ENTRIES = {
    ("kernel/pm/pm_control_syscall_runtime.c", "micros_pm_control_syscall_fail"):
        "3bd27b43ab95f012a64c1faa635459831cb498c8be5f4c60fdb4da3a665e0017",
    ("kernel/pm/pm_control_syscall_runtime.c", "micros_pm_control_syscall_panic"):
        "2f2aad9f078232e8ce685f60b82da3808327ba6ca2f0d60e575e276085d6a6d2",
    ("kernel/memory/user_address_space_runtime.c", "micros_user_address_space_panic_invariant"):
        "eb3075fdcf17598a3fe52cce4ee979d5404407bbe8f4f0b86f32c33cc0fe785c",
}


def target_objects(root, directory, commands, owners, compiler):
    selected = {}
    for row in commands:
        source, output = Path(row["file"]), Path(row["output"])
        source = source if source.is_absolute() else directory / source
        output = output if output.is_absolute() else directory / output
        if not output.is_relative_to(directory) or str(output.relative_to(directory)) not in owners:
            continue
        if not source.is_relative_to(root) or source.suffix not in (".c", ".S"):
            raise ValueError("PM01 image has an unowned source")
        source = owned_artifact(root, str(source.relative_to(root)))
        output = owned_artifact(directory, str(output.relative_to(directory)))
        arguments = tuple(shlex.split(row["command"]))
        if (Path(row["directory"]).resolve() != directory or not arguments or arguments[0] != compiler
            or arguments.count("-c") != 1 or arguments.count("-o") != 1
            or max(arguments.index("-c"), arguments.index("-o")) + 1 >= len(arguments)
            or any(value.startswith("@") for value in arguments)):
            raise ValueError("PM01 image has a foreign or incomplete compiler command")
        operands = []
        for flag in ("-c", "-o"):
            operand = Path(arguments[arguments.index(flag) + 1])
            operands.append(operand if operand.is_absolute() else directory / operand)
        if tuple(operands) != (source, output):
            raise ValueError("PM01 source/output operands disagree with the actual linked owner")
        relative = str(output.relative_to(directory))
        if relative in selected:
            raise ValueError("PM01 linked object has duplicate compiler ownership")
        selected[relative] = (str(source.relative_to(root)), output)
    if selected.keys() != owners:
        raise ValueError("PM01 image lacks its complete compiler/object ownership")
    return selected


def forbidden_path(graph, roots, forbidden):
    for root in roots:
        ready, visited = [(root, (root,))], set()
        while ready:
            node, path = ready.pop()
            if node == forbidden:
                return path
            if node in visited:
                continue
            visited.add(node)
            if node not in graph:
                raise ValueError("PM01 call closure has an unresolved target")
            ready.extend((target, (*path, target)) for target in graph[node])
    return ()


def require_rooted_path(graph, roots, forbidden, path):
    if (not path or path[0] not in roots or path[-1] not in forbidden
        or any(target not in graph.get(source, ()) for source, target in zip(path, path[1:]))):
        raise ValueError("PM target counterexample is not a complete rooted call path")


def qualified_fatal_entry(root, key, flow):
    expected = FATAL_ENTRIES.get((key.translation_unit, key.symbol))
    if expected is None:
        return False
    text = read_regular(owned_artifact(Path(root), key.translation_unit))[0].decode()
    record = function_records(text).get(key.symbol)
    if (record is None or "_Noreturn" not in tokens(record.signature)
        or hashlib.sha256(" ".join(tokens(record.signature + "{" + record.body + "}")).encode()).hexdigest()
            != expected):
        raise ValueError("PM03 fatal work cut lost its current source qualification")
    for offset in reachable_instructions(flow):
        width, word = flow.instructions[offset]
        if is_return(width, word) or (width == 4 and word in (0x10200073, 0x30200073)):
            raise ValueError("PM03 fatal work cut has a returning machine path")
    return True


def require_target_movement(root, variant, image_name, objects, functions, image):
    memory = "lib/runtime/memory.c"
    kernel = image_name == "kernel/micros.elf"
    conditional = ("pm_service_copy_bytes", "pm_service_fill_bytes")
    for name in ("micros_runtime_memcpy", "micros_runtime_memset"):
        if sum(symbol.name == name and symbol.section_index != 0 for symbol in image.symbols) != 1:
            raise ValueError("PM04 image lacks its unique shared memory provider")
    if (memory not in objects or any(symbol.name.startswith("micros_test_work_") for symbol in objects[memory].symbols)
        or kernel and any(symbol.name in ("memcpy", "memset") for symbol in image.symbols)):
        raise ValueError("PM04 image has a foreign or observed memory provider")
    validate_green_source(read_regular(root / memory)[0].decode())
    helpers = 0
    for source, names in MOVEMENT_HELPERS.items():
        if source.startswith("kernel/") != kernel:
            continue
        records = function_records(read_regular(root / source)[0].decode())
        for name, (unit, _, _) in names.items():
            key = FunctionKey(variant, image_name, source, name)
            if name in conditional and variant != SERVICE_MOVEMENT_VARIANT:
                if key in functions:
                    raise ValueError("PM04 ordinary PM image gained a conditional test mover")
                continue
            if key not in functions:
                raise ValueError("PM04 mover is absent from its actual linked owner: " + source + "/" + name)
            obj, symbol = functions[key]
            flow = function_flow(obj, symbol)
            provider = "micros_runtime_memcpy" if unit == "COPY_UNIT" else "micros_runtime_memset"
            if (len(flow.calls) != 1 or flow.calls[0].target_symbol != provider
                or flow.calls[0].offset not in reachable_instructions(flow)):
                raise ValueError("PM04 actual byte mover lacks its delegated-word edge: " + source + "/" + name)
            validate_movement_helper(records[name], unit)
            helpers += 1
    if not kernel:
        key = FunctionKey(variant, image_name, SNAPSHOT_SOURCE, SNAPSHOT_FUNCTION)
        if key not in functions:
            raise ValueError("PM04 snapshot lost its actual linked owner")
        obj, symbol = functions[key]
        flow = function_flow(obj, symbol)
        copies = [call for call in flow.calls if call.target_symbol == "micros_runtime_memcpy"]
        if len(copies) != 1 or copies[0].offset not in reachable_instructions(flow):
            raise ValueError("PM04 actual snapshot lacks its unique delegated-word edge")
        validate_snapshot_movement(function_records(read_regular(root / SNAPSHOT_SOURCE)[0].decode())[SNAPSHOT_FUNCTION])
        helpers += 1
    transfers = {}
    for operation, name in (("copy", "micros_runtime_memcpy"), ("fill", "micros_runtime_memset")):
        key = FunctionKey(variant, image_name, memory, name)
        if key not in functions:
            raise ValueError("PM04 wide primitive left its actual linked provider")
        transfers[operation] = wide_data_transfers(*functions[key], operation)
    return {"helpers": helpers, "wide_transfers": transfers}


def check_target_product(root, *, kernel_variant=None, service_variant=None):
    if kernel_variant is not None and kernel_variant not in KERNEL_VARIANTS:
        raise ValueError("PM03 kernel evidence has an unowned configuration")
    if service_variant is not None and (service_variant != SERVICE_MOVEMENT_VARIANT or kernel_variant is not None):
        raise ValueError("PM04 service movement has an unowned configuration")
    movement_only = service_variant is not None
    variant = service_variant if movement_only else VARIANT if kernel_variant is None else kernel_variant
    image_name = IMAGE if kernel_variant is None else "kernel/micros.elf"
    root_specs = () if movement_only else ROOTS if kernel_variant is None else (KERNEL_ROOT,)
    root = Path(root).resolve()
    directory = owned_artifact(root, "build/" + variant)
    validate_environment(dict(os.environ), target=True)
    compiler = target_compiler(dict(os.environ))
    compiler_identity = _file_identity(compiler.resolve())
    version = _run((str(compiler), "--version")).decode()
    compiler_version(version, target=True)
    image_path = owned_artifact(directory, image_name)
    raw, image_identity = read_regular(image_path)
    image = load_elf(image_path)
    if image.data != raw:
        raise ValueError("PM01 image changed before call-closure proof")
    map_text = image_map_text(directory, image_name)
    commands = runtime_compile_commands(directory)
    owners = {name for name, _ in text_owners(map_text)}
    selected = target_objects(root, directory, commands, owners, str(compiler))
    dependencies = compiler_dependencies(directory, tuple(selected))
    if dependencies.keys() != selected.keys():
        raise ValueError("PM01 image lacks current compiler dependencies")
    headers = {
        str(path.relative_to(root))
        for relative in selected for path in dependencies[relative]
        if path.is_relative_to(root) and path.suffix == ".h"
    }
    inputs = {name: read_regular(owned_artifact(root, name))[1]
              for name in {"CMakeLists.txt", *(source for source, _ in selected.values()), *headers}}
    cache_identity = read_regular(directory / "CMakeCache.txt")[1]
    flags = configured_callback_flags(directory)
    objects, object_identities, functions, globals_by_name = {}, {}, {}, {}
    for relative, (source, output) in selected.items():
        raw, object_identities[relative] = read_regular(output)
        obj = load_object(output)
        if obj.data != raw:
            raise ValueError("PM01 object changed before linked proof")
        retained = verify_linked_object(obj, relative, image, map_text)
        objects[source] = obj
        for name, symbol in function_symbols(obj).items():
            if symbol.section_index not in retained:
                continue
            key = FunctionKey(variant, image_name, source, name)
            if key in functions:
                raise ValueError("PM01 function has duplicate source ownership")
            functions[key] = (obj, symbol)
            if symbol.binding:
                if name in globals_by_name:
                    raise ValueError("PM01 image has an ambiguous global function")
                globals_by_name[name] = key
    roots = tuple(FunctionKey(variant, image_name, *row) for row in root_specs)
    audit = (FunctionKey(variant, image_name, *AUDIT) if kernel_variant is None else
             FunctionKey(variant, image_name, "kernel/pm/pm_control_runtime.c", "micros_pm_control_runtime_validate"))
    if not movement_only and any(key not in functions for key in (*roots, audit)):
        raise ValueError("PM01 image lost an ordinary entry or complete diagnostic")
    forbidden = frozenset((audit,)) if kernel_variant is None else frozenset(
        key for key in functions if key.symbol in KERNEL_AUDITS
    )
    group_id = "pm-backend" if kernel_variant is None else "pm-translation"
    group, = (value for value in GROUPS if value.identifier == group_id)
    units = {source for source in objects if source.startswith(group.source_prefix)}
    if not movement_only:
        require_callback_type_scope(root, group, units)
    graph, ready, rejected = {}, [(key, (key,)) for key in roots], ()
    while ready:
        key, path = ready.pop()
        if key in graph:
            continue
        if key in forbidden:
            rejected = path
            break
        obj, symbol = functions[key]
        flow = function_flow(obj, symbol)
        if kernel_variant is not None and qualified_fatal_entry(root, key, flow):
            graph[key] = ()
            continue
        reachable = reachable_instructions(flow)
        indirect = tuple(call for call in flow.calls if call.target_symbol is None)
        bindings = {}
        if indirect:
            if not key.translation_unit.startswith(group.source_prefix):
                raise ValueError("PM01 image has an unqualified indirect provider")
            record = anchored_function(root, key)
            occurrences = source_callback_occurrences(record, group)
            if len(indirect) != len(occurrences):
                raise ValueError("PM01 source/machine callback occurrences disagree")
            targets = group_provider_targets(root, group, key, set(functions), flags)
            parameters = parameter_names(record.signature)
            for call, (_, carrier, member, member_path) in zip(indirect, occurrences, strict=True):
                if parameters.count(carrier.parameter) != 1:
                    raise ValueError("PM01 callback lacks its exact carrier")
                require_callback_argument(obj, symbol, call.offset, parameters.index(carrier.parameter), member_path)
                bindings[call.offset] = targets[member]
        edges = []
        for call in flow.calls:
            if call.offset not in reachable:
                continue
            if call.target_symbol is None:
                edges.extend(bindings[call.offset])
            else:
                local = FunctionKey(variant, image_name, key.translation_unit, call.target_symbol)
                target = local if local in functions else globals_by_name.get(call.target_symbol)
                if target is None:
                    raise ValueError("PM01 actual call leaves its complete linked closure: " + call.target_symbol)
                edges.append(target)
        graph[key] = tuple(edges)
        ready.extend((target, (*path, target)) for target in edges if target not in graph)
    movement, movement_error = None, None
    try:
        movement = require_target_movement(root, variant, image_name, objects, functions, image)
    except ValueError as error:
        movement_error = error
    if ({name: read_regular(owned_artifact(root, name))[1] for name in inputs} != inputs
        or {name: read_regular(output)[1] for name, (_, output) in selected.items()} != object_identities
        or read_regular(image_path)[1] != image_identity
        or image_map_text(directory, image_name) != map_text
        or runtime_compile_commands(directory) != commands
        or compiler_dependencies(directory, tuple(selected)) != dependencies
        or read_regular(directory / "CMakeCache.txt")[1] != cache_identity
        or _file_identity(compiler.resolve()) != compiler_identity
        or _run((str(compiler), "--version")).decode() != version):
        raise ValueError("PM01 source, compiler, object, map or image changed during proof")
    if rejected:
        require_rooted_path(graph, roots, forbidden, rejected)
        raise ValueError(("PM01 ordinary target reaches complete table audit: " if kernel_variant is None else
                          "PM03 ordinary operation-13 target reaches complete audit: ")
                         + " -> ".join(key.symbol for key in rejected))
    if movement_error is not None:
        raise movement_error
    return {"image": image_identity, "objects": object_identities,
            "map_sha256": hashlib.sha256(map_text.encode()).hexdigest(), "functions": len(graph),
            "movement": movement}
