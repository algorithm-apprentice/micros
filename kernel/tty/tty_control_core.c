#include "kernel/tty/tty_control_core.h"

#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/memory.h"
#include "micros/platform_info.h"

enum micros_syscall_abi_result micros_tty_control_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_tty_control_request *request
)
{
    struct micros_tty_control_request candidate;

    if (
        arguments == NULL
        || request == NULL
        || arguments->a7 != MICROS_SYSCALL_ABI_TTY_CONTROL
        || arguments->a0 > UINT32_MAX
        || arguments->a1 > UINT32_MAX
        || arguments->a2 > UINT32_MAX
        || arguments->a3 > UINT32_MAX
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    (void)micros_runtime_memset(&candidate, 0, sizeof(candidate));
    candidate.command = (uint32_t)arguments->a0;
    candidate.version = (uint32_t)arguments->a1;
    switch (candidate.command) {
    case MICROS_TTY_CONTROL_COMMIT:
        candidate.service_id = (uint32_t)arguments->a2;
        candidate.endpoint = (micros_endpoint_t)arguments->a3;
        candidate.virtual_base = arguments->a4;
        candidate.physical_base = arguments->a5;
        candidate.mapped_length = (uint32_t)arguments->a6;
        candidate.irq_source = (uint32_t)(arguments->a6 >> 32);
        break;
    case MICROS_TTY_CONTROL_IRQ_COMPLETE:
        if (arguments->a3 != 0U || arguments->a4 != 0U
            || arguments->a5 != 0U || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.irq_source = (uint32_t)arguments->a2;
        break;
    case MICROS_TTY_CONTROL_DIAGNOSTIC_REGISTER:
        if (arguments->a5 > UINT32_MAX || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.service_id = (uint32_t)arguments->a2;
        candidate.endpoint = (micros_endpoint_t)arguments->a3;
        candidate.virtual_base = arguments->a4;
        candidate.mapped_length = (uint32_t)arguments->a5;
        break;
    case MICROS_TTY_CONTROL_DIAGNOSTIC_READ:
        if (arguments->a3 != 0U || arguments->a4 != 0U
            || arguments->a5 != 0U || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.diagnostic_cursor = (uint32_t)arguments->a2;
        break;
    case MICROS_TTY_CONTROL_CLOCK_READ:
        if (candidate.version != MICROS_TTY_CONTROL_VERSION
            || arguments->a2 != 0U || arguments->a3 != 0U
            || arguments->a4 != 0U || arguments->a5 != 0U || arguments->a6 != 0U) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        break;
    default:
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    (void)micros_runtime_memcpy(request, &candidate, sizeof(*request));
    return MICROS_SYSCALL_ABI_OK;
}

bool micros_tty_control_commit_tuple_matches(
    const struct micros_tty_control_request *request,
    uint32_t service_id,
    micros_endpoint_t endpoint
)
{
    return (
        request->command == MICROS_TTY_CONTROL_COMMIT
        && request->version == MICROS_TTY_CONTROL_VERSION
        && request->service_id == service_id
        && request->endpoint == endpoint
        && request->virtual_base == MICROS_TTY_UART_VIRTUAL_BASE
        && request->physical_base == micros_platform_uart_physical_base()
        && request->mapped_length == micros_platform_uart_mapped_length()
        && request->irq_source == micros_platform_uart_irq_source()
    );
}

bool micros_tty_control_complete_tuple_matches(
    const struct micros_tty_control_request *request
)
{
    return (
        request->command == MICROS_TTY_CONTROL_IRQ_COMPLETE
        && request->version == MICROS_TTY_CONTROL_VERSION
        && request->service_id == 0U
        && request->endpoint == 0U
        && request->virtual_base == 0U
        && request->physical_base == 0U
        && request->mapped_length == 0U
        && request->irq_source == micros_platform_uart_irq_source()
    );
}
