#include "servers/tty/tty_uart.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    BUS_CAPACITY = 64,
};

struct bus_read {
    uint8_t offset;
    uint8_t value;
};

struct bus_write {
    uint8_t offset;
    uint8_t value;
};

struct bus_fixture {
    struct bus_read reads[BUS_CAPACITY];
    size_t read_count;
    size_t read_cursor;
    struct bus_write writes[BUS_CAPACITY];
    size_t write_count;
    unsigned int clock_calls;
    size_t clock_read_cursor;
    bool failed;
};

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static uint8_t read_register(void *context, uint8_t offset)
{
    struct bus_fixture *fixture = context;

    if (
        fixture == NULL
        || fixture->read_cursor >= fixture->read_count
        || fixture->reads[fixture->read_cursor].offset != offset
    ) {
        if (fixture != NULL) {
            fixture->failed = true;
        }
        return 0xff;
    }
    return fixture->reads[fixture->read_cursor++].value;
}

static void write_register(
    void *context,
    uint8_t offset,
    uint8_t value
)
{
    struct bus_fixture *fixture = context;

    if (fixture == NULL || fixture->write_count >= BUS_CAPACITY) {
        if (fixture != NULL) {
            fixture->failed = true;
        }
        return;
    }
    fixture->writes[fixture->write_count++] =
        (struct bus_write){
            .offset = offset,
            .value = value,
        };
}

static uint64_t read_clock(void *context)
{
    struct bus_fixture *fixture = context;

    ++fixture->clock_calls;
    fixture->clock_read_cursor = fixture->read_cursor;
    return UINT64_C(42);
}

static struct micros_tty_uart_bus fixture_bus(
    struct bus_fixture *fixture
)
{
    return (struct micros_tty_uart_bus){
        .read = read_register,
        .write = write_register,
        .clock_read = read_clock,
        .context = fixture,
    };
}

static bool initialize_uart(
    struct micros_tty_state *terminal,
    struct micros_tty_uart_state *uart,
    struct bus_fixture *fixture
)
{
    struct micros_tty_uart_bus bus = fixture_bus(fixture);

    fixture->reads[fixture->read_count++] =
        (struct bus_read){2, 0x01};
    return (
        micros_tty_state_initialize(terminal)
            == MICROS_TTY_CORE_OK
        && micros_tty_uart_initialize(uart, &bus, terminal)
            == MICROS_TTY_UART_OK
        && !fixture->failed
        && fixture->write_count == 8
        && fixture->writes[0].offset
            == MICROS_TTY_UART_REGISTER_IER_DLM
        && fixture->writes[0].value == 0
        && fixture->writes[1].offset
            == MICROS_TTY_UART_REGISTER_LCR
        && fixture->writes[1].value == 0x80
        && fixture->writes[2].offset
            == MICROS_TTY_UART_REGISTER_RBR_THR_DLL
        && fixture->writes[2].value == 2
        && fixture->writes[3].offset
            == MICROS_TTY_UART_REGISTER_IER_DLM
        && fixture->writes[3].value == 0
        && fixture->writes[4].offset
            == MICROS_TTY_UART_REGISTER_LCR
        && fixture->writes[4].value == 0x03
        && fixture->writes[5].offset
            == MICROS_TTY_UART_REGISTER_IIR_FCR
        && fixture->writes[5].value == 0x07
        && fixture->writes[6].offset
            == MICROS_TTY_UART_REGISTER_MCR
        && fixture->writes[6].value == 0x03
        && fixture->writes[7].offset
            == MICROS_TTY_UART_REGISTER_IER_DLM
        && fixture->writes[7].value == 0x05
        && fixture->read_cursor == fixture->read_count
    );
}

