#include "kernel/irq/irq_core.h"

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"

#define MICROS_IRQ_ROUTER_MAGIC UINT64_C(0x495251524f555445)

static void irq_zero_bytes(void *dst, size_t len)
{
    uint8_t *bytes = dst;

    for (size_t i = 0; i < len; ++i) {
        bytes[i] = 0;
    }
}

static bool irq_source_is_valid(uint32_t source)
{
    return source >= 1U && source <= MICROS_IRQ_SOURCE_MAX;
}

static bool irq_notify_bit_is_valid(uint64_t bit)
{
    return bit != 0
        && (bit & (bit - 1U)) == 0
        && (bit & ~MICROS_KERNEL_EVENT_IRQ_MASK) == 0;
}

static bool irq_flags_are_valid(uint32_t flags)
{
    bool shared = (flags & MICROS_IRQ_FLAG_SHARED) != 0;
    bool exclusive = (flags & MICROS_IRQ_FLAG_EXCLUSIVE) != 0;

    return (flags & ~MICROS_IRQ_FLAGS_DEFINED_MASK) == 0
        && (shared != exclusive);
}

static micros_irq_hook_t irq_pack_handle(size_t slot, uint32_t generation)
{
    return ((uint64_t)generation << MICROS_IRQ_HOOK_SLOT_BITS) | (uint64_t)slot;
}

static bool irq_unpack_handle(
    micros_irq_hook_t handle,
    size_t *slot_out,
    uint32_t *generation_out
)
{
    uint64_t slot = handle & ((UINT64_C(1) << MICROS_IRQ_HOOK_SLOT_BITS) - 1U);
    uint64_t gen = handle >> MICROS_IRQ_HOOK_SLOT_BITS;

    if (handle == MICROS_IRQ_HOOK_NONE || slot >= MICROS_IRQ_HOOK_CAPACITY
        || gen == 0 || gen > UINT32_MAX) {
        return false;
    }
    *slot_out = (size_t)slot;
    *generation_out = (uint32_t)gen;
    return true;
}

static bool irq_ops_valid(const struct micros_irq_ops *ops)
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

static bool irq_hook_is_live(const struct micros_irq_hook *hook)
{
    return hook->state == MICROS_IRQ_HOOK_ENABLED
        || hook->state == MICROS_IRQ_HOOK_MASKED
        || hook->state == MICROS_IRQ_HOOK_AWAITING_REENABLE;
}

static bool irq_source_has_enabled_hook(
    const struct micros_irq_router *router,
    uint32_t source
)
{
    uint16_t cur = router->sources[source].head_route;

    while (cur != 0) {
        const struct micros_irq_hook *hook = &router->hooks[cur - 1U];

        if (hook->state == MICROS_IRQ_HOOK_ENABLED) {
            return true;
        }
        cur = hook->next_on_source;
    }
    return false;
}

static void irq_link_hook(
    struct micros_irq_router *router,
    size_t slot,
    uint32_t source,
    uint16_t owner_slot
)
{
    struct micros_irq_hook *hook = &router->hooks[slot];
    struct micros_irq_source_state *src = &router->sources[source];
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
    struct micros_irq_router *router,
    size_t slot
)
{
    struct micros_irq_hook *hook = &router->hooks[slot];
    uint32_t source = hook->source;
    uint16_t owner_slot = hook->owner_process.slot;
    struct micros_irq_source_state *src = &router->sources[source];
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
    if (hook->state == MICROS_IRQ_HOOK_AWAITING_REENABLE && src->pending_acks > 0) {
        --src->pending_acks;
    }
    --src->route_count;
    --router->active_hook_count;

    if (hook->generation == UINT32_MAX) {
        next_gen = UINT32_MAX;
        next_state = MICROS_IRQ_HOOK_QUARANTINED;
    } else {
        next_gen = hook->generation + 1U;
        next_state = MICROS_IRQ_HOOK_FREE;
    }
    irq_zero_bytes(hook, sizeof(*hook));
    hook->generation = next_gen;
    hook->state = next_state;
}

