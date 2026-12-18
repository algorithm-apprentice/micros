#include "kernel/scheduler/load_accounting.h"
#include "kernel/scheduler/sched_control_syscall.h"

#include "micros/kernel_memory_map.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/perf/perf_core.h"
#include "kernel/scheduler/sched_control_core.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/bootstrap.h"
#include "micros/lockstat.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc.h"
#include "micros/ipc_core.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static struct micros_sched_control_state sched_control_state;
static bool pending_user_timer_tick;
static union {
    struct micros_perf_snapshot snap;
    struct micros_perf_sample_batch batch;
    struct micros_lockstat_snapshot lockstat;
} sched_perf_scratch;

struct sched_user_span {
    uintptr_t physical_address;
    size_t length;
};

void micros_sched_control_runtime_reset(void)
{
    micros_sched_control_reset(&sched_control_state);
    pending_user_timer_tick = false;
}

void micros_sched_control_runtime_cancel_thread_event(
    struct micros_kernel_objects *objects,
    micros_endpoint_t target_endpoint
)
{
    micros_sched_control_cancel_thread_event(
        &sched_control_state,
        objects,
        target_endpoint
    );
}

void micros_sched_control_runtime_force_detach_endpoint(
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    micros_endpoint_t endpoint
)
{
    uint64_t rq_mask;

    if (
        !sched_control_state.attached
        || sched_control_state.sched_endpoint != endpoint
        || objects == NULL
    ) {
        return;
    }
    rq_mask = micros_smp_online_slot_mask();
    micros_smp_rq_lock_mask(rq_mask);
    (void)micros_sched_control_detach(
        &sched_control_state,
        objects,
        registry,
        sched_control_state.sched_process,
        true
    );
    micros_smp_rq_unlock_mask(rq_mask);
    pending_user_timer_tick = false;
}

void micros_sched_control_note_user_timer_tick(void)
{
    if (sched_control_state.attached) {
        pending_user_timer_tick = true;
    }
}

bool micros_sched_control_consume_user_timer_tick(void)
{
    bool pending = pending_user_timer_tick;

    pending_user_timer_tick = false;
    return pending;
}

static enum micros_syscall_abi_result copy_bytes_to_user(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    const void *data,
    size_t length
)
{
    /*
     * Any aligned user buffer <= 4 KiB spans at most two 4 KiB pages.
     * Resolve all spans before writing for failure atomicity.
     */
    struct sched_user_span spans[2];
    size_t span_count = 0;
    const uint8_t *src = data;
    size_t remaining = length;
    uint64_t virtual_cursor = user_address;
    size_t offset = 0;
    size_t span_index;

    if (
        data == NULL
        || length == 0
        || length > MICROS_SV39_PAGE_SIZE
        || user_address < MICROS_USER_VIRTUAL_BASE
        || remaining > MICROS_USER_VIRTUAL_END
        || user_address > MICROS_USER_VIRTUAL_END - remaining
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0) {
        uint64_t physical_address;
        uint32_t permissions;
        size_t contiguous;
        size_t chunk;
        enum micros_user_address_space_error error =
            micros_user_address_space_translate(
                caller_process,
                virtual_cursor,
                &physical_address,
                &permissions,
                &contiguous
            );

        if (
            error != MICROS_USER_ADDRESS_SPACE_OK
            || (permissions & MICROS_SV39_PERMISSION_WRITE) == 0
            || contiguous == 0
            || span_count >= 2
        ) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = remaining < contiguous ? remaining : contiguous;
        spans[span_count].physical_address = (uintptr_t)physical_address;
        spans[span_count].length = chunk;
        ++span_count;
        virtual_cursor += chunk;
        remaining -= chunk;
    }
    for (span_index = 0; span_index < span_count; ++span_index) {
        uint8_t *dst = (uint8_t *)micros_phys_to_virt((uint64_t)spans[span_index].physical_address);
        size_t index;

        for (index = 0; index < spans[span_index].length; ++index) {
            dst[index] = src[offset + index];
        }
        offset += spans[span_index].length;
    }
    return MICROS_SYSCALL_ABI_OK;
}

