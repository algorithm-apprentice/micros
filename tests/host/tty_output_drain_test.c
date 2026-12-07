#include "tests/qemu/tty_output_drain.h"

#include <stdio.h>
#include <string.h>

#include "micros/runtime.h"
#include "servers/tty/tty_diagnostic.h"

bool micros_tty_output_drain_test_run(void);

static struct micros_tty_service_state service;
static struct micros_tty_uart_state uart;
static struct micros_tty_diagnostic diagnostic;
static struct micros_ipc_message last_reply;
static size_t replies;
static size_t notices;
static uint8_t cause;
static bool ready;
static micros_runtime_result_t reply_status;

#define EXPECT(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return false; \
    } \
} while (false)

static uint8_t read_register(void *context, uint8_t offset)
{
    (void)context;
    if (offset == MICROS_TTY_UART_REGISTER_IIR_FCR) {
        uint8_t result = cause;
        cause = 1;
        return result;
    }
    return offset == MICROS_TTY_UART_REGISTER_LSR && ready ? 0x20 : 0;
}

static void write_register(void *context, uint8_t offset, uint8_t value)
{
    (void)context;
    (void)offset;
    (void)value;
}

static const struct micros_tty_uart_bus bus = {
    .read = read_register, .write = write_register,
};

micros_runtime_result_t micros_runtime_reply(uint64_t token, const struct micros_ipc_message *message)
{
    if (token != 55 || message == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    ++replies;
    last_reply = *message;
    return reply_status;
}

micros_runtime_result_t micros_runtime_notify(micros_endpoint_t endpoint, uint64_t events)
{
    if (endpoint != UINT32_C(0x9005) || events != MICROS_TTY_EVENT_WRITABLE) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    ++notices;
    return MICROS_SYSCALL_ABI_OK;
}

static int32_t response_result(void)
{
    const uint8_t *bytes = last_reply.payload + 8;
    return (int32_t)((uint32_t)bytes[0] | (uint32_t)bytes[1] << 8
                     | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24);
}

static struct micros_ipc_message request(void)
{
    struct micros_ipc_message message = {
        .type = MICROS_TTY_TEST_MESSAGE_DRAIN, .source = UINT32_C(0x9005), .reply_token = 55,
    };
    message.payload[0] = 1;
    message.payload[8] = 7;
    return message;
}

static bool initialize(void)
{
    replies = notices = 0;
    cause = 1;
    ready = false;
    reply_status = MICROS_SYSCALL_ABI_OK;
    memset(&diagnostic, 0, sizeof(diagnostic));
    diagnostic.initialized = true;
    return micros_tty_service_initialize(&service, UINT32_C(0x7003), UINT32_C(0x9005)) == MICROS_TTY_SERVICE_OK
        && micros_tty_service_commit_ownership(&service) == MICROS_TTY_SERVICE_OK
        && micros_tty_uart_initialize(&uart, &bus, &service.terminal) == MICROS_TTY_UART_OK;
}

static bool queue_empty_after_foreground_only(void)
{
    struct micros_tty_test_drain_state drain = {0};
    struct micros_tty_uart_output_effects output;
    struct micros_tty_uart_drain_effects effects;
    struct micros_ipc_message message = request();

    EXPECT(initialize());
    EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_HANDLED
           && response_result() == MICROS_TTY_RESULT_OK && !drain.armed);
    EXPECT(micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 'x', &output) == MICROS_TTY_UART_OK);
    EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_HANDLED
           && response_result() == MICROS_TTY_RESULT_BUSY && drain.armed);
    EXPECT(micros_tty_test_drain_progress(&drain, &service, &uart, &diagnostic) && notices == 0);
    cause = 2;
    ready = true;
    EXPECT(micros_tty_uart_drain(&uart, &bus, &service.terminal, &effects) == MICROS_TTY_UART_OK
           && uart.output_count == 0);
    EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_HANDLED
           && response_result() == MICROS_TTY_RESULT_BUSY && drain.armed && notices == 0);
    diagnostic.pending = true;
    EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_HANDLED
           && response_result() == MICROS_TTY_RESULT_BUSY);
    EXPECT(micros_tty_test_drain_progress(&drain, &service, &uart, &diagnostic) && notices == 0 && drain.armed);
    diagnostic.pending = false;
    EXPECT(micros_tty_test_drain_progress(&drain, &service, &uart, &diagnostic) && notices == 1 && !drain.armed);
    EXPECT(micros_tty_test_drain_progress(&drain, &service, &uart, &diagnostic) && notices == 1);
    EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_HANDLED
           && response_result() == MICROS_TTY_RESULT_OK);
    EXPECT(last_reply.type == MICROS_TTY_MESSAGE_RESULT && last_reply.payload[16] == 7
           && last_reply.payload[24] == 0 && last_reply.reply_token == 0);
    return true;
}

