#ifndef MICROS_TESTS_QEMU_ELF_SPAWN_RESOURCES_H
#define MICROS_TESTS_QEMU_ELF_SPAWN_RESOURCES_H

#include <stdbool.h>
#include <stddef.h>

#include "kernel/pm/pm_control_core.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/frame_ownership.h"
#include "micros/grant.h"
#include "micros/init_shell_bootstrap.h"
#include "servers/pm/pm_coordinator.h"
#include "servers/ramfs/ramfs_core.h"
#include "servers/tty/tty_service_core.h"
#include "servers/tty/tty_uart.h"
#include "servers/vfs/vfs_core.h"
#include "servers/vm/vm_core.h"
#include "tests/qemu/elf_spawn_protocol.h"

enum {
    /*
     * Bootstrap services (such as VM with the 128 MiB pool store) may span
     * more than one 2 MiB Sv39 L0 image region (> 4 page tables per service).
     */
    ELF_SPAWN_EXTRA_SERVICE_TABLES = 8,
    ELF_SPAWN_TABLE_CAPACITY =
#ifdef MICROS_BUILD_SHELL_TEST
        (INIT_SHELL_SERVICE_COUNT + 1) * VM_LOAD_PAGE_TABLE_FRAME_COUNT
            + ELF_SPAWN_EXTRA_SERVICE_TABLES,
#else
        (ELF_SPAWN_SERVICE_COUNT + 1) * VM_LOAD_PAGE_TABLE_FRAME_COUNT
            + ELF_SPAWN_EXTRA_SERVICE_TABLES,
#endif
};

struct elf_spawn_page_table {
    uint64_t physical_address;
    uint64_t entries[FRAME_SIZE / sizeof(uint64_t)];
};

struct elf_spawn_kernel_resources {
    struct kernel_objects objects;
    struct endpoint_registry endpoints;
    struct grant_registry grants;
    struct frame_allocator allocator;
    struct frame_ownership ownership;
    struct vm_handoff_state vm;
    struct pm_control_state pm;
    uint32_t table_count;
    uint32_t reserved;
    struct elf_spawn_page_table tables[ELF_SPAWN_TABLE_CAPACITY];
};

struct elf_spawn_service_resources {
    struct pm_table pm;
    struct pm_coordinator coordinator;
    struct vm_state vm;
    struct micros_vm_boot_info boot_info;
    struct vfs_state vfs;
    struct ramfs_state ramfs;
    struct tty_service_state tty;
    struct tty_uart_state uart;
};

struct elf_spawn_resources {
    struct elf_spawn_kernel_resources kernel;
    struct elf_spawn_service_resources services;
};

bool elf_spawn_resource_bytes_equal(
    const void *left, const void *right, size_t size
);
void elf_spawn_resource_copy(void *destination, const void *source, size_t size);
uint32_t elf_spawn_kernel_resource_diff_mask(
    const struct elf_spawn_kernel_resources *baseline,
    const struct elf_spawn_kernel_resources *current
);
bool elf_spawn_same_kernel_resources(
    const struct elf_spawn_kernel_resources *baseline,
    const struct elf_spawn_kernel_resources *current
);
bool elf_spawn_same_service_resources(
    const struct elf_spawn_service_resources *baseline,
    const struct elf_spawn_service_resources *current
);
#ifdef MICROS_BUILD_SHELL_TEST
bool shell_same_service_resources(
    const struct elf_spawn_service_resources *baseline,
    const struct elf_spawn_service_resources *current
);
#endif

#endif
