#include "kernel/vm/vm_handoff_syscall_internal.h"
#include "kernel/smp/smp_runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/sv39.h"

enum micros_syscall_return micros_vm_handoff_syscall_handle_load_begin(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct micros_vm_handoff_state *state,
    const struct micros_pm_control_state *pm,
    const struct micros_vm_load_begin_request *request
)
{
    struct micros_process_handle process;
    struct micros_vm_load_begin_plan load_plan;
    struct vm_fixed_object_plan output_plan;
    enum reservation_check_result reservation;
    enum vm_fixed_object_error object_error;
    enum micros_vm_handoff_error vm_error;
    enum micros_syscall_abi_result result;

    micros_vm_handoff_syscall_clear_bytes(&load_plan, sizeof(load_plan));
    micros_vm_handoff_syscall_clear_bytes(&output_plan, sizeof(output_plan));
    object_error = micros_vm_handoff_syscall_prepare_fixed_object(
        context->process,
        request->output_address,
        sizeof(struct micros_vm_load_begin_result),
        MICROS_SV39_PERMISSION_WRITE,
        &output_plan
    );
    if (object_error == VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
        return micros_vm_handoff_syscall_return_result(
            frame,
            MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (object_error != VM_FIXED_OBJECT_OK) {
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    reservation = micros_vm_handoff_syscall_check_reservation(
        pm,
        context->objects,
        request->process_reservation_token,
        NULL,
        true,
        &process
    );
    if (reservation == RESERVATION_CHECK_STATE) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    if (reservation != RESERVATION_CHECK_OK) {
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    vm_error = micros_vm_load_begin_preflight(
        state,
        request->process_reservation_token,
        process,
        true,
        &load_plan
    );
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_vm_load_begin_commit_prevalidated(state, &load_plan);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_vm_handoff_syscall_write_fixed_object_prevalidated(
        &output_plan,
        &load_plan.result
    );
    return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}

enum micros_syscall_return micros_vm_handoff_syscall_handle_load_commit(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct micros_vm_handoff_state *state,
    const struct micros_vm_load_commit_request *request
)
{
    enum micros_vm_handoff_error vm_error;
    enum micros_syscall_abi_result result;

    vm_error = micros_vm_load_commit_preflight(
        state,
        request->load_token,
        request->mapping_generation
    );
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_vm_load_commit_commit_prevalidated(state);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}

enum micros_syscall_return micros_vm_handoff_syscall_handle_scratch_map(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct micros_vm_handoff_state *state,
    const struct micros_vm_scratch_map_request *request
)
{
    struct micros_vm_scratch_plan scratch;
    struct micros_frame_vm_claim_plan ownership_plan;
    struct micros_user_address_space_vm_scratch_plan address_plan;
    enum micros_vm_handoff_error vm_error;
    enum micros_frame_ownership_error ownership_error;
    enum micros_user_address_space_error address_error;
    enum micros_syscall_abi_result result;

    micros_vm_handoff_syscall_clear_bytes(&scratch, sizeof(scratch));
    micros_vm_handoff_syscall_clear_bytes(&ownership_plan, sizeof(ownership_plan));
    micros_vm_handoff_syscall_clear_bytes(&address_plan, sizeof(address_plan));
    vm_error = micros_vm_scratch_map_preflight(
        state,
        micros_frame_ownership_runtime_ledger(),
        request,
        &scratch
    );
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    ownership_error = micros_frame_ownership_runtime_vm_claim_preflight(
        request->physical_address, &ownership_plan
    );
    if (ownership_error != MICROS_FRAME_OWNERSHIP_OK) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    address_error = micros_user_address_space_prepare_vm_scratch_mapping(
        state->process,
        state->root_physical_address,
        request->physical_address,
        &address_plan
    );
    if (address_error != MICROS_USER_ADDRESS_SPACE_OK) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_vm_scratch_map_bind_prevalidated(state, &scratch);
    micros_frame_ownership_runtime_vm_claim_commit_prevalidated(&ownership_plan);
    micros_user_address_space_commit_vm_scratch_mapping(&address_plan);
    micros_vm_scratch_map_finish_prevalidated(state);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}

enum micros_syscall_return micros_vm_handoff_syscall_handle_scratch_commit(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct micros_vm_handoff_state *state,
    const struct micros_vm_scratch_commit_request *request
)
{
    struct micros_vm_scratch_plan scratch;
    struct micros_user_address_space_vm_scratch_plan address_plan;
    enum micros_vm_handoff_error vm_error;
    enum micros_user_address_space_error address_error;
    enum micros_syscall_abi_result result;

    micros_vm_handoff_syscall_clear_bytes(&scratch, sizeof(scratch));
    micros_vm_handoff_syscall_clear_bytes(&address_plan, sizeof(address_plan));
    vm_error = micros_vm_scratch_commit_preflight(state, request, &scratch);
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    address_error = micros_user_address_space_prepare_vm_scratch_removal(
        state->process,
        state->root_physical_address,
        request->physical_address,
        &address_plan
    );
    if (address_error != MICROS_USER_ADDRESS_SPACE_OK) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_user_address_space_commit_vm_scratch_removal(&address_plan);
    micros_vm_scratch_commit_commit_prevalidated(state, &scratch);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}
