#include "micros/bootstrap.h"
#include "micros/ipc.h"
#include "micros/ipc_async.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "tests/qemu/ipc_async_protocol.h"

extern void micros_ipc_async_test_close_ephemeral(uint64_t magic);
extern void micros_ipc_async_test_report(uint64_t code, uint64_t detail);

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;
volatile struct micros_ipc_async_test_config micros_ipc_async_test_config = {
    .role = 0xffffffffU,
};

static void clear_bytes(void *dst, size_t n)
{
    uint8_t *p = dst;

    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

static struct micros_ipc_message make_msg(uint32_t type, uint8_t tag)
{
    struct micros_ipc_message m;

    clear_bytes(&m, sizeof(m));
    m.type = type;
    m.payload[0] = tag;
    m.payload[47] = (uint8_t)(tag ^ 0x5aU);
    return m;
}

static void fail(uint64_t step, uint64_t detail)
{
    micros_ipc_async_test_report(MICROS_IPC_ASYNC_TEST_FAIL_BASE + step, detail);
}

static void run_receiver(void)
{
    micros_endpoint_t sender_ep = micros_ipc_async_test_config.sender_endpoint;
    struct micros_ipc_message msg;
    struct micros_ipc_async_entry bad_batch[1];
    micros_ipc_async_id_t foreign_id = 0;

    /* Phase 1: block in RECEIVE(ANY) for SENDER's immediate SENDNB, then again for
     * SENDER's immediate SENDA wake (verifying priority-7 preemption of priority-8 SENDER!). */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sender_ep || msg.type != 0x101U || msg.reply_token != 0
        || msg.payload[0] != 0x11U || msg.payload[47] != (0x11U ^ 0x5aU)) {
        fail(101, msg.type);
    }
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sender_ep || msg.type != 0x109U || msg.reply_token != 0
        || msg.payload[0] != 0x19U || msg.payload[47] != (0x19U ^ 0x5aU)) {
        fail(111, msg.type);
    }

    /* Call SENDER -> blocks RECEIVER in IPC_SEND (NOT IPC_RECEIVE!) so SENDER tests
     * WOULD_BLOCK, SENDA batch queueing, backpressure, cancel, and notification. */
    msg = make_msg(0x102U, 0x12U);
    if (micros_runtime_call(sender_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sender_ep || msg.type != 0x103U) {
        fail(102, msg.type);
    }
    /* SENDER passed one of its live async_ids in payload[0..7] for foreign-cancel test. */
    for (size_t i = 0; i < 8; ++i) {
        foreign_id |= (uint64_t)msg.payload[i] << (i * 8);
    }

    /* Negative privilege checks from RECV_ONLY (lacks SENDA bit) across ALL 4 SENDA commands */
    clear_bytes(bad_batch, sizeof(bad_batch));
    bad_batch[0].destination = sender_ep;
    bad_batch[0].flags = MICROS_IPC_ASYNC_FLAG_VALID;
    bad_batch[0].message = make_msg(0x1ffU, 0);
    {
        struct micros_ipc_async_status bad_st;

        clear_bytes(&bad_st, sizeof(bad_st));
        if (micros_runtime_senda(bad_batch, 1) != MICROS_SYSCALL_ABI_UNAUTHORIZED
            || micros_runtime_senda_status(&bad_st) != MICROS_SYSCALL_ABI_UNAUTHORIZED
            || micros_runtime_senda_cancel_dest(MICROS_ENDPOINT_ANY)
                != MICROS_SYSCALL_ABI_UNAUTHORIZED
            || micros_runtime_senda_cancel(UINT64_C(0x100)) != MICROS_SYSCALL_ABI_UNAUTHORIZED
            || micros_runtime_senda_cancel(foreign_id) != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
            fail(103, foreign_id);
        }
    }

    /* Phase 3 precedence: 1) NOTIFICATION (0x77), 2) async FIFO 0x204, 3) async FIFO 0x299 */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sender_ep
        || msg.type != MICROS_IPC_TYPE_KERNEL_NOTIFICATION
        || msg.payload[0] != 0x77U) {
        fail(105, msg.type);
    }
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sender_ep || msg.type != 0x204U || msg.payload[0] != 0x24U) {
        fail(106, msg.type);
    }
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sender_ep || msg.type != 0x299U || msg.payload[0] != 0x99U) {
        fail(107, msg.type);
    }

    /* Phase 3b: selective RECEIVE(SENDER) skips EPHEMERAL's queued async 0x350 and blocks
     * for SENDER's CALL(0x300); then REPLY_RECEIVE(ANY) atomically replies AND pops 0x350! */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(sender_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sender_ep || msg.type != 0x300U || msg.reply_token == 0) {
        fail(108, msg.type);
    }
    {
        uint64_t rtok = msg.reply_token;
        struct micros_ipc_message rep = make_msg(0x301U, 0x31U);
        struct micros_ipc_message next_msg;

        clear_bytes(&next_msg, sizeof(next_msg));
        if (micros_runtime_reply_receive(rtok, &rep, MICROS_ENDPOINT_ANY, &next_msg)
                != MICROS_SYSCALL_ABI_OK
            || next_msg.source != micros_ipc_async_test_config.ephemeral_endpoint
            || next_msg.type != 0x350U
            || next_msg.payload[0] != 0x50U) {
            fail(109, next_msg.type);
        }
    }

    /* Send Phase 3b completion to SENDER and wait quietly. */
    msg = make_msg(0x399U, 0x39U);
    if (micros_runtime_call(sender_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(110, 0);
    }
    for (;;) {
        clear_bytes(&msg, sizeof(msg));
        (void)micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg);
    }
}

