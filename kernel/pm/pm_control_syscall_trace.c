#include "kernel/pm/pm_control_syscall_internal.h"

#include "micros/kernel_memory_map.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/scheduler/load_accounting.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "lib/runtime/memory.h"
#include "micros/device_control.h"
#include "micros/frame_ownership.h"
#include "micros/panic.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"

struct trace_user_span {
    uintptr_t physical_address;
    size_t length;
};

static enum syscall_abi_result translate_user_spans(
    const struct micros_pm_control_syscall_runtime *runtime,
    struct micros_process_handle process,
    uint64_t user_va,
    size_t total_len,
    uint32_t required_perm,
    bool reject_shared_cow_write,
    bool allow_private_rx_write,
    struct trace_user_span spans[2],
    size_t *span_count_out,
    bool *hit_exec_out
)
{
    uint64_t current = user_va;
    size_t remaining = total_len;
    size_t count = 0;
    struct tty_device_authority device_authority;
    enum tty_device_authority_status device_status;

    if (hit_exec_out != NULL) {
        *hit_exec_out = false;
    }
    if (
        total_len == 0
        || total_len > SV39_PAGE_SIZE
        || user_va < MICROS_USER_VIRTUAL_BASE
        || total_len > USER_VIRTUAL_END
        || user_va > USER_VIRTUAL_END - total_len
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    device_status = tty_handoff_runtime_inspect_device_binding(
        runtime->objects, &device_authority
    );
    if (device_status == TTY_DEVICE_AUTHORITY_INVARIANT) {
        pm_control_syscall_fail(runtime);
    }
    if (
        device_status == TTY_DEVICE_AUTHORITY_ACTIVE
        && tty_device_range_intersects(
            &device_authority, process, (uintptr_t)user_va, total_len
        )
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }

    while (remaining != 0) {
        uint64_t physical_address = 0;
        uint32_t permissions = 0;
        size_t contiguous = 0;
        size_t chunk;
        bool rx_override = false;
        enum user_address_space_error error;

        if (count >= 2) {
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        if (current >= DEVICE_MMIO_VA_BASE && current < DEVICE_MMIO_VA_END) {
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        error = user_address_space_translate(
            process, current, &physical_address, &permissions, &contiguous
        );
        if (
            error == USER_ADDRESS_SPACE_ERROR_RANGE
            || error == USER_ADDRESS_SPACE_ERROR_NOT_MAPPED
            || error == USER_ADDRESS_SPACE_ERROR_PERMISSION
        ) {
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        if (error != USER_ADDRESS_SPACE_OK || contiguous == 0) {
            return SYSCALL_ABI_STATE;
        }
        if ((permissions & required_perm) != required_perm) {
            if (
                allow_private_rx_write
                && (permissions & (SV39_PERMISSION_READ | SV39_PERMISSION_EXECUTE))
                    == (SV39_PERMISSION_READ | SV39_PERMISSION_EXECUTE)
            ) {
                rx_override = true;
            } else {
                return SYSCALL_ABI_MEMORY_FAULT;
            }
        }
        if (rx_override) {
            struct frame_owner owner;
            uint64_t page_pa = physical_address & ~(uint64_t)(SV39_PAGE_SIZE - 1U);

            if (
                runtime->ownership == NULL
                || frame_ownership_lookup(runtime->ownership, page_pa, &owner)
                    != FRAME_OWNERSHIP_OK
                || (owner.kind != FRAME_OWNER_PROCESS_USER
                    && owner.kind != FRAME_OWNER_VM_WIRED)
                || owner.slot != process.slot
                || owner.generation != process.generation
            ) {
                return SYSCALL_ABI_MEMORY_FAULT;
            }
        } else if (reject_shared_cow_write && runtime->ownership != NULL) {
            struct frame_owner owner;
            uint64_t page_pa = physical_address & ~(uint64_t)(SV39_PAGE_SIZE - 1U);

            if (
                frame_ownership_lookup(runtime->ownership, page_pa, &owner)
                    != FRAME_OWNERSHIP_OK
                || owner.kind == FRAME_OWNER_VM_SHARED
            ) {
                return SYSCALL_ABI_MEMORY_FAULT;
            }
        }
        if (hit_exec_out != NULL && (permissions & SV39_PERMISSION_EXECUTE) != 0) {
            *hit_exec_out = true;
        }
        chunk = contiguous < remaining ? contiguous : remaining;
        spans[count].physical_address = (uintptr_t)physical_address;
        spans[count].length = chunk;
        ++count;
        current += chunk;
        remaining -= chunk;
    }
    *span_count_out = count;
    return SYSCALL_ABI_OK;
}

static void copy_from_spans(
    uint8_t *dst,
    const struct trace_user_span *spans,
    size_t span_count
)
{
    size_t offset = 0;

    for (size_t i = 0; i < span_count; ++i) {
        (void)micros_runtime_memcpy(
            dst + offset, micros_phys_to_virt_const((uint64_t)spans[i].physical_address), spans[i].length
        );
        offset += spans[i].length;
    }
}

static void copy_to_spans(
    const struct trace_user_span *spans,
    size_t span_count,
    const uint8_t *src
)
{
    size_t offset = 0;

    for (size_t i = 0; i < span_count; ++i) {
        (void)micros_runtime_memcpy(
            micros_phys_to_virt((uint64_t)spans[i].physical_address), src + offset, spans[i].length
        );
        offset += spans[i].length;
    }
}

static void copy_spans_to_spans(
    const struct trace_user_span *dst_spans,
    size_t dst_count,
    const struct trace_user_span *src_spans,
    size_t src_count
)
{
    size_t di = 0;
    size_t doff = 0;
    size_t si = 0;
    size_t soff = 0;

    while (di < dst_count && si < src_count) {
        size_t drem = dst_spans[di].length - doff;
        size_t srem = src_spans[si].length - soff;
        size_t chunk = drem < srem ? drem : srem;

        (void)micros_runtime_memcpy(
            (uint8_t *)micros_phys_to_virt((uint64_t)dst_spans[di].physical_address) + doff,
            (const uint8_t *)micros_phys_to_virt_const((uint64_t)src_spans[si].physical_address) + soff,
            chunk
        );
        doff += chunk;
        soff += chunk;
        if (doff == dst_spans[di].length) {
            ++di;
            doff = 0;
        }
        if (soff == src_spans[si].length) {
            ++si;
            soff = 0;
        }
    }
}

static enum micros_syscall_return handle_rusage_read(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct trace_user_span pm_spans[2];
    size_t pm_span_count = 0;
    struct pm_rusage_snapshot snapshot;
    enum syscall_abi_result span_res;
    enum pm_control_error err;

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    span_res = translate_user_spans(
        runtime, runtime->context->process, request->output_address,
        sizeof(snapshot), SV39_PERMISSION_WRITE, false, false,
        pm_spans, &pm_span_count, NULL
    );
    if (span_res != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return pm_control_syscall_return_result(runtime, span_res);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    err = pm_control_rusage_read_snapshot(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        runtime->ownership, request->endpoint, &snapshot
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    if (err != PM_CONTROL_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (err == PM_CONTROL_ERROR_STATE) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
        if (err == PM_CONTROL_ERROR_ARGUMENT) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
        }
        pm_control_syscall_fail(runtime);
    }
    copy_to_spans(pm_spans, pm_span_count, (const uint8_t *)&snapshot);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_trace_regs(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    bool write = request->trace_write != 0;
    struct trace_user_span pm_spans[2];
    size_t pm_span_count = 0;
    struct micros_user_context in_ctx;
    struct pm_control_trace_regs_plan plan;
    enum syscall_abi_result span_res;
    enum pm_control_error err;

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    span_res = translate_user_spans(
        runtime, runtime->context->process, request->output_address,
        sizeof(struct micros_user_context),
        write ? SV39_PERMISSION_READ : SV39_PERMISSION_WRITE,
        false, false, pm_spans, &pm_span_count, NULL
    );
    if (span_res != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return pm_control_syscall_return_result(runtime, span_res);
    }
    if (write) {
        copy_from_spans((uint8_t *)&in_ctx, pm_spans, pm_span_count);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    err = pm_control_trace_regs_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        request->endpoint, write, write ? &in_ctx : NULL, &plan
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    if (err != PM_CONTROL_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (err == PM_CONTROL_ERROR_ARGUMENT) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
        }
        if (err == PM_CONTROL_ERROR_STATE) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
        pm_control_syscall_fail(runtime);
    }
    if (!write) {
        copy_to_spans(pm_spans, pm_span_count, (const uint8_t *)&plan.context);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (
        user_execution_validate_context(plan.thread, &plan.context)
            != USER_EXECUTION_OK
    ) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
    }
    pm_control_trace_regs_commit_prevalidated(runtime->objects, &plan);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_trace_mem(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    uint32_t mode = request->trace_write;
    bool write = mode != PM_TRACE_MEM_READ;
    bool allow_rx = mode == PM_TRACE_MEM_WRITE_TEXT;
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres = SMP_QUIESCE_NOT_NEEDED;
    struct pm_control_trace_mem_plan plan;
    struct trace_user_span pm_spans[2];
    struct trace_user_span target_spans[2];
    size_t pm_count = 0;
    size_t target_count = 0;
    bool target_exec = false;
    enum syscall_abi_result result = SYSCALL_ABI_OK;
    enum pm_control_error err;

    qset.count = 0U;
    if (write) {
        qres = smp_quiesce_endpoint_all(
            runtime->objects,
            runtime->registry,
            request->endpoint,
            runtime->hart,
            &qset
        );
        if (qres == SMP_QUIESCE_TIMEOUT) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    err = pm_control_trace_mem_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        request->endpoint, mode, request->trace_address, request->trace_length, &plan
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    if (err == PM_CONTROL_ERROR_ARGUMENT) {
        result = SYSCALL_ABI_ARGUMENT;
        goto done;
    }
    if (err == PM_CONTROL_ERROR_STATE) {
        result = SYSCALL_ABI_STATE;
        goto done;
    }
    if (err != PM_CONTROL_OK) {
        if (qres == SMP_QUIESCE_ACTIVE) {
            smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
        }
        pm_control_syscall_fail(runtime);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    result = translate_user_spans(
        runtime, runtime->context->process, request->output_address, plan.length,
        write ? SV39_PERMISSION_READ : SV39_PERMISSION_WRITE,
        false, false, pm_spans, &pm_count, NULL
    );
    if (result != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        goto done;
    }
    result = translate_user_spans(
        runtime, plan.process, plan.target_va, plan.length,
        write ? SV39_PERMISSION_WRITE : SV39_PERMISSION_READ,
        write, allow_rx, target_spans, &target_count, &target_exec
    );
    if (result != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        goto done;
    }
    if (write) {
        copy_spans_to_spans(target_spans, target_count, pm_spans, pm_count);
        if (target_exec) {
            riscv_publish_instructions_mm_locked();
        }
    } else {
        copy_spans_to_spans(pm_spans, pm_count, target_spans, target_count);
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
done:
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    return pm_control_syscall_return_result(runtime, result);
}

static enum micros_syscall_return handle_trace_resume(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct pm_control_trace_resume_plan plan;
    enum pm_control_error err;

    {
        uint64_t rq_mask = micros_smp_online_slot_mask();
        enum pm_control_error commit_err;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        err = pm_control_trace_resume_preflight(
            runtime->state, runtime->objects, runtime->registry, runtime->handoff,
            request->endpoint, &plan
        );
        if (err != PM_CONTROL_OK) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (err == PM_CONTROL_ERROR_ARGUMENT) {
                return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
            }
            if (err == PM_CONTROL_ERROR_STATE) {
                return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
            }
            pm_control_syscall_fail(runtime);
        }
        commit_err = pm_control_trace_resume_commit_prevalidated(
            runtime->objects, runtime->handoff, &plan
        );
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (commit_err != PM_CONTROL_OK) {
            pm_control_syscall_fail(runtime);
        }
    }
    smp_kick_idle_hart(runtime->hart);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_shutdown(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    enum pm_control_error err;
    bool sealed = runtime->bootstrap != NULL
        && runtime->bootstrap->phase == BOOTSTRAP_PHASE_SEALED;

    err = pm_control_shutdown_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff,
        sealed, request->shutdown_mode
    );
    if (err == PM_CONTROL_ERROR_ARGUMENT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
    }
    if (err == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (err != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }

    riscv_timer_interrupt_disable();
    panic_seize();
    if (request->shutdown_mode == PM_SHUTDOWN_POWEROFF) {
        uart_write("MICROS_SYSTEM_SHUTDOWN mode=poweroff\n");
        uart_flush();
        (void)sbi_system_reset(SBI_RESET_TYPE_SHUTDOWN, SBI_RESET_REASON_NONE);
        (void)sbi_system_reset(SBI_RESET_TYPE_COLD_REBOOT, SBI_RESET_REASON_NONE);
    } else if (request->shutdown_mode == PM_SHUTDOWN_REBOOT) {
        uart_write("MICROS_SYSTEM_SHUTDOWN mode=reboot\n");
        uart_flush();
        (void)sbi_system_reset(SBI_RESET_TYPE_COLD_REBOOT, SBI_RESET_REASON_NONE);
    } else {
        uart_write("MICROS_SYSTEM_SHUTDOWN mode=halt\n");
        uart_flush();
    }
    for (;;) {
        __asm__ volatile("wfi");
    }
}

static struct kernel_system_snapshot pm_system_snapshot_scratch;

static enum micros_syscall_return handle_query_load(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_load_info info;
    struct trace_user_span spans[2];
    size_t span_count = 0;
    enum pm_control_error err;
    enum syscall_abi_result abi_res;
    bool sealed = runtime->bootstrap != NULL
        && runtime->bootstrap->phase == BOOTSTRAP_PHASE_SEALED;

    err = pm_control_query_load_preflight(
        runtime->state, runtime->objects, runtime->registry, runtime->handoff, sealed
    );
    if (err == PM_CONTROL_ERROR_ARGUMENT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
    }
    if (err == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (err != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }
    if (
        !load_accounting_snapshot(
            load_accounting_runtime_state(),
            runtime->objects,
            riscv_read_time(),
            &info
        )
    ) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    if (runtime->ownership != NULL && runtime->ownership->allocator != NULL) {
        info.total_frames = runtime->ownership->allocator->managed_frame_count;
        info.free_frames = runtime->ownership->allocator->free_frame_count;
    }
    abi_res = translate_user_spans(
        runtime, runtime->context->process, request->output_address, sizeof(info),
        SV39_PERMISSION_WRITE, false, false, spans, &span_count, NULL
    );
    if (abi_res != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return pm_control_syscall_return_result(runtime, abi_res);
    }
    copy_to_spans(spans, span_count, (const uint8_t *)&info);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_system_snapshot(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_load_info load_info;
    struct trace_user_span spans[2];
    size_t span_count = 0;
    enum pm_control_error err;
    enum syscall_abi_result abi_res;
    uint64_t uptime_ns = 0;
    bool sealed = runtime->bootstrap != NULL
        && runtime->bootstrap->phase == BOOTSTRAP_PHASE_SEALED;

    if (
        load_accounting_snapshot(
            load_accounting_runtime_state(),
            runtime->objects,
            riscv_read_time(),
            &load_info
        )
    ) {
        uptime_ns = load_info.uptime_ns;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    err = pm_control_system_snapshot_fill(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        runtime->ownership,
        sealed,
        runtime->bootstrap != NULL ? runtime->bootstrap->manifest.entries : NULL,
        runtime->bootstrap != NULL ? runtime->bootstrap->bindings : NULL,
        runtime->bootstrap != NULL ? runtime->bootstrap->entry_count : 0,
        uptime_ns,
        &pm_system_snapshot_scratch
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    if (err != PM_CONTROL_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (err == PM_CONTROL_ERROR_ARGUMENT) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
        }
        if (err == PM_CONTROL_ERROR_STATE) {
            return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
        }
        pm_control_syscall_fail(runtime);
    }
    abi_res = translate_user_spans(
        runtime, runtime->context->process, request->output_address,
        sizeof(pm_system_snapshot_scratch), SV39_PERMISSION_WRITE, false, false,
        spans, &span_count, NULL
    );
    if (abi_res != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return pm_control_syscall_return_result(runtime, abi_res);
    }
    copy_to_spans(spans, span_count, (const uint8_t *)&pm_system_snapshot_scratch);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_set_priority(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres;
    enum pm_control_error err;
    bool sealed = runtime->bootstrap != NULL
        && runtime->bootstrap->phase == BOOTSTRAP_PHASE_SEALED;

    qset.count = 0U;

    qres = smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        err = pm_control_set_priority_apply(
            runtime->state,
            runtime->objects,
            runtime->registry,
            runtime->handoff,
            sealed,
            request->endpoint,
            (uint8_t)request->priority
        );
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    if (err == PM_CONTROL_ERROR_ARGUMENT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
    }
    if (err == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (err != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_trace_syscall(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres;
    enum pm_control_error err;

    qset.count = 0U;
    qres = smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    err = pm_control_trace_syscall_apply(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        request->endpoint,
        request->trace_write != 0U
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    if (err == PM_CONTROL_ERROR_ARGUMENT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
    }
    if (err == PM_CONTROL_ERROR_STATE) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (err != PM_CONTROL_OK) {
        pm_control_syscall_fail(runtime);
    }
    return pm_control_syscall_return_result(runtime, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_set_affinity(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    const struct endpoint_record *ep_rec = NULL;
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres;
    uint64_t eff_mask = 0U;
    bool ok;

    if (
        endpoint_resolve_active(
            runtime->registry, runtime->objects, request->endpoint, &ep_rec
        ) != ENDPOINT_OK
        || ep_rec == NULL
        || ep_rec->owner.slot >= PROCESS_CAPACITY
        || runtime->objects->processes[ep_rec->owner.slot].privilege_profile
            != MICROS_PRIVILEGE_PROFILE_APPLICATION
    ) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    qset.count = 0U;
    qres = smp_quiesce_endpoint_all(
        runtime->objects,
        runtime->registry,
        request->endpoint,
        runtime->hart,
        &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    ok = smp_set_process_affinity(
        runtime->objects,
        ep_rec->owner,
        request->affinity_mask,
        runtime->hart,
        &eff_mask
    );
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(runtime->objects, &qset, runtime->hart);
    }
    if (!ok) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_ARGUMENT);
    }
    runtime->frame->a0 = eff_mask;
    return SYSCALL_RETURN_NORMAL;
}

static enum micros_syscall_return handle_get_affinity(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    const struct endpoint_record *ep_rec = NULL;
    const struct micros_process *proc;
    uint64_t raw_mask;
    uint64_t eff_mask;

    if (
        endpoint_resolve_active(
            runtime->registry, runtime->objects, request->endpoint, &ep_rec
        ) != ENDPOINT_OK
        || ep_rec == NULL
        || ep_rec->owner.slot >= PROCESS_CAPACITY
    ) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    proc = &runtime->objects->processes[ep_rec->owner.slot];
    if (proc->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        return pm_control_syscall_return_result(runtime, SYSCALL_ABI_STATE);
    }
    if (
        proc->live_thread_count == 1U
        && proc->sole_thread.generation != 0U
        && proc->sole_thread.slot < THREAD_CAPACITY
    ) {
        raw_mask = runtime->objects->threads[proc->sole_thread.slot].cpu_affinity_mask;
    } else {
        raw_mask = proc->default_cpu_affinity;
    }
    eff_mask = smp_affinity_effective_mask(raw_mask, micros_smp_online_slot_mask());
    runtime->frame->a0 = eff_mask;
    return SYSCALL_RETURN_NORMAL;
}

enum micros_syscall_return pm_control_syscall_handle_trace(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    switch (request->command) {
    case PM_CONTROL_RUSAGE_READ:
        return handle_rusage_read(runtime, request);
    case PM_CONTROL_TRACE_REGS:
        return handle_trace_regs(runtime, request);
    case PM_CONTROL_TRACE_MEM:
        return handle_trace_mem(runtime, request);
    case PM_CONTROL_TRACE_RESUME:
        return handle_trace_resume(runtime, request);
    case PM_CONTROL_TRACE_SYSCALL:
        return handle_trace_syscall(runtime, request);
    case PM_CONTROL_SHUTDOWN:
        return handle_shutdown(runtime, request);
    case PM_CONTROL_QUERY_LOAD:
        return handle_query_load(runtime, request);
    case PM_CONTROL_SYSTEM_SNAPSHOT:
        return handle_system_snapshot(runtime, request);
    case PM_CONTROL_SET_PRIORITY:
        return handle_set_priority(runtime, request);
    case PM_CONTROL_SET_AFFINITY:
        return handle_set_affinity(runtime, request);
    case PM_CONTROL_GET_AFFINITY:
        return handle_get_affinity(runtime, request);
    default:
        pm_control_syscall_fail(runtime);
    }
}
