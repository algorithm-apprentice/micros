#include "servers/vm/vm_dynamic.h"
#include "micros/perf.h"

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

enum {
    TEST_FRAME_POOL_CAPACITY = 64,
    TEST_VFS_ENDPOINT = (1U << MICROS_ENDPOINT_SLOT_BITS) | 5,
    TEST_APP_SLOT = 6,
    TEST_APP_ENDPOINT = (1U << MICROS_ENDPOINT_SLOT_BITS) | TEST_APP_SLOT,
    TEST_CHILD_SLOT = 7,
    TEST_CHILD_ENDPOINT = (2U << MICROS_ENDPOINT_SLOT_BITS) | TEST_CHILD_SLOT,
};

struct fake_vm_env {
    bool frame_used[TEST_FRAME_POOL_CAPACITY];
    uint32_t free_frames;
    bool app_active;
    bool child_active;
    uint32_t install_table_calls;
    uint32_t remove_table_calls;
    uint32_t map_page_calls;
    uint32_t restore_page_calls;
    uint32_t protect_page_calls;
    uint32_t hide_page_calls;
    uint32_t unmap_page_calls;
    uint32_t fork_install_table_calls;
    uint32_t fork_share_page_calls;
    uint32_t cow_split_calls;
    uint32_t cow_promote_calls;
    uint32_t copy_from_grant_calls;
    uint32_t load_page_calls;
    uint32_t overwrite_calls;
    uint32_t last_map_flags;
    uint32_t last_load_flags;
    bool fail_copy_grant;
    uint32_t resume_calls;
    uint32_t kill_calls;
    uint32_t last_kill_cause;
    uint64_t last_mapped_pa;
    uint64_t last_restored_pa;
    uint64_t last_fault_token;
    uint64_t fail_alloc_after;
    uint64_t alloc_count;
    uint32_t fail_protect_on_call;
    uint32_t fail_fork_install_on_call;
    uint32_t fail_fork_share_on_call;
    uint32_t install_log[32];
    uint32_t install_log_count;
    uint32_t remove_log[32];
    uint32_t remove_log_count;
    uint32_t fork_install_log[32];
    uint32_t fork_install_log_count;
};

static uint64_t frame_pa(size_t index)
{
    return UINT64_C(0x82000000) + (uint64_t)index * MICROS_VM_DYNAMIC_PAGE_SIZE;
}

static void fake_env_init(struct fake_vm_env *env, uint32_t frame_count)
{
    memset(env, 0, sizeof(*env));
    env->app_active = true;
    env->free_frames = frame_count;
    for (size_t i = frame_count; i < TEST_FRAME_POOL_CAPACITY; ++i) {
        env->frame_used[i] = true;
    }
    env->fail_alloc_after = UINT64_MAX;
}

static bool fake_alloc_frame(void *ctx, uint64_t *pa_out)
{
    struct fake_vm_env *env = ctx;
    if (env->alloc_count >= env->fail_alloc_after) {
        return false;
    }
    for (size_t i = 0; i < TEST_FRAME_POOL_CAPACITY; ++i) {
        if (!env->frame_used[i]) {
            env->frame_used[i] = true;
            --env->free_frames;
            ++env->alloc_count;
            *pa_out = frame_pa(i);
            return true;
        }
    }
    return false;
}

static void fake_free_frame(void *ctx, uint64_t pa)
{
    struct fake_vm_env *env = ctx;
    size_t idx = (size_t)((pa - UINT64_C(0x82000000)) / MICROS_VM_DYNAMIC_PAGE_SIZE);
    if (idx < TEST_FRAME_POOL_CAPACITY && env->frame_used[idx]) {
        env->frame_used[idx] = false;
        ++env->free_frames;
    }
}

static bool fake_has_free_frames(void *ctx, size_t count)
{
    struct fake_vm_env *env = ctx;
    return env->free_frames >= count;
}

static bool fake_resolve_app(void *ctx, micros_endpoint_t ep, uint16_t *slot)
{
    struct fake_vm_env *env = ctx;
    if (env->app_active && ep == TEST_APP_ENDPOINT) {
        *slot = TEST_APP_SLOT;
        return true;
    }
    if (env->child_active && ep == TEST_CHILD_ENDPOINT) {
        *slot = TEST_CHILD_SLOT;
        return true;
    }
    return false;
}

