#include "kernel/platform/plic_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MICROS_PLIC_CONTROLLER_MAGIC UINT64_C(0x504c49434354524c)
#define MICROS_PLIC_TTY_ENABLE_PLAN_MAGIC \
    UINT64_C(0x504c494354545950)

static uint32_t resolve_tty_source(const struct micros_plic_registers *registers)
{
    return registers->tty_source != 0U
        ? registers->tty_source
        : (uint32_t)MICROS_TTY_UART_IRQ_SOURCE;
}

static uint32_t resolve_source_count(const struct micros_plic_registers *registers)
{
    return registers->source_count != 0U
        ? registers->source_count
        : (uint32_t)MICROS_PLIC_SOURCE_MAX;
}

static uint32_t resolve_context_count(const struct micros_plic_registers *registers)
{
    return registers->context_count != 0U ? registers->context_count : 1U;
}

static uint32_t words_for_source_count(uint32_t source_count)
{
    return (source_count / 32U) + 1U;
}

static bool source_is_valid(
    const struct micros_plic_controller *controller,
    uint32_t source
)
{
    return controller != NULL && source >= 1U && source <= controller->source_count;
}

static bool mask_test(const uint32_t masks[MICROS_PLIC_ENABLE_WORDS], uint32_t source)
{
    return (masks[source / 32U] & (UINT32_C(1) << (source % 32U))) != 0U;
}

static void mask_set(uint32_t masks[MICROS_PLIC_ENABLE_WORDS], uint32_t source)
{
    masks[source / 32U] |= UINT32_C(1) << (source % 32U);
}

static void mask_clear(uint32_t masks[MICROS_PLIC_ENABLE_WORDS], uint32_t source)
{
    masks[source / 32U] &= ~(UINT32_C(1) << (source % 32U));
}

static bool masks_any_nonzero(
    const uint32_t masks[MICROS_PLIC_ENABLE_WORDS],
    uint32_t word_count
)
{
    for (uint32_t w = 0; w < word_count; ++w) {
        if (masks[w] != 0U) {
            return true;
        }
    }
    return false;
}

static bool address_in_span(uintptr_t base, uintptr_t span, uintptr_t address)
{
    return address >= base && (address - base) < span;
}

static bool spans_overlap(uintptr_t a_base, uintptr_t a_span, uintptr_t b_base, uintptr_t b_span)
{
    return address_in_span(a_base, a_span, b_base)
        || address_in_span(b_base, b_span, a_base);
}

static bool context_registers_valid(
    const struct micros_plic_context_registers *ctx,
    uintptr_t priority,
    const volatile uint32_t *priority_base,
    uintptr_t prio_span,
    uintptr_t enable_span
)
{
    uintptr_t enable;
    uintptr_t threshold;
    uintptr_t claim_complete;

    if (
        ctx == NULL
        || ctx->enable == NULL
        || ctx->threshold == NULL
        || ctx->claim_complete == NULL
    ) {
        return false;
    }
    enable = (uintptr_t)ctx->enable;
    threshold = (uintptr_t)ctx->threshold;
    claim_complete = (uintptr_t)ctx->claim_complete;
    if (
        ((enable | threshold | claim_complete) & (sizeof(uint32_t) - 1U)) != 0U
        || address_in_span(enable, enable_span, priority)
        || priority == threshold
        || priority == claim_complete
        || address_in_span(enable, enable_span, threshold)
        || address_in_span(enable, enable_span, claim_complete)
        || threshold == claim_complete
    ) {
        return false;
    }
    if (priority_base != NULL) {
        uintptr_t pbase = (uintptr_t)priority_base;

        if (
            spans_overlap(pbase, prio_span, enable, enable_span)
            || address_in_span(pbase, prio_span, threshold)
            || address_in_span(pbase, prio_span, claim_complete)
        ) {
            return false;
        }
    }
    return true;
}

