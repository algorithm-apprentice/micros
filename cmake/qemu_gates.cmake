# RISC-V64 QEMU smoke, component, integration, full-OS, and packaging targets (Milestone 16).

if(MICROS_BUILD_OBJECT_MODEL_TEST)
    add_custom_target(
        test-qemu-object-model
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_OBJECT_MODEL_TEST_PASS process-generation=advanced stale=rejected thread-limit=enforced hart-local=preserved"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-object-model-test-report
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_ENDPOINT_TEST)
    add_custom_target(
        test-qemu-endpoint
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_ENDPOINT_TEST_PASS generation=validated profiles=immutable visibility=staged authorization=separate grants=generation-safe"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-endpoint-test-report
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_GRANT_TEST)
    add_custom_target(
        test-qemu-grant
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_GRANT_TEST_PASS identity=generation-safe directions=checked bounds=validated copies=atomic phase=bootstrap cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_IPC_TEST)
    add_custom_target(
        test-qemu-ipc
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_IPC_TEST_PASS endpoints=generation-safe queues=blocking calls=tokenized notifications=coalesced kernel-events=injected deadlock=rejected"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-ipc-test-report
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_IPC_ECALL_CORE_TEST)
    add_custom_target(
        test-qemu-ipc-ecall-core
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_IPC_ECALL_CORE_TEST_PASS dispatch=production guard=transactional completion=returned errors=stable registers=preserved"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_IPC_SYSCALL_TEST)
    add_custom_target(
        test-qemu-ipc-syscall
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --report-transcript
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_IPC_SYSCALL_TEST_PASS spaces=three operations=six blocking=validated calls=tokenized notifications=coalesced errors=stable completion=deferred registers=preserved cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_IPC_SYSCALL_PANIC_TEST)
    add_custom_target(
        test-qemu-ipc-syscall-panic
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=invalid-bootstrap-ipc-buffer"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-trap-context
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST)
    add_custom_target(
        test-qemu-bootstrap-launcher
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_BOOTSTRAP_TEST_PASS manifest=immutable order=topological profiles=exact endpoints=staged readiness=acknowledged authority=revoked"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --report-transcript
            --timeout
            20
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_VM_HANDOFF_TEST)
    add_custom_target(
        test-qemu-vm-handoff
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_VM_HANDOFF_TEST_PASS snapshot=validated ownership=handed-off vm=wired readiness=acknowledged authority=vm"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            45
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_PM_SERVICE_TEST)
    add_custom_target(
        test-qemu-pm-service
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PM_SERVICE_TEST_PASS handoff=complete readiness=acknowledged protocol=stable sealed=received prepare=aborted-reprepared activate=committed exit=detached-released resources=clean process-generation=advanced thread-generation=advanced tokens=advanced"
            --marker
            "MICROS_APPLICATION_RUNTIME_TEST_PASS image=checked argc=2 env=1 auxv=validated gp-tp=zero return=pm-exit code=37 cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            45
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST)
    add_custom_target(
        test-qemu-vm-scratch-preemption
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_VM_SCRATCH_PREEMPTION_TEST_PASS map=real timer=preempted roots=distinct inactive-validation=accepted reactivation=fenced sentinel=preserved commit=real stale-translation=faulted pte=absent ownership=transferable scratch=clear"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            45
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_TTY_SERVICE_TEST)
    add_custom_target(
        test-qemu-tty
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_TTY_TEST_PASS handoff=two-phase mapping=exact irq=deferred input=canonical output=interrupt-driven grants=checked"
            --serial-input-trigger
            "MICROS_TTY_INPUT_READY"
            --serial-input-hex
            "6d6963726f732d747479787f2d696e7075740d"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-diagnostic-forwarding
            --report-transcript
            --timeout
            90
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_DS_SERVICE_TEST)
    add_custom_target(
        test-qemu-ds
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_DS_TEST_PASS registry=dynamic grants=exact notify=async replace=invalidated purge=clean"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_SCHED_SERVICE_TEST)
    add_custom_target(
        test-qemu-sched
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_SCHED_TEST_PASS discovery=ds takeover=managed decay=noquantum balance=promoted nice=ok stop=released auth=enforced"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_RS_SERVICE_TEST)
    add_custom_target(
        test-qemu-rs
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_RS_TEST_PASS discovery=ds spawn=dynamic endpoint=rotated preserve=ok discard=ok watchdog=ok failbound=ok notify=async bootstrap=sealed"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_BLK_SERVICE_TEST)
    add_custom_target(
        test-qemu-blk
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_blk_reboot.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --disk-bytes
            524288
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --boot1-marker
            "MICROS_BLK_TEST_BOOT1_PASS discovery=ds auth=enforced virtio=modern eviction=ok fua=ok flush=ok bootstrap=sealed"
            --boot2-marker
            "MICROS_BLK_TEST_BOOT2_PASS discovery=ds reboot=durable verify=exact cache=hit bounds=enforced grants=exact bootstrap=sealed"
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_IRQ_ROUTING_TEST)
    add_custom_target(
        test-qemu-irq-routing
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_irq_routing.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --disk-bytes
            262144
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_IPC_ASYNC_TEST)
    add_custom_target(
        test-qemu-ipc-async
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_IPC_ASYNC_TEST_PASS sendnb=ok senda=ok backpressure=ok precedence=ok reply_receive=ok cancel=ok close=ok cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_IPC_FILTER_TEST)
    add_custom_target(
        test-qemu-ipc-filter
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_IPC_FILTER_TEST_PASS priv=ok blacklist=ok whitelist=ok reply_bypass=ok timed_match=ok timed_out=ok close=ok cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_GRANT_EXT_TEST)
    add_custom_target(
        test-qemu-grant-ext
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_GRANT_EXT_TEST_PASS priv=ok indirect=ok depth_cycle=ok magic_wildcard=ok try_fault=ok vsafecopy=ok close=ok cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_MFS_SERVICE_TEST)
    add_custom_target(
        test-qemu-mfs
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_blk_reboot.py"
            --qemu "${MICROS_QEMU}" --kernel "$<TARGET_FILE:micros>" --disk-bytes 262144
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY" --marker "MICROS_TRAP_READY"
            --cut-at-boot1-marker
            --boot1-marker "MICROS_MFS_TEST_CUT dirty=durable grants=balanced bootstrap=sealed"
            --boot2-marker "MICROS_MFS_TEST_PASS data=durable orphans=reclaimed unmount=clean"
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
endif()

if(MICROS_BUILD_RAMFS_SERVICE_TEST)
    add_custom_target(
        test-qemu-ramfs
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_RAMFS_TEST_PASS seed=validated mount=single lookup=bounded files=writable directories=cursor grants=checked refs=balanced"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_VFS_SERVICE_TEST)
    add_custom_target(
        test-qemu-vfs
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_VFS_TEST_PASS mount=single descriptors=owned paths=absolute,relative files=two-hop directories=translated console=two-hop grants=balanced"
            --serial-input-trigger
            "MICROS_VFS_TEST_INPUT_READY"
            --serial-input-hex
            "6d6963726f732d766673787f2d696e7075740d"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_ELF_SPAWN_TEST)
    add_custom_target(
        test-qemu-elf-spawn
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_TRAP_READY"
            --marker
            "MICROS_ELF_SPAWN_TEST_PASS services=production init=dynamic rollback=post-freeze arguments=validated descriptors=inherited io=two-hop exit=normal wait=one-shot resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

get_filename_component(_micros_board_profile "${CMAKE_BINARY_DIR}" NAME)
set(_micros_package_board_args
    --elf "$<TARGET_FILE:micros>"
    --output-dir "${CMAKE_BINARY_DIR}/board-image"
    --profile "${_micros_board_profile}"
)
set(_micros_package_board_depends
    micros
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/package_board_image.py"
)
if(_MICROS_LLVM_OBJCOPY)
    list(APPEND _micros_package_board_args --objcopy "${_MICROS_LLVM_OBJCOPY}")
endif()
if(DEFINED MICROS_MFS_ROOT_SEED_IMAGE AND MICROS_BUILD_MFS_ROOT)
    list(APPEND _micros_package_board_args --disk-image "${MICROS_MFS_ROOT_SEED_IMAGE}")
    list(APPEND _micros_package_board_depends "${MICROS_MFS_ROOT_SEED_IMAGE}")
endif()
add_custom_target(
    package-board-image
    COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/package_board_image.py"
        ${_micros_package_board_args}
    DEPENDS ${_micros_package_board_depends}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
    VERBATIM
)

if(MICROS_BUILD_SHELL_TEST AND MICROS_BUILD_FULL_OS)
    add_custom_target(
        test-qemu-os-full
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_os_full.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --suite all
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
    foreach(_micros_os_full_suite IN ITEMS core net toolchain)
        add_custom_target(
            "test-qemu-os-full-${_micros_os_full_suite}"
            COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_os_full.py"
                --qemu "${MICROS_QEMU}"
                --kernel "$<TARGET_FILE:micros>"
                --seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
                --suite "${_micros_os_full_suite}"
                --marker "MICROS_BOOT ${PROJECT_VERSION}"
            DEPENDS micros
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            USES_TERMINAL
        )
    endforeach()
    add_custom_target(
        test-qemu-ext2-root
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_ext2_root.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --mfs-seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros micros_mfs_root_seed
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
    add_custom_target(
        test-qemu-nvme-ext2-root
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_ext2_root.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --mfs-seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --nvme
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros micros_mfs_root_seed
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
    add_custom_target(
        test-qemu-sifive-u-ext2-root
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_ext2_root.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --mfs-seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --sifive-u
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros micros_mfs_root_seed
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
    add_custom_target(
        test-qemu-sysroot-pie
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_sysroot_pie.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --mfs-seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --sysroot "${CMAKE_BINARY_DIR}/sysroot"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros micros_mfs_root_seed micros_sysroot
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
    add_custom_target(
        test-qemu-upstream-pkgs
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_upstream_pkgs.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --mfs-seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --sysroot "${CMAKE_BINARY_DIR}/sysroot"
            --ports-work-dir "${CMAKE_BINARY_DIR}/ports"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros micros_mfs_root_seed micros_sysroot
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
    add_custom_target(
        test-qemu-netbsd-userland
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_netbsd_userland.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --mfs-seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --sysroot "${CMAKE_BINARY_DIR}/sysroot"
            --ports-work-dir "${CMAKE_BINARY_DIR}/ports-netbsd"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros micros_mfs_root_seed micros_sysroot
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_SHELL_TEST AND MICROS_BUILD_MFS_ROOT)
    add_custom_target(
        test-qemu-mfs-root
        COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_mfs_root.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --seed-image "${MICROS_MFS_ROOT_SEED_IMAGE}"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_SHELL_TEST AND MICROS_BUILD_VM_FAULT_TEST)
    add_custom_target(
        test-qemu-vm-fault
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_TRAP_READY"
            --marker "MICROS_VM_FAULT_DEMAND_PASS"
            --marker "MICROS_VM_FAULT_GRANT_PASS"
            --marker "MICROS_VM_FAULT_MPROTECT_PASS"
            --marker "MICROS_VM_FAULT_EXEC_PASS"
            --marker "MICROS_VM_FAULT_CONTAINMENT_PASS"
            --marker "MICROS_VM_FAULT_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f766d6661756c740d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/vmfault"
            --exact-transcript-line "MICROS_VM_FAULT_DEMAND_PASS"
            --exact-transcript-line "MICROS_VM_FAULT_GRANT_PASS"
            --exact-transcript-line "MICROS_VM_FAULT_MPROTECT_PASS"
            --exact-transcript-line "MICROS_VM_FAULT_EXEC_PASS"
            --exact-transcript-line "MICROS_VM_FAULT_CONTAINMENT_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_VM_FAULT_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_VFS_POSIX_TEST)
    add_custom_target(
        test-qemu-vfs-posix
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_VFS_POSIX_PROBE_PASS"
            --marker "MICROS_VFS_POSIX_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f766673706f7369780d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/vfsposix"
            --exact-transcript-line "MICROS_VFS_POSIX_PROBE_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_VFS_POSIX_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_EXEC_TEST)
    add_custom_target(
        test-qemu-exec
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_EXEC_PROBE_PASS"
            --marker "MICROS_EXEC_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f65786563746573740d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/exectest"
            --exact-transcript-line "MICROS_EXEC_PROBE_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_EXEC_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_FORK_TEST)
    add_custom_target(
        test-qemu-fork
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_FORK_COW_PASS"
            --marker "MICROS_FORK_EXEC_PIPE_PASS"
            --marker "MICROS_FORK_NESTED_PASS"
            --marker "MICROS_FORK_FAULT_PASS"
            --marker "MICROS_FORK_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f666f726b746573740d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/forktest"
            --exact-transcript-line "MICROS_FORK_COW_PASS"
            --exact-transcript-line "MICROS_FORK_EXEC_PIPE_PASS"
            --exact-transcript-line "MICROS_FORK_NESTED_PASS"
            --exact-transcript-line "MICROS_FORK_FAULT_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_FORK_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_SIGNALS_TEST)
    add_custom_target(
        test-qemu-signals
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_SIGNALS_BASIC_PASS"
            --marker "MICROS_SIGNALS_IPC_EINTR_PASS"
            --marker "MICROS_SIGNALS_JOB_KILL_PASS"
            --marker "MICROS_SIGNALS_FORK_EXEC_FAULT_PASS"
            --marker "MICROS_SIGNALS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f7369676e616c730d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/signals"
            --exact-transcript-line "MICROS_SIGNALS_BASIC_PASS"
            --exact-transcript-line "MICROS_SIGNALS_IPC_EINTR_PASS"
            --exact-transcript-line "MICROS_SIGNALS_JOB_KILL_PASS"
            --exact-transcript-line "sigexec-ok"
            --exact-transcript-line "MICROS_SIGNALS_FORK_EXEC_FAULT_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_SIGNALS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_JOB_CONTROL_TEST)
    add_custom_target(
        test-qemu-job-control
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_JOB_PGID_SID_PASS"
            --marker "MICROS_JOB_TC_AND_PGID_WAIT_KILL_PASS"
            --marker "MICROS_JOB_TTIN_AND_ORPHAN_PASS"
            --marker "MICROS_JOB_UART_CTRL_C_Z_PASS"
            --marker "MICROS_JOB_CONTROL_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f6a6f62746573740d"
            --serial-input-step-trigger "MICROS_JOB_SEND_CTRL_Z"
            --serial-input-step-hex "1a"
            --serial-input-step-trigger "MICROS_JOB_SEND_CTRL_C"
            --serial-input-step-hex "03"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/jobtest"
            --exact-transcript-line "MICROS_JOB_PGID_SID_PASS"
            --exact-transcript-line "MICROS_JOB_TC_AND_PGID_WAIT_KILL_PASS"
            --exact-transcript-line "MICROS_JOB_TTIN_AND_ORPHAN_PASS"
            --exact-transcript-line "MICROS_JOB_CONSOLE_UNLOCKED"
            --exact-transcript-line "MICROS_JOB_SEND_CTRL_Z"
            --exact-transcript-line "^Z"
            --exact-transcript-line "MICROS_JOB_SEND_CTRL_C"
            --exact-transcript-line "^C"
            --exact-transcript-line "MICROS_JOB_UART_CTRL_C_Z_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_JOB_CONTROL_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_CREDENTIALS_TEST)
    add_custom_target(
        test-qemu-credentials
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_CRED_UID_GID_PASS"
            --marker "MICROS_CRED_FS_PERMS_PASS"
            --marker "MICROS_CRED_SUID_EXEC_KILL_PASS"
            --marker "MICROS_CREDENTIALS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f63726564746573740d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/credtest"
            --exact-transcript-line "MICROS_CRED_UID_GID_PASS"
            --exact-transcript-line "MICROS_CRED_FS_PERMS_PASS"
            --exact-transcript-line "MICROS_CRED_SUID_EXEC_KILL_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_CREDENTIALS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_TIMERS_TEST)
    add_custom_target(
        test-qemu-timers
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_TIMER_CLOCKS_PASS"
            --marker "MICROS_TIMER_SLEEP_EINTR_PASS"
            --marker "MICROS_TIMER_POSIX_ORDER_PASS"
            --marker "MICROS_TIMERS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f74696d6572746573740d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/timertest"
            --exact-transcript-line "MICROS_TIMER_CLOCKS_PASS"
            --exact-transcript-line "MICROS_TIMER_SLEEP_EINTR_PASS"
            --exact-transcript-line "MICROS_TIMER_POSIX_ORDER_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_TIMERS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_TERMIOS_TEST)
    string(HEX "/sbin/termiostest\r" _termios_probe_input)
    add_custom_target(
        test-qemu-termios
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_TERMIOS_CONSOLE_PASS"
            --marker "MICROS_TERMIOS_PTY_PASS"
            --marker "MICROS_TERMIOS_PTY_SESSION_PASS"
            --marker "MICROS_TERMIOS_JOB_FLOW_PASS"
            --marker "MICROS_TERMIOS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "${_termios_probe_input}"
            --serial-input-step-trigger "MICROS_TERMIOS_RAW_INPUT"
            --serial-input-step-hex "410d03"
            --serial-input-step-trigger "MICROS_TERMIOS_INTERBYTE_INPUT"
            --serial-input-step-hex "5a"
            --serial-input-step-trigger "MICROS_TERMIOS_CANONICAL_INPUT"
            --serial-input-step-hex "6f6b047965730404"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "04"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/termiostest]=]
            --exact-transcript-line "MICROS_TERMIOS_RAW_INPUT"
            --exact-transcript-line "MICROS_TERMIOS_INTERBYTE_INPUT"
            --exact-transcript-line "MICROS_TERMIOS_CANONICAL_INPUT"
            --exact-transcript-line "okyes"
            --exact-transcript-line "MICROS_TERMIOS_CONSOLE_PASS"
            --exact-transcript-line "MICROS_TERMIOS_PTY_PASS"
            --exact-transcript-line "MICROS_TERMIOS_PTY_SESSION_PASS"
            --exact-transcript-line "MICROS_TERMIOS_JOB_FLOW_PASS"
            --exact-transcript-line [=[micros$ ]=]
            --exact-transcript-line "MICROS_TERMIOS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 60
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_PTHREAD_TEST)
    add_custom_target(
        test-qemu-pthread
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_PTHREAD_PROBE_PASS"
            --marker "MICROS_PTHREAD_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f70746872656164746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/pthreadtest]=]
            --exact-transcript-line "MICROS_PTHREAD_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_PTHREAD_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 60
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_SOCKETS_TEST)
    add_custom_target(
        test-qemu-sockets
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_SOCKETS_PROBE_PASS"
            --marker "MICROS_SOCKETS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f736f636b746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/socktest]=]
            --exact-transcript-line "MICROS_SOCKETS_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_SOCKETS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 60
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_PTRACE_COREDUMP_TEST)
    add_custom_target(
        test-qemu-ptrace-coredump
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_PTRACE_COREDUMP_PROBE_PASS"
            --marker "MICROS_PTRACE_COREDUMP_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f707472616365746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/ptracetest]=]
            --exact-transcript-line "MICROS_PTRACE_COREDUMP_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_PTRACE_COREDUMP_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 90
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_SHUTDOWN_TEST)
    add_custom_target(
        test-qemu-shutdown
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_shutdown.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --timeout 120
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_SYSINFO_TEST)
    add_custom_target(
        test-qemu-sysinfo
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_SYSINFO_PROBE_PASS"
            --marker "MICROS_SYSINFO_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f737973696e666f746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/sysinfotest]=]
            --exact-transcript-line "MICROS_SYSINFO_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_SYSINFO_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 90
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_SMP_TEST)
    add_custom_target(
        test-qemu-smp
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --smp 4
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004"
            --marker "MICROS_SMP_PROBE_PASS"
            --marker "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f736d70746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/smptest]=]
            --exact-transcript-line "MICROS_SMP_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 90
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
    add_custom_target(
        test-qemu-smp-sifive-u
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --machine "sifive_u"
            --smp 5
            --memory "2G"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_FRAME_ALLOCATOR_READY managed=0x0000000000040000 free=0x0000000000040000"
            --marker "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004"
            --marker "MICROS_SMP_PROBE_PASS"
            --marker "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f736d70746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/smptest]=]
            --exact-transcript-line "MICROS_SMP_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 120
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
    add_custom_target(
        test-qemu-board-image
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --smp 4
            --memory "2G"
            --kernel "${CMAKE_BINARY_DIR}/board-image/micros.Image"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_FRAME_ALLOCATOR_READY managed=0x0000000000040000 free=0x0000000000040000"
            --marker "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004"
            --marker "MICROS_SMP_PROBE_PASS"
            --marker "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f736d70746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 120
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --machine "sifive_u"
            --smp 5
            --memory "2G"
            --kernel "${CMAKE_BINARY_DIR}/board-image/micros.Image"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_FRAME_ALLOCATOR_READY managed=0x0000000000040000 free=0x0000000000040000"
            --marker "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004"
            --marker "MICROS_SMP_PROBE_PASS"
            --marker "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f736d70746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 120
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_reloc_boot.py"
            --qemu "${MICROS_QEMU}"
            --clang "${CMAKE_C_COMPILER}"
            --ld-lld "${MICROS_LD_LLD}"
            --objcopy "${_MICROS_LLVM_OBJCOPY}"
            --image "${CMAKE_BINARY_DIR}/board-image/micros.Image"
            --memory "2G"
            --smp 4
            --dram-base "0x90000000"
            --dram-size "0x70000000"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_FRAME_ALLOCATOR_READY managed=0x0000000000040000 free=0x0000000000040000"
            --marker "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004"
            --marker "MICROS_SMP_PROBE_PASS"
            --marker "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f736d70746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --timeout 120
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_reloc_boot.py"
            --qemu "${MICROS_QEMU}"
            --clang "${CMAKE_C_COMPILER}"
            --ld-lld "${MICROS_LD_LLD}"
            --objcopy "${_MICROS_LLVM_OBJCOPY}"
            --image "${CMAKE_BINARY_DIR}/board-image/micros.Image"
            --memory "4G"
            --smp 4
            --dram-base "0x100000000"
            --dram-size "0x80000000"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_FRAME_ALLOCATOR_READY managed=0x0000000000040000 free=0x0000000000040000"
            --marker "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004"
            --marker "MICROS_SMP_PROBE_PASS"
            --marker "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f736d70746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --timeout 120
        DEPENDS package-board-image
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_VIRTIO_PERIPH_TEST)
    add_custom_target(
        test-qemu-virtio-periph
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_virtio_periph.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_STORAGE_TEST)
    add_custom_target(
        test-qemu-storage
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_storage.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_NET_TEST)
    add_custom_target(
        test-qemu-net
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --virtio-net peer
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_NET_PROBE_PASS"
            --marker "MICROS_NET_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f6e6574746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/nettest]=]
            --exact-transcript-line "MICROS_NET_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_NET_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 90
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_POSIX_LIBC_TEST)
    add_custom_target(
        test-qemu-posix-libc
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_LIBC_CORE_PASS"
            --marker "MICROS_POSIX_LIBC_FS_PASS"
            --marker "MICROS_POSIX_LIBC_PROC_PASS"
            --marker "MICROS_POSIX_LIBC_SYSDB_PASS"
            --marker "MICROS_POSIX_LIBC_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f706f736978746573740d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "2f7362696e2f7379736462746573740d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ /sbin/posixtest"
            --exact-transcript-line "MICROS_POSIX_LIBC_CORE_PASS"
            --exact-transcript-line "MICROS_POSIX_LIBC_FS_PASS"
            --exact-transcript-line "MICROS_POSIX_LIBC_PROC_PASS"
            --exact-transcript-line "micros$$ /sbin/sysdbtest"
            --exact-transcript-line "MICROS_POSIX_LIBC_SYSDB_PASS"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line "MICROS_POSIX_LIBC_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
elseif(MICROS_BUILD_POSIX_SHELL_TEST)
    add_custom_target(
        test-qemu-posix-shell
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "Q_PASS"
            --marker "pipe_ok"
            --marker "G:/etc/motd"
            --marker "SC:2:a:b:envok"
            --marker "F:p2"
            --marker "R:beta:alpha"
            --marker "NEG:exval"
            --marker "US:1"
            --marker "TRAP_USR1"
            --marker "MAIN_Z:main"
            --marker "SUB_EXIT"
            --marker "S:a:b:bt_ok:1:26:14:7:9:24"
            --marker "PM:usr/local/bin/sh:sh:/usr/local/bin::def"
            --marker "RO:1:fix"
            --marker [=[H1:7:8:ok:$V]=]
            --marker "H2:7"
            --marker [=[H3:$V]=]
            --marker "CASE:yes"
            --marker "FACT:120"
            --marker "RET:42"
            --marker "WR:hi"
            --marker "CV:/bin/cat"
            --marker "GO:a:;b:val;:4"
            --marker "MICROS_POSIX_SHELL_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "6e3d313b6e3d323b6e3d333b6e3d343b6e3d353b6e3d363b6e3d373b6e3d383b6e3d393b6e3d31303b6e3d31313b6e3d31323b6e3d31333b6e3d31343b6e3d31353b6e3d31363b583d2768656c6c6f20776f726c64273b413d3120423d24413b6563686f202224582220247b553a2d6465667d20247b23587d20244220246e20262620212066616c7365202626205b2021203d2021205d202626206563686f20515f504153530d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "6563686f20706970655f6f6b207c20636174207c20636174203e202f6574632f73685f6f7574202626206563686f206c696e6532203e3e202f6574632f73685f6f7574202626205b202d66202f6574632f73685f6f7574205d20262620636174203c202f6574632f73685f6f75740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "666f72206620696e202f6574632f2a3b20646f206966205b202d662022246622205d3b207468656e206563686f2022473a2466223b2066693b20646f6e653b2028583d7375623b206563686f2022533a24583a242422293b206563686f2022503a24583a2424220d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "6563686f20276563686f2053433a24233a24313a24323a24455827203e202f6574632f742e73682026262045583d656e766f6b202f62696e2f7368202f6574632f742e736820612062202626202f62696e2f7368202d632027666f7220783b20646f2073686966743b206563686f20463a24783b20646f6e6527207368207031207032202626206563686f2022616c706861206265746122207c207768696c652072656164206120623b20646f206563686f2022523a24623a2461223b20646f6e650d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "6578706f72742045313b2045313d657876616c3b202f62696e2f7368202d632027736574202d653b20212066616c73653b206563686f204e45473a2445313b202866616c7365293b206563686f20424144273b206563686f2053543a243f3b202f62696e2f7368202d632027736574202d753b206563686f20244e4f50453b206563686f204241442720323e2f6574632f755f6572723b206563686f2055533a243f3b20756e7365742045313b206576616c2027756d61736b20303032323b20756d61736b270d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "7472617020276563686f20545241505f555352312720555352313b206b696c6c202d555352312024243b205a3d6d61696e3b206563686f2042475f4f4b202620776169742024213b206563686f204d41494e5f5a3a245a3b20287472617020276563686f205355425f45584954272045584954293b202e202f6574632f742e73683b206364202f65746320262620707764202626202f7362696e2f726d746d70202f6574632f73685f6f7574202f6574632f742e7368202f6574632f755f6572720d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "413d24286563686f2022613a24286563686f20622922293b20423d606563686f2062745f6f6b603b20433d24282066616c736520293b2043533d243f3b206b3d333b206563686f2022533a24413a24423a2443533a242828202831302b35292a322d342029293a2428286b2b3d342c6b2a3229293a246b3a242828303f312f303a3929293a242828307831302b3031302929220d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "503d2f7573722f6c6f63616c2f62696e2f73683b206563686f2022504d3a247b50232a2f7d3a247b5023232a2f7d3a247b50252f2a7d3a247b5025252f2a7d3a247b443a3d6465667d223b20726561646f6e6c7920524f3d6669783b2028524f3d6261642920323e2f6574632f68645f6572723b206563686f2022524f3a243f3a24524f220d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "7b206563686f2027563d37273b206563686f2027636174203c3c454f46273b206563686f202748313a24563a242828562b3129293a24286563686f206f6b293a5c2456273b206563686f2027454f46273b206563686f2027636174203c3c2d454e44273b206563686f20270948323a2456273b206563686f202709454e44273b206563686f2027636174203c3c224c495422273b206563686f202748333a2456273b206563686f20274c4954273b207d203e202f6574632f68642e7368202626202f62696e2f7368202f6574632f68642e73680d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "42563d6e6f3b207b2042563d7965733b207d3b206361736520666f6f2e6320696e202862617229206563686f20583b3b202a2e6329206563686f2022434153453a244256223b3b20657361633b20666163742829207b206966205b2022243122202d6c652031205d3b207468656e206563686f20313b2072657475726e20303b2066693b20703d2428666163742024282824312d312929293b206563686f2024282824312a7029293b207d3b206563686f2022464143543a242866616374203529220d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "4f5054494e443d313b20523d3b207768696c65206765746f707473202261623a22206f202d61202d622076616c20726573743b20646f20523d222452246f3a244f50544152473b223b20646f6e653b20616c6961732068693d276563686f204849273b206869206f6b3b20747970652068692074696d6573206361743b20756e616c6961732068693b2068617368202d723b2068617368206361743b2074696d6573203e2f6574632f68645f657272202626205b202d73202f6574632f68645f657272205d202626206563686f2022474f3a24523a244f5054494e44220d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "66322829207b20666f72206920696e203120323b20646f2072657475726e2034323b20646f6e653b206563686f204241443b207d3b2066323b206563686f20225245543a243f223b206563686f2829207b20636f6d6d616e64206563686f202257523a2431223b207d3b206563686f2068693b20636f6d6d616e64202d76206563686f3b20756e736574202d66206563686f20666163742066323b206563686f202243563a2428636f6d6d616e64202d762063617429223b202f7362696e2f726d746d70202f6574632f68642e7368202f6574632f68645f6572720d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros posix shell 0.1.0"
            --exact-transcript-line [=[micros$ n=1;n=2;n=3;n=4;n=5;n=6;n=7;n=8;n=9;n=10;n=11;n=12;n=13;n=14;n=15;n=16;X='hello world';A=1 B=$A;echo "$X" ${U:-def} ${#X} $B $n && ! false && [ ! = ! ] && echo Q_PASS]=]
            --exact-transcript-line "hello world def 11 1 16"
            --exact-transcript-line "Q_PASS"
            --exact-transcript-line [=[micros$ echo pipe_ok | cat | cat > /etc/sh_out && echo line2 >> /etc/sh_out && [ -f /etc/sh_out ] && cat < /etc/sh_out]=]
            --exact-transcript-line "pipe_ok"
            --exact-transcript-line "line2"
            --exact-transcript-line [=[micros$ for f in /etc/*; do if [ -f "$f" ]; then echo "G:$f"; fi; done; (X=sub; echo "S:$X:$$"); echo "P:$X:$$"]=]
            --exact-transcript-line "G:/etc/motd"
            --exact-transcript-line "G:/etc/sh_out"
            --exact-transcript-line "S:sub:2"
            --exact-transcript-line "P:hello world:2"
            --exact-transcript-line [=[micros$ echo 'echo SC:$#:$1:$2:$EX' > /etc/t.sh && EX=envok /bin/sh /etc/t.sh a b && /bin/sh -c 'for x; do shift; echo F:$x; done' sh p1 p2 && echo "alpha beta" | while read a b; do echo "R:$b:$a"; done]=]
            --exact-transcript-line "SC:2:a:b:envok"
            --exact-transcript-line "F:p1"
            --exact-transcript-line "F:p2"
            --exact-transcript-line "R:beta:alpha"
            --exact-transcript-line [=[micros$ export E1; E1=exval; /bin/sh -c 'set -e; ! false; echo NEG:$E1; (false); echo BAD'; echo ST:$?; /bin/sh -c 'set -u; echo $NOPE; echo BAD' 2>/etc/u_err; echo US:$?; unset E1; eval 'umask 0022; umask']=]
            --exact-transcript-line "NEG:exval"
            --exact-transcript-line "ST:1"
            --exact-transcript-line "US:1"
            --exact-transcript-line "0022"
            --exact-transcript-line [=[micros$ trap 'echo TRAP_USR1' USR1; kill -USR1 $$; Z=main; echo BG_OK & wait $!; echo MAIN_Z:$Z; (trap 'echo SUB_EXIT' EXIT); . /etc/t.sh; cd /etc && pwd && /sbin/rmtmp /etc/sh_out /etc/t.sh /etc/u_err]=]
            --exact-transcript-line "TRAP_USR1"
            --exact-transcript-line "BG_OK"
            --exact-transcript-line "MAIN_Z:main"
            --exact-transcript-line "SUB_EXIT"
            --exact-transcript-line "SC:0:::"
            --exact-transcript-line "/etc"
            --exact-transcript-line [=[micros$ A=$(echo "a:$(echo b)"); B=`echo bt_ok`; C=$( false ); CS=$?; k=3; echo "S:$A:$B:$CS:$(( (10+5)*2-4 )):$((k+=4,k*2)):$k:$((0?1/0:9)):$((0x10+010))"]=]
            --exact-transcript-line "S:a:b:bt_ok:1:26:14:7:9:24"
            --exact-transcript-line [=[micros$ P=/usr/local/bin/sh; echo "PM:${P#*/}:${P##*/}:${P%/*}:${P%%/*}:${D:=def}"; readonly RO=fix; (RO=bad) 2>/etc/hd_err; echo "RO:$?:$RO"]=]
            --exact-transcript-line "PM:usr/local/bin/sh:sh:/usr/local/bin::def"
            --exact-transcript-line "RO:1:fix"
            --exact-transcript-line [=[micros$ { echo 'V=7'; echo 'cat <<EOF'; echo 'H1:$V:$((V+1)):$(echo ok):\$V'; echo 'EOF'; echo 'cat <<-END'; echo '	H2:$V'; echo '	END'; echo 'cat <<"LIT"'; echo 'H3:$V'; echo 'LIT'; } > /etc/hd.sh && /bin/sh /etc/hd.sh]=]
            --exact-transcript-line [=[H1:7:8:ok:$V]=]
            --exact-transcript-line "H2:7"
            --exact-transcript-line [=[H3:$V]=]
            --exact-transcript-line [=[micros$ BV=no; { BV=yes; }; case foo.c in (bar) echo X;; *.c) echo "CASE:$BV";; esac; fact() { if [ "$1" -le 1 ]; then echo 1; return 0; fi; p=$(fact $(($1-1))); echo $(($1*p)); }; echo "FACT:$(fact 5)"]=]
            --exact-transcript-line "CASE:yes"
            --exact-transcript-line "FACT:120"
            --exact-transcript-line [=[micros$ OPTIND=1; R=; while getopts "ab:" o -a -b val rest; do R="$R$o:$OPTARG;"; done; alias hi='echo HI'; hi ok; type hi times cat; unalias hi; hash -r; hash cat; times >/etc/hd_err && [ -s /etc/hd_err ] && echo "GO:$R:$OPTIND"]=]
            --exact-transcript-line "HI ok"
            --exact-transcript-line "hi is an alias for echo HI"
            --exact-transcript-line "times is a special shell builtin"
            --exact-transcript-line "cat is /bin/cat"
            --exact-transcript-line "GO:a:;b:val;:4"
            --exact-transcript-line [=[micros$ f2() { for i in 1 2; do return 42; done; echo BAD; }; f2; echo "RET:$?"; echo() { command echo "WR:$1"; }; echo hi; command -v echo; unset -f echo fact f2; echo "CV:$(command -v cat)"; /sbin/rmtmp /etc/hd.sh /etc/hd_err]=]
            --exact-transcript-line "RET:42"
            --exact-transcript-line "WR:hi"
            --exact-transcript-line "echo"
            --exact-transcript-line "CV:/bin/cat"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_POSIX_SHELL_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_POSIX_UTILS_TEST)
    add_custom_target(
        test-qemu-posix-utils
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "-rw-r-xr-- 1 0 0 3 /etc/w/a/f1"
            --marker "FS_PASS"
            --marker "2 10:Beta"
            --marker "ALPHA"
            --marker "4 4 /etc/w/data"
            --marker "4:5:gamma"
            --marker "TX_PASS"
            --marker "4 /etc/w/data"
            --marker "DISPATCH_OK_DONE"
            --marker "K=99"
            --marker "SYS_PASS"
            --marker "MICROS_POSIX_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "503d2f62696e2f707574696c733b202450206d6b646972202d70202f6574632f772f612f6220262620245020746f756368202f6574632f772f612f66312026262024502063686d6f642030373530202f6574632f772f612f66312026262024502063686d6f6420752d782c6f2b72202f6574632f772f612f6631202626206563686f206869203e202f6574632f772f612f6631202626202450206c73202d6c202f6574632f772f612f66310d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2450206370202d72202f6574632f772f61202f6574632f772f6320262620245020636d70202d73202f6574632f772f612f6631202f6574632f772f632f6631202626202450206d76202f6574632f772f632f6631202f6574632f772f632f6632202626202450206c73202f6574632f772f6320262620245020726d646972202f6574632f772f612f62202626206563686f2046535f504153530d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "6563686f2031303a42657461203e202f6574632f772f64617461202626206563686f20323a616c706861203e3e202f6574632f772f64617461202626206563686f2031303a42657461203e3e202f6574632f772f64617461202626206563686f20353a67616d6d61203e3e202f6574632f772f6461746120262620245020636174202f6574632f772f64617461207c20245020746565202f6574632f772f647570207c2024502067726570202d692061207c20245020736f7274202d726e207c20245020756e6971202d630d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "245020637574202d643a202d6632202f6574632f772f64617461207c20245020747220612d7a20412d5a207c2024502068656164202d6e2033207c202450207461696c202d6e2032202626202450207763202d6c202d77202f6574632f772f646174612026262024502067726570202d6e20275e353a27202f6574632f772f64757020262620245020636d70202d73202f6574632f772f64617461202f6574632f772f647570202626206563686f2054585f504153530d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "245020726d202d7266202f6574632f772f61202f6574632f772f63202f6574632f772f647570202626202450206c6e202d73202f62696e2f707574696c73202f6574632f772f7763202626202f6574632f772f7763202d6c202f6574632f772f6461746120262620245020726d202f6574632f772f7763202626202450207472756520262620212024502066616c736520262620245020707764202626202450206563686f202d6e2044495350415443485f4f4b202626206563686f205f444f4e450d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "245020626173656e616d65202f6574632f772f646174612e747874202e747874202626202450206469726e616d65202f6574632f772f646174612e747874202626202450206964202d7520262620245020656e76202d69204b3d393920245020656e7620262620245020736c65657020302e303220262620245020726d202d7266202f6574632f772026262021205b202d65202f6574632f77205d202626206563686f205359535f504153530d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros posix shell 0.1.0"
            --exact-transcript-line [=[micros$ P=/bin/putils; $P mkdir -p /etc/w/a/b && $P touch /etc/w/a/f1 && $P chmod 0750 /etc/w/a/f1 && $P chmod u-x,o+r /etc/w/a/f1 && echo hi > /etc/w/a/f1 && $P ls -l /etc/w/a/f1]=]
            --exact-transcript-line "-rw-r-xr-- 1 0 0 3 /etc/w/a/f1"
            --exact-transcript-line [=[micros$ $P cp -r /etc/w/a /etc/w/c && $P cmp -s /etc/w/a/f1 /etc/w/c/f1 && $P mv /etc/w/c/f1 /etc/w/c/f2 && $P ls /etc/w/c && $P rmdir /etc/w/a/b && echo FS_PASS]=]
            --exact-transcript-line "b"
            --exact-transcript-line "f2"
            --exact-transcript-line "FS_PASS"
            --exact-transcript-line [=[micros$ echo 10:Beta > /etc/w/data && echo 2:alpha >> /etc/w/data && echo 10:Beta >> /etc/w/data && echo 5:gamma >> /etc/w/data && $P cat /etc/w/data | $P tee /etc/w/dup | $P grep -i a | $P sort -rn | $P uniq -c]=]
            --exact-transcript-line "2 10:Beta"
            --exact-transcript-line "1 5:gamma"
            --exact-transcript-line "1 2:alpha"
            --exact-transcript-line [=[micros$ $P cut -d: -f2 /etc/w/data | $P tr a-z A-Z | $P head -n 3 | $P tail -n 2 && $P wc -l -w /etc/w/data && $P grep -n '^5:' /etc/w/dup && $P cmp -s /etc/w/data /etc/w/dup && echo TX_PASS]=]
            --exact-transcript-line "ALPHA"
            --exact-transcript-line "BETA"
            --exact-transcript-line "4 4 /etc/w/data"
            --exact-transcript-line "4:5:gamma"
            --exact-transcript-line "TX_PASS"
            --exact-transcript-line [=[micros$ $P rm -rf /etc/w/a /etc/w/c /etc/w/dup && $P ln -s /bin/putils /etc/w/wc && /etc/w/wc -l /etc/w/data && $P rm /etc/w/wc && $P true && ! $P false && $P pwd && $P echo -n DISPATCH_OK && echo _DONE]=]
            --exact-transcript-line "4 /etc/w/data"
            --exact-transcript-line "/"
            --exact-transcript-line "DISPATCH_OK_DONE"
            --exact-transcript-line [=[micros$ $P basename /etc/w/data.txt .txt && $P dirname /etc/w/data.txt && $P id -u && $P env -i K=99 $P env && $P sleep 0.02 && $P rm -rf /etc/w && ! [ -e /etc/w ] && echo SYS_PASS]=]
            --exact-transcript-line "data"
            --exact-transcript-line "/etc/w"
            --exact-transcript-line "0"
            --exact-transcript-line "K=99"
            --exact-transcript-line "SYS_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_POSIX_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_POSIX_EXT_UTILS_TEST)
    add_custom_target(
        test-qemu-posix-ext-utils
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_EXT_UTILS_PROBE_PASS"
            --marker "MICROS_POSIX_EXT_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f787574696c73746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/xutilstest]=]
            --exact-transcript-line "MICROS_POSIX_EXT_UTILS_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_POSIX_EXT_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_POSIX_LANG_UTILS_TEST)
    add_custom_target(
        test-qemu-posix-lang-utils
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_LANG_UTILS_PROBE_PASS"
            --marker "MICROS_POSIX_LANG_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f6c7574696c73746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/lutilstest]=]
            --exact-transcript-line "MICROS_POSIX_LANG_UTILS_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_POSIX_LANG_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_POSIX_BASE_UTILS_TEST)
    add_custom_target(
        test-qemu-posix-base-utils
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_BASE_UTILS_PROBE_PASS"
            --marker "MICROS_POSIX_BASE_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f627574696c73746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/butilstest]=]
            --exact-transcript-line "2+0 records in"
            --exact-transcript-line "2+0 records out"
            --exact-transcript-line "MICROS_POSIX_BASE_UTILS_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_POSIX_BASE_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_POSIX_DEV_UTILS_TEST)
    add_custom_target(
        test-qemu-posix-dev-utils
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MF1_OK"
            --marker "INF_a"
            --marker "LINK_app_a.out"
            --marker "MF2_OK"
            --marker "MAKE_Q_OK"
            --marker "built_sh_ok_cli_a.in"
            --marker "KEEP_OK"
            --marker "KEEP_RC=1"
            --marker "first baz"
            --marker "second baz"
            --marker "Hello World"
            --marker "Second!"
            --marker "VI_TTY_OK"
            --marker "MICROS_POSIX_DEV_UTILS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "443d2f62696e2f647574696c733b206d2829207b206563686f20222e53554646495845533a223b206563686f20222e53554646495845533a202e696e202e6f7574223b206563686f20222e50484f4e593a20617070223b206563686f202253485620213d206563686f2073685f6f6b223b206563686f20224f5652203d2066696c65223b207d3b206563686f20616c706861203e202f6574632f612e696e202626206563686f204d46315f4f4b0d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "7b206d3b206563686f20222e696e2e6f75743a223b206563686f202209406563686f20494e465f5c242a223b206563686f202209406563686f206275696c745f5c2428534856295f5c24284f5652295f5c243c203e205c2440223b206563686f20226170703a20612e6f7574223b206563686f202209406563686f204c494e4b5f5c24284046295f5c243f223b207d207c202444206d616b65202d43202f657463202d66202d204f56523d636c6920617070202626206563686f204d46325f4f4b0d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "7b206d3b206563686f20222e696e2e6f75743a223b206563686f2022094066616c7365223b207d207c202444206d616b65202d43202f657463202d66202d202d7120612e6f7574202626206563686f204d414b455f515f4f4b202626202444206578202d73202d632022257022202d632071202f6574632f612e6f7574202626202f7362696e2f726d746d70202f6574632f612e696e202f6574632f612e6f75740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "7b206563686f2022616c6c3a2062616420676f6f64223b206563686f20226261643a223b206563686f2022094066616c7365223b206563686f2022676f6f643a223b206563686f202209406563686f204b4545505f4f4b223b207d203e202f6574632f646d66202626202444206d616b65202d43202f657463202d6620646d66202d6b20616c6c3b206563686f204b4545505f52433d243f3b202f7362696e2f726d746d70202f6574632f646d660d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "7b206563686f20613b206563686f2022666972737420666f6f223b206563686f202264726f70206d65223b206563686f20227365636f6e6420666f6f223b206563686f202e3b206563686f2022672f64726f702f64223b206563686f202225732f666f6f2f6261722f67223b206563686f2077713b207d207c202444206578202d73202f6574632f652e747874202626202444207669202d63202225732f6261722f62617a2f6722202d63207771202f6574632f652e747874202626202444206578202d73202d632022257022202d632071202f6574632f652e747874202626202f7362696e2f726d746d70202f6574632f652e7478740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2444207669202f6574632f762e7478740d"
            --serial-input-step-trigger [=[[New File]]=]
            --serial-input-step-hex "6948656c6c6f20776f726c640d5365636f6e641b676730777e6a2461211b3a77710d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2444206578202d73202d632022257022202d632071202f6574632f762e747874202626202f7362696e2f726d746d70202f6574632f762e747874202626206563686f2056495f5454595f4f4b0d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_POSIX_CONFORMANCE_TEST)
    add_custom_target(
        test-qemu-posix-conformance
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_CONFORMANCE_WORKLOAD_PASS"
            --marker "MICROS_POSIX_CONFORMANCE_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f636f6e66746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/conftest]=]
            --exact-transcript-line "MICROS_POSIX_CONFORMANCE_WORKLOAD_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_POSIX_CONFORMANCE_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_DLFCN_TEST)
    add_custom_target(
        test-qemu-dlfcn
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_DLFCN_PROBE_PASS"
            --marker "MICROS_DLFCN_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f646c746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/dltest]=]
            --exact-transcript-line "MICROS_POSIX_DLFCN_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_DLFCN_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_MATH_TEST)
    add_custom_target(
        test-qemu-math
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_MATH_FENV_PROBE_PASS"
            --marker "MICROS_MATH_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f6d617468746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/mathtest]=]
            --exact-transcript-line "MICROS_POSIX_MATH_FENV_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_MATH_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_RT_SIGNALS_TEST)
    add_custom_target(
        test-qemu-rt-signals
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_RT_SIGNALS_PROBE_PASS"
            --marker "MICROS_RT_SIGNALS_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f7274746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros posix shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/rttest]=]
            --exact-transcript-line "MICROS_POSIX_RT_SIGNALS_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_RT_SIGNALS_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_AIO_TEST)
    add_custom_target(
        test-qemu-aio
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_POSIX_AIO_PROBE_PASS"
            --marker "MICROS_AIO_TEST_PASS init=production shell=foreground resources=baseline"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "2f7362696e2f61696f746573740d"
            --serial-input-step-trigger [=[micros$ ]=]
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line [=[micros$ /sbin/aiotest]=]
            --exact-transcript-line "MICROS_POSIX_AIO_PROBE_PASS"
            --exact-transcript-line [=[micros$ exit]=]
            --exact-transcript-line "MICROS_AIO_TEST_PASS init=production shell=foreground resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM
    )
elseif(MICROS_BUILD_SHELL_TEST)
    add_custom_target(
        test-qemu-shell
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_TRAP_READY"
            --marker
            "MICROS_SHELL_TEST_PASS init=production shell=foreground commands=echo,cat,ls,ps resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex
            "6563686f2068656c6c6f206d6963726f730d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex
            "636174202f6574632f6d6f74640d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "6c73202f62696e0d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "70730d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ echo hello micros"
            --exact-transcript-line "hello micros"
            --exact-transcript-line "micros$$ cat /etc/motd"
            --exact-transcript-line "micros ramfs"
            --exact-transcript-line "micros$$ ls /bin"
            --exact-transcript-line "cat"
            --exact-transcript-line "echo"
            --exact-transcript-line "ls"
            --exact-transcript-line "ps"
            --exact-transcript-line "sh"
            --exact-transcript-line "micros$$ ps"
            --exact-transcript-line "PID PPID STATE COMMAND"
            --exact-transcript-line "1 0 RUN init"
            --exact-transcript-line "2 1 RUN sh"
            --exact-transcript-line "6 2 RUN ps"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line
            "MICROS_SHELL_TEST_PASS init=production shell=foreground commands=echo,cat,ls,ps resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
    add_custom_target(
        test-qemu-shell-sifive-u
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu "${MICROS_QEMU}"
            --machine "sifive_u"
            --smp 2
            --kernel "$<TARGET_FILE:micros>"
            --marker "MICROS_BOOT ${PROJECT_VERSION}"
            --marker "MICROS_FDT_READY"
            --marker "MICROS_TRAP_READY"
            --marker
            "MICROS_SHELL_TEST_PASS init=production shell=foreground commands=echo,cat,ls,ps resources=baseline"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex
            "6563686f2068656c6c6f206d6963726f730d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex
            "636174202f6574632f6d6f74640d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "6c73202f62696e0d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "70730d"
            --serial-input-step-trigger "micros$$ "
            --serial-input-step-hex "657869740d"
            --exact-transcript-line "MICROS_INIT_TEST_READY pid=1"
            --exact-transcript-line "micros shell 0.1.0"
            --exact-transcript-line "micros$$ echo hello micros"
            --exact-transcript-line "hello micros"
            --exact-transcript-line "micros$$ cat /etc/motd"
            --exact-transcript-line "micros ramfs"
            --exact-transcript-line "micros$$ ls /bin"
            --exact-transcript-line "cat"
            --exact-transcript-line "echo"
            --exact-transcript-line "ls"
            --exact-transcript-line "ps"
            --exact-transcript-line "sh"
            --exact-transcript-line "micros$$ ps"
            --exact-transcript-line "PID PPID STATE COMMAND"
            --exact-transcript-line "1 0 RUN init"
            --exact-transcript-line "2 1 RUN sh"
            --exact-transcript-line "6 2 RUN ps"
            --exact-transcript-line "micros$$ exit"
            --exact-transcript-line
            "MICROS_SHELL_TEST_PASS init=production shell=foreground commands=echo,cat,ls,ps resources=baseline"
            --report-transcript
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout 180
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_VM_READY_EARLY_TEST)
    add_custom_target(
        test-qemu-vm-ready-early
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=bootstrap-failure"
            --pattern
            "MICROS_BOOTSTRAP_FAILURE reason=ready-role-gate service=0x0000000000000002 endpoint=0x0000000000001001 phase=failed state=starting detail=0x0000000000000000"
            --forbid-marker
            "MICROS_VM_HANDOFF_TEST_PASS snapshot=validated ownership=handed-off vm=wired readiness=acknowledged authority=vm"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            30
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_VM_SELF_FAULT_TEST)
    add_custom_target(
        test-qemu-vm-self-fault
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --nm
            "${CMAKE_NM}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=bootstrap-failure"
            --ordered-pattern
            "MICROS_VM_SELF_FAULT service=0x0000000000000002 process-slot=0x0000000000000001 process-generation=0x0000000000000001 endpoint=0x0000000000001001 scause=0x000000000000000f stval=0x0000000070000000 sepc=0x[0-9a-f]{16} ownership=handed-off"
            --ordered-pattern
            "MICROS_BOOTSTRAP_FAILURE reason=service-fault service=0x0000000000000002 endpoint=0x0000000000001001 phase=failed state=starting detail=0x0000000000000000"
            --ordered-pattern
            "MICROS_PANIC reason=bootstrap-failure"
            --forbid-marker
            "MICROS_VM_HANDOFF_TEST_PASS snapshot=validated ownership=handed-off vm=wired readiness=acknowledged authority=vm"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-trap-context
            --trap-context-origin
            U
            --trap-context-scause
            0xf
            --trap-context-stval
            0x70000000
            --require-vm-self-fault
            --vm-self-fault-elf
            "$<TARGET_FILE:micros_vm_server>"
            --vm-self-fault-symbol
            micros_vm_self_fault_instruction
            --vm-self-fault-scause
            0xf
            --vm-self-fault-stval
            0x70000000
            --vm-self-fault-ownership
            handed-off
            --timeout
            30
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST)
    add_custom_target(
        test-qemu-vm-self-fault-sealed
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --nm
            "${CMAKE_NM}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=vm-self-fault"
            --ordered-pattern
            "MICROS_VM_SELF_FAULT service=0x0000000000000002 process-slot=0x0000000000000001 process-generation=0x0000000000000001 endpoint=0x0000000000001001 scause=0x000000000000000f stval=0x0000000070000000 sepc=0x[0-9a-f]{16} ownership=handed-off"
            --ordered-pattern
            "MICROS_PANIC reason=vm-self-fault"
            --forbid-pattern
            "MICROS_BOOTSTRAP_FAILURE .+"
            --forbid-marker
            "MICROS_VM_HANDOFF_TEST_PASS snapshot=validated ownership=handed-off vm=wired readiness=acknowledged authority=vm"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-trap-context
            --trap-context-origin
            U
            --trap-context-scause
            0xf
            --trap-context-stval
            0x70000000
            --require-vm-self-fault
            --vm-self-fault-elf
            "$<TARGET_FILE:micros_vm_server>"
            --vm-self-fault-symbol
            micros_vm_self_fault_instruction
            --vm-self-fault-scause
            0xf
            --vm-self-fault-stval
            0x70000000
            --vm-self-fault-ownership
            handed-off
            --timeout
            30
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST)
    add_custom_target(
        test-qemu-bootstrap-ready-timeout
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=bootstrap-failure"
            --pattern
            "MICROS_BOOTSTRAP_FAILURE reason=ready-timeout service=0x0000000000000002 endpoint=0x0000000000001001 phase=failed state=starting detail=0x[0-9a-f]{16}"
            --forbid-marker
            "MICROS_BOOTSTRAP_TEST_PASS manifest=immutable order=topological profiles=exact endpoints=staged readiness=acknowledged authority=revoked"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            20
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_BOOTSTRAP_MANIFEST_PANIC_TEST)
    add_custom_target(
        test-qemu-bootstrap-manifest-panic
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=bootstrap-failure"
            --marker
            "MICROS_BOOTSTRAP_FAILURE reason=manifest-cycle service=0x0000000000000002 endpoint=0x00000000fffffffe phase=failed state=none detail=0x0000000000000006"
            --forbid-marker
            "MICROS_BOOTSTRAP_TEST_PASS manifest=immutable order=topological profiles=exact endpoints=staged readiness=acknowledged authority=revoked"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            20
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_GRANT_SYSCALL_TEST)
    add_custom_target(
        test-qemu-grant-syscall
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_GRANT_SYSCALL_TEST_PASS namespace=unified phase=bootstrap lifecycle=checked directions=checked errors=stable registers=preserved cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            15
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_USER_RUNTIME_TEST)
    add_custom_target(
        test-qemu-user-runtime
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_USER_RUNTIME_TEST_PASS elf=freestanding startup=validated syscalls=1-10 registers=preserved stack=external data=initialized bss=zero rodata=protected return=trapped cleanup=complete"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            12
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_NESTED_TRAP_TEST)
    add_custom_target(
        test-qemu-nested-trap
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_NESTED_TRAP_TEST_PASS hart=routed emergency-stack=selected"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-nested-trap-test-report
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_FRAME_OWNERSHIP_TEST)
    add_custom_target(
        test-qemu-frame-ownership
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_FRAME_OWNERSHIP_TEST_PASS stale=rejected release=blocked handoff=atomic invariants=preserved"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-frame-ownership-test-report
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_USER_ADDRESS_SPACE_TEST)
    add_custom_target(
        test-qemu-user-address-space
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --report-transcript
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_USER_ADDRESS_SPACE_TEST_PASS roots=isolated reuse=zeroed active=guarded ownership=validated sum=cleared"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-user-address-space-test-report
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST)
    add_custom_target(
        test-qemu-address-space-handoff
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --report-transcript
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_ADDRESS_SPACE_HANDOFF_TEST_PASS phase=handed-off wired=validated ipc=resident grants=atomic mutation=revoked"
            --marker
            "MICROS_GRANT_SYSCALL_HANDOFF_PASS phase=handed-off operations=create,revoke,copy-from,copy-to errors=stable registers=preserved"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            20
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_USER_EXECUTION_TEST)
    add_custom_target(
        test-qemu-user-execution
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_USER_EXECUTION_TEST_PASS mode=entered faults=isolated context=preserved stack=owned return=resumed"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-user-execution-test-report
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_SCHEDULER_TEST)
    add_custom_target(
        test-qemu-scheduler
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --report-transcript
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_IPC_RETURN completions=shared paths=start,user,captured,idle buffers=bounded"
            --marker
            "MICROS_SCHEDULER_TEST_PASS queues=minix-priority current=reachable accounting=separate switches=alternating idle=resumed registers=preserved"
            --marker
            "MICROS_TTY_TRAP_TEST_PASS user=cause9-scheduled supervisor=cause9-direct idle=cause9-selected"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-scheduler-test-report
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(
    MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST
    OR MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST
)
    if(MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST)
        set(MICROS_SCHEDULER_INVALID_STATE outgoing)
    else()
        set(MICROS_SCHEDULER_INVALID_STATE next)
    endif()
    add_custom_target(
        test-qemu-scheduler-invalid-context
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=invalid-bootstrap-user-context"
            --marker
            "MICROS_SCHEDULER_INVALID_CONTEXT state=${MICROS_SCHEDULER_INVALID_STATE} ownership=preserved accounting=kernel"
            --pattern
            "MICROS_TRAP_CONTEXT origin=U sstatus=0x[0-9a-f]{16} scause=0x8000000000000005 stval=0x[0-9a-f]{16} sepc=0x[0-9a-f]{16} ra=0x[0-9a-f]{16} sp=0x[0-9a-f]{16}"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-trap-context
            --require-scheduler-invalid-context
            "${MICROS_SCHEDULER_INVALID_STATE}"
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

add_custom_target(
    test-qemu-smoke
    COMMAND
        "${MICROS_PYTHON}"
        ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
        --qemu
        "${MICROS_QEMU}"
        --kernel
        "$<TARGET_FILE:micros>"
        --marker
        "MICROS_BOOT ${PROJECT_VERSION}"
        --marker
        "MICROS_FDT_MEMORY base=0x0000000080000000 size=0x0000000008000000"
        --marker
        "MICROS_FDT_READY"
        --marker
        "MICROS_TRAP_READY"
        --require-fdt-events
        --require-fdt-reservations
        --require-trap-ready
        --require-frame-allocator-ready
        --require-mmu-ready
        --require-frame-ownership-ready
        --require-objects-ready
        --timeout
        8
    DEPENDS micros
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    USES_TERMINAL
)

if(MICROS_BUILD_UART_CONSOLE_TEST)
    add_custom_target(
        test-qemu-uart-console
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_UART_CONSOLE_TEST begin=early"
            --marker
            "MICROS_UART_CONSOLE_TEST_PASS quiesce=drained ier=disabled ownership=tty panic=seized"
            --marker
            "MICROS_TTY_IRQ_TEST_PASS route=state-before-enable claim=source10 retained=in-service completion=explicit"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_PANIC_TEST)
    add_custom_target(
        test-qemu-panic
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_MEMORY base=0x0000000080000000 size=0x0000000008000000"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=intentional-test"
            --marker
            "MICROS_PANIC_BUILD version=${PROJECT_VERSION}"
            --marker
            "MICROS_PANIC_HART mode=S id=0x0000000000000000"
            --pattern
            "MICROS_PANIC_SOURCE file=kernel/boot_component_tests[.]c line=0x[0-9a-f]{16}"
            --pattern
            "MICROS_PANIC_MACHINE sstatus=0x[0-9a-f]{16} scause=0x[0-9a-f]{16} stval=0x[0-9a-f]{16} sepc=0x[0-9a-f]{16} ra=0x[0-9a-f]{16} sp=0x[0-9a-f]{16}"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            seeded
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_TRAP_TEST)
    add_custom_target(
        test-qemu-trap
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_TRAP_TEST_PASS origin=S cause=illegal-instruction registers=preserved hart-context=routed primary-stack=selected sscratch=anchor"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-test-report
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_TIMER_TEST)
    add_custom_target(
        test-qemu-timer
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_TIMER_TEST_PASS ticks=0x0000000000000003 interval=0x00000000000186a0 active=0x0000000000000000 deadline=0xffffffffffffffff owner=hart"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-timer-test-report
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_FRAME_ALLOCATOR_TEST)
    add_custom_target(
        test-qemu-frame-allocator
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --memory
            "128M"
            --memory
            "256M"
            --expected-frame-allocator-managed-delta
            "0x8000"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_FRAME_ALLOCATOR_TEST_PASS allocations=0x0000000000000004 reuse=lowest invariants=preserved"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-test-report
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_TRAP_PANIC_TEST)
    add_custom_target(
        test-qemu-trap-panic
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_PANIC reason=unexpected-exception"
            --marker
            "MICROS_PANIC_BUILD version=${PROJECT_VERSION}"
            --marker
            "MICROS_PANIC_HART mode=S id=0x0000000000000000"
            --pattern
            "MICROS_PANIC_SOURCE file=kernel/trap[.]c line=0x[0-9a-f]{16}"
            --pattern
            "MICROS_PANIC_MACHINE sstatus=0x[0-9a-f]{16} scause=0x[0-9a-f]{16} stval=0x[0-9a-f]{16} sepc=0x[0-9a-f]{16} ra=0x[0-9a-f]{16} sp=0x[0-9a-f]{16}"
            --pattern
            "MICROS_TRAP_CONTEXT origin=S sstatus=0x[0-9a-f]{16} scause=0x0000000000000002 stval=0x[0-9a-f]{16} sepc=0x[0-9a-f]{16} ra=0x[0-9a-f]{16} sp=0x[0-9a-f]{16}"
            --expect
            panic
            --require-fdt-events
            --require-fdt-reservations
            --require-panic-report
            --require-diagnostic-history
            retained
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-objects-ready
            --require-trap-context
            --nm
            "${CMAKE_NM}"
            --trap-context-sepc-symbol
            "micros_trap_panic_test_fault"
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()

if(MICROS_BUILD_MMU_TEST)
    add_custom_target(
        test-qemu-mmu
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qemu_smoke.py"
            --qemu
            "${MICROS_QEMU}"
            --kernel
            "$<TARGET_FILE:micros>"
            --marker
            "MICROS_BOOT ${PROJECT_VERSION}"
            --marker
            "MICROS_FDT_READY"
            --marker
            "MICROS_TRAP_READY"
            --marker
            "MICROS_MMU_TEST_PASS store-fault=text execute-fault=writable traps=0x0000000000000002"
            --marker
            "MICROS_TTY_CONTROLLER_TEST_PASS mapping=exact priority=disabled enable=disabled context=supervisor seie=independent"
            --require-fdt-events
            --require-fdt-reservations
            --require-trap-ready
            --require-frame-allocator-ready
            --require-mmu-ready
            --require-frame-ownership-ready
            --require-mmu-test-report
            --memory
            128M
            --memory
            256M
            --marker
            "MICROS_KERNEL_MAPPING_TEST_PASS topology=largest aliases=2m,1g misaligned=rejected resources=preserved"
            --ordered-pattern
            "MICROS_FRAME_OWNERSHIP_READY owned=0x[0-9a-f]{16} kernel-tables=0x[0-9a-f]{16} phase=bootstrap"
            --ordered-pattern
            "MICROS_KERNEL_MAPPING_OBSERVATION version=1 tables=0x[0-9a-f]{16} leaves-4k=0x[0-9a-f]{16} leaves-2m=0x[0-9a-f]{16} leaves-1g=0x[0-9a-f]{16} largest=1"
            --ordered-pattern
            "MICROS_KERNEL_MAPPING_GUARDS aliases=2m,1g misaligned=rejected resources=preserved"
            --ordered-pattern
            "MICROS_KERNEL_MAPPING_TEST_PASS topology=largest aliases=2m,1g misaligned=rejected resources=preserved"
            --ordered-pattern
            "MICROS_MMU_TEST_PASS store-fault=text execute-fault=writable traps=0x0000000000000002"
            --ordered-pattern
            "MICROS_TTY_CONTROLLER_TEST_PASS mapping=exact priority=disabled enable=disabled context=supervisor seie=independent"
            --require-objects-ready
            --timeout
            8
        DEPENDS micros
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL
    )
endif()
