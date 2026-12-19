#include "kernel/pm/pm_control_runtime.h"
#include "lib/runtime/memory.h"
#include "tests/qemu/vm_validation_work.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/platform.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/pm/pm_control_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc_core.h"
#include "micros/kernel_object_runtime.h"

static struct pm_control_state control_state;
static uint64_t pm_clock_boot_counter;
static bool pm_timer_armed;
static uint64_t pm_timer_deadline_counter;

static void clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

static bool process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return (
        left.slot == right.slot
        && left.generation == right.generation
    );
}

static bool thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return (
        left.slot == right.slot
        && left.generation == right.generation
    );
}

static bool owner_is_process_bound(struct frame_owner owner)
{
    return (
        owner.kind == FRAME_OWNER_PROCESS_PAGE_TABLE
        || owner.kind == FRAME_OWNER_PROCESS_USER
        || owner.kind == FRAME_OWNER_VM_WIRED
        || owner.kind == FRAME_OWNER_VM_HIDDEN
    );
}

static bool process_frame_owners_are_live(
    const struct micros_frame_ownership *ownership,
    const struct micros_kernel_objects *objects
)
{
    uint64_t frame_index;

    for (
        frame_index = 0;
        frame_index < ownership->managed_frame_count;
        ++frame_index
    ) {
        struct frame_owner owner =
            ownership->owners[frame_index];
        const struct micros_process *process;

        if (!owner_is_process_bound(owner)) {
            continue;
        }
        if (owner.slot >= PROCESS_CAPACITY) {
            return false;
        }
        process = &objects->processes[owner.slot];
        if (
            process->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || process->generation != owner.generation
        ) {
            return false;
        }
    }
    return true;
}

enum pm_control_error pm_control_runtime_prepare(
    const struct bootstrap_binding *binding,
    const struct bootstrap_manifest_entry *entry
)
{
    if (
        binding == NULL
        || entry == NULL
        || binding->service_id != entry->service_id
        || binding->process.slot != entry->process_slot
        || entry->role_flags != MICROS_BOOTSTRAP_ROLE_PM
    ) {
        return PM_CONTROL_ERROR_ARGUMENT;
    }
    pm_clock_boot_counter = riscv_read_time();
    pm_timer_armed = false;
    pm_timer_deadline_counter = 0;
    return pm_control_state_prepare(
        &control_state,
        binding->service_id,
        binding->endpoint,
        entry->profile_id,
        binding->process,
        binding->thread
    );
}

enum pm_control_error pm_control_runtime_reset(void)
{
    if (control_state.service_id == 0) {
        clear_bytes(&control_state, sizeof(control_state));
        pm_clock_boot_counter = 0;
        pm_timer_armed = false;
        pm_timer_deadline_counter = 0;
        return PM_CONTROL_OK;
    }
    if (
        pm_control_state_validate(&control_state)
            != PM_CONTROL_OK
    ) {
        return PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        control_state.active_transaction != 0
        || control_state.exit.phase != PM_CONTROL_EXIT_NONE
    ) {
        return PM_CONTROL_ERROR_STATE;
    }
    clear_bytes(&control_state, sizeof(control_state));
    pm_clock_boot_counter = 0;
    pm_timer_armed = false;
    pm_timer_deadline_counter = 0;
    return PM_CONTROL_OK;
}

const struct pm_control_state *pm_control_runtime_state(
    void
)
{
    return control_state.service_id == 0 ? NULL : &control_state;
}

struct pm_control_state *
pm_control_runtime_authoritative_state(void)
{
    return control_state.service_id == 0 ? NULL : &control_state;
}

