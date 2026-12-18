#include "kernel/pm/pm_control_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/pm/pm_control_runtime.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/pm/pm_control_syscall_internal.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static enum micros_pm_control_output_error translate_output(
    void *context,
    uint64_t user_address,
    size_t requested_size,
    uintptr_t *retained_physical_address,
    size_t *contiguous_size
)
{
    const struct micros_process_handle *process = context;
    uint64_t physical_address;
    uint32_t permissions;
    size_t contiguous;
    enum micros_user_address_space_error error;

    if (
        process == NULL
        || retained_physical_address == NULL
        || contiguous_size == NULL
    ) {
        return MICROS_PM_CONTROL_OUTPUT_ERROR_INVARIANT;
    }
    if (
        user_address < MICROS_USER_VIRTUAL_BASE
        || requested_size > MICROS_USER_VIRTUAL_END
        || user_address > MICROS_USER_VIRTUAL_END - requested_size
    ) {
        return MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT;
    }
    error = micros_user_address_space_translate(
        *process,
        user_address,
        &physical_address,
        &permissions,
        &contiguous
    );
    if (
        error == MICROS_USER_ADDRESS_SPACE_ERROR_RANGE
        || error == MICROS_USER_ADDRESS_SPACE_ERROR_PERMISSION
        || error == MICROS_USER_ADDRESS_SPACE_ERROR_NOT_MAPPED
        || (error == MICROS_USER_ADDRESS_SPACE_OK
            && (permissions & MICROS_SV39_PERMISSION_WRITE) == 0U)
    ) {
        return MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT;
    }
    if (error != MICROS_USER_ADDRESS_SPACE_OK || contiguous == 0U) {
        return MICROS_PM_CONTROL_OUTPUT_ERROR_INVARIANT;
    }
    *retained_physical_address = (uintptr_t)physical_address;
    *contiguous_size = contiguous;
    return MICROS_PM_CONTROL_OUTPUT_OK;
}

_Noreturn void micros_pm_control_syscall_panic(
    const struct micros_pm_control_syscall_runtime *runtime,
    const char *reason
)
{
    MICROS_TRAP_PANIC(
        runtime == NULL || runtime->hart == NULL ? 0U : runtime->hart->hardware_id,
        reason,
        runtime == NULL ? NULL : runtime->frame
    );
}

enum micros_syscall_return micros_pm_control_syscall_return_result(
    const struct micros_pm_control_syscall_runtime *runtime,
    enum micros_syscall_abi_result result
)
{
    runtime->frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}

_Noreturn void micros_pm_control_syscall_fail(
    const struct micros_pm_control_syscall_runtime *runtime
)
{
    if (
        runtime->state != NULL
        && runtime->bootstrap != NULL
        && runtime->bootstrap->phase == MICROS_BOOTSTRAP_PHASE_RUNNING
    ) {
        micros_bootstrap_runtime_fail(
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            runtime->state->service_id,
            runtime->state->endpoint,
            0U
        );
    }
    micros_pm_control_syscall_panic(runtime, "pm-control-invariant");
}

enum micros_pm_control_output_error micros_pm_control_syscall_prepare_output(
    const struct micros_pm_control_syscall_runtime *runtime,
    uint64_t user_address,
    struct micros_pm_control_output_plan *plan
)
{
    return micros_pm_control_output_prepare(
        user_address,
        translate_output,
        (void *)&runtime->context->process,
        plan
    );
}

