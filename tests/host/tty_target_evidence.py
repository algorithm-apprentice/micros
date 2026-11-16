"""Actual same-guest TTY IRQ closure and acknowledgment-order evidence."""

import hashlib
import os
from pathlib import Path

from tests.host.c_source_records import function_records, tokens
from tests.host.native_observations import direct_calls
from tests.host.pm_target_evidence import KERNEL_AUDITS, require_rooted_path, target_objects
from tests.host.runtime_memory_evidence import runtime_compile_commands
from tests.host.work_count_lexical import matches_at
from tools.stack_artifact_files import read_regular
from tools.stack_bound_bindings import (
    anchored_function, configured_callback_flags, group_provider_targets, parameter_names,
    require_callback_type_scope, source_callback_occurrences,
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


VARIANT = "riscv64-tty-service-test"
KERNEL_IMAGE = "kernel/micros.elf"
SERVICE_IMAGE = "bootstrap/micros-tty-service.elf"
CONTROL_SOURCE = "kernel/tty/tty_control_syscall.c"
SERVICE_SOURCE = "servers/tty/tty_service.c"
KERNEL_ROOTS = (
    ("kernel/tty/tty_interrupt.c", "micros_tty_interrupt_dispatch"),
    (CONTROL_SOURCE, "handle_complete"),
    ("kernel/tty/tty_control_syscall_core.c", "micros_tty_control_syscall_authority_resolve"),
    ("kernel/tty/tty_control_core.c", "micros_tty_control_decode"),
)
SERVICE_ROOTS = (
    (SERVICE_SOURCE, "handle_irq"), (SERVICE_SOURCE, "handle_call"),
    ("servers/tty/tty_diagnostic.c", "micros_tty_diagnostic_progress"),
    ("servers/tty/tty_service_read.c", "micros_tty_service_receive_byte"),
    ("servers/tty/tty_service_write.c", "micros_tty_service_complete_write"),
)
WORLD_AUDITS = KERNEL_AUDITS | frozenset((
    "micros_tty_handoff_runtime_validate", "micros_user_address_space_validate_tty_uart_mapping",
    "micros_tty_state_validate", "micros_tty_service_validate", "micros_tty_uart_validate",
))
FOREGROUND = frozenset((
    "micros_tty_receive_byte", "micros_tty_record_receive_status", "micros_tty_record_receive_error",
    "micros_tty_read_stage", "micros_tty_read_commit", "micros_tty_read_discard",
    "micros_tty_service_complete_read", "micros_runtime_notify", "notify_vfs",
    "micros_tty_service_complete_write", "micros_tty_service_receive_byte",
    "micros_tty_uart_echo", "micros_tty_uart_commit_output",
    "micros_runtime_grant_copy_from", "micros_runtime_grant_copy_to",
    "micros_tty_uart_input_span", "micros_tty_uart_consume_input",
))
FATAL_ENTRIES = {
    ("kernel/tty/tty_interrupt.c", "fail_tty_interrupt"):
        "b8b70fb5c426719c048d9c7556a9877b2ede81e2665cf79707708f2a694c3e94",
    (CONTROL_SOURCE, "panic_tty_control"):
        "4078522c82310307cdf63b82477195e62a214d8952916d66c16113cb843408fc",
    (CONTROL_SOURCE, "fail_tty_control"):
        "1c355a63ef0a2194352d2dc45c13118c76ba8339456974798c37ac5ada531e75",
    ("kernel/memory/user_address_space_runtime.c", "micros_user_address_space_panic_invariant"):
        "eb3075fdcf17598a3fe52cce4ee979d5404407bbe8f4f0b86f32c33cc0fe785c",
}


def require_completion_dispatch(record, flow):
    values = tokens(record.body)
    arguments = "hart, frame, &request, state, bootstrap, registry, context"
    fragments = (
        "if (request.command == MICROS_TTY_CONTROL_COMMIT) { return handle_commit(" + arguments + "); }",
        "if (request.command == MICROS_TTY_CONTROL_IRQ_COMPLETE) { return handle_complete(" + arguments + "); }",
        "if (authority == MICROS_TTY_CONTROL_AUTHORITY_AUTHORIZED && "
        "(request.command == MICROS_TTY_CONTROL_DIAGNOSTIC_REGISTER || "
        "request.command == MICROS_TTY_CONTROL_DIAGNOSTIC_READ)) { "
        "frame->a0 = micros_diagnostic_control_dispatch(hart, frame, context, &request, state, bootstrap, registry); "
        "return MICROS_SYSCALL_RETURN_NORMAL; }",
    )
    allowed = frozenset((
        "micros_tty_control_decode", "micros_tty_handoff_runtime_authoritative_state",
        "micros_bootstrap_runtime_authoritative_state", "micros_ipc_runtime_authoritative_registry",
        "micros_tty_control_syscall_authority_resolve", "panic_tty_control", "fail_tty_control",
        "return_result", "micros_diagnostic_control_dispatch", "handle_commit", "handle_complete",
    ))
    if any(len(tuple(matches_at(values, tokens(fragment), 0, len(values)))) != 1 for fragment in fragments):
        raise ValueError("TTY01 completion lost its exact command-specific source dispatch")
    if not set(direct_calls(record.body)) <= allowed:
        raise ValueError("TTY01 completion prefix contains an unqualified call")
    cold = frozenset(("handle_commit", "micros_diagnostic_control_dispatch"))
    reachable = reachable_instructions(flow)
    for name in (*cold, "handle_complete"):
        calls = [call for call in flow.calls if call.target_symbol == name]
        if values.count(name) != 1 or len(calls) != 1 or calls[0].offset not in reachable:
            raise ValueError("TTY01 source/machine dispatch occurrences disagree")
    return tuple(call.target_symbol for call in flow.calls if call.offset in reachable and call.target_symbol not in cold)


def require_acknowledgment_order(record, flow):
    values = tokens(record.body)
    guard = tokens("if (micros_tty_control_irq_complete() != MICROS_SYSCALL_ABI_OK) { return false; }")
    if len(tuple(matches_at(values, guard, 0, len(values)))) != 1:
        raise ValueError("TTY01 IRQ foreground lacks its successful-completion guard")
    acknowledgments = [call for call in flow.calls if call.target_symbol == "micros_tty_control_irq_complete"]
    foreground = [call for call in flow.calls if call.target_symbol in FOREGROUND]
    if len(acknowledgments) != 1 or not foreground:
        raise ValueError("TTY01 IRQ lost its actual acknowledgment or foreground calls")
    acknowledgment = acknowledgments[0].offset
    reachable = reachable_instructions(flow)
    without_ack = reachable_instructions(flow, excluded=acknowledgment)
    if acknowledgment not in reachable or any(call.offset not in reachable or call.offset in without_ack for call in foreground):
        raise ValueError("TTY01 actual acknowledgment does not dominate foreground work")


def require_one_transmit(record, flow):
    values = tokens(record.body)
    write = tokens("bus_write(bus, MICROS_TTY_UART_REGISTER_RBR_THR_DLL, byte);")
    if values.count("bus_write") != 1 or len(tuple(matches_at(values, write, 0, len(values)))) != 1:
        raise ValueError("TTY02 transmit lacks its exact source-qualified THR write")
    calls = [call for call in flow.calls if call.target_symbol == "bus_write"]
    if len(calls) != 1 or calls[0].offset not in reachable_instructions(flow):
        raise ValueError("TTY02 transmit lost its actual unique write call")
    following = flow.continuations.get(calls[0].offset)
    if following is None:
        raise ValueError("TTY02 transmit write has no owned continuation")
    if calls[0].offset in reachable_instructions(flow, start=following):
        raise ValueError("TTY02 actual transmit callback can repeat its THR write")

def require_bounded_output_start(record, flow):
    values = tokens(record.body)
    publish = tokens("""
        uart->output_head = (uint16_t)cursor;
        uart->output_count = (uint16_t)(uart->output_count + committed.produced_bytes);
        update_transmit_interrupt(uart, bus);
        line_status = bus_read(bus, MICROS_TTY_UART_REGISTER_LSR);
    """)
    ready = tokens("""
        if ((line_status & UART_LSR_TRANSMIT_EMPTY) != 0) {
            (void)transmit_available(uart, bus);
        }
    """)
    if any(len(tuple(matches_at(values, fragment, 0, len(values)))) != 1 for fragment in (publish, ready)):
        raise ValueError("TTY02 output start lost its publication, arming or sampled-ready source guard")
    previous = None
    for name in ("update_transmit_interrupt", "bus_read", "transmit_available"):
        calls = [call for call in flow.calls if call.target_symbol == name]
        if values.count(name) != 1 or len(calls) != 1 or calls[0].offset not in reachable_instructions(flow):
            raise ValueError("TTY02 output start lacks its unique actual call: " + name)
        call = calls[0].offset
        following = flow.continuations.get(call)
        if following is None or call in reachable_instructions(flow, start=following):
            raise ValueError("TTY02 output start can repeat its readiness or transmit work")
        if previous is not None and call in reachable_instructions(flow, excluded=previous):
            raise ValueError("TTY02 output start bypasses arming or its readiness sample")
        previous = following


def require_test_drain_scope(variant, image_name, image, units):
    names = {symbol.name for symbol in image.symbols}
    helpers = {name for name in names if name.startswith("micros_tty_test_drain_") or name == "tty_test_drain"}
    unit = "tests/qemu/tty_output_drain.c"
    fixture = image_name == SERVICE_IMAGE and variant in (
        "riscv64-tty-service-test", "riscv64-ramfs-service-test",
        "riscv64-vfs-service-test", "riscv64-elf-spawn-test",
    )
    if not fixture:
        if helpers or unit in units:
            raise ValueError("TTY02 private drain support escaped its four fixture TTY images")
        return
    required = {"micros_tty_test_drain_handle", "micros_tty_test_drain_progress", "tty_test_drain"}
    state = tuple(symbol for symbol in image.symbols if symbol.name == "tty_test_drain")
    if not required <= helpers or unit not in units or len(state) != 1 or state[0].size != 1:
        raise ValueError("TTY02 fixture lacks its exact drain handlers and one-byte latch")


def terminal_entry(root, key, flow):
    expected = FATAL_ENTRIES.get((key.translation_unit, key.symbol))
    if expected is None:
        return False
    record = function_records(read_regular(root / key.translation_unit)[0].decode()).get(key.symbol)
    if (record is None or "_Noreturn" not in tokens(record.signature)
        or hashlib.sha256(" ".join(tokens(record.signature + "{" + record.body + "}")).encode()).hexdigest() != expected):
        raise ValueError("TTY01 fatal work cut lost its current source qualification")
    for offset in reachable_instructions(flow):
        width, word = flow.instructions[offset]
        if is_return(width, word) or width == 4 and word in (0x10200073, 0x30200073):
            raise ValueError("TTY01 fatal work cut has a returning machine path")
    return True


def call_graph(root, functions, globals_by_name, roots, flags, forbidden):
    graph, pending, rejected = {}, [(key, (key,)) for key in roots], ()
    groups = tuple(group for group in GROUPS if group.identifier in ("tty-uart", "tty-copy"))
    while pending:
        key, path = pending.pop()
        if key in graph:
            continue
        if key in forbidden:
            rejected = path
            break
        if key not in functions:
            raise ValueError("TTY01 call closure has an unresolved target")
        obj, symbol = functions[key]
        flow = function_flow(obj, symbol)
        if terminal_entry(root, key, flow):
            graph[key] = ()
            continue
        reachable = reachable_instructions(flow)
        indirect = tuple(call for call in flow.calls if call.target_symbol is None)
        bindings = {}
        if indirect:
            record = anchored_function(root, key)
            candidates = []
            for group in groups:
                if key.translation_unit.startswith(group.source_prefix):
                    occurrences = source_callback_occurrences(record, group)
                    if occurrences:
                        candidates.append((group, occurrences))
            if len(candidates) != 1 or len(candidates[0][1]) != len(indirect):
                raise ValueError("TTY01 indirect calls lack one exact callback owner")
            group, occurrences = candidates[0]
            targets = group_provider_targets(root, group, key, set(functions), flags)
            parameters = parameter_names(record.signature)
            for call, (_, carrier, member, member_path) in zip(indirect, occurrences, strict=True):
                if parameters.count(carrier.parameter) != 1:
                    raise ValueError("TTY01 callback lacks its exact carrier")
                require_callback_argument(obj, symbol, call.offset, parameters.index(carrier.parameter), member_path)
                bindings[call.offset] = targets[member]
        edges = []
        for call in flow.calls:
            if call.offset not in reachable:
                continue
            if call.target_symbol is None:
                edges.extend(bindings[call.offset])
            else:
                local = FunctionKey(key.variant, key.image, key.translation_unit, call.target_symbol)
                target = local if local in functions else globals_by_name.get(call.target_symbol)
                if target is None:
                    raise ValueError("TTY01 actual call leaves its linked closure: " + call.target_symbol)
                edges.append(target)
        graph[key] = tuple(edges)
        pending.extend((target, (*path, target)) for target in edges if target not in graph)
    if rejected:
        require_rooted_path(graph, roots, forbidden, rejected)
    return graph, rejected


def check_image(root, image_name):
    root = Path(root).resolve()
    directory = owned_artifact(root, "build/" + VARIANT)
    validate_environment(dict(os.environ), target=True)
    compiler = target_compiler(dict(os.environ))
    compiler_identity = _file_identity(compiler.resolve())
    version = _run((str(compiler), "--version")).decode()
    compiler_version(version, target=True)
    image_path = owned_artifact(directory, image_name)
    raw, image_identity = read_regular(image_path)
    image = load_elf(image_path)
    if image.data != raw:
        raise ValueError("TTY01 image changed before proof")
    map_text = image_map_text(directory, image_name)
    commands = runtime_compile_commands(directory)
    owners = {name for name, _ in text_owners(map_text)}
    selected = target_objects(root, directory, commands, owners, str(compiler))
    dependencies = compiler_dependencies(directory, tuple(selected))
    if dependencies.keys() != selected.keys():
        raise ValueError("TTY01 image lacks complete compiler dependency ownership")
    headers = {str(path.relative_to(root)) for name in selected for path in dependencies[name]
               if path.is_relative_to(root) and path.suffix == ".h"}
    inputs = {name: read_regular(owned_artifact(root, name))[1]
              for name in {"CMakeLists.txt", *(source for source, _ in selected.values()), *headers}}
    cache_identity = read_regular(directory / "CMakeCache.txt")[1]
    flags = configured_callback_flags(directory)
    functions, globals_by_name, object_identities = {}, {}, {}
    for relative, (source, output) in selected.items():
        raw, object_identities[relative] = read_regular(output)
        obj = load_object(output)
        if obj.data != raw:
            raise ValueError("TTY01 object changed before linked proof")
        retained = verify_linked_object(obj, relative, image, map_text)
        for name, symbol in function_symbols(obj).items():
            if symbol.section_index not in retained:
                continue
            key = FunctionKey(VARIANT, image_name, source, name)
            if key in functions or symbol.binding and name in globals_by_name:
                raise ValueError("TTY01 function has ambiguous linked ownership")
            functions[key] = obj, symbol
            if symbol.binding:
                globals_by_name[name] = key
    kernel = image_name == KERNEL_IMAGE
    require_test_drain_scope(VARIANT, image_name, image, {source for source, _ in selected.values()})
    roots = tuple(FunctionKey(VARIANT, image_name, *row) for row in (KERNEL_ROOTS if kernel else SERVICE_ROOTS))
    if any(key not in functions for key in roots):
        raise ValueError("TTY01 actual image lost a required entry")
    if not kernel:
        for group in GROUPS:
            if group.identifier in ("tty-uart", "tty-copy"):
                require_callback_type_scope(root, group, {key.translation_unit for key in functions
                                                         if key.translation_unit.startswith(group.source_prefix)})
    forbidden = frozenset(key for key in functions if key.symbol in WORLD_AUDITS)
    graph, rejected = call_graph(root, functions, globals_by_name, roots, flags, forbidden)
    failure = None
    if rejected:
        failure = ValueError("TTY01 ordinary target reaches complete audit: " + " -> ".join(key.symbol for key in rejected))
    else:
        try:
            if kernel:
                key = FunctionKey(VARIANT, image_name, CONTROL_SOURCE, "micros_tty_control_handle_captured_user_ecall")
                obj, symbol = functions[key]
                names = require_completion_dispatch(function_records(read_regular(root / CONTROL_SOURCE)[0].decode())[key.symbol],
                                                    function_flow(obj, symbol))
                prefix_roots = tuple(
                    FunctionKey(VARIANT, image_name, CONTROL_SOURCE, name)
                    if FunctionKey(VARIANT, image_name, CONTROL_SOURCE, name) in functions else globals_by_name[name]
                    for name in names
                )
                _, rejected = call_graph(root, functions, globals_by_name, prefix_roots, flags, forbidden)
            else:
                key = FunctionKey(VARIANT, image_name, SERVICE_SOURCE, "handle_irq")
                obj, symbol = functions[key]
                require_acknowledgment_order(function_records(read_regular(root / SERVICE_SOURCE)[0].decode())[key.symbol],
                                            function_flow(obj, symbol))
                low_level = (FunctionKey(VARIANT, image_name, "servers/tty/tty_uart.c", "micros_tty_uart_drain"),)
                _, rejected = call_graph(root, functions, globals_by_name, low_level, flags,
                                         frozenset(key for key in functions if key.symbol in FOREGROUND))
                key = FunctionKey(VARIANT, image_name, "servers/tty/tty_uart.c", "transmit_available")
                obj, symbol = functions[key]
                require_one_transmit(
                    function_records(read_regular(root / key.translation_unit)[0].decode())[key.symbol],
                    function_flow(obj, symbol),
                )
                key = FunctionKey(VARIANT, image_name, "servers/tty/tty_uart.c", "micros_tty_uart_commit_output")
                obj, symbol = functions[key]
                require_bounded_output_start(
                    function_records(read_regular(root / key.translation_unit)[0].decode())[key.symbol],
                    function_flow(obj, symbol),
                )
            if rejected:
                raise ValueError("TTY01 target escaped its selected IRQ phase: " + " -> ".join(key.symbol for key in rejected))
        except (KeyError, ValueError) as error:
            failure = ValueError(str(error))
    if ({name: read_regular(owned_artifact(root, name))[1] for name in inputs} != inputs
        or {name: read_regular(output)[1] for name, (_, output) in selected.items()} != object_identities
        or read_regular(image_path)[1] != image_identity or image_map_text(directory, image_name) != map_text
        or runtime_compile_commands(directory) != commands
        or compiler_dependencies(directory, tuple(selected)) != dependencies
        or read_regular(directory / "CMakeCache.txt")[1] != cache_identity
        or _file_identity(compiler.resolve()) != compiler_identity
        or _run((str(compiler), "--version")).decode() != version):
        raise ValueError("TTY01 source, compiler, object, map or image changed during proof")
    if failure is not None:
        raise failure
    return {"image": image_identity, "functions": len(graph), "objects": object_identities}


def check_target_products(root):
    return {name: check_image(root, name) for name in (KERNEL_IMAGE, SERVICE_IMAGE)}
