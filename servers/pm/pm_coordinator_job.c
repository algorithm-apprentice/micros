#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

#include "micros/tty.h"

static bool job_backend_is_complete(const struct micros_pm_coordinator_backend *backend)
{
    return backend != NULL
        && backend->signal_stage != NULL
        && backend->signal_return != NULL
        && backend->signal_stop != NULL
        && backend->kill_begin != NULL
        && backend->exit_detach != NULL
        && backend->release_exited_process != NULL
        && backend->call != NULL
        && backend->reply != NULL;
}

static bool job_reply_failure_is_expected(micros_runtime_result_t status)
{
    return status == MICROS_SYSCALL_ABI_REPLY_TOKEN
        || status == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || status == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
}

static enum micros_pm_coordinator_error sync_job_state_to_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t target_endpoint,
    uint64_t target_pgid,
    uint64_t target_sid,
    bool has_ctty,
    bool detach_session_ctty
)
{
    uint32_t flags = (has_ctty ? UINT32_C(1) : UINT32_C(0))
        | (detach_session_ctty ? UINT32_C(2) : UINT32_C(0));
    uint64_t arguments[5] = {
        coordinator->table->ctty_sid,
        (uint64_t)target_endpoint | ((uint64_t)flags << 32),
        target_pgid,
        target_sid,
        coordinator->table->ctty_fg_pgid,
    };
    struct micros_pm_coordinator_control_result result;

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_SYNC_JOB_STATE, arguments, &result
        ) != MICROS_PM_COORDINATOR_OK
        || result.result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static bool pgrp_exists_in_session(
    const struct micros_pm_table *table,
    uint64_t pgid,
    uint64_t sid
)
{
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (
            (rec->state == MICROS_PM_PROCESS_RUNNING
                || rec->state == MICROS_PM_PROCESS_EXITING
                || rec->state == MICROS_PM_PROCESS_ZOMBIE)
            && rec->pgid == pgid
            && rec->sid == sid
        ) {
            return true;
        }
    }
    return false;
}

static bool pgrp_exists_anywhere(const struct micros_pm_table *table, uint64_t pgid)
{
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (
            (rec->state == MICROS_PM_PROCESS_RUNNING
                || rec->state == MICROS_PM_PROCESS_EXITING
                || rec->state == MICROS_PM_PROCESS_ZOMBIE)
            && rec->pgid == pgid
        ) {
            return true;
        }
    }
    return false;
}

bool pm_job_scan_orphan_witness(
    const struct micros_pm_table *table,
    uint64_t pgid,
    uint64_t sid,
    uint16_t *witness
)
{
    for (; *witness < MICROS_PM_PROCESS_CAPACITY; ++*witness) {
        const struct micros_pm_process_record *rec = &table->records[*witness];

        if (rec->state != MICROS_PM_PROCESS_RUNNING || rec->pgid != pgid || rec->sid != sid) {
            continue;
        }
        if (!pm_common_handle_is_none(rec->parent)) {
            const struct micros_pm_process_record *parent = &table->records[rec->parent.slot];

            if (
                parent->state == MICROS_PM_PROCESS_RUNNING
                && parent->generation == rec->parent.generation
                && !parent->reaper
                && parent->sid == sid
                && parent->pgid != pgid
            ) {
                return false;
            }
        }
    }
    return true;
}

bool pm_job_is_pgrp_orphaned(const struct micros_pm_table *table, uint64_t pgid, uint64_t sid)
{
    uint16_t witness = 0;

    return pm_job_scan_orphan_witness(table, pgid, sid, &witness);
}

static bool pgrp_has_stopped_member(
    const struct micros_pm_table *table,
    uint64_t pgid,
    uint64_t sid
)
{
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (
            rec->state == MICROS_PM_PROCESS_RUNNING
            && rec->pgid == pgid
            && rec->sid == sid
            && (rec->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
        ) {
            return true;
        }
    }
    return false;
}

