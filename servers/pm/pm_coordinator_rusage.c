#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

#include "micros/sched.h"
#include "micros/spawn.h"
#include "micros/user_address_space.h"
#include "micros/vm_dynamic.h"

static void rusage_write_u16_le(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)v;
    dst[1] = (uint8_t)(v >> 8);
}

static void rusage_write_u32_le(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)v;
    dst[1] = (uint8_t)(v >> 8);
    dst[2] = (uint8_t)(v >> 16);
    dst[3] = (uint8_t)(v >> 24);
}

static bool rusage_grant_failure_expected(micros_runtime_result_t status)
{
    return status == MICROS_SYSCALL_ABI_ARGUMENT
        || status == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || status == MICROS_SYSCALL_ABI_UNAUTHORIZED
        || status == MICROS_SYSCALL_ABI_MEMORY_FAULT
        || status == MICROS_SYSCALL_ABI_STALE_GRANT
        || status == MICROS_SYSCALL_ABI_RANGE;
}

static void counts_to_snapshot(
    const struct micros_pm_rusage_counts *c,
    struct micros_pm_rusage_snapshot *out
)
{
    pm_common_zero_bytes(out, sizeof(*out));
    out->version = MICROS_PM_RUSAGE_SNAPSHOT_VERSION;
    out->size = MICROS_PM_RUSAGE_SNAPSHOT_SIZE;
    out->utime_ns = c->utime_ns;
    out->stime_ns = c->stime_ns;
    out->maxrss_kib = c->maxrss_kib;
    out->minflt = c->minflt;
    out->majflt = c->majflt;
    out->nvcsw = c->nvcsw;
    out->nivcsw = c->nivcsw;
}

void pm_rusage_snapshot_process(
    struct micros_pm_table *table,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t slot,
    micros_endpoint_t endpoint
)
{
    struct micros_pm_rusage_snapshot snap;
    struct micros_pm_rusage_counts *dst;

    if (
        table == NULL
        || backend == NULL
        || backend->rusage_read == NULL
        || slot >= MICROS_PM_PROCESS_CAPACITY
        || !pm_common_endpoint_is_concrete(endpoint)
    ) {
        return;
    }
    pm_common_zero_bytes(&snap, sizeof(snap));
    if (backend->rusage_read(backend_context, endpoint, &snap) != MICROS_SYSCALL_ABI_OK
        || snap.version != MICROS_PM_RUSAGE_SNAPSHOT_VERSION
        || snap.size != MICROS_PM_RUSAGE_SNAPSHOT_SIZE) {
        return;
    }
    dst = &table->ext[slot].self_rusage;
    dst->utime_ns = snap.utime_ns;
    dst->stime_ns = snap.stime_ns;
    if (snap.maxrss_kib > dst->maxrss_kib) {
        dst->maxrss_kib = snap.maxrss_kib;
    }
    dst->minflt = snap.minflt;
    dst->majflt = snap.majflt;
    dst->nvcsw = snap.nvcsw;
    dst->nivcsw = snap.nivcsw;
}

