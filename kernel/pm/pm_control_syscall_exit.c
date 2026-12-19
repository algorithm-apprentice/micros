#include "kernel/pm/pm_control_syscall_internal.h"

#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/device/device_runtime.h"
#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/irq/irq_runtime.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/thread/thread_control_syscall.h"
#include "lib/runtime/memory.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_core.h"
#include "micros/pm.h"

static enum micros_syscall_return handle_exit_begin(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_exit_begin_plan begin;
    struct pm_control_output_plan output;
    enum pm_control_output_error output_error;
    enum pm_control_error control_error;

    output_error = pm_control_syscall_prepare_output(
        runtime,
        request->output_address,
        &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    {
        const struct micros_endpoint_record *ep_rec;
        const struct micros_process *proc;

        if (
            runtime->state->active_transaction == 0
            && runtime->state->prepared.token == 0
            && runtime->state->exit.phase == PM_CONTROL_EXIT_NONE
            && runtime->state->exec.phase == PM_CONTROL_EXEC_NONE
            && runtime->handoff->phase == VM_HANDOFF_PHASE_HANDED_OFF
            && runtime->handoff->load.phase == VM_LOAD_PHASE_IDLE
            && micros_endpoint_resolve_active(
                   runtime->registry, runtime->objects, request->endpoint, &ep_rec
               ) == MICROS_ENDPOINT_OK
            && micros_process_resolve(runtime->objects, ep_rec->owner, &proc)
                == MICROS_KERNEL_OBJECT_OK
            && proc->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
            && proc->live_thread_count > 1U
        ) {
            struct micros_thread_handle survivor = {0, 0};
            struct micros_thread_handle all_threads[MICROS_PROCESS_MAX_THREADS];
            struct micros_smp_quiesce_set qset;
            enum micros_smp_quiesce_result qres;
            size_t count = 0U;
            bool vm_busy = false;
            uint32_t fstate;

            qset.count = 0U;
            qset.process_locked = false;
            if (ep_rec->owner.slot >= MICROS_PROCESS_CAPACITY) {
                return pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            qres = micros_smp_quiesce_process(
                runtime->objects,
                ep_rec->owner,
                runtime->hart,
                (struct micros_thread_handle){0, 0},
                &qset
            );
            if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
                return pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            fstate = runtime->handoff->faults[ep_rec->owner.slot].state;
            if (
                fstate == VM_FAULT_STATE_PENDING
                || fstate == VM_FAULT_STATE_CLAIMED
                || fstate == VM_FAULT_STATE_KILLED
            ) {
                if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                    micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            if (
                fstate == VM_FAULT_STATE_PM_CLAIMED
                && runtime->handoff->faults[ep_rec->owner.slot].fault_thread.generation != 0U
            ) {
                survivor = runtime->handoff->faults[ep_rec->owner.slot].fault_thread;
            } else if (!micros_process_find_ipc_reply_thread_by_type(
                           runtime->objects,
                           ep_rec->owner,
                           runtime->state->endpoint,
                           PM_MESSAGE_EXIT,
                           &survivor
                       )) {
                if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                    micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return pm_control_syscall_return_result(
                    runtime, MICROS_SYSCALL_ABI_STATE
                );
            }
            if (micros_process_collect_live_threads(
                    runtime->objects,
                    ep_rec->owner,
                    all_threads,
                    MICROS_PROCESS_MAX_THREADS,
                    &count
                )) {
                for (size_t i = 0; i < count; ++i) {
                    const struct micros_thread *t =
                        &runtime->objects->threads[all_threads[i].slot];

                    if (
                        t->ipc_reply_token != 0U
                        && t->ipc_reply_callee == runtime->handoff->endpoint
                    ) {
                        vm_busy = true;
                        break;
                    }
                }
            }
            if (
                vm_busy
                || !micros_thread_control_terminate_other_threads(
                       runtime->objects,
                       runtime->registry,
                       runtime->handoff,
                       ep_rec->owner,
                       survivor,
                       runtime->hart
                   )
            ) {
                if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                    micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return pm_control_syscall_return_result(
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
        bool close_ok;

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        control_error = pm_control_exit_begin_preflight(
            runtime->state,
            runtime->objects,
            runtime->registry,
            runtime->handoff,
            request->endpoint,
            &begin
        );
        if (control_error == PM_CONTROL_ERROR_STATE) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            return pm_control_syscall_return_result(
                runtime,
                MICROS_SYSCALL_ABI_STATE
            );
        }
        if (
            control_error != PM_CONTROL_OK
            || pm_control_runtime_validate_active_mapping(
                runtime->objects, runtime->ownership, runtime->handoff, begin.process
            ) != PM_CONTROL_OK
        ) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            pm_control_syscall_fail(runtime);
        }
        micros_smp_rq_lock_mask(rq_mask);
        pm_control_exit_begin_commit_prevalidated(
            runtime->state,
            runtime->objects,
            runtime->registry,
            &begin
        );
        close_ok = (
            micros_ipc_async_runtime_close_endpoint(request->endpoint)
            && micros_ipc_filter_runtime_close_endpoint(request->endpoint)
            && micros_grant_ext_runtime_close_endpoint(request->endpoint)
        );
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        if (!close_ok) {
            pm_control_syscall_fail(runtime);
        }
    }
    if (runtime->handoff->faults[begin.process.slot].state == VM_FAULT_STATE_PM_CLAIMED) {
        (void)micros_runtime_memset(
            &runtime->handoff->faults[begin.process.slot],
            0,
            sizeof(runtime->handoff->faults[begin.process.slot])
        );
    }
    pm_control_output_commit_prevalidated(
        &output,
        &begin.result
    );
    return pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_exit_detach(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_exit_detach_plan detach;
    struct micros_grant_cancel_plan grants;
    struct micros_grant_registry *grant_registry = runtime->grants;
    enum pm_control_error control_error;

    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        bool detach_ok;

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        control_error = pm_control_exit_detach_preflight(
            runtime->state,
            runtime->objects,
            runtime->registry,
            runtime->handoff,
            request->transaction,
            request->endpoint,
            &detach
        );
        if (control_error == PM_CONTROL_ERROR_STATE) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            return pm_control_syscall_return_result(
                runtime,
                MICROS_SYSCALL_ABI_STATE
            );
        }
        if (control_error != PM_CONTROL_OK || grant_registry == NULL) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            pm_control_syscall_fail(runtime);
        }
        micros_smp_rq_lock_mask(rq_mask);
        detach_ok = (
            micros_grant_prepare_endpoint_cancel(
                grant_registry,
                runtime->registry,
                runtime->objects,
                request->endpoint,
                &grants
            ) == MICROS_GRANT_OK
            && micros_ipc_endpoint_close(
                runtime->registry,
                runtime->objects,
                request->endpoint
            ) == MICROS_IPC_OK
            && micros_grant_commit_endpoint_cancel(
                grant_registry,
                &grants
            ) == MICROS_GRANT_OK
            && micros_ipc_async_runtime_close_endpoint(request->endpoint)
            && micros_ipc_filter_runtime_close_endpoint(request->endpoint)
            && micros_grant_ext_runtime_close_endpoint(request->endpoint)
        );
        if (detach_ok) {
            pm_control_exit_detach_commit_prevalidated(
                runtime->state,
                runtime->objects,
                runtime->handoff,
                &detach
            );
        }
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        if (!detach_ok || !micros_irq_runtime_detach_endpoint(request->endpoint)) {
            pm_control_syscall_fail(runtime);
        }
        micros_device_runtime_detach_endpoint(request->endpoint);
    }
    return pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_release_exited_process(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_release_exited_plan release;
    enum pm_control_error control_error;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    control_error = pm_control_release_exited_preflight(
        runtime->state,
        runtime->objects,
        runtime->handoff,
        request->transaction,
        &release
    );
    if (control_error == PM_CONTROL_ERROR_STATE) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        return pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    if (
        control_error != PM_CONTROL_OK
        || !pm_control_runtime_slot_is_empty(
            runtime->handoff, runtime->ownership, runtime->registry, runtime->grants, release.process.slot
        )
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        pm_control_syscall_fail(runtime);
    }
    pm_control_release_exited_commit_prevalidated(
        runtime->state,
        runtime->objects,
        &release
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    return pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_fault_dequeue(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_output_plan output;
    struct pm_fault_exit_info info;
    enum pm_control_output_error output_error;

    output_error = pm_control_syscall_prepare_output(
        runtime,
        request->output_address,
        &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    if (
        runtime->state->active_transaction != 0
        || runtime->state->prepared.token != 0
        || runtime->state->exit.phase != PM_CONTROL_EXIT_NONE
        || runtime->state->exec.phase != PM_CONTROL_EXEC_NONE
        || !vm_handoff_pop_pm_fault_exit(runtime->handoff, &info)
    ) {
        return pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    pm_control_output_commit_prevalidated(&output, &info);
    micros_bootstrap_runtime_teardown_faulted_core_endpoint(
        runtime->objects,
        runtime->registry,
        runtime->grants,
        runtime->hart,
        info.endpoint
    );
    return pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_service_reincarnate(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_output_plan output;
    struct pm_reincarnate_result result;
    enum pm_control_output_error output_error;
    micros_endpoint_t new_endpoint = MICROS_ENDPOINT_NONE;
    enum micros_syscall_abi_result status;

    output_error = pm_control_syscall_prepare_output(
        runtime,
        request->output_address,
        &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    if (
        runtime->state->active_transaction != 0
        || runtime->state->prepared.token != 0
        || runtime->state->exit.phase != PM_CONTROL_EXIT_NONE
        || runtime->state->exec.phase != PM_CONTROL_EXEC_NONE
    ) {
        return pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    status = micros_bootstrap_runtime_reincarnate_core_service(
        runtime->objects,
        runtime->registry,
        runtime->grants,
        runtime->handoff,
        runtime->hart,
        request->endpoint,
        &new_endpoint
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        return pm_control_syscall_return_result(runtime, status);
    }
    result = (struct pm_reincarnate_result){
        .version = PM_REINCARNATE_RESULT_VERSION,
        .size = PM_REINCARNATE_RESULT_SIZE,
        .endpoint = new_endpoint,
        .reserved0 = 0U,
        .reserved1 = {0U, 0U},
    };
    pm_control_output_commit_prevalidated(&output, &result);
    return pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

enum micros_syscall_return pm_control_syscall_handle_exit(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    if (request->command == PM_CONTROL_EXIT_BEGIN) {
        return handle_exit_begin(runtime, request);
    }
    if (request->command == PM_CONTROL_EXIT_DETACH) {
        return handle_exit_detach(runtime, request);
    }
    if (
        request->command
            == PM_CONTROL_RELEASE_EXITED_PROCESS
    ) {
        return handle_release_exited_process(runtime, request);
    }
    if (request->command == PM_CONTROL_FAULT_DEQUEUE) {
        return handle_fault_dequeue(runtime, request);
    }
    if (request->command == PM_CONTROL_SERVICE_REINCARNATE) {
        return handle_service_reincarnate(runtime, request);
    }
    pm_control_syscall_fail(runtime);
}
