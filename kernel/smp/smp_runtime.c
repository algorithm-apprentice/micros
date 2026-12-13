#include "kernel/smp/smp_runtime.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/platform/plic.h"
#include "kernel/scheduler/scheduler_runtime_internal.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"

_Static_assert(
    offsetof(struct micros_ticket_lock, serving_ticket) == 4U,
    "ticket lock serving_ticket offset must match arch/riscv64/user_entry.S"
);

extern void micros_secondary_hart_entry(void);
extern void micros_riscv_trap_install(struct micros_hart *hart);
extern _Noreturn void micros_riscv_exit_user_trap(
    struct micros_hart *hart,
    const struct micros_user_context *context,
    struct micros_ticket_lock *lock_or_null
);
extern void micros_scheduler_secondary_hart_prepare(struct micros_hart *hart);

uint64_t micros_smp_kernel_root_pa;

static _Alignas(4096) unsigned char
    smp_secondary_primary_stacks[MICROS_HART_CAPACITY - 1]
                                [MICROS_PRIMARY_TRAP_STACK_MIN_SIZE];
static _Alignas(4096) unsigned char
    smp_secondary_emergency_stacks[MICROS_HART_CAPACITY - 1]
                                  [MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE];
static struct micros_user_context smp_return_contexts[MICROS_HART_CAPACITY];

static struct micros_ticket_lock smp_kernel_lock;
static volatile uint8_t smp_lock_held_by_slot[MICROS_HART_CAPACITY];
static volatile int32_t smp_lock_owner_slot = -1;
static volatile uint64_t smp_online_hart_id_mask;
static volatile uint64_t smp_online_slot_mask;
static volatile size_t smp_online_count = 1U;
static volatile uint32_t smp_scheduler_ready;
static volatile bool smp_active;
static uint64_t smp_quiesce_bitmap[(MICROS_THREAD_CAPACITY + 63U) / 64U];
static uint8_t smp_quiesce_refcount[MICROS_THREAD_CAPACITY];
static uint32_t smp_quiesce_generation[MICROS_THREAD_CAPACITY];
static uint8_t smp_process_quiesce_refcount[MICROS_PROCESS_CAPACITY];
static uint32_t smp_process_quiesce_generation[MICROS_PROCESS_CAPACITY];

static size_t current_hart_slot(void)
{
    struct micros_hart_handle handle =
        micros_kernel_object_runtime_current_hart_handle();

    return handle.generation != 0U && handle.slot < MICROS_HART_CAPACITY
        ? (size_t)handle.slot
        : 0U;
}

static size_t slot_for_hart(const struct micros_hart *hart)
{
    struct micros_hart_handle handle =
        micros_kernel_object_runtime_hart_handle(hart);

    return handle.generation != 0U && handle.slot < MICROS_HART_CAPACITY
        ? (size_t)handle.slot
        : 0U;
}

