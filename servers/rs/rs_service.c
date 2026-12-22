#include "micros/runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/device_control.h"
#include "micros/ds.h"
#include "micros/irq.h"
#include "micros/rs.h"
#include "micros/sched.h"
#include "servers/rs/rs_core.h"

#ifndef MICROS_RS_CONFIGURED_SERVICE_ID
#define MICROS_RS_CONFIGURED_SERVICE_ID UINT32_C(6)
#endif

#ifndef MICROS_RS_CONFIGURED_ADMIN_SERVICE_ID
#define MICROS_RS_CONFIGURED_ADMIN_SERVICE_ID UINT32_C(3)
#endif

#ifndef MICROS_RS_CONFIGURED_DS_SERVICE_ID
#define MICROS_RS_CONFIGURED_DS_SERVICE_ID UINT32_C(4)
#endif

#ifndef MICROS_RS_CONFIGURED_SCHED_SERVICE_ID
#define MICROS_RS_CONFIGURED_SCHED_SERVICE_ID UINT32_C(5)
#endif

#define RS_SERVICE_DATA_MAGIC UINT64_C(0x5253534552564943)

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct rs_state rs_state;
static volatile uint64_t rs_service_data = RS_SERVICE_DATA_MAGIC;
static uint8_t rs_ds_key_buffer[DS_KEY_BUFFER_SIZE];

struct rs_service_env {
    endpoint_t ds_endpoint;
    endpoint_t sched_endpoint;
};

