#include "user/init/init_internal.h"

#include "micros/application_runtime.h"

#ifndef MICROS_USERLAND_TEST
/* Keep .bss alignment <= 8 so .data avoids a 4 KiB on-disk alignment pad page. */
static uint64_t init_client_storage[(sizeof(struct app_client) + 4096U) / sizeof(uint64_t)];

static struct app_client *init_client_ptr(void)
{
    uintptr_t raw = (uintptr_t)init_client_storage;

    return (struct app_client *)((raw + 4095U) & ~(uintptr_t)4095U);
}

#ifndef MICROS_BUILD_SHELL_TEST
void micros_init_checkpoint_baseline(
    struct app_client *client
)
{
    (void)client;
}

void micros_init_checkpoint_reaped(
    struct app_client *client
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
        if (!micros_init_run_session(init_client_ptr())) {
            __builtin_trap();
        }
    }
}
#endif
