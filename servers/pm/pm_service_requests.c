#include "servers/pm/pm_service_internal.h"
#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

#ifndef MICROS_VM_SCRATCH_PREEMPTION_TEST
static enum micros_pm_result process_list_protocol_result(
    const struct pm_service_context *context,
    const struct micros_ipc_message *message,
    struct micros_pm_request *request
)
{
    struct micros_pm_process_handle caller;
    uint64_t caller_pid;
    enum micros_pm_protocol_status status =
        micros_pm_decode_request(message, request);
    enum micros_pm_model_error error;

    switch (status) {
    case MICROS_PM_PROTOCOL_BAD_TYPE:
        return MICROS_PM_RESULT_BAD_TYPE;
    case MICROS_PM_PROTOCOL_BAD_VERSION:
        return MICROS_PM_RESULT_BAD_VERSION;
    case MICROS_PM_PROTOCOL_MALFORMED:
        return MICROS_PM_RESULT_MALFORMED;
    case MICROS_PM_PROTOCOL_INVARIANT:
        __builtin_trap();
    case MICROS_PM_PROTOCOL_OK:
        break;
    }
    error = micros_pm_find_running_by_endpoint(
        &context->process_table,
        request->source,
        &caller,
        &caller_pid
    );
    if (error == MICROS_PM_MODEL_ERROR_STALE) {
        return MICROS_PM_RESULT_CALLER;
    }
    if (error != MICROS_PM_MODEL_OK) {
        __builtin_trap();
    }
    (void)caller;
    (void)caller_pid;
    return MICROS_PM_RESULT_OK;
}

static bool process_list_grant_failure_is_expected(
    micros_runtime_result_t status
)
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

static struct micros_kernel_system_snapshot pm_kernel_snapshot_scratch;

enum micros_pm_coordinator_response_kind
pm_service_serve_process_list(
    struct pm_service_context *context,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
)
{
    struct micros_pm_request decoded;
    enum micros_pm_result result;
    enum micros_pm_model_error error;
    micros_runtime_result_t status;
    uint32_t record_count = 0;

    if (
        context == NULL
        || backend == NULL
        || backend->grant_copy_to == NULL
        || request == NULL
        || reply == NULL
        || request->type != MICROS_PM_MESSAGE_PROCESS_LIST
    ) {
        __builtin_trap();
    }
    pm_common_zero_bytes(
        context->process_snapshot_page,
        sizeof(context->process_snapshot_page)
    );
    result = process_list_protocol_result(
        context,
        request,
        &decoded
    );
    if (result == MICROS_PM_RESULT_OK) {
        if ((decoded.flags & MICROS_PM_PROCESS_LIST_FLAG_SYSTEM) != 0) {
            if (backend->system_snapshot == NULL) {
                result = MICROS_PM_RESULT_STATE;
            } else {
                pm_common_zero_bytes(
                    &pm_kernel_snapshot_scratch, sizeof(pm_kernel_snapshot_scratch)
                );
                status = backend->system_snapshot(backend_context, &pm_kernel_snapshot_scratch);
                if (status != MICROS_SYSCALL_ABI_OK) {
                    result = MICROS_PM_RESULT_STATE;
                } else {
                    struct micros_pm_process_handle viewer;
                    uint64_t viewer_pid = 0;
                    uint16_t viewer_slot = UINT16_MAX;

                    if (micros_pm_find_running_by_endpoint(
                            &context->process_table, decoded.source, &viewer, &viewer_pid
                        ) == MICROS_PM_MODEL_OK) {
                        viewer_slot = viewer.slot;
                    }
                    error = micros_pm_system_snapshot_build_for_caller(
                        &context->process_table,
                        viewer_slot,
                        &pm_kernel_snapshot_scratch,
                        context->process_snapshot_page,
                        &record_count
                    );
                    if (error == MICROS_PM_MODEL_ERROR_STATE) {
                        result = MICROS_PM_RESULT_STATE;
                        record_count = 0;
                    } else if (error != MICROS_PM_MODEL_OK) {
                        __builtin_trap();
                    }
                }
                pm_common_zero_bytes(
                    &pm_kernel_snapshot_scratch, sizeof(pm_kernel_snapshot_scratch)
                );
            }
        } else {
            struct micros_pm_process_handle viewer;
            uint64_t viewer_pid = 0;
            uint16_t viewer_slot = UINT16_MAX;

            if (micros_pm_find_running_by_endpoint(
                    &context->process_table, decoded.source, &viewer, &viewer_pid
                ) == MICROS_PM_MODEL_OK) {
                viewer_slot = viewer.slot;
            }
            error = micros_pm_process_snapshot_build_for_caller(
                &context->process_table,
                viewer_slot,
                context->process_snapshot_page,
                &record_count
            );
            if (error == MICROS_PM_MODEL_ERROR_STATE) {
                result = MICROS_PM_RESULT_STATE;
                record_count = 0;
            } else if (error != MICROS_PM_MODEL_OK) {
                __builtin_trap();
            }
        }
    }
    if (result == MICROS_PM_RESULT_OK) {
        status = backend->grant_copy_to(
            backend_context,
            decoded.source,
            decoded.grant,
            0,
            (uintptr_t)context->process_snapshot_page,
            sizeof(context->process_snapshot_page)
        );
        if (status != MICROS_SYSCALL_ABI_OK) {
            if (!process_list_grant_failure_is_expected(status)) {
                __builtin_trap();
            }
            result = MICROS_PM_RESULT_GRANT;
            record_count = 0;
        }
    }
    if (
        micros_pm_build_process_list_result(
            result,
            record_count,
            reply
        ) != MICROS_PM_MODEL_OK
    ) {
        __builtin_trap();
    }
    pm_common_zero_bytes(
        context->process_snapshot_page,
        sizeof(context->process_snapshot_page)
    );
    return MICROS_PM_COORDINATOR_RESPONSE_REPLY;
}

