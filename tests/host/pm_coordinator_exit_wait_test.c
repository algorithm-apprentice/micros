#include "servers/pm/pm_coordinator_internal.h"
#include "tests/host/pm_coordinator_spawn_fixture.h"
#include "micros/tty.h"

static struct micros_ipc_message exit_wait_test_message(
    micros_endpoint_t source, uint32_t type, uint64_t token, uint64_t value
)
{
    struct micros_ipc_message message;

    memset(&message, 0, sizeof(message));
    message.source = source;
    message.type = type;
    message.reply_token = token;
    spawn_fixture_write_word(&message.payload[0], MICROS_PM_PROTOCOL_VERSION);
    if (type == MICROS_PM_MESSAGE_WAIT) {
        spawn_fixture_write_word(&message.payload[8], value);
    } else {
        spawn_fixture_write_word(&message.payload[8], (uint32_t)value);
    }
    return message;
}

static bool exit_wait_test_running_child(struct coordinator_spawn_fixture *fixture)
{
    struct micros_ipc_message request;
    struct micros_pm_coordinator_response response;

    COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(fixture));
    request = coordinator_spawn_fixture_request(fixture);
    COORDINATOR_EXPECT(micros_pm_coordinator_spawn_request(
        &fixture->coordinator, coordinator_spawn_fixture_backend(), fixture,
        &request, &response
    ) == MICROS_PM_COORDINATOR_OK);
    fixture->trace_count = 0;
    return true;
}

bool test_coordinator_exit_and_blocked_wait(void)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_ipc_message message;
    struct micros_pm_coordinator_response response;
    const uint32_t expected[] = {
        COORDINATOR_MOCK_EXIT_BEGIN, COORDINATOR_MOCK_VFS_EXIT,
        COORDINATOR_MOCK_EXIT_DETACH, COORDINATOR_MOCK_VM_EXIT,
        COORDINATOR_MOCK_RELEASE_PROCESS, COORDINATOR_MOCK_WAIT_REPLY,
    };

    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    message = exit_wait_test_message(fixture.table.records[0].endpoint,
                                     MICROS_PM_MESSAGE_WAIT, 901, 2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && response.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
        && fixture.reply_count == 0 && fixture.table.records[0].wait.reply_token == 901
    );
    message = exit_wait_test_message(fixture.table.records[1].endpoint,
                                     MICROS_PM_MESSAGE_EXIT, 778, (uint32_t)-17);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exit_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && response.kind == MICROS_PM_COORDINATOR_RESPONSE_EXIT_ACCEPTED
        && response.reply_token == 0 && !fixture.violation
        && fixture.reply_count == 1 && fixture.replies[0] == 901 && fixture.reply_pids[0] == 2
        && fixture.table.records[1].state == MICROS_PM_PROCESS_FREE
        && !fixture.table.records[0].wait.active
        && coordinator_spawn_fixture_resources_are_empty(&fixture)
        && fixture.trace_count == sizeof(expected) / sizeof(expected[0])
        && memcmp(fixture.trace, expected, sizeof(expected)) == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

bool test_coordinator_exit_failure_boundaries(void)
{
    const uint32_t failures[] = {
        COORDINATOR_MOCK_EXIT_BEGIN, COORDINATOR_MOCK_VFS_EXIT,
        COORDINATOR_MOCK_EXIT_DETACH, COORDINATOR_MOCK_VM_EXIT,
        COORDINATOR_MOCK_RELEASE_PROCESS,
    };
    size_t index;

    for (index = 0; index < sizeof(failures) / sizeof(failures[0]); ++index) {
        struct coordinator_spawn_fixture fixture;
        struct micros_ipc_message message;
        struct micros_pm_coordinator_response response;
        struct micros_pm_coordinator_response sentinel;
        struct micros_pm_table snapshot;

        COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
        fixture.fail_step = failures[index];
        snapshot = fixture.table;
        memset(&sentinel, 0xa5, sizeof(sentinel));
        response = sentinel;
        message = exit_wait_test_message(fixture.table.records[1].endpoint,
                                         MICROS_PM_MESSAGE_EXIT, 778, 23);
        if (failures[index] == COORDINATOR_MOCK_EXIT_BEGIN) {
            COORDINATOR_EXPECT(
                micros_pm_coordinator_exit_request(
                    &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
                    &message, &response
                ) == MICROS_PM_COORDINATOR_OK
                && response.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
                && coordinator_spawn_fixture_result_code(&response.message) == MICROS_PM_RESULT_STATE
                && memcmp(&fixture.table, &snapshot, sizeof(snapshot)) == 0
                && !fixture.stopped && fixture.published
            );
        } else {
            COORDINATOR_EXPECT(
                micros_pm_coordinator_exit_request(
                    &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
                    &message, &response
                ) == MICROS_PM_COORDINATOR_ERROR_INVARIANT
                && memcmp(&response, &sentinel, sizeof(response)) == 0
                && fixture.stopped && fixture.exit_token_live
                && fixture.table.records[1].state == MICROS_PM_PROCESS_EXITING
                && fixture.reply_count == 0
            );
        }
        COORDINATOR_EXPECT(!fixture.violation);
    }
    return true;
}

