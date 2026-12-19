#include "kernel/trap/syscall_internal.h"

#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_syscall.h"
#include "kernel/device/device_syscall.h"
#include "kernel/grant/grant_ext_syscall.h"
#include "kernel/grant/grant_syscall.h"
#include "kernel/ipc/ipc_async_syscall.h"
#include "kernel/ipc/ipc_filter_syscall.h"
#include "kernel/ipc/ipc_syscall.h"
#include "kernel/irq/irq_syscall.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/platform/platform_control_syscall.h"
#include "kernel/pm/pm_control_syscall.h"
#include "kernel/scheduler/sched_control_syscall.h"
#include "kernel/thread/thread_control_syscall.h"
#include "kernel/tty/tty_control_syscall.h"
#include "kernel/vm/vm_dynamic_syscall.h"
#include "kernel/vm/vm_handoff_syscall.h"
#include "micros/kernel_object_runtime.h"
#include "micros/signal.h"
#ifdef MICROS_BUILD_MFS_ROOT
#include "kernel/vm/vm_file_syscall.h"
#endif
#include "tests/qemu/bootstrap_command_work.h"
#include "tests/qemu/vm_command_work.h"

static struct syscall_arguments capture_arguments(
    const struct micros_trap_frame *frame
)
{
    return (struct syscall_arguments){
        .a0 = frame->a0,
        .a1 = frame->a1,
        .a2 = frame->a2,
        .a3 = frame->a3,
        .a4 = frame->a4,
        .a5 = frame->a5,
        .a6 = frame->a6,
        .a7 = frame->a7,
    };
}

static enum micros_syscall_return syscall_dispatch_operation(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    switch (arguments->a7) {
    case SYSCALL_ABI_SEND:
    case SYSCALL_ABI_SENDNB:
    case SYSCALL_ABI_RECEIVE:
    case SYSCALL_ABI_CALL:
    case SYSCALL_ABI_REPLY:
    case SYSCALL_ABI_REPLY_RECEIVE:
    case SYSCALL_ABI_NOTIFY:
        return ipc_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_SENDA:
        return ipc_async_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_IPC_FILTER:
        return ipc_filter_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_GRANT_CREATE:
    case SYSCALL_ABI_GRANT_REVOKE:
    case SYSCALL_ABI_GRANT_COPY_FROM:
    case SYSCALL_ABI_GRANT_COPY_TO:
    case SYSCALL_ABI_GRANT_VALIDATE:
        return grant_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_GRANT_EXT:
        return grant_ext_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_BOOTSTRAP_CONTROL:
        return MICROS_BOOT02_DISPATCH(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_VM_HANDOFF:
        return MICROS_VM01_DISPATCH(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_PM_CONTROL:
        return pm_control_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_TTY_CONTROL:
        return tty_control_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
    case SYSCALL_ABI_SCHED_CONTROL:
        return sched_control_handle_captured_user_ecall(
            hart,
            frame,
            context,
            arguments
        );
#ifdef MICROS_BUILD_MFS_ROOT
    case SYSCALL_ABI_VM_FILE:
        return vm_file_syscall_handle(hart, frame, arguments, context);
#endif
    case SYSCALL_ABI_VM_DYNAMIC:
        return vm_dynamic_syscall_handle(hart, frame, arguments, context);
    case SYSCALL_ABI_IRQ_CONTROL:
        return irq_handle_captured_user_ecall(hart, frame, context, arguments);
    case SYSCALL_ABI_THREAD_CONTROL:
        return thread_control_handle_captured_user_ecall(
            hart, frame, context, arguments
        );
    case SYSCALL_ABI_PLATFORM_CONTROL:
        return platform_control_handle_captured_user_ecall(
            hart, frame, context, arguments
        );
    case SYSCALL_ABI_DEVICE_CONTROL:
        return device_control_handle_captured_user_ecall(
            hart, frame, context, arguments
        );
    default:
        frame->a0 =
            (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
        return SYSCALL_RETURN_NORMAL;
    }
}

static bool syscall_try_trace_entry(
    struct micros_hart *hart,
    const struct micros_trap_frame *frame
)
{
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct micros_hart_handle hart_handle;
    struct micros_thread_handle current;
    struct micros_thread *thread;

    if (objects == NULL || hart == NULL) {
        return false;
    }
    hart_handle = kernel_object_runtime_hart_handle(hart);
    if (
        hart_handle.slot >= HART_CAPACITY
        || hart != &objects->harts[hart_handle.slot]
        || hart_current_thread(objects, hart_handle, &current)
            != KERNEL_OBJECT_OK
        || current.slot >= THREAD_CAPACITY
        || objects->threads[current.slot].slot_state != KERNEL_OBJECT_SLOT_LIVE
        || objects->threads[current.slot].generation != current.generation
    ) {
        return false;
    }
    thread = &objects->threads[current.slot];
    if ((thread->syscall_trace_flags & THREAD_TRACE_SYSCALL_IN_CALL) != 0U) {
        thread->syscall_trace_flags &= (uint8_t)~THREAD_TRACE_SYSCALL_IN_CALL;
        if ((thread->syscall_trace_flags & THREAD_TRACE_SYSCALL_ARMED) != 0U) {
            thread->syscall_trace_flags |= THREAD_TRACE_SYSCALL_EXIT_PENDING;
        }
        return false;
    }
    if ((thread->syscall_trace_flags & THREAD_TRACE_SYSCALL_ARMED) == 0U) {
        return false;
    }
    thread->user_context.sepc = frame->sepc;
    thread->syscall_trace_flags |= THREAD_TRACE_SYSCALL_ENTRY_STOP;
    if (
        !vm_dynamic_enqueue_pm_fault(
            thread->owner, current, MICROS_FAULT_CAUSE_SYSCALL_ENTRY
        )
    ) {
        thread->syscall_trace_flags &= (uint8_t)~THREAD_TRACE_SYSCALL_ENTRY_STOP;
        return false;
    }
    return true;
}

enum micros_syscall_return syscall_handle_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct micros_syscall_context context;
    struct syscall_arguments arguments;

    if (hart == NULL || frame == NULL) {
        syscall_panic_syscall(hart, frame, "syscall-argument");
    }
    if (frame->sepc > UINT64_MAX - 4) {
        syscall_panic_syscall(hart, frame, "syscall-sepc-overflow");
    }
    if (syscall_try_trace_entry(hart, frame)) {
        return SYSCALL_RETURN_CAPTURED;
    }
    arguments = capture_arguments(frame);
    frame->sepc += 4;
    if (!syscall_decode_controls(frame, &arguments)) {
        return SYSCALL_RETURN_NORMAL;
    }
    syscall_resolve_context(hart, frame, &arguments, &context);
    return syscall_dispatch_operation(hart, frame, &context, &arguments);
}
