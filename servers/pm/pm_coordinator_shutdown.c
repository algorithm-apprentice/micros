#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

#include "micros/signal.h"
#include "micros/vfs.h"

static bool shutdown_has_other_running(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle caller
)
{
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (rec->state != MICROS_PM_PROCESS_RUNNING || rec->reaper) {
            continue;
        }
        if (pm_common_handles_equal(pm_common_record_handle(i, rec), caller)) {
            continue;
        }
        return true;
    }
    return false;
}

static enum micros_pm_coordinator_error shutdown_quiesce_and_reset(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    uint64_t zero_args[5];
    struct micros_pm_coordinator_control_result vfs_res;

    pm_common_zero_bytes(zero_args, sizeof(zero_args));

    if (coordinator->shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_COMPLETED) {
        return MICROS_PM_COORDINATOR_OK;
    }
    coordinator->shutdown_phase = MICROS_PM_SHUTDOWN_PHASE_COMPLETED;
    coordinator->shutdown_deadline_ns = 0;

    /* Quiesce VFS (drains TTY and cleanly unmounts MFS -> BLK_FLUSH).
     * Per ADR-0184 failure policy: once teardown is committed, a VFS quiesce error
     * is noted but must not leave the machine stranded with zero user processes. */
    if (backend->call != NULL) {
        (void)pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_QUIESCE, zero_args, &vfs_res
        );
    }
    if (backend->system_shutdown != NULL) {
        if (
            backend->system_shutdown(backend_context, coordinator->shutdown_action)
                != MICROS_SYSCALL_ABI_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error shutdown_force_kill_and_finish(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_handle caller = coordinator->shutdown_caller;

    /* Prevent reentrant exit notifications from triggering reset mid-sweep. */
    coordinator->shutdown_phase = MICROS_PM_SHUTDOWN_PHASE_KILLING;
    coordinator->shutdown_deadline_ns = 0;

    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        struct micros_pm_process_record *rec = &table->records[i];
        struct micros_pm_process_ext *ext = &table->ext[i];
        struct micros_pm_process_handle target;
        bool was_fault;
        bool died = false;
        enum micros_pm_coordinator_error err;

        if (rec->state != MICROS_PM_PROCESS_RUNNING || rec->reaper) {
            continue;
        }
        target = pm_common_record_handle(i, rec);
        if (pm_common_handles_equal(target, caller)) {
            continue;
        }
        was_fault = (ext->trace_flags & MICROS_PM_TRACE_FLAG_FAULT_CLAIMED) != 0;
        pm_common_zero_bytes(&ext->tracer, sizeof(ext->tracer));
        ext->trace_flags = 0;
        ext->trace_stop_signal = 0;
        err = pm_coordinator_deliver_ptrace_signal(
            coordinator, backend, backend_context, target, MICROS_SIGKILL, was_fault, &died
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        (void)died;
    }
    return shutdown_quiesce_and_reset(coordinator, backend, backend_context);
}

enum micros_pm_coordinator_error pm_shutdown_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    if (coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_GRACE) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (!shutdown_has_other_running(coordinator->table, coordinator->shutdown_caller)) {
        return shutdown_quiesce_and_reset(coordinator, backend, backend_context);
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_shutdown_on_timer_tick(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t mono_ns
)
{
    if (
        coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_GRACE
        || mono_ns < coordinator->shutdown_deadline_ns
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    return shutdown_force_kill_and_finish(coordinator, backend, backend_context);
}

enum micros_pm_coordinator_error micros_pm_coordinator_shutdown_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller_handle;
    enum micros_pm_result rejection;
    enum pm_coordinator_step step;
    struct micros_pm_table *table;
    struct micros_pm_process_record *caller;
    uint32_t action;
    uint32_t flags;
    uint32_t grace_ms;
    enum micros_pm_coordinator_error err;

    if (coordinator == NULL || backend == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_SHUTDOWN, message, &request, &caller_handle, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SHUTDOWN, message->reply_token, rejection, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }

    table = coordinator->table;
    caller = &table->records[caller_handle.slot];
    if (caller->euid != MICROS_CRED_UID_ROOT) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SHUTDOWN, message->reply_token, MICROS_PM_RESULT_ACCESS, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE
        || coordinator->spawn_pending
        || !pm_common_handle_is_none(table->spawning)
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SHUTDOWN, message->reply_token, MICROS_PM_RESULT_BUSY, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }

    action = request.time_arg0;
    flags = request.flags;
    grace_ms = request.signal_number;
    if (grace_ms == 0) {
        grace_ms = MICROS_PM_SHUTDOWN_GRACE_DEFAULT_MS;
    }

    coordinator->shutdown_action = (uint8_t)action;
    coordinator->shutdown_flags = (uint8_t)flags;
    coordinator->shutdown_caller = caller_handle;
    pm_service_on_shutdown(coordinator, backend, backend_context);

    if ((flags & MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE) != 0) {
        err = shutdown_force_kill_and_finish(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SHUTDOWN_PENDING, response);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* Orderly shutdown: send SIGTERM to all non-reaper, non-caller running processes. */
    {
        uint64_t now_ns = 0;

        if (backend->clock_read != NULL) {
            struct micros_pm_clock_info info;

            pm_common_zero_bytes(&info, sizeof(info));
            if (backend->clock_read(backend_context, 0, &info) != MICROS_SYSCALL_ABI_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            now_ns = info.monotonic_ns;
        }
        uint64_t grace_ns = (uint64_t)grace_ms * UINT64_C(1000000);
        coordinator->shutdown_deadline_ns =
            UINT64_MAX - now_ns < grace_ns ? UINT64_MAX : now_ns + grace_ns;
        if (coordinator->shutdown_deadline_ns == 0) {
            coordinator->shutdown_deadline_ns = 1;
        }
    }

    /* Hold phase = KILLING during initial SIGTERM fanout so synchronous default-SIGTERM
     * deaths do not invoke premature reset before all remaining processes receive SIGTERM! */
    coordinator->shutdown_phase = MICROS_PM_SHUTDOWN_PHASE_KILLING;
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        struct micros_pm_process_record *rec = &table->records[i];
        struct micros_pm_process_handle target;
        bool died = false;

        if (rec->state != MICROS_PM_PROCESS_RUNNING || rec->reaper) {
            continue;
        }
        target = pm_common_record_handle(i, rec);
        if (pm_common_handles_equal(target, caller_handle)) {
            continue;
        }
        err = pm_coordinator_post_signal(
            coordinator, backend, backend_context, target, MICROS_SIGTERM, false, &died
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        (void)died;
    }

    if (!shutdown_has_other_running(table, caller_handle)) {
        err = shutdown_quiesce_and_reset(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    } else {
        coordinator->shutdown_phase = MICROS_PM_SHUTDOWN_PHASE_GRACE;
        err = pm_timer_rearm_kernel(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SHUTDOWN_PENDING, response);
    return MICROS_PM_COORDINATOR_OK;
}