bool test_coordinator_immediate_wait_reply_restore(void)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_ipc_message message;
    struct micros_pm_coordinator_response response;

    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    message = exit_wait_test_message(fixture.table.records[1].endpoint,
                                     MICROS_PM_MESSAGE_EXIT, 778, 7);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exit_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[1].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.reply_count == 0 && coordinator_spawn_fixture_resources_are_empty(&fixture)
    );
    fixture.fail_reply = 901;
    message = exit_wait_test_message(fixture.table.records[0].endpoint,
                                     MICROS_PM_MESSAGE_WAIT, 901, 2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
        && response.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_REPLY_COMPLETED
        && fixture.reply_count == 1 && fixture.replies[0] == 901
        && fixture.table.records[1].state == MICROS_PM_PROCESS_ZOMBIE
        && !fixture.table.records[1].reap_pending && fixture.table.records[0].wait.active
        && !fixture.table.records[0].wait.result_ready
        && fixture.table.records[0].wait.reply_token == 901
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

static bool exit_wait_test_add_child(
    struct micros_pm_table *table, struct micros_pm_process_handle parent,
    micros_endpoint_t endpoint, struct micros_pm_process_handle *child
)
{
    uint64_t pid;
    uint64_t reply;

    COORDINATOR_EXPECT(
        micros_pm_begin_spawn(table, parent, 42, child, &pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_reserve_kernel(table, *child, 1000 + pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_image(table, *child, 5000 + pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_freeze_mappings(table, *child, 2000 + pid, 3000 + pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_descriptors(table, *child, 6000 + pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_prepare_execution(table, *child, 4000 + pid, endpoint) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_commit_hidden(table, *child, 8000 + pid) == MICROS_PM_MODEL_OK
        && micros_pm_spawn_activate(table, *child, endpoint, &reply) == MICROS_PM_MODEL_OK
        && reply == 42
    );
    return true;
}

static bool coordinator_nested_reply_case(uint64_t failed_token)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_pm_process_handle init = {0, 0, 1};
    struct micros_pm_process_handle c;
    struct micros_pm_process_handle a;
    struct micros_pm_process_handle b;
    struct micros_pm_wait_outcomes outcomes;
    struct micros_ipc_message message;
    struct micros_pm_coordinator_response response;
    const micros_endpoint_t base = UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS;

    COORDINATOR_EXPECT(
        coordinator_spawn_fixture_initialize_parent(&fixture)
        && exit_wait_test_add_child(&fixture.table, init, base | 7, &c)
        && exit_wait_test_add_child(&fixture.table, c, base | 8, &a)
        && exit_wait_test_add_child(&fixture.table, a, base | 9, &b)
        && micros_pm_exit_begin(&fixture.table, b, 888, MICROS_PM_EXIT_NORMAL, 9,
                                &(struct micros_pm_exit_effects){0}) == MICROS_PM_MODEL_OK
        && micros_pm_exit_detach(&fixture.table, b, 888) == MICROS_PM_MODEL_OK
        && micros_pm_exit_release_vm(&fixture.table, b, 888) == MICROS_PM_MODEL_OK
        && micros_pm_exit_release_process(&fixture.table, b, 888, &outcomes) == MICROS_PM_MODEL_OK
        && outcomes.count == 0
    );
    message = exit_wait_test_message(fixture.table.records[0].endpoint,
                                     MICROS_PM_MESSAGE_WAIT, 901, 0);
    COORDINATOR_EXPECT(micros_pm_coordinator_wait_request(
        &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture, &message, &response
    ) == MICROS_PM_COORDINATOR_OK && response.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED);
    message = exit_wait_test_message(fixture.table.records[c.slot].endpoint,
                                     MICROS_PM_MESSAGE_WAIT, 902, fixture.table.records[a.slot].pid);
    COORDINATOR_EXPECT(micros_pm_coordinator_wait_request(
        &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture, &message, &response
    ) == MICROS_PM_COORDINATOR_OK && response.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED);
    fixture.child_slot = a.slot;
    fixture.published = true;
    fixture.execution_live = true;
    fixture.vm_committed = true;
    fixture.vfs_process_live = true;
    fixture.descriptors_live = true;
    fixture.fail_reply = failed_token;
    message = exit_wait_test_message(fixture.table.records[a.slot].endpoint,
                                     MICROS_PM_MESSAGE_EXIT, 778, (uint32_t)-17);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exit_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &message, &response
        ) == MICROS_PM_COORDINATOR_OK
    );
    if (fixture.reply_count != 2 || fixture.replies[0] != 902 || fixture.replies[1] != 901) {
        fprintf(stderr, "PM02_PARENT_ORDER count=%zu first=%llu second=%llu expected-first=902 expected-second=901\n",
                fixture.reply_count, (unsigned long long)fixture.replies[0], (unsigned long long)fixture.replies[1]);
        return false;
    }
    COORDINATOR_EXPECT(
        !fixture.violation && response.kind == MICROS_PM_COORDINATOR_RESPONSE_EXIT_ACCEPTED
        && fixture.reply_pids[0] == 3 && fixture.reply_pids[1] == 4
        && fixture.table.records[a.slot].state
            == (failed_token == 902 ? MICROS_PM_PROCESS_ZOMBIE : MICROS_PM_PROCESS_FREE)
        && fixture.table.records[b.slot].state
            == (failed_token == 901 ? MICROS_PM_PROCESS_ZOMBIE : MICROS_PM_PROCESS_FREE)
        && fixture.table.records[b.slot].parent.slot == 0 && !fixture.table.records[b.slot].reap_pending
        && fixture.table.records[0].wait.active == (failed_token == 901)
        && !fixture.table.records[0].wait.result_ready
        && fixture.table.records[c.slot].wait.active == (failed_token == 902)
        && !fixture.table.records[c.slot].wait.result_ready
        && !fixture.table.records[a.slot].reap_pending
        && coordinator_spawn_fixture_resources_are_empty(&fixture)
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

static bool coordinator_fault_exit_wakes_waiter(void)
{
    struct coordinator_spawn_fixture fixture;
    struct micros_ipc_message wait_msg;
    struct micros_pm_coordinator_response response;

    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    wait_msg = exit_wait_test_message(
        fixture.table.records[0].endpoint, MICROS_PM_MESSAGE_WAIT, 910, 2
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            &wait_msg, &response
        ) == MICROS_PM_COORDINATOR_OK
        && response.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &fixture.coordinator, coordinator_spawn_fixture_backend(), &fixture,
            fixture.table.records[1].endpoint, 15
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.reply_count == 1
        && fixture.replies[0] == 910
        && fixture.table.records[1].state == MICROS_PM_PROCESS_FREE
        && coordinator_spawn_fixture_resources_are_empty(&fixture)
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

struct signal_mock_ctx {
    struct micros_pm_coordinator *coordinator;
    uint32_t stage_count;
    uint32_t replies_at_last_stage;
    micros_endpoint_t last_stage_ep;
    struct micros_pm_signal_delivery last_stage;
    uint32_t stop_count;
    bool last_stop_value;
    uint32_t vfs_interrupt_count;
    micros_endpoint_t last_vfs_interrupt_ep;
    uint64_t last_vfs_interrupt_mode;
    uint32_t reply_count;
    uint64_t last_reply_token;
    struct micros_ipc_message last_reply;
    uint32_t kill_count;
    uint64_t return_saved_mask;
    micros_runtime_result_t next_return_status;
    bool stage_busy;
    int32_t check_tty_result;
    micros_endpoint_t pending_bg_ttin_ep;
    uint64_t pending_bg_ttin_flags;
    uint32_t bg_ttin_reply_io_count;
    uint32_t bg_ttin_reply_eintr_count;
    uint32_t bg_ttin_reply_allow_count;
    uint32_t vfs_sync_count;
    uint64_t pty_session;
    uint64_t pty_foreground;
    uint64_t pty_signals;
    uint64_t mock_mono_ns;
    uint64_t mock_cpu_ns;
    uint64_t mock_boot_ns;
    uint32_t vfs_clock_sync_count;
    int64_t last_vfs_clock_offset;
    uint64_t last_armed_ns;
    uint32_t arm_count;
    uint32_t stage_log_count;
    uint32_t stage_log_signos[8];
};

static micros_runtime_result_t sig_mock_clock_read(
    void *ctx_ptr, micros_endpoint_t ep, struct micros_pm_clock_info *info
)
{
    struct signal_mock_ctx *ctx = ctx_ptr;

    memset(info, 0, sizeof(*info));
    info->version = MICROS_PM_CLOCK_INFO_VERSION;
    info->size = MICROS_PM_CLOCK_INFO_SIZE;
    info->monotonic_ns = ctx->mock_mono_ns;
    info->process_cpu_ns = ep != 0 ? ctx->mock_cpu_ns : 0;
    info->boot_ns = ctx->mock_boot_ns;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_timer_arm(void *ctx_ptr, uint64_t deadline_ns)
{
    struct signal_mock_ctx *ctx = ctx_ptr;

    ++ctx->arm_count;
    ctx->last_armed_ns = deadline_ns;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_stage(
    void *ctx_ptr, micros_endpoint_t ep, const struct micros_pm_signal_delivery *delivery
)
{
    struct signal_mock_ctx *ctx = ctx_ptr;

    if (ctx->stage_busy) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    ++ctx->stage_count;
    ctx->replies_at_last_stage = ctx->reply_count;
    if (ctx->stage_log_count < 8) {
        ctx->stage_log_signos[ctx->stage_log_count++] = delivery->signo;
    }
    ctx->last_stage_ep = ep;
    ctx->last_stage = *delivery;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_return(
    void *ctx_ptr, micros_endpoint_t ep, uint64_t frame_sp,
    struct micros_pm_signal_return_result *res
)
{
    struct signal_mock_ctx *ctx = ctx_ptr;

    (void)ep;
    (void)frame_sp;
    if (ctx->next_return_status != MICROS_SYSCALL_ABI_OK) {
        return ctx->next_return_status;
    }
    memset(res, 0, sizeof(*res));
    res->version = MICROS_PM_SIGNAL_RETURN_VERSION;
    res->size = MICROS_PM_SIGNAL_RETURN_SIZE;
    res->saved_mask = ctx->return_saved_mask;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_stop(void *ctx_ptr, micros_endpoint_t ep, bool stop)
{
    struct signal_mock_ctx *ctx = ctx_ptr;

    (void)ep;
    ++ctx->stop_count;
    ctx->last_stop_value = stop;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_kill_begin(
    void *ctx_ptr, micros_endpoint_t ep, struct micros_pm_exit_begin_result *res
)
{
    struct signal_mock_ctx *ctx = ctx_ptr;

    (void)ep;
    ++ctx->kill_count;
    memset(res, 0, sizeof(*res));
    res->version = MICROS_PM_EXIT_BEGIN_VERSION;
    res->size = MICROS_PM_EXIT_BEGIN_SIZE;
    res->exit_token = 800U + ctx->kill_count;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_exit_detach(
    void *ctx_ptr, uint64_t token, micros_endpoint_t ep
)
{
    (void)ctx_ptr;
    (void)token;
    (void)ep;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_release(void *ctx_ptr, uint64_t token)
{
    (void)ctx_ptr;
    (void)token;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_call(
    void *ctx_ptr, micros_endpoint_t peer, struct micros_ipc_message *msg
)
{
    struct signal_mock_ctx *ctx = ctx_ptr;
    uint32_t cmd = (uint32_t)msg->payload[4] | ((uint32_t)msg->payload[5] << 8)
        | ((uint32_t)msg->payload[6] << 16) | ((uint32_t)msg->payload[7] << 24);
    uint32_t version = peer == ctx->coordinator->bindings.vfs
        ? MICROS_VFS_PROTOCOL_VERSION : MICROS_VM_CONTROL_PROTOCOL_VERSION;
    uint32_t rep_type = peer == ctx->coordinator->bindings.vfs
        ? MICROS_VFS_MESSAGE_PM_CONTROL_RESULT : MICROS_VM_MESSAGE_PM_CONTROL_RESULT;

    int32_t status_code = 0;
    uint64_t out0 = 0;
    uint64_t out1 = 0;
    uint64_t out2 = 0;

    if (peer == ctx->coordinator->bindings.vfs) {
        if (cmd == MICROS_VFS_CONTROL_INTERRUPT_PROCESS) {
            ++ctx->vfs_interrupt_count;
            ctx->last_vfs_interrupt_mode = (uint32_t)msg->payload[8]
                | ((uint32_t)msg->payload[9] << 8)
                | ((uint32_t)msg->payload[10] << 16)
                | ((uint32_t)msg->payload[11] << 24);
            ctx->last_vfs_interrupt_ep = (uint32_t)msg->payload[16]
                | ((uint32_t)msg->payload[17] << 8)
                | ((uint32_t)msg->payload[18] << 16)
                | ((uint32_t)msg->payload[19] << 24);
        } else if (cmd == MICROS_VFS_CONTROL_CHECK_TTY) {
            status_code = ctx->check_tty_result;
            out0 = ctx->pty_session;
            out1 = ctx->pty_foreground;
        } else if (cmd == MICROS_VFS_CONTROL_PTY_JOB && ctx->pty_signals != 0) {
            out0 = ctx->pty_session;
            out1 = ctx->pty_foreground;
            out2 = ctx->pty_signals;
            ctx->pty_signals = 0;
        } else if (cmd == MICROS_VFS_CONTROL_SYNC_JOB_STATE) {
            ++ctx->vfs_sync_count;
        } else if (cmd == MICROS_VFS_CONTROL_SYNC_CLOCK) {
            uint64_t raw = 0;

            for (size_t i = 0; i < 8; ++i) {
                raw |= (uint64_t)msg->payload[8 + i] << (i * 8);
            }
            ++ctx->vfs_clock_sync_count;
            ctx->last_vfs_clock_offset = raw <= INT64_MAX
                ? (int64_t)raw : -1 - (int64_t)(UINT64_MAX - raw);
        } else if (cmd == MICROS_VFS_CONTROL_POP_BG_TTIN) {
            uint64_t action = (uint32_t)msg->payload[8] | ((uint32_t)msg->payload[9] << 8);

            if (action == MICROS_VFS_BG_TTIN_PEEK) {
                out0 = ctx->pending_bg_ttin_ep;
                out1 = out0 != 0 ? ctx->pending_bg_ttin_flags : 0;
            } else if (action == MICROS_VFS_BG_TTIN_REPLY_IO) {
                ++ctx->bg_ttin_reply_io_count;
                ctx->pending_bg_ttin_ep = 0;
                ctx->pending_bg_ttin_flags = 0;
            } else if (action == MICROS_VFS_BG_TTIN_REPLY_EINTR) {
                ++ctx->bg_ttin_reply_eintr_count;
                ctx->pending_bg_ttin_ep = 0;
                ctx->pending_bg_ttin_flags = 0;
            } else if (action == MICROS_VFS_BG_TTIN_REPLY_ALLOW) {
                ++ctx->bg_ttin_reply_allow_count;
                ctx->pending_bg_ttin_ep = 0;
                ctx->pending_bg_ttin_flags = 0;
            }
        }
    }
    memset(msg, 0, sizeof(*msg));
    msg->source = peer;
    msg->type = rep_type;
    msg->payload[0] = (uint8_t)version;
    msg->payload[4] = (uint8_t)cmd;
    msg->payload[8] = (uint8_t)(uint32_t)status_code;
    msg->payload[9] = (uint8_t)((uint32_t)status_code >> 8);
    msg->payload[10] = (uint8_t)((uint32_t)status_code >> 16);
    msg->payload[11] = (uint8_t)((uint32_t)status_code >> 24);
    spawn_fixture_write_word(&msg->payload[24], out1);
    spawn_fixture_write_word(&msg->payload[32], out2);
    if (out0 != 0) {
        msg->payload[16] = (uint8_t)out0;
        msg->payload[17] = (uint8_t)(out0 >> 8);
        msg->payload[18] = (uint8_t)(out0 >> 16);
        msg->payload[19] = (uint8_t)(out0 >> 24);
    }
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t sig_mock_reply(
    void *ctx_ptr, uint64_t token, const struct micros_ipc_message *msg
)
{
    struct signal_mock_ctx *ctx = ctx_ptr;

    ++ctx->reply_count;
    ctx->last_reply_token = token;
    ctx->last_reply = *msg;
    return MICROS_SYSCALL_ABI_OK;
}

static void write_u32_sig(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void write_u64_sig(uint8_t *p, uint64_t v)
{
    write_u32_sig(p, (uint32_t)v);
    write_u32_sig(p + 4, (uint32_t)(v >> 32));
}

static uint32_t read_u32_sig(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_sig(const uint8_t *p)
{
    return (uint64_t)read_u32_sig(p) | ((uint64_t)read_u32_sig(p + 4) << 32);
}

static bool coordinator_signal_full_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .call = sig_mock_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    struct micros_pm_process_handle child3;
    micros_endpoint_t ep1;
    micros_endpoint_t ep2;
    const uint64_t handler_pc = UINT64_C(0x40001000);
    const uint64_t restorer_pc = UINT64_C(0x40001040);

    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    memset(&ctx, 0, sizeof(ctx));
    ctx.coordinator = &fixture.coordinator;
    ctx.next_return_status = MICROS_SYSCALL_ABI_OK;
    ep1 = fixture.table.records[0].endpoint;
    ep2 = fixture.table.records[1].endpoint;

    /* 1. SIGACTION install on child (ep2) for SIGUSR1 with SA_RESETHAND + sa_mask=SIGUSR2. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 1001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR1);
    write_u32_sig(&msg.payload[8], MICROS_SA_RESETHAND);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], handler_pc);
    write_u64_sig(&msg.payload[24], restorer_pc);
    write_u64_sig(&msg.payload[32], MICROS_SIGNAL_BIT(MICROS_SIGUSR2));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u32_sig(&resp.message.payload[12]) == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* Reject SIGKILL catch attempt as MALFORMED. */
    write_u32_sig(&msg.payload[4], MICROS_SIGKILL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_MALFORMED
    );

    /* 2. Block SIGUSR1 on ep2 via SIGPROCMASK; parent kills ep2 with SIGUSR1 -> stays pending. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGPROCMASK;
    msg.reply_token = 1002;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIG_BLOCK);
    write_u64_sig(&msg.payload[8],
                  MICROS_SIGNAL_BIT(MICROS_SIGUSR1) | MICROS_SIGNAL_BIT(MICROS_SIGKILL));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == 0
        && fixture.table.records[1].signals.mask == MICROS_SIGNAL_BIT(MICROS_SIGUSR1)
    );

    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 1003;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR1);
    write_u64_sig(&msg.payload[8], 2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.stage_count == 0
        && (fixture.table.records[1].signals.pending & MICROS_SIGNAL_BIT(MICROS_SIGUSR1)) != 0
    );

    /* 3. SIGSUSPEND with mask=0 unblocks SIGUSR1 -> stages handler with saved_mask=orig_mask,
     * replies EINTR, clears RESETHAND back to SIG_DFL, and masks SIGUSR1|SIGUSR2! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGSUSPEND;
    msg.reply_token = 1004;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u64_sig(&msg.payload[8], 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
        && ctx.stage_count == 1
        && ctx.last_stage_ep == ep2
        && ctx.last_stage.signo == MICROS_SIGUSR1
        && ctx.last_stage.handler_pc == handler_pc
        && ctx.last_stage.restorer_pc == restorer_pc
        && ctx.last_stage.saved_mask == MICROS_SIGNAL_BIT(MICROS_SIGUSR1)
        && ctx.reply_count == 1
        && ctx.last_reply_token == 1004
        && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_INTERRUPTED
        && (fixture.table.records[1].signals.caught & MICROS_SIGNAL_BIT(MICROS_SIGUSR1)) == 0
        && fixture.table.records[1].signals.mask
            == (MICROS_SIGNAL_BIT(MICROS_SIGUSR1) | MICROS_SIGNAL_BIT(MICROS_SIGUSR2))
    );

    /* 4. SIGRETURN restores saved_mask cleanly. */
    ctx.return_saved_mask = MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGRETURN;
    msg.reply_token = 1005;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u64_sig(&msg.payload[8], UINT64_C(0x7ffffe00));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
        && fixture.table.records[1].signals.mask == MICROS_SIGNAL_BIT(MICROS_SIGUSR1)
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* 5. SIGSTOP / SIGCONT with WUNTRACED / WCONTINUED + PID 1 ignoring SIGKILL/SIGSTOP. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 1006;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGKILL);
    write_u64_sig(&msg.payload[8], 1);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[0].state == MICROS_PM_PROCESS_RUNNING
        && ctx.kill_count == 0
    );

    msg.source = ep1;
    msg.reply_token = 1007;
    write_u32_sig(&msg.payload[4], MICROS_SIGSTOP);
    write_u64_sig(&msg.payload[8], 2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.stop_count == 1 && ctx.last_stop_value
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
    );

    /* WAIT with WUNTRACED observes EXIT_STOPPED + SIGSTOP without reaping child! */
    msg = exit_wait_test_message(ep1, MICROS_PM_MESSAGE_WAIT, 1008, 2);
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_UNTRACED);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && read_u64_sig(&resp.message.payload[16]) == 2
        && read_u32_sig(&resp.message.payload[24]) == MICROS_PM_EXIT_STOPPED
        && read_u32_sig(&resp.message.payload[28]) == MICROS_SIGSTOP
        && fixture.table.records[1].state == MICROS_PM_PROCESS_RUNNING
    );

    /* SIGCONT resumes child and WAIT(WCONTINUED) reports EXIT_CONTINUED + SIGCONT! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 1009;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGCONT);
    write_u64_sig(&msg.payload[8], 2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.stop_count == 2 && !ctx.last_stop_value
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
    );
    msg = exit_wait_test_message(ep1, MICROS_PM_MESSAGE_WAIT, 1010, 2);
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_CONTINUED);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && read_u64_sig(&resp.message.payload[16]) == 2
        && read_u32_sig(&resp.message.payload[24]) == MICROS_PM_EXIT_CONTINUED
        && read_u32_sig(&resp.message.payload[28]) == MICROS_SIGCONT
    );

    /* 6. Fork inheritance + Exec reset + Fault-to-SIGSEGV delivery! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 1011;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGSEGV);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], handler_pc);
    write_u64_sig(&msg.payload[24], restorer_pc);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    /* Fault exit with caught SIGSEGV stages SIGSEGV instead of killing! */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(&fixture.coordinator, &backend, &ctx, ep2, 13)
            == MICROS_PM_COORDINATOR_OK
        && ctx.stage_count == 2
        && ctx.last_stage.signo == MICROS_SIGSEGV
        && fixture.table.records[1].state == MICROS_PM_PROCESS_RUNNING
    );

    /* Fork inherits SIGSEGV handler & mask, clears pending; Exec resets SIGSEGV to SIG_DFL! */
    fixture.table.records[1].signals.pending = MICROS_SIGNAL_BIT(MICROS_SIGUSR2);
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(
            &fixture.table,
            (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation},
            &fixture.table.records[1].command, 3, ep2 + 0x10U, 99, 77, &child3
        ) == MICROS_PM_MODEL_OK
        && fixture.table.records[child3.slot].signals.pending == 0
        && (fixture.table.records[child3.slot].signals.caught & MICROS_SIGNAL_BIT(MICROS_SIGSEGV)) != 0
        && fixture.table.records[child3.slot].signals.mask == fixture.table.records[1].signals.mask
        && micros_pm_exec_complete(
            &fixture.table, child3, 100, 78, &fixture.table.records[1].command
        ) == MICROS_PM_MODEL_OK
        && fixture.table.records[child3.slot].signals.caught == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    fixture.table.records[1].signals.pending = 0;

    /* 7. Async SIGKILL terminates child3 with MICROS_PM_EXIT_SIGNALED + SIGKILL,
     * and kill(zombie_pid, 0) / kill(zombie_pid, SIGTERM) succeed as no-ops (Finding 9). */
    ctx.vfs_interrupt_count = 0;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 1012;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGKILL);
    write_u64_sig(&msg.payload[8], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.vfs_interrupt_count == 1
        && ctx.last_vfs_interrupt_mode == MICROS_VFS_INTERRUPT_ALL
        && ctx.kill_count == 1
        && fixture.table.records[child3.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[child3.slot].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[child3.slot].exit_code == MICROS_SIGKILL
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    write_u32_sig(&msg.payload[4], 0);
    msg.reply_token = 1013;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    write_u32_sig(&msg.payload[4], MICROS_SIGTERM);
    msg.reply_token = 1014;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );

    /* 8. Regression checks for Findings 3, 4, 5, 7, 8, 10 + Optional #1/#2:
     * - SIGACTION(SIGKILL, SIG_DFL) rejected as MALFORMED;
     * - PID 1 bad SIGRETURN returns MALFORMED without crashing PM;
     * - Signals (SIGTERM / caught SIGUSR1) sent to STOPPED child wait until SIGCONT;
     * - SA_NOCLDSTOP cleared on exec when SIGCHLD caught;
     * - MICROS_FAULT_CAUSE_SIGNAL_STACK bypasses SA_NODEFER SIGSEGV handler and kills cleanly. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 1015;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGKILL);
    write_u32_sig(&msg.payload[12], MICROS_SIG_DFL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_MALFORMED
    );

    /* PID 1 bad SIGRETURN replies MALFORMED instead of invariant trap! */
    ctx.next_return_status = MICROS_SYSCALL_ABI_MEMORY_FAULT;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_SIGRETURN;
    msg.reply_token = 1016;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u64_sig(&msg.payload[8], UINT64_C(0x7ffffe00));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_MALFORMED
        && fixture.table.records[0].state == MICROS_PM_PROCESS_RUNNING
    );
    ctx.next_return_status = MICROS_SYSCALL_ABI_OK;

    /* Stopped child defers SIGTERM until SIGCONT! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 1017;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGSTOP);
    write_u64_sig(&msg.payload[8], 2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
    );
    write_u32_sig(&msg.payload[4], MICROS_SIGTERM);
    msg.reply_token = 1018;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[1].state == MICROS_PM_PROCESS_RUNNING
        && (fixture.table.records[1].signals.pending & MICROS_SIGNAL_BIT(MICROS_SIGTERM)) != 0
    );
    /* Clear pending SIGTERM and resume ep2 to verify SA_NOCLDSTOP reset + SIGNAL_STACK kill. */
    fixture.table.records[1].signals.pending &= ~MICROS_SIGNAL_BIT(MICROS_SIGTERM);
    write_u32_sig(&msg.payload[4], MICROS_SIGCONT);
    msg.reply_token = 1019;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
    );

    /* WAIT while caller already has a caught pending signal immediately delivers EINTR! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 1020;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR1);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], handler_pc);
    write_u64_sig(&msg.payload[24], restorer_pc);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    fixture.table.records[0].signals.pending |= MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
    msg = exit_wait_test_message(ep1, MICROS_PM_MESSAGE_WAIT, 1021, 2);
    {
        uint32_t before_replies = ctx.reply_count;

        COORDINATOR_EXPECT(
            micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
            && ctx.reply_count == before_replies + 1
            && ctx.last_reply_token == 1021
            && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_INTERRUPTED
            && !fixture.table.records[0].wait.active
        );
    }

    /* Caught SIGCHLD with SA_NOCLDSTOP cleared by exec; MICROS_FAULT_CAUSE_SIGNAL_STACK
     * bypasses SA_NODEFER SIGSEGV handler and kills ep2 cleanly with EXIT_SIGNALED + SIGSEGV. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 1022;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGCHLD);
    write_u32_sig(&msg.payload[8], MICROS_SA_NOCLDSTOP);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], handler_pc);
    write_u64_sig(&msg.payload[24], restorer_pc);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_NOCLDSTOP) != 0
        && micros_pm_exec_complete(
            &fixture.table,
            (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation},
            101, 79, &fixture.table.records[1].command
        ) == MICROS_PM_MODEL_OK
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_NOCLDSTOP) == 0
    );
    write_u32_sig(&msg.payload[4], MICROS_SIGSEGV);
    write_u32_sig(&msg.payload[8], MICROS_SA_NODEFER);
    msg.reply_token = 1023;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && micros_pm_coordinator_fault_exit(
            &fixture.coordinator, &backend, &ctx, ep2, (int32_t)MICROS_FAULT_CAUSE_SIGNAL_STACK
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[1].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[1].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[1].exit_code == MICROS_SIGSEGV
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

static bool coordinator_job_control_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .call = sig_mock_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    struct micros_pm_process_handle c3;
    struct micros_pm_process_handle c4;
    micros_endpoint_t ep1;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;
    micros_endpoint_t ep4;

    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    memset(&ctx, 0, sizeof(ctx));
    ctx.coordinator = &fixture.coordinator;
    ctx.next_return_status = MICROS_SYSCALL_ABI_OK;
    ep1 = fixture.table.records[0].endpoint;
    ep2 = fixture.table.records[1].endpoint;

    /* Fork c3 (pid=3, parent=ep2) and c4 (pid=4, parent=c3). */
    ep3 = ep2 + 0x10U;
    ep4 = ep2 + 0x20U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(
            &fixture.table,
            (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation},
            &fixture.table.records[1].command, 3, ep3, 99, 77, &c3
        ) == MICROS_PM_MODEL_OK
        && micros_pm_fork_complete(
            &fixture.table, c3, &fixture.table.records[1].command, 4, ep4, 100, 78, &c4
        ) == MICROS_PM_MODEL_OK
        && fixture.table.records[0].pgid == 1 && fixture.table.records[0].sid == 1
        && fixture.table.records[c3.slot].pgid == 1 && fixture.table.records[c4.slot].pgid == 1
    );

    /* 1. setpgid(0, 0) on ep2 -> pgid=2; setpgid(3, 3) from ep2 -> pgid=3; getpgid/getsid verify. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SETPGID;
    msg.reply_token = 2001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].pgid == 2
        && ctx.vfs_sync_count == 1
    );
    msg.reply_token = 2002;
    write_u64_sig(&msg.payload[8], 3);
    write_u64_sig(&msg.payload[16], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[c3.slot].pgid == 3
    );
    /* setpgid(4, 4) from c3, then exec on c4 -> subsequent setpgid from c3 returns ACCESS! */
    msg.source = ep3;
    msg.reply_token = 2003;
    write_u64_sig(&msg.payload[8], 4);
    write_u64_sig(&msg.payload[16], 4);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[c4.slot].pgid == 4
        && micros_pm_exec_complete(
            &fixture.table, c4, 101, 79, &fixture.table.records[1].command
        ) == MICROS_PM_MODEL_OK
        && fixture.table.records[c4.slot].has_execd
    );
    msg.reply_token = 2004;
    write_u64_sig(&msg.payload[16], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* 2. setsid() on c4 fails STATE because c4 is pgrp leader (pgid==4);
     * c4 moves to pgid=3, then setsid() succeeds -> sid=4, pgid=4, has_ctty=false! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_SETSID;
    msg.reply_token = 2005;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_STATE
    );
    msg.type = MICROS_PM_MESSAGE_SETPGID;
    msg.reply_token = 2006;
    write_u64_sig(&msg.payload[16], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[c4.slot].pgid == 3
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_SETSID;
    msg.reply_token = 2007;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == 4
        && fixture.table.records[c4.slot].sid == 4
        && fixture.table.records[c4.slot].pgid == 4
        && !fixture.table.records[c4.slot].has_ctty
    );

    /* 3. tcgetpgrp / tcsetpgrp: c4 (no ctty) -> NOT_TTY; ep1 (fg=1) sets fg=2;
     * ep3 (bg pgid=3) calling tcsetpgrp gets SIGTTOU + INTERRUPTED! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_TCGETPGRP;
    msg.reply_token = 2008;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_NOT_TTY
    );
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_TCSETPGRP;
    msg.reply_token = 2009;
    write_u64_sig(&msg.payload[8], 2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.ctty_fg_pgid == 2
    );
    /* Background ep3 calls tcsetpgrp(0, 3) -> replies INTERRUPTED and stops ep3 with SIGTTOU! */
    msg.source = ep3;
    msg.reply_token = 2010;
    write_u64_sig(&msg.payload[8], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
        && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_INTERRUPTED
        && (fixture.table.records[c3.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
        && fixture.table.records[c3.slot].signals.stop_signal == MICROS_SIGTTOU
    );

    /* 4. WAIT with MICROS_PM_WAIT_PGID (ep2 waits for pgid=3 with WUNTRACED -> gets c3!). */
    msg = exit_wait_test_message(ep2, MICROS_PM_MESSAGE_WAIT, 2011, 3);
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_PGID | MICROS_PM_WAIT_UNTRACED);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && read_u64_sig(&resp.message.payload[16]) == 3
        && read_u32_sig(&resp.message.payload[24]) == MICROS_PM_EXIT_STOPPED
        && read_u32_sig(&resp.message.payload[28]) == MICROS_SIGTTOU
    );

    /* 5. VFS BG_TTIN notification for ep2 (now bg after fg=3?) + VFS SIGINT kills fg pgid=2,
     * which orphans stopped child c3 (pgid=3) -> c3 gets SIGHUP+SIGCONT and terminates with SIGHUP! */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_SIGINT
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[1].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[1].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[1].exit_code == MICROS_SIGINT
        && fixture.table.records[c3.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[c3.slot].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[c3.slot].exit_code == MICROS_SIGHUP
        && fixture.table.records[c4.slot].state == MICROS_PM_PROCESS_RUNNING
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* 6. Process-group KILL(PGID, 4, SIGTERM) terminates c4 cleanly! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 2012;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGTERM);
    write_u64_sig(&msg.payload[8], 4);
    write_u32_sig(&msg.payload[16], MICROS_PM_KILL_TARGET_PGID);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[c4.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[c4.slot].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[c4.slot].exit_code == MICROS_SIGTERM
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

static bool pty_group_change_and_orphan_signals(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx = {0};
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin, .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release, .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return, .signal_stop = sig_mock_stop, .kill_begin = sig_mock_kill_begin,
        .call = sig_mock_call, .reply = sig_mock_reply,
    };
    struct micros_pm_coordinator_response response;
    struct micros_pm_process_handle background;

    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.coordinator = &fixture.coordinator;
    struct micros_pm_process_record *leader = &fixture.table.records[1];
    struct micros_pm_process_handle leader_handle = {.slot = 1, .generation = leader->generation};
    struct micros_ipc_message request = exit_wait_test_message(leader->endpoint, MICROS_PM_MESSAGE_SETSID, 3500, 0);

    COORDINATOR_EXPECT(micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &request, &response)
        == MICROS_PM_COORDINATOR_OK && leader->sid == 2 && leader->pgid == 2);
    ctx.pty_session = 2;
    ctx.pty_foreground = 2;
    ctx.pty_signals = MICROS_TTY_EVENT_SIGTSTP;
    COORDINATOR_EXPECT(micros_pm_coordinator_vfs_notification(&fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_PTY)
        == MICROS_PM_COORDINATOR_OK && ctx.stop_count == 0 && leader->signals.pending == 0);

    request = exit_wait_test_message(leader->endpoint, MICROS_PM_MESSAGE_SIGACTION, 3501, 0);
    write_u32_sig(&request.payload[4], MICROS_SIGTSTP);
    write_u32_sig(&request.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&request.payload[16], MICROS_APPLICATION_ENTRY + 16);
    write_u64_sig(&request.payload[24], MICROS_APPLICATION_ENTRY + 32);
    COORDINATOR_EXPECT(micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &request, &response)
        == MICROS_PM_COORDINATOR_OK && read_u32_sig(&response.message.payload[8]) == MICROS_PM_RESULT_OK);
    ctx.pty_signals = MICROS_TTY_EVENT_SIGTSTP;
    COORDINATOR_EXPECT(micros_pm_coordinator_vfs_notification(&fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_PTY)
        == MICROS_PM_COORDINATOR_OK && ctx.stop_count == 0 && ctx.last_stage_ep == leader->endpoint
        && ctx.last_stage.signo == MICROS_SIGTSTP);

    micros_endpoint_t peer = leader->endpoint + 1U;
    COORDINATOR_EXPECT(micros_pm_fork_complete(&fixture.table, leader_handle, &leader->command, 3, peer, 130, 80, &background)
        == MICROS_PM_MODEL_OK);
    fixture.table.records[background.slot].pgid = 3;
    fixture.table.records[background.slot].signals.mask = MICROS_SIGNAL_BIT(MICROS_SIGTTOU);
    leader->signals.ignored |= MICROS_SIGNAL_BIT(MICROS_SIGINT);
    request = exit_wait_test_message(peer, MICROS_PM_MESSAGE_SIGACTION, 3502, 0);
    write_u32_sig(&request.payload[4], MICROS_SIGUSR1);
    write_u32_sig(&request.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&request.payload[16], MICROS_APPLICATION_ENTRY + 16);
    write_u64_sig(&request.payload[24], MICROS_APPLICATION_ENTRY + 32);
    COORDINATOR_EXPECT(micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &request, &response)
        == MICROS_PM_COORDINATOR_OK && read_u32_sig(&response.message.payload[8]) == MICROS_PM_RESULT_OK);
    fixture.table.records[background.slot].signals.pending = MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
    ctx.pty_signals = MICROS_TTY_EVENT_SIGINT;
    request = exit_wait_test_message(peer, MICROS_PM_MESSAGE_TCSETPGRP, 3503, 0);
    write_u64_sig(&request.payload[8], 3);
    COORDINATOR_EXPECT(micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &request, &response)
        == MICROS_PM_COORDINATOR_OK && response.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
        && ctx.reply_count == 1 && ctx.replies_at_last_stage == 1 && ctx.last_reply_token == 3503 && ctx.last_stage_ep == peer
        && ctx.last_stage.signo == MICROS_SIGUSR1 && fixture.table.records[background.slot].signals.pending == 0);

    /* A group retains a qualifying live parent until delivery removes it. */
    struct micros_pm_process_handle another;
    COORDINATOR_EXPECT(micros_pm_fork_complete(&fixture.table, leader_handle, &leader->command, 4, peer + 1, 131, 81, &another)
        == MICROS_PM_MODEL_OK);
    struct micros_pm_process_record *second = &fixture.table.records[another.slot];
    second->pgid = 3;
    uint16_t witness = 0;
    COORDINATOR_EXPECT(!pm_job_scan_orphan_witness(&fixture.table, 3, 2, &witness) && witness == background.slot);
    COORDINATOR_EXPECT(!pm_job_scan_orphan_witness(&fixture.table, 3, 2, &witness) && witness == background.slot);
    fixture.table.records[background.slot].state = MICROS_PM_PROCESS_EXITING;
    COORDINATOR_EXPECT(!pm_job_scan_orphan_witness(&fixture.table, 3, 2, &witness) && witness == another.slot);
    leader->state = MICROS_PM_PROCESS_EXITING;
    COORDINATOR_EXPECT(pm_job_scan_orphan_witness(&fixture.table, 3, 2, &witness) && witness == MICROS_PM_PROCESS_CAPACITY);
    COORDINATOR_EXPECT(pm_job_scan_orphan_witness(&fixture.table, 3, 2, &witness) && witness == MICROS_PM_PROCESS_CAPACITY);
    return true;
}

static bool coordinator_job_control_edge_cases(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .call = sig_mock_call,
        .reply = sig_mock_reply,
    };
    struct micros_pm_process_handle p_init;
    struct micros_pm_process_handle p2;
    struct micros_pm_process_handle p3;
    struct micros_pm_process_handle p4;
    struct micros_pm_process_handle p5;
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    micros_endpoint_t ep1;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;
    micros_endpoint_t ep4;
    micros_endpoint_t ep5;

    memset(&ctx, 0, sizeof(ctx));
    /* 1. Early VFS notification before runtime_enabled is cleanly ignored (no invariant trap). */
    COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize(&fixture));
    fixture.table.runtime_enabled = false;
    ctx.coordinator = &fixture.coordinator;
    ctx.next_return_status = MICROS_SYSCALL_ABI_OK;
    COORDINATOR_EXPECT(
        micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        && micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_SIGINT
        ) == MICROS_PM_COORDINATOR_OK
    );

    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.coordinator = &fixture.coordinator;

    /* Set up init(1) -> p2(2, pgid=2, sid=1) -> p3(3, pgid=3, sid=1),
     * plus p4(4, pgid=4, sid=1, parent=init), p5(5, pgid=3, sid=1, parent=p2). */
    p_init = (struct micros_pm_process_handle){
        .slot = 0, .generation = fixture.table.records[0].generation
    };
    p2 = (struct micros_pm_process_handle){
        .slot = 1, .generation = fixture.table.records[1].generation
    };
    ep1 = fixture.table.records[0].endpoint;
    ep2 = fixture.table.records[1].endpoint;
    ep3 = ep2 + 1U;
    ep4 = ep2 + 2U;
    ep5 = ep2 + 3U;
    fixture.table.records[1].pgid = 2;
    fixture.table.ctty_sid = 1;
    fixture.table.ctty_fg_pgid = 2;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(
            &fixture.table, p2, &fixture.table.records[1].command, 3, ep3, 130, 80, &p3
        ) == MICROS_PM_MODEL_OK
        && micros_pm_fork_complete(
            &fixture.table, p_init, &fixture.table.records[1].command, 4, ep4, 131, 81, &p4
        ) == MICROS_PM_MODEL_OK
        && micros_pm_fork_complete(
            &fixture.table, p2, &fixture.table.records[1].command, 5, ep5, 132, 82, &p5
        ) == MICROS_PM_MODEL_OK
    );
    fixture.table.records[p3.slot].pgid = 3;
    fixture.table.records[p4.slot].pgid = 4;
    fixture.table.records[p5.slot].pgid = 3;

    /* 2. BG_TTIN drain:
     * (a) non-orphaned bg p3 -> REPLY_EINTR + SIGTTIN stops p3 & p5 + CONSOLE_ONLY VFS interrupt.
     * (b) no-longer-bg p2 (fg) -> REPLY_EINTR WITHOUT posting SIGTTIN.
     * (c) orphaned bg p4 (parent=init) -> REPLY_IO WITHOUT posting SIGTTIN. */
    ctx.pending_bg_ttin_ep = ep3;
    ctx.vfs_interrupt_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_eintr_count == 1
        && ctx.bg_ttin_reply_io_count == 0
        && (fixture.table.records[p3.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
        && fixture.table.records[p3.slot].signals.stop_signal == MICROS_SIGTTIN
        && (fixture.table.records[p5.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
        && ctx.vfs_interrupt_count >= 1
        && ctx.last_vfs_interrupt_mode == MICROS_VFS_INTERRUPT_CONSOLE_ONLY
    );
    ctx.pending_bg_ttin_ep = ep2;
    ctx.stop_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_eintr_count == 2
        && ctx.stop_count == 0
        && (fixture.table.records[p2.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
    );
    ctx.pending_bg_ttin_ep = ep4;
    ctx.stop_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_io_count == 1
        && ctx.stop_count == 0
        && (fixture.table.records[p4.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
    );

    /* 2b. PTY BG_TTIN, console & PTY BG_TTOU (stop, ignored/blocked REPLY_ALLOW even if orphaned,
     * NOT_BG REPLY_ALLOW, orphaned REPLY_IO), and SIGWINCH (console + PTY, default ignore vs caught). */
    /* Console SIGWINCH: default ignore on p2 leaves stage_count == 0; installing handler delivers it. */
    ctx.stage_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_SIGWINCH
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.stage_count == 0
        && fixture.table.records[1].state == MICROS_PM_PROCESS_RUNNING
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 2998;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGWINCH);
    write_u32_sig(&msg.payload[8], MICROS_SA_NODEFER);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_USER_VIRTUAL_BASE + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_USER_VIRTUAL_BASE + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_SIGWINCH
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.stage_count == 1 && ctx.last_stage_ep == ep2 && ctx.last_stage.signo == MICROS_SIGWINCH
    );
    /* PTY SIGWINCH routed via MICROS_VFS_PM_EVENT_PTY + MICROS_TTY_EVENT_SIGWINCH. */
    ctx.pty_session = 1;
    ctx.pty_foreground = 2;
    ctx.pty_signals = MICROS_TTY_EVENT_SIGWINCH;
    ctx.stage_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_PTY
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.stage_count == 1 && ctx.last_stage_ep == ep2 && ctx.last_stage.signo == MICROS_SIGWINCH
    );
    write_u32_sig(&msg.payload[12], MICROS_SIG_DFL);
    write_u64_sig(&msg.payload[16], 0);
    write_u64_sig(&msg.payload[24], 0);
    msg.reply_token = 2999;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );

    /* PTY BG_TTOU on non-orphaned p3 -> REPLY_EINTR + SIGTTOU stops p3 (and p5). */
    fixture.table.records[p3.slot].signals.flags &=
        (uint8_t)~(MICROS_PM_SIGNAL_FLAG_STOPPED | MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED);
    fixture.table.records[p3.slot].signals.stop_signal = 0;
    fixture.table.records[p5.slot].signals.flags &=
        (uint8_t)~(MICROS_PM_SIGNAL_FLAG_STOPPED | MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED);
    fixture.table.records[p5.slot].signals.stop_signal = 0;
    ctx.pending_bg_ttin_ep = ep3;
    ctx.pending_bg_ttin_flags = MICROS_VFS_BG_JOB_PTY | MICROS_VFS_BG_JOB_TTOU;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_eintr_count == 3
        && (fixture.table.records[p3.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
        && fixture.table.records[p3.slot].signals.stop_signal == MICROS_SIGTTOU
    );
    /* PTY BG_TTOU on orphaned p4: default -> REPLY_IO; ignoring SIGTTOU -> REPLY_ALLOW! */
    ctx.pending_bg_ttin_ep = ep4;
    ctx.pending_bg_ttin_flags = MICROS_VFS_BG_JOB_PTY | MICROS_VFS_BG_JOB_TTOU;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_io_count == 2
        && ctx.bg_ttin_reply_allow_count == 0
    );
    fixture.table.records[p4.slot].signals.ignored |= MICROS_SIGNAL_BIT(MICROS_SIGTTOU);
    ctx.pending_bg_ttin_ep = ep4;
    ctx.pending_bg_ttin_flags = MICROS_VFS_BG_JOB_PTY | MICROS_VFS_BG_JOB_TTOU;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_allow_count == 1
    );
    /* Console BG_TTOU on blocked SIGTTOU -> REPLY_ALLOW; PTY BG_TTOU with NOT_BG -> REPLY_ALLOW. */
    fixture.table.records[p4.slot].signals.ignored &= ~MICROS_SIGNAL_BIT(MICROS_SIGTTOU);
    fixture.table.records[p4.slot].signals.mask |= MICROS_SIGNAL_BIT(MICROS_SIGTTOU);
    ctx.pending_bg_ttin_ep = ep4;
    ctx.pending_bg_ttin_flags = MICROS_VFS_BG_JOB_TTOU;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_allow_count == 2
    );
    fixture.table.records[p4.slot].signals.mask &= ~MICROS_SIGNAL_BIT(MICROS_SIGTTOU);
    ctx.pending_bg_ttin_ep = ep4;
    ctx.pending_bg_ttin_flags = MICROS_VFS_BG_JOB_PTY | MICROS_VFS_BG_JOB_TTOU | MICROS_VFS_BG_JOB_NOT_BG;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_allow_count == 3
    );
    /* PTY BG_TTIN with NOT_BG -> REPLY_EINTR without signal. */
    ctx.pending_bg_ttin_ep = ep4;
    ctx.pending_bg_ttin_flags = MICROS_VFS_BG_JOB_PTY | MICROS_VFS_BG_JOB_NOT_BG;
    ctx.stop_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_vfs_notification(
            &fixture.coordinator, &backend, &ctx, MICROS_VFS_PM_EVENT_BG_TTIN
        ) == MICROS_PM_COORDINATOR_OK
        && ctx.bg_ttin_reply_eintr_count == 4 && ctx.stop_count == 0
    );

    /* 3. Finding 3: moving p2 into already-orphaned pgrp=4 (with stopped p4) does NOT re-send
     * SIGHUP; then p2 calling setsid() does NOT re-notify already-orphaned pgrp=4, while child
     * pgrp=3 (p3 & p5, previously witnessed by p2) becomes NEWLY orphaned -> SIGHUP+SIGCONT! */
    fixture.table.records[p4.slot].signals.flags |= MICROS_PM_SIGNAL_FLAG_STOPPED;
    fixture.table.records[p4.slot].signals.stop_signal = MICROS_SIGSTOP;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SETPGID;
    msg.reply_token = 3001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u64_sig(&msg.payload[8], 0);
    write_u64_sig(&msg.payload[16], 4);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[p4.slot].state == MICROS_PM_PROCESS_RUNNING
        && (fixture.table.records[p4.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SETSID;
    msg.reply_token = 3002;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == 2
        && fixture.table.records[p4.slot].state == MICROS_PM_PROCESS_RUNNING
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[p3.slot].exit_code == MICROS_SIGHUP
        && fixture.table.records[p5.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[p5.slot].exit_code == MICROS_SIGHUP
    );

    /* 4. Finding 1: setpgid causing caller itself to die from newly orphaned SIGHUP must return
     * SIGNAL_HANDLED (never REPLY to dead caller)! */
    {
        struct micros_pm_process_handle c7;
        struct micros_pm_process_handle c8;
        micros_endpoint_t ep7 = ep2 + 4U;
        micros_endpoint_t ep8 = ep2 + 5U;

        COORDINATOR_EXPECT(
            micros_pm_fork_complete(
                &fixture.table, p_init, &fixture.table.records[1].command, 6, ep7, 133, 83, &c7
            ) == MICROS_PM_MODEL_OK
            && micros_pm_fork_complete(
                &fixture.table, c7, &fixture.table.records[1].command, 7, ep8, 134, 84, &c8
            ) == MICROS_PM_MODEL_OK
        );
        fixture.table.records[c7.slot].sid = 2;
        fixture.table.records[c7.slot].pgid = fixture.table.records[c7.slot].pid;
        fixture.table.records[c8.slot].sid = 2;
        fixture.table.records[c8.slot].pgid = fixture.table.records[c8.slot].pid;
        fixture.table.records[c8.slot].signals.flags |= MICROS_PM_SIGNAL_FLAG_STOPPED;
        fixture.table.records[c8.slot].signals.stop_signal = MICROS_SIGSTOP;
        memset(&msg, 0, sizeof(msg));
        msg.source = ep7;
        msg.type = MICROS_PM_MESSAGE_SETPGID;
        msg.reply_token = 3003;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u64_sig(&msg.payload[8], 0);
        write_u64_sig(&msg.payload[16], fixture.table.records[c8.slot].pid);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_job_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
            && fixture.table.records[c7.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && fixture.table.records[c7.slot].exit_code == MICROS_SIGHUP
            && fixture.table.records[c8.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && fixture.table.records[c8.slot].exit_code == MICROS_SIGHUP
        );
    }

    /* 5. Finding 1: single-PID kill(parent, SIGKILL) that orphans caller's pgrp and kills caller
     * with SIGHUP must return SIGNAL_HANDLED (never REPLY to dead caller)! */
    {
        struct micros_pm_process_handle par;
        struct micros_pm_process_handle ch_a;
        struct micros_pm_process_handle ch_b;
        micros_endpoint_t ep_par = ep2 + 6U;
        micros_endpoint_t ep_a = ep2 + 7U;
        micros_endpoint_t ep_b = ep2 + 8U;

        COORDINATOR_EXPECT(
            micros_pm_fork_complete(
                &fixture.table, p_init, &fixture.table.records[1].command, 8, ep_par, 135, 85, &par
            ) == MICROS_PM_MODEL_OK
            && micros_pm_fork_complete(
                &fixture.table, par, &fixture.table.records[1].command, 9, ep_a, 136, 86, &ch_a
            ) == MICROS_PM_MODEL_OK
            && micros_pm_fork_complete(
                &fixture.table, par, &fixture.table.records[1].command, 10, ep_b, 137, 87, &ch_b
            ) == MICROS_PM_MODEL_OK
        );
        fixture.table.records[par.slot].sid = 2;
        fixture.table.records[par.slot].pgid = fixture.table.records[par.slot].pid;
        fixture.table.records[ch_a.slot].sid = 2;
        fixture.table.records[ch_a.slot].pgid = fixture.table.records[ch_a.slot].pid;
        fixture.table.records[ch_b.slot].sid = 2;
        fixture.table.records[ch_b.slot].pgid = fixture.table.records[ch_a.slot].pid;
        fixture.table.records[ch_b.slot].signals.flags |= MICROS_PM_SIGNAL_FLAG_STOPPED;
        fixture.table.records[ch_b.slot].signals.stop_signal = MICROS_SIGSTOP;
        memset(&msg, 0, sizeof(msg));
        msg.source = ep_a;
        msg.type = MICROS_PM_MESSAGE_KILL;
        msg.reply_token = 3004;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_SIGKILL);
        write_u64_sig(&msg.payload[8], fixture.table.records[par.slot].pid);
        write_u32_sig(&msg.payload[16], MICROS_PM_KILL_TARGET_PID);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
            && fixture.table.records[par.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && fixture.table.records[ch_a.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && fixture.table.records[ch_a.slot].exit_code == MICROS_SIGHUP
        );
    }

    /* 6. Controlling session leader exit clears ctty_sid/ctty_fg_pgid and sends SIGHUP to old_fg,
     * and KILL_TARGET_ALL signals remaining non-init processes while skipping PID 1! */
    {
        struct micros_pm_process_handle sl;
        struct micros_pm_process_handle fg;
        struct micros_pm_process_handle other;
        micros_endpoint_t ep_sl = ep2 + 9U;
        micros_endpoint_t ep_fg = ep2 + 10U;
        micros_endpoint_t ep_ot = ep2 + 11U;

        COORDINATOR_EXPECT(
            micros_pm_fork_complete(
                &fixture.table, p_init, &fixture.table.records[1].command, 11, ep_sl, 138, 88, &sl
            ) == MICROS_PM_MODEL_OK
            && micros_pm_fork_complete(
                &fixture.table, sl, &fixture.table.records[1].command, 12, ep_fg, 139, 89, &fg
            ) == MICROS_PM_MODEL_OK
            && micros_pm_fork_complete(
                &fixture.table, p_init, &fixture.table.records[1].command, 13, ep_ot, 140, 90, &other
            ) == MICROS_PM_MODEL_OK
        );
        fixture.table.records[sl.slot].sid = fixture.table.records[sl.slot].pid;
        fixture.table.records[sl.slot].pgid = fixture.table.records[sl.slot].pid;
        fixture.table.records[sl.slot].has_ctty = true;
        fixture.table.records[fg.slot].sid = fixture.table.records[sl.slot].pid;
        fixture.table.records[fg.slot].pgid = fixture.table.records[fg.slot].pid;
        fixture.table.records[fg.slot].has_ctty = true;
        fixture.table.ctty_sid = fixture.table.records[sl.slot].pid;
        fixture.table.ctty_fg_pgid = fixture.table.records[fg.slot].pid;

        /* Kill session leader -> clears ctty_sid/ctty_fg_pgid, detaches has_ctty, sends SIGHUP to fg! */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep1;
        msg.type = MICROS_PM_MESSAGE_KILL;
        msg.reply_token = 3005;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_SIGKILL);
        write_u64_sig(&msg.payload[8], fixture.table.records[sl.slot].pid);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
            && fixture.table.ctty_sid == 0
            && fixture.table.ctty_fg_pgid == 0
            && fixture.table.records[fg.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && fixture.table.records[fg.slot].exit_code == MICROS_SIGHUP
        );

        /* KILL_TARGET_ALL from PID 1 terminates remaining processes while preserving PID 1! */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep1;
        msg.type = MICROS_PM_MESSAGE_KILL;
        msg.reply_token = 3006;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_SIGKILL);
        write_u32_sig(&msg.payload[16], MICROS_PM_KILL_TARGET_ALL);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
            && fixture.table.records[0].state == MICROS_PM_PROCESS_RUNNING
            && fixture.table.records[other.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && fixture.table.records[other.slot].exit_code == MICROS_SIGKILL
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

static bool coordinator_credentials_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .call = sig_mock_call,
        .reply = sig_mock_reply,
    };
    struct micros_pm_process_handle p_init;
    struct micros_pm_process_handle p3;
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;

    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.coordinator = &fixture.coordinator;
    ctx.next_return_status = MICROS_SYSCALL_ABI_OK;
    p_init = (struct micros_pm_process_handle){
        .slot = 0, .generation = fixture.table.records[0].generation
    };
    ep2 = fixture.table.records[1].endpoint;
    ep3 = ep2 + 1U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(
            &fixture.table, p_init, &fixture.table.records[1].command, 3, ep3, 150, 90, &p3
        ) == MICROS_PM_MODEL_OK
    );

    /* 1. SETGROUPS while root -> GETGROUPS & GETCRED confirm; drop with SETEUID(1000) keeps suid=0! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_GROUPS;
    msg.reply_token = 4001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_GROUPS_SET);
    write_u32_sig(&msg.payload[8], 2);
    write_u32_sig(&msg.payload[12], 300);
    write_u32_sig(&msg.payload[16], 400);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].ngroups == 2
        && fixture.table.records[1].groups[0] == 300
        && fixture.table.records[1].groups[1] == 400
    );

    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_GROUPS;
    msg.reply_token = 4002;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_GROUPS_GET);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && read_u32_sig(&resp.message.payload[12]) == 2
        && read_u32_sig(&resp.message.payload[16]) == 300
        && read_u32_sig(&resp.message.payload[20]) == 400
    );

    /* SETEUID(1000): ruid=0, euid=1000, suid=0 -> SETGROUPS denied (ACCESS), SETEUID(0) allowed! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SETUID;
    msg.reply_token = 4003;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_CRED_SET_EUID);
    write_u32_sig(&msg.payload[8], 1000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].ruid == 0
        && fixture.table.records[1].euid == 1000
        && fixture.table.records[1].suid == 0
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_GROUPS;
    msg.reply_token = 4004;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_GROUPS_SET);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* Reclaim root via saved UID 0, verify SETREUID / SETRESUID / SETREGID / SETRESGID
     * including MICROS_CRED_NO_CHANGE and saved-ID rules, then permanently drop to 1000. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SETUID;
    msg.reply_token = 4005;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_CRED_SET_EUID);
    write_u32_sig(&msg.payload[8], 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    /* SETREUID(500, MICROS_CRED_NO_CHANGE) while root: ruid=500, euid=0, suid=0. */
    write_u32_sig(&msg.payload[4], MICROS_PM_CRED_SET_REUID);
    write_u32_sig(&msg.payload[8], 500);
    write_u32_sig(&msg.payload[12], MICROS_CRED_NO_CHANGE);
    msg.reply_token = 40051;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].ruid == 500
        && fixture.table.records[1].euid == 0
        && fixture.table.records[1].suid == 0
    );
    /* SETRESUID(500, 600, 0) while root -> unprivileged SETRESUID(500, 700, -1) -> ACCESS;
     * unprivileged SETRESUID(-1, 0, -1) reclaims saved UID 0! */
    write_u32_sig(&msg.payload[4], MICROS_PM_CRED_SET_RESUID);
    write_u32_sig(&msg.payload[8], 500);
    write_u32_sig(&msg.payload[12], 600);
    write_u32_sig(&msg.payload[16], 0);
    msg.reply_token = 40052;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].euid == 600
        && fixture.table.records[1].suid == 0
    );
    write_u32_sig(&msg.payload[8], 500);
    write_u32_sig(&msg.payload[12], 700);
    write_u32_sig(&msg.payload[16], MICROS_CRED_NO_CHANGE);
    msg.reply_token = 40053;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    write_u32_sig(&msg.payload[8], MICROS_CRED_NO_CHANGE);
    write_u32_sig(&msg.payload[12], 0);
    write_u32_sig(&msg.payload[16], MICROS_CRED_NO_CHANGE);
    msg.reply_token = 40054;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].euid == 0
    );
    /* SETREGID(200, 300) while root -> sets rgid=200, egid=300, sgid=300; SETRESGID(-1, 200, 0). */
    msg.type = MICROS_PM_MESSAGE_SETGID;
    write_u32_sig(&msg.payload[4], MICROS_PM_CRED_SET_REGID);
    write_u32_sig(&msg.payload[8], 200);
    write_u32_sig(&msg.payload[12], 300);
    write_u32_sig(&msg.payload[16], 0);
    msg.reply_token = 40055;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].rgid == 200
        && fixture.table.records[1].egid == 300
        && fixture.table.records[1].sgid == 300
    );
    write_u32_sig(&msg.payload[4], MICROS_PM_CRED_SET_RESGID);
    write_u32_sig(&msg.payload[8], MICROS_CRED_NO_CHANGE);
    write_u32_sig(&msg.payload[12], 200);
    write_u32_sig(&msg.payload[16], 0);
    msg.reply_token = 40056;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].rgid == 200
        && fixture.table.records[1].egid == 200
        && fixture.table.records[1].sgid == 0
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SETUID;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_CRED_SET_UID);
    write_u32_sig(&msg.payload[8], 1000);
    msg.reply_token = 4006;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].ruid == 1000
        && fixture.table.records[1].euid == 1000
        && fixture.table.records[1].suid == 1000
    );
    /* Attempting to regain root now fails with ACCESS! */
    write_u32_sig(&msg.payload[8], 0);
    msg.reply_token = 4007;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* Drop p3 to uid=2000 (different session sid=3) and verify kill(p3, SIGTERM) from ep2 -> ACCESS! */
    msg.source = ep3;
    msg.reply_token = 4008;
    write_u32_sig(&msg.payload[8], 2000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_cred_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    fixture.table.records[p3.slot].pgid = 3;
    fixture.table.records[p3.slot].sid = 3;

    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 4009;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGTERM);
    write_u64_sig(&msg.payload[8], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_RUNNING
    );
    /* Group kill on pgid=3 with zero permitted targets returns ACCESS (not NOT_FOUND)! */
    write_u32_sig(&msg.payload[16], MICROS_PM_KILL_TARGET_PGID);
    msg.reply_token = 4010;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    /* Same-session SIGCONT exception: put p3 in ep2's session (sid=1) -> kill(p3, SIGCONT) OK! */
    fixture.table.records[p3.slot].sid = 1;
    write_u32_sig(&msg.payload[4], MICROS_SIGCONT);
    write_u32_sig(&msg.payload[16], MICROS_PM_KILL_TARGET_PID);
    msg.reply_token = 4011;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );

    /* Set-UID exec elevation: pm_cred_apply_exec_setid raises ep2 euid/suid back to 0! */
    COORDINATOR_EXPECT(
        pm_cred_apply_exec_setid(
            &fixture.coordinator, &backend, &ctx, &fixture.table.records[1],
            MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID,
            (uint64_t)0 | ((uint64_t)555 << 32)
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[1].ruid == 1000
        && fixture.table.records[1].euid == 0
        && fixture.table.records[1].suid == 0
        && fixture.table.records[1].egid == 555
        && fixture.table.records[1].sgid == 555
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

static bool coordinator_clocks_and_timers_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .clock_read = sig_mock_clock_read,
        .timer_arm = sig_mock_timer_arm,
        .call = sig_mock_call,
        .reply = sig_mock_reply,
    };
    struct micros_pm_process_handle p_init;
    struct micros_pm_process_handle p3;
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;
    uint32_t tid1;
    uint32_t tid2;

    memset(&ctx, 0, sizeof(ctx));
    ctx.mock_mono_ns = UINT64_C(1000000000); /* 1.0 s */
    ctx.mock_cpu_ns = UINT64_C(123456700);
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.coordinator = &fixture.coordinator;
    ctx.next_return_status = MICROS_SYSCALL_ABI_OK;
    p_init = (struct micros_pm_process_handle){
        .slot = 0, .generation = fixture.table.records[0].generation
    };
    ep2 = fixture.table.records[1].endpoint;
    ep3 = ep2 + 1U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(
            &fixture.table, p_init, &fixture.table.records[1].command, 3, ep3, 150, 90, &p3
        ) == MICROS_PM_MODEL_OK
    );

    /* 1. CLOCK_GETRES + CLOCK_GETTIME (MONOTONIC, REALTIME, PROCESS_CPUTIME_ID). */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_CLOCK;
    msg.reply_token = 5001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETRES);
    write_u32_sig(&msg.payload[8], MICROS_CLOCK_MONOTONIC);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == 0
        && read_u64_sig(&resp.message.payload[24]) == MICROS_CLOCK_RESOLUTION_NS
    );
    write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETTIME);
    write_u32_sig(&msg.payload[8], MICROS_CLOCK_PROCESS_CPUTIME_ID);
    msg.reply_token = 5002;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && read_u64_sig(&resp.message.payload[16]) == 0
        && read_u64_sig(&resp.message.payload[24]) == UINT64_C(123456700)
    );

    /* 1b. CPT: CLOCK_GETCPUCLOCKID (pid=0 self, pid=p3 target, missing -> NOT_FOUND,
     * unprivileged cross-UID -> ACCESS, dynamic PID GETRES/GETTIME, invalid PID -> MALFORMED). */
    write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETCPUCLOCKID);
    write_u32_sig(&msg.payload[8], 0);
    msg.reply_token = 50021;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u32_sig(&resp.message.payload[12])
            == (MICROS_CLOCK_PID_TAG | (uint32_t)fixture.table.records[1].pid)
    );
    {
        uint32_t p3_clk = MICROS_CLOCK_PID_TAG | (uint32_t)fixture.table.records[p3.slot].pid;

        write_u32_sig(&msg.payload[8], (uint32_t)fixture.table.records[p3.slot].pid);
        msg.reply_token = 50022;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
            && read_u32_sig(&resp.message.payload[12]) == p3_clk
        );
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETRES);
        write_u32_sig(&msg.payload[8], p3_clk);
        msg.reply_token = 50023;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
            && read_u64_sig(&resp.message.payload[24]) == MICROS_CLOCK_RESOLUTION_NS
        );
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETTIME);
        write_u32_sig(&msg.payload[8], p3_clk);
        msg.reply_token = 50024;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
            && read_u64_sig(&resp.message.payload[24]) == UINT64_C(123456700)
        );
        /* Nonexistent PID -> NOT_FOUND on GETCPUCLOCKID and MALFORMED on GETTIME. */
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETCPUCLOCKID);
        write_u32_sig(&msg.payload[8], 9999);
        msg.reply_token = 50025;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_NOT_FOUND
        );
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETTIME);
        write_u32_sig(&msg.payload[8], MICROS_CLOCK_PID_TAG | 9999U);
        msg.reply_token = 50026;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_MALFORMED
        );
        /* Non-root p3 cannot query root p2 CPU clock -> ACCESS on GETCPUCLOCKID. */
        fixture.table.records[p3.slot].ruid = 1000;
        fixture.table.records[p3.slot].euid = 1000;
        fixture.table.records[p3.slot].suid = 1000;
        msg.source = ep3;
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETCPUCLOCKID);
        write_u32_sig(&msg.payload[8], (uint32_t)fixture.table.records[1].pid);
        msg.reply_token = 50027;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
        );
        fixture.table.records[p3.slot].ruid = 0;
        fixture.table.records[p3.slot].euid = 0;
        fixture.table.records[p3.slot].suid = 0;
        msg.source = ep2;
    }

    /* 2. CLOCK_SETTIME + boot sync: non-root p3 -> ACCESS; root ep2 sets REALTIME = 100.0s,
     * MONOTONIC stays 1.0s, and VFS receives SYNC_CLOCK with (target - (mono + boot))! */
    ctx.mock_boot_ns = UINT64_C(50000000); /* 50 ms boot counter */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_sync_clock(&fixture.coordinator, &backend, &ctx)
            == MICROS_PM_COORDINATOR_OK
        && ctx.vfs_clock_sync_count == 1
        && ctx.last_vfs_clock_offset == -INT64_C(50000000)
    );
    fixture.table.records[p3.slot].euid = 1000;
    msg.source = ep3;
    msg.reply_token = 5003;
    write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_SETTIME);
    write_u32_sig(&msg.payload[8], MICROS_CLOCK_REALTIME);
    write_u64_sig(&msg.payload[16], 100);
    write_u64_sig(&msg.payload[24], 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    msg.source = ep2;
    msg.reply_token = 5004;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.vfs_clock_sync_count == 2
        && ctx.last_vfs_clock_offset
            == (INT64_C(100000000000) - INT64_C(1000000000) - INT64_C(50000000))
    );
    write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_GETTIME);
    write_u64_sig(&msg.payload[16], 0);
    msg.reply_token = 5005;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && read_u64_sig(&resp.message.payload[16]) == 100
    );
    write_u32_sig(&msg.payload[8], MICROS_CLOCK_MONOTONIC);
    msg.reply_token = 5006;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && read_u64_sig(&resp.message.payload[16]) == 1
    );

    /* 3. Relative nanosleep on ep3 (0.5s -> deadline 1.5s mono) + absolute REALTIME sleep on ep2
     * (105.0s real); jumping REALTIME to 106.0s wakes ep2 immediately while leaving ep3 sleeping! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_NANOSLEEP;
    msg.reply_token = 5010;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_CLOCK_REALTIME);
    write_u32_sig(&msg.payload[8], 0);
    write_u64_sig(&msg.payload[16], 0);
    write_u64_sig(&msg.payload[24], UINT64_C(500000000));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
        && ctx.last_armed_ns == UINT64_C(1500000000)
    );
    msg.source = ep2;
    msg.reply_token = 5011;
    write_u32_sig(&msg.payload[8], MICROS_TIMER_ABSTIME);
    write_u64_sig(&msg.payload[16], 105);
    write_u64_sig(&msg.payload[24], 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
        && ctx.last_armed_ns == UINT64_C(1500000000)
    );
    /* Jump REALTIME to 106.0s from PID 1 -> wakes ep2 (token 5011) immediately, ep3 still sleeping! */
    ctx.reply_count = 0;
    memset(&msg, 0, sizeof(msg));
    msg.source = fixture.table.records[0].endpoint;
    msg.type = MICROS_PM_MESSAGE_CLOCK;
    msg.reply_token = 5012;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_SETTIME);
    write_u32_sig(&msg.payload[8], MICROS_CLOCK_REALTIME);
    write_u64_sig(&msg.payload[16], 106);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
        && fixture.table.records[1].sleep_reply_token == 0
        && fixture.table.records[p3.slot].sleep_reply_token == 5010
        && ctx.last_reply_token == 5011
        && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_OK
    );

    /* 4. Signal interruption of ep3's relative sleep at t=1.2s -> INTERRUPTED with rem=0.3s! */
    ctx.mock_mono_ns = UINT64_C(1200000000);
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 5013;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR1);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_USER_VIRTUAL_BASE + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_USER_VIRTUAL_BASE + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    {
        bool died = false;

        COORDINATOR_EXPECT(
            pm_coordinator_post_signal(
                &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGUSR1, false, &died
            ) == MICROS_PM_COORDINATOR_OK
            && !died
            && fixture.table.records[p3.slot].sleep_reply_token == 0
            && ctx.last_reply_token == 5010
            && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_INTERRUPTED
            && read_u64_sig(&ctx.last_reply.payload[16]) == 0
            && read_u64_sig(&ctx.last_reply.payload[24]) == UINT64_C(300000000)
            && ctx.last_armed_ns == 0
        );
    }

    /* 5. Expiration ordering + periodic overruns + exec preservation of ITIMER_REAL vs POSIX timer delete! */
    /* Install handlers for SIGUSR1 and SIGUSR2 on ep2. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 5020;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR1);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_USER_VIRTUAL_BASE + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_USER_VIRTUAL_BASE + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR2);
    msg.reply_token = 5021;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    /* Create tid1 (SIGUSR2, 50ms) and tid2 (SIGUSR1, 20ms, periodic 10ms) -> tid2 MUST fire FIRST! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_TIMER;
    msg.reply_token = 5022;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_CREATE);
    write_u32_sig(&msg.payload[8], MICROS_CLOCK_MONOTONIC);
    write_u32_sig(&msg.payload[12], MICROS_SIGUSR2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    tid1 = read_u32_sig(&resp.message.payload[12]);
    write_u32_sig(&msg.payload[12], MICROS_SIGUSR1);
    msg.reply_token = 5023;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    tid2 = read_u32_sig(&resp.message.payload[12]);
    COORDINATOR_EXPECT(tid1 != 0 && tid2 != 0 && tid1 != tid2);

    /* Arm tid1 = 50ms one-shot, tid2 = 20ms initial + 10ms periodic. */
    write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_SETTIME);
    write_u32_sig(&msg.payload[8], tid1);
    write_u32_sig(&msg.payload[12], 0);
    write_u64_sig(&msg.payload[16], UINT64_C(50000000));
    write_u64_sig(&msg.payload[24], 0);
    msg.reply_token = 5024;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    write_u32_sig(&msg.payload[8], tid2);
    write_u64_sig(&msg.payload[16], UINT64_C(20000000));
    write_u64_sig(&msg.payload[24], UINT64_C(10000000));
    msg.reply_token = 5025;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.last_armed_ns == UINT64_C(1220000000)
    );

    /* Advance clock to 1.255s (+55ms): tid2 expired at +20ms (overdue=35ms, 3 overruns!),
     * tid1 expired at +50ms (overdue=5ms) -> tid2 (SIGUSR1) fires strictly BEFORE tid1 (SIGUSR2)! */
    ctx.stage_log_count = 0;
    ctx.mock_mono_ns = UINT64_C(1255000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx)
            == MICROS_PM_COORDINATOR_OK
        && ctx.stage_log_count == 2
        && ctx.stage_log_signos[0] == MICROS_SIGUSR1
        && ctx.stage_log_signos[1] == MICROS_SIGUSR2
        && ctx.last_armed_ns == UINT64_C(1260000000)
    );
    /* Verify tid2 overruns == 3! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_TIMER;
    msg.reply_token = 5026;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_GETOVERRUN);
    write_u32_sig(&msg.payload[8], tid2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && read_u32_sig(&resp.message.payload[12]) == 3
    );

    /* Arm ITIMER_REAL (1s) on ep2, then exec_complete -> ITIMER_REAL survives, tid1/tid2 deleted! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_ITIMER;
    msg.reply_token = 5027;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_ITIMER_ALARM);
    write_u32_sig(&msg.payload[8], MICROS_ITIMER_REAL);
    write_u64_sig(&msg.payload[16], MICROS_CLOCK_NS_PER_SEC);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    COORDINATOR_EXPECT(
        micros_pm_exec_complete(
            &fixture.table,
            (struct micros_pm_process_handle){
                .slot = 1, .generation = fixture.table.records[1].generation
            },
            777, 888, &fixture.table.records[1].command
        ) == MICROS_PM_MODEL_OK
        && pm_timer_rearm_kernel(&fixture.coordinator, &backend, &ctx) == MICROS_PM_COORDINATOR_OK
        && ctx.last_armed_ns == UINT64_C(2255000000)
    );
    /* tid2 is gone (NOT_FOUND), ITIMER_REAL is still active (1.0s remaining)! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_TIMER;
    msg.reply_token = 5028;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_GETTIME);
    write_u32_sig(&msg.payload[8], tid2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_NOT_FOUND
    );
    msg.type = MICROS_PM_MESSAGE_ITIMER;
    msg.reply_token = 5029;
    write_u32_sig(&msg.payload[4], MICROS_PM_ITIMER_GET);
    write_u32_sig(&msg.payload[8], MICROS_ITIMER_REAL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && read_u64_sig(&resp.message.payload[16]) == MICROS_CLOCK_NS_PER_SEC
    );
    /* Disarm ITIMER_REAL -> kernel timer disarms to 0! */
    write_u32_sig(&msg.payload[4], MICROS_PM_ITIMER_ALARM);
    write_u64_sig(&msg.payload[16], 0);
    msg.reply_token = 5030;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.last_armed_ns == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* 6. Review-finding regressions:
     * (a) Relative CLOCK_REALTIME POSIX timer is unaffected by clock_settime(CLOCK_REALTIME).
     * (b) One-shot ITIMER_REAL expiration frees its global timer slot cleanly.
     * (c) Reentrant sweep from CLOCK_SETTIME (interrupting sleeper + firing timer) makes exactly
     *     one kernel timer_arm call (to 0) and never arms an already-expired deadline.
     * (d) nanosleep with an already-pending unblocked caught signal delivers EINTR immediately.
     * (e) wait and sigsuspend return BUSY while caller is sleeping.
     * (f) Periodic timer reload past INT64_MAX succeeds cleanly without silent disarm. */
    {
        uint32_t rel_rt_tid;
        uint32_t abs_rt_tid;
        bool itimer_still_allocated = false;

        /* (a) Create relative CLOCK_REALTIME timer (1s) and jump REALTIME +50s -> NOT expired! */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_TIMER;
        msg.reply_token = 5040;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_CREATE);
        write_u32_sig(&msg.payload[8], MICROS_CLOCK_REALTIME);
        write_u32_sig(&msg.payload[12], MICROS_SIGUSR1);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        rel_rt_tid = read_u32_sig(&resp.message.payload[12]);
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_SETTIME);
        write_u32_sig(&msg.payload[8], rel_rt_tid);
        write_u32_sig(&msg.payload[12], 0);
        write_u64_sig(&msg.payload[16], MICROS_CLOCK_NS_PER_SEC);
        write_u64_sig(&msg.payload[24], 0);
        msg.reply_token = 5041;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        /* Jump REALTIME from ~106s to 200s -> relative CLOCK_REALTIME timer must still have 1.0s left! */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_CLOCK;
        msg.reply_token = 5042;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_SETTIME);
        write_u32_sig(&msg.payload[8], MICROS_CLOCK_REALTIME);
        write_u64_sig(&msg.payload[16], 200);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_TIMER;
        msg.reply_token = 5043;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_GETTIME);
        write_u32_sig(&msg.payload[8], rel_rt_tid);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && read_u64_sig(&resp.message.payload[16]) == MICROS_CLOCK_NS_PER_SEC
        );
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_DELETE);
        msg.reply_token = 5044;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );

        /* (b) One-shot ITIMER_REAL expiration frees its global timer slot completely. */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_ITIMER;
        msg.reply_token = 5045;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_ITIMER_SET);
        write_u32_sig(&msg.payload[8], MICROS_ITIMER_REAL);
        write_u64_sig(&msg.payload[16], UINT64_C(10000000));
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        /* Install SIGALRM catch so ep2 stays alive on firing. */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_SIGACTION;
        msg.reply_token = 5046;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_SIGALRM);
        write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
        write_u64_sig(&msg.payload[16], MICROS_USER_VIRTUAL_BASE + 0x100);
        write_u64_sig(&msg.payload[24], MICROS_USER_VIRTUAL_BASE + 0x200);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        ctx.mock_mono_ns += UINT64_C(15000000);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx)
                == MICROS_PM_COORDINATOR_OK
            && ctx.last_armed_ns == 0
        );
        for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
            if (fixture.table.timers[i].owner_slot != 0) {
                itimer_still_allocated = true;
            }
        }
        COORDINATOR_EXPECT(!itimer_still_allocated);

        /* (c) Reentrant sweep during CLOCK_SETTIME: arm abs REALTIME timer on ep3 (210s) AND
         * abs REALTIME sleep on ep3 (215s); jumping REALTIME to 220s sweeps both without
         * reentrant mid-sweep arming of an already-expired deadline! */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = MICROS_PM_MESSAGE_TIMER;
        msg.reply_token = 5050;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_CREATE);
        write_u32_sig(&msg.payload[8], MICROS_CLOCK_REALTIME);
        write_u32_sig(&msg.payload[12], MICROS_SIGUSR1);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        abs_rt_tid = read_u32_sig(&resp.message.payload[12]);
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_SETTIME);
        write_u32_sig(&msg.payload[8], abs_rt_tid);
        write_u32_sig(&msg.payload[12], MICROS_TIMER_ABSTIME);
        write_u64_sig(&msg.payload[16], UINT64_C(210) * MICROS_CLOCK_NS_PER_SEC);
        msg.reply_token = 5051;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = MICROS_PM_MESSAGE_NANOSLEEP;
        msg.reply_token = 5052;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_CLOCK_REALTIME);
        write_u32_sig(&msg.payload[8], MICROS_TIMER_ABSTIME);
        write_u64_sig(&msg.payload[16], 215);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
        );
        /* (e) While ep3 is sleeping, wait and sigsuspend both reject with BUSY! */
        msg = exit_wait_test_message(ep3, MICROS_PM_MESSAGE_WAIT, 5053, 0);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_BUSY
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = MICROS_PM_MESSAGE_SIGSUSPEND;
        msg.reply_token = 5054;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_BUSY
        );
        /* Jump REALTIME to 220s -> arm_count increases by ONLY 1 (disarm to 0), never expired arm! */
        ctx.arm_count = 0;
        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_CLOCK;
        msg.reply_token = 5055;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_SETTIME);
        write_u32_sig(&msg.payload[8], MICROS_CLOCK_REALTIME);
        write_u64_sig(&msg.payload[16], 220);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && ctx.arm_count == 1
            && ctx.last_armed_ns == 0
            && fixture.table.records[p3.slot].sleep_reply_token == 0
        );

        /* (f) Periodic reload past INT64_MAX stays armed cleanly! */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_CLOCK;
        msg.reply_token = 5056;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_CLOCK_SETTIME);
        write_u32_sig(&msg.payload[8], MICROS_CLOCK_REALTIME);
        write_u64_sig(&msg.payload[16], ((uint64_t)INT64_MAX - UINT64_C(50000000)) / MICROS_CLOCK_NS_PER_SEC);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = MICROS_PM_MESSAGE_TIMER;
        msg.reply_token = 5057;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_SETTIME);
        write_u32_sig(&msg.payload[8], abs_rt_tid);
        write_u32_sig(&msg.payload[12], MICROS_TIMER_ABSTIME);
        write_u64_sig(&msg.payload[16], (uint64_t)INT64_MAX - UINT64_C(10000000));
        write_u64_sig(&msg.payload[24], UINT64_C(100000000));
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
        );
        ctx.mock_mono_ns += UINT64_C(60000000);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx)
                == MICROS_PM_COORDINATOR_OK
            && ctx.last_armed_ns != 0
        );
        /* Clean up abs_rt_tid. */
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = MICROS_PM_MESSAGE_TIMER;
        msg.reply_token = 5058;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_TIMER_DELETE);
        write_u32_sig(&msg.payload[8], abs_rt_tid);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && ctx.last_armed_ns == 0
        );

        /* (d) nanosleep with an already-pending unblocked caught signal replies EINTR immediately! */
        fixture.table.records[p3.slot].signals.pending |= MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
        fixture.table.records[p3.slot].signals.mask &= ~MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
        ctx.arm_count = 0;
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = MICROS_PM_MESSAGE_NANOSLEEP;
        msg.reply_token = 5060;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_CLOCK_MONOTONIC);
        write_u64_sig(&msg.payload[16], 1);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
            && fixture.table.records[p3.slot].sleep_reply_token == 0
            && ctx.last_reply_token == 5060
            && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_INTERRUPTED
            && ctx.arm_count == 0
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

