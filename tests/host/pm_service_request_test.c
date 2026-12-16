#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lib/spawn/spawn_request.h"
#include "micros/grant.h"
#include "micros/syscall_abi.h"
#include "servers/pm/pm_service_internal.h"
#include "tests/host/pm_test_internal.h"

struct snapshot_backend {
    micros_runtime_result_t status;
    uint32_t call_count;
    _Alignas(4096) uint8_t
        page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE];
};

static struct micros_pm_coordinator_backend backend;

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static micros_runtime_result_t copy_snapshot(
    void *context,
    micros_endpoint_t grantor,
    micros_grant_t grant,
    size_t offset,
    uintptr_t local_address,
    size_t length
)
{
    struct snapshot_backend *snapshot = context;

    ++snapshot->call_count;
    if (
        grantor != UINT32_C(0x00001000)
        || grant != 3
        || offset != 0
        || local_address == 0
        || (length != MICROS_PM_PROCESS_LIST_BUFFER_SIZE && length != MICROS_LOAD_INFO_SIZE)
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (snapshot->status != MICROS_SYSCALL_ABI_OK) {
        return snapshot->status;
    }
    memcpy(
        snapshot->page,
        (const void *)local_address,
        length
    );
    return MICROS_SYSCALL_ABI_OK;
}

const struct micros_pm_coordinator_backend *pm_service_backend_get(void)
{
    return &backend;
}

static struct micros_ipc_message process_list_request(void)
{
    struct micros_ipc_message message;

    memset(&message, 0, sizeof(message));
    message.source = UINT32_C(0x00001000);
    message.type = MICROS_PM_MESSAGE_PROCESS_LIST;
    message.reply_token = 90;
    pm_test_write_u32_le(
        &message.payload[0],
        MICROS_PM_PROTOCOL_VERSION
    );
    pm_test_write_u32_le(&message.payload[8], 3);
    pm_test_write_u32_le(
        &message.payload[12],
        MICROS_PM_PROCESS_LIST_BUFFER_SIZE
    );
    return message;
}

static bool result_is(
    const struct micros_ipc_message *message,
    enum micros_pm_result result,
    uint64_t count
)
{
    return message->type == MICROS_PM_MESSAGE_RESULT
        && pm_test_read_u32_le(&message->payload[0])
            == MICROS_PM_PROTOCOL_VERSION
        && pm_test_read_u32_le(&message->payload[4])
            == MICROS_PM_MESSAGE_PROCESS_LIST
        && (int32_t)pm_test_read_u32_le(&message->payload[8])
            == result
        && pm_test_read_u64_le(&message->payload[16]) == count;
}

static bool test_success(void)
{
    struct pm_service_context context;
    struct snapshot_backend snapshot;
    struct micros_pm_process_handle init;
    struct micros_ipc_message request = process_list_request();
    struct micros_ipc_message reply;
    struct micros_pm_process_snapshot_record *record;

    memset(&context, 0, sizeof(context));
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.status = MICROS_SYSCALL_ABI_OK;
    EXPECT_TRUE(
        pm_test_initialize_running_init(
            &context.process_table,
            &init
        )
    );
    (void)init;
    EXPECT_TRUE(
        pm_service_serve_process_list(
            &context,
            &backend,
            &snapshot,
            &request,
            &reply
        ) == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && result_is(&reply, MICROS_PM_RESULT_OK, 1)
        && snapshot.call_count == 1
        && pm_test_bytes_are_zero(
            context.process_snapshot_page,
            sizeof(context.process_snapshot_page)
        )
    );
    record = (struct micros_pm_process_snapshot_record *)
        snapshot.page;
    EXPECT_TRUE(
        record->pid == 1
        && record->parent_pid == 0
        && record->state == MICROS_PM_PROCESS_PUBLIC_RUNNING
        && record->flags == MICROS_PM_PROCESS_FLAG_REAPER
        && pm_test_bytes_are_zero(
            snapshot.page + MICROS_PM_PROCESS_RECORD_SIZE,
            sizeof(snapshot.page) - MICROS_PM_PROCESS_RECORD_SIZE
        )
    );
    return true;
}

static bool test_production_init_request(void)
{
    struct micros_spawn_request decoded;
    uint8_t bytes[MICROS_SPAWN_REQUEST_SIZE_MAX];
    size_t size;

    memset(bytes, 0xa5, sizeof(bytes));
    EXPECT_TRUE(
        pm_service_build_production_init_request(
            bytes,
            sizeof(bytes),
            &size
        )
        && micros_spawn_request_decode(
            bytes,
            size,
            &decoded
        ) == MICROS_SPAWN_REQUEST_OK
        && decoded.argument_count == 1
        && decoded.environment_count == 1
        && decoded.descriptor_action_count == 0
        && strcmp(
            (const char *)&bytes[decoded.path.offset],
            "/sbin/init"
        ) == 0
        && strcmp(
            (const char *)&bytes[decoded.arguments[0].offset],
            "init"
        ) == 0
        && strcmp(
            (const char *)&bytes[decoded.environment[0].offset],
            "PATH=/bin:/sbin"
        ) == 0
    );
    return true;
}

static bool test_precedence_and_failures(void)
{
    struct pm_service_context context;
    struct snapshot_backend snapshot;
    struct micros_pm_process_handle init;
    struct micros_pm_process_handle child;
    struct micros_ipc_message request;
    struct micros_ipc_message reply;
    uint64_t pid;

    memset(&context, 0, sizeof(context));
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.status = MICROS_SYSCALL_ABI_MEMORY_FAULT;
    EXPECT_TRUE(
        pm_test_initialize_running_init(
            &context.process_table,
            &init
        )
    );

    request = process_list_request();
    request.source = UINT32_C(0x00001009);
    pm_test_write_u32_le(&request.payload[0], 2);
    EXPECT_TRUE(
        pm_service_serve_process_list(
            &context,
            &backend,
            &snapshot,
            &request,
            &reply
        ) == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && result_is(&reply, MICROS_PM_RESULT_BAD_VERSION, 0)
        && snapshot.call_count == 0
    );

    request = process_list_request();
    request.source = UINT32_C(0x00001009);
    EXPECT_TRUE(
        pm_service_serve_process_list(
            &context,
            &backend,
            &snapshot,
            &request,
            &reply
        ) == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && result_is(&reply, MICROS_PM_RESULT_CALLER, 0)
        && snapshot.call_count == 0
    );

    request = process_list_request();
    EXPECT_TRUE(
        pm_service_serve_process_list(
            &context,
            &backend,
            &snapshot,
            &request,
            &reply
        ) == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && result_is(&reply, MICROS_PM_RESULT_GRANT, 0)
        && snapshot.call_count == 1
        && pm_test_bytes_are_zero(
            context.process_snapshot_page,
            sizeof(context.process_snapshot_page)
        )
    );

    snapshot.status = MICROS_SYSCALL_ABI_OK;
    snapshot.call_count = 0;
    EXPECT_TRUE(
        micros_pm_begin_spawn(
            &context.process_table,
            init,
            77,
            &child,
            &pid
        ) == MICROS_PM_MODEL_OK
    );
    request = process_list_request();
    EXPECT_TRUE(
        pm_service_serve_process_list(
            &context,
            &backend,
            &snapshot,
            &request,
            &reply
        ) == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && result_is(&reply, MICROS_PM_RESULT_STATE, 0)
        && snapshot.call_count == 0
    );
    return true;
}

static micros_runtime_result_t mock_pm_query_load(
    void *ctx, struct micros_load_info *info_out
)
{
    (void)ctx;
    memset(info_out, 0, sizeof(*info_out));
    info_out->version = MICROS_LOAD_INFO_VERSION;
    info_out->size = MICROS_LOAD_INFO_SIZE;
    info_out->fixed_scale = MICROS_LOAD_FIXED_SCALE;
    info_out->history_capacity = MICROS_LOAD_HISTORY_SLOTS;
    info_out->current_runnable = 2;
    info_out->sample_count = 7;
    info_out->avg_1m = 65536;
    info_out->online_harts = 4;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_pm_system_snapshot(
    void *ctx, struct micros_kernel_system_snapshot *out
)
{
    (void)ctx;
    memset(out, 0, sizeof(*out));
    out->version = MICROS_KERNEL_SYSTEM_SNAPSHOT_VERSION;
    out->size = MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE;
    out->record_count = 1;
    out->records[0].endpoint = UINT32_C(0x00001001);
    out->records[0].privilege_profile = MICROS_PRIVILEGE_PROFILE_VM;
    out->records[0].priority = 2;
    out->records[0].thread_count = 1;
    out->records[0].name_length = 2;
    memcpy(out->records[0].name, "vm", 2);
    return MICROS_SYSCALL_ABI_OK;
}

static bool test_load_info_and_system_process_list(void)
{
    struct pm_service_context context;
    struct snapshot_backend snapshot;
    struct micros_pm_process_handle init;
    struct micros_ipc_message request;
    struct micros_ipc_message reply;
    struct micros_load_info copied_load;
    const struct micros_pm_system_snapshot_record *recs;

    memset(&context, 0, sizeof(context));
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.status = MICROS_SYSCALL_ABI_OK;
    EXPECT_TRUE(pm_test_initialize_running_init(&context.process_table, &init));

    /* 1. MICROS_PM_MESSAGE_PROCESS_LIST with SYSTEM flag returns VM service + init. */
    request = process_list_request();
    pm_test_write_u32_le(&request.payload[4], MICROS_PM_PROCESS_LIST_FLAG_SYSTEM);
    EXPECT_TRUE(
        pm_service_serve_process_list(&context, &backend, &snapshot, &request, &reply)
            == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && result_is(&reply, MICROS_PM_RESULT_OK, 2)
        && snapshot.call_count == 1
    );
    recs = (const struct micros_pm_system_snapshot_record *)snapshot.page;
    EXPECT_TRUE(
        recs[0].pid == 0 && memcmp(recs[0].command, "vm", 2) == 0
        && recs[1].pid == 1
        && recs[1].command_length == context.process_table.records[init.slot].command.length
        && memcmp(
            recs[1].command,
            context.process_table.records[init.slot].command.bytes,
            recs[1].command_length
        ) == 0
    );

    /* 2. MICROS_PM_MESSAGE_LOAD_INFO copies micros_load_info to caller grant. */
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.status = MICROS_SYSCALL_ABI_OK;
    memset(&request, 0, sizeof(request));
    request.source = UINT32_C(0x00001000);
    request.type = MICROS_PM_MESSAGE_LOAD_INFO;
    request.reply_token = 55;
    pm_test_write_u32_le(&request.payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&request.payload[8], 3);
    pm_test_write_u32_le(&request.payload[12], MICROS_LOAD_INFO_SIZE);
    EXPECT_TRUE(
        pm_service_serve_load_info(&context, &backend, &snapshot, &request, &reply)
            == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && reply.type == MICROS_PM_MESSAGE_RESULT
        && pm_test_read_u32_le(&reply.payload[4]) == MICROS_PM_MESSAGE_LOAD_INFO
        && (int32_t)pm_test_read_u32_le(&reply.payload[8]) == MICROS_PM_RESULT_OK
        && snapshot.call_count == 1
    );
    memcpy(&copied_load, snapshot.page, sizeof(copied_load));
    EXPECT_TRUE(
        copied_load.current_runnable == 2
        && copied_load.sample_count == 7
        && copied_load.runtime_features == 0U
    );

    /* 3. Live NET binding exposes runtime IPv6 + RAW_SOCKETS capability flags; RS FAILED clears them. */
    context.coordinator.bindings.net = UINT32_C(0x00001007);
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.status = MICROS_SYSCALL_ABI_OK;
    EXPECT_TRUE(
        pm_service_serve_load_info(&context, &backend, &snapshot, &request, &reply)
            == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)pm_test_read_u32_le(&reply.payload[8]) == MICROS_PM_RESULT_OK
    );
    memcpy(&copied_load, snapshot.page, sizeof(copied_load));
    EXPECT_TRUE(
        copied_load.runtime_features
            == (MICROS_RUNTIME_FEATURE_NET_IPV6 | MICROS_RUNTIME_FEATURE_NET_RAW_SOCKETS)
    );

    /* 3b. MICROS_PM_LOAD_INFO_FLAG_SYSCONF returns static/capability metadata only and zeros telemetry. */
    pm_test_write_u32_le(&request.payload[4], MICROS_PM_LOAD_INFO_FLAG_SYSCONF);
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.status = MICROS_SYSCALL_ABI_OK;
    EXPECT_TRUE(
        pm_service_serve_load_info(&context, &backend, &snapshot, &request, &reply)
            == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)pm_test_read_u32_le(&reply.payload[8]) == MICROS_PM_RESULT_OK
    );
    memcpy(&copied_load, snapshot.page, sizeof(copied_load));
    EXPECT_TRUE(
        copied_load.version == MICROS_LOAD_INFO_VERSION
        && copied_load.size == MICROS_LOAD_INFO_SIZE
        && copied_load.online_harts == 4U
        && copied_load.runtime_features
            == (MICROS_RUNTIME_FEATURE_NET_IPV6 | MICROS_RUNTIME_FEATURE_NET_RAW_SOCKETS)
        && copied_load.current_runnable == 0U
        && copied_load.sample_count == 0U
        && copied_load.avg_1m == 0U
    );
    pm_test_write_u32_le(&request.payload[4], 0U);

    context.coordinator.supervised[0].in_use = true;
    context.coordinator.supervised[0].is_core_service = true;
    context.coordinator.supervised[0].active = false;
    context.coordinator.supervised[0].label_length = 3U;
    memcpy(context.coordinator.supervised[0].label, "net", 4U);
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.status = MICROS_SYSCALL_ABI_OK;
    EXPECT_TRUE(
        pm_service_serve_load_info(&context, &backend, &snapshot, &request, &reply)
            == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)pm_test_read_u32_le(&reply.payload[8]) == MICROS_PM_RESULT_OK
    );
    memcpy(&copied_load, snapshot.page, sizeof(copied_load));
    EXPECT_TRUE(copied_load.runtime_features == 0U);
    return true;
}

int main(void)
{
    memset(&backend, 0, sizeof(backend));
    backend.grant_copy_to = copy_snapshot;
    backend.query_load = mock_pm_query_load;
    backend.system_snapshot = mock_pm_system_snapshot;
    if (
        !test_production_init_request()
        || !test_success()
        || !test_precedence_and_failures()
        || !test_load_info_and_system_process_list()
    ) {
        return 1;
    }
    printf("PM service request tests passed\n");
    return 0;
}
