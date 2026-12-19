#include "kernel/ipc/ipc_async.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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

struct async_env {
    struct micros_kernel_objects objects;
    struct micros_endpoint_registry registry;
    struct ipc_async_registry async_reg;
    struct micros_hart_handle hart;
    struct micros_process_handle procs[10];
    struct micros_thread_handle threads[10];
    endpoint_t eps[10];
};

static bool setup_slot(struct async_env *env, size_t i, uint8_t pid)
{
    struct micros_user_context ctx;
    uintptr_t root = UINT64_C(0x80400000) + (uintptr_t)(i * 0x10000U);
    uintptr_t stack_bottom = UINT64_C(0x80800000) + (uintptr_t)(i * 0x10000U);

    memset(&ctx, 0, sizeof(ctx));
    ctx.sepc = UINT64_C(0x100000);
    return process_create(&env->objects, &env->procs[i]) == KERNEL_OBJECT_OK
        && process_attach_address_space(&env->objects, env->procs[i], root)
            == KERNEL_OBJECT_OK
        && endpoint_reserve(&env->registry, &env->objects, env->procs[i], &env->eps[i])
            == ENDPOINT_OK
        && endpoint_install_profile(&env->registry, &env->objects, env->procs[i], pid)
            == ENDPOINT_OK
        && endpoint_activate(&env->registry, &env->objects, env->eps[i])
            == ENDPOINT_OK
        && thread_create(&env->objects, env->procs[i], &env->threads[i])
            == KERNEL_OBJECT_OK
        && thread_attach_execution_context(
               &env->objects, env->threads[i],
               stack_bottom, stack_bottom + THREAD_KERNEL_STACK_SIZE, &ctx
           ) == KERNEL_OBJECT_OK
        && thread_scheduler_admit(
               &env->objects, env->hart, env->threads[i],
               SCHEDULER_PRIORITY_DEFAULT_USER, 100, true
           ) == KERNEL_OBJECT_OK;
}

static bool env_init(struct async_env *env, size_t proc_count)
{
    struct micros_privilege_profile profiles[5];

    memset(env, 0, sizeof(*env));
    CHECK(kernel_objects_initialize(&env->objects, 1, 1) == KERNEL_OBJECT_OK);
    CHECK(hart_register(&env->objects, 0, &env->hart) == KERNEL_OBJECT_OK);

    memset(profiles, 0, sizeof(profiles));
    /* Profile 1: FULL (SEND|SENDNB|SENDA|CALL|REPLY|REPLY_RECEIVE|RECEIVE|NOTIFY -> profiles 1,2,3) */
    profiles[0].id = 1;
    strcpy(profiles[0].name, "FULL");
    profiles[0].operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK;
    profiles[0].call_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2) | (UINT32_C(1) << 3);
    profiles[0].send_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2) | (UINT32_C(1) << 3);
    profiles[0].notify_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2) | (UINT32_C(1) << 3);

    /* Profile 2: RECEIVER (RECEIVE|REPLY|REPLY_RECEIVE|SENDNB -> profile 1, NO SENDA) */
    profiles[1].id = 2;
    strcpy(profiles[1].name, "RECV_ONLY");
    profiles[1].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
        | MICROS_PRIVILEGE_OPERATION_REPLY
        | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
        | MICROS_PRIVILEGE_OPERATION_SENDNB;
    profiles[1].send_targets = UINT32_C(1) << 1;

    /* Profile 3: TARGET_B (RECEIVE only, allowed target for FULL) */
    profiles[2].id = 3;
    strcpy(profiles[2].name, "TARGET_B");
    profiles[2].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE;

    /* Profile 4: FORBIDDEN (RECEIVE only, NOT in FULL.send_targets) */
    profiles[3].id = 4;
    strcpy(profiles[3].name, "FORBIDDEN");
    profiles[3].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE;

    CHECK(endpoint_registry_initialize(&env->registry, profiles, 4) == ENDPOINT_OK);
    ipc_async_registry_initialize(&env->async_reg);

    for (size_t i = 0; i < proc_count; ++i) {
        uint8_t pid = (i < 6) ? 1U : (i == 6 ? 2U : (i == 7 ? 3U : 4U));

        CHECK(setup_slot(env, i, pid));
    }
    CHECK(ipc_async_registry_validate(&env->async_reg, &env->registry, &env->objects));
    return true;
}

static bool hold_thread(struct async_env *env, struct micros_thread_handle th)
{
    struct micros_thread *t = &env->objects.threads[th.slot];

    if (t->runtime_flags == 0) {
        return thread_scheduler_hold(&env->objects, th) == KERNEL_OBJECT_OK;
    }
    return t->runtime_flags == THREAD_RTS_INACTIVE;
}

static void consume_staged(struct async_env *env, struct micros_thread_handle th,
                           struct ipc_message *msg_out)
{
    struct micros_thread *t = &env->objects.threads[th.slot];

    if (msg_out != NULL) {
        *msg_out = t->ipc_inbound_message;
    }
    t->ipc_delivery_pending = false;
    t->ipc_receive_buffer = 0;
    t->ipc_staged_result = IPC_OK;
    memset(&t->ipc_inbound_message, 0, sizeof(t->ipc_inbound_message));
}

