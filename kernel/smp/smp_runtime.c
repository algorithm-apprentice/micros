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
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"

extern void secondary_hart_entry(void);
extern void riscv_trap_install(struct hart *hart);
extern _Noreturn void riscv_exit_user_trap(
    struct hart *hart,
    const struct micros_user_context *context,
    uint32_t *old_stack_busy,
    uint32_t *new_stack_busy
);
extern void scheduler_secondary_hart_prepare(struct hart *hart);

uint64_t smp_kernel_root_pa;

static _Alignas(4096) unsigned char
    smp_secondary_primary_stacks[HART_CAPACITY - 1]
                                [PRIMARY_TRAP_STACK_MIN_SIZE];
static _Alignas(4096) unsigned char
    smp_secondary_emergency_stacks[HART_CAPACITY - 1]
                                  [EMERGENCY_TRAP_STACK_MIN_SIZE];
static struct micros_user_context smp_return_contexts[HART_CAPACITY];

static volatile uint64_t g_smp_online_hart_id_mask;
static volatile uint64_t g_smp_online_slot_mask;
static volatile size_t smp_online_count = 1U;
static volatile uint32_t smp_scheduler_ready;
#define SMP_NO_STACK_SLOT UINT16_MAX

static volatile bool smp_active;
static uint32_t smp_quiesce_active_count;
static uint64_t smp_thread_quiesce_state[THREAD_CAPACITY];
static uint64_t smp_process_quiesce_state[PROCESS_CAPACITY];
static uint32_t smp_thread_stack_busy[THREAD_CAPACITY];
static uint16_t smp_hart_stack_slot[HART_CAPACITY];

static inline uint64_t smp_quiesce_pack(uint32_t generation, uint32_t refcount)
{
    return (((uint64_t)generation) << 32) | (uint64_t)refcount;
}

static inline uint32_t smp_quiesce_gen(uint64_t packed)
{
    return (uint32_t)(packed >> 32);
}

static inline uint32_t smp_quiesce_refs(uint64_t packed)
{
    return (uint32_t)(packed & UINT64_C(0xffffffff));
}

static size_t current_hart_slot(void)
{
    struct hart_handle handle =
        kernel_object_runtime_current_hart_handle();

    return handle.generation != 0U && handle.slot < HART_CAPACITY
        ? (size_t)handle.slot
        : 0U;
}

static size_t slot_for_hart(const struct hart *hart)
{
    struct hart_handle handle =
        kernel_object_runtime_hart_handle(hart);

    return handle.generation != 0U && handle.slot < HART_CAPACITY
        ? (size_t)handle.slot
        : 0U;
}

