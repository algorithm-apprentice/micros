#include "arch/riscv64/platform.h"
#include "kernel/diagnostic/panic_control.h"
#include "micros/kernel_memory_map.h"
#include "tests/qemu/panic_trace_kernel.h"
#include "arch/riscv64/interrupt.h"
#include "tests/qemu/terminal_failure_kernel.h"
#include "micros/work_observation.h"
#include "kernel/tty/uart_console_core.h"
#include "micros/panic.h"
#include "kernel/diagnostic/diagnostic_history.h"
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
#include "tests/qemu/diagnostic_history_kernel.h"
#endif

enum {
    /* NS16550A / DW-APB register indices */
    UART_THR = 0,
    UART_DLL = 0,
    UART_IER = 1,
    UART_DLM = 1,
    UART_LCR = 3,
    UART_LSR = 5,
    UART_LCR_8N1 = 3,
    UART_LCR_DLAB = 1 << 7,
    UART_DIVISOR_LSB = 2,
    UART_DIVISOR_MSB = 0,
    UART_LSR_THR_EMPTY = 1 << 5,
    UART_LSR_TRANSMITTER_EMPTY = 1 << 6,

    /* SiFive UART0 32-bit register byte offsets */
    SIFIVE_UART_TXDATA = 0x00,
    SIFIVE_UART_RXDATA = 0x04,
    SIFIVE_UART_TXCTRL = 0x08,
    SIFIVE_UART_RXCTRL = 0x0c,
    SIFIVE_UART_IE = 0x10,
    SIFIVE_UART_IP = 0x14,
    SIFIVE_UART_TXCTRL_TXEN = 1,
    SIFIVE_UART_TXCTRL_TXCNT1 = 1 << 16,
    SIFIVE_UART_IP_TXWM = 1,
};

#define SIFIVE_UART_TXDATA_FULL UINT32_C(0x80000000)

static struct micros_platform_uart active_uart = {
    .kind = MICROS_UART_KIND_NS16550A,
    .page_base = MICROS_RISCV_UART0_BASE,
    .page_offset = 0U,
    .mapped_length = 4096U,
    .irq_source = 10U,
    .reg_shift = 0U,
    .reg_io_width = 1U,
    .clock_frequency = 0U,
};

static struct micros_uart_console_state uart_console_state = {
    .initialization_magic =
        MICROS_UART_CONSOLE_INITIALIZATION_MAGIC,
    .owner = MICROS_UART_CONSOLE_OWNER_EARLY,
};

static uintptr_t uart_mmio_base(void)
{
    return micros_mmio_phys_to_virt(active_uart.page_base + (uint64_t)active_uart.page_offset);
}

static uint32_t uart_ns_read(uint32_t reg)
{
    uintptr_t addr = uart_mmio_base() + ((uintptr_t)reg << active_uart.reg_shift);

    if (active_uart.reg_io_width == 4U) {
        return *(const volatile uint32_t *)addr & 0xffU;
    }
    return *(const volatile uint8_t *)addr;
}

static void uart_ns_write(uint32_t reg, uint8_t value)
{
    uintptr_t addr = uart_mmio_base() + ((uintptr_t)reg << active_uart.reg_shift);

    if (active_uart.reg_io_width == 4U) {
        *(volatile uint32_t *)addr = (uint32_t)value;
    } else {
        *(volatile uint8_t *)addr = value;
    }
}

static uint32_t uart_sifive_read(uint32_t byte_offset)
{
    return *(const volatile uint32_t *)(uart_mmio_base() + (uintptr_t)byte_offset);
}

static void uart_sifive_write(uint32_t byte_offset, uint32_t value)
{
    *(volatile uint32_t *)(uart_mmio_base() + (uintptr_t)byte_offset) = value;
}

