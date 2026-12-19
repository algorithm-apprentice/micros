#ifndef KERNEL_USER_ADDRESS_SPACE_TEST_INTERNAL_H
#define KERNEL_USER_ADDRESS_SPACE_TEST_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/frame_allocator.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/kernel_address_space.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_objects.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

enum {
    USER_ADDRESS_SPACE_TEST_LOAD_PAGE_FAULT = 13,
    USER_ADDRESS_SPACE_TEST_TREE_FRAME_CAPACITY = 3,
    USER_ADDRESS_SPACE_TEST_USER_FRAME_CAPACITY = 4,
    USER_ADDRESS_SPACE_TEST_USER_ROOT_INDEX = 1,
};

static inline size_t user_address_space_test_root_index(uint64_t virtual_address)
{
    return (size_t)((virtual_address >> 30) & UINT64_C(0x1ff));
}

#define USER_ADDRESS_SPACE_TEST_USER_VIRTUAL_ADDRESS \
    MICROS_USER_VIRTUAL_BASE
#define USER_ADDRESS_SPACE_TEST_REUSE_VIRTUAL_ADDRESS \
    (MICROS_USER_VIRTUAL_BASE + SV39_PAGE_SIZE)
#define USER_ADDRESS_SPACE_TEST_ALIAS_VIRTUAL_ADDRESS \
    (MICROS_USER_VIRTUAL_BASE + (2 * SV39_PAGE_SIZE))
#define USER_ADDRESS_SPACE_TEST_GUARD_VIRTUAL_ADDRESS \
    (MICROS_USER_VIRTUAL_BASE + (3 * SV39_PAGE_SIZE))
#define USER_ADDRESS_SPACE_TEST_ACTIVE_VIRTUAL_ADDRESS \
    (MICROS_USER_VIRTUAL_BASE + UINT64_C(0x00400000))

struct user_address_space_test_page_table {
    uint64_t entries[SV39_TABLE_ENTRY_COUNT];
};

enum user_address_space_test_sum_fault_state {
    USER_ADDRESS_SPACE_TEST_SUM_FAULT_IDLE,
    USER_ADDRESS_SPACE_TEST_SUM_FAULT_ARMED,
    USER_ADDRESS_SPACE_TEST_SUM_FAULT_HANDLED,
};

struct user_address_space_test_context {
    struct micros_frame_ownership ownership_snapshot;
    struct micros_frame_allocator allocator_snapshot;
    struct micros_kernel_objects objects_snapshot;
    struct user_address_space_test_page_table tree_snapshots
        [USER_ADDRESS_SPACE_TEST_TREE_FRAME_CAPACITY];
    uint64_t tree_snapshot_addresses
        [USER_ADDRESS_SPACE_TEST_TREE_FRAME_CAPACITY];
    size_t tree_snapshot_count;
    unsigned char user_frame_snapshots
        [USER_ADDRESS_SPACE_TEST_USER_FRAME_CAPACITY]
        [SV39_PAGE_SIZE];
    uint64_t user_snapshot_addresses
        [USER_ADDRESS_SPACE_TEST_USER_FRAME_CAPACITY];
    size_t user_snapshot_count;
    volatile enum user_address_space_test_sum_fault_state
        sum_fault_state;
    volatile uint64_t sum_fault_virtual_address;
    const struct kernel_address_space_report *kernel_report;
    const struct micros_frame_ownership *ledger;
    struct micros_kernel_objects *objects;
    struct micros_process_handle process_one;
    struct micros_process_handle process_two;
    struct micros_process_handle replacement_process;
    struct micros_thread_handle thread;
    uint64_t baseline_free;
    uint64_t baseline_owned;
    uint64_t process_one_root;
    uint64_t process_two_root;
    uint64_t replacement_root;
    uint64_t process_one_frame;
    uint64_t process_two_frame;
    uint64_t guard_frame;
    uint64_t reused_frame;
};

void micros_user_address_space_sum_fault_trigger(
    uint64_t virtual_address
);
uint64_t micros_user_address_space_sum_load(uint64_t virtual_address);

struct user_address_space_test_context *
user_address_space_test_context(void);

bool user_address_space_test_acquire(
    struct user_address_space_test_context *context
);

void user_address_space_test_reset_fault(
    struct user_address_space_test_context *context
);

void user_address_space_test_copy_bytes(
    void *destination,
    const void *source,
    size_t size
);

bool user_address_space_test_bytes_equal(
    const void *left,
    const void *right,
    size_t size
);

struct user_address_space_test_page_table *
user_address_space_test_table_at(uint64_t physical_address);

uint64_t user_address_space_test_read_satp(void);

bool user_address_space_test_resolve_process_root(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint64_t *root
);

bool user_address_space_test_resolve_leaf_entry(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint64_t virtual_address,
    uint64_t **leaf_entry
);

bool user_address_space_test_root_matches_kernel(
    const struct user_address_space_test_context *context,
    struct micros_process_handle process,
    uint64_t *process_root
);

bool user_address_space_test_snapshot_runtime(
    struct user_address_space_test_context *context,
    struct micros_process_handle process,
    uint64_t virtual_address
);

bool user_address_space_test_snapshot_core(
    struct user_address_space_test_context *context
);

bool user_address_space_test_snapshot_matches(
    const struct user_address_space_test_context *context
);

bool user_address_space_test_page_is_zero(
    uint64_t physical_address
);

void user_address_space_test_fill_page(
    uint64_t physical_address,
    uint64_t value
);

bool user_address_space_test_frame_has_exact_owner(
    const struct micros_frame_ownership *ledger,
    uint64_t physical_address,
    enum frame_owner_kind kind,
    struct micros_process_handle process
);

bool user_address_space_test_create_roots(
    struct user_address_space_test_context *context
);

bool user_address_space_test_last_page_lifecycle(
    struct user_address_space_test_context *context
);

bool user_address_space_test_destroy_and_reuse(
    struct user_address_space_test_context *context
);

bool user_address_space_test_enter_handoff(
    struct user_address_space_test_context *context
);

bool user_address_space_test_post_handoff_revocation(
    struct user_address_space_test_context *context
);

bool user_address_space_test_finish_lifecycle(
    struct user_address_space_test_context *context
);

bool user_address_space_test_mapping_rejections(
    struct user_address_space_test_context *context
);

bool user_address_space_test_mapping_operations(
    struct user_address_space_test_context *context
);

bool user_address_space_test_reuse_page(
    struct user_address_space_test_context *context
);

bool user_address_space_test_validate_kernel_roots(
    struct user_address_space_test_context *context
);

bool user_address_space_test_reject_corruption(
    struct user_address_space_test_context *context
);

#endif
