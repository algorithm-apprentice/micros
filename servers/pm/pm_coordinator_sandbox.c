#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

#include "micros/sandbox.h"
#include "micros/vfs.h"
#include "micros/vm_service.h"

static uint32_t sb_read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static void sb_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void build_sandbox_reply(
    uint32_t request_type,
    enum pm_result result,
    uint64_t w0,
    uint64_t w1,
    uint64_t w2,
    struct ipc_message *message
)
{
    pm_common_zero_bytes(message, sizeof(*message));
    message->source = ENDPOINT_NONE;
    message->type = PM_MESSAGE_RESULT;
    sb_write_u32_le(&message->payload[0], PM_PROTOCOL_VERSION);
    sb_write_u32_le(&message->payload[4], request_type);
    sb_write_u32_le(&message->payload[8], (uint32_t)result);
    if (result == PM_RESULT_OK) {
        pm_common_write_u64_le(&message->payload[16], w0);
        pm_common_write_u64_le(&message->payload[24], w1);
        pm_common_write_u64_le(&message->payload[32], w2);
    }
}

bool pm_sandbox_blocks_setid(const struct pm_table *table, uint16_t slot)
{
    if (table == NULL || slot >= PM_PROCESS_CAPACITY) {
        return false;
    }
    return (table->sandbox[slot].flags
            & (SANDBOX_FLAG_NO_NEW_PRIVS
               | SANDBOX_FLAG_PLEDGE_ACTIVE
               | SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE)) != 0U;
}

enum pm_coordinator_error pm_sandbox_sync_peers(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    endpoint_t target_endpoint,
    const struct pm_sandbox_state *sb
)
{
    if (backend == NULL || backend->call == NULL) {
        return PM_COORDINATOR_OK;
    }
    {
        uint64_t vfs_args[5] = {
            VFS_SYNC_SANDBOX_SET | ((uint64_t)target_endpoint << 32),
            (uint64_t)sb->flags | ((uint64_t)sb->promises << 32),
            (uint64_t)sb->exec_promises,
            0,
            0,
        };
        struct pm_coordinator_control_result vfs_res;

        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                VFS_CONTROL_SYNC_SANDBOX, vfs_args, &vfs_res
            ) != PM_COORDINATOR_OK
            || vfs_res.result != VFS_CONTROL_RESULT_OK
        ) {
            return PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    {
        uint64_t vm_args[5] = {
            target_endpoint,
            (uint64_t)sb->flags,
            (uint64_t)sb->promises,
            0,
            0,
        };
        struct pm_coordinator_control_result vm_res;

        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                VM_CONTROL_SYNC_SANDBOX, vm_args, &vm_res
            ) != PM_COORDINATOR_OK
            || vm_res.result != VM_CONTROL_RESULT_OK
        ) {
            return PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    return PM_COORDINATOR_OK;
}

