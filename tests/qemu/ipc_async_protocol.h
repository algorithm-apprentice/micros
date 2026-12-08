#ifndef MICROS_TESTS_QEMU_IPC_ASYNC_PROTOCOL_H
#define MICROS_TESTS_QEMU_IPC_ASYNC_PROTOCOL_H

#include <stdint.h>

#include "micros/endpoint.h"

enum {
    MICROS_IPC_ASYNC_ACTOR_SENDER = 0,
    MICROS_IPC_ASYNC_ACTOR_RECEIVER = 1,
    MICROS_IPC_ASYNC_ACTOR_FORBIDDEN = 2,
    MICROS_IPC_ASYNC_ACTOR_EPHEMERAL = 3,
    MICROS_IPC_ASYNC_ACTOR_COUNT = 4,
};

struct micros_ipc_async_test_config {
    uint32_t role;
    micros_endpoint_t self_endpoint;
    micros_endpoint_t sender_endpoint;
    micros_endpoint_t receiver_endpoint;
    micros_endpoint_t forbidden_endpoint;
    micros_endpoint_t ephemeral_endpoint;
};

#define MICROS_IPC_ASYNC_TEST_CLOSE_MAGIC UINT64_C(0x4153594e43434c53)
#define MICROS_IPC_ASYNC_TEST_PASS_MAGIC UINT64_C(0x4153594e43504153)
#define MICROS_IPC_ASYNC_TEST_FAIL_BASE UINT64_C(0x4153594e43460000)

#define MICROS_IPC_ASYNC_TEST_PASS_MARKER \
    "MICROS_IPC_ASYNC_TEST_PASS sendnb=ok senda=ok backpressure=ok " \
    "precedence=ok reply_receive=ok cancel=ok close=ok cleanup=complete\n"

#endif
