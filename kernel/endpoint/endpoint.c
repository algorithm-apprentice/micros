#include "kernel/endpoint/endpoint_private.h"

#include <stdint.h>

#include "kernel/objects/kernel_object_private.h"

_Static_assert(
    MICROS_PROCESS_CAPACITY <= (1U << MICROS_ENDPOINT_SLOT_BITS),
    "implemented process capacity must fit the endpoint ABI"
);
_Static_assert(
    MICROS_PROCESS_GENERATION_MAX == MICROS_ENDPOINT_GENERATION_MAX,
    "process and endpoint generation limits must match"
);
_Static_assert(
    MICROS_PROCESS_CAPACITY == 64,
    "pending notification bitmap requires one bit per endpoint slot"
);

enum { REPLY_TOKEN_SLOT_COUNT = 128 };

_Static_assert(
    MICROS_THREAD_CAPACITY > 0 && MICROS_THREAD_CAPACITY <= REPLY_TOKEN_SLOT_COUNT,
    "reply token tags must cover every thread slot"
);

static void endpoint_clear_bytes(void *storage, size_t size)
{
    unsigned char *bytes = storage;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)bytes & 7U) == 0U) {
        static const uint64_t zero = 0U;

        while (size - i >= 8U) {
            __builtin_memcpy_inline(
                (uint64_t *)__builtin_assume_aligned(bytes + i, 8U), &zero, 8U
            );
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        *(volatile unsigned char *)(bytes + i) = 0U;
    }
}

static void endpoint_copy_bytes(void *destination, const void *source, size_t size)
{
    unsigned char *dst = destination;
    const unsigned char *src = source;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)dst & 7U) == 0U && ((uintptr_t)src & 7U) == 0U) {
        while (size - i >= 8U) {
            __builtin_memcpy_inline(
                (uint64_t *)__builtin_assume_aligned(dst + i, 8U),
                (const uint64_t *)__builtin_assume_aligned(src + i, 8U),
                8U
            );
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        *(volatile unsigned char *)(dst + i) = *(const volatile unsigned char *)(src + i);
    }
}

bool endpoint_bytes_equal(const void *left, const void *right, size_t size)
{
    const unsigned char *l = left;
    const unsigned char *r = right;

    for (size_t i = 0U; i < size; ++i) {
        if (l[i] != r[i]) {
            return false;
        }
    }
    return true;
}

bool endpoint_bytes_are_zero(const void *storage, size_t size)
{
    const unsigned char *bytes = storage;

    for (size_t i = 0U; i < size; ++i) {
        if (bytes[i] != 0U) {
            return false;
        }
    }
    return true;
}

bool endpoint_names_equal(const char *left, const char *right)
{
    for (size_t i = 0U; i < MICROS_PRIVILEGE_PROFILE_NAME_SIZE; ++i) {
        if (left[i] != right[i]) {
            return false;
        }
        if (left[i] == '\0') {
            return true;
        }
    }
    return false;
}

bool endpoint_profile_is_zero(const struct micros_privilege_profile *profile)
{
    return endpoint_bytes_are_zero(profile, sizeof(*profile));
}

bool endpoint_ipc_state_is_zero(const struct micros_endpoint_record *endpoint)
{
    if (
        endpoint->sender_head.slot != 0U
        || endpoint->sender_head.generation != 0U
        || endpoint->receiver_head.slot != 0U
        || endpoint->receiver_head.generation != 0U
        || endpoint->receiver_tail.slot != 0U
        || endpoint->receiver_tail.generation != 0U
        || endpoint->pending_notification_sources != 0U
        || endpoint->pending_kernel_events != 0U
    ) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        if (endpoint->pending_events[i] != 0U) {
            return false;
        }
    }
    return true;
}

bool endpoint_record_is_zero(const struct micros_endpoint_record *endpoint)
{
    return (
        endpoint->state == MICROS_ENDPOINT_STATE_FREE
        && endpoint->owner.slot == 0U
        && endpoint->owner.generation == 0U
        && endpoint->value == 0U
        && endpoint_ipc_state_is_zero(endpoint)
    );
}

bool endpoint_thread_handle_is_zero(struct micros_thread_handle handle)
{
    return handle.slot == 0U && handle.generation == 0U;
}

bool endpoint_queue_pair_is_shallow_valid(
    struct micros_thread_handle head,
    struct micros_thread_handle tail
)
{
    if (endpoint_thread_handle_is_zero(head)) {
        return endpoint_thread_handle_is_zero(tail);
    }
    return (
        head.slot < MICROS_THREAD_CAPACITY
        && head.generation != 0U
        && tail.slot < MICROS_THREAD_CAPACITY
        && tail.generation != 0U
    );
}

