#ifndef MICROS_SERVERS_VM_DYNAMIC_RUNTIME_H
#define MICROS_SERVERS_VM_DYNAMIC_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/ipc.h"
#include "servers/vm/vm_service_core.h"

void vm_dynamic_runtime_init(void);

bool vm_dynamic_runtime_serve_user(
    struct vm_service *service,
    const struct ipc_message *request
);

bool vm_dynamic_runtime_drain_faults(
    struct vm_service *service
);

bool vm_dynamic_runtime_release_exit(
    struct vm_service *service,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation
);

bool vm_dynamic_runtime_release_exec(
    struct vm_service *service,
    endpoint_t caller_endpoint
);

enum vm_service_error vm_dynamic_runtime_fork_clone(
    struct vm_service *service,
    endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    enum vm_control_result *result_out
);

enum vm_service_error vm_dynamic_runtime_sync_rlimit(
    struct vm_service *service,
    endpoint_t target_endpoint,
    uint64_t rlim_as_bytes,
    uint64_t rlim_data_bytes,
    enum vm_control_result *result_out
);

enum vm_service_error vm_dynamic_runtime_sync_sandbox(
    struct vm_service *service,
    endpoint_t target_endpoint,
    uint32_t sandbox_flags,
    uint32_t sandbox_promises,
    enum vm_control_result *result_out
);

enum vm_service_error vm_dynamic_runtime_sync_cgroup(
    struct vm_service *service,
    uint32_t sub_op,
    endpoint_t target_endpoint,
    uint64_t arg1,
    uint64_t arg2,
    enum vm_control_result *result_out,
    uint64_t outputs[4]
);

void vm_dynamic_runtime_reset_rlimit(
    uint64_t load_token
);

enum vm_service_error vm_dynamic_runtime_cow_break(
    struct vm_service *service,
    endpoint_t target_endpoint,
    uint64_t virtual_address,
    enum vm_control_result *result_out
);

#endif
