#ifndef MICROS_SERVERS_VFS_VFS_VIRTIO_PERIPH_H
#define MICROS_SERVERS_VFS_VFS_VIRTIO_PERIPH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/platform_control.h"

void vfs_periph_probe_early(void);

void vfs_periph_set_primary_blk_present(bool present);

void vfs_periph_overlay_platform_snapshot(struct micros_platform_snapshot *snap);

bool vfs_periph_read_hw_entropy(uint8_t *buf, size_t len);

bool vfs_periph_rng_driver_feed(
    micros_endpoint_t driver_ep,
    const uint8_t *buf,
    size_t len
);

uint32_t vfs_periph_rng_driver_need(micros_endpoint_t driver_ep);

void vfs_periph_rng_driver_detach(micros_endpoint_t driver_ep);

bool vfs_periph_p9_info(
    uint32_t device_index,
    struct micros_p9_device_info *out
);

bool vfs_periph_p9_transact(
    uint32_t device_index,
    const uint8_t *tx,
    uint32_t tx_len,
    uint8_t *rx,
    uint32_t rx_cap,
    uint32_t *rx_len_out
);

bool vfs_periph_blk_info(
    uint32_t device_index,
    struct micros_platform_blk_info *out
);

bool vfs_periph_blk_transfer(
    uint32_t device_index,
    uint32_t direction,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *buf
);

bool vfs_periph_blk_flush(uint32_t device_index);

#endif