static enum micros_syscall_abi_result fake_install_table(
    void *ctx, micros_endpoint_t ep, uint32_t table_key, uint64_t pa
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)pa;
    if (env->install_log_count < 32U) {
        env->install_log[env->install_log_count++] = table_key;
    }
    ++env->install_table_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_remove_table(
    void *ctx, micros_endpoint_t ep, uint32_t table_key, uint64_t pa
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)pa;
    if (env->remove_log_count < 32U) {
        env->remove_log[env->remove_log_count++] = table_key;
    }
    ++env->remove_table_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_map_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t prot, uint32_t flags
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)va;
    (void)prot;
    ++env->map_page_calls;
    env->last_mapped_pa = pa;
    if (flags == MICROS_VM_DYNAMIC_MAP_RESTORE_HIDDEN) {
        ++env->restore_page_calls;
        env->last_restored_pa = pa;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_protect_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t prot
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)va;
    (void)pa;
    ++env->protect_page_calls;
    if (env->fail_protect_on_call != 0 && env->protect_page_calls == env->fail_protect_on_call) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (prot == MICROS_VM_PROT_NONE) {
        ++env->hide_page_calls;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_unmap_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t flags
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)va;
    (void)pa;
    (void)flags;
    ++env->unmap_page_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_fault_resume(
    void *ctx, micros_endpoint_t ep, uint64_t token
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    ++env->resume_calls;
    env->last_fault_token = token;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_fault_kill(
    void *ctx, micros_endpoint_t ep, uint64_t token, uint32_t cause
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    ++env->kill_calls;
    env->last_fault_token = token;
    env->last_kill_cause = cause;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_exit_unmap_page(
    void *ctx, uint64_t exit_token, uint64_t load_token, uint64_t mapping_generation,
    uint64_t va, uint64_t pa, uint32_t flags
)
{
    struct fake_vm_env *env = ctx;
    (void)exit_token;
    (void)load_token;
    (void)mapping_generation;
    (void)va;
    (void)pa;
    (void)flags;
    ++env->unmap_page_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_exit_remove_table(
    void *ctx, uint64_t exit_token, uint64_t load_token, uint64_t mapping_generation,
    uint32_t table_key, uint64_t pa
)
{
    struct fake_vm_env *env = ctx;
    (void)exit_token;
    (void)load_token;
    (void)mapping_generation;
    (void)pa;
    if (env->remove_log_count < 32U) {
        env->remove_log[env->remove_log_count++] = table_key;
    }
    ++env->remove_table_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_fork_install_table(
    void *ctx, uint64_t child_load_token, uint64_t child_mapping_generation,
    uint32_t table_key, uint64_t pa
)
{
    struct fake_vm_env *env = ctx;
    (void)child_load_token;
    (void)child_mapping_generation;
    (void)pa;
    if (env->fork_install_log_count < 32U) {
        env->fork_install_log[env->fork_install_log_count++] = table_key;
    }
    ++env->fork_install_table_calls;
    if (env->fail_fork_install_on_call != 0
        && env->fork_install_table_calls == env->fail_fork_install_on_call) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_fork_share_page(
    void *ctx, micros_endpoint_t parent_ep, uint64_t child_load_token,
    uint64_t child_mapping_generation, uint64_t va, uint64_t pa, uint32_t flags
)
{
    struct fake_vm_env *env = ctx;
    (void)parent_ep;
    (void)child_load_token;
    (void)child_mapping_generation;
    (void)va;
    (void)pa;
    (void)flags;
    ++env->fork_share_page_calls;
    if (env->fail_fork_share_on_call != 0
        && env->fork_share_page_calls == env->fail_fork_share_on_call) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_cow_split(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t old_pa,
    uint64_t new_pa, uint32_t new_prot, uint32_t flags
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)va;
    (void)new_prot;
    (void)flags;
    if (new_pa == old_pa) {
        ++env->cow_promote_calls;
    } else {
        ++env->cow_split_calls;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static bool fake_is_vfs_endpoint(void *ctx, micros_endpoint_t ep)
{
    (void)ctx;
    return ep == TEST_VFS_ENDPOINT;
}

static bool fake_copy_from_grant(void *ctx, micros_endpoint_t ep, uint32_t grant)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)grant;
    ++env->copy_from_grant_calls;
    return !env->fail_copy_grant;
}

static enum micros_syscall_abi_result fake_load_page(
    void *ctx, micros_endpoint_t ep, uint64_t va, uint64_t pa, uint32_t prot, uint32_t flags
)
{
    struct fake_vm_env *env = ctx;
    (void)ep;
    (void)va;
    (void)prot;
    ++env->load_page_calls;
    env->last_load_flags = flags;
    env->last_mapped_pa = pa;
    if (flags == MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED) {
        ++env->overwrite_calls;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result fake_release_shared_frame(void *ctx, uint64_t pa)
{
    (void)ctx;
    (void)pa;
    return MICROS_SYSCALL_ABI_OK;
}

static const struct micros_vm_dynamic_backend fake_backend = {
    .alloc_frame = fake_alloc_frame,
    .free_frame = fake_free_frame,
    .has_free_frames = fake_has_free_frames,
    .resolve_application = fake_resolve_app,
    .install_table = fake_install_table,
    .remove_table = fake_remove_table,
    .map_page = fake_map_page,
    .protect_page = fake_protect_page,
    .unmap_page = fake_unmap_page,
    .fault_resume = fake_fault_resume,
    .fault_kill = fake_fault_kill,
    .exit_unmap_page = fake_exit_unmap_page,
    .exit_remove_table = fake_exit_remove_table,
    .fork_install_table = fake_fork_install_table,
    .fork_share_page = fake_fork_share_page,
    .cow_split = fake_cow_split,
    .is_vfs_endpoint = fake_is_vfs_endpoint,
    .copy_from_grant = fake_copy_from_grant,
    .load_page = fake_load_page,
    .release_shared_frame = fake_release_shared_frame,
};

static struct micros_vm_region_store store;

static bool test_protocol_codec(void)
{
    struct micros_ipc_message msg = {0};
    struct micros_vm_user_request req = {0};
    struct micros_vm_user_reply rep = {0};

    micros_vm_user_encode_mmap(
        MICROS_VM_DYNAMIC_BASE, 8192, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &msg
    );
    EXPECT_TRUE(micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(req.type == MICROS_VM_MESSAGE_MMAP);
    EXPECT_TRUE(req.address == MICROS_VM_DYNAMIC_BASE && req.length == 8192);
    EXPECT_TRUE(req.prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE));

    /* Non-zero reserved field on MMAP and non-zero tail on MUNMAP rejected as malformed. */
    msg.payload[4] = 1;
    EXPECT_TRUE(micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_MALFORMED);
    msg.payload[4] = 0;

    /* Bad version rejected. */
    msg.payload[0] = 2;
    EXPECT_TRUE(micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_BAD_VERSION);

    /* MUNMAP/POPULATE_PAGE/MSYNC_CHECK/AUTHORIZE_SHARED codecs and tail checks. */
    micros_vm_user_encode_munmap(MICROS_VM_DYNAMIC_BASE, 4096, &msg);
    msg.payload[47] = 1;
    EXPECT_TRUE(micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_MALFORMED);
    micros_vm_user_encode_populate_page(MICROS_VM_DYNAMIC_BASE, 9, MICROS_VM_POPULATE_OVERWRITE, &msg);
    EXPECT_TRUE(
        micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_OK
        && req.type == MICROS_VM_MESSAGE_POPULATE_PAGE && req.address == MICROS_VM_DYNAMIC_BASE
        && req.reserved == 9 && req.flags == MICROS_VM_POPULATE_OVERWRITE
    );
    msg.payload[47] = 1;
    EXPECT_TRUE(micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_MALFORMED);
    micros_vm_user_encode_authorize_shared(TEST_APP_ENDPOINT, UINT64_C(0x55), MICROS_VM_PROT_READ, &msg);
    EXPECT_TRUE(
        micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_OK
        && req.type == MICROS_VM_MESSAGE_AUTHORIZE_SHARED && req.reserved == TEST_APP_ENDPOINT
        && req.backing_key == UINT64_C(0x55) && req.prot == MICROS_VM_PROT_READ
    );
    msg.payload[47] = 1;
    EXPECT_TRUE(micros_vm_user_decode_request(&msg, &req) == MICROS_VM_USER_RESULT_MALFORMED);

    micros_vm_user_encode_reply(
        MICROS_VM_MESSAGE_MMAP, MICROS_VM_USER_RESULT_OK, MICROS_VM_DYNAMIC_BASE, &msg
    );
    EXPECT_TRUE(micros_vm_user_decode_reply(&msg, &rep));
    EXPECT_TRUE(rep.command == MICROS_VM_MESSAGE_MMAP);
    EXPECT_TRUE(rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(rep.address == MICROS_VM_DYNAMIC_BASE);

    /* W^X and write-only checks. */
    EXPECT_TRUE(micros_vm_prot_is_valid(MICROS_VM_PROT_NONE));
    EXPECT_TRUE(micros_vm_prot_is_valid(MICROS_VM_PROT_READ));
    EXPECT_TRUE(micros_vm_prot_is_valid(MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE));
    EXPECT_TRUE(micros_vm_prot_is_valid(MICROS_VM_PROT_EXEC));
    EXPECT_TRUE(micros_vm_prot_is_valid(MICROS_VM_PROT_READ | MICROS_VM_PROT_EXEC));
    EXPECT_TRUE(!micros_vm_prot_is_valid(MICROS_VM_PROT_WRITE));
    EXPECT_TRUE(!micros_vm_prot_is_valid(MICROS_VM_PROT_WRITE | MICROS_VM_PROT_EXEC));
    EXPECT_TRUE(!micros_vm_prot_is_valid(MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE | MICROS_VM_PROT_EXEC));
    return true;
}

static bool test_demand_zero_mprotect_prot_none_and_exit(void)
{
    struct fake_vm_env env;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    struct micros_vm_page_fault_info fault = {0};
    uint64_t mapped_base = 0;
    uint64_t original_pa = 0;

    fake_env_init(&env, 16);
    micros_vm_region_store_init(&store);

    /* 1. Demand-zero MMAP of 4 pages allocates 0 physical frames up front. */
    micros_vm_user_encode_mmap(
        0, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep));
    EXPECT_TRUE(rep.result == MICROS_VM_USER_RESULT_OK);
    mapped_base = rep.address;
    EXPECT_TRUE(mapped_base == MICROS_VM_DYNAMIC_BASE);
    EXPECT_TRUE(env.free_frames == 16);

    /* Reject W^X and FIXED overlap. */
    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE | MICROS_VM_PROT_EXEC,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    micros_vm_user_encode_mmap(
        mapped_base, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_EXISTS);

    /* 2. Store page fault (cause=15) on page 1 allocates 1 L0 table + 1 data frame and resumes. */
    fault = (struct micros_vm_page_fault_info){
        .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
        .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
        .endpoint = TEST_APP_ENDPOINT,
        .cause = 15,
        .fault_token = 101,
        .fault_address = mapped_base + MICROS_VM_DYNAMIC_PAGE_SIZE + 64,
        .fault_pc = UINT64_C(0x40000100),
    };
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(env.install_table_calls == 1);
    EXPECT_TRUE(env.map_page_calls == 1);
    EXPECT_TRUE(env.resume_calls == 1 && env.last_fault_token == 101);
    EXPECT_TRUE(env.free_frames == 14);
    original_pa = env.last_mapped_pa;

    /* 3. Partial mprotect of middle 2 pages [1..3) to PROT_NONE hides page 1 and frees empty L0 table! */
    micros_vm_user_encode_mprotect(
        mapped_base + MICROS_VM_DYNAMIC_PAGE_SIZE, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_NONE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.hide_page_calls == 1);
    EXPECT_TRUE(env.remove_table_calls == 1);
    EXPECT_TRUE(env.free_frames == 15); /* L0 table freed, hidden data frame preserved! */
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].region_count == 3);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].hidden_page_count == 1);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].mapped_page_count == 0);

    /* Faulting on PROT_NONE page kills process cleanly. */
    fault.fault_token = 102;
    fault.cause = 13;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(env.kill_calls == 1 && env.last_fault_token == 102 && env.last_kill_cause == 13);

    /* 4. mprotect back to PROT_READ and fault restores the EXACT SAME original_pa without allocating a new data frame! */
    micros_vm_user_encode_mprotect(
        mapped_base + MICROS_VM_DYNAMIC_PAGE_SIZE, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.free_frames == 15); /* lazy restore! */

    /* Store fault on PROT_READ must kill! */
    fault.fault_token = 103;
    fault.cause = 15;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(env.kill_calls == 2 && env.last_kill_cause == 15);

    /* Load fault on PROT_READ restores exact original_pa! */
    fault.fault_token = 104;
    fault.cause = 13;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(env.restore_page_calls == 1 && env.last_restored_pa == original_pa);
    EXPECT_TRUE(env.resume_calls == 2 && env.last_fault_token == 104);
    EXPECT_TRUE(env.free_frames == 14); /* L0 table + preserved original_pa */

    /* 5. Unmapped address fault kills cleanly. */
    fault.fault_token = 105;
    fault.fault_address = UINT64_C(0x0000000000000010);
    fault.cause = 13;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(env.kill_calls == 3);

    /* 6. Partial munmap of [1..2) unmaps page 1 and frees L0 table, leaving pages 0, 2, 3 regions. */
    micros_vm_user_encode_munmap(mapped_base + MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.free_frames == 16);

    /* Coverage check rejects mprotect spanning the hole. */
    micros_vm_user_encode_mprotect(mapped_base, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_NOT_MAPPED);

    /* Fault in page 0 and page 3, hide page 3, then run exit teardown -> 100% frames returned! */
    fault.fault_token = 106;
    fault.fault_address = mapped_base;
    fault.cause = 15;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    fault.fault_token = 107;
    fault.fault_address = mapped_base + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE;
    fault.cause = 15;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    micros_vm_user_encode_mprotect(
        mapped_base + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_NONE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.free_frames == 13); /* 1 L0 table + 1 mapped + 1 hidden */

    EXPECT_TRUE(micros_vm_dynamic_release_process_exit(&store, &fake_backend, &env, TEST_APP_SLOT, 1, 2, 3));
    EXPECT_TRUE(env.free_frames == 16);
    EXPECT_TRUE(store.used_regions == 0 && store.used_pages == 0
        && store.used_blocks == 0 && store.used_tables == 0);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_populate_oom_rollback_and_fault_oom(void)
{
    struct fake_vm_env env;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    struct micros_vm_page_fault_info fault = {0};

    /* Only 3 frames available: POPULATE 4 pages needs 1 table + 4 data = 5 frames -> must roll back cleanly! */
    fake_env_init(&env, 3);
    micros_vm_region_store_init(&store);

    micros_vm_user_encode_mmap(
        0, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_POPULATE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_NO_SPACE);
    EXPECT_TRUE(env.free_frames == 3);
    EXPECT_TRUE(store.used_regions == 0 && store.used_pages == 0 && store.used_tables == 0);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));

    /* Demand-zero succeeds with 1 frame left, but faulting needs 1 table + 1 page = 2 -> OOM kills cleanly with 0 leaks! */
    fake_env_init(&env, 1);
    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    fault = (struct micros_vm_page_fault_info){
        .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
        .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
        .endpoint = TEST_APP_ENDPOINT,
        .cause = 15,
        .fault_token = 200,
        .fault_address = rep.address,
        .fault_pc = UINT64_C(0x40000100),
    };
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(env.kill_calls == 1 && env.last_fault_token == 200);
    EXPECT_TRUE(env.free_frames == 1);
    EXPECT_TRUE(store.used_pages == 0 && store.used_tables == 0);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_mprotect_failure_rollback(void)
{
    struct fake_vm_env env;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    uint64_t base;

    fake_env_init(&env, 16);
    micros_vm_region_store_init(&store);

    /* Populate 3 RW pages so all 3 are mapped resident leaves. */
    micros_vm_user_encode_mmap(
        0, 3 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_POPULATE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    base = rep.address;

    /* Case 1: Fail protect_page on the 1st call (RW -> R) -> regions and pages stay RW! */
    env.fail_protect_on_call = 1;
    micros_vm_user_encode_mprotect(base, 3 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_STATE);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].region_count == 1);
    uint16_t reg = micros_vm_region_find_containing(&store, TEST_APP_SLOT, base);
    EXPECT_TRUE(reg != MICROS_VM_NODE_NONE
        && store.regions[reg].prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE));
    for (uint32_t i = 0; i < 3; ++i) {
        uint16_t p = micros_vm_page_find(&store, TEST_APP_SLOT, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE);
        EXPECT_TRUE(p != MICROS_VM_NODE_NONE && store.pages[p].mapped == 1
            && store.pages[p].prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE));
    }

    /* Case 2: Fail protect_page on the 2nd call during partial RW -> PROT_NONE -> page 0 rolls back to mapped RW and regions remain untouched! */
    env.protect_page_calls = 0;
    env.fail_protect_on_call = 2;
    micros_vm_user_encode_mprotect(
        base + MICROS_VM_DYNAMIC_PAGE_SIZE, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_NONE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_STATE);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].region_count == 1);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].mapped_page_count == 3);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].hidden_page_count == 0);
    reg = micros_vm_region_find_containing(&store, TEST_APP_SLOT, base);
    EXPECT_TRUE(reg != MICROS_VM_NODE_NONE
        && store.regions[reg].prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE));
    for (uint32_t i = 0; i < 3; ++i) {
        uint16_t p = micros_vm_page_find(&store, TEST_APP_SLOT, base + (uint64_t)i * MICROS_VM_DYNAMIC_PAGE_SIZE);
        EXPECT_TRUE(p != MICROS_VM_NODE_NONE && store.pages[p].mapped == 1
            && store.pages[p].prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE));
    }
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_exec_dynamic_release(void)
{
    struct fake_vm_env env;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    uint64_t base;

    fake_env_init(&env, 16);
    micros_vm_region_store_init(&store);

    micros_vm_user_encode_mmap(
        0, 3 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_POPULATE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    base = rep.address;

    /* Hide the middle page so exec teardown exercises BOTH MAPPED and HIDDEN unmap + table remove! */
    micros_vm_user_encode_mprotect(
        base + MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_NONE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.free_frames == 12); /* 1 L0 table + 2 mapped + 1 hidden */

    EXPECT_TRUE(micros_vm_dynamic_release_process_exec(
        &store, &fake_backend, &env, TEST_APP_SLOT, TEST_APP_ENDPOINT
    ));
    EXPECT_TRUE(env.free_frames == 16);
    EXPECT_TRUE(store.used_regions == 0 && store.used_pages == 0
        && store.used_blocks == 0 && store.used_tables == 0);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].next_hint == MICROS_VM_DYNAMIC_BASE);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));
    return true;
}