static enum micros_syscall_return handle_reserve(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_reserve_plan reserve;
    struct micros_pm_control_output_plan output;
    enum micros_pm_control_output_error output_error;
    enum micros_pm_control_error control_error;
    bool empty;

    control_error = micros_pm_control_runtime_reserve_preflight(runtime->state, runtime->handoff);
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    output_error = micros_pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == MICROS_PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != MICROS_PM_CONTROL_OUTPUT_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    control_error = micros_pm_control_reserve_preflight(runtime->state, runtime->objects, &reserve);
    if (control_error == MICROS_PM_CONTROL_ERROR_CAPACITY) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_CAPACITY);
    }
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    empty = micros_pm_control_runtime_slot_is_empty(
        runtime->handoff, runtime->ownership, runtime->registry, runtime->grants,
        reserve.process.slot
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    if (!empty) {
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_reserve_commit_prevalidated(runtime->state, runtime->objects, &reserve);
    micros_pm_control_output_commit_prevalidated(&output, &reserve.result);
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_abort_reserved(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_abort_plan abort;
    enum micros_pm_control_error control_error;

    control_error = micros_pm_control_runtime_abort_preflight(runtime->state, runtime->handoff);
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    control_error = micros_pm_control_abort_preflight(
        runtime->state, runtime->objects, request->transaction, &abort
    );
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        micros_pm_control_syscall_fail(runtime);
    }
    if (!micros_pm_control_runtime_slot_is_empty(
            runtime->handoff, runtime->ownership, runtime->registry, runtime->grants,
            abort.process.slot
        )) {
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_abort_commit_prevalidated(runtime->state, runtime->objects, &abort);
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_activation(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_activate_plan activate;
    enum micros_pm_control_error control_error;
    uint64_t rq_mask = micros_smp_online_slot_mask();

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_rq_lock_mask(rq_mask);
    control_error = micros_pm_control_activate_preflight(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        request->transaction,
        request->load_token,
        request->mapping_generation,
        request->prepared_token,
        &activate
    );
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_STATE);
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_activate_commit_prevalidated(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff, &activate
    );
    micros_smp_rq_unlock_mask(rq_mask);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    return micros_pm_control_syscall_return_result(runtime, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return dispatch_command(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    switch (request->command) {
    case MICROS_PM_CONTROL_RESERVE:
        return handle_reserve(runtime, request);
    case MICROS_PM_CONTROL_ABORT_RESERVED:
        return handle_abort_reserved(runtime, request);
    case MICROS_PM_CONTROL_PREPARE_EXECUTION:
    case MICROS_PM_CONTROL_PREPARE_FORK:
    case MICROS_PM_CONTROL_ABORT_PREPARED:
        return micros_pm_control_syscall_handle_execution(runtime, request);
    case MICROS_PM_CONTROL_ACTIVATE:
        return handle_activation(runtime, request);
    case MICROS_PM_CONTROL_EXIT_BEGIN:
    case MICROS_PM_CONTROL_EXIT_DETACH:
    case MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS:
    case MICROS_PM_CONTROL_FAULT_DEQUEUE:
    case MICROS_PM_CONTROL_SERVICE_REINCARNATE:
        return micros_pm_control_syscall_handle_exit(runtime, request);
    case MICROS_PM_CONTROL_EXEC_BEGIN:
    case MICROS_PM_CONTROL_EXEC_FINISH:
        return micros_pm_control_syscall_handle_exec(runtime, request);
    case MICROS_PM_CONTROL_SIGNAL_STAGE:
    case MICROS_PM_CONTROL_SIGNAL_RETURN:
    case MICROS_PM_CONTROL_SIGNAL_STOP:
    case MICROS_PM_CONTROL_KILL_BEGIN:
    case MICROS_PM_CONTROL_CLOCK_READ:
    case MICROS_PM_CONTROL_TIMER_ARM:
        return micros_pm_control_syscall_handle_signal(runtime, request);
    case MICROS_PM_CONTROL_RUSAGE_READ:
    case MICROS_PM_CONTROL_TRACE_REGS:
    case MICROS_PM_CONTROL_TRACE_MEM:
    case MICROS_PM_CONTROL_TRACE_RESUME:
    case MICROS_PM_CONTROL_SHUTDOWN:
    case MICROS_PM_CONTROL_QUERY_LOAD:
    case MICROS_PM_CONTROL_SYSTEM_SNAPSHOT:
    case MICROS_PM_CONTROL_SET_PRIORITY:
    case MICROS_PM_CONTROL_TRACE_SYSCALL:
    case MICROS_PM_CONTROL_SET_AFFINITY:
    case MICROS_PM_CONTROL_GET_AFFINITY:
        return micros_pm_control_syscall_handle_trace(runtime, request);
    default:
        micros_pm_control_syscall_fail(runtime);
    }
}

enum micros_syscall_return micros_pm_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct micros_pm_control_request request;
    struct micros_pm_control_syscall_runtime runtime;
    enum micros_pm_control_authority_result authority;

    runtime.hart = hart;
    runtime.frame = frame;
    runtime.context = context;
    runtime.objects = context->objects;
    runtime.state = micros_pm_control_runtime_authoritative_state();
    runtime.bootstrap = micros_bootstrap_runtime_authoritative_state();
    runtime.registry = micros_ipc_runtime_authoritative_registry();
    runtime.handoff = NULL;
    runtime.ownership = NULL;
    runtime.grants = NULL;

    if (micros_pm_control_decode(arguments, &request) != MICROS_SYSCALL_ABI_OK) {
        return micros_pm_control_syscall_return_result(&runtime, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    authority = micros_pm_control_syscall_authority_resolve(
        runtime.state,
        runtime.bootstrap,
        runtime.registry,
        runtime.objects,
        context
    );
    if (authority == MICROS_PM_CONTROL_AUTHORITY_UNAUTHORIZED) {
        return micros_pm_control_syscall_return_result(&runtime, MICROS_SYSCALL_ABI_UNAUTHORIZED);
    }
    if (authority != MICROS_PM_CONTROL_AUTHORITY_AUTHORIZED) {
        micros_pm_control_syscall_fail(&runtime);
    }
    runtime.handoff = micros_vm_handoff_runtime_authoritative_state();
    runtime.ownership = micros_frame_ownership_runtime_ledger();
    runtime.grants = micros_grant_runtime_authoritative_registry();
    if (runtime.handoff == NULL || runtime.ownership == NULL || runtime.grants == NULL) {
        micros_pm_control_syscall_fail(&runtime);
    }
    if (!micros_pm_control_syscall_phase_is_ready(
            runtime.bootstrap->phase,
            runtime.handoff->phase,
            runtime.ownership->phase
        )) {
        return micros_pm_control_syscall_return_result(&runtime, MICROS_SYSCALL_ABI_STATE);
    }
    return dispatch_command(&runtime, &request);
}
