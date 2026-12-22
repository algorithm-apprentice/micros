#include "kernel/irq/irq_runtime.h"
#include "kernel/smp/smp_runtime.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "micros/kernel_object_runtime.h"
#include "kernel/platform/plic.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/tty/tty_interrupt.h"
#include "micros/ipc_core.h"
#include "micros/panic.h"
#include "micros/platform_info.h"
#ifdef MICROS_BUILD_SCHEDULER_TEST
#include "micros/scheduler.h"
#endif

static struct irq_router irq_router;
static bool irq_runtime_initialized;
static uint32_t irq_affinity_rr_cursor;

static bool rt_plic_configure(void *ctx, uint32_t source, bool enable)
{
    (void)ctx;
    return plic_configure_source(source, enable);
}

static bool rt_plic_unconfigure(void *ctx, uint32_t source)
{
    (void)ctx;
    return plic_unconfigure_source(source);
}

static bool rt_plic_mask(void *ctx, uint32_t source)
{
    (void)ctx;
    return plic_mask_source(source);
}

static bool rt_plic_unmask(void *ctx, uint32_t source)
{
    (void)ctx;
    return plic_unmask_source(source);
}

static bool rt_plic_complete(void *ctx, uint32_t source)
{
    (void)ctx;
    return plic_complete(source);
}

static bool rt_plic_complete_masked(void *ctx, uint32_t source)
{
    (void)ctx;
    return plic_complete_masked(source);
}

static void rt_sync_external_enable(void *ctx)
{
    (void)ctx;
    if (plic_has_enabled_sources()) {
        riscv_external_interrupt_enable();
    } else {
        riscv_external_interrupt_disable();
    }
    smp_kick_all_other_harts(
        kernel_object_runtime_current_hart()
    );
}

