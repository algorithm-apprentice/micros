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

static bool init_shell_other_harts_are_idle(const struct micros_hart *self)
{
    const struct micros_kernel_objects *objects;
    struct micros_thread_handle self_thr;

    if (!smp_is_active()) {
        return true;
    }
    objects = kernel_object_runtime_registry();
    if (objects == NULL) {
        return true;
    }
    self_thr = self->current_thread;
    for (size_t i = 0; i < HART_CAPACITY; ++i) {
        const struct micros_hart *h = &objects->harts[i];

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
        const struct micros_thread *thr = &objects->threads[t];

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

static void init_shell_wait_other_harts_idle(struct micros_hart *self)
{
    struct micros_kernel_objects *objects;

    if (!smp_is_active()) {
        return;
    }
    objects = kernel_object_runtime_authoritative_registry();
    if (objects == NULL) {
        return;
    }
    for (uint32_t attempt = 0U; attempt < 200000U; ++attempt) {
        bool other_busy = false;
        struct micros_thread_handle self_thr = self->current_thread;

        for (size_t i = 0; i < HART_CAPACITY; ++i) {
            const struct micros_hart *h = &objects->harts[i];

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
            const struct micros_thread *thr = &objects->threads[t];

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
                other_busy = true;
                smp_kick_idle_hart(self);
                break;
            }
        }
        if (!other_busy) {
            if (
                self_thr.generation != 0U
                && self_thr.slot < THREAD_CAPACITY
                && objects->threads[self_thr.slot].runtime_flags == THREAD_RTS_PREEMPTED
                && !objects->threads[self_thr.slot].ready_linked
            ) {
                objects->threads[self_thr.slot].runtime_flags = 0U;
                scheduler_core_queue_enqueue_head_prevalidated(objects, self, self_thr);
            }
            return;
        }
        for (volatile int spin = 0; spin < 64; ++spin) {
        }
    }
}

static _Noreturn void init_shell_report_failure(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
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
    struct micros_elf_spawn_resources *resources
)
{
    return init_shell_test_runtime_valid()
        && init_shell_test_capture_kernel(&resources->kernel)
        && init_shell_test_capture_services(&resources->services);
}

static uint32_t init_shell_expected_table_count(void)
{
    uint32_t total = VM_LOAD_PAGE_TABLE_FRAME_COUNT;

    for (size_t i = 0; i < MICROS_INIT_SHELL_SERVICE_COUNT; ++i) {
        const struct micros_bootstrap_image *img = &micros_init_shell_boot_images[i];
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
    const struct micros_elf_spawn_resources *resources
)
{
    uint32_t expected_tables = init_shell_expected_table_count();

    return resources->kernel.objects.live_process_count
            == MICROS_INIT_SHELL_SERVICE_COUNT + 1
        && resources->kernel.objects.live_thread_count
            == MICROS_INIT_SHELL_SERVICE_COUNT + 1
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
    struct micros_process_handle process,
    endpoint_t endpoint
)
{
    if (
        context->phase != INIT_SHELL_TEST_BASELINE
        || !init_shell_capture(&context->baseline)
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
    struct micros_process_handle process
)
{
    return context->phase == INIT_SHELL_TEST_FINAL
        && process.slot == context->init_process.slot
        && process.generation == context->init_process.generation
        && init_shell_capture(&context->current)
        && init_shell_runtime_idle(&context->current)
#ifdef MICROS_BUILD_FULL_OS
        && context->current.services.pm.last_pid > context->baseline.services.pm.last_pid
#else
        && context->current.services.pm.last_pid == MICROS_INIT_SHELL_FINAL_PID
#endif
        && init_shell_test_services_idle(
            &context->current.services,
            context->init_endpoint
        )
        && elf_spawn_same_kernel_resources(
            &context->baseline.kernel,
            &context->current.kernel
        )
        && micros_shell_same_service_resources(
            &context->baseline.services,
            &context->current.services
        )
        && init_shell_uart_empty();
}

static _Noreturn void init_shell_finish(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct micros_tty_handoff_runtime_state *tty;

    panic_seize();
    tty = micros_tty_handoff_runtime_state();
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
    uart_write(MICROS_INIT_SHELL_PASS);
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
    uart_write(MICROS_INIT_SHELL_FILE_PAGES_PASS);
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
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct init_shell_test_context *context =
        init_shell_test_context_get();
    struct micros_process_handle process;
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
    if (frame->a0 == MICROS_INIT_SHELL_REPORT_FAILURE) {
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
    if (frame->a0 == MICROS_INIT_SHELL_REPORT_BASELINE) {
        bool baseline_ok = false;

        for (unsigned attempt = 0U; attempt < 32U; ++attempt) {
            init_shell_wait_other_harts_idle(hart);
            if (
                init_shell_baseline(context, process, endpoint)
                && init_shell_other_harts_are_idle(hart)
            ) {
                baseline_ok = true;
                break;
            }
            context->phase = INIT_SHELL_TEST_BASELINE;
            {
                uint64_t until = riscv_read_time() + platform_ns_to_ticks_ceil(UINT64_C(500000));

                while (riscv_read_time() < until) {
                }
            }
        }
        if (!baseline_ok) {
            init_shell_report_failure(
                hart,
                frame,
                "shell-test-baseline"
            );
        }
        frame->sepc += 4;
        return true;
    }
    if (frame->a0 == MICROS_INIT_SHELL_REPORT_FINAL) {
        bool final_ok = false;

        for (unsigned attempt = 0U; attempt < 32U; ++attempt) {
            init_shell_wait_other_harts_idle(hart);
            if (
                init_shell_final(context, process)
                && init_shell_other_harts_are_idle(hart)
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
                && context->file_leaves_checked
#endif
            ) {
                final_ok = true;
                break;
            }
            {
                uint64_t until = riscv_read_time() + platform_ns_to_ticks_ceil(UINT64_C(500000));

                while (riscv_read_time() < until) {
                }
            }
        }
        if (!final_ok) {
            init_shell_report_failure(
                hart,
                frame,
                "shell-test-final-resources"
            );
        }
        init_shell_finish(hart, frame);
    }
    init_shell_report_failure(
        hart,
        frame,
        "shell-test-checkpoint"
    );
}
