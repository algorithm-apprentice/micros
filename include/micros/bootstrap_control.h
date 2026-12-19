#ifndef BOOTSTRAP_CONTROL_H
#define BOOTSTRAP_CONTROL_H

#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/syscall_abi.h"
#include "micros/tty.h"

#define BOOTSTRAP_MESSAGE_READY UINT32_C(0x00000001)
#define BOOTSTRAP_MESSAGE_READY_ACK UINT32_C(0x00000002)

enum bootstrap_command {
    BOOTSTRAP_COMMAND_RELEASE = 1,
    BOOTSTRAP_COMMAND_ACCEPT_READY,
    BOOTSTRAP_COMMAND_FAIL,
    BOOTSTRAP_COMMAND_COMPLETE,
    BOOTSTRAP_COMMAND_CONSOLE_BEGIN,
};

enum bootstrap_failure_reason {
    BOOTSTRAP_FAILURE_READY_MALFORMED = 1,
    BOOTSTRAP_FAILURE_READY_FOREIGN,
    BOOTSTRAP_FAILURE_READY_EARLY,
    BOOTSTRAP_FAILURE_READY_DUPLICATE,
    BOOTSTRAP_FAILURE_RELEASE_ORDER,
    BOOTSTRAP_FAILURE_RELEASE_TRANSITION,
    BOOTSTRAP_FAILURE_AUTHORITY,
    BOOTSTRAP_FAILURE_COMPLETION,
    BOOTSTRAP_FAILURE_READY_ROLE_GATE,
    BOOTSTRAP_FAILURE_CONSOLE_PROTOCOL,
};

struct bootstrap_control_request {
    enum bootstrap_command command;
    uint32_t service_id;
    endpoint_t endpoint;
    uint64_t reply_token;
    enum bootstrap_failure_reason failure_reason;
    uint32_t failure_detail;
};

enum syscall_abi_result bootstrap_control_decode(
    const struct syscall_arguments *arguments,
    struct bootstrap_control_request *request
);

enum syscall_abi_result
bootstrap_control_validate_failure_detail(
    const struct bootstrap_control_request *request
);

#endif
