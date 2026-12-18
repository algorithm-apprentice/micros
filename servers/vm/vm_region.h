#ifndef MICROS_SERVERS_VM_REGION_H
#define MICROS_SERVERS_VM_REGION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/container.h"
#include "micros/kernel_objects.h"
#include "micros/vm_dynamic.h"
#include "servers/vm/vm_aslr.h"

enum {
    MICROS_VM_REGION_CAPACITY = 1024,
    MICROS_VM_PHYS_BLOCK_CAPACITY = 32768,
    MICROS_VM_RESIDENT_PAGE_CAPACITY = 49152,
    MICROS_VM_RESIDENT_PAGE_BITMAP_WORDS = MICROS_VM_RESIDENT_PAGE_CAPACITY / 64,
    MICROS_VM_DYNAMIC_TABLE_CAPACITY = 2048,
    MICROS_VM_SHARED_OBJECT_CAPACITY = 64,
    MICROS_VM_OBJECT_PAGE_CAPACITY = 4096,
    MICROS_VM_NODE_NONE = UINT16_MAX,
    MICROS_VM_SWAP_SLOT_NONE = UINT16_MAX,
};

struct micros_vm_region_node {
    uint64_t base;
    uint32_t page_count;
    uint32_t prot;
    uint32_t flags;
    uint32_t object_page_offset;
    uint16_t shared_object;
    uint16_t left;
    uint16_t right;
    uint16_t parent;
    int8_t height;
    uint8_t max_prot;
    uint8_t in_use;
    uint8_t reserved;
};

#define MICROS_VM_PHYS_BLOCK_KERNEL_SHARED UINT32_C(0x00000001)
#define MICROS_VM_PHYS_BLOCK_SHARED_RW UINT32_C(0x00000002)

struct micros_vm_phys_block {
    uint64_t physical_address;
    uint32_t ref_count;
    uint32_t flags;
};

struct micros_vm_shared_object {
    uint64_t backing_key;
    uint32_t ref_count;
    uint32_t page_count;
    uint16_t page_root;
    uint16_t next_free;
    uint8_t in_use;
    uint8_t reserved[3];
};

struct micros_vm_object_page {
    uint32_t page_index;
    uint16_t phys_block;
    uint16_t left;
    uint16_t right;
    uint16_t parent;
    int8_t height;
    uint8_t in_use;
    uint8_t reserved[2];
};

#define MICROS_VM_PAGE_FLAG_IN_USE UINT8_C(0x01)
#define MICROS_VM_PAGE_FLAG_CLOCK_REF UINT8_C(0x02)
#define MICROS_VM_PAGE_FLAG_MLOCKED UINT8_C(0x04)

struct micros_vm_resident_page_node {
    uint64_t virtual_address;
    uint16_t phys_block;
    uint16_t swap_slot;
    uint16_t left;
    uint16_t right;
    uint16_t parent;
    uint16_t process_slot;
    int8_t height;
    uint8_t prot;
    uint8_t mapped;
    uint8_t in_use;
};

_Static_assert(
    sizeof(struct micros_vm_resident_page_node) == 24,
    "VM resident_page_node size grew unexpectedly"
);

struct micros_vm_dynamic_table_node {
    uint64_t physical_address;
    uint32_t table_key;
    uint16_t leaf_count;
    uint16_t left;
    uint16_t right;
    uint16_t parent;
    int8_t height;
    uint8_t in_use;
};

struct micros_vm_process_dynamic {
    uint16_t region_root;
    uint16_t page_root;
    uint16_t table_root;
    uint16_t region_count;
    uint32_t mapped_page_count;
    uint32_t hidden_page_count;
    uint32_t swapped_page_count;
    uint32_t table_count;
    uint32_t virtual_page_count;
    uint32_t private_anon_page_count;
    uint32_t sandbox_flags;
    uint64_t next_hint;
    uint64_t shared_auth_key;
    uint64_t rlim_as_bytes;
    uint64_t rlim_data_bytes;
    uint8_t shared_auth_max_prot;
    uint8_t shared_auth_active;
    uint8_t mcl_flags;
    uint8_t aslr_initialized;
    uint32_t sandbox_promises;
    uint8_t cgroup_id;
    uint8_t reserved_cg[7];
};

