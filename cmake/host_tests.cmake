# Native host ASan/UBSan unit/model CTests and host test tiers (Milestone 16).

enable_testing()

add_executable(
    fdt_test
    kernel/platform/fdt.c
    kernel/platform/platform_info.c
    ${MICROS_FDT_HOST_TEST_SOURCES}
)
add_executable(
    frame_allocator_test
    kernel/memory/frame_allocator.c
    ${MICROS_FRAME_ALLOCATOR_HOST_TEST_SOURCES}
)
add_executable(
    sv39_test
    kernel/memory/sv39.c
    tests/host/sv39_test.c
)
add_executable(
    kernel_objects_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_KERNEL_OBJECT_HOST_TEST_SOURCES}
)
add_executable(
    frame_ownership_test
    kernel/memory/frame_allocator.c
    lib/vm/vm_keys.c
    ${MICROS_FRAME_OWNERSHIP_SOURCES}
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_FRAME_OWNERSHIP_HOST_TEST_SOURCES}
)
add_executable(
    scheduler_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    tests/host/ipc_current_guard_test.c
    ${MICROS_SCHEDULER_MODEL_HOST_TEST_SOURCES}
    ${MICROS_SCHEDULER_HOST_TEST_SOURCES}
)
add_executable(
    endpoint_test
    lib/vm/vm_keys.c
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    kernel/grant/grant.c
    kernel/grant/grant_copy_core.c
    lib/runtime/memory.c
    kernel/memory/sv39.c
    ${MICROS_USER_ADDRESS_SPACE_CORE_SOURCES}
    ${MICROS_IPC_CORE_SOURCES}
    tests/host/ipc_abi_test.c
    ${MICROS_IPC_CALL_HOST_TEST_SOURCES}
    ${MICROS_IPC_CLOSE_HOST_TEST_SOURCES}
    tests/host/ipc_deadlock_test.c
    tests/host/ipc_delivery_test.c
    ${MICROS_GRANT_HOST_TEST_SOURCES}
    tests/host/grant_copy_test.c
    tests/host/grant_syscall_core_test.c
    ${MICROS_USER_ADDRESS_SPACE_HOST_TEST_SOURCES}
    ${MICROS_IPC_NOTIFY_HOST_TEST_SOURCES}
    ${MICROS_IPC_OPERATION_HOST_TEST_SOURCES}
    tests/host/ipc_queue_test.c
    tests/host/ipc_queue_mutation_test.c
    ${MICROS_IPC_REPLY_HOST_TEST_SOURCES}
    tests/host/ipc_state_test.c
    ${MICROS_ENDPOINT_MODEL_HOST_TEST_SOURCES}
    ${MICROS_ENDPOINT_HOST_TEST_SOURCES}
)
add_executable(
    ipc_model_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    kernel/grant/grant.c
    kernel/grant/grant_copy_core.c
    lib/runtime/memory.c
    ${MICROS_IPC_CORE_SOURCES}
    ${MICROS_ENDPOINT_MODEL_HOST_TEST_SOURCES}
    ${MICROS_GRANT_HOST_TEST_SOURCES}
    tests/host/grant_copy_test.c
    ${MICROS_IPC_CLOSE_HOST_TEST_SOURCES}
    tests/host/ipc_model_main.c
    ${MICROS_IPC_MODEL_HOST_TEST_SOURCES}
    ${MICROS_IPC_NOTIFY_HOST_TEST_SOURCES}
)
add_executable(
    runtime_test
    lib/runtime/memory.c
    lib/runtime/runtime.c
    tests/qemu/bootstrap_launcher_control.c
    ${MICROS_RUNTIME_HOST_TEST_SOURCES}
)
add_executable(
    bootstrap_test
    lib/runtime/memory.c
    kernel/platform/platform_info.c
    ${MICROS_BOOTSTRAP_MANIFEST_SOURCES}
    ${MICROS_BOOTSTRAP_MANIFEST_HOST_TEST_SOURCES}
)
add_executable(
    bootstrap_control_test
    lib/runtime/memory.c
    kernel/boot/bootstrap_control_core.c
    ${MICROS_BOOTSTRAP_IMAGE_SOURCES}
    ${MICROS_BOOTSTRAP_MANIFEST_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_IPC_CORE_SOURCES}
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_BOOTSTRAP_CONTROL_HOST_TEST_SOURCES}
)
add_executable(
    vm_bootstrap_test
    lib/runtime/memory.c
    kernel/platform/platform_info.c
    kernel/vm/vm_snapshot_transport.c
    kernel/memory/frame_allocator.c
    ${MICROS_FRAME_OWNERSHIP_SOURCES}
    kernel/vm/vm_bootstrap.c
    ${MICROS_VM_HANDOFF_CORE_SOURCES}
    ${MICROS_VM_BOOT_VALIDATION_SOURCES}
    ${MICROS_VM_HANDOFF_CORE_HOST_TEST_SOURCES}
    ${MICROS_VM_BOOTSTRAP_HOST_TEST_SOURCES}
)
add_executable(
    pm_test
    lib/runtime/memory.c
    lib/vm/vm_keys.c
    lib/vm/vm_load_token.c
    kernel/memory/frame_allocator.c
    ${MICROS_FRAME_OWNERSHIP_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_IPC_CORE_SOURCES}
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_PM_CONTROL_CORE_SOURCES}
    kernel/thread/thread_control_core.c
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_VM_HANDOFF_CORE_SOURCES}
    ${MICROS_PM_CORE_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_PM_CONTROL_HOST_TEST_SOURCES}
    ${MICROS_PM_CONTROL_EXECUTION_HOST_TEST_SOURCES}
    ${MICROS_PM_CORE_HOST_TEST_SOURCES}
)
add_executable(
    pm_coordinator_test
    lib/runtime/memory.c
    ${MICROS_PM_CORE_SOURCES}
    ${MICROS_PM_COORDINATOR_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
    servers/pm/pm_control.c
    lib/runtime/runtime.c
    ${MICROS_PM_COORDINATOR_HOST_TEST_SOURCES}
)
target_include_directories(
    pm_coordinator_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(pm_coordinator_test PRIVATE c_std_17)
target_compile_options(
    pm_coordinator_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
if(
    MICROS_ENABLE_SANITIZERS
    AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU"
)
    target_compile_options(
        pm_coordinator_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        pm_coordinator_test
        PRIVATE -fsanitize=address,undefined
    )
endif()
add_executable(
    spawn_abi_test
    lib/runtime/memory.c
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VM_IMAGE_SOURCES}
    ${MICROS_SPAWN_ABI_HOST_TEST_SOURCES}
)
add_executable(
    application_runtime_test
    lib/runtime/memory.c
    lib/runtime/application.c
    lib/runtime/application_stack.c
    lib/runtime/runtime.c
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VM_IMAGE_SOURCES}
    tests/host/spawn_abi_test_fixture.c
    tests/host/application_runtime_test.c
    tests/host/application_runtime_test_fixture.c
    tests/host/application_runtime_frontend_test.c
)
target_include_directories(
    application_runtime_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(application_runtime_test PRIVATE c_std_17)
target_compile_options(
    application_runtime_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
        application_runtime_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        application_runtime_test
        PRIVATE
            -fsanitize=address,undefined
    )
endif()
add_executable(
    elf_spawn_fixture_test
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_ELF_SPAWN_RESOURCE_SOURCES}
    tests/qemu/elf_spawn_request.c
    tests/qemu/elf_spawn_client.c
    tests/qemu/elf_spawn_client_vfs.c
    tests/host/elf_spawn_fixture_test.c
    tests/host/elf_spawn_resource_test.c
    tests/host/elf_spawn_client_test.c
)
target_include_directories(
    elf_spawn_fixture_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(elf_spawn_fixture_test PRIVATE c_std_17)
target_compile_definitions(elf_spawn_fixture_test PRIVATE MICROS_BUILD_ELF_SPAWN_TEST=1)
target_compile_options(
    elf_spawn_fixture_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
        elf_spawn_fixture_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        elf_spawn_fixture_test
        PRIVATE
            -fsanitize=address,undefined
    )
endif()
add_executable(
    vm_core_test
    lib/runtime/memory.c
    kernel/memory/frame_allocator.c
    ${MICROS_FRAME_OWNERSHIP_SOURCES}
    kernel/vm/vm_bootstrap.c
    ${MICROS_VM_BOOT_VALIDATION_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VM_IMAGE_SOURCES}
    ${MICROS_VM_CORE_SOURCES}
    ${MICROS_VM_CORE_HOST_TEST_SOURCES}
    ${MICROS_VM_CORE_TEST_FIXTURE_SOURCES}
    ${MICROS_VM_SERVICE_CORE_SOURCES}
    ${MICROS_VM_SERVICE_BACKEND_SOURCES}
    ${MICROS_VM_SERVICE_HOST_TEST_SOURCES}
    lib/runtime/runtime.c
)
add_executable(
    elf_spawn_model_test
    lib/runtime/memory.c
    kernel/memory/frame_allocator.c
    ${MICROS_FRAME_OWNERSHIP_SOURCES}
    kernel/vm/vm_bootstrap.c
    ${MICROS_VM_BOOT_VALIDATION_SOURCES}
    ${MICROS_VM_IMAGE_SOURCES}
    ${MICROS_VM_CORE_SOURCES}
    ${MICROS_VM_SERVICE_CORE_SOURCES}
    ${MICROS_VM_CORE_TEST_FIXTURE_SOURCES}
    ${MICROS_PM_CORE_SOURCES}
    ${MICROS_PM_COORDINATOR_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    servers/vfs/vfs_service_core.c
    ${MICROS_ELF_SPAWN_MODEL_SOURCES}
)
target_include_directories(
    elf_spawn_model_test
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(elf_spawn_model_test PRIVATE c_std_17)
target_compile_options(
    elf_spawn_model_test
    PRIVATE -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -Wstrict-prototypes
)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
        elf_spawn_model_test PRIVATE -fno-omit-frame-pointer -fsanitize=address,undefined
    )
    target_link_options(elf_spawn_model_test PRIVATE -fsanitize=address,undefined)
endif()
add_executable(
    ramfs_seed_test
    lib/runtime/memory.c
    lib/algorithm/bounded_sort.c
    servers/ramfs/ramfs_seed.c
    ${MICROS_RAMFS_SEED_HOST_TEST_SOURCES}
)
add_dependencies(ramfs_seed_test ramfs_seed_image)
add_executable(
    ramfs_test
    lib/runtime/memory.c
    lib/algorithm/bounded_sort.c
    ${MICROS_RAMFS_CORE_SOURCES}
    servers/ramfs/ramfs_seed.c
    ${MICROS_RAMFS_HOST_TEST_SOURCES}
)
add_dependencies(ramfs_test ramfs_seed_image)
add_executable(
    ramfs_model_test
    lib/runtime/memory.c
    lib/algorithm/bounded_sort.c
    ${MICROS_RAMFS_CORE_SOURCES}
    servers/ramfs/ramfs_seed.c
    ${MICROS_RAMFS_MODEL_HOST_TEST_SOURCES}
)
add_dependencies(ramfs_model_test ramfs_seed_image)
add_executable(
    vfs_test
    lib/runtime/memory.c
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    ${MICROS_VFS_CORE_TEST_SOURCES}
    ${MICROS_VFS_SPAWN_TEST_SOURCES}
)
add_executable(
    vfs_model_test
    lib/runtime/memory.c
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    ${MICROS_VFS_MODEL_TEST_SOURCES}
)
add_executable(
    vfs_service_test
    lib/runtime/memory.c
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_PORTABLE_SOURCES}
    servers/vfs/vfs_service_core.c
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    ${MICROS_VFS_SERVICE_TEST_SOURCES}
)
add_executable(
    tty_test
    lib/runtime/memory.c
    kernel/boot/bootstrap_manifest_common.c
    kernel/boot/bootstrap_transitions.c
    kernel/platform/platform_info.c
    kernel/platform/plic_core.c
    kernel/tty/tty_control_core.c
    kernel/tty/tty_control_syscall_core.c
    kernel/tty/tty_handoff_core.c
    ${MICROS_TTY_HANDOFF_RUNTIME_SOURCES}
    kernel/tty/uart_console_core.c
    servers/tty/tty_core.c
    lib/tty/tty_ldisc.c
    tests/host/plic_test.c
    tests/host/tty_control_test.c
    ${MICROS_TTY_HANDOFF_HOST_TEST_SOURCES}
    tests/host/tty_test.c
)
add_executable(
    tty_service_test
    lib/runtime/memory.c
    servers/tty/tty_core.c
    lib/tty/tty_ldisc.c
    servers/tty/tty_uart.c
    servers/tty/tty_uart_bus.c
    ${MICROS_TTY_SERVICE_CORE_SOURCES}
    tests/host/tty_service_test.c
    tests/host/tty_output_drain_test.c
    tests/qemu/tty_output_drain.c
)
target_compile_definitions(tty_service_test PRIVATE MICROS_TEST_TTY_OUTPUT_DRAIN=1)
add_executable(
    tty_uart_test
    lib/runtime/memory.c
    servers/tty/tty_core.c
    lib/tty/tty_ldisc.c
    servers/tty/tty_uart.c
    tests/host/tty_uart_test.c
)
add_executable(
    tty_model_test
    lib/runtime/memory.c
    servers/tty/tty_core.c
    lib/tty/tty_ldisc.c
    ${MICROS_TTY_SERVICE_CORE_SOURCES}
    servers/tty/tty_uart.c
    ${MICROS_TTY_MODEL_TEST_SOURCES}
)
add_executable(
    tty_service_control_test
    servers/tty/tty_control.c
    tests/host/tty_service_control_test.c
)
add_executable(
    vm_handoff_syscall_test
    lib/runtime/memory.c
    kernel/platform/platform_info.c
    lib/vm/vm_keys.c
    lib/vm/vm_load_token.c
    kernel/memory/frame_allocator.c
    ${MICROS_FRAME_OWNERSHIP_SOURCES}
    kernel/tty/tty_handoff_core.c
    kernel/thread/thread_control_core.c
    ${MICROS_VM_HANDOFF_CORE_SOURCES}
    ${MICROS_VM_HANDOFF_SYSCALL_SOURCES}
    ${MICROS_VM_HANDOFF_SYSCALL_HOST_TEST_SOURCES}
)
add_executable(
    tty_interrupt_test
    lib/runtime/memory.c
    kernel/platform/platform_info.c
    kernel/tty/tty_handoff_core.c
    kernel/tty/tty_interrupt.c
    tests/host/tty_interrupt_test.c
)
add_executable(
    tty_control_syscall_test
    lib/runtime/memory.c
    kernel/platform/platform_info.c
    kernel/tty/tty_control_core.c
    kernel/tty/tty_control_syscall.c
    kernel/tty/tty_handoff_core.c
    ${MICROS_TTY_CONTROL_SYSCALL_HOST_TEST_SOURCES}
)
add_executable(
    tty_fault_test
    kernel/tty/tty_fault.c
    tests/host/tty_fault_test.c
)
add_executable(
    trap_route_test
    kernel/trap/trap_route_core.c
    tests/host/trap_route_test.c
)
target_include_directories(
    vm_handoff_syscall_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_interrupt_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    trap_route_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_control_syscall_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/host/stubs"
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_fault_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(
    vm_handoff_syscall_test
    PRIVATE
        c_std_17
)
target_compile_features(tty_interrupt_test PRIVATE c_std_17)
target_compile_features(trap_route_test PRIVATE c_std_17)
target_compile_features(tty_control_syscall_test PRIVATE c_std_17)
target_compile_features(tty_fault_test PRIVATE c_std_17)
target_compile_options(
    vm_handoff_syscall_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_interrupt_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    trap_route_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_control_syscall_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_fault_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_include_directories(
    fdt_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    frame_allocator_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    sv39_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    kernel_objects_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    frame_ownership_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    scheduler_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    endpoint_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    ipc_model_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    runtime_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    bootstrap_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    bootstrap_control_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    vm_bootstrap_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    pm_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    spawn_abi_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    vm_core_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    ramfs_seed_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    ramfs_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    ramfs_model_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    vfs_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    vfs_model_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    vfs_service_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_service_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_uart_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_model_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(
    tty_service_control_test
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(fdt_test PRIVATE c_std_17)
target_compile_features(frame_allocator_test PRIVATE c_std_17)
target_compile_features(sv39_test PRIVATE c_std_17)
target_compile_features(kernel_objects_test PRIVATE c_std_17)
target_compile_features(frame_ownership_test PRIVATE c_std_17)
target_compile_features(scheduler_test PRIVATE c_std_17)
target_compile_features(endpoint_test PRIVATE c_std_17)
target_compile_features(ipc_model_test PRIVATE c_std_17)
target_compile_features(runtime_test PRIVATE c_std_17)
target_compile_features(bootstrap_test PRIVATE c_std_17)
target_compile_features(bootstrap_control_test PRIVATE c_std_17)
target_compile_features(vm_bootstrap_test PRIVATE c_std_17)
target_compile_features(pm_test PRIVATE c_std_17)
target_compile_features(spawn_abi_test PRIVATE c_std_17)
target_compile_features(vm_core_test PRIVATE c_std_17)
target_compile_features(ramfs_seed_test PRIVATE c_std_17)
target_compile_features(ramfs_test PRIVATE c_std_17)
target_compile_features(ramfs_model_test PRIVATE c_std_17)
target_compile_features(vfs_test PRIVATE c_std_17)
target_compile_features(vfs_model_test PRIVATE c_std_17)
target_compile_features(vfs_service_test PRIVATE c_std_17)
target_compile_definitions(
    vfs_test
    PRIVATE
        MICROS_BUILD_VFS_SERVICE_TEST=1
)
target_compile_definitions(
    vfs_model_test
    PRIVATE
        MICROS_BUILD_VFS_SERVICE_TEST=1
)
target_compile_definitions(
    vfs_service_test
    PRIVATE
        MICROS_BUILD_VFS_SERVICE_TEST=1
)
target_compile_features(tty_test PRIVATE c_std_17)
target_compile_features(tty_service_test PRIVATE c_std_17)
target_compile_features(tty_uart_test PRIVATE c_std_17)
target_compile_features(tty_model_test PRIVATE c_std_17)
target_compile_features(tty_service_control_test PRIVATE c_std_17)
target_compile_options(
    fdt_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    frame_allocator_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    sv39_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    kernel_objects_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    frame_ownership_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    scheduler_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    endpoint_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    ipc_model_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    runtime_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    bootstrap_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    bootstrap_control_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    vm_bootstrap_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    pm_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    spawn_abi_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    vm_core_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    ramfs_seed_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    ramfs_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    ramfs_model_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    vfs_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    vfs_model_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    vfs_service_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_service_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_uart_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_model_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)
target_compile_options(
    tty_service_control_test
    PRIVATE
        -Wall
        -Wextra
        -Werror
        -Wpedantic
        -Wmissing-prototypes
        -Wstrict-prototypes
)

if(
    MICROS_ENABLE_SANITIZERS
    AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU"
)
    target_compile_options(
        fdt_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(fdt_test PRIVATE -fsanitize=address,undefined)
    target_compile_options(
        frame_allocator_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        frame_allocator_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        sv39_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(sv39_test PRIVATE -fsanitize=address,undefined)
    target_compile_options(
        kernel_objects_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        kernel_objects_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        frame_ownership_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        frame_ownership_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        scheduler_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        scheduler_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        endpoint_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        endpoint_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        ipc_model_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        ipc_model_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        runtime_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        runtime_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        bootstrap_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        bootstrap_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        bootstrap_control_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        bootstrap_control_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        vm_bootstrap_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        vm_bootstrap_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        pm_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        pm_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        spawn_abi_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        spawn_abi_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        vm_core_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        vm_core_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        ramfs_seed_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        ramfs_seed_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        ramfs_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        ramfs_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        ramfs_model_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        ramfs_model_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        vfs_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        vfs_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        vfs_model_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        vfs_model_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        vfs_service_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        vfs_service_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_service_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_service_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_uart_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_uart_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_model_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_model_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_service_control_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_service_control_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        vm_handoff_syscall_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        vm_handoff_syscall_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_interrupt_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_interrupt_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        trap_route_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        trap_route_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_control_syscall_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_control_syscall_test
        PRIVATE
            -fsanitize=address,undefined
    )
    target_compile_options(
        tty_fault_test
        PRIVATE
            -fno-omit-frame-pointer
            -fsanitize=address,undefined
    )
    target_link_options(
        tty_fault_test
        PRIVATE
            -fsanitize=address,undefined
    )
endif()

foreach(
    kernel_consumer
    IN ITEMS
        bootstrap_control_test
        bootstrap_test
        elf_spawn_fixture_test
        elf_spawn_model_test
        endpoint_test
        fdt_test
        frame_allocator_test
        frame_ownership_test
        ipc_model_test
        kernel_objects_test
        pm_test
        scheduler_test
        sv39_test
        trap_route_test
        tty_control_syscall_test
        tty_fault_test
        tty_interrupt_test
        tty_test
        vm_bootstrap_test
        vm_core_test
        vm_handoff_syscall_test
)
    foreach(
        kernel_directory
        IN ITEMS
            boot
            diagnostic
            endpoint
            execution
            grant
            ipc
            memory
            objects
            platform
            pm
            scheduler
            trap
            tty
            vm
            tests/boot
            tests/endpoint
            tests/execution
            tests/grant
            tests/ipc
            tests/memory
            tests/objects
            tests/pm
            tests/ramfs
            tests/runtime
            tests/scheduler
            tests/spawn
            tests/trap
            tests/tty
            tests/vfs
            tests/vm
    )
        target_compile_options(
            "${kernel_consumer}"
            PRIVATE
                "$<$<COMPILE_LANGUAGE:C>:-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/kernel/${kernel_directory}/=${CMAKE_CURRENT_SOURCE_DIR}/kernel/>"
        )
    endforeach()
endforeach()

add_test(NAME fdt-parser COMMAND fdt_test)
add_test(NAME frame-allocator COMMAND frame_allocator_test)
add_test(NAME sv39-encoding COMMAND sv39_test)
add_test(NAME kernel-objects COMMAND kernel_objects_test)
add_test(NAME frame-ownership COMMAND frame_ownership_test)
add_test(NAME scheduler-core COMMAND scheduler_test)
add_test(NAME endpoint-profile COMMAND endpoint_test)
add_test(NAME ipc-model COMMAND ipc_model_test)
add_test(NAME user-runtime COMMAND runtime_test)
add_test(NAME application-runtime COMMAND application_runtime_test)
add_test(NAME elf-spawn-fixture COMMAND elf_spawn_fixture_test)
add_test(NAME bootstrap-manifest COMMAND bootstrap_test)
add_test(NAME bootstrap-control COMMAND bootstrap_control_test)
add_test(NAME vm-bootstrap COMMAND vm_bootstrap_test)
add_test(NAME pm-lifecycle COMMAND pm_test)
add_test(NAME pm-coordinator COMMAND pm_coordinator_test)
add_test(NAME spawn-abi COMMAND spawn_abi_test)
add_test(NAME vm-core COMMAND vm_core_test)
add_test(NAME elf-spawn-model COMMAND elf_spawn_model_test)
set_tests_properties(elf-spawn-model PROPERTIES LABELS slow)
add_test(
    NAME ramfs-seed
    COMMAND ramfs_seed_test "${MICROS_RAMFS_SEED_IMAGE}"
)
add_test(
    NAME ramfs-core
    COMMAND ramfs_test "${MICROS_RAMFS_SEED_IMAGE}"
)
add_test(NAME ramfs-model COMMAND ramfs_model_test)
add_test(NAME vfs-core COMMAND vfs_test)
add_test(NAME vfs-model COMMAND vfs_model_test)
add_test(NAME vfs-service-core COMMAND vfs_service_test)
add_test(NAME tty-core COMMAND tty_test)
add_test(NAME tty-service-core COMMAND tty_service_test)
add_test(NAME tty-uart COMMAND tty_uart_test)
add_test(NAME tty-model COMMAND tty_model_test)
add_test(NAME tty-service-control COMMAND tty_service_control_test)
add_test(
    NAME vm-handoff-syscall
    COMMAND vm_handoff_syscall_test
)
add_test(NAME tty-interrupt COMMAND tty_interrupt_test)
add_test(NAME trap-route COMMAND trap_route_test)
add_test(
    NAME tty-control-syscall
    COMMAND tty_control_syscall_test
)
add_test(NAME tty-owner-fault COMMAND tty_fault_test)
set_tests_properties(ipc-model PROPERTIES LABELS slow)
set_tests_properties(tty-model PROPERTIES LABELS slow)
set_tests_properties(ramfs-model PROPERTIES LABELS slow)
set_tests_properties(vfs-model PROPERTIES LABELS slow)

add_custom_target(
    test-unit-fast
    COMMAND
        "${CMAKE_CTEST_COMMAND}"
        --test-dir
        "${CMAKE_BINARY_DIR}"
        --output-on-failure
        -LE
        slow
    COMMAND
        "${MICROS_PYTHON}"
        ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_host_tests.py"
        --tier
        fast
    DEPENDS
        fdt_test
        frame_allocator_test
        sv39_test
        kernel_objects_test
        frame_ownership_test
        scheduler_test
        endpoint_test
        runtime_test
        application_runtime_test
        elf_spawn_fixture_test
        bootstrap_test
        bootstrap_control_test
        vm_bootstrap_test
        pm_test
        pm_coordinator_test
        spawn_abi_test
        vm_core_test
        ramfs_seed_test
        ramfs_test
        vfs_test
        vfs_service_test
        tty_test
        tty_service_test
        tty_uart_test
        tty_service_control_test
        vm_handoff_syscall_test
        tty_interrupt_test
        trap_route_test
        tty_control_syscall_test
        tty_fault_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)

add_custom_target(
    test-ipc-model
    COMMAND
        "${CMAKE_CTEST_COMMAND}"
        --test-dir
        "${CMAKE_BINARY_DIR}"
        --output-on-failure
        -R
        ipc-model
    DEPENDS ipc_model_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)

add_custom_target(
    test-tty-model
    COMMAND
        "${CMAKE_CTEST_COMMAND}"
        --test-dir
        "${CMAKE_BINARY_DIR}"
        --output-on-failure
        -R
        tty-model
    DEPENDS tty_model_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)

add_custom_target(
    test-ramfs-model
    COMMAND
        "${CMAKE_CTEST_COMMAND}"
        --test-dir
        "${CMAKE_BINARY_DIR}"
        --output-on-failure
        -R
        ramfs-model
    DEPENDS ramfs_model_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)

add_custom_target(
    test-vfs-model
    COMMAND
        "${CMAKE_CTEST_COMMAND}"
        --test-dir
        "${CMAKE_BINARY_DIR}"
        --output-on-failure
        -R
        vfs-model
    DEPENDS vfs_model_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)

add_custom_target(
    test-elf-spawn-model
    COMMAND
        "${CMAKE_CTEST_COMMAND}"
        --test-dir
        "${CMAKE_BINARY_DIR}"
        --output-on-failure
        -R
        elf-spawn-model
    DEPENDS elf_spawn_model_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)

add_custom_target(
    test-unit
    COMMAND
        "${CMAKE_CTEST_COMMAND}"
        --test-dir
        "${CMAKE_BINARY_DIR}"
        --output-on-failure
    COMMAND
        "${MICROS_PYTHON}"
        ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_host_tests.py"
        --tier
        full
    DEPENDS
        fdt_test
        frame_allocator_test
        sv39_test
        kernel_objects_test
        frame_ownership_test
        scheduler_test
        endpoint_test
        ipc_model_test
        runtime_test
        application_runtime_test
        elf_spawn_fixture_test
        bootstrap_test
        bootstrap_control_test
        vm_bootstrap_test
        pm_test
        pm_coordinator_test
        elf_spawn_model_test
        spawn_abi_test
        vm_core_test
        ramfs_seed_test
        ramfs_test
        ramfs_model_test
        vfs_test
        vfs_model_test
        vfs_service_test
        tty_test
        tty_service_test
        tty_uart_test
        tty_model_test
        tty_service_control_test
        vm_handoff_syscall_test
        tty_interrupt_test
        trap_route_test
        tty_control_syscall_test
        tty_fault_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)
add_executable(
    diagnostic_history_test
    tests/host/diagnostic_history_test.c
    tests/host/diagnostic_control_test.c
    tests/host/tty_diagnostic_test.c
    tests/qemu/diagnostic_history_tty.c
    kernel/diagnostic/diagnostic_history_core.c
    kernel/diagnostic/diagnostic_control_core.c
    kernel/platform/platform_info.c
    kernel/tty/tty_control_core.c
    servers/tty/tty_diagnostic.c
    servers/tty/tty_control.c
    servers/tty/tty_core.c
    lib/tty/tty_ldisc.c
    servers/tty/tty_uart.c
    ${MICROS_TTY_SERVICE_CORE_SOURCES}
    lib/runtime/memory.c
    tests/work/work_counts.c
)
target_include_directories(diagnostic_history_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(diagnostic_history_test PRIVATE c_std_17)
target_compile_options(diagnostic_history_test PRIVATE -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -Wstrict-prototypes)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(diagnostic_history_test PRIVATE -fno-omit-frame-pointer -fsanitize=address,undefined)
    target_link_options(diagnostic_history_test PRIVATE -fsanitize=address,undefined)
endif()
target_compile_definitions(diagnostic_history_test PRIVATE MICROS_TEST_WORK_COUNTS=1)
add_test(NAME diagnostic-history COMMAND diagnostic_history_test)
add_dependencies(test-unit-fast diagnostic_history_test)
add_dependencies(test-unit diagnostic_history_test)

add_executable(
    panic_control_test
    tests/host/panic_control_test.c
    kernel/diagnostic/panic_control_core.c
)
target_include_directories(panic_control_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(panic_control_test PRIVATE c_std_17)
target_compile_options(panic_control_test PRIVATE -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -Wstrict-prototypes)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(panic_control_test PRIVATE -fno-omit-frame-pointer -fsanitize=address,undefined)
    target_link_options(panic_control_test PRIVATE -fsanitize=address,undefined)
endif()
add_test(NAME panic-control COMMAND panic_control_test)
add_dependencies(test-unit-fast panic_control_test)
add_dependencies(test-unit panic_control_test)

add_executable(
    kernel_memory_map_test
    tests/host/kernel_memory_map_test.c
    kernel/memory/kernel_memory_map.c
    kernel/memory/sv39.c
)
target_include_directories(kernel_memory_map_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(kernel_memory_map_test PRIVATE c_std_17)
target_compile_options(kernel_memory_map_test PRIVATE -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -Wstrict-prototypes)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(kernel_memory_map_test PRIVATE -fno-omit-frame-pointer -fsanitize=address,undefined)
    target_link_options(kernel_memory_map_test PRIVATE -fsanitize=address,undefined)
endif()
add_test(NAME kernel-memory-map COMMAND kernel_memory_map_test)
add_dependencies(test-unit-fast kernel_memory_map_test)
add_dependencies(test-unit kernel_memory_map_test)

add_executable(
    panic_trace_test
    tests/host/panic_trace_test.c
    kernel/diagnostic/panic_trace_core.c
    tests/work/work_counts.c
)
target_include_directories(panic_trace_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(panic_trace_test PRIVATE c_std_17)
target_compile_options(panic_trace_test PRIVATE -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes -Wstrict-prototypes)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(panic_trace_test PRIVATE -fno-omit-frame-pointer -fsanitize=address,undefined)
    target_link_options(panic_trace_test PRIVATE -fsanitize=address,undefined)
endif()
target_compile_definitions(panic_trace_test PRIVATE MICROS_TEST_WORK_COUNTS=1 MICROS_TEST_PANIC_TRACE_COUNTS=1)
add_test(NAME panic-trace COMMAND panic_trace_test)
add_dependencies(test-unit-fast panic_trace_test)
add_dependencies(test-unit panic_trace_test)

add_executable(
    bounded_sort_test
    tests/host/bounded_sort_test.c
    lib/algorithm/bounded_sort.c
)
add_executable(
    application_client_test
    tests/host/application_client_test.c
    ${MICROS_APPLICATION_CLIENT_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
)
add_executable(
    posix_libc_test
    tests/host/posix_libc_test.c
    lib/runtime/memory.c
    lib/posix/posix_err.c
    lib/posix/posix_alloc.c
    lib/posix/posix_fmt.c
    lib/posix/posix_fpfmt_core.c
    lib/posix/posix_softfp_core.c
    lib/posix/posix_str.c
    lib/posix/posix_ipc_core.c
    lib/posix/posix_pthread_core.c
    lib/posix/posix_net_core.c
    lib/posix/posix_aio_core.c
)
add_executable(
    posix_sysdb_test
    tests/host/posix_sysdb_test.c
    lib/posix/posix_fnmatch.c
    lib/posix/posix_glob.c
    lib/posix/posix_regex.c
    lib/posix/posix_pwdgrp.c
)
target_compile_definitions(posix_sysdb_test PRIVATE MICROS_HOST_TEST=1)
add_executable(
    posix_dlfcn_test
    tests/host/posix_dlfcn_test.c
    lib/posix/posix_dlfcn_core.c
)
add_executable(
    posix_math_test
    tests/host/posix_math_test.c
    lib/posix/posix_softfp_core.c
    lib/posix/posix_fpfmt_core.c
    lib/posix/posix_math.c
)
target_compile_definitions(posix_math_test PRIVATE MICROS_HOST_MATH_TEST=1)
target_link_libraries(posix_math_test PRIVATE m)
add_executable(
    posix_time_test
    tests/host/posix_time_test.c
    lib/posix/posix_time_core.c
)
add_executable(
    posix_wchar_iconv_test
    tests/host/posix_wchar_iconv_test.c
    lib/posix/posix_wchar_core.c
    lib/posix/posix_iconv_core.c
)
add_executable(
    posix_wordexp_test
    tests/host/posix_wordexp_test.c
    lib/posix/posix_wordexp_core.c
    lib/posix/posix_fnmatch.c
)
target_compile_definitions(posix_wordexp_test PRIVATE MICROS_HOST_TEST=1)
add_executable(
    posix_scanf_test
    tests/host/posix_scanf_test.c
    lib/posix/posix_scanf_core.c
    lib/posix/posix_memstream_core.c
    lib/posix/posix_fpfmt_core.c
    lib/posix/posix_softfp_core.c
    lib/posix/posix_wchar_core.c
)
target_compile_definitions(posix_scanf_test PRIVATE MICROS_HOST_TEST=1)
add_executable(
    posix_wstdio_test
    tests/host/posix_wstdio_test.c
    lib/posix/posix_wstdio_core.c
    lib/posix/posix_fpfmt_core.c
    lib/posix/posix_softfp_core.c
    lib/posix/posix_wchar_core.c
)
target_compile_definitions(posix_wstdio_test PRIVATE MICROS_HOST_TEST=1)
add_executable(
    posix_libintl_test
    tests/host/posix_libintl_test.c
    lib/posix/posix_libintl_core.c
    lib/posix/posix_issue8_core.c
    lib/posix/posix_fpfmt_core.c
    lib/posix/posix_softfp_core.c
    lib/posix/posix_wchar_core.c
)
target_compile_definitions(posix_libintl_test PRIVATE MICROS_HOST_TEST=1)
add_executable(
    posix_issue8_test
    tests/host/posix_issue8_test.c
    lib/posix/posix_issue8_core.c
    lib/posix/posix_fpfmt_core.c
    lib/posix/posix_softfp_core.c
    lib/posix/posix_wchar_core.c
    lib/posix/posix_alloc.c
    lib/posix/posix_str.c
    lib/runtime/memory.c
)
target_compile_definitions(posix_issue8_test PRIVATE MICROS_HOST_TEST=1)
add_executable(
    posix_spawn_test
    tests/host/posix_spawn_test.c
    lib/posix/posix_spawn_core.c
)
target_compile_definitions(posix_spawn_test PRIVATE MICROS_HOST_TEST=1)
add_executable(
    posix_xsi_test
    tests/host/posix_xsi_test.c
    lib/posix/posix_sysv_core.c
    lib/posix/posix_ndbm_core.c
    lib/posix/posix_xsi_ext_core.c
)
target_compile_definitions(posix_xsi_test PRIVATE MICROS_HOST_TEST=1)
target_link_libraries(posix_xsi_test PRIVATE m)
add_executable(
    tty_ldisc_test
    tests/host/tty_ldisc_test.c
    lib/tty/tty_ldisc.c
)
add_executable(
    posix_tool_utils_test
    tests/host/posix_tool_utils_test.c
    user/posix_tool_utils/tu_main.c
    user/posix_tool_utils/tu_ar.c
    user/posix_tool_utils/tu_nm_str_strip.c
    user/posix_tool_utils/tu_deflate.c
    user/posix_tool_utils/tu_gzip.c
    user/posix_tool_utils/tu_sha256.c
    user/posix_tool_utils/tu_base64.c
    user/posix_tool_utils/tu_tar.c
    user/posix_tool_utils/tu_sys.c
    user/posix_tool_utils/tu_top.c
    user/posix_tool_utils/tu_syslogd.c
    user/posix_tool_utils/tu_cron.c
    user/posix_tool_utils/tu_chroot.c
    user/posix_tool_utils/tu_mfs.c
    user/posix_tool_utils/tu_swap.c
    user/posix_tool_utils/tu_container.c
    user/posix_tool_utils/tu_blk.c
    user/posix_tool_utils/tu_fs.c
    lib/blk/blk_crypt.c
)
target_compile_definitions(posix_tool_utils_test PRIVATE MICROS_HOST_TEST=1 _XOPEN_SOURCE=700 _DEFAULT_SOURCE=1)
add_executable(
    posix_auth_utils_test
    tests/host/posix_auth_utils_test.c
    user/posix_auth_utils/au_main.c
    user/posix_auth_utils/au_db.c
    user/posix_auth_utils/au_auth.c
    user/posix_auth_utils/au_sudo.c
    user/posix_auth_utils/au_admin.c
)
target_compile_definitions(posix_auth_utils_test PRIVATE MICROS_HOST_TEST=1 _XOPEN_SOURCE=700 _DEFAULT_SOURCE=1)
include(CheckLibraryExists)
check_library_exists(crypt crypt "" MICROS_HOST_HAVE_LIBCRYPT)
if(MICROS_HOST_HAVE_LIBCRYPT)
    target_link_libraries(posix_auth_utils_test PRIVATE crypt)
endif()
add_executable(
    posix_net_utils_test
    tests/host/posix_net_utils_test.c
    user/posix_net_utils/nu_main.c
    user/posix_net_utils/nu_ping_host.c
    user/posix_net_utils/nu_nc_http.c
    user/posix_net_utils/nu_httpd.c
    user/posix_net_utils/nu_rlogind.c
    user/posix_net_utils/nu_netstat.c
    user/posix_net_utils/nu_fwctl.c
    user/posix_net_utils/nu_wg.c
    user/posix_net_utils/nu_ip.c
    user/posix_net_utils/nu_dig_ntp.c
    user/posix_ssh/ssh_hash.c
    user/posix_ssh/ssh_curve25519.c
    user/posix_net_utils/nu_tls_hkdf.c
    user/posix_net_utils/nu_tls_x509.c
    user/posix_net_utils/nu_tls_record.c
    user/posix_net_utils/nu_tls_handshake.c
    user/posix_net_utils/nu_tls_certgen.c
)
target_compile_definitions(posix_net_utils_test PRIVATE MICROS_HOST_TEST=1 _XOPEN_SOURCE=700 _DEFAULT_SOURCE=1)
target_compile_options(posix_net_utils_test PRIVATE -pthread)
target_link_options(posix_net_utils_test PRIVATE -pthread)
if(MICROS_HOST_HAVE_LIBCRYPT)
    target_link_libraries(posix_net_utils_test PRIVATE crypt)
endif()
add_executable(
    posix_tls_utils_test
    tests/host/posix_tls_utils_test.c
    user/posix_net_utils/nu_main.c
    user/posix_net_utils/nu_ping_host.c
    user/posix_net_utils/nu_nc_http.c
    user/posix_net_utils/nu_httpd.c
    user/posix_net_utils/nu_rlogind.c
    user/posix_net_utils/nu_netstat.c
    user/posix_net_utils/nu_fwctl.c
    user/posix_net_utils/nu_wg.c
    user/posix_net_utils/nu_ip.c
    user/posix_net_utils/nu_dig_ntp.c
    user/posix_ssh/ssh_hash.c
    user/posix_ssh/ssh_curve25519.c
    user/posix_net_utils/nu_tls_hkdf.c
    user/posix_net_utils/nu_tls_x509.c
    user/posix_net_utils/nu_tls_record.c
    user/posix_net_utils/nu_tls_handshake.c
    user/posix_net_utils/nu_tls_certgen.c
)
target_compile_definitions(posix_tls_utils_test PRIVATE MICROS_HOST_TEST=1 _XOPEN_SOURCE=700 _DEFAULT_SOURCE=1)
target_compile_options(posix_tls_utils_test PRIVATE -pthread)
target_link_options(posix_tls_utils_test PRIVATE -pthread)
if(MICROS_HOST_HAVE_LIBCRYPT)
    target_link_libraries(posix_tls_utils_test PRIVATE crypt)
endif()
add_executable(
    posix_ssh_utils_test
    tests/host/posix_ssh_utils_test.c
    user/posix_ssh/ssh_hash.c
    user/posix_ssh/ssh_curve25519.c
    user/posix_ssh/ssh_wire.c
    user/posix_ssh/ssh_keygen.c
    user/posix_ssh/ssh_sshd.c
    user/posix_ssh/ssh_client.c
    user/posix_ssh/ssh_sftp_server.c
    user/posix_ssh/ssh_sftp_client.c
    user/posix_ssh/ssh_main.c
)
target_compile_definitions(posix_ssh_utils_test PRIVATE MICROS_HOST_TEST=1 _XOPEN_SOURCE=700 _DEFAULT_SOURCE=1)
if(MICROS_HOST_HAVE_LIBCRYPT)
    target_link_libraries(posix_ssh_utils_test PRIVATE crypt)
endif()
add_executable(
    posix_dbg_utils_test
    tests/host/posix_dbg_utils_test.c
    user/posix_dbg_utils/dbg_main.c
    user/posix_dbg_utils/dbg_dwarf.c
    user/posix_dbg_utils/dbg_rv64_disas.c
    user/posix_dbg_utils/dbg_elf.c
    user/posix_dbg_utils/dbg_strace.c
    user/posix_dbg_utils/dbg_mdb.c
    user/posix_dbg_utils/dbg_perf.c
    user/posix_dbg_utils/dbg_vmstat.c
    user/posix_dbg_utils/dbg_ldd.c
    user/posix_dbg_utils/dbg_sandbox.c
)
target_compile_definitions(posix_dbg_utils_test PRIVATE MICROS_HOST_TEST=1 _XOPEN_SOURCE=700 _DEFAULT_SOURCE=1)
add_executable(
    posix_conformance_workload_test
    tests/qemu/posix_conformance_workload.c
)
target_compile_options(posix_conformance_workload_test PRIVATE -pthread)
target_link_options(posix_conformance_workload_test PRIVATE -pthread)
include(CheckLibraryExists)
check_library_exists(rt mq_open "" MICROS_HOST_HAVE_LIBRT)
if(MICROS_HOST_HAVE_LIBRT)
    target_link_libraries(posix_conformance_workload_test PRIVATE rt)
endif()
check_library_exists(m fegetround "" MICROS_HOST_HAVE_LIBM)
if(MICROS_HOST_HAVE_LIBM)
    target_link_libraries(posix_conformance_workload_test PRIVATE m)
endif()
add_executable(
    pm_service_request_test
    tests/host/pm_service_request_test.c
    tests/host/pm_test_fixture.c
    lib/runtime/memory.c
    ${MICROS_PM_CORE_SOURCES}
    ${MICROS_PM_COORDINATOR_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    servers/pm/pm_init.c
    servers/pm/pm_service_requests.c
)
add_executable(
    init_shell_user_test
    lib/algorithm/bounded_sort.c
    user/common/text.c
    user/init/init.c
    user/init/init_policy.c
    user/shell/shell.c
    user/shell/shell_parse.c
    user/commands/echo.c
    user/commands/cat.c
    user/commands/ls.c
    user/commands/ps.c
    tests/host/init_shell_user_test.c
)
target_compile_definitions(
    init_shell_user_test
    PRIVATE MICROS_USERLAND_TEST=1
)
add_executable(
    shell_resource_test
    kernel/tests/spawn/elf_spawn_test_compare.c
    kernel/tests/spawn/elf_spawn_test_service_compare.c
    tests/host/shell_resource_test.c
)
target_compile_definitions(
    shell_resource_test
    PRIVATE MICROS_BUILD_SHELL_TEST=1
)
add_executable(
    ds_core_test
    servers/ds/ds_codec.c
    servers/ds/ds_core.c
    servers/ds/ds_subscribe.c
    servers/ds/ds_validate.c
    tests/host/ds_core_test.c
)
add_executable(
    ds_model_test
    servers/ds/ds_codec.c
    servers/ds/ds_core.c
    servers/ds/ds_subscribe.c
    servers/ds/ds_validate.c
    tests/host/ds_model_test.c
)
add_executable(
    load_accounting_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    tests/host/load_accounting_test.c
)
add_executable(
    smp_core_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    kernel/platform/fdt.c
    kernel/smp/smp_core.c
    kernel/smp/smp_lock.c
    tests/host/smp_core_test.c
)
target_link_libraries(smp_core_test PRIVATE pthread)
add_executable(
    thread_control_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    kernel/thread/thread_control_core.c
    tests/host/thread_control_test.c
)
add_executable(
    sched_control_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    kernel/scheduler/sched_control_core.c
    kernel/thread/thread_control_core.c
    tests/host/sched_control_test.c
)
add_executable(
    sched_core_test
    servers/sched/sched_core.c
    tests/host/sched_core_test.c
)
add_executable(
    sched_model_test
    servers/sched/sched_core.c
    tests/host/sched_model_test.c
)
add_executable(
    rs_core_test
    servers/rs/rs_core.c
    tests/host/rs_core_test.c
)
add_executable(
    rs_model_test
    servers/rs/rs_core.c
    tests/host/rs_model_test.c
)
add_executable(
    irq_core_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    kernel/platform/plic_core.c
    kernel/irq/irq_core.c
    tests/host/irq_core_test.c
)
add_executable(
    aia_core_test
    kernel/platform/aia_core.c
    tests/host/aia_core_test.c
)
add_executable(
    device_control_test
    kernel/device/device_core.c
    tests/host/device_control_test.c
)
add_executable(
    ipc_async_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_IPC_CORE_SOURCES}
    tests/host/ipc_async_test.c
)
add_executable(
    ipc_filter_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_IPC_CORE_SOURCES}
    tests/host/ipc_filter_test.c
)
add_executable(
    grant_ext_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    kernel/grant/grant.c
    kernel/grant/grant_ext.c
    tests/host/grant_ext_test.c
)
add_executable(
    blk_control_test
    lib/virtio/virtio_blk.c
    tests/host/blk_control_test.c
)
add_executable(
    pcie_nvme_test
    lib/pcie/pcie.c
    lib/nvme/nvme.c
    tests/host/pcie_nvme_test.c
)
add_executable(
    ahci_test
    lib/pcie/pcie.c
    lib/ahci/ahci.c
    tests/host/ahci_test.c
)
add_executable(
    e1000_test
    lib/net_hw/e1000.c
    tests/host/e1000_test.c
)
add_executable(
    xhci_test
    lib/xhci/xhci.c
    tests/host/xhci_test.c
)
add_executable(
    bochs_fb_test
    lib/fb/font8x16.c
    lib/fb/bochs_fb.c
    tests/host/bochs_fb_test.c
)
add_executable(
    virtio_input_test
    lib/virtio/virtio_input.c
    tests/host/virtio_input_test.c
)
add_executable(
    iso9660_test
    lib/fs/iso9660.c
    tests/host/iso9660_test.c
)
add_executable(
    memfs_test
    lib/fs/memfs.c
    tests/host/memfs_test.c
)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ports/upstream.json")
set(MICROS_HOST_ZLIB_CACHE_DIR "${CMAKE_BINARY_DIR}/upstream-cache")
set(MICROS_HOST_ZLIB_EXTRACT_DIR "${CMAKE_BINARY_DIR}/upstream-src")
execute_process(
    COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/fetch_upstream.py"
        --repo-root "${CMAKE_CURRENT_SOURCE_DIR}"
        --cache-dir "${MICROS_HOST_ZLIB_CACHE_DIR}"
        --extract-dir "${MICROS_HOST_ZLIB_EXTRACT_DIR}"
        --package zlib
    RESULT_VARIABLE MICROS_HOST_ZLIB_FETCH_RC
    OUTPUT_VARIABLE MICROS_HOST_ZLIB_FETCH_OUT
    ERROR_VARIABLE MICROS_HOST_ZLIB_FETCH_ERR
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT MICROS_HOST_ZLIB_FETCH_RC EQUAL 0)
    message(FATAL_ERROR "Failed to fetch upstream zlib via tools/fetch_upstream.py: ${MICROS_HOST_ZLIB_FETCH_ERR}")
endif()
string(REGEX REPLACE "^zlib=" "" MICROS_HOST_ZLIB_SRC_DIR "${MICROS_HOST_ZLIB_FETCH_OUT}")
if(NOT EXISTS "${MICROS_HOST_ZLIB_SRC_DIR}/zlib.h")
    message(FATAL_ERROR "Fetched upstream zlib missing zlib.h at: ${MICROS_HOST_ZLIB_SRC_DIR}")
endif()
add_library(
    micros_host_zlib STATIC
    "${MICROS_HOST_ZLIB_SRC_DIR}/adler32.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/compress.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/crc32.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/deflate.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/gzclose.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/gzlib.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/gzread.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/gzwrite.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/infback.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/inffast.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/inflate.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/inftrees.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/trees.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/uncompr.c"
    "${MICROS_HOST_ZLIB_SRC_DIR}/zutil.c"
)
target_include_directories(micros_host_zlib PUBLIC "${MICROS_HOST_ZLIB_SRC_DIR}")
target_compile_definitions(micros_host_zlib PRIVATE Z_HAVE_UNISTD_H)
if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(micros_host_zlib PRIVATE -fno-omit-frame-pointer -fsanitize=address,undefined)
endif()
add_executable(
    pkg_cli
    lib/pkg/pkg_archive.c
    lib/pkg/pkg_db.c
    user/pkg/pkg_main.c
)
target_link_libraries(pkg_cli PRIVATE micros_host_zlib)
add_executable(
    pkg_test
    lib/pkg/pkg_archive.c
    lib/pkg/pkg_db.c
    tests/host/pkg_test.c
)
target_link_libraries(pkg_test PRIVATE micros_host_zlib)
add_executable(
    ext2fs_test
    lib/fs/ext2.c
    lib/fs/ext2_fs.c
    tests/host/ext2fs_test.c
)
add_executable(
    vfatfs_test
    lib/fs/fat32.c
    lib/fs/vfat_fs.c
    tests/host/vfatfs_test.c
)
add_executable(
    p9fs_test
    lib/p9/p9_wire.c
    lib/fs/p9_fs.c
    tests/host/p9fs_test.c
)
add_executable(
    goldfish_rtc_test
    lib/rtc/goldfish_rtc.c
    tests/host/goldfish_rtc_test.c
)
add_executable(
    pci_bus_test
    lib/pcie/pcie.c
    lib/pci_bus/pci_bus_core.c
    tests/host/pci_bus_test.c
)
add_executable(
    mib_core_test
    lib/mib/mib_core.c
    tests/host/mib_core_test.c
)
add_executable(
    spi_gem_test
    lib/spi/sifive_spi.c
    lib/spi/sd_spi.c
    lib/net_hw/cadence_gem.c
    tests/host/spi_gem_test.c
)
add_executable(
    bsd_compat_test
    lib/bsd/bsd_compat.c
    lib/bsd/bsd_getopt_long.c
    lib/bsd/bsd_fts.c
    lib/bsd/bsd_setmode.c
    lib/bsd/bsd_util.c
    lib/bsd/bsd_vis.c
    lib/bsd/bsd_termcap.c
    lib/bsd/bsd_kqueue.c
    lib/bsd/bsd_ext.c
    tests/host/bsd_compat_test.c
)
target_compile_definitions(bsd_compat_test PRIVATE MICROS_BSD_HOST_TEST=1 _XOPEN_SOURCE=700)
add_executable(
    net_control_test
    lib/virtio/virtio_net.c
    tests/host/net_control_test.c
)
add_executable(
    virtio_periph_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    lib/virtio/virtio_blk.c
    lib/virtio/virtio_rng.c
    lib/virtio/virtio_9p.c
    kernel/platform/platform_control_core.c
    tests/host/virtio_periph_test.c
)
add_executable(
    p9_wire_test
    lib/p9/p9_wire.c
    tests/host/p9_wire_test.c
)
add_executable(
    blk_part_test
    lib/blk/blk_part.c
    lib/fs/fat32.c
    tests/host/blk_part_test.c
)
add_executable(
    fat32_ext2_test
    lib/fs/fat32.c
    lib/fs/ext2.c
    tests/host/fat32_ext2_test.c
)
add_executable(
    net_core_test
    ${MICROS_NET_CORE_SOURCES}
    tests/host/net_core_test.c
)
add_executable(
    net_wg_test
    ${MICROS_NET_CORE_SOURCES}
    tests/host/net_wg_test.c
)
add_executable(
    net_ns_nat_test
    ${MICROS_NET_CORE_SOURCES}
    tests/host/net_ns_nat_test.c
)
add_executable(
    net_model_test
    ${MICROS_NET_CORE_SOURCES}
    tests/host/net_model_test.c
)
add_executable(
    vfs_net_test
    lib/runtime/memory.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    servers/vfs/vfs_service_core.c
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    tests/host/vfs_core_test_fixture.c
    ${MICROS_NET_CORE_SOURCES}
    tests/host/vfs_net_test.c
)
add_executable(
    perf_core_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    kernel/scheduler/sched_control_core.c
    kernel/thread/thread_control_core.c
    servers/sched/sched_core.c
    tests/host/perf_core_test.c
)
add_executable(
    vfs_perf_test
    lib/runtime/memory.c
    kernel/perf/perf_core.c
    kernel/platform/platform_info.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    tests/host/vfs_core_test_fixture.c
    tests/host/vfs_perf_test.c
)
add_executable(
    vfs_9p_platform_test
    lib/runtime/memory.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    tests/host/vfs_core_test_fixture.c
    tests/host/vfs_9p_platform_test.c
)
add_executable(
    vfs_storage_fs_test
    lib/runtime/memory.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    tests/host/vfs_core_test_fixture.c
    tests/host/vfs_storage_fs_test.c
)
add_executable(
    vfs_aslr_interp_test
    lib/runtime/memory.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    tests/host/vfs_core_test_fixture.c
    tests/host/vfs_aslr_interp_test.c
)
add_executable(
    sandbox_test
    lib/runtime/memory.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_PM_CORE_SOURCES}
    ${MICROS_PM_COORDINATOR_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    lib/vm/vm_dynamic_protocol.c
    servers/vm/vm_aslr.c
    servers/vm/vm_region.c
    servers/vm/vm_dynamic.c
    tests/host/vfs_core_test_fixture.c
    tests/host/sandbox_test.c
)
add_executable(
    container_test
    lib/runtime/memory.c
    lib/algorithm/bounded_sort.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_PM_CORE_SOURCES}
    ${MICROS_PM_COORDINATOR_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    lib/vm/vm_dynamic_protocol.c
    servers/vm/vm_aslr.c
    servers/vm/vm_region.c
    servers/vm/vm_dynamic.c
    tests/host/vfs_core_test_fixture.c
    tests/host/container_test.c
)
add_executable(
    smp_lock_test
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    kernel/smp/smp_core.c
    kernel/smp/smp_lock.c
    kernel/thread/thread_control_core.c
    kernel/scheduler/sched_control_core.c
    servers/sched/sched_core.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    ${MICROS_PM_CORE_SOURCES}
    ${MICROS_PM_COORDINATOR_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    lib/runtime/memory.c
    lib/algorithm/bounded_sort.c
    tests/host/vfs_core_test_fixture.c
    tests/host/smp_lock_test.c
)
add_executable(
    blk_crypt_test
    lib/runtime/memory.c
    lib/algorithm/bounded_sort.c
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_VFS_TEST_FIXTURE_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    tests/host/vfs_core_test_fixture.c
    tests/host/blk_crypt_test.c
)
target_link_libraries(smp_lock_test PRIVATE pthread)
add_executable(
    blk_core_test
    servers/blk/blk_core.c
    tests/host/blk_core_test.c
)
add_executable(
    blk_model_test
    servers/blk/blk_core.c
    tests/host/blk_model_test.c
)
add_executable(
    mfs_core_test ${MICROS_MFS_CORE_SOURCES} lib/runtime/memory.c
    user/posix_tool_utils/tu_mfs.c
    tests/host/mfs_test.c tests/host/mfs_core_test.c
)
add_executable(
    mfs_model_test ${MICROS_MFS_CORE_SOURCES} lib/runtime/memory.c
    tests/host/mfs_test.c tests/host/mfs_model_test.c
)
add_executable(vfs_mfs_test
    ${MICROS_VFS_PORTABLE_SOURCES}
    ${MICROS_SPAWN_REQUEST_SOURCES}
    ${MICROS_MFS_CORE_SOURCES}
    lib/runtime/memory.c
    servers/vfs/vfs_mfs.c
    servers/vfs/vfs_file.c
    servers/vfs/vfs_service_core.c
    lib/vm/vm_file_protocol.c
    tests/host/mfs_test.c
    tests/host/vfs_mfs_test.c
)
add_executable(vm_file_test
    servers/vm/vm_file.c
    lib/vm/vm_file_protocol.c
    tests/host/vm_file_test.c
)
add_executable(vm_region_test
    servers/vm/vm_aslr.c
    servers/vm/vm_region.c
    lib/vm/vm_dynamic_protocol.c
    tests/host/vm_region_test.c
)
add_executable(vm_dynamic_test
    servers/vm/vm_aslr.c
    servers/vm/vm_region.c
    servers/vm/vm_dynamic.c
    lib/vm/vm_dynamic_protocol.c
    tests/host/vm_dynamic_test.c
)
add_executable(vm_swap_test
    servers/vm/vm_aslr.c
    servers/vm/vm_region.c
    servers/vm/vm_dynamic.c
    lib/vm/vm_dynamic_protocol.c
    tests/host/vm_swap_test.c
)
foreach(
    nodeq_lib_target
    IN ITEMS
        bounded_sort_test
        application_client_test
        posix_libc_test
        posix_sysdb_test
        posix_dlfcn_test
        posix_math_test
        posix_time_test
        posix_wchar_iconv_test
        posix_wordexp_test
        posix_scanf_test
        posix_wstdio_test
        posix_libintl_test
        posix_issue8_test
        posix_spawn_test
        posix_xsi_test
        tty_ldisc_test
        posix_tool_utils_test
        posix_auth_utils_test
        posix_net_utils_test
        posix_tls_utils_test
        posix_ssh_utils_test
        posix_dbg_utils_test
        posix_conformance_workload_test
        pm_service_request_test
        init_shell_user_test
        shell_resource_test
        ds_core_test
        ds_model_test
        load_accounting_test
        smp_core_test
        thread_control_test
        sched_control_test
        sched_core_test
        sched_model_test
        rs_core_test
        rs_model_test
        irq_core_test
        aia_core_test
        device_control_test
        ipc_async_test
        ipc_filter_test
        grant_ext_test
        blk_control_test
        pcie_nvme_test
        ahci_test
        e1000_test
        xhci_test
        bochs_fb_test
        virtio_input_test
        iso9660_test
        memfs_test
        ext2fs_test
        vfatfs_test
        p9fs_test
        goldfish_rtc_test
        pci_bus_test
        mib_core_test
        spi_gem_test
        bsd_compat_test
        net_control_test
        virtio_periph_test
        p9_wire_test
        blk_part_test
        fat32_ext2_test
        net_core_test
        net_wg_test
        net_ns_nat_test
        net_model_test
        vfs_net_test
        perf_core_test
        vfs_perf_test
        vfs_9p_platform_test
        vfs_storage_fs_test
        vfs_aslr_interp_test
        sandbox_test
        container_test
        smp_lock_test
        blk_crypt_test
        blk_core_test
        blk_model_test
        mfs_core_test
        mfs_model_test
        vfs_mfs_test
        vm_file_test
        vm_region_test
        vm_dynamic_test
        vm_swap_test
        pkg_cli
        pkg_test
)
    target_include_directories(
        "${nodeq_lib_target}"
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    target_compile_features("${nodeq_lib_target}" PRIVATE c_std_17)
    target_compile_options(
        "${nodeq_lib_target}"
        PRIVATE
            -Wall
            -Wextra
            -Werror
            -Wpedantic
            -Wmissing-prototypes
            -Wstrict-prototypes
    )
    if(MICROS_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options("${nodeq_lib_target}" PRIVATE -fno-omit-frame-pointer -fsanitize=address,undefined)
        target_link_options("${nodeq_lib_target}" PRIVATE -fsanitize=address,undefined)
    endif()
endforeach()
add_test(NAME bounded-sort COMMAND bounded_sort_test)
add_test(NAME application-client COMMAND application_client_test)
add_test(NAME posix-libc COMMAND posix_libc_test)
add_test(NAME posix-sysdb COMMAND posix_sysdb_test)
add_test(NAME posix-dlfcn COMMAND posix_dlfcn_test)
add_test(NAME posix-math COMMAND posix_math_test)
add_test(NAME posix-time COMMAND posix_time_test)
add_test(NAME posix-wchar-iconv COMMAND posix_wchar_iconv_test)
add_test(NAME posix-wordexp COMMAND posix_wordexp_test)
add_test(NAME posix-scanf COMMAND posix_scanf_test)
add_test(NAME posix-wstdio COMMAND posix_wstdio_test)
add_test(NAME posix-libintl COMMAND posix_libintl_test)
add_test(NAME posix-issue8 COMMAND posix_issue8_test)
add_test(NAME posix-spawn COMMAND posix_spawn_test)
add_test(NAME posix-xsi COMMAND posix_xsi_test)
add_test(NAME tty-ldisc COMMAND tty_ldisc_test)
add_test(NAME posix-tool-utils COMMAND posix_tool_utils_test)
add_test(NAME posix-auth-utils COMMAND posix_auth_utils_test)
add_test(NAME posix-net-utils COMMAND posix_net_utils_test)
add_test(NAME posix-tls-utils COMMAND posix_tls_utils_test)
add_test(NAME posix-ssh-utils COMMAND posix_ssh_utils_test)
add_test(NAME posix-dbg-utils COMMAND posix_dbg_utils_test)
add_test(NAME posix-conformance-workload COMMAND posix_conformance_workload_test)
add_test(NAME pm-service-requests COMMAND pm_service_request_test)
add_test(NAME init-shell-user COMMAND init_shell_user_test)
add_test(NAME shell-resource COMMAND shell_resource_test)
add_test(NAME ds-core COMMAND ds_core_test)
add_test(NAME ds-model COMMAND ds_model_test)
add_test(NAME load-accounting COMMAND load_accounting_test)
add_test(NAME smp-core COMMAND smp_core_test)
add_test(NAME thread-control COMMAND thread_control_test)
add_test(NAME sched-control COMMAND sched_control_test)
add_test(NAME sched-core COMMAND sched_core_test)
add_test(NAME sched-model COMMAND sched_model_test)
add_test(NAME rs-core COMMAND rs_core_test)
add_test(NAME rs-model COMMAND rs_model_test)
add_test(NAME irq-core COMMAND irq_core_test)
add_test(NAME aia-core COMMAND aia_core_test)
add_test(NAME device-control COMMAND device_control_test)
add_test(NAME ipc-async COMMAND ipc_async_test)
add_test(NAME ipc-filter COMMAND ipc_filter_test)
add_test(NAME grant-ext COMMAND grant_ext_test)
add_test(NAME blk-control COMMAND blk_control_test)
add_test(NAME pcie-nvme COMMAND pcie_nvme_test)
add_test(NAME ahci-core COMMAND ahci_test)
add_test(NAME e1000-core COMMAND e1000_test)
add_test(NAME xhci-core COMMAND xhci_test)
add_test(NAME bochs-fb COMMAND bochs_fb_test)
add_test(NAME virtio-input COMMAND virtio_input_test)
add_test(NAME iso9660-core COMMAND iso9660_test)
add_test(NAME memfs-core COMMAND memfs_test)
add_test(NAME ext2fs-core COMMAND ext2fs_test)
add_test(NAME vfatfs-core COMMAND vfatfs_test)
add_test(NAME p9fs-core COMMAND p9fs_test)
add_test(NAME goldfish-rtc COMMAND goldfish_rtc_test)
add_test(NAME pci-bus COMMAND pci_bus_test)
add_test(NAME mib-core COMMAND mib_core_test)
add_test(NAME spi-gem COMMAND spi_gem_test)
add_test(NAME bsd-compat COMMAND bsd_compat_test)
add_test(NAME net-control COMMAND net_control_test)
add_test(NAME virtio-periph COMMAND virtio_periph_test)
add_test(NAME p9-wire COMMAND p9_wire_test)
add_test(NAME blk-part COMMAND blk_part_test)
add_test(NAME fat32-ext2 COMMAND fat32_ext2_test)
add_test(NAME net-core COMMAND net_core_test)
add_test(NAME net-wg COMMAND net_wg_test)
add_test(NAME net-ns-nat COMMAND net_ns_nat_test)
add_test(NAME net-model COMMAND net_model_test)
add_test(NAME vfs-net COMMAND vfs_net_test)
add_test(NAME perf-core COMMAND perf_core_test)
add_test(NAME vfs-perf COMMAND vfs_perf_test)
add_test(NAME vfs-9p-platform COMMAND vfs_9p_platform_test)
add_test(NAME vfs-storage-fs COMMAND vfs_storage_fs_test)
add_test(NAME vfs-aslr-interp COMMAND vfs_aslr_interp_test)
add_test(NAME sandbox COMMAND sandbox_test)
add_test(NAME container COMMAND container_test)
add_test(NAME smp-lock COMMAND smp_lock_test)
add_test(NAME blk-crypt COMMAND blk_crypt_test)
add_test(NAME blk-core COMMAND blk_core_test)
add_test(NAME blk-model COMMAND blk_model_test)
add_test(NAME mfs-core COMMAND mfs_core_test)
add_test(NAME mfs-model COMMAND mfs_model_test)
add_test(NAME vfs-mfs COMMAND vfs_mfs_test)
add_test(NAME vm-file COMMAND vm_file_test)
add_test(NAME vm-region COMMAND vm_region_test)
add_test(NAME vm-dynamic COMMAND vm_dynamic_test)
add_test(NAME vm-swap COMMAND vm_swap_test)
add_test(NAME pkg-core COMMAND pkg_test $<TARGET_FILE:pkg_cli>)
set_tests_properties(mfs-model PROPERTIES LABELS slow)
add_dependencies(
    test-unit-fast
    bounded_sort_test
    application_client_test
    posix_libc_test
    posix_sysdb_test
    posix_dlfcn_test
    posix_math_test
    posix_time_test
    posix_wchar_iconv_test
    posix_wordexp_test
    posix_scanf_test
    posix_wstdio_test
    posix_libintl_test
    posix_issue8_test
    posix_spawn_test
    posix_xsi_test
    tty_ldisc_test
    posix_tool_utils_test
    posix_auth_utils_test
    posix_net_utils_test
    posix_tls_utils_test
    posix_ssh_utils_test
    posix_dbg_utils_test
    posix_conformance_workload_test
    pm_service_request_test
    init_shell_user_test
    shell_resource_test
    ds_core_test
    ds_model_test
    load_accounting_test
    smp_core_test
    thread_control_test
    sched_control_test
    sched_core_test
    sched_model_test
    rs_core_test
    rs_model_test
    irq_core_test
    aia_core_test
    device_control_test
    ipc_async_test
    ipc_filter_test
    grant_ext_test
    blk_control_test
    pcie_nvme_test
    ahci_test
    e1000_test
    xhci_test
    bochs_fb_test
    virtio_input_test
    iso9660_test
    memfs_test
    ext2fs_test
    vfatfs_test
    p9fs_test
    goldfish_rtc_test
    pci_bus_test
    mib_core_test
    spi_gem_test
    bsd_compat_test
    net_control_test
    virtio_periph_test
    p9_wire_test
    blk_part_test
    fat32_ext2_test
    net_core_test
    net_wg_test
    net_ns_nat_test
    net_model_test
    vfs_net_test
    perf_core_test
    vfs_perf_test
    vfs_9p_platform_test
    vfs_storage_fs_test
    vfs_aslr_interp_test
    sandbox_test
    container_test
    smp_lock_test
    blk_crypt_test
    blk_core_test
    blk_model_test
    mfs_core_test
    vfs_mfs_test
    vm_file_test
    vm_region_test
    vm_dynamic_test
    vm_swap_test
    pkg_cli
    pkg_test
)
add_dependencies(
    test-unit
    bounded_sort_test
    application_client_test
    posix_libc_test
    posix_sysdb_test
    posix_dlfcn_test
    posix_math_test
    posix_time_test
    posix_wchar_iconv_test
    posix_wordexp_test
    posix_scanf_test
    posix_wstdio_test
    posix_libintl_test
    posix_issue8_test
    posix_spawn_test
    posix_xsi_test
    tty_ldisc_test
    posix_tool_utils_test
    posix_auth_utils_test
    posix_net_utils_test
    posix_tls_utils_test
    posix_ssh_utils_test
    posix_dbg_utils_test
    posix_conformance_workload_test
    pm_service_request_test
    init_shell_user_test
    shell_resource_test
    ds_core_test
    ds_model_test
    load_accounting_test
    smp_core_test
    thread_control_test
    sched_control_test
    sched_core_test
    sched_model_test
    rs_core_test
    rs_model_test
    irq_core_test
    aia_core_test
    device_control_test
    ipc_async_test
    ipc_filter_test
    grant_ext_test
    blk_control_test
    pcie_nvme_test
    ahci_test
    e1000_test
    xhci_test
    bochs_fb_test
    virtio_input_test
    iso9660_test
    memfs_test
    ext2fs_test
    vfatfs_test
    p9fs_test
    goldfish_rtc_test
    pci_bus_test
    mib_core_test
    spi_gem_test
    bsd_compat_test
    net_control_test
    virtio_periph_test
    p9_wire_test
    blk_part_test
    fat32_ext2_test
    net_core_test
    net_wg_test
    net_ns_nat_test
    net_model_test
    vfs_net_test
    perf_core_test
    vfs_perf_test
    vfs_9p_platform_test
    vfs_storage_fs_test
    vfs_aslr_interp_test
    sandbox_test
    container_test
    smp_lock_test
    blk_crypt_test
    blk_core_test
    blk_model_test
    mfs_core_test
    mfs_model_test
    vfs_mfs_test
    vm_file_test
    vm_region_test
    vm_dynamic_test
    vm_swap_test
    pkg_cli
    pkg_test
)

include("${CMAKE_CURRENT_SOURCE_DIR}/tests/work/WorkCounts.cmake")
