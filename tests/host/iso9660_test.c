#include "lib/fs/iso9660.h"
#include "micros/ramfs.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "iso9660_test FAIL at %s:%d: %s\n",                \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct mem_iso {
    uint8_t img[24 * ISO9660_SECTOR_SIZE];
};

static bool mem_iso_read(void *ctx, uint64_t offset, uint8_t *dst, size_t len)
{
    const struct mem_iso *m = (const struct mem_iso *)ctx;

    if (offset + len > sizeof(m->img)) {
        return false;
    }
    memcpy(dst, m->img + offset, len);
    return true;
}

static void w16_both(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xffU);
}

static void w32_both(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
    p[4] = p[3];
    p[5] = p[2];
    p[6] = p[1];
    p[7] = p[0];
}

static size_t emit_iso_rec(
    uint8_t *dst,
    uint32_t lba,
    uint32_t size,
    uint8_t flags,
    const uint8_t *id,
    uint8_t id_len,
    const uint8_t *su,
    size_t su_len
)
{
    size_t base = 33U + (size_t)id_len + (((id_len & 1U) == 0U) ? 1U : 0U);
    size_t total = base + su_len;

    if ((total & 1U) != 0U) {
        ++total;
    }
    memset(dst, 0, total);
    dst[0] = (uint8_t)total;
    w32_both(dst + 2U, lba);
    w32_both(dst + 10U, size);
    dst[25] = flags;
    w16_both(dst + 28U, 1U);
    dst[32] = id_len;
    memcpy(dst + 33U, id, id_len);
    if (su != NULL && su_len > 0U) {
        memcpy(dst + base, su, su_len);
    }
    return total;
}

