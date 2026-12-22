#include "micros/platform_info.h"

#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/irq.h"
#include "micros/kernel_memory_map.h"
#include "micros/sv39.h"
#include "micros/tty.h"

enum {
    PLIC_ENABLE_OFFSET = 0x002000,
    PLIC_ENABLE_CONTEXT_STRIDE = 0x000080,
    PLIC_CONTEXT_OFFSET = 0x200000,
    PLIC_CONTEXT_STRIDE = 0x001000,
    VIRT_DEFAULT_PLIC_BASE = 0x0c000000,
    VIRT_DEFAULT_PLIC_SIZE = 0x00600000,
    VIRT_DEFAULT_VIRTIO_BASE = 0x10001000,
    VIRT_DEFAULT_VIRTIO_STRIDE = 0x00001000,
    VIRT_DEFAULT_VIRTIO_SLOTS = 8,
};

static struct platform_info active_platform = {
    .from_fdt = false,
    .model = "riscv-virtio,qemu",
    .compatible = "riscv-virtio",
    .uart = {
        .kind = UART_KIND_NS16550A,
        .page_base = TTY_UART_PHYSICAL_BASE,
        .page_offset = 0U,
        .mapped_length = (uint32_t)TTY_UART_MAPPED_LENGTH,
        .irq_source = TTY_UART_IRQ_SOURCE,
        .reg_shift = 0U,
        .reg_io_width = 1U,
        .clock_frequency = 0U,
    },
    .plic = {
        .base = VIRT_DEFAULT_PLIC_BASE,
        .size = VIRT_DEFAULT_PLIC_SIZE,
        .priority_page_base = VIRT_DEFAULT_PLIC_BASE,
        .enable_page_base = VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET,
        .enable_word_base =
            VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET + PLIC_ENABLE_CONTEXT_STRIDE,
        .context_page_base =
            VIRT_DEFAULT_PLIC_BASE + PLIC_CONTEXT_OFFSET + PLIC_CONTEXT_STRIDE,
        .supervisor_context = 1U,
        .source_count = 31U,
        .target_hart_id = 0U,
        .hart_count = 1U,
        .harts = {
            {
                .hart_id = 0U,
                .supervisor_context = 1U,
                .reserved = 0U,
                .enable_word_base =
                    VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET + PLIC_ENABLE_CONTEXT_STRIDE,
                .enable_page_base = VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET,
                .context_page_base =
                    VIRT_DEFAULT_PLIC_BASE + PLIC_CONTEXT_OFFSET + PLIC_CONTEXT_STRIDE,
            },
        },
    },
    .virtio_slot_count = VIRT_DEFAULT_VIRTIO_SLOTS,
    .virtio_slots = {
        {VIRT_DEFAULT_VIRTIO_BASE + 0U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 1U, 0U},
        {VIRT_DEFAULT_VIRTIO_BASE + 1U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 2U, 0U},
        {VIRT_DEFAULT_VIRTIO_BASE + 2U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 3U, 0U},
        {VIRT_DEFAULT_VIRTIO_BASE + 3U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 4U, 0U},
        {VIRT_DEFAULT_VIRTIO_BASE + 4U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 5U, 0U},
        {VIRT_DEFAULT_VIRTIO_BASE + 5U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 6U, 0U},
        {VIRT_DEFAULT_VIRTIO_BASE + 6U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 7U, 0U},
        {VIRT_DEFAULT_VIRTIO_BASE + 7U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 8U, 0U},
    },
    .device_irq_mask = IRQ_VIRTIO_MASK,
    .timebase_hz = PLATFORM_DEFAULT_TIMEBASE_HZ,
    .sv39_cpu_count = 1U,
    .sv39_hart_ids = {0U},
    .rtc = {false, 0U, 0U, 0U},
};

static void zero_bytes(void *dst, size_t len)
{
    uint8_t *bytes = dst;

    for (size_t i = 0; i < len; ++i) {
        bytes[i] = 0U;
    }
}

static void copy_bytes(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
}

