#include "tests/qemu/common_scheduler_return_work.h"
#include "kernel/scheduler/scheduler_runtime_internal.h"

#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/timer.h"
#include "kernel/diagnostic/diagnostic_history.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/smp/smp_runtime.h"

static void preflight_idle_selection(
    const struct micros_kernel_objects *objects,
    struct micros_hart *hart
)
{
    if (
        objects == NULL
        || hart == NULL
        || hart->accounting_owner
            != MICROS_SCHEDULER_ACCOUNTING_KERNEL
    ) {
        micros_scheduler_idle_accounting_panic(hart);
    }
}

static void prepare_idle_timer_accounting(
    struct scheduler_runtime_context *runtime,
    struct micros_hart *hart,
    struct scheduler_accounting_commit *accounting
)
{
    if (
        (
            runtime->scheduler_timer_enabled
            && !micros_timer_prepare_return(hart)
        )
        || scheduler_runtime_preflight_kernel_interval(hart, accounting)
            != MICROS_SCHEDULER_OK
    ) {
        micros_scheduler_idle_accounting_panic(hart);
    }
}

static void commit_idle_accounting(
    struct micros_hart *hart,
    const struct scheduler_accounting_commit *accounting
)
{
    size_t slot = scheduler_runtime_hart_slot(hart);

    micros_smp_rq_lock(slot);
    hart->kernel_counter_ticks = accounting->kernel_total;
    hart->accounting_started_at = accounting->counter;
    hart->accounted_thread =
        (struct micros_thread_handle){0, 0};
    __atomic_store_n(
        &hart->accounting_owner,
        MICROS_SCHEDULER_ACCOUNTING_IDLE,
        __ATOMIC_RELEASE
    );
    micros_smp_rq_unlock(slot);
}

void micros_scheduler_idle_select(struct micros_hart *hart)
{
    struct scheduler_runtime_context *runtime =
        scheduler_runtime_state();
    struct micros_kernel_objects *objects = scheduler_runtime_authoritative_objects();
    struct micros_hart_handle hart_handle;
    struct micros_scheduler_return_plan plan;
    struct scheduler_accounting_commit accounting;
    struct scheduler_completion_commit completion;
    enum micros_kernel_object_error error;
    size_t hart_slot;

    micros_smp_kernel_lock_acquire();
    micros_smp_sync_local_external_interrupt_enable();
    hart_handle = micros_kernel_object_runtime_hart_handle(hart);
    hart_slot = scheduler_runtime_hart_slot(hart);

#ifdef MICROS_BUILD_SCHEDULER_TEST
    micros_scheduler_test_note_selector_entry();
#endif
    preflight_idle_selection(objects, hart);
    if (hart_handle.generation == 0U) {
        micros_scheduler_idle_accounting_panic(hart);
    }
    MICROS_OBJ02_RETURN_BEGIN(MICROS_OBJ02_RETURN_IDLE, hart->current_thread);
    micros_diagnostic_notify_pending(hart, NULL);
    for (;;) {
        if (
            __atomic_load_n(&hart->ready_count, __ATOMIC_RELAXED) == 0U
            && micros_smp_is_active()
        ) {
            (void)micros_smp_try_steal_for_hart(objects, hart_handle);
        }
        micros_smp_rq_lock(hart_slot);
        error = micros_hart_plan_user_return(
            objects,
            hart_handle,
            &plan
        );
        micros_smp_rq_unlock(hart_slot);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            micros_scheduler_idle_accounting_panic(hart);
        }
        if (plan.action == MICROS_SCHEDULER_RETURN_ENTER_IDLE) {
            MICROS_OBJ02_RETURN_END(plan.selected);
            prepare_idle_timer_accounting(runtime, hart, &accounting);
            micros_smp_rq_lock(hart_slot);
            micros_scheduler_apply_return_plan(objects, &plan);
            micros_smp_rq_unlock(hart_slot);
            commit_idle_accounting(hart, &accounting);
            micros_smp_dispatch_pending_work(objects, hart);
            micros_smp_kernel_lock_release();
            return;
        }
        if (
            micros_smp_is_active()
            && micros_smp_thread_is_quiesced(plan.selected)
        ) {
            MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
            prepare_idle_timer_accounting(runtime, hart, &accounting);
            micros_smp_rq_lock(hart_slot);
            hart->reschedule_pending = false;
            micros_smp_rq_unlock(hart_slot);
            commit_idle_accounting(hart, &accounting);
            micros_smp_dispatch_pending_work(objects, hart);
            micros_smp_kernel_lock_release();
            return;
        }
        if (
            micros_smp_is_active()
            && plan.selected.slot < MICROS_THREAD_CAPACITY
            && !micros_smp_affinity_allows_slot(
                objects->threads[plan.selected.slot].cpu_affinity_mask,
                micros_smp_online_slot_mask(),
                hart_slot
            )
        ) {
            struct micros_hart_handle target_hart = micros_smp_select_target_hart_for_mask(
                objects,
                hart,
                objects->threads[plan.selected.slot].cpu_affinity_mask
            );

            if (
                target_hart.slot == hart_slot
                || !micros_smp_migrate_thread_runtime(objects, plan.selected, target_hart, hart)
            ) {
                micros_scheduler_idle_accounting_panic(hart);
            }
            continue;
        }
        if (
            scheduler_runtime_validate_selected_thread(
                runtime,
                objects,
                hart,
                plan.selected
            ) != MICROS_SCHEDULER_OK
        ) {
            micros_scheduler_idle_accounting_panic(hart);
        }
        if (!scheduler_runtime_preflight_completion(
            objects,
            plan.selected,
            &completion,
            hart,
            NULL
        )) {
            continue;
        }
        if (
            scheduler_runtime_load_selected_context(runtime, hart, plan.selected)
                != MICROS_SCHEDULER_OK
        ) {
            micros_scheduler_idle_accounting_panic(hart);
        }
        scheduler_runtime_commit_completion_or_panic(runtime, &completion, hart, NULL);
        if (!scheduler_runtime_deliver_syscall_exit_stop(runtime, objects, plan.selected, hart)) {
            continue;
        }
        if (!scheduler_runtime_deliver_staged_signal(runtime, objects, plan.selected, hart, NULL)) {
            continue;
        }
        break;
    }
    MICROS_OBJ02_RETURN_END(plan.selected);
    prepare_idle_timer_accounting(runtime, hart, &accounting);
    micros_smp_rq_lock(hart_slot);
    micros_scheduler_apply_return_plan(objects, &plan);
    micros_smp_rq_unlock(hart_slot);
    micros_perf_runtime_record_thread_enter(hart, plan.selected);
    scheduler_runtime_enter_selected_thread(
        runtime,
        hart,
        plan.selected,
        &accounting,
        NULL
    );
    if (micros_smp_is_active()) {
        micros_smp_dispatch_pending_work(objects, hart);
        micros_smp_exit_to_user(hart, &runtime->selected_context[hart_slot]);
    }
    micros_riscv_enter_user(&runtime->selected_context[hart_slot]);
}

_Noreturn void micros_scheduler_idle_accounting_panic(
    struct micros_hart *hart
)
{
    MICROS_PANIC(
        hart == NULL ? 0 : hart->hardware_id,
        "scheduler-idle-accounting"
    );
}
