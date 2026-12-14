#ifndef MICROS_SERVERS_VM_DYNAMIC_RUNTIME_H
#define MICROS_SERVERS_VM_DYNAMIC_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/ipc.h"
#include "servers/vm/vm_service_core.h"

void micros_vm_dynamic_runtime_init(void);

bool micros_vm_dynamic_runtime_serve_user(
    struct micros_vm_service *service,
    const struct micros_ipc_message *request
);

bool micros_vm_dynamic_runtime_drain_faults(
    struct micros_vm_service *service
);

bool micros_vm_dynamic_runtime_release_exit(
    struct micros_vm_service *service,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation
);

bool micros_vm_dynamic_runtime_release_exec(
    struct micros_vm_service *service,
    micros_endpoint_t caller_endpoint
);

enum micros_vm_service_error micros_vm_dynamic_runtime_fork_clone(
    struct micros_vm_service *service,
    micros_endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    enum micros_vm_control_result *result_out
);

enum micros_vm_service_error micros_vm_dynamic_runtime_sync_rlimit(
    struct micros_vm_service *service,
    micros_endpoint_t target_endpoint,
    uint64_t rlim_as_bytes,
    uint64_t rlim_data_bytes,
    enum micros_vm_control_result *result_out
);

enum micros_vm_service_error micros_vm_dynamic_runtime_sync_sandbox(
    struct micros_vm_service *service,
    micros_endpoint_t target_endpoint,
    uint32_t sandbox_flags,
    uint32_t sandbox_promises,
    enum micros_vm_control_result *result_out
);

enum micros_vm_service_error micros_vm_dynamic_runtime_sync_cgroup(
    struct micros_vm_service *service,
    uint32_t sub_op,
    micros_endpoint_t target_endpoint,
    uint64_t arg1,
    uint64_t arg2,
    enum micros_vm_control_result *result_out,
    uint64_t outputs[4]
);

void micros_vm_dynamic_runtime_reset_rlimit(
    uint64_t load_token
);

#endif
