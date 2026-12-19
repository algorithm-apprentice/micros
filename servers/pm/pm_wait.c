#include "servers/pm/pm_internal.h"

static void clear_wait_outcome(struct micros_pm_wait_outcome *outcome)
{
    pm_common_zero_bytes(outcome, sizeof(*outcome));
    outcome->result = MICROS_PM_RESULT_OK;
}

static bool find_first_matching_zombie(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t selector,
    uint32_t flags,
    uint16_t *slot
)
{
    struct micros_pm_wait_state probe = {
        .flags = flags,
        .selector = selector,
    };
    uint16_t index;

    if ((flags & MICROS_PM_WAIT_NOEXITED) != 0) {
        return false;
    }
    for (index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        const struct micros_pm_process_record *record
            = &table->records[index];

        if (
            record->state == MICROS_PM_PROCESS_ZOMBIE
            && !record->reap_pending
            && pm_common_record_is_child_of(record, parent)
            && pm_common_wait_matches_child(&probe, record)
        ) {
            *slot = index;
            return true;
        }
    }
    return false;
}

static void stage_wait_outcome(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent_handle,
    struct micros_pm_process_record *parent,
    struct micros_pm_process_record *child,
    struct micros_pm_process_handle child_handle,
    struct micros_pm_wait_outcome *outcome
)
{
    bool nowait = (parent->wait.flags & MICROS_PM_WAIT_NOWAIT) != 0;
    bool waitid_info = (parent->wait.flags & MICROS_PM_WAIT_WAITID) != 0;
    uint64_t reply_token = parent->wait.reply_token;

    clear_wait_outcome(outcome);
    outcome->action = MICROS_PM_WAIT_ACTION_REPLY;
    outcome->reply_token = reply_token;
    outcome->child_pid = child->pid;
    outcome->exit_kind = child->exit_kind;
    outcome->exit_code = child->exit_code;
    outcome->child_uid = child->ruid;
    outcome->nowait = nowait;
    outcome->waitid_info = waitid_info;
    outcome->parent = parent_handle;
    outcome->child = child_handle;
    if (nowait) {
        pm_common_clear_wait(&parent->wait);
        table->ext[parent_handle.slot].wait_rusage_grant = 0;
    } else {
        child->reap_pending = true;
        parent->wait.result_ready = true;
        parent->wait.pending_child = child_handle;
    }
}

bool pm_wait_stage_child(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent_handle,
    struct micros_pm_process_handle child_handle,
    struct micros_pm_wait_outcome *outcome
)
{
    struct micros_pm_process_record *parent = &table->records[parent_handle.slot];
    struct micros_pm_process_record *child = &table->records[child_handle.slot];

    if (!parent->wait.active || parent->wait.result_ready
        || (parent->wait.flags & MICROS_PM_WAIT_NOEXITED) != 0
        || !pm_common_wait_matches_child(&parent->wait, child)) {
        return false;
    }
    stage_wait_outcome(table, parent_handle, parent, child, child_handle, outcome);
    return true;
}

bool pm_wait_stage_result(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent_handle,
    struct micros_pm_wait_outcome *outcome
)
{
    struct micros_pm_process_record *parent;
    struct micros_pm_process_record *child;
    struct micros_pm_process_handle child_handle;
    uint16_t child_slot;

    parent = &table->records[parent_handle.slot];
    if (
        !parent->wait.active
        || parent->wait.result_ready
        || !find_first_matching_zombie(
            table,
            parent_handle,
            parent->wait.selector,
            parent->wait.flags,
            &child_slot
        )
    ) {
        return false;
    }

    child = &table->records[child_slot];
    child_handle = pm_common_record_handle(child_slot, child);
    stage_wait_outcome(
        table,
        parent_handle,
        parent,
        child,
        child_handle,
        outcome
    );
    return true;
}

