#ifndef MICROS_TESTS_QEMU_INIT_SHELL_PROTOCOL_H
#define MICROS_TESTS_QEMU_INIT_SHELL_PROTOCOL_H

#include <stdint.h>

#include "micros/init_shell_bootstrap.h"

enum {
    MICROS_INIT_SHELL_REPORT_BASELINE = 1,
    MICROS_INIT_SHELL_REPORT_FINAL = 2,
    MICROS_INIT_SHELL_REPORT_FAILURE = 3,
#ifdef MICROS_BUILD_FULL_OS
    /* Full-OS shards check last_pid > baseline + strict zero-leak baseline restoration. */
    MICROS_INIT_SHELL_FINAL_PID = 0,
#elif defined(MICROS_BUILD_MFS_ROOT)
    MICROS_INIT_SHELL_FINAL_PID = 9,
    MICROS_INIT_SHELL_REPORT_FILE_CHILD = 4,
#elif defined(MICROS_BUILD_VM_FAULT_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 9,
#elif defined(MICROS_BUILD_VFS_POSIX_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 5,
#elif defined(MICROS_BUILD_EXEC_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 4,
#elif defined(MICROS_BUILD_FORK_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 8,
#elif defined(MICROS_BUILD_SIGNALS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 16,
#elif defined(MICROS_BUILD_JOB_CONTROL_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 13,
#elif defined(MICROS_BUILD_CREDENTIALS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 9,
#elif defined(MICROS_BUILD_TIMERS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 6,
#elif defined(MICROS_BUILD_TERMIOS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 11,
#elif defined(MICROS_BUILD_PTHREAD_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 5,
#elif defined(MICROS_BUILD_SOCKETS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 8,
#elif defined(MICROS_BUILD_PTRACE_COREDUMP_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 15,
#elif defined(MICROS_BUILD_SHUTDOWN_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 2,
#elif defined(MICROS_BUILD_SYSINFO_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 10,
#elif defined(MICROS_BUILD_SMP_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 13,
#elif defined(MICROS_BUILD_NET_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 4,
#elif defined(MICROS_BUILD_VIRTIO_PERIPH_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 4,
#elif defined(MICROS_BUILD_STORAGE_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 4,
#elif defined(MICROS_BUILD_POSIX_LIBC_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 15,
#elif defined(MICROS_BUILD_POSIX_SHELL_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 34,
#elif defined(MICROS_BUILD_POSIX_UTILS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 38,
#elif defined(MICROS_BUILD_POSIX_EXT_UTILS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 19,
#elif defined(MICROS_BUILD_POSIX_CONFORMANCE_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 14,
#elif defined(MICROS_BUILD_DLFCN_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 4,
#elif defined(MICROS_BUILD_MATH_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 4,
#elif defined(MICROS_BUILD_RT_SIGNALS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 14,
#elif defined(MICROS_BUILD_AIO_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 5,
#elif defined(MICROS_BUILD_POSIX_LANG_UTILS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 18,
#elif defined(MICROS_BUILD_POSIX_BASE_UTILS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 44,
#elif defined(MICROS_BUILD_POSIX_DEV_UTILS_TEST)
    MICROS_INIT_SHELL_FINAL_PID = 25,
#else
    MICROS_INIT_SHELL_FINAL_PID = 6,
#endif
};

#define MICROS_INIT_SHELL_VFS_DRAIN_TYPE UINT32_C(0x0004ff01)
#define MICROS_INIT_SHELL_READY \
    "MICROS_INIT_TEST_READY pid=1\n"
#ifdef MICROS_BUILD_FULL_OS
#define MICROS_INIT_SHELL_PASS \
    "MICROS_FULL_OS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_MFS_ROOT)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_MFS_ROOT_TEST_PASS init=production shell=foreground resources=baseline\n"
#define MICROS_INIT_SHELL_FILE_PAGES_PASS \
    "MICROS_VM_FILE_LEAVES_PASS private=distinct permissions=read-only,nx\n"
#elif defined(MICROS_BUILD_VM_FAULT_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_VM_FAULT_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_VFS_POSIX_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_VFS_POSIX_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_EXEC_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_EXEC_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_FORK_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_FORK_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_SIGNALS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_SIGNALS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_JOB_CONTROL_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_JOB_CONTROL_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_CREDENTIALS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_CREDENTIALS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_TIMERS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_TIMERS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_TERMIOS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_TERMIOS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_PTHREAD_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_PTHREAD_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_SOCKETS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_SOCKETS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_PTRACE_COREDUMP_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_PTRACE_COREDUMP_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_SHUTDOWN_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_SHUTDOWN_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_SYSINFO_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_SYSINFO_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_SMP_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_SMP_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_NET_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_NET_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_VIRTIO_PERIPH_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_VIRTIO_PERIPH_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_STORAGE_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_STORAGE_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_LIBC_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_LIBC_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_SHELL_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_SHELL_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_UTILS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_UTILS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_EXT_UTILS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_EXT_UTILS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_CONFORMANCE_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_CONFORMANCE_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_DLFCN_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_DLFCN_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_MATH_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_MATH_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_RT_SIGNALS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_RT_SIGNALS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_AIO_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_AIO_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_LANG_UTILS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_LANG_UTILS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_BASE_UTILS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_BASE_UTILS_TEST_PASS init=production shell=foreground resources=baseline\n"
#elif defined(MICROS_BUILD_POSIX_DEV_UTILS_TEST)
#define MICROS_INIT_SHELL_PASS \
    "MICROS_POSIX_DEV_UTILS_TEST_PASS init=production shell=foreground resources=baseline\n"
#else
#define MICROS_INIT_SHELL_PASS \
    "MICROS_SHELL_TEST_PASS init=production shell=foreground " \
    "commands=echo,cat,ls,ps resources=baseline\n"
#endif

void micros_init_shell_report(uint64_t stage, uint64_t detail);

#endif
