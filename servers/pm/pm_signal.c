#include "servers/pm/pm_internal.h"

#include "micros/user_address_space.h"

static bool signal_user_pc_is_valid(uint64_t pc)
{
    return pc >= MICROS_USER_VIRTUAL_BASE
        && pc < MICROS_USER_VIRTUAL_END
        && (pc % 2U) == 0;
}

static struct micros_pm_sigaction_entry *find_handler_mutable(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
)
{
    uint16_t owner = (uint16_t)(slot + 1U);

    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        if (table->signal_handlers[i].owner_slot == owner
            && table->signal_handlers[i].signo == signo) {
            return &table->signal_handlers[i];
        }
    }
    return NULL;
}

static struct micros_pm_sigaction_entry *find_free_handler_slot(
    struct micros_pm_table *table
)
{
    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        if (table->signal_handlers[i].owner_slot == 0) {
            return &table->signal_handlers[i];
        }
    }
    return NULL;
}

void pm_signal_clear_process(struct micros_pm_table *table, uint16_t slot)
{
    uint16_t owner = (uint16_t)(slot + 1U);

    pm_common_zero_bytes(&table->records[slot].signals, sizeof(table->records[slot].signals));
    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        if (table->signal_handlers[i].owner_slot == owner) {
            pm_common_zero_bytes(&table->signal_handlers[i], sizeof(table->signal_handlers[i]));
        }
    }
    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        if (table->sigqueue[i].owner_slot == owner) {
            pm_common_zero_bytes(&table->sigqueue[i], sizeof(table->sigqueue[i]));
        }
    }
}

void pm_signal_reset_on_exec(struct micros_pm_table *table, uint16_t slot)
{
    struct micros_pm_signal_state *signals = &table->records[slot].signals;
    uint16_t owner = (uint16_t)(slot + 1U);
    bool reset_chld = (signals->caught & MICROS_SIGNAL_BIT(MICROS_SIGCHLD)) != 0;

    signals->caught = 0;
    signals->sigsuspend_saved_mask = 0;
    signals->sigsuspend_reply_token = 0;
    signals->flags = reset_chld ? 0 : (uint8_t)(signals->flags & MICROS_PM_SIGNAL_FLAG_NOCLDSTOP);
    signals->stop_signal = 0;
    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        if (table->signal_handlers[i].owner_slot == owner) {
            pm_common_zero_bytes(&table->signal_handlers[i], sizeof(table->signal_handlers[i]));
        }
    }
}

bool pm_signal_can_fork(const struct micros_pm_table *table, uint16_t parent_slot)
{
    uint16_t owner = (uint16_t)(parent_slot + 1U);
    size_t needed = 0;
    size_t available = 0;

    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        if (table->signal_handlers[i].owner_slot == owner) {
            ++needed;
        } else if (table->signal_handlers[i].owner_slot == 0) {
            ++available;
        }
    }
    return available >= needed;
}

void pm_signal_inherit_on_fork(
    struct micros_pm_table *table,
    uint16_t parent_slot,
    uint16_t child_slot
)
{
    const struct micros_pm_signal_state *parent_sig = &table->records[parent_slot].signals;
    struct micros_pm_signal_state *child_sig = &table->records[child_slot].signals;
    uint16_t parent_owner = (uint16_t)(parent_slot + 1U);
    uint16_t child_owner = (uint16_t)(child_slot + 1U);

    pm_common_zero_bytes(child_sig, sizeof(*child_sig));
    child_sig->mask = parent_sig->mask;
    child_sig->ignored = parent_sig->ignored;
    child_sig->caught = parent_sig->caught;
    child_sig->flags = (uint8_t)(parent_sig->flags & MICROS_PM_SIGNAL_FLAG_NOCLDSTOP);
    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        if (table->signal_handlers[i].owner_slot == parent_owner) {
            struct micros_pm_sigaction_entry *dest = find_free_handler_slot(table);

            if (dest != NULL) {
                *dest = table->signal_handlers[i];
                dest->owner_slot = child_owner;
            }
        }
    }
}

const struct micros_pm_sigaction_entry *pm_signal_find_handler(
    const struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
)
{
    uint16_t owner = (uint16_t)(slot + 1U);

    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        if (table->signal_handlers[i].owner_slot == owner
            && table->signal_handlers[i].signo == signo) {
            return &table->signal_handlers[i];
        }
    }
    return NULL;
}

