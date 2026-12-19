#include "micros/grant.h"
#include "micros/grant_copy.h"
#include "micros/grant_syscall_core.h"
#include "micros/syscall_abi.h"
#include "micros/user_address_space.h"
#include "micros/work_observation.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/grant/grant_internal.h"
#include "kernel/objects/kernel_object_private.h"

#define GRANT_REGISTRY_MAGIC UINT64_C(0x4d4943524f534752)

static bool bytes_are_zero(const void *storage, size_t size)
{
    const unsigned char *bytes = storage;

    for (size_t i = 0U; i < size; ++i) {
        if (bytes[i] != 0U) {
            return false;
        }
    }
    return true;
}

static void clear_bytes(void *storage, size_t size)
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

static void copy_bytes(void *destination, const void *source, size_t size)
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

static bool process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static enum micros_grant_error map_endpoint_error(enum micros_endpoint_error error)
{
    switch (error) {
    case ENDPOINT_OK:
        return GRANT_OK;
    case ENDPOINT_ERROR_ARGUMENT:
    case ENDPOINT_ERROR_ENDPOINT:
        return GRANT_ERROR_ARGUMENT;
    case ENDPOINT_ERROR_STALE:
        return GRANT_ERROR_DEAD_ENDPOINT;
    case ENDPOINT_ERROR_STATE:
    case ENDPOINT_ERROR_CLOSING:
        return GRANT_ERROR_STATE;
    case ENDPOINT_ERROR_UNAUTHORIZED:
        return GRANT_ERROR_UNAUTHORIZED;
    default:
        return GRANT_ERROR_INVARIANT;
    }
}

static bool permissions_are_valid(uint32_t permissions)
{
    return permissions != 0U && (permissions & ~GRANT_PERMISSION_DEFINED_MASK) == 0U;
}

static bool range_is_valid(uintptr_t base, size_t length)
{
    return (
        base >= MICROS_USER_VIRTUAL_BASE
        && base < USER_VIRTUAL_END
        && length != 0U
        && length <= USER_VIRTUAL_END - base
    );
}

static size_t grant_slot(grant_t grant)
{
    return grant & ((UINT32_C(1) << GRANT_SLOT_BITS) - 1U);
}

static bool link_token_has_shape(grant_t token)
{
    size_t slot;
    uint32_t generation;

    return token == GRANT_NONE || grant_unpack(token, &slot, &generation) == GRANT_OK;
}

static bool links_are_null(const struct grant_link *link)
{
    return link->previous == GRANT_NONE && link->next == GRANT_NONE;
}

static bool links_have_shape(const struct grant_link *link, grant_t self)
{
    return (
        link_token_has_shape(link->previous)
        && link_token_has_shape(link->next)
        && link->previous != self
        && link->next != self
        && (link->previous == GRANT_NONE || link->previous != link->next)
    );
}

static void clear_record_links(struct micros_grant_record *record)
{
    record->free_next = GRANT_NONE;
    record->grantor_link = (struct grant_link){GRANT_NONE, GRANT_NONE};
    record->grantee_link = (struct grant_link){GRANT_NONE, GRANT_NONE};
}

static bool grant_mask_test(const uint64_t mask[GRANT_MASK_WORDS], size_t slot)
{
    return (mask[slot >> 6] & (UINT64_C(1) << (slot & 63U))) != 0U;
}

static void grant_mask_set(uint64_t mask[GRANT_MASK_WORDS], size_t slot)
{
    mask[slot >> 6] |= UINT64_C(1) << (slot & 63U);
}

static size_t lowest_selected_slot(uint64_t mask)
{
    size_t slot = 0U;

    if ((mask & UINT64_C(0xffffffff)) == 0U) {
        slot += 32U;
        mask >>= 32U;
    }
    if ((mask & UINT64_C(0xffff)) == 0U) {
        slot += 16U;
        mask >>= 16U;
    }
    if ((mask & UINT64_C(0xff)) == 0U) {
        slot += 8U;
        mask >>= 8U;
    }
    if ((mask & UINT64_C(0xf)) == 0U) {
        slot += 4U;
        mask >>= 4U;
    }
    if ((mask & UINT64_C(0x3)) == 0U) {
        slot += 2U;
        mask >>= 2U;
    }
    return slot + ((mask & 1U) == 0U);
}

