#include "servers/vm/vm_region.h"

#include <stddef.h>
#include <stdint.h>

static void zero_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;

    for (size_t i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

static bool valid_slot(uint16_t slot)
{
    return slot < MICROS_PROCESS_CAPACITY;
}

static bool valid_region_bounds(uint64_t base, uint32_t page_count)
{
    uint64_t bytes;

    if (
        page_count == 0
        || (base & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
    ) {
        return false;
    }
    bytes = (uint64_t)page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
    return micros_vm_dynamic_range_is_valid(base, bytes);
}

static bool region_flags_are_private_anon(uint32_t flags)
{
    return (flags & (MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS))
        == (MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS);
}

static uint64_t region_end(const struct micros_vm_region_node *node)
{
    return node->base + (uint64_t)node->page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
}

/* =========================================================================
 * Generic iterative AVL helpers generated cleanly per pool type
 * ========================================================================= */

#define DEFINE_AVL_OPS(PREFIX, NODE_T, ARRAY, CAPACITY, KEY_T, KEY_FIELD) \
    static int8_t PREFIX##_height(const NODE_T *pool, uint16_t idx) \
    { \
        return idx == MICROS_VM_NODE_NONE ? 0 : pool[idx].height; \
    } \
    static void PREFIX##_update_height(NODE_T *pool, uint16_t idx) \
    { \
        int8_t lh = PREFIX##_height(pool, pool[idx].left); \
        int8_t rh = PREFIX##_height(pool, pool[idx].right); \
        pool[idx].height = (int8_t)((lh > rh ? lh : rh) + 1); \
    } \
    static int PREFIX##_balance_factor(const NODE_T *pool, uint16_t idx) \
    { \
        return (int)PREFIX##_height(pool, pool[idx].left) \
            - (int)PREFIX##_height(pool, pool[idx].right); \
    } \
    static void PREFIX##_replace_child( \
        NODE_T *pool, uint16_t *root, uint16_t parent, uint16_t old_child, uint16_t new_child \
    ) \
    { \
        if (parent == MICROS_VM_NODE_NONE) { \
            *root = new_child; \
        } else if (pool[parent].left == old_child) { \
            pool[parent].left = new_child; \
        } else { \
            pool[parent].right = new_child; \
        } \
        if (new_child != MICROS_VM_NODE_NONE) { \
            pool[new_child].parent = parent; \
        } \
    } \
    static uint16_t PREFIX##_rotate_left(NODE_T *pool, uint16_t *root, uint16_t x) \
    { \
        uint16_t y = pool[x].right; \
        uint16_t b = pool[y].left; \
        uint16_t p = pool[x].parent; \
        pool[x].right = b; \
        if (b != MICROS_VM_NODE_NONE) { \
            pool[b].parent = x; \
        } \
        pool[y].left = x; \
        pool[x].parent = y; \
        PREFIX##_replace_child(pool, root, p, x, y); \
        PREFIX##_update_height(pool, x); \
        PREFIX##_update_height(pool, y); \
        return y; \
    } \
    static uint16_t PREFIX##_rotate_right(NODE_T *pool, uint16_t *root, uint16_t y) \
    { \
        uint16_t x = pool[y].left; \
        uint16_t b = pool[x].right; \
        uint16_t p = pool[y].parent; \
        pool[y].left = b; \
        if (b != MICROS_VM_NODE_NONE) { \
            pool[b].parent = y; \
        } \
        pool[x].right = y; \
        pool[y].parent = x; \
        PREFIX##_replace_child(pool, root, p, y, x); \
        PREFIX##_update_height(pool, y); \
        PREFIX##_update_height(pool, x); \
        return x; \
    } \
    static void PREFIX##_rebalance_up(NODE_T *pool, uint16_t *root, uint16_t start) \
    { \
        uint16_t cur = start; \
        while (cur != MICROS_VM_NODE_NONE) { \
            PREFIX##_update_height(pool, cur); \
            int bf = PREFIX##_balance_factor(pool, cur); \
            if (bf > 1) { \
                if (PREFIX##_balance_factor(pool, pool[cur].left) < 0) { \
                    (void)PREFIX##_rotate_left(pool, root, pool[cur].left); \
                } \
                cur = PREFIX##_rotate_right(pool, root, cur); \
            } else if (bf < -1) { \
                if (PREFIX##_balance_factor(pool, pool[cur].right) > 0) { \
                    (void)PREFIX##_rotate_right(pool, root, pool[cur].right); \
                } \
                cur = PREFIX##_rotate_left(pool, root, cur); \
            } \
            cur = pool[cur].parent; \
        } \
    } \
    static uint16_t PREFIX##_min(const NODE_T *pool, uint16_t node) \
    { \
        while (node != MICROS_VM_NODE_NONE && pool[node].left != MICROS_VM_NODE_NONE) { \
            node = pool[node].left; \
        } \
        return node; \
    } \
    static uint16_t PREFIX##_next_node(const NODE_T *pool, uint16_t node) \
    { \
        if (node == MICROS_VM_NODE_NONE) { \
            return MICROS_VM_NODE_NONE; \
        } \
        if (pool[node].right != MICROS_VM_NODE_NONE) { \
            return PREFIX##_min(pool, pool[node].right); \
        } \
        uint16_t p = pool[node].parent; \
        while (p != MICROS_VM_NODE_NONE && node == pool[p].right) { \
            node = p; \
            p = pool[p].parent; \
        } \
        return p; \
    } \
    static void PREFIX##_bst_unlink(NODE_T *pool, uint16_t *root, uint16_t node) \
    { \
        uint16_t rebalance_from; \
        if (pool[node].left == MICROS_VM_NODE_NONE) { \
            rebalance_from = pool[node].parent; \
            PREFIX##_replace_child(pool, root, pool[node].parent, node, pool[node].right); \
        } else if (pool[node].right == MICROS_VM_NODE_NONE) { \
            rebalance_from = pool[node].parent; \
            PREFIX##_replace_child(pool, root, pool[node].parent, node, pool[node].left); \
        } else { \
            uint16_t succ = PREFIX##_min(pool, pool[node].right); \
            uint16_t succ_parent = pool[succ].parent; \
            uint16_t succ_right = pool[succ].right; \
            if (succ_parent != node) { \
                PREFIX##_replace_child(pool, root, succ_parent, succ, succ_right); \
                pool[succ].right = pool[node].right; \
                pool[pool[succ].right].parent = succ; \
                rebalance_from = succ_parent; \
            } else { \
                rebalance_from = succ; \
            } \
            PREFIX##_replace_child(pool, root, pool[node].parent, node, succ); \
            pool[succ].left = pool[node].left; \
            pool[pool[succ].left].parent = succ; \
            pool[succ].height = pool[node].height; \
        } \
        PREFIX##_rebalance_up(pool, root, rebalance_from); \
    } \
    static bool PREFIX##_validate_tree( \
        const NODE_T *pool, uint16_t root, uint32_t expected_count, \
        bool (*extra_check)(const NODE_T *node, const NODE_T *prev, void *ctx), void *ctx \
    ) \
    { \
        uint32_t visited = 0; \
        if (root == MICROS_VM_NODE_NONE) { \
            return expected_count == 0; \
        } \
        if (root >= CAPACITY || !pool[root].in_use || pool[root].parent != MICROS_VM_NODE_NONE) { \
            return false; \
        } \
        /* Iterative in-order + exact height/balance check */ \
        uint16_t cur = PREFIX##_min(pool, root); \
        const NODE_T *prev = NULL; \
        while (cur != MICROS_VM_NODE_NONE) { \
            if (cur >= CAPACITY || !pool[cur].in_use || visited >= CAPACITY) { \
                return false; \
            } \
            const NODE_T *n = &pool[cur]; \
            if (n->left != MICROS_VM_NODE_NONE) { \
                if (n->left >= CAPACITY || !pool[n->left].in_use || pool[n->left].parent != cur) { \
                    return false; \
                } \
            } \
            if (n->right != MICROS_VM_NODE_NONE) { \
                if (n->right >= CAPACITY || !pool[n->right].in_use || pool[n->right].parent != cur) { \
                    return false; \
                } \
            } \
            int8_t lh = PREFIX##_height(pool, n->left); \
            int8_t rh = PREFIX##_height(pool, n->right); \
            int8_t expected_h = (int8_t)((lh > rh ? lh : rh) + 1); \
            int bf = (int)lh - (int)rh; \
            if (n->height != expected_h || bf < -1 || bf > 1) { \
                return false; \
            } \
            if (prev != NULL && !(prev->KEY_FIELD < n->KEY_FIELD)) { \
                return false; \
            } \
            if (extra_check != NULL && !extra_check(n, prev, ctx)) { \
                return false; \
            } \
            prev = n; \
            ++visited; \
            cur = PREFIX##_next_node(pool, cur); \
        } \
        return visited == expected_count; \
    }

DEFINE_AVL_OPS(
    reg, struct micros_vm_region_node, regions, MICROS_VM_REGION_CAPACITY, uint64_t, base
)
DEFINE_AVL_OPS(
    page, struct micros_vm_resident_page_node, pages, MICROS_VM_RESIDENT_PAGE_CAPACITY, uint64_t, virtual_address
)
DEFINE_AVL_OPS(
    tbl, struct micros_vm_dynamic_table_node, tables, MICROS_VM_DYNAMIC_TABLE_CAPACITY, uint32_t, table_key
)
DEFINE_AVL_OPS(
    objp, struct micros_vm_object_page, object_pages, MICROS_VM_OBJECT_PAGE_CAPACITY, uint32_t, page_index
)

