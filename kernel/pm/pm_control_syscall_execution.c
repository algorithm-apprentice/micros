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
    struct micros_pm_control_prepare_plan prepare;
    struct micros_pm_control_execution_binding binding;
    struct micros_user_execution_binding execution;
    struct micros_pm_control_output_plan output;
    enum micros_pm_control_output_error output_error;
    enum micros_pm_control_error control_error;
    enum micros_user_execution_error execution_error;

    output_error = micros_pm_control_syscall_prepare_output(
        runtime,
        request->output_address,
        &output
    );
    if (output_error == MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return micros_pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != MICROS_PM_CONTROL_OUTPUT_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    {
        bool slot_empty;

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        control_error = micros_pm_control_prepare_preflight(
            runtime->state,
            runtime->objects,
            runtime->registry,
            runtime->handoff,
            request->transaction,
            request->load_token,
            request->mapping_generation,
            &prepare
        );
        slot_empty = (control_error == MICROS_PM_CONTROL_OK)
            && micros_pm_control_runtime_endpoint_slot_is_empty(
                runtime->registry, runtime->grants, prepare.process.slot
            );
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
            return micros_pm_control_syscall_return_result(
                runtime,
                MICROS_SYSCALL_ABI_STATE
            );
        }
        if (control_error == MICROS_PM_CONTROL_ERROR_CAPACITY) {
            return micros_pm_control_syscall_return_result(
                runtime,
                MICROS_SYSCALL_ABI_CAPACITY
            );
        }
        if (control_error != MICROS_PM_CONTROL_OK || !slot_empty) {
            micros_pm_control_syscall_fail(runtime);
        }
    }
    execution_error =
        micros_user_execution_preflight_post_handoff(
            prepare.process,
            prepare.thread,
            &prepare.initial_context,
            &runtime->handoff->mappings[prepare.process.slot],
            &execution
        );
    if (execution_error != MICROS_USER_EXECUTION_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    binding.thread = execution.thread;
    binding.hart = execution.hart;
    binding.kernel_stack_bottom = execution.kernel_stack_bottom;
    binding.kernel_stack_top = execution.kernel_stack_top;
    micros_pm_control_copy_bytes(
        &binding.context,
        &execution.context,
        sizeof(binding.context)
    );
    micros_user_execution_commit_post_handoff_prevalidated(
        &execution
    );
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_pm_control_prepare_commit_prevalidated(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        &prepare,
        &binding
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    micros_riscv_publish_instructions();
    micros_pm_control_output_commit_prevalidated(
        &output,
        &prepare.result
    );
    return micros_pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_abort_prepared(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_abort_prepared_plan abort;
    enum micros_pm_control_error control_error;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    control_error = micros_pm_control_abort_prepared_preflight(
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
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        return micros_pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_abort_prepared_commit_prevalidated(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        &abort
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    return micros_pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}

static enum micros_syscall_return handle_prepare_fork(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_prepare_plan prepare;
    struct micros_pm_control_execution_binding binding;
    struct micros_user_execution_binding execution;
    struct micros_pm_control_output_plan output;
    struct micros_ipc_buffer_plan reply_buffer;
    enum micros_pm_control_output_error output_error;
    enum micros_pm_control_error control_error;
    enum micros_user_execution_error execution_error;
    enum micros_ipc_buffer_error buffer_error;

    output_error = micros_pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return micros_pm_control_syscall_return_result(
            runtime, MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != MICROS_PM_CONTROL_OUTPUT_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    {
        bool slot_empty;

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        control_error = micros_pm_control_prepare_fork_preflight(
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
        slot_empty = (control_error == MICROS_PM_CONTROL_OK)
            && micros_pm_control_runtime_endpoint_slot_is_empty(
                runtime->registry, runtime->grants, prepare.process.slot
            );
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
            return micros_pm_control_syscall_return_result(
                runtime, MICROS_SYSCALL_ABI_STATE
            );
        }
        if (control_error == MICROS_PM_CONTROL_ERROR_CAPACITY) {
            return micros_pm_control_syscall_return_result(
                runtime, MICROS_SYSCALL_ABI_CAPACITY
            );
        }
        if (control_error != MICROS_PM_CONTROL_OK || !slot_empty) {
            micros_pm_control_syscall_fail(runtime);
        }
    }
    execution_error = micros_user_execution_preflight_post_handoff_fork(
        prepare.process,
        prepare.thread,
        &prepare.initial_context,
        &runtime->handoff->mappings[prepare.process.slot],
        &execution
    );
    if (
        execution_error == MICROS_USER_EXECUTION_ERROR_MAPPING
        || execution_error == MICROS_USER_EXECUTION_ERROR_CONTEXT
    ) {
        return micros_pm_control_syscall_return_result(
            runtime, MICROS_SYSCALL_ABI_STATE
        );
    }
    if (execution_error != MICROS_USER_EXECUTION_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    buffer_error = micros_ipc_buffer_prepare_write(
        prepare.process,
        prepare.fork_receive_buffer,
        &reply_buffer
    );
    if (buffer_error == MICROS_IPC_BUFFER_ERROR_MESSAGE_FAULT) {
        return micros_pm_control_syscall_return_result(
            runtime, MICROS_SYSCALL_ABI_STATE
        );
    }
    if (buffer_error != MICROS_IPC_BUFFER_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    binding.thread = execution.thread;
    binding.hart = execution.hart;
    binding.kernel_stack_bottom = execution.kernel_stack_bottom;
    binding.kernel_stack_top = execution.kernel_stack_top;
    micros_pm_control_copy_bytes(
        &binding.context,
        &execution.context,
        sizeof(binding.context)
    );
    micros_ipc_buffer_commit_write(&reply_buffer, &prepare.fork_child_reply);
    micros_user_execution_commit_post_handoff_prevalidated(&execution);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_pm_control_prepare_commit_prevalidated(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        &prepare,
        &binding
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    {
        const struct micros_endpoint_record *pep = NULL;
        if (
            micros_endpoint_resolve_active(
                runtime->registry, runtime->objects, prepare.fork_parent_endpoint, &pep
            ) == MICROS_ENDPOINT_OK
            && pep != NULL
            && pep->owner.slot < MICROS_PROCESS_CAPACITY
            && prepare.process.slot < MICROS_PROCESS_CAPACITY
            && prepare.thread.slot < MICROS_THREAD_CAPACITY
        ) {
            const struct micros_process *pproc = &runtime->objects->processes[pep->owner.slot];
            struct micros_thread_handle fork_thread = {0, 0};
            uint64_t inherited = pproc->default_cpu_affinity;

            if (
                micros_process_find_ipc_reply_thread_by_type(
                    runtime->objects, pep->owner, runtime->state->endpoint,
                    MICROS_PM_MESSAGE_FORK, &fork_thread
                )
                && fork_thread.slot < MICROS_THREAD_CAPACITY
            ) {
                inherited = runtime->objects->threads[fork_thread.slot].cpu_affinity_mask;
            } else if (
                pproc->live_thread_count == 1U
                && pproc->sole_thread.generation != 0U
                && pproc->sole_thread.slot < MICROS_THREAD_CAPACITY
            ) {
                inherited = runtime->objects->threads[pproc->sole_thread.slot].cpu_affinity_mask;
            }
            runtime->objects->processes[prepare.process.slot].default_cpu_affinity = inherited;
            runtime->objects->threads[prepare.thread.slot].cpu_affinity_mask = inherited;
        }
    }
    micros_riscv_publish_instructions();
    micros_pm_control_output_commit_prevalidated(&output, &prepare.result);
    return micros_pm_control_syscall_return_result(
        runtime, MICROS_SYSCALL_ABI_OK
    );
}

enum micros_syscall_return
micros_pm_control_syscall_handle_execution(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    if (request->command == MICROS_PM_CONTROL_PREPARE_EXECUTION) {
        return handle_prepare_execution(runtime, request);
    }
    if (request->command == MICROS_PM_CONTROL_PREPARE_FORK) {
        return handle_prepare_fork(runtime, request);
    }
    if (request->command == MICROS_PM_CONTROL_ABORT_PREPARED) {
        return handle_abort_prepared(runtime, request);
    }
    micros_pm_control_syscall_fail(runtime);
}
