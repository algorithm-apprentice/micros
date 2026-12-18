#include "servers/vm/vm_region.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static struct micros_vm_region_store store;

struct model_region {
    bool live;
    uint64_t base;
    uint32_t page_count;
    uint32_t prot;
};

static uint64_t next_rng(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * UINT64_C(2685821657736338717);
}

static bool test_avl_logarithmic_and_disjoint(void)
{
    micros_vm_region_store_init(&store);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));

    /* Insert 200 disjoint regions in ascending order (worst case for unbalanced BST). */
    for (uint32_t i = 0; i < 200; ++i) {
        uint64_t base = MICROS_VM_DYNAMIC_BASE + (uint64_t)i * 2 * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t node = MICROS_VM_NODE_NONE;

        EXPECT_TRUE(micros_vm_region_insert(
            &store, 6, base, 1, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &node
        ));
        EXPECT_TRUE(node != MICROS_VM_NODE_NONE);
    }
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    EXPECT_TRUE(store.processes[6].region_count == 200);

    /* Reject exact and partial overlap. */
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, MICROS_VM_DYNAMIC_BASE, 1, MICROS_VM_PROT_READ, 0, NULL
    ));
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, MICROS_VM_DYNAMIC_BASE + MICROS_VM_DYNAMIC_PAGE_SIZE, 2,
        MICROS_VM_PROT_READ, 0, NULL
    ));

    /* Verify O(log R) lookup bound (height of 200-node AVL is <= 11). */
    for (uint32_t i = 0; i < 200; ++i) {
        uint64_t addr = MICROS_VM_DYNAMIC_BASE + (uint64_t)i * 2 * MICROS_VM_DYNAMIC_PAGE_SIZE + 123;
        uint16_t found = micros_vm_region_find_containing(&store, 6, addr);

        EXPECT_TRUE(found != MICROS_VM_NODE_NONE);
        EXPECT_TRUE(store.regions[found].base == (addr & ~UINT64_C(0xfff)));
        EXPECT_TRUE(store.last_lookup_steps <= 12);
    }

    /* Miss between regions. */
    EXPECT_TRUE(
        micros_vm_region_find_containing(
            &store, 6, MICROS_VM_DYNAMIC_BASE + MICROS_VM_DYNAMIC_PAGE_SIZE
        ) == MICROS_VM_NODE_NONE
    );
    EXPECT_TRUE(store.last_lookup_steps <= 12);

    /* Remove all 200 regions in reverse and validate every step. */
    for (uint32_t i = 200; i > 0; --i) {
        uint64_t base = MICROS_VM_DYNAMIC_BASE + (uint64_t)(i - 1) * 2 * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t node = micros_vm_region_find_containing(&store, 6, base);

        EXPECT_TRUE(node != MICROS_VM_NODE_NONE);
        EXPECT_TRUE(micros_vm_region_remove(&store, 6, node));
    }
    EXPECT_TRUE(store.processes[6].region_count == 0);
    EXPECT_TRUE(store.used_regions == 0);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_split_coverage_and_gap_find(void)
{
    uint16_t reg = MICROS_VM_NODE_NONE;
    uint16_t right = MICROS_VM_NODE_NONE;
    uint64_t gap = 0;

    micros_vm_region_store_init(&store);
    EXPECT_TRUE(micros_vm_region_insert(
        &store, 7, MICROS_VM_DYNAMIC_BASE, 4,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &reg
    ));
    EXPECT_TRUE(micros_vm_region_range_is_covered(
        &store, 7, MICROS_VM_DYNAMIC_BASE,
        MICROS_VM_DYNAMIC_BASE + 4 * MICROS_VM_DYNAMIC_PAGE_SIZE
    ));
    EXPECT_TRUE(!micros_vm_region_range_is_covered(
        &store, 7, MICROS_VM_DYNAMIC_BASE,
        MICROS_VM_DYNAMIC_BASE + 5 * MICROS_VM_DYNAMIC_PAGE_SIZE
    ));

    /* Split [0..4) at page 1 -> [0..1) and [1..4), then split [1..4) at page 3 -> [1..3) and [3..4). */
    EXPECT_TRUE(micros_vm_region_split(
        &store, 7, reg, MICROS_VM_DYNAMIC_BASE + MICROS_VM_DYNAMIC_PAGE_SIZE, &right
    ));
    EXPECT_TRUE(store.regions[reg].page_count == 1);
    EXPECT_TRUE(store.regions[right].base == MICROS_VM_DYNAMIC_BASE + MICROS_VM_DYNAMIC_PAGE_SIZE);
    EXPECT_TRUE(store.regions[right].page_count == 3);
    EXPECT_TRUE(micros_vm_region_split(
        &store, 7, right, MICROS_VM_DYNAMIC_BASE + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE, NULL
    ));
    EXPECT_TRUE(store.processes[7].region_count == 3);
    EXPECT_TRUE(micros_vm_region_range_is_covered(
        &store, 7, MICROS_VM_DYNAMIC_BASE,
        MICROS_VM_DYNAMIC_BASE + 4 * MICROS_VM_DYNAMIC_PAGE_SIZE
    ));

    /* Remove middle [1..3) -> coverage now has a hole; gap find with hint=BASE picks page 1! */
    EXPECT_TRUE(micros_vm_region_remove(&store, 7, right));
    EXPECT_TRUE(!micros_vm_region_range_is_covered(
        &store, 7, MICROS_VM_DYNAMIC_BASE,
        MICROS_VM_DYNAMIC_BASE + 4 * MICROS_VM_DYNAMIC_PAGE_SIZE
    ));
    EXPECT_TRUE(micros_vm_region_find_gap(&store, 7, MICROS_VM_DYNAMIC_BASE, 2, &gap));
    EXPECT_TRUE(gap == MICROS_VM_DYNAMIC_BASE + MICROS_VM_DYNAMIC_PAGE_SIZE);

    /* Asking for 3 pages skips the 2-page hole and lands after page 3. */
    EXPECT_TRUE(micros_vm_region_find_gap(&store, 7, MICROS_VM_DYNAMIC_BASE, 3, &gap));
    EXPECT_TRUE(gap == MICROS_VM_DYNAMIC_BASE + 4 * MICROS_VM_DYNAMIC_PAGE_SIZE);

    /* Wrap-around test: hint near LIMIT wraps to the 2-page hole at BASE+1p. */
    EXPECT_TRUE(micros_vm_region_find_gap(
        &store, 7, MICROS_VM_DYNAMIC_LIMIT - MICROS_VM_DYNAMIC_PAGE_SIZE, 2, &gap
    ));
    EXPECT_TRUE(gap == MICROS_VM_DYNAMIC_BASE + MICROS_VM_DYNAMIC_PAGE_SIZE);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_sparse_pages_and_tables(void)
{
    uint16_t p1 = MICROS_VM_NODE_NONE;
    uint16_t p2 = MICROS_VM_NODE_NONE;
    uint16_t t1 = MICROS_VM_NODE_NONE;
    uint64_t freed_pa = 0;
    bool block_freed = false;

    micros_vm_region_store_init(&store);
    EXPECT_TRUE(micros_vm_table_insert(&store, 8, 1, UINT64_C(0x81000000), &t1));
    EXPECT_TRUE(micros_vm_table_find(&store, 8, 1) == t1);
    EXPECT_TRUE(!micros_vm_table_insert(&store, 8, 1, UINT64_C(0x81001000), NULL));

    EXPECT_TRUE(micros_vm_page_insert(
        &store, 8, MICROS_VM_DYNAMIC_BASE + 0x1000, UINT64_C(0x81002000),
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, true, &p1
    ));
    EXPECT_TRUE(micros_vm_page_insert(
        &store, 8, MICROS_VM_DYNAMIC_BASE + 0x5000, UINT64_C(0x81003000),
        MICROS_VM_PROT_READ, true, &p2
    ));
    EXPECT_TRUE(store.processes[8].mapped_page_count == 2);
    EXPECT_TRUE(store.processes[8].hidden_page_count == 0);
    EXPECT_TRUE(micros_vm_page_lower_bound(&store, 8, MICROS_VM_DYNAMIC_BASE) == p1);
    EXPECT_TRUE(micros_vm_page_next(&store, p1) == p2);
    EXPECT_TRUE(micros_vm_page_next(&store, p2) == MICROS_VM_NODE_NONE);

    /* Hide p1 -> VM_HIDDEN preserves phys_block! */
    EXPECT_TRUE(micros_vm_page_set_state(&store, 8, p1, MICROS_VM_PROT_NONE, false));
    EXPECT_TRUE(store.processes[8].mapped_page_count == 1);
    EXPECT_TRUE(store.processes[8].hidden_page_count == 1);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));

    /* Restore p1 -> mapped again! */
    EXPECT_TRUE(micros_vm_page_set_state(&store, 8, p1, MICROS_VM_PROT_READ, true));
    EXPECT_TRUE(store.processes[8].mapped_page_count == 2);
    EXPECT_TRUE(store.processes[8].hidden_page_count == 0);

    EXPECT_TRUE(micros_vm_page_remove(&store, 8, p1, &freed_pa, &block_freed));
    EXPECT_TRUE(block_freed && freed_pa == UINT64_C(0x81002000));
    EXPECT_TRUE(micros_vm_page_remove(&store, 8, p2, &freed_pa, &block_freed));
    EXPECT_TRUE(block_freed && freed_pa == UINT64_C(0x81003000));
    EXPECT_TRUE(micros_vm_table_remove(&store, 8, t1));
    EXPECT_TRUE(store.used_pages == 0 && store.used_blocks == 0 && store.used_tables == 0);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_randomized_region_model(void)
{
    const uint64_t seed = UINT64_C(0x564d524547494f4e);
    uint64_t rng = seed;
    struct model_region model[MICROS_VM_REGION_CAPACITY];
    const uint32_t window_pages = 512;

    memset(model, 0, sizeof(model));
    micros_vm_region_store_init(&store);

    for (uint32_t step = 0; step < 4000; ++step) {
        uint32_t op = (uint32_t)(next_rng(&rng) % 4);
        if (op == 0) {
            /* Random insert */
            uint32_t start_page = (uint32_t)(next_rng(&rng) % window_pages);
            uint32_t count = 1 + (uint32_t)(next_rng(&rng) % 8);
            uint64_t base = MICROS_VM_DYNAMIC_BASE + (uint64_t)start_page * MICROS_VM_DYNAMIC_PAGE_SIZE;
            uint64_t end = base + (uint64_t)count * MICROS_VM_DYNAMIC_PAGE_SIZE;
            bool overlaps = false;
            size_t free_idx = MICROS_VM_REGION_CAPACITY;

            for (size_t i = 0; i < MICROS_VM_REGION_CAPACITY; ++i) {
                if (!model[i].live) {
                    if (free_idx == MICROS_VM_REGION_CAPACITY) {
                        free_idx = i;
                    }
                    continue;
                }
                uint64_t m_end = model[i].base + (uint64_t)model[i].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
                if (base < m_end && model[i].base < end) {
                    overlaps = true;
                }
            }
            bool expected = !overlaps && free_idx < MICROS_VM_REGION_CAPACITY;
            bool actual = micros_vm_region_insert(
                &store, 10, base, count, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, 0, NULL
            );
            if (actual != expected) {
                fprintf(stderr, "seed=%llu step=%u insert mismatch\n", (unsigned long long)seed, step);
                return false;
            }
            if (actual) {
                model[free_idx] = (struct model_region){true, base, count, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE};
            }
        } else if (op == 1) {
            /* Random remove */
            uint32_t probe_page = (uint32_t)(next_rng(&rng) % window_pages);
            uint64_t addr = MICROS_VM_DYNAMIC_BASE + (uint64_t)probe_page * MICROS_VM_DYNAMIC_PAGE_SIZE;
            size_t match = MICROS_VM_REGION_CAPACITY;
            for (size_t i = 0; i < MICROS_VM_REGION_CAPACITY; ++i) {
                if (model[i].live && addr >= model[i].base
                    && addr < model[i].base + (uint64_t)model[i].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE) {
                    match = i;
                    break;
                }
            }
            uint16_t found = micros_vm_region_find_containing(&store, 10, addr);
            if ((found != MICROS_VM_NODE_NONE) != (match != MICROS_VM_REGION_CAPACITY)) {
                fprintf(stderr, "seed=%llu step=%u lookup mismatch\n", (unsigned long long)seed, step);
                return false;
            }
            if (found != MICROS_VM_NODE_NONE) {
                EXPECT_TRUE(store.regions[found].base == model[match].base);
                EXPECT_TRUE(micros_vm_region_remove(&store, 10, found));
                model[match].live = false;
            }
        } else if (op == 2) {
            /* Random split */
            uint32_t probe_page = (uint32_t)(next_rng(&rng) % window_pages);
            uint64_t addr = MICROS_VM_DYNAMIC_BASE + (uint64_t)probe_page * MICROS_VM_DYNAMIC_PAGE_SIZE;
            uint16_t found = micros_vm_region_find_containing(&store, 10, addr);
            if (found != MICROS_VM_NODE_NONE && store.regions[found].page_count > 1
                && micros_vm_region_free_count(&store) > 0) {
                uint32_t left_pages = 1 + (uint32_t)(next_rng(&rng) % (store.regions[found].page_count - 1));
                uint64_t split_va = store.regions[found].base + (uint64_t)left_pages * MICROS_VM_DYNAMIC_PAGE_SIZE;
                size_t m_idx = MICROS_VM_REGION_CAPACITY;
                size_t free_idx = MICROS_VM_REGION_CAPACITY;
                for (size_t i = 0; i < MICROS_VM_REGION_CAPACITY; ++i) {
                    if (model[i].live && model[i].base == store.regions[found].base) {
                        m_idx = i;
                    } else if (!model[i].live && free_idx == MICROS_VM_REGION_CAPACITY) {
                        free_idx = i;
                    }
                }
                EXPECT_TRUE(m_idx < MICROS_VM_REGION_CAPACITY && free_idx < MICROS_VM_REGION_CAPACITY);
                EXPECT_TRUE(micros_vm_region_split(&store, 10, found, split_va, NULL));
                uint32_t right_pages = model[m_idx].page_count - left_pages;
                model[m_idx].page_count = left_pages;
                model[free_idx] = (struct model_region){true, split_va, right_pages, model[m_idx].prot};
            }
        } else {
            /* Random gap find */
            uint32_t count = 1 + (uint32_t)(next_rng(&rng) % 6);
            uint64_t hint = MICROS_VM_DYNAMIC_BASE
                + (uint64_t)(next_rng(&rng) % window_pages) * MICROS_VM_DYNAMIC_PAGE_SIZE;
            uint64_t gap = 0;
            EXPECT_TRUE(micros_vm_region_find_gap(&store, 10, hint, count, &gap));
            uint64_t gap_end = gap + (uint64_t)count * MICROS_VM_DYNAMIC_PAGE_SIZE;
            EXPECT_TRUE(gap >= MICROS_VM_DYNAMIC_BASE && gap_end <= MICROS_VM_DYNAMIC_LIMIT);
            for (size_t i = 0; i < MICROS_VM_REGION_CAPACITY; ++i) {
                if (model[i].live) {
                    uint64_t m_end = model[i].base + (uint64_t)model[i].page_count * MICROS_VM_DYNAMIC_PAGE_SIZE;
                    EXPECT_TRUE(!(gap < m_end && model[i].base < gap_end));
                }
            }
        }
        if ((step % 16) == 0 && !micros_vm_region_store_validate(&store)) {
            fprintf(stderr, "seed=%llu step=%u validate failed\n", (unsigned long long)seed, step);
            return false;
        }
    }
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_cow_shared_blocks_and_replace(void)
{
    uint16_t p_parent = MICROS_VM_NODE_NONE;
    uint16_t p_child = MICROS_VM_NODE_NONE;
    uint64_t va = MICROS_VM_DYNAMIC_BASE;
    uint64_t pa_orig = UINT64_C(0x83000000);
    uint64_t pa_new = UINT64_C(0x83001000);
    uint64_t freed = 0;
    bool block_freed = false;

    micros_vm_region_store_init(&store);
    EXPECT_TRUE(micros_vm_page_insert(
        &store, 6, va, pa_orig, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, true, &p_parent
    ));
    uint16_t blk = store.pages[p_parent].phys_block;
    /* Must reject inserting shared page with PROT_WRITE. */
    EXPECT_TRUE(!micros_vm_page_insert_shared(
        &store, 7, va, blk, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, true, &p_child
    ));
    /* Strip write on parent and share read-only with child. */
    EXPECT_TRUE(micros_vm_page_set_state(&store, 6, p_parent, MICROS_VM_PROT_READ, true));
    EXPECT_TRUE(micros_vm_page_insert_shared(&store, 7, va, blk, MICROS_VM_PROT_READ, true, &p_child));
    EXPECT_TRUE(store.phys_blocks[blk].ref_count == 2
        && (store.phys_blocks[blk].flags & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) != 0
        && micros_vm_region_store_validate(&store));

    /* Sole-owner in-place promotion MUST reject while ref_count == 2! */
    EXPECT_TRUE(!micros_vm_page_cow_replace(
        &store, 7, p_child, pa_orig, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE
    ));
    /* Genuine COW split gives child a private new block and decrements old block to ref_count == 1. */
    EXPECT_TRUE(micros_vm_page_cow_replace(
        &store, 7, p_child, pa_new, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE
    ));
    EXPECT_TRUE(store.phys_blocks[blk].ref_count == 1
        && (store.phys_blocks[blk].flags & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) != 0
        && store.pages[p_child].phys_block != blk
        && store.phys_blocks[store.pages[p_child].phys_block].physical_address == pa_new
        && store.phys_blocks[store.pages[p_child].phys_block].flags == 0
        && micros_vm_region_store_validate(&store));

    /* Parent is now sole owner (ref_count == 1) -> in-place promotion succeeds! */
    EXPECT_TRUE(micros_vm_page_cow_replace(
        &store, 6, p_parent, pa_orig, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE
    ));
    EXPECT_TRUE(store.phys_blocks[blk].ref_count == 1
        && store.phys_blocks[blk].flags == 0
        && store.pages[p_parent].prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE)
        && micros_vm_region_store_validate(&store));

    /* Removing both pages frees both blocks cleanly. */
    EXPECT_TRUE(micros_vm_page_remove(&store, 6, p_parent, &freed, &block_freed)
        && block_freed && freed == pa_orig);
    EXPECT_TRUE(micros_vm_page_remove(&store, 7, p_child, &freed, &block_freed)
        && block_freed && freed == pa_new);
    EXPECT_TRUE(store.used_blocks == 0 && store.used_pages == 0
        && micros_vm_region_store_validate(&store));
    return true;
}

