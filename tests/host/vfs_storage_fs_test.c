#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "micros/blk_crypt.h"
#include "micros/blk_part.h"
#include "micros/ext2.h"
#include "micros/fat32.h"
#include "micros/platform_control.h"
#include "micros/vfs.h"
#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_internal.h"
#include "tests/host/vfs_core_test_fixture.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4U, (uint32_t)(v >> 32));
}

struct raw_slice {
    uint8_t *base;
    size_t len;
};

static bool slice_write_sec(void *ctx, uint64_t lba, const uint8_t sec[512])
{
    struct raw_slice *s = ctx;

    if ((lba + 1U) * 512U > s->len) {
        return false;
    }
    memcpy(s->base + lba * 512U, sec, 512U);
    return true;
}

static bool slice_write_blk(void *ctx, uint32_t blk, const uint8_t *data, uint32_t bs)
{
    struct raw_slice *s = ctx;
    size_t off = (size_t)blk * (size_t)bs;

    if (off + bs > s->len) {
        return false;
    }
    memcpy(s->base + off, data, bs);
    return true;
}

/* Mock secondary VirtIO-Blk disks */
enum {
    DISK_SECTORS = 3072, /* 1.5 MiB each */
    PART1_START = 64,
    PART1_SECS = 1024,   /* 512 KiB FAT32 */
    PART2_START = 1088,
    PART2_SECS = 1536,   /* 768 KiB ext2 */
};

struct storage_harness {
    struct vfs_core_test_context vfs;
    struct micros_vfs_io io;
    uint8_t disk0[DISK_SECTORS * 512]; /* GPT: vdb1=FAT32, vdb2=ext2 */
    uint8_t disk1[DISK_SECTORS * 512]; /* MBR: vdc1=FAT32, vdc2=ext2 */
    uint32_t flushes[2];
};

static struct storage_harness *g_sh = NULL;

