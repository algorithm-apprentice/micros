# RISC-V64 supervisor kernel target, compile/link flags, and ELF check (Milestone 16).

add_executable(
    micros
    arch/riscv64/boot.S
    arch/riscv64/mmu.S
    arch/riscv64/panic.S
    arch/riscv64/scheduler.S
    arch/riscv64/sbi.c
    arch/riscv64/trap.S
    arch/riscv64/uart.c
    arch/riscv64/user_entry.S
    ${MICROS_KERNEL_ADDRESS_SPACE_SOURCES}
    kernel/boot/bootstrap_control.c
    kernel/boot/bootstrap_control_core.c
    ${MICROS_BOOTSTRAP_IMAGE_SOURCES}
    ${MICROS_BOOTSTRAP_MANIFEST_SOURCES}
    kernel/memory/bootstrap_memory.c
    ${MICROS_BOOTSTRAP_RUNTIME_SOURCES}
    ${MICROS_BOOTSTRAP_SYSCALL_SOURCES}
    ${MICROS_ENDPOINT_CORE_SOURCES}
    kernel/platform/fdt.c
    kernel/memory/frame_allocator.c
    ${MICROS_FRAME_OWNERSHIP_SOURCES}
    kernel/grant/grant.c
    kernel/grant/grant_abi.c
    kernel/grant/grant_ext.c
    kernel/grant/grant_ext_runtime.c
    kernel/grant/grant_ext_syscall.c
    ${MICROS_GRANT_COPY_TARGET_SOURCES}
    kernel/grant/grant_copy_core.c
    lib/runtime/memory.c
    kernel/grant/grant_syscall_core.c
    kernel/grant/grant_syscall.c
    kernel/grant/grant_runtime.c
    kernel/ipc/ipc_abi.c
    ${MICROS_IPC_CORE_SOURCES}
    kernel/ipc/ipc_buffer.c
    kernel/ipc/ipc_runtime.c
    ${MICROS_IPC_SYSCALL_SOURCES}
    ${MICROS_SYSCALL_SOURCES}
    kernel/objects/kernel_object_runtime.c
    ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
    ${MICROS_SCHEDULER_CORE_SOURCES}
    ${MICROS_SCHEDULER_RUNTIME_SOURCES}
    kernel/smp/smp_core.c
    kernel/smp/smp_lock.c
    kernel/smp/smp_runtime.c
    kernel/thread/thread_control_core.c
    kernel/thread/thread_control_syscall.c
    ${MICROS_BLK_RUNTIME_SOURCES}
    ${MICROS_BOOT_FOUNDATION_SOURCES}
    kernel/diagnostic/panic.c
    kernel/diagnostic/panic_control_core.c
    kernel/diagnostic/panic_control.c
    kernel/diagnostic/panic_trace_core.c
    kernel/diagnostic/panic_trace.c
    arch/riscv64/panic_trace.S
    kernel/diagnostic/diagnostic_history_core.c
    kernel/diagnostic/diagnostic_history.c
    kernel/diagnostic/diagnostic_control_core.c
    kernel/diagnostic/diagnostic_control.c
    kernel/diagnostic/panic_history.c
    kernel/platform/plic.c
    kernel/platform/plic_core.c
    ${MICROS_PM_CONTROL_CORE_SOURCES}
    ${MICROS_PM_CONTROL_TARGET_SOURCES}
    kernel/memory/sv39.c
    kernel/platform/timer.c
    ${MICROS_TRAP_SOURCES}
    kernel/trap/trap_route_core.c
    kernel/tty/tty_control_core.c
    kernel/tty/tty_control_syscall.c
    kernel/tty/tty_control_syscall_core.c
    kernel/tty/tty_fault.c
    kernel/tty/tty_handoff_core.c
    ${MICROS_TTY_HANDOFF_RUNTIME_SOURCES}
    kernel/tty/tty_interrupt.c
    kernel/tty/uart_console_core.c
    ${MICROS_USER_ADDRESS_SPACE_CORE_SOURCES}
    ${MICROS_USER_ADDRESS_SPACE_SOURCES}
    ${MICROS_USER_EXECUTION_SOURCES}
    kernel/vm/vm_bootstrap.c
    ${MICROS_VM_HANDOFF_CORE_SOURCES}
    kernel/vm/vm_handoff_runtime.c
    ${MICROS_VM_HANDOFF_SYSCALL_SOURCES}
    kernel/vm/vm_dynamic_syscall.c
    lib/vm/vm_dynamic_protocol.c
    ${MICROS_VM_SNAPSHOT_SOURCES}
    ${MICROS_VM_BOOT_VALIDATION_SOURCES}
)

