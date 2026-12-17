#ifndef MICROS_SERVERS_TTY_UART_BUS_H
#define MICROS_SERVERS_TTY_UART_BUS_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/fdt.h"

struct micros_tty_hw_mmio_ops {
    uint8_t (*read8)(void *context, uintptr_t address);
    void (*write8)(void *context, uintptr_t address, uint8_t value);
    uint32_t (*read32)(void *context, uintptr_t address);
    void (*write32)(void *context, uintptr_t address, uint32_t value);
    void *context;
};

struct micros_tty_hw_bus {
    enum micros_uart_kind kind;
    uintptr_t base;
    uint32_t reg_shift;
    uint32_t reg_io_width;
    const struct micros_tty_hw_mmio_ops *mmio;
    /* SiFive UART0 NS16550A-compatible bus adapter shadows */
    bool rx_valid;
    uint8_t rx_byte;
    uint8_t ier_shadow;
    uint8_t lcr_shadow;
    uint8_t mcr_shadow;
};

void micros_tty_hw_bus_init(
    struct micros_tty_hw_bus *hw,
    enum micros_uart_kind kind,
    uintptr_t base,
    uint32_t reg_shift,
    uint32_t reg_io_width,
    const struct micros_tty_hw_mmio_ops *mmio_or_null
);

uint8_t micros_tty_hw_bus_read(void *context, uint8_t offset);
void micros_tty_hw_bus_write(void *context, uint8_t offset, uint8_t value);

#endif
