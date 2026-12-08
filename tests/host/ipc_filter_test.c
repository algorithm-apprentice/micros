#include "kernel/ipc/ipc_async.h"
#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/ipc_core.h"
#include "micros/kernel_objects.h"
#include "micros/scheduler_core.h"
#include "micros/syscall_abi.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

#define TEST_RECV_BUF UINT64_C(0x200000)
#define TEST_PROC_COUNT 10U

struct filter_env {
    struct micros_kernel_objects objects;
    struct micros_endpoint_registry registry;
    struct micros_ipc_async_registry async_reg;
    struct micros_ipc_filter_registry filter_reg;
    struct micros_hart_handle hart;
    struct micros_process_handle procs[TEST_PROC_COUNT];
    struct micros_thread_handle threads[TEST_PROC_COUNT];
    micros_endpoint_t eps[TEST_PROC_COUNT];
};

static bool validate_all(const struct filter_env *env)
{
    return micros_endpoint_registry_validate_objects_with_filter(
               &env->registry,
               &env->objects,
               micros_ipc_filter_endpoint_predicate,
               &env->filter_reg
           ) == MICROS_ENDPOINT_OK
        && micros_ipc_async_registry_validate_with_filter(
               &env->async_reg,
               &env->filter_reg,
               &env->registry,
               &env->objects
           )
        && micros_ipc_filter_registry_validate(
               &env->filter_reg,
               &env->registry,
               &env->objects
           );
}

static bool setup_slot(struct filter_env *env, size_t i, uint8_t pid)
{
    struct micros_user_context ctx;
    uintptr_t root = UINT64_C(0x80400000) + (uintptr_t)(i * 0x10000U);
    uintptr_t stack_bottom = UINT64_C(0x80800000) + (uintptr_t)(i * 0x10000U);

    memset(&ctx, 0, sizeof(ctx));
    ctx.sepc = UINT64_C(0x100000);
    return micros_process_create(&env->objects, &env->procs[i]) == MICROS_KERNEL_OBJECT_OK
        && micros_process_attach_address_space(&env->objects, env->procs[i], root)
            == MICROS_KERNEL_OBJECT_OK
        && micros_endpoint_reserve(&env->registry, &env->objects, env->procs[i], &env->eps[i])
            == MICROS_ENDPOINT_OK
        && micros_endpoint_install_profile(&env->registry, &env->objects, env->procs[i], pid)
            == MICROS_ENDPOINT_OK
        && micros_endpoint_activate(&env->registry, &env->objects, env->eps[i])
            == MICROS_ENDPOINT_OK
        && micros_thread_create(&env->objects, env->procs[i], &env->threads[i])
            == MICROS_KERNEL_OBJECT_OK
        && micros_thread_attach_execution_context(
               &env->objects, env->threads[i],
               stack_bottom, stack_bottom + MICROS_THREAD_KERNEL_STACK_SIZE, &ctx
           ) == MICROS_KERNEL_OBJECT_OK
        && micros_thread_scheduler_admit(
               &env->objects, env->hart, env->threads[i],
               MICROS_SCHEDULER_PRIORITY_DEFAULT_USER, 100, true
           ) == MICROS_KERNEL_OBJECT_OK;
}

static bool env_init(struct filter_env *env, size_t proc_count)
{
    struct micros_privilege_profile profiles[2];

    memset(env, 0, sizeof(*env));
    CHECK(micros_kernel_objects_initialize(&env->objects, 1, 1) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_hart_register(&env->objects, 0, &env->hart) == MICROS_KERNEL_OBJECT_OK);

    memset(profiles, 0, sizeof(profiles));
    /* Profile 1: FULL (includes MICROS_PRIVILEGE_OPERATION_IPC_FILTER) */
    profiles[0].id = 1;
    strcpy(profiles[0].name, "FULL");
    profiles[0].operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK;
    profiles[0].call_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2);
    profiles[0].send_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2);
    profiles[0].notify_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2);

    /* Profile 2: NO_FILTER (lacks MICROS_PRIVILEGE_OPERATION_IPC_FILTER) */
    profiles[1].id = 2;
    strcpy(profiles[1].name, "NO_FILTER");
    profiles[1].operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK
        & ~MICROS_PRIVILEGE_OPERATION_IPC_FILTER;
    profiles[1].call_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2);
    profiles[1].send_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2);
    profiles[1].notify_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2);

    CHECK(micros_endpoint_registry_initialize(&env->registry, profiles, 2) == MICROS_ENDPOINT_OK);
    micros_ipc_async_registry_initialize(&env->async_reg);
    micros_ipc_filter_registry_initialize(&env->filter_reg);

    for (size_t i = 0; i < proc_count; ++i) {
        uint8_t pid = (i + 1U == proc_count) ? 2U : 1U;

        CHECK(setup_slot(env, i, pid));
    }
    CHECK(validate_all(env));
    return true;
}

static bool hold_thread(struct filter_env *env, struct micros_thread_handle th)
{
    struct micros_thread *t = &env->objects.threads[th.slot];

    if (t->runtime_flags == 0) {
        return micros_thread_scheduler_hold(&env->objects, th) == MICROS_KERNEL_OBJECT_OK;
    }
    return t->runtime_flags == MICROS_THREAD_RTS_INACTIVE;
}

static bool thread_is_runnable(const struct filter_env *env, struct micros_thread_handle th)
{
    return env->objects.threads[th.slot].runtime_flags == 0;
}

static bool thread_has_staged(const struct filter_env *env, struct micros_thread_handle th)
{
    return env->objects.threads[th.slot].ipc_delivery_pending;
}

