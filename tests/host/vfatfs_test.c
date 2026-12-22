#include "lib/fs/vfat_fs.h"
#include "micros/fat32.h"
#include "micros/ramfs.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "vfatfs_test FAIL at %s:%d: %s\n",                 \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

enum {
    TEST_VFAT_SECTORS = 1024U, /* 512 KiB FAT32 volume */
    TEST_VFAT_BYTES = TEST_VFAT_SECTORS * FAT32_SECTOR_SIZE,
};

struct mem_vfat_disk {
    uint8_t bytes[TEST_VFAT_BYTES];
    uint32_t syncs;
    int fail_write_after; /* >0: fail write_bytes once countdown reaches 1; 0 = disabled */
};

static bool vdisk_write_sec(void *ctx, uint64_t lba, const uint8_t sec[FAT32_SECTOR_SIZE])
{
    struct mem_vfat_disk *d = (struct mem_vfat_disk *)ctx;
    uint64_t off = lba * FAT32_SECTOR_SIZE;

    if (off + FAT32_SECTOR_SIZE > sizeof(d->bytes)) {
        return false;
    }
    memcpy(d->bytes + off, sec, FAT32_SECTOR_SIZE);
    return true;
}

static bool vdisk_rd(void *ctx, uint64_t off, uint8_t *dst, size_t len)
{
    const struct mem_vfat_disk *d = (const struct mem_vfat_disk *)ctx;

    if (off + len > sizeof(d->bytes)) {
        return false;
    }
    memcpy(dst, d->bytes + off, len);
    return true;
}

static bool vdisk_wr(void *ctx, uint64_t off, const uint8_t *src, size_t len)
{
    struct mem_vfat_disk *d = (struct mem_vfat_disk *)ctx;

    if (d->fail_write_after > 0) {
        if (d->fail_write_after == 1) {
            return false;
        }
        --d->fail_write_after;
    }
    if (off + len > sizeof(d->bytes)) {
        return false;
    }
    memcpy(d->bytes + off, src, len);
    return true;
}

static bool vdisk_sync(void *ctx)
{
    struct mem_vfat_disk *d = (struct mem_vfat_disk *)ctx;

    ++d->syncs;
    return true;
}

static bool test_vfat_fs_full_lifecycle(void)
{
    static struct mem_vfat_disk disk;
    static struct vfat_fs_state fs;
    static struct vfat_fs_state fs2;
    static struct userfs_req req;
    static struct userfs_resp resp;
    struct fat32_bpb bpb;
    struct vfat_fs_io io = {
        .ctx = &disk, .read_bytes = vdisk_rd, .write_bytes = vdisk_wr, .sync_all = vdisk_sync
    };
    uint64_t root_nid;
    uint64_t f_nid;
    uint64_t dir_nid;

    memset(&disk, 0, sizeof(disk));
    CHECK(fat32_format(TEST_VFAT_SECTORS, 1U, "VFATTEST", 0x20262701U, vdisk_write_sec, &disk, &bpb));
    CHECK(vfat_fs_mount(&fs, &io, sizeof(disk.bytes), false));
    root_nid = vfat_fs_root_node_id(&fs);
    CHECK(root_nid == (uint64_t)bpb.root_cluster);

    /* 1. STAT root + STATVFS */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    CHECK((resp.mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_DIRECTORY);
    CHECK(resp.node_id == root_nid);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STATVFS;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.f_bsize == 512U && resp.f_blocks > 500U && resp.f_bfree > 500U);

    /* 2. MKDIR with VFAT LFN */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/Long_Directory_Name");
    req.mode = 0755;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    dir_nid = resp.node_id;
    CHECK(dir_nid >= 2U && (dir_nid & (UINT64_C(1) << 47)) == 0U);

    /* Duplicate MKDIR (case-insensitive) -> EEXIST */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/long_directory_name");
    req.mode = 0755;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_EXIST);

    /* 3. CREATE + WRITE multi-cluster file (> 512B) + READ back */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/Long_Directory_Name/Hello_VFAT_World.txt");
    req.open_flags = USERFS_OPEN_READ | USERFS_OPEN_WRITE | USERFS_OPEN_CREATE | USERFS_OPEN_EXCLUSIVE;
    req.mode = 0644;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    CHECK((resp.flags & USERFS_FLAG_CREATED) != 0U);
    f_nid = resp.node_id;
    CHECK((f_nid & (UINT64_C(1) << 47)) != 0U);

    /* Multi-cluster payload (1500 bytes across 3 x 512B clusters) */
    uint8_t payload[1500];
    for (size_t i = 0U; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)('A' + (i % 26U));
    }
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = (uint32_t)sizeof(payload);
    memcpy(req.data, payload, sizeof(payload));
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == sizeof(payload) && resp.size == sizeof(payload));

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 2000U;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == sizeof(payload));
    CHECK(memcmp(resp.data, payload, sizeof(payload)) == 0);

    /* Case-insensitive STAT & stable node_id across fresh remount (simulated SEF LU / RS crash!) */
    CHECK(vfat_fs_mount(&fs2, &io, sizeof(disk.bytes), false));
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_FSTAT;
    req.node_id = f_nid;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == sizeof(payload));

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_nid;
    req.offset = 500U;
    req.length = 100U;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 100U);
    CHECK(memcmp(resp.data, payload + 500U, 100U) == 0);

    /* 4. TRUNCATE shrink & grow */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_TRUNCATE;
    req.node_id = f_nid;
    req.offset = 300U;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 300U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_TRUNCATE;
    req.node_id = f_nid;
    req.offset = 700U;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 700U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_nid;
    req.offset = 290U;
    req.length = 40U;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 40U);
    CHECK(memcmp(resp.data, payload + 290U, 10U) == 0);
    for (size_t k = 10U; k < 40U; ++k) {
        CHECK(resp.data[k] == 0U);
    }

    /* 5. SETATTR mode (RO bit toggle) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR;
    req.node_id = f_nid;
    req.flags = USERFS_SETATTR_MODE;
    req.mode = 0444;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && (resp.mode & 0777U) == 0444U);

    req.mode = 0644;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && (resp.mode & 0777U) == 0644U);

    /* 6. Cross-directory RENAME + GETDENTS LFN verification */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME;
    strcpy(req.path, "/Long_Directory_Name/Hello_VFAT_World.txt");
    strcpy(req.path2, "/Moved_Long_File.txt");
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    /* RMDIR now empty subdir -> OK */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RMDIR;
    strcpy(req.path, "/Long_Directory_Name");
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    /* GETDENTS on root sees ".", "..", "Moved_Long_File.txt" */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_GETDENTS;
    req.node_id = root_nid;
    req.offset = 0U;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 3U * sizeof(struct userfs_dirent));
    {
        struct userfs_dirent de;

        memcpy(&de, resp.data + 2U * sizeof(de), sizeof(de));
        CHECK(strcmp(de.name, "Moved_Long_File.txt") == 0);
    }

    /* 7. SYMLINK/LINK unsupported -> ENOSYS; FSYNC calls sync_all */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/lnk");
    strcpy(req.path2, "/Moved_Long_File.txt");
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_NOSYS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_FSYNC;
    req.node_id = root_nid;
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && disk.syncs == 1U);

    /* 8. UNLINK + Read-only mount rejects writes with EROFS */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_UNLINK;
    strcpy(req.path, "/Moved_Long_File.txt");
    vfat_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    CHECK(vfat_fs_mount(&fs, &io, sizeof(disk.bytes), true));
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/ro_nope");
    req.mode = 0755;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ROFS);

    /* 9. Corrupt BPB rejected cleanly */
    disk.bytes[510] = 0U;
    CHECK(!vfat_fs_mount(&fs, &io, sizeof(disk.bytes), true));
    return true;
}

