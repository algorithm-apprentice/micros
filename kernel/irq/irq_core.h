#ifndef KERNEL_IRQ_CORE_H
#define KERNEL_IRQ_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/irq.h"
#include "micros/kernel_objects.h"
#include "micros/syscall_abi.h"

enum irq_hook_state {
    IRQ_HOOK_FREE = 0,
    IRQ_HOOK_ENABLED = 1,
    IRQ_HOOK_MASKED = 2,
    IRQ_HOOK_AWAITING_REENABLE = 3,
    IRQ_HOOK_QUARANTINED = 4,
};

enum irq_msi_state {
    IRQ_MSI_FREE = 0,
    IRQ_MSI_ACTIVE = 1,
    IRQ_MSI_QUARANTINED = 2,
};

enum irq_dispatch_result {
    IRQ_DISPATCH_HANDLED = 0,
    IRQ_DISPATCH_SPURIOUS = 1,
    IRQ_DISPATCH_UNROUTED = 2,
    IRQ_DISPATCH_ERROR = 3,
};

struct irq_hook {
    uint8_t state;
    uint8_t source;
    uint16_t flags;
    uint32_t generation;
    struct process_handle owner_process;
    endpoint_t owner_endpoint;
    uint32_t last_claim_generation;
    uint64_t notify_bit;
    uint16_t prev_on_source;
    uint16_t next_on_source;
    uint16_t prev_on_owner;
    uint16_t next_on_owner;
};

struct irq_source_state {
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

struct irq_policy_slot {
    endpoint_t endpoint;
    uint32_t reserved;
    uint64_t allowed_mask;
};

struct irq_msi_route {
    uint8_t active;
    uint8_t reserved0;
    uint16_t reserved1;
    uint32_t vector_id;
    uint32_t generation;
    uint32_t delivered_count;
    struct process_handle owner_process;
    endpoint_t owner_endpoint;
    uint64_t notify_bit;
    uint64_t target_hart_id;
    uint64_t msi_address;
};

struct irq_router {
    uint64_t magic;
    uint32_t active_hook_count;
    uint32_t reserved;
    struct irq_source_state sources[IRQ_SOURCE_MAX + 1U];
    struct irq_hook hooks[IRQ_HOOK_CAPACITY];
    struct irq_msi_route msi_routes[IRQ_MSI_CAPACITY];
    uint16_t owner_heads[PROCESS_CAPACITY];
    struct irq_policy_slot policies[PROCESS_CAPACITY];
};

struct irq_ops {
    void *context;
    bool (*plic_configure)(void *context, uint32_t source, bool enable);
    bool (*plic_unconfigure)(void *context, uint32_t source);
    bool (*plic_mask)(void *context, uint32_t source);
    bool (*plic_unmask)(void *context, uint32_t source);
    bool (*plic_complete)(void *context, uint32_t source);
    bool (*plic_complete_masked)(void *context, uint32_t source);
    void (*sync_external_enable)(void *context);
    bool (*notify_endpoint)(
        void *context,
        endpoint_t endpoint,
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
    bool (*msi_alloc)(
        void *context,
        uint64_t target_hart_id,
        uint32_t *vector_id_out,
        uint64_t *msi_address_out
    );
    bool (*msi_free)(
        void *context,
        uint32_t vector_id
    );
    void (*msi_note_delivered)(void *context);
};

void irq_router_initialize(struct irq_router *router);

bool irq_router_validate(const struct irq_router *router);

bool irq_router_has_source_routes(
    const struct irq_router *router,
    uint32_t source
);

bool irq_router_has_enabled_sources(
    const struct irq_router *router
);

enum syscall_abi_result irq_router_register(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    const struct irq_ops *ops,
    irq_hook_t *hook_out
);

enum syscall_abi_result irq_router_unregister(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
);

enum syscall_abi_result irq_router_reenable(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
);

enum syscall_abi_result irq_router_mask(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
);

enum syscall_abi_result irq_router_set_policy(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t target_endpoint,
    uint64_t allowed_irq_mask,
    const struct irq_ops *ops
);

enum syscall_abi_result irq_router_query(
    const struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    struct irq_source_info *info_out
);

enum syscall_abi_result irq_router_set_affinity(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    uint64_t target_hart_id,
    const struct irq_ops *ops
);

enum syscall_abi_result irq_router_get_affinity(
    const struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint32_t source,
    const struct irq_ops *ops,
    struct irq_affinity_info *info_out
);

enum irq_dispatch_result irq_router_dispatch_claimed(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    uint32_t source,
    const struct irq_ops *ops
);

enum irq_dispatch_result irq_router_dispatch_claimed_on_hart(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    uint32_t source,
    uint64_t claimed_hart_id,
    const struct irq_ops *ops
);

bool irq_router_detach_endpoint(
    struct irq_router *router,
    endpoint_t endpoint,
    const struct irq_ops *ops
);

enum syscall_abi_result irq_router_alloc_msi(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    uint64_t target_hart_id,
    uint64_t notify_bit,
    const struct irq_ops *ops,
    struct irq_msi_info *info_out
);

enum syscall_abi_result irq_router_free_msi(
    struct irq_router *router,
    struct process_handle caller_process,
    endpoint_t caller_endpoint,
    irq_hook_t handle,
    const struct irq_ops *ops
);

bool irq_router_handles_msi(
    const struct irq_router *router,
    uint32_t vector_id
);

enum irq_dispatch_result irq_router_dispatch_msi_on_hart(
    struct irq_router *router,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    uint32_t vector_id,
    uint64_t claimed_hart_id,
    const struct irq_ops *ops
);

void irq_router_panic_disable(struct irq_router *router);

#endif
