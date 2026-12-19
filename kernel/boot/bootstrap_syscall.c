#include "kernel/boot/bootstrap_syscall_internal.h"
#include "lib/runtime/memory.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_internal.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/memory/user_address_space_internal.h"
#include "kernel/platform/plic.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
#include "kernel/tests/tty/tty_service_test.h"
#endif
#include "micros/frame_ownership_runtime.h"
#include "micros/panic.h"
#include "micros/user_execution.h"

/* ---- Shared syscall helpers ---- */

static _Noreturn void panic_bootstrap_syscall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const char *reason
)
{
    MICROS_TRAP_PANIC(hart == NULL ? 0U : hart->hardware_id, reason, frame);
}

_Noreturn void bootstrap_syscall_fail_active_bootstrap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    micros_endpoint_t endpoint
)
{
    const struct micros_bootstrap_control_state *state =
        micros_bootstrap_runtime_state();

    if (
        state != NULL
        && (
            state->phase == MICROS_BOOTSTRAP_PHASE_PREPARING
            || state->phase == MICROS_BOOTSTRAP_PHASE_RUNNING
            || state->phase == MICROS_BOOTSTRAP_PHASE_SEALED
        )
    ) {
        micros_bootstrap_runtime_fail(reason, service_id, endpoint, 0U);
    }
    panic_bootstrap_syscall(hart, frame, "bootstrap-invariant");
}

enum micros_syscall_return bootstrap_syscall_return_result(
    struct micros_trap_frame *frame,
    enum micros_syscall_abi_result result
)
{
    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}

enum micros_syscall_abi_result bootstrap_syscall_map_bootstrap_error(
    enum micros_bootstrap_error error,
    bool endpoint_identity
)
{
    switch (error) {
    case MICROS_BOOTSTRAP_OK:
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_BOOTSTRAP_ERROR_ARGUMENT:
        return MICROS_SYSCALL_ABI_ARGUMENT;
    case MICROS_BOOTSTRAP_ERROR_IDENTITY:
        return endpoint_identity
            ? MICROS_SYSCALL_ABI_DEAD_ENDPOINT
            : MICROS_SYSCALL_ABI_ARGUMENT;
    case MICROS_BOOTSTRAP_ERROR_RANGE:
        return MICROS_SYSCALL_ABI_RANGE;
    case MICROS_BOOTSTRAP_ERROR_STATE:
        return MICROS_SYSCALL_ABI_STATE;
    default:
        return MICROS_SYSCALL_ABI_STATE;
    }
}

static enum micros_syscall_abi_result map_ipc_error(enum micros_ipc_error error)
{
    switch (error) {
    case MICROS_IPC_OK:
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_IPC_ERROR_ARGUMENT:
        return MICROS_SYSCALL_ABI_ARGUMENT;
    case MICROS_IPC_ERROR_DEAD_ENDPOINT:
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    case MICROS_IPC_ERROR_UNAUTHORIZED:
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    case MICROS_IPC_ERROR_STATE:
    case MICROS_IPC_ERROR_NOT_READY:
        return MICROS_SYSCALL_ABI_STATE;
    case MICROS_IPC_ERROR_REPLY_TOKEN:
        return MICROS_SYSCALL_ABI_REPLY_TOKEN;
    case MICROS_IPC_ERROR_ENDPOINT_CLOSING:
        return MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
    default:
        return MICROS_SYSCALL_ABI_STATE;
    }
}

static bool controller_is_authorized(
    const struct micros_bootstrap_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct micros_syscall_context *context
)
{
    const struct micros_process *process;
    const struct micros_endpoint_record *endpoint;
    const struct micros_privilege_profile *profile;

    return (
        state != NULL
        && state->phase == MICROS_BOOTSTRAP_PHASE_RUNNING
        && context->process.slot == state->controller_process.slot
        && context->process.generation == state->controller_process.generation
        && context->current.slot == state->controller_thread.slot
        && context->current.generation == state->controller_thread.generation
        && micros_process_resolve(objects, context->process, &process) == MICROS_KERNEL_OBJECT_OK
        && process->primary_endpoint == state->controller_endpoint
        && micros_endpoint_resolve_active(registry, objects, state->controller_endpoint, &endpoint)
            == MICROS_ENDPOINT_OK
        && endpoint->owner.slot == context->process.slot
        && endpoint->owner.generation == context->process.generation
        && micros_privilege_profile_resolve(
            registry, (uint8_t)process->privilege_profile, &profile
        ) == MICROS_ENDPOINT_OK
        && (profile->kernel_operations & MICROS_KERNEL_OPERATION_BOOTSTRAP_CONTROL) != 0U
    );
}

