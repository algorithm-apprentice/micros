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

static bool registers_are_valid(
    const struct micros_plic_registers *registers
)
{
    uintptr_t priority;
    uintptr_t enable;
    uintptr_t threshold;
    uintptr_t claim_complete;
    uint32_t tty_source;
    uint32_t source_count;
    uint32_t enable_words;
    uintptr_t enable_span;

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
    if (
        source_count == 0U
        || source_count > MICROS_PLIC_MAX_SOURCES
        || tty_source == 0U
        || tty_source > source_count
    ) {
        return false;
    }
    enable_words = words_for_source_count(source_count);
    enable_span = (uintptr_t)enable_words * sizeof(uint32_t);
    priority = (uintptr_t)registers->priority;
    enable = (uintptr_t)registers->enable;
    threshold = (uintptr_t)registers->threshold;
    claim_complete = (uintptr_t)registers->claim_complete;
    if (
        ((priority | enable | threshold | claim_complete)
            & (sizeof(uint32_t) - 1))
            != 0
        || address_in_span(enable, enable_span, priority)
        || priority == threshold
        || priority == claim_complete
        || address_in_span(enable, enable_span, threshold)
        || address_in_span(enable, enable_span, claim_complete)
        || threshold == claim_complete
    ) {
        return false;
    }
    if (registers->priority_base != NULL) {
        uintptr_t base = (uintptr_t)registers->priority_base;
        uintptr_t prio_span = (uintptr_t)(source_count + 1U) * sizeof(uint32_t);

        if (
            (base & (sizeof(uint32_t) - 1)) != 0
            || priority != base + (uintptr_t)tty_source * sizeof(uint32_t)
            || address_in_span(base, prio_span, enable)
            || address_in_span(base, prio_span, enable + enable_span - sizeof(uint32_t))
            || address_in_span(base, prio_span, threshold)
            || address_in_span(base, prio_span, claim_complete)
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
        && registers_are_valid(&controller->registers)
        && controller->tty_source == resolve_tty_source(&controller->registers)
        && controller->source_count == resolve_source_count(&controller->registers)
        && controller->enable_word_count
            == words_for_source_count(controller->source_count)
    );
}

static uint32_t expected_enable_word(
    const struct micros_plic_controller *controller,
    uint32_t word_index
)
{
    uint32_t tty_bit = 0U;

    if (
        controller->phase == MICROS_PLIC_ENABLED
        && (controller->tty_source / 32U) == word_index
    ) {
        tty_bit = UINT32_C(1) << (controller->tty_source % 32U);
    }
    return tty_bit | controller->dynamic_enabled_mask[word_index];
}

static void write_enable_word(
    struct micros_plic_controller *controller,
    uint32_t word_index
)
{
    controller->registers.enable[word_index] =
        expected_enable_word(controller, word_index);
}

enum micros_plic_error micros_plic_controller_initialize(
    struct micros_plic_controller *controller,
    const struct micros_plic_registers *registers
)
{
    struct micros_plic_controller initialized;

    if (controller == NULL || !registers_are_valid(registers)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    initialized.magic = MICROS_PLIC_CONTROLLER_MAGIC;
    initialized.phase = MICROS_PLIC_DISABLED;
    initialized.tty_source = resolve_tty_source(registers);
    initialized.source_count = resolve_source_count(registers);
    initialized.enable_word_count = words_for_source_count(initialized.source_count);
    for (uint32_t w = 0; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
        initialized.dynamic_priority_mask[w] = 0U;
        initialized.dynamic_enabled_mask[w] = 0U;
    }
    initialized.registers = *registers;
    for (uint32_t w = 0; w < initialized.enable_word_count; ++w) {
        initialized.registers.enable[w] = 0U;
    }
    if (initialized.registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= initialized.source_count; ++source) {
            initialized.registers.priority_base[source] = 0U;
        }
    } else {
        *initialized.registers.priority = 0U;
    }
    *initialized.registers.threshold = 0U;
    {
        uint8_t *dst = (uint8_t *)controller;
        const uint8_t *src = (const uint8_t *)&initialized;

        for (size_t i = 0; i < sizeof(*controller); ++i) {
            dst[i] = src[i];
        }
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
    for (uint32_t w = 0; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
        if (w >= controller->enable_word_count) {
            if (
                controller->dynamic_priority_mask[w] != 0U
                || controller->dynamic_enabled_mask[w] != 0U
            ) {
                return MICROS_PLIC_ERROR_INVARIANT;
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
    if (
        *controller->registers.priority != expected_tty_priority
        || *controller->registers.threshold != 0U
    ) {
        return MICROS_PLIC_ERROR_INVARIANT;
    }
    for (uint32_t w = 0; w < controller->enable_word_count; ++w) {
        if (controller->registers.enable[w] != expected_enable_word(controller, w)) {
            return MICROS_PLIC_ERROR_INVARIANT;
        }
    }
    if (controller->registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= controller->source_count; ++source) {
            uint32_t expected_priority;

            if (source == controller->tty_source) {
                continue;
            }
            expected_priority =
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
    *controller->registers.threshold = 0U;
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
    *controller->registers.threshold = 0U;
    controller->phase = MICROS_PLIC_PREPARED;
}

void micros_plic_controller_commit_tty_enable_prevalidated(
    struct micros_plic_controller *controller,
    struct micros_plic_tty_enable_plan *plan
)
{
    controller->phase = MICROS_PLIC_ENABLED;
    write_enable_word(controller, controller->tty_source / 32U);
    plan->validation_magic = 0U;
}

enum micros_plic_error micros_plic_controller_enable_tty(
    struct micros_plic_controller *controller
)
{
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (controller->phase != MICROS_PLIC_PREPARED) {
        return MICROS_PLIC_ERROR_STATE;
    }

    controller->phase = MICROS_PLIC_ENABLED;
    write_enable_word(controller, controller->tty_source / 32U);
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_disable_tty(
    struct micros_plic_controller *controller
)
{
    if (!controller_shape_is_valid(controller)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }

    controller->phase = MICROS_PLIC_DISABLED;
    write_enable_word(controller, controller->tty_source / 32U);
    if (!mask_test(controller->dynamic_priority_mask, controller->tty_source)) {
        *controller->registers.priority = 0U;
    }
    *controller->registers.threshold = 0U;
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
    for (uint32_t w = 0; w < MICROS_PLIC_ENABLE_WORDS; ++w) {
        controller->dynamic_enabled_mask[w] = 0U;
        controller->dynamic_priority_mask[w] = 0U;
    }
    for (uint32_t w = 0; w < controller->enable_word_count; ++w) {
        controller->registers.enable[w] = 0U;
    }
    if (controller->registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= controller->source_count; ++source) {
            controller->registers.priority_base[source] = 0U;
        }
    } else {
        *controller->registers.priority = 0U;
    }
    *controller->registers.threshold = 0U;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_configure_source(
    struct micros_plic_controller *controller,
    uint32_t source,
    bool enable
)
{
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
    controller->registers.priority_base[source] = 1U;
    mask_set(controller->dynamic_priority_mask, source);
    if (enable) {
        mask_set(controller->dynamic_enabled_mask, source);
    } else {
        mask_clear(controller->dynamic_enabled_mask, source);
    }
    write_enable_word(controller, source / 32U);
    *controller->registers.threshold = 0U;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_unconfigure_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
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
    mask_clear(controller->dynamic_enabled_mask, source);
    write_enable_word(controller, source / 32U);
    mask_clear(controller->dynamic_priority_mask, source);
    controller->registers.priority_base[source] = 0U;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_mask_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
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
    mask_clear(controller->dynamic_enabled_mask, source);
    write_enable_word(controller, source / 32U);
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_unmask_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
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
    mask_set(controller->dynamic_enabled_mask, source);
    write_enable_word(controller, source / 32U);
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

enum micros_plic_error micros_plic_controller_claim(
    const struct micros_plic_controller *controller,
    uint32_t *source
)
{
    if (source == NULL) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (!micros_plic_controller_has_enabled_sources(controller)) {
        return MICROS_PLIC_ERROR_STATE;
    }

    *source = *controller->registers.claim_complete;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_complete(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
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

    *controller->registers.claim_complete = source;
    return MICROS_PLIC_OK;
}
