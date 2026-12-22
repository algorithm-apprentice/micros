import sys

from tools.qemu_smoke_records import (
    SmokeOutcome,
)

from tools.qemu_smoke_platform import (
    parse_frame_allocator_ready_counts,
    has_expected_frame_allocator_growth,
)

from tools.qemu_smoke_command import (
    resolve_symbol_address,
    build_qemu_command,
)

from tools.qemu_smoke_execution import (
    run_qemu,
)

from tools.qemu_smoke_net_peer import (
    VirtioNetPeer,
)

from tools.qemu_smoke_outcome import (
    matches_expected_result,
    classify_smoke,
    print_tap_result,
    print_transcript,
)

from tools.qemu_smoke_arguments import (
    parse_arguments,
)


def _matches_observed_run(
    arguments,
    result,
    outcome,
    expected_outcome,
    expected_trap_context_sepc,
    expected_vm_self_fault_sepc,
):
    return matches_expected_result(
        result=result,
        observed_outcome=outcome,
        expected_outcome=expected_outcome,
        markers=arguments.marker,
        patterns=arguments.pattern,
        forbidden_markers=arguments.forbid_marker,
        forbidden_patterns=arguments.forbid_pattern,
        ordered_patterns=arguments.ordered_pattern,
        exact_transcript_lines=arguments.exact_transcript_line,
        require_fdt_events=arguments.require_fdt_events,
        require_fdt_reservations=arguments.require_fdt_reservations,
        require_panic_report=arguments.require_panic_report,
        require_trap_ready=arguments.require_trap_ready,
        require_trap_test_report=arguments.require_trap_test_report,
        require_timer_test_report=arguments.require_timer_test_report,
        require_frame_allocator_ready=(
            arguments.require_frame_allocator_ready
        ),
        require_frame_allocator_test_report=(
            arguments.require_frame_allocator_test_report
        ),
        require_mmu_ready=arguments.require_mmu_ready,
        require_mmu_test_report=arguments.require_mmu_test_report,
        require_frame_ownership_ready=(
            arguments.require_frame_ownership_ready
        ),
        require_frame_ownership_test_report=(
            arguments.require_frame_ownership_test_report
        ),
        require_user_address_space_test_report=(
            arguments.require_user_address_space_test_report
        ),
        require_user_execution_test_report=(
            arguments.require_user_execution_test_report
        ),
        require_scheduler_test_report=(
            arguments.require_scheduler_test_report
        ),
        require_endpoint_test_report=(
            arguments.require_endpoint_test_report
        ),
        require_ipc_test_report=(
            arguments.require_ipc_test_report
        ),
        require_scheduler_invalid_context=(
            arguments.require_scheduler_invalid_context
        ),
        require_objects_ready=arguments.require_objects_ready,
        require_object_model_test_report=(
            arguments.require_object_model_test_report
        ),
        require_nested_trap_test_report=(
            arguments.require_nested_trap_test_report
        ),
        require_trap_context=arguments.require_trap_context,
        expected_trap_context_sepc=expected_trap_context_sepc,
        expected_trap_context_origin=arguments.trap_context_origin,
        expected_trap_context_scause=arguments.trap_context_scause,
        expected_trap_context_stval=arguments.trap_context_stval,
        require_vm_self_fault=arguments.require_vm_self_fault,
        expected_vm_self_fault_sepc=expected_vm_self_fault_sepc,
        expected_vm_self_fault_scause=(
            arguments.vm_self_fault_scause
        ),
        expected_vm_self_fault_stval=(
            arguments.vm_self_fault_stval
        ),
        expected_vm_self_fault_ownership=(
            arguments.vm_self_fault_ownership
        ),
        require_diagnostic_history=arguments.require_diagnostic_history,
        require_diagnostic_forwarding=arguments.require_diagnostic_forwarding,
        smp=arguments.smp,
    )


