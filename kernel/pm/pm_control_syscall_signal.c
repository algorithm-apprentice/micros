#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/pm/pm_control_syscall_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/platform.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/thread/thread_control_syscall.h"
#include "lib/runtime/memory.h"
#include "micros/device_control.h"
#include "micros/kernel_memory_map.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"

static enum syscall_abi_result read_target_signal_frame(
    struct micros_process_handle process,
    uint64_t frame_sp,
    struct signal_frame *frame_out
)
{
    uint64_t current = frame_sp;
    size_t remaining = sizeof(*frame_out);
    uint8_t *destination = (uint8_t *)frame_out;

    if (
        frame_sp == 0
        || (frame_sp % 16U) != 0
        || frame_sp < MICROS_USER_VIRTUAL_BASE
        || UINT64_MAX - frame_sp < sizeof(*frame_out) - 1U
        || frame_sp + sizeof(*frame_out) > USER_VIRTUAL_END
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    while (remaining != 0) {
        uint64_t physical_address = 0;
        uint32_t permissions = 0;
        size_t contiguous = 0;
        size_t chunk;
        enum user_address_space_error error;

        if (current >= DEVICE_MMIO_VA_BASE && current < DEVICE_MMIO_VA_END) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        error = user_address_space_translate(
            process, current, &physical_address, &permissions, &contiguous
        );
        if (
            error == USER_ADDRESS_SPACE_ERROR_RANGE
            || error == USER_ADDRESS_SPACE_ERROR_NOT_MAPPED
            || error == USER_ADDRESS_SPACE_ERROR_PERMISSION
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        if (error != USER_ADDRESS_SPACE_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_STATE;
        }
        if ((permissions & SV39_PERMISSION_READ) == 0) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = contiguous < remaining ? contiguous : remaining;
        (void)micros_runtime_memcpy(destination, micros_phys_to_virt_const(physical_address), chunk);
        destination += chunk;
        current += chunk;
        remaining -= chunk;
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum micros_syscall_return handle_signal_stage(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    const struct pm_signal_delivery delivery = {
        .signo = request->signal_signo,
        .flags = request->signal_flags,
        .handler_pc = request->signal_handler_pc,
        .restorer_pc = request->signal_restorer_pc,
        .saved_mask = request->signal_saved_mask,
        .si_code = request->signal_si_code,
        .si_pid = request->signal_si_pid,
        .si_uid = request->signal_si_uid,
        .reserved = 0,
        .si_value = request->signal_si_value,
    };
    struct pm_control_signal_stage_plan plan;
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres;
    enum pm_control_error error;

    qset.count = 0U;

    qres = smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        error = pm_control_signal_stage_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &delivery, &plan
        );
        if (error == PM_CONTROL_ERROR_ARGUMENT) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
        }
        if (error == PM_CONTROL_ERROR_STATE) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
        if (error != PM_CONTROL_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            pm_control_syscall_fail(runtime);
        }
        smp_rq_lock_mask(rq_mask);
        pm_control_signal_stage_commit_prevalidated(runtime->objects, runtime->handoff, &plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    (void)thread_control_cancel_futex_for_signal(
        runtime->objects, plan.thread, runtime->hart
    );
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_signal_stop(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_signal_stop_plan plan;
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres;
    enum pm_control_error error;

    qset.count = 0U;

    qres = smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        error = pm_control_signal_stop_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, request->signal_stop != 0, &plan
        );
        if (error == PM_CONTROL_ERROR_STATE) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
        if (error != PM_CONTROL_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            pm_control_syscall_fail(runtime);
        }
        smp_rq_lock_mask(rq_mask);
        pm_control_signal_stop_commit_prevalidated(runtime->objects, &plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_signal_return(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    const struct endpoint_record *endpoint;
    struct pm_control_output_plan output;
    struct signal_frame frame;
    struct pm_control_signal_return_plan plan;
    enum pm_control_output_error output_error;
    enum syscall_abi_result read_result;
    enum pm_control_error error;

    output_error = pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    if (
        endpoint_resolve_active(
            runtime->registry, runtime->objects, request->endpoint, &endpoint
        ) != ENDPOINT_OK
    ) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    read_result = read_target_signal_frame(endpoint->owner, request->signal_frame_sp, &frame);
    if (read_result != SYSCALL_ABI_OK) {
        return pm_control_syscall_return_result(runtime, read_result);
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        error = pm_control_signal_return_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &frame, &plan
        );
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (error == PM_CONTROL_ERROR_ARGUMENT) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
        }
        if (error == PM_CONTROL_ERROR_STATE) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
        if (error != PM_CONTROL_OK) {
            pm_control_syscall_fail(runtime);
        }
        if (
            user_execution_validate_context(plan.thread, &plan.restored_context)
                != USER_EXECUTION_OK
        ) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        error = pm_control_signal_return_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &frame, &plan
        );
        if (error != PM_CONTROL_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (error == PM_CONTROL_ERROR_ARGUMENT) {
                return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
            }
            if (error == PM_CONTROL_ERROR_STATE) {
                return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
            }
            pm_control_syscall_fail(runtime);
        }
        smp_rq_lock_mask(rq_mask);
        pm_control_signal_return_commit_prevalidated(runtime->objects, &plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    pm_control_output_commit_prevalidated(&output, &plan.result);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_kill_begin(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_exit_begin_plan begin;
    struct pm_control_output_plan output;
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres;
    enum pm_control_output_error output_error;
    enum pm_control_error control_error;

    qset.count = 0U;

    output_error = pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    qres = smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    /* Collapse multi-threaded target into a single survivor unless VM fault/RPC or PM tx is busy. */
    {
        const struct endpoint_record *ep_rec;
        const struct micros_process *proc;

        if (
            runtime->state->active_transaction == 0
            && runtime->state->prepared.token == 0
            && runtime->state->exit.phase == PM_CONTROL_EXIT_NONE
            && runtime->state->exec.phase == PM_CONTROL_EXEC_NONE
            && runtime->handoff->phase == VM_HANDOFF_PHASE_HANDED_OFF
            && runtime->handoff->load.phase == VM_LOAD_PHASE_IDLE
            && endpoint_resolve_active(
                   runtime->registry, runtime->objects, request->endpoint, &ep_rec
               ) == ENDPOINT_OK
            && process_resolve(runtime->objects, ep_rec->owner, &proc)
                == KERNEL_OBJECT_OK
            && proc->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
            && proc->live_thread_count > 1U
        ) {
            struct micros_thread_handle threads[PROCESS_MAX_THREADS];
            size_t count = 0U;
            struct micros_thread_handle survivor = {0, 0};
            bool vm_busy = false;

            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
            if (
                ep_rec->owner.slot < PROCESS_CAPACITY
                && runtime->handoff->faults[ep_rec->owner.slot].endpoint == request->endpoint
            ) {
                uint32_t fstate = runtime->handoff->faults[ep_rec->owner.slot].state;

                if (
                    fstate == VM_FAULT_STATE_PENDING
                    || fstate == VM_FAULT_STATE_CLAIMED
                ) {
                    runtime->handoff->faults[ep_rec->owner.slot].flags |=
                        VM_FAULT_FLAG_KILL_PENDING;
                    vm_busy = true;
                } else if (fstate == VM_FAULT_STATE_KILLED) {
                    vm_busy = true;
                }
            }
            if (
                !vm_busy
                && ep_rec->owner.slot < PROCESS_CAPACITY
                && runtime->handoff->faults[ep_rec->owner.slot].endpoint == request->endpoint
                && runtime->handoff->faults[ep_rec->owner.slot].state
                    == VM_FAULT_STATE_PM_CLAIMED
                && runtime->handoff->faults[ep_rec->owner.slot].fault_thread.generation != 0U
            ) {
                survivor = runtime->handoff->faults[ep_rec->owner.slot].fault_thread;
            }
            if (
                !vm_busy
                && process_collect_live_threads(
                       runtime->objects, ep_rec->owner, threads, PROCESS_MAX_THREADS, &count
                   )
            ) {
                for (size_t i = 0; i < count; ++i) {
                    const struct micros_thread *t = &runtime->objects->threads[threads[i].slot];

                    if (
                        t->ipc_reply_token != 0U
                        && t->ipc_reply_callee == runtime->handoff->endpoint
                    ) {
                        vm_busy = true;
                        break;
                    }
                    if (
                        survivor.generation == 0U
                        && t->ipc_queue_kind == IPC_QUEUE_NONE
                        && t->ipc_reply_phase != IPC_REPLY_PHASE_STAGED
                        && !(t->ipc_delivery_pending && t->ipc_inbound_message.reply_token != 0U)
                        && (t->runtime_flags & (THREAD_RTS_PAGEFAULT | THREAD_RTS_INACTIVE)) == 0U
                    ) {
                        survivor = threads[i];
                    }
                }
                if (!vm_busy && survivor.generation == 0U && count > 0U) {
                    vm_busy = true;
                }
            } else if (!vm_busy) {
                vm_busy = true;
            }
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (vm_busy) {
                if (qres == SMP_QUIESCE_ACTIVE) {
                    smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
            }
            if (
                !thread_control_terminate_other_threads(
                    runtime->objects,
                    runtime->registry,
                    runtime->handoff,
                    ep_rec->owner,
                    survivor,
                    runtime->hart
                )
            ) {
                if (qres == SMP_QUIESCE_ACTIVE) {
                    smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
            }
            /* Keep process quiesce lock and survivor in qset; cleared sibling slots are already freed. */
            if (qres == SMP_QUIESCE_ACTIVE) {
                qset.threads[0] = survivor;
                qset.count = 1U;
            }
        }
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        bool close_ok;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        control_error = pm_control_kill_begin_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &begin
        );
        if (
            control_error == PM_CONTROL_OK
            && begin.thread.slot < THREAD_CAPACITY
            && (runtime->objects->threads[begin.thread.slot].runtime_flags
                & THREAD_RTS_FUTEX) != 0U
        ) {
            /* Cancel futex waiter outside MM/GRANT/IPC so FUTEX(4) and IPC(4) never nest. */
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            (void)thread_control_cancel_futex_for_signal(
                runtime->objects, begin.thread, runtime->hart
            );
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
            smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
            control_error = pm_control_kill_begin_preflight(
                runtime->state, runtime->objects, runtime->registry, runtime->handoff,
                request->endpoint, &begin
            );
        }
        if (control_error == PM_CONTROL_ERROR_STATE) {
            const struct endpoint_record *endpoint;

            if (
                endpoint_resolve_active(
                    runtime->registry, runtime->objects, request->endpoint, &endpoint
                ) == ENDPOINT_OK
                && endpoint->owner.slot < PROCESS_CAPACITY
                && runtime->handoff->faults[endpoint->owner.slot].endpoint == request->endpoint
                && (runtime->handoff->faults[endpoint->owner.slot].state
                        == VM_FAULT_STATE_PENDING
                    || runtime->handoff->faults[endpoint->owner.slot].state
                        == VM_FAULT_STATE_CLAIMED)
            ) {
                runtime->handoff->faults[endpoint->owner.slot].flags |=
                    VM_FAULT_FLAG_KILL_PENDING;
            }
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
        if (
            control_error != PM_CONTROL_OK
            || pm_control_runtime_validate_active_mapping(
                runtime->objects, runtime->ownership, runtime->handoff, begin.process
            ) != PM_CONTROL_OK
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (qres == SMP_QUIESCE_ACTIVE) {
                smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            pm_control_syscall_fail(runtime);
        }
        smp_rq_lock_mask(rq_mask);
        pm_control_kill_begin_commit_prevalidated(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff, &begin
        );
        close_ok = (
            ipc_async_runtime_close_endpoint(request->endpoint)
            && ipc_filter_runtime_close_endpoint(request->endpoint)
            && grant_ext_runtime_close_endpoint(request->endpoint)
        );
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (qres == SMP_QUIESCE_ACTIVE) {
            smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
        }
        if (!close_ok) {
            pm_control_syscall_fail(runtime);
        }
    }
    pm_control_output_commit_prevalidated(&output, &begin.result);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_clock_read(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_output_plan output;
    struct pm_clock_info info;
    enum pm_control_output_error output_error;
    enum syscall_abi_result result;

    output_error = pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    result = pm_control_runtime_clock_read(
        runtime->registry, runtime->objects, request->endpoint, riscv_read_time(), &info
    );
    if (result != SYSCALL_ABI_OK) {
        return pm_control_syscall_return_result(runtime, result);
    }
    pm_control_output_commit_prevalidated(&output, &info);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_timer_arm(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    enum syscall_abi_result result = pm_control_runtime_timer_arm(
        runtime->registry, runtime->objects, request->timer_deadline_ns, riscv_read_time()
    );

    return pm_control_syscall_return_result(runtime, result);
}

enum micros_syscall_return pm_control_syscall_handle_signal(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    switch (request->command) {
    case PM_CONTROL_SIGNAL_STAGE:
        return handle_signal_stage(runtime, request);
    case PM_CONTROL_SIGNAL_RETURN:
        return handle_signal_return(runtime, request);
    case PM_CONTROL_SIGNAL_STOP:
        return handle_signal_stop(runtime, request);
    case PM_CONTROL_KILL_BEGIN:
        return handle_kill_begin(runtime, request);
    case PM_CONTROL_CLOCK_READ:
        return handle_clock_read(runtime, request);
    case PM_CONTROL_TIMER_ARM:
        return handle_timer_arm(runtime, request);
    default:
        pm_control_syscall_fail(runtime);
    }
}