static bool irq_reconcile_source_after_change(
    struct micros_irq_router *router,
    uint32_t source,
    const struct micros_irq_ops *ops
)
{
    struct micros_irq_source_state *src = &router->sources[source];
    bool any_enabled = irq_source_has_enabled_hook(router, source);

    if (src->phase == MICROS_IRQ_SOURCE_IN_SERVICE) {
        if (src->pending_acks > 0) {
            return true;
        }
        if (src->route_count == 0) {
            /* RISC-V PLIC silently ignores completions for disabled sources. */
            if (!ops->plic_unmask(ops->context, source)
                || !ops->plic_complete(ops->context, source)
                || !ops->plic_unconfigure(ops->context, source)) {
                return false;
            }
            src->phase = MICROS_IRQ_SOURCE_UNROUTED;
            src->exclusive = 0;
            src->affinity_explicit = 0;
            src->claimed_once = 0;
            src->last_claimed_hart_id = 0;
        } else if (any_enabled) {
            if (!ops->plic_unmask(ops->context, source)
                || !ops->plic_complete(ops->context, source)) {
                return false;
            }
            src->phase = MICROS_IRQ_SOURCE_ARMED;
        } else {
            /* Unmask briefly in S-mode so PLIC accepts completion before masking. */
            if (!ops->plic_unmask(ops->context, source)
                || !ops->plic_complete(ops->context, source)
                || !ops->plic_mask(ops->context, source)) {
                return false;
            }
            src->phase = MICROS_IRQ_SOURCE_MASKED;
        }
        ops->sync_external_enable(ops->context);
        return true;
    }
    if (src->route_count == 0) {
        if (src->phase != MICROS_IRQ_SOURCE_UNROUTED) {
            if (!ops->plic_unconfigure(ops->context, source)) {
                return false;
            }
            src->phase = MICROS_IRQ_SOURCE_UNROUTED;
            src->exclusive = 0;
            src->affinity_explicit = 0;
            src->claimed_once = 0;
            src->last_claimed_hart_id = 0;
            ops->sync_external_enable(ops->context);
        }
        return true;
    }
    if (any_enabled && src->phase == MICROS_IRQ_SOURCE_MASKED) {
        if (!ops->plic_unmask(ops->context, source)) {
            return false;
        }
        src->phase = MICROS_IRQ_SOURCE_ARMED;
        ops->sync_external_enable(ops->context);
    } else if (!any_enabled && src->phase == MICROS_IRQ_SOURCE_ARMED) {
        if (!ops->plic_mask(ops->context, source)) {
            return false;
        }
        src->phase = MICROS_IRQ_SOURCE_MASKED;
        ops->sync_external_enable(ops->context);
    }
    return true;
}

static bool irq_resolve_caller_profile(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    const struct micros_privilege_profile **profile_out
)
{
    const struct micros_process *process = NULL;
    const struct micros_privilege_profile *profile = NULL;

    if (registry == NULL || objects == NULL || profile_out == NULL) {
        return false;
    }
    if (micros_process_resolve(objects, caller_process, &process) != MICROS_KERNEL_OBJECT_OK
        || process == NULL
        || micros_privilege_profile_resolve(registry, process->privilege_profile, &profile)
            != MICROS_ENDPOINT_OK
        || profile == NULL) {
        return false;
    }
    *profile_out = profile;
    return true;
}

static bool irq_caller_authorized_for_source(
    const struct micros_irq_router *router,
    const struct micros_privilege_profile *profile,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source
)
{
    uint32_t bit = UINT32_C(1) << source;

    if ((profile->operations & MICROS_PRIVILEGE_OPERATION_RECEIVE) == 0) {
        return false;
    }
    if ((profile->kernel_operations & MICROS_KERNEL_OPERATION_IRQ_CONTROL) != 0
        && (profile->irq_mask & bit) != 0) {
        return true;
    }
    if (caller_process.slot < MICROS_PROCESS_CAPACITY) {
        const struct micros_irq_policy_slot *pol = &router->policies[caller_process.slot];

        if (pol->endpoint == caller_endpoint && (pol->allowed_mask & bit) != 0) {
            return true;
        }
    }
    return false;
}

