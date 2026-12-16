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
    sb_write_u32_le(&message->payload[0], MICROS_PM_PROTOCOL_VERSION);
    sb_write_u32_le(&message->payload[4], request_type);
    sb_write_u32_le(&message->payload[8], (uint32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        pm_common_write_u64_le(&message->payload[16], w0);
        pm_common_write_u64_le(&message->payload[24], w1);
        pm_common_write_u64_le(&message->payload[32], w2);
    }
}

bool pm_sandbox_blocks_setid(const struct micros_pm_table *table, uint16_t slot)
{
    if (table == NULL || slot >= MICROS_PM_PROCESS_CAPACITY) {
        return false;
    }
    return (table->sandbox[slot].flags
            & (MICROS_SANDBOX_FLAG_NO_NEW_PRIVS
               | MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE
               | MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE)) != 0U;
}

enum micros_pm_coordinator_error pm_sandbox_sync_peers(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t target_endpoint,
    const struct micros_pm_sandbox_state *sb
)
{
    if (backend == NULL || backend->call == NULL) {
        return MICROS_PM_COORDINATOR_OK;
    }
    {
        uint64_t vfs_args[5] = {
            MICROS_VFS_SYNC_SANDBOX_SET | ((uint64_t)target_endpoint << 32),
            (uint64_t)sb->flags | ((uint64_t)sb->promises << 32),
            (uint64_t)sb->exec_promises,
            0,
            0,
        };
        struct micros_pm_coordinator_control_result vfs_res;

        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_SYNC_SANDBOX, vfs_args, &vfs_res
            ) != MICROS_PM_COORDINATOR_OK
            || vfs_res.result != MICROS_VFS_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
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
        struct micros_pm_coordinator_control_result vm_res;

        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                MICROS_VM_CONTROL_SYNC_SANDBOX, vm_args, &vm_res
            ) != MICROS_PM_COORDINATOR_OK
            || vm_res.result != MICROS_VM_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_sandbox_on_exec(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t slot
)
{
    struct micros_pm_sandbox_state *sb = &coordinator->table->sandbox[slot];
    micros_endpoint_t ep = coordinator->table->records[slot].endpoint;

    if ((sb->flags & MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U) {
        sb->flags |= MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE;
        sb->promises = sb->exec_promises;
    }
    if (sb->flags == 0U && sb->promises == 0U) {
        return MICROS_PM_COORDINATOR_OK;
    }
    return pm_sandbox_sync_peers(coordinator, backend, backend_context, ep, sb);
}

enum micros_pm_coordinator_error pm_sandbox_drain_vfs_kills(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
)
{
    if (backend == NULL || backend->call == NULL) {
        return MICROS_PM_COORDINATOR_OK;
    }
    for (size_t iter = 0; iter < MICROS_PM_PROCESS_CAPACITY; ++iter) {
        uint64_t args[5] = {MICROS_VFS_SYNC_SANDBOX_POP_KILL, 0, 0, 0, 0};
        struct micros_pm_coordinator_control_result res;
        micros_endpoint_t victim_ep;
        struct micros_pm_process_handle victim;
        uint64_t victim_pid = 0;

        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_SYNC_SANDBOX, args, &res
            ) != MICROS_PM_COORDINATOR_OK
            || res.result != MICROS_VFS_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (res.output[0] == 0U) {
            break;
        }
        victim_ep = (micros_endpoint_t)res.output[0];
        if (
            micros_pm_find_running_by_endpoint(
                coordinator->table, victim_ep, &victim, &victim_pid
            ) != MICROS_PM_MODEL_OK
        ) {
            continue;
        }
        struct micros_pm_process_record *rec = &coordinator->table->records[victim.slot];
        if (rec->reaper) {
            continue;
        }
        bool deferred = false;
        enum micros_pm_coordinator_error err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, victim, MICROS_SIGSYS, &deferred
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (deferred) {
            rec->signals.deferred_kill_signal = MICROS_SIGSYS;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static uint32_t pm_message_required_promise(
    const struct micros_ipc_message *message,
    const struct micros_pm_process_record *caller
)
{
    switch (message->type) {
    case MICROS_PM_MESSAGE_FORK:
    case MICROS_PM_MESSAGE_WAIT:
    case MICROS_PM_MESSAGE_SETPGID:
    case MICROS_PM_MESSAGE_SETSID:
    case MICROS_PM_MESSAGE_PRIORITY:
        return MICROS_PLEDGE_PROC;
    case MICROS_PM_MESSAGE_AFFINITY: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);
        uint64_t pid = pm_common_read_u64_le(&message->payload[8]);

        if (flags == MICROS_PM_AFFINITY_GET && (pid == 0U || pid == caller->pid)) {
            return MICROS_PLEDGE_STDIO;
        }
        return MICROS_PLEDGE_PROC;
    }
    case MICROS_PM_MESSAGE_RLIMIT: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == MICROS_PM_RLIMIT_GET ? MICROS_PLEDGE_STDIO : MICROS_PLEDGE_PROC;
    }
    case MICROS_PM_MESSAGE_KILL: {
        uint64_t pid = pm_common_read_u64_le(&message->payload[8]);
        uint32_t scope = sb_read_u32_le(&message->payload[16]);

        if (scope == MICROS_PM_KILL_TARGET_PID && (pid == 0U || pid == caller->pid)) {
            return MICROS_PLEDGE_STDIO;
        }
        return MICROS_PLEDGE_PROC;
    }
    case MICROS_PM_MESSAGE_SIGQUEUE: {
        uint64_t target_pid = pm_common_read_u64_le(&message->payload[16]);

        if (target_pid == caller->pid) {
            return MICROS_PLEDGE_STDIO;
        }
        return MICROS_PLEDGE_PROC;
    }
    case MICROS_PM_MESSAGE_EXEC:
        return MICROS_PLEDGE_EXEC;
    case MICROS_PM_MESSAGE_SPAWN:
        return MICROS_PLEDGE_PROC | MICROS_PLEDGE_EXEC;
    case MICROS_PM_MESSAGE_SETUID:
    case MICROS_PM_MESSAGE_SETGID:
        return MICROS_PLEDGE_ID;
    case MICROS_PM_MESSAGE_GROUPS: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == MICROS_PM_GROUPS_GET ? MICROS_PLEDGE_STDIO : MICROS_PLEDGE_ID;
    }
    case MICROS_PM_MESSAGE_TCGETPGRP:
    case MICROS_PM_MESSAGE_TCSETPGRP:
    case MICROS_PM_MESSAGE_TIOCSCTTY:
        return MICROS_PLEDGE_TTY;
    case MICROS_PM_MESSAGE_PROCESS_LIST:
        return MICROS_PLEDGE_VMINFO;
    case MICROS_PM_MESSAGE_LOAD_INFO: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == MICROS_PM_LOAD_INFO_FLAG_SYSCONF
            ? MICROS_PLEDGE_STDIO : MICROS_PLEDGE_VMINFO;
    }
    case MICROS_PM_MESSAGE_PTRACE:
    case MICROS_PM_MESSAGE_SHUTDOWN:
    case MICROS_PM_MESSAGE_SERVICE:
        return MICROS_PLEDGE_ADMIN;
    case MICROS_PM_MESSAGE_CLOCK: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return flags == MICROS_PM_CLOCK_SETTIME ? MICROS_PLEDGE_ADMIN : MICROS_PLEDGE_STDIO;
    }
    case MICROS_PM_MESSAGE_CONTAINER: {
        uint32_t flags = sb_read_u32_le(&message->payload[4]);

        return (flags == MICROS_PM_CONTAINER_GET_INFO || flags == MICROS_PM_CONTAINER_CGROUP_QUERY)
            ? MICROS_PLEDGE_STDIO : MICROS_PLEDGE_ADMIN;
    }
    default:
        return MICROS_PLEDGE_STDIO;
    }
}

