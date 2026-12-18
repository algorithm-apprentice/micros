#include "kernel/ipc/ipc_syscall.h"
#include "tests/qemu/selected_ipc_work.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/ipc/ipc_async.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "lib/runtime/memory.h"
#include "micros/ipc_abi.h"
#include "micros/ipc_buffer.h"
#include "micros/ipc_core.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/scheduler.h"
#include "micros/scheduler_core.h"
#include "micros/user_execution.h"

struct ipc_syscall_request {
    uint64_t operation;
    micros_endpoint_t endpoint;
    micros_endpoint_t source;
    uint64_t token;
    uint64_t event_mask;
    uintptr_t primary_buffer;
    uintptr_t receive_buffer;
    struct micros_ipc_message message;
};

static _Noreturn void ipc_syscall_panic(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const char *reason
)
{
    MICROS_TRAP_PANIC(hart == NULL ? 0U : hart->hardware_id, reason, frame);
}

static enum micros_syscall_return ipc_syscall_return_abi_error(
    struct micros_trap_frame *frame,
    enum micros_ipc_abi_result result
)
{
    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}

static enum micros_ipc_abi_result ipc_syscall_map_buffer_error(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_ipc_buffer_error error
)
{
    switch (error) {
    case MICROS_IPC_BUFFER_OK:
        return MICROS_IPC_ABI_OK;
    case MICROS_IPC_BUFFER_ERROR_ARGUMENT:
    case MICROS_IPC_BUFFER_ERROR_MESSAGE_FAULT:
        return MICROS_IPC_ABI_MESSAGE_FAULT;
    case MICROS_IPC_BUFFER_ERROR_INVARIANT:
        ipc_syscall_panic(hart, frame, "ipc-buffer-invariant");
    }
    ipc_syscall_panic(hart, frame, "ipc-buffer-result");
}

static bool capture_endpoint(uint64_t value, micros_endpoint_t *endpoint)
{
    if (value > UINT32_MAX) {
        return false;
    }
    *endpoint = (micros_endpoint_t)value;
    return true;
}

