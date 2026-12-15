#include "micros/runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "servers/ds/ds_core.h"

#ifndef MICROS_DS_CONFIGURED_SERVICE_ID
#define MICROS_DS_CONFIGURED_SERVICE_ID MICROS_DS_SERVICE_ID
#endif

#ifndef MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID
#define MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID UINT32_C(3)
#endif

#define MICROS_DS_SERVICE_DATA_MAGIC UINT64_C(0x4453534552564943)

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct micros_ds_state ds_state;
static volatile uint64_t ds_service_data = MICROS_DS_SERVICE_DATA_MAGIC;

static void clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

static bool bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static bool endpoint_is_canonical(micros_endpoint_t endpoint)
{
    const uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t generation;

    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || (endpoint & slot_mask) >= MICROS_PROCESS_CAPACITY
    ) {
        return false;
    }
    generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;
    return generation != 0 && generation <= MICROS_ENDPOINT_GENERATION_MAX;
}

static bool validate_configuration(micros_endpoint_t *controller_endpoint)
{
    size_t index;
    size_t other;
    micros_endpoint_t selected = MICROS_ENDPOINT_NONE;

    if (
        controller_endpoint == NULL
        || micros_bootstrap_service_config.version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_DS_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            < MICROS_DS_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || micros_bootstrap_service_config.self_endpoint
            != micros_bootstrap_service_config
                .services[MICROS_DS_CONFIGURED_SERVICE_ID - 1].endpoint
        || micros_bootstrap_service_config.launcher_endpoint
            != micros_bootstrap_service_config.services[0].endpoint
        || micros_bootstrap_service_config.manifest_view_address != 0
    ) {
        return false;
    }
    for (
        index = 0;
        index < micros_bootstrap_service_config.service_count;
        ++index
    ) {
        const volatile struct micros_bootstrap_service_endpoint *service =
            &micros_bootstrap_service_config.services[index];

        if (
            service->service_id != index + 1
            || !endpoint_is_canonical(service->endpoint)
        ) {
            return false;
        }
        for (other = 0; other < index; ++other) {
            if (
                service->endpoint
                == micros_bootstrap_service_config.services[other].endpoint
            ) {
                return false;
            }
        }
        if (service->service_id == MICROS_DS_CONFIGURED_CONTROLLER_SERVICE_ID) {
            selected = service->endpoint;
        }
    }
    for (
        index = micros_bootstrap_service_config.service_count;
        index < MICROS_BOOTSTRAP_SERVICE_CAPACITY;
        ++index
    ) {
        if (
            micros_bootstrap_service_config.services[index].service_id != 0
            || micros_bootstrap_service_config.services[index].endpoint != 0
        ) {
            return false;
        }
    }
    for (
        index = 0;
        index < sizeof(micros_bootstrap_service_config.reserved)
                / sizeof(micros_bootstrap_service_config.reserved[0]);
        ++index
    ) {
        if (micros_bootstrap_service_config.reserved[index] != 0) {
            return false;
        }
    }
    if (
        !endpoint_is_canonical(selected)
        || selected == micros_bootstrap_service_config.self_endpoint
    ) {
        return false;
    }
    *controller_endpoint = selected;
    return true;
}