static bool test_cow_fork_split_promote_and_teardown(void)
{
    struct fake_vm_env env;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    struct micros_vm_page_fault_info fault = {0};
    uint64_t base;

    fake_env_init(&env, 16);
    env.child_active = true;
    micros_vm_region_store_init(&store);

    /* Parent mmaps 3 pages RW POPULATE, then hides page 1 with PROT_NONE. */
    micros_vm_user_encode_mmap(
        0, 3 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_POPULATE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    base = rep.address;

    micros_vm_user_encode_mprotect(
        base + MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_NONE, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.free_frames == 12); /* 1 L0 table + 3 data pages */

    /* Fork dynamic COW clone: allocates 1 L0 table for child, shares all 3 blocks COW! */
    {
        enum micros_vm_control_result clone_result = MICROS_VM_CONTROL_RESULT_STATE;

        EXPECT_TRUE(
            micros_vm_dynamic_clone_fork(
                &store, &fake_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
                TEST_APP_ENDPOINT, UINT64_C(0x407), UINT64_C(0x11), &clone_result
            )
            && clone_result == MICROS_VM_CONTROL_RESULT_OK
        );
    }
    EXPECT_TRUE(
        env.free_frames == 11 /* +1 child L0 table, 0 new data frames! */
        && env.fork_install_table_calls == 1
        && env.fork_share_page_calls == 3
        && micros_vm_region_store_validate(&store)
    );
    uint16_t p0_parent = micros_vm_page_find(&store, TEST_APP_SLOT, base);
    uint16_t p0_child = micros_vm_page_find(&store, TEST_CHILD_SLOT, base);
    EXPECT_TRUE(
        p0_parent != MICROS_VM_NODE_NONE && p0_child != MICROS_VM_NODE_NONE
        && store.pages[p0_parent].phys_block == store.pages[p0_child].phys_block
        && store.pages[p0_parent].prot == MICROS_VM_PROT_READ
        && store.pages[p0_child].prot == MICROS_VM_PROT_READ
        && store.phys_blocks[store.pages[p0_parent].phys_block].ref_count == 2
    );

    /* Child stores to page 0 -> genuine COW split allocates 1 new frame! */
    fault = (struct micros_vm_page_fault_info){
        .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
        .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
        .endpoint = TEST_CHILD_ENDPOINT,
        .cause = 15, /* store page fault */
        .fault_token = 100,
        .fault_address = base + 16,
        .fault_pc = UINT64_C(0x40000100),
    };
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(
        env.cow_split_calls == 1 && env.cow_promote_calls == 0
        && env.free_frames == 10
        && store.pages[p0_parent].phys_block != store.pages[p0_child].phys_block
        && store.pages[p0_child].prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE)
        && store.phys_blocks[store.pages[p0_parent].phys_block].ref_count == 1
        && micros_vm_region_store_validate(&store)
    );

    /* Child un-hides page 1 -> RW, then stores directly to hidden COW page -> COW_FROM_HIDDEN split! */
    micros_vm_user_encode_mprotect(
        base + MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, &req
    );
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    fault.fault_token = 101;
    fault.fault_address = base + MICROS_VM_DYNAMIC_PAGE_SIZE + 8;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(
        env.cow_split_calls == 2 && env.free_frames == 9
        && micros_vm_region_store_validate(&store)
    );

    /* Parent is now sole owner of page 0 -> parent store promotes IN PLACE (0 new frames)! */
    fault.endpoint = TEST_APP_ENDPOINT;
    fault.fault_token = 102;
    fault.fault_address = base + 32;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(
        env.cow_promote_calls == 1 && env.free_frames == 9
        && store.pages[p0_parent].prot == (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE)
        && (store.phys_blocks[store.pages[p0_parent].phys_block].flags
            & MICROS_VM_PHYS_BLOCK_KERNEL_SHARED) == 0
        && micros_vm_region_store_validate(&store)
    );

    /* Child exits: frees child's 2 private COW frames + 1 child L0 table; shared page 2 stays live! */
    EXPECT_TRUE(micros_vm_dynamic_release_process_exit(
        &store, &fake_backend, &env, TEST_CHILD_SLOT, UINT64_C(0xe1), UINT64_C(0x407), UINT64_C(0x11)
    ));
    EXPECT_TRUE(env.free_frames == 12 && micros_vm_region_store_validate(&store));

    /* Parent exits: frees remaining 3 data pages + 1 parent L0 table -> exact 16/16 baseline! */
    EXPECT_TRUE(micros_vm_dynamic_release_process_exit(
        &store, &fake_backend, &env, TEST_APP_SLOT, UINT64_C(0xe2), UINT64_C(0x406), UINT64_C(0x10)
    ));
    EXPECT_TRUE(
        env.free_frames == 16
        && store.used_regions == 0 && store.used_pages == 0
        && store.used_blocks == 0 && store.used_tables == 0
        && micros_vm_region_store_validate(&store)
    );
    return true;
}