static bool find_first_matching_status_child(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t selector,
    uint32_t flags,
    uint16_t *slot,
    enum micros_pm_exit_kind *kind,
    int32_t *code
)
{
    struct micros_pm_wait_state probe = {
        .flags = flags,
        .selector = selector,
    };

    for (uint16_t index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        struct micros_pm_process_record *record = &table->records[index];

        if (
            record->state != MICROS_PM_PROCESS_RUNNING
            || !pm_common_record_is_child_of(record, parent)
            || !pm_common_wait_matches_child(&probe, record)
        ) {
            continue;
        }
        if (
            (flags & MICROS_PM_WAIT_UNTRACED) != 0
            && (record->signals.flags & MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED) != 0
        ) {
            if ((flags & MICROS_PM_WAIT_NOWAIT) == 0) {
                record->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED;
            }
            *slot = index;
            *kind = MICROS_PM_EXIT_STOPPED;
            *code = (int32_t)record->signals.stop_signal;
            return true;
        }
        if (
            (flags & MICROS_PM_WAIT_CONTINUED) != 0
            && (record->signals.flags & MICROS_PM_SIGNAL_FLAG_CONT_UNREPORTED) != 0
        ) {
            if ((flags & MICROS_PM_WAIT_NOWAIT) == 0) {
                record->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_CONT_UNREPORTED;
            }
            *slot = index;
            *kind = MICROS_PM_EXIT_CONTINUED;
            *code = MICROS_SIGCONT;
            return true;
        }
    }
    return false;
}

static bool find_first_matching_trace_stop(
    struct micros_pm_table *table,
    struct micros_pm_process_handle tracer,
    uint64_t selector,
    uint32_t flags,
    uint16_t *slot,
    enum micros_pm_exit_kind *kind,
    int32_t *code
)
{
    struct micros_pm_wait_state probe = {
        .flags = flags,
        .selector = selector,
    };

    if ((flags & MICROS_PM_WAIT_WAITID) != 0 && (flags & MICROS_PM_WAIT_UNTRACED) == 0) {
        return false;
    }
    for (uint16_t index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        struct micros_pm_process_record *record = &table->records[index];
        struct micros_pm_process_ext *ext = &table->ext[index];

        if (
            record->state != MICROS_PM_PROCESS_RUNNING
            || !pm_common_handles_equal(ext->tracer, tracer)
            || (ext->trace_flags & MICROS_PM_TRACE_FLAG_STOP_UNREPORTED) == 0
            || !pm_common_wait_matches_child(&probe, record)
        ) {
            continue;
        }
        if ((flags & MICROS_PM_WAIT_NOWAIT) == 0) {
            ext->trace_flags &= (uint8_t)~MICROS_PM_TRACE_FLAG_STOP_UNREPORTED;
        }
        *slot = index;
        *kind = MICROS_PM_EXIT_STOPPED;
        *code = (int32_t)ext->trace_stop_signal;
        return true;
    }
    return false;
}

bool pm_wait_notify_tracer_stop(
    struct micros_pm_table *table,
    struct micros_pm_process_handle tracee_handle,
    int32_t signal_code,
    struct micros_pm_wait_outcome *outcome
)
{
    struct micros_pm_process_record *tracee = &table->records[tracee_handle.slot];
    struct micros_pm_process_ext *ext = &table->ext[tracee_handle.slot];
    struct micros_pm_process_handle tracer_handle = ext->tracer;
    struct micros_pm_process_record *tracer;
    uint32_t wait_flags;

    if (pm_common_handle_is_none(tracer_handle)) {
        return false;
    }
    tracer = &table->records[tracer_handle.slot];
    wait_flags = tracer->wait.flags;
    if (
        tracer->state != MICROS_PM_PROCESS_RUNNING
        || tracer->generation != tracer_handle.generation
        || !tracer->wait.active
        || tracer->wait.result_ready
        || ((wait_flags & MICROS_PM_WAIT_WAITID) != 0
            && (wait_flags & MICROS_PM_WAIT_UNTRACED) == 0)
        || !pm_common_wait_matches_child(&tracer->wait, tracee)
    ) {
        return false;
    }
    clear_wait_outcome(outcome);
    outcome->action = MICROS_PM_WAIT_ACTION_REPLY;
    outcome->reply_token = tracer->wait.reply_token;
    outcome->child_pid = tracee->pid;
    outcome->exit_kind = MICROS_PM_EXIT_STOPPED;
    outcome->exit_code = signal_code;
    outcome->child_uid = tracee->ruid;
    outcome->nowait = (wait_flags & MICROS_PM_WAIT_NOWAIT) != 0;
    outcome->waitid_info = (wait_flags & MICROS_PM_WAIT_WAITID) != 0;
    outcome->traced_stop = true;
    outcome->parent = tracer_handle;
    outcome->child = tracee_handle;
    pm_common_clear_wait(&tracer->wait);
    table->ext[tracer_handle.slot].wait_rusage_grant = 0;
    if (!outcome->nowait) {
        ext->trace_flags &= (uint8_t)~MICROS_PM_TRACE_FLAG_STOP_UNREPORTED;
    }
    return true;
}

