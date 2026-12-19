#ifndef KERNEL_IPC_RUNTIME_INTERNAL_H
#define KERNEL_IPC_RUNTIME_INTERNAL_H

#include "micros/ipc_runtime.h"

struct micros_endpoint_registry *
ipc_runtime_authoritative_registry(void);

#endif
