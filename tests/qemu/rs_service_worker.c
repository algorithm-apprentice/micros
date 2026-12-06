#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_runtime.h"
#include "micros/ds.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/rs.h"
#include "micros/runtime.h"
#include "tests/qemu/rs_service_protocol.h"

static volatile uint64_t worker_app_data = UINT64_C(0x5253574f524b0001);
static uint8_t worker_ds_key_buf[MICROS_DS_KEY_BUFFER_SIZE];

static void rw_clear(void *dst, size_t len)
{
    uint8_t *b = dst;
    size_t i;

    for (i = 0; i < len; ++i) {
        b[i] = 0;
    }
}

static uint32_t rw_read_u32(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static uint64_t rw_read_u64(const uint8_t *b)
{
    return (uint64_t)rw_read_u32(b) | ((uint64_t)rw_read_u32(b + 4) << 32);
}

static void rw_write_u32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void rw_write_u64(uint8_t *b, uint64_t v)
{
    rw_write_u32(b, (uint32_t)v);
    rw_write_u32(b + 4, (uint32_t)(v >> 32));
}

static bool rw_rs_ready(
    micros_endpoint_t rs_ep,
    uint32_t instance_id,
    uint64_t initial_checkpoint,
    uint64_t *checkpoint_out
)
{
    struct micros_ipc_message msg;

    rw_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_READY;
    rw_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    rw_write_u32(&msg.payload[8], instance_id);
    rw_write_u64(&msg.payload[16], initial_checkpoint);
    if (
        micros_runtime_call(rs_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != rs_ep
        || msg.type != MICROS_RS_MESSAGE_RESULT
        || (int32_t)rw_read_u32(&msg.payload[8]) != MICROS_RS_RESULT_OK
    ) {
        return false;
    }
    *checkpoint_out = rw_read_u64(&msg.payload[24]);
    return true;
}

static bool rw_rs_heartbeat(
    micros_endpoint_t rs_ep,
    uint32_t instance_id,
    uint64_t checkpoint
)
{
    struct micros_ipc_message msg;

    rw_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_HEARTBEAT;
    rw_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    rw_write_u32(&msg.payload[4], MICROS_RS_HEARTBEAT_FLAG_CHECKPOINT);
    rw_write_u32(&msg.payload[8], instance_id);
    rw_write_u64(&msg.payload[16], checkpoint);
    return micros_runtime_call(rs_ep, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_ep
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && (int32_t)rw_read_u32(&msg.payload[8]) == MICROS_RS_RESULT_OK;
}

static bool rw_ds_retrieve_u64(
    micros_endpoint_t ds_ep,
    const char *key,
    size_t key_len,
    int32_t *result_out,
    uint64_t *value_out
)
{
    micros_grant_t kg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    size_t i;
    bool ok;

    rw_clear(worker_ds_key_buf, sizeof(worker_ds_key_buf));
    for (i = 0; i < key_len; ++i) {
        worker_ds_key_buf[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            ds_ep,
            (uintptr_t)worker_ds_key_buf,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &kg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    rw_clear(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_RETRIEVE;
    rw_write_u32(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    rw_write_u32(&msg.payload[8], kg);
    rw_write_u32(&msg.payload[12], (uint32_t)key_len);
    rw_write_u32(&msg.payload[16], MICROS_GRANT_NONE);
    rw_write_u32(&msg.payload[20], 0);
    ok = micros_runtime_call(ds_ep, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == ds_ep
        && msg.type == MICROS_DS_MESSAGE_RESULT
        && rw_read_u32(&msg.payload[0]) == MICROS_DS_PROTOCOL_VERSION
        && rw_read_u32(&msg.payload[4]) == MICROS_DS_MESSAGE_RETRIEVE;
    if (ok) {
        *result_out = (int32_t)rw_read_u32(&msg.payload[8]);
        *value_out = rw_read_u64(&msg.payload[40]);
    }
    if (micros_runtime_grant_revoke(kg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool rw_rs_subscribe_label(
    micros_endpoint_t rs_ep,
    const char *label,
    size_t label_len
)
{
    micros_grant_t lg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    size_t i;
    bool ok;

    rw_clear(worker_ds_key_buf, sizeof(worker_ds_key_buf));
    for (i = 0; i < label_len; ++i) {
        worker_ds_key_buf[i] = (uint8_t)label[i];
    }
    if (
        micros_runtime_grant_create(
            rs_ep,
            (uintptr_t)worker_ds_key_buf,
            label_len,
            MICROS_GRANT_PERMISSION_READ,
            &lg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    rw_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_SUBSCRIBE_DEP;
    rw_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    rw_write_u32(&msg.payload[8], lg);
    rw_write_u32(&msg.payload[12], (uint32_t)label_len);
    ok = micros_runtime_call(rs_ep, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_ep
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && (int32_t)rw_read_u32(&msg.payload[8]) == MICROS_RS_RESULT_OK;
    if (micros_runtime_grant_revoke(lg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool rw_sync_controller(uint32_t msg_type)
{
    struct micros_ipc_message msg;

    rw_clear(&msg, sizeof(msg));
    msg.type = msg_type;
    return micros_runtime_call(micros_application_pm_endpoint, &msg)
            == MICROS_SYSCALL_ABI_OK
        && msg.source == micros_application_pm_endpoint
        && msg.type == MICROS_RS_TEST_MSG_WORKER_GO;
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    struct micros_ipc_message cfg;
    micros_endpoint_t ds_ep;
    micros_endpoint_t rs_ep;
    uint32_t mode;
    uint64_t cp = 0;
    int32_t ds_res = 0;
    uint64_t ds_val = 0;

    (void)argc;
    (void)argv;
    (void)envp;
    if (worker_app_data != UINT64_C(0x5253574f524b0001)) {
        return 99;
    }

    rw_clear(&cfg, sizeof(cfg));
    cfg.type = MICROS_RS_TEST_MSG_WORKER_CONFIG;
    if (
        micros_runtime_call(micros_application_pm_endpoint, &cfg)
            != MICROS_SYSCALL_ABI_OK
        || cfg.source != micros_application_pm_endpoint
        || cfg.type != MICROS_RS_TEST_MSG_WORKER_CONFIG_REPLY
    ) {
        return 98;
    }
    mode = rw_read_u32(&cfg.payload[0]);
    ds_ep = (micros_endpoint_t)rw_read_u32(&cfg.payload[4]);
    rs_ep = (micros_endpoint_t)rw_read_u32(&cfg.payload[8]);

    if (mode == MICROS_RS_TEST_MODE_W1) {
        static const char dep_label[] = "worker";

        if (
            !rw_rs_ready(rs_ep, 1, UINT64_C(0x1111), &cp)
            || cp != UINT64_C(0x1111)
            || !rw_rs_heartbeat(rs_ep, 1, UINT64_C(0x2222))
            || !rw_rs_subscribe_label(rs_ep, dep_label, sizeof(dep_label) - 1)
            || !rw_sync_controller(MICROS_RS_TEST_MSG_WORKER_WAIT_PHASE)
        ) {
            return 91;
        }
        /* Simulated crash exit */
        return 42;
    }
    if (mode == MICROS_RS_TEST_MODE_W2) {
        static const char key[] = "state.worker";

        if (
            !rw_rs_ready(rs_ep, 2, UINT64_C(0x9999), &cp)
            || cp != UINT64_C(0x2222)
            || !rw_ds_retrieve_u64(ds_ep, key, sizeof(key) - 1, &ds_res, &ds_val)
            || ds_res != MICROS_DS_RESULT_OK
            || ds_val != UINT64_C(0x2222)
            || !rw_rs_heartbeat(rs_ep, 2, UINT64_C(0x2223))
            || !rw_sync_controller(MICROS_RS_TEST_MSG_WORKER_WAIT_PHASE)
        ) {
            return 92;
        }
        return 0;
    }
    if (mode == MICROS_RS_TEST_MODE_E1) {
        static const char key[] = "state.ephemeral";

        if (
            !rw_rs_ready(rs_ep, 1, UINT64_C(0xdeadbeef), &cp)
            || cp != UINT64_C(0xdeadbeef)
            /* Verify RS reclaimed squatted DS key via REPLACE_OWNER */
            || !rw_ds_retrieve_u64(ds_ep, key, sizeof(key) - 1, &ds_res, &ds_val)
            || ds_res != MICROS_DS_RESULT_OK
            || ds_val != UINT64_C(0xdeadbeef)
            /* Block inside controller call while RS heartbeat watchdog trips */
            || !rw_sync_controller(MICROS_RS_TEST_MSG_WORKER_WAIT_PHASE)
        ) {
            return 93;
        }
        return 43;
    }
    if (mode == MICROS_RS_TEST_MODE_E2) {
        static const char key[] = "state.ephemeral";

        if (
            !rw_rs_ready(rs_ep, 2, 0, &cp)
            || cp != 0
            || !rw_ds_retrieve_u64(ds_ep, key, sizeof(key) - 1, &ds_res, &ds_val)
            || ds_res != MICROS_DS_RESULT_NOT_FOUND
            || !rw_sync_controller(MICROS_RS_TEST_MSG_WORKER_WAIT_PHASE)
        ) {
            return 94;
        }
        return 44;
    }
    return 97;
}