static struct ipc_message make_msg(uint32_t type, uint8_t tag)
{
    struct ipc_message m;

    memset(&m, 0, sizeof(m));
    m.type = type;
    m.payload[0] = tag;
    m.payload[47] = (uint8_t)(tag ^ 0xa5U);
    return m;
}

static bool test_sendnb_and_senda_unit_contracts(void)
{
    static struct async_env env;
    struct ipc_message msg;
    struct ipc_message got;
    struct ipc_async_entry batch[IPC_ASYNC_BATCH_MAX];
    struct ipc_async_status st;
    size_t accepted = 0;
    size_t canceled = 0;

    /* Indices: 0..5 = FULL, 6 = RECV_ONLY (SENDNB->1 only, no SENDA), 7 = TARGET_B, 8 = FORBIDDEN */
    CHECK(env_init(&env, 9));

    /* 1. Endpoint authorization & SENDNB: WOULD_BLOCK when receiver not waiting;
     * UNAUTHORIZED to FORBIDDEN; OK when waiting */
    CHECK(endpoint_authorize_target(
              &env.registry, &env.objects, env.eps[0], MICROS_PRIVILEGE_OPERATION_SENDNB, env.eps[6]
          ) == ENDPOINT_OK);
    CHECK(endpoint_authorize_target(
              &env.registry, &env.objects, env.eps[0], MICROS_PRIVILEGE_OPERATION_SENDA, env.eps[7]
          ) == ENDPOINT_OK);
    CHECK(endpoint_authorize_target(
              &env.registry, &env.objects, env.eps[0], MICROS_PRIVILEGE_OPERATION_SENDA, env.eps[8]
          ) == ENDPOINT_ERROR_UNAUTHORIZED);
    CHECK(endpoint_authorize_target(
              &env.registry, &env.objects, env.eps[6], MICROS_PRIVILEGE_OPERATION_SENDA, env.eps[0]
          ) == ENDPOINT_ERROR_UNAUTHORIZED);
    msg = make_msg(0x101, 0x11);
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(ipc_sendnb(&env.registry, &env.objects, env.threads[0], env.eps[6], &msg)
          == IPC_ERROR_WOULD_BLOCK);
    CHECK(ipc_sendnb(&env.registry, &env.objects, env.threads[0], env.eps[8], &msg)
          == IPC_ERROR_UNAUTHORIZED);
    {
        struct ipc_message bad = make_msg(IPC_TYPE_KERNEL_MASK | 1U, 0);

        CHECK(ipc_sendnb(&env.registry, &env.objects, env.threads[0], env.eps[6], &bad)
              == IPC_ERROR_ARGUMENT);
    }
    /* Block receiver 6 on RECEIVE(ANY) */
    CHECK(hold_thread(&env, env.threads[6]));
    CHECK(ipc_receive_with_async(
              &env.registry, &env.async_reg, &env.objects,
              env.threads[6], ENDPOINT_ANY, TEST_RECV_BUF
          ) == IPC_OK);
    CHECK(ipc_sendnb(&env.registry, &env.objects, env.threads[0], env.eps[6], &msg)
          == IPC_OK);
    consume_staged(&env, env.threads[6], &got);
    CHECK(got.source == env.eps[0] && got.type == 0x101 && got.reply_token == 0
          && got.payload[0] == 0x11 && got.payload[47] == (0x11 ^ 0xa5U));

    /* 2. SENDA privilege: RECV_ONLY lacks MICROS_PRIVILEGE_OPERATION_SENDA on ALL commands
     * (SUBMIT, STATUS, CANCEL_DEST, and CANCEL for both stale and live foreign handles). */
    memset(batch, 0, sizeof(batch));
    batch[0].destination = env.eps[0];
    batch[0].flags = IPC_ASYNC_FLAG_VALID;
    batch[0].message = make_msg(0x201, 1);
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[6], batch, 1, &accepted
          ) == IPC_ERROR_UNAUTHORIZED);
    CHECK(ipc_async_status(
              &env.async_reg, &env.registry, &env.objects, env.eps[6], &st
          ) == IPC_ERROR_UNAUTHORIZED);
    CHECK(ipc_async_cancel_dest(
              &env.async_reg, &env.registry, &env.objects, env.eps[6],
              ENDPOINT_ANY, &canceled
          ) == IPC_ERROR_UNAUTHORIZED);
    CHECK(ipc_async_cancel(
              &env.async_reg, &env.registry, &env.objects, env.eps[6], UINT64_C(0x100)
          ) == IPC_ERROR_UNAUTHORIZED);

    /* 3. SENDA mixed batch: immediate wake (dest 6 blocked), queued (dest 7), DONT_QUEUE (dest 7),
     * unauthorized (dest 8), skipped (!VALID), bad flags -> all handled in one batch! */
    CHECK(hold_thread(&env, env.threads[6]));
    CHECK(ipc_receive_with_async(
              &env.registry, &env.async_reg, &env.objects,
              env.threads[6], ENDPOINT_ANY, TEST_RECV_BUF
          ) == IPC_OK);

    memset(batch, 0, sizeof(batch));
    batch[0] = (struct ipc_async_entry){
        .destination = env.eps[6],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x300, 0x20),
    };
    batch[1] = (struct ipc_async_entry){
        .destination = env.eps[7],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x301, 0x21),
    };
    batch[2] = (struct ipc_async_entry){
        .destination = env.eps[7],
        .flags = IPC_ASYNC_FLAG_VALID | IPC_ASYNC_FLAG_DONT_QUEUE,
        .message = make_msg(0x302, 0x22),
    };
    batch[3] = (struct ipc_async_entry){
        .destination = env.eps[8],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x303, 0x23),
    };
    batch[4] = (struct ipc_async_entry){
        .destination = env.eps[7],
        .flags = 0, /* skipped */
        .message = make_msg(0x304, 0x24),
    };
    batch[5] = (struct ipc_async_entry){
        .destination = env.eps[7],
        .flags = IPC_ASYNC_FLAG_VALID | IPC_ASYNC_FLAG_QUEUED, /* invalid input flag */
        .message = make_msg(0x305, 0x25),
    };

    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[0], batch, 6, &accepted
          ) == IPC_OK && accepted == 2);
    CHECK((batch[0].flags & IPC_ASYNC_FLAG_DONE) != 0
          && (batch[0].flags & IPC_ASYNC_FLAG_ERROR) == 0
          && batch[0].result == SYSCALL_ABI_OK && batch[0].async_id == 0);
    CHECK((batch[1].flags & IPC_ASYNC_FLAG_QUEUED) != 0
          && batch[1].result == SYSCALL_ABI_OK && batch[1].async_id != 0);
    CHECK((batch[2].flags & (IPC_ASYNC_FLAG_DONE | IPC_ASYNC_FLAG_ERROR))
              == (IPC_ASYNC_FLAG_DONE | IPC_ASYNC_FLAG_ERROR)
          && batch[2].result == SYSCALL_ABI_WOULD_BLOCK);
    CHECK(batch[3].result == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(batch[4].flags == 0);
    CHECK(batch[5].result == SYSCALL_ABI_ARGUMENT
          && (batch[5].flags & IPC_ASYNC_FLAG_QUEUED) == 0
          && (batch[5].flags & (IPC_ASYNC_FLAG_DONE | IPC_ASYNC_FLAG_ERROR))
              == (IPC_ASYNC_FLAG_DONE | IPC_ASYNC_FLAG_ERROR));
    /* RECV_ONLY (lacks SENDA) gets UNAUTHORIZED even for a live foreign async_id */
    CHECK(ipc_async_cancel(
              &env.async_reg, &env.registry, &env.objects, env.eps[6], batch[1].async_id
          ) == IPC_ERROR_UNAUTHORIZED);

    consume_staged(&env, env.threads[6], &got);
    CHECK(got.type == 0x300 && got.payload[0] == 0x20);

    /* 4. Precedence on receiver 7: notification -> sync sender -> async message */
    CHECK(hold_thread(&env, env.threads[1]));
    {
        struct ipc_message sync_msg = make_msg(0x400, 0x40);

        CHECK(ipc_send(&env.registry, &env.objects, env.threads[1], env.eps[7], &sync_msg)
              == IPC_OK);
    }
    CHECK(hold_thread(&env, env.threads[2]));
    CHECK(ipc_notify(&env.registry, &env.objects, env.threads[2], env.eps[7], 0x55)
          == IPC_OK);

    /* First receive gets notification */
    CHECK(hold_thread(&env, env.threads[7]));
    CHECK(ipc_receive_with_async(
              &env.registry, &env.async_reg, &env.objects,
              env.threads[7], ENDPOINT_ANY, TEST_RECV_BUF
          ) == IPC_OK);
    consume_staged(&env, env.threads[7], &got);
    CHECK(got.type == IPC_TYPE_KERNEL_NOTIFICATION && got.source == env.eps[2]);

    /* Second receive gets queued sync sender */
    CHECK(hold_thread(&env, env.threads[7]));
    CHECK(ipc_receive_with_async(
              &env.registry, &env.async_reg, &env.objects,
              env.threads[7], ENDPOINT_ANY, TEST_RECV_BUF
          ) == IPC_OK);
    consume_staged(&env, env.threads[7], &got);
    CHECK(got.type == 0x400 && got.source == env.eps[1]);
    consume_staged(&env, env.threads[1], NULL);

    /* Third receive gets queued async message from batch[1] */
    CHECK(hold_thread(&env, env.threads[7]));
    CHECK(ipc_receive_with_async(
              &env.registry, &env.async_reg, &env.objects,
              env.threads[7], ENDPOINT_ANY, TEST_RECV_BUF
          ) == IPC_OK);
    consume_staged(&env, env.threads[7], &got);
    CHECK(got.type == 0x301 && got.source == env.eps[0] && got.payload[0] == 0x21);

    /* Stale handle of delivered batch[1] cannot be canceled */
    CHECK(ipc_async_cancel(
              &env.async_reg, &env.registry, &env.objects, env.eps[0], batch[1].async_id
          ) == IPC_ERROR_STATE);

    /* 5. Per-dest backpressure (limit 8) + cancel freeing quota + REPLY_RECEIVE popping async */
    for (size_t i = 0; i < IPC_ASYNC_PER_DEST_LIMIT; ++i) {
        batch[i] = (struct ipc_async_entry){
            .destination = env.eps[7],
            .flags = IPC_ASYNC_FLAG_VALID,
            .message = make_msg((uint32_t)(0x500 + i), (uint8_t)i),
        };
    }
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[0],
              batch, IPC_ASYNC_PER_DEST_LIMIT, &accepted
          ) == IPC_OK && accepted == IPC_ASYNC_PER_DEST_LIMIT);

    /* 9th async message to dest 7 hits per-dest CAPACITY backpressure */
    struct ipc_async_entry extra = {
        .destination = env.eps[7],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x599, 0x99),
    };
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[1], &extra, 1, &accepted
          ) == IPC_OK && accepted == 0 && extra.result == SYSCALL_ABI_CAPACITY);

    /* Foreign cancel rejected UNAUTHORIZED; owner cancels slot 3 -> frees space! */
    CHECK(ipc_async_cancel(
              &env.async_reg, &env.registry, &env.objects, env.eps[1], batch[3].async_id
          ) == IPC_ERROR_UNAUTHORIZED);
    CHECK(ipc_async_cancel(
              &env.async_reg, &env.registry, &env.objects, env.eps[0], batch[3].async_id
          ) == IPC_OK);
    extra.flags = IPC_ASYNC_FLAG_VALID;
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[1], &extra, 1, &accepted
          ) == IPC_OK && accepted == 1 && extra.result == SYSCALL_ABI_OK);

    /* Selective source receive on dest 7 pops only sender 1's message! */
    CHECK(hold_thread(&env, env.threads[7]));
    CHECK(ipc_receive_with_async(
              &env.registry, &env.async_reg, &env.objects,
              env.threads[7], env.eps[1], TEST_RECV_BUF
          ) == IPC_OK);
    consume_staged(&env, env.threads[7], &got);
    CHECK(got.source == env.eps[1] && got.type == 0x599 && got.payload[0] == 0x99);

    /* CANCEL_DEST cancels remaining 7 outbound messages from sender 0 to dest 7 */
    CHECK(ipc_async_cancel_dest(
              &env.async_reg, &env.registry, &env.objects, env.eps[0], env.eps[7], &canceled
          ) == IPC_OK && canceled == 7);

    /* 6. REPLY_RECEIVE atomically replies to caller 1 AND pops queued async from sender 2 */
    CHECK(hold_thread(&env, env.threads[1]));
    {
        struct ipc_message req = make_msg(0x600, 0x60);

        CHECK(ipc_call(
                  &env.registry, &env.objects, env.threads[1], env.eps[0], &req, TEST_RECV_BUF
              ) == IPC_OK);
    }
    CHECK(hold_thread(&env, env.threads[0]));
    CHECK(ipc_receive_with_async(
              &env.registry, &env.async_reg, &env.objects,
              env.threads[0], ENDPOINT_ANY, TEST_RECV_BUF
          ) == IPC_OK);
    consume_staged(&env, env.threads[0], &got);
    CHECK(got.type == 0x600 && got.reply_token != 0);
    env.objects.threads[env.threads[1].slot].ipc_reply_phase = IPC_REPLY_PHASE_RETURNED;
    env.objects.threads[env.threads[1].slot].ipc_request_receiver =
        (struct micros_thread_handle){0, 0};
    uint64_t rtok = got.reply_token;

    struct ipc_async_entry rr_async = {
        .destination = env.eps[0],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x601, 0x61),
    };
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[2], &rr_async, 1, &accepted
          ) == IPC_OK && accepted == 1);

    CHECK(hold_thread(&env, env.threads[0]));
    {
        struct ipc_message rep = make_msg(0x602, 0x62);

        CHECK(ipc_reply_receive_with_async(
                  &env.registry, &env.async_reg, &env.objects,
                  env.threads[0], rtok, &rep, ENDPOINT_ANY, TEST_RECV_BUF
              ) == IPC_OK);
    }
    consume_staged(&env, env.threads[1], &got);
    CHECK(got.type == 0x602 && got.payload[0] == 0x62);
    consume_staged(&env, env.threads[0], &got);
    CHECK(got.type == 0x601 && got.source == env.eps[2] && got.payload[0] == 0x61);

    /* 7. Self-send + destination/sender close + generation quarantine */
    struct ipc_async_entry self_e = {
        .destination = env.eps[3],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x700, 0x70),
    };
    struct ipc_async_entry to_close = {
        .destination = env.eps[3],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x701, 0x71),
    };
    struct ipc_async_entry from_close = {
        .destination = env.eps[4],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x702, 0x72),
    };
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[3], &self_e, 1, &accepted
          ) == IPC_OK && accepted == 1);
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[0], &to_close, 1, &accepted
          ) == IPC_OK && accepted == 1);
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[3], &from_close, 1, &accepted
          ) == IPC_OK && accepted == 1);

    /* Force quarantine on one slot */
    env.async_reg.slots[to_close.async_id & 0xffU].generation = UINT32_MAX;

    CHECK(hold_thread(&env, env.threads[3]));
    CHECK(ipc_async_close_endpoint(&env.async_reg, env.eps[3]));
    CHECK(ipc_endpoint_close(&env.registry, &env.objects, env.eps[3]) == IPC_OK);
    CHECK(env.async_reg.slots[to_close.async_id & 0xffU].state == IPC_ASYNC_SLOT_QUARANTINED);
    CHECK(ipc_async_status(
              &env.async_reg, &env.registry, &env.objects, env.eps[0], &st
          ) == IPC_OK
          && st.dead_endpoint_count == 1
          && st.outbound_queued == 0
          && st.pool_used == 0);
    CHECK(ipc_async_status(
              &env.async_reg, &env.registry, &env.objects, env.eps[4], &st
          ) == IPC_OK && st.inbound_queued == 0);
    CHECK(ipc_async_registry_validate(&env.async_reg, &env.registry, &env.objects));
    return true;
}