static void consume_staged(
    struct filter_env *env,
    struct micros_thread_handle th,
    struct micros_ipc_message *msg_out,
    enum micros_ipc_error *res_out
)
{
    struct micros_thread *t = &env->objects.threads[th.slot];

    if (t->ipc_delivery_pending && t->ipc_staged_result == MICROS_IPC_OK
        && t->ipc_inbound_message.reply_token != 0) {
        uint16_t caller_slot = 0;

        if (micros_endpoint_reply_token_slot(t->ipc_inbound_message.reply_token, &caller_slot)
            && caller_slot < MICROS_THREAD_CAPACITY) {
            struct micros_thread *caller = &env->objects.threads[caller_slot];

            if (caller->ipc_reply_token == t->ipc_inbound_message.reply_token
                && caller->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_STAGED) {
                caller->ipc_reply_phase = MICROS_IPC_REPLY_PHASE_RETURNED;
                caller->ipc_request_receiver = (struct micros_thread_handle){0, 0};
            }
        }
    }
    if (msg_out != NULL) {
        *msg_out = t->ipc_inbound_message;
    }
    if (res_out != NULL) {
        *res_out = t->ipc_staged_result;
    }
    t->ipc_delivery_pending = false;
    t->ipc_receive_buffer = 0;
    t->ipc_staged_result = MICROS_IPC_OK;
    memset(&t->ipc_inbound_message, 0, sizeof(t->ipc_inbound_message));
}

static struct micros_ipc_message make_msg(uint32_t type, uint8_t tag)
{
    struct micros_ipc_message m;

    memset(&m, 0, sizeof(m));
    m.type = type;
    m.payload[0] = tag;
    m.payload[47] = (uint8_t)(tag ^ 0xa5U);
    return m;
}

