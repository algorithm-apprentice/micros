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

static struct micros_irq_router irq_router;
static bool irq_runtime_initialized;
static uint32_t irq_affinity_rr_cursor;

static bool rt_plic_configure(void *ctx, uint32_t source, bool enable)
{
    (void)ctx;
    return micros_plic_configure_source(source, enable);
}

static bool rt_plic_unconfigure(void *ctx, uint32_t source)
{
    (void)ctx;
    return micros_plic_unconfigure_source(source);
}

static bool rt_plic_mask(void *ctx, uint32_t source)
{
    (void)ctx;
    return micros_plic_mask_source(source);
}

static bool rt_plic_unmask(void *ctx, uint32_t source)
{
    (void)ctx;
    return micros_plic_unmask_source(source);
}

static bool rt_plic_complete(void *ctx, uint32_t source)
{
    (void)ctx;
    return micros_plic_complete(source);
}

static void rt_sync_external_enable(void *ctx)
{
    (void)ctx;
    if (micros_plic_has_enabled_sources()) {
        riscv_external_interrupt_enable();
    } else {
        riscv_external_interrupt_disable();
    }
    micros_smp_kick_all_other_harts(
        micros_kernel_object_runtime_current_hart()
    );
}

static bool rt_notify_endpoint(
    void *ctx,
    micros_endpoint_t endpoint,
    uint64_t event_mask
)
{
    struct micros_endpoint_registry *registry =
        micros_ipc_runtime_authoritative_registry();
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    struct micros_ipc_kernel_notification_plan plan;

    (void)ctx;
    if (registry == NULL || objects == NULL) {
        return false;
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        if (
            micros_ipc_prepare_kernel_notification(
                registry, objects, endpoint, event_mask, &plan
            ) != MICROS_IPC_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        micros_ipc_commit_kernel_notification_prevalidated(registry, objects, &plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    return true;
}

static bool rt_source_reserved_by_tty(void *ctx, uint32_t source)
{
    const struct micros_tty_handoff_runtime_state *tty;

    (void)ctx;
    if (source != micros_platform_uart_irq_source()) {
        return false;
    }
    tty = micros_tty_handoff_runtime_state();
    return tty != NULL
        && tty->service_id == MICROS_TTY_SERVICE_ID
        && tty->handoff.console_phase != MICROS_TTY_CONSOLE_PANIC;
}

static bool rt_hart_is_online(uint64_t hart_id)
{
    if (!micros_smp_is_active()) {
        return hart_id == micros_platform_plic_target_hart_id();
    }
    return hart_id < 64U
        && (micros_smp_online_hart_id_mask() & (UINT64_C(1) << (unsigned int)hart_id)) != 0U;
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
    return micros_plic_set_source_affinity_hart(source, target_hart_id, plic_context_out);
}

static bool rt_plic_get_affinity(
    void *ctx,
    uint32_t source,
    uint64_t *target_hart_id_out,
    uint32_t *plic_context_out
)
{
    (void)ctx;
    return micros_plic_get_source_affinity_hart(source, target_hart_id_out, plic_context_out);
}

static bool rt_select_default_hart(
    void *ctx,
    uint32_t source,
    uint64_t *hart_id_out
)
{
    size_t hart_count = micros_platform_plic_hart_count();

    (void)ctx;
    (void)source;
    if (hart_id_out == NULL || hart_count == 0U) {
        return false;
    }
    if (micros_smp_is_active() && hart_count > 1U) {
        size_t secondary_count = hart_count - 1U;

        for (size_t attempt = 0U; attempt < secondary_count; ++attempt) {
            size_t idx = 1U + ((size_t)irq_affinity_rr_cursor + attempt) % secondary_count;
            const struct micros_platform_plic_hart_context *hc =
                micros_platform_plic_hart_context(idx);

            if (hc != NULL && rt_hart_is_online(hc->hart_id)) {
                irq_affinity_rr_cursor = (uint32_t)(idx % secondary_count);
                *hart_id_out = hc->hart_id;
                return true;
            }
        }
    }
    *hart_id_out = micros_platform_plic_target_hart_id();
    return true;
}

static const struct micros_irq_ops k_irq_runtime_ops = {
    .context = NULL,
    .plic_configure = rt_plic_configure,
    .plic_unconfigure = rt_plic_unconfigure,
    .plic_mask = rt_plic_mask,
    .plic_unmask = rt_plic_unmask,
    .plic_complete = rt_plic_complete,
    .sync_external_enable = rt_sync_external_enable,
    .notify_endpoint = rt_notify_endpoint,
    .source_reserved_by_tty = rt_source_reserved_by_tty,
    .plic_set_affinity = rt_plic_set_affinity,
    .plic_get_affinity = rt_plic_get_affinity,
    .select_default_hart = rt_select_default_hart,
};

void micros_irq_runtime_initialize(void)
{
    micros_irq_router_initialize(&irq_router);
    irq_affinity_rr_cursor = 0U;
    irq_runtime_initialized = true;
}

struct micros_irq_router *micros_irq_runtime_router(void)
{
    return irq_runtime_initialized ? &irq_router : NULL;
}

const struct micros_irq_ops *micros_irq_runtime_ops(void)
{
    return &k_irq_runtime_ops;
}

bool micros_irq_runtime_handles_source(uint32_t source)
{
    return irq_runtime_initialized
        && micros_irq_router_has_source_routes(&irq_router, source);
}

bool micros_irq_runtime_has_enabled_sources(void)
{
    return irq_runtime_initialized
        && micros_irq_router_has_enabled_sources(&irq_router);
}

void micros_irq_runtime_dispatch_external(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    uint32_t source = 0;

    if (hart == NULL || frame == NULL) {
        MICROS_TRAP_PANIC(0, "irq-external-argument", frame);
    }
#ifdef MICROS_BUILD_SCHEDULER_TEST
    if (micros_scheduler_test_handle_external_interrupt(hart, frame)) {
        return;
    }
#endif
    if (micros_smp_is_active() && !micros_plic_has_enabled_sources()) {
        return;
    }
    if (!micros_plic_claim_on_hart((uint64_t)hart->hardware_id, &source)) {
        (void)micros_tty_interrupt_dispatch_claimed(hart, frame, UINT32_MAX);
        return;
    }
    if (source == 0) {
        return;
    }
    if (micros_irq_runtime_handles_source(source)) {
        const struct micros_endpoint_registry *registry =
            micros_ipc_runtime_registry();
        const struct micros_kernel_objects *objects =
            micros_kernel_object_runtime_registry();
        enum micros_irq_dispatch_result res = micros_irq_router_dispatch_claimed_on_hart(
            &irq_router,
            registry,
            objects,
            source,
            (uint64_t)hart->hardware_id,
            &k_irq_runtime_ops
        );

        if (res != MICROS_IRQ_DISPATCH_HANDLED && res != MICROS_IRQ_DISPATCH_SPURIOUS) {
            MICROS_TRAP_PANIC(hart->hardware_id, "irq-dispatch-invariant", frame);
        }
        return;
    }
    (void)micros_tty_interrupt_dispatch_claimed(hart, frame, source);
}

bool micros_irq_runtime_detach_endpoint(micros_endpoint_t endpoint)
{
    if (!irq_runtime_initialized) {
        return true;
    }
    return micros_irq_router_detach_endpoint(&irq_router, endpoint, &k_irq_runtime_ops);
}

void micros_irq_runtime_panic_disable(void)
{
    if (irq_runtime_initialized) {
        micros_irq_router_panic_disable(&irq_router);
    }
}
