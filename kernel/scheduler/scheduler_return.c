#include "tests/qemu/common_scheduler_return_work.h"
#include "kernel/scheduler/scheduler_runtime_internal.h"

#include "micros/kernel_memory_map.h"

#include "arch/riscv64/platform.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"
#include "micros/timer.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"
#include "micros/vm_dynamic.h"
#include "kernel/diagnostic/diagnostic_history.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/pm/pm_control_runtime.h"
#include "kernel/scheduler/load_accounting.h"
#include "kernel/scheduler/sched_control_syscall.h"
#include "kernel/scheduler/scheduler_core_private.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_syscall.h"
#include "kernel/trap/trap_internal.h"
#include "kernel/vm/vm_dynamic_syscall.h"
#include "lib/runtime/memory.h"

static _Noreturn void panic_invalid_context(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    bool outgoing
)
{
#if defined(MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST)
    if (!scheduler_invalid_test_report(
        hart,
        frame,
        outgoing
    )) {
        TRAP_PANIC(
            hart == NULL ? 0 : hart->hardware_id,
            "scheduler-invalid-context-diagnostic",
            frame
        );
    }
#else
    (void)outgoing;
#endif
    TRAP_PANIC(
        hart == NULL ? 0 : hart->hardware_id,
        "invalid-bootstrap-user-context",
        frame
    );
}

static enum micros_scheduler_error capture_outgoing_custody(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    bool store_outgoing,
    struct scheduler_outgoing_context *outgoing
)
{
    struct micros_thread_handle current = {0, 0};

    outgoing->thread = (struct micros_thread_handle){0, 0};
    if (store_outgoing) {
        if (
            hart_current_thread(
                objects,
                hart_handle,
                &current
            ) != KERNEL_OBJECT_OK
        ) {
            return SCHEDULER_ERROR_STATE;
        }
        scheduler_runtime_copy_user_context(
            &outgoing->context,
            (const struct micros_user_context *)frame
        );
        if (
            MICROS_OBJ02_VALIDATE_CONTEXT(current, &outgoing->context)
                != USER_EXECUTION_OK
        ) {
            panic_invalid_context(hart, frame, true);
        }
        if (
            user_execution_store_context(current, &outgoing->context)
                != USER_EXECUTION_OK
        ) {
            scheduler_runtime_panic_scheduler_invariant(
                hart,
                "scheduler-outgoing-store",
                frame
            );
        }
        outgoing->thread = current;
    } else if (
        hart->current_thread.slot != 0
        || hart->current_thread.generation != 0
    ) {
        return SCHEDULER_ERROR_STATE;
    }
    return SCHEDULER_OK;
}

static enum micros_scheduler_error prepare_timer_accounting(
    struct scheduler_runtime_context *runtime,
    struct micros_hart *hart,
    struct scheduler_accounting_commit *accounting
)
{
    enum micros_scheduler_error scheduler_error;

    if (
        runtime->scheduler_timer_enabled
        && !timer_prepare_return(hart)
    ) {
        return SCHEDULER_ERROR_TIMER_REARM_FAILED;
    }
    scheduler_error = scheduler_runtime_preflight_kernel_interval(hart, accounting);
    if (scheduler_error != SCHEDULER_OK) {
        return scheduler_error;
    }
    return SCHEDULER_OK;
}

static _Noreturn void finish_idle_return_unlocked(
    struct scheduler_runtime_context *runtime,
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    scheduler_runtime_activate_prevalidated_root(
        hart,
        runtime->scheduler_kernel_root,
        frame
    );
    perf_runtime_record_idle_enter(hart);
    micros_scheduler_idle_pivot(hart);
}

