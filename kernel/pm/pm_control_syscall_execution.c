#include "kernel/pm/pm_control_syscall_internal.h"

#include "arch/riscv64/mmu.h"
#include "kernel/ipc/ipc_buffer_internal.h"
#include "kernel/pm/pm_control_internal.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/thread/thread_control_core.h"
#include "micros/pm.h"
#include "micros/user_execution.h"

static enum micros_syscall_return handle_prepare_execution(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_prepare_plan prepare;
    struct pm_control_execution_binding binding;
    struct user_execution_binding execution;
    struct pm_control_output_plan output;
    enum pm_control_output_error output_error;
    enum pm_control_error control_error;
    enum user_execution_error execution_error;

    output_error = pm_control_syscall_prepare_output(
        runtime,
        request->output_address,
        &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(
            runtime,
            SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    {
        bool slot_empty = false;

        for (unsigned attempt = 0U; attempt < 64U; ++attempt) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
            smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
            control_error = pm_control_prepare_preflight(
                runtime->state,
                runtime->objects,
                runtime->registry,
                runtime->handoff,
                request->transaction,
                request->load_token,
                request->mapping_generation,
                &prepare
            );
            slot_empty = (control_error == PM_CONTROL_OK)
                && pm_control_runtime_endpoint_slot_is_empty(
                    runtime->registry, runtime->grants, prepare.process.slot
                );
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (
                control_error == PM_CONTROL_ERROR_CAPACITY
                && smp_is_active()
                && runtime->objects->live_thread_count < THREAD_CAPACITY
            ) {
                smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
                for (volatile int spin = 0; spin < 32; ++spin) {
                }
                smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
                continue;
            }
            break;
        }
        if (control_error == PM_CONTROL_ERROR_STATE) {
            return pm_control_syscall_return_result(
                runtime,
                SYSCALL_ABI_STATE
            );
        }
        if (control_error == PM_CONTROL_ERROR_CAPACITY) {
            return pm_control_syscall_return_result(
                runtime,
                SYSCALL_ABI_CAPACITY
            );
        }
        if (control_error != PM_CONTROL_OK || !slot_empty) {
            pm_control_syscall_fail(runtime);
        }
    }
    execution_error =
        user_execution_preflight_post_handoff(
            prepare.process,
            prepare.thread,
            &prepare.initial_context,
            &runtime->handoff->mappings[prepare.process.slot],
            &execution
        );
    if (execution_error != USER_EXECUTION_OK) {
        pm_control_syscall_fail(runtime);
    }
    binding.thread = execution.thread;
    binding.hart = execution.hart;
    binding.kernel_stack_bottom = execution.kernel_stack_bottom;
    binding.kernel_stack_top = execution.kernel_stack_top;
    pm_control_copy_bytes(
        &binding.context,
        &execution.context,
        sizeof(binding.context)
    );
    user_execution_commit_post_handoff_prevalidated(
        &execution
    );
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    pm_control_prepare_commit_prevalidated(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        &prepare,
        &binding
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    riscv_publish_instructions();
    pm_control_output_commit_prevalidated(
        &output,
        &prepare.result
    );
    return pm_control_syscall_return_result(
        runtime,
        SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_abort_prepared(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_abort_prepared_plan abort;
    enum pm_control_error control_error;

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    control_error = pm_control_abort_prepared_preflight(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        request->transaction,
        request->load_token,
        request->mapping_generation,
        request->prepared_token,
        &abort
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
    if (control_error != PM_CONTROL_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        pm_control_syscall_fail(runtime);
    }
    pm_control_abort_prepared_commit_prevalidated(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        &abort
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return pm_control_syscall_return_result(
        runtime,
        SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_prepare_fork(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_prepare_plan prepare;
    struct pm_control_execution_binding binding;
    struct user_execution_binding execution;
    struct pm_control_output_plan output;
    struct ipc_buffer_plan reply_buffer;
    enum pm_control_output_error output_error;
    enum pm_control_error control_error;
    enum user_execution_error execution_error;
    enum ipc_buffer_error buffer_error;

    output_error = pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(
            runtime, SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    {
        bool slot_empty = false;

        for (unsigned attempt = 0U; attempt < 64U; ++attempt) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
            smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
            control_error = pm_control_prepare_fork_preflight(
                runtime->state,
                runtime->objects,
                runtime->registry,
                runtime->handoff,
                request->transaction,
                request->load_token,
                request->mapping_generation,
                request->endpoint,
                request->child_pid,
                &prepare
            );
            slot_empty = (control_error == PM_CONTROL_OK)
                && pm_control_runtime_endpoint_slot_is_empty(
                    runtime->registry, runtime->grants, prepare.process.slot
                );
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (
                control_error == PM_CONTROL_ERROR_CAPACITY
                && smp_is_active()
                && runtime->objects->live_thread_count < THREAD_CAPACITY
            ) {
                smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
                for (volatile int spin = 0; spin < 32; ++spin) {
                }
                smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
                continue;
            }
            break;
        }
        if (control_error == PM_CONTROL_ERROR_STATE) {
            return pm_control_syscall_return_result(
                runtime, SYSCALL_ABI_STATE
            );
        }
        if (control_error == PM_CONTROL_ERROR_CAPACITY) {
            return pm_control_syscall_return_result(
                runtime, SYSCALL_ABI_CAPACITY
            );
        }
        if (control_error != PM_CONTROL_OK || !slot_empty) {
            pm_control_syscall_fail(runtime);
        }
    }
    execution_error = user_execution_preflight_post_handoff_fork(
        prepare.process,
        prepare.thread,
        &prepare.initial_context,
        &runtime->handoff->mappings[prepare.process.slot],
        &execution
    );
    if (
        execution_error == USER_EXECUTION_ERROR_MAPPING
        || execution_error == USER_EXECUTION_ERROR_CONTEXT
    ) {
        return pm_control_syscall_return_result(
            runtime, SYSCALL_ABI_STATE
        );
    }
    if (execution_error != USER_EXECUTION_OK) {
        pm_control_syscall_fail(runtime);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    buffer_error = ipc_buffer_prepare_write(
        prepare.process,
        prepare.fork_receive_buffer,
        &reply_buffer
    );
    if (buffer_error == IPC_BUFFER_ERROR_MESSAGE_FAULT) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return pm_control_syscall_return_result(
            runtime, SYSCALL_ABI_STATE
        );
    }
    if (buffer_error != IPC_BUFFER_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        pm_control_syscall_fail(runtime);
    }
    binding.thread = execution.thread;
    binding.hart = execution.hart;
    binding.kernel_stack_bottom = execution.kernel_stack_bottom;
    binding.kernel_stack_top = execution.kernel_stack_top;
    pm_control_copy_bytes(
        &binding.context,
        &execution.context,
        sizeof(binding.context)
    );
    ipc_buffer_commit_write(&reply_buffer, &prepare.fork_child_reply);
    user_execution_commit_post_handoff_prevalidated(&execution);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    pm_control_prepare_commit_prevalidated(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        &prepare,
        &binding
    );
    {
        const struct endpoint_record *pep = NULL;
        if (
            endpoint_resolve_active(
                runtime->registry, runtime->objects, prepare.fork_parent_endpoint, &pep
            ) == ENDPOINT_OK
            && pep != NULL
            && pep->owner.slot < PROCESS_CAPACITY
            && prepare.process.slot < PROCESS_CAPACITY
            && prepare.thread.slot < THREAD_CAPACITY
        ) {
            const struct micros_process *pproc = &runtime->objects->processes[pep->owner.slot];
            struct micros_thread_handle fork_thread = {0, 0};
            uint64_t inherited = pproc->default_cpu_affinity;

            if (
                process_find_ipc_reply_thread_by_type(
                    runtime->objects, pep->owner, runtime->state->endpoint,
                    PM_MESSAGE_FORK, &fork_thread
                )
                && fork_thread.slot < THREAD_CAPACITY
            ) {
                inherited = runtime->objects->threads[fork_thread.slot].cpu_affinity_mask;
            } else if (
                pproc->live_thread_count == 1U
                && pproc->sole_thread.generation != 0U
                && pproc->sole_thread.slot < THREAD_CAPACITY
            ) {
                inherited = runtime->objects->threads[pproc->sole_thread.slot].cpu_affinity_mask;
            }
            runtime->objects->processes[prepare.process.slot].default_cpu_affinity = inherited;
            runtime->objects->threads[prepare.thread.slot].cpu_affinity_mask = inherited;
        }
    }
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    riscv_publish_instructions();
    pm_control_output_commit_prevalidated(&output, &prepare.result);
    return pm_control_syscall_return_result(
        runtime, SYSCALL_ABI_OK
    );
}

enum micros_syscall_return
pm_control_syscall_handle_execution(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    if (request->command == PM_CONTROL_PREPARE_EXECUTION) {
        return handle_prepare_execution(runtime, request);
    }
    if (request->command == PM_CONTROL_PREPARE_FORK) {
        return handle_prepare_fork(runtime, request);
    }
    if (request->command == PM_CONTROL_ABORT_PREPARED) {
        return handle_abort_prepared(runtime, request);
    }
    pm_control_syscall_fail(runtime);
}