bool pm_wait_notify_status_change(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child_handle,
    enum micros_pm_exit_kind kind,
    int32_t signal_code,
    struct micros_pm_wait_outcome *outcome
)
{
    struct micros_pm_process_record *child = &table->records[child_handle.slot];
    struct micros_pm_process_handle parent_handle = child->parent;
    struct micros_pm_process_record *parent;
    uint32_t needed_flag = kind == MICROS_PM_EXIT_STOPPED
        ? MICROS_PM_WAIT_UNTRACED : MICROS_PM_WAIT_CONTINUED;
    uint32_t wait_flags;

    if (pm_common_handle_is_none(parent_handle)) {
        return false;
    }
    parent = &table->records[parent_handle.slot];
    wait_flags = parent->wait.flags;
    if (
        parent->state != MICROS_PM_PROCESS_RUNNING
        || !parent->wait.active
        || parent->wait.result_ready
        || (wait_flags & needed_flag) == 0
        || !pm_common_wait_matches_child(&parent->wait, child)
    ) {
        return false;
    }
    clear_wait_outcome(outcome);
    outcome->action = MICROS_PM_WAIT_ACTION_REPLY;
    outcome->reply_token = parent->wait.reply_token;
    outcome->child_pid = child->pid;
    outcome->exit_kind = kind;
    outcome->exit_code = signal_code;
    outcome->child_uid = child->ruid;
    outcome->nowait = (wait_flags & MICROS_PM_WAIT_NOWAIT) != 0;
    outcome->waitid_info = (wait_flags & MICROS_PM_WAIT_WAITID) != 0;
    outcome->parent = parent_handle;
    outcome->child = child_handle;
    pm_common_clear_wait(&parent->wait);
    table->ext[parent_handle.slot].wait_rusage_grant = 0;
    if (!outcome->nowait) {
        if (kind == MICROS_PM_EXIT_STOPPED) {
            child->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED;
        } else {
            child->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_CONT_UNREPORTED;
        }
    }
    return true;
}