void smp_initialize(
    const struct fdt_memory_map *memory_map,
    uintptr_t boot_hart_id,
    uint64_t kernel_root_pa
)
{
    uintptr_t secondary_ids[HART_CAPACITY];
    size_t secondary_count = 0U;
    uint64_t expected_slot_mask;
    struct hart_handle boot_handle =
        kernel_object_runtime_boot_hart_handle();

    smp_kernel_root_pa = kernel_root_pa;
    smp_lock_table_init(smp_lock_table_global());
    __atomic_store_n(&smp_quiesce_active_count, 0U, __ATOMIC_RELAXED);
    for (size_t i = 0; i < THREAD_CAPACITY; ++i) {
        __atomic_store_n(&smp_thread_quiesce_state[i], 0U, __ATOMIC_RELAXED);
        __atomic_store_n(&smp_thread_stack_busy[i], 0U, __ATOMIC_RELAXED);
    }
    for (size_t i = 0; i < HART_CAPACITY; ++i) {
        smp_hart_stack_slot[i] = SMP_NO_STACK_SLOT;
    }
    for (size_t i = 0; i < PROCESS_CAPACITY; ++i) {
        __atomic_store_n(&smp_process_quiesce_state[i], 0U, __ATOMIC_RELAXED);
    }
    smp_scheduler_ready = 0U;
    smp_active = false;
    smp_online_count = 1U;
    g_smp_online_hart_id_mask =
        (boot_hart_id < 64U) ? (UINT64_C(1) << (unsigned int)boot_hart_id) : 0U;
    g_smp_online_slot_mask =
        (boot_handle.slot < HART_CAPACITY)
            ? (UINT64_C(1) << boot_handle.slot)
            : UINT64_C(1);

    {
        const struct platform_info *platform = platform_info();
        size_t cpu_count = platform->from_fdt
            ? platform->sv39_cpu_count
            : (memory_map != NULL ? memory_map->cpu_count : 0U);
        const uint64_t *cpu_ids = platform->from_fdt
            ? platform->sv39_hart_ids
            : (memory_map != NULL ? memory_map->cpu_hart_ids : NULL);

        if (cpu_ids == NULL || cpu_count <= 1U) {
            return;
        }
        for (size_t i = 0; i < cpu_count; ++i) {
            uintptr_t hid = (uintptr_t)cpu_ids[i];

            if (hid == boot_hart_id) {
                continue;
            }
            if (secondary_count < HART_CAPACITY - 1U) {
                secondary_ids[secondary_count++] = hid;
            }
        }
    }
    if (secondary_count == 0U) {
        return;
    }
    if (
        kernel_object_runtime_expand_max_harts(1U + secondary_count)
            != KERNEL_OBJECT_OK
    ) {
        KERNEL_PANIC(boot_hart_id, "smp-expand-harts");
    }

    expected_slot_mask = g_smp_online_slot_mask;
    early_boot_identity_enable();
    for (size_t i = 0; i < secondary_count; ++i) {
        struct hart_handle sec_handle = {0, 0};
        struct hart *sec_hart = NULL;
        uintptr_t pbot = (uintptr_t)&smp_secondary_primary_stacks[i][0];
        uintptr_t ptop = pbot + PRIMARY_TRAP_STACK_MIN_SIZE;
        uintptr_t ebot = (uintptr_t)&smp_secondary_emergency_stacks[i][0];
        uintptr_t etop = ebot + EMERGENCY_TRAP_STACK_MIN_SIZE;

        if (
            kernel_object_runtime_register_secondary_hart(
                secondary_ids[i],
                pbot,
                ptop,
                ebot,
                etop,
                &sec_handle,
                &sec_hart
            ) != KERNEL_OBJECT_OK
            || sec_hart == NULL
        ) {
            early_boot_identity_disable();
            KERNEL_PANIC(boot_hart_id, "smp-register-hart");
        }
        expected_slot_mask |= UINT64_C(1) << sec_handle.slot;
        __asm__ volatile("fence rw, rw" : : : "memory");
        if (
            sbi_hart_start(
                secondary_ids[i],
                (uintptr_t)kernel_virt_to_phys((const void *)secondary_hart_entry),
                (uintptr_t)sec_hart
            ) != 0
        ) {
            early_boot_identity_disable();
            KERNEL_PANIC(boot_hart_id, "smp-hart-start");
        }
    }

    /* Wait for all secondary harts to activate Sv39, install traps, and publish online bits. */
    {
        uint64_t deadline =
            riscv_read_time() + platform_ns_to_ticks_ceil(UINT64_C(5000000000));

        while (
            __atomic_load_n(&g_smp_online_slot_mask, __ATOMIC_ACQUIRE)
                != expected_slot_mask
        ) {
            if (riscv_read_time() >= deadline) {
                early_boot_identity_disable();
                KERNEL_PANIC(boot_hart_id, "smp-hart-timeout");
            }
        }
    }
    early_boot_identity_disable();

    /*
     * PLIC S-mode context routes external interrupts to the discovered target
     * hart (the boot hart). Verify that hart is online.
     */
    {
        uint64_t plic_hart = platform_plic_target_hart_id();

        if (
            plic_hart >= 64U
            || (__atomic_load_n(&g_smp_online_hart_id_mask, __ATOMIC_ACQUIRE)
                & (UINT64_C(1) << (unsigned int)plic_hart)) == 0U
        ) {
            KERNEL_PANIC(boot_hart_id, "smp-plic-hart-missing");
        }
    }

    /*
     * Re-initialize the FDT-discovered boot-hart PLIC S-mode context cleanly
     * after OpenSBI HSM starts secondary harts.
     */
    if (!plic_initialize()) {
        KERNEL_PANIC(boot_hart_id, "smp-plic-reinit");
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

void smp_release_secondary_harts(void)
{
    if (!smp_is_active()) {
        return;
    }
    __atomic_store_n(&smp_scheduler_ready, 1U, __ATOMIC_RELEASE);
}

bool smp_is_active(void)
{
    return __atomic_load_n(&smp_active, __ATOMIC_ACQUIRE);
}

size_t smp_online_hart_count(void)
{
    return __atomic_load_n(&smp_online_count, __ATOMIC_ACQUIRE);
}

uint64_t smp_online_slot_mask(void)
{
    return __atomic_load_n(&g_smp_online_slot_mask, __ATOMIC_ACQUIRE);
}

uint64_t smp_online_hart_id_mask(void)
{
    return __atomic_load_n(&g_smp_online_hart_id_mask, __ATOMIC_ACQUIRE);
}

void smp_kernel_lock_acquire(void)
{
    size_t slot;

    if (!smp_is_active()) {
        return;
    }
    (void)riscv_irq_save();
    slot = current_hart_slot();
    if (!smp_lock_acquire(smp_lock_table_global(), slot, LOCK_DOMAIN_KERNEL)) {
        KERNEL_PANIC(slot, "smp-lock-order");
    }
}

void smp_kernel_lock_release(void)
{
    size_t slot;

    if (!smp_is_active()) {
        return;
    }
    slot = current_hart_slot();
    if (smp_lock_is_held(smp_lock_table_global(), slot, LOCK_DOMAIN_KERNEL)) {
        if (!smp_lock_release(smp_lock_table_global(), slot, LOCK_DOMAIN_KERNEL)) {
            KERNEL_PANIC(slot, "smp-unlock-mismatch");
        }
    }
}

void smp_kernel_lock_release_if_held(void)
{
    if (smp_is_active()) {
        size_t slot = current_hart_slot();
        uint16_t old_slot = smp_hart_stack_slot[slot];

        if (smp_lock_table_global()->harts[slot].held_mask != 0U) {
            KERNEL_PANIC(slot, "smp-idle-lock-leak");
        }
        if (old_slot < THREAD_CAPACITY) {
            smp_hart_stack_slot[slot] = SMP_NO_STACK_SLOT;
            __atomic_store_n(&smp_thread_stack_busy[old_slot], 0U, __ATOMIC_RELEASE);
        }
    }
}

struct ticket_lock *smp_kernel_lock_prepare_exit(void)
{
    size_t slot;
    struct ticket_lock *lock;

    if (!smp_is_active()) {
        return NULL;
    }
    slot = current_hart_slot();
    if (!smp_lock_is_held(smp_lock_table_global(), slot, LOCK_DOMAIN_KERNEL)) {
        return NULL;
    }
    lock = smp_lock_prepare_exit(
        smp_lock_table_global(), slot, LOCK_DOMAIN_KERNEL
    );
    if (lock == NULL) {
        KERNEL_PANIC(slot, "smp-exit-unlock-mismatch");
    }
    return lock;
}

bool smp_kernel_lock_is_held_by_current(void)
{
    if (!smp_is_active()) {
        return false;
    }
    return smp_lock_is_held(
        smp_lock_table_global(), current_hart_slot(), LOCK_DOMAIN_KERNEL
    );
}

void smp_domain_lock_acquire(uint32_t domain)
{
    size_t slot;

    if (!smp_is_active()) {
        return;
    }
    slot = current_hart_slot();
    if (!smp_lock_acquire(smp_lock_table_global(), slot, domain)) {
        KERNEL_PANIC(slot, "smp-domain-lock-order");
    }
}

void smp_domain_lock_release(uint32_t domain)
{
    size_t slot;

    if (!smp_is_active()) {
        return;
    }
    slot = current_hart_slot();
    if (!smp_lock_release(smp_lock_table_global(), slot, domain)) {
        KERNEL_PANIC(slot, "smp-domain-unlock-mismatch");
    }
}

void smp_rq_lock(size_t rq_slot)
{
    if (!smp_is_active() || rq_slot >= LOCK_DOMAIN_RQ_COUNT) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_RQ_BASE + (uint32_t)rq_slot);
}

void smp_rq_unlock(size_t rq_slot)
{
    if (!smp_is_active() || rq_slot >= LOCK_DOMAIN_RQ_COUNT) {
        return;
    }
    smp_domain_lock_release(LOCK_DOMAIN_RQ_BASE + (uint32_t)rq_slot);
}

void smp_rq_lock_two(size_t rq_a, size_t rq_b)
{
    size_t slot;

    if (!smp_is_active()) {
        return;
    }
    slot = current_hart_slot();
    if (!smp_rq_lock_pair(smp_lock_table_global(), slot, rq_a, rq_b)) {
        KERNEL_PANIC(slot, "smp-rq-pair-lock-order");
    }
}

void smp_rq_unlock_two(size_t rq_a, size_t rq_b)
{
    size_t slot;

    if (!smp_is_active()) {
        return;
    }
    slot = current_hart_slot();
    if (!smp_rq_unlock_pair(smp_lock_table_global(), slot, rq_a, rq_b)) {
        KERNEL_PANIC(slot, "smp-rq-pair-unlock-mismatch");
    }
}

void smp_rq_lock_mask(uint64_t slot_mask)
{
    size_t self;
    struct smp_lock_table *table;

    if (!smp_is_active()) {
        return;
    }
    self = current_hart_slot();
    table = smp_lock_table_global();
    for (size_t s = 0U; s < LOCK_DOMAIN_RQ_COUNT; ++s) {
        if ((slot_mask & (UINT64_C(1) << s)) != 0U) {
            if (!smp_lock_acquire(table, self, LOCK_DOMAIN_RQ_BASE + (uint32_t)s)) {
                KERNEL_PANIC(self, "smp-rq-mask-lock-order");
            }
        }
    }
}

void smp_rq_unlock_mask(uint64_t slot_mask)
{
    size_t self;
    struct smp_lock_table *table;

    if (!smp_is_active()) {
        return;
    }
    self = current_hart_slot();
    table = smp_lock_table_global();
    for (size_t i = LOCK_DOMAIN_RQ_COUNT; i > 0U; --i) {
        size_t s = i - 1U;

        if ((slot_mask & (UINT64_C(1) << s)) != 0U) {
            if (!smp_lock_release(table, self, LOCK_DOMAIN_RQ_BASE + (uint32_t)s)) {
                KERNEL_PANIC(self, "smp-rq-mask-unlock-mismatch");
            }
        }
    }
}

struct micros_user_context *smp_return_context_for_hart(
    const struct hart *hart
)
{
    return &smp_return_contexts[slot_for_hart(hart)];
}

_Noreturn void smp_exit_to_user(
    struct hart *hart,
    const struct micros_user_context *context
)
{
    smp_exit_to_user_unlocked(hart, context);
}

_Noreturn void smp_exit_to_user_unlocked(
    struct hart *hart,
    const struct micros_user_context *context
)
{
    struct micros_user_context *private_ctx =
        smp_return_context_for_hart(hart);
    uint32_t *old_busy = NULL;
    uint32_t *new_busy = NULL;

    if (smp_is_active()) {
        size_t slot = slot_for_hart(hart);
        uint16_t old_slot = smp_hart_stack_slot[slot];
        uint16_t new_slot = (
            hart != NULL
            && hart->current_thread.generation != 0U
            && hart->current_thread.slot < THREAD_CAPACITY
        )
            ? hart->current_thread.slot
            : SMP_NO_STACK_SLOT;

        if (smp_lock_table_global()->harts[slot].held_mask != 0U) {
            KERNEL_PANIC(slot, "smp-exit-lock-leak");
        }
        if (old_slot != new_slot) {
            if (old_slot < THREAD_CAPACITY) {
                old_busy = &smp_thread_stack_busy[old_slot];
            }
            if (new_slot < THREAD_CAPACITY) {
                new_busy = &smp_thread_stack_busy[new_slot];
            }
            smp_hart_stack_slot[slot] = new_slot;
        }
    }
    if (private_ctx != context) {
        scheduler_runtime_copy_user_context(private_ctx, context);
    }
    riscv_exit_user_trap(hart, private_ctx, old_busy, new_busy);
}

void smp_send_reschedule_ipi_to_slot(size_t target_slot)
{
    const struct kernel_objects *objects;
    const struct hart *target;

    if (!smp_is_active() || target_slot >= HART_CAPACITY) {
        return;
    }
    objects = kernel_object_runtime_registry();
    if (objects == NULL) {
        return;
    }
    target = &objects->harts[target_slot];
    if (
        target->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || target->hardware_id >= 64U
    ) {
        return;
    }
    (void)sbi_send_ipi(UINT64_C(1) << (unsigned int)target->hardware_id, 0U);
}

void smp_kick_idle_hart(const struct hart *exclude_hart)
{
    const struct kernel_objects *objects;
    size_t exclude_slot;
    size_t target_slot = 0U;

    if (!smp_is_active()) {
        return;
    }
    objects = kernel_object_runtime_registry();
    if (objects == NULL) {
        return;
    }
    exclude_slot = exclude_hart != NULL ? slot_for_hart(exclude_hart) : HART_CAPACITY;
    if (
        smp_select_idle_hart(
            objects,
            smp_online_slot_mask(),
            exclude_slot,
            &target_slot
        )
    ) {
        smp_send_reschedule_ipi_to_slot(target_slot);
    }
}

void smp_kick_all_other_harts(const struct hart *exclude_hart)
{
    uintptr_t self_id;
    uint64_t mask;

    if (!smp_is_active()) {
        return;
    }
    if (exclude_hart == NULL) {
        exclude_hart = kernel_object_runtime_current_hart();
    }
    self_id = exclude_hart != NULL ? exclude_hart->hardware_id : 0U;
    mask = smp_other_harts_mask(smp_online_hart_id_mask(), self_id);
    if (mask != 0U) {
        (void)sbi_send_ipi(mask, 0U);
    }
}

void smp_notify_runnable_thread(
    const struct kernel_objects *objects,
    struct thread_handle thread_handle,
    const struct hart *current_hart
)
{
    const struct thread *thread;
    size_t self_slot;
    size_t owner_slot;

    if (
        !smp_is_active()
        || objects == NULL
        || thread_handle.slot >= THREAD_CAPACITY
        || thread_handle.generation == 0U
    ) {
        return;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    thread = &objects->threads[thread_handle.slot];
    if (
        thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != thread_handle.generation
        || !thread->scheduler_assigned
        || thread->runtime_flags != 0U
    ) {
        return;
    }
    owner_slot = thread->scheduler_hart.slot;
    self_slot = current_hart != NULL ? slot_for_hart(current_hart) : current_hart_slot();
    if (owner_slot < HART_CAPACITY && owner_slot != self_slot) {
        const struct hart *owner_hart = &objects->harts[owner_slot];
        uint32_t owner_ready = __atomic_load_n(&owner_hart->ready_count, __ATOMIC_RELAXED);

        if (owner_ready > 1U && thread->cpu_affinity_mask == 0U) {
            smp_dispatch_pending_work(objects, current_hart);
            return;
        }
        if (
            owner_hart->current_thread.generation == 0U
            || owner_hart->accounting_owner == SCHEDULER_ACCOUNTING_IDLE
        ) {
            smp_send_reschedule_ipi_to_slot(owner_slot);
            return;
        }
        /* Owner hart is already running another thread; wake an allowed idle hart to steal! */
        {
            size_t idle_slot = 0U;
            if (smp_select_idle_hart_for_mask(
                    objects, smp_online_slot_mask(),
                    thread->cpu_affinity_mask, self_slot, &idle_slot
                )) {
                smp_send_reschedule_ipi_to_slot(idle_slot);
            }
        }
        return;
    }
    /* Runnable thread landed on current hart; wake all needed idle peer harts to steal! */
    if (
        thread->cpu_affinity_mask == 0U
        && self_slot < HART_CAPACITY
        && __atomic_load_n(&objects->harts[self_slot].ready_count, __ATOMIC_RELAXED) > 1U
    ) {
        smp_dispatch_pending_work(objects, current_hart);
        return;
    }
    {
        size_t idle_slot = 0U;
        if (smp_select_idle_hart_for_mask(
                objects, smp_online_slot_mask(),
                thread->cpu_affinity_mask, self_slot, &idle_slot
            )) {
            smp_send_reschedule_ipi_to_slot(idle_slot);
        }
    }
}

void smp_dispatch_pending_work(
    const struct kernel_objects *objects,
    const struct hart *current_hart
)
{
    uint64_t online_slots;
    size_t self_slot;
    size_t excess_work = 0U;
    uint64_t ipi_hart_id_mask = 0U;

    if (!smp_is_active() || objects == NULL) {
        return;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    online_slots = smp_online_slot_mask();
    self_slot = current_hart != NULL ? slot_for_hart(current_hart) : current_hart_slot();

    for (size_t slot = 0; slot < HART_CAPACITY; ++slot) {
        const struct hart *h = &objects->harts[slot];

        if ((online_slots & (UINT64_C(1) << slot)) == 0U) {
            continue;
        }
        if (h->slot_state != KERNEL_OBJECT_SLOT_LIVE || !h->trap_installed) {
            continue;
        }
        uint32_t h_ready = __atomic_load_n(&h->ready_count, __ATOMIC_RELAXED);
        enum scheduler_accounting_owner h_acct =
            __atomic_load_n(&h->accounting_owner, __ATOMIC_ACQUIRE);

        if (h->current_thread.generation != 0U && h_ready > 1U) {
            excess_work += (size_t)(h_ready - 1U);
        } else if (h->current_thread.generation == 0U && h_ready > 1U) {
            excess_work += (size_t)(h_ready - 1U);
        }
        if (
            slot != self_slot
            && (
                (
                    h_acct == SCHEDULER_ACCOUNTING_IDLE
                    && h_ready > 0U
                )
                || (
                    h_acct == SCHEDULER_ACCOUNTING_THREAD
                    && __atomic_load_n(&h->reschedule_pending, __ATOMIC_RELAXED)
                )
            )
            && h->hardware_id < 64U
        ) {
            ipi_hart_id_mask |= UINT64_C(1) << (unsigned int)h->hardware_id;
        }
    }

    if (excess_work > 0U) {
        for (size_t slot = 0; slot < HART_CAPACITY && excess_work > 0U; ++slot) {
            const struct hart *h = &objects->harts[slot];

            if (slot == self_slot || (online_slots & (UINT64_C(1) << slot)) == 0U) {
                continue;
            }
            if (
                h->slot_state == KERNEL_OBJECT_SLOT_LIVE
                && h->trap_installed
                && __atomic_load_n(&h->accounting_owner, __ATOMIC_ACQUIRE)
                    == SCHEDULER_ACCOUNTING_IDLE
                && h->current_thread.generation == 0U
                && __atomic_load_n(&h->ready_count, __ATOMIC_RELAXED) == 0U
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

static void smp_tlb_shootdown_all_inner(void)
{
    const struct hart *self;
    uint64_t other_mask;

    if (!smp_is_active()) {
        return;
    }
    self = kernel_object_runtime_current_hart();
    other_mask = smp_other_harts_mask(
        smp_online_hart_id_mask(),
        self != NULL ? self->hardware_id : 0U
    );
    if (other_mask != 0U) {
        perf_runtime_record_tlb_shootdown(self);
        (void)sbi_remote_sfence_vma(other_mask, 0U, 0U, UINT64_MAX);
    }
}

static void smp_tlb_shootdown_page_inner(uint64_t virtual_address)
{
    const struct hart *self;
    uint64_t other_mask;

    if (!smp_is_active()) {
        return;
    }
    self = kernel_object_runtime_current_hart();
    other_mask = smp_other_harts_mask(
        smp_online_hart_id_mask(),
        self != NULL ? self->hardware_id : 0U
    );
    if (other_mask != 0U) {
        perf_runtime_record_tlb_shootdown(self);
        (void)sbi_remote_sfence_vma(
            other_mask,
            0U,
            virtual_address & ~(uint64_t)(SV39_PAGE_SIZE - 1U),
            SV39_PAGE_SIZE
        );
    }
}

static void smp_icache_shootdown_all_inner(void)
{
    const struct hart *self;
    uint64_t other_mask;

    if (!smp_is_active()) {
        return;
    }
    self = kernel_object_runtime_current_hart();
    other_mask = smp_other_harts_mask(
        smp_online_hart_id_mask(),
        self != NULL ? self->hardware_id : 0U
    );
    if (other_mask != 0U) {
        (void)sbi_remote_fence_i(other_mask, 0U);
    }
}

void smp_tlb_shootdown_all(void)
{
    if (!smp_is_active()) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_tlb_shootdown_all_inner();
    smp_domain_lock_release(LOCK_DOMAIN_MM);
}

void smp_tlb_shootdown_page(uint64_t virtual_address)
{
    if (!smp_is_active()) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_tlb_shootdown_page_inner(virtual_address);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
}

void smp_icache_shootdown_all(void)
{
    if (!smp_is_active()) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_icache_shootdown_all_inner();
    smp_domain_lock_release(LOCK_DOMAIN_MM);
}

void riscv_publish_page_table_mm_locked(void)
{
    riscv_local_sfence_vma();
    smp_tlb_shootdown_all_inner();
}

void riscv_publish_page_table_address_mm_locked(uint64_t virtual_address)
{
    riscv_local_sfence_vma_address(virtual_address);
    smp_tlb_shootdown_page_inner(virtual_address);
}

void riscv_publish_instructions_mm_locked(void)
{
    __asm__ volatile("fence.i" ::: "memory");
    smp_icache_shootdown_all_inner();
}

void riscv_publish_page_table(void)
{
    riscv_local_sfence_vma();
    smp_tlb_shootdown_all();
}

void riscv_publish_page_table_address(uint64_t virtual_address)
{
    riscv_local_sfence_vma_address(virtual_address);
    smp_tlb_shootdown_page(virtual_address);
}

void riscv_publish_instructions(void)
{
    __asm__ volatile("fence.i" ::: "memory");
    smp_icache_shootdown_all();
}

static bool thread_is_pending_vm_commit(struct thread_handle thread)
{
    const struct kernel_objects *objects;
    const struct vm_handoff_state *vm;
    uint16_t proc_slot;

    if (thread.generation == 0U || thread.slot >= THREAD_CAPACITY) {
        return false;
    }
    objects = kernel_object_runtime_registry();
    vm = vm_handoff_runtime_state();
    if (objects == NULL || vm == NULL) {
        return false;
    }
    if (
        objects->threads[thread.slot].slot_state != KERNEL_OBJECT_SLOT_LIVE
        || objects->threads[thread.slot].generation != thread.generation
    ) {
        return false;
    }
    proc_slot = objects->threads[thread.slot].owner.slot;
    return (
        proc_slot < PROCESS_CAPACITY
        && __atomic_load_n(&vm->mappings[proc_slot].phase, __ATOMIC_ACQUIRE)
            == VM_KERNEL_MAPPING_ACTIVATED_PENDING_COMMIT
    );
}

bool smp_process_is_quiesced(struct process_handle process)
{
    uint64_t packed;

    if (process.generation == 0U || process.slot >= PROCESS_CAPACITY) {
        return false;
    }
    packed = __atomic_load_n(&smp_process_quiesce_state[process.slot], __ATOMIC_ACQUIRE);
    return smp_quiesce_refs(packed) > 0U
        && smp_quiesce_gen(packed) == process.generation;
}

bool smp_thread_stack_is_busy(uint16_t slot)
{
    if (!smp_is_active() || slot >= THREAD_CAPACITY) {
        return false;
    }
    return __atomic_load_n(&smp_thread_stack_busy[slot], __ATOMIC_ACQUIRE) != 0U;
}

bool smp_thread_is_quiesced(struct thread_handle thread)
{
    uint64_t packed;

    if (thread.generation == 0U || thread.slot >= THREAD_CAPACITY) {
        return false;
    }
    packed = __atomic_load_n(&smp_thread_quiesce_state[thread.slot], __ATOMIC_ACQUIRE);
    if (
        smp_quiesce_refs(packed) > 0U
        && smp_quiesce_gen(packed) == thread.generation
    ) {
        return true;
    }
    return thread_is_pending_vm_commit(thread);
}

static enum smp_quiesce_result smp_thread_quiesce_acquire_ref(
    struct thread_handle thread
)
{
    uint64_t expected = __atomic_load_n(&smp_thread_quiesce_state[thread.slot], __ATOMIC_ACQUIRE);

    for (;;) {
        uint32_t refs = smp_quiesce_refs(expected);
        uint64_t desired;

        if (refs != 0U && smp_quiesce_gen(expected) != thread.generation) {
            return SMP_QUIESCE_NOT_NEEDED;
        }
        if (refs == UINT8_MAX) {
            return SMP_QUIESCE_TIMEOUT;
        }
        desired = smp_quiesce_pack(thread.generation, refs + 1U);
        if (__atomic_compare_exchange_n(
                &smp_thread_quiesce_state[thread.slot],
                &expected,
                desired,
                false,
                __ATOMIC_ACQ_REL,
                __ATOMIC_ACQUIRE
            )) {
            if (refs == 0U) {
                (void)__atomic_fetch_add(&smp_quiesce_active_count, 1U, __ATOMIC_RELEASE);
            }
            return SMP_QUIESCE_ACTIVE;
        }
    }
}

static bool smp_thread_quiesce_release_one(struct thread_handle thread)
{
    uint64_t expected = __atomic_load_n(&smp_thread_quiesce_state[thread.slot], __ATOMIC_ACQUIRE);

    for (;;) {
        uint32_t refs = smp_quiesce_refs(expected);
        uint64_t desired;

        if (refs == 0U || smp_quiesce_gen(expected) != thread.generation) {
            return false;
        }
        desired = (refs == 1U) ? 0U : smp_quiesce_pack(thread.generation, refs - 1U);
        if (__atomic_compare_exchange_n(
                &smp_thread_quiesce_state[thread.slot],
                &expected,
                desired,
                false,
                __ATOMIC_ACQ_REL,
                __ATOMIC_ACQUIRE
            )) {
            if (refs == 1U) {
                (void)__atomic_fetch_sub(&smp_quiesce_active_count, 1U, __ATOMIC_RELEASE);
                return true;
            }
            return false;
        }
    }
}

enum smp_quiesce_result smp_quiesce_thread(
    struct kernel_objects *objects,
    struct thread_handle thread,
    const struct hart *current_hart
)
{
    const struct thread *resolved;
    uint64_t deadline;

    if (
        !smp_is_active()
        || objects == NULL
        || thread.generation == 0U
        || thread.slot >= THREAD_CAPACITY
        || thread_resolve(objects, thread, &resolved) != KERNEL_OBJECT_OK
    ) {
        return SMP_QUIESCE_NOT_NEEDED;
    }
    {
        enum smp_quiesce_result ref_res = smp_thread_quiesce_acquire_ref(thread);

        if (ref_res != SMP_QUIESCE_ACTIVE) {
            return ref_res;
        }
    }

    deadline =
        riscv_read_time() + platform_ns_to_ticks_ceil(UINT64_C(5000000000));
    for (;;) {
        struct hart *running_hart = NULL;
        size_t running_slot = HART_CAPACITY;
        bool relock_objects;

        if (thread_resolve(objects, thread, &resolved) != KERNEL_OBJECT_OK) {
            (void)smp_thread_quiesce_release_one(thread);
            return SMP_QUIESCE_NOT_NEEDED;
        }
        for (size_t i = 0; i < HART_CAPACITY; ++i) {
            struct hart *h = &objects->harts[i];
            bool match = false;

            if (h == current_hart || h->slot_state != KERNEL_OBJECT_SLOT_LIVE) {
                continue;
            }
            smp_rq_lock(i);
            if (
                h->current_thread.slot == thread.slot
                && h->current_thread.generation == thread.generation
            ) {
                h->reschedule_pending = true;
                match = true;
            }
            smp_rq_unlock(i);
            if (match) {
                running_hart = h;
                running_slot = i;
                break;
            }
        }
        if (running_hart == NULL) {
            size_t self_slot = current_hart != NULL
                ? slot_for_hart(current_hart)
                : current_hart_slot();

            if (
                smp_hart_stack_slot[self_slot] == thread.slot
                || __atomic_load_n(&smp_thread_stack_busy[thread.slot], __ATOMIC_ACQUIRE) == 0U
            ) {
                return SMP_QUIESCE_ACTIVE;
            }
        }
        if (riscv_read_time() >= deadline) {
            (void)smp_thread_quiesce_release_one(thread);
            return SMP_QUIESCE_TIMEOUT;
        }
        (void)running_slot;
        if (running_hart != NULL && running_hart->hardware_id < 64U) {
            (void)sbi_send_ipi(
                UINT64_C(1) << (unsigned int)running_hart->hardware_id,
                0U
            );
        }
        relock_objects = smp_lock_is_held(
            smp_lock_table_global(), current_hart_slot(), LOCK_DOMAIN_OBJECTS
        );
        if (relock_objects) {
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        }
        for (volatile int spin = 0; spin < 16; ++spin) {
        }
        if (relock_objects) {
            smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
        }
    }
}

enum smp_quiesce_result smp_quiesce_endpoint(
    struct kernel_objects *objects,
    const struct endpoint_registry *registry,
    uint32_t endpoint,
    const struct hart *current_hart,
    struct thread_handle *quiesced_out
)
{
    const struct endpoint_record *record;
    const struct process *process;
    enum smp_quiesce_result result;

    if (quiesced_out != NULL) {
        *quiesced_out = (struct thread_handle){0, 0};
    }
    if (!smp_is_active() || objects == NULL || registry == NULL) {
        return SMP_QUIESCE_NOT_NEEDED;
    }
    if (
        endpoint_resolve_active(registry, objects, endpoint, &record)
            != ENDPOINT_OK
        || process_resolve(objects, record->owner, &process)
            != KERNEL_OBJECT_OK
        || process->sole_thread.generation == 0U
    ) {
        return SMP_QUIESCE_NOT_NEEDED;
    }
    result = smp_quiesce_thread(objects, process->sole_thread, current_hart);
    if (result == SMP_QUIESCE_ACTIVE && quiesced_out != NULL) {
        *quiesced_out = process->sole_thread;
    }
    return result;
}

void smp_clear_quiesced_thread(struct thread_handle thread)
{
    uint64_t expected;

    if (thread.slot >= THREAD_CAPACITY) {
        return;
    }
    expected = __atomic_load_n(&smp_thread_quiesce_state[thread.slot], __ATOMIC_ACQUIRE);
    for (;;) {
        uint32_t refs = smp_quiesce_refs(expected);

        if (refs == 0U) {
            return;
        }
        if (thread.generation != 0U && smp_quiesce_gen(expected) != thread.generation) {
            return;
        }
        if (__atomic_compare_exchange_n(
                &smp_thread_quiesce_state[thread.slot],
                &expected,
                0U,
                false,
                __ATOMIC_ACQ_REL,
                __ATOMIC_ACQUIRE
            )) {
            (void)__atomic_fetch_sub(&smp_quiesce_active_count, 1U, __ATOMIC_RELEASE);
            return;
        }
    }
}

void smp_unquiesce_thread(
    const struct kernel_objects *objects,
    struct thread_handle thread,
    const struct hart *current_hart
)
{
    if (thread.generation == 0U || thread.slot >= THREAD_CAPACITY) {
        return;
    }
    if (smp_thread_quiesce_release_one(thread)) {
        smp_notify_runnable_thread(objects, thread, current_hart);
    }
}

void smp_unquiesce_set(
    const struct kernel_objects *objects,
    struct smp_quiesce_set *set,
    const struct hart *current_hart
)
{
    if (set == NULL) {
        return;
    }
    for (size_t i = 0; i < set->count && i < PROCESS_MAX_THREADS; ++i) {
        smp_unquiesce_thread(objects, set->threads[i], current_hart);
    }
    if (set->process_locked && set->process.slot < PROCESS_CAPACITY) {
        uint64_t expected = __atomic_load_n(
            &smp_process_quiesce_state[set->process.slot], __ATOMIC_ACQUIRE
        );

        for (;;) {
            uint32_t refs = smp_quiesce_refs(expected);
            uint64_t desired;

            if (refs == 0U || smp_quiesce_gen(expected) != set->process.generation) {
                break;
            }
            desired = (refs == 1U)
                ? 0U
                : smp_quiesce_pack(set->process.generation, refs - 1U);
            if (__atomic_compare_exchange_n(
                    &smp_process_quiesce_state[set->process.slot],
                    &expected,
                    desired,
                    false,
                    __ATOMIC_ACQ_REL,
                    __ATOMIC_ACQUIRE
                )) {
                break;
            }
        }
    }
    set->process_locked = false;
    set->process = (struct process_handle){0, 0};
    set->count = 0U;
}

static bool qset_contains(
    const struct smp_quiesce_set *set,
    struct thread_handle thread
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

enum smp_quiesce_result smp_quiesce_process(
    struct kernel_objects *objects,
    struct process_handle process,
    const struct hart *current_hart,
    struct thread_handle skip_thread,
    struct smp_quiesce_set *set_out
)
{
    struct thread_handle collected[PROCESS_MAX_THREADS];
    size_t count = 0U;

    if (set_out != NULL) {
        set_out->count = 0U;
        set_out->process_locked = false;
        set_out->process = (struct process_handle){0, 0};
    }
    if (
        !smp_is_active()
        || objects == NULL
        || set_out == NULL
        || process.generation == 0U
        || process.slot >= PROCESS_CAPACITY
    ) {
        return SMP_QUIESCE_NOT_NEEDED;
    }
    {
        uint64_t expected = __atomic_load_n(
            &smp_process_quiesce_state[process.slot], __ATOMIC_ACQUIRE
        );

        for (;;) {
            uint32_t refs = smp_quiesce_refs(expected);
            uint64_t desired;

            if (refs != 0U && smp_quiesce_gen(expected) != process.generation) {
                return SMP_QUIESCE_NOT_NEEDED;
            }
            if (refs == UINT8_MAX) {
                return SMP_QUIESCE_TIMEOUT;
            }
            desired = smp_quiesce_pack(process.generation, refs + 1U);
            if (__atomic_compare_exchange_n(
                    &smp_process_quiesce_state[process.slot],
                    &expected,
                    desired,
                    false,
                    __ATOMIC_ACQ_REL,
                    __ATOMIC_ACQUIRE
                )) {
                break;
            }
        }
    }
    set_out->process = process;
    set_out->process_locked = true;

    for (;;) {
        bool added_any = false;

        if (!process_collect_live_threads(
                objects, process, collected, PROCESS_MAX_THREADS, &count
            )) {
            smp_unquiesce_set(objects, set_out, current_hart);
            return SMP_QUIESCE_NOT_NEEDED;
        }
        for (size_t i = 0; i < count; ++i) {
            enum smp_quiesce_result qres;

            if (
                (skip_thread.generation != 0U
                    && collected[i].slot == skip_thread.slot
                    && collected[i].generation == skip_thread.generation)
                || qset_contains(set_out, collected[i])
            ) {
                continue;
            }
            if (set_out->count >= PROCESS_MAX_THREADS) {
                smp_unquiesce_set(objects, set_out, current_hart);
                return SMP_QUIESCE_TIMEOUT;
            }
            qres = smp_quiesce_thread(objects, collected[i], current_hart);
            if (qres == SMP_QUIESCE_TIMEOUT) {
                smp_unquiesce_set(objects, set_out, current_hart);
                return SMP_QUIESCE_TIMEOUT;
            }
            if (qres == SMP_QUIESCE_ACTIVE) {
                set_out->threads[set_out->count++] = collected[i];
                added_any = true;
            }
        }
        if (!added_any) {
            break;
        }
    }
    return SMP_QUIESCE_ACTIVE;
}

enum smp_quiesce_result smp_quiesce_endpoint_all(
    struct kernel_objects *objects,
    const struct endpoint_registry *registry,
    uint32_t endpoint,
    const struct hart *current_hart,
    struct smp_quiesce_set *set_out
)
{
    const struct endpoint_record *record;

    if (set_out != NULL) {
        set_out->count = 0U;
    }
    if (!smp_is_active() || objects == NULL || registry == NULL || set_out == NULL) {
        return SMP_QUIESCE_NOT_NEEDED;
    }
    if (
        endpoint_resolve_active(registry, objects, endpoint, &record)
            != ENDPOINT_OK
    ) {
        return SMP_QUIESCE_NOT_NEEDED;
    }
    return smp_quiesce_process(
        objects,
        record->owner,
        current_hart,
        (struct thread_handle){0, 0},
        set_out
    );
}

struct hart_handle smp_select_target_hart_for_mask(
    const struct kernel_objects *objects,
    const struct hart *current_hart,
    uint64_t affinity_mask
)
{
    static size_t rr_cursor;
    struct hart_handle fallback = kernel_object_runtime_boot_hart_handle();
    size_t current_slot = HART_CAPACITY;
    size_t idle_slot = HART_CAPACITY;
    uint64_t online_slots;
    uint64_t eff_mask;

    if (current_hart != NULL) {
        struct hart_handle cur = kernel_object_runtime_hart_handle(current_hart);

        if (cur.generation != 0U && cur.slot < HART_CAPACITY) {
            fallback = cur;
            current_slot = cur.slot;
        }
    }
    if (!smp_is_active() || objects == NULL) {
        return fallback;
    }
    online_slots = smp_online_slot_mask();
    eff_mask = smp_affinity_effective_mask(affinity_mask, online_slots);
    /* Spread new/migrating threads round-robin across idle harts instead of piling onto slot 1. */
    {
        size_t cursor = __atomic_load_n(&rr_cursor, __ATOMIC_RELAXED);

        for (size_t offset = 1U; offset <= HART_CAPACITY; ++offset) {
            size_t slot = (cursor + offset) % HART_CAPACITY;
            const struct hart *cand = &objects->harts[slot];

            if (slot == current_slot || (eff_mask & (UINT64_C(1) << slot)) == 0U) {
                continue;
            }
            if (
                cand->slot_state == KERNEL_OBJECT_SLOT_LIVE
                && cand->trap_installed
                && cand->current_thread.generation == 0U
                && __atomic_load_n(&cand->ready_count, __ATOMIC_RELAXED) == 0U
            ) {
                __atomic_store_n(&rr_cursor, slot, __ATOMIC_RELAXED);
                return (struct hart_handle){
                    .slot = (uint16_t)slot,
                    .generation = cand->generation,
                };
            }
        }
        if (smp_select_idle_hart_for_mask(objects, online_slots, eff_mask, current_slot, &idle_slot)
            && idle_slot < HART_CAPACITY
            && objects->harts[idle_slot].slot_state == KERNEL_OBJECT_SLOT_LIVE) {
            __atomic_store_n(&rr_cursor, idle_slot, __ATOMIC_RELAXED);
            return (struct hart_handle){
                .slot = (uint16_t)idle_slot,
                .generation = objects->harts[idle_slot].generation,
            };
        }
        for (size_t offset = 1U; offset <= HART_CAPACITY; ++offset) {
            size_t slot = (cursor + offset) % HART_CAPACITY;

            if (
                (eff_mask & (UINT64_C(1) << slot)) != 0U
                && objects->harts[slot].slot_state == KERNEL_OBJECT_SLOT_LIVE
                && slot != current_slot
            ) {
                __atomic_store_n(&rr_cursor, slot, __ATOMIC_RELAXED);
                return (struct hart_handle){
                    .slot = (uint16_t)slot,
                    .generation = objects->harts[slot].generation,
                };
            }
        }
    }
    for (size_t slot = 0U; slot < HART_CAPACITY; ++slot) {
        if (
            (eff_mask & (UINT64_C(1) << slot)) != 0U
            && objects->harts[slot].slot_state == KERNEL_OBJECT_SLOT_LIVE
        ) {
            return (struct hart_handle){
                .slot = (uint16_t)slot,
                .generation = objects->harts[slot].generation,
            };
        }
    }
    return fallback;
}

struct hart_handle smp_select_target_hart(
    const struct kernel_objects *objects,
    const struct hart *current_hart
)
{
    return smp_select_target_hart_for_mask(objects, current_hart, 0U);
}

bool smp_migrate_thread_runtime(
    struct kernel_objects *objects,
    struct thread_handle thread_handle,
    struct hart_handle target_hart_handle,
    const struct hart *current_hart
)
{
    struct thread *thread;
    size_t old_slot;
    size_t new_slot;
    size_t self_slot;
    bool ok;

    if (
        objects == NULL
        || thread_handle.generation == 0U
        || thread_handle.slot >= THREAD_CAPACITY
        || target_hart_handle.generation == 0U
        || target_hart_handle.slot >= HART_CAPACITY
    ) {
        return false;
    }
    thread = &objects->threads[thread_handle.slot];
    if (
        thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != thread_handle.generation
        || !thread->scheduler_assigned
        || thread->scheduler_hart.slot >= HART_CAPACITY
    ) {
        return false;
    }
    new_slot = target_hart_handle.slot;
    for (unsigned attempt = 0U; attempt < 8U; ++attempt) {
        if (
            thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || thread->generation != thread_handle.generation
            || !thread->scheduler_assigned
            || thread->scheduler_hart.slot >= HART_CAPACITY
        ) {
            return false;
        }
        old_slot = thread->scheduler_hart.slot;
        if (old_slot == new_slot) {
            return true;
        }
        smp_rq_lock_two(old_slot, new_slot);
        if (
            thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || thread->generation != thread_handle.generation
            || !thread->scheduler_assigned
        ) {
            smp_rq_unlock_two(old_slot, new_slot);
            return false;
        }
        if (thread->scheduler_hart.slot != old_slot) {
            smp_rq_unlock_two(old_slot, new_slot);
            continue;
        }
        ok = smp_migrate_thread_to_hart(objects, thread_handle, target_hart_handle);
        if (ok) {
            objects->harts[new_slot].reschedule_pending = true;
        }
        smp_rq_unlock_two(old_slot, new_slot);
        if (!ok) {
            return false;
        }
        smp_lock_note_affinity_migration(smp_lock_table_global());
        self_slot = current_hart != NULL ? slot_for_hart(current_hart) : current_hart_slot();
        if (thread->runtime_flags == 0U && new_slot != self_slot) {
            smp_send_reschedule_ipi_to_slot(new_slot);
        }
        return true;
    }
    return false;
}

bool smp_set_thread_affinity(
    struct kernel_objects *objects,
    struct thread_handle thread_handle,
    uint64_t requested_mask,
    const struct hart *current_hart,
    uint64_t *effective_mask_out
)
{
    uint64_t online_slots = smp_online_slot_mask();
    uint64_t stored_mask = 0U;
    uint64_t eff_mask = 0U;
    struct thread *thread;

    if (
        objects == NULL
        || thread_handle.generation == 0U
        || thread_handle.slot >= THREAD_CAPACITY
    ) {
        return false;
    }
    if (!smp_affinity_canonicalize(requested_mask, online_slots, &stored_mask, &eff_mask)) {
        return false;
    }
    thread = &objects->threads[thread_handle.slot];
    if (
        thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != thread_handle.generation
    ) {
        return false;
    }
    thread->cpu_affinity_mask = stored_mask;
    if (effective_mask_out != NULL) {
        *effective_mask_out = eff_mask;
    }
    if (
        smp_is_active()
        && thread->scheduler_assigned
        && thread->scheduler_hart.slot < HART_CAPACITY
        && !smp_affinity_allows_slot(stored_mask, online_slots, thread->scheduler_hart.slot)
    ) {
        size_t old_slot = thread->scheduler_hart.slot;
        struct hart *old_hart = &objects->harts[old_slot];
        bool is_current;

        smp_rq_lock(old_slot);
        is_current = (
            old_hart->current_thread.slot == thread_handle.slot
            && old_hart->current_thread.generation == thread_handle.generation
        );
        if (is_current) {
            old_hart->reschedule_pending = true;
        }
        smp_rq_unlock(old_slot);
        if (is_current) {
            if (current_hart == NULL || slot_for_hart(current_hart) != old_slot) {
                smp_send_reschedule_ipi_to_slot(old_slot);
            }
        } else {
            struct hart_handle target = smp_select_target_hart_for_mask(
                objects, current_hart, stored_mask
            );
            if (!smp_migrate_thread_runtime(objects, thread_handle, target, current_hart)) {
                size_t cur_slot = thread->scheduler_hart.slot;

                if (cur_slot < HART_CAPACITY) {
                    smp_rq_lock(cur_slot);
                    objects->harts[cur_slot].reschedule_pending = true;
                    smp_rq_unlock(cur_slot);
                    if (current_hart == NULL || slot_for_hart(current_hart) != cur_slot) {
                        smp_send_reschedule_ipi_to_slot(cur_slot);
                    }
                }
            }
        }
    }
    return true;
}

bool smp_set_process_affinity(
    struct kernel_objects *objects,
    struct process_handle process_handle,
    uint64_t requested_mask,
    const struct hart *current_hart,
    uint64_t *effective_mask_out
)
{
    uint64_t online_slots = smp_online_slot_mask();
    uint64_t stored_mask = 0U;
    uint64_t eff_mask = 0U;
    struct process *process;
    struct thread_handle threads[PROCESS_MAX_THREADS];
    size_t count = 0U;

    if (
        objects == NULL
        || process_handle.generation == 0U
        || process_handle.slot >= PROCESS_CAPACITY
    ) {
        return false;
    }
    if (!smp_affinity_canonicalize(requested_mask, online_slots, &stored_mask, &eff_mask)) {
        return false;
    }
    process = &objects->processes[process_handle.slot];
    if (
        process->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || process->generation != process_handle.generation
    ) {
        return false;
    }
    process->default_cpu_affinity = stored_mask;
    if (process_collect_live_threads(
            objects, process_handle, threads, PROCESS_MAX_THREADS, &count
        )) {
        for (size_t i = 0U; i < count; ++i) {
            (void)smp_set_thread_affinity(
                objects, threads[i], requested_mask, current_hart, NULL
            );
        }
    }
    if (effective_mask_out != NULL) {
        *effective_mask_out = eff_mask;
    }
    return true;
}

bool smp_try_steal_for_hart(
    struct kernel_objects *objects,
    struct hart_handle thief_handle
)
{
    uint64_t combined_mask[(THREAD_CAPACITY + 63U) / 64U];
    const struct vm_handoff_state *vm;
    bool stolen = false;

    if (!smp_is_active()) {
        return false;
    }
    for (size_t i = 0; i < (THREAD_CAPACITY + 63U) / 64U; ++i) {
        combined_mask[i] = 0U;
    }
    if (__atomic_load_n(&smp_quiesce_active_count, __ATOMIC_ACQUIRE) != 0U) {
        for (size_t s = 0U; s < THREAD_CAPACITY; ++s) {
            uint64_t packed = __atomic_load_n(&smp_thread_quiesce_state[s], __ATOMIC_ACQUIRE);

            if (smp_quiesce_refs(packed) > 0U) {
                combined_mask[s / 64U] |= UINT64_C(1) << (s % 64U);
            }
        }
    }
    vm = vm_handoff_runtime_state();
    if (vm != NULL && objects != NULL && vm->load.process.slot < PROCESS_CAPACITY) {
        uint16_t pslot = vm->load.process.slot;

        if (
            vm->mappings[pslot].phase
                == VM_KERNEL_MAPPING_ACTIVATED_PENDING_COMMIT
            && objects->processes[pslot].slot_state == KERNEL_OBJECT_SLOT_LIVE
        ) {
            struct thread_handle sole = objects->processes[pslot].sole_thread;

            if (sole.generation != 0U && sole.slot < THREAD_CAPACITY) {
                combined_mask[sole.slot / 64U] |=
                    UINT64_C(1) << (sole.slot % 64U);
            }
        }
    }
    uint64_t online_mask = smp_online_slot_mask();

    for (size_t slot = 0U; slot < HART_CAPACITY; ++slot) {
        const struct hart *victim;

        if (slot == thief_handle.slot || (online_mask & (UINT64_C(1) << slot)) == 0U) {
            continue;
        }
        victim = &objects->harts[slot];
        if (
            victim->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || __atomic_load_n(&victim->ready_count, __ATOMIC_RELAXED) == 0U
        ) {
            continue;
        }
        smp_rq_lock_two(thief_handle.slot, slot);
        stolen = smp_steal_from_victim_filtered(
            objects,
            online_mask,
            thief_handle,
            slot,
            combined_mask,
            NULL
        );
        smp_rq_unlock_two(thief_handle.slot, slot);
        if (stolen) {
            smp_lock_note_steal_success(smp_lock_table_global());
            return true;
        }
    }
    return false;
}

void smp_sync_local_external_interrupt_enable(void)
{
    if (!smp_is_active()) {
        return;
    }
    if (plic_has_enabled_sources()) {
        riscv_external_interrupt_enable();
    } else {
        riscv_external_interrupt_disable();
    }
}

_Noreturn void smp_secondary_main(
    uintptr_t hart_id,
    struct hart *hart
)
{
    struct hart_handle handle;

    riscv_trap_install(hart);
    riscv_software_interrupt_enable();
    handle = kernel_object_runtime_hart_handle(hart);
    if (hart_id < 64U) {
        (void)__atomic_fetch_or(
            &g_smp_online_hart_id_mask,
            UINT64_C(1) << (unsigned int)hart_id,
            __ATOMIC_RELAXED
        );
    }
    (void)__atomic_fetch_add(&smp_online_count, 1U, __ATOMIC_RELAXED);
    (void)__atomic_fetch_or(
        &g_smp_online_slot_mask,
        UINT64_C(1) << handle.slot,
        __ATOMIC_RELEASE
    );

    while (__atomic_load_n(&smp_scheduler_ready, __ATOMIC_ACQUIRE) == 0U) {
    }

    smp_sync_local_external_interrupt_enable();
    scheduler_secondary_hart_prepare(hart);
    scheduler_idle_pivot(hart);
}
