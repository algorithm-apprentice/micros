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
#include "kernel/smp/smp_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static enum pm_control_output_error translate_output(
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
    enum user_address_space_error error;

    if (
        process == NULL
        || retained_physical_address == NULL
        || contiguous_size == NULL
    ) {
        return PM_CONTROL_OUTPUT_ERROR_INVARIANT;
    }
    if (
        user_address < MICROS_USER_VIRTUAL_BASE
        || requested_size > USER_VIRTUAL_END
        || user_address > USER_VIRTUAL_END - requested_size
    ) {
        return PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    error = user_address_space_translate(
        *process,
        user_address,
        &physical_address,
        &permissions,
        &contiguous
    );
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (
        error == USER_ADDRESS_SPACE_ERROR_RANGE
        || error == USER_ADDRESS_SPACE_ERROR_PERMISSION
        || error == USER_ADDRESS_SPACE_ERROR_NOT_MAPPED
        || (error == USER_ADDRESS_SPACE_OK
            && (permissions & SV39_PERMISSION_WRITE) == 0U)
    ) {
        return PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT;
    }
    if (error != USER_ADDRESS_SPACE_OK || contiguous == 0U) {
        return PM_CONTROL_OUTPUT_ERROR_INVARIANT;
    }
    *retained_physical_address = (uintptr_t)physical_address;
    *contiguous_size = contiguous;
    return PM_CONTROL_OUTPUT_OK;
}

_Noreturn void pm_control_syscall_panic(
    const struct micros_pm_control_syscall_runtime *runtime,
    const char *reason
)
{
    TRAP_PANIC(
        runtime == NULL || runtime->hart == NULL ? 0U : runtime->hart->hardware_id,
        reason,
        runtime == NULL ? NULL : runtime->frame
    );
}

enum micros_syscall_return pm_control_syscall_return_result(
    const struct micros_pm_control_syscall_runtime *runtime,
    enum syscall_abi_result result
)
{
    runtime->frame->a0 = (uint64_t)(int64_t)result;
    return SYSCALL_RETURN_NORMAL;
}

_Noreturn void pm_control_syscall_fail(
    const struct micros_pm_control_syscall_runtime *runtime
)
{
    if (
        runtime->state != NULL
        && runtime->bootstrap != NULL
        && runtime->bootstrap->phase == BOOTSTRAP_PHASE_RUNNING
    ) {
        bootstrap_runtime_fail(
            BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            runtime->state->service_id,
            runtime->state->endpoint,
            0U
        );
    }
    pm_control_syscall_panic(runtime, "pm-control-invariant");
}

