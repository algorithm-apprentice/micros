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

#define MICROS_GRANT_REGISTRY_MAGIC UINT64_C(0x4d4943524f534752)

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
    case MICROS_ENDPOINT_OK:
        return MICROS_GRANT_OK;
    case MICROS_ENDPOINT_ERROR_ARGUMENT:
    case MICROS_ENDPOINT_ERROR_ENDPOINT:
        return MICROS_GRANT_ERROR_ARGUMENT;
    case MICROS_ENDPOINT_ERROR_STALE:
        return MICROS_GRANT_ERROR_DEAD_ENDPOINT;
    case MICROS_ENDPOINT_ERROR_STATE:
    case MICROS_ENDPOINT_ERROR_CLOSING:
        return MICROS_GRANT_ERROR_STATE;
    case MICROS_ENDPOINT_ERROR_UNAUTHORIZED:
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    default:
        return MICROS_GRANT_ERROR_INVARIANT;
    }
}

static bool permissions_are_valid(uint32_t permissions)
{
    return permissions != 0U && (permissions & ~MICROS_GRANT_PERMISSION_DEFINED_MASK) == 0U;
}

static bool range_is_valid(uintptr_t base, size_t length)
{
    return (
        base >= MICROS_USER_VIRTUAL_BASE
        && base < MICROS_USER_VIRTUAL_END
        && length != 0U
        && length <= MICROS_USER_VIRTUAL_END - base
    );
}

static size_t grant_slot(micros_grant_t grant)
{
    return grant & ((UINT32_C(1) << MICROS_GRANT_SLOT_BITS) - 1U);
}

static bool link_token_has_shape(micros_grant_t token)
{
    size_t slot;
    uint32_t generation;

    return token == MICROS_GRANT_NONE || micros_grant_unpack(token, &slot, &generation) == MICROS_GRANT_OK;
}

static bool links_are_null(const struct micros_grant_link *link)
{
    return link->previous == MICROS_GRANT_NONE && link->next == MICROS_GRANT_NONE;
}

static bool links_have_shape(const struct micros_grant_link *link, micros_grant_t self)
{
    return (
        link_token_has_shape(link->previous)
        && link_token_has_shape(link->next)
        && link->previous != self
        && link->next != self
        && (link->previous == MICROS_GRANT_NONE || link->previous != link->next)
    );
}

static void clear_record_links(struct micros_grant_record *record)
{
    record->free_next = MICROS_GRANT_NONE;
    record->grantor_link = (struct micros_grant_link){MICROS_GRANT_NONE, MICROS_GRANT_NONE};
    record->grantee_link = (struct micros_grant_link){MICROS_GRANT_NONE, MICROS_GRANT_NONE};
}

static bool grant_mask_test(const uint64_t mask[MICROS_GRANT_MASK_WORDS], size_t slot)
{
    return (mask[slot >> 6] & (UINT64_C(1) << (slot & 63U))) != 0U;
}

static void grant_mask_set(uint64_t mask[MICROS_GRANT_MASK_WORDS], size_t slot)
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

enum micros_grant_error micros_grant_preflight_context(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
)
{
    if (registry == NULL || endpoint_registry == NULL || objects == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic != MICROS_GRANT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_NOT_INITIALIZED;
    }
    if (endpoint_preflight_registry(endpoint_registry) != MICROS_ENDPOINT_OK
        || objects->initialization_magic != MICROS_KERNEL_OBJECTS_MAGIC) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    return MICROS_GRANT_OK;
}

