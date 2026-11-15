#include "servers/tty/tty_control.h"
#include "servers/tty/tty_diagnostic.h"
#include "servers/tty/tty_service_core.h"
#include "servers/tty/tty_uart.h"
#include "micros/work_observation.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(MICROS_TEST_WORK_COUNTS)
#include "tests/work/work_counts.h"
#endif
#if defined(MICROS_SELECTED_TTY_LAUNCHER)
#include <unistd.h>
#endif

struct micros_tty_service_state *tty01_native_service(void);
struct micros_tty_uart_state *tty01_native_uart(void);
bool tty01_native_irq(const struct micros_tty_uart_bus *bus, const struct micros_tty_service_io *io);

#define REQUIRE(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "TTY01_FIXTURE_FAILURE line=%d expression=%s\n", __LINE__, #condition); \
            return false; \
        } \
    } while (false)

struct tty01_fixture {
    struct micros_tty_service_state before;
    struct micros_tty_service_reply_action action;
    struct micros_tty_diagnostic diagnostic;
    uint8_t input[64];
    uint8_t output[64];
    uint8_t copied[64];
    uint8_t source[64];
    size_t input_size;
    size_t input_cursor;
    size_t source_size;
    uint8_t cause;
    uint8_t error_status;
    uint8_t lcr;
    uint8_t ier;
    uint8_t mcr;
    bool cause_read;
    bool transmit_ready;
    bool in_irq;
    bool acknowledged;
    bool fail_ack;
    bool reassert;
    bool new_claim;
    bool reject_copy;
    bool invalid;
    uint64_t iir_reads;
    uint64_t rbr_reads;
    uint64_t thr_writes;
    uint64_t copies;
    uint64_t notifies;
    uint64_t acks;
    uint64_t early;
    uint64_t before_uart;
    size_t cases;
#if defined(MICROS_TEST_WORK_COUNTS)
    struct micros_test_work_snapshot snapshot;
#endif
};

static struct tty01_fixture fixture;

static uint64_t digest(const void *storage, size_t size)
{
    const uint8_t *bytes = storage;
    uint64_t value = UINT64_C(14695981039346656037);

    for (size_t index = 0; index < size; ++index) {
        value = (value ^ bytes[index]) * UINT64_C(1099511628211);
    }
    return value;
}

static uint8_t bus_read(void *context, uint8_t offset)
{
    struct tty01_fixture *work = context;

    switch (offset) {
    case MICROS_TTY_UART_REGISTER_IIR_FCR:
        ++work->iir_reads;
        if (work->cause_read) {
            return 1;
        }
        work->cause_read = true;
        return work->cause;
    case MICROS_TTY_UART_REGISTER_LSR: {
        uint8_t value = work->error_status;

        work->error_status = 0;
        if (work->input_cursor < work->input_size) {
            value |= 1;
        }
        if (work->transmit_ready) {
            value |= 0x20;
        }
        return value;
    }
    case MICROS_TTY_UART_REGISTER_RBR_THR_DLL:
        if ((work->lcr & 0x80) != 0 || work->input_cursor == work->input_size) {
            work->invalid = true;
            return 0xff;
        }
        ++work->rbr_reads;
        return work->input[work->input_cursor++];
    case MICROS_TTY_UART_REGISTER_MSR:
        return 0;
    default:
        work->invalid = true;
        return 0xff;
    }
}

static void bus_write(void *context, uint8_t offset, uint8_t value)
{
    struct tty01_fixture *work = context;

    switch (offset) {
    case MICROS_TTY_UART_REGISTER_LCR:
        work->lcr = value;
        break;
    case MICROS_TTY_UART_REGISTER_IER_DLM:
        if ((work->lcr & 0x80) == 0) {
            work->ier = value;
        }
        break;
    case MICROS_TTY_UART_REGISTER_MCR:
        work->mcr = value;
        break;
    case MICROS_TTY_UART_REGISTER_IIR_FCR:
        break;
    case MICROS_TTY_UART_REGISTER_RBR_THR_DLL:
        if ((work->lcr & 0x80) == 0) {
            if (work->thr_writes >= sizeof(work->output)) {
                work->invalid = true;
                return;
            }
            work->output[work->thr_writes++] = value;
        }
        break;
    default:
        work->invalid = true;
        break;
    }
}

