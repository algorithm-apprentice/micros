#include "kernel/irq/irq_core.h"

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"

#define IRQ_ROUTER_MAGIC UINT64_C(0x495251524f555445)

static void irq_zero_bytes(void *dst, size_t len)
{
    uint8_t *bytes = dst;

    for (size_t i = 0; i < len; ++i) {
        bytes[i] = 0;
    }
}

static bool irq_source_is_valid(uint32_t source)
{
    return source >= 1U && source <= IRQ_SOURCE_MAX;
}

static bool irq_notify_bit_is_valid(uint64_t bit)
{
    return bit != 0
        && (bit & (bit - 1U)) == 0
        && (bit & ~KERNEL_EVENT_IRQ_MASK) == 0;
}

static bool irq_flags_are_valid(uint32_t flags)
{
    bool shared = (flags & IRQ_FLAG_SHARED) != 0;
    bool exclusive = (flags & IRQ_FLAG_EXCLUSIVE) != 0;

    return (flags & ~IRQ_FLAGS_DEFINED_MASK) == 0
        && (shared != exclusive);
}

#define IRQ_MSI_HANDLE_TAG (UINT64_C(1) << 63)

static irq_hook_t irq_pack_handle(size_t slot, uint32_t generation)
{
    return ((uint64_t)generation << IRQ_HOOK_SLOT_BITS) | (uint64_t)slot;
}

static bool irq_unpack_handle(
    irq_hook_t handle,
    size_t *slot_out,
    uint32_t *generation_out
)
{
    uint64_t slot = handle & ((UINT64_C(1) << IRQ_HOOK_SLOT_BITS) - 1U);
    uint64_t gen = handle >> IRQ_HOOK_SLOT_BITS;

    if (handle == IRQ_HOOK_NONE || (handle & IRQ_MSI_HANDLE_TAG) != 0U
        || slot >= IRQ_HOOK_CAPACITY || gen == 0 || gen > UINT32_MAX) {
        return false;
    }
    *slot_out = (size_t)slot;
    *generation_out = (uint32_t)gen;
    return true;
}

static irq_hook_t irq_pack_msi_handle(size_t slot, uint32_t generation)
{
    return IRQ_MSI_HANDLE_TAG
        | ((uint64_t)generation << IRQ_HOOK_SLOT_BITS)
        | (uint64_t)slot;
}

static bool irq_unpack_msi_handle(
    irq_hook_t handle,
    size_t *slot_out,
    uint32_t *generation_out
)
{
    uint64_t raw;
    uint64_t slot;
    uint64_t gen;

    if ((handle & IRQ_MSI_HANDLE_TAG) == 0U) {
        return false;
    }
    raw = handle & ~IRQ_MSI_HANDLE_TAG;
    slot = raw & ((UINT64_C(1) << IRQ_HOOK_SLOT_BITS) - 1U);
    gen = raw >> IRQ_HOOK_SLOT_BITS;
    if (slot >= IRQ_MSI_CAPACITY || gen == 0 || gen > UINT32_MAX) {
        return false;
    }
    *slot_out = (size_t)slot;
    *generation_out = (uint32_t)gen;
    return true;
}

static void irq_reclaim_msi_route(
    struct irq_msi_route *m,
    const struct irq_ops *ops
)
{
    uint32_t gen = m->generation;

    if (m->active == IRQ_MSI_ACTIVE && ops != NULL && ops->msi_free != NULL) {
        (void)ops->msi_free(ops->context, m->vector_id);
    }
    m->vector_id = 0U;
    m->delivered_count = 0U;
    m->owner_process = (struct process_handle){0U, 0U};
    m->owner_endpoint = ENDPOINT_NONE;
    m->notify_bit = 0U;
    m->target_hart_id = 0U;
    m->msi_address = 0U;
    if (gen == UINT32_MAX) {
        m->active = IRQ_MSI_QUARANTINED;
        m->generation = UINT32_MAX;
    } else {
        m->active = IRQ_MSI_FREE;
        m->generation = gen == 0U ? 1U : (gen + 1U);
    }
}

static bool irq_complete_keep_masked(
    const struct irq_ops *ops,
    uint32_t source
)
{
    if (ops->plic_complete_masked != NULL) {
        return ops->plic_complete_masked(ops->context, source);
    }
    return ops->plic_unmask(ops->context, source)
        && ops->plic_complete(ops->context, source)
        && ops->plic_mask(ops->context, source);
}

static bool irq_ops_valid(const struct irq_ops *ops)
{
    return ops != NULL
        && ops->plic_configure != NULL
        && ops->plic_unconfigure != NULL
        && ops->plic_mask != NULL
        && ops->plic_unmask != NULL
        && ops->plic_complete != NULL
        && ops->sync_external_enable != NULL
        && ops->notify_endpoint != NULL;
}

static bool irq_hook_is_live(const struct irq_hook *hook)
{
    return hook->state == IRQ_HOOK_ENABLED
        || hook->state == IRQ_HOOK_MASKED
        || hook->state == IRQ_HOOK_AWAITING_REENABLE;
}

static bool irq_source_has_enabled_hook(
    const struct irq_router *router,
    uint32_t source
)
{
    uint16_t cur = router->sources[source].head_route;

    while (cur != 0) {
        const struct irq_hook *hook = &router->hooks[cur - 1U];

        if (hook->state == IRQ_HOOK_ENABLED) {
            return true;
        }
        cur = hook->next_on_source;
    }
    return false;
}