static enum micros_grant_error resolve_active_process_endpoint(
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    enum micros_grant_error inactive_error,
    const struct micros_process **process,
    const struct micros_endpoint_record **endpoint
)
{
    const struct micros_process *resolved_process;
    const struct micros_endpoint_record *record;
    enum micros_kernel_object_error obj_error =
        micros_process_resolve(objects, process_handle, &resolved_process);

    if (obj_error == MICROS_KERNEL_OBJECT_ERROR_STALE) {
        return MICROS_GRANT_ERROR_DEAD_ENDPOINT;
    }
    if (obj_error != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (resolved_process->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE) {
        return inactive_error;
    }
    record = &endpoint_registry->endpoints[process_handle.slot];
    if (record->state == MICROS_ENDPOINT_STATE_FREE
        || record->value != resolved_process->primary_endpoint) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_GRANT_ERROR_STATE
            : inactive_error;
    }
    if (process != NULL) {
        *process = resolved_process;
    }
    if (endpoint != NULL) {
        *endpoint = record;
    }
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_pack(size_t slot, uint32_t generation, micros_grant_t *grant)
{
    micros_grant_t candidate;

    if (
        grant == NULL
        || slot >= MICROS_GRANT_CAPACITY
        || generation == 0U
        || generation > MICROS_GRANT_GENERATION_MAX
    ) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    candidate = (generation << MICROS_GRANT_SLOT_BITS) | (micros_grant_t)slot;
    if (candidate == MICROS_GRANT_NONE) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    *grant = candidate;
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_unpack(
    micros_grant_t grant,
    size_t *slot,
    uint32_t *generation
)
{
    size_t decoded_slot;
    uint32_t decoded_generation;

    if (grant == MICROS_GRANT_NONE || slot == NULL || generation == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    decoded_slot = grant & ((UINT32_C(1) << MICROS_GRANT_SLOT_BITS) - 1U);
    decoded_generation = grant >> MICROS_GRANT_SLOT_BITS;
    if (
        decoded_slot >= MICROS_GRANT_CAPACITY
        || decoded_generation == 0U
        || decoded_generation > MICROS_GRANT_GENERATION_MAX
    ) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    *slot = decoded_slot;
    *generation = decoded_generation;
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_registry_initialize(struct micros_grant_registry *registry)
{
    if (registry == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic == MICROS_GRANT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_ALREADY_INITIALIZED;
    }
    if (!bytes_are_zero(registry, sizeof(*registry))) {
        return MICROS_GRANT_ERROR_STATE;
    }
    registry->initialization_magic = MICROS_GRANT_REGISTRY_MAGIC;
    registry->free_head = UINT32_C(1) << MICROS_GRANT_SLOT_BITS;
    for (size_t i = 0U; i < MICROS_GRANT_CAPACITY; ++i) {
        registry->grants[i].state = MICROS_GRANT_SLOT_FREE;
        registry->grants[i].generation = 1U;
        clear_record_links(&registry->grants[i]);
        registry->grants[i].free_next = i + 1U == MICROS_GRANT_CAPACITY
            ? MICROS_GRANT_NONE
            : (UINT32_C(1) << MICROS_GRANT_SLOT_BITS) | (uint32_t)(i + 1U);
    }
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        registry->participants[i].endpoint = MICROS_ENDPOINT_NONE;
        registry->participants[i].head = MICROS_GRANT_NONE;
    }
    return MICROS_GRANT_OK;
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
    micros_grant_t grant;
    struct micros_process_handle grantor;
    struct micros_process_handle grantee;

    if (record->generation == 0U || record->generation > MICROS_GRANT_GENERATION_MAX) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (record->state == MICROS_GRANT_SLOT_FREE) {
        return (
            authority_is_zero(record)
            && micros_grant_pack(slot, record->generation, &grant) == MICROS_GRANT_OK
            && link_token_has_shape(record->free_next)
            && record->free_next != grant
            && links_are_null(&record->grantor_link)
            && links_are_null(&record->grantee_link)
        ) ? MICROS_GRANT_OK : MICROS_GRANT_ERROR_INVARIANT;
    }
    if (record->state == MICROS_GRANT_SLOT_QUARANTINED) {
        bool next_is_packable = (
            record->generation < MICROS_GRANT_GENERATION_MAX
            && micros_grant_pack(slot, record->generation + 1U, &grant) == MICROS_GRANT_OK
        );

        return (
            authority_is_zero(record)
            && !next_is_packable
            && record->free_next == MICROS_GRANT_NONE
            && links_are_null(&record->grantor_link)
            && links_are_null(&record->grantee_link)
        ) ? MICROS_GRANT_OK : MICROS_GRANT_ERROR_INVARIANT;
    }
    if (
        record->state != MICROS_GRANT_SLOT_ACTIVE
        || micros_grant_pack(slot, record->generation, &grant) != MICROS_GRANT_OK
        || !permissions_are_valid(record->permissions)
        || !range_is_valid(record->base, record->length)
        || record->free_next != MICROS_GRANT_NONE
        || !links_have_shape(&record->grantor_link, grant)
        || !links_have_shape(&record->grantee_link, grant)
        || micros_endpoint_unpack(record->grantor_endpoint, &grantor) != MICROS_ENDPOINT_OK
        || micros_endpoint_unpack(record->grantee_endpoint, &grantee) != MICROS_ENDPOINT_OK
        || grantor.slot >= MICROS_PROCESS_CAPACITY
        || grantee.slot >= MICROS_PROCESS_CAPACITY
        || grantor.slot == grantee.slot
        || !process_handles_equal(grantor, record->grantor)
    ) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    return MICROS_GRANT_OK;
}

static bool validate_registry_indexes(const struct micros_grant_registry *registry)
{
    uint64_t free_seen[MICROS_GRANT_MASK_WORDS];
    uint64_t grantor_seen[MICROS_GRANT_MASK_WORDS];
    uint64_t grantee_seen[MICROS_GRANT_MASK_WORDS];
    micros_grant_t cursor = registry->free_head;

    clear_bytes(free_seen, sizeof(free_seen));
    clear_bytes(grantor_seen, sizeof(grantor_seen));
    clear_bytes(grantee_seen, sizeof(grantee_seen));
    while (cursor != MICROS_GRANT_NONE) {
        size_t s;
        uint32_t gen;
        const struct micros_grant_record *record;

        if (micros_grant_unpack(cursor, &s, &gen) != MICROS_GRANT_OK) {
            return false;
        }
        record = &registry->grants[s];
        if (record->state != MICROS_GRANT_SLOT_FREE || record->generation != gen
            || grant_mask_test(free_seen, s)) {
            return false;
        }
        grant_mask_set(free_seen, s);
        cursor = record->free_next;
    }
    for (size_t slot = 0U; slot < MICROS_PROCESS_CAPACITY; ++slot) {
        const struct micros_grant_endpoint_index *root = &registry->participants[slot];
        struct micros_process_handle owner;
        micros_grant_t previous = MICROS_GRANT_NONE;

        if (root->head == MICROS_GRANT_NONE) {
            if (root->endpoint != MICROS_ENDPOINT_NONE) {
                return false;
            }
            continue;
        }
        if (micros_endpoint_unpack(root->endpoint, &owner) != MICROS_ENDPOINT_OK
            || owner.slot != slot) {
            return false;
        }
        cursor = root->head;
        while (cursor != MICROS_GRANT_NONE) {
            size_t s;
            uint32_t gen;
            const struct micros_grant_record *record;
            bool is_grantor;
            const struct micros_grant_link *link;
            uint64_t *seen;

            if (micros_grant_unpack(cursor, &s, &gen) != MICROS_GRANT_OK) {
                return false;
            }
            record = &registry->grants[s];
            if (
                record->state != MICROS_GRANT_SLOT_ACTIVE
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
    for (size_t slot = 0U; slot < MICROS_GRANT_CAPACITY; ++slot) {
        const struct micros_grant_record *record = &registry->grants[slot];

        if (
            grant_mask_test(free_seen, slot) != (record->state == MICROS_GRANT_SLOT_FREE)
            || grant_mask_test(grantor_seen, slot) != (record->state == MICROS_GRANT_SLOT_ACTIVE)
            || grant_mask_test(grantee_seen, slot) != (record->state == MICROS_GRANT_SLOT_ACTIVE)
        ) {
            return false;
        }
    }
    return true;
}

enum micros_grant_error micros_grant_registry_validate(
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
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    if (registry->initialization_magic != MICROS_GRANT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_NOT_INITIALIZED;
    }
    if (registry->active_count > MICROS_GRANT_CAPACITY || !link_token_has_shape(registry->free_head)) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    for (size_t i = 0U; i < MICROS_GRANT_CAPACITY; ++i) {
        if (validate_record_storage(&registry->grants[i], i) != MICROS_GRANT_OK) {
            return MICROS_GRANT_ERROR_INVARIANT;
        }
        if (registry->grants[i].state == MICROS_GRANT_SLOT_ACTIVE) {
            ++active_count;
        }
    }
    if (active_count != registry->active_count) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (micros_endpoint_registry_validate_objects(endpoint_registry, objects) != MICROS_ENDPOINT_OK) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    for (size_t i = 0U; i < MICROS_GRANT_CAPACITY; ++i) {
        const struct micros_grant_record *record = &registry->grants[i];
        const struct micros_process *grantor_process;
        const struct micros_endpoint_record *grantor_ep;
        const struct micros_endpoint_record *grantee_ep;

        if (record->state != MICROS_GRANT_SLOT_ACTIVE) {
            continue;
        }
        if (
            micros_process_resolve(objects, record->grantor, &grantor_process) != MICROS_KERNEL_OBJECT_OK
            || grantor_process->primary_endpoint != record->grantor_endpoint
            || grantor_process->privilege_profile == 0U
            || micros_endpoint_resolve_internal(
                endpoint_registry, objects, record->grantor_endpoint, &grantor_ep
            ) != MICROS_ENDPOINT_OK
            || (grantor_ep->state != MICROS_ENDPOINT_STATE_ACTIVE
                && grantor_ep->state != MICROS_ENDPOINT_STATE_SOURCE_ONLY)
            || !process_handles_equal(grantor_ep->owner, record->grantor)
            || micros_endpoint_resolve_internal(
                endpoint_registry, objects, record->grantee_endpoint, &grantee_ep
            ) != MICROS_ENDPOINT_OK
            || (grantee_ep->state != MICROS_ENDPOINT_STATE_ACTIVE
                && grantee_ep->state != MICROS_ENDPOINT_STATE_SOURCE_ONLY)
            || grantee_ep->value == record->grantor_endpoint
        ) {
            return MICROS_GRANT_ERROR_INVARIANT;
        }
    }
    return validate_registry_indexes(registry) ? MICROS_GRANT_OK : MICROS_GRANT_ERROR_INVARIANT;
}

/* ---- Runtime O(1) grant operations ---- */

static struct micros_grant_endpoint_index *participant_root(
    struct micros_grant_registry *registry,
    micros_endpoint_t endpoint
)
{
    return &registry->participants[endpoint & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)];
}

static struct micros_grant_link *member_link(
    struct micros_grant_registry *registry,
    micros_endpoint_t endpoint,
    micros_grant_t token
)
{
    struct micros_grant_record *record = &registry->grants[grant_slot(token)];

    return record->grantor_endpoint == endpoint ? &record->grantor_link : &record->grantee_link;
}

static void unlink_member(
    struct micros_grant_registry *registry,
    micros_endpoint_t endpoint,
    const struct micros_grant_link *link
)
{
    struct micros_grant_endpoint_index *root = participant_root(registry, endpoint);

    if (link->previous == MICROS_GRANT_NONE) {
        root->head = link->next;
    } else {
        member_link(registry, endpoint, link->previous)->next = link->next;
    }
    if (link->next != MICROS_GRANT_NONE) {
        member_link(registry, endpoint, link->next)->previous = link->previous;
    }
    if (root->head == MICROS_GRANT_NONE) {
        root->endpoint = MICROS_ENDPOINT_NONE;
    }
}

static void insert_member(
    struct micros_grant_registry *registry,
    micros_endpoint_t endpoint,
    micros_grant_t token,
    const struct micros_grant_link *link
)
{
    struct micros_grant_endpoint_index *root = participant_root(registry, endpoint);

    if (link->next != MICROS_GRANT_NONE) {
        member_link(registry, endpoint, link->next)->previous = token;
    }
    root->endpoint = endpoint;
    root->head = token;
}

static void retire_record(struct micros_grant_registry *registry, size_t slot)
{
    struct micros_grant_record *record = &registry->grants[slot];
    micros_grant_t grant;
    uint32_t next_generation = record->generation + 1U;
    bool next_is_packable = (
        record->generation < MICROS_GRANT_GENERATION_MAX
        && micros_grant_pack(slot, next_generation, &grant) == MICROS_GRANT_OK
    );

    unlink_member(registry, record->grantor_endpoint, &record->grantor_link);
    unlink_member(registry, record->grantee_endpoint, &record->grantee_link);
    clear_bytes(record, sizeof(*record));
    clear_record_links(record);
    if (next_is_packable) {
        record->state = MICROS_GRANT_SLOT_FREE;
        record->generation = next_generation;
        record->free_next = registry->free_head;
        registry->free_head = grant;
    } else {
        record->state = MICROS_GRANT_SLOT_QUARANTINED;
        record->generation = next_generation - 1U;
    }
    --registry->active_count;
}

enum micros_grant_error micros_grant_prepare_create(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    micros_endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    struct micros_grant_create_plan *plan
)
{
    const struct micros_process *grantor_process;
    const struct micros_endpoint_record *grantor_endpoint;
    const struct micros_endpoint_record *grantee_endpoint;
    const struct micros_grant_record *free_record;
    struct micros_grant_create_plan candidate_plan;
    micros_grant_t candidate;
    enum micros_grant_error error;
    size_t slot;

    if (
        registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || plan == NULL
        || grantee == MICROS_ENDPOINT_NONE
        || grantee == MICROS_ENDPOINT_ANY
        || !permissions_are_valid(permissions)
    ) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    if (!range_is_valid(base, length)) {
        return MICROS_GRANT_ERROR_RANGE;
    }
    error = micros_grant_preflight_context(registry, endpoint_registry, objects);
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    error = resolve_active_process_endpoint(
        endpoint_registry, objects, grantor, MICROS_GRANT_ERROR_STATE,
        &grantor_process, &grantor_endpoint
    );
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    error = map_endpoint_error(
        micros_endpoint_resolve_active(endpoint_registry, objects, grantee, &grantee_endpoint)
    );
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    if (grantee_endpoint->value == grantor_endpoint->value) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }
    candidate = registry->free_head;
    if (candidate == MICROS_GRANT_NONE) {
        return MICROS_GRANT_ERROR_CAPACITY;
    }
    slot = grant_slot(candidate);
    free_record = &registry->grants[slot];
    clear_bytes(&candidate_plan, sizeof(candidate_plan));
    candidate_plan.active = true;
    candidate_plan.slot = slot;
    candidate_plan.grant = candidate;
    candidate_plan.free_next = free_record->free_next;
    candidate_plan.record.state = MICROS_GRANT_SLOT_ACTIVE;
    candidate_plan.record.generation = free_record->generation;
    candidate_plan.record.free_next = MICROS_GRANT_NONE;
    candidate_plan.record.grantor_link.previous = MICROS_GRANT_NONE;
    candidate_plan.record.grantor_link.next = registry->participants[grantor.slot].head;
    candidate_plan.record.grantee_link.previous = MICROS_GRANT_NONE;
    candidate_plan.record.grantee_link.next = registry->participants[grantee_endpoint->owner.slot].head;
    candidate_plan.record.grantor = grantor;
    candidate_plan.record.grantor_endpoint = grantor_process->primary_endpoint;
    candidate_plan.record.grantee_endpoint = grantee;
    candidate_plan.record.base = base;
    candidate_plan.record.length = length;
    candidate_plan.record.permissions = permissions;
    copy_bytes(plan, &candidate_plan, sizeof(*plan));
    return MICROS_GRANT_OK;
}

void micros_grant_commit_create_prevalidated(
    struct micros_grant_registry *registry,
    struct micros_grant_create_plan *plan,
    micros_grant_t *grant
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
    micros_endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    micros_grant_t *grant
)
{
    struct micros_grant_create_plan plan;
    enum micros_grant_error error;

    if (grant == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    error = micros_grant_prepare_create(
        registry, endpoint_registry, objects, grantor, grantee, base, length, permissions, &plan
    );
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    micros_grant_commit_create_prevalidated(registry, &plan, grant);
    return MICROS_GRANT_OK;
}

static enum micros_grant_error resolve_owned_record(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    micros_grant_t grant,
    size_t *slot,
    const struct micros_grant_record **record
)
{
    const struct micros_process *grantor_process;
    const struct micros_endpoint_record *grantor_endpoint;
    const struct micros_grant_record *candidate;
    uint32_t generation;
    enum micros_grant_error error = micros_grant_unpack(grant, slot, &generation);

    if (error != MICROS_GRANT_OK) {
        return error;
    }
    error = micros_grant_preflight_context(registry, endpoint_registry, objects);
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    error = resolve_active_process_endpoint(
        endpoint_registry, objects, grantor, MICROS_GRANT_ERROR_DEAD_ENDPOINT,
        &grantor_process, &grantor_endpoint
    );
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    candidate = &registry->grants[*slot];
    if (candidate->state != MICROS_GRANT_SLOT_ACTIVE || candidate->generation != generation) {
        return MICROS_GRANT_ERROR_STALE_GRANT;
    }
    if (
        !process_handles_equal(candidate->grantor, grantor)
        || candidate->grantor_endpoint != grantor_endpoint->value
    ) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }
    (void)grantor_process;
    *record = candidate;
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_inspect(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    micros_grant_t grant,
    struct micros_grant_record *record
)
{
    const struct micros_grant_record *resolved;
    size_t slot;
    enum micros_grant_error error;

    if (record == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    error = resolve_owned_record(
        registry, endpoint_registry, objects, grantor, grant, &slot, &resolved
    );
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    (void)slot;
    copy_bytes(record, resolved, sizeof(*record));
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_revoke(
    struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantor,
    micros_grant_t grant
)
{
    const struct micros_grant_record *resolved;
    size_t slot;
    enum micros_grant_error error = resolve_owned_record(
        registry, endpoint_registry, objects, grantor, grant, &slot, &resolved
    );

    if (error != MICROS_GRANT_OK) {
        return error;
    }
    (void)resolved;
    retire_record(registry, slot);
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_prepare_endpoint_cancel(
    const struct micros_grant_registry *registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    struct micros_grant_cancel_plan *plan
)
{
    struct micros_endpoint_selection closing;
    const struct micros_grant_endpoint_index *root;
    uint64_t selected_slots[MICROS_GRANT_MASK_WORDS];
    uint32_t expected_generation[MICROS_GRANT_CAPACITY];
    micros_grant_t cursor;
    size_t visited = 0U;
    enum micros_endpoint_error endpoint_error;
    enum micros_grant_error error;

    if (
        registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || plan == NULL
        || endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
    ) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    error = micros_grant_preflight_context(registry, endpoint_registry, objects);
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    endpoint_error = micros_endpoint_select(endpoint_registry, objects, endpoint, &closing);
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return map_endpoint_error(endpoint_error);
    }
    if (
        closing.record->state != MICROS_ENDPOINT_STATE_ACTIVE
        && closing.record->state != MICROS_ENDPOINT_STATE_SOURCE_ONLY
    ) {
        return MICROS_GRANT_ERROR_STATE;
    }
    root = &registry->participants[closing.record->owner.slot];
    clear_bytes(selected_slots, sizeof(selected_slots));
    cursor = root->head;
    while (cursor != MICROS_GRANT_NONE) {
        size_t slot = grant_slot(cursor);
        const struct micros_grant_record *record = &registry->grants[slot];
        const struct micros_grant_link *link;

        if (
            visited >= MICROS_GRANT_CAPACITY
            || record->state != MICROS_GRANT_SLOT_ACTIVE
            || grant_mask_test(selected_slots, slot)
        ) {
            return MICROS_GRANT_ERROR_INVARIANT;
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
    for (size_t w = 0U; w < MICROS_GRANT_MASK_WORDS; ++w) {
        uint64_t remaining = selected_slots[w];

        plan->selected_slots[w] = remaining;
        while (remaining != 0U) {
            size_t slot = (w << 6) + lowest_selected_slot(remaining);

            plan->expected_generation[slot] = expected_generation[slot];
            remaining &= remaining - UINT64_C(1);
        }
    }
    plan->active = true;
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_commit_endpoint_cancel(
    struct micros_grant_registry *registry,
    struct micros_grant_cancel_plan *plan
)
{
    if (registry == NULL || plan == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    if (!plan->active || plan->registry_identity != (uintptr_t)registry) {
        return MICROS_GRANT_ERROR_STATE;
    }
    if (registry->initialization_magic != MICROS_GRANT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    for (size_t w = 0U; w < MICROS_GRANT_MASK_WORDS; ++w) {
        uint64_t remaining = plan->selected_slots[w];

        while (remaining != 0U) {
            size_t slot = (w << 6) + lowest_selected_slot(remaining);
            const struct micros_grant_record *record = &registry->grants[slot];

            if (
                record->state != MICROS_GRANT_SLOT_ACTIVE
                || record->generation != plan->expected_generation[slot]
                || (record->grantor_endpoint != plan->endpoint
                    && record->grantee_endpoint != plan->endpoint)
            ) {
                return MICROS_GRANT_ERROR_INVARIANT;
            }
            remaining &= remaining - UINT64_C(1);
        }
    }
    plan->active = false;
    for (size_t w = 0U; w < MICROS_GRANT_MASK_WORDS; ++w) {
        uint64_t remaining = plan->selected_slots[w];

        while (remaining != 0U) {
            retire_record(registry, (w << 6) + lowest_selected_slot(remaining));
            remaining &= remaining - UINT64_C(1);
        }
    }
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_prepare_copy_authority(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantee,
    micros_endpoint_t grantor_endpoint,
    micros_grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission,
    struct micros_grant_copy_authority *authority
)
{
    const struct micros_process *grantee_process;
    const struct micros_endpoint_record *grantee_record;
    const struct micros_endpoint_record *grantor_record;
    const struct micros_grant_record *record;
    size_t slot;
    uint32_t generation;
    enum micros_grant_error error;

    if (
        grant_registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || authority == NULL
        || (required_permission != MICROS_GRANT_PERMISSION_READ
            && required_permission != MICROS_GRANT_PERMISSION_WRITE)
        || grantor_endpoint == MICROS_ENDPOINT_NONE
        || grantor_endpoint == MICROS_ENDPOINT_ANY
    ) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    if (length > MICROS_GRANT_COPY_MAX || SIZE_MAX - grant_offset < length) {
        return MICROS_GRANT_ERROR_RANGE;
    }
    error = micros_grant_unpack(grant, &slot, &generation);
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    error = micros_grant_preflight_context(grant_registry, endpoint_registry, objects);
    if (error != MICROS_GRANT_OK) {
        return error == MICROS_GRANT_ERROR_NOT_INITIALIZED
            ? MICROS_GRANT_ERROR_INVARIANT
            : error;
    }
    error = resolve_active_process_endpoint(
        endpoint_registry, objects, grantee, MICROS_GRANT_ERROR_DEAD_ENDPOINT,
        &grantee_process, &grantee_record
    );
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    record = &grant_registry->grants[slot];
    if (record->state != MICROS_GRANT_SLOT_ACTIVE || record->generation != generation) {
        return MICROS_GRANT_ERROR_STALE_GRANT;
    }
    if (record->grantee_endpoint != grantee_process->primary_endpoint) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }
    error = map_endpoint_error(
        micros_endpoint_resolve_active(endpoint_registry, objects, grantor_endpoint, &grantor_record)
    );
    if (error != MICROS_GRANT_OK) {
        return error;
    }
    if (
        record->grantor_endpoint != grantor_record->value
        || !process_handles_equal(record->grantor, grantor_record->owner)
        || (record->permissions & required_permission) != required_permission
    ) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }
    if (grant_offset + length > record->length || UINTPTR_MAX - record->base < grant_offset) {
        return MICROS_GRANT_ERROR_RANGE;
    }
    authority->grantor = record->grantor;
    authority->grantee = grantee;
    authority->remote_address = record->base + grant_offset;
    authority->length = length;
    authority->required_permission = required_permission;
    (void)grantee_record;
    return MICROS_GRANT_OK;
}

/* ---- ABI error mapping and syscall register parsing ---- */

bool micros_grant_abi_map_error(enum micros_grant_error error, uint64_t *result)
{
    int64_t mapped;

    if (result == NULL) {
        return false;
    }
    switch (error) {
    case MICROS_GRANT_OK:
        mapped = MICROS_SYSCALL_ABI_OK;
        break;
    case MICROS_GRANT_ERROR_ARGUMENT:
        mapped = MICROS_SYSCALL_ABI_ARGUMENT;
        break;
    case MICROS_GRANT_ERROR_CAPACITY:
        mapped = MICROS_SYSCALL_ABI_CAPACITY;
        break;
    case MICROS_GRANT_ERROR_STALE_GRANT:
        mapped = MICROS_SYSCALL_ABI_STALE_GRANT;
        break;
    case MICROS_GRANT_ERROR_DEAD_ENDPOINT:
        mapped = MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
        break;
    case MICROS_GRANT_ERROR_UNAUTHORIZED:
        mapped = MICROS_SYSCALL_ABI_UNAUTHORIZED;
        break;
    case MICROS_GRANT_ERROR_RANGE:
        mapped = MICROS_SYSCALL_ABI_RANGE;
        break;
    case MICROS_GRANT_ERROR_STATE:
        mapped = MICROS_SYSCALL_ABI_STATE;
        break;
    case MICROS_GRANT_ERROR_FAULT:
        mapped = MICROS_SYSCALL_ABI_MEMORY_FAULT;
        break;
    default:
        return false;
    }
    *result = (uint64_t)mapped;
    return true;
}

enum micros_syscall_abi_result micros_grant_syscall_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_grant_syscall_request *request
)
{
    struct micros_grant_syscall_request candidate;

    if (arguments == NULL || request == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    clear_bytes(&candidate, sizeof(candidate));
    candidate.operation = arguments->a7;
    switch (candidate.operation) {
    case MICROS_SYSCALL_ABI_GRANT_CREATE:
        if (arguments->a0 > UINT32_MAX || arguments->a3 > UINT32_MAX
            || arguments->a4 != 0U || arguments->a5 != 0U || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.endpoint = (uint32_t)arguments->a0;
        candidate.local_address = (uintptr_t)arguments->a1;
        candidate.length = (size_t)arguments->a2;
        candidate.permissions = (uint32_t)arguments->a3;
        break;
    case MICROS_SYSCALL_ABI_GRANT_REVOKE:
        if (arguments->a0 > UINT32_MAX || arguments->a1 != 0U || arguments->a2 != 0U
            || arguments->a3 != 0U || arguments->a4 != 0U || arguments->a5 != 0U
            || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.grant = (uint32_t)arguments->a0;
        break;
    case MICROS_SYSCALL_ABI_GRANT_COPY_FROM:
    case MICROS_SYSCALL_ABI_GRANT_COPY_TO:
        if (arguments->a0 > UINT32_MAX || arguments->a1 > UINT32_MAX
            || arguments->a5 != 0U || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.endpoint = (uint32_t)arguments->a0;
        candidate.grant = (uint32_t)arguments->a1;
        candidate.offset = arguments->a2;
        candidate.local_address = (uintptr_t)arguments->a3;
        candidate.length = (size_t)arguments->a4;
        break;
    case MICROS_SYSCALL_ABI_GRANT_VALIDATE:
        if (arguments->a0 > UINT32_MAX || arguments->a1 > UINT32_MAX
            || arguments->a4 > UINT32_MAX || arguments->a5 != 0U || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.endpoint = (uint32_t)arguments->a0;
        candidate.grant = (uint32_t)arguments->a1;
        candidate.offset = arguments->a2;
        candidate.length = (size_t)arguments->a3;
        candidate.permissions = (uint32_t)arguments->a4;
        break;
    default:
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    copy_bytes(request, &candidate, sizeof(*request));
    return MICROS_SYSCALL_ABI_OK;
}
