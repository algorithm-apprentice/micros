#ifndef IRQ_H
#define IRQ_H

#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"

enum {
    IRQ_ABI_VERSION = 1,
    IRQ_SOURCE_MAX = 63,
    IRQ_HOOK_CAPACITY = 16,
    IRQ_SHARED_LIMIT = 4,
    IRQ_HOOK_SLOT_BITS = 8,
    IRQ_MSI_VECTOR_BASE = 128,
    IRQ_MSI_CAPACITY = 16,
};

typedef uint64_t irq_hook_t;

#define IRQ_HOOK_NONE UINT64_C(0)

enum irq_control_command {
    IRQ_CONTROL_REGISTER = 1,
    IRQ_CONTROL_UNREGISTER = 2,
    IRQ_CONTROL_REENABLE = 3,
    IRQ_CONTROL_MASK = 4,
    IRQ_CONTROL_SET_POLICY = 5,
    IRQ_CONTROL_QUERY = 6,
    IRQ_CONTROL_SET_AFFINITY = 7,
    IRQ_CONTROL_GET_AFFINITY = 8,
    IRQ_CONTROL_ALLOC_MSI = 9,
    IRQ_CONTROL_FREE_MSI = 10,
};

#define IRQ_AFFINITY_AUTO UINT64_MAX

#define IRQ_AFFINITY_FLAG_CLAIMED UINT32_C(0x00000001)
#define IRQ_AFFINITY_FLAG_EXPLICIT UINT32_C(0x00000002)

#define IRQ_FLAG_SHARED UINT32_C(0x00000001)
#define IRQ_FLAG_EXCLUSIVE UINT32_C(0x00000002)
#define IRQ_FLAG_START_MASKED UINT32_C(0x00000004)
#define IRQ_FLAGS_DEFINED_MASK \
    (IRQ_FLAG_SHARED | IRQ_FLAG_EXCLUSIVE | IRQ_FLAG_START_MASKED)

enum irq_source_phase {
    IRQ_SOURCE_UNROUTED = 0,
    IRQ_SOURCE_ARMED = 1,
    IRQ_SOURCE_MASKED = 2,
    IRQ_SOURCE_IN_SERVICE = 3,
};

#define IRQ_INFO_FLAG_EXCLUSIVE UINT32_C(0x00000001)
#define IRQ_INFO_FLAG_PLIC_ENABLED UINT32_C(0x00000002)

struct irq_source_info {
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
    sizeof(struct irq_source_info) == 32,
    "irq_source_info must be exactly 32 bytes"
);

struct irq_affinity_info {
    uint32_t version;
    uint32_t source;
    uint32_t target_plic_context;
    uint32_t flags;
    uint64_t target_hart_id;
    uint64_t last_claimed_hart_id;
};

_Static_assert(
    sizeof(struct irq_affinity_info) == 32,
    "irq_affinity_info must be exactly 32 bytes"
);

struct irq_msi_info {
    uint32_t version;
    uint32_t vector_id;
    uint64_t msi_address;
    uint32_t msi_data;
    uint32_t target_hart_id;
    irq_hook_t handle;
};

_Static_assert(
    sizeof(struct irq_msi_info) == 32,
    "irq_msi_info must be exactly 32 bytes"
);

#endif
