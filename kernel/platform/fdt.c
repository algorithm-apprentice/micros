#include "micros/fdt.h"

#include <stdbool.h>
#include <stdint.h>

enum {
    FDT_HEADER_SIZE = 40,
    FDT_BEGIN_NODE = 1,
    FDT_END_NODE = 2,
    FDT_PROP = 3,
    FDT_NOP = 4,
    FDT_END = 9,
    FDT_MAX_PROPERTY_NAME_LENGTH = 31,
    FDT_MAX_ALIASES = 32,
    FDT_MAX_UART_CANDIDATES = 8,
    FDT_MAX_APLIC_CANDIDATES = 4,
    FDT_MAX_NODE_PATH = 96,
    FDT_RISCV_IRQ_S_EXT = 9,
};

#define FDT_MAGIC UINT32_C(0xd00dfeed)

enum {
    FDT_NODE_CHILDREN_STARTED = 1U << 0,
    FDT_NODE_NAME_IS_MEMORY = 1U << 1,
    FDT_NODE_HAS_DEVICE_TYPE = 1U << 2,
    FDT_NODE_DEVTYPE_MEMORY = 1U << 3,
    FDT_NODE_DEVTYPE_CPU = 1U << 4,
    FDT_NODE_HAS_STATUS = 1U << 5,
    FDT_NODE_STATUS_OK = 1U << 6,
    FDT_NODE_IS_RESERVED_MEMORY = 1U << 7,
    FDT_NODE_IS_RESERVED_CHILD = 1U << 8,
    FDT_NODE_IS_CPUS = 1U << 9,
    FDT_NODE_IS_CPU_CHILD = 1U << 10,
    FDT_NODE_IS_CPU_INTC = 1U << 11,
    FDT_NODE_IS_CHOSEN = 1U << 12,
    FDT_NODE_IS_ALIASES = 1U << 13,
    FDT_NODE_HAS_REG = 1U << 14,
    FDT_NODE_HAS_ADDR_CELLS = 1U << 15,
    FDT_NODE_HAS_SIZE_CELLS = 1U << 16,
    FDT_NODE_HAS_RANGES = 1U << 17,
    FDT_NODE_CPU_HAS_SV39 = 1U << 18,
    FDT_NODE_NON_IDENTITY_BUS = 1U << 19,
    FDT_NODE_HAS_COMPAT = 1U << 20,
    FDT_NODE_HAS_IRQ = 1U << 21,
    FDT_NODE_HAS_REG_SHIFT = 1U << 22,
    FDT_NODE_HAS_REG_IO_WIDTH = 1U << 23,
    FDT_NODE_HAS_NDEV = 1U << 24,
    FDT_NODE_HAS_PHANDLE = 1U << 25,
    FDT_NODE_IS_SPI_CONTROLLER = 1U << 26,
    FDT_NODE_HAS_MMC_SLOT = 1U << 27,
    FDT_NODE_CPU_HAS_SV48 = 1U << 28,
    FDT_NODE_CPU_HAS_ZICBOM = 1U << 29,
};

struct fdt_view {
    const uint8_t *blob;
    size_t total_size;
    size_t structure_offset;
    size_t structure_size;
    size_t strings_offset;
    size_t strings_size;
    size_t reservation_offset;
};

struct fdt_node {
    const uint8_t *name_ptr;
    const uint8_t *reg_value;
    const uint8_t *compat_value;
    const uint8_t *irq_value;
    uint32_t name_length;
    uint32_t reg_length;
    uint32_t compat_length;
    uint32_t irq_length;
    uint32_t ranges_length;
    uint32_t flags;
    uint8_t address_cells;
    uint8_t size_cells;
    uint8_t bus_address_cells;
    uint8_t bus_size_cells;
    uint32_t aux0; /* cpu: intc_phandle | intc: phandle | uart: reg_shift | plic: ndev | aplic/imsic: num */
    uint32_t aux1; /* uart: reg_io_width | cpu: cbom_block_size | aplic: interrupt-cells */
    uint32_t aux2; /* uart: clock_frequency */
    uint32_t phandle;
    uint32_t msi_parent;
};

struct fdt_aplic_candidate {
    uint64_t base;
    uint64_t size;
    uint32_t num_sources;
    uint32_t phandle;
    uint32_t msi_parent;
    uint32_t interrupt_cells;
};

struct fdt_alias_entry {
    const char *name;
    const uint8_t *target;
    uint32_t target_length;
};

struct fdt_uart_candidate {
    struct fdt_uart_info info;
    char path[FDT_MAX_NODE_PATH];
};

struct fdt_parser {
    struct fdt_view view;
    struct fdt_memory_map *memory_map;
    struct fdt_platform_info *platform;
    struct fdt_node nodes[FDT_MAX_DEPTH];
    size_t depth;
    bool saw_root;
    bool root_closed;
    bool saw_reserved_memory;
    const uint8_t *stdout_path;
    uint32_t stdout_path_length;
    const uint8_t *plic_irq_ext;
    uint32_t plic_irq_ext_length;
    const uint8_t *imsic_irq_ext;
    uint32_t imsic_irq_ext_length;
    const uint8_t *pcie_imap_value;
    uint32_t pcie_imap_length;
    const uint8_t *pcie_imap_mask_value;
    uint32_t pcie_imap_mask_length;
    const uint8_t *ranges_value;
    uint32_t ranges_length;
    size_t ranges_depth;
    const uint8_t *imap_value;
    uint32_t imap_length;
    size_t imap_depth;
    const uint8_t *imap_mask_value;
    uint32_t imap_mask_length;
    size_t imap_mask_depth;
    const uint8_t *bus_range_value;
    uint32_t bus_range_length;
    size_t bus_range_depth;
    const uint8_t *mac_value;
    uint32_t mac_length;
    size_t mac_depth;
    size_t alias_count;
    struct fdt_alias_entry aliases[FDT_MAX_ALIASES];
    size_t uart_candidate_count;
    struct fdt_uart_candidate uart_candidates[FDT_MAX_UART_CANDIDATES];
    size_t aplic_candidate_count;
    struct fdt_aplic_candidate aplic_candidates[FDT_MAX_APLIC_CANDIDATES];
};

static uint32_t read_be32(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24)
        | ((uint32_t)bytes[1] << 16)
        | ((uint32_t)bytes[2] << 8)
        | (uint32_t)bytes[3];
}

static uint64_t read_be64(const uint8_t *bytes)
{
    return ((uint64_t)read_be32(bytes) << 32)
        | (uint64_t)read_be32(bytes + 4);
}