bool bootstrap_syscall_role_gate_ready(
    const struct micros_bootstrap_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t service_id,
    bool release
)
{
    const struct micros_bootstrap_binding *binding =
        micros_bootstrap_control_find_binding(state, service_id);
    const struct micros_bootstrap_manifest_entry *entry;

    if (binding == NULL) {
        return true;
    }
    entry = &state->manifest.entries[binding->manifest_index];
    if ((entry->role_flags & MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER) != 0U) {
        const struct micros_tty_handoff_runtime_state *tty =
            micros_tty_handoff_runtime_state();

        return (
            !release
            && tty != NULL
            && tty->service_id == service_id
            && micros_tty_handoff_runtime_role_ready(registry, objects)
            && micros_user_address_space_inspect_bootstrap_tty_uart(
                tty->process, tty->root_physical_address, true
            ) == MICROS_USER_ADDRESS_SPACE_OK
            && uart_console_handoff_is_active()
            && micros_plic_validate(MICROS_PLIC_ENABLED)
            && riscv_external_interrupt_is_enabled()
        );
    }
    if (!release && (entry->role_flags & MICROS_BOOTSTRAP_ROLE_VM) != 0U) {
        return micros_vm_handoff_runtime_role_ready(
            state, registry, objects, service_id, binding->process, binding->endpoint
        );
    }
    return true;
}

bool bootstrap_syscall_root_is_owned(
    const struct micros_bootstrap_binding *binding
)
{
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_frame_owner owner;

    return binding != NULL && ownership != NULL
        && micros_frame_ownership_lookup(ownership, binding->root, &owner) == MICROS_FRAME_OWNERSHIP_OK
        && owner.kind == MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE
        && owner.slot == binding->process.slot
        && owner.generation == binding->process.generation;
}

/* ---- ACCEPT_READY handler ---- */

static enum micros_bootstrap_error prepare_ready_plan(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_bootstrap_control_request *request,
    const struct micros_bootstrap_control_state *state,
    const struct micros_endpoint_registry *registry,
    uint64_t now,
    struct micros_bootstrap_ready_plan *plan,
    struct micros_tty_handoff *tty_ready,
    bool *tty_ready_active
)
{
    const struct micros_bootstrap_binding *binding =
        micros_bootstrap_control_find_binding(state, request->service_id);
    const struct micros_bootstrap_manifest_entry *entry =
        binding == NULL ? NULL : &state->manifest.entries[binding->manifest_index];
    enum micros_bootstrap_error error;
    bool gate_ready = bootstrap_syscall_role_gate_ready(
        state, registry, context->objects, request->service_id, false
    );

    if (
        entry != NULL
        && (entry->role_flags & MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER) != 0U
        && gate_ready
    ) {
        if (micros_tty_handoff_runtime_prepare_ready(now, tty_ready) != MICROS_TTY_HANDOFF_OK) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_READY_ROLE_GATE,
                request->service_id, request->endpoint
            );
        }
        *tty_ready_active = true;
    }
    error = micros_bootstrap_control_prepare_ready(
        state, registry, context->objects, request->service_id,
        request->endpoint, now, gate_ready, plan
    );
    if (error == MICROS_BOOTSTRAP_ERROR_ROLE) {
        if (binding == NULL) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
                request->service_id, request->endpoint
            );
        }
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_READY_ROLE_GATE,
            binding->service_id, binding->endpoint
        );
    }
    if (error != MICROS_BOOTSTRAP_OK) {
        if (
            error != MICROS_BOOTSTRAP_ERROR_ARGUMENT
            && error != MICROS_BOOTSTRAP_ERROR_IDENTITY
            && error != MICROS_BOOTSTRAP_ERROR_RANGE
            && error != MICROS_BOOTSTRAP_ERROR_STATE
        ) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
                request->service_id, request->endpoint
            );
        }
    }
    return error;
}

