#include "tests/host/pm_coordinator_spawn_fixture.h"
#include "lib/spawn/spawn_request.h"

bool test_coordinator_public_spawn(void)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_ipc_message message;
    struct micros_pm_coordinator_response response;
    struct micros_pm_process_record parent;

    COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&fixture));
    parent = fixture.table.records[0];
    message = coordinator_spawn_fixture_request(&fixture);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && !fixture.violation && response.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && response.reserved == 0 && response.reply_token == fixture.parent_reply
        && response.message.type == MICROS_PM_MESSAGE_RESULT
        && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_OK
        && coordinator_spawn_fixture_result_pid(&response.message) == 2
        && fixture.table.records[1].state == MICROS_PM_PROCESS_RUNNING
        && fixture.table.records[1].parent.slot == 0
        && fixture.table.records[1].parent.generation == parent.generation
        && fixture.table.records[1].load_token == 201
        && fixture.table.records[1].mapping_generation == 301
        && fixture.table.last_pid == 2 && fixture.coordinator.last_spawn_token == 2
        && memcmp(&fixture.table.records[0], &parent, sizeof(parent)) == 0
        && fixture.published && fixture.vm_committed && !fixture.image_live
        && !fixture.grant_live && !fixture.coordinator.spawn_pending
        && fixture.coordinator.pending_parent_reply == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

bool test_coordinator_public_failure_results(void)
{
    const uint32_t failures[] = {
        COORDINATOR_MOCK_RESERVE, COORDINATOR_MOCK_GRANT_CREATE,
        COORDINATOR_MOCK_PREPARE_IMAGE, COORDINATOR_MOCK_LOAD,
        COORDINATOR_MOCK_PREPARE_DESCRIPTORS, COORDINATOR_MOCK_PREPARE_EXECUTION,
        COORDINATOR_MOCK_COMMIT_HIDDEN, COORDINATOR_MOCK_ACTIVATE,
    };
    size_t index;

    for (index = 0; index < sizeof(failures) / sizeof(failures[0]); ++index) {
        struct coordinator_spawn_fixture fixture;
        struct micros_ipc_message message;
        struct micros_pm_coordinator_response response;
        enum micros_pm_result expected = MICROS_PM_RESULT_NO_SPACE;

        COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&fixture));
        fixture.fail_step = failures[index];
        if (failures[index] == COORDINATOR_MOCK_PREPARE_IMAGE) {
            expected = MICROS_PM_RESULT_IO;
        } else if (failures[index] == COORDINATOR_MOCK_LOAD) {
            expected = MICROS_PM_RESULT_EXECUTABLE;
        }
        message = coordinator_spawn_fixture_request(&fixture);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_spawn_request(
                &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
                &message, &response
            ) == MICROS_PM_COORDINATOR_OK
            && !fixture.violation && response.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
            && response.reply_token == fixture.parent_reply
            && coordinator_spawn_fixture_result_code(&response.message) == expected
            && coordinator_spawn_fixture_result_pid(&response.message) == 0
            && coordinator_spawn_fixture_resources_are_empty(&fixture)
            && fixture.table.records[1].state == MICROS_PM_PROCESS_FREE
            && fixture.table.last_pid == 2 && fixture.coordinator.last_spawn_token == 2
            && !fixture.coordinator.spawn_pending && !fixture.coordinator.parent_lost
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

bool test_coordinator_public_preflight_results(void)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_ipc_message message;
    struct micros_pm_coordinator_response response;
    struct micros_pm_table snapshot;

    COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&fixture));
    snapshot = fixture.table;
    message = coordinator_spawn_fixture_request(&fixture);
    fixture.parent_grant_error = true;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_GRANT
        && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
        && fixture.coordinator.last_spawn_token == 1 && fixture.trace_count == 0
    );
    fixture.parent_grant_error = false;
    fixture.request[0] = 2;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_MALFORMED
        && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
    );
    fixture.request[0] = 1;
    message.payload[0] = 2;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_BAD_VERSION
        && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
    );
    message = coordinator_spawn_fixture_request(&fixture);
    message.type = UINT32_C(0x1234);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_BAD_TYPE
        && response.message.payload[4] == UINT8_C(0x34)
        && response.message.payload[5] == UINT8_C(0x12)
        && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
    );
    message = coordinator_spawn_fixture_request(&fixture);
    message.source += 2;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_CALLER
        && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
    );
    return true;
}

