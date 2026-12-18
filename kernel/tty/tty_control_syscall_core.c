#include "kernel/tty/tty_control_syscall_core.h"

#include <stddef.h>
#include <stdint.h>

enum micros_tty_control_authority_result
micros_tty_control_syscall_authority_resolve(
    const struct micros_tty_handoff_runtime_state *state,
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct micros_syscall_context *context
)
{
    const struct micros_process *caller_process;
    const struct micros_thread *caller_thread;
    const struct micros_endpoint_record *endpoint;
    const struct micros_privilege_profile *profile;
    uint16_t ep_slot;

    if (bootstrap == NULL || registry == NULL || objects == NULL || context == NULL) {
        return MICROS_TTY_CONTROL_AUTHORITY_INVARIANT;
    }
    if (
        micros_process_resolve(objects, context->process, &caller_process)
            != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(objects, context->current, &caller_thread)
            != MICROS_KERNEL_OBJECT_OK
        || caller_thread->owner.slot != context->process.slot
        || caller_thread->owner.generation != context->process.generation
    ) {
        return MICROS_TTY_CONTROL_AUTHORITY_INVARIANT;
    }
    if (bootstrap->plan.console_service_id == 0U) {
        return state == NULL
            ? MICROS_TTY_CONTROL_AUTHORITY_UNAUTHORIZED
            : MICROS_TTY_CONTROL_AUTHORITY_INVARIANT;
    }
    if (state == NULL || state->service_id != MICROS_TTY_SERVICE_ID) {
        return MICROS_TTY_CONTROL_AUTHORITY_INVARIANT;
    }
    if (
        context->process.slot != state->process.slot
        || context->process.generation != state->process.generation
        || context->current.slot != state->thread.slot
        || context->current.generation != state->thread.generation
    ) {
        return MICROS_TTY_CONTROL_AUTHORITY_UNAUTHORIZED;
    }
    ep_slot = (uint16_t)(state->endpoint & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));
    if (
        ep_slot >= MICROS_PROCESS_CAPACITY
        || state->profile_id == 0U
        || state->profile_id >= MICROS_PRIVILEGE_PROFILE_CAPACITY
    ) {
        return MICROS_TTY_CONTROL_AUTHORITY_INVARIANT;
    }
    endpoint = &registry->endpoints[ep_slot];
    profile = &registry->profiles[state->profile_id];
    if (
        caller_process->primary_endpoint != state->endpoint
        || caller_process->privilege_profile != state->profile_id
        || endpoint->state != MICROS_ENDPOINT_STATE_ACTIVE
        || endpoint->value != state->endpoint
        || profile->id != state->profile_id
        || profile->kernel_operations != MICROS_KERNEL_OPERATION_TTY_CONTROL
    ) {
        return MICROS_TTY_CONTROL_AUTHORITY_INVARIANT;
    }
    return MICROS_TTY_CONTROL_AUTHORITY_AUTHORIZED;
}
