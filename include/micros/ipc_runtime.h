#ifndef IPC_RUNTIME_H
#define IPC_RUNTIME_H

#include <stddef.h>

#include "micros/endpoint.h"

enum endpoint_error ipc_runtime_initialize(
    const struct privilege_profile *profiles,
    size_t profile_count
);

const struct endpoint_registry *ipc_runtime_registry(void);

enum endpoint_error ipc_runtime_validate(void);

#endif
