#ifndef KERNEL_GRANT_SYSCALL_H
#define KERNEL_GRANT_SYSCALL_H

#include <stdbool.h>

#include "kernel/trap/syscall.h"

enum syscall_return
grant_handle_captured_user_ecall(
    struct hart *hart,
    struct trap_frame *frame,
    const struct syscall_context *context,
    const struct syscall_arguments *arguments
);

bool grant_try_bkl_free_ecall(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