static void irq_link_hook(
    struct irq_router *router,
    size_t slot,
    uint32_t source,
    uint16_t owner_slot
)
{
    struct irq_hook *hook = &router->hooks[slot];
    struct irq_source_state *src = &router->sources[source];
    uint16_t ref = (uint16_t)(slot + 1U);

    hook->prev_on_source = 0;
    hook->next_on_source = src->head_route;
    if (src->head_route != 0) {
        router->hooks[src->head_route - 1U].prev_on_source = ref;
    }
    src->head_route = ref;
    ++src->route_count;

    hook->prev_on_owner = 0;
    hook->next_on_owner = router->owner_heads[owner_slot];
    if (router->owner_heads[owner_slot] != 0) {
        router->hooks[router->owner_heads[owner_slot] - 1U].prev_on_owner = ref;
    }
    router->owner_heads[owner_slot] = ref;
    ++router->active_hook_count;
}

static void irq_unlink_and_reclaim_hook(
    struct irq_router *router,
    size_t slot
)
{
    struct irq_hook *hook = &router->hooks[slot];
    uint32_t source = hook->source;
    uint16_t owner_slot = hook->owner_process.slot;
    struct irq_source_state *src = &router->sources[source];
    uint32_t next_gen;
    uint8_t next_state;

    if (hook->prev_on_source != 0) {
        router->hooks[hook->prev_on_source - 1U].next_on_source = hook->next_on_source;
    } else {
        src->head_route = hook->next_on_source;
    }
    if (hook->next_on_source != 0) {
        router->hooks[hook->next_on_source - 1U].prev_on_source = hook->prev_on_source;
    }
    if (hook->prev_on_owner != 0) {
        router->hooks[hook->prev_on_owner - 1U].next_on_owner = hook->next_on_owner;
    } else {
        router->owner_heads[owner_slot] = hook->next_on_owner;
    }
    if (hook->next_on_owner != 0) {
        router->hooks[hook->next_on_owner - 1U].prev_on_owner = hook->prev_on_owner;
    }
    if (hook->state == IRQ_HOOK_AWAITING_REENABLE && src->pending_acks > 0) {
        --src->pending_acks;
    }
    --src->route_count;
    --router->active_hook_count;

    if (hook->generation == UINT32_MAX) {
        next_gen = UINT32_MAX;
        next_state = IRQ_HOOK_QUARANTINED;
    } else {
        next_gen = hook->generation + 1U;
        next_state = IRQ_HOOK_FREE;
    }
    irq_zero_bytes(hook, sizeof(*hook));
    hook->generation = next_gen;
    hook->state = next_state;
}

static bool irq_reconcile_source_after_change(
    struct irq_router *router,
    uint32_t source,
    const struct irq_ops *ops
)
{
    struct irq_source_state *src = &router->sources[source];
    bool any_enabled = irq_source_has_enabled_hook(router, source);

    if (src->phase == IRQ_SOURCE_IN_SERVICE) {
        if (src->pending_acks > 0) {
            return true;
        }
        if (src->route_count == 0) {
            if (!irq_complete_keep_masked(ops, source)
                || !ops->plic_unconfigure(ops->context, source)) {
                return false;
            }
            src->phase = IRQ_SOURCE_UNROUTED;
            src->exclusive = 0;
            src->affinity_explicit = 0;
            src->claimed_once = 0;
            src->last_claimed_hart_id = 0;
        } else if (any_enabled) {
            if (!ops->plic_unmask(ops->context, source)
                || !ops->plic_complete(ops->context, source)) {
                return false;
            }
            src->phase = IRQ_SOURCE_ARMED;
        } else {
            if (!irq_complete_keep_masked(ops, source)) {
                return false;
            }
            src->phase = IRQ_SOURCE_MASKED;
        }
        ops->sync_external_enable(ops->context);
        return true;
    }
    if (src->route_count == 0) {
        if (src->phase != IRQ_SOURCE_UNROUTED) {
            if (!ops->plic_unconfigure(ops->context, source)) {
                return false;
            }
            src->phase = IRQ_SOURCE_UNROUTED;
            src->exclusive = 0;
            src->affinity_explicit = 0;
            src->claimed_once = 0;
            src->last_claimed_hart_id = 0;
            ops->sync_external_enable(ops->context);
        }
        return true;
    }
    if (any_enabled && src->phase == IRQ_SOURCE_MASKED) {
        if (!ops->plic_unmask(ops->context, source)) {
            return false;
        }
        src->phase = IRQ_SOURCE_ARMED;
        ops->sync_external_enable(ops->context);
    } else if (!any_enabled && src->phase == IRQ_SOURCE_ARMED) {
        if (!ops->plic_mask(ops->context, source)) {
            return false;
        }
        src->phase = IRQ_SOURCE_MASKED;
        ops->sync_external_enable(ops->context);
    }
    return true;
}

static bool irq_resolve_caller_profile(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    const struct privilege_profile **profile_out
)
{
    const struct process *process = NULL;
    const struct privilege_profile *profile = NULL;

    if (registry == NULL || objects == NULL || profile_out == NULL) {
        return false;
    }
    if (process_resolve(objects, caller_process, &process) != KERNEL_OBJECT_OK
        || process == NULL
        || privilege_profile_resolve(registry, process->privilege_profile, &profile)
            != ENDPOINT_OK
        || profile == NULL) {
        return false;
    }
    *profile_out = profile;
    return true;
}

static bool irq_caller_authorized_for_source(
    const struct irq_router *router,
    const struct privilege_profile *profile,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source
)
{
    uint64_t bit = UINT64_C(1) << source;

    if ((profile->operations & PRIVILEGE_OPERATION_RECEIVE) == 0) {
        return false;
    }
    if ((profile->kernel_operations & KERNEL_OPERATION_IRQ_CONTROL) != 0
        && (profile->irq_mask & bit) != 0) {
        return true;
    }
    if (caller_process.slot < PROCESS_CAPACITY) {
        const struct irq_policy_slot *pol = &router->policies[caller_process.slot];

        if (pol->endpoint == caller_endpoint && (pol->allowed_mask & bit) != 0) {
            return true;
        }
    }
    return false;
}