static void copy_string(char *dst, size_t cap, const char *src)
{
    size_t i = 0;

    while (i + 1 < cap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

const struct platform_info *platform_info(void)
{
    return &active_platform;
}

void platform_info_reset_defaults(void)
{
    static const struct platform_info defaults = {
        .from_fdt = false,
        .model = "riscv-virtio,qemu",
        .compatible = "riscv-virtio",
        .uart = {
            .kind = UART_KIND_NS16550A,
            .page_base = TTY_UART_PHYSICAL_BASE,
            .page_offset = 0U,
            .mapped_length = (uint32_t)TTY_UART_MAPPED_LENGTH,
            .irq_source = TTY_UART_IRQ_SOURCE,
            .reg_shift = 0U,
            .reg_io_width = 1U,
            .clock_frequency = 0U,
        },
        .plic = {
            .base = VIRT_DEFAULT_PLIC_BASE,
            .size = VIRT_DEFAULT_PLIC_SIZE,
            .priority_page_base = VIRT_DEFAULT_PLIC_BASE,
            .enable_page_base = VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET,
            .enable_word_base =
                VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET + PLIC_ENABLE_CONTEXT_STRIDE,
            .context_page_base =
                VIRT_DEFAULT_PLIC_BASE + PLIC_CONTEXT_OFFSET + PLIC_CONTEXT_STRIDE,
            .supervisor_context = 1U,
            .source_count = 31U,
            .target_hart_id = 0U,
            .hart_count = 1U,
            .harts = {
                {
                    .hart_id = 0U,
                    .supervisor_context = 1U,
                    .reserved = 0U,
                    .enable_word_base =
                        VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET + PLIC_ENABLE_CONTEXT_STRIDE,
                    .enable_page_base = VIRT_DEFAULT_PLIC_BASE + PLIC_ENABLE_OFFSET,
                    .context_page_base =
                        VIRT_DEFAULT_PLIC_BASE + PLIC_CONTEXT_OFFSET + PLIC_CONTEXT_STRIDE,
                },
            },
        },
        .virtio_slot_count = VIRT_DEFAULT_VIRTIO_SLOTS,
        .virtio_slots = {
            {VIRT_DEFAULT_VIRTIO_BASE + 0U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 1U, 0U},
            {VIRT_DEFAULT_VIRTIO_BASE + 1U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 2U, 0U},
            {VIRT_DEFAULT_VIRTIO_BASE + 2U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 3U, 0U},
            {VIRT_DEFAULT_VIRTIO_BASE + 3U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 4U, 0U},
            {VIRT_DEFAULT_VIRTIO_BASE + 4U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 5U, 0U},
            {VIRT_DEFAULT_VIRTIO_BASE + 5U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 6U, 0U},
            {VIRT_DEFAULT_VIRTIO_BASE + 6U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 7U, 0U},
            {VIRT_DEFAULT_VIRTIO_BASE + 7U * VIRT_DEFAULT_VIRTIO_STRIDE, 0x1000U, 8U, 0U},
        },
        .device_irq_mask = IRQ_VIRTIO_MASK,
        .timebase_hz = PLATFORM_DEFAULT_TIMEBASE_HZ,
        .sv39_cpu_count = 1U,
        .sv39_hart_ids = {0U},
        .rtc = {false, 0U, 0U, 0U},
        .mmu_mode = 8U,
        .cbom_block_size = 0U,
        .has_sv48 = false,
        .has_zicbom = false,
    };

    copy_bytes(&active_platform, &defaults, sizeof(active_platform));
}

void platform_info_set_mmu_mode(uint32_t mmu_mode)
{
    if (mmu_mode == 8U || mmu_mode == 9U) {
        active_platform.mmu_mode = mmu_mode;
    }
}

void platform_info_set_memory_summary(
    uint64_t fdt_ram_bytes,
    uint64_t managed_ram_bytes,
    uint64_t clamped_ram_bytes
)
{
    active_platform.fdt_ram_bytes = fdt_ram_bytes;
    active_platform.managed_ram_bytes = managed_ram_bytes;
    active_platform.clamped_ram_bytes = clamped_ram_bytes;
}

static bool sv39_identity_range_valid(uint64_t base, uint64_t size)
{
    return base != 0U
        && size != 0U
        && size <= UINT64_MAX - base
        && base < KERNEL_PHYSMAP_SIZE
        && size <= KERNEL_PHYSMAP_SIZE - base;
}

static bool ranges_overlap(uint64_t a_base, uint64_t a_size, uint64_t b_base, uint64_t b_size)
{
    return a_base < b_base + b_size && b_base < a_base + a_size;
}

static void recompute_active_device_irq_mask(void)
{
    uint32_t source_count = active_platform.plic.source_count;
    uint32_t uart_irq = active_platform.uart.irq_source;
    uint64_t mask = 0U;

    for (size_t i = 0U; i < active_platform.virtio_slot_count; ++i) {
        uint32_t irq = active_platform.virtio_slots[i].irq_source;

        if (irq >= 1U && irq <= IRQ_SOURCE_MAX && irq <= source_count && irq != uart_irq) {
            mask |= UINT64_C(1) << irq;
        }
    }
    if (active_platform.pcie.present) {
        for (size_t i = 0U; i < 4U; ++i) {
            uint32_t irq = active_platform.pcie.intx_irqs[i];

            if (irq >= 1U && irq <= IRQ_SOURCE_MAX && irq <= source_count && irq != uart_irq) {
                mask |= UINT64_C(1) << irq;
            }
        }
    }
    if (active_platform.spi.present) {
        uint32_t irq = active_platform.spi.irq_source;

        if (irq >= 1U && irq <= IRQ_SOURCE_MAX && irq <= source_count && irq != uart_irq) {
            mask |= UINT64_C(1) << irq;
        }
    }
    if (active_platform.gem.present) {
        uint32_t irq = active_platform.gem.irq_source;

        if (irq >= 1U && irq <= IRQ_SOURCE_MAX && irq <= source_count && irq != uart_irq) {
            mask |= UINT64_C(1) << irq;
        }
    }
    active_platform.device_irq_mask = mask;
}

void platform_info_exclude_bus_range(
    uint64_t physical_base,
    uint64_t size
)
{
    bool changed = false;

    if (size == 0U || size > UINT64_MAX - physical_base) {
        return;
    }
    if (
        active_platform.pcie.present
        && (ranges_overlap(
                active_platform.pcie.ecam_base, active_platform.pcie.ecam_size,
                physical_base, size
            )
            || ranges_overlap(
                active_platform.pcie.mmio32_base, active_platform.pcie.mmio32_size,
                physical_base, size
            ))
    ) {
        zero_bytes(&active_platform.pcie, sizeof(active_platform.pcie));
        changed = true;
    }
    if (
        active_platform.spi.present
        && ranges_overlap(active_platform.spi.base, active_platform.spi.size, physical_base, size)
    ) {
        zero_bytes(&active_platform.spi, sizeof(active_platform.spi));
        changed = true;
    }
    if (
        active_platform.gem.present
        && ranges_overlap(active_platform.gem.base, active_platform.gem.size, physical_base, size)
    ) {
        zero_bytes(&active_platform.gem, sizeof(active_platform.gem));
        changed = true;
    }
    if (changed) {
        recompute_active_device_irq_mask();
    }
}

static bool irq_controller_range_overlaps(
    const struct platform_info *cand,
    uint64_t base,
    uint64_t size
)
{
    if (cand->aia.active) {
        return ranges_overlap(base, size, cand->aia.aplic_base, cand->aia.aplic_size)
            || ranges_overlap(base, size, cand->aia.imsic_base, cand->aia.imsic_size);
    }
    return ranges_overlap(base, size, cand->plic.base, cand->plic.size);
}

bool platform_info_apply_fdt(
    const struct fdt_platform_info *fdt,
    uintptr_t boot_hart_id
)
{
    static struct platform_info candidate;
    int32_t plic_ctx = -1;
    uint64_t uart_page_base;
    uint32_t uart_page_offset;
    uint32_t uart_reg_span = 0U;
    uint64_t uart_span;
    uint64_t enable_offset = 0U;
    uint64_t context_offset = 0U;
    uint32_t source_count;
    bool use_aia = false;
    bool any_explicit_sv39 = false;

    if (
        fdt == NULL
        || !fdt->has_uart
        || (!fdt->has_plic && !fdt->has_aia)
        || fdt->cpu_count > FDT_MAX_CPUS
        || fdt->virtio_slot_count > FDT_MAX_VIRTIO_SLOTS
    ) {
        return false;
    }
    zero_bytes(&candidate, sizeof(candidate));
    if (
        fdt->uart.base == 0U
        || fdt->uart.size == 0U
        || fdt->uart.size > UINT64_MAX - fdt->uart.base
        || fdt->uart.irq_source == 0U
        || fdt->uart.irq_source > PLATFORM_PLIC_MAX_SOURCES
    ) {
        return false;
    }

    uart_page_base = fdt->uart.base & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
    uart_page_offset = (uint32_t)(fdt->uart.base & (SV39_PAGE_SIZE - 1U));
    if (
        !console_uart_geometry_valid(
            fdt->uart.kind,
            fdt->uart.reg_shift,
            fdt->uart.reg_io_width,
            uart_page_offset,
            &uart_reg_span
        )
        || fdt->uart.size < (uint64_t)uart_reg_span
        || !sv39_identity_range_valid(uart_page_base, SV39_PAGE_SIZE)
    ) {
        return false;
    }
    uart_span = SV39_PAGE_SIZE;

    size_t boot_cpu_index = fdt->cpu_count;

    use_aia = fdt->has_aia && fdt->aia.has_aplic && fdt->aia.has_imsic;
    if (use_aia) {
        int32_t boot_file = -1;
        uint64_t aplic_span = fdt->aia.aplic_size;
        uint64_t imsic_span = fdt->aia.imsic_size;

        if (
            (fdt->aia.aplic_base % SV39_PAGE_SIZE) != 0U
            || (aplic_span % SV39_PAGE_SIZE) != 0U
            || aplic_span < 4U * SV39_PAGE_SIZE
            || aplic_span > 16U * SV39_PAGE_SIZE
            || !sv39_identity_range_valid(fdt->aia.aplic_base, aplic_span)
            || (fdt->aia.imsic_base % SV39_PAGE_SIZE) != 0U
            || (imsic_span % SV39_PAGE_SIZE) != 0U
            || imsic_span < SV39_PAGE_SIZE
            || imsic_span > (uint64_t)FDT_MAX_CPUS * SV39_PAGE_SIZE
            || !sv39_identity_range_valid(fdt->aia.imsic_base, imsic_span)
            || ranges_overlap(fdt->aia.aplic_base, aplic_span, fdt->aia.imsic_base, imsic_span)
            || ranges_overlap(uart_page_base, uart_span, fdt->aia.aplic_base, aplic_span)
            || ranges_overlap(uart_page_base, uart_span, fdt->aia.imsic_base, imsic_span)
            || fdt->aia.imsic_num_ids < 63U
            || fdt->aia.imsic_num_ids > 2047U
        ) {
            return false;
        }
        for (size_t i = 0U; i < fdt->cpu_count; ++i) {
            if (fdt->cpu_hart_ids[i] == (uint64_t)boot_hart_id) {
                boot_file = fdt->aia.hart_imsic_file[i];
                boot_cpu_index = i;
                break;
            }
        }
        if (boot_file < 0 || ((uint64_t)(uint32_t)boot_file + 1U) * SV39_PAGE_SIZE > imsic_span) {
            return false;
        }
        source_count = fdt->aia.aplic_num_sources;
        if (source_count >= IRQ_MSI_VECTOR_BASE) {
            source_count = IRQ_MSI_VECTOR_BASE - 1U;
        }
        if (
            fdt->uart.irq_source >= IRQ_MSI_VECTOR_BASE
            || source_count < fdt->uart.irq_source
            || fdt->aia.imsic_num_ids < source_count
        ) {
            return false;
        }
        candidate.aia.active = true;
        candidate.aia.aplic_base = fdt->aia.aplic_base;
        candidate.aia.aplic_size = aplic_span;
        candidate.aia.aplic_num_sources = source_count;
        candidate.aia.imsic_num_ids = fdt->aia.imsic_num_ids;
        candidate.aia.imsic_base = fdt->aia.imsic_base;
        candidate.aia.imsic_size = imsic_span;
        candidate.aia.hart_count = 1U;
        candidate.aia.harts[0].hart_id = (uint64_t)boot_hart_id;
        candidate.aia.harts[0].imsic_file_index = (uint32_t)boot_file;
        candidate.aia.harts[0].imsic_page_base =
            fdt->aia.imsic_base + (uint64_t)(uint32_t)boot_file * SV39_PAGE_SIZE;

        /* Mirror hart & source summary into candidate.plic for shared callers. */
        candidate.plic.base = fdt->aia.aplic_base;
        candidate.plic.size = aplic_span;
        candidate.plic.supervisor_context = (uint32_t)boot_file;
        candidate.plic.source_count = source_count;
        candidate.plic.target_hart_id = (uint64_t)boot_hart_id;
        candidate.plic.hart_count = 1U;
        candidate.plic.harts[0].hart_id = (uint64_t)boot_hart_id;
        candidate.plic.harts[0].supervisor_context = (uint32_t)boot_file;

        for (size_t i = 0U; i < fdt->cpu_count; ++i) {
            int32_t file_idx = fdt->aia.hart_imsic_file[i];
            uint64_t hid = fdt->cpu_hart_ids[i];

            if (i == boot_cpu_index) {
                continue;
            }
            if (hid == (uint64_t)boot_hart_id) {
                return false;
            }
            if (file_idx < 0) {
                continue;
            }
            if (
                candidate.aia.hart_count >= FDT_MAX_CPUS
                || ((uint64_t)(uint32_t)file_idx + 1U) * SV39_PAGE_SIZE > imsic_span
            ) {
                return false;
            }
            for (size_t prev = 0U; prev < candidate.aia.hart_count; ++prev) {
                if (
                    candidate.aia.harts[prev].hart_id == hid
                    || candidate.aia.harts[prev].imsic_file_index == (uint32_t)file_idx
                ) {
                    return false;
                }
            }
            {
                size_t slot = candidate.aia.hart_count;

                candidate.aia.harts[slot].hart_id = hid;
                candidate.aia.harts[slot].imsic_file_index = (uint32_t)file_idx;
                candidate.aia.harts[slot].imsic_page_base =
                    fdt->aia.imsic_base + (uint64_t)(uint32_t)file_idx * SV39_PAGE_SIZE;
                candidate.aia.hart_count = slot + 1U;
                candidate.plic.harts[slot].hart_id = hid;
                candidate.plic.harts[slot].supervisor_context = (uint32_t)file_idx;
                candidate.plic.hart_count = slot + 1U;
            }
        }
    } else {
        if (
            (fdt->plic.base % SV39_PAGE_SIZE) != 0U
            || fdt->plic.size < PLIC_CONTEXT_OFFSET + PLIC_CONTEXT_STRIDE
            || !sv39_identity_range_valid(fdt->plic.base, fdt->plic.size)
            || ranges_overlap(uart_page_base, uart_span, fdt->plic.base, fdt->plic.size)
        ) {
            return false;
        }

        for (size_t i = 0; i < fdt->cpu_count; ++i) {
            if (fdt->cpu_hart_ids[i] == (uint64_t)boot_hart_id) {
                plic_ctx = fdt->plic.hart_s_contexts[i];
                boot_cpu_index = i;
                break;
            }
        }
        if (plic_ctx < 0) {
            /* Reject explicitly if boot hart lacks an S-mode PLIC context in FDT. */
            return false;
        }

        enable_offset = (uint64_t)PLIC_ENABLE_OFFSET
            + (uint64_t)(uint32_t)plic_ctx * (uint64_t)PLIC_ENABLE_CONTEXT_STRIDE;
        context_offset = (uint64_t)PLIC_CONTEXT_OFFSET
            + (uint64_t)(uint32_t)plic_ctx * (uint64_t)PLIC_CONTEXT_STRIDE;
        if (
            enable_offset + (uint64_t)PLIC_ENABLE_CONTEXT_STRIDE > (uint64_t)PLIC_CONTEXT_OFFSET
            || enable_offset + (uint64_t)PLIC_ENABLE_CONTEXT_STRIDE > fdt->plic.size
            || context_offset + (uint64_t)PLIC_CONTEXT_STRIDE > fdt->plic.size
        ) {
            return false;
        }

        source_count = fdt->plic.ndev;
        if (source_count < fdt->uart.irq_source) {
            return false;
        }
        if (source_count > PLATFORM_PLIC_MAX_SOURCES) {
            source_count = PLATFORM_PLIC_MAX_SOURCES;
        }

        candidate.plic.base = fdt->plic.base;
        candidate.plic.size = fdt->plic.size;
        candidate.plic.priority_page_base = fdt->plic.base;
        candidate.plic.enable_word_base = fdt->plic.base + enable_offset;
        candidate.plic.enable_page_base =
            candidate.plic.enable_word_base & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
        candidate.plic.context_page_base = fdt->plic.base + context_offset;
        candidate.plic.supervisor_context = (uint32_t)plic_ctx;
        candidate.plic.source_count = source_count;
        candidate.plic.target_hart_id = (uint64_t)boot_hart_id;
        candidate.plic.hart_count = 1U;
        candidate.plic.harts[0].hart_id = (uint64_t)boot_hart_id;
        candidate.plic.harts[0].supervisor_context = (uint32_t)plic_ctx;
        candidate.plic.harts[0].reserved = 0U;
        candidate.plic.harts[0].enable_word_base = candidate.plic.enable_word_base;
        candidate.plic.harts[0].enable_page_base = candidate.plic.enable_page_base;
        candidate.plic.harts[0].context_page_base = candidate.plic.context_page_base;
        for (size_t i = 0U; i < fdt->cpu_count; ++i) {
            int32_t s_ctx = fdt->plic.hart_s_contexts[i];
            uint64_t hid = fdt->cpu_hart_ids[i];
            uint64_t h_en_off;
            uint64_t h_ctx_off;

            if (i == boot_cpu_index) {
                continue;
            }
            if (hid == (uint64_t)boot_hart_id) {
                return false;
            }
            if (s_ctx < 0) {
                continue;
            }
            if (candidate.plic.hart_count >= FDT_MAX_CPUS) {
                return false;
            }
            for (size_t prev = 0U; prev < candidate.plic.hart_count; ++prev) {
                if (
                    candidate.plic.harts[prev].hart_id == hid
                    || candidate.plic.harts[prev].supervisor_context == (uint32_t)s_ctx
                ) {
                    return false;
                }
            }
            h_en_off = (uint64_t)PLIC_ENABLE_OFFSET
                + (uint64_t)(uint32_t)s_ctx * (uint64_t)PLIC_ENABLE_CONTEXT_STRIDE;
            h_ctx_off = (uint64_t)PLIC_CONTEXT_OFFSET
                + (uint64_t)(uint32_t)s_ctx * (uint64_t)PLIC_CONTEXT_STRIDE;
            if (
                h_en_off + (uint64_t)PLIC_ENABLE_CONTEXT_STRIDE > (uint64_t)PLIC_CONTEXT_OFFSET
                || h_en_off + (uint64_t)PLIC_ENABLE_CONTEXT_STRIDE > fdt->plic.size
                || h_ctx_off + (uint64_t)PLIC_CONTEXT_STRIDE > fdt->plic.size
            ) {
                return false;
            }
            {
                uint64_t h_en_word = fdt->plic.base + h_en_off;
                uint64_t h_en_page = h_en_word & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
                uint64_t h_ctx_page = fdt->plic.base + h_ctx_off;
                size_t slot = candidate.plic.hart_count;

                if (
                    !sv39_identity_range_valid(h_en_page, SV39_PAGE_SIZE)
                    || !sv39_identity_range_valid(h_ctx_page, SV39_PAGE_SIZE)
                ) {
                    return false;
                }
                candidate.plic.harts[slot].hart_id = hid;
                candidate.plic.harts[slot].supervisor_context = (uint32_t)s_ctx;
                candidate.plic.harts[slot].reserved = 0U;
                candidate.plic.harts[slot].enable_word_base = h_en_word;
                candidate.plic.harts[slot].enable_page_base = h_en_page;
                candidate.plic.harts[slot].context_page_base = h_ctx_page;
                candidate.plic.hart_count = slot + 1U;
            }
        }
    }

    candidate.from_fdt = true;
    copy_string(candidate.model, sizeof(candidate.model), fdt->model);
    copy_string(candidate.compatible, sizeof(candidate.compatible), fdt->compatible);

    candidate.uart.kind = fdt->uart.kind;
    candidate.uart.page_base = uart_page_base;
    candidate.uart.page_offset = uart_page_offset;
    candidate.uart.mapped_length = (uint32_t)uart_span;
    candidate.uart.irq_source = fdt->uart.irq_source;
    candidate.uart.reg_shift = fdt->uart.reg_shift;
    candidate.uart.reg_io_width = fdt->uart.reg_io_width;
    candidate.uart.clock_frequency = fdt->uart.clock_frequency;

    candidate.virtio_slot_count = 0U;
    candidate.device_irq_mask = 0U;
    for (size_t i = 0; i < fdt->virtio_slot_count; ++i) {
        const struct fdt_virtio_slot *s = &fdt->virtio_slots[i];

        if (
            (s->base % SV39_PAGE_SIZE) != 0U
            || s->size == 0U
            || s->size > SV39_PAGE_SIZE
            || !sv39_identity_range_valid(s->base, SV39_PAGE_SIZE)
            || ranges_overlap(s->base, SV39_PAGE_SIZE, uart_page_base, uart_span)
            || irq_controller_range_overlaps(&candidate, s->base, SV39_PAGE_SIZE)
        ) {
            return false;
        }
        for (size_t prev = 0; prev < candidate.virtio_slot_count; ++prev) {
            if (
                ranges_overlap(
                    s->base,
                    SV39_PAGE_SIZE,
                    candidate.virtio_slots[prev].base,
                    candidate.virtio_slots[prev].size
                )
            ) {
                return false;
            }
        }
        candidate.virtio_slots[candidate.virtio_slot_count].base = s->base;
        candidate.virtio_slots[candidate.virtio_slot_count].size = SV39_PAGE_SIZE;
        candidate.virtio_slots[candidate.virtio_slot_count].irq_source = s->irq_source;
        candidate.virtio_slots[candidate.virtio_slot_count].reserved = 0U;
        ++candidate.virtio_slot_count;
        if (
            s->irq_source >= 1U
            && s->irq_source <= IRQ_SOURCE_MAX
            && s->irq_source <= source_count
            && s->irq_source != candidate.uart.irq_source
        ) {
            candidate.device_irq_mask |= UINT64_C(1) << s->irq_source;
        }
    }

    /* Validate optional physical-board buses (PCIe ECAM/MMIO32, SiFive SPI SD, Cadence GEM). */
    if (fdt->pcie.present) {
        const struct fdt_pcie_info *p = &fdt->pcie;
        bool ok = (p->ecam_base % SV39_PAGE_SIZE) == 0U
            && (p->ecam_size % SV39_PAGE_SIZE) == 0U
            && p->ecam_size != 0U
            && p->ecam_size <= (UINT64_C(1) << 30)
            && sv39_identity_range_valid(p->ecam_base, p->ecam_size)
            && (p->mmio32_base % SV39_PAGE_SIZE) == 0U
            && (p->mmio32_size % SV39_PAGE_SIZE) == 0U
            && p->mmio32_size != 0U
            && p->mmio32_size <= (UINT64_C(1) << 30)
            && sv39_identity_range_valid(p->mmio32_base, p->mmio32_size)
            && !ranges_overlap(p->ecam_base, p->ecam_size, p->mmio32_base, p->mmio32_size)
            && !ranges_overlap(p->ecam_base, p->ecam_size, uart_page_base, uart_span)
            && !irq_controller_range_overlaps(&candidate, p->ecam_base, p->ecam_size)
            && !ranges_overlap(p->mmio32_base, p->mmio32_size, uart_page_base, uart_span)
            && !irq_controller_range_overlaps(&candidate, p->mmio32_base, p->mmio32_size);

        for (size_t i = 0U; ok && i < candidate.virtio_slot_count; ++i) {
            if (
                ranges_overlap(
                    p->ecam_base, p->ecam_size,
                    candidate.virtio_slots[i].base, candidate.virtio_slots[i].size
                )
                || ranges_overlap(
                    p->mmio32_base, p->mmio32_size,
                    candidate.virtio_slots[i].base, candidate.virtio_slots[i].size
                )
            ) {
                ok = false;
            }
        }
        if (ok) {
            candidate.pcie = *p;
            for (size_t i = 0U; i < 4U; ++i) {
                uint32_t irq = p->intx_irqs[i];

                if (
                    irq >= 1U
                    && irq <= IRQ_SOURCE_MAX
                    && irq <= source_count
                    && irq != candidate.uart.irq_source
                ) {
                    candidate.device_irq_mask |= UINT64_C(1) << irq;
                } else {
                    candidate.pcie.intx_irqs[i] = 0U;
                }
            }
        }
    }

    if (fdt->spi.present) {
        const struct fdt_spi_info *s = &fdt->spi;
        uint64_t span = s->size >= SV39_PAGE_SIZE
            ? ((s->size + SV39_PAGE_SIZE - 1U) & ~(uint64_t)(SV39_PAGE_SIZE - 1U))
            : SV39_PAGE_SIZE;
        bool ok = (s->base % SV39_PAGE_SIZE) == 0U
            && s->size != 0U
            && span <= 16U * SV39_PAGE_SIZE
            && sv39_identity_range_valid(s->base, span)
            && !ranges_overlap(s->base, span, uart_page_base, uart_span)
            && !irq_controller_range_overlaps(&candidate, s->base, span)
            && (!candidate.pcie.present
                || (!ranges_overlap(s->base, span, candidate.pcie.ecam_base, candidate.pcie.ecam_size)
                    && !ranges_overlap(s->base, span, candidate.pcie.mmio32_base, candidate.pcie.mmio32_size)));

        for (size_t i = 0U; ok && i < candidate.virtio_slot_count; ++i) {
            if (ranges_overlap(s->base, span, candidate.virtio_slots[i].base, candidate.virtio_slots[i].size)) {
                ok = false;
            }
        }
        if (ok) {
            candidate.spi = *s;
            candidate.spi.size = span;
            if (
                s->irq_source >= 1U
                && s->irq_source <= IRQ_SOURCE_MAX
                && s->irq_source <= source_count
                && s->irq_source != candidate.uart.irq_source
            ) {
                candidate.device_irq_mask |= UINT64_C(1) << s->irq_source;
            } else {
                candidate.spi.irq_source = 0U;
            }
        }
    }

    if (fdt->gem.present) {
        const struct fdt_gem_info *g = &fdt->gem;
        uint64_t span = g->size >= SV39_PAGE_SIZE
            ? ((g->size + SV39_PAGE_SIZE - 1U) & ~(uint64_t)(SV39_PAGE_SIZE - 1U))
            : SV39_PAGE_SIZE;
        bool ok = (g->base % SV39_PAGE_SIZE) == 0U
            && g->size != 0U
            && span <= 16U * SV39_PAGE_SIZE
            && sv39_identity_range_valid(g->base, span)
            && !ranges_overlap(g->base, span, uart_page_base, uart_span)
            && !irq_controller_range_overlaps(&candidate, g->base, span)
            && (!candidate.pcie.present
                || (!ranges_overlap(g->base, span, candidate.pcie.ecam_base, candidate.pcie.ecam_size)
                    && !ranges_overlap(g->base, span, candidate.pcie.mmio32_base, candidate.pcie.mmio32_size)))
            && (!candidate.spi.present
                || !ranges_overlap(g->base, span, candidate.spi.base, candidate.spi.size));

        for (size_t i = 0U; ok && i < candidate.virtio_slot_count; ++i) {
            if (ranges_overlap(g->base, span, candidate.virtio_slots[i].base, candidate.virtio_slots[i].size)) {
                ok = false;
            }
        }
        if (ok) {
            candidate.gem = *g;
            candidate.gem.size = span;
            if (
                g->irq_source >= 1U
                && g->irq_source <= IRQ_SOURCE_MAX
                && g->irq_source <= source_count
                && g->irq_source != candidate.uart.irq_source
            ) {
                candidate.device_irq_mask |= UINT64_C(1) << g->irq_source;
            } else {
                candidate.gem.irq_source = 0U;
            }
        }
    }

    candidate.timebase_hz = fdt->timebase_hz != 0U
        ? fdt->timebase_hz
        : (uint64_t)PLATFORM_DEFAULT_TIMEBASE_HZ;
    if (candidate.timebase_hz < 1000U || candidate.timebase_hz > PLATFORM_NS_PER_SEC) {
        return false;
    }

    for (size_t i = 0; i < fdt->cpu_count; ++i) {
        if (fdt->cpu_has_sv39[i]) {
            any_explicit_sv39 = true;
            break;
        }
    }
    candidate.sv39_cpu_count = 0U;
    bool all_usable_sv48 = true;
    bool all_usable_zicbom = true;
    uint32_t uniform_cbom_size = 0U;
    for (size_t i = 0; i < fdt->cpu_count && candidate.sv39_cpu_count < FDT_MAX_CPUS; ++i) {
        bool usable = (fdt->cpu_hart_ids[i] == (uint64_t)boot_hart_id)
            || (any_explicit_sv39
                ? fdt->cpu_has_sv39[i]
                : (use_aia
                    ? (fdt->aia.hart_imsic_file[i] >= 0)
                    : (fdt->plic.hart_s_contexts[i] >= 0)));

        if (usable) {
            candidate.sv39_hart_ids[candidate.sv39_cpu_count++] = fdt->cpu_hart_ids[i];
            if (!fdt->cpu_has_sv48[i]) {
                all_usable_sv48 = false;
            }
            if (!fdt->cpu_has_zicbom[i] || fdt->cpu_cbom_block_size[i] == 0U) {
                all_usable_zicbom = false;
            } else if (uniform_cbom_size == 0U) {
                uniform_cbom_size = fdt->cpu_cbom_block_size[i];
            } else if (uniform_cbom_size != fdt->cpu_cbom_block_size[i]) {
                all_usable_zicbom = false;
            }
        }
    }
    candidate.has_sv48 = (candidate.sv39_cpu_count > 0U) && all_usable_sv48;
    candidate.has_zicbom = (candidate.sv39_cpu_count > 0U)
        && all_usable_zicbom && uniform_cbom_size != 0U;
    candidate.cbom_block_size = candidate.has_zicbom ? uniform_cbom_size : 0U;
    candidate.mmu_mode = active_platform.mmu_mode != 0U ? active_platform.mmu_mode : 8U;
    if (candidate.sv39_cpu_count == 0U) {
        candidate.sv39_hart_ids[candidate.sv39_cpu_count++] = (uint64_t)boot_hart_id;
    }

    if (fdt->rtc.present) {
        uint64_t rbase = fdt->rtc.base & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
        uint64_t rspan = fdt->rtc.size >= SV39_PAGE_SIZE
            ? ((fdt->rtc.size + SV39_PAGE_SIZE - 1U) & ~(uint64_t)(SV39_PAGE_SIZE - 1U))
            : SV39_PAGE_SIZE;

        if (
            fdt->rtc.base != 0U
            && fdt->rtc.size != 0U
            && fdt->rtc.size <= 4U * SV39_PAGE_SIZE
            && sv39_identity_range_valid(rbase, rspan)
            && !ranges_overlap(rbase, rspan, uart_page_base, uart_span)
            && !irq_controller_range_overlaps(&candidate, rbase, rspan)
        ) {
            candidate.rtc = fdt->rtc;
        }
    }
    copy_bytes(&active_platform, &candidate, sizeof(active_platform));
    return true;
}

uint64_t platform_uart_physical_base(void)
{
    return active_platform.uart.page_base;
}

void platform_info_set_aia_msi_active(uint32_t active_count)
{
    __atomic_store_n(&active_platform.aia.msi_active, active_count, __ATOMIC_RELEASE);
}

void platform_info_inc_aia_msi_delivered(void)
{
    (void)__atomic_fetch_add(&active_platform.aia.msi_delivered, UINT64_C(1), __ATOMIC_RELAXED);
}

bool platform_has_aia(void)
{
    return active_platform.aia.active;
}

const struct platform_aia *platform_aia_info(void)
{
    return &active_platform.aia;
}

uint32_t platform_uart_page_offset(void)
{
    return active_platform.uart.page_offset;
}

uint64_t platform_uart_mapped_length(void)
{
    return (uint64_t)active_platform.uart.mapped_length;
}

uint32_t platform_uart_irq_source(void)
{
    return active_platform.uart.irq_source;
}

enum uart_kind platform_uart_kind(void)
{
    return active_platform.uart.kind;
}

uint32_t platform_uart_reg_shift(void)
{
    return active_platform.uart.reg_shift;
}

uint32_t platform_uart_reg_io_width(void)
{
    return active_platform.uart.reg_io_width;
}

uint64_t platform_plic_priority_page_base(void)
{
    return active_platform.plic.priority_page_base;
}

uint64_t platform_plic_enable_page_base(void)
{
    return active_platform.plic.enable_page_base;
}

uint64_t platform_plic_enable_word_base(void)
{
    return active_platform.plic.enable_word_base;
}

uint64_t platform_plic_context_page_base(void)
{
    return active_platform.plic.context_page_base;
}

uint32_t platform_plic_source_count(void)
{
    return active_platform.plic.source_count;
}

uint64_t platform_plic_target_hart_id(void)
{
    return active_platform.plic.target_hart_id;
}

size_t platform_plic_hart_count(void)
{
    return active_platform.plic.hart_count;
}

const struct platform_plic_hart_context *platform_plic_hart_context(
    size_t index
)
{
    if (index >= active_platform.plic.hart_count) {
        return NULL;
    }
    return &active_platform.plic.harts[index];
}

size_t platform_plic_hart_index_for_hart_id(uint64_t hart_id)
{
    for (size_t i = 0U; i < active_platform.plic.hart_count; ++i) {
        if (active_platform.plic.harts[i].hart_id == hart_id) {
            return i;
        }
    }
    return SIZE_MAX;
}

size_t platform_virtio_slot_count(void)
{
    return active_platform.virtio_slot_count;
}

const struct fdt_virtio_slot *platform_virtio_slot(size_t index)
{
    if (index >= active_platform.virtio_slot_count) {
        return NULL;
    }
    return &active_platform.virtio_slots[index];
}

uint64_t platform_virtio_irq_mask(void)
{
    return active_platform.device_irq_mask;
}

uint64_t platform_device_irq_mask(void)
{
    return active_platform.device_irq_mask;
}

const struct fdt_pcie_info *platform_pcie_info(void)
{
    return &active_platform.pcie;
}

const struct fdt_spi_info *platform_spi_info(void)
{
    return &active_platform.spi;
}

const struct fdt_gem_info *platform_gem_info(void)
{
    return &active_platform.gem;
}

uint64_t platform_timebase_hz(void)
{
    return active_platform.timebase_hz != 0U
        ? active_platform.timebase_hz
        : (uint64_t)PLATFORM_DEFAULT_TIMEBASE_HZ;
}

uint64_t platform_ticks_to_ns(uint64_t ticks)
{
    uint64_t hz = platform_timebase_hz();
    uint64_t sec = ticks / hz;
    uint64_t rem = ticks % hz;
    uint64_t rem_ns;

    if (sec > UINT64_MAX / (uint64_t)PLATFORM_NS_PER_SEC) {
        return UINT64_MAX;
    }
    /* rem < hz <= 1e9, so rem * 1e9 <= 1e18 < UINT64_MAX (1.84e19). */
    rem_ns = (rem * (uint64_t)PLATFORM_NS_PER_SEC) / hz;
    if (sec * (uint64_t)PLATFORM_NS_PER_SEC > UINT64_MAX - rem_ns) {
        return UINT64_MAX;
    }
    return sec * (uint64_t)PLATFORM_NS_PER_SEC + rem_ns;
}

uint64_t platform_ns_to_ticks_ceil(uint64_t ns)
{
    uint64_t hz = platform_timebase_hz();
    uint64_t sec = ns / (uint64_t)PLATFORM_NS_PER_SEC;
    uint64_t rem = ns % (uint64_t)PLATFORM_NS_PER_SEC;
    uint64_t rem_ticks;

    if (sec > UINT64_MAX / hz) {
        return UINT64_MAX;
    }
    /* rem < 1e9 and hz <= 1e9, so rem * hz + (1e9 - 1) <= 1e18 < UINT64_MAX. */
    rem_ticks = (rem * hz + ((uint64_t)PLATFORM_NS_PER_SEC - 1U))
        / (uint64_t)PLATFORM_NS_PER_SEC;
    if (sec * hz > UINT64_MAX - rem_ticks) {
        return UINT64_MAX;
    }
    return sec * hz + rem_ticks;
}

void platform_pack_console_config(
    const struct platform_uart *uart,
    uint64_t *word1_out,
    uint64_t *word2_out
)
{
    if (uart == NULL || word1_out == NULL || word2_out == NULL) {
        return;
    }
    console_config_pack(
        uart->page_base,
        uart->mapped_length,
        uart->irq_source,
        uart->kind,
        uart->reg_shift,
        uart->reg_io_width,
        uart->page_offset,
        word1_out,
        word2_out
    );
}

bool platform_unpack_console_config(
    uint64_t word1,
    uint64_t word2,
    struct platform_console_config *out
)
{
    return console_config_unpack(word1, word2, out);
}
