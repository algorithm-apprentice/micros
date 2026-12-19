#ifndef MICROS_IRQ_H
#define MICROS_IRQ_H

#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"

enum {
    MICROS_IRQ_ABI_VERSION = 1,
    MICROS_IRQ_SOURCE_MAX = 31,
    MICROS_IRQ_HOOK_CAPACITY = 16,
    MICROS_IRQ_SHARED_LIMIT = 4,
    MICROS_IRQ_HOOK_SLOT_BITS = 8,
};

typedef uint64_t micros_irq_hook_t;

#define MICROS_IRQ_HOOK_NONE UINT64_C(0)

enum micros_irq_control_command {
    MICROS_IRQ_CONTROL_REGISTER = 1,
    MICROS_IRQ_CONTROL_UNREGISTER = 2,
    MICROS_IRQ_CONTROL_REENABLE = 3,
    MICROS_IRQ_CONTROL_MASK = 4,
    MICROS_IRQ_CONTROL_SET_POLICY = 5,
    MICROS_IRQ_CONTROL_QUERY = 6,
    MICROS_IRQ_CONTROL_SET_AFFINITY = 7,
    MICROS_IRQ_CONTROL_GET_AFFINITY = 8,
};

#define MICROS_IRQ_AFFINITY_AUTO UINT64_MAX

#define MICROS_IRQ_AFFINITY_FLAG_CLAIMED UINT32_C(0x00000001)
#define MICROS_IRQ_AFFINITY_FLAG_EXPLICIT UINT32_C(0x00000002)

#define MICROS_IRQ_FLAG_SHARED UINT32_C(0x00000001)
#define MICROS_IRQ_FLAG_EXCLUSIVE UINT32_C(0x00000002)
#define MICROS_IRQ_FLAG_START_MASKED UINT32_C(0x00000004)
#define MICROS_IRQ_FLAGS_DEFINED_MASK \
    (MICROS_IRQ_FLAG_SHARED | MICROS_IRQ_FLAG_EXCLUSIVE | MICROS_IRQ_FLAG_START_MASKED)

enum micros_irq_source_phase {
    MICROS_IRQ_SOURCE_UNROUTED = 0,
    MICROS_IRQ_SOURCE_ARMED = 1,
    MICROS_IRQ_SOURCE_MASKED = 2,
    MICROS_IRQ_SOURCE_IN_SERVICE = 3,
};

#define MICROS_IRQ_INFO_FLAG_EXCLUSIVE UINT32_C(0x00000001)
#define MICROS_IRQ_INFO_FLAG_PLIC_ENABLED UINT32_C(0x00000002)

struct micros_irq_source_info {
    uint32_t version;
    uint32_t source;
    uint32_t phase;
    uint32_t flags;
    uint32_t route_count;
    uint32_t pending_acks;
    uint32_t claim_generation;
    uint32_t delivered_count;
};

_Static_assert(
    sizeof(struct micros_irq_source_info) == 32,
    "micros_irq_source_info must be exactly 32 bytes"
);

struct micros_irq_affinity_info {
    uint32_t version;
    uint32_t source;
    uint32_t target_plic_context;
    uint32_t flags;
    uint64_t target_hart_id;
    uint64_t last_claimed_hart_id;
};

_Static_assert(
    sizeof(struct micros_irq_affinity_info) == 32,
    "micros_irq_affinity_info must be exactly 32 bytes"
);

#endif