static bool close_and_recreate(
    struct filter_env *env,
    size_t idx,
    uint8_t pid,
    size_t proc_count
)
{
    micros_endpoint_t ep = env->eps[idx];
    uintptr_t root = UINT64_C(0x80400000) + (uintptr_t)(idx * 0x10000U);

    if (env->objects.threads[env->threads[idx].slot].ipc_delivery_pending) {
        consume_staged(env, env->threads[idx], NULL, NULL);
    }
    if (env->objects.threads[env->threads[idx].slot].runtime_flags == 0) {
        CHECK(micros_thread_scheduler_hold(&env->objects, env->threads[idx])
              == MICROS_KERNEL_OBJECT_OK);
    }
    CHECK(micros_ipc_async_close_endpoint(&env->async_reg, ep));
    CHECK(micros_ipc_filter_close_endpoint(&env->filter_reg, ep));
    CHECK(micros_ipc_endpoint_close(&env->registry, &env->objects, ep) == MICROS_IPC_OK);

    /* Drain any staged DEAD_ENDPOINT completions caused by closing ep. */
    for (size_t i = 0; i < proc_count; ++i) {
        if (i == idx) {
            continue;
        }
        if (env->objects.threads[env->threads[i].slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && env->objects.threads[env->threads[i].slot].ipc_delivery_pending) {
            consume_staged(env, env->threads[i], NULL, NULL);
        }
    }

    CHECK(micros_thread_scheduler_remove(&env->objects, env->threads[idx])
          == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_thread_detach_execution_context(&env->objects, env->threads[idx])
          == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_thread_release(&env->objects, env->threads[idx]) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_process_detach_address_space(&env->objects, env->procs[idx], root)
          == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_process_release(&env->objects, env->procs[idx]) == MICROS_KERNEL_OBJECT_OK);
    CHECK(setup_slot(env, idx, pid));
    CHECK(env->eps[idx] != ep);
    CHECK(validate_all(env));
    return true;
}

static bool test_unit(void)
{
    struct filter_env env;
    struct micros_ipc_filter_element els[MICROS_IPC_FILTER_MAX_ELEMENTS];
    struct micros_ipc_filter_status st;
    struct micros_ipc_async_entry batch[4];
    struct micros_ipc_message msg;
    struct micros_ipc_message got;
    size_t cleared = 0;
    size_t accepted = 0;

    CHECK(env_init(&env, TEST_PROC_COUNT));

    /* 1. Privilege enforcement on NO_FILTER (slot 9) across ALL 5 commands */
    memset(els, 0, sizeof(els));
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE,
        .source = env.eps[0],
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[9],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_UNAUTHORIZED);
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[9],
              MICROS_IPC_FILTER_TYPE_WHITELIST, els, 1
          ) == MICROS_IPC_ERROR_UNAUTHORIZED);
    CHECK(micros_ipc_filter_clear(
              &env.filter_reg, &env.registry, &env.objects, env.eps[9], &cleared
          ) == MICROS_IPC_ERROR_UNAUTHORIZED);
    CHECK(micros_ipc_filter_status(
              &env.filter_reg, &env.registry, &env.objects, env.eps[9], &st
          ) == MICROS_IPC_ERROR_UNAUTHORIZED);
    CHECK(micros_ipc_filter_set_alarm(
              &env.filter_reg, &env.registry, &env.objects, env.eps[9], 1000, 500
          ) == MICROS_IPC_ERROR_UNAUTHORIZED);

    /* 2. Argument validation */
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_NONE, els, 1
          ) == MICROS_IPC_ERROR_ARGUMENT);
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 0
          ) == MICROS_IPC_ERROR_ARGUMENT);
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, MICROS_IPC_FILTER_MAX_ELEMENTS + 1U
          ) == MICROS_IPC_ERROR_ARGUMENT);
    els[0] = (struct micros_ipc_filter_element){.flags = 0};
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_ARGUMENT);
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE,
        .source = MICROS_ENDPOINT_ANY,
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_ARGUMENT);
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_TYPE,
        .source = env.eps[1], /* nonzero unused source */
        .msg_type = 0x100,
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_ARGUMENT);
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE,
        .source = env.eps[1],
        .msg_type = 0x100, /* nonzero unused msg_type */
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_ARGUMENT);
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE,
        .source = env.eps[1],
        .reserved = 1,
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_ARGUMENT);

    /* 3. Homogeneous chain enforcement + per-endpoint (4) and global (32) capacity */
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE,
        .source = env.eps[1],
    };
    for (size_t k = 0; k < MICROS_IPC_FILTER_PER_ENDPOINT_MAX; ++k) {
        CHECK(micros_ipc_filter_add(
                  &env.filter_reg, &env.registry, &env.objects, env.eps[0],
                  MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
              ) == MICROS_IPC_OK);
    }
    /* Mixing WHITELIST on BLACKLIST chain -> STATE */
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_WHITELIST, els, 1
          ) == MICROS_IPC_ERROR_STATE);
    /* 5th BLACKLIST on same endpoint -> CAPACITY */
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_CAPACITY);
    /* Fill remaining 28 slots across eps[1..7] (7 * 4 = 28 -> total 32) */
    for (size_t p = 1; p <= 7; ++p) {
        for (size_t k = 0; k < MICROS_IPC_FILTER_PER_ENDPOINT_MAX; ++k) {
            CHECK(micros_ipc_filter_add(
                      &env.filter_reg, &env.registry, &env.objects, env.eps[p],
                      MICROS_IPC_FILTER_TYPE_WHITELIST, els, 1
                  ) == MICROS_IPC_OK);
        }
    }
    CHECK(micros_ipc_filter_status(
              &env.filter_reg, &env.registry, &env.objects, env.eps[8], &st
          ) == MICROS_IPC_OK
          && st.pool_used == MICROS_IPC_FILTER_POOL_CAPACITY
          && st.pool_capacity == MICROS_IPC_FILTER_POOL_CAPACITY
          && st.active_filters == 0);
    /* 33rd global filter on eps[8] -> CAPACITY */
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[8],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_ERROR_CAPACITY);
    CHECK(validate_all(&env));

    /* Clear all 8 endpoints -> pool returns to 0 */
    for (size_t p = 0; p <= 7; ++p) {
        CHECK(micros_ipc_filter_clear(
                  &env.filter_reg, &env.registry, &env.objects, env.eps[p], &cleared
              ) == MICROS_IPC_OK && cleared == MICROS_IPC_FILTER_PER_ENDPOINT_MAX);
    }
    CHECK(env.filter_reg.active_count == 0 && validate_all(&env));

    /* 4. BLACKLIST chain across ALL 4 delivery paths (receiver = eps[0]) */
    /* Filter 1: block all messages from eps[1] */
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE,
        .source = env.eps[1],
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1
          ) == MICROS_IPC_OK);
    /* Filter 2: block type 0x333 from any source, (eps[2], 0x444), and user notify from eps[3] */
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_TYPE,
        .msg_type = 0x333U,
    };
    els[1] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE | MICROS_IPC_FILTER_MATCH_TYPE,
        .source = env.eps[2],
        .msg_type = 0x444U,
    };
    els[2] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE | MICROS_IPC_FILTER_MATCH_TYPE,
        .source = env.eps[3],
        .msg_type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION,
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 3
          ) == MICROS_IPC_OK);
    CHECK(micros_ipc_filter_status(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], &st
          ) == MICROS_IPC_OK
          && st.filter_type == MICROS_IPC_FILTER_TYPE_BLACKLIST
          && st.active_filters == 2 && st.active_elements == 4);

    /* Block eps[0] in RECEIVE(ANY) */
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    CHECK(!thread_is_runnable(&env, env.threads[0]));

    /* Mutating or clearing filter while receiver is blocked -> STATE */
    CHECK(micros_ipc_filter_clear(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], &cleared
          ) == MICROS_IPC_ERROR_STATE);

    /* (a) SENDNB from blacklisted eps[1] -> WOULD_BLOCK even though eps[0] is waiting! */
    msg = make_msg(0x101U, 0x11U);
    CHECK(hold_thread(&env, env.threads[1]));
    CHECK(micros_ipc_sendnb_with_filter(
              &env.registry, &env.filter_reg, &env.objects, env.threads[1], env.eps[0], &msg
          ) == MICROS_IPC_ERROR_WOULD_BLOCK);
    /* (b) Sync SEND from blacklisted eps[1] -> queues on sender_head, does NOT wake eps[0]! */
    CHECK(micros_ipc_send_with_filter(
              &env.registry, &env.filter_reg, &env.objects, env.threads[1], env.eps[0], &msg
          ) == MICROS_IPC_OK);
    CHECK(!thread_is_runnable(&env, env.threads[0]));
    CHECK(!thread_is_runnable(&env, env.threads[1]));
    /* (c) Sync SEND (eps[2], 0x444) -> blacklisted, queues on sender_head! */
    msg = make_msg(0x444U, 0x22U);
    CHECK(hold_thread(&env, env.threads[2]));
    CHECK(micros_ipc_send_with_filter(
              &env.registry, &env.filter_reg, &env.objects, env.threads[2], env.eps[0], &msg
          ) == MICROS_IPC_OK);
    CHECK(!thread_is_runnable(&env, env.threads[0]));
    /* (d) User NOTIFY from blacklisted (eps[3], NOTIFY) -> coalesces, does NOT wake eps[0]! */
    CHECK(hold_thread(&env, env.threads[3]));
    CHECK(micros_ipc_notify_with_filter(
              &env.registry, &env.filter_reg, &env.objects, env.threads[3], env.eps[0], 0xaaU
          ) == MICROS_IPC_OK);
    CHECK(!thread_is_runnable(&env, env.threads[0]));
    /* (e) SENDA from eps[4] with blacklisted type 0x333: DONT_QUEUE -> WOULD_BLOCK; normal -> queues! */
    memset(batch, 0, sizeof(batch));
    batch[0] = (struct micros_ipc_async_entry){
        .destination = env.eps[0],
        .flags = MICROS_IPC_ASYNC_FLAG_VALID | MICROS_IPC_ASYNC_FLAG_DONT_QUEUE,
        .message = make_msg(0x333U, 0x31U),
    };
    batch[1] = (struct micros_ipc_async_entry){
        .destination = env.eps[0],
        .flags = MICROS_IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x333U, 0x32U),
    };
    CHECK(micros_ipc_senda_batch_with_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[4], batch, 2, &accepted
          ) == MICROS_IPC_OK && accepted == 1);
    CHECK(batch[0].result == MICROS_SYSCALL_ABI_WOULD_BLOCK);
    CHECK((batch[1].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) != 0);
    CHECK(!thread_is_runnable(&env, env.threads[0]));
    /* All 3 validators must pass while filtered work coexists with blocked receiver! */
    CHECK(validate_all(&env));

    /* (f) Allowed SENDNB from eps[4] with type 0x555 -> IMMEDIATELY wakes eps[0]! */
    msg = make_msg(0x555U, 0x44U);
    CHECK(hold_thread(&env, env.threads[4]));
    CHECK(micros_ipc_sendnb_with_filter(
              &env.registry, &env.filter_reg, &env.objects, env.threads[4], env.eps[0], &msg
          ) == MICROS_IPC_OK);
    CHECK(thread_is_runnable(&env, env.threads[0]));
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[4] && got.type == 0x555U && got.payload[0] == 0x44U);

    /* (g) Allowed user NOTIFY from eps[5] skips over blacklisted pending notify from eps[3]! */
    CHECK(hold_thread(&env, env.threads[5]));
    CHECK(micros_ipc_notify_with_filter(
              &env.registry, &env.filter_reg, &env.objects, env.threads[5], env.eps[0], 0x55U
          ) == MICROS_IPC_OK);
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[5] && got.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION);

    /* (h) Allowed queued sync SEND from eps[3] (type 0x600 != NOTIFY) skips filtered senders! */
    msg = make_msg(0x600U, 0x60U);
    CHECK(hold_thread(&env, env.threads[3]));
    CHECK(micros_ipc_send_with_filter(
              &env.registry, &env.filter_reg, &env.objects, env.threads[3], env.eps[0], &msg
          ) == MICROS_IPC_OK);
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[3] && got.type == 0x600U && got.payload[0] == 0x60U);
    consume_staged(&env, env.threads[3], NULL, NULL);

    /* (i) CLEAR blacklist -> ALL preserved filtered work drains in exact precedence:
     * pending notify (eps[3]) -> sync FIFO (eps[1], eps[2]) -> async FIFO (eps[4], 0x333)! */
    CHECK(micros_ipc_filter_clear(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], &cleared
          ) == MICROS_IPC_OK && cleared == 2);

    /* 1st: pending notify from eps[3] */
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[3] && got.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION);

    /* 2nd: queued sync from eps[1] */
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[1] && got.type == 0x101U);
    consume_staged(&env, env.threads[1], NULL, NULL);

    /* 3rd: queued sync from eps[2] */
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[2] && got.type == 0x444U);
    consume_staged(&env, env.threads[2], NULL, NULL);

    /* 4th: queued async from eps[4] (0x333) */
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[4] && got.type == 0x333U && got.payload[0] == 0x32U);
    CHECK(validate_all(&env));

    /* 5. WHITELIST chain + REPLY bypass + REPLY_RECEIVE filtering + isolated kernel alarm! */
    /* Filter 1: allow ONLY (eps[1], 0x701); Filter 2: allow ONLY MICROS_IPC_TYPE_KERNEL_ALARM */
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE | MICROS_IPC_FILTER_MATCH_TYPE,
        .source = env.eps[1],
        .msg_type = 0x701U,
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_WHITELIST, els, 1
          ) == MICROS_IPC_OK);
    els[0] = (struct micros_ipc_filter_element){
        .flags = MICROS_IPC_FILTER_MATCH_SOURCE | MICROS_IPC_FILTER_MATCH_TYPE,
        .source = MICROS_ENDPOINT_NONE,
        .msg_type = MICROS_IPC_TYPE_KERNEL_ALARM,
    };
    CHECK(micros_ipc_filter_add(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0],
              MICROS_IPC_FILTER_TYPE_WHITELIST, els, 1
          ) == MICROS_IPC_OK);

    /* (a) Outbound CALL to non-whitelisted eps[2] + REPLY from eps[2] MUST succeed! */
    msg = make_msg(0x801U, 0x81U);
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_call_with_filter(
              &env.registry, &env.filter_reg, &env.objects,
              env.threads[0], env.eps[2], &msg, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    CHECK(hold_thread(&env, env.threads[2]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[2], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[2], &got, NULL);
    CHECK(got.source == env.eps[0] && got.type == 0x801U && got.reply_token != 0);
    {
        struct micros_ipc_message rep = make_msg(0x802U, 0x82U);

        CHECK(hold_thread(&env, env.threads[2]));
        CHECK(micros_ipc_reply(&env.registry, &env.objects, env.threads[2], got.reply_token, &rep)
              == MICROS_IPC_OK);
    }
    CHECK(thread_is_runnable(&env, env.threads[0]));
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[2] && got.type == 0x802U && got.payload[0] == 0x82U);

    /* (a2) REPLY_RECEIVE with active whitelist: eps[1] calls eps[0] with 0x701 (allowed),
     * eps[2] queues non-whitelisted 0x799, eps[0] calls REPLY_RECEIVE -> replies to eps[1],
     * skips non-whitelisted eps[2] and blocks in RECEIVE(ANY)! */
    msg = make_msg(0x701U, 0x71U);
    CHECK(hold_thread(&env, env.threads[1]));
    CHECK(micros_ipc_call_with_filter(
              &env.registry, &env.filter_reg, &env.objects,
              env.threads[1], env.eps[0], &msg, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(micros_ipc_receive_with_async_and_filter(
              &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
              env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[1] && got.type == 0x701U && got.reply_token != 0);
    {
        struct micros_ipc_message noise_m = make_msg(0x799U, 0x79U);
        struct micros_ipc_message rep = make_msg(0x705U, 0x75U);

        CHECK(hold_thread(&env, env.threads[2]));
        CHECK(micros_ipc_send_with_filter(
                  &env.registry, &env.filter_reg, &env.objects,
                  env.threads[2], env.eps[0], &noise_m
              ) == MICROS_IPC_OK);
        CHECK(hold_thread(&env, env.threads[0]));
        CHECK(micros_ipc_reply_receive_with_async_and_filter(
                  &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
                  env.threads[0], got.reply_token, &rep, MICROS_ENDPOINT_ANY, TEST_RECV_BUF
              ) == MICROS_IPC_OK);
        /* eps[1] received reply; eps[0] skipped filtered eps[2] and blocked in RECEIVE! */
        CHECK(thread_is_runnable(&env, env.threads[1]));
        consume_staged(&env, env.threads[1], &got, NULL);
        CHECK(got.source == env.eps[0] && got.type == 0x705U);
        CHECK(!thread_is_runnable(&env, env.threads[0]));
    }

    /* Regression #1: binding runtime filter makes filter-unaware callers of
     * micros_endpoint_registry_validate_objects() (TTY/grant/bootstrap validators) pass
     * while filtered work coexists with a blocked receiver! */
    micros_endpoint_bind_runtime_message_filter(
        micros_ipc_filter_endpoint_predicate, &env.filter_reg
    );
    CHECK(micros_endpoint_registry_validate_objects(&env.registry, &env.objects)
          == MICROS_ENDPOINT_OK);

    /* (b) Unrelated kernel notification (PM_TIMER) is ISOLATED from MICROS_IPC_TYPE_KERNEL_ALARM:
     * injecting PM_TIMER while eps[0] whitelists ONLY KERNEL_ALARM does NOT wake eps[0],
     * stays coalesced in pending_kernel_events, and is NOT cleared when alarm fires or cancels! */
    {
        struct micros_ipc_kernel_notification_plan kplan;

        CHECK(micros_ipc_prepare_kernel_notification_with_filter(
                  &env.registry, &env.filter_reg, &env.objects,
                  env.eps[0], MICROS_KERNEL_EVENT_PM_TIMER, &kplan
              ) == MICROS_IPC_OK && !kplan.deliver_to_receiver);
        micros_ipc_commit_kernel_notification_prevalidated(&env.registry, &env.objects, &kplan);
        CHECK(!thread_is_runnable(&env, env.threads[0]));
        CHECK((env.registry.endpoints[0].pending_kernel_events & MICROS_KERNEL_EVENT_PM_TIMER) != 0);
        CHECK(micros_endpoint_registry_validate_objects(&env.registry, &env.objects)
              == MICROS_ENDPOINT_OK);
    }

    /* Arm alarm (5000 ns = 50 ticks from now=1000 -> deadline=1050) while eps[0] is blocked */
    CHECK(micros_ipc_filter_set_alarm(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], 5000U, 1000U
          ) == MICROS_IPC_OK);
    /* Tick 1049: alarm has NOT expired yet */
    CHECK(micros_ipc_filter_check_alarms(&env.filter_reg, &env.registry, &env.objects, 1049U) == 0);
    CHECK(!thread_is_runnable(&env, env.threads[0]));
    /* Tick 1050: alarm fires with MICROS_IPC_TYPE_KERNEL_ALARM, waking eps[0] while preserving PM_TIMER! */
    CHECK(micros_ipc_filter_check_alarms(&env.filter_reg, &env.registry, &env.objects, 1050U) == 1);
    CHECK(thread_is_runnable(&env, env.threads[0]));
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == MICROS_ENDPOINT_NONE && got.type == MICROS_IPC_TYPE_KERNEL_ALARM);
    CHECK((env.registry.endpoints[0].pending_kernel_events & MICROS_KERNEL_EVENT_PM_TIMER) != 0);

    /* (c) Stale unconsumed alarm_pending is delivered on RECEIVE(ANY) OR cleared by SET_ALARM(0)
     * WITHOUT clearing pending_kernel_events! */
    CHECK(micros_ipc_filter_set_alarm(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], 100U, 2000U
          ) == MICROS_IPC_OK);
    CHECK(micros_ipc_filter_check_alarms(&env.filter_reg, &env.registry, &env.objects, 2001U) == 1);
    CHECK(env.filter_reg.endpoints[0].alarm_pending == 1);
    CHECK(micros_ipc_filter_set_alarm(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], 0U, 2002U
          ) == MICROS_IPC_OK);
    CHECK(env.filter_reg.endpoints[0].alarm_pending == 0);
    CHECK((env.registry.endpoints[0].pending_kernel_events & MICROS_KERNEL_EVENT_PM_TIMER) != 0);

    /* Regression #2: public micros_ipc_receiver_enqueue() / commit_delivery() respect bound filter! */
    micros_ipc_filter_bind_runtime_registry(&env.filter_reg);
    CHECK(hold_thread(&env, env.threads[0]));
    /* eps[0] still has pending PM_TIMER + queued eps[2](0x799), both filtered -> enqueue MUST succeed! */
    CHECK(micros_ipc_receiver_enqueue(
              &env.registry, &env.objects, env.threads[0], MICROS_ENDPOINT_ANY, TEST_RECV_BUF
          ) == MICROS_IPC_OK);
    CHECK(!thread_is_runnable(&env, env.threads[0]));
    /* Matching SEND (eps[1], 0x701) wakes eps[0]! */
    msg = make_msg(0x701U, 0x7au);
    CHECK(hold_thread(&env, env.threads[1]));
    CHECK(micros_ipc_send(&env.registry, &env.objects, env.threads[1], env.eps[0], &msg)
          == MICROS_IPC_OK);
    CHECK(thread_is_runnable(&env, env.threads[0]));
    consume_staged(&env, env.threads[0], &got, NULL);
    CHECK(got.source == env.eps[1] && got.type == 0x701U && got.payload[0] == 0x7au);
    /* Queue another matching (eps[1], 0x701) and verify commit_delivery skips filtered PM_TIMER/0x799! */
    msg = make_msg(0x701U, 0x7bu);
    CHECK(hold_thread(&env, env.threads[1]));
    CHECK(micros_ipc_send(&env.registry, &env.objects, env.threads[1], env.eps[0], &msg)
          == MICROS_IPC_OK);
    {
        struct micros_thread_handle matched_sender = {0, 0};

        CHECK(hold_thread(&env, env.threads[0]));
        CHECK(micros_ipc_receiver_commit_delivery(
                  &env.registry, &env.objects, env.threads[0],
                  MICROS_ENDPOINT_ANY, TEST_RECV_BUF, &matched_sender
              ) == MICROS_IPC_OK);
        CHECK(matched_sender.slot == env.threads[1].slot);
        consume_staged(&env, env.threads[0], &got, NULL);
        CHECK(got.source == env.eps[1] && got.type == 0x701U && got.payload[0] == 0x7bu);
        consume_staged(&env, env.threads[1], NULL, NULL);
    }
    micros_ipc_filter_bind_runtime_registry(NULL);
    micros_endpoint_bind_runtime_message_filter(NULL, NULL);

    /* (d) Huge timeout saturates cleanly without overflow */
    CHECK(micros_ipc_filter_set_alarm(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], UINT64_MAX, UINT64_MAX - 5U
          ) == MICROS_IPC_OK);
    CHECK(env.filter_reg.endpoints[0].alarm_deadline == UINT64_MAX);

    /* 6. Endpoint close reclaims both active filters AND armed alarm + generation reuse */
    CHECK(close_and_recreate(&env, 0, 1, TEST_PROC_COUNT));
    CHECK(env.filter_reg.active_count == 0 && env.filter_reg.armed_bitmap == 0);
    CHECK(micros_ipc_filter_status(
              &env.filter_reg, &env.registry, &env.objects, env.eps[0], &st
          ) == MICROS_IPC_OK
          && st.filter_type == MICROS_IPC_FILTER_TYPE_NONE
          && st.active_filters == 0 && st.pool_used == 0);
    CHECK(thread_is_runnable(&env, env.threads[2]));
    CHECK(validate_all(&env));
    return true;
}