static bool test_cow_fork_failure_preflight_and_invariants(void)
{
    struct fake_vm_env env;
    struct micros_vm_dynamic_backend no_preflight_backend = fake_backend;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    enum micros_vm_control_result clone_result = MICROS_VM_CONTROL_RESULT_OK;
    uint64_t va0;
    uint64_t va1;
    uint16_t page0;
    uint16_t block0;
    uint32_t saved_free;

    no_preflight_backend.has_free_frames = NULL;
    micros_vm_region_store_init(&store);
    fake_env_init(&env, 16);
    env.child_active = true;

    /* Create two mapped pages in distinct 2 MiB L0 tables (2 L0 tables + 2 data pages = 4 frames). */
    va0 = MICROS_VM_DYNAMIC_BASE;
    va1 = MICROS_VM_DYNAMIC_BASE + UINT64_C(0x00200000);
    micros_vm_user_encode_mmap(
        va0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED | MICROS_VM_MAP_POPULATE,
        &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_mmap(
        va1, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED | MICROS_VM_MAP_POPULATE,
        &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.free_frames == 12 && store.processes[TEST_APP_SLOT].table_count == 2);

    /* 1. ref_count saturation (UINT32_MAX) is rejected cleanly in preflight with zero mutations. */
    page0 = micros_vm_page_find(&store, TEST_APP_SLOT, va0);
    EXPECT_TRUE(page0 != MICROS_VM_NODE_NONE);
    block0 = store.pages[page0].phys_block;
    store.phys_blocks[block0].ref_count = UINT32_MAX;
    EXPECT_TRUE(
        micros_vm_dynamic_clone_fork(
            &store, &fake_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0x507), UINT64_C(0x21), &clone_result
        )
        && clone_result == MICROS_VM_CONTROL_RESULT_NO_SPACE
        && env.free_frames == 12
        && env.fork_install_table_calls == 0
        && env.fork_share_page_calls == 0
        && store.processes[TEST_CHILD_SLOT].table_count == 0
        && store.processes[TEST_CHILD_SLOT].region_count == 0
    );
    store.phys_blocks[block0].ref_count = 1;
    EXPECT_TRUE(micros_vm_region_store_validate(&store));

    /* 2. Mid-table pre-allocation OOM (has_free_frames == NULL, fails on 2nd alloc_frame)
     * releases the 1st frame cleanly with zero kernel/store mutations. */
    env.fail_alloc_after = env.alloc_count + 1;
    EXPECT_TRUE(
        micros_vm_dynamic_clone_fork(
            &store, &no_preflight_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0x507), UINT64_C(0x21), &clone_result
        )
        && clone_result == MICROS_VM_CONTROL_RESULT_NO_SPACE
        && env.free_frames == 12
        && env.fork_install_table_calls == 0
        && env.fork_share_page_calls == 0
        && store.processes[TEST_CHILD_SLOT].table_count == 0
        && store.processes[TEST_CHILD_SLOT].region_count == 0
        && micros_vm_region_store_validate(&store)
    );
    env.fail_alloc_after = UINT64_MAX;

    /* 3. First kernel fork_install_table failure (k == 0) releases all pre-allocated frames
     * cleanly and returns recoverable STATE with zero mutations. */
    env.fail_fork_install_on_call = 1;
    EXPECT_TRUE(
        micros_vm_dynamic_clone_fork(
            &store, &fake_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0x507), UINT64_C(0x21), &clone_result
        )
        && clone_result == MICROS_VM_CONTROL_RESULT_STATE
        && env.free_frames == 12
        && env.fork_install_table_calls == 1
        && env.fork_share_page_calls == 0
        && store.processes[TEST_CHILD_SLOT].table_count == 0
        && store.processes[TEST_CHILD_SLOT].region_count == 0
        && micros_vm_region_store_validate(&store)
    );

    /* 4. Post-mutation kernel failure (fork_install_table fails on 2nd table after 1st succeeded)
     * returns false (invariant error) and releases the unused 2nd pre-allocated staging frame! */
    env.fork_install_table_calls = 0;
    env.fail_fork_install_on_call = 2;
    saved_free = env.free_frames;
    EXPECT_TRUE(
        !micros_vm_dynamic_clone_fork(
            &store, &fake_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0x507), UINT64_C(0x21), &clone_result
        )
        && env.fork_install_table_calls == 2
        /* 1 frame committed to table 0, 2nd staging frame freed! */
        && env.free_frames == saved_free - 1
    );
    return true;
}

