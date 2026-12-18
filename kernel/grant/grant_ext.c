#include "kernel/grant/grant_ext.h"

#include "kernel/endpoint/endpoint_internal.h"
#include "micros/bootstrap.h"
#include "micros/syscall_abi.h"
#include "micros/user_address_space.h"

#define MICROS_GRANT_EXT_REGISTRY_MAGIC UINT64_C(0x47524e5445585431)

_Static_assert(
    MICROS_GRANT_EXT_CAPACITY == 64,
    "extended grant bitmasks require capacity == 64"
);
_Static_assert(
    MICROS_PROCESS_CAPACITY <= 64,
    "participant endpoint slots require MICROS_PROCESS_CAPACITY <= 64"
);

static void ext_clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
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
        *(volatile uint8_t *)(bytes + i) = 0U;
    }
}

static void ext_copy_bytes(void *destination, const void *source, size_t size)
{
    uint8_t *dst = destination;
    const uint8_t *src = source;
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
        *(volatile uint8_t *)(dst + i) = *(const volatile uint8_t *)(src + i);
    }
}

static bool ext_process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static enum micros_grant_error ext_map_endpoint_error(enum micros_endpoint_error err)
{
    switch (err) {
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

static int64_t ext_map_grant_error_to_abi(enum micros_grant_error err)
{
    uint64_t mapped = 0;

    if (micros_grant_abi_map_error(err, &mapped)) {
        return (int64_t)mapped;
    }
    return MICROS_SYSCALL_ABI_STATE;
}

static bool ext_permissions_valid(uint32_t perms)
{
    return perms != 0 && (perms & ~MICROS_GRANT_PERMISSION_DEFINED_MASK) == 0;
}

static bool ext_user_range_valid(uint64_t base, uint64_t length)
{
    return base >= MICROS_USER_VIRTUAL_BASE
        && base < MICROS_USER_VIRTUAL_END
        && length != 0
        && length <= MICROS_USER_VIRTUAL_END - base;
}

static size_t endpoint_slot_index(micros_endpoint_t ep)
{
    return (size_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));
}

static enum micros_grant_error resolve_active_caller(
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle proc_handle,
    const struct micros_process **proc_out,
    const struct micros_endpoint_record **ep_out,
    const struct micros_privilege_profile **profile_out
)
{
    const struct micros_process *proc = NULL;
    const struct micros_endpoint_record *rec = NULL;
    const struct micros_privilege_profile *prof = NULL;
    enum micros_endpoint_error ep_err;

    if (micros_process_resolve(objects, proc_handle, &proc) != MICROS_KERNEL_OBJECT_OK
        || proc == NULL) {
        return MICROS_GRANT_ERROR_DEAD_ENDPOINT;
    }
    if (proc->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE) {
        return MICROS_GRANT_ERROR_DEAD_ENDPOINT;
    }
    ep_err = micros_endpoint_resolve_active(
        endpoint_registry, objects, proc->primary_endpoint, &rec
    );
    if (ep_err != MICROS_ENDPOINT_OK) {
        return ext_map_endpoint_error(ep_err);
    }
    if (!ext_process_handles_equal(rec->owner, proc_handle)) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    ep_err = micros_privilege_profile_resolve(
        endpoint_registry, (uint8_t)proc->privilege_profile, &prof
    );
    if (ep_err != MICROS_ENDPOINT_OK || prof == NULL) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (proc_out != NULL) {
        *proc_out = proc;
    }
    if (ep_out != NULL) {
        *ep_out = rec;
    }
    if (profile_out != NULL) {
        *profile_out = prof;
    }
    return MICROS_GRANT_OK;
}

static void ext_index_slot(
    struct micros_grant_ext_registry *ext_reg,
    size_t slot_idx,
    const struct micros_grant_ext_slot *s
)
{
    uint64_t bit = UINT64_C(1) << slot_idx;

    ext_reg->active_mask |= bit;
    ext_reg->endpoint_slots[endpoint_slot_index(s->grantor_endpoint)] |= bit;
    if (s->grantee_endpoint != MICROS_ENDPOINT_ANY) {
        ext_reg->endpoint_slots[endpoint_slot_index(s->grantee_endpoint)] |= bit;
    }
    if (s->kind == MICROS_GRANT_EXT_KIND_MAGIC || s->kind == MICROS_GRANT_EXT_KIND_INDIRECT) {
        ext_reg->endpoint_slots[endpoint_slot_index(s->target_endpoint)] |= bit;
    }
}

static void ext_unindex_and_reclaim(
    struct micros_grant_ext_registry *ext_reg,
    size_t slot_idx
)
{
    struct micros_grant_ext_slot *s = &ext_reg->slots[slot_idx];
    uint64_t bit = UINT64_C(1) << slot_idx;
    uint32_t gen = s->generation;

    ext_reg->active_mask &= ~bit;
    ext_reg->endpoint_slots[endpoint_slot_index(s->grantor_endpoint)] &= ~bit;
    if (s->grantee_endpoint != MICROS_ENDPOINT_ANY) {
        ext_reg->endpoint_slots[endpoint_slot_index(s->grantee_endpoint)] &= ~bit;
    }
    if (s->kind == MICROS_GRANT_EXT_KIND_MAGIC || s->kind == MICROS_GRANT_EXT_KIND_INDIRECT) {
        ext_reg->endpoint_slots[endpoint_slot_index(s->target_endpoint)] &= ~bit;
    }
    --ext_reg->active_count;

    ext_clear_bytes(s, sizeof(*s));
    if (gen >= MICROS_GRANT_EXT_GENERATION_MAX) {
        s->state = MICROS_GRANT_SLOT_QUARANTINED;
        s->generation = MICROS_GRANT_EXT_GENERATION_MAX;
        s->free_next = MICROS_GRANT_EXT_FREE_NONE;
    } else {
        s->state = MICROS_GRANT_SLOT_FREE;
        s->generation = gen + 1U;
        s->free_next = ext_reg->free_head;
        ext_reg->free_head = (uint16_t)(slot_idx + 1U);
    }
}

enum micros_grant_error micros_grant_ext_pack(
    size_t slot,
    uint32_t generation,
    micros_grant_ext_t *grant_out
)
{
    if (grant_out == NULL || slot >= MICROS_GRANT_EXT_CAPACITY
        || generation == 0 || generation > MICROS_GRANT_EXT_GENERATION_MAX) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    *grant_out = MICROS_GRANT_EXT_TAG
        | ((uint64_t)generation << MICROS_GRANT_EXT_SLOT_BITS)
        | (uint64_t)slot;
    return MICROS_GRANT_OK;
}

bool micros_grant_ext_is_ext(uint64_t token)
{
    return (token >> 32) == UINT64_C(1);
}

enum micros_grant_error micros_grant_ext_unpack(
    micros_grant_ext_t token,
    size_t *slot_out,
    uint32_t *generation_out
)
{
    uint32_t low;
    size_t slot;
    uint32_t gen;

    if (slot_out == NULL || generation_out == NULL || !micros_grant_ext_is_ext(token)) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    low = (uint32_t)(token & UINT64_C(0xffffffff));
    slot = (size_t)(low & ((UINT32_C(1) << MICROS_GRANT_EXT_SLOT_BITS) - 1U));
    gen = low >> MICROS_GRANT_EXT_SLOT_BITS;
    if (slot >= MICROS_GRANT_EXT_CAPACITY || gen == 0 || gen > MICROS_GRANT_EXT_GENERATION_MAX) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    *slot_out = slot;
    *generation_out = gen;
    return MICROS_GRANT_OK;
}

void micros_grant_ext_registry_initialize(
    struct micros_grant_ext_registry *ext_reg
)
{
    if (ext_reg == NULL) {
        return;
    }
    ext_clear_bytes(ext_reg, sizeof(*ext_reg));
    ext_reg->magic = MICROS_GRANT_EXT_REGISTRY_MAGIC;
    ext_reg->free_head = 1U;
    for (size_t i = 0; i < MICROS_GRANT_EXT_CAPACITY; ++i) {
        ext_reg->slots[i].state = MICROS_GRANT_SLOT_FREE;
        ext_reg->slots[i].generation = 1U;
        ext_reg->slots[i].free_next =
            (i + 1U < MICROS_GRANT_EXT_CAPACITY) ? (uint16_t)(i + 2U) : MICROS_GRANT_EXT_FREE_NONE;
    }
}

enum micros_grant_error micros_grant_ext_prepare_create(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    const struct micros_grant_ext_create *desc,
    struct micros_grant_ext_create_plan *plan_out
)
{
    const struct micros_endpoint_record *caller_rec = NULL;
    const struct micros_privilege_profile *caller_profile = NULL;
    const struct micros_endpoint_record *grantee_rec = NULL;
    const struct micros_endpoint_record *target_rec = NULL;
    struct micros_process_handle owner_process = caller_process;
    enum micros_grant_error err;
    enum micros_endpoint_error ep_err;
    uint16_t slot_ref;
    size_t slot_idx;
    const struct micros_grant_ext_slot *s;

    if (ext_reg == NULL || endpoint_registry == NULL || objects == NULL
        || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (desc == NULL || plan_out == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    ext_clear_bytes(plan_out, sizeof(*plan_out));

    err = resolve_active_caller(
        endpoint_registry, objects, caller_process, NULL, &caller_rec, &caller_profile
    );
    if (err != MICROS_GRANT_OK) {
        return err;
    }
    if (desc->reserved != 0
        || (desc->flags & ~MICROS_GRANT_EXT_INPUT_FLAGS_MASK) != 0
        || !ext_permissions_valid(desc->permissions)
        || (desc->kind != MICROS_GRANT_EXT_KIND_DIRECT
            && desc->kind != MICROS_GRANT_EXT_KIND_INDIRECT
            && desc->kind != MICROS_GRANT_EXT_KIND_MAGIC)) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }

    /* Enforce least-privilege authority before inspecting peer endpoints. */
    if (desc->grantee == MICROS_ENDPOINT_ANY
        && (caller_profile->kernel_operations & MICROS_KERNEL_OPERATION_GRANT_WILDCARD) == 0) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }
    if (desc->kind == MICROS_GRANT_EXT_KIND_MAGIC
        && (caller_profile->kernel_operations & MICROS_KERNEL_OPERATION_GRANT_MAGIC) == 0) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }

    /* Validate grantee (exact active endpoint or privileged wildcard ANY). */
    if (desc->grantee != MICROS_ENDPOINT_ANY) {
        if (desc->grantee == MICROS_ENDPOINT_NONE || desc->grantee == caller_rec->value) {
            return MICROS_GRANT_ERROR_ARGUMENT;
        }
        ep_err = micros_endpoint_resolve_active(
            endpoint_registry, objects, desc->grantee, &grantee_rec
        );
        if (ep_err != MICROS_ENDPOINT_OK) {
            return ext_map_endpoint_error(ep_err);
        }
    }

    /* Kind-specific validation. */
    if (desc->kind == MICROS_GRANT_EXT_KIND_DIRECT) {
        if (desc->target_endpoint != 0 || desc->parent_grant != 0
            || !ext_user_range_valid(desc->base_or_offset, desc->length)) {
            return MICROS_GRANT_ERROR_ARGUMENT;
        }
        owner_process = caller_process;
    } else if (desc->kind == MICROS_GRANT_EXT_KIND_MAGIC) {
        if (desc->parent_grant != 0
            || desc->target_endpoint == MICROS_ENDPOINT_NONE
            || desc->target_endpoint == MICROS_ENDPOINT_ANY
            || desc->grantee == desc->target_endpoint
            || !ext_user_range_valid(desc->base_or_offset, desc->length)) {
            return MICROS_GRANT_ERROR_ARGUMENT;
        }
        ep_err = micros_endpoint_resolve_active(
            endpoint_registry, objects, desc->target_endpoint, &target_rec
        );
        if (ep_err != MICROS_ENDPOINT_OK) {
            return ext_map_endpoint_error(ep_err);
        }
        owner_process = target_rec->owner;
    } else {
        size_t unused_slot = 0;
        uint32_t unused_gen = 0;

        if (desc->target_endpoint == MICROS_ENDPOINT_NONE
            || desc->target_endpoint == MICROS_ENDPOINT_ANY
            || desc->target_endpoint == caller_rec->value) {
            return MICROS_GRANT_ERROR_ARGUMENT;
        }
        ep_err = micros_endpoint_resolve_active(
            endpoint_registry, objects, desc->target_endpoint, &target_rec
        );
        if (ep_err != MICROS_ENDPOINT_OK) {
            return ext_map_endpoint_error(ep_err);
        }
        if (micros_grant_ext_is_ext(desc->parent_grant)) {
            if (micros_grant_ext_unpack(desc->parent_grant, &unused_slot, &unused_gen)
                    != MICROS_GRANT_OK) {
                return MICROS_GRANT_ERROR_ARGUMENT;
            }
        } else if ((desc->parent_grant >> 32) == 0) {
            if (micros_grant_unpack((micros_grant_t)desc->parent_grant, &unused_slot, &unused_gen)
                    != MICROS_GRANT_OK) {
                return MICROS_GRANT_ERROR_ARGUMENT;
            }
        } else {
            return MICROS_GRANT_ERROR_ARGUMENT;
        }
        if (desc->length == 0) {
            if (desc->base_or_offset != 0) {
                return MICROS_GRANT_ERROR_ARGUMENT;
            }
        } else if (UINT64_MAX - desc->base_or_offset < desc->length) {
            return MICROS_GRANT_ERROR_ARGUMENT;
        }
    }

    if (ext_reg->active_count >= MICROS_GRANT_EXT_CAPACITY
        || ext_reg->free_head == MICROS_GRANT_EXT_FREE_NONE) {
        return MICROS_GRANT_ERROR_CAPACITY;
    }
    slot_ref = ext_reg->free_head;
    if (slot_ref > MICROS_GRANT_EXT_CAPACITY) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    slot_idx = (size_t)(slot_ref - 1U);
    s = &ext_reg->slots[slot_idx];
    if (s->state != MICROS_GRANT_SLOT_FREE || s->generation == 0
        || s->generation > MICROS_GRANT_EXT_GENERATION_MAX) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }

    plan_out->active = true;
    plan_out->slot_idx = slot_idx;
    plan_out->generation = s->generation;
    plan_out->caller_process = caller_process;
    plan_out->caller_endpoint = caller_rec->value;
    plan_out->owner_process = owner_process;
    plan_out->desc.kind = desc->kind;
    plan_out->desc.permissions = desc->permissions;
    plan_out->desc.flags = desc->flags;
    plan_out->desc.grantee = desc->grantee;
    plan_out->desc.target_endpoint = desc->target_endpoint;
    plan_out->desc.reserved = desc->reserved;
    plan_out->desc.parent_grant = desc->parent_grant;
    plan_out->desc.base_or_offset = desc->base_or_offset;
    plan_out->desc.length = desc->length;
    return MICROS_GRANT_OK;
}