static enum micros_ipc_error reply_ready_with_guard(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_bootstrap_control_request *request,
    struct micros_endpoint_registry *registry,
    const struct micros_bootstrap_ready_plan *plan,
    struct micros_scheduler_current_ipc_guard *guard
)
{
    enum micros_ipc_error ipc_error;

    if (
        micros_user_execution_store_context(
            context->current, (const struct micros_user_context *)frame
        ) != MICROS_USER_EXECUTION_OK
        || micros_scheduler_begin_current_ipc(
            context->objects, context->hart, guard
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            request->service_id, request->endpoint
        );
    }
    ipc_error = micros_ipc_reply_expected_caller(
        registry, context->objects, context->current,
        request->reply_token, request->endpoint, &plan->acknowledgment
    );
    if (ipc_error != MICROS_IPC_OK) {
        if (micros_scheduler_rollback_current_ipc(context->objects, guard)
            != MICROS_KERNEL_OBJECT_OK) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
                request->service_id, request->endpoint
            );
        }
    }
    return ipc_error;
}

static enum micros_syscall_return handle_accept_ready(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_bootstrap_control_request *request,
    struct micros_bootstrap_control_state *state,
    struct micros_endpoint_registry *registry
)
{
    struct micros_bootstrap_ready_plan plan;
    struct micros_tty_handoff tty_ready;
    struct micros_scheduler_current_ipc_guard guard;
    const struct micros_thread *thread;
    enum micros_bootstrap_error error;
    enum micros_ipc_error ipc_error;
    bool tty_ready_active = false;
    uint64_t now = riscv_read_time();

    (void)micros_runtime_memset(&guard, 0, sizeof(guard));
    micros_bootstrap_runtime_check_deadline(now);
    error = prepare_ready_plan(
        hart, frame, context, request, state, registry,
        now, &plan, &tty_ready, &tty_ready_active
    );
    if (error != MICROS_BOOTSTRAP_OK) {
        return bootstrap_syscall_return_result(
            frame, bootstrap_syscall_map_bootstrap_error(error, true)
        );
    }
    ipc_error = reply_ready_with_guard(
        hart, frame, context, request, registry, &plan, &guard
    );
    if (ipc_error != MICROS_IPC_OK) {
        return bootstrap_syscall_return_result(frame, map_ipc_error(ipc_error));
    }
    micros_bootstrap_control_commit_ready_prevalidated(state, &plan);
    if (tty_ready_active) {
        micros_tty_handoff_runtime_commit_ready_prevalidated(&tty_ready);
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
        micros_tty_service_test_record_ready(
            tty_ready.route_phase == MICROS_TTY_ROUTE_IN_SERVICE
        );
#endif
    }
    if (
        micros_thread_resolve(context->objects, context->current, &thread)
            != MICROS_KERNEL_OBJECT_OK
        || thread->runtime_flags != 0U
        || thread->ipc_delivery_pending
        || micros_ipc_stage_no_message_completion(
            registry, context->objects, context->current, MICROS_IPC_OK
        ) != MICROS_IPC_OK
        || micros_scheduler_commit_current_ipc(context->objects, &guard)
            != MICROS_KERNEL_OBJECT_OK
    ) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            request->service_id, request->endpoint
        );
    }
    return MICROS_SYSCALL_RETURN_CAPTURED;
}

/* ---- COMPLETE handler ---- */