static _Noreturn void detach_quiesced_and_idle(
    struct scheduler_runtime_context *runtime,
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct scheduler_accounting_commit *accounting
)
{
    size_t slot = scheduler_runtime_hart_slot(hart);

    smp_rq_lock(slot);
    if (
        hart->current_thread.generation != 0U
        && hart->current_thread.slot < THREAD_CAPACITY
    ) {
        struct micros_thread *cur = &objects->threads[hart->current_thread.slot];

        if ((cur->runtime_flags & THREAD_RTS_PREEMPTED) != 0U) {
            cur->runtime_flags &= ~THREAD_RTS_PREEMPTED;
            if (cur->runtime_flags == 0U && !cur->ready_linked) {
                scheduler_core_queue_enqueue_head_prevalidated(
                    objects, hart, hart->current_thread
                );
            }
        }
        hart->current_thread = (struct micros_thread_handle){0, 0};
        hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
        hart->trap.primary_stack_top = hart->idle_primary_stack_top;
    }
    hart->reschedule_pending = false;
    hart->kernel_counter_ticks = accounting->kernel_total;
    hart->accounting_started_at = accounting->counter;
    hart->accounted_thread = (struct micros_thread_handle){0, 0};
    __atomic_store_n(
        &hart->accounting_owner,
        SCHEDULER_ACCOUNTING_IDLE,
        __ATOMIC_SEQ_CST
    );
    smp_rq_unlock(slot);
    smp_dispatch_pending_work(objects, hart);
    finish_idle_return_unlocked(runtime, hart, frame);
}

bool scheduler_runtime_deliver_syscall_exit_stop(
    struct scheduler_runtime_context *runtime,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle selected,
    struct micros_hart *hart
)
{
    struct micros_thread *sel = &objects->threads[selected.slot];
    size_t hart_slot = scheduler_runtime_hart_slot(hart);

    if ((sel->syscall_trace_flags & THREAD_TRACE_SYSCALL_EXIT_PENDING) == 0U) {
        return true;
    }
    sel->syscall_trace_flags &= (uint8_t)~THREAD_TRACE_SYSCALL_EXIT_PENDING;
    scheduler_runtime_copy_user_context(
        &sel->user_context, &runtime->selected_context[hart_slot]
    );
    if (
        vm_dynamic_enqueue_pm_fault(
            sel->owner, selected, MICROS_FAULT_CAUSE_SYSCALL_EXIT
        )
    ) {
        return false;
    }
    return true;
}

