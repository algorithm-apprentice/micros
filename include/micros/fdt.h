#ifndef FDT_H
#define FDT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    FDT_MAX_BLOB_SIZE = 1024 * 1024,
    FDT_MAX_DEPTH = 32,
    FDT_MAX_MEMORY_RANGES = 16,
    FDT_MAX_RESERVATION_RANGES = 32,
    FDT_MAX_RESERVED_MEMORY_RANGES = 32,
    FDT_MAX_CPUS = 16,
    FDT_MAX_VIRTIO_SLOTS = 16,
    FDT_MAX_MODEL_LEN = 64,
};

enum uart_kind {
    UART_KIND_NONE = 0,
    UART_KIND_NS16550A = 1,
    UART_KIND_SIFIVE = 2,
    UART_KIND_DW_APB = 3,
};

struct fdt_range {
    uint64_t base;
    uint64_t size;
};

struct fdt_uart_info {
    enum uart_kind kind;
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    uint32_t reg_shift;
    uint32_t reg_io_width;
    uint32_t clock_frequency;
};

struct fdt_plic_info {
    uint64_t base;
    uint64_t size;
    uint32_t ndev;
    int32_t hart_s_contexts[FDT_MAX_CPUS];
};

struct fdt_aia_info {
    bool has_aplic;
    bool has_imsic;
    uint64_t aplic_base;
    uint64_t aplic_size;
    uint32_t aplic_num_sources;
    uint32_t aplic_phandle;
    uint32_t aplic_msi_parent;
    uint64_t imsic_base;
    uint64_t imsic_size;
    uint32_t imsic_num_ids;
    uint32_t imsic_phandle;
    int32_t hart_imsic_file[FDT_MAX_CPUS];
};

struct fdt_virtio_slot {
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    uint32_t reserved;
};

struct fdt_rtc_info {
    bool present;
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
};

struct fdt_pcie_info {
    bool present;
    bool has_msi;
    uint64_t ecam_base;
    uint64_t ecam_size;
    uint64_t mmio32_base;
    uint64_t mmio32_size;
    uint8_t bus_start;
    uint8_t bus_end;
    uint32_t msi_parent;
    uint32_t intx_irqs[4];
};

struct fdt_spi_info {
    bool present;
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    uint32_t chip_select;
};

struct fdt_gem_info {
    bool present;
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    bool has_mac;
    uint8_t mac[6];
};

struct fdt_platform_info {
    char model[FDT_MAX_MODEL_LEN];
    char compatible[FDT_MAX_MODEL_LEN];
    uint64_t timebase_hz;
    size_t cpu_count;
    uint64_t cpu_hart_ids[FDT_MAX_CPUS];
    bool cpu_has_sv39[FDT_MAX_CPUS];
    bool cpu_has_sv48[FDT_MAX_CPUS];
    bool cpu_has_zicbom[FDT_MAX_CPUS];
    uint32_t cpu_cbom_block_size[FDT_MAX_CPUS];
    uint32_t cpu_intc_phandles[FDT_MAX_CPUS];
    bool has_zicbom;
    uint32_t cbom_block_size;
    bool has_uart;
    struct fdt_uart_info uart;
    bool has_plic;
    struct fdt_plic_info plic;
    bool has_aia;
    struct fdt_aia_info aia;
    size_t virtio_slot_count;
    struct fdt_virtio_slot virtio_slots[FDT_MAX_VIRTIO_SLOTS];
    struct fdt_rtc_info rtc;
    struct fdt_pcie_info pcie;
    struct fdt_spi_info spi;
    struct fdt_gem_info gem;
};

struct fdt_memory_map {
    uint32_t blob_size;
    uint32_t address_cells;
    uint32_t size_cells;
    size_t memory_range_count;
    size_t reservation_range_count;
    size_t reserved_memory_range_count;
    struct fdt_range memory_ranges[FDT_MAX_MEMORY_RANGES];
    struct fdt_range
        reservation_ranges[FDT_MAX_RESERVATION_RANGES];
    struct fdt_range
        reserved_memory_ranges[FDT_MAX_RESERVED_MEMORY_RANGES];
    size_t cpu_count;
    uint64_t cpu_hart_ids[FDT_MAX_CPUS];
};

enum fdt_error {
    FDT_OK = 0,
    FDT_ERROR_ARGUMENT,
    FDT_ERROR_TRUNCATED,
    FDT_ERROR_MAGIC,
    FDT_ERROR_VERSION,
    FDT_ERROR_LAYOUT,
    FDT_ERROR_STRUCTURE,
    FDT_ERROR_STRING,
    FDT_ERROR_CELLS,
    FDT_ERROR_PROPERTY,
    FDT_ERROR_RANGE,
    FDT_ERROR_CAPACITY,
    FDT_ERROR_DEPTH,
    FDT_ERROR_NO_MEMORY,
};

enum fdt_error fdt_parse_memory_map(
    const void *blob,
    size_t available_size,
    struct fdt_memory_map *memory_map
);

enum fdt_error fdt_parse_platform(
    const void *blob,
    size_t available_size,
    struct fdt_memory_map *memory_map,
    struct fdt_platform_info *platform
);

const char *fdt_error_name(enum fdt_error error);

#endif
