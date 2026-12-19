#ifndef KERNEL_BOOTSTRAP_RUNTIME_H
#define KERNEL_BOOTSTRAP_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "kernel/boot/bootstrap_control_internal.h"
#include "kernel/boot/bootstrap_image.h"
#include "micros/syscall_abi.h"

struct micros_grant_registry;
struct vm_handoff_state;

struct micros_bootstrap_scheduler_policy {
    uint32_t service_id;
    uint8_t priority;
    bool preemptible;
    uint16_t reserved;
    uint64_t quantum_counter_ticks;
};

struct micros_bootstrap_runtime_config {
    const struct micros_bootstrap_manifest *manifest;
    const struct micros_bootstrap_expected_service *expected_services;
    size_t expected_service_count;
    const struct micros_bootstrap_image *images;
    size_t image_count;
    const struct micros_privilege_profile *profiles;
    size_t profile_count;
    const struct micros_bootstrap_scheduler_policy *policies;
    size_t policy_count;
    uint64_t scheduler_preemption_interval;
};

enum bootstrap_error bootstrap_runtime_prepare(
    const struct micros_bootstrap_runtime_config *config
);

enum bootstrap_error
bootstrap_runtime_publish_controller(void);

_Noreturn void bootstrap_runtime_launch(
    const struct micros_bootstrap_runtime_config *config
);

const struct bootstrap_control_state *
micros_bootstrap_runtime_state(void);

struct bootstrap_control_state *
bootstrap_runtime_authoritative_state(void);

enum bootstrap_error bootstrap_runtime_validate(void);

enum bootstrap_error
bootstrap_runtime_validate_vm_prepared(void);

bool bootstrap_runtime_is_active_controller(
    struct micros_process_handle process
);

_Noreturn void bootstrap_runtime_fail(
    enum bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    endpoint_t endpoint,
    uint64_t detail
);

void bootstrap_runtime_record_failure(
    enum bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    endpoint_t endpoint,
    uint64_t detail
);

void bootstrap_runtime_check_deadline_locked(uint64_t now);
void bootstrap_runtime_check_deadline(uint64_t now);

bool bootstrap_runtime_teardown_faulted_core_service(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_grant_registry *grants,
    const struct micros_hart *current_hart,
    struct micros_process_handle proc_handle,
    struct micros_thread_handle thread_handle,
    endpoint_t old_endpoint,
    uint8_t profile_id
);

void bootstrap_runtime_teardown_faulted_core_endpoint(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_grant_registry *grants,
    const struct micros_hart *current_hart,
    endpoint_t old_endpoint
);

enum syscall_abi_result bootstrap_runtime_reincarnate_core_service(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_grant_registry *grants,
    struct vm_handoff_state *vm,
    struct micros_hart *current_hart,
    endpoint_t old_endpoint,
    endpoint_t *new_endpoint_out
);

#endif
