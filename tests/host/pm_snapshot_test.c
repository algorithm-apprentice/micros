#include "tests/host/pm_test_internal.h"

#include "lib/spawn/spawn_request.h"

static bool test_command_name(void)
{
    char component[40];
    char path[64];
    const char *arguments[] = {"tool"};
    struct pm_command_name command;
    uint8_t request[MICROS_SPAWN_REQUEST_SIZE_MAX];
    size_t request_size;
    size_t index;

    for (index = 0; index < sizeof(component) - 1; ++index) {
        component[index] = index == 3 ? '\n' : (char)('a' + index % 26);
    }
    component[sizeof(component) - 1] = '\0';
    path[0] = '/';
    path[1] = 'b';
    path[2] = 'i';
    path[3] = 'n';
    path[4] = '/';
    for (index = 0; index < sizeof(component); ++index) {
        path[5 + index] = component[index];
    }
    EXPECT_TRUE(
        micros_spawn_request_build(
            request,
            sizeof(request),
            path,
            arguments,
            1,
            NULL,
            0,
            NULL,
            0,
            &request_size
        ) == MICROS_SPAWN_REQUEST_BUILD_OK
        && pm_command_name_build(
            request,
            request_size,
            &command
        ) == PM_MODEL_OK
        && command.length == PM_PROCESS_COMMAND_CAPACITY
        && command.bytes[3] == '?'
        && pm_command_name_validate(&command)
    );
    --command.length;
    EXPECT_TRUE(!pm_command_name_validate(&command));
    return true;
}

static bool test_snapshot_rows(void)
{
    struct pm_table table;
    struct pm_process_handle init;
    struct pm_process_handle child;
    struct pm_process_handle zombie;
    struct pm_wait_outcomes outcomes;
    struct pm_process_snapshot_record *records;
    uint8_t page[PM_PROCESS_LIST_BUFFER_SIZE];
    uint32_t count = 0;
    uint64_t child_pid;
    uint64_t zombie_pid;

    EXPECT_TRUE(
        pm_test_initialize_running_init(&table, &init)
        && pm_test_spawn_running_child(
            &table,
            init,
            UINT32_C(0x00001008),
            &child,
            &child_pid
        )
        && pm_test_spawn_running_child(
            &table,
            init,
            UINT32_C(0x00001009),
            &zombie,
            &zombie_pid
        )
        && pm_test_complete_exit(
            &table,
            zombie,
            90,
            5,
            &outcomes
        )
        && outcomes.count == 0
    );
    memset(page, 0xa5, sizeof(page));
    EXPECT_TRUE(
        pm_process_snapshot_build(
            &table,
            page,
            &count
        ) == PM_MODEL_OK
        && count == 3
    );
    records = (struct pm_process_snapshot_record *)page;
    EXPECT_TRUE(
        records[0].pid == 1
        && records[0].parent_pid == 0
        && records[0].state == PM_PROCESS_PUBLIC_RUNNING
        && records[0].flags == PM_PROCESS_FLAG_REAPER
        && records[1].pid == child_pid
        && records[1].parent_pid == 1
        && records[1].state == PM_PROCESS_PUBLIC_RUNNING
        && records[1].flags == 0
        && records[2].pid == zombie_pid
        && records[2].parent_pid == 1
        && records[2].state == PM_PROCESS_PUBLIC_ZOMBIE
        && pm_test_bytes_are_zero(
            page + 3 * PM_PROCESS_RECORD_SIZE,
            sizeof(page) - 3 * PM_PROCESS_RECORD_SIZE
        )
    );
    return true;
}

static bool test_snapshot_busy_is_atomic(void)
{
    struct pm_table table;
    struct pm_process_handle init;
    struct pm_process_handle child;
    uint8_t page[PM_PROCESS_LIST_BUFFER_SIZE];
    uint8_t before[PM_PROCESS_LIST_BUFFER_SIZE];
    uint32_t count = 77;
    uint64_t pid;

    EXPECT_TRUE(
        pm_test_initialize_running_init(&table, &init)
        && pm_begin_spawn(
            &table,
            init,
            55,
            &child,
            &pid
        ) == PM_MODEL_OK
    );
    memset(page, 0x5a, sizeof(page));
    memcpy(before, page, sizeof(before));
    EXPECT_TRUE(
        pm_process_snapshot_build(
            &table,
            page,
            &count
        ) == PM_MODEL_ERROR_STATE
        && count == 77
        && memcmp(page, before, sizeof(page)) == 0
    );
    /* Regression: corrupted later slot must still report INVARIANT over busy STATE */
    table.records[PM_PROCESS_CAPACITY - 1].state =
        PM_PROCESS_RUNNING;
    EXPECT_TRUE(
        pm_process_snapshot_build(
            &table,
            page,
            &count
        ) == PM_MODEL_ERROR_INVARIANT
        && count == 77
    );
    /* Regression: self-parent cycle is rejected as INVARIANT */
    EXPECT_TRUE(pm_test_initialize_running_init(&table, &init));
    table.records[init.slot].parent = init;
    EXPECT_TRUE(
        pm_process_snapshot_build(
            &table,
            page,
            &count
        ) == PM_MODEL_ERROR_INVARIANT
        && count == 77
    );
    return true;
}