void micros_vm_region_store_init(struct micros_vm_region_store *store)
{
    if (store == NULL) {
        return;
    }
    zero_bytes(store, sizeof(*store));
    micros_vm_aslr_init(&store->aslr, MICROS_VM_ASLR_OFF);
    for (size_t i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        store->processes[i].region_root = MICROS_VM_NODE_NONE;
        store->processes[i].page_root = MICROS_VM_NODE_NONE;
        store->processes[i].table_root = MICROS_VM_NODE_NONE;
        store->processes[i].next_hint = MICROS_VM_DYNAMIC_BASE;
        store->processes[i].rlim_as_bytes = UINT64_MAX;
        store->processes[i].rlim_data_bytes = UINT64_MAX;
    }
    store->free_region_head = 0;
    for (uint16_t i = 0; i < MICROS_VM_REGION_CAPACITY; ++i) {
        store->regions[i].left = (i + 1U < MICROS_VM_REGION_CAPACITY) ? (uint16_t)(i + 1U) : MICROS_VM_NODE_NONE;
    }
    store->free_block_head = 0;
    for (uint16_t i = 0; i < MICROS_VM_PHYS_BLOCK_CAPACITY; ++i) {
        store->phys_blocks[i].physical_address =
            (i + 1U < MICROS_VM_PHYS_BLOCK_CAPACITY) ? (uint64_t)(i + 1U) : MICROS_VM_NODE_NONE;
    }
    store->free_page_head = 0;
    for (uint16_t i = 0; i < MICROS_VM_RESIDENT_PAGE_CAPACITY; ++i) {
        store->pages[i].left = (i + 1U < MICROS_VM_RESIDENT_PAGE_CAPACITY) ? (uint16_t)(i + 1U) : MICROS_VM_NODE_NONE;
    }
    store->free_table_head = 0;
    for (uint16_t i = 0; i < MICROS_VM_DYNAMIC_TABLE_CAPACITY; ++i) {
        store->tables[i].left = (i + 1U < MICROS_VM_DYNAMIC_TABLE_CAPACITY) ? (uint16_t)(i + 1U) : MICROS_VM_NODE_NONE;
    }
    store->free_object_head = 0;
    for (uint16_t i = 0; i < MICROS_VM_SHARED_OBJECT_CAPACITY; ++i) {
        store->shared_objects[i].next_free =
            (i + 1U < MICROS_VM_SHARED_OBJECT_CAPACITY) ? (uint16_t)(i + 1U) : MICROS_VM_NODE_NONE;
        store->shared_objects[i].page_root = MICROS_VM_NODE_NONE;
    }
    store->free_object_page_head = 0;
    for (uint16_t i = 0; i < MICROS_VM_OBJECT_PAGE_CAPACITY; ++i) {
        store->object_pages[i].left =
            (i + 1U < MICROS_VM_OBJECT_PAGE_CAPACITY) ? (uint16_t)(i + 1U) : MICROS_VM_NODE_NONE;
    }
}

static uint16_t alloc_region_node(struct micros_vm_region_store *store)
{
    uint16_t idx = store->free_region_head;

    if (idx == MICROS_VM_NODE_NONE) {
        return MICROS_VM_NODE_NONE;
    }
    store->free_region_head = store->regions[idx].left;
    zero_bytes(&store->regions[idx], sizeof(store->regions[idx]));
    store->regions[idx].left = MICROS_VM_NODE_NONE;
    store->regions[idx].right = MICROS_VM_NODE_NONE;
    store->regions[idx].parent = MICROS_VM_NODE_NONE;
    store->regions[idx].height = 1;
    store->regions[idx].in_use = 1;
    ++store->used_regions;
    return idx;
}

static void free_region_node(struct micros_vm_region_store *store, uint16_t idx)
{
    zero_bytes(&store->regions[idx], sizeof(store->regions[idx]));
    store->regions[idx].left = store->free_region_head;
    store->free_region_head = idx;
    --store->used_regions;
}

static uint16_t alloc_phys_block(struct micros_vm_region_store *store, uint64_t pa)
{
    uint16_t idx = store->free_block_head;

    if (idx == MICROS_VM_NODE_NONE) {
        return MICROS_VM_NODE_NONE;
    }
    store->free_block_head = (uint16_t)store->phys_blocks[idx].physical_address;
    store->phys_blocks[idx].physical_address = pa;
    store->phys_blocks[idx].ref_count = 1;
    store->phys_blocks[idx].flags = 0;
    ++store->used_blocks;
    return idx;
}

static void free_phys_block(struct micros_vm_region_store *store, uint16_t idx)
{
    store->phys_blocks[idx].ref_count = 0;
    store->phys_blocks[idx].flags = 0;
    store->phys_blocks[idx].physical_address = store->free_block_head;
    store->free_block_head = idx;
    --store->used_blocks;
}

static uint16_t alloc_page_node(struct micros_vm_region_store *store)
{
    uint16_t idx = store->free_page_head;

    if (idx == MICROS_VM_NODE_NONE) {
        return MICROS_VM_NODE_NONE;
    }
    store->free_page_head = store->pages[idx].left;
    zero_bytes(&store->pages[idx], sizeof(store->pages[idx]));
    store->pages[idx].left = MICROS_VM_NODE_NONE;
    store->pages[idx].right = MICROS_VM_NODE_NONE;
    store->pages[idx].parent = MICROS_VM_NODE_NONE;
    store->pages[idx].phys_block = MICROS_VM_NODE_NONE;
    store->pages[idx].swap_slot = MICROS_VM_SWAP_SLOT_NONE;
    store->pages[idx].process_slot = MICROS_VM_NODE_NONE;
    store->pages[idx].height = 1;
    store->pages[idx].in_use = MICROS_VM_PAGE_FLAG_IN_USE | MICROS_VM_PAGE_FLAG_CLOCK_REF;
    store->page_in_use_bitmap[idx >> 6] |= UINT64_C(1) << (idx & 63U);
    ++store->used_pages;
    return idx;
}

static void free_page_node(struct micros_vm_region_store *store, uint16_t idx)
{
    if ((store->pages[idx].in_use & MICROS_VM_PAGE_FLAG_MLOCKED) != 0U
        && store->stat_mlocked_pages > 0U) {
        --store->stat_mlocked_pages;
    }
    store->page_in_use_bitmap[idx >> 6] &= ~(UINT64_C(1) << (idx & 63U));
    zero_bytes(&store->pages[idx], sizeof(store->pages[idx]));
    store->pages[idx].left = store->free_page_head;
    store->free_page_head = idx;
    --store->used_pages;
}

static uint16_t alloc_table_node(struct micros_vm_region_store *store)
{
    uint16_t idx = store->free_table_head;

    if (idx == MICROS_VM_NODE_NONE) {
        return MICROS_VM_NODE_NONE;
    }
    store->free_table_head = store->tables[idx].left;
    zero_bytes(&store->tables[idx], sizeof(store->tables[idx]));
    store->tables[idx].left = MICROS_VM_NODE_NONE;
    store->tables[idx].right = MICROS_VM_NODE_NONE;
    store->tables[idx].parent = MICROS_VM_NODE_NONE;
    store->tables[idx].height = 1;
    store->tables[idx].in_use = 1;
    ++store->used_tables;
    return idx;
}

static void free_table_node(struct micros_vm_region_store *store, uint16_t idx)
{
    zero_bytes(&store->tables[idx], sizeof(store->tables[idx]));
    store->tables[idx].left = store->free_table_head;
    store->free_table_head = idx;
    --store->used_tables;
}

uint16_t micros_vm_region_free_count(const struct micros_vm_region_store *store)
{
    return (uint16_t)(MICROS_VM_REGION_CAPACITY - store->used_regions);
}

uint16_t micros_vm_page_free_count(const struct micros_vm_region_store *store)
{
    return (uint16_t)(MICROS_VM_RESIDENT_PAGE_CAPACITY - store->used_pages);
}

uint16_t micros_vm_block_free_count(const struct micros_vm_region_store *store)
{
    return (uint16_t)(MICROS_VM_PHYS_BLOCK_CAPACITY - store->used_blocks);
}

uint16_t micros_vm_table_free_count(const struct micros_vm_region_store *store)
{
    return (uint16_t)(MICROS_VM_DYNAMIC_TABLE_CAPACITY - store->used_tables);
}

uint16_t micros_vm_shared_object_free_count(const struct micros_vm_region_store *store)
{
    return (uint16_t)(MICROS_VM_SHARED_OBJECT_CAPACITY - store->used_objects);
}

uint16_t micros_vm_object_page_free_count(const struct micros_vm_region_store *store)
{
    return (uint16_t)(MICROS_VM_OBJECT_PAGE_CAPACITY - store->used_object_pages);
}

static uint16_t alloc_object_page_node(struct micros_vm_region_store *store)
{
    uint16_t idx = store->free_object_page_head;

    if (idx == MICROS_VM_NODE_NONE) {
        return MICROS_VM_NODE_NONE;
    }
    store->free_object_page_head = store->object_pages[idx].left;
    zero_bytes(&store->object_pages[idx], sizeof(store->object_pages[idx]));
    store->object_pages[idx].left = MICROS_VM_NODE_NONE;
    store->object_pages[idx].right = MICROS_VM_NODE_NONE;
    store->object_pages[idx].parent = MICROS_VM_NODE_NONE;
    store->object_pages[idx].phys_block = MICROS_VM_NODE_NONE;
    store->object_pages[idx].height = 1;
    store->object_pages[idx].in_use = 1;
    ++store->used_object_pages;
    return idx;
}

