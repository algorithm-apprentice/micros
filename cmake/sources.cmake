# Shared source file lists and RAMFS seed generator (Milestone 16).

set(
    MICROS_USER_ELF_CHECKER_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/user_elf_format.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/user_elf_parse.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/user_elf_structure.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/user_elf_instructions.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/user_elf_policy.py"
)
set(
    MICROS_APPLICATION_ELF_CHECKER_SOURCES
    ${MICROS_USER_ELF_CHECKER_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_application_elf.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/application_elf_policy.py"
)

set(
    MICROS_TTY_HANDOFF_RUNTIME_SOURCES
    kernel/tty/tty_handoff_runtime.c
    kernel/tty/tty_handoff_runtime_state.c
    kernel/tty/tty_handoff_runtime_validate.c
    kernel/tty/tty_handoff_runtime_transitions.c
)

set(
    MICROS_TTY_SERVICE_CORE_SOURCES
    servers/tty/tty_service_core.c
    servers/tty/tty_service_validate.c
    servers/tty/tty_service_read.c
    servers/tty/tty_service_write.c
    servers/tty/tty_service_request.c
)

set(
    MICROS_TTY_MODEL_TEST_SOURCES
    tests/host/tty_model_test.c
    tests/host/tty_model_common.c
    tests/host/tty_model_reference.c
    tests/host/tty_model_io.c
    tests/host/tty_model_protocol.c
    tests/host/tty_model_operations.c
    tests/host/tty_model_validate.c
)

set(
    MICROS_TTY_HANDOFF_HOST_TEST_SOURCES
    tests/host/tty_handoff_test.c
    tests/host/tty_handoff_test_fixture.c
    tests/host/tty_handoff_device_test.c
    tests/host/tty_handoff_runtime_test.c
)

set(
    MICROS_TTY_CONTROL_SYSCALL_HOST_TEST_SOURCES
    tests/host/tty_control_syscall_test.c
    tests/host/tty_control_syscall_test_fixture.c
    tests/host/tty_control_syscall_test_observe.c
    tests/host/tty_control_syscall_test_controller.c
)

set(
    MICROS_GRANT_COPY_TARGET_SOURCES
    kernel/grant/grant_copy.c
    kernel/grant/grant_copy_range.c
)

set(
    MICROS_GRANT_HOST_TEST_SOURCES
    tests/host/grant_test.c
    tests/host/grant_test_fixture.c
    tests/host/grant_lifecycle_test.c
    tests/host/grant_validation_test.c
    tests/host/grant_model_test.c
    tests/host/grant_model_reference.c
    tests/host/grant_model_operations.c
    tests/host/grant_model_copy.c
)

set(
    MICROS_GRANT_SYSCALL_QEMU_TEST_SOURCES
    kernel/tests/grant/grant_syscall_test.c
    kernel/tests/grant/grant_syscall_test_fixture.c
    kernel/tests/grant/grant_syscall_test_commands.c
    kernel/tests/grant/grant_syscall_test_copy_commands.c
    kernel/tests/grant/grant_syscall_test_transitions.c
    kernel/tests/grant/grant_syscall_test_effects.c
    kernel/tests/grant/grant_syscall_test_hooks.c
    kernel/tests/grant/grant_syscall_test_lifecycle.c
)

set(
    MICROS_KERNEL_OBJECT_CORE_SOURCES
    kernel/objects/kernel_objects.c
    kernel/objects/kernel_object_state.c
    kernel/objects/kernel_object_identity.c
    kernel/objects/kernel_object_stack.c
    kernel/objects/kernel_object_process.c
    kernel/objects/kernel_object_thread.c
    kernel/objects/kernel_object_context.c
    kernel/objects/kernel_object_hart.c
    kernel/objects/kernel_object_validation.c
)

set(
    MICROS_KERNEL_OBJECT_HOST_TEST_SOURCES
    tests/host/kernel_objects_test.c
    tests/host/kernel_objects_test_fixture.c
    tests/host/kernel_objects_initialization_test.c
    tests/host/kernel_objects_process_test.c
    tests/host/kernel_objects_thread_test.c
    tests/host/kernel_objects_hart_test.c
    tests/host/kernel_objects_identity_test.c
    tests/host/kernel_objects_validation_test.c
    tests/host/kernel_objects_model_test.c
    tests/host/kernel_objects_model_reference.c
    tests/host/kernel_objects_model_projection.c
    tests/host/kernel_objects_model_operations.c
)

set(
    MICROS_KERNEL_OBJECT_QEMU_TEST_SOURCES
    kernel/tests/objects/object_model_test.c
    kernel/tests/objects/object_model_test_scenarios.c
)

set(
    MICROS_ENDPOINT_CORE_SOURCES
    kernel/endpoint/endpoint.c
    kernel/endpoint/endpoint_codec.c
    kernel/endpoint/endpoint_identity.c
    kernel/endpoint/endpoint_registry.c
    kernel/endpoint/endpoint_privilege.c
    kernel/endpoint/endpoint_completion_validation.c
    kernel/endpoint/endpoint_queue_validation.c
    kernel/endpoint/endpoint_object_validation.c
    kernel/endpoint/endpoint_publication.c
    kernel/endpoint/endpoint_close.c
)

set(
    MICROS_ENDPOINT_HOST_TEST_SOURCES
    tests/host/endpoint_test.c
    tests/host/endpoint_test_fixture.c
    tests/host/endpoint_identity_test.c
    tests/host/endpoint_profile_test.c
    tests/host/endpoint_validation_test.c
    tests/host/endpoint_lifecycle_test.c
    tests/host/endpoint_source_only_test.c
)

set(
    MICROS_ENDPOINT_MODEL_HOST_TEST_SOURCES
    tests/host/endpoint_model_test.c
    tests/host/endpoint_model_fixture.c
    tests/host/endpoint_model_reference.c
    tests/host/endpoint_model_projection.c
    tests/host/endpoint_model_operations.c
)

set(
    MICROS_ENDPOINT_QEMU_TEST_SOURCES
    kernel/tests/endpoint/endpoint_test.c
    kernel/tests/endpoint/endpoint_test_fixture.c
    kernel/tests/endpoint/endpoint_test_scenarios.c
)

set(
    MICROS_RAMFS_CORE_SOURCES
    servers/ramfs/ramfs_core.c
    servers/ramfs/ramfs_codec.c
    servers/ramfs/ramfs_ownership.c
    servers/ramfs/ramfs_state.c
    servers/ramfs/ramfs_transfer.c
    servers/ramfs/ramfs_namespace.c
    servers/ramfs/ramfs_io.c
    servers/ramfs/ramfs_directory.c
)

set(
    MICROS_RAMFS_HOST_TEST_SOURCES
    tests/host/ramfs_test.c
    tests/host/ramfs_test_fixture.c
    tests/host/ramfs_protocol_test.c
    tests/host/ramfs_namespace_test.c
    tests/host/ramfs_io_test.c
    tests/host/ramfs_directory_test.c
)

set(
    MICROS_RAMFS_SEED_HOST_TEST_SOURCES
    tests/host/ramfs_seed_test.c
    tests/host/ramfs_seed_test_fixture.c
    tests/host/ramfs_seed_boundary_test.c
    tests/host/ramfs_seed_corruption_test.c
)

set(
    MICROS_RAMFS_MODEL_HOST_TEST_SOURCES
    tests/host/ramfs_model_test.c
    tests/host/ramfs_model_fixture.c
    tests/host/ramfs_model_reference.c
    tests/host/ramfs_model_projection.c
    tests/host/ramfs_model_protocol.c
    tests/host/ramfs_model_operations.c
)

set(
    MICROS_RAMFS_QEMU_PEER_SOURCES
    tests/qemu/ramfs_service_vfs.c
    tests/qemu/ramfs_service_vfs_fixture.c
    tests/qemu/ramfs_service_vfs_ramfs.c
    tests/qemu/ramfs_service_vfs_scenario.c
    tests/qemu/ramfs_service_vfs_tty.c
)

set(
    MICROS_RAMFS_QEMU_REPORT_SOURCES
    kernel/tests/ramfs/ramfs_service_test.c
    kernel/tests/ramfs/ramfs_service_test_fixture.c
    kernel/tests/ramfs/ramfs_service_test_report.c
)

set(
    MICROS_RAMFS_SEED_IMAGE
    "${CMAKE_CURRENT_BINARY_DIR}/generated/ramfs_seed.bin"
)
add_custom_command(
    OUTPUT "${MICROS_RAMFS_SEED_IMAGE}"
    COMMAND
        "${MICROS_PYTHON}"
        ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
        --manifest
        "${CMAKE_CURRENT_SOURCE_DIR}/servers/ramfs/seed.json"
        --repository-root
        "${CMAKE_CURRENT_SOURCE_DIR}"
        --output
        "${MICROS_RAMFS_SEED_IMAGE}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/servers/ramfs/seed.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/servers/ramfs/seed/etc/motd"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
add_custom_target(
    ramfs_seed_image
    DEPENDS "${MICROS_RAMFS_SEED_IMAGE}"
)

set(
    MICROS_VFS_PORTABLE_SOURCES
    servers/vfs/vfs_core.c
    servers/vfs/vfs_state.c
    servers/vfs/vfs_ownership.c
    servers/vfs/vfs_transfer.c
    servers/vfs/vfs_tmpfs.c
    servers/vfs/vfs_mount.c
    lib/blk/blk_crypt.c
    lib/blk/blk_part.c
    lib/fs/fat32.c
    lib/fs/ext2.c
    servers/vfs/vfs_blk.c
    servers/vfs/vfs_mfs_blk.c
    servers/vfs/vfs_vfat.c
    servers/vfs/vfs_ext2.c
    lib/p9/p9_wire.c
    servers/vfs/vfs_9p.c
    servers/vfs/vfs_namespace.c
    servers/vfs/vfs_io.c
    servers/vfs/vfs_descriptor.c
    servers/vfs/vfs_flock.c
    servers/vfs/vfs_poll.c
    servers/vfs/vfs_socket.c
    servers/vfs/vfs_socket_io.c
    servers/vfs/vfs_net.c
    servers/vfs/vfs_pipe.c
    servers/vfs/vfs_console.c
    servers/vfs/vfs_virtual.c
    servers/vfs/vfs_net_ctl.c
    servers/vfs/vfs_perf_ctl.c
    servers/vfs/vfs_tty_ioctl.c
    servers/vfs/vfs_pty.c
    servers/vfs/vfs_pty_io.c
    lib/tty/tty_ldisc.c
    servers/vfs/vfs_cred.c
    servers/vfs/vfs_process.c
    servers/vfs/vfs_elf_interp.c
    servers/vfs/vfs_sandbox.c
    servers/vfs/vfs_spawn.c
)
set_source_files_properties(
    servers/vfs/vfs_descriptor.c servers/vfs/vfs_flock.c servers/vfs/vfs_poll.c
    servers/vfs/vfs_socket.c servers/vfs/vfs_socket_io.c servers/vfs/vfs_io.c
    servers/vfs/vfs_ownership.c servers/vfs/vfs_state.c
    PROPERTIES COMPILE_OPTIONS -Wswitch-enum
)

set(
    MICROS_VFS_TEST_FIXTURE_SOURCES
    tests/host/vfs_test_fixture.c
    tests/host/vfs_test_fixture_grant.c
    tests/host/vfs_test_fixture_ramfs.c
    tests/host/vfs_test_fixture_tty.c
)

set(
    MICROS_VFS_CORE_TEST_SOURCES
    tests/host/vfs_test.c
    tests/host/vfs_core_test_fixture.c
    tests/host/vfs_core_state_test.c
    tests/host/vfs_core_process_test.c
    tests/host/vfs_core_namespace_test.c
    tests/host/vfs_core_io_test.c
    tests/host/vfs_core_directory_test.c
    tests/host/vfs_core_console_test.c
    tests/host/vfs_core_posix_test.c
    tests/host/vfs_core_socket_test.c
)

set(
    MICROS_VFS_SPAWN_TEST_SOURCES
    tests/host/vfs_spawn_test.c
    tests/host/vfs_spawn_test_fixture.c
    tests/host/vfs_spawn_image_test.c
    tests/host/vfs_spawn_descriptor_test.c
    tests/host/vfs_spawn_publication_test.c
)

set(
    MICROS_VFS_MODEL_TEST_SOURCES
    tests/host/vfs_model_test.c
    tests/host/vfs_model_context.c
    tests/host/vfs_model_reference.c
    tests/host/vfs_model_compare.c
    tests/host/vfs_model_process_operations.c
    tests/host/vfs_model_file_operations.c
    tests/host/vfs_model_console_operations.c
    tests/host/vfs_model_pressure.c
    tests/host/vfs_model_trace.c
    tests/host/vfs_core_test_fixture.c
    tests/host/vfs_pipe_model_test.c
)

set(
    MICROS_VFS_SERVICE_TEST_SOURCES
    tests/host/vfs_service_test.c
    tests/host/vfs_service_test_fixture.c
    tests/host/vfs_service_application_protocol_test.c
    tests/host/vfs_service_backend_protocol_test.c
    tests/host/vfs_service_pm_control_protocol_test.c
    tests/host/vfs_service_configuration_test.c
    tests/host/vfs_service_dispatch_test.c
)

set(
    MICROS_VFS_PROBE_SOURCES
    tests/qemu/vfs_service_probe.c
    tests/qemu/vfs_service_probe_client.c
    tests/qemu/vfs_service_probe_filesystem.c
    tests/qemu/vfs_service_probe_console.c
)

set(
    MICROS_IPC_CORE_SOURCES
    kernel/ipc/ipc_common.c
    kernel/ipc/ipc_queue.c
    kernel/ipc/ipc_completion.c
    kernel/ipc/ipc_tokens.c
    kernel/ipc/ipc_notifications.c
    kernel/ipc/ipc_deadlock.c
    kernel/ipc/ipc_rendezvous.c
    kernel/ipc/ipc_close.c
    kernel/ipc/ipc_reply.c
    kernel/ipc/ipc_async.c
    kernel/ipc/ipc_filter.c
    kernel/ipc/ipc.c
)

set(
    MICROS_IPC_SYSCALL_SOURCES
    kernel/ipc/ipc_async_runtime.c
    kernel/ipc/ipc_async_syscall.c
    kernel/ipc/ipc_filter_runtime.c
    kernel/ipc/ipc_filter_syscall.c
    kernel/ipc/ipc_syscall_result.c
    kernel/ipc/ipc_syscall_request.c
    kernel/ipc/ipc_syscall.c
    kernel/ipc/ipc_fast_path.c
)

set(
    MICROS_IPC_OPERATION_HOST_TEST_SOURCES
    tests/host/ipc_operation_test.c
    tests/host/ipc_operation_test_fixture.c
    tests/host/ipc_send_operation_test.c
    tests/host/ipc_receive_operation_test.c
)

set(
    MICROS_IPC_CALL_HOST_TEST_SOURCES
    tests/host/ipc_call_test.c
    tests/host/ipc_call_test_fixture.c
    tests/host/ipc_call_delivery_test.c
    tests/host/ipc_call_validation_test.c
)

set(
    MICROS_IPC_REPLY_HOST_TEST_SOURCES
    tests/host/ipc_reply_test.c
    tests/host/ipc_reply_test_fixture.c
    tests/host/ipc_reply_authority_test.c
    tests/host/ipc_reply_validation_test.c
    tests/host/ipc_reply_receive_test.c
)

set(
    MICROS_IPC_NOTIFY_HOST_TEST_SOURCES
    tests/host/ipc_notify_test.c
    tests/host/ipc_notify_test_fixture.c
    tests/host/ipc_notify_delivery_test.c
    tests/host/ipc_kernel_notify_test.c
    tests/host/ipc_notify_validation_test.c
    tests/host/ipc_notify_model_test.c
)

set(
    MICROS_IPC_CLOSE_HOST_TEST_SOURCES
    tests/host/ipc_close_test.c
    tests/host/ipc_close_test_fixture.c
    tests/host/ipc_close_cancellation_test.c
    tests/host/ipc_close_validation_test.c
    tests/host/ipc_close_model_test.c
)

set(
    MICROS_IPC_MODEL_HOST_TEST_SOURCES
    tests/host/ipc_model_test.c
    tests/host/ipc_model_test_common.c
    tests/host/ipc_model_test_fixture.c
    tests/host/ipc_model_test_trace.c
    tests/host/ipc_model_reference_authority.c
    tests/host/ipc_model_reference_scheduler.c
    tests/host/ipc_model_reference_ipc_state.c
    tests/host/ipc_model_reference_rendezvous.c
    tests/host/ipc_model_reference_notifications.c
    tests/host/ipc_model_reference_lifecycle.c
    tests/host/ipc_model_reference.c
    tests/host/ipc_model_test_production.c
    tests/host/ipc_model_test_step.c
    tests/host/ipc_model_test_actions.c
    tests/host/ipc_model_test_prelude.c
)

set(
    MICROS_IPC_QEMU_TEST_SOURCES
    kernel/tests/ipc/ipc_test.c
    kernel/tests/ipc/ipc_test_fixture.c
    kernel/tests/ipc/ipc_test_setup.c
    kernel/tests/ipc/ipc_test_scenarios.c
    kernel/tests/ipc/ipc_test_report.c
)

set(
    MICROS_IPC_ECALL_QEMU_TEST_SOURCES
    kernel/tests/ipc/ipc_ecall_test.c
    kernel/tests/ipc/ipc_ecall_test_fixture.c
    kernel/tests/ipc/ipc_ecall_test_setup.c
    kernel/tests/ipc/ipc_ecall_test_report.c
)

set(
    MICROS_IPC_SYSCALL_QEMU_TEST_SOURCES
    kernel/tests/ipc/ipc_syscall_test.c
    kernel/tests/ipc/ipc_syscall_test_fixture.c
    kernel/tests/ipc/ipc_syscall_test_setup.c
    kernel/tests/ipc/ipc_syscall_test_commands.c
    kernel/tests/ipc/ipc_syscall_test_scenarios.c
    kernel/tests/ipc/ipc_syscall_test_hooks.c
    kernel/tests/ipc/ipc_syscall_test_report.c
)

set(
    MICROS_KERNEL_ADDRESS_SPACE_SOURCES
    kernel/memory/address_space.c
    kernel/memory/address_space_validation.c
)

set(
    MICROS_USER_ADDRESS_SPACE_CORE_SOURCES
    kernel/memory/user_address_space_core.c
    kernel/memory/user_address_space_vm_plan.c
)

set(
    MICROS_USER_ADDRESS_SPACE_SOURCES
    kernel/memory/user_address_space.c
    kernel/memory/user_address_space_runtime.c
    kernel/memory/user_address_space_table.c
    kernel/memory/user_address_space_validation.c
    kernel/memory/user_address_space_mapping.c
    kernel/memory/user_address_space_mutation.c
    kernel/memory/user_address_space_handoff.c
    kernel/memory/user_address_space_tty.c
    kernel/memory/user_address_space_vm_scratch.c
    kernel/memory/user_address_space_vm_freeze.c
    kernel/memory/user_address_space_vm_teardown.c
    kernel/memory/user_address_space_activation.c
)

set(
    MICROS_USER_EXECUTION_SOURCES
    kernel/execution/user_execution.c
    kernel/execution/user_execution_validation.c
    kernel/execution/user_execution_trap.c
)

set(
    MICROS_USER_ADDRESS_SPACE_HOST_TEST_SOURCES
    tests/host/user_address_space_core_test.c
    tests/host/user_address_space_owner_test.c
    tests/host/user_address_space_vm_plan_test.c
)

set(
    MICROS_USER_ADDRESS_SPACE_QEMU_TEST_SOURCES
    kernel/tests/memory/user_address_space_test.c
    kernel/tests/memory/user_address_space_test_fixture.c
    kernel/tests/memory/user_address_space_test_lifecycle.c
    kernel/tests/memory/user_address_space_test_mapping.c
    kernel/tests/memory/user_address_space_test_validation.c
)

set(
    MICROS_USER_EXECUTION_QEMU_TEST_SOURCES
    kernel/tests/execution/user_execution_test.c
    kernel/tests/execution/user_execution_test_fixture.c
    kernel/tests/execution/user_execution_test_prepare.c
    kernel/tests/execution/user_execution_test_trap.c
    kernel/tests/execution/user_execution_test_lifecycle.c
)

set(
    MICROS_FRAME_OWNERSHIP_SOURCES
    kernel/memory/frame_ownership.c
    kernel/memory/frame_ownership_validation.c
    kernel/memory/frame_ownership_bootstrap.c
    kernel/memory/frame_ownership_handoff.c
    kernel/memory/frame_ownership_vm_claim.c
    kernel/memory/frame_ownership_vm_freeze.c
    kernel/memory/frame_ownership_vm_release.c
)

set(
    MICROS_FRAME_ALLOCATOR_HOST_TEST_SOURCES
    tests/host/frame_allocator_test.c
    tests/host/frame_allocator_test_cases.c
    tests/host/frame_allocator_model_test.c
)

set(
    MICROS_FRAME_OWNERSHIP_HOST_TEST_SOURCES
    tests/host/frame_ownership_test.c
    tests/host/frame_ownership_test_fixture.c
    tests/host/frame_ownership_test_bootstrap.c
    tests/host/frame_ownership_test_validation.c
    tests/host/frame_ownership_test_handoff.c
    tests/host/frame_ownership_test_model.c
    tests/host/frame_ownership_test_vm.c
)

set(
    MICROS_FRAME_OWNERSHIP_QEMU_TEST_SOURCES
    kernel/tests/memory/frame_ownership_test.c
    kernel/tests/memory/frame_ownership_test_fixture.c
    kernel/tests/memory/frame_ownership_test_lifecycle.c
    kernel/tests/memory/frame_ownership_test_handoff.c
)

set(
    MICROS_VM_HANDOFF_CORE_SOURCES
    kernel/vm/vm_handoff_core.c
    kernel/vm/vm_handoff_abi.c
    kernel/vm/vm_handoff_boot.c
    kernel/vm/vm_handoff_load.c
    kernel/vm/vm_handoff_scratch.c
    kernel/vm/vm_handoff_freeze.c
    kernel/vm/vm_handoff_commit.c
    kernel/vm/vm_handoff_release.c
    kernel/vm/vm_handoff_exec.c
    kernel/vm/vm_handoff_fork.c
)

set(
    MICROS_VM_HANDOFF_SYSCALL_SOURCES
    kernel/vm/vm_handoff_syscall.c
    kernel/vm/vm_handoff_syscall_runtime.c
    kernel/vm/vm_handoff_syscall_memory.c
    kernel/vm/vm_handoff_syscall_boot.c
    kernel/vm/vm_handoff_syscall_load.c
    kernel/vm/vm_handoff_syscall_scratch.c
    kernel/vm/vm_handoff_syscall_freeze.c
    kernel/vm/vm_handoff_syscall_release.c
    kernel/vm/vm_handoff_syscall_exec.c
    kernel/vm/vm_handoff_syscall_fork.c
)

set(
    MICROS_VM_SNAPSHOT_SOURCES
    kernel/vm/vm_snapshot.c
    kernel/vm/vm_snapshot_emit.c
    kernel/vm/vm_snapshot_transport.c
    kernel/vm/vm_snapshot_validation.c
)

set(
    MICROS_VM_HANDOFF_CORE_HOST_TEST_SOURCES
    tests/host/vm_handoff_test.c
    tests/host/vm_handoff_test_fixture.c
    tests/host/vm_handoff_abi_test.c
    tests/host/vm_handoff_boot_test.c
    tests/host/vm_handoff_load_test.c
)

set(
    MICROS_VM_BOOTSTRAP_HOST_TEST_SOURCES
    tests/host/vm_bootstrap_test.c
    tests/host/vm_bootstrap_test_fixture.c
    tests/host/vm_bootstrap_abi_test.c
    tests/host/vm_bootstrap_build_test.c
    tests/host/vm_snapshot_transport_test.c
)

set(
    MICROS_VM_HANDOFF_SYSCALL_HOST_TEST_SOURCES
    tests/host/vm_handoff_syscall_test.c
    tests/host/vm_handoff_syscall_test_fixture.c
    tests/host/vm_handoff_syscall_test_boot.c
    tests/host/vm_handoff_syscall_test_load.c
    tests/host/vm_handoff_syscall_test_runtime_backend.c
    tests/host/vm_handoff_syscall_test_boot_backend.c
    tests/host/vm_handoff_syscall_test_load_backend.c
)

set(
    MICROS_ADDRESS_SPACE_HANDOFF_QEMU_TEST_SOURCES
    kernel/tests/memory/address_space_handoff_test.c
    kernel/tests/memory/address_space_handoff_test_fixture.c
    kernel/tests/memory/address_space_handoff_test_setup.c
    kernel/tests/memory/address_space_handoff_test_snapshot.c
    kernel/tests/memory/address_space_handoff_test_handoff.c
    kernel/tests/memory/address_space_handoff_test_runtime.c
    kernel/tests/memory/address_space_handoff_test_syscall.c
    kernel/tests/memory/address_space_handoff_test_tty.c
    kernel/tests/memory/address_space_handoff_test_trap.c
)

set(
    MICROS_PM_CONTROL_CORE_SOURCES
    kernel/pm/pm_control_core.c
    kernel/pm/pm_control_abi.c
    kernel/pm/pm_control_validation.c
    kernel/pm/pm_control_reservation.c
    kernel/pm/pm_control_execution.c
    kernel/pm/pm_control_activation.c
    kernel/pm/pm_control_exit.c
    kernel/pm/pm_control_exec.c
    kernel/pm/pm_control_signal.c
    kernel/pm/pm_control_trace.c
    kernel/pm/pm_control_runtime_core.c
    kernel/pm/pm_control_syscall_core.c
)

set(
    MICROS_PM_CONTROL_TARGET_SOURCES
    kernel/pm/pm_control_runtime.c
    kernel/pm/pm_control_syscall.c
    kernel/pm/pm_control_syscall_runtime.c
    kernel/pm/pm_control_syscall_reservation.c
    kernel/pm/pm_control_syscall_execution.c
    kernel/pm/pm_control_syscall_activation.c
    kernel/pm/pm_control_syscall_exit.c
    kernel/pm/pm_control_syscall_exec.c
    kernel/pm/pm_control_syscall_signal.c
    kernel/pm/pm_control_syscall_trace.c
)

set(
    MICROS_PM_CONTROL_HOST_TEST_SOURCES
    tests/host/pm_control_test.c
    tests/host/pm_control_test_fixture.c
    tests/host/pm_control_abi_test.c
    tests/host/pm_control_syscall_test.c
    tests/host/pm_control_reservation_test.c
    tests/host/pm_control_runtime_test.c
)

set(
    MICROS_PM_CONTROL_EXECUTION_HOST_TEST_SOURCES
    tests/host/pm_control_execution_test.c
    tests/host/pm_control_execution_test_fixture.c
    tests/host/pm_control_execution_prepare_test.c
    tests/host/pm_control_execution_token_test.c
    tests/host/pm_control_execution_exit_test.c
)

set(
    MICROS_PM_CORE_SOURCES
    lib/algorithm/bounded_sort.c
    servers/pm/pm_common.c
    servers/pm/pm_core.c
    servers/pm/pm_protocol.c
    servers/pm/pm_validation.c
    servers/pm/pm_spawn.c
    servers/pm/pm_snapshot.c
    servers/pm/pm_rollback.c
    servers/pm/pm_exit.c
    servers/pm/pm_wait.c
    servers/pm/pm_signal.c
    servers/pm/pm_container.c
)

set(
    MICROS_PM_COORDINATOR_SOURCES
    servers/pm/pm_coordinator.c
    servers/pm/pm_coordinator_protocol.c
    servers/pm/pm_coordinator_peers.c
    servers/pm/pm_coordinator_spawn.c
    servers/pm/pm_coordinator_exec.c
    servers/pm/pm_coordinator_fork.c
    servers/pm/pm_coordinator_signal.c
    servers/pm/pm_coordinator_job.c
    servers/pm/pm_coordinator_cred.c
    servers/pm/pm_coordinator_timer.c
    servers/pm/pm_coordinator_rusage.c
    servers/pm/pm_coordinator_sandbox.c
    servers/pm/pm_coordinator_container.c
    servers/pm/pm_coordinator_ptrace.c
    servers/pm/pm_coordinator_shutdown.c
    servers/pm/pm_coordinator_service.c
    servers/pm/pm_coordinator_rollback.c
    servers/pm/pm_coordinator_requests.c
    servers/pm/pm_coordinator_frontend.c
    servers/pm/pm_coordinator_exit.c
    servers/pm/pm_coordinator_wait.c
)

set(
    MICROS_PM_RUNTIME_BACKEND_SOURCES
    servers/pm/pm_service_backend.c
)

set(
    MICROS_SPAWN_REQUEST_SOURCES
    lib/spawn/spawn_request.c
    lib/spawn/spawn_request_build.c
    lib/spawn/spawn_stack_layout.c
)

set(
    MICROS_APPLICATION_CLIENT_SOURCES
    lib/application/client_common.c
    lib/application/client_pm.c
    lib/application/client_vfs.c
    lib/application/client_vm.c
    lib/vm/vm_dynamic_protocol.c
)

set(
    MICROS_ELF_SPAWN_RESOURCE_SOURCES
    kernel/tests/spawn/elf_spawn_test_compare.c
    kernel/tests/spawn/elf_spawn_test_service_compare.c
)

set(
    MICROS_PM_SERVICE_SOURCES
    servers/pm/pm_service.c
    servers/pm/pm_service_fixture.c
    servers/pm/pm_service_bootstrap.c
    servers/pm/pm_service_requests.c
    servers/pm/pm_service_self_test.c
    servers/pm/pm_service_scratch.c
    servers/pm/pm_init.c
)

set(
    MICROS_PM_CORE_HOST_TEST_SOURCES
    tests/host/pm_test.c
    tests/host/pm_test_fixture.c
    tests/host/pm_protocol_test.c
    tests/host/pm_spawn_test.c
    tests/host/pm_snapshot_test.c
    tests/host/pm_validation_test.c
    tests/host/pm_exit_wait_test.c
    tests/host/pm_model_test.c
    tests/host/pm_model_reference.c
    tests/host/pm_model_operations.c
)

set(
    MICROS_PM_COORDINATOR_HOST_TEST_SOURCES
    tests/host/pm_coordinator_test.c
    tests/host/pm_coordinator_configuration_test.c
    tests/host/pm_coordinator_protocol_test.c
    tests/host/pm_coordinator_spawn_fixture.c
    tests/host/pm_coordinator_spawn_test.c
    tests/host/pm_coordinator_request_test.c
    tests/host/pm_coordinator_exit_fixture.c
    tests/host/pm_coordinator_exit_wait_test.c
    tests/host/pm_coordinator_backend_test.c
    tests/host/pm_coordinator_service_test.c
    servers/rs/rs_core.c
)

set(
    MICROS_SPAWN_ABI_HOST_TEST_SOURCES
    tests/host/spawn_abi_test.c
    tests/host/spawn_abi_test_fixture.c
    tests/host/spawn_request_test.c
    tests/host/spawn_request_build_test.c
    tests/host/application_stack_test.c
    tests/host/vm_elf_test.c
)

set(
    MICROS_PM_SERVICE_QEMU_TEST_SOURCES
    kernel/tests/pm/pm_service_test.c
    kernel/tests/pm/pm_service_test_fixture.c
    kernel/tests/pm/pm_service_test_report.c
)

set(
    MICROS_VM_BOOT_VALIDATION_SOURCES
    lib/vm/vm_boot_validate.c
    lib/vm/vm_keys.c
    lib/vm/vm_load_token.c
)

set(
    MICROS_VM_IMAGE_SOURCES
    servers/vm/vm_image.c
    servers/vm/vm_stack.c
    servers/vm/vm_elf.c
)

set(
    MICROS_VM_CORE_SOURCES
    servers/vm/vm_core.c
    servers/vm/vm_validation.c
    servers/vm/vm_frames.c
    servers/vm/vm_load.c
    servers/vm/vm_exit.c
)

set(
    MICROS_VM_CORE_TEST_FIXTURE_SOURCES
    tests/host/vm_core_test_fixture.c
)

set(
    MICROS_VM_CORE_HOST_TEST_SOURCES
    tests/host/vm_core_test.c
    tests/host/vm_core_boot_test.c
    tests/host/vm_core_load_test.c
    tests/host/vm_core_abort_test.c
    tests/host/vm_core_validation_test.c
)

set(
    MICROS_VM_SERVICE_CORE_SOURCES
    servers/vm/vm_service_core.c
    servers/vm/vm_service_protocol.c
    servers/vm/vm_service_load.c
    servers/vm/vm_service_release.c
)

set(
    MICROS_VM_SERVICE_BACKEND_SOURCES
    servers/vm/vm_service_backend.c
)

set(
    MICROS_VM_SERVICE_HOST_TEST_SOURCES
    tests/host/vm_service_test_fixture.c
    tests/host/vm_service_test.c
    tests/host/vm_service_protocol_test.c
    tests/host/vm_service_backend_test.c
)

set(
    MICROS_ELF_SPAWN_MODEL_SOURCES
    tests/host/elf_spawn_model_test.c
    tests/host/elf_spawn_model_context.c
    tests/host/elf_spawn_model_kernel.c
    tests/host/elf_spawn_model_vm.c
    tests/host/elf_spawn_model_transport.c
    tests/host/elf_spawn_model_operations.c
    tests/host/elf_spawn_model_reference.c
    tests/host/elf_spawn_model_compare.c
)

set(
    MICROS_VM_SERVICE_QEMU_SOURCES
    lib/vm/vm_dynamic_protocol.c
    servers/vm/vm_aslr.c
    servers/vm/vm_region.c
    servers/vm/vm_dynamic.c
    servers/vm/vm_dynamic_runtime.c
    tests/qemu/vm_server.c
    tests/qemu/vm_server_fixture.c
    tests/qemu/vm_server_handoff.c
    tests/qemu/vm_server_probe.c
    tests/qemu/vm_server_tty.c
    tests/qemu/vm_server_scratch.c
    tests/qemu/vm_server_pm.c
    tests/qemu/vm_server_control.c
)

set(
    MICROS_VM_SCRATCH_PREEMPTION_QEMU_TEST_SOURCES
    kernel/tests/vm/vm_scratch_preemption_test.c
    kernel/tests/vm/vm_scratch_preemption_test_fixture.c
    kernel/tests/vm/vm_scratch_preemption_test_runtime.c
    kernel/tests/vm/vm_scratch_preemption_test_report.c
    kernel/tests/vm/vm_scratch_preemption_test_trap.c
)

set(
    MICROS_BOOTSTRAP_MANIFEST_SOURCES
    kernel/boot/bootstrap_manifest.c
    kernel/boot/bootstrap_manifest_common.c
    kernel/boot/bootstrap_manifest_profiles.c
    kernel/boot/bootstrap_transitions.c
)

set(
    MICROS_BOOTSTRAP_IMAGE_SOURCES
    kernel/boot/bootstrap_image.c
)

set(
    MICROS_BOOTSTRAP_RUNTIME_SOURCES
    kernel/boot/bootstrap_runtime.c
    kernel/boot/bootstrap_runtime_state.c
    kernel/boot/bootstrap_preparation.c
    kernel/boot/bootstrap_preparation_image.c
    kernel/boot/bootstrap_preparation_rollback.c
    kernel/boot/bootstrap_runtime_validation.c
    kernel/boot/bootstrap_reincarnate.c
    kernel/boot/bootstrap_diagnostics.c
)

set(
    MICROS_BOOTSTRAP_SYSCALL_SOURCES
    kernel/boot/bootstrap_syscall.c
    kernel/boot/bootstrap_syscall_common.c
    kernel/boot/bootstrap_syscall_release.c
    kernel/boot/bootstrap_syscall_ready.c
    kernel/boot/bootstrap_syscall_complete.c
    kernel/boot/bootstrap_syscall_failure.c
)

set(
    MICROS_BOOT_FOUNDATION_SOURCES
    kernel/boot/main.c
    kernel/boot/boot_foundation.c
    kernel/boot/boot_component_tests.c
)

set(
    MICROS_BOOTSTRAP_LAUNCHER_SOURCES
    tests/qemu/bootstrap_launcher.c
    tests/qemu/bootstrap_launcher_common.c
    tests/qemu/bootstrap_launcher_manifest.c
    tests/qemu/bootstrap_launcher_protocol.c
    tests/qemu/bootstrap_launcher_control.c
)

set(
    MICROS_BOOTSTRAP_MANIFEST_HOST_TEST_SOURCES
    tests/host/bootstrap_manifest_test.c
    tests/host/bootstrap_manifest_fixture.c
    tests/host/bootstrap_manifest_acceptance_test.c
    tests/host/bootstrap_manifest_topology_test.c
    tests/host/bootstrap_manifest_tty_test.c
    tests/host/bootstrap_runtime_test.c
    tests/host/bootstrap_runtime_model.c
    tests/host/bootstrap_runtime_reference.c
)

set(
    MICROS_BOOTSTRAP_CONTROL_HOST_TEST_SOURCES
    tests/host/bootstrap_control_test.c
    tests/host/bootstrap_control_fixture.c
    tests/host/bootstrap_control_abi_test.c
    tests/host/bootstrap_control_lifecycle_test.c
    tests/host/bootstrap_control_completion_test.c
    tests/host/bootstrap_control_image_catalog_test.c
)

set(
    MICROS_FDT_HOST_TEST_SOURCES
    tests/host/fdt_test.c
    tests/host/fdt_test_fixture.c
    tests/host/fdt_header_test.c
    tests/host/fdt_memory_test.c
    tests/host/fdt_platform_test.c
)

set(
    MICROS_SCHEDULER_CORE_SOURCES
    kernel/scheduler/scheduler_core.c
    kernel/scheduler/scheduler_core_queue.c
    kernel/scheduler/scheduler_core_validate.c
    kernel/scheduler/scheduler_core_policy.c
    kernel/scheduler/scheduler_core_ipc.c
    kernel/scheduler/scheduler_core_ipc_transition.c
    kernel/scheduler/scheduler_core_return_plan.c
    kernel/scheduler/scheduler_core_return.c
    kernel/scheduler/scheduler_core_accounting.c
    kernel/scheduler/load_accounting.c
    kernel/perf/perf_core.c
    kernel/platform/platform_info.c
)

set(
    MICROS_SCHEDULER_RUNTIME_SOURCES
    kernel/scheduler/scheduler.c
    kernel/scheduler/scheduler_context.c
    kernel/scheduler/scheduler_completion.c
    kernel/scheduler/scheduler_return.c
    kernel/scheduler/scheduler_interrupt.c
    kernel/scheduler/scheduler_idle.c
    kernel/scheduler/sched_control_core.c
    kernel/scheduler/sched_control_syscall.c
    kernel/perf/perf_runtime.c
    kernel/tests/scheduler/scheduler_test_support.c
)

set(
    MICROS_BLK_RUNTIME_SOURCES
    kernel/blk/virtio_blk_mmio.c
    kernel/blk/blk_control_core.c
    kernel/blk/blk_control_syscall.c
    kernel/net/virtio_net_mmio.c
    kernel/net/net_control_core.c
    kernel/net/net_control_syscall.c
    kernel/platform/virtio_rng_mmio.c
    kernel/platform/virtio_9p_mmio.c
    kernel/platform/platform_control_core.c
    kernel/platform/platform_control_syscall.c
    kernel/irq/irq_core.c
    kernel/irq/irq_runtime.c
    kernel/irq/irq_syscall.c
)

set(
    MICROS_MFS_CORE_SOURCES
    servers/mfs/mfs_core.c
    servers/mfs/mfs_inode.c
    servers/mfs/mfs_io.c
    servers/mfs/mfs_lock.c
    servers/mfs/mfs_mount.c
    servers/mfs/mfs_namespace.c
    servers/mfs/mfs_recovery.c
    servers/mfs/mfs_storage.c
)

set(
    MICROS_NET_CORE_SOURCES
    servers/net/net_core.c
    servers/net/net_eth_arp.c
    servers/net/net_ipv4.c
    servers/net/net_ipv6.c
    servers/net/net_udp.c
    servers/net/net_tcp.c
    servers/net/net_dhcp.c
    servers/net/net_route.c
    servers/net/net_fw.c
    servers/net/net_wg_crypto.c
    servers/net/net_wg.c
    servers/net/net_ns_nat.c
)

set(
    MICROS_SCHEDULER_QEMU_TEST_SOURCES
    kernel/tests/scheduler/scheduler_test.c
    kernel/tests/scheduler/scheduler_test_state.c
    kernel/tests/scheduler/scheduler_test_fixture.c
    kernel/tests/scheduler/scheduler_test_completion.c
    kernel/tests/scheduler/scheduler_test_interrupt.c
    kernel/tests/scheduler/scheduler_test_trap.c
    kernel/tests/scheduler/scheduler_test_finish.c
)

set(
    MICROS_SCHEDULER_INVALID_QEMU_TEST_SOURCES
    kernel/tests/scheduler/scheduler_invalid_test.c
    kernel/tests/scheduler/scheduler_invalid_test_state.c
    kernel/tests/scheduler/scheduler_invalid_test_fixture.c
    kernel/tests/scheduler/scheduler_invalid_test_observation.c
)

set(
    MICROS_SCHEDULER_HOST_TEST_SOURCES
    tests/host/scheduler_test.c
    tests/host/scheduler_test_fixture.c
    tests/host/scheduler_queue_test.c
    tests/host/scheduler_return_test.c
    tests/host/scheduler_accounting_test.c
)

set(
    MICROS_SCHEDULER_MODEL_HOST_TEST_SOURCES
    tests/host/scheduler_model_test.c
    tests/host/scheduler_model_fixture.c
    tests/host/scheduler_model_reference.c
    tests/host/scheduler_model_projection.c
    tests/host/scheduler_model_prelude.c
    tests/host/scheduler_model_operations.c
)

set(
    MICROS_TRAP_SOURCES
    kernel/trap/trap.c
    kernel/trap/trap_context.c
    kernel/trap/trap_user.c
    kernel/trap/trap_interrupt.c
    kernel/trap/trap_syscall.c
    kernel/trap/trap_fault.c
    kernel/tests/trap/trap_test.c
    kernel/trap/trap_test_hooks.c
)

set(
    MICROS_SYSCALL_SOURCES
    kernel/trap/syscall.c
    kernel/trap/syscall_decode.c
    kernel/trap/syscall_context.c
)

set(
    MICROS_USER_RUNTIME_KERNEL_TEST_SOURCES
    kernel/tests/runtime/user_runtime_test.c
    kernel/tests/runtime/user_runtime_test_state.c
    kernel/tests/runtime/user_runtime_test_image.c
    kernel/tests/runtime/user_runtime_test_setup.c
    kernel/tests/runtime/user_runtime_test_trap.c
    kernel/tests/runtime/user_runtime_test_cleanup.c
    kernel/tests/runtime/user_runtime_test_report.c
)

set(
    MICROS_USER_RUNTIME_SERVICE_TEST_SOURCES
    tests/qemu/user_runtime_service.c
    tests/qemu/user_runtime_service_common.c
    tests/qemu/user_runtime_client.c
    tests/qemu/user_runtime_responders.c
)

set(
    MICROS_RUNTIME_HOST_TEST_SOURCES
    tests/host/runtime_test.c
    tests/host/runtime_test_fixture.c
    tests/host/runtime_wrapper_test.c
)
