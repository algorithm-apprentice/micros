#ifndef KERNEL_SYSCALL_H
#define KERNEL_SYSCALL_H

#include "micros/kernel_objects.h"
#include "micros/syscall_abi.h"

struct hart;
struct trap_frame;

enum syscall_return {
    SYSCALL_RETURN_NORMAL = 0,
    SYSCALL_RETURN_CAPTURED,
};

struct syscall_context {
    struct kernel_objects *objects;
    struct hart_handle hart;
    struct thread_handle current;
    struct process_handle process;
};

enum syscall_return syscall_handle_user_ecall(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
