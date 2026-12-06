#include "user/init/init_internal.h"

#include "micros/application_runtime.h"
#include "micros/spawn.h"
#include "user/common/text.h"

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
        || spawn_result.result != MICROS_PM_RESULT_OK
        || spawn_result.pid == 0
        || micros_application_wait(
            spawn_result.pid,
            &wait_result
        ) != MICROS_APPLICATION_CLIENT_OK
        || wait_result.result != MICROS_PM_RESULT_OK
        || wait_result.pid != spawn_result.pid
        || wait_result.exit_kind != MICROS_PM_EXIT_NORMAL
    ) {
        return false;
    }
    for (;;) {
        struct micros_application_pm_result orphan_result;

        if (
            micros_application_wait_flags(0, MICROS_PM_WAIT_NOHANG, &orphan_result)
                != MICROS_APPLICATION_CLIENT_OK
        ) {
            return false;
        }
        if (orphan_result.result == MICROS_PM_RESULT_NO_CHILD || orphan_result.pid == 0) {
            break;
        }
        if (orphan_result.result != MICROS_PM_RESULT_OK) {
            return false;
        }
    }
    micros_init_checkpoint_reaped(client);
    return true;
}