static bool test_process_list_protocol(void)
{
    struct micros_ipc_message message;
    struct pm_request request;

    memset(&message, 0, sizeof(message));
    message.source = UINT32_C(0x00001007);
    message.type = PM_MESSAGE_PROCESS_LIST;
    message.reply_token = 91;
    pm_test_write_u32_le(
        &message.payload[0],
        PM_PROTOCOL_VERSION
    );
    pm_test_write_u32_le(&message.payload[8], 4);
    pm_test_write_u32_le(
        &message.payload[12],
        PM_PROCESS_LIST_BUFFER_SIZE
    );
    EXPECT_TRUE(
        pm_decode_request(&message, &request)
            == PM_PROTOCOL_OK
        && request.grant == 4
        && request.request_size == PM_PROCESS_LIST_BUFFER_SIZE
    );
    EXPECT_TRUE(
        pm_build_process_list_result(
            PM_RESULT_OK,
            3,
            &message
        ) == PM_MODEL_OK
        && message.type == PM_MESSAGE_RESULT
        && pm_test_read_u32_le(&message.payload[4])
            == PM_MESSAGE_PROCESS_LIST
        && pm_test_read_u64_le(&message.payload[16]) == 3
        && pm_test_read_u32_le(&message.payload[24])
            == PM_PROCESS_RECORD_SIZE
        && pm_test_read_u32_le(&message.payload[28])
            == PM_PROCESS_RECORD_CAPACITY
        && pm_test_bytes_are_zero(&message.payload[32], 16)
    );
    return true;
}

