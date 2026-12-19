#ifndef GRANT_SYSCALL_CORE_H
#define GRANT_SYSCALL_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/syscall_abi.h"

struct grant_syscall_request {
    uint64_t operation;
    endpoint_t endpoint;
    grant_t grant;
    uint64_t offset;
    uintptr_t local_address;
    size_t length;
    uint32_t permissions;
};

enum syscall_abi_result grant_syscall_decode(
    const struct syscall_arguments *arguments,
    struct grant_syscall_request *request
);

#endif