void uart_configure_platform(const struct micros_platform_uart *uart)
{
    if (uart == NULL || uart->kind == MICROS_UART_KIND_NONE || uart->page_base == 0U) {
        return;
    }
    active_uart = *uart;
    if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
        /* Ensure TX is enabled with TXCNT=1 (so IP.TXWM reports TX FIFO empty) without disturbing baud. */
        uint32_t txctrl = uart_sifive_read(SIFIVE_UART_TXCTRL);

        if ((txctrl & SIFIVE_UART_TXCTRL_TXEN) == 0U || ((txctrl >> 16) & 7U) == 0U) {
            txctrl = (txctrl & ~(UINT32_C(7) << 16))
                | (uint32_t)SIFIVE_UART_TXCTRL_TXCNT1
                | (uint32_t)SIFIVE_UART_TXCTRL_TXEN;
            uart_sifive_write(SIFIVE_UART_TXCTRL, txctrl);
            riscv_mmio_fence();
        }
    }
}

bool uart_wait_transmitter_empty(uint64_t max_attempts)
{
    uint64_t attempt;

    for (attempt = 0; attempt < max_attempts; ++attempt) {
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
            if ((uart_sifive_read(SIFIVE_UART_IP) & (uint32_t)SIFIVE_UART_IP_TXWM) != 0U) {
                return true;
            }
        } else {
            if ((uart_ns_read(UART_LSR) & (UART_LSR_THR_EMPTY | UART_LSR_TRANSMITTER_EMPTY))
                == (UART_LSR_THR_EMPTY | UART_LSR_TRANSMITTER_EMPTY)) {
                return true;
            }
        }
    }
    return false;
}

static void uart_write_character(char character)
{
    uint32_t failed = 0;

    if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
        while ((uart_sifive_read(SIFIVE_UART_TXDATA) & SIFIVE_UART_TXDATA_FULL) != 0U) {
            if (++failed == UINT32_C(100000)) {
                micros_panic_terminate_no_console();
            }
        }
        uart_sifive_write(SIFIVE_UART_TXDATA, (uint32_t)(uint8_t)character);
    } else {
        while (MICROS_TEST_WORK_COMPARE(
            "terminal-thre-poll", MICROS_WORK_OWNER_KERNEL_DIAGNOSTIC,
            (MICROS_TERMINAL_TEST_LSR(
                 MICROS_PANIC_TRACE_TEST_LSR((uint8_t)uart_ns_read(UART_LSR)), false
             ) & UART_LSR_THR_EMPTY) == 0
        )) {
            if (++failed == UINT32_C(100000)) {
                micros_panic_terminate_no_console();
            }
        }
        uart_ns_write(UART_THR, (uint8_t)character);
    }
#ifdef MICROS_BUILD_PANIC_TRACE_TEST
    micros_panic_trace_test_thr();
#endif
#ifdef MICROS_BUILD_TERMINAL_FAILURE_TEST
    micros_terminal_test_thr();
#endif
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    micros_diagnostic_test_observe_thr();
#endif
}

static void uart_write_direct(const char *text)
{
    if (!micros_uart_console_output_allowed(&uart_console_state)) {
        MICROS_PANIC(0, "console-owner-violation");
    }
    while (*text != '\0') {
        if (*text == '\n') {
            uart_write_character('\r');
        }
        uart_write_character(*text);
        ++text;
    }
}

static void uart_write_hex64_direct(uint64_t value)
{
    static const char digits[] = "0123456789abcdef";
    int shift;

    uart_write("0x");
    for (shift = 60; shift >= 0; shift -= 4) {
        uint8_t digit = (uint8_t)((value >> (unsigned int)shift) & 0xfU);

        uart_write_character(digits[digit]);
    }
}

static bool uart_panic_mode(void)
{
    return uart_console_state.owner == MICROS_UART_CONSOLE_OWNER_PANIC;
}

static void uart_write_logical_byte(uint8_t byte)
{
    if (!uart_console_state.quiesced) {
        if (byte == (uint8_t)'\n') {
            uart_write_character('\r');
        }
        uart_write_character((char)byte);
    }
    micros_diagnostic_record_byte(byte);
}