static enum micros_ipc_abi_result ipc_syscall_preflight_request(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct micros_process_handle process,
    const struct micros_syscall_arguments *arguments,
    struct ipc_syscall_request *request
)
{
    enum micros_ipc_buffer_error buffer_error;

    request->operation = arguments->a7;
    request->token = arguments->a0;
    request->event_mask = arguments->a1;
    request->primary_buffer = (uintptr_t)arguments->a1;
    request->receive_buffer = (uintptr_t)arguments->a3;
    switch (request->operation) {
    case MICROS_IPC_ABI_SEND:
    case MICROS_IPC_ABI_SENDNB:
        if (
            arguments->a2 != 0U
            || arguments->a3 != 0U
            || !capture_endpoint(arguments->a0, &request->endpoint)
        ) {
            return MICROS_IPC_ABI_ARGUMENT;
        }
        buffer_error = micros_ipc_buffer_snapshot(
            process, arguments->a1, MICROS_IPC_BUFFER_READ, &request->message
        );
        return ipc_syscall_map_buffer_error(hart, frame, buffer_error);
    case MICROS_IPC_ABI_RECEIVE:
        if (
            arguments->a2 != 0U
            || arguments->a3 != 0U
            || !capture_endpoint(arguments->a0, &request->source)
        ) {
            return MICROS_IPC_ABI_ARGUMENT;
        }
        buffer_error = micros_ipc_buffer_validate(
            process, arguments->a1, MICROS_IPC_BUFFER_WRITE
        );
        return ipc_syscall_map_buffer_error(hart, frame, buffer_error);
    case MICROS_IPC_ABI_CALL:
        if (
            arguments->a2 != 0U
            || arguments->a3 != 0U
            || !capture_endpoint(arguments->a0, &request->endpoint)
        ) {
            return MICROS_IPC_ABI_ARGUMENT;
        }
        buffer_error = micros_ipc_buffer_snapshot(
            process,
            arguments->a1,
            MICROS_IPC_BUFFER_READ | MICROS_IPC_BUFFER_WRITE,
            &request->message
        );
        return ipc_syscall_map_buffer_error(hart, frame, buffer_error);
    case MICROS_IPC_ABI_REPLY:
        if (arguments->a2 != 0U || arguments->a3 != 0U) {
            return MICROS_IPC_ABI_ARGUMENT;
        }
        buffer_error = micros_ipc_buffer_snapshot(
            process, arguments->a1, MICROS_IPC_BUFFER_READ, &request->message
        );
        return ipc_syscall_map_buffer_error(hart, frame, buffer_error);
    case MICROS_IPC_ABI_REPLY_RECEIVE:
        if (!capture_endpoint(arguments->a2, &request->source)) {
            return MICROS_IPC_ABI_ARGUMENT;
        }
        buffer_error = micros_ipc_buffer_snapshot(
            process, arguments->a1, MICROS_IPC_BUFFER_READ, &request->message
        );
        if (buffer_error != MICROS_IPC_BUFFER_OK) {
            return ipc_syscall_map_buffer_error(hart, frame, buffer_error);
        }
        buffer_error = micros_ipc_buffer_validate(
            process, arguments->a3, MICROS_IPC_BUFFER_WRITE
        );
        return ipc_syscall_map_buffer_error(hart, frame, buffer_error);
    case MICROS_IPC_ABI_NOTIFY:
        if (
            arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a1 == 0U
            || !capture_endpoint(arguments->a0, &request->endpoint)
        ) {
            return MICROS_IPC_ABI_ARGUMENT;
        }
        return MICROS_IPC_ABI_OK;
    default:
        return MICROS_IPC_ABI_ARGUMENT;
    }
}

static enum micros_ipc_error ipc_syscall_execute_portable(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct ipc_syscall_request *request
)
{
    switch (request->operation) {
    case MICROS_IPC_ABI_SEND:
        return micros_ipc_send(registry, objects, thread, request->endpoint, &request->message);
    case MICROS_IPC_ABI_SENDNB:
        return micros_ipc_sendnb(registry, objects, thread, request->endpoint, &request->message);
    case MICROS_IPC_ABI_RECEIVE:
        return micros_ipc_receive_with_async(
            registry,
            micros_ipc_async_runtime_authoritative_registry(),
            objects,
            thread,
            request->source,
            request->primary_buffer
        );
    case MICROS_IPC_ABI_CALL:
        return micros_ipc_call(
            registry,
            objects,
            thread,
            request->endpoint,
            &request->message,
            request->primary_buffer
        );
    case MICROS_IPC_ABI_REPLY:
        return micros_ipc_reply(registry, objects, thread, request->token, &request->message);
    case MICROS_IPC_ABI_REPLY_RECEIVE:
        return micros_ipc_reply_receive_with_async(
            registry,
            micros_ipc_async_runtime_authoritative_registry(),
            objects,
            thread,
            request->token,
            &request->message,
            request->source,
            request->receive_buffer
        );
    case MICROS_IPC_ABI_NOTIFY:
        return micros_ipc_notify(registry, objects, thread, request->endpoint, request->event_mask);
    default:
        return MICROS_IPC_ERROR_INVARIANT;
    }
}

static bool operation_stages_immediate_completion(uint64_t operation)
{
    return (
        operation == MICROS_IPC_ABI_SEND
        || operation == MICROS_IPC_ABI_SENDNB
        || operation == MICROS_IPC_ABI_REPLY
        || operation == MICROS_IPC_ABI_NOTIFY
    );
}