static void free_object_page_node(struct micros_vm_region_store *store, uint16_t idx)
{
    zero_bytes(&store->object_pages[idx], sizeof(store->object_pages[idx]));
    store->object_pages[idx].left = store->free_object_page_head;
    store->free_object_page_head = idx;
    --store->used_object_pages;
}

uint16_t micros_vm_shared_object_find_by_key(
    const struct micros_vm_region_store *store,
    uint64_t backing_key
)
{
    if (store == NULL || backing_key == 0) {
        return MICROS_VM_NODE_NONE;
    }
    for (uint16_t i = 0; i < MICROS_VM_SHARED_OBJECT_CAPACITY; ++i) {
        if (store->shared_objects[i].in_use && store->shared_objects[i].backing_key == backing_key) {
            return i;
        }
    }
    return MICROS_VM_NODE_NONE;
}

bool micros_vm_shared_object_acquire(
    struct micros_vm_region_store *store,
    uint64_t backing_key,
    uint16_t *obj_out
)
{
    uint16_t idx;

    if (store == NULL || obj_out == NULL) {
        return false;
    }
    if (backing_key != 0) {
        idx = micros_vm_shared_object_find_by_key(store, backing_key);
        if (idx != MICROS_VM_NODE_NONE) {
            if (store->shared_objects[idx].ref_count == UINT32_MAX) {
                return false;
            }
            ++store->shared_objects[idx].ref_count;
            *obj_out = idx;
            return true;
        }
    }
    idx = store->free_object_head;
    if (idx == MICROS_VM_NODE_NONE) {
        return false;
    }
    store->free_object_head = store->shared_objects[idx].next_free;
    zero_bytes(&store->shared_objects[idx], sizeof(store->shared_objects[idx]));
    store->shared_objects[idx].backing_key = backing_key;
    store->shared_objects[idx].ref_count = 1;
    store->shared_objects[idx].page_root = MICROS_VM_NODE_NONE;
    store->shared_objects[idx].next_free = MICROS_VM_NODE_NONE;
    store->shared_objects[idx].in_use = 1;
    ++store->used_objects;
    *obj_out = idx;
    return true;
}

bool micros_vm_shared_object_retain(
    struct micros_vm_region_store *store,
    uint16_t obj_id
)
{
    if (
        store == NULL
        || obj_id >= MICROS_VM_SHARED_OBJECT_CAPACITY
        || !store->shared_objects[obj_id].in_use
        || store->shared_objects[obj_id].ref_count == 0
        || store->shared_objects[obj_id].ref_count == UINT32_MAX
    ) {
        return false;
    }
    ++store->shared_objects[obj_id].ref_count;
    return true;
}

void micros_vm_shared_object_release(
    struct micros_vm_region_store *store,
    uint16_t obj_id
)
{
    if (
        store == NULL
        || obj_id >= MICROS_VM_SHARED_OBJECT_CAPACITY
        || !store->shared_objects[obj_id].in_use
        || store->shared_objects[obj_id].ref_count == 0
    ) {
        return;
    }
    --store->shared_objects[obj_id].ref_count;
    if (store->shared_objects[obj_id].ref_count == 0) {
        zero_bytes(&store->shared_objects[obj_id], sizeof(store->shared_objects[obj_id]));
        store->shared_objects[obj_id].page_root = MICROS_VM_NODE_NONE;
        store->shared_objects[obj_id].next_free = store->free_object_head;
        store->free_object_head = obj_id;
        --store->used_objects;
    }
}

uint16_t micros_vm_object_page_find(
    const struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index
)
{
    uint16_t cur;

    if (
        store == NULL
        || obj_id >= MICROS_VM_SHARED_OBJECT_CAPACITY
        || !store->shared_objects[obj_id].in_use
    ) {
        return MICROS_VM_NODE_NONE;
    }
    cur = store->shared_objects[obj_id].page_root;
    while (cur != MICROS_VM_NODE_NONE) {
        if (page_index == store->object_pages[cur].page_index) {
            return cur;
        }
        cur = page_index < store->object_pages[cur].page_index
            ? store->object_pages[cur].left : store->object_pages[cur].right;
    }
    return MICROS_VM_NODE_NONE;
}

bool micros_vm_object_page_insert(
    struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index,
    uint16_t phys_block
)
{
    uint16_t *root;
    uint16_t cur;
    uint16_t parent = MICROS_VM_NODE_NONE;
    uint16_t idx;

    if (
        store == NULL
        || obj_id >= MICROS_VM_SHARED_OBJECT_CAPACITY
        || !store->shared_objects[obj_id].in_use
        || phys_block >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || (store->phys_blocks[phys_block].flags & MICROS_VM_PHYS_BLOCK_SHARED_RW) == 0
        || store->phys_blocks[phys_block].ref_count == 0
        || store->phys_blocks[phys_block].ref_count == UINT32_MAX
    ) {
        return false;
    }
    root = &store->shared_objects[obj_id].page_root;
    cur = *root;
    while (cur != MICROS_VM_NODE_NONE) {
        parent = cur;
        if (page_index == store->object_pages[cur].page_index) {
            return false;
        }
        cur = page_index < store->object_pages[cur].page_index
            ? store->object_pages[cur].left : store->object_pages[cur].right;
    }
    idx = alloc_object_page_node(store);
    if (idx == MICROS_VM_NODE_NONE) {
        return false;
    }
    ++store->phys_blocks[phys_block].ref_count;
    store->object_pages[idx].page_index = page_index;
    store->object_pages[idx].phys_block = phys_block;
    store->object_pages[idx].parent = parent;
    if (parent == MICROS_VM_NODE_NONE) {
        *root = idx;
    } else if (page_index < store->object_pages[parent].page_index) {
        store->object_pages[parent].left = idx;
    } else {
        store->object_pages[parent].right = idx;
    }
    objp_rebalance_up(store->object_pages, root, parent);
    ++store->shared_objects[obj_id].page_count;
    return true;
}

bool micros_vm_object_page_remove(
    struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint32_t page_index
)
{
    uint16_t idx = micros_vm_object_page_find(store, obj_id, page_index);
    uint16_t b_idx;

    if (idx == MICROS_VM_NODE_NONE || store->shared_objects[obj_id].page_count == 0) {
        return false;
    }
    b_idx = store->object_pages[idx].phys_block;
    objp_bst_unlink(store->object_pages, &store->shared_objects[obj_id].page_root, idx);
    free_object_page_node(store, idx);
    --store->shared_objects[obj_id].page_count;
    if (b_idx < MICROS_VM_PHYS_BLOCK_CAPACITY && store->phys_blocks[b_idx].ref_count > 0) {
        --store->phys_blocks[b_idx].ref_count;
        if (store->phys_blocks[b_idx].ref_count == 0) {
            free_phys_block(store, b_idx);
        }
    }
    return true;
}

bool micros_vm_object_page_pop_first(
    struct micros_vm_region_store *store,
    uint16_t obj_id,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
)
{
    uint16_t idx;
    uint16_t b_idx;
    uint64_t pa = 0;
    bool freed = false;

    if (
        store == NULL
        || obj_id >= MICROS_VM_SHARED_OBJECT_CAPACITY
        || !store->shared_objects[obj_id].in_use
        || store->shared_objects[obj_id].page_root == MICROS_VM_NODE_NONE
        || store->shared_objects[obj_id].page_count == 0
    ) {
        return false;
    }
    idx = objp_min(store->object_pages, store->shared_objects[obj_id].page_root);
    b_idx = store->object_pages[idx].phys_block;
    objp_bst_unlink(store->object_pages, &store->shared_objects[obj_id].page_root, idx);
    free_object_page_node(store, idx);
    --store->shared_objects[obj_id].page_count;
    if (b_idx < MICROS_VM_PHYS_BLOCK_CAPACITY && store->phys_blocks[b_idx].ref_count > 0) {
        --store->phys_blocks[b_idx].ref_count;
        if (store->phys_blocks[b_idx].ref_count == 0) {
            pa = store->phys_blocks[b_idx].physical_address;
            free_phys_block(store, b_idx);
            freed = true;
        }
    }
    if (freed_physical_out != NULL) {
        *freed_physical_out = pa;
    }
    if (phys_block_freed_out != NULL) {
        *phys_block_freed_out = freed;
    }
    return true;
}

static uint16_t region_predecessor(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t key,
    uint64_t *steps_out
)
{
    uint16_t cur = store->processes[process_slot].region_root;
    uint16_t best = MICROS_VM_NODE_NONE;
    uint64_t steps = 0;

    while (cur != MICROS_VM_NODE_NONE) {
        ++steps;
        if (store->regions[cur].base <= key) {
            best = cur;
            cur = store->regions[cur].right;
        } else {
            cur = store->regions[cur].left;
        }
    }
    if (steps_out != NULL) {
        *steps_out = steps;
    }
    return best;
}

uint16_t micros_vm_region_find_containing(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
)
{
    uint16_t pred;
    uint64_t steps = 0;

    if (store == NULL || !valid_slot(process_slot)) {
        return MICROS_VM_NODE_NONE;
    }
    pred = region_predecessor(store, process_slot, virtual_address, &steps);
    store->last_lookup_steps = steps;
    if (pred == MICROS_VM_NODE_NONE) {
        return MICROS_VM_NODE_NONE;
    }
    if (virtual_address < region_end(&store->regions[pred])) {
        return pred;
    }
    return MICROS_VM_NODE_NONE;
}

