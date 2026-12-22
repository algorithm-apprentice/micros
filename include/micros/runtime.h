#ifndef MICROS_RUNTIME_H
#define MICROS_RUNTIME_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/device_control.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/grant_ext.h"
#include "micros/ipc.h"
#include "micros/ipc_async.h"
#include "micros/ipc_filter.h"
#include "micros/irq.h"
#include "micros/net.h"
#include "micros/syscall_abi.h"
#include "micros/thread_control.h"

typedef int64_t micros_runtime_result_t;

_Static_assert(CHAR_BIT == 8, "the user runtime requires eight-bit bytes");
_Static_assert(
    sizeof(uintptr_t) == 8,
    "the user runtime requires 64-bit pointers"
);
_Static_assert(
    sizeof(size_t) == 8,
    "the user runtime requires 64-bit sizes"
);
_Static_assert(
    sizeof(micros_runtime_result_t) == 8,
    "the user runtime result must remain 64 bits"
);
_Static_assert(
    sizeof(endpoint_t) == 4,
    "the endpoint ABI must remain 32 bits"
);
_Static_assert(
    sizeof(grant_t) == 4,
    "the grant ABI must remain 32 bits"
);
_Static_assert(
    sizeof(struct ipc_message) == 64,
    "the IPC message ABI must remain 64 bytes"
);
_Static_assert(
    _Alignof(struct ipc_message) == 8,
    "the IPC message ABI must remain eight-byte aligned"
);

void micros_service_main(void);

micros_runtime_result_t micros_runtime_send(
    endpoint_t destination,
    const struct ipc_message *message
);

micros_runtime_result_t micros_runtime_receive(
    endpoint_t source,
    struct ipc_message *message
);

micros_runtime_result_t micros_runtime_call(
    endpoint_t destination,
    struct ipc_message *message
);

micros_runtime_result_t micros_runtime_reply(
    uint64_t reply_token,
    const struct ipc_message *message
);

micros_runtime_result_t micros_runtime_reply_receive(
    uint64_t reply_token,
    const struct ipc_message *reply_message,
    endpoint_t source,
    struct ipc_message *receive_message
);

micros_runtime_result_t micros_runtime_notify(
    endpoint_t destination,
    uint64_t event_mask
);

micros_runtime_result_t micros_runtime_grant_create(
    endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    grant_t *grant_out
);

micros_runtime_result_t micros_runtime_grant_revoke(
    grant_t grant
);

micros_runtime_result_t micros_runtime_grant_copy_from(
    endpoint_t grantor,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
);

micros_runtime_result_t micros_runtime_grant_copy_to(
    endpoint_t grantor,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
);

micros_runtime_result_t micros_runtime_grant_validate(
    endpoint_t grantor,
    grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission
);

micros_runtime_result_t micros_runtime_irq_register(
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    irq_hook_t *hook_out
);

micros_runtime_result_t micros_runtime_irq_unregister(irq_hook_t hook);

micros_runtime_result_t micros_runtime_irq_reenable(irq_hook_t hook);

micros_runtime_result_t micros_runtime_irq_mask(irq_hook_t hook);

micros_runtime_result_t micros_runtime_irq_set_policy(
    endpoint_t target_endpoint,
    uint64_t allowed_irq_mask
);

micros_runtime_result_t micros_runtime_irq_query(
    uint32_t source,
    struct irq_source_info *info_out
);

micros_runtime_result_t micros_runtime_irq_set_affinity(
    uint32_t source,
    uint64_t target_hart_id
);

micros_runtime_result_t micros_runtime_irq_get_affinity(
    uint32_t source,
    struct irq_affinity_info *info_out
);

micros_runtime_result_t micros_runtime_irq_alloc_msi(
    uint64_t target_hart_id,
    uint64_t notify_bit,
    struct irq_msi_info *info_out
);

micros_runtime_result_t micros_runtime_irq_free_msi(irq_hook_t handle);

micros_runtime_result_t micros_runtime_sendnb(
    endpoint_t destination,
    const struct ipc_message *message
);

micros_runtime_result_t micros_runtime_senda(
    struct ipc_async_entry *entries,
    size_t count
);

micros_runtime_result_t micros_runtime_senda_cancel(
    ipc_async_id_t async_id
);

