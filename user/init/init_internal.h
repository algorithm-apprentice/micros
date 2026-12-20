#ifndef USER_INIT_INTERNAL_H
#define USER_INIT_INTERNAL_H

#include <stdbool.h>

#include "micros/application_client.h"

bool micros_init_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
);
bool micros_init_run_session(
    struct app_client *client
);
void micros_init_reset_boot_state(void);
void micros_init_checkpoint_baseline(
    struct app_client *client
);
void micros_init_checkpoint_reaped(
    struct app_client *client
);

#endif
