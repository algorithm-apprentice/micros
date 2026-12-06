#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/blk.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/runtime.h"
#include "servers/blk/blk_control.h"
#include "servers/blk/blk_core.h"

#ifndef MICROS_BLK_CONFIGURED_SERVICE_ID
#define MICROS_BLK_CONFIGURED_SERVICE_ID UINT32_C(5)
#endif

#ifndef MICROS_BLK_CONFIGURED_DS_SERVICE_ID
#define MICROS_BLK_CONFIGURED_DS_SERVICE_ID UINT32_C(4)
#endif

#define MICROS_BLK_SERVICE_DATA_MAGIC UINT64_C(0x424c4b5352560001)

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct micros_blk_state blk_state;
static volatile uint64_t blk_service_data = MICROS_BLK_SERVICE_DATA_MAGIC;
static uint8_t blk_ds_key_buffer[MICROS_DS_KEY_BUFFER_SIZE];

static void blk_svc_clear(void *dst, size_t len)
{
    uint8_t *bytes = dst;
    size_t i;

    for (i = 0; i < len; ++i) {
        bytes[i] = 0;
    }
}

static uint32_t blk_svc_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void blk_svc_write_u32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void blk_svc_write_u64_le(uint8_t *b, uint64_t v)
{
    blk_svc_write_u32_le(b, (uint32_t)v);
    blk_svc_write_u32_le(b + 4, (uint32_t)(v >> 32));
}