enum micros_pm_coordinator_error pm_rusage_copy_wait_grant(
    const struct micros_pm_table *table,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t parent_slot,
    uint16_t child_slot,
    micros_grant_t grant,
    bool *rejected_out
)
{
    struct micros_pm_rusage_counts total;
    struct micros_pm_rusage_snapshot snap;
    micros_runtime_result_t status;

    *rejected_out = false;
    if (grant == 0 || grant == MICROS_GRANT_NONE) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (backend == NULL || backend->grant_copy_to == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_copy_bytes(&total, &table->ext[child_slot].self_rusage, sizeof(total));
    pm_common_rusage_add(&total, &table->ext[child_slot].child_rusage);
    counts_to_snapshot(&total, &snap);
    status = backend->grant_copy_to(
        backend_context, table->records[parent_slot].endpoint, grant, 0,
        (uintptr_t)&snap, sizeof(snap)
    );
    if (status == MICROS_SYSCALL_ABI_OK) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (rusage_grant_failure_expected(status)) {
        *rejected_out = true;
        return MICROS_PM_COORDINATOR_OK;
    }
    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
}

static void build_custom_reply(
    uint32_t request_type,
    enum micros_pm_result result,
    uint64_t v0,
    uint64_t v1,
    uint64_t v2,
    uint64_t v3,
    struct micros_ipc_message *reply
)
{
    pm_common_zero_bytes(reply, sizeof(*reply));
    reply->type = MICROS_PM_MESSAGE_RESULT;
    rusage_write_u32_le(&reply->payload[0], MICROS_PM_PROTOCOL_VERSION);
    rusage_write_u32_le(&reply->payload[4], request_type);
    rusage_write_u32_le(&reply->payload[8], (uint32_t)(int32_t)result);
    rusage_write_u32_le(&reply->payload[12], 0);
    pm_common_write_u64_le(&reply->payload[16], v0);
    pm_common_write_u64_le(&reply->payload[24], v1);
    pm_common_write_u64_le(&reply->payload[32], v2);
    pm_common_write_u64_le(&reply->payload[40], v3);
}

enum micros_pm_coordinator_error micros_pm_coordinator_rusage_request(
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
    struct micros_pm_process_record *proc;
    struct micros_pm_process_ext *ext;

    if (coordinator == NULL || backend == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_GETRUSAGE, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = message->reply_token;
        build_custom_reply(message->type, rejection, 0, 0, 0, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    proc = &coordinator->table->records[caller.slot];
    ext = &coordinator->table->ext[caller.slot];
    pm_rusage_snapshot_process(
        coordinator->table, backend, backend_context, caller.slot, proc->endpoint
    );
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = request.reply_token;
    if (request.grant == 0) {
        build_custom_reply(
            MICROS_PM_MESSAGE_GETRUSAGE, MICROS_PM_RESULT_OK,
            ext->self_rusage.utime_ns, ext->self_rusage.stime_ns,
            ext->child_rusage.utime_ns, ext->child_rusage.stime_ns,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    {
        const struct micros_pm_rusage_counts *src =
            request.flags == MICROS_PM_RUSAGE_CHILDREN ? &ext->child_rusage : &ext->self_rusage;
        struct micros_pm_rusage_snapshot snap;
        micros_runtime_result_t status;

        if (backend->grant_copy_to == NULL) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        counts_to_snapshot(src, &snap);
        status = backend->grant_copy_to(
            backend_context, proc->endpoint, request.grant, 0,
            (uintptr_t)&snap, sizeof(snap)
        );
        if (status != MICROS_SYSCALL_ABI_OK) {
            if (!rusage_grant_failure_expected(status)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            build_custom_reply(
                MICROS_PM_MESSAGE_GETRUSAGE, MICROS_PM_RESULT_GRANT, 0, 0, 0, 0,
                &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        build_custom_reply(
            MICROS_PM_MESSAGE_GETRUSAGE, MICROS_PM_RESULT_OK,
            snap.utime_ns, snap.stime_ns, snap.maxrss_kib, 0,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_rlimit_request(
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
    struct micros_pm_process_record *proc;
    struct micros_pm_process_ext *ext;
    uint64_t cur = 0;
    uint64_t max = 0;

    if (coordinator == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_RLIMIT, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = message->reply_token;
    if (step == PM_COORDINATOR_REJECTED) {
        build_custom_reply(message->type, rejection, 0, 0, 0, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    proc = &coordinator->table->records[caller.slot];
    ext = &coordinator->table->ext[caller.slot];
    {
        uint64_t ceiling = 0;

        if (request.time_arg0 == MICROS_PM_RLIMIT_CORE) {
            cur = ext->rlim_core_cur;
            max = ext->rlim_core_max;
        } else if (request.time_arg0 == MICROS_PM_RLIMIT_NOFILE) {
            cur = ext->rlim_nofile_cur;
            max = ext->rlim_nofile_max;
            ceiling = MICROS_SPAWN_DESCRIPTOR_CAPACITY;
        } else if (request.time_arg0 == MICROS_PM_RLIMIT_STACK) {
            cur = ext->rlim_stack_cur;
            max = ext->rlim_stack_max;
            ceiling = MICROS_APPLICATION_STACK_TOP - MICROS_APPLICATION_STACK_BASE;
        } else if (request.time_arg0 == MICROS_PM_RLIMIT_AS) {
            cur = ext->rlim_as_cur;
            max = ext->rlim_as_max;
            ceiling = MICROS_VM_DYNAMIC_LIMIT - MICROS_USER_VIRTUAL_BASE;
        } else if (request.time_arg0 == MICROS_PM_RLIMIT_FSIZE) {
            cur = ext->rlim_fsize_cur;
            max = ext->rlim_fsize_max;
        } else if (request.time_arg0 == MICROS_PM_RLIMIT_DATA) {
            cur = ext->rlim_data_cur;
            max = ext->rlim_data_max;
        } else {
            cur = ext->rlim_cpu_cur;
            max = ext->rlim_cpu_max;
        }
        if (request.flags == MICROS_PM_RLIMIT_SET) {
            if (
                (request.time_val1 > max && proc->euid != MICROS_CRED_UID_ROOT)
                || (ceiling != 0 && request.time_val1 > ceiling)
            ) {
                build_custom_reply(
                    MICROS_PM_MESSAGE_RLIMIT, MICROS_PM_RESULT_ACCESS, 0, 0, 0, 0,
                    &response->message
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            cur = request.time_val0;
            max = request.time_val1;
            if (backend != NULL && backend->call != NULL) {
                if (
                    request.time_arg0 == MICROS_PM_RLIMIT_AS
                    || request.time_arg0 == MICROS_PM_RLIMIT_DATA
                ) {
                    uint64_t vm_args[5] = {
                        proc->endpoint,
                        request.time_arg0 == MICROS_PM_RLIMIT_AS ? cur : (uint64_t)ext->rlim_as_cur,
                        request.time_arg0 == MICROS_PM_RLIMIT_DATA ? cur : ext->rlim_data_cur,
                        0,
                        0,
                    };
                    struct micros_pm_coordinator_control_result vm_res;

                    if (
                        pm_coordinator_vm_exchange(
                            coordinator, backend, backend_context,
                            MICROS_VM_CONTROL_SYNC_RLIMIT, vm_args, &vm_res
                        ) != MICROS_PM_COORDINATOR_OK
                        || vm_res.result != MICROS_VM_CONTROL_RESULT_OK
                    ) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                }
                {
                    uint64_t vfs_args[5] = {
                        ((uint64_t)proc->endpoint << 32) | (uint64_t)request.time_arg0,
                        cur,
                        max,
                        0,
                        0,
                    };
                    struct micros_pm_coordinator_control_result vfs_res;

                    if (
                        pm_coordinator_vfs_exchange(
                            coordinator, backend, backend_context,
                            MICROS_VFS_CONTROL_SYNC_RLIMIT, vfs_args, &vfs_res
                        ) != MICROS_PM_COORDINATOR_OK
                        || vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
                    ) {
                        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                    }
                }
            }
            if (request.time_arg0 == MICROS_PM_RLIMIT_CORE) {
                ext->rlim_core_cur = cur;
                ext->rlim_core_max = max;
            } else if (request.time_arg0 == MICROS_PM_RLIMIT_NOFILE) {
                ext->rlim_nofile_cur = (uint8_t)cur;
                ext->rlim_nofile_max = (uint8_t)max;
            } else if (request.time_arg0 == MICROS_PM_RLIMIT_STACK) {
                ext->rlim_stack_cur = (uint32_t)cur;
                ext->rlim_stack_max = (uint32_t)max;
            } else if (request.time_arg0 == MICROS_PM_RLIMIT_AS) {
                ext->rlim_as_cur = cur;
                ext->rlim_as_max = max;
            } else if (request.time_arg0 == MICROS_PM_RLIMIT_FSIZE) {
                ext->rlim_fsize_cur = cur;
                ext->rlim_fsize_max = max;
            } else if (request.time_arg0 == MICROS_PM_RLIMIT_DATA) {
                ext->rlim_data_cur = cur;
                ext->rlim_data_max = max;
            } else {
                ext->rlim_cpu_cur = cur;
                ext->rlim_cpu_max = max;
                ext->rlim_cpu_warn_count = 0;
                if (pm_timer_arm_kernel(coordinator, backend, backend_context)
                    != MICROS_PM_COORDINATOR_OK) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            }
        }
    }
    build_custom_reply(
        MICROS_PM_MESSAGE_RLIMIT, MICROS_PM_RESULT_OK, cur, max, 0, 0, &response->message
    );
    return MICROS_PM_COORDINATOR_OK;
}

uint8_t micros_pm_nice_to_kernel_priority(int8_t nice_value)
{
    int32_t v = (int32_t)nice_value;
    int32_t prio;

    if (v < MICROS_PM_NICE_MIN) {
        v = MICROS_PM_NICE_MIN;
    } else if (v > MICROS_PM_NICE_MAX) {
        v = MICROS_PM_NICE_MAX;
    }
    if (v == 0) {
        prio = MICROS_APPLICATION_SCHEDULER_PRIORITY;
    } else if (v < 0) {
        int32_t delta = ((-v) * (MICROS_APPLICATION_SCHEDULER_PRIORITY - MICROS_APPLICATION_PRIORITY_MIN)
            + (-MICROS_PM_NICE_MIN - 1)) / (-MICROS_PM_NICE_MIN);
        prio = MICROS_APPLICATION_SCHEDULER_PRIORITY - delta;
    } else {
        int32_t delta = (v * (MICROS_APPLICATION_PRIORITY_MAX - MICROS_APPLICATION_SCHEDULER_PRIORITY)
            + (MICROS_PM_NICE_MAX - 1)) / MICROS_PM_NICE_MAX;
        prio = MICROS_APPLICATION_SCHEDULER_PRIORITY + delta;
    }
    if (prio < MICROS_APPLICATION_PRIORITY_MIN) {
        prio = MICROS_APPLICATION_PRIORITY_MIN;
    } else if (prio > MICROS_APPLICATION_PRIORITY_MAX) {
        prio = MICROS_APPLICATION_PRIORITY_MAX;
    }
    return (uint8_t)prio;
}

static bool priority_record_matches(
    const struct micros_pm_table *table,
    uint16_t caller_slot,
    uint16_t slot,
    uint32_t which,
    uint64_t target_id
)
{
    const struct micros_pm_process_record *rec = &table->records[slot];
    uint64_t vis_pid;

    if (rec->state != MICROS_PM_PROCESS_RUNNING) {
        return false;
    }
    vis_pid = pm_container_visible_pid(table, caller_slot, slot);
    if (vis_pid == 0U) {
        return false;
    }
    if (which == MICROS_PM_PRIO_PROCESS) {
        return vis_pid == target_id;
    }
    if (which == MICROS_PM_PRIO_PGRP) {
        return rec->pgid == target_id;
    }
    return (uint64_t)rec->ruid == target_id;
}

enum micros_pm_coordinator_error micros_pm_coordinator_priority_request(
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
    const struct micros_pm_process_record *proc;
    uint32_t which;
    uint64_t target_id;
    size_t matched = 0;

    if (coordinator == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_PRIORITY, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = message->reply_token;
    if (step == PM_COORDINATOR_REJECTED) {
        build_custom_reply(message->type, rejection, 0, 0, 0, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    proc = &coordinator->table->records[caller.slot];
    which = request.time_arg0;
    target_id = request.time_val0;
    if (target_id == 0) {
        if (which == MICROS_PM_PRIO_PROCESS) {
            target_id = pm_container_visible_pid(coordinator->table, caller.slot, caller.slot);
        } else if (which == MICROS_PM_PRIO_PGRP) {
            target_id = proc->pgid;
        } else {
            target_id = (uint64_t)proc->ruid;
        }
    } else if (which == MICROS_PM_PRIO_PGRP) {
        target_id = pm_container_resolve_pgrp_for_caller(
            coordinator->table, caller.slot, target_id
        );
    }

    if (request.flags == MICROS_PM_PRIO_GET) {
        int32_t best = MICROS_PM_NICE_MAX + 1;

        for (size_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            const struct micros_pm_process_record *rec = &coordinator->table->records[i];

            if (!priority_record_matches(coordinator->table, caller.slot, (uint16_t)i, which, target_id)) {
                continue;
            }
            ++matched;
            if ((int32_t)rec->nice_value < best) {
                best = (int32_t)rec->nice_value;
            }
        }
        if (matched == 0) {
            build_custom_reply(
                MICROS_PM_MESSAGE_PRIORITY, MICROS_PM_RESULT_NOT_FOUND, 0, 0, 0, 0,
                &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        build_custom_reply(
            MICROS_PM_MESSAGE_PRIORITY, MICROS_PM_RESULT_OK,
            (uint64_t)(int64_t)best, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    {
        int32_t clamped = (int32_t)request.time_arg1;
        bool is_root = (proc->euid == MICROS_CRED_UID_ROOT);
        bool had_eperm = false;
        bool had_eacces = false;
        size_t changed = 0;

        if (clamped < MICROS_PM_NICE_MIN) {
            clamped = MICROS_PM_NICE_MIN;
        } else if (clamped > MICROS_PM_NICE_MAX) {
            clamped = MICROS_PM_NICE_MAX;
        }
        for (size_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            struct micros_pm_process_record *rec = &coordinator->table->records[i];

            if (!priority_record_matches(coordinator->table, caller.slot, (uint16_t)i, which, target_id)) {
                continue;
            }
            ++matched;
            if (!is_root && proc->euid != rec->euid && proc->ruid != rec->euid) {
                had_eperm = true;
                continue;
            }
            if (!is_root && clamped < (int32_t)rec->nice_value) {
                had_eacces = true;
                continue;
            }
            int8_t prev_nice = rec->nice_value;
            rec->nice_value = (int8_t)clamped;
            if (backend != NULL && backend->set_priority != NULL) {
                uint8_t kprio = pm_container_effective_priority(coordinator->table, i);
                micros_runtime_result_t st = backend->set_priority(
                    backend_context, rec->endpoint, kprio
                );

                if (st != MICROS_SYSCALL_ABI_OK && st != MICROS_SYSCALL_ABI_STATE) {
                    rec->nice_value = prev_nice;
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            }
            ++changed;
        }
        if (matched == 0) {
            build_custom_reply(
                MICROS_PM_MESSAGE_PRIORITY, MICROS_PM_RESULT_NOT_FOUND, 0, 0, 0, 0,
                &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        if (changed == 0) {
            build_custom_reply(
                MICROS_PM_MESSAGE_PRIORITY,
                had_eacces ? MICROS_PM_RESULT_DENIED : (had_eperm ? MICROS_PM_RESULT_ACCESS : MICROS_PM_RESULT_ACCESS),
                0, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        build_custom_reply(
            MICROS_PM_MESSAGE_PRIORITY, MICROS_PM_RESULT_OK,
            (uint64_t)(int64_t)clamped, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_affinity_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    struct micros_pm_process_handle target;
    enum micros_pm_result rejection;
    enum pm_coordinator_step step;
    const struct micros_pm_process_record *proc;
    const struct micros_pm_process_record *trec;

    if (coordinator == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_AFFINITY, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = message->reply_token;
    if (step == PM_COORDINATOR_REJECTED) {
        build_custom_reply(message->type, rejection, 0, 0, 0, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    proc = &coordinator->table->records[caller.slot];
    target = caller;
    if (request.child_pid != 0U) {
        if (!pm_container_find_running_for_caller(
                coordinator->table, caller.slot, request.child_pid, &target
            )
            || coordinator->table->records[target.slot].state != MICROS_PM_PROCESS_RUNNING) {
            build_custom_reply(
                MICROS_PM_MESSAGE_AFFINITY, MICROS_PM_RESULT_NOT_FOUND, 0, 0, 0, 0,
                &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
    }
    trec = &coordinator->table->records[target.slot];
    if (request.flags == MICROS_PM_AFFINITY_GET) {
        if (backend == NULL || backend->get_affinity == NULL) {
            build_custom_reply(
                MICROS_PM_MESSAGE_AFFINITY, MICROS_PM_RESULT_STATE, 0, 0, 0, 0,
                &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        micros_runtime_result_t st = backend->get_affinity(backend_context, trec->endpoint);
        if (st <= 0) {
            build_custom_reply(
                MICROS_PM_MESSAGE_AFFINITY,
                st == MICROS_SYSCALL_ABI_ARGUMENT ? MICROS_PM_RESULT_MALFORMED : MICROS_PM_RESULT_STATE,
                0, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        build_custom_reply(
            MICROS_PM_MESSAGE_AFFINITY, MICROS_PM_RESULT_OK,
            (uint64_t)st, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    /* MICROS_PM_AFFINITY_SET */
    if (
        !pm_common_handles_equal(caller, target)
        && proc->euid != MICROS_CRED_UID_ROOT
        && proc->euid != trec->euid
        && proc->ruid != trec->euid
    ) {
        build_custom_reply(
            MICROS_PM_MESSAGE_AFFINITY, MICROS_PM_RESULT_ACCESS, 0, 0, 0, 0,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    if (backend == NULL || backend->set_affinity == NULL) {
        build_custom_reply(
            MICROS_PM_MESSAGE_AFFINITY, MICROS_PM_RESULT_STATE, 0, 0, 0, 0,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
    {
        micros_runtime_result_t st = backend->set_affinity(
            backend_context, trec->endpoint, request.time_val0
        );
        if (st <= 0) {
            build_custom_reply(
                MICROS_PM_MESSAGE_AFFINITY,
                st == MICROS_SYSCALL_ABI_ARGUMENT ? MICROS_PM_RESULT_MALFORMED : MICROS_PM_RESULT_STATE,
                0, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        build_custom_reply(
            MICROS_PM_MESSAGE_AFFINITY, MICROS_PM_RESULT_OK,
            (uint64_t)st, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
}

/* ---- Standard RISC-V64 ELF64 ET_CORE image builder + VFS WRITE_CORE ---- */

enum {
    CORE_ELF_EHDR_SIZE = 64,
    CORE_ELF_PHDR_SIZE = 56,
    CORE_NOTE_HDR_SIZE = 12,
    CORE_NOTE_NAME_SIZE = 8,
    CORE_PRSTATUS_SIZE = 56 + sizeof(struct micros_user_context), /* 320 */
    CORE_NOTE_TOTAL_SIZE = CORE_NOTE_HDR_SIZE + CORE_NOTE_NAME_SIZE + CORE_PRSTATUS_SIZE, /* 340 */
    CORE_MIN_SIZE = CORE_ELF_EHDR_SIZE + CORE_ELF_PHDR_SIZE + CORE_NOTE_TOTAL_SIZE, /* 460 */
    CORE_TWO_PHDR_META = CORE_ELF_EHDR_SIZE + 2 * CORE_ELF_PHDR_SIZE + CORE_NOTE_TOTAL_SIZE, /* 516 */
};

static bool process_is_dumpable(
    const struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_process_record *rec
)
{
    if ((table->sandbox[slot].flags
         & (MICROS_SANDBOX_FLAG_NO_NEW_PRIVS | MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE)) != 0U) {
        return false;
    }
    return !rec->reaper
        && rec->ruid == rec->euid
        && rec->ruid == rec->suid
        && rec->rgid == rec->egid
        && rec->rgid == rec->sgid;
}

bool pm_core_dump_try_write(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle process,
    micros_endpoint_t endpoint,
    uint32_t signo
)
{
    const struct micros_pm_table *table;
    const struct micros_pm_process_record *rec;
    const struct micros_pm_process_ext *ext;
    struct micros_user_context regs;
    uint64_t rlim;
    uint64_t ppid = 0;
    uint8_t *buf;
    uint64_t stack_va = 0;
    uint32_t stack_len = 0;
    uint16_t phnum = 1;
    uint64_t note_off;
    uint64_t stack_off = 0;
    uint32_t total_size;
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_pm_coordinator_control_result vfs_res;
    bool written = false;

    if (
        coordinator == NULL || backend == NULL
        || !micros_signal_default_generates_core(signo)
        || backend->trace_regs == NULL
        || backend->grant_create == NULL
        || backend->grant_revoke == NULL
        || backend->call == NULL
    ) {
        return false;
    }
    table = coordinator->table;
    rec = &table->records[process.slot];
    ext = &table->ext[process.slot];
    rlim = ext->rlim_core_cur;
    if (!process_is_dumpable(table, process.slot, rec) || rlim < CORE_MIN_SIZE) {
        return false;
    }
    if (!pm_common_handle_is_none(rec->parent)) {
        ppid = table->records[rec->parent.slot].pid;
    }
    pm_common_zero_bytes(&regs, sizeof(regs));
    if (backend->trace_regs(backend_context, endpoint, false, &regs) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }

    buf = coordinator->request_bytes;
    pm_common_zero_bytes(buf, sizeof(coordinator->request_bytes));

    /* Capture bounded crashing stack bytes if rlim allows a PT_LOAD segment. */
    uint64_t cap = rlim < sizeof(coordinator->request_bytes)
        ? rlim : sizeof(coordinator->request_bytes);
    uint64_t stack_off_cand = (CORE_TWO_PHDR_META + 7U) & ~UINT64_C(7);
    if (
        backend->trace_mem != NULL
        && cap > stack_off_cand
        && regs.sp >= MICROS_USER_VIRTUAL_BASE
        && regs.sp < MICROS_USER_VIRTUAL_END
    ) {
        uint64_t max_stack = cap - stack_off_cand;

        if (max_stack > MICROS_PM_TRACE_MEM_MAX) {
            max_stack = MICROS_PM_TRACE_MEM_MAX;
        }
        /* Align down to 8 bytes within the same 4 KiB page so PT_LOAD satisfies
         * p_offset % p_align == p_vaddr % p_align (p_align == 8) for any crashing sp. */
        uint64_t aligned_sp = regs.sp & ~UINT64_C(7);
        uint64_t page_end = (aligned_sp & ~UINT64_C(0xfff)) + UINT64_C(0x1000);
        uint64_t want = page_end - aligned_sp;

        if (want > max_stack) {
            want = max_stack;
        }
        if (want > 0
            && backend->trace_mem(
                   backend_context, endpoint, MICROS_PM_TRACE_MEM_READ, aligned_sp,
                   buf + stack_off_cand, (uint32_t)want
               ) == MICROS_SYSCALL_ABI_OK) {
            phnum = 2;
            stack_va = aligned_sp;
            stack_off = stack_off_cand;
            stack_len = (uint32_t)want;
        }
    }

    note_off = (uint64_t)CORE_ELF_EHDR_SIZE + (uint64_t)phnum * (uint64_t)CORE_ELF_PHDR_SIZE;
    total_size = phnum == 2
        ? (uint32_t)(stack_off + stack_len)
        : (uint32_t)(note_off + CORE_NOTE_TOTAL_SIZE);
    if (total_size > cap || total_size > MICROS_VFS_TRANSFER_MAX) {
        pm_common_zero_bytes(buf, sizeof(coordinator->request_bytes));
        return false;
    }

    /* Elf64_Ehdr (little-endian RISC-V64 ET_CORE) */
    buf[0] = 0x7f;
    buf[1] = 'E';
    buf[2] = 'L';
    buf[3] = 'F';
    buf[4] = 2; /* ELFCLASS64 */
    buf[5] = 1; /* ELFDATA2LSB */
    buf[6] = 1; /* EV_CURRENT */
    buf[7] = 0; /* ELFOSABI_NONE */
    rusage_write_u16_le(&buf[16], 4); /* ET_CORE */
    rusage_write_u16_le(&buf[18], 243); /* EM_RISCV */
    rusage_write_u32_le(&buf[20], 1); /* EV_CURRENT */
    pm_common_write_u64_le(&buf[32], CORE_ELF_EHDR_SIZE); /* e_phoff */
    rusage_write_u16_le(&buf[52], CORE_ELF_EHDR_SIZE); /* e_ehsize */
    rusage_write_u16_le(&buf[54], CORE_ELF_PHDR_SIZE); /* e_phentsize */
    rusage_write_u16_le(&buf[56], phnum); /* e_phnum */

    /* Phdr[0]: PT_NOTE (4) */
    uint8_t *p0 = &buf[CORE_ELF_EHDR_SIZE];
    rusage_write_u32_le(&p0[0], 4); /* PT_NOTE */
    rusage_write_u32_le(&p0[4], 0);
    pm_common_write_u64_le(&p0[8], note_off);
    pm_common_write_u64_le(&p0[32], CORE_NOTE_TOTAL_SIZE);
    pm_common_write_u64_le(&p0[48], 4);

    if (phnum == 2) {
        /* Phdr[1]: PT_LOAD (1), PF_R | PF_W (6) */
        uint8_t *p1 = &buf[CORE_ELF_EHDR_SIZE + CORE_ELF_PHDR_SIZE];
        rusage_write_u32_le(&p1[0], 1); /* PT_LOAD */
        rusage_write_u32_le(&p1[4], 6); /* PF_R | PF_W */
        pm_common_write_u64_le(&p1[8], stack_off);
        pm_common_write_u64_le(&p1[16], stack_va);
        pm_common_write_u64_le(&p1[32], stack_len);
        pm_common_write_u64_le(&p1[40], stack_len);
        pm_common_write_u64_le(&p1[48], 8);
    }

    /* ELF64 NT_PRSTATUS note ("CORE", type = 1) */
    uint8_t *note = &buf[note_off];
    rusage_write_u32_le(&note[0], 5); /* n_namesz ("CORE\0") */
    rusage_write_u32_le(&note[4], (uint32_t)CORE_PRSTATUS_SIZE);
    rusage_write_u32_le(&note[8], 1); /* NT_PRSTATUS */
    note[12] = 'C';
    note[13] = 'O';
    note[14] = 'R';
    note[15] = 'E';
    uint8_t *desc = &note[CORE_NOTE_HDR_SIZE + CORE_NOTE_NAME_SIZE];
    rusage_write_u32_le(&desc[0], 1); /* version */
    rusage_write_u32_le(&desc[4], signo);
    pm_common_write_u64_le(&desc[8], rec->pid);
    pm_common_write_u64_le(&desc[16], ppid);
    pm_common_write_u64_le(&desc[24], rec->pgid);
    pm_common_write_u64_le(&desc[32], rec->sid);
    pm_common_write_u64_le(&desc[40], ext->self_rusage.utime_ns);
    pm_common_write_u64_le(&desc[48], ext->self_rusage.stime_ns);
    const uint8_t *reg_bytes = (const uint8_t *)&regs;
    for (size_t i = 0; i < sizeof(regs); ++i) {
        desc[56 + i] = reg_bytes[i];
    }

    if (
        backend->grant_create(
            backend_context, coordinator->bindings.vfs, (uintptr_t)buf,
            total_size, MICROS_GRANT_PERMISSION_READ, &grant
        ) == MICROS_SYSCALL_ABI_OK
        && grant != MICROS_GRANT_NONE
    ) {
        uint64_t args[5] = {
            (uint64_t)endpoint,
            (uint64_t)grant | ((uint64_t)total_size << 32),
            0, 0, 0,
        };
        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_WRITE_CORE, args, &vfs_res
            ) == MICROS_PM_COORDINATOR_OK
            && vfs_res.result == MICROS_VFS_CONTROL_RESULT_OK
        ) {
            written = true;
        }
        (void)backend->grant_revoke(backend_context, grant);
    }
    pm_common_zero_bytes(buf, sizeof(coordinator->request_bytes));
    return written;
}
