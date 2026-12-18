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
    sizeof(micros_endpoint_t) == 4,
    "the endpoint ABI must remain 32 bits"
);
_Static_assert(
    sizeof(micros_grant_t) == 4,
    "the grant ABI must remain 32 bits"
);
_Static_assert(
    sizeof(struct micros_ipc_message) == 64,
    "the IPC message ABI must remain 64 bytes"
);
_Static_assert(
    _Alignof(struct micros_ipc_message) == 8,
    "the IPC message ABI must remain eight-byte aligned"
);

void micros_service_main(void);

micros_runtime_result_t micros_runtime_send(
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
);

micros_runtime_result_t micros_runtime_receive(
    micros_endpoint_t source,
    struct micros_ipc_message *message
);

micros_runtime_result_t micros_runtime_call(
    micros_endpoint_t destination,
    struct micros_ipc_message *message
);

micros_runtime_result_t micros_runtime_reply(
    uint64_t reply_token,
    const struct micros_ipc_message *message
);

micros_runtime_result_t micros_runtime_reply_receive(
    uint64_t reply_token,
    const struct micros_ipc_message *reply_message,
    micros_endpoint_t source,
    struct micros_ipc_message *receive_message
);

micros_runtime_result_t micros_runtime_notify(
    micros_endpoint_t destination,
    uint64_t event_mask
);

micros_runtime_result_t micros_runtime_grant_create(
    micros_endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    micros_grant_t *grant_out
);

micros_runtime_result_t micros_runtime_grant_revoke(
    micros_grant_t grant
);

micros_runtime_result_t micros_runtime_grant_copy_from(
    micros_endpoint_t grantor,
    micros_grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
);

micros_runtime_result_t micros_runtime_grant_copy_to(
    micros_endpoint_t grantor,
    micros_grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
);

micros_runtime_result_t micros_runtime_grant_validate(
    micros_endpoint_t grantor,
    micros_grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission
);

micros_runtime_result_t micros_runtime_irq_register(
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    micros_irq_hook_t *hook_out
);

micros_runtime_result_t micros_runtime_irq_unregister(micros_irq_hook_t hook);

micros_runtime_result_t micros_runtime_irq_reenable(micros_irq_hook_t hook);

micros_runtime_result_t micros_runtime_irq_mask(micros_irq_hook_t hook);

micros_runtime_result_t micros_runtime_irq_set_policy(
    micros_endpoint_t target_endpoint,
    uint32_t allowed_irq_mask
);

micros_runtime_result_t micros_runtime_irq_query(
    uint32_t source,
    struct micros_irq_source_info *info_out
);

micros_runtime_result_t micros_runtime_sendnb(
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
);

micros_runtime_result_t micros_runtime_senda(
    struct micros_ipc_async_entry *entries,
    size_t count
);

micros_runtime_result_t micros_runtime_senda_cancel(
    micros_ipc_async_id_t async_id
);

micros_runtime_result_t micros_runtime_senda_cancel_dest(
    micros_endpoint_t destination
);

micros_runtime_result_t micros_runtime_senda_status(
    struct micros_ipc_async_status *status_out
);

micros_runtime_result_t micros_runtime_ipc_filter_add(
    uint32_t filter_type,
    const struct micros_ipc_filter_element *elements,
    size_t count
);

micros_runtime_result_t micros_runtime_ipc_filter_clear(void);

micros_runtime_result_t micros_runtime_ipc_filter_status(
    struct micros_ipc_filter_status *status_out
);

micros_runtime_result_t micros_runtime_ipc_filter_set_alarm(
    uint64_t timeout_ns
);

micros_runtime_result_t micros_runtime_receive_timed(
    micros_endpoint_t source,
    uint32_t msg_type,
    bool match_type,
    uint64_t timeout_ns,
    struct micros_ipc_message *message
);

micros_runtime_result_t micros_runtime_grant_ext_create(
    const struct micros_grant_ext_create *desc,
    micros_grant_ext_t *grant_out
);

micros_runtime_result_t micros_runtime_grant_ext_revoke(
    micros_grant_ext_t grant
);

micros_runtime_result_t micros_runtime_grant_ext_inspect(
    micros_grant_ext_t grant,
    struct micros_grant_ext_info *info_out
);

micros_runtime_result_t micros_runtime_grant_ext_vsafecopy(
    struct micros_grant_vec_entry *entries,
    size_t count
);

micros_runtime_result_t micros_runtime_grant_ext_validate(
    micros_endpoint_t remote_endpoint,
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
    struct micros_thread_self_info *info_out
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

micros_runtime_result_t micros_runtime_net_identify(
    struct micros_net_device_info *info_out
);

micros_runtime_result_t micros_runtime_net_tx(
    const void *frame,
    size_t length
);

micros_runtime_result_t micros_runtime_net_rx(
    void *frame_out,
    size_t capacity,
    size_t *length_out
);

micros_runtime_result_t micros_runtime_net_irq_info(
    uint32_t *irq_source_out
);

micros_runtime_result_t micros_runtime_net_link_status(
    uint32_t *flags_out
);

micros_runtime_result_t micros_runtime_net_clock_ms(
    uint64_t *ms_out
);

micros_runtime_result_t micros_runtime_device_query_slots(
    struct micros_device_slot_snapshot *snapshot_out
);

micros_runtime_result_t micros_runtime_device_set_policy(
    micros_endpoint_t target_endpoint,
    const struct micros_device_policy_spec *spec
);

micros_runtime_result_t micros_runtime_device_query_policy(
    struct micros_device_policy_spec *spec_out
);

micros_runtime_result_t micros_runtime_device_mmio_map(
    const struct micros_device_mmio_map_request *req,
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

micros_runtime_result_t micros_runtime_device_clock_ms(
    uint64_t *ms_out
);

#endif
