#include "kernel/tty/tty_handoff_runtime_internal.h"
#include "micros/work_observation.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/endpoint/endpoint_internal.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"

static bool process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static bool thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool tty_handoff_endpoint_matches_process(
    micros_endpoint_t endpoint,
    struct micros_process_handle process
)
{
    return (
        process.slot < MICROS_PROCESS_CAPACITY
        && process.generation != 0U
        && process.generation <= MICROS_PROCESS_GENERATION_MAX
        && endpoint == ((process.generation << MICROS_ENDPOINT_SLOT_BITS) | process.slot)
        && endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
    );
}

bool tty_handoff_identity_is_valid(
    const struct micros_tty_handoff_runtime_state *state
)
{
    return (
        state != NULL
        && state->service_id == MICROS_TTY_SERVICE_ID
        && state->image_id != 0U
        && state->profile_id == MICROS_PRIVILEGE_PROFILE_TTY
        && state->process.slot == MICROS_TTY_PROCESS_SLOT
        && tty_handoff_endpoint_matches_process(state->endpoint, state->process)
        && state->thread.slot < MICROS_THREAD_CAPACITY
        && state->thread.generation != 0U
        && state->root_physical_address != 0U
        && (state->root_physical_address % MICROS_SV39_PAGE_SIZE) == 0U
        && micros_tty_handoff_validate(&state->handoff) == MICROS_TTY_HANDOFF_OK
    );
}

const struct micros_bootstrap_binding *tty_handoff_matching_binding(
    const struct tty_handoff_context *context,
    const struct micros_bootstrap_control_state *bootstrap
)
{
    const struct micros_tty_handoff_runtime_state *state = &context->tty_handoff_state;
    const struct micros_bootstrap_binding *binding;
    const struct micros_bootstrap_manifest_entry *entry;

    if (bootstrap == NULL || !tty_handoff_identity_is_valid(state)) {
        return NULL;
    }
    binding = micros_bootstrap_control_find_binding(bootstrap, state->service_id);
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
        || entry->role_flags != MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER
        || entry->irq_source != micros_platform_uart_irq_source()
        || entry->device_base != micros_platform_uart_physical_base()
        || entry->device_length != micros_platform_uart_mapped_length()
    ) {
        return NULL;
    }
    return binding;
}

