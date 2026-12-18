#include "micros/runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/memory.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/console_config.h"
#include "micros/tty.h"
#include "servers/tty/tty_control.h"
#include "servers/tty/tty_service_core.h"
#include "servers/tty/tty_uart.h"
#include "servers/tty/tty_uart_bus.h"
#include "servers/tty/tty_diagnostic.h"
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
#include "tests/qemu/diagnostic_history_tty.h"
#endif
#ifdef MICROS_TEST_TTY_OUTPUT_DRAIN
#include "tests/qemu/tty_output_drain.h"
#endif

#ifndef MICROS_TTY_CONFIGURED_VFS_SERVICE_ID
#define MICROS_TTY_CONFIGURED_VFS_SERVICE_ID UINT32_C(6)
#endif

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct micros_tty_service_state tty_service;
static struct micros_tty_uart_state tty_uart;
static struct micros_tty_hw_bus tty_hw_bus;
static struct micros_platform_console_config tty_console_config;
#ifdef MICROS_TEST_TTY_OUTPUT_DRAIN
static struct micros_tty_test_drain_state tty_test_drain;
#endif
/* Initialized data keeps page alignment inside the closed data/BSS layout. */
static struct micros_tty_diagnostic tty_diagnostic = {
    .snapshot = {MICROS_DIAGNOSTIC_VERSION},
};
static volatile uint64_t tty_service_data =
    UINT64_C(0x5454595345525643);

static void tty_service_clear_bytes(void *storage, size_t size)
{
    micros_runtime_memset(storage, 0, size);
}

static bool tty_service_bytes_are_zero(
    const uint8_t *bytes,
    size_t size
)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

static void tty_service_write_u32_le(
    uint8_t *bytes,
    uint32_t value
)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint32_t tty_service_read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
}

