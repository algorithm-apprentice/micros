#include "kernel/vm/vm_handoff_syscall_internal.h"
#include "kernel/smp/smp_runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static enum syscall_abi_result decode_request(
    const struct syscall_arguments *arguments,
    uint32_t command,
    union vm_decoded_request *request
)
{
    switch (command) {
    case VM_HANDOFF_READY:
        return vm_handoff_decode(arguments, &request->ready);
    case VM_HANDOFF_MAP_TTY_UART:
        return vm_handoff_decode_tty_mapping(
            arguments,
            &request->tty_mapping
        );
    case VM_LOAD_BEGIN:
        return vm_load_begin_decode(
            arguments,
            &request->load_begin
        );
    case VM_SCRATCH_MAP:
        return vm_scratch_map_decode(
            arguments,
            &request->scratch_map
        );
    case VM_SCRATCH_COMMIT:
        return vm_scratch_commit_decode(
            arguments,
            &request->scratch_commit
        );
    case VM_LOAD_FREEZE:
        return vm_load_freeze_decode(
            arguments,
            &request->load_freeze
        );
    case VM_LOAD_ABORT:
        return vm_load_abort_decode(
            arguments,
            &request->load_abort
        );
    case VM_LOAD_COMMIT:
        return vm_load_commit_decode(
            arguments,
            &request->load_commit
        );
    case VM_EXIT_RELEASE:
        return vm_exit_release_decode(
            arguments,
            &request->exit_release
        );
    case VM_EXEC_SWAP:
        return vm_exec_swap_decode(
            arguments,
            &request->exec_swap
        );
    case VM_FORK_CLONE_STATIC:
        return vm_fork_clone_decode(
            arguments,
            &request->fork_clone
        );
    default:
        return SYSCALL_ABI_ARGUMENT;
    }
}

struct vm_handoff_syscall_authorities {
    struct vm_handoff_state *state;
    struct bootstrap_control_state *bootstrap;
    struct micros_endpoint_registry *registry;
    const struct micros_frame_ownership *ownership;
    const struct pm_control_state *pm;
};

static void require_current_vm_thread(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context
)
{
    const struct micros_thread *current_thread;

    if (
        thread_resolve(
            context->objects,
            context->current,
            &current_thread
        ) != KERNEL_OBJECT_OK
        || current_thread->owner.slot != context->process.slot
        || current_thread->owner.generation
            != context->process.generation
    ) {
        vm_handoff_syscall_panic(
            hart,
            frame,
            "vm-handoff-current"
        );
    }
}

static bool acquire_vm_authorities(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct vm_handoff_syscall_authorities *authorities
)
{
    authorities->state =
        vm_handoff_runtime_authoritative_state();
    authorities->bootstrap =
        bootstrap_runtime_authoritative_state();
    authorities->registry =
        ipc_runtime_authoritative_registry();
    if (
        !vm_handoff_syscall_vm_is_authorized(
            authorities->state,
            authorities->registry,
            context->objects,
            context
        )
    ) {
        return false;
    }
    authorities->ownership =
        frame_ownership_runtime_ledger();
    if (
        authorities->ownership == NULL
        || (
            authorities->bootstrap != NULL
            && authorities->bootstrap->transitions.entry_count
                > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        )
    ) {
        vm_handoff_syscall_fail(
            hart,
            frame,
            BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            authorities->state
        );
    }
    return true;
}

static enum micros_syscall_return dispatch_boot_command(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    uint32_t command,
    const union vm_decoded_request *request,
    const struct vm_handoff_syscall_authorities *authorities
)
{
    if (command == VM_HANDOFF_READY) {
        return vm_handoff_syscall_handle_ready(
            hart,
            frame,
            authorities->state,
            authorities->bootstrap,
            authorities->ownership,
            &request->ready
        );
    }
    return vm_handoff_syscall_handle_tty_mapping(
        hart,
        frame,
        context,
        authorities->state,
        authorities->bootstrap,
        authorities->registry,
        authorities->ownership,
        &request->tty_mapping
    );
}

