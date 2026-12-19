#include "micros/user_execution.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/objects/kernel_object_private.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/execution/user_execution_internal.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"

extern const unsigned char __thread_kernel_stacks_start[];
extern const unsigned char __thread_kernel_stacks_end[];

_Noreturn void micros_riscv_enter_user(
    const struct micros_user_context *context
);

static void copy_bytes(void *destination, const void *source, size_t size)
{
    unsigned char *destination_bytes = destination;
    const unsigned char *source_bytes = source;
    size_t index;

    for (index = 0; index < size; ++index) {
        destination_bytes[index] = source_bytes[index];
    }
}

static void clear_bytes(void *storage, size_t size)
{
    unsigned char *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

static _Noreturn void panic_invariant(const char *reason)
{
    struct micros_hart *hart =
        kernel_object_runtime_current_hart();
    uintptr_t hart_id = hart == NULL ? 0 : hart->hardware_id;

    MICROS_PANIC(hart_id, reason);
}

static bool derive_stack_bounds(
    struct micros_thread_handle thread,
    uintptr_t *stack_bottom,
    uintptr_t *stack_top
)
{
    uintptr_t pool_start =
        (uintptr_t)__thread_kernel_stacks_start;
    uintptr_t pool_end = (uintptr_t)__thread_kernel_stacks_end;
    uintptr_t expected_size =
        THREAD_CAPACITY * THREAD_KERNEL_STACK_SIZE;
    uintptr_t bottom;

    if (
        stack_bottom == NULL
        || stack_top == NULL
        || thread.slot >= THREAD_CAPACITY
        || pool_end < pool_start
        || pool_end - pool_start != expected_size
        || pool_start % SV39_PAGE_SIZE != 0
    ) {
        return false;
    }
    bottom = pool_start
        + (thread.slot * THREAD_KERNEL_STACK_SIZE);
    *stack_bottom = bottom;
    *stack_top = bottom + THREAD_KERNEL_STACK_SIZE;
    return (
        *stack_bottom % SV39_PAGE_SIZE == 0
        && *stack_top % TRAP_STACK_ALIGNMENT == 0
        && *stack_top <= pool_end
    );
}

static void clear_stack(uintptr_t stack_bottom)
{
    uint64_t *words = (uint64_t *)stack_bottom;
    size_t index;

    for (
        index = 0;
        index < THREAD_KERNEL_STACK_SIZE / sizeof(uint64_t);
        ++index
    ) {
        words[index] = 0;
    }
}

bool user_execution_prepare_thread_stack(
    struct micros_thread_handle thread,
    uintptr_t *stack_bottom_out,
    uintptr_t *stack_top_out
)
{
    uintptr_t bottom = 0;
    uintptr_t top = 0;

    if (
        !derive_stack_bounds(thread, &bottom, &top)
        || smp_thread_stack_is_busy(thread.slot)
    ) {
        return false;
    }
    clear_stack(bottom);
    *stack_bottom_out = bottom;
    *stack_top_out = top;
    return true;
}

static enum user_execution_error
validate_post_handoff_thread(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    struct micros_thread_handle thread_handle
)
{
    const struct micros_process *process;
    uint32_t next_generation;
    enum kernel_object_error object_error;
    enum user_execution_error error;

    object_error = scheduler_core_preflight_registry(objects);
    if (object_error != KERNEL_OBJECT_OK) {
        return user_execution_map_object_error(object_error);
    }
    object_error = process_resolve(
        objects,
        process_handle,
        &process
    );
    if (object_error != KERNEL_OBJECT_OK) {
        return user_execution_map_object_error(object_error);
    }
    if (
        process->live_thread_count != 0
        || thread_handle.slot >= THREAD_CAPACITY
        || objects->threads[thread_handle.slot].slot_state
            != KERNEL_OBJECT_SLOT_FREE
    ) {
        return USER_EXECUTION_ERROR_STATE;
    }
    if (!kernel_object_thread_resources_are_clear(&objects->threads[thread_handle.slot])) {
        return USER_EXECUTION_ERROR_INVARIANT;
    }
    object_error = thread_next_generation(
        objects->threads[thread_handle.slot].generation,
        &next_generation
    );
    if (
        object_error == KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED
    ) {
        return USER_EXECUTION_ERROR_STATE;
    }
    error = user_execution_map_object_error(object_error);
    if (error != USER_EXECUTION_OK) {
        return error;
    }
    return next_generation == thread_handle.generation
        ? USER_EXECUTION_OK
        : USER_EXECUTION_ERROR_STALE;
}

static enum user_execution_error
prepare_post_handoff_binding(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    const struct micros_user_context *context,
    struct user_execution_binding *candidate
)
{
    const struct micros_hart *hart;
    struct micros_hart_handle hart_handle;

    clear_bytes(candidate, sizeof(*candidate));
    candidate->thread = thread_handle;
    hart_handle = kernel_object_runtime_boot_hart_handle();
    if (
        scheduler_core_preflight_hart(objects, hart_handle, &hart)
            != KERNEL_OBJECT_OK
        || objects->registered_hart_count == 0
        || hart_handle.slot != 0
        || smp_thread_stack_is_busy(thread_handle.slot)
        || !derive_stack_bounds(
            thread_handle,
            &candidate->kernel_stack_bottom,
            &candidate->kernel_stack_top
        )
    ) {
        return USER_EXECUTION_ERROR_STACK;
    }
    for (size_t h = 0; h < HART_CAPACITY; ++h) {
        const struct micros_hart *check_hart = &objects->harts[h];

        if (check_hart->slot_state != KERNEL_OBJECT_SLOT_LIVE) {
            continue;
        }
        if (kernel_object_ranges_overlap(candidate->kernel_stack_bottom, candidate->kernel_stack_top,
                                          check_hart->trap.primary_stack_bottom, check_hart->trap.primary_stack_top)
            || kernel_object_ranges_overlap(candidate->kernel_stack_bottom, candidate->kernel_stack_top,
                                             check_hart->idle_primary_stack_bottom, check_hart->idle_primary_stack_top)
            || kernel_object_ranges_overlap(candidate->kernel_stack_bottom, candidate->kernel_stack_top,
                                             check_hart->trap.emergency_stack_bottom, check_hart->trap.emergency_stack_top)) {
            return USER_EXECUTION_ERROR_STACK;
        }
    }
    candidate->hart = hart_handle;
    copy_bytes(
        &candidate->context,
        context,
        sizeof(candidate->context)
    );
    return USER_EXECUTION_OK;
}

static enum user_execution_error
preflight_post_handoff_common(
    struct micros_process_handle process_handle,
    struct micros_thread_handle thread_handle,
    const struct micros_user_context *initial_context,
    const struct vm_kernel_mapping_record *mapping,
    bool is_fork,
    struct user_execution_binding *binding
)
{
    const struct micros_frame_ownership *ledger;
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct user_execution_binding candidate;
    struct micros_user_context prepared;
    enum user_execution_error error;
    uintptr_t saved_status;

    if (
        initial_context == NULL
        || mapping == NULL
        || binding == NULL
        || (uintptr_t)binding
            % _Alignof(struct user_execution_binding)
            != 0
    ) {
        return USER_EXECUTION_ERROR_ARGUMENT;
    }
    if (objects == NULL) {
        return USER_EXECUTION_ERROR_NOT_INITIALIZED;
    }
    saved_status = riscv_irq_save();
    ledger = frame_ownership_runtime_ledger();
    if (ledger == NULL) {
        error = USER_EXECUTION_ERROR_NOT_INITIALIZED;
        goto done;
    }
    if (
        ledger->phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF
    ) {
        error = USER_EXECUTION_ERROR_PHASE;
        goto done;
    }
    error = validate_post_handoff_thread(
        objects,
        process_handle,
        thread_handle
    );
    if (error != USER_EXECUTION_OK) {
        goto done;
    }
    error = is_fork
        ? user_execution_prepare_post_handoff_fork_context(
            process_handle,
            initial_context,
            mapping,
            &prepared
        )
        : user_execution_prepare_post_handoff_context(
            process_handle,
            initial_context,
            mapping,
            &prepared
        );
    if (error != USER_EXECUTION_OK) {
        goto done;
    }
    error = prepare_post_handoff_binding(
        objects,
        thread_handle,
        &prepared,
        &candidate
    );
    if (error != USER_EXECUTION_OK) {
        goto done;
    }
    copy_bytes(binding, &candidate, sizeof(candidate));

done:
    riscv_irq_restore(saved_status);
    return error;
}

enum user_execution_error
user_execution_preflight_post_handoff(
    struct micros_process_handle process_handle,
    struct micros_thread_handle thread_handle,
    const struct micros_user_context *initial_context,
    const struct vm_kernel_mapping_record *mapping,
    struct user_execution_binding *binding
)
{
    return preflight_post_handoff_common(
        process_handle, thread_handle, initial_context, mapping, false, binding
    );
}

enum user_execution_error
user_execution_preflight_post_handoff_fork(
    struct micros_process_handle process_handle,
    struct micros_thread_handle thread_handle,
    const struct micros_user_context *parent_context,
    const struct vm_kernel_mapping_record *mapping,
    struct user_execution_binding *binding
)
{
    return preflight_post_handoff_common(
        process_handle, thread_handle, parent_context, mapping, true, binding
    );
}

void user_execution_commit_post_handoff_prevalidated(
    const struct user_execution_binding *binding
)
{
    if (smp_thread_stack_is_busy(binding->thread.slot)) {
        MICROS_PANIC(binding->thread.slot, "user-exec-stack-busy");
    }
    clear_stack(binding->kernel_stack_bottom);
}

static enum user_execution_error require_bootstrap_thread(
    struct micros_thread_handle thread_handle,
    struct micros_kernel_objects **objects,
    const struct micros_thread **thread
)
{
    const struct micros_frame_ownership *ledger;
    const struct micros_process *process;
    enum user_execution_error error;

    error = user_execution_resolve_thread_and_process(
        thread_handle,
        objects,
        thread,
        &process
    );
    if (error != USER_EXECUTION_OK) {
        return error;
    }
    ledger = frame_ownership_runtime_ledger();
    if (ledger == NULL) {
        return USER_EXECUTION_ERROR_NOT_INITIALIZED;
    }
    if (
        ledger->phase
            != FRAME_OWNERSHIP_PHASE_BOOTSTRAP
    ) {
        return USER_EXECUTION_ERROR_PHASE;
    }
    if (
        (*thread)->runtime_flags != THREAD_RTS_INACTIVE
        || (*thread)->scheduler_assigned
        || (*thread)->context_attached
    ) {
        return USER_EXECUTION_ERROR_STATE;
    }
    (void)process;
    return USER_EXECUTION_OK;
}

static enum user_execution_error prepare_kernel_stack(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uintptr_t *stack_bottom,
    uintptr_t *stack_top
)
{
    if (
        !derive_stack_bounds(
            thread_handle,
            stack_bottom,
            stack_top
        )
    ) {
        return USER_EXECUTION_ERROR_STACK;
    }
    return kernel_objects_validate(objects)
            == KERNEL_OBJECT_OK
        ? USER_EXECUTION_OK
        : USER_EXECUTION_ERROR_INVARIANT;
}

static enum user_execution_error commit_execution_context(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uintptr_t stack_bottom,
    uintptr_t stack_top,
    const struct micros_user_context *prepared
)
{
    enum user_execution_error error;

    clear_stack(stack_bottom);
    error = user_execution_map_object_error(
        thread_attach_execution_context(
            objects,
            thread_handle,
            stack_bottom,
            stack_top,
            prepared
        )
    );
    if (
        error == USER_EXECUTION_OK
        && kernel_objects_validate(objects)
            != KERNEL_OBJECT_OK
    ) {
        if (
            thread_detach_execution_context(
                objects,
                thread_handle
            ) != KERNEL_OBJECT_OK
        ) {
            panic_invariant("user-context-prepare-rollback");
        }
        return USER_EXECUTION_ERROR_INVARIANT;
    }
    return error;
}

enum user_execution_error user_execution_prepare(
    struct micros_thread_handle thread_handle,
    const struct micros_user_context *initial_context
)
{
    struct micros_kernel_objects *objects;
    const struct micros_thread *thread;
    struct micros_user_context prepared;
    uintptr_t stack_bottom;
    uintptr_t stack_top;
    enum user_execution_error error;
    uintptr_t saved_status;

    if (initial_context == NULL) {
        return USER_EXECUTION_ERROR_ARGUMENT;
    }
    saved_status = riscv_irq_save();
    error = require_bootstrap_thread(
        thread_handle,
        &objects,
        &thread
    );
    if (error != USER_EXECUTION_OK) {
        goto done;
    }
    error = user_execution_prepare_bootstrap_context(
        thread->owner,
        initial_context,
        &prepared
    );
    if (error != USER_EXECUTION_OK) {
        goto done;
    }
    error = prepare_kernel_stack(
        objects,
        thread_handle,
        &stack_bottom,
        &stack_top
    );
    if (error != USER_EXECUTION_OK) {
        goto done;
    }
    error = commit_execution_context(
        objects,
        thread_handle,
        stack_bottom,
        stack_top,
        &prepared
    );

done:
    riscv_irq_restore(saved_status);
    return error;
}

enum user_execution_error user_execution_inspect(
    struct micros_thread_handle thread,
    struct micros_user_context *context
)
{
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    uintptr_t stack_bottom;
    uintptr_t stack_top;
    enum kernel_object_error error;
    uintptr_t saved_status;

    if (context == NULL) {
        return USER_EXECUTION_ERROR_ARGUMENT;
    }
    if (objects == NULL) {
        return USER_EXECUTION_ERROR_NOT_INITIALIZED;
    }
    saved_status = riscv_irq_save();
    error = thread_inspect_execution_context(
        objects,
        thread,
        context,
        &stack_bottom,
        &stack_top
    );
    riscv_irq_restore(saved_status);
    return user_execution_map_object_error(error);
}

enum user_execution_error user_execution_detach(
    struct micros_thread_handle thread
)
{
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    enum kernel_object_error error;
    uintptr_t saved_status;

    if (objects == NULL) {
        return USER_EXECUTION_ERROR_NOT_INITIALIZED;
    }
    saved_status = riscv_irq_save();
    error = thread_detach_execution_context(objects, thread);
    if (
        error == KERNEL_OBJECT_OK
        && kernel_objects_validate(objects)
            != KERNEL_OBJECT_OK
    ) {
        error = KERNEL_OBJECT_ERROR_INVARIANT;
    }
    riscv_irq_restore(saved_status);
    return user_execution_map_object_error(error);
}

#if defined(MICROS_BUILD_USER_EXECUTION_TEST) \
    || defined(MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_TEST) \
    || defined(MICROS_BUILD_IPC_ECALL_CORE_TEST) \
    || defined(MICROS_BUILD_IPC_SYSCALL_TEST) \
    || defined(MICROS_BUILD_IPC_SYSCALL_PANIC_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST)
bool user_execution_test_stack_bounds(
    struct micros_thread_handle thread,
    uintptr_t *stack_bottom,
    uintptr_t *stack_top
)
{
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    const struct micros_thread *resolved;

    return (
        objects != NULL
        && stack_bottom != NULL
        && stack_top != NULL
        && thread_resolve(objects, thread, &resolved)
            == KERNEL_OBJECT_OK
        && derive_stack_bounds(thread, stack_bottom, stack_top)
    );
}
#endif
