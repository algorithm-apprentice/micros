#ifndef MICROS_FDT_H
#define MICROS_FDT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_FDT_MAX_BLOB_SIZE = 1024 * 1024,
    MICROS_FDT_MAX_DEPTH = 32,
    MICROS_FDT_MAX_MEMORY_RANGES = 16,
    MICROS_FDT_MAX_RESERVATION_RANGES = 32,
    MICROS_FDT_MAX_RESERVED_MEMORY_RANGES = 32,
    MICROS_FDT_MAX_CPUS = 16,
    MICROS_FDT_MAX_VIRTIO_SLOTS = 16,
    MICROS_FDT_MAX_MODEL_LEN = 64,
};

enum micros_uart_kind {
    MICROS_UART_KIND_NONE = 0,
    MICROS_UART_KIND_NS16550A = 1,
    MICROS_UART_KIND_SIFIVE = 2,
    MICROS_UART_KIND_DW_APB = 3,
};

struct micros_fdt_range {
    uint64_t base;
    uint64_t size;
};

struct micros_fdt_uart_info {
    enum micros_uart_kind kind;
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    uint32_t reg_shift;
    uint32_t reg_io_width;
    uint32_t clock_frequency;
};

struct micros_fdt_plic_info {
    uint64_t base;
    uint64_t size;
    uint32_t ndev;
    int32_t hart_s_contexts[MICROS_FDT_MAX_CPUS];
};

struct micros_fdt_virtio_slot {
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
    uint32_t reserved;
};

struct micros_fdt_rtc_info {
    bool present;
    uint64_t base;
    uint64_t size;
    uint32_t irq_source;
};

struct micros_fdt_platform_info {
    char model[MICROS_FDT_MAX_MODEL_LEN];
    char compatible[MICROS_FDT_MAX_MODEL_LEN];
    uint64_t timebase_hz;
    size_t cpu_count;
    uint64_t cpu_hart_ids[MICROS_FDT_MAX_CPUS];
    bool cpu_has_sv39[MICROS_FDT_MAX_CPUS];
    uint32_t cpu_intc_phandles[MICROS_FDT_MAX_CPUS];
    bool has_uart;
    struct micros_fdt_uart_info uart;
    bool has_plic;
    struct micros_fdt_plic_info plic;
    size_t virtio_slot_count;
    struct micros_fdt_virtio_slot virtio_slots[MICROS_FDT_MAX_VIRTIO_SLOTS];
    struct micros_fdt_rtc_info rtc;
};

struct micros_fdt_memory_map {
    uint32_t blob_size;
    uint32_t address_cells;
    uint32_t size_cells;
    size_t memory_range_count;
    size_t reservation_range_count;
    size_t reserved_memory_range_count;
    struct micros_fdt_range memory_ranges[MICROS_FDT_MAX_MEMORY_RANGES];
    struct micros_fdt_range
        reservation_ranges[MICROS_FDT_MAX_RESERVATION_RANGES];
    struct micros_fdt_range
        reserved_memory_ranges[MICROS_FDT_MAX_RESERVED_MEMORY_RANGES];
    size_t cpu_count;
    uint64_t cpu_hart_ids[MICROS_FDT_MAX_CPUS];
};

enum micros_fdt_error {
    MICROS_FDT_OK = 0,
    MICROS_FDT_ERROR_ARGUMENT,
    MICROS_FDT_ERROR_TRUNCATED,
    MICROS_FDT_ERROR_MAGIC,
    MICROS_FDT_ERROR_VERSION,
    MICROS_FDT_ERROR_LAYOUT,
    MICROS_FDT_ERROR_STRUCTURE,
    MICROS_FDT_ERROR_STRING,
    MICROS_FDT_ERROR_CELLS,
    MICROS_FDT_ERROR_PROPERTY,
    MICROS_FDT_ERROR_RANGE,
    MICROS_FDT_ERROR_CAPACITY,
    MICROS_FDT_ERROR_DEPTH,
    MICROS_FDT_ERROR_NO_MEMORY,
};

enum micros_fdt_error micros_fdt_parse_memory_map(
    const void *blob,
    size_t available_size,
    struct micros_fdt_memory_map *memory_map
);

enum micros_fdt_error micros_fdt_parse_platform(
    const void *blob,
    size_t available_size,
    struct micros_fdt_memory_map *memory_map,
    struct micros_fdt_platform_info *platform
);

const char *micros_fdt_error_name(enum micros_fdt_error error);

#endif
