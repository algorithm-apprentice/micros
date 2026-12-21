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

bool pm_svc_label_is_valid(const char *label, size_t len)
{
    if (len == 0U || len > RS_LABEL_MAX_LENGTH) {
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

struct pm_supervised_service *pm_svc_find_by_label(
    struct pm_coordinator *coordinator,
    const char *label,
    size_t len
)
{
    for (size_t i = 0U; i < PM_SUPERVISED_CAPACITY; ++i) {
        struct pm_supervised_service *s = &coordinator->supervised[i];

        if (s->in_use && svc_labels_equal(s->label, s->label_length, label, len)) {
            return s;
        }
    }
    return NULL;
}

static struct pm_supervised_service *svc_find_free_slot(
    struct pm_coordinator *coordinator
)
{
    for (size_t i = 0U; i < PM_SUPERVISED_CAPACITY; ++i) {
        if (!coordinator->supervised[i].in_use) {
            return &coordinator->supervised[i];
        }
    }
    return NULL;
}

bool pm_svc_grant_failure_is_expected(micros_runtime_result_t status)
{
    switch (status) {
    case SYSCALL_ABI_ARGUMENT:
    case SYSCALL_ABI_DEAD_ENDPOINT:
    case SYSCALL_ABI_UNAUTHORIZED:
    case SYSCALL_ABI_MEMORY_FAULT:
    case SYSCALL_ABI_STALE_GRANT:
    case SYSCALL_ABI_RANGE:
        return true;
    default:
        return false;
    }
}

static enum pm_coordinator_error svc_reply_raw(
    uint64_t reply_token,
    enum pm_result result,
    uint64_t pid,
    uint8_t rs_state,
    uint8_t restart_count,
    uint8_t max_restarts,
    uint8_t state_policy,
    uint32_t instance_id,
    endpoint_t endpoint,
    uint32_t aux0,
    uint32_t aux1,
    struct pm_coordinator_response *response
)
{
    struct pm_coordinator_response built;

    pm_common_zero_bytes(&built, sizeof(built));
    built.kind = PM_COORDINATOR_RESPONSE_REPLY;
    built.reply_token = reply_token;
    if (
        pm_build_service_result_ex(
            result,
            result == PM_RESULT_OK ? pid : 0U,
            result == PM_RESULT_OK ? rs_state : 0U,
            result == PM_RESULT_OK ? restart_count : 0U,
            result == PM_RESULT_OK ? max_restarts : 0U,
            result == PM_RESULT_OK ? state_policy : 0U,
            result == PM_RESULT_OK ? instance_id : 0U,
            result == PM_RESULT_OK ? endpoint : 0U,
            result == PM_RESULT_OK ? aux0 : 0U,
            aux1,
            &built.message
        ) != PM_MODEL_OK
    ) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_copy_bytes(response, &built, sizeof(*response));
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error svc_reply(
    uint64_t reply_token,
    enum pm_result result,
    const struct pm_supervised_service *svc,
    struct pm_coordinator_response *response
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
        svc != NULL ? (uint32_t)svc->last_update_count : 0U,
        0U,
        response
    );
}

bool pm_svc_call_rs_with_label(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_supervised_service *svc,
    uint32_t msg_type,
    struct ipc_message *msg,
    int32_t *rs_result_out
)
{
    grant_t grant = GRANT_NONE;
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
            GRANT_PERMISSION_READ,
            &grant
        ) != SYSCALL_ABI_OK
        || grant == 0U
        || grant == GRANT_NONE
    ) {
        return false;
    }
    msg->type = msg_type;
    svc_write_u32_le(&msg->payload[0], RS_PROTOCOL_VERSION);
    svc_write_u32_le(&msg->payload[8], grant);
    svc_write_u32_le(&msg->payload[12], svc->label_length);

    call_status = backend->call(backend_context, coordinator->bindings.rs, msg);
    (void)backend->grant_revoke(backend_context, grant);
    ok = call_status == SYSCALL_ABI_OK
        && msg->source == coordinator->bindings.rs
        && msg->type == RS_MESSAGE_RESULT
        && msg->reply_token == 0U
        && svc_read_u32_le(&msg->payload[0]) == RS_PROTOCOL_VERSION
        && svc_read_u32_le(&msg->payload[4]) == msg_type;
    if (ok && rs_result_out != NULL) {
        *rs_result_out = (int32_t)svc_read_u32_le(&msg->payload[8]);
    }
    return ok;
}

