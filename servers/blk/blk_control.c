#include "servers/blk/blk_control.h"

#include "lib/runtime/raw_syscall.h"
#include "micros/syscall_abi.h"

micros_runtime_result_t micros_blk_control_identify_syscall(
    struct micros_blk_device_info *info_out
)
{
    if (info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_BLK_CONTROL_IDENTIFY,
        (uintptr_t)info_out,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_BLK_CONTROL
    );
}

micros_runtime_result_t micros_blk_control_transfer_syscall(
    enum micros_blk_transfer_direction direction,
    uint64_t lba,
    uint32_t sector_count,
    void *buffer
)
{
    if (buffer == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_BLK_CONTROL_TRANSFER,
        (uint64_t)direction,
        lba,
        (uint64_t)sector_count,
        (uintptr_t)buffer,
        0,
        0,
        MICROS_SYSCALL_ABI_BLK_CONTROL
    );
}

micros_runtime_result_t micros_blk_control_flush_syscall(void)
{
    return micros_runtime_raw_syscall(
        MICROS_BLK_CONTROL_FLUSH,
        0,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_BLK_CONTROL
    );
}
