#include "servers/vm/vm_dynamic.h"
#include "micros/perf.h"
#include "micros/signal.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

enum {
    SWAP_TEST_FRAMES = 64,
    SWAP_TEST_DISK_BLOCKS = 128,
    SWAP_TEST_VFS_EP = (1U << MICROS_ENDPOINT_SLOT_BITS) | 5,
    SWAP_TEST_APP_SLOT = 6,
    SWAP_TEST_APP_EP = (1U << MICROS_ENDPOINT_SLOT_BITS) | SWAP_TEST_APP_SLOT,
    SWAP_TEST_CHILD_SLOT = 7,
    SWAP_TEST_CHILD_EP = (2U << MICROS_ENDPOINT_SLOT_BITS) | SWAP_TEST_CHILD_SLOT,
};

struct swap_env {
    bool frame_used[SWAP_TEST_FRAMES];
    uint8_t ram[SWAP_TEST_FRAMES][MICROS_VM_DYNAMIC_PAGE_SIZE];
    uint8_t disk[SWAP_TEST_DISK_BLOCKS][MICROS_VM_DYNAMIC_PAGE_SIZE];
    uint8_t xfer_page[MICROS_VM_DYNAMIC_PAGE_SIZE];
    uint32_t free_frames;
    bool app_active;
    bool child_active;
    uint64_t grant_pinned_va;
    micros_endpoint_t grant_pinned_ep;
    bool fail_next_swap_write;
    bool fail_next_swap_read_stale;
    bool fail_next_load_page;
    uint32_t swap_writes;
    uint32_t swap_reads;
    uint32_t age_calls;
    uint32_t evict_calls;
    uint32_t restore_calls;
    uint32_t kill_calls;
    uint32_t last_kill_cause;
    struct micros_vm_swap_on_req staged_swap_req;
    uint32_t staged_chunk[MICROS_VM_SWAP_CHUNK_MAX_SLOTS];
    struct micros_vm_stats_snapshot captured_stats;
    uint64_t last_mapped_pa[2];
};

static struct micros_vm_region_store g_store;
static struct swap_env g_env;

static uint64_t env_pa(size_t idx)
{
    return UINT64_C(0x84000000) + (uint64_t)idx * MICROS_VM_DYNAMIC_PAGE_SIZE;
}