bool scheduler_runtime_deliver_staged_signal(
    struct scheduler_runtime_context *runtime,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle selected,
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct micros_thread *thread = &objects->threads[selected.slot];
    struct micros_user_context *selected_ctx =
        &runtime->selected_context[scheduler_runtime_hart_slot(hart)];
    struct signal_frame sigframe;
    struct {
        uint64_t physical_address;
        size_t size;
    } chunks[2];
    size_t chunk_count = 0;
    uint64_t frame_sp;
    uint64_t current = 0;
    size_t remaining;
    const uint8_t *source;
    bool writable = true;
    bool translate_failed = false;

    if (!thread->signal_frame_pending) {
        return true;
    }
    if (selected_ctx->sp < sizeof(sigframe)) {
        writable = false;
    } else {
        frame_sp = (selected_ctx->sp - sizeof(sigframe)) & ~UINT64_C(15);
        if (
            frame_sp < MICROS_USER_VIRTUAL_BASE
            || UINT64_MAX - frame_sp < sizeof(sigframe) - 1U
            || frame_sp + sizeof(sigframe) > USER_VIRTUAL_END
        ) {
            writable = false;
        }
    }
    if (writable) {
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        current = frame_sp;
        remaining = sizeof(sigframe);
        while (remaining != 0) {
            uint64_t physical_address = 0;
            uint32_t permissions = 0;
            size_t contiguous = 0;
            size_t chunk;

            if (
                chunk_count >= 2
                || user_address_space_translate(
                    thread->owner, current, &physical_address, &permissions, &contiguous
                ) != USER_ADDRESS_SPACE_OK
                || (permissions & SV39_PERMISSION_WRITE) == 0
                || contiguous == 0
            ) {
                writable = false;
                translate_failed = true;
                break;
            }
            chunk = contiguous < remaining ? contiguous : remaining;
            chunks[chunk_count].physical_address = physical_address;
            chunks[chunk_count].size = chunk;
            ++chunk_count;
            current += chunk;
            remaining -= chunk;
        }
        if (writable) {
            scheduler_runtime_clear_bytes(&sigframe, sizeof(sigframe));
            sigframe.magic = SIGNAL_FRAME_MAGIC;
            sigframe.version = SIGNAL_FRAME_VERSION;
            sigframe.signo = thread->signal_delivery.signo;
            sigframe.saved_mask = thread->signal_delivery.saved_mask;
            sigframe.flags = thread->signal_delivery.flags;
            sigframe.si_code = thread->signal_delivery.si_code;
            sigframe.si_pid = thread->signal_delivery.si_pid;
            sigframe.si_uid = thread->signal_delivery.si_uid;
            sigframe.reserved = 0;
            sigframe.si_value = thread->signal_delivery.si_value;
            scheduler_runtime_copy_user_context(&sigframe.saved_context, selected_ctx);
            source = (const uint8_t *)&sigframe;
            for (size_t i = 0; i < chunk_count; ++i) {
                (void)micros_runtime_memcpy(
                    micros_phys_to_virt(chunks[i].physical_address), source, chunks[i].size
                );
                source += chunks[i].size;
            }
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    if (!writable) {
        if (translate_failed && vm_dynamic_address_is_valid(current)) {
            /* Preserve committed IPC completion and staged signal while VM demand-maps/COW-splits. */
            scheduler_runtime_copy_user_context(&thread->user_context, selected_ctx);
            if (
                vm_dynamic_enqueue_vm_fault(
                    thread->owner,
                    selected,
                    current,
                    selected_ctx->sepc,
                    MICROS_EXCEPTION_STORE_PAGE_FAULT
                )
            ) {
                return false;
            }
        }
        thread->signal_frame_pending = false;
        scheduler_runtime_clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
        scheduler_runtime_copy_user_context(&thread->user_context, selected_ctx);
        if (
            !vm_dynamic_enqueue_pm_fault(
                thread->owner, selected, MICROS_FAULT_CAUSE_SIGNAL_STACK
            )
        ) {
            scheduler_runtime_panic_scheduler_invariant(hart, "signal-stack-fault", frame);
        }
        return false;
    }
    selected_ctx->sp = frame_sp;
    selected_ctx->ra = thread->signal_delivery.restorer_pc;
    selected_ctx->sepc = thread->signal_delivery.handler_pc;
    selected_ctx->a0 = thread->signal_delivery.signo;
    selected_ctx->a1 = frame_sp;
    selected_ctx->a2 = 0;
    scheduler_runtime_copy_user_context(&thread->user_context, selected_ctx);
    thread->signal_frame_pending = false;
    scheduler_runtime_clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
    return true;
}

static enum micros_scheduler_error select_user_return(
    struct scheduler_runtime_context *runtime,
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    bool store_outgoing
)
{
    struct micros_kernel_objects *objects =
        scheduler_runtime_authoritative_objects();
    struct micros_hart_handle hart_handle =
        kernel_object_runtime_hart_handle(hart);
    size_t hart_slot = scheduler_runtime_hart_slot(hart);
    struct scheduler_return_plan plan;
    struct scheduler_accounting_commit accounting;
    struct scheduler_completion_commit completion;
    struct scheduler_outgoing_context outgoing;
    enum kernel_object_error error;
    enum micros_scheduler_error scheduler_error;

    if (
        !runtime->scheduler_initialized
        || objects == NULL
        || hart == NULL
        || frame == NULL
        || hart_handle.generation == 0U
        || hart != &objects->harts[hart_handle.slot]
    ) {
        return SCHEDULER_ERROR_STATE;
    }
    MICROS_OBJ02_RETURN_BEGIN(
        store_outgoing ? MICROS_OBJ02_RETURN_USER : MICROS_OBJ02_RETURN_CAPTURED,
        hart->current_thread
    );
    scheduler_error = capture_outgoing_custody(
        objects, hart_handle, hart, frame, store_outgoing, &outgoing
    );
    if (scheduler_error != SCHEDULER_OK) {
        MICROS_OBJ02_RETURN_CANCEL();
        return scheduler_error;
    }
    if (
        smp_is_active()
        && outgoing.thread.generation != 0U
        && smp_thread_is_quiesced(outgoing.thread)
    ) {
        MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
        scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
        if (scheduler_error != SCHEDULER_OK) {
            return scheduler_error;
        }
        detach_quiesced_and_idle(runtime, objects, hart, frame, &accounting);
    }
    if (store_outgoing) {
        sched_control_check_thread_quantum(objects, outgoing.thread);
    }
    if (
        smp_is_active()
        && outgoing.thread.generation != 0U
        && !smp_affinity_allows_slot(
            objects->threads[outgoing.thread.slot].cpu_affinity_mask,
            micros_smp_online_slot_mask(),
            hart_slot
        )
    ) {
        struct micros_hart_handle target_hart = smp_select_target_hart_for_mask(
            objects,
            hart,
            objects->threads[outgoing.thread.slot].cpu_affinity_mask
        );
        bool migrated = false;

        if (target_hart.slot != hart_slot) {
            smp_rq_lock_two(hart_slot, target_hart.slot);
            if (
                hart->current_thread.slot == outgoing.thread.slot
                && hart->current_thread.generation == outgoing.thread.generation
            ) {
                struct micros_thread *ot = &objects->threads[outgoing.thread.slot];

                if ((ot->runtime_flags & THREAD_RTS_PREEMPTED) != 0U) {
                    ot->runtime_flags &= ~THREAD_RTS_PREEMPTED;
                    if (ot->runtime_flags == 0U && !ot->ready_linked) {
                        scheduler_core_queue_enqueue_head_prevalidated(
                            objects, hart, outgoing.thread
                        );
                    }
                }
                hart->current_thread = (struct micros_thread_handle){0, 0};
                hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
                hart->trap.primary_stack_top = hart->idle_primary_stack_top;
            }
            migrated = smp_migrate_thread_to_hart(objects, outgoing.thread, target_hart);
            if (migrated) {
                objects->harts[target_hart.slot].reschedule_pending = true;
            }
            smp_rq_unlock_two(hart_slot, target_hart.slot);
            if (migrated) {
                smp_lock_note_affinity_migration(smp_lock_table_global());
                smp_notify_runnable_thread(objects, outgoing.thread, hart);
            }
        }
        outgoing.thread.generation = 0U;
    }
    diagnostic_notify_pending(hart, frame);
    if (
        hart == kernel_object_runtime_boot_hart()
        && (
            sched_control_consume_user_timer_tick()
            || (
                runtime->scheduler_timer_enabled
                && hart->timer.initialized
                && hart->timer.active
                && riscv_read_time() >= hart->timer.deadline
            )
        )
    ) {
        sched_control_runtime_timer_tick();
    }
    pm_control_runtime_check_timer(riscv_read_time());
    ipc_filter_runtime_check_alarms(riscv_read_time());
    thread_control_check_futex_timeouts(objects, hart, riscv_read_time());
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
            MICROS_OBJ02_RETURN_CANCEL();
            return scheduler_runtime_map_object_error(error);
        }
        if (plan.action == SCHEDULER_RETURN_ENTER_IDLE) {
            scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
            if (scheduler_error != SCHEDULER_OK) {
                smp_rq_unlock(hart_slot);
                return scheduler_error;
            }
            scheduler_apply_return_plan(objects, &plan);
            hart->kernel_counter_ticks = accounting.kernel_total;
            hart->accounting_started_at = accounting.counter;
            hart->accounted_thread = (struct micros_thread_handle){0, 0};
            __atomic_store_n(
                &hart->accounting_owner,
                SCHEDULER_ACCOUNTING_IDLE,
                __ATOMIC_SEQ_CST
            );
            smp_rq_unlock(hart_slot);
            MICROS_OBJ02_RETURN_END(plan.selected);
            if (hart == kernel_object_runtime_boot_hart()) {
                load_accounting_on_tick(
                    load_accounting_runtime_state(), objects, riscv_read_time()
                );
            }
            smp_dispatch_pending_work(objects, hart);
            finish_idle_return_unlocked(runtime, hart, frame);
        }
        if (
            smp_is_active()
            && smp_thread_is_quiesced(plan.selected)
        ) {
            smp_rq_unlock(hart_slot);
            MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
            scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
            if (scheduler_error != SCHEDULER_OK) {
                return scheduler_error;
            }
            detach_quiesced_and_idle(runtime, objects, hart, frame, &accounting);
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

            if (
                hart->current_thread.slot == plan.selected.slot
                && hart->current_thread.generation == plan.selected.generation
            ) {
                struct micros_thread *st = &objects->threads[plan.selected.slot];

                if ((st->runtime_flags & THREAD_RTS_PREEMPTED) != 0U) {
                    st->runtime_flags &= ~THREAD_RTS_PREEMPTED;
                    if (st->runtime_flags == 0U && !st->ready_linked) {
                        scheduler_core_queue_enqueue_head_prevalidated(
                            objects, hart, plan.selected
                        );
                    }
                }
                hart->current_thread = (struct micros_thread_handle){0, 0};
                hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
                hart->trap.primary_stack_top = hart->idle_primary_stack_top;
            }
            smp_rq_unlock(hart_slot);
            if (
                outgoing.thread.generation != 0
                && plan.selected.slot == outgoing.thread.slot
                && plan.selected.generation == outgoing.thread.generation
            ) {
                outgoing.thread.generation = 0;
            }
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
        /* Atomically commit plan and claim plan.selected as hart->current_thread inside
         * the same RQ critical section so no peer hart can steal it or race ready_head. */
        scheduler_apply_return_plan(objects, &plan);
        smp_rq_unlock(hart_slot);

        if (outgoing.thread.generation != 0
            && plan.selected.slot == outgoing.thread.slot
            && plan.selected.generation == outgoing.thread.generation) {
            scheduler_runtime_copy_user_context(
                &runtime->selected_context[hart_slot], &outgoing.context
            );
        } else {
            scheduler_error = scheduler_runtime_load_selected_context(
                runtime, hart, plan.selected
            );
            if (scheduler_error != SCHEDULER_OK) {
                panic_invalid_context(hart, frame, false);
            }
        }
        scheduler_error = scheduler_runtime_validate_selected_thread(
            runtime,
            objects,
            hart,
            plan.selected
        );
        if (scheduler_error != SCHEDULER_OK) {
            panic_invalid_context(hart, frame, false);
        }
        if (!scheduler_runtime_preflight_completion(
            objects,
            plan.selected,
            &completion,
            hart,
            frame
        )) {
            if (
                outgoing.thread.generation != 0
                && plan.selected.slot == outgoing.thread.slot
                && plan.selected.generation == outgoing.thread.generation
            ) {
                outgoing.thread.generation = 0;
            }
            continue;
        }
        scheduler_runtime_commit_completion_or_panic(runtime, &completion, hart, frame);
        if (!scheduler_runtime_deliver_syscall_exit_stop(runtime, objects, plan.selected, hart)) {
            if (
                outgoing.thread.generation != 0
                && plan.selected.slot == outgoing.thread.slot
                && plan.selected.generation == outgoing.thread.generation
            ) {
                outgoing.thread.generation = 0;
            }
            continue;
        }
        if (!scheduler_runtime_deliver_staged_signal(runtime, objects, plan.selected, hart, frame)) {
            if (
                outgoing.thread.generation != 0
                && plan.selected.slot == outgoing.thread.slot
                && plan.selected.generation == outgoing.thread.generation
            ) {
                outgoing.thread.generation = 0;
            }
            continue;
        }
        if (smp_is_active() && smp_thread_is_quiesced(plan.selected)) {
            scheduler_runtime_copy_user_context(
                &objects->threads[plan.selected.slot].user_context,
                &runtime->selected_context[hart_slot]
            );
            MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
            scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
            if (scheduler_error != SCHEDULER_OK) {
                return scheduler_error;
            }
            detach_quiesced_and_idle(runtime, objects, hart, frame, &accounting);
        }
        break;
    }
    MICROS_OBJ02_RETURN_END(plan.selected);
    scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
    if (scheduler_error != SCHEDULER_OK) {
        return scheduler_error;
    }
    perf_runtime_record_thread_enter(hart, plan.selected);
    if (hart == kernel_object_runtime_boot_hart()) {
        load_accounting_on_tick(
            load_accounting_runtime_state(), objects, riscv_read_time()
        );
    }
    scheduler_runtime_enter_selected_thread(
        runtime,
        hart,
        plan.selected,
        &accounting,
        frame
    );
    smp_dispatch_pending_work(objects, hart);
    return SCHEDULER_OK;
}

enum micros_scheduler_error scheduler_select_user_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct scheduler_runtime_context *runtime =
        scheduler_runtime_state();

    return select_user_return(runtime, hart, frame, true);
}

enum micros_scheduler_error
scheduler_select_captured_user_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct scheduler_runtime_context *runtime =
        scheduler_runtime_state();

    return select_user_return(runtime, hart, frame, false);
}
