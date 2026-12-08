#ifndef MICROS_TESTS_QEMU_IPC_FILTER_PROTOCOL_H
#define MICROS_TESTS_QEMU_IPC_FILTER_PROTOCOL_H

#include <stdint.h>

#include "micros/endpoint.h"

enum {
    MICROS_IPC_FILTER_ACTOR_RS = 0,
    MICROS_IPC_FILTER_ACTOR_PEER = 1,
    MICROS_IPC_FILTER_ACTOR_NOISE = 2,
    MICROS_IPC_FILTER_ACTOR_UNPRIV = 3,
    MICROS_IPC_FILTER_ACTOR_COUNT = 4,
};

struct micros_ipc_filter_test_config {
    uint32_t role;
    micros_endpoint_t self_endpoint;
    micros_endpoint_t rs_endpoint;
    micros_endpoint_t peer_endpoint;
    micros_endpoint_t noise_endpoint;
    micros_endpoint_t unpriv_endpoint;
};

#define MICROS_IPC_FILTER_TEST_CLOSE_MAGIC UINT64_C(0x46494c54434c5331)
#define MICROS_IPC_FILTER_TEST_PASS_MAGIC UINT64_C(0x46494c5450415353)
#define MICROS_IPC_FILTER_TEST_FAIL_BASE UINT64_C(0x46494c5446000000)

#define MICROS_IPC_FILTER_TEST_PASS_MARKER \
    "MICROS_IPC_FILTER_TEST_PASS priv=ok blacklist=ok whitelist=ok " \
    "reply_bypass=ok timed_match=ok timed_out=ok close=ok cleanup=complete\n"

#endif
