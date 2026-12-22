#ifndef MICROS_LIB_FS_ISO9660_H
#define MICROS_LIB_FS_ISO9660_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/userfs.h"

/*
 * Freestanding ECMA-119 / ISO 9660 + Rock Ridge (SUSP NM/PX/SL) read-only
 * filesystem engine (Milestone 24.3, ADR-0273).
 * Uses permanent directory-record byte offsets as stateless node_ids so open
 * handles survive SEF Live Update and RS crash recovery with zero state loss.
 */

enum {
    ISO9660_SECTOR_SIZE = 2048U,
    ISO9660_PVD_SECTOR = 16U,
    ISO9660_PVD_OFFSET = ISO9660_PVD_SECTOR * ISO9660_SECTOR_SIZE,
    ISO9660_ROOT_NODE_ID = ISO9660_PVD_OFFSET + 156U,
};

struct iso9660_io {
    void *ctx;
    bool (*read_bytes)(void *ctx, uint64_t offset, uint8_t *dst, size_t len);
};

struct iso9660_fs {
    bool initialized;
    uint64_t image_bytes;
    uint32_t block_size;
    uint32_t volume_blocks;
    uint32_t root_extent_lba;
    uint32_t root_data_len;
    uint8_t sec_buf[ISO9660_SECTOR_SIZE];
    uint8_t dir_buf[ISO9660_SECTOR_SIZE];
    uint8_t rec_buf[256];
    char name_buf[USERFS_DIRENT_NAME_MAX + 1U];
    char sl_buf[USERFS_PATH_MAX];
    char walk_buf0[USERFS_PATH_MAX];
    char walk_buf1[USERFS_PATH_MAX];
};

bool iso9660_mount(
    struct iso9660_fs *fs,
    const struct iso9660_io *io,
    uint64_t image_bytes
);

void iso9660_handle_request(
    struct iso9660_fs *fs,
    const struct iso9660_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
);

#endif
