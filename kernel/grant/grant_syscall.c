#include "kernel/grant/grant_syscall.h"

#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/grant/grant_copy_internal.h"
#include "kernel/grant/grant_internal.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/smp/smp_lock.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_copy.h"
#include "micros/grant_runtime.h"
#include "micros/grant_syscall_core.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"

struct grant_syscall_execution {
    struct micros_grant_registry *grant_registry;
    struct micros_endpoint_registry *endpoint_registry;
    struct grant_create_plan create_plan;
    struct grant_syscall_request request;
    struct tty_device_authority device_authority;
    grant_t created;
    enum syscall_abi_result decode_result;
    enum micros_grant_error error;
    enum tty_device_authority_status device_status;
    uint64_t abi_result;
};

static _Noreturn void panic_grant_syscall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const char *reason
)
{
    TRAP_PANIC(
        hart == NULL ? 0 : hart->hardware_id,
        reason,
        frame
    );
}

static void grant_syscall_create_request(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct grant_syscall_execution *work
)
{
    work->error = grant_prepare_create(
        work->grant_registry,
        work->endpoint_registry,
        context->objects,
        context->process,
        work->request.endpoint,
        work->request.local_address,
        work->request.length,
        work->request.permissions,
        &work->create_plan
    );
    if (work->error != GRANT_OK) {
        return;
    }
    work->device_status =
        tty_handoff_runtime_inspect_device_binding(
            context->objects,
            &work->device_authority
        );
    if (
        work->device_status
            == TTY_DEVICE_AUTHORITY_INVARIANT
    ) {
        panic_grant_syscall(
            hart,
            frame,
            "grant-device-authority-invariant"
        );
    }
    if (
        work->device_status == TTY_DEVICE_AUTHORITY_ACTIVE
        && tty_device_range_intersects(
            &work->device_authority,
            context->process,
            work->request.local_address,
            work->request.length
        )
    ) {
        work->error = GRANT_ERROR_FAULT;
        return;
    }
    grant_commit_create_prevalidated(
        work->grant_registry,
        &work->create_plan,
        &work->created
    );
}

static void grant_syscall_execute_request(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct grant_syscall_execution *work
)
{
    switch (work->request.operation) {
    case SYSCALL_ABI_GRANT_CREATE:
        smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        grant_syscall_create_request(hart, frame, context, work);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        break;
    case SYSCALL_ABI_GRANT_REVOKE:
        smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        work->error = micros_grant_revoke(
            work->grant_registry,
            work->endpoint_registry,
            context->objects,
            context->process,
            work->request.grant
        );
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        break;
    case SYSCALL_ABI_GRANT_COPY_FROM:
        work->error = micros_grant_copy_from(
            work->grant_registry,
            work->endpoint_registry,
            context->objects,
            context->process,
            work->request.endpoint,
            work->request.grant,
            work->request.offset,
            work->request.local_address,
            work->request.length
        );
        break;
    case SYSCALL_ABI_GRANT_COPY_TO:
        work->error = micros_grant_copy_to(
            work->grant_registry,
            work->endpoint_registry,
            context->objects,
            context->process,
            work->request.endpoint,
            work->request.grant,
            work->request.offset,
            work->request.local_address,
            work->request.length
        );
        break;
    case SYSCALL_ABI_GRANT_VALIDATE:
        work->error = grant_validate_range(
            work->grant_registry,
            work->endpoint_registry,
            context->objects,
            context->process,
            work->request.endpoint,
            work->request.grant,
            work->request.offset,
            work->request.length,
            work->request.permissions
        );
        break;
    default:
        panic_grant_syscall(hart, frame, "grant-request-invariant");
    }
}