static bool sh_blk_info(void *ctx, uint32_t idx, struct micros_platform_blk_info *out)
{
    (void)ctx;
    if (idx >= 2U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->version = MICROS_PLATFORM_BLK_INFO_VERSION;
    out->device_index = idx;
    out->slot_index = 6U - idx;
    out->irq_source = 7U - idx;
    out->flags = MICROS_PLATFORM_BLK_FLAG_FLUSH | MICROS_PLATFORM_BLK_FLAG_PRIMARY_PRESENT;
    out->sector_size = 512U;
    out->max_transfer_sectors = 8U;
    out->mmio_base = UINT64_C(0x10007000) - (uint64_t)idx * UINT64_C(0x1000);
    out->capacity_sectors = DISK_SECTORS;
    return true;
}

static bool sh_blk_transfer(
    void *ctx, uint32_t idx, uint32_t dir, uint64_t lba, uint32_t cnt, uint8_t *buf
)
{
    (void)ctx;
    if (idx >= 2U || lba + cnt > DISK_SECTORS) {
        return false;
    }
    uint8_t *img = idx == 0U ? g_sh->disk0 : g_sh->disk1;
    if (dir == MICROS_BLK_TRANSFER_READ) {
        memcpy(buf, img + lba * 512U, (size_t)cnt * 512U);
        return true;
    }
    if (dir == MICROS_BLK_TRANSFER_WRITE) {
        memcpy(img + lba * 512U, buf, (size_t)cnt * 512U);
        return true;
    }
    return false;
}

static bool sh_blk_flush(void *ctx, uint32_t idx)
{
    (void)ctx;
    if (idx >= 2U) {
        return false;
    }
    ++g_sh->flushes[idx];
    return true;
}

static void build_gpt_disk(uint8_t *raw)
{
    memset(raw, 0, DISK_SECTORS * 512U);
    raw[446U + 4U] = 0xeeU;
    put32(raw + 446U + 8U, 1U);
    put32(raw + 446U + 12U, DISK_SECTORS - 1U);
    raw[510U] = 0x55U;
    raw[511U] = 0xaaU;

    uint8_t *ents = raw + 2U * 512U;
    ents[0] = 0xebU; ents[1] = 0xd0U;
    put64(ents + 32U, PART1_START);
    put64(ents + 40U, PART1_START + PART1_SECS - 1U);
    ents[128U] = 0xafU; ents[129U] = 0x3dU;
    put64(ents + 128U + 32U, PART2_START);
    put64(ents + 128U + 40U, PART2_START + PART2_SECS - 1U);

    uint32_t ecrc = micros_blk_crc32(ents, 128U * 128U);
    uint8_t *hdr = raw + 512U;
    memcpy(hdr, "EFI PART", 8U);
    put32(hdr + 8U, UINT32_C(0x00010000));
    put32(hdr + 12U, 92U);
    put64(hdr + 24U, 1U);
    put64(hdr + 32U, DISK_SECTORS - 1U);
    put64(hdr + 40U, 34U);
    put64(hdr + 48U, DISK_SECTORS - 34U);
    put64(hdr + 72U, 2U);
    put32(hdr + 80U, 128U);
    put32(hdr + 84U, 128U);
    put32(hdr + 88U, ecrc);
    put32(hdr + 16U, micros_blk_crc32(hdr, 92U));
}

static void build_mbr_disk(uint8_t *raw)
{
    memset(raw, 0, DISK_SECTORS * 512U);
    raw[446U + 0U] = 0x80U;
    raw[446U + 4U] = 0x0cU;
    put32(raw + 446U + 8U, PART1_START);
    put32(raw + 446U + 12U, PART1_SECS);
    raw[446U + 16U + 4U] = 0x83U;
    put32(raw + 446U + 16U + 8U, PART2_START);
    put32(raw + 446U + 16U + 12U, PART2_SECS);
    raw[510U] = 0x55U;
    raw[511U] = 0xaaU;
}

static bool vfs_call(
    struct storage_harness *h,
    const struct micros_vfs_request *req,
    struct micros_vfs_result_action *act
)
{
    struct micros_vfs_result_action tmp;
    enum micros_vfs_core_error err = micros_vfs_handle_request(
        &h->vfs.state, req, &h->io, &tmp
    );
    if (err != MICROS_VFS_CORE_OK) {
        fprintf(stderr, "vfs invariant err=%d type=0x%x\n", (int)err, req->type);
        return false;
    }
    if (act != NULL) {
        *act = tmp;
    }
    return true;
}

static bool path_op(
    struct storage_harness *h,
    uint32_t type,
    const char *path,
    uint32_t open_flags,
    uint32_t mode,
    struct micros_vfs_result_action *act
)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, type);
    size_t len = strlen(path) + 1U;
    micros_grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
        (const uint8_t *)path, len
    );
    CHECK(g != MICROS_GRANT_NONE);
    req.grant = g;
    req.path_length = (uint32_t)len;
    req.open_flags = open_flags;
    req.mode = mode;
    bool ok = vfs_call(h, &req, act);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return ok;
}

static bool two_path_op(
    struct storage_harness *h,
    uint32_t type,
    const char *p1,
    const char *p2,
    struct micros_vfs_result_action *act
)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, type);
    uint8_t buf[512] = {0};
    size_t l1 = strlen(p1) + 1U;
    size_t l2 = strlen(p2) + 1U;
    memcpy(buf, p1, l1);
    memcpy(buf + l1, p2, l2);
    micros_grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ, buf, l1 + l2
    );
    CHECK(g != MICROS_GRANT_NONE);
    req.grant = g;
    req.path_length = (uint32_t)l1;
    req.count = (uint32_t)l2;
    bool ok = vfs_call(h, &req, act);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return ok;
}

static bool mount_fs(
    struct storage_harness *h,
    const char *fstype,
    const char *src,
    const char *target,
    uint32_t flags,
    enum micros_vfs_result *res_out
)
{
    struct micros_vfs_mount_wire w;
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_MOUNT);
    struct micros_vfs_result_action act;

    memset(&w, 0, sizeof(w));
    w.flags = flags;
    if (fstype != NULL) {
        w.fstype_len = (uint32_t)strlen(fstype);
        strcpy(w.fstype, fstype);
    }
    if (src != NULL) {
        w.source_len = (uint32_t)strlen(src);
        strcpy(w.source, src);
    }
    w.target_len = (uint32_t)strlen(target);
    strcpy(w.target, target);
    micros_grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
        (const uint8_t *)&w, sizeof(w)
    );
    CHECK(g != MICROS_GRANT_NONE);
    req.grant = g;
    req.path_length = sizeof(w);
    bool ok = vfs_call(h, &req, &act);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    if (!ok) {
        return false;
    }
    if (res_out != NULL) {
        *res_out = act.result;
    }
    return true;
}

