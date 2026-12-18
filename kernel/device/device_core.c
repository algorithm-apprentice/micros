#include "kernel/device/device_core.h"

#include "micros/bootstrap.h"
#include "micros/sv39.h"

static void zero_bytes(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static bool ranges_overlap(uint64_t a_base, uint64_t a_len, uint64_t b_base, uint64_t b_len)
{
    if (a_len == 0U || b_len == 0U) {
        return false;
    }
    if (a_base > UINT64_MAX - a_len || b_base > UINT64_MAX - b_len) {
        return true;
    }
    return a_base < b_base + b_len && b_base < a_base + a_len;
}

static bool range_is_within(uint64_t inner_base, uint64_t inner_len, uint64_t outer_base, uint64_t outer_len)
{
    if (inner_len == 0U || outer_len == 0U) {
        return false;
    }
    if (inner_base > UINT64_MAX - inner_len || outer_base > UINT64_MAX - outer_len) {
        return false;
    }
    return inner_base >= outer_base && (inner_base + inner_len) <= (outer_base + outer_len);
}

static bool quiesce_rule_is_valid(uint32_t quiesce_offset, uint64_t length)
{
    if (quiesce_offset == MICROS_DEVICE_QUIESCE_NONE) {
        return true;
    }
    return (quiesce_offset & 3U) == 0U
        && (uint64_t)quiesce_offset + 4U <= length;
}

static bool range_is_valid_mmio_pages(uint64_t base, uint64_t length)
{
    if (
        base == 0U
        || length == 0U
        || (base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || (length & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || base > UINT64_MAX - length
    ) {
        return false;
    }
    return (length / MICROS_SV39_PAGE_SIZE) <= MICROS_DEVICE_MMIO_PAGE_COUNT;
}

static bool range_matches_registered_slot(
    const struct micros_device_core_state *state,
    uint64_t physical_base,
    uint64_t length
)
{
    for (uint32_t i = 0U; i < state->slot_count; ++i) {
        if (range_is_within(
            physical_base, length,
            state->slots[i].physical_base, state->slots[i].length
        )) {
            return true;
        }
    }
    return false;
}

static const struct micros_device_policy_record *find_policy_const(
    const struct micros_device_core_state *state,
    micros_endpoint_t endpoint
)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return NULL;
    }
    for (size_t i = 0U; i < MICROS_DEVICE_POLICY_CAPACITY; ++i) {
        if (state->policies[i].active && state->policies[i].endpoint == endpoint) {
            return &state->policies[i];
        }
    }
    return NULL;
}

static struct micros_device_policy_record *find_policy_mut(
    struct micros_device_core_state *state,
    micros_endpoint_t endpoint
)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return NULL;
    }
    for (size_t i = 0U; i < MICROS_DEVICE_POLICY_CAPACITY; ++i) {
        if (state->policies[i].active && state->policies[i].endpoint == endpoint) {
            return &state->policies[i];
        }
    }
    return NULL;
}

static bool profile_has_static_device_control(const struct micros_privilege_profile *profile)
{
    return profile != NULL
        && (profile->kernel_operations & MICROS_KERNEL_OPERATION_DEVICE_CONTROL) != 0U;
}

static uint32_t endpoint_dma_limit(
    const struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    micros_endpoint_t endpoint
)
{
    const struct micros_device_policy_record *pol = find_policy_const(state, endpoint);

    if (profile_has_static_device_control(profile)) {
        return MICROS_DEVICE_MAX_DMA_PAGES_PER_ENDPOINT;
    }
    if (pol != NULL) {
        return pol->max_dma_pages;
    }
    return 0U;
}

static uint32_t endpoint_dma_pinned_count(
    const struct micros_device_core_state *state,
    micros_endpoint_t endpoint
)
{
    uint32_t count = 0U;

    for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY; ++i) {
        if (state->dma_pins[i].active && state->dma_pins[i].endpoint == endpoint) {
            ++count;
        }
    }
    return count;
}

