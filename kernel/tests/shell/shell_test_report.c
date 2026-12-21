#include "kernel/tests/shell/shell_test_internal.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/platform/plic.h"
#include "kernel/scheduler/scheduler_core_private.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/trap.h"
#include "tests/qemu/init_shell_protocol.h"

static bool init_shell_other_harts_are_idle(const struct hart *self)
{
    const struct kernel_objects *objects;
    struct thread_handle self_thr;

    if (!smp_is_active()) {
        return true;
    }
    objects = kernel_object_runtime_registry();
    if (objects == NULL) {
        return true;
    }
    self_thr = self->current_thread;
    for (size_t i = 0; i < HART_CAPACITY; ++i) {
        const struct hart *h = &objects->harts[i];

        if (h == self || h->slot_state != KERNEL_OBJECT_SLOT_LIVE) {
            continue;
        }
        if (
            h->current_thread.generation != 0U
            || __atomic_load_n(&h->ready_count, __ATOMIC_ACQUIRE) != 0U
            || __atomic_load_n(&h->accounting_owner, __ATOMIC_ACQUIRE)
                != SCHEDULER_ACCOUNTING_IDLE
        ) {
            return false;
        }
    }
    for (size_t t = 0; t < THREAD_CAPACITY; ++t) {
        const struct thread *thr = &objects->threads[t];

        if (
            thr->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || !thr->scheduler_assigned
        ) {
            continue;
        }
        if (t == self_thr.slot && thr->generation == self_thr.generation) {
            continue;
        }
        if (thr->runtime_flags == 0U || thr->ready_linked) {
            return false;
        }
    }
    return true;
}

static bool init_shell_has_peer_runnable_on_self(
    const struct kernel_objects *objects,
    const struct hart *self,
    size_t self_slot
)
{
    struct thread_handle self_thr = self->current_thread;

    if (__atomic_load_n(&self->ready_count, __ATOMIC_ACQUIRE) > 1U) {
        return true;
    }
    for (size_t t = 0; t < THREAD_CAPACITY; ++t) {
        const struct thread *thr = &objects->threads[t];

        if (
            thr->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || !thr->scheduler_assigned
        ) {
            continue;
        }
        if (t == self_thr.slot && thr->generation == self_thr.generation) {
            continue;
        }
        if (
            thr->scheduler_hart.slot == self_slot
            && (thr->runtime_flags == 0U || thr->ready_linked)
        ) {
            return true;
        }
    }
    return false;
}

static void init_shell_wait_other_harts_idle(struct hart *self)
{
    struct kernel_objects *objects;
    size_t self_slot;

    if (!smp_is_active()) {
        return;
    }
    objects = kernel_object_runtime_authoritative_registry();
    if (objects == NULL) {
        return;
    }
    self_slot = kernel_object_runtime_current_hart_handle().slot;
    for (uint32_t attempt = 0U; attempt < 200000U; ++attempt) {
        bool other_busy = false;
        struct thread_handle self_thr = self->current_thread;

        /* Never spin starving a service thread queued on our own hart: yield immediately. */
        if (init_shell_has_peer_runnable_on_self(objects, self, self_slot)) {
            return;
        }
        for (size_t i = 0; i < HART_CAPACITY; ++i) {
            const struct hart *h = &objects->harts[i];

            if (h == self || h->slot_state != KERNEL_OBJECT_SLOT_LIVE) {
                continue;
            }
            enum scheduler_accounting_owner acct =
                __atomic_load_n(&h->accounting_owner, __ATOMIC_ACQUIRE);

            if (
                h->current_thread.generation != 0U
                || __atomic_load_n(&h->ready_count, __ATOMIC_ACQUIRE) != 0U
                || acct != SCHEDULER_ACCOUNTING_IDLE
            ) {
                other_busy = true;
                if (acct == SCHEDULER_ACCOUNTING_IDLE && h->ready_count != 0U) {
                    smp_send_reschedule_ipi_to_slot(i);
                }
            }
        }
        for (size_t t = 0; t < THREAD_CAPACITY; ++t) {
            const struct thread *thr = &objects->threads[t];

            if (
                thr->slot_state != KERNEL_OBJECT_SLOT_LIVE
                || !thr->scheduler_assigned
            ) {
                continue;
            }
            if (t == self_thr.slot && thr->generation == self_thr.generation) {
                continue;
            }
            if (thr->runtime_flags == 0U || thr->ready_linked) {
                if (thr->scheduler_hart.slot == self_slot) {
                    return;
                }
                other_busy = true;
                smp_kick_idle_hart(self);
                break;
            }
        }
        if (!other_busy) {
            if (self_slot < HART_CAPACITY) {
                smp_rq_lock(self_slot);
                if (
                    self_thr.generation != 0U
                    && self_thr.slot < THREAD_CAPACITY
                    && objects->threads[self_thr.slot].runtime_flags == THREAD_RTS_PREEMPTED
                    && !objects->threads[self_thr.slot].ready_linked
                ) {
                    objects->threads[self_thr.slot].runtime_flags = 0U;
                    scheduler_core_queue_enqueue_head_prevalidated(objects, self, self_thr);
                }
                smp_rq_unlock(self_slot);
            }
            return;
        }
        for (volatile int spin = 0; spin < 64; ++spin) {
        }
    }
}

