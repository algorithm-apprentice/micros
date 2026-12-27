#include "lib/fs/ext2_fs.h"
#include "micros/ext2.h"
#include "micros/ramfs.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "ext2fs_test FAIL at %s:%d: %s\n",                 \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

enum {
    TEST_EXT2_BYTES = 512 * 1024, /* 512 KiB ext2 image */
};

struct mem_disk {
    uint8_t bytes[TEST_EXT2_BYTES];
};

static bool disk_write_block(void *ctx, uint32_t blk, const uint8_t *data, uint32_t bsz)
{
    struct mem_disk *d = (struct mem_disk *)ctx;
    uint64_t off = (uint64_t)blk * (uint64_t)bsz;

    if (off + bsz > sizeof(d->bytes)) {
        return false;
    }
    memcpy(d->bytes + off, data, bsz);
    return true;
}

static bool disk_rd(void *ctx, uint64_t off, uint8_t *dst, size_t len)
{
    const struct mem_disk *d = (const struct mem_disk *)ctx;

    if (off + len > sizeof(d->bytes)) {
        return false;
    }
    memcpy(dst, d->bytes + off, len);
    return true;
}

static bool disk_wr(void *ctx, uint64_t off, const uint8_t *src, size_t len)
{
    struct mem_disk *d = (struct mem_disk *)ctx;

    if (off + len > sizeof(d->bytes)) {
        return false;
    }
    memcpy(d->bytes + off, src, len);
    return true;
}

static bool disk_sync(void *ctx)
{
    (void)ctx;
    return true;
}