static uint64_t pm_runtime_feature_flags(const struct pm_service_context *context)
{
    uint64_t flags = 0U;

    if (context == NULL) {
        return 0U;
    }
    if (context->coordinator.bindings.net != 0U) {
        bool net_live = true;

        for (size_t i = 0U; i < MICROS_PM_SUPERVISED_CAPACITY; ++i) {
            const struct micros_pm_supervised_service *s =
                &context->coordinator.supervised[i];

            if (
                s->in_use
                && s->is_core_service
                && s->label_length == 3U
                && s->label[0] == 'n'
                && s->label[1] == 'e'
                && s->label[2] == 't'
            ) {
                net_live = s->active && s->last_endpoint != 0U;
                break;
            }
        }
        if (net_live) {
            flags |= MICROS_RUNTIME_FEATURE_NET_IPV6
                | MICROS_RUNTIME_FEATURE_NET_RAW_SOCKETS;
        }
    }
    return flags;
}

enum micros_pm_coordinator_response_kind
pm_service_serve_load_info(
    struct pm_service_context *context,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
)
{
    struct micros_pm_request decoded;
    struct micros_load_info info;
    enum micros_pm_result result;
    micros_runtime_result_t status;

    if (
        context == NULL
        || backend == NULL
        || backend->grant_copy_to == NULL
        || request == NULL
        || reply == NULL
        || request->type != MICROS_PM_MESSAGE_LOAD_INFO
    ) {
        __builtin_trap();
    }
    pm_common_zero_bytes(&info, sizeof(info));
    result = process_list_protocol_result(context, request, &decoded);
    if (result == MICROS_PM_RESULT_OK) {
        if (backend->query_load == NULL) {
            result = MICROS_PM_RESULT_STATE;
        } else {
            struct micros_load_info full_info;

            pm_common_zero_bytes(&full_info, sizeof(full_info));
            status = backend->query_load(backend_context, &full_info);
            if (status != MICROS_SYSCALL_ABI_OK) {
                result = MICROS_PM_RESULT_STATE;
            } else if ((decoded.flags & MICROS_PM_LOAD_INFO_FLAG_SYSCONF) != 0U) {
                info.version = full_info.version;
                info.size = full_info.size;
                info.fixed_scale = full_info.fixed_scale;
                info.history_capacity = full_info.history_capacity;
                info.online_harts = full_info.online_harts;
                info.runtime_features = pm_runtime_feature_flags(context);
            } else {
                info = full_info;
                info.runtime_features = pm_runtime_feature_flags(context);
            }
        }
    }
    if (result == MICROS_PM_RESULT_OK) {
        status = backend->grant_copy_to(
            backend_context,
            decoded.source,
            decoded.grant,
            0,
            (uintptr_t)&info,
            sizeof(info)
        );
        if (status != MICROS_SYSCALL_ABI_OK) {
            if (!process_list_grant_failure_is_expected(status)) {
                __builtin_trap();
            }
            result = MICROS_PM_RESULT_GRANT;
        }
    }
    if (
        micros_pm_build_result(
            MICROS_PM_MESSAGE_LOAD_INFO, result, 0, MICROS_PM_EXIT_NONE, 0, reply
        ) != MICROS_PM_MODEL_OK
    ) {
        __builtin_trap();
    }
    return MICROS_PM_COORDINATOR_RESPONSE_REPLY;
}