static bool init_shell_retry_quiesce(
    struct init_shell_test_context *context,
    struct hart *hart
)
{
    uint64_t now = riscv_read_time();

    if (context->report_attempts == 0U) {
        context->retry_deadline_ticks =
            now + platform_ns_to_ticks_ceil(UINT64_C(2000000000));
    }
    if (context->report_attempts >= 8192U || now >= context->retry_deadline_ticks) {
        return false;
    }
    ++context->report_attempts;
    struct kernel_objects *objects = kernel_object_runtime_authoritative_registry();
    size_t self_slot = kernel_object_runtime_current_hart_handle().slot;
    bool self_peer = false;

    if (objects != NULL && self_slot < HART_CAPACITY) {
        struct thread_handle self_thr = hart->current_thread;

        self_peer = init_shell_has_peer_runnable_on_self(objects, hart, self_slot);
        /* Force scheduler_select_user_return to evaluate higher-priority and peer ready queues
         * on this hart instead of re-entering init's ebreak in a tight starvation loop. */
        smp_rq_lock(self_slot);
        if (self_thr.generation != 0U && self_thr.slot < THREAD_CAPACITY) {
            objects->threads[self_thr.slot].remaining_counter_ticks = 0U;
        }
        hart->reschedule_pending = true;
        smp_rq_unlock(self_slot);
        if (smp_is_active()) {
            smp_kick_idle_hart(hart);
        }
    }
    if (!self_peer) {
        uint64_t until = now + platform_ns_to_ticks_ceil(UINT64_C(500000));

        while (riscv_read_time() < until) {
        }
    }
    /* Return via sret without advancing sepc so queued service threads and pending PLIC IRQs
     * on this hart execute and drain before the next baseline/final quiescence check. */
    return true;
}

static _Noreturn void init_shell_report_failure(
    struct hart *hart,
    struct trap_frame *frame,
    const char *reason
)
{
    panic_seize();
    uart_write("MICROS_SHELL_TEST_FAILURE stage=");
    uart_write_hex64(frame->a0);
    uart_write(" detail=");
    uart_write_hex64(frame->a1);
    uart_write("\n");
    uart_flush();
    TRAP_PANIC(hart->hardware_id, reason, frame);
}

static bool init_shell_capture(
    struct elf_spawn_resources *resources,
    const struct hart *self,
    bool require_idle,
    bool *other_harts_idle_out
)
{
    uint64_t rq_mask = smp_online_slot_mask();
    bool other_idle;
    bool ok;

    /* Acquire kernel domain locks in strict ascending rank order:
     * OBJECTS(1) -> MM(2) -> GRANT(3) -> IPC(4) -> RQ(5) so periodic timer work
     * on peer harts (e.g. sched balance DS publish or net TIME_WAIT alarm) cannot
     * tear the snapshot between the idle check and the copy. */
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    smp_rq_lock_mask(rq_mask);
    other_idle = init_shell_other_harts_are_idle(self);
    if (other_harts_idle_out != NULL) {
        *other_harts_idle_out = other_idle;
    }
    if (require_idle && !other_idle) {
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return false;
    }
    ok = init_shell_test_runtime_state_valid()
        && init_shell_test_capture_kernel(&resources->kernel)
        && init_shell_test_capture_services(&resources->services);
    smp_rq_unlock_mask(rq_mask);
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (ok) {
        /* user_address_space_validate acquires LOCK_DOMAIN_MM (rank 2 > OBJECTS rank 1). */
        ok = init_shell_test_live_roots_valid();
    }
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
    return ok;
}