if(MICROS_BUILD_PANIC_TEST OR MICROS_BUILD_TTY_SERVICE_TEST)
    target_sources(micros PRIVATE tests/qemu/diagnostic_history_kernel.c)
endif()


if(MICROS_BUILD_UART_CONSOLE_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_UART_CONSOLE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            kernel/tests/tty/uart_console_test.c
    )
endif()

if(MICROS_BUILD_USER_RUNTIME_TEST)
    add_dependencies(micros micros_user_runtime_service)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_USER_RUNTIME_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_USER_RUNTIME_FIXTURE_SOURCE}"
            arch/riscv64/user_runtime_test.S
            ${MICROS_USER_RUNTIME_KERNEL_TEST_SOURCES}
    )
endif()

if(
    MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST
    OR MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST
    OR MICROS_BUILD_BOOTSTRAP_MANIFEST_PANIC_TEST
)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_bootstrap_probe
    )
    if(MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST)
        target_compile_definitions(
            micros
            PRIVATE
                MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST=1
        )
    elseif(MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST)
        target_compile_definitions(
            micros
            PRIVATE
                MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST=1
        )
    else()
        target_compile_definitions(
            micros
            PRIVATE
                MICROS_BUILD_BOOTSTRAP_MANIFEST_PANIC_TEST=1
        )
    endif()
    target_sources(
        micros
        PRIVATE
            "${MICROS_BOOTSTRAP_FIXTURE_SOURCE}"
            kernel/tests/boot/bootstrap_test.c
    )
endif()

if(
    MICROS_BUILD_VM_HANDOFF_TEST
    OR MICROS_BUILD_VM_READY_EARLY_TEST
    OR MICROS_BUILD_VM_SELF_FAULT_TEST
    OR MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST
)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_vm_handoff_probe
    )
    if(MICROS_BUILD_VM_HANDOFF_TEST)
        target_compile_definitions(
            micros
            PRIVATE
                MICROS_BUILD_VM_HANDOFF_TEST=1
        )
    elseif(MICROS_BUILD_VM_READY_EARLY_TEST)
        target_compile_definitions(
            micros
            PRIVATE
                MICROS_BUILD_VM_READY_EARLY_TEST=1
        )
    elseif(MICROS_BUILD_VM_SELF_FAULT_TEST)
        target_compile_definitions(
            micros
            PRIVATE
                MICROS_BUILD_VM_SELF_FAULT_TEST=1
        )
    else()
        target_compile_definitions(
            micros
            PRIVATE
                MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST=1
        )
    endif()
    target_sources(
        micros
        PRIVATE
            "${MICROS_VM_HANDOFF_FIXTURE_SOURCE}"
            kernel/tests/vm/vm_handoff_test.c
    )
endif()

if(MICROS_BUILD_PM_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_pm_service_probe
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_PM_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_PM_SERVICE_FIXTURE_SOURCE}"
            ${MICROS_PM_SERVICE_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_vm_scratch_preemption_driver
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_VM_SCRATCH_PREEMPTION_FIXTURE_SOURCE}"
            ${MICROS_VM_SCRATCH_PREEMPTION_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_TTY_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_tty_service
        micros_tty_service_vfs
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_TTY_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_TTY_SERVICE_FIXTURE_SOURCE}"
            kernel/tests/tty/tty_service_test.c
    )