enum micros_grant_error grant_preflight_context(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
)
{
    if (registry == NULL || endpoint_registry == NULL || objects == NULL) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic != GRANT_REGISTRY_MAGIC) {
        return GRANT_ERROR_NOT_INITIALIZED;
    }
    if (endpoint_preflight_registry(endpoint_registry) != ENDPOINT_OK
        || objects->initialization_magic != KERNEL_OBJECTS_MAGIC) {
        return GRANT_ERROR_INVARIANT;
    }
    return GRANT_OK;
}

static enum micros_grant_error resolve_active_process_endpoint(
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    enum micros_grant_error inactive_error,
    const struct micros_process **process,
    const struct endpoint_record **endpoint
)
{
    const struct micros_process *resolved_process;
    const struct endpoint_record *record;
    enum kernel_object_error obj_error =
        process_resolve(objects, process_handle, &resolved_process);

    if (obj_error == KERNEL_OBJECT_ERROR_STALE) {
        return GRANT_ERROR_DEAD_ENDPOINT;
    }
    if (obj_error != KERNEL_OBJECT_OK) {
        return GRANT_ERROR_INVARIANT;
    }
    if (resolved_process->primary_endpoint == PROCESS_ENDPOINT_NONE) {
        return inactive_error;
    }
    record = &endpoint_registry->endpoints[process_handle.slot];
    if (record->state == ENDPOINT_STATE_FREE
        || record->value != resolved_process->primary_endpoint) {
        return GRANT_ERROR_INVARIANT;
    }
    if (record->state != ENDPOINT_STATE_ACTIVE) {
        return record->state == ENDPOINT_STATE_SOURCE_ONLY
            ? GRANT_ERROR_STATE
            : inactive_error;
    }
    if (process != NULL) {
        *process = resolved_process;
    }
    if (endpoint != NULL) {
        *endpoint = record;
    }
    return GRANT_OK;
}

enum micros_grant_error grant_pack(size_t slot, uint32_t generation, grant_t *grant)
{
    grant_t candidate;

    if (
        grant == NULL
        || slot >= GRANT_CAPACITY
        || generation == 0U
        || generation > GRANT_GENERATION_MAX
    ) {
        return GRANT_ERROR_ARGUMENT;
    }
    candidate = (generation << GRANT_SLOT_BITS) | (grant_t)slot;
    if (candidate == GRANT_NONE) {
        return GRANT_ERROR_ARGUMENT;
    }
    *grant = candidate;
    return GRANT_OK;
}

enum micros_grant_error grant_unpack(
    grant_t grant,
    size_t *slot,
    uint32_t *generation
)
{
    size_t decoded_slot;
    uint32_t decoded_generation;

    if (grant == GRANT_NONE || slot == NULL || generation == NULL) {
        return GRANT_ERROR_ARGUMENT;
    }
    decoded_slot = grant & ((UINT32_C(1) << GRANT_SLOT_BITS) - 1U);
    decoded_generation = grant >> GRANT_SLOT_BITS;
    if (
        decoded_slot >= GRANT_CAPACITY
        || decoded_generation == 0U
        || decoded_generation > GRANT_GENERATION_MAX
    ) {
        return GRANT_ERROR_ARGUMENT;
    }
    *slot = decoded_slot;
    *generation = decoded_generation;
    return GRANT_OK;
}

enum micros_grant_error grant_registry_initialize(struct micros_grant_registry *registry)
{
    if (registry == NULL) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic == GRANT_REGISTRY_MAGIC) {
        return GRANT_ERROR_ALREADY_INITIALIZED;
    }
    if (!bytes_are_zero(registry, sizeof(*registry))) {
        return GRANT_ERROR_STATE;
    }
    registry->initialization_magic = GRANT_REGISTRY_MAGIC;
    registry->free_head = UINT32_C(1) << GRANT_SLOT_BITS;
    for (size_t i = 0U; i < GRANT_CAPACITY; ++i) {
        registry->grants[i].state = GRANT_SLOT_FREE;
        registry->grants[i].generation = 1U;
        clear_record_links(&registry->grants[i]);
        registry->grants[i].free_next = i + 1U == GRANT_CAPACITY
            ? GRANT_NONE
            : (UINT32_C(1) << GRANT_SLOT_BITS) | (uint32_t)(i + 1U);
    }
    for (size_t i = 0U; i < PROCESS_CAPACITY; ++i) {
        registry->participants[i].endpoint = ENDPOINT_NONE;
        registry->participants[i].head = GRANT_NONE;
    }
    return GRANT_OK;
}

/* ---- Diagnostic / test-only whole-table validation ---- */

static bool authority_is_zero(const struct micros_grant_record *record)
{
    return bytes_are_zero(
        (const unsigned char *)record + offsetof(struct micros_grant_record, grantor),
        sizeof(*record) - offsetof(struct micros_grant_record, grantor)
    );
}

