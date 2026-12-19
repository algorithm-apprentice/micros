#include "kernel/vm/vm_handoff_syscall_internal.h"
#include "kernel/smp/smp_runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static void prepare_frozen_abort_release(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct vm_handoff_state *state,
    struct micros_process_handle process,
    struct vm_abort_command_plans *plans
)
{
    uint64_t data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    size_t index;

    vm_handoff_syscall_clear_bytes(
        data_frames,
        sizeof(data_frames)
    );
    if (micros_user_address_space_prepare_vm_teardown(
        process,
        plans->action.root_physical_address,
        plans->action.table_frames,
        plans->action.entries,
        plans->action.entry_count,
        &plans->teardown
    ) != MICROS_USER_ADDRESS_SPACE_OK) {
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    for (index = 0; index < plans->action.entry_count; ++index) {
        data_frames[index] =
            plans->action.entries[index].physical_address;
    }
    if (micros_frame_ownership_runtime_vm_release_process_preflight(
        process,
        data_frames,
        plans->action.entry_count,
        plans->action.table_frames,
        &plans->process
    ) != MICROS_FRAME_OWNERSHIP_OK) {
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
}

static void prepare_loading_abort_release(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct vm_handoff_state *state,
    struct vm_abort_command_plans *plans
)
{
    uint64_t data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    size_t data_frame_count = plans->action.entry_count;
    size_t index;

    vm_handoff_syscall_clear_bytes(
        data_frames,
        sizeof(data_frames)
    );
    for (index = 0; index < plans->action.entry_count; ++index) {
        data_frames[index] =
            plans->action.entries[index].physical_address;
    }
    if (plans->action.scratch_mapped) {
        if (data_frame_count >= MICROS_APPLICATION_RESIDENT_PAGE_MAX) {
            vm_handoff_syscall_fail(
                hart,
                frame,
                MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
                state
            );
        }
        data_frames[data_frame_count] =
            plans->action.scratch_physical_address;
        ++data_frame_count;
        if (micros_user_address_space_prepare_vm_scratch_removal(
            state->process,
            state->root_physical_address,
            plans->action.scratch_physical_address,
            &plans->scratch
        ) != MICROS_USER_ADDRESS_SPACE_OK) {
            vm_handoff_syscall_fail(
                hart,
                frame,
                MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
                state
            );
        }
    }
    if (micros_frame_ownership_runtime_vm_release_transferable_preflight(
        data_frames,
        data_frame_count,
        &plans->transferable
    ) != MICROS_FRAME_OWNERSHIP_OK) {
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
}

static void commit_abort_release(
    struct vm_handoff_state *state,
    struct vm_abort_command_plans *plans
)
{
    if (plans->action.frozen) {
        micros_user_address_space_commit_vm_teardown_prevalidated(
            &plans->teardown
        );
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_frame_ownership_runtime_vm_release_process_commit_prevalidated(
            &plans->process
        );
        vm_load_abort_commit_prevalidated(state);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    } else {
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        if (plans->action.scratch_mapped) {
            micros_user_address_space_commit_vm_scratch_removal(
                &plans->scratch
            );
        }
        micros_frame_ownership_runtime_vm_release_transferable_commit_prevalidated(
            &plans->transferable
        );
        vm_load_abort_commit_prevalidated(state);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    }
}

enum micros_syscall_return vm_handoff_syscall_handle_load_abort(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct vm_handoff_state *state,
    const struct pm_control_state *pm,
    const struct vm_load_abort_request *request
)
{
    struct vm_abort_command_plans *plans = &vm_handoff_syscall_plans()->abort;
    struct micros_process_handle reserved_process;
    enum vm_handoff_error vm_error;
    enum reservation_check_result reservation;
    enum micros_syscall_abi_result result;

    vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    vm_error = vm_load_abort_preflight(
        state,
        request->load_token,
        request->mapping_generation,
        &plans->action
    );
    if (vm_error != VM_HANDOFF_OK) {
        vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        if (vm_handoff_syscall_map_error(vm_error, &result)) {
            return vm_handoff_syscall_return_result(frame, result);
        }
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    reservation = vm_handoff_syscall_check_reservation(
        pm,
        context->objects,
        state->load.process_reservation_token,
        &plans->action.process,
        !plans->action.frozen,
        &reserved_process
    );
    if (reservation == RESERVATION_CHECK_STATE) {
        vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return vm_handoff_syscall_return_result(
            frame,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    if (reservation != RESERVATION_CHECK_OK) {
        vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    if (plans->action.frozen) {
        prepare_frozen_abort_release(
            hart,
            frame,
            state,
            reserved_process,
            plans
        );
    } else {
        prepare_loading_abort_release(hart, frame, state, plans);
    }
    commit_abort_release(state, plans);
    vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    return vm_handoff_syscall_return_result(
        frame,
        MICROS_SYSCALL_ABI_OK
    );
}

enum micros_syscall_return vm_handoff_syscall_handle_exit_release(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct vm_handoff_state *state,
    const struct vm_exit_release_request *request
)
{
    struct vm_exit_release_command_plans *plans =
        &vm_handoff_syscall_plans()->exit_release;
    enum vm_handoff_error vm_error;
    enum micros_user_address_space_error address_error;
    enum micros_frame_ownership_error ownership_error;
    enum micros_syscall_abi_result result;
    size_t index;

    vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    vm_error = vm_exit_release_preflight(
        state,
        request->exit_token,
        request->load_token,
        request->mapping_generation,
        &plans->action
    );
    if (vm_error != VM_HANDOFF_OK) {
        vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        if (vm_handoff_syscall_map_error(vm_error, &result)) {
            return vm_handoff_syscall_return_result(frame, result);
        }
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    address_error = micros_user_address_space_prepare_vm_teardown(
        plans->action.process,
        plans->action.root_physical_address,
        plans->action.table_frames,
        plans->action.entries,
        plans->action.entry_count,
        &plans->address_plan
    );
    if (address_error != MICROS_USER_ADDRESS_SPACE_OK) {
        vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    for (index = 0; index < plans->action.entry_count; ++index) {
        plans->data_frames[index] =
            plans->action.entries[index].physical_address;
    }
    ownership_error =
        micros_frame_ownership_runtime_vm_release_process_preflight(
            plans->action.process,
            plans->data_frames,
            plans->action.entry_count,
            plans->action.table_frames,
            &plans->ownership_plan
        );
    if (ownership_error != MICROS_FRAME_OWNERSHIP_OK) {
        vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }

    micros_user_address_space_commit_vm_teardown_prevalidated(
        &plans->address_plan
    );
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_vm_release_process_commit_prevalidated(
        &plans->ownership_plan
    );
    vm_exit_release_commit_prevalidated(
        state,
        plans->action.process
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    return vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}
