#ifndef KERNEL_SMP_SMP_RUNTIME_H
#define KERNEL_SMP_SMP_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kernel/smp/smp_core.h"
#include "kernel/smp/smp_lock.h"
#include "micros/endpoint.h"
#include "micros/fdt.h"
#include "micros/kernel_objects.h"

extern uint64_t micros_smp_kernel_root_pa;

void smp_initialize(
    const struct fdt_memory_map *memory_map,
    uintptr_t boot_hart_id,
    uint64_t kernel_root_pa
);

void smp_release_secondary_harts(void);
bool smp_is_active(void);
size_t smp_online_hart_count(void);
uint64_t micros_smp_online_slot_mask(void);
uint64_t micros_smp_online_hart_id_mask(void);

void smp_kernel_lock_acquire(void);
void smp_kernel_lock_release(void);
void micros_smp_kernel_lock_release_if_held(void);
struct micros_ticket_lock *smp_kernel_lock_prepare_exit(void);
bool smp_kernel_lock_is_held_by_current(void);

void smp_domain_lock_acquire(uint32_t domain);
void smp_domain_lock_release(uint32_t domain);
void smp_rq_lock(size_t rq_slot);
void smp_rq_unlock(size_t rq_slot);
void smp_rq_lock_two(size_t rq_a, size_t rq_b);
void smp_rq_unlock_two(size_t rq_a, size_t rq_b);
void smp_rq_lock_mask(uint64_t slot_mask);
void smp_rq_unlock_mask(uint64_t slot_mask);

struct micros_user_context *smp_return_context_for_hart(
    const struct micros_hart *hart
);

_Noreturn void smp_exit_to_user(
    struct micros_hart *hart,
    const struct micros_user_context *context
);

_Noreturn void smp_exit_to_user_unlocked(
    struct micros_hart *hart,
    const struct micros_user_context *context
);

void smp_send_reschedule_ipi_to_slot(size_t target_slot);
void smp_kick_idle_hart(const struct micros_hart *exclude_hart);
void smp_kick_all_other_harts(const struct micros_hart *exclude_hart);
void smp_notify_runnable_thread(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_hart *current_hart
);
void smp_dispatch_pending_work(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *current_hart
);

void smp_tlb_shootdown_all(void);
void smp_tlb_shootdown_page(uint64_t virtual_address);
void smp_icache_shootdown_all(void);
void riscv_publish_page_table_mm_locked(void);
void riscv_publish_page_table_address_mm_locked(uint64_t virtual_address);
void riscv_publish_instructions_mm_locked(void);

enum smp_quiesce_result {
    SMP_QUIESCE_NOT_NEEDED = 0,
    SMP_QUIESCE_ACTIVE,
    SMP_QUIESCE_TIMEOUT,
};

struct smp_quiesce_set {
    struct micros_process_handle process;
    bool process_locked;
    struct micros_thread_handle threads[PROCESS_MAX_THREADS];
    size_t count;
};

bool smp_thread_is_quiesced(struct micros_thread_handle thread);
bool smp_thread_stack_is_busy(uint16_t slot);
bool smp_process_is_quiesced(struct micros_process_handle process);
void smp_clear_quiesced_thread(struct micros_thread_handle thread);
enum smp_quiesce_result smp_quiesce_thread(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_hart *current_hart
);
enum smp_quiesce_result smp_quiesce_endpoint(
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    uint32_t endpoint,
    const struct micros_hart *current_hart,
    struct micros_thread_handle *quiesced_out
);
enum smp_quiesce_result smp_quiesce_process(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    const struct micros_hart *current_hart,
    struct micros_thread_handle skip_thread,
    struct smp_quiesce_set *set_out
);
enum smp_quiesce_result smp_quiesce_endpoint_all(
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    uint32_t endpoint,
    const struct micros_hart *current_hart,
    struct smp_quiesce_set *set_out
);
void smp_unquiesce_thread(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_hart *current_hart
);
void smp_unquiesce_set(
    const struct micros_kernel_objects *objects,
    struct smp_quiesce_set *set,
    const struct micros_hart *current_hart
);

struct micros_hart_handle smp_select_target_hart(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *current_hart
);

struct micros_hart_handle smp_select_target_hart_for_mask(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *current_hart,
    uint64_t affinity_mask
);

bool smp_migrate_thread_runtime(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    struct micros_hart_handle target_hart_handle,
    const struct micros_hart *current_hart
);

bool smp_set_thread_affinity(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uint64_t requested_mask,
    const struct micros_hart *current_hart,
    uint64_t *effective_mask_out
);

bool smp_set_process_affinity(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    uint64_t requested_mask,
    const struct micros_hart *current_hart,
    uint64_t *effective_mask_out
);

bool smp_try_steal_for_hart(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle thief_handle
);

void smp_sync_local_external_interrupt_enable(void);

_Noreturn void micros_smp_secondary_main(
    uintptr_t hart_id,
    struct micros_hart *hart
);

#endif