static enum micros_syscall_return handle_complete(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct micros_bootstrap_control_state *state,
    struct micros_endpoint_registry *registry,
    const struct micros_grant_registry *grants
)
{
    struct micros_bootstrap_complete_plan plan;
    struct micros_scheduler_current_ipc_guard guard;
    const struct micros_bootstrap_binding *controller;
    enum micros_bootstrap_error error;

    (void)micros_runtime_memset(&guard, 0, sizeof(guard));
    error = micros_bootstrap_control_prepare_complete(
        state, registry, context->objects, grants, &plan
    );
    if (error != MICROS_BOOTSTRAP_OK) {
        if (error != MICROS_BOOTSTRAP_ERROR_STATE) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_COMPLETION, 0U, MICROS_ENDPOINT_NONE
            );
        }
        return bootstrap_syscall_return_result(
            frame, bootstrap_syscall_map_bootstrap_error(error, false)
        );
    }
    for (size_t index = 0U; index < state->entry_count; ++index) {
        struct micros_bootstrap_service_selection service;

        if (micros_bootstrap_control_select_service(
            state, registry, context->objects, state->manifest.entries[index].service_id, &service
        ) != MICROS_BOOTSTRAP_OK || !bootstrap_syscall_root_is_owned(service.binding)) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
            );
        }
        if (
            (service.manifest->role_flags
             & (MICROS_BOOTSTRAP_ROLE_VM | MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER)) != 0U
            && !bootstrap_syscall_role_gate_ready(
                state, registry, context->objects, service.binding->service_id, false
            )
        ) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_COMPLETION,
                service.binding->service_id, service.binding->endpoint
            );
        }
    }
    if (micros_scheduler_preflight_current_ipc(context->objects, context->hart)
        != MICROS_KERNEL_OBJECT_OK) {
        return bootstrap_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    controller = &state->bindings[plan.controller_binding_index];
    {
        const struct micros_grant_ext_registry *ext_grants =
            micros_grant_ext_runtime_registry();

        if (ext_grants != NULL
            && controller->process.slot < MICROS_PROCESS_CAPACITY
            && ext_grants->endpoint_slots[controller->process.slot] != 0U) {
            return bootstrap_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
        }
    }
    if (micros_scheduler_begin_current_ipc(context->objects, context->hart, &guard)
        != MICROS_KERNEL_OBJECT_OK) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_COMPLETION, 0U, MICROS_ENDPOINT_NONE
        );
    }
    if (micros_thread_scheduler_remove(context->objects, controller->thread)
        != MICROS_KERNEL_OBJECT_OK) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_COMPLETION, 0U, MICROS_ENDPOINT_NONE
        );
    }
    micros_endpoint_commit_source_only_prevalidated(registry, controller->endpoint);
    micros_bootstrap_control_commit_complete_prevalidated(
        state, registry, context->objects, &plan
    );
    context->objects->max_threads_per_process = MICROS_PROCESS_MAX_THREADS;
    return MICROS_SYSCALL_RETURN_CAPTURED;
}

/* ---- FAIL handler ---- */

static enum micros_bootstrap_diagnostic_reason map_failure_reason(
    enum micros_bootstrap_failure_reason reason
)
{
    switch (reason) {
    case MICROS_BOOTSTRAP_FAILURE_READY_MALFORMED:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_READY_MALFORMED;
    case MICROS_BOOTSTRAP_FAILURE_READY_FOREIGN:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_READY_FOREIGN;
    case MICROS_BOOTSTRAP_FAILURE_READY_EARLY:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_READY_EARLY;
    case MICROS_BOOTSTRAP_FAILURE_READY_DUPLICATE:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_READY_DUPLICATE;
    case MICROS_BOOTSTRAP_FAILURE_RELEASE_ORDER:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_RELEASE_ORDER;
    case MICROS_BOOTSTRAP_FAILURE_RELEASE_TRANSITION:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_RELEASE_TRANSITION;
    case MICROS_BOOTSTRAP_FAILURE_AUTHORITY:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY;
    case MICROS_BOOTSTRAP_FAILURE_COMPLETION:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_COMPLETION;
    case MICROS_BOOTSTRAP_FAILURE_READY_ROLE_GATE:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_READY_ROLE_GATE;
    case MICROS_BOOTSTRAP_FAILURE_CONSOLE_PROTOCOL:
        return MICROS_BOOTSTRAP_DIAGNOSTIC_CONSOLE_PROTOCOL;
    }
    return MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY;
}

static uint64_t failure_detail(
    const struct micros_bootstrap_control_state *state,
    const struct micros_bootstrap_control_request *request
)
{
    if (request->failure_reason == MICROS_BOOTSTRAP_FAILURE_READY_MALFORMED) {
        return request->failure_detail;
    }
    if (
        request->failure_reason == MICROS_BOOTSTRAP_FAILURE_RELEASE_ORDER
        && state->transitions.next_order_index < state->transitions.entry_count
    ) {
        return state->transitions.ordered_service_ids[state->transitions.next_order_index];
    }
    return 0U;
}