void micros_smp_initialize(
    const struct micros_fdt_memory_map *memory_map,
    uintptr_t boot_hart_id,
    uint64_t kernel_root_pa
)
{
    uintptr_t secondary_ids[MICROS_HART_CAPACITY];
    size_t secondary_count = 0U;
    uint64_t expected_slot_mask;
    struct micros_hart_handle boot_handle =
        micros_kernel_object_runtime_boot_hart_handle();

    micros_smp_kernel_root_pa = kernel_root_pa;
    micros_ticket_lock_init(&smp_kernel_lock);
    for (size_t i = 0; i < MICROS_HART_CAPACITY; ++i) {
        smp_lock_held_by_slot[i] = 0U;
    }
    for (size_t i = 0; i < (MICROS_THREAD_CAPACITY + 63U) / 64U; ++i) {
        smp_quiesce_bitmap[i] = 0U;
    }
    for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
        smp_quiesce_refcount[i] = 0U;
    }
    smp_scheduler_ready = 0U;
    smp_active = false;
    smp_online_count = 1U;
    smp_online_hart_id_mask =
        (boot_hart_id < 64U) ? (UINT64_C(1) << (unsigned int)boot_hart_id) : 0U;
    smp_online_slot_mask =
        (boot_handle.slot < MICROS_HART_CAPACITY)
            ? (UINT64_C(1) << boot_handle.slot)
            : UINT64_C(1);

    if (memory_map == NULL || memory_map->cpu_count <= 1U) {
        return;
    }
    for (size_t i = 0; i < memory_map->cpu_count; ++i) {
        uintptr_t hid = (uintptr_t)memory_map->cpu_hart_ids[i];

        if (hid == boot_hart_id) {
            continue;
        }
        if (secondary_count < MICROS_HART_CAPACITY - 1U) {
            secondary_ids[secondary_count++] = hid;
        }
    }
    if (secondary_count == 0U) {
        return;
    }
    if (
        micros_kernel_object_runtime_expand_max_harts(1U + secondary_count)
            != MICROS_KERNEL_OBJECT_OK
    ) {
        MICROS_PANIC(boot_hart_id, "smp-expand-harts");
    }

    expected_slot_mask = smp_online_slot_mask;
    for (size_t i = 0; i < secondary_count; ++i) {
        struct micros_hart_handle sec_handle = {0, 0};
        struct micros_hart *sec_hart = NULL;
        uintptr_t pbot = (uintptr_t)&smp_secondary_primary_stacks[i][0];
        uintptr_t ptop = pbot + MICROS_PRIMARY_TRAP_STACK_MIN_SIZE;
        uintptr_t ebot = (uintptr_t)&smp_secondary_emergency_stacks[i][0];
        uintptr_t etop = ebot + MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE;

        if (
            micros_kernel_object_runtime_register_secondary_hart(
                secondary_ids[i],
                pbot,
                ptop,
                ebot,
                etop,
                &sec_handle,
                &sec_hart
            ) != MICROS_KERNEL_OBJECT_OK
            || sec_hart == NULL
        ) {
            MICROS_PANIC(boot_hart_id, "smp-register-hart");
        }
        expected_slot_mask |= UINT64_C(1) << sec_handle.slot;
        __asm__ volatile("fence rw, rw" : : : "memory");
        if (
            sbi_hart_start(
                secondary_ids[i],
                (uintptr_t)micros_secondary_hart_entry,
                (uintptr_t)sec_hart
            ) != 0
        ) {
            MICROS_PANIC(boot_hart_id, "smp-hart-start");
        }
    }

    /* Wait for all secondary harts to activate Sv39, install traps, and publish online bits. */
    {
        uint64_t deadline = riscv_read_time() + UINT64_C(50000000);

        while (
            __atomic_load_n(&smp_online_slot_mask, __ATOMIC_ACQUIRE)
                != expected_slot_mask
        ) {
            if (riscv_read_time() >= deadline) {
                MICROS_PANIC(boot_hart_id, "smp-hart-timeout");
            }
        }
    }

    /*
     * On QEMU virt, PLIC Context 1 routes external interrupts to hardware
     * hart 0 S-mode. Fail explicitly if hart 0 was omitted or disabled in FDT.
     */
    if ((__atomic_load_n(&smp_online_hart_id_mask, __ATOMIC_ACQUIRE) & UINT64_C(1)) == 0U) {
        MICROS_PANIC(boot_hart_id, "smp-hart0-missing");
    }

    /*
     * OpenSBI warm-initializes each secondary hart's PLIC context during
     * sbi_hart_start(). If the boot hart was not hart 0, starting hart 0
     * resets PLIC context 1's threshold register, so re-initialize PLIC
     * cleanly once all secondary harts are online.
     */
    if (!micros_plic_initialize()) {
        MICROS_PANIC(boot_hart_id, "smp-plic-reinit");
    }

    riscv_software_interrupt_enable();
    __atomic_store_n(&smp_active, true, __ATOMIC_RELEASE);

    uart_write("MICROS_SMP_READY harts=");
    uart_write_hex64((uint64_t)(1U + secondary_count));
    uart_write(" online=");
    uart_write_hex64((uint64_t)__atomic_load_n(&smp_online_count, __ATOMIC_ACQUIRE));
    uart_write("\n");
    uart_flush();
}

void micros_smp_release_secondary_harts(void)
{
    if (!micros_smp_is_active()) {
        return;
    }
    __atomic_store_n(&smp_scheduler_ready, 1U, __ATOMIC_RELEASE);
}

bool micros_smp_is_active(void)
{
    return __atomic_load_n(&smp_active, __ATOMIC_ACQUIRE);
}

size_t micros_smp_online_hart_count(void)
{
    return __atomic_load_n(&smp_online_count, __ATOMIC_ACQUIRE);
}

uint64_t micros_smp_online_slot_mask(void)
{
    return __atomic_load_n(&smp_online_slot_mask, __ATOMIC_ACQUIRE);
}

uint64_t micros_smp_online_hart_id_mask(void)
{
    return __atomic_load_n(&smp_online_hart_id_mask, __ATOMIC_ACQUIRE);
}