static void build_test_iso(struct mem_iso *m)
{
    uint8_t *pvd = m->img + ISO9660_PVD_OFFSET;
    uint8_t *root_sec = m->img + 18U * ISO9660_SECTOR_SIZE;
    uint8_t *sub_sec = m->img + 19U * ISO9660_SECTOR_SIZE;
    uint8_t *file1_sec = m->img + 20U * ISO9660_SECTOR_SIZE;
    uint8_t *file2_sec = m->img + 21U * ISO9660_SECTOR_SIZE;
    static const char k_hello[] = "Hello from ECMA-119 ISO 9660!\n";
    static const char k_deep[] = "Rock Ridge Long File Content 42\n";
    uint8_t dot = 0U, dotdot = 1U;
    size_t off = 0U;

    memset(m, 0, sizeof(*m));
    /* Primary Volume Descriptor at sector 16 */
    pvd[0] = 1U;
    memcpy(pvd + 1U, "CD001", 5U);
    pvd[6] = 1U;
    w32_both(pvd + 80U, 24U);
    w16_both(pvd + 128U, ISO9660_SECTOR_SIZE);
    /* Root directory record at offset 156 (34 bytes) */
    (void)emit_iso_rec(pvd + 156U, 18U, ISO9660_SECTOR_SIZE, 0x02U, &dot, 1U, NULL, 0U);
    /* Volume Descriptor Set Terminator at sector 17 */
    m->img[17U * ISO9660_SECTOR_SIZE] = 255U;
    memcpy(m->img + 17U * ISO9660_SECTOR_SIZE + 1U, "CD001", 5U);
    m->img[17U * ISO9660_SECTOR_SIZE + 6U] = 1U;

    /* File payloads */
    memcpy(file1_sec, k_hello, sizeof(k_hello) - 1U);
    memcpy(file2_sec, k_deep, sizeof(k_deep) - 1U);

    /* Root dir (sector 18): ".", "..", "README.TXT;1", "SUBDIR", and Rock Ridge symlink "LINK" -> "readme.txt" */
    off += emit_iso_rec(root_sec + off, 18U, ISO9660_SECTOR_SIZE, 0x02U, &dot, 1U, NULL, 0U);
    off += emit_iso_rec(root_sec + off, 18U, ISO9660_SECTOR_SIZE, 0x02U, &dotdot, 1U, NULL, 0U);
    off += emit_iso_rec(root_sec + off, 20U, (uint32_t)(sizeof(k_hello) - 1U), 0x00U,
                        (const uint8_t *)"README.TXT;1", 12U, NULL, 0U);
    off += emit_iso_rec(root_sec + off, 19U, ISO9660_SECTOR_SIZE, 0x02U,
                        (const uint8_t *)"SUBDIR", 6U, NULL, 0U);
    /* Rock Ridge symlink entry: NM="latest.lnk" + PX(0120777) + SL("readme.txt") */
    {
        uint8_t su[96];
        size_t sl = 0U;

        su[sl++] = 'N'; su[sl++] = 'M'; su[sl++] = 15U; su[sl++] = 1U; su[sl++] = 0U;
        memcpy(su + sl, "latest.lnk", 10U); sl += 10U;

        su[sl++] = 'P'; su[sl++] = 'X'; su[sl++] = 36U; su[sl++] = 1U;
        w32_both(su + sl, RAMFS_MODE_SYMLINK | UINT32_C(0777)); sl += 8U;
        w32_both(su + sl, 1U); sl += 8U;
        w32_both(su + sl, 0U); sl += 8U;
        w32_both(su + sl, 0U); sl += 8U;

        su[sl++] = 'S'; su[sl++] = 'L'; su[sl++] = 17U; su[sl++] = 1U; su[sl++] = 0U;
        su[sl++] = 0U; su[sl++] = 10U;
        memcpy(su + sl, "readme.txt", 10U); sl += 10U;

        off += emit_iso_rec(root_sec + off, 0U, 0U, 0x00U,
                            (const uint8_t *)"LATEST.LNK;1", 12U, su, sl);
    }
    /* Rock Ridge directory symlink: NM="sublnk" + PX(0120777) + SL("subdir") */
    {
        uint8_t su[96];
        size_t sl = 0U;

        su[sl++] = 'N'; su[sl++] = 'M'; su[sl++] = 11U; su[sl++] = 1U; su[sl++] = 0U;
        memcpy(su + sl, "sublnk", 6U); sl += 6U;
        su[sl++] = 'P'; su[sl++] = 'X'; su[sl++] = 36U; su[sl++] = 1U;
        w32_both(su + sl, RAMFS_MODE_SYMLINK | UINT32_C(0777)); sl += 8U;
        w32_both(su + sl, 1U); sl += 8U; w32_both(su + sl, 0U); sl += 8U; w32_both(su + sl, 0U); sl += 8U;
        su[sl++] = 'S'; su[sl++] = 'L'; su[sl++] = 13U; su[sl++] = 1U; su[sl++] = 0U;
        su[sl++] = 0U; su[sl++] = 6U;
        memcpy(su + sl, "subdir", 6U); sl += 6U;
        off += emit_iso_rec(root_sec + off, 0U, 0U, 0x00U,
                            (const uint8_t *)"SUBLNK;1", 8U, su, sl);
    }
    /* Self-looping symlink: NM="loop.lnk" + PX(0120777) + SL("loop.lnk") */
    {
        uint8_t su[96];
        size_t sl = 0U;

        su[sl++] = 'N'; su[sl++] = 'M'; su[sl++] = 13U; su[sl++] = 1U; su[sl++] = 0U;
        memcpy(su + sl, "loop.lnk", 8U); sl += 8U;
        su[sl++] = 'P'; su[sl++] = 'X'; su[sl++] = 36U; su[sl++] = 1U;
        w32_both(su + sl, RAMFS_MODE_SYMLINK | UINT32_C(0777)); sl += 8U;
        w32_both(su + sl, 1U); sl += 8U; w32_both(su + sl, 0U); sl += 8U; w32_both(su + sl, 0U); sl += 8U;
        su[sl++] = 'S'; su[sl++] = 'L'; su[sl++] = 15U; su[sl++] = 1U; su[sl++] = 0U;
        su[sl++] = 0U; su[sl++] = 8U;
        memcpy(su + sl, "loop.lnk", 8U); sl += 8U;
        off += emit_iso_rec(root_sec + off, 0U, 0U, 0x00U,
                            (const uint8_t *)"LOOP.LNK;1", 10U, su, sl);
    }

    /* Subdir (sector 19): ".", "..", and Rock Ridge long mixed-case file "LongRockRidgeName.txt" */
    off = 0U;
    off += emit_iso_rec(sub_sec + off, 19U, ISO9660_SECTOR_SIZE, 0x02U, &dot, 1U, NULL, 0U);
    off += emit_iso_rec(sub_sec + off, 18U, ISO9660_SECTOR_SIZE, 0x02U, &dotdot, 1U, NULL, 0U);
    {
        uint8_t su[64];
        size_t sl = 0U;
        static const char k_rr[] = "LongRockRidgeName.txt";

        su[sl++] = 'N'; su[sl++] = 'M'; su[sl++] = (uint8_t)(5U + sizeof(k_rr) - 1U); su[sl++] = 1U; su[sl++] = 0U;
        memcpy(su + sl, k_rr, sizeof(k_rr) - 1U); sl += sizeof(k_rr) - 1U;

        su[sl++] = 'P'; su[sl++] = 'X'; su[sl++] = 36U; su[sl++] = 1U;
        w32_both(su + sl, RAMFS_MODE_REGULAR | UINT32_C(0444)); sl += 8U;
        w32_both(su + sl, 1U); sl += 8U;
        w32_both(su + sl, 1000U); sl += 8U;
        w32_both(su + sl, 1000U); sl += 8U;

        off += emit_iso_rec(sub_sec + off, 21U, (uint32_t)(sizeof(k_deep) - 1U), 0x00U,
                            (const uint8_t *)"LONGROCK.TXT;1", 14U, su, sl);
    }
}