static enum micros_pm_result protocol_result(
    const struct pm_service_context *context,
    const struct micros_ipc_message *message
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    uint64_t caller_pid;
    enum micros_pm_protocol_status status =
        micros_pm_decode_request(message, &request);
    enum micros_pm_model_error error;

    switch (status) {
    case MICROS_PM_PROTOCOL_BAD_TYPE:
        return MICROS_PM_RESULT_BAD_TYPE;
    case MICROS_PM_PROTOCOL_BAD_VERSION:
        return MICROS_PM_RESULT_BAD_VERSION;
    case MICROS_PM_PROTOCOL_MALFORMED:
        return MICROS_PM_RESULT_MALFORMED;
    case MICROS_PM_PROTOCOL_INVARIANT:
        __builtin_trap();
    case MICROS_PM_PROTOCOL_OK:
        break;
    }
    error = micros_pm_find_running_by_endpoint(
        &context->process_table,
        request.source,
        &caller,
        &caller_pid
    );
    if (error == MICROS_PM_MODEL_ERROR_STALE) {
        return MICROS_PM_RESULT_CALLER;
    }
    if (error != MICROS_PM_MODEL_OK) {
        __builtin_trap();
    }
    (void)caller;
    (void)caller_pid;
    __builtin_trap();
}

static enum micros_pm_coordinator_response_kind serve_coordinator_request(
    struct pm_service_context *context, const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
)
{
    const struct micros_pm_coordinator_backend *backend = pm_service_backend_get();
    struct micros_pm_coordinator_response response;
    enum micros_pm_coordinator_error error;

    switch (request->type) {
    case MICROS_PM_MESSAGE_EXIT:
        error = micros_pm_coordinator_exit_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_WAIT:
        error = micros_pm_coordinator_wait_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_EXEC:
        error = micros_pm_coordinator_exec_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_FORK:
        error = micros_pm_coordinator_fork_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_KILL:
    case MICROS_PM_MESSAGE_SIGACTION:
    case MICROS_PM_MESSAGE_SIGPROCMASK:
    case MICROS_PM_MESSAGE_SIGSUSPEND:
    case MICROS_PM_MESSAGE_SIGRETURN:
    case MICROS_PM_MESSAGE_SIGQUEUE:
    case MICROS_PM_MESSAGE_SIGTIMEDWAIT:
        error = micros_pm_coordinator_signal_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_SETPGID:
    case MICROS_PM_MESSAGE_GETPGID:
    case MICROS_PM_MESSAGE_SETSID:
    case MICROS_PM_MESSAGE_GETSID:
    case MICROS_PM_MESSAGE_TCGETPGRP:
    case MICROS_PM_MESSAGE_TCSETPGRP:
    case MICROS_PM_MESSAGE_TIOCSCTTY:
        error = micros_pm_coordinator_job_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_GETCRED:
    case MICROS_PM_MESSAGE_SETUID:
    case MICROS_PM_MESSAGE_SETGID:
    case MICROS_PM_MESSAGE_GROUPS:
        error = micros_pm_coordinator_cred_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_CLOCK:
    case MICROS_PM_MESSAGE_NANOSLEEP:
    case MICROS_PM_MESSAGE_ITIMER:
    case MICROS_PM_MESSAGE_TIMER:
        error = micros_pm_coordinator_timer_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_GETRUSAGE:
        error = micros_pm_coordinator_rusage_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_RLIMIT:
        error = micros_pm_coordinator_rlimit_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_PRIORITY:
        error = micros_pm_coordinator_priority_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_AFFINITY:
        error = micros_pm_coordinator_affinity_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_PTRACE:
        error = micros_pm_coordinator_ptrace_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_SHUTDOWN:
        error = micros_pm_coordinator_shutdown_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_SERVICE:
        error = micros_pm_coordinator_service_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_SANDBOX:
        error = micros_pm_coordinator_sandbox_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    case MICROS_PM_MESSAGE_CONTAINER:
        error = micros_pm_coordinator_container_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    default:
        error = micros_pm_coordinator_spawn_request(
            &context->coordinator, backend, context, request, &response
        );
        break;
    }
    if (error != MICROS_PM_COORDINATOR_OK) {
        __builtin_trap();
    }
    if (response.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY) {
        *reply = response.message;
    }
    return response.kind;
}

