#ifndef MICROS_IPC_ASYNC_H
#define MICROS_IPC_ASYNC_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"

enum {
    MICROS_IPC_ASYNC_ABI_VERSION = 1,
    MICROS_IPC_ASYNC_POOL_CAPACITY = 64,
    MICROS_IPC_ASYNC_BATCH_MAX = 8,
    MICROS_IPC_ASYNC_PER_SENDER_LIMIT = 8,
    MICROS_IPC_ASYNC_PER_DEST_LIMIT = 8,
    MICROS_IPC_ASYNC_SLOT_BITS = 8,
};

typedef uint64_t micros_ipc_async_id_t;

#define MICROS_IPC_ASYNC_ID_NONE UINT64_C(0)

enum micros_ipc_senda_command {
    MICROS_IPC_SENDA_SUBMIT = 1,
    MICROS_IPC_SENDA_CANCEL = 2,
    MICROS_IPC_SENDA_STATUS = 3,
    MICROS_IPC_SENDA_CANCEL_DEST = 4,
};

/* Input flags for struct micros_ipc_async_entry.flags */
#define MICROS_IPC_ASYNC_FLAG_VALID UINT32_C(0x00000001)
#define MICROS_IPC_ASYNC_FLAG_DONT_QUEUE UINT32_C(0x00000002)
#define MICROS_IPC_ASYNC_INPUT_FLAGS_MASK \
    (MICROS_IPC_ASYNC_FLAG_VALID | MICROS_IPC_ASYNC_FLAG_DONT_QUEUE)

/* Output status flags for struct micros_ipc_async_entry.flags */
#define MICROS_IPC_ASYNC_FLAG_DONE UINT32_C(0x00000010)
#define MICROS_IPC_ASYNC_FLAG_QUEUED UINT32_C(0x00000020)
#define MICROS_IPC_ASYNC_FLAG_ERROR UINT32_C(0x00000040)

struct micros_ipc_async_entry {
    micros_endpoint_t destination;
    uint32_t flags;
    int64_t result;
    micros_ipc_async_id_t async_id;
    struct micros_ipc_message message;
};

_Static_assert(
    sizeof(struct micros_ipc_async_entry) == 88,
    "micros_ipc_async_entry must be 88 bytes"
);
_Static_assert(
    _Alignof(struct micros_ipc_async_entry) == 8,
    "micros_ipc_async_entry alignment must remain 8 bytes"
);
_Static_assert(
    offsetof(struct micros_ipc_async_entry, message) == 24,
    "micros_ipc_async_entry message offset must be 24"
);

struct micros_ipc_async_status {
    uint32_t version;
    uint32_t outbound_queued;
    uint32_t inbound_queued;
    uint32_t pool_used;
    uint32_t pool_capacity;
    uint32_t delivered_count;
    uint32_t canceled_count;
    uint32_t dead_endpoint_count;
};

_Static_assert(
    sizeof(struct micros_ipc_async_status) == 32,
    "micros_ipc_async_status must be 32 bytes"
);

#endif
