#include "kernel/device/device_runtime.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static struct device_core_state device_state;

static void runtime_quiesce_mmio(
    void *context,
    uint64_t physical_base,
    uint32_t offset,
    uint32_t value
)
{
    volatile uint32_t *reg;

    (void)context;
    if (offset == DEVICE_QUIESCE_NONE || (offset & 3U) != 0U) {
        return;
    }
    reg = (volatile uint32_t *)mmio_phys_to_virt(physical_base + (uint64_t)offset);
    *reg = value;
    riscv_mmio_fence();
    /* Read-back forces posted MMIO write completion so hardware DMA is halted. */
    (void)*reg;
    riscv_mmio_fence();
}

static void runtime_unmap_mmio(
    void *context,
    struct process_handle process,
    uint64_t virtual_base,
    uint64_t physical_base,
    size_t page_count
)
{
    (void)context;
    (void)user_address_space_unmap_device_mmio(
        process,
        virtual_base,
        physical_base,
        page_count
    );
}

static void runtime_lock_mm(void *context)
{
    (void)context;
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
}

static void runtime_unlock_mm(void *context)
{
    (void)context;
    smp_domain_lock_release(LOCK_DOMAIN_MM);
}

static const struct device_detach_ops runtime_detach_ops = {
    .context = NULL,
    .quiesce_mmio = runtime_quiesce_mmio,
    .unmap_mmio = runtime_unmap_mmio,
    .lock_mm = runtime_lock_mm,
    .unlock_mm = runtime_unlock_mm,
};

static bool runtime_ranges_overlap(uint64_t a_base, uint64_t a_len, uint64_t b_base, uint64_t b_len)
{
    if (a_len == 0U || b_len == 0U) {
        return false;
    }
    return a_base < b_base + b_len && b_base < a_base + a_len;
}

static bool runtime_range_safe_from_core_mmio(
    const struct platform_info *plat,
    uint64_t base,
    uint64_t len
)
{
    uint64_t uart_base = plat->uart.page_base != 0U
        ? plat->uart.page_base : platform_uart_physical_base();
    uint64_t uart_len = plat->uart.mapped_length >= SV39_PAGE_SIZE
        ? (uint64_t)plat->uart.mapped_length : SV39_PAGE_SIZE;
    uint64_t plic_len = plat->plic.size >= SV39_PAGE_SIZE
        ? plat->plic.size : SV39_PAGE_SIZE;

    if (runtime_ranges_overlap(base, len, uart_base, uart_len)) {
        return false;
    }
    if (plat->aia.active) {
        if (
            runtime_ranges_overlap(base, len, plat->aia.aplic_base, plat->aia.aplic_size)
            || runtime_ranges_overlap(base, len, plat->aia.imsic_base, plat->aia.imsic_size)
        ) {
            return false;
        }
        return true;
    }
    return plat->plic.base == 0U
        || !runtime_ranges_overlap(base, len, plat->plic.base, plic_len);
}

void device_runtime_reset(void)
{
    const struct platform_info *plat = platform_info();

    device_core_init(&device_state);
    if (plat == NULL) {
        return;
    }
    device_core_set_timebase(&device_state, plat->timebase_hz);
    device_core_set_cbom_block_size(&device_state, plat->cbom_block_size);
    for (uint32_t i = 0U; i < plat->virtio_slot_count && i < FDT_MAX_VIRTIO_SLOTS; ++i) {
        const struct fdt_virtio_slot *slot = &plat->virtio_slots[i];
        uint64_t len = slot->size >= SV39_PAGE_SIZE ? slot->size : SV39_PAGE_SIZE;

        if ((slot->base & (SV39_PAGE_SIZE - 1U)) != 0U) {
            continue;
        }
        len = (len + SV39_PAGE_SIZE - 1U) & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
        if (!runtime_range_safe_from_core_mmio(plat, slot->base, len)) {
            continue;
        }
        (void)device_core_register_slot_ex(
            &device_state,
            slot->base,
            len,
            slot->irq_source,
            DEVICE_BUS_VIRTIO_MMIO,
            0U
        );
    }
    if (plat->pcie.present) {
        const struct fdt_pcie_info *p = &plat->pcie;
        uint32_t intx_aux = (p->intx_irqs[0] & 0xffU)
            | ((p->intx_irqs[1] & 0xffU) << 8)
            | ((p->intx_irqs[2] & 0xffU) << 16)
            | ((p->intx_irqs[3] & 0xffU) << 24);
        uint32_t bus_aux = (uint32_t)p->bus_start | ((uint32_t)p->bus_end << 8);

        if (runtime_range_safe_from_core_mmio(plat, p->ecam_base, p->ecam_size)) {
            (void)device_core_register_slot_ex(
                &device_state,
                p->ecam_base,
                p->ecam_size,
                p->intx_irqs[0],
                DEVICE_BUS_PCIE_ECAM,
                intx_aux
            );
        }
        if (runtime_range_safe_from_core_mmio(plat, p->mmio32_base, p->mmio32_size)) {
            (void)device_core_register_slot_ex(
                &device_state,
                p->mmio32_base,
                p->mmio32_size,
                p->intx_irqs[0],
                DEVICE_BUS_PCIE_MMIO,
                bus_aux
            );
        }
    }
    if (plat->spi.present && runtime_range_safe_from_core_mmio(plat, plat->spi.base, plat->spi.size)) {
        (void)device_core_register_slot_ex(
            &device_state,
            plat->spi.base,
            plat->spi.size,
            plat->spi.irq_source,
            DEVICE_BUS_SPI,
            plat->spi.chip_select
        );
    }
    if (plat->gem.present && runtime_range_safe_from_core_mmio(plat, plat->gem.base, plat->gem.size)) {
        (void)device_core_register_slot_ex(
            &device_state,
            plat->gem.base,
            plat->gem.size,
            plat->gem.irq_source,
            DEVICE_BUS_GEM,
            0U
        );
        if (plat->gem.has_mac) {
            device_core_set_gem_mac(&device_state, plat->gem.mac);
        }
    }
    if (plat->rtc.present && (plat->rtc.base & (SV39_PAGE_SIZE - 1U)) == 0U) {
        uint64_t len = plat->rtc.size >= SV39_PAGE_SIZE ? plat->rtc.size : SV39_PAGE_SIZE;

        len = (len + SV39_PAGE_SIZE - 1U) & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
        if (runtime_range_safe_from_core_mmio(plat, plat->rtc.base, len)) {
            (void)device_core_register_slot_ex(
                &device_state,
                plat->rtc.base,
                len,
                plat->rtc.irq_source,
                DEVICE_BUS_RTC,
                0U
            );
        }
    }
}

struct device_core_state *device_runtime_state(void)
{
    return &device_state;
}

const struct device_detach_ops *device_runtime_detach_ops(void)
{
    return &runtime_detach_ops;
}

void device_runtime_detach_endpoint(endpoint_t endpoint)
{
    device_core_detach_endpoint(&device_state, endpoint, &runtime_detach_ops);
}

bool device_runtime_classify_mmio_leaf(
    struct process_handle process,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
)
{
    return device_core_classify_mmio_leaf(
        &device_state,
        process,
        virtual_address,
        physical_address,
        permissions
    );
}

bool device_runtime_page_is_dma_pinned(
    struct process_handle process,
    uint64_t virtual_address
)
{
    return device_core_page_is_dma_pinned(&device_state, process, virtual_address);
}
