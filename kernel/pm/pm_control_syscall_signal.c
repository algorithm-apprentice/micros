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

static enum micros_syscall_abi_result read_target_signal_frame(
    struct micros_process_handle process,
    uint64_t frame_sp,
    struct micros_signal_frame *frame_out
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
        || frame_sp + sizeof(*frame_out) > MICROS_USER_VIRTUAL_END
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0) {
        uint64_t physical_address = 0;
        uint32_t permissions = 0;
        size_t contiguous = 0;
        size_t chunk;
        enum micros_user_address_space_error error;

        if (current >= MICROS_DEVICE_MMIO_VA_BASE && current < MICROS_DEVICE_MMIO_VA_END) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        error = micros_user_address_space_translate(
            process, current, &physical_address, &permissions, &contiguous
        );
        if (
            error == MICROS_USER_ADDRESS_SPACE_ERROR_RANGE
            || error == MICROS_USER_ADDRESS_SPACE_ERROR_NOT_MAPPED
            || error == MICROS_USER_ADDRESS_SPACE_ERROR_PERMISSION
        ) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        if (error != MICROS_USER_ADDRESS_SPACE_OK) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if ((permissions & MICROS_SV39_PERMISSION_READ) == 0) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = contiguous < remaining ? contiguous : remaining;
        (void)micros_runtime_memcpy(destination, micros_phys_to_virt_const(physical_address), chunk);
        destination += chunk;
        current += chunk;
        remaining -= chunk;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_return handle_signal_stage(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    const struct micros_pm_signal_delivery delivery = {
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
    struct micros_pm_control_signal_stage_plan plan;
    struct micros_smp_quiesce_set qset;
    enum micros_smp_quiesce_result qres;
    enum micros_pm_control_error error;

    qset.count = 0U;

    qres = micros_smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        error = micros_pm_control_signal_stage_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &delivery, &plan
        );
        if (error == MICROS_PM_CONTROL_ERROR_ARGUMENT) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        if (error == MICROS_PM_CONTROL_ERROR_STATE) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
        }
        if (error != MICROS_PM_CONTROL_OK) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            micros_pm_control_syscall_fail(runtime);
        }
        micros_smp_rq_lock_mask(rq_mask);
        micros_pm_control_signal_stage_commit_prevalidated(runtime->objects, runtime->handoff, &plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    (void)micros_thread_control_cancel_futex_for_signal(
        runtime->objects, plan.thread, runtime->hart
    );
    if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
        micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_signal_stop(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_signal_stop_plan plan;
    struct micros_smp_quiesce_set qset;
    enum micros_smp_quiesce_result qres;
    enum micros_pm_control_error error;

    qset.count = 0U;

    qres = micros_smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        error = micros_pm_control_signal_stop_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, request->signal_stop != 0, &plan
        );
        if (error == MICROS_PM_CONTROL_ERROR_STATE) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
        }
        if (error != MICROS_PM_CONTROL_OK) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            micros_pm_control_syscall_fail(runtime);
        }
        micros_smp_rq_lock_mask(rq_mask);
        micros_pm_control_signal_stop_commit_prevalidated(runtime->objects, &plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
        micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_signal_return(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    const struct micros_endpoint_record *endpoint;
    struct micros_pm_control_output_plan output;
    struct micros_signal_frame frame;
    struct micros_pm_control_signal_return_plan plan;
    enum micros_pm_control_output_error output_error;
    enum micros_syscall_abi_result read_result;
    enum micros_pm_control_error error;

    output_error = micros_pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != MICROS_PM_CONTROL_OUTPUT_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    if (
        micros_endpoint_resolve_active(
            runtime->registry, runtime->objects, request->endpoint, &endpoint
        ) != MICROS_ENDPOINT_OK
    ) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    read_result = read_target_signal_frame(endpoint->owner, request->signal_frame_sp, &frame);
    if (read_result != MICROS_SYSCALL_ABI_OK) {
        return micros_pm_control_syscall_return_result(runtime, read_result);
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        error = micros_pm_control_signal_return_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &frame, &plan
        );
        if (error == MICROS_PM_CONTROL_ERROR_ARGUMENT) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        if (error == MICROS_PM_CONTROL_ERROR_STATE) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
        }
        if (error != MICROS_PM_CONTROL_OK) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_pm_control_syscall_fail(runtime);
        }
        if (
            micros_user_execution_validate_context(plan.thread, &plan.restored_context)
                != MICROS_USER_EXECUTION_OK
        ) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        micros_smp_rq_lock_mask(rq_mask);
        micros_pm_control_signal_return_commit_prevalidated(runtime->objects, &plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    micros_pm_control_output_commit_prevalidated(&output, &plan.result);
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_kill_begin(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_exit_begin_plan begin;
    struct micros_pm_control_output_plan output;
    struct micros_smp_quiesce_set qset;
    enum micros_smp_quiesce_result qres;
    enum micros_pm_control_output_error output_error;
    enum micros_pm_control_error control_error;

    qset.count = 0U;

    output_error = micros_pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != MICROS_PM_CONTROL_OUTPUT_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    qres = micros_smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    /* Collapse multi-threaded target into a single survivor unless VM fault/RPC or PM tx is busy. */
    {
        const struct micros_endpoint_record *ep_rec;
        const struct micros_process *proc;

        if (
            runtime->state->active_transaction == 0
            && runtime->state->prepared.token == 0
            && runtime->state->exit.phase == MICROS_PM_CONTROL_EXIT_NONE
            && runtime->state->exec.phase == MICROS_PM_CONTROL_EXEC_NONE
            && runtime->handoff->phase == MICROS_VM_HANDOFF_PHASE_HANDED_OFF
            && runtime->handoff->load.phase == MICROS_VM_LOAD_PHASE_IDLE
            && micros_endpoint_resolve_active(
                   runtime->registry, runtime->objects, request->endpoint, &ep_rec
               ) == MICROS_ENDPOINT_OK
            && micros_process_resolve(runtime->objects, ep_rec->owner, &proc)
                == MICROS_KERNEL_OBJECT_OK
            && proc->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
            && proc->live_thread_count > 1U
        ) {
            struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
            size_t count = 0U;
            struct micros_thread_handle survivor = {0, 0};
            bool vm_busy = false;

            if (
                ep_rec->owner.slot < MICROS_PROCESS_CAPACITY
                && runtime->handoff->faults[ep_rec->owner.slot].endpoint == request->endpoint
            ) {
                uint32_t fstate = runtime->handoff->faults[ep_rec->owner.slot].state;

                if (
                    fstate == MICROS_VM_FAULT_STATE_PENDING
                    || fstate == MICROS_VM_FAULT_STATE_CLAIMED
                ) {
                    runtime->handoff->faults[ep_rec->owner.slot].flags |=
                        MICROS_VM_FAULT_FLAG_KILL_PENDING;
                    vm_busy = true;
                } else if (fstate == MICROS_VM_FAULT_STATE_KILLED) {
                    vm_busy = true;
                }
            }
            if (
                !vm_busy
                && ep_rec->owner.slot < MICROS_PROCESS_CAPACITY
                && runtime->handoff->faults[ep_rec->owner.slot].endpoint == request->endpoint
                && runtime->handoff->faults[ep_rec->owner.slot].state
                    == MICROS_VM_FAULT_STATE_PM_CLAIMED
                && runtime->handoff->faults[ep_rec->owner.slot].fault_thread.generation != 0U
            ) {
                survivor = runtime->handoff->faults[ep_rec->owner.slot].fault_thread;
            }
            if (
                !vm_busy
                && micros_process_collect_live_threads(
                       runtime->objects, ep_rec->owner, threads, MICROS_PROCESS_MAX_THREADS, &count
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
                        && t->ipc_queue_kind == MICROS_IPC_QUEUE_NONE
                        && t->ipc_reply_phase != MICROS_IPC_REPLY_PHASE_STAGED
                        && !(t->ipc_delivery_pending && t->ipc_inbound_message.reply_token != 0U)
                        && (t->runtime_flags & (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)) == 0U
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
            if (vm_busy) {
                if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                    micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
                }
                return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
            }
            if (
                !micros_thread_control_terminate_other_threads(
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
                return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
            }
            /* Keep process quiesce lock and survivor in qset; cleared sibling slots are already freed. */
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                qset.threads[0] = survivor;
                qset.count = 1U;
            }
        }
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        bool close_ok;

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        control_error = micros_pm_control_kill_begin_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &begin
        );
        if (
            control_error == MICROS_PM_CONTROL_OK
            && begin.thread.slot < MICROS_THREAD_CAPACITY
            && (runtime->objects->threads[begin.thread.slot].runtime_flags
                & MICROS_THREAD_RTS_FUTEX) != 0U
        ) {
            /* Cancel futex waiter outside IPC(3) so FUTEX(3) and IPC(3) never nest. */
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            (void)micros_thread_control_cancel_futex_for_signal(
                runtime->objects, begin.thread, runtime->hart
            );
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
            control_error = micros_pm_control_kill_begin_preflight(
                runtime->state, runtime->objects, runtime->registry, runtime->handoff,
                request->endpoint, &begin
            );
        }
        if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
            const struct micros_endpoint_record *endpoint;

            if (
                micros_endpoint_resolve_active(
                    runtime->registry, runtime->objects, request->endpoint, &endpoint
                ) == MICROS_ENDPOINT_OK
                && endpoint->owner.slot < MICROS_PROCESS_CAPACITY
                && runtime->handoff->faults[endpoint->owner.slot].endpoint == request->endpoint
                && (runtime->handoff->faults[endpoint->owner.slot].state
                        == MICROS_VM_FAULT_STATE_PENDING
                    || runtime->handoff->faults[endpoint->owner.slot].state
                        == MICROS_VM_FAULT_STATE_CLAIMED)
            ) {
                runtime->handoff->faults[endpoint->owner.slot].flags |=
                    MICROS_VM_FAULT_FLAG_KILL_PENDING;
            }
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
        }
        if (
            control_error != MICROS_PM_CONTROL_OK
            || micros_pm_control_runtime_validate_active_mapping(
                runtime->objects, runtime->ownership, runtime->handoff, begin.process
            ) != MICROS_PM_CONTROL_OK
        ) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
            }
            micros_pm_control_syscall_fail(runtime);
        }
        micros_smp_rq_lock_mask(rq_mask);
        micros_pm_control_kill_begin_commit_prevalidated(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff, &begin
        );
        close_ok = (
            micros_ipc_async_runtime_close_endpoint(request->endpoint)
            && micros_ipc_filter_runtime_close_endpoint(request->endpoint)
            && micros_grant_ext_runtime_close_endpoint(request->endpoint)
        );
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
        }
        if (!close_ok) {
            micros_pm_control_syscall_fail(runtime);
        }
    }
    micros_pm_control_output_commit_prevalidated(&output, &begin.result);
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_clock_read(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_output_plan output;
    struct micros_pm_clock_info info;
    enum micros_pm_control_output_error output_error;
    enum micros_syscall_abi_result result;

    output_error = micros_pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != MICROS_PM_CONTROL_OUTPUT_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    result = micros_pm_control_runtime_clock_read(
        runtime->registry, runtime->objects, request->endpoint, riscv_read_time(), &info
    );
    if (result != MICROS_SYSCALL_ABI_OK) {
        return micros_pm_control_syscall_return_result(runtime, result);
    }
    micros_pm_control_output_commit_prevalidated(&output, &info);
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_timer_arm(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    enum micros_syscall_abi_result result = micros_pm_control_runtime_timer_arm(
        runtime->registry, runtime->objects, request->timer_deadline_ns, riscv_read_time()
    );

    return micros_pm_control_syscall_return_result(runtime, result);
}

enum micros_syscall_return micros_pm_control_syscall_handle_signal(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    switch (request->command) {
    case MICROS_PM_CONTROL_SIGNAL_STAGE:
        return handle_signal_stage(runtime, request);
    case MICROS_PM_CONTROL_SIGNAL_RETURN:
        return handle_signal_return(runtime, request);
    case MICROS_PM_CONTROL_SIGNAL_STOP:
        return handle_signal_stop(runtime, request);
    case MICROS_PM_CONTROL_KILL_BEGIN:
        return handle_kill_begin(runtime, request);
    case MICROS_PM_CONTROL_CLOCK_READ:
        return handle_clock_read(runtime, request);
    case MICROS_PM_CONTROL_TIMER_ARM:
        return handle_timer_arm(runtime, request);
    default:
        micros_pm_control_syscall_fail(runtime);
    }
}
