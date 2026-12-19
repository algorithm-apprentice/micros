#ifndef MICROS_TESTS_QEMU_ELF_SPAWN_PROTOCOL_H
#define MICROS_TESTS_QEMU_ELF_SPAWN_PROTOCOL_H

#include <stdint.h>

enum {
    MICROS_ELF_SPAWN_SERVICE_COUNT = 6,
    ELF_SPAWN_LAUNCHER_SERVICE_ID = 1,
    ELF_SPAWN_VM_SERVICE_ID = 2,
    ELF_SPAWN_PM_SERVICE_ID = 3,
    ELF_SPAWN_TTY_SERVICE_ID = 4,
    ELF_SPAWN_RAMFS_SERVICE_ID = 5,
    ELF_SPAWN_VFS_SERVICE_ID = 6,
    ELF_SPAWN_REQUEST_BUFFER_SIZE = 1024,
    ELF_SPAWN_INIT_PID = 1,
    ELF_SPAWN_FAILED_PID = 2,
    ELF_SPAWN_CHILD_PID = 3,
    ELF_SPAWN_CHILD_EXIT_CODE = 37,
};

enum elf_spawn_report_stage {
    ELF_SPAWN_REPORT_BASELINE = 1,
    ELF_SPAWN_REPORT_ROLLBACK,
    ELF_SPAWN_REPORT_CHILD,
    ELF_SPAWN_REPORT_FINAL,
    ELF_SPAWN_REPORT_FAILURE,
};

#define ELF_SPAWN_INIT_PATH "/sbin/elf-spawn-init"
#define ELF_SPAWN_CHILD_PATH "/bin/elf-spawn-child"
#define ELF_SPAWN_DATA_PATH "/etc/elf-spawn-data"
#define ELF_SPAWN_INIT_ARGUMENT "elf-spawn-init"
#define ELF_SPAWN_CHILD_ARGUMENT "elf-spawn-child"
#define ELF_SPAWN_CHILD_SECOND_ARGUMENT "inherited"
#define ELF_SPAWN_ENVIRONMENT "MODE=elf-spawn"
#define ELF_SPAWN_DATA "micros ELF spawn fixture\n"
#define MICROS_ELF_SPAWN_READY_TIMEOUT UINT64_C(100000000)
#define ELF_SPAWN_PASS \
    "MICROS_ELF_SPAWN_TEST_PASS services=production init=dynamic " \
    "rollback=post-freeze arguments=validated descriptors=inherited " \
    "io=two-hop exit=normal wait=one-shot resources=baseline\n"

void micros_elf_spawn_report(uint64_t stage, uint64_t detail);

#endif