static bool svc_rs_up(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_supervised_service *svc,
    endpoint_t initial_ep,
    struct ipc_message *reply_out,
    int32_t *rs_result_out
)
{
    grant_t hw_grant = GRANT_NONE;
    uint32_t up_flags = RS_UP_FLAG_ADMIN_READY;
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
                GRANT_PERMISSION_READ,
                &hw_grant
            ) != SYSCALL_ABI_OK
            || hw_grant == 0U
            || hw_grant == GRANT_NONE
        ) {
            return false;
        }
        up_flags |= RS_UP_FLAG_HW_POLICY;
        svc_write_u32_le(&reply_out->payload[36], hw_grant);
        svc_write_u32_le(&reply_out->payload[40], (uint32_t)sizeof(svc->hw_policy));
    }
    svc_write_u32_le(&reply_out->payload[4], up_flags);
    svc_write_u32_le(&reply_out->payload[16], initial_ep);
    reply_out->payload[20] = svc->state_policy;
    reply_out->payload[21] = svc->max_restarts;
    ok = pm_svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        RS_MESSAGE_UP, reply_out, rs_result_out
    );
    if (hw_grant != GRANT_NONE) {
        (void)backend->grant_revoke(backend_context, hw_grant);
    }
    return ok;
}

static bool svc_rs_crash_report(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_supervised_service *svc,
    uint32_t reason,
    endpoint_t crashed_ep,
    endpoint_t replacement_ep,
    struct ipc_message *reply_out,
    int32_t *rs_result_out
)
{
    pm_common_zero_bytes(reply_out, sizeof(*reply_out));
    svc_write_u32_le(&reply_out->payload[4], reason);
    svc_write_u32_le(&reply_out->payload[16], crashed_ep);
    svc_write_u32_le(&reply_out->payload[20], replacement_ep);
    return pm_svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        RS_MESSAGE_CRASH_REPORT, reply_out, rs_result_out
    );
}

static bool svc_rs_down(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_supervised_service *svc,
    int32_t *rs_result_out
)
{
    struct ipc_message msg;

    pm_common_zero_bytes(&msg, sizeof(msg));
    return pm_svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        RS_MESSAGE_DOWN, &msg, rs_result_out
    );
}