enum pm_coordinator_error pm_sandbox_on_exec(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t slot,
    bool ldso_bootstrap
)
{
    struct pm_sandbox_state *sb = &coordinator->table->sandbox[slot];
    endpoint_t ep = coordinator->table->records[slot].endpoint;

    sb->flags &= ~SANDBOX_FLAG_LDSO_BOOTSTRAP;
    if ((sb->flags & SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U) {
        sb->flags |= SANDBOX_FLAG_PLEDGE_ACTIVE;
        sb->promises = sb->exec_promises;
    }
    if (ldso_bootstrap && (sb->flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U) {
        sb->flags |= SANDBOX_FLAG_LDSO_BOOTSTRAP;
    }
    if (sb->flags == 0U && sb->promises == 0U) {
        return PM_COORDINATOR_OK;
    }
    return pm_sandbox_sync_peers(coordinator, backend, backend_context, ep, sb);
}

enum pm_coordinator_error pm_sandbox_drain_vfs_kills(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
)
{
    if (backend == NULL || backend->call == NULL) {
        return PM_COORDINATOR_OK;
    }
    for (size_t iter = 0; iter < PM_PROCESS_CAPACITY; ++iter) {
        uint64_t args[5] = {VFS_SYNC_SANDBOX_POP_KILL, 0, 0, 0, 0};
        struct pm_coordinator_control_result res;
        endpoint_t victim_ep;
        struct pm_process_handle victim;
        uint64_t victim_pid = 0;

        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                VFS_CONTROL_SYNC_SANDBOX, args, &res
            ) != PM_COORDINATOR_OK
            || res.result != VFS_CONTROL_RESULT_OK
        ) {
            return PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (res.output[0] == 0U) {
            break;
        }
        victim_ep = (endpoint_t)res.output[0];
        if (
            pm_core_find_running_by_endpoint_prevalidated(
                coordinator->table, victim_ep, &victim, &victim_pid
            ) != PM_MODEL_OK
        ) {
            continue;
        }
        struct pm_process_record *rec = &coordinator->table->records[victim.slot];
        if (rec->reaper) {
            continue;
        }
        bool deferred = false;
        enum pm_coordinator_error err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, victim, KSIGSYS, &deferred
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        if (deferred) {
            rec->signals.deferred_kill_signal = KSIGSYS;
        }
    }
    return PM_COORDINATOR_OK;
}

static uint32_t pm_message_required_promise(
    const struct ipc_message *message,
    const struct pm_process_record *caller
)
{
    switch (message->type) {
    case PM_MESSAGE_FORK:
    case PM_MESSAGE_WAIT:
    case PM_MESSAGE_SETPGID:
    case PM_MESSAGE_SETSID:
    case PM_MESSAGE_PRIORITY:
        return SANDBOX_PLEDGE_PROC;
    case PM_MESSAGE_AFFINITY: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);
        uint64_t pid = pm_common_read_u64_le(&message->payload[8]);

        if (flags == PM_AFFINITY_GET && (pid == 0U || pid == caller->pid)) {
            return SANDBOX_PLEDGE_STDIO;
        }
        return SANDBOX_PLEDGE_PROC;
    }
    case PM_MESSAGE_RLIMIT: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == PM_RLIMIT_GET ? SANDBOX_PLEDGE_STDIO : SANDBOX_PLEDGE_PROC;
    }
    case PM_MESSAGE_KILL: {
        uint64_t pid = pm_common_read_u64_le(&message->payload[8]);
        uint32_t scope = sb_read_u32_le(&message->payload[16]);

        if (scope == PM_KILL_TARGET_PID && (pid == 0U || pid == caller->pid)) {
            return SANDBOX_PLEDGE_STDIO;
        }
        return SANDBOX_PLEDGE_PROC;
    }
    case PM_MESSAGE_SIGQUEUE: {
        uint64_t target_pid = pm_common_read_u64_le(&message->payload[16]);

        if (target_pid == caller->pid) {
            return SANDBOX_PLEDGE_STDIO;
        }
        return SANDBOX_PLEDGE_PROC;
    }
    case PM_MESSAGE_EXEC:
        return SANDBOX_PLEDGE_EXEC;
    case PM_MESSAGE_SPAWN:
        return SANDBOX_PLEDGE_PROC | SANDBOX_PLEDGE_EXEC;
    case PM_MESSAGE_SETUID:
    case PM_MESSAGE_SETGID:
        return SANDBOX_PLEDGE_ID;
    case PM_MESSAGE_GROUPS: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == PM_GROUPS_GET ? SANDBOX_PLEDGE_STDIO : SANDBOX_PLEDGE_ID;
    }
    case PM_MESSAGE_TCGETPGRP:
    case PM_MESSAGE_TCSETPGRP:
    case PM_MESSAGE_TIOCSCTTY:
        return SANDBOX_PLEDGE_TTY;
    case PM_MESSAGE_PROCESS_LIST:
        return SANDBOX_PLEDGE_VMINFO;
    case PM_MESSAGE_LOAD_INFO: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == PM_LOAD_INFO_FLAG_SYSCONF
            ? SANDBOX_PLEDGE_STDIO : SANDBOX_PLEDGE_VMINFO;
    }
    case PM_MESSAGE_PTRACE:
    case PM_MESSAGE_SHUTDOWN:
    case PM_MESSAGE_SERVICE: {
        uint32_t op = sb_read_u32_le(&message->payload[4]);

        if (
            op == PM_SERVICE_OP_QUERY
            || op == PM_SERVICE_OP_LU_AWAIT
            || op == PM_SERVICE_OP_LU_HANDOFF
            || op == PM_SERVICE_OP_LU_REFUSE
            || op == PM_SERVICE_OP_LU_COMMIT
        ) {
            return SANDBOX_PLEDGE_STDIO;
        }
        return SANDBOX_PLEDGE_ADMIN;
    }
    case PM_MESSAGE_CLOCK: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == PM_CLOCK_SETTIME ? SANDBOX_PLEDGE_ADMIN : SANDBOX_PLEDGE_STDIO;
    }
    case PM_MESSAGE_CONTAINER: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return (flags == PM_CONTAINER_GET_INFO || flags == PM_CONTAINER_CGROUP_QUERY)
            ? SANDBOX_PLEDGE_STDIO : SANDBOX_PLEDGE_ADMIN;
    }
    default:
        return SANDBOX_PLEDGE_STDIO;
    }
}

