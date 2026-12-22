#include "micros/runtime.h"

#include "lib/runtime/raw_syscall.h"
#include "micros/bootstrap.h"

static micros_runtime_result_t runtime_syscall(
    uint64_t a0,
    uint64_t a1,
    uint64_t a2,
    uint64_t a3,
    uint64_t a4,
    uint64_t a5,
    uint64_t a6,
    uint64_t a7
)
{
    return micros_runtime_raw_syscall(
        a0,
        a1,
        a2,
        a3,
        a4,
        a5,
        a6,
        a7
    );
}

micros_runtime_result_t micros_runtime_send(
    endpoint_t destination,
    const struct ipc_message *message
)
{
    return runtime_syscall(
        (uint64_t)destination,
        (uint64_t)(uintptr_t)message,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_SEND
    );
}

micros_runtime_result_t micros_runtime_receive(
    endpoint_t source,
    struct ipc_message *message
)
{
    return runtime_syscall(
        (uint64_t)source,
        (uint64_t)(uintptr_t)message,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_RECEIVE
    );
}

micros_runtime_result_t micros_runtime_call(
    endpoint_t destination,
    struct ipc_message *message
)
{
    return runtime_syscall(
        (uint64_t)destination,
        (uint64_t)(uintptr_t)message,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_CALL
    );
}

micros_runtime_result_t micros_runtime_reply(
    uint64_t reply_token,
    const struct ipc_message *message
)
{
    return runtime_syscall(
        reply_token,
        (uint64_t)(uintptr_t)message,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_REPLY
    );
}

micros_runtime_result_t micros_runtime_reply_receive(
    uint64_t reply_token,
    const struct ipc_message *reply_message,
    endpoint_t source,
    struct ipc_message *receive_message
)
{
    return runtime_syscall(
        reply_token,
        (uint64_t)(uintptr_t)reply_message,
        (uint64_t)source,
        (uint64_t)(uintptr_t)receive_message,
        0,
        0,
        0,
        SYSCALL_ABI_REPLY_RECEIVE
    );
}

micros_runtime_result_t micros_runtime_notify(
    endpoint_t destination,
    uint64_t event_mask
)
{
    return runtime_syscall(
        (uint64_t)destination,
        event_mask,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_NOTIFY
    );
}