bool test_coordinator_parent_loss_rollback(void)
{
    const uint32_t cancellations[] = {
        COORDINATOR_MOCK_RESERVE, COORDINATOR_MOCK_GRANT_CREATE,
        COORDINATOR_MOCK_PREPARE_IMAGE, COORDINATOR_MOCK_LOAD,
        COORDINATOR_MOCK_PREPARE_DESCRIPTORS, COORDINATOR_MOCK_PREPARE_EXECUTION,
        COORDINATOR_MOCK_COMMIT_HIDDEN,
    };
    size_t index;

    for (index = 0; index < sizeof(cancellations) / sizeof(cancellations[0]); ++index) {
        struct coordinator_spawn_fixture fixture;
        struct micros_ipc_message message;
        struct micros_pm_coordinator_response response;

        COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&fixture));
        fixture.cancel_step = cancellations[index];
        message = coordinator_spawn_fixture_request(&fixture);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_spawn_request(
                &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
                &message, &response
            ) == MICROS_PM_COORDINATOR_OK
            && !fixture.violation
            && response.kind == MICROS_PM_COORDINATOR_RESPONSE_PARENT_LOST
            && response.reply_token == 0
            && coordinator_spawn_fixture_resources_are_empty(&fixture)
            && fixture.table.records[1].state == MICROS_PM_PROCESS_FREE
            && fixture.table.last_pid == 2 && fixture.coordinator.last_spawn_token == 2
            && !fixture.coordinator.spawn_pending && !fixture.coordinator.parent_lost
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

bool test_coordinator_parent_loss_during_rollback(void)
{
    const uint32_t cleanup[] = {
        COORDINATOR_MOCK_REVERT_HIDDEN, COORDINATOR_MOCK_ABORT_PREPARED,
        COORDINATOR_MOCK_ABORT_DESCRIPTORS, COORDINATOR_MOCK_ABORT_LOAD,
        COORDINATOR_MOCK_RELEASE_IMAGE, COORDINATOR_MOCK_ABORT_RESERVED,
    };
    const struct micros_ipc_message no_reply = {.source = MICROS_ENDPOINT_NONE};
    size_t index;

    for (index = 0; index < sizeof(cleanup) / sizeof(cleanup[0]); ++index) {
        struct coordinator_spawn_fixture fixture;
        struct micros_ipc_message message;
        struct micros_pm_coordinator_response response;
        struct micros_pm_process_record parent;

        COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&fixture));
        parent = fixture.table.records[0];
        fixture.fail_step = COORDINATOR_MOCK_ACTIVATE;
        fixture.cancel_step = cleanup[index];
        message = coordinator_spawn_fixture_request(&fixture);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_spawn_request(
                &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
                &message, &response
            ) == MICROS_PM_COORDINATOR_OK
            && !fixture.violation
            && response.kind == MICROS_PM_COORDINATOR_RESPONSE_PARENT_LOST
            && response.reply_token == 0
            && memcmp(&response.message, &no_reply, sizeof(no_reply)) == 0
            && coordinator_spawn_fixture_resources_are_empty(&fixture)
            && fixture.table.records[1].state == MICROS_PM_PROCESS_FREE
            && memcmp(&fixture.table.records[0], &parent, sizeof(parent)) == 0
            && fixture.table.last_pid == 2 && fixture.coordinator.last_spawn_token == 2
            && !fixture.coordinator.spawn_pending && !fixture.coordinator.parent_lost
            && fixture.coordinator.pending_parent_reply == 0
            && fixture.trace_count >= sizeof(cleanup) / sizeof(cleanup[0])
            && memcmp(&fixture.trace[fixture.trace_count - sizeof(cleanup) / sizeof(cleanup[0])],
                      cleanup, sizeof(cleanup)) == 0
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

bool test_coordinator_public_capacity_and_unknown_grant(void)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_ipc_message message;
    struct micros_pm_coordinator_response response;
    struct micros_pm_coordinator_response sentinel;
    struct micros_pm_table snapshot;
    size_t index;

    COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&fixture));
    message = coordinator_spawn_fixture_request(&fixture);
    fixture.parent_grant_status = -99;
    memset(&sentinel, 0xa5, sizeof(sentinel));
    response = sentinel;
    snapshot = fixture.table;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_ERROR_INVARIANT
        && memcmp(&response, &sentinel, sizeof(response)) == 0
        && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
        && fixture.trace_count == 0
    );
    fixture.parent_grant_status = MICROS_SYSCALL_ABI_OK;
    for (index = 1; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        fixture.table.records[index].generation = UINT32_MAX;
        fixture.table.records[index].state = MICROS_PM_PROCESS_QUARANTINED;
    }
    snapshot = fixture.table;
    COORDINATOR_EXPECT(
        micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        && micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_NO_SPACE
        && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
        && fixture.trace_count == 0 && fixture.coordinator.last_spawn_token == 1
    );
    return true;
}

