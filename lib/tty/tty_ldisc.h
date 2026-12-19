#ifndef MICROS_LIB_TTY_LDISC_H
#define MICROS_LIB_TTY_LDISC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/termios.h"

enum {
    TTY_LDISC_INPUT_CAPACITY = 256,
};

#define TTY_LDISC_FLAG_EOL UINT8_C(0x01)
#define TTY_LDISC_FLAG_EOF UINT8_C(0x02)

struct tty_ldisc_entry {
    uint8_t byte;
    uint8_t flags;
};

struct tty_ldisc_effects {
    uint8_t echo_count;
    uint8_t echo[4];
    uint8_t signal_event;
    bool input_dropped;
    bool output_flow_changed;
};

struct micros_tty_ldisc {
    struct termios_wire termios;
    struct micros_winsize_wire winsize;
    struct tty_ldisc_entry input[TTY_LDISC_INPUT_CAPACITY];
    uint16_t input_head;
    uint16_t input_count;
    uint16_t current_line_length;
    uint16_t completed_line_count;
    bool output_stopped;
};

void tty_termios_init_default(struct termios_wire *termios);
void tty_winsize_init_default(struct micros_winsize_wire *winsize);

void tty_ldisc_init(struct micros_tty_ldisc *ldisc);
bool tty_ldisc_validate_metadata(const struct micros_tty_ldisc *ldisc);
bool tty_ldisc_validate(const struct micros_tty_ldisc *ldisc);

void tty_ldisc_flush_input(struct micros_tty_ldisc *ldisc);
void tty_ldisc_set_termios(
    struct micros_tty_ldisc *ldisc,
    const struct termios_wire *termios,
    bool flush_input
);

bool tty_ldisc_input_byte(
    struct micros_tty_ldisc *ldisc,
    uint8_t byte,
    struct tty_ldisc_effects *effects
);

/* A writable terminal stream reserves a canonical delimiter and applies
 * backpressure when completed input already occupies the full queue. */
bool tty_ldisc_stream_byte(
    struct micros_tty_ldisc *ldisc,
    uint8_t byte,
    struct tty_ldisc_effects *effects
);

uint8_t tty_ldisc_signal_character(const struct micros_tty_ldisc *ldisc, uint8_t byte);
bool tty_ldisc_is_immediate_control(const struct micros_tty_ldisc *ldisc, uint8_t byte);

bool tty_ldisc_read_ready(
    const struct micros_tty_ldisc *ldisc,
    size_t requested,
    bool *timed_wait_out,
    uint8_t *vmin_out,
    uint8_t *vtime_out
);

bool tty_ldisc_read_stage(
    const struct micros_tty_ldisc *ldisc,
    uint8_t *out,
    size_t requested,
    size_t *staged_bytes_out,
    size_t *consume_entries_out
);

void tty_ldisc_read_commit(
    struct micros_tty_ldisc *ldisc,
    size_t consume_entries
);

void tty_ldisc_output_bytes(
    const struct micros_tty_ldisc *ldisc,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap,
    size_t *in_consumed_out,
    size_t *out_written_out
);

#endif
