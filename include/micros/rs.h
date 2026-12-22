#ifndef RS_H
#define RS_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/sched.h"

enum {
    RS_PROTOCOL_VERSION = 1,
    RS_RESIDENT_PAGE_LIMIT = 48,
    RS_LABEL_MAX_LENGTH = 31,
    RS_LABEL_BUFFER_SIZE = 32,
    RS_SERVICE_CAPACITY = 32,
    RS_HASH_CAPACITY = 64,
    RS_DEPENDENCY_CAPACITY = 64,
    RS_MAX_RESTARTS_LIMIT = 16,
    RS_HEARTBEAT_LIMIT_MAX = 64,
};

#define RS_MESSAGE_UP UINT32_C(0x00080001)
#define RS_MESSAGE_READY UINT32_C(0x00080002)
#define RS_MESSAGE_HEARTBEAT UINT32_C(0x00080003)
#define RS_MESSAGE_CRASH_REPORT UINT32_C(0x00080004)
#define RS_MESSAGE_HEARTBEAT_TICK UINT32_C(0x00080005)
#define RS_MESSAGE_DOWN UINT32_C(0x00080006)
#define RS_MESSAGE_SUBSCRIBE_DEP UINT32_C(0x00080007)
#define RS_MESSAGE_QUERY UINT32_C(0x00080008)
#define RS_MESSAGE_RESULT UINT32_C(0x00080009)
#define RS_MESSAGE_SHUTDOWN UINT32_C(0x0008000a)
#define RS_MESSAGE_LIST UINT32_C(0x0008000b)
#define RS_MESSAGE_UPDATE_BEGIN UINT32_C(0x0008000c)
#define RS_MESSAGE_UPDATE_TRANSFER UINT32_C(0x0008000d)
#define RS_MESSAGE_UPDATE_COMMIT UINT32_C(0x0008000e)
#define RS_MESSAGE_UPDATE_ABORT UINT32_C(0x0008000f)

#define RS_EVENT_UP UINT64_C(0x00000001)
#define RS_EVENT_RESTART UINT64_C(0x00000002)
#define RS_EVENT_DOWN UINT64_C(0x00000004)
#define RS_EVENT_FAILED UINT64_C(0x00000008)
#define RS_EVENT_UPDATE UINT64_C(0x00000010)

#define RS_UP_FLAG_ADMIN_READY UINT32_C(0x00000001)
#define RS_UP_FLAG_HW_POLICY UINT32_C(0x00000002)
#define RS_LU_FLAG_HW_POLICY UINT32_C(0x00000001)
#define RS_LU_FLAG_STATELESS UINT32_C(0x00000002)
#define RS_HEARTBEAT_FLAG_CHECKPOINT UINT32_C(0x00000001)

struct rs_hw_policy {
    uint64_t mmio_base;
    uint64_t mmio_length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
    uint32_t max_dma_pages;
    uint32_t irq_mask;
    uint32_t irq_mask_hi;
    uint32_t reserved;
    uint64_t mmio2_base;
    uint64_t mmio2_length;
    uint32_t quiesce2_offset;
    uint32_t quiesce2_value;
};

_Static_assert(
    sizeof(struct rs_hw_policy) == 64U,
    "RS hardware policy descriptor ABI must remain 64 bytes"
);

enum rs_service_state {
    RS_STATE_EMPTY = 0,
    RS_STATE_STARTING = 1,
    RS_STATE_RUNNING = 2,
    RS_STATE_RESTARTING = 3,
    RS_STATE_STOPPED = 4,
    RS_STATE_FAILED = 5,
    RS_STATE_UPDATING = 6,
};

enum rs_state_policy {
    RS_POLICY_DISCARD = 0,
    RS_POLICY_PRESERVE = 1,
};

enum rs_crash_reason {
    RS_CRASH_FAULT = 1,
    RS_CRASH_HANG = 2,
    RS_CRASH_MANUAL = 3,
};

enum rs_result {
    RS_RESULT_OK = 0,
    RS_RESULT_BAD_TYPE = -1,
    RS_RESULT_BAD_VERSION = -2,
    RS_RESULT_MALFORMED = -3,
    RS_RESULT_CALLER = -4,
    RS_RESULT_ACCESS = -5,
    RS_RESULT_EXISTS = -6,
    RS_RESULT_NOT_FOUND = -7,
    RS_RESULT_NO_SPACE = -8,
    RS_RESULT_GRANT = -9,
    RS_RESULT_STATE = -10,
    RS_RESULT_STALE = -11,
    RS_RESULT_BACKEND = -12,
};

enum {
    RS_SERVICE_INFO_VERSION = 1,
    RS_SERVICE_INFO_SIZE = 64,
};

struct rs_service_info {
    uint32_t version;
    uint32_t size;
    endpoint_t endpoint;
    uint32_t instance_id;
    uint8_t state;
    uint8_t restart_count;
    uint8_t max_restarts;
    uint8_t sched_init_prio;
    uint8_t sched_max_prio;
    uint8_t label_length;
    uint16_t update_count;
    uint64_t sched_quantum;
    char label[RS_LABEL_BUFFER_SIZE];
};

_Static_assert(
    sizeof(struct rs_service_info) == RS_SERVICE_INFO_SIZE,
    "RS service info ABI changed"
);

#endif
