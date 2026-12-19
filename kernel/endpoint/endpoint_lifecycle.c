#include "kernel/endpoint/endpoint_private.h"

static enum micros_endpoint_error owned_threads_idle(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    bool require_unassigned
)
{
    if (endpoint_process_has_current_thread(objects, process)) {
        return ENDPOINT_ERROR_STATE;
    }
    for (size_t i = 0U; i < THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (
            thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || !endpoint_process_handles_equal(thread->owner, process)
        ) {
            continue;
        }
        if (
            thread->runtime_flags != THREAD_RTS_INACTIVE
            || (require_unassigned && thread->scheduler_assigned)
            || !thread_ipc_state_is_clear(thread)
        ) {
            return ENDPOINT_ERROR_STATE;
        }
    }
    return ENDPOINT_OK;
}

static enum micros_endpoint_error pending_source_references_clear(
    const struct micros_endpoint_registry *registry,
    const struct endpoint_record *source
)
{
    uint64_t bit = UINT64_C(1) << source->owner.slot;

    for (size_t i = 0U; i < PROCESS_CAPACITY; ++i) {
        if ((registry->endpoints[i].pending_notification_sources & bit) != 0U) {
            return ENDPOINT_ERROR_STATE;
        }
    }
    return ENDPOINT_OK;
}