void pm_signal_reset_handler_to_default(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
)
{
    uint64_t bit = MICROS_SIGNAL_BIT(signo);
    struct micros_pm_sigaction_entry *entry = find_handler_mutable(table, slot, signo);

    table->records[slot].signals.caught &= ~bit;
    table->records[slot].signals.ignored &= ~bit;
    if (signo == MICROS_SIGCHLD) {
        table->records[slot].signals.flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_NOCLDSTOP;
    }
    if (entry != NULL) {
        pm_common_zero_bytes(entry, sizeof(*entry));
    }
}

enum micros_pm_result pm_signal_apply_sigaction(
    struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_request *request,
    uint32_t *old_flags,
    uint32_t *old_disposition,
    uint64_t *old_handler_pc,
    uint64_t *old_restorer_pc,
    uint64_t *old_mask
)
{
    struct micros_pm_signal_state *signals = &table->records[slot].signals;
    uint32_t signo = request->signal_number;
    uint64_t bit = MICROS_SIGNAL_BIT(signo);
    struct micros_pm_sigaction_entry *existing = find_handler_mutable(table, slot, signo);
    bool query_only = (request->flags & MICROS_PM_SIGACTION_QUERY_ONLY) != 0;
    uint32_t sa_flags = request->flags & MICROS_SA_DEFINED_MASK;

    *old_flags = 0;
    *old_disposition = MICROS_SIG_DFL;
    *old_handler_pc = 0;
    *old_restorer_pc = 0;
    *old_mask = 0;
    if ((signals->caught & bit) != 0 && existing != NULL) {
        *old_disposition = MICROS_SIG_CATCH;
        *old_flags = existing->flags;
        *old_handler_pc = existing->handler_pc;
        *old_restorer_pc = existing->restorer_pc;
        *old_mask = (uint64_t)existing->sa_mask;
    } else if ((signals->ignored & bit) != 0) {
        *old_disposition = MICROS_SIG_IGN;
    }
    if (signo == MICROS_SIGCHLD && (signals->flags & MICROS_PM_SIGNAL_FLAG_NOCLDSTOP) != 0) {
        *old_flags |= MICROS_SA_NOCLDSTOP;
    }
    if (query_only) {
        return MICROS_PM_RESULT_OK;
    }
    if (micros_signal_is_uncatchable(signo)) {
        return MICROS_PM_RESULT_MALFORMED;
    }
    if (request->signal_disposition == MICROS_SIG_CATCH) {
        struct micros_pm_sigaction_entry *target = existing;

        if (
            !signal_user_pc_is_valid(request->signal_handler_pc)
            || !signal_user_pc_is_valid(request->signal_restorer_pc)
        ) {
            return MICROS_PM_RESULT_MALFORMED;
        }
        if (target == NULL) {
            target = find_free_handler_slot(table);
            if (target == NULL) {
                return MICROS_PM_RESULT_NO_SPACE;
            }
        }
        *target = (struct micros_pm_sigaction_entry){
            .owner_slot = (uint16_t)(slot + 1U),
            .signo = (uint8_t)signo,
            .flags = (uint8_t)sa_flags,
            .reserved = 0,
            .sa_mask = request->signal_mask & MICROS_SIGNAL_ALL_MASK & ~MICROS_SIGNAL_UNCATCHABLE_MASK,
            .handler_pc = request->signal_handler_pc,
            .restorer_pc = request->signal_restorer_pc,
        };
        signals->ignored &= ~bit;
        signals->caught |= bit;
    } else {
        if (existing != NULL) {
            pm_common_zero_bytes(existing, sizeof(*existing));
        }
        signals->caught &= ~bit;
        if (request->signal_disposition == MICROS_SIG_IGN) {
            signals->ignored |= bit;
            signals->pending &= ~bit;
            pm_signal_queue_discard_signo(table, slot, signo);
        } else {
            signals->ignored &= ~bit;
            if (micros_signal_default_action(signo) == MICROS_SIGNAL_DEFAULT_IGNORE) {
                signals->pending &= ~bit;
                pm_signal_queue_discard_signo(table, slot, signo);
            }
        }
    }
    if (signo == MICROS_SIGCHLD) {
        if ((sa_flags & MICROS_SA_NOCLDSTOP) != 0) {
            signals->flags |= MICROS_PM_SIGNAL_FLAG_NOCLDSTOP;
        } else {
            signals->flags &= (uint8_t)~MICROS_PM_SIGNAL_FLAG_NOCLDSTOP;
        }
    }
    return MICROS_PM_RESULT_OK;
}