static enum syscall_abi_result irq_resolve_owned_hook(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    size_t *slot_out
)
{
    size_t slot = 0;
    uint32_t gen = 0;
    const struct irq_hook *hook;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_unpack_handle(handle, &slot, &gen)) {
        return SYSCALL_ABI_ARGUMENT;
    }
    hook = &router->hooks[slot];
    if (!irq_hook_is_live(hook) || hook->generation != gen) {
        return SYSCALL_ABI_STATE;
    }
    if (hook->owner_endpoint != caller_endpoint
        || hook->owner_process.slot != caller_process.slot
        || hook->owner_process.generation != caller_process.generation) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    *slot_out = slot;
    return SYSCALL_ABI_OK;
}

void irq_router_initialize(struct irq_router *router)
{
    if (router == NULL) {
        return;
    }
    irq_zero_bytes(router, sizeof(*router));
    router->magic = IRQ_ROUTER_MAGIC;
    for (size_t i = 0; i < IRQ_HOOK_CAPACITY; ++i) {
        router->hooks[i].generation = 1U;
    }
    for (size_t i = 0; i < IRQ_MSI_CAPACITY; ++i) {
        router->msi_routes[i].generation = 1U;
        router->msi_routes[i].owner_endpoint = ENDPOINT_NONE;
    }
    for (size_t i = 0; i < PROCESS_CAPACITY; ++i) {
        router->policies[i].endpoint = ENDPOINT_NONE;
    }
}

static bool irq_caller_authorized_for_msi(
    const struct irq_router *router,
    const struct privilege_profile *profile,
    struct process_handle caller_process,
    endpoint_t caller_endpoint
)
{
    if ((profile->operations & PRIVILEGE_OPERATION_RECEIVE) == 0U) {
        return false;
    }
    if ((profile->kernel_operations & KERNEL_OPERATION_IRQ_CONTROL) != 0U
        && profile->irq_mask != 0U) {
        return true;
    }
    if (caller_process.slot < PROCESS_CAPACITY) {
        const struct irq_policy_slot *pol = &router->policies[caller_process.slot];

        if (pol->endpoint == caller_endpoint && pol->allowed_mask != 0U) {
            return true;
        }
    }
    return false;
}

bool irq_router_has_source_routes(
    const struct irq_router *router,
    uint32_t source
)
{
    return router != NULL
        && router->magic == IRQ_ROUTER_MAGIC
        && irq_source_is_valid(source)
        && router->sources[source].route_count > 0;
}

bool irq_router_has_enabled_sources(
    const struct irq_router *router
)
{
    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC) {
        return false;
    }
    for (uint32_t s = 1U; s <= IRQ_SOURCE_MAX; ++s) {
        if (router->sources[s].phase == IRQ_SOURCE_ARMED) {
            return true;
        }
    }
    for (size_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
        if (router->msi_routes[i].active == IRQ_MSI_ACTIVE) {
            return true;
        }
    }
    return false;
}

