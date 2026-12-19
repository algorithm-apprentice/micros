#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

static bool signal_backend_is_complete(const struct micros_pm_coordinator_backend *backend)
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

static bool reply_failure_is_expected(micros_runtime_result_t status)
{
    return status == MICROS_SYSCALL_ABI_REPLY_TOKEN
        || status == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || status == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
}

static enum micros_pm_coordinator_error interrupt_vfs_waiter(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t target_endpoint,
    uint64_t mode,
    bool *busy
)
{
    uint64_t arguments[5] = {mode, target_endpoint, 0, 0, 0};
    struct micros_pm_coordinator_control_result result;

    *busy = false;
    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_INTERRUPT_PROCESS, arguments, &result
        ) != MICROS_PM_COORDINATOR_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (result.result == MICROS_VFS_CONTROL_RESULT_STATE) {
        *busy = true;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (result.result != MICROS_VFS_CONTROL_RESULT_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static uint32_t lowest_signal_bit(uint64_t mask)
{
    for (uint32_t sig = MICROS_SIGNAL_MIN; sig <= MICROS_SIGNAL_MAX; ++sig) {
        if ((mask & MICROS_SIGNAL_BIT(sig)) != 0) {
            return sig;
        }
    }
    return 0;
}

static bool signal_is_discarded_on_post(
    const struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_process_record *record,
    uint32_t signo
)
{
    uint64_t bit = MICROS_SIGNAL_BIT(signo);
    enum micros_signal_default_action dfl = micros_signal_default_action(signo);

    if (micros_signal_is_uncatchable(signo)) {
        return record->reaper;
    }
    if (pm_ptrace_is_traced(table, slot)) {
        return false;
    }
    if ((record->signals.caught & bit) != 0) {
        return false;
    }
    if ((record->signals.ignored & bit) != 0) {
        return true;
    }
    if (dfl == MICROS_SIGNAL_DEFAULT_IGNORE || dfl == MICROS_SIGNAL_DEFAULT_CONTINUE) {
        return true;
    }
    if (record->reaper) {
        return true;
    }
    return false;
}

static enum micros_pm_coordinator_error notify_parent_status_change(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle child_handle,
    enum micros_pm_exit_kind kind,
    int32_t signo
)
{
    struct micros_pm_wait_outcome outcome;
    struct micros_pm_process_record *child = &coordinator->table->records[child_handle.slot];
    struct micros_pm_process_handle parent_handle = child->parent;

    if (pm_wait_notify_status_change(coordinator->table, child_handle, kind, signo, &outcome)) {
        struct micros_ipc_message reply;
        micros_runtime_result_t status;

        uint64_t vis_child_pid = pm_container_visible_pid(
            coordinator->table, outcome.parent.slot, child_handle.slot
        );
        if (vis_child_pid == 0U) {
            vis_child_pid = outcome.child_pid;
        }
        if (
            micros_pm_build_result(
                MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_OK,
                vis_child_pid, outcome.exit_kind, outcome.exit_code, &reply
            ) != MICROS_PM_MODEL_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        pm_coordinator_attach_waitid_info(&outcome, &reply);
        status = backend->reply(backend_context, outcome.reply_token, &reply);
        if (status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (!pm_common_handle_is_none(parent_handle)) {
        const struct micros_pm_process_record *parent =
            &coordinator->table->records[parent_handle.slot];

        if (
            parent->state == MICROS_PM_PROCESS_RUNNING
            && (parent->signals.flags & MICROS_PM_SIGNAL_FLAG_NOCLDSTOP) == 0
        ) {
            bool ignored_died = false;

            return pm_coordinator_post_signal(
                coordinator, backend, backend_context, parent_handle,
                MICROS_SIGCHLD, false, &ignored_died
            );
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error deliver_signal_action(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    int32_t si_code,
    uint32_t si_pid,
    uint32_t si_uid,
    uint64_t si_value,
    bool has_q_entry,
    size_t q_index,
    bool target_is_pm_caller,
    bool fault_claimed,
    bool *target_died,
    bool *stop_loop,
    uint16_t *orphan_witness
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *target = &table->records[target_handle.slot];
    uint64_t bit = MICROS_SIGNAL_BIT(signo);
    enum micros_signal_default_action dfl = micros_signal_default_action(signo);

    bool force_terminate = false;

    *stop_loop = false;
    if ((target->signals.caught & bit) != 0) {
        const struct micros_pm_sigaction_entry *entry =
            pm_signal_find_handler(table, target_handle.slot, signo);
        struct micros_pm_signal_delivery delivery;
        uint64_t saved_mask;
        uint64_t new_mask;
        bool was_sigsuspend =
            (target->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGSUSPEND) != 0;
        bool was_sigwait =
            (target->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) != 0;
        bool was_sigwait_timeout =
            (target->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) != 0;
        uint64_t suspend_reply_token = target->signals.sigsuspend_reply_token;
        micros_runtime_result_t status;

        if (entry == NULL || backend->signal_stage == NULL) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        saved_mask = was_sigsuspend
            ? target->signals.sigsuspend_saved_mask : target->signals.mask;
        delivery = (struct micros_pm_signal_delivery){
            .signo = signo,
            .flags = entry->flags,
            .handler_pc = entry->handler_pc,
            .restorer_pc = entry->restorer_pc,
            .saved_mask = saved_mask,
            .si_code = si_code,
            .si_pid = si_pid,
            .si_uid = si_uid,
            .reserved = 0,
            .si_value = si_value,
        };
        status = backend->signal_stage(backend_context, target->endpoint, &delivery);
        if (status == MICROS_SYSCALL_ABI_STATE) {
            if (!fault_claimed) {
                target->signals.pending |= bit;
                *stop_loop = true;
                return MICROS_PM_COORDINATOR_OK;
            }
            /* Unusable stack while fault-claimed: cannot leave thread stuck in PM_CLAIMED;
             * terminate with SIGSEGV per POSIX signal delivery stack fault semantics. */
            signo = MICROS_SIGSEGV;
            force_terminate = true;
        } else if (status != MICROS_SYSCALL_ABI_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        } else {
            if (has_q_entry) {
                if (pm_signal_queue_pop_index(table, target_handle.slot, signo, q_index)) {
                    target->signals.pending |= bit;
                }
            }
            new_mask = (
                target->signals.mask
                | entry->sa_mask
                | ((entry->flags & MICROS_SA_NODEFER) != 0 ? 0 : bit)
            ) & MICROS_SIGNAL_ALL_MASK & ~MICROS_SIGNAL_UNCATCHABLE_MASK;
            target->signals.mask = new_mask;
            if ((entry->flags & MICROS_SA_RESETHAND) != 0) {
                pm_signal_reset_handler_to_default(table, target_handle.slot, signo);
            }
            if (was_sigsuspend) {
                struct micros_ipc_message reply;
                micros_runtime_result_t rep_status;

                target->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_SIGSUSPEND;
                target->signals.sigsuspend_saved_mask = 0;
                target->signals.sigsuspend_reply_token = 0;
                if (
                    micros_pm_build_result(
                        MICROS_PM_MESSAGE_SIGSUSPEND, MICROS_PM_RESULT_INTERRUPTED,
                        0, MICROS_PM_EXIT_NONE, 0, &reply
                    ) != MICROS_PM_MODEL_OK
                ) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                rep_status = backend->reply(backend_context, suspend_reply_token, &reply);
                if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            } else if (was_sigwait) {
                struct micros_ipc_message reply;
                micros_runtime_result_t rep_status;

                target->signals.flags &= (uint8_t)~(
                    MICROS_PM_SIGNAL_FLAG_SIGWAIT | MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT
                );
                target->signals.sigsuspend_saved_mask = 0;
                target->signals.sigsuspend_reply_token = 0;
                if (was_sigwait_timeout) {
                    target->sleep_deadline_ns = 0;
                    target->sleep_clock_id = 0;
                    target->sleep_flags = 0;
                    if (
                        pm_timer_rearm_kernel(coordinator, backend, backend_context)
                            != MICROS_PM_COORDINATOR_OK
                    ) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                }
                if (
                    micros_pm_build_sigwait_result(
                        MICROS_PM_RESULT_INTERRUPTED, 0, 0, 0, 0, 0, &reply
                    ) != MICROS_PM_MODEL_OK
                ) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                rep_status = backend->reply(backend_context, suspend_reply_token, &reply);
                if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            } else if (target->wait.active && !target->wait.result_ready) {
                struct micros_ipc_message reply;
                uint64_t wait_token = target->wait.reply_token;
                micros_runtime_result_t rep_status;

                pm_common_clear_wait(&target->wait);
                table->ext[target_handle.slot].wait_rusage_grant = 0;
                if (
                    micros_pm_build_result(
                        MICROS_PM_MESSAGE_WAIT, MICROS_PM_RESULT_INTERRUPTED,
                        0, MICROS_PM_EXIT_NONE, 0, &reply
                    ) != MICROS_PM_MODEL_OK
                ) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                rep_status = backend->reply(backend_context, wait_token, &reply);
                if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            } else if (target->sleep_reply_token != 0) {
                enum micros_pm_coordinator_error err = pm_timer_interrupt_sleep(
                    coordinator, backend, backend_context, target_handle
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
            } else if (!target_is_pm_caller) {
                bool vfs_busy = false;
                enum micros_pm_coordinator_error err = interrupt_vfs_waiter(
                    coordinator, backend, backend_context, target->endpoint,
                    MICROS_VFS_INTERRUPT_ALL, &vfs_busy
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                (void)vfs_busy;
            }
            *stop_loop = true;
            return MICROS_PM_COORDINATOR_OK;
        }
    }

    if (has_q_entry) {
        if (pm_signal_queue_pop_index(table, target_handle.slot, signo, q_index)) {
            target->signals.pending |= bit;
        }
    }
    if (
        !force_terminate
        && ((target->signals.ignored & bit) != 0
            || dfl == MICROS_SIGNAL_DEFAULT_IGNORE
            || dfl == MICROS_SIGNAL_DEFAULT_CONTINUE
            || target->reaper)
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }

    if (!force_terminate && dfl == MICROS_SIGNAL_DEFAULT_STOP) {
        uint16_t local_witness = 0;

        if (signo != MICROS_SIGSTOP && pm_job_scan_orphan_witness(
                table, target->pgid, target->sid, orphan_witness != NULL ? orphan_witness : &local_witness)) {
            return MICROS_PM_COORDINATOR_OK;
        }
        if (backend->signal_stop == NULL) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if ((target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) == 0) {
            if (
                backend->signal_stop(backend_context, target->endpoint, true)
                    != MICROS_SYSCALL_ABI_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (!target_is_pm_caller) {
                bool vfs_busy = false;
                enum micros_pm_coordinator_error err = interrupt_vfs_waiter(
                    coordinator, backend, backend_context, target->endpoint,
                    MICROS_VFS_INTERRUPT_CONSOLE_ONLY, &vfs_busy
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                (void)vfs_busy;
            }
            target->signals.flags |=
                (uint8_t)(MICROS_PM_SIGNAL_FLAG_STOPPED | MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED);
            target->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_CONT_UNREPORTED;
            target->signals.stop_signal = (uint8_t)signo;
            *stop_loop = true;
            return notify_parent_status_change(
                coordinator, backend, backend_context, target_handle,
                MICROS_PM_EXIT_STOPPED, (int32_t)signo
            );
        }
        *stop_loop = true;
        return MICROS_PM_COORDINATOR_OK;
    }

    /* Default action: terminate target with MICROS_PM_EXIT_SIGNALED + signo. */
    if (target->reaper) {
        return MICROS_PM_COORDINATOR_OK;
    }
    {
        bool deferred = false;
        bool vfs_busy = false;
        enum micros_pm_coordinator_error err;

        if (!target_is_pm_caller) {
            err = interrupt_vfs_waiter(
                coordinator, backend, backend_context, target->endpoint,
                MICROS_VFS_INTERRUPT_ALL, &vfs_busy
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            if (vfs_busy) {
                target->signals.deferred_kill_signal = (uint8_t)signo;
                if (
                    signo == MICROS_SIGKILL
                    && !fault_claimed
                    && (target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
                ) {
                    if (
                        backend->signal_stop == NULL
                        || backend->signal_stop(backend_context, target->endpoint, false)
                            != MICROS_SYSCALL_ABI_OK
                    ) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    target->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_STOPPED;
                }
                *stop_loop = true;
                return MICROS_PM_COORDINATOR_OK;
            }
        }
        err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, target_handle, signo, &deferred
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (deferred) {
            target->signals.deferred_kill_signal = (uint8_t)signo;
            if (
                signo == MICROS_SIGKILL
                && !fault_claimed
                && (target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
            ) {
                if (
                    backend->signal_stop == NULL
                    || backend->signal_stop(backend_context, target->endpoint, false)
                        != MICROS_SYSCALL_ABI_OK
                ) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                target->signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_STOPPED;
            }
            *stop_loop = true;
            return MICROS_PM_COORDINATOR_OK;
        }
        *target_died = true;
        *stop_loop = true;
        return MICROS_PM_COORDINATOR_OK;
    }
}

static enum micros_pm_coordinator_error deliver_pending_signals(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    bool target_is_pm_caller,
    bool *target_died,
    uint16_t *orphan_witness
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *target = &table->records[target_handle.slot];

    *target_died = false;
    if (
        target->state != MICROS_PM_PROCESS_RUNNING
        || target->signals.deferred_kill_signal != 0
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    for (;;) {
        uint64_t deliverable;
        uint32_t signo;
        uint64_t bit;
        bool stop_loop = false;
        enum micros_pm_coordinator_error err;

        if (target->state != MICROS_PM_PROCESS_RUNNING) {
            *target_died = true;
            return MICROS_PM_COORDINATOR_OK;
        }
        if ((target->signals.pending & MICROS_SIGNAL_BIT(MICROS_SIGKILL)) != 0) {
            signo = MICROS_SIGKILL;
        } else if (
            (target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
            || (table->ext[target_handle.slot].trace_flags & MICROS_PM_TRACE_FLAG_STOPPED) != 0
        ) {
            return MICROS_PM_COORDINATOR_OK;
        } else {
            deliverable = target->signals.pending & ~target->signals.mask;
            signo = lowest_signal_bit(deliverable);
        }
        if (signo == 0) {
            return MICROS_PM_COORDINATOR_OK;
        }
        bit = MICROS_SIGNAL_BIT(signo);
        target->signals.pending &= ~bit;
        if (signo != MICROS_SIGKILL && pm_ptrace_is_traced(table, target_handle.slot)) {
            int32_t q_code = MICROS_SI_USER;
            uint32_t q_pid = 0;
            uint32_t q_uid = 0;
            uint64_t q_val = 0;
            size_t q_idx = 0;

            if (pm_signal_queue_peek(
                    table, target_handle.slot, signo, &q_code, &q_pid, &q_uid, &q_val, &q_idx)) {
                if (pm_signal_queue_pop_index(table, target_handle.slot, signo, q_idx)) {
                    target->signals.pending |= bit;
                }
            }
            return pm_ptrace_stop_and_notify(
                coordinator, backend, backend_context, target_handle,
                signo, false, target_is_pm_caller
            );
        }
        {
            int32_t q_code = MICROS_SI_USER;
            uint32_t q_pid = 0;
            uint32_t q_uid = 0;
            uint64_t q_val = 0;
            size_t q_idx = 0;
            bool has_q = pm_signal_queue_peek(
                table, target_handle.slot, signo, &q_code, &q_pid, &q_uid, &q_val, &q_idx
            );

            err = deliver_signal_action(
                coordinator, backend, backend_context, target_handle, signo,
                q_code, q_pid, q_uid, q_val, has_q, q_idx,
                target_is_pm_caller, false, target_died, &stop_loop, orphan_witness
            );
        }
        if (err != MICROS_PM_COORDINATOR_OK || stop_loop) {
            return err;
        }
    }
}

enum micros_pm_coordinator_error pm_coordinator_deliver_ptrace_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    bool fault_claimed,
    bool *target_died
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *target = &table->records[target_handle.slot];
    uint64_t bit = MICROS_SIGNAL_BIT(signo);
    enum micros_signal_default_action dfl = micros_signal_default_action(signo);
    bool stop_loop = false;
    enum micros_pm_coordinator_error err;

    *target_died = false;
    if (target->state != MICROS_PM_PROCESS_RUNNING) {
        return MICROS_PM_COORDINATOR_OK;
    }

    if (signo == MICROS_SIGCONT) {
        if (fault_claimed) {
            if (backend->trace_resume == NULL
                || backend->trace_resume(backend_context, target->endpoint)
                    != MICROS_SYSCALL_ABI_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        target->signals.pending &= ~MICROS_SIGNAL_STOP_MASK;
        pm_signal_queue_discard_mask(table, target_handle.slot, MICROS_SIGNAL_STOP_MASK);
        if ((target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0) {
            if (
                backend->signal_stop == NULL
                || backend->signal_stop(backend_context, target->endpoint, false)
                    != MICROS_SYSCALL_ABI_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            target->signals.flags &=
                (uint8_t)~(MICROS_PM_SIGNAL_FLAG_STOPPED | MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED);
            target->signals.flags |= MICROS_PM_SIGNAL_FLAG_CONT_UNREPORTED;
            target->signals.stop_signal = 0;
            err = notify_parent_status_change(
                coordinator, backend, backend_context, target_handle,
                MICROS_PM_EXIT_CONTINUED, MICROS_SIGCONT
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        if ((target->signals.caught & bit) != 0) {
            if ((target->signals.mask & bit) != 0) {
                target->signals.pending |= bit;
            } else {
                err = deliver_signal_action(
                    coordinator, backend, backend_context, target_handle,
                    MICROS_SIGCONT, MICROS_SI_USER, 0, 0, 0, false, 0,
                    false, false, target_died, &stop_loop, NULL
                );
                if (err != MICROS_PM_COORDINATOR_OK || stop_loop || *target_died) {
                    return err;
                }
            }
        }
        return deliver_pending_signals(
            coordinator, backend, backend_context, target_handle, false, target_died, NULL
        );
    }

    if (signo == MICROS_SIGKILL) {
        return deliver_signal_action(
            coordinator, backend, backend_context, target_handle,
            MICROS_SIGKILL, MICROS_SI_USER, 0, 0, 0, false, 0,
            false, fault_claimed, target_died, &stop_loop, NULL
        );
    }

    /* Masked signal (other than SIGKILL/SIGSTOP): lift fault if any, defer into pending. */
    if (signo != MICROS_SIGSTOP && (target->signals.mask & bit) != 0) {
        if (fault_claimed) {
            if (backend->trace_resume == NULL
                || backend->trace_resume(backend_context, target->endpoint)
                    != MICROS_SYSCALL_ABI_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        if (!signal_is_discarded_on_post(table, target_handle.slot, target, signo)) {
            target->signals.pending |= bit;
        }
        return deliver_pending_signals(
            coordinator, backend, backend_context, target_handle, false, target_died, NULL
        );
    }

    /* Caught & unmasked: stage handler directly (handles both PM_CLAIMED and normal!). */
    if (!micros_signal_is_uncatchable(signo) && (target->signals.caught & bit) != 0) {
        return deliver_signal_action(
            coordinator, backend, backend_context, target_handle,
            signo, MICROS_SI_USER, 0, 0, 0, false, 0,
            false, fault_claimed, target_died, &stop_loop, NULL
        );
    }

    /* Ignored / default-ignore / reaper: lift fault if any, then drain pending signals. */
    if (
        !micros_signal_is_uncatchable(signo)
        && ((target->signals.ignored & bit) != 0
            || dfl == MICROS_SIGNAL_DEFAULT_IGNORE
            || target->reaper)
    ) {
        if (fault_claimed) {
            if (backend->trace_resume == NULL
                || backend->trace_resume(backend_context, target->endpoint)
                    != MICROS_SYSCALL_ABI_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        return deliver_pending_signals(
            coordinator, backend, backend_context, target_handle, false, target_died, NULL
        );
    }

    /* Default stop (SIGSTOP/SIGTSTP/SIGTTIN/SIGTTOU): lift PM_CLAIMED first so signal_stop succeeds. */
    if (dfl == MICROS_SIGNAL_DEFAULT_STOP) {
        if (fault_claimed) {
            if (backend->trace_resume == NULL
                || backend->trace_resume(backend_context, target->endpoint)
                    != MICROS_SYSCALL_ABI_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        target->signals.pending &= ~MICROS_SIGNAL_BIT(MICROS_SIGCONT);
        pm_signal_queue_discard_mask(table, target_handle.slot, MICROS_SIGNAL_BIT(MICROS_SIGCONT));
        err = deliver_signal_action(
            coordinator, backend, backend_context, target_handle,
            signo, MICROS_SI_USER, 0, 0, 0, false, 0,
            false, false, target_died, &stop_loop, NULL
        );
        if (err != MICROS_PM_COORDINATOR_OK || stop_loop || *target_died) {
            return err;
        }
        return deliver_pending_signals(
            coordinator, backend, backend_context, target_handle, false, target_died, NULL
        );
    }

    /* Default terminate / core dump: preserve PM_CLAIMED into EXIT_STOPPED for accurate core image. */
    return deliver_signal_action(
        coordinator, backend, backend_context, target_handle,
        signo, MICROS_SI_USER, 0, 0, 0, false, 0,
        false, fault_claimed, target_died, &stop_loop, NULL
    );
}

enum micros_pm_coordinator_error pm_coordinator_deliver_pending_signals(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    bool target_is_pm_caller,
    bool *target_died
)
{
    return deliver_pending_signals(coordinator, backend, backend_context, target_handle,
                                   target_is_pm_caller, target_died, NULL);
}

enum micros_pm_coordinator_error pm_coordinator_post_signal_info(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    int32_t si_code,
    uint64_t sender_pid,
    uint32_t sender_uid,
    uint64_t si_value,
    bool enqueue_rt,
    bool target_is_pm_caller,
    bool *queue_full,
    bool *target_died,
    uint16_t *orphan_witness
)
{
    struct micros_pm_process_record *target = &coordinator->table->records[target_handle.slot];
    uint64_t bit = MICROS_SIGNAL_BIT(signo);
    enum micros_pm_coordinator_error err;

    if (queue_full != NULL) {
        *queue_full = false;
    }
    *target_died = false;
    if (target->state != MICROS_PM_PROCESS_RUNNING) {
        return MICROS_PM_COORDINATOR_OK;
    }
    bool wakes_sigwait =
        (target->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) != 0
        && (target->signals.sigsuspend_saved_mask & bit) != 0
        && (target->signals.ignored & bit) == 0;

    if (signo == MICROS_SIGCONT) {
        if (
            !wakes_sigwait
            && (target->signals.caught & bit) != 0
            && enqueue_rt
            && queue_full != NULL
            && !pm_signal_queue_has_space(coordinator->table, target_handle.slot)
        ) {
            *queue_full = true;
            return MICROS_PM_COORDINATOR_OK;
        }
        target->signals.pending &= ~MICROS_SIGNAL_STOP_MASK;
        pm_signal_queue_discard_mask(
            coordinator->table, target_handle.slot, MICROS_SIGNAL_STOP_MASK
        );
        if ((target->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0) {
            if (
                (coordinator->table->ext[target_handle.slot].trace_flags
                    & MICROS_PM_TRACE_FLAG_STOPPED) == 0
            ) {
                if (
                    backend->signal_stop == NULL
                    || backend->signal_stop(backend_context, target->endpoint, false)
                        != MICROS_SYSCALL_ABI_OK
                ) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            }
            target->signals.flags &=
                (uint8_t)~(MICROS_PM_SIGNAL_FLAG_STOPPED | MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED);
            target->signals.flags |= MICROS_PM_SIGNAL_FLAG_CONT_UNREPORTED;
            target->signals.stop_signal = 0;
            err = notify_parent_status_change(
                coordinator, backend, backend_context, target_handle,
                MICROS_PM_EXIT_CONTINUED, MICROS_SIGCONT
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        if (target->state != MICROS_PM_PROCESS_RUNNING) {
            *target_died = true;
            return MICROS_PM_COORDINATOR_OK;
        }
        if (!wakes_sigwait) {
            if ((target->signals.caught & bit) != 0) {
                if (enqueue_rt) {
                    if (!pm_signal_queue_push(
                            coordinator->table, target_handle.slot, signo, si_code,
                            sender_pid, sender_uid, si_value)) {
                        if (queue_full != NULL) {
                            *queue_full = true;
                            return MICROS_PM_COORDINATOR_OK;
                        }
                    }
                } else if (sender_pid != 0 && (target->signals.pending & bit) == 0) {
                    (void)pm_signal_queue_push(
                        coordinator->table, target_handle.slot, signo, si_code,
                        sender_pid, sender_uid, si_value
                    );
                }
                target->signals.pending |= bit;
            }
            return deliver_pending_signals(
                coordinator, backend, backend_context, target_handle,
                target_is_pm_caller, target_died, orphan_witness
            );
        }
    }
    if (wakes_sigwait) {
        uint64_t wait_token = target->signals.sigsuspend_reply_token;
        bool had_timeout =
            (target->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) != 0;
        struct micros_ipc_message reply;
        micros_runtime_result_t rep_status;

        target->signals.flags &= (uint8_t)~(
            MICROS_PM_SIGNAL_FLAG_SIGWAIT | MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT
        );
        target->signals.sigsuspend_saved_mask = 0;
        target->signals.sigsuspend_reply_token = 0;
        if (had_timeout) {
            target->sleep_deadline_ns = 0;
            target->sleep_clock_id = 0;
            target->sleep_flags = 0;
            err = pm_timer_rearm_kernel(coordinator, backend, backend_context);
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        if (
            micros_pm_build_sigwait_result(
                MICROS_PM_RESULT_OK, signo, si_code, (uint32_t)sender_pid, sender_uid,
                si_value, &reply
            ) != MICROS_PM_MODEL_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        rep_status = backend->reply(backend_context, wait_token, &reply);
        if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        return MICROS_PM_COORDINATOR_OK;
    }
    if (micros_signal_default_action(signo) == MICROS_SIGNAL_DEFAULT_STOP
        && (target->signals.caught & bit) == 0 && (target->signals.ignored & bit) == 0) {
        target->signals.pending &= ~MICROS_SIGNAL_BIT(MICROS_SIGCONT);
        pm_signal_queue_discard_mask(
            coordinator->table, target_handle.slot, MICROS_SIGNAL_BIT(MICROS_SIGCONT)
        );
    }
    if (signal_is_discarded_on_post(coordinator->table, target_handle.slot, target, signo)) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (enqueue_rt) {
        if (!pm_signal_queue_push(
                coordinator->table, target_handle.slot, signo, si_code,
                sender_pid, sender_uid, si_value)) {
            if (queue_full != NULL) {
                *queue_full = true;
                return MICROS_PM_COORDINATOR_OK;
            }
        }
    } else if (
        sender_pid != 0
        && !micros_signal_is_uncatchable(signo)
        && (target->signals.pending & bit) == 0
    ) {
        (void)pm_signal_queue_push(
            coordinator->table, target_handle.slot, signo, si_code,
            sender_pid, sender_uid, si_value
        );
    }
    target->signals.pending |= bit;
    return deliver_pending_signals(
        coordinator, backend, backend_context, target_handle,
        target_is_pm_caller, target_died, orphan_witness
    );
}

enum micros_pm_coordinator_error pm_coordinator_post_group_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    bool target_is_pm_caller,
    bool *target_died,
    uint16_t *orphan_witness
)
{
    return pm_coordinator_post_signal_info(
        coordinator, backend, backend_context, target_handle, signo,
        MICROS_SI_USER, 0, 0, 0, false, target_is_pm_caller, NULL, target_died, orphan_witness
    );
}

enum micros_pm_coordinator_error pm_coordinator_post_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    bool target_is_pm_caller,
    bool *target_died
)
{
    return pm_coordinator_post_group_signal(coordinator, backend, backend_context, target_handle,
                                            signo, target_is_pm_caller, target_died, NULL);
}

uint32_t pm_signal_fault_cause_to_signo(int32_t cause_code)
{
    switch (cause_code) {
    case 0: /* INSTRUCTION_MISALIGNED */
    case 1: /* INSTRUCTION_ACCESS_FAULT */
    case 4: /* LOAD_ADDRESS_MISALIGNED */
    case 5: /* LOAD_ACCESS_FAULT */
    case 6: /* STORE_ADDRESS_MISALIGNED */
    case 7: /* STORE_ACCESS_FAULT */
        return MICROS_SIGBUS;
    case 2: /* ILLEGAL_INSTRUCTION */
        return MICROS_SIGILL;
    case 3: /* BREAKPOINT */
        return MICROS_SIGTRAP;
    case 12: /* INSTRUCTION_PAGE_FAULT */
    case 13: /* LOAD_PAGE_FAULT */
    case 15: /* STORE_PAGE_FAULT */
        return MICROS_SIGSEGV;
    default:
        return 0;
    }
}

bool pm_coordinator_try_deliver_fault_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    int32_t cause_code,
    enum micros_pm_coordinator_error *error_out
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *target = &table->records[target_handle.slot];
    uint32_t signo = pm_signal_fault_cause_to_signo(cause_code);
    uint64_t bit;
    const struct micros_pm_sigaction_entry *entry;
    struct micros_pm_signal_delivery delivery;
    micros_runtime_result_t status;

    *error_out = MICROS_PM_COORDINATOR_OK;
    if (signo == 0 || backend->signal_stage == NULL) {
        return false;
    }
    bit = MICROS_SIGNAL_BIT(signo);
    if ((target->signals.caught & bit) == 0 || (target->signals.mask & bit) != 0) {
        return false;
    }
    entry = pm_signal_find_handler(table, target_handle.slot, signo);
    if (entry == NULL) {
        *error_out = MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        return true;
    }
    delivery = (struct micros_pm_signal_delivery){
        .signo = signo,
        .flags = entry->flags,
        .handler_pc = entry->handler_pc,
        .restorer_pc = entry->restorer_pc,
        .saved_mask = target->signals.mask,
    };
    status = backend->signal_stage(backend_context, target->endpoint, &delivery);
    if (status == MICROS_SYSCALL_ABI_STATE) {
        return false;
    }
    if (status != MICROS_SYSCALL_ABI_OK) {
        *error_out = MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        return true;
    }
    target->signals.mask = (
        target->signals.mask
        | (uint64_t)entry->sa_mask
        | ((entry->flags & MICROS_SA_NODEFER) != 0 ? 0 : bit)
    ) & MICROS_SIGNAL_ALL_MASK & ~MICROS_SIGNAL_UNCATCHABLE_MASK;
    if ((entry->flags & MICROS_SA_RESETHAND) != 0) {
        pm_signal_reset_handler_to_default(table, target_handle.slot, signo);
    }
    return true;
}

static bool will_self_action_need_pre_reply_stop(
    const struct micros_pm_process_record *record,
    uint64_t pending_after
)
{
    uint64_t deliverable;
    uint32_t signo;
    uint64_t bit;

    if ((pending_after & MICROS_SIGNAL_BIT(MICROS_SIGKILL)) != 0 && !record->reaper) {
        return false;
    }
    deliverable = pending_after & ~record->signals.mask;
    signo = lowest_signal_bit(deliverable);
    if (signo == 0 || record->reaper) {
        return false;
    }
    bit = MICROS_SIGNAL_BIT(signo);
    return (record->signals.caught & bit) == 0
        && (record->signals.ignored & bit) == 0
        && micros_signal_default_action(signo) == MICROS_SIGNAL_DEFAULT_STOP;
}

bool pm_coordinator_self_post_will_stop(
    const struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
)
{
    const struct micros_pm_process_record *record = &table->records[slot];
    uint64_t bit = MICROS_SIGNAL_BIT(signo);

    if (pm_ptrace_is_traced(table, slot) && signo != MICROS_SIGKILL
        && (record->signals.mask & bit) == 0) {
        return true;
    }
    return !signal_is_discarded_on_post(table, slot, record, signo)
        && will_self_action_need_pre_reply_stop(record, record->signals.pending | bit);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static enum micros_pm_coordinator_error handle_kill(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_handle target = caller;
    uint64_t sender_pid = table->records[caller.slot].pid;
    uint32_t sender_uid = table->records[caller.slot].ruid;
    bool self_target = false;
    bool died = false;
    enum micros_pm_coordinator_error err;

    if (request->target_scope == MICROS_PM_KILL_TARGET_PGID) {
        uint64_t target_pgid = request->child_pid == 0
            ? table->records[caller.slot].pgid
            : pm_container_resolve_pgrp_for_caller(table, caller.slot, request->child_pid);
        struct micros_ipc_message ok_reply;
        bool consumed = false;
        uint32_t matched = 0;
        uint32_t permitted = 0;

        if (target_pgid == UINT64_MAX) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }

        if (
            micros_pm_build_result(
                MICROS_PM_MESSAGE_KILL, MICROS_PM_RESULT_OK,
                0, MICROS_PM_EXIT_NONE, 0, &ok_reply
            ) != MICROS_PM_MODEL_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        err = pm_job_post_signal_to_pgrp(
            coordinator, backend, backend_context, target_pgid, 0,
            request->signal_number, caller, request->reply_token, &ok_reply,
            true, &consumed, &matched, &permitted
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (matched == 0) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        if (permitted == 0) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_ACCESS,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        if (
            consumed
            || table->records[caller.slot].state != MICROS_PM_PROCESS_RUNNING
            || table->records[caller.slot].generation != caller.generation
        ) {
            pm_coordinator_no_reply_response(
                MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (request->target_scope == MICROS_PM_KILL_TARGET_ALL) {
        uint16_t slots[MICROS_PM_PROCESS_CAPACITY];
        uint32_t gens[MICROS_PM_PROCESS_CAPACITY];
        size_t count = 0;
        bool caller_included = false;
        uint32_t total = 0;
        uint32_t permitted = 0;
        const struct micros_pm_process_record *caller_rec_ro = &table->records[caller.slot];

        for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            const struct micros_pm_process_record *rec = &table->records[i];

            if (rec->reaper || pm_container_is_ns_init(table, i)
                || pm_container_visible_pid(table, caller.slot, i) == 0U
                || (rec->state != MICROS_PM_PROCESS_RUNNING
                && rec->state != MICROS_PM_PROCESS_EXITING
                && rec->state != MICROS_PM_PROCESS_ZOMBIE)) {
                continue;
            }
            ++total;
            if (!pm_cred_can_signal(caller_rec_ro, rec, request->signal_number)) {
                continue;
            }
            ++permitted;
            if (rec->state != MICROS_PM_PROCESS_RUNNING) {
                continue;
            }
            if (caller.slot == i && caller.generation == rec->generation) {
                caller_included = true;
                continue;
            }
            slots[count] = i;
            gens[count] = rec->generation;
            ++count;
        }
        if (total == 0) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        if (permitted == 0) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_ACCESS,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        if (request->signal_number != 0) {
            for (size_t k = 0; k < count; ++k) {
                struct micros_pm_process_record *rec = &table->records[slots[k]];
                struct micros_pm_process_handle h = {.slot = slots[k], .generation = gens[k]};

                if (rec->state != MICROS_PM_PROCESS_RUNNING || rec->generation != gens[k]) {
                    continue;
                }
                err = pm_coordinator_post_signal_info(
                    coordinator, backend, backend_context, h, request->signal_number,
                    MICROS_SI_USER, sender_pid, sender_uid, 0, false, false, NULL, &died, NULL
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
            }
            if (
                table->records[caller.slot].state != MICROS_PM_PROCESS_RUNNING
                || table->records[caller.slot].generation != caller.generation
            ) {
                pm_coordinator_no_reply_response(
                    MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            if (caller_included) {
                bool consumed = false;

                if (pm_coordinator_self_post_will_stop(coordinator->table, caller.slot, request->signal_number)) {
                    struct micros_ipc_message ok_reply;
                    micros_runtime_result_t rep_status;

                    if (
                        micros_pm_build_result(
                            MICROS_PM_MESSAGE_KILL, MICROS_PM_RESULT_OK,
                            0, MICROS_PM_EXIT_NONE, 0, &ok_reply
                        ) != MICROS_PM_MODEL_OK
                    ) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    rep_status = backend->reply(backend_context, request->reply_token, &ok_reply);
                    if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                    consumed = true;
                }
                err = pm_coordinator_post_signal_info(
                    coordinator, backend, backend_context, caller, request->signal_number,
                    MICROS_SI_USER, sender_pid, sender_uid, 0, false, true, NULL, &died, NULL
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                if (consumed || died) {
                    pm_coordinator_no_reply_response(
                        MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
                    );
                    return MICROS_PM_COORDINATOR_OK;
                }
            }
        }
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }

    if (request->child_pid == 0) {
        self_target = true;
    } else if (!pm_container_find_running_for_caller(table, caller.slot, request->child_pid, &target)) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    } else {
        self_target = pm_common_handles_equal(target, caller);
    }
    if (
        !self_target
        && !pm_cred_can_signal(
            &table->records[caller.slot], &table->records[target.slot], request->signal_number
        )
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_ACCESS,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        !self_target
        && table->container[caller.slot].pid_ns != 0U
        && pm_container_is_ns_init(table, target.slot)
        && (request->signal_number == MICROS_SIGKILL || request->signal_number == MICROS_SIGSTOP)
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (request->signal_number == 0) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (self_target) {
        bool will_stop = pm_coordinator_self_post_will_stop(
            coordinator->table, caller.slot, request->signal_number
        );

        if (will_stop) {
            struct micros_ipc_message ok_reply;
            micros_runtime_result_t rep_status;

            if (
                micros_pm_build_result(
                    MICROS_PM_MESSAGE_KILL, MICROS_PM_RESULT_OK,
                    0, MICROS_PM_EXIT_NONE, 0, &ok_reply
                ) != MICROS_PM_MODEL_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            rep_status = backend->reply(backend_context, request->reply_token, &ok_reply);
            if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            err = pm_coordinator_post_signal_info(
                coordinator, backend, backend_context, caller, request->signal_number,
                MICROS_SI_USER, sender_pid, sender_uid, 0, false, true, NULL, &died, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
            return MICROS_PM_COORDINATOR_OK;
        }
        err = pm_coordinator_post_signal_info(
            coordinator, backend, backend_context, caller, request->signal_number,
            MICROS_SI_USER, sender_pid, sender_uid, 0, false, true, NULL, &died, NULL
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (died) {
            pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
            return MICROS_PM_COORDINATOR_OK;
        }
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }

    sender_pid = pm_container_visible_pid(table, target.slot, caller.slot);
    err = pm_coordinator_post_signal_info(
        coordinator, backend, backend_context, target, request->signal_number,
        MICROS_SI_USER, sender_pid, sender_uid, 0, false, false, NULL, &died, NULL
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    if (
        table->records[caller.slot].state != MICROS_PM_PROCESS_RUNNING
        || table->records[caller.slot].generation != caller.generation
    ) {
        pm_coordinator_no_reply_response(
            MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_KILL, request->reply_token, MICROS_PM_RESULT_OK,
        0, MICROS_PM_EXIT_NONE, 0, response
    );
}

static enum micros_pm_coordinator_error handle_sigaction(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    uint32_t old_flags = 0;
    uint32_t old_disp = 0;
    uint64_t old_handler = 0;
    uint64_t old_restorer = 0;
    uint64_t old_mask = 0;
    enum micros_pm_result res;
    struct micros_pm_coordinator_response built;

    res = pm_signal_apply_sigaction(
        coordinator->table, caller.slot, request,
        &old_flags, &old_disp, &old_handler, &old_restorer, &old_mask
    );
    pm_common_zero_bytes(&built, sizeof(built));
    built.kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    built.reply_token = request->reply_token;
    if (
        micros_pm_build_sigaction_result(
            res,
            res == MICROS_PM_RESULT_OK ? old_flags : 0,
            res == MICROS_PM_RESULT_OK ? old_disp : 0,
            res == MICROS_PM_RESULT_OK ? old_handler : 0,
            res == MICROS_PM_RESULT_OK ? old_restorer : 0,
            res == MICROS_PM_RESULT_OK ? old_mask : 0,
            &built.message
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_copy_bytes(response, &built, sizeof(*response));
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error handle_sigprocmask(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    uint64_t old_mask = 0;
    uint64_t pending_mask = 0;
    struct micros_pm_coordinator_response built;
    struct micros_pm_process_record *rec = &coordinator->table->records[caller.slot];
    bool died = false;
    bool will_stop;
    enum micros_pm_coordinator_error err;

    pm_signal_apply_sigprocmask(
        coordinator->table, caller.slot, request->flags, request->signal_mask,
        &old_mask, &pending_mask
    );
    pm_common_zero_bytes(&built, sizeof(built));
    built.kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    built.reply_token = request->reply_token;
    if (
        micros_pm_build_sigprocmask_result(
            MICROS_PM_RESULT_OK, old_mask, pending_mask, &built.message
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    will_stop = will_self_action_need_pre_reply_stop(rec, rec->signals.pending);
    if (will_stop) {
        micros_runtime_result_t rep_status =
            backend->reply(backend_context, request->reply_token, &built.message);

        if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        err = pm_coordinator_deliver_pending_signals(
            coordinator, backend, backend_context, caller, true, &died
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
        return MICROS_PM_COORDINATOR_OK;
    }
    err = pm_coordinator_deliver_pending_signals(
        coordinator, backend, backend_context, caller, true, &died
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    if (died) {
        pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
        return MICROS_PM_COORDINATOR_OK;
    }
    pm_common_copy_bytes(response, &built, sizeof(*response));
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error handle_sigsuspend(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_process_record *rec = &coordinator->table->records[caller.slot];
    bool died = false;
    enum micros_pm_coordinator_error err;

    if (
        rec->wait.active
        || (rec->signals.flags & (MICROS_PM_SIGNAL_FLAG_SIGSUSPEND | MICROS_PM_SIGNAL_FLAG_SIGWAIT)) != 0
        || rec->sleep_reply_token != 0
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SIGSUSPEND, request->reply_token, MICROS_PM_RESULT_BUSY,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    rec->signals.sigsuspend_saved_mask = rec->signals.mask;
    rec->signals.sigsuspend_reply_token = request->reply_token;
    rec->signals.flags |= MICROS_PM_SIGNAL_FLAG_SIGSUSPEND;
    rec->signals.mask =
        request->signal_mask & MICROS_SIGNAL_ALL_MASK & ~MICROS_SIGNAL_UNCATCHABLE_MASK;

    err = pm_coordinator_deliver_pending_signals(
        coordinator, backend, backend_context, caller, true, &died
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    /* Whether blocked, immediately replied EINTR by deliver_pending_signals, or killed,
     * the caller is already handled without an additional outer reply. */
    pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error handle_sigqueue(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_handle target = {0};
    const struct micros_pm_process_record *caller_rec = &table->records[caller.slot];
    bool self_target = false;
    bool queue_full = false;
    bool died = false;
    enum micros_pm_coordinator_error err;

    if (!pm_container_find_running_for_caller(table, caller.slot, request->child_pid, &target)) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SIGQUEUE, request->reply_token, MICROS_PM_RESULT_NOT_FOUND,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    self_target = pm_common_handles_equal(target, caller);
    if (
        !self_target
        && !pm_cred_can_signal(
            caller_rec, &table->records[target.slot], request->signal_number
        )
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SIGQUEUE, request->reply_token, MICROS_PM_RESULT_ACCESS,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        !self_target
        && table->container[caller.slot].pid_ns != 0U
        && pm_container_is_ns_init(table, target.slot)
        && (request->signal_number == MICROS_SIGKILL || request->signal_number == MICROS_SIGSTOP)
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SIGQUEUE, request->reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (request->signal_number == 0) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SIGQUEUE, request->reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (self_target) {
        bool will_stop = pm_coordinator_self_post_will_stop(
            table, caller.slot, request->signal_number
        );

        if (will_stop) {
            bool needs_queue_slot =
                request->signal_number == MICROS_SIGCONT
                    ? (caller_rec->signals.caught & MICROS_SIGNAL_BIT(MICROS_SIGCONT)) != 0
                    : !signal_is_discarded_on_post(
                        table, caller.slot, caller_rec, request->signal_number
                    );
            struct micros_ipc_message ok_reply;
            micros_runtime_result_t rep_status;

            if (needs_queue_slot && !pm_signal_queue_has_space(table, caller.slot)) {
                return pm_coordinator_reply_response(
                    MICROS_PM_MESSAGE_SIGQUEUE, request->reply_token, MICROS_PM_RESULT_AGAIN,
                    0, MICROS_PM_EXIT_NONE, 0, response
                );
            }
            if (
                micros_pm_build_result(
                    MICROS_PM_MESSAGE_SIGQUEUE, MICROS_PM_RESULT_OK,
                    0, MICROS_PM_EXIT_NONE, 0, &ok_reply
                ) != MICROS_PM_MODEL_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            rep_status = backend->reply(backend_context, request->reply_token, &ok_reply);
            if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            err = pm_coordinator_post_signal_info(
                coordinator, backend, backend_context, caller,
                request->signal_number, request->exit_code,
                caller_rec->pid, caller_rec->ruid, request->time_val0,
                true, true, &queue_full, &died, NULL
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
            return MICROS_PM_COORDINATOR_OK;
        }
        err = pm_coordinator_post_signal_info(
            coordinator, backend, backend_context, caller,
            request->signal_number, request->exit_code,
            caller_rec->pid, caller_rec->ruid, request->time_val0,
            true, true, &queue_full, &died, NULL
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (died) {
            pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
            return MICROS_PM_COORDINATOR_OK;
        }
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_SIGQUEUE, request->reply_token,
            queue_full ? MICROS_PM_RESULT_AGAIN : MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }

    err = pm_coordinator_post_signal_info(
        coordinator, backend, backend_context, target,
        request->signal_number, request->exit_code,
        pm_container_visible_pid(table, target.slot, caller.slot),
        caller_rec->ruid, request->time_val0,
        true, false, &queue_full, &died, NULL
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    if (
        table->records[caller.slot].state != MICROS_PM_PROCESS_RUNNING
        || table->records[caller.slot].generation != caller.generation
    ) {
        pm_coordinator_no_reply_response(
            MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_SIGQUEUE, request->reply_token,
        queue_full ? MICROS_PM_RESULT_AGAIN : MICROS_PM_RESULT_OK,
        0, MICROS_PM_EXIT_NONE, 0, response
    );
}

static enum micros_pm_coordinator_error build_sigwait_reply(
    uint64_t reply_token,
    enum micros_pm_result res,
    uint32_t signo,
    int32_t si_code,
    uint32_t si_pid,
    uint32_t si_uid,
    uint64_t si_value,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_coordinator_response built;

    pm_common_zero_bytes(&built, sizeof(built));
    built.kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    built.reply_token = reply_token;
    if (
        micros_pm_build_sigwait_result(
            res, signo, si_code, si_pid, si_uid, si_value, &built.message
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_copy_bytes(response, &built, sizeof(*response));
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error handle_sigtimedwait(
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
    uint64_t wait_set =
        request->signal_mask & MICROS_SIGNAL_ALL_MASK & ~MICROS_SIGNAL_UNCATCHABLE_MASK;
    uint64_t ready_mask = rec->signals.pending & wait_set;
    bool has_timeout = (request->flags & MICROS_PM_SIGWAIT_HAS_TIMEOUT) != 0;

    if (
        rec->wait.active
        || (rec->signals.flags & (MICROS_PM_SIGNAL_FLAG_SIGSUSPEND | MICROS_PM_SIGNAL_FLAG_SIGWAIT)) != 0
        || rec->sleep_reply_token != 0
    ) {
        return build_sigwait_reply(
            request->reply_token, MICROS_PM_RESULT_BUSY, 0, 0, 0, 0, 0, response
        );
    }
    if (ready_mask != 0) {
        uint32_t signo = lowest_signal_bit(ready_mask);
        uint64_t bit = MICROS_SIGNAL_BIT(signo);
        int32_t q_code = MICROS_SI_USER;
        uint32_t q_pid = 0;
        uint32_t q_uid = 0;
        uint64_t q_val = 0;
        size_t q_idx = 0;

        if (pm_signal_queue_peek(
                table, caller.slot, signo, &q_code, &q_pid, &q_uid, &q_val, &q_idx)) {
            if (!pm_signal_queue_pop_index(table, caller.slot, signo, q_idx)) {
                rec->signals.pending &= ~bit;
            }
        } else {
            rec->signals.pending &= ~bit;
        }
        return build_sigwait_reply(
            request->reply_token, MICROS_PM_RESULT_OK, signo, q_code, q_pid, q_uid, q_val, response
        );
    }
    if (has_timeout && request->time_val0 == 0 && request->time_val1 == 0) {
        return build_sigwait_reply(
            request->reply_token, MICROS_PM_RESULT_AGAIN, 0, 0, 0, 0, 0, response
        );
    }
    uint64_t deadline_ns = 0;

    if (has_timeout) {
        struct micros_pm_clock_info info;
        uint64_t rel_ns = request->time_val0 * MICROS_CLOCK_NS_PER_SEC + request->time_val1;

        pm_common_zero_bytes(&info, sizeof(info));
        if (
            backend->clock_read == NULL
            || backend->clock_read(backend_context, 0, &info) != MICROS_SYSCALL_ABI_OK
            || info.version != MICROS_PM_CLOCK_INFO_VERSION
            || info.size != MICROS_PM_CLOCK_INFO_SIZE
            || info.boot_ns > (uint64_t)INT64_MAX
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        deadline_ns = UINT64_MAX - info.monotonic_ns < rel_ns
            ? UINT64_MAX : info.monotonic_ns + rel_ns;
    }
    rec->signals.sigsuspend_saved_mask = wait_set;
    rec->signals.sigsuspend_reply_token = request->reply_token;
    rec->signals.flags |= MICROS_PM_SIGNAL_FLAG_SIGWAIT;
    if (rec->signals.pending != 0) {
        bool died = false;
        enum micros_pm_coordinator_error flush_err = pm_coordinator_deliver_pending_signals(
            coordinator, backend, backend_context, caller, true, &died
        );

        if (flush_err != MICROS_PM_COORDINATOR_OK) {
            return flush_err;
        }
        if (
            died
            || rec->state != MICROS_PM_PROCESS_RUNNING
            || (rec->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) == 0
        ) {
            pm_coordinator_no_reply_response(
                MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
            );
            return MICROS_PM_COORDINATOR_OK;
        }
    }
    if (has_timeout) {
        enum micros_pm_coordinator_error err;

        rec->sleep_clock_id = MICROS_CLOCK_MONOTONIC;
        rec->sleep_flags = 0;
        rec->sleep_deadline_ns = deadline_ns;
        rec->signals.flags |= MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT;
        err = pm_timer_arm_kernel(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            rec->signals.flags &= (uint8_t)~(
                MICROS_PM_SIGNAL_FLAG_SIGWAIT | MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT
            );
            rec->signals.sigsuspend_saved_mask = 0;
            rec->signals.sigsuspend_reply_token = 0;
            rec->sleep_deadline_ns = 0;
            rec->sleep_clock_id = 0;
            rec->sleep_flags = 0;
            return err;
        }
    }
    pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error handle_sigreturn(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_process_record *rec = &coordinator->table->records[caller.slot];
    struct micros_pm_signal_return_result ret;
    micros_runtime_result_t status;
    bool died = false;
    enum micros_pm_coordinator_error err;

    pm_common_zero_bytes(&ret, sizeof(ret));
    status = backend->signal_return(backend_context, request->source, request->child_pid, &ret);
    if (status == MICROS_SYSCALL_ABI_MEMORY_FAULT || status == MICROS_SYSCALL_ABI_ARGUMENT) {
        bool deferred = false;

        if (rec->reaper) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_SIGRETURN, request->reply_token, MICROS_PM_RESULT_MALFORMED,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, caller, MICROS_SIGSEGV, &deferred
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
        return MICROS_PM_COORDINATOR_OK;
    }
    if (
        status != MICROS_SYSCALL_ABI_OK
        || ret.version != MICROS_PM_SIGNAL_RETURN_VERSION
        || ret.size != MICROS_PM_SIGNAL_RETURN_SIZE
        || ret.reserved[0] != 0
        || ret.reserved[1] != 0
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    rec->signals.mask =
        ret.saved_mask & MICROS_SIGNAL_ALL_MASK & ~MICROS_SIGNAL_UNCATCHABLE_MASK;
    err = pm_coordinator_deliver_pending_signals(
        coordinator, backend, backend_context, caller, true, &died
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_coordinator_flush_caller_signals(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle caller,
    uint64_t reply_token,
    const struct micros_ipc_message *reply_message,
    bool *reply_consumed
)
{
    struct micros_pm_process_record *rec = &coordinator->table->records[caller.slot];
    bool died = false;
    enum micros_pm_coordinator_error err;

    *reply_consumed = false;
    if (
        rec->state != MICROS_PM_PROCESS_RUNNING
        || rec->signals.pending == 0
        || rec->signals.deferred_kill_signal != 0
        || (rec->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (will_self_action_need_pre_reply_stop(rec, rec->signals.pending)) {
        micros_runtime_result_t rep_status =
            backend->reply(backend_context, reply_token, reply_message);

        if (rep_status != MICROS_SYSCALL_ABI_OK && !reply_failure_is_expected(rep_status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        *reply_consumed = true;
        return pm_coordinator_deliver_pending_signals(
            coordinator, backend, backend_context, caller, true, &died
        );
    }
    err = pm_coordinator_deliver_pending_signals(
        coordinator, backend, backend_context, caller, true, &died
    );
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    if (died) {
        *reply_consumed = true;
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_signal_request(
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
        || !signal_backend_is_complete(backend)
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
        if (message->type == MICROS_PM_MESSAGE_SIGACTION) {
            struct micros_pm_coordinator_response built;

            pm_common_zero_bytes(&built, sizeof(built));
            built.kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            built.reply_token = message->reply_token;
            if (micros_pm_build_sigaction_result(rejection, 0, 0, 0, 0, 0, &built.message)
                != MICROS_PM_MODEL_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            pm_common_copy_bytes(response, &built, sizeof(*response));
            return MICROS_PM_COORDINATOR_OK;
        }
        if (message->type == MICROS_PM_MESSAGE_SIGPROCMASK) {
            struct micros_pm_coordinator_response built;

            pm_common_zero_bytes(&built, sizeof(built));
            built.kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            built.reply_token = message->reply_token;
            if (micros_pm_build_sigprocmask_result(rejection, 0, 0, &built.message)
                != MICROS_PM_MODEL_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            pm_common_copy_bytes(response, &built, sizeof(*response));
            return MICROS_PM_COORDINATOR_OK;
        }
        if (message->type == MICROS_PM_MESSAGE_SIGTIMEDWAIT) {
            return build_sigwait_reply(
                message->reply_token, rejection, 0, 0, 0, 0, 0, response
            );
        }
        return pm_coordinator_reply_response(
            message->type, message->reply_token, rejection, 0, MICROS_PM_EXIT_NONE, 0, response
        );
    }

    {
        enum micros_pm_coordinator_error err;

        switch (request.type) {
        case MICROS_PM_MESSAGE_KILL:
            err = handle_kill(coordinator, backend, backend_context, &request, caller, response);
            break;
        case MICROS_PM_MESSAGE_SIGACTION:
            err = handle_sigaction(coordinator, &request, caller, response);
            break;
        case MICROS_PM_MESSAGE_SIGPROCMASK:
            err = handle_sigprocmask(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_SIGSUSPEND:
            err = handle_sigsuspend(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_SIGRETURN:
            err = handle_sigreturn(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_SIGQUEUE:
            err = handle_sigqueue(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_SIGTIMEDWAIT:
            err = handle_sigtimedwait(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        default:
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        return pm_service_drain_pending_restarts(coordinator, backend, backend_context);
    }
}
