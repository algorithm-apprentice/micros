#ifndef MICROS_SERVERS_TTY_SERVICE_CORE_H
#define MICROS_SERVERS_TTY_SERVICE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "servers/tty/tty_core.h"
#include "servers/tty/tty_uart.h"

enum tty_service_error {
    TTY_SERVICE_OK = 0,
    TTY_SERVICE_ERROR_ARGUMENT,
    TTY_SERVICE_ERROR_STATE,
    TTY_SERVICE_ERROR_INVARIANT,
};

enum tty_service_copy_direction {
    TTY_SERVICE_COPY_FROM_VFS = 0,
    TTY_SERVICE_COPY_TO_VFS,
};

enum tty_service_copy_result {
    TTY_SERVICE_COPY_OK = 0,
    TTY_SERVICE_COPY_REJECTED,
    TTY_SERVICE_COPY_INVARIANT,
};

enum tty_service_release {
    TTY_SERVICE_RELEASE_NONE = 0,
    TTY_SERVICE_RELEASE_READ,
    TTY_SERVICE_RELEASE_WRITE,
};

struct micros_tty_service_request {
    bool active;
    bool nonblocking;
    uint64_t request_id;
    micros_grant_t grant;
    uint64_t grant_offset;
    uint64_t count;
    uint64_t deadline;
    uint64_t admitted_at;
    uint8_t interval;
};

struct tty_service_completion {
    bool active;
    uint16_t read_timing;
    enum micros_tty_result result;
    uint64_t request_id;
    uint64_t transferred_count;
    uint64_t deadline;
};

struct tty_service_write_request {
    bool active;
    uint64_t request_id;
    micros_grant_t grant;
    uint64_t grant_offset;
    uint64_t count;
    uint64_t consumed;
};

struct tty_service_state {
    uint64_t initialization_magic;
    micros_endpoint_t self_endpoint;
    micros_endpoint_t vfs_endpoint;
    bool owned;
    struct micros_tty_state terminal;
    struct micros_tty_service_request pending_read;
    struct tty_service_write_request pending_write;
    struct tty_service_completion read_completion;
    struct tty_service_completion write_completion;
};

_Static_assert(sizeof(struct tty_service_state) <= 7360, "bounded TTY service state");
_Static_assert(sizeof(struct tty_service_write_request) <= 64, "bounded initial write candidate");

typedef enum tty_service_copy_result
(*tty_service_copy_fn)(
    void *context,
    enum tty_service_copy_direction direction,
    micros_endpoint_t vfs_endpoint,
    micros_grant_t grant,
    uint64_t grant_offset,
    uint8_t *local,
    size_t length
);

struct tty_service_io {
    tty_service_copy_fn copy;
    uint64_t (*clock_read)(void *context);
    void *context;
    struct tty_uart_state *uart;
    const struct micros_tty_uart_bus *bus;
};

struct tty_service_reply_action {
    bool active;
    uint64_t reply_token;
    struct micros_ipc_message message;
    uint64_t notification_after_reply;
    enum tty_service_release release;
    uint64_t release_request_id;
};

enum tty_service_error tty_service_initialize(
    struct tty_service_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t vfs_endpoint
);

enum tty_service_error micros_tty_service_validate(
    const struct tty_service_state *state
);

enum tty_service_error tty_service_validate_metadata(
    const struct tty_service_state *state
);

enum tty_service_error tty_service_commit_ownership(
    struct tty_service_state *state
);

enum tty_service_error tty_service_handle_call(
    struct tty_service_state *state,
    const struct micros_ipc_message *message,
    const struct tty_service_io *io,
    struct tty_service_reply_action *action
);

enum tty_service_error tty_service_commit_reply(
    struct tty_service_state *state,
    struct tty_service_reply_action *action,
    uint64_t *notification
);

enum tty_service_error tty_service_complete_read(
    struct tty_service_state *state,
    const struct tty_service_io *io,
    uint64_t *notification
);

enum tty_service_error tty_service_complete_write(
    struct tty_service_state *state,
    const struct tty_service_io *io,
    uint64_t *notification
);

enum tty_service_error tty_service_receive_byte(
    struct tty_service_state *state,
    const struct tty_service_io *io,
    uint8_t byte,
    uint64_t arrival,
    uint64_t *notification
);

#endif