uint16_t micros_vm_region_first_overlapping(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t start,
    uint64_t end
)
{
    uint16_t pred;
    uint16_t cand;

    if (store == NULL || !valid_slot(process_slot) || start >= end) {
        return MICROS_VM_NODE_NONE;
    }
    pred = region_predecessor(store, process_slot, start, NULL);
    if (pred != MICROS_VM_NODE_NONE && region_end(&store->regions[pred]) > start) {
        return pred;
    }
    cand = pred == MICROS_VM_NODE_NONE
        ? reg_min(store->regions, store->processes[process_slot].region_root)
        : reg_next_node(store->regions, pred);
    if (cand != MICROS_VM_NODE_NONE && store->regions[cand].base < end) {
        return cand;
    }
    return MICROS_VM_NODE_NONE;
}

uint16_t micros_vm_region_next(
    const struct micros_vm_region_store *store,
    uint16_t node
)
{
    if (store == NULL || node >= MICROS_VM_REGION_CAPACITY || !store->regions[node].in_use) {
        return MICROS_VM_NODE_NONE;
    }
    return reg_next_node(store->regions, node);
}

bool micros_vm_region_range_is_covered(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t start,
    uint64_t end
)
{
    uint64_t cursor = start;
    uint16_t cur;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || start >= end
        || !micros_vm_dynamic_range_is_valid(start, end - start)
    ) {
        return false;
    }
    cur = micros_vm_region_first_overlapping(store, process_slot, start, end);
    while (cursor < end) {
        if (cur == MICROS_VM_NODE_NONE || store->regions[cur].base > cursor) {
            return false;
        }
        cursor = region_end(&store->regions[cur]);
        if (cursor < end) {
            cur = reg_next_node(store->regions, cur);
        }
    }
    return true;
}

static bool find_gap_in_window(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t window_start,
    uint64_t window_end,
    uint64_t bytes,
    uint64_t *base_out
)
{
    uint64_t cursor = window_start;
    uint16_t cur;

    if (window_start >= window_end || bytes > window_end - window_start) {
        return false;
    }
    cur = micros_vm_region_first_overlapping(store, process_slot, window_start, window_end);
    while (cursor <= window_end - bytes) {
        if (cur == MICROS_VM_NODE_NONE || store->regions[cur].base >= cursor + bytes) {
            *base_out = cursor;
            return true;
        }
        uint64_t end = region_end(&store->regions[cur]);
        if (end > cursor) {
            cursor = end;
        }
        cur = reg_next_node(store->regions, cur);
    }
    return false;
}

bool micros_vm_region_find_gap(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t hint,
    uint32_t page_count,
    uint64_t *base_out
)
{
    static const struct {
        uint64_t start;
        uint64_t end;
    } windows[3] = {
        {MICROS_VM_DYNAMIC_MIN, MICROS_VM_STATIC_IMAGE_HOLE_START},
        {MICROS_VM_STATIC_IMAGE_HOLE_END, MICROS_VM_STATIC_STACK_HOLE_START},
        {MICROS_VM_STATIC_STACK_HOLE_END, MICROS_VM_DYNAMIC_LIMIT},
    };
    uint64_t bytes;
    size_t start_window = 1U;

    if (store == NULL || !valid_slot(process_slot) || page_count == 0 || base_out == NULL) {
        return false;
    }
    bytes = (uint64_t)page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
    if (bytes > MICROS_VM_DYNAMIC_LIMIT - MICROS_VM_STATIC_STACK_HOLE_END) {
        return false;
    }
    if ((hint & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || hint < MICROS_VM_DYNAMIC_MIN
        || hint >= MICROS_VM_DYNAMIC_LIMIT) {
        hint = MICROS_VM_DYNAMIC_BASE;
    } else if (hint >= MICROS_VM_STATIC_IMAGE_HOLE_START && hint < MICROS_VM_STATIC_IMAGE_HOLE_END) {
        hint = MICROS_VM_STATIC_IMAGE_HOLE_END;
    } else if (hint >= MICROS_VM_STATIC_STACK_HOLE_START && hint < MICROS_VM_STATIC_STACK_HOLE_END) {
        hint = MICROS_VM_STATIC_STACK_HOLE_END;
    }
    for (size_t i = 0; i < 3U; ++i) {
        if (hint >= windows[i].start && hint < windows[i].end) {
            start_window = i;
            break;
        }
    }
    /* 1. Forward from hint to the end of its containing sub-window. */
    if (find_gap_in_window(store, process_slot, hint, windows[start_window].end, bytes, base_out)) {
        return true;
    }
    /* 2. Remaining sub-windows: prefer Window B (DYNAMIC_BASE) -> Window C -> Window A on wrap. */
    static const size_t wrap_order[3][2] = {
        {1U, 2U},
        {2U, 0U},
        {1U, 0U},
    };
    for (size_t step = 0U; step < 2U; ++step) {
        size_t idx = wrap_order[start_window][step];

        if (find_gap_in_window(store, process_slot, windows[idx].start, windows[idx].end, bytes, base_out)) {
            return true;
        }
    }
    /* 3. Prefix of start_window before hint (allowing gaps starting before hint and extending across it). */
    if (hint > windows[start_window].start) {
        uint64_t wrap_end = windows[start_window].end;

        if (bytes < wrap_end - hint) {
            wrap_end = hint + bytes;
        }
        return find_gap_in_window(store, process_slot, windows[start_window].start, wrap_end, bytes, base_out);
    }
    return false;
}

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
)
{
    uint64_t end;
    uint16_t *root;
    uint16_t parent = MICROS_VM_NODE_NONE;
    uint16_t cur;
    uint16_t idx;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || !valid_region_bounds(base, page_count)
        || !micros_vm_prot_is_valid(prot)
        || (max_prot & ~MICROS_VM_PROT_DEFINED_MASK) != 0
        || (prot & ~max_prot) != 0
        || (shared_object != MICROS_VM_NODE_NONE
            && (shared_object >= MICROS_VM_SHARED_OBJECT_CAPACITY
                || !store->shared_objects[shared_object].in_use
                || object_page_offset > UINT32_MAX - page_count))
        || (shared_object == MICROS_VM_NODE_NONE && object_page_offset != 0)
    ) {
        return false;
    }
    end = base + (uint64_t)page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
    if (micros_vm_region_first_overlapping(store, process_slot, base, end) != MICROS_VM_NODE_NONE) {
        return false;
    }
    idx = alloc_region_node(store);
    if (idx == MICROS_VM_NODE_NONE) {
        return false;
    }
    store->regions[idx].base = base;
    store->regions[idx].page_count = page_count;
    store->regions[idx].prot = prot;
    store->regions[idx].max_prot = (uint8_t)max_prot;
    store->regions[idx].flags = flags;
    store->regions[idx].shared_object = shared_object;
    store->regions[idx].object_page_offset = object_page_offset;

    root = &store->processes[process_slot].region_root;
    cur = *root;
    while (cur != MICROS_VM_NODE_NONE) {
        parent = cur;
        cur = base < store->regions[cur].base ? store->regions[cur].left : store->regions[cur].right;
    }
    store->regions[idx].parent = parent;
    if (parent == MICROS_VM_NODE_NONE) {
        *root = idx;
    } else if (base < store->regions[parent].base) {
        store->regions[parent].left = idx;
    } else {
        store->regions[parent].right = idx;
    }
    reg_rebalance_up(store->regions, root, parent);
    ++store->processes[process_slot].region_count;
    store->processes[process_slot].virtual_page_count += page_count;
    if (region_flags_are_private_anon(flags)) {
        store->processes[process_slot].private_anon_page_count += page_count;
    }
    if (node_out != NULL) {
        *node_out = idx;
    }
    return true;
}

bool micros_vm_region_insert(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t base,
    uint32_t page_count,
    uint32_t prot,
    uint32_t flags,
    uint16_t *node_out
)
{
    return micros_vm_region_insert_ext(
        store, process_slot, base, page_count, prot, MICROS_VM_PROT_DEFINED_MASK,
        flags, MICROS_VM_NODE_NONE, 0, node_out
    );
}

bool micros_vm_region_remove(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node
)
{
    uint16_t shared_obj;
    uint32_t removed_pages;
    uint32_t removed_flags;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_REGION_CAPACITY
        || !store->regions[node].in_use
        || store->processes[process_slot].region_count == 0
    ) {
        return false;
    }
    shared_obj = store->regions[node].shared_object;
    removed_pages = store->regions[node].page_count;
    removed_flags = store->regions[node].flags;
    reg_bst_unlink(store->regions, &store->processes[process_slot].region_root, node);
    free_region_node(store, node);
    --store->processes[process_slot].region_count;
    store->processes[process_slot].virtual_page_count -= removed_pages;
    if (region_flags_are_private_anon(removed_flags)) {
        store->processes[process_slot].private_anon_page_count -= removed_pages;
    }
    if (shared_obj != MICROS_VM_NODE_NONE) {
        micros_vm_shared_object_release(store, shared_obj);
    }
    return true;
}

bool micros_vm_region_shrink_tail(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint32_t new_page_count
)
{
    struct micros_vm_region_node *reg;
    uint32_t delta;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_REGION_CAPACITY
        || !store->regions[node].in_use
    ) {
        return false;
    }
    reg = &store->regions[node];
    if (new_page_count == 0 || new_page_count >= reg->page_count) {
        return false;
    }
    delta = reg->page_count - new_page_count;
    reg->page_count = new_page_count;
    store->processes[process_slot].virtual_page_count -= delta;
    if (region_flags_are_private_anon(reg->flags)) {
        store->processes[process_slot].private_anon_page_count -= delta;
    }
    return true;
}