bool endpoint_pending_notification_state_is_shallow_valid(
    const struct micros_endpoint_record *endpoint
)
{
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        bool pending = (endpoint->pending_notification_sources & (UINT64_C(1) << i)) != 0U;

        if (pending != (endpoint->pending_events[i] != 0U)) {
            return false;
        }
    }
    return true;
}

void endpoint_clear_endpoint_record(struct micros_endpoint_record *endpoint)
{
    endpoint_clear_bytes(endpoint, sizeof(*endpoint));
    endpoint->state = MICROS_ENDPOINT_STATE_FREE;
}

bool endpoint_process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool endpoint_thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool micros_endpoint_reply_token_slot(uint64_t token, uint16_t *slot)
{
    uint16_t selected = (uint16_t)(token & (REPLY_TOKEN_SLOT_COUNT - 1U));

    if (token == 0U || slot == NULL || selected >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    *slot = selected;
    return true;
}

bool micros_endpoint_next_reply_token(uint64_t previous, uint16_t slot, uint64_t *token)
{
    uint64_t selected;

    if (slot >= MICROS_THREAD_CAPACITY || token == NULL) {
        return false;
    }
    selected = (previous & ~(uint64_t)(REPLY_TOKEN_SLOT_COUNT - 1U)) | slot;
    if (selected <= previous) {
        if (selected > UINT64_MAX - REPLY_TOKEN_SLOT_COUNT) {
            return false;
        }
        selected += REPLY_TOKEN_SLOT_COUNT;
    }
    *token = selected;
    return true;
}

bool micros_endpoint_names_slot(micros_endpoint_t endpoint, uint16_t slot)
{
    return (
        slot < MICROS_PROCESS_CAPACITY
        && endpoint != 0U
        && (endpoint & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)) == slot
    );
}

