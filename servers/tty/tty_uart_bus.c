#include "servers/tty/tty_uart_bus.h"

#include <stddef.h>

#include "servers/tty/tty_uart.h"

enum {
    DW_UART_USR_INDEX = 31,
    DW_UART_USR_BUSY = 0x01,
    DW_UART_IIR_BUSY_DETECT = 0x07,

    NS_IER_RX = 0x01,
    NS_IER_TX = 0x02,
    NS_IIR_NO_PENDING = 0x01,
    NS_IIR_TX_EMPTY = 0x02,
    NS_IIR_RX_DATA = 0x04,
    NS_FCR_CLEAR_RX = 0x02,
    NS_LCR_DLAB = 0x80,
    NS_LSR_DATA_READY = 0x01,
    NS_LSR_THRE = 0x20,
    NS_LSR_TEMT = 0x40,

    SIFIVE_TXDATA = 0x00,
    SIFIVE_RXDATA = 0x04,
    SIFIVE_TXCTRL = 0x08,
    SIFIVE_RXCTRL = 0x0c,
    SIFIVE_IE = 0x10,
    SIFIVE_IP = 0x14,
    SIFIVE_TXCTRL_ENABLE_WM1 = (1U << 16) | 1U,
    SIFIVE_RXCTRL_ENABLE_WM0 = 1U,
    SIFIVE_IE_TXWM = 1U << 0,
    SIFIVE_IE_RXWM = 1U << 1,
    SIFIVE_IP_TXWM = 1U << 0,
    SIFIVE_IP_RXWM = 1U << 1,
    SIFIVE_DRAIN_LIMIT = 16,
};

#define SIFIVE_FIFO_FLAG UINT32_C(0x80000000)

static uint8_t hw_read8(const struct micros_tty_hw_bus *hw, uintptr_t address)
{
    if (hw->mmio != NULL && hw->mmio->read8 != NULL) {
        return hw->mmio->read8(hw->mmio->context, address);
    }
    return *(const volatile uint8_t *)address;
}

static void hw_write8(const struct micros_tty_hw_bus *hw, uintptr_t address, uint8_t value)
{
    if (hw->mmio != NULL && hw->mmio->write8 != NULL) {
        hw->mmio->write8(hw->mmio->context, address, value);
        return;
    }
    *(volatile uint8_t *)address = value;
}

static uint32_t hw_read32(const struct micros_tty_hw_bus *hw, uintptr_t address)
{
    if (hw->mmio != NULL && hw->mmio->read32 != NULL) {
        return hw->mmio->read32(hw->mmio->context, address);
    }
    return *(const volatile uint32_t *)address;
}

static void hw_write32(const struct micros_tty_hw_bus *hw, uintptr_t address, uint32_t value)
{
    if (hw->mmio != NULL && hw->mmio->write32 != NULL) {
        hw->mmio->write32(hw->mmio->context, address, value);
        return;
    }
    *(volatile uint32_t *)address = value;
}

static uint8_t ns_read(const struct micros_tty_hw_bus *hw, uint32_t index)
{
    uintptr_t address = hw->base + ((uintptr_t)index << hw->reg_shift);

    if (hw->reg_io_width == 4U) {
        return (uint8_t)(hw_read32(hw, address) & 0xffU);
    }
    return hw_read8(hw, address);
}

static void ns_write(const struct micros_tty_hw_bus *hw, uint32_t index, uint8_t value)
{
    uintptr_t address = hw->base + ((uintptr_t)index << hw->reg_shift);

    if (hw->reg_io_width == 4U) {
        hw_write32(hw, address, (uint32_t)value);
    } else {
        hw_write8(hw, address, value);
    }
}

void micros_tty_hw_bus_init(
    struct micros_tty_hw_bus *hw,
    enum micros_uart_kind kind,
    uintptr_t base,
    uint32_t reg_shift,
    uint32_t reg_io_width,
    const struct micros_tty_hw_mmio_ops *mmio_or_null
)
{
    if (hw == NULL) {
        return;
    }
    hw->kind = kind != MICROS_UART_KIND_NONE ? kind : MICROS_UART_KIND_NS16550A;
    hw->base = base;
    hw->reg_shift = reg_shift;
    hw->reg_io_width = reg_io_width == 4U ? 4U : 1U;
    hw->mmio = mmio_or_null;
    hw->ier_shadow = 0U;
    hw->lcr_shadow = 0U;
    hw->mcr_shadow = 0U;
}