static bool mmio_binding_is_still_allowed_by_policy(
    const struct micros_device_mmio_binding *b,
    const struct micros_device_policy_spec *spec
)
{
    for (uint32_t i = 0U; i < spec->window_count; ++i) {
        const struct micros_device_mmio_window *w = &spec->windows[i];

        if (!range_is_within(b->physical_base, b->length, w->physical_base, w->length)) {
            continue;
        }
        if (
            w->quiesce_offset != MICROS_DEVICE_QUIESCE_NONE
            && (b->quiesce_offset == MICROS_DEVICE_QUIESCE_NONE
                || b->physical_base + (uint64_t)b->quiesce_offset
                    != w->physical_base + (uint64_t)w->quiesce_offset
                || b->quiesce_value != w->quiesce_value)
        ) {
            continue;
        }
        return true;
    }
    return false;
}

static void teardown_one_mmio_binding(
    struct micros_device_core_state *state,
    size_t idx,
    const struct micros_device_detach_ops *detach_ops
)
{
    struct micros_device_mmio_binding b = state->mmio[idx];

    if (!b.active) {
        return;
    }
    if (detach_ops != NULL) {
        if (detach_ops->quiesce_mmio != NULL && b.quiesce_offset != MICROS_DEVICE_QUIESCE_NONE) {
            detach_ops->quiesce_mmio(
                detach_ops->context,
                b.physical_base,
                b.quiesce_offset,
                b.quiesce_value
            );
        }
        if (detach_ops->unmap_mmio != NULL) {
            detach_ops->unmap_mmio(
                detach_ops->context,
                b.process,
                b.virtual_base,
                b.physical_base,
                (size_t)(b.length / MICROS_SV39_PAGE_SIZE)
            );
        }
    }
    if (detach_ops != NULL && detach_ops->lock_mm != NULL) {
        detach_ops->lock_mm(detach_ops->context);
    }
    zero_bytes(&state->mmio[idx], sizeof(state->mmio[idx]));
    if (state->active_mmio_count != 0U) {
        --state->active_mmio_count;
    }
    if (detach_ops != NULL && detach_ops->unlock_mm != NULL) {
        detach_ops->unlock_mm(detach_ops->context);
    }
}

void micros_device_core_init(struct micros_device_core_state *state)
{
    if (state == NULL) {
        return;
    }
    zero_bytes(state, sizeof(*state));
}

bool micros_device_core_register_slot(
    struct micros_device_core_state *state,
    uint64_t physical_base,
    uint64_t length,
    uint32_t irq_source,
    enum micros_device_bus_kind bus_kind
)
{
    if (
        state == NULL
        || state->slot_count >= MICROS_DEVICE_MAX_SLOTS
        || !range_is_valid_mmio_pages(physical_base, length)
        || bus_kind == MICROS_DEVICE_BUS_NONE
    ) {
        return false;
    }
    for (uint32_t i = 0U; i < state->slot_count; ++i) {
        if (ranges_overlap(
            physical_base, length,
            state->slots[i].physical_base, state->slots[i].length
        )) {
            return false;
        }
    }
    state->slots[state->slot_count] = (struct micros_device_slot_entry){
        .physical_base = physical_base,
        .length = length,
        .irq_source = irq_source,
        .bus_kind = (uint32_t)bus_kind,
        .flags = 0U,
        .reserved = 0U,
    };
    ++state->slot_count;
    return true;
}

void micros_device_core_set_timebase(
    struct micros_device_core_state *state,
    uint64_t timebase_hz
)
{
    if (state != NULL) {
        state->timebase_hz = timebase_hz;
    }
}

bool micros_device_core_caller_has_access(
    const struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    micros_endpoint_t endpoint
)
{
    if (state == NULL || profile == NULL) {
        return false;
    }
    if ((profile->kernel_operations
            & (MICROS_KERNEL_OPERATION_DEVICE_CONTROL
                | MICROS_KERNEL_OPERATION_DEVICE_POLICY)) != 0U) {
        return true;
    }
    return find_policy_const(state, endpoint) != NULL;
}

