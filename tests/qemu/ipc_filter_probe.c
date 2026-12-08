#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/raw_syscall.h"
#include "micros/bootstrap.h"
#include "micros/ipc.h"
#include "micros/ipc_async.h"
#include "micros/ipc_filter.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "tests/qemu/ipc_filter_protocol.h"

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;
volatile struct micros_ipc_filter_test_config micros_ipc_filter_test_config;
static volatile uint64_t ipc_filter_probe_data_magic = UINT64_C(0x46494c5450524f42);

extern void micros_ipc_filter_test_close_peer(uint64_t magic);
extern _Noreturn void micros_ipc_filter_test_report(uint64_t code, uint64_t detail);

static _Noreturn void fail(uint32_t step, uint64_t detail)
{
    micros_ipc_filter_test_report(MICROS_IPC_FILTER_TEST_FAIL_BASE | (uint64_t)step, detail);
}

static void clear_bytes(void *p, size_t n)
{
    uint8_t *b = p;

    for (size_t i = 0; i < n; ++i) {
        b[i] = 0;
    }
}

static struct micros_ipc_message make_msg(uint32_t type, uint8_t tag)
{
    struct micros_ipc_message m;

    clear_bytes(&m, sizeof(m));
    m.type = type;
    m.payload[0] = tag;
    m.payload[47] = (uint8_t)(tag ^ 0x3cU);
    return m;
}

static uint64_t read_u64_le(const uint8_t *b)
{
    uint64_t v = 0;

    for (size_t i = 0; i < 8; ++i) {
        v |= (uint64_t)b[i] << (i * 8);
    }
    return v;
}

static void set_async_entry(
    struct micros_ipc_async_entry *e,
    micros_endpoint_t dest,
    uint32_t flags,
    uint32_t type,
    uint8_t tag
)
{
    clear_bytes(e, sizeof(*e));
    e->destination = dest;
    e->flags = flags;
    e->message = make_msg(type, tag);
}

static _Noreturn void run_unpriv(void)
{
    micros_endpoint_t rs_ep = micros_ipc_filter_test_config.rs_endpoint;
    struct micros_ipc_filter_element el;
    struct micros_ipc_filter_status st;
    struct micros_ipc_message msg;

    clear_bytes(&el, sizeof(el));
    el.flags = MICROS_IPC_FILTER_MATCH_SOURCE;
    el.source = rs_ep;
    clear_bytes(&st, sizeof(st));

    /* All 5 IPC_FILTER commands + receive_timed must return UNAUTHORIZED */
    if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, &el, 1)
            != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_WHITELIST, &el, 1)
            != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || micros_runtime_ipc_filter_clear() != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || micros_runtime_ipc_filter_status(&st) != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || micros_runtime_ipc_filter_set_alarm(UINT64_C(1000000))
            != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || micros_runtime_receive_timed(rs_ep, 0x1000U, true, UINT64_C(1000000), &msg)
            != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        fail(101, 0);
    }

    msg = make_msg(0x1001U, 0x11U);
    if (micros_runtime_send(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(102, 0);
    }
    for (;;) {
        (void)micros_runtime_receive(rs_ep, &msg);
    }
}

