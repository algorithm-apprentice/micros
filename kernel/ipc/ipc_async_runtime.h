#ifndef KERNEL_IPC_ASYNC_RUNTIME_H
#define KERNEL_IPC_ASYNC_RUNTIME_H

#include <stdbool.h>

#include "kernel/ipc/ipc_async.h"

void ipc_async_runtime_initialize(void);

const struct ipc_async_registry *ipc_async_runtime_registry(void);

struct ipc_async_registry *
ipc_async_runtime_authoritative_registry(void);

bool ipc_async_runtime_validate(void);

bool ipc_async_runtime_close_endpoint(endpoint_t endpoint);

#endif