void micros_grant_ext_commit_create_prevalidated(
    struct micros_grant_ext_registry *ext_reg,
    struct micros_grant_ext_create_plan *plan,
    micros_grant_ext_t *grant_out
)
{
    struct micros_grant_ext_slot *s = &ext_reg->slots[plan->slot_idx];
    uint32_t gen = plan->generation;

    ext_reg->free_head = s->free_next;
    ext_clear_bytes(s, sizeof(*s));
    s->state = MICROS_GRANT_SLOT_ACTIVE;
    s->kind = (uint8_t)plan->desc.kind;
    s->free_next = MICROS_GRANT_EXT_FREE_NONE;
    s->generation = gen;
    s->permissions = plan->desc.permissions;
    s->flags = plan->desc.flags;
    s->grantor = plan->caller_process;
    s->grantor_endpoint = plan->caller_endpoint;
    s->grantee_endpoint = plan->desc.grantee;
    s->target_endpoint = plan->desc.target_endpoint;
    s->parent_grant = plan->desc.parent_grant;
    s->base_or_offset = plan->desc.base_or_offset;
    s->length = plan->desc.length;

    ++ext_reg->active_count;
    ext_index_slot(ext_reg, plan->slot_idx, s);
    (void)micros_grant_ext_pack(plan->slot_idx, gen, grant_out);
    ext_clear_bytes(plan, sizeof(*plan));
}

