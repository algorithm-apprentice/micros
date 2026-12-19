#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "micros/tty.h"
#include "tests/qemu/irq_routing_protocol.h"

extern void micros_irq_routing_test_report(uint64_t code, uint64_t detail);

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static uint8_t tty_tx_buf[64];
static uint8_t tty_rx_buf[64];
static volatile uint64_t client_data = UINT64_C(0x434c494952510004);

static void clear_bytes(void *dst, size_t n)
{
    uint8_t *p = dst;

    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        dst[i] = src[i];
    }
}

static void write_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void write_u64_le(uint8_t *p, uint64_t v)
{
    for (size_t i = 0; i < 8; ++i) {
        p[i] = (uint8_t)(v >> (i * 8));
    }
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p)
{
    uint64_t v = 0;

    for (size_t i = 0; i < 8; ++i) {
        v |= (uint64_t)p[i] << (i * 8);
    }
    return v;
}

static void fail(uint64_t step, uint64_t detail)
{
    micros_irq_routing_test_report(MICROS_IRQ_TEST_FAIL_BASE + step, detail);
}

static bool send_ready(void)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    write_u32_le(&msg.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[4], MICROS_IRQ_TEST_CLIENT_SERVICE_ID);
    write_u32_le(&msg.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
        == MICROS_SYSCALL_ABI_OK
        && msg.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK;
}

static bool wait_bootstrap_sealed(void)
{
    struct micros_ipc_message msg;
    struct micros_ipc_message ack;

    for (;;) {
        clear_bytes(&msg, sizeof(msg));
        if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK) {
            return false;
        }
        if (msg.type == MICROS_IRQ_MSG_START) {
            clear_bytes(&ack, sizeof(ack));
            ack.type = MICROS_IRQ_MSG_REPLY;
            return micros_runtime_reply(msg.reply_token, &ack) == MICROS_SYSCALL_ABI_OK;
        }
    }
}

static bool rs_set_policy(micros_endpoint_t rs_ep, micros_endpoint_t target, uint32_t mask)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_RS_SET_POLICY;
    write_u32_le(&msg.payload[0], target);
    write_u32_le(&msg.payload[4], mask);
    return micros_runtime_call(rs_ep, &msg) == MICROS_SYSCALL_ABI_OK
        && (int32_t)read_u32_le(&msg.payload[0]) == MICROS_SYSCALL_ABI_OK;
}

