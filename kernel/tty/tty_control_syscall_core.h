#ifndef MICROS_KERNEL_TTY_CONTROL_SYSCALL_CORE_H
#define MICROS_KERNEL_TTY_CONTROL_SYSCALL_CORE_H

#include "kernel/boot/bootstrap_control_internal.h"
#include "kernel/trap/syscall.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "micros/endpoint.h"

enum micros_tty_control_authority_result {
    MICROS_TTY_CONTROL_AUTHORITY_AUTHORIZED = 0,
    MICROS_TTY_CONTROL_AUTHORITY_UNAUTHORIZED,
    MICROS_TTY_CONTROL_AUTHORITY_INVARIANT,
};

enum micros_tty_control_authority_result
micros_tty_control_syscall_authority_resolve(
    const struct micros_tty_handoff_runtime_state *state,
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct micros_syscall_context *context
);

#endif
