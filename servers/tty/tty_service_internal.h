#ifndef MICROS_SERVERS_TTY_SERVICE_INTERNAL_H
#define MICROS_SERVERS_TTY_SERVICE_INTERNAL_H

#include "servers/tty/tty_service_core.h"

#define TTY_SERVICE_INITIALIZATION_MAGIC \
    UINT64_C(0x4d49435454595356)

void tty_service_request_clear_bytes(void *storage, size_t size);

enum tty_service_copy_result tty_service_copy_grant(
    const struct tty_service_io *io,
    enum tty_service_copy_direction direction,
    const struct tty_service_state *state,
    micros_grant_t grant,
    uint64_t grant_offset,
    uint8_t *local,
    size_t length
);

bool tty_service_io_is_valid(
    const struct tty_service_state *state,
    const struct tty_service_io *io
);

enum tty_service_error tty_service_complete_read_prevalidated(
    struct tty_service_state *state,
    const struct tty_service_io *io,
    uint64_t *notification
);

enum tty_service_error tty_service_complete_write_prevalidated(
    struct tty_service_state *state,
    const struct tty_service_io *io,
    uint64_t *notification
);

enum tty_service_error tty_service_handle_submit_read(
    struct tty_service_state *state,
    const struct micros_tty_request *request,
    const struct tty_service_io *io,
    struct tty_service_reply_action *action
);

enum tty_service_error tty_service_start_read_timeout(
    struct tty_service_state *state,
    const struct tty_service_io *io,
    uint64_t *notification
);

enum tty_service_error tty_service_handle_submit_write(
    struct tty_service_state *state,
    const struct micros_tty_request *request,
    const struct tty_service_io *io,
    struct tty_service_reply_action *action
);

enum tty_service_error tty_service_prepare_reply(
    uint64_t reply_token,
    uint32_t request_type,
    enum micros_tty_result result,
    uint64_t request_id,
    uint64_t transferred_count,
    struct tty_service_reply_action *action
);

enum tty_service_error tty_service_validate_submit(
    const struct tty_service_state *state,
    const struct micros_tty_request *request,
    struct tty_service_reply_action *action
);

#endif
