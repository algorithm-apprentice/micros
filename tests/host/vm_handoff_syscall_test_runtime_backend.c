#include "vm_handoff_syscall_test_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

const struct bootstrap_control_state *
micros_bootstrap_runtime_state(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return &fixture->bootstrap;
}

struct bootstrap_control_state *
bootstrap_runtime_authoritative_state(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return &fixture->bootstrap;
}

enum bootstrap_error bootstrap_runtime_validate(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return BOOTSTRAP_OK;
}

enum bootstrap_error
bootstrap_runtime_validate_vm_prepared(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return BOOTSTRAP_OK;
}

_Noreturn void bootstrap_runtime_fail(
    enum bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    endpoint_t endpoint,
    uint64_t detail
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    (void)service_id;
    (void)endpoint;
    (void)detail;
    fixture->failure_reason = reason;
    if (fixture->panic_armed) {
        longjmp(fixture->panic_target, 1);
    }
    abort();
}

const struct bootstrap_binding *
bootstrap_control_find_binding(
    const struct bootstrap_control_state *state,
    uint32_t service_id
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return bootstrap_control_find_binding_bounded(
        state,
        service_id
    );
}

struct vm_handoff_state *
vm_handoff_runtime_authoritative_state(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return &fixture->vm_state;
}

const struct vm_handoff_state *
vm_handoff_runtime_state(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return &fixture->vm_state;
}

enum vm_handoff_error vm_handoff_runtime_validate(
    const struct bootstrap_control_state *state,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *kernel_objects
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return (
        state == &fixture->bootstrap
        && endpoint_registry == &fixture->registry
        && kernel_objects == &fixture->objects
    ) ? VM_HANDOFF_OK : VM_HANDOFF_ERROR_INVARIANT;
}

const struct pm_control_state *
pm_control_runtime_state(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return &fixture->pm_state;
}

struct pm_control_state *
pm_control_runtime_authoritative_state(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    return &fixture->pm_state;
}

void pm_control_exec_mark_swapped_prevalidated(
    struct pm_control_state *state,
    uint64_t final_load_token
)
{
    state->exec.phase = PM_CONTROL_EXEC_SWAPPED;
    state->exec.final_load_token = final_load_token;
}

enum vm_handoff_error vm_handoff_runtime_validate_command(
    const struct bootstrap_control_state *state,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *kernel_objects
)
{
    /* Retain this legacy dispatch seam; VM01 authority evidence uses the real owners and guest. */
    return vm_handoff_runtime_validate(state, endpoint_registry, kernel_objects);
}

enum pm_control_error pm_control_state_validate(
    const struct pm_control_state *state
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return (
        state == &fixture->pm_state
        && state->service_id == 3
        && (
            state->active_transaction == 0
                ? state->reserved_process.slot == 0
                    && state->reserved_process.generation == 0
                : state->active_transaction
                    == state->last_transaction
                    && vm_handoff_syscall_test_process_handles_equal(
                        state->reserved_process,
                        fixture->child_process
                    )
        )
    ) ? PM_CONTROL_OK
      : PM_CONTROL_ERROR_INVARIANT;
}

enum pm_control_error pm_control_runtime_validate(
    const struct bootstrap_control_state *state,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *kernel_objects
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return (
        state == &fixture->bootstrap
        && endpoint_registry == &fixture->registry
        && kernel_objects == &fixture->objects
    ) ? PM_CONTROL_OK
      : PM_CONTROL_ERROR_INVARIANT;
}

struct micros_endpoint_registry *
ipc_runtime_authoritative_registry(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return &fixture->registry;
}

enum pm_control_error pm_control_runtime_validate_vm_command(
    const struct bootstrap_control_state *state,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *kernel_objects
)
{
    return pm_control_runtime_validate(state, endpoint_registry, kernel_objects);
}

const struct micros_frame_ownership *
frame_ownership_runtime_ledger(void)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return &fixture->ownership;
}