static bool test_ext2_fs_full_lifecycle(void)
{
    static struct mem_disk disk;
    static struct ext2_fs_state fs;
    static struct ext2_fs_state fs2;
    static struct userfs_req req;
    static struct userfs_resp resp;
    static const uint8_t uuid[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    struct ext2_super sb;
    struct ext2_fs_io io = { .ctx = &disk, .read_bytes = disk_rd, .write_bytes = disk_wr, .sync_all = disk_sync };
    uint64_t f_ino;

    memset(&disk, 0, sizeof(disk));
    CHECK(ext2_format(sizeof(disk.bytes), 1024U, "e2test", uuid, 1700000000U, disk_write_block, &disk, &sb));
    CHECK(ext2_fs_mount(&fs, &io, sizeof(disk.bytes), false));

    /* MKDIR /sub + CREATE /sub/data.bin + multi-block WRITE (> 12 direct blocks -> single indirect!) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    req.mode = 0755U;
    strcpy(req.path, "/sub");
    ext2_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.open_flags = 0x04U | 0x02U;
    req.mode = 0644U;
    strcpy(req.path, "/sub/data.bin");
    ext2_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    f_ino = resp.node_id;

    /* Write at offset 0 and offset 14*1024 (exercises single-indirect block allocation!) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_ino;
    req.offset = 0U;
    req.length = 11U;
    memcpy(req.data, "EXT2_START\n", 11U);
    ext2_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 11U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_ino;
    req.offset = 14U * 1024U;
    req.length = 10U;
    memcpy(req.data, "EXT2_IND!\n", 10U);
    ext2_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 14U * 1024U + 10U);

    /* Fast symlink + slow symlink + hardlink + rename */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/fast.lnk");
    strcpy(req.path2, "sub/data.bin");
    ext2_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/slow.lnk");
    memset(req.path2, 'a', 80U);
    req.path2[80] = '\0';
    ext2_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_LINK;
    strcpy(req.path, "/sub/data.bin");
    strcpy(req.path2, "/sub/hard.bin");
    ext2_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    /* Remount into fresh fs2 (simulates SEF Live Update / crash restart!) and verify persistence! */
    CHECK(ext2_fs_mount(&fs2, &io, sizeof(disk.bytes), false));

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_ino; /* Same stable ext2 inode number works across remount/LU! */
    req.offset = 14U * 1024U;
    req.length = 16U;
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 10U
          && memcmp(resp.data, "EXT2_IND!\n", 10U) == 0);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READLINK;
    strcpy(req.path, "/slow.lnk");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 80U && resp.data[79] == 'a');

    /* Truncate back to 11 bytes + rename + unlink */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_TRUNCATE;
    req.node_id = f_ino;
    req.offset = 11U;
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 11U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME;
    strcpy(req.path, "/sub/hard.bin");
    strcpy(req.path2, "/moved.bin");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_UNLINK;
    strcpy(req.path, "/sub/data.bin");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    /* Same-parent dir-over-dir RENAME flushes decremented links_count to disk, and cycle RENAME fails */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0755U; strcpy(req.path, "/r1");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0755U; strcpy(req.path, "/r1/child");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME; strcpy(req.path, "/r1"); strcpy(req.path2, "/r1/child/r1");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_INVAL);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RMDIR; strcpy(req.path, "/r1/child");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0755U; strcpy(req.path, "/r2");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    {
        uint32_t root_nlink_before;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_STAT; strcpy(req.path, "/");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        root_nlink_before = resp.nlink;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_RENAME; strcpy(req.path, "/r1"); strcpy(req.path2, "/r2");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK);

        /* Remount fresh to prove decremented root links_count was flushed to disk */
        CHECK(ext2_fs_mount(&fs2, &io, sizeof(disk.bytes), false));
        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_STAT; strcpy(req.path, "/");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.nlink == root_nlink_before - 1U);
    }

    /* Non-root DAC prevents O_TRUNC on root-owned file, and NOFOLLOW+MTIME preserves mode */
    {
        uint32_t orig_mode;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_STAT; strcpy(req.path, "/moved.bin");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.size == 11U);
        orig_mode = resp.mode;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_OPEN; req.uid = 1000U; req.gid = 1000U;
        req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_TRUNC;
        strcpy(req.path, "/moved.bin");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_ERR_ACCESS);

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_STAT; strcpy(req.path, "/moved.bin");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.size == 11U);

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_SETATTR;
        req.flags = USERFS_FLAG_NOFOLLOW | USERFS_SETATTR_MTIME;
        req.mtime_sec = 1700005678;
        strcpy(req.path, "/moved.bin");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.mode == orig_mode);
    }

    /* Partial indirect-block truncate frees indirect entries cleanly with zero block leaks */
    {
        uint32_t free_before = fs2.vol.sb.free_blocks_count;
        uint64_t big_ino;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_OPEN; req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
        req.mode = 0644U; strcpy(req.path, "/ind_trunc.bin");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK);
        big_ino = resp.node_id;

        /* Write blocks 0..15 (12 direct + 4 indirect blocks @ 1024 B) */
        for (uint32_t b = 0U; b < 16U; ++b) {
            memset(&req, 0, sizeof(req));
            req.op = USERFS_OP_WRITE; req.node_id = big_ino;
            req.offset = (uint64_t)b * 1024U; req.length = 1024U;
            memset(req.data, (int)(0x40U + b), 1024U);
            ext2_fs_handle_request(&fs2, &io, &req, &resp);
            CHECK(resp.status == USERFS_OK);
        }
        /* Truncate to 14 blocks (14336 B -> frees 2 indirect data blocks while keeping IND block) */
        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_TRUNCATE; req.node_id = big_ino; req.offset = 14U * 1024U;
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK);
        /* Truncate to 0 and unlink -> exact baseline free_blocks_count restored */
        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_TRUNCATE; req.node_id = big_ino; req.offset = 0U;
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK);
        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_UNLINK; strcpy(req.path, "/ind_trunc.bin");
        ext2_fs_handle_request(&fs2, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK && fs2.vol.sb.free_blocks_count == free_before);
    }

    /* High-offset write rejected with ERANGE instead of wrapping 32-bit block index */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE; req.node_id = f_ino;
    req.offset = UINT64_C(0x10000000000); req.length = 4U;
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_RANGE);

    /* Symlink traversal enforces X_OK on 0700 dir, while root chown inside 0700 dir succeeds */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0700U; strcpy(req.path, "/priv");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN; req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    req.mode = 0644U; strcpy(req.path, "/priv/secret.txt");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK; strcpy(req.path, "/pub_link"); strcpy(req.path2, "/priv/secret.txt");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT; req.uid = 1000U; req.gid = 1000U; strcpy(req.path, "/pub_link");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN; req.uid = 1000U; req.gid = 1000U;
    req.open_flags = USERFS_OPEN_READ; strcpy(req.path, "/pub_link");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR; req.flags = USERFS_SETATTR_UID | USERFS_SETATTR_GID;
    req.uid = 1000U; req.gid = 1000U; strcpy(req.path, "/priv/secret.txt");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.uid == 1000U && resp.gid == 1000U);

    /* Read-only mount rejects writes with EROFS */
    CHECK(ext2_fs_mount(&fs2, &io, sizeof(disk.bytes), true));
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/ro_fail");
    ext2_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ROFS);
    return true;
}

int main(void)
{
    if (!test_ext2_fs_full_lifecycle()) {
        return 1;
    }
    printf("ext2fs_test: PASS\n");
    return 0;
}
