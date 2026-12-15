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
    struct micros_grant_create_plan create_plan;
    struct micros_grant_syscall_request request;
    struct micros_tty_device_authority device_authority;
    micros_grant_t created;
    enum micros_syscall_abi_result decode_result;
    enum micros_grant_error error;
    enum micros_tty_device_authority_status device_status;
    uint64_t abi_result;
};

static _Noreturn void panic_grant_syscall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const char *reason
)
{
    MICROS_TRAP_PANIC(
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
    work->error = micros_grant_prepare_create(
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
    if (work->error != MICROS_GRANT_OK) {
        return;
    }
    work->device_status =
        micros_tty_handoff_runtime_inspect_device_binding(
            context->objects,
            &work->device_authority
        );
    if (
        work->device_status
            == MICROS_TTY_DEVICE_AUTHORITY_INVARIANT
    ) {
        panic_grant_syscall(
            hart,
            frame,
            "grant-device-authority-invariant"
        );
    }
    if (
        work->device_status == MICROS_TTY_DEVICE_AUTHORITY_ACTIVE
        && micros_tty_device_range_intersects(
            &work->device_authority,
            context->process,
            work->request.local_address,
            work->request.length
        )
    ) {
        work->error = MICROS_GRANT_ERROR_FAULT;
        return;
    }
    micros_grant_commit_create_prevalidated(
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
    case MICROS_SYSCALL_ABI_GRANT_CREATE:
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        grant_syscall_create_request(hart, frame, context, work);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        break;
    case MICROS_SYSCALL_ABI_GRANT_REVOKE:
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
        work->error = micros_grant_revoke(
            work->grant_registry,
            work->endpoint_registry,
            context->objects,
            context->process,
            work->request.grant
        );
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        break;
    case MICROS_SYSCALL_ABI_GRANT_COPY_FROM:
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
    case MICROS_SYSCALL_ABI_GRANT_COPY_TO:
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
    case MICROS_SYSCALL_ABI_GRANT_VALIDATE:
        work->error = micros_grant_validate_range(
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
micros_grant_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct grant_syscall_execution work;
    work.created = MICROS_GRANT_NONE;

    if (
        hart == NULL
        || frame == NULL
        || context == NULL
        || arguments == NULL
        || context->objects == NULL
    ) {
        panic_grant_syscall(hart, frame, "grant-syscall-argument");
    }
    work.grant_registry =
        micros_grant_runtime_authoritative_registry();
    work.endpoint_registry =
        micros_ipc_runtime_authoritative_registry();
    if (
        work.grant_registry == NULL
        || work.endpoint_registry == NULL
        || micros_grant_preflight_context(
            work.grant_registry, work.endpoint_registry, context->objects
        ) != MICROS_GRANT_OK
    ) {
        panic_grant_syscall(hart, frame, "grant-runtime-invariant");
    }
    work.decode_result = micros_grant_syscall_decode(
        arguments,
        &work.request
    );
    if (work.decode_result != MICROS_SYSCALL_ABI_OK) {
        frame->a0 = (uint64_t)(int64_t)work.decode_result;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    grant_syscall_execute_request(hart, frame, context, &work);
    if (work.error == MICROS_GRANT_OK) {
        frame->a0 = work.request.operation
                == MICROS_SYSCALL_ABI_GRANT_CREATE
            ? work.created
            : 0;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    if (!micros_grant_abi_map_error(work.error, &work.abi_result)) {
        panic_grant_syscall(hart, frame, "grant-portable-invariant");
    }
    frame->a0 = work.abi_result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}

static bool grant_bkl_free_caller_ready(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle cur,
    struct micros_process_handle *process_out
)
{
    const struct micros_thread *thread;
    const struct micros_process *process;

    if (cur.generation == 0U || cur.slot >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    thread = &objects->threads[cur.slot];
    if (
        thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != cur.generation
        || thread->syscall_trace_flags != 0U
        || thread->signal_frame_pending
        || micros_smp_thread_is_quiesced(cur)
        || thread->owner.generation == 0U
        || thread->owner.slot >= MICROS_PROCESS_CAPACITY
        || micros_smp_process_is_quiesced(thread->owner)
    ) {
        return false;
    }
    process = &objects->processes[thread->owner.slot];
    if (
        process->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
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
    const struct micros_grant_syscall_request *request,
    micros_grant_t *created_out,
    enum micros_grant_error *error_out
)
{
    struct micros_grant_create_plan create_plan;
    struct micros_tty_device_authority device_authority;
    enum micros_tty_device_authority_status device_status;
    enum micros_grant_error err;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    if (!grant_bkl_free_caller_ready(objects, cur, NULL)) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        return false;
    }
    if (request->operation == MICROS_SYSCALL_ABI_GRANT_CREATE) {
        err = micros_grant_prepare_create(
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
        if (err == MICROS_GRANT_OK) {
            device_status = micros_tty_handoff_runtime_inspect_device_binding(
                objects, &device_authority
            );
            if (device_status == MICROS_TTY_DEVICE_AUTHORITY_INVARIANT) {
                micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
                return false;
            }
            if (
                device_status == MICROS_TTY_DEVICE_AUTHORITY_ACTIVE
                && micros_tty_device_range_intersects(
                    &device_authority,
                    process,
                    request->local_address,
                    request->length
                )
            ) {
                err = MICROS_GRANT_ERROR_FAULT;
            } else {
                micros_grant_commit_create_prevalidated(
                    grant_registry, &create_plan, created_out
                );
            }
        }
    } else {
        err = micros_grant_revoke(
            grant_registry, endpoint_registry, objects, process, request->grant
        );
    }
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    if (err == MICROS_GRANT_ERROR_INVARIANT) {
        return false;
    }
    *error_out = err;
    return true;
}

bool micros_grant_try_bkl_free_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct micros_bootstrap_control_state *bootstrap;
    const struct micros_vm_handoff_state *vm;
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    struct micros_grant_registry *grant_registry;
    const struct micros_endpoint_registry *endpoint_registry;
    struct micros_syscall_arguments arguments;
    struct micros_grant_syscall_request request;
    struct micros_thread_handle cur;
    struct micros_process_handle process = {0, 0};
    enum micros_syscall_abi_result decode_result;
    enum micros_grant_error err = MICROS_GRANT_OK;
    micros_grant_t created = MICROS_GRANT_NONE;
    uint64_t abi_result = 0U;

    if (
        !micros_smp_is_active()
        || hart == NULL
        || frame == NULL
        || (
            frame->a7 != MICROS_SYSCALL_ABI_GRANT_CREATE
            && frame->a7 != MICROS_SYSCALL_ABI_GRANT_REVOKE
            && frame->a7 != MICROS_SYSCALL_ABI_GRANT_COPY_FROM
            && frame->a7 != MICROS_SYSCALL_ABI_GRANT_COPY_TO
            && frame->a7 != MICROS_SYSCALL_ABI_GRANT_VALIDATE
        )
    ) {
        return false;
    }
    bootstrap = micros_bootstrap_runtime_state();
    vm = micros_vm_handoff_runtime_state();
    ledger = micros_frame_ownership_runtime_ledger();
    objects = micros_kernel_object_runtime_registry();
    grant_registry = micros_grant_runtime_authoritative_registry();
    endpoint_registry = micros_ipc_runtime_registry();
    if (
        bootstrap == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || ledger == NULL
        || ledger->phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF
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
    decode_result = micros_grant_syscall_decode(&arguments, &request);
    if (decode_result != MICROS_SYSCALL_ABI_OK) {
        micros_perf_runtime_record_syscall(hart, arguments.a7);
        micros_smp_lock_note_bkl_bypass_grant(micros_smp_lock_table_global());
        micros_smp_lock_note_bkl_bypass_syscall(micros_smp_lock_table_global());
        frame->sepc += 4U;
        frame->a0 = (uint64_t)(int64_t)decode_result;
        return true;
    }
    switch (request.operation) {
    case MICROS_SYSCALL_ABI_GRANT_CREATE:
    case MICROS_SYSCALL_ABI_GRANT_REVOKE:
        if (!grant_bkl_free_create_or_revoke(
            grant_registry, endpoint_registry, objects, cur, process,
            &request, &created, &err
        )) {
            return false;
        }
        break;
    case MICROS_SYSCALL_ABI_GRANT_COPY_FROM:
        if (!micros_grant_copy_try_bkl_free(
            grant_registry, endpoint_registry, objects, cur, process,
            request.endpoint, request.grant, request.offset,
            request.local_address, request.length, MICROS_GRANT_PERMISSION_READ, &err
        )) {
            return false;
        }
        break;
    case MICROS_SYSCALL_ABI_GRANT_COPY_TO:
        if (!micros_grant_copy_try_bkl_free(
            grant_registry, endpoint_registry, objects, cur, process,
            request.endpoint, request.grant, request.offset,
            request.local_address, request.length, MICROS_GRANT_PERMISSION_WRITE, &err
        )) {
            return false;
        }
        break;
    case MICROS_SYSCALL_ABI_GRANT_VALIDATE:
        if (!micros_grant_validate_range_try_bkl_free(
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
    if (err == MICROS_GRANT_OK) {
        abi_result = request.operation == MICROS_SYSCALL_ABI_GRANT_CREATE ? created : 0U;
    } else if (!micros_grant_abi_map_error(err, &abi_result)) {
        return false;
    }
    micros_perf_runtime_record_syscall(hart, arguments.a7);
    micros_smp_lock_note_bkl_bypass_grant(micros_smp_lock_table_global());
    micros_smp_lock_note_bkl_bypass_syscall(micros_smp_lock_table_global());
    frame->sepc += 4U;
    frame->a0 = abi_result;
    return true;
}
