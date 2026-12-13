#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

static void ptrace_write_u32_le(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)v;
    dst[1] = (uint8_t)(v >> 8);
    dst[2] = (uint8_t)(v >> 16);
    dst[3] = (uint8_t)(v >> 24);
}

static void ptrace_build_reply(
    enum micros_pm_result result,
    uint64_t word_out,
    struct micros_ipc_message *reply
)
{
    pm_common_zero_bytes(reply, sizeof(*reply));
    reply->type = MICROS_PM_MESSAGE_RESULT;
    ptrace_write_u32_le(&reply->payload[0], MICROS_PM_PROTOCOL_VERSION);
    ptrace_write_u32_le(&reply->payload[4], MICROS_PM_MESSAGE_PTRACE);
    ptrace_write_u32_le(&reply->payload[8], (uint32_t)(int32_t)result);
    ptrace_write_u32_le(&reply->payload[12], 0);
    pm_common_write_u64_le(&reply->payload[16], word_out);
}

static bool ptrace_reply_failure_expected(micros_runtime_result_t status)
{
    return status == MICROS_SYSCALL_ABI_REPLY_TOKEN
        || status == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || status == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
}

static bool ptrace_grant_failure_expected(micros_runtime_result_t status)
{
    return status == MICROS_SYSCALL_ABI_ARGUMENT
        || status == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || status == MICROS_SYSCALL_ABI_UNAUTHORIZED
        || status == MICROS_SYSCALL_ABI_MEMORY_FAULT
        || status == MICROS_SYSCALL_ABI_STALE_GRANT
        || status == MICROS_SYSCALL_ABI_RANGE;
}

static bool ptrace_find_running_by_pid(
    const struct micros_pm_table *table,
    uint64_t pid,
    struct micros_pm_process_handle *handle_out
)
{
    if (pid == 0) {
        return false;
    }
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (rec->state == MICROS_PM_PROCESS_RUNNING && rec->pid == pid) {
            *handle_out = pm_common_record_handle(i, rec);
            return true;
        }
    }
    return false;
}

bool pm_ptrace_is_traced(const struct micros_pm_table *table, uint16_t slot)
{
    return table != NULL && slot < MICROS_PM_PROCESS_CAPACITY
        && !pm_common_handle_is_none(table->ext[slot].tracer);
}

bool pm_ptrace_tracer_is_root(const struct micros_pm_table *table, uint16_t slot)
{
    struct micros_pm_process_handle tracer;

    if (!pm_ptrace_is_traced(table, slot)) {
        return false;
    }
    tracer = table->ext[slot].tracer;
    return tracer.slot < MICROS_PM_PROCESS_CAPACITY
        && table->records[tracer.slot].state == MICROS_PM_PROCESS_RUNNING
        && table->records[tracer.slot].generation == tracer.generation
        && table->records[tracer.slot].euid == MICROS_CRED_UID_ROOT;
}

static bool ptrace_has_cycle(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle tracer,
    struct micros_pm_process_handle target
)
{
    struct micros_pm_process_handle cur = tracer;

    for (size_t hops = 0; hops < MICROS_PM_PROCESS_CAPACITY; ++hops) {
        if (pm_common_handle_is_none(cur)) {
            return false;
        }
        if (pm_common_handles_equal(cur, target)) {
            return true;
        }
        if (cur.slot >= MICROS_PM_PROCESS_CAPACITY) {
            return true;
        }
        cur = table->ext[cur.slot].tracer;
    }
    return true;
}

static bool ptrace_creds_allow(
    const struct micros_pm_process_record *caller,
    const struct micros_pm_process_record *target
)
{
    if (caller->euid == MICROS_CRED_UID_ROOT) {
        return true;
    }
    return caller->euid == target->ruid
        && caller->euid == target->euid
        && caller->euid == target->suid
        && caller->egid == target->rgid
        && caller->egid == target->egid
        && caller->egid == target->sgid;
}

