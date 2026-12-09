cmake_minimum_required(VERSION 3.25)

project(micros VERSION 0.1.0 LANGUAGES C)

option(MICROS_BUILD_HOST_TESTS "Build native host tests" OFF)
option(MICROS_BUILD_PANIC_TEST "Build the intentional panic image" OFF)
option(MICROS_BUILD_TRAP_TEST "Build the trap recovery test image" OFF)
option(MICROS_BUILD_TIMER_TEST "Build the timer interrupt test image" OFF)
option(
    MICROS_BUILD_UART_CONSOLE_TEST
    "Build the UART console ownership handoff test image"
    OFF
)
option(
    MICROS_BUILD_FRAME_ALLOCATOR_TEST
    "Build the bootstrap frame allocator test image"
    OFF
)
option(
    MICROS_BUILD_TRAP_PANIC_TEST
    "Build the unexpected-trap panic test image"
    OFF
)
option(MICROS_BUILD_MMU_TEST "Build the Sv39 MMU test image" OFF)
option(
    MICROS_BUILD_OBJECT_MODEL_TEST
    "Build the kernel object model test image"
    OFF
)
option(
    MICROS_BUILD_ENDPOINT_TEST
    "Build the endpoint and privilege-profile test image"
    OFF
)
option(
    MICROS_BUILD_GRANT_TEST
    "Build the checked direct-grant copy test image"
    OFF
)
option(
    MICROS_BUILD_IPC_TEST
    "Build the blocking IPC acceptance test image"
    OFF
)
option(
    MICROS_BUILD_IPC_ECALL_CORE_TEST
    "Build the production IPC ecall core test image"
    OFF
)
option(
    MICROS_BUILD_IPC_SYSCALL_TEST
    "Build the complete IPC syscall acceptance test image"
    OFF
)
option(
    MICROS_BUILD_IPC_SYSCALL_PANIC_TEST
    "Build the invalid IPC return-buffer panic image"
    OFF
)
option(
    MICROS_BUILD_GRANT_SYSCALL_TEST
    "Build the unified grant syscall acceptance image"
    OFF
)
option(
    MICROS_BUILD_USER_RUNTIME_TEST
    "Build the freestanding user-service runtime acceptance image"
    OFF
)
option(
    MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST
    "Build the static bootstrap launcher acceptance image"
    OFF
)
option(
    MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST
    "Build the bootstrap readiness-timeout panic image"
    OFF
)
option(
    MICROS_BUILD_BOOTSTRAP_MANIFEST_PANIC_TEST
    "Build the malformed bootstrap manifest panic image"
    OFF
)
option(
    MICROS_BUILD_VM_HANDOFF_TEST
    "Build the static VM handoff integration image"
    OFF
)
option(
    MICROS_BUILD_PM_SERVICE_TEST
    "Build the real PM service integration image"
    OFF
)
option(
    MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST
    "Build the VM scratch preemption and stale-translation image"
    OFF
)
option(
    MICROS_BUILD_TTY_SERVICE_TEST
    "Build the real TTY service integration image"
    OFF
)
option(
    MICROS_BUILD_TTY_SERVICE_IMAGE
    "Build the standalone real TTY service ELF"
    OFF
)
option(
    MICROS_BUILD_RAMFS_SERVICE_IMAGE
    "Build the standalone real RAMFS service ELF"
    OFF
)
option(
    MICROS_BUILD_VFS_SERVICE_IMAGE
    "Build the standalone real VFS service ELF"
    OFF
)
option(
    MICROS_BUILD_DS_SERVICE_IMAGE
    "Build the standalone real DS service ELF"
    OFF
)
option(
    MICROS_BUILD_DS_SERVICE_TEST
    "Build the real DS service integration image"
    OFF
)
option(
    MICROS_BUILD_SCHED_SERVICE_IMAGE
    "Build the standalone real SCHED service ELF"
    OFF
)
option(
    MICROS_BUILD_SCHED_SERVICE_TEST
    "Build the real SCHED policy server integration image"
    OFF
)
option(
    MICROS_BUILD_RS_SERVICE_IMAGE
    "Build the standalone real RS service ELF"
    OFF
)
option(
    MICROS_BUILD_RS_SERVICE_TEST
    "Build the real RS lifecycle and recovery integration image"
    OFF
)
option(
    MICROS_BUILD_BLK_SERVICE_IMAGE
    "Build the standalone real BLK VirtIO block service ELF"
    OFF
)
option(
    MICROS_BUILD_BLK_SERVICE_TEST
    "Build the real two-boot VirtIO-blk persistence integration image"
    OFF
)
option(
    MICROS_BUILD_IRQ_ROUTING_TEST
    "Build the real dynamic IRQ routing and shared interrupt integration image"
    OFF
)
option(
    MICROS_BUILD_IPC_ASYNC_TEST
    "Build the real asynchronous and nonblocking IPC integration image"
    OFF
)
option(
    MICROS_BUILD_IPC_FILTER_TEST
    "Build the real receiver-owned IPC filter and timed receive integration image"
    OFF
)
option(
    MICROS_BUILD_GRANT_EXT_TEST
    "Build the real delegated, wildcard, fault-marked, and vectored grant integration image"
    OFF
)
option(MICROS_BUILD_MFS_SERVICE_IMAGE "Build the standalone MFS service ELF" OFF)
option(MICROS_BUILD_MFS_SERVICE_TEST "Build the MFS dirty-recovery integration image" OFF)
option(MICROS_BUILD_MFS_ROOT "Boot init and shell from a persistent MFS root" OFF)
option(MICROS_BUILD_VM_FAULT_TEST "Build the dynamic VM and user page-fault integration image" OFF)
option(MICROS_BUILD_VFS_POSIX_TEST "Build the VFS descriptor and pipe integration image" OFF)
option(MICROS_BUILD_EXEC_TEST "Build the transactional exec integration image" OFF)
option(MICROS_BUILD_FORK_TEST "Build the copy-on-write fork integration image" OFF)
option(MICROS_BUILD_SIGNALS_TEST "Build the POSIX signals integration image" OFF)
option(MICROS_BUILD_JOB_CONTROL_TEST "Build the POSIX job control integration image" OFF)
option(MICROS_BUILD_CREDENTIALS_TEST "Build the POSIX credentials and permissions integration image" OFF)
option(MICROS_BUILD_TIMERS_TEST "Build the POSIX clocks, sleeps, and timers integration image" OFF)
option(MICROS_BUILD_TERMIOS_TEST "Build the POSIX terminal integration image" OFF)
option(MICROS_BUILD_PTHREAD_TEST "Build the POSIX threads integration image" OFF)
option(MICROS_BUILD_SOCKETS_TEST "Build the POSIX sockets and networking integration image" OFF)
option(MICROS_BUILD_PTRACE_COREDUMP_TEST "Build the ptrace, rusage, and ELF core-dump integration image" OFF)
option(MICROS_BUILD_SHUTDOWN_TEST "Build the production shutdown and live cold-reboot integration image" OFF)
option(MICROS_BUILD_SYSINFO_TEST "Build the runnable-load accounting and system-wide inspection integration image" OFF)
option(MICROS_BUILD_POSIX_LIBC_TEST "Build the public POSIX headers and libc integration image" OFF)
option(MICROS_BUILD_POSIX_SHELL_TEST "Build the POSIX shell language integration image" OFF)
option(MICROS_BUILD_POSIX_UTILS_TEST "Build the mandatory POSIX utilities integration image" OFF)
option(MICROS_BUILD_POSIX_EXT_UTILS_TEST "Build the specialized POSIX utilities integration image" OFF)
option(MICROS_BUILD_POSIX_CONFORMANCE_TEST "Build the unchanged POSIX.1-2024 conformance workload integration image" OFF)
option(MICROS_BUILD_DLFCN_TEST "Build the POSIX dynamic linker (<dlfcn.h>) integration image" OFF)
option(MICROS_BUILD_MATH_TEST "Build the POSIX math, fenv, and soft-float integration image" OFF)
option(
    MICROS_BUILD_RAMFS_SERVICE_TEST
    "Build the real RAMFS service integration image"
    OFF
)
option(
    MICROS_BUILD_VFS_SERVICE_TEST
    "Build the real VFS service integration image"
    OFF
)
option(
    MICROS_BUILD_ELF_SPAWN_TEST
    "Build the production ELF spawn and resource-baseline integration image"
    OFF
)
option(
    MICROS_BUILD_SHELL_TEST
    "Build the production init and shell end-to-end image"
    OFF
)
option(
    MICROS_BUILD_VM_READY_EARLY_TEST
    "Build the early VM readiness role-gate panic image"
    OFF
)
option(
    MICROS_BUILD_VM_SELF_FAULT_TEST
    "Build the running-bootstrap VM self-fault image"
    OFF
)
option(
    MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST
    "Build the sealed-bootstrap VM self-fault image"
    OFF
)
option(
    MICROS_BUILD_NESTED_TRAP_TEST
    "Build the per-hart nested trap test image"
    OFF
)
option(
    MICROS_BUILD_FRAME_OWNERSHIP_TEST
    "Build the typed frame ownership test image"
    OFF
)
option(
    MICROS_BUILD_USER_ADDRESS_SPACE_TEST
    "Build the generation-safe user address-space test image"
    OFF
)
option(
    MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST
    "Build the post-handoff wired address-space test image"
    OFF
)
option(
    MICROS_BUILD_USER_EXECUTION_TEST
    "Build the user execution-context and U-mode entry test image"
    OFF
)
option(
    MICROS_BUILD_SCHEDULER_TEST
    "Build the MINIX-baseline scheduler test image"
    OFF
)
option(
    MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST
    "Build the invalid outgoing scheduler context panic image"
    OFF
)
option(
    MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST
    "Build the invalid selected scheduler context panic image"
    OFF
)
option(MICROS_BUILD_APPLICATION_IMAGES "Build checked standalone application images and seed" OFF)
option(MICROS_ENABLE_SANITIZERS "Enable host-test sanitizers" ON)

