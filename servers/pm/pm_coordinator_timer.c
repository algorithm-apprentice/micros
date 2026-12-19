#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

static void pm_tmr_write_u32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

static void pm_tmr_build_reply(
    uint32_t request_type,
    enum micros_pm_result result,
    uint32_t out_u32,
    uint64_t val0,
    uint64_t val1,
    struct micros_ipc_message *reply
)
{
    pm_common_zero_bytes(reply, sizeof(*reply));
    reply->type = MICROS_PM_MESSAGE_RESULT;
    pm_tmr_write_u32(&reply->payload[0], MICROS_PM_PROTOCOL_VERSION);
    pm_tmr_write_u32(&reply->payload[4], request_type);
    pm_tmr_write_u32(&reply->payload[8], (uint32_t)(int32_t)result);
    pm_tmr_write_u32(&reply->payload[12], out_u32);
    pm_common_write_u64_le(&reply->payload[16], val0);
    pm_common_write_u64_le(&reply->payload[24], val1);
}

static bool pm_tmr_reply_failure_expected(micros_runtime_result_t status)
{
    return (
        status == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || status == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING
        || status == MICROS_SYSCALL_ABI_REPLY_TOKEN
        || status == MICROS_SYSCALL_ABI_MEMORY_FAULT
    );
}

static uint64_t pm_tmr_realtime_ns(uint64_t monotonic_ns, int64_t offset_ns)
{
    if (offset_ns >= 0) {
        uint64_t off = (uint64_t)offset_ns;

        return UINT64_MAX - monotonic_ns < off ? UINT64_MAX : monotonic_ns + off;
    }
    {
        uint64_t neg = (uint64_t)(-(offset_ns + 1)) + 1U;

        return monotonic_ns >= neg ? monotonic_ns - neg : 0;
    }
}