enum micros_endpoint_error endpoint_canonicalize_profile(
    const struct micros_privilege_profile *source,
    struct micros_privilege_profile *destination
)
{
    size_t i;
    bool terminated = false;

    if (
        source->id == 0U
        || source->id >= MICROS_PRIVILEGE_PROFILE_CAPACITY
        || source->operations == 0U
        || (source->operations & ~MICROS_PRIVILEGE_OPERATION_DEFINED_MASK) != 0U
    ) {
        return MICROS_ENDPOINT_ERROR_PROFILE;
    }
    endpoint_clear_bytes(destination, sizeof(*destination));
    destination->id = source->id;
    for (i = 0U; i < MICROS_PRIVILEGE_PROFILE_NAME_SIZE; ++i) {
        unsigned char ch = (unsigned char)source->name[i];

        if (ch == '\0') {
            terminated = true;
            break;
        }
        if (ch < 0x20U || ch > 0x7eU) {
            return MICROS_ENDPOINT_ERROR_PROFILE;
        }
        destination->name[i] = (char)ch;
    }
    if (!terminated || i == 0U) {
        return MICROS_ENDPOINT_ERROR_PROFILE;
    }
    destination->operations = source->operations;
    destination->call_targets = source->call_targets;
    destination->send_targets = source->send_targets;
    destination->notify_targets = source->notify_targets;
    destination->irq_mask = source->irq_mask;
    destination->kernel_operations = source->kernel_operations;

    if (
        (destination->irq_mask & UINT32_C(1)) != 0U
        || (destination->irq_mask != 0U
            && (destination->operations & MICROS_PRIVILEGE_OPERATION_RECEIVE) == 0U)
        || (destination->call_targets != 0U
            && (destination->operations & MICROS_PRIVILEGE_OPERATION_CALL) == 0U)
        || (destination->send_targets != 0U
            && (destination->operations & MICROS_PRIVILEGE_OPERATION_SEND_FAMILY_MASK) == 0U)
        || (destination->notify_targets != 0U
            && (destination->operations & MICROS_PRIVILEGE_OPERATION_NOTIFY) == 0U)
    ) {
        return MICROS_ENDPOINT_ERROR_PROFILE;
    }
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_registry_initialize(
    struct micros_endpoint_registry *registry,
    const struct micros_privilege_profile *profiles,
    size_t profile_count
)
{
    struct micros_privilege_profile candidates[MICROS_PRIVILEGE_PROFILE_CAPACITY];
    uint32_t installed = 0U;

    if (registry == NULL || profiles == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    if (!endpoint_bytes_are_zero(registry, sizeof(*registry))) {
        return registry->initialization_magic == MICROS_ENDPOINT_REGISTRY_MAGIC
            ? MICROS_ENDPOINT_ERROR_ALREADY_INITIALIZED
            : MICROS_ENDPOINT_ERROR_STORAGE;
    }
    if (profile_count == 0U || profile_count >= MICROS_PRIVILEGE_PROFILE_CAPACITY) {
        return MICROS_ENDPOINT_ERROR_CAPACITY;
    }
    endpoint_clear_bytes(candidates, sizeof(candidates));
    for (size_t i = 0U; i < profile_count; ++i) {
        struct micros_privilege_profile canonical;

        if (
            endpoint_canonicalize_profile(&profiles[i], &canonical) != MICROS_ENDPOINT_OK
            || (installed & (UINT32_C(1) << canonical.id)) != 0U
        ) {
            return MICROS_ENDPOINT_ERROR_PROFILE;
        }
        for (size_t prev = 0U; prev < i; ++prev) {
            uint8_t prev_id = profiles[prev].id;

            if (prev_id < MICROS_PRIVILEGE_PROFILE_CAPACITY
                && endpoint_names_equal(canonical.name, candidates[prev_id].name)) {
                return MICROS_ENDPOINT_ERROR_PROFILE;
            }
        }
        endpoint_copy_bytes(&candidates[canonical.id], &canonical, sizeof(canonical));
        installed |= UINT32_C(1) << canonical.id;
    }
    for (size_t i = 1U; i < MICROS_PRIVILEGE_PROFILE_CAPACITY; ++i) {
        uint32_t targets;

        if (candidates[i].id == 0U) {
            continue;
        }
        targets = candidates[i].call_targets
            | candidates[i].send_targets
            | candidates[i].notify_targets;
        if ((targets & UINT32_C(1)) != 0U || (targets & ~installed) != 0U) {
            return MICROS_ENDPOINT_ERROR_PROFILE;
        }
    }
    endpoint_copy_bytes(registry->profiles, candidates, sizeof(registry->profiles));
    registry->profile_count = profile_count;
    registry->initialization_magic = MICROS_ENDPOINT_REGISTRY_MAGIC;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_require_initialized(
    const struct micros_endpoint_registry *registry
)
{
    if (registry == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic != MICROS_ENDPOINT_REGISTRY_MAGIC) {
        return MICROS_ENDPOINT_ERROR_NOT_INITIALIZED;
    }
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_preflight_registry(
    const struct micros_endpoint_registry *registry
)
{
    enum micros_endpoint_error error = endpoint_require_initialized(registry);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (registry->profile_count == 0U || registry->profile_count >= MICROS_PRIVILEGE_PROFILE_CAPACITY) {
        return MICROS_ENDPOINT_ERROR_INVARIANT;
    }
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_pack(
    struct micros_process_handle process,
    micros_endpoint_t *endpoint
)
{
    micros_endpoint_t candidate;

    if (endpoint == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    if (
        process.slot >= (1U << MICROS_ENDPOINT_SLOT_BITS)
        || process.generation == 0U
        || process.generation > MICROS_ENDPOINT_GENERATION_MAX
    ) {
        return MICROS_ENDPOINT_ERROR_ENDPOINT;
    }
    candidate = (process.generation << MICROS_ENDPOINT_SLOT_BITS) | process.slot;
    if (candidate == MICROS_ENDPOINT_NONE || candidate == MICROS_ENDPOINT_ANY) {
        return MICROS_ENDPOINT_ERROR_ENDPOINT;
    }
    *endpoint = candidate;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_unpack(
    micros_endpoint_t endpoint,
    struct micros_process_handle *process
)
{
    struct micros_process_handle candidate;

    if (process == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    candidate.slot = (uint16_t)(endpoint & ((1U << MICROS_ENDPOINT_SLOT_BITS) - 1U));
    candidate.generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;
    if (candidate.generation == 0U || candidate.generation > MICROS_ENDPOINT_GENERATION_MAX) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    *process = candidate;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_record_resolve_validated(
    const struct micros_endpoint_registry *registry,
    micros_endpoint_t endpoint,
    const struct micros_endpoint_record **record
)
{
    struct micros_process_handle owner;
    const struct micros_endpoint_record *candidate;

    if (micros_endpoint_unpack(endpoint, &owner) != MICROS_ENDPOINT_OK
        || owner.slot >= MICROS_PROCESS_CAPACITY) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    candidate = &registry->endpoints[owner.slot];
    if (
        candidate->state == MICROS_ENDPOINT_STATE_FREE
        || candidate->value != endpoint
        || !endpoint_process_handles_equal(candidate->owner, owner)
    ) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    *record = candidate;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_preflight_process(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle handle,
    const struct micros_process **process
)
{
    enum micros_endpoint_error error;
    enum micros_kernel_object_error obj_error;

    if (registry == NULL || objects == NULL || process == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = endpoint_preflight_registry(registry);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    obj_error = micros_process_resolve(objects, handle, process);
    if (obj_error == MICROS_KERNEL_OBJECT_OK) {
        return MICROS_ENDPOINT_OK;
    }
    if (obj_error == MICROS_KERNEL_OBJECT_ERROR_STALE) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    return obj_error == MICROS_KERNEL_OBJECT_ERROR_ARGUMENT
        ? MICROS_ENDPOINT_ERROR_ARGUMENT
        : MICROS_ENDPOINT_ERROR_INVARIANT;
}

enum micros_endpoint_error micros_endpoint_select(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    struct micros_endpoint_selection *selection
)
{
    struct micros_process_handle requested;
    const struct micros_endpoint_record *record;
    const struct micros_process *process;

    if (registry == NULL || objects == NULL || selection == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic != MICROS_ENDPOINT_REGISTRY_MAGIC) {
        return MICROS_ENDPOINT_ERROR_NOT_INITIALIZED;
    }
    if (objects->initialization_magic != MICROS_KERNEL_OBJECTS_MAGIC) {
        return MICROS_ENDPOINT_ERROR_INVARIANT;
    }
    if (micros_endpoint_unpack(endpoint, &requested) != MICROS_ENDPOINT_OK
        || requested.slot >= MICROS_PROCESS_CAPACITY) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    record = &registry->endpoints[requested.slot];
    if (record->state == MICROS_ENDPOINT_STATE_FREE || record->value != endpoint) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    process = &objects->processes[requested.slot];
    if (
        process->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || process->generation != requested.generation
    ) {
        return MICROS_ENDPOINT_ERROR_INVARIANT;
    }
    selection->record = record;
    selection->process = process;
    return MICROS_ENDPOINT_OK;
}

bool endpoint_process_has_current_thread(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process
)
{
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *hart = &objects->harts[i];

        if (hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || hart->current_thread.generation == 0U) {
            continue;
        }
        if (endpoint_process_handles_equal(objects->threads[hart->current_thread.slot].owner, process)) {
            return true;
        }
    }
    return false;
}

enum micros_endpoint_error micros_privilege_profile_resolve(
    const struct micros_endpoint_registry *registry,
    uint8_t profile_id,
    const struct micros_privilege_profile **profile
)
{
    const struct micros_privilege_profile *selected;

    if (registry == NULL || profile == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic != MICROS_ENDPOINT_REGISTRY_MAGIC) {
        return MICROS_ENDPOINT_ERROR_NOT_INITIALIZED;
    }
    if (profile_id == 0U || profile_id >= MICROS_PRIVILEGE_PROFILE_CAPACITY) {
        return MICROS_ENDPOINT_ERROR_PROFILE;
    }
    selected = &registry->profiles[profile_id];
    if (selected->id != profile_id) {
        return MICROS_ENDPOINT_ERROR_PROFILE;
    }
    *profile = selected;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_privilege_profile_allows_operation(
    const struct micros_endpoint_registry *registry,
    uint8_t profile_id,
    uint32_t operation
)
{
    const struct micros_privilege_profile *profile;
    enum micros_endpoint_error error;

    if (
        operation == 0U
        || (operation & (operation - 1U)) != 0U
        || (operation & ~MICROS_PRIVILEGE_OPERATION_DEFINED_MASK) != 0U
    ) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = micros_privilege_profile_resolve(registry, profile_id, &profile);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    return (profile->operations & operation) != 0U
        ? MICROS_ENDPOINT_OK
        : MICROS_ENDPOINT_ERROR_UNAUTHORIZED;
}

enum micros_endpoint_error micros_privilege_profile_allows_target(
    const struct micros_endpoint_registry *registry,
    uint8_t source_profile_id,
    uint32_t operation,
    uint8_t destination_profile_id
)
{
    const struct micros_privilege_profile *source;
    const struct micros_privilege_profile *destination;
    uint32_t targets;
    enum micros_endpoint_error error;

    switch (operation) {
    case MICROS_PRIVILEGE_OPERATION_CALL:
    case MICROS_PRIVILEGE_OPERATION_SEND:
    case MICROS_PRIVILEGE_OPERATION_SENDNB:
    case MICROS_PRIVILEGE_OPERATION_SENDA:
    case MICROS_PRIVILEGE_OPERATION_NOTIFY:
        break;
    default:
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = micros_privilege_profile_resolve(registry, source_profile_id, &source);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if ((source->operations & operation) == 0U) {
        return MICROS_ENDPOINT_ERROR_UNAUTHORIZED;
    }
    error = micros_privilege_profile_resolve(registry, destination_profile_id, &destination);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    (void)destination;
    targets = operation == MICROS_PRIVILEGE_OPERATION_CALL
        ? source->call_targets
        : operation == MICROS_PRIVILEGE_OPERATION_NOTIFY
            ? source->notify_targets
            : source->send_targets;
    return (targets & (UINT32_C(1) << destination_profile_id)) != 0U
        ? MICROS_ENDPOINT_OK
        : MICROS_ENDPOINT_ERROR_UNAUTHORIZED;
}

enum micros_endpoint_error micros_privilege_profile_allows_kernel_operation(
    const struct micros_endpoint_registry *registry,
    uint8_t profile_id,
    uint8_t operation
)
{
    const struct micros_privilege_profile *profile;
    enum micros_endpoint_error error;

    if (operation >= 64U) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = micros_privilege_profile_resolve(registry, profile_id, &profile);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    return (profile->kernel_operations & (UINT64_C(1) << operation)) != 0U
        ? MICROS_ENDPOINT_OK
        : MICROS_ENDPOINT_ERROR_UNAUTHORIZED;
}

enum micros_endpoint_error micros_endpoint_resolve_internal(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    const struct micros_endpoint_record **record
)
{
    struct micros_endpoint_selection selection;
    enum micros_endpoint_error error;

    if (record == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = micros_endpoint_select(registry, objects, endpoint, &selection);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    *record = selection.record;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_resolve_active(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    const struct micros_endpoint_record **record
)
{
    struct micros_endpoint_selection selection;
    enum micros_endpoint_error error;

    if (record == NULL) {
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = micros_endpoint_select(registry, objects, endpoint, &selection);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (selection.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return selection.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_ENDPOINT_ERROR_CLOSING
            : MICROS_ENDPOINT_ERROR_STATE;
    }
    *record = selection.record;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_authorize_operation(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t source,
    uint32_t operation
)
{
    struct micros_endpoint_selection selection;
    enum micros_endpoint_error error = micros_endpoint_select(registry, objects, source, &selection);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (selection.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return selection.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_ENDPOINT_ERROR_CLOSING
            : MICROS_ENDPOINT_ERROR_STATE;
    }
    return micros_privilege_profile_allows_operation(
        registry, (uint8_t)selection.process->privilege_profile, operation
    );
}

enum micros_endpoint_error micros_endpoint_authorize_target(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t source,
    uint32_t operation,
    micros_endpoint_t target
)
{
    struct micros_endpoint_selection src_sel;
    struct micros_endpoint_selection dst_sel;
    enum micros_endpoint_error error;

    switch (operation) {
    case MICROS_PRIVILEGE_OPERATION_CALL:
    case MICROS_PRIVILEGE_OPERATION_SEND:
    case MICROS_PRIVILEGE_OPERATION_SENDNB:
    case MICROS_PRIVILEGE_OPERATION_SENDA:
    case MICROS_PRIVILEGE_OPERATION_NOTIFY:
        break;
    default:
        return MICROS_ENDPOINT_ERROR_ARGUMENT;
    }
    error = micros_endpoint_select(registry, objects, source, &src_sel);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (src_sel.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return src_sel.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_ENDPOINT_ERROR_CLOSING
            : MICROS_ENDPOINT_ERROR_STATE;
    }
    error = micros_endpoint_select(registry, objects, target, &dst_sel);
    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (dst_sel.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return dst_sel.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_ENDPOINT_ERROR_CLOSING
            : MICROS_ENDPOINT_ERROR_STATE;
    }
    return micros_privilege_profile_allows_target(
        registry,
        (uint8_t)src_sel.process->privilege_profile,
        operation,
        (uint8_t)dst_sel.process->privilege_profile
    );
}

enum micros_endpoint_error micros_endpoint_authorize_kernel_operation(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t source,
    uint8_t operation
)
{
    struct micros_endpoint_selection selection;
    enum micros_endpoint_error error = micros_endpoint_select(registry, objects, source, &selection);

    if (error != MICROS_ENDPOINT_OK) {
        return error;
    }
    if (selection.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return selection.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_ENDPOINT_ERROR_CLOSING
            : MICROS_ENDPOINT_ERROR_STATE;
    }
    return micros_privilege_profile_allows_kernel_operation(
        registry, (uint8_t)selection.process->privilege_profile, operation
    );
}
