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
    size_t hart_count = micros_platform_plic_hart_count();
    struct micros_plic_context_registers contexts[MICROS_PLIC_MAX_CONTEXTS];
    struct micros_plic_registers registers;

    if (hart_count == 0U || hart_count > MICROS_PLIC_MAX_CONTEXTS) {
        return false;
    }
    for (size_t i = 0U; i < hart_count; ++i) {
        const struct micros_platform_plic_hart_context *hc =
            micros_platform_plic_hart_context(i);

        contexts[i].hart_id = hc->hart_id;
        contexts[i].context_id = hc->supervisor_context;
        contexts[i].reserved = 0U;
        contexts[i].enable = plic_register((uintptr_t)hc->enable_word_base);
        contexts[i].threshold = plic_register((uintptr_t)hc->context_page_base);
        contexts[i].claim_complete = plic_register((uintptr_t)(hc->context_page_base + 4U));
    }
    registers.priority = plic_register((uintptr_t)(prio_base + (uint64_t)tty_source * 4U));
    registers.priority_base = plic_register((uintptr_t)prio_base);
    registers.enable = plic_register((uintptr_t)micros_platform_plic_enable_word_base());
    registers.threshold = plic_register((uintptr_t)ctx_base);
    registers.claim_complete = plic_register((uintptr_t)(ctx_base + 4U));
    registers.tty_source = tty_source;
    registers.source_count = micros_platform_plic_source_count();
    registers.context_count = (uint32_t)hart_count;
    registers.boot_hart_id = contexts[0].hart_id;
    registers.boot_context_id = contexts[0].context_id;
    registers.contexts = contexts;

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

bool micros_plic_claim_on_hart(uint64_t hart_id, uint32_t *source)
{
    uint32_t ctx_index = 0U;
    enum micros_plic_error error;

    if (!plic_initialized || !micros_plic_controller_find_context_by_hart_id(
            &plic_controller, hart_id, &ctx_index
        )) {
        return false;
    }
    riscv_mmio_fence();
    error = micros_plic_controller_claim_on_context(&plic_controller, ctx_index, source);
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

bool micros_plic_set_source_affinity_hart(
    uint32_t source,
    uint64_t hart_id,
    uint32_t *plic_context_out
)
{
    uint32_t ctx_index = 0U;

    if (
        !plic_initialized
        || !micros_plic_controller_find_context_by_hart_id(
            &plic_controller, hart_id, &ctx_index
        )
    ) {
        return false;
    }
    riscv_mmio_fence();
    if (
        micros_plic_controller_set_source_affinity(&plic_controller, source, ctx_index)
            != MICROS_PLIC_OK
    ) {
        return false;
    }
    riscv_mmio_fence();
    if (plic_context_out != NULL) {
        *plic_context_out = plic_controller.contexts[ctx_index].context_id;
    }
    return micros_plic_controller_validate(&plic_controller) == MICROS_PLIC_OK;
}

bool micros_plic_get_source_affinity_hart(
    uint32_t source,
    uint64_t *hart_id_out,
    uint32_t *plic_context_out
)
{
    uint32_t ctx_index = 0U;

    if (
        !plic_initialized
        || micros_plic_controller_source_target_context(&plic_controller, source, &ctx_index)
            != MICROS_PLIC_OK
        || ctx_index >= plic_controller.context_count
    ) {
        return false;
    }
    if (hart_id_out != NULL) {
        *hart_id_out = plic_controller.contexts[ctx_index].hart_id;
    }
    if (plic_context_out != NULL) {
        *plic_context_out = plic_controller.contexts[ctx_index].context_id;
    }
    return true;
}

uint64_t micros_plic_hart_claimed_count(uint64_t hart_id)
{
    uint32_t ctx_index = 0U;

    if (
        !plic_initialized
        || !micros_plic_controller_find_context_by_hart_id(
            &plic_controller, hart_id, &ctx_index
        )
    ) {
        return 0U;
    }
    return micros_plic_controller_context_claimed_count(&plic_controller, ctx_index);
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
