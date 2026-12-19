#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

#include "micros/container.h"
#include "micros/vfs.h"
#include "micros/vm_service.h"

static void cg_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint64_t pack_8bytes_le(const char *src)
{
    uint64_t v = 0U;

    for (size_t i = 0U; i < 8U; ++i) {
        v |= ((uint64_t)(uint8_t)src[i]) << (i * 8U);
    }
    return v;
}

static bool str_eq_bounded(const char *a, const char *b, size_t max_len)
{
    for (size_t i = 0U; i < max_len; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
        if (a[i] == '\0') {
            return true;
        }
    }
    return true;
}

static bool grant_failure_is_expected(micros_runtime_result_t status)
{
    switch (status) {
    case MICROS_SYSCALL_ABI_ARGUMENT:
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_MEMORY_FAULT:
    case MICROS_SYSCALL_ABI_STALE_GRANT:
    case MICROS_SYSCALL_ABI_RANGE:
        return true;
    default:
        return false;
    }
}

static void build_container_reply(
    enum micros_pm_result result,
    uint64_t w0,
    uint64_t w1,
    uint64_t w2,
    struct micros_ipc_message *message
)
{
    pm_common_zero_bytes(message, sizeof(*message));
    message->source = MICROS_ENDPOINT_NONE;
    message->type = MICROS_PM_MESSAGE_RESULT;
    cg_write_u32_le(&message->payload[0], MICROS_PM_PROTOCOL_VERSION);
    cg_write_u32_le(&message->payload[4], MICROS_PM_MESSAGE_CONTAINER);
    cg_write_u32_le(&message->payload[8], (uint32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        pm_common_write_u64_le(&message->payload[16], w0);
        pm_common_write_u64_le(&message->payload[24], w1);
        pm_common_write_u64_le(&message->payload[32], w2);
    }
}

static uint64_t pack_container_ids(
    const struct micros_pm_table *table,
    uint16_t slot
)
{
    const struct micros_pm_container_proc *cp = &table->container[slot];
    uint8_t hlen = table->uts_ns[cp->uts_ns].hostname_len;

    return (uint64_t)cp->uts_ns
        | ((uint64_t)cp->pid_ns << 8)
        | ((uint64_t)cp->mnt_ns << 16)
        | ((uint64_t)cp->cgroup_id << 24)
        | ((uint64_t)cp->pending_pid_ns << 32)
        | ((uint64_t)hlen << 40)
        | ((uint64_t)cp->net_ns << 48);
}

static enum micros_pm_coordinator_error sync_proc_to_vfs(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t slot
)
{
    if (backend == NULL || backend->call == NULL) {
        return MICROS_PM_COORDINATOR_OK;
    }
    struct micros_pm_table *table = coordinator->table;
    const struct micros_pm_process_record *rec = &table->records[slot];
    struct micros_pm_container_proc *cp = &table->container[slot];
    uint64_t args[5] = {
        MICROS_VFS_CONTAINER_SYNC_PROC | ((uint64_t)rec->endpoint << 32),
        cp->ns_pid,
        (uint64_t)cp->uts_ns | ((uint64_t)cp->pid_ns << 8) | ((uint64_t)cp->cgroup_id << 16),
        0U,
        0U,
    };
    struct micros_pm_coordinator_control_result vfs_res;

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_SYNC_CONTAINER, args, &vfs_res
        ) != MICROS_PM_COORDINATOR_OK
        || vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    uint8_t synced_mnt = (uint8_t)(vfs_res.output[0] & UINT64_C(0xff));
    uint8_t synced_net = (uint8_t)((vfs_res.output[0] >> 8) & UINT64_C(0xff));

    if (synced_mnt < MICROS_MNT_NS_CAPACITY) {
        cp->mnt_ns = synced_mnt;
    }
    if (synced_net < MICROS_NET_NS_CAPACITY) {
        cp->net_ns = synced_net;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error sync_hostname_to_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t uts_id
)
{
    if (backend == NULL || backend->call == NULL || uts_id >= MICROS_UTS_NS_CAPACITY) {
        return MICROS_PM_COORDINATOR_OK;
    }
    const char *hn = coordinator->table->uts_ns[uts_id].hostname;
    struct micros_pm_coordinator_control_result vfs_res;
    uint64_t lo_args[5] = {
        MICROS_VFS_CONTAINER_SYNC_HOST_LO | ((uint64_t)uts_id << 32),
        pack_8bytes_le(&hn[0]),
        pack_8bytes_le(&hn[8]),
        pack_8bytes_le(&hn[16]),
        pack_8bytes_le(&hn[24]),
    };
    uint64_t hi_args[5] = {
        MICROS_VFS_CONTAINER_SYNC_HOST_HI | ((uint64_t)uts_id << 32),
        pack_8bytes_le(&hn[32]),
        pack_8bytes_le(&hn[40]),
        pack_8bytes_le(&hn[48]),
        pack_8bytes_le(&hn[56]),
    };

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_SYNC_CONTAINER, lo_args, &vfs_res
        ) != MICROS_PM_COORDINATOR_OK
        || vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
        || pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_SYNC_CONTAINER, hi_args, &vfs_res
        ) != MICROS_PM_COORDINATOR_OK
        || vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error sync_cgroup_to_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t cg_id
)
{
    if (backend == NULL || backend->call == NULL || cg_id == 0U || cg_id >= MICROS_CGROUP_CAPACITY) {
        return MICROS_PM_COORDINATOR_OK;
    }
    const struct micros_pm_cgroup *cg = &coordinator->table->cgroups[cg_id];
    uint32_t hi = (uint32_t)cg_id
        | ((uint32_t)cg->in_use << 8)
        | ((uint32_t)(cg->pids_current > 255U ? 255U : cg->pids_current) << 16);
    uint64_t mem_pages = cg->memory_max_bytes / UINT64_C(4096);
    if (mem_pages > UINT32_MAX) {
        mem_pages = UINT32_MAX;
    }
    uint64_t packed = (uint64_t)(cg->pids_max > UINT16_MAX ? UINT16_MAX : cg->pids_max)
        | ((uint64_t)(cg->cpu_weight > UINT16_MAX ? UINT16_MAX : cg->cpu_weight) << 16)
        | (mem_pages << 32);
    char name_buf[24];
    pm_common_zero_bytes(name_buf, sizeof(name_buf));
    for (size_t i = 0U; i < 23U && cg->name[i] != '\0'; ++i) {
        name_buf[i] = cg->name[i];
    }
    uint64_t args[5] = {
        MICROS_VFS_CONTAINER_SYNC_CGROUP | ((uint64_t)hi << 32),
        packed,
        pack_8bytes_le(&name_buf[0]),
        pack_8bytes_le(&name_buf[8]),
        pack_8bytes_le(&name_buf[16]),
    };
    struct micros_pm_coordinator_control_result vfs_res;

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_SYNC_CONTAINER, args, &vfs_res
        ) != MICROS_PM_COORDINATOR_OK
        || vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error sync_cgroup_to_vm(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t sub_op,
    micros_endpoint_t target_ep,
    uint64_t arg1,
    uint64_t arg2,
    struct micros_pm_coordinator_control_result *out_res
)
{
    if (backend == NULL || backend->call == NULL) {
        if (out_res != NULL) {
            pm_common_zero_bytes(out_res, sizeof(*out_res));
        }
        return MICROS_PM_COORDINATOR_OK;
    }
    uint64_t vm_args[5] = {
        sub_op | ((uint64_t)target_ep << 32),
        arg1,
        arg2,
        0U,
        0U,
    };
    struct micros_pm_coordinator_control_result res;

    if (
        pm_coordinator_vm_exchange(
            coordinator, backend, backend_context,
            MICROS_VM_CONTROL_SYNC_CGROUP, vm_args, &res
        ) != MICROS_PM_COORDINATOR_OK
        || res.result != MICROS_VM_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (out_res != NULL) {
        pm_common_copy_bytes(out_res, &res, sizeof(*out_res));
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_container_sync_proc_before_activate(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t child_endpoint,
    uint64_t child_global_pid,
    uint64_t child_ns_pid,
    uint8_t uts_ns,
    uint8_t pid_ns,
    uint8_t cgroup_id,
    bool sync_vm_cgroup,
    uint8_t *mnt_ns_out,
    uint8_t *net_ns_out
)
{
    if (backend == NULL || backend->call == NULL) {
        return MICROS_PM_COORDINATOR_OK;
    }
    if (uts_ns == 0U && pid_ns == 0U && cgroup_id == 0U && child_ns_pid == child_global_pid) {
        return MICROS_PM_COORDINATOR_OK;
    }
    uint64_t args[5] = {
        MICROS_VFS_CONTAINER_SYNC_PROC | ((uint64_t)child_endpoint << 32),
        child_ns_pid,
        (uint64_t)uts_ns | ((uint64_t)pid_ns << 8) | ((uint64_t)cgroup_id << 16),
        0U,
        0U,
    };
    struct micros_pm_coordinator_control_result vfs_res;

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_SYNC_CONTAINER, args, &vfs_res
        ) != MICROS_PM_COORDINATOR_OK
        || vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (mnt_ns_out != NULL && (vfs_res.output[0] & UINT64_C(0xff)) < MICROS_MNT_NS_CAPACITY) {
        *mnt_ns_out = (uint8_t)(vfs_res.output[0] & UINT64_C(0xff));
    }
    if (net_ns_out != NULL
        && ((vfs_res.output[0] >> 8) & UINT64_C(0xff)) < MICROS_NET_NS_CAPACITY) {
        *net_ns_out = (uint8_t)((vfs_res.output[0] >> 8) & UINT64_C(0xff));
    }
    if (sync_vm_cgroup && cgroup_id != 0U) {
        if (sync_cgroup_to_vm(
                coordinator, backend, backend_context,
                MICROS_VM_CGROUP_ATTACH, child_endpoint, cgroup_id, 0U, NULL
            ) != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_container_sync_child_peers(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t child_slot,
    bool sync_vm_cgroup
)
{
    struct micros_pm_table *table = coordinator->table;
    const struct micros_pm_process_record *rec = &table->records[child_slot];
    const struct micros_pm_container_proc *cp = &table->container[child_slot];

    (void)sync_vm_cgroup;
    if (cp->cgroup_id != 0U) {
        if (sync_cgroup_to_vfs(coordinator, backend, backend_context, cp->cgroup_id)
            != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (backend != NULL && backend->set_priority != NULL
            && table->cgroups[cp->cgroup_id].cpu_weight != MICROS_CGROUP_CPU_WEIGHT_DEFAULT) {
            (void)backend->set_priority(
                backend_context, rec->endpoint, pm_container_effective_priority(table, child_slot)
            );
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_container_sync_cgroup_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t cgroup_id
)
{
    if (cgroup_id == 0U || cgroup_id >= MICROS_CGROUP_CAPACITY) {
        return MICROS_PM_COORDINATOR_OK;
    }
    return sync_cgroup_to_vfs(coordinator, backend, backend_context, cgroup_id);
}

enum micros_pm_coordinator_error pm_container_sync_uts_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t uts_id
)
{
    if (uts_id == 0U || uts_id >= MICROS_UTS_NS_CAPACITY) {
        return MICROS_PM_COORDINATOR_OK;
    }
    return sync_hostname_to_vfs(coordinator, backend, backend_context, uts_id);
}

enum micros_pm_coordinator_error pm_container_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t exited_pid_ns,
    bool was_ns_init,
    uint8_t exited_cgroup_id,
    uint64_t cpu_usage_ns
)
{
    struct micros_pm_table *table = coordinator->table;

    if (exited_cgroup_id < MICROS_CGROUP_CAPACITY) {
        struct micros_pm_cgroup *cg = &table->cgroups[exited_cgroup_id];

        if (UINT64_MAX - cg->cpu_usage_ns < cpu_usage_ns) {
            cg->cpu_usage_ns = UINT64_MAX;
        } else {
            cg->cpu_usage_ns += cpu_usage_ns;
        }
        if (exited_cgroup_id != 0U && cg->in_use != 0U) {
            enum micros_pm_coordinator_error serr =
                sync_cgroup_to_vfs(coordinator, backend, backend_context, exited_cgroup_id);

            if (serr != MICROS_PM_COORDINATOR_OK) {
                return serr;
            }
        }
    }
    if (was_ns_init && exited_pid_ns != 0U && exited_pid_ns < MICROS_PID_NS_CAPACITY) {
        uint16_t slots[MICROS_PM_PROCESS_CAPACITY];
        uint32_t gens[MICROS_PM_PROCESS_CAPACITY];
        size_t count = 0U;

        for (uint16_t i = 0U; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            const struct micros_pm_process_record *rec = &table->records[i];

            if (rec->state == MICROS_PM_PROCESS_RUNNING
                && !rec->reaper
                && table->container[i].pid_ns == exited_pid_ns) {
                slots[count] = i;
                gens[count] = rec->generation;
                ++count;
            }
        }
        for (size_t k = 0U; k < count; ++k) {
            const struct micros_pm_process_record *rec = &table->records[slots[k]];

            if (rec->state != MICROS_PM_PROCESS_RUNNING || rec->generation != gens[k]) {
                continue;
            }
            struct micros_pm_process_handle h = {.slot = slots[k], .generation = gens[k]};
            bool died = false;
            enum micros_pm_coordinator_error err = pm_coordinator_post_signal(
                coordinator, backend, backend_context, h, MICROS_SIGKILL, false, &died
            );

            if (err != MICROS_PM_COORDINATOR_OK) {
                return err;
            }
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static bool hostname_bytes_are_valid(const char *buf, size_t len)
{
    if (len == 0U || len >= MICROS_UTS_HOSTNAME_MAX) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        uint8_t c = (uint8_t)buf[i];

        if (c < UINT8_C(0x21) || c > UINT8_C(0x7e)) {
            return false;
        }
    }
    return true;
}

static bool cgroup_name_is_valid(const char *buf, size_t len, bool allow_root)
{
    if (allow_root && len == 1U && buf[0] == '/') {
        return true;
    }
    if (len == 0U || len > 23U) {
        return false;
    }
    if ((len == 1U && buf[0] == '.') || (len == 2U && buf[0] == '.' && buf[1] == '.')) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        char c = buf[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';

        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool find_cgroup_by_name(
    const struct micros_pm_table *table,
    const char *name,
    uint8_t *id_out
)
{
    for (uint8_t i = 0U; i < MICROS_CGROUP_CAPACITY; ++i) {
        if (table->cgroups[i].in_use != 0U
            && str_eq_bounded(table->cgroups[i].name, name, MICROS_CGROUP_NAME_MAX)) {
            *id_out = i;
            return true;
        }
    }
    return false;
}

uint8_t pm_container_effective_priority(
    const struct micros_pm_table *table,
    uint16_t slot
)
{
    if (table == NULL || slot >= MICROS_PM_PROCESS_CAPACITY) {
        return micros_pm_nice_to_kernel_priority(0);
    }
    int32_t nice_eff = (int32_t)table->records[slot].nice_value;
    uint8_t cg = table->container[slot].cgroup_id;
    uint32_t weight = (cg < MICROS_CGROUP_CAPACITY && table->cgroups[cg].in_use != 0U)
        ? table->cgroups[cg].cpu_weight : MICROS_CGROUP_CPU_WEIGHT_DEFAULT;

    if (weight < MICROS_CGROUP_CPU_WEIGHT_DEFAULT && weight >= MICROS_CGROUP_CPU_WEIGHT_MIN) {
        nice_eff += (int32_t)(((MICROS_CGROUP_CPU_WEIGHT_DEFAULT - weight) * 19U + 98U) / 99U);
    } else if (weight > MICROS_CGROUP_CPU_WEIGHT_DEFAULT && weight <= MICROS_CGROUP_CPU_WEIGHT_MAX) {
        nice_eff -= (int32_t)(((weight - MICROS_CGROUP_CPU_WEIGHT_DEFAULT) * 10U + 9899U) / 9900U);
    }
    if (nice_eff < MICROS_PM_NICE_MIN) {
        nice_eff = MICROS_PM_NICE_MIN;
    } else if (nice_eff > MICROS_PM_NICE_MAX) {
        nice_eff = MICROS_PM_NICE_MAX;
    }
    return micros_pm_nice_to_kernel_priority((int8_t)nice_eff);
}

static void apply_cgroup_priorities(
    const struct micros_pm_table *table,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t cg_id
)
{
    if (backend == NULL || backend->set_priority == NULL) {
        return;
    }
    for (uint16_t i = 0U; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        if (table->records[i].state == MICROS_PM_PROCESS_RUNNING
            && table->container[i].cgroup_id == cg_id) {
            (void)backend->set_priority(
                backend_context, table->records[i].endpoint,
                pm_container_effective_priority(table, i)
            );
        }
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_container_request(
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
    struct micros_pm_table *table;
    struct micros_pm_process_record *proc;
    struct micros_pm_container_proc *cp;

    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_CONTAINER, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_REJECTED) {
        pm_common_zero_bytes(response, sizeof(*response));
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = message->reply_token;
        build_container_reply(rejection, 0U, 0U, 0U, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    if (step != PM_COORDINATOR_ADVANCED) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    table = coordinator->table;
    proc = &table->records[caller.slot];
    cp = &table->container[caller.slot];

    uint32_t sub_op = request.flags;
    uint32_t arg0 = request.cred_a;
    uint32_t arg1 = request.cred_b;
    uint64_t val0 = request.time_val0;
    uint64_t val1 = request.time_val1;

    pm_common_zero_bytes(response, sizeof(*response));
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = request.reply_token;

    if (sub_op == MICROS_PM_CONTAINER_GET_INFO) {
        uint64_t ns_pid = pm_container_visible_pid(table, caller.slot, caller.slot);
        uint64_t ns_ppid = 0U;

        if (!pm_common_handle_is_none(proc->parent)) {
            ns_ppid = pm_container_visible_pid(table, caller.slot, proc->parent.slot);
        }
        if (arg0 != 0U) {
            if (backend == NULL || backend->grant_copy_to == NULL) {
                build_container_reply(MICROS_PM_RESULT_STATE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            char hbuf[MICROS_UTS_HOSTNAME_MAX];
            pm_common_zero_bytes(hbuf, sizeof(hbuf));
            for (size_t i = 0U; i < MICROS_UTS_HOSTNAME_MAX - 1U; ++i) {
                hbuf[i] = table->uts_ns[cp->uts_ns].hostname[i];
                if (hbuf[i] == '\0') {
                    break;
                }
            }
            micros_runtime_result_t st = backend->grant_copy_to(
                backend_context, proc->endpoint, (micros_grant_t)arg0, 0U,
                (uintptr_t)hbuf, arg1
            );
            if (st != MICROS_SYSCALL_ABI_OK) {
                if (!grant_failure_is_expected(st)) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                build_container_reply(MICROS_PM_RESULT_GRANT, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
        }
        build_container_reply(
            MICROS_PM_RESULT_OK, ns_pid, ns_ppid, pack_container_ids(table, caller.slot),
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    if (sub_op == MICROS_PM_CONTAINER_CGROUP_QUERY) {
        static struct micros_cgroup_snapshot snap;

        if (backend == NULL || backend->grant_copy_to == NULL) {
            build_container_reply(MICROS_PM_RESULT_STATE, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        pm_common_zero_bytes(&snap, sizeof(snap));

        for (uint8_t i = 0U; i < MICROS_CGROUP_CAPACITY; ++i) {
            const struct micros_pm_cgroup *cg = &table->cgroups[i];

            if (cg->in_use == 0U) {
                continue;
            }
            struct micros_pm_coordinator_control_result vm_res;
            if (sync_cgroup_to_vm(
                    coordinator, backend, backend_context,
                    MICROS_VM_CGROUP_QUERY, 0U, i, 0U, &vm_res
                ) != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            uint64_t live_cpu_ns = cg->cpu_usage_ns;
            for (uint16_t s = 0U; s < MICROS_PM_PROCESS_CAPACITY; ++s) {
                if (table->records[s].state == MICROS_PM_PROCESS_RUNNING
                    && table->container[s].cgroup_id == i) {
                    pm_rusage_snapshot_process(
                        table, backend, backend_context, s, table->records[s].endpoint
                    );
                    uint64_t add = table->ext[s].self_rusage.utime_ns
                        + table->ext[s].self_rusage.stime_ns;
                    live_cpu_ns = (UINT64_MAX - live_cpu_ns < add)
                        ? UINT64_MAX : (live_cpu_ns + add);
                }
            }
            struct micros_cgroup_stat_entry *e = &snap.entries[snap.count++];
            e->in_use = 1U;
            e->id = i;
            e->pids_current = cg->pids_current;
            e->pids_max = cg->pids_max;
            e->pids_events = cg->pids_events;
            e->cpu_weight = cg->cpu_weight;
            e->oom_kills = (uint32_t)vm_res.output[2];
            e->memory_current_bytes = vm_res.output[0] * UINT64_C(4096);
            e->memory_max_bytes = cg->memory_max_bytes;
            e->cpu_usage_ns = live_cpu_ns;
            for (size_t k = 0U; k < MICROS_CGROUP_NAME_MAX; ++k) {
                e->name[k] = cg->name[k];
            }
        }
        micros_runtime_result_t st = backend->grant_copy_to(
            backend_context, proc->endpoint, (micros_grant_t)arg0, 0U,
            (uintptr_t)&snap, sizeof(snap)
        );
        if (st != MICROS_SYSCALL_ABI_OK) {
            if (!grant_failure_is_expected(st)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            build_container_reply(MICROS_PM_RESULT_GRANT, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        build_container_reply(MICROS_PM_RESULT_OK, snap.count, 0U, 0U, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    /* All remaining container operations require root (euid == 0). */
    if (proc->euid != MICROS_CRED_UID_ROOT) {
        build_container_reply(MICROS_PM_RESULT_ACCESS, 0U, 0U, 0U, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    if (sub_op == MICROS_PM_CONTAINER_UNSHARE) {
        uint8_t new_uts = MICROS_UTS_NS_CAPACITY;
        uint8_t new_pid = MICROS_PID_NS_CAPACITY;
        uint8_t new_mnt = cp->mnt_ns;
        uint8_t new_net = cp->net_ns;

        /* Pre-allocate check for UTS and PID slots before touching VFS so failure is atomic. */
        if ((arg0 & MICROS_CLONE_NEWUTS) != 0U) {
            for (uint8_t i = 1U; i < MICROS_UTS_NS_CAPACITY; ++i) {
                if (table->uts_ns[i].in_use == 0U) {
                    new_uts = i;
                    break;
                }
            }
            if (new_uts >= MICROS_UTS_NS_CAPACITY) {
                build_container_reply(MICROS_PM_RESULT_NO_SPACE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
        }
        if ((arg0 & MICROS_CLONE_NEWPID) != 0U) {
            for (uint8_t i = 1U; i < MICROS_PID_NS_CAPACITY; ++i) {
                if (table->pid_ns[i].in_use == 0U) {
                    new_pid = i;
                    break;
                }
            }
            if (new_pid >= MICROS_PID_NS_CAPACITY) {
                build_container_reply(MICROS_PM_RESULT_NO_SPACE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
        }
        bool want_mnt = (arg0 & MICROS_CLONE_NEWNS) != 0U;
        bool want_net = (arg0 & MICROS_CLONE_NEWNET) != 0U;

        if ((want_mnt || want_net) && backend != NULL && backend->call != NULL) {
            uint64_t vfs_op = want_mnt
                ? MICROS_VFS_CONTAINER_UNSHARE_MNT
                : MICROS_VFS_CONTAINER_UNSHARE_NET;
            uint64_t vfs_args[5] = {
                vfs_op | ((uint64_t)proc->endpoint << 32),
                (want_mnt && want_net) ? UINT64_C(1) : UINT64_C(0),
                0U, 0U, 0U,
            };
            struct micros_pm_coordinator_control_result vfs_res;

            if (pm_coordinator_vfs_exchange(
                    coordinator, backend, backend_context,
                    MICROS_VFS_CONTROL_SYNC_CONTAINER, vfs_args, &vfs_res
                ) != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (vfs_res.result == MICROS_VFS_CONTROL_RESULT_ACCESS) {
                build_container_reply(MICROS_PM_RESULT_ACCESS, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (vfs_res.result == MICROS_VFS_CONTROL_RESULT_NO_SPACE) {
                build_container_reply(MICROS_PM_RESULT_NO_SPACE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (vfs_res.result == MICROS_VFS_CONTROL_RESULT_STATE) {
                build_container_reply(MICROS_PM_RESULT_STATE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (want_mnt && want_net) {
                uint8_t m = (uint8_t)(vfs_res.output[0] & UINT64_C(0xff));
                uint8_t n = (uint8_t)((vfs_res.output[0] >> 8) & UINT64_C(0xff));

                if (m >= MICROS_MNT_NS_CAPACITY || n >= MICROS_NET_NS_CAPACITY) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                new_mnt = m;
                new_net = n;
            } else if (want_mnt) {
                if (vfs_res.output[0] >= MICROS_MNT_NS_CAPACITY) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                new_mnt = (uint8_t)vfs_res.output[0];
            } else {
                if (vfs_res.output[0] >= MICROS_NET_NS_CAPACITY) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                new_net = (uint8_t)vfs_res.output[0];
            }
        }
        cp->mnt_ns = new_mnt;
        cp->net_ns = new_net;
        if ((arg0 & MICROS_CLONE_NEWUTS) != 0U) {
            uint8_t old_uts = cp->uts_ns;
            bool old_uts_freed = false;

            pm_common_copy_bytes(
                &table->uts_ns[new_uts], &table->uts_ns[old_uts], sizeof(table->uts_ns[new_uts])
            );
            table->uts_ns[new_uts].in_use = 1U;
            table->uts_ns[new_uts].refcount = 1U;
            cp->uts_ns = new_uts;
            if (table->uts_ns[old_uts].refcount > 0U) {
                --table->uts_ns[old_uts].refcount;
                if (old_uts != 0U && table->uts_ns[old_uts].refcount == 0U) {
                    pm_common_zero_bytes(&table->uts_ns[old_uts], sizeof(table->uts_ns[old_uts]));
                    old_uts_freed = true;
                }
            }
            if (sync_hostname_to_vfs(coordinator, backend, backend_context, new_uts)
                != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (old_uts_freed
                && sync_hostname_to_vfs(coordinator, backend, backend_context, old_uts)
                    != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        if ((arg0 & MICROS_CLONE_NEWPID) != 0U) {
            uint8_t old_pend = cp->pending_pid_ns;

            pm_common_zero_bytes(&table->pid_ns[new_pid], sizeof(table->pid_ns[new_pid]));
            table->pid_ns[new_pid].in_use = 1U;
            table->pid_ns[new_pid].refcount = 1U;
            cp->pending_pid_ns = new_pid;
            if (old_pend != 0U && table->pid_ns[old_pend].refcount > 0U) {
                --table->pid_ns[old_pend].refcount;
                if (table->pid_ns[old_pend].refcount == 0U) {
                    pm_common_zero_bytes(&table->pid_ns[old_pend], sizeof(table->pid_ns[old_pend]));
                }
            }
        }
        if ((arg0 & MICROS_CLONE_NEWUTS) != 0U) {
            if (sync_proc_to_vfs(coordinator, backend, backend_context, caller.slot)
                != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        build_container_reply(
            MICROS_PM_RESULT_OK, pack_container_ids(table, caller.slot), 0U, 0U, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    if (sub_op == MICROS_PM_CONTAINER_SETNS) {
        if (cp->pid_ns != 0U) {
            build_container_reply(MICROS_PM_RESULT_ACCESS, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (arg0 == MICROS_CLONE_NEWUTS) {
            if (arg1 >= MICROS_UTS_NS_CAPACITY || table->uts_ns[arg1].in_use == 0U) {
                build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            uint8_t old_uts = cp->uts_ns;
            if (old_uts != (uint8_t)arg1) {
                bool old_uts_freed = false;

                ++table->uts_ns[arg1].refcount;
                cp->uts_ns = (uint8_t)arg1;
                if (table->uts_ns[old_uts].refcount > 0U) {
                    --table->uts_ns[old_uts].refcount;
                    if (old_uts != 0U && table->uts_ns[old_uts].refcount == 0U) {
                        pm_common_zero_bytes(&table->uts_ns[old_uts], sizeof(table->uts_ns[old_uts]));
                        old_uts_freed = true;
                    }
                }
                if (sync_proc_to_vfs(coordinator, backend, backend_context, caller.slot)
                    != MICROS_PM_COORDINATOR_OK) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                if (old_uts_freed
                    && sync_hostname_to_vfs(coordinator, backend, backend_context, old_uts)
                        != MICROS_PM_COORDINATOR_OK) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
            }
        } else if (arg0 == MICROS_CLONE_NEWPID) {
            if (arg1 >= MICROS_PID_NS_CAPACITY || table->pid_ns[arg1].in_use == 0U) {
                build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (table->pid_ns[arg1].init_exited != 0U) {
                build_container_reply(MICROS_PM_RESULT_STATE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            uint8_t old_pend = cp->pending_pid_ns;
            if (arg1 == 0U) {
                cp->pending_pid_ns = 0U;
            } else {
                ++table->pid_ns[arg1].refcount;
                cp->pending_pid_ns = (uint8_t)arg1;
            }
            if (old_pend != 0U && table->pid_ns[old_pend].refcount > 0U) {
                --table->pid_ns[old_pend].refcount;
                if (table->pid_ns[old_pend].refcount == 0U) {
                    pm_common_zero_bytes(&table->pid_ns[old_pend], sizeof(table->pid_ns[old_pend]));
                }
            }
        } else if (arg0 == MICROS_CLONE_NEWNS) {
            if (arg1 >= MICROS_MNT_NS_CAPACITY) {
                build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (backend != NULL && backend->call != NULL) {
                uint64_t vfs_args[5] = {
                    MICROS_VFS_CONTAINER_SET_MNT_NS | ((uint64_t)proc->endpoint << 32),
                    arg1, 0U, 0U, 0U,
                };
                struct micros_pm_coordinator_control_result vfs_res;

                if (pm_coordinator_vfs_exchange(
                        coordinator, backend, backend_context,
                        MICROS_VFS_CONTROL_SYNC_CONTAINER, vfs_args, &vfs_res
                    ) != MICROS_PM_COORDINATOR_OK) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                if (vfs_res.result == MICROS_VFS_CONTROL_RESULT_ACCESS) {
                    build_container_reply(MICROS_PM_RESULT_ACCESS, 0U, 0U, 0U, &response->message);
                    return MICROS_PM_COORDINATOR_OK;
                }
                if (vfs_res.result == MICROS_VFS_CONTROL_RESULT_STATE) {
                    build_container_reply(MICROS_PM_RESULT_BUSY, 0U, 0U, 0U, &response->message);
                    return MICROS_PM_COORDINATOR_OK;
                }
                if (vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK) {
                    build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
                    return MICROS_PM_COORDINATOR_OK;
                }
            }
            cp->mnt_ns = (uint8_t)arg1;
        } else if (arg0 == MICROS_CLONE_NEWNET) {
            if (arg1 >= MICROS_NET_NS_CAPACITY) {
                build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (backend != NULL && backend->call != NULL) {
                uint64_t vfs_args[5] = {
                    MICROS_VFS_CONTAINER_SET_NET_NS | ((uint64_t)proc->endpoint << 32),
                    arg1, 0U, 0U, 0U,
                };
                struct micros_pm_coordinator_control_result vfs_res;

                if (pm_coordinator_vfs_exchange(
                        coordinator, backend, backend_context,
                        MICROS_VFS_CONTROL_SYNC_CONTAINER, vfs_args, &vfs_res
                    ) != MICROS_PM_COORDINATOR_OK) {
                    return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
                }
                if (vfs_res.result == MICROS_VFS_CONTROL_RESULT_ACCESS) {
                    build_container_reply(MICROS_PM_RESULT_ACCESS, 0U, 0U, 0U, &response->message);
                    return MICROS_PM_COORDINATOR_OK;
                }
                if (vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK) {
                    build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
                    return MICROS_PM_COORDINATOR_OK;
                }
            }
            cp->net_ns = (uint8_t)arg1;
        } else {
            build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        build_container_reply(
            MICROS_PM_RESULT_OK, pack_container_ids(table, caller.slot), 0U, 0U, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    if (sub_op == MICROS_PM_CONTAINER_SETHOSTNAME) {
        if (backend == NULL || backend->grant_copy_from == NULL) {
            build_container_reply(MICROS_PM_RESULT_STATE, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        char hbuf[MICROS_UTS_HOSTNAME_MAX];
        pm_common_zero_bytes(hbuf, sizeof(hbuf));
        micros_runtime_result_t st = backend->grant_copy_from(
            backend_context, proc->endpoint, (micros_grant_t)arg0, 0U,
            (uintptr_t)hbuf, arg1
        );
        if (st != MICROS_SYSCALL_ABI_OK) {
            if (!grant_failure_is_expected(st)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            build_container_reply(MICROS_PM_RESULT_GRANT, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (!hostname_bytes_are_valid(hbuf, arg1)) {
            build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        struct micros_pm_uts_ns *uts = &table->uts_ns[cp->uts_ns];
        pm_common_zero_bytes(uts->hostname, sizeof(uts->hostname));
        for (size_t i = 0U; i < arg1; ++i) {
            uts->hostname[i] = hbuf[i];
        }
        uts->hostname_len = (uint8_t)arg1;
        if (sync_hostname_to_vfs(coordinator, backend, backend_context, cp->uts_ns)
            != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        build_container_reply(MICROS_PM_RESULT_OK, 0U, 0U, 0U, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    if (sub_op == MICROS_PM_CONTAINER_CGROUP_CREATE || sub_op == MICROS_PM_CONTAINER_CGROUP_DELETE
        || sub_op == MICROS_PM_CONTAINER_CGROUP_ATTACH) {
        if (cp->pid_ns != 0U) {
            build_container_reply(MICROS_PM_RESULT_ACCESS, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (backend == NULL || backend->grant_copy_from == NULL) {
            build_container_reply(MICROS_PM_RESULT_STATE, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        char name_buf[MICROS_CGROUP_NAME_MAX];
        pm_common_zero_bytes(name_buf, sizeof(name_buf));
        micros_runtime_result_t st = backend->grant_copy_from(
            backend_context, proc->endpoint, (micros_grant_t)arg0, 0U,
            (uintptr_t)name_buf, arg1
        );
        if (st != MICROS_SYSCALL_ABI_OK) {
            if (!grant_failure_is_expected(st)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            build_container_reply(MICROS_PM_RESULT_GRANT, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        bool allow_root = (sub_op == MICROS_PM_CONTAINER_CGROUP_ATTACH);
        if (!cgroup_name_is_valid(name_buf, arg1, allow_root)) {
            build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }

        if (sub_op == MICROS_PM_CONTAINER_CGROUP_CREATE) {
            uint8_t existing = 0U;
            if (find_cgroup_by_name(table, name_buf, &existing)) {
                build_container_reply(MICROS_PM_RESULT_BUSY, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            uint8_t new_id = MICROS_CGROUP_CAPACITY;
            for (uint8_t i = 1U; i < MICROS_CGROUP_CAPACITY; ++i) {
                if (table->cgroups[i].in_use == 0U) {
                    new_id = i;
                    break;
                }
            }
            if (new_id >= MICROS_CGROUP_CAPACITY) {
                build_container_reply(MICROS_PM_RESULT_NO_SPACE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            struct micros_pm_cgroup *cg = &table->cgroups[new_id];
            pm_common_zero_bytes(cg, sizeof(*cg));
            cg->in_use = 1U;
            cg->id = new_id;
            cg->cpu_weight = MICROS_CGROUP_CPU_WEIGHT_DEFAULT;
            for (size_t i = 0U; i < arg1; ++i) {
                cg->name[i] = name_buf[i];
            }
            if (sync_cgroup_to_vfs(coordinator, backend, backend_context, new_id)
                != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            build_container_reply(MICROS_PM_RESULT_OK, new_id, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }

        if (sub_op == MICROS_PM_CONTAINER_CGROUP_DELETE) {
            uint8_t target_id = 0U;
            if (!find_cgroup_by_name(table, name_buf, &target_id) || target_id == 0U) {
                build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (table->cgroups[target_id].pids_current != 0U) {
                build_container_reply(MICROS_PM_RESULT_BUSY, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (sync_cgroup_to_vm(
                    coordinator, backend, backend_context,
                    MICROS_VM_CGROUP_RESET, 0U, target_id, 0U, NULL
                ) != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            pm_common_zero_bytes(&table->cgroups[target_id], sizeof(table->cgroups[target_id]));
            if (sync_cgroup_to_vfs(coordinator, backend, backend_context, target_id)
                != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            build_container_reply(MICROS_PM_RESULT_OK, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }

        /* MICROS_PM_CONTAINER_CGROUP_ATTACH */
        uint8_t target_cg = 0U;
        if (!find_cgroup_by_name(table, name_buf, &target_cg)) {
            build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        struct micros_pm_process_handle target_h = caller;
        if (val0 != 0U
            && (!pm_container_find_running_for_caller(table, caller.slot, val0, &target_h)
                || table->records[target_h.slot].state != MICROS_PM_PROCESS_RUNNING)) {
            build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        uint8_t old_cg = table->container[target_h.slot].cgroup_id;
        if (old_cg != target_cg) {
            if (target_cg != 0U
                && table->cgroups[target_cg].pids_max != 0U
                && table->cgroups[target_cg].pids_current >= table->cgroups[target_cg].pids_max) {
                ++table->cgroups[target_cg].pids_events;
                build_container_reply(MICROS_PM_RESULT_NO_SPACE, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (sync_cgroup_to_vm(
                    coordinator, backend, backend_context,
                    MICROS_VM_CGROUP_ATTACH, table->records[target_h.slot].endpoint,
                    target_cg, 0U, NULL
                ) != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            --table->cgroups[old_cg].pids_current;
            ++table->cgroups[target_cg].pids_current;
            table->container[target_h.slot].cgroup_id = target_cg;
            if (
                sync_proc_to_vfs(coordinator, backend, backend_context, target_h.slot)
                    != MICROS_PM_COORDINATOR_OK
                || sync_cgroup_to_vfs(coordinator, backend, backend_context, old_cg)
                    != MICROS_PM_COORDINATOR_OK
                || sync_cgroup_to_vfs(coordinator, backend, backend_context, target_cg)
                    != MICROS_PM_COORDINATOR_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            if (backend != NULL && backend->set_priority != NULL) {
                (void)backend->set_priority(
                    backend_context, table->records[target_h.slot].endpoint,
                    pm_container_effective_priority(table, target_h.slot)
                );
            }
        }
        build_container_reply(MICROS_PM_RESULT_OK, target_cg, 0U, 0U, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    if (sub_op == MICROS_PM_CONTAINER_CGROUP_SET_LIMIT) {
        if (cp->pid_ns != 0U) {
            build_container_reply(MICROS_PM_RESULT_ACCESS, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (backend == NULL || backend->grant_copy_from == NULL) {
            build_container_reply(MICROS_PM_RESULT_STATE, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        struct micros_cgroup_limit_wire wire;
        pm_common_zero_bytes(&wire, sizeof(wire));
        micros_runtime_result_t st = backend->grant_copy_from(
            backend_context, proc->endpoint, (micros_grant_t)arg0, 0U,
            (uintptr_t)&wire, sizeof(wire)
        );
        if (st != MICROS_SYSCALL_ABI_OK) {
            if (!grant_failure_is_expected(st)) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            build_container_reply(MICROS_PM_RESULT_GRANT, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        size_t nlen = 0U;
        while (nlen < sizeof(wire.name) && wire.name[nlen] != '\0') {
            ++nlen;
        }
        if (wire.reserved != 0U || nlen == sizeof(wire.name)
            || !cgroup_name_is_valid(wire.name, nlen, false)) {
            build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        uint8_t cg_id = 0U;
        if (!find_cgroup_by_name(table, wire.name, &cg_id) || cg_id == 0U) {
            build_container_reply(MICROS_PM_RESULT_NOT_FOUND, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        struct micros_pm_cgroup *cg = &table->cgroups[cg_id];

        if (wire.limit_kind == MICROS_CGROUP_LIMIT_PIDS_MAX) {
            if (wire.value > UINT32_MAX) {
                build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            cg->pids_max = (uint32_t)wire.value;
        } else if (wire.limit_kind == MICROS_CGROUP_LIMIT_MEMORY_MAX) {
            uint64_t pages = (wire.value == 0U)
                ? 0U
                : (((wire.value - UINT64_C(1)) / UINT64_C(4096)) + UINT64_C(1));
            if (pages > UINT32_MAX) {
                build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            if (sync_cgroup_to_vm(
                    coordinator, backend, backend_context,
                    MICROS_VM_CGROUP_SET_LIMIT, 0U, cg_id, pages, NULL
                ) != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            cg->memory_max_bytes = pages * UINT64_C(4096);
        } else if (wire.limit_kind == MICROS_CGROUP_LIMIT_CPU_WEIGHT) {
            if (wire.value < MICROS_CGROUP_CPU_WEIGHT_MIN
                || wire.value > MICROS_CGROUP_CPU_WEIGHT_MAX) {
                build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
                return MICROS_PM_COORDINATOR_OK;
            }
            cg->cpu_weight = (uint32_t)wire.value;
            apply_cgroup_priorities(table, backend, backend_context, cg_id);
        } else {
            build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        if (sync_cgroup_to_vfs(coordinator, backend, backend_context, cg_id)
            != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        build_container_reply(MICROS_PM_RESULT_OK, 0U, 0U, 0U, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    (void)val1;
    build_container_reply(MICROS_PM_RESULT_MALFORMED, 0U, 0U, 0U, &response->message);
    return MICROS_PM_COORDINATOR_OK;
}
