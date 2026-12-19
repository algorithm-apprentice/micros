#include "servers/vm/vm_dynamic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/perf.h"
#include "micros/sandbox.h"
#include "micros/signal.h"

enum {
    FAULT_CAUSE_INST_PAGE = 12,
    FAULT_CAUSE_LOAD_PAGE = 13,
    FAULT_CAUSE_STORE_PAGE = 15,
    VM_FREE_FRAME_LOW_WATERMARK = 32,
};

static void dyn_zero_bytes(void *storage, size_t size)
{
    uint8_t *dst = storage;
    const uint64_t zero = 0U;

    if (((uintptr_t)dst & 7U) == 0U) {
        while (size >= sizeof(uint64_t)) {
            __builtin_memcpy_inline(__builtin_assume_aligned(dst, 8U), &zero, sizeof(zero));
            __asm__ volatile("" : "+r"(dst) :: "memory");
            dst += sizeof(uint64_t);
            size -= sizeof(uint64_t);
        }
    }
    while (size != 0U) {
        *(volatile uint8_t *)dst++ = 0U;
        --size;
    }
}

static void dyn_copy_map_entry(
    struct micros_vm_map_entry *dst,
    const struct micros_vm_map_entry *src
)
{
    dst->start = src->start;
    dst->end = src->end;
    dst->offset = src->offset;
    dst->prot = src->prot;
    dst->flags = src->flags;
    dst->kind = src->kind;
    dst->reserved = src->reserved;
}

static uint32_t va_l0_table_key(uint64_t virtual_address)
{
    return micros_vm_table_key_for_va_l0(virtual_address);
}

static size_t tables_needed_for_va(
    const struct micros_vm_region_store *store,
    uint16_t slot,
    uint64_t virtual_address
)
{
    uint32_t l0_key = va_l0_table_key(virtual_address);
    uint16_t root_index = micros_vm_table_key_l0_root(l0_key);

    if (micros_vm_table_find(store, slot, l0_key) != MICROS_VM_NODE_NONE) {
        return 0U;
    }
    if (
        root_index != MICROS_VM_STATIC_ROOT_INDEX
        && micros_vm_table_find(store, slot, micros_vm_table_key_for_l1(root_index))
            == MICROS_VM_NODE_NONE
    ) {
        return 2U;
    }
    return 1U;
}

static uint64_t advance_dynamic_hint(uint64_t address)
{
    if (address >= MICROS_VM_STATIC_IMAGE_HOLE_START && address < MICROS_VM_STATIC_IMAGE_HOLE_END) {
        return MICROS_VM_STATIC_IMAGE_HOLE_END;
    }
    if (address >= MICROS_VM_STATIC_STACK_HOLE_START && address < MICROS_VM_STATIC_STACK_HOLE_END) {
        return MICROS_VM_STATIC_STACK_HOLE_END;
    }
    if (address < MICROS_VM_DYNAMIC_MIN || address >= MICROS_VM_DYNAMIC_LIMIT) {
        return MICROS_VM_DYNAMIC_BASE;
    }
    return address;
}