static bool test_shared_objects_auth_populate_msync_and_splits(void)
{
    struct fake_vm_env env;
    struct micros_ipc_message req;
    struct micros_ipc_message reply;
    struct micros_vm_user_reply rep;
    struct micros_vm_page_fault_info fault = {
        .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
        .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
    };
    enum micros_vm_control_result clone_result = MICROS_VM_CONTROL_RESULT_STATE;
    uint64_t anon_base;
    uint64_t file_base_a;
    uint64_t file_base_b;
    uint64_t pa0;
    uint64_t pa1;

    micros_vm_region_store_init(&store);
    fake_env_init(&env, 32);
    env.child_active = true;

    /* 1. Anonymous MAP_SHARED (3 pages), fault page 0, fork(), verify parent & child BOTH
     * stay writable (NOT stripped to COW RO!), child faults page 1 -> parent faults page 1
     * -> BOTH map the EXACT SAME physical frame! */
    micros_vm_user_encode_mmap(
        0, 3U * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_SHARED | MICROS_VM_MAP_ANONYMOUS,
        &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    anon_base = rep.address;
    EXPECT_TRUE(store.used_objects == 1 && micros_vm_region_store_validate(&store));

    fault.endpoint = TEST_APP_ENDPOINT;
    fault.cause = 15;
    fault.fault_token = 1;
    fault.fault_address = anon_base;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    pa0 = env.last_mapped_pa;
    EXPECT_TRUE(store.used_object_pages == 1 && micros_vm_region_store_validate(&store));

    EXPECT_TRUE(
        micros_vm_dynamic_clone_fork(
            &store, &fake_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0x901), UINT64_C(0x31), &clone_result
        )
        && clone_result == MICROS_VM_CONTROL_RESULT_OK
        && micros_vm_region_store_validate(&store)
    );
    {
        uint16_t p_node = micros_vm_page_find(&store, TEST_APP_SLOT, anon_base);
        uint16_t c_node = micros_vm_page_find(&store, TEST_CHILD_SLOT, anon_base);
        EXPECT_TRUE(
            p_node != MICROS_VM_NODE_NONE && c_node != MICROS_VM_NODE_NONE
            && (store.pages[p_node].prot & MICROS_VM_PROT_WRITE) != 0
            && (store.pages[c_node].prot & MICROS_VM_PROT_WRITE) != 0
            && store.pages[p_node].phys_block == store.pages[c_node].phys_block
            && store.phys_blocks[store.pages[p_node].phys_block].ref_count == 3
        );
    }

    /* Post-fork demand fault on page 1 in child, then in parent -> SAME physical frame! */
    fault.endpoint = TEST_CHILD_ENDPOINT;
    fault.fault_token = 2;
    fault.fault_address = anon_base + MICROS_VM_DYNAMIC_PAGE_SIZE;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    pa1 = env.last_mapped_pa;

    fault.endpoint = TEST_APP_ENDPOINT;
    fault.fault_token = 3;
    fault.fault_address = anon_base + MICROS_VM_DYNAMIC_PAGE_SIZE;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    EXPECT_TRUE(env.last_mapped_pa == pa1 && pa1 != pa0);
    {
        uint16_t p1 = micros_vm_page_find(&store, TEST_APP_SLOT, anon_base + MICROS_VM_DYNAMIC_PAGE_SIZE);
        uint16_t c1 = micros_vm_page_find(&store, TEST_CHILD_SLOT, anon_base + MICROS_VM_DYNAMIC_PAGE_SIZE);
        EXPECT_TRUE(
            p1 != MICROS_VM_NODE_NONE && c1 != MICROS_VM_NODE_NONE
            && store.pages[p1].phys_block == store.pages[c1].phys_block
            && store.phys_blocks[store.pages[p1].phys_block].ref_count == 3
            && micros_vm_region_store_validate(&store)
        );
    }

    /* Middle hole munmap + mprotect split on child's anonymous MAP_SHARED region! */
    micros_vm_user_encode_munmap(anon_base + MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(store.processes[TEST_CHILD_SLOT].region_count == 2 && micros_vm_region_store_validate(&store));

    /* MSYNC_CHECK: mapped range succeeds, hole fails with NOT_MAPPED! */
    micros_vm_user_encode_msync_check(anon_base, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_msync_check(anon_base, 3U * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_NOT_MAPPED);

    /* 2. Authority enforcement for file-backed MAP_SHARED:
     *    - Non-VFS AUTHORIZE_SHARED rejected with CALLER
     *    - Forged backing_key without AUTHORIZE_SHARED rejected with ACCESS
     *    - O_RDONLY authorization rejects PROT_WRITE on MMAP and on MPROTECT! */
    micros_vm_user_encode_authorize_shared(TEST_APP_ENDPOINT, UINT64_C(0x100000042), MICROS_VM_PROT_READ, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_CALLER);

    micros_vm_user_encode_mmap_backing(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, MICROS_VM_MAP_SHARED,
        UINT64_C(0x100000042), 0, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    /* Authorize child READ-ONLY on backing_key 0x100000042: rejects RW mmap! */
    micros_vm_user_encode_authorize_shared(TEST_CHILD_ENDPOINT, UINT64_C(0x100000042), MICROS_VM_PROT_READ, &req);
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_mmap_backing(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_SHARED, UINT64_C(0x100000042), 0, &req
    );
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    /* One-shot auth was consumed — replay with PROT_READ must also be rejected! */
    micros_vm_user_encode_mmap_backing(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ,
        MICROS_VM_MAP_SHARED, UINT64_C(0x100000042), 0, &req
    );
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    /* Authorize APP (R|W) and CHILD (R) for 0x100000042 -> POPULATE_PAGE loads once,
     * CHILD attaches WITHOUT clobbering, CHILD mprotect(R|W) rejected with ACCESS,
     * OVERWRITE updates shared frame! */
    micros_vm_user_encode_authorize_shared(
        TEST_APP_ENDPOINT, UINT64_C(0x100000042), MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, &req
    );
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_mmap_backing(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_SHARED, UINT64_C(0x100000042), 2, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    file_base_a = rep.address;

    /* Direct application POPULATE_PAGE on MAP_SHARED (initial or OVERWRITE) MUST be rejected
     * with ACCESS (only VFS with matching backing_key + file_page_index is authorized)! */
    micros_vm_user_encode_populate_page(file_base_a, 7, 0, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS
        && env.copy_from_grant_calls == 0
    );

    /* VFS with wrong backing_key or wrong file_page_index is also rejected with ACCESS! */
    micros_vm_user_encode_populate_page_for(
        TEST_APP_ENDPOINT, file_base_a, 7, 0, UINT64_C(0x100000099), 2, &req
    );
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    micros_vm_user_encode_populate_page_for(
        TEST_APP_ENDPOINT, file_base_a, 7, 0, UINT64_C(0x100000042), 5, &req
    );
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    /* Authentic VFS POPULATE_PAGE loads page 2 into shared object! */
    micros_vm_user_encode_populate_page_for(
        TEST_APP_ENDPOINT, file_base_a, 7, 0, UINT64_C(0x100000042), 2, &req
    );
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK
        && env.copy_from_grant_calls == 1 && env.load_page_calls == 1
        && env.last_load_flags == MICROS_VM_DYNAMIC_MAP_LOAD_SHARED
    );

    micros_vm_user_encode_authorize_shared(TEST_CHILD_ENDPOINT, UINT64_C(0x100000042), MICROS_VM_PROT_READ, &req);
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_mmap_backing(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ,
        MICROS_VM_MAP_SHARED, UINT64_C(0x100000042), 2, &req
    );
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    file_base_b = rep.address;

    /* O_RDONLY CHILD direct POPULATE_OVERWRITE MUST be rejected with ACCESS! */
    micros_vm_user_encode_populate_page(file_base_b, 8, MICROS_VM_POPULATE_OVERWRITE, &req);
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    /* Bad grant on VFS OVERWRITE attach rolls back cleanly without attaching page! */
    env.fail_copy_grant = true;
    micros_vm_user_encode_populate_page_for(
        TEST_CHILD_ENDPOINT, file_base_b, 8, MICROS_VM_POPULATE_OVERWRITE, UINT64_C(0x100000042), 2, &req
    );
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    env.fail_copy_grant = false;
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS
        && micros_vm_page_find(&store, TEST_CHILD_SLOT, file_base_b) == MICROS_VM_NODE_NONE
        && micros_vm_region_store_validate(&store)
    );
    env.copy_from_grant_calls = 1;

    /* VFS POPULATE_PAGE for CHILD attaches without reading grant (preserving APP's live memory)! */
    micros_vm_user_encode_populate_page_for(
        TEST_CHILD_ENDPOINT, file_base_b, 8, 0, UINT64_C(0x100000042), 2, &req
    );
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK
        && env.copy_from_grant_calls == 1
        && micros_vm_region_store_validate(&store)
    );
    {
        uint16_t pa_node = micros_vm_page_find(&store, TEST_APP_SLOT, file_base_a);
        uint16_t pb_node = micros_vm_page_find(&store, TEST_CHILD_SLOT, file_base_b);
        EXPECT_TRUE(
            pa_node != MICROS_VM_NODE_NONE && pb_node != MICROS_VM_NODE_NONE
            && store.pages[pa_node].phys_block == store.pages[pb_node].phys_block
            && store.phys_blocks[store.pages[pa_node].phys_block].ref_count == 3
        );
    }

    /* Child cannot mprotect its O_RDONLY MAP_SHARED mapping to PROT_WRITE! */
    micros_vm_user_encode_mprotect(file_base_b, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, &req);
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_ACCESS);

    /* VFS POPULATE_OVERWRITE updates the shared frame cleanly (MS_INVALIDATE)! */
    micros_vm_user_encode_populate_page_for(
        TEST_APP_ENDPOINT, file_base_a, 9, MICROS_VM_POPULATE_OVERWRITE, UINT64_C(0x100000042), 2, &req
    );
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK
        && env.overwrite_calls == 1
    );

    /* MAP_FIXED_REPLACE cleanly replaces an overlapping mapping! */
    micros_vm_user_encode_mmap(
        file_base_a, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED | MICROS_VM_MAP_FIXED_REPLACE,
        &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK
        && rep.address == file_base_a && micros_vm_region_store_validate(&store)
    );

    /* Child faults page 2, then EXITS before parent ever faults page 2 ->
     * object-owned reference keeps page 2 alive so parent faults the EXACT same frame! */
    uint64_t pa2;
    fault.endpoint = TEST_CHILD_ENDPOINT;
    fault.fault_token = 4;
    fault.fault_address = anon_base + 2U * MICROS_VM_DYNAMIC_PAGE_SIZE;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
    pa2 = env.last_mapped_pa;

    EXPECT_TRUE(
        micros_vm_dynamic_release_process_exit(
            &store, &fake_backend, &env, TEST_CHILD_SLOT, UINT64_C(1), UINT64_C(2), UINT64_C(3)
        )
        && micros_vm_region_store_validate(&store)
    );
    fault.endpoint = TEST_APP_ENDPOINT;
    fault.fault_token = 5;
    fault.fault_address = anon_base + 2U * MICROS_VM_DYNAMIC_PAGE_SIZE;
    EXPECT_TRUE(
        micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault)
        && env.last_mapped_pa == pa2
        && micros_vm_region_store_validate(&store)
    );

    /* Full teardown of APP returns every single frame, object, and page to 0! */
    EXPECT_TRUE(
        micros_vm_dynamic_release_process_exit(
            &store, &fake_backend, &env, TEST_APP_SLOT, UINT64_C(4), UINT64_C(5), UINT64_C(6)
        )
        && store.used_regions == 0
        && store.used_pages == 0
        && store.used_blocks == 0
        && store.used_tables == 0
        && store.used_objects == 0
        && store.used_object_pages == 0
        && env.free_frames == 32
        && micros_vm_region_store_validate(&store)
    );
    return true;
}

static bool fake_static_range_is_mapped(
    void *context,
    uint16_t process_slot,
    uint64_t start_va,
    uint64_t end_va
)
{
    (void)context;
    return process_slot == TEST_APP_SLOT
        && ((start_va >= UINT64_C(0x40000000) && end_va <= UINT64_C(0x40004000))
            || (start_va >= UINT64_C(0x7ffff000) && end_va <= UINT64_C(0x80000000)));
}

static bool test_mlock_and_mlockall(void)
{
    struct fake_vm_env env;
    struct micros_vm_dynamic_backend mlock_backend = fake_backend;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    enum micros_vm_control_result clone_result = MICROS_VM_CONTROL_RESULT_OK;
    uint64_t base1;
    uint64_t base2;

    mlock_backend.static_range_is_mapped = fake_static_range_is_mapped;
    fake_env_init(&env, 32);
    env.child_active = true;
    micros_vm_region_store_init(&store);

    /* 1. Unmapped dynamic and static ranges fail with NOT_MAPPED. */
    micros_vm_user_encode_mlock(MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_NOT_MAPPED);

    micros_vm_user_encode_mlock(UINT64_C(0x00001000), MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_NOT_MAPPED);

    /* 2. Mapped static image (0x40000000) and static stack (0x7ffff000) ranges succeed for MLOCK/MUNLOCK. */
    micros_vm_user_encode_mlock(UINT64_C(0x40000000), 2 * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_munlock(UINT64_C(0x40000000), 2 * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_mlock(UINT64_C(0x7ffff000), MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_munlock(UINT64_C(0x7ffff000), MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    /* 3. Lazy anonymous mmap (0 resident pages), then MLOCK eagerly materializes all 3 pages! */
    micros_vm_user_encode_mmap(
        0, 3 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    base1 = rep.address;
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].mapped_page_count == 0);

    micros_vm_user_encode_mlock(base1, 3 * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].mapped_page_count == 3
        && micros_vm_region_store_validate(&store)
    );

    /* 4. MLOCKALL(MCL_CURRENT | MCL_FUTURE) materializes existing lazy region AND auto-populates future mmap! */
    micros_vm_user_encode_mmap(
        0, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].mapped_page_count == 3);

    micros_vm_user_encode_mlockall(MICROS_VM_MCL_CURRENT | MICROS_VM_MCL_FUTURE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].mapped_page_count == 5
        && store.processes[TEST_APP_SLOT].mcl_flags == (MICROS_VM_MCL_CURRENT | MICROS_VM_MCL_FUTURE)
    );

    micros_vm_user_encode_mmap(
        0, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].mapped_page_count == 7
    );
    base2 = rep.address;

    /* 4b. Under MCL_FUTURE, non-anonymous file-backed MAP_PRIVATE & MAP_SHARED mmaps MUST NOT
     * pre-populate zero frames in handle_mmap() before file POPULATE_PAGE runs! */
    {
        uint64_t fpriv_base;
        uint64_t fsh_base;

        micros_vm_user_encode_mmap(
            0, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE, &req
        );
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && store.processes[TEST_APP_SLOT].mapped_page_count == 7
        );
        fpriv_base = rep.address;
        EXPECT_TRUE(micros_vm_page_find(&store, TEST_APP_SLOT, fpriv_base) == MICROS_VM_NODE_NONE);

        micros_vm_user_encode_populate_page(fpriv_base, 11, 0, &req);
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && env.load_page_calls == 1
            && store.processes[TEST_APP_SLOT].mapped_page_count == 8
        );
        /* Subsequent MLOCK on the full 2-page file mapping leaves page 0 intact and materializes tail page 1! */
        micros_vm_user_encode_mlock(fpriv_base, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && store.processes[TEST_APP_SLOT].mapped_page_count == 9
        );
        micros_vm_user_encode_munmap(fpriv_base, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && store.processes[TEST_APP_SLOT].mapped_page_count == 7
        );

        micros_vm_user_encode_authorize_shared(
            TEST_APP_ENDPOINT, UINT64_C(0x100000077), MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, &req
        );
        req.source = TEST_VFS_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

        micros_vm_user_encode_mmap_backing(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_SHARED, UINT64_C(0x100000077), 0, &req
        );
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && store.processes[TEST_APP_SLOT].mapped_page_count == 7
            && store.used_object_pages == 0
        );
        fsh_base = rep.address;
        micros_vm_user_encode_populate_page_for(
            TEST_APP_ENDPOINT, fsh_base, 12, 0, UINT64_C(0x100000077), 0, &req
        );
        req.source = TEST_VFS_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && env.load_page_calls == 2
            && store.used_object_pages == 1
        );
        micros_vm_user_encode_munmap(fsh_base, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && store.processes[TEST_APP_SLOT].mapped_page_count == 7
            && store.used_object_pages == 0
        );
    }

    /* 5. Fork does NOT inherit mcl_flags, and child MLOCK on COW page eagerly splits COW! */
    EXPECT_TRUE(
        micros_vm_dynamic_clone_fork(
            &store, &mlock_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0xa01), UINT64_C(0x41), &clone_result
        )
        && clone_result == MICROS_VM_CONTROL_RESULT_OK
        && store.processes[TEST_CHILD_SLOT].mcl_flags == 0
    );
    {
        uint16_t p_child = micros_vm_page_find(&store, TEST_CHILD_SLOT, base2);

        EXPECT_TRUE(
            p_child != MICROS_VM_NODE_NONE
            && (store.pages[p_child].prot & MICROS_VM_PROT_WRITE) == 0
        );
        micros_vm_user_encode_mlock(base2, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
        req.source = TEST_CHILD_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
        EXPECT_TRUE(
            micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK
            && (store.pages[p_child].prot & MICROS_VM_PROT_WRITE) != 0
            && micros_vm_region_store_validate(&store)
        );
    }

    /* 6. MUNLOCKALL clears mcl_flags so future mmaps are lazy again; invalid MLOCKALL(0) -> MALFORMED. */
    micros_vm_user_encode_mlockall(0, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_MALFORMED);

    micros_vm_user_encode_munlockall(&req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].mcl_flags == 0
    );
    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &mlock_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].mapped_page_count == 7
        && micros_vm_region_store_validate(&store)
    );
    return true;
}