void pm_signal_apply_sigprocmask(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t how,
    uint64_t mask,
    uint64_t *old_mask,
    uint64_t *pending_mask
)
{
    struct micros_pm_signal_state *signals = &table->records[slot].signals;
    uint64_t sanitized = mask & MICROS_SIGNAL_ALL_MASK & ~MICROS_SIGNAL_UNCATCHABLE_MASK;

    *old_mask = signals->mask;
    switch (how) {
    case MICROS_SIG_BLOCK:
        signals->mask |= sanitized;
        break;
    case MICROS_SIG_UNBLOCK:
        signals->mask &= ~sanitized;
        break;
    case MICROS_SIG_SETMASK:
        signals->mask = sanitized;
        break;
    case MICROS_SIG_QUERY:
    default:
        break;
    }
    *pending_mask = signals->pending;
}

bool pm_signal_find_running_by_pid(
    const struct micros_pm_table *table,
    uint64_t pid,
    struct micros_pm_process_handle *handle
)
{
    if (pid == 0) {
        return false;
    }
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *record = &table->records[i];

        if (
            (record->state == MICROS_PM_PROCESS_RUNNING
                || record->state == MICROS_PM_PROCESS_EXITING
                || record->state == MICROS_PM_PROCESS_ZOMBIE)
            && record->pid == pid
        ) {
            *handle = pm_common_record_handle(i, record);
            return true;
        }
    }
    return false;
}

bool pm_signal_queue_has_space(
    const struct micros_pm_table *table,
    uint16_t slot
)
{
    uint16_t owner = (uint16_t)(slot + 1U);
    size_t owned_count = 0;
    bool has_free = false;

    if (table->next_sigqueue_seq == UINT64_MAX) {
        return false;
    }
    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        if (table->sigqueue[i].owner_slot == owner) {
            ++owned_count;
        } else if (table->sigqueue[i].owner_slot == 0) {
            has_free = true;
        }
    }
    return has_free && owned_count < MICROS_PM_SIGQUEUE_PER_PROCESS_MAX;
}

bool pm_signal_queue_push(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo,
    int32_t si_code,
    uint64_t sender_pid,
    uint32_t sender_uid,
    uint64_t si_value
)
{
    uint16_t owner = (uint16_t)(slot + 1U);
    size_t owned_count = 0;
    size_t free_idx = MICROS_PM_SIGQUEUE_CAPACITY;

    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        if (table->sigqueue[i].owner_slot == owner) {
            ++owned_count;
        } else if (table->sigqueue[i].owner_slot == 0 && free_idx == MICROS_PM_SIGQUEUE_CAPACITY) {
            free_idx = i;
        }
    }
    if (
        owned_count >= MICROS_PM_SIGQUEUE_PER_PROCESS_MAX
        || free_idx >= MICROS_PM_SIGQUEUE_CAPACITY
        || table->next_sigqueue_seq == UINT64_MAX
    ) {
        return false;
    }
    ++table->next_sigqueue_seq;
    table->sigqueue[free_idx] = (struct micros_pm_sigqueue_entry){
        .owner_slot = owner,
        .signo = (uint8_t)signo,
        .reserved0 = 0,
        .si_code = si_code,
        .seq = table->next_sigqueue_seq,
        .sender_pid = sender_pid,
        .sender_uid = sender_uid,
        .reserved1 = 0,
        .si_value = si_value,
    };
    return true;
}