static bool tty_handoff_live_binding_matches(
    const struct tty_handoff_context *context,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_runtime_entry *transition
)
{
    const struct micros_tty_handoff_runtime_state *state = &context->tty_handoff_state;
    const struct micros_process *process;
    const struct micros_thread *thread;
    const struct micros_endpoint_record *endpoint;
    bool prepared;
    bool active;

    if (
        registry == NULL
        || objects == NULL
        || binding == NULL
        || transition == NULL
        || micros_process_resolve(objects, state->process, &process) != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(objects, state->thread, &thread) != MICROS_KERNEL_OBJECT_OK
        || process->address_space_root != state->root_physical_address
        || !process_handles_equal(thread->owner, state->process)
        || !thread->context_attached
    ) {
        return false;
    }
    if (
        context->tty_bootstrap_state != NULL
        && context->tty_bootstrap_state->phase == MICROS_BOOTSTRAP_PHASE_SEALED
        && state->handoff.console_phase == MICROS_TTY_CONSOLE_STARTING
        && process->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE
        && process->privilege_profile == 0U
        && process->endpoint_lifecycle_consumed
        && registry->endpoints[state->process.slot].state == MICROS_ENDPOINT_STATE_FREE
        && (thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0U
        && !thread->ready_linked
        && thread->scheduler_assigned
    ) {
        return true;
    }
    if (
        micros_endpoint_resolve_internal(registry, objects, state->endpoint, &endpoint)
            != MICROS_ENDPOINT_OK
        || process->primary_endpoint != state->endpoint
        || !process_handles_equal(endpoint->owner, state->process)
        || endpoint->value != state->endpoint
    ) {
        return false;
    }

    prepared = (
        transition->state == MICROS_BOOTSTRAP_SERVICE_PREPARED
        && transition->endpoint_state == MICROS_BOOTSTRAP_ENDPOINT_RESERVED
        && !transition->profile_installed
        && !transition->scheduler_assigned
        && transition->ready_deadline == 0U
        && process->privilege_profile == 0U
        && endpoint->state == MICROS_ENDPOINT_STATE_RESERVED
        && thread->runtime_flags == MICROS_THREAD_RTS_INACTIVE
        && !thread->scheduler_assigned
    );
    active = (
        (
            transition->state == MICROS_BOOTSTRAP_SERVICE_STARTING
            || transition->state == MICROS_BOOTSTRAP_SERVICE_READY
        )
        && transition->endpoint_state == MICROS_BOOTSTRAP_ENDPOINT_ACTIVE
        && transition->profile_installed
        && transition->scheduler_assigned
        && process->privilege_profile == state->profile_id
        && endpoint->state == MICROS_ENDPOINT_STATE_ACTIVE
        && thread->scheduler_assigned
        && thread->scheduler_priority == binding->scheduler_priority
        && thread->scheduler_preemptible == binding->scheduler_preemptible
        && thread->quantum_counter_ticks == binding->scheduler_quantum_counter_ticks
    );

    switch (state->handoff.console_phase) {
    case MICROS_TTY_CONSOLE_EARLY:
    case MICROS_TTY_CONSOLE_MAP_REQUESTED:
    case MICROS_TTY_CONSOLE_MAPPED:
        return prepared;
    case MICROS_TTY_CONSOLE_STARTING:
        if (
            context->tty_bootstrap_state != NULL
            && context->tty_bootstrap_state->phase == MICROS_BOOTSTRAP_PHASE_SEALED
            && transition->state == MICROS_BOOTSTRAP_SERVICE_READY
        ) {
            return active && state->handoff.deadline_armed && transition->ready_deadline == 0U;
        }
        return (
            active
            && transition->state == MICROS_BOOTSTRAP_SERVICE_STARTING
            && state->handoff.deadline_armed
            && transition->ready_deadline == state->handoff.deadline
        );
    case MICROS_TTY_CONSOLE_OWNED:
        if (!active) {
            return false;
        }
        if (transition->state == MICROS_BOOTSTRAP_SERVICE_STARTING) {
            return state->handoff.deadline_armed
                && transition->ready_deadline == state->handoff.deadline;
        }
        return !state->handoff.deadline_armed
            && state->handoff.deadline == 0U
            && transition->ready_deadline == 0U;
    case MICROS_TTY_CONSOLE_PANIC:
        return prepared || active;
    }
    return false;
}

bool micros_tty_handoff_runtime_role_ready(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    const struct tty_handoff_context *context = tty_handoff_context();

    return (
        context->tty_bootstrap_state != NULL
        && micros_tty_handoff_runtime_validate_bootstrap_binding(
            context->tty_bootstrap_state, registry, objects
        ) == MICROS_TTY_HANDOFF_OK
        && context->tty_handoff_state.handoff.console_phase == MICROS_TTY_CONSOLE_OWNED
        && (
            context->tty_handoff_state.handoff.route_phase == MICROS_TTY_ROUTE_IDLE
            || context->tty_handoff_state.handoff.route_phase == MICROS_TTY_ROUTE_IN_SERVICE
        )
    );
}

enum micros_tty_device_authority_status
micros_tty_handoff_runtime_device_authority(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_tty_device_authority *authority
)
{
    const struct tty_handoff_context *context = tty_handoff_context();
    const struct micros_tty_handoff_runtime_state *state = &context->tty_handoff_state;

    if (authority == NULL) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (state->service_id == 0U) {
        return MICROS_TTY_DEVICE_AUTHORITY_NONE;
    }
    if (!tty_handoff_identity_is_valid(state)) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (
        state->handoff.console_phase != MICROS_TTY_CONSOLE_MAPPED
        && state->handoff.console_phase != MICROS_TTY_CONSOLE_STARTING
        && state->handoff.console_phase != MICROS_TTY_CONSOLE_OWNED
    ) {
        return MICROS_TTY_DEVICE_AUTHORITY_NONE;
    }
    if (
        context->tty_bootstrap_state == NULL
        || micros_tty_handoff_runtime_validate(
            context->tty_bootstrap_state, registry, objects
        ) != MICROS_TTY_HANDOFF_OK
    ) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    *authority = (struct micros_tty_device_authority){
        .process = state->process,
        .root_physical_address = state->root_physical_address,
        .console_phase = state->handoff.console_phase,
    };
    return MICROS_TTY_DEVICE_AUTHORITY_ACTIVE;
}

enum micros_tty_handoff_error
micros_tty_handoff_runtime_validate_bootstrap_binding(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    const struct tty_handoff_context *context = tty_handoff_context();
    const struct micros_bootstrap_binding *binding;
    const struct micros_bootstrap_runtime_entry *transition;

    if (
        bootstrap == NULL
        || registry == NULL
        || objects == NULL
        || bootstrap->entry_count == 0U
        || bootstrap->entry_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || bootstrap->transitions.entry_count != bootstrap->entry_count
        || bootstrap != context->tty_bootstrap_state
    ) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    binding = tty_handoff_matching_binding(context, bootstrap);
    if (binding == NULL) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    transition = bootstrap_runtime_find_entry(
        &bootstrap->transitions, context->tty_handoff_state.service_id
    );
    if (
        transition == NULL
        || !tty_handoff_live_binding_matches(context, registry, objects, binding, transition)
        || micros_privilege_profile_allows_kernel_operation(
            registry, (uint8_t)context->tty_handoff_state.profile_id, 3
        ) != MICROS_ENDPOINT_OK
    ) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    return MICROS_TTY_HANDOFF_OK;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_validate(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    MICROS_TEST_WORK_HIT("boot02-tty-runtime", MICROS_WORK_OWNER_KERNEL_TTY,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    enum micros_tty_handoff_error error =
        micros_tty_handoff_runtime_validate_bootstrap_binding(bootstrap, registry, objects);

    if (error != MICROS_TTY_HANDOFF_OK) {
        return error;
    }
    return micros_endpoint_registry_validate_objects(registry, objects) == MICROS_ENDPOINT_OK
        ? MICROS_TTY_HANDOFF_OK
        : MICROS_TTY_HANDOFF_ERROR_INVARIANT;
}
