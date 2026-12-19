#ifndef KERNEL_IPC_BUFFER_INTERNAL_H
#define KERNEL_IPC_BUFFER_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "micros/ipc_buffer.h"

struct ipc_buffer_chunk {
    uint64_t physical_address;
    size_t size;
};

struct ipc_buffer_plan {
    struct ipc_buffer_chunk chunks[2];
    size_t chunk_count;
};

enum ipc_buffer_error ipc_buffer_prepare_write(
    struct micros_process_handle process,
    uint64_t user_address,
    struct ipc_buffer_plan *plan
);

void ipc_buffer_commit_write(
    const struct ipc_buffer_plan *plan,
    const struct ipc_message *message
);

#endif