static enum micros_grant_error validate_record_storage(
    const struct micros_grant_record *record,
    size_t slot
)
{
    grant_t grant;
    struct micros_process_handle grantor;
    struct micros_process_handle grantee;

    if (record->generation == 0U || record->generation > GRANT_GENERATION_MAX) {
        return GRANT_ERROR_INVARIANT;
    }
    if (record->state == GRANT_SLOT_FREE) {
        return (
            authority_is_zero(record)
            && grant_pack(slot, record->generation, &grant) == GRANT_OK
            && link_token_has_shape(record->free_next)
            && record->free_next != grant
            && links_are_null(&record->grantor_link)
            && links_are_null(&record->grantee_link)
        ) ? GRANT_OK : GRANT_ERROR_INVARIANT;
    }
    if (record->state == GRANT_SLOT_QUARANTINED) {
        bool next_is_packable = (
            record->generation < GRANT_GENERATION_MAX
            && grant_pack(slot, record->generation + 1U, &grant) == GRANT_OK
        );

        return (
            authority_is_zero(record)
            && !next_is_packable
            && record->free_next == GRANT_NONE
            && links_are_null(&record->grantor_link)
            && links_are_null(&record->grantee_link)
        ) ? GRANT_OK : GRANT_ERROR_INVARIANT;
    }
    if (
        record->state != GRANT_SLOT_ACTIVE
        || grant_pack(slot, record->generation, &grant) != GRANT_OK
        || !permissions_are_valid(record->permissions)
        || !range_is_valid(record->base, record->length)
        || record->free_next != GRANT_NONE
        || !links_have_shape(&record->grantor_link, grant)
        || !links_have_shape(&record->grantee_link, grant)
        || endpoint_unpack(record->grantor_endpoint, &grantor) != ENDPOINT_OK
        || endpoint_unpack(record->grantee_endpoint, &grantee) != ENDPOINT_OK
        || grantor.slot >= PROCESS_CAPACITY
        || grantee.slot >= PROCESS_CAPACITY
        || grantor.slot == grantee.slot
        || !process_handles_equal(grantor, record->grantor)
    ) {
        return GRANT_ERROR_INVARIANT;
    }
    return GRANT_OK;
}

static bool validate_registry_indexes(const struct micros_grant_registry *registry)
{
    uint64_t free_seen[GRANT_MASK_WORDS];
    uint64_t grantor_seen[GRANT_MASK_WORDS];
    uint64_t grantee_seen[GRANT_MASK_WORDS];
    grant_t cursor = registry->free_head;

    clear_bytes(free_seen, sizeof(free_seen));
    clear_bytes(grantor_seen, sizeof(grantor_seen));
    clear_bytes(grantee_seen, sizeof(grantee_seen));
    while (cursor != GRANT_NONE) {
        size_t s;
        uint32_t gen;
        const struct micros_grant_record *record;

        if (grant_unpack(cursor, &s, &gen) != GRANT_OK) {
            return false;
        }
        record = &registry->grants[s];
        if (record->state != GRANT_SLOT_FREE || record->generation != gen
            || grant_mask_test(free_seen, s)) {
            return false;
        }
        grant_mask_set(free_seen, s);
        cursor = record->free_next;
    }
    for (size_t slot = 0U; slot < PROCESS_CAPACITY; ++slot) {
        const struct grant_endpoint_index *root = &registry->participants[slot];
        struct micros_process_handle owner;
        grant_t previous = GRANT_NONE;

        if (root->head == GRANT_NONE) {
            if (root->endpoint != ENDPOINT_NONE) {
                return false;
            }
            continue;
        }
        if (endpoint_unpack(root->endpoint, &owner) != ENDPOINT_OK
            || owner.slot != slot) {
            return false;
        }
        cursor = root->head;
        while (cursor != GRANT_NONE) {
            size_t s;
            uint32_t gen;
            const struct micros_grant_record *record;
            bool is_grantor;
            const struct grant_link *link;
            uint64_t *seen;

            if (grant_unpack(cursor, &s, &gen) != GRANT_OK) {
                return false;
            }
            record = &registry->grants[s];
            if (
                record->state != GRANT_SLOT_ACTIVE
                || record->generation != gen
                || (record->grantor_endpoint == root->endpoint)
                    == (record->grantee_endpoint == root->endpoint)
            ) {
                return false;
            }
            is_grantor = record->grantor_endpoint == root->endpoint;
            link = is_grantor ? &record->grantor_link : &record->grantee_link;
            seen = is_grantor ? grantor_seen : grantee_seen;
            if (link->previous != previous || grant_mask_test(seen, s)) {
                return false;
            }
            grant_mask_set(seen, s);
            previous = cursor;
            cursor = link->next;
        }
    }
    for (size_t slot = 0U; slot < GRANT_CAPACITY; ++slot) {
        const struct micros_grant_record *record = &registry->grants[slot];

        if (
            grant_mask_test(free_seen, slot) != (record->state == GRANT_SLOT_FREE)
            || grant_mask_test(grantor_seen, slot) != (record->state == GRANT_SLOT_ACTIVE)
            || grant_mask_test(grantee_seen, slot) != (record->state == GRANT_SLOT_ACTIVE)
        ) {
            return false;
        }
    }
    return true;
}