static bool queue_output(
    struct micros_tty_uart_state *uart,
    struct bus_fixture *fixture,
    const uint8_t *bytes,
    size_t count
)
{
    struct micros_tty_uart_bus bus = fixture_bus(fixture);
    struct micros_tty_uart_output_effects effects;
    uint8_t *span;
    size_t available;

    EXPECT_TRUE(
        micros_tty_uart_output_span(uart, &span, &available) == MICROS_TTY_UART_OK
        && count <= available
    );
    memcpy(span, bytes, count);
    fixture->reads[fixture->read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(
        micros_tty_uart_commit_output(uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, count, &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == count && !fixture->failed
    );
    return true;
}

static bool test_initialization_drains_stale_line_status(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);

    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x06};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x03};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){0, 'z'};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x01};
    EXPECT_TRUE(
        micros_tty_state_initialize(&terminal)
            == MICROS_TTY_CORE_OK
        && micros_tty_uart_initialize(
            &uart,
            &bus,
            &terminal
        ) == MICROS_TTY_UART_OK
        && !fixture.failed
        && fixture.read_cursor == fixture.read_count
        && fixture.write_count == 8
        && terminal.receive_error_count == 0
        && terminal.ldisc.input_count == 0
    );
    return true;
}

static bool test_initialization_discards_stale_receive(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);

    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x04};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x01};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){0, 'a'};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x00};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x01};
    EXPECT_TRUE(
        micros_tty_state_initialize(&terminal)
            == MICROS_TTY_CORE_OK
        && micros_tty_uart_initialize(
            &uart,
            &bus,
            &terminal
        ) == MICROS_TTY_UART_OK
        && !fixture.failed
        && fixture.read_cursor == fixture.read_count
        && fixture.write_count == 8
        && terminal.receive_error_count == 0
        && terminal.ldisc.input_count == 0
        && !micros_tty_uart_output_pending(&uart)
    );
    return true;
}

static bool test_receive_and_echo_drain(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects effects;
    struct micros_tty_effects foreground;
    struct micros_tty_uart_output_effects output_effects;
    const uint8_t *input;
    size_t count;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    terminal.ldisc.termios.c_lflag &= ~MICROS_TERMIOS_ICANON;
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x04};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x01};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){0, 'x'};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x00};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){6, 0x00};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &effects) == MICROS_TTY_UART_OK
        && !fixture.failed
        && fixture.read_cursor == fixture.read_count
        && fixture.write_count == 0
        && terminal.ldisc.input_count == 0
        && micros_tty_uart_input_span(&uart, &input, &count) == MICROS_TTY_UART_OK
        && effects.input_arrival == 42 && fixture.clock_calls == 1 && fixture.clock_read_cursor == 3
        && count == 1
        && input[0] == 'x'
    );
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(
        micros_tty_receive_byte(&terminal, input[0], &foreground) == MICROS_TTY_CORE_OK
        && foreground.echo_count == 1 && foreground.echo[0] == 'x'
        && micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, foreground.echo[0], &output_effects) == MICROS_TTY_UART_OK
        && micros_tty_uart_consume_input(&uart, &bus, count) == MICROS_TTY_UART_OK
    );
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x02};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x20};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){6, 0x00};
    EXPECT_TRUE(
        micros_tty_uart_drain(
            &uart,
            &bus,
            &terminal,
            &effects
        ) == MICROS_TTY_UART_OK
        && effects.output_event
        && !fixture.failed
        && fixture.read_cursor == fixture.read_count
        && fixture.write_count == 3
        && fixture.writes[0].offset == 1
        && fixture.writes[0].value == 0x07
        && fixture.writes[1].offset == 0
        && fixture.writes[1].value == 'x'
        && fixture.writes[2].offset == 1
        && fixture.writes[2].value == 0x05
        && terminal.ldisc.input_count == 1
        && terminal.ldisc.input[terminal.ldisc.input_head].byte == 'x'
        && !micros_tty_uart_output_pending(&uart)
    );
    return true;
}