static bool env_pa_idx(uint64_t pa, size_t *idx_out)
{
    if (pa < UINT64_C(0x84000000)) {
        return false;
    }
    uint64_t off = pa - UINT64_C(0x84000000);
    if ((off & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0U) {
        return false;
    }
    size_t idx = (size_t)(off / MICROS_VM_DYNAMIC_PAGE_SIZE);
    if (idx >= SWAP_TEST_FRAMES) {
        return false;
    }
    *idx_out = idx;
    return true;
}

static void env_init(uint32_t frames)
{
    micros_vm_region_store_init(&g_store);
    memset(&g_env, 0, sizeof(g_env));
    g_env.app_active = true;
    g_env.free_frames = frames;
    for (size_t i = frames; i < SWAP_TEST_FRAMES; ++i) {
        g_env.frame_used[i] = true;
    }
}

static bool cb_alloc_frame(void *ctx, uint64_t *pa_out)
{
    struct swap_env *e = ctx;
    for (size_t i = 0; i < SWAP_TEST_FRAMES; ++i) {
        if (!e->frame_used[i]) {
            e->frame_used[i] = true;
            --e->free_frames;
            memset(e->ram[i], 0, MICROS_VM_DYNAMIC_PAGE_SIZE);
            *pa_out = env_pa(i);
            return true;
        }
    }
    return false;
}

static void cb_free_frame(void *ctx, uint64_t pa)
{
    struct swap_env *e = ctx;
    size_t idx = 0;
    if (env_pa_idx(pa, &idx) && e->frame_used[idx]) {
        e->frame_used[idx] = false;
        ++e->free_frames;
        memset(e->ram[idx], 0, MICROS_VM_DYNAMIC_PAGE_SIZE);
    }
}

static bool cb_has_free_frames(void *ctx, size_t count)
{
    const struct swap_env *e = ctx;
    return e->free_frames >= count;
}

static bool cb_resolve_app(void *ctx, micros_endpoint_t ep, uint16_t *slot)
{
    const struct swap_env *e = ctx;
    if (e->app_active && ep == SWAP_TEST_APP_EP) {
        *slot = SWAP_TEST_APP_SLOT;
        return true;
    }
    if (e->child_active && ep == SWAP_TEST_CHILD_EP) {
        *slot = SWAP_TEST_CHILD_SLOT;
        return true;
    }
    return false;
}

static bool cb_slot_to_ep(void *ctx, uint16_t slot, micros_endpoint_t *ep_out)
{
    const struct swap_env *e = ctx;
    if (e->app_active && slot == SWAP_TEST_APP_SLOT) {
        *ep_out = SWAP_TEST_APP_EP;
        return true;
    }
    if (e->child_active && slot == SWAP_TEST_CHILD_SLOT) {
        *ep_out = SWAP_TEST_CHILD_EP;
        return true;
    }
    return false;
}

static enum micros_syscall_abi_result cb_install_table(
    void *ctx, micros_endpoint_t ep, uint32_t mid, uint64_t pa)
{
    (void)ctx; (void)ep; (void)mid; (void)pa;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_remove_table(
    void *ctx, micros_endpoint_t ep, uint32_t mid, uint64_t pa)
{
    (void)ctx; (void)ep; (void)mid; (void)pa;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_map_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t prot, uint32_t flags)
{
    struct swap_env *e = ctx;
    size_t idx = 0;

    (void)va; (void)prot;
    if (!env_pa_idx(pa, &idx)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (flags == MICROS_VM_DYNAMIC_MAP_ZERO_NEW) {
        memset(e->ram[idx], 0, MICROS_VM_DYNAMIC_PAGE_SIZE);
    } else if (flags == MICROS_VM_DYNAMIC_MAP_RESTORE_HIDDEN) {
        ++e->restore_calls;
    }
    e->last_mapped_pa[ep == SWAP_TEST_CHILD_EP ? 1 : 0] = pa;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_protect_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t prot)
{
    (void)ctx; (void)ep; (void)va; (void)pa; (void)prot;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_unmap_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t flags)
{
    (void)ctx; (void)ep; (void)va; (void)pa; (void)flags;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_fault_resume(
    void *ctx, micros_endpoint_t ep, uint64_t token)
{
    (void)ctx; (void)ep; (void)token;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_fault_kill(
    void *ctx, micros_endpoint_t ep, uint64_t token, uint32_t cause)
{
    struct swap_env *e = ctx;
    (void)ep; (void)token;
    ++e->kill_calls;
    e->last_kill_cause = cause;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_exit_unmap(
    void *ctx, uint64_t et, uint64_t lt, uint64_t gen, uint64_t va, uint64_t pa, uint32_t flags)
{
    (void)ctx; (void)et; (void)lt; (void)gen; (void)va; (void)pa; (void)flags;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_exit_rm_tbl(
    void *ctx, uint64_t et, uint64_t lt, uint64_t gen, uint32_t mid, uint64_t pa)
{
    (void)ctx; (void)et; (void)lt; (void)gen; (void)mid; (void)pa;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_fork_tbl(
    void *ctx, uint64_t lt, uint64_t gen, uint32_t mid, uint64_t pa)
{
    (void)ctx; (void)lt; (void)gen; (void)mid; (void)pa;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_fork_share(
    void *ctx, micros_endpoint_t pep, uint64_t lt, uint64_t gen, uint64_t va, uint64_t pa, uint32_t flags)
{
    (void)ctx; (void)pep; (void)lt; (void)gen; (void)va; (void)pa; (void)flags;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_cow_split(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t old_pa, uint64_t new_pa, uint32_t prot, uint32_t flags)
{
    struct swap_env *e = ctx;
    size_t oi = 0, ni = 0;

    (void)ep; (void)va; (void)prot; (void)flags;
    if (!env_pa_idx(old_pa, &oi) || !env_pa_idx(new_pa, &ni)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (ni != oi) {
        memcpy(e->ram[ni], e->ram[oi], MICROS_VM_DYNAMIC_PAGE_SIZE);
    }
    return MICROS_SYSCALL_ABI_OK;
}

static bool cb_is_vfs(void *ctx, micros_endpoint_t ep)
{
    (void)ctx;
    return ep == SWAP_TEST_VFS_EP;
}

static enum micros_syscall_abi_result cb_load_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t prot, uint32_t flags)
{
    struct swap_env *e = ctx;
    size_t idx = 0;

    (void)ep; (void)va; (void)prot; (void)flags;
    if (e->fail_next_load_page) {
        e->fail_next_load_page = false;
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!env_pa_idx(pa, &idx)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    memcpy(e->ram[idx], e->xfer_page, MICROS_VM_DYNAMIC_PAGE_SIZE);
    memset(e->xfer_page, 0, MICROS_VM_DYNAMIC_PAGE_SIZE);
    e->last_mapped_pa[ep == SWAP_TEST_CHILD_EP ? 1 : 0] = pa;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_age_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa)
{
    struct swap_env *e = ctx;
    (void)pa;
    ++e->age_calls;
    if (e->grant_pinned_va != 0U && ep == e->grant_pinned_ep && va == e->grant_pinned_va) {
        return MICROS_SYSCALL_ABI_WOULD_BLOCK;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result cb_evict_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t flags)
{
    struct swap_env *e = ctx;
    size_t idx = 0;

    (void)flags;
    ++e->evict_calls;
    if (e->grant_pinned_va != 0U && ep == e->grant_pinned_ep && va == e->grant_pinned_va) {
        return MICROS_SYSCALL_ABI_WOULD_BLOCK;
    }
    if (!env_pa_idx(pa, &idx)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    memcpy(e->xfer_page, e->ram[idx], MICROS_VM_DYNAMIC_PAGE_SIZE);
    memset(e->ram[idx], 0, MICROS_VM_DYNAMIC_PAGE_SIZE);
    return MICROS_SYSCALL_ABI_OK;
}

static bool cb_swap_write(void *ctx, uint32_t blk)
{
    struct swap_env *e = ctx;
    if (blk == 0U || blk >= SWAP_TEST_DISK_BLOCKS) {
        return false;
    }
    if (e->fail_next_swap_write) {
        e->fail_next_swap_write = false;
        return false;
    }
    memcpy(e->disk[blk], e->xfer_page, MICROS_VM_DYNAMIC_PAGE_SIZE);
    memset(e->xfer_page, 0, MICROS_VM_DYNAMIC_PAGE_SIZE);
    ++e->swap_writes;
    return true;
}

static bool cb_swap_read(void *ctx, uint32_t blk, bool *stale_out)
{
    struct swap_env *e = ctx;
    if (stale_out != NULL) {
        *stale_out = false;
    }
    if (blk == 0U || blk >= SWAP_TEST_DISK_BLOCKS) {
        return false;
    }
    if (e->fail_next_swap_read_stale) {
        e->fail_next_swap_read_stale = false;
        if (stale_out != NULL) {
            *stale_out = true;
        }
        return false;
    }
    memcpy(e->xfer_page, e->disk[blk], MICROS_VM_DYNAMIC_PAGE_SIZE);
    ++e->swap_reads;
    return true;
}

static bool cb_copy_from_bytes(
    void *ctx, micros_endpoint_t ep, uint32_t grant, void *dst, size_t len)
{
    struct swap_env *e = ctx;
    (void)ep;
    if (grant == 1U && len == sizeof(e->staged_swap_req)) {
        memcpy(dst, &e->staged_swap_req, len);
        return true;
    }
    if (grant == 2U && len > 0U && len <= sizeof(e->staged_chunk)) {
        memcpy(dst, e->staged_chunk, len);
        return true;
    }
    return false;
}

static bool cb_copy_to_grant(
    void *ctx, micros_endpoint_t ep, uint32_t grant, const void *src, size_t len)
{
    struct swap_env *e = ctx;
    (void)ep;
    if (grant == 0U || len != sizeof(e->captured_stats)) {
        return false;
    }
    memcpy(&e->captured_stats, src, len);
    return true;
}

static void cb_frame_stats(
    void *ctx, uint64_t *tot, uint64_t *fr, uint64_t *w, uint64_t *dw, uint64_t *dt)
{
    const struct swap_env *e = ctx;
    *tot = SWAP_TEST_FRAMES;
    *fr = e->free_frames;
    *w = SWAP_TEST_FRAMES - e->free_frames;
    *dw = *w;
    *dt = 0;
}

static const struct micros_vm_dynamic_backend g_backend = {
    .alloc_frame = cb_alloc_frame,
    .free_frame = cb_free_frame,
    .has_free_frames = cb_has_free_frames,
    .resolve_application = cb_resolve_app,
    .install_table = cb_install_table,
    .remove_table = cb_remove_table,
    .map_page = cb_map_page,
    .protect_page = cb_protect_page,
    .unmap_page = cb_unmap_page,
    .fault_resume = cb_fault_resume,
    .fault_kill = cb_fault_kill,
    .exit_unmap_page = cb_exit_unmap,
    .exit_remove_table = cb_exit_rm_tbl,
    .fork_install_table = cb_fork_tbl,
    .fork_share_page = cb_fork_share,
    .cow_split = cb_cow_split,
    .is_vfs_endpoint = cb_is_vfs,
    .load_page = cb_load_page,
    .copy_to_grant = cb_copy_to_grant,
    .query_frame_stats = cb_frame_stats,
    .slot_to_endpoint = cb_slot_to_ep,
    .age_page = cb_age_page,
    .evict_page = cb_evict_page,
    .swap_write_block = cb_swap_write,
    .swap_read_block = cb_swap_read,
    .copy_from_grant_bytes = cb_copy_from_bytes,
};

static bool do_swapon(uint32_t pages)
{
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    memset(&g_env.staged_swap_req, 0, sizeof(g_env.staged_swap_req));
    g_env.staged_swap_req.version = MICROS_VM_SWAP_HEADER_VERSION;
    g_env.staged_swap_req.page_count = pages;
    for (uint32_t i = 0; i < pages; ++i) {
        g_env.staged_swap_req.disk_blocks[i] = 10U + i;
    }
    micros_vm_user_encode_swap_ctl(
        MICROS_VM_SWAP_CTL_ON, 1U, (uint32_t)sizeof(g_env.staged_swap_req), &req
    );
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    return micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK;
}

static enum micros_vm_user_result do_swapoff(void)
{
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    micros_vm_user_encode_swap_ctl(MICROS_VM_SWAP_CTL_OFF, 0U, 0U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    if (!micros_vm_user_decode_reply(&rep, &dec)) {
        return MICROS_VM_USER_RESULT_STATE;
    }
    return dec.result;
}

static bool do_set_limit(uint32_t limit)
{
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    micros_vm_user_encode_swap_ctl(MICROS_VM_SWAP_CTL_SET_LIMIT, limit, 0U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    return micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK;
}

static bool do_mmap(micros_endpoint_t ep, uint64_t pages, uint64_t *base_out)
{
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    micros_vm_user_encode_mmap(
        0U, pages * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = ep;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    if (!micros_vm_user_decode_reply(&rep, &dec) || dec.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    *base_out = dec.address;
    return true;
}

static bool do_fault(micros_endpoint_t ep, uint64_t va, bool write)
{
    struct micros_vm_page_fault_info f = {
        .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
        .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
        .endpoint = ep,
        .cause = write ? 15U : 13U,
        .fault_address = va,
        .fault_token = 1U,
    };
    uint32_t kills_before = g_env.kill_calls;
    if (!micros_vm_dynamic_handle_page_fault(&g_store, &g_backend, &g_env, &f)) {
        return false;
    }
    return g_env.kill_calls == kills_before;
}

static uint8_t *ram_for_va(uint16_t slot, uint64_t va)
{
    uint16_t node = micros_vm_page_find(&g_store, slot, va);
    if (node == MICROS_VM_NODE_NONE || g_store.pages[node].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
        return NULL;
    }
    uint64_t pa = g_store.phys_blocks[g_store.pages[node].phys_block].physical_address;
    size_t idx = 0;
    return env_pa_idx(pa, &idx) ? g_env.ram[idx] : NULL;
}

static void fill_pattern(uint8_t *page, uint32_t seed)
{
    for (size_t i = 0; i < MICROS_VM_DYNAMIC_PAGE_SIZE; ++i) {
        page[i] = (uint8_t)((seed * 37U + (uint32_t)i * 13U + (uint32_t)(i >> 8)) & 0xffU);
    }
}

static bool check_pattern(const uint8_t *page, uint32_t seed)
{
    for (size_t i = 0; i < MICROS_VM_DYNAMIC_PAGE_SIZE; ++i) {
        uint8_t exp = (uint8_t)((seed * 37U + (uint32_t)i * 13U + (uint32_t)(i >> 8)) & 0xffU);
        if (page[i] != exp) {
            return false;
        }
    }
    return true;
}

static bool test_overcommit_and_byte_exact_swap(void)
{
    uint64_t base = 0;
    env_init(64);
    CHECK(do_swapon(32));
    CHECK(do_set_limit(8));
    CHECK(do_mmap(SWAP_TEST_APP_EP, 24, &base));

    /* Write deterministic unique patterns to all 24 pages (> 8 reclaim_limit -> >= 16 swapped out). */
    for (uint32_t i = 0; i < 24U; ++i) {
        uint64_t va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        CHECK(do_fault(SWAP_TEST_APP_EP, va, true));
        uint8_t *p = ram_for_va(SWAP_TEST_APP_SLOT, va);
        CHECK(p != NULL);
        fill_pattern(p, 0x100U + i);
    }
    CHECK(g_store.stat_swap_out_pages >= 16U);
    CHECK(g_store.swap_used_slots >= 16U);
    CHECK(micros_vm_region_store_validate(&g_store));

    /* Fault every single page back in and verify all 4096 bytes match exact original pattern! */
    for (uint32_t i = 0; i < 24U; ++i) {
        uint64_t va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t node = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, va);
        CHECK(node != MICROS_VM_NODE_NONE);
        if (g_store.pages[node].mapped == 0) {
            CHECK(do_fault(SWAP_TEST_APP_EP, va, false));
        }
        uint8_t *p = ram_for_va(SWAP_TEST_APP_SLOT, va);
        CHECK(p != NULL && check_pattern(p, 0x100U + i));
    }
    CHECK(g_store.stat_swap_in_pages >= 16U);
    CHECK(micros_vm_region_store_validate(&g_store));
    return true;
}

static bool test_clock_hot_vs_cold_and_mlock_and_grant_pin(void)
{
    uint64_t base = 0;
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    env_init(64);
    CHECK(do_swapon(32));
    CHECK(do_set_limit(8));
    CHECK(do_mmap(SWAP_TEST_APP_EP, 16, &base));

    /* Touch pages 0..7. Lock pages 0..1 with mlock(); mark page 2 grant-pinned. */
    for (uint32_t i = 0; i < 8U; ++i) {
        uint64_t va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        CHECK(do_fault(SWAP_TEST_APP_EP, va, true));
        fill_pattern(ram_for_va(SWAP_TEST_APP_SLOT, va), 0x200U + i);
    }
    micros_vm_user_encode_mlock(base, 2U * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = SWAP_TEST_APP_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    CHECK(g_store.stat_mlocked_pages == 2U);

    g_env.grant_pinned_ep = SWAP_TEST_APP_EP;
    g_env.grant_pinned_va = base + 2U * MICROS_VM_DYNAMIC_PAGE_SIZE;

    /* Trigger first Clock sweep via page 8 -> pages 3..7 get aged (VM_HIDDEN); immediately re-touch page 3 ("hot")! */
    CHECK(do_fault(SWAP_TEST_APP_EP, base + 8U * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    uint16_t hot_node = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, base + 3U * MICROS_VM_DYNAMIC_PAGE_SIZE);
    CHECK(hot_node != MICROS_VM_NODE_NONE);
    CHECK(g_store.pages[hot_node].mapped == 0 && g_store.pages[hot_node].swap_slot == MICROS_VM_SWAP_SLOT_NONE);
    CHECK(do_fault(SWAP_TEST_APP_EP, base + 3U * MICROS_VM_DYNAMIC_PAGE_SIZE, false));
    CHECK(g_store.stat_clock_minor_faults >= 1U);

    /* Fault pages 9..15 -> forces aggressive eviction. mlock'd 0..1 and grant-pinned 2 MUST stay resident! */
    for (uint32_t i = 9U; i < 16U; ++i) {
        uint64_t va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        CHECK(do_fault(SWAP_TEST_APP_EP, va, true));
        fill_pattern(ram_for_va(SWAP_TEST_APP_SLOT, va), 0x200U + i);
    }
    for (uint32_t i = 0; i < 3U; ++i) {
        uint16_t n = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE);
        CHECK(n != MICROS_VM_NODE_NONE && g_store.pages[n].swap_slot == MICROS_VM_SWAP_SLOT_NONE);
    }

    /* Find a swapped page and call mlock() on it -> must fault it in and pin it! */
    uint32_t swapped_idx = 99U;
    for (uint32_t i = 4U; i < 8U; ++i) {
        uint16_t n = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE);
        if (n != MICROS_VM_NODE_NONE && g_store.pages[n].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            swapped_idx = i;
            break;
        }
    }
    CHECK(swapped_idx != 99U);
    micros_vm_user_encode_mlock(
        base + (uint64_t)swapped_idx * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_DYNAMIC_PAGE_SIZE, &req
    );
    req.source = SWAP_TEST_APP_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    CHECK(g_store.stat_mlocked_pages == 3U);
    CHECK(check_pattern(ram_for_va(SWAP_TEST_APP_SLOT, base + (uint64_t)swapped_idx * MICROS_VM_DYNAMIC_PAGE_SIZE),
                        0x200U + swapped_idx));

    /* munlockall releases all pins cleanly. */
    micros_vm_user_encode_munlockall(&req);
    req.source = SWAP_TEST_APP_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    CHECK(g_store.stat_mlocked_pages == 0U);
    CHECK(micros_vm_region_store_validate(&g_store));
    return true;
}

static bool test_io_rollback_fork_swapoff_and_oom(void)
{
    uint64_t base = 0;
    enum micros_vm_control_result fork_res = MICROS_VM_CONTROL_RESULT_STATE;

    /* 1. Lossless I/O rollback on BLK write failure. */
    env_init(64);
    CHECK(do_swapon(16));
    CHECK(do_set_limit(4));
    CHECK(do_mmap(SWAP_TEST_APP_EP, 10, &base));
    for (uint32_t i = 0; i < 4U; ++i) {
        uint64_t va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        CHECK(do_fault(SWAP_TEST_APP_EP, va, true));
        fill_pattern(ram_for_va(SWAP_TEST_APP_SLOT, va), 0x300U + i);
    }
    /* First fault over soft reclaim_limit ages pages 0..3; second fault attempts swap write. */
    CHECK(do_fault(SWAP_TEST_APP_EP, base + 4U * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    fill_pattern(ram_for_va(SWAP_TEST_APP_SLOT, base + 4U * MICROS_VM_DYNAMIC_PAGE_SIZE), 0x304U);
    g_env.fail_next_swap_write = true;
    CHECK(do_fault(SWAP_TEST_APP_EP, base + 5U * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    fill_pattern(ram_for_va(SWAP_TEST_APP_SLOT, base + 5U * MICROS_VM_DYNAMIC_PAGE_SIZE), 0x305U);
    /* Failed write actually occurred and rolled back cleanly -> zero slots leaked, original bytes intact! */
    CHECK(!g_env.fail_next_swap_write);
    CHECK(g_store.swap_used_slots == 0U);
    for (uint32_t i = 0; i < 4U; ++i) {
        uint64_t va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t n = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, va);
        CHECK(n != MICROS_VM_NODE_NONE && g_store.pages[n].swap_slot == MICROS_VM_SWAP_SLOT_NONE);
        if (g_store.pages[n].mapped == 0) {
            CHECK(do_fault(SWAP_TEST_APP_EP, va, false));
        }
        CHECK(check_pattern(ram_for_va(SWAP_TEST_APP_SLOT, va), 0x300U + i));
    }

    /* 2. Swap out pages, fork() child (zero I/O!), verify independent private fault-in & swapoff! */
    for (uint32_t i = 6U; i < 10U; ++i) {
        uint64_t va = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t n = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, va);
        if (n == MICROS_VM_NODE_NONE || g_store.pages[n].mapped == 0) {
            CHECK(do_fault(SWAP_TEST_APP_EP, va, true));
        }
        fill_pattern(ram_for_va(SWAP_TEST_APP_SLOT, va), 0x300U + i);
    }
    CHECK(g_store.swap_used_slots >= 3U);
    uint32_t reads_before_fork = g_env.swap_reads;
    uint32_t writes_before_fork = g_env.swap_writes;
    g_env.child_active = true;
    CHECK(micros_vm_dynamic_clone_fork(
        &g_store, &g_backend, &g_env,
        SWAP_TEST_APP_SLOT, SWAP_TEST_CHILD_SLOT,
        SWAP_TEST_APP_EP, 0x1111, 2U, &fork_res
    ));
    CHECK(fork_res == MICROS_VM_CONTROL_RESULT_OK);
    CHECK(g_env.swap_reads == reads_before_fork && g_env.swap_writes == writes_before_fork);
    CHECK(g_store.processes[SWAP_TEST_CHILD_SLOT].swapped_page_count ==
          g_store.processes[SWAP_TEST_APP_SLOT].swapped_page_count);
    CHECK(micros_vm_region_store_validate(&g_store));

    /* Find one swapped page shared by parent & child; child writes new pattern, parent still sees old! */
    uint32_t shared_i = 99U;
    for (uint32_t i = 0; i < 8U; ++i) {
        uint16_t pn = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE);
        if (pn != MICROS_VM_NODE_NONE && g_store.pages[pn].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            shared_i = i;
            break;
        }
    }
    CHECK(shared_i != 99U);
    uint64_t shared_va = base + (uint64_t)shared_i * MICROS_VM_DYNAMIC_PAGE_SIZE;
    CHECK(do_fault(SWAP_TEST_CHILD_EP, shared_va, true));
    uint8_t *cp = ram_for_va(SWAP_TEST_CHILD_SLOT, shared_va);
    CHECK(cp != NULL && check_pattern(cp, 0x300U + shared_i));
    fill_pattern(cp, 0x999U);

    /* swapoff with zero free frames -> ENOMEM rollback, swap stays active & valid! */
    uint32_t saved_free = g_env.free_frames;
    bool saved_used[SWAP_TEST_FRAMES];
    memcpy(saved_used, g_env.frame_used, sizeof(saved_used));
    for (size_t i = 0; i < SWAP_TEST_FRAMES; ++i) {
        g_env.frame_used[i] = true;
    }
    g_env.free_frames = 0;
    CHECK(do_swapoff() == MICROS_VM_USER_RESULT_NO_SPACE);
    CHECK(g_store.swap_active);
    CHECK(micros_vm_region_store_validate(&g_store));
    memcpy(g_env.frame_used, saved_used, sizeof(saved_used));
    g_env.free_frames = saved_free;

    /* swapoff with plenty of frames -> restores ALL swapped pages in parent & child and disables swap! */
    CHECK(do_set_limit(0));
    CHECK(do_swapoff() == MICROS_VM_USER_RESULT_OK);
    CHECK(!g_store.swap_active && g_store.swap_used_slots == 0U);
    CHECK(micros_vm_region_store_validate(&g_store));

    /* Verify parent's shared_va still has its EXACT original untouched pattern! */
    uint16_t pn = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, shared_va);
    CHECK(pn != MICROS_VM_NODE_NONE && g_store.pages[pn].swap_slot == MICROS_VM_SWAP_SLOT_NONE);
    if (g_store.pages[pn].mapped == 0) {
        CHECK(do_fault(SWAP_TEST_APP_EP, shared_va, false));
    }
    CHECK(check_pattern(ram_for_va(SWAP_TEST_APP_SLOT, shared_va), 0x300U + shared_i));

    /* Child exit cleans up all dynamic state cleanly. */
    CHECK(micros_vm_dynamic_release_process_exit(&g_store, &g_backend, &g_env, SWAP_TEST_CHILD_SLOT, 1, 1, 2));
    CHECK(micros_vm_region_store_validate(&g_store));

    /* 3. OOM killer: exhaust physical frames with swap OFF -> fault_kill(MICROS_FAULT_CAUSE_OOM)! */
    env_init(4); /* 1 L0 table + 3 data frames */
    CHECK(do_mmap(SWAP_TEST_APP_EP, 6, &base));
    for (uint32_t i = 0; i < 3U; ++i) {
        CHECK(do_fault(SWAP_TEST_APP_EP, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    }
    CHECK(!do_fault(SWAP_TEST_APP_EP, base + 3U * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    CHECK(g_env.kill_calls == 1U && g_env.last_kill_cause == MICROS_FAULT_CAUSE_OOM);
    CHECK(g_store.stat_oom_kills == 1U);

    /* 4. Duplicate disk blocks rejected on SWAPON & QUERY_STATS snapshot matches. */
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    memset(&g_env.staged_swap_req, 0, sizeof(g_env.staged_swap_req));
    g_env.staged_swap_req.version = MICROS_VM_SWAP_HEADER_VERSION;
    g_env.staged_swap_req.page_count = 2U;
    g_env.staged_swap_req.disk_blocks[0] = 42U;
    g_env.staged_swap_req.disk_blocks[1] = 42U;
    micros_vm_user_encode_swap_ctl(
        MICROS_VM_SWAP_CTL_ON, 1U, (uint32_t)sizeof(g_env.staged_swap_req), &req
    );
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_MALFORMED);

    memset(&req, 0, sizeof(req));
    req.type = MICROS_VM_MESSAGE_QUERY_STATS;
    req.payload[0] = (uint8_t)MICROS_VM_DYNAMIC_PROTOCOL_VERSION;
    req.payload[4] = 1U;
    req.payload[8] = (uint8_t)(MICROS_VM_STATS_SNAPSHOT_SIZE & 0xffU);
    req.payload[9] = (uint8_t)((MICROS_VM_STATS_SNAPSHOT_SIZE >> 8) & 0xffU);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    CHECK(g_env.captured_stats.oom_kills == 1U && g_env.captured_stats.swap_total_pages == 0U);
    return true;
}

static bool test_review_regressions(void)
{
    uint64_t base = 0;
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    /* R1: Failed swap_write_block + failed load_page rollback (concurrent victim exit/detach)
     * must cleanly remove the stale page node and release the physical frame without leaking! */
    env_init(16);
    CHECK(do_swapon(16));
    CHECK(do_set_limit(4));
    CHECK(do_mmap(SWAP_TEST_APP_EP, 8, &base));
    for (uint32_t i = 0; i < 5U; ++i) {
        CHECK(do_fault(SWAP_TEST_APP_EP, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    }
    uint32_t free_before = g_env.free_frames;
    g_env.fail_next_swap_write = true;
    g_env.fail_next_load_page = true;
    CHECK(do_fault(SWAP_TEST_APP_EP, base + 5U * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    CHECK(!g_env.fail_next_swap_write && !g_env.fail_next_load_page);
    /* Victim frame was freed while new page 5 consumed 1 frame -> net free_frames unchanged! */
    CHECK(g_env.free_frames == free_before);
    CHECK(micros_vm_region_store_validate(&g_store));

    /* R2: munmap() of Clock-aged hidden & swapped pages must release empty L0 tables (zero leak)! */
    env_init(32);
    CHECK(do_swapon(16));
    CHECK(do_set_limit(4));
    CHECK(do_mmap(SWAP_TEST_APP_EP, 8, &base));
    for (uint32_t i = 0; i < 8U; ++i) {
        CHECK(do_fault(SWAP_TEST_APP_EP, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    }
    CHECK(g_store.processes[SWAP_TEST_APP_SLOT].table_count == 1U);
    CHECK(g_store.processes[SWAP_TEST_APP_SLOT].swapped_page_count > 0U);
    micros_vm_user_encode_munmap(base, 8U * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = SWAP_TEST_APP_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    CHECK(g_store.processes[SWAP_TEST_APP_SLOT].table_count == 0U);
    CHECK(g_env.free_frames == 32U);
    CHECK(micros_vm_region_store_validate(&g_store));

    /* R3: swapoff fail-fast NO_SPACE leaves swapped pages untouched without draining RAM! */
    env_init(7); /* 1 L0 table + 6 data frames */
    CHECK(do_swapon(16));
    CHECK(do_set_limit(4));
    CHECK(do_mmap(SWAP_TEST_APP_EP, 9, &base));
    for (uint32_t i = 0; i < 9U; ++i) {
        CHECK(do_fault(SWAP_TEST_APP_EP, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    }
    uint32_t used_before = g_store.swap_used_slots;
    uint32_t reads_before = g_env.swap_reads;
    CHECK(used_before >= 4U && g_env.free_frames < used_before);
    CHECK(do_swapoff() == MICROS_VM_USER_RESULT_NO_SPACE);
    CHECK(g_store.swap_active && g_store.swap_used_slots == used_before && g_env.swap_reads == reads_before);
    CHECK(micros_vm_region_store_validate(&g_store));

    /* R4: Partial mlock() failure rolls back newly locked pages while preserving previously locked pages! */
    env_init(4); /* 1 L0 table + 3 data frames */
    CHECK(do_mmap(SWAP_TEST_APP_EP, 5, &base));
    CHECK(do_fault(SWAP_TEST_APP_EP, base, true));
    micros_vm_user_encode_mlock(base, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = SWAP_TEST_APP_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    CHECK(g_store.stat_mlocked_pages == 1U);
    /* Locking 5 pages requires 5 frames > 3 available -> fails NO_SPACE and preserves exact 1 pre-locked page! */
    micros_vm_user_encode_mlock(base, 5U * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = SWAP_TEST_APP_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_NO_SPACE);
    CHECK(g_store.stat_mlocked_pages == 1U);
    CHECK(micros_vm_region_store_validate(&g_store));

    /* R5 (M18): Stale BLK during swap-in resumes thread cleanly (no fault_kill, zero leak)
     * so VM can process PM's UPDATE_BLK and satisfy the immediate re-fault seamlessly. */
    env_init(16);
    CHECK(do_swapon(16));
    CHECK(do_set_limit(4));
    CHECK(do_mmap(SWAP_TEST_APP_EP, 8, &base));
    for (uint32_t i = 0; i < 8U; ++i) {
        CHECK(do_fault(SWAP_TEST_APP_EP, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE, true));
    }
    uint64_t swapped_va = 0U;
    uint16_t orig_swap_slot = MICROS_VM_SWAP_SLOT_NONE;
    for (uint32_t i = 0; i < 8U; ++i) {
        uint64_t cand = base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint16_t node = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, cand);
        if (node != MICROS_VM_NODE_NONE && g_store.pages[node].swap_slot != MICROS_VM_SWAP_SLOT_NONE) {
            swapped_va = cand;
            orig_swap_slot = g_store.pages[node].swap_slot;
            break;
        }
    }
    CHECK(swapped_va != 0U && orig_swap_slot != MICROS_VM_SWAP_SLOT_NONE);
    uint32_t free_pre_stale = g_env.free_frames;
    uint32_t swapped_pre_stale = g_store.swap_used_slots;
    g_env.fail_next_swap_read_stale = true;
    /* First fault hits stale BLK -> fault_resume (not fault_kill!), swap slot preserved, no frame leak. */
    CHECK(do_fault(SWAP_TEST_APP_EP, swapped_va, false));
    CHECK(!g_env.fail_next_swap_read_stale);
    CHECK(g_env.kill_calls == 0U && g_store.stat_fault_kills == 0U);
    {
        uint16_t node = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, swapped_va);
        CHECK(node != MICROS_VM_NODE_NONE && g_store.pages[node].swap_slot == orig_swap_slot);
    }
    CHECK(g_store.swap_used_slots >= swapped_pre_stale);
    CHECK(g_env.free_frames == free_pre_stale + (g_store.swap_used_slots - swapped_pre_stale));
    /* Immediate re-fault after BLK rotation swaps the page in cleanly. */
    CHECK(do_fault(SWAP_TEST_APP_EP, swapped_va, false));
    CHECK(g_env.kill_calls == 0U);
    {
        uint16_t node = micros_vm_page_find(&g_store, SWAP_TEST_APP_SLOT, swapped_va);
        CHECK(node != MICROS_VM_NODE_NONE && g_store.pages[node].swap_slot == MICROS_VM_SWAP_SLOT_NONE);
    }
    CHECK(micros_vm_region_store_validate(&g_store));
    return true;
}

static bool test_chunked_64mib_swap_and_heapsort_dedup(void)
{
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply dec;

    env_init(16);

    /* 1. Out-of-order chunk (start_slot != 0 before chunk 0) rejected cleanly. */
    g_env.staged_chunk[0] = 100U;
    micros_vm_user_encode_swap_ctl_chunk(2U, 4U, 1024U, 2048U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_MALFORMED);

    /* 2. Full 64 MiB (16384 slots = 16 chunks of 1024) with a cross-chunk duplicate
     *    (slot 0 == slot 16383) MUST be caught by O(N log N) heapsort dedup! */
    for (uint32_t chunk = 0U; chunk < 16U; ++chunk) {
        uint32_t start = chunk * MICROS_VM_SWAP_CHUNK_MAX_SLOTS;

        for (uint32_t i = 0U; i < MICROS_VM_SWAP_CHUNK_MAX_SLOTS; ++i) {
            /* Reverse order to exercise non-trivial heapsort work. */
            g_env.staged_chunk[i] = 50000U - (start + i);
        }
        if (chunk == 15U) {
            g_env.staged_chunk[MICROS_VM_SWAP_CHUNK_MAX_SLOTS - 1U] = 50000U; /* dup of slot 0! */
        }
        micros_vm_user_encode_swap_ctl_chunk(
            2U, MICROS_VM_SWAP_CHUNK_MAX_SLOTS * 4U, start, MICROS_VM_SWAP_MAX_SLOTS, &req
        );
        req.source = SWAP_TEST_VFS_EP;
        micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
        CHECK(micros_vm_user_decode_reply(&rep, &dec)
            && dec.result == MICROS_VM_USER_RESULT_OK
            && dec.address == start + MICROS_VM_SWAP_CHUNK_MAX_SLOTS);
    }
    micros_vm_user_encode_swap_ctl(MICROS_VM_SWAP_CTL_ACTIVATE, MICROS_VM_SWAP_MAX_SLOTS, 0U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_MALFORMED);
    CHECK(!g_store.swap_active && !g_store.swap_staging_active);

    /* 3. Clean 64 MiB (16384 unique blocks) activates & swapoffs cleanly! */
    for (uint32_t chunk = 0U; chunk < 16U; ++chunk) {
        uint32_t start = chunk * MICROS_VM_SWAP_CHUNK_MAX_SLOTS;

        for (uint32_t i = 0U; i < MICROS_VM_SWAP_CHUNK_MAX_SLOTS; ++i) {
            g_env.staged_chunk[i] = 50000U - (start + i);
        }
        micros_vm_user_encode_swap_ctl_chunk(
            2U, MICROS_VM_SWAP_CHUNK_MAX_SLOTS * 4U, start, MICROS_VM_SWAP_MAX_SLOTS, &req
        );
        req.source = SWAP_TEST_VFS_EP;
        micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
        CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    }
    micros_vm_user_encode_swap_ctl(MICROS_VM_SWAP_CTL_ACTIVATE, MICROS_VM_SWAP_MAX_SLOTS, 0U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec)
        && dec.result == MICROS_VM_USER_RESULT_OK
        && dec.address == MICROS_VM_SWAP_MAX_SLOTS);
    CHECK(g_store.swap_active && g_store.swap_total_slots == MICROS_VM_SWAP_MAX_SLOTS);
    CHECK(micros_vm_region_store_validate(&g_store));
    CHECK(do_swapoff() == MICROS_VM_USER_RESULT_OK);
    CHECK(!g_store.swap_active && g_store.swap_total_slots == 0U);

    /* 4. Staging ABORT resets partial chunks cleanly. */
    g_env.staged_chunk[0] = 77U;
    micros_vm_user_encode_swap_ctl_chunk(2U, 4U, 0U, 2U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    micros_vm_user_encode_swap_ctl(MICROS_VM_SWAP_CTL_ABORT, 0U, 0U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_OK);
    CHECK(!g_store.swap_staging_active);
    micros_vm_user_encode_swap_ctl(MICROS_VM_SWAP_CTL_ACTIVATE, 2U, 0U, &req);
    req.source = SWAP_TEST_VFS_EP;
    micros_vm_dynamic_handle_user_message(&g_store, &g_backend, &g_env, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &dec) && dec.result == MICROS_VM_USER_RESULT_MALFORMED);
    return true;
}

int main(void)
{
    if (!test_overcommit_and_byte_exact_swap()) {
        return 1;
    }
    if (!test_chunked_64mib_swap_and_heapsort_dedup()) {
        return 1;
    }
    if (!test_clock_hot_vs_cold_and_mlock_and_grant_pin()) {
        return 1;
    }
    if (!test_io_rollback_fork_swapoff_and_oom()) {
        return 1;
    }
    if (!test_review_regressions()) {
        return 1;
    }
    printf("vm_swap_test: PASS\n");
    return 0;
}
