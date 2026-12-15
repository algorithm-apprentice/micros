#include "servers/pm/pm_internal.h"

static void copy_cstr(char *dst, size_t cap, const char *src)
{
    size_t i = 0U;

    if (cap == 0U) {
        return;
    }
    while (src[i] != '\0' && i + 1U < cap) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

void pm_container_table_init(struct micros_pm_table *table)
{
    if (table == NULL) {
        return;
    }
    pm_common_zero_bytes(table->uts_ns, sizeof(table->uts_ns));
    pm_common_zero_bytes(table->pid_ns, sizeof(table->pid_ns));
    pm_common_zero_bytes(table->cgroups, sizeof(table->cgroups));
    pm_common_zero_bytes(table->container, sizeof(table->container));

    table->uts_ns[0].in_use = 1U;
    table->uts_ns[0].hostname_len = 6U;
    copy_cstr(table->uts_ns[0].hostname, sizeof(table->uts_ns[0].hostname), "micros");

    table->pid_ns[0].in_use = 1U;

    table->cgroups[0].in_use = 1U;
    table->cgroups[0].id = 0U;
    table->cgroups[0].cpu_weight = MICROS_CGROUP_CPU_WEIGHT_DEFAULT;
    copy_cstr(table->cgroups[0].name, sizeof(table->cgroups[0].name), "/");
}

void pm_container_init_root_process(
    struct micros_pm_table *table,
    uint16_t slot,
    uint64_t pid
)
{
    if (table == NULL || slot >= MICROS_PM_PROCESS_CAPACITY) {
        return;
    }
    pm_common_zero_bytes(&table->container[slot], sizeof(table->container[slot]));
    table->container[slot].ns_pid = pid;
    ++table->uts_ns[0].refcount;
    ++table->pid_ns[0].refcount;
    ++table->cgroups[0].pids_current;
}

bool pm_container_can_fork(
    struct micros_pm_table *table,
    uint16_t parent_slot
)
{
    if (table == NULL || parent_slot >= MICROS_PM_PROCESS_CAPACITY) {
        return false;
    }
    const struct micros_pm_container_proc *pcp = &table->container[parent_slot];
    uint8_t cg_id = pcp->cgroup_id;
    uint8_t target_pid_ns = pcp->pending_pid_ns != 0U ? pcp->pending_pid_ns : pcp->pid_ns;

    if (cg_id >= MICROS_CGROUP_CAPACITY || target_pid_ns >= MICROS_PID_NS_CAPACITY) {
        return false;
    }
    if (table->cgroups[cg_id].pids_max != 0U
        && table->cgroups[cg_id].pids_current >= table->cgroups[cg_id].pids_max) {
        ++table->cgroups[cg_id].pids_events;
        return false;
    }
    if (table->pid_ns[target_pid_ns].init_exited != 0U) {
        return false;
    }
    return true;
}

uint64_t pm_container_predict_child_ns_pid(
    const struct micros_pm_table *table,
    uint16_t parent_slot,
    uint64_t child_global_pid
)
{
    if (table == NULL || parent_slot >= MICROS_PM_PROCESS_CAPACITY) {
        return child_global_pid;
    }
    const struct micros_pm_container_proc *pcp = &table->container[parent_slot];
    uint8_t target_pid_ns = pcp->pending_pid_ns != 0U ? pcp->pending_pid_ns : pcp->pid_ns;

    if (target_pid_ns == 0U || target_pid_ns >= MICROS_PID_NS_CAPACITY) {
        return child_global_pid;
    }
    return table->pid_ns[target_pid_ns].last_ns_pid + 1U;
}

void pm_container_inherit_child(
    struct micros_pm_table *table,
    uint16_t child_slot,
    uint16_t parent_slot,
    uint64_t child_global_pid
)
{
    if (table == NULL || child_slot >= MICROS_PM_PROCESS_CAPACITY
        || parent_slot >= MICROS_PM_PROCESS_CAPACITY) {
        return;
    }
    const struct micros_pm_container_proc *pcp = &table->container[parent_slot];
    struct micros_pm_container_proc *ccp = &table->container[child_slot];
    uint8_t target_pid_ns = pcp->pending_pid_ns != 0U ? pcp->pending_pid_ns : pcp->pid_ns;

    pm_common_zero_bytes(ccp, sizeof(*ccp));
    ccp->uts_ns = pcp->uts_ns;
    ccp->mnt_ns = pcp->mnt_ns;
    ccp->net_ns = pcp->net_ns;
    ccp->cgroup_id = pcp->cgroup_id;
    ccp->pid_ns = target_pid_ns;
    ccp->pending_pid_ns = 0U;

    if (target_pid_ns == 0U) {
        ccp->ns_pid = child_global_pid;
    } else {
        uint64_t assigned = ++table->pid_ns[target_pid_ns].last_ns_pid;

        ccp->ns_pid = assigned;
        if (assigned == 1U) {
            table->pid_ns[target_pid_ns].init_process =
                pm_common_record_handle(child_slot, &table->records[child_slot]);
        }
    }
    ++table->uts_ns[ccp->uts_ns].refcount;
    ++table->pid_ns[ccp->pid_ns].refcount;
    ++table->cgroups[ccp->cgroup_id].pids_current;
}

struct micros_pm_process_handle pm_container_reaper_for_child(
    const struct micros_pm_table *table,
    uint16_t child_slot,
    struct micros_pm_process_handle exiting_parent
)
{
    if (table == NULL || child_slot >= MICROS_PM_PROCESS_CAPACITY) {
        return table != NULL ? table->reaper : (struct micros_pm_process_handle){0};
    }
    uint8_t pns = table->container[child_slot].pid_ns;

    if (pns != 0U && pns < MICROS_PID_NS_CAPACITY && table->pid_ns[pns].init_exited == 0U) {
        struct micros_pm_process_handle init_h = table->pid_ns[pns].init_process;
        const struct micros_pm_process_record *init_rec = NULL;

        if (!pm_common_handle_is_none(init_h)
            && !pm_common_handles_equal(init_h, exiting_parent)
            && pm_common_resolve_record(table, init_h, &init_rec) == MICROS_PM_MODEL_OK
            && init_rec->state == MICROS_PM_PROCESS_RUNNING) {
            return init_h;
        }
    }
    return table->reaper;
}

void pm_container_on_exit_begin(
    struct micros_pm_table *table,
    uint16_t slot
)
{
    if (table == NULL || slot >= MICROS_PM_PROCESS_CAPACITY) {
        return;
    }
    struct micros_pm_container_proc *cp = &table->container[slot];
    uint8_t pns = cp->pid_ns;

    if (cp->pending_pid_ns != 0U && cp->pending_pid_ns < MICROS_PID_NS_CAPACITY) {
        uint8_t pend = cp->pending_pid_ns;

        cp->pending_pid_ns = 0U;
        if (table->pid_ns[pend].refcount > 0U) {
            --table->pid_ns[pend].refcount;
        }
        if (table->pid_ns[pend].refcount == 0U) {
            pm_common_zero_bytes(&table->pid_ns[pend], sizeof(table->pid_ns[pend]));
        }
    }
    if (pns != 0U && pns < MICROS_PID_NS_CAPACITY) {
        struct micros_pm_process_handle self =
            pm_common_record_handle(slot, &table->records[slot]);

        if (pm_common_handles_equal(table->pid_ns[pns].init_process, self)) {
            table->pid_ns[pns].init_exited = 1U;
            pm_common_zero_bytes(
                &table->pid_ns[pns].init_process, sizeof(table->pid_ns[pns].init_process)
            );
        }
    }
}

static void pm_container_release_slot_internal(
    struct micros_pm_table *table,
    uint16_t slot,
    uint64_t expected_generation,
    bool is_rollback
)
{
    if (table == NULL || slot >= MICROS_PM_PROCESS_CAPACITY) {
        return;
    }
    struct micros_pm_container_proc *cp = &table->container[slot];
    uint8_t uts = cp->uts_ns;
    uint8_t pns = cp->pid_ns;
    uint8_t pend = cp->pending_pid_ns;
    uint8_t cg = cp->cgroup_id;

    if (uts < MICROS_UTS_NS_CAPACITY && table->uts_ns[uts].refcount > 0U) {
        --table->uts_ns[uts].refcount;
        if (uts != 0U && table->uts_ns[uts].refcount == 0U) {
            pm_common_zero_bytes(&table->uts_ns[uts], sizeof(table->uts_ns[uts]));
        }
    }
    if (pend != 0U && pend < MICROS_PID_NS_CAPACITY && table->pid_ns[pend].refcount > 0U) {
        --table->pid_ns[pend].refcount;
        if (table->pid_ns[pend].refcount == 0U) {
            pm_common_zero_bytes(&table->pid_ns[pend], sizeof(table->pid_ns[pend]));
        }
    }
    if (pns < MICROS_PID_NS_CAPACITY) {
        bool matches_init = (pns != 0U && table->pid_ns[pns].init_process.slot == slot
            && table->pid_ns[pns].init_process.generation != 0U
            && (expected_generation == 0U
                || table->pid_ns[pns].init_process.generation == expected_generation));

        if (matches_init) {
            pm_common_zero_bytes(
                &table->pid_ns[pns].init_process, sizeof(table->pid_ns[pns].init_process)
            );
            if (is_rollback) {
                if (cp->ns_pid == 1U && table->pid_ns[pns].last_ns_pid == 1U) {
                    table->pid_ns[pns].last_ns_pid = 0U;
                }
            } else {
                table->pid_ns[pns].init_exited = 1U;
            }
        }
        if (table->pid_ns[pns].refcount > 0U) {
            --table->pid_ns[pns].refcount;
        }
        if (pns != 0U && table->pid_ns[pns].refcount == 0U) {
            pm_common_zero_bytes(&table->pid_ns[pns], sizeof(table->pid_ns[pns]));
        }
    }
    if (cg < MICROS_CGROUP_CAPACITY && table->cgroups[cg].pids_current > 0U) {
        --table->cgroups[cg].pids_current;
    }
    pm_common_zero_bytes(cp, sizeof(*cp));
}

void pm_container_release_slot(
    struct micros_pm_table *table,
    uint16_t slot
)
{
    uint64_t gen = (table != NULL && slot < MICROS_PM_PROCESS_CAPACITY)
        ? table->records[slot].generation : 0U;

    pm_container_release_slot_internal(table, slot, gen, false);
}

void pm_container_rollback_slot(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child
)
{
    pm_container_release_slot_internal(table, child.slot, child.generation, true);
}

uint64_t pm_container_visible_pid(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
    uint16_t target_slot
)
{
    if (table == NULL || target_slot >= MICROS_PM_PROCESS_CAPACITY) {
        return 0U;
    }
    uint8_t viewer_pns = (viewer_slot < MICROS_PM_PROCESS_CAPACITY)
        ? table->container[viewer_slot].pid_ns : 0U;

    if (viewer_pns == 0U) {
        return table->records[target_slot].pid;
    }
    if (table->container[target_slot].pid_ns != viewer_pns) {
        return 0U;
    }
    return table->container[target_slot].ns_pid;
}

uint64_t pm_container_visible_global_id(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
    uint64_t global_id
)
{
    if (table == NULL || global_id == 0U) {
        return 0U;
    }
    uint8_t viewer_pns = (viewer_slot < MICROS_PM_PROCESS_CAPACITY)
        ? table->container[viewer_slot].pid_ns : 0U;

    if (viewer_pns == 0U) {
        return global_id;
    }
    for (uint16_t i = 0U; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if ((rec->state == MICROS_PM_PROCESS_RUNNING
                || rec->state == MICROS_PM_PROCESS_EXITING
                || rec->state == MICROS_PM_PROCESS_ZOMBIE)
            && rec->pid == global_id
            && table->container[i].pid_ns == viewer_pns) {
            return table->container[i].ns_pid;
        }
    }
    return 0U;
}

uint64_t pm_container_resolve_pgrp_for_caller(
    const struct micros_pm_table *table,
    uint16_t caller_slot,
    uint64_t req_pgid
)
{
    if (table == NULL || req_pgid == 0U) {
        return 0U;
    }
    uint8_t caller_pns = (caller_slot < MICROS_PM_PROCESS_CAPACITY)
        ? table->container[caller_slot].pid_ns : 0U;

    if (caller_pns == 0U) {
        return req_pgid;
    }
    for (uint16_t i = 0U; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if ((rec->state == MICROS_PM_PROCESS_RUNNING
                || rec->state == MICROS_PM_PROCESS_EXITING
                || rec->state == MICROS_PM_PROCESS_ZOMBIE)
            && table->container[i].pid_ns == caller_pns
            && table->container[i].ns_pid == req_pgid) {
            return rec->pid;
        }
    }
    return UINT64_MAX;
}

bool pm_container_find_running_for_caller(
    const struct micros_pm_table *table,
    uint16_t caller_slot,
    uint64_t pid,
    struct micros_pm_process_handle *out
)
{
    if (table == NULL || pid == 0U || out == NULL) {
        return false;
    }
    for (uint16_t i = 0U; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if ((rec->state == MICROS_PM_PROCESS_RUNNING
                || rec->state == MICROS_PM_PROCESS_EXITING
                || rec->state == MICROS_PM_PROCESS_ZOMBIE)
            && pm_container_visible_pid(table, caller_slot, i) == pid) {
            *out = pm_common_record_handle(i, rec);
            return true;
        }
    }
    return false;
}

uint64_t pm_container_resolve_wait_selector(
    const struct micros_pm_table *table,
    uint16_t parent_slot,
    uint64_t selector,
    uint32_t flags
)
{
    if (table == NULL || parent_slot >= MICROS_PM_PROCESS_CAPACITY
        || selector == 0U || (flags & MICROS_PM_WAIT_PGID) != 0U) {
        return selector;
    }
    uint8_t pns = table->container[parent_slot].pid_ns;

    if (pns == 0U) {
        return selector;
    }
    struct micros_pm_process_handle parent_h =
        pm_common_record_handle(parent_slot, &table->records[parent_slot]);

    for (uint16_t i = 0U; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        const struct micros_pm_process_record *rec = &table->records[i];

        if (rec->state != MICROS_PM_PROCESS_FREE
            && rec->state != MICROS_PM_PROCESS_QUARANTINED
            && pm_common_handles_equal(rec->parent, parent_h)
            && table->container[i].pid_ns == pns
            && table->container[i].ns_pid == selector) {
            return rec->pid;
        }
    }
    /* No matching child in caller's PID namespace: return an unmatchable global PID. */
    return UINT64_MAX;
}

bool pm_container_is_ns_init(
    const struct micros_pm_table *table,
    uint16_t slot
)
{
    if (table == NULL || slot >= MICROS_PM_PROCESS_CAPACITY) {
        return false;
    }
    const struct micros_pm_process_record *rec = &table->records[slot];

    if (rec->reaper) {
        return true;
    }
    uint8_t pns = table->container[slot].pid_ns;

    if (pns == 0U || pns >= MICROS_PID_NS_CAPACITY) {
        return false;
    }
    return pm_common_handles_equal(
        table->pid_ns[pns].init_process, pm_common_record_handle(slot, rec)
    );
}

bool pm_container_table_is_valid(const struct micros_pm_table *table)
{
    uint32_t uts_refs[MICROS_UTS_NS_CAPACITY] = {0};
    uint32_t pid_refs[MICROS_PID_NS_CAPACITY] = {0};
    uint32_t cg_pids[MICROS_CGROUP_CAPACITY] = {0};

    if (table == NULL) {
        return false;
    }
    if (table->uts_ns[0].in_use != 1U
        || table->pid_ns[0].in_use != 1U
        || table->cgroups[0].in_use != 1U
        || table->cgroups[0].id != 0U) {
        return false;
    }
    for (uint16_t slot = 0U; slot < MICROS_PM_PROCESS_CAPACITY; ++slot) {
        const struct micros_pm_process_record *rec = &table->records[slot];
        const struct micros_pm_container_proc *cp = &table->container[slot];

        if (rec->state == MICROS_PM_PROCESS_FREE || rec->state == MICROS_PM_PROCESS_QUARANTINED) {
            if (!pm_common_bytes_are_zero((const uint8_t *)cp, sizeof(*cp))) {
                return false;
            }
            continue;
        }
        if (cp->uts_ns >= MICROS_UTS_NS_CAPACITY
            || table->uts_ns[cp->uts_ns].in_use == 0U
            || cp->pid_ns >= MICROS_PID_NS_CAPACITY
            || table->pid_ns[cp->pid_ns].in_use == 0U
            || cp->pending_pid_ns >= MICROS_PID_NS_CAPACITY
            || (cp->pending_pid_ns != 0U && table->pid_ns[cp->pending_pid_ns].in_use == 0U)
            || cp->mnt_ns >= MICROS_MNT_NS_CAPACITY
            || cp->net_ns >= MICROS_NET_NS_CAPACITY
            || cp->cgroup_id >= MICROS_CGROUP_CAPACITY
            || table->cgroups[cp->cgroup_id].in_use == 0U
            || cp->ns_pid == 0U
            || cp->reserved[0] != 0U || cp->reserved[1] != 0U) {
            return false;
        }
        ++uts_refs[cp->uts_ns];
        ++pid_refs[cp->pid_ns];
        if (cp->pending_pid_ns != 0U) {
            ++pid_refs[cp->pending_pid_ns];
        }
        ++cg_pids[cp->cgroup_id];
    }
    for (size_t i = 0U; i < MICROS_UTS_NS_CAPACITY; ++i) {
        if (table->uts_ns[i].in_use == 0U) {
            if (table->uts_ns[i].refcount != 0U) {
                return false;
            }
        } else if (table->uts_ns[i].refcount != uts_refs[i]
                   || table->uts_ns[i].hostname_len == 0U
                   || table->uts_ns[i].hostname_len >= MICROS_UTS_HOSTNAME_MAX) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_PID_NS_CAPACITY; ++i) {
        if (table->pid_ns[i].in_use == 0U) {
            if (table->pid_ns[i].refcount != 0U) {
                return false;
            }
        } else if (table->pid_ns[i].refcount != pid_refs[i]) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_CGROUP_CAPACITY; ++i) {
        if (table->cgroups[i].in_use == 0U) {
            if (table->cgroups[i].pids_current != 0U) {
                return false;
            }
        } else if (table->cgroups[i].pids_current != cg_pids[i]
                   || table->cgroups[i].id != (uint8_t)i
                   || table->cgroups[i].cpu_weight < MICROS_CGROUP_CPU_WEIGHT_MIN
                   || table->cgroups[i].cpu_weight > MICROS_CGROUP_CPU_WEIGHT_MAX) {
            return false;
        }
    }
    return true;
}
