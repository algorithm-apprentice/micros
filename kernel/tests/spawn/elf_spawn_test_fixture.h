#ifndef KERNEL_ELF_SPAWN_TEST_FIXTURE_H
#define KERNEL_ELF_SPAWN_TEST_FIXTURE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"
#include "micros/bootstrap.h"
#include "tests/qemu/elf_spawn_protocol.h"

enum elf_spawn_service_object_index {
    ELF_SPAWN_OBJECT_VM_CONTEXT = 0,
    ELF_SPAWN_OBJECT_PM_CONTEXT,
    ELF_SPAWN_OBJECT_TTY_STATE,
    ELF_SPAWN_OBJECT_TTY_UART,
    ELF_SPAWN_OBJECT_RAMFS_STATE,
    ELF_SPAWN_OBJECT_VFS_STATE,
    ELF_SPAWN_OBJECT_COUNT,
};

struct elf_spawn_service_object {
    uint32_t service_id;
    uint32_t reserved;
    uint64_t address;
    uint64_t size;
};

extern const struct bootstrap_image
    elf_spawn_test_images[ELF_SPAWN_SERVICE_COUNT];
extern const struct micros_bootstrap_manifest elf_spawn_test_manifest;
extern const struct elf_spawn_service_object
    elf_spawn_test_objects[ELF_SPAWN_OBJECT_COUNT];
extern const uint64_t elf_spawn_report_addresses[2];

#endif