static bool send_ready(void)
{
    struct micros_ipc_message message;

    clear_bytes(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    write_u32_le(&message.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(
        &message.payload[4],
        micros_bootstrap_service_config.service_id
    );
    write_u32_le(&message.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    if (
        micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    return message.source == micros_bootstrap_service_config.launcher_endpoint
        && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && read_u32_le(&message.payload[0]) == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && read_u32_le(&message.payload[4])
            == micros_bootstrap_service_config.service_id
        && read_u32_le(&message.payload[8]) == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && read_u32_le(&message.payload[12]) == 0
        && read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && bytes_are_zero(&message.payload[20], sizeof(message.payload) - 20);
}

static enum micros_ds_io_result classify_copy_result(
    micros_runtime_result_t result
)
{
    switch (result) {
    case MICROS_SYSCALL_ABI_OK:
        return MICROS_DS_IO_OK;
    case MICROS_SYSCALL_ABI_ARGUMENT:
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_STATE:
    case MICROS_SYSCALL_ABI_MEMORY_FAULT:
    case MICROS_SYSCALL_ABI_STALE_GRANT:
    case MICROS_SYSCALL_ABI_RANGE:
    case MICROS_SYSCALL_ABI_ENDPOINT_CLOSING:
        return MICROS_DS_IO_REJECTED;
    default:
        return MICROS_DS_IO_INVARIANT;
    }
}

static enum micros_ds_io_result service_copy(
    void *context,
    enum micros_ds_copy_direction direction,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *local,
    size_t length
)
{
    micros_runtime_result_t result;

    (void)context;
    if (length != 0 && local == NULL) {
        return MICROS_DS_IO_INVARIANT;
    }
    if (direction == MICROS_DS_COPY_FROM_CALLER) {
        result = micros_runtime_grant_copy_from(
            caller,
            grant,
            0,
            (uintptr_t)local,
            length
        );
    } else if (direction == MICROS_DS_COPY_TO_CALLER) {
        result = micros_runtime_grant_copy_to(
            caller,
            grant,
            0,
            (uintptr_t)local,
            length
        );
    } else {
        return MICROS_DS_IO_INVARIANT;
    }
    return classify_copy_result(result);
}

static enum micros_ds_io_result service_notify(
    void *context,
    micros_endpoint_t target
)
{
    micros_runtime_result_t result;

    (void)context;
    result = micros_runtime_notify(target, MICROS_DS_NOTIFY_EVENT);
    switch (result) {
    case MICROS_SYSCALL_ABI_OK:
        return MICROS_DS_IO_OK;
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_ENDPOINT_CLOSING:
    case MICROS_SYSCALL_ABI_STATE:
        return MICROS_DS_IO_REJECTED;
    default:
        return MICROS_DS_IO_INVARIANT;
    }
}

void micros_service_main(void)
{
    micros_endpoint_t controller_endpoint;
    const struct micros_ds_io io = {
        .context = NULL,
        .copy = service_copy,
        .notify = service_notify,
    };
    struct micros_ipc_message message;
    struct micros_ipc_message reply;

    if (
        ds_service_data != MICROS_DS_SERVICE_DATA_MAGIC
        || !validate_configuration(&controller_endpoint)
        || micros_ds_initialize(
            &ds_state,
            micros_bootstrap_service_config.self_endpoint,
            controller_endpoint
        ) != MICROS_DS_MODEL_OK
        || !send_ready()
    ) {
        __builtin_trap();
    }

    clear_bytes(&message, sizeof(message));
    if (
        micros_runtime_receive(MICROS_ENDPOINT_ANY, &message)
            != MICROS_SYSCALL_ABI_OK
    ) {
        __builtin_trap();
    }
    for (;;) {
        struct micros_ipc_message next;
        uint64_t reply_token;

        if (message.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            clear_bytes(&message, sizeof(message));
            if (
                micros_runtime_receive(MICROS_ENDPOINT_ANY, &message)
                    != MICROS_SYSCALL_ABI_OK
            ) {
                __builtin_trap();
            }
            continue;
        }
        reply_token = message.reply_token;
        if (
            reply_token == 0
            || micros_ds_handle_message(&ds_state, &io, &message, &reply)
                != MICROS_DS_MODEL_OK
        ) {
            __builtin_trap();
        }
        clear_bytes(&next, sizeof(next));
        {
            micros_runtime_result_t rr = micros_runtime_reply_receive(
                reply_token,
                &reply,
                MICROS_ENDPOINT_ANY,
                &next
            );

            if (rr == MICROS_SYSCALL_ABI_REPLY_TOKEN) {
                rr = micros_runtime_receive(MICROS_ENDPOINT_ANY, &next);
            }
            if (rr != MICROS_SYSCALL_ABI_OK) {
                __builtin_trap();
            }
        }
        message = next;
    }
}