static const struct micros_tty_uart_bus bus = {
    .read = bus_read, .write = bus_write, .context = &fixture,
};

static enum micros_tty_service_copy_result copy_grant(
    void *context, enum micros_tty_service_copy_direction direction,
    micros_endpoint_t endpoint, micros_grant_t grant, uint64_t offset, uint8_t *local, size_t length
)
{
    struct tty01_fixture *work = context;

    if (endpoint != UINT32_C(0x9005) || grant != 7 || offset > 64 || length > 64 - offset) {
        work->invalid = true;
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
    if (length == 0) {
        return MICROS_TTY_SERVICE_COPY_OK;
    }
    ++work->copies;
    work->early += work->in_irq && !work->acknowledged;
    if (work->reject_copy) {
        return MICROS_TTY_SERVICE_COPY_REJECTED;
    }
    if (local == NULL) {
        work->invalid = true;
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
    if (direction == MICROS_TTY_SERVICE_COPY_TO_VFS) {
        memcpy(work->copied, local, length);
    } else if (direction == MICROS_TTY_SERVICE_COPY_FROM_VFS && length <= work->source_size) {
        memcpy(local, work->source, length);
    } else {
        work->invalid = true;
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
    return MICROS_TTY_SERVICE_COPY_OK;
}

static const struct micros_tty_service_io io = {.copy = copy_grant, .context = &fixture};

micros_runtime_result_t micros_tty_control_irq_complete(void)
{
    const struct micros_tty_state *before = &fixture.before.terminal;
    const struct micros_tty_state *after = &tty01_native_service()->terminal;

    ++fixture.acks;
    if (before->input_head != after->input_head || before->input_count != after->input_count
        || before->current_line_length != after->current_line_length
        || before->completed_line_count != after->completed_line_count
        || before->receive_error_count != after->receive_error_count
        || before->input_drop_count != after->input_drop_count
        || memcmp(before->input, after->input, sizeof(before->input)) != 0) {
        ++fixture.early;
    }
    if ((!fixture.transmit_ready || (fixture.cause & 2) == 0)
        && (before->echo_head != after->echo_head || before->echo_count != after->echo_count
            || before->echo_drop_count != after->echo_drop_count
            || memcmp(before->echo, after->echo, sizeof(before->echo)) != 0)) {
        ++fixture.early;
    }
    if (fixture.fail_ack) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    fixture.acknowledged = true;
    fixture.new_claim = fixture.reassert;
    return MICROS_SYSCALL_ABI_OK;
}

micros_runtime_result_t micros_runtime_notify(micros_endpoint_t endpoint, uint64_t events)
{
    if (endpoint != UINT32_C(0x9005) || events == 0 || (events & ~UINT64_C(3)) != 0) {
        fixture.invalid = true;
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    ++fixture.notifies;
    fixture.early += fixture.in_irq && !fixture.acknowledged;
    return MICROS_SYSCALL_ABI_OK;
}

micros_runtime_result_t micros_tty_control_diagnostic_register(micros_endpoint_t endpoint, uint8_t *snapshot)
{
    (void)endpoint;
    (void)snapshot;
    abort();
}

micros_runtime_result_t micros_tty_control_diagnostic_read(uint32_t previous)
{
    (void)previous;
    abort();
}

static bool initialize(size_t input_count)
{
    struct micros_tty_service_state *service = tty01_native_service();
    struct micros_tty_uart_state *uart = tty01_native_uart();
    size_t cases = fixture.cases;
    struct micros_tty_effects effects;
    uint8_t byte;

    memset(&fixture, 0, sizeof(fixture));
    fixture.cases = cases;
    fixture.cause = 1;
    memset(service, 0, sizeof(*service));
    memset(uart, 0, sizeof(*uart));
    REQUIRE(micros_tty_service_initialize(service, UINT32_C(0x7003), UINT32_C(0x9005)) == MICROS_TTY_SERVICE_OK);
    for (size_t index = 0; index < input_count; ++index) {
        REQUIRE(micros_tty_receive_byte(&service->terminal,
            input_count == 256 && index == 255 ? '\n' : 'a', &effects) == MICROS_TTY_CORE_OK);
    }
    while (micros_tty_output_pending(&service->terminal)) {
        REQUIRE(micros_tty_output_take(&service->terminal, &byte, &effects) == MICROS_TTY_CORE_OK);
    }
    REQUIRE(micros_tty_uart_initialize(uart, &bus, &service->terminal) == MICROS_TTY_UART_OK
            && micros_tty_service_commit_ownership(service) == MICROS_TTY_SERVICE_OK && !fixture.invalid);
    return true;
}

static bool start(void)
{
    fixture.before = *tty01_native_service();
    fixture.before_uart = digest(tty01_native_uart(), sizeof(*tty01_native_uart()));
    fixture.iir_reads = fixture.rbr_reads = fixture.thr_writes = 0;
    fixture.copies = fixture.notifies = fixture.acks = fixture.early = 0;
    fixture.cause_read = false;
    fixture.acknowledged = false;
#if defined(MICROS_TEST_WORK_COUNTS)
    REQUIRE(micros_test_work_begin(UINT64_C(0x54545930314e0001), fixture.cases + 1,
                                  UINT32_C(1) << MICROS_WORK_OWNER_TTY_SERVICE) == MICROS_TEST_WORK_OK);
#endif
    return true;
}

static bool report(const char *name, int result)
{
    const struct micros_tty_service_state *service = tty01_native_service();
    const struct micros_tty_uart_state *uart = tty01_native_uart();
    bool preserved = memcmp(&fixture.before, service, sizeof(*service)) == 0;

#if defined(MICROS_TEST_WORK_COUNTS)
    REQUIRE(micros_test_work_finish(&fixture.snapshot) == MICROS_TEST_WORK_OK);
#endif
    REQUIRE(!fixture.invalid && result >= 0);
    ++fixture.cases;
    printf("MICROS_TTY01_CASE {\"version\":1,\"case\":%zu,\"name\":\"%s\",\"result\":%d,"
           "\"preserved\":%u,\"before_state\":%" PRIu64 ",\"after_state\":%" PRIu64
           ",\"input_count\":%u,\"errors\":%" PRIu64 ",\"iir\":%" PRIu64 ",\"rbr\":%" PRIu64
           ",\"thr\":%" PRIu64 ",\"copies\":%" PRIu64 ",\"notifies\":%" PRIu64
           ",\"acks\":%" PRIu64 ",\"early\":%" PRIu64
           ",\"raw_before\":%" PRIu64 ",\"raw_after\":%" PRIu64
           ",\"raw_head\":%u,\"raw_tail\":%u,\"raw_count\":%u,\"mcr\":%u}\n",
           fixture.cases, name, result, (unsigned)preserved, digest(&fixture.before, sizeof(fixture.before)),
           digest(service, sizeof(*service)), (unsigned)service->terminal.input_count,
           service->terminal.receive_error_count, fixture.iir_reads, fixture.rbr_reads, fixture.thr_writes,
           fixture.copies, fixture.notifies, fixture.acks, fixture.early,
           fixture.before_uart, digest(uart, sizeof(*uart)), (unsigned)uart->raw_head,
           (unsigned)uart->raw_tail, (unsigned)uart->raw_count, (unsigned)uart->modem_control);
#if defined(MICROS_TEST_WORK_COUNTS)
    const struct micros_test_work_snapshot *snapshot = &fixture.snapshot;

    printf("MICROS_TTY01_WORK {\"version\":%u,\"reserved0\":%u,\"producer\":%" PRIu64
           ",\"case\":%" PRIu64 ",\"owner_mask\":%u,\"reserved1\":%u,\"counts\":[",
           snapshot->version, snapshot->reserved0, snapshot->producer_label, snapshot->capture_label,
           snapshot->owner_mask, snapshot->reserved1);
    for (size_t owner = 0; owner < MICROS_WORK_OWNER_COUNT; ++owner) {
        printf("%s[", owner == 0 ? "" : ",");
        for (size_t kind = 0; kind < MICROS_WORK_KIND_COUNT; ++kind) {
            printf("%s%" PRIu64, kind == 0 ? "" : ",", snapshot->counts[owner][kind]);
        }
        putchar(']');
    }
    puts("]}");
#endif
    return true;
}

static void put_word(uint8_t *bytes, uint64_t value)
{
    for (size_t index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static struct micros_ipc_message request(uint32_t type, uint64_t id, uint64_t count)
{
    struct micros_ipc_message message = {
        .source = UINT32_C(0x9005), .type = type, .reply_token = 55,
    };

    put_word(message.payload, MICROS_TTY_PROTOCOL_VERSION);
    put_word(message.payload + 8, id);
    if (type == MICROS_TTY_MESSAGE_SUBMIT_READ || type == MICROS_TTY_MESSAGE_SUBMIT_WRITE) {
        put_word(message.payload + 16, 7);
        put_word(message.payload + 32, count);
    }
    return message;
}

static bool submit(uint32_t type, uint64_t count)
{
    struct micros_ipc_message message = request(type, 1, count);
    uint64_t notification;

    REQUIRE(micros_tty_service_handle_call(tty01_native_service(), &message, &io, &fixture.action)
                == MICROS_TTY_SERVICE_OK
            && micros_tty_uart_apply_effects(tty01_native_uart(), &bus, &tty01_native_service()->terminal,
                                            &fixture.action.uart_effects) == MICROS_TTY_UART_OK
            && micros_tty_service_commit_reply(tty01_native_service(), &fixture.action, &notification)
                == MICROS_TTY_SERVICE_OK);
    return true;
}

static bool core_cases(void)
{
    struct micros_tty_state *terminal = &tty01_native_service()->terminal;
    struct micros_tty_effects effects;
    uint8_t byte;
    uint64_t staged;
    int result;

    for (unsigned dense = 0; dense < 2; ++dense) {
        REQUIRE(initialize(dense ? 200 : 0) && start());
        result = micros_tty_receive_byte(terminal, 'Z', &effects);
        REQUIRE(report(dense ? "receive-dense" : "receive-empty", result));
    }
    for (unsigned dense = 0; dense < 2; ++dense) {
        REQUIRE(initialize(dense ? 256 : 0));
        REQUIRE(micros_tty_write_accept(terminal, (const uint8_t *)"AB", 2, &effects) == MICROS_TTY_CORE_OK);
        REQUIRE(start());
        result = micros_tty_output_take(terminal, &byte, &effects);
        REQUIRE(report(dense ? "output-full-input" : "output-empty", result) && byte == 'A');
    }
    REQUIRE(initialize(256) && start());
    result = micros_tty_read_stage(terminal, 2, &staged);
    REQUIRE(report("stage-short", result) && staged == 2 && memcmp(terminal->read_staging, "aa", 2) == 0);
    for (unsigned discard = 0; discard < 2; ++discard) {
        REQUIRE(initialize(256) && micros_tty_read_stage(terminal, 2, &staged) == MICROS_TTY_CORE_OK && start());
        result = discard ? micros_tty_read_discard(terminal) : micros_tty_read_commit(terminal);
        REQUIRE(report(discard ? "discard-short" : "commit-short", result));
    }
    return true;
}

static bool irq_cases(void)
{
    const char *const names[] = {
        "irq-receive", "irq-read", "irq-read-rejected", "irq-ack-failure",
        "irq-reassert", "irq-line-error", "irq-no-pending", "irq-transmit",
    };
    struct micros_tty_state *terminal = &tty01_native_service()->terminal;
    struct micros_tty_effects effects;

    for (unsigned variant = 0; variant < 8; ++variant) {
        REQUIRE(initialize(0));
        if (variant == 1 || variant == 2 || variant == 4) {
            REQUIRE(submit(MICROS_TTY_MESSAGE_SUBMIT_READ, 64));
        }
        if (variant == 7) {
            REQUIRE(micros_tty_write_accept(terminal, (const uint8_t *)"AB\n", 3, &effects) == MICROS_TTY_CORE_OK
                    && micros_tty_uart_apply_effects(tty01_native_uart(), &bus, terminal, &effects) == MICROS_TTY_UART_OK
                    && micros_tty_write_arm_retry(terminal) == MICROS_TTY_CORE_OK);
        }
        if (variant < 6) {
            fixture.input_size = variant == 5 ? 1 : 3;
            memcpy(fixture.input, variant == 5 ? "z" : "ab\n", fixture.input_size);
        }
        fixture.cause = variant == 5 ? 6 : variant == 6 ? 1 : variant == 7 ? 2 : 4;
        fixture.error_status = variant == 5 ? 2 : 0;
        fixture.transmit_ready = variant == 7;
        fixture.fail_ack = variant == 3;
        fixture.reassert = variant == 4;
        fixture.reject_copy = variant == 2;
        fixture.in_irq = true;
        REQUIRE(start());
        bool result = tty01_native_irq(&bus, &io);
        REQUIRE(report(names[variant], result ? 0 : 1));
        if (variant == 4) {
            REQUIRE(fixture.new_claim);
        }
        if ((variant == 1 || variant == 4) && fixture.copies != 0) {
            REQUIRE(memcmp(fixture.copied, "ab\n", 3) == 0);
        }
    }
    return true;
}

static bool service_cases(void)
{
    struct micros_tty_service_state *service = tty01_native_service();
    struct micros_ipc_message message;
    uint64_t notification;
    int result;

    for (unsigned dense = 0; dense < 2; ++dense) {
        REQUIRE(initialize(dense ? 256 : 0));
        memcpy(fixture.source, "data", 4);
        fixture.source_size = 4;
        message = request(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 1, 4);
        REQUIRE(start());
        result = micros_tty_service_handle_call(service, &message, &io, &fixture.action);
        REQUIRE(report(dense ? "service-write-full-input" : "service-write-empty", result));
    }
    for (unsigned ready = 0; ready < 2; ++ready) {
        REQUIRE(initialize(ready ? 256 : 0));
        message = request(MICROS_TTY_MESSAGE_SUBMIT_READ, 1, 2);
        REQUIRE(start());
        result = micros_tty_service_handle_call(service, &message, &io, &fixture.action);
        REQUIRE(report(ready ? "service-read-ready" : "service-read-empty", result));
    }
    for (unsigned operation = 0; operation < 3; ++operation) {
        REQUIRE(initialize(256));
        memcpy(fixture.source, "data", 4);
        fixture.source_size = 4;
        REQUIRE(submit(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 4));
        message = request(MICROS_TTY_MESSAGE_COLLECT, 1, 0);
        if (operation == 0) {
            REQUIRE(start());
            result = micros_tty_service_handle_call(service, &message, &io, &fixture.action);
            REQUIRE(report("service-collect", result));
        } else {
            REQUIRE(micros_tty_service_handle_call(service, &message, &io, &fixture.action) == MICROS_TTY_SERVICE_OK);
            if (operation == 2) {
                service->initialization_magic = 0;
            }
            REQUIRE(start());
            result = micros_tty_service_commit_reply(service, &fixture.action, &notification);
            REQUIRE(report(operation == 2 ? "reply-corrupt-before-release" : "service-reply-commit", result));
        }
    }
    return true;
}

static bool diagnostic_cases(void)
{
    struct micros_tty_state *terminal = &tty01_native_service()->terminal;
    struct micros_tty_effects effects;
    uint64_t staged;
    uint8_t byte = 0xa5;
    int result;

    REQUIRE(initialize(256)
            && micros_tty_write_accept(terminal, (const uint8_t *)"A", 1, &effects) == MICROS_TTY_CORE_OK);
    terminal->input[255].flags = 0x80;
    REQUIRE(start());
    result = micros_tty_output_take(terminal, &byte, &effects);
    REQUIRE(report("unrelated-output-corruption", result)
            && micros_tty_state_validate(terminal) == MICROS_TTY_CORE_ERROR_INVARIANT);
    REQUIRE(initialize(256) && micros_tty_read_stage(terminal, 2, &staged) == MICROS_TTY_CORE_OK && start());
    result = micros_tty_state_validate(terminal);
    REQUIRE(report("complete-diagnostic", result));
    REQUIRE(initialize(256));
    fixture.diagnostic.initialized = true;
    REQUIRE(start());
    bool progressed = micros_tty_diagnostic_progress(&fixture.diagnostic, terminal, false, &effects);
    return report("diagnostic-no-work", progressed ? 0 : 1);
}

static bool raw_cases(void)
{
    const char *const names[] = {
        "raw-span-empty", "raw-span-full-wrapped", "raw-consume-low", "raw-full-drop", "raw-high-crossing",
    };
    struct micros_tty_uart_state *uart = tty01_native_uart();
    struct micros_tty_uart_drain_effects effects;
    const uint8_t *bytes;
    size_t count;
    int result;

    for (unsigned operation = 0; operation < 5; ++operation) {
        REQUIRE(initialize(0));
        if (operation == 1 || operation == 3) {
            uart->raw_count = 40960;
            uart->raw_head = uart->raw_tail = operation == 1 ? 7 : 0;
            uart->modem_control = fixture.mcr = 1;
        } else if (operation == 2 || operation == 4) {
            uart->raw_count = uart->raw_head = operation == 2 ? 30720 : 30719;
            uart->modem_control = fixture.mcr = operation == 2 ? 1 : 3;
        }
        if (operation >= 3) {
            fixture.input[0] = 'z';
            fixture.input_size = 1;
            fixture.cause = 4;
        }
        REQUIRE(start());
        if (operation < 2) {
            result = micros_tty_uart_input_span(uart, &bytes, &count);
            REQUIRE(result == MICROS_TTY_UART_OK && count == (operation == 0 ? 0 : 40953)
                    && bytes == (operation == 0 ? NULL : uart->raw_input + 7));
        } else if (operation == 2) {
            REQUIRE(micros_tty_uart_consume_input(uart, &bus, 20480) == MICROS_TTY_UART_OK
                    && uart->raw_count == 10240 && uart->modem_control == 1 && fixture.mcr == 1);
            result = micros_tty_uart_consume_input(uart, &bus, 1);
        } else {
            result = micros_tty_uart_drain(uart, &bus, &tty01_native_service()->terminal, &effects);
            REQUIRE(result == MICROS_TTY_UART_OK && !effects.writable
                    && effects.receive_errors == 0 && effects.raw_drops == (operation == 3 ? 1 : 0));
            if (operation == 4) {
                REQUIRE(uart->raw_input[30719] == 'z');
            }
        }
        REQUIRE(report(names[operation], result) && uart->modem_control == fixture.mcr);
    }
    return true;
}

static bool unknown_release_case(void)
{
    struct micros_tty_service_state *service = tty01_native_service();
    struct micros_tty_service_reply_action before;
    struct micros_ipc_message message = request(MICROS_TTY_MESSAGE_COLLECT, 1, 0);
    uint64_t notification = UINT64_MAX;
    int result;

    REQUIRE(initialize(0));
    memcpy(fixture.source, "data", 4);
    fixture.source_size = 4;
    REQUIRE(submit(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 4)
            && micros_tty_service_handle_call(service, &message, &io, &fixture.action) == MICROS_TTY_SERVICE_OK);
    fixture.action.release = (enum micros_tty_service_release)99;
    before = fixture.action;
    REQUIRE(start());
    result = micros_tty_service_commit_reply(service, &fixture.action, &notification);
    REQUIRE(report("reply-unknown-release", result) && notification == UINT64_MAX
            && memcmp(&before, &fixture.action, sizeof(before)) == 0);
    return true;
}

int main(int argc, char **argv)
{
#if defined(MICROS_SELECTED_TTY_LAUNCHER)
    if (argc == 2) {
        const char *launcher = getenv("__PYVENV_LAUNCHER__");
        char *const arguments[] = {
            MICROS_SELECTED_TTY_PYTHON, "-E", "-S", "-B", MICROS_SELECTED_TTY_DRIVER,
            "--executable", argv[1], "--executable", argv[0], NULL,
        };

        if (launcher != NULL && launcher[0] != '\0') {
            fputs("__PYVENV_LAUNCHER__ is unsupported\n", stderr);
            return 2;
        }
        if (chdir(MICROS_SELECTED_TTY_ROOT) != 0) {
            return 2;
        }
        execv(MICROS_SELECTED_TTY_PYTHON, arguments);
        perror("TTY01 launcher");
        return 2;
    }
#endif
    if (argc != 3 || strcmp(argv[1], "--run") != 0
#if defined(MICROS_TEST_WORK_COUNTS)
        || strcmp(argv[2], "work") != 0
#else
        || strcmp(argv[2], "ordinary") != 0
#endif
    ) {
        return 2;
    }
    if (!core_cases() || !irq_cases() || !service_cases() || !diagnostic_cases()
        || !raw_cases() || !unknown_release_case()) {
        return 1;
    }
    printf("MICROS_TTY01_NATIVE_PASS cases=%zu\n", fixture.cases);
    return 0;
}