static enum micros_endpoint_error foreign_thread_references_clear(
    const struct micros_kernel_objects *objects,
    const struct endpoint_record *endpoint,
    bool include_staged
)
{
    for (size_t i = 0U; i < THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (thread->slot_state != KERNEL_OBJECT_SLOT_LIVE) {
            continue;
        }
        if (endpoint_names_slot(thread->ipc_send_destination, endpoint->owner.slot)) {
            return ENDPOINT_ERROR_INVARIANT;
        }
        if (
            endpoint_names_slot(thread->ipc_receive_source, endpoint->owner.slot)
            || endpoint_names_slot(thread->ipc_reply_callee, endpoint->owner.slot)
            || (include_staged
                && endpoint_names_slot(thread->ipc_inbound_message.source, endpoint->owner.slot))
        ) {
            return ENDPOINT_ERROR_STATE;
        }
    }
    return ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_reserve(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    endpoint_t *endpoint
)
{
    const struct micros_process *resolved_process;
    struct micros_process *process;
    struct endpoint_record *record;
    enum micros_endpoint_error error;
    endpoint_t value;

    if (endpoint == NULL) {
        return ENDPOINT_ERROR_ARGUMENT;
    }
    error = endpoint_preflight_process(registry, objects, process_handle, &resolved_process);
    if (error != ENDPOINT_OK) {
        return error;
    }
    process = &objects->processes[process_handle.slot];
    record = &registry->endpoints[process_handle.slot];
    if (
        process->primary_endpoint != PROCESS_ENDPOINT_NONE
        || process->privilege_profile != 0U
        || process->endpoint_lifecycle_consumed
    ) {
        return ENDPOINT_ERROR_STATE;
    }
    if (record->state != ENDPOINT_STATE_FREE) {
        return ENDPOINT_ERROR_INVARIANT;
    }
    error = endpoint_pack(process_handle, &value);
    if (error != ENDPOINT_OK) {
        return error;
    }
    record->state = ENDPOINT_STATE_RESERVED;
    record->value = value;
    record->owner = process_handle;
    process->primary_endpoint = value;
    process->endpoint_lifecycle_consumed = true;
    *endpoint = value;
    return ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_install_profile(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    uint8_t profile_id
)
{
    const struct micros_process *resolved_process;
    const struct micros_privilege_profile *unused_profile;
    struct micros_process *process;
    struct endpoint_selection selected;
    enum micros_endpoint_error error;

    error = endpoint_preflight_process(registry, objects, process_handle, &resolved_process);
    if (error != ENDPOINT_OK) {
        return error;
    }
    process = &objects->processes[process_handle.slot];
    if (process->primary_endpoint == PROCESS_ENDPOINT_NONE || process->privilege_profile != 0U) {
        return ENDPOINT_ERROR_STATE;
    }
    error = endpoint_select(registry, objects, process->primary_endpoint, &selected);
    if (error != ENDPOINT_OK || selected.process != resolved_process) {
        return ENDPOINT_ERROR_INVARIANT;
    }
    if (selected.record->state != ENDPOINT_STATE_RESERVED) {
        return ENDPOINT_ERROR_STATE;
    }
    error = privilege_profile_resolve(registry, profile_id, &unused_profile);
    if (error != ENDPOINT_OK) {
        return error;
    }
    error = owned_threads_idle(objects, process_handle, true);
    if (error != ENDPOINT_OK) {
        return error;
    }
    process->privilege_profile = profile_id;
    return ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_activate(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    endpoint_t endpoint
)
{
    struct endpoint_selection selected;
    enum micros_endpoint_error error = endpoint_select(registry, objects, endpoint, &selected);

    if (error != ENDPOINT_OK) {
        return error;
    }
    if (
        selected.record->state != ENDPOINT_STATE_RESERVED
        || selected.process->privilege_profile == 0U
    ) {
        return ENDPOINT_ERROR_STATE;
    }
    registry->endpoints[selected.record->owner.slot].state = ENDPOINT_STATE_ACTIVE;
    return ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_preflight_publish(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    uint8_t profile_id
)
{
    struct endpoint_selection selected;
    const struct micros_privilege_profile *profile;
    enum micros_endpoint_error error = endpoint_select(registry, objects, endpoint, &selected);

    if (error != ENDPOINT_OK) {
        return error;
    }
    error = privilege_profile_resolve(registry, profile_id, &profile);
    if (error != ENDPOINT_OK) {
        return error;
    }
    if (
        selected.record->state != ENDPOINT_STATE_RESERVED
        || selected.process->privilege_profile != 0U
    ) {
        return ENDPOINT_ERROR_STATE;
    }
    (void)profile;
    return owned_threads_idle(objects, selected.record->owner, true);
}

void endpoint_commit_publish_prevalidated(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    uint8_t profile_id
)
{
    struct micros_process_handle owner;

    (void)endpoint_unpack(endpoint, &owner);
    objects->processes[owner.slot].privilege_profile = profile_id;
    registry->endpoints[owner.slot].state = ENDPOINT_STATE_ACTIVE;
}

enum micros_endpoint_error endpoint_preflight_source_only_for_teardown(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint
)
{
    struct endpoint_selection selection;
    enum micros_endpoint_error error = endpoint_select(registry, objects, endpoint, &selection);

    if (error != ENDPOINT_OK) {
        return error;
    }
    return selection.record->state == ENDPOINT_STATE_ACTIVE
        ? ENDPOINT_OK
        : ENDPOINT_ERROR_STATE;
}

static enum micros_endpoint_error preflight_plain_source_only(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    struct endpoint_selection *selection
)
{
    enum micros_endpoint_error error = endpoint_select(registry, objects, endpoint, selection);

    if (error != ENDPOINT_OK) {
        return error;
    }
    if (
        selection->record->state != ENDPOINT_STATE_ACTIVE
        || !endpoint_ipc_state_is_zero(selection->record)
    ) {
        return ENDPOINT_ERROR_STATE;
    }
    error = pending_source_references_clear(registry, selection->record);
    if (error != ENDPOINT_OK) {
        return error;
    }
    return foreign_thread_references_clear(objects, selection->record, false);
}

enum micros_endpoint_error endpoint_preflight_source_only(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint
)
{
    struct endpoint_selection selection;

    return preflight_plain_source_only(registry, objects, endpoint, &selection);
}

void endpoint_commit_source_only_prevalidated(
    struct micros_endpoint_registry *registry,
    endpoint_t endpoint
)
{
    struct micros_process_handle owner;

    (void)endpoint_unpack(endpoint, &owner);
    registry->endpoints[owner.slot].state = ENDPOINT_STATE_SOURCE_ONLY;
}

enum micros_endpoint_error endpoint_seal_source_only(
    struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint
)
{
    struct endpoint_selection selection;
    enum micros_endpoint_error error = preflight_plain_source_only(registry, objects, endpoint, &selection);

    if (error != ENDPOINT_OK) {
        return error;
    }
    error = owned_threads_idle(objects, selection.record->owner, false);
    if (error != ENDPOINT_OK) {
        return error;
    }
    endpoint_commit_source_only_prevalidated(registry, endpoint);
    return ENDPOINT_OK;
}

void endpoint_close_commit_prevalidated(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_process_handle owner
)
{
    endpoint_clear_endpoint_record(&registry->endpoints[owner.slot]);
    objects->processes[owner.slot].primary_endpoint = PROCESS_ENDPOINT_NONE;
    objects->processes[owner.slot].privilege_profile = 0U;
}

enum micros_endpoint_error micros_endpoint_close(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    endpoint_t endpoint
)
{
    struct endpoint_selection selection;
    enum micros_endpoint_error error = endpoint_select(registry, objects, endpoint, &selection);

    if (error != ENDPOINT_OK) {
        return error;
    }
    if (!endpoint_ipc_state_is_zero(selection.record)) {
        return ENDPOINT_ERROR_STATE;
    }
    error = pending_source_references_clear(registry, selection.record);
    if (error != ENDPOINT_OK) {
        return error;
    }
    error = foreign_thread_references_clear(objects, selection.record, true);
    if (error != ENDPOINT_OK) {
        return error;
    }
    error = owned_threads_idle(objects, selection.record->owner, false);
    if (error != ENDPOINT_OK) {
        return error;
    }
    endpoint_close_commit_prevalidated(registry, objects, selection.record->owner);
    return ENDPOINT_OK;
}