bool micros_device_core_caller_has_policy_authority(
    const struct micros_privilege_profile *profile
)
{
    return profile != NULL
        && (profile->kernel_operations & MICROS_KERNEL_OPERATION_DEVICE_POLICY) != 0U;
}

void micros_device_core_query_slots(
    const struct micros_device_core_state *state,
    struct micros_device_slot_snapshot *snapshot_out
)
{
    if (state == NULL || snapshot_out == NULL) {
        return;
    }
    zero_bytes(snapshot_out, sizeof(*snapshot_out));
    snapshot_out->version = MICROS_DEVICE_CONTROL_VERSION;
    snapshot_out->slot_count = state->slot_count;
    snapshot_out->timebase_hz = state->timebase_hz;
    for (uint32_t i = 0U; i < state->slot_count; ++i) {
        struct micros_device_slot_entry entry = state->slots[i];

        entry.flags = 0U;
        for (size_t b = 0U; b < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++b) {
            if (state->mmio[b].active
                && ranges_overlap(
                    entry.physical_base, entry.length,
                    state->mmio[b].physical_base, state->mmio[b].length
                )) {
                entry.flags |= MICROS_DEVICE_SLOT_FLAG_CLAIMED;
                break;
            }
        }
        snapshot_out->slots[i] = entry;
    }
}