def main(argv=None):
    arguments = parse_arguments(argv)
    expected_trap_context_sepc = None
    expected_vm_self_fault_sepc = None
    if arguments.trap_context_sepc_symbol:
        try:
            expected_trap_context_sepc = resolve_symbol_address(
                arguments.nm,
                arguments.kernel,
                arguments.trap_context_sepc_symbol,
            )
        except (FileNotFoundError, RuntimeError, ValueError) as error:
            print(str(error), file=sys.stderr)
            return 2
    if arguments.require_vm_self_fault:
        try:
            expected_vm_self_fault_sepc = resolve_symbol_address(
                arguments.nm,
                arguments.vm_self_fault_elf,
                arguments.vm_self_fault_symbol,
            )
        except (FileNotFoundError, RuntimeError, ValueError) as error:
            print(str(error), file=sys.stderr)
            return 2
        if expected_trap_context_sepc is None:
            expected_trap_context_sepc = expected_vm_self_fault_sepc

    expected_outcome = SmokeOutcome(arguments.expect)
    successful_runs = []
    for memory in arguments.memory:
        net_peer = None
        virtio_net_spec = None
        gem_net_spec = None
        e1000_net_spec = None
        pass_fds = ()
        try:
            gem_net_arg = getattr(arguments, "gem_net", None)
            e1000_net_arg = getattr(arguments, "e1000_net", None)
            selected_nets = sum(
                x is not None for x in (arguments.virtio_net, gem_net_arg, e1000_net_arg)
            )
            if selected_nets > 1:
                print(
                    "--virtio-net, --gem-net, and --e1000-net are mutually exclusive",
                    file=sys.stderr,
                )
                return 2
            if arguments.virtio_net == "peer":
                net_peer = VirtioNetPeer()
                net_peer.start()
                virtio_net_spec = f"fd:{net_peer.qemu_fd}"
                pass_fds = (net_peer.qemu_fd,)
            elif arguments.virtio_net == "user":
                virtio_net_spec = "user"
            elif gem_net_arg == "peer":
                net_peer = VirtioNetPeer()
                net_peer.start()
                gem_net_spec = f"fd:{net_peer.qemu_fd}"
                pass_fds = (net_peer.qemu_fd,)
            elif gem_net_arg == "user":
                gem_net_spec = "user"
            elif e1000_net_arg == "peer":
                net_peer = VirtioNetPeer()
                net_peer.start()
                e1000_net_spec = f"fd:{net_peer.qemu_fd}"
                pass_fds = (net_peer.qemu_fd,)
            elif e1000_net_arg == "user":
                e1000_net_spec = "user"
            cmd_kwargs = {
                "qemu": arguments.qemu,
                "kernel": str(arguments.kernel.resolve()),
                "memory": memory,
                "virtio_blk_drive": (
                    str(arguments.virtio_blk_drive.resolve())
                    if arguments.virtio_blk_drive is not None
                    else None
                ),
                "smp": arguments.smp,
            }
            if getattr(arguments, "nvme_drive", None) is not None:
                cmd_kwargs["nvme_drive"] = str(arguments.nvme_drive.resolve())
            if getattr(arguments, "ahci_drive", None) is not None:
                cmd_kwargs["ahci_drive"] = str(arguments.ahci_drive.resolve())
            if getattr(arguments, "xhci_usb_drive", None) is not None:
                cmd_kwargs["xhci_usb_drive"] = str(arguments.xhci_usb_drive.resolve())
            if getattr(arguments, "sd_drive", None) is not None:
                cmd_kwargs["sd_drive"] = str(arguments.sd_drive.resolve())
            if virtio_net_spec is not None:
                cmd_kwargs["virtio_net"] = virtio_net_spec
            if gem_net_spec is not None:
                cmd_kwargs["gem_net"] = gem_net_spec
            if e1000_net_spec is not None:
                cmd_kwargs["e1000_net"] = e1000_net_spec
            if getattr(arguments, "virtio_blk_extra", None):
                cmd_kwargs["virtio_blk_extra"] = tuple(
                    str(p.resolve()) for p in arguments.virtio_blk_extra
                )
            if getattr(arguments, "virtio_rng", False):
                cmd_kwargs["virtio_rng"] = True
            if getattr(arguments, "virtio_9p", None):
                cmd_kwargs["virtio_9p"] = tuple(arguments.virtio_9p)
            if getattr(arguments, "loader_file", None):
                cmd_kwargs["loader_files"] = tuple(arguments.loader_file)
            if getattr(arguments, "machine", "virt,aia=none") != "virt,aia=none":
                cmd_kwargs["machine"] = arguments.machine
            command = build_qemu_command(**cmd_kwargs)
            run_kwargs = {
                "serial_input_trigger": arguments.serial_input_trigger,
                "serial_input": arguments.serial_input,
                "serial_input_steps": arguments.serial_input_steps,
            }
            if pass_fds:
                run_kwargs["pass_fds"] = pass_fds
            result = run_qemu(
                command,
                arguments.timeout,
                **run_kwargs,
            )
        except FileNotFoundError:
            print(
                f"QEMU executable not found: {arguments.qemu}",
                file=sys.stderr,
            )
            return 2
        finally:
            if net_peer is not None:
                net_peer.stop()

        outcome = classify_smoke(
            output=result.output,
            return_code=result.return_code,
            timed_out=result.timed_out,
            markers=arguments.marker,
            require_fdt_events=arguments.require_fdt_events,
            require_fdt_reservations=arguments.require_fdt_reservations,
        )
        accepted = _matches_observed_run(
            arguments, result, outcome, expected_outcome,
            expected_trap_context_sepc, expected_vm_self_fault_sepc,
        )
        accepted = (
            accepted
            and (
                (
                    arguments.serial_input_trigger is None
                    and not arguments.serial_input_steps
                )
                or result.serial_input_sent
            )
        )
        if not accepted:
            return print_tap_result(
                outcome,
                result,
                command,
                expected_outcome=expected_outcome,
                accepted=False,
            )
        successful_runs.append((memory, result, outcome, command))

    if arguments.expected_frame_allocator_managed_delta is not None:
        outputs = [run[1].output for run in successful_runs]
        if not has_expected_frame_allocator_growth(
            outputs,
            arguments.expected_frame_allocator_managed_delta,
        ):
            print("TAP version 13")
            print(
                "not ok 1 - frame allocator managed-frame growth "
                "did not match"
            )
            print(
                "# expected managed-frame delta: "
                f"0x{arguments.expected_frame_allocator_managed_delta:016x}"
            )
            for memory, result, _, _ in successful_runs:
                counts = parse_frame_allocator_ready_counts(result.output)
                print(f"# memory {memory}: counts={counts}")
            return 3

    if len(successful_runs) > 1:
        print("TAP version 13")
        print(
            "ok 1 - QEMU smoke test observed expected "
            f"{expected_outcome.value} for every memory size"
        )
        for memory, result, outcome, _ in successful_runs:
            counts = parse_frame_allocator_ready_counts(result.output)
            print(
                f"# memory {memory}: outcome={outcome.value} "
                f"frame-counts={counts}"
            )
        return 0

    _, result, outcome, command = successful_runs[0]
    status = print_tap_result(
        outcome, result, command,
        expected_outcome=expected_outcome, accepted=True,
    )
    if arguments.report_transcript:
        print_transcript(result.output)
    return status