bool irq_router_validate(const struct irq_router *router)
{
    uint32_t seen_source_mask = 0;
    uint32_t seen_owner_mask = 0;
    uint32_t total_live = 0;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC || router->reserved != 0) {
        return false;
    }
    if (router->sources[0].phase != IRQ_SOURCE_UNROUTED
        || router->sources[0].route_count != 0
        || router->sources[0].pending_acks != 0
        || router->sources[0].head_route != 0) {
        return false;
    }
    for (size_t p = 0; p < PROCESS_CAPACITY; ++p) {
        if ((router->policies[p].allowed_mask & UINT32_C(1)) != 0) {
            return false;
        }
        if (router->policies[p].endpoint == ENDPOINT_NONE
            && router->policies[p].allowed_mask != 0) {
            return false;
        }
    }
    for (size_t i = 0; i < IRQ_HOOK_CAPACITY; ++i) {
        const struct irq_hook *h = &router->hooks[i];

        if (h->generation == 0) {
            return false;
        }
        if (h->state == IRQ_HOOK_FREE || h->state == IRQ_HOOK_QUARANTINED) {
            if (h->source != 0 || h->flags != 0 || h->owner_endpoint != 0
                || h->notify_bit != 0 || h->prev_on_source != 0 || h->next_on_source != 0
                || h->prev_on_owner != 0 || h->next_on_owner != 0) {
                return false;
            }
            if (h->state == IRQ_HOOK_QUARANTINED && h->generation != UINT32_MAX) {
                return false;
            }
        } else if (irq_hook_is_live(h)) {
            if (!irq_source_is_valid(h->source)
                || !irq_flags_are_valid(h->flags)
                || !irq_notify_bit_is_valid(h->notify_bit)
                || h->owner_process.slot >= PROCESS_CAPACITY
                || h->owner_endpoint == ENDPOINT_NONE) {
                return false;
            }
            ++total_live;
        } else {
            return false;
        }
    }
    if (total_live != router->active_hook_count) {
        return false;
    }

    for (uint32_t s = 1U; s <= IRQ_SOURCE_MAX; ++s) {
        const struct irq_source_state *src = &router->sources[s];
        uint16_t cur = src->head_route;
        uint16_t prev = 0;
        uint32_t count = 0;
        uint32_t awaiting = 0;
        uint32_t enabled = 0;

        if (src->affinity_explicit > 1U || src->claimed_once > 1U
            || src->route_count > IRQ_SHARED_LIMIT
            || src->exclusive > 1U) {
            return false;
        }
        while (cur != 0) {
            if (cur > IRQ_HOOK_CAPACITY || count >= IRQ_HOOK_CAPACITY) {
                return false;
            }
            size_t slot = (size_t)(cur - 1U);
            const struct irq_hook *h = &router->hooks[slot];
            uint32_t bit = UINT32_C(1) << slot;

            if ((seen_source_mask & bit) != 0 || !irq_hook_is_live(h)
                || h->source != s || h->prev_on_source != prev) {
                return false;
            }
            seen_source_mask |= bit;
            if (src->exclusive != 0) {
                if ((h->flags & IRQ_FLAG_EXCLUSIVE) == 0) {
                    return false;
                }
            } else if ((h->flags & IRQ_FLAG_SHARED) == 0) {
                return false;
            }
            if (h->state == IRQ_HOOK_AWAITING_REENABLE) {
                if (h->last_claim_generation != src->claim_generation) {
                    return false;
                }
                ++awaiting;
            } else if (h->state == IRQ_HOOK_ENABLED) {
                ++enabled;
            }
            prev = cur;
            cur = h->next_on_source;
            ++count;
        }
        if (count != src->route_count || awaiting != src->pending_acks) {
            return false;
        }
        if (src->exclusive != 0 && count != 1U) {
            return false;
        }
        switch (src->phase) {
        case IRQ_SOURCE_UNROUTED:
            if (count != 0 || awaiting != 0 || src->exclusive != 0) {
                return false;
            }
            break;
        case IRQ_SOURCE_ARMED:
            if (count == 0 || enabled == 0 || awaiting != 0) {
                return false;
            }
            break;
        case IRQ_SOURCE_MASKED:
            if (count == 0 || enabled != 0 || awaiting != 0) {
                return false;
            }
            break;
        case IRQ_SOURCE_IN_SERVICE:
            if (count == 0 || awaiting == 0) {
                return false;
            }
            break;
        default:
            return false;
        }
    }

    for (size_t p = 0; p < PROCESS_CAPACITY; ++p) {
        uint16_t cur = router->owner_heads[p];
        uint16_t prev = 0;
        uint32_t steps = 0;

        while (cur != 0) {
            if (cur > IRQ_HOOK_CAPACITY || steps >= IRQ_HOOK_CAPACITY) {
                return false;
            }
            size_t slot = (size_t)(cur - 1U);
            const struct irq_hook *h = &router->hooks[slot];
            uint32_t bit = UINT32_C(1) << slot;

            if ((seen_owner_mask & bit) != 0 || !irq_hook_is_live(h)
                || h->owner_process.slot != p || h->prev_on_owner != prev) {
                return false;
            }
            seen_owner_mask |= bit;
            prev = cur;
            cur = h->next_on_owner;
            ++steps;
        }
    }

    uint32_t expected_mask = 0;
    uint32_t seen_msi_mask = 0;

    for (size_t i = 0; i < IRQ_HOOK_CAPACITY; ++i) {
        if (irq_hook_is_live(&router->hooks[i])) {
            expected_mask |= UINT32_C(1) << i;
        }
    }
    for (size_t i = 0; i < IRQ_MSI_CAPACITY; ++i) {
        const struct irq_msi_route *m = &router->msi_routes[i];

        if (m->reserved0 != 0U || m->reserved1 != 0U || m->generation == 0U) {
            return false;
        }
        if (m->active == IRQ_MSI_ACTIVE) {
            uint32_t mbit;

            if (
                m->vector_id < IRQ_MSI_VECTOR_BASE
                || m->vector_id >= IRQ_MSI_VECTOR_BASE + IRQ_MSI_CAPACITY
                || !irq_notify_bit_is_valid(m->notify_bit)
                || m->owner_process.slot >= PROCESS_CAPACITY
                || m->owner_process.generation == 0U
                || m->owner_endpoint == ENDPOINT_NONE
                || m->msi_address == 0U
                || (m->msi_address & 0xfffU) != 0U
            ) {
                return false;
            }
            mbit = UINT32_C(1) << (m->vector_id - IRQ_MSI_VECTOR_BASE);
            if ((seen_msi_mask & mbit) != 0U) {
                return false;
            }
            seen_msi_mask |= mbit;
        } else if (m->active == IRQ_MSI_FREE || m->active == IRQ_MSI_QUARANTINED) {
            if (
                m->vector_id != 0U
                || m->delivered_count != 0U
                || m->owner_process.slot != 0U
                || m->owner_process.generation != 0U
                || m->owner_endpoint != ENDPOINT_NONE
                || m->notify_bit != 0U
                || m->target_hart_id != 0U
                || m->msi_address != 0U
            ) {
                return false;
            }
            if (m->active == IRQ_MSI_QUARANTINED && m->generation != UINT32_MAX) {
                return false;
            }
        } else {
            return false;
        }
    }
    return seen_source_mask == expected_mask && seen_owner_mask == expected_mask;
}