static bool contexts_disjoint(
    const struct micros_plic_context_registers *a,
    const struct micros_plic_context_registers *b,
    uintptr_t enable_span
)
{
    uintptr_t a_en = (uintptr_t)a->enable;
    uintptr_t a_th = (uintptr_t)a->threshold;
    uintptr_t a_cc = (uintptr_t)a->claim_complete;
    uintptr_t b_en = (uintptr_t)b->enable;
    uintptr_t b_th = (uintptr_t)b->threshold;
    uintptr_t b_cc = (uintptr_t)b->claim_complete;

    if (a->hart_id == b->hart_id || a->context_id == b->context_id) {
        return false;
    }
    if (
        spans_overlap(a_en, enable_span, b_en, enable_span)
        || address_in_span(a_en, enable_span, b_th)
        || address_in_span(a_en, enable_span, b_cc)
        || address_in_span(b_en, enable_span, a_th)
        || address_in_span(b_en, enable_span, a_cc)
        || a_th == b_th
        || a_th == b_cc
        || a_cc == b_th
        || a_cc == b_cc
    ) {
        return false;
    }
    return true;
}

static bool registers_are_valid(
    const struct micros_plic_registers *registers
)
{
    uintptr_t priority;
    uint32_t tty_source;
    uint32_t source_count;
    uint32_t context_count;
    uint32_t enable_words;
    uintptr_t enable_span;
    uintptr_t prio_span;
    struct micros_plic_context_registers primary;

    if (
        registers == NULL
        || registers->priority == NULL
        || registers->enable == NULL
        || registers->threshold == NULL
        || registers->claim_complete == NULL
    ) {
        return false;
    }
    tty_source = resolve_tty_source(registers);
    source_count = resolve_source_count(registers);
    context_count = resolve_context_count(registers);
    if (
        source_count == 0U
        || source_count > MICROS_PLIC_MAX_SOURCES
        || tty_source == 0U
        || tty_source > source_count
        || context_count == 0U
        || context_count > MICROS_PLIC_MAX_CONTEXTS
    ) {
        return false;
    }
    enable_words = words_for_source_count(source_count);
    enable_span = (uintptr_t)enable_words * sizeof(uint32_t);
    prio_span = (uintptr_t)(source_count + 1U) * sizeof(uint32_t);
    priority = (uintptr_t)registers->priority;
    if ((priority & (sizeof(uint32_t) - 1U)) != 0U) {
        return false;
    }
    if (registers->priority_base != NULL) {
        uintptr_t pbase = (uintptr_t)registers->priority_base;

        if (
            (pbase & (sizeof(uint32_t) - 1U)) != 0U
            || priority != pbase + (uintptr_t)tty_source * sizeof(uint32_t)
        ) {
            return false;
        }
    }
    primary.hart_id = registers->boot_hart_id;
    primary.context_id = registers->boot_context_id;
    primary.reserved = 0U;
    primary.enable = registers->enable;
    primary.threshold = registers->threshold;
    primary.claim_complete = registers->claim_complete;
    if (
        !context_registers_valid(
            &primary,
            priority,
            registers->priority_base,
            prio_span,
            enable_span
        )
    ) {
        return false;
    }
    if (context_count > 1U) {
        if (registers->contexts == NULL) {
            return false;
        }
        if (
            registers->contexts[0].enable != registers->enable
            || registers->contexts[0].threshold != registers->threshold
            || registers->contexts[0].claim_complete != registers->claim_complete
        ) {
            return false;
        }
        for (uint32_t c = 0U; c < context_count; ++c) {
            if (
                !context_registers_valid(
                    &registers->contexts[c],
                    priority,
                    registers->priority_base,
                    prio_span,
                    enable_span
                )
            ) {
                return false;
            }
            for (uint32_t prev = 0U; prev < c; ++prev) {
                if (
                    !contexts_disjoint(
                        &registers->contexts[prev],
                        &registers->contexts[c],
                        enable_span
                    )
                ) {
                    return false;
                }
            }
        }
    } else if (registers->contexts != NULL) {
        if (
            registers->contexts[0].enable != registers->enable
            || registers->contexts[0].threshold != registers->threshold
            || registers->contexts[0].claim_complete != registers->claim_complete
        ) {
            return false;
        }
    }
    return true;
}