enum micros_grant_error grant_registry_validate(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
)
{
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    MICROS_TEST_WORK_HIT("boot02-grant-registry", MICROS_WORK_OWNER_KERNEL_GRANT,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    size_t active_count = 0U;

    if (registry == NULL || endpoint_registry == NULL || objects == NULL) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic != GRANT_REGISTRY_MAGIC) {
        return GRANT_ERROR_NOT_INITIALIZED;
    }
    if (registry->active_count > GRANT_CAPACITY || !link_token_has_shape(registry->free_head)) {
        return GRANT_ERROR_INVARIANT;
    }
    for (size_t i = 0U; i < GRANT_CAPACITY; ++i) {
        if (validate_record_storage(&registry->grants[i], i) != GRANT_OK) {
            return GRANT_ERROR_INVARIANT;
        }
        if (registry->grants[i].state == GRANT_SLOT_ACTIVE) {
            ++active_count;
        }
    }
    if (active_count != registry->active_count) {
        return GRANT_ERROR_INVARIANT;
    }
    if (endpoint_registry_validate_objects(endpoint_registry, objects) != ENDPOINT_OK) {
        return GRANT_ERROR_INVARIANT;
    }
    for (size_t i = 0U; i < GRANT_CAPACITY; ++i) {
        const struct micros_grant_record *record = &registry->grants[i];
        const struct micros_process *grantor_process;
        const struct endpoint_record *grantor_ep;
        const struct endpoint_record *grantee_ep;

        if (record->state != GRANT_SLOT_ACTIVE) {
            continue;
        }
        if (
            process_resolve(objects, record->grantor, &grantor_process) != KERNEL_OBJECT_OK
            || grantor_process->primary_endpoint != record->grantor_endpoint
            || grantor_process->privilege_profile == 0U
            || endpoint_resolve_internal(
                endpoint_registry, objects, record->grantor_endpoint, &grantor_ep
            ) != ENDPOINT_OK
            || (grantor_ep->state != ENDPOINT_STATE_ACTIVE
                && grantor_ep->state != ENDPOINT_STATE_SOURCE_ONLY)
            || !process_handles_equal(grantor_ep->owner, record->grantor)
            || endpoint_resolve_internal(
                endpoint_registry, objects, record->grantee_endpoint, &grantee_ep
            ) != ENDPOINT_OK
            || (grantee_ep->state != ENDPOINT_STATE_ACTIVE
                && grantee_ep->state != ENDPOINT_STATE_SOURCE_ONLY)
            || grantee_ep->value == record->grantor_endpoint
        ) {
            return GRANT_ERROR_INVARIANT;
        }
    }
    return validate_registry_indexes(registry) ? GRANT_OK : GRANT_ERROR_INVARIANT;
}

/* ---- Runtime O(1) grant operations ---- */

static struct grant_endpoint_index *participant_root(
    struct micros_grant_registry *registry,
    endpoint_t endpoint
)
{
    return &registry->participants[endpoint & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U)];
}

static struct grant_link *member_link(
    struct micros_grant_registry *registry,
    endpoint_t endpoint,
    grant_t token
)
{
    struct micros_grant_record *record = &registry->grants[grant_slot(token)];

    return record->grantor_endpoint == endpoint ? &record->grantor_link : &record->grantee_link;
}

static void unlink_member(
    struct micros_grant_registry *registry,
    endpoint_t endpoint,
    const struct grant_link *link
)
{
    struct grant_endpoint_index *root = participant_root(registry, endpoint);

    if (link->previous == GRANT_NONE) {
        root->head = link->next;
    } else {
        member_link(registry, endpoint, link->previous)->next = link->next;
    }
    if (link->next != GRANT_NONE) {
        member_link(registry, endpoint, link->next)->previous = link->previous;
    }
    if (root->head == GRANT_NONE) {
        root->endpoint = ENDPOINT_NONE;
    }
}