static bool test_vfat_fs_review_regressions(void)
{
    static struct mem_vfat_disk disk;
    static struct vfat_fs_state fs;
    static struct userfs_req req;
    static struct userfs_resp resp;
    struct fat32_bpb bpb;
    struct vfat_fs_io io = {
        .ctx = &disk, .read_bytes = vdisk_rd, .write_bytes = vdisk_wr, .sync_all = vdisk_sync
    };
    uint64_t root_nid;
    uint64_t sub_nid;
    uint64_t file_nid;
    uint64_t free_before;

    memset(&disk, 0, sizeof(disk));
    CHECK(fat32_format(TEST_VFAT_SECTORS, 1U, "VFATREG", 0x20262702U, vdisk_write_sec, &disk, &bpb));
    CHECK(vfat_fs_mount(&fs, &io, sizeof(disk.bytes), false));
    root_nid = vfat_fs_root_node_id(&fs);

    /* Create /SubDir/Nested and /SubDir/Long_Alias_File.txt */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/SubDir");
    req.mode = 0755;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    sub_nid = resp.node_id;

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/SubDir/Nested");
    req.mode = 0755;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    req.open_flags = USERFS_OPEN_READ | USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    req.mode = 0644;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    file_nid = resp.node_id;

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = file_nid;
    req.offset = 0U;
    req.length = 16U;
    memcpy(req.data, "VFAT-ALIAS-DATA!", 16U);
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 16U);

    /* Regression #1: Non-root DAC enforcement on mutations & O_TRUNC & SETATTR */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.uid = 1000U;
    req.gid = 1000U;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_TRUNC;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    /* Verify file was NOT truncated by rejected non-root open(O_TRUNC) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    req.uid = 1000U;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 16U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.uid = 1000U;
    strcpy(req.path, "/nonroot_new.txt");
    req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    req.uid = 1000U;
    strcpy(req.path, "/nonroot_dir");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_UNLINK;
    req.uid = 1000U;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME;
    req.uid = 1000U;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    strcpy(req.path2, "/SubDir/stolen.txt");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_TRUNCATE;
    req.uid = 1000U;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    req.offset = 0U;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR;
    req.uid = 1000U;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    req.flags = USERFS_SETATTR_MODE;
    req.mode = 0444;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_PERM);

    /* Root-gated CHOWN (VFS passes target uid in req.uid with USERFS_SETATTR_UID) succeeds */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR;
    req.uid = 1000U;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    req.flags = USERFS_SETATTR_UID;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    /* Regression #6: '.' and '..' after regular file -> ENOTDIR; /SubDir/Nested/.. -> sub_nid (not root!) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt/.");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_NOTDIR);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt/..");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_NOTDIR);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/SubDir/Nested/..");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.node_id == sub_nid && resp.node_id != root_nid);

    /* Regression #3: Rename LFN file to its own 8.3 short alias preserves cluster chain & data! */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME;
    strcpy(req.path, "/SubDir/Long_Alias_File.txt");
    strcpy(req.path2, "/SubDir/LONG_A~1.TXT");
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/SubDir/LONG_A~1.TXT");
    req.open_flags = USERFS_OPEN_READ;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 16U);
    file_nid = resp.node_id;

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = file_nid;
    req.offset = 0U;
    req.length = 32U;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 16U);
    CHECK(memcmp(resp.data, "VFAT-ALIAS-DATA!", 16U) == 0);

    /* Regression #7: Write I/O error after cluster allocation rolls back newly allocated clusters */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STATVFS;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    free_before = resp.f_bfree;

    /* Fail write during data-sector write (after FAT update + cluster zeroing) */
    disk.fail_write_after = 6;
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = file_nid;
    req.offset = 1024U;
    req.length = 16U;
    memcpy(req.data, "SHOULD-ROLLBACK!", 16U);
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    disk.fail_write_after = 0;
    CHECK(resp.status == USERFS_ERR_IO);

    /* Verify free cluster count restored (no leaked cluster) and file size unchanged */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STATVFS;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.f_bfree == free_before);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_FSTAT;
    req.node_id = file_nid;
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 16U);

    /* Regression #10: Reject forged dir node_id (high bits / unallocated cluster) and FAT cycle */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_FSTAT;
    req.node_id = root_nid | (UINT64_C(1) << 40);
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_NOENT);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_GETDENTS;
    req.node_id = root_nid | (UINT64_C(1) << 40);
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_NOENT);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_GETDENTS;
    req.node_id = 500U; /* unallocated valid cluster */
    vfat_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_NOENT);

    /* Corrupt /SubDir's FAT entry into a 2-cluster cycle and verify GETDENTS returns USERFS_ERR_IO */
    {
        uint32_t dc = (uint32_t)sub_nid;
        uint32_t dc2 = dc + 10U;
        uint64_t fat_off1 = (uint64_t)bpb.reserved_sectors * FAT32_SECTOR_SIZE + (uint64_t)dc * 4U;
        uint64_t fat_off2 = (uint64_t)bpb.reserved_sectors * FAT32_SECTOR_SIZE + (uint64_t)dc2 * 4U;
        uint64_t dir_off1 = fat32_cluster_to_lba(&bpb, dc) * FAT32_SECTOR_SIZE;
        uint64_t dir_off2 = fat32_cluster_to_lba(&bpb, dc2) * FAT32_SECTOR_SIZE;

        disk.bytes[fat_off1 + 0U] = (uint8_t)(dc2 & 0xffU);
        disk.bytes[fat_off1 + 1U] = (uint8_t)((dc2 >> 8) & 0xffU);
        disk.bytes[fat_off1 + 2U] = (uint8_t)((dc2 >> 16) & 0xffU);
        disk.bytes[fat_off1 + 3U] = (uint8_t)((dc2 >> 24) & 0x0fU);
        disk.bytes[fat_off2 + 0U] = (uint8_t)(dc & 0xffU);
        disk.bytes[fat_off2 + 1U] = (uint8_t)((dc >> 8) & 0xffU);
        disk.bytes[fat_off2 + 2U] = (uint8_t)((dc >> 16) & 0xffU);
        disk.bytes[fat_off2 + 3U] = (uint8_t)((dc >> 24) & 0x0fU);
        /* Mark all unused slots as deleted (0xe5) so scan walks through the FAT cycle */
        for (uint32_t s = 0U; s < bpb.cluster_bytes; s += FAT32_DIRENT_SIZE) {
            if (disk.bytes[dir_off1 + s] == 0x00U) {
                disk.bytes[dir_off1 + s] = 0xe5U;
            }
            disk.bytes[dir_off2 + s] = 0xe5U;
        }
        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_GETDENTS;
        req.node_id = sub_nid;
        req.offset = 100000U; /* beyond any acyclic dir size -> must hit !reached_end -> EIO */
        vfat_fs_handle_request(&fs, &io, &req, &resp);
        CHECK(resp.status == USERFS_ERR_IO);
    }
    return true;
}

int main(void)
{
    if (!test_vfat_fs_full_lifecycle()) {
        return 1;
    }
    if (!test_vfat_fs_review_regressions()) {
        return 1;
    }
    printf("vfatfs_test: PASS\n");
    return 0;
}
