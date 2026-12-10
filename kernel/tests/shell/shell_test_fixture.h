#ifndef MICROS_KERNEL_SHELL_TEST_FIXTURE_H
#define MICROS_KERNEL_SHELL_TEST_FIXTURE_H

#include <stdint.h>

#include "kernel/boot/init_shell_bootstrap.h"
#include "tests/qemu/init_shell_protocol.h"

enum micros_init_shell_service_object_index {
    MICROS_INIT_SHELL_OBJECT_VM_CONTEXT = 0,
    MICROS_INIT_SHELL_OBJECT_PM_CONTEXT,
    MICROS_INIT_SHELL_OBJECT_TTY_STATE,
    MICROS_INIT_SHELL_OBJECT_TTY_UART,
#ifdef MICROS_BUILD_MFS_ROOT
    MICROS_INIT_SHELL_OBJECT_MFS_STATE,
#else
    MICROS_INIT_SHELL_OBJECT_RAMFS_STATE,
#endif
    MICROS_INIT_SHELL_OBJECT_VFS_STATE,
    MICROS_INIT_SHELL_OBJECT_COUNT,
};

struct micros_init_shell_service_object {
    uint32_t service_id;
    uint32_t reserved;
    uint64_t address;
    uint64_t size;
};

extern const struct micros_init_shell_service_object
    micros_init_shell_test_objects[MICROS_INIT_SHELL_OBJECT_COUNT];
extern const uint64_t micros_init_shell_report_address;
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
extern const uint64_t micros_mfs_probe_report_address;
#endif

#endif
