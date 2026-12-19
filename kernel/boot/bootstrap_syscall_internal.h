#ifndef KERNEL_BOOTSTRAP_SYSCALL_INTERNAL_H
#define KERNEL_BOOTSTRAP_SYSCALL_INTERNAL_H

#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/boot/bootstrap_syscall.h"

_Noreturn void bootstrap_syscall_fail_active_bootstrap(
    struct hart *hart,
    struct trap_frame *frame,
    enum bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    endpoint_t endpoint
);

enum syscall_return bootstrap_syscall_return_result(
    struct trap_frame *frame,
    enum syscall_abi_result result
);

enum syscall_abi_result bootstrap_syscall_map_bootstrap_error(
    enum bootstrap_error error,
    bool endpoint_identity
);

bool bootstrap_syscall_root_is_owned(
    const struct bootstrap_binding *binding
);

bool bootstrap_syscall_role_gate_ready(
    const struct bootstrap_control_state *state,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    uint32_t service_id,
    bool release
);

enum syscall_return bootstrap_syscall_handle_console_begin(
    struct hart *hart,
    struct trap_frame *frame,
    const struct syscall_context *context,
    const struct bootstrap_control_request *request,
    struct bootstrap_control_state *state,
    struct endpoint_registry *registry
);

enum syscall_return bootstrap_syscall_handle_release(
    struct hart *hart,
    struct trap_frame *frame,
    const struct syscall_context *context,
    const struct bootstrap_control_request *request,
    struct bootstrap_control_state *state,
    struct endpoint_registry *registry
);

#endif