static uint32_t fake_static_page_count(void *context, uint16_t process_slot)
{
    (void)context;
    return process_slot == TEST_APP_SLOT ? 4U : 2U;
}

static bool test_rlimit_as_and_data(void)
{
    struct fake_vm_env env;
    struct micros_vm_dynamic_backend rlim_backend = fake_backend;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    enum micros_vm_control_result clone_result = MICROS_VM_CONTROL_RESULT_OK;
    uint64_t base1;

    rlim_backend.static_page_count = fake_static_page_count;
    fake_env_init(&env, 32);
    env.child_active = true;
    micros_vm_region_store_init(&store);

    /* 1. RLIMIT_AS = 8 pages (4 static + 4 dynamic allowed). */
    EXPECT_TRUE(micros_vm_dynamic_set_rlimit(
        &store, TEST_APP_SLOT, 8U * MICROS_VM_DYNAMIC_PAGE_SIZE, UINT64_MAX
    ));
    micros_vm_user_encode_mmap(
        0, 4U * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].virtual_page_count == 4U
        && store.processes[TEST_APP_SLOT].private_anon_page_count == 4U
        && micros_vm_region_store_validate(&store)
    );
    base1 = rep.address;

    /* One more page exceeds RLIMIT_AS -> NO_SPACE (ENOMEM). */
    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_NO_SPACE
        && store.processes[TEST_APP_SLOT].virtual_page_count == 4U
    );

    /* MAP_FIXED_REPLACE with net 0 page delta succeeds; net +1 delta fails WITHOUT unmapping base1! */
    micros_vm_user_encode_mmap(
        base1, 4U * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS
            | MICROS_VM_MAP_FIXED | MICROS_VM_MAP_FIXED_REPLACE,
        &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && rep.address == base1
        && store.processes[TEST_APP_SLOT].virtual_page_count == 4U
        && micros_vm_region_store_validate(&store)
    );
    micros_vm_user_encode_mmap(
        base1, 5U * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS
            | MICROS_VM_MAP_FIXED | MICROS_VM_MAP_FIXED_REPLACE,
        &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_NO_SPACE
        && micros_vm_region_range_is_covered(&store, TEST_APP_SLOT, base1, base1 + 4U * MICROS_VM_DYNAMIC_PAGE_SIZE)
        && store.processes[TEST_APP_SLOT].virtual_page_count == 4U
        && micros_vm_region_store_validate(&store)
    );

    /* Unmap 2 pages (hole punch + tail trim) updates virtual_page_count accurately. */
    micros_vm_user_encode_munmap(base1 + MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].virtual_page_count == 3U
        && store.processes[TEST_APP_SLOT].private_anon_page_count == 3U
        && micros_vm_region_store_validate(&store)
    );
    micros_vm_user_encode_munmap(base1 + 3U * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].virtual_page_count == 2U
        && store.processes[TEST_APP_SLOT].private_anon_page_count == 2U
        && micros_vm_region_store_validate(&store)
    );

    /* 2. RLIMIT_DATA = 2 pages caps private anon allocations while allowing MAP_SHARED|MAP_ANONYMOUS. */
    EXPECT_TRUE(micros_vm_dynamic_set_rlimit(
        &store, TEST_APP_SLOT, UINT64_MAX, 2U * MICROS_VM_DYNAMIC_PAGE_SIZE
    ));
    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_NO_SPACE
    );
    micros_vm_user_encode_mmap(
        0, 2U * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_SHARED | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &rlim_backend, &env, &req, &reply);
    EXPECT_TRUE(
        micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK
        && store.processes[TEST_APP_SLOT].virtual_page_count == 4U
        && store.processes[TEST_APP_SLOT].private_anon_page_count == 2U
        && micros_vm_region_store_validate(&store)
    );

    /* 3. fork inherits rlim_as_bytes & rlim_data_bytes; exec preserves them; exit resets to UINT64_MAX. */
    EXPECT_TRUE(micros_vm_dynamic_set_rlimit(
        &store, TEST_APP_SLOT, 16U * MICROS_VM_DYNAMIC_PAGE_SIZE, 2U * MICROS_VM_DYNAMIC_PAGE_SIZE
    ));
    EXPECT_TRUE(
        micros_vm_dynamic_clone_fork(
            &store, &rlim_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0xb01), UINT64_C(0x51), &clone_result
        )
        && clone_result == MICROS_VM_CONTROL_RESULT_OK
        && store.processes[TEST_CHILD_SLOT].rlim_as_bytes == 16U * MICROS_VM_DYNAMIC_PAGE_SIZE
        && store.processes[TEST_CHILD_SLOT].rlim_data_bytes == 2U * MICROS_VM_DYNAMIC_PAGE_SIZE
        && store.processes[TEST_CHILD_SLOT].virtual_page_count == 4U
        && store.processes[TEST_CHILD_SLOT].private_anon_page_count == 2U
        && micros_vm_region_store_validate(&store)
    );
    EXPECT_TRUE(
        micros_vm_dynamic_release_process_exec(
            &store, &rlim_backend, &env, TEST_CHILD_SLOT, TEST_CHILD_ENDPOINT
        )
        && store.processes[TEST_CHILD_SLOT].virtual_page_count == 0U
        && store.processes[TEST_CHILD_SLOT].private_anon_page_count == 0U
        && store.processes[TEST_CHILD_SLOT].rlim_as_bytes == 16U * MICROS_VM_DYNAMIC_PAGE_SIZE
        && store.processes[TEST_CHILD_SLOT].rlim_data_bytes == 2U * MICROS_VM_DYNAMIC_PAGE_SIZE
        && micros_vm_region_store_validate(&store)
    );
    EXPECT_TRUE(
        micros_vm_dynamic_release_process_exit(
            &store, &rlim_backend, &env, TEST_CHILD_SLOT, UINT64_C(1), UINT64_C(2), UINT64_C(3)
        )
        && store.processes[TEST_CHILD_SLOT].rlim_as_bytes == UINT64_MAX
        && store.processes[TEST_CHILD_SLOT].rlim_data_bytes == UINT64_MAX
        && micros_vm_dynamic_release_process_exit(
            &store, &rlim_backend, &env, TEST_APP_SLOT, UINT64_C(4), UINT64_C(5), UINT64_C(6)
        )
        && store.processes[TEST_APP_SLOT].rlim_as_bytes == UINT64_MAX
        && store.processes[TEST_APP_SLOT].rlim_data_bytes == UINT64_MAX
        && micros_vm_region_store_validate(&store)
    );
    return true;
}

static struct micros_vm_stats_snapshot g_last_vm_stats;

static bool fake_copy_to_grant(
    void *context,
    micros_endpoint_t endpoint,
    uint32_t grant,
    const void *src,
    size_t length
)
{
    (void)context;
    (void)endpoint;
    if (grant == 0U || grant == MICROS_GRANT_NONE || length != sizeof(g_last_vm_stats)) {
        return false;
    }
    memcpy(&g_last_vm_stats, src, length);
    return true;
}