static enum micros_syscall_abi_result irq_resolve_owned_hook(
    struct micros_irq_router *router,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    micros_irq_hook_t handle,
    size_t *slot_out
)
{
    size_t slot = 0;
    uint32_t gen = 0;
    const struct micros_irq_hook *hook;

    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!irq_unpack_handle(handle, &slot, &gen)) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    hook = &router->hooks[slot];
    if (!irq_hook_is_live(hook) || hook->generation != gen) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (hook->owner_endpoint != caller_endpoint
        || hook->owner_process.slot != caller_process.slot
        || hook->owner_process.generation != caller_process.generation) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    *slot_out = slot;
    return MICROS_SYSCALL_ABI_OK;
}

void micros_irq_router_initialize(struct micros_irq_router *router)
{
    if (router == NULL) {
        return;
    }
    irq_zero_bytes(router, sizeof(*router));
    router->magic = MICROS_IRQ_ROUTER_MAGIC;
    for (size_t i = 0; i < MICROS_IRQ_HOOK_CAPACITY; ++i) {
        router->hooks[i].generation = 1U;
    }
    for (size_t i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        router->policies[i].endpoint = MICROS_ENDPOINT_NONE;
    }
}

bool micros_irq_router_has_source_routes(
    const struct micros_irq_router *router,
    uint32_t source
)
{
    return router != NULL
        && router->magic == MICROS_IRQ_ROUTER_MAGIC
        && irq_source_is_valid(source)
        && router->sources[source].route_count > 0;
}

bool micros_irq_router_has_enabled_sources(
    const struct micros_irq_router *router
)
{
    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC) {
        return false;
    }
    for (uint32_t s = 1U; s <= MICROS_IRQ_SOURCE_MAX; ++s) {
        if (router->sources[s].phase == MICROS_IRQ_SOURCE_ARMED) {
            return true;
        }
    }
    return false;
}

