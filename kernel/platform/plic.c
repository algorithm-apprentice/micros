#include "kernel/platform/plic.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch/riscv64/aia.h"
#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/platform/aia_core.h"
#include "micros/kernel_memory_map.h"
#include "micros/platform_info.h"

static struct plic_controller plic_controller;
static struct aia_controller aia_controller;
static bool plic_initialized;
static bool aia_active;
static bool plic_any_enabled_atomic;

static void plic_sync_enabled_flag(void)
{
    bool enabled = false;

    if (plic_initialized) {
        enabled = aia_active
            ? aia_controller_has_enabled_sources(&aia_controller)
            : plic_controller_has_enabled_sources(&plic_controller);
    }
    __atomic_store_n(&plic_any_enabled_atomic, enabled, __ATOMIC_RELEASE);
}

static volatile uint32_t *plic_register(uintptr_t address)
{
    return (volatile uint32_t *)mmio_phys_to_virt((uint64_t)address);
}

static uint32_t aia_hw_claim_topei(void *ctx)
{
    (void)ctx;
    return riscv_imsic_claim_topei();
}

void plic_init_secondary_hart(void)
{
    if (platform_has_aia()) {
        const struct platform_aia *aia = platform_aia_info();

        riscv_imsic_init_hart(aia->imsic_num_ids);
    }
}

bool plic_initialize(void)
{
    if (platform_has_aia()) {
        const struct platform_aia *aia = platform_aia_info();
        struct aia_hart_descriptor harts[PLIC_MAX_CONTEXTS];
        struct aia_config cfg;

        if (aia->hart_count == 0U || aia->hart_count > PLIC_MAX_CONTEXTS) {
            return false;
        }
        for (size_t i = 0U; i < aia->hart_count; ++i) {
            harts[i].hart_id = aia->harts[i].hart_id;
            harts[i].file_index = aia->harts[i].imsic_file_index;
            harts[i].reserved = 0U;
            harts[i].imsic_pa = aia->harts[i].imsic_page_base;
        }
        cfg.aplic_base = plic_register((uintptr_t)aia->aplic_base);
        cfg.aplic_size = (size_t)aia->aplic_size;
        cfg.tty_source = platform_uart_irq_source();
        cfg.source_count = aia->aplic_num_sources;
        cfg.imsic_num_ids = aia->imsic_num_ids;
        cfg.hart_count = (uint32_t)aia->hart_count;
        cfg.harts = harts;
        cfg.claim_topei = aia_hw_claim_topei;
        cfg.claim_topei_ctx = NULL;

        if (aia_controller_initialize(&aia_controller, &cfg) != PLIC_OK) {
            return false;
        }
        riscv_mmio_fence();
        riscv_imsic_init_hart(aia->imsic_num_ids);
        aia_active = true;
        platform_info_set_aia_msi_active(0U);
        plic_initialized = plic_validate(PLIC_DISABLED);
        plic_sync_enabled_flag();
        return plic_initialized;
    }

    aia_active = false;
    {
        uint32_t tty_source = platform_uart_irq_source();
        uint64_t prio_base = platform_plic_priority_page_base();
        uint64_t ctx_base = platform_plic_context_page_base();
        size_t hart_count = platform_plic_hart_count();
        struct plic_context_registers contexts[PLIC_MAX_CONTEXTS];
        struct plic_registers registers;

        if (hart_count == 0U || hart_count > PLIC_MAX_CONTEXTS) {
            return false;
        }
        for (size_t i = 0U; i < hart_count; ++i) {
            const struct platform_plic_hart_context *hc =
                platform_plic_hart_context(i);

            contexts[i].hart_id = hc->hart_id;
            contexts[i].context_id = hc->supervisor_context;
            contexts[i].reserved = 0U;
            contexts[i].enable = plic_register((uintptr_t)hc->enable_word_base);
            contexts[i].threshold = plic_register((uintptr_t)hc->context_page_base);
            contexts[i].claim_complete = plic_register((uintptr_t)(hc->context_page_base + 4U));
        }
        registers.priority = plic_register((uintptr_t)(prio_base + (uint64_t)tty_source * 4U));
        registers.priority_base = plic_register((uintptr_t)prio_base);
        registers.enable = plic_register((uintptr_t)platform_plic_enable_word_base());
        registers.threshold = plic_register((uintptr_t)ctx_base);
        registers.claim_complete = plic_register((uintptr_t)(ctx_base + 4U));
        registers.tty_source = tty_source;
        registers.source_count = platform_plic_source_count();
        registers.context_count = (uint32_t)hart_count;
        registers.boot_hart_id = contexts[0].hart_id;
        registers.boot_context_id = contexts[0].context_id;
        registers.contexts = contexts;

        if (
            plic_controller_initialize(
                &plic_controller,
                &registers
            ) != PLIC_OK
        ) {
            return false;
        }
        riscv_mmio_fence();
        plic_initialized = plic_validate(PLIC_DISABLED);
        plic_sync_enabled_flag();
        return plic_initialized;
    }
}