micros_runtime_result_t micros_runtime_grant_create(
    endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    grant_t *grant_out
)
{
    micros_runtime_result_t result;

    if (grant_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    result = runtime_syscall(
        (uint64_t)grantee,
        (uint64_t)base,
        (uint64_t)length,
        (uint64_t)permissions,
        0,
        0,
        0,
        SYSCALL_ABI_GRANT_CREATE
    );
    if (result < 0) {
        return result;
    }
    *grant_out = (grant_t)(uint64_t)result;
    return SYSCALL_ABI_OK;
}

micros_runtime_result_t micros_runtime_grant_revoke(
    grant_t grant
)
{
    return runtime_syscall(
        (uint64_t)grant,
        0,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_GRANT_REVOKE
    );
}

micros_runtime_result_t micros_runtime_grant_copy_from(
    endpoint_t grantor,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
)
{
    return runtime_syscall(
        (uint64_t)grantor,
        (uint64_t)grant,
        (uint64_t)grant_offset,
        (uint64_t)local_address,
        (uint64_t)length,
        0,
        0,
        SYSCALL_ABI_GRANT_COPY_FROM
    );
}

micros_runtime_result_t micros_runtime_grant_copy_to(
    endpoint_t grantor,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
)
{
    return runtime_syscall(
        (uint64_t)grantor,
        (uint64_t)grant,
        (uint64_t)grant_offset,
        (uint64_t)local_address,
        (uint64_t)length,
        0,
        0,
        SYSCALL_ABI_GRANT_COPY_TO
    );
}

micros_runtime_result_t micros_runtime_grant_validate(
    endpoint_t grantor,
    grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission
)
{
    return runtime_syscall(
        (uint64_t)grantor,
        (uint64_t)grant,
        (uint64_t)grant_offset,
        (uint64_t)length,
        (uint64_t)required_permission,
        0,
        0,
        SYSCALL_ABI_GRANT_VALIDATE
    );
}

micros_runtime_result_t micros_runtime_irq_register(
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    irq_hook_t *hook_out
)
{
    if (hook_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        IRQ_CONTROL_REGISTER,
        (uint64_t)source,
        (uint64_t)flags,
        notify_bit,
        (uint64_t)(uintptr_t)hook_out,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_unregister(irq_hook_t hook)
{
    return runtime_syscall(
        IRQ_CONTROL_UNREGISTER,
        hook,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_reenable(irq_hook_t hook)
{
    return runtime_syscall(
        IRQ_CONTROL_REENABLE,
        hook,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_mask(irq_hook_t hook)
{
    return runtime_syscall(
        IRQ_CONTROL_MASK,
        hook,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_set_policy(
    endpoint_t target_endpoint,
    uint64_t allowed_irq_mask
)
{
    return runtime_syscall(
        IRQ_CONTROL_SET_POLICY,
        (uint64_t)target_endpoint,
        allowed_irq_mask,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_query(
    uint32_t source,
    struct irq_source_info *info_out
)
{
    if (info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        IRQ_CONTROL_QUERY,
        (uint64_t)source,
        (uint64_t)(uintptr_t)info_out,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_set_affinity(
    uint32_t source,
    uint64_t target_hart_id
)
{
    return runtime_syscall(
        IRQ_CONTROL_SET_AFFINITY,
        (uint64_t)source,
        target_hart_id,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_get_affinity(
    uint32_t source,
    struct irq_affinity_info *info_out
)
{
    if (info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        IRQ_CONTROL_GET_AFFINITY,
        (uint64_t)source,
        (uint64_t)(uintptr_t)info_out,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_alloc_msi(
    uint64_t target_hart_id,
    uint64_t notify_bit,
    struct irq_msi_info *info_out
)
{
    if (info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        IRQ_CONTROL_ALLOC_MSI,
        target_hart_id,
        notify_bit,
        (uint64_t)(uintptr_t)info_out,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_free_msi(irq_hook_t handle)
{
    return runtime_syscall(
        IRQ_CONTROL_FREE_MSI,
        handle,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_sendnb(
    endpoint_t destination,
    const struct ipc_message *message
)
{
    if (message == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        (uint64_t)destination,
        (uint64_t)(uintptr_t)message,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_SENDNB
    );
}

micros_runtime_result_t micros_runtime_senda(
    struct ipc_async_entry *entries,
    size_t count
)
{
    if (entries == NULL || count == 0 || count > IPC_ASYNC_BATCH_MAX) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        IPC_SENDA_SUBMIT,
        (uint64_t)(uintptr_t)entries,
        (uint64_t)count,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_SENDA
    );
}

micros_runtime_result_t micros_runtime_senda_cancel(
    ipc_async_id_t async_id
)
{
    return runtime_syscall(
        IPC_SENDA_CANCEL,
        async_id,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_SENDA
    );
}

micros_runtime_result_t micros_runtime_senda_cancel_dest(
    endpoint_t destination
)
{
    return runtime_syscall(
        IPC_SENDA_CANCEL_DEST,
        (uint64_t)destination,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_SENDA
    );
}

micros_runtime_result_t micros_runtime_senda_status(
    struct ipc_async_status *status_out
)
{
    if (status_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        IPC_SENDA_STATUS,
        (uint64_t)(uintptr_t)status_out,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_SENDA
    );
}

micros_runtime_result_t micros_runtime_ipc_filter_add(
    uint32_t filter_type,
    const struct ipc_filter_element *elements,
    size_t count
)
{
    uint64_t cmd;

    if (elements == NULL || count == 0 || count > IPC_FILTER_MAX_ELEMENTS) {
        return SYSCALL_ABI_ARGUMENT;
    }
    if (filter_type == IPC_FILTER_TYPE_BLACKLIST) {
        cmd = IPC_FILTER_ADD_BLACKLIST;
    } else if (filter_type == IPC_FILTER_TYPE_WHITELIST) {
        cmd = IPC_FILTER_ADD_WHITELIST;
    } else {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        cmd,
        (uint64_t)(uintptr_t)elements,
        (uint64_t)count,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IPC_FILTER
    );
}

micros_runtime_result_t micros_runtime_ipc_filter_clear(void)
{
    return runtime_syscall(
        IPC_FILTER_CLEAR,
        0,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IPC_FILTER
    );
}

micros_runtime_result_t micros_runtime_ipc_filter_status(
    struct ipc_filter_status *status_out
)
{
    if (status_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        IPC_FILTER_STATUS,
        (uint64_t)(uintptr_t)status_out,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IPC_FILTER
    );
}

micros_runtime_result_t micros_runtime_ipc_filter_set_alarm(
    uint64_t timeout_ns
)
{
    return runtime_syscall(
        IPC_FILTER_SET_ALARM,
        timeout_ns,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_IPC_FILTER
    );
}

micros_runtime_result_t micros_runtime_receive_timed(
    endpoint_t source,
    uint32_t msg_type,
    bool match_type,
    uint64_t timeout_ns,
    struct ipc_message *message
)
{
    struct ipc_filter_status st;
    bool installed_filter = false;
    micros_runtime_result_t res;

    if (
        message == NULL
        || timeout_ns == 0
        || source == ENDPOINT_NONE
        || (!match_type && msg_type != 0)
    ) {
        return SYSCALL_ABI_ARGUMENT;
    }
    st = (struct ipc_filter_status){0};
    res = micros_runtime_ipc_filter_status(&st);
    if (res != SYSCALL_ABI_OK) {
        return res;
    }
    if (st.active_filters != 0) {
        return SYSCALL_ABI_STATE;
    }
    if (source != ENDPOINT_ANY || match_type) {
        struct ipc_filter_element els[2];

        els[0] = (struct ipc_filter_element){
            .flags = (source != ENDPOINT_ANY ? IPC_FILTER_MATCH_SOURCE : 0U)
                | (match_type ? IPC_FILTER_MATCH_TYPE : 0U),
            .source = source != ENDPOINT_ANY ? source : 0U,
            .msg_type = match_type ? msg_type : 0U,
            .reserved = 0U,
        };
        els[1] = (struct ipc_filter_element){
            .flags = IPC_FILTER_MATCH_SOURCE | IPC_FILTER_MATCH_TYPE,
            .source = ENDPOINT_NONE,
            .msg_type = IPC_TYPE_KERNEL_ALARM,
            .reserved = 0U,
        };
        res = micros_runtime_ipc_filter_add(IPC_FILTER_TYPE_WHITELIST, els, 2U);
        if (res != SYSCALL_ABI_OK) {
            return res;
        }
        installed_filter = true;
    }
    res = micros_runtime_ipc_filter_set_alarm(timeout_ns);
    if (res != SYSCALL_ABI_OK) {
        if (installed_filter) {
            (void)micros_runtime_ipc_filter_clear();
        }
        return res;
    }
    res = micros_runtime_receive(ENDPOINT_ANY, message);
    (void)micros_runtime_ipc_filter_set_alarm(0);
    if (installed_filter) {
        (void)micros_runtime_ipc_filter_clear();
    }
    if (
        res == SYSCALL_ABI_OK
        && message->source == ENDPOINT_NONE
        && message->type == IPC_TYPE_KERNEL_ALARM
    ) {
        return SYSCALL_ABI_TIMED_OUT;
    }
    return res;
}

micros_runtime_result_t micros_runtime_grant_ext_create(
    const struct grant_ext_create *desc,
    grant_ext_t *grant_out
)
{
    micros_runtime_result_t res;

    if (desc == NULL || grant_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    res = runtime_syscall(
        GRANT_EXT_CREATE,
        (uint64_t)(uintptr_t)desc,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_GRANT_EXT
    );
    if (res < 0) {
        return res;
    }
    *grant_out = (grant_ext_t)res;
    return SYSCALL_ABI_OK;
}

micros_runtime_result_t micros_runtime_grant_ext_revoke(
    grant_ext_t grant
)
{
    return runtime_syscall(
        GRANT_EXT_REVOKE,
        grant,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_GRANT_EXT
    );
}

micros_runtime_result_t micros_runtime_grant_ext_inspect(
    grant_ext_t grant,
    struct grant_ext_info *info_out
)
{
    if (info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        GRANT_EXT_INSPECT,
        grant,
        (uint64_t)(uintptr_t)info_out,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_GRANT_EXT
    );
}

micros_runtime_result_t micros_runtime_grant_ext_vsafecopy(
    struct grant_vec_entry *entries,
    size_t count
)
{
    if (entries == NULL || count == 0 || count > GRANT_EXT_VECT_MAX) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        GRANT_EXT_VSAFECOPY,
        (uint64_t)(uintptr_t)entries,
        (uint64_t)count,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_GRANT_EXT
    );
}

micros_runtime_result_t micros_runtime_grant_ext_validate(
    endpoint_t remote_endpoint,
    uint64_t grant,
    uint64_t grant_offset,
    uint64_t length,
    uint32_t required_permissions
)
{
    return runtime_syscall(
        GRANT_EXT_VALIDATE,
        (uint64_t)remote_endpoint,
        grant,
        grant_offset,
        length,
        (uint64_t)required_permissions,
        0,
        SYSCALL_ABI_GRANT_EXT
    );
}

micros_runtime_result_t micros_runtime_thread_create(
    uintptr_t entry_pc,
    uintptr_t stack_top,
    uintptr_t arg0,
    uintptr_t tp_value,
    uint64_t *token_out
)
{
    return runtime_syscall(
        THREAD_CONTROL_CREATE,
        (uint64_t)entry_pc,
        (uint64_t)stack_top,
        (uint64_t)arg0,
        (uint64_t)tp_value,
        (uint64_t)(uintptr_t)token_out,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_exit(
    uint32_t *clear_tid_addr
)
{
    return runtime_syscall(
        THREAD_CONTROL_EXIT,
        (uint64_t)(uintptr_t)clear_tid_addr,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_yield(void)
{
    return runtime_syscall(
        THREAD_CONTROL_YIELD,
        0,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_futex_wait(
    const uint32_t *uaddr,
    uint32_t expected,
    uint64_t timeout_ns,
    uint32_t flags
)
{
    if (uaddr == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        THREAD_CONTROL_FUTEX_WAIT,
        (uint64_t)(uintptr_t)uaddr,
        (uint64_t)expected,
        timeout_ns,
        (uint64_t)flags,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_futex_wake(
    const uint32_t *uaddr,
    uint32_t max_wake,
    uint32_t flags,
    uint32_t *woken_out
)
{
    if (uaddr == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        THREAD_CONTROL_FUTEX_WAKE,
        (uint64_t)(uintptr_t)uaddr,
        (uint64_t)max_wake,
        (uint64_t)flags,
        (uint64_t)(uintptr_t)woken_out,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_self(
    struct thread_self_info *info_out
)
{
    if (info_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        THREAD_CONTROL_SELF,
        (uint64_t)(uintptr_t)info_out,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_terminate_siblings(void)
{
    return runtime_syscall(
        THREAD_CONTROL_TERMINATE_SIBLINGS,
        0,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_interrupt(
    uint64_t target_thread_token
)
{
    return runtime_syscall(
        THREAD_CONTROL_INTERRUPT,
        target_thread_token,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_cputime(
    uint64_t target_thread_token,
    uint64_t *cpu_ns_out
)
{
    if (cpu_ns_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        THREAD_CONTROL_CPUTIME,
        target_thread_token,
        (uint64_t)(uintptr_t)cpu_ns_out,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_getcpu(void)
{
    return runtime_syscall(
        THREAD_CONTROL_GETCPU,
        0,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_set_affinity(
    uint64_t cpu_mask
)
{
    if (cpu_mask == 0U) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        THREAD_CONTROL_SET_AFFINITY,
        cpu_mask,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_thread_get_affinity(void)
{
    return runtime_syscall(
        THREAD_CONTROL_GET_AFFINITY,
        0,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_THREAD_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_query_slots(
    struct device_slot_snapshot *snapshot_out
)
{
    if (snapshot_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        DEVICE_CONTROL_QUERY_SLOTS,
        (uint64_t)(uintptr_t)snapshot_out,
        sizeof(*snapshot_out),
        0,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_set_policy(
    endpoint_t target_endpoint,
    const struct device_policy_spec *spec
)
{
    if (spec == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        DEVICE_CONTROL_SET_POLICY,
        (uint64_t)target_endpoint,
        (uint64_t)(uintptr_t)spec,
        sizeof(*spec),
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_query_policy(
    struct device_policy_spec *spec_out
)
{
    if (spec_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        DEVICE_CONTROL_QUERY_POLICY,
        (uint64_t)(uintptr_t)spec_out,
        sizeof(*spec_out),
        0,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_mmio_map(
    const struct device_mmio_map_request *req,
    uint64_t *virtual_base_out
)
{
    if (req == NULL || virtual_base_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    *virtual_base_out = 0U;
    return runtime_syscall(
        DEVICE_CONTROL_MMIO_MAP,
        (uint64_t)(uintptr_t)req,
        (uint64_t)(uintptr_t)virtual_base_out,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_mmio_unmap(
    uint64_t virtual_base
)
{
    return runtime_syscall(
        DEVICE_CONTROL_MMIO_UNMAP,
        virtual_base,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_dma_pin(
    uintptr_t virtual_base,
    size_t page_count,
    uint64_t *physical_addresses_out
)
{
    if (physical_addresses_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        DEVICE_CONTROL_DMA_PIN,
        (uint64_t)virtual_base,
        (uint64_t)page_count,
        (uint64_t)(uintptr_t)physical_addresses_out,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_dma_unpin(
    uintptr_t virtual_base,
    size_t page_count
)
{
    return runtime_syscall(
        DEVICE_CONTROL_DMA_UNPIN,
        (uint64_t)virtual_base,
        (uint64_t)page_count,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_dma_sync(
    uintptr_t virtual_address,
    size_t length,
    uint32_t direction
)
{
    return runtime_syscall(
        DEVICE_CONTROL_DMA_SYNC,
        (uint64_t)virtual_address,
        (uint64_t)length,
        (uint64_t)direction,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}

micros_runtime_result_t micros_runtime_device_clock_ms(
    uint64_t *ms_out
)
{
    if (ms_out == NULL) {
        return SYSCALL_ABI_ARGUMENT;
    }
    *ms_out = 0U;
    return runtime_syscall(
        DEVICE_CONTROL_CLOCK_MS,
        (uint64_t)(uintptr_t)ms_out,
        0,
        0,
        0,
        0,
        0,
        SYSCALL_ABI_DEVICE_CONTROL
    );
}