static _Noreturn void run_noise(void)
{
    micros_endpoint_t rs_ep = micros_ipc_filter_test_config.rs_endpoint;
    micros_endpoint_t peer_ep = micros_ipc_filter_test_config.peer_endpoint;
    struct micros_ipc_async_entry batch[2];
    struct micros_ipc_message msg;
    struct micros_ipc_message rep;

    /* Phase 2: RS_RECV has blacklisted NOISE entirely! */
    msg = make_msg(0x2001U, 0x21U);
    if (micros_runtime_sendnb(rs_ep, &msg) != MICROS_SYSCALL_ABI_WOULD_BLOCK) {
        fail(201, 0);
    }
    set_async_entry(
        &batch[0], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID | MICROS_IPC_ASYNC_FLAG_DONT_QUEUE,
        0x2001U, 0x21U
    );
    set_async_entry(&batch[1], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x2010U, 0x22U);
    if (micros_runtime_senda(batch, 2) != 1
        || batch[0].result != MICROS_SYSCALL_ABI_WOULD_BLOCK
        || (batch[1].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0) {
        fail(202, (uint64_t)batch[0].result);
    }
    if (micros_runtime_notify(rs_ep, UINT64_C(0x04)) != MICROS_SYSCALL_ABI_OK) {
        fail(203, 0);
    }
    msg = make_msg(0x2020U, 0x23U);
    if (micros_runtime_send(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(204, 0);
    }

    /* Phase 4a: wait for PEER's sync handshake so NOISE floods BEFORE PEER wakes RS_RECV */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(peer_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != peer_ep || msg.type != 0x4001U || msg.reply_token == 0) {
        fail(205, msg.type);
    }
    if (micros_runtime_notify(rs_ep, UINT64_C(0x08)) != MICROS_SYSCALL_ABI_OK) {
        fail(206, 0);
    }
    set_async_entry(&batch[0], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x4005U, 0x45U);
    if (micros_runtime_senda(batch, 1) != 1
        || (batch[0].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0) {
        fail(207, (uint64_t)batch[0].flags);
    }
    rep = make_msg(0x4002U, 0x42U);
    if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
        fail(208, 0);
    }
    /* Sync SEND blocks NOISE on RS_RECV's sender_head (filtered out by RS_RECV's whitelist) */
    msg = make_msg(0x4009U, 0x49U);
    if (micros_runtime_send(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(209, 0);
    }

    /* Phase 4b: RS_RECV is now in timed receive expecting (peer_ep, 0x4099) -> queue async noise */
    set_async_entry(&batch[0], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x4088U, 0x88U);
    if (micros_runtime_senda(batch, 1) != 1
        || (batch[0].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0) {
        fail(210, (uint64_t)batch[0].flags);
    }
    for (;;) {
        (void)micros_runtime_receive(rs_ep, &msg);
    }
}

static _Noreturn void run_peer(void)
{
    micros_endpoint_t rs_ep = micros_ipc_filter_test_config.rs_endpoint;
    micros_endpoint_t noise_ep = micros_ipc_filter_test_config.noise_endpoint;
    struct micros_ipc_async_entry batch[1];
    struct micros_ipc_filter_element el;
    struct micros_ipc_message msg;
    struct micros_ipc_message rep;

    /* Phase 2: (peer_ep, 0x2002) is blacklisted; (peer_ep, 0x2003) is allowed */
    msg = make_msg(0x2002U, 0x31U);
    if (micros_runtime_sendnb(rs_ep, &msg) != MICROS_SYSCALL_ABI_WOULD_BLOCK) {
        fail(301, 0);
    }
    set_async_entry(&batch[0], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x2002U, 0x32U);
    if (micros_runtime_senda(batch, 1) != 1
        || (batch[0].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0) {
        fail(302, (uint64_t)batch[0].flags);
    }
    msg = make_msg(0x2003U, 0x33U);
    if (micros_runtime_sendnb(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(303, 0);
    }

    /* Phase 3: receive CALL(0x3001) from RS_RECV (which holds a strict whitelist) and REPLY 0x3002;
     * then test REPLY_RECEIVE under RS_RECV's whitelist (CALL 0x3005 -> REPLY 0x3006, queue
     * non-whitelisted SENDA 0x3007, then SENDNB 0x3005 to wake RS_RECV's REPLY_RECEIVE!) */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != rs_ep || msg.type != 0x3001U || msg.reply_token == 0) {
        fail(304, msg.type);
    }
    rep = make_msg(0x3002U, 0x34U);
    if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
        fail(305, 0);
    }
    msg = make_msg(0x3005U, 0x35U);
    if (micros_runtime_call(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK || msg.type != 0x3006U) {
        fail(311, msg.type);
    }
    set_async_entry(&batch[0], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x3007U, 0x37U);
    if (micros_runtime_senda(batch, 1) != 1
        || (batch[0].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0) {
        fail(312, (uint64_t)batch[0].flags);
    }
    msg = make_msg(0x3005U, 0x36U);
    if (micros_runtime_sendnb(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(313, 0);
    }

    /* Phase 4a: trigger NOISE flood via CALL, queue wrong-type async 0x4004, then send exact 0x4005 */
    msg = make_msg(0x4001U, 0x41U);
    if (micros_runtime_call(noise_ep, &msg) != MICROS_SYSCALL_ABI_OK || msg.type != 0x4002U) {
        fail(306, msg.type);
    }
    set_async_entry(&batch[0], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x4004U, 0x44U);
    if (micros_runtime_senda(batch, 1) != 1
        || (batch[0].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0) {
        fail(307, (uint64_t)batch[0].flags);
    }
    msg = make_msg(0x4005U, 0x46U);
    if (micros_runtime_sendnb(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(308, 0);
    }

    /* Phase 4b & 5 setup: install 2 blacklist filters + 5s alarm on PEER, send wrong-type 0x4077 */
    clear_bytes(&el, sizeof(el));
    el.flags = MICROS_IPC_FILTER_MATCH_SOURCE;
    el.source = noise_ep;
    if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, &el, 1)
            != MICROS_SYSCALL_ABI_OK
        || micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, &el, 1)
            != MICROS_SYSCALL_ABI_OK
        || micros_runtime_ipc_filter_set_alarm(UINT64_C(5000000000))
            != MICROS_SYSCALL_ABI_OK) {
        fail(309, 0);
    }
    set_async_entry(&batch[0], rs_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x4077U, 0x77U);
    if (micros_runtime_senda(batch, 1) != 1
        || (batch[0].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0) {
        fail(310, (uint64_t)batch[0].flags);
    }
    for (;;) {
        (void)micros_runtime_receive(rs_ep, &msg);
    }
}

static _Noreturn void run_rs(void)
{
    micros_endpoint_t peer_ep = micros_ipc_filter_test_config.peer_endpoint;
    micros_endpoint_t noise_ep = micros_ipc_filter_test_config.noise_endpoint;
    micros_endpoint_t unpriv_ep = micros_ipc_filter_test_config.unpriv_endpoint;
    struct micros_ipc_filter_element els[2];
    struct micros_ipc_filter_status st;
    struct micros_ipc_message msg;

    /* Phase 1: argument, alignment, Sv39 memory-fault, mixed-mode STATE, and capacity checks */
    clear_bytes(els, sizeof(els));
    els[0].flags = MICROS_IPC_FILTER_MATCH_SOURCE;
    els[0].source = MICROS_ENDPOINT_ANY;
    if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1)
            != MICROS_SYSCALL_ABI_ARGUMENT) {
        fail(1, 0);
    }
    if (micros_runtime_raw_syscall(
            MICROS_IPC_FILTER_ADD_BLACKLIST, UINT64_C(0x100001), 1, 0, 0, 0, 0,
            MICROS_SYSCALL_ABI_IPC_FILTER
        ) != MICROS_SYSCALL_ABI_ARGUMENT
        || micros_runtime_raw_syscall(
            MICROS_IPC_FILTER_ADD_BLACKLIST, UINT64_C(0x100000), 1, 0, 0, 0, 0,
            MICROS_SYSCALL_ABI_IPC_FILTER
        ) != MICROS_SYSCALL_ABI_MEMORY_FAULT
        || micros_runtime_raw_syscall(
            MICROS_IPC_FILTER_STATUS, UINT64_C(0x100002), 0, 0, 0, 0, 0,
            MICROS_SYSCALL_ABI_IPC_FILTER
        ) != MICROS_SYSCALL_ABI_ARGUMENT
        || micros_runtime_raw_syscall(
            MICROS_IPC_FILTER_STATUS, UINT64_C(0x100000), 0, 0, 0, 0, 0,
            MICROS_SYSCALL_ABI_IPC_FILTER
        ) != MICROS_SYSCALL_ABI_MEMORY_FAULT) {
        fail(2, 0);
    }

    els[0].source = noise_ep;
    for (size_t k = 0; k < MICROS_IPC_FILTER_PER_ENDPOINT_MAX; ++k) {
        if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1)
                != MICROS_SYSCALL_ABI_OK) {
            fail(3, k);
        }
    }
    if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1)
            != MICROS_SYSCALL_ABI_CAPACITY
        || micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_WHITELIST, els, 1)
            != MICROS_SYSCALL_ABI_STATE) {
        fail(4, 0);
    }
    clear_bytes(&st, sizeof(st));
    if (micros_runtime_ipc_filter_status(&st) != MICROS_SYSCALL_ABI_OK
        || st.version != MICROS_IPC_FILTER_ABI_VERSION
        || st.filter_type != MICROS_IPC_FILTER_TYPE_BLACKLIST
        || st.active_filters != MICROS_IPC_FILTER_PER_ENDPOINT_MAX
        || st.active_elements != MICROS_IPC_FILTER_PER_ENDPOINT_MAX
        || st.pool_used != MICROS_IPC_FILTER_PER_ENDPOINT_MAX
        || st.pool_capacity != MICROS_IPC_FILTER_POOL_CAPACITY) {
        fail(5, st.active_filters);
    }
    if (micros_runtime_ipc_filter_clear() != (micros_runtime_result_t)MICROS_IPC_FILTER_PER_ENDPOINT_MAX) {
        fail(6, 0);
    }

    /* Wait for UNPRIV to confirm all 5 commands return UNAUTHORIZED */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(unpriv_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != unpriv_ep || msg.type != 0x1001U) {
        fail(7, msg.type);
    }

    /* Phase 2: 2-filter BLACKLIST chain across SEND, SENDNB, SENDA, NOTIFY */
    clear_bytes(els, sizeof(els));
    els[0].flags = MICROS_IPC_FILTER_MATCH_SOURCE;
    els[0].source = noise_ep;
    if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1)
            != MICROS_SYSCALL_ABI_OK) {
        fail(8, 0);
    }
    clear_bytes(els, sizeof(els));
    els[0].flags = MICROS_IPC_FILTER_MATCH_SOURCE | MICROS_IPC_FILTER_MATCH_TYPE;
    els[0].source = peer_ep;
    els[0].msg_type = 0x2002U;
    if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_BLACKLIST, els, 1)
            != MICROS_SYSCALL_ABI_OK) {
        fail(9, 0);
    }

    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != peer_ep || msg.type != 0x2003U || msg.payload[0] != 0x33U) {
        fail(10, msg.type);
    }
    if (micros_runtime_ipc_filter_clear() != 2) {
        fail(11, 0);
    }
    /* Drain preserved messages: NOTIFY(NOISE, 0x04) -> sync SEND(NOISE, 0x2020)
     * -> async SENDA(NOISE, 0x2010) -> async SENDA(PEER, 0x2002) */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != noise_ep || msg.type != MICROS_IPC_TYPE_KERNEL_NOTIFICATION
        || read_u64_le(msg.payload) != UINT64_C(0x04)) {
        fail(12, msg.type);
    }
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != noise_ep || msg.type != 0x2020U) {
        fail(13, msg.type);
    }
    /* Async FIFO order between NOISE(0x2010) and PEER(0x2002) depends on prio-8 order -> check set */
    {
        bool saw_2010 = false;
        bool saw_2002 = false;

        for (size_t k = 0; k < 2; ++k) {
            clear_bytes(&msg, sizeof(msg));
            if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK) {
                fail(14, k);
            }
            if (msg.source == noise_ep && msg.type == 0x2010U) {
                saw_2010 = true;
            } else if (msg.source == peer_ep && msg.type == 0x2002U) {
                saw_2002 = true;
            } else {
                fail(15, msg.type);
            }
        }
        if (!saw_2010 || !saw_2002) {
            fail(16, 0);
        }
    }

    /* Phase 3: WHITELIST + REPLY bypass (CALL to PEER gets reply 0x3002 even though NOT whitelisted) */
    clear_bytes(els, sizeof(els));
    els[0].flags = MICROS_IPC_FILTER_MATCH_SOURCE | MICROS_IPC_FILTER_MATCH_TYPE;
    els[0].source = peer_ep;
    els[0].msg_type = 0x3005U;
    if (micros_runtime_ipc_filter_add(MICROS_IPC_FILTER_TYPE_WHITELIST, els, 1)
            != MICROS_SYSCALL_ABI_OK) {
        fail(17, 0);
    }
    /* receive_timed must reject with STATE while a filter is already installed! */
    if (micros_runtime_receive_timed(peer_ep, 0x3005U, true, UINT64_C(10000000), &msg)
            != MICROS_SYSCALL_ABI_STATE) {
        fail(18, 0);
    }
    msg = make_msg(0x3001U, 0x30U);
    if (micros_runtime_call(peer_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != peer_ep || msg.type != 0x3002U || msg.payload[0] != 0x34U) {
        fail(19, msg.type);
    }
    /* Exercise REPLY_RECEIVE under active whitelist {(peer_ep, 0x3005)}! */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != peer_ep || msg.type != 0x3005U || msg.reply_token == 0) {
        fail(33, msg.type);
    }
    {
        struct micros_ipc_message rep = make_msg(0x3006U, 0x38U);
        struct micros_ipc_message next;

        clear_bytes(&next, sizeof(next));
        if (micros_runtime_reply_receive(msg.reply_token, &rep, MICROS_ENDPOINT_ANY, &next)
                != MICROS_SYSCALL_ABI_OK
            || next.source != peer_ep || next.type != 0x3005U || next.payload[0] != 0x36U) {
            fail(34, next.type);
        }
    }
    if (micros_runtime_ipc_filter_clear() != 1) {
        fail(20, 0);
    }
    /* Drain PEER's filtered async 0x3007 that was skipped during REPLY_RECEIVE */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != peer_ep || msg.type != 0x3007U || msg.payload[0] != 0x37U) {
        fail(35, msg.type);
    }

    /* Phase 4a: RS timed selective receive succeeds before deadline while NOISE floods! */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive_timed(peer_ep, 0x4005U, true, UINT64_C(200000000), &msg)
            != MICROS_SYSCALL_ABI_OK
        || msg.source != peer_ep || msg.type != 0x4005U || msg.payload[0] != 0x46U) {
        fail(21, msg.type);
    }
    clear_bytes(&st, sizeof(st));
    if (micros_runtime_ipc_filter_status(&st) != MICROS_SYSCALL_ABI_OK
        || st.active_filters != 0) {
        fail(22, st.active_filters);
    }
    /* Drain preserved messages: NOTIFY(NOISE, 0x08) -> sync SEND(NOISE, 0x4009)
     * -> async SENDA(NOISE, 0x4005) -> async SENDA(PEER, 0x4004) */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != noise_ep || msg.type != MICROS_IPC_TYPE_KERNEL_NOTIFICATION
        || read_u64_le(msg.payload) != UINT64_C(0x08)) {
        fail(23, msg.type);
    }
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != noise_ep || msg.type != 0x4009U) {
        fail(24, msg.type);
    }
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != noise_ep || msg.type != 0x4005U) {
        fail(25, msg.type);
    }
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != peer_ep || msg.type != 0x4004U) {
        fail(26, msg.type);
    }

    /* Phase 4b: RS timed selective receive expires on REAL hardware timer -> TIMED_OUT! */
    clear_bytes(&msg, sizeof(msg));
    {
        micros_runtime_result_t tr = micros_runtime_receive_timed(
            peer_ep, 0x4099U, true, UINT64_C(30000000), &msg
        );

        if (tr != MICROS_SYSCALL_ABI_TIMED_OUT) {
            fail(27, (uint64_t)tr);
        }
    }
    /* PEER installed 2 filters on itself; RS_RECV has 0 -> pool_used == 2 */
    clear_bytes(&st, sizeof(st));
    if (micros_runtime_ipc_filter_status(&st) != MICROS_SYSCALL_ABI_OK
        || st.active_filters != 0 || st.pool_used != 2) {
        fail(28, st.pool_used);
    }
    /* Drain preserved async messages {0x4088 (NOISE), 0x4077 (PEER)} */
    {
        bool saw_4088 = false;
        bool saw_4077 = false;

        for (size_t k = 0; k < 2; ++k) {
            clear_bytes(&msg, sizeof(msg));
            if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK) {
                fail(29, k);
            }
            if (msg.source == noise_ep && msg.type == 0x4088U) {
                saw_4088 = true;
            } else if (msg.source == peer_ep && msg.type == 0x4077U) {
                saw_4077 = true;
            } else {
                fail(30, msg.type);
            }
        }
        if (!saw_4088 || !saw_4077) {
            fail(31, 0);
        }
    }

    /* Phase 5: Close PEER -> kernel reclaims PEER's 2 filters + 5s armed alarm -> pool_used == 0 */
    micros_ipc_filter_test_close_peer(MICROS_IPC_FILTER_TEST_CLOSE_MAGIC);
    clear_bytes(&st, sizeof(st));
    if (micros_runtime_ipc_filter_status(&st) != MICROS_SYSCALL_ABI_OK
        || st.pool_used != 0) {
        fail(32, st.pool_used);
    }

    micros_ipc_filter_test_report(MICROS_IPC_FILTER_TEST_PASS_MAGIC, 0);
}

void micros_service_main(void);

void micros_service_main(void)
{
    if (ipc_filter_probe_data_magic != UINT64_C(0x46494c5450524f42)
        || micros_bootstrap_service_config.version != 0) {
        fail(998, ipc_filter_probe_data_magic);
    }
    switch (micros_ipc_filter_test_config.role) {
    case MICROS_IPC_FILTER_ACTOR_RS:
        run_rs();
    case MICROS_IPC_FILTER_ACTOR_PEER:
        run_peer();
    case MICROS_IPC_FILTER_ACTOR_NOISE:
        run_noise();
    case MICROS_IPC_FILTER_ACTOR_UNPRIV:
        run_unpriv();
    default:
        fail(999, micros_ipc_filter_test_config.role);
    }
}