struct som26_mock_ctx {
    struct signal_mock_ctx base;
    struct micros_pm_rusage_snapshot mock_rusage[MICROS_PM_PROCESS_CAPACITY];
    struct micros_user_context mock_regs[MICROS_PM_PROCESS_CAPACITY];
    uint64_t mock_word;
    uint64_t fault_claimed_mask;
    uint32_t trace_resume_count;
    uint32_t core_write_count;
    bool core_write_fail;
    bool fail_rusage_grant;
    uint32_t vfs_quiesce_count;
    bool vfs_quiesce_fail;
    uint32_t system_shutdown_count;
    uint32_t last_shutdown_mode;
    uint8_t last_core[4096];
    uint32_t last_core_size;
    struct micros_pm_rusage_snapshot last_rusage_copied;
    uint32_t rusage_copy_count;
    struct micros_user_context grant_regs_buf;
    uint32_t vfs_rlimit_sync_count;
    uint32_t last_vfs_rlimit_res;
    uint64_t last_vfs_rlimit_cur;
    uint64_t last_vfs_rlimit_max;
    uint32_t vm_rlimit_sync_count;
    uint64_t last_vm_rlimit_as;
    uint64_t last_vm_rlimit_data;
    uint32_t last_trace_mem_mode;
    uint32_t trace_syscall_calls;
    uint64_t trace_syscall_mask;
};

