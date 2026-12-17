#ifndef MICROS_CONSOLE_CONFIG_H
#define MICROS_CONSOLE_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fdt.h"
#include "micros/sv39.h"
#include "micros/tty.h"

enum {
    MICROS_CONSOLE_CONFIG_MAX_IRQ = 127,
    MICROS_CONSOLE_SIFIVE_REG_SPAN = 0x18,
};

struct micros_platform_console_config {
    uint64_t physical_base;
    uint32_t mapped_length;
    uint32_t irq_source;
    enum micros_uart_kind uart_kind;
    uint32_t reg_shift;
    uint32_t reg_io_width;
    uint32_t page_offset;
};

static inline bool micros_console_uart_geometry_valid(
    enum micros_uart_kind kind,
    uint32_t reg_shift,
    uint32_t reg_io_width,
    uint32_t page_offset,
    uint32_t *reg_span_out
)
{
    uint32_t span = 0U;

    if (reg_shift > 3U || (reg_io_width != 1U && reg_io_width != 4U)) {
        return false;
    }
    if (page_offset >= MICROS_SV39_PAGE_SIZE) {
        return false;
    }
    switch (kind) {
    case MICROS_UART_KIND_SIFIVE:
        if (reg_io_width != 4U || (page_offset & 3U) != 0U) {
            return false;
        }
        span = MICROS_CONSOLE_SIFIVE_REG_SPAN;
        break;
    case MICROS_UART_KIND_DW_APB:
        if (reg_io_width == 4U && ((page_offset & 3U) != 0U || reg_shift < 2U)) {
            return false;
        }
        span = (31U << reg_shift) + reg_io_width;
        break;
    case MICROS_UART_KIND_NS16550A:
        if (reg_io_width == 4U && ((page_offset & 3U) != 0U || reg_shift < 2U)) {
            return false;
        }
        span = (7U << reg_shift) + reg_io_width;
        break;
    case MICROS_UART_KIND_NONE:
    default:
        return false;
    }
    if (span == 0U || page_offset > MICROS_SV39_PAGE_SIZE - span) {
        return false;
    }
    if (reg_span_out != NULL) {
        *reg_span_out = span;
    }
    return true;
}

static inline void micros_console_config_pack(
    uint64_t physical_base,
    uint32_t mapped_length,
    uint32_t irq_source,
    enum micros_uart_kind uart_kind,
    uint32_t reg_shift,
    uint32_t reg_io_width,
    uint32_t page_offset,
    uint64_t *word1_out,
    uint64_t *word2_out
)
{
    uint64_t pages = mapped_length / MICROS_SV39_PAGE_SIZE;

    *word1_out = physical_base;
    *word2_out =
        ((uint64_t)(irq_source & 0xffffU))
        | (((uint64_t)((uint32_t)uart_kind & 0xffU)) << 16)
        | (((uint64_t)(reg_shift & 0xfU)) << 24)
        | (((uint64_t)(reg_io_width & 0xfU)) << 28)
        | (((uint64_t)(page_offset & 0xffffU)) << 32)
        | (((uint64_t)(pages & 0xffffU)) << 48);
}

static inline bool micros_console_config_unpack(
    uint64_t word1,
    uint64_t word2,
    struct micros_platform_console_config *out
)
{
    uint32_t irq;
    uint32_t kind;
    uint32_t shift;
    uint32_t width;
    uint32_t offset;
    uint32_t pages;

    if (out == NULL) {
        return false;
    }
    if (word1 == 0U && word2 == 0U) {
        out->physical_base = MICROS_TTY_UART_PHYSICAL_BASE;
        out->mapped_length = (uint32_t)MICROS_TTY_UART_MAPPED_LENGTH;
        out->irq_source = MICROS_TTY_UART_IRQ_SOURCE;
        out->uart_kind = MICROS_UART_KIND_NS16550A;
        out->reg_shift = 0U;
        out->reg_io_width = 1U;
        out->page_offset = 0U;
        return true;
    }
    irq = (uint32_t)(word2 & 0xffffU);
    kind = (uint32_t)((word2 >> 16) & 0xffU);
    shift = (uint32_t)((word2 >> 24) & 0xfU);
    width = (uint32_t)((word2 >> 28) & 0xfU);
    offset = (uint32_t)((word2 >> 32) & 0xffffU);
    pages = (uint32_t)((word2 >> 48) & 0xffffU);
    if (
        word1 == 0U
        || (word1 % MICROS_SV39_PAGE_SIZE) != 0U
        || irq == 0U
        || irq > MICROS_CONSOLE_CONFIG_MAX_IRQ
        || pages != 1U
        || !micros_console_uart_geometry_valid(
            (enum micros_uart_kind)kind, shift, width, offset, NULL
        )
    ) {
        return false;
    }
    out->physical_base = word1;
    out->mapped_length = pages * MICROS_SV39_PAGE_SIZE;
    out->irq_source = irq;
    out->uart_kind = (enum micros_uart_kind)kind;
    out->reg_shift = shift;
    out->reg_io_width = width;
    out->page_offset = offset;
    return true;
}

#endif
