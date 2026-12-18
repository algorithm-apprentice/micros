#ifndef MICROS_KERNEL_DEVICE_CORE_H
#define MICROS_KERNEL_DEVICE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/device_control.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/syscall_abi.h"

struct micros_device_mmio_binding {
    bool active;
    struct micros_process_handle process;
    micros_endpoint_t endpoint;
    uint64_t virtual_base;
    uint64_t physical_base;
    uint64_t length;
    uint32_t quiesce_offset;
    uint32_t quiesce_value;
};

struct micros_device_dma_pin {
    bool active;
    struct micros_process_handle process;
    micros_endpoint_t endpoint;
    uint64_t virtual_address;
    uint64_t physical_address;
};

struct micros_device_policy_record {
    bool active;
    micros_endpoint_t endpoint;
    uint32_t window_count;
    uint32_t max_dma_pages;
    struct micros_device_mmio_window windows[MICROS_DEVICE_POLICY_MAX_WINDOWS];
};

struct micros_device_core_state {
    uint32_t slot_count;
    uint64_t timebase_hz;
    struct micros_device_slot_entry slots[MICROS_DEVICE_MAX_SLOTS];
    struct micros_device_policy_record policies[MICROS_DEVICE_POLICY_CAPACITY];
    struct micros_device_mmio_binding mmio[MICROS_DEVICE_MMIO_BINDING_CAPACITY];
    struct micros_device_dma_pin dma_pins[MICROS_DEVICE_DMA_PIN_CAPACITY];
    uint32_t active_mmio_count;
    uint32_t active_dma_pin_count;
    uint32_t active_policy_count;
};

struct micros_device_detach_ops {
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

void micros_device_core_init(struct micros_device_core_state *state);

bool micros_device_core_register_slot(
    struct micros_device_core_state *state,
    uint64_t physical_base,
    uint64_t length,
    uint32_t irq_source,
    enum micros_device_bus_kind bus_kind
);

void micros_device_core_set_timebase(
    struct micros_device_core_state *state,
    uint64_t timebase_hz
);

bool micros_device_core_caller_has_access(
    const struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    micros_endpoint_t endpoint
);

bool micros_device_core_caller_has_policy_authority(
    const struct micros_privilege_profile *profile
);

void micros_device_core_query_slots(
    const struct micros_device_core_state *state,
    struct micros_device_slot_snapshot *snapshot_out
);

enum micros_syscall_abi_result micros_device_core_set_policy(
    struct micros_device_core_state *state,
    micros_endpoint_t target_endpoint,
    const struct micros_device_policy_spec *spec,
    const struct micros_device_detach_ops *detach_ops
);

enum micros_syscall_abi_result micros_device_core_query_policy(
    const struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    micros_endpoint_t caller_endpoint,
    struct micros_device_policy_spec *spec_out
);

enum micros_syscall_abi_result micros_device_core_prepare_mmio_map(
    const struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    const struct micros_device_mmio_map_request *req,
    size_t *binding_slot_out,
    uint64_t *virtual_base_out
);

void micros_device_core_commit_mmio_map(
    struct micros_device_core_state *state,
    size_t binding_slot,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    const struct micros_device_mmio_map_request *req
);

void micros_device_core_abort_mmio_map(
    struct micros_device_core_state *state,
    size_t binding_slot
);

enum micros_syscall_abi_result micros_device_core_unmap_mmio(
    struct micros_device_core_state *state,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    const struct micros_device_detach_ops *detach_ops
);

enum micros_syscall_abi_result micros_device_core_dma_pin_batch(
    struct micros_device_core_state *state,
    const struct micros_privilege_profile *profile,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    size_t page_count,
    const uint64_t *physical_addresses
);

enum micros_syscall_abi_result micros_device_core_dma_unpin_batch(
    struct micros_device_core_state *state,
    struct micros_process_handle process,
    micros_endpoint_t endpoint,
    uint64_t virtual_base,
    size_t page_count
);

void micros_device_core_detach_endpoint(
    struct micros_device_core_state *state,
    micros_endpoint_t endpoint,
    const struct micros_device_detach_ops *detach_ops
);

bool micros_device_core_classify_mmio_leaf(
    const struct micros_device_core_state *state,
    struct micros_process_handle process,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t permissions
);

bool micros_device_core_page_is_dma_pinned(
    const struct micros_device_core_state *state,
    struct micros_process_handle process,
    uint64_t virtual_address
);

#endif