static void rs_svc_clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t i;

    for (i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

static bool rs_svc_bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t i;

    for (i = 0; i < size; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

static uint32_t rs_svc_read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static void rs_svc_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void rs_svc_write_u64_le(uint8_t *bytes, uint64_t value)
{
    rs_svc_write_u32_le(bytes, (uint32_t)value);
    rs_svc_write_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

static bool rs_svc_endpoint_is_canonical(endpoint_t endpoint)
{
    const uint32_t slot_mask =
        (UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1;
    uint32_t generation;

    if (
        endpoint == ENDPOINT_NONE
        || endpoint == ENDPOINT_ANY
        || (endpoint & slot_mask) >= PROCESS_CAPACITY
    ) {
        return false;
    }
    generation = endpoint >> ENDPOINT_SLOT_BITS;
    return generation != 0 && generation <= ENDPOINT_GENERATION_MAX;
}

static bool rs_svc_validate_configuration(
    endpoint_t *admin_endpoint,
    struct rs_service_env *env
)
{
    size_t i;
    size_t j;
    endpoint_t selected_admin = ENDPOINT_NONE;
    endpoint_t selected_ds = ENDPOINT_NONE;
    endpoint_t selected_sched = ENDPOINT_NONE;

    if (
        admin_endpoint == NULL
        || env == NULL
        || micros_bootstrap_service_config.version
            != BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_RS_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            < MICROS_RS_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            > BOOTSTRAP_SERVICE_CAPACITY
        || micros_bootstrap_service_config.self_endpoint
            != micros_bootstrap_service_config
                .services[MICROS_RS_CONFIGURED_SERVICE_ID - 1].endpoint
        || micros_bootstrap_service_config.launcher_endpoint
            != micros_bootstrap_service_config.services[0].endpoint
        || micros_bootstrap_service_config.manifest_view_address != 0
    ) {
        return false;
    }
    for (i = 0; i < micros_bootstrap_service_config.service_count; ++i) {
        const volatile struct bootstrap_service_endpoint *svc =
            &micros_bootstrap_service_config.services[i];

        if (
            svc->service_id != i + 1
            || !rs_svc_endpoint_is_canonical(svc->endpoint)
        ) {
            return false;
        }
        for (j = 0; j < i; ++j) {
            if (
                svc->endpoint
                == micros_bootstrap_service_config.services[j].endpoint
            ) {
                return false;
            }
        }
        if (svc->service_id == MICROS_RS_CONFIGURED_ADMIN_SERVICE_ID) {
            selected_admin = svc->endpoint;
        }
        if (
            MICROS_RS_CONFIGURED_DS_SERVICE_ID != 0
            && svc->service_id == MICROS_RS_CONFIGURED_DS_SERVICE_ID
        ) {
            selected_ds = svc->endpoint;
        }
        if (
            MICROS_RS_CONFIGURED_SCHED_SERVICE_ID != 0
            && svc->service_id == MICROS_RS_CONFIGURED_SCHED_SERVICE_ID
        ) {
            selected_sched = svc->endpoint;
        }
    }
    for (
        i = micros_bootstrap_service_config.service_count;
        i < BOOTSTRAP_SERVICE_CAPACITY;
        ++i
    ) {
        if (
            micros_bootstrap_service_config.services[i].service_id != 0
            || micros_bootstrap_service_config.services[i].endpoint != 0
        ) {
            return false;
        }
    }
    for (
        i = 0;
        i < sizeof(micros_bootstrap_service_config.reserved)
                / sizeof(micros_bootstrap_service_config.reserved[0]);
        ++i
    ) {
        if (micros_bootstrap_service_config.reserved[i] != 0) {
            return false;
        }
    }
    if (
        !rs_svc_endpoint_is_canonical(selected_admin)
        || selected_admin == micros_bootstrap_service_config.self_endpoint
    ) {
        return false;
    }
    if (
        MICROS_RS_CONFIGURED_DS_SERVICE_ID != 0
        && (
            !rs_svc_endpoint_is_canonical(selected_ds)
            || selected_ds == micros_bootstrap_service_config.self_endpoint
        )
    ) {
        return false;
    }
    if (
        MICROS_RS_CONFIGURED_SCHED_SERVICE_ID != 0
        && (
            !rs_svc_endpoint_is_canonical(selected_sched)
            || selected_sched == micros_bootstrap_service_config.self_endpoint
        )
    ) {
        return false;
    }
    *admin_endpoint = selected_admin;
    env->ds_endpoint = selected_ds;
    env->sched_endpoint = selected_sched;
    return true;
}

static bool rs_svc_send_ready(void)
{
    struct ipc_message message;

    rs_svc_clear_bytes(&message, sizeof(message));
    message.type = BOOTSTRAP_MESSAGE_READY;
    rs_svc_write_u32_le(&message.payload[0], BOOTSTRAP_MANIFEST_VERSION);
    rs_svc_write_u32_le(
        &message.payload[4],
        micros_bootstrap_service_config.service_id
    );
    rs_svc_write_u32_le(&message.payload[8], BOOTSTRAP_MANIFEST_VERSION);
    rs_svc_write_u32_le(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    if (
        micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    return message.source == micros_bootstrap_service_config.launcher_endpoint
        && message.type == BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && rs_svc_read_u32_le(&message.payload[0])
            == BOOTSTRAP_MANIFEST_VERSION
        && rs_svc_read_u32_le(&message.payload[4])
            == micros_bootstrap_service_config.service_id
        && rs_svc_read_u32_le(&message.payload[8])
            == BOOTSTRAP_MANIFEST_VERSION
        && rs_svc_read_u32_le(&message.payload[12]) == 0
        && rs_svc_read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && rs_svc_bytes_are_zero(
            &message.payload[20],
            sizeof(message.payload) - 20
        );
}

static bool rs_backend_copy_label(
    void *context,
    endpoint_t caller,
    grant_t grant,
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
    ) == SYSCALL_ABI_OK;
}

static bool rs_backend_ds_publish_scalar(
    const struct rs_service_env *env,
    const char *key,
    size_t key_len,
    uint32_t entry_type,
    uint32_t flags,
    endpoint_t target_owner,
    uint64_t scalar_value
)
{
    grant_t key_grant = GRANT_NONE;
    struct ipc_message message;
    size_t i;
    bool ok;

    if (env->ds_endpoint == ENDPOINT_NONE) {
        return true;
    }
    if (key_len == 0 || key_len >= DS_KEY_BUFFER_SIZE) {
        return false;
    }
    rs_svc_clear_bytes(rs_ds_key_buffer, sizeof(rs_ds_key_buffer));
    for (i = 0; i < key_len; ++i) {
        rs_ds_key_buffer[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            env->ds_endpoint,
            (uintptr_t)rs_ds_key_buffer,
            key_len,
            GRANT_PERMISSION_READ,
            &key_grant
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    rs_svc_clear_bytes(&message, sizeof(message));
    message.type = DS_MESSAGE_PUBLISH;
    rs_svc_write_u32_le(&message.payload[0], DS_PROTOCOL_VERSION);
    rs_svc_write_u32_le(&message.payload[4], entry_type);
    rs_svc_write_u32_le(&message.payload[8], flags);
    rs_svc_write_u32_le(&message.payload[12], key_grant);
    rs_svc_write_u32_le(&message.payload[16], (uint32_t)key_len);
    rs_svc_write_u32_le(&message.payload[20], GRANT_NONE);
    rs_svc_write_u32_le(&message.payload[24], 0);
    rs_svc_write_u32_le(&message.payload[28], target_owner);
    rs_svc_write_u64_le(&message.payload[32], scalar_value);

    ok = micros_runtime_call(env->ds_endpoint, &message) == SYSCALL_ABI_OK
        && message.source == env->ds_endpoint
        && message.type == DS_MESSAGE_RESULT
        && rs_svc_read_u32_le(&message.payload[0]) == DS_PROTOCOL_VERSION
        && rs_svc_read_u32_le(&message.payload[4]) == DS_MESSAGE_PUBLISH
        && (int32_t)rs_svc_read_u32_le(&message.payload[8]) == DS_RESULT_OK;
    if (micros_runtime_grant_revoke(key_grant) != SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool rs_key_is_service_sched(const char *key, size_t key_len)
{
    static const char k_sched[] = "service.sched";

    if (key_len != sizeof(k_sched) - 1U) {
        return false;
    }
    for (size_t i = 0U; i < key_len; ++i) {
        if (key[i] != k_sched[i]) {
            return false;
        }
    }
    return true;
}

static bool rs_backend_ds_retrieve_sched(struct rs_service_env *env)
{
    static const char k_sched[] = "service.sched";
    const size_t key_len = sizeof(k_sched) - 1U;
    grant_t key_grant = GRANT_NONE;
    struct ipc_message message;
    bool ok;

    if (env == NULL || env->ds_endpoint == ENDPOINT_NONE) {
        return false;
    }
    rs_svc_clear_bytes(rs_ds_key_buffer, sizeof(rs_ds_key_buffer));
    for (size_t i = 0U; i < key_len; ++i) {
        rs_ds_key_buffer[i] = (uint8_t)k_sched[i];
    }
    if (
        micros_runtime_grant_create(
            env->ds_endpoint,
            (uintptr_t)rs_ds_key_buffer,
            key_len,
            GRANT_PERMISSION_READ,
            &key_grant
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    rs_svc_clear_bytes(&message, sizeof(message));
    message.type = DS_MESSAGE_RETRIEVE;
    rs_svc_write_u32_le(&message.payload[0], DS_PROTOCOL_VERSION);
    rs_svc_write_u32_le(&message.payload[4], 0U);
    rs_svc_write_u32_le(&message.payload[8], key_grant);
    rs_svc_write_u32_le(&message.payload[12], (uint32_t)key_len);
    rs_svc_write_u32_le(&message.payload[16], GRANT_NONE);
    rs_svc_write_u32_le(&message.payload[20], 0U);
    ok = micros_runtime_call(env->ds_endpoint, &message) == SYSCALL_ABI_OK
        && message.source == env->ds_endpoint
        && message.type == DS_MESSAGE_RESULT
        && message.reply_token == 0U
        && rs_svc_read_u32_le(&message.payload[0]) == DS_PROTOCOL_VERSION
        && rs_svc_read_u32_le(&message.payload[4]) == DS_MESSAGE_RETRIEVE
        && (int32_t)rs_svc_read_u32_le(&message.payload[8]) == DS_RESULT_OK
        && rs_svc_read_u32_le(&message.payload[12]) == DS_TYPE_ENDPOINT;
    (void)micros_runtime_grant_revoke(key_grant);
    if (!ok) {
        return false;
    }
    {
        uint32_t ep_lo = rs_svc_read_u32_le(&message.payload[40]);
        uint32_t ep_hi = rs_svc_read_u32_le(&message.payload[44]);

        if (ep_hi != 0U || !rs_svc_endpoint_is_canonical(ep_lo)) {
            return false;
        }
        env->sched_endpoint = ep_lo;
        return true;
    }
}

static bool rs_backend_ds_publish_endpoint(
    void *context,
    const char *key,
    size_t key_len,
    endpoint_t owner,
    endpoint_t value,
    bool replace_owner
)
{
    struct rs_service_env *env = context;
    uint32_t flags = DS_FLAG_PUBLIC
        | (replace_owner ? DS_FLAG_REPLACE_OWNER : 0);
    bool ok = rs_backend_ds_publish_scalar(
        env,
        key,
        key_len,
        DS_TYPE_ENDPOINT,
        flags,
        replace_owner ? owner : ENDPOINT_NONE,
        (uint64_t)value
    );

    if (ok && env != NULL && rs_key_is_service_sched(key, key_len) && rs_svc_endpoint_is_canonical(value)) {
        env->sched_endpoint = value;
    }
    return ok;
}

static bool rs_backend_ds_publish_u64(
    void *context,
    const char *key,
    size_t key_len,
    uint64_t value
)
{
    const struct rs_service_env *env = context;

    return rs_backend_ds_publish_scalar(
        env,
        key,
        key_len,
        DS_TYPE_U64,
        DS_FLAG_PUBLIC | DS_FLAG_REPLACE_OWNER,
        micros_bootstrap_service_config.self_endpoint,
        value
    );
}

static bool rs_backend_ds_unpublish(
    void *context,
    const char *key,
    size_t key_len
)
{
    const struct rs_service_env *env = context;
    grant_t key_grant = GRANT_NONE;
    struct ipc_message message;
    size_t i;
    int32_t res;
    bool ok;

    if (env->ds_endpoint == ENDPOINT_NONE) {
        return true;
    }
    if (key_len == 0 || key_len >= DS_KEY_BUFFER_SIZE) {
        return false;
    }
    rs_svc_clear_bytes(rs_ds_key_buffer, sizeof(rs_ds_key_buffer));
    for (i = 0; i < key_len; ++i) {
        rs_ds_key_buffer[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            env->ds_endpoint,
            (uintptr_t)rs_ds_key_buffer,
            key_len,
            GRANT_PERMISSION_READ,
            &key_grant
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    rs_svc_clear_bytes(&message, sizeof(message));
    message.type = DS_MESSAGE_UNPUBLISH;
    rs_svc_write_u32_le(&message.payload[0], DS_PROTOCOL_VERSION);
    rs_svc_write_u32_le(&message.payload[4], DS_FLAG_REPLACE_OWNER);
    rs_svc_write_u32_le(&message.payload[8], key_grant);
    rs_svc_write_u32_le(&message.payload[12], (uint32_t)key_len);

    ok = micros_runtime_call(env->ds_endpoint, &message) == SYSCALL_ABI_OK
        && message.source == env->ds_endpoint
        && message.type == DS_MESSAGE_RESULT
        && rs_svc_read_u32_le(&message.payload[0]) == DS_PROTOCOL_VERSION
        && rs_svc_read_u32_le(&message.payload[4]) == DS_MESSAGE_UNPUBLISH;
    if (ok) {
        res = (int32_t)rs_svc_read_u32_le(&message.payload[8]);
        ok = (res == DS_RESULT_OK || res == DS_RESULT_NOT_FOUND);
    }
    if (micros_runtime_grant_revoke(key_grant) != SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool rs_backend_ds_purge_owner(
    void *context,
    endpoint_t owner
)
{
    const struct rs_service_env *env = context;
    struct ipc_message message;

    if (env->ds_endpoint == ENDPOINT_NONE) {
        return true;
    }
    rs_svc_clear_bytes(&message, sizeof(message));
    message.type = DS_MESSAGE_PURGE_OWNER;
    rs_svc_write_u32_le(&message.payload[0], DS_PROTOCOL_VERSION);
    rs_svc_write_u32_le(&message.payload[8], owner);
    return micros_runtime_call(env->ds_endpoint, &message) == SYSCALL_ABI_OK
        && message.source == env->ds_endpoint
        && message.type == DS_MESSAGE_RESULT
        && rs_svc_read_u32_le(&message.payload[0]) == DS_PROTOCOL_VERSION
        && rs_svc_read_u32_le(&message.payload[4]) == DS_MESSAGE_PURGE_OWNER
        && (int32_t)rs_svc_read_u32_le(&message.payload[8]) == DS_RESULT_OK;
}

static bool rs_backend_sched_start(
    void *context,
    endpoint_t target,
    uint8_t max_prio,
    uint8_t init_prio,
    uint64_t quantum
)
{
    struct rs_service_env *env = context;
    struct ipc_message message;

    if (env->sched_endpoint == ENDPOINT_NONE) {
        return true;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_runtime_result_t status;

        rs_svc_clear_bytes(&message, sizeof(message));
        message.type = SCHED_MESSAGE_START;
        rs_svc_write_u32_le(&message.payload[0], SCHED_PROTOCOL_VERSION);
        rs_svc_write_u32_le(&message.payload[8], target);
        message.payload[12] = max_prio;
        message.payload[13] = init_prio;
        rs_svc_write_u64_le(&message.payload[16], quantum);
        status = micros_runtime_call(env->sched_endpoint, &message);
        if (
            attempt == 0
            && (status == SYSCALL_ABI_DEAD_ENDPOINT
                || status == SYSCALL_ABI_ENDPOINT_CLOSING)
            && rs_backend_ds_retrieve_sched(env)
        ) {
            continue;
        }
        return status == SYSCALL_ABI_OK
            && message.source == env->sched_endpoint
            && message.type == SCHED_MESSAGE_RESULT
            && rs_svc_read_u32_le(&message.payload[0])
                == SCHED_PROTOCOL_VERSION
            && rs_svc_read_u32_le(&message.payload[4]) == SCHED_MESSAGE_START
            && (int32_t)rs_svc_read_u32_le(&message.payload[8])
                == SCHED_RESULT_OK;
    }
    return false;
}

static bool rs_backend_sched_stop(
    void *context,
    endpoint_t target
)
{
    struct rs_service_env *env = context;
    struct ipc_message message;
    int32_t res;

    if (env->sched_endpoint == ENDPOINT_NONE) {
        return true;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_runtime_result_t status;

        rs_svc_clear_bytes(&message, sizeof(message));
        message.type = SCHED_MESSAGE_STOP;
        rs_svc_write_u32_le(&message.payload[0], SCHED_PROTOCOL_VERSION);
        rs_svc_write_u32_le(&message.payload[8], target);
        status = micros_runtime_call(env->sched_endpoint, &message);
        if (
            attempt == 0
            && (status == SYSCALL_ABI_DEAD_ENDPOINT
                || status == SYSCALL_ABI_ENDPOINT_CLOSING)
            && rs_backend_ds_retrieve_sched(env)
        ) {
            continue;
        }
        if (
            status != SYSCALL_ABI_OK
            || message.source != env->sched_endpoint
            || message.type != SCHED_MESSAGE_RESULT
            || rs_svc_read_u32_le(&message.payload[0])
                != SCHED_PROTOCOL_VERSION
            || rs_svc_read_u32_le(&message.payload[4]) != SCHED_MESSAGE_STOP
        ) {
            return false;
        }
        res = (int32_t)rs_svc_read_u32_le(&message.payload[8]);
        return res == SCHED_RESULT_OK
            || res == SCHED_RESULT_DEAD
            || res == SCHED_RESULT_NOT_FOUND;
    }
    return false;
}

static bool rs_backend_copy_to_caller(
    void *context,
    endpoint_t caller,
    grant_t grant,
    const void *src,
    size_t length
)
{
    (void)context;
    return micros_runtime_grant_copy_to(caller, grant, 0, (uintptr_t)src, length)
        == SYSCALL_ABI_OK;
}

static void rs_backend_notify_dependency(
    void *context,
    endpoint_t subscriber,
    uint64_t event_mask
)
{
    (void)context;
    (void)micros_runtime_notify(subscriber, event_mask);
}

static bool rs_backend_hw_policy_apply(
    void *context,
    endpoint_t target,
    const struct rs_hw_policy *hw
)
{
    bool applied_dev = false;

    (void)context;
    if (hw == NULL) {
        return false;
    }
    if (hw->mmio_base != 0U || hw->max_dma_pages != 0U) {
        struct device_policy_spec spec;

        rs_svc_clear_bytes(&spec, sizeof(spec));
        spec.version = DEVICE_CONTROL_VERSION;
        spec.max_dma_pages = hw->max_dma_pages;
        if (hw->mmio_base != 0U) {
            spec.window_count = 1U;
            spec.windows[0].physical_base = hw->mmio_base;
            spec.windows[0].length = hw->mmio_length;
            spec.windows[0].quiesce_offset = hw->quiesce_offset;
            spec.windows[0].quiesce_value = hw->quiesce_value;
            if (hw->mmio2_base != 0U) {
                spec.window_count = 2U;
                spec.windows[1].physical_base = hw->mmio2_base;
                spec.windows[1].length = hw->mmio2_length;
                spec.windows[1].quiesce_offset = hw->quiesce2_offset;
                spec.windows[1].quiesce_value = hw->quiesce2_value;
            }
        }
        if (micros_runtime_device_set_policy(target, &spec) != SYSCALL_ABI_OK) {
            return false;
        }
        applied_dev = true;
    }
    {
        uint64_t full_irq_mask =
            (uint64_t)hw->irq_mask | ((uint64_t)hw->irq_mask_hi << 32);

        if (full_irq_mask != 0U) {
            if (micros_runtime_irq_set_policy(target, full_irq_mask) != SYSCALL_ABI_OK) {
                if (applied_dev) {
                    struct device_policy_spec empty;

                    rs_svc_clear_bytes(&empty, sizeof(empty));
                    empty.version = DEVICE_CONTROL_VERSION;
                    (void)micros_runtime_device_set_policy(target, &empty);
                }
                return false;
            }
        }
    }
    return true;
}

static void rs_backend_hw_policy_revoke(
    void *context,
    endpoint_t target,
    const struct rs_hw_policy *hw
)
{
    (void)context;
    if (hw == NULL) {
        return;
    }
    if (hw->irq_mask != 0U || hw->irq_mask_hi != 0U) {
        (void)micros_runtime_irq_set_policy(target, 0U);
    }
    if (hw->mmio_base != 0U || hw->max_dma_pages != 0U) {
        struct device_policy_spec empty;

        rs_svc_clear_bytes(&empty, sizeof(empty));
        empty.version = DEVICE_CONTROL_VERSION;
        (void)micros_runtime_device_set_policy(target, &empty);
    }
}

void micros_service_main(void)
{
    endpoint_t admin_endpoint = ENDPOINT_NONE;
    struct rs_service_env env = {
        .ds_endpoint = ENDPOINT_NONE,
        .sched_endpoint = ENDPOINT_NONE,
    };
    const struct rs_backend backend = {
        .context = &env,
        .copy_label_from_caller = rs_backend_copy_label,
        .copy_to_caller = rs_backend_copy_to_caller,
        .ds_publish_endpoint = rs_backend_ds_publish_endpoint,
        .ds_publish_u64 = rs_backend_ds_publish_u64,
        .ds_unpublish = rs_backend_ds_unpublish,
        .ds_purge_owner = rs_backend_ds_purge_owner,
        .sched_start = rs_backend_sched_start,
        .sched_stop = rs_backend_sched_stop,
        .notify_dependency = rs_backend_notify_dependency,
        .hw_policy_apply = rs_backend_hw_policy_apply,
        .hw_policy_revoke = rs_backend_hw_policy_revoke,
    };
    struct ipc_message message;
    struct ipc_message reply;
    static const char rs_ds_key[] = "service.rs";

    if (
        rs_service_data != RS_SERVICE_DATA_MAGIC
        || !rs_svc_validate_configuration(&admin_endpoint, &env)
        || !rs_state_initialize(
            &rs_state,
            micros_bootstrap_service_config.self_endpoint,
            admin_endpoint
        )
        || !rs_backend_ds_publish_scalar(
            &env,
            rs_ds_key,
            sizeof(rs_ds_key) - 1,
            DS_TYPE_ENDPOINT,
            DS_FLAG_PUBLIC,
            ENDPOINT_NONE,
            (uint64_t)micros_bootstrap_service_config.self_endpoint
        )
        || !rs_svc_send_ready()
    ) {
        __builtin_trap();
    }

    rs_svc_clear_bytes(&message, sizeof(message));
    if (
        micros_runtime_receive(ENDPOINT_ANY, &message)
            != SYSCALL_ABI_OK
    ) {
        __builtin_trap();
    }
    for (;;) {
        struct ipc_message next;
        uint64_t reply_token;

        if (message.reply_token == 0) {
            rs_svc_clear_bytes(&message, sizeof(message));
            if (
                micros_runtime_receive(ENDPOINT_ANY, &message)
                    != SYSCALL_ABI_OK
            ) {
                __builtin_trap();
            }
            continue;
        }
        reply_token = message.reply_token;
        rs_handle_request(&rs_state, &backend, &message, &reply);
        rs_svc_clear_bytes(&next, sizeof(next));
        {
            micros_runtime_result_t rr = micros_runtime_reply_receive(
                reply_token,
                &reply,
                ENDPOINT_ANY,
                &next
            );

            if (rr == SYSCALL_ABI_REPLY_TOKEN) {
                rr = micros_runtime_receive(ENDPOINT_ANY, &next);
            }
            if (rr != SYSCALL_ABI_OK) {
                __builtin_trap();
            }
        }
        message = next;
    }
}