struct micros_vm_region_store {
    struct micros_vm_process_dynamic processes[MICROS_PROCESS_CAPACITY];
    struct micros_vm_region_node regions[MICROS_VM_REGION_CAPACITY];
    struct micros_vm_phys_block phys_blocks[MICROS_VM_PHYS_BLOCK_CAPACITY];
    struct micros_vm_resident_page_node pages[MICROS_VM_RESIDENT_PAGE_CAPACITY];
    struct micros_vm_dynamic_table_node tables[MICROS_VM_DYNAMIC_TABLE_CAPACITY];
    struct micros_vm_shared_object shared_objects[MICROS_VM_SHARED_OBJECT_CAPACITY];
    struct micros_vm_object_page object_pages[MICROS_VM_OBJECT_PAGE_CAPACITY];
    uint16_t free_region_head;
    uint16_t free_block_head;
    uint16_t free_page_head;
    uint16_t free_table_head;
    uint16_t free_object_head;
    uint16_t free_object_page_head;
    uint32_t used_regions;
    uint32_t used_blocks;
    uint32_t used_pages;
    uint32_t used_tables;
    uint32_t used_objects;
    uint32_t used_object_pages;
    uint64_t last_lookup_steps;
    uint64_t stat_mmap_calls;
    uint64_t stat_munmap_calls;
    uint64_t stat_mprotect_calls;
    uint64_t stat_page_faults;
    uint64_t stat_demand_zero_pages;
    uint64_t stat_cow_splits;
    uint64_t stat_cow_promotions;
    uint64_t stat_file_fault_pages;
    uint64_t stat_shared_fault_pages;
    uint64_t stat_fault_kills;
    uint64_t stat_swap_in_pages;
    uint64_t stat_swap_out_pages;
    uint64_t stat_clock_scans;
    uint64_t stat_clock_minor_faults;
    uint64_t stat_mlocked_pages;
    uint64_t stat_oom_kills;
    bool swap_active;
    bool swap_staging_active;
    uint16_t swap_alloc_cursor;
    uint16_t clock_cursor;
    uint32_t swap_total_slots;
    uint32_t swap_used_slots;
    uint32_t swap_staging_total;
    uint32_t swap_staging_loaded;
    uint32_t reclaim_limit;
    uint64_t page_in_use_bitmap[MICROS_VM_RESIDENT_PAGE_BITMAP_WORDS];
    uint32_t swap_disk_blocks[MICROS_VM_SWAP_MAX_SLOTS];
    uint32_t swap_dedup_scratch[MICROS_VM_SWAP_MAX_SLOTS];
    uint16_t swap_refcount[MICROS_VM_SWAP_MAX_SLOTS];
    uint32_t cgroup_pages_used[MICROS_CGROUP_CAPACITY];
    uint32_t cgroup_pages_max[MICROS_CGROUP_CAPACITY];
    uint32_t cgroup_oom_kills[MICROS_CGROUP_CAPACITY];
    struct micros_vm_aslr_state aslr;
    uint64_t fork_staging_tables[MICROS_VM_DYNAMIC_TABLE_CAPACITY / 2];
};

void micros_vm_region_store_init(struct micros_vm_region_store *store);
bool micros_vm_region_store_validate(const struct micros_vm_region_store *store);

uint16_t micros_vm_region_find_containing(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
);

uint16_t micros_vm_region_first_overlapping(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t start,
    uint64_t end
);

uint16_t micros_vm_region_next(
    const struct micros_vm_region_store *store,
    uint16_t node
);

bool micros_vm_region_range_is_covered(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t start,
    uint64_t end
);

bool micros_vm_region_find_gap(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t hint,
    uint32_t page_count,
    uint64_t *base_out
);

bool micros_vm_region_insert(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t base,
    uint32_t page_count,
    uint32_t prot,
    uint32_t flags,
    uint16_t *node_out
);

bool micros_vm_region_insert_ext(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t base,
    uint32_t page_count,
    uint32_t prot,
    uint32_t max_prot,
    uint32_t flags,
    uint16_t shared_object,
    uint32_t object_page_offset,
    uint16_t *node_out
);

bool micros_vm_shared_object_acquire(
    struct micros_vm_region_store *store,
    uint64_t backing_key,
    uint16_t *obj_out
);

bool micros_vm_shared_object_retain(
    struct micros_vm_region_store *store,
    uint16_t obj_id
);

void micros_vm_shared_object_release(
    struct micros_vm_region_store *store,
    uint16_t obj_id
);

uint16_t micros_vm_shared_object_find_by_key(
    const struct micros_vm_region_store *store,
    uint64_t backing_key
);

uint16_t micros_vm_object_page_find(
    const struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index
);

bool micros_vm_object_page_insert(
    struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index,
    uint16_t phys_block
);

bool micros_vm_object_page_remove(
    struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index
);

bool micros_vm_object_page_pop_first(
    struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
);

bool micros_vm_page_insert_shared_rw(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out,
    uint16_t *block_out
);

bool micros_vm_region_remove(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node
);

bool micros_vm_region_shrink_tail(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint32_t new_page_count
);

bool micros_vm_region_split(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t split_address,
    uint16_t *right_out
);

uint16_t micros_vm_page_find(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
);

uint16_t micros_vm_page_lower_bound(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
);

uint16_t micros_vm_page_next(
    const struct micros_vm_region_store *store,
    uint16_t node
);

bool micros_vm_page_insert(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out
);

bool micros_vm_page_insert_shared(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint16_t phys_block,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out
);

bool micros_vm_page_cow_replace(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t new_physical_address,
    uint32_t new_prot
);

bool micros_vm_page_set_state(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint32_t prot,
    bool mapped
);

bool micros_vm_page_remove(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
);

bool micros_vm_page_insert_swapped(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint16_t swap_slot,
    uint16_t *node_out
);

bool micros_vm_page_mark_swapped(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint16_t swap_slot,
    uint64_t *freed_physical_out
);

bool micros_vm_page_restore_from_swap(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped
);

void micros_vm_page_set_mlocked(
    struct micros_vm_region_store *store,
    uint16_t node,
    bool mlocked
);

bool micros_vm_swap_alloc_slot(
    struct micros_vm_region_store *store,
    uint16_t *slot_out
);

uint16_t micros_vm_table_find(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint32_t table_key
);

uint16_t micros_vm_table_first(
    const struct micros_vm_region_store *store,
    uint16_t process_slot
);

uint16_t micros_vm_table_next(
    const struct micros_vm_region_store *store,
    uint16_t node
);

bool micros_vm_table_insert(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint32_t table_key,
    uint64_t physical_address,
    uint16_t *node_out
);

bool micros_vm_table_remove(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node
);

uint16_t micros_vm_region_free_count(const struct micros_vm_region_store *store);
uint16_t micros_vm_page_free_count(const struct micros_vm_region_store *store);
uint16_t micros_vm_block_free_count(const struct micros_vm_region_store *store);
uint16_t micros_vm_table_free_count(const struct micros_vm_region_store *store);
uint16_t micros_vm_shared_object_free_count(const struct micros_vm_region_store *store);
uint16_t micros_vm_object_page_free_count(const struct micros_vm_region_store *store);

#endif
