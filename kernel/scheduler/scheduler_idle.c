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
            != SCHEDULER_ACCOUNTING_KERNEL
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
            && !timer_prepare_return(hart)
        )
        || scheduler_runtime_preflight_kernel_interval(hart, accounting)
            != SCHEDULER_OK
    ) {
        micros_scheduler_idle_accounting_panic(hart);
    }
}

static void commit_idle_accounting_locked(
    struct micros_hart *hart,
    const struct scheduler_accounting_commit *accounting
)
{
    hart->kernel_counter_ticks = accounting->kernel_total;
    hart->accounting_started_at = accounting->counter;
    hart->accounted_thread =
        (struct micros_thread_handle){0, 0};
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_IDLE,
        __ATOMIC_SEQ_CST
    );
}

void micros_scheduler_idle_select(struct micros_hart *hart)
{
    struct scheduler_runtime_context *runtime =
        scheduler_runtime_state();
    struct micros_kernel_objects *objects = scheduler_runtime_authoritative_objects();
    struct micros_hart_handle hart_handle;
    struct scheduler_return_plan plan;
    struct scheduler_accounting_commit accounting;
    struct scheduler_completion_commit completion;
    enum kernel_object_error error;
    size_t hart_slot;

    smp_sync_local_external_interrupt_enable();
    hart_handle = kernel_object_runtime_hart_handle(hart);
    hart_slot = scheduler_runtime_hart_slot(hart);

#ifdef MICROS_BUILD_SCHEDULER_TEST
    scheduler_test_note_selector_entry();
#endif
    preflight_idle_selection(objects, hart);
    if (hart_handle.generation == 0U) {
        micros_scheduler_idle_accounting_panic(hart);
    }
    MICROS_OBJ02_RETURN_BEGIN(MICROS_OBJ02_RETURN_IDLE, hart->current_thread);
    diagnostic_notify_pending(hart, NULL);
    for (;;) {
        if (
            __atomic_load_n(&hart->ready_count, __ATOMIC_RELAXED) == 0U
            && smp_is_active()
        ) {
            (void)smp_try_steal_for_hart(objects, hart_handle);
        }
        smp_rq_lock(hart_slot);
        error = hart_plan_user_return(
            objects,
            hart_handle,
            &plan
        );
        if (error != KERNEL_OBJECT_OK) {
            smp_rq_unlock(hart_slot);
            micros_scheduler_idle_accounting_panic(hart);
        }
        if (plan.action == SCHEDULER_RETURN_ENTER_IDLE) {
            prepare_idle_timer_accounting(runtime, hart, &accounting);
            scheduler_apply_return_plan(objects, &plan);
            commit_idle_accounting_locked(hart, &accounting);
            smp_rq_unlock(hart_slot);
            MICROS_OBJ02_RETURN_END(plan.selected);
            smp_dispatch_pending_work(objects, hart);
            return;
        }
        if (
            smp_is_active()
            && smp_thread_is_quiesced(plan.selected)
        ) {
            prepare_idle_timer_accounting(runtime, hart, &accounting);
            hart->current_thread = (struct micros_thread_handle){0, 0};
            hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
            hart->trap.primary_stack_top = hart->idle_primary_stack_top;
            hart->reschedule_pending = false;
            commit_idle_accounting_locked(hart, &accounting);
            smp_rq_unlock(hart_slot);
            MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
            smp_dispatch_pending_work(objects, hart);
            return;
        }
        if (
            smp_is_active()
            && plan.selected.slot < THREAD_CAPACITY
            && !smp_affinity_allows_slot(
                objects->threads[plan.selected.slot].cpu_affinity_mask,
                micros_smp_online_slot_mask(),
                hart_slot
            )
        ) {
            uint64_t aff_mask = objects->threads[plan.selected.slot].cpu_affinity_mask;

            smp_rq_unlock(hart_slot);
            {
                struct micros_hart_handle target_hart = smp_select_target_hart_for_mask(
                    objects, hart, aff_mask
                );

                if (target_hart.slot != hart_slot) {
                    (void)smp_migrate_thread_runtime(objects, plan.selected, target_hart, hart);
                }
            }
            continue;
        }
        scheduler_apply_return_plan(objects, &plan);
        smp_rq_unlock(hart_slot);

        if (
            scheduler_runtime_load_selected_context(runtime, hart, plan.selected)
                != SCHEDULER_OK
        ) {
            micros_scheduler_idle_accounting_panic(hart);
        }
        if (
            scheduler_runtime_validate_selected_thread(
                runtime,
                objects,
                hart,
                plan.selected
            ) != SCHEDULER_OK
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
        scheduler_runtime_commit_completion_or_panic(runtime, &completion, hart, NULL);
        if (!scheduler_runtime_deliver_syscall_exit_stop(runtime, objects, plan.selected, hart)) {
            continue;
        }
        if (!scheduler_runtime_deliver_staged_signal(runtime, objects, plan.selected, hart, NULL)) {
            continue;
        }
        if (smp_is_active() && smp_thread_is_quiesced(plan.selected)) {
            scheduler_runtime_copy_user_context(
                &objects->threads[plan.selected.slot].user_context,
                &runtime->selected_context[hart_slot]
            );
            smp_rq_lock(hart_slot);
            hart->current_thread = (struct micros_thread_handle){0, 0};
            hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
            hart->trap.primary_stack_top = hart->idle_primary_stack_top;
            hart->reschedule_pending = false;
            prepare_idle_timer_accounting(runtime, hart, &accounting);
            commit_idle_accounting_locked(hart, &accounting);
            smp_rq_unlock(hart_slot);
            MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
            smp_dispatch_pending_work(objects, hart);
            return;
        }
        break;
    }
    MICROS_OBJ02_RETURN_END(plan.selected);
    prepare_idle_timer_accounting(runtime, hart, &accounting);
    perf_runtime_record_thread_enter(hart, plan.selected);
    scheduler_runtime_enter_selected_thread(
        runtime,
        hart,
        plan.selected,
        &accounting,
        NULL
    );
    if (smp_is_active()) {
        smp_dispatch_pending_work(objects, hart);
        smp_exit_to_user_unlocked(hart, &runtime->selected_context[hart_slot]);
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
