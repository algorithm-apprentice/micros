#ifndef MICROS_KERNEL_IPC_FILTER_RUNTIME_H
#define MICROS_KERNEL_IPC_FILTER_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/ipc/ipc_filter.h"

void micros_ipc_filter_runtime_initialize(void);

const struct micros_ipc_filter_registry *
micros_ipc_filter_runtime_registry(void);

struct micros_ipc_filter_registry *
micros_ipc_filter_runtime_authoritative_registry(void);

bool micros_ipc_filter_runtime_validate(void);

bool micros_ipc_filter_runtime_close_endpoint(micros_endpoint_t endpoint);

void micros_ipc_filter_runtime_check_alarms(uint64_t now_counter);

#endif
