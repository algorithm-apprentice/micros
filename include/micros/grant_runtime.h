#ifndef GRANT_RUNTIME_H
#define GRANT_RUNTIME_H

#include "micros/grant.h"

enum micros_grant_error grant_runtime_initialize(void);

const struct micros_grant_registry *grant_runtime_registry(void);

enum micros_grant_error grant_runtime_validate(void);

#endif
