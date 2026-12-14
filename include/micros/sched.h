#ifndef MICROS_SCHED_H
#define MICROS_SCHED_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"

enum {
    MICROS_SCHED_PROTOCOL_VERSION = 1,
    MICROS_SCHED_CONTROL_VERSION = 1,
    MICROS_SCHED_RESIDENT_PAGE_LIMIT = 32,
    MICROS_SCHED_SERVER_PRIORITY = 4,
    MICROS_SCHED_USER_PRIORITY_MIN = 5,
    MICROS_SCHED_USER_PRIORITY_MAX = MICROS_SCHEDULER_PRIORITY_LOWEST,
    MICROS_SCHED_QUANTUM_EVENT_SIZE = 32,
};

#define MICROS_SCHED_QUANTUM_TICKS_MIN UINT64_C(10000)
#define MICROS_SCHED_QUANTUM_TICKS_MAX UINT64_C(100000000)
#define MICROS_SCHED_BALANCE_TICKS_DEFAULT UINT64_C(16)

#define MICROS_SCHED_MESSAGE_START UINT32_C(0x00070001)
#define MICROS_SCHED_MESSAGE_STOP UINT32_C(0x00070002)
#define MICROS_SCHED_MESSAGE_SET_NICE UINT32_C(0x00070003)
#define MICROS_SCHED_MESSAGE_QUERY UINT32_C(0x00070004)
#define MICROS_SCHED_MESSAGE_RESULT UINT32_C(0x00070005)
#define MICROS_SCHED_MESSAGE_QUERY_LOAD UINT32_C(0x00070006)
#define MICROS_SCHED_MESSAGE_PERF_QUERY UINT32_C(0x00070007)
#define MICROS_SCHED_MESSAGE_PERF_CONTROL UINT32_C(0x00070008)
#define MICROS_SCHED_MESSAGE_PERF_DRAIN UINT32_C(0x00070009)
#define MICROS_SCHED_MESSAGE_LOCKSTAT UINT32_C(0x0007000a)

enum micros_sched_control_command {
    MICROS_SCHED_CONTROL_ATTACH = 1,
    MICROS_SCHED_CONTROL_SET_POLICY = 2,
    MICROS_SCHED_CONTROL_POLL_EVENT = 3,
    MICROS_SCHED_CONTROL_DETACH = 4,
    MICROS_SCHED_CONTROL_QUERY_LOAD = 5,
    MICROS_SCHED_CONTROL_PERF_QUERY = 6,
    MICROS_SCHED_CONTROL_PERF_CONTROL = 7,
    MICROS_SCHED_CONTROL_PERF_DRAIN = 8,
    MICROS_SCHED_CONTROL_LOCKSTAT = 9,
};

#define MICROS_SCHED_CONTROL_FLAG_MANAGE UINT32_C(0x00000001)
#define MICROS_SCHED_CONTROL_FLAG_UNMANAGE UINT32_C(0x00000002)
#define MICROS_SCHED_CONTROL_FLAG_MASK \
    (MICROS_SCHED_CONTROL_FLAG_MANAGE | MICROS_SCHED_CONTROL_FLAG_UNMANAGE)

enum micros_sched_result {
    MICROS_SCHED_RESULT_OK = 0,
    MICROS_SCHED_RESULT_BAD_TYPE = -1,
    MICROS_SCHED_RESULT_BAD_VERSION = -2,
    MICROS_SCHED_RESULT_MALFORMED = -3,
    MICROS_SCHED_RESULT_CALLER = -4,
    MICROS_SCHED_RESULT_ACCESS = -5,
    MICROS_SCHED_RESULT_EXISTS = -6,
    MICROS_SCHED_RESULT_NOT_FOUND = -7,
    MICROS_SCHED_RESULT_DEAD = -8,
    MICROS_SCHED_RESULT_STATE = -9,
};

struct micros_sched_quantum_event {
    uint32_t version;
    uint32_t size;
    micros_endpoint_t endpoint;
    uint8_t priority;
    uint8_t reserved0[3];
    uint64_t quantum_ticks;
    uint64_t remaining_events;
};

_Static_assert(
    sizeof(struct micros_sched_quantum_event) == MICROS_SCHED_QUANTUM_EVENT_SIZE,
    "SCHED quantum event ABI size changed"
);
_Static_assert(
    _Alignof(struct micros_sched_quantum_event) == 8,
    "SCHED quantum event alignment changed"
);
_Static_assert(
    offsetof(struct micros_sched_quantum_event, endpoint) == 8,
    "SCHED quantum event endpoint offset changed"
);
_Static_assert(
    offsetof(struct micros_sched_quantum_event, quantum_ticks) == 16,
    "SCHED quantum event quantum_ticks offset changed"
);

#endif