endif()

if(MICROS_BUILD_RAMFS_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_tty_service
        micros_ramfs_service
        micros_ramfs_service_vfs
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_RAMFS_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_RAMFS_SERVICE_FIXTURE_SOURCE}"
            ${MICROS_RAMFS_QEMU_REPORT_SOURCES}
    )
endif()

if(MICROS_BUILD_DS_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_tty_service
        micros_ds_service
        micros_ds_service_controller
        micros_ds_service_subscriber
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_DS_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_DS_SERVICE_FIXTURE_SOURCE}"
            kernel/tests/ds/ds_service_test.c
            kernel/tests/ds/ds_service_test_fixture.c
            kernel/tests/ds/ds_service_test_report.c
    )
endif()

if(MICROS_BUILD_SCHED_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_sched_service_controller
        micros_tty_service
        micros_ds_service
        micros_sched_service
        micros_sched_service_worker
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_SCHED_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_SCHED_SERVICE_FIXTURE_SOURCE}"
            kernel/tests/sched/sched_service_test.c
            kernel/tests/sched/sched_service_test_fixture.c
            kernel/tests/sched/sched_service_test_report.c
    )
endif()

if(MICROS_BUILD_RS_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_rs_service_controller
        micros_ds_service
        micros_sched_service
        micros_rs_service_dependency
        micros_rs_service
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_RS_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_RS_SERVICE_FIXTURE_SOURCE}"
            kernel/tests/rs/rs_service_test.c
            kernel/tests/rs/rs_service_test_fixture.c
            kernel/tests/rs/rs_service_test_report.c
    )
endif()

if(MICROS_BUILD_BLK_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_blk_service_client
        micros_ds_service
        micros_blk_service
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_BLK_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_BLK_SERVICE_FIXTURE_SOURCE}"
            kernel/tests/blk/blk_service_test.c
            kernel/tests/blk/blk_service_test_fixture.c
            kernel/tests/blk/blk_service_test_report.c
    )
endif()

if(MICROS_BUILD_IRQ_ROUTING_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_irq_routing_peer
        micros_tty_service
        micros_irq_routing_client
        micros_irq_routing_rs
        micros_irq_routing_blk
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_IRQ_ROUTING_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_IRQ_ROUTING_FIXTURE_SOURCE}"
            kernel/tests/irq/irq_routing_test.c
            kernel/tests/irq/irq_routing_test_fixture.c
            kernel/tests/irq/irq_routing_test_report.c
    )
endif()

if(MICROS_BUILD_IPC_ASYNC_TEST)
    add_dependencies(
        micros
        micros_ipc_async_probe
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_IPC_ASYNC_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_IPC_ASYNC_FIXTURE_SOURCE}"
            kernel/tests/ipc/ipc_async_test.c
    )
endif()

if(MICROS_BUILD_IPC_FILTER_TEST)
    add_dependencies(
        micros
        micros_ipc_filter_probe
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_IPC_FILTER_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_IPC_FILTER_FIXTURE_SOURCE}"
            kernel/tests/ipc/ipc_filter_test.c
    )
endif()

if(MICROS_BUILD_GRANT_EXT_TEST)
    add_dependencies(
        micros
        micros_grant_ext_probe
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_GRANT_EXT_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_GRANT_EXT_FIXTURE_SOURCE}"
            kernel/tests/grant/grant_ext_test.c
    )
endif()

if(MICROS_BUILD_MFS_SERVICE_TEST)
    target_compile_definitions(micros PRIVATE MICROS_BUILD_MFS_SERVICE_TEST=1)
    target_sources(
        micros PRIVATE
        "${MICROS_MFS_SERVICE_FIXTURE_SOURCE}"
        kernel/tests/mfs/mfs_service_test.c
    )
endif()

