#include "tests/qemu/common_scheduler_return_work.h"
#include "kernel/scheduler/scheduler_runtime_internal.h"

#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/scheduler_context.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "lib/runtime/memory.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"

static struct scheduler_runtime_context runtime_state;

struct scheduler_runtime_context *scheduler_runtime_state(void)
{
    return &runtime_state;
}

size_t scheduler_runtime_hart_slot(const struct micros_hart *hart)
{
    struct micros_hart_handle handle =
        kernel_object_runtime_hart_handle(hart);

    return handle.generation != 0U && handle.slot < HART_CAPACITY
        ? (size_t)handle.slot
        : 0U;
}

enum micros_scheduler_error scheduler_runtime_map_object_error(
    enum kernel_object_error error
)
{
    switch (error) {
    case KERNEL_OBJECT_OK:
        return SCHEDULER_OK;
    case KERNEL_OBJECT_ERROR_ARGUMENT:
    case KERNEL_OBJECT_ERROR_POLICY:
        return SCHEDULER_ERROR_ARGUMENT;
    case KERNEL_OBJECT_ERROR_NOT_INITIALIZED:
        return SCHEDULER_ERROR_NOT_INITIALIZED;
    case KERNEL_OBJECT_ERROR_EMPTY:
        return SCHEDULER_ERROR_EMPTY;
    case KERNEL_OBJECT_ERROR_STATE:
    case KERNEL_OBJECT_ERROR_STALE:
        return SCHEDULER_ERROR_STATE;
    case KERNEL_OBJECT_ERROR_STACK:
        return SCHEDULER_ERROR_CONTEXT;
    default:
        return SCHEDULER_ERROR_INVARIANT;
    }
}

struct micros_kernel_objects *scheduler_runtime_authoritative_objects(void)
{
    return kernel_object_runtime_authoritative_registry();
}

void scheduler_runtime_copy_user_context(
    struct micros_user_context *destination,
    const struct micros_user_context *source
)
{
    (void)micros_runtime_memcpy(destination, source, sizeof(*destination));
}

void scheduler_runtime_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

enum micros_scheduler_error scheduler_runtime_validate_selected_thread(
    struct scheduler_runtime_context *runtime,
    struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    struct micros_thread_handle thread_handle
)
{
    const struct micros_thread *thread;
    const struct micros_process *process;
    uint64_t root;
    size_t slot = scheduler_runtime_hart_slot(hart);

    if (
        objects == NULL
        || thread_resolve(
            objects,
            thread_handle,
            &thread
        ) != KERNEL_OBJECT_OK
        || !thread->scheduler_assigned
        || !thread->context_attached
        || process_resolve(
            objects,
            thread->owner,
            &process
        ) != KERNEL_OBJECT_OK
        || process->address_space_root == 0
    ) {
        return SCHEDULER_ERROR_CONTEXT;
    }
    {
        enum user_address_space_error as_err;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        as_err = user_address_space_prepare_activation(thread->owner, &root);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (as_err != USER_ADDRESS_SPACE_OK) {
            return SCHEDULER_ERROR_CONTEXT;
        }
    }
    runtime->selected_root[slot] = root;
    return SCHEDULER_OK;
}

enum micros_scheduler_error scheduler_runtime_load_selected_context(
    struct scheduler_runtime_context *runtime,
    const struct micros_hart *hart,
    struct micros_thread_handle thread
)
{
    size_t slot = scheduler_runtime_hart_slot(hart);

    return (
        user_execution_inspect(
            thread,
            &runtime->selected_context[slot]
        ) == USER_EXECUTION_OK
        && MICROS_OBJ02_VALIDATE_CONTEXT(
            thread,
            &runtime->selected_context[slot]
        ) == USER_EXECUTION_OK
    )
        ? SCHEDULER_OK
        : SCHEDULER_ERROR_CONTEXT;
}

enum micros_scheduler_error scheduler_runtime_preflight_kernel_interval(
    const struct micros_hart *hart,
    struct scheduler_accounting_commit *accounting
)
{
    uint64_t counter;
    uint64_t delta;

    if (
        hart == NULL
        || accounting == NULL
        || hart->accounting_owner
            != SCHEDULER_ACCOUNTING_KERNEL
    ) {
        return SCHEDULER_ERROR_STATE;
    }
    counter = riscv_read_time();
    delta = counter - hart->accounting_started_at;
    if (UINT64_MAX - hart->kernel_counter_ticks < delta) {
        return SCHEDULER_ERROR_INVARIANT;
    }
    accounting->counter = counter;
    accounting->kernel_total = hart->kernel_counter_ticks + delta;
    return SCHEDULER_OK;
}

void scheduler_runtime_activate_prevalidated_root(
    struct micros_hart *hart,
    uint64_t root,
    struct micros_trap_frame *frame
)
{
    if (
        micros_riscv_activate_sv39(root)
            == (RISCV_SATP_MODE_SV39 | (root >> 12))
    ) {
        return;
    }
    if (frame != NULL) {
        TRAP_PANIC(
            hart == NULL ? 0 : hart->hardware_id,
            "scheduler-satp-commit",
            frame
        );
    }
    MICROS_PANIC(
        hart == NULL ? 0 : hart->hardware_id,
        "scheduler-satp-commit"
    );
}

void scheduler_runtime_enter_selected_thread(
    struct scheduler_runtime_context *runtime,
    struct micros_hart *hart,
    struct micros_thread_handle selected,
    const struct scheduler_accounting_commit *accounting,
    struct micros_trap_frame *frame
)
{
    size_t slot = scheduler_runtime_hart_slot(hart);

    scheduler_runtime_activate_prevalidated_root(hart, runtime->selected_root[slot], frame);
    if (frame != NULL) {
        user_execution_install_return_frame(
            frame,
            &runtime->selected_context[slot],
            hart
        );
    }
    {
        struct micros_kernel_objects *objects =
            kernel_object_runtime_authoritative_registry();

        if (objects != NULL && selected.slot < THREAD_CAPACITY) {
            uint64_t kernel_delta = accounting->kernel_total - hart->kernel_counter_ticks;
            struct micros_thread *selected_thread = &objects->threads[selected.slot];

            selected_thread->sys_counter_ticks =
                UINT64_MAX - selected_thread->sys_counter_ticks < kernel_delta
                    ? UINT64_MAX
                    : selected_thread->sys_counter_ticks + kernel_delta;
        }
    }
    smp_rq_lock(slot);
    hart->kernel_counter_ticks = accounting->kernel_total;
    hart->accounting_started_at = accounting->counter;
    hart->accounted_thread = selected;
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_THREAD,
        __ATOMIC_RELEASE
    );
    smp_rq_unlock(slot);
#ifdef MICROS_BUILD_SCHEDULER_TEST
    if (
        frame != NULL
        && !scheduler_test_after_user_return(
            hart,
            frame
        )
    ) {
        TRAP_PANIC(
            hart->hardware_id,
            "scheduler-return-test",
            frame
        );
    }
#endif
}

_Noreturn void scheduler_runtime_panic_scheduler_invariant(
    struct micros_hart *hart,
    const char *reason,
    struct micros_trap_frame *frame
)
{
    TRAP_PANIC(
        hart == NULL ? 0 : hart->hardware_id,
        reason,
        frame
    );
}