enum micros_pm_model_error micros_pm_wait_begin(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t selector,
    uint32_t flags,
    uint64_t reply_token,
    struct micros_pm_wait_outcome *outcome
)
{
    struct micros_pm_wait_outcome committed;
    struct micros_pm_process_record *parent_record;
    struct micros_pm_process_record *child_record;
    struct micros_pm_process_handle child_handle;
    const struct micros_pm_process_record *resolved;
    uint16_t child_slot;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || outcome == NULL
        || reply_token == 0
        || (flags & ~MICROS_PM_WAIT_DEFINED_MASK) != 0
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = pm_validation_resolve_record(table, parent, &resolved);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (resolved->state != MICROS_PM_PROCESS_RUNNING) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }

    clear_wait_outcome(&committed);
    committed.parent = parent;
    committed.reply_token = reply_token;
    if (
        resolved->wait.active
        || (resolved->signals.flags & (MICROS_PM_SIGNAL_FLAG_SIGSUSPEND | MICROS_PM_SIGNAL_FLAG_SIGWAIT)) != 0
        || resolved->sleep_reply_token != 0
    ) {
        committed.action = MICROS_PM_WAIT_ACTION_REPLY;
        committed.result = MICROS_PM_RESULT_BUSY;
        pm_common_copy_bytes(outcome, &committed, sizeof(*outcome));
        return MICROS_PM_MODEL_OK;
    }

    error = pm_validation_child_scope(table, parent);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    parent_record = &table->records[parent.slot];
    if ((flags & MICROS_PM_WAIT_PGID) != 0 && selector == 0) {
        selector = parent_record->pgid;
    }
    if (
        find_first_matching_zombie(
            table,
            parent,
            selector,
            flags,
            &child_slot
        )
    ) {
        child_record = &table->records[child_slot];
        child_handle = pm_common_record_handle(child_slot, child_record);
        parent_record->wait.active = true;
        parent_record->wait.flags = flags;
        parent_record->wait.selector = selector;
        parent_record->wait.reply_token = reply_token;
        stage_wait_outcome(
            table,
            parent,
            parent_record,
            child_record,
            child_handle,
            &committed
        );
    } else if (
        find_first_matching_trace_stop(
            table, parent, selector, flags, &child_slot,
            &committed.exit_kind, &committed.exit_code
        )
    ) {
        child_record = &table->records[child_slot];
        committed.action = MICROS_PM_WAIT_ACTION_REPLY;
        committed.child_pid = child_record->pid;
        committed.child_uid = child_record->ruid;
        committed.nowait = (flags & MICROS_PM_WAIT_NOWAIT) != 0;
        committed.waitid_info = (flags & MICROS_PM_WAIT_WAITID) != 0;
        committed.traced_stop = true;
        committed.child = pm_common_record_handle(child_slot, child_record);
    } else if (
        (flags & (MICROS_PM_WAIT_UNTRACED | MICROS_PM_WAIT_CONTINUED)) != 0
        && find_first_matching_status_child(
            table, parent, selector, flags, &child_slot,
            &committed.exit_kind, &committed.exit_code
        )
    ) {
        child_record = &table->records[child_slot];
        committed.action = MICROS_PM_WAIT_ACTION_REPLY;
        committed.child_pid = child_record->pid;
        committed.child_uid = child_record->ruid;
        committed.nowait = (flags & MICROS_PM_WAIT_NOWAIT) != 0;
        committed.waitid_info = (flags & MICROS_PM_WAIT_WAITID) != 0;
        committed.child = pm_common_record_handle(child_slot, child_record);
    } else if (!pm_common_has_matching_child(table, parent, selector, flags)) {
        committed.action = MICROS_PM_WAIT_ACTION_REPLY;
        committed.result = MICROS_PM_RESULT_NO_CHILD;
    } else if ((flags & MICROS_PM_WAIT_NOHANG) != 0) {
        committed.action = MICROS_PM_WAIT_ACTION_REPLY;
    } else {
        parent_record->wait.active = true;
        parent_record->wait.flags = flags;
        parent_record->wait.selector = selector;
        parent_record->wait.reply_token = reply_token;
        committed.action = MICROS_PM_WAIT_ACTION_BLOCKED;
    }
    pm_common_copy_bytes(outcome, &committed, sizeof(*outcome));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_wait_resume(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    struct micros_pm_wait_outcome *outcome
)
{
    struct micros_pm_wait_outcome committed;
    struct micros_pm_process_record *parent_record;
    const struct micros_pm_process_record *resolved;
    enum micros_pm_model_error error;

    if (table == NULL || outcome == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = pm_validation_resolve_record(table, parent, &resolved);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (
        resolved->state != MICROS_PM_PROCESS_RUNNING
        || !resolved->wait.active
        || resolved->wait.result_ready
    ) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }

    error = pm_validation_child_scope(table, parent);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    clear_wait_outcome(&committed);
    committed.parent = parent;
    parent_record = &table->records[parent.slot];
    committed.action = MICROS_PM_WAIT_ACTION_BLOCKED;
    committed.reply_token = parent_record->wait.reply_token;
    (void)pm_wait_stage_result(table, parent, &committed);
    pm_common_copy_bytes(outcome, &committed, sizeof(*outcome));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_wait_reply_complete(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t reply_token,
    bool accepted
)
{
    struct micros_pm_process_record *parent_record;
    struct micros_pm_process_record *child_record;
    const struct micros_pm_process_record *resolved;
    enum micros_pm_model_error error;

    if (table == NULL || reply_token == 0) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = pm_validation_resolve_record(table, parent, &resolved);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (
        resolved->state != MICROS_PM_PROCESS_RUNNING
        || !resolved->wait.active
        || !resolved->wait.result_ready
    ) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    if (resolved->wait.reply_token != reply_token) {
        return MICROS_PM_MODEL_ERROR_STALE;
    }

    parent_record = &table->records[parent.slot];
    child_record = &table->records[
        parent_record->wait.pending_child.slot
    ];
    if (!accepted) {
        child_record->reap_pending = false;
        parent_record->wait.result_ready = false;
        pm_common_zero_bytes(
            &parent_record->wait.pending_child,
            sizeof(parent_record->wait.pending_child)
        );
        return MICROS_PM_MODEL_OK;
    }

    {
        uint16_t child_slot = parent_record->wait.pending_child.slot;

        pm_common_rusage_add(
            &table->ext[parent.slot].child_rusage,
            &table->ext[child_slot].self_rusage
        );
        pm_common_rusage_add(
            &table->ext[parent.slot].child_rusage,
            &table->ext[child_slot].child_rusage
        );
        table->ext[parent.slot].wait_rusage_grant = 0;
        pm_common_zero_bytes(&table->ext[child_slot], sizeof(table->ext[child_slot]));
        pm_common_zero_bytes(&table->sandbox[child_slot], sizeof(table->sandbox[child_slot]));
        pm_container_release_slot(table, child_slot);
    }
    pm_common_clear_wait(&parent_record->wait);
    pm_common_release_record(child_record);
    return MICROS_PM_MODEL_OK;
}
