#ifndef KERNEL_GRANT_EXT_RUNTIME_H
#define KERNEL_GRANT_EXT_RUNTIME_H

#include <stdbool.h>

#include "kernel/grant/grant_ext.h"

void grant_ext_runtime_initialize(void);

const struct grant_ext_registry *
grant_ext_runtime_registry(void);

struct grant_ext_registry *
grant_ext_runtime_authoritative_registry(void);

bool grant_ext_runtime_validate(void);

bool grant_ext_runtime_close_endpoint(endpoint_t endpoint);

#endif