enum micros_syscall_return
grant_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    struct grant_syscall_execution work;
    work.created = GRANT_NONE;

    work.grant_registry = grant_runtime_authoritative_registry();
    work.endpoint_registry = ipc_runtime_authoritative_registry();
    if (work.grant_registry == NULL || work.endpoint_registry == NULL) {
        panic_grant_syscall(hart, frame, "grant-runtime-invariant");
    }
    work.decode_result = grant_syscall_decode(
        arguments,
        &work.request
    );
    if (work.decode_result != SYSCALL_ABI_OK) {
        frame->a0 = (uint64_t)(int64_t)work.decode_result;
        return SYSCALL_RETURN_NORMAL;
    }
    grant_syscall_execute_request(hart, frame, context, &work);
    if (work.error == GRANT_OK) {
        frame->a0 = work.request.operation
                == SYSCALL_ABI_GRANT_CREATE
            ? work.created
            : 0;
        return SYSCALL_RETURN_NORMAL;
    }
    if (!grant_abi_map_error(work.error, &work.abi_result)) {
        panic_grant_syscall(hart, frame, "grant-portable-invariant");
    }
    frame->a0 = work.abi_result;
    return SYSCALL_RETURN_NORMAL;
}

static bool grant_bkl_free_caller_ready(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle cur,
    struct micros_process_handle *process_out
)
{
    const struct micros_thread *thread;
    const struct micros_process *process;

    if (cur.generation == 0U || cur.slot >= THREAD_CAPACITY) {
        return false;
    }
    thread = &objects->threads[cur.slot];
    if (
        thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != cur.generation
        || thread->syscall_trace_flags != 0U
        || thread->signal_frame_pending
        || smp_thread_is_quiesced(cur)
        || thread->owner.generation == 0U
        || thread->owner.slot >= PROCESS_CAPACITY
        || smp_process_is_quiesced(thread->owner)
    ) {
        return false;
    }
    process = &objects->processes[thread->owner.slot];
    if (
        process->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || process->generation != thread->owner.generation
    ) {
        return false;
    }
    if (process_out != NULL) {
        *process_out = thread->owner;
    }
    return true;
}

static __attribute__((noinline)) bool grant_bkl_free_create_or_revoke(
    struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle cur,
    struct micros_process_handle process,
    const struct grant_syscall_request *request,
    grant_t *created_out,
    enum micros_grant_error *error_out
)
{
    struct grant_create_plan create_plan;
    struct tty_device_authority device_authority;
    enum tty_device_authority_status device_status;
    enum micros_grant_error err;

    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    if (!grant_bkl_free_caller_ready(objects, cur, NULL)) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        return false;
    }
    if (request->operation == SYSCALL_ABI_GRANT_CREATE) {
        err = grant_prepare_create(
            grant_registry,
            endpoint_registry,
            objects,
            process,
            request->endpoint,
            request->local_address,
            request->length,
            request->permissions,
            &create_plan
        );
        if (err == GRANT_OK) {
            device_status = tty_handoff_runtime_inspect_device_binding(
                objects, &device_authority
            );
            if (device_status == TTY_DEVICE_AUTHORITY_INVARIANT) {
                smp_domain_lock_release(LOCK_DOMAIN_GRANT);
                return false;
            }
            if (
                device_status == TTY_DEVICE_AUTHORITY_ACTIVE
                && tty_device_range_intersects(
                    &device_authority,
                    process,
                    request->local_address,
                    request->length
                )
            ) {
                err = GRANT_ERROR_FAULT;
            } else {
                grant_commit_create_prevalidated(
                    grant_registry, &create_plan, created_out
                );
            }
        }
    } else {
        err = micros_grant_revoke(
            grant_registry, endpoint_registry, objects, process, request->grant
        );
    }
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    if (err == GRANT_ERROR_INVARIANT) {
        return false;
    }
    *error_out = err;
    return true;
}