static bool test_iso9660_core(void)
{
    static struct mem_iso image;
    static struct iso9660_fs fs;
    static struct userfs_req req;
    static struct userfs_resp resp;
    struct iso9660_io io = { .ctx = &image, .read_bytes = mem_iso_read };

    /* Corrupt image rejected cleanly */
    memset(&image, 0, sizeof(image));
    CHECK(!iso9660_mount(&fs, &io, sizeof(image.img)));

    /* Valid ECMA-119 + Rock Ridge image mounts cleanly */
    build_test_iso(&image);
    CHECK(iso9660_mount(&fs, &io, sizeof(image.img)));

    /* STAT & OPEN & READ standard ISO file "/readme.txt" */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/readme.txt");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 30U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = resp.node_id;
    req.length = 64U;
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 30U
          && memcmp(resp.data, "Hello from ECMA-119 ISO 9660!\n", 30U) == 0);

    /* Rock Ridge long mixed-case file in nested directory */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/subdir/LongRockRidgeName.txt");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.uid == 1000U && resp.gid == 1000U);
    {
        uint64_t nid = resp.node_id;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_READ;
        req.node_id = nid;
        req.length = 64U;
        iso9660_handle_request(&fs, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.length == 32U
              && memcmp(resp.data, "Rock Ridge Long File Content 42\n", 32U) == 0);
    }

    /* Rock Ridge symlink READLINK, STAT (nofollow vs follow), OPEN+READ, intermediate symlink, and ELOOP */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READLINK;
    strcpy(req.path, "/latest.lnk");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 10U
          && memcmp(resp.data, "readme.txt", 10U) == 0);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    req.flags = USERFS_FLAG_NOFOLLOW;
    strcpy(req.path, "/latest.lnk");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK
          && (resp.mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_SYMLINK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/latest.lnk");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK
          && (resp.mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_REGULAR
          && resp.size == 30U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.open_flags = USERFS_OPEN_READ;
    strcpy(req.path, "/latest.lnk");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK
          && (resp.mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_REGULAR
          && resp.size == 30U);
    {
        uint64_t lnk_target_nid = resp.node_id;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_READ;
        req.node_id = lnk_target_nid;
        req.length = 64U;
        iso9660_handle_request(&fs, &io, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.length == 30U
              && memcmp(resp.data, "Hello from ECMA-119 ISO 9660!\n", 30U) == 0);
    }

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.open_flags = USERFS_OPEN_READ;
    req.flags = USERFS_FLAG_NOFOLLOW;
    strcpy(req.path, "/latest.lnk");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_LOOP);

    /* Intermediate directory symlink */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.open_flags = USERFS_OPEN_READ;
    strcpy(req.path, "/sublnk/LongRockRidgeName.txt");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 32U);

    /* Symlink cycle returns USERFS_ERR_LOOP */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/loop.lnk");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_LOOP);

    /* GETDENTS on root directory returns 7 entries (including sublnk + loop.lnk) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_GETDENTS;
    req.node_id = ISO9660_ROOT_NODE_ID;
    req.length = USERFS_DATA_MAX;
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 7U * sizeof(struct userfs_dirent));

    /* Mutating ops return EROFS */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/nope");
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ROFS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STATVFS;
    iso9660_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.f_bsize == 2048U && resp.f_blocks == 24U
          && resp.f_namemax == USERFS_DIRENT_NAME_MAX - 1U);
    return true;
}

int main(void)
{
    if (!test_iso9660_core()) {
        return 1;
    }
    printf("iso9660_test: PASS\n");
    return 0;
}