enum micros_pm_coordinator_error pm_sandbox_enforce_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response,
    bool *blocked_out
)
{
    struct micros_pm_process_handle caller;
    uint64_t caller_pid = 0;
    const struct micros_pm_sandbox_state *sb;
    struct micros_pm_process_record *rec;
    uint32_t need;

    *blocked_out = false;
    if (coordinator == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (
        !coordinator->table->runtime_enabled
        || message->type == MICROS_PM_MESSAGE_EXIT
        || message->type == MICROS_PM_MESSAGE_SANDBOX
        || micros_pm_find_running_by_endpoint(
            coordinator->table, message->source, &caller, &caller_pid
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_OK;
    }
    sb = &coordinator->table->sandbox[caller.slot];
    if ((sb->flags & MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE) == 0U) {
        return MICROS_PM_COORDINATOR_OK;
    }
    rec = &coordinator->table->records[caller.slot];
    need = pm_message_required_promise(message, rec);
    if ((sb->promises & need) == need) {
        return MICROS_PM_COORDINATOR_OK;
    }

    *blocked_out = true;
    if (
        (sb->promises & MICROS_PLEDGE_ERROR) != 0U
        || rec->reaper
        || backend == NULL
        || backend->kill_begin == NULL
    ) {
        pm_common_zero_bytes(response, sizeof(*response));
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = message->reply_token;
        build_sandbox_reply(message->type, MICROS_PM_RESULT_ACCESS, 0, 0, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }
    {
        bool deferred = false;
        enum micros_pm_coordinator_error err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, caller, MICROS_SIGSYS, &deferred
        );

        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (deferred) {
            rec->signals.deferred_kill_signal = MICROS_SIGSYS;
            pm_common_zero_bytes(response, sizeof(*response));
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = message->reply_token;
            build_sandbox_reply(message->type, MICROS_PM_RESULT_SANDBOX, 0, 0, 0, &response->message);
            return MICROS_PM_COORDINATOR_OK;
        }
        pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
        return MICROS_PM_COORDINATOR_OK;
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_sandbox_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    enum micros_pm_result rejection = MICROS_PM_RESULT_OK;
    enum pm_coordinator_step step;
    struct micros_pm_process_record *proc;
    struct micros_pm_sandbox_state *sb;
    struct micros_pm_sandbox_state next;

    if (coordinator == NULL || message == NULL || response == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_SANDBOX, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_zero_bytes(response, sizeof(*response));
    response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    response->reply_token = message->reply_token;
    if (step == PM_COORDINATOR_REJECTED) {
        build_sandbox_reply(MICROS_PM_MESSAGE_SANDBOX, rejection, 0, 0, 0, &response->message);
        return MICROS_PM_COORDINATOR_OK;
    }

    proc = &coordinator->table->records[caller.slot];
    sb = &coordinator->table->sandbox[caller.slot];
    next = *sb;

    switch (request.flags) {
    case MICROS_PM_SANDBOX_OP_GET:
        build_sandbox_reply(
            MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_OK,
            (uint64_t)sb->flags, (uint64_t)sb->promises, (uint64_t)sb->exec_promises,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;

    case MICROS_PM_SANDBOX_OP_SET_NO_NEW_PRIVS:
        if (
            (request.time_arg0 & MICROS_PM_SANDBOX_NNP_IF_NONROOT) == 0U
            || proc->euid != MICROS_CRED_UID_ROOT
        ) {
            next.flags |= MICROS_SANDBOX_FLAG_NO_NEW_PRIVS;
        }
        if (next.flags != sb->flags) {
            if (pm_sandbox_sync_peers(
                    coordinator, backend, backend_context, proc->endpoint, &next
                ) != MICROS_PM_COORDINATOR_OK) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            *sb = next;
        }
        build_sandbox_reply(
            MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_OK,
            (uint64_t)sb->flags, (uint64_t)sb->promises, (uint64_t)sb->exec_promises,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;

    case MICROS_PM_SANDBOX_OP_PLEDGE: {
        uint32_t subflags = request.time_arg0;
        uint32_t new_cur = (uint32_t)request.time_val0;
        uint32_t new_exec = (uint32_t)request.time_val1;
        bool was_pledged = (sb->flags & MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U;

        if ((subflags & MICROS_PM_SANDBOX_PLEDGE_SET_CUR) != 0U) {
            if (was_pledged && (new_cur & ~sb->promises) != 0U) {
                build_sandbox_reply(
                    MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_ACCESS, 0, 0, 0, &response->message
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            next.flags |= MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE;
            next.promises = new_cur;
            if (
                (subflags & MICROS_PM_SANDBOX_PLEDGE_SET_EXEC) == 0U
                && (next.flags & MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U
            ) {
                /* Narrowing current promises without SET_EXEC must also clamp exec_promises
                 * so a subsequent execve/spawn cannot re-grant dropped promises. */
                next.exec_promises &= next.promises;
            }
        }
        if ((subflags & MICROS_PM_SANDBOX_PLEDGE_SET_EXEC) != 0U) {
            if ((sb->flags & MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U
                && (new_exec & ~sb->exec_promises) != 0U) {
                build_sandbox_reply(
                    MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_ACCESS, 0, 0, 0, &response->message
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            if (was_pledged && (new_exec & ~next.promises) != 0U) {
                build_sandbox_reply(
                    MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_ACCESS, 0, 0, 0, &response->message
                );
                return MICROS_PM_COORDINATOR_OK;
            }
            next.flags |= MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE;
            next.exec_promises = new_exec;
        }
        if (proc->euid != MICROS_CRED_UID_ROOT) {
            next.flags |= MICROS_SANDBOX_FLAG_NO_NEW_PRIVS;
        }
        if (pm_sandbox_sync_peers(
                coordinator, backend, backend_context, proc->endpoint, &next
            ) != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        *sb = next;
        build_sandbox_reply(
            MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_OK,
            (uint64_t)sb->flags, (uint64_t)sb->promises, (uint64_t)sb->exec_promises,
            &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }

    case MICROS_PM_SANDBOX_OP_KILL_SELF: {
        if (proc->reaper || backend == NULL || backend->kill_begin == NULL) {
            build_sandbox_reply(
                MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_ACCESS, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        bool deferred = false;
        enum micros_pm_coordinator_error err = pm_coordinator_kill_process(
            coordinator, backend, backend_context, caller, MICROS_SIGSYS, &deferred
        );
        if (err != MICROS_PM_COORDINATOR_OK) {
            return err;
        }
        if (deferred) {
            proc->signals.deferred_kill_signal = MICROS_SIGSYS;
            build_sandbox_reply(
                MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_SANDBOX, 0, 0, 0, &response->message
            );
            return MICROS_PM_COORDINATOR_OK;
        }
        pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED, response);
        return MICROS_PM_COORDINATOR_OK;
    }

    default:
        build_sandbox_reply(
            MICROS_PM_MESSAGE_SANDBOX, MICROS_PM_RESULT_MALFORMED, 0, 0, 0, &response->message
        );
        return MICROS_PM_COORDINATOR_OK;
    }
}
