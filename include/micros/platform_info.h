#ifndef MICROS_PLATFORM_INFO_H
#define MICROS_PLATFORM_INFO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/console_config.h"
#include "micros/fdt.h"

enum {
    MICROS_PLATFORM_DEFAULT_TIMEBASE_HZ = 10000000,
    MICROS_PLATFORM_PLIC_MAX_SOURCES = 255,
    MICROS_PLATFORM_NS_PER_SEC = 1000000000,
};

struct micros_platform_uart {
    enum micros_uart_kind kind;
    uint64_t page_base;
    uint32_t page_offset;
    uint32_t mapped_length;
    uint32_t irq_source;
    uint32_t reg_shift;
    uint32_t reg_io_width;
    uint32_t clock_frequency;
};

struct micros_platform_plic_hart_context {
    uint64_t hart_id;
    uint32_t supervisor_context;
    uint32_t reserved;
    uint64_t enable_word_base;
    uint64_t enable_page_base;
    uint64_t context_page_base;
};

struct micros_platform_plic {
    uint64_t base;
    uint64_t size;
    uint64_t priority_page_base;
    uint64_t enable_page_base;
    uint64_t enable_word_base;
    uint64_t context_page_base;
    uint32_t supervisor_context;
    uint32_t source_count;
    uint64_t target_hart_id;
    size_t hart_count;
    struct micros_platform_plic_hart_context harts[MICROS_FDT_MAX_CPUS];
};

struct micros_platform_info {
    bool from_fdt;
    char model[MICROS_FDT_MAX_MODEL_LEN];
    char compatible[MICROS_FDT_MAX_MODEL_LEN];
    struct micros_platform_uart uart;
    struct micros_platform_plic plic;
    size_t virtio_slot_count;
    struct micros_fdt_virtio_slot virtio_slots[MICROS_FDT_MAX_VIRTIO_SLOTS];
    uint32_t virtio_irq_mask;
    uint64_t timebase_hz;
    size_t sv39_cpu_count;
    uint64_t sv39_hart_ids[MICROS_FDT_MAX_CPUS];
    struct micros_fdt_rtc_info rtc;
    uint64_t fdt_ram_bytes;
    uint64_t managed_ram_bytes;
    uint64_t clamped_ram_bytes;
};

const struct micros_platform_info *micros_platform_info(void);

void micros_platform_info_reset_defaults(void);

void micros_platform_info_set_memory_summary(
    uint64_t fdt_ram_bytes,
    uint64_t managed_ram_bytes,
    uint64_t clamped_ram_bytes
);

bool micros_platform_info_apply_fdt(
    const struct micros_fdt_platform_info *fdt,
    uintptr_t boot_hart_id
);

uint64_t micros_platform_uart_physical_base(void);
uint32_t micros_platform_uart_page_offset(void);
uint64_t micros_platform_uart_mapped_length(void);
uint32_t micros_platform_uart_irq_source(void);
enum micros_uart_kind micros_platform_uart_kind(void);
uint32_t micros_platform_uart_reg_shift(void);
uint32_t micros_platform_uart_reg_io_width(void);

uint64_t micros_platform_plic_priority_page_base(void);
uint64_t micros_platform_plic_enable_page_base(void);
uint64_t micros_platform_plic_enable_word_base(void);
uint64_t micros_platform_plic_context_page_base(void);
uint32_t micros_platform_plic_source_count(void);
uint64_t micros_platform_plic_target_hart_id(void);
size_t micros_platform_plic_hart_count(void);
const struct micros_platform_plic_hart_context *micros_platform_plic_hart_context(
    size_t index
);
size_t micros_platform_plic_hart_index_for_hart_id(uint64_t hart_id);

size_t micros_platform_virtio_slot_count(void);
const struct micros_fdt_virtio_slot *micros_platform_virtio_slot(size_t index);
uint32_t micros_platform_virtio_irq_mask(void);

uint64_t micros_platform_timebase_hz(void);
uint64_t micros_platform_ticks_to_ns(uint64_t ticks);
uint64_t micros_platform_ns_to_ticks_ceil(uint64_t ns);

void micros_platform_pack_console_config(
    const struct micros_platform_uart *uart,
    uint64_t *word1_out,
    uint64_t *word2_out
);

bool micros_platform_unpack_console_config(
    uint64_t word1,
    uint64_t word2,
    struct micros_platform_console_config *out
);

#endif
