# Static RISC-V64 microkernel services and bootstrap fixtures (Milestone 16).

if(
    MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST
    OR MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST
    OR MICROS_BUILD_BOOTSTRAP_MANIFEST_PANIC_TEST
    OR MICROS_BUILD_VM_HANDOFF_TEST
    OR MICROS_BUILD_PM_SERVICE_TEST
    OR MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST
    OR MICROS_BUILD_TTY_SERVICE_TEST
    OR MICROS_BUILD_TTY_SERVICE_IMAGE
    OR MICROS_BUILD_RAMFS_SERVICE_IMAGE
    OR MICROS_BUILD_VFS_SERVICE_IMAGE
    OR MICROS_BUILD_DS_SERVICE_IMAGE
    OR MICROS_BUILD_DS_SERVICE_TEST
    OR MICROS_BUILD_SCHED_SERVICE_IMAGE
    OR MICROS_BUILD_SCHED_SERVICE_TEST
    OR MICROS_BUILD_RS_SERVICE_IMAGE
    OR MICROS_BUILD_RS_SERVICE_TEST
    OR MICROS_BUILD_BLK_SERVICE_IMAGE
    OR MICROS_BUILD_BLK_SERVICE_TEST
    OR MICROS_BUILD_IRQ_ROUTING_TEST
    OR MICROS_BUILD_IPC_ASYNC_TEST
    OR MICROS_BUILD_IPC_FILTER_TEST
    OR MICROS_BUILD_GRANT_EXT_TEST
    OR MICROS_BUILD_MFS_SERVICE_IMAGE
    OR MICROS_BUILD_MFS_SERVICE_TEST
    OR MICROS_BUILD_RAMFS_SERVICE_TEST
    OR MICROS_BUILD_VFS_SERVICE_TEST
    OR MICROS_BUILD_ELF_SPAWN_TEST
    OR MICROS_BUILD_INIT_SHELL
    OR MICROS_BUILD_VM_READY_EARLY_TEST
    OR MICROS_BUILD_VM_SELF_FAULT_TEST
    OR MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST
)
    function(micros_add_bootstrap_user target output_name)
        add_executable(
            "${target}"
            lib/runtime/memory.c
            lib/runtime/memory_symbols.c
            lib/runtime/raw_syscall.S
            lib/runtime/runtime.c
            lib/runtime/start.S
            ${ARGN}
        )
        set_target_properties(
            "${target}"
            PROPERTIES
                OUTPUT_NAME "${output_name}"
                SUFFIX ".elf"
                RUNTIME_OUTPUT_DIRECTORY
                    "${CMAKE_BINARY_DIR}/bootstrap"
                LINK_DEPENDS
                    "${MICROS_USER_LINKER_SCRIPT};${MICROS_USER_ELF_CHECKER_SOURCES}"
        )
        target_include_directories(
            "${target}"
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}"
                "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        target_compile_features("${target}" PRIVATE c_std_17)
        target_compile_options(
            "${target}"
            PRIVATE
                ${MICROS_RISCV_ARCH_FLAGS}
                -mcmodel=medany
                -msmall-data-limit=0
                -mno-save-restore
                -ffunction-sections
                -fdata-sections
                -g0
                "$<$<COMPILE_LANGUAGE:C>:-std=c17;-ffreestanding;-fno-builtin;-fno-common;-fno-pic;-fno-pie;-fno-stack-protector;-fno-unwind-tables;-fno-asynchronous-unwind-tables>"
                "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Werror;-Wpedantic;-Wmissing-prototypes;-Wstrict-prototypes;-Wframe-larger-than=1792>"
        )
        target_link_options(
            "${target}"
            PRIVATE
                ${MICROS_RISCV_ARCH_FLAGS}
                -mcmodel=medany
                -nostdlib
                -static
                "--ld-path=${MICROS_LD_LLD}"
                "-Wl,-T,${MICROS_USER_LINKER_SCRIPT}"
                -Wl,--build-id=none
                -Wl,--fatal-warnings
                -Wl,--gc-sections
                -Wl,--no-relax
                -Wl,-z,max-page-size=4096
                -Wl,-z,common-page-size=4096
                "-Wl,-Map,${CMAKE_BINARY_DIR}/bootstrap/${output_name}.map"
        )
        set(user_elf_budget "")
        if("${target}" STREQUAL "micros_pm_service")
            target_compile_options("${target}" PRIVATE -Os)
            set(
                user_elf_budget
                --resident-page-limit
                64
                --stack-page-count
                2
            )
        endif()
        add_custom_command(
            TARGET "${target}"
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:${target}>"
                ${user_elf_budget}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endfunction()

    if(
        MICROS_BUILD_TTY_SERVICE_IMAGE
        OR MICROS_BUILD_TTY_SERVICE_TEST
        OR MICROS_BUILD_RAMFS_SERVICE_TEST
        OR MICROS_BUILD_VFS_SERVICE_TEST
        OR MICROS_BUILD_ELF_SPAWN_TEST
        OR MICROS_BUILD_INIT_SHELL
        OR MICROS_BUILD_DS_SERVICE_TEST
        OR MICROS_BUILD_SCHED_SERVICE_TEST
        OR MICROS_BUILD_IRQ_ROUTING_TEST
    )
        micros_add_bootstrap_user(
            micros_tty_service
            micros-tty-service
            servers/tty/tty_control.c
            servers/tty/tty_diagnostic.c
            servers/tty/tty_core.c
        lib/tty/tty_ldisc.c
            servers/tty/tty_service.c
            ${MICROS_TTY_SERVICE_CORE_SOURCES}
            servers/tty/tty_uart.c
            servers/tty/tty_uart_bus.c
        )
        if(
            MICROS_BUILD_TTY_SERVICE_TEST OR MICROS_BUILD_RAMFS_SERVICE_TEST
            OR MICROS_BUILD_VFS_SERVICE_TEST OR MICROS_BUILD_ELF_SPAWN_TEST
            OR MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_DS_SERVICE_TEST
            OR MICROS_BUILD_SCHED_SERVICE_TEST OR MICROS_BUILD_IRQ_ROUTING_TEST
        )
            target_sources(micros_tty_service PRIVATE tests/qemu/tty_output_drain.c)
            target_compile_definitions(micros_tty_service PRIVATE MICROS_TEST_TTY_OUTPUT_DRAIN=1)
        endif()
        if(MICROS_BUILD_IRQ_ROUTING_TEST)
            target_compile_definitions(
                micros_tty_service
                PRIVATE
                    MICROS_TTY_CONFIGURED_VFS_SERVICE_ID=5
            )
        endif()
        if(MICROS_BUILD_SCHED_SERVICE_TEST)
            target_compile_definitions(
                micros_tty_service
                PRIVATE
                    MICROS_TTY_CONFIGURED_VFS_SERVICE_ID=7
            )
        endif()
        if(MICROS_BUILD_TTY_SERVICE_TEST)
            target_sources(
                micros_tty_service
                PRIVATE
                    tests/qemu/tty_service_claim_wait.S
                    tests/qemu/diagnostic_history_tty.c
            )
            target_compile_definitions(
                micros_tty_service
                PRIVATE
                    MICROS_BUILD_TTY_SERVICE_TEST=1
                    MICROS_TTY_CONFIGURED_VFS_SERVICE_ID=5
            )
        endif()
    endif()

    if(
        MICROS_BUILD_RAMFS_SERVICE_IMAGE
        OR MICROS_BUILD_RAMFS_SERVICE_TEST
        OR MICROS_BUILD_VFS_SERVICE_TEST
        OR MICROS_BUILD_ELF_SPAWN_TEST
        OR (MICROS_BUILD_SHELL_TEST AND NOT MICROS_BUILD_MFS_ROOT)
    )
        set(MICROS_RAMFS_SERVICE_SEED_IMAGE "${MICROS_RAMFS_SEED_IMAGE}")
        if(MICROS_BUILD_ELF_SPAWN_TEST)
            set(MICROS_RAMFS_SERVICE_SEED_IMAGE "${MICROS_ELF_SPAWN_SEED_IMAGE}")
        elseif(MICROS_BUILD_SHELL_TEST)
            set(MICROS_RAMFS_SERVICE_SEED_IMAGE "${MICROS_USERLAND_SEED_IMAGE}")
        endif()
        set(
            MICROS_RAMFS_EMBEDDED_SEED_SOURCE
            "${CMAKE_BINARY_DIR}/generated/ramfs_embedded_seed.c"
        )
        add_custom_command(
            OUTPUT "${MICROS_RAMFS_EMBEDDED_SEED_SOURCE}"
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_ramfs_seed.py"
                --input
                "${MICROS_RAMFS_SERVICE_SEED_IMAGE}"
                --output
                "${MICROS_RAMFS_EMBEDDED_SEED_SOURCE}"
            DEPENDS
                "${MICROS_RAMFS_SERVICE_SEED_IMAGE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_ramfs_seed.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/servers/ramfs/ramfs_embedded_seed.h"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        set_source_files_properties(
            "${MICROS_RAMFS_EMBEDDED_SEED_SOURCE}"
            PROPERTIES GENERATED TRUE
        )
        micros_add_bootstrap_user(
            micros_ramfs_service
            micros-ramfs-service
            "${MICROS_RAMFS_EMBEDDED_SEED_SOURCE}"
            lib/algorithm/bounded_sort.c
            ${MICROS_RAMFS_CORE_SOURCES}
            servers/ramfs/ramfs_seed.c
            servers/ramfs/ramfs_service.c
        )
        add_custom_command(
            TARGET micros_ramfs_service
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:micros_ramfs_service>"
                --resident-page-limit
                192
                --stack-page-count
                1
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()

    if(
        MICROS_BUILD_VFS_SERVICE_IMAGE
        OR MICROS_BUILD_VFS_SERVICE_TEST
        OR MICROS_BUILD_ELF_SPAWN_TEST
        OR MICROS_BUILD_INIT_SHELL
    )
        if(MICROS_BUILD_FULL_OS)
            set(MICROS_VFS_SERVICE_FS_SOURCES ${MICROS_VFS_PORTABLE_CORE_SOURCES})
        else()
            set(
                MICROS_VFS_SERVICE_FS_SOURCES
                ${MICROS_VFS_PORTABLE_SOURCES}
                lib/virtio/virtio_9p.c
            )
        endif()
        micros_add_bootstrap_user(
            micros_vfs_service
            micros-vfs-service
            ${MICROS_SPAWN_REQUEST_SOURCES}
            ${MICROS_VFS_SERVICE_FS_SOURCES}
            lib/virtio/virtio_blk.c
            lib/virtio/virtio_rng.c
            servers/vfs/vfs_virtio_periph.c
            servers/vfs/vfs_service_core.c
            servers/vfs/vfs_service.c
        )
        if(MICROS_BUILD_FULL_OS)
            target_compile_definitions(
                micros_vfs_service
                PRIVATE
                    MICROS_VFS_BUILTIN_SECONDARY_FS=0
            )
        endif()
        target_compile_options(micros_vfs_service PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
        add_custom_command(
            TARGET micros_vfs_service
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:micros_vfs_service>"
                --resident-page-limit
                512
                --stack-page-count
                4
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        if(MICROS_BUILD_VFS_SERVICE_TEST)
            target_compile_definitions(
                micros_vfs_service
                PRIVATE
                    MICROS_BUILD_VFS_SERVICE_TEST=1
            )
        endif()
        if(MICROS_BUILD_ELF_SPAWN_TEST)
            target_compile_definitions(micros_vfs_service PRIVATE MICROS_BUILD_ELF_SPAWN_TEST=1)
        elseif(MICROS_BUILD_SHELL_TEST)
            target_compile_definitions(micros_vfs_service PRIVATE MICROS_BUILD_SHELL_TEST=1)
        endif()
        if(MICROS_BUILD_MFS_ROOT)
            target_sources(micros_vfs_service PRIVATE
                lib/vm/vm_file_protocol.c
                servers/vfs/vfs_file.c
                servers/vfs/vfs_mfs.c
            )
            target_compile_definitions(micros_vfs_service PRIVATE MICROS_VFS_MFS_ROOT=1)
            if(MICROS_BUILD_FULL_OS)
                target_compile_definitions(micros_vfs_service PRIVATE MICROS_BUILD_FULL_OS=1)
            endif()
        elseif(MICROS_BUILD_NET_TEST)
            target_compile_definitions(micros_vfs_service PRIVATE MICROS_BUILD_NET_TEST=1)
        endif()
    endif()

    if(
        MICROS_BUILD_DS_SERVICE_IMAGE
        OR MICROS_BUILD_DS_SERVICE_TEST
        OR MICROS_BUILD_SCHED_SERVICE_TEST
        OR MICROS_BUILD_RS_SERVICE_TEST
        OR MICROS_BUILD_BLK_SERVICE_TEST
        OR MICROS_BUILD_MFS_SERVICE_TEST
        OR MICROS_BUILD_FULL_OS
    )
        micros_add_bootstrap_user(
            micros_ds_service
            micros-ds-service
            servers/ds/ds_codec.c
            servers/ds/ds_core.c
            servers/ds/ds_subscribe.c
            servers/ds/ds_service.c
        )
        if(MICROS_BUILD_DS_SERVICE_TEST)
            target_compile_definitions(
                micros_ds_service
                PRIVATE
                    MICROS_DS_CONFIGURED_SERVICE_ID=5
                    MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID=6
            )
        elseif(MICROS_BUILD_SCHED_SERVICE_TEST)
            target_compile_definitions(
                micros_ds_service
                PRIVATE
                    MICROS_DS_CONFIGURED_SERVICE_ID=5
                    MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID=3
            )
        elseif(MICROS_BUILD_RS_SERVICE_TEST)
            target_compile_definitions(
                micros_ds_service
                PRIVATE
                    MICROS_DS_CONFIGURED_SERVICE_ID=4
                    MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID=7
            )
        elseif(MICROS_BUILD_BLK_SERVICE_TEST OR MICROS_BUILD_MFS_SERVICE_TEST)
            target_compile_definitions(
                micros_ds_service
                PRIVATE
                    MICROS_DS_CONFIGURED_SERVICE_ID=4
                    MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID=3
            )
        elseif(MICROS_BUILD_FULL_OS)
            target_compile_definitions(
                micros_ds_service
                PRIVATE
                    MICROS_DS_CONFIGURED_SERVICE_ID=9
                    MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID=11
            )
        endif()
        add_custom_command(
            TARGET micros_ds_service
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:micros_ds_service>"
                --resident-page-limit
                64
                --stack-page-count
                1
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()

    if(
        MICROS_BUILD_SCHED_SERVICE_IMAGE
        OR MICROS_BUILD_SCHED_SERVICE_TEST
        OR MICROS_BUILD_RS_SERVICE_TEST
        OR MICROS_BUILD_FULL_OS
    )
        micros_add_bootstrap_user(
            micros_sched_service
            micros-sched-service
            servers/sched/sched_control.c
            servers/sched/sched_core.c
            servers/sched/sched_service.c
        )
        if(MICROS_BUILD_SCHED_SERVICE_TEST)
            target_compile_definitions(
                micros_sched_service
                PRIVATE
                    MICROS_SCHED_SERVICE_TEST=1
                    MICROS_SCHED_CONFIGURED_SERVICE_ID=6
                    MICROS_SCHED_CONFIGURED_CONTROLLER_SERVICE_ID=3
                    MICROS_SCHED_CONFIGURED_DS_SERVICE_ID=5
                    MICROS_SCHED_CONFIGURED_BALANCE_TICKS=4
            )
        elseif(MICROS_BUILD_RS_SERVICE_TEST)
            target_compile_definitions(
                micros_sched_service
                PRIVATE
                    MICROS_SCHED_CONFIGURED_SERVICE_ID=5
                    MICROS_SCHED_CONFIGURED_CONTROLLER_SERVICE_ID=7
                    MICROS_SCHED_CONFIGURED_DS_SERVICE_ID=4
                    MICROS_SCHED_CONFIGURED_BALANCE_TICKS=16
            )
        elseif(MICROS_BUILD_FULL_OS)
            target_compile_definitions(
                micros_sched_service
                PRIVATE
                    MICROS_SCHED_CONFIGURED_SERVICE_ID=10
                    MICROS_SCHED_CONFIGURED_CONTROLLER_SERVICE_ID=11
                    MICROS_SCHED_CONFIGURED_DS_SERVICE_ID=9
                    MICROS_SCHED_CONFIGURED_BALANCE_TICKS=16
            )
        endif()
        add_custom_command(
            TARGET micros_sched_service
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:micros_sched_service>"
                --resident-page-limit
                32
                --stack-page-count
                1
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()

    if(MICROS_BUILD_RS_SERVICE_IMAGE OR MICROS_BUILD_RS_SERVICE_TEST OR MICROS_BUILD_FULL_OS)
        micros_add_bootstrap_user(
            micros_rs_service
            micros-rs-service
            servers/rs/rs_core.c
            servers/rs/rs_service.c
        )
        if(MICROS_BUILD_RS_SERVICE_TEST)
            target_compile_definitions(
                micros_rs_service
                PRIVATE
                    MICROS_RS_CONFIGURED_SERVICE_ID=7
                    MICROS_RS_CONFIGURED_ADMIN_SERVICE_ID=3
                    MICROS_RS_CONFIGURED_DS_SERVICE_ID=4
                    MICROS_RS_CONFIGURED_SCHED_SERVICE_ID=5
            )
        elseif(MICROS_BUILD_FULL_OS)
            target_compile_definitions(
                micros_rs_service
                PRIVATE
                    MICROS_RS_CONFIGURED_SERVICE_ID=11
                    MICROS_RS_CONFIGURED_ADMIN_SERVICE_ID=3
                    MICROS_RS_CONFIGURED_DS_SERVICE_ID=9
                    MICROS_RS_CONFIGURED_SCHED_SERVICE_ID=10
            )
        endif()
        add_custom_command(
            TARGET micros_rs_service
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:micros_rs_service>"
                --resident-page-limit
                48
                --stack-page-count
                1
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()

    if(MICROS_BUILD_BLK_SERVICE_IMAGE OR MICROS_BUILD_BLK_SERVICE_TEST
        OR MICROS_BUILD_MFS_SERVICE_TEST OR MICROS_BUILD_MFS_ROOT)
        micros_add_bootstrap_user(
            micros_blk_service
            micros-blk-service
            lib/virtio/virtio_blk.c
            lib/pcie/pcie.c
            lib/nvme/nvme.c
            lib/ahci/ahci.c
            lib/spi/sifive_spi.c
            lib/spi/sd_spi.c
            servers/blk/blk_core.c
            servers/blk/blk_service.c
        )
        if(MICROS_BUILD_MFS_ROOT)
            target_compile_definitions(micros_blk_service PRIVATE MICROS_BLK_CONFIGURED_DS_SERVICE_ID=0)
        elseif(MICROS_BUILD_BLK_SERVICE_TEST OR MICROS_BUILD_MFS_SERVICE_TEST)
            target_compile_definitions(
                micros_blk_service
                PRIVATE
                    MICROS_BLK_CONFIGURED_SERVICE_ID=5
                    MICROS_BLK_CONFIGURED_DS_SERVICE_ID=4
            )
        endif()
        add_custom_command(
            TARGET micros_blk_service
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:micros_blk_service>"
                --resident-page-limit
                96
                --stack-page-count
                2
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()

    if(MICROS_BUILD_MFS_SERVICE_IMAGE OR MICROS_BUILD_MFS_SERVICE_TEST OR MICROS_BUILD_MFS_ROOT)
        micros_add_bootstrap_user(
            micros_mfs_service micros-mfs-service
            ${MICROS_MFS_CORE_SOURCES} servers/mfs/mfs_service.c
        )
        target_compile_options(micros_mfs_service PRIVATE $<$<COMPILE_LANGUAGE:C>:-Os>)
        if(MICROS_BUILD_MFS_ROOT)
            target_compile_definitions(
                micros_mfs_service PRIVATE
                    MICROS_MFS_CONFIGURED_SERVICE_ID=7
                    MICROS_MFS_CONFIGURED_CLIENT_SERVICE_ID=6
            )
            if(MICROS_BUILD_FULL_OS)
                target_compile_definitions(
                    micros_mfs_service PRIVATE
                        MICROS_MFS_CONFIGURED_RECOVERY_DS_SERVICE_ID=9
                        MICROS_MFS_CONFIGURED_RECOVERY_RS_SERVICE_ID=11
                        MICROS_BUILD_FULL_OS=1
                )
            endif()
        elseif(MICROS_BUILD_MFS_SERVICE_TEST)
            target_compile_definitions(
                micros_mfs_service PRIVATE
                MICROS_MFS_CONFIGURED_CLIENT_SERVICE_ID=3
                MICROS_MFS_CONFIGURED_DS_SERVICE_ID=4
            )
        endif()
        if(MICROS_BUILD_FULL_OS)
            set(MICROS_MFS_PAGE_LIMIT 768)
        else()
            set(MICROS_MFS_PAGE_LIMIT 192)
        endif()
        add_custom_command(
            TARGET micros_mfs_service POST_BUILD
            COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf "$<TARGET_FILE:micros_mfs_service>" --resident-page-limit "${MICROS_MFS_PAGE_LIMIT}" --stack-page-count 2
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()

    if(MICROS_BUILD_NET_SERVICE_IMAGE OR MICROS_BUILD_NET_TEST OR MICROS_BUILD_FULL_OS)
        micros_add_bootstrap_user(
            micros_net_service micros-net-service
            ${MICROS_NET_CORE_SOURCES}
            lib/virtio/virtio_net.c
            lib/pcie/pcie.c
            lib/net_hw/cadence_gem.c
            lib/net_hw/e1000.c
            servers/net/net_service.c
        )
        target_compile_options(micros_net_service PRIVATE $<$<COMPILE_LANGUAGE:C>:-Os>)
        if(MICROS_BUILD_FULL_OS)
            target_compile_definitions(
                micros_net_service PRIVATE MICROS_NET_CONFIGURED_SERVICE_ID=8
            )
        endif()
        add_custom_command(
            TARGET micros_net_service POST_BUILD
            COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf "$<TARGET_FILE:micros_net_service>" --resident-page-limit 160 --stack-page-count 2
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()

    micros_add_bootstrap_user(
        micros_bootstrap_launcher
        micros-bootstrap-launcher
        ${MICROS_BOOTSTRAP_LAUNCHER_SOURCES}
    )
    if(
        MICROS_BUILD_VM_HANDOFF_TEST
        OR MICROS_BUILD_PM_SERVICE_TEST
        OR MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST
        OR MICROS_BUILD_TTY_SERVICE_TEST
        OR MICROS_BUILD_RAMFS_SERVICE_TEST
        OR MICROS_BUILD_VFS_SERVICE_TEST
        OR MICROS_BUILD_ELF_SPAWN_TEST
        OR MICROS_BUILD_INIT_SHELL
        OR MICROS_BUILD_DS_SERVICE_TEST
        OR MICROS_BUILD_SCHED_SERVICE_TEST
        OR MICROS_BUILD_RS_SERVICE_TEST
        OR MICROS_BUILD_BLK_SERVICE_TEST
        OR MICROS_BUILD_IRQ_ROUTING_TEST
        OR MICROS_BUILD_MFS_SERVICE_TEST
        OR MICROS_BUILD_VM_READY_EARLY_TEST
        OR MICROS_BUILD_VM_SELF_FAULT_TEST
        OR MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST
    )
        micros_add_bootstrap_user(
            micros_vm_server
            micros-vm-server
            ${MICROS_SPAWN_REQUEST_SOURCES}
            ${MICROS_VM_BOOT_VALIDATION_SOURCES}
            ${MICROS_VM_IMAGE_SOURCES}
            ${MICROS_VM_CORE_SOURCES}
            ${MICROS_VM_SERVICE_CORE_SOURCES}
            ${MICROS_VM_SERVICE_BACKEND_SOURCES}
            tests/qemu/vm_self_fault.S
            ${MICROS_VM_SERVICE_QEMU_SOURCES}
        )
        target_compile_options(micros_vm_server PRIVATE $<$<COMPILE_LANGUAGE:C>:-Os>)
        if(MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST)
            target_sources(
                micros_vm_server
                PRIVATE
                    tests/qemu/vm_scratch_preemption_vm.S
            )
        endif()
        add_custom_command(
            TARGET micros_vm_server
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf
                "$<TARGET_FILE:micros_vm_server>"
                --resident-page-limit
                896
                --stack-page-count
                1
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        if(MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_VM_SCRATCH_PREEMPTION_TEST=1
            )
        elseif(MICROS_BUILD_INIT_SHELL)
            target_compile_definitions(
                micros_vm_server
                PRIVATE MICROS_BUILD_INIT_SHELL=1
            )
            if(MICROS_BUILD_MFS_ROOT)
                target_compile_definitions(micros_vm_server PRIVATE MICROS_BUILD_MFS_ROOT=1)
                if(MICROS_BUILD_FULL_OS)
                    target_compile_definitions(micros_vm_server PRIVATE MICROS_BUILD_FULL_OS=1)
                endif()
                target_sources(micros_vm_server PRIVATE
                    lib/vm/vm_file_protocol.c
                    servers/vm/vm_file.c
                    servers/vm/vm_file_runtime.c
                )
            elseif(MICROS_BUILD_NET_TEST)
                target_compile_definitions(micros_vm_server PRIVATE MICROS_BUILD_NET_TEST=1)
            endif()
        elseif(MICROS_BUILD_ELF_SPAWN_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_BUILD_ELF_SPAWN_TEST=1
                    MICROS_TEST_WORK_COUNTS=1
                    MICROS_TEST_VM_COMMAND_COUNTS=1
            )
            target_sources(micros_vm_server PRIVATE tests/qemu/selected_vm_work.c tests/work/work_counts.c)
        elseif(MICROS_BUILD_VFS_SERVICE_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_VFS_SERVICE_TEST=1
            )
        elseif(MICROS_BUILD_DS_SERVICE_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_DS_SERVICE_TEST=1
            )
        elseif(MICROS_BUILD_SCHED_SERVICE_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_SCHED_SERVICE_TEST=1
            )
        elseif(MICROS_BUILD_RS_SERVICE_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_RS_SERVICE_TEST=1
            )
        elseif(MICROS_BUILD_BLK_SERVICE_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_BLK_SERVICE_TEST=1
            )
        elseif(MICROS_BUILD_IRQ_ROUTING_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_IRQ_ROUTING_TEST=1
            )
        elseif(MICROS_BUILD_MFS_SERVICE_TEST)
            target_compile_definitions(micros_vm_server PRIVATE MICROS_MFS_SERVICE_TEST=1)
        elseif(MICROS_BUILD_RAMFS_SERVICE_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_RAMFS_SERVICE_TEST=1
            )
        elseif(MICROS_BUILD_TTY_SERVICE_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_TTY_HANDOFF_TEST=1
            )
        elseif(MICROS_BUILD_PM_SERVICE_TEST)
            target_sources(
                micros_vm_server
                PRIVATE
                    "${MICROS_APPLICATION_RUNTIME_FIXTURE_SOURCE}"
                    tests/qemu/application_runtime_vm.c
            )
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_PM_SERVICE_TEST=1
            )
        elseif(MICROS_BUILD_VM_READY_EARLY_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_VM_READY_EARLY=1
            )
        elseif(MICROS_BUILD_VM_SELF_FAULT_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_VM_SELF_FAULT_RUNNING=1
            )
        elseif(MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST)
            target_compile_definitions(
                micros_vm_server
                PRIVATE
                    MICROS_VM_SELF_FAULT_SEALED=1
            )
        endif()
        if(MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
                tests/qemu/vm_scratch_preemption_peer.S
            )
            target_compile_definitions(
                micros_pm_service
                PRIVATE
                    MICROS_VM_SCRATCH_PREEMPTION_TEST=1
            )
            micros_add_bootstrap_user(
                micros_vm_scratch_preemption_driver
                micros-vm-scratch-preemption-driver
                tests/qemu/vm_scratch_preemption_driver.c
            )
            set(
                MICROS_VM_SCRATCH_PREEMPTION_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/vm_scratch_preemption_fixture.c"
            )
            add_custom_command(
                OUTPUT
                    "${MICROS_VM_SCRATCH_PREEMPTION_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_vm_scratch_preemption_fixture.py"
                    --launcher-elf
                    "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf
                    "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf
                    "$<TARGET_FILE:micros_pm_service>"
                    --driver-elf
                    "$<TARGET_FILE:micros_vm_scratch_preemption_driver>"
                    --output
                    "${MICROS_VM_SCRATCH_PREEMPTION_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_vm_scratch_preemption_driver
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_vm_scratch_preemption_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_VM_SCRATCH_PREEMPTION_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_PM_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
                tests/qemu/pm_service_report.S
            )
            target_compile_definitions(
                micros_pm_service
                PRIVATE
                    MICROS_PM_SERVICE_TEST=1
            )
            micros_add_bootstrap_user(
                micros_pm_service_probe
                micros-pm-service-probe
                tests/qemu/pm_service_probe.c
            )
            set(
                MICROS_PM_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/pm_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_PM_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_pm_service_fixture.py"
                    --launcher-elf
                    "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf
                    "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf
                    "$<TARGET_FILE:micros_pm_service>"
                    --probe-elf
                    "$<TARGET_FILE:micros_pm_service_probe>"
                    --output
                    "${MICROS_PM_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_pm_service_probe
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_pm_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_PM_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_TTY_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
            )
            micros_add_bootstrap_user(
                micros_tty_service_vfs
                micros-tty-service-vfs
                tests/qemu/tty_service_report.S
                tests/qemu/tty_service_vfs.c
            )
            set(
                MICROS_TTY_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/tty_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_TTY_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_tty_service_fixture.py"
                    --launcher-elf
                    "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf
                    "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf
                    "$<TARGET_FILE:micros_pm_service>"
                    --tty-elf
                    "$<TARGET_FILE:micros_tty_service>"
                    --vfs-elf
                    "$<TARGET_FILE:micros_tty_service_vfs>"
                    --output
                    "${MICROS_TTY_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_tty_service
                    micros_tty_service_vfs
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_tty_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_TTY_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_INIT_SHELL)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
            )
            target_compile_definitions(
                micros_pm_service
                PRIVATE
                    MICROS_BUILD_INIT_SHELL=1
            )
            if(MICROS_BUILD_NET_TEST)
                target_compile_definitions(
                    micros_pm_service
                    PRIVATE
                        MICROS_BUILD_NET_TEST=1
                )
            endif()
            set(
                MICROS_INIT_SHELL_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/init_shell_fixture.c"
            )
            if(MICROS_BUILD_FULL_OS)
                set(MICROS_INIT_SHELL_ROOT_ELFS
                    --blk-elf "$<TARGET_FILE:micros_blk_service>"
                    --mfs-elf "$<TARGET_FILE:micros_mfs_service>"
                    --net-elf "$<TARGET_FILE:micros_net_service>"
                    --ds-elf "$<TARGET_FILE:micros_ds_service>"
                    --sched-elf "$<TARGET_FILE:micros_sched_service>"
                    --rs-elf "$<TARGET_FILE:micros_rs_service>"
                )
                set(MICROS_INIT_SHELL_ROOT_TARGETS
                    micros_blk_service micros_mfs_service micros_net_service
                    micros_ds_service micros_sched_service micros_rs_service
                )
            elseif(MICROS_BUILD_MFS_ROOT)
                set(MICROS_INIT_SHELL_ROOT_ELFS
                    --blk-elf "$<TARGET_FILE:micros_blk_service>"
                    --mfs-elf "$<TARGET_FILE:micros_mfs_service>"
                )
                set(MICROS_INIT_SHELL_ROOT_TARGETS micros_blk_service micros_mfs_service)
            elseif(MICROS_BUILD_NET_TEST)
                set(MICROS_INIT_SHELL_ROOT_ELFS
                    --ramfs-elf "$<TARGET_FILE:micros_ramfs_service>"
                    --net-elf "$<TARGET_FILE:micros_net_service>"
                )
                set(MICROS_INIT_SHELL_ROOT_TARGETS micros_ramfs_service micros_net_service)
            else()
                set(MICROS_INIT_SHELL_ROOT_ELFS --ramfs-elf "$<TARGET_FILE:micros_ramfs_service>")
                set(MICROS_INIT_SHELL_ROOT_TARGETS micros_ramfs_service)
            endif()
            set(MICROS_INIT_SHELL_REPORT_ELF)
            set(MICROS_INIT_SHELL_REPORT_DEPENDENCIES)
            if(MICROS_BUILD_SHELL_TEST)
                set(MICROS_INIT_SHELL_REPORT_ELF --init-elf "$<TARGET_FILE:micros_init>")
                if(MICROS_BUILD_MFS_ROOT AND NOT MICROS_BUILD_FULL_OS)
                    list(APPEND MICROS_INIT_SHELL_REPORT_ELF --mfs-probe-elf "$<TARGET_FILE:micros_mfs_root_probe>")
                    list(APPEND MICROS_INIT_SHELL_REPORT_DEPENDENCIES micros_mfs_root_probe)
                endif()
            endif()
            add_custom_command(
                OUTPUT "${MICROS_INIT_SHELL_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_init_shell_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf "$<TARGET_FILE:micros_pm_service>"
                    --tty-elf "$<TARGET_FILE:micros_tty_service>"
                    --vfs-elf "$<TARGET_FILE:micros_vfs_service>"
                    ${MICROS_INIT_SHELL_ROOT_ELFS}
                    ${MICROS_INIT_SHELL_REPORT_ELF}
                    --output "${MICROS_INIT_SHELL_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_tty_service
                    ${MICROS_INIT_SHELL_ROOT_TARGETS}
                    micros_vfs_service
                    micros_init
                    ${MICROS_INIT_SHELL_REPORT_DEPENDENCIES}
                    ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_init_shell_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/kernel/tests/shell/shell_test_fixture.h"
                    "${CMAKE_CURRENT_SOURCE_DIR}/kernel/boot/init_shell_bootstrap.h"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_INIT_SHELL_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_ELF_SPAWN_TEST)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
                tests/qemu/elf_spawn_pm.c
                tests/qemu/elf_spawn_request.c
            )
            target_compile_definitions(
                micros_pm_service
                PRIVATE
                    MICROS_BUILD_ELF_SPAWN_TEST=1
            )
            set(
                MICROS_ELF_SPAWN_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/elf_spawn_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_ELF_SPAWN_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_elf_spawn_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf "$<TARGET_FILE:micros_pm_service>"
                    --tty-elf "$<TARGET_FILE:micros_tty_service>"
                    --ramfs-elf "$<TARGET_FILE:micros_ramfs_service>"
                    --vfs-elf "$<TARGET_FILE:micros_vfs_service>"
                    --init-elf "$<TARGET_FILE:micros_elf_spawn_init>"
                    --child-elf "$<TARGET_FILE:micros_elf_spawn_child>"
                    --output "${MICROS_ELF_SPAWN_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_tty_service
                    micros_ramfs_service
                    micros_vfs_service
                    micros_elf_spawn_init
                    micros_elf_spawn_child
                    ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_elf_spawn_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/kernel/tests/spawn/elf_spawn_test_fixture.h"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_ELF_SPAWN_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_VFS_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
            )
            micros_add_bootstrap_user(
                micros_vfs_service_probe
                micros-vfs-service-probe
                tests/qemu/vfs_service_report.S
                ${MICROS_VFS_PROBE_SOURCES}
            )
            set(
                MICROS_VFS_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/vfs_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_VFS_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_vfs_service_fixture.py"
                    --launcher-elf
                    "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf
                    "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf
                    "$<TARGET_FILE:micros_pm_service>"
                    --tty-elf
                    "$<TARGET_FILE:micros_tty_service>"
                    --ramfs-elf
                    "$<TARGET_FILE:micros_ramfs_service>"
                    --vfs-elf
                    "$<TARGET_FILE:micros_vfs_service>"
                    --application-elf
                    "$<TARGET_FILE:micros_vfs_service_probe>"
                    --output
                    "${MICROS_VFS_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_tty_service
                    micros_ramfs_service
                    micros_vfs_service
                    micros_vfs_service_probe
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_vfs_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_VFS_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_DS_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
            )
            micros_add_bootstrap_user(
                micros_ds_service_controller
                micros-ds-service-controller
                tests/qemu/ds_service_report.S
                tests/qemu/ds_service_client.c
                tests/qemu/ds_service_controller.c
            )
            micros_add_bootstrap_user(
                micros_ds_service_subscriber
                micros-ds-service-subscriber
                tests/qemu/ds_service_client.c
                tests/qemu/ds_service_subscriber.c
            )
            set(
                MICROS_DS_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/ds_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_DS_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ds_service_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf "$<TARGET_FILE:micros_pm_service>"
                    --tty-elf "$<TARGET_FILE:micros_tty_service>"
                    --ds-elf "$<TARGET_FILE:micros_ds_service>"
                    --controller-elf "$<TARGET_FILE:micros_ds_service_controller>"
                    --subscriber-elf "$<TARGET_FILE:micros_ds_service_subscriber>"
                    --output "${MICROS_DS_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_tty_service
                    micros_ds_service
                    micros_ds_service_controller
                    micros_ds_service_subscriber
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ds_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_DS_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_SCHED_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_sched_service_controller
                micros-sched-service-controller
                tests/qemu/sched_service_report.S
                tests/qemu/ds_service_client.c
                tests/qemu/sched_service_controller.c
            )
            micros_add_bootstrap_user(
                micros_sched_service_worker
                micros-sched-service-worker
                tests/qemu/ds_service_client.c
                tests/qemu/sched_service_worker.c
            )
            set(
                MICROS_SCHED_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/sched_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_SCHED_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_sched_service_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --controller-elf "$<TARGET_FILE:micros_sched_service_controller>"
                    --tty-elf "$<TARGET_FILE:micros_tty_service>"
                    --ds-elf "$<TARGET_FILE:micros_ds_service>"
                    --sched-elf "$<TARGET_FILE:micros_sched_service>"
                    --worker-elf "$<TARGET_FILE:micros_sched_service_worker>"
                    --output "${MICROS_SCHED_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_sched_service_controller
                    micros_tty_service
                    micros_ds_service
                    micros_sched_service
                    micros_sched_service_worker
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_sched_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_SCHED_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_RS_SERVICE_TEST)
            set(
                MICROS_RS_WORKER_EMBEDDED_SOURCE
                "${CMAKE_BINARY_DIR}/generated/rs_worker_embedded.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_RS_WORKER_EMBEDDED_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_rs_service_fixture.py"
                    --embed-worker-elf "$<TARGET_FILE:micros_rs_test_worker>"
                    --output "${MICROS_RS_WORKER_EMBEDDED_SOURCE}"
                DEPENDS
                    micros_rs_test_worker
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_rs_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_RS_WORKER_EMBEDDED_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
            micros_add_bootstrap_user(
                micros_rs_service_controller
                micros-rs-service-controller
                tests/qemu/rs_service_report.S
                servers/pm/pm_control.c
                tests/qemu/ds_service_client.c
                tests/qemu/rs_service_controller.c
            )
            micros_add_bootstrap_user(
                micros_rs_service_dependency
                micros-rs-service-dependency
                lib/spawn/spawn_request_build.c
                tests/qemu/ds_service_client.c
                tests/qemu/rs_service_dependency.c
                "${MICROS_RS_WORKER_EMBEDDED_SOURCE}"
            )
            set(
                MICROS_RS_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/rs_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_RS_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_rs_service_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --controller-elf "$<TARGET_FILE:micros_rs_service_controller>"
                    --ds-elf "$<TARGET_FILE:micros_ds_service>"
                    --sched-elf "$<TARGET_FILE:micros_sched_service>"
                    --dependency-elf "$<TARGET_FILE:micros_rs_service_dependency>"
                    --rs-elf "$<TARGET_FILE:micros_rs_service>"
                    --output "${MICROS_RS_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_rs_service_controller
                    micros_ds_service
                    micros_sched_service
                    micros_rs_service_dependency
                    micros_rs_service
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_rs_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_RS_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_BLK_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_blk_service_client
                micros-blk-service-client
                tests/qemu/blk_service_report.S
                tests/qemu/ds_service_client.c
                tests/qemu/blk_service_client.c
            )
            set(
                MICROS_BLK_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/blk_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_BLK_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_blk_service_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --client-elf "$<TARGET_FILE:micros_blk_service_client>"
                    --ds-elf "$<TARGET_FILE:micros_ds_service>"
                    --blk-elf "$<TARGET_FILE:micros_blk_service>"
                    --output "${MICROS_BLK_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_blk_service_client
                    micros_ds_service
                    micros_blk_service
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_blk_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_BLK_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_IRQ_ROUTING_TEST)
            micros_add_bootstrap_user(
                micros_irq_routing_peer
                micros-irq-routing-peer
                tests/qemu/irq_routing_peer.c
            )
            micros_add_bootstrap_user(
                micros_irq_routing_client
                micros-irq-routing-client
                tests/qemu/irq_routing_report.S
                tests/qemu/irq_routing_client.c
            )
            micros_add_bootstrap_user(
                micros_irq_routing_rs
                micros-irq-routing-rs
                tests/qemu/irq_routing_rs.c
            )
            micros_add_bootstrap_user(
                micros_irq_routing_blk
                micros-irq-routing-blk
                lib/virtio/virtio_blk.c
                tests/qemu/irq_routing_blk.c
            )
            set(
                MICROS_IRQ_ROUTING_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/irq_routing_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_IRQ_ROUTING_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_irq_routing_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --peer-elf "$<TARGET_FILE:micros_irq_routing_peer>"
                    --tty-elf "$<TARGET_FILE:micros_tty_service>"
                    --client-elf "$<TARGET_FILE:micros_irq_routing_client>"
                    --rs-elf "$<TARGET_FILE:micros_irq_routing_rs>"
                    --blk-elf "$<TARGET_FILE:micros_irq_routing_blk>"
                    --output "${MICROS_IRQ_ROUTING_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_irq_routing_peer
                    micros_tty_service
                    micros_irq_routing_client
                    micros_irq_routing_rs
                    micros_irq_routing_blk
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_irq_routing_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_IRQ_ROUTING_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        elseif(MICROS_BUILD_MFS_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_mfs_service_client micros-mfs-service-client
                tests/qemu/mfs_service_client.c tests/qemu/mfs_service_report.S
                tests/qemu/ds_service_client.c
            )
            set(MICROS_MFS_SERVICE_FIXTURE_SOURCE "${CMAKE_BINARY_DIR}/generated/mfs_service_fixture.c")
            add_custom_command(
                OUTPUT "${MICROS_MFS_SERVICE_FIXTURE_SOURCE}"
                COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_service_fixture.py"
                    --launcher-elf "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf "$<TARGET_FILE:micros_vm_server>"
                    --client-elf "$<TARGET_FILE:micros_mfs_service_client>"
                    --ds-elf "$<TARGET_FILE:micros_ds_service>"
                    --blk-elf "$<TARGET_FILE:micros_blk_service>"
                    --mfs-elf "$<TARGET_FILE:micros_mfs_service>"
                    --output "${MICROS_MFS_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher micros_vm_server micros_mfs_service_client
                    micros_ds_service micros_blk_service micros_mfs_service
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
        elseif(MICROS_BUILD_RAMFS_SERVICE_TEST)
            micros_add_bootstrap_user(
                micros_pm_service
                micros-pm-service
                servers/pm/pm_control.c
                ${MICROS_PM_CORE_SOURCES}
                ${MICROS_PM_SERVICE_SOURCES}
                ${MICROS_PM_COORDINATOR_SOURCES}
                ${MICROS_PM_RUNTIME_BACKEND_SOURCES}
                ${MICROS_SPAWN_REQUEST_SOURCES}
            )
            micros_add_bootstrap_user(
                micros_ramfs_service_vfs
                micros-ramfs-service-vfs
                tests/qemu/ramfs_service_report.S
                ${MICROS_RAMFS_QEMU_PEER_SOURCES}
            )
            set(
                MICROS_RAMFS_SERVICE_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/ramfs_service_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_RAMFS_SERVICE_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_service_fixture.py"
                    --launcher-elf
                    "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf
                    "$<TARGET_FILE:micros_vm_server>"
                    --pm-elf
                    "$<TARGET_FILE:micros_pm_service>"
                    --tty-elf
                    "$<TARGET_FILE:micros_tty_service>"
                    --ramfs-elf
                    "$<TARGET_FILE:micros_ramfs_service>"
                    --vfs-elf
                    "$<TARGET_FILE:micros_ramfs_service_vfs>"
                    --output
                    "${MICROS_RAMFS_SERVICE_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_pm_service
                    micros_tty_service
                    micros_ramfs_service
                    micros_ramfs_service_vfs
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_service_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_RAMFS_SERVICE_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        else()
            micros_add_bootstrap_user(
                micros_vm_handoff_probe
                micros-vm-handoff-probe
                tests/qemu/vm_handoff_probe.S
                tests/qemu/vm_handoff_probe.c
            )
            set(
                MICROS_VM_HANDOFF_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/vm_handoff_fixture.c"
            )
            add_custom_command(
                OUTPUT "${MICROS_VM_HANDOFF_FIXTURE_SOURCE}"
                COMMAND
                    "${MICROS_PYTHON}"
                    ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_vm_handoff_fixture.py"
                    --launcher-elf
                    "$<TARGET_FILE:micros_bootstrap_launcher>"
                    --vm-elf
                    "$<TARGET_FILE:micros_vm_server>"
                    --probe-elf
                    "$<TARGET_FILE:micros_vm_handoff_probe>"
                    --output
                    "${MICROS_VM_HANDOFF_FIXTURE_SOURCE}"
                DEPENDS
                    micros_bootstrap_launcher
                    micros_vm_server
                    micros_vm_handoff_probe
                    ${MICROS_USER_ELF_CHECKER_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_vm_handoff_fixture.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            set_source_files_properties(
                "${MICROS_VM_HANDOFF_FIXTURE_SOURCE}"
                PROPERTIES GENERATED TRUE
            )
        endif()
    elseif(MICROS_BUILD_IPC_ASYNC_TEST)
        micros_add_bootstrap_user(
            micros_ipc_async_probe
            micros-ipc-async-probe
            tests/qemu/ipc_async_probe.S
            tests/qemu/ipc_async_probe.c
        )
        set(
            MICROS_IPC_ASYNC_FIXTURE_SOURCE
            "${CMAKE_BINARY_DIR}/generated/ipc_async_fixture.c"
        )
        add_custom_command(
            OUTPUT "${MICROS_IPC_ASYNC_FIXTURE_SOURCE}"
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ipc_async_fixture.py"
                --elf "$<TARGET_FILE:micros_ipc_async_probe>"
                --output "${MICROS_IPC_ASYNC_FIXTURE_SOURCE}"
            DEPENDS
                micros_ipc_async_probe
                ${MICROS_USER_ELF_CHECKER_SOURCES}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ipc_async_fixture.py"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        set_source_files_properties(
            "${MICROS_IPC_ASYNC_FIXTURE_SOURCE}"
            PROPERTIES GENERATED TRUE
        )
    elseif(MICROS_BUILD_IPC_FILTER_TEST)
        micros_add_bootstrap_user(
            micros_ipc_filter_probe
            micros-ipc-filter-probe
            tests/qemu/ipc_filter_probe.S
            tests/qemu/ipc_filter_probe.c
        )
        set(
            MICROS_IPC_FILTER_FIXTURE_SOURCE
            "${CMAKE_BINARY_DIR}/generated/ipc_filter_fixture.c"
        )
        add_custom_command(
            OUTPUT "${MICROS_IPC_FILTER_FIXTURE_SOURCE}"
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ipc_filter_fixture.py"
                --elf "$<TARGET_FILE:micros_ipc_filter_probe>"
                --output "${MICROS_IPC_FILTER_FIXTURE_SOURCE}"
            DEPENDS
                micros_ipc_filter_probe
                ${MICROS_USER_ELF_CHECKER_SOURCES}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ipc_filter_fixture.py"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        set_source_files_properties(
            "${MICROS_IPC_FILTER_FIXTURE_SOURCE}"
            PROPERTIES GENERATED TRUE
        )
    elseif(MICROS_BUILD_GRANT_EXT_TEST)
        micros_add_bootstrap_user(
            micros_grant_ext_probe
            micros-grant-ext-probe
            tests/qemu/grant_ext_probe.S
            tests/qemu/grant_ext_probe.c
        )
        set(
            MICROS_GRANT_EXT_FIXTURE_SOURCE
            "${CMAKE_BINARY_DIR}/generated/grant_ext_fixture.c"
        )
        add_custom_command(
            OUTPUT "${MICROS_GRANT_EXT_FIXTURE_SOURCE}"
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_grant_ext_fixture.py"
                --elf "$<TARGET_FILE:micros_grant_ext_probe>"
                --output "${MICROS_GRANT_EXT_FIXTURE_SOURCE}"
            DEPENDS
                micros_grant_ext_probe
                ${MICROS_USER_ELF_CHECKER_SOURCES}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_grant_ext_fixture.py"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        set_source_files_properties(
            "${MICROS_GRANT_EXT_FIXTURE_SOURCE}"
            PROPERTIES GENERATED TRUE
        )
    else()
        micros_add_bootstrap_user(
            micros_bootstrap_probe
            micros-bootstrap-probe
            tests/qemu/bootstrap_probe.S
            tests/qemu/bootstrap_probe.c
        )
        if(MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST)
            target_compile_definitions(
                micros_bootstrap_probe
                PRIVATE
                    MICROS_BOOTSTRAP_PROBE_OMIT_READY=1
            )
        endif()
        set(
            MICROS_BOOTSTRAP_FIXTURE_SOURCE
            "${CMAKE_BINARY_DIR}/generated/bootstrap_fixture.c"
        )
        add_custom_command(
            OUTPUT "${MICROS_BOOTSTRAP_FIXTURE_SOURCE}"
            COMMAND
                "${MICROS_PYTHON}"
                ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
                --launcher-elf
                "$<TARGET_FILE:micros_bootstrap_launcher>"
                --probe-elf
                "$<TARGET_FILE:micros_bootstrap_probe>"
                --output
                "${MICROS_BOOTSTRAP_FIXTURE_SOURCE}"
            DEPENDS
                micros_bootstrap_launcher
                micros_bootstrap_probe
                ${MICROS_USER_ELF_CHECKER_SOURCES}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_bootstrap_fixture.py"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        set_source_files_properties(
            "${MICROS_BOOTSTRAP_FIXTURE_SOURCE}"
            PROPERTIES GENERATED TRUE
        )
    endif()
endif()