set(
    MICROS_TARGET_TEST_OPTIONS
    MICROS_BUILD_PANIC_TEST
    MICROS_BUILD_TRAP_TEST
    MICROS_BUILD_TIMER_TEST
    MICROS_BUILD_UART_CONSOLE_TEST
    MICROS_BUILD_FRAME_ALLOCATOR_TEST
    MICROS_BUILD_TRAP_PANIC_TEST
    MICROS_BUILD_MMU_TEST
    MICROS_BUILD_OBJECT_MODEL_TEST
    MICROS_BUILD_ENDPOINT_TEST
    MICROS_BUILD_GRANT_TEST
    MICROS_BUILD_IPC_TEST
    MICROS_BUILD_IPC_ECALL_CORE_TEST
    MICROS_BUILD_IPC_SYSCALL_TEST
    MICROS_BUILD_IPC_SYSCALL_PANIC_TEST
    MICROS_BUILD_GRANT_SYSCALL_TEST
    MICROS_BUILD_USER_RUNTIME_TEST
    MICROS_BUILD_BOOTSTRAP_LAUNCHER_TEST
    MICROS_BUILD_BOOTSTRAP_READY_TIMEOUT_TEST
    MICROS_BUILD_BOOTSTRAP_MANIFEST_PANIC_TEST
    MICROS_BUILD_VM_HANDOFF_TEST
    MICROS_BUILD_PM_SERVICE_TEST
    MICROS_BUILD_VM_SCRATCH_PREEMPTION_TEST
    MICROS_BUILD_TTY_SERVICE_TEST
    MICROS_BUILD_TTY_SERVICE_IMAGE
    MICROS_BUILD_RAMFS_SERVICE_IMAGE
    MICROS_BUILD_VFS_SERVICE_IMAGE
    MICROS_BUILD_DS_SERVICE_IMAGE
    MICROS_BUILD_DS_SERVICE_TEST
    MICROS_BUILD_SCHED_SERVICE_IMAGE
    MICROS_BUILD_SCHED_SERVICE_TEST
    MICROS_BUILD_RS_SERVICE_IMAGE
    MICROS_BUILD_RS_SERVICE_TEST
    MICROS_BUILD_BLK_SERVICE_IMAGE
    MICROS_BUILD_BLK_SERVICE_TEST
    MICROS_BUILD_IRQ_ROUTING_TEST
    MICROS_BUILD_IPC_ASYNC_TEST
    MICROS_BUILD_IPC_FILTER_TEST
    MICROS_BUILD_GRANT_EXT_TEST
    MICROS_BUILD_MFS_SERVICE_IMAGE
    MICROS_BUILD_MFS_SERVICE_TEST
    MICROS_BUILD_RAMFS_SERVICE_TEST
    MICROS_BUILD_VFS_SERVICE_TEST
    MICROS_BUILD_ELF_SPAWN_TEST
    MICROS_BUILD_SHELL_TEST
    MICROS_BUILD_VM_READY_EARLY_TEST
    MICROS_BUILD_VM_SELF_FAULT_TEST
    MICROS_BUILD_VM_SELF_FAULT_SEALED_TEST
    MICROS_BUILD_NESTED_TRAP_TEST
    MICROS_BUILD_FRAME_OWNERSHIP_TEST
    MICROS_BUILD_USER_ADDRESS_SPACE_TEST
    MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST
    MICROS_BUILD_USER_EXECUTION_TEST
    MICROS_BUILD_SCHEDULER_TEST
    MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST
    MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST
)
set(MICROS_TARGET_TEST_COUNT 0)
foreach(option_name IN LISTS MICROS_TARGET_TEST_OPTIONS)
    if(${option_name})
        math(EXPR MICROS_TARGET_TEST_COUNT "${MICROS_TARGET_TEST_COUNT} + 1")
    endif()