enum micros_pm_coordinator_error pm_job_post_signal_to_pgrp(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t pgid,
    uint64_t sid_filter,
    uint32_t signo,
    struct micros_pm_process_handle caller_handle,
    uint64_t caller_reply_token,
    const struct micros_ipc_message *caller_reply_msg,
    bool check_permission,
    bool *caller_reply_consumed,
    uint32_t *matched_count,
    uint32_t *permitted_count
)
{
    struct micros_pm_table *table = coordinator->table;
    const struct micros_pm_process_record *caller_rec_ro =
        pm_common_handle_is_none(caller_handle) ? NULL : &table->records[caller_handle.slot];
    uint64_t sender_pid = caller_rec_ro != NULL ? caller_rec_ro->pid : 0;
    uint32_t sender_uid = caller_rec_ro != NULL ? caller_rec_ro->ruid : 0;
    uint16_t target_slots[MICROS_PM_PROCESS_CAPACITY];
    uint32_t target_gens[MICROS_PM_PROCESS_CAPACITY];
    size_t count = 0;
    bool caller_matched = false;
    uint32_t total_matched = 0;
    uint32_t total_permitted = 0;
    enum micros_pm_coordinator_error err;

    if (caller_reply_consumed != NULL) {
        *caller_reply_consumed = false;
    }
    if (matched_count != NULL) {
        *matched_count = 0;
    }
    if (permitted_count != NULL) {
        *permitted_count = 0;
    }
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (
            (rec->state != MICROS_PM_PROCESS_RUNNING
                && rec->state != MICROS_PM_PROCESS_EXITING
                && rec->state != MICROS_PM_PROCESS_ZOMBIE)
            || rec->pgid != pgid
            || (sid_filter != 0 && rec->sid != sid_filter)
        ) {
            continue;
        }
        if (
            !pm_common_handle_is_none(caller_handle)
            && pm_container_visible_pid(table, caller_handle.slot, i) == 0U
        ) {
            continue;
        }
        ++total_matched;
        if (check_permission && !pm_cred_can_signal(caller_rec_ro, rec, signo)) {
            continue;
        }
        ++total_permitted;
        if (rec->state != MICROS_PM_PROCESS_RUNNING) {
            continue;
        }
        if (
            !pm_common_handle_is_none(caller_handle)
            && caller_handle.slot == i
            && caller_handle.generation == rec->generation
        ) {
            caller_matched = true;
            continue;
        }
        if (
            !pm_common_handle_is_none(caller_handle)
            && table->container[caller_handle.slot].pid_ns != 0U
            && pm_container_is_ns_init(table, i)
            && (signo == MICROS_SIGKILL || signo == MICROS_SIGSTOP)
        ) {
            continue;
        }
        target_slots[count] = i;
        target_gens[count] = rec->generation;
        ++count;
    }
    if (matched_count != NULL) {
        *matched_count = total_matched;
    }
    if (permitted_count != NULL) {
        *permitted_count = total_permitted;
    }
    if (signo == 0) {
        return MICROS_PM_COORDINATOR_OK;
    }
    /* PM handles this batch without admitting another lifecycle request.
     * Delivery can remove witnesses by exit/reparenting to init, but cannot
     * add a witness to the group. Recheck the selected witness or scan on. */
    uint16_t orphan_witness = 0;
    for (size_t k = 0; k < count; ++k) {
        struct micros_pm_process_record *rec = &table->records[target_slots[k]];
        struct micros_pm_process_handle handle = {
            .slot = target_slots[k],
            .generation = target_gens[k],
        };
        bool died = false;

        if (rec->state != MICROS_PM_PROCESS_RUNNING || rec->generation != target_gens[k]) {
            continue;
        }
        err = pm_coordinator_post_signal_info(
            coordinator, backend, backend_context, handle, signo,
            MICROS_SI_USER, sender_pid, sender_uid, 0, false, false, NULL, &died, &orphan_witness
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    if (!pm_common_handle_is_none(caller_handle)) {
        const struct micros_pm_process_record *caller_rec = &table->records[caller_handle.slot];

        if (
            caller_rec->state != MICROS_PM_PROCESS_RUNNING
            || caller_rec->generation != caller_handle.generation
        ) {
            if (caller_reply_consumed != NULL) {
                *caller_reply_consumed = true;
            }
            return MICROS_PM_COORDINATOR_OK;
        }
    }
    if (caller_matched) {
        bool died = false;

        if (
            caller_reply_token != 0
            && caller_reply_msg != NULL
            && pm_coordinator_self_post_will_stop(table, caller_handle.slot, signo)
        ) {
            micros_runtime_result_t rep_status =
                backend->reply(backend_context, caller_reply_token, caller_reply_msg);

            if (rep_status != MICROS_SYSCALL_ABI_OK && !job_reply_failure_is_expected(rep_status)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (caller_reply_consumed != NULL) {
                *caller_reply_consumed = true;
            }
        }
        err = pm_coordinator_post_signal_info(
            coordinator, backend, backend_context, caller_handle, signo,
            MICROS_SI_USER, sender_pid, sender_uid, 0, false, true, NULL, &died, &orphan_witness
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (died && caller_reply_consumed != NULL) {
            *caller_reply_consumed = true;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error check_orphan_and_notify(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t pgid,
    uint64_t sid,
    struct micros_pm_process_handle caller_handle,
    bool *caller_died
)
{
    bool consumed = false;
    enum micros_pm_coordinator_error err;

    if (caller_died != NULL) {
        *caller_died = false;
    }
    if (
        pgid == 0
        || sid == 0
        || !pm_job_is_pgrp_orphaned(coordinator->table, pgid, sid)
        || !pgrp_has_stopped_member(coordinator->table, pgid, sid)
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    err = pm_job_post_signal_to_pgrp(
        coordinator, backend, backend_context, pgid, sid, MICROS_SIGHUP,
        caller_handle, 0, NULL, false, &consumed, NULL, NULL
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    if (consumed && caller_died != NULL) {
        *caller_died = true;
    }
    err = pm_job_post_signal_to_pgrp(
        coordinator, backend, backend_context, pgid, sid, MICROS_SIGCONT,
        caller_handle, 0, NULL, false, &consumed, NULL, NULL
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    if (consumed && caller_died != NULL) {
        *caller_died = true;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error notify_child_pgrps(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t sid,
    uint64_t child_slot_mask
)
{
    struct micros_pm_table *table = coordinator->table;
    const struct micros_pm_process_handle none = {0, 0, 0};

    while (child_slot_mask != 0) {
        uint16_t first = 0;
        uint64_t pgid;
        enum micros_pm_coordinator_error err;

        while (first < MICROS_PM_PROCESS_CAPACITY
               && (child_slot_mask & (UINT64_C(1) << first)) == 0) {
            ++first;
        }
        if (first >= MICROS_PM_PROCESS_CAPACITY) {
            break;
        }
        child_slot_mask &= ~(UINT64_C(1) << first);
        if (table->records[first].state == MICROS_PM_PROCESS_FREE) {
            continue;
        }
        pgid = table->records[first].pgid;
        for (uint16_t j = (uint16_t)(first + 1U); j < MICROS_PM_PROCESS_CAPACITY; ++j) {
            if (
                (child_slot_mask & (UINT64_C(1) << j)) != 0
                && table->records[j].state != MICROS_PM_PROCESS_FREE
                && table->records[j].pgid == pgid
            ) {
                child_slot_mask &= ~(UINT64_C(1) << j);
            }
        }
        err = check_orphan_and_notify(
            coordinator, backend, backend_context, pgid, sid, none, NULL
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error wake_parent_wait_if_no_matching_child(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle parent_handle
)
{
    struct micros_pm_process_record *parent;
    struct micros_ipc_message reply;
    uint64_t reply_token;
    micros_runtime_result_t status;

    if (pm_common_handle_is_none(parent_handle)) {
        return MICROS_PM_COORDINATOR_OK;
    }
    parent = &coordinator->table->records[parent_handle.slot];
    if (
        parent->state != MICROS_PM_PROCESS_RUNNING
        || parent->generation != parent_handle.generation
        || !parent->wait.active
        || parent->wait.result_ready
        || (parent->wait.flags & MICROS_PM_WAIT_PGID) == 0
        || pm_common_has_matching_child(
            coordinator->table, parent_handle, parent->wait.selector, parent->wait.flags
        )
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    reply_token = parent->wait.reply_token;
    pm_common_clear_wait(&parent->wait);
    if (
        micros_pm_build_result(
            MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_NO_CHILD,
            0, MICROS_PM_EXIT_NONE, 0, &reply
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    status = backend->reply(backend_context, reply_token, &reply);
    if (status != MICROS_SYSCALL_ABI_OK && !job_reply_failure_is_expected(status)) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_job_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t exiting_pid,
    uint64_t exiting_pgid,
    uint64_t exiting_sid,
    bool exiting_had_ctty,
    bool self_was_orphaned,
    uint64_t child_slot_mask
)
{
    struct micros_pm_table *table = coordinator->table;
    enum micros_pm_coordinator_error err;

    if (exiting_had_ctty && table->ctty_sid != 0 && exiting_pid == table->ctty_sid) {
        uint64_t old_fg = table->ctty_fg_pgid;
        uint64_t old_sid = table->ctty_sid;
        const struct micros_pm_process_handle none = {0, 0, 0};

        table->ctty_sid = 0;
        table->ctty_fg_pgid = 0;
        for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            if (table->records[i].state == MICROS_PM_PROCESS_RUNNING
                && table->records[i].sid == old_sid) {
                table->records[i].has_ctty = false;
            }
        }
        err = sync_job_state_to_vfs(
            coordinator, backend, backend_context, 0, 0, old_sid, false, true
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (old_fg != 0) {
            err = pm_job_post_signal_to_pgrp(
                coordinator, backend, backend_context, old_fg, old_sid,
                MICROS_SIGHUP, none, 0, NULL, false, NULL, NULL, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
    }
    if (!self_was_orphaned) {
        const struct micros_pm_process_handle none = {0, 0, 0};

        err = check_orphan_and_notify(
            coordinator, backend, backend_context, exiting_pgid, exiting_sid, none, NULL
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    return notify_child_pgrps(
        coordinator, backend, backend_context, exiting_sid, child_slot_mask
    );
}

static enum micros_pm_coordinator_error handle_setpgid(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *caller_rec = &table->records[caller.slot];
    struct micros_pm_process_handle target = caller;
    struct micros_pm_process_record *target_rec;
    uint64_t new_pgid;
    uint64_t old_pgid;
    uint64_t old_sid;
    bool self_target;
    enum micros_pm_coordinator_error err;

    if (request->child_pid != 0) {
        if (!pm_container_find_running_for_caller(table, caller.slot, request->child_pid, &target)
            || table->records[target.slot].state != MICROS_PM_PROCESS_RUNNING) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_SETPGID, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
    }
    target_rec = &table->records[target.slot];
    self_target = pm_common_handles_equal(target, caller);
    if (!self_target && !pm_common_handles_equal(target_rec->parent, caller)) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SETPGID, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (!self_target && target_rec->has_execd) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SETPGID, request->reply_token, MICROS_PM_RESULT_ACCESS,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        target_rec->sid != caller_rec->sid
        || target_rec->pid == target_rec->sid
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SETPGID, request->reply_token, MICROS_PM_RESULT_STATE,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (request->secondary_id == 0) {
        new_pgid = target_rec->pid;
    } else if (table->container[caller.slot].pid_ns != 0U) {
        uint64_t target_vis = pm_container_visible_pid(table, caller.slot, target.slot);
        if (request->secondary_id == target_vis) {
            new_pgid = target_rec->pid;
        } else {
            new_pgid = pm_container_resolve_pgrp_for_caller(
                table, caller.slot, request->secondary_id
            );
        }
    } else {
        new_pgid = request->secondary_id;
    }
    if (new_pgid == UINT64_MAX
        || (new_pgid != target_rec->pid && !pgrp_exists_in_session(table, new_pgid, caller_rec->sid))) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SETPGID, request->reply_token, MICROS_PM_RESULT_STATE,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    old_pgid = target_rec->pgid;
    old_sid = target_rec->sid;
    {
        bool old_was_orphaned = pm_job_is_pgrp_orphaned(table, old_pgid, old_sid);
        bool new_was_orphaned = (new_pgid != old_pgid)
            && pgrp_exists_in_session(table, new_pgid, target_rec->sid)
            && pm_job_is_pgrp_orphaned(table, new_pgid, target_rec->sid);
        bool caller_died = false;

        target_rec->pgid = new_pgid;
        err = sync_job_state_to_vfs(
            coordinator, backend, backend_context,
            target_rec->endpoint, target_rec->pgid, target_rec->sid, target_rec->has_ctty, false
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (old_pgid != new_pgid) {
            err = wake_parent_wait_if_no_matching_child(
                coordinator, backend, backend_context, target_rec->parent
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            if (!old_was_orphaned) {
                bool died_old = false;

                err = check_orphan_and_notify(
                    coordinator, backend, backend_context, old_pgid, old_sid, caller, &died_old
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                caller_died = caller_died || died_old;
            }
            if (!new_was_orphaned) {
                const struct micros_pm_process_handle none = {0, 0, 0};
                bool died_new = false;

                err = check_orphan_and_notify(
                    coordinator, backend, backend_context, new_pgid, old_sid,
                    caller_died ? none : caller, &died_new
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                caller_died = caller_died || died_new;
            }
        }
        if (
            caller_died
            || caller_rec->state != MICROS_PM_PROCESS_RUNNING
            || caller_rec->generation != caller.generation
        ) {
            pm_coordinator_no_reply_response(
                MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
            );
            return MICROS_PM_COORDINATOR_OK;
        }
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_SETPGID, request->reply_token, MICROS_PM_RESULT_OK,
        0, MICROS_PM_EXIT_NONE, 0, response
    );
}

static enum micros_pm_coordinator_error handle_getpgid_or_getsid(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_handle target = caller;
    const struct micros_pm_process_record *rec;

    if (request->child_pid != 0) {
        if (!pm_container_find_running_for_caller(table, caller.slot, request->child_pid, &target)) {
            return pm_coordinator_reply_response(
                request->type, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
    }
    rec = &table->records[target.slot];
    return pm_coordinator_reply_response(
        request->type, request->reply_token, MICROS_PM_RESULT_OK,
        pm_container_visible_global_id(
            table, caller.slot,
            request->type == MICROS_PM_MESSAGE_GETPGID ? rec->pgid : rec->sid
        ),
        MICROS_PM_EXIT_NONE, 0, response
    );
}

static enum micros_pm_coordinator_error handle_setsid(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *rec = &table->records[caller.slot];
    uint64_t old_pgid;
    uint64_t old_sid;
    enum micros_pm_coordinator_error err;

    if (pgrp_exists_anywhere(table, rec->pid)) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SETSID, request->reply_token, MICROS_PM_RESULT_STATE,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    old_pgid = rec->pgid;
    old_sid = rec->sid;
    {
        bool old_was_orphaned = pm_job_is_pgrp_orphaned(table, old_pgid, old_sid);
        uint64_t child_slot_mask = 0;

        for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            const struct micros_pm_process_record *child = &table->records[i];

            if (
                child->state == MICROS_PM_PROCESS_RUNNING
                && pm_common_handles_equal(child->parent, caller)
                && child->sid == old_sid
                && child->pgid != old_pgid
            ) {
                child_slot_mask |= UINT64_C(1) << i;
            }
        }
        rec->sid = rec->pid;
        rec->pgid = rec->pid;
        rec->has_ctty = false;
        err = sync_job_state_to_vfs(
            coordinator, backend, backend_context,
            rec->endpoint, rec->pgid, rec->sid, false, false
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        err = wake_parent_wait_if_no_matching_child(
            coordinator, backend, backend_context, rec->parent
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (!old_was_orphaned) {
            const struct micros_pm_process_handle none = {0, 0, 0};

            err = check_orphan_and_notify(
                coordinator, backend, backend_context, old_pgid, old_sid, none, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        err = notify_child_pgrps(
            coordinator, backend, backend_context, old_sid, child_slot_mask
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (
            rec->state != MICROS_PM_PROCESS_RUNNING
            || rec->generation != caller.generation
        ) {
            pm_coordinator_no_reply_response(
                MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
            );
            return MICROS_PM_COORDINATOR_OK;
        }
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_SETSID, request->reply_token, MICROS_PM_RESULT_OK,
        pm_container_visible_global_id(table, caller.slot, rec->sid),
        MICROS_PM_EXIT_NONE, 0, response
    );
}

static enum micros_pm_coordinator_error post_pty_input_signals(
    struct micros_pm_coordinator *coordinator, const struct micros_pm_coordinator_backend *backend, void *context,
    const struct micros_pm_coordinator_control_result *event
)
{
    static const uint32_t signals[] = {MICROS_SIGINT, MICROS_SIGQUIT, MICROS_SIGTSTP, MICROS_SIGWINCH};
    const struct micros_pm_process_handle none = {0};

    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        if ((event->output[2] & (MICROS_TTY_EVENT_SIGINT << i)) != 0) {
            enum micros_pm_coordinator_error error = pm_job_post_signal_to_pgrp(
                coordinator, backend, context, event->output[1], event->output[0], signals[i],
                none, 0, NULL, false, NULL, NULL, NULL
            );

            if (error != MICROS_PM_COORDINATOR_OK) {
                return error;
            }
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error handle_tiocsctty(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    const struct micros_pm_process_record *rec = &coordinator->table->records[caller.slot];
    enum micros_pm_result result = MICROS_PM_RESULT_STATE;

    if (rec->pid == rec->sid && !rec->has_ctty) {
        uint64_t arguments[5] = {
            MICROS_VFS_PTY_ATTACH, rec->endpoint | ((uint64_t)request->flags << 32), rec->sid, rec->pgid, 0,
        };
        struct micros_pm_coordinator_control_result response_vfs;

        if (pm_coordinator_vfs_exchange(coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_PTY_JOB, arguments, &response_vfs) != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        switch ((enum micros_vfs_control_result)response_vfs.result) {
        case MICROS_VFS_CONTROL_RESULT_OK:
            if (response_vfs.output[0] != 0) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            result = MICROS_PM_RESULT_OK;
            break;
        case MICROS_VFS_CONTROL_RESULT_STATE: result = MICROS_PM_RESULT_NOT_TTY; break;
        case MICROS_VFS_CONTROL_RESULT_DESCRIPTOR: result = MICROS_PM_RESULT_DESCRIPTOR; break;
        case MICROS_VFS_CONTROL_RESULT_ACCESS: result = MICROS_PM_RESULT_ACCESS; break;
        default: return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    return pm_coordinator_reply_response(request->type, request->reply_token, result,
                                         0, MICROS_PM_EXIT_NONE, 0, response);
}

static enum micros_pm_coordinator_error handle_tcgetpgrp_or_tcsetpgrp(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *rec = &table->records[caller.slot];
    uint64_t check_args[5] = {0, rec->endpoint, request->flags, 0, 0};
    struct micros_pm_coordinator_control_result check_res;
    enum micros_pm_coordinator_error err;

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_CHECK_TTY, check_args, &check_res
        ) != MICROS_PM_COORDINATOR_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (check_res.result == MICROS_VFS_CONTROL_RESULT_DESCRIPTOR) {
        return pm_coordinator_reply_response(
            request->type, request->reply_token, MICROS_PM_RESULT_DESCRIPTOR,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (check_res.result == MICROS_VFS_CONTROL_RESULT_STATE) {
        return pm_coordinator_reply_response(
            request->type, request->reply_token, MICROS_PM_RESULT_NOT_TTY,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (check_res.result != MICROS_VFS_CONTROL_RESULT_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    bool pty = check_res.output[0] != 0;
    uint64_t foreground = pty ? check_res.output[1] : table->ctty_fg_pgid;

    if (pty ? rec->sid != check_res.output[0]
            : (!rec->has_ctty || table->ctty_sid == 0 || rec->sid != table->ctty_sid)) {
        return pm_coordinator_reply_response(
            request->type, request->reply_token, MICROS_PM_RESULT_NOT_TTY,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (request->type == MICROS_PM_MESSAGE_TCGETPGRP) {
        if (foreground == 0) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_TCGETPGRP, request->reply_token, MICROS_PM_RESULT_NOT_TTY,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_TCGETPGRP, request->reply_token, MICROS_PM_RESULT_OK,
            foreground, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    /* TCSETPGRP */
    if (request->child_pid == 0) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_TCSETPGRP, request->reply_token, MICROS_PM_RESULT_MALFORMED,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (!pgrp_exists_in_session(table, request->child_pid, rec->sid)) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_TCSETPGRP, request->reply_token, MICROS_PM_RESULT_STATE,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (rec->pgid != foreground) {
        uint64_t ttou_bit = MICROS_SIGNAL_BIT(MICROS_SIGTTOU);

        if ((rec->signals.ignored & ttou_bit) == 0 && (rec->signals.mask & ttou_bit) == 0) {
            struct micros_ipc_message eintr_reply;
            bool consumed = false;

            if (pm_job_is_pgrp_orphaned(table, rec->pgid, rec->sid)) {
                return pm_coordinator_reply_response(
                    MICROS_PM_MESSAGE_TCSETPGRP, request->reply_token, MICROS_PM_RESULT_IO,
                    0, MICROS_PM_EXIT_NONE, 0, response
                );
            }
            if (
                micros_pm_build_result(
                    MICROS_PM_MESSAGE_TCSETPGRP, MICROS_PM_RESULT_INTERRUPTED,
                    0, MICROS_PM_EXIT_NONE, 0, &eintr_reply
                ) != MICROS_PM_MODEL_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            err = pm_job_post_signal_to_pgrp(
                coordinator, backend, backend_context, rec->pgid, rec->sid, MICROS_SIGTTOU,
                caller, request->reply_token, &eintr_reply, false, &consumed, NULL, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            if (consumed) {
                pm_coordinator_no_reply_response(
                    MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_TCSETPGRP, request->reply_token, MICROS_PM_RESULT_INTERRUPTED,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
    }
    if (pty) {
        uint64_t arguments[5] = {
            MICROS_VFS_PTY_SET_FOREGROUND, rec->endpoint | ((uint64_t)request->flags << 32),
            rec->sid, request->child_pid, 0,
        };

        err = pm_coordinator_vfs_exchange(coordinator, backend, backend_context,
                                          MICROS_VFS_CONTROL_PTY_JOB, arguments, &check_res);
        if (err == MICROS_PM_COORDINATOR_OK) {
            if (check_res.result == MICROS_VFS_CONTROL_RESULT_STATE || check_res.result == MICROS_VFS_CONTROL_RESULT_DESCRIPTOR) {
                return pm_coordinator_reply_response(request->type, request->reply_token,
                    check_res.result == MICROS_VFS_CONTROL_RESULT_STATE ? MICROS_PM_RESULT_NOT_TTY : MICROS_PM_RESULT_DESCRIPTOR,
                    0, MICROS_PM_EXIT_NONE, 0, response);
            }
            if (check_res.result != MICROS_VFS_CONTROL_RESULT_OK || (check_res.output[0] != 0 && check_res.output[2] == 0)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (check_res.output[2] != 0) {
                struct micros_ipc_message reply;

                if (check_res.output[0] != rec->sid || check_res.output[1] != foreground
                    || micros_pm_build_result(request->type, MICROS_PM_RESULT_OK,
                        0, MICROS_PM_EXIT_NONE, 0, &reply) != MICROS_PM_MODEL_OK) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                /* Finish the committed call before a signal can stop or exit its caller. */
                micros_runtime_result_t status = backend->reply(backend_context, request->reply_token, &reply);

                if (status != MICROS_SYSCALL_ABI_OK && !job_reply_failure_is_expected(status)) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
                err = post_pty_input_signals(coordinator, backend, backend_context, &check_res);
                if (err != MICROS_PM_COORDINATOR_OK || rec->state != MICROS_PM_PROCESS_RUNNING
                    || rec->generation != caller.generation) {
                    return err;
                }
                bool died;

                return pm_coordinator_deliver_pending_signals(coordinator, backend, backend_context, caller, true, &died);
            }
        }
    } else {
        table->ctty_fg_pgid = request->child_pid;
        err = sync_job_state_to_vfs(coordinator, backend, backend_context, 0, 0, 0, false, false);
    }
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_TCSETPGRP, request->reply_token, MICROS_PM_RESULT_OK,
        0, MICROS_PM_EXIT_NONE, 0, response
    );
}

enum micros_pm_coordinator_error micros_pm_coordinator_job_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    enum micros_pm_result rejection;
    enum pm_coordinator_step step;

    if (
        coordinator == NULL || message == NULL || response == NULL
        || !job_backend_is_complete(backend)
    ) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, message->type, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        return pm_coordinator_reply_response(
            message->type, message->reply_token, rejection, 0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    {
        enum micros_pm_coordinator_error err;

        switch (request.type) {
        case MICROS_PM_MESSAGE_SETPGID:
            err = handle_setpgid(coordinator, backend, backend_context, &request, caller, response);
            break;
        case MICROS_PM_MESSAGE_GETPGID:
        case MICROS_PM_MESSAGE_GETSID:
            err = handle_getpgid_or_getsid(coordinator, &request, caller, response);
            break;
        case MICROS_PM_MESSAGE_SETSID:
            err = handle_setsid(coordinator, backend, backend_context, &request, caller, response);
            break;
        case MICROS_PM_MESSAGE_TCGETPGRP:
        case MICROS_PM_MESSAGE_TCSETPGRP:
            err = handle_tcgetpgrp_or_tcsetpgrp(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_TIOCSCTTY:
            err = handle_tiocsctty(coordinator, backend, backend_context, &request, caller, response);
            break;
        default:
            return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
        }
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        return pm_service_drain_pending_restarts(coordinator, backend, backend_context);
    }
}

static enum micros_pm_coordinator_error drain_pty_events(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    const uint64_t arguments[5] = {MICROS_VFS_PTY_POP_EVENT, 0, 0, 0, 0};
    const struct micros_pm_process_handle none = {0};

    /* Newly posted events can raise another notification during this batch. */
    for (size_t i = 0; i < 2 * MICROS_VFS_PTY_CAPACITY; ++i) {
        struct micros_pm_coordinator_control_result result;

        if (pm_coordinator_vfs_exchange(coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_PTY_JOB, arguments, &result) != MICROS_PM_COORDINATOR_OK
            || result.result != MICROS_VFS_CONTROL_RESULT_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (result.output[0] == 0) {
            return MICROS_PM_COORDINATOR_OK;
        }
        enum micros_pm_coordinator_error error;

        if (result.output[2] != 0) {
            error = post_pty_input_signals(coordinator, backend, backend_context, &result);
        } else if (result.output[1] == 0) {
            struct micros_pm_process_handle leader;
            bool died;

            if (!pm_signal_find_running_by_pid(coordinator->table, result.output[0], &leader)
                || coordinator->table->records[leader.slot].sid != result.output[0]) {
                continue;
            }
            error = pm_coordinator_post_signal(coordinator, backend, backend_context, leader, MICROS_SIGHUP, false, &died);
        } else {
            error = pm_job_post_signal_to_pgrp(coordinator, backend, backend_context, result.output[1], result.output[0],
                                              MICROS_SIGHUP, none, 0, NULL, false, NULL, NULL, NULL);
        }

        if (error != MICROS_PM_COORDINATOR_OK) {
            return error;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error drain_bg_ttin_waiters(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct micros_pm_table *table = coordinator->table;
    const struct micros_pm_process_handle none = {0, 0, 0};

    for (size_t iter = 0; iter < MICROS_PM_PROCESS_CAPACITY; ++iter) {
        uint64_t peek_args[5];
        struct micros_pm_coordinator_control_result peek_res;
        micros_endpoint_t ep;
        struct micros_pm_process_handle target;
        uint64_t pid = 0;
        uint64_t reply_args[5];
        struct micros_pm_coordinator_control_result reply_res;
        uint64_t job_flags;
        bool is_pty;
        bool is_ttou;
        uint64_t reply_mode = MICROS_VFS_BG_TTIN_REPLY_IO;
        uint32_t send_signal = 0;
        uint64_t target_pgid = 0;
        uint64_t target_sid = 0;

        pm_common_zero_bytes(peek_args, sizeof(peek_args));
        peek_args[0] = MICROS_VFS_BG_TTIN_PEEK;
        pm_common_zero_bytes(reply_args, sizeof(reply_args));

        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_POP_BG_TTIN, peek_args, &peek_res
            ) != MICROS_PM_COORDINATOR_OK
            || peek_res.result != MICROS_VFS_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (peek_res.output[0] == 0) {
            return MICROS_PM_COORDINATOR_OK;
        }
        ep = (micros_endpoint_t)peek_res.output[0];
        job_flags = peek_res.output[1];
        is_pty = (job_flags & MICROS_VFS_BG_JOB_PTY) != 0;
        is_ttou = (job_flags & MICROS_VFS_BG_JOB_TTOU) != 0;
        if (pm_core_find_running_by_endpoint_prevalidated(table, ep, &target, &pid) == MICROS_PM_MODEL_OK) {
            const struct micros_pm_process_record *rec = &table->records[target.slot];
            uint32_t signo = is_ttou ? MICROS_SIGTTOU : MICROS_SIGTTIN;
            uint64_t sig_bit = MICROS_SIGNAL_BIT(signo);
            bool not_bg = is_pty
                ? ((job_flags & MICROS_VFS_BG_JOB_NOT_BG) != 0)
                : (!rec->has_ctty
                   || table->ctty_sid == 0
                   || rec->sid != table->ctty_sid
                   || rec->pgid == table->ctty_fg_pgid);

            target_pgid = rec->pgid;
            target_sid = rec->sid;
            if (not_bg) {
                reply_mode = is_ttou ? MICROS_VFS_BG_TTIN_REPLY_ALLOW : MICROS_VFS_BG_TTIN_REPLY_EINTR;
            } else if ((rec->signals.ignored & sig_bit) != 0 || (rec->signals.mask & sig_bit) != 0) {
                reply_mode = is_ttou ? MICROS_VFS_BG_TTIN_REPLY_ALLOW : MICROS_VFS_BG_TTIN_REPLY_IO;
            } else if (!pm_job_is_pgrp_orphaned(table, target_pgid, target_sid)) {
                reply_mode = MICROS_VFS_BG_TTIN_REPLY_EINTR;
                send_signal = signo;
            }
        }
        reply_args[0] = reply_mode;
        reply_args[1] = ep;
        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_POP_BG_TTIN, reply_args, &reply_res
            ) != MICROS_PM_COORDINATOR_OK
            || reply_res.result != MICROS_VFS_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (send_signal != 0 && target_pgid != 0) {
            enum micros_pm_coordinator_error err = pm_job_post_signal_to_pgrp(
                coordinator, backend, backend_context, target_pgid, target_sid,
                send_signal, none, 0, NULL, false, NULL, NULL, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_vfs_notification(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t events
)
{
    struct micros_pm_table *table;
    const struct micros_pm_process_handle none = {0, 0, 0};
    enum micros_pm_coordinator_error err;

    if (
        coordinator == NULL
        || !job_backend_is_complete(backend)
        || events == 0
        || (events & ~MICROS_VFS_PM_EVENT_DEFINED_MASK) != 0
    ) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (pm_coordinator_validate_instance(coordinator) != MICROS_PM_COORDINATOR_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (!coordinator->table->runtime_enabled) {
        return MICROS_PM_COORDINATOR_OK;
    }
    table = coordinator->table;
    if (table->ctty_sid != 0 && table->ctty_fg_pgid != 0) {
        if ((events & MICROS_VFS_PM_EVENT_SIGINT) != 0) {
            err = pm_job_post_signal_to_pgrp(
                coordinator, backend, backend_context,
                table->ctty_fg_pgid, table->ctty_sid, MICROS_SIGINT,
                none, 0, NULL, false, NULL, NULL, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        if ((events & MICROS_VFS_PM_EVENT_SIGQUIT) != 0) {
            err = pm_job_post_signal_to_pgrp(
                coordinator, backend, backend_context,
                table->ctty_fg_pgid, table->ctty_sid, MICROS_SIGQUIT,
                none, 0, NULL, false, NULL, NULL, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        if ((events & MICROS_VFS_PM_EVENT_SIGTSTP) != 0) {
            err = pm_job_post_signal_to_pgrp(
                coordinator, backend, backend_context,
                table->ctty_fg_pgid, table->ctty_sid, MICROS_SIGTSTP,
                none, 0, NULL, false, NULL, NULL, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        if ((events & MICROS_VFS_PM_EVENT_SIGWINCH) != 0) {
            err = pm_job_post_signal_to_pgrp(
                coordinator, backend, backend_context,
                table->ctty_fg_pgid, table->ctty_sid, MICROS_SIGWINCH,
                none, 0, NULL, false, NULL, NULL, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
    }
    if ((events & MICROS_VFS_PM_EVENT_BG_TTIN) != 0) {
        err = drain_bg_ttin_waiters(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    if ((events & MICROS_VFS_PM_EVENT_PTY) != 0) {
        err = drain_pty_events(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    if ((events & MICROS_VFS_PM_EVENT_SANDBOX) != 0) {
        err = pm_sandbox_drain_vfs_kills(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    return pm_service_drain_pending_restarts(coordinator, backend, backend_context);
}
