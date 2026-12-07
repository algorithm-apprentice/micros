#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

static bool cred_backend_is_complete(const struct micros_pm_coordinator_backend *backend)
{
    return backend != NULL && backend->call != NULL;
}

bool pm_cred_can_signal(
    const struct micros_pm_process_record *caller,
    const struct micros_pm_process_record *target,
    uint32_t signo
)
{
    if (caller == NULL || target == NULL) {
        return false;
    }
    if (caller->euid == MICROS_CRED_UID_ROOT) {
        return true;
    }
    if (
        caller->ruid == target->ruid
        || caller->ruid == target->suid
        || caller->euid == target->ruid
        || caller->euid == target->suid
    ) {
        return true;
    }
    return signo == MICROS_SIGCONT && caller->sid != 0 && caller->sid == target->sid;
}

enum micros_pm_coordinator_error pm_cred_sync_ids_to_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_process_record *record
)
{
    uint64_t args[5] = {
        MICROS_VFS_SYNC_CRED_IDS | ((uint64_t)record->endpoint << 32),
        (uint64_t)record->ruid | ((uint64_t)record->euid << 32),
        (uint64_t)record->rgid | ((uint64_t)record->egid << 32),
        0,
        0,
    };
    struct micros_pm_coordinator_control_result res;

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context, MICROS_VFS_CONTROL_SYNC_CRED, args, &res
        ) != MICROS_PM_COORDINATOR_OK
        || res.result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error cred_sync_groups_to_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_process_record *record
)
{
    uint64_t args[5] = {
        MICROS_VFS_SYNC_CRED_GROUPS
            | ((uint64_t)record->ngroups << 8)
            | ((uint64_t)record->endpoint << 32),
        (uint64_t)record->groups[0] | ((uint64_t)record->groups[1] << 32),
        (uint64_t)record->groups[2] | ((uint64_t)record->groups[3] << 32),
        (uint64_t)record->groups[4] | ((uint64_t)record->groups[5] << 32),
        (uint64_t)record->groups[6] | ((uint64_t)record->groups[7] << 32),
    };
    struct micros_pm_coordinator_control_result res;

    if (
        pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context, MICROS_VFS_CONTROL_SYNC_CRED, args, &res
        ) != MICROS_PM_COORDINATOR_OK
        || res.result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error pm_cred_apply_exec_setid(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_record *record,
    uint64_t setid_mask,
    uint64_t owner_word
)
{
    uint32_t exec_uid = (uint32_t)owner_word;
    uint32_t exec_gid = (uint32_t)(owner_word >> 32);
    bool changed = false;

    if ((setid_mask & MICROS_VFS_MODE_ISUID) != 0) {
        if (record->euid != exec_uid) {
            changed = true;
        }
        record->euid = exec_uid;
        record->suid = exec_uid;
    }
    if ((setid_mask & MICROS_VFS_MODE_ISGID) != 0) {
        if (record->egid != exec_gid) {
            changed = true;
        }
        record->egid = exec_gid;
        record->sgid = exec_gid;
    }
    if (changed) {
        return pm_cred_sync_ids_to_vfs(coordinator, backend, backend_context, record);
    }
    return MICROS_PM_COORDINATOR_OK;
}

static bool cred_id_matches_any(uint32_t val, uint32_t r, uint32_t e, uint32_t s)
{
    return val == r || val == e || val == s;
}

static enum micros_pm_result cred_apply_uid_or_gid(
    bool is_uid,
    uint32_t mode,
    uint32_t a,
    uint32_t b,
    uint32_t c,
    uint32_t caller_euid,
    uint32_t *r_io,
    uint32_t *e_io,
    uint32_t *s_io
)
{
    uint32_t r = *r_io;
    uint32_t e = *e_io;
    uint32_t s = *s_io;
    bool priv = caller_euid == MICROS_CRED_UID_ROOT;

    (void)is_uid;
    switch (mode) {
    case MICROS_PM_CRED_SET_UID:
        if (a == MICROS_CRED_NO_CHANGE) {
            return MICROS_PM_RESULT_MALFORMED;
        }
        if (priv) {
            *r_io = a;
            *e_io = a;
            *s_io = a;
            return MICROS_PM_RESULT_OK;
        }
        if (a == r || a == s) {
            *e_io = a;
            return MICROS_PM_RESULT_OK;
        }
        return MICROS_PM_RESULT_ACCESS;
    case MICROS_PM_CRED_SET_EUID:
        if (a == MICROS_CRED_NO_CHANGE) {
            return MICROS_PM_RESULT_MALFORMED;
        }
        if (priv || cred_id_matches_any(a, r, e, s)) {
            *e_io = a;
            return MICROS_PM_RESULT_OK;
        }
        return MICROS_PM_RESULT_ACCESS;
    case MICROS_PM_CRED_SET_REUID: {
        uint32_t new_r = a == MICROS_CRED_NO_CHANGE ? r : a;
        uint32_t new_e = b == MICROS_CRED_NO_CHANGE ? e : b;

        if (!priv) {
            if (a != MICROS_CRED_NO_CHANGE && a != r && a != e) {
                return MICROS_PM_RESULT_ACCESS;
            }
            if (b != MICROS_CRED_NO_CHANGE && !cred_id_matches_any(b, r, e, s)) {
                return MICROS_PM_RESULT_ACCESS;
            }
        }
        *r_io = new_r;
        *e_io = new_e;
        if (a != MICROS_CRED_NO_CHANGE || (b != MICROS_CRED_NO_CHANGE && b != r)) {
            *s_io = new_e;
        }
        return MICROS_PM_RESULT_OK;
    }
    case MICROS_PM_CRED_SET_RESUID: {
        uint32_t new_r = a == MICROS_CRED_NO_CHANGE ? r : a;
        uint32_t new_e = b == MICROS_CRED_NO_CHANGE ? e : b;
        uint32_t new_s = c == MICROS_CRED_NO_CHANGE ? s : c;

        if (!priv) {
            if (
                (a != MICROS_CRED_NO_CHANGE && !cred_id_matches_any(a, r, e, s))
                || (b != MICROS_CRED_NO_CHANGE && !cred_id_matches_any(b, r, e, s))
                || (c != MICROS_CRED_NO_CHANGE && !cred_id_matches_any(c, r, e, s))
            ) {
                return MICROS_PM_RESULT_ACCESS;
            }
        }
        *r_io = new_r;
        *e_io = new_e;
        *s_io = new_s;
        return MICROS_PM_RESULT_OK;
    }
    default:
        return MICROS_PM_RESULT_MALFORMED;
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_cred_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    struct micros_pm_process_record *rec;
    enum micros_pm_result rejection;
    enum pm_coordinator_step step;

    if (
        coordinator == NULL || message == NULL || response == NULL
        || !cred_backend_is_complete(backend)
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
    rec = &coordinator->table->records[caller.slot];
    if (request.type == MICROS_PM_MESSAGE_GETCRED) {
        pm_common_zero_bytes(response, sizeof(*response));
        if (
            micros_pm_build_cred_result(
                MICROS_PM_RESULT_OK, rec->ngroups,
                rec->ruid, rec->euid, rec->suid, rec->rgid, rec->egid, rec->sgid,
                &response->message
            ) != MICROS_PM_MODEL_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
        response->reply_token = request.reply_token;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (request.type == MICROS_PM_MESSAGE_SETUID || request.type == MICROS_PM_MESSAGE_SETGID) {
        bool is_uid = request.type == MICROS_PM_MESSAGE_SETUID;
        uint32_t new_r = is_uid ? rec->ruid : rec->rgid;
        uint32_t new_e = is_uid ? rec->euid : rec->egid;
        uint32_t new_s = is_uid ? rec->suid : rec->sgid;
        enum micros_pm_result res = cred_apply_uid_or_gid(
            is_uid, request.flags, request.cred_a, request.cred_b, request.cred_c,
            rec->euid, &new_r, &new_e, &new_s
        );

        if (res == MICROS_PM_RESULT_OK) {
            if (is_uid) {
                rec->ruid = new_r;
                rec->euid = new_e;
                rec->suid = new_s;
            } else {
                rec->rgid = new_r;
                rec->egid = new_e;
                rec->sgid = new_s;
            }
            if (
                pm_cred_sync_ids_to_vfs(coordinator, backend, backend_context, rec)
                    != MICROS_PM_COORDINATOR_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
        }
        return pm_coordinator_reply_response(
            request.type, request.reply_token, res, 0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (request.type == MICROS_PM_MESSAGE_GROUPS) {
        if (request.flags == MICROS_PM_GROUPS_GET) {
            pm_common_zero_bytes(response, sizeof(*response));
            if (
                micros_pm_build_groups_result(
                    MICROS_PM_RESULT_OK, rec->ngroups, rec->groups, &response->message
                ) != MICROS_PM_MODEL_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            response->kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
            response->reply_token = request.reply_token;
            return MICROS_PM_COORDINATOR_OK;
        }
        if (rec->euid != MICROS_CRED_UID_ROOT) {
            return pm_coordinator_reply_response(
                MICROS_PM_MESSAGE_GROUPS, request.reply_token, MICROS_PM_RESULT_ACCESS,
                0, MICROS_PM_EXIT_NONE, 0, response
            );
        }
        rec->ngroups = (uint8_t)request.cred_count;
        for (size_t i = 0; i < MICROS_CRED_GROUPS_MAX; ++i) {
            rec->groups[i] = i < request.cred_count ? request.cred_groups[i] : 0;
        }
        if (
            cred_sync_groups_to_vfs(coordinator, backend, backend_context, rec)
                != MICROS_PM_COORDINATOR_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_GROUPS, request.reply_token, MICROS_PM_RESULT_OK,
            0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
}