enum syscall_abi_result irq_router_register(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    const struct irq_ops *ops,
    irq_hook_t *hook_out
)
{
    const struct privilege_profile *profile = NULL;
    struct irq_source_state *src;
    size_t free_slot = IRQ_HOOK_CAPACITY;
    bool start_masked;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source) || !irq_flags_are_valid(flags)
        || !irq_notify_bit_is_valid(notify_bit) || hook_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return SYSCALL_ABI_STATE;
    }
    {
        const struct endpoint_record *record = NULL;

        if (endpoint_resolve_active(registry, objects, caller_endpoint, &record)
                != ENDPOINT_OK
            || record == NULL
            || record->owner.slot != caller_process.slot
            || record->owner.generation != caller_process.generation) {
            return SYSCALL_ABI_DEAD_ENDPOINT;
        }
    }
    if (!irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    if (ops->source_reserved_by_tty != NULL
        && ops->source_reserved_by_tty(ops->context, source)) {
        return SYSCALL_ABI_STATE;
    }
    src = &router->sources[source];
    if (src->route_count > 0
        && (src->exclusive != 0 || (flags & IRQ_FLAG_EXCLUSIVE) != 0)) {
        return SYSCALL_ABI_STATE;
    }
    if (src->route_count >= IRQ_SHARED_LIMIT) {
        return SYSCALL_ABI_CAPACITY;
    }
    for (uint16_t cur = src->head_route; cur != 0; cur = router->hooks[cur - 1U].next_on_source) {
        const struct irq_hook *existing = &router->hooks[cur - 1U];

        if (existing->owner_endpoint == caller_endpoint && existing->notify_bit == notify_bit) {
            return SYSCALL_ABI_STATE;
        }
    }
    for (size_t i = 0; i < IRQ_HOOK_CAPACITY; ++i) {
        if (router->hooks[i].state == IRQ_HOOK_FREE) {
            free_slot = i;
            break;
        }
    }
    if (free_slot >= IRQ_HOOK_CAPACITY) {
        return SYSCALL_ABI_CAPACITY;
    }

    start_masked = (flags & IRQ_FLAG_START_MASKED) != 0;
    if (src->route_count == 0) {
        if (
            src->affinity_explicit == 0U
            && ops->select_default_hart != NULL
            && ops->plic_set_affinity != NULL
        ) {
            uint64_t default_hart = 0U;

            if (
                !ops->select_default_hart(ops->context, source, &default_hart)
                || !ops->plic_set_affinity(ops->context, source, default_hart, NULL)
            ) {
                return SYSCALL_ABI_STATE;
            }
        }
        if (!ops->plic_configure(ops->context, source, !start_masked)) {
            return SYSCALL_ABI_STATE;
        }
        src->phase = start_masked ? IRQ_SOURCE_MASKED : IRQ_SOURCE_ARMED;
        src->exclusive = (flags & IRQ_FLAG_EXCLUSIVE) != 0 ? 1U : 0U;
    } else if (src->phase == IRQ_SOURCE_MASKED && !start_masked) {
        if (!ops->plic_unmask(ops->context, source)) {
            return SYSCALL_ABI_STATE;
        }
        src->phase = IRQ_SOURCE_ARMED;
    }

    struct irq_hook *hook = &router->hooks[free_slot];

    hook->state = start_masked ? IRQ_HOOK_MASKED : IRQ_HOOK_ENABLED;
    hook->source = (uint8_t)source;
    hook->flags = (uint16_t)flags;
    hook->owner_process = caller_process;
    hook->owner_endpoint = caller_endpoint;
    hook->last_claim_generation = 0;
    hook->notify_bit = notify_bit;
    irq_link_hook(router, free_slot, source, caller_process.slot);
    *hook_out = irq_pack_handle(free_slot, hook->generation);
    ops->sync_external_enable(ops->context);
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_unregister(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
)
{
    size_t slot = 0;
    uint32_t source;
    enum syscall_abi_result res;

    if (!irq_ops_valid(ops)) {
        return SYSCALL_ABI_STATE;
    }
    res = irq_resolve_owned_hook(router, caller_process, caller_endpoint, handle, &slot);
    if (res != SYSCALL_ABI_OK) {
        return res;
    }
    source = router->hooks[slot].source;
    irq_unlink_and_reclaim_hook(router, slot);
    if (!irq_reconcile_source_after_change(router, source, ops)) {
        return SYSCALL_ABI_STATE;
    }
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_reenable(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
)
{
    size_t slot = 0;
    struct irq_hook *hook;
    struct irq_source_state *src;
    uint32_t source;
    enum syscall_abi_result res;

    if (!irq_ops_valid(ops)) {
        return SYSCALL_ABI_STATE;
    }
    res = irq_resolve_owned_hook(router, caller_process, caller_endpoint, handle, &slot);
    if (res != SYSCALL_ABI_OK) {
        return res;
    }
    hook = &router->hooks[slot];
    source = hook->source;
    src = &router->sources[source];
    if (hook->state == IRQ_HOOK_ENABLED) {
        return SYSCALL_ABI_STATE;
    }
    if (hook->state == IRQ_HOOK_AWAITING_REENABLE) {
        if (src->phase != IRQ_SOURCE_IN_SERVICE || src->pending_acks == 0
            || hook->last_claim_generation != src->claim_generation) {
            return SYSCALL_ABI_STATE;
        }
        hook->state = IRQ_HOOK_ENABLED;
        hook->last_claim_generation = 0;
        --src->pending_acks;
    } else if (hook->state == IRQ_HOOK_MASKED) {
        hook->state = IRQ_HOOK_ENABLED;
    } else {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_reconcile_source_after_change(router, source, ops)) {
        return SYSCALL_ABI_STATE;
    }
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_mask(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
)
{
    size_t slot = 0;
    struct irq_hook *hook;
    struct irq_source_state *src;
    uint32_t source;
    enum syscall_abi_result res;

    if (!irq_ops_valid(ops)) {
        return SYSCALL_ABI_STATE;
    }
    res = irq_resolve_owned_hook(router, caller_process, caller_endpoint, handle, &slot);
    if (res != SYSCALL_ABI_OK) {
        return res;
    }
    hook = &router->hooks[slot];
    source = hook->source;
    src = &router->sources[source];
    if (hook->state == IRQ_HOOK_MASKED) {
        return SYSCALL_ABI_STATE;
    }
    if (hook->state == IRQ_HOOK_AWAITING_REENABLE) {
        if (src->phase != IRQ_SOURCE_IN_SERVICE || src->pending_acks == 0) {
            return SYSCALL_ABI_STATE;
        }
        --src->pending_acks;
        hook->last_claim_generation = 0;
    }
    hook->state = IRQ_HOOK_MASKED;
    if (!irq_reconcile_source_after_change(router, source, ops)) {
        return SYSCALL_ABI_STATE;
    }
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_set_policy(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t target_endpoint,
    uint64_t allowed_irq_mask,
    const struct irq_ops *ops
)
{
    const struct privilege_profile *caller_profile = NULL;
    const struct privilege_profile *target_profile = NULL;
    struct process_handle target_process;
    const struct process *target_proc_rec = NULL;
    uint64_t affected_sources = 0;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return SYSCALL_ABI_STATE;
    }
    if ((allowed_irq_mask & UINT64_C(1)) != 0) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &caller_profile)) {
        return SYSCALL_ABI_STATE;
    }
    if ((caller_profile->kernel_operations & KERNEL_OPERATION_IRQ_POLICY) == 0) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    const struct endpoint_record *target_record = NULL;

    if (endpoint_resolve_active(registry, objects, target_endpoint, &target_record)
            != ENDPOINT_OK
        || target_record == NULL) {
        return SYSCALL_ABI_DEAD_ENDPOINT;
    }
    target_process = target_record->owner;
    if (process_resolve(objects, target_process, &target_proc_rec)
            != KERNEL_OBJECT_OK
        || target_proc_rec == NULL) {
        return SYSCALL_ABI_DEAD_ENDPOINT;
    }
    if (privilege_profile_resolve(
            registry, target_proc_rec->privilege_profile, &target_profile
        ) != ENDPOINT_OK
        || target_profile == NULL
        || (target_profile->operations & PRIVILEGE_OPERATION_RECEIVE) == 0) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }

    if (allowed_irq_mask == 0) {
        router->policies[target_process.slot].endpoint = ENDPOINT_NONE;
        router->policies[target_process.slot].allowed_mask = 0;
    } else {
        router->policies[target_process.slot].endpoint = target_endpoint;
        router->policies[target_process.slot].allowed_mask = allowed_irq_mask;
    }

    /* Revoke any live hooks on sources the target is no longer authorized to own. */
    uint16_t cur = router->owner_heads[target_process.slot];

    while (cur != 0) {
        size_t slot = (size_t)(cur - 1U);
        struct irq_hook *hook = &router->hooks[slot];
        uint16_t next = hook->next_on_owner;
        uint32_t source = hook->source;

        if (hook->owner_endpoint == target_endpoint
            && !irq_caller_authorized_for_source(
                router, target_profile, target_process, target_endpoint, source
            )) {
            irq_unlink_and_reclaim_hook(router, slot);
            affected_sources |= UINT64_C(1) << source;
        }
        cur = next;
    }
    if (affected_sources != 0) {
        for (uint32_t s = 1U; s <= IRQ_SOURCE_MAX; ++s) {
            if ((affected_sources & (UINT64_C(1) << s)) != 0) {
                if (!irq_reconcile_source_after_change(router, s, ops)) {
                    return SYSCALL_ABI_STATE;
                }
            }
        }
    }
    if (!irq_caller_authorized_for_msi(router, target_profile, target_process, target_endpoint)) {
        bool freed_msi = false;

        for (size_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
            struct irq_msi_route *m = &router->msi_routes[i];

            if (m->active == IRQ_MSI_ACTIVE && m->owner_endpoint == target_endpoint) {
                irq_reclaim_msi_route(m, ops);
                freed_msi = true;
            }
        }
        if (freed_msi) {
            ops->sync_external_enable(ops->context);
        }
    }
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_query(
    const struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    struct irq_source_info *info_out
)
{
    const struct privilege_profile *profile = NULL;
    const struct irq_source_state *src;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source) || info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return SYSCALL_ABI_STATE;
    }
    if ((profile->kernel_operations & KERNEL_OPERATION_IRQ_POLICY) == 0
        && !irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    src = &router->sources[source];
    *info_out = (struct irq_source_info){
        .version = IRQ_ABI_VERSION,
        .source = source,
        .phase = src->phase,
        .flags = (src->exclusive != 0 ? IRQ_INFO_FLAG_EXCLUSIVE : 0U)
            | (src->phase == IRQ_SOURCE_ARMED ? IRQ_INFO_FLAG_PLIC_ENABLED : 0U),
        .route_count = src->route_count,
        .pending_acks = src->pending_acks,
        .claim_generation = src->claim_generation,
        .delivered_count = src->delivered_count,
    };
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_set_affinity(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    uint64_t target_hart_id,
    const struct irq_ops *ops
)
{
    const struct privilege_profile *profile = NULL;
    struct irq_source_state *src;
    uint64_t resolved_hart = target_hart_id;
    bool explicit_pin = true;

    if (
        router == NULL
        || router->magic != IRQ_ROUTER_MAGIC
        || !irq_ops_valid(ops)
        || ops->plic_set_affinity == NULL
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source)) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return SYSCALL_ABI_STATE;
    }
    if (
        (profile->kernel_operations & KERNEL_OPERATION_IRQ_POLICY) == 0
        && !irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )
    ) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    if (ops->source_reserved_by_tty != NULL
        && ops->source_reserved_by_tty(ops->context, source)) {
        return SYSCALL_ABI_STATE;
    }
    if (target_hart_id == IRQ_AFFINITY_AUTO) {
        if (ops->select_default_hart == NULL
            || !ops->select_default_hart(ops->context, source, &resolved_hart)) {
            return SYSCALL_ABI_STATE;
        }
        explicit_pin = false;
    }
    if (!ops->plic_set_affinity(ops->context, source, resolved_hart, NULL)) {
        return SYSCALL_ABI_ARGUMENT;
    }
    src = &router->sources[source];
    src->affinity_explicit = explicit_pin ? 1U : 0U;
    ops->sync_external_enable(ops->context);
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_get_affinity(
    const struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    const struct irq_ops *ops,
    struct irq_affinity_info *info_out
)
{
    const struct privilege_profile *profile = NULL;
    const struct irq_source_state *src;
    uint64_t target_hart = 0U;
    uint32_t target_ctx = 0U;

    if (
        router == NULL
        || router->magic != IRQ_ROUTER_MAGIC
        || !irq_ops_valid(ops)
        || ops->plic_get_affinity == NULL
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source) || info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return SYSCALL_ABI_STATE;
    }
    if (
        (profile->kernel_operations & KERNEL_OPERATION_IRQ_POLICY) == 0
        && !irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )
    ) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    if (!ops->plic_get_affinity(ops->context, source, &target_hart, &target_ctx)) {
        return SYSCALL_ABI_STATE;
    }
    src = &router->sources[source];
    info_out->version = IRQ_ABI_VERSION;
    info_out->source = source;
    info_out->target_plic_context = target_ctx;
    info_out->flags =
        (src->claimed_once != 0U ? IRQ_AFFINITY_FLAG_CLAIMED : 0U)
        | (src->affinity_explicit != 0U ? IRQ_AFFINITY_FLAG_EXPLICIT : 0U);
    info_out->target_hart_id = target_hart;
    info_out->last_claimed_hart_id = src->last_claimed_hart_id;
    return SYSCALL_ABI_OK;
}