static uint16_t som26_ep_slot(micros_endpoint_t ep)
{
    return (uint16_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));
}

static micros_runtime_result_t som26_signal_stop(void *c, micros_endpoint_t ep, bool stop)
{
    struct som26_mock_ctx *m = c;
    uint16_t s = som26_ep_slot(ep) % MICROS_PM_PROCESS_CAPACITY;

    /* Mirror real kernel RTS_INACTIVE rejection on signal_stop while fault-claimed! */
    if ((m->fault_claimed_mask & (UINT64_C(1) << s)) != 0) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return sig_mock_stop(&m->base, ep, stop);
}

static micros_runtime_result_t som26_signal_stage(
    void *c, micros_endpoint_t ep, const struct micros_pm_signal_delivery *d
)
{
    struct som26_mock_ctx *m = c;
    uint16_t s = som26_ep_slot(ep) % MICROS_PM_PROCESS_CAPACITY;

    m->fault_claimed_mask &= ~(UINT64_C(1) << s);
    return sig_mock_stage(&m->base, ep, d);
}

static micros_runtime_result_t som26_rusage_read(
    void *c, micros_endpoint_t ep, struct micros_pm_rusage_snapshot *out
)
{
    struct som26_mock_ctx *m = c;
    uint16_t s = som26_ep_slot(ep);

    *out = m->mock_rusage[s % MICROS_PM_PROCESS_CAPACITY];
    out->version = MICROS_PM_RUSAGE_SNAPSHOT_VERSION;
    out->size = MICROS_PM_RUSAGE_SNAPSHOT_SIZE;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t som26_trace_regs(
    void *c, micros_endpoint_t ep, bool write, struct micros_user_context *regs
)
{
    struct som26_mock_ctx *m = c;
    uint16_t s = som26_ep_slot(ep) % MICROS_PM_PROCESS_CAPACITY;

    if (write) {
        m->mock_regs[s] = *regs;
    } else {
        *regs = m->mock_regs[s];
    }
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t som26_trace_mem(
    void *c, micros_endpoint_t ep, uint32_t mode, uint64_t va, void *buf, uint32_t len
)
{
    struct som26_mock_ctx *m = c;
    (void)ep;
    m->last_trace_mem_mode = mode;
    if (va < MICROS_USER_VIRTUAL_BASE) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    if (mode != MICROS_PM_TRACE_MEM_READ) {
        if (len == sizeof(uint64_t)) {
            memcpy(&m->mock_word, buf, sizeof(uint64_t));
        }
    } else {
        if (len == sizeof(uint64_t)) {
            memcpy(buf, &m->mock_word, sizeof(uint64_t));
        } else {
            memset(buf, 0x5c, len);
        }
    }
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t som26_trace_resume(void *c, micros_endpoint_t ep)
{
    struct som26_mock_ctx *m = c;
    uint16_t s = som26_ep_slot(ep) % MICROS_PM_PROCESS_CAPACITY;

    m->fault_claimed_mask &= ~(UINT64_C(1) << s);
    ++m->trace_resume_count;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t som26_trace_syscall(void *c, micros_endpoint_t ep, bool enable)
{
    struct som26_mock_ctx *m = c;
    uint16_t s = som26_ep_slot(ep) % MICROS_PM_PROCESS_CAPACITY;

    ++m->trace_syscall_calls;
    if (enable) {
        m->trace_syscall_mask |= (UINT64_C(1) << s);
    } else {
        m->trace_syscall_mask &= ~(UINT64_C(1) << s);
    }
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t som26_grant_create(
    void *c, micros_endpoint_t grantee, uintptr_t base, size_t len, uint32_t perms,
    micros_grant_t *out
)
{
    struct som26_mock_ctx *m = c;
    (void)grantee;
    (void)perms;
    if (len <= sizeof(m->last_core)) {
        memcpy(m->last_core, (const void *)base, len);
        m->last_core_size = (uint32_t)len;
    }
    *out = 0x101U;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t som26_grant_revoke(void *c, micros_grant_t g)
{
    (void)c;
    (void)g;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t som26_grant_copy_from(
    void *c, micros_endpoint_t grantor, micros_grant_t grant, size_t off,
    uintptr_t local, size_t len
)
{
    struct som26_mock_ctx *m = c;
    (void)grantor;
    (void)grant;
    (void)off;
    if (len == sizeof(struct micros_user_context)) {
        memcpy((void *)local, &m->grant_regs_buf, len);
        return MICROS_SYSCALL_ABI_OK;
    }
    return MICROS_SYSCALL_ABI_RANGE;
}

static micros_runtime_result_t som26_grant_copy_to(
    void *c, micros_endpoint_t grantor, micros_grant_t grant, size_t off,
    uintptr_t local, size_t len
)
{
    struct som26_mock_ctx *m = c;
    (void)grantor;
    (void)grant;
    (void)off;
    if (len == sizeof(struct micros_pm_rusage_snapshot)) {
        if (m->fail_rusage_grant) {
            return MICROS_SYSCALL_ABI_STALE_GRANT;
        }
        memcpy(&m->last_rusage_copied, (const void *)local, len);
        ++m->rusage_copy_count;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (len == sizeof(struct micros_user_context)) {
        memcpy(&m->grant_regs_buf, (const void *)local, len);
        return MICROS_SYSCALL_ABI_OK;
    }
    return MICROS_SYSCALL_ABI_RANGE;
}

static micros_runtime_result_t som26_call(
    void *c, micros_endpoint_t peer, struct micros_ipc_message *msg
)
{
    struct som26_mock_ctx *m = c;

    if (msg->type == MICROS_VFS_MESSAGE_PM_CONTROL
        && read_u32_sig(&msg->payload[4]) == MICROS_VFS_CONTROL_WRITE_CORE) {
        ++m->core_write_count;
        memset(msg, 0, sizeof(*msg));
        msg->source = peer;
        msg->type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
        write_u32_sig(&msg->payload[0], MICROS_VFS_PROTOCOL_VERSION);
        write_u32_sig(&msg->payload[4], MICROS_VFS_CONTROL_WRITE_CORE);
        write_u32_sig(
            &msg->payload[8],
            (uint32_t)(int32_t)(m->core_write_fail
                                ? MICROS_VFS_CONTROL_RESULT_ACCESS
                                : MICROS_VFS_CONTROL_RESULT_OK)
        );
        return MICROS_SYSCALL_ABI_OK;
    }
    if (msg->type == MICROS_VFS_MESSAGE_PM_CONTROL
        && read_u32_sig(&msg->payload[4]) == MICROS_VFS_CONTROL_QUIESCE) {
        ++m->vfs_quiesce_count;
        memset(msg, 0, sizeof(*msg));
        msg->source = peer;
        msg->type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
        write_u32_sig(&msg->payload[0], MICROS_VFS_PROTOCOL_VERSION);
        write_u32_sig(&msg->payload[4], MICROS_VFS_CONTROL_QUIESCE);
        write_u32_sig(
            &msg->payload[8],
            (uint32_t)(int32_t)(m->vfs_quiesce_fail
                                ? MICROS_VFS_CONTROL_RESULT_IO
                                : MICROS_VFS_CONTROL_RESULT_OK)
        );
        return MICROS_SYSCALL_ABI_OK;
    }
    if (msg->type == MICROS_VFS_MESSAGE_PM_CONTROL
        && read_u32_sig(&msg->payload[4]) == MICROS_VFS_CONTROL_SYNC_RLIMIT) {
        ++m->vfs_rlimit_sync_count;
        m->last_vfs_rlimit_res = read_u32_sig(&msg->payload[8]);
        m->last_vfs_rlimit_cur = read_u64_sig(&msg->payload[16]);
        m->last_vfs_rlimit_max = read_u64_sig(&msg->payload[24]);
    }
    if (msg->type == MICROS_VM_MESSAGE_PM_CONTROL
        && read_u32_sig(&msg->payload[4]) == MICROS_VM_CONTROL_SYNC_RLIMIT) {
        ++m->vm_rlimit_sync_count;
        m->last_vm_rlimit_as = read_u64_sig(&msg->payload[16]);
        m->last_vm_rlimit_data = read_u64_sig(&msg->payload[24]);
    }
    return sig_mock_call(&m->base, peer, msg);
}

static micros_runtime_result_t som26_system_shutdown(void *c, uint32_t mode)
{
    struct som26_mock_ctx *m = c;

    ++m->system_shutdown_count;
    m->last_shutdown_mode = mode;
    return MICROS_SYSCALL_ABI_OK;
}

static bool coordinator_ptrace_rusage_and_coredump_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    static struct som26_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .clock_read = sig_mock_clock_read,
        .timer_arm = sig_mock_timer_arm,
        .rusage_read = som26_rusage_read,
        .trace_regs = som26_trace_regs,
        .trace_mem = som26_trace_mem,
        .trace_resume = som26_trace_resume,
        .trace_syscall = som26_trace_syscall,
        .grant_create = som26_grant_create,
        .grant_revoke = som26_grant_revoke,
        .grant_copy_from = som26_grant_copy_from,
        .grant_copy_to = som26_grant_copy_to,
        .call = som26_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    struct micros_pm_process_handle p2;
    struct micros_pm_process_handle p3;
    struct micros_pm_process_handle p4;
    micros_endpoint_t ep1;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;
    micros_endpoint_t ep4;

    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.base.coordinator = &fixture.coordinator;
    ctx.base.mock_mono_ns = UINT64_C(1000000000);
    ep1 = fixture.table.records[0].endpoint;
    ep2 = fixture.table.records[1].endpoint;
    p2 = (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation};
    ep3 = ep2 + 1U;
    ep4 = ep2 + 2U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 3, ep3, 200, 1, &p3)
            == MICROS_PM_MODEL_OK
        && micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 4, ep4, 201, 2, &p4)
            == MICROS_PM_MODEL_OK
    );

    /* 1. PTRACE_TRACEME by p3 + ebreak hardware fault (cause 3 -> SIGTRAP) + GETREGS/SETREGS/PEEK/POKE + CONT! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 6001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_TRACEME);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && pm_ptrace_is_traced(&fixture.table, p3.slot)
    );
    /* Duplicate TRACEME rejected with ACCESS */
    msg.reply_token = 6002;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* p3 hits ebreak (cause=3 -> SIGTRAP) -> stops for p2 without dying! */
    ctx.mock_regs[som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY].sepc = MICROS_APPLICATION_ENTRY + 0x40;
    ctx.mock_regs[som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY].a0 = 0x1111;
    ctx.mock_regs[som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY].sp = MICROS_APPLICATION_STACK_TOP - 128;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(&fixture.coordinator, &backend, &ctx, ep3, 3)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_RUNNING
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) != 0
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_FAULT_CLAIMED) != 0
        && fixture.table.ext[p3.slot].trace_stop_signal == MICROS_SIGTRAP
    );

    /* p2 calls WAIT(pid=3, flags=0 — WITHOUT WUNTRACED!) -> observes STOPPED + SIGTRAP! */
    msg = exit_wait_test_message(ep2, MICROS_PM_MESSAGE_WAIT, 6003, 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && read_u64_sig(&resp.message.payload[16]) == 3
        && read_u32_sig(&resp.message.payload[24]) == MICROS_PM_EXIT_STOPPED
        && read_u32_sig(&resp.message.payload[28]) == MICROS_SIGTRAP
    );

    /* Non-tracer p4 cannot GETREGS/POKE p3 (ACCESS)! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 6004;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_GETREGS);
    write_u64_sig(&msg.payload[8], 3);
    write_u32_sig(&msg.payload[32], 55);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* Tracer p2 reads & patches regs, PEEKDATA & POKEDATA, then CONT(0) -> invokes trace_resume! */
    msg.source = ep2;
    msg.reply_token = 6005;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.grant_regs_buf.sepc == MICROS_APPLICATION_ENTRY + 0x40
        && ctx.grant_regs_buf.a0 == 0x1111
    );
    ctx.grant_regs_buf.sepc = MICROS_APPLICATION_ENTRY + 0x44;
    ctx.grant_regs_buf.a0 = 0x2222;
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_SETREGS);
    msg.reply_token = 6006;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.mock_regs[som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY].a0 == 0x2222
    );
    ctx.mock_word = UINT64_C(0x1122334455667788);
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 6007;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_PEEKDATA);
    write_u64_sig(&msg.payload[8], 3);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == UINT64_C(0x1122334455667788)
    );
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_POKEDATA);
    write_u64_sig(&msg.payload[24], UINT64_C(0xaabbccddeeff0011));
    msg.reply_token = 6008;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.mock_word == UINT64_C(0xaabbccddeeff0011)
        && ctx.last_trace_mem_mode == MICROS_PM_TRACE_MEM_WRITE_DATA
    );
    /* PTRACE_POKETEXT dispatches WRITE_TEXT mode! */
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_POKETEXT);
    write_u64_sig(&msg.payload[24], UINT64_C(0x9002900200000013));
    msg.reply_token = 60081;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.last_trace_mem_mode == MICROS_PM_TRACE_MEM_WRITE_TEXT
    );
    /* PTRACE_SETOPTIONS rejects unknown option bits and sets O_TRACESYSGOOD! */
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_SETOPTIONS);
    write_u64_sig(&msg.payload[16], 0);
    write_u64_sig(&msg.payload[24], UINT64_C(0x2));
    msg.reply_token = 60082;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_MALFORMED
    );
    write_u64_sig(&msg.payload[24], MICROS_PM_PTRACE_O_TRACESYSGOOD);
    msg.reply_token = 60083;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_SYSGOOD) != 0U
    );
    /* PTRACE_SYSCALL arms kernel syscall tracing and resumes tracee; SYSCALL_ENTRY & EXIT report SIGTRAP|0x80 + GETEVENTMSG! */
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_SYSCALL);
    write_u64_sig(&msg.payload[16], 0);
    write_u64_sig(&msg.payload[24], 0);
    msg.reply_token = 60084;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.trace_resume_count == 1
        && (ctx.trace_syscall_mask & (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY))) != 0U
    );
    ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &fixture.coordinator, &backend, &ctx, ep3, (int32_t)MICROS_FAULT_CAUSE_SYSCALL_ENTRY
        ) == MICROS_PM_COORDINATOR_OK
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_SYSCALL_STOP) != 0U
        && fixture.table.ext[p3.slot].trace_stop_signal == (uint8_t)(MICROS_SIGTRAP | 0x80U)
        && fixture.table.ext[p3.slot].trace_event_msg == MICROS_PM_PTRACE_EVENT_SYSCALL_ENTRY
    );
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_GETEVENTMSG);
    write_u64_sig(&msg.payload[16], 0);
    write_u64_sig(&msg.payload[24], 0);
    msg.reply_token = 60085;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == MICROS_PM_PTRACE_EVENT_SYSCALL_ENTRY
    );
    /* Resume with PTRACE_SYSCALL -> SYSCALL_EXIT reports EVENT_SYSCALL_EXIT! */
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_SYSCALL);
    msg.reply_token = 60086;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &fixture.coordinator, &backend, &ctx, ep3, (int32_t)MICROS_FAULT_CAUSE_SYSCALL_EXIT
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.table.ext[p3.slot].trace_stop_signal == (uint8_t)(MICROS_SIGTRAP | 0x80U)
        && fixture.table.ext[p3.slot].trace_event_msg == MICROS_PM_PTRACE_EVENT_SYSCALL_EXIT
    );
    /* CONT(0) clears fault stop & disarms kernel syscall tracing while preserving SYSGOOD! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 6009;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_CONT);
    write_u64_sig(&msg.payload[8], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.trace_resume_count == 3
        && (ctx.trace_syscall_mask & (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY))) == 0U
        && fixture.table.ext[p3.slot].trace_flags == MICROS_PM_TRACE_FLAG_SYSGOOD
    );
    /* Untraced orphaned SYSCALL_ENTRY on p4 auto-resumes without killing p4! */
    ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep4) % MICROS_PM_PROCESS_CAPACITY));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &fixture.coordinator, &backend, &ctx, ep4, (int32_t)MICROS_FAULT_CAUSE_SYSCALL_ENTRY
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p4.slot].state == MICROS_PM_PROCESS_RUNNING
        && ctx.trace_resume_count == 4
    );
    /* Traced process WITHOUT MICROS_PM_TRACE_FLAG_SYSCALL auto-resumes stale SYSCALL_ENTRY instead of stopping! */
    ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &fixture.coordinator, &backend, &ctx, ep3, (int32_t)MICROS_FAULT_CAUSE_SYSCALL_ENTRY
        ) == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_RUNNING
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) == 0U
        && ctx.trace_resume_count == 5
    );
    /* Tracer exit while p3 is armed and stopped at SYSCALL_ENTRY auto-detaches and resumes p3 (NOT killed)! */
    {
        struct micros_pm_process_ext saved_ext = fixture.table.ext[p3.slot];

        fixture.table.ext[p3.slot].trace_flags |= MICROS_PM_TRACE_FLAG_SYSCALL;
        ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY));
        COORDINATOR_EXPECT(
            micros_pm_coordinator_fault_exit(
                &fixture.coordinator, &backend, &ctx, ep3, (int32_t)MICROS_FAULT_CAUSE_SYSCALL_ENTRY
            ) == MICROS_PM_COORDINATOR_OK
            && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_SYSCALL_STOP) != 0U
            && pm_ptrace_on_tracer_exit(&fixture.coordinator, &backend, &ctx, p2)
                == MICROS_PM_COORDINATOR_OK
            && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_RUNNING
            && fixture.table.ext[p3.slot].tracer.generation == 0
            && fixture.table.ext[p3.slot].trace_flags == 0
            && ctx.trace_resume_count == 6
        );
        fixture.table.ext[p3.slot] = saved_ext;
        fixture.table.ext[p3.slot].trace_flags = 0;
    }

    /* 2. Negative PTRACE_ATTACH checks (self, PID 1, already traced, cycle, credential mismatch)! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 6010;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_ATTACH);
    write_u64_sig(&msg.payload[8], 4); /* self */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    write_u64_sig(&msg.payload[8], 1); /* reaper */
    msg.reply_token = 6011;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    write_u64_sig(&msg.payload[8], 3); /* already traced by p2 -> BUSY */
    msg.reply_token = 6012;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_BUSY
    );
    /* Cycle: p3 tries to attach to its own tracer p2 -> ACCESS! */
    msg.source = ep3;
    write_u64_sig(&msg.payload[8], 2);
    msg.reply_token = 6013;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    /* Non-root credential mismatch: p4 (uid 1000) tries to attach to p2 (uid 0) -> ACCESS! */
    fixture.table.records[p4.slot].ruid = 1000;
    fixture.table.records[p4.slot].euid = 1000;
    fixture.table.records[p4.slot].suid = 1000;
    msg.source = ep4;
    write_u64_sig(&msg.payload[8], 2);
    msg.reply_token = 6014;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* 3. RLIMIT_CORE non-root max-raise rejection, valid cur enable, ELF64 ET_CORE + WCOREDUMP,
     * plus cumulative rusage & WAIT4! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_RLIMIT;
    msg.reply_token = 6020;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_CORE);
    write_u64_sig(&msg.payload[16], 4096);
    write_u64_sig(&msg.payload[24], MICROS_PM_CORE_LIMIT_DEFAULT + 1);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    /* Valid RLIMIT_CORE set by p4 (cur=4096 <= max=65536) */
    write_u64_sig(&msg.payload[24], MICROS_PM_CORE_LIMIT_DEFAULT);
    msg.reply_token = 6021;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.ext[p4.slot].rlim_core_cur == 4096
    );
    /* Seed p4's rusage & regs and kill p4 with SIGABRT -> writes ELF64 ET_CORE + WCOREDUMP! */
    ctx.mock_rusage[som26_ep_slot(ep4) % MICROS_PM_PROCESS_CAPACITY] = (struct micros_pm_rusage_snapshot){
        .utime_ns = 12000000, .stime_ns = 3000000, .maxrss_kib = 64, .minflt = 5, .nvcsw = 8, .nivcsw = 2,
    };
    ctx.mock_regs[som26_ep_slot(ep4) % MICROS_PM_PROCESS_CAPACITY].sepc = MICROS_APPLICATION_ENTRY + 0x88;
    ctx.mock_regs[som26_ep_slot(ep4) % MICROS_PM_PROCESS_CAPACITY].sp = MICROS_APPLICATION_STACK_TOP - 256;
    ctx.mock_regs[som26_ep_slot(ep4) % MICROS_PM_PROCESS_CAPACITY].a0 = 0x4242;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 6022;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGABRT);
    write_u64_sig(&msg.payload[8], 4);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.core_write_count == 1
        && ctx.last_core_size >= 516
        && ctx.last_core[0] == 0x7f && ctx.last_core[1] == 'E'
        && ctx.last_core[2] == 'L' && ctx.last_core[3] == 'F'
        && ctx.last_core[4] == 2 && ctx.last_core[5] == 1
        && ctx.last_core[16] == 4 /* ET_CORE */
        && ctx.last_core[18] == 243 /* EM_RISCV */
        && fixture.table.records[p4.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[p4.slot].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[p4.slot].exit_code == (MICROS_SIGABRT | MICROS_PM_EXIT_FLAG_COREDUMP)
    );
    /* p2 reaps p4 with WAIT4 (MICROS_PM_WAIT_RUSAGE) -> copies exact rusage & accumulates child_rusage! */
    msg = exit_wait_test_message(ep2, MICROS_PM_MESSAGE_WAIT, 6023, 4);
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_RUSAGE);
    write_u32_sig(&msg.payload[24], 77);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.rusage_copy_count == 1
        && ctx.last_rusage_copied.utime_ns == 12000000
        && ctx.last_rusage_copied.stime_ns == 3000000
        && ctx.last_rusage_copied.maxrss_kib == 64
        && ctx.last_rusage_copied.minflt == 5
        && ctx.last_rusage_copied.nvcsw == 8
        && fixture.table.ext[p2.slot].child_rusage.utime_ns == 12000000
        && fixture.table.ext[p2.slot].child_rusage.maxrss_kib == 64
    );

    /* 4. ITIMER_VIRTUAL & ITIMER_PROF fire SIGVTALRM & SIGPROF when CPU time advances! */
    ctx.mock_rusage[som26_ep_slot(ep2) % MICROS_PM_PROCESS_CAPACITY].utime_ns = 1000000;
    ctx.mock_rusage[som26_ep_slot(ep2) % MICROS_PM_PROCESS_CAPACITY].stime_ns = 500000;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 6030;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGVTALRM);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_ITIMER;
    msg.reply_token = 6031;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_ITIMER_SET);
    write_u32_sig(&msg.payload[8], MICROS_ITIMER_VIRTUAL);
    write_u64_sig(&msg.payload[16], 2000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.base.last_armed_ns == UINT64_C(1005000000)
    );
    ctx.mock_rusage[som26_ep_slot(ep2) % MICROS_PM_PROCESS_CAPACITY].utime_ns = 3500000;
    ctx.base.stage_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx)
            == MICROS_PM_COORDINATOR_OK
        && ctx.base.stage_count == 1
        && ctx.base.last_stage.signo == MICROS_SIGVTALRM
        && fixture.table.ext[p2.slot].itimer_virt_deadline_ns == 0
    );

    /* 5. Tracer exit auto-detaches and resumes trace-stopped tracee p3! */
    COORDINATOR_EXPECT(
        pm_ptrace_stop_and_notify(
            &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGUSR1, false, false
        ) == MICROS_PM_COORDINATOR_OK
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) != 0
    );
    ctx.base.stop_count = 0;
    msg = exit_wait_test_message(ep2, MICROS_PM_MESSAGE_EXIT, 6040, 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && !pm_ptrace_is_traced(&fixture.table, p3.slot)
        && fixture.table.ext[p3.slot].trace_flags == 0
        && ctx.base.stop_count == 1 && !ctx.base.last_stop_value
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    return true;
}