static void fake_query_frame_stats(
    void *context,
    uint64_t *total_frames_out,
    uint64_t *free_frames_out,
    uint64_t *wired_frames_out,
    uint64_t *dynamic_wired_out,
    uint64_t *dynamic_table_out
)
{
    struct fake_vm_env *env = (struct fake_vm_env *)context;

    *total_frames_out = 64U;
    *free_frames_out = env->free_frames;
    *wired_frames_out = 20U;
    *dynamic_wired_out = 10U;
    *dynamic_table_out = 2U;
}

static bool test_vm_query_stats(void)
{
    struct fake_vm_env env;
    struct micros_vm_dynamic_backend stats_backend = fake_backend;
    struct micros_ipc_message req = {0};
    struct micros_ipc_message reply = {0};
    struct micros_vm_user_reply rep = {0};
    struct micros_vm_page_fault_info fault = {0};
    enum micros_vm_control_result clone_result = MICROS_VM_CONTROL_RESULT_OK;
    uint64_t base;

    stats_backend.copy_to_grant = fake_copy_to_grant;
    stats_backend.query_frame_stats = fake_query_frame_stats;
    fake_env_init(&env, 32);
    env.child_active = true;
    micros_vm_region_store_init(&store);

    /* Non-VFS caller rejected with CALLER */
    memset(&req, 0, sizeof(req));
    req.source = TEST_APP_ENDPOINT;
    req.type = MICROS_VM_MESSAGE_QUERY_STATS;
    req.payload[0] = (uint8_t)MICROS_VM_DYNAMIC_PROTOCOL_VERSION;
    req.payload[4] = 5U;
    req.payload[8] = (uint8_t)MICROS_VM_STATS_SNAPSHOT_SIZE;
    micros_vm_dynamic_handle_user_message(&store, &stats_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_CALLER);

    /* Perform mmap -> demand-zero fault -> fork -> COW split -> mprotect -> bad fault kill -> munmap */
    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &stats_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    base = rep.address;

    fault.version = MICROS_VM_PAGE_FAULT_INFO_VERSION;
    fault.size = MICROS_VM_PAGE_FAULT_INFO_SIZE;
    fault.endpoint = TEST_APP_ENDPOINT;
    fault.cause = 15U; /* store fault -> demand zero */
    fault.fault_token = 1U;
    fault.fault_address = base;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &stats_backend, &env, &fault));

    EXPECT_TRUE(
        micros_vm_dynamic_clone_fork(
            &store, &stats_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT,
            TEST_APP_ENDPOINT, UINT64_C(0x100), UINT64_C(0x200), &clone_result
        )
        && clone_result == MICROS_VM_CONTROL_RESULT_OK
    );
    fault.endpoint = TEST_CHILD_ENDPOINT;
    fault.fault_token = 2U;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &stats_backend, &env, &fault));

    /* Parent now sole owner -> write fault promotes without allocating! */
    fault.endpoint = TEST_APP_ENDPOINT;
    fault.fault_token = 3U;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &stats_backend, &env, &fault));

    /* Unmapped fault increments fault_kills */
    fault.fault_token = 4U;
    fault.fault_address = base + 8U * MICROS_VM_DYNAMIC_PAGE_SIZE;
    EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &stats_backend, &env, &fault));

    /* mprotect + munmap on child */
    micros_vm_user_encode_mprotect(base, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, &req);
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &stats_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_munmap(base, MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_CHILD_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &stats_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    /* VFS queries stats */
    memset(&g_last_vm_stats, 0, sizeof(g_last_vm_stats));
    memset(&req, 0, sizeof(req));
    req.source = TEST_VFS_ENDPOINT;
    req.type = MICROS_VM_MESSAGE_QUERY_STATS;
    req.payload[0] = (uint8_t)MICROS_VM_DYNAMIC_PROTOCOL_VERSION;
    req.payload[4] = 9U;
    req.payload[8] = (uint8_t)MICROS_VM_STATS_SNAPSHOT_SIZE;
    micros_vm_dynamic_handle_user_message(&store, &stats_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(
        g_last_vm_stats.version == MICROS_VM_STATS_VERSION
        && g_last_vm_stats.size == MICROS_VM_STATS_SNAPSHOT_SIZE
        && g_last_vm_stats.total_frames == 64U
        && g_last_vm_stats.mmap_calls == 1U
        && g_last_vm_stats.munmap_calls == 1U
        && g_last_vm_stats.mprotect_calls == 1U
        && g_last_vm_stats.page_faults == 4U
        && g_last_vm_stats.demand_zero_pages == 1U
        && g_last_vm_stats.cow_splits == 1U
        && g_last_vm_stats.cow_promotions == 1U
        && g_last_vm_stats.fault_kills == 1U
        && g_last_vm_stats.active_regions == 1U
    );
    return true;
}

static struct micros_vm_maps_snapshot g_last_vm_maps;
static uint64_t g_test_entropy_ticks = UINT64_C(0x123456789abcdef0);

static uint64_t test_read_entropy_ticks(void *context)
{
    (void)context;
    g_test_entropy_ticks += UINT64_C(0x1013);
    return g_test_entropy_ticks;
}

static bool test_copy_to_grant_any(
    void *context,
    micros_endpoint_t endpoint,
    uint32_t grant,
    const void *src,
    size_t length
)
{
    (void)context;
    if (endpoint != TEST_VFS_ENDPOINT || grant == 0U || src == NULL) {
        return false;
    }
    if (length == sizeof(g_last_vm_stats)) {
        memcpy(&g_last_vm_stats, src, sizeof(g_last_vm_stats));
        return true;
    }
    if (length == sizeof(g_last_vm_maps)) {
        memcpy(&g_last_vm_maps, src, sizeof(g_last_vm_maps));
        return true;
    }
    return false;
}

static void test_query_static_maps(
    void *context,
    uint16_t process_slot,
    struct micros_vm_map_entry *entries,
    size_t max_entries,
    size_t *count_out
)
{
    (void)context;
    (void)process_slot;
    if (max_entries < 3U) {
        *count_out = 0U;
        return;
    }
    entries[0] = (struct micros_vm_map_entry){
        .start = UINT64_C(0x40000000),
        .end = UINT64_C(0x40004000),
        .offset = 0U,
        .prot = MICROS_VM_PROT_READ | MICROS_VM_PROT_EXEC,
        .flags = MICROS_VM_MAP_PRIVATE,
        .kind = MICROS_VM_MAP_ENTRY_KIND_IMAGE,
    };
    entries[1] = (struct micros_vm_map_entry){
        .start = UINT64_C(0x40004000),
        .end = UINT64_C(0x40006000),
        .offset = 0x4000U,
        .prot = MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        .flags = MICROS_VM_MAP_PRIVATE,
        .kind = MICROS_VM_MAP_ENTRY_KIND_IMAGE,
    };
    entries[2] = (struct micros_vm_map_entry){
        .start = UINT64_C(0x7ffff000),
        .end = UINT64_C(0x80000000),
        .offset = 0U,
        .prot = MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        .flags = MICROS_VM_MAP_PRIVATE,
        .kind = MICROS_VM_MAP_ENTRY_KIND_STACK,
    };
    *count_out = 3U;
}

static bool test_vm_aslr_and_query_maps(void)
{
    static struct micros_vm_region_store store;
    struct fake_vm_env env;
    struct micros_vm_dynamic_backend be = fake_backend;
    struct micros_ipc_message req;
    struct micros_ipc_message reply;
    struct micros_vm_user_reply rep;
    uint64_t bases[16];
    size_t unique_count = 0U;

    micros_vm_region_store_init(&store);
    fake_env_init(&env, 64);
    be.copy_to_grant = test_copy_to_grant_any;
    be.read_entropy_ticks = test_read_entropy_ticks;
    be.query_static_maps = test_query_static_maps;

    /* Non-VFS caller rejected on ASLR_CTL and QUERY_MAPS. */
    micros_vm_user_encode_aslr_ctl(MICROS_VM_ASLR_CTL_GET, 0U, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_CALLER);

    micros_vm_user_encode_query_maps(TEST_APP_ENDPOINT, 9U, MICROS_VM_MAPS_SNAPSHOT_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_CALLER);

    /* VFS ASLR_CTL rejects out-of-range mode 3 and succeeds for 0, 1, 2. */
    micros_vm_user_encode_aslr_ctl(MICROS_VM_ASLR_CTL_SET, 3U, &req);
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_RANGE);

    micros_vm_user_encode_aslr_ctl(MICROS_VM_ASLR_CTL_SET, MICROS_VM_ASLR_FULL, &req);
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK && rep.address == MICROS_VM_ASLR_FULL);

    /* 16 consecutive execs must pick varied cryptographic bases inside ASLR window. */
    for (size_t i = 0; i < 16U; ++i) {
        micros_vm_user_encode_mmap(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
        );
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
        EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
        bases[i] = rep.address;
        EXPECT_TRUE(bases[i] >= UINT64_C(0x80000000));
        EXPECT_TRUE(bases[i] < UINT64_C(0x3fc0000000));
        EXPECT_TRUE((bases[i] & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) == 0U);

        /* Second unhinted mmap in mode 2 must have a 1..15 page guard gap! */
        micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
        EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
        EXPECT_TRUE(rep.address >= bases[i] + 2U * MICROS_VM_DYNAMIC_PAGE_SIZE);
        EXPECT_TRUE(rep.address <= bases[i] + 16U * MICROS_VM_DYNAMIC_PAGE_SIZE);

        EXPECT_TRUE(micros_vm_dynamic_release_process_exec(&store, &be, &env, TEST_APP_SLOT, TEST_APP_ENDPOINT));
    }
    for (size_t i = 0; i < 16U; ++i) {
        bool dup = false;
        for (size_t j = 0; j < i; ++j) {
            if (bases[i] == bases[j]) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            ++unique_count;
        }
    }
    EXPECT_TRUE(unique_count >= 14U);

    /* Mode 1 randomizes base, zero inter-mapping gap. */
    micros_vm_user_encode_aslr_ctl(MICROS_VM_ASLR_CTL_SET, MICROS_VM_ASLR_BASE, &req);
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    uint64_t b1 = rep.address;
    EXPECT_TRUE(b1 > MICROS_VM_DYNAMIC_BASE);

    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(rep.address == b1 + MICROS_VM_DYNAMIC_PAGE_SIZE);

    /* Add a PROT_NONE guard mapping and verify QUERY_MAPS returns sorted image + anon + guard + stack. */
    micros_vm_user_encode_mprotect(b1, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_NONE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    memset(&g_last_vm_maps, 0, sizeof(g_last_vm_maps));
    micros_vm_user_encode_query_maps(TEST_APP_ENDPOINT, 11U, MICROS_VM_MAPS_SNAPSHOT_SIZE, &req);
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(
        g_last_vm_maps.version == MICROS_VM_MAPS_VERSION
        && g_last_vm_maps.aslr_mode == MICROS_VM_ASLR_BASE
        && g_last_vm_maps.entry_count == 5U
        && g_last_vm_maps.total_count == 5U
        && g_last_vm_maps.entries[0].kind == MICROS_VM_MAP_ENTRY_KIND_IMAGE
        && g_last_vm_maps.entries[1].kind == MICROS_VM_MAP_ENTRY_KIND_IMAGE
        && g_last_vm_maps.entries[2].kind == MICROS_VM_MAP_ENTRY_KIND_STACK
        && g_last_vm_maps.entries[2].start == UINT64_C(0x7ffff000)
        && g_last_vm_maps.entries[3].kind == MICROS_VM_MAP_ENTRY_KIND_GUARD
        && g_last_vm_maps.entries[3].start == b1
        && g_last_vm_maps.entries[4].kind == MICROS_VM_MAP_ENTRY_KIND_ANON
        && g_last_vm_maps.entries[4].start == b1 + MICROS_VM_DYNAMIC_PAGE_SIZE
    );

    /* Mode 0 restores deterministic MICROS_VM_DYNAMIC_BASE on next exec. */
    EXPECT_TRUE(micros_vm_dynamic_release_process_exec(&store, &be, &env, TEST_APP_SLOT, TEST_APP_ENDPOINT));
    micros_vm_user_encode_aslr_ctl(MICROS_VM_ASLR_CTL_SET, MICROS_VM_ASLR_OFF, &req);
    req.source = TEST_VFS_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);

    micros_vm_user_encode_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &be, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep)
        && rep.result == MICROS_VM_USER_RESULT_OK && rep.address == MICROS_VM_DYNAMIC_BASE);

    return true;
}