static bool blk_svc_bytes_zero(const uint8_t *b, size_t len)
{
    size_t i;

    for (i = 0; i < len; ++i) {
        if (b[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool blk_svc_validate_config(void)
{
    size_t i;

    if (
        blk_service_data != MICROS_BLK_SERVICE_DATA_MAGIC
        || micros_bootstrap_service_config.version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_BLK_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.launcher_endpoint == 0
        || micros_bootstrap_service_config.self_endpoint == 0
        || micros_bootstrap_service_config.service_count
            < MICROS_BLK_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            > MICROS_BOOTSTRAP_SERVICE_CAPACITY
    ) {
        return false;
    }
    for (i = 0; i < micros_bootstrap_service_config.service_count; ++i) {
        if (
            micros_bootstrap_service_config.services[i].service_id != i + 1
            || micros_bootstrap_service_config.services[i].endpoint == 0
        ) {
            return false;
        }
    }
    return true;
}

static bool blk_svc_send_ready(void)
{
    struct micros_ipc_message message;

    blk_svc_clear(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    blk_svc_write_u32_le(&message.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    blk_svc_write_u32_le(&message.payload[4], MICROS_BLK_CONFIGURED_SERVICE_ID);
    blk_svc_write_u32_le(&message.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    blk_svc_write_u32_le(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    return micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) == MICROS_SYSCALL_ABI_OK
        && message.source == micros_bootstrap_service_config.launcher_endpoint
        && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && blk_svc_read_u32_le(&message.payload[0])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && blk_svc_read_u32_le(&message.payload[4])
            == MICROS_BLK_CONFIGURED_SERVICE_ID
        && blk_svc_read_u32_le(&message.payload[8])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && blk_svc_read_u32_le(&message.payload[12]) == 0
        && blk_svc_read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && blk_svc_bytes_zero(&message.payload[20], 28);
}

static bool blk_svc_publish_ds(micros_endpoint_t ds_endpoint)
{
    static const char key[] = "service.blk";
    const size_t key_len = sizeof(key) - 1;
    micros_grant_t key_grant = MICROS_GRANT_NONE;
    struct micros_ipc_message message;
    size_t i;
    bool ok;

    if (ds_endpoint == MICROS_ENDPOINT_NONE) {
        return true;
    }
    blk_svc_clear(blk_ds_key_buffer, sizeof(blk_ds_key_buffer));
    for (i = 0; i < key_len; ++i) {
        blk_ds_key_buffer[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            ds_endpoint,
            (uintptr_t)blk_ds_key_buffer,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &key_grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    blk_svc_clear(&message, sizeof(message));
    message.type = MICROS_DS_MESSAGE_PUBLISH;
    blk_svc_write_u32_le(&message.payload[0], MICROS_DS_PROTOCOL_VERSION);
    blk_svc_write_u32_le(
        &message.payload[4],
        MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_OVERWRITE
    );
    blk_svc_write_u32_le(&message.payload[8], MICROS_DS_TYPE_ENDPOINT);
    blk_svc_write_u32_le(&message.payload[12], key_grant);
    blk_svc_write_u32_le(&message.payload[16], (uint32_t)key_len);
    blk_svc_write_u32_le(&message.payload[20], MICROS_GRANT_NONE);
    blk_svc_write_u32_le(&message.payload[24], 0);
    blk_svc_write_u32_le(&message.payload[28], MICROS_ENDPOINT_NONE);
    blk_svc_write_u64_le(
        &message.payload[32],
        (uint64_t)micros_bootstrap_service_config.self_endpoint
    );
    ok = micros_runtime_call(ds_endpoint, &message) == MICROS_SYSCALL_ABI_OK
        && message.source == ds_endpoint
        && message.type == MICROS_DS_MESSAGE_RESULT
        && (int32_t)blk_svc_read_u32_le(&message.payload[8]) == MICROS_DS_RESULT_OK;
    if (micros_runtime_grant_revoke(key_grant) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool blk_backend_copy_from_caller(
    void *context,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *dst,
    size_t length
)
{
    (void)context;
    return micros_runtime_grant_copy_from(
            caller,
            grant,
            0,
            (uintptr_t)dst,
            length
        ) == MICROS_SYSCALL_ABI_OK;
}

static bool blk_backend_copy_to_caller(
    void *context,
    micros_endpoint_t caller,
    micros_grant_t grant,
    const uint8_t *src,
    size_t length
)
{
    (void)context;
    return micros_runtime_grant_copy_to(
            caller,
            grant,
            0,
            (uintptr_t)src,
            length
        ) == MICROS_SYSCALL_ABI_OK;
}

static bool blk_backend_hw_read(
    void *context,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *dst
)
{
    (void)context;
    return micros_blk_control_transfer_syscall(
            MICROS_BLK_TRANSFER_READ,
            lba,
            sector_count,
            dst
        ) == MICROS_SYSCALL_ABI_OK;
}

static bool blk_backend_hw_write(
    void *context,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *src
)
{
    (void)context;
    return micros_blk_control_transfer_syscall(
            MICROS_BLK_TRANSFER_WRITE,
            lba,
            sector_count,
            (void *)(uintptr_t)src
        ) == MICROS_SYSCALL_ABI_OK;
}

static bool blk_backend_hw_flush(void *context)
{
    (void)context;
    return micros_blk_control_flush_syscall() == MICROS_SYSCALL_ABI_OK;
}

void micros_service_main(void)
{
    struct micros_blk_device_info info;
    micros_endpoint_t ds_endpoint = MICROS_ENDPOINT_NONE;
    const struct micros_blk_backend backend = {
        .context = NULL,
        .copy_from_caller = blk_backend_copy_from_caller,
        .copy_to_caller = blk_backend_copy_to_caller,
        .hw_read = blk_backend_hw_read,
        .hw_write = blk_backend_hw_write,
        .hw_flush = blk_backend_hw_flush,
    };
    struct micros_ipc_message request;
    struct micros_ipc_message response;
    bool have_reply = false;
    uint64_t reply_token = 0;

    if (!blk_svc_validate_config()) {
        __builtin_trap();
    }
    blk_svc_clear(&info, sizeof(info));
    if (
        micros_blk_control_identify_syscall(&info) != MICROS_SYSCALL_ABI_OK
        || !micros_blk_state_initialize(&blk_state, &info)
    ) {
        __builtin_trap();
    }
    if (
        MICROS_BLK_CONFIGURED_DS_SERVICE_ID != 0
        && MICROS_BLK_CONFIGURED_DS_SERVICE_ID
            <= micros_bootstrap_service_config.service_count
    ) {
        ds_endpoint = micros_bootstrap_service_config
            .services[MICROS_BLK_CONFIGURED_DS_SERVICE_ID - 1].endpoint;
    }
    if (!blk_svc_publish_ds(ds_endpoint)) {
        __builtin_trap();
    }
    if (!blk_svc_send_ready()) {
        __builtin_trap();
    }

    for (;;) {
        micros_runtime_result_t status;

        blk_svc_clear(&request, sizeof(request));
        if (have_reply) {
            status = micros_runtime_reply_receive(
                reply_token,
                &response,
                MICROS_ENDPOINT_ANY,
                &request
            );
            have_reply = false;
            reply_token = 0;
        } else {
            status = micros_runtime_receive(MICROS_ENDPOINT_ANY, &request);
        }
        if (status != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (
            request.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
            || request.reply_token == 0
        ) {
            continue;
        }
        micros_blk_handle_request(&blk_state, &backend, &request, &response);
        reply_token = request.reply_token;
        have_reply = true;
    }
}
