#include "kernel/tty/tty_handoff_runtime_internal.h"
#include "micros/work_observation.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"

static bool tty_handoff_process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return (
        left.slot == right.slot
        && left.generation == right.generation
    );
}

static bool tty_handoff_thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return (
        left.slot == right.slot
        && left.generation == right.generation
    );
}

bool tty_handoff_endpoint_matches_process(
    micros_endpoint_t endpoint,
    struct micros_process_handle process
)
{
    return (
        process.slot < MICROS_PROCESS_CAPACITY
        && process.generation != 0
        && process.generation <= MICROS_PROCESS_GENERATION_MAX
        && endpoint
            == (
                (process.generation << MICROS_ENDPOINT_SLOT_BITS)
                | process.slot
            )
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
        && state->image_id != 0
        && state->profile_id == MICROS_PRIVILEGE_PROFILE_TTY
        && state->process.slot == MICROS_TTY_PROCESS_SLOT
        && tty_handoff_endpoint_matches_process(state->endpoint, state->process)
        && state->thread.slot < MICROS_THREAD_CAPACITY
        && state->thread.generation != 0
        && state->root_physical_address != 0
        && state->root_physical_address
            % MICROS_SV39_PAGE_SIZE == 0
        && micros_tty_handoff_validate(&state->handoff)
            == MICROS_TTY_HANDOFF_OK
    );
}

bool tty_handoff_binding_identity_matches(
    struct tty_handoff_context *context,
    const struct micros_bootstrap_control_state *bootstrap
)
{
    const struct micros_bootstrap_binding *binding;
    const struct micros_bootstrap_manifest_entry *entry;

    if (
        bootstrap == NULL
        || !tty_handoff_identity_is_valid(&context->tty_handoff_state)
    ) {
        return false;
    }
    binding = micros_bootstrap_control_find_binding(
        bootstrap,
        context->tty_handoff_state.service_id
    );
    if (
        binding == NULL
        || binding->manifest_index >= bootstrap->entry_count
    ) {
        return false;
    }
    entry = &bootstrap->manifest.entries[binding->manifest_index];
    return (
        bootstrap->plan.console_service_id
            == context->tty_handoff_state.service_id
        && binding->service_id == context->tty_handoff_state.service_id
        && binding->endpoint == context->tty_handoff_state.endpoint
        && binding->root
            == context->tty_handoff_state.root_physical_address
        && tty_handoff_process_handles_equal(
            binding->process,
            context->tty_handoff_state.process
        )
        && tty_handoff_thread_handles_equal(
            binding->thread,
            context->tty_handoff_state.thread
        )
        && entry->service_id == context->tty_handoff_state.service_id
        && entry->image_id == context->tty_handoff_state.image_id
        && entry->process_slot == context->tty_handoff_state.process.slot
        && entry->profile_id == context->tty_handoff_state.profile_id
        && entry->role_flags
            == MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER
        && entry->irq_source == micros_platform_uart_irq_source()
        && entry->device_base == micros_platform_uart_physical_base()
        && entry->device_length == micros_platform_uart_mapped_length()
    );
}

struct tty_handoff_live_binding {
    const struct micros_process *process;
    const struct micros_thread *thread;
    const struct micros_endpoint_record *endpoint;
    bool prepared;
    bool active;
};

static void tty_handoff_classify_live_binding(
    struct tty_handoff_context *context,
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_runtime_entry *transition,
    struct tty_handoff_live_binding *work
)
{
    work->prepared = (
        transition->state == MICROS_BOOTSTRAP_SERVICE_PREPARED
        && transition->endpoint_state
            == MICROS_BOOTSTRAP_ENDPOINT_RESERVED
        && !transition->profile_installed
        && !transition->scheduler_assigned
        && transition->ready_deadline == 0
        && work->process->privilege_profile == 0
        && work->endpoint->state == MICROS_ENDPOINT_STATE_RESERVED
        && work->thread->runtime_flags == MICROS_THREAD_RTS_INACTIVE
        && !work->thread->scheduler_assigned
    );
    work->active = (
        (
            transition->state == MICROS_BOOTSTRAP_SERVICE_STARTING
            || transition->state == MICROS_BOOTSTRAP_SERVICE_READY
        )
        && transition->endpoint_state
            == MICROS_BOOTSTRAP_ENDPOINT_ACTIVE
        && transition->profile_installed
        && transition->scheduler_assigned
        && work->process->privilege_profile
            == context->tty_handoff_state.profile_id
        && work->endpoint->state == MICROS_ENDPOINT_STATE_ACTIVE
        && work->thread->scheduler_assigned
        && work->thread->scheduler_priority
            == binding->scheduler_priority
        && work->thread->scheduler_preemptible
            == binding->scheduler_preemptible
        && work->thread->quantum_counter_ticks
            == binding->scheduler_quantum_counter_ticks
    );
}