static bool test_receive_error_byte_is_retained(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects effects;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x06};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x03};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){0, 'z'};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x00};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){6, 0x00};
    EXPECT_TRUE(
        micros_tty_uart_drain(
            &uart,
            &bus,
            &terminal,
            &effects
        ) == MICROS_TTY_UART_OK
        && !fixture.failed
        && fixture.read_cursor == fixture.read_count
        && effects.receive_errors == 1
        && effects.raw_drops == 0
        && terminal.receive_error_count == 0
        && terminal.ldisc.input_count == 0
        && uart.raw_count == 1
        && uart.raw_input[uart.raw_tail] == 'z'
        && fixture.write_count == 0
    );
    return true;
}

static bool test_receive_timeout_drains_all_bytes(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects effects;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x0c};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x01};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){0, 'a'};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x01};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){0, 'b'};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x00};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){6, 0x00};
    EXPECT_TRUE(
        micros_tty_uart_drain(
            &uart,
            &bus,
            &terminal,
            &effects
        ) == MICROS_TTY_UART_OK
        && !effects.output_event
        && !fixture.failed
        && fixture.read_cursor == fixture.read_count
        && fixture.write_count == 0
        && terminal.ldisc.input_count == 0
        && uart.output_count == 0
        && uart.interrupt_enable == 5
        && uart.raw_count == 2
        && memcmp(uart.raw_input, "ab", 2) == 0
    );
    return true;
}

static bool test_modem_status_is_acknowledged(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects effects;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x00};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x00};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){6, 0x90};
    EXPECT_TRUE(
        micros_tty_uart_drain(
            &uart,
            &bus,
            &terminal,
            &effects
        ) == MICROS_TTY_UART_OK
        && !effects.output_event
        && !fixture.failed
        && fixture.read_cursor == fixture.read_count
        && fixture.write_count == 0
    );
    return true;
}

static bool test_write_drain_reports_output_event(void)
{
    static const uint8_t bytes[] = {'a', '\n'};
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects drain_effects;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    EXPECT_TRUE(queue_output(&uart, &fixture, bytes, sizeof(bytes)));
    for (size_t index = 0; index < 3; ++index) {
        fixture.reads[fixture.read_count++] = (struct bus_read){2, 2};
        fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
        fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
        EXPECT_TRUE(
            micros_tty_uart_drain(&uart, &bus, &terminal, &drain_effects) == MICROS_TTY_UART_OK
            && drain_effects.output_event == (index == 2)
        );
    }
    EXPECT_TRUE(
        fixture.write_count == 5
        && fixture.writes[0].offset == 1
        && fixture.writes[0].value == 0x07
        && fixture.writes[1].offset == 0
        && fixture.writes[1].value == 'a'
        && fixture.writes[2].offset == 0
        && fixture.writes[2].value == '\r'
        && fixture.writes[3].offset == 0
        && fixture.writes[3].value == '\n'
        && fixture.writes[4].offset == 1
        && fixture.writes[4].value == 0x05
        && uart.output_count == 0
        && !fixture.failed && fixture.read_cursor == fixture.read_count
    );
    return true;
}

static bool test_transmit_stops_after_one_byte(void)
{
    uint8_t bytes[MICROS_TTY_UART_FIFO_CAPACITY + 1];
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects drain_effects;
    size_t index;

    for (index = 0; index < sizeof(bytes); ++index) {
        bytes[index] = (uint8_t)('a' + index);
    }
    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    EXPECT_TRUE(queue_output(&uart, &fixture, bytes, sizeof(bytes)));
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] =
        (struct bus_read){2, 0x02};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){5, 0x20};
    fixture.reads[fixture.read_count++] =
        (struct bus_read){6, 0x00};
    EXPECT_TRUE(
        micros_tty_uart_drain(
            &uart,
            &bus,
            &terminal,
            &drain_effects
        ) == MICROS_TTY_UART_OK
        && !drain_effects.output_event
        && fixture.write_count == 1
        && uart.output_tail == 1
        && uart.output_count == MICROS_TTY_UART_FIFO_CAPACITY
        && uart.interrupt_enable == 7
        && fixture.writes[0].offset == 0
        && fixture.writes[0].value == bytes[0]
        && !fixture.failed && fixture.read_cursor == fixture.read_count
    );
    return true;
}