static bool rt_notify_endpoint(
    void *ctx,
    endpoint_t endpoint,
    uint64_t event_mask
)
{
    struct endpoint_registry *registry =
        ipc_runtime_authoritative_registry();
    struct kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct ipc_kernel_notification_plan plan;

    (void)ctx;
    if (registry == NULL || objects == NULL) {
        return false;
    }
    {
        uint64_t rq_mask = smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        if (
            ipc_prepare_kernel_notification(
                registry, objects, endpoint, event_mask, &plan
            ) != IPC_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            return false;
        }
        ipc_commit_kernel_notification_prevalidated(registry, objects, &plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    return true;
}

static bool rt_source_reserved_by_tty(void *ctx, uint32_t source)
{
    const struct tty_handoff_runtime_state *tty;

    (void)ctx;
    if (source != platform_uart_irq_source()) {
        return false;
    }
    tty = tty_handoff_runtime_state();
    return tty != NULL
        && tty->service_id == TTY_SERVICE_ID
        && tty->handoff.console_phase != TTY_CONSOLE_PANIC;
}

static bool rt_hart_is_online(uint64_t hart_id)
{
    if (!smp_is_active()) {
        return hart_id == platform_plic_target_hart_id();
    }
    return hart_id < 64U
        && (smp_online_hart_id_mask() & (UINT64_C(1) << (unsigned int)hart_id)) != 0U;
}

static bool rt_plic_set_affinity(
    void *ctx,
    uint32_t source,
    uint64_t target_hart_id,
    uint32_t *plic_context_out
)
{
    (void)ctx;
    if (!rt_hart_is_online(target_hart_id)) {
        return false;
    }
    return plic_set_source_affinity_hart(source, target_hart_id, plic_context_out);
}

static bool rt_plic_get_affinity(
    void *ctx,
    uint32_t source,
    uint64_t *target_hart_id_out,
    uint32_t *plic_context_out
)
{
    (void)ctx;
    return plic_get_source_affinity_hart(source, target_hart_id_out, plic_context_out);
}

static bool rt_select_default_hart(
    void *ctx,
    uint32_t source,
    uint64_t *hart_id_out
)
{
    size_t hart_count = platform_plic_hart_count();

    (void)ctx;
    (void)source;
    if (hart_id_out == NULL || hart_count == 0U) {
        return false;
    }
    if (smp_is_active() && hart_count > 1U) {
        size_t secondary_count = hart_count - 1U;

        for (size_t attempt = 0U; attempt < secondary_count; ++attempt) {
            size_t idx = 1U + ((size_t)irq_affinity_rr_cursor + attempt) % secondary_count;
            const struct platform_plic_hart_context *hc =
                platform_plic_hart_context(idx);

            if (hc != NULL && rt_hart_is_online(hc->hart_id)) {
                irq_affinity_rr_cursor = (uint32_t)(idx % secondary_count);
                *hart_id_out = hc->hart_id;
                return true;
            }
        }
    }
    *hart_id_out = platform_plic_target_hart_id();
    return true;
}

static bool rt_msi_alloc(
    void *ctx,
    uint64_t target_hart_id,
    uint32_t *vector_id_out,
    uint64_t *msi_address_out
)
{
    (void)ctx;
    if (!rt_hart_is_online(target_hart_id)) {
        return false;
    }
    return plic_alloc_msi(target_hart_id, vector_id_out, msi_address_out);
}

static bool rt_msi_free(void *ctx, uint32_t vector_id)
{
    (void)ctx;
    return plic_free_msi(vector_id);
}

static void rt_msi_note_delivered(void *ctx)
{
    (void)ctx;
    platform_info_inc_aia_msi_delivered();
}

static const struct irq_ops k_irq_runtime_ops = {
    .context = NULL,
    .plic_configure = rt_plic_configure,
    .plic_unconfigure = rt_plic_unconfigure,
    .plic_mask = rt_plic_mask,
    .plic_unmask = rt_plic_unmask,
    .plic_complete = rt_plic_complete,
    .plic_complete_masked = rt_plic_complete_masked,
    .sync_external_enable = rt_sync_external_enable,
    .notify_endpoint = rt_notify_endpoint,
    .source_reserved_by_tty = rt_source_reserved_by_tty,
    .plic_set_affinity = rt_plic_set_affinity,
    .plic_get_affinity = rt_plic_get_affinity,
    .select_default_hart = rt_select_default_hart,
    .msi_alloc = rt_msi_alloc,
    .msi_free = rt_msi_free,
    .msi_note_delivered = rt_msi_note_delivered,
};

void irq_runtime_initialize(void)
{
    irq_router_initialize(&irq_router);
    irq_affinity_rr_cursor = 0U;
    irq_runtime_initialized = true;
}

struct irq_router *irq_runtime_router(void)
{
    return irq_runtime_initialized ? &irq_router : NULL;
}

const struct irq_ops *irq_runtime_ops(void)
{
    return &k_irq_runtime_ops;
}

bool irq_runtime_handles_source(uint32_t source)
{
    return irq_runtime_initialized
        && irq_router_has_source_routes(&irq_router, source);
}

bool irq_runtime_has_enabled_sources(void)
{
    return irq_runtime_initialized
        && irq_router_has_enabled_sources(&irq_router);
}

void irq_runtime_dispatch_external(
    struct hart *hart,
    struct trap_frame *frame
)
{
    uint32_t source = 0;

    if (hart == NULL || frame == NULL) {
        TRAP_PANIC(0, "irq-external-argument", frame);
    }
#ifdef MICROS_BUILD_SCHEDULER_TEST
    if (scheduler_test_handle_external_interrupt(hart, frame)) {
        return;
    }
#endif
    if (smp_is_active() && !plic_has_enabled_sources()) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IRQ);
    if (smp_is_active() && !plic_has_enabled_sources()) {
        smp_domain_lock_release(LOCK_DOMAIN_IRQ);
        return;
    }
    if (!plic_claim_on_hart((uint64_t)hart->hardware_id, &source)) {
        (void)tty_interrupt_dispatch_claimed(hart, frame, UINT32_MAX);
        smp_domain_lock_release(LOCK_DOMAIN_IRQ);
        return;
    }
    if (source == 0) {
        smp_domain_lock_release(LOCK_DOMAIN_IRQ);
        return;
    }
    if (source >= IRQ_MSI_VECTOR_BASE && source < IRQ_MSI_VECTOR_BASE + IRQ_MSI_CAPACITY) {
        const struct endpoint_registry *registry =
            ipc_runtime_registry();
        const struct kernel_objects *objects =
            kernel_object_runtime_registry();
        enum irq_dispatch_result res = irq_router_dispatch_msi_on_hart(
            &irq_router,
            registry,
            objects,
            source,
            (uint64_t)hart->hardware_id,
            &k_irq_runtime_ops
        );

        smp_domain_lock_release(LOCK_DOMAIN_IRQ);
        if (res != IRQ_DISPATCH_HANDLED && res != IRQ_DISPATCH_SPURIOUS) {
            TRAP_PANIC(hart->hardware_id, "irq-msi-dispatch-invariant", frame);
        }
        return;
    }
    if (irq_runtime_handles_source(source)) {
        const struct endpoint_registry *registry =
            ipc_runtime_registry();
        const struct kernel_objects *objects =
            kernel_object_runtime_registry();
        enum irq_dispatch_result res = irq_router_dispatch_claimed_on_hart(
            &irq_router,
            registry,
            objects,
            source,
            (uint64_t)hart->hardware_id,
            &k_irq_runtime_ops
        );

        smp_domain_lock_release(LOCK_DOMAIN_IRQ);
        if (res != IRQ_DISPATCH_HANDLED && res != IRQ_DISPATCH_SPURIOUS) {
            TRAP_PANIC(hart->hardware_id, "irq-dispatch-invariant", frame);
        }
        return;
    }
    (void)tty_interrupt_dispatch_claimed(hart, frame, source);
    smp_domain_lock_release(LOCK_DOMAIN_IRQ);
}

bool irq_runtime_detach_endpoint(endpoint_t endpoint)
{
    bool ok;

    if (!irq_runtime_initialized) {
        return true;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IRQ);
    ok = irq_router_detach_endpoint(&irq_router, endpoint, &k_irq_runtime_ops);
    smp_domain_lock_release(LOCK_DOMAIN_IRQ);
    return ok;
}

void irq_runtime_panic_disable(void)
{
    if (irq_runtime_initialized) {
        irq_router_panic_disable(&irq_router);
    }
}