/* ---- Independent reference model + 3,000-step randomized verification ---- */

#define MODEL_PROCS 6U
#define MODEL_STEPS 3000U
#define MODEL_TRACE_LEN 32U

struct ref_filter {
    uint32_t count;
    struct micros_ipc_filter_element els[MICROS_IPC_FILTER_MAX_ELEMENTS];
};

struct ref_endpoint {
    uint32_t filter_type;
    uint32_t filter_count;
    struct ref_filter filters[MICROS_IPC_FILTER_PER_ENDPOINT_MAX];
    bool alarm_armed;
    uint64_t alarm_deadline;
};

struct ref_state {
    uint32_t pool_used;
    struct ref_endpoint ep[MODEL_PROCS];
};

static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static bool ref_allows(
    const struct ref_state *ref,
    size_t recv_idx,
    micros_endpoint_t src,
    uint32_t type
)
{
    const struct ref_endpoint *e = &ref->ep[recv_idx];

    if (e->filter_count == 0) {
        return true;
    }
    for (uint32_t f = 0; f < e->filter_count; ++f) {
        for (uint32_t i = 0; i < e->filters[f].count; ++i) {
            const struct micros_ipc_filter_element *el = &e->filters[f].els[i];
            bool s_ok = (el->flags & MICROS_IPC_FILTER_MATCH_SOURCE) == 0 || el->source == src;
            bool t_ok = (el->flags & MICROS_IPC_FILTER_MATCH_TYPE) == 0 || el->msg_type == type;

            if (s_ok && t_ok) {
                return e->filter_type == MICROS_IPC_FILTER_TYPE_WHITELIST;
            }
        }
    }
    return e->filter_type == MICROS_IPC_FILTER_TYPE_BLACKLIST;
}