static bool write_all(struct storage_harness *h, uint32_t fd, const uint8_t *src, size_t len)
{
    size_t done = 0U;

    while (done < len) {
        size_t step = len - done;
        if (step > 4096U) {
            step = 4096U;
        }
        struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_WRITE);
        struct micros_vfs_result_action act;
        micros_grant_t g = vfs_test_fixture_add_application_grant(
            &h->vfs.fixture, h->vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
            src + done, step
        );
        CHECK(g != MICROS_GRANT_NONE);
        req.descriptor = fd;
        req.grant = g;
        req.count = (uint32_t)step;
        bool ok = vfs_call(h, &req, &act);
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
        if (!ok || act.result != MICROS_VFS_RESULT_OK || act.transferred_count != step) {
            return false;
        }
        done += step;
    }
    return true;
}

static bool read_all(struct storage_harness *h, uint32_t fd, uint8_t *dst, size_t cap, size_t *out_n)
{
    size_t done = 0U;

    while (done < cap) {
        size_t step = cap - done;
        if (step > 4096U) {
            step = 4096U;
        }
        struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_READ);
        struct micros_vfs_result_action act;
        micros_grant_t g = vfs_test_fixture_add_application_grant(
            &h->vfs.fixture, h->vfs.application_endpoint, MICROS_GRANT_PERMISSION_WRITE,
            dst + done, step
        );
        CHECK(g != MICROS_GRANT_NONE);
        req.descriptor = fd;
        req.grant = g;
        req.count = (uint32_t)step;
        bool ok = vfs_call(h, &req, &act);
        if (ok && act.result == MICROS_VFS_RESULT_OK && act.transferred_count > 0U) {
            uint8_t *gbytes = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);

            CHECK(gbytes != NULL);
            memcpy(dst + done, gbytes, (size_t)act.transferred_count);
        }
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
        if (!ok || act.result != MICROS_VFS_RESULT_OK) {
            return false;
        }
        done += act.transferred_count;
        if (act.transferred_count == 0U) {
            break;
        }
    }
    *out_n = done;
    return true;
}

static bool close_fd(struct storage_harness *h, uint32_t fd)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    struct micros_vfs_result_action act;

    req.descriptor = fd;
    return vfs_call(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK;
}

static bool run_e2fsck_slice(const uint8_t *buf, size_t len)
{
    if (access("/usr/sbin/e2fsck", X_OK) != 0) {
        return true;
    }
    char path[] = "/tmp/micros-vfs-e2-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        return false;
    }
    size_t off = 0U;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w <= 0) {
            close(fd);
            unlink(path);
            return false;
        }
        off += (size_t)w;
    }
    close(fd);
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "/usr/sbin/e2fsck -fn %s", path);
    int rc = system(cmd);
    unlink(path);
    return rc == 0;
}

