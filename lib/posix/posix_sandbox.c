#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <sys/sandbox.h>
#include <unistd.h>

#include "micros/sandbox.h"

int micros_set_no_new_privs(void)
{
    struct micros_application_pm_result pm_res = {0};
    enum micros_application_client_error err = micros_application_pm_sandbox(
        MICROS_PM_SANDBOX_OP_SET_NO_NEW_PRIVS, 0U, 0U, 0U, NULL, NULL, NULL, &pm_res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || pm_res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, pm_res.result);
    }
    return 0;
}

int micros_get_no_new_privs(void)
{
    struct micros_application_pm_result pm_res = {0};
    uint32_t flags = 0U;
    enum micros_application_client_error err = micros_application_pm_sandbox(
        MICROS_PM_SANDBOX_OP_GET, 0U, 0U, 0U, &flags, NULL, NULL, &pm_res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || pm_res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, pm_res.result);
    }
    return (flags & MICROS_SANDBOX_FLAG_NO_NEW_PRIVS) != 0U ? 1 : 0;
}

int prctl(int option, ...)
{
    va_list ap;
    unsigned long arg2 = 0;

    va_start(ap, option);
    if (option == PR_SET_NO_NEW_PRIVS) {
        arg2 = va_arg(ap, unsigned long);
        va_end(ap);
        if (arg2 != 1UL) {
            return micros_posix_set_errno(EINVAL);
        }
        return micros_set_no_new_privs();
    }
    va_end(ap);
    if (option == PR_GET_NO_NEW_PRIVS) {
        return micros_get_no_new_privs();
    }
    return micros_posix_set_errno(EINVAL);
}

int pledge(const char *promises, const char *execpromises)
{
    uint32_t subflags = 0U;
    uint32_t cur_mask = 0U;
    uint32_t exec_mask = 0U;
    struct micros_application_pm_result pm_res = {0};
    enum micros_application_client_error err;

    if (promises == NULL && execpromises == NULL) {
        return 0;
    }
    if (promises != NULL) {
        if (!micros_sandbox_parse_promises(promises, &cur_mask)) {
            return micros_posix_set_errno(EINVAL);
        }
        subflags |= MICROS_PM_SANDBOX_PLEDGE_SET_CUR;
    }
    if (execpromises != NULL) {
        if (!micros_sandbox_parse_promises(execpromises, &exec_mask)) {
            return micros_posix_set_errno(EINVAL);
        }
        subflags |= MICROS_PM_SANDBOX_PLEDGE_SET_EXEC;
    }
    err = micros_application_pm_sandbox(
        MICROS_PM_SANDBOX_OP_PLEDGE, subflags, cur_mask, exec_mask,
        NULL, NULL, NULL, &pm_res
    );
    if (err != MICROS_APPLICATION_CLIENT_OK || pm_res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, pm_res.result);
    }
    return 0;
}

static int sync_unveil_no_new_privs(unsigned int flags)
{
    struct micros_application_pm_result pm_res = {0};
    uint32_t subflags = (flags & UNVEIL_PERSIST_EXEC) != 0U
        ? 0U : MICROS_PM_SANDBOX_NNP_IF_NONROOT;
    enum micros_application_client_error err = micros_application_pm_sandbox(
        MICROS_PM_SANDBOX_OP_SET_NO_NEW_PRIVS, subflags, 0U, 0U, NULL, NULL, NULL, &pm_res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || pm_res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, pm_res.result);
    }
    return 0;
}

int unveil_flags(const char *path, const char *permissions, unsigned int flags)
{
    struct micros_application_vfs_result vfs_res = {0};
    struct micros_application_client *client = NULL;
    int slot = -1;
    uint8_t perms = 0U;
    uint32_t wire_flags = 0U;
    enum micros_application_client_error err;

    if ((flags & ~UNVEIL_PERSIST_EXEC) != 0U) {
        return micros_posix_set_errno(EINVAL);
    }
    if ((flags & UNVEIL_PERSIST_EXEC) != 0U) {
        wire_flags |= MICROS_UNVEIL_FLAG_PERSIST_EXEC;
    }
    if ((path == NULL) != (permissions == NULL)) {
        return micros_posix_set_errno(EINVAL);
    }
    if (path == NULL) {
        wire_flags |= MICROS_UNVEIL_FLAG_LOCK;
        err = micros_application_vfs_unveil(NULL, NULL, 0U, wire_flags, &vfs_res);
        if (err != MICROS_APPLICATION_CLIENT_OK || vfs_res.result != MICROS_VFS_RESULT_OK) {
            return micros_posix_fail_vfs(err, vfs_res.result);
        }
        return sync_unveil_no_new_privs(flags);
    }
    if (path[0] == '\0' || !micros_sandbox_parse_unveil_perms(permissions, &perms)) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    err = micros_application_vfs_unveil(client, path, (uint32_t)perms, wire_flags, &vfs_res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || vfs_res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, vfs_res.result);
    }
    return sync_unveil_no_new_privs(flags);
}

int unveil(const char *path, const char *permissions)
{
    return unveil_flags(path, permissions, 0U);
}