static void insert_member(
    struct micros_grant_registry *registry,
    endpoint_t endpoint,
    grant_t token,
    const struct grant_link *link
)
{
    struct grant_endpoint_index *root = participant_root(registry, endpoint);

    if (link->next != GRANT_NONE) {
        member_link(registry, endpoint, link->next)->previous = token;
    }
    root->endpoint = endpoint;
    root->head = token;
}

static void retire_record(struct micros_grant_registry *registry, size_t slot)
{
    struct micros_grant_record *record = &registry->grants[slot];
    grant_t grant;
    uint32_t next_generation = record->generation + 1U;
    bool next_is_packable = (
        record->generation < GRANT_GENERATION_MAX
        && grant_pack(slot, next_generation, &grant) == GRANT_OK
    );

    unlink_member(registry, record->grantor_endpoint, &record->grantor_link);
    unlink_member(registry, record->grantee_endpoint, &record->grantee_link);
    clear_bytes(record, sizeof(*record));
    clear_record_links(record);
    if (next_is_packable) {
        record->state = GRANT_SLOT_FREE;
        record->generation = next_generation;
        record->free_next = registry->free_head;
        registry->free_head = grant;
    } else {
        record->state = GRANT_SLOT_QUARANTINED;
        record->generation = next_generation - 1U;
    }
    --registry->active_count;
}

enum micros_grant_error grant_prepare_create(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    struct grant_create_plan *plan
)
{
    const struct micros_process *grantor_process;
    const struct endpoint_record *grantor_endpoint;
    const struct endpoint_record *grantee_endpoint;
    const struct micros_grant_record *free_record;
    struct grant_create_plan candidate_plan;
    grant_t candidate;
    enum micros_grant_error error;
    size_t slot;

    if (
        registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || plan == NULL
        || grantee == ENDPOINT_NONE
        || grantee == ENDPOINT_ANY
        || !permissions_are_valid(permissions)
    ) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (!range_is_valid(base, length)) {
        return GRANT_ERROR_RANGE;
    }
    error = grant_preflight_context(registry, endpoint_registry, objects);
    if (error != GRANT_OK) {
        return error;
    }
    error = resolve_active_process_endpoint(
        endpoint_registry, objects, grantor, GRANT_ERROR_STATE,
        &grantor_process, &grantor_endpoint
    );
    if (error != GRANT_OK) {
        return error;
    }
    error = map_endpoint_error(
        endpoint_resolve_active(endpoint_registry, objects, grantee, &grantee_endpoint)
    );
    if (error != GRANT_OK) {
        return error;
    }
    if (grantee_endpoint->value == grantor_endpoint->value) {
        return GRANT_ERROR_UNAUTHORIZED;
    }
    candidate = registry->free_head;
    if (candidate == GRANT_NONE) {
        return GRANT_ERROR_CAPACITY;
    }
    slot = grant_slot(candidate);
    free_record = &registry->grants[slot];
    clear_bytes(&candidate_plan, sizeof(candidate_plan));
    candidate_plan.active = true;
    candidate_plan.slot = slot;
    candidate_plan.grant = candidate;
    candidate_plan.free_next = free_record->free_next;
    candidate_plan.record.state = GRANT_SLOT_ACTIVE;
    candidate_plan.record.generation = free_record->generation;
    candidate_plan.record.free_next = GRANT_NONE;
    candidate_plan.record.grantor_link.previous = GRANT_NONE;
    candidate_plan.record.grantor_link.next = registry->participants[grantor.slot].head;
    candidate_plan.record.grantee_link.previous = GRANT_NONE;
    candidate_plan.record.grantee_link.next = registry->participants[grantee_endpoint->owner.slot].head;
    candidate_plan.record.grantor = grantor;
    candidate_plan.record.grantor_endpoint = grantor_process->primary_endpoint;
    candidate_plan.record.grantee_endpoint = grantee;
    candidate_plan.record.base = base;
    candidate_plan.record.length = length;
    candidate_plan.record.permissions = permissions;
    copy_bytes(plan, &candidate_plan, sizeof(*plan));
    return GRANT_OK;
}

void grant_commit_create_prevalidated(
    struct micros_grant_registry *registry,
    struct grant_create_plan *plan,
    grant_t *grant
)
{
    registry->free_head = plan->free_next;
    copy_bytes(&registry->grants[plan->slot], &plan->record, sizeof(plan->record));
    insert_member(registry, plan->record.grantor_endpoint, plan->grant, &plan->record.grantor_link);
    insert_member(registry, plan->record.grantee_endpoint, plan->grant, &plan->record.grantee_link);
    ++registry->active_count;
    *grant = plan->grant;
    clear_bytes(plan, sizeof(*plan));
}