bool micros_vm_region_split(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t split_address,
    uint16_t *right_out
)
{
    struct micros_vm_region_node *left;
    uint64_t end;
    uint32_t left_pages;
    uint32_t right_pages;
    uint32_t prot;
    uint32_t max_prot;
    uint32_t flags;
    uint16_t shared_obj;
    uint32_t right_obj_off;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_REGION_CAPACITY
        || !store->regions[node].in_use
        || (split_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
    ) {
        return false;
    }
    left = &store->regions[node];
    end = region_end(left);
    if (split_address <= left->base || split_address >= end) {
        return false;
    }
    if (micros_vm_region_free_count(store) == 0) {
        return false;
    }
    left_pages = (uint32_t)((split_address - left->base) / MICROS_VM_DYNAMIC_PAGE_SIZE);
    right_pages = left->page_count - left_pages;
    prot = left->prot;
    max_prot = left->max_prot;
    flags = left->flags;
    shared_obj = left->shared_object;
    right_obj_off = shared_obj != MICROS_VM_NODE_NONE ? left->object_page_offset + left_pages : 0;
    if (shared_obj != MICROS_VM_NODE_NONE && !micros_vm_shared_object_retain(store, shared_obj)) {
        return false;
    }
    if (!micros_vm_region_shrink_tail(store, process_slot, node, left_pages)) {
        if (shared_obj != MICROS_VM_NODE_NONE) {
            micros_vm_shared_object_release(store, shared_obj);
        }
        return false;
    }
    if (!micros_vm_region_insert_ext(
        store, process_slot, split_address, right_pages, prot, max_prot, flags,
        shared_obj, right_obj_off, right_out
    )) {
        left->page_count = left_pages + right_pages;
        store->processes[process_slot].virtual_page_count += right_pages;
        if (region_flags_are_private_anon(flags)) {
            store->processes[process_slot].private_anon_page_count += right_pages;
        }
        if (shared_obj != MICROS_VM_NODE_NONE) {
            micros_vm_shared_object_release(store, shared_obj);
        }
        return false;
    }
    return true;
}

uint16_t micros_vm_page_find(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
)
{
    uint16_t cur;
    uint64_t steps = 0;

    if (store == NULL || !valid_slot(process_slot)) {
        return MICROS_VM_NODE_NONE;
    }
    cur = store->processes[process_slot].page_root;
    while (cur != MICROS_VM_NODE_NONE) {
        ++steps;
        if (virtual_address == store->pages[cur].virtual_address) {
            store->last_lookup_steps = steps;
            return cur;
        }
        cur = virtual_address < store->pages[cur].virtual_address
            ? store->pages[cur].left : store->pages[cur].right;
    }
    store->last_lookup_steps = steps;
    return MICROS_VM_NODE_NONE;
}

uint16_t micros_vm_page_lower_bound(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address
)
{
    uint16_t cur;
    uint16_t best = MICROS_VM_NODE_NONE;

    if (store == NULL || !valid_slot(process_slot)) {
        return MICROS_VM_NODE_NONE;
    }
    cur = store->processes[process_slot].page_root;
    while (cur != MICROS_VM_NODE_NONE) {
        if (store->pages[cur].virtual_address >= virtual_address) {
            best = cur;
            cur = store->pages[cur].left;
        } else {
            cur = store->pages[cur].right;
        }
    }
    return best;
}

uint16_t micros_vm_page_next(
    const struct micros_vm_region_store *store,
    uint16_t node
)
{
    if (store == NULL || node >= MICROS_VM_RESIDENT_PAGE_CAPACITY || !store->pages[node].in_use) {
        return MICROS_VM_NODE_NONE;
    }
    return page_next_node(store->pages, node);
}

bool micros_vm_page_insert(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out
)
{
    uint16_t *root;
    uint16_t parent = MICROS_VM_NODE_NONE;
    uint16_t cur;
    uint16_t p_idx;
    uint16_t b_idx;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || (virtual_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || !micros_vm_dynamic_address_is_valid(virtual_address)
        || physical_address == 0
        || (physical_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || !micros_vm_prot_is_valid(prot)
        || (mapped ? prot == MICROS_VM_PROT_NONE : prot != MICROS_VM_PROT_NONE)
    ) {
        return false;
    }
    root = &store->processes[process_slot].page_root;
    cur = *root;
    while (cur != MICROS_VM_NODE_NONE) {
        parent = cur;
        if (virtual_address == store->pages[cur].virtual_address) {
            return false;
        }
        cur = virtual_address < store->pages[cur].virtual_address
            ? store->pages[cur].left : store->pages[cur].right;
    }
    if (micros_vm_page_free_count(store) == 0 || micros_vm_block_free_count(store) == 0) {
        return false;
    }
    b_idx = alloc_phys_block(store, physical_address);
    p_idx = alloc_page_node(store);
    store->pages[p_idx].virtual_address = virtual_address;
    store->pages[p_idx].phys_block = b_idx;
    store->pages[p_idx].swap_slot = MICROS_VM_SWAP_SLOT_NONE;
    store->pages[p_idx].process_slot = process_slot;
    store->pages[p_idx].prot = (uint8_t)prot;
    store->pages[p_idx].mapped = mapped ? 1 : 0;
    store->pages[p_idx].parent = parent;
    if (parent == MICROS_VM_NODE_NONE) {
        *root = p_idx;
    } else if (virtual_address < store->pages[parent].virtual_address) {
        store->pages[parent].left = p_idx;
    } else {
        store->pages[parent].right = p_idx;
    }
    page_rebalance_up(store->pages, root, parent);
    if (mapped) {
        ++store->processes[process_slot].mapped_page_count;
    } else {
        ++store->processes[process_slot].hidden_page_count;
    }
    ++store->cgroup_pages_used[store->processes[process_slot].cgroup_id];
    if (node_out != NULL) {
        *node_out = p_idx;
    }
    return true;
}

bool micros_vm_page_insert_shared_rw(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out,
    uint16_t *block_out
)
{
    uint16_t p_idx = MICROS_VM_NODE_NONE;

    if (!micros_vm_page_insert(
        store, process_slot, virtual_address, physical_address, prot, mapped, &p_idx
    )) {
        return false;
    }
    uint16_t b_idx = store->pages[p_idx].phys_block;
    store->phys_blocks[b_idx].flags = MICROS_VM_PHYS_BLOCK_SHARED_RW;
    if (node_out != NULL) {
        *node_out = p_idx;
    }
    if (block_out != NULL) {
        *block_out = b_idx;
    }
    return true;
}

bool micros_vm_page_insert_shared(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint16_t phys_block,
    uint32_t prot,
    bool mapped,
    uint16_t *node_out
)
{
    uint16_t *root;
    uint16_t cur;
    uint16_t parent = MICROS_VM_NODE_NONE;
    uint16_t p_idx;
    bool is_shared_rw;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || (virtual_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || !micros_vm_dynamic_address_is_valid(virtual_address)
        || phys_block >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || store->phys_blocks[phys_block].ref_count == 0
        || store->phys_blocks[phys_block].ref_count == UINT32_MAX
        || !micros_vm_prot_is_valid(prot)
        || (mapped ? prot == MICROS_VM_PROT_NONE : prot != MICROS_VM_PROT_NONE)
    ) {
        return false;
    }
    is_shared_rw = (store->phys_blocks[phys_block].flags & MICROS_VM_PHYS_BLOCK_SHARED_RW) != 0;
    if (!is_shared_rw && (prot & MICROS_VM_PROT_WRITE) != 0) {
        return false;
    }
    root = &store->processes[process_slot].page_root;
    cur = *root;
    while (cur != MICROS_VM_NODE_NONE) {
        parent = cur;
        if (virtual_address == store->pages[cur].virtual_address) {
            return false;
        }
        cur = virtual_address < store->pages[cur].virtual_address
            ? store->pages[cur].left : store->pages[cur].right;
    }
    if (micros_vm_page_free_count(store) == 0) {
        return false;
    }
    p_idx = alloc_page_node(store);
    ++store->phys_blocks[phys_block].ref_count;
    if (!is_shared_rw) {
        store->phys_blocks[phys_block].flags |= MICROS_VM_PHYS_BLOCK_KERNEL_SHARED;
    }
    store->pages[p_idx].virtual_address = virtual_address;
    store->pages[p_idx].phys_block = phys_block;
    store->pages[p_idx].swap_slot = MICROS_VM_SWAP_SLOT_NONE;
    store->pages[p_idx].process_slot = process_slot;
    store->pages[p_idx].prot = (uint8_t)prot;
    store->pages[p_idx].mapped = mapped ? 1 : 0;
    store->pages[p_idx].parent = parent;
    if (parent == MICROS_VM_NODE_NONE) {
        *root = p_idx;
    } else if (virtual_address < store->pages[parent].virtual_address) {
        store->pages[parent].left = p_idx;
    } else {
        store->pages[parent].right = p_idx;
    }
    page_rebalance_up(store->pages, root, parent);
    if (mapped) {
        ++store->processes[process_slot].mapped_page_count;
    } else {
        ++store->processes[process_slot].hidden_page_count;
    }
    ++store->cgroup_pages_used[store->processes[process_slot].cgroup_id];
    if (node_out != NULL) {
        *node_out = p_idx;
    }
    return true;
}

bool micros_vm_page_cow_replace(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t new_physical_address,
    uint32_t new_prot
)
{
    struct micros_vm_resident_page_node *page;
    struct micros_vm_phys_block *old_block;
    uint16_t old_block_idx;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_RESIDENT_PAGE_CAPACITY
        || !store->pages[node].in_use
        || new_physical_address == 0
        || (new_physical_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || !micros_vm_prot_is_valid(new_prot)
        || (new_prot & MICROS_VM_PROT_WRITE) == 0
    ) {
        return false;
    }
    page = &store->pages[node];
    old_block_idx = page->phys_block;
    if (old_block_idx >= MICROS_VM_PHYS_BLOCK_CAPACITY) {
        return false;
    }
    old_block = &store->phys_blocks[old_block_idx];
    if ((old_block->flags & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) == 0 || old_block->ref_count == 0) {
        return false;
    }
    if (new_physical_address == old_block->physical_address) {
        if (old_block->ref_count != 1) {
            return false;
        }
        old_block->flags &= ~MICROS_VM_PHYS_BLOCK_KERNEL_SHARED;
        return micros_vm_page_set_state(store, process_slot, node, new_prot, true);
    }
    if (old_block->ref_count < 2 || micros_vm_block_free_count(store) == 0) {
        return false;
    }
    uint16_t new_block_idx = alloc_phys_block(store, new_physical_address);
    --old_block->ref_count;
    page->phys_block = new_block_idx;
    return micros_vm_page_set_state(store, process_slot, node, new_prot, true);
}

bool micros_vm_page_set_state(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint32_t prot,
    bool mapped
)
{
    struct micros_vm_resident_page_node *page;
    bool was_mapped;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_RESIDENT_PAGE_CAPACITY
        || !store->pages[node].in_use
        || store->pages[node].swap_slot != MICROS_VM_SWAP_SLOT_NONE
        || !micros_vm_prot_is_valid(prot)
        || (mapped ? prot == MICROS_VM_PROT_NONE : prot != MICROS_VM_PROT_NONE)
    ) {
        return false;
    }
    page = &store->pages[node];
    was_mapped = page->mapped != 0;
    if (was_mapped && !mapped) {
        --store->processes[process_slot].mapped_page_count;
        ++store->processes[process_slot].hidden_page_count;
    } else if (!was_mapped && mapped) {
        --store->processes[process_slot].hidden_page_count;
        ++store->processes[process_slot].mapped_page_count;
        page->in_use |= MICROS_VM_PAGE_FLAG_CLOCK_REF;
    }
    page->prot = (uint8_t)prot;
    page->mapped = mapped ? 1 : 0;
    return true;
}