bool pm_svc_parse_cmdline(
    const char *buf,
    size_t len,
    uint8_t argc,
    const char **path_out,
    const char *argv_out[PM_SERVICE_MAX_ARGC]
)
{
    size_t pos = 0U;

    if (
        argc == 0U
        || argc > PM_SERVICE_MAX_ARGC
        || len < 4U
        || len > PM_SERVICE_CMDLINE_MAX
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

enum pm_coordinator_error pm_svc_spawn_incarnation_ex(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const char *cmdline,
    uint16_t cmdline_len,
    uint8_t argc,
    bool is_lu_candidate,
    struct pm_process_handle *child_out,
    uint64_t *pid_out,
    endpoint_t *endpoint_out,
    enum pm_result *rejection_out
)
{
    static const char *const default_envp[1] = {"PATH=/bin:/sbin"};
    static const char *const lu_envp[2] = {"PATH=/bin:/sbin", "MICROS_RS_LU=1"};
    static const struct spawn_descriptor_action default_actions[3] = {
        {0, 0, SPAWN_DESCRIPTOR_DUPLICATE},
        {1, 1, SPAWN_DESCRIPTOR_DUPLICATE},
        {2, 2, SPAWN_DESCRIPTOR_DUPLICATE},
    };
    const char *path = NULL;
    const char *argv[PM_SERVICE_MAX_ARGC];
    size_t spawn_size = 0U;
    struct spawn_stack_layout layout;
    struct pm_command_name command;
    struct pm_coordinator_spawn spawn;
    struct pm_process_handle reaper;
    const struct pm_process_record *reaper_rec = NULL;
    enum pm_model_error m_err;
    enum pm_coordinator_step step;

    *rejection_out = PM_RESULT_OK;
    if (
        coordinator->spawn_pending
        || pm_common_handle_is_none(coordinator->table->reaper)
    ) {
        *rejection_out = PM_RESULT_BUSY;
        return PM_COORDINATOR_OK;
    }
    reaper = coordinator->table->reaper;
    if (
        pm_validation_resolve_record(coordinator->table, reaper, &reaper_rec)
            != PM_MODEL_OK
        || reaper_rec->state != PM_PROCESS_RUNNING
    ) {
        *rejection_out = PM_RESULT_STATE;
        return PM_COORDINATOR_OK;
    }
    if (!pm_svc_parse_cmdline(cmdline, cmdline_len, argc, &path, argv)) {
        *rejection_out = PM_RESULT_MALFORMED;
        return PM_COORDINATOR_OK;
    }
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    if (
        spawn_request_build(
            coordinator->request_bytes,
            sizeof(coordinator->request_bytes),
            path,
            argv,
            argc,
            is_lu_candidate ? lu_envp : default_envp,
            is_lu_candidate ? 2U : 1U,
            default_actions,
            3U,
            &spawn_size
        ) != SPAWN_REQUEST_BUILD_OK
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = PM_RESULT_TOO_BIG;
        return PM_COORDINATOR_OK;
    }
    step = pm_coordinator_prepare_snapshot(
        coordinator, coordinator->request_bytes, spawn_size, false, &layout, rejection_out
    );
    if (step == PM_COORDINATOR_REJECTED) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return PM_COORDINATOR_OK;
    }
    if (step != PM_COORDINATOR_ADVANCED) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    m_err = pm_spawn_check_capacity(coordinator->table);
    if (m_err == PM_MODEL_ERROR_CAPACITY) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = PM_RESULT_NO_SPACE;
        return PM_COORDINATOR_OK;
    }
    if (m_err != PM_MODEL_OK || coordinator->last_spawn_token == UINT64_MAX) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (
        pm_command_name_build(coordinator->request_bytes, spawn_size, &command)
            != PM_MODEL_OK
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return PM_COORDINATOR_ERROR_INVARIANT;
    }

    pm_common_zero_bytes(&spawn, sizeof(spawn));
    spawn.coordinator = coordinator;
    spawn.backend = backend;
    spawn.context = backend_context;
    spawn.parent_endpoint = reaper_rec->endpoint;
    spawn.parent_reply_token = 1U;
    spawn.request_size = spawn_size;
    spawn.expected_stack = SPAWN_APP_STACK_TOP - layout.occupied_size;

    m_err = pm_begin_spawn_named(
        coordinator->table, reaper, 1U, &command, &spawn.child, &spawn.pid
    );
    if (m_err == PM_MODEL_ERROR_CAPACITY) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = PM_RESULT_NO_SPACE;
        return PM_COORDINATOR_OK;
    }
    if (m_err == PM_MODEL_ERROR_STATE || m_err == PM_MODEL_ERROR_BUSY) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        *rejection_out = PM_RESULT_BUSY;
        return PM_COORDINATOR_OK;
    }
    if (m_err != PM_MODEL_OK) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return PM_COORDINATOR_ERROR_INVARIANT;
    }

    ++coordinator->last_spawn_token;
    spawn.spawn_token = coordinator->last_spawn_token;
    coordinator->spawn_pending = true;
    coordinator->pending_parent_reply = 1U;
    coordinator->parent_lost = false;
    spawn.record = &coordinator->table->records[spawn.child.slot];

    step = pm_coordinator_run_spawn(&spawn);
    if (step == PM_COORDINATOR_REJECTED || step == PM_COORDINATOR_PARENT_GONE) {
        enum pm_coordinator_error rb_err = pm_coordinator_rollback_spawn(&spawn);

        coordinator->spawn_pending = false;
        coordinator->pending_parent_reply = 0U;
        coordinator->parent_lost = false;
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        if (rb_err != PM_COORDINATOR_OK) {
            return rb_err;
        }
        *rejection_out = step == PM_COORDINATOR_REJECTED
            ? spawn.rejection : PM_RESULT_STATE;
        return PM_COORDINATOR_OK;
    }
    coordinator->spawn_pending = false;
    coordinator->pending_parent_reply = 0U;
    coordinator->parent_lost = false;
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    if (step != PM_COORDINATOR_ADVANCED) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }

    {
        struct pm_process_record *child_rec =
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
            struct pm_coordinator_control_result sync_res;

            if (
                pm_coordinator_vfs_exchange(
                    coordinator, backend, backend_context,
                    VFS_CONTROL_SYNC_JOB_STATE, sync_args, &sync_res
                ) != PM_COORDINATOR_OK
                || sync_res.result != VFS_CONTROL_RESULT_OK
            ) {
                return PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        *child_out = spawn.child;
        *pid_out = spawn.pid;
        *endpoint_out = child_rec->endpoint;
    }
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error svc_spawn_incarnation(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_supervised_service *svc,
    struct pm_process_handle *child_out,
    uint64_t *pid_out,
    endpoint_t *endpoint_out,
    enum pm_result *rejection_out
)
{
    return pm_svc_spawn_incarnation_ex(
        coordinator, backend, backend_context,
        svc->cmdline, svc->cmdline_len, svc->argc, false,
        child_out, pid_out, endpoint_out, rejection_out
    );
}

void pm_svc_reap_zombie_now(
    struct pm_coordinator *coordinator,
    struct pm_process_handle proc
)
{
    struct pm_process_record *rec;

    if (pm_common_handle_is_none(proc) || proc.slot >= PM_PROCESS_CAPACITY) {
        return;
    }
    rec = &coordinator->table->records[proc.slot];
    if (
        rec->state == PM_PROCESS_ZOMBIE
        && !rec->reap_pending
        && rec->generation == proc.generation
    ) {
        pm_common_zero_bytes(
            &coordinator->table->ext[proc.slot],
            sizeof(coordinator->table->ext[proc.slot])
        );
        pm_common_zero_bytes(
            &coordinator->table->sandbox[proc.slot],
            sizeof(coordinator->table->sandbox[proc.slot])
        );
        pm_container_release_slot(coordinator->table, proc.slot);
        pm_common_release_record(rec);
    }
}

struct svc_saved_meta {
    uint8_t state_policy;
    uint8_t max_restarts;
    uint8_t label_length;
    uint8_t last_rs_state;
    uint8_t last_restart_count;
    uint32_t last_instance_id;
    char label[RS_LABEL_BUFFER_SIZE];
};

static void svc_restore_failed_meta(
    struct pm_supervised_service *slot,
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

static enum pm_coordinator_error svc_handle_up(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    struct pm_process_handle caller,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    char label[RS_LABEL_BUFFER_SIZE];
    uint8_t label_len;
    uint8_t argc;
    uint8_t hw_flag;
    uint16_t cmdline_len;
    bool has_hw_policy = false;
    struct rs_hw_policy hw_policy;
    struct pm_supervised_service *slot;
    struct svc_saved_meta saved_meta;
    bool had_prev = false;
    struct pm_process_handle child;
    uint64_t pid = 0U;
    endpoint_t ep = ENDPOINT_NONE;
    enum pm_result rejection = PM_RESULT_OK;
    struct ipc_message rs_reply;
    int32_t rs_res = 0;
    enum pm_coordinator_error err;
    micros_runtime_result_t cp_status;

    if (coordinator->bindings.rs == 0U) {
        return svc_reply(request->reply_token, PM_RESULT_STATE, NULL, response);
    }
    if (coordinator->shutdown_phase != PM_SHUTDOWN_PHASE_IDLE) {
        return svc_reply(request->reply_token, PM_RESULT_BUSY, NULL, response);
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
    if (cp_status != SYSCALL_ABI_OK) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        if (!pm_svc_grant_failure_is_expected(cp_status)) {
            return PM_COORDINATOR_ERROR_INVARIANT;
        }
        return svc_reply(request->reply_token, PM_RESULT_GRANT, NULL, response);
    }

    label_len = coordinator->request_bytes[32];
    argc = coordinator->request_bytes[33];
    cmdline_len = (uint16_t)((uint16_t)coordinator->request_bytes[34]
        | ((uint16_t)coordinator->request_bytes[35] << 8));
    hw_flag = coordinator->request_bytes[36];
    pm_common_zero_bytes(&hw_policy, sizeof(hw_policy));
    if (hw_flag != 0U && hw_flag != PM_SERVICE_UP_HW_FLAG_PRESENT) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return svc_reply(request->reply_token, PM_RESULT_MALFORMED, NULL, response);
    }
    has_hw_policy = (hw_flag == PM_SERVICE_UP_HW_FLAG_PRESENT);
    if (has_hw_policy) {
        const struct pm_container_proc *cp = &coordinator->table->container[caller.slot];

        if (cp->pid_ns != 0U || cp->mnt_ns != 0U || cp->net_ns != 0U) {
            pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
            return svc_reply(request->reply_token, PM_RESULT_ACCESS, NULL, response);
        }
    }
    if (
        !pm_svc_label_is_valid((const char *)coordinator->request_bytes, label_len)
        || !pm_common_bytes_are_zero(&coordinator->request_bytes[label_len], 32U - label_len)
        || !pm_common_bytes_are_zero(&coordinator->request_bytes[37], 3U)
        || (uint32_t)cmdline_len + (has_hw_policy ? (uint32_t)sizeof(hw_policy) : 0U)
            != request->request_size - PM_SERVICE_UP_HEADER_SIZE
        || !pm_svc_parse_cmdline(
            (const char *)&coordinator->request_bytes[PM_SERVICE_UP_HEADER_SIZE],
            cmdline_len,
            argc,
            NULL,
            NULL
        )
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return svc_reply(request->reply_token, PM_RESULT_MALFORMED, NULL, response);
    }
    if (has_hw_policy) {
        (void)micros_runtime_memcpy(
            &hw_policy,
            &coordinator->request_bytes[PM_SERVICE_UP_HEADER_SIZE + cmdline_len],
            sizeof(hw_policy)
        );
    }
    pm_common_zero_bytes(label, sizeof(label));
    (void)micros_runtime_memcpy(label, coordinator->request_bytes, label_len);

    slot = pm_svc_find_by_label(coordinator, label, label_len);
    if (slot != NULL) {
        if (slot->active || slot->stopping || slot->pending_reincarnate || slot->current_pid != 0U) {
            pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
            return svc_reply(request->reply_token, PM_RESULT_STATE, NULL, response);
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
            return svc_reply(request->reply_token, PM_RESULT_NO_SPACE, NULL, response);
        }
    }

    pm_common_zero_bytes(slot, sizeof(*slot));
    slot->label_length = label_len;
    slot->max_restarts = (uint8_t)request->time_arg0;
    slot->state_policy = (uint8_t)request->time_arg1;
    slot->argc = argc;
    slot->cmdline_len = cmdline_len;
    slot->has_hw_policy = has_hw_policy;
    pm_common_copy_bytes(&slot->hw_policy, &hw_policy, sizeof(slot->hw_policy));
    (void)micros_runtime_memcpy(slot->label, label, label_len);
    (void)micros_runtime_memcpy(
        slot->cmdline,
        &coordinator->request_bytes[PM_SERVICE_UP_HEADER_SIZE],
        cmdline_len
    );
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));

    pm_common_zero_bytes(&child, sizeof(child));
    err = svc_spawn_incarnation(
        coordinator, backend, backend_context, slot,
        &child, &pid, &ep, &rejection
    );
    if (err != PM_COORDINATOR_OK) {
        if (had_prev) {
            svc_restore_failed_meta(slot, &saved_meta);
        } else {
            pm_common_zero_bytes(slot, sizeof(*slot));
        }
        return err;
    }
    if (rejection != PM_RESULT_OK) {
        if (had_prev) {
            svc_restore_failed_meta(slot, &saved_meta);
        } else {
            pm_common_zero_bytes(slot, sizeof(*slot));
        }
        return svc_reply(request->reply_token, rejection, NULL, response);
    }

    if (
        !svc_rs_up(coordinator, backend, backend_context, slot, ep, &rs_reply, &rs_res)
        || rs_res != RS_RESULT_OK
    ) {
        bool died = false;

        slot->in_use = true;
        slot->active = false;
        slot->stopping = true;
        slot->current_process = child;
        slot->current_pid = pid;
        err = pm_coordinator_post_signal(
            coordinator, backend, backend_context, child, KSIGKILL, false, &died
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != PM_COORDINATOR_OK) {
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
            rs_res == RS_RESULT_NO_SPACE ? PM_RESULT_NO_SPACE : PM_RESULT_STATE,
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
    return svc_reply(request->reply_token, PM_RESULT_OK, slot, response);
}

static enum pm_coordinator_error svc_handle_label_op(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    char label[RS_LABEL_BUFFER_SIZE];
    struct pm_supervised_service *slot;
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
    if (cp_status != SYSCALL_ABI_OK) {
        if (!pm_svc_grant_failure_is_expected(cp_status)) {
            return PM_COORDINATOR_ERROR_INVARIANT;
        }
        return svc_reply(request->reply_token, PM_RESULT_GRANT, NULL, response);
    }
    if (!pm_svc_label_is_valid(label, request->request_size)) {
        return svc_reply(request->reply_token, PM_RESULT_MALFORMED, NULL, response);
    }
    slot = pm_svc_find_by_label(coordinator, label, request->request_size);
    if (slot == NULL) {
        return svc_reply(request->reply_token, PM_RESULT_NOT_FOUND, NULL, response);
    }

    if (request->flags == PM_SERVICE_OP_QUERY) {
        return svc_reply(request->reply_token, PM_RESULT_OK, slot, response);
    }

    if (request->flags == PM_SERVICE_OP_DOWN) {
        int32_t rs_res = 0;

        if (slot->is_core_service) {
            return svc_reply(request->reply_token, PM_RESULT_ACCESS, NULL, response);
        }
        if (
            coordinator->lu.phase != PM_LU_PHASE_IDLE
            && &coordinator->supervised[coordinator->lu.slot_index] == slot
        ) {
            return svc_reply(request->reply_token, PM_RESULT_BUSY, NULL, response);
        }

        if (coordinator->bindings.rs != 0U && slot->last_rs_state != RS_STATE_STOPPED) {
            (void)svc_rs_down(coordinator, backend, backend_context, slot, &rs_res);
        }
        slot->stopping = true;
        slot->active = false;
        slot->pending_reincarnate = false;
        slot->last_rs_state = RS_STATE_STOPPED;
        slot->last_endpoint = 0U;
        if (slot->current_pid != 0U) {
            const struct pm_process_record *rec = NULL;

            if (
                pm_validation_resolve_record(coordinator->table, slot->current_process, &rec)
                    == PM_MODEL_OK
                && rec->state == PM_PROCESS_RUNNING
            ) {
                bool died = false;
                enum pm_coordinator_error err = pm_coordinator_post_signal(
                    coordinator, backend, backend_context, slot->current_process,
                    KSIGKILL, false, &died
                );

                if (err != PM_COORDINATOR_OK) {
                    return err;
                }
                err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
                if (err != PM_COORDINATOR_OK) {
                    return err;
                }
                if (died) {
                    return svc_reply_raw(
                        request->reply_token, PM_RESULT_OK,
                        0U, RS_STATE_STOPPED, 0U, 0U, 0U, 0U, 0U, 0U, 0U, response
                    );
                }
                return svc_reply(request->reply_token, PM_RESULT_OK, slot, response);
            }
        }
        pm_common_zero_bytes(slot, sizeof(*slot));
        return svc_reply_raw(
            request->reply_token, PM_RESULT_OK,
            0U, RS_STATE_STOPPED, 0U, 0U, 0U, 0U, 0U, 0U, 0U, response
        );
    }

    /* PM_SERVICE_OP_RESTART */
    if (
        coordinator->bindings.rs == 0U
        || coordinator->shutdown_phase != PM_SHUTDOWN_PHASE_IDLE
        || !slot->active
        || slot->stopping
        || (coordinator->lu.phase != PM_LU_PHASE_IDLE
            && &coordinator->supervised[coordinator->lu.slot_index] == slot)
    ) {
        return svc_reply(request->reply_token, PM_RESULT_STATE, NULL, response);
    }
    if (slot->is_core_service) {
        enum pm_coordinator_error err;
        uint32_t prev_inst = slot->last_instance_id;

        if (
            slot->last_endpoint == 0U
            || backend->reincarnate_core_service == NULL
            || slot->last_restart_count >= slot->max_restarts
        ) {
            return svc_reply(request->reply_token, PM_RESULT_STATE, slot, response);
        }
        slot->pending_crash_reason = RS_CRASH_MANUAL;
        slot->pending_reincarnate = true;
        coordinator->pending_reincarnate = true;
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        return svc_reply(
            request->reply_token,
            (slot->active && slot->last_instance_id > prev_inst)
                ? PM_RESULT_OK : PM_RESULT_STATE,
            slot,
            response
        );
    }
    if (slot->current_pid == 0U) {
        return svc_reply(request->reply_token, PM_RESULT_STATE, NULL, response);
    }
    {
        const struct pm_process_record *rec = NULL;
        bool died = false;
        enum pm_coordinator_error err;

        if (
            pm_validation_resolve_record(coordinator->table, slot->current_process, &rec)
                != PM_MODEL_OK
            || rec->state != PM_PROCESS_RUNNING
        ) {
            return svc_reply(request->reply_token, PM_RESULT_STATE, NULL, response);
        }
        slot->pending_crash_reason = RS_CRASH_MANUAL;
        err = pm_coordinator_post_signal(
            coordinator, backend, backend_context, slot->current_process,
            KSIGKILL, false, &died
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        (void)died;
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        return svc_reply(request->reply_token, PM_RESULT_OK, slot, response);
    }
}

enum pm_coordinator_error pm_coordinator_service_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
)
{
    struct pm_request request;
    struct pm_process_handle caller;
    enum pm_result rejection;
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
        return PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, PM_MESSAGE_SERVICE, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        return svc_reply(message->reply_token, rejection, NULL, response);
    }
    if (
        request.flags == PM_SERVICE_OP_UPDATE
        || request.flags == PM_SERVICE_OP_LU_AWAIT
        || request.flags == PM_SERVICE_OP_LU_HANDOFF
        || request.flags == PM_SERVICE_OP_LU_REFUSE
        || request.flags == PM_SERVICE_OP_LU_COMMIT
    ) {
        if (
            request.flags == PM_SERVICE_OP_UPDATE
            && coordinator->table->records[caller.slot].euid != 0U
        ) {
            return svc_reply(request.reply_token, PM_RESULT_ACCESS, NULL, response);
        }
        return pm_lu_handle_request(
            coordinator, backend, backend_context, caller, &request, response
        );
    }
    if (
        request.flags != PM_SERVICE_OP_QUERY
        && coordinator->table->records[caller.slot].euid != 0U
    ) {
        return svc_reply(request.reply_token, PM_RESULT_ACCESS, NULL, response);
    }
    if (request.flags == PM_SERVICE_OP_UP) {
        return svc_handle_up(coordinator, backend, backend_context, caller, &request, response);
    }
    return svc_handle_label_op(coordinator, backend, backend_context, &request, response);
}