static void begin_current_guard(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct micros_scheduler_current_ipc_guard *guard
)
{
    if (
        micros_user_execution_store_context(
            context->current,
            (const struct micros_user_context *)frame
        ) != MICROS_USER_EXECUTION_OK
        || micros_scheduler_begin_current_ipc(
            context->objects,
            context->hart,
            guard
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        ipc_syscall_panic(hart, frame, "ipc-guard-begin");
    }
}

static enum micros_syscall_return rollback_current_error(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct micros_scheduler_current_ipc_guard *guard,
    enum micros_ipc_error ipc_error
)
{
    uint64_t abi_result;

    if (
        micros_scheduler_rollback_current_ipc(context->objects, guard)
            != MICROS_KERNEL_OBJECT_OK
        || !micros_ipc_abi_map_error(ipc_error, &abi_result)
    ) {
        ipc_syscall_panic(hart, frame, "ipc-portable-invariant");
    }
    frame->a0 = abi_result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}

static void stage_immediate_completion(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    uint64_t operation
)
{
    struct micros_thread *thread;

    if (!operation_stages_immediate_completion(operation)) {
        return;
    }
    thread = &context->objects->threads[context->current.slot];
    if (thread->runtime_flags == 0U) {
        if (thread->ipc_delivery_pending) {
            ipc_syscall_panic(hart, frame, "ipc-success-completion");
        }
        ipc_stage_no_message_completion(thread, MICROS_IPC_OK);
    } else if (
        operation != MICROS_IPC_ABI_SEND
        || thread->runtime_flags != MICROS_THREAD_RTS_IPC_SEND
    ) {
        ipc_syscall_panic(hart, frame, "ipc-success-state");
    }
}

enum micros_syscall_return micros_ipc_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct micros_endpoint_registry *registry;
    struct micros_scheduler_current_ipc_guard guard;
    struct ipc_syscall_request request;
    enum micros_ipc_abi_result preflight_result;
    enum micros_ipc_error ipc_error;
    uint64_t rq_mask;

    registry = micros_ipc_runtime_authoritative_registry();
    if (registry == NULL) {
        ipc_syscall_panic(hart, frame, "ipc-runtime-not-initialized");
    }
    MICROS_IPC01_SYSCALL_BEGIN(arguments->a7, context->current);
    preflight_result = ipc_syscall_preflight_request(
        hart, frame, context->process, arguments, &request
    );
    if (preflight_result != MICROS_IPC_ABI_OK) {
        MICROS_IPC01_SYSCALL_END(false);
        return ipc_syscall_return_abi_error(frame, preflight_result);
    }
    if (
        (request.operation == MICROS_IPC_ABI_REPLY
            || request.operation == MICROS_IPC_ABI_REPLY_RECEIVE)
        && micros_bootstrap_runtime_is_active_controller(context->process)
    ) {
        MICROS_IPC01_SYSCALL_END(false);
        return ipc_syscall_return_abi_error(frame, MICROS_IPC_ABI_UNAUTHORIZED);
    }
    (void)micros_runtime_memset(&guard, 0, sizeof(guard));
    rq_mask = micros_smp_online_slot_mask();
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_rq_lock_mask(rq_mask);
    begin_current_guard(hart, frame, context, &guard);
    ipc_error = ipc_syscall_execute_portable(
        registry, context->objects, context->current, &request
    );
    if (ipc_error != MICROS_IPC_OK) {
        enum micros_syscall_return result =
            rollback_current_error(hart, frame, context, &guard, ipc_error);

        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        MICROS_IPC01_SYSCALL_END(false);
        return result;
    }
    stage_immediate_completion(hart, frame, context, request.operation);
    if (micros_scheduler_commit_current_ipc(context->objects, &guard) != MICROS_KERNEL_OBJECT_OK) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        ipc_syscall_panic(hart, frame, "ipc-guard-commit");
    }
    micros_smp_rq_unlock_mask(rq_mask);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    MICROS_IPC01_SYSCALL_END(true);
    return MICROS_SYSCALL_RETURN_CAPTURED;
}
