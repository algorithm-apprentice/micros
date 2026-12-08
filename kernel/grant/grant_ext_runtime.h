#ifndef MICROS_KERNEL_GRANT_EXT_RUNTIME_H
#define MICROS_KERNEL_GRANT_EXT_RUNTIME_H

#include <stdbool.h>

#include "kernel/grant/grant_ext.h"

void micros_grant_ext_runtime_initialize(void);

const struct micros_grant_ext_registry *
micros_grant_ext_runtime_registry(void);

struct micros_grant_ext_registry *
micros_grant_ext_runtime_authoritative_registry(void);

bool micros_grant_ext_runtime_validate(void);

bool micros_grant_ext_runtime_close_endpoint(micros_endpoint_t endpoint);

#endif