static void require_post_handoff_runtime(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct vm_handoff_syscall_authorities *authorities
)
{
    authorities->pm = pm_control_runtime_state();
    if (
        vm_handoff_runtime_validate_command(
            authorities->bootstrap,
            authorities->registry,
            context->objects
        ) != VM_HANDOFF_OK
        || pm_control_runtime_validate_vm_command(
            authorities->bootstrap,
            authorities->registry,
            context->objects
        ) != PM_CONTROL_OK
    ) {
        vm_handoff_syscall_fail(
            hart,
            frame,
            BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            authorities->state
        );
    }
}

static enum micros_syscall_return dispatch_dynamic_command(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    uint32_t command,
    const union vm_decoded_request *request,
    const struct vm_handoff_syscall_authorities *authorities
)
{
    switch (command) {
    case VM_LOAD_BEGIN:
        return vm_handoff_syscall_handle_load_begin(
            hart,
            frame,
            context,
            authorities->state,
            authorities->pm,
            &request->load_begin
        );
    case VM_SCRATCH_MAP:
        return vm_handoff_syscall_handle_scratch_map(
            hart,
            frame,
            authorities->state,
            &request->scratch_map
        );
    case VM_SCRATCH_COMMIT:
        return vm_handoff_syscall_handle_scratch_commit(
            hart,
            frame,
            authorities->state,
            &request->scratch_commit
        );
    case VM_LOAD_FREEZE:
        return vm_handoff_syscall_handle_load_freeze(
            hart,
            frame,
            context,
            authorities->state,
            authorities->pm,
            &request->load_freeze
        );
    case VM_LOAD_ABORT:
        return vm_handoff_syscall_handle_load_abort(
            hart,
            frame,
            context,
            authorities->state,
            authorities->pm,
            &request->load_abort
        );
    case VM_LOAD_COMMIT:
        return vm_handoff_syscall_handle_load_commit(
            hart,
            frame,
            authorities->state,
            &request->load_commit
        );
    case VM_EXIT_RELEASE:
        return vm_handoff_syscall_handle_exit_release(
            hart,
            frame,
            authorities->state,
            &request->exit_release
        );
    case VM_EXEC_SWAP:
        return vm_handoff_syscall_handle_exec_swap(
            hart,
            frame,
            authorities->state,
            pm_control_runtime_authoritative_state(),
            &request->exec_swap
        );
    case VM_FORK_CLONE_STATIC:
        return vm_handoff_syscall_handle_fork_clone(
            hart,
            frame,
            context,
            authorities->state,
            authorities->registry,
            authorities->pm,
            &request->fork_clone
        );
    default:
        return vm_handoff_syscall_return_result(
            frame,
            SYSCALL_ABI_ARGUMENT
        );
    }
}

enum micros_syscall_return
vm_handoff_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    union vm_decoded_request request;
    struct vm_handoff_syscall_authorities authorities;
    uint32_t command;

    authorities.state = NULL;
    authorities.bootstrap = NULL;
    authorities.registry = NULL;
    authorities.ownership = NULL;
    authorities.pm = NULL;

    if (
        hart == NULL
        || frame == NULL
        || context == NULL
        || arguments == NULL
        || context->objects == NULL
    ) {
        vm_handoff_syscall_panic(hart, frame, "vm-handoff-argument");
    }
    if (
        vm_handoff_decode_command(arguments, &command)
            != SYSCALL_ABI_OK
    ) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_ARGUMENT);
    }
    if (
        decode_request(arguments, command, &request)
            != SYSCALL_ABI_OK
    ) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_ARGUMENT);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    require_current_vm_thread(hart, frame, context);
    if (!acquire_vm_authorities(
        hart,
        frame,
        context,
        &authorities
    )) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return vm_handoff_syscall_return_result(
            frame,
            SYSCALL_ABI_UNAUTHORIZED
        );
    }
    if (
        command == VM_HANDOFF_READY
        || command == VM_HANDOFF_MAP_TTY_UART
    ) {
        enum micros_syscall_return res = dispatch_boot_command(
            hart,
            frame,
            context,
            command,
            &request,
            &authorities
        );

        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return res;
    }
    if (
        !vm_handoff_syscall_post_handoff_phase_is_ready(
            authorities.bootstrap,
            authorities.state,
            authorities.ownership
        )
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_STATE);
    }
    require_post_handoff_runtime(hart, frame, context, &authorities);
    {
        enum micros_syscall_return res = dispatch_dynamic_command(
            hart,
            frame,
            context,
            command,
            &request,
            &authorities
        );

        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return res;
    }
}
