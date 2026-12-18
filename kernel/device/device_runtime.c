#include "kernel/device/device_runtime.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static struct micros_device_core_state device_state;

static void runtime_quiesce_mmio(
    void *context,
    uint64_t physical_base,
    uint32_t offset,
    uint32_t value
)
{
    volatile uint32_t *reg;

    (void)context;
    if (offset == MICROS_DEVICE_QUIESCE_NONE || (offset & 3U) != 0U) {
        return;
    }
    reg = (volatile uint32_t *)micros_mmio_phys_to_virt(physical_base + (uint64_t)offset);
    *reg = value;
    riscv_mmio_fence();
    /* Read-back forces posted MMIO write completion so hardware DMA is halted. */
    (void)*reg;
    riscv_mmio_fence();
}

static void runtime_unmap_mmio(
    void *context,
    struct micros_process_handle process,
    uint64_t virtual_base,
    uint64_t physical_base,
    size_t page_count
)
{
    (void)context;
    (void)micros_user_address_space_unmap_device_mmio(
        process,
        virtual_base,
        physical_base,
        page_count
    );
}

static void runtime_lock_mm(void *context)
{
    (void)context;
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
}

static void runtime_unlock_mm(void *context)
{
    (void)context;
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
}

static const struct micros_device_detach_ops runtime_detach_ops = {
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

void micros_device_runtime_reset(void)
{
    const struct micros_platform_info *plat = micros_platform_info();

    micros_device_core_init(&device_state);
    if (plat == NULL) {
        return;
    }
    micros_device_core_set_timebase(&device_state, plat->timebase_hz);
    for (uint32_t i = 0U; i < plat->virtio_slot_count && i < MICROS_FDT_MAX_VIRTIO_SLOTS; ++i) {
        const struct micros_fdt_virtio_slot *slot = &plat->virtio_slots[i];
        uint64_t len = slot->size >= MICROS_SV39_PAGE_SIZE ? slot->size : MICROS_SV39_PAGE_SIZE;

        if ((slot->base & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U) {
            continue;
        }
        len = (len + MICROS_SV39_PAGE_SIZE - 1U) & ~(uint64_t)(MICROS_SV39_PAGE_SIZE - 1U);
        /* Strictly exclude UART0 and PLIC ranges even if a malformed FDT overlaps them. */
        {
            uint64_t uart_base = plat->uart.page_base != 0U
                ? plat->uart.page_base : micros_platform_uart_physical_base();
            uint64_t uart_len = plat->uart.mapped_length >= MICROS_SV39_PAGE_SIZE
                ? (uint64_t)plat->uart.mapped_length : MICROS_SV39_PAGE_SIZE;
            uint64_t plic_len = plat->plic.size >= MICROS_SV39_PAGE_SIZE
                ? plat->plic.size : MICROS_SV39_PAGE_SIZE;

            if (
                runtime_ranges_overlap(slot->base, len, uart_base, uart_len)
                || (plat->plic.base != 0U
                    && runtime_ranges_overlap(slot->base, len, plat->plic.base, plic_len))
            ) {
                continue;
            }
        }
        (void)micros_device_core_register_slot(
            &device_state,
            slot->base,
            len,
            slot->irq_source,
            MICROS_DEVICE_BUS_VIRTIO_MMIO
        );
    }
}

struct micros_device_core_state *micros_device_runtime_state(void)
{
    return &device_state;
}

const struct micros_device_detach_ops *micros_device_runtime_detach_ops(void)
{
    return &runtime_detach_ops;
}

void micros_device_runtime_detach_endpoint(micros_endpoint_t endpoint)
{
    micros_device_core_detach_endpoint(&device_state, endpoint, &runtime_detach_ops);
}

bool micros_device_runtime_classify_mmio_leaf(
    struct micros_process_handle process,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
)
{
    return micros_device_core_classify_mmio_leaf(
        &device_state,
        process,
        virtual_address,
        physical_address,
        permissions
    );
}

bool micros_device_runtime_page_is_dma_pinned(
    struct micros_process_handle process,
    uint64_t virtual_address
)
{
    return micros_device_core_page_is_dma_pinned(&device_state, process, virtual_address);
}
