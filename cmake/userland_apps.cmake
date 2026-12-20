# RISC-V64 userland applications, POSIX suites, compiler, and disk seeds (Milestone 16).

if(
    MICROS_BUILD_PM_SERVICE_TEST
    OR MICROS_BUILD_APPLICATION_IMAGES
    OR MICROS_BUILD_ELF_SPAWN_TEST
    OR MICROS_BUILD_INIT_SHELL
    OR MICROS_BUILD_RS_SERVICE_TEST
)
    get_filename_component(_micros_app_llvm_bin "${CMAKE_C_COMPILER}" DIRECTORY)
    get_filename_component(_micros_app_clang_name "${CMAKE_C_COMPILER}" NAME)
    set(_micros_objcopy_names llvm-objcopy)
    set(_micros_nm_names llvm-nm)
    if(_micros_app_clang_name MATCHES "clang(-[0-9]+)$")
        list(PREPEND _micros_objcopy_names "llvm-objcopy${CMAKE_MATCH_1}")
        list(PREPEND _micros_nm_names "llvm-nm${CMAKE_MATCH_1}")
    endif()
    find_program(
        _MICROS_LLVM_OBJCOPY
        NAMES ${_micros_objcopy_names}
        HINTS "${_micros_app_llvm_bin}"
        NO_CMAKE_FIND_ROOT_PATH
    )
    find_program(
        _MICROS_LLVM_NM
        NAMES ${_micros_nm_names}
        HINTS "${_micros_app_llvm_bin}"
        NO_CMAKE_FIND_ROOT_PATH
    )
    function(micros_add_application target output_name)
        set(_app_discard_locals FALSE)
        set(_app_sources ${ARGN})
        if(_app_sources)
            list(GET _app_sources 0 _app_first_arg)
            if(_app_first_arg STREQUAL "DISCARD_LOCAL_SYMBOLS")
                set(_app_discard_locals TRUE)
                list(REMOVE_AT _app_sources 0)
            endif()
        endif()
        add_executable(
            "${target}"
            lib/runtime/application.c
            lib/runtime/application_stack.c
            lib/runtime/application_start.S
            lib/runtime/memory.c
            lib/runtime/memory_symbols.c
            lib/runtime/raw_syscall.S
            lib/runtime/runtime.c
            ${_app_sources}
        )
        set_target_properties(
            "${target}"
            PROPERTIES
                OUTPUT_NAME "${output_name}"
                SUFFIX ".elf"
                RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/applications"
                LINK_DEPENDS
                    "${MICROS_APPLICATION_LINKER_SCRIPT};${MICROS_APPLICATION_ELF_CHECKER_SOURCES}"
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
                -Os
                "$<$<COMPILE_LANGUAGE:C>:-std=c17;-ffreestanding;-fno-builtin;-fno-common;-fno-pic;-fno-pie;-fno-stack-protector;-fno-unwind-tables;-fno-asynchronous-unwind-tables>"
                "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Werror;-Wpedantic;-Wmissing-prototypes;-Wstrict-prototypes;-Wframe-larger-than=768>"
        )
        target_link_options(
            "${target}"
            PRIVATE
                ${MICROS_RISCV_ARCH_FLAGS}
                -mcmodel=medany
                -nostdlib
                -static
                "--ld-path=${MICROS_LD_LLD}"
                "-Wl,-T,${MICROS_APPLICATION_LINKER_SCRIPT}"
                -Wl,--build-id=none
                -Wl,--fatal-warnings
                -Wl,--gc-sections
                -Wl,--no-relax
                -Wl,-z,max-page-size=4096
                -Wl,-z,common-page-size=4096
        )
        if(_app_discard_locals)
            target_link_options("${target}" PRIVATE -Wl,--discard-all)
            if(_MICROS_LLVM_OBJCOPY)
                add_custom_command(
                    TARGET "${target}"
                    POST_BUILD
                    COMMAND "${_MICROS_LLVM_OBJCOPY}"
                        --strip-all
                        --wildcard
                        --keep-symbol=_start
                        --keep-symbol=__micros_user_*
                        --keep-symbol=__micros_application_stack_top
                        --keep-symbol=micros_application_start
                        --keep-symbol=micros_application_main
                        --keep-symbol=micros_application_start_returned
                        --keep-symbol=micros_application_startup_failed
                        --keep-symbol=micros_application_exit_returned
                        --keep-symbol=micros_application_pm_endpoint
                        --keep-symbol=micros_application_vfs_endpoint
                        --keep-symbol=micros_application_vm_endpoint
                        --keep-symbol=micros_application_pid
                        --keep-symbol=micros_application_page_size
                        --keep-symbol=micros_runtime_raw_syscall
                        --keep-symbol=micros_init_shell_report
                        --keep-symbol=micros_bootstrap_service_config
                        --keep-symbol=_dl_debug_state
                        "$<TARGET_FILE:${target}>" "$<TARGET_FILE:${target}>.stripped"
                    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${target}>.stripped" "$<TARGET_FILE:${target}>"
                    COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_FILE:${target}>.stripped"
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    VERBATIM
                )
            endif()
        endif()
        add_custom_command(
            TARGET "${target}"
            POST_BUILD
            COMMAND
                "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_application_elf.py"
                --elf "$<TARGET_FILE:${target}>"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endfunction()
    micros_add_application(
        micros_application_runtime_probe
        micros-application-runtime-probe
        tests/qemu/application_runtime_probe.c
    )
    if(MICROS_BUILD_RS_SERVICE_TEST)
        micros_add_application(
            micros_rs_test_worker
            micros-rs-test-worker
            tests/qemu/rs_service_worker.c
        )
    endif()
    if(MICROS_BUILD_APPLICATION_IMAGES)
        micros_add_application(
            micros_application_minimal_probe
            micros-application-minimal-probe
            tests/qemu/application_minimal_probe.c
        )
    endif()
    if(MICROS_BUILD_APPLICATION_IMAGES OR MICROS_BUILD_INIT_SHELL)
        set(
            MICROS_USERLAND_APPLICATION_SOURCES
            ${MICROS_APPLICATION_CLIENT_SOURCES}
            ${MICROS_SPAWN_REQUEST_SOURCES}
            user/common/text.c
        )
        set(
            MICROS_POSIX_LIBC_SOURCES
            lib/posix/posix_err.c
            lib/posix/posix_alloc.c
            lib/posix/posix_fmt.c
            lib/posix/posix_str.c
            lib/posix/posix_crt.c
            lib/posix/posix_libc_symbols.c
            lib/posix/posix_mman.c
            lib/posix/posix_ipc_core.c
            lib/posix/posix_sem.c
            lib/posix/posix_mq.c
            lib/posix/posix_pthread_core.c
            lib/posix/posix_pthread_ctx.S
            lib/posix/posix_pthread.c
            lib/posix/posix_pthread_sync.c
            lib/posix/posix_dlfcn_core.c
            lib/posix/posix_dlfcn.c
            lib/posix/posix_softfp_core.c
            lib/posix/posix_fpfmt_core.c
            lib/posix/posix_fenv.c
            lib/posix/posix_softfp.c
            lib/posix/posix_math.c
            lib/posix/posix_strtod.c
            lib/posix/posix_fcntl.c
            lib/posix/posix_poll.c
            lib/posix/posix_net_core.c
            lib/posix/posix_socket.c
            lib/posix/posix_netdb.c
            lib/posix/posix_stat.c
            lib/posix/posix_statvfs.c
            lib/posix/posix_wait.c
            lib/posix/posix_resource.c
            lib/posix/posix_sandbox.c
            lib/posix/posix_ptrace.c
            lib/posix/posix_reboot.c
            lib/posix/posix_sysinfo.c
            lib/posix/posix_signal.c
            lib/posix/posix_setjmp.S
            lib/posix/posix_setjmp.c
            lib/posix/posix_time_core.c
            lib/posix/posix_time.c
            lib/posix/posix_termios.c
            lib/posix/posix_unistd.c
            lib/posix/posix_dirent.c
            lib/posix/posix_stdio.c
            lib/posix/posix_memstream_core.c
            lib/posix/posix_memstream.c
            lib/posix/posix_scanf_core.c
            lib/posix/posix_scanf.c
            lib/posix/posix_wstdio_core.c
            lib/posix/posix_wstdio.c
            lib/posix/posix_system.c
            lib/posix/posix_aio_core.c
            lib/posix/posix_aio.c
            lib/posix/posix_locale.c
            lib/posix/posix_wchar_core.c
            lib/posix/posix_wchar.c
            lib/posix/posix_wctype.c
            lib/posix/posix_iconv_core.c
            lib/posix/posix_iconv.c
            lib/posix/posix_sysconf.c
            lib/posix/posix_fnmatch.c
            lib/posix/posix_glob.c
            lib/posix/posix_wordexp_core.c
            lib/posix/posix_wordexp.c
            lib/posix/posix_issue8_core.c
            lib/posix/posix_issue8.c
            lib/posix/posix_spawn_core.c
            lib/posix/posix_spawn.c
            lib/posix/posix_sysv_core.c
            lib/posix/posix_sysv.c
            lib/posix/posix_ftw.c
            lib/posix/posix_syslog.c
            lib/posix/posix_utmpx.c
            lib/posix/posix_ndbm_core.c
            lib/posix/posix_ndbm.c
            lib/posix/posix_xsi_ext_core.c
            lib/posix/posix_xsi_ext.c
            lib/posix/posix_libintl_core.c
            lib/posix/posix_libintl.c
            lib/posix/posix_regex.c
            lib/posix/posix_pwdgrp.c
        )
        function(micros_discard_local_symbols target)
            target_link_options("${target}" PRIVATE -Wl,--discard-all)
            if(_MICROS_LLVM_OBJCOPY)
                add_custom_command(
                    TARGET "${target}"
                    POST_BUILD
                    COMMAND "${_MICROS_LLVM_OBJCOPY}"
                        --strip-all
                        --wildcard
                        --keep-symbol=_start
                        --keep-symbol=__micros_user_*
                        --keep-symbol=__micros_application_stack_top
                        --keep-symbol=micros_application_start
                        --keep-symbol=micros_application_main
                        --keep-symbol=micros_application_start_returned
                        --keep-symbol=micros_application_startup_failed
                        --keep-symbol=micros_application_exit_returned
                        --keep-symbol=micros_application_pm_endpoint
                        --keep-symbol=micros_application_vfs_endpoint
                        --keep-symbol=micros_application_vm_endpoint
                        --keep-symbol=micros_application_pid
                        --keep-symbol=micros_application_page_size
                        --keep-symbol=micros_runtime_raw_syscall
                        --keep-symbol=micros_init_shell_report
                        --keep-symbol=micros_bootstrap_service_config
                        --keep-symbol=_dl_debug_state
                        "$<TARGET_FILE:${target}>" "$<TARGET_FILE:${target}>.stripped"
                    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${target}>.stripped" "$<TARGET_FILE:${target}>"
                    COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_FILE:${target}>.stripped"
                    COMMAND
                        "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_application_elf.py"
                        --elf "$<TARGET_FILE:${target}>"
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    VERBATIM
                )
            endif()
        endfunction()
        function(micros_add_posix_application target output_name)
            micros_add_application(
                "${target}"
                "${output_name}"
                DISCARD_LOCAL_SYMBOLS
                ${MICROS_USERLAND_APPLICATION_SOURCES}
                ${MICROS_POSIX_LIBC_SOURCES}
                ${ARGN}
            )
            target_include_directories(
                "${target}"
                SYSTEM PRIVATE
                    "${CMAKE_CURRENT_SOURCE_DIR}/include/posix"
            )
            target_compile_options(
                "${target}"
                PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>
            )
            target_compile_definitions(
                "${target}"
                PRIVATE __STDC_NO_COMPLEX__=1 __STDC_NO_THREADS__=1
            )
        endfunction()
        micros_add_application(
            micros_init
            init
            ${MICROS_USERLAND_APPLICATION_SOURCES}
            user/init/init.c
            user/init/init_policy.c
        )
        if(MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_RT_SIGNALS_TEST OR MICROS_BUILD_POSIX_DEV_UTILS_TEST OR MICROS_BUILD_FULL_OS)
            micros_add_posix_application(
                micros_shell
                sh
                user/posix_sh/psh_arith.c
                user/posix_sh/psh_lexer.c
                user/posix_sh/psh_parse.c
                user/posix_sh/psh_expand.c
                user/posix_sh/psh_vars.c
                user/posix_sh/psh_jobs.c
                user/posix_sh/psh_builtins.c
                user/posix_sh/psh_edit.c
                user/posix_sh/psh_exec.c
                user/posix_sh/psh_main.c
            )
            # Keep the statically linked parser compact within the application image budget.
            set_property(SOURCE user/posix_sh/psh_arith.c user/posix_sh/psh_lexer.c
                user/posix_sh/psh_parse.c user/posix_sh/psh_expand.c user/posix_sh/psh_edit.c
                APPEND PROPERTY COMPILE_OPTIONS -Oz)
            if(MICROS_BUILD_POSIX_DEV_UTILS_TEST OR MICROS_BUILD_FULL_OS)
                target_compile_options(micros_shell PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            endif()
        else()
            micros_add_application(
                micros_shell
                sh
                ${MICROS_USERLAND_APPLICATION_SOURCES}
                user/shell/shell.c
                user/shell/shell_parse.c
            )
        endif()
        micros_add_application(
            micros_echo
            echo
            ${MICROS_USERLAND_APPLICATION_SOURCES}
            user/commands/echo.c
        )
        micros_add_application(
            micros_cat
            cat
            ${MICROS_USERLAND_APPLICATION_SOURCES}
            user/commands/cat.c
        )
        micros_add_application(
            micros_ls
            ls
            ${MICROS_USERLAND_APPLICATION_SOURCES}
            lib/algorithm/bounded_sort.c
            user/commands/ls.c
        )
        micros_add_application(
            micros_ps
            ps
            ${MICROS_USERLAND_APPLICATION_SOURCES}
            user/commands/ps.c
        )
        set(MICROS_USERLAND_SEED_OPTIONS)
        set(MICROS_USERLAND_SEED_DEPENDENCIES)
        if(MICROS_BUILD_FULL_OS)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --full-os)
            if(MICROS_BUILD_SHELL_TEST)
                micros_add_posix_application(micros_os_full_probe osfulltest tests/qemu/os_full_probe.c)
            endif()
        elseif(MICROS_BUILD_MFS_ROOT)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --mfs-root)
            if(MICROS_BUILD_SHELL_TEST)
                micros_add_application(
                    micros_mfs_root_probe persist
                    ${MICROS_USERLAND_APPLICATION_SOURCES}
                    tests/qemu/mfs_root_probe.c
                    tests/qemu/init_shell_report.S
                )
                target_compile_definitions(micros_mfs_root_probe PRIVATE MICROS_BUILD_MFS_ROOT=1)
                list(APPEND MICROS_USERLAND_SEED_OPTIONS --mfs-probe-elf "$<TARGET_FILE:micros_mfs_root_probe>")
                list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_mfs_root_probe)
            endif()
        endif()
        if(MICROS_BUILD_VM_FAULT_TEST AND MICROS_BUILD_SHELL_TEST)
            micros_add_application(
                micros_vm_fault_probe vmfault
                ${MICROS_USERLAND_APPLICATION_SOURCES}
                tests/qemu/vm_fault_probe.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --vm-fault-probe-elf "$<TARGET_FILE:micros_vm_fault_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_vm_fault_probe)
        endif()
        if(MICROS_BUILD_VFS_POSIX_TEST)
            micros_add_application(micros_vfs_posix_probe vfsposix
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/vfs_posix_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --vfs-posix-probe-elf "$<TARGET_FILE:micros_vfs_posix_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_vfs_posix_probe)
        endif()
        if(MICROS_BUILD_EXEC_TEST)
            micros_add_application(micros_exec_probe exectest
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/exec_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --exec-probe-elf "$<TARGET_FILE:micros_exec_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_exec_probe)
        endif()
        if(MICROS_BUILD_FORK_TEST)
            micros_add_application(micros_fork_probe forktest
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/fork_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --fork-probe-elf "$<TARGET_FILE:micros_fork_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_fork_probe)
        endif()
        if(MICROS_BUILD_SIGNALS_TEST)
            micros_add_application(micros_signals_probe signals
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/signals_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --signals-probe-elf "$<TARGET_FILE:micros_signals_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_signals_probe)
        endif()
        if(MICROS_BUILD_JOB_CONTROL_TEST)
            micros_add_application(micros_job_control_probe jobtest
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/job_control_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --job-control-probe-elf "$<TARGET_FILE:micros_job_control_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_job_control_probe)
        endif()
        if(MICROS_BUILD_CREDENTIALS_TEST)
            micros_add_application(micros_credentials_probe credtest
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/credentials_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --credentials-probe-elf "$<TARGET_FILE:micros_credentials_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_credentials_probe)
        endif()
        if(MICROS_BUILD_TIMERS_TEST)
            micros_add_application(micros_timers_probe timertest
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/timers_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --timers-probe-elf "$<TARGET_FILE:micros_timers_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_timers_probe)
        endif()
        if(MICROS_BUILD_POSIX_LIBC_TEST)
            foreach(_app micros_init micros_shell micros_echo micros_cat micros_ls micros_ps)
                micros_discard_local_symbols("${_app}")
            endforeach()
            micros_add_posix_application(micros_posix_libc_probe posixtest
                tests/qemu/posix_libc_probe.c)
            micros_add_posix_application(micros_posix_sysdb_probe sysdbtest
                tests/qemu/posix_sysdb_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --posix-libc-probe-elf "$<TARGET_FILE:micros_posix_libc_probe>"
                --posix-sysdb-probe-elf "$<TARGET_FILE:micros_posix_sysdb_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES
                micros_posix_libc_probe micros_posix_sysdb_probe)
        endif()
        if(MICROS_BUILD_TERMIOS_TEST)
            micros_add_posix_application(micros_termios_probe termiostest tests/qemu/termios_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --termios-elf "$<TARGET_FILE:micros_termios_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_termios_probe)
        endif()
        if(MICROS_BUILD_PTHREAD_TEST)
            micros_add_posix_application(micros_pthread_probe pthreadtest tests/qemu/pthread_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --pthread-elf "$<TARGET_FILE:micros_pthread_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_pthread_probe)
        endif()
        if(MICROS_BUILD_SOCKETS_TEST)
            micros_add_posix_application(micros_sockets_probe socktest tests/qemu/sockets_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --sockets-elf "$<TARGET_FILE:micros_sockets_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_sockets_probe)
        endif()
        if(MICROS_BUILD_PTRACE_COREDUMP_TEST)
            micros_add_posix_application(micros_ptrace_coredump_probe ptracetest tests/qemu/ptrace_coredump_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --ptrace-coredump-elf "$<TARGET_FILE:micros_ptrace_coredump_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_ptrace_coredump_probe)
        endif()
        if(MICROS_BUILD_SHUTDOWN_TEST)
            micros_add_posix_application(micros_shutdown_probe shutdowntest tests/qemu/shutdown_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --shutdown-elf "$<TARGET_FILE:micros_shutdown_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_shutdown_probe)
        endif()
        if(MICROS_BUILD_SYSINFO_TEST)
            micros_add_posix_application(micros_sysinfo_probe sysinfotest tests/qemu/sysinfo_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --sysinfo-elf "$<TARGET_FILE:micros_sysinfo_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_sysinfo_probe)
        endif()
        if(MICROS_BUILD_SMP_TEST)
            micros_add_posix_application(micros_smp_probe smptest tests/qemu/smp_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --smp-elf "$<TARGET_FILE:micros_smp_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_smp_probe)
        endif()
        if(MICROS_BUILD_NET_TEST)
            micros_add_posix_application(micros_net_probe nettest tests/qemu/net_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --net-elf "$<TARGET_FILE:micros_net_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_net_probe)
        endif()
        if(MICROS_BUILD_VIRTIO_PERIPH_TEST)
            micros_add_posix_application(micros_virtio_periph_probe virtioperiphtest tests/qemu/virtio_periph_probe.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --virtio-periph-elf "$<TARGET_FILE:micros_virtio_periph_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_virtio_periph_probe)
        endif()
        if(MICROS_BUILD_STORAGE_TEST)
            micros_add_posix_application(
                micros_storage_probe
                storagetest
                tests/qemu/storage_probe.c
                user/posix_tool_utils/tu_fs.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --storage-elf "$<TARGET_FILE:micros_storage_probe>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_storage_probe)
        endif()
        if(MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_DEV_UTILS_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_application(micros_posix_shell_unlink rmtmp
                DISCARD_LOCAL_SYMBOLS
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/posix_shell_unlink.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --posix-shell-unlink-elf "$<TARGET_FILE:micros_posix_shell_unlink>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_shell_unlink)
        endif()
        if(MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_FULL_OS)
            micros_add_posix_application(
                micros_posix_utils
                putils
                user/posix_utils/pu_algo.c
                user/posix_utils/pu_fs.c
                user/posix_utils/pu_text.c
                user/posix_utils/pu_sys.c
                user/posix_utils/pu_main.c
            )
            target_compile_options(micros_posix_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
        endif()
        if(MICROS_BUILD_POSIX_UTILS_TEST)
            micros_discard_local_symbols(micros_init)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --posix-utils-elf "$<TARGET_FILE:micros_posix_utils>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_utils)
        endif()
        if(MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_FULL_OS)
            micros_add_posix_application(
                micros_posix_ext_utils
                xutils
                user/posix_ext_utils/xu_common.c
                user/posix_ext_utils/xu_sed.c
                user/posix_ext_utils/xu_awk.c
                user/posix_ext_utils/xu_find.c
                user/posix_ext_utils/xu_xargs.c
                user/posix_ext_utils/xu_diff.c
                user/posix_ext_utils/xu_pax.c
                user/posix_ext_utils/xu_main.c
            )
            if(MICROS_BUILD_FULL_OS)
                target_compile_options(micros_posix_ext_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            endif()
        endif()
        if(MICROS_BUILD_POSIX_EXT_UTILS_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_posix_application(
                micros_posix_ext_utils_probe
                xutilstest
                tests/qemu/posix_ext_utils_probe.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --posix-ext-utils-elf "$<TARGET_FILE:micros_posix_ext_utils>"
                --posix-ext-utils-probe-elf "$<TARGET_FILE:micros_posix_ext_utils_probe>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_ext_utils micros_posix_ext_utils_probe)
        endif()
        if(MICROS_BUILD_POSIX_LANG_UTILS_TEST OR MICROS_BUILD_FULL_OS)
            micros_add_posix_application(
                micros_posix_lang_utils
                lutils
                user/posix_lang_utils/lu_main.c
                user/posix_lang_utils/lu_ed.c
                user/posix_lang_utils/lu_bc.c
                user/posix_lang_utils/lu_m4.c
                user/posix_lang_utils/lu_msg.c
            )
            target_compile_options(micros_posix_lang_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
        endif()
        if(MICROS_BUILD_POSIX_LANG_UTILS_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_posix_application(
                micros_posix_lang_utils_probe
                lutilstest
                tests/qemu/posix_lang_utils_probe.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --posix-lang-utils-elf "$<TARGET_FILE:micros_posix_lang_utils>"
                --posix-lang-utils-probe-elf "$<TARGET_FILE:micros_posix_lang_utils_probe>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_lang_utils micros_posix_lang_utils_probe)
        endif()
        if(MICROS_BUILD_POSIX_BASE_UTILS_TEST OR MICROS_BUILD_FULL_OS)
            micros_add_posix_application(
                micros_posix_base_utils
                butils
                user/posix_base_utils/bu_main.c
                user/posix_base_utils/bu_text.c
                user/posix_base_utils/bu_fmt.c
                user/posix_base_utils/bu_sys.c
                user/posix_base_utils/bu_mount.c
            )
            target_compile_options(micros_posix_base_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
        endif()
        if(MICROS_BUILD_POSIX_BASE_UTILS_TEST)
            micros_discard_local_symbols(micros_init)
            micros_discard_local_symbols(micros_shell)
            micros_add_posix_application(
                micros_posix_base_utils_probe
                butilstest
                tests/qemu/posix_base_utils_probe.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --posix-base-utils-elf "$<TARGET_FILE:micros_posix_base_utils>"
                --posix-base-utils-probe-elf "$<TARGET_FILE:micros_posix_base_utils_probe>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_base_utils micros_posix_base_utils_probe)
        endif()
        if(MICROS_BUILD_POSIX_DEV_UTILS_TEST OR MICROS_BUILD_FULL_OS)
            micros_add_posix_application(
                micros_posix_dev_utils
                dutils
                user/posix_dev_utils/du_main.c
                user/posix_dev_utils/du_make.c
                user/posix_dev_utils/du_vi.c
            )
            target_compile_options(micros_posix_dev_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
        endif()
        if(MICROS_BUILD_FULL_OS)
            micros_add_posix_application(
                micros_posix_c17
                c17
                user/posix_c17/c17_pp.c
                user/posix_c17/c17_lex_parse.c
                user/posix_c17/c17_codegen.c
                user/posix_c17/c17_link.c
                user/posix_c17/c17_main.c
            )
            target_compile_options(micros_posix_c17 PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            if(NOT _MICROS_LLVM_NM)
                message(FATAL_ERROR "llvm-nm is required to generate /lib/ld.so and sysroot exports")
            endif()
            set(MICROS_BSD_COMPAT_SOURCES
                lib/bsd/bsd_compat.c
                lib/bsd/bsd_getopt_long.c
                lib/bsd/bsd_fts.c
                lib/bsd/bsd_setmode.c
                lib/bsd/bsd_util.c
            )
            add_library(
                micros_sysroot_libc STATIC
                lib/runtime/memory_symbols.c
                ${MICROS_POSIX_LIBC_SOURCES}
                ${MICROS_BSD_COMPAT_SOURCES}
            )
            target_include_directories(
                micros_sysroot_libc PRIVATE
                    "${CMAKE_CURRENT_SOURCE_DIR}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
            )
            target_include_directories(
                micros_sysroot_libc SYSTEM PRIVATE
                    "${CMAKE_CURRENT_SOURCE_DIR}/include/posix"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include/bsd"
            )
            target_compile_features(micros_sysroot_libc PRIVATE c_std_17)
            target_compile_options(
                micros_sysroot_libc PRIVATE
                    ${MICROS_RISCV_ARCH_FLAGS}
                    -mcmodel=medany
                    -msmall-data-limit=0
                    -mno-save-restore
                    -ffunction-sections
                    -fdata-sections
                    -g0
                    -Oz
                    -mno-outline
                    "$<$<COMPILE_LANGUAGE:C>:-std=c17;-ffreestanding;-fno-builtin;-fno-common;-fno-pic;-fno-pie;-fno-stack-protector;-fno-unwind-tables;-fno-asynchronous-unwind-tables>"
                    "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Werror;-Wpedantic;-Wmissing-prototypes;-Wstrict-prototypes;-Wframe-larger-than=768>"
            )
            set(MICROS_LDSO_EXPORTS_C "${CMAKE_BINARY_DIR}/generated/ldso_exports.c")
            set(MICROS_LIBC_STUB_ASM "${CMAKE_BINARY_DIR}/generated/libc_stub.S")
            add_custom_command(
                OUTPUT "${MICROS_LDSO_EXPORTS_C}" "${MICROS_LIBC_STUB_ASM}"
                COMMAND
                    "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_sysroot_exports.py"
                    --nm "${_MICROS_LLVM_NM}"
                    --archive "$<TARGET_FILE:micros_sysroot_libc>"
                    --out-c "${MICROS_LDSO_EXPORTS_C}"
                    --out-stub-asm "${MICROS_LIBC_STUB_ASM}"
                DEPENDS micros_sysroot_libc "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_sysroot_exports.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            micros_add_posix_application(
                micros_ldso
                crt0
                lib/ldso/ldso_main.c
                ${MICROS_BSD_COMPAT_SOURCES}
                "${MICROS_LDSO_EXPORTS_C}"
            )
            target_include_directories(
                micros_ldso SYSTEM PRIVATE
                    "${CMAKE_CURRENT_SOURCE_DIR}/include/bsd"
            )
            target_compile_options(micros_ldso PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            set(MICROS_SYSROOT_CC "${CMAKE_BINARY_DIR}/sysroot/bin/micros-rv64-cc")
            file(GLOB_RECURSE MICROS_SYSROOT_HEADERS CONFIGURE_DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/include/posix/*.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/bsd/*.h"
            )
            add_custom_command(
                OUTPUT "${MICROS_SYSROOT_CC}"
                COMMAND
                    "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_sysroot.py"
                    --repo-root "${CMAKE_CURRENT_SOURCE_DIR}"
                    --sysroot "${CMAKE_BINARY_DIR}/sysroot"
                    --clang "${CMAKE_C_COMPILER}"
                    --lld "${MICROS_LD_LLD}"
                    --stub-asm "${MICROS_LIBC_STUB_ASM}"
                    --ldso "$<TARGET_FILE:micros_ldso>"
                DEPENDS
                    micros_ldso
                    "${MICROS_LIBC_STUB_ASM}"
                    ${MICROS_SYSROOT_HEADERS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/include/micros/load_info.h"
                    "${CMAKE_CURRENT_SOURCE_DIR}/lib/bsd/crt0_pie.c"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_sysroot.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/micros-rv64-cc"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
            add_custom_target(micros_sysroot DEPENDS "${MICROS_SYSROOT_CC}")
            micros_add_posix_application(
                micros_posix_lex_yacc
                lyutils
                user/posix_lex_yacc/ly_main.c
                user/posix_lex_yacc/ly_lex.c
                user/posix_lex_yacc/ly_yacc.c
            )
            target_compile_options(micros_posix_lex_yacc PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            micros_add_posix_application(
                micros_posix_net_utils
                nutils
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
            target_compile_options(micros_posix_net_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            micros_add_posix_application(
                micros_posix_tool_utils
                tutils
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
            target_compile_options(micros_posix_tool_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            micros_add_posix_application(
                micros_posix_auth_utils
                autils
                user/posix_auth_utils/au_main.c
                user/posix_auth_utils/au_db.c
                user/posix_auth_utils/au_auth.c
                user/posix_auth_utils/au_sudo.c
                user/posix_auth_utils/au_admin.c
            )
            target_compile_options(micros_posix_auth_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            micros_add_posix_application(
                micros_posix_ssh_utils
                sshutils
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
            target_compile_options(micros_posix_ssh_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            set_source_files_properties(
                user/posix_ssh/ssh_curve25519.c
                user/posix_ssh/ssh_hash.c
                PROPERTIES COMPILE_OPTIONS "$<$<COMPILE_LANGUAGE:C>:-O2>"
            )
            micros_add_posix_application(
                micros_posix_dbg_utils
                dbgutils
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
            target_compile_options(micros_posix_dbg_utils PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            micros_add_posix_application(
                micros_service_ctl
                service
                user/service/service_main.c
            )
            target_compile_options(micros_service_ctl PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            micros_add_posix_application(
                micros_virtio_rngd
                virtio-rngd
                lib/virtio/virtio_rng.c
                user/drivers/virtio_rngd.c
            )
            target_compile_options(micros_virtio_rngd PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
        endif()
        if(MICROS_BUILD_POSIX_DEV_UTILS_TEST)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --posix-dev-utils-elf "$<TARGET_FILE:micros_posix_dev_utils>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_dev_utils)
        endif()
        if(MICROS_BUILD_POSIX_CONFORMANCE_TEST)
            micros_discard_local_symbols(micros_init)
            micros_discard_local_symbols(micros_shell)
            micros_add_posix_application(
                micros_posix_conformance_workload
                conftest
                tests/qemu/posix_conformance_workload.c
            )
            target_compile_options(micros_posix_conformance_workload PRIVATE $<$<COMPILE_LANGUAGE:C>:-Oz;-mno-outline>)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --posix-conformance-elf "$<TARGET_FILE:micros_posix_conformance_workload>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_conformance_workload)
        endif()
        if(MICROS_BUILD_DLFCN_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_posix_application(
                micros_dlfcn_probe
                dltest
                tests/qemu/dlfcn_probe.c
            )
            set(MICROS_DLFCN_SO_DIR "${CMAKE_CURRENT_BINARY_DIR}/applications/shlibs")
            file(MAKE_DIRECTORY "${MICROS_DLFCN_SO_DIR}")
            set(MICROS_DLFCN_LIBB_O "${MICROS_DLFCN_SO_DIR}/dlfcn_lib_b.o")
            set(MICROS_DLFCN_LIBB_SO "${MICROS_DLFCN_SO_DIR}/libdl_b.so")
            set(MICROS_DLFCN_LIBA_O "${MICROS_DLFCN_SO_DIR}/dlfcn_lib_a.o")
            set(MICROS_DLFCN_LIBA_SO "${MICROS_DLFCN_SO_DIR}/libdl_a.so")
            set(MICROS_DLFCN_LIBOV_O "${MICROS_DLFCN_SO_DIR}/dlfcn_lib_override.o")
            set(MICROS_DLFCN_LIBOV_SO "${MICROS_DLFCN_SO_DIR}/libdl_override.so")
            set(
                MICROS_DLFCN_PIC_FLAGS
                --target=riscv64-unknown-elf
                ${MICROS_RISCV_ARCH_FLAGS}
                -fPIC
                -Os
                -std=c17
                -ffreestanding
                -fno-stack-protector
                -fno-unwind-tables
                -fno-asynchronous-unwind-tables
                -Wall
                -Wextra
                -Werror
                -isystem "${CMAKE_CURRENT_SOURCE_DIR}/include/posix"
            )
            add_custom_command(
                OUTPUT "${MICROS_DLFCN_LIBB_O}"
                COMMAND "${CMAKE_C_COMPILER}" ${MICROS_DLFCN_PIC_FLAGS}
                    -c "${CMAKE_CURRENT_SOURCE_DIR}/tests/qemu/dlfcn_lib_b.c"
                    -o "${MICROS_DLFCN_LIBB_O}"
                DEPENDS tests/qemu/dlfcn_lib_b.c
                VERBATIM
            )
            add_custom_command(
                OUTPUT "${MICROS_DLFCN_LIBB_SO}"
                COMMAND "${MICROS_LD_LLD}" -shared
                    -z max-page-size=4096 -z common-page-size=4096
                    -soname libdl_b.so --allow-shlib-undefined
                    "${MICROS_DLFCN_LIBB_O}" -o "${MICROS_DLFCN_LIBB_SO}"
                DEPENDS "${MICROS_DLFCN_LIBB_O}"
                VERBATIM
            )
            add_custom_command(
                OUTPUT "${MICROS_DLFCN_LIBA_O}"
                COMMAND "${CMAKE_C_COMPILER}" ${MICROS_DLFCN_PIC_FLAGS}
                    -c "${CMAKE_CURRENT_SOURCE_DIR}/tests/qemu/dlfcn_lib_a.c"
                    -o "${MICROS_DLFCN_LIBA_O}"
                DEPENDS tests/qemu/dlfcn_lib_a.c
                VERBATIM
            )
            add_custom_command(
                OUTPUT "${MICROS_DLFCN_LIBA_SO}"
                COMMAND "${MICROS_LD_LLD}" -shared
                    -z max-page-size=4096 -z common-page-size=4096
                    -soname libdl_a.so --allow-shlib-undefined
                    "${MICROS_DLFCN_LIBA_O}" "${MICROS_DLFCN_LIBB_SO}" -o "${MICROS_DLFCN_LIBA_SO}"
                DEPENDS "${MICROS_DLFCN_LIBA_O}" "${MICROS_DLFCN_LIBB_SO}"
                VERBATIM
            )
            add_custom_command(
                OUTPUT "${MICROS_DLFCN_LIBOV_O}"
                COMMAND "${CMAKE_C_COMPILER}" ${MICROS_DLFCN_PIC_FLAGS}
                    -c "${CMAKE_CURRENT_SOURCE_DIR}/tests/qemu/dlfcn_lib_override.c"
                    -o "${MICROS_DLFCN_LIBOV_O}"
                DEPENDS tests/qemu/dlfcn_lib_override.c include/posix/dlfcn.h
                VERBATIM
            )
            add_custom_command(
                OUTPUT "${MICROS_DLFCN_LIBOV_SO}"
                COMMAND "${MICROS_LD_LLD}" -shared
                    -z max-page-size=4096 -z common-page-size=4096
                    -soname libdl_override.so --allow-shlib-undefined
                    "${MICROS_DLFCN_LIBOV_O}" -o "${MICROS_DLFCN_LIBOV_SO}"
                DEPENDS "${MICROS_DLFCN_LIBOV_O}"
                VERBATIM
            )
            add_custom_target(
                micros_dlfcn_shlibs
                DEPENDS
                    "${MICROS_DLFCN_LIBB_SO}"
                    "${MICROS_DLFCN_LIBA_SO}"
                    "${MICROS_DLFCN_LIBOV_SO}"
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --dlfcn-elf "$<TARGET_FILE:micros_dlfcn_probe>"
                --shared-lib "/lib/libdl_b.so=${MICROS_DLFCN_LIBB_SO}"
                --shared-lib "/lib/libdl_a.so=${MICROS_DLFCN_LIBA_SO}"
                --shared-lib "/lib/libdl_override.so=${MICROS_DLFCN_LIBOV_SO}"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES
                micros_dlfcn_probe
                micros_dlfcn_shlibs
            )
        endif()
        if(MICROS_BUILD_MATH_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_posix_application(
                micros_math_probe
                mathtest
                tests/qemu/math_fenv_probe.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --math-elf "$<TARGET_FILE:micros_math_probe>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_math_probe)
        endif()
        if(MICROS_BUILD_RT_SIGNALS_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_posix_application(
                micros_rt_signals_probe
                rttest
                tests/qemu/rt_signals_probe.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --rt-signals-elf "$<TARGET_FILE:micros_rt_signals_probe>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_rt_signals_probe)
        endif()
        if(MICROS_BUILD_AIO_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_posix_application(
                micros_aio_probe
                aiotest
                tests/qemu/aio_probe.c
            )
            list(APPEND MICROS_USERLAND_SEED_OPTIONS
                --aio-elf "$<TARGET_FILE:micros_aio_probe>"
            )
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_aio_probe)
        endif()
        if(MICROS_BUILD_SHELL_TEST)
            target_sources(
                micros_init
                PRIVATE
                    tests/qemu/init_shell_init_adapter.c
                    tests/qemu/init_shell_report.S
            )
            target_compile_definitions(
                micros_init
                PRIVATE MICROS_BUILD_SHELL_TEST=1
            )
        endif()
        set(
            MICROS_USERLAND_SEED_IMAGE
            "${CMAKE_BINARY_DIR}/applications/userland-seed.bin"
        )
        set(MICROS_USERLAND_BASE_OPTIONS
            --init-elf "$<TARGET_FILE:micros_init>"
            --shell-elf "$<TARGET_FILE:micros_shell>"
        )
        set(MICROS_USERLAND_BASE_DEPENDENCIES micros_init micros_shell)
        if(MICROS_BUILD_POSIX_SHELL_TEST)
            # Retain cat for exec/pipeline tests and leave room for writable fixtures.
            list(APPEND MICROS_USERLAND_BASE_OPTIONS --cat-elf "$<TARGET_FILE:micros_cat>")
            list(APPEND MICROS_USERLAND_BASE_DEPENDENCIES micros_cat)
        elseif(MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_FULL_OS)
            # Retain ps (full OS gets /bin/sh and all 185 /bin utilities via MFS hardlinks).
            list(APPEND MICROS_USERLAND_BASE_OPTIONS --ps-elf "$<TARGET_FILE:micros_ps>")
            list(APPEND MICROS_USERLAND_BASE_DEPENDENCIES micros_ps)
        elseif(NOT MICROS_BUILD_POSIX_LIBC_TEST AND NOT MICROS_BUILD_POSIX_UTILS_TEST AND NOT MICROS_BUILD_POSIX_EXT_UTILS_TEST AND NOT MICROS_BUILD_POSIX_LANG_UTILS_TEST AND NOT MICROS_BUILD_POSIX_BASE_UTILS_TEST AND NOT MICROS_BUILD_POSIX_DEV_UTILS_TEST AND NOT MICROS_BUILD_POSIX_CONFORMANCE_TEST AND NOT MICROS_BUILD_DLFCN_TEST AND NOT MICROS_BUILD_MATH_TEST AND NOT MICROS_BUILD_RT_SIGNALS_TEST AND NOT MICROS_BUILD_AIO_TEST AND NOT MICROS_BUILD_PTHREAD_TEST AND NOT MICROS_BUILD_SOCKETS_TEST AND NOT MICROS_BUILD_PTRACE_COREDUMP_TEST AND NOT MICROS_BUILD_SHUTDOWN_TEST AND NOT MICROS_BUILD_SMP_TEST AND NOT MICROS_BUILD_NET_TEST AND NOT MICROS_BUILD_VIRTIO_PERIPH_TEST AND NOT MICROS_BUILD_STORAGE_TEST)
            list(APPEND MICROS_USERLAND_BASE_OPTIONS
                --echo-elf "$<TARGET_FILE:micros_echo>"
                --cat-elf "$<TARGET_FILE:micros_cat>"
                --ls-elf "$<TARGET_FILE:micros_ls>"
                --ps-elf "$<TARGET_FILE:micros_ps>"
            )
            list(APPEND MICROS_USERLAND_BASE_DEPENDENCIES micros_echo micros_cat micros_ls micros_ps)
        endif()
        add_custom_command(
            OUTPUT "${MICROS_USERLAND_SEED_IMAGE}"
            COMMAND
                "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_userland_seed.py"
                ${MICROS_USERLAND_BASE_OPTIONS}
                ${MICROS_USERLAND_SEED_OPTIONS}
                --output "${MICROS_USERLAND_SEED_IMAGE}"
            DEPENDS
                ${MICROS_USERLAND_BASE_DEPENDENCIES}
                ${MICROS_USERLAND_SEED_DEPENDENCIES}
                ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_userland_seed.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        if(MICROS_BUILD_MFS_ROOT)
            set(MICROS_MFS_ROOT_SEED_IMAGE "${CMAKE_BINARY_DIR}/mfs-root.seed.img")
            set(MICROS_MFS_IMAGE_EXTRA_ARGS)
            set(MICROS_MFS_IMAGE_EXTRA_DEPENDS)
            if(MICROS_BUILD_FULL_OS)
                file(GLOB_RECURSE MICROS_POSIX_SDK_HEADERS CONFIGURE_DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/include/posix/*.h"
                )
                if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib/zlib.h")
                    message(FATAL_ERROR
                        "third_party/zlib submodule is not initialized. "
                        "Run: git submodule update --init --recursive"
                    )
                endif()
                set(MICROS_ZLIB_ROOT_FILES
                    LICENSE
                    adler32.c compress.c crc32.c deflate.c gzclose.c gzlib.c
                    gzread.c gzwrite.c infback.c inffast.c inflate.c inftrees.c
                    trees.c uncompr.c zutil.c
                    crc32.h deflate.h gzguts.h inffast.h inffixed.h inflate.h
                    inftrees.h trees.h zconf.h zlib.h zutil.h
                )
                set(MICROS_ZLIB_SOURCES
                    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib/test/example.c"
                    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib-manifest.txt"
                )
                set(MICROS_ZLIB_IMAGE_ARGS
                    --add-dir /usr/src/zlib
                    --add-file "/usr/src/zlib/example.c=${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib/test/example.c"
                    --add-file "/usr/src/zlib/README.txt=${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib-manifest.txt"
                )
                foreach(MICROS_ZLIB_FILE IN LISTS MICROS_ZLIB_ROOT_FILES)
                    list(APPEND MICROS_ZLIB_SOURCES
                        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib/${MICROS_ZLIB_FILE}"
                    )
                    list(APPEND MICROS_ZLIB_IMAGE_ARGS
                        --add-file "/usr/src/zlib/${MICROS_ZLIB_FILE}=${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib/${MICROS_ZLIB_FILE}"
                    )
                endforeach()
                set(MICROS_C17_SELFHOST_SOURCES
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_core.h"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_pp.c"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_lex_parse.c"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_codegen.c"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_link.c"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_main.c"
                )
                list(APPEND MICROS_MFS_IMAGE_EXTRA_ARGS
                    --disk-blocks 8192
                    --add-dir /dev
                    --add-dir /etc/rc.d
                    --add-dir /etc/ssh
                    --add-dir /etc/ssl
                    --add-dir /etc/wireguard
                    --add-dir /home
                    --add-dir /mnt
                    --add-dir /proc
                    --add-dir /persist
                    --add-dir /run
                    --add-dir /tmp
                    --add-dir /usr/bin
                    --add-dir /usr/src
                    --add-dir /usr/src/c17
                    --add-dir /usr/src/c17/user
                    --add-dir /usr/src/c17/user/posix_c17
                    --add-dir /var/log
                    --add-dir /var/run
                    --add-dir /var/spool/cron/crontabs
                    --add-dir /var/tmp
                    --add-tree "/usr/include=${CMAKE_CURRENT_SOURCE_DIR}/include/posix"
                    --add-dir /usr/include/micros
                    --add-file "/usr/include/micros/load_info.h=${CMAKE_CURRENT_SOURCE_DIR}/include/micros/load_info.h"
                    --add-file "/usr/src/c17/user/posix_c17/c17_core.h=${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_core.h"
                    --add-file "/usr/src/c17/user/posix_c17/c17_pp.c=${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_pp.c"
                    --add-file "/usr/src/c17/user/posix_c17/c17_lex_parse.c=${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_lex_parse.c"
                    --add-file "/usr/src/c17/user/posix_c17/c17_codegen.c=${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_codegen.c"
                    --add-file "/usr/src/c17/user/posix_c17/c17_link.c=${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_link.c"
                    --add-file "/usr/src/c17/user/posix_c17/c17_main.c=${CMAKE_CURRENT_SOURCE_DIR}/user/posix_c17/c17_main.c"
                    ${MICROS_ZLIB_IMAGE_ARGS}
                    --add-text "/etc/resolv.conf=nameserver 10.0.2.3\\n"
                    --add-text "/etc/passwd=root:x:0:0:root:/:/bin/sh\\n"
                    --add-text "/etc/shadow=root:!:0:0:99999:7:::\\n"
                    --add-text "/etc/group=root:x:0:root\\n"
                    --add-text "/etc/sudoers=# micros /etc/sudoers\\nDefaults secure_path=/sbin:/bin\\nroot ALL=(ALL:ALL) ALL\\n%wheel ALL=(ALL:ALL) ALL\\n"
                    --add-text "/etc/hostname=micros\\n"
                    --add-text "/etc/fstab=# device mountpoint fstype options dump pass\\nmfs / mfs rw 0 0\\nproc /proc proc ro 0 0\\ndevfs /dev devfs rw 0 0\\ntmpfs /run tmpfs size=64k,nosuid,nodev,noexec 0 0\\n"
                    --add-text "/etc/syslog.conf=auth,authpriv.* /var/log/auth.log\\ncron.* /var/log/cron.log\\n*.* /var/log/messages\\n"
                    --add-text "/etc/profile=export PATH=/bin:/sbin:/usr/bin\\nexport HOME=/\\nexport TERM=vt100\\n"
                    --add-file "/etc/rc=${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc"
                    --add-file "/etc/rc.conf=${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.conf"
                    --add-file "/etc/rc.shutdown=${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.shutdown"
                    --add-file "/etc/rc.d/syslogd=${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/syslogd"
                    --add-file "/etc/rc.d/crond=${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/crond"
                    --add-file "/etc/rc.d/sshd=${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/sshd"
                    --add-file "/etc/rc.d/httpd=${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/httpd"
                    --add-elf "/bin/putils=$<TARGET_FILE:micros_posix_utils>"
                    --add-elf "/bin/xutils=$<TARGET_FILE:micros_posix_ext_utils>"
                    --add-elf "/bin/butils=$<TARGET_FILE:micros_posix_base_utils>"
                    --add-elf "/bin/lutils=$<TARGET_FILE:micros_posix_lang_utils>"
                    --add-elf "/bin/dutils=$<TARGET_FILE:micros_posix_dev_utils>"
                    --add-elf "/bin/lyutils=$<TARGET_FILE:micros_posix_lex_yacc>"
                    --add-elf "/bin/nutils=$<TARGET_FILE:micros_posix_net_utils>"
                    --add-elf "/bin/tutils=$<TARGET_FILE:micros_posix_tool_utils>"
                    --add-elf "/bin/autils=$<TARGET_FILE:micros_posix_auth_utils>"
                    --add-elf "/bin/sshutils=$<TARGET_FILE:micros_posix_ssh_utils>"
                    --add-elf "/bin/dbgutils=$<TARGET_FILE:micros_posix_dbg_utils>"
                    --add-elf "/sbin/service=$<TARGET_FILE:micros_service_ctl>"
                    --add-elf "/sbin/virtio-rngd=$<TARGET_FILE:micros_virtio_rngd>"
                    --add-elf "/bin/c17=$<TARGET_FILE:micros_posix_c17>"
                    --add-elf "/lib/crt0.elf=$<TARGET_FILE:micros_ldso>"
                    --add-hardlink "/lib/ld.so=/lib/crt0.elf"
                    --add-hardlink "/bin/cc=/bin/c17"
                    --add-hardlinks "/bin/lyutils=/bin/lex,/bin/yacc"
                    --add-hardlinks "/bin/nutils=/bin/ping,/bin/host,/bin/nc,/bin/httpget,/bin/httpd,/bin/rlogind,/bin/ifconfig,/bin/netstat,/bin/certgen,/bin/arp,/bin/route,/bin/dig,/bin/ntpdate,/bin/fwctl,/bin/wg,/bin/ip"
                    --add-hardlinks "/bin/tutils=/bin/ar,/bin/nm,/bin/strings,/bin/strip,/bin/gzip,/bin/gunzip,/bin/zcat,/bin/tar,/bin/sha256sum,/bin/base64,/bin/free,/bin/reboot,/bin/poweroff,/bin/halt,/bin/top,/bin/syslogd,/bin/crond,/bin/crontab,/bin/chroot,/bin/mkfs.mfs,/bin/fsck.mfs,/bin/mkfs.vfat,/bin/mkfs.ext2,/bin/shutdown,/bin/mkswap,/bin/swapon,/bin/swapoff,/bin/hostname,/bin/unshare,/bin/nsenter,/bin/cgctl,/bin/taskset,/bin/losetup,/bin/cryptsetup"
                    --add-hardlinks "/bin/autils=/bin/login,/bin/passwd,/bin/su,/bin/sudo,/bin/visudo,/bin/useradd,/bin/userdel,/bin/groupadd"
                    --add-hardlinks "/bin/sshutils=/bin/ssh,/bin/sshd,/bin/ssh-keygen,/bin/sftp,/bin/scp"
                    --add-hardlinks "/bin/dbgutils=/bin/strace,/bin/readelf,/bin/objdump,/bin/mdb,/bin/perf,/bin/vmstat,/bin/ldd,/bin/sandbox"
                    --set-mode "/tmp=1777"
                    --set-mode "/var/tmp=1777"
                    --set-mode "/var/spool/cron/crontabs=1777"
                    --set-mode "/etc/shadow=0600"
                    --set-mode "/etc/sudoers=0440"
                    --set-mode "/etc/wireguard=0700"
                    --set-mode "/etc/rc=0755"
                    --set-mode "/etc/rc.shutdown=0755"
                    --set-mode "/etc/rc.d/syslogd=0755"
                    --set-mode "/etc/rc.d/crond=0755"
                    --set-mode "/etc/rc.d/sshd=0755"
                    --set-mode "/etc/rc.d/httpd=0755"
                    --set-mode "/bin/autils=4755"
                    --add-hardlinks "/bin/putils=/bin/mkdir,/bin/rmdir,/bin/rm,/bin/cp,/bin/mv,/bin/ln,/bin/touch,/bin/chmod,/bin/ls,/bin/cat,/bin/wc,/bin/head,/bin/tail,/bin/grep,/bin/sort,/bin/uniq,/bin/cut,/bin/tr,/bin/tee,/bin/cmp,/bin/basename,/bin/dirname,/bin/id,/bin/env,/bin/sleep,/bin/echo,/bin/pwd,/bin/true,/bin/false,/bin/uptime"
                    --add-hardlinks "/bin/xutils=/bin/sed,/bin/awk,/bin/find,/bin/xargs,/bin/diff,/bin/pax"
                    --add-hardlinks "/bin/butils=/bin/comm,/bin/join,/bin/paste,/bin/fold,/bin/split,/bin/expand,/bin/unexpand,/bin/pr,/bin/tsort,/bin/patch,/bin/cksum,/bin/od,/bin/dd,/bin/iconv,/bin/printf,/bin/expr,/bin/date,/bin/test,/bin/chown,/bin/chgrp,/bin/uname,/bin/tty,/bin/stty,/bin/nohup,/bin/nice,/bin/renice,/bin/timeout,/bin/kill,/bin/df,/bin/du,/bin/getconf,/bin/realpath,/bin/readlink,/bin/file,/bin/locale,/bin/localedef,/bin/logname,/bin/logger,/bin/mkfifo,/bin/pathchk,/bin/tabs,/bin/tput,/bin/time,/bin/who,/bin/newgrp,/bin/lp,/bin/mailx,/bin/mount,/bin/umount"
                    --add-hardlinks "/bin/lutils=/bin/ed,/bin/bc,/bin/m4,/bin/gencat,/bin/msgfmt,/bin/xgettext,/bin/gettext,/bin/ngettext"
                    --add-hardlinks "/bin/dutils=/bin/make,/bin/vi,/bin/ex"
                )
                list(APPEND MICROS_MFS_IMAGE_EXTRA_DEPENDS
                    micros_posix_utils
                    micros_posix_ext_utils
                    micros_posix_base_utils
                    micros_posix_lang_utils
                    micros_posix_dev_utils
                    micros_posix_lex_yacc
                    micros_posix_net_utils
                    micros_posix_tool_utils
                    micros_posix_auth_utils
                    micros_posix_ssh_utils
                    micros_posix_dbg_utils
                    micros_service_ctl
                    micros_virtio_rngd
                    micros_posix_c17
                    micros_ldso
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.conf"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.shutdown"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/syslogd"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/crond"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/sshd"
                    "${CMAKE_CURRENT_SOURCE_DIR}/user/rc/rc.d/httpd"
                )
                if(MICROS_BUILD_SHELL_TEST)
                    set(MICROS_OSFULL_PROBES_DIR "${CMAKE_BINARY_DIR}/osfull-probes")
                    set(MICROS_OSFULL_PROBE_BINS
                        hello dlhost fpcalc sdkapp dynapp dynapp_norp
                        m14_2 crasher sbdemo swapdemo cgdemo smpdemo blkdemo mtdemo m17mem
                    )
                    set(MICROS_OSFULL_PROBE_SHLIBS libplug.so libfplug.so libbase.so libmid.so)
                    set(MICROS_OSFULL_PROBE_DATA libcalc.a m14_2.c bigpie.gz)
                    set(MICROS_OSFULL_PROBE_OUTPUTS "${MICROS_OSFULL_PROBES_DIR}/stamp")
                    foreach(MICROS_PROBE_FILE IN LISTS MICROS_OSFULL_PROBE_BINS MICROS_OSFULL_PROBE_SHLIBS MICROS_OSFULL_PROBE_DATA)
                        list(APPEND MICROS_OSFULL_PROBE_OUTPUTS "${MICROS_OSFULL_PROBES_DIR}/${MICROS_PROBE_FILE}")
                    endforeach()
                    add_custom_command(
                        OUTPUT ${MICROS_OSFULL_PROBE_OUTPUTS}
                        COMMAND
                            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                            "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_os_full_probes.py"
                            --sysroot "${CMAKE_BINARY_DIR}/sysroot"
                            --out-dir "${MICROS_OSFULL_PROBES_DIR}"
                        DEPENDS
                            "${MICROS_SYSROOT_CC}"
                            "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_os_full_probes.py"
                        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                        VERBATIM
                    )
                    list(APPEND MICROS_MFS_IMAGE_EXTRA_ARGS
                        --add-elf "/sbin/osfulltest=$<TARGET_FILE:micros_os_full_probe>"
                        --add-dir /usr/libexec
                        --add-dir /usr/libexec/osfull
                    )
                    foreach(MICROS_PROBE_FILE IN LISTS MICROS_OSFULL_PROBE_BINS MICROS_OSFULL_PROBE_SHLIBS)
                        list(APPEND MICROS_MFS_IMAGE_EXTRA_ARGS
                            --add-file "/usr/libexec/osfull/${MICROS_PROBE_FILE}=${MICROS_OSFULL_PROBES_DIR}/${MICROS_PROBE_FILE}"
                            --set-mode "/usr/libexec/osfull/${MICROS_PROBE_FILE}=0755"
                        )
                    endforeach()
                    foreach(MICROS_PROBE_FILE IN LISTS MICROS_OSFULL_PROBE_DATA)
                        list(APPEND MICROS_MFS_IMAGE_EXTRA_ARGS
                            --add-file "/usr/libexec/osfull/${MICROS_PROBE_FILE}=${MICROS_OSFULL_PROBES_DIR}/${MICROS_PROBE_FILE}"
                        )
                    endforeach()
                    list(APPEND MICROS_MFS_IMAGE_EXTRA_DEPENDS
                        micros_os_full_probe
                        ${MICROS_OSFULL_PROBE_OUTPUTS}
                    )
                endif()
                add_custom_command(
                    OUTPUT "${MICROS_MFS_ROOT_SEED_IMAGE}"
                    COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_root_image.py"
                        --seed "${MICROS_USERLAND_SEED_IMAGE}"
                        ${MICROS_MFS_IMAGE_EXTRA_ARGS}
                        --add-hardlink "/bin/[=/bin/butils"
                        --output "${MICROS_MFS_ROOT_SEED_IMAGE}"
                    DEPENDS
                        "${MICROS_USERLAND_SEED_IMAGE}"
                        ${MICROS_MFS_IMAGE_EXTRA_DEPENDS}
                        ${MICROS_POSIX_SDK_HEADERS}
                        ${MICROS_C17_SELFHOST_SOURCES}
                        ${MICROS_ZLIB_SOURCES}
                        "${CMAKE_CURRENT_SOURCE_DIR}/include/micros/load_info.h"
                        ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_root_image.py"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    VERBATIM
                )
            else()
                add_custom_command(
                    OUTPUT "${MICROS_MFS_ROOT_SEED_IMAGE}"
                    COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_root_image.py"
                        --seed "${MICROS_USERLAND_SEED_IMAGE}"
                        ${MICROS_MFS_IMAGE_EXTRA_ARGS}
                        --output "${MICROS_MFS_ROOT_SEED_IMAGE}"
                    DEPENDS
                        "${MICROS_USERLAND_SEED_IMAGE}"
                        ${MICROS_MFS_IMAGE_EXTRA_DEPENDS}
                        ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_root_image.py"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    VERBATIM
                )
            endif()
            add_custom_target(micros_mfs_root_seed DEPENDS "${MICROS_MFS_ROOT_SEED_IMAGE}")
        endif()
    endif()
    if(MICROS_BUILD_ELF_SPAWN_TEST OR MICROS_BUILD_APPLICATION_IMAGES)
        micros_add_application(
            micros_elf_spawn_init
            micros-elf-spawn-init
            tests/qemu/elf_spawn_init.c
            tests/qemu/elf_spawn_client.c
            tests/qemu/elf_spawn_client_vfs.c
            tests/qemu/elf_spawn_request.c
            tests/qemu/elf_spawn_report.S
        )
        micros_add_application(
            micros_elf_spawn_child
            micros-elf-spawn-child
            tests/qemu/elf_spawn_child.c
            tests/qemu/elf_spawn_client.c
            tests/qemu/elf_spawn_client_vfs.c
            tests/qemu/elf_spawn_request.c
            tests/qemu/elf_spawn_report.S
        )
        target_compile_definitions(micros_elf_spawn_init PRIVATE MICROS_BUILD_ELF_SPAWN_TEST=1)
        target_compile_definitions(micros_elf_spawn_child PRIVATE MICROS_BUILD_ELF_SPAWN_TEST=1)
        set(
            MICROS_ELF_SPAWN_SEED_IMAGE
            "${CMAKE_BINARY_DIR}/applications/elf-spawn-seed.bin"
        )
        add_custom_command(
            OUTPUT "${MICROS_ELF_SPAWN_SEED_IMAGE}"
            COMMAND
                "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_elf_spawn_seed.py"
                --init-elf "$<TARGET_FILE:micros_elf_spawn_init>"
                --child-elf "$<TARGET_FILE:micros_elf_spawn_child>"
                --output "${MICROS_ELF_SPAWN_SEED_IMAGE}"
            DEPENDS
                micros_elf_spawn_init
                micros_elf_spawn_child
                ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_elf_spawn_seed.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
    endif()
    set(
        MICROS_APPLICATION_RUNTIME_FIXTURE_SOURCE
        "${CMAKE_BINARY_DIR}/generated/application_runtime_fixture.c"
    )
    add_custom_command(
        OUTPUT "${MICROS_APPLICATION_RUNTIME_FIXTURE_SOURCE}"
        COMMAND
            "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_application_runtime_fixture.py"
            --elf "$<TARGET_FILE:micros_application_runtime_probe>"
            --output "${MICROS_APPLICATION_RUNTIME_FIXTURE_SOURCE}"
        DEPENDS
            micros_application_runtime_probe
            ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_application_runtime_fixture.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_user_runtime_fixture.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/qemu/application_runtime_fixture.h"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    set_source_files_properties(
        "${MICROS_APPLICATION_RUNTIME_FIXTURE_SOURCE}"
        PROPERTIES GENERATED TRUE
    )
    if(MICROS_BUILD_APPLICATION_IMAGES)
        set(
            MICROS_APPLICATION_RUNTIME_ARTIFACT
            "${CMAKE_BINARY_DIR}/applications/micros-application-runtime-probe.runtime.elf"
        )
        set(
            MICROS_APPLICATION_SEED_IMAGE
            "${CMAKE_BINARY_DIR}/applications/application-seed.bin"
        )
        add_custom_command(
            OUTPUT "${MICROS_APPLICATION_RUNTIME_ARTIFACT}"
            COMMAND
                "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:micros_application_runtime_probe>"
                "${MICROS_APPLICATION_RUNTIME_ARTIFACT}"
            COMMAND
                "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_application_elf.py"
                --elf "$<TARGET_FILE:micros_application_runtime_probe>"
                --runtime-elf "${MICROS_APPLICATION_RUNTIME_ARTIFACT}"
            DEPENDS
                micros_application_runtime_probe
                ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        add_custom_command(
            OUTPUT "${MICROS_APPLICATION_SEED_IMAGE}"
            COMMAND
                "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_application_seed.py"
                --elf "$<TARGET_FILE:micros_application_runtime_probe>"
                --runtime-elf "${MICROS_APPLICATION_RUNTIME_ARTIFACT}"
                --output "${MICROS_APPLICATION_SEED_IMAGE}"
            DEPENDS
                micros_application_runtime_probe
                "${MICROS_APPLICATION_RUNTIME_ARTIFACT}"
                ${MICROS_APPLICATION_ELF_CHECKER_SOURCES}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_application_seed.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            VERBATIM
        )
        add_custom_target(
            build-application-images
            DEPENDS
                micros_application_runtime_probe
                micros_application_minimal_probe
                micros_elf_spawn_init
                micros_elf_spawn_child
                "${MICROS_ELF_SPAWN_SEED_IMAGE}"
                "${MICROS_APPLICATION_RUNTIME_ARTIFACT}"
                "${MICROS_APPLICATION_SEED_IMAGE}"
                micros_init
                micros_shell
                micros_echo
                micros_cat
                micros_ls
                micros_ps
                "${MICROS_USERLAND_SEED_IMAGE}"
        )
    endif()
endif()

if(MICROS_BUILD_USER_RUNTIME_TEST)
    add_executable(
        micros_user_runtime_service
        lib/runtime/memory.c
        lib/runtime/memory_symbols.c
        lib/runtime/raw_syscall.S
        lib/runtime/runtime.c
        lib/runtime/start.S
        tests/qemu/user_runtime_probe.S
        ${MICROS_USER_RUNTIME_SERVICE_TEST_SOURCES}
    )
    set_target_properties(
        micros_user_runtime_service
        PROPERTIES
            OUTPUT_NAME micros-user-runtime-service
            SUFFIX ".elf"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/user-runtime"
            LINK_DEPENDS
                "${MICROS_USER_LINKER_SCRIPT};${MICROS_USER_ELF_CHECKER_SOURCES}"
    )
    target_include_directories(
        micros_user_runtime_service
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    target_compile_features(
        micros_user_runtime_service
        PRIVATE
            c_std_17
    )
    target_compile_options(
        micros_user_runtime_service
        PRIVATE
            ${MICROS_RISCV_ARCH_FLAGS}
            -mcmodel=medany
            -msmall-data-limit=0
            -mno-save-restore
            -ffunction-sections
            -fdata-sections
            -g0
            "$<$<COMPILE_LANGUAGE:C>:-std=c17;-ffreestanding;-fno-builtin;-fno-common;-fno-pic;-fno-pie;-fno-stack-protector;-fno-unwind-tables;-fno-asynchronous-unwind-tables>"
            "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Werror;-Wpedantic;-Wmissing-prototypes;-Wstrict-prototypes>"
    )
    target_link_options(
        micros_user_runtime_service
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
            "-Wl,-Map,${CMAKE_BINARY_DIR}/user-runtime/micros-user-runtime-service.map"
    )
    add_custom_command(
        TARGET micros_user_runtime_service
        POST_BUILD
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
            --elf
            "$<TARGET_FILE:micros_user_runtime_service>"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    set(
        MICROS_USER_RUNTIME_FIXTURE_SOURCE
        "${CMAKE_BINARY_DIR}/generated/user_runtime_fixture.c"
    )
    add_custom_command(
        OUTPUT "${MICROS_USER_RUNTIME_FIXTURE_SOURCE}"
        COMMAND
            "${MICROS_PYTHON}"
            ${MICROS_PYTHON_ARGS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_user_runtime_fixture.py"
            --elf
            "$<TARGET_FILE:micros_user_runtime_service>"
            --output
            "${MICROS_USER_RUNTIME_FIXTURE_SOURCE}"
        DEPENDS
            micros_user_runtime_service
            ${MICROS_USER_ELF_CHECKER_SOURCES}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_user_runtime_fixture.py"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
    )
    set_source_files_properties(
        "${MICROS_USER_RUNTIME_FIXTURE_SOURCE}"
        PROPERTIES GENERATED TRUE
    )
endif()