enum micros_grant_error micros_grant_ext_create(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    const struct micros_grant_ext_create *desc,
    micros_grant_ext_t *grant_out
)
{
    struct micros_grant_ext_create_plan plan;
    enum micros_grant_error err;

    if (grant_out == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    err = micros_grant_ext_prepare_create(
        ext_reg, endpoint_registry, objects, caller_process, desc, &plan
    );
    if (err != MICROS_GRANT_OK) {
        return err;
    }
    micros_grant_ext_commit_create_prevalidated(ext_reg, &plan, grant_out);
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_ext_revoke(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_grant_ext_t grant,
    bool *faulted_out
)
{
    const struct micros_endpoint_record *caller_rec = NULL;
    size_t slot_idx = 0;
    uint32_t gen = 0;
    struct micros_grant_ext_slot *s;
    enum micros_grant_error err;

    if (ext_reg == NULL || endpoint_registry == NULL || objects == NULL
        || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (faulted_out == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    err = resolve_active_caller(
        endpoint_registry, objects, caller_process, NULL, &caller_rec, NULL
    );
    if (err != MICROS_GRANT_OK) {
        return err;
    }
    err = micros_grant_ext_unpack(grant, &slot_idx, &gen);
    if (err != MICROS_GRANT_OK) {
        return err;
    }
    s = &ext_reg->slots[slot_idx];
    if (s->state != MICROS_GRANT_SLOT_ACTIVE || s->generation != gen) {
        return MICROS_GRANT_ERROR_STALE_GRANT;
    }
    if (!ext_process_handles_equal(s->grantor, caller_process)
        || s->grantor_endpoint != caller_rec->value) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }
    *faulted_out = (s->flags & MICROS_GRANT_EXT_FLAG_FAULTED) != 0;
    ext_unindex_and_reclaim(ext_reg, slot_idx);
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_ext_inspect(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_grant_ext_t grant,
    struct micros_grant_ext_info *info_out
)
{
    const struct micros_endpoint_record *caller_rec = NULL;
    size_t slot_idx = 0;
    uint32_t gen = 0;
    const struct micros_grant_ext_slot *s;
    enum micros_grant_error err;

    if (ext_reg == NULL || endpoint_registry == NULL || objects == NULL
        || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (info_out == NULL) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    err = resolve_active_caller(
        endpoint_registry, objects, caller_process, NULL, &caller_rec, NULL
    );
    if (err != MICROS_GRANT_OK) {
        return err;
    }
    err = micros_grant_ext_unpack(grant, &slot_idx, &gen);
    if (err != MICROS_GRANT_OK) {
        return err;
    }
    s = &ext_reg->slots[slot_idx];
    if (s->state != MICROS_GRANT_SLOT_ACTIVE || s->generation != gen) {
        return MICROS_GRANT_ERROR_STALE_GRANT;
    }
    if (!ext_process_handles_equal(s->grantor, caller_process)
        || s->grantor_endpoint != caller_rec->value) {
        return MICROS_GRANT_ERROR_UNAUTHORIZED;
    }
    *info_out = (struct micros_grant_ext_info){
        .version = MICROS_GRANT_EXT_ABI_VERSION,
        .kind = s->kind,
        .permissions = s->permissions,
        .flags = s->flags,
        .grantee = s->grantee_endpoint,
        .target_endpoint = s->target_endpoint,
        .parent_grant = s->parent_grant,
        .base_or_offset = s->base_or_offset,
        .length = s->length,
    };
    return MICROS_GRANT_OK;
}

enum micros_grant_error micros_grant_ext_resolve_copy_authority(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    micros_endpoint_t remote_endpoint,
    uint64_t grant_token,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permission,
    struct micros_grant_ext_resolution *resolution_out
)
{
    const struct micros_endpoint_record *req_rec = NULL;
    enum micros_grant_error err;
    micros_endpoint_t cur_grantor_ep;
    micros_endpoint_t cur_grantee_ep;
    uint64_t cur_token;
    uint64_t acc_offset;
    uint64_t acc_length;
    uint32_t eff_perms;
    uint64_t visited_ext_mask = 0;
    size_t depth = 0;
    struct micros_grant_ext_resolution candidate;

    if (ext_reg == NULL || endpoint_registry == NULL || objects == NULL
        || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (resolution_out == NULL
        || remote_endpoint == MICROS_ENDPOINT_NONE
        || remote_endpoint == MICROS_ENDPOINT_ANY
        || !ext_permissions_valid(required_permission)
        || UINT64_MAX - grant_offset < length) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }
    err = resolve_active_caller(
        endpoint_registry, objects, requester_process, NULL, &req_rec, NULL
    );
    if (err != MICROS_GRANT_OK) {
        return err;
    }

    ext_clear_bytes(&candidate, sizeof(candidate));
    cur_grantor_ep = remote_endpoint;
    cur_grantee_ep = req_rec->value;
    cur_token = grant_token;
    acc_offset = grant_offset;
    acc_length = length;
    eff_perms = MICROS_GRANT_PERMISSION_DEFINED_MASK;

    for (;;) {
        if ((cur_token >> 32) == UINT64_C(0)) {
            /* Legacy 32-bit direct grant in struct micros_grant_registry. */
            size_t dslot = 0;
            uint32_t dgen = 0;
            const struct micros_grant_record *drec;
            const struct micros_endpoint_record *owner_rec = NULL;
            enum micros_endpoint_error ep_err;

            if (cur_token > UINT32_MAX) {
                return MICROS_GRANT_ERROR_ARGUMENT;
            }
            err = micros_grant_unpack((micros_grant_t)cur_token, &dslot, &dgen);
            if (err != MICROS_GRANT_OK) {
                return err;
            }
            if (direct_reg == NULL) {
                return MICROS_GRANT_ERROR_STALE_GRANT;
            }
            drec = &direct_reg->grants[dslot];
            if (drec->state != MICROS_GRANT_SLOT_ACTIVE || drec->generation != dgen) {
                return MICROS_GRANT_ERROR_STALE_GRANT;
            }
            if (drec->grantor_endpoint != cur_grantor_ep
                || drec->grantee_endpoint != cur_grantee_ep) {
                return MICROS_GRANT_ERROR_UNAUTHORIZED;
            }
            ep_err = micros_endpoint_resolve_active(
                endpoint_registry, objects, drec->grantor_endpoint, &owner_rec
            );
            if (ep_err != MICROS_ENDPOINT_OK) {
                return ext_map_endpoint_error(ep_err);
            }
            if (!ext_process_handles_equal(owner_rec->owner, drec->grantor)) {
                return MICROS_GRANT_ERROR_INVARIANT;
            }
            if (owner_rec->value == req_rec->value) {
                return MICROS_GRANT_ERROR_UNAUTHORIZED;
            }
            eff_perms &= drec->permissions;
            if ((eff_perms & required_permission) != required_permission) {
                return MICROS_GRANT_ERROR_UNAUTHORIZED;
            }
            if (acc_offset > drec->length || acc_length > drec->length - acc_offset) {
                return MICROS_GRANT_ERROR_RANGE;
            }
            candidate.authority = (struct micros_grant_copy_authority){
                .grantor = owner_rec->owner,
                .grantee = requester_process,
                .remote_address = (uintptr_t)(drec->base + acc_offset),
                .length = (size_t)acc_length,
                .required_permission = required_permission,
            };
            ext_copy_bytes(resolution_out, &candidate, sizeof(*resolution_out));
            return MICROS_GRANT_OK;
        }

        if (!micros_grant_ext_is_ext(cur_token)) {
            return MICROS_GRANT_ERROR_ARGUMENT;
        }

        size_t eslot = 0;
        uint32_t egen = 0;
        const struct micros_grant_ext_slot *s;
        const struct micros_endpoint_record *grantor_rec = NULL;
        enum micros_endpoint_error ep_err;

        err = micros_grant_ext_unpack(cur_token, &eslot, &egen);
        if (err != MICROS_GRANT_OK) {
            return err;
        }
        s = &ext_reg->slots[eslot];
        if (s->state != MICROS_GRANT_SLOT_ACTIVE || s->generation != egen) {
            return MICROS_GRANT_ERROR_STALE_GRANT;
        }
        if ((visited_ext_mask & (UINT64_C(1) << eslot)) != 0) {
            /* Cycle in indirect grant graph -> fail closed! */
            return MICROS_GRANT_ERROR_STATE;
        }
        visited_ext_mask |= UINT64_C(1) << eslot;

        if (s->grantor_endpoint != cur_grantor_ep) {
            return MICROS_GRANT_ERROR_UNAUTHORIZED;
        }
        if (s->grantee_endpoint != MICROS_ENDPOINT_ANY
            && s->grantee_endpoint != cur_grantee_ep) {
            return MICROS_GRANT_ERROR_UNAUTHORIZED;
        }
        ep_err = micros_endpoint_resolve_active(
            endpoint_registry, objects, s->grantor_endpoint, &grantor_rec
        );
        if (ep_err != MICROS_ENDPOINT_OK) {
            return ext_map_endpoint_error(ep_err);
        }
        if (!ext_process_handles_equal(grantor_rec->owner, s->grantor)) {
            return MICROS_GRANT_ERROR_INVARIANT;
        }

        eff_perms &= s->permissions;
        if (candidate.ext_chain_len > MICROS_GRANT_EXT_MAX_DEPTH) {
            return MICROS_GRANT_ERROR_STATE;
        }
        candidate.ext_chain_slots[candidate.ext_chain_len++] = (uint8_t)eslot;
        if ((s->flags & MICROS_GRANT_EXT_FLAG_TRY) != 0) {
            candidate.try_enabled = true;
        }

        if (s->kind == MICROS_GRANT_EXT_KIND_DIRECT || s->kind == MICROS_GRANT_EXT_KIND_MAGIC) {
            const struct micros_endpoint_record *owner_rec = grantor_rec;

            if (s->kind == MICROS_GRANT_EXT_KIND_MAGIC) {
                ep_err = micros_endpoint_resolve_active(
                    endpoint_registry, objects, s->target_endpoint, &owner_rec
                );
                if (ep_err != MICROS_ENDPOINT_OK) {
                    return ext_map_endpoint_error(ep_err);
                }
            }
            if (owner_rec->value == req_rec->value) {
                return MICROS_GRANT_ERROR_UNAUTHORIZED;
            }
            if ((eff_perms & required_permission) != required_permission) {
                return MICROS_GRANT_ERROR_UNAUTHORIZED;
            }
            if (acc_offset > s->length || acc_length > s->length - acc_offset) {
                return MICROS_GRANT_ERROR_RANGE;
            }
            candidate.authority = (struct micros_grant_copy_authority){
                .grantor = owner_rec->owner,
                .grantee = requester_process,
                .remote_address = (uintptr_t)(s->base_or_offset + acc_offset),
                .length = (size_t)acc_length,
                .required_permission = required_permission,
            };
            ext_copy_bytes(resolution_out, &candidate, sizeof(*resolution_out));
            return MICROS_GRANT_OK;
        }

        if (s->kind != MICROS_GRANT_EXT_KIND_INDIRECT) {
            return MICROS_GRANT_ERROR_INVARIANT;
        }
        if (depth >= MICROS_GRANT_EXT_MAX_DEPTH) {
            return MICROS_GRANT_ERROR_STATE;
        }
        if (s->length != 0) {
            if (acc_offset > s->length || acc_length > s->length - acc_offset
                || UINT64_MAX - s->base_or_offset < acc_offset) {
                return MICROS_GRANT_ERROR_RANGE;
            }
            acc_offset += s->base_or_offset;
        }
        cur_grantee_ep = s->grantor_endpoint;
        cur_grantor_ep = s->target_endpoint;
        cur_token = s->parent_grant;
        ++depth;
    }
}

void micros_grant_ext_mark_faulted(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_ext_resolution *resolution,
    bool copy_try_flag
)
{
    if (ext_reg == NULL || resolution == NULL
        || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC) {
        return;
    }
    if (!copy_try_flag && !resolution->try_enabled) {
        return;
    }
    for (size_t i = 0; i < resolution->ext_chain_len; ++i) {
        uint8_t slot = resolution->ext_chain_slots[i];

        if (slot < MICROS_GRANT_EXT_CAPACITY) {
            struct micros_grant_ext_slot *s = &ext_reg->slots[slot];

            if (s->state == MICROS_GRANT_SLOT_ACTIVE
                && ((s->flags & MICROS_GRANT_EXT_FLAG_TRY) != 0
                    || (copy_try_flag && i == 0))) {
                s->flags |= MICROS_GRANT_EXT_FLAG_FAULTED;
            }
        }
    }
}

enum micros_grant_error micros_grant_ext_validate_range(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    micros_endpoint_t remote_endpoint,
    uint64_t grant_token,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permissions
)
{
    struct micros_grant_ext_resolution res;

    return micros_grant_ext_resolve_copy_authority(
        ext_reg, direct_reg, endpoint_registry, objects,
        requester_process, remote_endpoint, grant_token,
        grant_offset, length, required_permissions, &res
    );
}

enum micros_grant_error micros_grant_ext_vsafecopy(
    struct micros_grant_ext_registry *ext_reg,
    const struct micros_grant_registry *direct_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle requester_process,
    struct micros_grant_vec_entry *entries,
    size_t count,
    micros_grant_ext_copy_fn copy_fn,
    void *copy_context,
    size_t *completed_out
)
{
    size_t completed = 0;

    if (ext_reg == NULL || endpoint_registry == NULL || objects == NULL
        || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (entries == NULL || copy_fn == NULL || completed_out == NULL
        || count == 0 || count > MICROS_GRANT_EXT_VECT_MAX) {
        return MICROS_GRANT_ERROR_ARGUMENT;
    }

    for (size_t i = 0; i < count; ++i) {
        struct micros_grant_vec_entry *e = &entries[i];
        struct micros_grant_ext_resolution res;
        uint32_t req_perm;
        enum micros_grant_error err;

        e->result = MICROS_SYSCALL_ABI_OK;
        if (e->reserved != 0
            || (e->flags & ~MICROS_GRANT_EXT_COPY_FLAG_TRY) != 0) {
            e->result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        if (e->length > MICROS_GRANT_COPY_MAX) {
            e->result = MICROS_SYSCALL_ABI_RANGE;
            break;
        }
        if (e->direction == MICROS_GRANT_VEC_COPY_FROM) {
            req_perm = MICROS_GRANT_PERMISSION_READ;
        } else if (e->direction == MICROS_GRANT_VEC_COPY_TO) {
            req_perm = MICROS_GRANT_PERMISSION_WRITE;
        } else {
            e->result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        if (e->length != 0 && !ext_user_range_valid(e->local_address, e->length)) {
            e->result = MICROS_SYSCALL_ABI_MEMORY_FAULT;
            break;
        }

        err = micros_grant_ext_resolve_copy_authority(
            ext_reg, direct_reg, endpoint_registry, objects,
            requester_process, e->remote_endpoint, e->grant,
            e->grant_offset, e->length, req_perm, &res
        );
        if (err == MICROS_GRANT_ERROR_INVARIANT) {
            return err;
        }
        if (err != MICROS_GRANT_OK) {
            e->result = ext_map_grant_error_to_abi(err);
            break;
        }
        if (e->length != 0) {
            bool remote_fault = false;

            err = copy_fn(
                copy_context, &res.authority, (uintptr_t)e->local_address, &remote_fault
            );
            if (err == MICROS_GRANT_ERROR_INVARIANT || err == MICROS_GRANT_ERROR_PHASE) {
                return err;
            }
            if (err != MICROS_GRANT_OK) {
                if (err == MICROS_GRANT_ERROR_FAULT && remote_fault) {
                    micros_grant_ext_mark_faulted(
                        ext_reg, &res, (e->flags & MICROS_GRANT_EXT_COPY_FLAG_TRY) != 0
                    );
                }
                e->result = ext_map_grant_error_to_abi(err);
                break;
            }
        }
        e->result = MICROS_SYSCALL_ABI_OK;
        ++completed;
    }

    *completed_out = completed;
    return MICROS_GRANT_OK;
}

bool micros_grant_ext_close_endpoint(
    struct micros_grant_ext_registry *ext_reg,
    micros_endpoint_t closing_endpoint
)
{
    struct micros_process_handle proc;
    uint64_t mask;

    if (ext_reg == NULL || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC) {
        return false;
    }
    if (closing_endpoint == MICROS_ENDPOINT_NONE || closing_endpoint == MICROS_ENDPOINT_ANY) {
        return true;
    }
    if (micros_endpoint_unpack(closing_endpoint, &proc) != MICROS_ENDPOINT_OK
        || proc.slot >= MICROS_PROCESS_CAPACITY) {
        return true;
    }
    mask = ext_reg->endpoint_slots[proc.slot];
    if (mask == 0) {
        return true;
    }
    while (mask != 0) {
        size_t idx = (size_t)__builtin_ctzll(mask);
        const struct micros_grant_ext_slot *s = &ext_reg->slots[idx];

        mask &= mask - UINT64_C(1);
        if (s->state != MICROS_GRANT_SLOT_ACTIVE) {
            return false;
        }
        if (s->grantor_endpoint == closing_endpoint
            || s->grantee_endpoint == closing_endpoint
            || ((s->kind == MICROS_GRANT_EXT_KIND_MAGIC
                    || s->kind == MICROS_GRANT_EXT_KIND_INDIRECT)
                && s->target_endpoint == closing_endpoint)) {
            ext_unindex_and_reclaim(ext_reg, idx);
        } else {
            /* Another generation owns an active grant in this process slot -> invariant failure! */
            return false;
        }
    }
    return ext_reg->endpoint_slots[proc.slot] == 0;
}

bool micros_grant_ext_registry_validate(
    const struct micros_grant_ext_registry *ext_reg,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects
)
{
    uint64_t free_seen = 0;
    uint64_t expected_active_mask = 0;
    uint64_t expected_ep_slots[MICROS_PROCESS_CAPACITY];
    uint32_t active_slots = 0;
    uint16_t cur;
    size_t steps = 0;

    if (ext_reg == NULL || ext_reg->magic != MICROS_GRANT_EXT_REGISTRY_MAGIC
        || ext_reg->reserved != 0
        || ext_reg->active_count > MICROS_GRANT_EXT_CAPACITY) {
        return false;
    }
    ext_clear_bytes(expected_ep_slots, sizeof(expected_ep_slots));

    /* Validate free list has no cycles and only clean FREE slots. */
    cur = ext_reg->free_head;
    while (cur != MICROS_GRANT_EXT_FREE_NONE) {
        if (cur > MICROS_GRANT_EXT_CAPACITY || steps >= MICROS_GRANT_EXT_CAPACITY) {
            return false;
        }
        size_t idx = (size_t)(cur - 1U);
        uint64_t bit = UINT64_C(1) << idx;
        const struct micros_grant_ext_slot *s = &ext_reg->slots[idx];

        if ((free_seen & bit) != 0 || s->state != MICROS_GRANT_SLOT_FREE
            || s->kind != 0 || s->generation == 0 || s->generation > MICROS_GRANT_EXT_GENERATION_MAX
            || s->permissions != 0 || s->flags != 0
            || s->grantor.slot != 0 || s->grantor.generation != 0
            || s->grantor_endpoint != 0 || s->grantee_endpoint != 0
            || s->target_endpoint != 0 || s->reserved != 0
            || s->parent_grant != 0 || s->base_or_offset != 0 || s->length != 0) {
            return false;
        }
        free_seen |= bit;
        cur = s->free_next;
        ++steps;
    }

    for (size_t i = 0; i < MICROS_GRANT_EXT_CAPACITY; ++i) {
        const struct micros_grant_ext_slot *s = &ext_reg->slots[i];
        uint64_t bit = UINT64_C(1) << i;

        if (s->state == MICROS_GRANT_SLOT_FREE) {
            if ((free_seen & bit) == 0) {
                return false;
            }
        } else if (s->state == MICROS_GRANT_SLOT_QUARANTINED) {
            if ((free_seen & bit) != 0 || s->free_next != MICROS_GRANT_EXT_FREE_NONE
                || s->generation != MICROS_GRANT_EXT_GENERATION_MAX
                || s->kind != 0 || s->permissions != 0 || s->flags != 0
                || s->grantor.slot != 0 || s->grantor.generation != 0
                || s->grantor_endpoint != 0 || s->grantee_endpoint != 0
                || s->target_endpoint != 0 || s->reserved != 0
                || s->parent_grant != 0
                || s->base_or_offset != 0 || s->length != 0) {
                return false;
            }
        } else if (s->state == MICROS_GRANT_SLOT_ACTIVE) {
            if ((free_seen & bit) != 0 || s->free_next != MICROS_GRANT_EXT_FREE_NONE
                || s->generation == 0 || s->generation > MICROS_GRANT_EXT_GENERATION_MAX
                || !ext_permissions_valid(s->permissions)
                || (s->flags & ~(MICROS_GRANT_EXT_FLAG_TRY | MICROS_GRANT_EXT_FLAG_FAULTED)) != 0
                || s->reserved != 0) {
                return false;
            }
            if (s->kind != MICROS_GRANT_EXT_KIND_DIRECT
                && s->kind != MICROS_GRANT_EXT_KIND_INDIRECT
                && s->kind != MICROS_GRANT_EXT_KIND_MAGIC) {
                return false;
            }
            expected_active_mask |= bit;
            ++active_slots;

            struct micros_process_handle gp;
            if (micros_endpoint_unpack(s->grantor_endpoint, &gp) != MICROS_ENDPOINT_OK
                || gp.slot >= MICROS_PROCESS_CAPACITY
                || !ext_process_handles_equal(gp, s->grantor)) {
                return false;
            }
            expected_ep_slots[gp.slot] |= bit;

            if (s->grantee_endpoint != MICROS_ENDPOINT_ANY) {
                struct micros_process_handle ep;

                if (s->grantee_endpoint == s->grantor_endpoint
                    || micros_endpoint_unpack(s->grantee_endpoint, &ep) != MICROS_ENDPOINT_OK
                    || ep.slot >= MICROS_PROCESS_CAPACITY) {
                    return false;
                }
                expected_ep_slots[ep.slot] |= bit;
            }
            if (s->kind == MICROS_GRANT_EXT_KIND_MAGIC
                || s->kind == MICROS_GRANT_EXT_KIND_INDIRECT) {
                struct micros_process_handle tp;

                if (micros_endpoint_unpack(s->target_endpoint, &tp) != MICROS_ENDPOINT_OK
                    || tp.slot >= MICROS_PROCESS_CAPACITY) {
                    return false;
                }
                expected_ep_slots[tp.slot] |= bit;
            }
            if (endpoint_registry != NULL && objects != NULL) {
                const struct micros_endpoint_record *rec = NULL;

                if (micros_endpoint_resolve_active(
                        endpoint_registry, objects, s->grantor_endpoint, &rec
                    ) != MICROS_ENDPOINT_OK
                    || !ext_process_handles_equal(rec->owner, s->grantor)) {
                    return false;
                }
                if (s->grantee_endpoint != MICROS_ENDPOINT_ANY
                    && micros_endpoint_resolve_active(
                        endpoint_registry, objects, s->grantee_endpoint, &rec
                    ) != MICROS_ENDPOINT_OK) {
                    return false;
                }
                if ((s->kind == MICROS_GRANT_EXT_KIND_MAGIC
                        || s->kind == MICROS_GRANT_EXT_KIND_INDIRECT)
                    && micros_endpoint_resolve_active(
                        endpoint_registry, objects, s->target_endpoint, &rec
                    ) != MICROS_ENDPOINT_OK) {
                    return false;
                }
            }
        } else {
            return false;
        }
    }

    if (active_slots != ext_reg->active_count || expected_active_mask != ext_reg->active_mask) {
        return false;
    }
    for (size_t p = 0; p < MICROS_PROCESS_CAPACITY; ++p) {
        if (ext_reg->endpoint_slots[p] != expected_ep_slots[p]) {
            return false;
        }
    }
    return true;
}
