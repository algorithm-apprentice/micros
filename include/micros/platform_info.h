#ifndef PLATFORM_INFO_H
#define PLATFORM_INFO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/console_config.h"
#include "micros/fdt.h"

enum {
    PLATFORM_DEFAULT_TIMEBASE_HZ = 10000000,
    PLATFORM_PLIC_MAX_SOURCES = 255,
    PLATFORM_NS_PER_SEC = 1000000000,
};

struct platform_uart {
    enum uart_kind kind;
    uint64_t page_base;
    uint32_t page_offset;
    uint32_t mapped_length;
    uint32_t irq_source;
    uint32_t reg_shift;
    uint32_t reg_io_width;
    uint32_t clock_frequency;
};

struct platform_plic_hart_context {
    uint64_t hart_id;
    uint32_t supervisor_context;
    uint32_t reserved;
    uint64_t enable_word_base;
    uint64_t enable_page_base;
    uint64_t context_page_base;
};

struct platform_plic {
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
    struct platform_plic_hart_context harts[FDT_MAX_CPUS];
};

struct platform_aia_hart {
    uint64_t hart_id;
    uint32_t imsic_file_index;
    uint32_t reserved;
    uint64_t imsic_page_base;
};

struct platform_aia {
    bool active;
    uint64_t aplic_base;
    uint64_t aplic_size;
    uint32_t aplic_num_sources;
    uint32_t imsic_num_ids;
    uint64_t imsic_base;
    uint64_t imsic_size;
    size_t hart_count;
    struct platform_aia_hart harts[FDT_MAX_CPUS];
    uint32_t msi_active;
    uint32_t msi_reserved;
    uint64_t msi_delivered;
};

struct platform_info {
    bool from_fdt;
    char model[FDT_MAX_MODEL_LEN];
    char compatible[FDT_MAX_MODEL_LEN];
    struct platform_uart uart;
    struct platform_plic plic;
    struct platform_aia aia;
    size_t virtio_slot_count;
    struct fdt_virtio_slot virtio_slots[FDT_MAX_VIRTIO_SLOTS];
    uint64_t device_irq_mask;
    uint64_t timebase_hz;
    size_t sv39_cpu_count;
    uint64_t sv39_hart_ids[FDT_MAX_CPUS];
    struct fdt_rtc_info rtc;
    struct fdt_pcie_info pcie;
    struct fdt_spi_info spi;
    struct fdt_gem_info gem;
    uint64_t fdt_ram_bytes;
    uint64_t managed_ram_bytes;
    uint64_t clamped_ram_bytes;
    uint32_t mmu_mode;        /* 8 = Sv39, 9 = Sv48 */
    uint32_t cbom_block_size; /* 0 = coherent/no Zicbom, else power-of-two bytes (e.g. 64) */
    bool has_sv48;
    bool has_zicbom;
};

const struct platform_info *platform_info(void);

void platform_info_reset_defaults(void);

void platform_info_set_mmu_mode(uint32_t mmu_mode);

void platform_info_set_aia_msi_active(uint32_t active_count);

void platform_info_inc_aia_msi_delivered(void);

bool platform_has_aia(void);

const struct platform_aia *platform_aia_info(void);

void platform_info_set_memory_summary(
    uint64_t fdt_ram_bytes,
    uint64_t managed_ram_bytes,
    uint64_t clamped_ram_bytes
);

void platform_info_exclude_bus_range(
    uint64_t physical_base,
    uint64_t size
);

bool platform_info_apply_fdt(
    const struct fdt_platform_info *fdt,
    uintptr_t boot_hart_id
);

uint64_t platform_uart_physical_base(void);
uint32_t platform_uart_page_offset(void);
uint64_t platform_uart_mapped_length(void);
uint32_t platform_uart_irq_source(void);
enum uart_kind platform_uart_kind(void);
uint32_t platform_uart_reg_shift(void);
uint32_t platform_uart_reg_io_width(void);

uint64_t platform_plic_priority_page_base(void);
uint64_t platform_plic_enable_page_base(void);
uint64_t platform_plic_enable_word_base(void);
uint64_t platform_plic_context_page_base(void);
uint32_t platform_plic_source_count(void);
uint64_t platform_plic_target_hart_id(void);
size_t platform_plic_hart_count(void);
const struct platform_plic_hart_context *platform_plic_hart_context(
    size_t index
);
size_t platform_plic_hart_index_for_hart_id(uint64_t hart_id);

size_t platform_virtio_slot_count(void);
const struct fdt_virtio_slot *platform_virtio_slot(size_t index);
uint64_t platform_virtio_irq_mask(void);
uint64_t platform_device_irq_mask(void);
const struct fdt_pcie_info *platform_pcie_info(void);
const struct fdt_spi_info *platform_spi_info(void);
const struct fdt_gem_info *platform_gem_info(void);

uint64_t platform_timebase_hz(void);
uint64_t platform_ticks_to_ns(uint64_t ticks);
uint64_t platform_ns_to_ticks_ceil(uint64_t ns);

void platform_pack_console_config(
    const struct platform_uart *uart,
    uint64_t *word1_out,
    uint64_t *word2_out
);

bool platform_unpack_console_config(
    uint64_t word1,
    uint64_t word2,
    struct platform_console_config *out
);

#endif
