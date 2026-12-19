#ifndef MICROS_SERVERS_TTY_CORE_H
#define MICROS_SERVERS_TTY_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/tty/tty_ldisc.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/termios.h"
#include "micros/tty.h"

#define TTY_INPUT_END_OF_LINE TTY_LDISC_FLAG_EOL

enum tty_core_error {
    TTY_CORE_OK = 0,
    TTY_CORE_ERROR_ARGUMENT,
    TTY_CORE_ERROR_STATE,
    TTY_CORE_ERROR_BUSY,
    TTY_CORE_ERROR_NOT_READY,
    TTY_CORE_ERROR_EMPTY,
    TTY_CORE_ERROR_INVARIANT,
};

enum tty_protocol_status {
    TTY_PROTOCOL_OK = 0,
    TTY_PROTOCOL_BAD_TYPE,
    TTY_PROTOCOL_BAD_VERSION,
    TTY_PROTOCOL_MALFORMED,
    TTY_PROTOCOL_INVARIANT,
};

struct micros_tty_request {
    uint32_t type;
    uint32_t flags;
    micros_endpoint_t source;
    micros_grant_t grant;
    uint64_t reply_token;
    uint64_t request_id;
    uint64_t grant_offset;
    uint64_t count;
    uint64_t deadline;
    uint8_t interval;
};

struct tty_effects {
    uint8_t echo_count;
    uint8_t echo[3];
    uint8_t signal_event;
    bool output_flow_changed;
};

struct micros_tty_state {
    uint64_t initialization_magic;
    struct micros_tty_ldisc ldisc;
    uint8_t read_staging[TTY_TRANSFER_MAX];
    uint16_t read_staging_length;
    bool read_staging_eof;
    uint64_t input_ticks[TTY_INPUT_CAPACITY];
    uint64_t receive_error_count;
    uint64_t input_drop_count;
    uint64_t echo_drop_count;
};

_Static_assert(sizeof(struct micros_tty_state) <= 6784, "bounded terminal state");
_Static_assert(sizeof(struct tty_effects) <= 8, "bounded echo description");

enum tty_protocol_status tty_decode_request(
    const struct micros_ipc_message *message,
    struct micros_tty_request *request
);

enum tty_core_error tty_build_result(
    uint32_t request_type,
    enum micros_tty_result result,
    uint64_t request_id,
    uint64_t transferred_count,
    struct micros_ipc_message *message
);

void tty_result_set_read_timing(struct micros_ipc_message *message, uint32_t timing, uint64_t deadline);

enum tty_core_error tty_state_initialize(
    struct micros_tty_state *state
);

enum tty_core_error tty_state_validate(
    const struct micros_tty_state *state
);

enum tty_core_error tty_state_validate_metadata(
    const struct micros_tty_state *state
);

bool tty_read_is_ready(
    const struct micros_tty_state *state,
    uint64_t requested_count,
    bool nonblocking
);

enum tty_core_error tty_receive_byte(
    struct micros_tty_state *state,
    uint8_t byte,
    struct tty_effects *effects
);

enum tty_core_error tty_record_receive_error(
    struct micros_tty_state *state
);

enum tty_core_error tty_record_receive_status(
    struct micros_tty_state *state,
    uint64_t errors,
    uint64_t drops
);

enum tty_core_error tty_record_echo_drop(
    struct micros_tty_state *state,
    uint64_t count
);

enum tty_core_error tty_read_stage(
    struct micros_tty_state *state,
    uint64_t requested_count,
    bool nonblocking,
    uint64_t *staged_count
);

enum tty_core_error tty_read_discard(
    struct micros_tty_state *state
);

enum tty_core_error tty_read_commit(
    struct micros_tty_state *state
);

#endif