static bool test_full_256gib_va_holes_and_table_keys(void)
{
    uint16_t node = MICROS_VM_NODE_NONE;
    uint16_t t_l1 = MICROS_VM_NODE_NONE;
    uint16_t t_l0 = MICROS_VM_NODE_NONE;
    uint64_t gap = 0;

    micros_vm_region_store_init(&store);

    /* Reject static image and stack holes (exact and boundary-crossing). */
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, UINT64_C(0x40000000), 1, MICROS_VM_PROT_READ, MICROS_VM_MAP_PRIVATE, NULL
    ));
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, UINT64_C(0x3ffff000), 2, MICROS_VM_PROT_READ, MICROS_VM_MAP_PRIVATE, NULL
    ));
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, UINT64_C(0x7fe00000), 1, MICROS_VM_PROT_READ, MICROS_VM_MAP_PRIVATE, NULL
    ));
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, UINT64_C(0x7fdff000), 2, MICROS_VM_PROT_READ, MICROS_VM_MAP_PRIVATE, NULL
    ));
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, UINT64_C(0x001ff000), 2, MICROS_VM_PROT_READ, MICROS_VM_MAP_PRIVATE, NULL
    ));
    EXPECT_TRUE(!micros_vm_region_insert(
        &store, 6, MICROS_VM_DYNAMIC_LIMIT, 1, MICROS_VM_PROT_READ, MICROS_VM_MAP_PRIVATE, NULL
    ));

    /* Accept Window A (0x200000), Window C (64 GiB, 128 GiB, top valid page). */
    EXPECT_TRUE(micros_vm_region_insert(
        &store, 6, MICROS_VM_DYNAMIC_MIN, 1, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &node
    ));
    EXPECT_TRUE(micros_vm_region_insert(
        &store, 6, UINT64_C(0x1000000000), 16, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &node
    ));
    EXPECT_TRUE(micros_vm_region_insert(
        &store, 6, UINT64_C(0x2000000000), 16, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &node
    ));
    EXPECT_TRUE(micros_vm_region_insert(
        &store, 6, MICROS_VM_DYNAMIC_LIMIT - MICROS_VM_DYNAMIC_PAGE_SIZE, 1,
        MICROS_VM_PROT_READ, MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &node
    ));
    EXPECT_TRUE(micros_vm_region_store_validate(&store));

    /* Gap search at end of Window B skips static stack hole into Window C (0x80000000). */
    EXPECT_TRUE(micros_vm_region_find_gap(&store, 6, UINT64_C(0x7fdff000), 4, &gap));
    EXPECT_TRUE(gap == MICROS_VM_STATIC_STACK_HOLE_END);

    /* Gap search inside static image hole snaps to 0x40200000. */
    EXPECT_TRUE(micros_vm_region_find_gap(&store, 6, UINT64_C(0x40010000), 2, &gap));
    EXPECT_TRUE(gap == MICROS_VM_DYNAMIC_BASE);

    /* Unified L1/L0 table_key validation. */
    EXPECT_TRUE(!micros_vm_table_key_is_valid(0U));
    EXPECT_TRUE(micros_vm_table_key_is_valid(1U));
    EXPECT_TRUE(!micros_vm_table_key_is_valid(512U));
    EXPECT_TRUE(micros_vm_table_key_is_valid(513U));
    EXPECT_TRUE(micros_vm_table_key_is_valid(1022U));
    EXPECT_TRUE(!micros_vm_table_key_is_valid(1023U));
    EXPECT_TRUE(micros_vm_table_key_is_valid(1024U));
    EXPECT_TRUE(micros_vm_table_key_is_valid(131070U));
    EXPECT_TRUE(!micros_vm_table_key_is_valid(131071U));
    EXPECT_TRUE(micros_vm_table_key_is_valid(micros_vm_table_key_for_l1(0)));
    EXPECT_TRUE(!micros_vm_table_key_is_valid(micros_vm_table_key_for_l1(1)));
    EXPECT_TRUE(micros_vm_table_key_is_valid(micros_vm_table_key_for_l1(64)));
    EXPECT_TRUE(micros_vm_table_key_is_valid(micros_vm_table_key_for_l1(255)));
    EXPECT_TRUE(!micros_vm_table_key_is_valid(micros_vm_table_key_for_l1(256)));

    /* AVL orders L0 (< 0x80000000) before L1 (>= 0x80000000) for safe teardown. */
    EXPECT_TRUE(micros_vm_table_insert(
        &store, 6, micros_vm_table_key_for_l1(64), UINT64_C(0x84000000), &t_l1
    ));
    EXPECT_TRUE(micros_vm_table_insert(
        &store, 6, micros_vm_table_key_for_va_l0(UINT64_C(0x1000000000)), UINT64_C(0x84001000), &t_l0
    ));
    EXPECT_TRUE(micros_vm_table_first(&store, 6) == t_l0);
    EXPECT_TRUE(micros_vm_table_next(&store, t_l0) == t_l1);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    EXPECT_TRUE(micros_vm_table_remove(&store, 6, t_l0));
    EXPECT_TRUE(micros_vm_table_remove(&store, 6, t_l1));
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

int main(void)
{
    if (!test_avl_logarithmic_and_disjoint()
        || !test_split_coverage_and_gap_find()
        || !test_sparse_pages_and_tables()
        || !test_randomized_region_model()
        || !test_cow_shared_blocks_and_replace()
        || !test_full_256gib_va_holes_and_table_keys()) {
        return 1;
    }
    printf("vm_region_test: PASS\n");
    return 0;
}