static bool test_queued_crlf_precedes_later_echo(void)
{
    uint8_t bytes[MICROS_TTY_UART_FIFO_CAPACITY];
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects drain_effects;
    struct micros_tty_uart_output_effects effects;
    size_t index;

    for (index = 0; index + 1 < sizeof(bytes); ++index) {
        bytes[index] = (uint8_t)('a' + index);
    }
    bytes[sizeof(bytes) - 1] = '\n';
    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    EXPECT_TRUE(queue_output(&uart, &fixture, bytes, sizeof(bytes)));
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 'x', &effects) == MICROS_TTY_UART_OK);
    fixture.write_count = 0;
    for (index = 0; index < sizeof(bytes) + 2; ++index) {
        uint8_t expected = index < sizeof(bytes) - 1 ? bytes[index]
            : index == sizeof(bytes) - 1 ? '\r' : index == sizeof(bytes) ? '\n' : 'x';

        fixture.reads[fixture.read_count++] = (struct bus_read){2, 2};
        fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
        fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
        EXPECT_TRUE(
            micros_tty_uart_drain(&uart, &bus, &terminal, &drain_effects) == MICROS_TTY_UART_OK
            && fixture.writes[index].offset == 0 && fixture.writes[index].value == expected
            && drain_effects.output_event == (index + 1 == sizeof(bytes) + 2)
        );
    }
    EXPECT_TRUE(
        fixture.write_count == sizeof(bytes) + 3
        && fixture.writes[sizeof(bytes) + 2].offset == 1
        && fixture.writes[sizeof(bytes) + 2].value == 5
        && !micros_tty_uart_output_pending(&uart)
        && !fixture.failed && fixture.read_cursor == fixture.read_count
    );
    return true;
}

static bool test_corrupt_uart_state_has_no_mmio_effect(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_output_effects effects = {17, 19, 23};
    uint8_t *span = terminal.read_staging;
    size_t count = SIZE_MAX;

    EXPECT_TRUE(
        initialize_uart(&terminal, &uart, &fixture)
    );
    fixture.write_count = 0;
    uart.initialization_magic = 0;
    EXPECT_TRUE(
        micros_tty_uart_output_span(&uart, &span, &count) == MICROS_TTY_UART_ERROR_INVARIANT
        && span == terminal.read_staging && count == SIZE_MAX
        && micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 'q', &effects) == MICROS_TTY_UART_ERROR_INVARIANT
        && micros_tty_uart_commit_output(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 1, &effects) == MICROS_TTY_UART_ERROR_INVARIANT
        && effects.consumed_source == 17 && effects.produced_bytes == 19 && effects.receive_errors == 23
        && fixture.write_count == 0 && !fixture.failed
    );
    return true;
}

struct receive_stream {
    size_t remaining;
    size_t delivered;
    size_t iir_reads;
    size_t modem_writes;
    uint8_t modem;
    bool failed;
};

static uint8_t stream_read(void *context, uint8_t offset)
{
    struct receive_stream *stream = context;

    switch (offset) {
    case MICROS_TTY_UART_REGISTER_IIR_FCR:
        ++stream->iir_reads;
        return stream->remaining == 0 ? 1 : 4;
    case MICROS_TTY_UART_REGISTER_LSR:
        return stream->remaining == 0 ? 0 : 1;
    case MICROS_TTY_UART_REGISTER_MSR:
        return 0;
    case MICROS_TTY_UART_REGISTER_RBR_THR_DLL:
        if (stream->remaining != 0) {
            --stream->remaining;
            return (uint8_t)stream->delivered++;
        }
        break;
    default:
        break;
    }
    stream->failed = true;
    return 0;
}