enum micros_syscall_abi_result micros_device_core_set_policy(
    struct micros_device_core_state *state,
    micros_endpoint_t target_endpoint,
    const struct micros_device_policy_spec *spec,
    const struct micros_device_detach_ops *detach_ops
)
{
    struct micros_device_policy_record *rec;

    if (
        state == NULL
        || spec == NULL
        || target_endpoint == MICROS_ENDPOINT_NONE
        || target_endpoint == MICROS_ENDPOINT_ANY
        || spec->version != MICROS_DEVICE_CONTROL_VERSION
        || spec->reserved != 0U
        || spec->window_count > MICROS_DEVICE_POLICY_MAX_WINDOWS
        || spec->max_dma_pages > MICROS_DEVICE_MAX_DMA_PAGES_PER_ENDPOINT
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    for (uint32_t i = 0U; i < spec->window_count; ++i) {
        const struct micros_device_mmio_window *w = &spec->windows[i];

        if (
            w->reserved != 0U
            || !range_is_valid_mmio_pages(w->physical_base, w->length)
            || !quiesce_rule_is_valid(w->quiesce_offset, w->length)
            || !range_matches_registered_slot(state, w->physical_base, w->length)
        ) {
            return MICROS_SYSCALL_ABI_RANGE;
        }
        for (uint32_t j = 0U; j < i; ++j) {
            if (ranges_overlap(
                w->physical_base, w->length,
                spec->windows[j].physical_base, spec->windows[j].length
            )) {
                return MICROS_SYSCALL_ABI_ARGUMENT;
            }
        }
    }

    rec = find_policy_mut(state, target_endpoint);
    if (spec->window_count == 0U && spec->max_dma_pages == 0U) {
        /* Complete revocation: quiesce/unmap all MMIO first, then release all DMA pins. */
        for (size_t i = 0U; i < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++i) {
            if (state->mmio[i].active && state->mmio[i].endpoint == target_endpoint) {
                teardown_one_mmio_binding(state, i, detach_ops);
            }
        }
        for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY; ++i) {
            if (state->dma_pins[i].active && state->dma_pins[i].endpoint == target_endpoint) {
                zero_bytes(&state->dma_pins[i], sizeof(state->dma_pins[i]));
                if (state->active_dma_pin_count != 0U) {
                    --state->active_dma_pin_count;
                }
            }
        }
        if (rec != NULL) {
            zero_bytes(rec, sizeof(*rec));
            if (state->active_policy_count != 0U) {
                --state->active_policy_count;
            }
        }
        return MICROS_SYSCALL_ABI_OK;
    }

    if (spec->max_dma_pages != 0U
        && endpoint_dma_pinned_count(state, target_endpoint) > spec->max_dma_pages) {
        return MICROS_SYSCALL_ABI_STATE;
    }

    if (rec == NULL) {
        for (size_t i = 0U; i < MICROS_DEVICE_POLICY_CAPACITY; ++i) {
            if (!state->policies[i].active) {
                rec = &state->policies[i];
                break;
            }
        }
        if (rec == NULL) {
            return MICROS_SYSCALL_ABI_CAPACITY;
        }
        rec->active = true;
        rec->endpoint = target_endpoint;
        ++state->active_policy_count;
    }

    /* Revoke any currently mapped MMIO windows no longer permitted by the updated policy.
     * If max_dma_pages is reduced to 0, quiesce/unmap ALL MMIO first so DMA halts before unpin. */
    for (size_t i = 0U; i < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++i) {
        if (
            state->mmio[i].active
            && state->mmio[i].endpoint == target_endpoint
            && (spec->max_dma_pages == 0U
                || !mmio_binding_is_still_allowed_by_policy(&state->mmio[i], spec))
        ) {
            teardown_one_mmio_binding(state, i, detach_ops);
        }
    }
    if (spec->max_dma_pages == 0U) {
        for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY; ++i) {
            if (state->dma_pins[i].active && state->dma_pins[i].endpoint == target_endpoint) {
                zero_bytes(&state->dma_pins[i], sizeof(state->dma_pins[i]));
                if (state->active_dma_pin_count != 0U) {
                    --state->active_dma_pin_count;
                }
            }
        }
    }

    rec->window_count = spec->window_count;
    rec->max_dma_pages = spec->max_dma_pages;
    zero_bytes(rec->windows, sizeof(rec->windows));
    for (uint32_t i = 0U; i < spec->window_count; ++i) {
        rec->windows[i] = spec->windows[i];
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_device_core_query_policy(
    const struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    micros_endpoint_t caller_endpoint,
    struct micros_device_policy_spec *spec_out
)
{
    const struct micros_device_policy_record *rec;

    if (state == NULL || profile == NULL || spec_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    rec = find_policy_const(state, caller_endpoint);
    if (rec != NULL) {
        zero_bytes(spec_out, sizeof(*spec_out));
        spec_out->version = MICROS_DEVICE_CONTROL_VERSION;
        spec_out->window_count = rec->window_count;
        spec_out->max_dma_pages = rec->max_dma_pages;
        for (uint32_t i = 0U; i < rec->window_count; ++i) {
            spec_out->windows[i] = rec->windows[i];
        }
        return MICROS_SYSCALL_ABI_OK;
    }
    if (profile_has_static_device_control(profile)) {
        zero_bytes(spec_out, sizeof(*spec_out));
        spec_out->version = MICROS_DEVICE_CONTROL_VERSION;
        spec_out->max_dma_pages = MICROS_DEVICE_MAX_DMA_PAGES_PER_ENDPOINT;
        spec_out->window_count = state->slot_count <= MICROS_DEVICE_POLICY_MAX_WINDOWS
            ? state->slot_count
            : (uint32_t)MICROS_DEVICE_POLICY_MAX_WINDOWS;
        for (uint32_t i = 0U; i < spec_out->window_count; ++i) {
            spec_out->windows[i] = (struct micros_device_mmio_window){
                .physical_base = state->slots[i].physical_base,
                .length = state->slots[i].length,
                .quiesce_offset = MICROS_DEVICE_QUIESCE_NONE,
                .quiesce_value = 0U,
                .irq_source = state->slots[i].irq_source,
                .reserved = 0U,
            };
        }
        return MICROS_SYSCALL_ABI_OK;
    }
    return MICROS_SYSCALL_ABI_UNAUTHORIZED;
}

enum micros_syscall_abi_result micros_device_core_prepare_mmio_map(
    const struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    const struct micros_device_mmio_map_request *req,
    size_t *binding_slot_out,
    uint64_t *virtual_base_out
)
{
    bool static_auth;
    const struct micros_device_policy_record *pol;
    size_t free_slot = MICROS_DEVICE_MMIO_BINDING_CAPACITY;
    uint64_t candidate_va;

    if (
        state == NULL
        || profile == NULL
        || req == NULL
        || binding_slot_out == NULL
        || virtual_base_out == NULL
        || req->version != MICROS_DEVICE_CONTROL_VERSION
        || req->reserved != 0U
        || !range_is_valid_mmio_pages(req->physical_base, req->length)
        || !quiesce_rule_is_valid(req->quiesce_offset, req->length)
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }

    static_auth = profile_has_static_device_control(profile);
    pol = find_policy_const(state, endpoint);
    if (!static_auth && pol == NULL) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }

    if (static_auth) {
        if (!range_matches_registered_slot(state, req->physical_base, req->length)) {
            return MICROS_SYSCALL_ABI_RANGE;
        }
    } else {
        bool matched = false;

        for (uint32_t i = 0U; i < pol->window_count; ++i) {
            const struct micros_device_mmio_window *w = &pol->windows[i];

            if (!range_is_within(req->physical_base, req->length, w->physical_base, w->length)) {
                continue;
            }
            if (
                w->quiesce_offset != MICROS_DEVICE_QUIESCE_NONE
                && (req->quiesce_offset == MICROS_DEVICE_QUIESCE_NONE
                    || req->physical_base + (uint64_t)req->quiesce_offset
                        != w->physical_base + (uint64_t)w->quiesce_offset
                    || req->quiesce_value != w->quiesce_value)
            ) {
                return MICROS_SYSCALL_ABI_UNAUTHORIZED;
            }
            matched = true;
            break;
        }
        if (!matched) {
            return MICROS_SYSCALL_ABI_UNAUTHORIZED;
        }
    }

    /* Enforce strictly exclusive physical MMIO ownership across all endpoints. */
    for (size_t i = 0U; i < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++i) {
        if (!state->mmio[i].active) {
            if (free_slot == MICROS_DEVICE_MMIO_BINDING_CAPACITY) {
                free_slot = i;
            }
            continue;
        }
        if (ranges_overlap(
            req->physical_base, req->length,
            state->mmio[i].physical_base, state->mmio[i].length
        )) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    if (free_slot == MICROS_DEVICE_MMIO_BINDING_CAPACITY) {
        return MICROS_SYSCALL_ABI_CAPACITY;
    }

    /* Deterministic first-fit VA inside [MICROS_DEVICE_MMIO_VA_BASE, MICROS_DEVICE_MMIO_VA_END). */
    candidate_va = MICROS_DEVICE_MMIO_VA_BASE;
    while (candidate_va <= MICROS_DEVICE_MMIO_VA_END - req->length) {
        bool clash = false;
        uint64_t next_va = candidate_va + MICROS_SV39_PAGE_SIZE;

        for (size_t i = 0U; i < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++i) {
            if (
                state->mmio[i].active
                && state->mmio[i].process.slot == process.slot
                && state->mmio[i].process.generation == process.generation
                && ranges_overlap(
                    candidate_va, req->length,
                    state->mmio[i].virtual_base, state->mmio[i].length
                )
            ) {
                clash = true;
                next_va = state->mmio[i].virtual_base + state->mmio[i].length;
                break;
            }
        }
        if (!clash) {
            *binding_slot_out = free_slot;
            *virtual_base_out = candidate_va;
            return MICROS_SYSCALL_ABI_OK;
        }
        if (next_va <= candidate_va) {
            break;
        }
        candidate_va = next_va;
    }
    return MICROS_SYSCALL_ABI_CAPACITY;
}

void micros_device_core_commit_mmio_map(
    struct micros_device_core_state *state,
    size_t binding_slot,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    const struct micros_device_mmio_map_request *req
)
{
    if (state == NULL || req == NULL || binding_slot >= MICROS_DEVICE_MMIO_BINDING_CAPACITY) {
        return;
    }
    state->mmio[binding_slot] = (struct micros_device_mmio_binding){
        .active = true,
        .process = process,
        .endpoint = endpoint,
        .virtual_base = virtual_base,
        .physical_base = req->physical_base,
        .length = req->length,
        .quiesce_offset = req->quiesce_offset,
        .quiesce_value = req->quiesce_value,
    };
    ++state->active_mmio_count;
}

void micros_device_core_abort_mmio_map(
    struct micros_device_core_state *state,
    size_t binding_slot
)
{
    if (
        state == NULL
        || binding_slot >= MICROS_DEVICE_MMIO_BINDING_CAPACITY
        || !state->mmio[binding_slot].active
    ) {
        return;
    }
    zero_bytes(&state->mmio[binding_slot], sizeof(state->mmio[binding_slot]));
    if (state->active_mmio_count != 0U) {
        --state->active_mmio_count;
    }
}

enum micros_syscall_abi_result micros_device_core_unmap_mmio(
    struct micros_device_core_state *state,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    const struct micros_device_detach_ops *detach_ops
)
{
    if (state == NULL || (virtual_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    for (size_t i = 0U; i < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++i) {
        if (
            state->mmio[i].active
            && state->mmio[i].endpoint == endpoint
            && state->mmio[i].process.slot == process.slot
            && state->mmio[i].process.generation == process.generation
            && state->mmio[i].virtual_base == virtual_base
        ) {
            teardown_one_mmio_binding(state, i, detach_ops);
            return MICROS_SYSCALL_ABI_OK;
        }
    }
    return MICROS_SYSCALL_ABI_STATE;
}

enum micros_syscall_abi_result micros_device_core_dma_pin_batch(
    struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    size_t page_count,
    const uint64_t *physical_addresses
)
{
    uint32_t limit;
    uint32_t owned;
    size_t slots[MICROS_DEVICE_DMA_PIN_BATCH_MAX];
    size_t found = 0U;

    if (
        state == NULL
        || profile == NULL
        || physical_addresses == NULL
        || page_count == 0U
        || page_count > MICROS_DEVICE_DMA_PIN_BATCH_MAX
        || (virtual_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
        || virtual_base > UINT64_MAX - (uint64_t)page_count * MICROS_SV39_PAGE_SIZE
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    limit = endpoint_dma_limit(state, profile, endpoint);
    if (limit == 0U) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    owned = endpoint_dma_pinned_count(state, endpoint);
    if (page_count > (size_t)limit || owned > limit - (uint32_t)page_count) {
        return MICROS_SYSCALL_ABI_CAPACITY;
    }

    for (size_t p = 0U; p < page_count; ++p) {
        uint64_t va = virtual_base + (uint64_t)p * MICROS_SV39_PAGE_SIZE;
        uint64_t pa = physical_addresses[p];

        if (pa == 0U || (pa & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        /* Reject duplicate pin of the same VA or PA for this process. */
        for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY; ++i) {
            if (
                state->dma_pins[i].active
                && state->dma_pins[i].process.slot == process.slot
                && state->dma_pins[i].process.generation == process.generation
                && state->dma_pins[i].virtual_address == va
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        }
    }

    for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY && found < page_count; ++i) {
        if (!state->dma_pins[i].active) {
            slots[found++] = i;
        }
    }
    if (found < page_count) {
        return MICROS_SYSCALL_ABI_CAPACITY;
    }

    for (size_t p = 0U; p < page_count; ++p) {
        state->dma_pins[slots[p]] = (struct micros_device_dma_pin){
            .active = true,
            .process = process,
            .endpoint = endpoint,
            .virtual_address = virtual_base + (uint64_t)p * MICROS_SV39_PAGE_SIZE,
            .physical_address = physical_addresses[p],
        };
    }
    state->active_dma_pin_count += (uint32_t)page_count;
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_device_core_dma_unpin_batch(
    struct micros_device_core_state *state,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    size_t page_count
)
{
    size_t slots[MICROS_DEVICE_DMA_PIN_BATCH_MAX];

    if (
        state == NULL
        || page_count == 0U
        || page_count > MICROS_DEVICE_DMA_PIN_BATCH_MAX
        || (virtual_base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    for (size_t p = 0U; p < page_count; ++p) {
        uint64_t va = virtual_base + (uint64_t)p * MICROS_SV39_PAGE_SIZE;
        size_t match = MICROS_DEVICE_DMA_PIN_CAPACITY;

        for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY; ++i) {
            if (
                state->dma_pins[i].active
                && state->dma_pins[i].endpoint == endpoint
                && state->dma_pins[i].process.slot == process.slot
                && state->dma_pins[i].process.generation == process.generation
                && state->dma_pins[i].virtual_address == va
            ) {
                match = i;
                break;
            }
        }
        if (match == MICROS_DEVICE_DMA_PIN_CAPACITY) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        slots[p] = match;
    }
    for (size_t p = 0U; p < page_count; ++p) {
        zero_bytes(&state->dma_pins[slots[p]], sizeof(state->dma_pins[slots[p]]));
        if (state->active_dma_pin_count != 0U) {
            --state->active_dma_pin_count;
        }
    }
    return MICROS_SYSCALL_ABI_OK;
}

void micros_device_core_detach_endpoint(
    struct micros_device_core_state *state,
    micros_endpoint_t endpoint,
    const struct micros_device_detach_ops *detach_ops
)
{
    struct micros_device_policy_record *rec;

    if (state == NULL || endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return;
    }
    /* Strict teardown order (ADR-0265):
     * 1. Quiesce hardware MMIO + unmap MMIO PTEs + flush TLB.
     * 2. Release DMA pins (only after DMA hardware is halted).
     * 3. Remove dynamic endpoint policy. */
    for (size_t i = 0U; i < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++i) {
        if (state->mmio[i].active && state->mmio[i].endpoint == endpoint) {
            teardown_one_mmio_binding(state, i, detach_ops);
        }
    }
    for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY; ++i) {
        if (state->dma_pins[i].active && state->dma_pins[i].endpoint == endpoint) {
            zero_bytes(&state->dma_pins[i], sizeof(state->dma_pins[i]));
            if (state->active_dma_pin_count != 0U) {
                --state->active_dma_pin_count;
            }
        }
    }
    rec = find_policy_mut(state, endpoint);
    if (rec != NULL) {
        zero_bytes(rec, sizeof(*rec));
        if (state->active_policy_count != 0U) {
            --state->active_policy_count;
        }
    }
}

bool micros_device_core_classify_mmio_leaf(
    const struct micros_device_core_state *state,
    struct micros_process_handle process,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
)
{
    const uint32_t expected_perms =
        MICROS_SV39_PERMISSION_READ
        | MICROS_SV39_PERMISSION_WRITE
        | MICROS_SV39_PERMISSION_USER;

    if (
        state == NULL
        || state->active_mmio_count == 0U
        || virtual_address < MICROS_DEVICE_MMIO_VA_BASE
        || virtual_address >= MICROS_DEVICE_MMIO_VA_END
        || permissions != expected_perms
    ) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_DEVICE_MMIO_BINDING_CAPACITY; ++i) {
        const struct micros_device_mmio_binding *b = &state->mmio[i];

        if (
            b->active
            && b->process.slot == process.slot
            && b->process.generation == process.generation
            && virtual_address >= b->virtual_base
            && virtual_address < b->virtual_base + b->length
        ) {
            uint64_t offset = virtual_address - b->virtual_base;

            return physical_address == b->physical_base + offset;
        }
    }
    return false;
}

bool micros_device_core_page_is_dma_pinned(
    const struct micros_device_core_state *state,
    struct micros_process_handle process,
    uint64_t virtual_address
)
{
    if (state == NULL || state->active_dma_pin_count == 0U) {
        return false;
    }
    for (size_t i = 0U; i < MICROS_DEVICE_DMA_PIN_CAPACITY; ++i) {
        const struct micros_device_dma_pin *pin = &state->dma_pins[i];

        if (
            pin->active
            && pin->process.slot == process.slot
            && pin->process.generation == process.generation
            && pin->virtual_address == virtual_address
        ) {
            return true;
        }
    }
    return false;
}