enum micros_pm_coordinator_response_kind pm_service_serve_request(
    struct pm_service_context *context,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
)
{
    const struct micros_pm_coordinator_backend *backend =
        pm_service_backend_get();
    enum micros_pm_result result;
    enum micros_pm_coordinator_response_kind kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;

#ifdef MICROS_PM_SERVICE_TEST
    if (!pm_service_matches_initial_table(&context->process_table)) {
        __builtin_trap();
    }
#endif
    if (context->coordinator_mode == PM_SERVICE_COORDINATOR_READY) {
        struct micros_pm_process_handle caller;
        uint64_t caller_pid = 0;

        if (
            micros_pm_find_running_by_endpoint(
                &context->process_table, request->source, &caller, &caller_pid
            ) == MICROS_PM_MODEL_OK
            && context->process_table.records[caller.slot].signals.deferred_kill_signal != 0
        ) {
            uint32_t sig = context->process_table.records[caller.slot].signals.deferred_kill_signal;
            bool still_deferred = false;
            enum micros_pm_coordinator_error kill_err;

            context->process_table.records[caller.slot].signals.deferred_kill_signal = 0;
            kill_err = pm_coordinator_kill_process(
                &context->coordinator, backend, context, caller, sig, &still_deferred
            );
            if (kill_err != MICROS_PM_COORDINATOR_OK || still_deferred) {
                __builtin_trap();
            }
            if (
                pm_service_drain_pending_restarts(&context->coordinator, backend, context)
                    != MICROS_PM_COORDINATOR_OK
            ) {
                __builtin_trap();
            }
            return MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED;
        }
        {
            struct micros_pm_coordinator_response sb_response;
            bool sandbox_blocked = false;

            if (pm_sandbox_enforce_request(
                    &context->coordinator, backend, context, request, &sb_response, &sandbox_blocked
                ) != MICROS_PM_COORDINATOR_OK) {
                __builtin_trap();
            }
            if (sandbox_blocked) {
                if (sb_response.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY) {
                    *reply = sb_response.message;
                }
                if (pm_service_drain_pending_restarts(&context->coordinator, backend, context)
                    != MICROS_PM_COORDINATOR_OK) {
                    __builtin_trap();
                }
                return sb_response.kind;
            }
        }
    }
    if (request->type == MICROS_PM_MESSAGE_PROCESS_LIST) {
        if (
            context->coordinator_mode != PM_SERVICE_COORDINATOR_STATIC_ONLY
            && context->coordinator_mode != PM_SERVICE_COORDINATOR_READY
        ) {
            __builtin_trap();
        }
        kind = pm_service_serve_process_list(
            context,
            backend,
            context,
            request,
            reply
        );
    } else if (request->type == MICROS_PM_MESSAGE_LOAD_INFO) {
        if (
            context->coordinator_mode != PM_SERVICE_COORDINATOR_STATIC_ONLY
            && context->coordinator_mode != PM_SERVICE_COORDINATOR_READY
        ) {
            __builtin_trap();
        }
        kind = pm_service_serve_load_info(
            context,
            backend,
            context,
            request,
            reply
        );
    } else {
        switch (context->coordinator_mode) {
        case PM_SERVICE_COORDINATOR_STATIC_ONLY:
            result = protocol_result(context, request);
            if (micros_pm_build_result(
                request->type, result, 0, MICROS_PM_EXIT_NONE, 0, reply
            ) != MICROS_PM_MODEL_OK) {
                __builtin_trap();
            }
            break;
        case PM_SERVICE_COORDINATOR_READY:
            kind = serve_coordinator_request(context, request, reply);
            break;
        default:
            __builtin_trap();
        }
    }
    if (
        context->coordinator_mode == PM_SERVICE_COORDINATOR_READY
        && kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
    ) {
        struct micros_pm_process_handle caller;
        uint64_t caller_pid = 0;

        if (
            micros_pm_find_running_by_endpoint(
                &context->process_table, request->source, &caller, &caller_pid
            ) == MICROS_PM_MODEL_OK
            && context->process_table.records[caller.slot].signals.pending != 0
        ) {
            bool reply_consumed = false;
            enum micros_pm_coordinator_error flush_err = pm_coordinator_flush_caller_signals(
                &context->coordinator, backend, context, caller,
                request->reply_token, reply, &reply_consumed
            );

            if (flush_err != MICROS_PM_COORDINATOR_OK) {
                __builtin_trap();
            }
            if (
                pm_service_drain_pending_restarts(&context->coordinator, backend, context)
                    != MICROS_PM_COORDINATOR_OK
            ) {
                __builtin_trap();
            }
            if (reply_consumed) {
                kind = MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED;
            }
        }
    }
    if (micros_pm_table_validate_metadata(&context->process_table) != MICROS_PM_MODEL_OK) {
        __builtin_trap();
    }
#ifdef MICROS_PM_SERVICE_TEST
    if (!pm_service_matches_initial_table(&context->process_table)) {
        __builtin_trap();
    }
#endif
    return kind;
}

#endif