static bool coordinator_ptrace_rusage_review_regressions(void)
{
    struct coordinator_spawn_fixture fixture;
    static struct som26_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = som26_signal_stage,
        .signal_return = sig_mock_return,
        .signal_stop = som26_signal_stop,
        .kill_begin = sig_mock_kill_begin,
        .clock_read = sig_mock_clock_read,
        .timer_arm = sig_mock_timer_arm,
        .rusage_read = som26_rusage_read,
        .trace_regs = som26_trace_regs,
        .trace_mem = som26_trace_mem,
        .trace_resume = som26_trace_resume,
        .trace_syscall = som26_trace_syscall,
        .grant_create = som26_grant_create,
        .grant_revoke = som26_grant_revoke,
        .grant_copy_from = som26_grant_copy_from,
        .grant_copy_to = som26_grant_copy_to,
        .call = som26_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    struct micros_pm_process_handle p2;
    struct micros_pm_process_handle p3;
    struct micros_pm_process_handle p4;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;
    micros_endpoint_t ep4;

    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.base.coordinator = &fixture.coordinator;
    ctx.base.mock_mono_ns = UINT64_C(2000000000);
    ep2 = fixture.table.records[1].endpoint;
    p2 = (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation};
    ep3 = ep2 + 1U;
    ep4 = ep2 + 2U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 3, ep3, 210, 1, &p3)
            == MICROS_PM_MODEL_OK
        && micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 4, ep4, 211, 2, &p4)
            == MICROS_PM_MODEL_OK
    );

    /* H3a: Fault-stopped tracee p3 has caught SIGUSR1 (10) AND a lower-numbered unmasked
     * pending SIGINT (2). PTRACE_CONT(p3, SIGUSR1) must stage SIGUSR1 cleanly without
     * letting SIGINT call signal_stop() on the RTS_INACTIVE fault-claimed thread! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 7001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR1);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 7002;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_TRACEME);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY));
    COORDINATOR_EXPECT(
        pm_ptrace_stop_and_notify(
            &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGTRAP, true, false
        ) == MICROS_PM_COORDINATOR_OK
    );
    /* Queue lower-numbered unmasked SIGINT while trace-stopped */
    fixture.table.records[p3.slot].signals.pending |= MICROS_SIGNAL_BIT(MICROS_SIGINT);
    ctx.base.stage_count = 0;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 7003;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_CONT);
    write_u64_sig(&msg.payload[8], 3);
    write_u64_sig(&msg.payload[24], MICROS_SIGUSR1);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.base.stage_count == 1
        && ctx.base.last_stage.signo == MICROS_SIGUSR1
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_RUNNING
    );

    /* H3b: Fault-stopped tracee resumed with SIGSTOP transitions cleanly to stopped (NOT killed!),
     * and masked caught SIGUSR1 is deferred (NOT killed!). */
    fixture.table.records[p3.slot].signals.pending = 0;
    fixture.table.records[p3.slot].signals.mask = MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
    ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY));
    COORDINATOR_EXPECT(
        pm_ptrace_stop_and_notify(
            &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGTRAP, true, false
        ) == MICROS_PM_COORDINATOR_OK
    );
    ctx.trace_resume_count = 0;
    msg.reply_token = 7004;
    write_u64_sig(&msg.payload[24], MICROS_SIGUSR1); /* masked! */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_RUNNING
        && ctx.trace_resume_count == 1
        && (fixture.table.records[p3.slot].signals.pending & MICROS_SIGNAL_BIT(MICROS_SIGUSR1)) != 0
    );
    fixture.table.records[p3.slot].signals.pending = 0;
    fixture.table.records[p3.slot].signals.mask = 0;
    ctx.fault_claimed_mask |= (UINT64_C(1) << (som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY));
    COORDINATOR_EXPECT(
        pm_ptrace_stop_and_notify(
            &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGTRAP, true, false
        ) == MICROS_PM_COORDINATOR_OK
    );
    ctx.trace_resume_count = 0;
    msg.reply_token = 7005;
    write_u64_sig(&msg.payload[24], MICROS_SIGSTOP);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_RUNNING
        && ctx.trace_resume_count == 1
        && (fixture.table.records[p3.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
    );

    /* H4.3: SIGCONT sent while tracee is BOTH job-control stopped AND trace-stopped must NOT
     * lift kernel signal_stop behind the tracer's back! */
    COORDINATOR_EXPECT(
        pm_ptrace_stop_and_notify(
            &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGSTOP, false, false
        ) == MICROS_PM_COORDINATOR_OK
    );
    ctx.base.stop_count = 0;
    {
        bool died = false;
        COORDINATOR_EXPECT(
            pm_coordinator_post_signal(
                &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGCONT, false, &died
            ) == MICROS_PM_COORDINATOR_OK
            && !died
            && ctx.base.stop_count == 0 /* kernel stop stays engaged! */
            && (fixture.table.records[p3.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
            && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) != 0
        );
    }

    /* H4.1: Queued pending signal during trace-stop is delivered on PTRACE_DETACH(0), NOT stranded! */
    fixture.table.records[p3.slot].signals.pending |= MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
    ctx.base.stage_count = 0;
    msg.reply_token = 7006;
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_DETACH);
    write_u64_sig(&msg.payload[24], 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.base.stage_count == 1
        && ctx.base.last_stage.signo == MICROS_SIGUSR1
    );

    /* H4.2: PTRACE_ATTACH on an already job-control-stopped process immediately sets
     * MICROS_PM_TRACE_FLAG_STOPPED and wakes a waiting tracer! */
    {
        bool died = false;
        COORDINATOR_EXPECT(
            pm_coordinator_post_signal(
                &fixture.coordinator, &backend, &ctx, p3, MICROS_SIGSTOP, false, &died
            ) == MICROS_PM_COORDINATOR_OK
            && (fixture.table.records[p3.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
        );
    }
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 7007;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PTRACE_ATTACH);
    write_u64_sig(&msg.payload[8], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) != 0
        && (fixture.table.ext[p3.slot].trace_flags & MICROS_PM_TRACE_FLAG_STOP_UNREPORTED) != 0
    );

    /* M8: setrlimit/getrlimit on RLIMIT_NOFILE persists lowered limits and rejects exceeding ceiling! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_RLIMIT;
    msg.reply_token = 7008;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_NOFILE);
    write_u64_sig(&msg.payload[16], 8);
    write_u64_sig(&msg.payload[24], 12);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == 8
        && read_u64_sig(&resp.message.payload[24]) == 12
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep4;
    msg.type = MICROS_PM_MESSAGE_RLIMIT;
    msg.reply_token = 7009;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_GET);
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_NOFILE);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && read_u64_sig(&resp.message.payload[16]) == 8
        && read_u64_sig(&resp.message.payload[24]) == 12
    );
    write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    write_u64_sig(&msg.payload[16], 24);
    write_u64_sig(&msg.payload[24], 32); /* up to hard ceiling 32 -> OK for root */
    msg.reply_token = 7009;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.ext[p4.slot].rlim_nofile_cur == 24
        && fixture.table.ext[p4.slot].rlim_nofile_max == 32
    );
    write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    write_u64_sig(&msg.payload[16], 8);
    write_u64_sig(&msg.payload[24], 64); /* above hard ceiling 32 -> ACCESS */
    msg.reply_token = 7010;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* M5: Blocking wait4() with rejected rusage grant replies GRANT and preserves zombie! */
    msg = exit_wait_test_message(ep2, MICROS_PM_MESSAGE_WAIT, 7011, 4);
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_RUSAGE);
    write_u32_sig(&msg.payload[24], 88);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
    );
    /* Also verify L4: unaligned crashing sp produces 8-byte aligned PT_LOAD p_vaddr! */
    fixture.table.ext[p4.slot].rlim_core_cur = 4096;
    ctx.mock_regs[som26_ep_slot(ep4) % MICROS_PM_PROCESS_CAPACITY].sepc = MICROS_APPLICATION_ENTRY + 0x40;
    ctx.mock_regs[som26_ep_slot(ep4) % MICROS_PM_PROCESS_CAPACITY].sp = MICROS_APPLICATION_STACK_TOP - 253;
    ctx.fail_rusage_grant = true;
    ctx.base.reply_count = 0;
    {
        bool died = false;
        COORDINATOR_EXPECT(
            pm_coordinator_post_signal(
                &fixture.coordinator, &backend, &ctx, p4, MICROS_SIGABRT, false, &died
            ) == MICROS_PM_COORDINATOR_OK
            && died
            && ctx.core_write_count == 1
            && (read_u64_sig(&ctx.last_core[64 + 56 + 16]) % 8U) == 0 /* aligned p_vaddr! */
            && ctx.base.reply_count >= 1
            && (int32_t)read_u32_sig(&ctx.base.last_reply.payload[8]) == MICROS_PM_RESULT_GRANT
            && fixture.table.records[p4.slot].state == MICROS_PM_PROCESS_ZOMBIE /* zombie preserved! */
            && !fixture.table.records[p4.slot].reap_pending
            && !fixture.table.records[p2.slot].wait.active
        );
    }
    /* Retry wait4 with valid grant now reaps preserved zombie p4 cleanly */
    ctx.fail_rusage_grant = false;
    msg = exit_wait_test_message(ep2, MICROS_PM_MESSAGE_WAIT, 7012, 4);
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_RUSAGE);
    write_u32_sig(&msg.payload[24], 89);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p4.slot].state == MICROS_PM_PROCESS_FREE
    );

    /* L3: Iterative tracer-exit chain (p2 traces p3 (fault-stopped), p3 traces p5 (fault-stopped)):
     * when p2 exits, iterative loop cleans up both p3 and p5 cleanly! */
    {
        struct micros_pm_process_handle p5;
        micros_endpoint_t ep5 = ep2 + 3U;

        COORDINATOR_EXPECT(
            micros_pm_fork_complete(
                &fixture.table, p3, &fixture.table.records[1].command, 5, ep5, 212, 3, &p5
            ) == MICROS_PM_MODEL_OK
        );
        fixture.table.ext[p3.slot].tracer = p2;
        fixture.table.ext[p3.slot].trace_flags =
            MICROS_PM_TRACE_FLAG_STOPPED | MICROS_PM_TRACE_FLAG_FAULT_CLAIMED;
        fixture.table.ext[p3.slot].trace_stop_signal = MICROS_SIGTRAP;
        fixture.table.ext[p5.slot].tracer = p3;
        fixture.table.ext[p5.slot].trace_flags =
            MICROS_PM_TRACE_FLAG_STOPPED | MICROS_PM_TRACE_FLAG_FAULT_CLAIMED;
        fixture.table.ext[p5.slot].trace_stop_signal = MICROS_SIGTRAP;
        msg = exit_wait_test_message(ep2, MICROS_PM_MESSAGE_EXIT, 7013, 0);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_exit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && fixture.table.records[p5.slot].state == MICROS_PM_PROCESS_ZOMBIE
            && !fixture.coordinator.ptrace_exit_active
            && fixture.coordinator.ptrace_exit_pending_mask == 0
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

static bool coordinator_production_shutdown_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    static struct som26_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = som26_signal_stage,
        .signal_return = sig_mock_return,
        .signal_stop = som26_signal_stop,
        .kill_begin = sig_mock_kill_begin,
        .clock_read = sig_mock_clock_read,
        .timer_arm = sig_mock_timer_arm,
        .rusage_read = som26_rusage_read,
        .trace_regs = som26_trace_regs,
        .trace_mem = som26_trace_mem,
        .trace_resume = som26_trace_resume,
        .trace_syscall = som26_trace_syscall,
        .system_shutdown = som26_system_shutdown,
        .grant_create = som26_grant_create,
        .grant_revoke = som26_grant_revoke,
        .grant_copy_from = som26_grant_copy_from,
        .grant_copy_to = som26_grant_copy_to,
        .call = som26_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    struct micros_pm_process_handle p2;
    struct micros_pm_process_handle p3;
    struct micros_pm_process_handle p4;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;
    micros_endpoint_t ep4;

    /* Scenario 1: non-root EPERM, orderly SIGTERM grace + SIG_IGN SIGKILL timeout escalation + BUSY */
    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.base.coordinator = &fixture.coordinator;
    ctx.base.mock_mono_ns = UINT64_C(3000000000);
    ep2 = fixture.table.records[1].endpoint;
    p2 = (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation};
    ep3 = ep2 + 1U;
    ep4 = ep2 + 2U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 3, ep3, 220, 1, &p3)
            == MICROS_PM_MODEL_OK
        && micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 4, ep4, 221, 2, &p4)
            == MICROS_PM_MODEL_OK
    );

    /* Non-root p3 cannot shut down -> ACCESS (EPERM), zero side effects */
    fixture.table.records[p3.slot].euid = 1000;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 8001;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SHUTDOWN_POWEROFF);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_shutdown_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
        && fixture.coordinator.shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_IDLE
        && ctx.system_shutdown_count == 0
    );

    /* p3 catches SIGTERM (exits gracefully during grace); p4 ignores SIGTERM (must be SIGKILLed at timeout) */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 8002;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGTERM);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    fixture.table.records[p4.slot].signals.ignored |= MICROS_SIGNAL_BIT(MICROS_SIGTERM);

    /* Root p2 shutdown rejected with BUSY if a spawn transaction is already pending */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 80029;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SHUTDOWN_POWEROFF);
    write_u32_sig(&msg.payload[12], 100);
    fixture.coordinator.spawn_pending = true;
    fixture.coordinator.pending_parent_reply = 1;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_shutdown_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_BUSY
        && fixture.coordinator.shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_IDLE
    );
    fixture.coordinator.spawn_pending = false;
    fixture.coordinator.pending_parent_reply = 0;

    /* Root p2 initiates orderly POWEROFF with 100ms grace */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 8003;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SHUTDOWN_POWEROFF);
    write_u32_sig(&msg.payload[12], 100);
    ctx.base.stage_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_shutdown_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SHUTDOWN_PENDING
        && fixture.coordinator.shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE
        && ctx.base.stage_count == 1
        && ctx.base.last_stage.signo == MICROS_SIGTERM
        && ctx.base.last_armed_ns == UINT64_C(3100000000)
        && ctx.system_shutdown_count == 0
    );

    /* Concurrent duplicate shutdown during grace rejected with BUSY */
    msg.source = ep4;
    msg.reply_token = 8004;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_shutdown_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_BUSY
    );

    /* p3 exits cleanly during grace -> p4 still alive so reset waits for deadline */
    msg = exit_wait_test_message(ep3, MICROS_PM_MESSAGE_EXIT, 8005, 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.coordinator.shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE
        && ctx.system_shutdown_count == 0
    );

    /* Hardware timer hits grace deadline -> PM SIGKILLs stubborn p4, quiesces VFS, resets POWEROFF! */
    ctx.base.mock_mono_ns = UINT64_C(3100000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p4.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[p4.slot].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[p4.slot].exit_code == MICROS_SIGKILL
        && ctx.vfs_quiesce_count == 1
        && ctx.system_shutdown_count == 1
        && ctx.last_shutdown_mode == MICROS_PM_SHUTDOWN_POWEROFF
        && fixture.coordinator.shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_COMPLETED
    );

    /* Scenario 2: early exit before deadline triggers immediate reset without waiting for timer */
    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.base.coordinator = &fixture.coordinator;
    ctx.base.mock_mono_ns = UINT64_C(4000000000);
    ep2 = fixture.table.records[1].endpoint;
    p2 = (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation};
    ep3 = ep2 + 1U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 3, ep3, 222, 1, &p3)
            == MICROS_PM_MODEL_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 8010;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGTERM);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 8011;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SHUTDOWN_HALT);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_shutdown_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.coordinator.shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE
    );
    msg = exit_wait_test_message(ep3, MICROS_PM_MESSAGE_EXIT, 8012, 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_exit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.vfs_quiesce_count == 1
        && ctx.system_shutdown_count == 1
        && ctx.last_shutdown_mode == MICROS_PM_SHUTDOWN_HALT
    );

    /* Scenario 3: IMMEDIATE REBOOT + VFS quiesce failure still completes hardware reset cleanly */
    memset(&ctx, 0, sizeof(ctx));
    ctx.vfs_quiesce_fail = true;
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.base.coordinator = &fixture.coordinator;
    ep2 = fixture.table.records[1].endpoint;
    p2 = (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation};
    ep3 = ep2 + 1U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 3, ep3, 223, 1, &p3)
            == MICROS_PM_MODEL_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 8020;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SHUTDOWN_REBOOT);
    write_u32_sig(&msg.payload[8], MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_shutdown_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && ctx.vfs_quiesce_count == 1
        && ctx.system_shutdown_count == 1
        && ctx.last_shutdown_mode == MICROS_PM_SHUTDOWN_REBOOT
    );
    return true;
}

