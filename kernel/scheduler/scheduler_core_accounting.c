#include "kernel/scheduler/scheduler_core_private.h"

enum kernel_object_error scheduler_accounting_initialize(
    struct kernel_objects *objects,
    struct hart_handle hart_handle,
    uint64_t counter
)
{
    struct hart *hart;
    enum kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (hart->accounting_owner != SCHEDULER_ACCOUNTING_NONE) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_KERNEL,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    hart->accounted_thread = scheduler_core_null_thread_handle();
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error scheduler_account_user_trap(
    struct kernel_objects *objects,
    struct hart_handle hart_handle,
    uint64_t counter
)
{
    struct hart *hart;
    struct thread *thread;
    uint64_t delta;
    enum kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != SCHEDULER_ACCOUNTING_THREAD
        || scheduler_core_thread_handle_is_null(hart->current_thread)
        || !scheduler_core_thread_handles_equal(hart->accounted_thread, hart->current_thread)
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_thread_mutable(objects, hart->current_thread, &thread);
    if (error != KERNEL_OBJECT_OK) {
        return KERNEL_OBJECT_ERROR_INVARIANT;
    }
    delta = counter - hart->accounting_started_at;
    if (delta >= thread->remaining_counter_ticks && delta > 0U
        && thread->involuntary_switches < UINT32_MAX) {
        ++thread->involuntary_switches;
    }
    thread->remaining_counter_ticks =
        delta >= thread->remaining_counter_ticks
            ? 0U
            : thread->remaining_counter_ticks - delta;
    thread->cpu_counter_ticks =
        UINT64_MAX - thread->cpu_counter_ticks < delta
            ? UINT64_MAX
            : thread->cpu_counter_ticks + delta;
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_KERNEL,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    hart->accounted_thread = scheduler_core_null_thread_handle();
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error scheduler_account_idle_trap(
    struct kernel_objects *objects,
    struct hart_handle hart_handle,
    uint64_t counter
)
{
    struct hart *hart;
    uint64_t delta;
    enum kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != SCHEDULER_ACCOUNTING_IDLE
        || !scheduler_core_thread_handle_is_null(hart->current_thread)
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    delta = counter - hart->accounting_started_at;
    if (scheduler_core_add_overflows(hart->idle_counter_ticks, delta)) {
        return KERNEL_OBJECT_ERROR_OVERFLOW;
    }
    hart->idle_counter_ticks += delta;
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_KERNEL,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error scheduler_account_enter_thread(
    struct kernel_objects *objects,
    struct hart_handle hart_handle,
    struct thread_handle thread_handle,
    uint64_t counter
)
{
    struct hart *hart;
    struct thread *thread;
    uint64_t delta;
    enum kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != SCHEDULER_ACCOUNTING_KERNEL
        || !scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);
    if (
        error != KERNEL_OBJECT_OK
        || thread->runtime_flags != 0U
        || thread->scheduler_priority >= SCHEDULER_PRIORITY_COUNT
        || !thread->ready_linked
        || !scheduler_core_thread_handles_equal(
            hart->ready_head[thread->scheduler_priority], thread_handle
        )
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    delta = counter - hart->accounting_started_at;
    if (scheduler_core_add_overflows(hart->kernel_counter_ticks, delta)) {
        return KERNEL_OBJECT_ERROR_OVERFLOW;
    }
    hart->kernel_counter_ticks += delta;
    thread->sys_counter_ticks =
        UINT64_MAX - thread->sys_counter_ticks < delta
            ? UINT64_MAX
            : thread->sys_counter_ticks + delta;
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_THREAD,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    hart->accounted_thread = thread_handle;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error scheduler_account_enter_idle(
    struct kernel_objects *objects,
    struct hart_handle hart_handle,
    uint64_t counter
)
{
    struct hart *hart;
    uint64_t delta;
    enum kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != SCHEDULER_ACCOUNTING_KERNEL
        || !scheduler_core_thread_handle_is_null(hart->current_thread)
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    delta = counter - hart->accounting_started_at;
    if (scheduler_core_add_overflows(hart->kernel_counter_ticks, delta)) {
        return KERNEL_OBJECT_ERROR_OVERFLOW;
    }
    hart->kernel_counter_ticks += delta;
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_IDLE,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    return KERNEL_OBJECT_OK;
}
