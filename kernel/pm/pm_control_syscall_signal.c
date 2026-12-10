#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/pm/pm_control_syscall_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/platform.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/smp/smp_runtime.h"
#include "lib/runtime/memory.h"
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
        (void)micros_runtime_memcpy(destination, (const void *)(uintptr_t)physical_address, chunk);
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
    struct micros_thread_handle quiesced_thread = {0, 0};
    enum micros_smp_quiesce_result qres;
    enum micros_pm_control_error error;

    qres = micros_smp_quiesce_endpoint(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &quiesced_thread
    );
    if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    error = micros_pm_control_signal_stage_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        request->endpoint, &delivery, &plan
    );
    if (error == MICROS_PM_CONTROL_ERROR_ARGUMENT) {
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    if (error == MICROS_PM_CONTROL_ERROR_STATE) {
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (error != MICROS_PM_CONTROL_OK) {
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_signal_stage_commit_prevalidated(runtime->objects, runtime->handoff, &plan);
    if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
        micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
    }
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_signal_stop(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_signal_stop_plan plan;
    struct micros_thread_handle quiesced_thread = {0, 0};
    enum micros_smp_quiesce_result qres;
    enum micros_pm_control_error error;

    qres = micros_smp_quiesce_endpoint(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &quiesced_thread
    );
    if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    error = micros_pm_control_signal_stop_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        request->endpoint, request->signal_stop != 0, &plan
    );
    if (error == MICROS_PM_CONTROL_ERROR_STATE) {
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (error != MICROS_PM_CONTROL_OK) {
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_signal_stop_commit_prevalidated(runtime->objects, &plan);
    if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
        micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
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
    error = micros_pm_control_signal_return_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        request->endpoint, &frame, &plan
    );
    if (error == MICROS_PM_CONTROL_ERROR_ARGUMENT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    if (error == MICROS_PM_CONTROL_ERROR_STATE) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (error != MICROS_PM_CONTROL_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    if (
        micros_user_execution_validate_context(plan.thread, &plan.restored_context)
            != MICROS_USER_EXECUTION_OK
    ) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    micros_pm_control_signal_return_commit_prevalidated(runtime->objects, &plan);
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
    struct micros_thread_handle quiesced_thread = {0, 0};
    enum micros_smp_quiesce_result qres;
    enum micros_pm_control_output_error output_error;
    enum micros_pm_control_error control_error;

    output_error = micros_pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != MICROS_PM_CONTROL_OUTPUT_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    qres = micros_smp_quiesce_endpoint(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &quiesced_thread
    );
    if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    control_error = micros_pm_control_kill_begin_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        request->endpoint, &begin
    );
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
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        micros_pm_control_syscall_fail(runtime);
    }
    if (
        micros_pm_control_runtime_validate_active_mapping(
            runtime->objects, runtime->ownership, runtime->handoff, begin.process
        ) != MICROS_PM_CONTROL_OK
    ) {
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
        }
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_kill_begin_commit_prevalidated(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff, &begin
    );
    if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
        micros_smp_unquiesce_thread(runtime->objects, quiesced_thread, runtime->hart);
    }
    if (!micros_ipc_async_runtime_close_endpoint(request->endpoint)
        || !micros_ipc_filter_runtime_close_endpoint(request->endpoint)
        || !micros_grant_ext_runtime_close_endpoint(request->endpoint)) {
        micros_pm_control_syscall_fail(runtime);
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