static struct micros_ipc_async_entry sender_batch[MICROS_IPC_ASYNC_BATCH_MAX];

static void set_entry(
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

static void run_sender(void)
{
    micros_endpoint_t recv_ep = micros_ipc_async_test_config.receiver_endpoint;
    micros_endpoint_t forb_ep = micros_ipc_async_test_config.forbidden_endpoint;
    micros_endpoint_t eph_ep = micros_ipc_async_test_config.ephemeral_endpoint;
    struct micros_ipc_message msg;
    struct micros_ipc_async_entry *batch = sender_batch;
    struct micros_ipc_async_status st;
    micros_runtime_result_t r;

    /* Phase 1: negative SENDNB checks + immediate wake delivery to waiting RECEIVER */
    msg = make_msg(0x101U, 0x11U);
    if (micros_runtime_sendnb(forb_ep, &msg) != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        fail(1, 0);
    }
    msg = make_msg(MICROS_IPC_TYPE_KERNEL_MASK | 1U, 0);
    if (micros_runtime_sendnb(recv_ep, &msg) != MICROS_SYSCALL_ABI_ARGUMENT) {
        fail(2, 0);
    }
    if (micros_runtime_sendnb(recv_ep, (const struct micros_ipc_message *)0x1000)
            != MICROS_SYSCALL_ABI_MEMORY_FAULT) {
        fail(3, 0);
    }
    msg = make_msg(0x101U, 0x11U);
    if (micros_runtime_sendnb(recv_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(4, 0);
    }

    /* Phase 1b: SENDA immediate wake + strict priority preemption!
     * RECEIVER (priority 7) blocked again in RECEIVE(ANY); SENDA(0x109) wakes RECEIVER
     * immediately (DONE, OK, async_id == 0) AND preempts priority-8 SENDER so RECEIVER
     * runs and blocks in CALL(SENDER, 0x102) BEFORE SENDER executes the next line! */
    set_entry(&batch[0], recv_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x109U, 0x19U);
    if (micros_runtime_senda(batch, 1) != 1
        || (batch[0].flags & (MICROS_IPC_ASYNC_FLAG_DONE | MICROS_IPC_ASYNC_FLAG_ERROR))
            != MICROS_IPC_ASYNC_FLAG_DONE
        || batch[0].result != MICROS_SYSCALL_ABI_OK
        || batch[0].async_id != MICROS_IPC_ASYNC_ID_NONE) {
        fail(6, (uint64_t)batch[0].flags);
    }

    /* Because RECEIVER preempted us and is now blocked in CALL(SENDER) (NOT RECEIVE!),
     * SENDNB(RECEIVER) must immediately return WOULD_BLOCK! */
    if (micros_runtime_sendnb(recv_ep, &msg) != MICROS_SYSCALL_ABI_WOULD_BLOCK) {
        fail(5, 0);
    }

    /* Phase 2: SENDA MEMORY_FAULT + mixed batch + backpressure CAPACITY + CANCEL + STATUS */
    if (micros_runtime_senda((struct micros_ipc_async_entry *)0x1000, 1)
            != MICROS_SYSCALL_ABI_MEMORY_FAULT) {
        fail(10, 0);
    }
    clear_bytes(sender_batch, sizeof(sender_batch));
    set_entry(&batch[0], recv_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x201U, 0x21U);
    set_entry(&batch[1], recv_ep,
              MICROS_IPC_ASYNC_FLAG_VALID | MICROS_IPC_ASYNC_FLAG_DONT_QUEUE, 0x202U, 0x22U);
    set_entry(&batch[2], forb_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x203U, 0x23U);
    set_entry(&batch[3], recv_ep, 0, 0x200U, 0);
    set_entry(&batch[4], recv_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x204U, 0x24U);
    r = micros_runtime_senda(batch, 5);
    if (r != 2
        || (batch[0].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0 || batch[0].async_id == 0
        || batch[1].result != MICROS_SYSCALL_ABI_WOULD_BLOCK
        || batch[2].result != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || batch[3].flags != 0
        || (batch[4].flags & MICROS_IPC_ASYNC_FLAG_QUEUED) == 0 || batch[4].async_id == 0) {
        fail(11, (uint64_t)r);
    }
    micros_ipc_async_id_t id_0 = batch[0].async_id;
    micros_ipc_async_id_t id_keep_204 = batch[4].async_id;

    /* Fill remaining 6 per-dest slots (total 8 = PER_DEST_LIMIT) */
    micros_ipc_async_id_t fillers[6];
    for (size_t i = 0; i < 6; ++i) {
        set_entry(&batch[i], recv_ep, MICROS_IPC_ASYNC_FLAG_VALID,
                  (uint32_t)(0x210U + i), (uint8_t)i);
    }
    if (micros_runtime_senda(batch, 6) != 6) {
        fail(12, 0);
    }
    for (size_t i = 0; i < 6; ++i) {
        fillers[i] = batch[i].async_id;
    }

    /* 9th entry hits CAPACITY backpressure */
    set_entry(&batch[0], recv_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x299U, 0x99U);
    if (micros_runtime_senda(batch, 1) != 0 || batch[0].result != MICROS_SYSCALL_ABI_CAPACITY) {
        fail(13, (uint64_t)batch[0].result);
    }

    /* Cancel id_0 -> frees quota; double-cancel -> STATE; malformed 0 -> ARGUMENT; retry 0x299 -> OK */
    if (micros_runtime_senda_cancel(id_0) != MICROS_SYSCALL_ABI_OK
        || micros_runtime_senda_cancel(id_0) != MICROS_SYSCALL_ABI_STATE
        || micros_runtime_senda_cancel(MICROS_IPC_ASYNC_ID_NONE) != MICROS_SYSCALL_ABI_ARGUMENT) {
        fail(14, 0);
    }
    batch[0].flags = MICROS_IPC_ASYNC_FLAG_VALID;
    if (micros_runtime_senda(batch, 1) != 1 || batch[0].result != MICROS_SYSCALL_ABI_OK) {
        fail(15, 0);
    }
    if (micros_runtime_senda_status(&st) != MICROS_SYSCALL_ABI_OK
        || st.outbound_queued != 8U || st.pool_used != 8U || st.canceled_count != 1U) {
        fail(16, st.outbound_queued);
    }

    /* Cancel the 6 filler entries so only [0x204, 0x299] remain queued FIFO for RECEIVER. */
    for (size_t i = 0; i < 6; ++i) {
        if (micros_runtime_senda_cancel(fillers[i]) != MICROS_SYSCALL_ABI_OK) {
            fail(17, i);
        }
    }

    /* Phase 3: receive RECEIVER's phase1 CALL, have EPHEMERAL queue 0x350 to RECEIVER,
     * latch NOTIFY(0x77), and reply with id_keep_204! */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(recv_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != 0x102U || msg.reply_token == 0) {
        fail(20, msg.type);
    }
    {
        uint64_t rtok = msg.reply_token;

        msg = make_msg(0x34fU, 0);
        if (micros_runtime_send(eph_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
            fail(200, 0);
        }
        clear_bytes(&msg, sizeof(msg));
        if (micros_runtime_receive(eph_ep, &msg) != MICROS_SYSCALL_ABI_OK
            || msg.type != 0x351U || msg.reply_token == 0) {
            fail(201, msg.type);
        }
        if (micros_runtime_notify(recv_ep, 0x77U) != MICROS_SYSCALL_ABI_OK) {
            fail(21, 0);
        }
        msg = make_msg(0x103U, 0);
        for (size_t i = 0; i < 8; ++i) {
            msg.payload[i] = (uint8_t)(id_keep_204 >> (i * 8));
        }
        if (micros_runtime_reply(rtok, &msg) != MICROS_SYSCALL_ABI_OK) {
            fail(22, 0);
        }
    }

    /* RECEIVER (priority 7) drained NOTIFY(0x77), async 0x204, async 0x299, skipped EPHEMERAL's
     * async 0x350 via selective RECEIVE(SENDER), and is blocked waiting for CALL(0x300). */
    msg = make_msg(0x300U, 0x30U);
    if (micros_runtime_call(recv_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != recv_ep || msg.type != 0x301U || msg.payload[0] != 0x31U) {
        fail(23, msg.type);
    }

    /* Receive RECEIVER's Phase 3b completion CALL (0x399) and reply so RECEIVER idles. */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(recv_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != 0x399U || msg.reply_token == 0) {
        fail(24, msg.type);
    }
    {
        uint64_t rtok = msg.reply_token;

        msg = make_msg(0x39aU, 0);
        if (micros_runtime_reply(rtok, &msg) != MICROS_SYSCALL_ABI_OK) {
            fail(25, 0);
        }
    }

    /* Phase 4: verify non-empty CANCEL_DEST(eph_ep), then queue 2 async messages to EPHEMERAL,
     * trigger kernel endpoint close, verify dead_endpoint_count == 2, pool_used == 0,
     * and DEAD_ENDPOINT on SENDNB/SENDA! */
    set_entry(&batch[0], eph_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x400U, 0x40U);
    set_entry(&batch[1], eph_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x400U, 0x40U);
    if (micros_runtime_senda(batch, 2) != 2
        || micros_runtime_senda_cancel_dest(eph_ep) != 2) {
        fail(29, 0);
    }
    set_entry(&batch[0], eph_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x401U, 0x41U);
    set_entry(&batch[1], eph_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x402U, 0x42U);
    if (micros_runtime_senda(batch, 2) != 2) {
        fail(30, 0);
    }
    micros_ipc_async_test_close_ephemeral(MICROS_IPC_ASYNC_TEST_CLOSE_MAGIC);

    if (micros_runtime_senda_status(&st) != MICROS_SYSCALL_ABI_OK
        || st.outbound_queued != 0U || st.pool_used != 0U || st.dead_endpoint_count != 2U) {
        fail(31, ((uint64_t)st.dead_endpoint_count << 32) | st.pool_used);
    }
    msg = make_msg(0x403U, 0x43U);
    if (micros_runtime_sendnb(eph_ep, &msg) != MICROS_SYSCALL_ABI_DEAD_ENDPOINT) {
        fail(32, 0);
    }
    set_entry(&batch[0], eph_ep, MICROS_IPC_ASYNC_FLAG_VALID, 0x403U, 0x43U);
    if (micros_runtime_senda(batch, 1) != 0
        || batch[0].result != MICROS_SYSCALL_ABI_DEAD_ENDPOINT) {
        fail(33, (uint64_t)batch[0].result);
    }

    /* Also verify CANCEL_DEST(ANY) on empty queue returns 0 */
    if (micros_runtime_senda_cancel_dest(MICROS_ENDPOINT_ANY) != 0) {
        fail(34, 0);
    }

    micros_ipc_async_test_report(MICROS_IPC_ASYNC_TEST_PASS_MAGIC, 0);
}

static void run_ephemeral(void)
{
    micros_endpoint_t sender_ep = micros_ipc_async_test_config.sender_endpoint;
    micros_endpoint_t recv_ep = micros_ipc_async_test_config.receiver_endpoint;
    struct micros_ipc_async_entry e;
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != 0x34fU) {
        fail(201, msg.type);
    }
    clear_bytes(&e, sizeof(e));
    e.destination = recv_ep;
    e.flags = MICROS_IPC_ASYNC_FLAG_VALID;
    e.message = make_msg(0x350U, 0x50U);
    if (micros_runtime_senda(&e, 1) != 1 || e.result != MICROS_SYSCALL_ABI_OK) {
        fail(202, (uint64_t)e.result);
    }
    /* Block cleanly in CALL(SENDER) (IPC_REPLY, NOT IPC_RECEIVE, ipc_delivery_pending == false)
     * so Phase 4 queues both 0x401 and 0x402 into EPHEMERAL and cleanly closes EPHEMERAL! */
    msg = make_msg(0x351U, 0);
    (void)micros_runtime_call(sender_ep, &msg);
    for (;;) {
        clear_bytes(&msg, sizeof(msg));
        (void)micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg);
    }
}

void micros_service_main(void)
{
    (void)micros_bootstrap_service_config.version;
    switch (micros_ipc_async_test_config.role) {
    case MICROS_IPC_ASYNC_ACTOR_SENDER:
        run_sender();
        break;
    case MICROS_IPC_ASYNC_ACTOR_RECEIVER:
        run_receiver();
        break;
    case MICROS_IPC_ASYNC_ACTOR_EPHEMERAL:
        run_ephemeral();
        break;
    case MICROS_IPC_ASYNC_ACTOR_FORBIDDEN:
    default:
        for (;;) {
            struct micros_ipc_message msg;

            clear_bytes(&msg, sizeof(msg));
            (void)micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg);
        }
    }
}