enum kernel_object_error process_resolve(
    const struct micros_kernel_objects *kernel_objects,
    struct micros_process_handle handle,
    const struct micros_process **process
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    if (kernel_objects != &fixture->objects || process == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (vm_handoff_syscall_test_process_handles_equal(handle, fixture->vm_process)) {
        *process = &fixture->vm_process_record;
        return KERNEL_OBJECT_OK;
    }
    if (vm_handoff_syscall_test_process_handles_equal(handle, fixture->foreign_process)) {
        *process = &fixture->foreign_process_record;
        return KERNEL_OBJECT_OK;
    }
    if (vm_handoff_syscall_test_process_handles_equal(handle, fixture->child_process)) {
        *process = &fixture->child_process_record;
        return KERNEL_OBJECT_OK;
    }
    return KERNEL_OBJECT_ERROR_STALE;
}

enum kernel_object_error thread_resolve(
    const struct micros_kernel_objects *kernel_objects,
    struct micros_thread_handle handle,
    const struct micros_thread **thread
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    if (kernel_objects != &fixture->objects || thread == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (vm_handoff_syscall_test_thread_handles_equal(handle, fixture->vm_thread)) {
        *thread = &fixture->vm_thread_record;
        return KERNEL_OBJECT_OK;
    }
    if (vm_handoff_syscall_test_thread_handles_equal(handle, fixture->launcher_thread)) {
        *thread = &fixture->launcher_thread_record;
        return KERNEL_OBJECT_OK;
    }
    if (vm_handoff_syscall_test_thread_handles_equal(handle, fixture->foreign_thread)) {
        *thread = &fixture->foreign_thread_record;
        return KERNEL_OBJECT_OK;
    }
    return KERNEL_OBJECT_ERROR_STALE;
}

bool thread_ipc_state_is_clear(
    const struct micros_thread *thread
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return (
        thread != NULL
        && thread->ipc_queue_kind == IPC_QUEUE_NONE
        && thread->ipc_next.slot == 0
        && thread->ipc_next.generation == 0
        && vm_handoff_syscall_test_bytes_are_zero(
            &thread->ipc_outbound_message,
            sizeof(thread->ipc_outbound_message)
        )
        && thread->ipc_send_destination == 0
        && thread->ipc_receive_source == 0
        && thread->ipc_receive_buffer == 0
        && !thread->ipc_delivery_pending
        && vm_handoff_syscall_test_bytes_are_zero(
            &thread->ipc_inbound_message,
            sizeof(thread->ipc_inbound_message)
        )
        && thread->ipc_staged_result == IPC_OK
        && thread->ipc_reply_token == 0
        && thread->ipc_reply_callee == 0
        && thread->ipc_reply_phase == IPC_REPLY_PHASE_NONE
        && thread->ipc_request_receiver.slot == 0
        && thread->ipc_request_receiver.generation == 0
    );
}

bool ipc_thread_has_staged_kernel_notification(
    const struct micros_thread *thread
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return (
        thread != NULL
        && thread->ipc_delivery_pending
        && thread->ipc_staged_result == IPC_OK
        && thread->ipc_inbound_message.source
            == ENDPOINT_NONE
        && thread->ipc_inbound_message.type
            == IPC_TYPE_KERNEL_NOTIFICATION
    );
}

enum micros_endpoint_error endpoint_resolve_active(
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *kernel_objects,
    endpoint_t endpoint,
    const struct endpoint_record **record
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    if (
        endpoint_registry != &fixture->registry
        || kernel_objects != &fixture->objects
        || record == NULL
    ) {
        return ENDPOINT_ERROR_STALE;
    }
    if (endpoint == fixture->vm_endpoint) {
        *record = &fixture->vm_endpoint_record;
    } else if (endpoint == fixture->launcher_endpoint) {
        *record = &fixture->launcher_endpoint_record;
    } else {
        return ENDPOINT_ERROR_STALE;
    }
    return ENDPOINT_OK;
}

enum micros_endpoint_error
privilege_profile_allows_kernel_operation(
    const struct micros_endpoint_registry *endpoint_registry,
    uint8_t profile_id,
    uint8_t operation
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    return (
        endpoint_registry == &fixture->registry
        && profile_id == TEST_VM_PROFILE_ID
        && operation == 1
    ) ? ENDPOINT_OK : ENDPOINT_ERROR_UNAUTHORIZED;
}

#include "kernel/smp/smp_runtime.h"

void smp_domain_lock_acquire(uint32_t domain)
{
    (void)domain;
}

void smp_domain_lock_release(uint32_t domain)
{
    (void)domain;
}

uint64_t micros_smp_online_slot_mask(void)
{
    return 1U;
}

void smp_rq_lock_mask(uint64_t slot_mask)
{
    (void)slot_mask;
}

void smp_rq_unlock_mask(uint64_t slot_mask)
{
    (void)slot_mask;
}

_Noreturn void micros_trap_panic_entry(
    uintptr_t hart_id,
    const char *reason,
    const char *file,
    uint32_t line,
    const struct micros_trap_frame *trap_frame
)
{
    struct vm_handoff_syscall_test_context *fixture =
        vm_handoff_syscall_test_context();

    (void)fixture;

    (void)hart_id;
    (void)reason;
    (void)file;
    (void)line;
    (void)trap_frame;
    if (fixture->panic_armed) {
        longjmp(fixture->panic_target, 1);
    }
    abort();
}