enum irq_dispatch_result irq_router_dispatch_claimed_on_hart(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    uint32_t source,
    uint64_t claimed_hart_id,
    const struct irq_ops *ops
)
{
    struct irq_source_state *src;
    uint16_t cur;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC
        || registry == NULL || objects == NULL || !irq_ops_valid(ops)
        || !irq_source_is_valid(source)) {
        return IRQ_DISPATCH_ERROR;
    }
    src = &router->sources[source];
    if (src->phase == IRQ_SOURCE_UNROUTED) {
        return IRQ_DISPATCH_UNROUTED;
    }
    if (src->phase == IRQ_SOURCE_MASKED) {
        if (!irq_complete_keep_masked(ops, source)) {
            return IRQ_DISPATCH_ERROR;
        }
        return IRQ_DISPATCH_SPURIOUS;
    }
    if (src->phase != IRQ_SOURCE_ARMED) {
        return IRQ_DISPATCH_ERROR;
    }
    if (!ops->plic_mask(ops->context, source)) {
        return IRQ_DISPATCH_ERROR;
    }
    src->phase = IRQ_SOURCE_IN_SERVICE;
    ++src->claim_generation;
    src->pending_acks = 0;
    src->claimed_once = 1U;
    src->last_claimed_hart_id = claimed_hart_id;

    cur = src->head_route;
    while (cur != 0) {
        size_t slot = (size_t)(cur - 1U);
        struct irq_hook *hook = &router->hooks[slot];
        uint16_t next = hook->next_on_source;

        if (hook->state == IRQ_HOOK_ENABLED) {
            const struct endpoint_record *record = NULL;

            if (endpoint_resolve_active(registry, objects, hook->owner_endpoint, &record)
                    != ENDPOINT_OK
                || record == NULL
                || record->owner.slot != hook->owner_process.slot
                || record->owner.generation != hook->owner_process.generation
                || !ops->notify_endpoint(ops->context, hook->owner_endpoint, hook->notify_bit)) {
                irq_unlink_and_reclaim_hook(router, slot);
            } else {
                hook->state = IRQ_HOOK_AWAITING_REENABLE;
                hook->last_claim_generation = src->claim_generation;
                ++src->pending_acks;
                ++src->delivered_count;
            }
        }
        cur = next;
    }

    if (src->pending_acks == 0) {
        if (!irq_reconcile_source_after_change(router, source, ops)) {
            return IRQ_DISPATCH_ERROR;
        }
    } else {
        ops->sync_external_enable(ops->context);
    }
    return IRQ_DISPATCH_HANDLED;
}

