#ifndef IPC_RUNTIME_H
#define IPC_RUNTIME_H

#include <stddef.h>

#include "micros/endpoint.h"

enum micros_endpoint_error ipc_runtime_initialize(
    const struct micros_privilege_profile *profiles,
    size_t profile_count
);

const struct micros_endpoint_registry *ipc_runtime_registry(void);

enum micros_endpoint_error ipc_runtime_validate(void);

#endif