static bool test_system_snapshot_merge_and_load_protocol(void)
{
    struct pm_table table;
    struct pm_process_handle init;
    struct micros_kernel_system_snapshot ksnap;
    uint8_t page[PM_PROCESS_LIST_BUFFER_SIZE];
    uint32_t count = 0;
    struct micros_ipc_message msg;
    struct pm_request req;
    const struct pm_system_snapshot_record *recs;

    EXPECT_TRUE(pm_test_initialize_running_init(&table, &init));
    memset(&ksnap, 0, sizeof(ksnap));
    ksnap.version = MICROS_KERNEL_SYSTEM_SNAPSHOT_VERSION;
    ksnap.size = MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE;
    ksnap.record_count = 3;
    ksnap.records[0].endpoint = UINT32_C(0x00001001);
    ksnap.records[0].privilege_profile = MICROS_PRIVILEGE_PROFILE_VM;
    ksnap.records[0].priority = 2;
    ksnap.records[0].thread_count = 1;
    ksnap.records[0].ready_linked = 0;
    ksnap.records[0].runtime_flags = MICROS_THREAD_RTS_IPC_RECEIVE;
    ksnap.records[0].rss_kib = 96;
    ksnap.records[0].name_length = 2;
    memcpy(ksnap.records[0].name, "vm", 2);

    ksnap.records[1].endpoint = UINT32_C(0x00001002);
    ksnap.records[1].privilege_profile = MICROS_PRIVILEGE_PROFILE_PM;
    ksnap.records[1].priority = 3;
    ksnap.records[1].thread_count = 1;
    ksnap.records[1].ready_linked = 1;
    ksnap.records[1].cpu_ms = 12;
    ksnap.records[1].rss_kib = 128;
    ksnap.records[1].name_length = 2;
    memcpy(ksnap.records[1].name, "pm", 2);

    ksnap.records[2].endpoint = table.records[init.slot].endpoint;
    ksnap.records[2].privilege_profile = MICROS_PRIVILEGE_PROFILE_APPLICATION;
    ksnap.records[2].priority = 7;
    ksnap.records[2].thread_count = 1;
    ksnap.records[2].ready_linked = 1;
    ksnap.records[2].cpu_ms = 5;
    ksnap.records[2].rss_kib = 32;

    /* Reserved uninitialized kernel slot (profile == 0) must NOT appear as a service! */
    ksnap.record_count = 4;
    ksnap.records[3].endpoint = MICROS_ENDPOINT_NONE;
    ksnap.records[3].privilege_profile = 0;
    ksnap.records[3].runtime_flags = 0;

    EXPECT_TRUE(
        pm_system_snapshot_build(&table, &ksnap, page, &count) == PM_MODEL_OK
        && count == 3
    );
    recs = (const struct pm_system_snapshot_record *)page;
    EXPECT_TRUE(
        recs[0].pid == 0
        && (recs[0].flags & PM_PROCESS_FLAG_SERVICE) != 0
        && recs[0].state == PM_PROCESS_PUBLIC_SLEEPING
        && recs[0].rss_kib == 96
        && recs[0].command_length == 2
        && memcmp(recs[0].command, "vm", 2) == 0
        && recs[1].pid == 0
        && recs[1].state == PM_PROCESS_PUBLIC_RUNNING
        && (recs[1].flags & PM_PROCESS_FLAG_READY) != 0
        && recs[1].cpu_ms == 12
        && recs[2].pid == 1
        && (recs[2].flags & (PM_PROCESS_FLAG_REAPER | PM_PROCESS_FLAG_READY))
            == (PM_PROCESS_FLAG_REAPER | PM_PROCESS_FLAG_READY)
        && recs[2].priority == 7
        && recs[2].cpu_ms == 5
        && recs[2].rss_kib == 32
        && recs[2].command_length == table.records[init.slot].command.length
        && memcmp(recs[2].command, table.records[init.slot].command.bytes, recs[2].command_length) == 0
    );

    /* PROCESS_LIST with SYSTEM flag decodes cleanly, unknown flag rejected */
    memset(&msg, 0, sizeof(msg));
    msg.source = table.records[init.slot].endpoint;
    msg.type = PM_MESSAGE_PROCESS_LIST;
    msg.reply_token = 5;
    pm_test_write_u32_le(&msg.payload[0], PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[4], PM_PROCESS_LIST_FLAG_SYSTEM);
    pm_test_write_u32_le(&msg.payload[8], 7);
    pm_test_write_u32_le(&msg.payload[12], PM_PROCESS_LIST_BUFFER_SIZE);
    EXPECT_TRUE(
        pm_decode_request(&msg, &req) == PM_PROTOCOL_OK
        && req.flags == PM_PROCESS_LIST_FLAG_SYSTEM
    );
    pm_test_write_u32_le(&msg.payload[4], 2);
    EXPECT_TRUE(pm_decode_request(&msg, &req) == PM_PROTOCOL_MALFORMED);

    /* LOAD_INFO decodes cleanly and validates size/grant */
    memset(&msg, 0, sizeof(msg));
    msg.source = table.records[init.slot].endpoint;
    msg.type = PM_MESSAGE_LOAD_INFO;
    msg.reply_token = 6;
    pm_test_write_u32_le(&msg.payload[0], PM_PROTOCOL_VERSION);
    pm_test_write_u32_le(&msg.payload[8], 9);
    pm_test_write_u32_le(&msg.payload[12], MICROS_LOAD_INFO_SIZE);
    EXPECT_TRUE(
        pm_decode_request(&msg, &req) == PM_PROTOCOL_OK
        && req.grant == 9
        && req.request_size == MICROS_LOAD_INFO_SIZE
    );
    pm_test_write_u32_le(&msg.payload[12], 128);
    EXPECT_TRUE(pm_decode_request(&msg, &req) == PM_PROTOCOL_MALFORMED);

    /* SPAWNING process causes micros_pm_system_snapshot_build() to return STATE (busy), not trap. */
    {
        struct pm_process_handle child;
        uint64_t cpid = 0;

        EXPECT_TRUE(
            pm_begin_spawn(&table, init, 99, &child, &cpid) == PM_MODEL_OK
            && pm_system_snapshot_build(&table, &ksnap, page, &count)
                == PM_MODEL_ERROR_STATE
        );
    }
    return true;
}

bool test_process_snapshot_contract(void)
{
    return test_command_name()
        && test_snapshot_rows()
        && test_snapshot_busy_is_atomic()
        && test_process_list_protocol()
        && test_system_snapshot_merge_and_load_protocol();
}
