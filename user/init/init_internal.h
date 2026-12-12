#ifndef MICROS_USER_INIT_INTERNAL_H
#define MICROS_USER_INIT_INTERNAL_H

#include <stdbool.h>

#include "micros/application_client.h"

bool micros_init_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
);
bool micros_init_run_session(
    struct micros_application_client *client
);
void micros_init_reset_boot_state(void);
void micros_init_checkpoint_baseline(
    struct micros_application_client *client
);
void micros_init_checkpoint_reaped(
    struct micros_application_client *client
);

#endif