static bool coordinator_rt_signals_and_sigtimedwait_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .clock_read = sig_mock_clock_read,
        .timer_arm = sig_mock_timer_arm,
        .call = sig_mock_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    micros_endpoint_t ep;
    uint64_t pid;

    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.coordinator = &fixture.coordinator;
    ctx.mock_mono_ns = UINT64_C(5000000000);
    ep = fixture.table.records[1].endpoint;
    pid = fixture.table.records[1].pid;

    /* Block SIGRTMIN and SIGRTMIN+2 */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGPROCMASK;
    msg.reply_token = 9101;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIG_BLOCK);
    write_u64_sig(
        &msg.payload[8],
        MICROS_SIGNAL_BIT(MICROS_SIGRTMIN) | MICROS_SIGNAL_BIT(MICROS_SIGRTMIN + 2U)
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* Queue SIGRTMIN+2 (200), SIGRTMIN (100), SIGRTMIN (101) */
    const uint32_t q_sigs[3] = {MICROS_SIGRTMIN + 2U, MICROS_SIGRTMIN, MICROS_SIGRTMIN};
    const uint64_t q_vals[3] = {200ULL, 100ULL, 101ULL};

    for (size_t i = 0; i < 3; ++i) {
        memset(&msg, 0, sizeof(msg));
        msg.source = ep;
        msg.type = MICROS_PM_MESSAGE_SIGQUEUE;
        msg.reply_token = 9110 + i;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], q_sigs[i]);
        write_u32_sig(&msg.payload[8], (uint32_t)MICROS_SI_QUEUE);
        write_u64_sig(&msg.payload[16], pid);
        write_u64_sig(&msg.payload[24], q_vals[i]);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }

    /* Consume via SIGTIMEDWAIT: expect priority SIGRTMIN (100), FIFO SIGRTMIN (101), then SIGRTMIN+2 (200) */
    const uint32_t exp_sigs[3] = {MICROS_SIGRTMIN, MICROS_SIGRTMIN, MICROS_SIGRTMIN + 2U};
    const uint64_t exp_vals[3] = {100ULL, 101ULL, 200ULL};

    for (size_t i = 0; i < 3; ++i) {
        memset(&msg, 0, sizeof(msg));
        msg.source = ep;
        msg.type = MICROS_PM_MESSAGE_SIGTIMEDWAIT;
        msg.reply_token = 9120 + i;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_SIGWAIT_HAS_TIMEOUT);
        write_u64_sig(
            &msg.payload[8],
            MICROS_SIGNAL_BIT(MICROS_SIGRTMIN) | MICROS_SIGNAL_BIT(MICROS_SIGRTMIN + 2U)
        );
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
            && read_u32_sig(&resp.message.payload[12]) == exp_sigs[i]
            && (int32_t)read_u32_sig(&resp.message.payload[16]) == MICROS_SI_QUEUE
            && read_u32_sig(&resp.message.payload[20]) == (uint32_t)pid
            && read_u64_sig(&resp.message.payload[32]) == exp_vals[i]
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }

    /* Next non-blocking SIGTIMEDWAIT poll returns AGAIN */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGTIMEDWAIT;
    msg.reply_token = 9130;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SIGWAIT_HAS_TIMEOUT);
    write_u64_sig(&msg.payload[8], MICROS_SIGNAL_BIT(MICROS_SIGRTMIN));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_AGAIN
    );

    /* Blocking SIGTIMEDWAIT with 10ms timeout expires -> AGAIN */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGTIMEDWAIT;
    msg.reply_token = 9131;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SIGWAIT_HAS_TIMEOUT);
    write_u64_sig(&msg.payload[8], MICROS_SIGNAL_BIT(MICROS_SIGRTMIN));
    write_u64_sig(&msg.payload[24], UINT64_C(10000000));
    ctx.reply_count = 0;
    ctx.arm_count = 0;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
        && ctx.arm_count == 1
        && ctx.last_armed_ns == ctx.mock_mono_ns + UINT64_C(10000000)
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) != 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    ctx.mock_mono_ns += UINT64_C(15000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx)
            == MICROS_PM_COORDINATOR_OK
        && ctx.reply_count == 1
        && ctx.last_reply_token == 9131
        && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_AGAIN
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* Per-process queue capacity: 32 succeed, 33rd returns AGAIN */
    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_PER_PROCESS_MAX; ++i) {
        memset(&msg, 0, sizeof(msg));
        msg.source = ep;
        msg.type = MICROS_PM_MESSAGE_SIGQUEUE;
        msg.reply_token = 9200 + i;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_SIGRTMIN);
        write_u32_sig(&msg.payload[8], (uint32_t)MICROS_SI_QUEUE);
        write_u64_sig(&msg.payload[16], pid);
        write_u64_sig(&msg.payload[24], (uint64_t)i);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        );
    }
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGQUEUE;
    msg.reply_token = 9299;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGRTMIN);
    write_u32_sig(&msg.payload[8], (uint32_t)MICROS_SI_QUEUE);
    write_u64_sig(&msg.payload[16], pid);
    write_u64_sig(&msg.payload[24], 999ULL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_AGAIN
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* Unmasking SIGRTMIN delivers staged SA_SIGINFO with exact si_code/si_value */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 9300;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGRTMIN);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    ctx.stage_count = 0;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGPROCMASK;
    msg.reply_token = 9301;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIG_UNBLOCK);
    write_u64_sig(&msg.payload[8], MICROS_SIGNAL_BIT(MICROS_SIGRTMIN));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.stage_count == 1
        && ctx.last_stage.signo == MICROS_SIGRTMIN
        && ctx.last_stage.si_code == MICROS_SI_QUEUE
        && ctx.last_stage.si_value == 0ULL
        && (fixture.table.records[1].signals.pending & MICROS_SIGNAL_BIT(MICROS_SIGRTMIN)) != 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* Adversarial review regressions (Findings #1, #2, #3, #4, #10): */
    /* R1: SIGCONT discards queued SIGTSTP entries & preserves pm_signal_pool_is_valid;
     *     SIGSTOP discards queued SIGCONT entries & preserves pm_signal_pool_is_valid. */
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    memset(&ctx, 0, sizeof(ctx));
    ctx.coordinator = &fixture.coordinator;
    ctx.mock_mono_ns = UINT64_C(5000000000);
    ep = fixture.table.records[1].endpoint;
    pid = fixture.table.records[1].pid;
    fixture.table.records[1].ruid = 1001U;
    fixture.table.records[1].euid = 0U;
    fixture.table.records[1].suid = 0U;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGPROCMASK;
    msg.reply_token = 9401;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIG_BLOCK);
    write_u64_sig(
        &msg.payload[8],
        MICROS_SIGNAL_BIT(MICROS_SIGTSTP) | MICROS_SIGNAL_BIT(MICROS_SIGCONT)
            | MICROS_SIGNAL_BIT(MICROS_SIGRTMIN)
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGQUEUE;
    msg.reply_token = 9402;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGTSTP);
    write_u32_sig(&msg.payload[8], (uint32_t)MICROS_SI_QUEUE);
    write_u64_sig(&msg.payload[16], pid);
    write_u64_sig(&msg.payload[24], 555ULL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    /* Send SIGCONT -> must clear SIGTSTP pending AND discard queued SIGTSTP entry */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 9403;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGCONT);
    write_u64_sig(&msg.payload[8], pid);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (fixture.table.records[1].signals.pending & MICROS_SIGNAL_BIT(MICROS_SIGTSTP)) == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* R10: kill() reports sender pid and ruid (1001, NOT euid 0) via SIGTIMEDWAIT */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_KILL;
    msg.reply_token = 9404;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGRTMIN);
    write_u64_sig(&msg.payload[8], pid);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGTIMEDWAIT;
    msg.reply_token = 9405;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SIGWAIT_HAS_TIMEOUT);
    write_u64_sig(&msg.payload[8], MICROS_SIGNAL_BIT(MICROS_SIGRTMIN));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u32_sig(&resp.message.payload[12]) == MICROS_SIGRTMIN
        && (int32_t)read_u32_sig(&resp.message.payload[16]) == MICROS_SI_USER
        && read_u32_sig(&resp.message.payload[20]) == (uint32_t)pid
        && read_u32_sig(&resp.message.payload[24]) == 1001U
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* R2: Stopped process blocked in SIGTIMEDWAIT waiting on SIGCONT receives SIGCONT
     * -> must clear STOPPED, call signal_stop(false), AND wake SIGWAIT with SIGCONT! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGTIMEDWAIT;
    msg.reply_token = 9410;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u64_sig(&msg.payload[8], MICROS_SIGNAL_BIT(MICROS_SIGCONT));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) != 0
    );
    {
        struct micros_pm_process_handle h1 =
            {.slot = 1, .generation = fixture.table.records[1].generation};
        bool died = false;

        ctx.stop_count = 0;
        COORDINATOR_EXPECT(
            pm_coordinator_post_signal(
                &fixture.coordinator, &backend, &ctx, h1, MICROS_SIGSTOP, false, &died
            ) == MICROS_PM_COORDINATOR_OK
            && !died
            && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
            && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) != 0
        );
        ctx.stop_count = 0;
        ctx.reply_count = 0;
        COORDINATOR_EXPECT(
            pm_coordinator_post_signal(
                &fixture.coordinator, &backend, &ctx, h1, MICROS_SIGCONT, false, &died
            ) == MICROS_PM_COORDINATOR_OK
            && !died
            && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
            && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) == 0
            && ctx.stop_count == 1
            && !ctx.last_stop_value
            && ctx.reply_count == 1
            && ctx.last_reply_token == 9410
            && read_u32_sig(&ctx.last_reply.payload[12]) == MICROS_SIGCONT
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }

    /* R3: Deferred unblocked caught SIGUSR1 in pending when entering blocking SIGTIMEDWAIT
     * -> must flush SIGUSR1 and immediately interrupt SIGWAIT with INTERRUPTED! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 9420;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGUSR1);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    fixture.table.records[1].signals.pending |= MICROS_SIGNAL_BIT(MICROS_SIGUSR1);
    ctx.stage_count = 0;
    ctx.reply_count = 0;
    ctx.arm_count = 0;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGTIMEDWAIT;
    msg.reply_token = 9421;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_SIGWAIT_HAS_TIMEOUT);
    write_u64_sig(&msg.payload[8], MICROS_SIGNAL_BIT(MICROS_SIGRTMIN));
    write_u64_sig(&msg.payload[24], UINT64_C(10000000));
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
        && ctx.stage_count == 1
        && ctx.last_stage.signo == MICROS_SIGUSR1
        && ctx.reply_count == 1
        && ctx.last_reply_token == 9421
        && (int32_t)read_u32_sig(&ctx.last_reply.payload[8]) == MICROS_PM_RESULT_INTERRUPTED
        && ctx.arm_count == 0
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* R4: Full sigqueue rejects self-stop sigqueue(SIGSTOP) with AGAIN without stopping,
     *     and rejects caught SIGCONT sigqueue on stopped process with AGAIN without unstopping. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 9430;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGCONT);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
    );
    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_PER_PROCESS_MAX; ++i) {
        memset(&msg, 0, sizeof(msg));
        msg.source = ep;
        msg.type = MICROS_PM_MESSAGE_SIGQUEUE;
        msg.reply_token = 9440 + i;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_SIGRTMIN);
        write_u32_sig(&msg.payload[8], (uint32_t)MICROS_SI_QUEUE);
        write_u64_sig(&msg.payload[16], pid);
        write_u64_sig(&msg.payload[24], (uint64_t)i);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        );
    }
    ctx.stop_count = 0;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep;
    msg.type = MICROS_PM_MESSAGE_SIGQUEUE;
    msg.reply_token = 9490;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGSTOP);
    write_u32_sig(&msg.payload[8], (uint32_t)MICROS_SI_QUEUE);
    write_u64_sig(&msg.payload[16], pid);
    write_u64_sig(&msg.payload[24], 1ULL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_AGAIN
        && ctx.stop_count == 0
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    {
        struct micros_pm_process_handle h1 =
            {.slot = 1, .generation = fixture.table.records[1].generation};
        bool died = false;
        bool qfull = false;

        COORDINATOR_EXPECT(
            pm_coordinator_post_signal(
                &fixture.coordinator, &backend, &ctx, h1, MICROS_SIGSTOP, false, &died
            ) == MICROS_PM_COORDINATOR_OK
            && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
        );
        ctx.stop_count = 0;
        COORDINATOR_EXPECT(
            pm_coordinator_post_signal_info(
                &fixture.coordinator, &backend, &ctx, h1, MICROS_SIGCONT,
                MICROS_SI_QUEUE, pid, 1001U, 77ULL, true, false, &qfull, &died, NULL
            ) == MICROS_PM_COORDINATOR_OK
            && qfull
            && ctx.stop_count == 0
            && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

struct prio_mock_ctx {
    uint32_t set_count;
    micros_endpoint_t last_endpoint;
    uint8_t last_priority;
    micros_runtime_result_t force_result;
};

static micros_runtime_result_t prio_mock_set_priority(
    void *context, micros_endpoint_t endpoint, uint8_t priority
)
{
    struct prio_mock_ctx *ctx = context;

    ++ctx->set_count;
    ctx->last_endpoint = endpoint;
    ctx->last_priority = priority;
    return ctx->force_result != 0 ? ctx->force_result : MICROS_SYSCALL_ABI_OK;
}

static bool coordinator_priority_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    struct prio_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .set_priority = prio_mock_set_priority,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    micros_endpoint_t ep1;
    uint64_t pid1;
    micros_endpoint_t ep2;
    uint64_t pid2;
    uint8_t prev_kprio = 0;

    /* Monotonic nice-to-kernel-priority mapping across full [-20, 19] band strictly below server prio 8. */
    COORDINATOR_EXPECT(
        micros_pm_nice_to_kernel_priority(0) == MICROS_APPLICATION_SCHEDULER_PRIORITY
        && micros_pm_nice_to_kernel_priority(-20) == MICROS_APPLICATION_PRIORITY_MIN
        && micros_pm_nice_to_kernel_priority(19) == MICROS_APPLICATION_PRIORITY_MAX
    );
    for (int n = -20; n <= 19; ++n) {
        uint8_t kp = micros_pm_nice_to_kernel_priority((int8_t)n);
        COORDINATOR_EXPECT(
            kp >= MICROS_APPLICATION_PRIORITY_MIN
            && kp <= MICROS_APPLICATION_PRIORITY_MAX
            && kp >= prev_kprio
        );
        prev_kprio = kp;
    }

    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ep1 = fixture.table.records[0].endpoint;
    pid1 = fixture.table.records[0].pid;
    ep2 = fixture.table.records[1].endpoint;
    pid2 = fixture.table.records[1].pid;

    /* Default nice value is 0. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9501;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_GET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && (int64_t)read_u64_sig(&resp.message.payload[16]) == 0
    );

    /* Root sets child nice to 10 -> clamped and kernel set_priority invoked with mapped prio. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9502;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    write_u32_sig(&msg.payload[12], 10U);
    write_u64_sig(&msg.payload[16], pid2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].nice_value == 10
        && ctx.set_count == 1
        && ctx.last_endpoint == ep2
        && ctx.last_priority == micros_pm_nice_to_kernel_priority(10)
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* Non-root process (uid=1000) can raise its own nice value, cannot lower it (EACCES), cannot touch root (EPERM). */
    fixture.table.records[1].ruid = 1000;
    fixture.table.records[1].euid = 1000;
    fixture.table.records[1].suid = 1000;

    /* Try lowering own nice from 10 to 5 as non-root -> DENIED (EACCES). */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9503;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    write_u32_sig(&msg.payload[12], 5U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_DENIED
        && fixture.table.records[1].nice_value == 10
    );

    /* Try changing root process as non-root -> ACCESS (EPERM). */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9504;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    write_u32_sig(&msg.payload[12], 15U);
    write_u64_sig(&msg.payload[16], pid1);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
        && fixture.table.records[0].nice_value == 0
    );

    /* Non-root raises own nice from 10 to 25 (clamped to 19) -> OK. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9505;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    write_u32_sig(&msg.payload[12], 25U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].nice_value == 19
        && ctx.set_count == 2
        && ctx.last_priority == 15
    );

    /* PRIO_PGRP GET returns lowest nice value in the group (0 from pid1 vs 19 from pid2). */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9506;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_GET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PGRP);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && (int64_t)read_u64_sig(&resp.message.payload[16]) == 0
    );

    /* PRIO_USER GET for uid=1000 returns 19; unknown pid returns NOT_FOUND (ESRCH). */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9507;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_GET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_USER);
    write_u64_sig(&msg.payload[16], 1000ULL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && (int64_t)read_u64_sig(&resp.message.payload[16]) == 19
    );

    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9508;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_GET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    write_u64_sig(&msg.payload[16], 99999ULL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_NOT_FOUND
    );

    /* Root lowers child nice to -30 (clamped to -20) -> OK and kernel prio MICROS_APPLICATION_PRIORITY_MIN. */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9509;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    write_u32_sig(&msg.payload[12], (uint32_t)(int32_t)(-30));
    write_u64_sig(&msg.payload[16], pid2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.records[1].nice_value == -20
        && ctx.set_count == 3
        && ctx.last_priority == MICROS_APPLICATION_PRIORITY_MIN
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* PRIO_USER matches real UID (ruid=1000) even for a set-UID root process (euid=0). */
    fixture.table.records[1].ruid = 1000;
    fixture.table.records[1].euid = 0;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9510;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_GET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_USER);
    write_u64_sig(&msg.payload[16], 1000ULL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && (int64_t)read_u64_sig(&resp.message.payload[16]) == -20
    );

    /* Racing fault-killed target returning MICROS_SYSCALL_ABI_STATE from kernel must not crash PM. */
    ctx.force_result = MICROS_SYSCALL_ABI_STATE;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_PRIORITY;
    msg.reply_token = 9511;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_PRIO_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_PRIO_PROCESS);
    write_u32_sig(&msg.payload[12], 5U);
    write_u64_sig(&msg.payload[16], pid2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_priority_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    ctx.force_result = 0;
    return true;
}

