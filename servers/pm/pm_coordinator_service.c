#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"
#include "lib/runtime/memory.h"
#include "micros/rs.h"

static uint32_t svc_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void svc_write_u32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static bool svc_label_is_valid(const char *label, size_t len)
{
    if (len == 0U || len > MICROS_RS_LABEL_MAX_LENGTH) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)label[i];
        bool ok = (c >= 'A' && c <= 'Z')
            || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9')
            || c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool svc_labels_equal(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0U; i < alen; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static struct micros_pm_supervised_service *svc_find_by_label(
    struct micros_pm_coordinator *coordinator,
    const char *label,
    size_t len
)
{
    for (size_t i = 0U; i < MICROS_PM_SUPERVISED_CAPACITY; ++i) {
        struct micros_pm_supervised_service *s = &coordinator->supervised[i];

        if (s->in_use && svc_labels_equal(s->label, s->label_length, label, len)) {
            return s;
        }
    }
    return NULL;
}

static struct micros_pm_supervised_service *svc_find_free_slot(
    struct micros_pm_coordinator *coordinator
)
{
    for (size_t i = 0U; i < MICROS_PM_SUPERVISED_CAPACITY; ++i) {
        if (!coordinator->supervised[i].in_use) {
            return &coordinator->supervised[i];
        }
    }
    return NULL;
}

static bool svc_grant_failure_is_expected(micros_runtime_result_t status)
{
    switch (status) {
    case MICROS_SYSCALL_ABI_ARGUMENT:
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_MEMORY_FAULT:
    case MICROS_SYSCALL_ABI_STALE_GRANT:
    case MICROS_SYSCALL_ABI_RANGE:
        return true;
    default:
        return false;
    }
}

static enum micros_pm_coordinator_error svc_reply_raw(
    uint64_t reply_token,
    enum micros_pm_result result,
    uint64_t pid,
    uint8_t rs_state,
    uint8_t restart_count,
    uint8_t max_restarts,
    uint8_t state_policy,
    uint32_t instance_id,
    micros_endpoint_t endpoint,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_coordinator_response built;

    pm_common_zero_bytes(&built, sizeof(built));
    built.kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    built.reply_token = reply_token;
    if (
        micros_pm_build_service_result(
            result,
            result == MICROS_PM_RESULT_OK ? pid : 0U,
            result == MICROS_PM_RESULT_OK ? rs_state : 0U,
            result == MICROS_PM_RESULT_OK ? restart_count : 0U,
            result == MICROS_PM_RESULT_OK ? max_restarts : 0U,
            result == MICROS_PM_RESULT_OK ? state_policy : 0U,
            result == MICROS_PM_RESULT_OK ? instance_id : 0U,
            result == MICROS_PM_RESULT_OK ? endpoint : 0U,
            &built.message
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    *response = built;
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error svc_reply(
    uint64_t reply_token,
    enum micros_pm_result result,
    const struct micros_pm_supervised_service *svc,
    struct micros_pm_coordinator_response *response
)
{
    return svc_reply_raw(
        reply_token,
        result,
        svc != NULL ? svc->current_pid : 0U,
        svc != NULL ? svc->last_rs_state : 0U,
        svc != NULL ? svc->last_restart_count : 0U,
        svc != NULL ? svc->max_restarts : 0U,
        svc != NULL ? svc->state_policy : 0U,
        svc != NULL ? svc->last_instance_id : 0U,
        svc != NULL ? svc->last_endpoint : 0U,
        response
    );
}

static bool svc_call_rs_with_label(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_supervised_service *svc,
    uint32_t msg_type,
    struct micros_ipc_message *msg,
    int32_t *rs_result_out
)
{
    micros_grant_t grant = MICROS_GRANT_NONE;
    micros_runtime_result_t call_status;
    bool ok;

    if (
        coordinator->bindings.rs == 0U
        || backend->grant_create == NULL
        || backend->grant_revoke == NULL
        || backend->call == NULL
    ) {
        return false;
    }
    if (
        backend->grant_create(
            backend_context,
            coordinator->bindings.rs,
            (uintptr_t)svc->label,
            svc->label_length,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == 0U
        || grant == MICROS_GRANT_NONE
    ) {
        return false;
    }
    msg->type = msg_type;
    svc_write_u32_le(&msg->payload[0], MICROS_RS_PROTOCOL_VERSION);
    svc_write_u32_le(&msg->payload[8], grant);
    svc_write_u32_le(&msg->payload[12], svc->label_length);

    call_status = backend->call(backend_context, coordinator->bindings.rs, msg);
    (void)backend->grant_revoke(backend_context, grant);
    ok = call_status == MICROS_SYSCALL_ABI_OK
        && msg->source == coordinator->bindings.rs
        && msg->type == MICROS_RS_MESSAGE_RESULT
        && msg->reply_token == 0U
        && svc_read_u32_le(&msg->payload[0]) == MICROS_RS_PROTOCOL_VERSION
        && svc_read_u32_le(&msg->payload[4]) == msg_type;
    if (ok && rs_result_out != NULL) {
        *rs_result_out = (int32_t)svc_read_u32_le(&msg->payload[8]);
    }
    return ok;
}

static bool svc_rs_up(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_supervised_service *svc,
    micros_endpoint_t initial_ep,
    struct micros_ipc_message *reply_out,
    int32_t *rs_result_out
)
{
    micros_grant_t hw_grant = MICROS_GRANT_NONE;
    uint32_t up_flags = MICROS_RS_UP_FLAG_ADMIN_READY;
    bool ok;

    pm_common_zero_bytes(reply_out, sizeof(*reply_out));
    if (svc->has_hw_policy) {
        if (
            coordinator->bindings.rs == 0U
            || backend->grant_create == NULL
            || backend->grant_revoke == NULL
            || backend->grant_create(
                backend_context,
                coordinator->bindings.rs,
                (uintptr_t)&svc->hw_policy,
                sizeof(svc->hw_policy),
                MICROS_GRANT_PERMISSION_READ,
                &hw_grant
            ) != MICROS_SYSCALL_ABI_OK
            || hw_grant == 0U
            || hw_grant == MICROS_GRANT_NONE
        ) {
            return false;
        }
        up_flags |= MICROS_RS_UP_FLAG_HW_POLICY;
        svc_write_u32_le(&reply_out->payload[36], hw_grant);
        svc_write_u32_le(&reply_out->payload[40], (uint32_t)sizeof(svc->hw_policy));
    }
    svc_write_u32_le(&reply_out->payload[4], up_flags);
    svc_write_u32_le(&reply_out->payload[16], initial_ep);
    reply_out->payload[20] = svc->state_policy;
    reply_out->payload[21] = svc->max_restarts;
    ok = svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        MICROS_RS_MESSAGE_UP, reply_out, rs_result_out
    );
    if (hw_grant != MICROS_GRANT_NONE) {
        (void)backend->grant_revoke(backend_context, hw_grant);
    }
    return ok;
}

static bool svc_rs_crash_report(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_supervised_service *svc,
    uint32_t reason,
    micros_endpoint_t crashed_ep,
    micros_endpoint_t replacement_ep,
    struct micros_ipc_message *reply_out,
    int32_t *rs_result_out
)
{
    pm_common_zero_bytes(reply_out, sizeof(*reply_out));
    svc_write_u32_le(&reply_out->payload[4], reason);
    svc_write_u32_le(&reply_out->payload[16], crashed_ep);
    svc_write_u32_le(&reply_out->payload[20], replacement_ep);
    return svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        MICROS_RS_MESSAGE_CRASH_REPORT, reply_out, rs_result_out
    );
}

static bool svc_rs_down(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_supervised_service *svc,
    int32_t *rs_result_out
)
{
    struct micros_ipc_message msg;

    pm_common_zero_bytes(&msg, sizeof(msg));
    return svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        MICROS_RS_MESSAGE_DOWN, &msg, rs_result_out
    );
}

static bool svc_parse_cmdline(
    const char *buf,
    size_t len,
    uint8_t argc,
    const char **path_out,
    const char *argv_out[MICROS_PM_SERVICE_MAX_ARGC]
)
{
    size_t pos = 0U;

    if (
        argc == 0U
        || argc > MICROS_PM_SERVICE_MAX_ARGC
        || len < 4U
        || len > MICROS_PM_SERVICE_CMDLINE_MAX
        || buf[len - 1U] != '\0'
    ) {
        return false;
    }
    /* First NUL-terminated string is the absolute executable path. */
    if (buf[0] != '/') {
        return false;
    }
    if (path_out != NULL) {
        *path_out = buf;
    }
    while (pos < len && buf[pos] != '\0') {
        ++pos;
    }
    if (pos >= len || pos == 0U) {
        return false;
    }
    ++pos; /* skip NUL after path */

    for (uint8_t i = 0U; i < argc; ++i) {
        size_t start = pos;

        if (pos >= len) {
            return false;
        }
        while (pos < len && buf[pos] != '\0') {
            ++pos;
        }
        if (pos >= len) {
            return false;
        }
        if (argv_out != NULL) {
            argv_out[i] = &buf[start];
        }
        ++pos; /* skip NUL */
    }
    return pos == len;
}

static enum micros_pm_coordinator_error svc_spawn_incarnation(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_supervised_service *svc,
    struct micros_pm_process_handle *child_out,
    uint64_t *pid_out,
    micros_endpoint_t *endpoint_out,
    enum micros_pm_result *rejection_out
)
{
    static const char *const default_envp[1] = {"PATH=/bin:/sbin"};
    static const struct micros_spawn_descriptor_action default_actions[3] = {
        {0, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {1, 1, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {2, 2, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
    };
    const char *path = NULL;
    const char *argv[MICROS_PM_SERVICE_MAX_ARGC];
    size_t spawn_size = 0U;
    struct micros_spawn_stack_layout layout;
    struct micros_pm_command_name command;
    struct pm_coordinator_spawn spawn;
    struct micros_pm_process_handle reaper;
    const struct micros_pm_process_record *reaper_rec = NULL;
    enum micros_pm_model_error m_err;
    enum pm_coordinator_step step;

    *rejection_out = MICROS_PM_RESULT_OK;
    if (
        coordinator->spawn_pending
        || pm_common_handle_is_none(coordinator->table->reaper)
    ) {
        *rejection_out = MICROS_PM_RESULT_BUSY;
        return MICROS_PM_COORDINATOR_OK;
    }
    reaper = coordinator->table->reaper;
    if (
        micros_pm_process_resolve(coordinator->table, reaper, &reaper_rec)
            != MICROS_PM_MODEL_OK
        || reaper_rec->state != MICROS_PM_PROCESS_RUNNING
    ) {
        *rejection_out = MICROS_PM_RESULT_STATE;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (!svc_parse_cmdline(svc->cmdline, svc->cmdline_len, svc->argc, &path, argv)) {
        *rejection_out = MICROS_PM_RESULT_MALFORMED;
        return MICROS_PM_COORDINATOR_OK;
    }
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    if (
        micros_spawn_request_build(
            coordinator->request_bytes,
            sizeof(coordinator->request_bytes),
            path,
            argv,
            svc->argc,
            default_envp,
            1U,
            default_actions,
            3U,
            &spawn_size
        ) != MICROS_SPAWN_REQUEST_BUILD_OK
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = MICROS_PM_RESULT_TOO_BIG;
        return MICROS_PM_COORDINATOR_OK;
    }
    step = pm_coordinator_prepare_snapshot(
        coordinator, coordinator->request_bytes, spawn_size, false, &layout, rejection_out
    );
    if (step == PM_COORDINATOR_REJECTED) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return MICROS_PM_COORDINATOR_OK;
    }
    if (step != PM_COORDINATOR_ADVANCED) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    m_err = pm_spawn_check_capacity(coordinator->table);
    if (m_err == MICROS_PM_MODEL_ERROR_CAPACITY) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = MICROS_PM_RESULT_NO_SPACE;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (m_err != MICROS_PM_MODEL_OK || coordinator->last_spawn_token == UINT64_MAX) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (
        micros_pm_command_name_build(coordinator->request_bytes, spawn_size, &command)
            != MICROS_PM_MODEL_OK
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    pm_common_zero_bytes(&spawn, sizeof(spawn));
    spawn.coordinator = coordinator;
    spawn.backend = backend;
    spawn.context = backend_context;
    spawn.parent_endpoint = reaper_rec->endpoint;
    spawn.parent_reply_token = 1U;
    spawn.request_size = spawn_size;
    spawn.expected_stack = MICROS_APPLICATION_STACK_TOP - layout.occupied_size;

    m_err = micros_pm_begin_spawn_named(
        coordinator->table, reaper, 1U, &command, &spawn.child, &spawn.pid
    );
    if (m_err == MICROS_PM_MODEL_ERROR_CAPACITY) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = MICROS_PM_RESULT_NO_SPACE;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (m_err == MICROS_PM_MODEL_ERROR_STATE || m_err == MICROS_PM_MODEL_ERROR_BUSY) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = MICROS_PM_RESULT_BUSY;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (m_err != MICROS_PM_MODEL_OK) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    ++coordinator->last_spawn_token;
    spawn.spawn_token = coordinator->last_spawn_token;
    coordinator->spawn_pending = true;
    coordinator->pending_parent_reply = 1U;
    coordinator->parent_lost = false;
    if (
        micros_pm_process_resolve(coordinator->table, spawn.child, &spawn.record)
            != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    step = pm_coordinator_run_spawn(&spawn);
    if (step == PM_COORDINATOR_REJECTED || step == PM_COORDINATOR_PARENT_GONE) {
        enum micros_pm_coordinator_error rb_err = pm_coordinator_rollback_spawn(&spawn);

        coordinator->spawn_pending = false;
        coordinator->pending_parent_reply = 0U;
        coordinator->parent_lost = false;
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        if (rb_err != MICROS_PM_COORDINATOR_OK) {
            return rb_err;
        }
        *rejection_out = step == PM_COORDINATOR_REJECTED
            ? spawn.rejection : MICROS_PM_RESULT_STATE;
        return MICROS_PM_COORDINATOR_OK;
    }
    coordinator->spawn_pending = false;
    coordinator->pending_parent_reply = 0U;
    coordinator->parent_lost = false;
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    if (step != PM_COORDINATOR_ADVANCED) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    {
        struct micros_pm_process_record *child_rec =
            &coordinator->table->records[spawn.child.slot];

        /* Isolate supervised daemons in their own session so foreground TTY signals never hit them,
         * and sync the detached session/pgid state to VFS so /dev/tty and /proc/<pid>/status agree. */
        child_rec->pgid = spawn.pid;
        child_rec->sid = spawn.pid;
        child_rec->has_ctty = false;
        {
            uint64_t sync_args[5] = {
                coordinator->table->ctty_sid,
                (uint64_t)child_rec->endpoint,
                spawn.pid,
                spawn.pid,
                coordinator->table->ctty_fg_pgid,
            };
            struct micros_pm_coordinator_control_result sync_res;

            if (
                pm_coordinator_vfs_exchange(
                    coordinator, backend, backend_context,
                    MICROS_VFS_CONTROL_SYNC_JOB_STATE, sync_args, &sync_res
                ) != MICROS_PM_COORDINATOR_OK
                || sync_res.result != MICROS_VFS_CONTROL_RESULT_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        *child_out = spawn.child;
        *pid_out = spawn.pid;
        *endpoint_out = child_rec->endpoint;
    }
    return MICROS_PM_COORDINATOR_OK;
}

struct svc_saved_meta {
    uint8_t state_policy;
    uint8_t max_restarts;
    uint8_t label_length;
    uint8_t last_rs_state;
    uint8_t last_restart_count;
    uint32_t last_instance_id;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
};

static void svc_restore_failed_meta(
    struct micros_pm_supervised_service *slot,
    const struct svc_saved_meta *meta
)
{
    pm_common_zero_bytes(slot, sizeof(*slot));
    slot->in_use = true;
    slot->state_policy = meta->state_policy;
    slot->max_restarts = meta->max_restarts;
    slot->label_length = meta->label_length;
    slot->last_rs_state = meta->last_rs_state;
    slot->last_restart_count = meta->last_restart_count;
    slot->last_instance_id = meta->last_instance_id;
    (void)micros_runtime_memcpy(slot->label, meta->label, meta->label_length);
}

static enum micros_pm_coordinator_error svc_handle_up(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle caller,
    const struct micros_pm_request *request,
    struct micros_pm_coordinator_response *response
)
{
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
    uint8_t label_len;
    uint8_t argc;
    uint8_t hw_flag;
    uint16_t cmdline_len;
    bool has_hw_policy = false;
    struct micros_rs_hw_policy hw_policy;
    struct micros_pm_supervised_service *slot;
    struct svc_saved_meta saved_meta;
    bool had_prev = false;
    struct micros_pm_process_handle child;
    uint64_t pid = 0U;
    micros_endpoint_t ep = MICROS_ENDPOINT_NONE;
    enum micros_pm_result rejection = MICROS_PM_RESULT_OK;
    struct micros_ipc_message rs_reply;
    int32_t rs_res = 0;
    enum micros_pm_coordinator_error err;
    micros_runtime_result_t cp_status;

    if (coordinator->bindings.rs == 0U) {
        return svc_reply(request->reply_token, MICROS_PM_RESULT_STATE, NULL, response);
    }
    if (coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE) {
        return svc_reply(request->reply_token, MICROS_PM_RESULT_BUSY, NULL, response);
    }
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    cp_status = backend->grant_copy_from(
        backend_context,
        request->source,
        request->grant,
        0U,
        (uintptr_t)coordinator->request_bytes,
        request->request_size
    );
    if (cp_status != MICROS_SYSCALL_ABI_OK) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        if (!svc_grant_failure_is_expected(cp_status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        return svc_reply(request->reply_token, MICROS_PM_RESULT_GRANT, NULL, response);
    }

    label_len = coordinator->request_bytes[32];
    argc = coordinator->request_bytes[33];
    cmdline_len = (uint16_t)((uint16_t)coordinator->request_bytes[34]
        | ((uint16_t)coordinator->request_bytes[35] << 8));
    hw_flag = coordinator->request_bytes[36];
    pm_common_zero_bytes(&hw_policy, sizeof(hw_policy));
    if (hw_flag != 0U && hw_flag != MICROS_PM_SERVICE_UP_HW_FLAG_PRESENT) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return svc_reply(request->reply_token, MICROS_PM_RESULT_MALFORMED, NULL, response);
    }
    has_hw_policy = (hw_flag == MICROS_PM_SERVICE_UP_HW_FLAG_PRESENT);
    if (has_hw_policy) {
        const struct micros_pm_container_proc *cp = &coordinator->table->container[caller.slot];

        if (cp->pid_ns != 0U || cp->mnt_ns != 0U || cp->net_ns != 0U) {
            pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
            return svc_reply(request->reply_token, MICROS_PM_RESULT_ACCESS, NULL, response);
        }
    }
    if (
        !svc_label_is_valid((const char *)coordinator->request_bytes, label_len)
        || !pm_common_bytes_are_zero(&coordinator->request_bytes[label_len], 32U - label_len)
        || !pm_common_bytes_are_zero(&coordinator->request_bytes[37], 3U)
        || (uint32_t)cmdline_len + (has_hw_policy ? (uint32_t)sizeof(hw_policy) : 0U)
            != request->request_size - MICROS_PM_SERVICE_UP_HEADER_SIZE
        || !svc_parse_cmdline(
            (const char *)&coordinator->request_bytes[MICROS_PM_SERVICE_UP_HEADER_SIZE],
            cmdline_len,
            argc,
            NULL,
            NULL
        )
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return svc_reply(request->reply_token, MICROS_PM_RESULT_MALFORMED, NULL, response);
    }
    if (has_hw_policy) {
        (void)micros_runtime_memcpy(
            &hw_policy,
            &coordinator->request_bytes[MICROS_PM_SERVICE_UP_HEADER_SIZE + cmdline_len],
            sizeof(hw_policy)
        );
    }
    pm_common_zero_bytes(label, sizeof(label));
    (void)micros_runtime_memcpy(label, coordinator->request_bytes, label_len);

    slot = svc_find_by_label(coordinator, label, label_len);
    if (slot != NULL) {
        if (slot->active || slot->stopping || slot->pending_reincarnate || slot->current_pid != 0U) {
            pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
            return svc_reply(request->reply_token, MICROS_PM_RESULT_STATE, NULL, response);
        }
        had_prev = true;
        pm_common_zero_bytes(&saved_meta, sizeof(saved_meta));
        saved_meta.state_policy = slot->state_policy;
        saved_meta.max_restarts = slot->max_restarts;
        saved_meta.label_length = slot->label_length;
        saved_meta.last_rs_state = slot->last_rs_state;
        saved_meta.last_restart_count = slot->last_restart_count;
        saved_meta.last_instance_id = slot->last_instance_id;
        (void)micros_runtime_memcpy(saved_meta.label, slot->label, slot->label_length);
    } else {
        slot = svc_find_free_slot(coordinator);
        if (slot == NULL) {
            pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
            return svc_reply(request->reply_token, MICROS_PM_RESULT_NO_SPACE, NULL, response);
        }
    }

    pm_common_zero_bytes(slot, sizeof(*slot));
    slot->label_length = label_len;
    slot->max_restarts = (uint8_t)request->time_arg0;
    slot->state_policy = (uint8_t)request->time_arg1;
    slot->argc = argc;
    slot->cmdline_len = cmdline_len;
    slot->has_hw_policy = has_hw_policy;
    slot->hw_policy = hw_policy;
    (void)micros_runtime_memcpy(slot->label, label, label_len);
    (void)micros_runtime_memcpy(
        slot->cmdline,
        &coordinator->request_bytes[MICROS_PM_SERVICE_UP_HEADER_SIZE],
        cmdline_len
    );
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));

    pm_common_zero_bytes(&child, sizeof(child));
    err = svc_spawn_incarnation(
        coordinator, backend, backend_context, slot,
        &child, &pid, &ep, &rejection
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        if (had_prev) {
            svc_restore_failed_meta(slot, &saved_meta);
        } else {
            pm_common_zero_bytes(slot, sizeof(*slot));
        }
        return err;
    }
    if (rejection != MICROS_PM_RESULT_OK) {
        if (had_prev) {
            svc_restore_failed_meta(slot, &saved_meta);
        } else {
            pm_common_zero_bytes(slot, sizeof(*slot));
        }
        return svc_reply(request->reply_token, rejection, NULL, response);
    }

    if (
        !svc_rs_up(coordinator, backend, backend_context, slot, ep, &rs_reply, &rs_res)
        || rs_res != MICROS_RS_RESULT_OK
    ) {
        bool died = false;

        slot->in_use = true;
        slot->active = false;
        slot->stopping = true;
        slot->current_process = child;
        slot->current_pid = pid;
        err = pm_coordinator_post_signal(
            coordinator, backend, backend_context, child, MICROS_SIGKILL, false, &died
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (had_prev) {
            if (died) {
                svc_restore_failed_meta(slot, &saved_meta);
            } else {
                int32_t down_res = 0;

                /* Deferred kill will clear slot on exit; align RS to STOPPED now so RS and PM never diverge. */
                (void)svc_rs_down(coordinator, backend, backend_context, slot, &down_res);
            }
        }
        return svc_reply(
            request->reply_token,
            rs_res == MICROS_RS_RESULT_NO_SPACE ? MICROS_PM_RESULT_NO_SPACE : MICROS_PM_RESULT_STATE,
            NULL,
            response
        );
    }

    slot->in_use = true;
    slot->active = true;
    slot->stopping = false;
    slot->current_process = child;
    slot->current_pid = pid;
    slot->last_endpoint = ep;
    slot->last_rs_state = rs_reply.payload[12];
    slot->last_restart_count = rs_reply.payload[14];
    slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
    return svc_reply(request->reply_token, MICROS_PM_RESULT_OK, slot, response);
}

static enum micros_pm_coordinator_error svc_handle_label_op(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_coordinator_response *response
)
{
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
    struct micros_pm_supervised_service *slot;
    micros_runtime_result_t cp_status;

    pm_common_zero_bytes(label, sizeof(label));
    cp_status = backend->grant_copy_from(
        backend_context,
        request->source,
        request->grant,
        0U,
        (uintptr_t)label,
        request->request_size
    );
    if (cp_status != MICROS_SYSCALL_ABI_OK) {
        if (!svc_grant_failure_is_expected(cp_status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        return svc_reply(request->reply_token, MICROS_PM_RESULT_GRANT, NULL, response);
    }
    if (!svc_label_is_valid(label, request->request_size)) {
        return svc_reply(request->reply_token, MICROS_PM_RESULT_MALFORMED, NULL, response);
    }
    slot = svc_find_by_label(coordinator, label, request->request_size);
    if (slot == NULL) {
        return svc_reply(request->reply_token, MICROS_PM_RESULT_NOT_FOUND, NULL, response);
    }

    if (request->flags == MICROS_PM_SERVICE_OP_QUERY) {
        return svc_reply(request->reply_token, MICROS_PM_RESULT_OK, slot, response);
    }

    if (request->flags == MICROS_PM_SERVICE_OP_DOWN) {
        int32_t rs_res = 0;

        if (slot->is_core_service) {
            return svc_reply(request->reply_token, MICROS_PM_RESULT_ACCESS, NULL, response);
        }

        if (coordinator->bindings.rs != 0U && slot->last_rs_state != MICROS_RS_STATE_STOPPED) {
            (void)svc_rs_down(coordinator, backend, backend_context, slot, &rs_res);
        }
        slot->stopping = true;
        slot->active = false;
        slot->pending_reincarnate = false;
        slot->last_rs_state = MICROS_RS_STATE_STOPPED;
        slot->last_endpoint = 0U;
        if (slot->current_pid != 0U) {
            const struct micros_pm_process_record *rec = NULL;

            if (
                micros_pm_process_resolve(coordinator->table, slot->current_process, &rec)
                    == MICROS_PM_MODEL_OK
                && rec->state == MICROS_PM_PROCESS_RUNNING
            ) {
                bool died = false;
                enum micros_pm_coordinator_error err = pm_coordinator_post_signal(
                    coordinator, backend, backend_context, slot->current_process,
                    MICROS_SIGKILL, false, &died
                );

                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                if (died) {
                    return svc_reply_raw(
                        request->reply_token, MICROS_PM_RESULT_OK,
                        0U, MICROS_RS_STATE_STOPPED, 0U, 0U, 0U, 0U, 0U, response
                    );
                }
                return svc_reply(request->reply_token, MICROS_PM_RESULT_OK, slot, response);
            }
        }
        pm_common_zero_bytes(slot, sizeof(*slot));
        return svc_reply_raw(
            request->reply_token, MICROS_PM_RESULT_OK,
            0U, MICROS_RS_STATE_STOPPED, 0U, 0U, 0U, 0U, 0U, response
        );
    }

    /* MICROS_PM_SERVICE_OP_RESTART */
    if (
        coordinator->bindings.rs == 0U
        || coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE
        || !slot->active
        || slot->stopping
    ) {
        return svc_reply(request->reply_token, MICROS_PM_RESULT_STATE, NULL, response);
    }
    if (slot->is_core_service) {
        enum micros_pm_coordinator_error err;
        uint32_t prev_inst = slot->last_instance_id;

        if (
            slot->last_endpoint == 0U
            || backend->reincarnate_core_service == NULL
            || slot->last_restart_count >= slot->max_restarts
        ) {
            return svc_reply(request->reply_token, MICROS_PM_RESULT_STATE, slot, response);
        }
        slot->pending_crash_reason = MICROS_RS_CRASH_MANUAL;
        slot->pending_reincarnate = true;
        coordinator->pending_reincarnate = true;
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        return svc_reply(
            request->reply_token,
            (slot->active && slot->last_instance_id > prev_inst)
                ? MICROS_PM_RESULT_OK : MICROS_PM_RESULT_STATE,
            slot,
            response
        );
    }
    if (slot->current_pid == 0U) {
        return svc_reply(request->reply_token, MICROS_PM_RESULT_STATE, NULL, response);
    }
    {
        const struct micros_pm_process_record *rec = NULL;
        bool died = false;
        enum micros_pm_coordinator_error err;

        if (
            micros_pm_process_resolve(coordinator->table, slot->current_process, &rec)
                != MICROS_PM_MODEL_OK
            || rec->state != MICROS_PM_PROCESS_RUNNING
        ) {
            return svc_reply(request->reply_token, MICROS_PM_RESULT_STATE, NULL, response);
        }
        slot->pending_crash_reason = MICROS_RS_CRASH_MANUAL;
        err = pm_coordinator_post_signal(
            coordinator, backend, backend_context, slot->current_process,
            MICROS_SIGKILL, false, &died
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        (void)died;
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        return svc_reply(request->reply_token, MICROS_PM_RESULT_OK, slot, response);
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_service_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    enum micros_pm_result rejection;
    enum pm_coordinator_step step;

    if (
        coordinator == NULL
        || message == NULL
        || response == NULL
        || !pm_coordinator_spawn_backend_is_complete(backend)
        || backend->grant_copy_from == NULL
        || backend->kill_begin == NULL
        || backend->exit_detach == NULL
        || backend->release_exited_process == NULL
        || backend->reply == NULL
    ) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_SERVICE, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        return svc_reply(message->reply_token, rejection, NULL, response);
    }
    if (
        request.flags != MICROS_PM_SERVICE_OP_QUERY
        && coordinator->table->records[caller.slot].euid != 0U
    ) {
        return svc_reply(request.reply_token, MICROS_PM_RESULT_ACCESS, NULL, response);
    }
    if (request.flags == MICROS_PM_SERVICE_OP_UP) {
        return svc_handle_up(coordinator, backend, backend_context, caller, &request, response);
    }
    return svc_handle_label_op(coordinator, backend, backend_context, &request, response);
}

static enum micros_pm_coordinator_error svc_register_one_core(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const char *label,
    size_t label_len,
    micros_endpoint_t endpoint
)
{
    struct micros_pm_supervised_service *slot;
    struct micros_ipc_message rs_reply;
    int32_t rs_res = 0;

    if (endpoint == 0U || endpoint == MICROS_ENDPOINT_NONE) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (svc_find_by_label(coordinator, label, label_len) != NULL) {
        return MICROS_PM_COORDINATOR_OK;
    }
    slot = svc_find_free_slot(coordinator);
    if (slot == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_zero_bytes(slot, sizeof(*slot));
    slot->in_use = true;
    slot->active = true;
    slot->is_core_service = true;
    slot->state_policy = MICROS_RS_POLICY_DISCARD;
    slot->max_restarts = 4U;
    slot->label_length = (uint8_t)label_len;
    for (size_t i = 0U; i < label_len; ++i) {
        slot->label[i] = label[i];
    }
    if (
        !svc_rs_up(
            coordinator, backend, backend_context, slot, endpoint, &rs_reply, &rs_res
        )
        || rs_res != MICROS_RS_RESULT_OK
    ) {
        pm_common_zero_bytes(slot, sizeof(*slot));
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    slot->last_endpoint = endpoint;
    slot->last_rs_state = rs_reply.payload[12];
    slot->last_restart_count = rs_reply.payload[14];
    slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_register_core_services(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    enum micros_pm_coordinator_error err;

    if (coordinator == NULL || backend == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (pm_coordinator_validate_instance(coordinator) != MICROS_PM_COORDINATOR_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (coordinator->bindings.rs == 0U) {
        return MICROS_PM_COORDINATOR_OK;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "blk", 3U, coordinator->bindings.blk
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "tty", 3U, coordinator->bindings.tty
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "mfs", 3U, coordinator->bindings.mfs
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "net", 3U, coordinator->bindings.net
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    return svc_register_one_core(
        coordinator, backend, backend_context, "sched", 5U, coordinator->bindings.sched
    );
}

bool pm_service_on_core_fault(
    struct micros_pm_coordinator *coordinator,
    micros_endpoint_t faulted_endpoint
)
{
    if (coordinator == NULL || faulted_endpoint == 0U) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_PM_SUPERVISED_CAPACITY; ++i) {
        struct micros_pm_supervised_service *s = &coordinator->supervised[i];

        if (s->in_use && s->is_core_service && s->last_endpoint == faulted_endpoint) {
            if (
                s->active
                && !s->stopping
                && coordinator->shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_IDLE
                && coordinator->bindings.rs != 0U
            ) {
                if (s->pending_crash_reason == 0U) {
                    s->pending_crash_reason = MICROS_RS_CRASH_FAULT;
                }
                s->pending_reincarnate = true;
                coordinator->pending_reincarnate = true;
            }
            return true;
        }
    }
    return false;
}

void pm_service_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    struct micros_pm_process_handle exited_process,
    micros_endpoint_t exited_endpoint
)
{
    struct micros_pm_supervised_service *slot = NULL;
    struct micros_pm_process_record *rec;

    for (size_t i = 0U; i < MICROS_PM_SUPERVISED_CAPACITY; ++i) {
        struct micros_pm_supervised_service *cand = &coordinator->supervised[i];

        if (
            cand->in_use
            && cand->current_pid != 0U
            && pm_common_handles_equal(cand->current_process, exited_process)
        ) {
            slot = cand;
            break;
        }
    }
    if (slot == NULL) {
        return;
    }

    /* Immediately reap the supervised child's zombie so zero zombies accumulate in PM. */
    rec = &coordinator->table->records[exited_process.slot];
    if (
        rec->state == MICROS_PM_PROCESS_ZOMBIE
        && !rec->reap_pending
        && rec->generation == exited_process.generation
    ) {
        pm_common_zero_bytes(
            &coordinator->table->ext[exited_process.slot],
            sizeof(coordinator->table->ext[exited_process.slot])
        );
        pm_common_zero_bytes(
            &coordinator->table->sandbox[exited_process.slot],
            sizeof(coordinator->table->sandbox[exited_process.slot])
        );
        pm_container_release_slot(coordinator->table, exited_process.slot);
        pm_common_release_record(rec);
    }

    slot->current_pid = 0U;
    pm_common_zero_bytes(&slot->current_process, sizeof(slot->current_process));

    if (
        slot->stopping
        || !slot->active
        || coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE
        || coordinator->bindings.rs == 0U
    ) {
        slot->last_endpoint = 0U;
        slot->pending_reincarnate = false;
        if (slot->stopping) {
            pm_common_zero_bytes(slot, sizeof(*slot));
        } else {
            slot->active = false;
        }
        return;
    }

    /* Defer RS CRASH_REPORT + replacement spawn until the exit/kill call stack unwinds
     * so micros_pm_service stays well within its 4 KiB single-page stack budget. */
    slot->last_endpoint = exited_endpoint;
    if (slot->pending_crash_reason == 0U) {
        slot->pending_crash_reason = MICROS_RS_CRASH_FAULT;
    }
    slot->pending_reincarnate = true;
    coordinator->pending_reincarnate = true;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
enum micros_pm_coordinator_error pm_service_drain_pending_restarts(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    if (coordinator == NULL || !coordinator->pending_reincarnate) {
        return MICROS_PM_COORDINATOR_OK;
    }
    while (coordinator->pending_reincarnate) {
        coordinator->pending_reincarnate = false;
        for (size_t i = 0U; i < MICROS_PM_SUPERVISED_CAPACITY; ++i) {
            struct micros_pm_supervised_service *slot = &coordinator->supervised[i];
            micros_endpoint_t exited_endpoint;
            uint32_t reason;
            struct micros_ipc_message rs_reply;
            int32_t rs_res = 0;

            if (!slot->in_use || !slot->pending_reincarnate) {
                continue;
            }
            slot->pending_reincarnate = false;
            exited_endpoint = slot->last_endpoint;
            slot->last_endpoint = 0U;
            reason = slot->pending_crash_reason != 0U
                ? slot->pending_crash_reason : MICROS_RS_CRASH_FAULT;
            slot->pending_crash_reason = 0U;

            if (
                slot->stopping
                || !slot->active
                || coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE
                || coordinator->bindings.rs == 0U
                || !pm_coordinator_spawn_backend_is_complete(backend)
            ) {
                if (slot->stopping) {
                    pm_common_zero_bytes(slot, sizeof(*slot));
                } else {
                    slot->active = false;
                }
                continue;
            }

            if (slot->is_core_service) {
                if (slot->last_restart_count >= slot->max_restarts) {
                    /* Restart budget exhausted: report terminal crash so RS purges DS and marks FAILED. */
                    if (
                        svc_rs_crash_report(
                            coordinator, backend, backend_context, slot,
                            reason, exited_endpoint, MICROS_ENDPOINT_NONE, &rs_reply, &rs_res
                        )
                        && rs_res == MICROS_RS_RESULT_OK
                    ) {
                        slot->last_rs_state = rs_reply.payload[12];
                        slot->last_restart_count = rs_reply.payload[14];
                        slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
                    } else {
                        slot->last_rs_state = MICROS_RS_STATE_FAILED;
                    }
                    slot->active = false;
                    continue;
                }
                /* Reincarnate FIRST so exited_endpoint is guaranteed closed before RS runs
                 * DS_PURGE_OWNER(exited_endpoint) + DS_PUBLISH(new_ep) in one atomic CRASH_REPORT. */
                struct micros_pm_reincarnate_result reinc;
                micros_runtime_result_t rstat = MICROS_SYSCALL_ABI_STATE;
                micros_endpoint_t new_ep = MICROS_ENDPOINT_NONE;

                pm_common_zero_bytes(&reinc, sizeof(reinc));
                if (backend->reincarnate_core_service != NULL) {
                    for (unsigned retry = 0U; retry < 8U; ++retry) {
                        rstat = backend->reincarnate_core_service(
                            backend_context, exited_endpoint, &reinc
                        );
                        if (rstat != MICROS_SYSCALL_ABI_WOULD_BLOCK) {
                            break;
                        }
                    }
                }
                if (
                    rstat != MICROS_SYSCALL_ABI_OK
                    || reinc.version != MICROS_PM_REINCARNATE_RESULT_VERSION
                    || reinc.size != MICROS_PM_REINCARNATE_RESULT_SIZE
                    || reinc.endpoint == MICROS_ENDPOINT_NONE
                    || reinc.endpoint == exited_endpoint
                ) {
                    if (reason == MICROS_RS_CRASH_MANUAL) {
                        /* Old core service stayed live; preserve slot so RS is not left inconsistent. */
                        slot->last_endpoint = exited_endpoint;
                    } else {
                        int32_t down_res = 0;
                        bool down_ok = svc_rs_down(
                            coordinator, backend, backend_context, slot, &down_res
                        );

                        slot->active = false;
                        slot->last_rs_state = (down_ok && down_res == MICROS_RS_RESULT_OK)
                            ? MICROS_RS_STATE_STOPPED : MICROS_RS_STATE_FAILED;
                    }
                    continue;
                }
                new_ep = reinc.endpoint;
                if (svc_labels_equal(slot->label, slot->label_length, "blk", 3U)) {
                    uint64_t vm_args[5] = {(uint64_t)new_ep, 0U, 0U, 0U, 0U};
                    struct micros_pm_coordinator_control_result vm_res;

                    if (backend->call != NULL) {
                        (void)pm_coordinator_vm_exchange(
                            coordinator, backend, backend_context,
                            MICROS_VM_CONTROL_UPDATE_BLK, vm_args, &vm_res
                        );
                    }
                }
                if (
                    !svc_rs_crash_report(
                        coordinator, backend, backend_context, slot,
                        reason, exited_endpoint, new_ep, &rs_reply, &rs_res
                    )
                    || rs_res != MICROS_RS_RESULT_OK
                ) {
                    slot->active = false;
                    slot->last_rs_state = MICROS_RS_STATE_FAILED;
                    continue;
                }
                slot->last_endpoint = new_ep;
                slot->last_rs_state = rs_reply.payload[12];
                slot->last_restart_count = rs_reply.payload[14];
                slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
                if (svc_labels_equal(slot->label, slot->label_length, "blk", 3U)) {
                    coordinator->bindings.blk = new_ep;
                } else if (svc_labels_equal(slot->label, slot->label_length, "tty", 3U)) {
                    coordinator->bindings.tty = new_ep;
                } else if (svc_labels_equal(slot->label, slot->label_length, "mfs", 3U)) {
                    coordinator->bindings.mfs = new_ep;
                } else if (svc_labels_equal(slot->label, slot->label_length, "net", 3U)) {
                    coordinator->bindings.net = new_ep;
                } else if (svc_labels_equal(slot->label, slot->label_length, "sched", 5U)) {
                    coordinator->bindings.sched = new_ep;
                }
                continue;
            }

            /* Phase 1: Report dead dynamic incarnation to RS (purges DS/SCHED, enforces max_restarts). */
            if (
                !svc_rs_crash_report(
                    coordinator, backend, backend_context, slot,
                    reason, exited_endpoint, MICROS_ENDPOINT_NONE, &rs_reply, &rs_res
                )
                || rs_res != MICROS_RS_RESULT_OK
            ) {
                slot->active = false;
                slot->last_rs_state = MICROS_RS_STATE_FAILED;
                continue;
            }

            slot->last_rs_state = rs_reply.payload[12];
            slot->last_restart_count = rs_reply.payload[14];
            slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
            if (slot->last_rs_state != MICROS_RS_STATE_RESTARTING) {
                /* Crash-loop circuit breaker tripped (MICROS_RS_STATE_FAILED). */
                slot->active = false;
                continue;
            }

            /* Phase 2: Spawn fresh dynamic incarnation and bind rotated endpoint into RS. */
            {
                struct micros_pm_process_handle new_child;
                uint64_t new_pid = 0U;
                micros_endpoint_t new_ep = MICROS_ENDPOINT_NONE;
                enum micros_pm_result rejection = MICROS_PM_RESULT_OK;
                enum micros_pm_coordinator_error err;

                pm_common_zero_bytes(&new_child, sizeof(new_child));
                err = svc_spawn_incarnation(
                    coordinator, backend, backend_context, slot,
                    &new_child, &new_pid, &new_ep, &rejection
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                if (rejection != MICROS_PM_RESULT_OK) {
                    int32_t down_res = 0;
                    bool down_ok = svc_rs_down(
                        coordinator, backend, backend_context, slot, &down_res
                    );

                    slot->active = false;
                    slot->last_rs_state = (down_ok && down_res == MICROS_RS_RESULT_OK)
                        ? MICROS_RS_STATE_STOPPED : MICROS_RS_STATE_FAILED;
                    continue;
                }
                if (
                    !svc_rs_crash_report(
                        coordinator, backend, backend_context, slot,
                        reason, exited_endpoint, new_ep, &rs_reply, &rs_res
                    )
                    || rs_res != MICROS_RS_RESULT_OK
                ) {
                    bool died = false;
                    int32_t down_res = 0;

                    /* Transition RS out of RESTARTING before SIGKILL clears slot->label. */
                    (void)svc_rs_down(coordinator, backend, backend_context, slot, &down_res);
                    slot->stopping = true;
                    slot->active = false;
                    slot->current_process = new_child;
                    slot->current_pid = new_pid;
                    err = pm_coordinator_post_signal(
                        coordinator, backend, backend_context, new_child,
                        MICROS_SIGKILL, false, &died
                    );
                    if (err != MICROS_PM_COORDINATOR_OK) {
                        return err;
                    }
                    continue;
                }
                slot->current_process = new_child;
                slot->current_pid = new_pid;
                slot->last_endpoint = new_ep;
                slot->last_rs_state = rs_reply.payload[12];
                slot->last_restart_count = rs_reply.payload[14];
                slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
            }
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

void pm_service_on_shutdown(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    bool any_active = false;

    coordinator->pending_reincarnate = false;
    for (size_t i = 0U; i < MICROS_PM_SUPERVISED_CAPACITY; ++i) {
        struct micros_pm_supervised_service *s = &coordinator->supervised[i];

        if (s->in_use) {
            s->stopping = true;
            s->active = false;
            s->pending_reincarnate = false;
            any_active = true;
        }
    }
    if (
        any_active
        && coordinator->bindings.rs != 0U
        && backend->call != NULL
    ) {
        struct micros_ipc_message msg;

        pm_common_zero_bytes(&msg, sizeof(msg));
        msg.type = MICROS_RS_MESSAGE_SHUTDOWN;
        svc_write_u32_le(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
        (void)backend->call(backend_context, coordinator->bindings.rs, &msg);
    }
}
