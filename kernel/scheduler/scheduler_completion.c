#include "kernel/scheduler/scheduler_runtime_internal.h"
#include "tests/qemu/selected_ipc_work.h"

#include "micros/ipc_abi.h"
#include "micros/ipc_runtime.h"
#include "kernel/endpoint/endpoint_internal.h"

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
    struct micros_thread_handle request_caller = {0, 0};
    enum micros_ipc_buffer_error buffer_error;

    if (
        objects == NULL
        || completion == NULL
        || micros_thread_resolve(objects, selected, &resolved)
            != MICROS_KERNEL_OBJECT_OK
    ) {
        return SCHEDULER_COMPLETION_INVARIANT;
    }
    scheduler_runtime_clear_bytes(completion, sizeof(*completion));
    if (!resolved->ipc_delivery_pending) {
        return micros_thread_ipc_state_is_clear(resolved)
            ? SCHEDULER_COMPLETION_OK
            : SCHEDULER_COMPLETION_INVARIANT;
    }
    MICROS_IPC01_COMPLETION_BEGIN(selected);
    registry = micros_ipc_runtime_registry();
    if (
        registry == NULL
        || !(resolved->ipc_inbound_message.reply_token == 0
            ? micros_endpoint_thread_ipc_state_is_valid(registry, objects, selected)
            : micros_endpoint_select_staged_request(registry, objects, selected, &request_caller))
        || !micros_ipc_abi_map_error(
            resolved->ipc_staged_result,
            &completion->abi_result
        )
    ) {
        MICROS_IPC01_COMPLETION_END(false, 0, 0, 0);
        return SCHEDULER_COMPLETION_INVARIANT;
    }
    completion->pending = true;
    completion->thread = &objects->threads[selected.slot];
    completion->request_caller = request_caller.generation == 0
        ? NULL : &objects->threads[request_caller.slot];
    completion->owner = resolved->owner;
    completion->receive_buffer = resolved->ipc_receive_buffer;
    completion->message = resolved->ipc_inbound_message;
    if (completion->receive_buffer == 0) {
        MICROS_IPC01_COMPLETION_END(true, completion->abi_result, 0, completion->message.reply_token);
        return SCHEDULER_COMPLETION_OK;
    }
    buffer_error = micros_ipc_buffer_prepare_write(
        completion->owner,
        completion->receive_buffer,
        &completion->buffer_plan
    );
    if (buffer_error == MICROS_IPC_BUFFER_ERROR_MESSAGE_FAULT) {
        MICROS_IPC01_COMPLETION_END(false, 0, 0, 0);
        return SCHEDULER_COMPLETION_INVALID_BUFFER;
    }
    MICROS_IPC01_COMPLETION_END(
        buffer_error == MICROS_IPC_BUFFER_OK, completion->abi_result,
        completion->buffer_plan.chunk_count, completion->message.reply_token
    );
    return buffer_error == MICROS_IPC_BUFFER_OK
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
        micros_ipc_buffer_commit_write(
            &completion->buffer_plan,
            &completion->message
        );
    }
    if (completion->request_caller != NULL) {
        completion->request_caller->ipc_reply_phase = MICROS_IPC_REPLY_PHASE_RETURNED;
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
    completion->thread->ipc_staged_result = MICROS_IPC_OK;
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

void scheduler_runtime_preflight_completion_or_panic(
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

    if (error != SCHEDULER_COMPLETION_OK) {
        panic_completion(hart, frame, error);
    }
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
bool micros_scheduler_test_rejects_malformed_completion(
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