bool micros_irq_router_validate(const struct micros_irq_router *router)
{
    uint32_t seen_source_mask = 0;
    uint32_t seen_owner_mask = 0;
    uint32_t total_live = 0;

    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC || router->reserved != 0) {
        return false;
    }
    if (router->sources[0].phase != MICROS_IRQ_SOURCE_UNROUTED
        || router->sources[0].route_count != 0
        || router->sources[0].pending_acks != 0
        || router->sources[0].head_route != 0) {
        return false;
    }
    for (size_t p = 0; p < MICROS_PROCESS_CAPACITY; ++p) {
        if ((router->policies[p].allowed_mask & UINT32_C(1)) != 0) {
            return false;
        }
        if (router->policies[p].endpoint == MICROS_ENDPOINT_NONE
            && router->policies[p].allowed_mask != 0) {
            return false;
        }
    }
    for (size_t i = 0; i < MICROS_IRQ_HOOK_CAPACITY; ++i) {
        const struct micros_irq_hook *h = &router->hooks[i];

        if (h->generation == 0) {
            return false;
        }
        if (h->state == MICROS_IRQ_HOOK_FREE || h->state == MICROS_IRQ_HOOK_QUARANTINED) {
            if (h->source != 0 || h->flags != 0 || h->owner_endpoint != 0
                || h->notify_bit != 0 || h->prev_on_source != 0 || h->next_on_source != 0
                || h->prev_on_owner != 0 || h->next_on_owner != 0) {
                return false;
            }
            if (h->state == MICROS_IRQ_HOOK_QUARANTINED && h->generation != UINT32_MAX) {
                return false;
            }
        } else if (irq_hook_is_live(h)) {
            if (!irq_source_is_valid(h->source)
                || !irq_flags_are_valid(h->flags)
                || !irq_notify_bit_is_valid(h->notify_bit)
                || h->owner_process.slot >= MICROS_PROCESS_CAPACITY
                || h->owner_endpoint == MICROS_ENDPOINT_NONE) {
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

    for (uint32_t s = 1U; s <= MICROS_IRQ_SOURCE_MAX; ++s) {
        const struct micros_irq_source_state *src = &router->sources[s];
        uint16_t cur = src->head_route;
        uint16_t prev = 0;
        uint32_t count = 0;
        uint32_t awaiting = 0;
        uint32_t enabled = 0;

        if (src->affinity_explicit > 1U || src->claimed_once > 1U
            || src->route_count > MICROS_IRQ_SHARED_LIMIT
            || src->exclusive > 1U) {
            return false;
        }
        while (cur != 0) {
            if (cur > MICROS_IRQ_HOOK_CAPACITY || count >= MICROS_IRQ_HOOK_CAPACITY) {
                return false;
            }
            size_t slot = (size_t)(cur - 1U);
            const struct micros_irq_hook *h = &router->hooks[slot];
            uint32_t bit = UINT32_C(1) << slot;

            if ((seen_source_mask & bit) != 0 || !irq_hook_is_live(h)
                || h->source != s || h->prev_on_source != prev) {
                return false;
            }
            seen_source_mask |= bit;
            if (src->exclusive != 0) {
                if ((h->flags & MICROS_IRQ_FLAG_EXCLUSIVE) == 0) {
                    return false;
                }
            } else if ((h->flags & MICROS_IRQ_FLAG_SHARED) == 0) {
                return false;
            }
            if (h->state == MICROS_IRQ_HOOK_AWAITING_REENABLE) {
                if (h->last_claim_generation != src->claim_generation) {
                    return false;
                }
                ++awaiting;
            } else if (h->state == MICROS_IRQ_HOOK_ENABLED) {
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
        case MICROS_IRQ_SOURCE_UNROUTED:
            if (count != 0 || awaiting != 0 || src->exclusive != 0) {
                return false;
            }
            break;
        case MICROS_IRQ_SOURCE_ARMED:
            if (count == 0 || enabled == 0 || awaiting != 0) {
                return false;
            }
            break;
        case MICROS_IRQ_SOURCE_MASKED:
            if (count == 0 || enabled != 0 || awaiting != 0) {
                return false;
            }
            break;
        case MICROS_IRQ_SOURCE_IN_SERVICE:
            if (count == 0 || awaiting == 0) {
                return false;
            }
            break;
        default:
            return false;
        }
    }

    for (size_t p = 0; p < MICROS_PROCESS_CAPACITY; ++p) {
        uint16_t cur = router->owner_heads[p];
        uint16_t prev = 0;
        uint32_t steps = 0;

        while (cur != 0) {
            if (cur > MICROS_IRQ_HOOK_CAPACITY || steps >= MICROS_IRQ_HOOK_CAPACITY) {
                return false;
            }
            size_t slot = (size_t)(cur - 1U);
            const struct micros_irq_hook *h = &router->hooks[slot];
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

    for (size_t i = 0; i < MICROS_IRQ_HOOK_CAPACITY; ++i) {
        if (irq_hook_is_live(&router->hooks[i])) {
            expected_mask |= UINT32_C(1) << i;
        }
    }
    return seen_source_mask == expected_mask && seen_owner_mask == expected_mask;
}

enum micros_syscall_abi_result micros_irq_router_register(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    const struct micros_irq_ops *ops,
    micros_irq_hook_t *hook_out
)
{
    const struct micros_privilege_profile *profile = NULL;
    struct micros_irq_source_state *src;
    size_t free_slot = MICROS_IRQ_HOOK_CAPACITY;
    bool start_masked;

    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source) || !irq_flags_are_valid(flags)
        || !irq_notify_bit_is_valid(notify_bit) || hook_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    {
        const struct micros_endpoint_record *record = NULL;

        if (micros_endpoint_resolve_active(registry, objects, caller_endpoint, &record)
                != MICROS_ENDPOINT_OK
            || record == NULL
            || record->owner.slot != caller_process.slot
            || record->owner.generation != caller_process.generation) {
            return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
        }
    }
    if (!irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (ops->source_reserved_by_tty != NULL
        && ops->source_reserved_by_tty(ops->context, source)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    src = &router->sources[source];
    if (src->route_count > 0
        && (src->exclusive != 0 || (flags & MICROS_IRQ_FLAG_EXCLUSIVE) != 0)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (src->route_count >= MICROS_IRQ_SHARED_LIMIT) {
        return MICROS_SYSCALL_ABI_CAPACITY;
    }
    for (uint16_t cur = src->head_route; cur != 0; cur = router->hooks[cur - 1U].next_on_source) {
        const struct micros_irq_hook *existing = &router->hooks[cur - 1U];

        if (existing->owner_endpoint == caller_endpoint && existing->notify_bit == notify_bit) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    for (size_t i = 0; i < MICROS_IRQ_HOOK_CAPACITY; ++i) {
        if (router->hooks[i].state == MICROS_IRQ_HOOK_FREE) {
            free_slot = i;
            break;
        }
    }
    if (free_slot >= MICROS_IRQ_HOOK_CAPACITY) {
        return MICROS_SYSCALL_ABI_CAPACITY;
    }

    start_masked = (flags & MICROS_IRQ_FLAG_START_MASKED) != 0;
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
                return MICROS_SYSCALL_ABI_STATE;
            }
        }
        if (!ops->plic_configure(ops->context, source, !start_masked)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        src->phase = start_masked ? MICROS_IRQ_SOURCE_MASKED : MICROS_IRQ_SOURCE_ARMED;
        src->exclusive = (flags & MICROS_IRQ_FLAG_EXCLUSIVE) != 0 ? 1U : 0U;
    } else if (src->phase == MICROS_IRQ_SOURCE_MASKED && !start_masked) {
        if (!ops->plic_unmask(ops->context, source)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        src->phase = MICROS_IRQ_SOURCE_ARMED;
    }

    struct micros_irq_hook *hook = &router->hooks[free_slot];

    hook->state = start_masked ? MICROS_IRQ_HOOK_MASKED : MICROS_IRQ_HOOK_ENABLED;
    hook->source = (uint8_t)source;
    hook->flags = (uint16_t)flags;
    hook->owner_process = caller_process;
    hook->owner_endpoint = caller_endpoint;
    hook->last_claim_generation = 0;
    hook->notify_bit = notify_bit;
    irq_link_hook(router, free_slot, source, caller_process.slot);
    *hook_out = irq_pack_handle(free_slot, hook->generation);
    ops->sync_external_enable(ops->context);
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_irq_router_unregister(
    struct micros_irq_router *router,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    micros_irq_hook_t handle,
    const struct micros_irq_ops *ops
)
{
    size_t slot = 0;
    uint32_t source;
    enum micros_syscall_abi_result res;

    if (!irq_ops_valid(ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    res = irq_resolve_owned_hook(router, caller_process, caller_endpoint, handle, &slot);
    if (res != MICROS_SYSCALL_ABI_OK) {
        return res;
    }
    source = router->hooks[slot].source;
    irq_unlink_and_reclaim_hook(router, slot);
    if (!irq_reconcile_source_after_change(router, source, ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_irq_router_reenable(
    struct micros_irq_router *router,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    micros_irq_hook_t handle,
    const struct micros_irq_ops *ops
)
{
    size_t slot = 0;
    struct micros_irq_hook *hook;
    struct micros_irq_source_state *src;
    uint32_t source;
    enum micros_syscall_abi_result res;

    if (!irq_ops_valid(ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    res = irq_resolve_owned_hook(router, caller_process, caller_endpoint, handle, &slot);
    if (res != MICROS_SYSCALL_ABI_OK) {
        return res;
    }
    hook = &router->hooks[slot];
    source = hook->source;
    src = &router->sources[source];
    if (hook->state == MICROS_IRQ_HOOK_ENABLED) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (hook->state == MICROS_IRQ_HOOK_AWAITING_REENABLE) {
        if (src->phase != MICROS_IRQ_SOURCE_IN_SERVICE || src->pending_acks == 0
            || hook->last_claim_generation != src->claim_generation) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        hook->state = MICROS_IRQ_HOOK_ENABLED;
        hook->last_claim_generation = 0;
        --src->pending_acks;
    } else if (hook->state == MICROS_IRQ_HOOK_MASKED) {
        hook->state = MICROS_IRQ_HOOK_ENABLED;
    } else {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!irq_reconcile_source_after_change(router, source, ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_irq_router_mask(
    struct micros_irq_router *router,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    micros_irq_hook_t handle,
    const struct micros_irq_ops *ops
)
{
    size_t slot = 0;
    struct micros_irq_hook *hook;
    struct micros_irq_source_state *src;
    uint32_t source;
    enum micros_syscall_abi_result res;

    if (!irq_ops_valid(ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    res = irq_resolve_owned_hook(router, caller_process, caller_endpoint, handle, &slot);
    if (res != MICROS_SYSCALL_ABI_OK) {
        return res;
    }
    hook = &router->hooks[slot];
    source = hook->source;
    src = &router->sources[source];
    if (hook->state == MICROS_IRQ_HOOK_MASKED) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (hook->state == MICROS_IRQ_HOOK_AWAITING_REENABLE) {
        if (src->phase != MICROS_IRQ_SOURCE_IN_SERVICE || src->pending_acks == 0) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        --src->pending_acks;
        hook->last_claim_generation = 0;
    }
    hook->state = MICROS_IRQ_HOOK_MASKED;
    if (!irq_reconcile_source_after_change(router, source, ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_irq_router_set_policy(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t target_endpoint,
    uint32_t allowed_irq_mask,
    const struct micros_irq_ops *ops
)
{
    const struct micros_privilege_profile *caller_profile = NULL;
    const struct micros_privilege_profile *target_profile = NULL;
    struct micros_process_handle target_process;
    const struct micros_process *target_proc_rec = NULL;
    uint32_t affected_sources = 0;

    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if ((allowed_irq_mask & UINT32_C(1)) != 0) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &caller_profile)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if ((caller_profile->kernel_operations & MICROS_KERNEL_OPERATION_IRQ_POLICY) == 0) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    const struct micros_endpoint_record *target_record = NULL;

    if (micros_endpoint_resolve_active(registry, objects, target_endpoint, &target_record)
            != MICROS_ENDPOINT_OK
        || target_record == NULL) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    target_process = target_record->owner;
    if (micros_process_resolve(objects, target_process, &target_proc_rec)
            != MICROS_KERNEL_OBJECT_OK
        || target_proc_rec == NULL) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    if (micros_privilege_profile_resolve(
            registry, target_proc_rec->privilege_profile, &target_profile
        ) != MICROS_ENDPOINT_OK
        || target_profile == NULL
        || (target_profile->operations & MICROS_PRIVILEGE_OPERATION_RECEIVE) == 0) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }

    if (allowed_irq_mask == 0) {
        router->policies[target_process.slot].endpoint = MICROS_ENDPOINT_NONE;
        router->policies[target_process.slot].allowed_mask = 0;
    } else {
        router->policies[target_process.slot].endpoint = target_endpoint;
        router->policies[target_process.slot].allowed_mask = allowed_irq_mask;
    }

    /* Revoke any live hooks on sources the target is no longer authorized to own. */
    uint16_t cur = router->owner_heads[target_process.slot];

    while (cur != 0) {
        size_t slot = (size_t)(cur - 1U);
        struct micros_irq_hook *hook = &router->hooks[slot];
        uint16_t next = hook->next_on_owner;
        uint32_t source = hook->source;

        if (hook->owner_endpoint == target_endpoint
            && !irq_caller_authorized_for_source(
                router, target_profile, target_process, target_endpoint, source
            )) {
            irq_unlink_and_reclaim_hook(router, slot);
            affected_sources |= UINT32_C(1) << source;
        }
        cur = next;
    }
    if (affected_sources != 0) {
        for (uint32_t s = 1U; s <= MICROS_IRQ_SOURCE_MAX; ++s) {
            if ((affected_sources & (UINT32_C(1) << s)) != 0) {
                if (!irq_reconcile_source_after_change(router, s, ops)) {
                    return MICROS_SYSCALL_ABI_STATE;
                }
            }
        }
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_irq_router_query(
    const struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    struct micros_irq_source_info *info_out
)
{
    const struct micros_privilege_profile *profile = NULL;
    const struct micros_irq_source_state *src;

    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source) || info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if ((profile->kernel_operations & MICROS_KERNEL_OPERATION_IRQ_POLICY) == 0
        && !irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    src = &router->sources[source];
    *info_out = (struct micros_irq_source_info){
        .version = MICROS_IRQ_ABI_VERSION,
        .source = source,
        .phase = src->phase,
        .flags = (src->exclusive != 0 ? MICROS_IRQ_INFO_FLAG_EXCLUSIVE : 0U)
            | (src->phase == MICROS_IRQ_SOURCE_ARMED ? MICROS_IRQ_INFO_FLAG_PLIC_ENABLED : 0U),
        .route_count = src->route_count,
        .pending_acks = src->pending_acks,
        .claim_generation = src->claim_generation,
        .delivered_count = src->delivered_count,
    };
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_irq_router_set_affinity(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    uint64_t target_hart_id,
    const struct micros_irq_ops *ops
)
{
    const struct micros_privilege_profile *profile = NULL;
    struct micros_irq_source_state *src;
    uint64_t resolved_hart = target_hart_id;
    bool explicit_pin = true;

    if (
        router == NULL
        || router->magic != MICROS_IRQ_ROUTER_MAGIC
        || !irq_ops_valid(ops)
        || ops->plic_set_affinity == NULL
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source)) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        (profile->kernel_operations & MICROS_KERNEL_OPERATION_IRQ_POLICY) == 0
        && !irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (ops->source_reserved_by_tty != NULL
        && ops->source_reserved_by_tty(ops->context, source)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (target_hart_id == MICROS_IRQ_AFFINITY_AUTO) {
        if (ops->select_default_hart == NULL
            || !ops->select_default_hart(ops->context, source, &resolved_hart)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        explicit_pin = false;
    }
    if (!ops->plic_set_affinity(ops->context, source, resolved_hart, NULL)) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    src = &router->sources[source];
    src->affinity_explicit = explicit_pin ? 1U : 0U;
    ops->sync_external_enable(ops->context);
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_irq_router_get_affinity(
    const struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    const struct micros_irq_ops *ops,
    struct micros_irq_affinity_info *info_out
)
{
    const struct micros_privilege_profile *profile = NULL;
    const struct micros_irq_source_state *src;
    uint64_t target_hart = 0U;
    uint32_t target_ctx = 0U;

    if (
        router == NULL
        || router->magic != MICROS_IRQ_ROUTER_MAGIC
        || !irq_ops_valid(ops)
        || ops->plic_get_affinity == NULL
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!irq_source_is_valid(source) || info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!irq_resolve_caller_profile(registry, objects, caller_process, &profile)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        (profile->kernel_operations & MICROS_KERNEL_OPERATION_IRQ_POLICY) == 0
        && !irq_caller_authorized_for_source(
            router, profile, caller_process, caller_endpoint, source
        )
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (!ops->plic_get_affinity(ops->context, source, &target_hart, &target_ctx)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    src = &router->sources[source];
    info_out->version = MICROS_IRQ_ABI_VERSION;
    info_out->source = source;
    info_out->target_plic_context = target_ctx;
    info_out->flags =
        (src->claimed_once != 0U ? MICROS_IRQ_AFFINITY_FLAG_CLAIMED : 0U)
        | (src->affinity_explicit != 0U ? MICROS_IRQ_AFFINITY_FLAG_EXPLICIT : 0U);
    info_out->target_hart_id = target_hart;
    info_out->last_claimed_hart_id = src->last_claimed_hart_id;
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_irq_dispatch_result micros_irq_router_dispatch_claimed_on_hart(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t source,
    uint64_t claimed_hart_id,
    const struct micros_irq_ops *ops
)
{
    struct micros_irq_source_state *src;
    uint16_t cur;

    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC
        || registry == NULL || objects == NULL || !irq_ops_valid(ops)
        || !irq_source_is_valid(source)) {
        return MICROS_IRQ_DISPATCH_ERROR;
    }
    src = &router->sources[source];
    if (src->phase == MICROS_IRQ_SOURCE_UNROUTED) {
        return MICROS_IRQ_DISPATCH_UNROUTED;
    }
    if (src->phase == MICROS_IRQ_SOURCE_MASKED) {
        if (!ops->plic_unmask(ops->context, source)
            || !ops->plic_complete(ops->context, source)
            || !ops->plic_mask(ops->context, source)) {
            return MICROS_IRQ_DISPATCH_ERROR;
        }
        return MICROS_IRQ_DISPATCH_SPURIOUS;
    }
    if (src->phase != MICROS_IRQ_SOURCE_ARMED) {
        return MICROS_IRQ_DISPATCH_ERROR;
    }
    if (!ops->plic_mask(ops->context, source)) {
        return MICROS_IRQ_DISPATCH_ERROR;
    }
    src->phase = MICROS_IRQ_SOURCE_IN_SERVICE;
    ++src->claim_generation;
    src->pending_acks = 0;
    src->claimed_once = 1U;
    src->last_claimed_hart_id = claimed_hart_id;

    cur = src->head_route;
    while (cur != 0) {
        size_t slot = (size_t)(cur - 1U);
        struct micros_irq_hook *hook = &router->hooks[slot];
        uint16_t next = hook->next_on_source;

        if (hook->state == MICROS_IRQ_HOOK_ENABLED) {
            const struct micros_endpoint_record *record = NULL;

            if (micros_endpoint_resolve_active(registry, objects, hook->owner_endpoint, &record)
                    != MICROS_ENDPOINT_OK
                || record == NULL
                || record->owner.slot != hook->owner_process.slot
                || record->owner.generation != hook->owner_process.generation
                || !ops->notify_endpoint(ops->context, hook->owner_endpoint, hook->notify_bit)) {
                irq_unlink_and_reclaim_hook(router, slot);
            } else {
                hook->state = MICROS_IRQ_HOOK_AWAITING_REENABLE;
                hook->last_claim_generation = src->claim_generation;
                ++src->pending_acks;
                ++src->delivered_count;
            }
        }
        cur = next;
    }

    if (src->pending_acks == 0) {
        if (!irq_reconcile_source_after_change(router, source, ops)) {
            return MICROS_IRQ_DISPATCH_ERROR;
        }
    } else {
        ops->sync_external_enable(ops->context);
    }
    return MICROS_IRQ_DISPATCH_HANDLED;
}

enum micros_irq_dispatch_result micros_irq_router_dispatch_claimed(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t source,
    const struct micros_irq_ops *ops
)
{
    return micros_irq_router_dispatch_claimed_on_hart(
        router, registry, objects, source, 0U, ops
    );
}

bool micros_irq_router_detach_endpoint(
    struct micros_irq_router *router,
    micros_endpoint_t endpoint,
    const struct micros_irq_ops *ops
)
{
    struct micros_process_handle owner_proc;
    uint16_t owner_slot;
    uint32_t affected_sources = 0;

    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC || !irq_ops_valid(ops)) {
        return false;
    }
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return true;
    }
    if (micros_endpoint_unpack(endpoint, &owner_proc) != MICROS_ENDPOINT_OK) {
        return true;
    }
    owner_slot = owner_proc.slot;
    if (owner_slot >= MICROS_PROCESS_CAPACITY) {
        return true;
    }
    if (router->policies[owner_slot].endpoint == endpoint) {
        router->policies[owner_slot].endpoint = MICROS_ENDPOINT_NONE;
        router->policies[owner_slot].allowed_mask = 0;
    }
    uint16_t cur = router->owner_heads[owner_slot];

    while (cur != 0) {
        size_t slot = (size_t)(cur - 1U);
        struct micros_irq_hook *hook = &router->hooks[slot];
        uint16_t next = hook->next_on_owner;
        uint32_t source = hook->source;

        if (hook->owner_endpoint == endpoint) {
            irq_unlink_and_reclaim_hook(router, slot);
            affected_sources |= UINT32_C(1) << source;
        }
        cur = next;
    }
    if (affected_sources != 0) {
        for (uint32_t s = 1U; s <= MICROS_IRQ_SOURCE_MAX; ++s) {
            if ((affected_sources & (UINT32_C(1) << s)) != 0) {
                if (!irq_reconcile_source_after_change(router, s, ops)) {
                    return false;
                }
            }
        }
    }
    return true;
}

void micros_irq_router_panic_disable(struct micros_irq_router *router)
{
    if (router == NULL || router->magic != MICROS_IRQ_ROUTER_MAGIC) {
        return;
    }
    for (uint32_t s = 1U; s <= MICROS_IRQ_SOURCE_MAX; ++s) {
        struct micros_irq_source_state *src = &router->sources[s];

        while (src->head_route != 0) {
            irq_unlink_and_reclaim_hook(router, (size_t)(src->head_route - 1U));
        }
        src->phase = MICROS_IRQ_SOURCE_UNROUTED;
        src->exclusive = 0;
        src->pending_acks = 0;
        src->affinity_explicit = 0;
        src->claimed_once = 0;
        src->last_claimed_hart_id = 0;
    }
    for (size_t p = 0; p < MICROS_PROCESS_CAPACITY; ++p) {
        router->policies[p].endpoint = MICROS_ENDPOINT_NONE;
        router->policies[p].allowed_mask = 0;
    }
}