enum micros_grant_error micros_grant_create(
    struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    grant_t *grant
)
{
    struct grant_create_plan plan;
    enum micros_grant_error error;

    if (grant == NULL) {
        return GRANT_ERROR_ARGUMENT;
    }
    error = grant_prepare_create(
        registry, endpoint_registry, objects, grantor, grantee, base, length, permissions, &plan
    );
    if (error != GRANT_OK) {
        return error;
    }
    grant_commit_create_prevalidated(registry, &plan, grant);
    return GRANT_OK;
}

static enum micros_grant_error resolve_owned_record(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    grant_t grant,
    size_t *slot,
    const struct micros_grant_record **record
)
{
    const struct endpoint_record *grantor_endpoint;
    const struct micros_grant_record *candidate;
    uint32_t generation;
    enum micros_grant_error error = grant_unpack(grant, slot, &generation);

    if (error != GRANT_OK) {
        return error;
    }
    error = grant_preflight_context(registry, endpoint_registry, objects);
    if (error != GRANT_OK) {
        return error;
    }
    error = resolve_active_process_endpoint(
        endpoint_registry, objects, grantor, GRANT_ERROR_DEAD_ENDPOINT,
        NULL, &grantor_endpoint
    );
    if (error != GRANT_OK) {
        return error;
    }
    candidate = &registry->grants[*slot];
    if (candidate->state != GRANT_SLOT_ACTIVE || candidate->generation != generation) {
        return GRANT_ERROR_STALE_GRANT;
    }
    if (
        !process_handles_equal(candidate->grantor, grantor)
        || candidate->grantor_endpoint != grantor_endpoint->value
    ) {
        return GRANT_ERROR_UNAUTHORIZED;
    }
    *record = candidate;
    return GRANT_OK;
}

enum micros_grant_error grant_inspect(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    grant_t grant,
    struct micros_grant_record *record
)
{
    const struct micros_grant_record *resolved;
    size_t slot;
    enum micros_grant_error error;

    if (record == NULL) {
        return GRANT_ERROR_ARGUMENT;
    }
    error = resolve_owned_record(
        registry, endpoint_registry, objects, grantor, grant, &slot, &resolved
    );
    if (error != GRANT_OK) {
        return error;
    }
    (void)slot;
    copy_bytes(record, resolved, sizeof(*record));
    return GRANT_OK;
}

enum micros_grant_error micros_grant_revoke(
    struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    grant_t grant
)
{
    const struct micros_grant_record *resolved;
    size_t slot;
    enum micros_grant_error error = resolve_owned_record(
        registry, endpoint_registry, objects, grantor, grant, &slot, &resolved
    );

    if (error != GRANT_OK) {
        return error;
    }
    (void)resolved;
    retire_record(registry, slot);
    return GRANT_OK;
}

enum micros_grant_error grant_prepare_endpoint_cancel(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    struct grant_cancel_plan *plan
)
{
    struct endpoint_selection closing;
    const struct grant_endpoint_index *root;
    uint64_t selected_slots[GRANT_MASK_WORDS];
    uint32_t expected_generation[GRANT_CAPACITY];
    grant_t cursor;
    size_t visited = 0U;
    enum micros_endpoint_error endpoint_error;
    enum micros_grant_error error;

    if (
        registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || plan == NULL
        || endpoint == ENDPOINT_NONE
        || endpoint == ENDPOINT_ANY
    ) {
        return GRANT_ERROR_ARGUMENT;
    }
    error = grant_preflight_context(registry, endpoint_registry, objects);
    if (error != GRANT_OK) {
        return error;
    }
    endpoint_error = endpoint_select(endpoint_registry, objects, endpoint, &closing);
    if (endpoint_error != ENDPOINT_OK) {
        return map_endpoint_error(endpoint_error);
    }
    if (
        closing.record->state != ENDPOINT_STATE_ACTIVE
        && closing.record->state != ENDPOINT_STATE_SOURCE_ONLY
    ) {
        return GRANT_ERROR_STATE;
    }
    root = &registry->participants[closing.record->owner.slot];
    if (root->head != GRANT_NONE && root->endpoint != endpoint) {
        return GRANT_ERROR_INVARIANT;
    }
    clear_bytes(selected_slots, sizeof(selected_slots));
    cursor = root->head;
    while (cursor != GRANT_NONE) {
        size_t slot = grant_slot(cursor);
        const struct micros_grant_record *record = &registry->grants[slot];
        const struct grant_link *link;

        if (
            visited >= GRANT_CAPACITY
            || record->state != GRANT_SLOT_ACTIVE
            || grant_mask_test(selected_slots, slot)
        ) {
            return GRANT_ERROR_INVARIANT;
        }
        grant_mask_set(selected_slots, slot);
        expected_generation[slot] = record->generation;
        ++visited;
        link = record->grantor_endpoint == endpoint
            ? &record->grantor_link
            : &record->grantee_link;
        cursor = link->next;
    }

    plan->registry_identity = (uintptr_t)registry;
    plan->endpoint = endpoint;
    for (size_t w = 0U; w < GRANT_MASK_WORDS; ++w) {
        uint64_t remaining = selected_slots[w];

        plan->selected_slots[w] = remaining;
        while (remaining != 0U) {
            size_t slot = (w << 6) + lowest_selected_slot(remaining);

            plan->expected_generation[slot] = expected_generation[slot];
            remaining &= remaining - UINT64_C(1);
        }
    }
    plan->active = true;
    return GRANT_OK;
}