static enum pm_coordinator_error svc_register_one_core(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const char *label,
    size_t label_len,
    endpoint_t endpoint
)
{
    struct pm_supervised_service *slot;
    struct ipc_message rs_reply;
    int32_t rs_res = 0;

    if (endpoint == 0U || endpoint == ENDPOINT_NONE) {
        return PM_COORDINATOR_OK;
    }
    if (pm_svc_find_by_label(coordinator, label, label_len) != NULL) {
        return PM_COORDINATOR_OK;
    }
    slot = svc_find_free_slot(coordinator);
    if (slot == NULL) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_zero_bytes(slot, sizeof(*slot));
    slot->in_use = true;
    slot->active = true;
    slot->is_core_service = true;
    slot->state_policy = RS_POLICY_DISCARD;
    slot->max_restarts = 4U;
    slot->label_length = (uint8_t)label_len;
    for (size_t i = 0U; i < label_len; ++i) {
        slot->label[i] = label[i];
    }
    if (
        !svc_rs_up(
            coordinator, backend, backend_context, slot, endpoint, &rs_reply, &rs_res
        )
        || rs_res != RS_RESULT_OK
    ) {
        pm_common_zero_bytes(slot, sizeof(*slot));
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    slot->last_endpoint = endpoint;
    slot->last_rs_state = rs_reply.payload[12];
    slot->last_restart_count = rs_reply.payload[14];
    slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
    return PM_COORDINATOR_OK;
}

enum pm_coordinator_error pm_coordinator_register_core_services(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    enum pm_coordinator_error err;

    if (coordinator == NULL || backend == NULL) {
        return PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (pm_coordinator_validate_instance(coordinator) != PM_COORDINATOR_OK) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (coordinator->bindings.rs == 0U) {
        return PM_COORDINATOR_OK;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "blk", 3U, coordinator->bindings.blk
    );
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "tty", 3U, coordinator->bindings.tty
    );
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "mfs", 3U, coordinator->bindings.mfs
    );
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    err = svc_register_one_core(
        coordinator, backend, backend_context, "net", 3U, coordinator->bindings.net
    );
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    return svc_register_one_core(
        coordinator, backend, backend_context, "sched", 5U, coordinator->bindings.sched
    );
}