static void uart_write_record(const char *text)
{
    uintptr_t saved_status = riscv_irq_save();

    if (
        micros_uart_console_validate(&uart_console_state) != MICROS_UART_CONSOLE_OK
        || uart_console_state.owner == MICROS_UART_CONSOLE_OWNER_PANIC
        || !micros_diagnostic_history_valid(micros_diagnostic_history_state())
    ) {
        MICROS_PANIC(0, "diagnostic-console-invariant");
    }
    while (*text != '\0') {
        uart_write_logical_byte((uint8_t)*text);
        ++text;
    }
    micros_diagnostic_record_end();
    riscv_irq_restore(saved_status);
}

static void uart_write_hex64_record(uint64_t value)
{
    static const char digits[] = "0123456789abcdef";
    uintptr_t saved_status = riscv_irq_save();
    int shift;

    if (
        micros_uart_console_validate(&uart_console_state) != MICROS_UART_CONSOLE_OK
        || uart_console_state.owner == MICROS_UART_CONSOLE_OWNER_PANIC
        || !micros_diagnostic_history_valid(micros_diagnostic_history_state())
    ) {
        MICROS_PANIC(0, "diagnostic-console-invariant");
    }
    uart_write_logical_byte((uint8_t)'0');
    uart_write_logical_byte((uint8_t)'x');
    for (shift = 60; shift >= 0; shift -= 4) {
        uint8_t digit = (uint8_t)((value >> (unsigned int)shift) & 0xfU);

        uart_write_logical_byte((uint8_t)digits[digit]);
    }
    micros_diagnostic_record_end();
    riscv_irq_restore(saved_status);
}

void uart_write(const char *text)
{
    if (uart_panic_mode()) {
        uart_write_direct(text);
        return;
    }
    uart_write_record(text);
}

void uart_write_hex64(uint64_t value)
{
    if (uart_panic_mode()) {
        uart_write_hex64_direct(value);
        return;
    }
    uart_write_hex64_record(value);
}

bool uart_console_panic_is_active(void)
{
    bool active = (
        micros_uart_console_validate(&uart_console_state)
            == MICROS_UART_CONSOLE_OK
        && uart_console_state.owner
            == MICROS_UART_CONSOLE_OWNER_PANIC
        && uart_console_state.quiesced
        && !riscv_irq_is_enabled()
        && !riscv_external_interrupt_is_enabled()
    );

    if (!active) {
        return false;
    }
    if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
        return uart_sifive_read(SIFIVE_UART_IE) == 0U
            && (uart_sifive_read(SIFIVE_UART_TXCTRL) & SIFIVE_UART_TXCTRL_TXEN) != 0U;
    }
    if (
        active_uart.kind == MICROS_UART_KIND_DW_APB
        || (active_uart.kind == MICROS_UART_KIND_NS16550A
            && (active_uart.reg_shift != 0U || active_uart.reg_io_width == 4U))
    ) {
        return uart_ns_read(UART_IER) == 0U;
    }
    if (uart_ns_read(UART_LCR) != UART_LCR_8N1 || uart_ns_read(UART_IER) != 0U) {
        return false;
    }
    uart_ns_write(UART_LCR, UART_LCR_8N1 | UART_LCR_DLAB);
    riscv_mmio_fence();
    active = (
        uart_ns_read(UART_DLL) == UART_DIVISOR_LSB
        && uart_ns_read(UART_DLM) == UART_DIVISOR_MSB
    );
    uart_ns_write(UART_LCR, UART_LCR_8N1);
    riscv_mmio_fence();
    return active;
}

