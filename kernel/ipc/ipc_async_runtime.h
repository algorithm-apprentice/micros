#ifndef MICROS_KERNEL_IPC_ASYNC_RUNTIME_H
#define MICROS_KERNEL_IPC_ASYNC_RUNTIME_H

#include <stdbool.h>

#include "kernel/ipc/ipc_async.h"

void micros_ipc_async_runtime_initialize(void);

const struct micros_ipc_async_registry *micros_ipc_async_runtime_registry(void);

struct micros_ipc_async_registry *
micros_ipc_async_runtime_authoritative_registry(void);

bool micros_ipc_async_runtime_validate(void);

bool micros_ipc_async_runtime_close_endpoint(micros_endpoint_t endpoint);

#endif