static bool coordinator_waitid_and_fexec_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    struct signal_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .clock_read = sig_mock_clock_read,
        .timer_arm = sig_mock_timer_arm,
        .call = sig_mock_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    struct micros_pm_request decoded;
    micros_endpoint_t ep1;
    micros_endpoint_t ep2;
    uint64_t pid2;
    struct micros_pm_process_handle h2;
    bool died = false;

    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.coordinator = &fixture.coordinator;
    ctx.mock_mono_ns = UINT64_C(6000000000);
    ep1 = fixture.table.records[0].endpoint;
    ep2 = fixture.table.records[1].endpoint;
    pid2 = fixture.table.records[1].pid;
    h2 = (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation};
    fixture.table.records[1].ruid = 1007U;

    /* 1. Stop child p2, verify WNOWAIT preserves STOP_UNREPORTED and returns child_uid=1007. */
    COORDINATOR_EXPECT(
        pm_coordinator_post_signal(&fixture.coordinator, &backend, &ctx, h2, MICROS_SIGSTOP, false, &died)
            == MICROS_PM_COORDINATOR_OK
        && !died
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_WAIT;
    msg.reply_token = 9601;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(
        &msg.payload[4],
        MICROS_PM_WAIT_UNTRACED | MICROS_PM_WAIT_NOEXITED | MICROS_PM_WAIT_NOWAIT | MICROS_PM_WAIT_WAITID
    );
    write_u64_sig(&msg.payload[8], pid2);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == pid2
        && read_u32_sig(&resp.message.payload[24]) == MICROS_PM_EXIT_STOPPED
        && read_u32_sig(&resp.message.payload[28]) == MICROS_SIGSTOP
        && read_u32_sig(&resp.message.payload[32]) == 1007U
        && read_u32_sig(&resp.message.payload[36]) == 0U
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED) != 0
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* Consume stop without WNOWAIT, then WNOHANG sees pid==0 */
    msg.reply_token = 9602;
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_UNTRACED | MICROS_PM_WAIT_NOEXITED | MICROS_PM_WAIT_WAITID);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && read_u64_sig(&resp.message.payload[16]) == pid2
        && read_u32_sig(&resp.message.payload[32]) == 1007U
        && (fixture.table.records[1].signals.flags & MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED) == 0
    );
    msg.reply_token = 9603;
    write_u32_sig(
        &msg.payload[4],
        MICROS_PM_WAIT_UNTRACED | MICROS_PM_WAIT_NOEXITED | MICROS_PM_WAIT_NOHANG | MICROS_PM_WAIT_WAITID
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && read_u64_sig(&resp.message.payload[16]) == 0U
        && read_u32_sig(&resp.message.payload[32]) == 0U
    );

    /* 2. Parent blocks in WEXITED | WNOWAIT | WAITID; child exits -> wakes parent WITHOUT reaping! */
    msg.reply_token = 9604;
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_NOWAIT | MICROS_PM_WAIT_WAITID);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    {
        struct micros_ipc_message ex;

        memset(&ex, 0, sizeof(ex));
        ex.source = ep2;
        ex.type = MICROS_PM_MESSAGE_EXIT;
        ex.reply_token = 9605;
        write_u32_sig(&ex.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&ex.payload[8], 42U);
        ctx.reply_count = 0;
        COORDINATOR_EXPECT(
            micros_pm_coordinator_exit_request(&fixture.coordinator, &backend, &ctx, &ex, &resp)
                == MICROS_PM_COORDINATOR_OK
            && ctx.reply_count == 1
            && ctx.last_reply_token == 9604
            && read_u64_sig(&ctx.last_reply.payload[16]) == pid2
            && read_u32_sig(&ctx.last_reply.payload[24]) == MICROS_PM_EXIT_NORMAL
            && read_u32_sig(&ctx.last_reply.payload[28]) == 42U
            && read_u32_sig(&ctx.last_reply.payload[32]) == 1007U
            && fixture.table.records[1].state == MICROS_PM_PROCESS_ZOMBIE
            && !fixture.table.records[1].reap_pending
            && !fixture.table.records[0].wait.active
            && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
        );
    }

    /* 3. NOEXITED | WNOHANG skips the zombie; immediate WEXITED | WNOWAIT sees zombie without reaping! */
    msg.reply_token = 9606;
    write_u32_sig(
        &msg.payload[4],
        MICROS_PM_WAIT_UNTRACED | MICROS_PM_WAIT_NOEXITED | MICROS_PM_WAIT_NOHANG | MICROS_PM_WAIT_WAITID
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && read_u64_sig(&resp.message.payload[16]) == 0U
        && fixture.table.records[1].state == MICROS_PM_PROCESS_ZOMBIE
    );
    msg.reply_token = 9607;
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_NOWAIT | MICROS_PM_WAIT_WAITID);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
        && read_u64_sig(&resp.message.payload[16]) == pid2
        && read_u32_sig(&resp.message.payload[28]) == 42U
        && read_u32_sig(&resp.message.payload[32]) == 1007U
        && fixture.table.records[1].state == MICROS_PM_PROCESS_ZOMBIE
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* 4. Final waitid without WNOWAIT reaps zombie and returns uid=1007; subsequent wait -> NO_CHILD */
    ctx.reply_count = 0;
    msg.reply_token = 9608;
    write_u32_sig(&msg.payload[4], MICROS_PM_WAIT_WAITID);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && ctx.reply_count == 1
        && ctx.last_reply_token == 9608
        && read_u64_sig(&ctx.last_reply.payload[16]) == pid2
        && read_u32_sig(&ctx.last_reply.payload[32]) == 1007U
        && fixture.table.records[1].state == MICROS_PM_PROCESS_FREE
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );
    msg.reply_token = 9609;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_wait_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_NO_CHILD
    );

    /* 5. Protocol check for MICROS_PM_EXEC_FLAG_FD (fexecve) */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = MICROS_PM_MESSAGE_EXEC;
    msg.reply_token = 9610;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_EXEC_FLAG_FD);
    write_u32_sig(&msg.payload[8], 1U);
    write_u32_sig(&msg.payload[12], MICROS_SPAWN_REQUEST_SIZE_MIN);
    write_u32_sig(&msg.payload[16], 7U);
    COORDINATOR_EXPECT(
        micros_pm_decode_request(&msg, &decoded) == MICROS_PM_PROTOCOL_OK
        && decoded.flags == MICROS_PM_EXEC_FLAG_FD
        && decoded.time_arg0 == 7U
    );
    msg.payload[20] = 1U;
    COORDINATOR_EXPECT(micros_pm_decode_request(&msg, &decoded) == MICROS_PM_PROTOCOL_MALFORMED);
    {
        uint64_t vargs[5] = {
            1U, 1U, ep1,
            ((uint64_t)MICROS_SPAWN_REQUEST_SIZE_MIN << 32) | 1U,
            MICROS_VFS_PREPARE_IMAGE_BY_FD | 7U,
        };
        struct micros_ipc_message vmsg;

        COORDINATOR_EXPECT(
            micros_pm_coordinator_build_vfs_control(MICROS_VFS_CONTROL_PREPARE_IMAGE, vargs, &vmsg)
                == MICROS_PM_COORDINATOR_PROTOCOL_OK
        );
    }
    return true;
}

