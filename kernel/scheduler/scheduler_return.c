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
    if (!micros_scheduler_invalid_test_report(
        hart,
        frame,
        outgoing
    )) {
        MICROS_TRAP_PANIC(
            hart == NULL ? 0 : hart->hardware_id,
            "scheduler-invalid-context-diagnostic",
            frame
        );
    }
#else
    (void)outgoing;
#endif
    MICROS_TRAP_PANIC(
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
            micros_hart_current_thread(
                objects,
                hart_handle,
                &current
            ) != MICROS_KERNEL_OBJECT_OK
        ) {
            return MICROS_SCHEDULER_ERROR_STATE;
        }
        scheduler_runtime_copy_user_context(
            &outgoing->context,
            (const struct micros_user_context *)frame
        );
        if (
            MICROS_OBJ02_VALIDATE_CONTEXT(current, &outgoing->context)
                != MICROS_USER_EXECUTION_OK
        ) {
            panic_invalid_context(hart, frame, true);
        }
        if (
            micros_user_execution_store_context(current, &outgoing->context)
                != MICROS_USER_EXECUTION_OK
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
        return MICROS_SCHEDULER_ERROR_STATE;
    }
    return MICROS_SCHEDULER_OK;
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
        && !micros_timer_prepare_return(hart)
    ) {
        return MICROS_SCHEDULER_ERROR_TIMER_REARM_FAILED;
    }
    scheduler_error = scheduler_runtime_preflight_kernel_interval(hart, accounting);
    if (scheduler_error != MICROS_SCHEDULER_OK) {
        return scheduler_error;
    }
    return MICROS_SCHEDULER_OK;
}

