#ifndef MICROS_IPC_FILTER_H
#define MICROS_IPC_FILTER_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"

enum {
    MICROS_IPC_FILTER_ABI_VERSION = 1,
    MICROS_IPC_FILTER_POOL_CAPACITY = 32,
    MICROS_IPC_FILTER_MAX_ELEMENTS = 8,
    MICROS_IPC_FILTER_PER_ENDPOINT_MAX = 4,
};

enum micros_ipc_filter_type {
    MICROS_IPC_FILTER_TYPE_NONE = 0,
    MICROS_IPC_FILTER_TYPE_BLACKLIST = 1,
    MICROS_IPC_FILTER_TYPE_WHITELIST = 2,
};

enum micros_ipc_filter_command {
    MICROS_IPC_FILTER_ADD_BLACKLIST = 1,
    MICROS_IPC_FILTER_ADD_WHITELIST = 2,
    MICROS_IPC_FILTER_CLEAR = 3,
    MICROS_IPC_FILTER_STATUS = 4,
    MICROS_IPC_FILTER_SET_ALARM = 5,
};

#define MICROS_IPC_FILTER_MATCH_SOURCE UINT32_C(0x00000001)
#define MICROS_IPC_FILTER_MATCH_TYPE UINT32_C(0x00000002)
#define MICROS_IPC_FILTER_MATCH_MASK \
    (MICROS_IPC_FILTER_MATCH_SOURCE | MICROS_IPC_FILTER_MATCH_TYPE)

struct micros_ipc_filter_element {
    uint32_t flags;
    micros_endpoint_t source;
    uint32_t msg_type;
    uint32_t reserved;
};

_Static_assert(
    sizeof(struct micros_ipc_filter_element) == 16,
    "ipc filter element size must remain 16 bytes"
);
_Static_assert(
    _Alignof(struct micros_ipc_filter_element) == 4,
    "ipc filter element alignment must remain 4 bytes"
);
_Static_assert(
    offsetof(struct micros_ipc_filter_element, flags) == 0,
    "ipc filter element flags offset"
);
_Static_assert(
    offsetof(struct micros_ipc_filter_element, source) == 4,
    "ipc filter element source offset"
);
_Static_assert(
    offsetof(struct micros_ipc_filter_element, msg_type) == 8,
    "ipc filter element msg_type offset"
);
_Static_assert(
    offsetof(struct micros_ipc_filter_element, reserved) == 12,
    "ipc filter element reserved offset"
);

struct micros_ipc_filter_status {
    uint32_t version;
    uint32_t filter_type;
    uint32_t active_filters;
    uint32_t active_elements;
    uint32_t pool_used;
    uint32_t pool_capacity;
};

_Static_assert(
    sizeof(struct micros_ipc_filter_status) == 24,
    "ipc filter status size must remain 24 bytes"
);
_Static_assert(
    _Alignof(struct micros_ipc_filter_status) == 4,
    "ipc filter status alignment must remain 4 bytes"
);

#endif
