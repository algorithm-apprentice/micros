#include "kernel/pm/pm_control_syscall_internal.h"

#include "kernel/device/device_runtime.h"
#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/irq/irq_runtime.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/scheduler/sched_control_syscall.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/thread/thread_control_syscall.h"
#include "micros/grant_runtime.h"
#include "micros/pm.h"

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
            runtime->state->active_transaction != 0
            && runtime->state->active_transaction == request->transaction
            && runtime->state->prepared.token == 0
            && runtime->state->exit.phase == MICROS_PM_CONTROL_EXIT_NONE
            && runtime->state->exec.phase == MICROS_PM_CONTROL_EXEC_NONE
            && runtime->handoff->phase == MICROS_VM_HANDOFF_PHASE_HANDED_OFF
            && runtime->handoff->load.phase == MICROS_VM_LOAD_PHASE_FROZEN
            && runtime->handoff->load.load_token == request->load_token
            && micros_endpoint_resolve_active(
                   runtime->registry, runtime->objects, request->endpoint, &ep_rec
               ) == MICROS_ENDPOINT_OK
            && micros_process_resolve(runtime->objects, ep_rec->owner, &proc)
                == MICROS_KERNEL_OBJECT_OK
            && proc->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
            && proc->live_thread_count > 1U
        ) {
            struct micros_thread_handle caller_thread = {0, 0};
            struct micros_thread_handle all_threads[MICROS_PROCESS_MAX_THREADS];
            struct micros_smp_quiesce_set qset;
            enum micros_smp_quiesce_result qres;
            size_t count = 0U;
            bool blocked_on_vm = false;

            qset.count = 0U;
            qset.process_locked = false;
            if (
                ep_rec->owner.slot >= MICROS_PROCESS_CAPACITY
                || !micros_process_find_ipc_reply_thread_by_type(
                       runtime->objects,
                       ep_rec->owner,
                       runtime->state->endpoint,
                       MICROS_PM_MESSAGE_EXEC,
                       &caller_thread
                   )
            ) {
                return micros_pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            qres = micros_smp_quiesce_process(
                runtime->objects, ep_rec->owner, runtime->hart, caller_thread, &qset
            );
            if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
                return micros_pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            if (
                runtime->handoff->faults[ep_rec->owner.slot].state
                    != MICROS_VM_FAULT_STATE_NONE
                || !micros_process_collect_live_threads(
                       runtime->objects,
                       ep_rec->owner,
                       all_threads,
                       MICROS_PROCESS_MAX_THREADS,
                       &count
                   )
            ) {
                if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                    micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return micros_pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            for (size_t i = 0; i < count; ++i) {
                const struct micros_thread *t = &runtime->objects->threads[all_threads[i].slot];

                if (
                    t->ipc_reply_token != 0U
                    && t->ipc_reply_callee == runtime->handoff->endpoint
                ) {
                    blocked_on_vm = true;
                    break;
                }
            }
            if (
                blocked_on_vm
                || !micros_thread_control_terminate_other_threads(
                       runtime->objects,
                       runtime->registry,
                       runtime->handoff,
                       ep_rec->owner,
                       caller_thread,
                       runtime->hart
                   )
            ) {
                if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                    micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return micros_pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
        }
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        bool cancel_ok;

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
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
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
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
        ) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            micros_pm_control_syscall_fail(runtime);
        }
        micros_smp_rq_lock_mask(rq_mask);
        cancel_ok = (
            micros_grant_prepare_endpoint_cancel(
                grant_registry,
                runtime->registry,
                runtime->objects,
                begin.caller_endpoint,
                &grants
            ) == MICROS_GRANT_OK
            && micros_grant_commit_endpoint_cancel(grant_registry, &grants)
                == MICROS_GRANT_OK
            && micros_grant_ext_runtime_close_endpoint(begin.caller_endpoint)
        );
        if (cancel_ok) {
            micros_sched_control_runtime_cancel_thread_event(
                runtime->objects,
                begin.caller_endpoint
            );
            micros_pm_control_exec_begin_commit_prevalidated(
                runtime->state,
                runtime->objects,
                &begin
            );
        }
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        if (!cancel_ok) {
            micros_pm_control_syscall_fail(runtime);
        }
        (void)micros_irq_runtime_detach_endpoint(begin.caller_endpoint);
        micros_device_runtime_detach_endpoint(begin.caller_endpoint);
    }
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

    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        bool finish_ok;

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        control_error = micros_pm_control_exec_finish_preflight(
            runtime->state,
            runtime->objects,
            runtime->registry,
            runtime->handoff,
            request->endpoint,
            request->transaction,
            request->load_token,
            request->mapping_generation,
            request->signal_stop != 0U,
            &finish
        );
        if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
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
        ) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            micros_pm_control_syscall_fail(runtime);
        }
        micros_smp_rq_lock_mask(rq_mask);
        finish_ok = (
            micros_grant_prepare_endpoint_cancel(
                grant_registry,
                runtime->registry,
                runtime->objects,
                finish.caller_endpoint,
                &grants
            ) == MICROS_GRANT_OK
            && micros_grant_commit_endpoint_cancel(grant_registry, &grants)
                == MICROS_GRANT_OK
            && micros_grant_ext_runtime_close_endpoint(finish.caller_endpoint)
        );
        if (finish_ok) {
            micros_pm_control_exec_finish_commit_prevalidated(
                runtime->state,
                runtime->objects,
                &finish
            );
        }
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        if (!finish_ok) {
            micros_pm_control_syscall_fail(runtime);
        }
        (void)micros_irq_runtime_detach_endpoint(finish.caller_endpoint);
        micros_device_runtime_detach_endpoint(finish.caller_endpoint);
    }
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