enum pm_control_output_error pm_control_syscall_prepare_output(
    const struct micros_pm_control_syscall_runtime *runtime,
    uint64_t user_address,
    struct pm_control_output_plan *plan
)
{
    return pm_control_output_prepare(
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
    struct pm_control_reserve_plan reserve;
    struct pm_control_output_plan output;
    enum pm_control_output_error output_error;
    enum pm_control_error control_error;
    bool empty;

    control_error = pm_control_runtime_reserve_preflight(runtime->state, runtime->handoff);
    if (control_error == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (control_error != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }
    output_error = pm_control_syscall_prepare_output(
        runtime, request->output_address, &output
    );
    if (output_error == PM_CONTROL_OUTPUT_ERROR_MEMORY_FAULT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_MEMORY_FAULT);
    }
    if (output_error != PM_CONTROL_OUTPUT_OK) {
        pm_control_syscall_fail(runtime);
    }
    control_error = pm_control_reserve_preflight(runtime->state, runtime->objects, &reserve);
    if (control_error == PM_CONTROL_ERROR_CAPACITY) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_CAPACITY);
    }
    if (control_error == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (control_error != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    empty = pm_control_runtime_slot_is_empty(
        runtime->handoff, runtime->ownership, runtime->registry, runtime->grants,
        reserve.process.slot
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (!empty) {
        pm_control_syscall_fail(runtime);
    }
    pm_control_reserve_commit_prevalidated(runtime->state, runtime->objects, &reserve);
    pm_control_output_commit_prevalidated(&output, &reserve.result);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_abort_reserved(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_abort_plan abort;
    enum pm_control_error control_error;
    bool empty;

    control_error = pm_control_runtime_abort_preflight(runtime->state, runtime->handoff);
    if (control_error == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (control_error != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }
    control_error = pm_control_abort_preflight(
        runtime->state, runtime->objects, request->transaction, &abort
    );
    if (control_error == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (control_error != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    empty = pm_control_runtime_slot_is_empty(
        runtime->handoff, runtime->ownership, runtime->registry, runtime->grants,
        abort.process.slot
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (!empty) {
        pm_control_syscall_fail(runtime);
    }
    pm_control_abort_commit_prevalidated(runtime->state, runtime->objects, &abort);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_activation(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_activate_plan activate;
    enum pm_control_error control_error;
    uint64_t rq_mask = micros_smp_online_slot_mask();

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    smp_rq_lock_mask(rq_mask);
    control_error = pm_control_activate_preflight(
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
    if (control_error == PM_CONTROL_ERROR_STATE) {
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (control_error != PM_CONTROL_OK) {
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        pm_control_syscall_fail(runtime);
    }
    pm_control_activate_commit_prevalidated(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff, &activate
    );
    smp_rq_unlock_mask(rq_mask);
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return dispatch_command(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    switch (request->command) {
    case PM_CONTROL_RESERVE:
        return handle_reserve(runtime, request);
    case PM_CONTROL_ABORT_RESERVED:
        return handle_abort_reserved(runtime, request);
    case PM_CONTROL_PREPARE_EXECUTION:
    case PM_CONTROL_PREPARE_FORK:
    case PM_CONTROL_ABORT_PREPARED:
        return pm_control_syscall_handle_execution(runtime, request);
    case PM_CONTROL_ACTIVATE:
        return handle_activation(runtime, request);
    case PM_CONTROL_EXIT_BEGIN:
    case PM_CONTROL_EXIT_DETACH:
    case PM_CONTROL_RELEASE_EXITED_PROCESS:
    case PM_CONTROL_FAULT_DEQUEUE:
    case PM_CONTROL_SERVICE_REINCARNATE:
        return pm_control_syscall_handle_exit(runtime, request);
    case PM_CONTROL_EXEC_BEGIN:
    case PM_CONTROL_EXEC_FINISH:
        return pm_control_syscall_handle_exec(runtime, request);
    case PM_CONTROL_SIGNAL_STAGE:
    case PM_CONTROL_SIGNAL_RETURN:
    case PM_CONTROL_SIGNAL_STOP:
    case PM_CONTROL_KILL_BEGIN:
    case PM_CONTROL_CLOCK_READ:
    case PM_CONTROL_TIMER_ARM:
        return pm_control_syscall_handle_signal(runtime, request);
    case PM_CONTROL_RUSAGE_READ:
    case PM_CONTROL_TRACE_REGS:
    case PM_CONTROL_TRACE_MEM:
    case PM_CONTROL_TRACE_RESUME:
    case PM_CONTROL_SHUTDOWN:
    case PM_CONTROL_QUERY_LOAD:
    case PM_CONTROL_SYSTEM_SNAPSHOT:
    case PM_CONTROL_SET_PRIORITY:
    case PM_CONTROL_TRACE_SYSCALL:
    case PM_CONTROL_SET_AFFINITY:
    case PM_CONTROL_GET_AFFINITY:
        return pm_control_syscall_handle_trace(runtime, request);
    default:
        pm_control_syscall_fail(runtime);
    }
}

enum micros_syscall_return pm_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    struct micros_pm_control_request request;
    struct micros_pm_control_syscall_runtime runtime;
    enum pm_control_authority_result authority;

    runtime.hart = hart;
    runtime.frame = frame;
    runtime.context = context;
    runtime.objects = context->objects;
    runtime.state = pm_control_runtime_authoritative_state();
    runtime.bootstrap = bootstrap_runtime_authoritative_state();
    runtime.registry = ipc_runtime_authoritative_registry();
    runtime.handoff = NULL;
    runtime.ownership = NULL;
    runtime.grants = NULL;

    if (pm_control_decode(arguments, &request) != SYSCALL_ABI_OK) {
        return pm_control_syscall_return_result(&runtime, SYSCALL_ABI_ARGUMENT);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    authority = pm_control_syscall_authority_resolve(
        runtime.state,
        runtime.bootstrap,
        runtime.registry,
        runtime.objects,
        context
    );
    if (authority == PM_CONTROL_AUTHORITY_UNAUTHORIZED) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return pm_control_syscall_return_result(&runtime, SYSCALL_ABI_UNAUTHORIZED);
    }
    if (authority != PM_CONTROL_AUTHORITY_AUTHORIZED) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        pm_control_syscall_fail(&runtime);
    }
    runtime.handoff = vm_handoff_runtime_authoritative_state();
    runtime.ownership = frame_ownership_runtime_ledger();
    runtime.grants = grant_runtime_authoritative_registry();
    if (runtime.handoff == NULL || runtime.ownership == NULL || runtime.grants == NULL) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        pm_control_syscall_fail(&runtime);
    }
    if (!pm_control_syscall_phase_is_ready(
            runtime.bootstrap->phase,
            runtime.handoff->phase,
            runtime.ownership->phase
        )) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return pm_control_syscall_return_result(&runtime, SYSCALL_ABI_STATE);
    }
    {
        enum micros_syscall_return ret = dispatch_command(&runtime, &request);

        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return ret;
    }
}
