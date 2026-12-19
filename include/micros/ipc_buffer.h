#ifndef IPC_BUFFER_H
#define IPC_BUFFER_H

#include <stdint.h>

#include "micros/ipc.h"
#include "micros/kernel_objects.h"

enum ipc_buffer_access {
    IPC_BUFFER_READ = 1U << 0,
    IPC_BUFFER_WRITE = 1U << 1,
};

enum ipc_buffer_error {
    IPC_BUFFER_OK = 0,
    IPC_BUFFER_ERROR_ARGUMENT,
    IPC_BUFFER_ERROR_MESSAGE_FAULT,
    IPC_BUFFER_ERROR_INVARIANT,
};

enum ipc_buffer_error ipc_buffer_validate(
    struct micros_process_handle process,
    uint64_t user_address,
    uint32_t access
);

enum ipc_buffer_error ipc_buffer_snapshot(
    struct micros_process_handle process,
    uint64_t user_address,
    uint32_t access,
    struct ipc_message *message
);

enum ipc_buffer_error ipc_buffer_write(
    struct micros_process_handle process,
    uint64_t user_address,
    const struct ipc_message *message
);

#endif