static uint32_t init_shell_expected_table_count(void)
{
    uint32_t total = VM_LOAD_PAGE_TABLE_FRAME_COUNT;

    for (size_t i = 0; i < INIT_SHELL_SERVICE_COUNT; ++i) {
        const struct bootstrap_image *img = &init_shell_boot_images[i];
        uint64_t base;
        uint64_t end;

        if (img->segment_count == 0 || img->image_end <= img->segments[0].virtual_address) {
            return 0U;
        }
        base = img->segments[0].virtual_address;
        end = img->image_end;
        total += 3U + (uint32_t)(((end - 1U) >> 21) - (base >> 21) + 1U);
    }
    return total;
}

static bool init_shell_runtime_idle(
    const struct elf_spawn_resources *resources
)
{
    uint32_t expected_tables = init_shell_expected_table_count();

    return resources->kernel.objects.live_process_count
            == INIT_SHELL_SERVICE_COUNT + 1
        && resources->kernel.objects.live_thread_count
            == INIT_SHELL_SERVICE_COUNT + 1
        && expected_tables != 0U
        && expected_tables <= ELF_SPAWN_TABLE_CAPACITY
        && resources->kernel.table_count == expected_tables
        && resources->kernel.grants.active_count == 0
        && resources->kernel.pm.active_transaction == 0
        && resources->kernel.pm.prepared.token == 0
        && resources->kernel.pm.exit.phase
            == PM_CONTROL_EXIT_NONE
        && resources->kernel.vm.load.phase
            == VM_LOAD_PHASE_IDLE
        && resources->kernel.vm.load.scratch_phase
            == VM_SCRATCH_CLEAR
        && resources->kernel.ownership.owner_counts[
            FRAME_OWNER_VM_TRANSFERABLE
        ] == 0
        && resources->kernel.ownership.owner_counts[
            FRAME_OWNER_VM_HIDDEN
        ] == 0
        && resources->kernel.ownership.owner_counts[
            FRAME_OWNER_VM_SHARED
        ] == 0
        && resources->kernel.ownership.owner_counts[
            FRAME_OWNER_VM_SHARED_RW
        ] == 0
        && resources->kernel.vm.vm_fault_count == 0
        && resources->kernel.vm.pm_fault_count == 0;
}

static bool init_shell_uart_empty(void)
{
    return uart_wait_transmitter_empty(UINT64_C(1000000));
}

static bool init_shell_baseline(
    struct init_shell_test_context *context,
    const struct hart *hart,
    struct process_handle process,
    endpoint_t endpoint
)
{
    if (
        context->phase != INIT_SHELL_TEST_BASELINE
        || !init_shell_capture(&context->baseline, hart, true, NULL)
        || !init_shell_runtime_idle(&context->baseline)
        || context->baseline.services.pm.last_pid != 1
        || !init_shell_test_services_idle(
            &context->baseline.services,
            endpoint
        )
    ) {
        return false;
    }
    context->init_process = process;
    context->init_endpoint = endpoint;
    context->phase = INIT_SHELL_TEST_FINAL;
    return true;
}

static bool init_shell_final(
    struct init_shell_test_context *context,
    const struct hart *hart,
    struct process_handle process
)
{
    return context->phase == INIT_SHELL_TEST_FINAL
        && process.slot == context->init_process.slot
        && process.generation == context->init_process.generation
        && init_shell_capture(&context->current, hart, true, NULL)
        && init_shell_runtime_idle(&context->current)
#ifdef MICROS_BUILD_FULL_OS
        && context->current.services.pm.last_pid > context->baseline.services.pm.last_pid
#else
        && context->current.services.pm.last_pid == INIT_SHELL_FINAL_PID
#endif
        && init_shell_test_services_idle(
            &context->current.services,
            context->init_endpoint
        )
        && elf_spawn_same_kernel_resources(
            &context->baseline.kernel,
            &context->current.kernel
        )
        && shell_same_service_resources(
            &context->baseline.services,
            &context->current.services
        )
        && init_shell_uart_empty();
}