micros_runtime_result_t micros_runtime_senda_cancel_dest(
    endpoint_t destination
);

micros_runtime_result_t micros_runtime_senda_status(
    struct ipc_async_status *status_out
);

micros_runtime_result_t micros_runtime_ipc_filter_add(
    uint32_t filter_type,
    const struct ipc_filter_element *elements,
    size_t count
);

micros_runtime_result_t micros_runtime_ipc_filter_clear(void);

micros_runtime_result_t micros_runtime_ipc_filter_status(
    struct ipc_filter_status *status_out
);

micros_runtime_result_t micros_runtime_ipc_filter_set_alarm(
    uint64_t timeout_ns
);

micros_runtime_result_t micros_runtime_receive_timed(
    endpoint_t source,
    uint32_t msg_type,
    bool match_type,
    uint64_t timeout_ns,
    struct ipc_message *message
);

micros_runtime_result_t micros_runtime_grant_ext_create(
    const struct grant_ext_create *desc,
    grant_ext_t *grant_out
);

micros_runtime_result_t micros_runtime_grant_ext_revoke(
    grant_ext_t grant
);

micros_runtime_result_t micros_runtime_grant_ext_inspect(
    grant_ext_t grant,
    struct grant_ext_info *info_out
);

micros_runtime_result_t micros_runtime_grant_ext_vsafecopy(
    struct grant_vec_entry *entries,
    size_t count
);

micros_runtime_result_t micros_runtime_grant_ext_validate(
    endpoint_t remote_endpoint,
    uint64_t grant,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permissions
);

micros_runtime_result_t micros_runtime_thread_create(
    uintptr_t entry_pc,
    uintptr_t stack_top,
    uintptr_t arg0,
    uintptr_t tp_value,
    uint64_t *token_out
);

micros_runtime_result_t micros_runtime_thread_exit(
    uint32_t *clear_tid_addr
);

micros_runtime_result_t micros_runtime_thread_yield(void);

micros_runtime_result_t micros_runtime_futex_wait(
    const uint32_t *uaddr,
    uint32_t expected,
    uint64_t timeout_ns,
    uint32_t flags
);

micros_runtime_result_t micros_runtime_futex_wake(
    const uint32_t *uaddr,
    uint32_t max_wake,
    uint32_t flags,
    uint32_t *woken_out
);

micros_runtime_result_t micros_runtime_thread_self(
    struct thread_self_info *info_out
);

micros_runtime_result_t micros_runtime_thread_terminate_siblings(void);

micros_runtime_result_t micros_runtime_thread_interrupt(
    uint64_t target_thread_token
);

micros_runtime_result_t micros_runtime_thread_cputime(
    uint64_t target_thread_token,
    uint64_t *cpu_ns_out
);

micros_runtime_result_t micros_runtime_thread_getcpu(void);

micros_runtime_result_t micros_runtime_thread_set_affinity(
    uint64_t cpu_mask
);

micros_runtime_result_t micros_runtime_thread_get_affinity(void);

micros_runtime_result_t micros_runtime_device_query_slots(
    struct device_slot_snapshot *snapshot_out
);

micros_runtime_result_t micros_runtime_device_set_policy(
    endpoint_t target_endpoint,
    const struct device_policy_spec *spec
);

micros_runtime_result_t micros_runtime_device_query_policy(
    struct device_policy_spec *spec_out
);

micros_runtime_result_t micros_runtime_device_mmio_map(
    const struct device_mmio_map_request *req,
    uint64_t *virtual_base_out
);

micros_runtime_result_t micros_runtime_device_mmio_unmap(
    uint64_t virtual_base
);

micros_runtime_result_t micros_runtime_device_dma_pin(
    uintptr_t virtual_base,
    size_t page_count,
    uint64_t *physical_addresses_out
);

micros_runtime_result_t micros_runtime_device_dma_unpin(
    uintptr_t virtual_base,
    size_t page_count
);

micros_runtime_result_t micros_runtime_device_dma_sync(
    uintptr_t virtual_address,
    size_t length,
    uint32_t direction
);

micros_runtime_result_t micros_runtime_device_clock_ms(
    uint64_t *ms_out
);

#endif