uint8_t micros_tty_hw_bus_read(void *context, uint8_t offset)
{
    struct micros_tty_hw_bus *hw = context;

    if (hw == NULL) {
        return 0U;
    }
    if (hw->kind == MICROS_UART_KIND_SIFIVE) {
        switch (offset) {
        case MICROS_TTY_UART_REGISTER_RBR_THR_DLL: {
            uint32_t rx;

            if ((hw->lcr_shadow & NS_LCR_DLAB) != 0U) {
                return 2U;
            }
            rx = hw_read32(hw, hw->base + SIFIVE_RXDATA);
            return (rx & SIFIVE_FIFO_FLAG) == 0U ? (uint8_t)(rx & 0xffU) : 0U;
        }
        case MICROS_TTY_UART_REGISTER_IER_DLM:
            return (hw->lcr_shadow & NS_LCR_DLAB) != 0U ? 0U : hw->ier_shadow;
        case MICROS_TTY_UART_REGISTER_IIR_FCR: {
            /* Non-destructive IP check: RXCNT=0 -> IP.RXWM iff RX FIFO non-empty;
             * TXCNT=1 -> IP.TXWM iff TX FIFO empty. Never pops RXDATA outside RBR. */
            uint32_t ip = hw_read32(hw, hw->base + SIFIVE_IP);

            if ((hw->ier_shadow & NS_IER_RX) != 0U && (ip & SIFIVE_IP_RXWM) != 0U) {
                return NS_IIR_RX_DATA;
            }
            if ((hw->ier_shadow & NS_IER_TX) != 0U && (ip & SIFIVE_IP_TXWM) != 0U) {
                return NS_IIR_TX_EMPTY;
            }
            return NS_IIR_NO_PENDING;
        }
        case MICROS_TTY_UART_REGISTER_LCR:
            return hw->lcr_shadow;
        case MICROS_TTY_UART_REGISTER_MCR:
            return hw->mcr_shadow;
        case MICROS_TTY_UART_REGISTER_LSR: {
            uint32_t ip = hw_read32(hw, hw->base + SIFIVE_IP);
            uint32_t tx = hw_read32(hw, hw->base + SIFIVE_TXDATA);
            uint8_t lsr = 0U;

            if ((ip & SIFIVE_IP_RXWM) != 0U) {
                lsr |= NS_LSR_DATA_READY;
            }
            if ((tx & SIFIVE_FIFO_FLAG) == 0U) {
                lsr |= NS_LSR_THRE;
            }
            if ((ip & SIFIVE_IP_TXWM) != 0U) {
                lsr |= NS_LSR_TEMT;
            }
            return lsr;
        }
        case MICROS_TTY_UART_REGISTER_MSR:
        default:
            return 0U;
        }
    }

    if (
        hw->kind == MICROS_UART_KIND_DW_APB
        || (hw->kind == MICROS_UART_KIND_NS16550A
            && (hw->reg_shift != 0U || hw->reg_io_width == 4U))
    ) {
        if (hw->kind == MICROS_UART_KIND_DW_APB && offset == MICROS_TTY_UART_REGISTER_IIR_FCR) {
            uint8_t iir = ns_read(hw, offset);

            if ((iir & 0x0fU) == DW_UART_IIR_BUSY_DETECT) {
                (void)ns_read(hw, DW_UART_USR_INDEX);
                iir = ns_read(hw, offset);
            }
            return iir;
        }
        if ((hw->lcr_shadow & NS_LCR_DLAB) != 0U) {
            if (offset == MICROS_TTY_UART_REGISTER_RBR_THR_DLL) {
                return 2U;
            }
            if (offset == MICROS_TTY_UART_REGISTER_IER_DLM) {
                return 0U;
            }
        }
    }
    return ns_read(hw, offset);
}

void micros_tty_hw_bus_write(void *context, uint8_t offset, uint8_t value)
{
    struct micros_tty_hw_bus *hw = context;

    if (hw == NULL) {
        return;
    }
    if (hw->kind == MICROS_UART_KIND_SIFIVE) {
        switch (offset) {
        case MICROS_TTY_UART_REGISTER_RBR_THR_DLL:
            if ((hw->lcr_shadow & NS_LCR_DLAB) == 0U) {
                hw_write32(hw, hw->base + SIFIVE_TXDATA, (uint32_t)value);
            }
            return;
        case MICROS_TTY_UART_REGISTER_IER_DLM:
            if ((hw->lcr_shadow & NS_LCR_DLAB) == 0U) {
                uint32_t ie = 0U;

                hw->ier_shadow = value;
                if ((value & NS_IER_RX) != 0U) {
                    ie |= SIFIVE_IE_RXWM;
                }
                if ((value & NS_IER_TX) != 0U) {
                    ie |= SIFIVE_IE_TXWM;
                }
                hw_write32(hw, hw->base + SIFIVE_IE, ie);
            }
            return;
        case MICROS_TTY_UART_REGISTER_IIR_FCR:
            hw_write32(hw, hw->base + SIFIVE_TXCTRL, SIFIVE_TXCTRL_ENABLE_WM1);
            hw_write32(hw, hw->base + SIFIVE_RXCTRL, SIFIVE_RXCTRL_ENABLE_WM0);
            if ((value & NS_FCR_CLEAR_RX) != 0U) {
                for (uint32_t i = 0; i < SIFIVE_DRAIN_LIMIT; ++i) {
                    if ((hw_read32(hw, hw->base + SIFIVE_RXDATA) & SIFIVE_FIFO_FLAG) != 0U) {
                        break;
                    }
                }
            }
            return;
        case MICROS_TTY_UART_REGISTER_LCR:
            hw->lcr_shadow = value;
            return;
        case MICROS_TTY_UART_REGISTER_MCR:
            hw->mcr_shadow = value;
            return;
        default:
            return;
        }
    }

    if (
        hw->kind == MICROS_UART_KIND_DW_APB
        || (hw->kind == MICROS_UART_KIND_NS16550A
            && (hw->reg_shift != 0U || hw->reg_io_width == 4U))
    ) {
        /* Preserve firmware baud divisor on DW-APB and strided/32-bit SoC NS16550A UARTs. */
        if (offset == MICROS_TTY_UART_REGISTER_LCR) {
            hw->lcr_shadow = value;
            if ((value & NS_LCR_DLAB) != 0U) {
                return;
            }
            if (
                hw->kind == MICROS_UART_KIND_DW_APB
                && (ns_read(hw, DW_UART_USR_INDEX) & DW_UART_USR_BUSY) != 0U
            ) {
                return;
            }
            ns_write(hw, offset, value);
            return;
        }
        if (
            (hw->lcr_shadow & NS_LCR_DLAB) != 0U
            && (offset == MICROS_TTY_UART_REGISTER_RBR_THR_DLL
                || offset == MICROS_TTY_UART_REGISTER_IER_DLM)
        ) {
            return;
        }
    }

    ns_write(hw, offset, value);
}