void micros_smp_kernel_lock_acquire(void)
{
    size_t slot;

    if (!micros_smp_is_active()) {
        return;
    }
    (void)riscv_irq_save();
    slot = current_hart_slot();
    if (smp_lock_held_by_slot[slot] != 0U) {
        MICROS_PANIC(slot, "smp-lock-recursive");
    }
    micros_ticket_lock_acquire(&smp_kernel_lock);
    if (__atomic_exchange_n(&smp_lock_owner_slot, (int32_t)slot, __ATOMIC_ACQ_REL) != -1) {
        MICROS_PANIC(slot, "smp-lock-overlap");
    }
    smp_lock_held_by_slot[slot] = 1U;
}

void micros_smp_kernel_lock_release(void)
{
    size_t slot;

    if (!micros_smp_is_active()) {
        return;
    }
    slot = current_hart_slot();
    if (smp_lock_held_by_slot[slot] != 0U) {
        smp_lock_held_by_slot[slot] = 0U;
        if (__atomic_exchange_n(&smp_lock_owner_slot, -1, __ATOMIC_ACQ_REL) != (int32_t)slot) {
            MICROS_PANIC(slot, "smp-unlock-mismatch");
        }
        micros_ticket_lock_release(&smp_kernel_lock);
    }
}

void micros_smp_kernel_lock_release_if_held(void)
{
    micros_smp_kernel_lock_release();
}

struct micros_ticket_lock *micros_smp_kernel_lock_prepare_exit(void)
{
    size_t slot;

    if (!micros_smp_is_active()) {
        return NULL;
    }
    slot = current_hart_slot();
    if (smp_lock_held_by_slot[slot] == 0U) {
        return NULL;
    }
    smp_lock_held_by_slot[slot] = 0U;
    if (__atomic_exchange_n(&smp_lock_owner_slot, -1, __ATOMIC_ACQ_REL) != (int32_t)slot) {
        MICROS_PANIC(slot, "smp-exit-unlock-mismatch");
    }
    return &smp_kernel_lock;
}

bool micros_smp_kernel_lock_is_held_by_current(void)
{
    if (!micros_smp_is_active()) {
        return false;
    }
    return smp_lock_held_by_slot[current_hart_slot()] != 0U;
}

struct micros_user_context *micros_smp_return_context_for_hart(
    const struct micros_hart *hart
)
{
    return &smp_return_contexts[slot_for_hart(hart)];
}

_Noreturn void micros_smp_exit_to_user(
    struct micros_hart *hart,
    const struct micros_user_context *context
)
{
    struct micros_user_context *private_ctx =
        micros_smp_return_context_for_hart(hart);
    struct micros_ticket_lock *lock_ptr;

    if (private_ctx != context) {
        scheduler_runtime_copy_user_context(private_ctx, context);
    }
    lock_ptr = micros_smp_kernel_lock_prepare_exit();
    micros_riscv_exit_user_trap(hart, private_ctx, lock_ptr);
}

