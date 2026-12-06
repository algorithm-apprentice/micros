#include "lib/runtime/raw_syscall.h"
#include "micros/sched.h"
#include "micros/tty.h"
#include "tests/qemu/ds_service_client.h"
#include "tests/qemu/sched_service_protocol.h"
#include "tests/qemu/tty_output_drain.h"

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static uint8_t tty_buffer[256];
static micros_endpoint_t tty_endpoint;
static micros_endpoint_t sched_endpoint;
static micros_endpoint_t controller_endpoint;
static volatile uint64_t worker_data_magic = UINT64_C(0x534348574f524b01);

static bool tty_call(
    uint32_t type,
    uint64_t request_id,
    micros_grant_t grant,
    uint64_t count,
    enum micros_tty_result *result_out,
    uint64_t *transferred_out
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = type;
    ds_test_write_u32(&msg.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    ds_test_write_u64(&msg.payload[8], request_id);
    if (type == MICROS_TTY_MESSAGE_SUBMIT_WRITE) {
        ds_test_write_u32(&msg.payload[16], grant);
        ds_test_write_u64(&msg.payload[24], 0);
        ds_test_write_u64(&msg.payload[32], count);
    }
    if (
        micros_runtime_call(tty_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != tty_endpoint
        || msg.type != MICROS_TTY_MESSAGE_RESULT
        || ds_test_read_u32(&msg.payload[0]) != MICROS_TTY_PROTOCOL_VERSION
        || ds_test_read_u32(&msg.payload[4]) != type
        || ds_test_read_u64(&msg.payload[16]) != request_id
    ) {
        return false;
    }
    *result_out =
        (enum micros_tty_result)(int32_t)ds_test_read_u32(&msg.payload[8]);
    *transferred_out = ds_test_read_u64(&msg.payload[24]);
    return true;
}

static bool tty_wait_event(uint64_t *events_out)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    if (
        micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg)
            != MICROS_SYSCALL_ABI_OK
        || msg.source != tty_endpoint
        || msg.type != MICROS_IPC_TYPE_KERNEL_NOTIFICATION
        || msg.reply_token != 0
    ) {
        return false;
    }
    *events_out = ds_test_read_u64(&msg.payload[0]);
    return *events_out != 0;
}

