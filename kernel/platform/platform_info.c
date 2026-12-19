#include "micros/platform_info.h"

#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"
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

static struct micros_platform_info active_platform = {
    .from_fdt = false,
    .model = "riscv-virtio,qemu",
    .compatible = "riscv-virtio",
    .uart = {
        .kind = MICROS_UART_KIND_NS16550A,
        .page_base = MICROS_TTY_UART_PHYSICAL_BASE,
        .page_offset = 0U,
        .mapped_length = (uint32_t)MICROS_TTY_UART_MAPPED_LENGTH,
        .irq_source = MICROS_TTY_UART_IRQ_SOURCE,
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
    .virtio_irq_mask = MICROS_IRQ_VIRTIO_MASK,
    .timebase_hz = MICROS_PLATFORM_DEFAULT_TIMEBASE_HZ,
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

const struct micros_platform_info *micros_platform_info(void)
{
    return &active_platform;
}

void micros_platform_info_reset_defaults(void)
{
    static const struct micros_platform_info defaults = {
        .from_fdt = false,
        .model = "riscv-virtio,qemu",
        .compatible = "riscv-virtio",
        .uart = {
            .kind = MICROS_UART_KIND_NS16550A,
            .page_base = MICROS_TTY_UART_PHYSICAL_BASE,
            .page_offset = 0U,
            .mapped_length = (uint32_t)MICROS_TTY_UART_MAPPED_LENGTH,
            .irq_source = MICROS_TTY_UART_IRQ_SOURCE,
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
        .virtio_irq_mask = MICROS_IRQ_VIRTIO_MASK,
        .timebase_hz = MICROS_PLATFORM_DEFAULT_TIMEBASE_HZ,
        .sv39_cpu_count = 1U,
        .sv39_hart_ids = {0U},
        .rtc = {false, 0U, 0U, 0U},
    };

    copy_bytes(&active_platform, &defaults, sizeof(active_platform));
}

void micros_platform_info_set_memory_summary(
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
        && base < MICROS_KERNEL_PHYSMAP_SIZE
        && size <= MICROS_KERNEL_PHYSMAP_SIZE - base;
}

static bool ranges_overlap(uint64_t a_base, uint64_t a_size, uint64_t b_base, uint64_t b_size)
{
    return a_base < b_base + b_size && b_base < a_base + a_size;
}

bool micros_platform_info_apply_fdt(
    const struct micros_fdt_platform_info *fdt,
    uintptr_t boot_hart_id
)
{
    static struct micros_platform_info candidate;
    int32_t plic_ctx = -1;
    uint64_t uart_page_base;
    uint32_t uart_page_offset;
    uint32_t uart_reg_span = 0U;
    uint64_t uart_span;
    uint64_t enable_offset;
    uint64_t context_offset;
    uint32_t source_count;
    bool any_explicit_sv39 = false;

    if (
        fdt == NULL
        || !fdt->has_uart
        || !fdt->has_plic
        || fdt->cpu_count > MICROS_FDT_MAX_CPUS
        || fdt->virtio_slot_count > MICROS_FDT_MAX_VIRTIO_SLOTS
    ) {
        return false;
    }
    zero_bytes(&candidate, sizeof(candidate));
    if (
        fdt->uart.base == 0U
        || fdt->uart.size == 0U
        || fdt->uart.size > UINT64_MAX - fdt->uart.base
        || fdt->uart.irq_source == 0U
        || fdt->uart.irq_source > MICROS_PLATFORM_PLIC_MAX_SOURCES
    ) {
        return false;
    }

    uart_page_base = fdt->uart.base & ~(uint64_t)(MICROS_SV39_PAGE_SIZE - 1U);
    uart_page_offset = (uint32_t)(fdt->uart.base & (MICROS_SV39_PAGE_SIZE - 1U));
    if (
        !micros_console_uart_geometry_valid(
            fdt->uart.kind,
            fdt->uart.reg_shift,
            fdt->uart.reg_io_width,
            uart_page_offset,
            &uart_reg_span
        )
        || fdt->uart.size < (uint64_t)uart_reg_span
        || !sv39_identity_range_valid(uart_page_base, MICROS_SV39_PAGE_SIZE)
    ) {
        return false;
    }
    uart_span = MICROS_SV39_PAGE_SIZE;

    if (
        (fdt->plic.base % MICROS_SV39_PAGE_SIZE) != 0U
        || fdt->plic.size < PLIC_CONTEXT_OFFSET + PLIC_CONTEXT_STRIDE
        || !sv39_identity_range_valid(fdt->plic.base, fdt->plic.size)
        || ranges_overlap(uart_page_base, uart_span, fdt->plic.base, fdt->plic.size)
    ) {
        return false;
    }

    size_t boot_cpu_index = fdt->cpu_count;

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
    if (source_count > MICROS_PLATFORM_PLIC_MAX_SOURCES) {
        source_count = MICROS_PLATFORM_PLIC_MAX_SOURCES;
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

    candidate.plic.base = fdt->plic.base;
    candidate.plic.size = fdt->plic.size;
    candidate.plic.priority_page_base = fdt->plic.base;
    candidate.plic.enable_word_base = fdt->plic.base + enable_offset;
    candidate.plic.enable_page_base =
        candidate.plic.enable_word_base & ~(uint64_t)(MICROS_SV39_PAGE_SIZE - 1U);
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
        if (candidate.plic.hart_count >= MICROS_FDT_MAX_CPUS) {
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
            uint64_t h_en_page = h_en_word & ~(uint64_t)(MICROS_SV39_PAGE_SIZE - 1U);
            uint64_t h_ctx_page = fdt->plic.base + h_ctx_off;
            size_t slot = candidate.plic.hart_count;

            if (
                !sv39_identity_range_valid(h_en_page, MICROS_SV39_PAGE_SIZE)
                || !sv39_identity_range_valid(h_ctx_page, MICROS_SV39_PAGE_SIZE)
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

    candidate.virtio_slot_count = 0U;
    candidate.virtio_irq_mask = 0U;
    for (size_t i = 0; i < fdt->virtio_slot_count; ++i) {
        const struct micros_fdt_virtio_slot *s = &fdt->virtio_slots[i];

        if (
            (s->base % MICROS_SV39_PAGE_SIZE) != 0U
            || s->size == 0U
            || s->size > MICROS_SV39_PAGE_SIZE
            || !sv39_identity_range_valid(s->base, MICROS_SV39_PAGE_SIZE)
            || ranges_overlap(s->base, MICROS_SV39_PAGE_SIZE, uart_page_base, uart_span)
            || ranges_overlap(s->base, MICROS_SV39_PAGE_SIZE, fdt->plic.base, fdt->plic.size)
        ) {
            return false;
        }
        for (size_t prev = 0; prev < candidate.virtio_slot_count; ++prev) {
            if (
                ranges_overlap(
                    s->base,
                    MICROS_SV39_PAGE_SIZE,
                    candidate.virtio_slots[prev].base,
                    candidate.virtio_slots[prev].size
                )
            ) {
                return false;
            }
        }
        candidate.virtio_slots[candidate.virtio_slot_count].base = s->base;
        candidate.virtio_slots[candidate.virtio_slot_count].size = MICROS_SV39_PAGE_SIZE;
        candidate.virtio_slots[candidate.virtio_slot_count].irq_source = s->irq_source;
        candidate.virtio_slots[candidate.virtio_slot_count].reserved = 0U;
        ++candidate.virtio_slot_count;
        if (
            s->irq_source >= 1U
            && s->irq_source <= 31U
            && s->irq_source <= source_count
            && s->irq_source != candidate.uart.irq_source
        ) {
            candidate.virtio_irq_mask |= UINT32_C(1) << s->irq_source;
        }
    }

    candidate.timebase_hz = fdt->timebase_hz != 0U
        ? fdt->timebase_hz
        : (uint64_t)MICROS_PLATFORM_DEFAULT_TIMEBASE_HZ;
    if (candidate.timebase_hz < 1000U || candidate.timebase_hz > MICROS_PLATFORM_NS_PER_SEC) {
        return false;
    }

    for (size_t i = 0; i < fdt->cpu_count; ++i) {
        if (fdt->cpu_has_sv39[i]) {
            any_explicit_sv39 = true;
            break;
        }
    }
    candidate.sv39_cpu_count = 0U;
    for (size_t i = 0; i < fdt->cpu_count && candidate.sv39_cpu_count < MICROS_FDT_MAX_CPUS; ++i) {
        bool usable = (fdt->cpu_hart_ids[i] == (uint64_t)boot_hart_id)
            || (any_explicit_sv39 ? fdt->cpu_has_sv39[i] : (fdt->plic.hart_s_contexts[i] >= 0));

        if (usable) {
            candidate.sv39_hart_ids[candidate.sv39_cpu_count++] = fdt->cpu_hart_ids[i];
        }
    }
    if (candidate.sv39_cpu_count == 0U) {
        candidate.sv39_hart_ids[candidate.sv39_cpu_count++] = (uint64_t)boot_hart_id;
    }

    candidate.rtc = fdt->rtc;
    copy_bytes(&active_platform, &candidate, sizeof(active_platform));
    return true;
}

uint64_t micros_platform_uart_physical_base(void)
{
    return active_platform.uart.page_base;
}

uint32_t micros_platform_uart_page_offset(void)
{
    return active_platform.uart.page_offset;
}

uint64_t micros_platform_uart_mapped_length(void)
{
    return (uint64_t)active_platform.uart.mapped_length;
}

uint32_t micros_platform_uart_irq_source(void)
{
    return active_platform.uart.irq_source;
}

enum micros_uart_kind micros_platform_uart_kind(void)
{
    return active_platform.uart.kind;
}

uint32_t micros_platform_uart_reg_shift(void)
{
    return active_platform.uart.reg_shift;
}

uint32_t micros_platform_uart_reg_io_width(void)
{
    return active_platform.uart.reg_io_width;
}

uint64_t micros_platform_plic_priority_page_base(void)
{
    return active_platform.plic.priority_page_base;
}

uint64_t micros_platform_plic_enable_page_base(void)
{
    return active_platform.plic.enable_page_base;
}

uint64_t micros_platform_plic_enable_word_base(void)
{
    return active_platform.plic.enable_word_base;
}

uint64_t micros_platform_plic_context_page_base(void)
{
    return active_platform.plic.context_page_base;
}

uint32_t micros_platform_plic_source_count(void)
{
    return active_platform.plic.source_count;
}

uint64_t micros_platform_plic_target_hart_id(void)
{
    return active_platform.plic.target_hart_id;
}

size_t micros_platform_plic_hart_count(void)
{
    return active_platform.plic.hart_count;
}

const struct micros_platform_plic_hart_context *micros_platform_plic_hart_context(
    size_t index
)
{
    if (index >= active_platform.plic.hart_count) {
        return NULL;
    }
    return &active_platform.plic.harts[index];
}

size_t micros_platform_plic_hart_index_for_hart_id(uint64_t hart_id)
{
    for (size_t i = 0U; i < active_platform.plic.hart_count; ++i) {
        if (active_platform.plic.harts[i].hart_id == hart_id) {
            return i;
        }
    }
    return SIZE_MAX;
}

size_t micros_platform_virtio_slot_count(void)
{
    return active_platform.virtio_slot_count;
}

const struct micros_fdt_virtio_slot *micros_platform_virtio_slot(size_t index)
{
    if (index >= active_platform.virtio_slot_count) {
        return NULL;
    }
    return &active_platform.virtio_slots[index];
}

uint32_t micros_platform_virtio_irq_mask(void)
{
    return active_platform.virtio_irq_mask;
}

uint64_t micros_platform_timebase_hz(void)
{
    return active_platform.timebase_hz != 0U
        ? active_platform.timebase_hz
        : (uint64_t)MICROS_PLATFORM_DEFAULT_TIMEBASE_HZ;
}

uint64_t micros_platform_ticks_to_ns(uint64_t ticks)
{
    uint64_t hz = micros_platform_timebase_hz();
    uint64_t sec = ticks / hz;
    uint64_t rem = ticks % hz;
    uint64_t rem_ns;

    if (sec > UINT64_MAX / (uint64_t)MICROS_PLATFORM_NS_PER_SEC) {
        return UINT64_MAX;
    }
    /* rem < hz <= 1e9, so rem * 1e9 <= 1e18 < UINT64_MAX (1.84e19). */
    rem_ns = (rem * (uint64_t)MICROS_PLATFORM_NS_PER_SEC) / hz;
    if (sec * (uint64_t)MICROS_PLATFORM_NS_PER_SEC > UINT64_MAX - rem_ns) {
        return UINT64_MAX;
    }
    return sec * (uint64_t)MICROS_PLATFORM_NS_PER_SEC + rem_ns;
}

uint64_t micros_platform_ns_to_ticks_ceil(uint64_t ns)
{
    uint64_t hz = micros_platform_timebase_hz();
    uint64_t sec = ns / (uint64_t)MICROS_PLATFORM_NS_PER_SEC;
    uint64_t rem = ns % (uint64_t)MICROS_PLATFORM_NS_PER_SEC;
    uint64_t rem_ticks;

    if (sec > UINT64_MAX / hz) {
        return UINT64_MAX;
    }
    /* rem < 1e9 and hz <= 1e9, so rem * hz + (1e9 - 1) <= 1e18 < UINT64_MAX. */
    rem_ticks = (rem * hz + ((uint64_t)MICROS_PLATFORM_NS_PER_SEC - 1U))
        / (uint64_t)MICROS_PLATFORM_NS_PER_SEC;
    if (sec * hz > UINT64_MAX - rem_ticks) {
        return UINT64_MAX;
    }
    return sec * hz + rem_ticks;
}

void micros_platform_pack_console_config(
    const struct micros_platform_uart *uart,
    uint64_t *word1_out,
    uint64_t *word2_out
)
{
    if (uart == NULL || word1_out == NULL || word2_out == NULL) {
        return;
    }
    micros_console_config_pack(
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

bool micros_platform_unpack_console_config(
    uint64_t word1,
    uint64_t word2,
    struct micros_platform_console_config *out
)
{
    return micros_console_config_unpack(word1, word2, out);
}