void micros_smp_send_reschedule_ipi_to_slot(size_t target_slot)
{
    const struct micros_kernel_objects *objects;
    const struct micros_hart *target;

    if (!micros_smp_is_active() || target_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    objects = micros_kernel_object_runtime_registry();
    if (objects == NULL) {
        return;
    }
    target = &objects->harts[target_slot];
    if (
        target->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || target->hardware_id >= 64U
    ) {
        return;
    }
    (void)sbi_send_ipi(UINT64_C(1) << (unsigned int)target->hardware_id, 0U);
}

void micros_smp_kick_idle_hart(const struct micros_hart *exclude_hart)
{
    const struct micros_kernel_objects *objects;
    size_t exclude_slot;
    size_t target_slot = 0U;

    if (!micros_smp_is_active()) {
        return;
    }
    objects = micros_kernel_object_runtime_registry();
    if (objects == NULL) {
        return;
    }
    exclude_slot = exclude_hart != NULL ? slot_for_hart(exclude_hart) : MICROS_HART_CAPACITY;
    if (
        micros_smp_select_idle_hart(
            objects,
            micros_smp_online_slot_mask(),
            exclude_slot,
            &target_slot
        )
    ) {
        micros_smp_send_reschedule_ipi_to_slot(target_slot);
    }
}

void micros_smp_kick_all_other_harts(const struct micros_hart *exclude_hart)
{
    uintptr_t self_id;
    uint64_t mask;

    if (!micros_smp_is_active()) {
        return;
    }
    if (exclude_hart == NULL) {
        exclude_hart = micros_kernel_object_runtime_current_hart();
    }
    self_id = exclude_hart != NULL ? exclude_hart->hardware_id : 0U;
    mask = micros_smp_other_harts_mask(micros_smp_online_hart_id_mask(), self_id);
    if (mask != 0U) {
        (void)sbi_send_ipi(mask, 0U);
    }
}

void micros_smp_notify_runnable_thread(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    const struct micros_hart *current_hart
)
{
    const struct micros_thread *thread;
    size_t self_slot;
    size_t owner_slot;

    if (
        !micros_smp_is_active()
        || objects == NULL
        || thread_handle.slot >= MICROS_THREAD_CAPACITY
        || thread_handle.generation == 0U
    ) {
        return;
    }
    thread = &objects->threads[thread_handle.slot];
    if (
        thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != thread_handle.generation
        || !thread->scheduler_assigned
        || thread->runtime_flags != 0U
    ) {
        return;
    }
    owner_slot = thread->scheduler_hart.slot;
    self_slot = current_hart != NULL ? slot_for_hart(current_hart) : current_hart_slot();
    if (owner_slot < MICROS_HART_CAPACITY && owner_slot != self_slot) {
        const struct micros_hart *owner_hart = &objects->harts[owner_slot];

        if (
            owner_hart->current_thread.generation == 0U
            || owner_hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_IDLE
        ) {
            micros_smp_send_reschedule_ipi_to_slot(owner_slot);
            return;
        }
        /* Owner hart is already running another thread; wake any idle hart to steal! */
        micros_smp_kick_idle_hart(current_hart);
        return;
    }
    /* Runnable thread landed on current hart; if any other hart is idle, wake it to steal! */
    micros_smp_kick_idle_hart(current_hart);
}

void micros_smp_dispatch_pending_work(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *current_hart
)
{
    uint64_t online_slots;
    size_t self_slot;
    size_t excess_work = 0U;
    uint64_t ipi_hart_id_mask = 0U;

    if (!micros_smp_is_active() || objects == NULL) {
        return;
    }
    online_slots = micros_smp_online_slot_mask();
    self_slot = current_hart != NULL ? slot_for_hart(current_hart) : current_hart_slot();

    for (size_t slot = 0; slot < MICROS_HART_CAPACITY; ++slot) {
        const struct micros_hart *h = &objects->harts[slot];

        if ((online_slots & (UINT64_C(1) << slot)) == 0U) {
            continue;
        }
        if (h->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || !h->trap_installed) {
            continue;
        }
        if (h->current_thread.generation != 0U && h->ready_count > 1U) {
            excess_work += (size_t)(h->ready_count - 1U);
        } else if (h->current_thread.generation == 0U && h->ready_count > 1U) {
            excess_work += (size_t)(h->ready_count - 1U);
        }
        if (
            slot != self_slot
            && (
                (
                    h->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_IDLE
                    && h->ready_count > 0U
                )
                || (
                    h->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_THREAD
                    && h->reschedule_pending
                )
            )
            && h->hardware_id < 64U
        ) {
            ipi_hart_id_mask |= UINT64_C(1) << (unsigned int)h->hardware_id;
        }
    }

    if (excess_work > 0U) {
        for (size_t slot = 0; slot < MICROS_HART_CAPACITY && excess_work > 0U; ++slot) {
            const struct micros_hart *h = &objects->harts[slot];

            if (slot == self_slot || (online_slots & (UINT64_C(1) << slot)) == 0U) {
                continue;
            }
            if (
                h->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
                && h->trap_installed
                && h->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_IDLE
                && h->current_thread.generation == 0U
                && h->ready_count == 0U
                && h->hardware_id < 64U
            ) {
                uint64_t bit = UINT64_C(1) << (unsigned int)h->hardware_id;

                if ((ipi_hart_id_mask & bit) == 0U) {
                    ipi_hart_id_mask |= bit;
                    --excess_work;
                }
            }
        }
    }

    if (ipi_hart_id_mask != 0U) {
        (void)sbi_send_ipi(ipi_hart_id_mask, 0U);
    }
}

void micros_smp_tlb_shootdown_all(void)
{
    const struct micros_hart *self;
    uint64_t other_mask;

    if (!micros_smp_is_active()) {
        return;
    }
    self = micros_kernel_object_runtime_current_hart();
    other_mask = micros_smp_other_harts_mask(
        micros_smp_online_hart_id_mask(),
        self != NULL ? self->hardware_id : 0U
    );
    if (other_mask != 0U) {
        micros_perf_runtime_record_tlb_shootdown(self);
        (void)sbi_remote_sfence_vma(other_mask, 0U, 0U, UINT64_MAX);
    }
}

void micros_smp_tlb_shootdown_page(uint64_t virtual_address)
{
    const struct micros_hart *self;
    uint64_t other_mask;

    if (!micros_smp_is_active()) {
        return;
    }
    self = micros_kernel_object_runtime_current_hart();
    other_mask = micros_smp_other_harts_mask(
        micros_smp_online_hart_id_mask(),
        self != NULL ? self->hardware_id : 0U
    );
    if (other_mask != 0U) {
        micros_perf_runtime_record_tlb_shootdown(self);
        (void)sbi_remote_sfence_vma(
            other_mask,
            0U,
            virtual_address & ~(uint64_t)(MICROS_SV39_PAGE_SIZE - 1U),
            MICROS_SV39_PAGE_SIZE
        );
    }
}

void micros_smp_icache_shootdown_all(void)
{
    const struct micros_hart *self;
    uint64_t other_mask;

    if (!micros_smp_is_active()) {
        return;
    }
    self = micros_kernel_object_runtime_current_hart();
    other_mask = micros_smp_other_harts_mask(
        micros_smp_online_hart_id_mask(),
        self != NULL ? self->hardware_id : 0U
    );
    if (other_mask != 0U) {
        (void)sbi_remote_fence_i(other_mask, 0U);
    }
}

void micros_riscv_publish_page_table(void)
{
    micros_riscv_local_sfence_vma();
    micros_smp_tlb_shootdown_all();
}

void micros_riscv_publish_page_table_address(uint64_t virtual_address)
{
    micros_riscv_local_sfence_vma_address(virtual_address);
    micros_smp_tlb_shootdown_page(virtual_address);
}

void micros_riscv_publish_instructions(void)
{
    __asm__ volatile("fence.i" ::: "memory");
    micros_smp_icache_shootdown_all();
}

static bool thread_is_pending_vm_commit(struct micros_thread_handle thread)
{
    const struct micros_kernel_objects *objects;
    const struct micros_vm_handoff_state *vm;
    uint16_t proc_slot;

    if (thread.generation == 0U || thread.slot >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    objects = micros_kernel_object_runtime_registry();
    vm = micros_vm_handoff_runtime_state();
    if (objects == NULL || vm == NULL) {
        return false;
    }
    if (
        objects->threads[thread.slot].slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || objects->threads[thread.slot].generation != thread.generation
    ) {
        return false;
    }
    proc_slot = objects->threads[thread.slot].owner.slot;
    return (
        proc_slot < MICROS_PROCESS_CAPACITY
        && vm->mappings[proc_slot].phase
            == MICROS_VM_KERNEL_MAPPING_ACTIVATED_PENDING_COMMIT
    );
}

bool micros_smp_process_is_quiesced(struct micros_process_handle process)
{
    if (process.generation == 0U || process.slot >= MICROS_PROCESS_CAPACITY) {
        return false;
    }
    return smp_process_quiesce_refcount[process.slot] > 0U
        && smp_process_quiesce_generation[process.slot] == process.generation;
}

bool micros_smp_thread_is_quiesced(struct micros_thread_handle thread)
{
    if (thread.generation == 0U || thread.slot >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    if (
        smp_quiesce_refcount[thread.slot] > 0U
        && smp_quiesce_generation[thread.slot] == thread.generation
        && (
            smp_quiesce_bitmap[thread.slot / 64U]
            & (UINT64_C(1) << (thread.slot % 64U))
        ) != 0U
    ) {
        return true;
    }
    return thread_is_pending_vm_commit(thread);
}

enum micros_smp_quiesce_result micros_smp_quiesce_thread(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_hart *current_hart
)
{
    const struct micros_thread *resolved;
    uint64_t deadline;

    if (
        !micros_smp_is_active()
        || objects == NULL
        || thread.generation == 0U
        || thread.slot >= MICROS_THREAD_CAPACITY
        || micros_thread_resolve(objects, thread, &resolved) != MICROS_KERNEL_OBJECT_OK
    ) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    if (smp_quiesce_refcount[thread.slot] == 0U) {
        smp_quiesce_generation[thread.slot] = thread.generation;
    } else if (smp_quiesce_generation[thread.slot] != thread.generation) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    if (smp_quiesce_refcount[thread.slot] == UINT8_MAX) {
        return MICROS_SMP_QUIESCE_TIMEOUT;
    }
    ++smp_quiesce_refcount[thread.slot];
    smp_quiesce_bitmap[thread.slot / 64U] |=
        UINT64_C(1) << (thread.slot % 64U);

    deadline = riscv_read_time() + UINT64_C(50000000);
    for (;;) {
        struct micros_hart *running_hart = NULL;

        if (micros_thread_resolve(objects, thread, &resolved) != MICROS_KERNEL_OBJECT_OK) {
            if (
                smp_quiesce_refcount[thread.slot] > 0U
                && smp_quiesce_generation[thread.slot] == thread.generation
            ) {
                --smp_quiesce_refcount[thread.slot];
                if (smp_quiesce_refcount[thread.slot] == 0U) {
                    smp_quiesce_generation[thread.slot] = 0U;
                    smp_quiesce_bitmap[thread.slot / 64U] &=
                        ~(UINT64_C(1) << (thread.slot % 64U));
                }
            }
            return MICROS_SMP_QUIESCE_NOT_NEEDED;
        }
        for (size_t i = 0; i < MICROS_HART_CAPACITY; ++i) {
            struct micros_hart *h = &objects->harts[i];

            if (h == current_hart || h->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE) {
                continue;
            }
            if (
                h->current_thread.slot == thread.slot
                && h->current_thread.generation == thread.generation
            ) {
                running_hart = h;
                break;
            }
        }
        if (running_hart == NULL) {
            return MICROS_SMP_QUIESCE_ACTIVE;
        }
        if (riscv_read_time() >= deadline) {
            if (
                smp_quiesce_refcount[thread.slot] > 0U
                && smp_quiesce_generation[thread.slot] == thread.generation
            ) {
                --smp_quiesce_refcount[thread.slot];
                if (smp_quiesce_refcount[thread.slot] == 0U) {
                    smp_quiesce_generation[thread.slot] = 0U;
                    smp_quiesce_bitmap[thread.slot / 64U] &=
                        ~(UINT64_C(1) << (thread.slot % 64U));
                }
            }
            return MICROS_SMP_QUIESCE_TIMEOUT;
        }
        running_hart->reschedule_pending = true;
        if (running_hart->hardware_id < 64U) {
            (void)sbi_send_ipi(
                UINT64_C(1) << (unsigned int)running_hart->hardware_id,
                0U
            );
        }
        micros_smp_kernel_lock_release();
        for (volatile int spin = 0; spin < 16; ++spin) {
        }
        micros_smp_kernel_lock_acquire();
    }
}

enum micros_smp_quiesce_result micros_smp_quiesce_endpoint(
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    uint32_t endpoint,
    const struct micros_hart *current_hart,
    struct micros_thread_handle *quiesced_out
)
{
    const struct micros_endpoint_record *record;
    const struct micros_process *process;
    enum micros_smp_quiesce_result result;

    if (quiesced_out != NULL) {
        *quiesced_out = (struct micros_thread_handle){0, 0};
    }
    if (!micros_smp_is_active() || objects == NULL || registry == NULL) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    if (
        micros_endpoint_resolve_active(registry, objects, endpoint, &record)
            != MICROS_ENDPOINT_OK
        || micros_process_resolve(objects, record->owner, &process)
            != MICROS_KERNEL_OBJECT_OK
        || process->sole_thread.generation == 0U
    ) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    result = micros_smp_quiesce_thread(objects, process->sole_thread, current_hart);
    if (result == MICROS_SMP_QUIESCE_ACTIVE && quiesced_out != NULL) {
        *quiesced_out = process->sole_thread;
    }
    return result;
}

void micros_smp_clear_quiesced_thread(struct micros_thread_handle thread)
{
    if (thread.slot >= MICROS_THREAD_CAPACITY) {
        return;
    }
    if (
        thread.generation != 0U
        && smp_quiesce_refcount[thread.slot] > 0U
        && smp_quiesce_generation[thread.slot] != thread.generation
    ) {
        return;
    }
    smp_quiesce_refcount[thread.slot] = 0U;
    smp_quiesce_generation[thread.slot] = 0U;
    smp_quiesce_bitmap[thread.slot / 64U] &=
        ~(UINT64_C(1) << (thread.slot % 64U));
}

void micros_smp_unquiesce_thread(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_hart *current_hart
)
{
    if (thread.generation == 0U || thread.slot >= MICROS_THREAD_CAPACITY) {
        return;
    }
    if (
        smp_quiesce_refcount[thread.slot] == 0U
        || smp_quiesce_generation[thread.slot] != thread.generation
    ) {
        return;
    }
    --smp_quiesce_refcount[thread.slot];
    if (smp_quiesce_refcount[thread.slot] == 0U) {
        smp_quiesce_generation[thread.slot] = 0U;
        smp_quiesce_bitmap[thread.slot / 64U] &=
            ~(UINT64_C(1) << (thread.slot % 64U));
        micros_smp_notify_runnable_thread(objects, thread, current_hart);
    }
}

void micros_smp_unquiesce_set(
    const struct micros_kernel_objects *objects,
    struct micros_smp_quiesce_set *set,
    const struct micros_hart *current_hart
)
{
    if (set == NULL) {
        return;
    }
    for (size_t i = 0; i < set->count && i < MICROS_PROCESS_MAX_THREADS; ++i) {
        micros_smp_unquiesce_thread(objects, set->threads[i], current_hart);
    }
    if (
        set->process_locked
        && set->process.slot < MICROS_PROCESS_CAPACITY
        && smp_process_quiesce_refcount[set->process.slot] > 0U
        && smp_process_quiesce_generation[set->process.slot] == set->process.generation
    ) {
        --smp_process_quiesce_refcount[set->process.slot];
        if (smp_process_quiesce_refcount[set->process.slot] == 0U) {
            smp_process_quiesce_generation[set->process.slot] = 0U;
        }
    }
    set->process_locked = false;
    set->process = (struct micros_process_handle){0, 0};
    set->count = 0U;
}

static bool qset_contains(
    const struct micros_smp_quiesce_set *set,
    struct micros_thread_handle thread
)
{
    for (size_t i = 0; i < set->count; ++i) {
        if (
            set->threads[i].slot == thread.slot
            && set->threads[i].generation == thread.generation
        ) {
            return true;
        }
    }
    return false;
}

enum micros_smp_quiesce_result micros_smp_quiesce_process(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    const struct micros_hart *current_hart,
    struct micros_thread_handle skip_thread,
    struct micros_smp_quiesce_set *set_out
)
{
    struct micros_thread_handle collected[MICROS_PROCESS_MAX_THREADS];
    size_t count = 0U;

    if (set_out != NULL) {
        set_out->count = 0U;
        set_out->process_locked = false;
        set_out->process = (struct micros_process_handle){0, 0};
    }
    if (
        !micros_smp_is_active()
        || objects == NULL
        || set_out == NULL
        || process.generation == 0U
        || process.slot >= MICROS_PROCESS_CAPACITY
    ) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    if (smp_process_quiesce_refcount[process.slot] == 0U) {
        smp_process_quiesce_generation[process.slot] = process.generation;
    } else if (smp_process_quiesce_generation[process.slot] != process.generation) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    if (smp_process_quiesce_refcount[process.slot] == UINT8_MAX) {
        return MICROS_SMP_QUIESCE_TIMEOUT;
    }
    ++smp_process_quiesce_refcount[process.slot];
    set_out->process = process;
    set_out->process_locked = true;

    for (;;) {
        bool added_any = false;

        if (!micros_process_collect_live_threads(
                objects, process, collected, MICROS_PROCESS_MAX_THREADS, &count
            )) {
            micros_smp_unquiesce_set(objects, set_out, current_hart);
            return MICROS_SMP_QUIESCE_NOT_NEEDED;
        }
        for (size_t i = 0; i < count; ++i) {
            enum micros_smp_quiesce_result qres;

            if (
                (skip_thread.generation != 0U
                    && collected[i].slot == skip_thread.slot
                    && collected[i].generation == skip_thread.generation)
                || qset_contains(set_out, collected[i])
            ) {
                continue;
            }
            if (set_out->count >= MICROS_PROCESS_MAX_THREADS) {
                micros_smp_unquiesce_set(objects, set_out, current_hart);
                return MICROS_SMP_QUIESCE_TIMEOUT;
            }
            qres = micros_smp_quiesce_thread(objects, collected[i], current_hart);
            if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
                micros_smp_unquiesce_set(objects, set_out, current_hart);
                return MICROS_SMP_QUIESCE_TIMEOUT;
            }
            if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
                set_out->threads[set_out->count++] = collected[i];
                added_any = true;
            }
        }
        if (!added_any) {
            break;
        }
    }
    return MICROS_SMP_QUIESCE_ACTIVE;
}

enum micros_smp_quiesce_result micros_smp_quiesce_endpoint_all(
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    uint32_t endpoint,
    const struct micros_hart *current_hart,
    struct micros_smp_quiesce_set *set_out
)
{
    const struct micros_endpoint_record *record;

    if (set_out != NULL) {
        set_out->count = 0U;
    }
    if (!micros_smp_is_active() || objects == NULL || registry == NULL || set_out == NULL) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    if (
        micros_endpoint_resolve_active(registry, objects, endpoint, &record)
            != MICROS_ENDPOINT_OK
    ) {
        return MICROS_SMP_QUIESCE_NOT_NEEDED;
    }
    return micros_smp_quiesce_process(
        objects,
        record->owner,
        current_hart,
        (struct micros_thread_handle){0, 0},
        set_out
    );
}

struct micros_hart_handle micros_smp_select_target_hart(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *current_hart
)
{
    static size_t rr_cursor;
    struct micros_hart_handle fallback = micros_kernel_object_runtime_boot_hart_handle();
    size_t current_slot = MICROS_HART_CAPACITY;
    size_t idle_slot = MICROS_HART_CAPACITY;
    uint64_t online_slots;

    if (current_hart != NULL) {
        struct micros_hart_handle cur = micros_kernel_object_runtime_hart_handle(current_hart);

        if (cur.generation != 0U && cur.slot < MICROS_HART_CAPACITY) {
            fallback = cur;
            current_slot = cur.slot;
        }
    }
    if (!micros_smp_is_active() || objects == NULL) {
        return fallback;
    }
    online_slots = micros_smp_online_slot_mask();
    if (micros_smp_select_idle_hart(objects, online_slots, current_slot, &idle_slot)
        && idle_slot < MICROS_HART_CAPACITY
        && objects->harts[idle_slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE) {
        return (struct micros_hart_handle){
            .slot = (uint16_t)idle_slot,
            .generation = objects->harts[idle_slot].generation,
        };
    }
    for (size_t offset = 1U; offset <= MICROS_HART_CAPACITY; ++offset) {
        size_t slot = (rr_cursor + offset) % MICROS_HART_CAPACITY;

        if (
            (online_slots & (UINT64_C(1) << slot)) != 0U
            && objects->harts[slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && slot != current_slot
        ) {
            rr_cursor = slot;
            return (struct micros_hart_handle){
                .slot = (uint16_t)slot,
                .generation = objects->harts[slot].generation,
            };
        }
    }
    return fallback;
}

bool micros_smp_try_steal_for_hart(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle thief_handle
)
{
    uint64_t combined_mask[(MICROS_THREAD_CAPACITY + 63U) / 64U];
    const struct micros_vm_handoff_state *vm;

    if (!micros_smp_is_active()) {
        return false;
    }
    for (size_t i = 0; i < (MICROS_THREAD_CAPACITY + 63U) / 64U; ++i) {
        combined_mask[i] = smp_quiesce_bitmap[i];
    }
    vm = micros_vm_handoff_runtime_state();
    if (vm != NULL && objects != NULL && vm->load.process.slot < MICROS_PROCESS_CAPACITY) {
        uint16_t pslot = vm->load.process.slot;

        if (
            vm->mappings[pslot].phase
                == MICROS_VM_KERNEL_MAPPING_ACTIVATED_PENDING_COMMIT
            && objects->processes[pslot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        ) {
            struct micros_thread_handle sole = objects->processes[pslot].sole_thread;

            if (sole.generation != 0U && sole.slot < MICROS_THREAD_CAPACITY) {
                combined_mask[sole.slot / 64U] |=
                    UINT64_C(1) << (sole.slot % 64U);
            }
        }
    }
    return micros_smp_steal_runnable_thread_filtered(
        objects,
        micros_smp_online_slot_mask(),
        thief_handle,
        combined_mask,
        NULL
    );
}

void micros_smp_sync_local_external_interrupt_enable(void)
{
    if (!micros_smp_is_active()) {
        return;
    }
    if (micros_plic_has_enabled_sources()) {
        riscv_external_interrupt_enable();
    } else {
        riscv_external_interrupt_disable();
    }
}

_Noreturn void micros_smp_secondary_main(
    uintptr_t hart_id,
    struct micros_hart *hart
)
{
    struct micros_hart_handle handle;

    micros_riscv_trap_install(hart);
    riscv_software_interrupt_enable();
    handle = micros_kernel_object_runtime_hart_handle(hart);
    if (hart_id < 64U) {
        (void)__atomic_fetch_or(
            &smp_online_hart_id_mask,
            UINT64_C(1) << (unsigned int)hart_id,
            __ATOMIC_RELAXED
        );
    }
    (void)__atomic_fetch_add(&smp_online_count, 1U, __ATOMIC_RELAXED);
    (void)__atomic_fetch_or(
        &smp_online_slot_mask,
        UINT64_C(1) << handle.slot,
        __ATOMIC_RELEASE
    );

    while (__atomic_load_n(&smp_scheduler_ready, __ATOMIC_ACQUIRE) == 0U) {
    }

    micros_smp_kernel_lock_acquire();
    micros_smp_sync_local_external_interrupt_enable();
    micros_scheduler_secondary_hart_prepare(hart);
    micros_scheduler_idle_pivot(hart);
}