static enum micros_bootstrap_error validate_failure_request(
    const struct micros_bootstrap_control_state *state,
    const struct micros_bootstrap_control_request *request
)
{
    const struct micros_bootstrap_binding *binding =
        micros_bootstrap_control_find_binding(state, request->service_id);

    if (micros_bootstrap_control_validate_failure_detail(request) != MICROS_SYSCALL_ABI_OK) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    switch (request->failure_reason) {
    case MICROS_BOOTSTRAP_FAILURE_READY_FOREIGN:
        if (binding == NULL) {
            return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
        }
        return (
            state->transitions.starting_service_id != 0U
            && request->service_id == state->transitions.starting_service_id
            && request->endpoint != MICROS_ENDPOINT_NONE
            && request->endpoint != MICROS_ENDPOINT_ANY
        )
            ? MICROS_BOOTSTRAP_OK
            : MICROS_BOOTSTRAP_ERROR_STATE;
    case MICROS_BOOTSTRAP_FAILURE_READY_EARLY:
    case MICROS_BOOTSTRAP_FAILURE_READY_DUPLICATE:
        if (binding == NULL) {
            return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
        }
        return request->endpoint == binding->endpoint
            ? MICROS_BOOTSTRAP_OK
            : MICROS_BOOTSTRAP_ERROR_STATE;
    case MICROS_BOOTSTRAP_FAILURE_READY_MALFORMED:
        if (binding == NULL) {
            return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
        }
        return (
            request->service_id == state->transitions.starting_service_id
            || request->endpoint == binding->endpoint
        )
            ? MICROS_BOOTSTRAP_OK
            : MICROS_BOOTSTRAP_ERROR_STATE;
    case MICROS_BOOTSTRAP_FAILURE_RELEASE_ORDER:
    case MICROS_BOOTSTRAP_FAILURE_RELEASE_TRANSITION:
        if (binding == NULL) {
            return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
        }
        return request->endpoint == MICROS_ENDPOINT_NONE
            ? MICROS_BOOTSTRAP_OK
            : MICROS_BOOTSTRAP_ERROR_STATE;
    case MICROS_BOOTSTRAP_FAILURE_AUTHORITY:
    case MICROS_BOOTSTRAP_FAILURE_COMPLETION:
        if (request->service_id != 0U && binding == NULL) {
            return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
        }
        return request->endpoint == MICROS_ENDPOINT_NONE
            ? MICROS_BOOTSTRAP_OK
            : MICROS_BOOTSTRAP_ERROR_STATE;
    case MICROS_BOOTSTRAP_FAILURE_READY_ROLE_GATE:
        if (binding == NULL) {
            return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
        }
        return (
            request->service_id == state->transitions.starting_service_id
            && request->endpoint == binding->endpoint
        )
            ? MICROS_BOOTSTRAP_OK
            : MICROS_BOOTSTRAP_ERROR_STATE;
    case MICROS_BOOTSTRAP_FAILURE_CONSOLE_PROTOCOL:
        return (
            state->plan.console_service_id != 0U
            && request->service_id == state->plan.console_service_id
            && request->endpoint == MICROS_ENDPOINT_NONE
        )
            ? MICROS_BOOTSTRAP_OK
            : MICROS_BOOTSTRAP_ERROR_STATE;
    }
    return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
}

static enum micros_syscall_return handle_failure(
    struct micros_trap_frame *frame,
    const struct micros_bootstrap_control_request *request,
    const struct micros_bootstrap_control_state *state
)
{
    enum micros_bootstrap_error error = validate_failure_request(state, request);

    if (error != MICROS_BOOTSTRAP_OK) {
        return bootstrap_syscall_return_result(
            frame, bootstrap_syscall_map_bootstrap_error(error, false)
        );
    }
    micros_bootstrap_runtime_fail(
        map_failure_reason(request->failure_reason),
        request->service_id,
        request->endpoint,
        failure_detail(state, request)
    );
}

/* ---- Captured ecall facade & dispatch ---- */

static void require_selected_context(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_bootstrap_binding *binding
)
{
    struct micros_user_context context;

    if (
        micros_user_execution_inspect(binding->thread, &context) != MICROS_USER_EXECUTION_OK
        || micros_user_execution_validate_context(binding->thread, &context)
            != MICROS_USER_EXECUTION_OK
    ) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
        );
    }
}