enum irq_dispatch_result irq_router_dispatch_claimed(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    uint32_t source,
    const struct irq_ops *ops
)
{
    return irq_router_dispatch_claimed_on_hart(
        router, registry, objects, source, 0U, ops
    );
}

bool irq_router_detach_endpoint(
    struct irq_router *router,
    endpoint_t endpoint,
    const struct irq_ops *ops
)
{
    struct process_handle owner_proc;
    uint16_t owner_slot;
    uint64_t affected_sources = 0;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return false;
    }
    if (endpoint == ENDPOINT_NONE || endpoint == ENDPOINT_ANY) {
        return true;
    }
    if (endpoint_unpack(endpoint, &owner_proc) != ENDPOINT_OK) {
        return true;
    }
    owner_slot = owner_proc.slot;
    if (owner_slot >= PROCESS_CAPACITY) {
        return true;
    }
    if (router->policies[owner_slot].endpoint == endpoint) {
        router->policies[owner_slot].endpoint = ENDPOINT_NONE;
        router->policies[owner_slot].allowed_mask = 0;
    }
    uint16_t cur = router->owner_heads[owner_slot];

    while (cur != 0) {
        size_t slot = (size_t)(cur - 1U);
        struct irq_hook *hook = &router->hooks[slot];
        uint16_t next = hook->next_on_owner;
        uint32_t source = hook->source;

        if (hook->owner_endpoint == endpoint) {
            irq_unlink_and_reclaim_hook(router, slot);
            affected_sources |= UINT64_C(1) << source;
        }
        cur = next;
    }
    bool ok = true;

    if (affected_sources != 0) {
        for (uint32_t s = 1U; s <= IRQ_SOURCE_MAX; ++s) {
            if ((affected_sources & (UINT64_C(1) << s)) != 0) {
                if (!irq_reconcile_source_after_change(router, s, ops)) {
                    ok = false;
                }
            }
        }
    }
    {
        bool freed_msi = false;

        for (size_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
            struct irq_msi_route *m = &router->msi_routes[i];

            if (m->active == IRQ_MSI_ACTIVE && m->owner_endpoint == endpoint) {
                irq_reclaim_msi_route(m, ops);
                freed_msi = true;
            }
        }
        if (freed_msi) {
            ops->sync_external_enable(ops->context);
        }
    }
    return ok;
}