static bool rs_query(
    micros_endpoint_t rs_ep,
    uint32_t source,
    struct micros_irq_source_info *info_out
)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_RS_QUERY;
    write_u32_le(&msg.payload[0], source);
    if (micros_runtime_call(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || (int32_t)read_u32_le(&msg.payload[0]) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    copy_bytes((uint8_t *)info_out, &msg.payload[8], sizeof(*info_out));
    return true;
}

static int32_t rs_set_affinity(
    micros_endpoint_t rs_ep,
    uint32_t source,
    uint64_t target_hart
)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_RS_SET_AFFINITY;
    write_u32_le(&msg.payload[0], source);
    write_u64_le(&msg.payload[8], target_hart);
    if (micros_runtime_call(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        return -802;
    }
    return (int32_t)read_u32_le(&msg.payload[0]);
}

static bool rs_get_affinity(
    micros_endpoint_t rs_ep,
    uint32_t source,
    struct micros_irq_affinity_info *info_out
)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_RS_GET_AFFINITY;
    write_u32_le(&msg.payload[0], source);
    if (micros_runtime_call(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || (int32_t)read_u32_le(&msg.payload[0]) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    copy_bytes((uint8_t *)info_out, &msg.payload[8], sizeof(*info_out));
    return true;
}

static int32_t rs_peer_cmd(
    micros_endpoint_t rs_ep,
    uint32_t peer_msg_type,
    uint32_t source,
    uint64_t foreign_hook,
    uint32_t *count_out
)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_RS_FORWARD_PEER;
    write_u32_le(&msg.payload[0], peer_msg_type);
    write_u32_le(&msg.payload[8], source);
    write_u64_le(&msg.payload[16], foreign_hook);
    if (micros_runtime_call(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        return -801;
    }
    if (count_out != NULL) {
        *count_out = read_u32_le(&msg.payload[4]);
    }
    return (int32_t)read_u32_le(&msg.payload[0]);
}

static bool tty_call(
    micros_endpoint_t tty_ep,
    uint32_t type,
    uint64_t request_id,
    micros_grant_t grant,
    uint64_t count,
    int32_t *result_out,
    uint64_t *transferred_out
)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = type;
    write_u32_le(&msg.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    write_u64_le(&msg.payload[8], request_id);
    if (type == MICROS_TTY_MESSAGE_SUBMIT_READ || type == MICROS_TTY_MESSAGE_SUBMIT_WRITE) {
        write_u32_le(&msg.payload[16], grant);
        write_u64_le(&msg.payload[24], 0);
        write_u64_le(&msg.payload[32], count);
    }
    if (micros_runtime_call(tty_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != MICROS_TTY_MESSAGE_RESULT) {
        return false;
    }
    *result_out = (int32_t)read_u32_le(&msg.payload[8]);
    *transferred_out = read_u64_le(&msg.payload[24]);
    return true;
}

static bool tty_collect_loop(
    micros_endpoint_t tty_ep,
    uint64_t request_id,
    uint64_t expected_count
)
{
    for (;;) {
        int32_t rc = 0;
        uint64_t n = 0;
        struct micros_ipc_message notif;

        if (!tty_call(tty_ep, MICROS_TTY_MESSAGE_COLLECT, request_id,
                      MICROS_GRANT_NONE, 0, &rc, &n)) {
            return false;
        }
        if (rc == MICROS_TTY_RESULT_OK) {
            return n == expected_count;
        }
        if (rc != MICROS_TTY_RESULT_PENDING) {
            return false;
        }
        clear_bytes(&notif, sizeof(notif));
        if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &notif) != MICROS_SYSCALL_ABI_OK) {
            return false;
        }
    }
}

static bool verify_uart_coexistence(micros_endpoint_t tty_ep)
{
    static const char prompt[] = "IRQ_COEX_READY\n";
    micros_grant_t tx_grant = MICROS_GRANT_NONE;
    micros_grant_t rx_grant = MICROS_GRANT_NONE;
    int32_t rc = 0;
    uint64_t n = 0;

    copy_bytes(tty_tx_buf, (const uint8_t *)prompt, sizeof(prompt) - 1);
    clear_bytes(tty_rx_buf, sizeof(tty_rx_buf));

    if (micros_runtime_grant_create(
            tty_ep, (uintptr_t)tty_tx_buf, sizeof(prompt) - 1,
            MICROS_GRANT_PERMISSION_READ, &tx_grant
        ) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    if (!tty_call(tty_ep, MICROS_TTY_MESSAGE_SUBMIT_WRITE, 1, tx_grant,
                  sizeof(prompt) - 1, &rc, &n)
        || (rc != MICROS_TTY_RESULT_OK
            && !(rc == MICROS_TTY_RESULT_PENDING
                 && tty_collect_loop(tty_ep, 1, sizeof(prompt) - 1)))) {
        (void)micros_runtime_grant_revoke(tx_grant);
        return false;
    }
    if (micros_runtime_grant_revoke(tx_grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }

    /* QEMU injects "ok\r" upon seeing IRQ_COEX_READY; TTY canonical line gives "ok\n" (3 bytes). */
    if (micros_runtime_grant_create(
            tty_ep, (uintptr_t)tty_rx_buf, sizeof(tty_rx_buf),
            MICROS_GRANT_PERMISSION_WRITE, &rx_grant
        ) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    if (!tty_call(tty_ep, MICROS_TTY_MESSAGE_SUBMIT_READ, 2, rx_grant, 3, &rc, &n)
        || (rc != MICROS_TTY_RESULT_OK
            && !(rc == MICROS_TTY_RESULT_PENDING && tty_collect_loop(tty_ep, 2, 3)))) {
        (void)micros_runtime_grant_revoke(rx_grant);
        return false;
    }
    if (micros_runtime_grant_revoke(rx_grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    return tty_rx_buf[0] == 'o' && tty_rx_buf[1] == 'k' && tty_rx_buf[2] == '\n';
}

static bool wait_for_claim_gen(
    micros_endpoint_t rs_ep,
    uint32_t source,
    uint32_t target_gen,
    struct micros_irq_source_info *info_out
)
{
    for (uint32_t attempt = 0; attempt < 10000; ++attempt) {
        if (!rs_query(rs_ep, source, info_out)) {
            return false;
        }
        if (info_out->claim_generation >= target_gen) {
            return true;
        }
    }
    return false;
}

void micros_service_main(void)
{
    micros_endpoint_t peer_ep;
    micros_endpoint_t tty_ep;
    micros_endpoint_t rs_ep;
    micros_endpoint_t blk_ep;
    struct micros_ipc_message msg;
    struct micros_irq_source_info info;
    uint32_t irq_source = 0;
    micros_irq_hook_t blk_hook = 0;
    int32_t rc = 0;
    uint32_t count = 0;

    if (client_data != UINT64_C(0x434c494952510004) || !send_ready()) {
        fail(1, 0);
    }
    if (!wait_bootstrap_sealed()) {
        fail(2, 0);
    }
    peer_ep = micros_bootstrap_service_config.services[MICROS_IRQ_TEST_PEER_SERVICE_ID - 1].endpoint;
    tty_ep = micros_bootstrap_service_config.services[MICROS_IRQ_TEST_TTY_SERVICE_ID - 1].endpoint;
    rs_ep = micros_bootstrap_service_config.services[MICROS_IRQ_TEST_RS_SERVICE_ID - 1].endpoint;
    blk_ep = micros_bootstrap_service_config.services[MICROS_IRQ_TEST_BLK_SERVICE_ID - 1].endpoint;

    /* Phase 1: BLK identifies VirtIO-blk, discovers PLIC source s, runs negative checks,
     * registers shared hook. */
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_INIT;
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(10, 0);
    }
    rc = (int32_t)read_u32_le(&msg.payload[0]);
    if (rc != 0) {
        fail(11, (uint64_t)(int64_t)rc);
    }
    irq_source = read_u32_le(&msg.payload[4]);
    blk_hook = read_u64_le(&msg.payload[8]);

    /* Phase 2: PEER fails before policy; RS grants policy for source + UART 10;
     * PEER checks TTY reservation, EXCLUSIVE conflict, registers SHARED, fails foreign hook. */
    rc = rs_peer_cmd(rs_ep, MICROS_IRQ_MSG_PEER_PRE_POLICY, irq_source, 0, NULL);
    if (rc != 0) {
        fail(20, (uint64_t)(int64_t)rc);
    }
    if (!rs_set_policy(rs_ep, peer_ep,
                       (UINT32_C(1) << irq_source) | (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE))) {
        fail(21, irq_source);
    }
    rc = rs_peer_cmd(rs_ep, MICROS_IRQ_MSG_PEER_REGISTER, irq_source, blk_hook, NULL);
    if (rc != 0) {
        fail(22, (uint64_t)(int64_t)rc);
    }
    if (!rs_query(rs_ep, irq_source, &info)
        || info.phase != MICROS_IRQ_SOURCE_ARMED
        || info.route_count != 2U
        || info.pending_acks != 0U
        || (info.flags & MICROS_IRQ_INFO_FLAG_PLIC_ENABLED) == 0) {
        fail(23, info.phase);
    }

    /* Phase 3: Real shared hardware PLIC interrupt #1 on LBA 0. */
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_SUBMIT_READ;
    write_u64_le(&msg.payload[0], 0);
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || (int32_t)read_u32_le(&msg.payload[0]) != 0) {
        fail(30, 0);
    }
    if (!wait_for_claim_gen(rs_ep, irq_source, 1U, &info)
        || info.phase != MICROS_IRQ_SOURCE_IN_SERVICE
        || info.route_count != 2U
        || info.pending_acks != 2U
        || info.delivered_count != 2U
        || (info.flags & MICROS_IRQ_INFO_FLAG_PLIC_ENABLED) != 0) {
        fail(31, ((uint64_t)info.phase << 32) | info.pending_acks);
    }
    /* First owner (BLK) drains VirtIO read & reenables -> source STILL IN_SERVICE (1 ack left). */
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_DRAIN_REENABLE;
    write_u64_le(&msg.payload[0], 0);
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(32, 0);
    }
    rc = (int32_t)read_u32_le(&msg.payload[0]);
    if (rc != 0) {
        fail(33, (uint64_t)(int64_t)rc);
    }
    if (!rs_query(rs_ep, irq_source, &info)
        || info.phase != MICROS_IRQ_SOURCE_IN_SERVICE
        || info.pending_acks != 1U) {
        fail(34, ((uint64_t)info.phase << 32) | info.pending_acks);
    }
    /* Second owner (PEER) consumes shared notification & reenables -> PLIC completes + re-arms! */
    rc = rs_peer_cmd(rs_ep, MICROS_IRQ_MSG_PEER_CONSUME_REENABLE, irq_source, 0, &count);
    if (rc != 0 || count != 1U) {
        fail(35, (uint64_t)(int64_t)rc);
    }
    if (!rs_query(rs_ep, irq_source, &info)
        || info.phase != MICROS_IRQ_SOURCE_ARMED
        || info.pending_acks != 0U
        || (info.flags & MICROS_IRQ_INFO_FLAG_PLIC_ENABLED) == 0) {
        fail(36, info.phase);
    }
    /* Verify per-hart PLIC affinity query/set and offline-hart rejection after real claim #1. */
    {
        struct micros_irq_affinity_info aff;

        clear_bytes(&aff, sizeof(aff));
        if (!rs_get_affinity(rs_ep, irq_source, &aff)
            || aff.version != MICROS_IRQ_ABI_VERSION
            || aff.source != irq_source
            || (aff.flags & MICROS_IRQ_AFFINITY_FLAG_CLAIMED) == 0U
            || aff.last_claimed_hart_id != aff.target_hart_id) {
            fail(37, aff.flags);
        }
        if (rs_set_affinity(rs_ep, irq_source, 63U) != MICROS_SYSCALL_ABI_ARGUMENT) {
            fail(38, 63U);
        }
        if (rs_set_affinity(rs_ep, irq_source, aff.target_hart_id) != MICROS_SYSCALL_ABI_OK
            || rs_set_affinity(rs_ep, irq_source, MICROS_IRQ_AFFINITY_AUTO)
                != MICROS_SYSCALL_ABI_OK) {
            fail(39, aff.target_hart_id);
        }
    }

    /* Phase 4: Live UART0 PLIC source 10 coexistence while VirtIO source is ARMED. */
    if (!verify_uart_coexistence(tty_ep)) {
        fail(40, 0);
    }
    if (!rs_query(rs_ep, irq_source, &info)
        || info.phase != MICROS_IRQ_SOURCE_ARMED
        || info.claim_generation != 1U) {
        fail(41, info.claim_generation);
    }

    /* Phase 5: Real shared PLIC interrupt #2 on LBA 1 + mid-service RS policy revocation! */
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_SUBMIT_READ;
    write_u64_le(&msg.payload[0], 1);
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || (int32_t)read_u32_le(&msg.payload[0]) != 0) {
        fail(50, 0);
    }
    if (!wait_for_claim_gen(rs_ep, irq_source, 2U, &info)
        || info.phase != MICROS_IRQ_SOURCE_IN_SERVICE
        || info.pending_acks != 2U) {
        fail(51, info.pending_acks);
    }
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_DRAIN_REENABLE;
    write_u64_le(&msg.payload[0], 1);
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || (int32_t)read_u32_le(&msg.payload[0]) != 0) {
        fail(52, 0);
    }
    /* RS revokes PEER policy mid-service -> releases pending_acks, completes PLIC, re-arms BLK! */
    if (!rs_set_policy(rs_ep, peer_ep, 0)) {
        fail(53, 0);
    }
    if (!rs_query(rs_ep, irq_source, &info)
        || info.phase != MICROS_IRQ_SOURCE_ARMED
        || info.route_count != 1U
        || info.pending_acks != 0U) {
        fail(54, ((uint64_t)info.phase << 32) | info.route_count);
    }
    rc = rs_peer_cmd(rs_ep, MICROS_IRQ_MSG_PEER_VERIFY_REVOKED, irq_source, 0, &count);
    if (rc != 0) {
        fail(55, (uint64_t)(int64_t)rc);
    }

    /* Phase 6: Third real hardware PLIC interrupt post-revocation + clean mask/reenable/unregister */
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_SUBMIT_READ;
    write_u64_le(&msg.payload[0], 0);
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || (int32_t)read_u32_le(&msg.payload[0]) != 0) {
        fail(60, 0);
    }
    if (!wait_for_claim_gen(rs_ep, irq_source, 3U, &info)
        || info.phase != MICROS_IRQ_SOURCE_IN_SERVICE
        || info.route_count != 1U
        || info.pending_acks != 1U) {
        fail(61, info.claim_generation);
    }
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_DRAIN_REENABLE;
    write_u64_le(&msg.payload[0], 0);
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || (int32_t)read_u32_le(&msg.payload[0]) != 0) {
        fail(62, 0);
    }
    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_IRQ_MSG_BLK_TEARDOWN;
    if (micros_runtime_call(blk_ep, &msg) != MICROS_SYSCALL_ABI_OK) {
        fail(63, 0);
    }
    rc = (int32_t)read_u32_le(&msg.payload[0]);
    if (rc != 0) {
        fail(64, (uint64_t)(int64_t)rc);
    }
    if (!rs_query(rs_ep, irq_source, &info)
        || info.phase != MICROS_IRQ_SOURCE_UNROUTED
        || info.route_count != 0U
        || info.pending_acks != 0U
        || info.claim_generation != 3U
        || info.delivered_count != 5U) {
        fail(65, ((uint64_t)info.phase << 32) | info.delivered_count);
    }

    micros_irq_routing_test_report(MICROS_IRQ_TEST_PASS_MAGIC, 0);
}
