#include "user/init/init_internal.h"

#include "micros/application_runtime.h"

#ifndef MICROS_USERLAND_TEST
static struct micros_application_client init_client;

#ifndef MICROS_BUILD_SHELL_TEST
void micros_init_checkpoint_baseline(
    struct micros_application_client *client
)
{
    (void)client;
}

void micros_init_checkpoint_reaped(
    struct micros_application_client *client
)
{
    (void)client;
}
#endif

int micros_application_main(
    int argc,
    char *argv[],
    char *envp[]
)
{
    if (!micros_init_startup_valid(argc, argv, envp)) {
        __builtin_trap();
    }
    for (;;) {
        if (!micros_init_run_session(&init_client)) {
            __builtin_trap();
        }
    }
}
#endif