static _Noreturn void init_shell_finish(
    struct hart *hart,
    struct trap_frame *frame
)
{
    const struct tty_handoff_runtime_state *tty;

    panic_seize();
    tty = tty_handoff_runtime_state();
    if (
        tty == NULL
        || tty->handoff.console_phase != TTY_CONSOLE_PANIC
        || tty->handoff.route_phase != TTY_ROUTE_PANIC
        || tty->handoff.claimed_source != 0
        || !plic_validate(PLIC_DISABLED)
        || riscv_external_interrupt_is_enabled()
        || !uart_console_panic_is_active()
    ) {
        TRAP_PANIC(
            hart->hardware_id,
            "shell-test-terminal-seize",
            frame
        );
    }
    uart_write(INIT_SHELL_PASS);
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
    uart_write(INIT_SHELL_FILE_PAGES_PASS);
#endif
    uart_flush();
    (void)sbi_system_reset(
        SBI_RESET_TYPE_SHUTDOWN,
        SBI_RESET_REASON_NONE
    );
    (void)sbi_system_reset(
        SBI_RESET_TYPE_COLD_REBOOT,
        SBI_RESET_REASON_NONE
    );
    for (;;) {
        __asm__ volatile("wfi");
    }
}

bool init_shell_test_process_report(
    struct hart *hart,
    struct trap_frame *frame
)
{
    struct init_shell_test_context *context =
        init_shell_test_context_get();
    struct process_handle process;
    endpoint_t endpoint;

    if (
        !init_shell_test_current_process(&process, &endpoint)
    ) {
        init_shell_report_failure(
            hart,
            frame,
            "shell-test-reporter"
        );
    }
    if (frame->a0 == INIT_SHELL_REPORT_FAILURE) {
        init_shell_report_failure(
            hart,
            frame,
            "shell-test-application-failure"
        );
    }
    if (frame->a1 != 1) {
        init_shell_report_failure(
            hart,
            frame,
            "shell-test-reporter"
        );
    }
    if (frame->a0 == INIT_SHELL_REPORT_BASELINE) {
        init_shell_wait_other_harts_idle(hart);
        if (init_shell_baseline(context, hart, process, endpoint)) {
            context->report_attempts = 0U;
            context->retry_deadline_ticks = 0U;
            frame->sepc += 4;
            return true;
        }
        context->phase = INIT_SHELL_TEST_BASELINE;
        if (init_shell_retry_quiesce(context, hart)) {
            return true;
        }
        init_shell_report_failure(
            hart,
            frame,
            "shell-test-baseline"
        );
    }
    if (frame->a0 == INIT_SHELL_REPORT_FINAL) {
        init_shell_wait_other_harts_idle(hart);
        if (
            init_shell_final(context, hart, process)
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
            && context->file_leaves_checked
#endif
        ) {
            init_shell_finish(hart, frame);
        }
        if (init_shell_retry_quiesce(context, hart)) {
            return true;
        }
        {
            uint64_t fail_mask = 0U;
            bool other_harts_idle = false;

            if (!init_shell_capture(&context->current, hart, false, &other_harts_idle)) {
                fail_mask |= UINT64_C(1) << 0;
            } else {
                uint32_t kdiff = elf_spawn_kernel_resource_diff_mask(
                    &context->baseline.kernel, &context->current.kernel
                );

                if (!init_shell_runtime_idle(&context->current)) {
                    fail_mask |= UINT64_C(1) << 1;
                }
                if (!init_shell_test_services_idle(
                    &context->current.services, context->init_endpoint
                )) {
                    fail_mask |= UINT64_C(1) << 2;
                }
                if (kdiff != 0U) {
                    fail_mask |= (UINT64_C(1) << 3) | ((uint64_t)kdiff << 8);
                }
                if (!shell_same_service_resources(
                    &context->baseline.services, &context->current.services
                )) {
                    fail_mask |= UINT64_C(1) << 4;
                }
            }
            if (!init_shell_uart_empty()) {
                fail_mask |= UINT64_C(1) << 5;
            }
            if (!other_harts_idle) {
                fail_mask |= UINT64_C(1) << 6;
            }
            frame->a1 = fail_mask;
        }
        init_shell_report_failure(
            hart,
            frame,
            "shell-test-final-resources"
        );
    }
    init_shell_report_failure(
        hart,
        frame,
        "shell-test-checkpoint"
    );
}
