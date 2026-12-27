#include "kernel/tty/tty_handoff_runtime_internal.h"
#include "micros/work_observation.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/endpoint/endpoint_internal.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"

#ifndef MICROS_ENABLE_KERNEL_VALIDATORS
#define MICROS_ENABLE_KERNEL_VALIDATORS 1
#endif

static bool process_handles_equal(
    struct process_handle left,
    struct process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static bool thread_handles_equal(
    struct thread_handle left,
    struct thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool tty_handoff_endpoint_matches_process(
    endpoint_t endpoint,
    struct process_handle process
)
{
    return (
        process.slot < PROCESS_CAPACITY
        && process.generation != 0U
        && process.generation <= PROCESS_GENERATION_MAX
        && endpoint == ((process.generation << ENDPOINT_SLOT_BITS) | process.slot)
        && endpoint != ENDPOINT_NONE
        && endpoint != ENDPOINT_ANY
    );
}

bool tty_handoff_identity_is_valid(
    const struct tty_handoff_runtime_state *state
)
{
    return (
        state != NULL
        && state->service_id == TTY_SERVICE_ID
        && state->image_id != 0U
        && state->profile_id == PRIVILEGE_PROFILE_TTY
        && state->process.slot == TTY_PROCESS_SLOT
        && tty_handoff_endpoint_matches_process(state->endpoint, state->process)
        && state->thread.slot < THREAD_CAPACITY
        && state->thread.generation != 0U
        && state->root_physical_address != 0U
        && (state->root_physical_address % SV39_PAGE_SIZE) == 0U
        && tty_handoff_validate(&state->handoff) == TTY_HANDOFF_OK
    );
}

const struct bootstrap_binding *tty_handoff_matching_binding(
    const struct tty_handoff_context *context,
    const struct bootstrap_control_state *bootstrap
)
{
    const struct tty_handoff_runtime_state *state = &context->tty_handoff_state;
    const struct bootstrap_binding *binding;
    const struct bootstrap_manifest_entry *entry;

    if (bootstrap == NULL || !tty_handoff_identity_is_valid(state)) {
        return NULL;
    }
    binding = bootstrap_control_find_binding(bootstrap, state->service_id);
    if (binding == NULL || binding->manifest_index >= bootstrap->entry_count) {
        return NULL;
    }
    entry = &bootstrap->manifest.entries[binding->manifest_index];
    if (
        bootstrap->plan.console_service_id != state->service_id
        || binding->service_id != state->service_id
        || binding->endpoint != state->endpoint
        || binding->root != state->root_physical_address
        || !process_handles_equal(binding->process, state->process)
        || !thread_handles_equal(binding->thread, state->thread)
        || entry->service_id != state->service_id
        || entry->image_id != state->image_id
        || entry->process_slot != state->process.slot
        || entry->profile_id != state->profile_id
        || entry->role_flags != BOOTSTRAP_ROLE_CONSOLE_OWNER
        || entry->irq_source != platform_uart_irq_source()
        || entry->device_base != platform_uart_physical_base()
        || entry->device_length != platform_uart_mapped_length()
    ) {
        return NULL;
    }
    return binding;
}

static bool tty_handoff_live_binding_matches(
    const struct tty_handoff_context *context,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const struct bootstrap_binding *binding,
    const struct bootstrap_runtime_entry *transition
)
{
    const struct tty_handoff_runtime_state *state = &context->tty_handoff_state;
    const struct process *process;
    const struct thread *thread;
    const struct endpoint_record *endpoint;
    bool prepared;
    bool active;

    if (
        registry == NULL
        || objects == NULL
        || binding == NULL
        || transition == NULL
        || process_resolve(objects, state->process, &process) != KERNEL_OBJECT_OK
        || thread_resolve(objects, state->thread, &thread) != KERNEL_OBJECT_OK
        || process->address_space_root != state->root_physical_address
        || !process_handles_equal(thread->owner, state->process)
        || !thread->context_attached
    ) {
        return false;
    }
    if (
        context->tty_bootstrap_state != NULL
        && context->tty_bootstrap_state->phase == BOOTSTRAP_PHASE_SEALED
        && state->handoff.console_phase == TTY_CONSOLE_STARTING
        && process->primary_endpoint == PROCESS_ENDPOINT_NONE
        && process->privilege_profile == 0U
        && process->endpoint_lifecycle_consumed
        && registry->endpoints[state->process.slot].state == ENDPOINT_STATE_FREE
        && (thread->runtime_flags & THREAD_RTS_INACTIVE) != 0U
        && !thread->ready_linked
        && thread->scheduler_assigned
    ) {
        return true;
    }
    if (
        endpoint_resolve_internal(registry, objects, state->endpoint, &endpoint)
            != ENDPOINT_OK
        || process->primary_endpoint != state->endpoint
        || !process_handles_equal(endpoint->owner, state->process)
        || endpoint->value != state->endpoint
    ) {
        return false;
    }

    prepared = (
        transition->state == BOOTSTRAP_SERVICE_PREPARED
        && transition->endpoint_state == BOOTSTRAP_ENDPOINT_RESERVED
        && !transition->profile_installed
        && !transition->scheduler_assigned
        && transition->ready_deadline == 0U
        && process->privilege_profile == 0U
        && endpoint->state == ENDPOINT_STATE_RESERVED
        && thread->runtime_flags == THREAD_RTS_INACTIVE
        && !thread->scheduler_assigned
    );
    active = (
        (
            transition->state == BOOTSTRAP_SERVICE_STARTING
            || transition->state == BOOTSTRAP_SERVICE_READY
        )
        && transition->endpoint_state == BOOTSTRAP_ENDPOINT_ACTIVE
        && transition->profile_installed
        && transition->scheduler_assigned
        && process->privilege_profile == state->profile_id
        && endpoint->state == ENDPOINT_STATE_ACTIVE
        && thread->scheduler_assigned
        && thread->scheduler_priority == binding->scheduler_priority
        && thread->scheduler_preemptible == binding->scheduler_preemptible
        && thread->quantum_counter_ticks == binding->scheduler_quantum_counter_ticks
    );

    switch (state->handoff.console_phase) {
    case TTY_CONSOLE_EARLY:
    case TTY_CONSOLE_MAP_REQUESTED:
    case TTY_CONSOLE_MAPPED:
        return prepared;
    case TTY_CONSOLE_STARTING:
        if (
            context->tty_bootstrap_state != NULL
            && context->tty_bootstrap_state->phase == BOOTSTRAP_PHASE_SEALED
            && transition->state == BOOTSTRAP_SERVICE_READY
        ) {
            return active && state->handoff.deadline_armed && transition->ready_deadline == 0U;
        }
        return (
            active
            && transition->state == BOOTSTRAP_SERVICE_STARTING
            && state->handoff.deadline_armed
            && transition->ready_deadline == state->handoff.deadline
        );
    case TTY_CONSOLE_OWNED:
        if (!active) {
            return false;
        }
        if (transition->state == BOOTSTRAP_SERVICE_STARTING) {
            return state->handoff.deadline_armed
                && transition->ready_deadline == state->handoff.deadline;
        }
        return !state->handoff.deadline_armed
            && state->handoff.deadline == 0U
            && transition->ready_deadline == 0U;
    case TTY_CONSOLE_PANIC:
        return prepared || active;
    }
    return false;
}

bool tty_handoff_runtime_role_ready(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects
)
{
    const struct tty_handoff_context *context = tty_handoff_context();

    return (
        context->tty_bootstrap_state != NULL
        && tty_handoff_runtime_validate_bootstrap_binding(
            context->tty_bootstrap_state, registry, objects
        ) == TTY_HANDOFF_OK
        && context->tty_handoff_state.handoff.console_phase == TTY_CONSOLE_OWNED
        && (
            context->tty_handoff_state.handoff.route_phase == TTY_ROUTE_IDLE
            || context->tty_handoff_state.handoff.route_phase == TTY_ROUTE_IN_SERVICE
        )
    );
}

enum tty_device_authority_status
tty_handoff_runtime_device_authority(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct tty_device_authority *authority
)
{
    const struct tty_handoff_context *context = tty_handoff_context();
    const struct tty_handoff_runtime_state *state = &context->tty_handoff_state;

    if (authority == NULL) {
        return TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (state->service_id == 0U) {
        return TTY_DEVICE_AUTHORITY_NONE;
    }
    if (!tty_handoff_identity_is_valid(state)) {
        return TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (
        state->handoff.console_phase != TTY_CONSOLE_MAPPED
        && state->handoff.console_phase != TTY_CONSOLE_STARTING
        && state->handoff.console_phase != TTY_CONSOLE_OWNED
    ) {
        return TTY_DEVICE_AUTHORITY_NONE;
    }
    if (
        context->tty_bootstrap_state == NULL
        || tty_handoff_runtime_validate(
            context->tty_bootstrap_state, registry, objects
        ) != TTY_HANDOFF_OK
    ) {
        return TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    *authority = (struct tty_device_authority){
        .process = state->process,
        .root_physical_address = state->root_physical_address,
        .console_phase = state->handoff.console_phase,
    };
    return TTY_DEVICE_AUTHORITY_ACTIVE;
}

enum tty_handoff_error
tty_handoff_runtime_validate_bootstrap_binding(
    const struct bootstrap_control_state *bootstrap,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects
)
{
    const struct tty_handoff_context *context = tty_handoff_context();
    const struct bootstrap_binding *binding;
    const struct bootstrap_runtime_entry *transition;

    if (
        bootstrap == NULL
        || registry == NULL
        || objects == NULL
        || bootstrap->entry_count == 0U
        || bootstrap->entry_count > BOOTSTRAP_SERVICE_CAPACITY
        || bootstrap->transitions.entry_count != bootstrap->entry_count
        || bootstrap != context->tty_bootstrap_state
    ) {
        return TTY_HANDOFF_ERROR_INVARIANT;
    }
    binding = tty_handoff_matching_binding(context, bootstrap);
    if (binding == NULL) {
        return TTY_HANDOFF_ERROR_INVARIANT;
    }
    transition = bootstrap_runtime_find_entry(
        &bootstrap->transitions, context->tty_handoff_state.service_id
    );
    if (
        transition == NULL
        || !tty_handoff_live_binding_matches(context, registry, objects, binding, transition)
        || privilege_profile_allows_kernel_operation(
            registry, (uint8_t)context->tty_handoff_state.profile_id, 3
        ) != ENDPOINT_OK
    ) {
        return TTY_HANDOFF_ERROR_INVARIANT;
    }
    return TTY_HANDOFF_OK;
}

enum tty_handoff_error tty_handoff_runtime_validate(
    const struct bootstrap_control_state *bootstrap,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects
)
{
#if !MICROS_ENABLE_KERNEL_VALIDATORS
    if (bootstrap == NULL || registry == NULL || objects == NULL) {
        return TTY_HANDOFF_ERROR_ARGUMENT;
    }
    return tty_handoff_runtime_state() != NULL ? TTY_HANDOFF_OK : TTY_HANDOFF_ERROR_INVARIANT;
#else
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    TEST_WORK_HIT("boot02-tty-runtime", WORK_OWNER_KERNEL_TTY,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    enum tty_handoff_error error =
        tty_handoff_runtime_validate_bootstrap_binding(bootstrap, registry, objects);

    if (error != TTY_HANDOFF_OK) {
        return error;
    }
    return endpoint_registry_validate_objects(registry, objects) == ENDPOINT_OK
        ? TTY_HANDOFF_OK
        : TTY_HANDOFF_ERROR_INVARIANT;
#endif
}
