#ifndef MICROS_LIB_FS_VFAT_FS_H
#define MICROS_LIB_FS_VFAT_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fat32.h"
#include "micros/userfs.h"

/*
 * Independent freestanding pure user-space Microsoft FAT32 + VFAT LFN
 * read-write filesystem engine (Milestone 27.1, ADR-0277) over generic byte
 * I/O callbacks. Uses stable on-disk node_ids (bit 47 == 0: directory first
 * cluster; bit 47 == 1: (dir_cluster << 19) | (entry_index & 0x7ffff)) so
 * live mounts and open file descriptors survive SEF Live Update and RS crash
 * reincarnation with zero in-memory state transfer.
 */

enum {
    VFAT_FS_DIR_MAX_CLUSTERS = 1024U,
    VFAT_FS_NAME_MAX = 255U,
};

struct vfat_fs_io {
    void *ctx;
    bool (*read_bytes)(void *ctx, uint64_t offset, uint8_t *dst, size_t len);
    bool (*write_bytes)(void *ctx, uint64_t offset, const uint8_t *src, size_t len);
    bool (*sync_all)(void *ctx);
};

struct vfat_fs_state {
    bool initialized;
    bool readonly;
    uint64_t image_bytes;
    uint32_t free_clusters;
    uint32_t next_free_cluster;
    struct fat32_bpb bpb;
    uint8_t sec0[FAT32_SECTOR_SIZE];
    uint8_t sec1[FAT32_SECTOR_SIZE];
    uint8_t fat_sec[FAT32_SECTOR_SIZE];
    uint8_t lfn_entries[FAT32_MAX_LFN_ENTRIES + 1U][FAT32_DIRENT_SIZE];
    char scan_name[VFAT_FS_NAME_MAX + 1U];
    char lfn_accum[264];
};

bool vfat_fs_mount(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint64_t image_bytes,
    bool readonly
);

uint64_t vfat_fs_root_node_id(const struct vfat_fs_state *fs);

void vfat_fs_handle_request(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
);

bool vfat_fs_set_readonly(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    bool readonly
);

bool vfat_fs_unmount(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io
);

#endif
