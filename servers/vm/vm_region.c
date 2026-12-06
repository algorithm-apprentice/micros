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
        || base < MICROS_VM_DYNAMIC_BASE
        || base >= MICROS_VM_DYNAMIC_LIMIT
    ) {
        return false;
    }
    bytes = (uint64_t)page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
    return bytes <= MICROS_VM_DYNAMIC_LIMIT - base;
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
    tbl, struct micros_vm_dynamic_table_node, tables, MICROS_VM_DYNAMIC_TABLE_CAPACITY, uint16_t, middle_index
)

void micros_vm_region_store_init(struct micros_vm_region_store *store)
{
    if (store == NULL) {
        return;
    }
    zero_bytes(store, sizeof(*store));
    for (size_t i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        store->processes[i].region_root = MICROS_VM_NODE_NONE;
        store->processes[i].page_root = MICROS_VM_NODE_NONE;
        store->processes[i].table_root = MICROS_VM_NODE_NONE;
        store->processes[i].next_hint = MICROS_VM_DYNAMIC_BASE;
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
    store->pages[idx].height = 1;
    store->pages[idx].in_use = 1;
    ++store->used_pages;
    return idx;
}

static void free_page_node(struct micros_vm_region_store *store, uint16_t idx)
{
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
        || start < MICROS_VM_DYNAMIC_BASE
        || end > MICROS_VM_DYNAMIC_LIMIT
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
    uint64_t bytes;

    if (store == NULL || !valid_slot(process_slot) || page_count == 0 || base_out == NULL) {
        return false;
    }
    bytes = (uint64_t)page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
    if (bytes > MICROS_VM_DYNAMIC_LIMIT - MICROS_VM_DYNAMIC_BASE) {
        return false;
    }
    if (hint < MICROS_VM_DYNAMIC_BASE || hint >= MICROS_VM_DYNAMIC_LIMIT
        || (hint & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0) {
        hint = MICROS_VM_DYNAMIC_BASE;
    }
    if (find_gap_in_window(store, process_slot, hint, MICROS_VM_DYNAMIC_LIMIT, bytes, base_out)) {
        return true;
    }
    if (hint > MICROS_VM_DYNAMIC_BASE) {
        uint64_t wrap_end = hint;
        if (bytes <= MICROS_VM_DYNAMIC_LIMIT - MICROS_VM_DYNAMIC_BASE) {
            /* Include any gap starting before hint that extends into or past hint. */
            uint64_t max_end = hint + bytes;
            if (max_end > MICROS_VM_DYNAMIC_LIMIT || max_end < hint) {
                max_end = MICROS_VM_DYNAMIC_LIMIT;
            }
            wrap_end = max_end;
        }
        return find_gap_in_window(store, process_slot, MICROS_VM_DYNAMIC_BASE, wrap_end, bytes, base_out);
    }
    return false;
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
    store->regions[idx].flags = flags;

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
    if (node_out != NULL) {
        *node_out = idx;
    }
    return true;
}

bool micros_vm_region_remove(
    struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t node
)
{
    if (
        store == NULL
        || !valid_slot(process_slot)
        || node >= MICROS_VM_REGION_CAPACITY
        || !store->regions[node].in_use
        || store->processes[process_slot].region_count == 0
    ) {
        return false;
    }
    reg_bst_unlink(store->regions, &store->processes[process_slot].region_root, node);
    free_region_node(store, node);
    --store->processes[process_slot].region_count;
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
    uint32_t flags;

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
    flags = left->flags;
    left->page_count = left_pages;
    if (!micros_vm_region_insert(store, process_slot, split_address, right_pages, prot, flags, right_out)) {
        left->page_count = left_pages + right_pages;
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
        || virtual_address < MICROS_VM_DYNAMIC_BASE
        || virtual_address >= MICROS_VM_DYNAMIC_LIMIT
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
    if (node_out != NULL) {
        *node_out = p_idx;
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

    if (
        store == NULL
        || !valid_slot(process_slot)
        || (virtual_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || virtual_address < MICROS_VM_DYNAMIC_BASE
        || virtual_address >= MICROS_VM_DYNAMIC_LIMIT
        || phys_block >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || store->phys_blocks[phys_block].ref_count == 0
        || store->phys_blocks[phys_block].ref_count == UINT32_MAX
        || !micros_vm_prot_is_valid(prot)
        || (prot & MICROS_VM_PROT_WRITE) != 0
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
    if (micros_vm_page_free_count(store) == 0) {
        return false;
    }
    p_idx = alloc_page_node(store);
    ++store->phys_blocks[phys_block].ref_count;
    store->phys_blocks[phys_block].flags |= MICROS_VM_PHYS_BLOCK_KERNEL_SHARED;
    store->pages[p_idx].virtual_address = virtual_address;
    store->pages[p_idx].phys_block = phys_block;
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
    was_mapped = store->pages[node].mapped != 0;
    page_bst_unlink(store->pages, &store->processes[process_slot].page_root, node);
    free_page_node(store, node);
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
    if (freed_physical_out != NULL) {
        *freed_physical_out = pa;
    }
    if (phys_block_freed_out != NULL) {
        *phys_block_freed_out = freed;
    }
    return true;
}

uint16_t micros_vm_table_find(
    const struct micros_vm_region_store *store,
    uint16_t process_slot,
    uint16_t middle_index
)
{
    uint16_t cur;

    if (store == NULL || !valid_slot(process_slot)) {
        return MICROS_VM_NODE_NONE;
    }
    cur = store->processes[process_slot].table_root;
    while (cur != MICROS_VM_NODE_NONE) {
        if (middle_index == store->tables[cur].middle_index) {
            return cur;
        }
        cur = middle_index < store->tables[cur].middle_index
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
    uint16_t middle_index,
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
        || middle_index < MICROS_VM_DYNAMIC_MIDDLE_INDEX_MIN
        || middle_index > MICROS_VM_DYNAMIC_MIDDLE_INDEX_MAX
        || physical_address == 0
        || (physical_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
    ) {
        return false;
    }
    root = &store->processes[process_slot].table_root;
    cur = *root;
    while (cur != MICROS_VM_NODE_NONE) {
        parent = cur;
        if (middle_index == store->tables[cur].middle_index) {
            return false;
        }
        cur = middle_index < store->tables[cur].middle_index
            ? store->tables[cur].left : store->tables[cur].right;
    }
    idx = alloc_table_node(store);
    if (idx == MICROS_VM_NODE_NONE) {
        return false;
    }
    store->tables[idx].middle_index = middle_index;
    store->tables[idx].physical_address = physical_address;
    store->tables[idx].leaf_count = 0;
    store->tables[idx].parent = parent;
    if (parent == MICROS_VM_NODE_NONE) {
        *root = idx;
    } else if (middle_index < store->tables[parent].middle_index) {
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
    uint32_t mapped;
    uint32_t hidden;
    uint16_t *block_refs;
};

static bool check_region_node(
    const struct micros_vm_region_node *node,
    const struct micros_vm_region_node *prev,
    void *ctx
)
{
    (void)ctx;
    if (!valid_region_bounds(node->base, node->page_count) || !micros_vm_prot_is_valid(node->prot)) {
        return false;
    }
    if (prev != NULL && region_end(prev) > node->base) {
        return false;
    }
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
        node->virtual_address < MICROS_VM_DYNAMIC_BASE
        || node->virtual_address >= MICROS_VM_DYNAMIC_LIMIT
        || (node->virtual_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || node->phys_block >= MICROS_VM_PHYS_BLOCK_CAPACITY
        || pctx->store->phys_blocks[node->phys_block].ref_count == 0
        || !micros_vm_prot_is_valid(node->prot)
        || (node->mapped ? node->prot == MICROS_VM_PROT_NONE : node->prot != MICROS_VM_PROT_NONE)
        || ((pctx->store->phys_blocks[node->phys_block].flags & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) != 0
            && (node->prot & MICROS_VM_PROT_WRITE) != 0)
    ) {
        return false;
    }
    ++pctx->block_refs[node->phys_block];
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
    return node->middle_index >= MICROS_VM_DYNAMIC_MIDDLE_INDEX_MIN
        && node->middle_index <= MICROS_VM_DYNAMIC_MIDDLE_INDEX_MAX
        && node->physical_address != 0
        && (node->physical_address & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) == 0
        && node->leaf_count <= 512;
}

bool micros_vm_region_store_validate(const struct micros_vm_region_store *store)
{
    uint32_t total_regions = 0;
    uint32_t total_pages = 0;
    uint32_t total_tables = 0;
    uint32_t used_blocks_counted = 0;
    uint32_t free_count;
    uint16_t cur;
    static uint16_t block_refs[MICROS_VM_PHYS_BLOCK_CAPACITY];

    if (store == NULL) {
        return false;
    }
    zero_bytes(block_refs, sizeof(block_refs));

    for (uint16_t slot = 0; slot < MICROS_PROCESS_CAPACITY; ++slot) {
        const struct micros_vm_process_dynamic *proc = &store->processes[slot];
        struct page_validate_ctx pctx = {store, 0, 0, block_refs};

        if (!reg_validate_tree(store->regions, proc->region_root, proc->region_count, check_region_node, NULL)) {
            return false;
        }
        if (!page_validate_tree(
            store->pages, proc->page_root, proc->mapped_page_count + proc->hidden_page_count,
            check_page_node, &pctx
        )) {
            return false;
        }
        if (pctx.mapped != proc->mapped_page_count || pctx.hidden != proc->hidden_page_count) {
            return false;
        }
        if (!tbl_validate_tree(store->tables, proc->table_root, proc->table_count, check_table_node, NULL)) {
            return false;
        }
        total_regions += proc->region_count;
        total_pages += proc->mapped_page_count + proc->hidden_page_count;
        total_tables += proc->table_count;
    }
    if (total_regions != store->used_regions || total_pages != store->used_pages || total_tables != store->used_tables) {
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
