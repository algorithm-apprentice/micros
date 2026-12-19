#ifndef MICROS_KERNEL_TTY_HANDOFF_CORE_H
#define MICROS_KERNEL_TTY_HANDOFF_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_objects.h"
#include "micros/tty.h"

enum tty_console_phase {
    TTY_CONSOLE_EARLY = 1,
    TTY_CONSOLE_MAP_REQUESTED,
    TTY_CONSOLE_MAPPED,
    TTY_CONSOLE_STARTING,
    TTY_CONSOLE_OWNED,
    TTY_CONSOLE_PANIC,
};

enum tty_route_phase {
    TTY_ROUTE_DISABLED = 1,
    TTY_ROUTE_IDLE,
    TTY_ROUTE_IN_SERVICE,
    TTY_ROUTE_PANIC,
};

enum tty_handoff_error {
    TTY_HANDOFF_OK = 0,
    TTY_HANDOFF_ERROR_ARGUMENT,
    TTY_HANDOFF_ERROR_STATE,
    TTY_HANDOFF_ERROR_RANGE,
    TTY_HANDOFF_ERROR_INVARIANT,
};

struct tty_handoff {
    uint64_t initialization_magic;
    enum tty_console_phase console_phase;
    enum tty_route_phase route_phase;
    uint64_t deadline;
    uint32_t claimed_source;
    bool deadline_armed;
};

struct tty_device_authority {
    struct micros_process_handle process;
    uint64_t root_physical_address;
    enum tty_console_phase console_phase;
};

enum tty_device_leaf_class {
    TTY_DEVICE_LEAF_MANAGED = 1,
    TTY_DEVICE_LEAF_EXACT,
    TTY_DEVICE_LEAF_INVALID,
};

enum tty_handoff_error tty_handoff_initialize(
    struct tty_handoff *state
);

enum tty_handoff_error tty_handoff_validate(
    const struct tty_handoff *state
);

enum tty_handoff_error tty_handoff_begin(
    struct tty_handoff *state,
    uint64_t now,
    uint64_t interval
);

enum tty_handoff_error tty_handoff_mark_mapped(
    struct tty_handoff *state
);

enum tty_handoff_error tty_handoff_release(
    struct tty_handoff *state
);

enum tty_handoff_error tty_handoff_commit(
    struct tty_handoff *state
);

enum tty_handoff_error tty_handoff_claim(
    struct tty_handoff *state,
    uint32_t source
);

enum tty_handoff_error tty_handoff_complete(
    struct tty_handoff *state,
    uint32_t source
);

enum tty_handoff_error tty_handoff_accept_ready(
    struct tty_handoff *state,
    uint64_t now
);

bool tty_handoff_deadline_expired(
    const struct tty_handoff *state,
    uint64_t now
);

enum tty_handoff_error tty_handoff_panic(
    struct tty_handoff *state
);

bool tty_device_leaf_required(
    const struct tty_device_authority *authority,
    struct micros_process_handle process,
    uint64_t root_physical_address
);

bool tty_device_range_intersects(
    const struct tty_device_authority *authority,
    struct micros_process_handle process,
    uintptr_t base,
    size_t length
);

enum tty_handoff_error tty_device_leaf_classify(
    const struct tty_device_authority *authority,
    struct micros_process_handle process,
    uint64_t root_physical_address,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions,
    enum tty_device_leaf_class *classification
);

#endif
