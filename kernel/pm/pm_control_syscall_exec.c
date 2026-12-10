#include "kernel/pm/pm_control_syscall_internal.h"

#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/scheduler/sched_control_syscall.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/thread/thread_control_syscall.h"
#include "micros/grant_runtime.h"

static enum micros_syscall_return handle_exec_begin(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_exec_begin_plan begin;
    struct micros_grant_cancel_plan grants;
    struct micros_grant_registry *grant_registry = runtime->grants;
    enum micros_pm_control_error control_error;

    {
        const struct micros_endpoint_record *ep_rec;
        const struct micros_process *proc;

        if (
            micros_endpoint_resolve_active(
                runtime->registry, runtime->objects, request->endpoint, &ep_rec
            ) == MICROS_ENDPOINT_OK
            && micros_process_resolve(runtime->objects, ep_rec->owner, &proc)
                == MICROS_KERNEL_OBJECT_OK
            && proc->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
            && proc->live_thread_count > 1U
        ) {
            struct micros_thread_handle caller_thread = {0, 0};

            if (
                micros_process_find_ipc_reply_thread(
                    runtime->objects,
                    ep_rec->owner,
                    runtime->state->endpoint,
                    &caller_thread
                )
                && !micros_thread_control_terminate_other_threads(
                       runtime->objects,
                       runtime->registry,
                       runtime->handoff,
                       ep_rec->owner,
                       caller_thread,
                       runtime->hart
                   )
            ) {
                return micros_pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
        }
    }
    control_error = micros_pm_control_exec_begin_preflight(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        request->endpoint,
        request->transaction,
        request->load_token,
        request->mapping_generation,
        &begin
    );
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        return micros_pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    if (
        control_error != MICROS_PM_CONTROL_OK
        || grant_registry == NULL
        || micros_pm_control_runtime_validate_active_mapping(
            runtime->objects, runtime->ownership, runtime->handoff, begin.caller
        ) != MICROS_PM_CONTROL_OK
        || micros_pm_control_runtime_validate_vm_reservation(
            runtime->state, runtime->objects, runtime->ownership, runtime->handoff
        ) != MICROS_PM_CONTROL_OK
        || micros_grant_prepare_endpoint_cancel(
            grant_registry,
            runtime->registry,
            runtime->objects,
            begin.caller_endpoint,
            &grants
        ) != MICROS_GRANT_OK
    ) {
        micros_pm_control_syscall_fail(runtime);
    }
    if (
        micros_grant_commit_endpoint_cancel(grant_registry, &grants)
            != MICROS_GRANT_OK
        || !micros_grant_ext_runtime_close_endpoint(begin.caller_endpoint)
    ) {
        micros_pm_control_syscall_fail(runtime);
    }
    micros_sched_control_runtime_cancel_thread_event(
        runtime->objects,
        begin.caller_endpoint
    );
    micros_pm_control_exec_begin_commit_prevalidated(
        runtime->state,
        runtime->objects,
        &begin
    );
    return micros_pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_exec_finish(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_exec_finish_plan finish;
    struct micros_grant_cancel_plan grants;
    struct micros_grant_registry *grant_registry = runtime->grants;
    enum micros_pm_control_error control_error;

    control_error = micros_pm_control_exec_finish_preflight(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        request->endpoint,
        request->transaction,
        request->load_token,
        request->mapping_generation,
        &finish
    );
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        return micros_pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    if (
        control_error != MICROS_PM_CONTROL_OK
        || grant_registry == NULL
        || !micros_pm_control_runtime_slot_is_empty(
            runtime->handoff,
            runtime->ownership,
            runtime->registry,
            runtime->grants,
            finish.staging.slot
        )
        || micros_pm_control_runtime_validate_active_mapping(
            runtime->objects, runtime->ownership, runtime->handoff, finish.caller
        ) != MICROS_PM_CONTROL_OK
        || micros_grant_prepare_endpoint_cancel(
            grant_registry,
            runtime->registry,
            runtime->objects,
            finish.caller_endpoint,
            &grants
        ) != MICROS_GRANT_OK
    ) {
        micros_pm_control_syscall_fail(runtime);
    }
    if (
        micros_grant_commit_endpoint_cancel(grant_registry, &grants)
            != MICROS_GRANT_OK
        || !micros_grant_ext_runtime_close_endpoint(finish.caller_endpoint)
    ) {
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_exec_finish_commit_prevalidated(
        runtime->state,
        runtime->objects,
        &finish
    );
    return micros_pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

enum micros_syscall_return micros_pm_control_syscall_handle_exec(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    if (request->command == MICROS_PM_CONTROL_EXEC_BEGIN) {
        return handle_exec_begin(runtime, request);
    }
    if (request->command == MICROS_PM_CONTROL_EXEC_FINISH) {
        return handle_exec_finish(runtime, request);
    }
    micros_pm_control_syscall_fail(runtime);
}