bool grant_try_bkl_free_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct bootstrap_control_state *bootstrap;
    const struct vm_handoff_state *vm;
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    struct micros_grant_registry *grant_registry;
    const struct micros_endpoint_registry *endpoint_registry;
    struct syscall_arguments arguments;
    struct grant_syscall_request request;
    struct micros_thread_handle cur;
    struct micros_process_handle process = {0, 0};
    enum syscall_abi_result decode_result;
    enum micros_grant_error err = GRANT_OK;
    grant_t created = GRANT_NONE;
    uint64_t abi_result = 0U;

    if (
        !smp_is_active()
        || hart == NULL
        || frame == NULL
        || (
            frame->a7 != SYSCALL_ABI_GRANT_CREATE
            && frame->a7 != SYSCALL_ABI_GRANT_REVOKE
            && frame->a7 != SYSCALL_ABI_GRANT_COPY_FROM
            && frame->a7 != SYSCALL_ABI_GRANT_COPY_TO
            && frame->a7 != SYSCALL_ABI_GRANT_VALIDATE
        )
    ) {
        return false;
    }
    bootstrap = micros_bootstrap_runtime_state();
    vm = vm_handoff_runtime_state();
    ledger = frame_ownership_runtime_ledger();
    objects = kernel_object_runtime_registry();
    grant_registry = grant_runtime_authoritative_registry();
    endpoint_registry = ipc_runtime_registry();
    if (
        bootstrap == NULL
        || bootstrap->phase != BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != VM_HANDOFF_PHASE_HANDED_OFF
        || ledger == NULL
        || ledger->phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF
        || objects == NULL
        || grant_registry == NULL
        || endpoint_registry == NULL
    ) {
        return false;
    }
    cur = hart->current_thread;
    if (!grant_bkl_free_caller_ready(objects, cur, &process)) {
        return false;
    }
    arguments.a0 = frame->a0;
    arguments.a1 = frame->a1;
    arguments.a2 = frame->a2;
    arguments.a3 = frame->a3;
    arguments.a4 = frame->a4;
    arguments.a5 = frame->a5;
    arguments.a6 = frame->a6;
    arguments.a7 = frame->a7;
    decode_result = grant_syscall_decode(&arguments, &request);
    if (decode_result != SYSCALL_ABI_OK) {
        perf_runtime_record_syscall(hart, arguments.a7);
        smp_lock_note_bkl_bypass_grant(smp_lock_table_global());
        smp_lock_note_bkl_bypass_syscall(smp_lock_table_global());
        frame->sepc += 4U;
        frame->a0 = (uint64_t)(int64_t)decode_result;
        return true;
    }
    switch (request.operation) {
    case SYSCALL_ABI_GRANT_CREATE:
    case SYSCALL_ABI_GRANT_REVOKE:
        if (!grant_bkl_free_create_or_revoke(
            grant_registry, endpoint_registry, objects, cur, process,
            &request, &created, &err
        )) {
            return false;
        }
        break;
    case SYSCALL_ABI_GRANT_COPY_FROM:
        if (!grant_copy_try_bkl_free(
            grant_registry, endpoint_registry, objects, cur, process,
            request.endpoint, request.grant, request.offset,
            request.local_address, request.length, GRANT_PERMISSION_READ, &err
        )) {
            return false;
        }
        break;
    case SYSCALL_ABI_GRANT_COPY_TO:
        if (!grant_copy_try_bkl_free(
            grant_registry, endpoint_registry, objects, cur, process,
            request.endpoint, request.grant, request.offset,
            request.local_address, request.length, GRANT_PERMISSION_WRITE, &err
        )) {
            return false;
        }
        break;
    case SYSCALL_ABI_GRANT_VALIDATE:
        if (!grant_validate_range_try_bkl_free(
            grant_registry, endpoint_registry, objects, cur, process,
            request.endpoint, request.grant, request.offset,
            request.length, request.permissions, &err
        )) {
            return false;
        }
        break;
    default:
        return false;
    }
    if (err == GRANT_OK) {
        abi_result = request.operation == SYSCALL_ABI_GRANT_CREATE ? created : 0U;
    } else if (!grant_abi_map_error(err, &abi_result)) {
        return false;
    }
    perf_runtime_record_syscall(hart, arguments.a7);
    smp_lock_note_bkl_bypass_grant(smp_lock_table_global());
    smp_lock_note_bkl_bypass_syscall(smp_lock_table_global());
    frame->sepc += 4U;
    frame->a0 = abi_result;
    return true;
}