static enum micros_pm_coordinator_error pm_tmr_read_clock(
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t endpoint,
    struct micros_pm_clock_info *info_out
)
{
    pm_common_zero_bytes(info_out, sizeof(*info_out));
    if (
        backend == NULL
        || backend->clock_read == NULL
        || backend->clock_read(backend_context, endpoint, info_out) != MICROS_SYSCALL_ABI_OK
        || info_out->version != MICROS_PM_CLOCK_INFO_VERSION
        || info_out->size != MICROS_PM_CLOCK_INFO_SIZE
        || info_out->boot_ns > (uint64_t)INT64_MAX
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error pm_tmr_sync_vfs_clock(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    int64_t vfs_offset_ns
)
{
    uint64_t sync_args[5] = {(uint64_t)vfs_offset_ns, 0, 0, 0, 0};
    struct micros_pm_coordinator_control_result sync_res;

    if (coordinator->bindings.vfs == MICROS_ENDPOINT_NONE || backend->call == NULL) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context, MICROS_VFS_CONTROL_SYNC_CLOCK,
            sync_args, &sync_res
        ) != MICROS_PM_COORDINATOR_OK
        || sync_res.result != MICROS_VFS_CONTROL_RESULT_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_sync_clock(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct micros_pm_clock_info info;
    int64_t off;
    int64_t boot;
    int64_t vfs_offset;
    enum micros_pm_coordinator_error err;

    if (coordinator == NULL || coordinator->table == NULL || backend == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    off = coordinator->table->realtime_offset_ns;
    boot = (int64_t)info.boot_ns;
    if (off < 0 && off < INT64_MIN + boot) {
        vfs_offset = INT64_MIN;
    } else {
        vfs_offset = off - boot;
    }
    return pm_tmr_sync_vfs_clock(coordinator, backend, backend_context, vfs_offset);
}

static uint64_t pm_tmr_remaining_ns(
    uint8_t clock_id,
    uint64_t deadline_ns,
    uint64_t mono_ns,
    uint64_t real_ns,
    bool *expired_out,
    uint64_t *overdue_out
)
{
    uint64_t now = clock_id == MICROS_CLOCK_REALTIME ? real_ns : mono_ns;

    if (deadline_ns <= now) {
        *expired_out = true;
        *overdue_out = now - deadline_ns;
        return 0;
    }
    *expired_out = false;
    *overdue_out = 0;
    return deadline_ns - now;
}

static uint8_t pm_tmr_effective_clock(const struct micros_pm_timer_entry *t)
{
    return (
        t->clock_id == MICROS_CLOCK_REALTIME
        && (t->flags & MICROS_PM_TIMER_FLAG_ABSTIME) != 0
    ) ? MICROS_CLOCK_REALTIME : MICROS_CLOCK_MONOTONIC;
}

static bool pm_tmr_any_expired(
    const struct micros_pm_table *table,
    uint64_t mono_ns,
    uint64_t real_ns
)
{
    for (size_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];
        bool expired = false;
        uint64_t overdue = 0;

        if (
            rec->state == MICROS_PM_PROCESS_RUNNING
            && (rec->sleep_reply_token != 0
                || (rec->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) != 0)
        ) {
            (void)pm_tmr_remaining_ns(
                rec->sleep_clock_id, rec->sleep_deadline_ns, mono_ns, real_ns, &expired, &overdue
            );
            if (expired) {
                return true;
            }
        }
    }
    for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
        const struct micros_pm_timer_entry *t = &table->timers[i];
        bool expired = false;
        uint64_t overdue = 0;

        if (
            t->owner_slot != 0
            && (t->flags & (MICROS_PM_TIMER_FLAG_ACTIVE | MICROS_PM_TIMER_FLAG_ARMED))
                == (MICROS_PM_TIMER_FLAG_ACTIVE | MICROS_PM_TIMER_FLAG_ARMED)
        ) {
            (void)pm_tmr_remaining_ns(
                pm_tmr_effective_clock(t), t->deadline_ns, mono_ns, real_ns, &expired, &overdue
            );
            if (expired) {
                return true;
            }
        }
    }
    return false;
}

static bool pm_tmr_has_cpu_itimer(const struct micros_pm_table *table)
{
    for (size_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        if (
            table->records[i].state == MICROS_PM_PROCESS_RUNNING
            && (table->ext[i].itimer_virt_deadline_ns != 0
                || table->ext[i].itimer_prof_deadline_ns != 0
                || table->ext[i].rlim_cpu_cur != MICROS_PM_RLIM_INFINITY
                || table->ext[i].rlim_cpu_max != MICROS_PM_RLIM_INFINITY)
        ) {
            return true;
        }
    }
    return false;
}

static uint64_t pm_tmr_sat_add(uint64_t a, uint64_t b)
{
    return UINT64_MAX - a < b ? UINT64_MAX : a + b;
}

static enum micros_pm_coordinator_error pm_tmr_sweep_cpu_itimers(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct micros_pm_table *table = coordinator->table;

    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        struct micros_pm_process_record *rec = &table->records[i];
        struct micros_pm_process_ext *ext = &table->ext[i];
        bool has_cpu_lim =
            ext->rlim_cpu_cur != MICROS_PM_RLIM_INFINITY
            || ext->rlim_cpu_max != MICROS_PM_RLIM_INFINITY;

        if (
            rec->state != MICROS_PM_PROCESS_RUNNING
            || (ext->itimer_virt_deadline_ns == 0
                && ext->itimer_prof_deadline_ns == 0
                && !has_cpu_lim)
        ) {
            continue;
        }
        pm_rusage_snapshot_process(table, backend, backend_context, i, rec->endpoint);
        if (ext->itimer_virt_deadline_ns != 0
            && ext->self_rusage.utime_ns >= ext->itimer_virt_deadline_ns) {
            if (ext->itimer_virt_interval_ns == 0) {
                ext->itimer_virt_deadline_ns = 0;
            } else {
                ext->itimer_virt_deadline_ns = pm_tmr_sat_add(
                    ext->self_rusage.utime_ns, ext->itimer_virt_interval_ns
                );
            }
            struct micros_pm_process_handle target = pm_common_record_handle(i, rec);
            bool died = false;
            enum micros_pm_coordinator_error err = pm_coordinator_post_signal(
                coordinator, backend, backend_context, target, MICROS_SIGVTALRM, false, &died
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            if (died || rec->state != MICROS_PM_PROCESS_RUNNING) {
                continue;
            }
        }
        uint64_t prof_ns = pm_tmr_sat_add(ext->self_rusage.utime_ns, ext->self_rusage.stime_ns);
        if (ext->itimer_prof_deadline_ns != 0 && prof_ns >= ext->itimer_prof_deadline_ns) {
            if (ext->itimer_prof_interval_ns == 0) {
                ext->itimer_prof_deadline_ns = 0;
            } else {
                ext->itimer_prof_deadline_ns = pm_tmr_sat_add(
                    prof_ns, ext->itimer_prof_interval_ns
                );
            }
            struct micros_pm_process_handle target = pm_common_record_handle(i, rec);
            bool died = false;
            enum micros_pm_coordinator_error err = pm_coordinator_post_signal(
                coordinator, backend, backend_context, target, MICROS_SIGPROF, false, &died
            );
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            if (died || rec->state != MICROS_PM_PROCESS_RUNNING) {
                continue;
            }
        }
        if (has_cpu_lim && rec->state == MICROS_PM_PROCESS_RUNNING) {
            uint64_t hard_sec = ext->rlim_cpu_max;
            bool hit_hard = false;

            if (hard_sec != MICROS_PM_RLIM_INFINITY) {
                uint64_t hard_ns = hard_sec > UINT64_MAX / MICROS_CLOCK_NS_PER_SEC
                    ? UINT64_MAX : hard_sec * MICROS_CLOCK_NS_PER_SEC;

                hit_hard = hard_sec == 0 ? (prof_ns > 0) : (prof_ns >= hard_ns);
            }
            if (hit_hard) {
                struct micros_pm_process_handle target = pm_common_record_handle(i, rec);
                bool died = false;
                enum micros_pm_coordinator_error err = pm_coordinator_post_signal(
                    coordinator, backend, backend_context, target, MICROS_SIGKILL, false, &died
                );
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                (void)died;
            } else if (ext->rlim_cpu_cur != MICROS_PM_RLIM_INFINITY) {
                uint64_t warn_sec = pm_tmr_sat_add(ext->rlim_cpu_cur, ext->rlim_cpu_warn_count);
                uint64_t warn_ns = warn_sec > UINT64_MAX / MICROS_CLOCK_NS_PER_SEC
                    ? UINT64_MAX : warn_sec * MICROS_CLOCK_NS_PER_SEC;
                bool hit_soft = warn_sec == 0 ? (prof_ns > 0) : (prof_ns >= warn_ns);

                if (hit_soft) {
                    uint64_t cur_sec = prof_ns / MICROS_CLOCK_NS_PER_SEC;
                    uint64_t next_warn_sec = cur_sec < UINT64_MAX ? cur_sec + 1U : UINT64_MAX;
                    struct micros_pm_process_handle target = pm_common_record_handle(i, rec);
                    bool died = false;
                    enum micros_pm_coordinator_error err;

                    ext->rlim_cpu_warn_count = next_warn_sec > ext->rlim_cpu_cur
                        ? next_warn_sec - ext->rlim_cpu_cur : 1U;
                    err = pm_coordinator_post_signal(
                        coordinator, backend, backend_context, target, MICROS_SIGXCPU, false, &died
                    );
                    if (err != MICROS_PM_COORDINATOR_OK) {
                        return err;
                    }
                    (void)died;
                }
            }
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error pm_tmr_arm_earliest(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t mono_ns,
    uint64_t real_ns,
    bool force_arm
)
{
    struct micros_pm_table *table = coordinator->table;
    bool has_next = false;
    uint64_t min_rem_ns = UINT64_MAX;
    uint64_t next_mono_ns = 0;

    for (size_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];
        bool expired = false;
        uint64_t overdue = 0;
        uint64_t rem;

        if (
            rec->state != MICROS_PM_PROCESS_RUNNING
            || (rec->sleep_reply_token == 0
                && (rec->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) == 0)
        ) {
            continue;
        }
        rem = pm_tmr_remaining_ns(
            rec->sleep_clock_id, rec->sleep_deadline_ns, mono_ns, real_ns, &expired, &overdue
        );
        if (!has_next || rem < min_rem_ns) {
            has_next = true;
            min_rem_ns = rem;
        }
    }
    for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
        const struct micros_pm_timer_entry *t = &table->timers[i];
        bool expired = false;
        uint64_t overdue = 0;
        uint64_t rem;

        if (
            t->owner_slot == 0
            || (t->flags & (MICROS_PM_TIMER_FLAG_ACTIVE | MICROS_PM_TIMER_FLAG_ARMED))
                != (MICROS_PM_TIMER_FLAG_ACTIVE | MICROS_PM_TIMER_FLAG_ARMED)
        ) {
            continue;
        }
        rem = pm_tmr_remaining_ns(
            pm_tmr_effective_clock(t), t->deadline_ns, mono_ns, real_ns, &expired, &overdue
        );
        if (!has_next || rem < min_rem_ns) {
            has_next = true;
            min_rem_ns = rem;
        }
    }
    if (pm_tmr_has_cpu_itimer(table)) {
        const uint64_t cpu_poll_ns = UINT64_C(5000000);

        if (!has_next || cpu_poll_ns < min_rem_ns) {
            has_next = true;
            min_rem_ns = cpu_poll_ns;
        }
    }
    if (
        coordinator->shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE
        && coordinator->shutdown_deadline_ns != 0
    ) {
        uint64_t rem = coordinator->shutdown_deadline_ns > mono_ns
            ? coordinator->shutdown_deadline_ns - mono_ns : 0;

        if (!has_next || rem < min_rem_ns) {
            has_next = true;
            min_rem_ns = rem;
        }
    }
    if (has_next) {
        next_mono_ns = UINT64_MAX - mono_ns < min_rem_ns ? UINT64_MAX : mono_ns + min_rem_ns;
        if (next_mono_ns == 0) {
            next_mono_ns = 1;
        }
    }
    if (force_arm || next_mono_ns != table->kernel_timer_deadline_ns) {
        if (backend->timer_arm == NULL
            || backend->timer_arm(backend_context, next_mono_ns) != MICROS_SYSCALL_ABI_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        table->kernel_timer_deadline_ns = next_mono_ns;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error pm_tmr_sweep_and_rearm(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    bool force_arm
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_clock_info info;
    uint64_t mono_ns;
    uint64_t real_ns;
    enum micros_pm_coordinator_error err;

    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    mono_ns = info.monotonic_ns;
    real_ns = pm_tmr_realtime_ns(mono_ns, table->realtime_offset_ns);
    {
        uint64_t saved_deadline = table->kernel_timer_deadline_ns;
        uint64_t saved_shutdown_deadline = coordinator->shutdown_deadline_ns;

        /* Suppress reentrant kernel timer re-arms while expired entries are still being swept. */
        table->kernel_timer_deadline_ns = 0;
        coordinator->shutdown_deadline_ns = 0;

        err = pm_tmr_sweep_cpu_itimers(coordinator, backend, backend_context);
        if (err != MICROS_PM_COORDINATOR_OK) {
            table->kernel_timer_deadline_ns = saved_deadline;
            coordinator->shutdown_deadline_ns = saved_shutdown_deadline;
            return err;
        }

        for (size_t step = 0; step < MICROS_PM_PROCESS_CAPACITY + MICROS_PM_TIMER_CAPACITY; ++step) {
            bool pick_is_timer = false;
            bool found = false;
            size_t pick_index = 0;
            uint64_t best_overdue = 0;

            for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
                const struct micros_pm_timer_entry *t = &table->timers[i];
                bool expired = false;
                uint64_t overdue = 0;

                if (
                    t->owner_slot == 0
                    || (t->flags & (MICROS_PM_TIMER_FLAG_ACTIVE | MICROS_PM_TIMER_FLAG_ARMED))
                        != (MICROS_PM_TIMER_FLAG_ACTIVE | MICROS_PM_TIMER_FLAG_ARMED)
                ) {
                    continue;
                }
                (void)pm_tmr_remaining_ns(
                    pm_tmr_effective_clock(t), t->deadline_ns, mono_ns, real_ns, &expired, &overdue
                );
                if (expired && (!found || overdue > best_overdue)) {
                    found = true;
                    pick_is_timer = true;
                    pick_index = i;
                    best_overdue = overdue;
                }
            }
            for (size_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
                const struct micros_pm_process_record *rec = &table->records[i];
                bool expired = false;
                uint64_t overdue = 0;

                if (
                    rec->state != MICROS_PM_PROCESS_RUNNING
                    || (rec->sleep_reply_token == 0
                        && (rec->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) == 0)
                ) {
                    continue;
                }
                (void)pm_tmr_remaining_ns(
                    rec->sleep_clock_id, rec->sleep_deadline_ns, mono_ns, real_ns, &expired,
                    &overdue
                );
                if (expired && (!found || overdue > best_overdue)) {
                    found = true;
                    pick_is_timer = false;
                    pick_index = i;
                    best_overdue = overdue;
                }
            }
            if (!found) {
                break;
            }
            if (pick_is_timer) {
                struct micros_pm_timer_entry *t = &table->timers[pick_index];
                uint16_t slot = (uint16_t)(t->owner_slot - 1U);
                uint32_t signo = t->signo;
                bool is_itimer = (t->flags & MICROS_PM_TIMER_FLAG_ITIMER_REAL) != 0;
                bool send_sig = (t->flags & MICROS_PM_TIMER_FLAG_SIGEV_NONE) == 0 && signo != 0;

                uint64_t t_sival = table->timer_sival[pick_index];

                if (t->interval_ns == 0) {
                    if (is_itimer) {
                        pm_common_zero_bytes(t, sizeof(*t));
                        table->timer_sival[pick_index] = 0;
                    } else {
                        t->flags &= (uint8_t)~(MICROS_PM_TIMER_FLAG_ARMED
                                               | MICROS_PM_TIMER_FLAG_ABSTIME);
                        t->deadline_ns = 0;
                        t->overruns = 0;
                    }
                } else {
                    uint64_t missed = best_overdue / t->interval_ns;
                    uint64_t periods = missed + 1U;

                    t->overruns = missed > (uint64_t)INT32_MAX
                        ? (uint32_t)INT32_MAX : (uint32_t)missed;
                    if (
                        periods == 0
                        || t->interval_ns > UINT64_MAX / periods
                        || t->deadline_ns > UINT64_MAX - periods * t->interval_ns
                    ) {
                        if (is_itimer) {
                            pm_common_zero_bytes(t, sizeof(*t));
                            table->timer_sival[pick_index] = 0;
                        } else {
                            t->flags &= (uint8_t)~(MICROS_PM_TIMER_FLAG_ARMED
                                                   | MICROS_PM_TIMER_FLAG_ABSTIME);
                            t->deadline_ns = 0;
                            t->interval_ns = 0;
                        }
                    } else {
                        t->deadline_ns += periods * t->interval_ns;
                    }
                }
                if (send_sig && table->records[slot].state == MICROS_PM_PROCESS_RUNNING) {
                    struct micros_pm_process_handle target =
                        pm_common_record_handle(slot, &table->records[slot]);
                    bool died = false;

                    if (is_itimer) {
                        err = pm_coordinator_post_signal(
                            coordinator, backend, backend_context, target, signo, false, &died
                        );
                    } else {
                        err = pm_coordinator_post_signal_info(
                            coordinator, backend, backend_context, target, signo,
                            MICROS_SI_TIMER, table->records[slot].pid, table->records[slot].ruid,
                            t_sival, true, false, NULL, &died, NULL
                        );
                    }
                    if (err != MICROS_PM_COORDINATOR_OK) {
                        table->kernel_timer_deadline_ns = saved_deadline;
                        if (coordinator->shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE) {
                            coordinator->shutdown_deadline_ns = saved_shutdown_deadline;
                        }
                        return err;
                    }
                    (void)died;
                }
            } else {
                struct micros_pm_process_record *rec = &table->records[pick_index];
                struct micros_ipc_message reply;
                micros_runtime_result_t status;
                uint64_t reply_token;

                if ((rec->signals.flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) != 0) {
                    reply_token = rec->signals.sigsuspend_reply_token;
                    rec->signals.flags &= (uint8_t)~(
                        MICROS_PM_SIGNAL_FLAG_SIGWAIT | MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT
                    );
                    rec->signals.sigsuspend_saved_mask = 0;
                    rec->signals.sigsuspend_reply_token = 0;
                    rec->sleep_deadline_ns = 0;
                    rec->sleep_clock_id = 0;
                    rec->sleep_flags = 0;
                    if (
                        micros_pm_build_sigwait_result(
                            MICROS_PM_RESULT_AGAIN, 0, 0, 0, 0, 0, &reply
                        ) != MICROS_PM_MODEL_OK
                    ) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                } else {
                    reply_token = rec->sleep_reply_token;
                    rec->sleep_reply_token = 0;
                    rec->sleep_deadline_ns = 0;
                    rec->sleep_clock_id = 0;
                    rec->sleep_flags = 0;
                    pm_tmr_build_reply(
                        MICROS_PM_MESSAGE_NANOSLEEP, MICROS_PM_RESULT_OK, 0, 0, 0, &reply
                    );
                }
                status = backend->reply(backend_context, reply_token, &reply);
                if (status != MICROS_SYSCALL_ABI_OK && !pm_tmr_reply_failure_expected(status)) {
                    table->kernel_timer_deadline_ns = saved_deadline;
                    if (coordinator->shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE) {
                        coordinator->shutdown_deadline_ns = saved_shutdown_deadline;
                    }
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            }
        }
        table->kernel_timer_deadline_ns = saved_deadline;
        if (coordinator->shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE) {
            coordinator->shutdown_deadline_ns = saved_shutdown_deadline;
        }
    }
    if (
        coordinator->shutdown_phase == MICROS_PM_SHUTDOWN_PHASE_GRACE
        && mono_ns >= coordinator->shutdown_deadline_ns
    ) {
        err = pm_shutdown_on_timer_tick(coordinator, backend, backend_context, mono_ns);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    return pm_tmr_arm_earliest(coordinator, backend, backend_context, mono_ns, real_ns, force_arm);
}

enum micros_pm_coordinator_error pm_timer_arm_kernel(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct micros_pm_clock_info info;
    uint64_t real_ns;
    enum micros_pm_coordinator_error err;

    if (backend == NULL || backend->clock_read == NULL || backend->timer_arm == NULL) {
        return MICROS_PM_COORDINATOR_OK;
    }
    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    real_ns = pm_tmr_realtime_ns(info.monotonic_ns, coordinator->table->realtime_offset_ns);
    return pm_tmr_arm_earliest(
        coordinator, backend, backend_context, info.monotonic_ns, real_ns, false
    );
}

enum micros_pm_coordinator_error pm_timer_rearm_kernel(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    struct micros_pm_clock_info info;
    uint64_t real_ns;
    enum micros_pm_coordinator_error err;

    if (
        (coordinator->table->kernel_timer_deadline_ns == 0
            && coordinator->shutdown_deadline_ns == 0)
        || backend == NULL
        || backend->clock_read == NULL
        || backend->timer_arm == NULL
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    real_ns = pm_tmr_realtime_ns(info.monotonic_ns, coordinator->table->realtime_offset_ns);
    return pm_tmr_arm_earliest(
        coordinator, backend, backend_context, info.monotonic_ns, real_ns, false
    );
}

enum micros_pm_coordinator_error pm_timer_interrupt_sleep(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *rec = &table->records[target.slot];
    uint64_t reply_token = rec->sleep_reply_token;
    uint64_t deadline_ns = rec->sleep_deadline_ns;
    uint8_t sleep_flags = rec->sleep_flags;
    uint64_t rem_sec = 0;
    uint64_t rem_nsec = 0;
    struct micros_ipc_message reply;
    micros_runtime_result_t status;

    if (reply_token == 0) {
        return MICROS_PM_COORDINATOR_OK;
    }
    rec->sleep_reply_token = 0;
    rec->sleep_deadline_ns = 0;
    rec->sleep_clock_id = 0;
    rec->sleep_flags = 0;

    if (sleep_flags == 0 && backend->clock_read != NULL) {
        struct micros_pm_clock_info info;
        enum micros_pm_coordinator_error err = pm_tmr_read_clock(backend, backend_context, 0, &info);

        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (deadline_ns > info.monotonic_ns) {
            uint64_t rem_ns = deadline_ns - info.monotonic_ns;

            rem_sec = rem_ns / MICROS_CLOCK_NS_PER_SEC;
            rem_nsec = rem_ns % MICROS_CLOCK_NS_PER_SEC;
        }
    }
    pm_tmr_build_reply(
        MICROS_PM_MESSAGE_NANOSLEEP, MICROS_PM_RESULT_INTERRUPTED, 0, rem_sec, rem_nsec, &reply
    );
    status = backend->reply(backend_context, reply_token, &reply);
    if (status != MICROS_SYSCALL_ABI_OK && !pm_tmr_reply_failure_expected(status)) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return pm_timer_rearm_kernel(coordinator, backend, backend_context);
}

enum micros_pm_coordinator_error micros_pm_coordinator_timer_tick(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    if (coordinator == NULL || backend == NULL || backend->reply == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (!coordinator->table->runtime_enabled) {
        return MICROS_PM_COORDINATOR_OK;
    }
    /* Kernel disarmed its one-shot timer on firing; clear our cached mirror and sweep/re-arm. */
    coordinator->table->kernel_timer_deadline_ns = 0;
    {
        enum micros_pm_coordinator_error err =
            pm_tmr_sweep_and_rearm(coordinator, backend, backend_context, true);

        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
    }
    return pm_service_drain_pending_restarts(coordinator, backend, backend_context);
}

static struct micros_pm_timer_entry *pm_tmr_find(
    struct micros_pm_table *table,
    uint16_t slot,
    uint16_t timer_id,
    bool is_itimer
)
{
    uint16_t owner = (uint16_t)(slot + 1U);

    for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
        struct micros_pm_timer_entry *t = &table->timers[i];

        if (t->owner_slot != owner) {
            continue;
        }
        if (is_itimer && (t->flags & MICROS_PM_TIMER_FLAG_ITIMER_REAL) != 0) {
            return t;
        }
        if (!is_itimer && (t->flags & MICROS_PM_TIMER_FLAG_ITIMER_REAL) == 0
            && t->timer_id == timer_id) {
            return t;
        }
    }
    return NULL;
}

static struct micros_pm_timer_entry *pm_tmr_alloc(struct micros_pm_table *table)
{
    for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
        if (table->timers[i].owner_slot == 0) {
            return &table->timers[i];
        }
    }
    return NULL;
}

static uint16_t pm_tmr_alloc_id(struct micros_pm_table *table, uint16_t slot)
{
    for (uint32_t attempt = 0; attempt < UINT16_MAX; ++attempt) {
        uint16_t cand = (uint16_t)(table->next_timer_id + 1U);

        if (cand == 0) {
            cand = 1;
        }
        table->next_timer_id = cand;
        if (pm_tmr_find(table, slot, cand, false) == NULL) {
            return cand;
        }
    }
    return 0;
}

static const struct micros_pm_process_record *pm_tmr_find_running_pid(
    const struct micros_pm_table *table,
    uint16_t caller_slot,
    uint32_t pid
)
{
    for (size_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (rec->state == MICROS_PM_PROCESS_RUNNING
            && pm_container_visible_pid(table, caller_slot, (uint16_t)i) == (uint64_t)pid) {
            return rec;
        }
    }
    return NULL;
}

static enum micros_pm_coordinator_error pm_tmr_handle_clock(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *proc = &table->records[caller.slot];
    struct micros_pm_clock_info info;
    uint32_t clock_id = request->time_arg0;
    enum micros_pm_coordinator_error err;

    if (request->flags == MICROS_PM_CLOCK_GETCPUCLOCKID) {
        const struct micros_pm_process_record *target =
            clock_id == 0U ? proc : pm_tmr_find_running_pid(table, caller.slot, clock_id);

        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        if (target == NULL) {
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_NOT_FOUND, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        if (target != proc && !pm_cred_can_signal(proc, target, 0)) {
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_ACCESS, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        uint16_t tslot = (uint16_t)(target - table->records);
        uint64_t vis_pid = pm_container_visible_pid(table, caller.slot, tslot);
        if (vis_pid == 0 || vis_pid > MICROS_CLOCK_ID_MASK) {
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_MALFORMED, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_CLOCK,
            MICROS_PM_RESULT_OK,
            MICROS_CLOCK_PID_TAG | (uint32_t)vis_pid,
            0,
            0,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    if (request->flags == MICROS_PM_CLOCK_GETRES) {
        if ((clock_id & MICROS_CLOCK_TAG_MASK) == MICROS_CLOCK_PID_TAG) {
            const struct micros_pm_process_record *target =
                pm_tmr_find_running_pid(table, caller.slot, clock_id & MICROS_CLOCK_ID_MASK);

            if (target == NULL || (target != proc && !pm_cred_can_signal(proc, target, 0))) {
                response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
                response->reply_token = request->reply_token;
                pm_tmr_build_reply(
                    MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_MALFORMED, 0, 0, 0,
                    &response->message
                );
                return MICROS_PM_COORDINATOR_OK;
            }
        }
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_OK, 0, 0, MICROS_CLOCK_RESOLUTION_NS,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    if (request->flags == MICROS_PM_CLOCK_GETTIME) {
        micros_endpoint_t ep = 0;
        uint64_t ns;

        if ((clock_id & MICROS_CLOCK_TAG_MASK) == MICROS_CLOCK_PID_TAG) {
            const struct micros_pm_process_record *target =
                pm_tmr_find_running_pid(table, caller.slot, clock_id & MICROS_CLOCK_ID_MASK);

            if (target == NULL || (target != proc && !pm_cred_can_signal(proc, target, 0))) {
                response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
                response->reply_token = request->reply_token;
                pm_tmr_build_reply(
                    MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_MALFORMED, 0, 0, 0,
                    &response->message
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            ep = target->endpoint;
        } else if (
            clock_id == MICROS_CLOCK_PROCESS_CPUTIME_ID
            || clock_id == MICROS_CLOCK_THREAD_CPUTIME_ID
        ) {
            ep = proc->endpoint;
        }
        err = pm_tmr_read_clock(backend, backend_context, ep, &info);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (clock_id == MICROS_CLOCK_REALTIME) {
            ns = pm_tmr_realtime_ns(info.monotonic_ns, table->realtime_offset_ns);
        } else if (clock_id == MICROS_CLOCK_MONOTONIC) {
            ns = info.monotonic_ns;
        } else {
            ns = info.process_cpu_ns;
        }
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_OK, 0,
            ns / MICROS_CLOCK_NS_PER_SEC, ns % MICROS_CLOCK_NS_PER_SEC,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    /* CLOCK_SETTIME (CLOCK_REALTIME only, validated in pm_protocol.c). */
    if (proc->euid != MICROS_CRED_UID_ROOT) {
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_ACCESS, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    {
        uint64_t target_ns = request->time_val0 * MICROS_CLOCK_NS_PER_SEC + request->time_val1;
        uint64_t mono_ns = info.monotonic_ns;
        uint64_t real_ns;
        struct micros_ipc_message ok_reply;

        if (mono_ns > (uint64_t)INT64_MAX || info.boot_ns > (uint64_t)INT64_MAX - mono_ns) {
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request->reply_token;
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_MALFORMED, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        table->realtime_offset_ns = (int64_t)target_ns - (int64_t)mono_ns;
        err = pm_tmr_sync_vfs_clock(
            coordinator, backend, backend_context,
            (int64_t)target_ns - (int64_t)(mono_ns + info.boot_ns)
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        real_ns = pm_tmr_realtime_ns(mono_ns, table->realtime_offset_ns);
        pm_tmr_build_reply(MICROS_PM_MESSAGE_CLOCK, MICROS_PM_RESULT_OK, 0, 0, 0, &ok_reply);
        if (pm_tmr_any_expired(table, mono_ns, real_ns)) {
            micros_runtime_result_t status =
                backend->reply(backend_context, request->reply_token, &ok_reply);

            if (status != MICROS_SYSCALL_ABI_OK && !pm_tmr_reply_failure_expected(status)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            err = pm_tmr_sweep_and_rearm(coordinator, backend, backend_context, false);
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            pm_coordinator_no_reply_response(
                MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        err = pm_tmr_arm_earliest(coordinator, backend, backend_context, mono_ns, real_ns, false);
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_common_copy_bytes(&response->message, &ok_reply, sizeof(response->message));
        return MICROS_PM_COORDINATOR_OK;
    }
}

static enum micros_pm_coordinator_error pm_tmr_handle_nanosleep(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_process_record *proc = &table->records[caller.slot];
    struct micros_pm_clock_info info;
    uint32_t req_clock = request->flags;
    uint32_t sleep_flags = request->time_arg0;
    uint64_t target_ns = request->time_val0 * MICROS_CLOCK_NS_PER_SEC + request->time_val1;
    uint64_t mono_ns;
    uint64_t real_ns;
    uint64_t deadline_ns;
    uint8_t stored_clock;
    enum micros_pm_coordinator_error err;

    if (
        proc->wait.active
        || (proc->signals.flags & (MICROS_PM_SIGNAL_FLAG_SIGSUSPEND | MICROS_PM_SIGNAL_FLAG_SIGWAIT)) != 0
        || proc->sleep_reply_token != 0
    ) {
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_NANOSLEEP, MICROS_PM_RESULT_STATE, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    mono_ns = info.monotonic_ns;
    real_ns = pm_tmr_realtime_ns(mono_ns, table->realtime_offset_ns);
    if (sleep_flags == 0) {
        if (target_ns == 0) {
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request->reply_token;
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_NANOSLEEP, MICROS_PM_RESULT_OK, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        stored_clock = MICROS_CLOCK_MONOTONIC;
        deadline_ns = UINT64_MAX - mono_ns < target_ns ? UINT64_MAX : mono_ns + target_ns;
    } else {
        uint64_t now_clock = req_clock == MICROS_CLOCK_REALTIME ? real_ns : mono_ns;

        if (target_ns <= now_clock) {
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request->reply_token;
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_NANOSLEEP, MICROS_PM_RESULT_OK, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        stored_clock = (uint8_t)req_clock;
        deadline_ns = target_ns;
    }
    proc->sleep_reply_token = request->reply_token;
    proc->sleep_deadline_ns = deadline_ns;
    proc->sleep_clock_id = stored_clock;
    proc->sleep_flags = (uint8_t)sleep_flags;
    if (proc->signals.pending != 0) {
        bool died = false;

        err = pm_coordinator_deliver_pending_signals(
            coordinator, backend, backend_context, caller, true, &died
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (died || proc->state != MICROS_PM_PROCESS_RUNNING || proc->sleep_reply_token == 0) {
            pm_coordinator_no_reply_response(
                MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
            );
            return MICROS_PM_COORDINATOR_OK;
        }
    }
    err = pm_tmr_arm_earliest(coordinator, backend, backend_context, mono_ns, real_ns, false);
    if (err != MICROS_PM_COORDINATOR_OK) {
        proc->sleep_reply_token = 0;
        proc->sleep_deadline_ns = 0;
        proc->sleep_clock_id = 0;
        proc->sleep_flags = 0;
        return err;
    }
    pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED, response);
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error pm_tmr_handle_itimer(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_clock_info info;
    struct micros_pm_timer_entry *entry;
    uint64_t mono_ns;
    uint64_t real_ns;
    uint64_t old_rem = 0;
    uint64_t old_int = 0;
    enum micros_pm_coordinator_error err;

    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    mono_ns = info.monotonic_ns;
    real_ns = pm_tmr_realtime_ns(mono_ns, table->realtime_offset_ns);
    if (request->time_arg0 == MICROS_ITIMER_VIRTUAL || request->time_arg0 == MICROS_ITIMER_PROF) {
        struct micros_pm_process_record *proc = &table->records[caller.slot];
        struct micros_pm_process_ext *ext = &table->ext[caller.slot];
        bool is_prof = request->time_arg0 == MICROS_ITIMER_PROF;
        uint64_t *dl = is_prof ? &ext->itimer_prof_deadline_ns : &ext->itimer_virt_deadline_ns;
        uint64_t *iv = is_prof ? &ext->itimer_prof_interval_ns : &ext->itimer_virt_interval_ns;
        uint64_t cur_ns;

        pm_rusage_snapshot_process(table, backend, backend_context, caller.slot, proc->endpoint);
        cur_ns = is_prof
            ? pm_tmr_sat_add(ext->self_rusage.utime_ns, ext->self_rusage.stime_ns)
            : ext->self_rusage.utime_ns;
        if (*dl != 0) {
            old_rem = *dl > cur_ns ? (*dl - cur_ns) : 0;
            old_int = *iv;
        }
        if (request->flags == MICROS_PM_ITIMER_SET) {
            if (request->time_val0 == 0) {
                *dl = 0;
                *iv = 0;
            } else {
                *dl = pm_tmr_sat_add(cur_ns, request->time_val0);
                if (*dl == 0) {
                    *dl = 1;
                }
                *iv = request->time_val1;
            }
            err = pm_tmr_arm_earliest(coordinator, backend, backend_context, mono_ns, real_ns, false);
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_ITIMER, MICROS_PM_RESULT_OK, 0, old_rem, old_int, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    entry = pm_tmr_find(table, caller.slot, 0, true);
    if (entry != NULL && (entry->flags & MICROS_PM_TIMER_FLAG_ARMED) != 0) {
        bool expired = false;
        uint64_t overdue = 0;

        old_rem = pm_tmr_remaining_ns(
            entry->clock_id, entry->deadline_ns, mono_ns, real_ns, &expired, &overdue
        );
        old_int = entry->interval_ns;
    }
    if (request->flags == MICROS_PM_ITIMER_GET) {
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_ITIMER, MICROS_PM_RESULT_OK, 0, old_rem, old_int, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    if (request->time_val0 == 0) {
        if (entry != NULL) {
            pm_common_zero_bytes(entry, sizeof(*entry));
        }
    } else {
        if (entry == NULL) {
            entry = pm_tmr_alloc(table);
            if (entry == NULL) {
                response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
                response->reply_token = request->reply_token;
                pm_tmr_build_reply(
                    MICROS_PM_MESSAGE_ITIMER, MICROS_PM_RESULT_NO_SPACE, 0, 0, 0,
                    &response->message
                );
                return MICROS_PM_COORDINATOR_OK;
            }
        }
        *entry = (struct micros_pm_timer_entry){
            .owner_slot = (uint16_t)(caller.slot + 1U),
            .clock_id = MICROS_CLOCK_MONOTONIC,
            .signo = MICROS_SIGALRM,
            .flags = (uint8_t)(
                MICROS_PM_TIMER_FLAG_ACTIVE
                | MICROS_PM_TIMER_FLAG_ARMED
                | MICROS_PM_TIMER_FLAG_ITIMER_REAL
            ),
            .timer_id = 0,
            .overruns = 0,
            .deadline_ns = UINT64_MAX - mono_ns < request->time_val0
                ? UINT64_MAX : mono_ns + request->time_val0,
            .interval_ns = request->flags == MICROS_PM_ITIMER_ALARM ? 0 : request->time_val1,
        };
    }
    err = pm_tmr_arm_earliest(coordinator, backend, backend_context, mono_ns, real_ns, false);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = request->reply_token;
    pm_tmr_build_reply(
        MICROS_PM_MESSAGE_ITIMER, MICROS_PM_RESULT_OK, 0, old_rem, old_int, &response->message
    );
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error pm_tmr_handle_posix_timer(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_request *request,
    struct micros_pm_process_handle caller,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_table *table = coordinator->table;
    struct micros_pm_clock_info info;
    struct micros_pm_timer_entry *entry;
    uint64_t mono_ns;
    uint64_t real_ns;
    enum micros_pm_coordinator_error err;

    if (request->flags == MICROS_PM_TIMER_CREATE) {
        uint16_t new_id;
        uint8_t flags = MICROS_PM_TIMER_FLAG_ACTIVE;
        uint8_t signo;

        entry = pm_tmr_alloc(table);
        if (entry == NULL) {
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request->reply_token;
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_NO_SPACE, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        new_id = pm_tmr_alloc_id(table, caller.slot);
        if (new_id == 0) {
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request->reply_token;
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_NO_SPACE, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        if (request->time_arg1 == MICROS_TIMER_SIGEV_NONE) {
            flags |= MICROS_PM_TIMER_FLAG_SIGEV_NONE;
            signo = 0;
        } else {
            signo = (uint8_t)(request->time_arg1 == 0 ? MICROS_SIGALRM : request->time_arg1);
        }
        *entry = (struct micros_pm_timer_entry){
            .owner_slot = (uint16_t)(caller.slot + 1U),
            .clock_id = (uint8_t)request->time_arg0,
            .signo = signo,
            .flags = flags,
            .timer_id = new_id,
        };
        table->timer_sival[entry - table->timers] = request->time_val1;
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_OK, new_id, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    entry = pm_tmr_find(table, caller.slot, (uint16_t)request->time_arg0, false);
    if (entry == NULL) {
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_NOT_FOUND, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    if (request->flags == MICROS_PM_TIMER_GETOVERRUN) {
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_OK, entry->overruns, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    if (request->flags == MICROS_PM_TIMER_DELETE) {
        bool was_armed = (entry->flags & MICROS_PM_TIMER_FLAG_ARMED) != 0;

        table->timer_sival[entry - table->timers] = 0;
        pm_common_zero_bytes(entry, sizeof(*entry));
        if (was_armed) {
            err = pm_timer_rearm_kernel(coordinator, backend, backend_context);
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request->reply_token;
        pm_tmr_build_reply(
            MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_OK, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    err = pm_tmr_read_clock(backend, backend_context, 0, &info);
    if (err != MICROS_PM_COORDINATOR_OK) {
        return err;
    }
    mono_ns = info.monotonic_ns;
    real_ns = pm_tmr_realtime_ns(mono_ns, table->realtime_offset_ns);
    {
        uint64_t old_rem = 0;
        uint64_t old_int = 0;

        if ((entry->flags & MICROS_PM_TIMER_FLAG_ARMED) != 0) {
            bool expired = false;
            uint64_t overdue = 0;

            old_rem = pm_tmr_remaining_ns(
                pm_tmr_effective_clock(entry), entry->deadline_ns, mono_ns, real_ns,
                &expired, &overdue
            );
            old_int = entry->interval_ns;
        }
        if (request->flags == MICROS_PM_TIMER_GETTIME) {
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request->reply_token;
            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_OK, 0, old_rem, old_int,
                &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        /* TIMER_SETTIME */
        entry->overruns = 0;
        if (request->time_val0 == 0) {
            entry->flags &= (uint8_t)~(MICROS_PM_TIMER_FLAG_ARMED | MICROS_PM_TIMER_FLAG_ABSTIME);
            entry->deadline_ns = 0;
            entry->interval_ns = 0;
        } else {
            entry->flags |= MICROS_PM_TIMER_FLAG_ARMED;
            entry->interval_ns = request->time_val1;
            if ((request->time_arg1 & MICROS_TIMER_ABSTIME) != 0) {
                entry->flags |= MICROS_PM_TIMER_FLAG_ABSTIME;
                entry->deadline_ns = request->time_val0;
            } else {
                /* Relative timers always track CLOCK_MONOTONIC per POSIX clock_settime rules. */
                entry->flags &= (uint8_t)~MICROS_PM_TIMER_FLAG_ABSTIME;
                entry->deadline_ns = UINT64_MAX - mono_ns < request->time_val0
                    ? UINT64_MAX : mono_ns + request->time_val0;
            }
        }
        {
            struct micros_ipc_message ok_reply;

            pm_tmr_build_reply(
                MICROS_PM_MESSAGE_TIMER, MICROS_PM_RESULT_OK, 0, old_rem, old_int, &ok_reply
            );
            if (pm_tmr_any_expired(table, mono_ns, real_ns)) {
                micros_runtime_result_t status =
                    backend->reply(backend_context, request->reply_token, &ok_reply);

                if (status != MICROS_SYSCALL_ABI_OK && !pm_tmr_reply_failure_expected(status)) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                err = pm_tmr_sweep_and_rearm(coordinator, backend, backend_context, false);
                if (err != MICROS_PM_COORDINATOR_OK) {
                    return err;
                }
                pm_coordinator_no_reply_response(
                    MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            err = pm_tmr_arm_earliest(coordinator, backend, backend_context, mono_ns, real_ns, false);
            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request->reply_token;
            pm_common_copy_bytes(&response->message, &ok_reply, sizeof(response->message));
            return MICROS_PM_COORDINATOR_OK;
        }
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_timer_request(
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
        coordinator == NULL
        || backend == NULL
        || backend->reply == NULL
        || message == NULL
        || response == NULL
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
        case MICROS_PM_MESSAGE_CLOCK:
            err = pm_tmr_handle_clock(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_NANOSLEEP:
            err = pm_tmr_handle_nanosleep(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_ITIMER:
            err = pm_tmr_handle_itimer(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        case MICROS_PM_MESSAGE_TIMER:
            err = pm_tmr_handle_posix_timer(
                coordinator, backend, backend_context, &request, caller, response
            );
            break;
        default:
            return pm_coordinator_reply_response(
                message->type, message->reply_token, MICROS_PM_RESULT_BAD_TYPE,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        return pm_service_drain_pending_restarts(coordinator, backend, backend_context);
    }
}