static bool test_global_pool_backpressure(void)
{
    static struct async_env env;
    struct ipc_async_entry batch[IPC_ASYNC_BATCH_MAX];
    struct ipc_async_status st;
    ipc_async_id_t first_id = 0;
    size_t accepted = 0;

    /* 9 FULL processes (Wait: env_init sets indices 0..5=FULL, so create 9 FULL directly) */
    memset(&env, 0, sizeof(env));
    CHECK(kernel_objects_initialize(&env.objects, 1, 1) == KERNEL_OBJECT_OK);
    CHECK(hart_register(&env.objects, 0, &env.hart) == KERNEL_OBJECT_OK);
    {
        struct micros_privilege_profile p;

        memset(&p, 0, sizeof(p));
        p.id = 1;
        strcpy(p.name, "FULL");
        p.operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK;
        p.send_targets = UINT32_C(1) << 1;
        CHECK(endpoint_registry_initialize(&env.registry, &p, 1) == ENDPOINT_OK);
    }
    ipc_async_registry_initialize(&env.async_reg);
    for (size_t i = 0; i < 9; ++i) {
        CHECK(setup_slot(&env, i, 1U));
    }

    /* Senders 0..7 each queue 8 messages to dest i (8 * 8 = 64 = global POOL_CAPACITY). */
    for (size_t s = 0; s < 8; ++s) {
        for (size_t k = 0; k < IPC_ASYNC_BATCH_MAX; ++k) {
            batch[k] = (struct ipc_async_entry){
                .destination = env.eps[s],
                .flags = IPC_ASYNC_FLAG_VALID,
                .message = make_msg((uint32_t)(0x800 + s * 8 + k), (uint8_t)k),
            };
        }
        CHECK(ipc_senda_batch(
                  &env.registry, &env.async_reg, &env.objects, env.threads[s],
                  batch, IPC_ASYNC_BATCH_MAX, &accepted
              ) == IPC_OK && accepted == IPC_ASYNC_BATCH_MAX);
        if (s == 0) {
            first_id = batch[0].async_id;
        }
    }

    /* Sender 8 -> Dest 8 has 0 outbound and 0 inbound, yet hits GLOBAL 64-slot CAPACITY! */
    struct ipc_async_entry overflow = {
        .destination = env.eps[8],
        .flags = IPC_ASYNC_FLAG_VALID,
        .message = make_msg(0x8ff, 0xff),
    };
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[8],
              &overflow, 1, &accepted
          ) == IPC_OK
          && accepted == 0
          && overflow.result == SYSCALL_ABI_CAPACITY);
    CHECK(ipc_async_status(
              &env.async_reg, &env.registry, &env.objects, env.eps[8], &st
          ) == IPC_OK && st.pool_used == IPC_ASYNC_POOL_CAPACITY);

    /* Canceling 1 slot on sender 0 immediately frees global pool capacity for sender 8! */
    CHECK(ipc_async_cancel(
              &env.async_reg, &env.registry, &env.objects, env.eps[0], first_id
          ) == IPC_OK);
    overflow.flags = IPC_ASYNC_FLAG_VALID;
    CHECK(ipc_senda_batch(
              &env.registry, &env.async_reg, &env.objects, env.threads[8],
              &overflow, 1, &accepted
          ) == IPC_OK
          && accepted == 1
          && overflow.result == SYSCALL_ABI_OK);
    CHECK(ipc_async_registry_validate(&env.async_reg, &env.registry, &env.objects));
    return true;
}