enum pm_control_error pm_control_runtime_validate(
    const struct bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    MICROS_VM01_WORK_HIT("vm01-pm-runtime", MICROS_WORK_OWNER_KERNEL_PM,
                        MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
    const struct bootstrap_binding *binding;
    const struct bootstrap_manifest_entry *entry;
    const struct micros_privilege_profile *profile;
    const struct micros_process *process;
    const struct micros_thread *thread;
    const struct endpoint_record *endpoint;
    const struct micros_frame_ownership *ownership =
        frame_ownership_runtime_ledger();

    if (
        bootstrap == NULL
        || registry == NULL
        || objects == NULL
        || ownership == NULL
        || pm_control_runtime_validate_reservation(
            &control_state,
            objects,
            ownership,
            vm_handoff_runtime_state()
        ) != PM_CONTROL_OK
        || !process_frame_owners_are_live(ownership, objects)
    ) {
        return PM_CONTROL_ERROR_INVARIANT;
    }
    binding = bootstrap_control_find_binding(
        bootstrap,
        control_state.service_id
    );
    if (
        binding == NULL
        || binding->manifest_index >= bootstrap->entry_count
    ) {
        return PM_CONTROL_ERROR_INVARIANT;
    }
    entry = &bootstrap->manifest.entries[binding->manifest_index];
    if (
        bootstrap->plan.pm_service_id != control_state.service_id
        || entry->role_flags != MICROS_BOOTSTRAP_ROLE_PM
        || entry->profile_id != control_state.profile_id
        || binding->endpoint != control_state.endpoint
        || !process_handles_equal(
            binding->process,
            control_state.process
        )
        || !thread_handles_equal(
            binding->thread,
            control_state.thread
        )
        || process_resolve(
            objects,
            control_state.process,
            &process
        ) != KERNEL_OBJECT_OK
        || process->address_space_root != binding->root
        || process->primary_endpoint != control_state.endpoint
        || process->privilege_profile != control_state.profile_id
        || thread_resolve(
            objects,
            control_state.thread,
            &thread
        ) != KERNEL_OBJECT_OK
        || !process_handles_equal(
            thread->owner,
            control_state.process
        )
        || !thread->context_attached
        || endpoint_resolve_active(
            registry,
            objects,
            control_state.endpoint,
            &endpoint
        ) != ENDPOINT_OK
        || !process_handles_equal(
            endpoint->owner,
            control_state.process
        )
        || privilege_profile_resolve(
            registry,
            (uint8_t)control_state.profile_id,
            &profile
        ) != ENDPOINT_OK
        || profile->kernel_operations
            != KERNEL_OPERATION_PM_CONTROL
        || privilege_profile_allows_kernel_operation(
            registry,
            (uint8_t)control_state.profile_id,
            2
        ) != ENDPOINT_OK
    ) {
        return PM_CONTROL_ERROR_INVARIANT;
    }
    return PM_CONTROL_OK;
}

enum pm_control_error pm_control_runtime_validate_vm_command(
    const struct bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    MICROS_VM01_WORK_HIT("vm01-pm-selected", MICROS_WORK_OWNER_KERNEL_PM,
                        MICROS_WORK_KIND_INDEX_PROBE, 1);
    const struct micros_frame_ownership *ownership = frame_ownership_runtime_ledger();
    const struct vm_handoff_state *vm = vm_handoff_runtime_state();
    const struct micros_privilege_profile *profile;
    struct bootstrap_service_selection selected;
    struct frame_owner root;

    if (ownership == NULL || ownership->phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF
        || pm_control_runtime_validate_vm_reservation(&control_state, objects, ownership, vm)
            != PM_CONTROL_OK
        || bootstrap_control_select_sealed_service(
            bootstrap, registry, objects, control_state.service_id, &selected
        ) != BOOTSTRAP_OK
        || bootstrap->plan.pm_service_id != control_state.service_id
        || selected.manifest->role_flags != MICROS_BOOTSTRAP_ROLE_PM
        || selected.manifest->profile_id != control_state.profile_id
        || selected.binding->endpoint != control_state.endpoint
        || !process_handles_equal(selected.binding->process, control_state.process)
        || !thread_handles_equal(selected.binding->thread, control_state.thread)
        || privilege_profile_resolve(registry, (uint8_t)control_state.profile_id, &profile)
            != ENDPOINT_OK
        || profile->kernel_operations != KERNEL_OPERATION_PM_CONTROL
        || privilege_profile_allows_kernel_operation(
            registry, (uint8_t)control_state.profile_id, 2
        ) != ENDPOINT_OK
        || frame_ownership_lookup(ownership, selected.binding->root, &root) != FRAME_OWNERSHIP_OK
        || root.kind != FRAME_OWNER_PROCESS_PAGE_TABLE || root.reserved != 0
        || root.slot != control_state.process.slot || root.generation != control_state.process.generation
        || (control_state.prepared.token != 0
            && (!pm_control_application_profile_is_exact(registry)
                || !pm_control_vm_prepared_binding_is_valid(&control_state, objects, registry, vm)))) {
        return PM_CONTROL_ERROR_INVARIANT;
    }
    return PM_CONTROL_OK;
}

static uint64_t pm_ticks_to_ns(uint64_t ticks)
{
    return platform_ticks_to_ns(ticks);
}

enum syscall_abi_result pm_control_runtime_clock_read(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t endpoint,
    uint64_t now_counter,
    struct pm_clock_info *info_out
)
{
    uint64_t elapsed;
    uint64_t process_cpu_ns = 0;

    if (registry == NULL || objects == NULL || info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    elapsed = now_counter >= pm_clock_boot_counter
        ? now_counter - pm_clock_boot_counter : 0;
    if (endpoint != 0) {
        const struct endpoint_record *ep_rec;
        const struct micros_process *process;
        struct micros_thread_handle threads[PROCESS_MAX_THREADS];
        size_t count = 0U;
        uint64_t total_ticks = 0U;

        if (
            endpoint_resolve_active(registry, objects, endpoint, &ep_rec)
                != ENDPOINT_OK
            || process_resolve(objects, ep_rec->owner, &process)
                != KERNEL_OBJECT_OK
            || process->live_thread_count == 0U
            || !process_collect_live_threads(
                objects, ep_rec->owner, threads, PROCESS_MAX_THREADS, &count
            )
            || count == 0U
        ) {
            return SYSCALL_ABI_STATE;
        }
        total_ticks = process->exited_thread_cpu_ticks;
        for (size_t i = 0; i < count; ++i) {
            const struct micros_thread *thread = &objects->threads[threads[i].slot];
            uint64_t t_ticks;

            if (
                thread->scheduler_assigned
                && thread->scheduler_hart.slot < HART_CAPACITY
            ) {
                size_t th_slot = thread->scheduler_hart.slot;
                const struct micros_hart *h = &objects->harts[th_slot];
                uint64_t sample_now;

                smp_rq_lock(th_slot);
                t_ticks = thread->cpu_counter_ticks;
                sample_now = riscv_read_time();
                if (
                    h->slot_state == KERNEL_OBJECT_SLOT_LIVE
                    && h->accounting_owner == SCHEDULER_ACCOUNTING_THREAD
                    && h->accounted_thread.slot == threads[i].slot
                    && h->accounted_thread.generation == threads[i].generation
                    && sample_now > h->accounting_started_at
                ) {
                    uint64_t live_delta = sample_now - h->accounting_started_at;

                    t_ticks = UINT64_MAX - t_ticks < live_delta
                        ? UINT64_MAX : t_ticks + live_delta;
                }
                smp_rq_unlock(th_slot);
            } else {
                t_ticks = thread->cpu_counter_ticks;
            }
            total_ticks = UINT64_MAX - total_ticks < t_ticks
                ? UINT64_MAX : total_ticks + t_ticks;
        }
        process_cpu_ns = pm_ticks_to_ns(total_ticks);
    }
    *info_out = (struct pm_clock_info){
        .version = PM_CLOCK_INFO_VERSION,
        .size = PM_CLOCK_INFO_SIZE,
        .monotonic_ns = pm_ticks_to_ns(elapsed),
        .process_cpu_ns = process_cpu_ns,
        .boot_ns = pm_ticks_to_ns(pm_clock_boot_counter),
    };
    return SYSCALL_ABI_OK;
}

enum syscall_abi_result pm_control_runtime_timer_arm(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    uint64_t deadline_ns,
    uint64_t now_counter
)
{
    uint64_t target_ticks;
    uint64_t target_counter;

    if (registry == NULL || objects == NULL || control_state.service_id == 0) {
        return SYSCALL_ABI_STATE;
    }
    if (deadline_ns == 0) {
        __atomic_store_n(&pm_timer_armed, false, __ATOMIC_RELEASE);
        __atomic_store_n(&pm_timer_deadline_counter, 0U, __ATOMIC_RELAXED);
        return SYSCALL_ABI_OK;
    }
    target_ticks = platform_ns_to_ticks_ceil(deadline_ns);
    target_counter = UINT64_MAX - pm_clock_boot_counter < target_ticks
        ? UINT64_MAX
        : pm_clock_boot_counter + target_ticks;
    if (now_counter >= target_counter) {
        struct ipc_kernel_notification_plan plan;

        uint64_t rq_mask = micros_smp_online_slot_mask();

        __atomic_store_n(&pm_timer_armed, false, __ATOMIC_RELEASE);
        __atomic_store_n(&pm_timer_deadline_counter, 0U, __ATOMIC_RELAXED);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        if (
            ipc_prepare_kernel_notification(
                registry, objects, control_state.endpoint,
                KERNEL_EVENT_PM_TIMER, &plan
            ) == IPC_OK
        ) {
            ipc_commit_kernel_notification_prevalidated(registry, objects, &plan);
        }
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        return SYSCALL_ABI_OK;
    }
    __atomic_store_n(&pm_timer_deadline_counter, target_counter, __ATOMIC_RELAXED);
    __atomic_store_n(&pm_timer_armed, true, __ATOMIC_RELEASE);
    return SYSCALL_ABI_OK;
}

void pm_control_runtime_check_timer(uint64_t now_counter)
{
    struct micros_kernel_objects *objects;
    struct micros_endpoint_registry *registry;
    struct ipc_kernel_notification_plan plan;

    if (
        !__atomic_load_n(&pm_timer_armed, __ATOMIC_ACQUIRE)
        || now_counter < __atomic_load_n(&pm_timer_deadline_counter, __ATOMIC_RELAXED)
    ) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    if (
        !__atomic_load_n(&pm_timer_armed, __ATOMIC_RELAXED)
        || control_state.service_id == 0
        || now_counter < pm_timer_deadline_counter
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return;
    }
    __atomic_store_n(&pm_timer_armed, false, __ATOMIC_RELEASE);
    __atomic_store_n(&pm_timer_deadline_counter, 0U, __ATOMIC_RELAXED);
    objects = kernel_object_runtime_authoritative_registry();
    registry = ipc_runtime_authoritative_registry();
    if (objects == NULL || registry == NULL) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return;
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        if (
            ipc_prepare_kernel_notification(
                registry, objects, control_state.endpoint,
                KERNEL_EVENT_PM_TIMER, &plan
            ) == IPC_OK
        ) {
            ipc_commit_kernel_notification_prevalidated(registry, objects, &plan);
        }
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
}