static bool tty_handoff_live_binding_matches(
    struct tty_handoff_context *context,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_runtime_entry *transition
)
{
    struct tty_handoff_live_binding work;

    if (
        registry == NULL
        || objects == NULL
        || binding == NULL
        || transition == NULL
        || micros_process_resolve(
            objects,
            context->tty_handoff_state.process,
            &work.process
        ) != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(
            objects,
            context->tty_handoff_state.thread,
            &work.thread
        ) != MICROS_KERNEL_OBJECT_OK
        || work.process->address_space_root
            != context->tty_handoff_state.root_physical_address
        || !tty_handoff_process_handles_equal(
            work.thread->owner,
            context->tty_handoff_state.process
        )
        || !work.thread->context_attached
    ) {
        return false;
    }
    if (
        context->tty_bootstrap_state != NULL
        && context->tty_bootstrap_state->phase == MICROS_BOOTSTRAP_PHASE_SEALED
        && context->tty_handoff_state.handoff.console_phase
            == MICROS_TTY_CONSOLE_STARTING
        && work.process->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE
        && work.process->privilege_profile == 0U
        && work.process->endpoint_lifecycle_consumed
        && registry->endpoints[context->tty_handoff_state.process.slot].state
            == MICROS_ENDPOINT_STATE_FREE
        && (work.thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0U
        && !work.thread->ready_linked
        && work.thread->scheduler_assigned
    ) {
        return true;
    }
    if (
        micros_endpoint_resolve_internal(
            registry,
            objects,
            context->tty_handoff_state.endpoint,
            &work.endpoint
        ) != MICROS_ENDPOINT_OK
        || work.process->primary_endpoint != context->tty_handoff_state.endpoint
        || !tty_handoff_process_handles_equal(
            work.endpoint->owner,
            context->tty_handoff_state.process
        )
        || work.endpoint->value != context->tty_handoff_state.endpoint
    ) {
        return false;
    }

    tty_handoff_classify_live_binding(context, binding, transition, &work);

    switch (context->tty_handoff_state.handoff.console_phase) {
    case MICROS_TTY_CONSOLE_EARLY:
    case MICROS_TTY_CONSOLE_MAP_REQUESTED:
    case MICROS_TTY_CONSOLE_MAPPED:
        return work.prepared;
    case MICROS_TTY_CONSOLE_STARTING:
        if (
            context->tty_bootstrap_state != NULL
            && context->tty_bootstrap_state->phase == MICROS_BOOTSTRAP_PHASE_SEALED
            && transition->state == MICROS_BOOTSTRAP_SERVICE_READY
        ) {
            return (
                work.active
                && context->tty_handoff_state.handoff.deadline_armed
                && transition->ready_deadline == 0
            );
        }
        return (
            work.active
            && transition->state
                == MICROS_BOOTSTRAP_SERVICE_STARTING
            && context->tty_handoff_state.handoff.deadline_armed
            && transition->ready_deadline
                == context->tty_handoff_state.handoff.deadline
        );
    case MICROS_TTY_CONSOLE_OWNED:
        if (!work.active) {
            return false;
        }
        if (
            transition->state
                == MICROS_BOOTSTRAP_SERVICE_STARTING
        ) {
            return (
                context->tty_handoff_state.handoff.deadline_armed
                && transition->ready_deadline
                    == context->tty_handoff_state.handoff.deadline
            );
        }
        return (
            !context->tty_handoff_state.handoff.deadline_armed
            && context->tty_handoff_state.handoff.deadline == 0
            && transition->ready_deadline == 0
        );
    case MICROS_TTY_CONSOLE_PANIC:
        return work.prepared || work.active;
    }
    return false;
}

bool micros_tty_handoff_runtime_role_ready(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    struct tty_handoff_context *context = tty_handoff_context();

    return (
        context->tty_bootstrap_state != NULL
        && micros_tty_handoff_runtime_validate_bootstrap_binding(
            context->tty_bootstrap_state,
            registry,
            objects
        ) == MICROS_TTY_HANDOFF_OK
        && context->tty_handoff_state.handoff.console_phase
            == MICROS_TTY_CONSOLE_OWNED
        && (
            context->tty_handoff_state.handoff.route_phase
                == MICROS_TTY_ROUTE_IDLE
            || context->tty_handoff_state.handoff.route_phase
                == MICROS_TTY_ROUTE_IN_SERVICE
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
    struct tty_handoff_context *context = tty_handoff_context();

    struct micros_tty_device_authority candidate;

    if (authority == NULL) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (context->tty_handoff_state.service_id == 0) {
        return MICROS_TTY_DEVICE_AUTHORITY_NONE;
    }
    if (!tty_handoff_identity_is_valid(&context->tty_handoff_state)) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (
        context->tty_handoff_state.handoff.console_phase
            != MICROS_TTY_CONSOLE_MAPPED
        && context->tty_handoff_state.handoff.console_phase
            != MICROS_TTY_CONSOLE_STARTING
        && context->tty_handoff_state.handoff.console_phase
            != MICROS_TTY_CONSOLE_OWNED
    ) {
        return MICROS_TTY_DEVICE_AUTHORITY_NONE;
    }
    if (
        context->tty_bootstrap_state == NULL
        || micros_tty_handoff_runtime_validate(
            context->tty_bootstrap_state,
            registry,
            objects
        ) != MICROS_TTY_HANDOFF_OK
    ) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    candidate = (struct micros_tty_device_authority){
        .process = context->tty_handoff_state.process,
        .root_physical_address =
            context->tty_handoff_state.root_physical_address,
        .console_phase =
            context->tty_handoff_state.handoff.console_phase,
    };
    tty_handoff_copy_bytes(authority, &candidate, sizeof(candidate));
    return MICROS_TTY_DEVICE_AUTHORITY_ACTIVE;
}

static bool tty_handoff_selected_binding_is_valid(
    const struct micros_tty_handoff_runtime_state *state,
    const struct micros_kernel_objects *objects)
{
    const struct micros_process *process;
    const struct micros_thread *thread;

    if (objects == NULL
        || micros_process_resolve(objects, state->process, &process) != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(objects, state->thread, &thread) != MICROS_KERNEL_OBJECT_OK
        || process->address_space_root != state->root_physical_address
        || !tty_handoff_process_handles_equal(thread->owner, state->process)
        || !thread->context_attached) {
        return false;
    }
    if (
        state->handoff.console_phase == MICROS_TTY_CONSOLE_STARTING
        && tty_handoff_context()->tty_bootstrap_state != NULL
        && tty_handoff_context()->tty_bootstrap_state->phase == MICROS_BOOTSTRAP_PHASE_SEALED
        && process->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE
        && process->privilege_profile == 0U
        && process->endpoint_lifecycle_consumed
        && (thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0U
        && !thread->ready_linked
        && thread->scheduler_assigned
    ) {
        return true;
    }
    if (process->primary_endpoint != state->endpoint) {
        return false;
    }
    if (state->handoff.console_phase == MICROS_TTY_CONSOLE_MAPPED) {
        return process->privilege_profile == 0
            && thread->runtime_flags == MICROS_THREAD_RTS_INACTIVE
            && !thread->scheduler_assigned;
    }
    return process->privilege_profile == state->profile_id && thread->scheduler_assigned;
}

enum micros_tty_device_authority_status
micros_tty_handoff_runtime_inspect_device_binding(
    const struct micros_kernel_objects *objects,
    struct micros_tty_device_authority *binding)
{
    const struct micros_tty_handoff_runtime_state *state = &tty_handoff_context()->tty_handoff_state;
    struct micros_tty_device_authority candidate = {0};
    bool active;

    if (binding == NULL) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (state->service_id == 0) {
        *binding = candidate;
        return MICROS_TTY_DEVICE_AUTHORITY_NONE;
    }
    if (!tty_handoff_identity_is_valid(state)) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    active = state->handoff.console_phase == MICROS_TTY_CONSOLE_MAPPED
        || state->handoff.console_phase == MICROS_TTY_CONSOLE_STARTING
        || state->handoff.console_phase == MICROS_TTY_CONSOLE_OWNED;
    if (active && !tty_handoff_selected_binding_is_valid(state, objects)) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    candidate.process = state->process;
    candidate.root_physical_address = state->root_physical_address;
    candidate.console_phase = state->handoff.console_phase;
    *binding = candidate;
    return active ? MICROS_TTY_DEVICE_AUTHORITY_ACTIVE : MICROS_TTY_DEVICE_AUTHORITY_NONE;
}

enum micros_tty_handoff_error
micros_tty_handoff_runtime_validate_bootstrap_binding(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    struct tty_handoff_context *context = tty_handoff_context();

    const struct micros_bootstrap_binding *binding;
    const struct micros_bootstrap_runtime_entry *transition;

    if (
        bootstrap == NULL
        || registry == NULL
        || objects == NULL
        || bootstrap->entry_count == 0
        || bootstrap->entry_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || bootstrap->transitions.entry_count != bootstrap->entry_count
        || bootstrap != context->tty_bootstrap_state
        || !tty_handoff_identity_is_valid(&context->tty_handoff_state)
        || !tty_handoff_binding_identity_matches(context, bootstrap)
    ) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    binding = micros_bootstrap_control_find_binding(
        bootstrap,
        context->tty_handoff_state.service_id
    );
    if (
        binding == NULL
        || binding->manifest_index >= bootstrap->entry_count
    ) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    transition = bootstrap_runtime_find_entry(
        &bootstrap->transitions,
        context->tty_handoff_state.service_id
    );
    if (
        transition == NULL
        || !tty_handoff_live_binding_matches(
            context,
            registry,
            objects,
            binding,
            transition
        )
        || micros_privilege_profile_allows_kernel_operation(
            registry,
            (uint8_t)context->tty_handoff_state.profile_id,
            3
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
        ? MICROS_TTY_HANDOFF_OK : MICROS_TTY_HANDOFF_ERROR_INVARIANT;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_validate_selected(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    struct tty_handoff_context *context = tty_handoff_context();
    struct micros_bootstrap_service_selection selected;
    enum micros_bootstrap_error error;

    if (
        bootstrap == NULL || bootstrap != context->tty_bootstrap_state
        || registry == NULL || objects == NULL
        || scheduler_core_preflight_registry(objects) != MICROS_KERNEL_OBJECT_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || !tty_handoff_identity_is_valid(&context->tty_handoff_state)
    ) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    if (bootstrap->phase == MICROS_BOOTSTRAP_PHASE_RUNNING) {
        error = micros_bootstrap_control_select_service(
            bootstrap, registry, objects, context->tty_handoff_state.service_id, &selected
        );
    } else if (bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED) {
        error = micros_bootstrap_control_select_sealed_service(
            bootstrap, registry, objects, context->tty_handoff_state.service_id, &selected
        );
    } else {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    if (
        error != MICROS_BOOTSTRAP_OK
        || !tty_handoff_binding_identity_matches(context, bootstrap)
        || !tty_handoff_live_binding_matches(context, registry, objects, selected.binding, selected.runtime)
        || micros_privilege_profile_allows_kernel_operation(
            registry, (uint8_t)context->tty_handoff_state.profile_id, 3
        ) != MICROS_ENDPOINT_OK
    ) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    return MICROS_TTY_HANDOFF_OK;
}