bool micros_vm_page_remove(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t *freed_physical_out,
    bool *phys_block_freed_out
)
{
    uint16_t block_idx;
    uint16_t swap_slot;
    bool was_mapped;
    uint64_t pa = 0;
    bool freed = false;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_RESIDENT_PAGE_CAPACITY
        || !store->pages[node].in_use
    ) {
        return false;
    }
    block_idx = store->pages[node].phys_block;
    swap_slot = store->pages[node].swap_slot;
    was_mapped = store->pages[node].mapped != 0;
    page_bst_unlink(store->pages, &store->processes[process_slot].page_root, node);
    free_page_node(store, node);
    if (swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
        --store->processes[process_slot].swapped_page_count;
        if (swap_slot < MICROS_VM_SWAP_MAX_SLOTS && store->swap_refcount[swap_slot] > 0U) {
            --store->swap_refcount[swap_slot];
            if (store->swap_refcount[swap_slot] == 0U && store->swap_used_slots > 0U) {
                --store->swap_used_slots;
            }
        }
    } else {
        if (was_mapped) {
            --store->processes[process_slot].mapped_page_count;
        } else {
            --store->processes[process_slot].hidden_page_count;
        }
        if (block_idx < MICROS_VM_PHYS_BLOCK_CAPACITY && store->phys_blocks[block_idx].ref_count > 0) {
            --store->phys_blocks[block_idx].ref_count;
            if (store->phys_blocks[block_idx].ref_count == 0) {
                pa = store->phys_blocks[block_idx].physical_address;
                free_phys_block(store, block_idx);
                freed = true;
            }
        }
    }
    {
        uint8_t cg = store->processes[process_slot].cgroup_id;
        if (cg < MICROS_CGROUP_CAPACITY && store->cgroup_pages_used[cg] > 0U) {
            --store->cgroup_pages_used[cg];
        }
    }
    if (freed_physical_out != NULL) {
        *freed_physical_out = pa;
    }
    if (phys_block_freed_out != NULL) {
        *phys_block_freed_out = freed;
    }
    return true;
}

bool micros_vm_page_insert_swapped(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint64_t virtual_address,
    uint16_t swap_slot,
    uint16_t *node_out
)
{
    uint16_t *root;
    uint16_t cur;
    uint16_t parent = MICROS_VM_NODE_NONE;
    uint16_t p_idx;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || !store->swap_active
        || (virtual_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || !micros_vm_dynamic_address_is_valid(virtual_address)
        || swap_slot >= store->swap_total_slots
        || swap_slot >= MICROS_VM_SWAP_MAX_SLOTS
        || store->swap_refcount[swap_slot] == 0U
        || store->swap_refcount[swap_slot] == UINT16_MAX
    ) {
        return false;
    }
    root = &store->processes[process_slot].page_root;
    cur = *root;
    while (cur != MICROS_VM_NODE_NONE) {
        parent = cur;
        if (virtual_address == store->pages[cur].virtual_address) {
            return false;
        }
        cur = virtual_address < store->pages[cur].virtual_address
            ? store->pages[cur].left : store->pages[cur].right;
    }
    if (micros_vm_page_free_count(store) == 0) {
        return false;
    }
    p_idx = alloc_page_node(store);
    store->pages[p_idx].virtual_address = virtual_address;
    store->pages[p_idx].phys_block = MICROS_VM_NODE_NONE;
    store->pages[p_idx].swap_slot = swap_slot;
    store->pages[p_idx].process_slot = process_slot;
    store->pages[p_idx].prot = MICROS_VM_PROT_NONE;
    store->pages[p_idx].mapped = 0;
    store->pages[p_idx].in_use = MICROS_VM_PAGE_FLAG_IN_USE;
    store->pages[p_idx].parent = parent;
    if (parent == MICROS_VM_NODE_NONE) {
        *root = p_idx;
    } else if (virtual_address < store->pages[parent].virtual_address) {
        store->pages[parent].left = p_idx;
    } else {
        store->pages[parent].right = p_idx;
    }
    page_rebalance_up(store->pages, root, parent);
    ++store->swap_refcount[swap_slot];
    ++store->processes[process_slot].swapped_page_count;
    ++store->cgroup_pages_used[store->processes[process_slot].cgroup_id];
    if (node_out != NULL) {
        *node_out = p_idx;
    }
    return true;
}

bool micros_vm_page_mark_swapped(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint16_t swap_slot,
    uint64_t *freed_physical_out
)
{
    struct micros_vm_resident_page_node *page;
    uint16_t block_idx;
    uint64_t pa;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || !store->swap_active
        || node >= MICROS_VM_RESIDENT_PAGE_CAPACITY
        || !store->pages[node].in_use
        || store->pages[node].process_slot != process_slot
        || store->pages[node].swap_slot != MICROS_VM_SWAP_SLOT_NONE
        || (store->pages[node].in_use & MICROS_VM_PAGE_FLAG_MLOCKED) != 0U
        || swap_slot >= store->swap_total_slots
        || swap_slot >= MICROS_VM_SWAP_MAX_SLOTS
        || store->swap_refcount[swap_slot] != 0U
    ) {
        return false;
    }
    page = &store->pages[node];
    block_idx = page->phys_block;
    if (
        block_idx >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || store->phys_blocks[block_idx].ref_count != 1U
        || (store->phys_blocks[block_idx].flags
            & (MICROS_VM_PHYS_BLOCK_KERNEL_SHARED | MICROS_VM_PHYS_BLOCK_SHARED_RW)) != 0U
    ) {
        return false;
    }
    pa = store->phys_blocks[block_idx].physical_address;
    if (page->mapped != 0) {
        --store->processes[process_slot].mapped_page_count;
    } else {
        --store->processes[process_slot].hidden_page_count;
    }
    ++store->processes[process_slot].swapped_page_count;
    store->phys_blocks[block_idx].ref_count = 0U;
    free_phys_block(store, block_idx);
    page->phys_block = MICROS_VM_NODE_NONE;
    page->swap_slot = swap_slot;
    page->prot = MICROS_VM_PROT_NONE;
    page->mapped = 0;
    page->in_use = MICROS_VM_PAGE_FLAG_IN_USE;
    store->swap_refcount[swap_slot] = 1U;
    ++store->swap_used_slots;
    if (freed_physical_out != NULL) {
        *freed_physical_out = pa;
    }
    return true;
}

