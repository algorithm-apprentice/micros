#ifndef KERNEL_ADDRESS_SPACE_H
#define KERNEL_ADDRESS_SPACE_H

#include <stdbool.h>
#include <stdint.h>

struct micros_trap_frame;

enum kernel_address_space_error {
    KERNEL_ADDRESS_SPACE_OK = 0,
    KERNEL_ADDRESS_SPACE_ERROR_ALREADY_INITIALIZED,
    KERNEL_ADDRESS_SPACE_ERROR_INTERRUPTS_ENABLED,
    KERNEL_ADDRESS_SPACE_ERROR_LINKER_LAYOUT,
    KERNEL_ADDRESS_SPACE_ERROR_ALLOCATOR_STATE,
    KERNEL_ADDRESS_SPACE_ERROR_ALLOCATION,
    KERNEL_ADDRESS_SPACE_ERROR_CAPACITY,
    KERNEL_ADDRESS_SPACE_ERROR_RANGE,
    KERNEL_ADDRESS_SPACE_ERROR_PTE,
    KERNEL_ADDRESS_SPACE_ERROR_CONFLICT,
    KERNEL_ADDRESS_SPACE_ERROR_INVARIANT,
    KERNEL_ADDRESS_SPACE_ERROR_SATP,
};

struct kernel_address_space_report {
    uint64_t root_physical_address;
    uint64_t table_count;
};

enum kernel_address_space_error
kernel_address_space_initialize(void);

const struct kernel_address_space_report *
kernel_address_space_report(void);

#ifdef MICROS_BUILD_MMU_TEST
enum micros_mmu_test_trap_result {
    MICROS_MMU_TEST_TRAP_INACTIVE = 0,
    MICROS_MMU_TEST_TRAP_HANDLED,
    MICROS_MMU_TEST_TRAP_MISMATCH,
};

bool kernel_address_space_run_self_test(void);

enum micros_mmu_test_trap_result
kernel_address_space_handle_test_trap(
    struct micros_trap_frame *frame
);
#endif

#endif
