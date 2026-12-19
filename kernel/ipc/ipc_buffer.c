#include "micros/ipc_buffer.h"
#include "micros/work_observation.h"

#include <stddef.h>

#include "kernel/ipc/ipc_buffer_internal.h"
#include "lib/runtime/memory.h"
#include "micros/device_control.h"
#include "micros/kernel_memory_map.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static enum ipc_buffer_error map_address_error(
    enum user_address_space_error error
)
{
    switch (error) {
    case USER_ADDRESS_SPACE_OK:
        return IPC_BUFFER_OK;
    case USER_ADDRESS_SPACE_ERROR_RANGE:
    case USER_ADDRESS_SPACE_ERROR_NOT_MAPPED:
    case USER_ADDRESS_SPACE_ERROR_PERMISSION:
        return IPC_BUFFER_ERROR_MESSAGE_FAULT;
    default:
        return IPC_BUFFER_ERROR_INVARIANT;
    }
}

static enum ipc_buffer_error plan_buffer(
    struct micros_process_handle process,
    uint64_t user_address,
    uint32_t access,
    struct ipc_buffer_plan *plan
)
{
    uint64_t current;
    size_t remaining = sizeof(struct ipc_message);

    if (
        plan == NULL
        || user_address == 0U
        || (user_address & 7U) != 0U
        || access == 0U
        || (access & ~(IPC_BUFFER_READ | IPC_BUFFER_WRITE)) != 0U
    ) {
        return IPC_BUFFER_ERROR_ARGUMENT;
    }
    if (
        UINT64_MAX - user_address < sizeof(struct ipc_message) - 1U
        || user_address < MICROS_USER_VIRTUAL_BASE
        || user_address + sizeof(struct ipc_message) > USER_VIRTUAL_END
    ) {
        return IPC_BUFFER_ERROR_MESSAGE_FAULT;
    }
    current = user_address;
    plan->chunk_count = 0U;
    while (remaining != 0U) {
        uint64_t physical_address;
        uint32_t permissions;
        size_t contiguous;
        size_t chunk_size;
        enum user_address_space_error address_error;

        if (plan->chunk_count >= 2U) {
            return IPC_BUFFER_ERROR_INVARIANT;
        }
        if (current >= DEVICE_MMIO_VA_BASE && current < DEVICE_MMIO_VA_END) {
            return IPC_BUFFER_ERROR_MESSAGE_FAULT;
        }
#ifdef MICROS_BUILD_IPC_SYSCALL_TEST
        MICROS_TEST_WORK_HIT("ipc01-target-buffer-lookup", MICROS_WORK_OWNER_KERNEL_IPC,
                             MICROS_WORK_KIND_INDEX_PROBE, 1);
#endif
        address_error = user_address_space_translate(
            process,
            current,
            &physical_address,
            &permissions,
            &contiguous
        );
        if (address_error != USER_ADDRESS_SPACE_OK) {
            return map_address_error(address_error);
        }
        if (
            ((access & IPC_BUFFER_READ) != 0U
                && (permissions & SV39_PERMISSION_READ) == 0U)
            || ((access & IPC_BUFFER_WRITE) != 0U
                && (permissions & SV39_PERMISSION_WRITE) == 0U)
        ) {
            return IPC_BUFFER_ERROR_MESSAGE_FAULT;
        }
        chunk_size = contiguous < remaining ? contiguous : remaining;
        plan->chunks[plan->chunk_count].physical_address = physical_address;
        plan->chunks[plan->chunk_count].size = chunk_size;
        ++plan->chunk_count;
        current += chunk_size;
        remaining -= chunk_size;
    }
    return IPC_BUFFER_OK;
}

static void copy_from_plan(
    void *destination,
    const struct ipc_buffer_plan *plan
)
{
    unsigned char *output = destination;
    size_t output_offset = 0U;

    for (size_t i = 0U; i < plan->chunk_count; ++i) {
        (void)micros_runtime_memcpy(
            output + output_offset,
            micros_phys_to_virt_const(plan->chunks[i].physical_address),
            plan->chunks[i].size
        );
        output_offset += plan->chunks[i].size;
    }
}

static void copy_to_plan(
    const struct ipc_buffer_plan *plan,
    const void *source
)
{
    const unsigned char *input = source;
    size_t input_offset = 0U;

    for (size_t i = 0U; i < plan->chunk_count; ++i) {
        (void)micros_runtime_memcpy(
            micros_phys_to_virt(plan->chunks[i].physical_address),
            input + input_offset,
            plan->chunks[i].size
        );
        input_offset += plan->chunks[i].size;
    }
}

enum ipc_buffer_error ipc_buffer_validate(
    struct micros_process_handle process,
    uint64_t user_address,
    uint32_t access
)
{
    struct ipc_buffer_plan plan;

    return plan_buffer(process, user_address, access, &plan);
}

enum ipc_buffer_error ipc_buffer_snapshot(
    struct micros_process_handle process,
    uint64_t user_address,
    uint32_t access,
    struct ipc_message *message
)
{
    struct ipc_buffer_plan plan;
    enum ipc_buffer_error error;

    if (message == NULL || (access & IPC_BUFFER_READ) == 0U) {
        return IPC_BUFFER_ERROR_ARGUMENT;
    }
    error = plan_buffer(process, user_address, access, &plan);
    if (error != IPC_BUFFER_OK) {
        return error;
    }
    copy_from_plan(message, &plan);
    return IPC_BUFFER_OK;
}

enum ipc_buffer_error ipc_buffer_write(
    struct micros_process_handle process,
    uint64_t user_address,
    const struct ipc_message *message
)
{
    struct ipc_buffer_plan plan;
    enum ipc_buffer_error error;

    if (message == NULL) {
        return IPC_BUFFER_ERROR_ARGUMENT;
    }
    error = ipc_buffer_prepare_write(process, user_address, &plan);
    if (error != IPC_BUFFER_OK) {
        return error;
    }
    ipc_buffer_commit_write(&plan, message);
    return IPC_BUFFER_OK;
}

enum ipc_buffer_error ipc_buffer_prepare_write(
    struct micros_process_handle process,
    uint64_t user_address,
    struct ipc_buffer_plan *plan
)
{
    return plan_buffer(process, user_address, IPC_BUFFER_WRITE, plan);
}

void ipc_buffer_commit_write(
    const struct ipc_buffer_plan *plan,
    const struct ipc_message *message
)
{
    copy_to_plan(plan, message);
}