static bool coordinator_rlimit_enforcement_and_sync_lifecycle(void)
{
    struct coordinator_spawn_fixture fixture;
    static struct som26_mock_ctx ctx;
    const struct micros_pm_coordinator_backend backend = {
        .exit_begin = sig_mock_kill_begin,
        .exit_detach = sig_mock_exit_detach,
        .release_exited_process = sig_mock_release,
        .signal_stage = sig_mock_stage,
        .signal_return = sig_mock_return,
        .signal_stop = sig_mock_stop,
        .kill_begin = sig_mock_kill_begin,
        .clock_read = sig_mock_clock_read,
        .timer_arm = sig_mock_timer_arm,
        .rusage_read = som26_rusage_read,
        .trace_regs = som26_trace_regs,
        .trace_mem = som26_trace_mem,
        .trace_resume = som26_trace_resume,
        .trace_syscall = som26_trace_syscall,
        .grant_create = som26_grant_create,
        .grant_revoke = som26_grant_revoke,
        .grant_copy_from = som26_grant_copy_from,
        .grant_copy_to = som26_grant_copy_to,
        .call = som26_call,
        .reply = sig_mock_reply,
    };
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    struct micros_pm_process_handle p2;
    struct micros_pm_process_handle p3;
    micros_endpoint_t ep2;
    micros_endpoint_t ep3;

    memset(&ctx, 0, sizeof(ctx));
    COORDINATOR_EXPECT(exit_wait_test_running_child(&fixture));
    ctx.base.coordinator = &fixture.coordinator;
    ctx.base.mock_mono_ns = UINT64_C(2000000000);
    ep2 = fixture.table.records[1].endpoint;
    p2 = (struct micros_pm_process_handle){.slot = 1, .generation = fixture.table.records[1].generation};
    ep3 = ep2 + 1U;
    COORDINATOR_EXPECT(
        micros_pm_fork_complete(&fixture.table, p2, &fixture.table.records[1].command, 3, ep3, 200, 1, &p3)
            == MICROS_PM_MODEL_OK
    );

    /* 1. Default FSIZE, DATA, CPU are RLIM_INFINITY. */
    static const uint32_t inf_res[3] = {
        MICROS_PM_RLIMIT_FSIZE, MICROS_PM_RLIMIT_DATA, MICROS_PM_RLIMIT_CPU,
    };
    for (size_t k = 0; k < 3; ++k) {
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = MICROS_PM_MESSAGE_RLIMIT;
        msg.reply_token = 8100 + k;
        write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_GET);
        write_u32_sig(&msg.payload[8], inf_res[k]);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
            && read_u64_sig(&resp.message.payload[16]) == MICROS_PM_RLIM_INFINITY
            && read_u64_sig(&resp.message.payload[24]) == MICROS_PM_RLIM_INFINITY
        );
    }

    /* 2. SET FSIZE syncs to VFS only; SET DATA and AS sync to BOTH VM and VFS! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_RLIMIT;
    msg.reply_token = 8110;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_FSIZE);
    write_u64_sig(&msg.payload[16], 1024);
    write_u64_sig(&msg.payload[24], 4096);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.vfs_rlimit_sync_count == 1
        && ctx.last_vfs_rlimit_res == MICROS_PM_RLIMIT_FSIZE
        && ctx.last_vfs_rlimit_cur == 1024
        && ctx.last_vfs_rlimit_max == 4096
        && ctx.vm_rlimit_sync_count == 0
    );

    msg.reply_token = 8111;
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_DATA);
    write_u64_sig(&msg.payload[16], 65536);
    write_u64_sig(&msg.payload[24], 131072);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.vfs_rlimit_sync_count == 2
        && ctx.vm_rlimit_sync_count == 1
        && ctx.last_vm_rlimit_data == 65536
    );

    msg.reply_token = 8112;
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_AS);
    write_u64_sig(&msg.payload[16], 262144);
    write_u64_sig(&msg.payload[24], 524288);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && ctx.vfs_rlimit_sync_count == 3
        && ctx.vm_rlimit_sync_count == 2
        && ctx.last_vm_rlimit_as == 262144
        && ctx.last_vm_rlimit_data == 65536
    );

    /* Non-root cannot raise FSIZE hard limit; root can. */
    fixture.table.records[p3.slot].euid = 1000;
    msg.reply_token = 8113;
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_FSIZE);
    write_u64_sig(&msg.payload[16], 1024);
    write_u64_sig(&msg.payload[24], 8192);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
        && ctx.vfs_rlimit_sync_count == 3
    );

    /* 3. RLIMIT_CPU enforcement: soft=1s, hard=3s with caught SIGXCPU -> 1s SIGXCPU, 1.5s quiet, 2s SIGXCPU, 3s SIGKILL! */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_SIGACTION;
    msg.reply_token = 8114;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_SIGXCPU);
    write_u32_sig(&msg.payload[8], MICROS_SA_NODEFER);
    write_u32_sig(&msg.payload[12], MICROS_SIG_CATCH);
    write_u64_sig(&msg.payload[16], MICROS_APPLICATION_ENTRY + 0x100);
    write_u64_sig(&msg.payload[24], MICROS_APPLICATION_ENTRY + 0x200);
    write_u64_sig(&msg.payload[32], 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_signal_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );

    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = MICROS_PM_MESSAGE_RLIMIT;
    msg.reply_token = 8115;
    write_u32_sig(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_sig(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    write_u32_sig(&msg.payload[8], MICROS_PM_RLIMIT_CPU);
    write_u64_sig(&msg.payload[16], 1);
    write_u64_sig(&msg.payload[24], 3);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_rlimit_request(&fixture.coordinator, &backend, &ctx, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)read_u32_sig(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && fixture.table.kernel_timer_deadline_ns != 0
    );

    uint32_t s3 = som26_ep_slot(ep3) % MICROS_PM_PROCESS_CAPACITY;
    ctx.mock_rusage[s3].utime_ns = UINT64_C(1000000000);
    ctx.base.mock_mono_ns += UINT64_C(10000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx) == MICROS_PM_COORDINATOR_OK
        && ctx.base.stage_count == 1
        && ctx.base.last_stage.signo == MICROS_SIGXCPU
        && fixture.table.ext[p3.slot].rlim_cpu_warn_count == 1
    );
    /* Still 1.5s -> no duplicate SIGXCPU! */
    ctx.mock_rusage[s3].utime_ns = UINT64_C(1500000000);
    ctx.base.mock_mono_ns += UINT64_C(10000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx) == MICROS_PM_COORDINATOR_OK
        && ctx.base.stage_count == 1
    );
    /* At 2.0s -> second SIGXCPU! */
    ctx.mock_rusage[s3].utime_ns = UINT64_C(2000000000);
    ctx.base.mock_mono_ns += UINT64_C(10000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx) == MICROS_PM_COORDINATOR_OK
        && ctx.base.stage_count == 2
        && ctx.base.last_stage.signo == MICROS_SIGXCPU
    );
    /* At 3.0s -> hard limit SIGKILL! */
    ctx.mock_rusage[s3].utime_ns = UINT64_C(3000000000);
    ctx.base.mock_mono_ns += UINT64_C(10000000);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_tick(&fixture.coordinator, &backend, &ctx) == MICROS_PM_COORDINATOR_OK
        && fixture.table.records[p3.slot].state == MICROS_PM_PROCESS_ZOMBIE
        && fixture.table.records[p3.slot].exit_kind == MICROS_PM_EXIT_SIGNALED
        && fixture.table.records[p3.slot].exit_code == MICROS_SIGKILL
        && micros_pm_table_validate(&fixture.table) == MICROS_PM_MODEL_OK
    );

    /* 4. Public SPAWN from parent with lowered RLIMIT_AS & RLIMIT_DATA syncs concrete child endpoint to VM BEFORE activate! */
    {
        struct coordinator_spawn_fixture sp_fix;
        struct micros_ipc_message sp_msg;
        struct micros_pm_coordinator_response sp_resp;

        COORDINATOR_EXPECT(coordinator_spawn_fixture_initialize_parent(&sp_fix));
        sp_fix.table.ext[0].rlim_as_cur = 1048576U;
        sp_fix.table.ext[0].rlim_as_max = 2097152U;
        sp_fix.table.ext[0].rlim_data_cur = 131072U;
        sp_fix.table.ext[0].rlim_data_max = 262144U;
        sp_msg = coordinator_spawn_fixture_request(&sp_fix);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_spawn_request(
                &sp_fix.coordinator, coordinator_spawn_fixture_backend(), &sp_fix,
                &sp_msg, &sp_resp
            ) == MICROS_PM_COORDINATOR_OK
            && !sp_fix.violation
            && sp_resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
            && coordinator_spawn_fixture_result_code(&sp_resp.message) == MICROS_PM_RESULT_OK
            && sp_fix.vm_rlimit_sync_count == 1U
            && sp_fix.vm_rlimit_sync_ep == sp_fix.table.records[1].endpoint
            && sp_fix.vm_rlimit_sync_ep != MICROS_ENDPOINT_NONE
            && sp_fix.vm_rlimit_sync_as == 1048576U
            && sp_fix.vm_rlimit_sync_data == 131072U
            && sp_fix.table.ext[1].rlim_as_cur == 1048576U
            && sp_fix.table.ext[1].rlim_data_cur == 131072U
            && micros_pm_table_validate(&sp_fix.table) == MICROS_PM_MODEL_OK
        );
    }
    return true;
}

bool test_coordinator_nested_independent_wait_replies(void)
{
    return coordinator_nested_reply_case(0)
        && coordinator_nested_reply_case(902)
        && coordinator_nested_reply_case(901)
        && coordinator_fault_exit_wakes_waiter()
        && coordinator_signal_full_lifecycle()
        && coordinator_job_control_lifecycle()
        && pty_group_change_and_orphan_signals() && coordinator_job_control_edge_cases()
        && coordinator_credentials_lifecycle()
        && coordinator_clocks_and_timers_lifecycle()
        && coordinator_ptrace_rusage_and_coredump_lifecycle()
        && coordinator_ptrace_rusage_review_regressions()
        && coordinator_production_shutdown_lifecycle()
        && coordinator_rt_signals_and_sigtimedwait_lifecycle()
        && coordinator_priority_lifecycle()
        && coordinator_waitid_and_fexec_lifecycle()
        && coordinator_rlimit_enforcement_and_sync_lifecycle();
}
