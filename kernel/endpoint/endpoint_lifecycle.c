#include "kernel/endpoint/endpoint_private.h"

static enum micros_endpoint_error owned_threads_idle(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    bool require_unassigned
)
{
    if (endpoint_process_has_current_thread(objects, process)) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (
            thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || !endpoint_process_handles_equal(thread->owner, process)
        ) {
            continue;
        }
        if (
            thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
            || (require_unassigned && thread->scheduler_assigned)
            || !micros_thread_ipc_state_is_clear(thread)
        ) {
            return MICROS_ENDPOINT_ERROR_STATE;
        }
    }
    return MICROS_ENDPOINT_OK;
}

static enum micros_endpoint_error pending_source_references_clear(
    const struct micros_endpoint_registry *registry,
    const struct micros_endpoint_record *source
)
{
    uint64_t bit = UINT64_C(1) << source->owner.slot;

    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        if ((registry->endpoints[i].pending_notification_sources & bit) != 0U) {
            return MICROS_ENDPOINT_ERROR_STATE;
        }
    }
    return MICROS_ENDPOINT_OK;
}

static enum micros_endpoint_error foreign_thread_references_clear(
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_record *endpoint,
    bool include_staged
)
{
    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE) {
            continue;
        }
        if (micros_endpoint_names_slot(thread->ipc_send_destination, endpoint->owner.slot)) {
            return MICROS_ENDPOINT_ERROR_INVARIANT;
        }
        if (
            micros_endpoint_names_slot(thread->ipc_receive_source, endpoint->owner.slot)
            || micros_endpoint_names_slot(thread->ipc_reply_callee, endpoint->owner.slot)
            || (include_staged
                && micros_endpoint_names_slot(thread->ipc_inbound_message.source, endpoint->owner.slot))
        ) {
            return MICROS_ENDPOINT_ERROR_STATE;
        }
    }
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_reserve(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    micros_endpoint_t *endpoint
)
{
    const struct micros_process *resolved_process;
    struct micros_process *process;
    struct micros_endpoint_record *record;
    enum micros_endpoint_error error;
    micros_endpoint_t value;

    if (endpoint == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = endpoint_preflight_process(registry, objects, process_handle, &resolved_process);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    process = &objects->processes[process_handle.slot];
    record = &registry->endpoints[process_handle.slot];
    if (
        process->primary_endpoint != MICROS_PROCESS_ENDPOINT_NONE
        || process->privilege_profile != 0U
        || process->endpoint_lifecycle_consumed
    ) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    if (record->state != MICROS_ENDPOINT_STATE_FREE) {
        return MICROS_ENDPOINT_ERROR_INVARIANT;
    }
    error = micros_endpoint_pack(process_handle, &value);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    record->state = MICROS_ENDPOINT_STATE_RESERVED;
    record->value = value;
    record->owner = process_handle;
    process->primary_endpoint = value;
    process->endpoint_lifecycle_consumed = true;
    *endpoint = value;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_install_profile(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    uint8_t profile_id
)
{
    const struct micros_process *resolved_process;
    const struct micros_privilege_profile *unused_profile;
    struct micros_process *process;
    struct micros_endpoint_selection selected;
    enum micros_endpoint_error error;

    error = endpoint_preflight_process(registry, objects, process_handle, &resolved_process);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    process = &objects->processes[process_handle.slot];
    if (process->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE || process->privilege_profile != 0U) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    error = micros_endpoint_select(registry, objects, process->primary_endpoint, &selected);
    if (error != MICROS_ENDPOINT_OK || selected.process != resolved_process) {
        return MICROS_ENDPOINT_ERROR_INVARIANT;
    }
    if (selected.record->state != MICROS_ENDPOINT_STATE_RESERVED) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    error = micros_privilege_profile_resolve(registry, profile_id, &unused_profile);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    error = owned_threads_idle(objects, process_handle, true);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    process->privilege_profile = profile_id;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_activate(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint
)
{
    struct micros_endpoint_selection selected;
    enum micros_endpoint_error error = micros_endpoint_select(registry, objects, endpoint, &selected);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (
        selected.record->state != MICROS_ENDPOINT_STATE_RESERVED
        || selected.process->privilege_profile == 0U
    ) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    registry->endpoints[selected.record->owner.slot].state = MICROS_ENDPOINT_STATE_ACTIVE;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_preflight_publish(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    uint8_t profile_id
)
{
    struct micros_endpoint_selection selected;
    const struct micros_privilege_profile *profile;
    enum micros_endpoint_error error = micros_endpoint_select(registry, objects, endpoint, &selected);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    error = micros_privilege_profile_resolve(registry, profile_id, &profile);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (
        selected.record->state != MICROS_ENDPOINT_STATE_RESERVED
        || selected.process->privilege_profile != 0U
    ) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    (void)profile;
    return owned_threads_idle(objects, selected.record->owner, true);
}

void micros_endpoint_commit_publish_prevalidated(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    uint8_t profile_id
)
{
    struct micros_process_handle owner;

    (void)micros_endpoint_unpack(endpoint, &owner);
    objects->processes[owner.slot].privilege_profile = profile_id;
    registry->endpoints[owner.slot].state = MICROS_ENDPOINT_STATE_ACTIVE;
}

enum micros_endpoint_error micros_endpoint_preflight_source_only_for_teardown(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint
)
{
    struct micros_endpoint_selection selection;
    enum micros_endpoint_error error = micros_endpoint_select(registry, objects, endpoint, &selection);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    return selection.record->state == MICROS_ENDPOINT_STATE_ACTIVE
        ? MICROS_ENDPOINT_OK
        : MICROS_ENDPOINT_ERROR_STATE;
}

static enum micros_endpoint_error preflight_plain_source_only(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    struct micros_endpoint_selection *selection
)
{
    enum micros_endpoint_error error = micros_endpoint_select(registry, objects, endpoint, selection);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (
        selection->record->state != MICROS_ENDPOINT_STATE_ACTIVE
        || !endpoint_ipc_state_is_zero(selection->record)
    ) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    error = pending_source_references_clear(registry, selection->record);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    return foreign_thread_references_clear(objects, selection->record, false);
}

enum micros_endpoint_error micros_endpoint_preflight_source_only(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint
)
{
    struct micros_endpoint_selection selection;

    return preflight_plain_source_only(registry, objects, endpoint, &selection);
}

void micros_endpoint_commit_source_only_prevalidated(
    struct micros_endpoint_registry *registry,
    micros_endpoint_t endpoint
)
{
    struct micros_process_handle owner;

    (void)micros_endpoint_unpack(endpoint, &owner);
    registry->endpoints[owner.slot].state = MICROS_ENDPOINT_STATE_SOURCE_ONLY;
}

enum micros_endpoint_error micros_endpoint_seal_source_only(
    struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint
)
{
    struct micros_endpoint_selection selection;
    enum micros_endpoint_error error = preflight_plain_source_only(registry, objects, endpoint, &selection);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    error = owned_threads_idle(objects, selection.record->owner, false);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    micros_endpoint_commit_source_only_prevalidated(registry, endpoint);
    return MICROS_ENDPOINT_OK;
}

void micros_endpoint_close_commit_prevalidated(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_process_handle owner
)
{
    endpoint_clear_endpoint_record(&registry->endpoints[owner.slot]);
    objects->processes[owner.slot].primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    objects->processes[owner.slot].privilege_profile = 0U;
}

enum micros_endpoint_error micros_endpoint_close(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint
)
{
    struct micros_endpoint_selection selection;
    enum micros_endpoint_error error = micros_endpoint_select(registry, objects, endpoint, &selection);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (!endpoint_ipc_state_is_zero(selection.record)) {
        return MICROS_ENDPOINT_ERROR_STATE;
    }
    error = pending_source_references_clear(registry, selection.record);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    error = foreign_thread_references_clear(objects, selection.record, true);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    error = owned_threads_idle(objects, selection.record->owner, false);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    micros_endpoint_close_commit_prevalidated(registry, objects, selection.record->owner);
    return MICROS_ENDPOINT_OK;
}