static bool test_random_model(void)
{
    const uint64_t seed = UINT64_C(0x534f4d3234); /* "SOM24" */
    uint64_t rng = seed;
    struct filter_env env;
    struct ref_state ref;
    char trace[MODEL_TRACE_LEN][96];
    size_t trace_pos = 0;
    uint64_t now = 1000U;
    static const uint32_t types[5] = {
        0x10U, 0x20U, 0x30U, MICROS_IPC_TYPE_KERNEL_NOTIFICATION, MICROS_IPC_TYPE_KERNEL_ALARM
    };

    memset(&ref, 0, sizeof(ref));
    memset(trace, 0, sizeof(trace));
    CHECK(env_init(&env, MODEL_PROCS));

    for (size_t step = 0; step < MODEL_STEPS; ++step) {
        uint64_t r = rng_next(&rng);
        uint32_t op = (uint32_t)(r % 11U);
        size_t a = (size_t)((r >> 8) % (MODEL_PROCS - 1U)); /* slots 0..4 have FULL profile */
        size_t b = (size_t)((r >> 16) % (MODEL_PROCS - 1U));
        uint32_t mtype = types[(r >> 24) % 3U]; /* non-kernel user type */
        bool ok = true;

        if (op == 0 || op == 1) {
            /* ADD BLACKLIST (0) or WHITELIST (1) */
            uint32_t ftype = op == 0
                ? MICROS_IPC_FILTER_TYPE_BLACKLIST
                : MICROS_IPC_FILTER_TYPE_WHITELIST;
            size_t n = 1U + (size_t)((r >> 28) % 3U);
            struct micros_ipc_filter_element els[3];

            memset(els, 0, sizeof(els));
            for (size_t i = 0; i < n; ++i) {
                uint64_t er = rng_next(&rng);
                uint32_t fl = 1U + (uint32_t)(er % 3U);

                els[i].flags = fl;
                if ((fl & MICROS_IPC_FILTER_MATCH_SOURCE) != 0) {
                    size_t si = (size_t)((er >> 8) % MODEL_PROCS);
                    els[i].source = (si == MODEL_PROCS - 1U) ? MICROS_ENDPOINT_NONE : env.eps[si];
                }
                if ((fl & MICROS_IPC_FILTER_MATCH_TYPE) != 0) {
                    els[i].msg_type = types[(er >> 16) % 5U];
                }
            }
            snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                     "step=%zu ADD(%u) ep=%zu n=%zu", step, ftype, a, n);
            ++trace_pos;

            enum micros_ipc_error got_err = micros_ipc_filter_add(
                &env.filter_reg, &env.registry, &env.objects, env.eps[a], ftype, els, n
            );
            bool has_recv = env.registry.endpoints[a].receiver_head.generation != 0;
            enum micros_ipc_error exp_err;

            if (has_recv) {
                exp_err = MICROS_IPC_ERROR_STATE;
            } else if (ref.ep[a].filter_count != 0 && ref.ep[a].filter_type != ftype) {
                exp_err = MICROS_IPC_ERROR_STATE;
            } else if (ref.ep[a].filter_count >= MICROS_IPC_FILTER_PER_ENDPOINT_MAX
                       || ref.pool_used >= MICROS_IPC_FILTER_POOL_CAPACITY) {
                exp_err = MICROS_IPC_ERROR_CAPACITY;
            } else {
                exp_err = MICROS_IPC_OK;
                struct ref_filter *rf = &ref.ep[a].filters[ref.ep[a].filter_count++];
                rf->count = (uint32_t)n;
                memcpy(rf->els, els, n * sizeof(els[0]));
                ref.ep[a].filter_type = ftype;
                ++ref.pool_used;
            }
            if (got_err != exp_err) {
                ok = false;
            }
        } else if (op == 2) {
            /* CLEAR */
            size_t cleared = 99;

            snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                     "step=%zu CLEAR ep=%zu", step, a);
            ++trace_pos;
            enum micros_ipc_error got_err = micros_ipc_filter_clear(
                &env.filter_reg, &env.registry, &env.objects, env.eps[a], &cleared
            );
            bool has_recv = env.registry.endpoints[a].receiver_head.generation != 0;

            if (has_recv) {
                if (got_err != MICROS_IPC_ERROR_STATE) {
                    ok = false;
                }
            } else {
                if (got_err != MICROS_IPC_OK || cleared != ref.ep[a].filter_count) {
                    ok = false;
                }
                ref.pool_used -= ref.ep[a].filter_count;
                ref.ep[a].filter_count = 0;
                ref.ep[a].filter_type = MICROS_IPC_FILTER_TYPE_NONE;
            }
        } else if (op == 3) {
            /* SET_ALARM (arm or cancel) */
            uint64_t tmo = ((r >> 28) % 3U == 0) ? 0U : (100U * (1U + ((r >> 32) % 5U)));

            snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                     "step=%zu ALARM ep=%zu tmo=%llu", step, a, (unsigned long long)tmo);
            ++trace_pos;
            if (micros_ipc_filter_set_alarm(
                    &env.filter_reg, &env.registry, &env.objects, env.eps[a], tmo, now
                ) != MICROS_IPC_OK) {
                ok = false;
            } else if (tmo == 0) {
                ref.ep[a].alarm_armed = false;
                ref.ep[a].alarm_deadline = 0;
            } else {
                ref.ep[a].alarm_armed = true;
                ref.ep[a].alarm_deadline = now + (tmo / MICROS_IPC_FILTER_NS_PER_TICK);
            }
        } else if (op == 4) {
            /* ADVANCE CLOCK & CHECK ALARMS */
            now += 2U;
            snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                     "step=%zu TICK now=%llu", step, (unsigned long long)now);
            ++trace_pos;
            size_t exp_fired = 0;

            for (size_t i = 0; i < MODEL_PROCS - 1U; ++i) {
                if (ref.ep[i].alarm_armed && now >= ref.ep[i].alarm_deadline) {
                    ref.ep[i].alarm_armed = false;
                    ref.ep[i].alarm_deadline = 0;
                    ++exp_fired;
                }
            }
            size_t got_fired = micros_ipc_filter_check_alarms(
                &env.filter_reg, &env.registry, &env.objects, now
            );
            if (got_fired != exp_fired) {
                ok = false;
            }
            for (size_t i = 0; i < MODEL_PROCS - 1U; ++i) {
                if (thread_has_staged(&env, env.threads[i])) {
                    consume_staged(&env, env.threads[i], NULL, NULL);
                }
            }
        } else if (op == 5) {
            /* SENDNB a -> b */
            if (thread_is_runnable(&env, env.threads[a]) && a != b) {
                struct micros_ipc_message m = make_msg(mtype, (uint8_t)step);
                bool recv_waiting = env.registry.endpoints[b].receiver_head.generation != 0;
                bool filter_ok = ref_allows(&ref, b, env.eps[a], mtype);
                micros_endpoint_t want_src = env.objects.threads[env.threads[b].slot].ipc_receive_source;
                bool src_ok = recv_waiting && (want_src == MICROS_ENDPOINT_ANY || want_src == env.eps[a]);

                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu SENDNB %zu->%zu type=0x%x", step, a, b, mtype);
                ++trace_pos;
                if (!hold_thread(&env, env.threads[a])) {
                    ok = false;
                } else {
                    enum micros_ipc_error err = micros_ipc_sendnb_with_filter(
                        &env.registry, &env.filter_reg, &env.objects, env.threads[a], env.eps[b], &m
                    );
                    if (src_ok && filter_ok) {
                        if (err != MICROS_IPC_OK || !thread_is_runnable(&env, env.threads[b])) {
                            ok = false;
                        } else {
                            consume_staged(&env, env.threads[b], NULL, NULL);
                        }
                    } else {
                        if (err != MICROS_IPC_ERROR_WOULD_BLOCK) {
                            ok = false;
                        }
                        if (micros_scheduler_commit_ipc_wake(
                                &env.objects, env.threads[a], MICROS_THREAD_RTS_INACTIVE
                            ) != MICROS_KERNEL_OBJECT_OK) {
                            ok = false;
                        }
                    }
                }
            }
        } else if (op == 6) {
            /* Sync SEND a -> b */
            if (thread_is_runnable(&env, env.threads[a]) && a != b) {
                struct micros_ipc_message m = make_msg(mtype, (uint8_t)step);

                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu SEND %zu->%zu type=0x%x", step, a, b, mtype);
                ++trace_pos;
                if (!hold_thread(&env, env.threads[a])) {
                    ok = false;
                } else {
                    enum micros_ipc_error err = micros_ipc_send_with_filter(
                        &env.registry, &env.filter_reg, &env.objects, env.threads[a], env.eps[b], &m
                    );
                    if (err == MICROS_IPC_ERROR_DEADLOCK) {
                        if (micros_scheduler_commit_ipc_wake(
                                &env.objects, env.threads[a], MICROS_THREAD_RTS_INACTIVE
                            ) != MICROS_KERNEL_OBJECT_OK) {
                            ok = false;
                        }
                    } else if (err != MICROS_IPC_OK) {
                        ok = false;
                    } else if (thread_has_staged(&env, env.threads[b])) {
                        consume_staged(&env, env.threads[b], NULL, NULL);
                    }
                }
            }
        } else if (op == 7) {
            /* SENDA a -> b */
            if (thread_is_runnable(&env, env.threads[a])) {
                struct micros_ipc_async_entry e;
                size_t acc = 0;

                memset(&e, 0, sizeof(e));
                e.destination = env.eps[b];
                e.flags = MICROS_IPC_ASYNC_FLAG_VALID;
                e.message = make_msg(mtype, (uint8_t)step);
                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu SENDA %zu->%zu type=0x%x", step, a, b, mtype);
                ++trace_pos;
                if (micros_ipc_senda_batch_with_filter(
                        &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
                        env.threads[a], &e, 1, &acc
                    ) != MICROS_IPC_OK) {
                    ok = false;
                } else if (thread_has_staged(&env, env.threads[b])) {
                    consume_staged(&env, env.threads[b], NULL, NULL);
                }
            }
        } else if (op == 8) {
            /* NOTIFY a -> b */
            if (thread_is_runnable(&env, env.threads[a]) && a != b) {
                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu NOTIFY %zu->%zu", step, a, b);
                ++trace_pos;
                if (!hold_thread(&env, env.threads[a])) {
                    ok = false;
                } else if (micros_ipc_notify_with_filter(
                               &env.registry, &env.filter_reg, &env.objects,
                               env.threads[a], env.eps[b], UINT64_C(1) << (step % 8U)
                           ) != MICROS_IPC_OK) {
                    ok = false;
                } else if (thread_has_staged(&env, env.threads[b])) {
                    consume_staged(&env, env.threads[b], NULL, NULL);
                }
            }
        } else if (op == 9) {
            /* RECEIVE on a (ANY or specific source b) */
            if (thread_is_runnable(&env, env.threads[a])) {
                micros_endpoint_t src = ((r >> 28) % 2U == 0 || a == b)
                    ? MICROS_ENDPOINT_ANY : env.eps[b];

                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu RECV ep=%zu src=0x%x", step, a, src);
                ++trace_pos;
                if (!hold_thread(&env, env.threads[a])) {
                    ok = false;
                } else {
                    enum micros_ipc_error err = micros_ipc_receive_with_async_and_filter(
                        &env.registry, &env.async_reg, &env.filter_reg, &env.objects,
                        env.threads[a], src, TEST_RECV_BUF
                    );
                    if (err == MICROS_IPC_ERROR_DEADLOCK) {
                        if (micros_scheduler_commit_ipc_wake(
                                &env.objects, env.threads[a], MICROS_THREAD_RTS_INACTIVE
                            ) != MICROS_KERNEL_OBJECT_OK) {
                            ok = false;
                        }
                    } else if (err != MICROS_IPC_OK) {
                        ok = false;
                    } else if (thread_has_staged(&env, env.threads[a])) {
                        struct micros_ipc_message recvd;

                        consume_staged(&env, env.threads[a], &recvd, NULL);
                        /* Verify every delivered message MUST be allowed by ref filter! */
                        if (!ref_allows(&ref, a, recvd.source, recvd.type)) {
                            ok = false;
                        }
                        for (size_t i = 0; i < MODEL_PROCS - 1U; ++i) {
                            if (thread_has_staged(&env, env.threads[i])) {
                                consume_staged(&env, env.threads[i], NULL, NULL);
                            }
                        }
                    }
                }
            }
        } else {
            /* Periodic close + recreate generation on a */
            if ((step % 50U) == 0 && thread_is_runnable(&env, env.threads[a])) {
                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu CLOSE_RECREATE ep=%zu", step, a);
                ++trace_pos;
                if (!close_and_recreate(&env, a, 1, MODEL_PROCS)) {
                    ok = false;
                } else {
                    ref.pool_used -= ref.ep[a].filter_count;
                    memset(&ref.ep[a], 0, sizeof(ref.ep[a]));
                }
            }
        }

        /* Cross-check filter predicate agreement + status + all 3 validators every step! */
        if (ok) {
            for (size_t i = 0; i < MODEL_PROCS - 1U; ++i) {
                struct micros_ipc_filter_status st;

                if (micros_ipc_filter_status(
                        &env.filter_reg, &env.registry, &env.objects, env.eps[i], &st
                    ) != MICROS_IPC_OK
                    || st.filter_type != ref.ep[i].filter_type
                    || st.active_filters != ref.ep[i].filter_count
                    || st.pool_used != ref.pool_used) {
                    ok = false;
                    break;
                }
                for (size_t t = 0; t < 5U; ++t) {
                    micros_endpoint_t probe_src = (i == 0) ? MICROS_ENDPOINT_NONE : env.eps[0];

                    if (micros_ipc_filter_allows(
                            &env.filter_reg, (uint16_t)i, env.eps[i], probe_src, types[t]
                        ) != ref_allows(&ref, i, probe_src, types[t])) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) {
                    break;
                }
            }
        }
        if (ok && !validate_all(&env)) {
            ok = false;
        }
        if (!ok) {
            fprintf(stderr, "ipc_filter random model FAILED seed=0x%llx step=%zu\n",
                    (unsigned long long)seed, step);
            size_t start = trace_pos > MODEL_TRACE_LEN ? trace_pos - MODEL_TRACE_LEN : 0;
            for (size_t k = start; k < trace_pos; ++k) {
                fprintf(stderr, "  %s\n", trace[k % MODEL_TRACE_LEN]);
            }
            return false;
        }
    }
    return true;
}

int main(void)
{
    if (!test_unit()) {
        fprintf(stderr, "ipc_filter_test: unit tests failed\n");
        return 1;
    }
    if (!test_random_model()) {
        fprintf(stderr, "ipc_filter_test: random model failed\n");
        return 1;
    }
    printf("ipc_filter_test: PASS (unit + %u-step randomized reference model)\n",
           (unsigned)MODEL_STEPS);
    return 0;
}
