#include "kernel/platform/plic_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MICROS_PLIC_CONTROLLER_MAGIC UINT64_C(0x504c49434354524c)
#define MICROS_PLIC_TTY_ENABLE_PLAN_MAGIC \
    UINT64_C(0x504c494354545950)

static bool source_is_valid(uint32_t source)
{
    return source >= 1U && source <= MICROS_PLIC_SOURCE_MAX;
}

static bool address_in_priority_bank(uintptr_t base, uintptr_t address)
{
    uintptr_t span = (uintptr_t)(MICROS_PLIC_SOURCE_MAX + 1U) * sizeof(uint32_t);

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

    if (
        registers == NULL
        || registers->priority == NULL
        || registers->enable == NULL
        || registers->threshold == NULL
        || registers->claim_complete == NULL
    ) {
        return false;
    }
    priority = (uintptr_t)registers->priority;
    enable = (uintptr_t)registers->enable;
    threshold = (uintptr_t)registers->threshold;
    claim_complete = (uintptr_t)registers->claim_complete;
    if (
        ((priority | enable | threshold | claim_complete)
            & (sizeof(uint32_t) - 1))
            != 0
        || priority == enable
        || priority == threshold
        || priority == claim_complete
        || enable == threshold
        || enable == claim_complete
        || threshold == claim_complete
    ) {
        return false;
    }
    if (registers->priority_base != NULL) {
        uintptr_t base = (uintptr_t)registers->priority_base;

        if (
            (base & (sizeof(uint32_t) - 1)) != 0
            || registers->priority
                != registers->priority_base + MICROS_TTY_UART_IRQ_SOURCE
            || address_in_priority_bank(base, enable)
            || address_in_priority_bank(base, threshold)
            || address_in_priority_bank(base, claim_complete)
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
    );
}

static uint32_t expected_enable_mask(
    const struct micros_plic_controller *controller
)
{
    uint32_t tty_bit = controller->phase == MICROS_PLIC_ENABLED
        ? (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)
        : 0U;

    return tty_bit | controller->dynamic_enabled_mask;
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
    initialized.dynamic_priority_mask = 0;
    initialized.dynamic_enabled_mask = 0;
    initialized.registers = *registers;
    *initialized.registers.enable = 0;
    if (initialized.registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= MICROS_PLIC_SOURCE_MAX; ++source) {
            initialized.registers.priority_base[source] = 0;
        }
    } else {
        *initialized.registers.priority = 0;
    }
    *initialized.registers.threshold = 0;
    *controller = initialized;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_validate(
    const struct micros_plic_controller *controller
)
{
    uint32_t tty_bit = UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE;
    uint32_t expected_tty_priority;

    if (!controller_shape_is_valid(controller)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        (controller->dynamic_priority_mask & UINT32_C(1)) != 0
        || (controller->dynamic_enabled_mask & ~controller->dynamic_priority_mask) != 0
        || (controller->registers.priority_base == NULL
            && controller->dynamic_priority_mask != 0)
    ) {
        return MICROS_PLIC_ERROR_INVARIANT;
    }
    switch (controller->phase) {
    case MICROS_PLIC_DISABLED:
        expected_tty_priority =
            (controller->dynamic_priority_mask & tty_bit) != 0 ? 1U : 0U;
        break;
    case MICROS_PLIC_PREPARED:
    case MICROS_PLIC_ENABLED:
        if ((controller->dynamic_priority_mask & tty_bit) != 0) {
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
        || *controller->registers.enable != expected_enable_mask(controller)
        || *controller->registers.threshold != 0
    ) {
        return MICROS_PLIC_ERROR_INVARIANT;
    }
    if (controller->registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= MICROS_PLIC_SOURCE_MAX; ++source) {
            uint32_t expected_priority;

            if (source == MICROS_TTY_UART_IRQ_SOURCE) {
                continue;
            }
            expected_priority =
                (controller->dynamic_priority_mask & (UINT32_C(1) << source)) != 0
                ? 1U : 0U;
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
    uint32_t tty_bit = UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE;

    if (
        micros_plic_controller_validate(controller) != MICROS_PLIC_OK
    ) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        controller->phase != MICROS_PLIC_DISABLED
        || (controller->dynamic_priority_mask & tty_bit) != 0
    ) {
        return MICROS_PLIC_ERROR_STATE;
    }

    *controller->registers.priority = 1;
    *controller->registers.threshold = 0;
    controller->phase = MICROS_PLIC_PREPARED;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_prepare_tty_enable(
    const struct micros_plic_controller *controller,
    struct micros_plic_tty_enable_plan *plan
)
{
    uint32_t tty_bit = UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE;
    struct micros_plic_tty_enable_plan candidate;

    if (plan == NULL) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        micros_plic_controller_validate(controller) != MICROS_PLIC_OK
    ) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        controller->phase != MICROS_PLIC_DISABLED
        || (controller->dynamic_priority_mask & tty_bit) != 0
    ) {
        return MICROS_PLIC_ERROR_STATE;
    }
    candidate.validation_magic =
        MICROS_PLIC_TTY_ENABLE_PLAN_MAGIC;
    *plan = candidate;
    return MICROS_PLIC_OK;
}

void micros_plic_controller_commit_tty_prepare_prevalidated(
    struct micros_plic_controller *controller,
    const struct micros_plic_tty_enable_plan *plan
)
{
    (void)plan;
    *controller->registers.priority = 1;
    *controller->registers.threshold = 0;
    controller->phase = MICROS_PLIC_PREPARED;
}

void micros_plic_controller_commit_tty_enable_prevalidated(
    struct micros_plic_controller *controller,
    struct micros_plic_tty_enable_plan *plan
)
{
    controller->phase = MICROS_PLIC_ENABLED;
    *controller->registers.enable = expected_enable_mask(controller);
    plan->validation_magic = 0;
}

enum micros_plic_error micros_plic_controller_enable_tty(
    struct micros_plic_controller *controller
)
{
    if (
        micros_plic_controller_validate(controller) != MICROS_PLIC_OK
    ) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (controller->phase != MICROS_PLIC_PREPARED) {
        return MICROS_PLIC_ERROR_STATE;
    }

    controller->phase = MICROS_PLIC_ENABLED;
    *controller->registers.enable = expected_enable_mask(controller);
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_disable_tty(
    struct micros_plic_controller *controller
)
{
    uint32_t tty_bit = UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE;

    if (!controller_shape_is_valid(controller)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }

    controller->phase = MICROS_PLIC_DISABLED;
    *controller->registers.enable = expected_enable_mask(controller);
    if ((controller->dynamic_priority_mask & tty_bit) == 0) {
        *controller->registers.priority = 0;
    }
    *controller->registers.threshold = 0;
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
    controller->dynamic_enabled_mask = 0;
    controller->dynamic_priority_mask = 0;
    *controller->registers.enable = 0;
    if (controller->registers.priority_base != NULL) {
        for (uint32_t source = 1U; source <= MICROS_PLIC_SOURCE_MAX; ++source) {
            controller->registers.priority_base[source] = 0;
        }
    } else {
        *controller->registers.priority = 0;
    }
    *controller->registers.threshold = 0;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_configure_source(
    struct micros_plic_controller *controller,
    uint32_t source,
    bool enable
)
{
    uint32_t bit;

    if (!source_is_valid(source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (controller->registers.priority_base == NULL) {
        return MICROS_PLIC_ERROR_STATE;
    }
    if (source == MICROS_TTY_UART_IRQ_SOURCE && controller->phase != MICROS_PLIC_DISABLED) {
        return MICROS_PLIC_ERROR_STATE;
    }
    bit = UINT32_C(1) << source;
    controller->registers.priority_base[source] = 1U;
    controller->dynamic_priority_mask |= bit;
    if (enable) {
        controller->dynamic_enabled_mask |= bit;
    } else {
        controller->dynamic_enabled_mask &= ~bit;
    }
    *controller->registers.enable = expected_enable_mask(controller);
    *controller->registers.threshold = 0;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_unconfigure_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
    uint32_t bit;

    if (!source_is_valid(source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    bit = UINT32_C(1) << source;
    if (controller->registers.priority_base == NULL
        || (controller->dynamic_priority_mask & bit) == 0) {
        return MICROS_PLIC_ERROR_STATE;
    }
    controller->dynamic_enabled_mask &= ~bit;
    *controller->registers.enable = expected_enable_mask(controller);
    controller->dynamic_priority_mask &= ~bit;
    controller->registers.priority_base[source] = 0;
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_mask_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
    uint32_t bit;

    if (!source_is_valid(source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    bit = UINT32_C(1) << source;
    if (controller->registers.priority_base == NULL
        || (controller->dynamic_priority_mask & bit) == 0) {
        return MICROS_PLIC_ERROR_STATE;
    }
    controller->dynamic_enabled_mask &= ~bit;
    *controller->registers.enable = expected_enable_mask(controller);
    return MICROS_PLIC_OK;
}

enum micros_plic_error micros_plic_controller_unmask_source(
    struct micros_plic_controller *controller,
    uint32_t source
)
{
    uint32_t bit;

    if (!source_is_valid(source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (micros_plic_controller_validate(controller) != MICROS_PLIC_OK) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    bit = UINT32_C(1) << source;
    if (controller->registers.priority_base == NULL
        || (controller->dynamic_priority_mask & bit) == 0) {
        return MICROS_PLIC_ERROR_STATE;
    }
    controller->dynamic_enabled_mask |= bit;
    *controller->registers.enable = expected_enable_mask(controller);
    return MICROS_PLIC_OK;
}

bool micros_plic_controller_has_enabled_sources(
    const struct micros_plic_controller *controller
)
{
    return controller != NULL
        && controller->magic == MICROS_PLIC_CONTROLLER_MAGIC
        && (controller->phase == MICROS_PLIC_ENABLED
            || controller->dynamic_enabled_mask != 0);
}

enum micros_plic_error micros_plic_controller_claim(
    const struct micros_plic_controller *controller,
    uint32_t *source
)
{
    if (source == NULL) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        micros_plic_controller_validate(controller) != MICROS_PLIC_OK
    ) {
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
    if (!source_is_valid(source)) {
        return MICROS_PLIC_ERROR_ARGUMENT;
    }
    if (
        micros_plic_controller_validate(controller) != MICROS_PLIC_OK
    ) {
        return controller_shape_is_valid(controller)
            ? MICROS_PLIC_ERROR_INVARIANT
            : MICROS_PLIC_ERROR_ARGUMENT;
    }
    {
        uint32_t bit = UINT32_C(1) << source;

        if (source == MICROS_TTY_UART_IRQ_SOURCE) {
            if (controller->phase != MICROS_PLIC_ENABLED
                && (controller->dynamic_enabled_mask & bit) == 0) {
                return MICROS_PLIC_ERROR_STATE;
            }
        } else {
            if ((controller->dynamic_priority_mask & bit) == 0) {
                return MICROS_PLIC_ERROR_ARGUMENT;
            }
            if ((controller->dynamic_enabled_mask & bit) == 0) {
                return MICROS_PLIC_ERROR_STATE;
            }
        }
    }

    *controller->registers.claim_complete = source;
    return MICROS_PLIC_OK;
}