enum syscall_abi_result irq_router_alloc_msi(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint64_t target_hart_id,
    uint64_t notify_bit,
    const struct irq_ops *ops,
    struct irq_msi_info *info_out
)
{
    const struct privilege_profile *profile = NULL;
    const struct endpoint_record *ep_record = NULL;
    uint64_t resolved_hart = target_hart_id;
    uint32_t vector_id = 0U;
    uint64_t msi_address = 0U;
    size_t free_slot = IRQ_MSI_CAPACITY;

    if (
        router == NULL
        || router->magic != IRQ_ROUTER_MAGIC
        || !irq_ops_valid(ops)
        || ops->msi_alloc == NULL
        || ops->msi_free == NULL
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_notify_bit_is_valid(notify_bit) || info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (
        !irq_resolve_caller_profile(registry, objects, caller_process, &profile)
        || endpoint_resolve_active(registry, objects, caller_endpoint, &ep_record) != ENDPOINT_OK
        || ep_record == NULL
        || ep_record->owner.slot != caller_process.slot
        || ep_record->owner.generation != caller_process.generation
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_caller_authorized_for_msi(router, profile, caller_process, caller_endpoint)) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    for (size_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
        if (router->msi_routes[i].active == IRQ_MSI_FREE) {
            free_slot = i;
            break;
        }
    }
    if (free_slot >= IRQ_MSI_CAPACITY) {
        return SYSCALL_ABI_STATE;
    }
    if (target_hart_id == IRQ_AFFINITY_AUTO) {
        if (ops->select_default_hart == NULL
            || !ops->select_default_hart(ops->context, IRQ_MSI_VECTOR_BASE, &resolved_hart)) {
            return SYSCALL_ABI_STATE;
        }
    }
    if (resolved_hart > UINT32_MAX) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (!ops->msi_alloc(ops->context, resolved_hart, &vector_id, &msi_address)) {
        return SYSCALL_ABI_STATE;
    }
    {
        struct irq_msi_route *m = &router->msi_routes[free_slot];

        if (m->generation == 0U) {
            m->generation = 1U;
        }
        m->active = IRQ_MSI_ACTIVE;
        m->vector_id = vector_id;
        m->delivered_count = 0U;
        m->owner_process = caller_process;
        m->owner_endpoint = caller_endpoint;
        m->notify_bit = notify_bit;
        m->target_hart_id = resolved_hart;
        m->msi_address = msi_address;

        *info_out = (struct irq_msi_info){
            .version = IRQ_ABI_VERSION,
            .vector_id = vector_id,
            .msi_address = msi_address,
            .msi_data = vector_id,
            .target_hart_id = (uint32_t)resolved_hart,
            .handle = irq_pack_msi_handle(free_slot, m->generation),
        };
    }
    ops->sync_external_enable(ops->context);
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result irq_router_free_msi(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
)
{
    size_t slot = 0U;
    uint32_t gen = 0U;
    struct irq_msi_route *m;

    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return SYSCALL_ABI_STATE;
    }
    if (!irq_unpack_msi_handle(handle, &slot, &gen)) {
        return SYSCALL_ABI_ARGUMENT;
    }
    m = &router->msi_routes[slot];
    if (m->active != IRQ_MSI_ACTIVE || m->generation != gen) {
        return SYSCALL_ABI_STATE;
    }
    if (
        m->owner_endpoint != caller_endpoint
        || m->owner_process.slot != caller_process.slot
        || m->owner_process.generation != caller_process.generation
    ) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    irq_reclaim_msi_route(m, ops);
    ops->sync_external_enable(ops->context);
    return SYSCALL_ABI_OK;
}

bool irq_router_handles_msi(
    const struct irq_router *router,
    uint32_t vector_id
)
{
    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC) {
        return false;
    }
    for (size_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
        if (router->msi_routes[i].active == IRQ_MSI_ACTIVE
            && router->msi_routes[i].vector_id == vector_id) {
            return true;
        }
    }
    return false;
}

enum irq_dispatch_result irq_router_dispatch_msi_on_hart(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    uint32_t vector_id,
    uint64_t claimed_hart_id,
    const struct irq_ops *ops
)
{
    (void)claimed_hart_id;
    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return IRQ_DISPATCH_ERROR;
    }
    for (size_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
        struct irq_msi_route *m = &router->msi_routes[i];

        if (m->active == IRQ_MSI_ACTIVE && m->vector_id == vector_id) {
            const struct endpoint_record *record = NULL;

            if (
                endpoint_resolve_active(registry, objects, m->owner_endpoint, &record)
                    != ENDPOINT_OK
                || record == NULL
                || record->owner.slot != m->owner_process.slot
                || record->owner.generation != m->owner_process.generation
                || !ops->notify_endpoint(ops->context, m->owner_endpoint, m->notify_bit)
            ) {
                irq_reclaim_msi_route(m, ops);
                ops->sync_external_enable(ops->context);
                return IRQ_DISPATCH_SPURIOUS;
            }
            ++m->delivered_count;
            if (ops->msi_note_delivered != NULL) {
                ops->msi_note_delivered(ops->context);
            }
            return IRQ_DISPATCH_HANDLED;
        }
    }
    return IRQ_DISPATCH_SPURIOUS;
}

void irq_router_panic_disable(struct irq_router *router)
{
    if (router == NULL || router->magic != IRQ_ROUTER_MAGIC) {
        return;
    }
    for (uint32_t s = 1U; s <= IRQ_SOURCE_MAX; ++s) {
        struct irq_source_state *src = &router->sources[s];

        while (src->head_route != 0) {
            irq_unlink_and_reclaim_hook(router, (size_t)(src->head_route - 1U));
        }
        src->phase = IRQ_SOURCE_UNROUTED;
        src->exclusive = 0;
        src->pending_acks = 0;
        src->affinity_explicit = 0;
        src->claimed_once = 0;
        src->last_claimed_hart_id = 0;
    }
    for (size_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
        if (router->msi_routes[i].active == IRQ_MSI_ACTIVE) {
            irq_reclaim_msi_route(&router->msi_routes[i], NULL);
        }
    }
    for (size_t p = 0; p < PROCESS_CAPACITY; ++p) {
        router->policies[p].endpoint = ENDPOINT_NONE;
        router->policies[p].allowed_mask = 0;
    }
}
