#include "micros/runtime.h"

#include "lib/runtime/raw_syscall.h"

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
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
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
        MICROS_SYSCALL_ABI_SEND
    );
}

micros_runtime_result_t micros_runtime_receive(
    micros_endpoint_t source,
    struct micros_ipc_message *message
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
        MICROS_SYSCALL_ABI_RECEIVE
    );
}

micros_runtime_result_t micros_runtime_call(
    micros_endpoint_t destination,
    struct micros_ipc_message *message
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
        MICROS_SYSCALL_ABI_CALL
    );
}

micros_runtime_result_t micros_runtime_reply(
    uint64_t reply_token,
    const struct micros_ipc_message *message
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
        MICROS_SYSCALL_ABI_REPLY
    );
}

micros_runtime_result_t micros_runtime_reply_receive(
    uint64_t reply_token,
    const struct micros_ipc_message *reply_message,
    micros_endpoint_t source,
    struct micros_ipc_message *receive_message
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
        MICROS_SYSCALL_ABI_REPLY_RECEIVE
    );
}

micros_runtime_result_t micros_runtime_notify(
    micros_endpoint_t destination,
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
        MICROS_SYSCALL_ABI_NOTIFY
    );
}

micros_runtime_result_t micros_runtime_grant_create(
    micros_endpoint_t grantee,
    uintptr_t base,
    size_t length,
    uint32_t permissions,
    micros_grant_t *grant_out
)
{
    micros_runtime_result_t result;

    if (grant_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    result = runtime_syscall(
        (uint64_t)grantee,
        (uint64_t)base,
        (uint64_t)length,
        (uint64_t)permissions,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_GRANT_CREATE
    );
    if (result < 0) {
        return result;
    }
    *grant_out = (micros_grant_t)(uint64_t)result;
    return MICROS_SYSCALL_ABI_OK;
}

micros_runtime_result_t micros_runtime_grant_revoke(
    micros_grant_t grant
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
        MICROS_SYSCALL_ABI_GRANT_REVOKE
    );
}

micros_runtime_result_t micros_runtime_grant_copy_from(
    micros_endpoint_t grantor,
    micros_grant_t grant,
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
        MICROS_SYSCALL_ABI_GRANT_COPY_FROM
    );
}

micros_runtime_result_t micros_runtime_grant_copy_to(
    micros_endpoint_t grantor,
    micros_grant_t grant,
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
        MICROS_SYSCALL_ABI_GRANT_COPY_TO
    );
}

micros_runtime_result_t micros_runtime_grant_validate(
    micros_endpoint_t grantor,
    micros_grant_t grant,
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
        MICROS_SYSCALL_ABI_GRANT_VALIDATE
    );
}

micros_runtime_result_t micros_runtime_irq_register(
    uint32_t source,
    uint32_t flags,
    uint64_t notify_bit,
    micros_irq_hook_t *hook_out
)
{
    if (hook_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        MICROS_IRQ_CONTROL_REGISTER,
        (uint64_t)source,
        (uint64_t)flags,
        notify_bit,
        (uint64_t)(uintptr_t)hook_out,
        0,
        0,
        MICROS_SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_unregister(micros_irq_hook_t hook)
{
    return runtime_syscall(
        MICROS_IRQ_CONTROL_UNREGISTER,
        hook,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_reenable(micros_irq_hook_t hook)
{
    return runtime_syscall(
        MICROS_IRQ_CONTROL_REENABLE,
        hook,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_mask(micros_irq_hook_t hook)
{
    return runtime_syscall(
        MICROS_IRQ_CONTROL_MASK,
        hook,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_set_policy(
    micros_endpoint_t target_endpoint,
    uint32_t allowed_irq_mask
)
{
    return runtime_syscall(
        MICROS_IRQ_CONTROL_SET_POLICY,
        (uint64_t)target_endpoint,
        (uint64_t)allowed_irq_mask,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_irq_query(
    uint32_t source,
    struct micros_irq_source_info *info_out
)
{
    if (info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        MICROS_IRQ_CONTROL_QUERY,
        (uint64_t)source,
        (uint64_t)(uintptr_t)info_out,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_IRQ_CONTROL
    );
}

micros_runtime_result_t micros_runtime_sendnb(
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
)
{
    if (message == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        (uint64_t)destination,
        (uint64_t)(uintptr_t)message,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SENDNB
    );
}

micros_runtime_result_t micros_runtime_senda(
    struct micros_ipc_async_entry *entries,
    size_t count
)
{
    if (entries == NULL || count == 0 || count > MICROS_IPC_ASYNC_BATCH_MAX) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        MICROS_IPC_SENDA_SUBMIT,
        (uint64_t)(uintptr_t)entries,
        (uint64_t)count,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SENDA
    );
}

micros_runtime_result_t micros_runtime_senda_cancel(
    micros_ipc_async_id_t async_id
)
{
    return runtime_syscall(
        MICROS_IPC_SENDA_CANCEL,
        async_id,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SENDA
    );
}

micros_runtime_result_t micros_runtime_senda_cancel_dest(
    micros_endpoint_t destination
)
{
    return runtime_syscall(
        MICROS_IPC_SENDA_CANCEL_DEST,
        (uint64_t)destination,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SENDA
    );
}

micros_runtime_result_t micros_runtime_senda_status(
    struct micros_ipc_async_status *status_out
)
{
    if (status_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return runtime_syscall(
        MICROS_IPC_SENDA_STATUS,
        (uint64_t)(uintptr_t)status_out,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SENDA
    );
}