endforeach()
if(MICROS_TARGET_TEST_COUNT GREATER 1)
    message(FATAL_ERROR "Select at most one target test image")
endif()
if(MICROS_BUILD_MFS_ROOT AND MICROS_TARGET_TEST_COUNT GREATER 0 AND NOT MICROS_BUILD_SHELL_TEST)
    message(FATAL_ERROR "The MFS root may only be combined with the shell test")
endif()
if(MICROS_BUILD_VM_FAULT_TEST AND MICROS_TARGET_TEST_COUNT GREATER 0 AND NOT MICROS_BUILD_SHELL_TEST)
    message(FATAL_ERROR "The VM fault test may only be combined with the shell test")
endif()
if(MICROS_BUILD_VFS_POSIX_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The VFS POSIX probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_EXEC_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The exec probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_FORK_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The fork probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_SIGNALS_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The signals probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_JOB_CONTROL_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The job control probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_CREDENTIALS_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The credentials probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_TIMERS_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The timers probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_POSIX_LIBC_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX libc probe requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_POSIX_SHELL_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX shell test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_POSIX_UTILS_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX utilities test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_POSIX_EXT_UTILS_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The specialized POSIX utilities test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_POSIX_CONFORMANCE_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX conformance workload test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_DLFCN_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX dynamic linker test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_MATH_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST))
    message(FATAL_ERROR "The POSIX math/fenv test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST)
    set(MICROS_BUILD_INIT_SHELL ON)
endif()
if(MICROS_BUILD_TERMIOS_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX terminal test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_PTHREAD_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX threads test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_SOCKETS_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The POSIX sockets test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_PTRACE_COREDUMP_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The ptrace/rusage/coredump test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_SHUTDOWN_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SYSINFO_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The production shutdown test requires the RAMFS shell test image")
endif()
if(MICROS_BUILD_SYSINFO_TEST AND (NOT MICROS_BUILD_SHELL_TEST OR MICROS_BUILD_MFS_ROOT OR MICROS_BUILD_VM_FAULT_TEST OR MICROS_BUILD_VFS_POSIX_TEST OR MICROS_BUILD_EXEC_TEST OR MICROS_BUILD_FORK_TEST OR MICROS_BUILD_SIGNALS_TEST OR MICROS_BUILD_JOB_CONTROL_TEST OR MICROS_BUILD_CREDENTIALS_TEST OR MICROS_BUILD_TIMERS_TEST OR MICROS_BUILD_TERMIOS_TEST OR MICROS_BUILD_PTHREAD_TEST OR MICROS_BUILD_SOCKETS_TEST OR MICROS_BUILD_PTRACE_COREDUMP_TEST OR MICROS_BUILD_SHUTDOWN_TEST OR MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST OR MICROS_BUILD_POSIX_EXT_UTILS_TEST OR MICROS_BUILD_POSIX_CONFORMANCE_TEST OR MICROS_BUILD_DLFCN_TEST OR MICROS_BUILD_MATH_TEST))
    message(FATAL_ERROR "The load accounting and system inspection test requires the RAMFS shell test image")
endif()

set(MICROS_PYTHON_ARGS -E -S -B)
set(_MICROS_PYTHON_CANDIDATE "")

if(DEFINED CACHE{MICROS_PYTHON})
    get_property(
        _MICROS_PYTHON_CANDIDATE
        CACHE MICROS_PYTHON
        PROPERTY VALUE
    )
    if(_MICROS_PYTHON_CANDIDATE STREQUAL "")
        message(FATAL_ERROR "Explicit MICROS_PYTHON cache entry is empty")
    endif()
elseif(DEFINED ENV{MICROS_PYTHON})
    set(_MICROS_PYTHON_CANDIDATE "$ENV{MICROS_PYTHON}")
    if(_MICROS_PYTHON_CANDIDATE STREQUAL "")
        message(FATAL_ERROR "Explicit MICROS_PYTHON environment entry is empty")
    endif()
elseif(DEFINED ENV{MICROS_PYTHON_ROOT})
    if("$ENV{MICROS_PYTHON_ROOT}" STREQUAL "")
        message(FATAL_ERROR "Explicit MICROS_PYTHON_ROOT is empty")
    endif()
    set(
        _MICROS_PYTHON_CANDIDATE
        "$ENV{MICROS_PYTHON_ROOT}/bin/python3.15"
    )
elseif(CMAKE_HOST_APPLE)
    find_program(_MICROS_BREW NAMES brew NO_CACHE)
    if(_MICROS_BREW)
        execute_process(
            COMMAND "${_MICROS_BREW}" --prefix python@3.15
            RESULT_VARIABLE _MICROS_BREW_RESULT
            OUTPUT_VARIABLE _MICROS_BREW_PYTHON_ROOT
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(
            _MICROS_BREW_RESULT EQUAL 0
            AND NOT _MICROS_BREW_PYTHON_ROOT STREQUAL ""
        )
            set(
                _MICROS_PYTHON_CANDIDATE
                "${_MICROS_BREW_PYTHON_ROOT}/bin/python3.15"
            )
        endif()
    endif()
endif()

if(_MICROS_PYTHON_CANDIDATE STREQUAL "")
    find_program(
        _MICROS_PATH_PYTHON
        NAMES python3.15
        NO_CACHE
    )
    set(_MICROS_PYTHON_CANDIDATE "${_MICROS_PATH_PYTHON}")
endif()
if(
    NOT _MICROS_PYTHON_CANDIDATE
    OR NOT IS_ABSOLUTE "${_MICROS_PYTHON_CANDIDATE}"
    OR NOT EXISTS "${_MICROS_PYTHON_CANDIDATE}"
    OR IS_DIRECTORY "${_MICROS_PYTHON_CANDIDATE}"
)
    message(FATAL_ERROR "CPython 3.15 executable cannot be resolved")
endif()
if(
    DEFINED ENV{__PYVENV_LAUNCHER__}
    AND NOT "$ENV{__PYVENV_LAUNCHER__}" STREQUAL ""
)
    message(FATAL_ERROR "__PYVENV_LAUNCHER__ is unsupported")
endif()

set(
    MICROS_PYTHON
    "${_MICROS_PYTHON_CANDIDATE}"
    CACHE FILEPATH
    "Exact CPython 3.15 host-automation executable"
    FORCE
)
string(
    RANDOM
    LENGTH 32
    ALPHABET 0123456789abcdef
    _MICROS_PYTHON_CHALLENGE
)
execute_process(
    COMMAND
        "${MICROS_PYTHON}"
        ${MICROS_PYTHON_ARGS}
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/python_host_runtime.py"
        --selected "${MICROS_PYTHON}"
        --challenge "${_MICROS_PYTHON_CHALLENGE}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    RESULT_VARIABLE MICROS_PYTHON_RESULT
    OUTPUT_VARIABLE MICROS_PYTHON_OUTPUT
    ERROR_VARIABLE MICROS_PYTHON_ERROR
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT MICROS_PYTHON_RESULT EQUAL 0)
    message(
        FATAL_ERROR
        "Unsupported MICROS_PYTHON:\n${MICROS_PYTHON_OUTPUT}${MICROS_PYTHON_ERROR}"
    )
endif()
set(
    _MICROS_PYTHON_EXPECTED_CHALLENGE
    "{\"challenge\":\"${_MICROS_PYTHON_CHALLENGE}\",\"status\":\"validated\"}"
)
if(NOT MICROS_PYTHON_OUTPUT STREQUAL _MICROS_PYTHON_EXPECTED_CHALLENGE)
    message(
        FATAL_ERROR
        "Unsupported MICROS_PYTHON: runtime validation challenge failed"
    )
endif()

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
    servers/vfs/vfs_namespace.c
    servers/vfs/vfs_io.c
    servers/vfs/vfs_descriptor.c
    servers/vfs/vfs_flock.c
    servers/vfs/vfs_poll.c
    servers/vfs/vfs_socket.c
    servers/vfs/vfs_socket_io.c
    servers/vfs/vfs_pipe.c
    servers/vfs/vfs_console.c
    servers/vfs/vfs_tty_ioctl.c
    servers/vfs/vfs_pty.c
    servers/vfs/vfs_pty_io.c
    lib/tty/tty_ldisc.c
    servers/vfs/vfs_cred.c
    servers/vfs/vfs_process.c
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
    servers/pm/pm_coordinator_ptrace.c
    servers/pm/pm_coordinator_shutdown.c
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
    kernel/tests/scheduler/scheduler_test_support.c
)

set(
    MICROS_BLK_RUNTIME_SOURCES
    kernel/blk/virtio_blk_mmio.c
    kernel/blk/blk_control_core.c
    kernel/blk/blk_control_syscall.c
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

if(MICROS_BUILD_HOST_TESTS)
    enable_testing()

    add_executable(
        fdt_test
        kernel/platform/fdt.c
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
        kernel/grant/grant_abi.c
        kernel/grant/grant_copy_core.c
        lib/runtime/memory.c
        kernel/grant/grant_syscall_core.c
        kernel/memory/sv39.c
        ${MICROS_USER_ADDRESS_SPACE_CORE_SOURCES}
        kernel/ipc/ipc_abi.c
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
        ${MICROS_BOOTSTRAP_MANIFEST_SOURCES}
        ${MICROS_BOOTSTRAP_MANIFEST_HOST_TEST_SOURCES}
    )
    add_executable(
        bootstrap_control_test
        lib/runtime/memory.c
        kernel/boot/bootstrap_control.c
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
        kernel/vm/vm_snapshot_transport.c
        kernel/vm/vm_snapshot_emit.c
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
        servers/ramfs/ramfs_seed.c
        ${MICROS_RAMFS_SEED_HOST_TEST_SOURCES}
    )
    add_dependencies(ramfs_seed_test ramfs_seed_image)
    add_executable(
        ramfs_test
        ${MICROS_RAMFS_CORE_SOURCES}
        servers/ramfs/ramfs_seed.c
        ${MICROS_RAMFS_HOST_TEST_SOURCES}
    )
    add_dependencies(ramfs_test ramfs_seed_image)
    add_executable(
        ramfs_model_test
        ${MICROS_RAMFS_CORE_SOURCES}
        servers/ramfs/ramfs_seed.c
        ${MICROS_RAMFS_MODEL_HOST_TEST_SOURCES}
    )
    add_dependencies(ramfs_model_test ramfs_seed_image)
    add_executable(
        vfs_test
        ${MICROS_SPAWN_REQUEST_SOURCES}
        ${MICROS_VFS_PORTABLE_SOURCES}
        ${MICROS_VFS_TEST_FIXTURE_SOURCES}
        ${MICROS_VFS_CORE_TEST_SOURCES}
        ${MICROS_VFS_SPAWN_TEST_SOURCES}
    )
    add_executable(
        vfs_model_test
        ${MICROS_SPAWN_REQUEST_SOURCES}
        ${MICROS_VFS_PORTABLE_SOURCES}
        ${MICROS_VFS_TEST_FIXTURE_SOURCES}
        ${MICROS_VFS_MODEL_TEST_SOURCES}
    )
    add_executable(
        vfs_service_test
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
        servers/tty/tty_core.c
        lib/tty/tty_ldisc.c
        servers/tty/tty_uart.c
        ${MICROS_TTY_SERVICE_CORE_SOURCES}
        tests/host/tty_service_test.c
        tests/host/tty_output_drain_test.c
        tests/qemu/tty_output_drain.c
    )
    target_compile_definitions(tty_service_test PRIVATE MICROS_TEST_TTY_OUTPUT_DRAIN=1)
    add_executable(
        tty_uart_test
        servers/tty/tty_core.c
        lib/tty/tty_ldisc.c
        servers/tty/tty_uart.c
        tests/host/tty_uart_test.c
    )
    add_executable(
        tty_model_test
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
        lib/vm/vm_keys.c
        lib/vm/vm_load_token.c
        kernel/memory/frame_allocator.c
        ${MICROS_FRAME_OWNERSHIP_SOURCES}
        kernel/tty/tty_handoff_core.c
        ${MICROS_VM_HANDOFF_CORE_SOURCES}
        ${MICROS_VM_HANDOFF_SYSCALL_SOURCES}
        ${MICROS_VM_HANDOFF_SYSCALL_HOST_TEST_SOURCES}
    )
    add_executable(
        tty_interrupt_test
        kernel/tty/tty_handoff_core.c
        kernel/tty/tty_interrupt.c
        tests/host/tty_interrupt_test.c
    )
    add_executable(
        tty_control_syscall_test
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
        tty_ldisc_test
        tests/host/tty_ldisc_test.c
        lib/tty/tty_ldisc.c
    )
    add_executable(
        posix_shell_test
        tests/host/posix_shell_test.c
        user/posix_sh/psh_arith.c
        user/posix_sh/psh_lexer.c
        user/posix_sh/psh_parse.c
        user/posix_sh/psh_expand.c
        user/posix_sh/psh_vars.c
    )
    add_executable(
        posix_utils_test
        tests/host/posix_utils_test.c
        user/posix_utils/pu_algo.c
        user/posix_utils/pu_fs.c
        user/posix_utils/pu_text.c
        user/posix_utils/pu_sys.c
    )
    add_executable(
        posix_ext_utils_test
        tests/host/posix_ext_utils_test.c
        user/posix_ext_utils/xu_common.c
        user/posix_ext_utils/xu_sed.c
        user/posix_ext_utils/xu_awk.c
        user/posix_ext_utils/xu_find.c
        user/posix_ext_utils/xu_xargs.c
        user/posix_ext_utils/xu_diff.c
        user/posix_ext_utils/xu_pax.c
    )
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
        sched_control_test
        ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
        ${MICROS_ENDPOINT_CORE_SOURCES}
        ${MICROS_SCHEDULER_CORE_SOURCES}
        kernel/scheduler/sched_control_core.c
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
        kernel/grant/grant_abi.c
        kernel/grant/grant.c
        kernel/grant/grant_ext.c
        tests/host/grant_ext_test.c
    )
    add_executable(
        blk_control_test
        ${MICROS_KERNEL_OBJECT_CORE_SOURCES}
        ${MICROS_ENDPOINT_CORE_SOURCES}
        ${MICROS_SCHEDULER_CORE_SOURCES}
        kernel/blk/virtio_blk_mmio.c
        kernel/blk/blk_control_core.c
        tests/host/blk_control_test.c
    )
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
        servers/vm/vm_region.c
        lib/vm/vm_dynamic_protocol.c
        tests/host/vm_region_test.c
    )
    add_executable(vm_dynamic_test
        servers/vm/vm_region.c
        servers/vm/vm_dynamic.c
        lib/vm/vm_dynamic_protocol.c
        tests/host/vm_dynamic_test.c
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
            tty_ldisc_test
            posix_shell_test
            posix_utils_test
            posix_ext_utils_test
            posix_conformance_workload_test
            pm_service_request_test
            init_shell_user_test
            shell_resource_test
            ds_core_test
            ds_model_test
            load_accounting_test
            sched_control_test
            sched_core_test
            sched_model_test
            rs_core_test
            rs_model_test
            irq_core_test
            ipc_async_test
            ipc_filter_test
            grant_ext_test
            blk_control_test
            blk_core_test
            blk_model_test
            mfs_core_test
            mfs_model_test
            vfs_mfs_test
            vm_file_test
            vm_region_test
            vm_dynamic_test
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
    add_test(NAME tty-ldisc COMMAND tty_ldisc_test)
    add_test(NAME posix-shell COMMAND posix_shell_test)
    add_test(NAME posix-utils COMMAND posix_utils_test)
    add_test(NAME posix-ext-utils COMMAND posix_ext_utils_test)
    add_test(NAME posix-conformance-workload COMMAND posix_conformance_workload_test)
    add_test(NAME pm-service-requests COMMAND pm_service_request_test)
    add_test(NAME init-shell-user COMMAND init_shell_user_test)
    add_test(NAME shell-resource COMMAND shell_resource_test)
    add_test(NAME ds-core COMMAND ds_core_test)
    add_test(NAME ds-model COMMAND ds_model_test)
    add_test(NAME load-accounting COMMAND load_accounting_test)
    add_test(NAME sched-control COMMAND sched_control_test)
    add_test(NAME sched-core COMMAND sched_core_test)
    add_test(NAME sched-model COMMAND sched_model_test)
    add_test(NAME rs-core COMMAND rs_core_test)
    add_test(NAME rs-model COMMAND rs_model_test)
    add_test(NAME irq-core COMMAND irq_core_test)
    add_test(NAME ipc-async COMMAND ipc_async_test)
    add_test(NAME ipc-filter COMMAND ipc_filter_test)
    add_test(NAME grant-ext COMMAND grant_ext_test)
    add_test(NAME blk-control COMMAND blk_control_test)
    add_test(NAME blk-core COMMAND blk_core_test)
    add_test(NAME blk-model COMMAND blk_model_test)
    add_test(NAME mfs-core COMMAND mfs_core_test)
    add_test(NAME mfs-model COMMAND mfs_model_test)
    add_test(NAME vfs-mfs COMMAND vfs_mfs_test)
    add_test(NAME vm-file COMMAND vm_file_test)
    add_test(NAME vm-region COMMAND vm_region_test)
    add_test(NAME vm-dynamic COMMAND vm_dynamic_test)
    set_tests_properties(mfs-model PROPERTIES LABELS slow)
    add_dependencies(
        test-unit-fast
        bounded_sort_test
        application_client_test
        posix_libc_test
        posix_sysdb_test
        posix_dlfcn_test
        posix_math_test
        tty_ldisc_test
        posix_shell_test
        posix_utils_test
        posix_ext_utils_test
        posix_conformance_workload_test
        pm_service_request_test
        init_shell_user_test
        shell_resource_test
        ds_core_test
        ds_model_test
        load_accounting_test
        sched_control_test
        sched_core_test
        sched_model_test
        rs_core_test
        rs_model_test
        irq_core_test
        ipc_async_test
        ipc_filter_test
        grant_ext_test
        blk_control_test
        blk_core_test
        blk_model_test
        mfs_core_test
        vfs_mfs_test
        vm_file_test
        vm_region_test
        vm_dynamic_test
    )
    add_dependencies(
        test-unit
        bounded_sort_test
        application_client_test
        posix_libc_test
        posix_sysdb_test
        posix_dlfcn_test
        posix_math_test
        tty_ldisc_test
        posix_shell_test
        posix_utils_test
        posix_ext_utils_test
        posix_conformance_workload_test
        pm_service_request_test
        init_shell_user_test
        shell_resource_test
        ds_core_test
        ds_model_test
        load_accounting_test
        sched_control_test
        sched_core_test
        sched_model_test
        rs_core_test
        rs_model_test
        irq_core_test
        ipc_async_test
        ipc_filter_test
        grant_ext_test
        blk_control_test
        blk_core_test
        blk_model_test
        mfs_core_test
        mfs_model_test
        vfs_mfs_test
        vm_file_test
        vm_region_test
        vm_dynamic_test
    )

    include("${CMAKE_CURRENT_SOURCE_DIR}/tests/work/WorkCounts.cmake")
    return()
endif()

if(NOT CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "micros target builds require the RISC-V toolchain file")
endif()

enable_language(ASM)

if(NOT MICROS_LD_LLD)
    message(FATAL_ERROR "MICROS_LD_LLD must name the target LLD executable")
endif()

find_program(MICROS_QEMU NAMES qemu-system-riscv64 REQUIRED)

set(MICROS_LINKER_SCRIPT
    "${CMAKE_CURRENT_SOURCE_DIR}/arch/riscv64/kernel.ld"
)
set(MICROS_USER_LINKER_SCRIPT
    "${CMAKE_CURRENT_SOURCE_DIR}/lib/runtime/user.ld"
)
set(MICROS_APPLICATION_LINKER_SCRIPT
    "${CMAKE_CURRENT_SOURCE_DIR}/lib/runtime/application.ld"
)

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
    if(_micros_app_clang_name MATCHES "clang(-[0-9]+)$")
        list(PREPEND _micros_objcopy_names "llvm-objcopy${CMAKE_MATCH_1}")
    endif()
    find_program(
        _MICROS_LLVM_OBJCOPY
        NAMES ${_micros_objcopy_names}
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
                -march=rv64imac_zicsr_zifencei
                -mabi=lp64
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
                -march=rv64imac_zicsr_zifencei
                -mabi=lp64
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
                        --discard-all
                        --wildcard
                        --strip-symbol=*
                        --keep-symbol=_start
                        --keep-symbol=__micros_*
                        --keep-symbol=micros_application_*
                        --keep-symbol=micros_runtime_raw_syscall
                        --keep-symbol=micros_init_shell_report
                        --keep-symbol=micros_bootstrap_service_config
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
            lib/posix/posix_wait.c
            lib/posix/posix_resource.c
            lib/posix/posix_ptrace.c
            lib/posix/posix_reboot.c
            lib/posix/posix_sysinfo.c
            lib/posix/posix_signal.c
            lib/posix/posix_time.c
            lib/posix/posix_termios.c
            lib/posix/posix_unistd.c
            lib/posix/posix_dirent.c
            lib/posix/posix_stdio.c
            lib/posix/posix_system.c
            lib/posix/posix_locale.c
            lib/posix/posix_sysconf.c
            lib/posix/posix_fnmatch.c
            lib/posix/posix_glob.c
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
                        --discard-all
                        --wildcard
                        --strip-symbol=*
                        --keep-symbol=_start
                        --keep-symbol=__micros_*
                        --keep-symbol=micros_application_*
                        --keep-symbol=micros_runtime_raw_syscall
                        --keep-symbol=micros_init_shell_report
                        --keep-symbol=micros_bootstrap_service_config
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
        endfunction()
        micros_add_application(
            micros_init
            init
            ${MICROS_USERLAND_APPLICATION_SOURCES}
            user/init/init.c
            user/init/init_policy.c
        )
        if(MICROS_BUILD_POSIX_SHELL_TEST OR MICROS_BUILD_POSIX_UTILS_TEST)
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
                user/posix_sh/psh_exec.c
                user/posix_sh/psh_main.c
            )
            # Keep the statically linked parser compact within the application image budget.
            set_property(SOURCE user/posix_sh/psh_arith.c user/posix_sh/psh_lexer.c
                user/posix_sh/psh_parse.c user/posix_sh/psh_expand.c
                APPEND PROPERTY COMPILE_OPTIONS -Oz)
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
        if(MICROS_BUILD_MFS_ROOT)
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
        if(MICROS_BUILD_POSIX_SHELL_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_application(micros_posix_shell_unlink rmtmp
                DISCARD_LOCAL_SYMBOLS
                ${MICROS_USERLAND_APPLICATION_SOURCES} tests/qemu/posix_shell_unlink.c)
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --posix-shell-unlink-elf "$<TARGET_FILE:micros_posix_shell_unlink>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_shell_unlink)
        endif()
        if(MICROS_BUILD_POSIX_UTILS_TEST)
            micros_discard_local_symbols(micros_init)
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
            list(APPEND MICROS_USERLAND_SEED_OPTIONS --posix-utils-elf "$<TARGET_FILE:micros_posix_utils>")
            list(APPEND MICROS_USERLAND_SEED_DEPENDENCIES micros_posix_utils)
        endif()
        if(MICROS_BUILD_POSIX_EXT_UTILS_TEST)
            micros_discard_local_symbols(micros_init)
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
        if(MICROS_BUILD_POSIX_CONFORMANCE_TEST)
            micros_discard_local_symbols(micros_init)
            micros_add_posix_application(
                micros_posix_conformance_workload
                conftest
                tests/qemu/posix_conformance_workload.c
            )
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
                -march=rv64imac_zicsr_zifencei
                -mabi=lp64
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
        if(MICROS_BUILD_POSIX_LIBC_TEST OR MICROS_BUILD_POSIX_SHELL_TEST)
            # Retain cat for exec/pipeline tests and leave room for writable fixtures.
            list(APPEND MICROS_USERLAND_BASE_OPTIONS --cat-elf "$<TARGET_FILE:micros_cat>")
            list(APPEND MICROS_USERLAND_BASE_DEPENDENCIES micros_cat)
        elseif(MICROS_BUILD_SYSINFO_TEST)
            # Retain ps for system-wide process/service inspection tests.
            list(APPEND MICROS_USERLAND_BASE_OPTIONS --ps-elf "$<TARGET_FILE:micros_ps>")
            list(APPEND MICROS_USERLAND_BASE_DEPENDENCIES micros_ps)
        elseif(NOT MICROS_BUILD_POSIX_UTILS_TEST AND NOT MICROS_BUILD_POSIX_EXT_UTILS_TEST AND NOT MICROS_BUILD_POSIX_CONFORMANCE_TEST AND NOT MICROS_BUILD_DLFCN_TEST AND NOT MICROS_BUILD_MATH_TEST AND NOT MICROS_BUILD_PTHREAD_TEST AND NOT MICROS_BUILD_SOCKETS_TEST AND NOT MICROS_BUILD_PTRACE_COREDUMP_TEST AND NOT MICROS_BUILD_SHUTDOWN_TEST)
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
            add_custom_command(
                OUTPUT "${MICROS_MFS_ROOT_SEED_IMAGE}"
                COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_root_image.py"
                    --seed "${MICROS_USERLAND_SEED_IMAGE}"
                    --output "${MICROS_MFS_ROOT_SEED_IMAGE}"
                DEPENDS
                    "${MICROS_USERLAND_SEED_IMAGE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mfs_root_image.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_ramfs_seed.py"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                VERBATIM
            )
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
            -march=rv64imac_zicsr_zifencei
            -mabi=lp64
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
            -march=rv64imac_zicsr_zifencei
            -mabi=lp64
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
                -march=rv64imac_zicsr_zifencei
                -mabi=lp64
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
                -march=rv64imac_zicsr_zifencei
                -mabi=lp64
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
                32
                --stack-page-count
                1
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
        micros_add_bootstrap_user(
            micros_vfs_service
            micros-vfs-service
            ${MICROS_SPAWN_REQUEST_SOURCES}
            ${MICROS_VFS_PORTABLE_SOURCES}
            servers/vfs/vfs_service_core.c
            servers/vfs/vfs_service.c
        )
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
                128
                --stack-page-count
                1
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
        endif()
    endif()

    if(
        MICROS_BUILD_DS_SERVICE_IMAGE
        OR MICROS_BUILD_DS_SERVICE_TEST
        OR MICROS_BUILD_SCHED_SERVICE_TEST
        OR MICROS_BUILD_RS_SERVICE_TEST
        OR MICROS_BUILD_BLK_SERVICE_TEST
        OR MICROS_BUILD_MFS_SERVICE_TEST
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

    if(MICROS_BUILD_RS_SERVICE_IMAGE OR MICROS_BUILD_RS_SERVICE_TEST)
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
            servers/blk/blk_control.c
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
                48
                --stack-page-count
                1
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
        elseif(MICROS_BUILD_MFS_SERVICE_TEST)
            target_compile_definitions(
                micros_mfs_service PRIVATE
                MICROS_MFS_CONFIGURED_CLIENT_SERVICE_ID=3
                MICROS_MFS_CONFIGURED_DS_SERVICE_ID=4
            )
        endif()
        add_custom_command(
            TARGET micros_mfs_service POST_BUILD
            COMMAND "${MICROS_PYTHON}" ${MICROS_PYTHON_ARGS}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_user_elf.py"
                --elf "$<TARGET_FILE:micros_mfs_service>" --resident-page-limit 64 --stack-page-count 1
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
                200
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
                target_sources(micros_vm_server PRIVATE
                    lib/vm/vm_file_protocol.c
                    servers/vm/vm_file.c
                    servers/vm/vm_file_runtime.c
                )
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
            set(
                MICROS_INIT_SHELL_FIXTURE_SOURCE
                "${CMAKE_BINARY_DIR}/generated/init_shell_fixture.c"
            )
            if(MICROS_BUILD_MFS_ROOT)
                set(MICROS_INIT_SHELL_ROOT_ELFS
                    --blk-elf "$<TARGET_FILE:micros_blk_service>"
                    --mfs-elf "$<TARGET_FILE:micros_mfs_service>"
                )
                set(MICROS_INIT_SHELL_ROOT_TARGETS micros_blk_service micros_mfs_service)
            else()
                set(MICROS_INIT_SHELL_ROOT_ELFS --ramfs-elf "$<TARGET_FILE:micros_ramfs_service>")
                set(MICROS_INIT_SHELL_ROOT_TARGETS micros_ramfs_service)
            endif()
            set(MICROS_INIT_SHELL_REPORT_ELF)
            set(MICROS_INIT_SHELL_REPORT_DEPENDENCIES)
            if(MICROS_BUILD_SHELL_TEST)
                set(MICROS_INIT_SHELL_REPORT_ELF --init-elf "$<TARGET_FILE:micros_init>")
                if(MICROS_BUILD_MFS_ROOT)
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
            262144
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

if(MICROS_BUILD_SHELL_TEST AND MICROS_BUILD_MFS_ROOT)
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
        -march=rv64imac_zicsr_zifencei
        -mabi=lp64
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
        -march=rv64imac_zicsr_zifencei
        -mabi=lp64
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
