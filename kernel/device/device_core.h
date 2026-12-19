#ifndef KERNEL_DEVICE_CORE_H
#define KERNEL_DEVICE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/device_control.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/syscall_abi.h"

struct device_mmio_binding {
    bool active;
    struct micros_process_handle process;
    micros_endpoint_t endpoint;
    uint64_t virtual_base;
    uint64_t physical_base;
    uint64_t length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
};

struct device_dma_pin {
    bool active;
    struct micros_process_handle process;
    micros_endpoint_t endpoint;
    uint64_t virtual_address;
    uint64_t physical_address;
};

struct device_policy_record {
    bool active;
    micros_endpoint_t endpoint;
    uint32_t window_count;
    uint32_t max_dma_pages;
    struct device_mmio_window windows[DEVICE_POLICY_MAX_WINDOWS];
};

struct device_core_state {
    uint32_t slot_count;
    uint64_t timebase_hz;
    struct device_slot_entry slots[DEVICE_MAX_SLOTS];
    struct device_policy_record policies[DEVICE_POLICY_CAPACITY];
    struct device_mmio_binding mmio[DEVICE_MMIO_BINDING_CAPACITY];
    struct device_dma_pin dma_pins[DEVICE_DMA_PIN_CAPACITY];
    uint32_t active_mmio_count;
    uint32_t active_dma_pin_count;
    uint32_t active_policy_count;
};

struct device_detach_ops {
    void *context;
    void (*quiesce_mmio)(void *context, uint64_t physical_base, uint32_t offset, uint32_t value);
    void (*unmap_mmio)(
        void *context,
        struct micros_process_handle process,
        uint64_t virtual_base,
        uint64_t physical_base,
        size_t page_count
    );
    void (*lock_mm)(void *context);
    void (*unlock_mm)(void *context);
};

void device_core_init(struct device_core_state *state);

bool device_core_register_slot(
    struct device_core_state *state,
    uint64_t physical_base,
    uint64_t length,
    uint32_t irq_source,
    enum device_bus_kind bus_kind
);

void device_core_set_timebase(
    struct device_core_state *state,
    uint64_t timebase_hz
);

bool device_core_caller_has_access(
    const struct device_core_state *state,
    const struct micros_privilege_profile *profile,
    micros_endpoint_t endpoint
);

bool device_core_caller_has_policy_authority(
    const struct micros_privilege_profile *profile
);

void device_core_query_slots(
    const struct device_core_state *state,
    struct device_slot_snapshot *snapshot_out
);

enum micros_syscall_abi_result device_core_set_policy(
    struct device_core_state *state,
    micros_endpoint_t target_endpoint,
    const struct device_policy_spec *spec,
    const struct device_detach_ops *detach_ops
);

enum micros_syscall_abi_result device_core_query_policy(
    const struct device_core_state *state,
    const struct micros_privilege_profile *profile,
    micros_endpoint_t caller_endpoint,
    struct device_policy_spec *spec_out
);

enum micros_syscall_abi_result device_core_prepare_mmio_map(
    const struct device_core_state *state,
    const struct micros_privilege_profile *profile,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    const struct device_mmio_map_request *req,
    size_t *binding_slot_out,
    uint64_t *virtual_base_out
);

void device_core_commit_mmio_map(
    struct device_core_state *state,
    size_t binding_slot,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    const struct device_mmio_map_request *req
);

void device_core_abort_mmio_map(
    struct device_core_state *state,
    size_t binding_slot
);

enum micros_syscall_abi_result device_core_unmap_mmio(
    struct device_core_state *state,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    const struct device_detach_ops *detach_ops
);

enum micros_syscall_abi_result device_core_dma_pin_batch(
    struct device_core_state *state,
    const struct micros_privilege_profile *profile,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    size_t page_count,
    const uint64_t *physical_addresses
);

enum micros_syscall_abi_result device_core_dma_unpin_batch(
    struct device_core_state *state,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    size_t page_count
);

void device_core_detach_endpoint(
    struct device_core_state *state,
    micros_endpoint_t endpoint,
    const struct device_detach_ops *detach_ops
);

bool device_core_classify_mmio_leaf(
    const struct device_core_state *state,
    struct micros_process_handle process,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
);

bool device_core_page_is_dma_pinned(
    const struct device_core_state *state,
    struct micros_process_handle process,
    uint64_t virtual_address
);

#endif
