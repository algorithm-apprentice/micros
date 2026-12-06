#ifndef MICROS_SERVERS_BLK_BLK_CONTROL_H
#define MICROS_SERVERS_BLK_BLK_CONTROL_H

#include <stdint.h>

#include "micros/blk.h"
#include "micros/runtime.h"

micros_runtime_result_t micros_blk_control_identify_syscall(
    struct micros_blk_device_info *info_out
);

micros_runtime_result_t micros_blk_control_transfer_syscall(
    enum micros_blk_transfer_direction direction,
    uint64_t lba,
    uint32_t sector_count,
    void *buffer
);

micros_runtime_result_t micros_blk_control_flush_syscall(void);

#endif