static bool controller_shape_is_valid(
    const struct micros_plic_controller *controller
)
{
    return (
        controller != NULL
        && controller->magic == MICROS_PLIC_CONTROLLER_MAGIC
        && controller->registers.contexts == controller->contexts
        && registers_are_valid(&controller->registers)
        && controller->tty_source == resolve_tty_source(&controller->registers)
        && controller->source_count == resolve_source_count(&controller->registers)
        && controller->context_count == resolve_context_count(&controller->registers)
        && controller->enable_word_count
            == words_for_source_count(controller->source_count)
    );
}

static void write_context_enable_word(
    struct micros_plic_controller *controller,
    uint32_t context_index,
    uint32_t word_index
)
{
    controller->contexts[context_index].enable[word_index] =
        controller->context_enabled_mask[context_index][word_index];
}

static void copy_context_registers(
    struct micros_plic_context_registers *dst,
    const struct micros_plic_context_registers *src
)
{
    dst->hart_id = src->hart_id;
    dst->context_id = src->context_id;
    dst->reserved = src->reserved;
    dst->enable = src->enable;
    dst->threshold = src->threshold;
    dst->claim_complete = src->claim_complete;
}

static void zero_context_registers(struct micros_plic_context_registers *dst)
{
    dst->hart_id = 0U;
    dst->context_id = 0U;
    dst->reserved = 0U;
    dst->enable = NULL;
    dst->threshold = NULL;
    dst->claim_complete = NULL;
}

static void copy_plic_registers(
    struct micros_plic_registers *dst,
    const struct micros_plic_registers *src
)
{
    dst->priority = src->priority;
    dst->priority_base = src->priority_base;
    dst->enable = src->enable;
    dst->threshold = src->threshold;
    dst->claim_complete = src->claim_complete;
    dst->tty_source = src->tty_source;
    dst->source_count = src->source_count;
    dst->context_count = src->context_count;
    dst->boot_context_id = src->boot_context_id;
    dst->boot_hart_id = src->boot_hart_id;
    dst->contexts = src->contexts;
}