if(MICROS_BUILD_ELF_SPAWN_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_tty_service
        micros_ramfs_service
        micros_vfs_service
        micros_elf_spawn_init
        micros_elf_spawn_child
    )
    target_compile_definitions(micros PRIVATE
        MICROS_BUILD_ELF_SPAWN_TEST=1 MICROS_TEST_WORK_COUNTS=1 MICROS_TEST_VM_COMMAND_COUNTS=1)
    set_source_files_properties(
        arch/riscv64/uart.c lib/runtime/memory.c kernel/diagnostic/diagnostic_history_core.c
        PROPERTIES COMPILE_OPTIONS "-UMICROS_TEST_WORK_COUNTS")
    target_sources(
        micros
        PRIVATE
            "${MICROS_ELF_SPAWN_FIXTURE_SOURCE}"
            kernel/tests/spawn/elf_spawn_test.c
            kernel/tests/spawn/elf_spawn_test_fixture.c
            kernel/tests/spawn/elf_spawn_test_runtime.c
            kernel/tests/spawn/elf_spawn_test_capture.c
            kernel/tests/spawn/elf_spawn_test_services.c
            kernel/tests/spawn/elf_spawn_test_service_checks.c
            kernel/tests/spawn/elf_spawn_test_report.c
            tests/qemu/vm_command_work.c
            tests/work/work_counts.c
            ${MICROS_ELF_SPAWN_RESOURCE_SOURCES}
    )
endif()

if(MICROS_BUILD_INIT_SHELL)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_tty_service
        ${MICROS_INIT_SHELL_ROOT_TARGETS}
        micros_vfs_service
        micros_init
        micros_shell
        micros_echo
        micros_cat
        micros_ls
        micros_ps
    )
    target_compile_definitions(micros PRIVATE MICROS_BUILD_INIT_SHELL=1)
    target_sources(micros PRIVATE
        "${MICROS_INIT_SHELL_FIXTURE_SOURCE}"
        kernel/boot/init_shell_bootstrap.c
    )
    if(MICROS_BUILD_MFS_ROOT)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_MFS_ROOT=1)
        target_sources(micros PRIVATE kernel/vm/vm_file_syscall.c)
        add_dependencies(micros micros_mfs_root_seed)
    endif()
    if(MICROS_BUILD_FULL_OS)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_FULL_OS=1)
    endif()
    if(MICROS_BUILD_VM_FAULT_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_VM_FAULT_TEST=1)
    endif()
    if(MICROS_BUILD_VFS_POSIX_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_VFS_POSIX_TEST=1)
    endif()
    if(MICROS_BUILD_EXEC_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_EXEC_TEST=1)
    endif()
    if(MICROS_BUILD_FORK_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_FORK_TEST=1)
    endif()
    if(MICROS_BUILD_SIGNALS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_SIGNALS_TEST=1)
    endif()
    if(MICROS_BUILD_JOB_CONTROL_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_JOB_CONTROL_TEST=1)
    endif()
    if(MICROS_BUILD_CREDENTIALS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_CREDENTIALS_TEST=1)
    endif()
    if(MICROS_BUILD_TIMERS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_TIMERS_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_LIBC_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_LIBC_TEST=1)
    endif()
    if(MICROS_BUILD_TERMIOS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_TERMIOS_TEST=1)
    endif()
    if(MICROS_BUILD_PTHREAD_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_PTHREAD_TEST=1)
    endif()
    if(MICROS_BUILD_SOCKETS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_SOCKETS_TEST=1)
    endif()
    if(MICROS_BUILD_PTRACE_COREDUMP_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_PTRACE_COREDUMP_TEST=1)
    endif()
    if(MICROS_BUILD_SHUTDOWN_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_SHUTDOWN_TEST=1)
    endif()
    if(MICROS_BUILD_SYSINFO_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_SYSINFO_TEST=1)
    endif()
    if(MICROS_BUILD_SMP_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_SMP_TEST=1)
    endif()
    if(MICROS_BUILD_NET_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_NET_TEST=1)
    endif()
    if(MICROS_BUILD_VIRTIO_PERIPH_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_VIRTIO_PERIPH_TEST=1)
    endif()
    if(MICROS_BUILD_STORAGE_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_STORAGE_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_SHELL_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_SHELL_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_UTILS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_UTILS_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_EXT_UTILS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_EXT_UTILS_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_CONFORMANCE_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_CONFORMANCE_TEST=1)
    endif()
    if(MICROS_BUILD_DLFCN_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_DLFCN_TEST=1)
    endif()
    if(MICROS_BUILD_MATH_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_MATH_TEST=1)
    endif()
    if(MICROS_BUILD_RT_SIGNALS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_RT_SIGNALS_TEST=1)
    endif()
    if(MICROS_BUILD_AIO_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_AIO_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_LANG_UTILS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_LANG_UTILS_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_BASE_UTILS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_BASE_UTILS_TEST=1)
    endif()
    if(MICROS_BUILD_POSIX_DEV_UTILS_TEST)
        target_compile_definitions(micros PRIVATE MICROS_BUILD_POSIX_DEV_UTILS_TEST=1)
    endif()