bool micros_vm_page_restore_from_swap(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node,
    uint64_t physical_address,
    uint32_t prot,
    bool mapped
)
{
    struct micros_vm_resident_page_node *page;
    uint16_t old_slot;
    uint16_t b_idx;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_RESIDENT_PAGE_CAPACITY
        || !store->pages[node].in_use
        || store->pages[node].process_slot != process_slot
        || store->pages[node].phys_block != MICROS_VM_NODE_NONE
        || store->pages[node].swap_slot >= MICROS_VM_SWAP_MAX_SLOTS
        || physical_address == 0U
        || (physical_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0U
        || !micros_vm_prot_is_valid(prot)
        || (mapped ? prot == MICROS_VM_PROT_NONE : prot != MICROS_VM_PROT_NONE)
        || micros_vm_block_free_count(store) == 0U
    ) {
        return false;
    }
    page = &store->pages[node];
    old_slot = page->swap_slot;
    if (store->swap_refcount[old_slot] == 0U) {
        return false;
    }
    b_idx = alloc_phys_block(store, physical_address);
    --store->swap_refcount[old_slot];
    if (store->swap_refcount[old_slot] == 0U && store->swap_used_slots > 0U) {
        --store->swap_used_slots;
    }
    --store->processes[process_slot].swapped_page_count;
    if (mapped) {
        ++store->processes[process_slot].mapped_page_count;
    } else {
        ++store->processes[process_slot].hidden_page_count;
    }
    page->phys_block = b_idx;
    page->swap_slot = MICROS_VM_SWAP_SLOT_NONE;
    page->prot = (uint8_t)prot;
    page->mapped = mapped ? 1 : 0;
    page->in_use = (uint8_t)(MICROS_VM_PAGE_FLAG_IN_USE | (mapped ? MICROS_VM_PAGE_FLAG_CLOCK_REF : 0U));
    return true;
}

void micros_vm_page_set_mlocked(
    struct micros_vm_region_store *store,
    uint16_t node,
    bool mlocked
)
{
    if (store == NULL || node >= MICROS_VM_RESIDENT_PAGE_CAPACITY || !store->pages[node].in_use) {
        return;
    }
    bool was = (store->pages[node].in_use & MICROS_VM_PAGE_FLAG_MLOCKED) != 0U;
    if (mlocked && !was) {
        store->pages[node].in_use |= (uint8_t)(MICROS_VM_PAGE_FLAG_MLOCKED | MICROS_VM_PAGE_FLAG_CLOCK_REF);
        ++store->stat_mlocked_pages;
    } else if (!mlocked && was) {
        store->pages[node].in_use &= (uint8_t)~MICROS_VM_PAGE_FLAG_MLOCKED;
        if (store->stat_mlocked_pages > 0U) {
            --store->stat_mlocked_pages;
        }
    }
}

bool micros_vm_swap_alloc_slot(
    struct micros_vm_region_store *store,
    uint16_t *slot_out
)
{
    if (
        store == NULL
        || slot_out == NULL
        || !store->swap_active
        || store->swap_total_slots == 0U
        || store->swap_total_slots > MICROS_VM_SWAP_MAX_SLOTS
        || store->swap_used_slots >= store->swap_total_slots
    ) {
        return false;
    }
    for (uint32_t i = 0U; i < store->swap_total_slots; ++i) {
        uint16_t idx = (uint16_t)((store->swap_alloc_cursor + i) % store->swap_total_slots);

        if (store->swap_refcount[idx] == 0U) {
            store->swap_alloc_cursor = (uint16_t)((idx + 1U) % store->swap_total_slots);
            *slot_out = idx;
            return true;
        }
    }
    return false;
}

uint16_t micros_vm_table_find(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint32_t table_key
)
{
    uint16_t cur;

    if (store == NULL || !valid_slot(process_slot)) {
        return MICROS_VM_NODE_NONE;
    }
    cur = store->processes[process_slot].table_root;
    while (cur != MICROS_VM_NODE_NONE) {
        if (table_key == store->tables[cur].table_key) {
            return cur;
        }
        cur = table_key < store->tables[cur].table_key
            ? store->tables[cur].left : store->tables[cur].right;
    }
    return MICROS_VM_NODE_NONE;
}

uint16_t micros_vm_table_first(
    const struct micros_vm_region_store *store,
    uint16_t process_slot
)
{
    if (store == NULL || !valid_slot(process_slot)) {
        return MICROS_VM_NODE_NONE;
    }
    return tbl_min(store->tables, store->processes[process_slot].table_root);
}

uint16_t micros_vm_table_next(
    const struct micros_vm_region_store *store,
    uint16_t node
)
{
    if (store == NULL || node >= MICROS_VM_DYNAMIC_TABLE_CAPACITY || !store->tables[node].in_use) {
        return MICROS_VM_NODE_NONE;
    }
    return tbl_next_node(store->tables, node);
}

bool micros_vm_table_insert(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint32_t table_key,
    uint64_t physical_address,
    uint16_t *node_out
)
{
    uint16_t *root;
    uint16_t parent = MICROS_VM_NODE_NONE;
    uint16_t cur;
    uint16_t idx;

    if (
        store == NULL
        || !valid_slot(process_slot)
        || !micros_vm_table_key_is_valid(table_key)
        || physical_address == 0
        || (physical_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
    ) {
        return false;
    }
    root = &store->processes[process_slot].table_root;
    cur = *root;
    while (cur != MICROS_VM_NODE_NONE) {
        parent = cur;
        if (table_key == store->tables[cur].table_key) {
            return false;
        }
        cur = table_key < store->tables[cur].table_key
            ? store->tables[cur].left : store->tables[cur].right;
    }
    idx = alloc_table_node(store);
    if (idx == MICROS_VM_NODE_NONE) {
        return false;
    }
    store->tables[idx].table_key = table_key;
    store->tables[idx].physical_address = physical_address;
    store->tables[idx].leaf_count = 0;
    store->tables[idx].parent = parent;
    if (parent == MICROS_VM_NODE_NONE) {
        *root = idx;
    } else if (table_key < store->tables[parent].table_key) {
        store->tables[parent].left = idx;
    } else {
        store->tables[parent].right = idx;
    }
    tbl_rebalance_up(store->tables, root, parent);
    ++store->processes[process_slot].table_count;
    if (node_out != NULL) {
        *node_out = idx;
    }
    return true;
}

bool micros_vm_table_remove(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node
)
{
    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_DYNAMIC_TABLE_CAPACITY
        || !store->tables[node].in_use
        || store->tables[node].leaf_count != 0
        || store->processes[process_slot].table_count == 0
    ) {
        return false;
    }
    tbl_bst_unlink(store->tables, &store->processes[process_slot].table_root, node);
    free_table_node(store, node);
    --store->processes[process_slot].table_count;
    return true;
}

struct page_validate_ctx {
    const struct micros_vm_region_store *store;
    uint16_t expected_slot;
    uint32_t mapped;
    uint32_t hidden;
    uint32_t swapped;
    uint64_t mlocked;
    uint16_t *block_refs;
    uint16_t *swap_refs;
};

struct region_validate_ctx {
    const struct micros_vm_region_store *store;
    uint32_t *obj_refs;
    uint32_t virtual_pages;
    uint32_t private_anon_pages;
};

static bool check_region_node(
    const struct micros_vm_region_node *node,
    const struct micros_vm_region_node *prev,
    void *ctx
)
{
    struct region_validate_ctx *rctx = ctx;

    if (
        !valid_region_bounds(node->base, node->page_count)
        || !micros_vm_prot_is_valid(node->prot)
        || (node->max_prot & ~MICROS_VM_PROT_DEFINED_MASK) != 0
        || (node->prot & ~node->max_prot) != 0
    ) {
        return false;
    }
    if (prev != NULL && region_end(prev) > node->base) {
        return false;
    }
    if (node->shared_object != MICROS_VM_NODE_NONE) {
        if (
            node->shared_object >= MICROS_VM_SHARED_OBJECT_CAPACITY
            || !rctx->store->shared_objects[node->shared_object].in_use
            || node->object_page_offset > UINT32_MAX - node->page_count
        ) {
            return false;
        }
        ++rctx->obj_refs[node->shared_object];
    } else if (node->object_page_offset != 0) {
        return false;
    }
    rctx->virtual_pages += node->page_count;
    if (region_flags_are_private_anon(node->flags)) {
        rctx->private_anon_pages += node->page_count;
    }
    return true;
}

struct obj_page_validate_ctx {
    const struct micros_vm_region_store *store;
    uint16_t *block_refs;
};

static bool check_object_page_node(
    const struct micros_vm_object_page *node,
    const struct micros_vm_object_page *prev,
    void *ctx
)
{
    struct obj_page_validate_ctx *octx = ctx;
    const struct micros_vm_region_store *store = octx->store;

    (void)prev;
    if (
        node->phys_block >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || store->phys_blocks[node->phys_block].ref_count == 0
        || (store->phys_blocks[node->phys_block].flags & MICROS_VM_PHYS_BLOCK_SHARED_RW) == 0
        || (store->phys_blocks[node->phys_block].flags & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) != 0
    ) {
        return false;
    }
    ++octx->block_refs[node->phys_block];
    return true;
}

