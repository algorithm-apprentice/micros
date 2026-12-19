#ifndef IPC_H
#define IPC_H

#include <stddef.h>
#include <stdint.h>

#define IPC_TYPE_KERNEL_MASK UINT32_C(0x80000000)
#define IPC_TYPE_KERNEL_NOTIFICATION \
    (IPC_TYPE_KERNEL_MASK | UINT32_C(0x00000001))
#define IPC_TYPE_KERNEL_ALARM \
    (IPC_TYPE_KERNEL_MASK | UINT32_C(0x00000002))

struct ipc_message {
    uint32_t source;
    uint32_t type;
    uint64_t reply_token;
    uint8_t payload[48];
};

enum micros_ipc_queue_kind {
    IPC_QUEUE_NONE = 0,
    IPC_QUEUE_SENDER,
    IPC_QUEUE_RECEIVER,
};

enum micros_ipc_error {
    IPC_OK = 0,
    IPC_ERROR_ARGUMENT,
    IPC_ERROR_DEAD_ENDPOINT,
    IPC_ERROR_UNAUTHORIZED,
    IPC_ERROR_STATE,
    IPC_ERROR_NOT_READY,
    IPC_ERROR_DEADLOCK,
    IPC_ERROR_MESSAGE_FAULT,
    IPC_ERROR_REPLY_TOKEN,
    IPC_ERROR_REPLY_TOKEN_EXHAUSTED,
    IPC_ERROR_ENDPOINT_CLOSING,
    IPC_ERROR_CAPACITY,
    IPC_ERROR_WOULD_BLOCK,
    IPC_ERROR_TIMED_OUT,
    IPC_ERROR_INVARIANT,
};

_Static_assert(
    sizeof(struct ipc_message) == 64,
    "IPC message size must remain 64 bytes"
);
_Static_assert(
    _Alignof(struct ipc_message) == 8,
    "IPC message alignment must remain eight bytes"
);
_Static_assert(
    offsetof(struct ipc_message, source) == 0,
    "IPC source offset changed"
);
_Static_assert(
    offsetof(struct ipc_message, type) == 4,
    "IPC type offset changed"
);
_Static_assert(
    offsetof(struct ipc_message, reply_token) == 8,
    "IPC reply-token offset changed"
);
_Static_assert(
    offsetof(struct ipc_message, payload) == 16,
    "IPC payload offset changed"
);

#endif