bool pm_signal_queue_peek(
    const struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo,
    int32_t *si_code,
    uint32_t *si_pid,
    uint32_t *si_uid,
    uint64_t *si_value,
    size_t *index_out
)
{
    uint16_t owner = (uint16_t)(slot + 1U);
    bool found = false;
    size_t best_idx = 0;
    uint64_t best_seq = 0;

    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        const struct micros_pm_sigqueue_entry *e = &table->sigqueue[i];

        if (e->owner_slot == owner && e->signo == (uint8_t)signo) {
            if (!found || e->seq < best_seq) {
                found = true;
                best_idx = i;
                best_seq = e->seq;
            }
        }
    }
    if (!found) {
        return false;
    }
    if (si_code != NULL) *si_code = table->sigqueue[best_idx].si_code;
    if (si_pid != NULL) *si_pid = (uint32_t)table->sigqueue[best_idx].sender_pid;
    if (si_uid != NULL) *si_uid = table->sigqueue[best_idx].sender_uid;
    if (si_value != NULL) *si_value = table->sigqueue[best_idx].si_value;
    if (index_out != NULL) *index_out = best_idx;
    return true;
}

bool pm_signal_queue_pop_index(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo,
    size_t index
)
{
    uint16_t owner = (uint16_t)(slot + 1U);

    if (index < MICROS_PM_SIGQUEUE_CAPACITY
        && table->sigqueue[index].owner_slot == owner
        && table->sigqueue[index].signo == (uint8_t)signo) {
        pm_common_zero_bytes(&table->sigqueue[index], sizeof(table->sigqueue[index]));
    }
    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        if (table->sigqueue[i].owner_slot == owner && table->sigqueue[i].signo == (uint8_t)signo) {
            return true;
        }
    }
    return false;
}

void pm_signal_queue_discard_signo(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
)
{
    uint16_t owner = (uint16_t)(slot + 1U);

    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        if (table->sigqueue[i].owner_slot == owner && table->sigqueue[i].signo == (uint8_t)signo) {
            pm_common_zero_bytes(&table->sigqueue[i], sizeof(table->sigqueue[i]));
        }
    }
}

void pm_signal_queue_discard_mask(
    struct micros_pm_table *table,
    uint16_t slot,
    uint64_t mask
)
{
    uint16_t owner = (uint16_t)(slot + 1U);

    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        if (
            table->sigqueue[i].owner_slot == owner
            && micros_signal_is_valid(table->sigqueue[i].signo)
            && (mask & MICROS_SIGNAL_BIT(table->sigqueue[i].signo)) != 0
        ) {
            pm_common_zero_bytes(&table->sigqueue[i], sizeof(table->sigqueue[i]));
        }
    }
}

bool pm_signal_state_is_clear(const struct micros_pm_signal_state *signals)
{
    return pm_common_bytes_are_zero((const uint8_t *)signals, sizeof(*signals));
}

