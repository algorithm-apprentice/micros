"""Actual PM image call closure from the existing successful ELF-spawn guest."""

import hashlib
import os
from pathlib import Path
import shlex

from tests.host.runtime_memory_evidence import runtime_compile_commands
from tools.stack_artifact_files import read_regular
from tools.stack_bound_bindings import (
    anchored_function, group_provider_targets, parameter_names,
    require_callback_type_scope, source_callback_occurrences,
)
from tools.stack_bound_callback_contracts import GROUPS
from tools.stack_bound_callbacks import require_callback_argument
from tools.stack_bound_collect import compiler_dependencies, image_map_text
from tools.stack_bound_flow import function_flow, reachable_instructions
from tools.stack_bound_link import text_owners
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


def check_target_product(root):
    root = Path(root).resolve()
    directory = owned_artifact(root, "build/" + VARIANT)
    validate_environment(dict(os.environ), target=True)
    compiler = target_compiler(dict(os.environ))
    compiler_identity = _file_identity(compiler.resolve())
    version = _run((str(compiler), "--version")).decode()
    compiler_version(version, target=True)
    image_path = owned_artifact(directory, IMAGE)
    raw, image_identity = read_regular(image_path)
    image = load_elf(image_path)
    if image.data != raw:
        raise ValueError("PM01 image changed before call-closure proof")
    map_text = image_map_text(directory, IMAGE)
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
            key = FunctionKey(VARIANT, IMAGE, source, name)
            if key in functions:
                raise ValueError("PM01 function has duplicate source ownership")
            functions[key] = (obj, symbol)
            if symbol.binding:
                if name in globals_by_name:
                    raise ValueError("PM01 image has an ambiguous global function")
                globals_by_name[name] = key
    roots = tuple(FunctionKey(VARIANT, IMAGE, *row) for row in ROOTS)
    audit = FunctionKey(VARIANT, IMAGE, *AUDIT)
    if any(key not in functions for key in (*roots, audit)):
        raise ValueError("PM01 image lost an ordinary entry or complete diagnostic")
    group, = (value for value in GROUPS if value.identifier == "pm-backend")
    units = {source for source in objects if source.startswith("servers/pm/")}
    require_callback_type_scope(root, group, units)
    graph, ready = {}, list(roots)
    while ready:
        key = ready.pop()
        if key in graph:
            continue
        obj, symbol = functions[key]
        flow = function_flow(obj, symbol)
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
            targets = group_provider_targets(root, group, key, set(functions), frozenset({"MICROS_BUILD_ELF_SPAWN_TEST"}))
            parameters = parameter_names(record.signature)
            for call, (_, carrier, member, path) in zip(indirect, occurrences, strict=True):
                if parameters.count(carrier.parameter) != 1:
                    raise ValueError("PM01 callback lacks its exact carrier")
                require_callback_argument(obj, symbol, call.offset, parameters.index(carrier.parameter), path)
                bindings[call.offset] = targets[member]
        edges = []
        for call in flow.calls:
            if call.offset not in reachable:
                continue
            if call.target_symbol is None:
                edges.extend(bindings[call.offset])
            else:
                local = FunctionKey(VARIANT, IMAGE, key.translation_unit, call.target_symbol)
                target = local if local in functions else globals_by_name.get(call.target_symbol)
                if target is None:
                    raise ValueError("PM01 actual call leaves its complete linked closure: " + call.target_symbol)
                edges.append(target)
        graph[key] = tuple(edges)
        ready.extend(target for target in edges if target not in graph)
    path = forbidden_path(graph, roots, audit)
    if path:
        raise ValueError("PM01 ordinary target reaches complete table audit: " + " -> ".join(key.symbol for key in path))
    if ({name: read_regular(owned_artifact(root, name))[1] for name in inputs} != inputs
        or {name: read_regular(output)[1] for name, (_, output) in selected.items()} != object_identities
        or read_regular(image_path)[1] != image_identity
        or image_map_text(directory, IMAGE) != map_text
        or runtime_compile_commands(directory) != commands
        or compiler_dependencies(directory, tuple(selected)) != dependencies
        or _file_identity(compiler.resolve()) != compiler_identity
        or _run((str(compiler), "--version")).decode() != version):
        raise ValueError("PM01 source, compiler, object, map or image changed during proof")
    return {"image": image_identity, "objects": object_identities,
            "map_sha256": hashlib.sha256(map_text.encode()).hexdigest(), "functions": len(graph)}
