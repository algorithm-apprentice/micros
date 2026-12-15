#include "micros/runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/sched.h"
#include "servers/sched/sched_control.h"
#include "servers/sched/sched_core.h"

#ifdef MICROS_SCHED_SERVICE_TEST
#include "tests/qemu/sched_service_protocol.h"
#endif

#ifndef MICROS_SCHED_CONFIGURED_SERVICE_ID
#define MICROS_SCHED_CONFIGURED_SERVICE_ID UINT32_C(6)
#endif

#ifndef MICROS_SCHED_CONFIGURED_CONTROLLER_SERVICE_ID
#define MICROS_SCHED_CONFIGURED_CONTROLLER_SERVICE_ID UINT32_C(3)
#endif

#ifndef MICROS_SCHED_CONFIGURED_DS_SERVICE_ID
#define MICROS_SCHED_CONFIGURED_DS_SERVICE_ID UINT32_C(5)
#endif

#ifndef MICROS_SCHED_CONFIGURED_BALANCE_TICKS
#define MICROS_SCHED_CONFIGURED_BALANCE_TICKS MICROS_SCHED_BALANCE_TICKS_DEFAULT
#endif

#define MICROS_SCHED_SERVICE_DATA_MAGIC UINT64_C(0x5343484544535256)

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct micros_sched_state sched_state;
static volatile uint64_t sched_service_data = MICROS_SCHED_SERVICE_DATA_MAGIC;
static uint8_t sched_ds_key_buffer[MICROS_DS_KEY_BUFFER_SIZE];
#ifdef MICROS_SCHED_SERVICE_TEST
static bool sched_test_poll_fault_verified;
#endif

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

static uint32_t service_read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static uint64_t service_read_u64_le(const uint8_t *bytes)
{
    return (uint64_t)service_read_u32_le(bytes)
        | ((uint64_t)service_read_u32_le(bytes + 4) << 32);
}