bool plic_prepare_tty(void)
{
    enum plic_error err = aia_active
        ? aia_controller_prepare_tty(&aia_controller)
        : plic_controller_prepare_tty(&plic_controller);

    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    return plic_validate(PLIC_PREPARED);
}

bool plic_enable_tty(void)
{
    enum plic_error err;

    riscv_mmio_fence();
    err = aia_active
        ? aia_controller_enable_tty(&aia_controller)
        : plic_controller_enable_tty(&plic_controller);
    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
    return plic_validate(PLIC_ENABLED);
}

bool plic_prepare_tty_enable(
    struct plic_tty_enable_plan *plan
)
{
    if (!plic_initialized) {
        return false;
    }
    return (aia_active
        ? aia_controller_prepare_tty_enable(&aia_controller, plan)
        : plic_controller_prepare_tty_enable(&plic_controller, plan)) == PLIC_OK;
}

void plic_commit_tty_prepare_prevalidated(
    const struct plic_tty_enable_plan *plan
)
{
    if (aia_active) {
        aia_controller_commit_tty_prepare_prevalidated(&aia_controller, plan);
    } else {
        plic_controller_commit_tty_prepare_prevalidated(&plic_controller, plan);
    }
    riscv_mmio_fence();
}

void plic_commit_tty_enable_prevalidated(
    struct plic_tty_enable_plan *plan
)
{
    riscv_mmio_fence();
    if (aia_active) {
        aia_controller_commit_tty_enable_prevalidated(&aia_controller, plan);
    } else {
        plic_controller_commit_tty_enable_prevalidated(&plic_controller, plan);
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
}

bool plic_disable_tty(void)
{
    enum plic_error err = aia_active
        ? aia_controller_disable_tty(&aia_controller)
        : plic_controller_disable_tty(&plic_controller);

    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
    return plic_validate(PLIC_DISABLED);
}

bool plic_panic_disable(void)
{
    enum plic_error err;

    if (!plic_initialized) {
        return true;
    }
    if (aia_active) {
        riscv_imsic_disable_hart();
        err = aia_controller_panic_disable(&aia_controller);
        platform_info_set_aia_msi_active(0U);
    } else {
        err = plic_controller_panic_disable(&plic_controller);
    }
    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
    return plic_validate(PLIC_DISABLED);
}

bool plic_configure_source(uint32_t source, bool enable)
{
    enum plic_error err;

    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    err = aia_active
        ? aia_controller_configure_source(&aia_controller, source, enable)
        : plic_controller_configure_source(&plic_controller, source, enable);
    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
    return (aia_active
        ? aia_controller_validate(&aia_controller)
        : plic_controller_validate(&plic_controller)) == PLIC_OK;
}

bool plic_unconfigure_source(uint32_t source)
{
    enum plic_error err;

    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    err = aia_active
        ? aia_controller_unconfigure_source(&aia_controller, source)
        : plic_controller_unconfigure_source(&plic_controller, source);
    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
    return (aia_active
        ? aia_controller_validate(&aia_controller)
        : plic_controller_validate(&plic_controller)) == PLIC_OK;
}

bool plic_mask_source(uint32_t source)
{
    enum plic_error err;

    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    err = aia_active
        ? aia_controller_mask_source(&aia_controller, source)
        : plic_controller_mask_source(&plic_controller, source);
    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
    return (aia_active
        ? aia_controller_validate(&aia_controller)
        : plic_controller_validate(&plic_controller)) == PLIC_OK;
}

bool plic_unmask_source(uint32_t source)
{
    enum plic_error err;

    if (!plic_initialized) {
        return false;
    }
    riscv_mmio_fence();
    err = aia_active
        ? aia_controller_unmask_source(&aia_controller, source)
        : plic_controller_unmask_source(&plic_controller, source);
    if (err != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    plic_sync_enabled_flag();
    return (aia_active
        ? aia_controller_validate(&aia_controller)
        : plic_controller_validate(&plic_controller)) == PLIC_OK;
}

bool plic_has_enabled_sources(void)
{
    return __atomic_load_n(&plic_any_enabled_atomic, __ATOMIC_ACQUIRE);
}

bool plic_claim(uint32_t *source)
{
    enum plic_error error;

    riscv_mmio_fence();
    error = aia_active
        ? aia_controller_claim_on_hart(&aia_controller, 0U, source)
        : plic_controller_claim(&plic_controller, source);
    riscv_mmio_fence();
    return error == PLIC_OK;
}

bool plic_claim_on_hart(uint64_t hart_id, uint32_t *source)
{
    uint32_t ctx_index = 0U;
    enum plic_error error;

    if (!plic_initialized) {
        return false;
    }
    if (aia_active) {
        if (!aia_controller_find_hart_index(&aia_controller, hart_id, &ctx_index)) {
            return false;
        }
        riscv_mmio_fence();
        error = aia_controller_claim_on_hart(&aia_controller, ctx_index, source);
        riscv_mmio_fence();
        return error == PLIC_OK;
    }
    if (!plic_controller_find_context_by_hart_id(&plic_controller, hart_id, &ctx_index)) {
        return false;
    }
    riscv_mmio_fence();
    error = plic_controller_claim_on_context(&plic_controller, ctx_index, source);
    riscv_mmio_fence();
    return error == PLIC_OK;
}

bool plic_complete(uint32_t source)
{
    enum plic_error error;

    riscv_mmio_fence();
    error = aia_active
        ? aia_controller_complete(&aia_controller, source)
        : plic_controller_complete(&plic_controller, source);
    riscv_mmio_fence();
    return error == PLIC_OK;
}

bool plic_complete_masked(uint32_t source)
{
    if (!plic_initialized) {
        return false;
    }
    if (aia_active) {
        enum plic_error error;

        riscv_mmio_fence();
        error = aia_controller_complete_masked(&aia_controller, source);
        riscv_mmio_fence();
        plic_sync_enabled_flag();
        return error == PLIC_OK;
    }
    /* RISC-V PLIC-1.0 requires source enabled during claim/complete before masking. */
    return plic_unmask_source(source)
        && plic_complete(source)
        && plic_mask_source(source);
}

bool plic_set_source_affinity_hart(
    uint32_t source,
    uint64_t hart_id,
    uint32_t *plic_context_out
)
{
    uint32_t ctx_index = 0U;

    if (!plic_initialized) {
        return false;
    }
    if (aia_active) {
        if (!aia_controller_find_hart_index(&aia_controller, hart_id, &ctx_index)) {
            return false;
        }
        riscv_mmio_fence();
        if (aia_controller_set_source_affinity(&aia_controller, source, ctx_index) != PLIC_OK) {
            return false;
        }
        riscv_mmio_fence();
        if (plic_context_out != NULL) {
            *plic_context_out = aia_controller.harts[ctx_index].file_index;
        }
        return aia_controller_validate(&aia_controller) == PLIC_OK;
    }
    if (!plic_controller_find_context_by_hart_id(&plic_controller, hart_id, &ctx_index)) {
        return false;
    }
    riscv_mmio_fence();
    if (plic_controller_set_source_affinity(&plic_controller, source, ctx_index) != PLIC_OK) {
        return false;
    }
    riscv_mmio_fence();
    if (plic_context_out != NULL) {
        *plic_context_out = plic_controller.contexts[ctx_index].context_id;
    }
    return plic_controller_validate(&plic_controller) == PLIC_OK;
}

bool plic_get_source_affinity_hart(
    uint32_t source,
    uint64_t *hart_id_out,
    uint32_t *plic_context_out
)
{
    uint32_t ctx_index = 0U;

    if (!plic_initialized) {
        return false;
    }
    if (aia_active) {
        if (
            aia_controller_source_target_hart(&aia_controller, source, &ctx_index) != PLIC_OK
            || ctx_index >= aia_controller.hart_count
        ) {
            return false;
        }
        if (hart_id_out != NULL) {
            *hart_id_out = aia_controller.harts[ctx_index].hart_id;
        }
        if (plic_context_out != NULL) {
            *plic_context_out = aia_controller.harts[ctx_index].file_index;
        }
        return true;
    }
    if (
        plic_controller_source_target_context(&plic_controller, source, &ctx_index) != PLIC_OK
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

uint64_t plic_hart_claimed_count(uint64_t hart_id)
{
    uint32_t ctx_index = 0U;

    if (!plic_initialized) {
        return 0U;
    }
    if (aia_active) {
        if (!aia_controller_find_hart_index(&aia_controller, hart_id, &ctx_index)) {
            return 0U;
        }
        return aia_controller_hart_claimed_count(&aia_controller, ctx_index);
    }
    if (!plic_controller_find_context_by_hart_id(&plic_controller, hart_id, &ctx_index)) {
        return 0U;
    }
    return plic_controller_context_claimed_count(&plic_controller, ctx_index);
}

bool plic_alloc_msi(
    uint64_t hart_id,
    uint32_t *eiid_out,
    uint64_t *msi_address_out
)
{
    uint32_t hart_idx = 0U;

    if (
        !plic_initialized
        || !aia_active
        || !aia_controller_find_hart_index(&aia_controller, hart_id, &hart_idx)
    ) {
        return false;
    }
    if (aia_controller_alloc_msi(&aia_controller, hart_idx, eiid_out, msi_address_out) != PLIC_OK) {
        return false;
    }
    platform_info_set_aia_msi_active(aia_controller_active_msi_count(&aia_controller));
    plic_sync_enabled_flag();
    return true;
}

bool plic_free_msi(uint32_t eiid)
{
    if (!plic_initialized || !aia_active) {
        return false;
    }
    if (aia_controller_free_msi(&aia_controller, eiid) != PLIC_OK) {
        return false;
    }
    platform_info_set_aia_msi_active(aia_controller_active_msi_count(&aia_controller));
    plic_sync_enabled_flag();
    return true;
}

bool plic_validate(enum plic_phase expected_phase)
{
    if (aia_active) {
        return aia_controller_validate(&aia_controller) == PLIC_OK
            && aia_controller.phase == expected_phase;
    }
    return (
        plic_controller_validate(&plic_controller) == PLIC_OK
        && plic_controller.phase == expected_phase
    );
}

bool plic_runtime_run_self_test(void)
{
    bool timer_was_enabled;
    bool external_was_enabled;
    bool passed = false;

    if (
        riscv_irq_is_enabled()
        || !plic_validate(PLIC_DISABLED)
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
        || !plic_prepare_tty()
        || !plic_enable_tty()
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
    if (!plic_disable_tty()) {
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
        && plic_validate(PLIC_DISABLED)
    );
}
