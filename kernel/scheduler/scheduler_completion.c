#include "kernel/scheduler/scheduler_runtime_internal.h"
#include "tests/qemu/selected_ipc_work.h"

#include "micros/ipc_abi.h"
#include "micros/ipc_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "micros/vm_dynamic.h"
#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/trap/trap_internal.h"
#include "kernel/vm/vm_dynamic_syscall.h"
#include "lib/runtime/memory.h"

_Static_assert(sizeof(struct scheduler_completion_commit) <= 256, "selected completion storage is bounded");

static enum scheduler_completion_error
preflight_selected_completion(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle selected,
    struct scheduler_completion_commit *completion
)
{
    const struct micros_endpoint_registry *registry;
    const struct micros_thread *resolved;
    struct micros_thread_handle request_caller = {0U, 0U};
    enum ipc_buffer_error buffer_error;

    if (
        objects == NULL
        || completion == NULL
        || thread_resolve(objects, selected, &resolved)
            != KERNEL_OBJECT_OK
    ) {
        return SCHEDULER_COMPLETION_INVARIANT;
    }
    completion->pending = false;
    if (!resolved->ipc_delivery_pending) {
        return resolved->ipc_receive_buffer == 0U
            ? SCHEDULER_COMPLETION_OK
            : SCHEDULER_COMPLETION_INVARIANT;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    if (!resolved->ipc_delivery_pending) {
        bool clear = resolved->ipc_receive_buffer == 0U;

        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        return clear ? SCHEDULER_COMPLETION_OK : SCHEDULER_COMPLETION_INVARIANT;
    }
    MICROS_IPC01_COMPLETION_BEGIN(selected);
    registry = ipc_runtime_registry();
    if (
        registry == NULL
        || (resolved->ipc_inbound_message.reply_token != 0U
            && !endpoint_select_staged_request(
                registry, objects, selected, &request_caller
            ))
        || !ipc_abi_map_error(
            resolved->ipc_staged_result,
            &completion->abi_result
        )
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        MICROS_IPC01_COMPLETION_END(false, 0, 0, 0);
        return SCHEDULER_COMPLETION_INVARIANT;
    }
    completion->pending = true;
    completion->thread = &objects->threads[selected.slot];
    completion->request_caller = request_caller.generation == 0U
        ? NULL : &objects->threads[request_caller.slot];
    completion->owner = resolved->owner;
    completion->receive_buffer = resolved->ipc_receive_buffer;
    (void)micros_runtime_memcpy(
        &completion->message,
        &resolved->ipc_inbound_message,
        sizeof(completion->message)
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    if (completion->receive_buffer == 0) {
        MICROS_IPC01_COMPLETION_END(true, completion->abi_result, 0, completion->message.reply_token);
        return SCHEDULER_COMPLETION_OK;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    buffer_error = ipc_buffer_prepare_write(
        completion->owner,
        completion->receive_buffer,
        &completion->buffer_plan
    );
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (buffer_error == IPC_BUFFER_ERROR_MESSAGE_FAULT) {
        MICROS_IPC01_COMPLETION_END(false, 0, 0, 0);
        return SCHEDULER_COMPLETION_INVALID_BUFFER;
    }
    MICROS_IPC01_COMPLETION_END(
        buffer_error == IPC_BUFFER_OK, completion->abi_result,
        buffer_error == IPC_BUFFER_OK ? completion->buffer_plan.chunk_count : 0U,
        completion->message.reply_token
    );
    return buffer_error == IPC_BUFFER_OK
        ? SCHEDULER_COMPLETION_OK
        : SCHEDULER_COMPLETION_INVARIANT;
}

static enum scheduler_completion_error commit_selected_completion(
    struct scheduler_runtime_context *runtime,
    const struct micros_hart *hart,
    struct scheduler_completion_commit *completion
)
{
    size_t slot = scheduler_runtime_hart_slot(hart);

    if (completion == NULL) {
        return SCHEDULER_COMPLETION_INVARIANT;
    }
    if (!completion->pending) {
        return SCHEDULER_COMPLETION_OK;
    }
    if (completion->receive_buffer != 0) {
        enum ipc_buffer_error buffer_error;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        buffer_error = ipc_buffer_prepare_write(
            completion->owner,
            completion->receive_buffer,
            &completion->buffer_plan
        );
        if (buffer_error != IPC_BUFFER_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return buffer_error == IPC_BUFFER_ERROR_MESSAGE_FAULT
                ? SCHEDULER_COMPLETION_INVALID_BUFFER
                : SCHEDULER_COMPLETION_INVARIANT;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        ipc_buffer_commit_write(
            &completion->buffer_plan,
            &completion->message
        );
    } else {
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    }
    if (completion->request_caller != NULL) {
        completion->request_caller->ipc_reply_phase = IPC_REPLY_PHASE_RETURNED;
        completion->request_caller->ipc_request_receiver = (struct micros_thread_handle){0, 0};
    }
    runtime->selected_context[slot].a0 = completion->abi_result;
    scheduler_runtime_copy_user_context(
        &completion->thread->user_context,
        &runtime->selected_context[slot]
    );
    completion->thread->ipc_receive_buffer = 0;
    completion->thread->ipc_delivery_pending = false;
    scheduler_runtime_clear_bytes(
        &completion->thread->ipc_inbound_message,
        sizeof(completion->thread->ipc_inbound_message)
    );
    completion->thread->ipc_staged_result = IPC_OK;
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    if (completion->receive_buffer != 0) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    return SCHEDULER_COMPLETION_OK;
}

static _Noreturn void panic_completion(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum scheduler_completion_error error
)
{
    scheduler_runtime_panic_scheduler_invariant(
        hart,
        error == SCHEDULER_COMPLETION_INVALID_BUFFER
            ? "invalid-bootstrap-ipc-buffer"
            : "scheduler-ipc-completion",
        frame
    );
}

static uint64_t find_unwritable_buffer_page(
    struct micros_process_handle owner,
    uint64_t receive_buffer
)
{
    uint64_t current = receive_buffer;
    size_t remaining = sizeof(struct ipc_message);

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    while (remaining != 0U) {
        uint64_t physical_address = 0U;
        uint32_t permissions = 0U;
        size_t contiguous = 0U;
        size_t chunk;

        if (
            user_address_space_translate(
                owner, current, &physical_address, &permissions, &contiguous
            ) != USER_ADDRESS_SPACE_OK
            || (permissions & SV39_PERMISSION_WRITE) == 0U
            || contiguous == 0U
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return current;
        }
        chunk = contiguous < remaining ? contiguous : remaining;
        current += chunk;
        remaining -= chunk;
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return receive_buffer;
}

bool scheduler_runtime_preflight_completion(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle selected,
    struct scheduler_completion_commit *completion,
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    enum scheduler_completion_error error =
        preflight_selected_completion(
            objects,
            selected,
            completion
        );

    if (error == SCHEDULER_COMPLETION_OK) {
        return true;
    }
    if (error == SCHEDULER_COMPLETION_INVALID_BUFFER && objects != NULL) {
        struct micros_thread *thread = &objects->threads[selected.slot];
        const struct micros_process *process = NULL;
        bool can_route = false;
        struct micros_process_handle owner = {0, 0};
        uint64_t receive_buffer = 0U;
        uint64_t user_sepc = 0U;

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        if (
            selected.slot < THREAD_CAPACITY
            && thread->slot_state == KERNEL_OBJECT_SLOT_LIVE
            && thread->generation == selected.generation
            && thread->ipc_delivery_pending
            && thread->ipc_inbound_message.reply_token == 0U
            && process_resolve(objects, thread->owner, &process)
                == KERNEL_OBJECT_OK
            && process->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
        ) {
            can_route = true;
            owner = thread->owner;
            receive_buffer = thread->ipc_receive_buffer;
            user_sepc = thread->user_context.sepc;
        }
        smp_domain_lock_release(LOCK_DOMAIN_IPC);

        if (can_route) {
            uint64_t fault_va = find_unwritable_buffer_page(owner, receive_buffer);

            /* Application sibling thread whose dynamic stack/heap IPC receive buffer became
             * COW read-only after fork() (or unmapped/mprotected): route to VM to COW-split
             * or fault cleanly instead of panicking the kernel. */
            if (
                vm_dynamic_address_is_valid(fault_va)
                && vm_dynamic_enqueue_vm_fault(
                    owner,
                    selected,
                    fault_va,
                    user_sepc,
                    MICROS_EXCEPTION_STORE_PAGE_FAULT
                )
            ) {
                return false;
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
            thread->ipc_receive_buffer = 0U;
            thread->ipc_delivery_pending = false;
            scheduler_runtime_clear_bytes(
                &thread->ipc_inbound_message, sizeof(thread->ipc_inbound_message)
            );
            thread->ipc_staged_result = IPC_OK;
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            if (
                vm_dynamic_enqueue_pm_fault(
                    owner, selected, MICROS_EXCEPTION_STORE_PAGE_FAULT
                )
            ) {
                return false;
            }
        }
    }
    panic_completion(hart, frame, error);
}

void scheduler_runtime_commit_completion_or_panic(
    struct scheduler_runtime_context *runtime,
    struct scheduler_completion_commit *completion,
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    enum scheduler_completion_error error =
        commit_selected_completion(runtime, hart, completion);

    if (error != SCHEDULER_COMPLETION_OK) {
        panic_completion(hart, frame, error);
    }
}

#ifdef MICROS_BUILD_SCHEDULER_TEST
bool scheduler_test_rejects_malformed_completion(
    struct micros_thread_handle thread
)
{
    struct micros_kernel_objects *objects = scheduler_runtime_authoritative_objects();
    struct scheduler_completion_commit completion;

    return (
        objects != NULL
        && preflight_selected_completion(
            objects,
            thread,
            &completion
        ) == SCHEDULER_COMPLETION_INVARIANT
    );
}
#endif
