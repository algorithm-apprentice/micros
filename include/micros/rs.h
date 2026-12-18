#ifndef MICROS_RS_H
#define MICROS_RS_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/sched.h"

enum {
    MICROS_RS_PROTOCOL_VERSION = 1,
    MICROS_RS_RESIDENT_PAGE_LIMIT = 48,
    MICROS_RS_LABEL_MAX_LENGTH = 31,
    MICROS_RS_LABEL_BUFFER_SIZE = 32,
    MICROS_RS_SERVICE_CAPACITY = 32,
    MICROS_RS_HASH_CAPACITY = 64,
    MICROS_RS_DEPENDENCY_CAPACITY = 64,
    MICROS_RS_MAX_RESTARTS_LIMIT = 16,
    MICROS_RS_HEARTBEAT_LIMIT_MAX = 64,
};

#define MICROS_RS_MESSAGE_UP UINT32_C(0x00080001)
#define MICROS_RS_MESSAGE_READY UINT32_C(0x00080002)
#define MICROS_RS_MESSAGE_HEARTBEAT UINT32_C(0x00080003)
#define MICROS_RS_MESSAGE_CRASH_REPORT UINT32_C(0x00080004)
#define MICROS_RS_MESSAGE_HEARTBEAT_TICK UINT32_C(0x00080005)
#define MICROS_RS_MESSAGE_DOWN UINT32_C(0x00080006)
#define MICROS_RS_MESSAGE_SUBSCRIBE_DEP UINT32_C(0x00080007)
#define MICROS_RS_MESSAGE_QUERY UINT32_C(0x00080008)
#define MICROS_RS_MESSAGE_RESULT UINT32_C(0x00080009)
#define MICROS_RS_MESSAGE_SHUTDOWN UINT32_C(0x0008000a)
#define MICROS_RS_MESSAGE_LIST UINT32_C(0x0008000b)

#define MICROS_RS_EVENT_UP UINT64_C(0x00000001)
#define MICROS_RS_EVENT_RESTART UINT64_C(0x00000002)
#define MICROS_RS_EVENT_DOWN UINT64_C(0x00000004)
#define MICROS_RS_EVENT_FAILED UINT64_C(0x00000008)

#define MICROS_RS_UP_FLAG_ADMIN_READY UINT32_C(0x00000001)
#define MICROS_RS_UP_FLAG_HW_POLICY UINT32_C(0x00000002)
#define MICROS_RS_HEARTBEAT_FLAG_CHECKPOINT UINT32_C(0x00000001)

struct micros_rs_hw_policy {
    uint64_t mmio_base;
    uint64_t mmio_length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
    uint32_t max_dma_pages;
    uint32_t irq_mask;
    uint64_t reserved;
};

_Static_assert(
    sizeof(struct micros_rs_hw_policy) == 40U,
    "RS hardware policy descriptor ABI must remain 40 bytes"
);

enum micros_rs_service_state {
    MICROS_RS_STATE_EMPTY = 0,
    MICROS_RS_STATE_STARTING = 1,
    MICROS_RS_STATE_RUNNING = 2,
    MICROS_RS_STATE_RESTARTING = 3,
    MICROS_RS_STATE_STOPPED = 4,
    MICROS_RS_STATE_FAILED = 5,
};

enum micros_rs_state_policy {
    MICROS_RS_POLICY_DISCARD = 0,
    MICROS_RS_POLICY_PRESERVE = 1,
};

enum micros_rs_crash_reason {
    MICROS_RS_CRASH_FAULT = 1,
    MICROS_RS_CRASH_HANG = 2,
    MICROS_RS_CRASH_MANUAL = 3,
};

enum micros_rs_result {
    MICROS_RS_RESULT_OK = 0,
    MICROS_RS_RESULT_BAD_TYPE = -1,
    MICROS_RS_RESULT_BAD_VERSION = -2,
    MICROS_RS_RESULT_MALFORMED = -3,
    MICROS_RS_RESULT_CALLER = -4,
    MICROS_RS_RESULT_ACCESS = -5,
    MICROS_RS_RESULT_EXISTS = -6,
    MICROS_RS_RESULT_NOT_FOUND = -7,
    MICROS_RS_RESULT_NO_SPACE = -8,
    MICROS_RS_RESULT_GRANT = -9,
    MICROS_RS_RESULT_STATE = -10,
    MICROS_RS_RESULT_STALE = -11,
    MICROS_RS_RESULT_BACKEND = -12,
};

enum {
    MICROS_RS_SERVICE_INFO_VERSION = 1,
    MICROS_RS_SERVICE_INFO_SIZE = 64,
};

struct micros_rs_service_info {
    uint32_t version;
    uint32_t size;
    micros_endpoint_t endpoint;
    uint32_t instance_id;
    uint8_t state;
    uint8_t restart_count;
    uint8_t max_restarts;
    uint8_t sched_init_prio;
    uint8_t sched_max_prio;
    uint8_t label_length;
    uint16_t reserved0;
    uint64_t sched_quantum;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
};

_Static_assert(
    sizeof(struct micros_rs_service_info) == MICROS_RS_SERVICE_INFO_SIZE,
    "RS service info ABI changed"
);

#endif