static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * UINT64_C(2685821657736338717);
}

struct ref_async_msg {
    ipc_async_id_t id;
    size_t sender;
    size_t dest;
    uint32_t type;
    uint8_t tag;
};

struct ref_async_model {
    struct ref_async_msg q[IPC_ASYNC_POOL_CAPACITY];
    size_t q_len;
    bool receiver_waiting[6];
    size_t receiver_filter[6]; /* 6 = ANY */
    uint32_t delivered[6];
    uint32_t canceled[6];
    uint32_t dead_drops[6];
};

struct async_trace {
    unsigned step;
    unsigned op;
    size_t a;
    size_t b;
    uint32_t tag;
};

static size_t ref_count_sender(const struct ref_async_model *m, size_t s)
{
    size_t n = 0;

    for (size_t i = 0; i < m->q_len; ++i) {
        if (m->q[i].sender == s) {
            ++n;
        }
    }
    return n;
}

static size_t ref_count_dest(const struct ref_async_model *m, size_t d)
{
    size_t n = 0;

    for (size_t i = 0; i < m->q_len; ++i) {
        if (m->q[i].dest == d) {
            ++n;
        }
    }
    return n;
}

static void ref_remove_at(struct ref_async_model *m, size_t idx)
{
    for (size_t i = idx; i + 1 < m->q_len; ++i) {
        m->q[i] = m->q[i + 1];
    }
    --m->q_len;
}