endif()

if(MICROS_BUILD_SHELL_TEST)
    target_compile_definitions(
        micros
        PRIVATE MICROS_BUILD_SHELL_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            kernel/tests/shell/shell_test.c
            kernel/tests/shell/shell_test_runtime.c
            kernel/tests/shell/shell_test_capture.c
            kernel/tests/shell/shell_test_services.c
            kernel/tests/shell/shell_test_service_checks.c
            kernel/tests/shell/shell_test_report.c
            ${MICROS_ELF_SPAWN_RESOURCE_SOURCES}
    )
endif()

if(MICROS_BUILD_VFS_SERVICE_TEST)
    add_dependencies(
        micros
        micros_bootstrap_launcher
        micros_vm_server
        micros_pm_service
        micros_tty_service
        micros_ramfs_service
        micros_vfs_service
        micros_vfs_service_probe
    )
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_VFS_SERVICE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            "${MICROS_VFS_SERVICE_FIXTURE_SOURCE}"
            kernel/tests/vfs/vfs_service_test.c
    )
endif()

set_target_properties(
    micros
    PROPERTIES
        OUTPUT_NAME micros
        SUFFIX ".elf"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kernel"
        LINK_DEPENDS
            "${MICROS_LINKER_SCRIPT};${CMAKE_CURRENT_SOURCE_DIR}/tools/check_elf_sections.py"
)

