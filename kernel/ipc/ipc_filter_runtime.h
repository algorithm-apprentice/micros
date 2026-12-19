#ifndef KERNEL_IPC_FILTER_RUNTIME_H
#define KERNEL_IPC_FILTER_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/ipc/ipc_filter.h"

void ipc_filter_runtime_initialize(void);

const struct ipc_filter_registry *
ipc_filter_runtime_registry(void);

struct ipc_filter_registry *
ipc_filter_runtime_authoritative_registry(void);

bool ipc_filter_runtime_validate(void);

bool ipc_filter_runtime_close_endpoint(endpoint_t endpoint);

void ipc_filter_runtime_check_alarms(uint64_t now_counter);

#endif