enum pm_coordinator_error pm_sandbox_enforce_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response,
    bool *blocked_out
)
{
    struct pm_process_handle caller;
    uint64_t caller_pid = 0;
    const struct pm_sandbox_state *sb;
    struct pm_process_record *rec;
    uint32_t need;

    *blocked_out = false;
    if (coordinator == NULL || message == NULL || response == NULL) {
        return PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (
        !coordinator->table->runtime_enabled
        || message->type == PM_MESSAGE_EXIT
        || message->type == PM_MESSAGE_SANDBOX
        || !pm_common_find_running_by_endpoint_fast(
            coordinator->table, message->source, &caller, &caller_pid
        )
    ) {
        return PM_COORDINATOR_OK;
    }
    sb = &coordinator->table->sandbox[caller.slot];
    if ((sb->flags & SANDBOX_FLAG_PLEDGE_ACTIVE) == 0U) {
        return PM_COORDINATOR_OK;
    }
    rec = &coordinator->table->records[caller.slot];
    need = pm_message_required_promise(message, rec);
    if ((sb->promises & need) == need) {
        return PM_COORDINATOR_OK;
    }

    *blocked_out = true;
    if (
        (sb->promises & SANDBOX_PLEDGE_ERROR) != 0U
        || rec->reaper
        || backend == NULL
        || backend->kill_begin == NULL
    ) {
        pm_common_zero_bytes(response, sizeof(*response));
        response->kind = PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = message->reply_token;
        build_sandbox_reply(message->type, PM_RESULT_ACCESS, 0, 0, 0, &response->message);
        return PM_COORDINATOR_OK;
    }
    {
        bool deferred = false;
        enum pm_coordinator_error err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, caller, KSIGSYS, &deferred
        );

        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        if (deferred) {
            rec->signals.deferred_kill_signal = KSIGSYS;
            pm_common_zero_bytes(response, sizeof(*response));
            response->kind = PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = message->reply_token;
            build_sandbox_reply(message->type, PM_RESULT_SANDBOX, 0, 0, 0, &response->message);
            return PM_COORDINATOR_OK;
        }
        pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
        return PM_COORDINATOR_OK;
    }
}