static enum micros_pm_coordinator_error ptrace_stop_internal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    bool fault_claimed,
    bool target_is_pm_caller,
    bool is_syscall_stop,
    uint64_t event_msg
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *target = &table->records[target_handle.slot];
    struct micros_pm_process_ext *ext = &table->ext[target_handle.slot];
    struct micros_pm_process_handle tracer_handle = ext->tracer;
    struct micros_pm_wait_outcome outcome;

    if (pm_common_handle_is_none(tracer_handle)) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (!fault_claimed && (target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0) {
        if (backend->signal_stop == NULL) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (
            backend->signal_stop(backend_context, target->endpoint, true)
                != MICROS_SYSCALL_ABI_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (!target_is_pm_caller) {
            uint64_t arguments[5] = {MICROS_VFS_INTERRUPT_CONSOLE_ONLY, target->endpoint, 0, 0, 0};
            struct micros_pm_coordinator_control_result vfs_res;

            if (
                pm_coordinator_vfs_exchange(
                    coordinator, backend, backend_context,
                    MICROS_VFS_CONTROL_INTERRUPT_PROCESS, arguments, &vfs_res
                ) != MICROS_PM_COORDINATOR_OK
                || (vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
                    && vfs_res.result != MICROS_VFS_CONTROL_RESULT_STATE)
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
    }
    ext->trace_flags &= (uint8_t)~MICROS_PM_TRACE_FLAG_SYSCALL_STOP;
    ext->trace_flags |= (uint8_t)(
        MICROS_PM_TRACE_FLAG_STOPPED
        | MICROS_PM_TRACE_FLAG_STOP_UNREPORTED
        | (fault_claimed ? MICROS_PM_TRACE_FLAG_FAULT_CLAIMED : 0U)
        | (is_syscall_stop ? MICROS_PM_TRACE_FLAG_SYSCALL_STOP : 0U)
    );
    ext->trace_stop_signal = (uint8_t)signo;
    ext->trace_event_msg = event_msg;

    if (pm_wait_notify_tracer_stop(table, target_handle, (int32_t)signo, &outcome)) {
        struct micros_ipc_message reply;
        micros_runtime_result_t status;

        if (
            micros_pm_build_result(
                MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_OK,
                outcome.child_pid, outcome.exit_kind, outcome.exit_code, &reply
            ) != MICROS_PM_MODEL_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        pm_coordinator_attach_waitid_info(&outcome, &reply);
        status = backend->reply(backend_context, outcome.reply_token, &reply);
        if (status != MICROS_SYSCALL_ABI_OK && !ptrace_reply_failure_expected(status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (
        tracer_handle.slot < MICROS_PM_PROCESS_CAPACITY
        && table->records[tracer_handle.slot].state == MICROS_PM_PROCESS_RUNNING
        && table->records[tracer_handle.slot].generation == tracer_handle.generation
        && (table->records[tracer_handle.slot].signals.flags & MICROS_PM_SIGNAL_FLAG_NOCLDSTOP) == 0
    ) {
        bool ignored_died = false;

        return pm_coordinator_post_signal(
            coordinator, backend, backend_context, tracer_handle,
            MICROS_SIGCHLD, false, &ignored_died
        );
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_ptrace_stop_and_notify(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    bool fault_claimed,
    bool target_is_pm_caller
)
{
    return ptrace_stop_internal(
        coordinator, backend, backend_context, target_handle,
        signo, fault_claimed, target_is_pm_caller, false, MICROS_PM_PTRACE_EVENT_NONE
    );
}

enum micros_pm_coordinator_error pm_ptrace_stop_syscall(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint64_t event_msg
)
{
    const struct micros_pm_process_ext *ext = &coordinator->table->ext[target_handle.slot];
    uint32_t signo = MICROS_SIGTRAP
        | (((ext->trace_flags & MICROS_PM_TRACE_FLAG_SYSGOOD) != 0U) ? 0x80U : 0U);

    return ptrace_stop_internal(
        coordinator, backend, backend_context, target_handle,
        signo, true, false, true, event_msg
    );
}

static enum micros_pm_coordinator_error ptrace_wake_orphaned_tracer_wait(
    struct micros_pm_table *table,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle tracer_handle
)
{
    struct micros_pm_process_record *tracer;

    if (pm_common_handle_is_none(tracer_handle)
        || tracer_handle.slot >= MICROS_PM_PROCESS_CAPACITY) {
        return MICROS_PM_COORDINATOR_OK;
    }
    tracer = &table->records[tracer_handle.slot];
    if (
        tracer->state != MICROS_PM_PROCESS_RUNNING
        || tracer->generation != tracer_handle.generation
        || !tracer->wait.active
        || tracer->wait.result_ready
        || pm_common_has_matching_child(
            table, tracer_handle, tracer->wait.selector, tracer->wait.flags
        )
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    {
        uint64_t token = tracer->wait.reply_token;
        struct micros_ipc_message reply;
        micros_runtime_result_t status;

        pm_common_clear_wait(&tracer->wait);
        table->ext[tracer_handle.slot].wait_rusage_grant = 0;
        if (
            micros_pm_build_result(
                MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_NO_CHILD,
                0, MICROS_PM_EXIT_NONE, 0, &reply
            ) != MICROS_PM_MODEL_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        status = backend->reply(backend_context, token, &reply);
        if (status != MICROS_SYSCALL_ABI_OK && !ptrace_reply_failure_expected(status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_ptrace_on_tracer_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle exiting_tracer
)
{
    struct micros_pm_table *table = coordinator->table;

    if (exiting_tracer.slot >= MICROS_PM_PROCESS_CAPACITY) {
        return MICROS_PM_COORDINATOR_OK;
    }
    coordinator->ptrace_exit_pending_mask |= (UINT64_C(1) << exiting_tracer.slot);
    if (coordinator->ptrace_exit_active) {
        /* Re-entrant call from killing a fault-stopped tracee that was itself a tracer:
         * outer iterative loop drains the worklist with O(1) PM stack depth. */
        return MICROS_PM_COORDINATOR_OK;
    }
    coordinator->ptrace_exit_active = true;
    while (coordinator->ptrace_exit_pending_mask != 0) {
        uint16_t slot = 0;
        struct micros_pm_process_handle cur_tracer;

        while (
            slot < MICROS_PM_PROCESS_CAPACITY
            && (coordinator->ptrace_exit_pending_mask & (UINT64_C(1) << slot)) == 0
        ) {
            ++slot;
        }
        coordinator->ptrace_exit_pending_mask &= ~(UINT64_C(1) << slot);
        cur_tracer = pm_common_record_handle(slot, &table->records[slot]);

        for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            struct micros_pm_process_record *rec = &table->records[i];
            struct micros_pm_process_ext *ext = &table->ext[i];

            if (rec->state != MICROS_PM_PROCESS_RUNNING
                || !pm_common_handles_equal(ext->tracer, cur_tracer)) {
                continue;
            }
            bool was_stopped = (ext->trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) != 0;
            bool was_fault = (ext->trace_flags & MICROS_PM_TRACE_FLAG_FAULT_CLAIMED) != 0;
            bool was_syscall_stop = (ext->trace_flags & MICROS_PM_TRACE_FLAG_SYSCALL_STOP) != 0;
            bool was_syscall = (ext->trace_flags & MICROS_PM_TRACE_FLAG_SYSCALL) != 0;
            uint8_t sig = ext->trace_stop_signal;
            struct micros_pm_process_handle tracee = pm_common_record_handle(i, rec);

            pm_common_zero_bytes(&ext->tracer, sizeof(ext->tracer));
            ext->trace_flags = 0;
            ext->trace_stop_signal = 0;
            ext->trace_event_msg = 0;
            if ((was_syscall || was_syscall_stop) && backend->trace_syscall != NULL) {
                if (
                    backend->trace_syscall(backend_context, rec->endpoint, false)
                        != MICROS_SYSCALL_ABI_OK
                ) {
                    coordinator->ptrace_exit_pending_mask = 0;
                    coordinator->ptrace_exit_active = false;
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            }
            if (was_stopped) {
                if (was_syscall_stop) {
                    bool died = false;
                    enum micros_pm_coordinator_error err;

                    if (
                        backend->trace_resume == NULL
                        || backend->trace_resume(backend_context, rec->endpoint)
                            != MICROS_SYSCALL_ABI_OK
                    ) {
                        coordinator->ptrace_exit_pending_mask = 0;
                        coordinator->ptrace_exit_active = false;
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    err = pm_coordinator_deliver_pending_signals(
                        coordinator, backend, backend_context, tracee, false, &died
                    );
                    if (err != MICROS_PM_COORDINATOR_OK) {
                        coordinator->ptrace_exit_pending_mask = 0;
                        coordinator->ptrace_exit_active = false;
                        return err;
                    }
                    (void)died;
                } else if (was_fault) {
                    bool deferred = false;
                    enum micros_pm_coordinator_error err = pm_coordinator_kill_process(
                        coordinator, backend, backend_context, tracee,
                        sig != 0 ? (uint32_t)sig : MICROS_SIGTRAP, &deferred
                    );
                    if (err != MICROS_PM_COORDINATOR_OK) {
                        coordinator->ptrace_exit_pending_mask = 0;
                        coordinator->ptrace_exit_active = false;
                        return err;
                    }
                    if (deferred) {
                        rec->signals.deferred_kill_signal =
                            sig != 0 ? sig : (uint8_t)MICROS_SIGTRAP;
                    }
                } else if ((rec->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0) {
                    bool died = false;
                    enum micros_pm_coordinator_error err;

                    if (backend->signal_stop == NULL
                        || backend->signal_stop(backend_context, rec->endpoint, false)
                            != MICROS_SYSCALL_ABI_OK) {
                        coordinator->ptrace_exit_pending_mask = 0;
                        coordinator->ptrace_exit_active = false;
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    err = pm_coordinator_deliver_pending_signals(
                        coordinator, backend, backend_context, tracee, false, &died
                    );
                    if (err != MICROS_PM_COORDINATOR_OK) {
                        coordinator->ptrace_exit_pending_mask = 0;
                        coordinator->ptrace_exit_active = false;
                        return err;
                    }
                    (void)died;
                }
            }
        }
    }
    coordinator->ptrace_exit_active = false;
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_ptrace_on_tracee_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle exiting_tracee,
    struct micros_pm_process_handle former_tracer
)
{
    (void)exiting_tracee;
    return ptrace_wake_orphaned_tracer_wait(
        coordinator->table, backend, backend_context, former_tracer
    );
}

static enum micros_pm_coordinator_error ptrace_resume_tracee(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t resume_sig,
    bool detach,
    bool enable_syscall
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *target = &table->records[target_handle.slot];
    struct micros_pm_process_ext *ext = &table->ext[target_handle.slot];
    bool was_fault = (ext->trace_flags & MICROS_PM_TRACE_FLAG_FAULT_CLAIMED) != 0;
    bool was_syscall = (ext->trace_flags & (MICROS_PM_TRACE_FLAG_SYSCALL | MICROS_PM_TRACE_FLAG_SYSCALL_STOP)) != 0;
    uint8_t keep_opts = detach ? 0U : (uint8_t)(ext->trace_flags & MICROS_PM_TRACE_FLAG_SYSGOOD);
    bool died = false;

    if (backend->trace_syscall != NULL && (enable_syscall || was_syscall)) {
        if (
            backend->trace_syscall(backend_context, target->endpoint, enable_syscall)
                != MICROS_SYSCALL_ABI_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (detach) {
        pm_common_zero_bytes(&ext->tracer, sizeof(ext->tracer));
    }
    ext->trace_flags = (uint8_t)(keep_opts | (enable_syscall ? MICROS_PM_TRACE_FLAG_SYSCALL : 0U));
    ext->trace_stop_signal = 0;
    ext->trace_event_msg = 0;

    if (was_fault) {
        if (resume_sig != 0) {
            return pm_coordinator_deliver_ptrace_signal(
                coordinator, backend, backend_context, target_handle,
                resume_sig, true, &died
            );
        }
        if (backend->trace_resume == NULL
            || backend->trace_resume(backend_context, target->endpoint)
                != MICROS_SYSCALL_ABI_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        return pm_coordinator_deliver_pending_signals(
            coordinator, backend, backend_context, target_handle, false, &died
        );
    }

    /* Non-fault signal-stopped tracee: lift kernel stop unless job-control stopped. */
    if ((target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0) {
        if (backend->signal_stop == NULL
            || backend->signal_stop(backend_context, target->endpoint, false)
                != MICROS_SYSCALL_ABI_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (resume_sig != 0) {
        return pm_coordinator_deliver_ptrace_signal(
            coordinator, backend, backend_context, target_handle,
            resume_sig, false, &died
        );
    }
    return pm_coordinator_deliver_pending_signals(
        coordinator, backend, backend_context, target_handle, false, &died
    );
}

enum micros_pm_coordinator_error micros_pm_coordinator_ptrace_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller_handle;
    struct micros_pm_process_handle target_handle;
    enum micros_pm_result rejection;
    enum pm_coordinator_step step;
    struct micros_pm_table *table;
    struct micros_pm_process_record *caller;
    struct micros_pm_process_record *target;
    struct micros_pm_process_ext *target_ext;

    if (coordinator == NULL || backend == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_PTRACE, message, &request, &caller_handle, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = message->reply_token;
    if (step == PM_COORDINATOR_REJECTED) {
        ptrace_build_reply(rejection, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    table = coordinator->table;
    caller = &table->records[caller_handle.slot];

    /* 1. PTRACE_TRACEME: child binds tracer = parent. */
    if (request.flags == MICROS_PM_PTRACE_TRACEME) {
        struct micros_pm_process_ext *cext = &table->ext[caller_handle.slot];

        if (
            caller->reaper
            || pm_common_handle_is_none(caller->parent)
            || !pm_common_handle_is_none(cext->tracer)
            || ptrace_has_cycle(table, caller->parent, caller_handle)
        ) {
            ptrace_build_reply(MICROS_PM_RESULT_ACCESS, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        cext->tracer = caller->parent;
        cext->trace_flags = 0;
        cext->trace_stop_signal = 0;
        cext->trace_event_msg = 0;
        ptrace_build_reply(MICROS_PM_RESULT_OK, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    if (!ptrace_find_running_by_pid(table, request.child_pid, &target_handle)) {
        ptrace_build_reply(MICROS_PM_RESULT_NOT_FOUND, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    target = &table->records[target_handle.slot];
    target_ext = &table->ext[target_handle.slot];

    /* 2. PTRACE_ATTACH */
    if (request.flags == MICROS_PM_PTRACE_ATTACH) {
        bool died = false;
        enum micros_pm_coordinator_error err;

        if (
            pm_common_handles_equal(caller_handle, target_handle)
            || target->reaper
            || !ptrace_creds_allow(caller, target)
            || ptrace_has_cycle(table, caller_handle, target_handle)
        ) {
            ptrace_build_reply(MICROS_PM_RESULT_ACCESS, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (!pm_common_handle_is_none(target_ext->tracer)) {
            ptrace_build_reply(MICROS_PM_RESULT_BUSY, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        target_ext->tracer = caller_handle;
        target_ext->trace_flags = 0;
        target_ext->trace_stop_signal = 0;
        target_ext->trace_event_msg = 0;
        if ((target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0) {
            err = pm_ptrace_stop_and_notify(
                coordinator, backend, backend_context, target_handle,
                MICROS_SIGSTOP, false, false
            );
        } else {
            err = pm_coordinator_post_signal(
                coordinator, backend, backend_context, target_handle,
                MICROS_SIGSTOP, false, &died
            );
        }
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        (void)died;
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        ptrace_build_reply(MICROS_PM_RESULT_OK, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* All remaining commands require caller == active tracer. */
    if (!pm_common_handles_equal(target_ext->tracer, caller_handle)) {
        ptrace_build_reply(MICROS_PM_RESULT_ACCESS, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* 3. PTRACE_KILL (allowed whenever caller is active tracer) */
    if (request.flags == MICROS_PM_PTRACE_KILL) {
        bool was_stopped = (target_ext->trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) != 0;
        bool was_fault = (target_ext->trace_flags & MICROS_PM_TRACE_FLAG_FAULT_CLAIMED) != 0;
        bool was_syscall = (target_ext->trace_flags & (MICROS_PM_TRACE_FLAG_SYSCALL | MICROS_PM_TRACE_FLAG_SYSCALL_STOP)) != 0;
        bool died = false;
        enum micros_pm_coordinator_error err;

        if (was_syscall && backend->trace_syscall != NULL) {
            if (
                backend->trace_syscall(backend_context, target->endpoint, false)
                    != MICROS_SYSCALL_ABI_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        target_ext->trace_flags = 0;
        target_ext->trace_stop_signal = 0;
        target_ext->trace_event_msg = 0;
        err = pm_coordinator_deliver_ptrace_signal(
            coordinator, backend, backend_context, target_handle,
            MICROS_SIGKILL, was_fault, &died
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (
            !died
            && target->signals.deferred_kill_signal != 0
            && !was_fault
            && was_stopped
            && (target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0
        ) {
            if (backend->signal_stop == NULL
                || backend->signal_stop(backend_context, target->endpoint, false)
                    != MICROS_SYSCALL_ABI_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        ptrace_build_reply(MICROS_PM_RESULT_OK, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* All remaining commands require target to be trace-stopped! */
    if ((target_ext->trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) == 0) {
        ptrace_build_reply(MICROS_PM_RESULT_STATE, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* 4. PTRACE_CONT / PTRACE_DETACH / PTRACE_SYSCALL */
    if (
        request.flags == MICROS_PM_PTRACE_CONT
        || request.flags == MICROS_PM_PTRACE_DETACH
        || request.flags == MICROS_PM_PTRACE_SYSCALL
    ) {
        bool detach = request.flags == MICROS_PM_PTRACE_DETACH;
        bool enable_syscall = request.flags == MICROS_PM_PTRACE_SYSCALL;
        enum micros_pm_coordinator_error err = ptrace_resume_tracee(
            coordinator, backend, backend_context, target_handle,
            (uint32_t)request.time_val1, detach, enable_syscall
        );

        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        err = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        ptrace_build_reply(MICROS_PM_RESULT_OK, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* 4b. PTRACE_SETOPTIONS / PTRACE_GETEVENTMSG */
    if (request.flags == MICROS_PM_PTRACE_SETOPTIONS) {
        if ((request.time_val1 & ~MICROS_PM_PTRACE_O_DEFINED_MASK) != 0U) {
            ptrace_build_reply(MICROS_PM_RESULT_MALFORMED, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if ((request.time_val1 & MICROS_PM_PTRACE_O_TRACESYSGOOD) != 0U) {
            target_ext->trace_flags |= MICROS_PM_TRACE_FLAG_SYSGOOD;
        } else {
            target_ext->trace_flags &= (uint8_t)~MICROS_PM_TRACE_FLAG_SYSGOOD;
        }
        ptrace_build_reply(MICROS_PM_RESULT_OK, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    if (request.flags == MICROS_PM_PTRACE_GETEVENTMSG) {
        ptrace_build_reply(MICROS_PM_RESULT_OK, target_ext->trace_event_msg, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* 5. PTRACE_PEEKDATA / PEEKTEXT / POKEDATA / POKETEXT */
    if (
        request.flags == MICROS_PM_PTRACE_PEEKDATA
        || request.flags == MICROS_PM_PTRACE_PEEKTEXT
        || request.flags == MICROS_PM_PTRACE_POKEDATA
        || request.flags == MICROS_PM_PTRACE_POKETEXT
    ) {
        uint32_t mode = MICROS_PM_TRACE_MEM_READ;
        bool write = false;
        uint64_t word = 0;
        micros_runtime_result_t status;

        if (request.flags == MICROS_PM_PTRACE_POKEDATA) {
            mode = MICROS_PM_TRACE_MEM_WRITE_DATA;
            write = true;
            word = request.time_val1;
        } else if (request.flags == MICROS_PM_PTRACE_POKETEXT) {
            mode = MICROS_PM_TRACE_MEM_WRITE_TEXT;
            write = true;
            word = request.time_val1;
        }
        if (backend->trace_mem == NULL) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        status = backend->trace_mem(
            backend_context, target->endpoint, mode, request.time_val0,
            &word, (uint32_t)sizeof(word)
        );
        if (status == MICROS_SYSCALL_ABI_OK) {
            ptrace_build_reply(MICROS_PM_RESULT_OK, write ? 0 : word, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (
            status == MICROS_SYSCALL_ABI_MEMORY_FAULT
            || status == MICROS_SYSCALL_ABI_ARGUMENT
            || status == MICROS_SYSCALL_ABI_STATE
        ) {
            ptrace_build_reply(MICROS_PM_RESULT_IO, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    /* 6. PTRACE_GETREGS / PTRACE_SETREGS */
    {
        bool write = request.flags == MICROS_PM_PTRACE_SETREGS;
        struct micros_user_context regs;
        micros_runtime_result_t status;

        if (backend->trace_regs == NULL) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        pm_common_zero_bytes(&regs, sizeof(regs));
        if (write) {
            if (backend->grant_copy_from == NULL) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            status = backend->grant_copy_from(
                backend_context, caller->endpoint, request.grant, 0,
                (uintptr_t)&regs, sizeof(regs)
            );
            if (status != MICROS_SYSCALL_ABI_OK) {
                if (!ptrace_grant_failure_expected(status)) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                ptrace_build_reply(MICROS_PM_RESULT_GRANT, 0, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            status = backend->trace_regs(backend_context, target->endpoint, true, &regs);
            if (status == MICROS_SYSCALL_ABI_ARGUMENT || status == MICROS_SYSCALL_ABI_STATE) {
                ptrace_build_reply(MICROS_PM_RESULT_MALFORMED, 0, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (status != MICROS_SYSCALL_ABI_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            ptrace_build_reply(MICROS_PM_RESULT_OK, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }

        if (backend->grant_copy_to == NULL) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        status = backend->trace_regs(backend_context, target->endpoint, false, &regs);
        if (status == MICROS_SYSCALL_ABI_STATE) {
            ptrace_build_reply(MICROS_PM_RESULT_STATE, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (status != MICROS_SYSCALL_ABI_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        status = backend->grant_copy_to(
            backend_context, caller->endpoint, request.grant, 0,
            (uintptr_t)&regs, sizeof(regs)
        );
        if (status != MICROS_SYSCALL_ABI_OK) {
            if (!ptrace_grant_failure_expected(status)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            ptrace_build_reply(MICROS_PM_RESULT_GRANT, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        ptrace_build_reply(MICROS_PM_RESULT_OK, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
}