bool pm_signal_record_is_valid(
    const struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_process_record *record
)
{
    const struct micros_pm_signal_state *s = &record->signals;

    if (record->state != MICROS_PM_PROCESS_RUNNING) {
        return pm_signal_state_is_clear(s)
            && record->sleep_reply_token == 0
            && record->sleep_deadline_ns == 0
            && record->sleep_clock_id == 0
            && record->sleep_flags == 0;
    }
    if (record->sleep_reply_token != 0) {
        if (
            record->wait.active
            || (s->flags & (MICROS_PM_SIGNAL_FLAG_SIGSUSPEND
                            | MICROS_PM_SIGNAL_FLAG_SIGWAIT
                            | MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT)) != 0
            || (record->sleep_clock_id != MICROS_CLOCK_REALTIME
                && record->sleep_clock_id != MICROS_CLOCK_MONOTONIC)
            || (record->sleep_flags & ~MICROS_TIMER_ABSTIME) != 0
            || (record->sleep_flags == 0 && record->sleep_clock_id != MICROS_CLOCK_MONOTONIC)
        ) {
            return false;
        }
    } else if ((s->flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT) != 0) {
        if (
            (s->flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) == 0
            || record->sleep_clock_id != MICROS_CLOCK_MONOTONIC
            || record->sleep_flags != 0
        ) {
            return false;
        }
    } else if (
        record->sleep_deadline_ns != 0
        || record->sleep_clock_id != 0
        || record->sleep_flags != 0
    ) {
        return false;
    }
    if (
        (s->mask & (~MICROS_SIGNAL_ALL_MASK | MICROS_SIGNAL_UNCATCHABLE_MASK)) != 0
        || (s->pending & ~MICROS_SIGNAL_ALL_MASK) != 0
        || (s->ignored & (~MICROS_SIGNAL_ALL_MASK | MICROS_SIGNAL_UNCATCHABLE_MASK)) != 0
        || (s->caught & (~MICROS_SIGNAL_ALL_MASK | MICROS_SIGNAL_UNCATCHABLE_MASK)) != 0
        || (s->ignored & s->caught) != 0
        || (s->sigsuspend_saved_mask & (~MICROS_SIGNAL_ALL_MASK | MICROS_SIGNAL_UNCATCHABLE_MASK)) != 0
        || (s->flags & ~MICROS_PM_SIGNAL_FLAG_DEFINED_MASK) != 0
        || !pm_common_bytes_are_zero(s->reserved, sizeof(s->reserved))
    ) {
        return false;
    }
    if ((s->flags & MICROS_PM_SIGNAL_FLAG_SIGSUSPEND) != 0) {
        if (
            (s->flags & (MICROS_PM_SIGNAL_FLAG_SIGWAIT | MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT)) != 0
            || s->sigsuspend_reply_token == 0
            || record->wait.active
        ) {
            return false;
        }
    } else if ((s->flags & MICROS_PM_SIGNAL_FLAG_SIGWAIT) != 0) {
        if (s->sigsuspend_reply_token == 0 || record->wait.active) {
            return false;
        }
    } else if (s->sigsuspend_saved_mask != 0 || s->sigsuspend_reply_token != 0) {
        return false;
    }
    if ((s->flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0) {
        if (record->reaper || !micros_signal_is_valid(s->stop_signal)
            || micros_signal_default_action(s->stop_signal) != MICROS_SIGNAL_DEFAULT_STOP) {
            return false;
        }
    } else if (s->stop_signal != 0 || (s->flags & MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED) != 0) {
        return false;
    }
    if (s->deferred_kill_signal != 0 && !micros_signal_is_valid(s->deferred_kill_signal)) {
        return false;
    }
    for (uint32_t sig = MICROS_SIGNAL_MIN; sig <= MICROS_SIGNAL_MAX; ++sig) {
        if ((s->caught & MICROS_SIGNAL_BIT(sig)) != 0
            && pm_signal_find_handler(table, slot, sig) == NULL) {
            return false;
        }
    }
    return true;
}

bool pm_signal_pool_is_valid(const struct micros_pm_table *table)
{
    uint64_t seen[MICROS_PM_PROCESS_CAPACITY];

    pm_common_zero_bytes(seen, sizeof(seen));
    for (size_t i = 0; i < MICROS_PM_SIGNAL_HANDLER_CAPACITY; ++i) {
        const struct micros_pm_sigaction_entry *entry = &table->signal_handlers[i];
        uint16_t slot;
        uint64_t bit;

        if (entry->owner_slot == 0) {
            if (!pm_common_bytes_are_zero((const uint8_t *)entry, sizeof(*entry))) {
                return false;
            }
            continue;
        }
        if (entry->owner_slot > MICROS_PM_PROCESS_CAPACITY) {
            return false;
        }
        slot = (uint16_t)(entry->owner_slot - 1U);
        if (
            table->records[slot].state != MICROS_PM_PROCESS_RUNNING
            || !micros_signal_is_valid(entry->signo)
            || micros_signal_is_uncatchable(entry->signo)
            || (entry->flags & ~MICROS_SA_DEFINED_MASK) != 0
            || entry->reserved != 0
            || (entry->sa_mask
                & (~MICROS_SIGNAL_ALL_MASK | MICROS_SIGNAL_UNCATCHABLE_MASK)) != 0
            || !signal_user_pc_is_valid(entry->handler_pc)
            || !signal_user_pc_is_valid(entry->restorer_pc)
        ) {
            return false;
        }
        bit = MICROS_SIGNAL_BIT(entry->signo);
        if ((table->records[slot].signals.caught & bit) == 0 || (seen[slot] & bit) != 0) {
            return false;
        }
        seen[slot] |= bit;
    }
    for (uint16_t slot = 0; slot < MICROS_PM_PROCESS_CAPACITY; ++slot) {
        if (table->records[slot].state == MICROS_PM_PROCESS_RUNNING) {
            if (seen[slot] != table->records[slot].signals.caught) {
                return false;
            }
        } else if (seen[slot] != 0) {
            return false;
        }
    }
    for (size_t i = 0; i < MICROS_PM_SIGQUEUE_CAPACITY; ++i) {
        const struct micros_pm_sigqueue_entry *q = &table->sigqueue[i];

        if (q->owner_slot == 0) {
            if (!pm_common_bytes_are_zero((const uint8_t *)q, sizeof(*q))) {
                return false;
            }
            continue;
        }
        if (q->owner_slot > MICROS_PM_PROCESS_CAPACITY) {
            return false;
        }
        uint16_t slot = (uint16_t)(q->owner_slot - 1U);

        if (
            table->records[slot].state != MICROS_PM_PROCESS_RUNNING
            || !micros_signal_is_valid(q->signo)
            || !micros_si_code_is_valid(q->si_code)
            || q->reserved0 != 0
            || q->reserved1 != 0
            || q->seq == 0
            || q->seq > table->next_sigqueue_seq
            || (table->records[slot].signals.pending & MICROS_SIGNAL_BIT(q->signo)) == 0
        ) {
            return false;
        }
    }
    return true;
}

void pm_timer_clear_process(
    struct micros_pm_table *table,
    uint16_t slot,
    bool include_itimer
)
{
    uint16_t owner = (uint16_t)(slot + 1U);
    struct micros_pm_process_record *record = &table->records[slot];

    record->sleep_reply_token = 0;
    record->sleep_deadline_ns = 0;
    record->sleep_clock_id = 0;
    record->sleep_flags = 0;
    for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
        struct micros_pm_timer_entry *entry = &table->timers[i];

        if (entry->owner_slot != owner) {
            continue;
        }
        if (!include_itimer && (entry->flags & MICROS_PM_TIMER_FLAG_ITIMER_REAL) != 0) {
            continue;
        }
        pm_common_zero_bytes(entry, sizeof(*entry));
        table->timer_sival[i] = 0;
    }
}