static void stream_write(void *context, uint8_t offset, uint8_t value)
{
    struct receive_stream *stream = context;

    if (offset == MICROS_TTY_UART_REGISTER_MCR) {
        stream->modem = value;
        ++stream->modem_writes;
    } else if (offset > MICROS_TTY_UART_REGISTER_LCR) {
        stream->failed = true;
    }
}

static bool test_raw_ring_watermarks_wrap_and_overflow(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct receive_stream stream = {0};
    struct micros_tty_uart_bus bus = {.read = stream_read, .write = stream_write, .context = &stream};
    struct micros_tty_uart_drain_effects effects;
    const uint8_t *bytes;
    size_t count;
    size_t consumed = 0;

    memset(&uart, 0xa5, sizeof(uart));
    EXPECT_TRUE(
        micros_tty_state_initialize(&terminal) == MICROS_TTY_CORE_OK
        && micros_tty_uart_initialize(&uart, &bus, &terminal) == MICROS_TTY_UART_OK
        && uart.raw_input[0] == 0xa5
        && micros_tty_uart_input_span(&uart, &bytes, &count) == MICROS_TTY_UART_OK
        && bytes == NULL && count == 0
    );
    stream.modem_writes = stream.iir_reads = 0;
    stream.remaining = 30719;
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &effects) == MICROS_TTY_UART_OK
        && uart.raw_count == 30719 && stream.modem == 3 && stream.modem_writes == 0
    );
    stream.remaining = 1;
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &effects) == MICROS_TTY_UART_OK
        && uart.raw_count == 30720 && stream.modem == 1 && stream.modem_writes == 1
        && uart.interrupt_enable == 5
        && micros_tty_uart_consume_input(&uart, &bus, 20480) == MICROS_TTY_UART_OK
        && uart.raw_count == 10240 && stream.modem == 1 && stream.modem_writes == 1
        && micros_tty_uart_consume_input(&uart, &bus, 1) == MICROS_TTY_UART_OK
        && uart.raw_count == 10239 && stream.modem == 3 && stream.modem_writes == 2
    );
    consumed = 20481;
    stream.remaining = 30724;
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &effects) == MICROS_TTY_UART_OK
        && stream.remaining == 0 && effects.raw_drops == 3 && effects.receive_errors == 0
        && uart.raw_count == 40960 && uart.raw_head == uart.raw_tail
        && stream.modem == 1 && stream.modem_writes == 3 && stream.iir_reads == 3
        && terminal.ldisc.input_count == 0 && terminal.input_drop_count == 0
        && micros_tty_record_receive_status(&terminal, effects.receive_errors, effects.raw_drops) == MICROS_TTY_CORE_OK
        && terminal.input_drop_count == 3
    );
    for (size_t span = 0; span < 2; ++span) {
        EXPECT_TRUE(
            micros_tty_uart_input_span(&uart, &bytes, &count) == MICROS_TTY_UART_OK
            && count == (span == 0 ? 20479 : 20481)
        );
        for (size_t index = 0; index < count; ++index) {
            EXPECT_TRUE(bytes[index] == (uint8_t)(consumed + index));
        }
        consumed += count;
        EXPECT_TRUE(micros_tty_uart_consume_input(&uart, &bus, count) == MICROS_TTY_UART_OK);
    }
    EXPECT_TRUE(
        !stream.failed && uart.raw_count == 0 && stream.modem == 3 && stream.modem_writes == 4
        && micros_tty_uart_validate(&uart, &terminal) == MICROS_TTY_UART_OK
        && micros_tty_uart_input_span(&uart, &bytes, &count) == MICROS_TTY_UART_OK
        && bytes == NULL && count == 0
    );
    return true;
}