enum pm_coordinator_error pm_coordinator_sandbox_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
)
{
    struct pm_request request;
    struct pm_process_handle caller;
    enum pm_result rejection = PM_RESULT_OK;
    enum pm_coordinator_step step;
    struct pm_process_record *proc;
    struct pm_sandbox_state *sb;
    struct pm_sandbox_state next;

    if (coordinator == NULL || message == NULL || response == NULL) {
        return PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, PM_MESSAGE_SANDBOX, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_zero_bytes(response, sizeof(*response));
    response->kind = PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = message->reply_token;
    if (step == PM_COORDINATOR_REJECTED) {
        build_sandbox_reply(PM_MESSAGE_SANDBOX, rejection, 0, 0, 0, &response->message);
        return PM_COORDINATOR_OK;
    }

    proc = &coordinator->table->records[caller.slot];
    sb = &coordinator->table->sandbox[caller.slot];
    next = *sb;

    switch (request.flags) {
    case PM_SANDBOX_OP_GET:
        build_sandbox_reply(
            PM_MESSAGE_SANDBOX, PM_RESULT_OK,
            (uint64_t)sb->flags, (uint64_t)sb->promises, (uint64_t)sb->exec_promises,
            &response->message
        );
        return PM_COORDINATOR_OK;

    case PM_SANDBOX_OP_SET_NO_NEW_PRIVS:
        if (
            (request.time_arg0 & PM_SANDBOX_NNP_IF_NONROOT) == 0U
            || proc->euid != PM_CRED_UID_ROOT
        ) {
            next.flags |= SANDBOX_FLAG_NO_NEW_PRIVS;
        }
        if (next.flags != sb->flags) {
            if (pm_sandbox_sync_peers(
                    coordinator, backend, backend_context, proc->endpoint, &next
                ) != PM_COORDINATOR_OK) {
                return PM_COORDINATOR_ERROR_INVARIANT;
            }
            *sb = next;
        }
        build_sandbox_reply(
            PM_MESSAGE_SANDBOX, PM_RESULT_OK,
            (uint64_t)sb->flags, (uint64_t)sb->promises, (uint64_t)sb->exec_promises,
            &response->message
        );
        return PM_COORDINATOR_OK;

    case PM_SANDBOX_OP_PLEDGE: {
        uint32_t subflags = request.time_arg0;
        uint32_t new_cur = (uint32_t)request.time_val0;
        uint32_t new_exec = (uint32_t)request.time_val1;
        bool was_pledged = (sb->flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U;

        if ((subflags & PM_SANDBOX_PLEDGE_SET_CUR) != 0U) {
            if (was_pledged && (new_cur & ~sb->promises) != 0U) {
                build_sandbox_reply(
                    PM_MESSAGE_SANDBOX, PM_RESULT_ACCESS, 0, 0, 0, &response->message
                );
                return PM_COORDINATOR_OK;
            }
            next.flags |= SANDBOX_FLAG_PLEDGE_ACTIVE;
            next.promises = new_cur;
            if (
                (subflags & PM_SANDBOX_PLEDGE_SET_EXEC) == 0U
                && (next.flags & SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U
            ) {
                /* Narrowing current promises without SET_EXEC must also clamp exec_promises
                 * so a subsequent execve/spawn cannot re-grant dropped promises. */
                next.exec_promises &= next.promises;
            }
        }
        if ((subflags & PM_SANDBOX_PLEDGE_SET_EXEC) != 0U) {
            if ((sb->flags & SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U
                && (new_exec & ~sb->exec_promises) != 0U) {
                build_sandbox_reply(
                    PM_MESSAGE_SANDBOX, PM_RESULT_ACCESS, 0, 0, 0, &response->message
                );
                return PM_COORDINATOR_OK;
            }
            if (was_pledged && (new_exec & ~next.promises) != 0U) {
                build_sandbox_reply(
                    PM_MESSAGE_SANDBOX, PM_RESULT_ACCESS, 0, 0, 0, &response->message
                );
                return PM_COORDINATOR_OK;
            }
            next.flags |= SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE;
            next.exec_promises = new_exec;
        }
        if (proc->euid != PM_CRED_UID_ROOT) {
            next.flags |= SANDBOX_FLAG_NO_NEW_PRIVS;
        }
        if (pm_sandbox_sync_peers(
                coordinator, backend, backend_context, proc->endpoint, &next
            ) != PM_COORDINATOR_OK) {
            return PM_COORDINATOR_ERROR_INVARIANT;
        }
        *sb = next;
        build_sandbox_reply(
            PM_MESSAGE_SANDBOX, PM_RESULT_OK,
            (uint64_t)sb->flags, (uint64_t)sb->promises, (uint64_t)sb->exec_promises,
            &response->message
        );
        return PM_COORDINATOR_OK;
    }

    case PM_SANDBOX_OP_KILL_SELF: {
        if (proc->reaper || backend == NULL || backend->kill_begin == NULL) {
            build_sandbox_reply(
                PM_MESSAGE_SANDBOX, PM_RESULT_ACCESS, 0, 0, 0, &response->message
            );
            return PM_COORDINATOR_OK;
        }
        bool deferred = false;
        enum pm_coordinator_error err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, caller, KSIGSYS, &deferred
        );
        if (err != PM_COORDINATOR_OK) {
            return err;
        }
        if (deferred) {
            proc->signals.deferred_kill_signal = KSIGSYS;
            build_sandbox_reply(
                PM_MESSAGE_SANDBOX, PM_RESULT_SANDBOX, 0, 0, 0, &response->message
            );
            return PM_COORDINATOR_OK;
        }
        pm_coordinator_no_reply_response(PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
        return PM_COORDINATOR_OK;
    }

    case PM_SANDBOX_OP_SEAL_LDSO:
        if ((sb->flags & SANDBOX_FLAG_LDSO_BOOTSTRAP) != 0U) {
            next.flags &= ~SANDBOX_FLAG_LDSO_BOOTSTRAP;
            if (pm_sandbox_sync_peers(
                    coordinator, backend, backend_context, proc->endpoint, &next
                ) != PM_COORDINATOR_OK) {
                return PM_COORDINATOR_ERROR_INVARIANT;
            }
            *sb = next;
        }
        build_sandbox_reply(
            PM_MESSAGE_SANDBOX, PM_RESULT_OK,
            (uint64_t)sb->flags, (uint64_t)sb->promises, (uint64_t)sb->exec_promises,
            &response->message
        );
        return PM_COORDINATOR_OK;

    default:
        build_sandbox_reply(
            PM_MESSAGE_SANDBOX, PM_RESULT_MALFORMED, 0, 0, 0, &response->message
        );
        return PM_COORDINATOR_OK;
    }
}