static bool write_pass_marker_and_drain(void)
{
    static const uint8_t marker[] = MICROS_SCHED_TEST_PASS;
    size_t len = sizeof(marker) - 1;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_tty_result res;
    uint64_t transferred = 0;
    uint64_t events = 0;
    bool ok;

    ds_test_clear(tty_buffer, sizeof(tty_buffer));
    ds_test_copy(tty_buffer, marker, len);
    if (
        micros_runtime_grant_create(
            tty_endpoint,
            (uintptr_t)tty_buffer,
            sizeof(tty_buffer),
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ok = tty_call(
        MICROS_TTY_MESSAGE_SUBMIT_WRITE,
        1,
        grant,
        len,
        &res,
        &transferred
    ) && res == MICROS_TTY_RESULT_OK && transferred == 0;
    if (ok) {
        for (;;) {
            if (
                !tty_call(
                    MICROS_TTY_MESSAGE_COLLECT,
                    1,
                    MICROS_GRANT_NONE,
                    0,
                    &res,
                    &transferred
                )
            ) {
                ok = false;
                break;
            }
            if (res == MICROS_TTY_RESULT_OK) {
                ok = transferred == len;
                break;
            }
            if (
                res != MICROS_TTY_RESULT_PENDING
                || !tty_wait_event(&events)
                || (events & MICROS_TTY_EVENT_COMPLETION) == 0
            ) {
                ok = false;
                break;
            }
        }
    }
    if (micros_runtime_grant_revoke(grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    if (!ok) {
        return false;
    }
    for (;;) {
        if (
            !tty_call(
                MICROS_TTY_TEST_MESSAGE_DRAIN,
                2,
                MICROS_GRANT_NONE,
                0,
                &res,
                &transferred
            )
        ) {
            return false;
        }
        if (res == MICROS_TTY_RESULT_OK) {
            return true;
        }
        if (res != MICROS_TTY_RESULT_BUSY) {
            return false;
        }
        do {
            if (!tty_wait_event(&events)) {
                return false;
            }
        } while ((events & MICROS_TTY_EVENT_WRITABLE) == 0);
    }
}

static bool query_self(uint8_t *prio_out, uint64_t *nq_out)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_SCHED_MESSAGE_QUERY;
    ds_test_write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    ds_test_write_u32(
        &msg.payload[8],
        micros_bootstrap_service_config.self_endpoint
    );
    if (
        micros_runtime_call(sched_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sched_endpoint
        || msg.type != MICROS_SCHED_MESSAGE_RESULT
        || ds_test_read_u32(&msg.payload[0]) != MICROS_SCHED_PROTOCOL_VERSION
        || ds_test_read_u32(&msg.payload[4]) != MICROS_SCHED_MESSAGE_QUERY
        || (int32_t)ds_test_read_u32(&msg.payload[8]) != MICROS_SCHED_RESULT_OK
    ) {
        return false;
    }
    *prio_out = msg.payload[13];
    *nq_out = ds_test_read_u64(&msg.payload[24]);
    return true;
}

static void burn_cpu_chunk(uint64_t iterations)
{
    volatile uint64_t counter = iterations;

    while (counter != 0) {
        --counter;
    }
}

static bool wait_cmd(uint32_t expected_type, uint64_t *token_out)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    if (
        micros_runtime_receive(controller_endpoint, &msg)
            != MICROS_SYSCALL_ABI_OK
        || msg.source != controller_endpoint
        || msg.type != expected_type
        || msg.reply_token == 0
    ) {
        return false;
    }
    *token_out = msg.reply_token;
    return true;
}

static bool reply_cmd(
    uint64_t token,
    uint32_t type,
    uint64_t arg0,
    uint64_t arg1
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = type;
    ds_test_write_u64(&msg.payload[0], arg0);
    ds_test_write_u64(&msg.payload[8], arg1);
    return micros_runtime_reply(token, &msg) == MICROS_SYSCALL_ABI_OK;
}

void micros_service_main(void)
{
    struct micros_ipc_message msg;
    uint64_t token = 0;
    uint8_t cur_prio = 0;
    uint64_t nq_count = 0;
    size_t rounds;
    bool decayed = false;

    if (
        worker_data_magic != UINT64_C(0x534348574f524b01)
        || micros_bootstrap_service_config.service_id
            != MICROS_SCHED_TEST_WORKER_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            != MICROS_SCHED_TEST_SERVICE_COUNT
        || !ds_test_send_ready(MICROS_SCHED_TEST_WORKER_SERVICE_ID)
    ) {
        __builtin_trap();
    }
    controller_endpoint = micros_bootstrap_service_config
        .services[MICROS_SCHED_TEST_CONTROLLER_SERVICE_ID - 1].endpoint;
    tty_endpoint = micros_bootstrap_service_config
        .services[MICROS_SCHED_TEST_TTY_SERVICE_ID - 1].endpoint;
    sched_endpoint = micros_bootstrap_service_config
        .services[MICROS_SCHED_TEST_SCHED_SERVICE_ID - 1].endpoint;

    /* Step 1: Verify unauthorized kernel SCHED_CONTROL and SCHED START */
    if (!wait_cmd(MICROS_SCHED_TEST_MSG_CMD_AUTH, &token)) {
        __builtin_trap();
    }
    if (
        micros_runtime_raw_syscall(
            MICROS_SCHED_CONTROL_ATTACH,
            8,
            0,
            0,
            0,
            0,
            0,
            MICROS_SYSCALL_ABI_SCHED_CONTROL
        ) != MICROS_SYSCALL_ABI_UNAUTHORIZED
    ) {
        __builtin_trap();
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_SCHED_MESSAGE_START;
    ds_test_write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    ds_test_write_u32(
        &msg.payload[8],
        micros_bootstrap_service_config.self_endpoint
    );
    msg.payload[12] = 6;
    msg.payload[13] = 6;
    ds_test_write_u64(&msg.payload[16], 20000);
    if (
        micros_runtime_call(sched_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sched_endpoint
        || msg.type != MICROS_SCHED_MESSAGE_RESULT
        || (int32_t)ds_test_read_u32(&msg.payload[8])
            != MICROS_SCHED_RESULT_ACCESS
        || !reply_cmd(token, MICROS_SCHED_TEST_MSG_AUTH_OK, 0, 0)
    ) {
        __builtin_trap();
    }

    /* Step 2: Burn CPU under SCHED management until >= 3 NO_QUANTUM decays */
    if (!wait_cmd(MICROS_SCHED_TEST_MSG_CMD_BURN, &token)) {
        __builtin_trap();
    }
    for (rounds = 0; rounds < 20000; ++rounds) {
        burn_cpu_chunk(200000);
        if (!query_self(&cur_prio, &nq_count)) {
            __builtin_trap();
        }
        if (nq_count >= 3 && cur_prio >= 9) {
            decayed = true;
            break;
        }
    }
    if (
        !decayed
        || !reply_cmd(
            token,
            MICROS_SCHED_TEST_MSG_BURN_DONE,
            (uint64_t)cur_prio,
            nq_count
        )
    ) {
        __builtin_trap();
    }

    /* Step 3: After STOP, confirm smooth kernel RR execution */
    if (!wait_cmd(MICROS_SCHED_TEST_MSG_CMD_POST_STOP, &token)) {
        __builtin_trap();
    }
    burn_cpu_chunk(400000);
    if (!reply_cmd(token, MICROS_SCHED_TEST_MSG_POST_STOP_OK, 0, 0)) {
        __builtin_trap();
    }

    /* Step 4: After DETACH fallback, confirm kernel RR execution & emit pass */
    if (!wait_cmd(MICROS_SCHED_TEST_MSG_CMD_FALLBACK, &token)) {
        __builtin_trap();
    }
    burn_cpu_chunk(600000);
    if (
        !write_pass_marker_and_drain()
        || !reply_cmd(token, MICROS_SCHED_TEST_MSG_FALLBACK_OK, 0, 0)
    ) {
        __builtin_trap();
    }

    for (;;) {
        ds_test_clear(&msg, sizeof(msg));
        (void)micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg);
    }
}