static void dump_async_trace(
    uint64_t seed,
    unsigned step,
    const char *reason,
    const struct async_trace trace[32],
    size_t trace_count
)
{
    size_t start = trace_count > 32 ? trace_count - 32 : 0;

    fprintf(stderr, "ipc_async model mismatch (%s): seed=0x%llx step=%u\n",
            reason, (unsigned long long)seed, step);
    for (size_t i = start; i < trace_count; ++i) {
        const struct async_trace *e = &trace[i % 32];

        fprintf(stderr, "  step=%u op=%u a=%zu b=%zu tag=%u\n",
                e->step, e->op, e->a, e->b, e->tag);
    }
}

static bool test_randomized_async_ipc_model(void)
{
    static struct async_env env;
    struct ref_async_model ref;
    struct async_trace trace[32];
    size_t trace_count = 0;
    const uint64_t seed = UINT64_C(0x53454e4441323036);
    uint64_t rng = seed;
    uint32_t seq = 1;

    memset(&ref, 0, sizeof(ref));
    memset(trace, 0, sizeof(trace));
    /* 6 FULL endpoints (indices 0..5) all mutually authorized */
    CHECK(env_init(&env, 6));

    for (unsigned step = 0; step < 3000; ++step) {
        unsigned op = (unsigned)(rng_next(&rng) % 6U);
        size_t a = (size_t)(rng_next(&rng) % 6U);
        size_t b = (size_t)(rng_next(&rng) % 6U);
        uint32_t tag = seq++;
        const char *fail = NULL;

        if (op == 0 && !ref.receiver_waiting[a]) {
            /* SENDNB a -> b */
            struct ipc_message m = make_msg(0x1000 + tag, (uint8_t)(tag & 0xffU));
            bool match = ref.receiver_waiting[b]
                && (ref.receiver_filter[b] == 6 || ref.receiver_filter[b] == a);
            enum micros_ipc_error exp = match ? IPC_OK : IPC_ERROR_WOULD_BLOCK;
            enum micros_ipc_error act;

            if (!hold_thread(&env, env.threads[a])) {
                fail = "hold sender for sendnb";
            } else {
                act = ipc_sendnb(&env.registry, &env.objects, env.threads[a], env.eps[b], &m);
                if (act != exp) {
                    fail = "sendnb result mismatch";
                } else if (match) {
                    struct ipc_message got;

                    consume_staged(&env, env.threads[b], &got);
                    ref.receiver_waiting[b] = false;
                    if (got.source != env.eps[a] || got.type != m.type
                        || got.payload[0] != m.payload[0]) {
                        fail = "sendnb payload mismatch";
                    }
                } else {
                    /* Restore held thread back to runnable ready queue */
                    if (thread_runtime_flags_unset(
                            &env.objects, env.threads[a], THREAD_RTS_INACTIVE
                        ) != KERNEL_OBJECT_OK) {
                        fail = "rewake after sendnb would_block";
                    }
                }
            }
        } else if (op == 1 && !ref.receiver_waiting[a]) {
            /* SENDA batch of 1..3 entries from a */
            size_t cnt = (size_t)(1U + (rng_next(&rng) % 3U));
            struct ipc_async_entry batch[3];
            size_t dests[3];
            bool dont_q[3];
            size_t exp_acc = 0;
            size_t act_acc = 0;
            int64_t exp_res[3];
            bool exp_queued[3];

            memset(batch, 0, sizeof(batch));
            for (size_t k = 0; k < cnt; ++k) {
                dests[k] = (size_t)(rng_next(&rng) % 6U);
                dont_q[k] = (rng_next(&rng) & 3U) == 0;
                batch[k].destination = env.eps[dests[k]];
                batch[k].flags = IPC_ASYNC_FLAG_VALID
                    | (dont_q[k] ? IPC_ASYNC_FLAG_DONT_QUEUE : 0U);
                batch[k].message = make_msg(0x2000 + tag * 4U + (uint32_t)k,
                                            (uint8_t)((tag + k) & 0xffU));
            }
            if (ipc_senda_batch(
                    &env.registry, &env.async_reg, &env.objects, env.threads[a],
                    batch, cnt, &act_acc
                ) != IPC_OK) {
                fail = "senda_batch returned error";
            } else {
                for (size_t k = 0; k < cnt; ++k) {
                    size_t d = dests[k];
                    bool match = ref.receiver_waiting[d]
                        && (ref.receiver_filter[d] == 6 || ref.receiver_filter[d] == a);

                    exp_queued[k] = false;
                    if (match) {
                        struct ipc_message got;

                        exp_res[k] = SYSCALL_ABI_OK;
                        ++exp_acc;
                        ++ref.delivered[a];
                        ref.receiver_waiting[d] = false;
                        consume_staged(&env, env.threads[d], &got);
                        if (got.source != env.eps[a] || got.type != batch[k].message.type) {
                            fail = "senda immediate delivery payload mismatch";
                            break;
                        }
                    } else if (dont_q[k]) {
                        exp_res[k] = SYSCALL_ABI_WOULD_BLOCK;
                    } else if (ref.q_len >= IPC_ASYNC_POOL_CAPACITY
                               || ref_count_sender(&ref, a) >= IPC_ASYNC_PER_SENDER_LIMIT
                               || ref_count_dest(&ref, d) >= IPC_ASYNC_PER_DEST_LIMIT) {
                        exp_res[k] = SYSCALL_ABI_CAPACITY;
                    } else {
                        exp_res[k] = SYSCALL_ABI_OK;
                        exp_queued[k] = true;
                        ++exp_acc;
                        ref.q[ref.q_len++] = (struct ref_async_msg){
                            .id = batch[k].async_id,
                            .sender = a,
                            .dest = d,
                            .type = batch[k].message.type,
                            .tag = batch[k].message.payload[0],
                        };
                    }
                    if (batch[k].result != exp_res[k]
                        || (((batch[k].flags & IPC_ASYNC_FLAG_QUEUED) != 0)
                            != exp_queued[k])) {
                        fail = "senda per-entry result/flag mismatch";
                        break;
                    }
                }
                if (fail == NULL && act_acc != exp_acc) {
                    fail = "senda accepted count mismatch";
                }
            }
        } else if (op == 2 && !ref.receiver_waiting[a]) {
            /* RECEIVE on a (either ANY or specific source b) */
            size_t filt = ((rng_next(&rng) & 1U) == 0) ? 6U : b;
            endpoint_t src_ep = (filt == 6U) ? ENDPOINT_ANY : env.eps[filt];
            size_t found = IPC_ASYNC_POOL_CAPACITY;

            for (size_t i = 0; i < ref.q_len; ++i) {
                if (ref.q[i].dest == a && (filt == 6U || ref.q[i].sender == filt)) {
                    found = i;
                    break;
                }
            }
            if (filt == a && found == IPC_ASYNC_POOL_CAPACITY) {
                /* Skip self-deadlock wait */
            } else if (!hold_thread(&env, env.threads[a])) {
                fail = "hold receiver";
            } else {
                enum micros_ipc_error r = ipc_receive_with_async(
                    &env.registry, &env.async_reg, &env.objects,
                    env.threads[a], src_ep, TEST_RECV_BUF
                );

                if (found < IPC_ASYNC_POOL_CAPACITY) {
                    struct ipc_message got;
                    struct ref_async_msg exp_m = ref.q[found];

                    if (r != IPC_OK) {
                        fail = "receive expected async message";
                    } else {
                        consume_staged(&env, env.threads[a], &got);
                        if (got.source != env.eps[exp_m.sender] || got.type != exp_m.type
                            || got.payload[0] != exp_m.tag) {
                            fail = "receive FIFO async message mismatch";
                        } else {
                            ++ref.delivered[exp_m.sender];
                            ref_remove_at(&ref, found);
                        }
                    }
                } else if (r == IPC_ERROR_DEADLOCK) {
                    if (thread_runtime_flags_unset(
                            &env.objects, env.threads[a], THREAD_RTS_INACTIVE
                        ) != KERNEL_OBJECT_OK) {
                        fail = "rewake after deadlock";
                    }
                } else if (r == IPC_OK) {
                    ref.receiver_waiting[a] = true;
                    ref.receiver_filter[a] = filt;
                } else {
                    fail = "unexpected receive error";
                }
            }
        } else if (op == 3 && ref.q_len > 0) {
            /* CANCEL specific queued handle (by owner or wrong owner) */
            size_t idx = (size_t)(rng_next(&rng) % ref.q_len);
            bool wrong = (rng_next(&rng) & 3U) == 0;
            size_t caller = wrong ? ((ref.q[idx].sender + 1U) % 6U) : ref.q[idx].sender;
            enum micros_ipc_error exp = wrong ? IPC_ERROR_UNAUTHORIZED : IPC_OK;
            enum micros_ipc_error act = ipc_async_cancel(
                &env.async_reg, &env.registry, &env.objects, env.eps[caller], ref.q[idx].id
            );

            if (act != exp) {
                fail = "cancel result mismatch";
            } else if (!wrong) {
                ++ref.canceled[caller];
                ref_remove_at(&ref, idx);
            }
        } else if (op == 4) {
            /* CANCEL_DEST from a to b (or ANY) */
            bool all = (rng_next(&rng) & 1U) == 0;
            endpoint_t dest_ep = all ? ENDPOINT_ANY : env.eps[b];
            size_t exp_c = 0;
            size_t act_c = 0;

            for (size_t i = 0; i < ref.q_len; ) {
                if (ref.q[i].sender == a && (all || ref.q[i].dest == b)) {
                    ++exp_c;
                    ++ref.canceled[a];
                    ref_remove_at(&ref, i);
                } else {
                    ++i;
                }
            }
            if (ipc_async_cancel_dest(
                    &env.async_reg, &env.registry, &env.objects, env.eps[a], dest_ep, &act_c
                ) != IPC_OK || act_c != exp_c) {
                fail = "cancel_dest count mismatch";
            }
        } else if (op == 5 && !ref.receiver_waiting[a]) {
            /* Close and recreate endpoint a (tests both inbound & outbound teardown!) */
            bool someone_waiting_on_a = false;

            for (size_t i = 0; i < 6; ++i) {
                if (ref.receiver_waiting[i] && ref.receiver_filter[i] == a) {
                    someone_waiting_on_a = true;
                }
            }
            if (!someone_waiting_on_a) {
                if (!hold_thread(&env, env.threads[a])
                    || !ipc_async_close_endpoint(&env.async_reg, env.eps[a])
                    || ipc_endpoint_close(&env.registry, &env.objects, env.eps[a])
                        != IPC_OK) {
                    fail = "close endpoint failed";
                } else {
                    /* Destroy old thread/process and recreate at slot a with new generation */
                    uintptr_t root = UINT64_C(0x80400000) + (uintptr_t)(a * 0x10000U);

                    if (thread_scheduler_remove(&env.objects, env.threads[a])
                            != KERNEL_OBJECT_OK
                        || thread_detach_execution_context(&env.objects, env.threads[a])
                            != KERNEL_OBJECT_OK
                        || thread_release(&env.objects, env.threads[a])
                            != KERNEL_OBJECT_OK
                        || process_detach_address_space(&env.objects, env.procs[a], root)
                            != KERNEL_OBJECT_OK
                        || process_release(&env.objects, env.procs[a])
                            != KERNEL_OBJECT_OK
                        || !setup_slot(&env, a, 1U)) {
                        fail = "recreate endpoint failed";
                    } else {
                        for (size_t i = 0; i < ref.q_len; ) {
                            if (ref.q[i].dest == a) {
                                if (ref.q[i].sender != a) {
                                    ++ref.dead_drops[ref.q[i].sender];
                                }
                                ref_remove_at(&ref, i);
                            } else if (ref.q[i].sender == a) {
                                ref_remove_at(&ref, i);
                            } else {
                                ++i;
                            }
                        }
                        ref.delivered[a] = 0;
                        ref.canceled[a] = 0;
                        ref.dead_drops[a] = 0;
                    }
                }
            }
        }

        trace[trace_count % 32] = (struct async_trace){
            .step = step, .op = op, .a = a, .b = b, .tag = tag,
        };
        ++trace_count;

        if (fail == NULL) {
            if (!ipc_async_registry_validate(&env.async_reg, &env.registry, &env.objects)
                || endpoint_registry_validate_objects(&env.registry, &env.objects)
                    != ENDPOINT_OK) {
                fail = "validator failed";
            }
            for (size_t p = 0; fail == NULL && p < 6; ++p) {
                struct ipc_async_status st;

                if (ipc_async_status(
                        &env.async_reg, &env.registry, &env.objects, env.eps[p], &st
                    ) != IPC_OK
                    || st.outbound_queued != ref_count_sender(&ref, p)
                    || st.inbound_queued != ref_count_dest(&ref, p)
                    || st.pool_used != ref.q_len
                    || st.delivered_count != ref.delivered[p]
                    || st.canceled_count != ref.canceled[p]
                    || st.dead_endpoint_count != ref.dead_drops[p]) {
                    fail = "status mismatch vs reference";
                }
            }
        }
        if (fail != NULL) {
            dump_async_trace(seed, step, fail, trace, trace_count);
            return false;
        }
    }

    /* Final drain via CANCEL_DEST(ANY) on all endpoints -> zero active slots */
    for (size_t p = 0; p < 6; ++p) {
        size_t c = 0;

        CHECK(ipc_async_cancel_dest(
                  &env.async_reg, &env.registry, &env.objects,
                  env.eps[p], ENDPOINT_ANY, &c
              ) == IPC_OK);
    }
    CHECK(env.async_reg.active_count == 0
          && ipc_async_registry_validate(&env.async_reg, &env.registry, &env.objects));
    return true;
}

int main(void)
{
    if (!test_sendnb_and_senda_unit_contracts()
        || !test_global_pool_backpressure()
        || !test_randomized_async_ipc_model()) {
        return 1;
    }
    return 0;
}