static bool test_high_va_multi_l1_cow_fork_and_teardown(void)
{
    static struct micros_vm_region_store store;
    struct fake_vm_env env;
    struct micros_ipc_message req;
    struct micros_ipc_message reply;
    struct micros_vm_user_reply rep;
    const uint64_t vas[4] = {
        MICROS_VM_DYNAMIC_MIN,
        UINT64_C(0x1000000000),
        UINT64_C(0x2000000000),
        MICROS_VM_DYNAMIC_LIMIT - MICROS_VM_DYNAMIC_PAGE_SIZE,
    };
    enum micros_vm_control_result fork_res = MICROS_VM_CONTROL_RESULT_STATE;

    micros_vm_region_store_init(&store);
    fake_env_init(&env, 64);

    /* MAP_FIXED into static holes must be rejected cleanly. */
    micros_vm_user_encode_mmap(
        UINT64_C(0x40000000), MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_RANGE);

    micros_vm_user_encode_mmap(
        UINT64_C(0x7fe00000), MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED, &req
    );
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_RANGE);

    /* Map and demand-zero fault 4 distinct dynamic L1 slots (VPN2 = 0, 64, 128, 255). */
    for (size_t i = 0; i < 4U; ++i) {
        struct micros_vm_page_fault_info fault = {
            .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
            .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
            .endpoint = TEST_APP_ENDPOINT,
            .cause = 15U,
            .fault_token = i + 1U,
            .fault_address = vas[i],
            .fault_pc = UINT64_C(0x40000100),
        };
        uint32_t before_install = env.install_log_count;

        micros_vm_user_encode_mmap(
            vas[i], MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED, &req
        );
        req.source = TEST_APP_ENDPOINT;
        micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
        EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep)
            && rep.result == MICROS_VM_USER_RESULT_OK && rep.address == vas[i]);

        EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &fault));
        /* Each new root slot installs L1 strictly BEFORE L0! */
        EXPECT_TRUE(env.install_log_count == before_install + 2U);
        EXPECT_TRUE(micros_vm_table_key_is_l1(env.install_log[before_install]));
        EXPECT_TRUE(!micros_vm_table_key_is_l1(env.install_log[before_install + 1U]));
    }
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].table_count == 8U);
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].mapped_page_count == 4U);
    EXPECT_TRUE(micros_vm_region_store_validate(&store));

    /* Fork must install ALL 4 L1 tables strictly BEFORE ALL 4 L0 tables! */
    env.child_active = true;
    env.fork_install_log_count = 0U;
    EXPECT_TRUE(micros_vm_dynamic_clone_fork(
        &store, &fake_backend, &env, TEST_APP_SLOT, TEST_CHILD_SLOT, TEST_APP_ENDPOINT,
        UINT64_C(0x101), UINT64_C(1), &fork_res
    ) && fork_res == MICROS_VM_CONTROL_RESULT_OK);
    EXPECT_TRUE(env.fork_install_log_count == 8U);
    for (size_t i = 0; i < 4U; ++i) {
        EXPECT_TRUE(micros_vm_table_key_is_l1(env.fork_install_log[i]));
        EXPECT_TRUE(!micros_vm_table_key_is_l1(env.fork_install_log[4U + i]));
    }
    EXPECT_TRUE(micros_vm_region_store_validate(&store));

    /* Child COW-splits at 128 GiB cleanly. */
    {
        struct micros_vm_page_fault_info cow = {
            .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
            .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
            .endpoint = TEST_CHILD_ENDPOINT,
            .cause = 15U,
            .fault_token = 99U,
            .fault_address = UINT64_C(0x2000000000),
            .fault_pc = UINT64_C(0x40000200),
        };
        EXPECT_TRUE(micros_vm_dynamic_handle_page_fault(&store, &fake_backend, &env, &cow));
        EXPECT_TRUE(env.cow_split_calls == 1U);
    }

    /* Parent munmap at 64 GiB removes L0 strictly BEFORE empty L1. */
    env.remove_log_count = 0U;
    micros_vm_user_encode_munmap(UINT64_C(0x1000000000), MICROS_VM_DYNAMIC_PAGE_SIZE, &req);
    req.source = TEST_APP_ENDPOINT;
    micros_vm_dynamic_handle_user_message(&store, &fake_backend, &env, &req, &reply);
    EXPECT_TRUE(micros_vm_user_decode_reply(&reply, &rep) && rep.result == MICROS_VM_USER_RESULT_OK);
    EXPECT_TRUE(env.remove_log_count == 2U
        && !micros_vm_table_key_is_l1(env.remove_log[0])
        && micros_vm_table_key_is_l1(env.remove_log[1]));
    EXPECT_TRUE(store.processes[TEST_APP_SLOT].table_count == 6U);

    /* Exit teardown removes all L0 tables strictly BEFORE all L1 tables, with zero leaks. */
    env.remove_log_count = 0U;
    EXPECT_TRUE(micros_vm_dynamic_release_process_exit(
        &store, &fake_backend, &env, TEST_CHILD_SLOT, UINT64_C(10), UINT64_C(11), UINT64_C(1)
    ));
    EXPECT_TRUE(env.remove_log_count == 8U);
    for (size_t i = 0; i < 4U; ++i) {
        EXPECT_TRUE(!micros_vm_table_key_is_l1(env.remove_log[i]));
        EXPECT_TRUE(micros_vm_table_key_is_l1(env.remove_log[4U + i]));
    }
    EXPECT_TRUE(micros_vm_dynamic_release_process_exit(
        &store, &fake_backend, &env, TEST_APP_SLOT, UINT64_C(12), UINT64_C(13), UINT64_C(1)
    ));
    EXPECT_TRUE(store.used_tables == 0U && store.used_pages == 0U
        && store.used_blocks == 0U && store.used_regions == 0U
        && env.free_frames == 64U
        && micros_vm_region_store_validate(&store));
    return true;
}

int main(void)
{
    if (!test_protocol_codec()
        || !test_demand_zero_mprotect_prot_none_and_exit()
        || !test_populate_oom_rollback_and_fault_oom()
        || !test_mprotect_failure_rollback()
        || !test_exec_dynamic_release()
        || !test_cow_fork_split_promote_and_teardown()
        || !test_cow_fork_failure_preflight_and_invariants()
        || !test_shared_objects_auth_populate_msync_and_splits()
        || !test_mlock_and_mlockall()
        || !test_rlimit_as_and_data()
        || !test_vm_query_stats()
        || !test_vm_aslr_and_query_maps()
        || !test_high_va_multi_l1_cow_fork_and_teardown()) {
        return 1;
    }
    printf("vm_dynamic_test: PASS\n");
    return 0;
}
