#ifndef MICROS_KERNEL_IRQ_CORE_H
#define MICROS_KERNEL_IRQ_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/irq.h"
#include "micros/kernel_objects.h"
#include "micros/syscall_abi.h"

enum micros_irq_hook_state {
    MICROS_IRQ_HOOK_FREE = 0,
    MICROS_IRQ_HOOK_ENABLED = 1,
    MICROS_IRQ_HOOK_MASKED = 2,
    MICROS_IRQ_HOOK_AWAITING_REENABLE = 3,
    MICROS_IRQ_HOOK_QUARANTINED = 4,
};

enum micros_irq_dispatch_result {
    MICROS_IRQ_DISPATCH_HANDLED = 0,
    MICROS_IRQ_DISPATCH_SPURIOUS = 1,
    MICROS_IRQ_DISPATCH_UNROUTED = 2,
    MICROS_IRQ_DISPATCH_ERROR = 3,
};

struct micros_irq_hook {
    uint8_t state;
    uint8_t source;
    uint16_t flags;
    uint32_t generation;
    struct micros_process_handle owner_process;
    micros_endpoint_t owner_endpoint;
    uint32_t last_claim_generation;
    uint64_t notify_bit;
    uint16_t prev_on_source;
    uint16_t next_on_source;
    uint16_t prev_on_owner;
    uint16_t next_on_owner;
};

struct micros_irq_source_state {
    uint8_t phase;
    uint8_t route_count;
    uint8_t pending_acks;
    uint8_t exclusive;
    uint16_t head_route;
    uint8_t affinity_explicit;
    uint8_t claimed_once;
    uint32_t claim_generation;
    uint32_t delivered_count;
    uint64_t last_claimed_hart_id;
};

struct micros_irq_policy_slot {
    micros_endpoint_t endpoint;
    uint32_t allowed_mask;
};

struct micros_irq_router {
    uint64_t magic;
    uint32_t active_hook_count;
    uint32_t reserved;
    struct micros_irq_source_state sources[MICROS_IRQ_SOURCE_MAX + 1U];
    struct micros_irq_hook hooks[MICROS_IRQ_HOOK_CAPACITY];
    uint16_t owner_heads[MICROS_PROCESS_CAPACITY];
    struct micros_irq_policy_slot policies[MICROS_PROCESS_CAPACITY];
};

struct micros_irq_ops {
    void *context;
    bool (*plic_configure)(void *context, uint32_t source, bool enable);
    bool (*plic_unconfigure)(void *context, uint32_t source);
    bool (*plic_mask)(void *context, uint32_t source);
    bool (*plic_unmask)(void *context, uint32_t source);
    bool (*plic_complete)(void *context, uint32_t source);
    void (*sync_external_enable)(void *context);
    bool (*notify_endpoint)(
        void *context,
        micros_endpoint_t endpoint,
        uint64_t event_mask
    );
    bool (*source_reserved_by_tty)(void *context, uint32_t source);
    bool (*plic_set_affinity)(
        void *context,
        uint32_t source,
        uint64_t target_hart_id,
        uint32_t *plic_context_out
    );
    bool (*plic_get_affinity)(
        void *context,
        uint32_t source,
        uint64_t *target_hart_id_out,
        uint32_t *plic_context_out
    );
    bool (*select_default_hart)(
        void *context,
        uint32_t source,
        uint64_t *hart_id_out
    );
};

void micros_irq_router_initialize(struct micros_irq_router *router);

bool micros_irq_router_validate(const struct micros_irq_router *router);

bool micros_irq_router_has_source_routes(
    const struct micros_irq_router *router,
    uint32_t source
);

bool micros_irq_router_has_enabled_sources(
    const struct micros_irq_router *router
);

enum micros_syscall_abi_result micros_irq_router_register(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    const struct micros_irq_ops *ops,
    micros_irq_hook_t *hook_out
);

enum micros_syscall_abi_result micros_irq_router_unregister(
    struct micros_irq_router *router,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    micros_irq_hook_t handle,
    const struct micros_irq_ops *ops
);

enum micros_syscall_abi_result micros_irq_router_reenable(
    struct micros_irq_router *router,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    micros_irq_hook_t handle,
    const struct micros_irq_ops *ops
);

enum micros_syscall_abi_result micros_irq_router_mask(
    struct micros_irq_router *router,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    micros_irq_hook_t handle,
    const struct micros_irq_ops *ops
);

enum micros_syscall_abi_result micros_irq_router_set_policy(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t target_endpoint,
    uint32_t allowed_irq_mask,
    const struct micros_irq_ops *ops
);

enum micros_syscall_abi_result micros_irq_router_query(
    const struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    struct micros_irq_source_info *info_out
);

enum micros_syscall_abi_result micros_irq_router_set_affinity(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    uint64_t target_hart_id,
    const struct micros_irq_ops *ops
);

enum micros_syscall_abi_result micros_irq_router_get_affinity(
    const struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint32_t source,
    const struct micros_irq_ops *ops,
    struct micros_irq_affinity_info *info_out
);

enum micros_irq_dispatch_result micros_irq_router_dispatch_claimed(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t source,
    const struct micros_irq_ops *ops
);

enum micros_irq_dispatch_result micros_irq_router_dispatch_claimed_on_hart(
    struct micros_irq_router *router,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t source,
    uint64_t claimed_hart_id,
    const struct micros_irq_ops *ops
);

bool micros_irq_router_detach_endpoint(
    struct micros_irq_router *router,
    micros_endpoint_t endpoint,
    const struct micros_irq_ops *ops
);

void micros_irq_router_panic_disable(struct micros_irq_router *router);

#endif