static _Noreturn void publish_idle_return(
    struct scheduler_runtime_context *runtime,
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct scheduler_accounting_commit *accounting
)
{
    size_t slot = scheduler_runtime_hart_slot(hart);

    scheduler_runtime_activate_prevalidated_root(
        hart,
        runtime->scheduler_kernel_root,
        frame
    );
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
    micros_perf_runtime_record_idle_enter(hart);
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

    micros_smp_rq_lock(slot);
    if (
        hart->current_thread.generation != 0U
        && hart->current_thread.slot < MICROS_THREAD_CAPACITY
    ) {
        struct micros_thread *cur = &objects->threads[hart->current_thread.slot];

        if ((cur->runtime_flags & MICROS_THREAD_RTS_PREEMPTED) != 0U) {
            cur->runtime_flags &= ~MICROS_THREAD_RTS_PREEMPTED;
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
    micros_smp_rq_unlock(slot);
    micros_smp_dispatch_pending_work(objects, hart);
    publish_idle_return(runtime, hart, frame, accounting);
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

    if ((sel->syscall_trace_flags & MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING) == 0U) {
        return true;
    }
    sel->syscall_trace_flags &= (uint8_t)~MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING;
    scheduler_runtime_copy_user_context(
        &sel->user_context, &runtime->selected_context[hart_slot]
    );
    if (
        micros_vm_dynamic_enqueue_pm_fault(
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
    struct micros_signal_frame sigframe;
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
            || frame_sp + sizeof(sigframe) > MICROS_USER_VIRTUAL_END
        ) {
            writable = false;
        }
    }
    if (writable) {
        current = frame_sp;
        remaining = sizeof(sigframe);
        while (remaining != 0) {
            uint64_t physical_address = 0;
            uint32_t permissions = 0;
            size_t contiguous = 0;
            size_t chunk;

            if (
                chunk_count >= 2
                || micros_user_address_space_translate(
                    thread->owner, current, &physical_address, &permissions, &contiguous
                ) != MICROS_USER_ADDRESS_SPACE_OK
                || (permissions & MICROS_SV39_PERMISSION_WRITE) == 0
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
    }
    if (!writable) {
        if (
            translate_failed
            && current >= MICROS_VM_DYNAMIC_BASE
            && current < MICROS_VM_DYNAMIC_LIMIT
            && micros_vm_dynamic_enqueue_vm_fault(
                thread->owner,
                selected,
                current,
                selected_ctx->sepc,
                MICROS_EXCEPTION_STORE_PAGE_FAULT
            )
        ) {
            /* Preserve committed IPC completion and staged signal while VM demand-maps/COW-splits. */
            scheduler_runtime_copy_user_context(&thread->user_context, selected_ctx);
            return false;
        }
        thread->signal_frame_pending = false;
        scheduler_runtime_clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
        if (
            !micros_vm_dynamic_enqueue_pm_fault(
                thread->owner, selected, MICROS_FAULT_CAUSE_SIGNAL_STACK
            )
        ) {
            scheduler_runtime_panic_scheduler_invariant(hart, "signal-stack-fault", frame);
        }
        return false;
    }
    scheduler_runtime_clear_bytes(&sigframe, sizeof(sigframe));
    sigframe.magic = MICROS_SIGNAL_FRAME_MAGIC;
    sigframe.version = MICROS_SIGNAL_FRAME_VERSION;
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
        micros_kernel_object_runtime_hart_handle(hart);
    size_t hart_slot = scheduler_runtime_hart_slot(hart);
    struct micros_scheduler_return_plan plan;
    struct scheduler_accounting_commit accounting;
    struct scheduler_completion_commit completion;
    struct scheduler_outgoing_context outgoing;
    enum micros_kernel_object_error error;
    enum micros_scheduler_error scheduler_error;

    if (
        !runtime->scheduler_initialized
        || objects == NULL
        || hart == NULL
        || frame == NULL
        || hart_handle.generation == 0U
        || hart != &objects->harts[hart_handle.slot]
    ) {
        return MICROS_SCHEDULER_ERROR_STATE;
    }
    MICROS_OBJ02_RETURN_BEGIN(
        store_outgoing ? MICROS_OBJ02_RETURN_USER : MICROS_OBJ02_RETURN_CAPTURED,
        hart->current_thread
    );
    scheduler_error = capture_outgoing_custody(
        objects, hart_handle, hart, frame, store_outgoing, &outgoing
    );
    if (scheduler_error != MICROS_SCHEDULER_OK) {
        MICROS_OBJ02_RETURN_CANCEL();
        return scheduler_error;
    }
    if (
        micros_smp_is_active()
        && outgoing.thread.generation != 0U
        && micros_smp_thread_is_quiesced(outgoing.thread)
    ) {
        MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
        scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
        if (scheduler_error != MICROS_SCHEDULER_OK) {
            return scheduler_error;
        }
        detach_quiesced_and_idle(runtime, objects, hart, frame, &accounting);
    }
    if (store_outgoing) {
        micros_sched_control_check_thread_quantum(objects, outgoing.thread);
    }
    if (
        micros_smp_is_active()
        && outgoing.thread.generation != 0U
        && !micros_smp_affinity_allows_slot(
            objects->threads[outgoing.thread.slot].cpu_affinity_mask,
            micros_smp_online_slot_mask(),
            hart_slot
        )
    ) {
        struct micros_hart_handle target_hart = micros_smp_select_target_hart_for_mask(
            objects,
            hart,
            objects->threads[outgoing.thread.slot].cpu_affinity_mask
        );

        micros_smp_rq_lock(hart_slot);
        if (
            hart->current_thread.slot == outgoing.thread.slot
            && hart->current_thread.generation == outgoing.thread.generation
        ) {
            struct micros_thread *ot = &objects->threads[outgoing.thread.slot];

            if ((ot->runtime_flags & MICROS_THREAD_RTS_PREEMPTED) != 0U) {
                ot->runtime_flags &= ~MICROS_THREAD_RTS_PREEMPTED;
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
        micros_smp_rq_unlock(hart_slot);
        if (
            target_hart.slot == hart_slot
            || !micros_smp_migrate_thread_runtime(objects, outgoing.thread, target_hart, hart)
        ) {
            scheduler_runtime_panic_scheduler_invariant(
                hart, "scheduler-affinity-migrate", frame
            );
        }
        outgoing.thread.generation = 0U;
    }
    micros_diagnostic_notify_pending(hart, frame);
    if (
        hart == micros_kernel_object_runtime_boot_hart()
        && (
            micros_sched_control_consume_user_timer_tick()
            || (
                runtime->scheduler_timer_enabled
                && hart->timer.initialized
                && hart->timer.active
                && riscv_read_time() >= hart->timer.deadline
            )
        )
    ) {
        micros_sched_control_runtime_timer_tick();
    }
    micros_pm_control_runtime_check_timer(riscv_read_time());
    micros_ipc_filter_runtime_check_alarms(riscv_read_time());
    micros_thread_control_check_futex_timeouts(objects, hart, riscv_read_time());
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
            MICROS_OBJ02_RETURN_CANCEL();
            return scheduler_runtime_map_object_error(error);
        }
        if (plan.action == MICROS_SCHEDULER_RETURN_ENTER_IDLE) {
            MICROS_OBJ02_RETURN_END(plan.selected);
            scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
            if (scheduler_error != MICROS_SCHEDULER_OK) {
                return scheduler_error;
            }
            micros_smp_rq_lock(hart_slot);
            micros_scheduler_apply_return_plan(objects, &plan);
            micros_smp_rq_unlock(hart_slot);
            if (hart == micros_kernel_object_runtime_boot_hart()) {
                micros_load_accounting_on_tick(
                    micros_load_accounting_runtime_state(), objects, riscv_read_time()
                );
            }
            micros_smp_dispatch_pending_work(objects, hart);
            publish_idle_return(runtime, hart, frame, &accounting);
        }
        if (
            micros_smp_is_active()
            && micros_smp_thread_is_quiesced(plan.selected)
        ) {
            MICROS_OBJ02_RETURN_END(((struct micros_thread_handle){0, 0}));
            scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
            if (scheduler_error != MICROS_SCHEDULER_OK) {
                return scheduler_error;
            }
            detach_quiesced_and_idle(runtime, objects, hart, frame, &accounting);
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

            micros_smp_rq_lock(hart_slot);
            if (
                hart->current_thread.slot == plan.selected.slot
                && hart->current_thread.generation == plan.selected.generation
            ) {
                hart->current_thread = (struct micros_thread_handle){0, 0};
                hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
                hart->trap.primary_stack_top = hart->idle_primary_stack_top;
            }
            micros_smp_rq_unlock(hart_slot);
            if (
                outgoing.thread.generation != 0
                && plan.selected.slot == outgoing.thread.slot
                && plan.selected.generation == outgoing.thread.generation
            ) {
                outgoing.thread.generation = 0;
            }
            if (
                target_hart.slot == hart_slot
                || !micros_smp_migrate_thread_runtime(objects, plan.selected, target_hart, hart)
            ) {
                scheduler_runtime_panic_scheduler_invariant(
                    hart, "scheduler-affinity-migrate", frame
                );
            }
            continue;
        }

        scheduler_error = scheduler_runtime_validate_selected_thread(
            runtime,
            objects,
            hart,
            plan.selected
        );
        if (scheduler_error != MICROS_SCHEDULER_OK) {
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
            if (scheduler_error != MICROS_SCHEDULER_OK) {
                panic_invalid_context(hart, frame, false);
            }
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
        break;
    }
    MICROS_OBJ02_RETURN_END(plan.selected);
    scheduler_error = prepare_timer_accounting(runtime, hart, &accounting);
    if (scheduler_error != MICROS_SCHEDULER_OK) {
        return scheduler_error;
    }
    micros_smp_rq_lock(hart_slot);
    micros_scheduler_apply_return_plan(objects, &plan);
    micros_smp_rq_unlock(hart_slot);
    micros_perf_runtime_record_thread_enter(hart, plan.selected);
    if (hart == micros_kernel_object_runtime_boot_hart()) {
        micros_load_accounting_on_tick(
            micros_load_accounting_runtime_state(), objects, riscv_read_time()
        );
    }
    scheduler_runtime_enter_selected_thread(
        runtime,
        hart,
        plan.selected,
        &accounting,
        frame
    );
    micros_smp_dispatch_pending_work(objects, hart);
    return MICROS_SCHEDULER_OK;
}

enum micros_scheduler_error micros_scheduler_select_user_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct scheduler_runtime_context *runtime =
        scheduler_runtime_state();

    return select_user_return(runtime, hart, frame, true);
}

enum micros_scheduler_error
micros_scheduler_select_captured_user_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct scheduler_runtime_context *runtime =
        scheduler_runtime_state();

    return select_user_return(runtime, hart, frame, false);
}
