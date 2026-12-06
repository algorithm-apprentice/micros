#include "kernel/scheduler/sched_control_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/scheduler/sched_control_core.h"
#include "micros/bootstrap.h"
#include "micros/ipc.h"
#include "micros/ipc_core.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static struct micros_sched_control_state sched_control_state;

void micros_sched_control_runtime_reset(void)
{
    micros_sched_control_reset(&sched_control_state);
}

static enum micros_syscall_abi_result preflight_user_writable(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    size_t length
)
{
    size_t remaining = length;
    uint64_t virtual_cursor = user_address;

    if (
        user_address < MICROS_USER_VIRTUAL_BASE
        || length > MICROS_USER_VIRTUAL_END
        || user_address > MICROS_USER_VIRTUAL_END - length
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0) {
        uint64_t physical_address;
        uint32_t permissions;
        size_t contiguous;
        size_t chunk;
        enum micros_user_address_space_error error =
            micros_user_address_space_translate(
                caller_process,
                virtual_cursor,
                &physical_address,
                &permissions,
                &contiguous
            );

        if (
            error != MICROS_USER_ADDRESS_SPACE_OK
            || (permissions & MICROS_SV39_PERMISSION_WRITE) == 0
            || contiguous == 0
        ) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = remaining < contiguous ? remaining : contiguous;
        virtual_cursor += chunk;
        remaining -= chunk;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result copy_event_to_user(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    const struct micros_sched_quantum_event *event
)
{
    const uint8_t *src = (const uint8_t *)event;
    size_t remaining = sizeof(*event);
    uint64_t virtual_cursor = user_address;
    size_t offset = 0;
    enum micros_syscall_abi_result preflight = preflight_user_writable(
        caller_process,
        user_address,
        sizeof(*event)
    );

    if (preflight != MICROS_SYSCALL_ABI_OK) {
        return preflight;
    }
    while (remaining != 0) {
        uint64_t physical_address;
        uint32_t permissions;
        size_t contiguous;
        size_t chunk;
        uint8_t *dst;
        size_t index;
        enum micros_user_address_space_error error =
            micros_user_address_space_translate(
                caller_process,
                virtual_cursor,
                &physical_address,
                &permissions,
                &contiguous
            );

        if (
            error != MICROS_USER_ADDRESS_SPACE_OK
            || (permissions & MICROS_SV39_PERMISSION_WRITE) == 0
            || contiguous == 0
        ) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = remaining < contiguous ? remaining : contiguous;
        dst = (uint8_t *)(uintptr_t)physical_address;
        for (index = 0; index < chunk; ++index) {
            dst[index] = src[offset + index];
        }
        virtual_cursor += chunk;
        offset += chunk;
        remaining -= chunk;
    }
    return MICROS_SYSCALL_ABI_OK;
}

void micros_sched_control_check_thread_quantum(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
)
{
    struct micros_endpoint_registry *registry;
    struct micros_ipc_kernel_notification_plan plan;
    bool should_notify = false;
    enum micros_ipc_error ipc_error;

    if (objects == NULL) {
        objects = micros_kernel_object_runtime_authoritative_registry();
    }
    if (
        !sched_control_state.attached
        || objects == NULL
        || !micros_sched_control_thread_needs_quantum(
            &sched_control_state,
            objects,
            thread_handle
        )
    ) {
        return;
    }
    registry = micros_ipc_runtime_authoritative_registry();
    if (registry == NULL) {
        return;
    }
    ipc_error = micros_ipc_prepare_kernel_notification(
        registry,
        objects,
        sched_control_state.sched_endpoint,
        MICROS_KERNEL_EVENT_SCHED_NO_QUANTUM,
        &plan
    );
    if (ipc_error != MICROS_IPC_OK) {
        /* Failure agreement: SCHED is unreachable; restore kernel round-robin */
        (void)micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            sched_control_state.sched_process,
            true
        );
        return;
    }
    micros_ipc_commit_kernel_notification_prevalidated(
        registry,
        objects,
        &plan
    );
    (void)micros_sched_control_on_thread_quantum(
        &sched_control_state,
        objects,
        thread_handle,
        &should_notify
    );
}

void micros_sched_control_runtime_timer_tick(void)
{
    struct micros_kernel_objects *objects;
    struct micros_endpoint_registry *registry;
    struct micros_ipc_kernel_notification_plan plan;
    bool should_balance = false;

    if (!sched_control_state.attached) {
        return;
    }
    micros_sched_control_on_timer_tick(&sched_control_state, &should_balance);
    if (!should_balance) {
        return;
    }
    objects = micros_kernel_object_runtime_authoritative_registry();
    registry = micros_ipc_runtime_authoritative_registry();
    if (objects == NULL || registry == NULL) {
        return;
    }
    if (
        micros_ipc_prepare_kernel_notification(
            registry,
            objects,
            sched_control_state.sched_endpoint,
            MICROS_KERNEL_EVENT_SCHED_BALANCE,
            &plan
        ) != MICROS_IPC_OK
    ) {
        (void)micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            sched_control_state.sched_process,
            true
        );
        return;
    }
    micros_ipc_commit_kernel_notification_prevalidated(
        registry,
        objects,
        &plan
    );
}

enum micros_syscall_return micros_sched_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    const struct micros_endpoint_registry *registry =
        micros_ipc_runtime_registry();
    struct micros_sched_control_request request;
    enum micros_syscall_abi_result result;

    (void)hart;
    if (
        frame == NULL
        || context == NULL
        || arguments == NULL
        || objects == NULL
        || registry == NULL
        || context->process.slot >= MICROS_PROCESS_CAPACITY
    ) {
        if (frame != NULL) {
            frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
        }
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    result = micros_sched_control_decode(arguments, &request);
    if (result != MICROS_SYSCALL_ABI_OK) {
        frame->a0 = (uint64_t)(int64_t)result;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }

    switch (request.command) {
    case MICROS_SCHED_CONTROL_ATTACH: {
        const struct micros_process *caller =
            &objects->processes[context->process.slot];

        result = micros_sched_control_attach(
            &sched_control_state,
            objects,
            registry,
            context->process,
            caller->primary_endpoint,
            request.balance_interval_ticks
        );
        break;
    }
    case MICROS_SCHED_CONTROL_SET_POLICY:
        result = micros_sched_control_set_policy(
            &sched_control_state,
            objects,
            registry,
            context->process,
            request.target_endpoint,
            request.priority,
            request.quantum_counter_ticks,
            request.flags
        );
        break;
    case MICROS_SCHED_CONTROL_POLL_EVENT: {
        struct micros_sched_quantum_event event;

        result = micros_sched_control_peek_event(
            &sched_control_state,
            objects,
            registry,
            context->process,
            &event
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            result = copy_event_to_user(
                context->process,
                request.user_buffer,
                &event
            );
            if (result == MICROS_SYSCALL_ABI_OK) {
                result = micros_sched_control_pop_event(
                    &sched_control_state,
                    objects,
                    registry,
                    context->process
                );
            }
        }
        break;
    }
    case MICROS_SCHED_CONTROL_DETACH:
        result = micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            context->process,
            false
        );
        break;
    default:
        result = MICROS_SYSCALL_ABI_ARGUMENT;
        break;
    }

    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}