static void preflight_selected_runtime(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_bootstrap_control_request *request,
    const struct micros_bootstrap_control_state *state,
    const struct micros_endpoint_registry *registry
)
{
    struct micros_bootstrap_service_selection selected;
    enum micros_bootstrap_error error;
    bool tty_required = request->command == MICROS_BOOTSTRAP_COMMAND_COMPLETE
        && state->plan.console_service_id != 0U;

    error = micros_bootstrap_control_preflight_command(state, registry, context->objects, &selected);
    if (error != MICROS_BOOTSTRAP_OK || !bootstrap_syscall_root_is_owned(selected.binding)) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
        );
    }
    if (request->service_id != 0U) {
        error = micros_bootstrap_control_select_service(
            state, registry, context->objects, request->service_id, &selected
        );
        if (error != MICROS_BOOTSTRAP_OK && error != MICROS_BOOTSTRAP_ERROR_ARGUMENT) {
            bootstrap_syscall_fail_active_bootstrap(
                hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
            );
        }
        if (error == MICROS_BOOTSTRAP_OK) {
            if (!bootstrap_syscall_root_is_owned(selected.binding)) {
                bootstrap_syscall_fail_active_bootstrap(
                    hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
                );
            }
            if (
                request->command == MICROS_BOOTSTRAP_COMMAND_RELEASE
                || request->command == MICROS_BOOTSTRAP_COMMAND_ACCEPT_READY
            ) {
                require_selected_context(hart, frame, selected.binding);
            }
            tty_required = tty_required
                || selected.manifest->role_flags == MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER;
        }
    }
    if (tty_required && micros_tty_handoff_runtime_validate_bootstrap_binding(
        state, registry, context->objects
    ) != MICROS_TTY_HANDOFF_OK) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
        );
    }
}

static enum micros_syscall_abi_result preflight_runtime(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_bootstrap_control_request *request,
    struct micros_bootstrap_control_state **state,
    struct micros_endpoint_registry **registry,
    struct micros_grant_registry **grants
)
{
    *state = micros_bootstrap_runtime_authoritative_state();
    if (*state == NULL) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    *registry = micros_ipc_runtime_authoritative_registry();
    if (*registry == NULL) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
        );
    }
    if (!controller_is_authorized(*state, *registry, context->objects, context)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    preflight_selected_runtime(hart, frame, context, request, *state, *registry);
    *grants = micros_grant_runtime_authoritative_registry();
    if (
        *grants == NULL
        || micros_grant_preflight_context(*grants, *registry, context->objects) != MICROS_GRANT_OK
    ) {
        bootstrap_syscall_fail_active_bootstrap(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
        );
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_return dispatch_command(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_bootstrap_control_request *request,
    struct micros_bootstrap_control_state *state,
    struct micros_endpoint_registry *registry,
    const struct micros_grant_registry *grants
)
{
    switch (request->command) {
    case MICROS_BOOTSTRAP_COMMAND_CONSOLE_BEGIN:
        return bootstrap_syscall_handle_console_begin(
            hart, frame, context, request, state, registry
        );
    case MICROS_BOOTSTRAP_COMMAND_RELEASE:
        return bootstrap_syscall_handle_release(
            hart, frame, context, request, state, registry
        );
    case MICROS_BOOTSTRAP_COMMAND_ACCEPT_READY:
        return handle_accept_ready(hart, frame, context, request, state, registry);
    case MICROS_BOOTSTRAP_COMMAND_FAIL:
        return handle_failure(frame, request, state);
    case MICROS_BOOTSTRAP_COMMAND_COMPLETE:
        return handle_complete(hart, frame, context, state, registry, grants);
    }
    bootstrap_syscall_fail_active_bootstrap(
        hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, 0U, MICROS_ENDPOINT_NONE
    );
}

enum micros_syscall_return
micros_bootstrap_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct micros_bootstrap_control_request request;
    struct micros_bootstrap_control_state *state;
    struct micros_endpoint_registry *registry;
    struct micros_grant_registry *grants;
    enum micros_syscall_abi_result result;

    if (
        hart == NULL
        || frame == NULL
        || context == NULL
        || arguments == NULL
        || context->objects == NULL
    ) {
        panic_bootstrap_syscall(hart, frame, "bootstrap-syscall-argument");
    }
    result = micros_bootstrap_control_decode(arguments, &request);
    if (result != MICROS_SYSCALL_ABI_OK) {
        return bootstrap_syscall_return_result(frame, result);
    }
    result = preflight_runtime(
        hart, frame, context, &request, &state, &registry, &grants
    );
    if (result != MICROS_SYSCALL_ABI_OK) {
        return bootstrap_syscall_return_result(frame, result);
    }
    return dispatch_command(hart, frame, context, &request, state, registry, grants);
}
