#ifndef MICROS_TESTS_QEMU_GRANT_EXT_PROTOCOL_H
#define MICROS_TESTS_QEMU_GRANT_EXT_PROTOCOL_H

#include <stdint.h>

#include "micros/endpoint.h"

enum {
    MICROS_GRANT_EXT_ACTOR_OWNER = 0,
    MICROS_GRANT_EXT_ACTOR_DELEGATOR = 1,
    MICROS_GRANT_EXT_ACTOR_TRUSTED = 2,
    MICROS_GRANT_EXT_ACTOR_WORKER = 3,
    MICROS_GRANT_EXT_ACTOR_COUNT = 4,
};

struct micros_grant_ext_test_config {
    uint32_t role;
    micros_endpoint_t self_endpoint;
    micros_endpoint_t owner_endpoint;
    micros_endpoint_t delegator_endpoint;
    micros_endpoint_t trusted_endpoint;
    micros_endpoint_t worker_endpoint;
};

#define MICROS_GRANT_EXT_TEST_CLOSE_MAGIC UINT64_C(0x47524e54434c5331)
#define MICROS_GRANT_EXT_TEST_PASS_MAGIC UINT64_C(0x47524e5450415353)
#define MICROS_GRANT_EXT_TEST_FAIL_BASE UINT64_C(0x47524e5446000000)

#define MICROS_GRANT_EXT_TEST_PASS_MARKER \
    "MICROS_GRANT_EXT_TEST_PASS priv=ok indirect=ok depth_cycle=ok " \
    "magic_wildcard=ok try_fault=ok vsafecopy=ok close=ok cleanup=complete\n"

#endif