target_include_directories(
    micros
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_definitions(
    micros
    PRIVATE
        "MICROS_VERSION=\"${PROJECT_VERSION}\""
)

if(MICROS_BUILD_PANIC_TEST)
    target_compile_definitions(micros PRIVATE MICROS_BUILD_PANIC_TEST=1)
endif()

if(MICROS_BUILD_TRAP_TEST)
    target_compile_definitions(micros PRIVATE MICROS_BUILD_TRAP_TEST=1)
endif()

if(MICROS_BUILD_TIMER_TEST)
    target_compile_definitions(micros PRIVATE MICROS_BUILD_TIMER_TEST=1)
endif()

if(MICROS_BUILD_FRAME_ALLOCATOR_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_FRAME_ALLOCATOR_TEST=1
    )
endif()

if(MICROS_BUILD_TRAP_PANIC_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_TRAP_PANIC_TEST=1
    )
endif()

if(MICROS_BUILD_MMU_TEST)
    target_compile_definitions(micros PRIVATE MICROS_BUILD_MMU_TEST=1)
    target_sources(
        micros
        PRIVATE
            arch/riscv64/mmu_test.S
            kernel/tests/memory/mmu_test.c
    )
endif()

if(MICROS_BUILD_GRANT_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_GRANT_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            kernel/tests/grant/grant_test.c
    )
endif()

if(MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST OR MICROS_BUILD_TTY_SERVICE_TEST)
    target_sources(micros PRIVATE
        tests/qemu/bootstrap_command_work.c tests/work/work_counts.c)
    set_source_files_properties(
        kernel/objects/kernel_objects.c
        kernel/objects/kernel_object_validation.c
        kernel/scheduler/scheduler_core_validate.c
        kernel/endpoint/endpoint_registry.c
        kernel/endpoint/endpoint_object_validation.c
        kernel/ipc/ipc_runtime.c
        kernel/boot/bootstrap_control_core.c
        kernel/boot/bootstrap_transitions.c
        kernel/boot/bootstrap_runtime_validation.c
        kernel/memory/bootstrap_memory.c
        kernel/memory/frame_ownership_validation.c
        kernel/memory/user_address_space_validation.c
        kernel/memory/user_address_space_tty.c
        kernel/grant/grant.c
        kernel/grant/grant_runtime.c
        kernel/vm/vm_handoff_core.c
        kernel/vm/vm_handoff_runtime.c
        kernel/tty/tty_handoff_runtime_validate.c
        kernel/execution/user_execution_validation.c
        kernel/trap/syscall.c
        kernel/tests/boot/bootstrap_test.c
        kernel/tests/tty/tty_service_test.c
        tests/qemu/bootstrap_command_work.c
        tests/work/work_counts.c
        PROPERTIES COMPILE_DEFINITIONS
            "MICROS_TEST_WORK_COUNTS=1;MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS=1"
    )
endif()

if(MICROS_BUILD_GRANT_SYSCALL_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_GRANT_SYSCALL_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/grant_syscall_test.S
            ${MICROS_GRANT_SYSCALL_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_OBJECT_MODEL_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_OBJECT_MODEL_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            ${MICROS_KERNEL_OBJECT_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_ENDPOINT_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_ENDPOINT_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            ${MICROS_ENDPOINT_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_IPC_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_IPC_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            ${MICROS_IPC_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_IPC_ECALL_CORE_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_IPC_ECALL_CORE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/ipc_ecall_test.S
            ${MICROS_IPC_ECALL_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_IPC_SYSCALL_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_IPC_SYSCALL_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/ipc_syscall_test.S
            ${MICROS_IPC_SYSCALL_QEMU_TEST_SOURCES}
            tests/qemu/selected_ipc_work.c
            tests/work/work_counts.c
    )
    set_source_files_properties(
        kernel/objects/kernel_objects.c
        kernel/objects/kernel_object_validation.c
        kernel/scheduler/scheduler_core_validate.c
        kernel/endpoint/endpoint_registry.c
        kernel/endpoint/endpoint_object_validation.c
        kernel/ipc/ipc_runtime.c
        kernel/ipc/ipc_buffer.c
        kernel/ipc/ipc_syscall.c
        kernel/scheduler/scheduler_completion.c
        tests/qemu/selected_ipc_work.c
        kernel/tests/ipc/ipc_syscall_test_report.c
        tests/work/work_counts.c
        PROPERTIES COMPILE_DEFINITIONS MICROS_TEST_WORK_COUNTS=1
    )
endif()

if(MICROS_BUILD_IPC_SYSCALL_PANIC_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_IPC_SYSCALL_PANIC_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/ipc_syscall_panic_test.S
            kernel/tests/ipc/ipc_syscall_panic_test.c
    )
endif()

if(MICROS_BUILD_NESTED_TRAP_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_NESTED_TRAP_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/nested_trap_test.S
    )
endif()

if(MICROS_BUILD_FRAME_OWNERSHIP_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_FRAME_OWNERSHIP_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            ${MICROS_FRAME_OWNERSHIP_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_USER_ADDRESS_SPACE_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_USER_ADDRESS_SPACE_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/user_address_space_test.S
            ${MICROS_USER_ADDRESS_SPACE_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/address_space_handoff_test.S
            ${MICROS_ADDRESS_SPACE_HANDOFF_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_USER_EXECUTION_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_USER_EXECUTION_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/user_execution_test.S
            ${MICROS_USER_EXECUTION_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_SCHEDULER_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_SCHEDULER_TEST=1
    )
    target_sources(
        micros
        PRIVATE
            arch/riscv64/scheduler_test.S
            ${MICROS_SCHEDULER_QEMU_TEST_SOURCES}
    )
    target_sources(micros PRIVATE
        tests/qemu/common_scheduler_return_work.c
        tests/work/work_counts.c
    )
    set_source_files_properties(
        tests/qemu/common_scheduler_return_work.c tests/work/work_counts.c
        PROPERTIES COMPILE_DEFINITIONS MICROS_TEST_WORK_COUNTS=1
    )
endif()

if(
    MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST
    OR MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST
)
    target_sources(
        micros
        PRIVATE
            arch/riscv64/scheduler_test.S
            ${MICROS_SCHEDULER_INVALID_QEMU_TEST_SOURCES}
    )
endif()

if(MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST=1
    )
endif()

if(MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST)
    target_compile_definitions(
        micros
        PRIVATE
            MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST=1
    )
endif()

if(MICROS_BUILD_TRAP_TEST OR MICROS_BUILD_TRAP_PANIC_TEST)
    target_sources(micros PRIVATE arch/riscv64/trap_test.S)
endif()

target_compile_options(
    micros
    PRIVATE
        ${MICROS_RISCV_ARCH_FLAGS}
        -mcmodel=medany
        -msmall-data-limit=0
        -mno-save-restore
        -ffunction-sections
        -fdata-sections
        -g3
        "$<$<COMPILE_LANGUAGE:C>:-fno-omit-frame-pointer;-mno-omit-leaf-frame-pointer;-fno-optimize-sibling-calls>"
        "$<$<COMPILE_LANGUAGE:C>:-std=c17;-ffreestanding;-fno-builtin;-fno-common;-fno-pic;-fno-pie;-fno-stack-protector;-fno-unwind-tables;-fno-asynchronous-unwind-tables;-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=>"
        "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Werror;-Wpedantic;-Wmissing-prototypes;-Wstrict-prototypes;-Wframe-larger-than=5632>"
)

set_source_files_properties(
    kernel/diagnostic/panic.c
    kernel/diagnostic/panic_control.c
    kernel/diagnostic/panic_control_core.c
    kernel/diagnostic/panic_history.c
    kernel/diagnostic/panic_trace.c
    kernel/diagnostic/panic_trace_core.c
    kernel/trap/trap_fault.c
    PROPERTIES
        COMPILE_OPTIONS "-Wframe-larger-than=1024"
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
        micros
        PRIVATE
            "$<$<COMPILE_LANGUAGE:C>:-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/kernel/${kernel_directory}/=kernel/>"
    )
endforeach()

target_link_options(
    micros
    PRIVATE
        ${MICROS_RISCV_ARCH_FLAGS}
        -mcmodel=medany
        -nostdlib
        -static
        "--ld-path=${MICROS_LD_LLD}"
        "-Wl,-T,${MICROS_LINKER_SCRIPT}"
        -Wl,--build-id=none
        -Wl,--fatal-warnings
        -Wl,--gc-sections
        -Wl,--no-relax
        "-Wl,-Map,${CMAKE_BINARY_DIR}/kernel/micros.map"
)

if(NOT CMAKE_NM OR NOT CMAKE_READELF)
    message(FATAL_ERROR "LLVM nm and readelf are required for ELF validation")
endif()

add_custom_command(
    TARGET micros
    POST_BUILD
    COMMAND
        "${MICROS_PYTHON}"
        ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_elf_sections.py"
        --readelf
        "${CMAKE_READELF}"
        --nm
        "${CMAKE_NM}"
        --elf
        "$<TARGET_FILE:micros>"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM
)