static void service_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void service_write_u64_le(uint8_t *bytes, uint64_t value)
{
    service_write_u32_le(bytes, (uint32_t)value);
    service_write_u32_le(bytes + 4, (uint32_t)(value >> 32));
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

static bool validate_configuration(
    micros_endpoint_t *controller_endpoint,
    micros_endpoint_t *ds_endpoint,
    bool *reincarnated_out
)
{
    size_t index;
    size_t other;
    micros_endpoint_t selected_controller = MICROS_ENDPOINT_NONE;
    micros_endpoint_t selected_ds = MICROS_ENDPOINT_NONE;
    uint64_t flags = micros_bootstrap_service_config.reserved[0];

    if (
        controller_endpoint == NULL
        || ds_endpoint == NULL
        || micros_bootstrap_service_config.version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_SCHED_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            < MICROS_SCHED_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || micros_bootstrap_service_config.self_endpoint
            != micros_bootstrap_service_config
                .services[MICROS_SCHED_CONFIGURED_SERVICE_ID - 1].endpoint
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
        if (service->service_id == MICROS_SCHED_CONFIGURED_CONTROLLER_SERVICE_ID) {
            selected_controller = service->endpoint;
        }
        if (
            MICROS_SCHED_CONFIGURED_DS_SERVICE_ID != 0
            && service->service_id == MICROS_SCHED_CONFIGURED_DS_SERVICE_ID
        ) {
            selected_ds = service->endpoint;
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
    if ((flags & ~MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U) {
        return false;
    }
    for (
        index = 1;
        index < sizeof(micros_bootstrap_service_config.reserved)
                / sizeof(micros_bootstrap_service_config.reserved[0]);
        ++index
    ) {
        if (micros_bootstrap_service_config.reserved[index] != 0) {
            return false;
        }
    }
    if (
        !endpoint_is_canonical(selected_controller)
        || selected_controller == micros_bootstrap_service_config.self_endpoint
    ) {
        return false;
    }
    if (
        MICROS_SCHED_CONFIGURED_DS_SERVICE_ID != 0
        && (
            !endpoint_is_canonical(selected_ds)
            || selected_ds == micros_bootstrap_service_config.self_endpoint
        )
    ) {
        return false;
    }
    *controller_endpoint = selected_controller;
    *ds_endpoint = selected_ds;
    if (reincarnated_out != NULL) {
        *reincarnated_out = (flags & MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U;
    }
    return true;
}

static bool publish_endpoint_to_ds(
    micros_endpoint_t ds_endpoint,
    micros_endpoint_t self_endpoint
)
{
    static const char key[] = "service.sched";
    const size_t key_len = sizeof(key) - 1;
    micros_grant_t key_grant = MICROS_GRANT_NONE;
    struct micros_ipc_message message;
    size_t index;
    bool ok;

    if (ds_endpoint == MICROS_ENDPOINT_NONE) {
        return true;
    }
    clear_bytes(sched_ds_key_buffer, sizeof(sched_ds_key_buffer));
    for (index = 0; index < key_len; ++index) {
        sched_ds_key_buffer[index] = (uint8_t)key[index];
    }
    if (
        micros_runtime_grant_create(
            ds_endpoint,
            (uintptr_t)sched_ds_key_buffer,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &key_grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    clear_bytes(&message, sizeof(message));
    message.type = MICROS_DS_MESSAGE_PUBLISH;
    service_write_u32_le(&message.payload[0], MICROS_DS_PROTOCOL_VERSION);
    service_write_u32_le(&message.payload[4], MICROS_DS_TYPE_ENDPOINT);
    service_write_u32_le(&message.payload[8], MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_OVERWRITE);
    service_write_u32_le(&message.payload[12], key_grant);
    service_write_u32_le(&message.payload[16], (uint32_t)key_len);
    service_write_u32_le(&message.payload[20], MICROS_GRANT_NONE);
    service_write_u32_le(&message.payload[24], 0);
    service_write_u32_le(&message.payload[28], MICROS_ENDPOINT_NONE);
    service_write_u64_le(&message.payload[32], (uint64_t)self_endpoint);

    ok = micros_runtime_call(ds_endpoint, &message) == MICROS_SYSCALL_ABI_OK
        && message.source == ds_endpoint
        && message.type == MICROS_DS_MESSAGE_RESULT
        && service_read_u32_le(&message.payload[0]) == MICROS_DS_PROTOCOL_VERSION
        && service_read_u32_le(&message.payload[4]) == MICROS_DS_MESSAGE_PUBLISH
        && (int32_t)service_read_u32_le(&message.payload[8]) == MICROS_DS_RESULT_OK;
    if (micros_runtime_grant_revoke(key_grant) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool send_ready(void)
{
    struct micros_ipc_message message;

    clear_bytes(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    service_write_u32_le(&message.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    service_write_u32_le(
        &message.payload[4],
        micros_bootstrap_service_config.service_id
    );
    service_write_u32_le(&message.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    service_write_u32_le(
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
        && service_read_u32_le(&message.payload[0])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && service_read_u32_le(&message.payload[4])
            == micros_bootstrap_service_config.service_id
        && service_read_u32_le(&message.payload[8])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && service_read_u32_le(&message.payload[12]) == 0
        && service_read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && bytes_are_zero(&message.payload[20], sizeof(message.payload) - 20);
}

static void publish_u64_to_ds(
    micros_endpoint_t ds_endpoint,
    const char *key,
    size_t key_len,
    uint64_t value
)
{
    micros_grant_t key_grant = MICROS_GRANT_NONE;
    struct micros_ipc_message message;
    size_t i;

    if (ds_endpoint == MICROS_ENDPOINT_NONE || key_len == 0 || key_len > MICROS_DS_KEY_MAX) {
        return;
    }
    clear_bytes(sched_ds_key_buffer, sizeof(sched_ds_key_buffer));
    for (i = 0; i < key_len; ++i) {
        sched_ds_key_buffer[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            ds_endpoint,
            (uintptr_t)sched_ds_key_buffer,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &key_grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return;
    }
    clear_bytes(&message, sizeof(message));
    message.type = MICROS_DS_MESSAGE_PUBLISH;
    service_write_u32_le(&message.payload[0], MICROS_DS_PROTOCOL_VERSION);
    service_write_u32_le(&message.payload[4], MICROS_DS_TYPE_U64);
    service_write_u32_le(&message.payload[8], MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_OVERWRITE);
    service_write_u32_le(&message.payload[12], key_grant);
    service_write_u32_le(&message.payload[16], (uint32_t)key_len);
    service_write_u32_le(&message.payload[20], MICROS_GRANT_NONE);
    service_write_u32_le(&message.payload[24], 0);
    service_write_u32_le(&message.payload[28], MICROS_ENDPOINT_NONE);
    service_write_u64_le(&message.payload[32], value);
    (void)micros_runtime_call(ds_endpoint, &message);
    (void)micros_runtime_grant_revoke(key_grant);
}

static int64_t backend_query_load(void *context, struct micros_load_info *info_out)
{
    (void)context;
    return micros_sched_control_query_load_syscall(info_out);
}

static int64_t backend_perf_query(void *context, struct micros_perf_snapshot *snap_out)
{
    (void)context;
    return micros_sched_control_perf_query_syscall(snap_out);
}

static int64_t backend_perf_control(
    void *context,
    uint32_t op,
    uint32_t period_ticks,
    uint32_t flags,
    micros_endpoint_t target_endpoint
)
{
    (void)context;
    if (op == MICROS_PERF_CTL_INJECT_FAULT) {
        /* Controlled root-only hardware Sv39 store page fault for RS self-healing test. */
#if defined(__riscv)
        uintptr_t fault_va = 0U;
        uint32_t fault_val = UINT32_C(0xdeadc0de);

        __asm__ volatile("sw %0, 0(%1)" :: "r"(fault_val), "r"(fault_va) : "memory");
#endif
        __builtin_trap();
    }
    return micros_sched_control_perf_control_syscall(
        op, period_ticks, flags, target_endpoint
    );
}

static int64_t backend_perf_drain(
    void *context,
    struct micros_perf_sample_batch *batch_out,
    uint32_t max_samples
)
{
    (void)context;
    return micros_sched_control_perf_drain_syscall(batch_out, max_samples);
}

static int64_t backend_lockstat_query(
    void *context,
    struct micros_lockstat_snapshot *snap_out
)
{
    (void)context;
    return micros_sched_control_lockstat_syscall(snap_out);
}

static int64_t backend_grant_copy_to(
    void *context,
    micros_endpoint_t grantor,
    micros_grant_t grant,
    const void *src,
    size_t size
)
{
    (void)context;
    return micros_runtime_grant_copy_to(grantor, grant, 0, (uintptr_t)src, size);
}

static int64_t backend_set_policy(
    void *context,
    micros_endpoint_t target_endpoint,
    uint8_t priority,
    uint64_t quantum_ticks,
    uint32_t flags
)
{
    (void)context;
    return micros_sched_control_set_policy_syscall(
        target_endpoint,
        priority,
        quantum_ticks,
        flags
    );
}

static void drain_quantum_events(const struct micros_sched_backend *backend)
{
    size_t count;

    for (count = 0; count < MICROS_PROCESS_CAPACITY; ++count) {
        struct micros_sched_quantum_event event;
        micros_runtime_result_t result;

#ifdef MICROS_SCHED_SERVICE_TEST
        if (!sched_test_poll_fault_verified && count == 0) {
            micros_runtime_result_t ro_res =
                micros_sched_control_poll_event_syscall(
                    (struct micros_sched_quantum_event *)(uintptr_t)
                        UINT64_C(0x0000000040000000)
                );
            micros_runtime_result_t unmapped_res =
                micros_sched_control_poll_event_syscall(
                    (struct micros_sched_quantum_event *)(uintptr_t)
                        UINT64_C(0x0000000050000000)
                );

            result = micros_sched_control_poll_event_syscall(&event);
            if (result != MICROS_SYSCALL_ABI_OK) {
                break;
            }
            if (
                ro_res == MICROS_SYSCALL_ABI_MEMORY_FAULT
                && unmapped_res == MICROS_SYSCALL_ABI_MEMORY_FAULT
            ) {
                sched_test_poll_fault_verified = true;
            }
            micros_sched_handle_no_quantum(&sched_state, backend, &event);
            continue;
        }
#endif
        result = micros_sched_control_poll_event_syscall(&event);
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        micros_sched_handle_no_quantum(&sched_state, backend, &event);
    }
}

void micros_service_main(void)
{
    micros_endpoint_t controller_endpoint = MICROS_ENDPOINT_NONE;
    micros_endpoint_t ds_endpoint = MICROS_ENDPOINT_NONE;
    const struct micros_sched_backend backend = {
        .context = NULL,
        .set_policy = backend_set_policy,
        .query_load = backend_query_load,
        .grant_copy_to = backend_grant_copy_to,
        .perf_query = backend_perf_query,
        .perf_control = backend_perf_control,
        .perf_drain = backend_perf_drain,
        .lockstat_query = backend_lockstat_query,
    };
    struct micros_ipc_message message;
    struct micros_ipc_message reply;

    bool reincarnated = false;

    if (
        sched_service_data != MICROS_SCHED_SERVICE_DATA_MAGIC
        || !validate_configuration(&controller_endpoint, &ds_endpoint, &reincarnated)
        || !micros_sched_state_initialize(
            &sched_state,
            micros_bootstrap_service_config.self_endpoint,
            controller_endpoint
        )
        || micros_sched_control_attach_syscall(
            MICROS_SCHED_CONFIGURED_BALANCE_TICKS
        ) != MICROS_SYSCALL_ABI_OK
        || (!reincarnated
            && (!publish_endpoint_to_ds(
                    ds_endpoint,
                    micros_bootstrap_service_config.self_endpoint
                )
                || !send_ready()))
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

        if (
            message.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
            && message.source == MICROS_ENDPOINT_NONE
            && message.reply_token == 0
        ) {
            uint64_t events = service_read_u64_le(&message.payload[0]);

            /* Always drain NO_QUANTUM before running BALANCE */
            if (
                (
                    events
                    & (
                        MICROS_KERNEL_EVENT_SCHED_NO_QUANTUM
                        | MICROS_KERNEL_EVENT_SCHED_BALANCE
                    )
                ) != 0
            ) {
                drain_quantum_events(&backend);
            }
            if ((events & MICROS_KERNEL_EVENT_SCHED_BALANCE) != 0) {
                struct micros_load_info load_info;

                micros_sched_balance_queues(&sched_state, &backend);
                if (
                    ds_endpoint != MICROS_ENDPOINT_NONE
                    && micros_sched_control_query_load_syscall(&load_info) == MICROS_SYSCALL_ABI_OK
                ) {
                    static const char k_runnable[] = "sched.load.runnable";
                    static const char k_samples[] = "sched.load.samples";

                    publish_u64_to_ds(
                        ds_endpoint, k_runnable, sizeof(k_runnable) - 1, load_info.current_runnable
                    );
                    publish_u64_to_ds(
                        ds_endpoint, k_samples, sizeof(k_samples) - 1, load_info.sample_count
                    );
                }
            }
            clear_bytes(&message, sizeof(message));
            if (
                micros_runtime_receive(MICROS_ENDPOINT_ANY, &message)
                    != MICROS_SYSCALL_ABI_OK
            ) {
                __builtin_trap();
            }
            continue;
        }
        if (message.reply_token == 0) {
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
#ifdef MICROS_SCHED_SERVICE_TEST
        if (
            message.source == controller_endpoint
            && message.type == MICROS_SCHED_TEST_MSG_POLL_FAULT_CHECK
        ) {
            clear_bytes(&reply, sizeof(reply));
            reply.type = MICROS_SCHED_MESSAGE_RESULT;
            service_write_u32_le(&reply.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
            service_write_u32_le(&reply.payload[4], message.type);
            service_write_u32_le(
                &reply.payload[8],
                sched_test_poll_fault_verified
                    ? (uint32_t)MICROS_SCHED_RESULT_OK
                    : (uint32_t)(int32_t)MICROS_SCHED_RESULT_STATE
            );
            clear_bytes(&next, sizeof(next));
            if (
                micros_runtime_reply_receive(
                    reply_token,
                    &reply,
                    MICROS_ENDPOINT_ANY,
                    &next
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                __builtin_trap();
            }
            message = next;
            continue;
        }
        if (
            message.source == controller_endpoint
            && message.type == MICROS_SCHED_TEST_MSG_TRIGGER_DETACH
        ) {
            micros_runtime_result_t detach_res =
                micros_sched_control_detach_syscall();

            clear_bytes(&reply, sizeof(reply));
            reply.type = MICROS_SCHED_MESSAGE_RESULT;
            service_write_u32_le(&reply.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
            service_write_u32_le(&reply.payload[4], message.type);
            service_write_u32_le(
                &reply.payload[8],
                detach_res == MICROS_SYSCALL_ABI_OK
                    ? (uint32_t)MICROS_SCHED_RESULT_OK
                    : (uint32_t)(int32_t)MICROS_SCHED_RESULT_STATE
            );
            clear_bytes(&next, sizeof(next));
            if (
                micros_runtime_reply_receive(
                    reply_token,
                    &reply,
                    MICROS_ENDPOINT_ANY,
                    &next
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                __builtin_trap();
            }
            message = next;
            continue;
        }
#endif
        micros_sched_handle_request(&sched_state, &backend, &message, &reply);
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