static void zero_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;

    for (size_t i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

static bool add_size(size_t left, size_t right, size_t *result)
{
    if (right > SIZE_MAX - left) {
        return false;
    }
    *result = left + right;
    return true;
}

static bool align_size(size_t value, size_t alignment, size_t *result)
{
    size_t mask = alignment - 1;
    size_t adjusted;

    if (!add_size(value, mask, &adjusted)) {
        return false;
    }
    *result = adjusted & ~mask;
    return true;
}

static bool bytes_equal(
    const uint8_t *bytes,
    size_t length,
    const char *expected
)
{
    size_t index = 0;

    while (expected[index] != '\0') {
        if (index >= length || bytes[index] != (uint8_t)expected[index]) {
            return false;
        }
        ++index;
    }
    return index == length;
}

static bool property_name_equal(const char *actual, const char *expected)
{
    size_t index = 0;

    while (actual[index] != '\0' && expected[index] != '\0') {
        if (actual[index] != expected[index]) {
            return false;
        }
        ++index;
    }
    return actual[index] == expected[index];
}

static bool node_basename_equal(
    const uint8_t *name,
    size_t length,
    const char *expected
)
{
    size_t index = 0;

    while (
        index < length
        && name[index] != (uint8_t)'@'
        && expected[index] != '\0'
    ) {
        if (name[index] != (uint8_t)expected[index]) {
            return false;
        }
        ++index;
    }
    return expected[index] == '\0'
        && (index == length || name[index] == (uint8_t)'@');
}

static bool stringlist_contains(
    const uint8_t *value,
    size_t length,
    const char *expected
)
{
    size_t start = 0;

    if (value == NULL || length == 0) {
        return false;
    }
    while (start < length) {
        size_t end = start;

        while (end < length && value[end] != 0) {
            ++end;
        }
        if (end < length && bytes_equal(value + start, end - start, expected)) {
            return true;
        }
        start = end + 1;
    }
    return false;
}

static void copy_first_string(
    char *dst,
    size_t dst_cap,
    const uint8_t *value,
    size_t length
)
{
    size_t i = 0;

    if (dst == NULL || dst_cap == 0) {
        return;
    }
    while (i + 1 < dst_cap && i < length && value[i] != 0) {
        dst[i] = (char)value[i];
        ++i;
    }
    dst[i] = '\0';
}

static void build_current_node_path(
    const struct fdt_parser *parser,
    char *out,
    size_t out_cap
)
{
    size_t pos = 0;

    if (out_cap == 0) {
        return;
    }
    if (parser->depth <= 1) {
        if (out_cap >= 2) {
            out[0] = '/';
            out[1] = '\0';
        } else {
            out[0] = '\0';
        }
        return;
    }
    for (size_t d = 1; d < parser->depth; ++d) {
        const struct fdt_node *n = &parser->nodes[d];

        if (pos + 1 >= out_cap) {
            break;
        }
        out[pos++] = '/';
        for (uint32_t j = 0; j < n->name_length && pos + 1 < out_cap; ++j) {
            out[pos++] = (char)n->name_ptr[j];
        }
    }
    out[pos] = '\0';
}

static enum fdt_error validate_header(
    const void *blob,
    size_t available_size,
    struct fdt_view *view
)
{
    const uint8_t *bytes = blob;
    uint32_t version;
    uint32_t last_compatible_version;
    size_t structure_end;
    size_t strings_end;

    if (available_size < FDT_HEADER_SIZE) {
        return FDT_ERROR_TRUNCATED;
    }
    if (((uintptr_t)blob & (uintptr_t)7) != 0) {
        return FDT_ERROR_LAYOUT;
    }
    if (read_be32(bytes) != FDT_MAGIC) {
        return FDT_ERROR_MAGIC;
    }

    view->blob = bytes;
    view->total_size = read_be32(bytes + 4);
    view->structure_offset = read_be32(bytes + 8);
    view->strings_offset = read_be32(bytes + 12);
    view->reservation_offset = read_be32(bytes + 16);
    version = read_be32(bytes + 20);
    last_compatible_version = read_be32(bytes + 24);
    view->strings_size = read_be32(bytes + 32);
    view->structure_size = read_be32(bytes + 36);

    if (
        view->total_size < FDT_HEADER_SIZE
        || view->total_size > available_size
        || view->total_size > FDT_MAX_BLOB_SIZE
    ) {
        return FDT_ERROR_TRUNCATED;
    }
    if (
        version < 17
        || last_compatible_version > 17
        || last_compatible_version > version
    ) {
        return FDT_ERROR_VERSION;
    }
    if (
        (view->reservation_offset & 7U) != 0
        || (view->structure_offset & 3U) != 0
        || view->reservation_offset < FDT_HEADER_SIZE
        || view->reservation_offset >= view->structure_offset
        || view->structure_offset >= view->strings_offset
        || view->structure_size < sizeof(uint32_t)
        || view->strings_size == 0
    ) {
        return FDT_ERROR_LAYOUT;
    }
    if (
        !add_size(
            view->structure_offset,
            view->structure_size,
            &structure_end
        )
        || !add_size(
            view->strings_offset,
            view->strings_size,
            &strings_end
        )
        || structure_end > view->strings_offset
        || strings_end > view->total_size
    ) {
        return FDT_ERROR_LAYOUT;
    }
    return FDT_OK;
}

static enum fdt_error append_range(
    struct fdt_range *ranges,
    size_t *count,
    size_t capacity,
    uint64_t base,
    uint64_t size
)
{
    if (size == 0 || size > UINT64_MAX - base) {
        return FDT_ERROR_RANGE;
    }
    if (*count >= capacity) {
        return FDT_ERROR_CAPACITY;
    }
    ranges[*count].base = base;
    ranges[*count].size = size;
    ++*count;
    return FDT_OK;
}

static enum fdt_error parse_reservation_map(
    const struct fdt_view *view,
    struct fdt_memory_map *memory_map
)
{
    size_t cursor = view->reservation_offset;

    while (cursor < view->structure_offset) {
        uint64_t base;
        uint64_t size;
        enum fdt_error error;

        if (view->structure_offset - cursor < 16) {
            return FDT_ERROR_LAYOUT;
        }
        base = read_be64(view->blob + cursor);
        size = read_be64(view->blob + cursor + 8);
        cursor += 16;
        if (base == 0 && size == 0) {
            return FDT_OK;
        }
        error = append_range(
            memory_map->reservation_ranges,
            &memory_map->reservation_range_count,
            FDT_MAX_RESERVATION_RANGES,
            base,
            size
        );
        if (error != FDT_OK) {
            return error;
        }
    }
    return FDT_ERROR_LAYOUT;
}

static enum fdt_error read_property_name(
    const struct fdt_view *view,
    uint32_t name_offset,
    const char **name
)
{
    const uint8_t *strings;
    size_t available;
    size_t length;

    if (name_offset >= view->strings_size) {
        return FDT_ERROR_STRING;
    }
    strings = view->blob + view->strings_offset;
    available = view->strings_size - name_offset;
    for (
        length = 0;
        length < available && length <= FDT_MAX_PROPERTY_NAME_LENGTH;
        ++length
    ) {
        if (strings[name_offset + length] == 0) {
            if (length == 0) {
                return FDT_ERROR_STRING;
            }
            *name = (const char *)(strings + name_offset);
            return FDT_OK;
        }
    }
    return FDT_ERROR_STRING;
}

static enum fdt_error read_cells(
    const uint8_t *value,
    uint32_t cells,
    uint64_t *result
)
{
    if (cells == 1) {
        *result = read_be32(value);
        return FDT_OK;
    }
    if (cells == 2) {
        *result = read_be64(value);
        return FDT_OK;
    }
    return FDT_ERROR_CELLS;
}

static bool parse_first_reg_tuple(
    const uint8_t *value,
    size_t length,
    uint32_t address_cells,
    uint32_t size_cells,
    uint64_t *base_out,
    uint64_t *size_out
)
{
    size_t tuple_size;
    uint64_t base = 0;
    uint64_t size = 0;

    if (
        value == NULL
        || (address_cells != 1U && address_cells != 2U)
        || (size_cells != 1U && size_cells != 2U)
    ) {
        return false;
    }
    tuple_size = (size_t)(address_cells + size_cells) * sizeof(uint32_t);
    if (length < tuple_size || (length % tuple_size) != 0U) {
        return false;
    }
    if (
        read_cells(value, address_cells, &base) != FDT_OK
        || read_cells(
            value + (size_t)address_cells * sizeof(uint32_t),
            size_cells,
            &size
        ) != FDT_OK
        || size == 0U
        || size > UINT64_MAX - base
    ) {
        return false;
    }
    *base_out = base;
    *size_out = size;
    return true;
}

static enum fdt_error parse_reg_ranges(
    const uint8_t *value,
    size_t length,
    uint32_t address_cells,
    uint32_t size_cells,
    struct fdt_range *ranges,
    size_t *count,
    size_t capacity,
    bool store_ranges
)
{
    size_t tuple_cells;
    size_t tuple_size;
    size_t cursor;

    if (
        (address_cells != 1 && address_cells != 2)
        || (size_cells != 1 && size_cells != 2)
    ) {
        return FDT_ERROR_CELLS;
    }
    tuple_cells = address_cells + size_cells;
    tuple_size = tuple_cells * sizeof(uint32_t);
    if (length == 0 || length % tuple_size != 0) {
        return FDT_ERROR_PROPERTY;
    }

    for (cursor = 0; cursor < length; cursor += tuple_size) {
        uint64_t base;
        uint64_t size;
        enum fdt_error error;

        error = read_cells(value + cursor, address_cells, &base);
        if (error != FDT_OK) {
            return error;
        }
        error = read_cells(
            value + cursor + (address_cells * sizeof(uint32_t)),
            size_cells,
            &size
        );
        if (error != FDT_OK) {
            return error;
        }
        if (store_ranges) {
            error = append_range(ranges, count, capacity, base, size);
            if (error != FDT_OK) {
                return error;
            }
        } else if (size == 0 || size > UINT64_MAX - base) {
            return FDT_ERROR_RANGE;
        }
    }
    return FDT_OK;
}

static enum fdt_error parse_strict_cell_property(
    const uint8_t *value,
    size_t length,
    struct fdt_node *node,
    uint32_t present_flag,
    uint8_t *cells_out
)
{
    uint32_t cells;

    if ((node->flags & present_flag) != 0U || length != sizeof(uint32_t)) {
        return FDT_ERROR_PROPERTY;
    }
    cells = read_be32(value);
    node->flags |= present_flag;
    if (cells != 1U && cells != 2U) {
        return FDT_ERROR_CELLS;
    }
    *cells_out = (uint8_t)cells;
    return FDT_OK;
}

static bool isa_string_has_token(const uint8_t *isa, size_t len, const char *tok)
{
    size_t tlen = 0U;
    size_t i = 0U;

    while (tok[tlen] != '\0') {
        ++tlen;
    }
    if (tlen == 0U || len < tlen) {
        return false;
    }
    while (i < len) {
        size_t s = i;
        while (i < len && isa[i] != '_' && isa[i] != 0) {
            ++i;
        }
        size_t clen = i - s;
        if (clen == tlen) {
            bool eq = true;
            for (size_t k = 0U; k < tlen; ++k) {
                uint8_t c = isa[s + k];
                if (c >= 'A' && c <= 'Z') {
                    c = (uint8_t)(c - 'A' + 'a');
                }
                if (c != (uint8_t)tok[k]) {
                    eq = false;
                    break;
                }
            }
            if (eq) {
                return true;
            }
        }
        if (i < len && isa[i] == '_') {
            ++i;
        } else {
            break;
        }
    }
    return false;
}

static bool cbom_block_size_is_valid(uint32_t sz)
{
    return sz >= 16U && sz <= 4096U && (sz & (sz - 1U)) == 0U;
}

static enum fdt_error handle_property(
    struct fdt_parser *parser,
    const char *name,
    const uint8_t *value,
    size_t length
)
{
    struct fdt_node *node = &parser->nodes[parser->depth - 1];

    if ((node->flags & FDT_NODE_CHILDREN_STARTED) != 0U) {
        return FDT_ERROR_STRUCTURE;
    }

    if (parser->depth == 1) {
        if (property_name_equal(name, "#address-cells")) {
            enum fdt_error err = parse_strict_cell_property(
                value, length, node, FDT_NODE_HAS_ADDR_CELLS, &node->address_cells
            );
            if (err == FDT_OK) {
                node->bus_address_cells = node->address_cells;
            }
            return err;
        }
        if (property_name_equal(name, "#size-cells")) {
            enum fdt_error err = parse_strict_cell_property(
                value, length, node, FDT_NODE_HAS_SIZE_CELLS, &node->size_cells
            );
            if (err == FDT_OK) {
                node->bus_size_cells = node->size_cells;
            }
            return err;
        }
        if (parser->platform != NULL) {
            if (property_name_equal(name, "model")) {
                copy_first_string(
                    parser->platform->model,
                    sizeof(parser->platform->model),
                    value,
                    length
                );
            } else if (property_name_equal(name, "compatible")) {
                copy_first_string(
                    parser->platform->compatible,
                    sizeof(parser->platform->compatible),
                    value,
                    length
                );
            }
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_IS_CPUS) != 0U) {
        if (property_name_equal(name, "#address-cells")) {
            return parse_strict_cell_property(
                value, length, node, FDT_NODE_HAS_ADDR_CELLS, &node->address_cells
            );
        }
        if (
            parser->platform != NULL
            && property_name_equal(name, "timebase-frequency")
        ) {
            if (length == sizeof(uint32_t)) {
                parser->platform->timebase_hz = (uint64_t)read_be32(value);
            } else if (length == sizeof(uint64_t)) {
                parser->platform->timebase_hz = read_be64(value);
            }
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_IS_CPU_CHILD) != 0U) {
        if (property_name_equal(name, "device_type")) {
            if (
                (node->flags & FDT_NODE_HAS_DEVICE_TYPE) != 0U
                || length == 0
                || value[length - 1] != 0
            ) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_DEVICE_TYPE;
            if (bytes_equal(value, length - 1, "cpu")) {
                node->flags |= FDT_NODE_DEVTYPE_CPU;
            }
        } else if (property_name_equal(name, "status")) {
            if (
                (node->flags & FDT_NODE_HAS_STATUS) != 0U
                || length == 0
                || value[length - 1] != 0
            ) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_STATUS;
            if (
                bytes_equal(value, length - 1, "ok")
                || bytes_equal(value, length - 1, "okay")
            ) {
                node->flags |= FDT_NODE_STATUS_OK;
            } else {
                node->flags &= ~FDT_NODE_STATUS_OK;
            }
        } else if (property_name_equal(name, "reg")) {
            if ((node->flags & FDT_NODE_HAS_REG) != 0U) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_REG;
            node->reg_value = value;
            node->reg_length = (uint32_t)length;
        } else if (
            parser->platform != NULL
            && property_name_equal(name, "mmu-type")
            && length > 0
            && value[length - 1] == 0
        ) {
            if (bytes_equal(value, length - 1, "riscv,sv39")) {
                node->flags |= FDT_NODE_CPU_HAS_SV39;
            } else if (
                bytes_equal(value, length - 1, "riscv,sv48")
                || bytes_equal(value, length - 1, "riscv,sv57")
            ) {
                node->flags |= FDT_NODE_CPU_HAS_SV39 | FDT_NODE_CPU_HAS_SV48;
            }
        } else if (
            parser->platform != NULL
            && property_name_equal(name, "riscv,isa")
            && length > 1
            && value[length - 1] == 0
        ) {
            if (isa_string_has_token(value, length - 1, "zicbom")) {
                node->flags |= FDT_NODE_CPU_HAS_ZICBOM;
            }
        } else if (
            parser->platform != NULL
            && property_name_equal(name, "riscv,isa-extensions")
            && length > 1
            && value[length - 1] == 0
        ) {
            if (stringlist_contains(value, length, "zicbom")) {
                node->flags |= FDT_NODE_CPU_HAS_ZICBOM;
            }
        } else if (
            parser->platform != NULL
            && property_name_equal(name, "riscv,cbom-block-size")
            && length == sizeof(uint32_t)
        ) {
            uint32_t cbs = read_be32(value);
            if (cbom_block_size_is_valid(cbs)) {
                node->aux1 = cbs;
            }
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_IS_CPU_INTC) != 0U) {
        if (parser->platform != NULL) {
            if (property_name_equal(name, "compatible")) {
                node->flags |= FDT_NODE_HAS_COMPAT;
                node->compat_value = value;
                node->compat_length = (uint32_t)length;
            } else if (
                (property_name_equal(name, "phandle")
                    || property_name_equal(name, "linux,phandle"))
                && length == sizeof(uint32_t)
            ) {
                node->flags |= FDT_NODE_HAS_PHANDLE;
                node->aux0 = read_be32(value);
            }
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_IS_CHOSEN) != 0U) {
        if (
            parser->platform != NULL
            && property_name_equal(name, "stdout-path")
            && length > 1
            && value[length - 1] == 0
        ) {
            parser->stdout_path = value;
            parser->stdout_path_length = (uint32_t)(length - 1);
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_IS_ALIASES) != 0U) {
        if (
            parser->platform != NULL
            && parser->alias_count < FDT_MAX_ALIASES
            && length > 1
            && value[length - 1] == 0
        ) {
            parser->aliases[parser->alias_count].name = name;
            parser->aliases[parser->alias_count].target = value;
            parser->aliases[parser->alias_count].target_length =
                (uint32_t)(length - 1);
            ++parser->alias_count;
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_IS_RESERVED_MEMORY) != 0U) {
        if (property_name_equal(name, "device_type")) {
            if (
                (node->flags & FDT_NODE_HAS_DEVICE_TYPE) != 0U
                || length == 0
                || value[length - 1] != 0
            ) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_DEVICE_TYPE;
            if (bytes_equal(value, length - 1, "memory")) {
                node->flags |= FDT_NODE_DEVTYPE_MEMORY;
            }
            return FDT_OK;
        }
        if (property_name_equal(name, "#address-cells")) {
            return parse_strict_cell_property(
                value, length, node, FDT_NODE_HAS_ADDR_CELLS, &node->address_cells
            );
        }
        if (property_name_equal(name, "#size-cells")) {
            return parse_strict_cell_property(
                value, length, node, FDT_NODE_HAS_SIZE_CELLS, &node->size_cells
            );
        }
        if (property_name_equal(name, "ranges")) {
            if ((node->flags & FDT_NODE_HAS_RANGES) != 0U) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_RANGES;
            node->ranges_length = (uint32_t)length;
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_IS_RESERVED_CHILD) != 0U) {
        if (property_name_equal(name, "reg")) {
            if ((node->flags & FDT_NODE_HAS_REG) != 0U) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_REG;
            node->reg_value = value;
            node->reg_length = (uint32_t)length;
        }
        return FDT_OK;
    }

    if ((node->flags & FDT_NODE_NAME_IS_MEMORY) != 0U || parser->depth == 2) {
        if (property_name_equal(name, "device_type")) {
            if (
                (node->flags & FDT_NODE_HAS_DEVICE_TYPE) != 0U
                || length == 0
                || value[length - 1] != 0
            ) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_DEVICE_TYPE;
            if (bytes_equal(value, length - 1, "memory")) {
                node->flags |= FDT_NODE_DEVTYPE_MEMORY;
            }
        } else if (property_name_equal(name, "status")) {
            if (
                (node->flags & FDT_NODE_HAS_STATUS) != 0U
                || length == 0
                || value[length - 1] != 0
            ) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_STATUS;
            if (
                bytes_equal(value, length - 1, "ok")
                || bytes_equal(value, length - 1, "okay")
            ) {
                node->flags |= FDT_NODE_STATUS_OK;
            } else {
                node->flags &= ~FDT_NODE_STATUS_OK;
            }
        } else if (property_name_equal(name, "reg")) {
            if ((node->flags & FDT_NODE_HAS_REG) != 0U) {
                return FDT_ERROR_PROPERTY;
            }
            node->flags |= FDT_NODE_HAS_REG;
            node->reg_value = value;
            node->reg_length = (uint32_t)length;
        }
    }

    if (parser->platform == NULL) {
        return FDT_OK;
    }

    /* Platform device discovery properties (depth >= 2). */
    if (property_name_equal(name, "compatible")) {
        node->flags |= FDT_NODE_HAS_COMPAT;
        node->compat_value = value;
        node->compat_length = (uint32_t)length;
        if (stringlist_contains(value, length, "sifive,spi0")) {
            node->flags |= FDT_NODE_IS_SPI_CONTROLLER;
        }
    } else if (property_name_equal(name, "status")) {
        if ((node->flags & FDT_NODE_HAS_STATUS) == 0U && length > 0 && value[length - 1] == 0) {
            node->flags |= FDT_NODE_HAS_STATUS;
            if (
                bytes_equal(value, length - 1, "ok")
                || bytes_equal(value, length - 1, "okay")
            ) {
                node->flags |= FDT_NODE_STATUS_OK;
            } else {
                node->flags &= ~FDT_NODE_STATUS_OK;
            }
        }
    } else if (property_name_equal(name, "reg")) {
        if ((node->flags & FDT_NODE_HAS_REG) == 0U) {
            node->flags |= FDT_NODE_HAS_REG;
            node->reg_value = value;
            node->reg_length = (uint32_t)length;
        }
    } else if (property_name_equal(name, "#address-cells") && length == sizeof(uint32_t)) {
        uint32_t c = read_be32(value);

        if (c == 1U || c == 2U) {
            node->bus_address_cells = (uint8_t)c;
        } else {
            node->flags |= FDT_NODE_NON_IDENTITY_BUS;
        }
    } else if (property_name_equal(name, "#size-cells") && length == sizeof(uint32_t)) {
        uint32_t c = read_be32(value);

        if (c == 1U || c == 2U) {
            node->bus_size_cells = (uint8_t)c;
        } else {
            node->bus_size_cells = 0U;
            node->flags |= FDT_NODE_NON_IDENTITY_BUS;
        }
    } else if (property_name_equal(name, "ranges")) {
        if (length != 0) {
            const struct fdt_node *parent = &parser->nodes[parser->depth - 2];

            node->flags |= FDT_NODE_NON_IDENTITY_BUS;
            if (
                (parent->flags & FDT_NODE_NON_IDENTITY_BUS) == 0U
                && (parser->ranges_depth == 0U || parser->ranges_depth == parser->depth)
            ) {
                parser->ranges_value = value;
                parser->ranges_length = (uint32_t)length;
                parser->ranges_depth = parser->depth;
            }
        }
    } else if (property_name_equal(name, "interrupt-map") && length >= 24U) {
        const struct fdt_node *parent = &parser->nodes[parser->depth - 2];

        if (
            (parent->flags & FDT_NODE_NON_IDENTITY_BUS) == 0U
            && (parser->imap_depth == 0U || parser->imap_depth == parser->depth)
        ) {
            parser->imap_value = value;
            parser->imap_length = (uint32_t)length;
            parser->imap_depth = parser->depth;
        }
    } else if (property_name_equal(name, "interrupt-map-mask") && length == 16U) {
        const struct fdt_node *parent = &parser->nodes[parser->depth - 2];

        if (
            (parent->flags & FDT_NODE_NON_IDENTITY_BUS) == 0U
            && (parser->imap_mask_depth == 0U || parser->imap_mask_depth == parser->depth)
        ) {
            parser->imap_mask_value = value;
            parser->imap_mask_length = (uint32_t)length;
            parser->imap_mask_depth = parser->depth;
        }
    } else if (property_name_equal(name, "bus-range") && length == 8U) {
        const struct fdt_node *parent = &parser->nodes[parser->depth - 2];

        if (
            (parent->flags & FDT_NODE_NON_IDENTITY_BUS) == 0U
            && (parser->bus_range_depth == 0U || parser->bus_range_depth == parser->depth)
        ) {
            parser->bus_range_value = value;
            parser->bus_range_length = (uint32_t)length;
            parser->bus_range_depth = parser->depth;
        }
    } else if (property_name_equal(name, "local-mac-address") && length == 6U) {
        const struct fdt_node *parent = &parser->nodes[parser->depth - 2];

        if (
            (parent->flags & FDT_NODE_NON_IDENTITY_BUS) == 0U
            && (parser->mac_depth == 0U || parser->mac_depth == parser->depth)
        ) {
            parser->mac_value = value;
            parser->mac_length = 6U;
            parser->mac_depth = parser->depth;
        }
    } else if (property_name_equal(name, "interrupts") && length >= sizeof(uint32_t)) {
        node->flags |= FDT_NODE_HAS_IRQ;
        node->irq_value = value;
        node->irq_length = (uint32_t)length;
    } else if (
        property_name_equal(name, "interrupts-extended")
        && length >= 2U * sizeof(uint32_t)
        && (length % (2U * sizeof(uint32_t))) == 0U
        && (node->flags & FDT_NODE_HAS_IRQ) == 0U
    ) {
        /* Handled in record_platform_device() for PLIC or fallback device IRQ. */
        node->irq_value = value;
        node->irq_length = (uint32_t)length;
    } else if (property_name_equal(name, "reg-shift") && length == sizeof(uint32_t)) {
        node->flags |= FDT_NODE_HAS_REG_SHIFT;
        node->aux0 = read_be32(value);
    } else if (property_name_equal(name, "reg-io-width") && length == sizeof(uint32_t)) {
        node->flags |= FDT_NODE_HAS_REG_IO_WIDTH;
        node->aux1 = read_be32(value);
    } else if (property_name_equal(name, "clock-frequency") && length == sizeof(uint32_t)) {
        node->aux2 = read_be32(value);
    } else if (property_name_equal(name, "riscv,ndev") && length == sizeof(uint32_t)) {
        node->flags |= FDT_NODE_HAS_NDEV;
        node->aux0 = read_be32(value);
    } else if (
        (property_name_equal(name, "riscv,num-sources")
            || property_name_equal(name, "riscv,num-ids"))
        && length == sizeof(uint32_t)
    ) {
        node->flags |= FDT_NODE_HAS_NDEV;
        node->aux0 = read_be32(value);
    } else if (property_name_equal(name, "#interrupt-cells") && length == sizeof(uint32_t)) {
        node->aux1 = read_be32(value);
    } else if (
        (property_name_equal(name, "phandle") || property_name_equal(name, "linux,phandle"))
        && length == sizeof(uint32_t)
    ) {
        node->flags |= FDT_NODE_HAS_PHANDLE;
        node->phandle = read_be32(value);
    } else if (property_name_equal(name, "msi-parent") && length >= sizeof(uint32_t)) {
        node->msi_parent = read_be32(value);
    }

    return FDT_OK;
}

static enum fdt_error validate_reserved_memory_node(
    const struct fdt_node *node,
    const struct fdt_node *root
)
{
    if ((node->flags & FDT_NODE_DEVTYPE_MEMORY) != 0U) {
        return FDT_ERROR_PROPERTY;
    }
    if (
        (node->flags & FDT_NODE_HAS_ADDR_CELLS) == 0U
        || (node->flags & FDT_NODE_HAS_SIZE_CELLS) == 0U
        || (node->flags & FDT_NODE_HAS_RANGES) == 0U
        || node->ranges_length != 0
    ) {
        return FDT_ERROR_PROPERTY;
    }
    if (
        node->address_cells != root->address_cells
        || node->size_cells != root->size_cells
    ) {
        return FDT_ERROR_CELLS;
    }
    return FDT_OK;
}

static void initialize_node(
    struct fdt_node *node,
    const uint8_t *name,
    size_t length,
    const struct fdt_node *parent
)
{
    zero_bytes(node, sizeof(*node));
    node->name_ptr = name;
    node->name_length = (uint32_t)length;
    node->flags = FDT_NODE_STATUS_OK;
    if (parent != NULL) {
        node->bus_address_cells = parent->bus_address_cells;
        node->bus_size_cells = parent->bus_size_cells;
        if ((parent->flags & FDT_NODE_NON_IDENTITY_BUS) != 0U) {
            node->flags |= FDT_NODE_NON_IDENTITY_BUS;
        }
        if ((parent->flags & FDT_NODE_STATUS_OK) == 0U) {
            node->flags &= ~FDT_NODE_STATUS_OK;
        }
    }
}

static enum fdt_error begin_node(
    struct fdt_parser *parser,
    const uint8_t *name,
    size_t length
)
{
    struct fdt_node *node;
    const struct fdt_node *parent = NULL;

    if (parser->depth >= FDT_MAX_DEPTH) {
        return FDT_ERROR_DEPTH;
    }
    if (parser->root_closed) {
        return FDT_ERROR_STRUCTURE;
    }
    if (parser->depth == 0) {
        if (parser->saw_root || length != 0) {
            return FDT_ERROR_STRUCTURE;
        }
        parser->saw_root = true;
    } else {
        parent = &parser->nodes[parser->depth - 1];
        if ((parent->flags & FDT_NODE_IS_RESERVED_MEMORY) != 0U) {
            enum fdt_error error = validate_reserved_memory_node(
                parent,
                &parser->nodes[0]
            );

            if (error != FDT_OK) {
                return error;
            }
        }
        parser->nodes[parser->depth - 1].flags |= FDT_NODE_CHILDREN_STARTED;
    }

    node = &parser->nodes[parser->depth];
    initialize_node(node, name, length, parent);
    if (parser->depth == 1) {
        if (node_basename_equal(name, length, "memory")) {
            node->flags |= FDT_NODE_NAME_IS_MEMORY;
        }
        if (node_basename_equal(name, length, "reserved-memory")) {
            if (parser->saw_reserved_memory) {
                return FDT_ERROR_STRUCTURE;
            }
            parser->saw_reserved_memory = true;
            node->flags |= FDT_NODE_IS_RESERVED_MEMORY;
        }
        if (node_basename_equal(name, length, "cpus")) {
            node->flags |= FDT_NODE_IS_CPUS;
        }
        if (node_basename_equal(name, length, "chosen")) {
            node->flags |= FDT_NODE_IS_CHOSEN;
        }
        if (node_basename_equal(name, length, "aliases")) {
            node->flags |= FDT_NODE_IS_ALIASES;
        }
    } else if (
        parser->depth == 2
        && (parser->nodes[1].flags & FDT_NODE_IS_RESERVED_MEMORY) != 0U
    ) {
        node->flags |= FDT_NODE_IS_RESERVED_CHILD;
    } else if (
        parser->depth == 2
        && (parser->nodes[1].flags & FDT_NODE_IS_CPUS) != 0U
    ) {
        node->flags |= FDT_NODE_IS_CPU_CHILD;
    } else if (
        parser->depth == 3
        && (parser->nodes[2].flags & FDT_NODE_IS_CPU_CHILD) != 0U
        && node_basename_equal(name, length, "interrupt-controller")
    ) {
        node->flags |= FDT_NODE_IS_CPU_INTC;
    }
    ++parser->depth;
    return FDT_OK;
}

static enum uart_kind classify_uart_compatible(
    const uint8_t *compat,
    size_t length
)
{
    if (stringlist_contains(compat, length, "sifive,uart0")) {
        return UART_KIND_SIFIVE;
    }
    if (stringlist_contains(compat, length, "snps,dw-apb-uart")) {
        return UART_KIND_DW_APB;
    }
    if (
        stringlist_contains(compat, length, "ns16550a")
        || stringlist_contains(compat, length, "ns16550")
    ) {
        return UART_KIND_NS16550A;
    }
    return UART_KIND_NONE;
}

static uint32_t read_device_irq(const struct fdt_node *node)
{
    if ((node->flags & FDT_NODE_HAS_IRQ) != 0U && node->irq_length >= sizeof(uint32_t)) {
        return read_be32(node->irq_value);
    }
    if (node->irq_value != NULL && node->irq_length == 2U * sizeof(uint32_t)) {
        return read_be32(node->irq_value + sizeof(uint32_t));
    }
    return 0U;
}

static void record_platform_device(
    struct fdt_parser *parser,
    const struct fdt_node *node,
    const struct fdt_node *parent
)
{
    uint64_t reg_base = 0;
    uint64_t reg_size = 0;
    enum uart_kind uart_kind;

    if (
        parser->platform == NULL
        || (node->flags & FDT_NODE_STATUS_OK) == 0U
        || (node->flags & FDT_NODE_HAS_COMPAT) == 0U
        || (node->flags & FDT_NODE_HAS_REG) == 0U
        || (parent->flags & FDT_NODE_NON_IDENTITY_BUS) != 0U
    ) {
        return;
    }
    if (
        !parse_first_reg_tuple(
            node->reg_value,
            node->reg_length,
            parent->bus_address_cells,
            parent->bus_size_cells,
            &reg_base,
            &reg_size
        )
    ) {
        return;
    }

    /* PLIC interrupt controller */
    if (
        !parser->platform->has_plic
        && (stringlist_contains(node->compat_value, node->compat_length, "sifive,plic-1.0.0")
            || stringlist_contains(node->compat_value, node->compat_length, "riscv,plic0"))
    ) {
        parser->platform->has_plic = true;
        parser->platform->plic.base = reg_base;
        parser->platform->plic.size = reg_size;
        parser->platform->plic.ndev =
            (node->flags & FDT_NODE_HAS_NDEV) != 0U ? node->aux0 : 31U;
        if (
            parser->plic_irq_ext == NULL
            && (node->flags & FDT_NODE_HAS_IRQ) == 0U
            && node->irq_value != NULL
            && node->irq_length >= 2U * sizeof(uint32_t)
            && (node->irq_length % (2U * sizeof(uint32_t))) == 0U
        ) {
            parser->plic_irq_ext = node->irq_value;
            parser->plic_irq_ext_length = node->irq_length;
        }
        return;
    }

    /* RISC-V AIA Supervisor IMSIC (select domain whose interrupts-extended targets S_EXT = 9) */
    if (
        !parser->platform->aia.has_imsic
        && stringlist_contains(node->compat_value, node->compat_length, "riscv,imsics")
        && (node->flags & FDT_NODE_HAS_IRQ) == 0U
        && node->irq_value != NULL
        && node->irq_length >= 2U * sizeof(uint32_t)
        && (node->irq_length % (2U * sizeof(uint32_t))) == 0U
    ) {
        size_t pairs = node->irq_length / (2U * sizeof(uint32_t));
        bool all_s_ext = true;

        for (size_t p = 0U; p < pairs; ++p) {
            uint32_t ph = read_be32(node->irq_value + p * 8U);
            uint32_t irq_type = read_be32(node->irq_value + p * 8U + 4U);

            if (ph == 0U || irq_type != FDT_RISCV_IRQ_S_EXT) {
                all_s_ext = false;
                break;
            }
        }
        if (all_s_ext) {
            parser->platform->aia.has_imsic = true;
            parser->platform->aia.imsic_base = reg_base;
            parser->platform->aia.imsic_size = reg_size;
            parser->platform->aia.imsic_num_ids =
                (node->flags & FDT_NODE_HAS_NDEV) != 0U ? node->aux0 : 255U;
            parser->platform->aia.imsic_phandle = node->phandle;
            parser->imsic_irq_ext = node->irq_value;
            parser->imsic_irq_ext_length = node->irq_length;
        }
        return;
    }

    /* RISC-V AIA APLIC candidates (S-mode domain selected in finalize_platform_info by msi-parent) */
    if (stringlist_contains(node->compat_value, node->compat_length, "riscv,aplic")) {
        if (parser->aplic_candidate_count < FDT_MAX_APLIC_CANDIDATES) {
            struct fdt_aplic_candidate *ac =
                &parser->aplic_candidates[parser->aplic_candidate_count++];

            ac->base = reg_base;
            ac->size = reg_size;
            ac->num_sources = (node->flags & FDT_NODE_HAS_NDEV) != 0U ? node->aux0 : 96U;
            ac->phandle = node->phandle;
            ac->msi_parent = node->msi_parent;
            ac->interrupt_cells = node->aux1 != 0U ? node->aux1 : 2U;
        }
        return;
    }

    /* Console UART candidates */
    uart_kind = classify_uart_compatible(node->compat_value, node->compat_length);
    if (uart_kind != UART_KIND_NONE) {
        if (parser->uart_candidate_count < FDT_MAX_UART_CANDIDATES) {
            struct fdt_uart_candidate *cand =
                &parser->uart_candidates[parser->uart_candidate_count++];

            zero_bytes(cand, sizeof(*cand));
            cand->info.kind = uart_kind;
            cand->info.base = reg_base;
            cand->info.size = reg_size;
            cand->info.irq_source = read_device_irq(node);
            cand->info.reg_shift =
                (node->flags & FDT_NODE_HAS_REG_SHIFT) != 0U ? node->aux0 : 0U;
            if ((node->flags & FDT_NODE_HAS_REG_IO_WIDTH) != 0U) {
                cand->info.reg_io_width = node->aux1;
            } else {
                cand->info.reg_io_width =
                    uart_kind == UART_KIND_SIFIVE ? 4U : 1U;
            }
            cand->info.clock_frequency = node->aux2;
            build_current_node_path(parser, cand->path, sizeof(cand->path));
        }
        return;
    }

    /* VirtIO-MMIO slots */
    if (stringlist_contains(node->compat_value, node->compat_length, "virtio,mmio")) {
        if (parser->platform->virtio_slot_count < FDT_MAX_VIRTIO_SLOTS) {
            struct fdt_virtio_slot *slot =
                &parser->platform->virtio_slots[parser->platform->virtio_slot_count++];

            slot->base = reg_base;
            slot->size = reg_size;
            slot->irq_source = read_device_irq(node);
            slot->reserved = 0U;
        }
        return;
    }

    /* Goldfish RTC */
    if (
        !parser->platform->rtc.present
        && stringlist_contains(node->compat_value, node->compat_length, "google,goldfish-rtc")
    ) {
        parser->platform->rtc.present = true;
        parser->platform->rtc.base = reg_base;
        parser->platform->rtc.size = reg_size;
        parser->platform->rtc.irq_source = read_device_irq(node);
        return;
    }

    /* Generic PCIe ECAM host bridge (e.g., QEMU virt pci-host-ecam-generic) */
    if (
        !parser->platform->pcie.present
        && stringlist_contains(node->compat_value, node->compat_length, "pci-host-ecam-generic")
    ) {
        struct fdt_pcie_info pcie;
        bool have_nonpref_mmio32 = false;

        zero_bytes(&pcie, sizeof(pcie));
        pcie.ecam_base = reg_base;
        pcie.ecam_size = reg_size;
        pcie.bus_start = 0U;
        pcie.bus_end = 0xffU;
        if (
            parser->bus_range_depth == parser->depth
            && parser->bus_range_value != NULL
            && parser->bus_range_length == 8U
        ) {
            uint32_t bs = read_be32(parser->bus_range_value);
            uint32_t be = read_be32(parser->bus_range_value + 4U);

            if (bs <= be && be <= 0xffU) {
                pcie.bus_start = (uint8_t)bs;
                pcie.bus_end = (uint8_t)be;
            }
        }
        if (
            parser->ranges_depth == parser->depth
            && parser->ranges_value != NULL
            && parser->ranges_length != 0U
        ) {
            uint32_t p_ac = parent->bus_address_cells;
            uint32_t c_sc = node->bus_size_cells;
            size_t entry_bytes = (size_t)(3U + p_ac + c_sc) * sizeof(uint32_t);

            if (
                (p_ac == 1U || p_ac == 2U)
                && (c_sc == 1U || c_sc == 2U)
                && (parser->ranges_length % entry_bytes) == 0U
            ) {
                for (size_t off = 0U; off < parser->ranges_length; off += entry_bytes) {
                    const uint8_t *e = parser->ranges_value + off;
                    uint32_t pci_hi = read_be32(e);
                    uint32_t space = (pci_hi >> 24) & 3U;
                    bool pref = (pci_hi & UINT32_C(0x40000000)) != 0U;
                    uint64_t pci_addr = read_be64(e + 4U);
                    uint64_t cpu_addr = 0U;
                    uint64_t win_size = 0U;

                    if (space != 2U) {
                        continue;
                    }
                    if (
                        read_cells(e + 12U, p_ac, &cpu_addr) != FDT_OK
                        || read_cells(e + 12U + (size_t)p_ac * 4U, c_sc, &win_size) != FDT_OK
                    ) {
                        continue;
                    }
                    if (
                        win_size == 0U
                        || cpu_addr != pci_addr
                        || win_size > UINT64_MAX - cpu_addr
                    ) {
                        continue;
                    }
                    if (!have_nonpref_mmio32 && (!pref || pcie.mmio32_size == 0U)) {
                        pcie.mmio32_base = cpu_addr;
                        pcie.mmio32_size = win_size;
                        if (!pref) {
                            have_nonpref_mmio32 = true;
                        }
                    }
                }
            }
        }
        pcie.msi_parent = node->msi_parent;
        if (
            parser->imap_depth == parser->depth
            && parser->imap_value != NULL
            && parser->imap_length >= 24U
        ) {
            /* Deferred to finalize_platform_info() so APLIC #interrupt-cells=2 vs PLIC #interrupt-cells=1
             * is resolved independent of DTB node ordering. */
            parser->pcie_imap_value = parser->imap_value;
            parser->pcie_imap_length = parser->imap_length;
            if (
                parser->imap_mask_depth == parser->depth
                && parser->imap_mask_value != NULL
                && parser->imap_mask_length == 16U
            ) {
                parser->pcie_imap_mask_value = parser->imap_mask_value;
                parser->pcie_imap_mask_length = parser->imap_mask_length;
            }
        }
        if (pcie.ecam_size != 0U && pcie.mmio32_size != 0U) {
            pcie.present = true;
            parser->platform->pcie = pcie;
        }
        return;
    }

    /* SiFive SPI0 controller hosting an enabled mmc-spi-slot SD/MMC child */
    if (
        !parser->platform->spi.present
        && (node->flags & FDT_NODE_IS_SPI_CONTROLLER) != 0U
        && (node->flags & FDT_NODE_HAS_MMC_SLOT) != 0U
    ) {
        parser->platform->spi.present = true;
        parser->platform->spi.base = reg_base;
        parser->platform->spi.size = reg_size;
        parser->platform->spi.irq_source = read_device_irq(node);
        parser->platform->spi.chip_select = node->aux0;
        return;
    }

    /* Cadence GEM / SiFive FU540 Gigabit Ethernet controller */
    if (
        !parser->platform->gem.present
        && (stringlist_contains(node->compat_value, node->compat_length, "sifive,fu540-c000-gem")
            || stringlist_contains(node->compat_value, node->compat_length, "cdns,macb"))
    ) {
        parser->platform->gem.present = true;
        parser->platform->gem.base = reg_base;
        parser->platform->gem.size = reg_size;
        parser->platform->gem.irq_source = read_device_irq(node);
        if (
            parser->mac_depth == parser->depth
            && parser->mac_value != NULL
            && parser->mac_length == 6U
        ) {
            for (size_t i = 0U; i < 6U; ++i) {
                parser->platform->gem.mac[i] = parser->mac_value[i];
            }
            parser->platform->gem.has_mac = true;
        }
    }
}

static enum fdt_error finish_node(struct fdt_parser *parser)
{
    struct fdt_node *node;
    struct fdt_node *root;

    if (parser->depth == 0) {
        return FDT_ERROR_STRUCTURE;
    }
    node = &parser->nodes[parser->depth - 1];
    root = &parser->nodes[0];

    if (parser->depth == 1) {
        if (
            (node->flags & FDT_NODE_HAS_ADDR_CELLS) == 0U
            || (node->flags & FDT_NODE_HAS_SIZE_CELLS) == 0U
        ) {
            return FDT_ERROR_CELLS;
        }
        parser->memory_map->address_cells = node->address_cells;
        parser->memory_map->size_cells = node->size_cells;
        parser->root_closed = true;
    } else if ((node->flags & FDT_NODE_IS_RESERVED_MEMORY) != 0U) {
        enum fdt_error error = validate_reserved_memory_node(node, root);

        if (error != FDT_OK) {
            return error;
        }
    } else if (
        (node->flags & (FDT_NODE_NAME_IS_MEMORY | FDT_NODE_DEVTYPE_MEMORY)) != 0U
    ) {
        if (
            (node->flags & FDT_NODE_NAME_IS_MEMORY) != 0U
            && (node->flags & FDT_NODE_HAS_DEVICE_TYPE) != 0U
            && (node->flags & FDT_NODE_DEVTYPE_MEMORY) == 0U
        ) {
            return FDT_ERROR_PROPERTY;
        }
        if ((node->flags & FDT_NODE_HAS_REG) == 0U) {
            return FDT_ERROR_PROPERTY;
        }
        {
            enum fdt_error error = parse_reg_ranges(
                node->reg_value,
                node->reg_length,
                root->address_cells,
                root->size_cells,
                parser->memory_map->memory_ranges,
                &parser->memory_map->memory_range_count,
                FDT_MAX_MEMORY_RANGES,
                (node->flags & FDT_NODE_STATUS_OK) != 0U
            );

            if (error != FDT_OK) {
                return error;
            }
        }
    } else if ((node->flags & FDT_NODE_IS_RESERVED_CHILD) != 0U) {
        struct fdt_node *reserved_parent = &parser->nodes[1];

        if ((node->flags & FDT_NODE_HAS_REG) == 0U) {
            return FDT_ERROR_PROPERTY;
        }
        {
            enum fdt_error error = parse_reg_ranges(
                node->reg_value,
                node->reg_length,
                reserved_parent->address_cells,
                reserved_parent->size_cells,
                parser->memory_map->reserved_memory_ranges,
                &parser->memory_map->reserved_memory_range_count,
                FDT_MAX_RESERVED_MEMORY_RANGES,
                true
            );

            if (error != FDT_OK) {
                return error;
            }
        }
    } else if ((node->flags & FDT_NODE_IS_CPU_INTC) != 0U) {
        if (
            parser->platform != NULL
            && (node->flags & FDT_NODE_HAS_PHANDLE) != 0U
            && (node->flags & FDT_NODE_HAS_COMPAT) != 0U
            && stringlist_contains(
                node->compat_value,
                node->compat_length,
                "riscv,cpu-intc"
            )
        ) {
            parser->nodes[2].aux0 = node->aux0;
        }
    } else if (
        (node->flags & FDT_NODE_IS_CPU_CHILD) != 0U
        && (node->flags & FDT_NODE_DEVTYPE_CPU) != 0U
        && (node->flags & FDT_NODE_STATUS_OK) != 0U
        && (node->flags & FDT_NODE_HAS_REG) != 0U
    ) {
        struct fdt_node *cpus_parent = &parser->nodes[1];
        uint32_t cells = (cpus_parent->flags & FDT_NODE_HAS_ADDR_CELLS) != 0U
            ? cpus_parent->address_cells
            : 1U;
        uint64_t hart_id = 0;

        if (cells == 1U && node->reg_length >= 4U) {
            hart_id = (uint64_t)read_be32(node->reg_value);
        } else if (cells == 2U && node->reg_length >= 8U) {
            hart_id = read_be64(node->reg_value);
        } else {
            return FDT_ERROR_PROPERTY;
        }
        {
            bool dup = false;

            for (size_t i = 0; i < parser->memory_map->cpu_count; ++i) {
                if (parser->memory_map->cpu_hart_ids[i] == hart_id) {
                    dup = true;
                    break;
                }
            }
            if (!dup && parser->memory_map->cpu_count < FDT_MAX_CPUS) {
                size_t idx = parser->memory_map->cpu_count++;

                parser->memory_map->cpu_hart_ids[idx] = hart_id;
                if (parser->platform != NULL) {
                    bool cpu_zicbom = (node->flags & FDT_NODE_CPU_HAS_ZICBOM) != 0U
                        && cbom_block_size_is_valid(node->aux1);

                    parser->platform->cpu_hart_ids[idx] = hart_id;
                    parser->platform->cpu_has_sv39[idx] =
                        (node->flags & FDT_NODE_CPU_HAS_SV39) != 0U;
                    parser->platform->cpu_has_sv48[idx] =
                        (node->flags & FDT_NODE_CPU_HAS_SV48) != 0U;
                    parser->platform->cpu_has_zicbom[idx] = cpu_zicbom;
                    parser->platform->cpu_cbom_block_size[idx] = cpu_zicbom ? node->aux1 : 0U;
                    parser->platform->cpu_intc_phandles[idx] = node->aux0;
                    parser->platform->cpu_count = parser->memory_map->cpu_count;
                }
            }
        }
    } else if (parser->depth >= 2 && parser->platform != NULL) {
        struct fdt_node *parent = &parser->nodes[parser->depth - 2];

        if (
            (parent->flags & FDT_NODE_IS_SPI_CONTROLLER) != 0U
            && (node->flags & FDT_NODE_STATUS_OK) != 0U
            && (node->flags & FDT_NODE_HAS_COMPAT) != 0U
            && stringlist_contains(node->compat_value, node->compat_length, "mmc-spi-slot")
        ) {
            parent->flags |= FDT_NODE_HAS_MMC_SLOT;
            parent->aux0 =
                ((node->flags & FDT_NODE_HAS_REG) != 0U && node->reg_length >= sizeof(uint32_t))
                    ? read_be32(node->reg_value)
                    : 0U;
        } else {
            record_platform_device(parser, node, parent);
        }
    }

    if (parser->ranges_depth == parser->depth) {
        parser->ranges_value = NULL;
        parser->ranges_length = 0U;
        parser->ranges_depth = 0U;
    }
    if (parser->imap_depth == parser->depth) {
        parser->imap_value = NULL;
        parser->imap_length = 0U;
        parser->imap_depth = 0U;
    }
    if (parser->imap_mask_depth == parser->depth) {
        parser->imap_mask_value = NULL;
        parser->imap_mask_length = 0U;
        parser->imap_mask_depth = 0U;
    }
    if (parser->bus_range_depth == parser->depth) {
        parser->bus_range_value = NULL;
        parser->bus_range_length = 0U;
        parser->bus_range_depth = 0U;
    }
    if (parser->mac_depth == parser->depth) {
        parser->mac_value = NULL;
        parser->mac_length = 0U;
        parser->mac_depth = 0U;
    }

    --parser->depth;
    return FDT_OK;
}

static bool fdt_ranges_overlap_any(
    uint64_t base,
    uint64_t size,
    const struct fdt_range *ranges,
    size_t count
)
{
    uint64_t page_base = base & ~UINT64_C(4095);
    uint64_t end;

    if (size == 0U || size > UINT64_MAX - base) {
        return true;
    }
    end = base + size;
    if (end > UINT64_MAX - UINT64_C(4095)) {
        return true;
    }
    end = (end + UINT64_C(4095)) & ~UINT64_C(4095);
    for (size_t i = 0U; i < count; ++i) {
        uint64_t rb = ranges[i].base;
        uint64_t rs = ranges[i].size;

        if (rs == 0U) {
            continue;
        }
        if (rs > UINT64_MAX - rb) {
            return true;
        }
        if (page_base < rb + rs && rb < end) {
            return true;
        }
    }
    return false;
}

static bool bus_range_overlaps_memory_map(
    const struct fdt_memory_map *mm,
    uint64_t base,
    uint64_t size
)
{
    return fdt_ranges_overlap_any(base, size, mm->memory_ranges, mm->memory_range_count)
        || fdt_ranges_overlap_any(base, size, mm->reservation_ranges, mm->reservation_range_count)
        || fdt_ranges_overlap_any(
            base, size, mm->reserved_memory_ranges, mm->reserved_memory_range_count
        );
}

static void finalize_platform_info(struct fdt_parser *parser)
{
    struct fdt_platform_info *platform = parser->platform;

    if (platform == NULL) {
        return;
    }

    /* 0. Aggregate uniform-CPU Zicbom support across discovered CPUs. */
    platform->has_zicbom = false;
    platform->cbom_block_size = 0U;
    if (platform->cpu_count > 0U) {
        bool all_zicbom = true;
        uint32_t block_size = platform->cpu_cbom_block_size[0];

        for (size_t c = 0U; c < platform->cpu_count; ++c) {
            if (
                !platform->cpu_has_zicbom[c]
                || platform->cpu_cbom_block_size[c] == 0U
                || platform->cpu_cbom_block_size[c] != block_size
            ) {
                all_zicbom = false;
                break;
            }
        }
        if (all_zicbom) {
            platform->has_zicbom = true;
            platform->cbom_block_size = block_size;
        }
    }

    /* Drop any optional physical-board bus overlapping FDT RAM or reserved firmware ranges. */
    if (
        platform->pcie.present
        && (bus_range_overlaps_memory_map(
                parser->memory_map, platform->pcie.ecam_base, platform->pcie.ecam_size
            )
            || bus_range_overlaps_memory_map(
                parser->memory_map, platform->pcie.mmio32_base, platform->pcie.mmio32_size
            ))
    ) {
        zero_bytes(&platform->pcie, sizeof(platform->pcie));
    }
    if (
        platform->spi.present
        && bus_range_overlaps_memory_map(
            parser->memory_map, platform->spi.base, platform->spi.size
        )
    ) {
        zero_bytes(&platform->spi, sizeof(platform->spi));
    }
    if (
        platform->gem.present
        && bus_range_overlaps_memory_map(
            parser->memory_map, platform->gem.base, platform->gem.size
        )
    ) {
        zero_bytes(&platform->gem, sizeof(platform->gem));
    }
    if (
        platform->rtc.present
        && bus_range_overlaps_memory_map(
            parser->memory_map, platform->rtc.base, platform->rtc.size
        )
    ) {
        zero_bytes(&platform->rtc, sizeof(platform->rtc));
    }

    /* 1. Select console UART using /chosen/stdout-path (with /aliases resolution). */
    if (parser->uart_candidate_count > 0) {
        const uint8_t *target = parser->stdout_path;
        size_t target_len = parser->stdout_path_length;
        size_t chosen_idx = 0;

        if (target != NULL && target_len > 0) {
            /* Strip optional ":baudoptions" suffix per Devicetree Spec 3.6. */
            for (size_t i = 0; i < target_len; ++i) {
                if (target[i] == (uint8_t)':') {
                    target_len = i;
                    break;
                }
            }
            if (target_len > 0 && target[0] != (uint8_t)'/') {
                /* Resolve through /aliases. */
                for (size_t a = 0; a < parser->alias_count; ++a) {
                    if (bytes_equal(target, target_len, parser->aliases[a].name)) {
                        target = parser->aliases[a].target;
                        target_len = parser->aliases[a].target_length;
                        break;
                    }
                }
            }
            for (size_t u = 0; u < parser->uart_candidate_count; ++u) {
                if (bytes_equal(target, target_len, parser->uart_candidates[u].path)) {
                    chosen_idx = u;
                    break;
                }
            }
        }
        platform->has_uart = true;
        platform->uart = parser->uart_candidates[chosen_idx].info;
    }

    /* 2. Resolve per-hart S-mode PLIC context IDs from interrupts-extended. */
    if (platform->has_plic && parser->plic_irq_ext != NULL) {
        size_t pair_count = parser->plic_irq_ext_length / (2U * sizeof(uint32_t));

        for (size_t ctx = 0; ctx < pair_count; ++ctx) {
            uint32_t phandle = read_be32(parser->plic_irq_ext + ctx * 8U);
            uint32_t irq_type = read_be32(parser->plic_irq_ext + ctx * 8U + 4U);

            if (irq_type != FDT_RISCV_IRQ_S_EXT || phandle == 0U) {
                continue;
            }
            for (size_t c = 0; c < platform->cpu_count; ++c) {
                if (platform->cpu_intc_phandles[c] == phandle) {
                    platform->plic.hart_s_contexts[c] = (int32_t)ctx;
                    break;
                }
            }
        }
    }

    /* 2b. Resolve RISC-V AIA S-mode IMSIC file indices and matching S-mode APLIC domain. */
    if (platform->aia.has_imsic && parser->imsic_irq_ext != NULL) {
        if (
            bus_range_overlaps_memory_map(
                parser->memory_map, platform->aia.imsic_base, platform->aia.imsic_size
            )
        ) {
            zero_bytes(&platform->aia, sizeof(platform->aia));
            for (size_t i = 0U; i < FDT_MAX_CPUS; ++i) {
                platform->aia.hart_imsic_file[i] = -1;
            }
        } else {
            size_t pair_count = parser->imsic_irq_ext_length / (2U * sizeof(uint32_t));

            for (size_t f = 0U; f < pair_count; ++f) {
                uint32_t phandle = read_be32(parser->imsic_irq_ext + f * 8U);
                uint32_t irq_type = read_be32(parser->imsic_irq_ext + f * 8U + 4U);

                if (irq_type != FDT_RISCV_IRQ_S_EXT || phandle == 0U) {
                    continue;
                }
                for (size_t c = 0U; c < platform->cpu_count; ++c) {
                    if (platform->cpu_intc_phandles[c] == phandle) {
                        platform->aia.hart_imsic_file[c] = (int32_t)f;
                        break;
                    }
                }
            }
            for (size_t a = 0U; a < parser->aplic_candidate_count; ++a) {
                const struct fdt_aplic_candidate *ac = &parser->aplic_candidates[a];

                if (
                    platform->aia.imsic_phandle != 0U
                    && ac->msi_parent == platform->aia.imsic_phandle
                    && !bus_range_overlaps_memory_map(parser->memory_map, ac->base, ac->size)
                ) {
                    platform->aia.has_aplic = true;
                    platform->aia.aplic_base = ac->base;
                    platform->aia.aplic_size = ac->size;
                    platform->aia.aplic_num_sources = ac->num_sources;
                    platform->aia.aplic_phandle = ac->phandle;
                    platform->aia.aplic_msi_parent = ac->msi_parent;
                    break;
                }
            }
            if (platform->aia.has_aplic && platform->aia.has_imsic) {
                platform->has_aia = true;
            }
        }
    }

    /* 2c. Resolve PCIe interrupt-map (supporting both #interrupt-cells=1 PLIC 24B and #interrupt-cells=2 APLIC 28B) and MSI parent. */
    if (platform->pcie.present) {
        if (
            platform->has_aia
            && platform->aia.imsic_phandle != 0U
            && platform->pcie.msi_parent == platform->aia.imsic_phandle
        ) {
            platform->pcie.has_msi = true;
        }
        if (parser->pcie_imap_value != NULL && parser->pcie_imap_length >= 24U) {
            uint32_t mask_addr0 = UINT32_C(0x1800);
            uint32_t mask_pin = UINT32_C(0x7);
            size_t entry_bytes = 0U;

            if (
                parser->pcie_imap_mask_value != NULL
                && parser->pcie_imap_mask_length == 16U
            ) {
                mask_addr0 = read_be32(parser->pcie_imap_mask_value);
                mask_pin = read_be32(parser->pcie_imap_mask_value + 12U);
            }
            /* Determine entry stride deterministically from first entry's parent phandle. */
            {
                uint32_t first_parent = read_be32(parser->pcie_imap_value + 16U);
                bool parent_is_aplic = platform->has_aia
                    && platform->aia.aplic_phandle != 0U
                    && first_parent == platform->aia.aplic_phandle;

                if (parent_is_aplic && (parser->pcie_imap_length % 28U) == 0U) {
                    entry_bytes = 28U;
                } else if (!parent_is_aplic && (parser->pcie_imap_length % 24U) == 0U) {
                    entry_bytes = 24U;
                } else if ((parser->pcie_imap_length % 28U) == 0U && (parser->pcie_imap_length % 24U) != 0U) {
                    entry_bytes = 28U;
                } else if ((parser->pcie_imap_length % 24U) == 0U) {
                    entry_bytes = 24U;
                }
            }
            if (entry_bytes != 0U) {
                for (size_t off = 0U; off < parser->pcie_imap_length; off += entry_bytes) {
                    const uint8_t *e = parser->pcie_imap_value + off;
                    uint32_t c_addr0 = read_be32(e);
                    uint32_t c_pin = read_be32(e + 12U);
                    uint32_t p_irq = read_be32(e + 20U);

                    if ((c_addr0 & mask_addr0) == 0U) {
                        uint32_t pin = c_pin & mask_pin;

                        if (pin >= 1U && pin <= 4U && p_irq != 0U) {
                            platform->pcie.intx_irqs[pin - 1U] = p_irq;
                        }
                    }
                }
            }
        }
    }

    /* 3. Sort discovered VirtIO-MMIO slots deterministically by base ascending. */
    for (size_t i = 1; i < platform->virtio_slot_count; ++i) {
        struct fdt_virtio_slot key = platform->virtio_slots[i];
        size_t j = i;

        while (j > 0 && platform->virtio_slots[j - 1].base > key.base) {
            platform->virtio_slots[j] = platform->virtio_slots[j - 1];
            --j;
        }
        platform->virtio_slots[j] = key;
    }
}

static enum fdt_error read_node_name(
    const struct fdt_view *view,
    size_t *cursor,
    const uint8_t **name,
    size_t *length
)
{
    size_t name_start = *cursor;
    size_t aligned;
    size_t index;

    while (
        *cursor < view->structure_offset + view->structure_size
        && view->blob[*cursor] != 0
    ) {
        ++*cursor;
    }
    if (*cursor == view->structure_offset + view->structure_size) {
        return FDT_ERROR_STRUCTURE;
    }
    *name = view->blob + name_start;
    *length = *cursor - name_start;
    ++*cursor;
    if (!align_size(*cursor, 4, &aligned)) {
        return FDT_ERROR_STRUCTURE;
    }
    if (aligned > view->structure_offset + view->structure_size) {
        return FDT_ERROR_STRUCTURE;
    }
    for (index = *cursor; index < aligned; ++index) {
        if (view->blob[index] != 0) {
            return FDT_ERROR_STRUCTURE;
        }
    }
    *cursor = aligned;
    return FDT_OK;
}

static enum fdt_error parse_structure(
    struct fdt_parser *parser
)
{
    const struct fdt_view *view = &parser->view;
    size_t cursor = view->structure_offset;
    size_t end = view->structure_offset + view->structure_size;

    while (cursor < end) {
        uint32_t token;

        if (end - cursor < sizeof(uint32_t)) {
            return FDT_ERROR_STRUCTURE;
        }
        token = read_be32(view->blob + cursor);
        cursor += sizeof(uint32_t);

        if (token == FDT_BEGIN_NODE) {
            const uint8_t *name;
            size_t length;
            enum fdt_error error = read_node_name(
                view,
                &cursor,
                &name,
                &length
            );

            if (error != FDT_OK) {
                return error;
            }
            error = begin_node(parser, name, length);
            if (error != FDT_OK) {
                return error;
            }
        } else if (token == FDT_END_NODE) {
            enum fdt_error error = finish_node(parser);

            if (error != FDT_OK) {
                return error;
            }
        } else if (token == FDT_PROP) {
            uint32_t length;
            uint32_t name_offset;
            size_t value_end;
            size_t aligned_end;
            const char *name;
            enum fdt_error error;

            if (parser->depth == 0 || end - cursor < 8) {
                return FDT_ERROR_STRUCTURE;
            }
            length = read_be32(view->blob + cursor);
            name_offset = read_be32(view->blob + cursor + 4);
            cursor += 8;
            if (
                !add_size(cursor, length, &value_end)
                || !align_size(value_end, 4, &aligned_end)
                || aligned_end > end
            ) {
                return FDT_ERROR_STRUCTURE;
            }
            error = read_property_name(view, name_offset, &name);
            if (error != FDT_OK) {
                return error;
            }
            error = handle_property(
                parser,
                name,
                view->blob + cursor,
                length
            );
            if (error != FDT_OK) {
                return error;
            }
            cursor = aligned_end;
        } else if (token == FDT_NOP) {
            continue;
        } else if (token == FDT_END) {
            if (
                parser->depth != 0
                || !parser->saw_root
                || !parser->root_closed
                || cursor != end
            ) {
                return FDT_ERROR_STRUCTURE;
            }
            if (parser->memory_map->memory_range_count == 0) {
                return FDT_ERROR_NO_MEMORY;
            }
            finalize_platform_info(parser);
            return FDT_OK;
        } else {
            return FDT_ERROR_STRUCTURE;
        }
    }
    return FDT_ERROR_STRUCTURE;
}

enum fdt_error fdt_parse_platform(
    const void *blob,
    size_t available_size,
    struct fdt_memory_map *memory_map,
    struct fdt_platform_info *platform
)
{
    struct fdt_parser parser;
    enum fdt_error error;

    if (blob == NULL || memory_map == NULL) {
        return FDT_ERROR_ARGUMENT;
    }

    zero_bytes(memory_map, sizeof(*memory_map));
    if (platform != NULL) {
        zero_bytes(platform, sizeof(*platform));
        for (size_t i = 0; i < FDT_MAX_CPUS; ++i) {
            platform->plic.hart_s_contexts[i] = -1;
            platform->aia.hart_imsic_file[i] = -1;
        }
    }

    zero_bytes(&parser, sizeof(parser));
    parser.memory_map = memory_map;
    parser.platform = platform;

    error = validate_header(blob, available_size, &parser.view);
    if (error != FDT_OK) {
        return error;
    }
    memory_map->blob_size = (uint32_t)parser.view.total_size;
    error = parse_reservation_map(&parser.view, memory_map);
    if (error != FDT_OK) {
        return error;
    }

    return parse_structure(&parser);
}

enum fdt_error fdt_parse_memory_map(
    const void *blob,
    size_t available_size,
    struct fdt_memory_map *memory_map
)
{
    return fdt_parse_platform(blob, available_size, memory_map, NULL);
}

const char *fdt_error_name(enum fdt_error error)
{
    switch (error) {
    case FDT_OK:
        return "ok";
    case FDT_ERROR_ARGUMENT:
        return "argument";
    case FDT_ERROR_TRUNCATED:
        return "truncated";
    case FDT_ERROR_MAGIC:
        return "magic";
    case FDT_ERROR_VERSION:
        return "version";
    case FDT_ERROR_LAYOUT:
        return "layout";
    case FDT_ERROR_STRUCTURE:
        return "structure";
    case FDT_ERROR_STRING:
        return "string";
    case FDT_ERROR_CELLS:
        return "cells";
    case FDT_ERROR_PROPERTY:
        return "property";
    case FDT_ERROR_RANGE:
        return "range";
    case FDT_ERROR_CAPACITY:
        return "capacity";
    case FDT_ERROR_DEPTH:
        return "depth";
    case FDT_ERROR_NO_MEMORY:
        return "no-memory";
    }
    return "unknown";
}