static bool test_raw_metadata_failure_preserves_state_and_outputs(void)
{
    static struct micros_tty_uart_state uart;
    static struct micros_tty_uart_state snapshot;
    struct micros_tty_state terminal;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    const uint8_t *bytes;
    size_t count;
    uint8_t header[16];

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    uart.raw_head = 1;
    uart.raw_tail = MICROS_TTY_UART_RAW_INPUT_CAPACITY - 1;
    uart.raw_count = 2;
    snapshot = uart;
    fixture.write_count = 0;
    EXPECT_TRUE(
        micros_tty_uart_consume_input(&uart, &bus, 2) == MICROS_TTY_UART_ERROR_ARGUMENT
        && memcmp(&uart, &snapshot, sizeof(uart)) == 0
        && micros_tty_uart_consume_input(&uart, &bus, 0) == MICROS_TTY_UART_OK
        && memcmp(&uart, &snapshot, sizeof(uart)) == 0
        && fixture.write_count == 0 && !fixture.failed
    );
    for (size_t fault = 0; fault < 7; ++fault) {
        uart = snapshot;
        if (fault == 0) {
            ++uart.raw_head;
        } else if (fault == 1) {
            uart.raw_count = MICROS_TTY_UART_RAW_INPUT_CAPACITY + 1;
        } else if (fault == 2) {
            uart.raw_tail = MICROS_TTY_UART_RAW_INPUT_CAPACITY;
        } else if (fault == 3) {
            uart.modem_control = 1;
        } else if (fault == 4) {
            uart.interrupt_enable = 4;
        } else if (fault == 5) {
            uart.raw_head = uart.raw_count = 30720;
            uart.raw_tail = 0;
        } else {
            uart.modem_control = 2;
        }
        bytes = terminal.read_staging;
        count = SIZE_MAX;
        memcpy(header, &uart, sizeof(header));
        EXPECT_TRUE(
            micros_tty_uart_input_span(&uart, &bytes, &count) == MICROS_TTY_UART_ERROR_INVARIANT
            && bytes == terminal.read_staging && count == SIZE_MAX
            && micros_tty_uart_consume_input(&uart, &bus, 1) == MICROS_TTY_UART_ERROR_INVARIANT
            && memcmp(&uart, header, sizeof(header)) == 0
            && memcmp(uart.raw_input, snapshot.raw_input, sizeof(uart.raw_input)) == 0
            && fixture.write_count == 0 && !fixture.failed
        );
    }
    return true;
}

static bool test_raced_observation_and_line_status_transmit(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_drain_effects drained;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    for (size_t cause = 0; cause < 3; ++cause) {
        fixture.reads[fixture.read_count++] = (struct bus_read){2, cause == 0 ? 4 : cause == 1 ? 2 : 6};
        fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
        fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
        EXPECT_TRUE(
            micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_OK
            && !fixture.failed && fixture.read_cursor == fixture.read_count
            && fixture.write_count == 0 && drained.receive_errors == 0 && drained.raw_drops == 0
        );
    }
    EXPECT_TRUE(queue_output(&uart, &fixture, (const uint8_t *)"x", 1));
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] = (struct bus_read){2, 6};
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x23};
    fixture.reads[fixture.read_count++] = (struct bus_read){0, 'e'};
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_OK
        && !fixture.failed && fixture.read_cursor == fixture.read_count
        && drained.receive_errors == 1 && uart.raw_count == 1 && uart.raw_input[0] == 'e'
        && terminal.ldisc.input_count == 0 && terminal.receive_error_count == 0
        && fixture.write_count == 2 && fixture.writes[0].offset == 0 && fixture.writes[0].value == 'x'
        && uart.output_count == 0
    );
    fixture.reads[fixture.read_count++] = (struct bus_read){2, 8};
    drained = (struct micros_tty_uart_drain_effects){.output_event = true, .receive_errors = 5, .raw_drops = 6};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_ERROR_INVARIANT
        && !fixture.failed && fixture.read_cursor == fixture.read_count && fixture.write_count == 2
        && drained.output_event && drained.receive_errors == 5 && drained.raw_drops == 6
    );
    return true;
}

