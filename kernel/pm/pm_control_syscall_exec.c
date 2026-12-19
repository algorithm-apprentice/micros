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
    struct pm_control_exec_begin_plan begin;
    struct grant_cancel_plan grants;
    struct micros_grant_registry *grant_registry = runtime->grants;
    enum pm_control_error control_error;

    {
        const struct endpoint_record *ep_rec;
        const struct micros_process *proc;

        if (
            runtime->state->active_transaction != 0
            && runtime->state->active_transaction == request->transaction
            && runtime->state->prepared.token == 0
            && runtime->state->exit.phase == PM_CONTROL_EXIT_NONE
            && runtime->state->exec.phase == PM_CONTROL_EXEC_NONE
            && runtime->handoff->phase == VM_HANDOFF_PHASE_HANDED_OFF
            && runtime->handoff->load.phase == VM_LOAD_PHASE_FROZEN
            && runtime->handoff->load.load_token == request->load_token
            && endpoint_resolve_active(
                   runtime->registry, runtime->objects, request->endpoint, &ep_rec
               ) == ENDPOINT_OK
            && process_resolve(runtime->objects, ep_rec->owner, &proc)
                == KERNEL_OBJECT_OK
            && proc->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
            && proc->live_thread_count > 1U
        ) {
            struct micros_thread_handle caller_thread = {0, 0};
            struct micros_thread_handle all_threads[PROCESS_MAX_THREADS];
            struct smp_quiesce_set qset;
            enum smp_quiesce_result qres;
            size_t count = 0U;
            bool blocked_on_vm = false;

            qset.count = 0U;
            qset.process_locked = false;
            if (
                ep_rec->owner.slot >= PROCESS_CAPACITY
                || !process_find_ipc_reply_thread_by_type(
                       runtime->objects,
                       ep_rec->owner,
                       runtime->state->endpoint,
                       PM_MESSAGE_EXEC,
                       &caller_thread
                   )
            ) {
                return pm_control_syscall_return_result(
                    runtime, SYSCALL_ABI_STATE
                );
            }
            qres = smp_quiesce_process(
                runtime->objects, ep_rec->owner, runtime->hart, caller_thread, &qset
            );
            if (qres == SMP_QUIESCE_TIMEOUT) {
                return pm_control_syscall_return_result(
                    runtime, SYSCALL_ABI_STATE
                );
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
            if (
                runtime->handoff->faults[ep_rec->owner.slot].state
                    != VM_FAULT_STATE_NONE
                || !process_collect_live_threads(
                       runtime->objects,
                       ep_rec->owner,
                       all_threads,
                       PROCESS_MAX_THREADS,
                       &count
                   )
            ) {
                smp_domain_lock_release(LOCK_DOMAIN_IPC);
                smp_domain_lock_release(LOCK_DOMAIN_MM);
                if (qres == SMP_QUIESCE_ACTIVE) {
                    smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return pm_control_syscall_return_result(
                    runtime, SYSCALL_ABI_STATE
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
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (
                blocked_on_vm
                || !thread_control_terminate_other_threads(
                       runtime->objects,
                       runtime->registry,
                       runtime->handoff,
                       ep_rec->owner,
                       caller_thread,
                       runtime->hart
                   )
            ) {
                if (qres == SMP_QUIESCE_ACTIVE) {
                    smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return pm_control_syscall_return_result(
                    runtime, SYSCALL_ABI_STATE
                );
            }
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
        }
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        bool cancel_ok;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        control_error = pm_control_exec_begin_preflight(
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
        if (control_error == PM_CONTROL_ERROR_STATE) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return pm_control_syscall_return_result(
                runtime,
                SYSCALL_ABI_STATE
            );
        }
        if (
            control_error != PM_CONTROL_OK
            || grant_registry == NULL
            || pm_control_runtime_validate_active_mapping(
                runtime->objects, runtime->ownership, runtime->handoff, begin.caller
            ) != PM_CONTROL_OK
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            pm_control_syscall_fail(runtime);
        }
        smp_rq_lock_mask(rq_mask);
        cancel_ok = (
            grant_prepare_endpoint_cancel(
                grant_registry,
                runtime->registry,
                runtime->objects,
                begin.caller_endpoint,
                &grants
            ) == GRANT_OK
            && grant_commit_endpoint_cancel(grant_registry, &grants)
                == GRANT_OK
            && grant_ext_runtime_close_endpoint(begin.caller_endpoint)
        );
        if (cancel_ok) {
            sched_control_runtime_cancel_thread_event(
                runtime->objects,
                begin.caller_endpoint
            );
            pm_control_exec_begin_commit_prevalidated(
                runtime->state,
                runtime->objects,
                &begin
            );
        }
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (!cancel_ok) {
            pm_control_syscall_fail(runtime);
        }
        (void)irq_runtime_detach_endpoint(begin.caller_endpoint);
        device_runtime_detach_endpoint(begin.caller_endpoint);
    }
    return pm_control_syscall_return_result(
        runtime,
        SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_exec_finish(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_exec_finish_plan finish;
    struct grant_cancel_plan grants;
    struct micros_grant_registry *grant_registry = runtime->grants;
    enum pm_control_error control_error;

    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        bool finish_ok;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        control_error = pm_control_exec_finish_preflight(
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
        if (control_error == PM_CONTROL_ERROR_STATE) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return pm_control_syscall_return_result(
                runtime,
                SYSCALL_ABI_STATE
            );
        }
        if (
            control_error != PM_CONTROL_OK
            || grant_registry == NULL
            || !pm_control_runtime_slot_is_empty(
                runtime->handoff,
                runtime->ownership,
                runtime->registry,
                runtime->grants,
                finish.staging.slot
            )
            || pm_control_runtime_validate_active_mapping(
                runtime->objects, runtime->ownership, runtime->handoff, finish.caller
            ) != PM_CONTROL_OK
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            pm_control_syscall_fail(runtime);
        }
        smp_rq_lock_mask(rq_mask);
        finish_ok = (
            grant_prepare_endpoint_cancel(
                grant_registry,
                runtime->registry,
                runtime->objects,
                finish.caller_endpoint,
                &grants
            ) == GRANT_OK
            && grant_commit_endpoint_cancel(grant_registry, &grants)
                == GRANT_OK
            && grant_ext_runtime_close_endpoint(finish.caller_endpoint)
        );
        if (finish_ok) {
            pm_control_exec_finish_commit_prevalidated(
                runtime->state,
                runtime->objects,
                &finish
            );
        }
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (!finish_ok) {
            pm_control_syscall_fail(runtime);
        }
        (void)irq_runtime_detach_endpoint(finish.caller_endpoint);
        device_runtime_detach_endpoint(finish.caller_endpoint);
    }
    return pm_control_syscall_return_result(
        runtime,
        SYSCALL_ABI_OK
    );
}

enum micros_syscall_return pm_control_syscall_handle_exec(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    if (request->command == PM_CONTROL_EXEC_BEGIN) {
        return handle_exec_begin(runtime, request);
    }
    if (request->command == PM_CONTROL_EXEC_FINISH) {
        return handle_exec_finish(runtime, request);
    }
    pm_control_syscall_fail(runtime);
}
