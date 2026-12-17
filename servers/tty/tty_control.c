#include "servers/tty/tty_control.h"

#include <stdint.h>

#include "lib/runtime/raw_syscall.h"
#include "micros/syscall_abi.h"
#include "micros/tty.h"
#include "micros/diagnostic.h"

static uint64_t tty_control_uart_physical_base = MICROS_TTY_UART_PHYSICAL_BASE;
static uint64_t tty_control_uart_mapped_length = MICROS_TTY_UART_MAPPED_LENGTH;
static uint32_t tty_control_uart_irq_source = MICROS_TTY_UART_IRQ_SOURCE;

void micros_tty_control_configure(
    uint64_t physical_base,
    uint64_t mapped_length,
    uint32_t irq_source
)
{
    tty_control_uart_physical_base = physical_base;
    tty_control_uart_mapped_length = mapped_length;
    tty_control_uart_irq_source = irq_source;
}

micros_runtime_result_t micros_tty_control_commit(
    micros_endpoint_t self_endpoint
)
{
    uint64_t irq_and_length;

    if (
        self_endpoint == MICROS_ENDPOINT_NONE
        || self_endpoint == MICROS_ENDPOINT_ANY
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    irq_and_length =
        (uint64_t)tty_control_uart_irq_source << 32
        | tty_control_uart_mapped_length;
    return micros_runtime_raw_syscall(
        MICROS_TTY_CONTROL_COMMIT,
        MICROS_TTY_CONTROL_VERSION,
        MICROS_TTY_SERVICE_ID,
        self_endpoint,
        MICROS_TTY_UART_VIRTUAL_BASE,
        tty_control_uart_physical_base,
        irq_and_length,
        MICROS_SYSCALL_ABI_TTY_CONTROL
    );
}

micros_runtime_result_t micros_tty_control_irq_complete(void)
{
    return micros_runtime_raw_syscall(
        MICROS_TTY_CONTROL_IRQ_COMPLETE,
        MICROS_TTY_CONTROL_VERSION,
        tty_control_uart_irq_source,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_TTY_CONTROL
    );
}

uint64_t micros_tty_control_clock_read(void *context)
{
    (void)context;
    micros_runtime_result_t ticks = micros_runtime_raw_syscall(
        MICROS_TTY_CONTROL_CLOCK_READ, MICROS_TTY_CONTROL_VERSION, 0, 0, 0, 0, 0,
        MICROS_SYSCALL_ABI_TTY_CONTROL
    );

    if (ticks < 0) {
        __builtin_trap();
    }
    return (uint64_t)ticks;
}

micros_runtime_result_t micros_tty_control_diagnostic_register(
    micros_endpoint_t self_endpoint,
    uint8_t *snapshot
)
{
    if (
        self_endpoint == MICROS_ENDPOINT_NONE || self_endpoint == MICROS_ENDPOINT_ANY
        || snapshot == NULL || (uintptr_t)snapshot % 4096 != 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_TTY_CONTROL_DIAGNOSTIC_REGISTER, MICROS_TTY_CONTROL_VERSION,
        MICROS_TTY_SERVICE_ID, self_endpoint, (uintptr_t)snapshot,
        MICROS_DIAGNOSTIC_SNAPSHOT_SIZE, 0, MICROS_SYSCALL_ABI_TTY_CONTROL
    );
}

micros_runtime_result_t micros_tty_control_diagnostic_read(uint32_t previous)
{
    return micros_runtime_raw_syscall(
        MICROS_TTY_CONTROL_DIAGNOSTIC_READ, MICROS_TTY_CONTROL_VERSION,
        previous, 0, 0, 0, 0, MICROS_SYSCALL_ABI_TTY_CONTROL
    );
}