static bool test_output_prefix_stops_at_first_lf(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_output_effects effects;
    struct micros_tty_uart_drain_effects drained;
    uint8_t *span;
    size_t count;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    EXPECT_TRUE(
        micros_tty_uart_output_span(&uart, &span, &count) == MICROS_TTY_UART_OK
        && count == 40960
    );
    memcpy(span, "A\nB", 3);
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(
        micros_tty_uart_commit_output(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 3, &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == 2 && effects.produced_bytes == 3
        && effects.receive_errors == 0
        && uart.output_count == 3 && uart.output_head == 3
        && memcmp(uart.output, "A\r\n", 3) == 0
        && uart.interrupt_enable == 7
        && micros_tty_uart_output_span(&uart, &span, &count) == MICROS_TTY_UART_OK
        && count == 40957
    );
    span[0] = 'B';
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(micros_tty_uart_commit_output(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 1, &effects) == MICROS_TTY_UART_OK);
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(
        micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 'x', &effects) == MICROS_TTY_UART_OK
        && uart.output_count == 5 && memcmp(uart.output, "A\r\nBx", 5) == 0
    );
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] = (struct bus_read){2, 2};
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
    fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_OK
        && fixture.write_count == 1 && fixture.writes[0].offset == 0 && fixture.writes[0].value == 'A'
        && uart.output_count == 4 && !drained.output_event
        && !fixture.failed && fixture.read_cursor == fixture.read_count
    );
    return true;
}

static bool test_output_wrap_and_partial_echo(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_output_effects effects;
    uint8_t *span;
    size_t count;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    uart.output_head = uart.output_tail = 40959;
    EXPECT_TRUE(
        micros_tty_uart_output_span(&uart, &span, &count) == MICROS_TTY_UART_OK
        && count == 1
    );
    span[0] = '\n';
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(
        micros_tty_uart_commit_output(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 1, &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == 1 && effects.produced_bytes == 2
        && uart.output_head == 1 && uart.output_tail == 40959 && uart.output_count == 2
        && uart.output[40959] == '\r' && uart.output[0] == '\n'
    );
    uart.output_head = 40959;
    uart.output_tail = 0;
    uart.output_count = 40959;
    fixture.write_count = 0;
    EXPECT_TRUE(
        micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, '\n', &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == 0 && effects.produced_bytes == 0
        && uart.output_count == 40959 && fixture.write_count == 0
    );
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0};
    EXPECT_TRUE(
        micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, '\b', &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == 1 && uart.output_count == 40960
        && micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, ' ', &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == 0
        && micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, '\b', &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == 0
        && !fixture.failed && fixture.read_cursor == fixture.read_count
    );
    return true;
}

static bool test_start_sample_and_actual_input_refill_event(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_output_effects effects;
    struct micros_tty_uart_drain_effects drained;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 2};
    EXPECT_TRUE(
        micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 'a', &effects) == MICROS_TTY_UART_OK
        && effects.receive_errors == 1 && uart.output_count == 1 && uart.interrupt_enable == 7
        && fixture.write_count == 1 && fixture.writes[0].offset == 1 && fixture.writes[0].value == 7
    );
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
    EXPECT_TRUE(
        micros_tty_uart_echo(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 'b', &effects) == MICROS_TTY_UART_OK
        && effects.receive_errors == 0 && uart.output_count == 1
        && fixture.write_count == 2 && fixture.writes[1].offset == 0 && fixture.writes[1].value == 'a'
    );
    uart.output_tail = 0;
    uart.output_head = uart.output_count = 10241;
    uart.output[0] = 'p';
    fixture.reads[fixture.read_count++] = (struct bus_read){2, 2};
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
    fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_OK
        && uart.output_count == 10240 && !drained.output_event
    );
    uart.raw_head = uart.raw_count = 10240;
    uart.output[1] = 'q';
    fixture.reads[fixture.read_count++] = (struct bus_read){2, 2};
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
    fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_OK
        && uart.output_count == 10239 && drained.output_event
        && !fixture.failed && fixture.read_cursor == fixture.read_count
    );
    return true;
}