enum micros_grant_error grant_commit_endpoint_cancel(
    struct micros_grant_registry *registry,
    struct grant_cancel_plan *plan
)
{
    if (registry == NULL || plan == NULL) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (!plan->active || plan->registry_identity != (uintptr_t)registry) {
        return GRANT_ERROR_STATE;
    }
    if (registry->initialization_magic != GRANT_REGISTRY_MAGIC) {
        return GRANT_ERROR_INVARIANT;
    }
    for (size_t w = 0U; w < GRANT_MASK_WORDS; ++w) {
        uint64_t remaining = plan->selected_slots[w];

        while (remaining != 0U) {
            size_t slot = (w << 6) + lowest_selected_slot(remaining);
            const struct micros_grant_record *record = &registry->grants[slot];

            if (
                record->state != GRANT_SLOT_ACTIVE
                || record->generation != plan->expected_generation[slot]
                || (record->grantor_endpoint != plan->endpoint
                    && record->grantee_endpoint != plan->endpoint)
            ) {
                return GRANT_ERROR_INVARIANT;
            }
            remaining &= remaining - UINT64_C(1);
        }
    }
    plan->active = false;
    for (size_t w = 0U; w < GRANT_MASK_WORDS; ++w) {
        uint64_t remaining = plan->selected_slots[w];

        while (remaining != 0U) {
            retire_record(registry, (w << 6) + lowest_selected_slot(remaining));
            remaining &= remaining - UINT64_C(1);
        }
    }
    return GRANT_OK;
}

enum micros_grant_error grant_prepare_copy_authority(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission,
    struct grant_copy_authority *authority
)
{
    const struct micros_process *grantee_process;
    const struct endpoint_record *grantor_record;
    const struct micros_grant_record *record;
    size_t slot;
    uint32_t generation;
    enum micros_grant_error error;

    if (
        grant_registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || authority == NULL
        || (required_permission != GRANT_PERMISSION_READ
            && required_permission != GRANT_PERMISSION_WRITE)
        || grantor_endpoint == ENDPOINT_NONE
        || grantor_endpoint == ENDPOINT_ANY
    ) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (length > GRANT_COPY_MAX || SIZE_MAX - grant_offset < length) {
        return GRANT_ERROR_RANGE;
    }
    error = grant_unpack(grant, &slot, &generation);
    if (error != GRANT_OK) {
        return error;
    }
    error = grant_preflight_context(grant_registry, endpoint_registry, objects);
    if (error != GRANT_OK) {
        return error == GRANT_ERROR_NOT_INITIALIZED
            ? GRANT_ERROR_INVARIANT
            : error;
    }
    error = resolve_active_process_endpoint(
        endpoint_registry, objects, grantee, GRANT_ERROR_DEAD_ENDPOINT,
        &grantee_process, NULL
    );
    if (error != GRANT_OK) {
        return error;
    }
    record = &grant_registry->grants[slot];
    if (record->state != GRANT_SLOT_ACTIVE || record->generation != generation) {
        return GRANT_ERROR_STALE_GRANT;
    }
    if (record->grantee_endpoint != grantee_process->primary_endpoint) {
        return GRANT_ERROR_UNAUTHORIZED;
    }
    error = map_endpoint_error(
        endpoint_resolve_active(endpoint_registry, objects, grantor_endpoint, &grantor_record)
    );
    if (error != GRANT_OK) {
        return error;
    }
    if (
        record->grantor_endpoint != grantor_record->value
        || !process_handles_equal(record->grantor, grantor_record->owner)
        || (record->permissions & required_permission) != required_permission
    ) {
        return GRANT_ERROR_UNAUTHORIZED;
    }
    if (grant_offset + length > record->length || UINTPTR_MAX - record->base < grant_offset) {
        return GRANT_ERROR_RANGE;
    }
    authority->grantor = record->grantor;
    authority->grantee = grantee;
    authority->remote_address = record->base + grant_offset;
    authority->length = length;
    authority->required_permission = required_permission;
    return GRANT_OK;
}