static bool check_page_node(
    const struct micros_vm_resident_page_node *node,
    const struct micros_vm_resident_page_node *prev,
    void *ctx
)
{
    struct page_validate_ctx *pctx = ctx;

    (void)prev;
    if (
        !micros_vm_dynamic_address_is_valid(node->virtual_address)
        || (node->virtual_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || node->process_slot != pctx->expected_slot
        || (node->in_use & MICROS_VM_PAGE_FLAG_IN_USE) == 0U
    ) {
        return false;
    }
    if (node->swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
        if (
            !pctx->store->swap_active
            || node->phys_block != MICROS_VM_NODE_NONE
            || node->swap_slot >= pctx->store->swap_total_slots
            || node->swap_slot >= MICROS_VM_SWAP_MAX_SLOTS
            || node->mapped != 0
            || node->prot != MICROS_VM_PROT_NONE
            || (node->in_use & MICROS_VM_PAGE_FLAG_MLOCKED) != 0U
        ) {
            return false;
        }
        ++pctx->swap_refs[node->swap_slot];
        ++pctx->swapped;
        return true;
    }
    if (
        node->phys_block >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || pctx->store->phys_blocks[node->phys_block].ref_count == 0
        || !micros_vm_prot_is_valid(node->prot)
        || (node->mapped ? node->prot == MICROS_VM_PROT_NONE : node->prot != MICROS_VM_PROT_NONE)
        || ((pctx->store->phys_blocks[node->phys_block].flags & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) != 0
            && (node->prot & MICROS_VM_PROT_WRITE) != 0)
    ) {
        return false;
    }
    ++pctx->block_refs[node->phys_block];
    if ((node->in_use & MICROS_VM_PAGE_FLAG_MLOCKED) != 0U) {
        ++pctx->mlocked;
    }
    if (node->mapped) {
        ++pctx->mapped;
    } else {
        ++pctx->hidden;
    }
    return true;
}

static bool check_table_node(
    const struct micros_vm_dynamic_table_node *node,
    const struct micros_vm_dynamic_table_node *prev,
    void *ctx
)
{
    (void)prev;
    (void)ctx;
    return micros_vm_table_key_is_valid(node->table_key)
        && node->physical_address != 0
        && (node->physical_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) == 0
        && node->leaf_count <= 512;
}

bool micros_vm_region_store_validate(const struct micros_vm_region_store *store)
{
    uint32_t total_regions = 0;
    uint32_t total_pages = 0;
    uint32_t total_tables = 0;
    uint32_t total_objects = 0;
    uint32_t total_obj_pages = 0;
    uint32_t used_blocks_counted = 0;
    uint32_t free_count;
    uint16_t cur;
    static uint16_t block_refs[MICROS_VM_PHYS_BLOCK_CAPACITY];
    static uint16_t swap_refs[MICROS_VM_SWAP_MAX_SLOTS];
    uint32_t obj_refs[MICROS_VM_SHARED_OBJECT_CAPACITY];
    uint64_t total_mlocked = 0;
    uint32_t used_swap_counted = 0;

    if (store == NULL) {
        return false;
    }
    zero_bytes(block_refs, sizeof(block_refs));
    zero_bytes(swap_refs, sizeof(swap_refs));
    zero_bytes(obj_refs, sizeof(obj_refs));

    uint32_t cgroup_pages_counted[MICROS_CGROUP_CAPACITY] = {0};

    for (uint16_t slot = 0; slot < MICROS_PROCESS_CAPACITY; ++slot) {
        const struct micros_vm_process_dynamic *proc = &store->processes[slot];
        struct region_validate_ctx rctx = {store, obj_refs, 0, 0};
        struct page_validate_ctx pctx = {store, slot, 0, 0, 0, 0, block_refs, swap_refs};
        uint32_t proc_pages = proc->mapped_page_count + proc->hidden_page_count + proc->swapped_page_count;

        if (proc->cgroup_id >= MICROS_CGROUP_CAPACITY) {
            return false;
        }
        if (!reg_validate_tree(store->regions, proc->region_root, proc->region_count, check_region_node, &rctx)) {
            return false;
        }
        if (rctx.virtual_pages != proc->virtual_page_count
            || rctx.private_anon_pages != proc->private_anon_page_count) {
            return false;
        }
        if (!page_validate_tree(
            store->pages, proc->page_root, proc_pages,
            check_page_node, &pctx
        )) {
            return false;
        }
        if (pctx.mapped != proc->mapped_page_count
            || pctx.hidden != proc->hidden_page_count
            || pctx.swapped != proc->swapped_page_count) {
            return false;
        }
        if (!tbl_validate_tree(store->tables, proc->table_root, proc->table_count, check_table_node, NULL)) {
            return false;
        }
        total_regions += proc->region_count;
        total_pages += proc_pages;
        total_tables += proc->table_count;
        total_mlocked += pctx.mlocked;
        cgroup_pages_counted[proc->cgroup_id] += proc_pages;
    }
    for (size_t c = 0U; c < MICROS_CGROUP_CAPACITY; ++c) {
        if (cgroup_pages_counted[c] != store->cgroup_pages_used[c]) {
            return false;
        }
    }
    if (total_regions != store->used_regions || total_pages != store->used_pages
        || total_tables != store->used_tables || total_mlocked != store->stat_mlocked_pages) {
        return false;
    }
    for (size_t i = 0; i < MICROS_VM_SWAP_MAX_SLOTS; ++i) {
        if (store->swap_refcount[i] != swap_refs[i]) {
            return false;
        }
        if (store->swap_refcount[i] != 0U) {
            ++used_swap_counted;
        }
    }
    if (used_swap_counted != store->swap_used_slots) {
        return false;
    }
    for (size_t i = 0; i < MICROS_VM_SHARED_OBJECT_CAPACITY; ++i) {
        const struct micros_vm_shared_object *obj = &store->shared_objects[i];
        struct obj_page_validate_ctx octx = {store, block_refs};

        if (obj->in_use) {
            if (obj->ref_count == 0 || obj->ref_count != obj_refs[i]) {
                return false;
            }
            if (!objp_validate_tree(
                store->object_pages, obj->page_root, obj->page_count,
                check_object_page_node, &octx
            )) {
                return false;
            }
            ++total_objects;
            total_obj_pages += obj->page_count;
        } else if (obj_refs[i] != 0 || obj->ref_count != 0 || obj->page_count != 0) {
            return false;
        }
    }
    if (total_objects != store->used_objects || total_obj_pages != store->used_object_pages) {
        return false;
    }
    for (size_t i = 0; i < MICROS_VM_PHYS_BLOCK_CAPACITY; ++i) {
        if (store->phys_blocks[i].ref_count != block_refs[i]) {
            return false;
        }
        if (store->phys_blocks[i].ref_count != 0) {
            ++used_blocks_counted;
        }
    }
    if (used_blocks_counted != store->used_blocks) {
        return false;
    }

    /* Validate free-list lengths */
    free_count = 0;
    for (cur = store->free_region_head; cur != MICROS_VM_NODE_NONE; cur = store->regions[cur].left) {
        if (cur >= MICROS_VM_REGION_CAPACITY || store->regions[cur].in_use || free_count >= MICROS_VM_REGION_CAPACITY) {
            return false;
        }
        ++free_count;
    }
    if (free_count + store->used_regions != MICROS_VM_REGION_CAPACITY) {
        return false;
    }

    free_count = 0;
    for (cur = store->free_page_head; cur != MICROS_VM_NODE_NONE; cur = store->pages[cur].left) {
        if (cur >= MICROS_VM_RESIDENT_PAGE_CAPACITY || store->pages[cur].in_use
            || free_count >= MICROS_VM_RESIDENT_PAGE_CAPACITY) {
            return false;
        }
        ++free_count;
    }
    if (free_count + store->used_pages != MICROS_VM_RESIDENT_PAGE_CAPACITY) {
        return false;
    }
    for (size_t i = 0; i < MICROS_VM_RESIDENT_PAGE_CAPACITY; ++i) {
        bool in_use = (store->pages[i].in_use & MICROS_VM_PAGE_FLAG_IN_USE) != 0U;
        bool bit_set =
            ((store->page_in_use_bitmap[i >> 6] >> (i & 63U)) & UINT64_C(1)) != 0U;

        if (bit_set != in_use) {
            return false;
        }
    }

    free_count = 0;
    for (cur = store->free_table_head; cur != MICROS_VM_NODE_NONE; cur = store->tables[cur].left) {
        if (cur >= MICROS_VM_DYNAMIC_TABLE_CAPACITY || store->tables[cur].in_use
            || free_count >= MICROS_VM_DYNAMIC_TABLE_CAPACITY) {
            return false;
        }
        ++free_count;
    }
    if (free_count + store->used_tables != MICROS_VM_DYNAMIC_TABLE_CAPACITY) {
        return false;
    }

    free_count = 0;
    for (cur = store->free_object_head; cur != MICROS_VM_NODE_NONE;
         cur = store->shared_objects[cur].next_free) {
        if (cur >= MICROS_VM_SHARED_OBJECT_CAPACITY || store->shared_objects[cur].in_use
            || free_count >= MICROS_VM_SHARED_OBJECT_CAPACITY) {
            return false;
        }
        ++free_count;
    }
    if (free_count + store->used_objects != MICROS_VM_SHARED_OBJECT_CAPACITY) {
        return false;
    }

    free_count = 0;
    for (cur = store->free_object_page_head; cur != MICROS_VM_NODE_NONE;
         cur = store->object_pages[cur].left) {
        if (cur >= MICROS_VM_OBJECT_PAGE_CAPACITY || store->object_pages[cur].in_use
            || free_count >= MICROS_VM_OBJECT_PAGE_CAPACITY) {
            return false;
        }
        ++free_count;
    }
    if (free_count + store->used_object_pages != MICROS_VM_OBJECT_PAGE_CAPACITY) {
        return false;
    }

    free_count = 0;
    for (cur = store->free_block_head; cur != MICROS_VM_NODE_NONE;
         cur = (uint16_t)store->phys_blocks[cur].physical_address) {
        if (cur >= MICROS_VM_PHYS_BLOCK_CAPACITY || store->phys_blocks[cur].ref_count != 0
            || free_count >= MICROS_VM_PHYS_BLOCK_CAPACITY) {
            return false;
        }
        ++free_count;
    }
    return free_count + store->used_blocks == MICROS_VM_PHYS_BLOCK_CAPACITY;
}