static bool test_output_flow_pause_and_resume(void)
{
    struct micros_tty_state terminal;
    struct micros_tty_uart_state uart;
    struct bus_fixture fixture = {0};
    struct micros_tty_uart_bus bus = fixture_bus(&fixture);
    struct micros_tty_uart_output_effects effects;
    struct micros_tty_uart_drain_effects drained;
    uint8_t *span;
    size_t count;

    EXPECT_TRUE(initialize_uart(&terminal, &uart, &fixture));
    fixture.write_count = 0;
    EXPECT_TRUE(
        micros_tty_uart_set_output_stopped(&uart, &bus, &terminal, true) == MICROS_TTY_UART_OK
        && uart.output_stopped && uart.interrupt_enable == 5 && fixture.write_count == 0
    );
    EXPECT_TRUE(micros_tty_uart_output_span(&uart, &span, &count) == MICROS_TTY_UART_OK && count >= 2);
    memcpy(span, "hi", 2);
    EXPECT_TRUE(
        micros_tty_uart_commit_output(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, 2, &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == 2 && effects.produced_bytes == 2
        && uart.output_count == 2 && uart.interrupt_enable == 5 && fixture.write_count == 0
    );
    /* Spurious TX-empty interrupt while stopped transmits nothing. */
    fixture.reads[fixture.read_count++] = (struct bus_read){2, 2};
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
    fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_OK
        && uart.output_count == 2 && fixture.write_count == 0
    );
    /* Resuming re-enables TX-empty IRQ and transmits the first byte immediately when LSR is ready. */
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
    EXPECT_TRUE(
        micros_tty_uart_set_output_stopped(&uart, &bus, &terminal, false) == MICROS_TTY_UART_OK
        && !uart.output_stopped && uart.output_count == 1 && uart.interrupt_enable == 7
        && fixture.write_count == 2
        && fixture.writes[0].offset == 1 && fixture.writes[0].value == 7
        && fixture.writes[1].offset == 0 && fixture.writes[1].value == 'h'
    );
    fixture.write_count = 0;
    fixture.reads[fixture.read_count++] = (struct bus_read){2, 2};
    fixture.reads[fixture.read_count++] = (struct bus_read){5, 0x20};
    fixture.reads[fixture.read_count++] = (struct bus_read){6, 0};
    EXPECT_TRUE(
        micros_tty_uart_drain(&uart, &bus, &terminal, &drained) == MICROS_TTY_UART_OK
        && uart.output_count == 0 && uart.interrupt_enable == 5 && drained.output_event
        && fixture.write_count == 2
        && fixture.writes[0].offset == 0 && fixture.writes[0].value == 'i'
        && fixture.writes[1].offset == 1 && fixture.writes[1].value == 5
        && !fixture.failed && fixture.read_cursor == fixture.read_count
    );
    return true;
}

int main(void)
{
    return (
        test_initialization_drains_stale_line_status()
        && test_initialization_discards_stale_receive()
        && test_receive_and_echo_drain()
        && test_receive_error_byte_is_retained()
        && test_receive_timeout_drains_all_bytes()
        && test_modem_status_is_acknowledged()
        && test_write_drain_reports_output_event()
        && test_transmit_stops_after_one_byte()
        && test_queued_crlf_precedes_later_echo()
        && test_corrupt_uart_state_has_no_mmio_effect()
        && test_raw_ring_watermarks_wrap_and_overflow()
        && test_raw_metadata_failure_preserves_state_and_outputs()
        && test_raced_observation_and_line_status_transmit()
        && test_output_prefix_stops_at_first_lf()
        && test_output_wrap_and_partial_echo()
        && test_start_sample_and_actual_input_refill_event()
        && test_output_flow_pause_and_resume()
    ) ? 0 : 1;
}