static bool validate_configuration(
    micros_endpoint_t *vfs_endpoint,
    bool *reincarnated_out
)
{
    size_t index;
    micros_endpoint_t selected = MICROS_ENDPOINT_NONE;
    uint64_t flags = micros_bootstrap_service_config.reserved[0];

    if (
        vfs_endpoint == NULL
        || micros_bootstrap_service_config.version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_TTY_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            < MICROS_TTY_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || micros_bootstrap_service_config.self_endpoint
            != micros_bootstrap_service_config
                .services[MICROS_TTY_SERVICE_ID - 1].endpoint
        || micros_bootstrap_service_config.launcher_endpoint
            != micros_bootstrap_service_config.services[0].endpoint
        || micros_bootstrap_service_config.manifest_view_address != 0
    ) {
        return false;
    }
    for (
        index = 0;
        index < micros_bootstrap_service_config.service_count;
        ++index
    ) {
        const volatile struct micros_bootstrap_service_endpoint *service =
            &micros_bootstrap_service_config.services[index];

        if (
            service->service_id != index + 1
            || service->endpoint == MICROS_ENDPOINT_NONE
            || service->endpoint == MICROS_ENDPOINT_ANY
        ) {
            return false;
        }
        if (
            service->service_id
                == MICROS_TTY_CONFIGURED_VFS_SERVICE_ID
        ) {
            selected = service->endpoint;
        }
    }
    if (
        (flags & ~MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U
        || micros_bootstrap_service_config.reserved[3] != 0U
        || !micros_console_config_unpack(
            micros_bootstrap_service_config.reserved[1],
            micros_bootstrap_service_config.reserved[2],
            &tty_console_config
        )
    ) {
        return false;
    }
    *vfs_endpoint = selected;
    if (reincarnated_out != NULL) {
        *reincarnated_out = (flags & MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U;
    }
    return true;
}

static bool send_ready(void)
{
    struct micros_ipc_message message;

    tty_service_clear_bytes(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    tty_service_write_u32_le(
        &message.payload[0],
        MICROS_BOOTSTRAP_MANIFEST_VERSION
    );
    tty_service_write_u32_le(
        &message.payload[4],
        micros_bootstrap_service_config.service_id
    );
    tty_service_write_u32_le(
        &message.payload[8],
        MICROS_BOOTSTRAP_MANIFEST_VERSION
    );
    tty_service_write_u32_le(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    if (
        micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    return (
        message.source
            == micros_bootstrap_service_config.launcher_endpoint
        && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && tty_service_read_u32_le(&message.payload[0])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && tty_service_read_u32_le(&message.payload[4])
            == micros_bootstrap_service_config.service_id
        && tty_service_read_u32_le(&message.payload[8])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && tty_service_read_u32_le(&message.payload[12]) == 0
        && tty_service_read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && tty_service_bytes_are_zero(
            &message.payload[20],
            sizeof(message.payload) - 20
        )
    );
}

static enum micros_tty_service_copy_result classify_copy_result(
    micros_runtime_result_t result
)
{
    switch (result) {
    case MICROS_SYSCALL_ABI_OK:
        return MICROS_TTY_SERVICE_COPY_OK;
    case MICROS_SYSCALL_ABI_ARGUMENT:
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_STATE:
    case MICROS_SYSCALL_ABI_MEMORY_FAULT:
    case MICROS_SYSCALL_ABI_STALE_GRANT:
    case MICROS_SYSCALL_ABI_RANGE:
        return MICROS_TTY_SERVICE_COPY_REJECTED;
    case MICROS_SYSCALL_ABI_DEADLOCK:
    case MICROS_SYSCALL_ABI_REPLY_TOKEN:
    case MICROS_SYSCALL_ABI_REPLY_TOKEN_EXHAUSTED:
    case MICROS_SYSCALL_ABI_ENDPOINT_CLOSING:
    case MICROS_SYSCALL_ABI_CAPACITY:
    default:
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
}

static enum micros_tty_service_copy_result service_copy(
    void *context,
    enum micros_tty_service_copy_direction direction,
    micros_endpoint_t vfs_endpoint,
    micros_grant_t grant,
    uint64_t grant_offset,
    uint8_t *local,
    size_t length
)
{
    micros_runtime_result_t result;

    (void)context;
    if (
        grant_offset > SIZE_MAX
        || (
            length != 0
            && local == NULL
        )
    ) {
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
    if (direction == MICROS_TTY_SERVICE_COPY_FROM_VFS) {
        result = micros_runtime_grant_copy_from(
            vfs_endpoint,
            grant,
            (size_t)grant_offset,
            (uintptr_t)local,
            length
        );
    } else if (direction == MICROS_TTY_SERVICE_COPY_TO_VFS) {
        result = micros_runtime_grant_copy_to(
            vfs_endpoint,
            grant,
            (size_t)grant_offset,
            (uintptr_t)local,
            length
        );
    } else {
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
    return classify_copy_result(result);
}

static bool notify_vfs(uint64_t events)
{
    return (
        events == 0
        || (
            tty_service.vfs_endpoint != MICROS_ENDPOINT_NONE
            && (
                events
                & ~(
                    MICROS_TTY_EVENT_COMPLETION
                    | MICROS_TTY_EVENT_WRITABLE
                    | MICROS_TTY_EVENT_SIGNAL_MASK
                    | MICROS_TTY_EVENT_REINCARNATED
                )
            ) == 0
            && micros_runtime_notify(
                tty_service.vfs_endpoint,
                events
            ) == MICROS_SYSCALL_ABI_OK
        )
    );
}

static bool handle_irq(
    const struct micros_tty_uart_bus *bus,
    const struct micros_tty_service_io *io
)
{
    struct micros_tty_uart_drain_effects drain_effects;
    uint64_t events = 0;
    uint64_t completion_event;
    bool input_event = false;

    if (
        micros_tty_uart_drain(
            &tty_uart,
            bus,
            &tty_service.terminal,
            &drain_effects
        ) != MICROS_TTY_UART_OK
    ) {
        return false;
    }
    if (micros_tty_control_irq_complete() != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    if (
        micros_tty_record_receive_status(
            &tty_service.terminal,
            drain_effects.receive_errors,
            drain_effects.raw_drops
        ) != MICROS_TTY_CORE_OK
    ) {
        return false;
    }
    for (;;) {
        const uint8_t *bytes;
        size_t count;
        size_t index;

        if (micros_tty_uart_input_span(&tty_uart, &bytes, &count) != MICROS_TTY_UART_OK) {
            return false;
        }
        if (count == 0) {
            break;
        }
        input_event = true;
        for (index = 0; index < count; ++index) {
            if (micros_tty_service_receive_byte(&tty_service, io, bytes[index],
                                               drain_effects.input_arrival, &completion_event)
                != MICROS_TTY_SERVICE_OK) {
                return false;
            }
            events |= completion_event;
        }
        if (micros_tty_uart_consume_input(&tty_uart, bus, count) != MICROS_TTY_UART_OK) {
            return false;
        }
    }
    if (input_event || drain_effects.output_event) {
        if (micros_tty_service_complete_write(&tty_service, io, &completion_event) != MICROS_TTY_SERVICE_OK) {
            return false;
        }
        events |= completion_event;
    }
    if (
        micros_tty_service_complete_read(
            &tty_service,
            io,
            &completion_event
        ) != MICROS_TTY_SERVICE_OK
    ) {
        return false;
    }
    events |= completion_event;
    return (
        notify_vfs(events)
        && micros_tty_uart_validate_metadata(
            &tty_uart,
            &tty_service.terminal
        ) == MICROS_TTY_UART_OK
        && micros_tty_service_validate_metadata(&tty_service)
            == MICROS_TTY_SERVICE_OK
    );
}

static bool handle_call(
    const struct micros_tty_service_io *io,
    const struct micros_ipc_message *message
)
{
    struct micros_tty_service_reply_action action;
    uint64_t notification;

#ifdef MICROS_TEST_TTY_OUTPUT_DRAIN
    enum micros_tty_test_drain_result result = micros_tty_test_drain_handle(
        &tty_test_drain, message, &tty_service, &tty_uart, &tty_diagnostic
    );
    if (result != MICROS_TTY_TEST_DRAIN_UNHANDLED) {
        return result == MICROS_TTY_TEST_DRAIN_HANDLED;
    }
#endif
    if (
        message->source == tty_service.vfs_endpoint
        && message->type == MICROS_TTY_MESSAGE_INJECT_FAULT
        && message->reply_token != 0U
        && tty_service_read_u32_le(&message->payload[0]) == MICROS_TTY_PROTOCOL_VERSION
        && tty_service_bytes_are_zero(&message->payload[4], 44)
    ) {
        /* Controlled root-only hardware Sv39 store page fault for RS self-healing test. */
#if defined(__riscv)
        uintptr_t fault_va = 0U;
        uint32_t fault_val = UINT32_C(0xdeadc0de);

        __asm__ volatile("sw %0, 0(%1)" :: "r"(fault_val), "r"(fault_va) : "memory");
#endif
        __builtin_trap();
    }
    if (
        micros_tty_service_handle_call(
            &tty_service,
            message,
            io,
            &action
        ) != MICROS_TTY_SERVICE_OK
        || micros_runtime_reply(
            action.reply_token,
            &action.message
        ) != MICROS_SYSCALL_ABI_OK
        || micros_tty_service_commit_reply(
            &tty_service,
            &action,
            &notification
        ) != MICROS_TTY_SERVICE_OK
    ) {
        return false;
    }
    return notify_vfs(notification);
}

#ifdef MICROS_BUILD_TTY_SERVICE_TEST
struct tty_service_deferred_write {
    const struct micros_tty_uart_bus *source;
    bool active;
    bool invalid;
    uint8_t offset;
    uint8_t value;
};

void micros_tty_service_test_enable_and_wait(
    uintptr_t base,
    uint8_t offset,
    uint8_t value
);

static uint8_t read_deferred_uart(
    void *context,
    uint8_t offset
)
{
    struct tty_service_deferred_write *write = context;

    if (write == NULL || write->source == NULL) {
        if (write != NULL) {
            write->invalid = true;
        }
        return 0;
    }
    uint8_t value = write->source->read(
        write->source->context,
        offset
    );

    return offset == MICROS_TTY_UART_REGISTER_LSR ? value & (uint8_t)~UINT8_C(0x20) : value;
}

static void defer_uart_write(
    void *context,
    uint8_t offset,
    uint8_t value
)
{
    struct tty_service_deferred_write *write = context;

    if (write == NULL || write->active) {
        if (write != NULL) {
            write->invalid = true;
        }
        return;
    }
    write->active = true;
    write->offset = offset;
    write->value = value;
}

static bool prepare_ready_interrupt_race(
    const struct micros_tty_uart_bus *bus
)
{
    struct tty_service_deferred_write write = {
        .source = bus,
    };
    struct micros_tty_uart_bus deferred_bus = {
        .read = read_deferred_uart,
        .write = defer_uart_write,
        .context = &write,
    };
    const struct micros_tty_service_io io = {
        .copy = service_copy, .uart = &tty_uart, .bus = &deferred_bus,
    };
    uint64_t staged_count;
    uint64_t notification;

    if (
        micros_tty_service_receive_byte(&tty_service, &io, 'x', 0, &notification) != MICROS_TTY_SERVICE_OK
        || micros_tty_service_receive_byte(&tty_service, &io, UINT8_C(0x7f), 0, &notification) != MICROS_TTY_SERVICE_OK
        || micros_tty_service_receive_byte(&tty_service, &io, '\r', 0, &notification) != MICROS_TTY_SERVICE_OK
        || notification != 0
        || micros_tty_read_stage(
            &tty_service.terminal,
            UINT64_C(1),
            false,
            &staged_count
        ) != MICROS_TTY_CORE_OK
        || staged_count != 1
        || tty_service.terminal.read_staging[0] != (uint8_t)'\n'
        || micros_tty_read_commit(&tty_service.terminal)
            != MICROS_TTY_CORE_OK
    ) {
        return false;
    }
    if (
        !write.active
        || write.invalid
        || micros_tty_service_validate(&tty_service)
            != MICROS_TTY_SERVICE_OK
    ) {
        return false;
    }
    micros_tty_service_test_enable_and_wait(
        tty_hw_bus.base,
        write.offset,
        write.value
    );
    return (
        micros_tty_uart_validate(
            &tty_uart,
            &tty_service.terminal
        ) == MICROS_TTY_UART_OK
        && micros_tty_service_validate(&tty_service)
            == MICROS_TTY_SERVICE_OK
    );
}
#endif

void micros_service_main(void)
{
    micros_endpoint_t vfs_endpoint;
    struct micros_tty_uart_bus bus = {
        .read = micros_tty_hw_bus_read,
        .write = micros_tty_hw_bus_write,
        .clock_read = micros_tty_control_clock_read,
        .context = &tty_hw_bus,
    };
    const struct micros_tty_service_io io = {
        .copy = service_copy,
        .clock_read = micros_tty_control_clock_read,
        .context = NULL,
        .uart = &tty_uart,
        .bus = &bus,
    };
    struct micros_ipc_message message;
    bool reincarnated = false;

    if (
        tty_service_data != UINT64_C(0x5454595345525643)
        || !validate_configuration(&vfs_endpoint, &reincarnated)
    ) {
        __builtin_trap();
    }
    micros_tty_hw_bus_init(
        &tty_hw_bus,
        tty_console_config.uart_kind,
        (uintptr_t)(MICROS_TTY_UART_VIRTUAL_BASE + tty_console_config.page_offset),
        tty_console_config.reg_shift,
        tty_console_config.reg_io_width,
        NULL
    );
    micros_tty_control_configure(
        tty_console_config.physical_base,
        tty_console_config.mapped_length,
        tty_console_config.irq_source
    );
    if (
        micros_tty_service_initialize(
            &tty_service,
            micros_bootstrap_service_config.self_endpoint,
            vfs_endpoint
        ) != MICROS_TTY_SERVICE_OK
        || micros_tty_uart_initialize(
            &tty_uart,
            &bus,
            &tty_service.terminal
        ) != MICROS_TTY_UART_OK
        || micros_tty_control_commit(
            micros_bootstrap_service_config.self_endpoint
        ) != MICROS_SYSCALL_ABI_OK
        || micros_tty_service_commit_ownership(&tty_service)
            != MICROS_TTY_SERVICE_OK
        || !micros_tty_diagnostic_initialize(
            &tty_diagnostic, micros_bootstrap_service_config.self_endpoint
        )
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
        || !prepare_ready_interrupt_race(&bus)
#endif
        || (!reincarnated && !send_ready())
    ) {
        __builtin_trap();
    }
    if (reincarnated) {
        (void)notify_vfs(MICROS_TTY_EVENT_REINCARNATED);
    }

#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    uint64_t initial_events;

    tty_service_clear_bytes(&message, sizeof(message));
    if (
        micros_runtime_receive(MICROS_ENDPOINT_ANY, &message) != MICROS_SYSCALL_ABI_OK
        || !micros_tty_diagnostic_notification(&message, &initial_events)
        || initial_events != (MICROS_KERNEL_EVENT_TTY_IRQ | MICROS_KERNEL_EVENT_DIAGNOSTIC)
        || !handle_irq(&bus, &io)
    ) {
        __builtin_trap();
    }
    while (true) {
        enum micros_diagnostic_test_transfer_result transfer = micros_diagnostic_test_tty_transfer(&tty_diagnostic);

        if (transfer == MICROS_DIAGNOSTIC_TEST_TRANSFER_COMPLETE) {
            break;
        }
        tty_service_clear_bytes(&message, sizeof(message));
        if (
            transfer != MICROS_DIAGNOSTIC_TEST_TRANSFER_DEFERRED
            || micros_runtime_receive(MICROS_ENDPOINT_ANY, &message) != MICROS_SYSCALL_ABI_OK
            || !micros_tty_diagnostic_notification(&message, &initial_events)
            || initial_events != MICROS_KERNEL_EVENT_TTY_IRQ
            || !handle_irq(&bus, &io)
        ) {
            __builtin_trap();
        }
    }
#endif

    for (;;) {
        uint64_t diagnostic_events = 0;
        tty_service_clear_bytes(&message, sizeof(message));
        if (
            micros_runtime_receive(
                MICROS_ENDPOINT_ANY,
                &message
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            __builtin_trap();
        }
        if (message.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            if (
                !micros_tty_diagnostic_notification(&message, &diagnostic_events)
                || (
                    (diagnostic_events & MICROS_KERNEL_EVENT_TTY_IRQ) != 0
                    && !handle_irq(&bus, &io)
                )
            ) {
                __builtin_trap();
            }
        } else if (!handle_call(&io, &message)) {
            __builtin_trap();
        }
        if (
            !micros_tty_diagnostic_progress(
                &tty_diagnostic, &tty_service, &io,
                (diagnostic_events & MICROS_KERNEL_EVENT_DIAGNOSTIC) != 0
            )
        ) {
            __builtin_trap();
        }
#ifdef MICROS_TEST_TTY_OUTPUT_DRAIN
        if (!micros_tty_test_drain_progress(&tty_test_drain, &tty_service, &tty_uart, &tty_diagnostic)) {
            __builtin_trap();
        }
#endif
    }
}