static bool init_sh(struct storage_harness *h)
{
    memset(h, 0, sizeof(*h));
    g_sh = h;
    build_gpt_disk(h->disk0);
    build_mbr_disk(h->disk1);

    struct raw_slice s0_fat = {.base = h->disk0 + PART1_START * 512U, .len = PART1_SECS * 512U};
    struct raw_slice s0_e2 = {.base = h->disk0 + PART2_START * 512U, .len = PART2_SECS * 512U};
    struct raw_slice s1_fat = {.base = h->disk1 + PART1_START * 512U, .len = PART1_SECS * 512U};
    struct raw_slice s1_e2 = {.base = h->disk1 + PART2_START * 512U, .len = PART2_SECS * 512U};

    CHECK(micros_fat32_format(PART1_SECS, 1U, "GPTFAT", 0x11223344U, slice_write_sec, &s0_fat, NULL));
    CHECK(micros_ext2_format(PART2_SECS * 512U, 1024U, "GPTE2", NULL, 1700000000U, slice_write_blk, &s0_e2, NULL));
    CHECK(micros_fat32_format(PART1_SECS, 1U, "MBRFAT", 0x55667788U, slice_write_sec, &s1_fat, NULL));
    CHECK(micros_ext2_format(PART2_SECS * 512U, 1024U, "MBRE2", NULL, 1700000000U, slice_write_blk, &s1_e2, NULL));

    CHECK(vfs_core_test_initialize_full(&h->vfs));
    h->io = h->vfs.fixture.io;
    h->io.blk_info = sh_blk_info;
    h->io.blk_transfer = sh_blk_transfer;
    h->io.blk_flush = sh_blk_flush;

    /* Probe VirtIO disks + GPT/MBR partitions just like vfs_namespace_mount does */
    vfs_blk_probe_virtio_disks(&h->vfs.state, &h->io);
    CHECK(micros_vfs_state_validate(&h->vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool test_multidisk_vfat_and_ext2_full_lifecycle(void)
{
    static struct storage_harness h;
    struct micros_vfs_result_action act;
    enum micros_vfs_result mres = MICROS_VFS_RESULT_OK;

    CHECK(init_sh(&h));

    /* Verify GPT (/dev/vdb, vdb1, vdb2) and MBR (/dev/vdc, vdc1, vdc2) devices exist */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/dev/vdb", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == DISK_SECTORS * 512U);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/dev/vdb1", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == PART1_SECS * 512U);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/dev/vdb2", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == PART2_SECS * 512U);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/dev/vdc1", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == PART1_SECS * 512U);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/dev/vdc2", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == PART2_SECS * 512U);

    /* /proc/blk shows vdisk & part entries */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/proc/blk", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    char pblk[2048] = {0};
    size_t pn = 0U;
    CHECK(read_all(&h, act.descriptor, (uint8_t *)pblk, sizeof(pblk) - 1U, &pn));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(strstr(pblk, "vdisk\tvdb\tonline") != NULL);
    CHECK(strstr(pblk, "part\tvdb1\tgpt") != NULL);
    CHECK(strstr(pblk, "part\tvdc2\tmbr") != NULL);

    /* Create mount points */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mfat", 0U, 0755U, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mext", 0U, 0755U, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* ---------- FAT32 lifecycle on GPT /dev/vdb1 ---------- */
    CHECK(mount_fs(&h, "vfat", "/dev/vdb1", "/mfat", 0U, &mres) && mres == MICROS_VFS_RESULT_OK);
    /* Whole disk /dev/vdb MUST fail BUSY while /dev/vdb1 is mounted */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mwhole", 0U, 0755U, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(mount_fs(&h, "vfat", "/dev/vdb", "/mwhole", 0U, &mres) && mres == MICROS_VFS_RESULT_BUSY);

    /* Mixed-case VFAT LFN + multi-cluster payload (> 8 KiB) */
    static uint8_t big_fat[9000];
    static uint8_t big_fat_rd[9000];
    for (size_t i = 0U; i < sizeof(big_fat); ++i) {
        big_fat[i] = (uint8_t)((i * 31U + 7U) & 0xffU);
    }
    CHECK(path_op(
        &h, MICROS_VFS_MESSAGE_OPEN, "/mfat/Hello_Mixed_Case_2026.txt",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act
    ) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, big_fat, sizeof(big_fat)));
    CHECK(close_fd(&h, act.descriptor));

    /* Case-insensitive lookup + exact payload read-back */
    CHECK(path_op(
        &h, MICROS_VFS_MESSAGE_OPEN, "/mfat/hello_mixed_case_2026.TXT",
        MICROS_VFS_OPEN_READ, 0U, &act
    ) && act.result == MICROS_VFS_RESULT_OK);
    size_t rlen = 0U;
    CHECK(read_all(&h, act.descriptor, big_fat_rd, sizeof(big_fat_rd), &rlen));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(rlen == sizeof(big_fat) && memcmp(big_fat, big_fat_rd, sizeof(big_fat)) == 0);

    /* Subdir + cross-dir rename + chmod ATTR_READ_ONLY + unsupported symlink returns NOT_SUPPORTED */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mfat/Nested_Dir", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(two_path_op(
        &h, MICROS_VFS_MESSAGE_RENAME,
        "/mfat/Hello_Mixed_Case_2026.txt", "/mfat/Nested_Dir/Moved_Long_File.bin", &act
    ) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_CHMOD, "/mfat/Nested_Dir/Moved_Long_File.bin", 0U, 0444U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/mfat/Nested_Dir/Moved_Long_File.bin", 0U, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK && (act.mode & 0777U) == 0444U);
    CHECK(two_path_op(&h, MICROS_VFS_MESSAGE_SYMLINK, "target", "/mfat/bad_sym", &act)
          && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKFIFO, "/mfat/bad_fifo", 0U, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);

    /* Remount RO -> write denied EROFS */
    CHECK(mount_fs(&h, "vfat", "/dev/vdb1", "/mfat", MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY, &mres)
          && mres == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mfat/ro.txt",
                  MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_READ_ONLY);

    /* Unmount FAT32 -> verify FAT1 == FAT2 byte-for-byte & valid FSInfo! */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UMOUNT, "/mfat", 0U, 0U, &act) && act.result == MICROS_VFS_RESULT_OK);
    {
        const uint8_t *p1 = h.disk0 + PART1_START * 512U;
        struct micros_fat32_bpb bpb;
        struct micros_fat32_fsinfo fsi;

        CHECK(micros_fat32_parse_bpb(p1, PART1_SECS, &bpb));
        CHECK(memcmp(
            p1 + (size_t)bpb.reserved_sectors * 512U,
            p1 + (size_t)(bpb.reserved_sectors + bpb.fat_sectors) * 512U,
            (size_t)bpb.fat_sectors * 512U
        ) == 0);
        CHECK(micros_fat32_parse_fsinfo(p1 + 512U, &fsi));
        CHECK(fsi.free_count < bpb.data_clusters - 1U);
    }

    /* ---------- ext2 lifecycle on GPT /dev/vdb2 + real e2fsck -fn ---------- */
    CHECK(mount_fs(&h, "ext2", "/dev/vdb2", "/mext", 0U, &mres) && mres == MICROS_VFS_RESULT_OK);

    /* Write > 20 KiB (exercises 12 direct + single-indirect blocks on 1 KiB block ext2!) */
    static uint8_t big_e2[22000];
    static uint8_t big_e2_rd[22000];
    for (size_t i = 0U; i < sizeof(big_e2); ++i) {
        big_e2[i] = (uint8_t)((i * 17U ^ 0x5cU) & 0xffU);
    }
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mext/dirA", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mext/dirB", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mext/dirA/indirect.bin",
                  MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0640U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, big_e2, sizeof(big_e2)));
    CHECK(close_fd(&h, act.descriptor));

    /* Hardlink + fast symlink (<=60B) + slow symlink (>60B) + cross-dir rename + unlink */
    CHECK(two_path_op(&h, MICROS_VFS_MESSAGE_LINK, "/mext/dirA/indirect.bin", "/mext/dirB/hard.bin", &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(two_path_op(&h, MICROS_VFS_MESSAGE_SYMLINK, "dirB/hard.bin", "/mext/fast.lnk", &act)
          && act.result == MICROS_VFS_RESULT_OK);
    const char *slow_tgt =
        "dirB/./././././././././././././././././././././././././././././././././hard.bin";
    CHECK(strlen(slow_tgt) > MICROS_EXT2_FAST_SYMLINK_MAX);
    CHECK(two_path_op(&h, MICROS_VFS_MESSAGE_SYMLINK, slow_tgt, "/mext/slow.lnk", &act)
          && act.result == MICROS_VFS_RESULT_OK);

    /* Read through slow symlink -> exact 22000-byte match! */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mext/slow.lnk", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(read_all(&h, act.descriptor, big_e2_rd, sizeof(big_e2_rd), &rlen));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(rlen == sizeof(big_e2) && memcmp(big_e2, big_e2_rd, sizeof(big_e2)) == 0);

    /* Unlink original name, open-then-unlink a temp file, create a subdir and move it across dirs */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UNLINK, "/mext/dirA/indirect.bin", 0U, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mext/ephemeral.tmp",
                  MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0600U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    uint32_t efd = act.descriptor;
    CHECK(write_all(&h, efd, (const uint8_t *)"temp-data", 9U));
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UNLINK, "/mext/ephemeral.tmp", 0U, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, efd)); /* Deferred inode + block reclamation */

    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mext/dirA/child", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(two_path_op(&h, MICROS_VFS_MESSAGE_RENAME, "/mext/dirA/child", "/mext/dirB/moved_child", &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKFIFO, "/mext/myfifo", 0U, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);

    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act) && act.result == MICROS_VFS_RESULT_OK);
    /* Run real Linux e2fsck -fn on mutated ext2 partition -> MUST pass with ZERO errors! */
    CHECK(run_e2fsck_slice(h.disk0 + PART2_START * 512U, PART2_SECS * 512U));

    /* ---------- Loopback MBR-partitioned image -> /dev/loop0p1 + RESCAN + EBUSY ---------- */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/lp.img",
                  MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0600U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    uint32_t lpfd = act.descriptor;
    static uint8_t lp_raw[64 * 512]; /* 32 KiB: MBR + 48-sector partition at LBA 16 */
    memset(lp_raw, 0, sizeof(lp_raw));
    lp_raw[446U + 4U] = 0x83U;
    put32(lp_raw + 446U + 8U, 16U);
    put32(lp_raw + 446U + 12U, 48U);
    lp_raw[510U] = 0x55U;
    lp_raw[511U] = 0xaaU;
    memcpy(lp_raw + 16U * 512U, "LOOP-PART1-MARKER", 17U);
    CHECK(write_all(&h, lpfd, lp_raw, sizeof(lp_raw)));
    CHECK(close_fd(&h, lpfd));

    {
        struct micros_blkctl_wire bw;
        struct micros_vfs_request breq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_BLKCTL);

        memset(&bw, 0, sizeof(bw));
        bw.op = MICROS_BLKCTL_LOOP_ATTACH;
        bw.index = MICROS_BLKCTL_LOOP_AUTO;
        strcpy(bw.path, "/lp.img");
        bw.path_len = 7U;
        micros_grant_t bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        CHECK(bg != MICROS_GRANT_NONE);
        breq.grant = bg;
        breq.path_length = sizeof(bw);
        CHECK(vfs_call(&h, &breq, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));

        /* /dev/loop0p1 MUST appear automatically and read exact partition bytes! */
        CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/dev/loop0p1", MICROS_VFS_OPEN_READ, 0U, &act)
              && act.result == MICROS_VFS_RESULT_OK);
        uint32_t pfd = act.descriptor;
        uint8_t mbuf[32] = {0};
        size_t mn = 0U;
        CHECK(read_all(&h, pfd, mbuf, 17U, &mn) && mn == 17U && memcmp(mbuf, "LOOP-PART1-MARKER", 17U) == 0);

        /* Detach while /dev/loop0p1 is open -> MUST fail BUSY! */
        memset(&bw, 0, sizeof(bw));
        bw.op = MICROS_BLKCTL_LOOP_DETACH;
        bw.index = 0U;
        bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        breq.grant = bg;
        CHECK(vfs_call(&h, &breq, &act) && act.result == MICROS_VFS_RESULT_BUSY);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));

        CHECK(close_fd(&h, pfd));

        /* RESCAN on idle /dev/loop0 succeeds */
        memset(&bw, 0, sizeof(bw));
        bw.op = MICROS_BLKCTL_RESCAN;
        strcpy(bw.path, "/dev/loop0");
        bw.path_len = 10U;
        bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        breq.grant = bg;
        CHECK(vfs_call(&h, &breq, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));

        /* Now detach succeeds and /dev/loop0p1 vanishes */
        memset(&bw, 0, sizeof(bw));
        bw.op = MICROS_BLKCTL_LOOP_DETACH;
        bw.index = 0U;
        bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        breq.grant = bg;
        CHECK(vfs_call(&h, &breq, &act) && act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));
        CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/dev/loop0p1", 0U, 0U, &act)
              && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    }
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UNLINK, "/lp.img", 0U, 0U, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* Mount MBR secondary disk /dev/vdc1 (FAT32) and /dev/vdc2 (ext2) simultaneously */
    CHECK(mount_fs(&h, "vfat", "/dev/vdc1", "/mfat", 0U, &mres) && mres == MICROS_VFS_RESULT_OK);
    CHECK(mount_fs(&h, "ext2", "/dev/vdc2", "/mext", 0U, &mres) && mres == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mfat/from_mbr.txt",
                  MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, (const uint8_t *)"mbr-fat-ok\n", 11U));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mext/from_mbr.txt",
                  MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, (const uint8_t *)"mbr-ext2-ok\n", 12U));
    CHECK(close_fd(&h, act.descriptor));

    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UMOUNT, "/mfat", 0U, 0U, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(run_e2fsck_slice(h.disk1 + PART2_START * 512U, PART2_SECS * 512U));
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

int main(void)
{
    if (!test_multidisk_vfat_and_ext2_full_lifecycle()) {
        return 1;
    }
    printf("vfs-storage-fs: all tests passed\n");
    return 0;
}
