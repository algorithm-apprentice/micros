#include "kernel/platform/plic.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "micros/kernel_memory_map.h"

static struct micros_plic_controller plic_controller;
static bool plic_initialized;

static volatile uint32_t *plic_register(uintptr_t address)
{
    return (volatile uint32_t *)micros_mmio_phys_to_virt((uint64_t)address);
}

bool micros_plic_initialize(void)
{
    uint32_t tty_source = micros_platform_uart_irq_source();
    uint64_t prio_base = micros_platform_plic_priority_page_base();
    uint64_t ctx_base = micros_platform_plic_context_page_base();
    const struct micros_plic_registers registers = {
        .priority = plic_register((uintptr_t)(prio_base + (uint64_t)tty_source * 4U)),
        .priority_base = plic_register((uintptr_t)prio_base),
        .enable = plic_register((uintptr_t)micros_platform_plic_enable_word_base()),
        .threshold = plic_register((uintptr_t)ctx_base),
        .claim_complete = plic_register((uintptr_t)(ctx_base + 4U)),
        .tty_source = tty_source,
        .source_count = micros_platform_plic_source_count(),
    };

    if (
        micros_plic_controller_initialize(
            &plic_controller,
            &registers
        ) != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    plic_initialized = micros_plic_validate(MICROS_PLIC_DISABLED);
    return plic_initialized;
}

bool micros_plic_prepare_tty(void)
{
    if (
        micros_plic_controller_prepare_tty(&plic_controller)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_validate(MICROS_PLIC_PREPARED);
}

bool micros_plic_enable_tty(void)
{
    riscv_mmio_fence();
    if (
        micros_plic_controller_enable_tty(&plic_controller)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_validate(MICROS_PLIC_ENABLED);
}

bool micros_plic_prepare_tty_enable(
    struct micros_plic_tty_enable_plan *plan
)
{
    return (
        plic_initialized
        && micros_plic_controller_prepare_tty_enable(
            &plic_controller,
            plan
        ) == MICROS_PLIC_OK
    );
}

void micros_plic_commit_tty_prepare_prevalidated(
    const struct micros_plic_tty_enable_plan *plan
)
{
    micros_plic_controller_commit_tty_prepare_prevalidated(
        &plic_controller,
        plan
    );
    riscv_mmio_fence();
}

void micros_plic_commit_tty_enable_prevalidated(
    struct micros_plic_tty_enable_plan *plan
)
{
    riscv_mmio_fence();
    micros_plic_controller_commit_tty_enable_prevalidated(
        &plic_controller,
        plan
    );
    riscv_mmio_fence();
}

bool micros_plic_disable_tty(void)
{
    if (
        micros_plic_controller_disable_tty(&plic_controller)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_validate(MICROS_PLIC_DISABLED);
}

bool micros_plic_panic_disable(void)
{
    if (!plic_initialized) {
        return true;
    }
    if (
        micros_plic_controller_panic_disable(&plic_controller)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_validate(MICROS_PLIC_DISABLED);
}

bool micros_plic_configure_source(uint32_t source, bool enable)
{
    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    if (
        micros_plic_controller_configure_source(&plic_controller, source, enable)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_controller_validate(&plic_controller) == MICROS_PLIC_OK;
}

bool micros_plic_unconfigure_source(uint32_t source)
{
    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    if (
        micros_plic_controller_unconfigure_source(&plic_controller, source)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_controller_validate(&plic_controller) == MICROS_PLIC_OK;
}

bool micros_plic_mask_source(uint32_t source)
{
    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    if (
        micros_plic_controller_mask_source(&plic_controller, source)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_controller_validate(&plic_controller) == MICROS_PLIC_OK;
}

bool micros_plic_unmask_source(uint32_t source)
{
    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    if (
        micros_plic_controller_unmask_source(&plic_controller, source)
        != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    return micros_plic_controller_validate(&plic_controller) == MICROS_PLIC_OK;
}

bool micros_plic_has_enabled_sources(void)
{
    return plic_initialized
        && micros_plic_controller_has_enabled_sources(&plic_controller);
}

bool micros_plic_claim(uint32_t *source)
{
    enum micros_plic_error error;

    riscv_mmio_fence();
    error = micros_plic_controller_claim(&plic_controller, source);
    riscv_mmio_fence();
    return error == MICROS_PLIC_OK;
}

bool micros_plic_complete(uint32_t source)
{
    enum micros_plic_error error;

    riscv_mmio_fence();
    error = micros_plic_controller_complete(
        &plic_controller,
        source
    );
    riscv_mmio_fence();
    return error == MICROS_PLIC_OK;
}

bool micros_plic_validate(enum micros_plic_phase expected_phase)
{
    return (
        micros_plic_controller_validate(&plic_controller)
            == MICROS_PLIC_OK
        && plic_controller.phase == expected_phase
    );
}

bool micros_plic_runtime_run_self_test(void)
{
    bool timer_was_enabled;
    bool external_was_enabled;
    bool passed = false;

    if (
        riscv_irq_is_enabled()
        || !micros_plic_validate(MICROS_PLIC_DISABLED)
    ) {
        return false;
    }
    timer_was_enabled = riscv_timer_interrupt_is_enabled();
    external_was_enabled = riscv_external_interrupt_is_enabled();
    riscv_timer_interrupt_disable();
    riscv_external_interrupt_disable();

    if (
        riscv_timer_interrupt_is_enabled()
        || riscv_external_interrupt_is_enabled()
        || !micros_plic_prepare_tty()
        || !micros_plic_enable_tty()
    ) {
        goto cleanup;
    }
    riscv_timer_interrupt_enable();
    if (
        !riscv_timer_interrupt_is_enabled()
        || riscv_external_interrupt_is_enabled()
    ) {
        goto cleanup;
    }
    riscv_external_interrupt_enable();
    if (
        !riscv_timer_interrupt_is_enabled()
        || !riscv_external_interrupt_is_enabled()
    ) {
        goto cleanup;
    }
    riscv_timer_interrupt_disable();
    if (
        riscv_timer_interrupt_is_enabled()
        || !riscv_external_interrupt_is_enabled()
    ) {
        goto cleanup;
    }
    riscv_external_interrupt_disable();
    passed = (
        !riscv_timer_interrupt_is_enabled()
        && !riscv_external_interrupt_is_enabled()
    );

cleanup:
    riscv_external_interrupt_disable();
    riscv_timer_interrupt_disable();
    if (!micros_plic_disable_tty()) {
        passed = false;
    }
    if (timer_was_enabled) {
        riscv_timer_interrupt_enable();
    }
    if (external_was_enabled) {
        riscv_external_interrupt_enable();
    }
    return (
        passed
        && !riscv_irq_is_enabled()
        && riscv_timer_interrupt_is_enabled() == timer_was_enabled
        && riscv_external_interrupt_is_enabled()
            == external_was_enabled
        && micros_plic_validate(MICROS_PLIC_DISABLED)
    );
}