void micros_sched_control_check_thread_quantum(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
)
{
    struct micros_endpoint_registry *registry;
    struct micros_ipc_kernel_notification_plan plan;
    bool should_notify = false;
    enum micros_ipc_error ipc_error;
    enum micros_syscall_abi_result result;

    if (objects == NULL) {
        objects = micros_kernel_object_runtime_authoritative_registry();
    }
    if (
        !sched_control_state.attached
        || objects == NULL
        || !micros_sched_control_thread_needs_quantum(
            &sched_control_state,
            objects,
            thread_handle
        )
    ) {
        return;
    }
    registry = micros_ipc_runtime_authoritative_registry();
    if (registry == NULL) {
        return;
    }
    uint64_t rq_mask = micros_smp_online_slot_mask();

    if (
        !micros_sched_control_prepare_thread_quantum(
            &sched_control_state,
            objects,
            thread_handle
        )
    ) {
        micros_smp_rq_lock_mask(rq_mask);
        (void)micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            sched_control_state.sched_process,
            true
        );
        micros_smp_rq_unlock_mask(rq_mask);
        return;
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_rq_lock_mask(rq_mask);
    ipc_error = micros_ipc_prepare_kernel_notification(
        registry,
        objects,
        sched_control_state.sched_endpoint,
        MICROS_KERNEL_EVENT_SCHED_NO_QUANTUM,
        &plan
    );
    if (ipc_error != MICROS_IPC_OK) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        /* Failure agreement: SCHED is unreachable; restore kernel round-robin */
        micros_smp_rq_lock_mask(rq_mask);
        (void)micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            sched_control_state.sched_process,
            true
        );
        micros_smp_rq_unlock_mask(rq_mask);
        return;
    }
    result = micros_sched_control_on_thread_quantum(
        &sched_control_state,
        objects,
        thread_handle,
        &should_notify
    );
    if (result != MICROS_SYSCALL_ABI_OK) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        (void)micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            sched_control_state.sched_process,
            true
        );
        micros_smp_rq_unlock_mask(rq_mask);
        return;
    }
    micros_ipc_commit_kernel_notification_prevalidated(
        registry,
        objects,
        &plan
    );
    micros_smp_rq_unlock_mask(rq_mask);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
}

void micros_sched_control_runtime_timer_tick(void)
{
    struct micros_kernel_objects *objects;
    struct micros_endpoint_registry *registry;
    struct micros_ipc_kernel_notification_plan plan;
    bool should_balance = false;
    uint64_t rq_mask;

    if (!sched_control_state.attached) {
        return;
    }
    micros_sched_control_on_timer_tick(&sched_control_state, &should_balance);
    if (!should_balance) {
        return;
    }
    objects = micros_kernel_object_runtime_authoritative_registry();
    registry = micros_ipc_runtime_authoritative_registry();
    if (objects == NULL || registry == NULL) {
        return;
    }
    rq_mask = micros_smp_online_slot_mask();
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_rq_lock_mask(rq_mask);
    if (
        micros_ipc_prepare_kernel_notification(
            registry,
            objects,
            sched_control_state.sched_endpoint,
            MICROS_KERNEL_EVENT_SCHED_BALANCE,
            &plan
        ) != MICROS_IPC_OK
    ) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        (void)micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            sched_control_state.sched_process,
            true
        );
        micros_smp_rq_unlock_mask(rq_mask);
        return;
    }
    micros_ipc_commit_kernel_notification_prevalidated(
        registry,
        objects,
        &plan
    );
    micros_smp_rq_unlock_mask(rq_mask);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
}

