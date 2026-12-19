#ifndef GRANT_RUNTIME_H
#define GRANT_RUNTIME_H

#include "micros/grant.h"

enum grant_error grant_runtime_initialize(void);

const struct grant_registry *grant_runtime_registry(void);

enum grant_error grant_runtime_validate(void);

#endif