/* ---- ABI error mapping and syscall register parsing ---- */

bool grant_abi_map_error(enum micros_grant_error error, uint64_t *result)
{
    int64_t mapped;

    if (result == NULL) {
        return false;
    }
    switch (error) {
    case GRANT_OK:
        mapped = SYSCALL_ABI_OK;
        break;
    case GRANT_ERROR_ARGUMENT:
        mapped = SYSCALL_ABI_ARGUMENT;
        break;
    case GRANT_ERROR_CAPACITY:
        mapped = SYSCALL_ABI_CAPACITY;
        break;
    case GRANT_ERROR_STALE_GRANT:
        mapped = SYSCALL_ABI_STALE_GRANT;
        break;
    case GRANT_ERROR_DEAD_ENDPOINT:
        mapped = SYSCALL_ABI_DEAD_ENDPOINT;
        break;
    case GRANT_ERROR_UNAUTHORIZED:
        mapped = SYSCALL_ABI_UNAUTHORIZED;
        break;
    case GRANT_ERROR_RANGE:
        mapped = SYSCALL_ABI_RANGE;
        break;
    case GRANT_ERROR_STATE:
        mapped = SYSCALL_ABI_STATE;
        break;
    case GRANT_ERROR_FAULT:
        mapped = SYSCALL_ABI_MEMORY_FAULT;
        break;
    default:
        return false;
    }
    *result = (uint64_t)mapped;
    return true;
}

enum syscall_abi_result grant_syscall_decode(
    const struct syscall_arguments *arguments,
    struct grant_syscall_request *request
)
{
    struct grant_syscall_request candidate;

    if (arguments == NULL || request == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    clear_bytes(&candidate, sizeof(candidate));
    candidate.operation = arguments->a7;
    switch (candidate.operation) {
    case SYSCALL_ABI_GRANT_CREATE:
        if (arguments->a0 > UINT32_MAX || arguments->a3 > UINT32_MAX
            || arguments->a4 != 0U || arguments->a5 != 0U || arguments->a6 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        candidate.endpoint = (uint32_t)arguments->a0;
        candidate.local_address = (uintptr_t)arguments->a1;
        candidate.length = (size_t)arguments->a2;
        candidate.permissions = (uint32_t)arguments->a3;
        break;
    case SYSCALL_ABI_GRANT_REVOKE:
        if (arguments->a0 > UINT32_MAX || arguments->a1 != 0U || arguments->a2 != 0U
            || arguments->a3 != 0U || arguments->a4 != 0U || arguments->a5 != 0U
            || arguments->a6 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        candidate.grant = (uint32_t)arguments->a0;
        break;
    case SYSCALL_ABI_GRANT_COPY_FROM:
    case SYSCALL_ABI_GRANT_COPY_TO:
        if (arguments->a0 > UINT32_MAX || arguments->a1 > UINT32_MAX
            || arguments->a5 != 0U || arguments->a6 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        candidate.endpoint = (uint32_t)arguments->a0;
        candidate.grant = (uint32_t)arguments->a1;
        candidate.offset = arguments->a2;
        candidate.local_address = (uintptr_t)arguments->a3;
        candidate.length = (size_t)arguments->a4;
        break;
    case SYSCALL_ABI_GRANT_VALIDATE:
        if (arguments->a0 > UINT32_MAX || arguments->a1 > UINT32_MAX
            || arguments->a4 > UINT32_MAX || arguments->a5 != 0U || arguments->a6 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        candidate.endpoint = (uint32_t)arguments->a0;
        candidate.grant = (uint32_t)arguments->a1;
        candidate.offset = arguments->a2;
        candidate.length = (size_t)arguments->a3;
        candidate.permissions = (uint32_t)arguments->a4;
        break;
    default:
        return SYSCALL_ABI_ARGUMENT;
    }
    copy_bytes(request, &candidate, sizeof(*request));
    return SYSCALL_ABI_OK;
}