static bool bad_query_or_failed_reply_cannot_arm(void)
{
    struct micros_tty_test_drain_state drain = {0};
    struct micros_tty_uart_output_effects output;
    struct micros_ipc_message message;

    EXPECT(initialize());
    for (size_t fault = 0; fault < 4; ++fault) {
        message = request();
        if (fault == 0) message.payload[0] = 2;
        if (fault == 1) message.payload[47] = 1;
        if (fault == 2) message.payload[8] = 0;
        if (fault == 3) message.source = UINT32_C(0x8004);
        EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_HANDLED);
        EXPECT(response_result() == (fault == 0 ? MICROS_TTY_RESULT_BAD_VERSION
                                     : fault == 3 ? MICROS_TTY_RESULT_CALLER : MICROS_TTY_RESULT_MALFORMED));
        EXPECT(!drain.armed && notices == 0);
    }
    message = request();
    message.reply_token = 0;
    size_t before = replies;
    EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_ERROR
           && replies == before && !drain.armed);
    message = request();
    EXPECT(micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 'x', &output) == MICROS_TTY_UART_OK);
    reply_status = MICROS_SYSCALL_ABI_STATE;
    EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_ERROR
           && !drain.armed);
    message.type = MICROS_TTY_MESSAGE_SUBMIT_READ;
    EXPECT(micros_tty_test_drain_handle(&drain, &message, NULL, NULL, NULL) == MICROS_TTY_TEST_DRAIN_UNHANDLED);
    return true;
}

static bool unresolved_request_cannot_report_empty(void)
{
    struct micros_tty_test_drain_state drain = {0};
    struct micros_ipc_message message = request();

    for (unsigned slot = 0; slot < 5; ++slot) {
        EXPECT(initialize());
        if (slot == 0) service.owned = false;
        if (slot == 1) service.pending_read = (struct micros_tty_service_request){
            .active = true, .request_id = 21, .grant = 7, .count = 1,
        };
        if (slot == 2) service.pending_write = (struct micros_tty_service_write_request){true, 21, 7, 0, 1, 0};
        if (slot == 3) service.read_completion = (struct micros_tty_service_completion){
            .active = true, .result = MICROS_TTY_RESULT_OK, .request_id = 21, .transferred_count = 1,
        };
        if (slot == 4) service.write_completion = (struct micros_tty_service_completion){
            .active = true, .result = MICROS_TTY_RESULT_OK, .request_id = 21, .transferred_count = 1,
        };
        EXPECT(micros_tty_test_drain_handle(&drain, &message, &service, &uart, &diagnostic) == MICROS_TTY_TEST_DRAIN_HANDLED
               && response_result() == MICROS_TTY_RESULT_STATE && !drain.armed && notices == 0);
    }
    return true;
}

bool micros_tty_output_drain_test_run(void)
{
    return queue_empty_after_foreground_only() && bad_query_or_failed_reply_cannot_arm()
        && unresolved_request_cannot_report_empty();
}
