#include "kernel/perf/perf_runtime.h"

#include "arch/riscv64/platform.h"
#include "kernel/perf/perf_core.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/kernel_object_runtime.h"

static size_t perf_hart_slot(const struct micros_hart *hart)
{
    struct micros_hart_handle handle = hart != NULL
        ? micros_kernel_object_runtime_hart_handle(hart)
        : micros_kernel_object_runtime_current_hart_handle();

    return handle.generation != 0U && handle.slot < MICROS_HART_CAPACITY
        ? (size_t)handle.slot
        : MICROS_HART_CAPACITY;
}

void micros_perf_runtime_record_syscall(
    const struct micros_hart *hart,
    uint64_t syscall_op
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_syscall(
        micros_perf_runtime_state(),
        perf_hart_slot(hart),
        syscall_op
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_ext_irq(
    const struct micros_hart *hart
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_ext_irq(
        micros_perf_runtime_state(),
        perf_hart_slot(hart)
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_soft_irq(
    const struct micros_hart *hart
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_soft_irq(
        micros_perf_runtime_state(),
        perf_hart_slot(hart)
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_context_switch(
    const struct micros_hart *hart
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_context_switch(
        micros_perf_runtime_state(),
        perf_hart_slot(hart)
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_thread_enter(
    const struct micros_hart *hart,
    struct micros_thread_handle next_thread
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_thread_enter(
        micros_perf_runtime_state(),
        perf_hart_slot(hart),
        next_thread
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_idle_enter(
    const struct micros_hart *hart
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_idle_enter(
        micros_perf_runtime_state(),
        perf_hart_slot(hart)
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_page_fault(
    const struct micros_hart *hart
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_page_fault(
        micros_perf_runtime_state(),
        perf_hart_slot(hart)
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_tlb_shootdown(
    const struct micros_hart *hart
)
{
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_tlb_shootdown(
        micros_perf_runtime_state(),
        perf_hart_slot(hart)
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}

void micros_perf_runtime_record_timer_tick(
    const struct micros_hart *hart,
    const struct micros_trap_frame *frame,
    uint32_t sample_mode
)
{
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    size_t hslot = perf_hart_slot(hart);
    uint32_t hid = hart != NULL ? (uint32_t)hart->hardware_id : (uint32_t)hslot;
    uint64_t pc = frame != NULL ? frame->sepc : 0U;
    uint64_t ra = frame != NULL ? frame->ra : 0U;
    micros_endpoint_t ep = MICROS_ENDPOINT_NONE;
    uint8_t tslot = 0U;

    if (
        sample_mode != MICROS_PERF_SAMPLE_IDLE
        && objects != NULL
        && hart != NULL
        && hart->current_thread.generation != 0U
        && hart->current_thread.slot < MICROS_THREAD_CAPACITY
    ) {
        const struct micros_thread *t = &objects->threads[hart->current_thread.slot];

        if (
            t->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && t->generation == hart->current_thread.generation
        ) {
            tslot = (uint8_t)(hart->current_thread.slot & 0xffU);
            if (
                t->owner.generation != 0U
                && t->owner.slot < MICROS_PROCESS_CAPACITY
                && objects->processes[t->owner.slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
                && objects->processes[t->owner.slot].generation == t->owner.generation
            ) {
                ep = objects->processes[t->owner.slot].primary_endpoint;
            }
        }
    }

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
    micros_perf_record_timer_tick(
        micros_perf_runtime_state(),
        hslot,
        hid,
        riscv_read_time(),
        pc,
        ra,
        ep,
        tslot,
        sample_mode
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
}