bool pm_service_on_core_fault(
    struct pm_coordinator *coordinator,
    endpoint_t faulted_endpoint
)
{
    if (coordinator == NULL || faulted_endpoint == 0U) {
        return false;
    }
    for (size_t i = 0U; i < PM_SUPERVISED_CAPACITY; ++i) {
        struct pm_supervised_service *s = &coordinator->supervised[i];

        if (s->in_use && s->is_core_service && s->last_endpoint == faulted_endpoint) {
            if (
                s->active
                && !s->stopping
                && coordinator->shutdown_phase == PM_SHUTDOWN_PHASE_IDLE
                && coordinator->bindings.rs != 0U
            ) {
                if (s->pending_crash_reason == 0U) {
                    s->pending_crash_reason = RS_CRASH_FAULT;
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
    struct pm_coordinator *coordinator,
    struct pm_process_handle exited_process,
    endpoint_t exited_endpoint
)
{
    struct pm_supervised_service *slot = NULL;

    if (pm_lu_on_process_exit(coordinator, exited_process, exited_endpoint)) {
        return;
    }

    for (size_t i = 0U; i < PM_SUPERVISED_CAPACITY; ++i) {
        struct pm_supervised_service *cand = &coordinator->supervised[i];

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
    pm_svc_reap_zombie_now(coordinator, exited_process);

    slot->current_pid = 0U;
    pm_common_zero_bytes(&slot->current_process, sizeof(slot->current_process));

    if (
        slot->stopping
        || !slot->active
        || coordinator->shutdown_phase != PM_SHUTDOWN_PHASE_IDLE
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
        slot->pending_crash_reason = RS_CRASH_FAULT;
    }
    slot->pending_reincarnate = true;
    coordinator->pending_reincarnate = true;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
enum pm_coordinator_error pm_service_drain_pending_restarts(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    if (coordinator == NULL || !coordinator->pending_reincarnate) {
        return PM_COORDINATOR_OK;
    }
    while (coordinator->pending_reincarnate) {
        enum pm_coordinator_error lu_err;

        coordinator->pending_reincarnate = false;
        lu_err = pm_lu_drain_pending(coordinator, backend, backend_context);
        if (lu_err != PM_COORDINATOR_OK) {
            return lu_err;
        }
        for (size_t i = 0U; i < PM_SUPERVISED_CAPACITY; ++i) {
            struct pm_supervised_service *slot = &coordinator->supervised[i];
            endpoint_t exited_endpoint;
            uint32_t reason;
            struct ipc_message rs_reply;
            int32_t rs_res = 0;

            if (!slot->in_use || !slot->pending_reincarnate) {
                continue;
            }
            slot->pending_reincarnate = false;
            exited_endpoint = slot->last_endpoint;
            slot->last_endpoint = 0U;
            reason = slot->pending_crash_reason != 0U
                ? slot->pending_crash_reason : RS_CRASH_FAULT;
            slot->pending_crash_reason = 0U;

            if (
                slot->stopping
                || !slot->active
                || coordinator->shutdown_phase != PM_SHUTDOWN_PHASE_IDLE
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
                            reason, exited_endpoint, ENDPOINT_NONE, &rs_reply, &rs_res
                        )
                        && rs_res == RS_RESULT_OK
                    ) {
                        slot->last_rs_state = rs_reply.payload[12];
                        slot->last_restart_count = rs_reply.payload[14];
                        slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
                    } else {
                        slot->last_rs_state = RS_STATE_FAILED;
                    }
                    slot->active = false;
                    continue;
                }
                /* Reincarnate FIRST so exited_endpoint is guaranteed closed before RS runs
                 * DS_PURGE_OWNER(exited_endpoint) + DS_PUBLISH(new_ep) in one atomic CRASH_REPORT. */
                struct pm_reincarnate_result reinc;
                micros_runtime_result_t rstat = SYSCALL_ABI_STATE;
                endpoint_t new_ep = ENDPOINT_NONE;

                pm_common_zero_bytes(&reinc, sizeof(reinc));
                if (backend->reincarnate_core_service != NULL) {
                    for (unsigned retry = 0U; retry < 8U; ++retry) {
                        rstat = backend->reincarnate_core_service(
                            backend_context, exited_endpoint, &reinc
                        );
                        if (rstat != SYSCALL_ABI_WOULD_BLOCK) {
                            break;
                        }
                    }
                }
                if (
                    rstat != SYSCALL_ABI_OK
                    || reinc.version != PM_REINCARNATE_RESULT_VERSION
                    || reinc.size != PM_REINCARNATE_RESULT_SIZE
                    || reinc.endpoint == ENDPOINT_NONE
                    || reinc.endpoint == exited_endpoint
                ) {
                    if (reason == RS_CRASH_MANUAL) {
                        /* Old core service stayed live; preserve slot so RS is not left inconsistent. */
                        slot->last_endpoint = exited_endpoint;
                    } else {
                        int32_t down_res = 0;
                        bool down_ok = svc_rs_down(
                            coordinator, backend, backend_context, slot, &down_res
                        );

                        slot->active = false;
                        slot->last_rs_state = (down_ok && down_res == RS_RESULT_OK)
                            ? RS_STATE_STOPPED : RS_STATE_FAILED;
                    }
                    continue;
                }
                new_ep = reinc.endpoint;
                if (svc_labels_equal(slot->label, slot->label_length, "blk", 3U)) {
                    uint64_t vm_args[5] = {(uint64_t)new_ep, 0U, 0U, 0U, 0U};
                    struct pm_coordinator_control_result vm_res;

                    if (backend->call != NULL) {
                        (void)pm_coordinator_vm_exchange(
                            coordinator, backend, backend_context,
                            VM_CONTROL_UPDATE_BLK, vm_args, &vm_res
                        );
                    }
                }
                if (
                    !svc_rs_crash_report(
                        coordinator, backend, backend_context, slot,
                        reason, exited_endpoint, new_ep, &rs_reply, &rs_res
                    )
                    || rs_res != RS_RESULT_OK
                ) {
                    slot->active = false;
                    slot->last_rs_state = RS_STATE_FAILED;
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
                    reason, exited_endpoint, ENDPOINT_NONE, &rs_reply, &rs_res
                )
                || rs_res != RS_RESULT_OK
            ) {
                slot->active = false;
                slot->last_rs_state = RS_STATE_FAILED;
                continue;
            }

            slot->last_rs_state = rs_reply.payload[12];
            slot->last_restart_count = rs_reply.payload[14];
            slot->last_instance_id = svc_read_u32_le(&rs_reply.payload[20]);
            if (slot->last_rs_state != RS_STATE_RESTARTING) {
                /* Crash-loop circuit breaker tripped (RS_STATE_FAILED). */
                slot->active = false;
                continue;
            }

            /* Phase 2: Spawn fresh dynamic incarnation and bind rotated endpoint into RS. */
            {
                struct pm_process_handle new_child;
                uint64_t new_pid = 0U;
                endpoint_t new_ep = ENDPOINT_NONE;
                enum pm_result rejection = PM_RESULT_OK;
                enum pm_coordinator_error err;

                pm_common_zero_bytes(&new_child, sizeof(new_child));
                err = svc_spawn_incarnation(
                    coordinator, backend, backend_context, slot,
                    &new_child, &new_pid, &new_ep, &rejection
                );
                if (err != PM_COORDINATOR_OK) {
                    return err;
                }
                if (rejection != PM_RESULT_OK) {
                    int32_t down_res = 0;
                    bool down_ok = svc_rs_down(
                        coordinator, backend, backend_context, slot, &down_res
                    );

                    slot->active = false;
                    slot->last_rs_state = (down_ok && down_res == RS_RESULT_OK)
                        ? RS_STATE_STOPPED : RS_STATE_FAILED;
                    continue;
                }
                if (
                    !svc_rs_crash_report(
                        coordinator, backend, backend_context, slot,
                        reason, exited_endpoint, new_ep, &rs_reply, &rs_res
                    )
                    || rs_res != RS_RESULT_OK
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
                        KSIGKILL, false, &died
                    );
                    if (err != PM_COORDINATOR_OK) {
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
    return PM_COORDINATOR_OK;
}

void pm_service_on_shutdown(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    bool any_active = false;

    pm_lu_on_shutdown(coordinator, backend, backend_context);
    coordinator->pending_reincarnate = false;
    for (size_t i = 0U; i < PM_SUPERVISED_CAPACITY; ++i) {
        struct pm_supervised_service *s = &coordinator->supervised[i];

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
        struct ipc_message msg;

        pm_common_zero_bytes(&msg, sizeof(msg));
        msg.type = RS_MESSAGE_SHUTDOWN;
        svc_write_u32_le(&msg.payload[0], RS_PROTOCOL_VERSION);
        (void)backend->call(backend_context, coordinator->bindings.rs, &msg);
    }
}