enum micros_plic_error micros_plic_controller_initialize(
    struct micros_plic_controller *controller,
    const struct micros_plic_registers *registers
)
{
    uint32_t tty_source;
    uint32_t source_count;
    uint32_t context_count;
    uint32_t enable_words;

    if (controller == NULL || !registers_are_valid(registers)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    tty_source = resolve_tty_source(registers);
    source_count = resolve_source_count(registers);
    context_count = resolve_context_count(registers);
    enable_words = words_for_source_count(source_count);

    controller->magic = MICROS_PLIC_CONTROLLER_MAGIC;
    controller->phase = MICROS_PLIC_DISABLED;
    controller->tty_source = tty_source;
    controller->source_count = source_count;
    controller->enable_word_count = enable_words;
    controller->context_count = context_count;
    for (uint32_t w = 0U; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
        controller->dynamic_priority_mask[w] = 0U;
        controller->dynamic_enabled_mask[w] = 0U;
    }
    for (uint32_t c = 0U; c < MICROS_PLIC_MAX_CONTEXTS; ++c) {
        controller->context_claimed_count[c] = 0U;
        zero_context_registers(&controller->contexts[c]);
        for (uint32_t w = 0U; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
            controller->context_enabled_mask[c][w] = 0U;
        }
    }
    for (uint32_t s = 0U; s <= MICROS_PLIC_MAX_SOURCES; ++s) {
        controller->source_target_context[s] = 0U;
        controller->source_claimed_context[s] = MICROS_PLIC_CONTEXT_NONE;
    }

    if (registers->contexts != NULL) {
        for (uint32_t c = 0U; c < context_count; ++c) {
            copy_context_registers(&controller->contexts[c], &registers->contexts[c]);
        }
    } else {
        controller->contexts[0].hart_id = registers->boot_hart_id;
        controller->contexts[0].context_id = registers->boot_context_id;
        controller->contexts[0].reserved = 0U;
        controller->contexts[0].enable = registers->enable;
        controller->contexts[0].threshold = registers->threshold;
        controller->contexts[0].claim_complete = registers->claim_complete;
    }
    copy_plic_registers(&controller->registers, registers);
    controller->registers.context_count = context_count;
    controller->registers.boot_hart_id = controller->contexts[0].hart_id;
    controller->registers.boot_context_id = controller->contexts[0].context_id;
    controller->registers.contexts = controller->contexts;

    for (uint32_t c = 0U; c < context_count; ++c) {
        for (uint32_t w = 0U; w < enable_words; ++w) {
            controller->contexts[c].enable[w] = 0U;
        }
        *controller->contexts[c].threshold = 0U;
    }
    if (controller->registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= source_count; ++source) {
            controller->registers.priority_base[source] = 0U;
        }
    } else {
        *controller->registers.priority = 0U;
    }
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_validate(
    const struct micros_plic_controller *controller
)
{
    uint32_t expected_tty_priority;

    if (!controller_shape_is_valid(controller)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if ((controller->dynamic_priority_mask[0] & UINT32_C(1)) != 0U) {
        return MICROS_PLIC_ERROR_INVARIANT;
    }
    for (uint32_t c = 0U; c < controller->context_count; ++c) {
        if ((controller->context_enabled_mask[c][0] & UINT32_C(1)) != 0U) {
            return MICROS_PLIC_ERROR_INVARIANT;
        }
    }
    for (uint32_t w = 0U; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
        if (w >= controller->enable_word_count) {
            if (
                controller->dynamic_priority_mask[w] != 0U
                || controller->dynamic_enabled_mask[w] != 0U
            ) {
                return MICROS_PLIC_ERROR_INVARIANT;
            }
            for (uint32_t c = 0U; c < controller->context_count; ++c) {
                if (controller->context_enabled_mask[c][w] != 0U) {
                    return MICROS_PLIC_ERROR_INVARIANT;
                }
            }
            continue;
        }
        if (
            (controller->dynamic_enabled_mask[w]
                & ~controller->dynamic_priority_mask[w]) != 0U
        ) {
            return MICROS_PLIC_ERROR_INVARIANT;
        }
        if (w + 1U == controller->enable_word_count) {
            uint32_t max_bit = controller->source_count % 32U;

            if (max_bit < 31U) {
                uint32_t unused_mask = ~((UINT32_C(1) << (max_bit + 1U)) - 1U);

                if (
                    (controller->dynamic_priority_mask[w] & unused_mask) != 0U
                    || (controller->dynamic_enabled_mask[w] & unused_mask) != 0U
                ) {
                    return MICROS_PLIC_ERROR_INVARIANT;
                }
                for (uint32_t c = 0U; c < controller->context_count; ++c) {
                    if ((controller->context_enabled_mask[c][w] & unused_mask) != 0U) {
                        return MICROS_PLIC_ERROR_INVARIANT;
                    }
                }
            }
        }
    }
    if (
        controller->registers.priority_base == NULL
        && masks_any_nonzero(
            controller->dynamic_priority_mask,
            controller->enable_word_count
        )
    ) {
        return MICROS_PLIC_ERROR_INVARIANT;
    }
    switch (controller->phase) {
    case MICROS_PLIC_DISABLED:
        expected_tty_priority =
            mask_test(controller->dynamic_priority_mask, controller->tty_source)
                ? 1U
                : 0U;
        break;
    case MICROS_PLIC_PREPARED:
    case MICROS_PLIC_ENABLED:
        if (mask_test(controller->dynamic_priority_mask, controller->tty_source)) {
            return MICROS_PLIC_ERROR_INVARIANT;
        }
        expected_tty_priority = 1U;
        break;
    case MICROS_PLIC_UNINITIALIZED:
    default:
        return MICROS_PLIC_ERROR_INVARIANT;
    }
    if (*controller->registers.priority != expected_tty_priority) {
        return MICROS_PLIC_ERROR_INVARIANT;
    }
    for (uint32_t c = 0U; c < controller->context_count; ++c) {
        if (*controller->contexts[c].threshold != 0U) {
            return MICROS_PLIC_ERROR_INVARIANT;
        }
        for (uint32_t w = 0U; w < controller->enable_word_count; ++w) {
            if (controller->contexts[c].enable[w] != controller->context_enabled_mask[c][w]) {
                return MICROS_PLIC_ERROR_INVARIANT;
            }
        }
    }
    for (uint32_t source = 1U; source <= controller->source_count; ++source) {
        uint32_t tctx = controller->source_target_context[source];
        uint32_t cctx = controller->source_claimed_context[source];
        bool should_enable;

        if (
            tctx >= controller->context_count
            || (cctx != MICROS_PLIC_CONTEXT_NONE && cctx >= controller->context_count)
        ) {
            return MICROS_PLIC_ERROR_INVARIANT;
        }
        should_enable =
            (source == controller->tty_source && controller->phase == MICROS_PLIC_ENABLED)
            || mask_test(controller->dynamic_enabled_mask, source);
        for (uint32_t c = 0U; c < controller->context_count; ++c) {
            bool is_set = mask_test(controller->context_enabled_mask[c], source);
            bool expected = should_enable && (c == tctx);

            if (is_set != expected) {
                return MICROS_PLIC_ERROR_INVARIANT;
            }
        }
        if (controller->registers.priority_base != NULL && source != controller->tty_source) {
            uint32_t expected_priority =
                mask_test(controller->dynamic_priority_mask, source) ? 1U : 0U;

            if (controller->registers.priority_base[source] != expected_priority) {
                return MICROS_PLIC_ERROR_INVARIANT;
            }
        }
    }
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_prepare_tty(
    struct micros_plic_controller *controller
)
{
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        controller->phase != MICROS_PLIC_DISABLED
        || mask_test(controller->dynamic_priority_mask, controller->tty_source)
    ) {
        return MICROS_PLIC_ERROR_STATE;
    }

    *controller->registers.priority = 1U;
    *controller->contexts[controller->source_target_context[controller->tty_source]].threshold = 0U;
    controller->phase = MICROS_PLIC_PREPARED;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_prepare_tty_enable(
    const struct micros_plic_controller *controller,
    struct micros_plic_tty_enable_plan *plan
)
{
    struct micros_plic_tty_enable_plan candidate;

    if (plan == NULL) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        controller->phase != MICROS_PLIC_DISABLED
        || mask_test(controller->dynamic_priority_mask, controller->tty_source)
    ) {
        return MICROS_PLIC_ERROR_STATE;
    }
    candidate.validation_magic = MICROS_PLIC_TTY_ENABLE_PLAN_MAGIC;
    *plan = candidate;
    return MICROS_PLIC_OK;
}

void micros_plic_controller_commit_tty_prepare_prevalidated(
    struct micros_plic_controller *controller,
    const struct micros_plic_tty_enable_plan *plan
)
{
    (void)plan;
    *controller->registers.priority = 1U;
    *controller->contexts[controller->source_target_context[controller->tty_source]].threshold = 0U;
    controller->phase = MICROS_PLIC_PREPARED;
}

void micros_plic_controller_commit_tty_enable_prevalidated(
    struct micros_plic_controller *controller,
    struct micros_plic_tty_enable_plan *plan
)
{
    uint32_t tty_ctx = controller->source_target_context[controller->tty_source];

    controller->phase = MICROS_PLIC_ENABLED;
    mask_set(controller->context_enabled_mask[tty_ctx], controller->tty_source);
    write_context_enable_word(controller, tty_ctx, controller->tty_source / 32U);
    plan->validation_magic = 0U;
}

enum micros_plic_error micros_plic_controller_enable_tty(
    struct micros_plic_controller *controller
)
{
    uint32_t tty_ctx;

    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (controller->phase != MICROS_PLIC_PREPARED) {
        return MICROS_PLIC_ERROR_STATE;
    }

    tty_ctx = controller->source_target_context[controller->tty_source];
    controller->phase = MICROS_PLIC_ENABLED;
    mask_set(controller->context_enabled_mask[tty_ctx], controller->tty_source);
    write_context_enable_word(controller, tty_ctx, controller->tty_source / 32U);
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_disable_tty(
    struct micros_plic_controller *controller
)
{
    uint32_t tty_ctx;

    if (!controller_shape_is_valid(controller)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }

    tty_ctx = controller->source_target_context[controller->tty_source];
    if (tty_ctx >= controller->context_count) {
        tty_ctx = 0U;
        controller->source_target_context[controller->tty_source] = 0U;
    }
    controller->phase = MICROS_PLIC_DISABLED;
    if (!mask_test(controller->dynamic_enabled_mask, controller->tty_source)) {
        mask_clear(controller->context_enabled_mask[tty_ctx], controller->tty_source);
    }
    write_context_enable_word(controller, tty_ctx, controller->tty_source / 32U);
    if (!mask_test(controller->dynamic_priority_mask, controller->tty_source)) {
        *controller->registers.priority = 0U;
    }
    *controller->contexts[tty_ctx].threshold = 0U;
    controller->source_claimed_context[controller->tty_source] = MICROS_PLIC_CONTEXT_NONE;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_panic_disable(
    struct micros_plic_controller *controller
)
{
    if (!controller_shape_is_valid(controller)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }

    controller->phase = MICROS_PLIC_DISABLED;
    for (uint32_t w = 0U; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
        controller->dynamic_enabled_mask[w] = 0U;
        controller->dynamic_priority_mask[w] = 0U;
    }
    for (uint32_t c = 0U; c < controller->context_count; ++c) {
        for (uint32_t w = 0U; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
            controller->context_enabled_mask[c][w] = 0U;
        }
        for (uint32_t w = 0U; w < controller->enable_word_count; ++w) {
            controller->contexts[c].enable[w] = 0U;
        }
        *controller->contexts[c].threshold = 0U;
    }
    for (uint32_t s = 0U; s <= controller->source_count; ++s) {
        controller->source_claimed_context[s] = MICROS_PLIC_CONTEXT_NONE;
    }
    if (controller->registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= controller->source_count; ++source) {
            controller->registers.priority_base[source] = 0U;
        }
    } else {
        *controller->registers.priority = 0U;
    }
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_configure_source(
    struct micros_plic_controller *controller,
    uint32_t source,
    bool enable
)
{
    uint32_t tctx;

    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!source_is_valid(controller, source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (controller->registers.priority_base == NULL) {
        return MICROS_PLIC_ERROR_STATE;
    }
    if (source == controller->tty_source && controller->phase != MICROS_PLIC_DISABLED) {
        return MICROS_PLIC_ERROR_STATE;
    }
    tctx = controller->source_target_context[source];
    controller->registers.priority_base[source] = 1U;
    mask_set(controller->dynamic_priority_mask, source);
    if (enable) {
        mask_set(controller->dynamic_enabled_mask, source);
        mask_set(controller->context_enabled_mask[tctx], source);
    } else {
        mask_clear(controller->dynamic_enabled_mask, source);
        mask_clear(controller->context_enabled_mask[tctx], source);
    }
    write_context_enable_word(controller, tctx, source / 32U);
    *controller->contexts[tctx].threshold = 0U;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_unconfigure_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
    uint32_t tctx;

    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!source_is_valid(controller, source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        controller->registers.priority_base == NULL
        || !mask_test(controller->dynamic_priority_mask, source)
    ) {
        return MICROS_PLIC_ERROR_STATE;
    }
    tctx = controller->source_target_context[source];
    mask_clear(controller->dynamic_enabled_mask, source);
    mask_clear(controller->context_enabled_mask[tctx], source);
    write_context_enable_word(controller, tctx, source / 32U);
    mask_clear(controller->dynamic_priority_mask, source);
    controller->registers.priority_base[source] = 0U;
    controller->source_claimed_context[source] = MICROS_PLIC_CONTEXT_NONE;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_mask_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
    uint32_t tctx;

    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!source_is_valid(controller, source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        controller->registers.priority_base == NULL
        || !mask_test(controller->dynamic_priority_mask, source)
    ) {
        return MICROS_PLIC_ERROR_STATE;
    }
    tctx = controller->source_target_context[source];
    mask_clear(controller->dynamic_enabled_mask, source);
    mask_clear(controller->context_enabled_mask[tctx], source);
    write_context_enable_word(controller, tctx, source / 32U);
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_unmask_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
    uint32_t tctx;

    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!source_is_valid(controller, source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        controller->registers.priority_base == NULL
        || !mask_test(controller->dynamic_priority_mask, source)
    ) {
        return MICROS_PLIC_ERROR_STATE;
    }
    tctx = controller->source_target_context[source];
    mask_set(controller->dynamic_enabled_mask, source);
    mask_set(controller->context_enabled_mask[tctx], source);
    write_context_enable_word(controller, tctx, source / 32U);
    return MICROS_PLIC_OK;
}

bool micros_plic_controller_has_enabled_sources(
    const struct micros_plic_controller *controller
)
{
    return controller != NULL
        && controller->magic == MICROS_PLIC_CONTROLLER_MAGIC
        && controller->enable_word_count <= MICROS_PLIC_ENABLE_WORDS
        && (controller->phase == MICROS_PLIC_ENABLED
            || masks_any_nonzero(
                controller->dynamic_enabled_mask,
                controller->enable_word_count
            ));
}

bool micros_plic_controller_has_enabled_sources_for_context(
    const struct micros_plic_controller *controller,
    uint32_t context_index
)
{
    return controller != NULL
        && controller->magic == MICROS_PLIC_CONTROLLER_MAGIC
        && context_index < controller->context_count
        && controller->enable_word_count <= MICROS_PLIC_ENABLE_WORDS
        && masks_any_nonzero(
            controller->context_enabled_mask[context_index],
            controller->enable_word_count
        );
}

bool micros_plic_controller_find_context_by_hart_id(
    const struct micros_plic_controller *controller,
    uint64_t hart_id,
    uint32_t *context_index_out
)
{
    if (
        controller == NULL
        || controller->magic != MICROS_PLIC_CONTROLLER_MAGIC
        || context_index_out == NULL
    ) {
        return false;
    }
    for (uint32_t c = 0U; c < controller->context_count; ++c) {
        if (controller->contexts[c].hart_id == hart_id) {
            *context_index_out = c;
            return true;
        }
    }
    return false;
}

enum micros_plic_error micros_plic_controller_set_source_affinity(
    struct micros_plic_controller *controller,
    uint32_t source,
    uint32_t target_context_index
)
{
    uint32_t old_ctx;
    bool enabled;

    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!source_is_valid(controller, source) || target_context_index >= controller->context_count) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    old_ctx = controller->source_target_context[source];
    if (old_ctx == target_context_index) {
        return MICROS_PLIC_OK;
    }
    enabled = (source == controller->tty_source && controller->phase == MICROS_PLIC_ENABLED)
        || mask_test(controller->dynamic_enabled_mask, source);
    controller->source_target_context[source] = (uint8_t)target_context_index;
    if (enabled) {
        uint32_t word = source / 32U;

        mask_clear(controller->context_enabled_mask[old_ctx], source);
        write_context_enable_word(controller, old_ctx, word);
        mask_set(controller->context_enabled_mask[target_context_index], source);
        write_context_enable_word(controller, target_context_index, word);
        *controller->contexts[target_context_index].threshold = 0U;
    }
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_source_target_context(
    const struct micros_plic_controller *controller,
    uint32_t source,
    uint32_t *target_context_index_out
)
{
    if (
        !controller_shape_is_valid(controller)
        || !source_is_valid(controller, source)
        || target_context_index_out == NULL
    ) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    *target_context_index_out = controller->source_target_context[source];
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_claim_on_context(
    struct micros_plic_controller *controller,
    uint32_t context_index,
    uint32_t *source
)
{
    uint32_t claimed;

    if (source == NULL) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (context_index >= controller->context_count) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!micros_plic_controller_has_enabled_sources(controller)) {
        return MICROS_PLIC_ERROR_STATE;
    }

    claimed = *controller->contexts[context_index].claim_complete;
    *source = claimed;
    if (claimed >= 1U && claimed <= controller->source_count) {
        controller->source_claimed_context[claimed] = (uint8_t)context_index;
        ++controller->context_claimed_count[context_index];
    }
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_claim(
    struct micros_plic_controller *controller,
    uint32_t *source
)
{
    return micros_plic_controller_claim_on_context(controller, 0U, source);
}

enum micros_plic_error micros_plic_controller_complete(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
    uint32_t target_ctx;
    uint32_t complete_ctx;

    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!source_is_valid(controller, source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (source == controller->tty_source) {
        if (
            controller->phase != MICROS_PLIC_ENABLED
            && !mask_test(controller->dynamic_enabled_mask, source)
        ) {
            return MICROS_PLIC_ERROR_STATE;
        }
    } else {
        if (!mask_test(controller->dynamic_priority_mask, source)) {
            return MICROS_PLIC_ERROR_ARGUMENT;
        }
        if (!mask_test(controller->dynamic_enabled_mask, source)) {
            return MICROS_PLIC_ERROR_STATE;
        }
    }

    target_ctx = controller->source_target_context[source];
    complete_ctx = controller->source_claimed_context[source] < controller->context_count
        ? controller->source_claimed_context[source]
        : target_ctx;
    if (complete_ctx == target_ctx) {
        *controller->contexts[complete_ctx].claim_complete = source;
    } else {
        uint32_t word = source / 32U;
        uint32_t bit = UINT32_C(1) << (source % 32U);

        /*
         * RISC-V PLIC requires completion on the exact context that claimed the
         * source, with that source enabled on that context during the write.
         * Raise threshold to 1 on complete_ctx while the enable bit is briefly
         * set so a remote hart cannot take a spurious priority-1 external trap.
         */
        controller->contexts[target_ctx].enable[word] =
            controller->context_enabled_mask[target_ctx][word] & ~bit;
        *controller->contexts[complete_ctx].threshold = 1U;
        controller->contexts[complete_ctx].enable[word] =
            controller->context_enabled_mask[complete_ctx][word] | bit;
        *controller->contexts[complete_ctx].claim_complete = source;
        controller->contexts[complete_ctx].enable[word] =
            controller->context_enabled_mask[complete_ctx][word];
        *controller->contexts[complete_ctx].threshold = 0U;
        controller->contexts[target_ctx].enable[word] =
            controller->context_enabled_mask[target_ctx][word];
    }
    controller->source_claimed_context[source] = MICROS_PLIC_CONTEXT_NONE;
    return MICROS_PLIC_OK;
}

uint64_t micros_plic_controller_context_claimed_count(
    const struct micros_plic_controller *controller,
    uint32_t context_index
)
{
    if (
        controller == NULL
        || controller->magic != MICROS_PLIC_CONTROLLER_MAGIC
        || context_index >= controller->context_count
    ) {
        return 0U;
    }
    return controller->context_claimed_count[context_index];
}
