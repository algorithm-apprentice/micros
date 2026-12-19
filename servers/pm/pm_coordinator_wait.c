#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

static bool wait_reply_failure_is_expected(micros_runtime_result_t result)
{
    return result == MICROS_SYSCALL_ABI_REPLY_TOKEN
        || result == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || result == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
}

void pm_coordinator_attach_waitid_info(
    const struct micros_pm_wait_outcome *outcome,
    struct micros_ipc_message *message
)
{
    if (outcome->waitid_info && outcome->result == MICROS_PM_RESULT_OK && outcome->child_pid != 0) {
        message->payload[32] = (uint8_t)outcome->child_uid;
        message->payload[33] = (uint8_t)(outcome->child_uid >> 8);
        message->payload[34] = (uint8_t)(outcome->child_uid >> 16);
        message->payload[35] = (uint8_t)(outcome->child_uid >> 24);
        message->payload[36] = outcome->traced_stop ? 1U : 0U;
    }
}

enum micros_pm_coordinator_error pm_coordinator_complete_wait_outcomes(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend, void *context,
    const struct micros_pm_wait_outcomes *outcomes
)
{
    struct micros_ipc_message message;
    size_t index;

    if (outcomes->count > MICROS_PM_WAIT_OUTCOME_CAPACITY || outcomes->reserved != 0) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    for (index = 0; index < outcomes->count; ++index) {
        const struct micros_pm_wait_outcome *outcome = &outcomes->entries[index];
        micros_runtime_result_t status;

        uint64_t vis_pid = pm_container_visible_pid(
            coordinator->table, outcome->parent.slot, outcome->child.slot
        );
        uint8_t reaped_cg = coordinator->table->container[outcome->child.slot].cgroup_id;
        uint8_t reaped_uts = coordinator->table->container[outcome->child.slot].uts_ns;

        if (vis_pid == 0U) {
            vis_pid = outcome->child_pid;
        }
        if (
            outcome->action != MICROS_PM_WAIT_ACTION_REPLY || outcome->reply_token == 0
            || outcome->result != MICROS_PM_RESULT_OK || outcome->child_pid == 0
            || micros_pm_build_result(
                MICROS_PM_MESSAGE_WAIT, outcome->result, vis_pid,
                outcome->exit_kind, outcome->exit_code, &message
            ) != MICROS_PM_MODEL_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        pm_coordinator_attach_waitid_info(outcome, &message);
        if (!outcome->nowait) {
            micros_grant_t rgrant =
                coordinator->table->ext[outcome->parent.slot].wait_rusage_grant;
            bool rejected = false;

            if (rgrant != 0) {
                enum micros_pm_coordinator_error rerr = pm_rusage_copy_wait_grant(
                    coordinator->table, backend, context,
                    outcome->parent.slot, outcome->child.slot, rgrant, &rejected
                );
                if (rerr != MICROS_PM_COORDINATOR_OK) {
                    return rerr;
                }
                if (rejected) {
                    if (
                        micros_pm_build_result(
                            MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_GRANT, 0,
                            MICROS_PM_EXIT_NONE, 0, &message
                        ) != MICROS_PM_MODEL_OK
                    ) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    status = backend->reply(context, outcome->reply_token, &message);
                    if (status != MICROS_SYSCALL_ABI_OK && !wait_reply_failure_is_expected(status)) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    if (micros_pm_wait_reply_complete(
                        coordinator->table, outcome->parent, outcome->reply_token, false
                    ) != MICROS_PM_MODEL_OK) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    pm_common_clear_wait(&coordinator->table->records[outcome->parent.slot].wait);
                    coordinator->table->ext[outcome->parent.slot].wait_rusage_grant = 0;
                    continue;
                }
            }
        }
        status = backend->reply(context, outcome->reply_token, &message);
        if (status != MICROS_SYSCALL_ABI_OK && !wait_reply_failure_is_expected(status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (!outcome->nowait) {
            if (micros_pm_wait_reply_complete(
                coordinator->table, outcome->parent, outcome->reply_token,
                status == MICROS_SYSCALL_ABI_OK
            ) != MICROS_PM_MODEL_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (status == MICROS_SYSCALL_ABI_OK && reaped_cg != 0U) {
                enum micros_pm_coordinator_error cg_err = pm_container_sync_cgroup_vfs(
                    coordinator, backend, context, reaped_cg
                );
                if (cg_err != MICROS_PM_COORDINATOR_OK) {
                    return cg_err;
                }
            }
            if (status == MICROS_SYSCALL_ABI_OK && reaped_uts != 0U
                && reaped_uts < MICROS_UTS_NS_CAPACITY
                && coordinator->table->uts_ns[reaped_uts].refcount == 0U) {
                enum micros_pm_coordinator_error uts_err = pm_container_sync_uts_vfs(
                    coordinator, backend, context, reaped_uts
                );
                if (uts_err != MICROS_PM_COORDINATOR_OK) {
                    return uts_err;
                }
            }
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_wait_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    struct micros_pm_wait_outcome outcome;
    struct micros_pm_wait_outcomes outcomes;
    enum micros_pm_result rejection;
    enum pm_coordinator_step step;
    enum micros_pm_coordinator_error error;

    if (coordinator == NULL || backend == NULL || backend->reply == NULL
        || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_WAIT, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        return pm_coordinator_reply_response(
            message->type, message->reply_token, rejection, 0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (micros_pm_wait_begin(
        coordinator->table, caller,
        pm_container_resolve_wait_selector(
            coordinator->table, caller.slot, request.child_pid, request.flags
        ),
        request.flags,
        request.reply_token, &outcome
    ) != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (outcome.action == MICROS_PM_WAIT_ACTION_BLOCKED) {
        bool died = false;

        coordinator->table->ext[caller.slot].wait_rusage_grant = request.grant;
        if (coordinator->table->records[caller.slot].signals.pending != 0) {
            error = pm_coordinator_deliver_pending_signals(
                coordinator, backend, backend_context, caller, true, &died
            );
            if (error != MICROS_PM_COORDINATOR_OK) {
                return error;
            }
            error = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
            if (error != MICROS_PM_COORDINATOR_OK) {
                return error;
            }
        }
        pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED, response);
        return MICROS_PM_COORDINATOR_OK;
    }
    if (outcome.action != MICROS_PM_WAIT_ACTION_REPLY) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (
        outcome.child_pid == 0
        || outcome.nowait
        || outcome.exit_kind == MICROS_PM_EXIT_STOPPED
        || outcome.exit_kind == MICROS_PM_EXIT_CONTINUED
    ) {
        uint64_t vis_pid = outcome.child_pid;

        if (vis_pid != 0U) {
            uint64_t mapped = pm_container_visible_pid(
                coordinator->table, caller.slot, outcome.child.slot
            );
            if (mapped != 0U) {
                vis_pid = mapped;
            }
        }
        coordinator->table->ext[caller.slot].wait_rusage_grant = 0;
        error = pm_coordinator_reply_response(
            request.type, outcome.reply_token, outcome.result,
            vis_pid, outcome.exit_kind, outcome.exit_code, response
        );
        if (error == MICROS_PM_COORDINATOR_OK) {
            pm_coordinator_attach_waitid_info(&outcome, &response->message);
        }
        return error;
    }
    if (request.grant != 0) {
        bool grant_rejected = false;

        error = pm_rusage_copy_wait_grant(
            coordinator->table, backend, backend_context,
            caller.slot, outcome.child.slot, request.grant, &grant_rejected
        );
        if (error != MICROS_PM_COORDINATOR_OK) {
            return error;
        }
        if (grant_rejected) {
            if (micros_pm_wait_reply_complete(
                coordinator->table, caller, request.reply_token, false
            ) != MICROS_PM_MODEL_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            pm_common_clear_wait(&coordinator->table->records[caller.slot].wait);
            coordinator->table->ext[caller.slot].wait_rusage_grant = 0;
            return pm_coordinator_reply_response(
                request.type, request.reply_token, MICROS_PM_RESULT_GRANT, 0,
                MICROS_PM_EXIT_NONE, 0, response
            );
        }
    }
    coordinator->table->ext[caller.slot].wait_rusage_grant = 0;
    pm_common_zero_bytes(&outcomes, sizeof(outcomes));
    outcomes.count = 1;
    pm_common_copy_bytes(&outcomes.entries[0], &outcome, sizeof(outcomes.entries[0]));
    error = pm_coordinator_complete_wait_outcomes(coordinator, backend, backend_context, &outcomes);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_WAIT_REPLY_COMPLETED, response);
    return MICROS_PM_COORDINATOR_OK;
}