bool pm_timer_pool_is_valid(const struct micros_pm_table *table)
{
    if (
        table->timer_reserved[0] != 0
        || table->timer_reserved[1] != 0
        || table->timer_reserved[2] != 0
    ) {
        return false;
    }
    for (size_t i = 0; i < MICROS_PM_TIMER_CAPACITY; ++i) {
        const struct micros_pm_timer_entry *entry = &table->timers[i];

        if (entry->owner_slot == 0) {
            if (
                !pm_common_bytes_are_zero((const uint8_t *)entry, sizeof(*entry))
                || table->timer_sival[i] != 0
            ) {
                return false;
            }
            continue;
        }
        if (
            entry->owner_slot > MICROS_PM_PROCESS_CAPACITY
            || table->records[entry->owner_slot - 1U].state != MICROS_PM_PROCESS_RUNNING
            || (entry->flags & MICROS_PM_TIMER_FLAG_ACTIVE) == 0
            || (entry->flags & ~MICROS_PM_TIMER_FLAG_DEFINED_MASK) != 0
            || entry->reserved0 != 0
            || entry->reserved1 != 0
            || (entry->clock_id != MICROS_CLOCK_REALTIME
                && entry->clock_id != MICROS_CLOCK_MONOTONIC)
            || ((entry->flags & MICROS_PM_TIMER_FLAG_ITIMER_REAL) != 0
                && (entry->timer_id != 0 || entry->signo != MICROS_SIGALRM
                    || (entry->flags & (MICROS_PM_TIMER_FLAG_SIGEV_NONE
                                        | MICROS_PM_TIMER_FLAG_ABSTIME)) != 0))
            || ((entry->flags & MICROS_PM_TIMER_FLAG_ITIMER_REAL) == 0
                && (entry->timer_id == 0
                    || ((entry->flags & MICROS_PM_TIMER_FLAG_SIGEV_NONE) != 0
                        ? entry->signo != 0
                        : !micros_signal_is_valid(entry->signo))))
            || ((entry->flags & MICROS_PM_TIMER_FLAG_ARMED) == 0
                && (entry->deadline_ns != 0 || entry->interval_ns != 0
                    || (entry->flags & MICROS_PM_TIMER_FLAG_ABSTIME) != 0))
        ) {
            return false;
        }
        for (size_t j = i + 1; j < MICROS_PM_TIMER_CAPACITY; ++j) {
            if (
                table->timers[j].owner_slot == entry->owner_slot
                && table->timers[j].timer_id == entry->timer_id
            ) {
                return false;
            }
        }
    }
    return true;
}