bool uart_panic_seize(void)
{
    bool repaired = false;

#ifdef MICROS_BUILD_PANIC_TRACE_TEST
    micros_panic_trace_test_seizure();
#endif
#ifdef MICROS_BUILD_TERMINAL_FAILURE_TEST
    micros_terminal_test_seizure();
#endif
    (void)riscv_irq_save();
    riscv_external_interrupt_disable();
    if (
        micros_uart_console_panic(&uart_console_state)
        != MICROS_UART_CONSOLE_OK
    ) {
        uart_console_state.initialization_magic = MICROS_UART_CONSOLE_INITIALIZATION_MAGIC;
        uart_console_state.owner = MICROS_UART_CONSOLE_OWNER_PANIC;
        uart_console_state.quiesced = true;
        repaired = true;
    }
    if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
        uint32_t txctrl = uart_sifive_read(SIFIVE_UART_TXCTRL);

        uart_sifive_write(SIFIVE_UART_IE, 0U);
        uart_sifive_write(
            SIFIVE_UART_TXCTRL,
            (txctrl & ~(UINT32_C(7) << 16))
                | (uint32_t)SIFIVE_UART_TXCTRL_TXCNT1
                | (uint32_t)SIFIVE_UART_TXCTRL_TXEN
        );
    } else if (
        active_uart.kind == MICROS_UART_KIND_DW_APB
        || (active_uart.kind == MICROS_UART_KIND_NS16550A
            && (active_uart.reg_shift != 0U || active_uart.reg_io_width == 4U))
    ) {
        /* Preserve firmware baud divisor on DW-APB and strided/32-bit SoC NS16550A UARTs. */
        uart_ns_write(UART_IER, 0);
    } else {
        uart_ns_write(UART_LCR, UART_LCR_8N1);
        uart_ns_write(UART_IER, 0);
        uart_ns_write(UART_LCR, UART_LCR_8N1 | UART_LCR_DLAB);
        uart_ns_write(UART_DLL, UART_DIVISOR_LSB);
        uart_ns_write(UART_DLM, UART_DIVISOR_MSB);
        uart_ns_write(UART_LCR, UART_LCR_8N1);
    }
    riscv_mmio_fence();
    return repaired;
}

void uart_flush(void)
{
    uint32_t failed = 0;

    if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
        while ((uart_sifive_read(SIFIVE_UART_IP) & (uint32_t)SIFIVE_UART_IP_TXWM) == 0U) {
            if (++failed == UINT32_C(100000)) {
                micros_panic_terminate_no_console();
            }
        }
        return;
    }
    while (MICROS_TEST_WORK_COMPARE(
        "terminal-temt-poll", MICROS_WORK_OWNER_KERNEL_DIAGNOSTIC,
        (MICROS_TERMINAL_TEST_LSR((uint8_t)uart_ns_read(UART_LSR), true)
            & UART_LSR_TRANSMITTER_EMPTY) == 0
    )) {
        if (++failed == UINT32_C(100000)) {
            micros_panic_terminate_no_console();
        }
    }
}

bool uart_console_begin_preflight(void)
{
    return (
        micros_uart_console_preflight_begin(&uart_console_state)
        == MICROS_UART_CONSOLE_OK
    );
}

void uart_console_begin_quiesce_prevalidated(void)
{
    uart_flush();
    if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
        uart_sifive_write(SIFIVE_UART_IE, 0U);
    } else {
        uart_ns_write(UART_IER, 0);
    }
    riscv_mmio_fence();
    if (
        micros_uart_console_quiesce(&uart_console_state)
        != MICROS_UART_CONSOLE_OK
    ) {
        MICROS_PANIC(0, "console-quiesce-invariant");
    }
    micros_diagnostic_handoff();
}

void uart_console_handoff_commit_prevalidated(void)
{
    if (
        micros_uart_console_commit_handoff(&uart_console_state)
        != MICROS_UART_CONSOLE_OK
    ) {
        MICROS_PANIC(0, "console-handoff-invariant");
    }
}

bool uart_console_handoff_is_active(void)
{
    return (
        micros_uart_console_validate(&uart_console_state)
            == MICROS_UART_CONSOLE_OK
        && uart_console_state.owner
            == MICROS_UART_CONSOLE_OWNER_TTY
        && uart_console_state.quiesced
    );
}

bool uart_console_handoff_is_quiesced(void)
{
    if (!uart_console_handoff_is_active()) {
        return false;
    }
    if (active_uart.kind == MICROS_UART_KIND_SIFIVE) {
        return uart_sifive_read(SIFIVE_UART_IE) == 0U;
    }
    return uart_ns_read(UART_IER) == 0U;
}

#ifdef MICROS_BUILD_TERMINAL_FAILURE_TEST
void micros_terminal_test_corrupt_console(void)
{
    uart_console_state.initialization_magic ^= UINT64_C(1);
}
#endif
