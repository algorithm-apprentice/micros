#include "tests/qemu/ds_service_client.h"
#include "tests/qemu/ds_service_protocol.h"
#include "tests/qemu/tty_output_drain.h"
#include "micros/tty.h"

extern void micros_ds_service_test_report(uint64_t code, uint64_t detail);

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct ds_test_client controller_client;
static uint8_t tty_buffer[256];
static micros_endpoint_t tty_endpoint;
static micros_endpoint_t subscriber_endpoint;
static volatile uint64_t controller_data_magic = UINT64_C(0x44534354524c0001);

static micros_endpoint_t make_ep(uint16_t slot, uint32_t gen)
{
    return (gen << MICROS_ENDPOINT_SLOT_BITS) | (uint32_t)slot;
}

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
    *result_out = (enum micros_tty_result)(int32_t)ds_test_read_u32(&msg.payload[8]);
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
    static const uint8_t marker[] = MICROS_DS_TEST_PASS;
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
        if (!tty_call(MICROS_TTY_TEST_MESSAGE_DRAIN, 2, MICROS_GRANT_NONE, 0, &res, &transferred)) {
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

static bool wait_sync(uint32_t expected_type, uint64_t *reply_token_out)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    if (
        micros_runtime_receive(subscriber_endpoint, &msg)
            != MICROS_SYSCALL_ABI_OK
        || msg.source != subscriber_endpoint
        || msg.type != expected_type
        || msg.reply_token == 0
    ) {
        return false;
    }
    *reply_token_out = msg.reply_token;
    return true;
}

static bool send_sync_ack(uint64_t reply_token)
{
    struct micros_ipc_message ack;

    ds_test_clear(&ack, sizeof(ack));
    ack.type = MICROS_DS_TEST_SYNC_ACK;
    return micros_runtime_reply(reply_token, &ack) == MICROS_SYSCALL_ABI_OK;
}

void micros_service_main(void)
{
    static const uint8_t blob[] = "ds-blob-v1";
    micros_endpoint_t worker_v1 = make_ep(12, 1);
    micros_endpoint_t worker_v2 = make_ep(12, 2);
    struct ds_test_reply reply;
    uint64_t token = 0;

    if (
        controller_data_magic != UINT64_C(0x44534354524c0001)
        || micros_bootstrap_service_config.service_id
            != MICROS_DS_TEST_CONTROLLER_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            != MICROS_DS_TEST_SERVICE_COUNT
    ) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_CONFIG, 1);
        __builtin_trap();
    }
    tty_endpoint = micros_bootstrap_service_config
        .services[MICROS_DS_TEST_TTY_SERVICE_ID - 1].endpoint;
    controller_client.ds_endpoint = micros_bootstrap_service_config
        .services[MICROS_DS_TEST_DS_SERVICE_ID - 1].endpoint;
    subscriber_endpoint = micros_bootstrap_service_config
        .services[MICROS_DS_TEST_SUBSCRIBER_SERVICE_ID - 1].endpoint;

    if (!ds_test_send_ready(MICROS_DS_TEST_CONTROLLER_SERVICE_ID)) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_READY, 1);
        __builtin_trap();
    }

    /* Phase 1: publish initial entry before subscriber subscribes with INITIAL */
    if (
        !wait_sync(MICROS_DS_TEST_SYNC_PHASE_1, &token)
        || !ds_test_publish(
            &controller_client,
            "service.boot",
            MICROS_DS_TYPE_U32,
            MICROS_DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            77,
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || !send_sync_ack(token)
    ) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_PHASE1, 1);
        __builtin_trap();
    }

    /* Phase 2: publish ENDPOINT, MEM blob, and private U64 secret */
    if (
        !wait_sync(MICROS_DS_TEST_SYNC_PHASE_2, &token)
        || !ds_test_publish(
            &controller_client,
            "service.ramfs",
            MICROS_DS_TYPE_ENDPOINT,
            MICROS_DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            worker_v1,
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || !ds_test_publish(
            &controller_client,
            "service.meta",
            MICROS_DS_TYPE_MEM,
            MICROS_DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            0,
            blob,
            sizeof(blob) - 1,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || !ds_test_publish(
            &controller_client,
            "private.secret",
            MICROS_DS_TYPE_U64,
            0,
            MICROS_ENDPOINT_NONE,
            UINT64_C(0x123456789abcdef0),
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || !send_sync_ack(token)
    ) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_PHASE2, 1);
        __builtin_trap();
    }

    /* Phase 3: atomic REPLACE_OWNER invalidating stale worker_v1 -> worker_v2 */
    if (
        !wait_sync(MICROS_DS_TEST_SYNC_PHASE_3, &token)
        || !ds_test_publish(
            &controller_client,
            "service.worker",
            MICROS_DS_TYPE_ENDPOINT,
            MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_REPLACE_OWNER,
            worker_v2,
            worker_v2,
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || reply.owner != worker_v2
        || !send_sync_ack(token)
    ) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_PHASE3, 1);
        __builtin_trap();
    }

    /* Phase 4: PURGE_OWNER(worker_v2) removing restarted service cleanly */
    if (
        !wait_sync(MICROS_DS_TEST_SYNC_PHASE_4, &token)
        || !ds_test_purge_owner(&controller_client, worker_v2, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != 1
        || !send_sync_ack(token)
    ) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_PHASE4, 1);
        __builtin_trap();
    }

    /* Phase 5: wait for subscriber done, purge controller entries, write TTY pass */
    if (
        !wait_sync(MICROS_DS_TEST_SYNC_DONE, &token)
        || !send_sync_ack(token)
        || !ds_test_purge_owner(
            &controller_client,
            micros_bootstrap_service_config.self_endpoint,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != 4
    ) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_CLEANUP, 1);
        __builtin_trap();
    }
    if (!write_pass_marker_and_drain()) {
        micros_ds_service_test_report(MICROS_DS_TEST_FAILURE_TTY, 1);
        __builtin_trap();
    }
    micros_ds_service_test_report(MICROS_DS_TEST_REPORT_MAGIC, 0);
    __builtin_trap();
}
