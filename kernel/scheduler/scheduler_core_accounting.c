#include "kernel/scheduler/scheduler_core_private.h"

enum micros_kernel_object_error micros_scheduler_accounting_initialize(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    uint64_t counter
)
{
    struct micros_hart *hart;
    enum micros_kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (hart->accounting_owner != MICROS_SCHEDULER_ACCOUNTING_NONE) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    __atomic_store_n(
        &hart->accounting_owner,
        MICROS_SCHEDULER_ACCOUNTING_KERNEL,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    hart->accounted_thread = scheduler_core_null_thread_handle();
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_account_user_trap(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    uint64_t counter
)
{
    struct micros_hart *hart;
    struct micros_thread *thread;
    uint64_t delta;
    enum micros_kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != MICROS_SCHEDULER_ACCOUNTING_THREAD
        || scheduler_core_thread_handle_is_null(hart->current_thread)
        || !scheduler_core_thread_handles_equal(hart->accounted_thread, hart->current_thread)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_thread_mutable(objects, hart->current_thread, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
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
        MICROS_SCHEDULER_ACCOUNTING_KERNEL,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    hart->accounted_thread = scheduler_core_null_thread_handle();
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_account_idle_trap(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    uint64_t counter
)
{
    struct micros_hart *hart;
    uint64_t delta;
    enum micros_kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != MICROS_SCHEDULER_ACCOUNTING_IDLE
        || !scheduler_core_thread_handle_is_null(hart->current_thread)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    delta = counter - hart->accounting_started_at;
    if (scheduler_core_add_overflows(hart->idle_counter_ticks, delta)) {
        return MICROS_KERNEL_OBJECT_ERROR_OVERFLOW;
    }
    hart->idle_counter_ticks += delta;
    __atomic_store_n(
        &hart->accounting_owner,
        MICROS_SCHEDULER_ACCOUNTING_KERNEL,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_account_enter_thread(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_thread_handle thread_handle,
    uint64_t counter
)
{
    struct micros_hart *hart;
    struct micros_thread *thread;
    uint64_t delta;
    enum micros_kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != MICROS_SCHEDULER_ACCOUNTING_KERNEL
        || !scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);
    if (
        error != MICROS_KERNEL_OBJECT_OK
        || thread->runtime_flags != 0U
        || thread->scheduler_priority >= MICROS_SCHEDULER_PRIORITY_COUNT
        || !thread->ready_linked
        || !scheduler_core_thread_handles_equal(
            hart->ready_head[thread->scheduler_priority], thread_handle
        )
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    delta = counter - hart->accounting_started_at;
    if (scheduler_core_add_overflows(hart->kernel_counter_ticks, delta)) {
        return MICROS_KERNEL_OBJECT_ERROR_OVERFLOW;
    }
    hart->kernel_counter_ticks += delta;
    thread->sys_counter_ticks =
        UINT64_MAX - thread->sys_counter_ticks < delta
            ? UINT64_MAX
            : thread->sys_counter_ticks + delta;
    __atomic_store_n(
        &hart->accounting_owner,
        MICROS_SCHEDULER_ACCOUNTING_THREAD,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    hart->accounted_thread = thread_handle;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_account_enter_idle(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    uint64_t counter
)
{
    struct micros_hart *hart;
    uint64_t delta;
    enum micros_kernel_object_error error =
        scheduler_core_resolve_hart_mutable(objects, hart_handle, &hart);

    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner != MICROS_SCHEDULER_ACCOUNTING_KERNEL
        || !scheduler_core_thread_handle_is_null(hart->current_thread)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    delta = counter - hart->accounting_started_at;
    if (scheduler_core_add_overflows(hart->kernel_counter_ticks, delta)) {
        return MICROS_KERNEL_OBJECT_ERROR_OVERFLOW;
    }
    hart->kernel_counter_ticks += delta;
    __atomic_store_n(
        &hart->accounting_owner,
        MICROS_SCHEDULER_ACCOUNTING_IDLE,
        __ATOMIC_RELEASE
    );
    hart->accounting_started_at = counter;
    return MICROS_KERNEL_OBJECT_OK;
}
