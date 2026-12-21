#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"
#include "lib/runtime/memory.h"
#include "micros/rs.h"
#include "micros/signal.h"

#define PM_LU_RETIRE_GRACE_NS UINT64_C(500000000)

static uint32_t lu_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void lu_write_u32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static enum pm_coordinator_error lu_build_reply_msg(
    enum pm_result result,
    const struct pm_supervised_service *svc,
    uint32_t aux0,
    uint32_t aux1,
    struct ipc_message *msg_out
)
{
    if (
        pm_build_service_result_ex(
            result,
            (result == PM_RESULT_OK && svc != NULL) ? svc->current_pid : 0U,
            (result == PM_RESULT_OK && svc != NULL) ? svc->last_rs_state : 0U,
            (result == PM_RESULT_OK && svc != NULL) ? svc->last_restart_count : 0U,
            (result == PM_RESULT_OK && svc != NULL) ? svc->max_restarts : 0U,
            (result == PM_RESULT_OK && svc != NULL) ? svc->state_policy : 0U,
            (result == PM_RESULT_OK && svc != NULL) ? svc->last_instance_id : 0U,
            (result == PM_RESULT_OK && svc != NULL) ? svc->last_endpoint : 0U,
            result == PM_RESULT_OK ? aux0 : 0U,
            aux1,
            msg_out
        ) != PM_MODEL_OK
    ) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error lu_reply_response(
    uint64_t reply_token,
    enum pm_result result,
    const struct pm_supervised_service *svc,
    uint32_t aux0,
    uint32_t aux1,
    struct pm_coordinator_response *response
)
{
    struct pm_coordinator_response built;
    enum pm_coordinator_error err;

    pm_common_zero_bytes(&built, sizeof(built));
    built.kind = PM_COORDINATOR_RESPONSE_REPLY;
    built.reply_token = reply_token;
    err = lu_build_reply_msg(result, svc, aux0, aux1, &built.message);
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    pm_common_copy_bytes(response, &built, sizeof(*response));
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error lu_send_deferred_reply(
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t reply_token,
    enum pm_result result,
    const struct pm_supervised_service *svc,
    uint32_t aux0,
    uint32_t aux1
)
{
    struct ipc_message msg;
    enum pm_coordinator_error err;
    micros_runtime_result_t st;

    if (reply_token == 0U || backend == NULL || backend->reply == NULL) {
        return PM_COORDINATOR_OK;
    }
    err = lu_build_reply_msg(result, svc, aux0, aux1, &msg);
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    st = backend->reply(backend_context, reply_token, &msg);
    if (
        st != SYSCALL_ABI_OK
        && st != SYSCALL_ABI_DEAD_ENDPOINT
        && st != SYSCALL_ABI_REPLY_TOKEN
        && st != SYSCALL_ABI_ENDPOINT_CLOSING
    ) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    return PM_COORDINATOR_OK;
}

static uint64_t lu_read_mono_ns(
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct pm_clock_info info;

    if (backend == NULL || backend->clock_read == NULL) {
        return 0U;
    }
    pm_common_zero_bytes(&info, sizeof(info));
    if (backend->clock_read(backend_context, 0U, &info) != SYSCALL_ABI_OK) {
        return 0U;
    }
    return info.monotonic_ns;
}

static bool lu_rs_update_begin(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_supervised_service *svc,
    endpoint_t old_ep,
    endpoint_t new_ep,
    uint8_t lu_flags,
    bool has_hw_override,
    const struct rs_hw_policy *hw_override,
    struct ipc_message *reply_out,
    int32_t *rs_result_out
)
{
    grant_t hw_grant = GRANT_NONE;
    uint32_t rs_flags = 0U;
    bool ok;

    pm_common_zero_bytes(reply_out, sizeof(*reply_out));
    if ((lu_flags & PM_SERVICE_LU_FLAG_STATELESS) != 0U) {
        rs_flags |= RS_LU_FLAG_STATELESS;
    }
    if (has_hw_override) {
        if (
            coordinator->bindings.rs == 0U
            || backend->grant_create == NULL
            || backend->grant_revoke == NULL
            || backend->grant_create(
                backend_context,
                coordinator->bindings.rs,
                (uintptr_t)hw_override,
                sizeof(*hw_override),
                GRANT_PERMISSION_READ,
                &hw_grant
            ) != SYSCALL_ABI_OK
            || hw_grant == 0U
            || hw_grant == GRANT_NONE
        ) {
            return false;
        }
        rs_flags |= RS_LU_FLAG_HW_POLICY;
        lu_write_u32_le(&reply_out->payload[24], hw_grant);
        lu_write_u32_le(&reply_out->payload[28], (uint32_t)sizeof(*hw_override));
    }
    lu_write_u32_le(&reply_out->payload[4], rs_flags);
    lu_write_u32_le(&reply_out->payload[16], old_ep);
    lu_write_u32_le(&reply_out->payload[20], new_ep);
    ok = pm_svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        RS_MESSAGE_UPDATE_BEGIN, reply_out, rs_result_out
    );
    if (hw_grant != GRANT_NONE) {
        (void)backend->grant_revoke(backend_context, hw_grant);
    }
    return ok;
}

static bool lu_rs_update_pair(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct pm_supervised_service *svc,
    uint32_t msg_type,
    uint32_t aux_flags,
    endpoint_t old_ep,
    endpoint_t new_ep,
    struct ipc_message *reply_out,
    int32_t *rs_result_out
)
{
    pm_common_zero_bytes(reply_out, sizeof(*reply_out));
    lu_write_u32_le(&reply_out->payload[4], aux_flags);
    lu_write_u32_le(&reply_out->payload[16], old_ep);
    lu_write_u32_le(&reply_out->payload[20], new_ep);
    return pm_svc_call_rs_with_label(
        coordinator, backend, backend_context, svc,
        msg_type, reply_out, rs_result_out
    );
}

static enum pm_coordinator_error lu_abort_now(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    uint32_t abort_reason,
    bool skip_reply_old,
    bool skip_reply_cand
)
{
    struct pm_live_update_state *lu = &coordinator->lu;
    struct pm_supervised_service *slot;
    bool rs_began;
    endpoint_t old_ep;
    endpoint_t cand_ep;
    struct pm_process_handle cand_proc;
    uint64_t cand_tok;
    uint64_t old_tok;
    uint64_t admin_tok;
    enum pm_coordinator_error err;

    if (lu->phase == PM_LU_PHASE_IDLE) {
        return PM_COORDINATOR_OK;
    }
    slot = &coordinator->supervised[lu->slot_index];
    rs_began = lu->rs_began;
    old_ep = lu->old_endpoint;
    cand_ep = lu->candidate_endpoint;
    cand_proc = lu->candidate_process;
    cand_tok = lu->candidate_reply_token;
    old_tok = lu->old_reply_token;
    admin_tok = lu->admin_reply_token;

    /* Clear transaction state BEFORE sending replies/signals to prevent reentrant recursion. */
    pm_common_zero_bytes(lu, sizeof(*lu));
    err = pm_timer_rearm_kernel(coordinator, backend, backend_context);
    if (err != PM_COORDINATOR_OK) {
        return err;
    }

    if (cand_tok != 0U && !skip_reply_cand) {
        err = lu_send_deferred_reply(
            backend, backend_context, cand_tok, PM_RESULT_OK,
            NULL, (uint32_t)PM_LU_OUTCOME_ROLLBACK, abort_reason
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
    }
    if (rs_began && coordinator->bindings.rs != 0U) {
        struct ipc_message rs_reply;
        int32_t rs_res = 0;

        (void)lu_rs_update_pair(
            coordinator, backend, backend_context, slot,
            RS_MESSAGE_UPDATE_ABORT, abort_reason, old_ep, cand_ep,
            &rs_reply, &rs_res
        );
    }
    if (slot->in_use && slot->active && !slot->stopping) {
        slot->last_rs_state = RS_STATE_RUNNING;
    }

    /* Ensure candidate process is terminated and reaped cleanly without touching S_old. */
    if (!pm_common_handle_is_none(cand_proc)) {
        const struct pm_process_record *crec = NULL;

        if (
            pm_validation_resolve_record(coordinator->table, cand_proc, &crec) == PM_MODEL_OK
            && crec->state == PM_PROCESS_RUNNING
        ) {
            bool died = false;

            slot->retiring_process = cand_proc;
            err = pm_coordinator_post_signal(
                coordinator, backend, backend_context, cand_proc,
                KSIGKILL, false, &died
            );
            if (err != PM_COORDINATOR_OK) {
                return err;
            }
            (void)died;
        } else {
            pm_svc_reap_zombie_now(coordinator, cand_proc);
        }
    }

    if (old_tok != 0U && !skip_reply_old) {
        err = lu_send_deferred_reply(
            backend, backend_context, old_tok, PM_RESULT_OK,
            slot, (uint32_t)PM_LU_OUTCOME_ROLLBACK, abort_reason
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
    }
    if (admin_tok != 0U) {
        err = lu_send_deferred_reply(
            backend, backend_context, admin_tok, PM_RESULT_STATE,
            NULL, 0U, abort_reason
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
    }
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error lu_finish_retirement_reply(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct pm_live_update_state *lu = &coordinator->lu;
    struct pm_supervised_service *slot;
    uint64_t admin_tok;
    enum pm_coordinator_error err;

    if (lu->phase != PM_LU_PHASE_RETIRING_OLD) {
        return PM_COORDINATOR_OK;
    }
    slot = &coordinator->supervised[lu->slot_index];
    admin_tok = lu->admin_reply_token;
    pm_common_zero_bytes(lu, sizeof(*lu));
    err = pm_timer_rearm_kernel(coordinator, backend, backend_context);
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    if (admin_tok != 0U) {
        return lu_send_deferred_reply(
            backend, backend_context, admin_tok, PM_RESULT_OK,
            slot, (uint32_t)slot->last_update_count, 0U
        );
    }
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error lu_deliver_state_to_candidate(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t cand_reply_token,
    grant_t cand_grant,
    uint32_t cand_buf_len,
    bool inline_response,
    struct pm_coordinator_response *response,
    bool *aborted_out
)
{
    struct pm_live_update_state *lu = &coordinator->lu;

    *aborted_out = false;
    if (lu->state_len > cand_buf_len) {
        *aborted_out = true;
        if (inline_response) {
            enum pm_coordinator_error err = lu_abort_now(
                coordinator, backend, backend_context,
                PM_LU_ABORT_STATE_TOO_BIG, false, true
            );

            if (err != PM_COORDINATOR_OK) {
                return err;
            }
            return lu_reply_response(
                cand_reply_token, PM_RESULT_TOO_BIG, NULL, 0U, PM_LU_ABORT_STATE_TOO_BIG, response
            );
        }
        return lu_abort_now(
            coordinator, backend, backend_context,
            PM_LU_ABORT_STATE_TOO_BIG, false, false
        );
    }
    if (lu->state_len > 0U) {
        micros_runtime_result_t cp_st;

        if (backend->grant_copy_to == NULL) {
            return PM_COORDINATOR_ERROR_INVARIANT;
        }
        cp_st = backend->grant_copy_to(
            backend_context,
            lu->candidate_endpoint,
            cand_grant,
            0U,
            (uintptr_t)lu->state_buf,
            lu->state_len
        );
        if (cp_st != SYSCALL_ABI_OK) {
            if (!pm_svc_grant_failure_is_expected(cp_st)) {
                return PM_COORDINATOR_ERROR_INVARIANT;
            }
            *aborted_out = true;
            if (inline_response) {
                enum pm_coordinator_error err = lu_abort_now(
                    coordinator, backend, backend_context,
                    PM_LU_ABORT_GRANT, false, true
                );

                if (err != PM_COORDINATOR_OK) {
                    return err;
                }
                return lu_reply_response(
                    cand_reply_token, PM_RESULT_GRANT, NULL, 0U, PM_LU_ABORT_GRANT, response
                );
            }
            return lu_abort_now(
                coordinator, backend, backend_context,
                PM_LU_ABORT_GRANT, false, false
            );
        }
    }
    lu->phase = PM_LU_PHASE_RESTORING;
    lu->candidate_reply_token = 0U;
    lu->candidate_grant = GRANT_NONE;
    lu->candidate_buf_len = 0U;
    if (inline_response) {
        return lu_reply_response(
            cand_reply_token, PM_RESULT_OK, NULL,
            (uint32_t)lu->state_len, lu->state_version, response
        );
    }
    return lu_send_deferred_reply(
        backend, backend_context, cand_reply_token, PM_RESULT_OK,
        NULL, (uint32_t)lu->state_len, lu->state_version
    );
}

static enum pm_coordinator_error lu_handle_update_begin(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    struct pm_process_handle caller,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    char label[RS_LABEL_BUFFER_SIZE];
    char new_cmdline[PM_SERVICE_CMDLINE_MAX];
    struct rs_hw_policy hw_override;
    uint8_t label_len;
    uint8_t argc;
    uint8_t hw_flag;
    uint8_t lu_flags;
    uint16_t cmdline_len;
    bool has_hw_override;
    uint32_t timeout_ms;
    struct pm_supervised_service *slot;
    size_t slot_index;
    struct pm_process_handle cand_proc;
    uint64_t cand_pid = 0U;
    endpoint_t cand_ep = ENDPOINT_NONE;
    enum pm_result rejection = PM_RESULT_OK;
    struct ipc_message rs_reply;
    int32_t rs_res = 0;
    enum pm_coordinator_error err;
    micros_runtime_result_t cp_status;

    if (coordinator->bindings.rs == 0U) {
        return lu_reply_response(request->reply_token, PM_RESULT_STATE, NULL, 0U, 0U, response);
    }
    if (
        coordinator->shutdown_phase != PM_SHUTDOWN_PHASE_IDLE
        || coordinator->lu.phase != PM_LU_PHASE_IDLE
    ) {
        return lu_reply_response(request->reply_token, PM_RESULT_BUSY, NULL, 0U, 0U, response);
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
        return lu_reply_response(request->reply_token, PM_RESULT_GRANT, NULL, 0U, 0U, response);
    }

    label_len = coordinator->request_bytes[32];
    argc = coordinator->request_bytes[33];
    cmdline_len = (uint16_t)((uint16_t)coordinator->request_bytes[34]
        | ((uint16_t)coordinator->request_bytes[35] << 8));
    hw_flag = coordinator->request_bytes[36];
    lu_flags = coordinator->request_bytes[37];
    pm_common_zero_bytes(&hw_override, sizeof(hw_override));
    if (
        (hw_flag != 0U && hw_flag != PM_SERVICE_UP_HW_FLAG_PRESENT)
        || (lu_flags & ~PM_SERVICE_LU_FLAG_STATELESS) != 0U
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return lu_reply_response(request->reply_token, PM_RESULT_MALFORMED, NULL, 0U, 0U, response);
    }
    has_hw_override = (hw_flag == PM_SERVICE_UP_HW_FLAG_PRESENT);
    if (has_hw_override) {
        const struct pm_container_proc *cp = &coordinator->table->container[caller.slot];

        if (cp->pid_ns != 0U || cp->mnt_ns != 0U || cp->net_ns != 0U) {
            pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
            return lu_reply_response(
                request->reply_token, PM_RESULT_ACCESS, NULL, 0U, 0U, response
            );
        }
    }
    if (
        !pm_svc_label_is_valid((const char *)coordinator->request_bytes, label_len)
        || !pm_common_bytes_are_zero(&coordinator->request_bytes[label_len], 32U - label_len)
        || !pm_common_bytes_are_zero(&coordinator->request_bytes[38], 2U)
        || (uint32_t)cmdline_len + (has_hw_override ? (uint32_t)sizeof(hw_override) : 0U)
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
        return lu_reply_response(request->reply_token, PM_RESULT_MALFORMED, NULL, 0U, 0U, response);
    }
    if (has_hw_override) {
        (void)micros_runtime_memcpy(
            &hw_override,
            &coordinator->request_bytes[PM_SERVICE_UP_HEADER_SIZE + cmdline_len],
            sizeof(hw_override)
        );
    }
    pm_common_zero_bytes(label, sizeof(label));
    pm_common_zero_bytes(new_cmdline, sizeof(new_cmdline));
    (void)micros_runtime_memcpy(label, coordinator->request_bytes, label_len);
    (void)micros_runtime_memcpy(
        new_cmdline,
        &coordinator->request_bytes[PM_SERVICE_UP_HEADER_SIZE],
        cmdline_len
    );
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));

    slot = pm_svc_find_by_label(coordinator, label, label_len);
    if (slot == NULL) {
        return lu_reply_response(request->reply_token, PM_RESULT_NOT_FOUND, NULL, 0U, 0U, response);
    }
    if (slot->is_core_service) {
        return lu_reply_response(request->reply_token, PM_RESULT_ACCESS, NULL, 0U, 0U, response);
    }
    if (!pm_common_handle_is_none(slot->retiring_process)) {
        return lu_reply_response(request->reply_token, PM_RESULT_BUSY, NULL, 0U, 0U, response);
    }
    if (
        !slot->active
        || slot->stopping
        || slot->pending_reincarnate
        || slot->current_pid == 0U
        || slot->last_endpoint == 0U
        || slot->last_endpoint == ENDPOINT_NONE
    ) {
        return lu_reply_response(request->reply_token, PM_RESULT_STATE, NULL, 0U, 0U, response);
    }
    slot_index = (size_t)(slot - &coordinator->supervised[0]);

    /* Spawn candidate S_new BEFORE touching S_old or RS. */
    pm_common_zero_bytes(&cand_proc, sizeof(cand_proc));
    err = pm_svc_spawn_incarnation_ex(
        coordinator, backend, backend_context,
        new_cmdline, cmdline_len, argc, true,
        &cand_proc, &cand_pid, &cand_ep, &rejection
    );
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    if (rejection != PM_RESULT_OK) {
        return lu_reply_response(
            request->reply_token, rejection, NULL, 0U, PM_LU_ABORT_SPAWN_FAILED, response
        );
    }

    if (
        !lu_rs_update_begin(
            coordinator, backend, backend_context, slot,
            slot->last_endpoint, cand_ep, lu_flags,
            has_hw_override, &hw_override, &rs_reply, &rs_res
        )
        || rs_res != RS_RESULT_OK
    ) {
        bool died = false;

        slot->retiring_process = cand_proc;
        err = pm_coordinator_post_signal(
            coordinator, backend, backend_context, cand_proc,
            KSIGKILL, false, &died
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        (void)died;
        return lu_reply_response(
            request->reply_token,
            rs_res == RS_RESULT_MALFORMED ? PM_RESULT_MALFORMED : PM_RESULT_STATE,
            NULL,
            0U,
            PM_LU_ABORT_RS_BACKEND,
            response
        );
    }

    timeout_ms = request->time_arg0 != 0U
        ? request->time_arg0
        : PM_SERVICE_LU_TIMEOUT_DEFAULT_MS;
    {
        struct pm_live_update_state *lu = &coordinator->lu;
        uint64_t now_ns = lu_read_mono_ns(backend, backend_context);
        uint64_t span_ns = (uint64_t)timeout_ms * UINT64_C(1000000);

        pm_common_zero_bytes(lu, sizeof(*lu));
        lu->phase = PM_LU_PHASE_SPAWNING;
        lu->slot_index = (uint8_t)slot_index;
        lu->new_argc = argc;
        lu->lu_flags = lu_flags;
        lu->new_cmdline_len = cmdline_len;
        (void)micros_runtime_memcpy(lu->new_cmdline, new_cmdline, cmdline_len);
        if (has_hw_override) {
            lu->new_has_hw_policy = true;
            pm_common_copy_bytes(&lu->new_hw_policy, &hw_override, sizeof(lu->new_hw_policy));
        } else {
            lu->new_has_hw_policy = slot->has_hw_policy;
            pm_common_copy_bytes(&lu->new_hw_policy, &slot->hw_policy, sizeof(lu->new_hw_policy));
        }
        lu->rs_began = true;
        lu->admin_process = caller;
        lu->admin_reply_token = request->reply_token;
        lu->old_process = slot->current_process;
        lu->old_endpoint = slot->last_endpoint;
        lu->candidate_process = cand_proc;
        lu->candidate_pid = cand_pid;
        lu->candidate_endpoint = cand_ep;
        lu->candidate_grant = GRANT_NONE;
        if (backend->clock_read != NULL && backend->timer_arm != NULL) {
            lu->deadline_ns = UINT64_MAX - now_ns < span_ns ? UINT64_MAX : now_ns + span_ns;
            if (lu->deadline_ns == 0U) {
                lu->deadline_ns = 1U;
            }
            err = pm_timer_arm_kernel(coordinator, backend, backend_context);
            if (err != PM_COORDINATOR_OK) {
                return err;
            }
        }
        slot->last_rs_state = RS_STATE_UPDATING;
    }
    pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SERVICE_PENDING, response);
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error lu_handle_await(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    struct pm_process_handle caller,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    struct pm_live_update_state *lu = &coordinator->lu;
    struct pm_supervised_service *slot;

    if (
        lu->phase != PM_LU_PHASE_SPAWNING
        && !(lu->phase == PM_LU_PHASE_QUIESCING && lu->old_handed_off)
    ) {
        return lu_reply_response(request->reply_token, PM_RESULT_STATE, NULL, 0U, 0U, response);
    }
    if (!pm_common_handles_equal(caller, lu->candidate_process)) {
        return lu_reply_response(request->reply_token, PM_RESULT_ACCESS, NULL, 0U, 0U, response);
    }
    if (lu->candidate_reply_token != 0U) {
        return lu_reply_response(request->reply_token, PM_RESULT_STATE, NULL, 0U, 0U, response);
    }
    slot = &coordinator->supervised[lu->slot_index];

    if ((lu->lu_flags & PM_SERVICE_LU_FLAG_STATELESS) != 0U) {
        struct ipc_message rs_reply;
        int32_t rs_res = 0;

        if (
            !lu_rs_update_pair(
                coordinator, backend, backend_context, slot,
                RS_MESSAGE_UPDATE_TRANSFER, 0U, lu->old_endpoint, lu->candidate_endpoint,
                &rs_reply, &rs_res
            )
            || rs_res != RS_RESULT_OK
        ) {
            enum pm_coordinator_error err = lu_abort_now(
                coordinator, backend, backend_context,
                PM_LU_ABORT_RS_BACKEND, false, true
            );

            if (err != PM_COORDINATOR_OK) {
                return err;
            }
            return lu_reply_response(
                request->reply_token, PM_RESULT_OK, NULL,
                (uint32_t)PM_LU_OUTCOME_ROLLBACK, PM_LU_ABORT_RS_BACKEND, response
            );
        }
        lu->phase = PM_LU_PHASE_RESTORING;
        return lu_reply_response(request->reply_token, PM_RESULT_OK, NULL, 0U, 0U, response);
    }

    if (lu->old_handed_off) {
        bool aborted = false;

        return lu_deliver_state_to_candidate(
            coordinator, backend, backend_context,
            request->reply_token, request->grant, request->request_size,
            true, response, &aborted
        );
    }

    lu->candidate_reply_token = request->reply_token;
    lu->candidate_grant = request->grant;
    lu->candidate_buf_len = request->request_size;
    lu->phase = PM_LU_PHASE_QUIESCING;
    if (!lu->old_signaled) {
        const struct pm_process_record *old_rec = NULL;

        lu->old_signaled = true;
        /* Only deliver SIGUSR2 if S_old explicitly caught it (sef_lu_init);
         * never kill a non-SEF service with default-fatal SIGUSR2. */
        if (
            pm_validation_resolve_record(coordinator->table, lu->old_process, &old_rec)
                == PM_MODEL_OK
            && old_rec->state == PM_PROCESS_RUNNING
            && (old_rec->signals.caught & SIGNAL_BIT(KSIGUSR2)) != 0U
        ) {
            bool died = false;
            enum pm_coordinator_error err = pm_coordinator_post_signal(
                coordinator, backend, backend_context, lu->old_process,
                KSIGUSR2, false, &died
            );

            if (err != PM_COORDINATOR_OK) {
                return err;
            }
            (void)died;
        }
    }
    pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SERVICE_PENDING, response);
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error lu_handle_handoff(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    struct pm_process_handle caller,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    struct pm_live_update_state *lu = &coordinator->lu;
    struct pm_supervised_service *slot;
    struct ipc_message rs_reply;
    int32_t rs_res = 0;

    if (
        (lu->phase != PM_LU_PHASE_SPAWNING && lu->phase != PM_LU_PHASE_QUIESCING)
        || lu->old_handed_off
        || (lu->lu_flags & PM_SERVICE_LU_FLAG_STATELESS) != 0U
    ) {
        return lu_reply_response(request->reply_token, PM_RESULT_STATE, NULL, 0U, 0U, response);
    }
    if (!pm_common_handles_equal(caller, lu->old_process)) {
        return lu_reply_response(request->reply_token, PM_RESULT_ACCESS, NULL, 0U, 0U, response);
    }
    slot = &coordinator->supervised[lu->slot_index];

    if (request->request_size > 0U) {
        micros_runtime_result_t cp_st = backend->grant_copy_from(
            backend_context,
            request->source,
            request->grant,
            0U,
            (uintptr_t)lu->state_buf,
            request->request_size
        );

        if (cp_st != SYSCALL_ABI_OK) {
            enum pm_coordinator_error err;

            if (!pm_svc_grant_failure_is_expected(cp_st)) {
                return PM_COORDINATOR_ERROR_INVARIANT;
            }
            err = lu_abort_now(
                coordinator, backend, backend_context, PM_LU_ABORT_GRANT, true, false
            );
            if (err != PM_COORDINATOR_OK) {
                return err;
            }
            return lu_reply_response(
                request->reply_token, PM_RESULT_GRANT, NULL, 0U, PM_LU_ABORT_GRANT, response
            );
        }
    }

    if (
        !lu_rs_update_pair(
            coordinator, backend, backend_context, slot,
            RS_MESSAGE_UPDATE_TRANSFER, 0U, lu->old_endpoint, lu->candidate_endpoint,
            &rs_reply, &rs_res
        )
        || rs_res != RS_RESULT_OK
    ) {
        enum pm_coordinator_error err = lu_abort_now(
            coordinator, backend, backend_context, PM_LU_ABORT_RS_BACKEND, true, false
        );

        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        return lu_reply_response(
            request->reply_token, PM_RESULT_OK, slot,
            (uint32_t)PM_LU_OUTCOME_ROLLBACK, PM_LU_ABORT_RS_BACKEND, response
        );
    }

    lu->old_handed_off = true;
    lu->old_reply_token = request->reply_token;
    lu->state_len = (uint16_t)request->request_size;
    lu->state_version = request->time_arg0;

    if (lu->candidate_reply_token != 0U) {
        bool aborted = false;
        enum pm_coordinator_error err = lu_deliver_state_to_candidate(
            coordinator, backend, backend_context,
            lu->candidate_reply_token, lu->candidate_grant, lu->candidate_buf_len,
            false, NULL, &aborted
        );

        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        if (aborted) {
            /* lu_abort_now already replied ROLLBACK to old_reply_token. */
            pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SERVICE_PENDING, response);
            return PM_COORDINATOR_OK;
        }
    } else {
        lu->phase = PM_LU_PHASE_QUIESCING;
    }

    pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SERVICE_PENDING, response);
    return PM_COORDINATOR_OK;
}

static enum pm_coordinator_error lu_handle_refuse(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    struct pm_process_handle caller,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    struct pm_live_update_state *lu = &coordinator->lu;
    struct pm_supervised_service *slot;
    enum pm_coordinator_error err;

    if (
        (lu->phase != PM_LU_PHASE_SPAWNING && lu->phase != PM_LU_PHASE_QUIESCING)
        || lu->old_handed_off
    ) {
        return lu_reply_response(request->reply_token, PM_RESULT_STATE, NULL, 0U, 0U, response);
    }
    if (!pm_common_handles_equal(caller, lu->old_process)) {
        return lu_reply_response(request->reply_token, PM_RESULT_ACCESS, NULL, 0U, 0U, response);
    }
    slot = &coordinator->supervised[lu->slot_index];
    err = lu_abort_now(
        coordinator, backend, backend_context, PM_LU_ABORT_REFUSED, true, false
    );
    if (err != PM_COORDINATOR_OK) {
        return err;
    }
    return lu_reply_response(
        request->reply_token, PM_RESULT_OK, slot,
        (uint32_t)PM_LU_OUTCOME_ROLLBACK, request->time_arg0, response
    );
}

static enum pm_coordinator_error lu_handle_commit(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    struct pm_process_handle caller,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    struct pm_live_update_state *lu = &coordinator->lu;
    struct pm_supervised_service *slot;
    struct ipc_message rs_reply;
    int32_t rs_res = 0;
    enum pm_coordinator_error err;

    if (lu->phase != PM_LU_PHASE_RESTORING) {
        return lu_reply_response(request->reply_token, PM_RESULT_STATE, NULL, 0U, 0U, response);
    }
    if (!pm_common_handles_equal(caller, lu->candidate_process)) {
        return lu_reply_response(request->reply_token, PM_RESULT_ACCESS, NULL, 0U, 0U, response);
    }
    slot = &coordinator->supervised[lu->slot_index];

    if (request->time_arg0 == 0U) {
        err = lu_send_deferred_reply(
            backend, backend_context, request->reply_token, PM_RESULT_OK,
            NULL, (uint32_t)PM_LU_OUTCOME_ROLLBACK, PM_LU_ABORT_REJECTED
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        err = lu_abort_now(
            coordinator, backend, backend_context, PM_LU_ABORT_REJECTED, false, true
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SERVICE_PENDING, response);
        return PM_COORDINATOR_OK;
    }

    if (
        !lu_rs_update_pair(
            coordinator, backend, backend_context, slot,
            RS_MESSAGE_UPDATE_COMMIT, 0U, lu->old_endpoint, lu->candidate_endpoint,
            &rs_reply, &rs_res
        )
        || rs_res != RS_RESULT_OK
    ) {
        err = lu_send_deferred_reply(
            backend, backend_context, request->reply_token, PM_RESULT_OK,
            NULL, (uint32_t)PM_LU_OUTCOME_ROLLBACK, PM_LU_ABORT_RS_BACKEND
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        err = lu_abort_now(
            coordinator, backend, backend_context, PM_LU_ABORT_RS_BACKEND, false, true
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SERVICE_PENDING, response);
        return PM_COORDINATOR_OK;
    }

    /* Commit succeeded in RS: rotate PM supervised slot atomically to S_new. */
    slot->argc = lu->new_argc;
    slot->cmdline_len = lu->new_cmdline_len;
    pm_common_zero_bytes(slot->cmdline, sizeof(slot->cmdline));
    (void)micros_runtime_memcpy(slot->cmdline, lu->new_cmdline, lu->new_cmdline_len);
    slot->has_hw_policy = lu->new_has_hw_policy;
    pm_common_copy_bytes(&slot->hw_policy, &lu->new_hw_policy, sizeof(slot->hw_policy));
    slot->retiring_process = lu->old_process;
    slot->current_process = lu->candidate_process;
    slot->current_pid = lu->candidate_pid;
    slot->last_endpoint = lu->candidate_endpoint;
    slot->last_rs_state = rs_reply.payload[12];
    slot->last_restart_count = rs_reply.payload[14];
    slot->last_instance_id = lu_read_u32_le(&rs_reply.payload[20]);
    slot->last_update_count = (uint16_t)lu_read_u32_le(&rs_reply.payload[36]);

    /* Wake S_new immediately so it enters its live service loop with zero gap. */
    err = lu_send_deferred_reply(
        backend, backend_context, request->reply_token, PM_RESULT_OK,
        slot, (uint32_t)PM_LU_OUTCOME_COMMITTED, 0U
    );
    if (err != PM_COORDINATOR_OK) {
        return err;
    }

    {
        uint64_t old_tok = lu->old_reply_token;
        struct pm_process_handle old_proc = lu->old_process;
        bool stateless = (lu->lu_flags & PM_SERVICE_LU_FLAG_STATELESS) != 0U;

        lu->old_reply_token = 0U;
        lu->rs_began = false;
        lu->candidate_reply_token = 0U;
        lu->candidate_grant = GRANT_NONE;
        lu->phase = PM_LU_PHASE_RETIRING_OLD;
        lu->deadline_ns = 0U;

        if (old_tok != 0U) {
            err = lu_send_deferred_reply(
                backend, backend_context, old_tok, PM_RESULT_OK,
                slot, (uint32_t)PM_LU_OUTCOME_COMMITTED, 0U
            );
            if (err != PM_COORDINATOR_OK) {
                return err;
            }
        } else if (stateless && !pm_common_handle_is_none(old_proc)) {
            bool died = false;

            err = pm_coordinator_post_signal(
                coordinator, backend, backend_context, old_proc,
                KSIGKILL, false, &died
            );
            if (err != PM_COORDINATOR_OK) {
                return err;
            }
            (void)died;
        }
    }

    /* If S_old already exited synchronously, finish admin reply now; else wait cleanly. */
    if (
        pm_common_handle_is_none(slot->retiring_process)
        || lu->pending_retire_complete
    ) {
        err = lu_finish_retirement_reply(coordinator, backend, backend_context);
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
    } else if (backend->clock_read != NULL && backend->timer_arm != NULL) {
        uint64_t now_ns = lu_read_mono_ns(backend, backend_context);

        lu->deadline_ns = UINT64_MAX - now_ns < PM_LU_RETIRE_GRACE_NS
            ? UINT64_MAX : now_ns + PM_LU_RETIRE_GRACE_NS;
        if (lu->deadline_ns == 0U) {
            lu->deadline_ns = 1U;
        }
        err = pm_timer_arm_kernel(coordinator, backend, backend_context);
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
    }
    pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SERVICE_PENDING, response);
    return PM_COORDINATOR_OK;
}

enum pm_coordinator_error pm_lu_handle_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    struct pm_process_handle caller,
    const struct pm_request *request,
    struct pm_coordinator_response *response
)
{
    switch (request->flags) {
    case PM_SERVICE_OP_UPDATE:
        return lu_handle_update_begin(
            coordinator, backend, backend_context, caller, request, response
        );
    case PM_SERVICE_OP_LU_AWAIT:
        return lu_handle_await(
            coordinator, backend, backend_context, caller, request, response
        );
    case PM_SERVICE_OP_LU_HANDOFF:
        return lu_handle_handoff(
            coordinator, backend, backend_context, caller, request, response
        );
    case PM_SERVICE_OP_LU_REFUSE:
        return lu_handle_refuse(
            coordinator, backend, backend_context, caller, request, response
        );
    case PM_SERVICE_OP_LU_COMMIT:
        return lu_handle_commit(
            coordinator, backend, backend_context, caller, request, response
        );
    default:
        return lu_reply_response(request->reply_token, PM_RESULT_MALFORMED, NULL, 0U, 0U, response);
    }
}

bool pm_lu_on_process_exit(
    struct pm_coordinator *coordinator,
    struct pm_process_handle exited_process,
    endpoint_t exited_endpoint
)
{
    struct pm_live_update_state *lu = &coordinator->lu;

    (void)exited_endpoint;

    /* 1. Silent retirement of a superseded S_old or aborted S_new. */
    for (size_t i = 0U; i < PM_SUPERVISED_CAPACITY; ++i) {
        struct pm_supervised_service *s = &coordinator->supervised[i];

        if (
            s->in_use
            && !pm_common_handle_is_none(s->retiring_process)
            && pm_common_handles_equal(s->retiring_process, exited_process)
        ) {
            pm_svc_reap_zombie_now(coordinator, exited_process);
            pm_common_zero_bytes(&s->retiring_process, sizeof(s->retiring_process));
            if (lu->phase == PM_LU_PHASE_RETIRING_OLD && lu->slot_index == (uint8_t)i) {
                lu->pending_retire_complete = true;
                coordinator->pending_reincarnate = true;
            }
            return true;
        }
    }

    if (lu->phase == PM_LU_PHASE_IDLE) {
        return false;
    }

    /* 2. Admin caller died while waiting: clear reply token so no dangling reply is sent. */
    if (
        !pm_common_handle_is_none(lu->admin_process)
        && pm_common_handles_equal(lu->admin_process, exited_process)
    ) {
        lu->admin_reply_token = 0U;
        pm_common_zero_bytes(&lu->admin_process, sizeof(lu->admin_process));
        return false;
    }

    /* 3. Candidate S_new crashed/exited before commit -> schedule automatic rollback. */
    if (
        lu->phase != PM_LU_PHASE_RETIRING_OLD
        && !pm_common_handle_is_none(lu->candidate_process)
        && pm_common_handles_equal(lu->candidate_process, exited_process)
    ) {
        pm_svc_reap_zombie_now(coordinator, exited_process);
        pm_common_zero_bytes(&lu->candidate_process, sizeof(lu->candidate_process));
        lu->candidate_reply_token = 0U;
        lu->candidate_grant = GRANT_NONE;
        lu->pending_abort = true;
        lu->pending_abort_reason = PM_LU_ABORT_CANDIDATE_DIED;
        coordinator->pending_reincarnate = true;
        return true;
    }

    /* 4. Live S_old died unexpectedly mid-update -> abort LU and let RS crash recovery run. */
    if (
        lu->phase != PM_LU_PHASE_RETIRING_OLD
        && !pm_common_handle_is_none(lu->old_process)
        && pm_common_handles_equal(lu->old_process, exited_process)
    ) {
        lu->old_reply_token = 0U;
        pm_common_zero_bytes(&lu->old_process, sizeof(lu->old_process));
        lu->pending_abort = true;
        lu->pending_abort_reason = PM_LU_ABORT_OLD_DIED;
        coordinator->pending_reincarnate = true;
        return false;
    }

    return false;
}

enum pm_coordinator_error pm_lu_drain_pending(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct pm_live_update_state *lu = &coordinator->lu;

    if (lu->phase == PM_LU_PHASE_IDLE) {
        return PM_COORDINATOR_OK;
    }
    if (lu->pending_retire_complete) {
        lu->pending_retire_complete = false;
        return lu_finish_retirement_reply(coordinator, backend, backend_context);
    }
    if (lu->pending_abort) {
        uint32_t reason = lu->pending_abort_reason;

        lu->pending_abort = false;
        lu->pending_abort_reason = 0U;
        return lu_abort_now(coordinator, backend, backend_context, reason, false, false);
    }
    return PM_COORDINATOR_OK;
}

enum pm_coordinator_error pm_lu_on_timer_tick(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t mono_ns
)
{
    struct pm_live_update_state *lu = &coordinator->lu;

    if (lu->phase == PM_LU_PHASE_IDLE || lu->deadline_ns == 0U || mono_ns < lu->deadline_ns) {
        return PM_COORDINATOR_OK;
    }
    if (lu->phase == PM_LU_PHASE_RETIRING_OLD) {
        struct pm_supervised_service *slot = &coordinator->supervised[lu->slot_index];

        if (!pm_common_handle_is_none(slot->retiring_process)) {
            const struct pm_process_record *orec = NULL;

            if (
                pm_validation_resolve_record(
                    coordinator->table, slot->retiring_process, &orec
                ) == PM_MODEL_OK
                && orec->state == PM_PROCESS_RUNNING
            ) {
                bool died = false;
                enum pm_coordinator_error err = pm_coordinator_post_signal(
                    coordinator, backend, backend_context, slot->retiring_process,
                    KSIGKILL, false, &died
                );

                if (err != PM_COORDINATOR_OK) {
                    return err;
                }
                (void)died;
            }
        }
        return lu_finish_retirement_reply(coordinator, backend, backend_context);
    }
    return lu_abort_now(coordinator, backend, backend_context, PM_LU_ABORT_TIMEOUT, false, false);
}

void pm_lu_on_shutdown(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct pm_live_update_state *lu = &coordinator->lu;

    if (lu->phase == PM_LU_PHASE_IDLE) {
        return;
    }
    if (lu->phase == PM_LU_PHASE_RETIRING_OLD) {
        (void)lu_finish_retirement_reply(coordinator, backend, backend_context);
        return;
    }
    (void)lu_abort_now(coordinator, backend, backend_context, PM_LU_ABORT_SHUTDOWN, false, false);
}