struct exec_mock_env {
    struct micros_pm_table table;
    struct micros_pm_coordinator coordinator;
    uint8_t request_bytes[MICROS_SPAWN_REQUEST_SIZE_MAX];
    size_t request_size;
    uint64_t expected_stack;
    int32_t vfs_prepare_result;
    int32_t vm_load_result;
    bool fail_reserve_capacity;
    uint32_t reserve_calls;
    uint32_t abort_reserved_calls;
    uint32_t exec_begin_calls;
    uint32_t exec_finish_calls;
    uint32_t vfs_prepare_calls;
    uint32_t vfs_release_calls;
    uint32_t vfs_exec_commit_calls;
    uint32_t vm_exec_load_calls;
    uint32_t vm_exec_commit_calls;
    uint32_t grant_balance;
    bool violation;
};

static uint64_t exec_mock_read_u64(const uint8_t *bytes)
{
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) {
        value |= (uint64_t)bytes[i] << (i * 8);
    }
    return value;
}

static void exec_mock_write_u64(uint8_t *bytes, uint64_t value)
{
    for (size_t i = 0; i < 8; ++i) {
        bytes[i] = (uint8_t)(value >> (i * 8));
    }
}

static micros_runtime_result_t exec_mock_reserve(
    void *ctx, struct micros_pm_reservation_result *result
)
{
    struct exec_mock_env *env = ctx;
    ++env->reserve_calls;
    if (env->fail_reserve_capacity) {
        return MICROS_SYSCALL_ABI_CAPACITY;
    }
    *result = (struct micros_pm_reservation_result){
        .version = MICROS_PM_RESERVATION_VERSION,
        .size = MICROS_PM_RESERVATION_SIZE,
        .transaction = UINT64_C(0x4100) + env->reserve_calls,
    };
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t exec_mock_abort_reserved(void *ctx, uint64_t tx)
{
    struct exec_mock_env *env = ctx;
    (void)tx;
    ++env->abort_reserved_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t exec_mock_exec_begin(
    void *ctx, micros_endpoint_t ep, uint64_t tx, uint64_t load, uint64_t gen
)
{
    struct exec_mock_env *env = ctx;
    if (ep != UINT32_C(0x00001007) || tx == 0 || load != UINT64_C(0x7708) || gen != UINT64_C(0x8801)) {
        env->violation = true;
        return MICROS_SYSCALL_ABI_STATE;
    }
    ++env->exec_begin_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t exec_mock_exec_finish(
    void *ctx, micros_endpoint_t ep, uint64_t tx, uint64_t final_load, uint64_t gen,
    bool stop_on_entry
)
{
    struct exec_mock_env *env = ctx;
    if (ep != UINT32_C(0x00001007) || tx == 0 || final_load != UINT64_C(0x9907)
        || gen != UINT64_C(0x8801) || stop_on_entry) {
        env->violation = true;
        return MICROS_SYSCALL_ABI_STATE;
    }
    ++env->exec_finish_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t exec_mock_grant_create(
    void *ctx, micros_endpoint_t grantee, uintptr_t base, size_t len, uint32_t perms, micros_grant_t *grant
)
{
    struct exec_mock_env *env = ctx;
    (void)grantee;
    (void)base;
    (void)len;
    (void)perms;
    ++env->grant_balance;
    *grant = 55;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t exec_mock_grant_revoke(void *ctx, micros_grant_t grant)
{
    struct exec_mock_env *env = ctx;
    if (grant != 55 || env->grant_balance == 0) {
        env->violation = true;
        return MICROS_SYSCALL_ABI_STALE_GRANT;
    }
    --env->grant_balance;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t exec_mock_grant_copy_from(
    void *ctx, micros_endpoint_t grantor, micros_grant_t grant, size_t off, uintptr_t dst, size_t len
)
{
    struct exec_mock_env *env = ctx;
    if (grantor != UINT32_C(0x00001007) || grant != 99 || off != 0 || len != env->request_size) {
        return MICROS_SYSCALL_ABI_STALE_GRANT;
    }
    memcpy((void *)dst, env->request_bytes, len);
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t exec_mock_call(
    void *ctx, micros_endpoint_t peer, struct micros_ipc_message *msg
)
{
    struct exec_mock_env *env = ctx;
    uint64_t header = exec_mock_read_u64(&msg->payload[0]);
    uint32_t command = (uint32_t)(header >> 32);
    struct micros_ipc_message reply;

    memset(&reply, 0, sizeof(reply));
    reply.source = peer;
    if (peer == env->coordinator.bindings.vfs) {
        reply.type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
        exec_mock_write_u64(&reply.payload[0], MICROS_VFS_PROTOCOL_VERSION | (uint64_t)command << 32);
        if (command == MICROS_VFS_CONTROL_PREPARE_IMAGE) {
            ++env->vfs_prepare_calls;
            exec_mock_write_u64(&reply.payload[8], (uint32_t)env->vfs_prepare_result);
            if (env->vfs_prepare_result == MICROS_VFS_CONTROL_RESULT_OK) {
                exec_mock_write_u64(&reply.payload[16], UINT64_C(0x6101));
                exec_mock_write_u64(&reply.payload[24], (UINT64_C(4096) << 32) | 11);
                exec_mock_write_u64(&reply.payload[32], ((uint64_t)env->request_size << 32) | 12);
            }
        } else if (command == MICROS_VFS_CONTROL_RELEASE_IMAGE) {
            ++env->vfs_release_calls;
            exec_mock_write_u64(&reply.payload[8], (uint32_t)MICROS_VFS_CONTROL_RESULT_OK);
        } else if (command == MICROS_VFS_CONTROL_EXEC_COMMIT) {
            ++env->vfs_exec_commit_calls;
            if (exec_mock_read_u64(&msg->payload[24]) != UINT32_C(0x00001007)
                || exec_mock_read_u64(&msg->payload[32]) != 1) {
                env->violation = true;
            }
            exec_mock_write_u64(&reply.payload[8], (uint32_t)MICROS_VFS_CONTROL_RESULT_OK);
        } else {
            env->violation = true;
        }
    } else if (peer == env->coordinator.bindings.vm) {
        reply.type = MICROS_VM_MESSAGE_PM_CONTROL_RESULT;
        exec_mock_write_u64(&reply.payload[0], MICROS_VM_CONTROL_PROTOCOL_VERSION | (uint64_t)command << 32);
        if (command == MICROS_VM_CONTROL_EXEC_LOAD) {
            ++env->vm_exec_load_calls;
            if (exec_mock_read_u64(&msg->payload[40]) != UINT64_C(0x2207)) {
                env->violation = true;
            }
            exec_mock_write_u64(&reply.payload[8], (uint32_t)env->vm_load_result);
            if (env->vm_load_result == MICROS_VM_CONTROL_RESULT_OK) {
                exec_mock_write_u64(&reply.payload[16], UINT64_C(0x7708));
                exec_mock_write_u64(&reply.payload[24], UINT64_C(0x8801));
                exec_mock_write_u64(&reply.payload[32], MICROS_APPLICATION_ENTRY);
                exec_mock_write_u64(&reply.payload[40], env->expected_stack);
            }
        } else if (command == MICROS_VM_CONTROL_EXEC_COMMIT) {
            ++env->vm_exec_commit_calls;
            if (exec_mock_read_u64(&msg->payload[8]) != UINT32_C(0x00001007)
                || exec_mock_read_u64(&msg->payload[16]) != UINT64_C(0x7708)
                || exec_mock_read_u64(&msg->payload[24]) != UINT64_C(0x8801)
                || exec_mock_read_u64(&msg->payload[32]) != 1
                || exec_mock_read_u64(&msg->payload[40]) != UINT64_C(0x2207)) {
                env->violation = true;
            }
            exec_mock_write_u64(&reply.payload[8], (uint32_t)MICROS_VM_CONTROL_RESULT_OK);
            exec_mock_write_u64(&reply.payload[16], UINT64_C(0x9907));
            exec_mock_write_u64(&reply.payload[24], UINT64_C(0x8801));
        } else {
            env->violation = true;
        }
    } else {
        env->violation = true;
    }
    *msg = reply;
    return MICROS_SYSCALL_ABI_OK;
}

static bool init_exec_mock_env(struct exec_mock_env *env, const char *path)
{
    static const struct micros_pm_coordinator_bindings bindings = {
        .self = UINT32_C(0x00001002),
        .vm = UINT32_C(0x00001001),
        .vfs = UINT32_C(0x00001005),
    };
    const char *args[1] = {path};
    struct micros_spawn_request decoded;
    struct micros_spawn_stack_layout layout;
    struct micros_pm_process_handle init_handle;
    struct micros_pm_command_name init_cmd = {.length = 4, .bytes = "init"};
    struct micros_ipc_message sealed_event;
    uint64_t pid = 0;
    uint64_t reply_token = 0;

    memset(env, 0, sizeof(*env));
    memset(&sealed_event, 0, sizeof(sealed_event));
    sealed_event.source = MICROS_ENDPOINT_NONE;
    sealed_event.type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION;
    sealed_event.payload[0] = (uint8_t)MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED;
    COORDINATOR_EXPECT(
        micros_pm_table_initialize(&env->table) == MICROS_PM_MODEL_OK
        && micros_pm_coordinator_initialize(&env->coordinator, &env->table, &bindings)
            == MICROS_PM_COORDINATOR_OK
        && micros_pm_enable_runtime(&env->table, &sealed_event) == MICROS_PM_MODEL_OK
        && micros_pm_begin_init_named(&env->table, &init_cmd, &init_handle, &pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_reserve_kernel(&env->table, init_handle, 1) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_image(&env->table, init_handle, 2) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_freeze_mappings(&env->table, init_handle, UINT64_C(0x2207), UINT64_C(0x3301))
            == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_descriptors(&env->table, init_handle, 3) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_execution(&env->table, init_handle, 4, UINT32_C(0x00001007))
            == MICROS_PM_MODEL_OK
        && micros_pm_spawn_commit_hidden(&env->table, init_handle, 5) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_activate(&env->table, init_handle, UINT32_C(0x00001007), &reply_token)
            == MICROS_PM_MODEL_OK
        && micros_spawn_request_build(
            env->request_bytes, sizeof(env->request_bytes), path, args, 1, NULL, 0, NULL, 0,
            &env->request_size
        ) == MICROS_SPAWN_REQUEST_BUILD_OK
        && micros_spawn_request_decode(env->request_bytes, env->request_size, &decoded)
            == MICROS_SPAWN_REQUEST_OK
        && micros_spawn_stack_layout_plan(&decoded, &layout) == MICROS_SPAWN_STACK_LAYOUT_OK
    );
    env->expected_stack = MICROS_APPLICATION_STACK_TOP - layout.occupied_size;
    return true;
}

bool test_coordinator_exec_rollback_and_commit(void)
{
    static const struct micros_pm_coordinator_backend backend = {
        .reserve = exec_mock_reserve,
        .abort_reserved = exec_mock_abort_reserved,
        .exec_begin = exec_mock_exec_begin,
        .exec_finish = exec_mock_exec_finish,
        .grant_create = exec_mock_grant_create,
        .grant_revoke = exec_mock_grant_revoke,
        .grant_copy_from = exec_mock_grant_copy_from,
        .call = exec_mock_call,
    };
    struct exec_mock_env env;
    struct micros_ipc_message req;
    struct micros_pm_coordinator_response resp;

    /* 0. EXEC rejected with BUSY while shutdown is in progress (SOM-27). */
    COORDINATOR_EXPECT(init_exec_mock_env(&env, "/bin/sh"));
    env.coordinator.shutdown_phase = MICROS_PM_SHUTDOWN_PHASE_GRACE;
    memset(&req, 0, sizeof(req));
    req.source = UINT32_C(0x00001007);
    req.type = MICROS_PM_MESSAGE_EXEC;
    req.reply_token = UINT64_C(0x500);
    exec_mock_write_u64(&req.payload[0], MICROS_PM_PROTOCOL_VERSION);
    exec_mock_write_u64(&req.payload[8], ((uint64_t)env.request_size << 32) | 99);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exec_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_BUSY
        && env.reserve_calls == 0 && env.vfs_prepare_calls == 0
    );

    /* 1. VFS NOT_FOUND rolls back kernel reservation and replies NOT_FOUND. */
    COORDINATOR_EXPECT(init_exec_mock_env(&env, "/bin/missing"));
    env.vfs_prepare_result = MICROS_VFS_CONTROL_RESULT_NOT_FOUND;
    memset(&req, 0, sizeof(req));
    req.source = UINT32_C(0x00001007);
    req.type = MICROS_PM_MESSAGE_EXEC;
    req.reply_token = UINT64_C(0x501);
    exec_mock_write_u64(&req.payload[0], MICROS_PM_PROTOCOL_VERSION);
    exec_mock_write_u64(&req.payload[8], ((uint64_t)env.request_size << 32) | 99);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exec_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_NOT_FOUND
        && env.reserve_calls == 1 && env.abort_reserved_calls == 1
        && env.vfs_prepare_calls == 1 && env.vfs_release_calls == 0
        && env.vm_exec_load_calls == 0 && env.exec_begin_calls == 0
        && env.grant_balance == 0
        && env.table.records[0].load_token == UINT64_C(0x2207)
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );

    /* 2. VM EXECUTABLE rolls back VFS image + kernel reservation and replies EXECUTABLE. */
    COORDINATOR_EXPECT(init_exec_mock_env(&env, "/bin/badelf"));
    env.vfs_prepare_result = MICROS_VFS_CONTROL_RESULT_OK;
    env.vm_load_result = MICROS_VM_CONTROL_RESULT_EXECUTABLE;
    exec_mock_write_u64(&req.payload[8], ((uint64_t)env.request_size << 32) | 99);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exec_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_EXECUTABLE
        && env.reserve_calls == 1 && env.abort_reserved_calls == 1
        && env.vfs_prepare_calls == 1 && env.vfs_release_calls == 1
        && env.vm_exec_load_calls == 1 && env.exec_begin_calls == 0
        && env.grant_balance == 0
        && env.table.records[0].load_token == UINT64_C(0x2207)
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );

    /* 3. Full 8-phase commit updates load_token, mapping_generation, command, returns EXEC_COMMITTED! */
    COORDINATOR_EXPECT(init_exec_mock_env(&env, "/bin/echo"));
    env.vfs_prepare_result = MICROS_VFS_CONTROL_RESULT_OK;
    env.vm_load_result = MICROS_VM_CONTROL_RESULT_OK;
    exec_mock_write_u64(&req.payload[8], ((uint64_t)env.request_size << 32) | 99);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exec_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_EXEC_COMMITTED
        && resp.reply_token == 0
        && env.reserve_calls == 1 && env.abort_reserved_calls == 0
        && env.vfs_prepare_calls == 1 && env.vfs_release_calls == 0
        && env.vm_exec_load_calls == 1 && env.exec_begin_calls == 1
        && env.vfs_exec_commit_calls == 1 && env.vm_exec_commit_calls == 1
        && env.exec_finish_calls == 1 && env.grant_balance == 0
        && env.table.records[0].pid == 1
        && env.table.records[0].endpoint == UINT32_C(0x00001007)
        && env.table.records[0].load_token == UINT64_C(0x9907)
        && env.table.records[0].mapping_generation == UINT64_C(0x8801)
        && env.table.records[0].command.length == 4
        && memcmp(env.table.records[0].command.bytes, "echo", 4) == 0
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

struct fork_mock_env {
    struct micros_pm_table table;
    struct micros_pm_coordinator coordinator;
    enum micros_vm_control_result vm_fork_static_result;
    enum micros_vm_control_result vm_fork_dynamic_result;
    enum micros_vfs_control_result vfs_fork_result;
    micros_runtime_result_t prepare_fork_result;
    uint32_t reserve_calls;
    uint32_t abort_reserved_calls;
    uint32_t prepare_fork_calls;
    uint32_t abort_prepared_calls;
    uint32_t activate_calls;
    uint32_t vm_fork_static_calls;
    uint32_t vm_fork_dynamic_calls;
    uint32_t vm_abort_calls;
    uint32_t vm_commit_calls;
    uint32_t vfs_fork_calls;
    uint32_t vfs_exit_calls;
    bool violation;
};

static micros_runtime_result_t fork_mock_reserve(
    void *ctx, struct micros_pm_reservation_result *result
)
{
    struct fork_mock_env *env = ctx;
    ++env->reserve_calls;
    *result = (struct micros_pm_reservation_result){
        .version = MICROS_PM_RESERVATION_VERSION,
        .size = MICROS_PM_RESERVATION_SIZE,
        .transaction = UINT64_C(0x501),
    };
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t fork_mock_abort_reserved(void *ctx, uint64_t tx)
{
    struct fork_mock_env *env = ctx;
    if (tx != UINT64_C(0x501)) {
        env->violation = true;
    }
    ++env->abort_reserved_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t fork_mock_prepare_fork(
    void *ctx, uint64_t tx, uint64_t load_token, uint64_t gen,
    micros_endpoint_t parent_ep, uint64_t child_pid,
    struct micros_pm_prepared_result *result
)
{
    struct fork_mock_env *env = ctx;
    ++env->prepare_fork_calls;
    if (tx != UINT64_C(0x501) || load_token != UINT64_C(0x6608)
        || gen != UINT64_C(0x7701) || parent_ep != UINT32_C(0x00001007)
        || child_pid != 2) {
        env->violation = true;
    }
    if (env->prepare_fork_result != MICROS_SYSCALL_ABI_OK) {
        return env->prepare_fork_result;
    }
    *result = (struct micros_pm_prepared_result){
        .version = MICROS_PM_PREPARED_VERSION,
        .size = MICROS_PM_PREPARED_SIZE,
        .prepared_token = UINT64_C(0x8801),
        .endpoint = UINT32_C(0x00002008),
    };
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t fork_mock_abort_prepared(
    void *ctx, uint64_t tx, uint64_t load_token, uint64_t gen, uint64_t prepared
)
{
    struct fork_mock_env *env = ctx;
    if (tx != UINT64_C(0x501) || load_token != UINT64_C(0x6608)
        || gen != UINT64_C(0x7701) || prepared != UINT64_C(0x8801)) {
        env->violation = true;
    }
    ++env->abort_prepared_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t fork_mock_activate(
    void *ctx, uint64_t tx, uint64_t load_token, uint64_t gen, uint64_t prepared
)
{
    struct fork_mock_env *env = ctx;
    if (tx != UINT64_C(0x501) || load_token != UINT64_C(0x6608)
        || gen != UINT64_C(0x7701) || prepared != UINT64_C(0x8801)) {
        env->violation = true;
    }
    ++env->activate_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t fork_mock_call(
    void *ctx, micros_endpoint_t peer, struct micros_ipc_message *msg
)
{
    struct fork_mock_env *env = ctx;
    uint64_t header = exec_mock_read_u64(&msg->payload[0]);
    uint32_t cmd = (uint32_t)(header >> 32);

    memset(msg, 0, sizeof(*msg));
    msg->source = peer;
    if (peer == env->coordinator.bindings.vm) {
        msg->type = MICROS_VM_MESSAGE_PM_CONTROL_RESULT;
        exec_mock_write_u64(&msg->payload[0], MICROS_VM_CONTROL_PROTOCOL_VERSION | (uint64_t)cmd << 32);
        if (cmd == MICROS_VM_CONTROL_FORK_STATIC) {
            ++env->vm_fork_static_calls;
            exec_mock_write_u64(&msg->payload[8], (uint32_t)env->vm_fork_static_result);
            if (env->vm_fork_static_result == MICROS_VM_CONTROL_RESULT_OK) {
                exec_mock_write_u64(&msg->payload[16], UINT64_C(0x6608));
                exec_mock_write_u64(&msg->payload[24], UINT64_C(0x7701));
            }
        } else if (cmd == MICROS_VM_CONTROL_FORK_DYNAMIC) {
            ++env->vm_fork_dynamic_calls;
            exec_mock_write_u64(&msg->payload[8], (uint32_t)env->vm_fork_dynamic_result);
        } else if (cmd == MICROS_VM_CONTROL_ABORT_LOAD) {
            ++env->vm_abort_calls;
            exec_mock_write_u64(&msg->payload[8], (uint32_t)MICROS_VM_CONTROL_RESULT_OK);
        } else if (cmd == MICROS_VM_CONTROL_COMMIT_LOAD) {
            ++env->vm_commit_calls;
            exec_mock_write_u64(&msg->payload[8], (uint32_t)MICROS_VM_CONTROL_RESULT_OK);
        } else {
            env->violation = true;
        }
    } else if (peer == env->coordinator.bindings.vfs) {
        msg->type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
        exec_mock_write_u64(&msg->payload[0], MICROS_VFS_PROTOCOL_VERSION | (uint64_t)cmd << 32);
        if (cmd == MICROS_VFS_CONTROL_FORK_PROCESS) {
            ++env->vfs_fork_calls;
            exec_mock_write_u64(&msg->payload[8], (uint32_t)env->vfs_fork_result);
        } else if (cmd == MICROS_VFS_CONTROL_EXIT_PROCESS) {
            ++env->vfs_exit_calls;
            exec_mock_write_u64(&msg->payload[8], (uint32_t)MICROS_VFS_CONTROL_RESULT_OK);
        } else {
            env->violation = true;
        }
    } else {
        env->violation = true;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static bool init_fork_mock_env(struct fork_mock_env *env)
{
    struct micros_pm_coordinator_bindings bindings = {
        .self = UINT32_C(0x00001002),
        .vm = UINT32_C(0x00001001),
        .vfs = UINT32_C(0x00001005),
    };
    struct micros_pm_process_handle parent;
    struct micros_ipc_message sealed_event;
    uint64_t pid = 0;
    uint64_t reply_token = 0;

    memset(env, 0, sizeof(*env));
    memset(&sealed_event, 0, sizeof(sealed_event));
    sealed_event.source = MICROS_ENDPOINT_NONE;
    sealed_event.type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION;
    sealed_event.payload[0] = (uint8_t)MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED;
    env->vm_fork_static_result = MICROS_VM_CONTROL_RESULT_OK;
    env->vm_fork_dynamic_result = MICROS_VM_CONTROL_RESULT_OK;
    env->vfs_fork_result = MICROS_VFS_CONTROL_RESULT_OK;
    env->prepare_fork_result = MICROS_SYSCALL_ABI_OK;
    COORDINATOR_EXPECT(
        micros_pm_table_initialize(&env->table) == MICROS_PM_MODEL_OK
        && micros_pm_coordinator_initialize(&env->coordinator, &env->table, &bindings)
            == MICROS_PM_COORDINATOR_OK
        && micros_pm_enable_runtime(&env->table, &sealed_event) == MICROS_PM_MODEL_OK
        && micros_pm_begin_init(&env->table, &parent, &pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_reserve_kernel(&env->table, parent, 11) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_image(&env->table, parent, 12) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_freeze_mappings(&env->table, parent, UINT64_C(0x2207), UINT64_C(0x3301))
            == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_descriptors(&env->table, parent, 13) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_execution(&env->table, parent, 14, UINT32_C(0x00001007))
            == MICROS_PM_MODEL_OK
        && micros_pm_spawn_commit_hidden(&env->table, parent, 15) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_activate(&env->table, parent, UINT32_C(0x00001007), &reply_token)
            == MICROS_PM_MODEL_OK
    );
    return true;
}

bool test_coordinator_fork_rollback_and_commit(void)
{
    struct fork_mock_env env;
    struct micros_pm_coordinator_backend backend = {
        .reserve = fork_mock_reserve,
        .abort_reserved = fork_mock_abort_reserved,
        .prepare_fork = fork_mock_prepare_fork,
        .abort_prepared = fork_mock_abort_prepared,
        .activate = fork_mock_activate,
        .call = fork_mock_call,
    };
    struct micros_ipc_message req;
    struct micros_pm_coordinator_response resp;

    memset(&req, 0, sizeof(req));
    req.source = UINT32_C(0x00001007);
    req.type = MICROS_PM_MESSAGE_FORK;
    req.reply_token = UINT64_C(0x7001);
    exec_mock_write_u64(&req.payload[0], MICROS_PM_PROTOCOL_VERSION);

    /* 1. VM FORK_STATIC STATE (e.g. legacy file page) rolls back reservation cleanly. */
    COORDINATOR_EXPECT(init_fork_mock_env(&env));
    env.vm_fork_static_result = MICROS_VM_CONTROL_RESULT_STATE;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fork_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_STATE
        && env.reserve_calls == 1 && env.abort_reserved_calls == 1
        && env.vm_fork_static_calls == 1 && env.prepare_fork_calls == 0
        && env.table.last_pid == 1
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );

    /* 2. Kernel PREPARE_FORK STATE rolls back VM load + reservation cleanly. */
    COORDINATOR_EXPECT(init_fork_mock_env(&env));
    env.prepare_fork_result = MICROS_SYSCALL_ABI_STATE;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fork_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_STATE
        && env.vm_abort_calls == 1 && env.abort_reserved_calls == 1
        && env.abort_prepared_calls == 0 && env.vfs_fork_calls == 0
        && env.table.last_pid == 1
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );

    /* 3. VFS FORK_PROCESS NO_SPACE rolls back prepared + VM load + reservation cleanly. */
    COORDINATOR_EXPECT(init_fork_mock_env(&env));
    env.vfs_fork_result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fork_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_NO_SPACE
        && env.abort_prepared_calls == 1 && env.vm_abort_calls == 1
        && env.abort_reserved_calls == 1 && env.vfs_exit_calls == 0
        && env.table.last_pid == 1
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );

    /* 4. VM FORK_DYNAMIC NO_SPACE rolls back VFS child + prepared + VM load + reservation! */
    COORDINATOR_EXPECT(init_fork_mock_env(&env));
    env.vm_fork_dynamic_result = MICROS_VM_CONTROL_RESULT_NO_SPACE;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fork_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_NO_SPACE
        && env.vfs_exit_calls == 1 && env.abort_prepared_calls == 1
        && env.vm_abort_calls == 1 && env.abort_reserved_calls == 1
        && env.activate_calls == 0
        && env.table.last_pid == 1
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );

    /* 5. Full 6-phase fork commit activates child, commits VM load, adds PM child, replies pid=2! */
    COORDINATOR_EXPECT(init_fork_mock_env(&env));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fork_request(&env.coordinator, &backend, &env, &req, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !env.violation
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && resp.reply_token == UINT64_C(0x7001)
        && coordinator_spawn_fixture_result_code(&resp.message) == MICROS_PM_RESULT_OK
        && exec_mock_read_u64(&resp.message.payload[16]) == 2
        && env.reserve_calls == 1 && env.vm_fork_static_calls == 1
        && env.prepare_fork_calls == 1 && env.vfs_fork_calls == 1
        && env.vm_fork_dynamic_calls == 1 && env.activate_calls == 1
        && env.vm_commit_calls == 1
        && env.table.last_pid == 2
        && env.table.records[1].state == MICROS_PM_PROCESS_RUNNING
        && env.table.records[1].pid == 2
        && env.table.records[1].endpoint == UINT32_C(0x00002008)
        && env.table.records[1].load_token == UINT64_C(0x6608)
        && env.table.records[1].mapping_generation == UINT64_C(0x7701)
        && env.table.records[1].command.length == env.table.records[0].command.length
        && memcmp(
            env.table.records[1].command.bytes,
            env.table.records[0].command.bytes,
            env.table.records[0].command.length
        ) == 0
        && micros_pm_table_validate(&env.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

bool test_coordinator_parent_loss_after_publication(void)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_ipc_message message;
    struct micros_pm_coordinator_response response;
    size_t index;

    COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&fixture));
    fixture.cancel_step = COORDINATOR_MOCK_ACTIVATE;
    message = coordinator_spawn_fixture_request(&fixture);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_spawn_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && !fixture.violation && response.kind == MICROS_PM_COORDINATOR_RESPONSE_PARENT_LOST
        && response.reply_token == 0 && fixture.published && fixture.vm_committed
        && !fixture.image_live && fixture.vfs_process_live
        && fixture.table.records[1].state == MICROS_PM_PROCESS_RUNNING
        && fixture.table.records[1].load_token == 201
        && !fixture.coordinator.spawn_pending && !fixture.coordinator.parent_lost
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    for (index = 0; index < fixture.trace_count; ++index) {
        COORDINATOR_EXPECT(fixture.trace[index] <= COORDINATOR_MOCK_RELEASE_IMAGE);
    }
    return true;
}
