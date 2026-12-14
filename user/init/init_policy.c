#include "user/init/init_internal.h"

#include "micros/application_runtime.h"
#include "micros/ramfs.h"
#include "micros/signal.h"
#include "micros/spawn.h"
#include "user/common/text.h"

static bool init_rc_attempted;

void micros_init_reset_boot_state(void)
{
    init_rc_attempted = false;
}

bool micros_init_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
)
{
    return argc == 1
        && micros_user_arguments_valid(argc, argv, "init")
        && micros_user_environment_valid(
            envp,
            "PATH=/bin:/sbin"
        )
        && micros_user_runtime_metadata_valid(true);
}

static bool init_reap_orphans_blocking(void)
{
    for (;;) {
        struct micros_application_pm_result orphan_result;

        if (
            micros_application_wait_flags(0, 0, &orphan_result)
                != MICROS_APPLICATION_CLIENT_OK
        ) {
            return false;
        }
        if (orphan_result.result == MICROS_PM_RESULT_NO_CHILD) {
            return true;
        }
        if (orphan_result.result != MICROS_PM_RESULT_OK) {
            return false;
        }
    }
}

static bool init_reap_orphans_nonblocking(void)
{
    for (;;) {
        struct micros_application_pm_result orphan_result;

        if (
            micros_application_wait_flags(0, MICROS_PM_WAIT_NOHANG, &orphan_result)
                != MICROS_APPLICATION_CLIENT_OK
        ) {
            return false;
        }
        if (orphan_result.result == MICROS_PM_RESULT_NO_CHILD || orphan_result.pid == 0) {
            return true;
        }
        if (orphan_result.result != MICROS_PM_RESULT_OK) {
            return false;
        }
    }
}

static bool init_run_boot_rc(
    struct micros_application_client *client,
    const struct micros_spawn_descriptor_action actions[3],
    bool *shutdown_active
)
{
    static const char *const rc_arguments[] = {"sh", "/etc/rc"};
    static const char *const rc_environment[] = {"PATH=/bin:/sbin"};
    struct micros_application_vfs_result rc_stat;
    struct micros_application_pm_result spawn_result;
    struct micros_application_pm_result wait_result;

    *shutdown_active = false;
    if (
        micros_application_lstat(client, "/etc/rc", &rc_stat)
            != MICROS_APPLICATION_CLIENT_OK
        || rc_stat.result != MICROS_VFS_RESULT_OK
    ) {
        return true;
    }
    /* Execute /etc/rc only if it is a root-owned, non-group/world-writable regular file. */
    if (
        (rc_stat.mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_REGULAR
        || rc_stat.uid != 0U
        || (rc_stat.mode & UINT32_C(0022)) != 0U
    ) {
        return true;
    }
    if (
        micros_application_spawn(
            client,
            "/bin/sh",
            rc_arguments,
            2,
            rc_environment,
            1,
            actions,
            3,
            &spawn_result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    if (spawn_result.result == MICROS_PM_RESULT_BUSY) {
        *shutdown_active = true;
        return init_reap_orphans_blocking();
    }
    if (spawn_result.result != MICROS_PM_RESULT_OK || spawn_result.pid == 0) {
        /* Fall through to interactive recovery shell if /etc/rc fails to launch. */
        return true;
    }
    if (
        micros_application_wait(spawn_result.pid, &wait_result)
            != MICROS_APPLICATION_CLIENT_OK
        || wait_result.result != MICROS_PM_RESULT_OK
        || wait_result.pid != spawn_result.pid
    ) {
        return false;
    }
    if (
        wait_result.exit_kind == MICROS_PM_EXIT_SIGNALED
        && (wait_result.exit_code == MICROS_SIGTERM
            || wait_result.exit_code == MICROS_SIGKILL)
    ) {
        *shutdown_active = true;
        return init_reap_orphans_blocking();
    }
    return init_reap_orphans_nonblocking();
}

bool micros_init_run_session(
    struct micros_application_client *client
)
{
    static const char *const arguments[] = {"sh"};
    static const char *const environment[] = {"PATH=/bin"};
    static const struct micros_spawn_descriptor_action actions[] = {
        {0, 0, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {1, 1, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
        {2, 2, MICROS_SPAWN_DESCRIPTOR_DUPLICATE},
    };
    struct micros_application_pm_result spawn_result;
    struct micros_application_pm_result wait_result;

    if (client == NULL) {
        return false;
    }
    micros_init_checkpoint_baseline(client);
    if (!init_rc_attempted) {
        bool shutdown_active = false;

        init_rc_attempted = true;
        if (!init_run_boot_rc(client, actions, &shutdown_active)) {
            return false;
        }
        if (shutdown_active) {
            return true;
        }
    }
    if (
        micros_application_spawn(
            client,
            "/bin/sh",
            arguments,
            1,
            environment,
            1,
            actions,
            3,
            &spawn_result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }
    if (spawn_result.result == MICROS_PM_RESULT_BUSY) {
        /* System shutdown in progress (SOM-27): reap remaining orphans cleanly. */
        return init_reap_orphans_blocking();
    }
    if (spawn_result.result != MICROS_PM_RESULT_OK || spawn_result.pid == 0) {
        return false;
    }
    for (;;) {
        if (
            micros_application_wait_flags(0, 0, &wait_result)
                != MICROS_APPLICATION_CLIENT_OK
            || wait_result.result != MICROS_PM_RESULT_OK
        ) {
            return false;
        }
        if (wait_result.pid == spawn_result.pid) {
            break;
        }
    }
    if (
        wait_result.exit_kind == MICROS_PM_EXIT_SIGNALED
        && (wait_result.exit_code == MICROS_SIGTERM
            || wait_result.exit_code == MICROS_SIGKILL)
    ) {
        /* Shell terminated during production shutdown (SOM-27): remain alive as PID 1,
         * reaping adopted orphans quietly until PM completes hardware poweroff/reboot. */
        return init_reap_orphans_blocking();
    }
    if (wait_result.exit_kind != MICROS_PM_EXIT_NORMAL) {
        return false;
    }
    if (!init_reap_orphans_nonblocking()) {
        return false;
    }
    micros_init_checkpoint_reaped(client);
    return true;
}
