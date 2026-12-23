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
    VM_REGION_CAPACITY = 1024,
    VM_PHYS_BLOCK_CAPACITY = 32768,
    VM_RESIDENT_PAGE_CAPACITY = 49152,
    VM_RESIDENT_PAGE_BITMAP_WORDS = VM_RESIDENT_PAGE_CAPACITY / 64,
    VM_DYNAMIC_TABLE_CAPACITY = 2048,
    VM_SHARED_OBJECT_CAPACITY = 128,
    VM_OBJECT_PAGE_CAPACITY = 4096,
    VM_NODE_NONE = UINT16_MAX,
    VM_SWAP_SLOT_NONE = UINT16_MAX,
};

struct vm_region_node {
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

#define VM_PHYS_BLOCK_KERNEL_SHARED UINT32_C(0x00000001)
#define VM_PHYS_BLOCK_SHARED_RW UINT32_C(0x00000002)

struct vm_phys_block {
    uint64_t physical_address;
    uint32_t ref_count;
    uint32_t flags;
};

#define VM_OBJ_FLAG_CACHED UINT8_C(0x01)

struct vm_shared_object {
    uint64_t backing_key;
    uint32_t ref_count;
    uint32_t page_count;
    uint16_t page_root;
    uint16_t next_free;
    uint8_t in_use;
    uint8_t flags;
    uint8_t reserved[2];
};

#define VM_OBJ_PAGE_IN_USE UINT8_C(0x01)
#define VM_OBJ_PAGE_CLOCK_REF UINT8_C(0x02)

struct vm_object_page {
    uint32_t page_index;
    uint16_t phys_block;
    uint16_t left;
    uint16_t right;
    uint16_t parent;
    uint16_t owner_obj;
    int8_t height;
    uint8_t in_use;
};

_Static_assert(
    sizeof(struct vm_object_page) == 16,
    "VM object_page size grew unexpectedly"
);

#define VM_PAGE_FLAG_IN_USE UINT8_C(0x01)
#define VM_PAGE_FLAG_CLOCK_REF UINT8_C(0x02)
#define VM_PAGE_FLAG_MLOCKED UINT8_C(0x04)

struct vm_resident_page_node {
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
    sizeof(struct vm_resident_page_node) == 24,
    "VM resident_page_node size grew unexpectedly"
);

struct vm_dynamic_table_node {
    uint64_t physical_address;
    uint32_t table_key;
    uint16_t leaf_count;
    uint16_t left;
    uint16_t right;
    uint16_t parent;
    int8_t height;
    uint8_t in_use;
};

struct vm_process_dynamic {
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
    uint8_t shared_auth_flags;
    uint8_t reserved_cg[6];
};

struct vm_region_store {
    struct vm_process_dynamic processes[PROCESS_CAPACITY];
    struct vm_region_node regions[VM_REGION_CAPACITY];
    struct vm_phys_block phys_blocks[VM_PHYS_BLOCK_CAPACITY];
    struct vm_resident_page_node pages[VM_RESIDENT_PAGE_CAPACITY];
    struct vm_dynamic_table_node tables[VM_DYNAMIC_TABLE_CAPACITY];
    struct vm_shared_object shared_objects[VM_SHARED_OBJECT_CAPACITY];
    struct vm_object_page object_pages[VM_OBJECT_PAGE_CAPACITY];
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
    uint64_t stat_pcache_hits;
    uint64_t stat_pcache_misses;
    uint64_t stat_pcache_reclaims;
    uint64_t stat_pcache_invalidations;
    bool swap_active;
    bool swap_staging_active;
    uint16_t swap_alloc_cursor;
    uint16_t clock_cursor;
    uint16_t pcache_clock_cursor;
    uint32_t swap_total_slots;
    uint32_t swap_used_slots;
    uint32_t swap_staging_total;
    uint32_t swap_staging_loaded;
    uint32_t reclaim_limit;
    uint64_t page_in_use_bitmap[VM_RESIDENT_PAGE_BITMAP_WORDS];
    uint32_t swap_disk_blocks[VM_SWAP_MAX_SLOTS];
    uint32_t swap_dedup_scratch[VM_SWAP_MAX_SLOTS];
    uint16_t swap_refcount[VM_SWAP_MAX_SLOTS];
    uint32_t cgroup_pages_used[CGROUP_CAPACITY];
    uint32_t cgroup_pages_max[CGROUP_CAPACITY];
    uint32_t cgroup_oom_kills[CGROUP_CAPACITY];
    struct vm_aslr_state aslr;
    uint64_t fork_staging_tables[VM_DYNAMIC_TABLE_CAPACITY / 2];
};

void vm_region_store_init(struct vm_region_store *store);
bool vm_region_store_validate(const struct vm_region_store *store);

uint16_t vm_region_find_containing(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
);

uint16_t vm_region_first_overlapping(
    const struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t start,
    uint64_t end
);

uint16_t vm_region_next(
    const struct vm_region_store *store,
    uint16_t node
);

bool vm_region_range_is_covered(
    const struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t start,
    uint64_t end
);

bool vm_region_find_gap(
    const struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t hint,
    uint32_t page_count,
    uint64_t *base_out
);

bool vm_region_insert(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t base,
    uint32_t page_count,
    uint32_t prot,
    uint32_t flags,
    uint16_t *node_out
);

bool vm_region_insert_ext(
    struct vm_region_store *store,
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

bool vm_shared_object_acquire(
    struct vm_region_store *store,
    uint64_t backing_key,
    uint16_t *obj_out
);

bool vm_shared_object_acquire_ex(
    struct vm_region_store *store,
    uint64_t backing_key,
    bool cached,
    uint16_t *obj_out
);

bool vm_shared_object_acquire_cached(
    struct vm_region_store *store,
    uint64_t backing_key,
    uint16_t *obj_out
);

void vm_shared_object_free_if_empty(
    struct vm_region_store *store,
    uint16_t obj_id
);

bool vm_shared_object_retain(
    struct vm_region_store *store,
    uint16_t obj_id
);

void vm_shared_object_release(
    struct vm_region_store *store,
    uint16_t obj_id
);

uint16_t vm_shared_object_find_by_key(
    const struct vm_region_store *store,
    uint64_t backing_key
);

uint16_t vm_object_page_find(
    const struct vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index
);

bool vm_object_page_insert(
    struct vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index,
    uint16_t phys_block
);

bool vm_object_page_insert_pcache(
    struct vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index,
    uint64_t physical_address,
    uint16_t *block_out
);

bool vm_object_page_remove(
    struct vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index
);

bool vm_object_page_remove_ex(
    struct vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
);

bool vm_object_page_pop_first(
    struct vm_region_store *store,
    uint16_t obj_id,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
);

bool vm_object_page_pop_ge(
    struct vm_region_store *store,
    uint16_t obj_id,
    uint32_t min_page_index,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
);

bool vm_page_insert_shared_rw(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out,
    uint16_t *block_out
);

bool vm_region_remove(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node
);

bool vm_region_shrink_tail(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint32_t new_page_count
);

bool vm_region_split(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t split_address,
    uint16_t *right_out
);

uint16_t vm_page_find(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
);

uint16_t vm_page_lower_bound(
    const struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
);

uint16_t vm_page_next(
    const struct vm_region_store *store,
    uint16_t node
);

bool vm_page_insert(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out
);

bool vm_page_insert_shared(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint16_t phys_block,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out
);

bool vm_page_cow_replace(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t new_physical_address,
    uint32_t new_prot
);

bool vm_page_set_state(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint32_t prot,
    bool mapped
);

bool vm_page_remove(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
);

bool vm_page_insert_swapped(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint16_t swap_slot,
    uint16_t *node_out
);

bool vm_page_mark_swapped(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint16_t swap_slot,
    uint64_t *freed_physical_out
);

bool vm_page_restore_from_swap(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped
);

void vm_page_set_mlocked(
    struct vm_region_store *store,
    uint16_t node,
    bool mlocked
);

bool vm_swap_alloc_slot(
    struct vm_region_store *store,
    uint16_t *slot_out
);

uint16_t vm_table_find(
    const struct vm_region_store *store,
    uint16_t process_slot,
    uint32_t table_key
);

uint16_t vm_table_first(
    const struct vm_region_store *store,
    uint16_t process_slot
);

uint16_t vm_table_next(
    const struct vm_region_store *store,
    uint16_t node
);

bool vm_table_insert(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint32_t table_key,
    uint64_t physical_address,
    uint16_t *node_out
);

bool vm_table_remove(
    struct vm_region_store *store,
    uint16_t process_slot,
    uint16_t node
);

uint16_t vm_region_free_count(const struct vm_region_store *store);
uint16_t vm_page_free_count(const struct vm_region_store *store);
uint16_t vm_block_free_count(const struct vm_region_store *store);
uint16_t vm_table_free_count(const struct vm_region_store *store);
uint16_t vm_shared_object_free_count(const struct vm_region_store *store);
uint16_t vm_object_page_free_count(const struct vm_region_store *store);

#endif