static bool align_range_in_dynamic_window(
    uint64_t address,
    uint64_t length,
    uint64_t *end_out,
    uint32_t *pages_out
)
{
    uint64_t page_count;

    if (
        length == 0
        || (address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || (length & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || !micros_vm_dynamic_range_is_valid(address, length)
    ) {
        return false;
    }
    page_count = length / MICROS_VM_DYNAMIC_PAGE_SIZE;
    if (page_count == 0 || page_count > UINT32_MAX) {
        return false;
    }
    *end_out = address + length;
    *pages_out = (uint32_t)page_count;
    return true;
}

static bool fault_allowed_by_prot(uint32_t cause, uint32_t prot)
{
    if (cause == FAULT_CAUSE_INST_PAGE) {
        return (prot & MICROS_VM_PROT_EXEC) != 0;
    }
    if (cause == FAULT_CAUSE_LOAD_PAGE) {
        return (prot & MICROS_VM_PROT_READ) != 0;
    }
    if (cause == FAULT_CAUSE_STORE_PAGE) {
        return (prot & MICROS_VM_PROT_WRITE) != 0;
    }
    return false;
}

static bool ensure_l0_table(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    uint32_t l0_key,
    uint16_t *table_node_out,
    bool *created_out
)
{
    uint16_t tbl = micros_vm_table_find(store, slot, l0_key);
    uint16_t root_index = micros_vm_table_key_l0_root(l0_key);
    uint32_t l1_key = micros_vm_table_key_for_l1(root_index);
    uint16_t l1_tbl = MICROS_VM_NODE_NONE;
    bool l1_created = false;
    uint64_t l1_pa = 0;
    uint64_t table_pa = 0;

    if (tbl != MICROS_VM_NODE_NONE) {
        *table_node_out = tbl;
        *created_out = false;
        return true;
    }
    if (root_index != MICROS_VM_STATIC_ROOT_INDEX) {
        l1_tbl = micros_vm_table_find(store, slot, l1_key);
        if (l1_tbl == MICROS_VM_NODE_NONE) {
            if (micros_vm_table_free_count(store) < 2U || !backend->alloc_frame(context, &l1_pa)) {
                return false;
            }
            if (backend->install_table(context, endpoint, l1_key, l1_pa) != MICROS_SYSCALL_ABI_OK) {
                backend->free_frame(context, l1_pa);
                return false;
            }
            if (!micros_vm_table_insert(store, slot, l1_key, l1_pa, &l1_tbl)) {
                (void)backend->remove_table(context, endpoint, l1_key, l1_pa);
                backend->free_frame(context, l1_pa);
                return false;
            }
            l1_created = true;
        }
    }
    if (micros_vm_table_free_count(store) == 0 || !backend->alloc_frame(context, &table_pa)) {
        if (l1_created) {
            (void)backend->remove_table(context, endpoint, l1_key, l1_pa);
            (void)micros_vm_table_remove(store, slot, l1_tbl);
            backend->free_frame(context, l1_pa);
        }
        return false;
    }
    if (backend->install_table(context, endpoint, l0_key, table_pa) != MICROS_SYSCALL_ABI_OK) {
        backend->free_frame(context, table_pa);
        if (l1_created) {
            (void)backend->remove_table(context, endpoint, l1_key, l1_pa);
            (void)micros_vm_table_remove(store, slot, l1_tbl);
            backend->free_frame(context, l1_pa);
        }
        return false;
    }
    if (!micros_vm_table_insert(store, slot, l0_key, table_pa, &tbl)) {
        (void)backend->remove_table(context, endpoint, l0_key, table_pa);
        backend->free_frame(context, table_pa);
        if (l1_created) {
            (void)backend->remove_table(context, endpoint, l1_key, l1_pa);
            (void)micros_vm_table_remove(store, slot, l1_tbl);
            backend->free_frame(context, l1_pa);
        }
        return false;
    }
    if (l1_tbl != MICROS_VM_NODE_NONE) {
        ++store->tables[l1_tbl].leaf_count;
    }
    *table_node_out = tbl;
    *created_out = true;
    return true;
}

static void release_empty_l0_table(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    uint32_t l0_key
)
{
    uint16_t tbl = micros_vm_table_find(store, slot, l0_key);
    uint16_t root_index;

    if (tbl == MICROS_VM_NODE_NONE || store->tables[tbl].leaf_count != 0) {
        return;
    }
    uint64_t table_pa = store->tables[tbl].physical_address;
    if (backend->remove_table(context, endpoint, l0_key, table_pa) != MICROS_SYSCALL_ABI_OK) {
        return;
    }
    (void)micros_vm_table_remove(store, slot, tbl);
    backend->free_frame(context, table_pa);

    root_index = micros_vm_table_key_l0_root(l0_key);
    if (root_index != MICROS_VM_STATIC_ROOT_INDEX) {
        uint32_t l1_key = micros_vm_table_key_for_l1(root_index);
        uint16_t l1_tbl = micros_vm_table_find(store, slot, l1_key);

        if (l1_tbl != MICROS_VM_NODE_NONE && store->tables[l1_tbl].leaf_count > 0U) {
            --store->tables[l1_tbl].leaf_count;
            if (store->tables[l1_tbl].leaf_count == 0U) {
                uint64_t l1_pa = store->tables[l1_tbl].physical_address;

                if (backend->remove_table(context, endpoint, l1_key, l1_pa) == MICROS_SYSCALL_ABI_OK) {
                    (void)micros_vm_table_remove(store, slot, l1_tbl);
                    backend->free_frame(context, l1_pa);
                }
            }
        }
    }
}

static bool page_block_is_cow(
    const struct micros_vm_region_store *store,
    uint16_t page_node
)
{
    uint16_t block = store->pages[page_node].phys_block;

    return block < MICROS_VM_PHYS_BLOCK_CAPACITY
        && (store->phys_blocks[block].flags & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) != 0;
}

static bool page_block_is_shared_rw(
    const struct micros_vm_region_store *store,
    uint16_t page_node
)
{
    uint16_t block = store->pages[page_node].phys_block;

    return block < MICROS_VM_PHYS_BLOCK_CAPACITY
        && (store->phys_blocks[block].flags & MICROS_VM_PHYS_BLOCK_SHARED_RW) != 0;
}

static bool remove_region_and_drain_object(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t slot,
    uint16_t reg
)
{
    uint16_t sobj = store->regions[reg].shared_object;

    if (sobj != MICROS_VM_NODE_NONE && store->shared_objects[sobj].ref_count == 1) {
        while (store->shared_objects[sobj].page_root != MICROS_VM_NODE_NONE) {
            uint64_t freed_pa = 0;
            bool block_freed = false;

            if (!micros_vm_object_page_pop_first(store, sobj, &freed_pa, &block_freed)) {
                return false;
            }
            if (block_freed && freed_pa != 0) {
                if (backend->release_shared_frame == NULL
                    || backend->release_shared_frame(context, freed_pa) != MICROS_SYSCALL_ABI_OK) {
                    return false;
                }
                backend->free_frame(context, freed_pa);
            }
        }
    }
    return micros_vm_region_remove(store, slot, reg);
}

static bool page_is_evictable_candidate(
    struct micros_vm_region_store *store,
    uint16_t node,
    uint16_t avoid_slot,
    uint64_t avoid_va
)
{
    const struct micros_vm_resident_page_node *page = &store->pages[node];
    uint16_t slot;
    uint16_t blk;
    uint16_t reg;

    if (
        (page->in_use & MICROS_VM_PAGE_FLAG_IN_USE) == 0U
        || (page->in_use & MICROS_VM_PAGE_FLAG_MLOCKED) != 0U
        || page->swap_slot != MICROS_VM_SWAP_SLOT_NONE
    ) {
        return false;
    }
    slot = page->process_slot;
    if (slot >= MICROS_PROCESS_CAPACITY) {
        return false;
    }
    if (slot == avoid_slot && avoid_va != 0U && page->virtual_address == avoid_va) {
        return false;
    }
    blk = page->phys_block;
    if (
        blk >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || store->phys_blocks[blk].ref_count != 1U
        || (store->phys_blocks[blk].flags
            & (MICROS_VM_PHYS_BLOCK_KERNEL_SHARED | MICROS_VM_PHYS_BLOCK_SHARED_RW)) != 0U
    ) {
        return false;
    }
    reg = micros_vm_region_find_containing(store, slot, page->virtual_address);
    if (
        reg == MICROS_VM_NODE_NONE
        || store->regions[reg].shared_object != MICROS_VM_NODE_NONE
        || (store->regions[reg].prot & MICROS_VM_PROT_EXEC) != 0U
        || (store->regions[reg].flags & (MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS))
            != (MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS)
    ) {
        return false;
    }
    return true;
}

static bool clock_next_live_page(
    struct micros_vm_region_store *store,
    uint16_t *node_out
)
{
    uint16_t cursor = store->clock_cursor;
    size_t start_word = (size_t)(cursor >> 6);
    unsigned start_bit = (unsigned)(cursor & 63U);
    uint64_t w;

    if (store->used_pages == 0U) {
        return false;
    }
    w = store->page_in_use_bitmap[start_word] & (~UINT64_C(0) << start_bit);
    if (w != 0U) {
        uint16_t idx = (uint16_t)((start_word << 6) | (size_t)__builtin_ctzll(w));

        store->clock_cursor = (uint16_t)((idx + 1U) % MICROS_VM_RESIDENT_PAGE_CAPACITY);
        *node_out = idx;
        return true;
    }
    for (size_t step = 1U; step < MICROS_VM_RESIDENT_PAGE_BITMAP_WORDS; ++step) {
        size_t wi = (start_word + step) % MICROS_VM_RESIDENT_PAGE_BITMAP_WORDS;

        w = store->page_in_use_bitmap[wi];
        if (w != 0U) {
            uint16_t idx = (uint16_t)((wi << 6) | (size_t)__builtin_ctzll(w));

            store->clock_cursor = (uint16_t)((idx + 1U) % MICROS_VM_RESIDENT_PAGE_CAPACITY);
            *node_out = idx;
            return true;
        }
    }
    if (start_bit > 0U) {
        w = store->page_in_use_bitmap[start_word] & ((UINT64_C(1) << start_bit) - UINT64_C(1));
        if (w != 0U) {
            uint16_t idx = (uint16_t)((start_word << 6) | (size_t)__builtin_ctzll(w));

            store->clock_cursor = (uint16_t)((idx + 1U) % MICROS_VM_RESIDENT_PAGE_CAPACITY);
            *node_out = idx;
            return true;
        }
    }
    return false;
}

static bool reclaim_one_page(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t avoid_slot,
    uint64_t avoid_va,
    bool hard_pressure
)
{
    size_t max_steps = (size_t)store->used_pages * (hard_pressure ? 2U : 1U);

    if (
        !store->swap_active
        || store->used_pages == 0U
        || store->swap_used_slots >= store->swap_total_slots
        || backend->slot_to_endpoint == NULL
        || backend->age_page == NULL
        || backend->evict_page == NULL
        || backend->swap_write_block == NULL
        || backend->load_page == NULL
    ) {
        return false;
    }

    for (size_t step = 0U; step < max_steps; ++step) {
        uint16_t node = 0U;

        if (!clock_next_live_page(store, &node)) {
            return false;
        }
        if (!page_is_evictable_candidate(store, node, avoid_slot, avoid_va)) {
            continue;
        }

        struct micros_vm_resident_page_node *page = &store->pages[node];
        uint16_t vslot = page->process_slot;
        uint64_t va = page->virtual_address;
        uint64_t pa = store->phys_blocks[page->phys_block].physical_address;
        micros_endpoint_t vep = MICROS_ENDPOINT_NONE;

        if (!backend->slot_to_endpoint(context, vslot, &vep)) {
            continue;
        }
        ++store->stat_clock_scans;

        if ((page->in_use & MICROS_VM_PAGE_FLAG_CLOCK_REF) != 0U) {
            /* First hand pass: clear reference bit and soft-hide mapped pages for hardware Sv39 aging. */
            if (page->mapped != 0) {
                enum micros_syscall_abi_result ar = backend->age_page(context, vep, va, pa);
                if (ar != MICROS_SYSCALL_ABI_OK) {
                    continue;
                }
                (void)micros_vm_page_set_state(store, vslot, node, MICROS_VM_PROT_NONE, false);
                uint16_t tbl = micros_vm_table_find(store, vslot, va_l0_table_key(va));
                if (tbl != MICROS_VM_NODE_NONE && store->tables[tbl].leaf_count > 0U) {
                    --store->tables[tbl].leaf_count;
                }
            }
            page->in_use &= (uint8_t)~MICROS_VM_PAGE_FLAG_CLOCK_REF;
            continue;
        }

        /* Second hand pass: provably cold page -> allocate swap slot, evict frame, write to BLK. */
        uint16_t swap_slot = MICROS_VM_SWAP_SLOT_NONE;
        if (!micros_vm_swap_alloc_slot(store, &swap_slot)) {
            return false;
        }
        bool was_mapped = page->mapped != 0;
        uint32_t evict_flags = was_mapped
            ? MICROS_VM_DYNAMIC_EVICT_MAPPED : MICROS_VM_DYNAMIC_EVICT_HIDDEN;
        if (backend->evict_page(context, vep, va, pa, evict_flags) != MICROS_SYSCALL_ABI_OK) {
            continue;
        }
        if (!backend->swap_write_block(context, store->swap_disk_blocks[swap_slot])) {
            /* Lossless rollback: restore exact page bytes back into victim as VM_HIDDEN.
             * If the victim concurrently detached/exited/execed while VM waited on BLK,
             * drop the stale page node and release the frame so kernel/VM ledgers agree. */
            if (backend->load_page(
                    context, vep, va, pa, MICROS_VM_PROT_NONE, MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE
                ) != MICROS_SYSCALL_ABI_OK) {
                uint64_t freed_pa = 0U;
                bool block_freed = false;

                if (was_mapped) {
                    uint16_t tbl = micros_vm_table_find(store, vslot, va_l0_table_key(va));
                    if (tbl != MICROS_VM_NODE_NONE && store->tables[tbl].leaf_count > 0U) {
                        --store->tables[tbl].leaf_count;
                    }
                }
                (void)micros_vm_page_remove(store, vslot, node, &freed_pa, &block_freed);
                if (block_freed && freed_pa != 0U) {
                    backend->free_frame(context, freed_pa);
                }
                return false;
            }
            if (was_mapped) {
                (void)micros_vm_page_set_state(store, vslot, node, MICROS_VM_PROT_NONE, false);
                uint16_t tbl = micros_vm_table_find(store, vslot, va_l0_table_key(va));
                if (tbl != MICROS_VM_NODE_NONE && store->tables[tbl].leaf_count > 0U) {
                    --store->tables[tbl].leaf_count;
                }
            }
            return false;
        }
        if (was_mapped) {
            uint16_t tbl = micros_vm_table_find(store, vslot, va_l0_table_key(va));
            if (tbl != MICROS_VM_NODE_NONE && store->tables[tbl].leaf_count > 0U) {
                --store->tables[tbl].leaf_count;
            }
        }
        uint64_t freed_pa = 0U;
        if (!micros_vm_page_mark_swapped(store, vslot, node, swap_slot, &freed_pa)) {
            return false;
        }
        if (freed_pa != 0U) {
            backend->free_frame(context, freed_pa);
        }
        ++store->stat_swap_out_pages;
        return true;
    }
    return false;
}

static bool memory_pressure_active(
    const struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    size_t need_frames,
    size_t need_blocks
)
{
    if (micros_vm_block_free_count(store) < need_blocks) {
        return true;
    }
    if (store->reclaim_limit > 0U
        && (size_t)store->used_blocks + need_blocks > (size_t)store->reclaim_limit) {
        return true;
    }
    if (backend->has_free_frames != NULL) {
        if (!backend->has_free_frames(context, need_frames + VM_FREE_FRAME_LOW_WATERMARK)) {
            return true;
        }
    }
    return false;
}

static void ensure_reclaim_budget(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t avoid_slot,
    uint64_t avoid_va,
    size_t need_frames,
    size_t need_blocks
)
{
    bool hard_pressure = micros_vm_block_free_count(store) < need_blocks
        || (backend->has_free_frames != NULL
            && !backend->has_free_frames(context, need_frames + VM_FREE_FRAME_LOW_WATERMARK));
    size_t budget = 0U;
    size_t max_budget = hard_pressure ? 32U : 2U;

    while (
        store->swap_active
        && budget < max_budget
        && memory_pressure_active(store, backend, context, need_frames, need_blocks)
    ) {
        if (!reclaim_one_page(store, backend, context, avoid_slot, avoid_va, hard_pressure)) {
            break;
        }
        ++budget;
    }
}

static bool materialize_page(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    uint16_t reg,
    uint64_t page_va,
    uint32_t prot,
    bool is_write_fault,
    bool *oom_out,
    bool *retry_out
)
{
    uint32_t l0_key = va_l0_table_key(page_va);
    uint16_t existing = micros_vm_page_find(store, slot, page_va);
    uint16_t tbl = MICROS_VM_NODE_NONE;
    bool table_created = false;
    size_t need_tables = tables_needed_for_va(store, slot, page_va);
    size_t need_frames = 1U + need_tables;

    if (oom_out != NULL) {
        *oom_out = false;
    }
    if (retry_out != NULL) {
        *retry_out = false;
    }

    if (existing != MICROS_VM_NODE_NONE) {
        if (store->pages[existing].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            uint16_t swap_slot = store->pages[existing].swap_slot;
            uint64_t data_pa = 0U;

            if (backend->swap_read_block == NULL || backend->load_page == NULL) {
                return false;
            }
            ensure_reclaim_budget(store, backend, context, slot, page_va, need_frames, 1U);
            if (micros_vm_block_free_count(store) == 0U || !backend->alloc_frame(context, &data_pa)) {
                if (oom_out != NULL) {
                    *oom_out = true;
                }
                return false;
            }
            if (!ensure_l0_table(store, backend, context, endpoint, slot, l0_key, &tbl, &table_created)) {
                backend->free_frame(context, data_pa);
                if (oom_out != NULL) {
                    *oom_out = true;
                }
                return false;
            }
            bool blk_stale = false;
            if (!backend->swap_read_block(
                    context, store->swap_disk_blocks[swap_slot], &blk_stale
                )) {
                if (table_created) {
                    release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
                }
                backend->free_frame(context, data_pa);
                if (blk_stale && retry_out != NULL) {
                    *retry_out = true;
                }
                return false;
            }
            if (backend->load_page(
                context, endpoint, page_va, data_pa, prot, MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE
            ) != MICROS_SYSCALL_ABI_OK) {
                if (table_created) {
                    release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
                }
                backend->free_frame(context, data_pa);
                return false;
            }
            if (!micros_vm_page_restore_from_swap(store, slot, existing, data_pa, prot, true)) {
                (void)backend->unmap_page(context, endpoint, page_va, data_pa, MICROS_VM_DYNAMIC_UNMAP_MAPPED);
                if (table_created) {
                    release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
                }
                backend->free_frame(context, data_pa);
                return false;
            }
            ++store->tables[tbl].leaf_count;
            ++store->stat_swap_in_pages;
            if ((store->processes[slot].mcl_flags & MICROS_VM_MCL_FUTURE) != 0U) {
                micros_vm_page_set_mlocked(store, existing, true);
            }
            return true;
        }

        uint16_t block_idx = store->pages[existing].phys_block;
        uint64_t pa = store->phys_blocks[block_idx].physical_address;
        bool was_mapped = store->pages[existing].mapped != 0;
        bool is_cow = page_block_is_cow(store, existing);

        if (is_cow && is_write_fault) {
            uint32_t cow_flags = was_mapped
                ? MICROS_VM_DYNAMIC_COW_FROM_MAPPED : MICROS_VM_DYNAMIC_COW_FROM_HIDDEN;
            uint64_t target_pa = pa;
            bool allocated = false;

            if (backend->cow_split == NULL || (prot & MICROS_VM_PROT_WRITE) == 0) {
                return false;
            }
            if (store->phys_blocks[block_idx].ref_count > 1) {
                uint8_t cg = store->processes[slot].cgroup_id;
                if (cg < MICROS_CGROUP_CAPACITY && store->cgroup_pages_max[cg] != 0U
                    && store->cgroup_pages_used[cg] > store->cgroup_pages_max[cg]) {
                    if (oom_out != NULL) {
                        ++store->cgroup_oom_kills[cg];
                        *oom_out = true;
                    }
                    return false;
                }
                ensure_reclaim_budget(store, backend, context, slot, page_va, need_frames, 1U);
                if (micros_vm_block_free_count(store) == 0 || !backend->alloc_frame(context, &target_pa)) {
                    if (oom_out != NULL) {
                        *oom_out = true;
                    }
                    return false;
                }
                allocated = true;
            } else if (!was_mapped && need_tables > 0U) {
                ensure_reclaim_budget(store, backend, context, slot, page_va, need_tables, 0U);
            }
            if (!was_mapped) {
                if (!ensure_l0_table(store, backend, context, endpoint, slot, l0_key, &tbl, &table_created)) {
                    if (allocated) {
                        backend->free_frame(context, target_pa);
                    }
                    if (oom_out != NULL) {
                        *oom_out = true;
                    }
                    return false;
                }
            }
            if (
                backend->cow_split(context, endpoint, page_va, pa, target_pa, prot, cow_flags)
                    != MICROS_SYSCALL_ABI_OK
            ) {
                if (table_created) {
                    release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
                }
                if (allocated) {
                    backend->free_frame(context, target_pa);
                }
                return false;
            }
            if (!micros_vm_page_cow_replace(store, slot, existing, target_pa, prot)) {
                return false;
            }
            store->pages[existing].in_use |= MICROS_VM_PAGE_FLAG_CLOCK_REF;
            if (!was_mapped) {
                ++store->tables[tbl].leaf_count;
            }
            if (allocated) {
                ++store->stat_cow_splits;
            } else {
                ++store->stat_cow_promotions;
            }
            return true;
        }
        if (was_mapped) {
            return false;
        }
        uint32_t effective_prot = is_cow ? (prot & ~MICROS_VM_PROT_WRITE) : prot;
        if (effective_prot == MICROS_VM_PROT_NONE) {
            return false;
        }
        if (need_tables > 0U) {
            ensure_reclaim_budget(store, backend, context, slot, page_va, need_tables, 0U);
        }
        if (!ensure_l0_table(store, backend, context, endpoint, slot, l0_key, &tbl, &table_created)) {
            if (oom_out != NULL) {
                *oom_out = true;
            }
            return false;
        }
        if (backend->map_page(
            context, endpoint, page_va, pa, effective_prot, MICROS_VM_DYNAMIC_MAP_RESTORE_HIDDEN
        ) != MICROS_SYSCALL_ABI_OK) {
            if (table_created) {
                release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
            }
            return false;
        }
        ++store->tables[tbl].leaf_count;
        (void)micros_vm_page_set_state(store, slot, existing, effective_prot, true);
        ++store->stat_clock_minor_faults;
        return true;
    }

    if (reg != MICROS_VM_NODE_NONE && store->regions[reg].shared_object != MICROS_VM_NODE_NONE) {
        uint8_t cg = store->processes[slot].cgroup_id;
        if (cg < MICROS_CGROUP_CAPACITY && store->cgroup_pages_max[cg] != 0U
            && store->cgroup_pages_used[cg] >= store->cgroup_pages_max[cg]) {
            if (oom_out != NULL) {
                ++store->cgroup_oom_kills[cg];
                *oom_out = true;
            }
            return false;
        }
        uint16_t obj_id = store->regions[reg].shared_object;
        uint32_t page_idx = store->regions[reg].object_page_offset
            + (uint32_t)((page_va - store->regions[reg].base) / MICROS_VM_DYNAMIC_PAGE_SIZE);
        uint16_t op = micros_vm_object_page_find(store, obj_id, page_idx);

        if (op != MICROS_VM_NODE_NONE) {
            uint16_t block_idx = store->object_pages[op].phys_block;
            uint64_t pa = store->phys_blocks[block_idx].physical_address;

            if (micros_vm_page_free_count(store) == 0
                || store->phys_blocks[block_idx].ref_count == UINT32_MAX) {
                if (oom_out != NULL) {
                    *oom_out = true;
                }
                return false;
            }
            if (need_tables > 0U) {
                ensure_reclaim_budget(store, backend, context, slot, page_va, need_tables, 0U);
            }
            if (!ensure_l0_table(store, backend, context, endpoint, slot, l0_key, &tbl, &table_created)) {
                if (oom_out != NULL) {
                    *oom_out = true;
                }
                return false;
            }
            if (backend->map_page(
                context, endpoint, page_va, pa, prot, MICROS_VM_DYNAMIC_MAP_SHARED_ATTACH
            ) != MICROS_SYSCALL_ABI_OK) {
                if (table_created) {
                    release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
                }
                return false;
            }
            if (!micros_vm_page_insert_shared(store, slot, page_va, block_idx, prot, true, NULL)) {
                (void)backend->unmap_page(context, endpoint, page_va, pa, MICROS_VM_DYNAMIC_UNMAP_MAPPED);
                if (table_created) {
                    release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
                }
                return false;
            }
            ++store->tables[tbl].leaf_count;
            ++store->stat_shared_fault_pages;
            return true;
        }
        ensure_reclaim_budget(store, backend, context, slot, page_va, need_frames, 1U);
        if (
            micros_vm_page_free_count(store) == 0
            || micros_vm_block_free_count(store) == 0
            || micros_vm_object_page_free_count(store) == 0
        ) {
            if (oom_out != NULL) {
                *oom_out = true;
            }
            return false;
        }
        uint64_t data_pa = 0;
        uint16_t block_idx = MICROS_VM_NODE_NONE;

        if (!backend->alloc_frame(context, &data_pa)) {
            if (oom_out != NULL) {
                *oom_out = true;
            }
            return false;
        }
        if (!ensure_l0_table(store, backend, context, endpoint, slot, l0_key, &tbl, &table_created)) {
            backend->free_frame(context, data_pa);
            if (oom_out != NULL) {
                *oom_out = true;
            }
            return false;
        }
        if (backend->map_page(
            context, endpoint, page_va, data_pa, prot, MICROS_VM_DYNAMIC_MAP_SHARED_NEW
        ) != MICROS_SYSCALL_ABI_OK) {
            if (table_created) {
                release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
            }
            backend->free_frame(context, data_pa);
            return false;
        }
        if (!micros_vm_page_insert_shared_rw(
            store, slot, page_va, data_pa, prot, true, NULL, &block_idx
        )) {
            (void)backend->unmap_page(context, endpoint, page_va, data_pa, MICROS_VM_DYNAMIC_UNMAP_MAPPED);
            if (backend->release_shared_frame != NULL) {
                (void)backend->release_shared_frame(context, data_pa);
            }
            if (table_created) {
                release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
            }
            backend->free_frame(context, data_pa);
            return false;
        }
        if (!micros_vm_object_page_insert(store, obj_id, page_idx, block_idx)) {
            uint16_t p_node = micros_vm_page_find(store, slot, page_va);
            (void)backend->unmap_page(context, endpoint, page_va, data_pa, MICROS_VM_DYNAMIC_UNMAP_MAPPED);
            if (backend->release_shared_frame != NULL) {
                (void)backend->release_shared_frame(context, data_pa);
            }
            if (p_node != MICROS_VM_NODE_NONE) {
                (void)micros_vm_page_remove(store, slot, p_node, NULL, NULL);
            }
            if (table_created) {
                release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
            }
            backend->free_frame(context, data_pa);
            return false;
        }
        ++store->tables[tbl].leaf_count;
        ++store->stat_shared_fault_pages;
        return true;
    }

    {
        uint8_t cg = store->processes[slot].cgroup_id;
        if (cg < MICROS_CGROUP_CAPACITY && store->cgroup_pages_max[cg] != 0U
            && store->cgroup_pages_used[cg] >= store->cgroup_pages_max[cg]) {
            if (oom_out != NULL) {
                ++store->cgroup_oom_kills[cg];
                *oom_out = true;
            }
            return false;
        }
    }
    ensure_reclaim_budget(store, backend, context, slot, page_va, need_frames, 1U);
    if (micros_vm_page_free_count(store) == 0 || micros_vm_block_free_count(store) == 0) {
        if (oom_out != NULL) {
            *oom_out = true;
        }
        return false;
    }
    uint64_t data_pa = 0;
    if (!backend->alloc_frame(context, &data_pa)) {
        if (oom_out != NULL) {
            *oom_out = true;
        }
        return false;
    }
    if (!ensure_l0_table(store, backend, context, endpoint, slot, l0_key, &tbl, &table_created)) {
        backend->free_frame(context, data_pa);
        if (oom_out != NULL) {
            *oom_out = true;
        }
        return false;
    }
    if (backend->map_page(
        context, endpoint, page_va, data_pa, prot, MICROS_VM_DYNAMIC_MAP_ZERO_NEW
    ) != MICROS_SYSCALL_ABI_OK) {
        if (table_created) {
            release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
        }
        backend->free_frame(context, data_pa);
        return false;
    }
    uint16_t inserted = MICROS_VM_NODE_NONE;
    if (!micros_vm_page_insert(store, slot, page_va, data_pa, prot, true, &inserted)) {
        (void)backend->unmap_page(context, endpoint, page_va, data_pa, MICROS_VM_DYNAMIC_UNMAP_MAPPED);
        if (table_created) {
            release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
        }
        backend->free_frame(context, data_pa);
        return false;
    }
    ++store->tables[tbl].leaf_count;
    ++store->stat_demand_zero_pages;
    if ((store->processes[slot].mcl_flags & MICROS_VM_MCL_FUTURE) != 0U) {
        micros_vm_page_set_mlocked(store, inserted, true);
    }
    return true;
}

static bool unmap_resident_pages_in_range(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    uint64_t start,
    uint64_t end
)
{
    uint16_t cur = micros_vm_page_lower_bound(store, slot, start);

    while (cur != MICROS_VM_NODE_NONE && store->pages[cur].virtual_address < end) {
        uint16_t next = micros_vm_page_next(store, cur);
        uint64_t va = store->pages[cur].virtual_address;

        if (store->pages[cur].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            uint32_t l0_key = va_l0_table_key(va);
            uint16_t tbl = micros_vm_table_find(store, slot, l0_key);

            (void)micros_vm_page_remove(store, slot, cur, NULL, NULL);
            if (tbl != MICROS_VM_NODE_NONE && store->tables[tbl].leaf_count == 0U) {
                release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
            }
            cur = next;
            continue;
        }

        uint64_t pa = store->phys_blocks[store->pages[cur].phys_block].physical_address;
        bool was_mapped = store->pages[cur].mapped != 0;
        uint32_t flags = was_mapped ? MICROS_VM_DYNAMIC_UNMAP_MAPPED : MICROS_VM_DYNAMIC_UNMAP_HIDDEN;
        uint64_t freed_pa = 0;
        bool block_freed = false;
        uint32_t l0_key = va_l0_table_key(va);
        uint16_t tbl;

        if (backend->unmap_page(context, endpoint, va, pa, flags) != MICROS_SYSCALL_ABI_OK) {
            return false;
        }
        (void)micros_vm_page_remove(store, slot, cur, &freed_pa, &block_freed);
        tbl = micros_vm_table_find(store, slot, l0_key);
        if (tbl != MICROS_VM_NODE_NONE) {
            if (was_mapped && store->tables[tbl].leaf_count > 0) {
                --store->tables[tbl].leaf_count;
            }
            if (store->tables[tbl].leaf_count == 0) {
                release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
            }
        }
        if (block_freed && freed_pa != 0) {
            backend->free_frame(context, freed_pa);
        }
        cur = next;
    }
    return true;
}

static enum micros_vm_user_result handle_munmap(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    const struct micros_vm_user_request *req
);

static enum micros_vm_user_result handle_mmap(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    const struct micros_vm_user_request *req,
    uint64_t *mapped_address_out
)
{
    uint32_t pages;
    uint64_t base = 0;
    uint64_t end = 0;
    uint16_t reg = MICROS_VM_NODE_NONE;
    uint16_t shared_obj = MICROS_VM_NODE_NONE;
    uint32_t max_prot = MICROS_VM_PROT_DEFINED_MASK;
    uint32_t obj_page_off = 0;
    bool is_priv;
    bool is_shared;
    bool is_anon;
    bool is_fixed;
    bool is_replace;

    if ((req->flags & ~MICROS_VM_MAP_DEFINED_MASK) != 0) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    is_priv = (req->flags & MICROS_VM_MAP_PRIVATE) != 0;
    is_shared = (req->flags & MICROS_VM_MAP_SHARED) != 0;
    is_anon = (req->flags & MICROS_VM_MAP_ANONYMOUS) != 0;
    is_fixed = (req->flags & MICROS_VM_MAP_FIXED) != 0;
    is_replace = (req->flags & MICROS_VM_MAP_FIXED_REPLACE) != 0;
    if (is_priv == is_shared || (is_replace && !is_fixed)) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (is_anon && (req->backing_key != 0 || req->object_page_offset != 0)) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (is_priv && !is_anon && req->backing_key != 0) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (is_shared && !is_anon && req->backing_key == 0) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (!micros_vm_prot_is_valid(req->prot)) {
        return MICROS_VM_USER_RESULT_ACCESS;
    }
    if (
        (store->processes[slot].sandbox_flags & MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U
        && (req->prot & MICROS_VM_PROT_EXEC) != 0U
        && (store->processes[slot].sandbox_promises & MICROS_PLEDGE_PROT_EXEC) == 0U
    ) {
        return (store->processes[slot].sandbox_promises & MICROS_PLEDGE_ERROR) != 0U
            ? MICROS_VM_USER_RESULT_ACCESS
            : MICROS_VM_USER_RESULT_SANDBOX;
    }
    if (req->length == 0 || (req->length & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0) {
        return MICROS_VM_USER_RESULT_RANGE;
    }
    if (req->length > MICROS_VM_DYNAMIC_LIMIT - MICROS_VM_STATIC_STACK_HOLE_END) {
        return MICROS_VM_USER_RESULT_RANGE;
    }
    pages = (uint32_t)(req->length / MICROS_VM_DYNAMIC_PAGE_SIZE);
    if (is_shared && !is_anon) {
        if (req->object_page_offset > (uint64_t)(UINT32_MAX - pages)) {
            return MICROS_VM_USER_RESULT_RANGE;
        }
        obj_page_off = (uint32_t)req->object_page_offset;
    }

    if (is_fixed) {
        if (!align_range_in_dynamic_window(req->address, req->length, &end, &pages)) {
            return MICROS_VM_USER_RESULT_RANGE;
        }
        if (!is_replace
            && micros_vm_region_first_overlapping(store, slot, req->address, end) != MICROS_VM_NODE_NONE) {
            return MICROS_VM_USER_RESULT_EXISTS;
        }
        base = req->address;
    } else {
        uint64_t hint;
        uint64_t entropy_ticks = backend->read_entropy_ticks != NULL
            ? backend->read_entropy_ticks(context)
            : store->stat_mmap_calls;

        if (!store->processes[slot].aslr_initialized) {
            if (store->aslr.mode >= MICROS_VM_ASLR_BASE) {
                uint64_t salt = ((uint64_t)endpoint << 32) ^ ((uint64_t)slot << 16) ^ store->stat_mmap_calls;
                store->processes[slot].next_hint = micros_vm_aslr_pick_base(&store->aslr, entropy_ticks, salt);
            }
            store->processes[slot].aslr_initialized = 1U;
        }
        hint = store->processes[slot].next_hint;
        if (req->address != 0 && align_range_in_dynamic_window(req->address, req->length, &end, &pages)
            && micros_vm_region_first_overlapping(store, slot, req->address, end) == MICROS_VM_NODE_NONE) {
            base = req->address;
        } else {
            uint64_t pick_hint = hint;

            if (req->address == 0 && store->aslr.mode >= MICROS_VM_ASLR_FULL
                && store->processes[slot].region_count > 0U) {
                uint64_t salt = ((uint64_t)endpoint << 32) ^ ((uint64_t)slot << 16)
                    ^ (store->stat_mmap_calls + 1U) ^ req->length;
                uint32_t jitter_pages = micros_vm_aslr_pick_jitter_pages(&store->aslr, entropy_ticks, salt);
                uint64_t jitter_bytes = (uint64_t)jitter_pages * MICROS_VM_DYNAMIC_PAGE_SIZE;

                if (pick_hint <= MICROS_VM_DYNAMIC_LIMIT - jitter_bytes) {
                    pick_hint = advance_dynamic_hint(pick_hint + jitter_bytes);
                } else {
                    pick_hint = MICROS_VM_DYNAMIC_BASE;
                }
            }
            if (!micros_vm_region_find_gap(store, slot, pick_hint, pages, &base)
                && (pick_hint == hint || !micros_vm_region_find_gap(store, slot, hint, pages, &base))) {
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
        }
        end = base + req->length;
    }

    /* Validate VFS shared authorization before mutating any existing mapping! */
    if (is_shared && !is_anon) {
        struct micros_vm_process_dynamic *proc = &store->processes[slot];

        if (!proc->shared_auth_active || proc->shared_auth_key != req->backing_key) {
            return MICROS_VM_USER_RESULT_ACCESS;
        }
        max_prot = proc->shared_auth_max_prot;
        proc->shared_auth_active = 0;
        proc->shared_auth_key = 0;
        proc->shared_auth_max_prot = 0;
        if ((req->prot & ~max_prot) != 0) {
            return MICROS_VM_USER_RESULT_ACCESS;
        }
    }

    /* Enforce per-process RLIMIT_AS and RLIMIT_DATA before mutating any existing mapping. */
    {
        const struct micros_vm_process_dynamic *proc = &store->processes[slot];
        uint64_t replaced_pages = 0;
        uint64_t replaced_priv_anon_pages = 0;

        if (is_replace) {
            uint16_t ov = micros_vm_region_first_overlapping(store, slot, base, end);

            while (ov != MICROS_VM_NODE_NONE && store->regions[ov].base < end) {
                uint64_t ov_base = store->regions[ov].base;
                uint64_t ov_end = ov_base
                    + (uint64_t)store->regions[ov].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
                uint64_t lo = ov_base > base ? ov_base : base;
                uint64_t hi = ov_end < end ? ov_end : end;
                uint64_t overlap = (hi - lo) / MICROS_VM_DYNAMIC_PAGE_SIZE;

                replaced_pages += overlap;
                if ((store->regions[ov].flags & (MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS))
                    == (MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS)) {
                    replaced_priv_anon_pages += overlap;
                }
                ov = micros_vm_region_next(store, ov);
            }
        }
        if (proc->rlim_as_bytes != UINT64_MAX) {
            uint32_t static_pages = backend->static_page_count != NULL
                ? backend->static_page_count(context, slot) : 0U;
            uint64_t next_pages = (uint64_t)static_pages
                + (uint64_t)proc->virtual_page_count - replaced_pages + (uint64_t)pages;

            if (next_pages > UINT64_MAX / MICROS_VM_DYNAMIC_PAGE_SIZE
                || next_pages * MICROS_VM_DYNAMIC_PAGE_SIZE > proc->rlim_as_bytes) {
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
        }
        if (is_priv && is_anon && proc->rlim_data_bytes != UINT64_MAX) {
            uint64_t next_data_pages = (uint64_t)proc->private_anon_page_count
                - replaced_priv_anon_pages + (uint64_t)pages;

            if (next_data_pages > UINT64_MAX / MICROS_VM_DYNAMIC_PAGE_SIZE
                || next_data_pages * MICROS_VM_DYNAMIC_PAGE_SIZE > proc->rlim_data_bytes) {
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
        }
    }

    /* Pre-check region & shared-object capacity before MAP_FIXED_REPLACE unmaps anything. */
    if (is_replace) {
        uint16_t ov = micros_vm_region_first_overlapping(store, slot, base, end);
        uint32_t needed_regs = 1;

        if (ov != MICROS_VM_NODE_NONE) {
            uint64_t ov_base = store->regions[ov].base;
            uint64_t ov_end = ov_base + (uint64_t)store->regions[ov].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
            if (ov_base < base && end < ov_end) {
                needed_regs = 2;
            }
        }
        if (micros_vm_region_free_count(store) < needed_regs) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
    } else if (micros_vm_region_free_count(store) == 0) {
        return MICROS_VM_USER_RESULT_NO_SPACE;
    }

    if (is_shared) {
        uint16_t existing_obj = is_anon
            ? MICROS_VM_NODE_NONE
            : micros_vm_shared_object_find_by_key(store, req->backing_key);
        if (existing_obj == MICROS_VM_NODE_NONE && micros_vm_shared_object_free_count(store) == 0) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        if (existing_obj != MICROS_VM_NODE_NONE
            && store->shared_objects[existing_obj].ref_count == UINT32_MAX) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
    }

    if (is_replace && micros_vm_region_first_overlapping(store, slot, base, end) != MICROS_VM_NODE_NONE) {
        struct micros_vm_user_request unmap_req = {
            .type = MICROS_VM_MESSAGE_MUNMAP, .address = base, .length = req->length,
        };
        enum micros_vm_user_result ur = handle_munmap(store, backend, context, endpoint, slot, &unmap_req);

        if (ur != MICROS_VM_USER_RESULT_OK) {
            return ur;
        }
    }

    if (is_shared) {
        if (!micros_vm_shared_object_acquire(store, is_anon ? 0 : req->backing_key, &shared_obj)) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
    }

    if (!micros_vm_region_insert_ext(
        store, slot, base, pages, req->prot, max_prot,
        req->flags & ~MICROS_VM_MAP_FIXED_REPLACE, shared_obj, obj_page_off, &reg
    )) {
        if (shared_obj != MICROS_VM_NODE_NONE) {
            micros_vm_shared_object_release(store, shared_obj);
        }
        return MICROS_VM_USER_RESULT_NO_SPACE;
    }

    if (
        ((req->flags & MICROS_VM_MAP_POPULATE) != 0
            || ((store->processes[slot].mcl_flags & MICROS_VM_MCL_FUTURE) != 0
                && (req->flags & MICROS_VM_MAP_ANONYMOUS) != 0))
        && req->prot != MICROS_VM_PROT_NONE
    ) {
        for (uint32_t i = 0; i < pages; ++i) {
            uint64_t page_va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
            if (!materialize_page(store, backend, context, endpoint, slot, reg, page_va, req->prot, false, NULL, NULL)) {
                unmap_resident_pages_in_range(store, backend, context, endpoint, slot, base, page_va);
                (void)remove_region_and_drain_object(store, backend, context, slot, reg);
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
        }
    }

    store->processes[slot].next_hint = advance_dynamic_hint(end);
    *mapped_address_out = base;
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_munmap(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    const struct micros_vm_user_request *req
)
{
    uint64_t end = 0;
    uint32_t pages = 0;
    uint16_t cur;

    if (!align_range_in_dynamic_window(req->address, req->length, &end, &pages)) {
        return MICROS_VM_USER_RESULT_RANGE;
    }
    /* Pre-check region split node & shared_object refcount capacity before mutating anything. */
    cur = micros_vm_region_first_overlapping(store, slot, req->address, end);
    while (cur != MICROS_VM_NODE_NONE && store->regions[cur].base < end) {
        uint64_t reg_base = store->regions[cur].base;
        uint64_t reg_end = reg_base + (uint64_t)store->regions[cur].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t sobj = store->regions[cur].shared_object;

        if (reg_base < req->address && end < reg_end) {
            if (micros_vm_region_free_count(store) == 0
                || (sobj != MICROS_VM_NODE_NONE
                    && store->shared_objects[sobj].ref_count == UINT32_MAX)) {
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
        } else if (reg_base >= req->address && reg_end > end) {
            if (sobj != MICROS_VM_NODE_NONE && store->shared_objects[sobj].ref_count == UINT32_MAX) {
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
        }
        cur = micros_vm_region_next(store, cur);
    }

    if (!unmap_resident_pages_in_range(store, backend, context, endpoint, slot, req->address, end)) {
        return MICROS_VM_USER_RESULT_STATE;
    }

    cur = micros_vm_region_first_overlapping(store, slot, req->address, end);
    while (cur != MICROS_VM_NODE_NONE && store->regions[cur].base < end) {
        uint64_t reg_base = store->regions[cur].base;
        uint64_t reg_end = reg_base + (uint64_t)store->regions[cur].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;

        if (reg_base < req->address && end < reg_end) {
            /* Punch hole strictly inside one region. */
            uint16_t right = MICROS_VM_NODE_NONE;
            uint32_t right_pages = (uint32_t)((reg_end - end) / MICROS_VM_DYNAMIC_PAGE_SIZE);
            uint32_t prot = store->regions[cur].prot;
            uint32_t max_prot = store->regions[cur].max_prot;
            uint32_t flags = store->regions[cur].flags;
            uint16_t sobj = store->regions[cur].shared_object;
            uint32_t right_off = sobj != MICROS_VM_NODE_NONE
                ? store->regions[cur].object_page_offset
                    + (uint32_t)((end - reg_base) / MICROS_VM_DYNAMIC_PAGE_SIZE)
                : 0;
            if (sobj != MICROS_VM_NODE_NONE) {
                (void)micros_vm_shared_object_retain(store, sobj);
            }
            (void)micros_vm_region_shrink_tail(
                store, slot, cur, (uint32_t)((req->address - reg_base) / MICROS_VM_DYNAMIC_PAGE_SIZE)
            );
            (void)micros_vm_region_insert_ext(
                store, slot, end, right_pages, prot, max_prot, flags, sobj, right_off, &right
            );
            break;
        }
        if (reg_base < req->address) {
            /* Trim right tail of region. */
            (void)micros_vm_region_shrink_tail(
                store, slot, cur, (uint32_t)((req->address - reg_base) / MICROS_VM_DYNAMIC_PAGE_SIZE)
            );
            cur = micros_vm_region_first_overlapping(store, slot, req->address, end);
        } else if (reg_end > end) {
            /* Trim left head of region: re-insert with shifted base to preserve AVL key order. */
            uint32_t trim_pages = (uint32_t)((end - reg_base) / MICROS_VM_DYNAMIC_PAGE_SIZE);
            uint32_t new_pages = (uint32_t)((reg_end - end) / MICROS_VM_DYNAMIC_PAGE_SIZE);
            uint32_t prot = store->regions[cur].prot;
            uint32_t max_prot = store->regions[cur].max_prot;
            uint32_t flags = store->regions[cur].flags;
            uint16_t sobj = store->regions[cur].shared_object;
            uint32_t new_off = sobj != MICROS_VM_NODE_NONE
                ? store->regions[cur].object_page_offset + trim_pages : 0;
            if (sobj != MICROS_VM_NODE_NONE) {
                (void)micros_vm_shared_object_retain(store, sobj);
            }
            (void)micros_vm_region_remove(store, slot, cur);
            (void)micros_vm_region_insert_ext(
                store, slot, end, new_pages, prot, max_prot, flags, sobj, new_off, NULL
            );
            break;
        } else {
            /* Completely covered by [start, end). */
            (void)remove_region_and_drain_object(store, backend, context, slot, cur);
            cur = micros_vm_region_first_overlapping(store, slot, req->address, end);
        }
    }
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_mprotect(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    const struct micros_vm_user_request *req
)
{
    uint64_t end = 0;
    uint32_t pages = 0;
    uint16_t cur;
    uint32_t splits_needed = 0;

    if (!micros_vm_prot_is_valid(req->prot)) {
        return MICROS_VM_USER_RESULT_ACCESS;
    }
    if (
        (store->processes[slot].sandbox_flags & MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U
        && (req->prot & MICROS_VM_PROT_EXEC) != 0U
        && (store->processes[slot].sandbox_promises & MICROS_PLEDGE_PROT_EXEC) == 0U
    ) {
        return (store->processes[slot].sandbox_promises & MICROS_PLEDGE_ERROR) != 0U
            ? MICROS_VM_USER_RESULT_ACCESS
            : MICROS_VM_USER_RESULT_SANDBOX;
    }
    if (!align_range_in_dynamic_window(req->address, req->length, &end, &pages)) {
        return MICROS_VM_USER_RESULT_RANGE;
    }
    if (!micros_vm_region_range_is_covered(store, slot, req->address, end)) {
        return MICROS_VM_USER_RESULT_NOT_MAPPED;
    }

    /* Count boundary splits and enforce max_prot before mutating anything. */
    cur = micros_vm_region_first_overlapping(store, slot, req->address, end);
    while (cur != MICROS_VM_NODE_NONE && store->regions[cur].base < end) {
        uint64_t reg_base = store->regions[cur].base;
        uint64_t reg_end = reg_base + (uint64_t)store->regions[cur].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t sobj = store->regions[cur].shared_object;
        uint32_t reg_splits = 0;

        if ((req->prot & ~store->regions[cur].max_prot) != 0) {
            return MICROS_VM_USER_RESULT_ACCESS;
        }
        if (reg_base < req->address && store->regions[cur].prot != req->prot) {
            ++reg_splits;
        }
        if (reg_end > end && store->regions[cur].prot != req->prot) {
            ++reg_splits;
        }
        if (sobj != MICROS_VM_NODE_NONE
            && reg_splits > UINT32_MAX - store->shared_objects[sobj].ref_count) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        splits_needed += reg_splits;
        cur = micros_vm_region_next(store, cur);
    }
    if (splits_needed > micros_vm_region_free_count(store)) {
        return MICROS_VM_USER_RESULT_NO_SPACE;
    }

    /* Phase 1: Update already-mapped resident leaves BEFORE mutating regions so any failure rolls back cleanly! */
    uint16_t p = micros_vm_page_lower_bound(store, slot, req->address);
    uint64_t failed_va = end;
    bool protect_failed = false;

    while (p != MICROS_VM_NODE_NONE && store->pages[p].virtual_address < end) {
        if (store->pages[p].mapped == 1) {
            bool is_cow = page_block_is_cow(store, p);
            uint32_t target_prot = (req->prot == MICROS_VM_PROT_NONE || !is_cow)
                ? req->prot : (req->prot & ~MICROS_VM_PROT_WRITE);
            if (store->pages[p].prot != target_prot) {
                uint64_t va = store->pages[p].virtual_address;
                uint64_t pa = store->phys_blocks[store->pages[p].phys_block].physical_address;
                if (backend->protect_page(context, endpoint, va, pa, target_prot) != MICROS_SYSCALL_ABI_OK) {
                    failed_va = va;
                    protect_failed = true;
                    break;
                }
                if (req->prot == MICROS_VM_PROT_NONE) {
                    /* Mark hidden-in-flight while preserving original p->prot for exact rollback. */
                    store->pages[p].mapped = 2;
                } else {
                    store->pages[p].prot = (uint8_t)target_prot;
                }
            }
        }
        p = micros_vm_page_next(store, p);
    }

    if (protect_failed) {
        /* Roll back any pages modified in [req->address, failed_va) using untouched store->regions. */
        uint16_t rb = micros_vm_page_lower_bound(store, slot, req->address);
        while (rb != MICROS_VM_NODE_NONE && store->pages[rb].virtual_address < failed_va) {
            if (store->pages[rb].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
                rb = micros_vm_page_next(store, rb);
                continue;
            }
            uint64_t va = store->pages[rb].virtual_address;
            uint64_t pa = store->phys_blocks[store->pages[rb].phys_block].physical_address;
            if (store->pages[rb].mapped == 2) {
                uint32_t orig_prot = store->pages[rb].prot;
                (void)backend->map_page(
                    context, endpoint, va, pa, orig_prot, MICROS_VM_DYNAMIC_MAP_RESTORE_HIDDEN
                );
                store->pages[rb].mapped = 1;
            } else if (store->pages[rb].mapped == 1) {
                uint16_t reg = micros_vm_region_find_containing(store, slot, va);
                if (reg != MICROS_VM_NODE_NONE) {
                    bool is_cow = page_block_is_cow(store, rb);
                    uint32_t orig_prot = is_cow
                        ? (store->regions[reg].prot & ~MICROS_VM_PROT_WRITE)
                        : store->regions[reg].prot;
                    if (store->pages[rb].prot != orig_prot) {
                        (void)backend->protect_page(context, endpoint, va, pa, orig_prot);
                        store->pages[rb].prot = (uint8_t)orig_prot;
                    }
                }
            }
            rb = micros_vm_page_next(store, rb);
        }
        return MICROS_VM_USER_RESULT_STATE;
    }

    /* Phase 2: Commit hidden-in-flight pages and reclaim any now-empty L0 tables. */
    if (req->prot == MICROS_VM_PROT_NONE) {
        p = micros_vm_page_lower_bound(store, slot, req->address);
        while (p != MICROS_VM_NODE_NONE && store->pages[p].virtual_address < end) {
            uint16_t next = micros_vm_page_next(store, p);
            if (store->pages[p].mapped == 2) {
                uint64_t va = store->pages[p].virtual_address;
                uint32_t l0_key = va_l0_table_key(va);
                uint16_t tbl = micros_vm_table_find(store, slot, l0_key);
                store->pages[p].mapped = 1;
                (void)micros_vm_page_set_state(store, slot, p, MICROS_VM_PROT_NONE, false);
                if (tbl != MICROS_VM_NODE_NONE && store->tables[tbl].leaf_count > 0) {
                    --store->tables[tbl].leaf_count;
                    if (store->tables[tbl].leaf_count == 0) {
                        release_empty_l0_table(store, backend, context, endpoint, slot, l0_key);
                    }
                }
            }
            p = next;
        }
    }

    /* Phase 3: Split/update overlapping regions (guaranteed to fit after pre-check). */
    uint64_t cursor = req->address;
    while (cursor < end) {
        uint16_t reg = micros_vm_region_find_containing(store, slot, cursor);
        uint64_t reg_base = store->regions[reg].base;
        uint64_t reg_end = reg_base + (uint64_t)store->regions[reg].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;

        if (store->regions[reg].prot == req->prot) {
            cursor = reg_end;
            continue;
        }
        if (reg_base < cursor) {
            uint16_t right = MICROS_VM_NODE_NONE;
            (void)micros_vm_region_split(store, slot, reg, cursor, &right);
            reg = right;
            reg_base = store->regions[reg].base;
            reg_end = reg_base + (uint64_t)store->regions[reg].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
        }
        if (reg_end > end) {
            (void)micros_vm_region_split(store, slot, reg, end, NULL);
            reg_end = end;
        }
        store->regions[reg].prot = req->prot;
        cursor = reg_end;
    }
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_populate_page(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t grant_source,
    bool from_vfs,
    const struct micros_vm_user_request *req
)
{
    uint64_t va = req->address;
    uint32_t grant = req->reserved;
    bool overwrite = (req->flags & MICROS_VM_POPULATE_OVERWRITE) != 0;
    micros_endpoint_t target_ep = from_vfs ? (micros_endpoint_t)req->prot : grant_source;
    uint16_t slot = 0;
    uint16_t reg;
    uint16_t existing;
    uint32_t prot;
    bool mapped;
    uint16_t obj_id;
    uint32_t l0_key;
    uint16_t tbl = MICROS_VM_NODE_NONE;
    bool table_created = false;

    if ((req->flags & ~MICROS_VM_POPULATE_OVERWRITE) != 0 || grant == 0) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (!from_vfs && (req->prot != 0 || req->backing_key != 0 || req->object_page_offset != 0)) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (from_vfs && (req->prot == 0 || req->backing_key == 0)) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (!backend->resolve_application(context, target_ep, &slot)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }
    if (
        !micros_vm_dynamic_address_is_valid(va)
        || (va & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
    ) {
        return MICROS_VM_USER_RESULT_RANGE;
    }
    if (backend->copy_from_grant == NULL || backend->load_page == NULL) {
        return MICROS_VM_USER_RESULT_STATE;
    }
    reg = micros_vm_region_find_containing(store, slot, va);
    if (reg == MICROS_VM_NODE_NONE) {
        return MICROS_VM_USER_RESULT_NOT_MAPPED;
    }
    prot = store->regions[reg].prot;
    mapped = prot != MICROS_VM_PROT_NONE;
    obj_id = store->regions[reg].shared_object;
    /* Authority boundary: MAP_SHARED file pages may ONLY be populated or overwritten by VFS
     * for the exact matching (backing_key, file_page_index); applications may only populate
     * their own MAP_PRIVATE regions without overwrite. */
    if (obj_id != MICROS_VM_NODE_NONE) {
        uint64_t expected_idx = (uint64_t)store->regions[reg].object_page_offset
            + ((va - store->regions[reg].base) / MICROS_VM_DYNAMIC_PAGE_SIZE);
        if (
            !from_vfs
            || store->shared_objects[obj_id].backing_key != req->backing_key
            || req->object_page_offset != expected_idx
        ) {
            return MICROS_VM_USER_RESULT_ACCESS;
        }
    } else {
        if (from_vfs || overwrite) {
            return MICROS_VM_USER_RESULT_ACCESS;
        }
    }
    l0_key = va_l0_table_key(va);
    existing = micros_vm_page_find(store, slot, va);

    if (existing != MICROS_VM_NODE_NONE) {
        if (!overwrite) {
            return MICROS_VM_USER_RESULT_OK;
        }
        if (!page_block_is_shared_rw(store, existing)) {
            return MICROS_VM_USER_RESULT_STATE;
        }
        uint64_t pa = store->phys_blocks[store->pages[existing].phys_block].physical_address;
        uint32_t cur_prot = store->pages[existing].mapped != 0
            ? store->pages[existing].prot : MICROS_VM_PROT_NONE;

        if (!backend->copy_from_grant(context, grant_source, grant)) {
            return MICROS_VM_USER_RESULT_ACCESS;
        }
        if (backend->load_page(
            context, target_ep, va, pa, cur_prot, MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED
        ) != MICROS_SYSCALL_ABI_OK) {
            return MICROS_VM_USER_RESULT_STATE;
        }
        return MICROS_VM_USER_RESULT_OK;
    }

    {
        uint8_t cg = store->processes[slot].cgroup_id;
        if (cg < MICROS_CGROUP_CAPACITY && store->cgroup_pages_max[cg] != 0U
            && store->cgroup_pages_used[cg] >= store->cgroup_pages_max[cg]) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
    }

    if (obj_id != MICROS_VM_NODE_NONE) {
        uint32_t page_idx = store->regions[reg].object_page_offset
            + (uint32_t)((va - store->regions[reg].base) / MICROS_VM_DYNAMIC_PAGE_SIZE);
        uint16_t op = micros_vm_object_page_find(store, obj_id, page_idx);

        if (op != MICROS_VM_NODE_NONE) {
            uint16_t block_idx = store->object_pages[op].phys_block;
            uint64_t pa = store->phys_blocks[block_idx].physical_address;

            if (micros_vm_page_free_count(store) == 0
                || store->phys_blocks[block_idx].ref_count == UINT32_MAX) {
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
            if (mapped) {
                size_t need_tables = tables_needed_for_va(store, slot, va);

                if (need_tables > 0U) {
                    ensure_reclaim_budget(store, backend, context, slot, va, need_tables, 0U);
                }
                if (!ensure_l0_table(store, backend, context, target_ep, slot, l0_key, &tbl, &table_created)) {
                    return MICROS_VM_USER_RESULT_NO_SPACE;
                }
            }
            if (overwrite && !backend->copy_from_grant(context, grant_source, grant)) {
                if (table_created) {
                    release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
                }
                return MICROS_VM_USER_RESULT_ACCESS;
            }
            if (backend->map_page(
                context, target_ep, va, pa, prot, MICROS_VM_DYNAMIC_MAP_SHARED_ATTACH
            ) != MICROS_SYSCALL_ABI_OK) {
                if (table_created) {
                    release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
                }
                return MICROS_VM_USER_RESULT_STATE;
            }
            if (!micros_vm_page_insert_shared(store, slot, va, block_idx, prot, mapped, NULL)) {
                (void)backend->unmap_page(
                    context, target_ep, va, pa,
                    mapped ? MICROS_VM_DYNAMIC_UNMAP_MAPPED : MICROS_VM_DYNAMIC_UNMAP_HIDDEN
                );
                if (table_created) {
                    release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
                }
                return MICROS_VM_USER_RESULT_NO_SPACE;
            }
            if (mapped) {
                ++store->tables[tbl].leaf_count;
            }
            if (overwrite) {
                if (backend->load_page(
                    context, target_ep, va, pa, prot, MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED
                ) != MICROS_SYSCALL_ABI_OK) {
                    return MICROS_VM_USER_RESULT_STATE;
                }
            }
            return MICROS_VM_USER_RESULT_OK;
        }

        ensure_reclaim_budget(
            store, backend, context, slot, va,
            1U + (mapped ? tables_needed_for_va(store, slot, va) : 0U),
            1U
        );
        if (
            micros_vm_page_free_count(store) == 0
            || micros_vm_block_free_count(store) == 0
            || micros_vm_object_page_free_count(store) == 0
        ) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        uint64_t data_pa = 0;
        uint16_t block_idx = MICROS_VM_NODE_NONE;

        if (!backend->alloc_frame(context, &data_pa)) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        if (mapped
            && !ensure_l0_table(store, backend, context, target_ep, slot, l0_key, &tbl, &table_created)) {
            backend->free_frame(context, data_pa);
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        if (!backend->copy_from_grant(context, grant_source, grant)) {
            if (table_created) {
                release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
            }
            backend->free_frame(context, data_pa);
            return MICROS_VM_USER_RESULT_ACCESS;
        }
        if (backend->load_page(
            context, target_ep, va, data_pa, prot, MICROS_VM_DYNAMIC_MAP_LOAD_SHARED
        ) != MICROS_SYSCALL_ABI_OK) {
            if (table_created) {
                release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
            }
            backend->free_frame(context, data_pa);
            return MICROS_VM_USER_RESULT_STATE;
        }
        if (!micros_vm_page_insert_shared_rw(
            store, slot, va, data_pa, prot, mapped, NULL, &block_idx
        )) {
            (void)backend->unmap_page(
                context, target_ep, va, data_pa,
                mapped ? MICROS_VM_DYNAMIC_UNMAP_MAPPED : MICROS_VM_DYNAMIC_UNMAP_HIDDEN
            );
            if (backend->release_shared_frame != NULL) {
                (void)backend->release_shared_frame(context, data_pa);
            }
            if (table_created) {
                release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
            }
            backend->free_frame(context, data_pa);
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        if (!micros_vm_object_page_insert(store, obj_id, page_idx, block_idx)) {
            uint16_t p_node = micros_vm_page_find(store, slot, va);
            (void)backend->unmap_page(
                context, target_ep, va, data_pa,
                mapped ? MICROS_VM_DYNAMIC_UNMAP_MAPPED : MICROS_VM_DYNAMIC_UNMAP_HIDDEN
            );
            if (backend->release_shared_frame != NULL) {
                (void)backend->release_shared_frame(context, data_pa);
            }
            if (p_node != MICROS_VM_NODE_NONE) {
                (void)micros_vm_page_remove(store, slot, p_node, NULL, NULL);
            }
            if (table_created) {
                release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
            }
            backend->free_frame(context, data_pa);
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        if (mapped) {
            ++store->tables[tbl].leaf_count;
        }
        ++store->stat_file_fault_pages;
        return MICROS_VM_USER_RESULT_OK;
    }

    ensure_reclaim_budget(
        store, backend, context, slot, va,
        1U + (mapped ? tables_needed_for_va(store, slot, va) : 0U),
        1U
    );
    if (micros_vm_page_free_count(store) == 0 || micros_vm_block_free_count(store) == 0) {
        return MICROS_VM_USER_RESULT_NO_SPACE;
    }
    uint64_t data_pa = 0;

    if (!backend->alloc_frame(context, &data_pa)) {
        return MICROS_VM_USER_RESULT_NO_SPACE;
    }
    if (mapped
        && !ensure_l0_table(store, backend, context, target_ep, slot, l0_key, &tbl, &table_created)) {
        backend->free_frame(context, data_pa);
        return MICROS_VM_USER_RESULT_NO_SPACE;
    }
    if (!backend->copy_from_grant(context, grant_source, grant)) {
        if (table_created) {
            release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
        }
        backend->free_frame(context, data_pa);
        return MICROS_VM_USER_RESULT_ACCESS;
    }
    if (backend->load_page(
        context, target_ep, va, data_pa, prot, MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE
    ) != MICROS_SYSCALL_ABI_OK) {
        if (table_created) {
            release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
        }
        backend->free_frame(context, data_pa);
        return MICROS_VM_USER_RESULT_STATE;
    }
    if (!micros_vm_page_insert(store, slot, va, data_pa, prot, mapped, NULL)) {
        (void)backend->unmap_page(
            context, target_ep, va, data_pa,
            mapped ? MICROS_VM_DYNAMIC_UNMAP_MAPPED : MICROS_VM_DYNAMIC_UNMAP_HIDDEN
        );
        if (table_created) {
            release_empty_l0_table(store, backend, context, target_ep, slot, l0_key);
        }
        backend->free_frame(context, data_pa);
        return MICROS_VM_USER_RESULT_NO_SPACE;
    }
    if (mapped) {
        ++store->tables[tbl].leaf_count;
    }
    ++store->stat_file_fault_pages;
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_msync_check(
    const struct micros_vm_region_store *store,
    uint16_t slot,
    const struct micros_vm_user_request *req
)
{
    uint64_t end = 0;
    uint32_t pages = 0;

    if (!align_range_in_dynamic_window(req->address, req->length, &end, &pages)) {
        return MICROS_VM_USER_RESULT_NOT_MAPPED;
    }
    return micros_vm_region_range_is_covered(store, slot, req->address, end)
        ? MICROS_VM_USER_RESULT_OK : MICROS_VM_USER_RESULT_NOT_MAPPED;
}

static enum micros_vm_user_result lock_dynamic_range(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    uint64_t start,
    uint64_t end
)
{
    static uint64_t newly_locked[(MICROS_VM_RESIDENT_PAGE_CAPACITY + 63U) / 64U];

    for (size_t i = 0U; i < sizeof(newly_locked) / sizeof(newly_locked[0]); ++i) {
        newly_locked[i] = 0U;
    }
    for (uint64_t va = start; va < end; va += MICROS_VM_DYNAMIC_PAGE_SIZE) {
        if (micros_vm_region_find_containing(store, slot, va) == MICROS_VM_NODE_NONE) {
            return MICROS_VM_USER_RESULT_NOT_MAPPED;
        }
    }
    for (uint64_t va = start; va < end; va += MICROS_VM_DYNAMIC_PAGE_SIZE) {
        uint16_t reg = micros_vm_region_find_containing(store, slot, va);
        uint32_t prot;
        uint16_t existing;
        bool need_materialize;
        bool write_split = false;

        if (reg == MICROS_VM_NODE_NONE) {
            goto rollback_not_mapped;
        }
        prot = store->regions[reg].prot;
        if (prot == MICROS_VM_PROT_NONE) {
            continue;
        }
        existing = micros_vm_page_find(store, slot, va);
        if (existing == MICROS_VM_NODE_NONE) {
            need_materialize = true;
        } else if (store->pages[existing].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            need_materialize = true;
            write_split = false;
        } else if (store->pages[existing].mapped == 0) {
            need_materialize = true;
            write_split = page_block_is_cow(store, existing)
                && (prot & MICROS_VM_PROT_WRITE) != 0;
        } else if (page_block_is_cow(store, existing) && (prot & MICROS_VM_PROT_WRITE) != 0) {
            need_materialize = true;
            write_split = true;
        } else {
            need_materialize = false;
        }
        if (
            need_materialize
            && !materialize_page(
                store, backend, context, endpoint, slot, reg, va, prot, write_split, NULL, NULL
            )
        ) {
            for (uint16_t n = 0U; n < MICROS_VM_RESIDENT_PAGE_CAPACITY; ++n) {
                if ((newly_locked[n / 64U] & (UINT64_C(1) << (n % 64U))) != 0U) {
                    micros_vm_page_set_mlocked(store, n, false);
                }
            }
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        existing = micros_vm_page_find(store, slot, va);
        if (existing != MICROS_VM_NODE_NONE
            && store->pages[existing].swap_slot == MICROS_VM_SWAP_SLOT_NONE
            && (store->pages[existing].in_use & MICROS_VM_PAGE_FLAG_MLOCKED) == 0U) {
            micros_vm_page_set_mlocked(store, existing, true);
            newly_locked[existing / 64U] |= UINT64_C(1) << (existing % 64U);
        }
    }
    return MICROS_VM_USER_RESULT_OK;

rollback_not_mapped:
    for (uint16_t n = 0U; n < MICROS_VM_RESIDENT_PAGE_CAPACITY; ++n) {
        if ((newly_locked[n / 64U] & (UINT64_C(1) << (n % 64U))) != 0U) {
            micros_vm_page_set_mlocked(store, n, false);
        }
    }
    return MICROS_VM_USER_RESULT_NOT_MAPPED;
}

static void unlock_dynamic_range(
    struct micros_vm_region_store *store,
    uint16_t slot,
    uint64_t start,
    uint64_t end
)
{
    uint16_t cur = micros_vm_page_lower_bound(store, slot, start);

    while (cur != MICROS_VM_NODE_NONE && store->pages[cur].virtual_address < end) {
        micros_vm_page_set_mlocked(store, cur, false);
        cur = micros_vm_page_next(store, cur);
    }
}

static enum micros_vm_user_result handle_mlock_or_munlock(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    const struct micros_vm_user_request *req,
    bool do_lock
)
{
    uint64_t end;

    if (
        req->length == 0
        || (req->address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || (req->length & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || req->address > UINT64_MAX - req->length
    ) {
        return MICROS_VM_USER_RESULT_RANGE;
    }
    end = req->address + req->length;
    if (micros_vm_dynamic_range_is_valid(req->address, req->length)) {
        if (!micros_vm_region_range_is_covered(store, slot, req->address, end)) {
            return MICROS_VM_USER_RESULT_NOT_MAPPED;
        }
        if (do_lock) {
            return lock_dynamic_range(store, backend, context, endpoint, slot, req->address, end);
        }
        unlock_dynamic_range(store, slot, req->address, end);
        return MICROS_VM_USER_RESULT_OK;
    }
    if (
        (req->address >= MICROS_VM_STATIC_IMAGE_HOLE_START && end <= MICROS_VM_STATIC_IMAGE_HOLE_END)
        || (req->address >= MICROS_VM_STATIC_STACK_HOLE_START && end <= MICROS_VM_STATIC_STACK_HOLE_END)
    ) {
        if (
            backend->static_range_is_mapped != NULL
            && backend->static_range_is_mapped(context, slot, req->address, end)
        ) {
            return MICROS_VM_USER_RESULT_OK;
        }
        return MICROS_VM_USER_RESULT_NOT_MAPPED;
    }
    return MICROS_VM_USER_RESULT_NOT_MAPPED;
}

static enum micros_vm_user_result handle_mlockall(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t endpoint,
    uint16_t slot,
    const struct micros_vm_user_request *req
)
{
    if (
        req->address != 0
        || req->length != 0
        || req->flags == 0
        || (req->flags & ~MICROS_VM_MCL_DEFINED_MASK) != 0
    ) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if ((req->flags & MICROS_VM_MCL_CURRENT) != 0) {
        uint16_t cur = micros_vm_region_first_overlapping(
            store, slot, MICROS_VM_DYNAMIC_MIN, MICROS_VM_DYNAMIC_LIMIT
        );

        while (cur != MICROS_VM_NODE_NONE) {
            uint64_t reg_base = store->regions[cur].base;
            uint64_t reg_end =
                reg_base + (uint64_t)store->regions[cur].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
            enum micros_vm_user_result lr =
                lock_dynamic_range(store, backend, context, endpoint, slot, reg_base, reg_end);

            if (lr != MICROS_VM_USER_RESULT_OK) {
                return lr;
            }
            cur = micros_vm_region_next(store, cur);
        }
    }
    store->processes[slot].mcl_flags = (uint8_t)req->flags;
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_munlockall(
    struct micros_vm_region_store *store,
    uint16_t slot,
    const struct micros_vm_user_request *req
)
{
    if (req->address != 0 || req->length != 0 || req->flags != 0) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    unlock_dynamic_range(store, slot, MICROS_VM_DYNAMIC_MIN, MICROS_VM_DYNAMIC_LIMIT);
    store->processes[slot].mcl_flags = 0;
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_authorize_shared(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t source,
    const struct micros_vm_user_request *req
)
{
    uint16_t target_slot = 0;

    if (backend->is_vfs_endpoint == NULL || !backend->is_vfs_endpoint(context, source)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }
    if (
        req->backing_key == 0
        || (req->prot & ~MICROS_VM_PROT_DEFINED_MASK) != 0
        || (req->prot & MICROS_VM_PROT_READ) == 0
    ) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (!backend->resolve_application(context, (micros_endpoint_t)req->reserved, &target_slot)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }
    store->processes[target_slot].shared_auth_key = req->backing_key;
    store->processes[target_slot].shared_auth_max_prot = (uint8_t)req->prot;
    store->processes[target_slot].shared_auth_active = 1;
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_query_stats(
    const struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t source,
    const struct micros_vm_user_request *req
)
{
    struct micros_vm_stats_snapshot snap;

    if (backend->is_vfs_endpoint == NULL || !backend->is_vfs_endpoint(context, source)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }
    if (
        req->reserved == 0U
        || req->reserved == MICROS_GRANT_NONE
        || req->prot != MICROS_VM_STATS_SNAPSHOT_SIZE
    ) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (backend->copy_to_grant == NULL) {
        return MICROS_VM_USER_RESULT_STATE;
    }
    dyn_zero_bytes(&snap, sizeof(snap));
    snap.version = MICROS_VM_STATS_VERSION;
    snap.size = MICROS_VM_STATS_SNAPSHOT_SIZE;
    if (backend->query_frame_stats != NULL) {
        backend->query_frame_stats(
            context,
            &snap.total_frames,
            &snap.free_frames,
            &snap.wired_frames,
            &snap.dynamic_wired_frames,
            &snap.dynamic_table_frames
        );
    }
    uint64_t total_swapped = 0;

    for (uint16_t s = 0; s < MICROS_PROCESS_CAPACITY; ++s) {
        total_swapped += store->processes[s].swapped_page_count;
    }
    snap.active_regions = store->used_regions;
    snap.resident_dynamic_pages = store->used_pages >= total_swapped
        ? store->used_pages - total_swapped : 0U;
    snap.shared_objects = store->used_objects;
    snap.shared_object_pages = store->used_object_pages;
    snap.mmap_calls = store->stat_mmap_calls;
    snap.munmap_calls = store->stat_munmap_calls;
    snap.mprotect_calls = store->stat_mprotect_calls;
    snap.page_faults = store->stat_page_faults;
    snap.demand_zero_pages = store->stat_demand_zero_pages;
    snap.cow_splits = store->stat_cow_splits;
    snap.cow_promotions = store->stat_cow_promotions;
    snap.file_fault_pages = store->stat_file_fault_pages;
    snap.shared_fault_pages = store->stat_shared_fault_pages;
    snap.fault_kills = store->stat_fault_kills;
    snap.swap_total_pages = store->swap_active ? store->swap_total_slots : 0U;
    snap.swap_used_pages = store->swap_used_slots;
    snap.swap_in_pages = store->stat_swap_in_pages;
    snap.swap_out_pages = store->stat_swap_out_pages;
    snap.clock_scans = store->stat_clock_scans;
    snap.clock_minor_faults = store->stat_clock_minor_faults;
    snap.mlocked_pages = store->stat_mlocked_pages;
    snap.oom_kills = store->stat_oom_kills;
    if (!backend->copy_to_grant(context, source, req->reserved, &snap, sizeof(snap))) {
        return MICROS_VM_USER_RESULT_ACCESS;
    }
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_query_maps(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t source,
    const struct micros_vm_user_request *req
)
{
    static struct micros_vm_maps_snapshot snap;
    micros_endpoint_t target_ep = (micros_endpoint_t)req->flags;
    uint16_t slot = 0;
    size_t static_count = 0;
    uint16_t reg;
    uint32_t total = 0;
    uint32_t out_n = 0;

    if (backend->is_vfs_endpoint == NULL || !backend->is_vfs_endpoint(context, source)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }
    if (
        target_ep == MICROS_ENDPOINT_NONE
        || target_ep == MICROS_ENDPOINT_ANY
        || req->reserved == 0U
        || req->reserved == MICROS_GRANT_NONE
        || req->prot != MICROS_VM_MAPS_SNAPSHOT_SIZE
    ) {
        return MICROS_VM_USER_RESULT_MALFORMED;
    }
    if (backend->copy_to_grant == NULL) {
        return MICROS_VM_USER_RESULT_STATE;
    }
    if (!backend->resolve_application(context, target_ep, &slot)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }

    dyn_zero_bytes(&snap, sizeof(snap));
    snap.version = MICROS_VM_MAPS_VERSION;
    snap.size = MICROS_VM_MAPS_SNAPSHOT_SIZE;
    snap.aslr_mode = store->aslr.mode;

    struct micros_vm_map_entry static_entries[8];
    bool emitted_static_image = false;
    bool emitted_static_stack = false;

    if (backend->query_static_maps != NULL) {
        backend->query_static_maps(context, slot, static_entries, 8U, &static_count);
    }

    reg = micros_vm_region_first_overlapping(store, slot, MICROS_VM_DYNAMIC_MIN, MICROS_VM_DYNAMIC_LIMIT);
    while (reg != MICROS_VM_NODE_NONE) {
        const struct micros_vm_region_node *r = &store->regions[reg];
        uint32_t kind;

        if (!emitted_static_image && r->base >= MICROS_VM_STATIC_IMAGE_HOLE_START) {
            emitted_static_image = true;
            for (size_t i = 0; i < static_count; ++i) {
                if (static_entries[i].kind == MICROS_VM_MAP_ENTRY_KIND_STACK) {
                    continue;
                }
                ++total;
                if (out_n < MICROS_VM_MAPS_MAX_ENTRIES) {
                    dyn_copy_map_entry(&snap.entries[out_n++], &static_entries[i]);
                }
            }
        }
        if (!emitted_static_stack && r->base >= MICROS_VM_STATIC_STACK_HOLE_START) {
            emitted_static_stack = true;
            for (size_t i = 0; i < static_count; ++i) {
                if (static_entries[i].kind != MICROS_VM_MAP_ENTRY_KIND_STACK) {
                    continue;
                }
                ++total;
                if (out_n < MICROS_VM_MAPS_MAX_ENTRIES) {
                    dyn_copy_map_entry(&snap.entries[out_n++], &static_entries[i]);
                }
            }
        }

        if (r->prot == MICROS_VM_PROT_NONE) {
            kind = MICROS_VM_MAP_ENTRY_KIND_GUARD;
        } else if ((r->flags & MICROS_VM_MAP_ANONYMOUS) == 0U) {
            kind = MICROS_VM_MAP_ENTRY_KIND_FILE;
        } else {
            kind = MICROS_VM_MAP_ENTRY_KIND_ANON;
        }
        ++total;
        if (out_n < MICROS_VM_MAPS_MAX_ENTRIES) {
            snap.entries[out_n++] = (struct micros_vm_map_entry){
                .start = r->base,
                .end = r->base + (uint64_t)r->page_count * MICROS_VM_DYNAMIC_PAGE_SIZE,
                .offset = (r->flags & MICROS_VM_MAP_ANONYMOUS) == 0U
                    ? ((uint64_t)r->object_page_offset * MICROS_VM_DYNAMIC_PAGE_SIZE)
                    : 0U,
                .prot = r->prot,
                .flags = r->flags,
                .kind = kind,
                .reserved = 0U,
            };
        }
        reg = micros_vm_region_next(store, reg);
    }

    if (!emitted_static_image) {
        for (size_t i = 0; i < static_count; ++i) {
            if (static_entries[i].kind == MICROS_VM_MAP_ENTRY_KIND_STACK) {
                continue;
            }
            ++total;
            if (out_n < MICROS_VM_MAPS_MAX_ENTRIES) {
                dyn_copy_map_entry(&snap.entries[out_n++], &static_entries[i]);
            }
        }
    }
    if (!emitted_static_stack) {
        for (size_t i = 0; i < static_count; ++i) {
            if (static_entries[i].kind != MICROS_VM_MAP_ENTRY_KIND_STACK) {
                continue;
            }
            ++total;
            if (out_n < MICROS_VM_MAPS_MAX_ENTRIES) {
                dyn_copy_map_entry(&snap.entries[out_n++], &static_entries[i]);
            }
        }
    }

    snap.entry_count = out_n;
    snap.total_count = total;
    if (!backend->copy_to_grant(context, source, req->reserved, &snap, sizeof(snap))) {
        return MICROS_VM_USER_RESULT_ACCESS;
    }
    return MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result handle_aslr_ctl(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t source,
    const struct micros_vm_user_request *req,
    uint64_t *mode_out
)
{
    if (backend->is_vfs_endpoint == NULL || !backend->is_vfs_endpoint(context, source)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }
    if (req->flags == MICROS_VM_ASLR_CTL_GET) {
        if (req->prot != 0U) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        *mode_out = store->aslr.mode;
        return MICROS_VM_USER_RESULT_OK;
    }
    if (req->flags == MICROS_VM_ASLR_CTL_SET) {
        if (req->prot > MICROS_VM_ASLR_FULL || !micros_vm_aslr_set_mode(&store->aslr, (uint8_t)req->prot)) {
            return MICROS_VM_USER_RESULT_RANGE;
        }
        *mode_out = store->aslr.mode;
        return MICROS_VM_USER_RESULT_OK;
    }
    return MICROS_VM_USER_RESULT_MALFORMED;
}

static void swap_heapsort_sift_down(uint32_t *a, size_t root, size_t end)
{
    while (root * 2U + 1U < end) {
        size_t child = root * 2U + 1U;
        size_t swap_idx = root;

        if (a[swap_idx] < a[child]) {
            swap_idx = child;
        }
        if (child + 1U < end && a[swap_idx] < a[child + 1U]) {
            swap_idx = child + 1U;
        }
        if (swap_idx == root) {
            return;
        }
        uint32_t tmp = a[root];
        a[root] = a[swap_idx];
        a[swap_idx] = tmp;
        root = swap_idx;
    }
}

static bool swap_blocks_are_valid_and_unique(
    struct micros_vm_region_store *store,
    uint32_t count
)
{
    uint32_t *scratch = store->swap_dedup_scratch;

    if (count == 0U || count > MICROS_VM_SWAP_MAX_SLOTS) {
        return false;
    }
    for (uint32_t i = 0U; i < count; ++i) {
        uint32_t blk = store->swap_disk_blocks[i];

        if (blk == 0U) {
            return false;
        }
        scratch[i] = blk;
    }
    if (count > 1U) {
        for (size_t start = (size_t)count / 2U; start > 0U; --start) {
            swap_heapsort_sift_down(scratch, start - 1U, (size_t)count);
        }
        for (size_t end = (size_t)count; end > 1U; --end) {
            uint32_t tmp = scratch[0];
            scratch[0] = scratch[end - 1U];
            scratch[end - 1U] = tmp;
            swap_heapsort_sift_down(scratch, 0U, end - 1U);
        }
        for (uint32_t i = 1U; i < count; ++i) {
            if (scratch[i] == scratch[i - 1U]) {
                return false;
            }
        }
    }
    return true;
}

static bool swap_backend_ready(const struct micros_vm_dynamic_backend *backend)
{
    return backend->copy_from_grant_bytes != NULL
        && backend->swap_read_block != NULL
        && backend->swap_write_block != NULL
        && backend->evict_page != NULL
        && backend->age_page != NULL
        && backend->slot_to_endpoint != NULL
        && backend->load_page != NULL;
}

static void swap_clear_staging(struct micros_vm_region_store *store)
{
    store->swap_staging_active = false;
    store->swap_staging_total = 0U;
    store->swap_staging_loaded = 0U;
}

static enum micros_vm_user_result handle_swap_ctl(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    micros_endpoint_t source,
    const struct micros_vm_user_request *req,
    uint64_t *value_out
)
{
    static struct micros_vm_swap_on_req swap_req;

    if (backend->is_vfs_endpoint == NULL || !backend->is_vfs_endpoint(context, source)) {
        return MICROS_VM_USER_RESULT_CALLER;
    }
    if (req->flags == MICROS_VM_SWAP_CTL_GET_LIMIT) {
        if (req->reserved != 0U || req->prot != 0U) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        *value_out = store->reclaim_limit;
        return MICROS_VM_USER_RESULT_OK;
    }
    if (req->flags == MICROS_VM_SWAP_CTL_SET_LIMIT) {
        if (req->prot != 0U) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        if (req->reserved != 0U
            && (req->reserved < 4U || req->reserved > MICROS_VM_PHYS_BLOCK_CAPACITY)) {
            return MICROS_VM_USER_RESULT_RANGE;
        }
        store->reclaim_limit = req->reserved;
        *value_out = store->reclaim_limit;
        return MICROS_VM_USER_RESULT_OK;
    }
    if (req->flags == MICROS_VM_SWAP_CTL_ABORT) {
        if (req->reserved != 0U || req->prot != 0U) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        swap_clear_staging(store);
        *value_out = 0U;
        return MICROS_VM_USER_RESULT_OK;
    }
    if (req->flags == MICROS_VM_SWAP_CTL_LOAD_CHUNK) {
        uint32_t byte_len = req->prot;
        uint32_t chunk_slots;
        uint32_t start_slot;
        uint32_t total_slots;

        if (
            req->reserved == 0U
            || req->reserved == MICROS_GRANT_NONE
            || byte_len == 0U
            || (byte_len & 3U) != 0U
            || req->address > UINT32_MAX
            || req->length > UINT32_MAX
        ) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        chunk_slots = byte_len / 4U;
        start_slot = (uint32_t)req->address;
        total_slots = (uint32_t)req->length;
        if (
            chunk_slots == 0U
            || chunk_slots > MICROS_VM_SWAP_CHUNK_MAX_SLOTS
            || total_slots == 0U
            || total_slots > MICROS_VM_SWAP_MAX_SLOTS
            || start_slot >= total_slots
            || chunk_slots > total_slots - start_slot
        ) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        if (store->swap_active) {
            return MICROS_VM_USER_RESULT_EXISTS;
        }
        if (!swap_backend_ready(backend)) {
            return MICROS_VM_USER_RESULT_STATE;
        }
        if (start_slot == 0U) {
            store->swap_staging_active = true;
            store->swap_staging_total = total_slots;
            store->swap_staging_loaded = 0U;
        } else if (
            !store->swap_staging_active
            || store->swap_staging_total != total_slots
            || start_slot != store->swap_staging_loaded
        ) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        if (!backend->copy_from_grant_bytes(
                context, source, req->reserved,
                &store->swap_disk_blocks[start_slot], byte_len)) {
            swap_clear_staging(store);
            return MICROS_VM_USER_RESULT_ACCESS;
        }
        store->swap_staging_loaded = start_slot + chunk_slots;
        *value_out = store->swap_staging_loaded;
        return MICROS_VM_USER_RESULT_OK;
    }
    if (req->flags == MICROS_VM_SWAP_CTL_ACTIVATE) {
        uint32_t total_slots = req->reserved;

        if (req->prot != 0U || total_slots == 0U || total_slots > MICROS_VM_SWAP_MAX_SLOTS) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        if (store->swap_active) {
            return MICROS_VM_USER_RESULT_EXISTS;
        }
        if (!swap_backend_ready(backend)) {
            return MICROS_VM_USER_RESULT_STATE;
        }
        if (
            !store->swap_staging_active
            || store->swap_staging_total != total_slots
            || store->swap_staging_loaded != total_slots
        ) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        if (!swap_blocks_are_valid_and_unique(store, total_slots)) {
            swap_clear_staging(store);
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        for (uint32_t i = total_slots; i < MICROS_VM_SWAP_MAX_SLOTS; ++i) {
            store->swap_disk_blocks[i] = 0U;
        }
        for (uint32_t i = 0U; i < MICROS_VM_SWAP_MAX_SLOTS; ++i) {
            store->swap_refcount[i] = 0U;
        }
        swap_clear_staging(store);
        store->swap_total_slots = total_slots;
        store->swap_used_slots = 0U;
        store->swap_alloc_cursor = 0U;
        store->swap_active = true;
        *value_out = store->swap_total_slots;
        return MICROS_VM_USER_RESULT_OK;
    }
    if (req->flags == MICROS_VM_SWAP_CTL_ON) {
        if (req->reserved == 0U || req->reserved == MICROS_GRANT_NONE
            || req->prot != sizeof(swap_req)) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        if (store->swap_active) {
            return MICROS_VM_USER_RESULT_EXISTS;
        }
        if (!swap_backend_ready(backend)) {
            return MICROS_VM_USER_RESULT_STATE;
        }
        if (!backend->copy_from_grant_bytes(context, source, req->reserved, &swap_req, sizeof(swap_req))) {
            return MICROS_VM_USER_RESULT_ACCESS;
        }
        if (
            swap_req.version != MICROS_VM_SWAP_HEADER_VERSION
            || swap_req.page_count == 0U
            || swap_req.page_count > MICROS_VM_SWAP_LEGACY_MAX_SLOTS
        ) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        swap_clear_staging(store);
        for (uint32_t i = 0U; i < swap_req.page_count; ++i) {
            store->swap_disk_blocks[i] = swap_req.disk_blocks[i];
        }
        if (!swap_blocks_are_valid_and_unique(store, swap_req.page_count)) {
            for (uint32_t i = 0U; i < swap_req.page_count; ++i) {
                store->swap_disk_blocks[i] = 0U;
            }
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        for (uint32_t i = swap_req.page_count; i < MICROS_VM_SWAP_MAX_SLOTS; ++i) {
            store->swap_disk_blocks[i] = 0U;
        }
        for (uint32_t i = 0U; i < MICROS_VM_SWAP_MAX_SLOTS; ++i) {
            store->swap_refcount[i] = 0U;
        }
        store->swap_total_slots = swap_req.page_count;
        store->swap_used_slots = 0U;
        store->swap_alloc_cursor = 0U;
        store->swap_active = true;
        *value_out = store->swap_total_slots;
        return MICROS_VM_USER_RESULT_OK;
    }
    if (req->flags == MICROS_VM_SWAP_CTL_OFF) {
        if (req->reserved != 0U || req->prot != 0U) {
            return MICROS_VM_USER_RESULT_MALFORMED;
        }
        if (!store->swap_active) {
            return MICROS_VM_USER_RESULT_NOT_MAPPED;
        }
        if (
            backend->slot_to_endpoint == NULL
            || backend->swap_read_block == NULL
            || backend->load_page == NULL
        ) {
            return MICROS_VM_USER_RESULT_STATE;
        }
        size_t total_swapped = 0U;
        for (uint16_t slot = 0U; slot < MICROS_PROCESS_CAPACITY; ++slot) {
            total_swapped += store->processes[slot].swapped_page_count;
        }
        if (
            total_swapped > micros_vm_block_free_count(store)
            || (total_swapped > 0U && backend->has_free_frames != NULL
                && !backend->has_free_frames(context, total_swapped))
        ) {
            return MICROS_VM_USER_RESULT_NO_SPACE;
        }
        for (uint16_t slot = 0U; slot < MICROS_PROCESS_CAPACITY; ++slot) {
            if (store->processes[slot].swapped_page_count == 0U) {
                continue;
            }
            micros_endpoint_t target_ep = MICROS_ENDPOINT_NONE;
            if (!backend->slot_to_endpoint(context, slot, &target_ep)) {
                return MICROS_VM_USER_RESULT_STATE;
            }
            uint16_t cur = micros_vm_page_lower_bound(store, slot, MICROS_VM_DYNAMIC_MIN);
            while (cur != MICROS_VM_NODE_NONE) {
                uint16_t next = micros_vm_page_next(store, cur);
                uint16_t swap_slot = store->pages[cur].swap_slot;

                if (swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
                    uint64_t va = store->pages[cur].virtual_address;
                    uint64_t data_pa = 0U;

                    if (micros_vm_block_free_count(store) == 0U
                        || !backend->alloc_frame(context, &data_pa)) {
                        return MICROS_VM_USER_RESULT_NO_SPACE;
                    }
                    if (!backend->swap_read_block(
                            context, store->swap_disk_blocks[swap_slot], NULL
                        )) {
                        backend->free_frame(context, data_pa);
                        return MICROS_VM_USER_RESULT_STATE;
                    }
                    if (backend->load_page(
                        context, target_ep, va, data_pa,
                        MICROS_VM_PROT_NONE, MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE
                    ) != MICROS_SYSCALL_ABI_OK) {
                        backend->free_frame(context, data_pa);
                        return MICROS_VM_USER_RESULT_STATE;
                    }
                    if (!micros_vm_page_restore_from_swap(
                        store, slot, cur, data_pa, MICROS_VM_PROT_NONE, false
                    )) {
                        (void)backend->unmap_page(
                            context, target_ep, va, data_pa, MICROS_VM_DYNAMIC_UNMAP_HIDDEN
                        );
                        backend->free_frame(context, data_pa);
                        return MICROS_VM_USER_RESULT_STATE;
                    }
                    ++store->stat_swap_in_pages;
                }
                cur = next;
            }
        }
        if (store->swap_used_slots != 0U) {
            return MICROS_VM_USER_RESULT_STATE;
        }
        store->swap_active = false;
        store->swap_total_slots = 0U;
        store->swap_used_slots = 0U;
        store->swap_alloc_cursor = 0U;
        for (uint32_t i = 0U; i < MICROS_VM_SWAP_MAX_SLOTS; ++i) {
            store->swap_disk_blocks[i] = 0U;
            store->swap_refcount[i] = 0U;
        }
        *value_out = 0U;
        return MICROS_VM_USER_RESULT_OK;
    }
    return MICROS_VM_USER_RESULT_MALFORMED;
}

void micros_vm_dynamic_handle_user_message(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
)
{
    struct micros_vm_user_request decoded;
    enum micros_vm_user_result result;
    uint16_t slot = 0;
    uint64_t mapped_address = 0;

    result = micros_vm_user_decode_request(request, &decoded);
    if (result != MICROS_VM_USER_RESULT_OK) {
        micros_vm_user_encode_reply(request->type, result, 0, reply);
        return;
    }
    if (decoded.type == MICROS_VM_MESSAGE_AUTHORIZE_SHARED) {
        result = handle_authorize_shared(store, backend, context, request->source, &decoded);
        micros_vm_user_encode_reply(decoded.type, result, 0, reply);
        return;
    }
    if (decoded.type == MICROS_VM_MESSAGE_QUERY_STATS) {
        result = handle_query_stats(store, backend, context, request->source, &decoded);
        micros_vm_user_encode_reply(decoded.type, result, 0, reply);
        return;
    }
    if (decoded.type == MICROS_VM_MESSAGE_QUERY_MAPS) {
        result = handle_query_maps(store, backend, context, request->source, &decoded);
        micros_vm_user_encode_reply(decoded.type, result, 0, reply);
        return;
    }
    if (decoded.type == MICROS_VM_MESSAGE_ASLR_CTL) {
        uint64_t aslr_mode = 0U;

        result = handle_aslr_ctl(store, backend, context, request->source, &decoded, &aslr_mode);
        micros_vm_user_encode_reply(decoded.type, result, aslr_mode, reply);
        return;
    }
    if (decoded.type == MICROS_VM_MESSAGE_SWAP_CTL) {
        uint64_t swap_val = 0U;

        result = handle_swap_ctl(store, backend, context, request->source, &decoded, &swap_val);
        micros_vm_user_encode_reply(decoded.type, result, swap_val, reply);
        return;
    }
    if (decoded.type == MICROS_VM_MESSAGE_POPULATE_PAGE) {
        bool from_vfs = backend->is_vfs_endpoint != NULL
            && backend->is_vfs_endpoint(context, request->source);
        result = handle_populate_page(store, backend, context, request->source, from_vfs, &decoded);
        micros_vm_user_encode_reply(decoded.type, result, 0, reply);
        return;
    }
    if (!backend->resolve_application(context, request->source, &slot)) {
        micros_vm_user_encode_reply(decoded.type, MICROS_VM_USER_RESULT_CALLER, 0, reply);
        return;
    }
    if (decoded.type == MICROS_VM_MESSAGE_MMAP) {
        result = handle_mmap(store, backend, context, request->source, slot, &decoded, &mapped_address);
        if (result == MICROS_VM_USER_RESULT_OK) {
            ++store->stat_mmap_calls;
        }
    } else if (decoded.type == MICROS_VM_MESSAGE_MUNMAP) {
        result = handle_munmap(store, backend, context, request->source, slot, &decoded);
        if (result == MICROS_VM_USER_RESULT_OK) {
            ++store->stat_munmap_calls;
        }
    } else if (decoded.type == MICROS_VM_MESSAGE_MPROTECT) {
        result = handle_mprotect(store, backend, context, request->source, slot, &decoded);
        if (result == MICROS_VM_USER_RESULT_OK) {
            ++store->stat_mprotect_calls;
        }
    } else if (decoded.type == MICROS_VM_MESSAGE_MLOCK) {
        result = handle_mlock_or_munlock(store, backend, context, request->source, slot, &decoded, true);
    } else if (decoded.type == MICROS_VM_MESSAGE_MUNLOCK) {
        result = handle_mlock_or_munlock(store, backend, context, request->source, slot, &decoded, false);
    } else if (decoded.type == MICROS_VM_MESSAGE_MLOCKALL) {
        result = handle_mlockall(store, backend, context, request->source, slot, &decoded);
    } else if (decoded.type == MICROS_VM_MESSAGE_MUNLOCKALL) {
        result = handle_munlockall(store, slot, &decoded);
    } else {
        result = handle_msync_check(store, slot, &decoded);
    }
    micros_vm_user_encode_reply(decoded.type, result, mapped_address, reply);
}

bool micros_vm_dynamic_handle_page_fault(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    const struct micros_vm_page_fault_info *fault
)
{
    uint16_t slot = 0;
    uint64_t page_va;
    uint16_t reg;

    if (
        store == NULL
        || backend == NULL
        || fault == NULL
        || fault->version != MICROS_VM_PAGE_FAULT_INFO_VERSION
        || fault->size != MICROS_VM_PAGE_FAULT_INFO_SIZE
        || fault->fault_token == 0
    ) {
        return false;
    }
    ++store->stat_page_faults;
    if (!backend->resolve_application(context, fault->endpoint, &slot)) {
        ++store->stat_fault_kills;
        return backend->fault_kill(context, fault->endpoint, fault->fault_token, fault->cause)
            == MICROS_SYSCALL_ABI_OK;
    }
    page_va = fault->fault_address & ~(uint64_t)(MICROS_VM_DYNAMIC_PAGE_SIZE - 1U);
    reg = micros_vm_region_find_containing(store, slot, page_va);
    if (reg == MICROS_VM_NODE_NONE || !fault_allowed_by_prot(fault->cause, store->regions[reg].prot)) {
        ++store->stat_fault_kills;
        return backend->fault_kill(context, fault->endpoint, fault->fault_token, fault->cause)
            == MICROS_SYSCALL_ABI_OK;
    }
    bool oom = false;
    bool retry = false;
    if (!materialize_page(
        store, backend, context, fault->endpoint, slot, reg, page_va,
        store->regions[reg].prot, fault->cause == FAULT_CAUSE_STORE_PAGE, &oom, &retry
    )) {
        if (retry) {
            /* BLK endpoint rotated mid-swap-in; resume thread to re-fault cleanly after
             * VM receives PM's MICROS_VM_CONTROL_UPDATE_BLK rotation message. */
            return backend->fault_resume(context, fault->endpoint, fault->fault_token)
                == MICROS_SYSCALL_ABI_OK;
        }
        uint32_t kill_cause = oom ? MICROS_FAULT_CAUSE_OOM : fault->cause;
        if (oom) {
            ++store->stat_oom_kills;
        }
        ++store->stat_fault_kills;
        return backend->fault_kill(context, fault->endpoint, fault->fault_token, kill_cause)
            == MICROS_SYSCALL_ABI_OK;
    }
    return backend->fault_resume(context, fault->endpoint, fault->fault_token)
        == MICROS_SYSCALL_ABI_OK;
}

static bool release_process_dynamic_state(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t process_slot,
    bool is_exec,
    micros_endpoint_t caller_endpoint,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    if (store == NULL || backend == NULL || process_slot >= MICROS_PROCESS_CAPACITY) {
        return false;
    }

    /* 1. Unmap every resident, hidden, and swapped dynamic page. */
    uint16_t cur = micros_vm_page_lower_bound(store, process_slot, MICROS_VM_DYNAMIC_MIN);
    while (cur != MICROS_VM_NODE_NONE) {
        uint16_t next = micros_vm_page_next(store, cur);
        uint64_t va = store->pages[cur].virtual_address;

        if (store->pages[cur].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            (void)micros_vm_page_remove(store, process_slot, cur, NULL, NULL);
            cur = next;
            continue;
        }

        uint64_t pa = store->phys_blocks[store->pages[cur].phys_block].physical_address;
        bool was_mapped = store->pages[cur].mapped != 0;
        uint32_t flags = was_mapped ? MICROS_VM_DYNAMIC_UNMAP_MAPPED : MICROS_VM_DYNAMIC_UNMAP_HIDDEN;
        uint64_t freed_pa = 0;
        bool block_freed = false;
        enum micros_syscall_abi_result unmap_status = is_exec
            ? backend->unmap_page(context, caller_endpoint, va, pa, flags)
            : backend->exit_unmap_page(
                context, exit_token, load_token, mapping_generation, va, pa, flags
            );

        if (unmap_status != MICROS_SYSCALL_ABI_OK) {
            return false;
        }
        (void)micros_vm_page_remove(store, process_slot, cur, &freed_pa, &block_freed);
        if (was_mapped) {
            uint32_t l0_key = va_l0_table_key(va);
            uint16_t tbl = micros_vm_table_find(store, process_slot, l0_key);
            if (tbl != MICROS_VM_NODE_NONE && store->tables[tbl].leaf_count > 0) {
                --store->tables[tbl].leaf_count;
            }
        }
        if (block_freed && freed_pa != 0) {
            backend->free_frame(context, freed_pa);
        }
        cur = next;
    }

    /* 2. Remove every dynamic L0 page table (< L1_FLAG) before dynamic L1 page tables (>= L1_FLAG). */
    while (store->processes[process_slot].table_root != MICROS_VM_NODE_NONE) {
        uint16_t tbl = micros_vm_table_first(store, process_slot);
        uint32_t key = store->tables[tbl].table_key;
        uint64_t pa = store->tables[tbl].physical_address;
        enum micros_syscall_abi_result remove_status;

        if (store->tables[tbl].leaf_count != 0) {
            return false;
        }
        remove_status = is_exec
            ? backend->remove_table(context, caller_endpoint, key, pa)
            : backend->exit_remove_table(
                context, exit_token, load_token, mapping_generation, key, pa
            );
        if (remove_status != MICROS_SYSCALL_ABI_OK) {
            return false;
        }
        if (!micros_vm_table_remove(store, process_slot, tbl)) {
            return false;
        }
        if (!micros_vm_table_key_is_l1(key)) {
            uint16_t root_index = micros_vm_table_key_l0_root(key);

            if (root_index != MICROS_VM_STATIC_ROOT_INDEX) {
                uint16_t l1_tbl = micros_vm_table_find(
                    store, process_slot, micros_vm_table_key_for_l1(root_index)
                );

                if (l1_tbl != MICROS_VM_NODE_NONE && store->tables[l1_tbl].leaf_count > 0U) {
                    --store->tables[l1_tbl].leaf_count;
                }
            }
        }
        backend->free_frame(context, pa);
    }

    /* 3. Remove all remaining region nodes (draining sole-ref shared objects) and reset hint + shared_auth. */
    while (store->processes[process_slot].region_root != MICROS_VM_NODE_NONE) {
        uint16_t reg = store->processes[process_slot].region_root;
        if (!remove_region_and_drain_object(store, backend, context, process_slot, reg)) {
            return false;
        }
    }
    store->processes[process_slot].next_hint = MICROS_VM_DYNAMIC_BASE;
    store->processes[process_slot].aslr_initialized = 0;
    store->processes[process_slot].shared_auth_active = 0;
    store->processes[process_slot].shared_auth_key = 0;
    store->processes[process_slot].shared_auth_max_prot = 0;
    store->processes[process_slot].mcl_flags = 0;
    if (!is_exec) {
        store->processes[process_slot].rlim_as_bytes = UINT64_MAX;
        store->processes[process_slot].rlim_data_bytes = UINT64_MAX;
        store->processes[process_slot].sandbox_flags = 0U;
        store->processes[process_slot].sandbox_promises = 0U;
        store->processes[process_slot].cgroup_id = 0U;
    }
    return true;
}

bool micros_vm_dynamic_release_process_exit(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t process_slot,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    return release_process_dynamic_state(
        store, backend, context, process_slot, false,
        MICROS_ENDPOINT_NONE, exit_token, load_token, mapping_generation
    );
}

bool micros_vm_dynamic_release_process_exec(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t process_slot,
    micros_endpoint_t caller_endpoint
)
{
    return release_process_dynamic_state(
        store, backend, context, process_slot, true,
        caller_endpoint, 0, 0, 0
    );
}

static void release_fork_staging_tables(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    size_t start_index,
    size_t count
)
{
    size_t index;

    for (index = start_index; index < count; ++index) {
        if (store->fork_staging_tables[index] != 0) {
            backend->free_frame(context, store->fork_staging_tables[index]);
            store->fork_staging_tables[index] = 0;
        }
    }
}

bool micros_vm_dynamic_clone_fork(
    struct micros_vm_region_store *store,
    const struct micros_vm_dynamic_backend *backend,
    void *context,
    uint16_t parent_slot,
    uint16_t child_slot,
    micros_endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    enum micros_vm_control_result *result_out
)
{
    const struct micros_vm_process_dynamic *parent;
    const struct micros_vm_process_dynamic *child;
    uint32_t needed_pages;
    uint32_t table_count;
    size_t alloc_count;
    size_t table_index = 0;
    size_t page_index = 0;
    uint16_t cur;

    if (result_out == NULL) {
        return false;
    }
    *result_out = MICROS_VM_CONTROL_RESULT_STATE;
    if (
        store == NULL
        || backend == NULL
        || backend->alloc_frame == NULL
        || backend->free_frame == NULL
        || backend->fork_install_table == NULL
        || backend->fork_share_page == NULL
        || parent_slot >= MICROS_PROCESS_CAPACITY
        || child_slot >= MICROS_PROCESS_CAPACITY
        || parent_slot == child_slot
        || child_load_token == 0
        || child_mapping_generation == 0
    ) {
        return true;
    }
    parent = &store->processes[parent_slot];
    child = &store->processes[child_slot];
    if (
        child->region_count != 0
        || child->mapped_page_count != 0
        || child->hidden_page_count != 0
        || child->swapped_page_count != 0
        || child->table_count != 0
    ) {
        return true;
    }
    needed_pages = parent->mapped_page_count + parent->hidden_page_count + parent->swapped_page_count;
    table_count = parent->table_count;
    if (parent->region_count == 0 && needed_pages == 0 && table_count == 0) {
        store->processes[child_slot].next_hint = parent->next_hint;
        store->processes[child_slot].aslr_initialized = parent->aslr_initialized;
        store->processes[child_slot].rlim_as_bytes = parent->rlim_as_bytes;
        store->processes[child_slot].rlim_data_bytes = parent->rlim_data_bytes;
        store->processes[child_slot].sandbox_flags = parent->sandbox_flags;
        store->processes[child_slot].sandbox_promises = parent->sandbox_promises;
        store->processes[child_slot].cgroup_id = parent->cgroup_id;
        *result_out = MICROS_VM_CONTROL_RESULT_OK;
        return true;
    }
    if (table_count > 0U) {
        ensure_reclaim_budget(store, backend, context, parent_slot, 0U, table_count, 0U);
    }
    if (
        (parent->cgroup_id < MICROS_CGROUP_CAPACITY
            && store->cgroup_pages_max[parent->cgroup_id] != 0U
            && (uint64_t)store->cgroup_pages_used[parent->cgroup_id] + (uint64_t)needed_pages
                > (uint64_t)store->cgroup_pages_max[parent->cgroup_id])
        || parent->region_count > micros_vm_region_free_count(store)
        || needed_pages > micros_vm_page_free_count(store)
        || table_count > micros_vm_table_free_count(store)
        || table_count > MICROS_VM_DYNAMIC_TABLE_CAPACITY / 2
        || (backend->has_free_frames != NULL
            && !backend->has_free_frames(context, table_count))
    ) {
        *result_out = MICROS_VM_CONTROL_RESULT_NO_SPACE;
        return true;
    }

    /* Preflight all parent dynamic pages for refcount saturation and store integrity
     * before performing any allocation or mutation. */
    cur = micros_vm_page_lower_bound(store, parent_slot, MICROS_VM_DYNAMIC_MIN);
    while (cur != MICROS_VM_NODE_NONE) {
        uint16_t next = micros_vm_page_next(store, cur);

        if (store->pages[cur].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            uint16_t sslot = store->pages[cur].swap_slot;
            if (!store->swap_active || sslot >= store->swap_total_slots
                || store->swap_refcount[sslot] == 0U) {
                return false;
            }
            if (store->swap_refcount[sslot] == UINT16_MAX) {
                *result_out = MICROS_VM_CONTROL_RESULT_NO_SPACE;
                return true;
            }
            cur = next;
            continue;
        }
        uint16_t phys_block = store->pages[cur].phys_block;

        if (
            phys_block >= MICROS_VM_PHYS_BLOCK_CAPACITY
            || store->phys_blocks[phys_block].ref_count == 0
            || (store->pages[cur].mapped != 0
                && micros_vm_table_find(
                       store, parent_slot, va_l0_table_key(store->pages[cur].virtual_address)
                   ) == MICROS_VM_NODE_NONE)
        ) {
            return false;
        }
        if (store->phys_blocks[phys_block].ref_count == UINT32_MAX) {
            *result_out = MICROS_VM_CONTROL_RESULT_NO_SPACE;
            return true;
        }
        cur = next;
    }

    /* Pre-check shared_object refcount overflow across all parent regions. */
    cur = micros_vm_region_first_overlapping(
        store, parent_slot, MICROS_VM_DYNAMIC_MIN, MICROS_VM_DYNAMIC_LIMIT
    );
    while (cur != MICROS_VM_NODE_NONE) {
        uint16_t sobj = store->regions[cur].shared_object;
        if (sobj != MICROS_VM_NODE_NONE) {
            if (sobj >= MICROS_VM_SHARED_OBJECT_CAPACITY || !store->shared_objects[sobj].in_use) {
                return false;
            }
            if (store->shared_objects[sobj].ref_count > UINT32_MAX - parent->region_count) {
                *result_out = MICROS_VM_CONTROL_RESULT_NO_SPACE;
                return true;
            }
        }
        cur = micros_vm_region_next(store, cur);
    }

    /* Pre-allocate all dynamic L1 + L0 table frames up front so OOM cannot occur mid-clone. */
    for (alloc_count = 0; alloc_count < table_count; ++alloc_count) {
        store->fork_staging_tables[alloc_count] = 0;
        if (!backend->alloc_frame(context, &store->fork_staging_tables[alloc_count])) {
            release_fork_staging_tables(store, backend, context, 0, alloc_count);
            *result_out = MICROS_VM_CONTROL_RESULT_NO_SPACE;
            return true;
        }
    }

    /* 1. Install matching empty dynamic L1 tables first, then dynamic L0 tables in child. */
    for (int pass = 0; pass < 2; ++pass) {
        bool want_l1 = pass == 0;

        cur = micros_vm_table_first(store, parent_slot);
        while (cur != MICROS_VM_NODE_NONE) {
            uint16_t next = micros_vm_table_next(store, cur);
            uint32_t key = store->tables[cur].table_key;
            uint64_t table_pa;

            if (micros_vm_table_key_is_l1(key) != want_l1) {
                cur = next;
                continue;
            }
            if (table_index >= table_count) {
                release_fork_staging_tables(store, backend, context, table_index, table_count);
                return false;
            }
            table_pa = store->fork_staging_tables[table_index];
            if (
                backend->fork_install_table(
                    context, child_load_token, child_mapping_generation, key, table_pa
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                release_fork_staging_tables(store, backend, context, table_index, table_count);
                if (table_index == 0) {
                    *result_out = MICROS_VM_CONTROL_RESULT_STATE;
                    return true;
                }
                return false;
            }
            store->fork_staging_tables[table_index] = 0;
            if (!micros_vm_table_insert(store, child_slot, key, table_pa, NULL)) {
                release_fork_staging_tables(store, backend, context, table_index + 1, table_count);
                return false;
            }
            if (!want_l1) {
                uint16_t root_index = micros_vm_table_key_l0_root(key);

                if (root_index != MICROS_VM_STATIC_ROOT_INDEX) {
                    uint16_t l1_tbl = micros_vm_table_find(
                        store, child_slot, micros_vm_table_key_for_l1(root_index)
                    );

                    if (l1_tbl == MICROS_VM_NODE_NONE) {
                        release_fork_staging_tables(store, backend, context, table_index + 1, table_count);
                        return false;
                    }
                    ++store->tables[l1_tbl].leaf_count;
                }
            }
            ++table_index;
            cur = next;
        }
    }
    if (table_index != table_count) {
        release_fork_staging_tables(store, backend, context, table_index, table_count);
        return false;
    }

    /* 2. Share every resident, hidden, and swapped dynamic page.
     * Set child's cgroup_id up front so page inserts charge the inherited cgroup. */
    store->processes[child_slot].cgroup_id = parent->cgroup_id;
    cur = micros_vm_page_lower_bound(store, parent_slot, MICROS_VM_DYNAMIC_MIN);
    while (cur != MICROS_VM_NODE_NONE) {
        uint16_t next = micros_vm_page_next(store, cur);
        uint64_t va = store->pages[cur].virtual_address;

        if (store->pages[cur].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            if (!micros_vm_page_insert_swapped(
                store, child_slot, va, store->pages[cur].swap_slot, NULL
            )) {
                return false;
            }
            ++page_index;
            cur = next;
            continue;
        }
        uint16_t phys_block = store->pages[cur].phys_block;
        uint64_t pa = store->phys_blocks[phys_block].physical_address;
        bool was_mapped = store->pages[cur].mapped != 0;
        bool is_shared_rw = page_block_is_shared_rw(store, cur);
        uint32_t share_flags = was_mapped
            ? MICROS_VM_DYNAMIC_FORK_SHARE_MAPPED : MICROS_VM_DYNAMIC_FORK_SHARE_HIDDEN;
        uint32_t child_prot = was_mapped
            ? (is_shared_rw ? store->pages[cur].prot : (store->pages[cur].prot & ~MICROS_VM_PROT_WRITE))
            : MICROS_VM_PROT_NONE;

        if (
            backend->fork_share_page(
                context, parent_endpoint, child_load_token, child_mapping_generation,
                va, pa, share_flags
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            if (page_index == 0 && table_count == 0) {
                *result_out = MICROS_VM_CONTROL_RESULT_STATE;
                return true;
            }
            return false;
        }
        if (was_mapped && !is_shared_rw) {
            store->pages[cur].prot = (uint8_t)child_prot;
        }
        if (!micros_vm_page_insert_shared(
            store, child_slot, va, phys_block, child_prot, was_mapped, NULL
        )) {
            return false;
        }
        if (was_mapped) {
            uint16_t tbl = micros_vm_table_find(store, child_slot, va_l0_table_key(va));
            if (tbl == MICROS_VM_NODE_NONE) {
                return false;
            }
            ++store->tables[tbl].leaf_count;
        }
        ++page_index;
        cur = next;
    }

    /* 3. Clone all dynamic region descriptors (pure in-memory, pre-validated capacity). */
    cur = micros_vm_region_first_overlapping(
        store, parent_slot, MICROS_VM_DYNAMIC_MIN, MICROS_VM_DYNAMIC_LIMIT
    );
    while (cur != MICROS_VM_NODE_NONE) {
        uint16_t next = micros_vm_region_next(store, cur);
        const struct micros_vm_region_node *reg = &store->regions[cur];
        uint16_t sobj = reg->shared_object;

        if (sobj != MICROS_VM_NODE_NONE && !micros_vm_shared_object_retain(store, sobj)) {
            return false;
        }
        if (!micros_vm_region_insert_ext(
            store, child_slot, reg->base, reg->page_count, reg->prot, reg->max_prot,
            reg->flags, sobj, reg->object_page_offset, NULL
        )) {
            if (sobj != MICROS_VM_NODE_NONE) {
                micros_vm_shared_object_release(store, sobj);
            }
            return false;
        }
        cur = next;
    }
    store->processes[child_slot].next_hint = parent->next_hint;
    store->processes[child_slot].aslr_initialized = parent->aslr_initialized;
    store->processes[child_slot].mcl_flags = 0;
    store->processes[child_slot].rlim_as_bytes = parent->rlim_as_bytes;
    store->processes[child_slot].rlim_data_bytes = parent->rlim_data_bytes;
    store->processes[child_slot].sandbox_flags = parent->sandbox_flags;
    store->processes[child_slot].sandbox_promises = parent->sandbox_promises;
    *result_out = MICROS_VM_CONTROL_RESULT_OK;
    return true;
}

bool micros_vm_dynamic_set_rlimit(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t rlim_as_bytes,
    uint64_t rlim_data_bytes
)
{
    if (store == NULL || process_slot >= MICROS_PROCESS_CAPACITY) {
        return false;
    }
    store->processes[process_slot].rlim_as_bytes = rlim_as_bytes;
    store->processes[process_slot].rlim_data_bytes = rlim_data_bytes;
    return true;
}

bool micros_vm_dynamic_set_sandbox(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint32_t sandbox_flags,
    uint32_t sandbox_promises
)
{
    if (
        store == NULL
        || process_slot >= MICROS_PROCESS_CAPACITY
        || (sandbox_flags & ~MICROS_SANDBOX_FLAG_DEFINED_MASK) != 0U
        || (sandbox_promises & ~MICROS_PLEDGE_DEFINED_MASK) != 0U
    ) {
        return false;
    }
    store->processes[process_slot].sandbox_flags = sandbox_flags;
    store->processes[process_slot].sandbox_promises = sandbox_promises;
    return true;
}

bool micros_vm_dynamic_cgroup_set_limit(
    struct micros_vm_region_store *store,
    uint8_t cgroup_id,
    uint32_t memory_max_pages
)
{
    if (store == NULL || cgroup_id >= MICROS_CGROUP_CAPACITY) {
        return false;
    }
    store->cgroup_pages_max[cgroup_id] = memory_max_pages;
    return true;
}

bool micros_vm_dynamic_cgroup_attach(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint8_t new_cgroup_id
)
{
    if (
        store == NULL
        || process_slot >= MICROS_PROCESS_CAPACITY
        || new_cgroup_id >= MICROS_CGROUP_CAPACITY
    ) {
        return false;
    }
    uint8_t old_cg = store->processes[process_slot].cgroup_id;
    if (old_cg == new_cgroup_id) {
        return true;
    }
    uint32_t pages = store->processes[process_slot].mapped_page_count
        + store->processes[process_slot].hidden_page_count
        + store->processes[process_slot].swapped_page_count;
    if (old_cg < MICROS_CGROUP_CAPACITY) {
        if (store->cgroup_pages_used[old_cg] >= pages) {
            store->cgroup_pages_used[old_cg] -= pages;
        } else {
            store->cgroup_pages_used[old_cg] = 0U;
        }
    }
    store->processes[process_slot].cgroup_id = new_cgroup_id;
    store->cgroup_pages_used[new_cgroup_id] += pages;
    return true;
}

bool micros_vm_dynamic_cgroup_query(
    const struct micros_vm_region_store *store,
    uint8_t cgroup_id,
    uint32_t *pages_used_out,
    uint32_t *pages_max_out,
    uint32_t *oom_kills_out
)
{
    if (store == NULL || cgroup_id >= MICROS_CGROUP_CAPACITY) {
        return false;
    }
    if (pages_used_out != NULL) {
        *pages_used_out = store->cgroup_pages_used[cgroup_id];
    }
    if (pages_max_out != NULL) {
        *pages_max_out = store->cgroup_pages_max[cgroup_id];
    }
    if (oom_kills_out != NULL) {
        *oom_kills_out = store->cgroup_oom_kills[cgroup_id];
    }
    return true;
}

bool micros_vm_dynamic_cgroup_reset(
    struct micros_vm_region_store *store,
    uint8_t cgroup_id
)
{
    if (store == NULL || cgroup_id == 0U || cgroup_id >= MICROS_CGROUP_CAPACITY) {
        return false;
    }
    if (store->cgroup_pages_used[cgroup_id] != 0U) {
        return false;
    }
    store->cgroup_pages_max[cgroup_id] = 0U;
    store->cgroup_oom_kills[cgroup_id] = 0U;
    return true;
}
