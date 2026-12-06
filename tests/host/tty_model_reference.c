#include "tty_model_internal.h"

static size_t tty_model_reference_input_index(
    const struct model_reference *reference,
    size_t offset
)
{
    return (
        (size_t)reference->input_head + offset
    ) % MICROS_TTY_INPUT_CAPACITY;
}

bool tty_model_reference_output_pending(
    const struct model_reference *reference
)
{
    return reference->output_count != 0;
}

static bool append_output(
    struct model_reference *reference,
    uint8_t byte
)
{
    size_t count = byte == '\n' ? 2 : 1;

    if (count > (size_t)MODEL_OUTPUT_CAPACITY - reference->output_count) {
        return false;
    }
    if (byte == '\n') {
        reference->output[reference->output_head] = '\r';
        reference->output_head = (uint16_t)((reference->output_head + 1) % MODEL_OUTPUT_CAPACITY);
    }
    reference->output[reference->output_head] = byte;
    reference->output_head = (uint16_t)((reference->output_head + 1) % MODEL_OUTPUT_CAPACITY);
    reference->output_count = (uint16_t)(reference->output_count + count);
    return true;
}

static void tty_model_reference_enqueue_echo(
    struct model_reference *reference,
    const uint8_t *bytes,
    size_t count
)
{
    size_t index;

    for (index = 0; index < count; ++index) {
        if (!append_output(reference, bytes[index])) {
            reference->echo_drop_count += bytes[index] == '\n' ? 2 : 1;
        }
    }
}

void tty_model_reference_receive_byte(
    struct model_reference *reference,
    uint8_t byte
)
{
    static const uint8_t newline_echo[] = {'\n'};
    static const uint8_t erase_echo[] = {'\b', ' ', '\b'};
    size_t tail;

    if (byte == '\r') {
        byte = '\n';
    }
    if (byte == '\n') {
        if (reference->input_count == MICROS_TTY_INPUT_CAPACITY) {
            ++reference->input_drop_count;
            return;
        }
        tail = tty_model_reference_input_index(
            reference,
            reference->input_count
        );
        reference->input[tail].byte = byte;
        reference->input[tail].flags =
            MICROS_TTY_INPUT_END_OF_LINE;
        ++reference->input_count;
        ++reference->completed_line_count;
        reference->current_line_length = 0;
        tty_model_reference_enqueue_echo(
            reference,
            newline_echo,
            sizeof(newline_echo)
        );
        return;
    }
    if (byte == '\b' || byte == 0x7f) {
        if (reference->current_line_length == 0) {
            return;
        }
        tail = tty_model_reference_input_index(
            reference,
            reference->input_count - 1
        );
        --reference->input_count;
        --reference->current_line_length;
        reference->input[tail].byte = 0;
        reference->input[tail].flags = 0;
        tty_model_reference_enqueue_echo(
            reference,
            erase_echo,
            sizeof(erase_echo)
        );
        return;
    }
    if (byte == 0x03 || byte == 0x1c || byte == 0x1a) {
        uint8_t sig_echo[3] = {'^', byte == 0x03 ? 'C' : (byte == 0x1c ? '\\' : 'Z'), '\n'};

        while (reference->current_line_length != 0) {
            tail = tty_model_reference_input_index(reference, reference->input_count - 1);
            --reference->input_count;
            --reference->current_line_length;
            reference->input[tail].byte = 0;
            reference->input[tail].flags = 0;
        }
        tty_model_reference_enqueue_echo(reference, sig_echo, sizeof(sig_echo));
        return;
    }
    if (byte != '\t' && byte < 0x20) {
        return;
    }
    if (
        reference->input_count
        == MICROS_TTY_INPUT_CAPACITY
    ) {
        ++reference->input_drop_count;
        return;
    }
    tail = tty_model_reference_input_index(reference, reference->input_count);
    reference->input[tail].byte = byte;
    reference->input[tail].flags = 0;
    ++reference->input_count;
    ++reference->current_line_length;
    tty_model_reference_enqueue_echo(reference, &byte, 1);
}

size_t tty_model_reference_first_line_length(
    const struct model_reference *reference
)
{
    size_t index;

    for (index = 0; index < reference->input_count; ++index) {
        if (
            (
                reference->input[
                    tty_model_reference_input_index(reference, index)
                ].flags
                & MICROS_TTY_INPUT_END_OF_LINE
            ) != 0
        ) {
            return index + 1;
        }
    }
    return 0;
}

bool tty_model_reference_consume_input(
    struct model_reference *reference,
    const uint8_t *bytes,
    size_t count
)
{
    size_t index;

    if (count == 0 || count > reference->input_count) {
        return false;
    }
    for (index = 0; index < count; ++index) {
        size_t input_index = tty_model_reference_input_index(reference, index);

        if (reference->input[input_index].byte != bytes[index]) {
            return false;
        }
        if (
            (
                reference->input[input_index].flags
                & MICROS_TTY_INPUT_END_OF_LINE
            ) != 0
        ) {
            --reference->completed_line_count;
        }
        reference->input[input_index].byte = 0;
        reference->input[input_index].flags = 0;
    }
    reference->input_head = (uint16_t)tty_model_reference_input_index(
        reference,
        count
    );
    reference->input_count = (uint16_t)(
        reference->input_count - count
    );
    return true;
}

bool tty_model_reference_write_accept(
    struct model_reference *reference,
    uint64_t request_id,
    const uint8_t *bytes,
    size_t count,
    bool reject
)
{
    if (
        bytes == NULL
        || count == 0
        || count > sizeof(reference->pending_write_source)
        || reference->pending_write || reference->write_completion.active
    ) {
        return false;
    }
    memcpy(reference->pending_write_source, bytes, count);
    reference->pending_write = true;
    reference->pending_write_rejected = reject;
    reference->pending_write_request_id = request_id;
    reference->pending_write_count = (uint16_t)count;
    reference->pending_write_consumed = 0;
    (void)tty_model_reference_progress_write(reference);
    return true;
}

bool tty_model_reference_progress_write(struct model_reference *reference)
{
    if (!reference->pending_write || reference->output_count == MODEL_OUTPUT_CAPACITY) {
        return false;
    }
    if (!reference->pending_write_rejected) {
        while (reference->pending_write_consumed < reference->pending_write_count
               && append_output(reference, reference->pending_write_source[reference->pending_write_consumed])) {
            ++reference->pending_write_consumed;
        }
        if (reference->pending_write_consumed != reference->pending_write_count) {
            return false;
        }
    }
    reference->write_completion = (struct model_completion){
        .active = true,
        .result = reference->pending_write_rejected ? MICROS_TTY_RESULT_GRANT : MICROS_TTY_RESULT_OK,
        .request_id = reference->pending_write_request_id,
        .transferred_count = reference->pending_write_rejected ? 0 : reference->pending_write_count,
    };
    reference->pending_write = false;
    reference->pending_write_rejected = false;
    reference->pending_write_request_id = 0;
    reference->pending_write_count = 0;
    reference->pending_write_consumed = 0;
    return true;
}

bool tty_model_reference_output_take(
    struct model_reference *reference,
    uint8_t *byte,
    bool *output_event
)
{
    uint8_t selected;

    if (
        byte == NULL
        || output_event == NULL
        || !tty_model_reference_output_pending(reference)
    ) {
        return false;
    }
    selected = reference->output[reference->output_tail];
    reference->output_tail = (uint16_t)((reference->output_tail + 1) % MODEL_OUTPUT_CAPACITY);
    --reference->output_count;
    *output_event = reference->output_count == 0;
    *byte = selected;
    return true;
}