enum micros_syscall_return micros_sched_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    const struct micros_endpoint_registry *registry =
        micros_ipc_runtime_registry();
    struct micros_sched_control_request request;
    enum micros_syscall_abi_result result;

    (void)hart;
    if (
        frame == NULL
        || context == NULL
        || arguments == NULL
        || objects == NULL
        || registry == NULL
        || context->process.slot >= MICROS_PROCESS_CAPACITY
    ) {
        if (frame != NULL) {
            frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
        }
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    result = micros_sched_control_decode(arguments, &request);
    if (result != MICROS_SYSCALL_ABI_OK) {
        frame->a0 = (uint64_t)(int64_t)result;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }

    switch (request.command) {
    case MICROS_SCHED_CONTROL_ATTACH: {
        const struct micros_process *caller =
            &objects->processes[context->process.slot];

        result = micros_sched_control_attach(
            &sched_control_state,
            objects,
            registry,
            context->process,
            caller->primary_endpoint,
            request.balance_interval_ticks
        );
        break;
    }
    case MICROS_SCHED_CONTROL_SET_POLICY: {
        const struct micros_bootstrap_control_state *bootstrap =
            micros_bootstrap_runtime_state();
        struct micros_smp_quiesce_set qset;
        enum micros_smp_quiesce_result qres = MICROS_SMP_QUIESCE_NOT_NEEDED;

        qset.count = 0U;

        if (
            bootstrap != NULL
            && bootstrap->phase != MICROS_BOOTSTRAP_PHASE_UNINITIALIZED
            && bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        if (
            micros_sched_control_can_quiesce_target(
                &sched_control_state,
                objects,
                registry,
                context->process,
                request.target_endpoint
            )
        ) {
            qres = micros_smp_quiesce_endpoint_all(
                objects,
                registry,
                request.target_endpoint,
                hart,
                &qset
            );
            if (qres == MICROS_SMP_QUIESCE_TIMEOUT) {
                result = MICROS_SYSCALL_ABI_STATE;
                break;
            }
        }
        {
            uint64_t rq_mask = micros_smp_online_slot_mask();

            micros_smp_rq_lock_mask(rq_mask);
            result = micros_sched_control_set_policy(
                &sched_control_state,
                objects,
                registry,
                context->process,
                request.target_endpoint,
                request.priority,
                request.quantum_counter_ticks,
                request.flags
            );
            micros_smp_rq_unlock_mask(rq_mask);
        }
        if (qres == MICROS_SMP_QUIESCE_ACTIVE) {
            micros_smp_unquiesce_set(objects, &qset, hart);
        }
        break;
    }
    case MICROS_SCHED_CONTROL_POLL_EVENT: {
        struct micros_sched_quantum_event event;

        result = micros_sched_control_peek_event(
            &sched_control_state,
            objects,
            registry,
            context->process,
            &event
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            result = copy_bytes_to_user(
                context->process,
                request.user_buffer,
                &event,
                sizeof(event)
            );
            if (result == MICROS_SYSCALL_ABI_OK) {
                result = micros_sched_control_pop_event(
                    &sched_control_state,
                    objects,
                    registry,
                    context->process
                );
            }
        }
        break;
    }
    case MICROS_SCHED_CONTROL_DETACH: {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_rq_lock_mask(rq_mask);
        result = micros_sched_control_detach(
            &sched_control_state,
            objects,
            registry,
            context->process,
            false
        );
        micros_smp_rq_unlock_mask(rq_mask);
        if (result == MICROS_SYSCALL_ABI_OK) {
            pending_user_timer_tick = false;
        }
        break;
    }
    case MICROS_SCHED_CONTROL_QUERY_LOAD: {
        const struct micros_bootstrap_control_state *bootstrap =
            micros_bootstrap_runtime_state();
        struct micros_load_info info;

        result = micros_sched_control_authorize_load_query(
            objects,
            registry,
            context->process
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (
            bootstrap == NULL
            || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        if (
            !micros_load_accounting_snapshot(
                micros_load_accounting_runtime_state(),
                objects,
                riscv_read_time(),
                &info
            )
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        {
            const struct micros_frame_ownership *ownership =
                micros_frame_ownership_runtime_ledger();

            if (ownership != NULL && ownership->allocator != NULL) {
                info.total_frames = ownership->allocator->managed_frame_count;
                info.free_frames = ownership->allocator->free_frame_count;
            }
        }
        result = copy_bytes_to_user(
            context->process,
            request.user_buffer,
            &info,
            sizeof(info)
        );
        break;
    }
    case MICROS_SCHED_CONTROL_PERF_QUERY: {
        const struct micros_bootstrap_control_state *bootstrap =
            micros_bootstrap_runtime_state();

        result = micros_sched_control_authorize_load_query(
            objects,
            registry,
            context->process
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (
            bootstrap == NULL
            || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        {
            bool ok;

            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
            ok = micros_perf_snapshot(
                micros_perf_runtime_state(),
                objects,
                riscv_read_time(),
                &sched_perf_scratch.snap
            );
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
            if (!ok) {
                result = MICROS_SYSCALL_ABI_STATE;
                break;
            }
        }
        result = copy_bytes_to_user(
            context->process,
            request.user_buffer,
            &sched_perf_scratch.snap,
            sizeof(sched_perf_scratch.snap)
        );
        break;
    }
    case MICROS_SCHED_CONTROL_LOCKSTAT: {
        const struct micros_bootstrap_control_state *bootstrap =
            micros_bootstrap_runtime_state();

        result = micros_sched_control_authorize_load_query(
            objects,
            registry,
            context->process
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (
            bootstrap == NULL
            || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        micros_smp_lockstat_capture(
            micros_smp_lock_table_global(),
            (uint32_t)micros_smp_online_hart_count(),
            &sched_perf_scratch.lockstat
        );
        result = copy_bytes_to_user(
            context->process,
            request.user_buffer,
            &sched_perf_scratch.lockstat,
            sizeof(sched_perf_scratch.lockstat)
        );
        break;
    }
    case MICROS_SCHED_CONTROL_PERF_CONTROL: {
        const struct micros_bootstrap_control_state *bootstrap =
            micros_bootstrap_runtime_state();
        struct micros_perf_control_req perf_req = {
            .version = MICROS_PERF_VERSION,
            .op = request.perf_op,
            .period_ticks = request.perf_period,
            .flags = request.flags,
            .target_endpoint = request.target_endpoint,
            .reserved = {0U, 0U, 0U},
        };

        result = micros_sched_control_authorize_load_query(
            objects,
            registry,
            context->process
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (
            bootstrap == NULL
            || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        {
            bool ok;

            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
            ok = micros_perf_control(micros_perf_runtime_state(), &perf_req);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
            result = ok ? MICROS_SYSCALL_ABI_OK : MICROS_SYSCALL_ABI_ARGUMENT;
        }
        break;
    }
    case MICROS_SCHED_CONTROL_PERF_DRAIN: {
        const struct micros_bootstrap_control_state *bootstrap =
            micros_bootstrap_runtime_state();

        result = micros_sched_control_authorize_load_query(
            objects,
            registry,
            context->process
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (
            bootstrap == NULL
            || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        {
            bool ok;

            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
            ok = micros_perf_drain_peek(
                micros_perf_runtime_state(),
                request.perf_max_samples,
                &sched_perf_scratch.batch
            );
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
            if (!ok) {
                result = MICROS_SYSCALL_ABI_STATE;
                break;
            }
        }
        result = copy_bytes_to_user(
            context->process,
            request.user_buffer,
            &sched_perf_scratch.batch,
            sizeof(sched_perf_scratch.batch)
        );
        if (result == MICROS_SYSCALL_ABI_OK && sched_perf_scratch.batch.count > 0U) {
            bool committed;

            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_PERF);
            committed = micros_perf_drain_commit(
                micros_perf_runtime_state(),
                sched_perf_scratch.batch.count
            );
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_PERF);
            if (!committed) {
                result = MICROS_SYSCALL_ABI_STATE;
            }
        }
        break;
    }
    default:
        result = MICROS_SYSCALL_ABI_ARGUMENT;
        break;
    }

    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}
