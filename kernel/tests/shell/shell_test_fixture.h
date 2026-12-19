#ifndef KERNEL_SHELL_TEST_FIXTURE_H
#define KERNEL_SHELL_TEST_FIXTURE_H

#include <stdint.h>

#include "kernel/boot/init_shell_bootstrap.h"
#include "tests/qemu/init_shell_protocol.h"

enum init_shell_service_object_index {
    INIT_SHELL_OBJECT_VM_CONTEXT = 0,
    INIT_SHELL_OBJECT_PM_CONTEXT,
    INIT_SHELL_OBJECT_TTY_STATE,
    INIT_SHELL_OBJECT_TTY_UART,
#ifdef MICROS_BUILD_MFS_ROOT
    INIT_SHELL_OBJECT_MFS_STATE,
#else
    INIT_SHELL_OBJECT_RAMFS_STATE,
#endif
    INIT_SHELL_OBJECT_VFS_STATE,
    INIT_SHELL_OBJECT_COUNT,
};

struct init_shell_service_object {
    uint32_t service_id;
    uint32_t reserved;
    uint64_t address;
    uint64_t size;
};

extern const struct init_shell_service_object
    init_shell_test_objects[INIT_SHELL_OBJECT_COUNT];
extern const uint64_t init_shell_report_address;
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
extern const uint64_t mfs_probe_report_address;
#endif

#endif
