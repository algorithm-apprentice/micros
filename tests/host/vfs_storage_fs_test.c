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
    struct vfs_io io;
    uint8_t disk0[DISK_SECTORS * 512]; /* GPT: vdb1=FAT32, vdb2=ext2 */
    uint8_t disk1[DISK_SECTORS * 512]; /* MBR: vdc1=FAT32, vdc2=ext2 */
    uint32_t flushes[2];
};

static struct storage_harness *g_sh = NULL;

static bool sh_blk_info(void *ctx, uint32_t idx, struct platform_blk_info *out)
{
    (void)ctx;
    if (idx >= 2U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->version = PLATFORM_BLK_INFO_VERSION;
    out->device_index = idx;
    out->slot_index = 6U - idx;
    out->irq_source = 7U - idx;
    out->flags = PLATFORM_BLK_FLAG_FLUSH | PLATFORM_BLK_FLAG_PRIMARY_PRESENT;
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
    if (dir == BLK_TRANSFER_READ) {
        memcpy(buf, img + lba * 512U, (size_t)cnt * 512U);
        return true;
    }
    if (dir == BLK_TRANSFER_WRITE) {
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

    uint32_t ecrc = blk_crc32(ents, 128U * 128U);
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
    put32(hdr + 16U, blk_crc32(hdr, 92U));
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
    const struct vfs_request *req,
    struct vfs_result_action *act
)
{
    struct vfs_result_action tmp;
    enum vfs_core_error err = vfs_handle_request(
        &h->vfs.state, req, &h->io, &tmp
    );
    if (err != VFS_CORE_OK) {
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
    struct vfs_result_action *act
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, type);
    size_t len = strlen(path) + 1U;
    grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_READ,
        (const uint8_t *)path, len
    );
    CHECK(g != GRANT_NONE);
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
    struct vfs_result_action *act
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, type);
    uint8_t buf[1024] = {0};
    size_t l1 = strlen(p1) + 1U;
    size_t l2 = strlen(p2) + 1U;
    memcpy(buf, p1, l1);
    memcpy(buf + l1, p2, l2);
    grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_READ, buf, l1 + l2
    );
    CHECK(g != GRANT_NONE);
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
    enum vfs_result *res_out
)
{
    struct vfs_mount_wire w;
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_MOUNT);
    struct vfs_result_action act;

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
    grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_READ,
        (const uint8_t *)&w, sizeof(w)
    );
    CHECK(g != GRANT_NONE);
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
        struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_WRITE);
        struct vfs_result_action act;
        grant_t g = vfs_test_fixture_add_application_grant(
            &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_READ,
            src + done, step
        );
        CHECK(g != GRANT_NONE);
        req.descriptor = fd;
        req.grant = g;
        req.count = (uint32_t)step;
        bool ok = vfs_call(h, &req, &act);
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
        if (!ok || act.result != VFS_RESULT_OK
            || act.transferred_count == 0U || act.transferred_count > step) {
            return false;
        }
        done += (size_t)act.transferred_count;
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
        struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_READ);
        struct vfs_result_action act;
        grant_t g = vfs_test_fixture_add_application_grant(
            &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_WRITE,
            dst + done, step
        );
        CHECK(g != GRANT_NONE);
        req.descriptor = fd;
        req.grant = g;
        req.count = (uint32_t)step;
        bool ok = vfs_call(h, &req, &act);
        if (ok && act.result == VFS_RESULT_OK && act.transferred_count > 0U) {
            uint8_t *gbytes = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);

            CHECK(gbytes != NULL);
            memcpy(dst + done, gbytes, (size_t)act.transferred_count);
        }
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
        if (!ok || act.result != VFS_RESULT_OK) {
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
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_CLOSE);
    struct vfs_result_action act;

    req.descriptor = fd;
    return vfs_call(h, &req, &act) && act.result == VFS_RESULT_OK;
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

    CHECK(fat32_format(PART1_SECS, 1U, "GPTFAT", 0x11223344U, slice_write_sec, &s0_fat, NULL));
    CHECK(ext2_format(PART2_SECS * 512U, 1024U, "GPTE2", NULL, 1700000000U, slice_write_blk, &s0_e2, NULL));
    CHECK(fat32_format(PART1_SECS, 1U, "MBRFAT", 0x55667788U, slice_write_sec, &s1_fat, NULL));
    CHECK(ext2_format(PART2_SECS * 512U, 1024U, "MBRE2", NULL, 1700000000U, slice_write_blk, &s1_e2, NULL));

    CHECK(vfs_core_test_initialize_full(&h->vfs));
    h->io = h->vfs.fixture.io;
    h->io.blk_info = sh_blk_info;
    h->io.blk_transfer = sh_blk_transfer;
    h->io.blk_flush = sh_blk_flush;

    /* Probe VirtIO disks + GPT/MBR partitions just like vfs_namespace_mount does */
    vfs_blk_probe_virtio_disks(&h->vfs.state, &h->io);
    CHECK(vfs_state_validate(&h->vfs.state) == VFS_CORE_OK);
    return true;
}

static bool test_multidisk_vfat_and_ext2_full_lifecycle(void)
{
    static struct storage_harness h;
    struct vfs_result_action act;
    enum vfs_result mres = VFS_RESULT_OK;

    CHECK(init_sh(&h));

    /* Verify GPT (/dev/vdb, vdb1, vdb2) and MBR (/dev/vdc, vdc1, vdc2) devices exist */
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/dev/vdb", 0U, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK && act.transferred_count == DISK_SECTORS * 512U);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/dev/vdb1", 0U, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK && act.transferred_count == PART1_SECS * 512U);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/dev/vdb2", 0U, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK && act.transferred_count == PART2_SECS * 512U);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/dev/vdc1", 0U, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK && act.transferred_count == PART1_SECS * 512U);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/dev/vdc2", 0U, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK && act.transferred_count == PART2_SECS * 512U);

    /* /proc/blk shows vdisk & part entries */
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/proc/blk", VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK);
    char pblk[2048] = {0};
    size_t pn = 0U;
    CHECK(read_all(&h, act.descriptor, (uint8_t *)pblk, sizeof(pblk) - 1U, &pn));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(strstr(pblk, "vdisk\tvdb\tonline") != NULL);
    CHECK(strstr(pblk, "part\tvdb1\tgpt") != NULL);
    CHECK(strstr(pblk, "part\tvdc2\tmbr") != NULL);

    /* Create mount points */
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mext", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);

    /* ---------- FAT32 lifecycle on GPT /dev/vdb1 ---------- */
    CHECK(mount_fs(&h, "vfat", "/dev/vdb1", "/mfat", 0U, &mres) && mres == VFS_RESULT_OK);
    /* Whole disk /dev/vdb MUST fail BUSY while /dev/vdb1 is mounted */
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mwhole", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);
    CHECK(mount_fs(&h, "vfat", "/dev/vdb", "/mwhole", 0U, &mres) && mres == VFS_RESULT_BUSY);

    /* Mixed-case VFAT LFN + multi-cluster payload (> 8 KiB) */
    static uint8_t big_fat[9000];
    static uint8_t big_fat_rd[9000];
    for (size_t i = 0U; i < sizeof(big_fat); ++i) {
        big_fat[i] = (uint8_t)((i * 31U + 7U) & 0xffU);
    }
    CHECK(path_op(
        &h, VFS_MESSAGE_OPEN, "/mfat/Hello_Mixed_Case_2026.txt",
        VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act
    ) && act.result == VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, big_fat, sizeof(big_fat)));
    CHECK(close_fd(&h, act.descriptor));

    /* Case-insensitive lookup + exact payload read-back */
    CHECK(path_op(
        &h, VFS_MESSAGE_OPEN, "/mfat/hello_mixed_case_2026.TXT",
        VFS_OPEN_READ, 0U, &act
    ) && act.result == VFS_RESULT_OK);
    size_t rlen = 0U;
    CHECK(read_all(&h, act.descriptor, big_fat_rd, sizeof(big_fat_rd), &rlen));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(rlen == sizeof(big_fat) && memcmp(big_fat, big_fat_rd, sizeof(big_fat)) == 0);

    /* Subdir + cross-dir rename + chmod ATTR_READ_ONLY + unsupported symlink returns NOT_SUPPORTED */
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat/Nested_Dir", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(two_path_op(
        &h, VFS_MESSAGE_RENAME,
        "/mfat/Hello_Mixed_Case_2026.txt", "/mfat/Nested_Dir/Moved_Long_File.bin", &act
    ) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_CHMOD, "/mfat/Nested_Dir/Moved_Long_File.bin", 0U, 0444U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/mfat/Nested_Dir/Moved_Long_File.bin", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK && (act.mode & 0777U) == 0444U);
    CHECK(two_path_op(&h, VFS_MESSAGE_SYMLINK, "target", "/mfat/bad_sym", &act)
          && act.result == VFS_RESULT_NOT_SUPPORTED);
    CHECK(path_op(&h, VFS_MESSAGE_MKFIFO, "/mfat/bad_fifo", 0U, 0644U, &act)
          && act.result == VFS_RESULT_NOT_SUPPORTED);

    /* Remount RO -> write denied EROFS */
    CHECK(mount_fs(&h, "vfat", "/dev/vdb1", "/mfat", VFS_MOUNT_REMOUNT | VFS_MOUNT_RDONLY, &mres)
          && mres == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/ro.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_READ_ONLY);

    /* Unmount FAT32 -> verify FAT1 == FAT2 byte-for-byte & valid FSInfo! */
    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mfat", 0U, 0U, &act) && act.result == VFS_RESULT_OK);
    {
        const uint8_t *p1 = h.disk0 + PART1_START * 512U;
        struct fat32_bpb bpb;
        struct fat32_fsinfo fsi;

        CHECK(fat32_parse_bpb(p1, PART1_SECS, &bpb));
        CHECK(memcmp(
            p1 + (size_t)bpb.reserved_sectors * 512U,
            p1 + (size_t)(bpb.reserved_sectors + bpb.fat_sectors) * 512U,
            (size_t)bpb.fat_sectors * 512U
        ) == 0);
        CHECK(fat32_parse_fsinfo(p1 + 512U, &fsi));
        CHECK(fsi.free_count < bpb.data_clusters - 1U);
    }

    /* ---------- ext2 lifecycle on GPT /dev/vdb2 + real e2fsck -fn ---------- */
    CHECK(mount_fs(&h, "ext2", "/dev/vdb2", "/mext", 0U, &mres) && mres == VFS_RESULT_OK);

    /* Write > 20 KiB (exercises 12 direct + single-indirect blocks on 1 KiB block ext2!) */
    static uint8_t big_e2[22000];
    static uint8_t big_e2_rd[22000];
    for (size_t i = 0U; i < sizeof(big_e2); ++i) {
        big_e2[i] = (uint8_t)((i * 17U ^ 0x5cU) & 0xffU);
    }
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mext/dirA", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mext/dirB", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mext/dirA/indirect.bin",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0640U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, big_e2, sizeof(big_e2)));
    CHECK(close_fd(&h, act.descriptor));

    /* Hardlink + fast symlink (<=60B) + slow symlink (>60B) + cross-dir rename + unlink */
    CHECK(two_path_op(&h, VFS_MESSAGE_LINK, "/mext/dirA/indirect.bin", "/mext/dirB/hard.bin", &act)
          && act.result == VFS_RESULT_OK);
    CHECK(two_path_op(&h, VFS_MESSAGE_SYMLINK, "dirB/hard.bin", "/mext/fast.lnk", &act)
          && act.result == VFS_RESULT_OK);
    const char *slow_tgt =
        "dirB/./././././././././././././././././././././././././././././././././hard.bin";
    CHECK(strlen(slow_tgt) > EXT2_FAST_SYMLINK_MAX);
    CHECK(two_path_op(&h, VFS_MESSAGE_SYMLINK, slow_tgt, "/mext/slow.lnk", &act)
          && act.result == VFS_RESULT_OK);

    /* Read through slow symlink -> exact 22000-byte match! */
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mext/slow.lnk", VFS_OPEN_READ, 0U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(read_all(&h, act.descriptor, big_e2_rd, sizeof(big_e2_rd), &rlen));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(rlen == sizeof(big_e2) && memcmp(big_e2, big_e2_rd, sizeof(big_e2)) == 0);

    /* Unlink original name, open-then-unlink a temp file, create a subdir and move it across dirs */
    CHECK(path_op(&h, VFS_MESSAGE_UNLINK, "/mext/dirA/indirect.bin", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mext/ephemeral.tmp",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0600U, &act)
          && act.result == VFS_RESULT_OK);
    uint32_t efd = act.descriptor;
    CHECK(write_all(&h, efd, (const uint8_t *)"temp-data", 9U));
    CHECK(path_op(&h, VFS_MESSAGE_UNLINK, "/mext/ephemeral.tmp", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(close_fd(&h, efd)); /* Deferred inode + block reclamation */

    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mext/dirA/child", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, "/mext/dirA/child", "/mext/dirB/moved_child", &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_MKFIFO, "/mext/myfifo", 0U, 0644U, &act)
          && act.result == VFS_RESULT_OK);

    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act) && act.result == VFS_RESULT_OK);
    /* Run real Linux e2fsck -fn on mutated ext2 partition -> MUST pass with ZERO errors! */
    CHECK(run_e2fsck_slice(h.disk0 + PART2_START * 512U, PART2_SECS * 512U));

    /* ---------- Loopback MBR-partitioned image -> /dev/loop0p1 + RESCAN + EBUSY ---------- */
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/lp.img",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0600U, &act)
          && act.result == VFS_RESULT_OK);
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
        struct blkctl_wire bw;
        struct vfs_request breq = vfs_core_test_request(&h.vfs, VFS_MESSAGE_BLKCTL);

        memset(&bw, 0, sizeof(bw));
        bw.op = BLKCTL_LOOP_ATTACH;
        bw.index = BLKCTL_LOOP_AUTO;
        strcpy(bw.path, "/lp.img");
        bw.path_len = 7U;
        grant_t bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        CHECK(bg != GRANT_NONE);
        breq.grant = bg;
        breq.path_length = sizeof(bw);
        CHECK(vfs_call(&h, &breq, &act) && act.result == VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));

        /* /dev/loop0p1 MUST appear automatically and read exact partition bytes! */
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/dev/loop0p1", VFS_OPEN_READ, 0U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t pfd = act.descriptor;
        uint8_t mbuf[32] = {0};
        size_t mn = 0U;
        CHECK(read_all(&h, pfd, mbuf, 17U, &mn) && mn == 17U && memcmp(mbuf, "LOOP-PART1-MARKER", 17U) == 0);

        /* Detach while /dev/loop0p1 is open -> MUST fail BUSY! */
        memset(&bw, 0, sizeof(bw));
        bw.op = BLKCTL_LOOP_DETACH;
        bw.index = 0U;
        bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        breq.grant = bg;
        CHECK(vfs_call(&h, &breq, &act) && act.result == VFS_RESULT_BUSY);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));

        CHECK(close_fd(&h, pfd));

        /* RESCAN on idle /dev/loop0 succeeds */
        memset(&bw, 0, sizeof(bw));
        bw.op = BLKCTL_RESCAN;
        strcpy(bw.path, "/dev/loop0");
        bw.path_len = 10U;
        bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        breq.grant = bg;
        CHECK(vfs_call(&h, &breq, &act) && act.result == VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));

        /* Now detach succeeds and /dev/loop0p1 vanishes */
        memset(&bw, 0, sizeof(bw));
        bw.op = BLKCTL_LOOP_DETACH;
        bw.index = 0U;
        bg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE,
            (const uint8_t *)&bw, sizeof(bw)
        );
        breq.grant = bg;
        CHECK(vfs_call(&h, &breq, &act) && act.result == VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, bg));
        CHECK(path_op(&h, VFS_MESSAGE_STAT, "/dev/loop0p1", 0U, 0U, &act)
              && act.result == VFS_RESULT_NOT_FOUND);
    }
    CHECK(path_op(&h, VFS_MESSAGE_UNLINK, "/lp.img", 0U, 0U, &act) && act.result == VFS_RESULT_OK);

    /* Mount MBR secondary disk /dev/vdc1 (FAT32) and /dev/vdc2 (ext2) simultaneously */
    CHECK(mount_fs(&h, "vfat", "/dev/vdc1", "/mfat", 0U, &mres) && mres == VFS_RESULT_OK);
    CHECK(mount_fs(&h, "ext2", "/dev/vdc2", "/mext", 0U, &mres) && mres == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/from_mbr.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, (const uint8_t *)"mbr-fat-ok\n", 11U));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mext/from_mbr.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, (const uint8_t *)"mbr-ext2-ok\n", 12U));
    CHECK(close_fd(&h, act.descriptor));

    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mfat", 0U, 0U, &act) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act) && act.result == VFS_RESULT_OK);
    CHECK(run_e2fsck_slice(h.disk1 + PART2_START * 512U, PART2_SECS * 512U));
    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
    return true;
}

static bool pread_fd(
    struct storage_harness *h,
    uint32_t fd,
    int64_t offset,
    uint8_t *dst,
    size_t len,
    size_t *out_n
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_MAP_IO);
    struct vfs_result_action act;
    grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_WRITE, dst, len
    );
    CHECK(g != GRANT_NONE);
    req.command = VFS_MAP_IO_PREAD;
    req.argument = VFS_MAP_IO_USER_FD;
    req.descriptor = fd;
    req.seek_offset = offset;
    req.grant = g;
    req.count = (uint32_t)len;
    bool ok = vfs_call(h, &req, &act);
    if (ok && act.result == VFS_RESULT_OK && act.transferred_count > 0U) {
        uint8_t *gb = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);
        CHECK(gb != NULL);
        memcpy(dst, gb, (size_t)act.transferred_count);
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    if (!ok || act.result != VFS_RESULT_OK) {
        return false;
    }
    if (out_n != NULL) {
        *out_n = (size_t)act.transferred_count;
    }
    return true;
}

static bool pwrite_fd(
    struct storage_harness *h,
    uint32_t fd,
    int64_t offset,
    const uint8_t *src,
    size_t len,
    bool do_fsync,
    enum vfs_result *res_out
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_MAP_IO);
    struct vfs_result_action act;
    grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_READ, src, len
    );
    CHECK(g != GRANT_NONE);
    req.command = VFS_MAP_IO_PWRITE;
    req.argument = VFS_MAP_IO_USER_FD | (do_fsync ? VFS_MAP_IO_FSYNC : 0U);
    req.descriptor = fd;
    req.seek_offset = offset;
    req.grant = g;
    req.count = (uint32_t)len;
    bool ok = vfs_call(h, &req, &act);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    if (res_out != NULL) {
        *res_out = act.result;
    }
    return ok;
}

static bool ftruncate_fd(
    struct storage_harness *h,
    uint32_t fd,
    int64_t new_size,
    enum vfs_result *res_out
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_FTRUNCATE);
    struct vfs_result_action act;

    req.descriptor = fd;
    req.seek_offset = new_size;
    bool ok = vfs_call(h, &req, &act);
    if (res_out != NULL) {
        *res_out = act.result;
    }
    return ok;
}

static bool unveil_op(
    struct storage_harness *h,
    const char *path,
    uint32_t perms,
    uint32_t flags,
    struct vfs_result_action *act
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_UNVEIL);
    grant_t g = GRANT_NONE;

    req.mode = perms;
    req.command = flags;
    if (path != NULL) {
        size_t plen = strlen(path) + 1U;
        g = vfs_test_fixture_add_application_grant(
            &h->vfs.fixture, h->vfs.application_endpoint, GRANT_PERMISSION_READ,
            (const uint8_t *)path, plen
        );
        CHECK(g != GRANT_NONE);
        req.grant = g;
        req.path_length = (uint32_t)plen;
    }
    bool ok = vfs_call(h, &req, act);
    if (g != GRANT_NONE) {
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    }
    return ok;
}

static bool blkctl_op(
    struct storage_harness *h,
    uint32_t cmd,
    struct blkctl_wire *w,
    struct vfs_result_action *act
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_BLKCTL);
    w->op = cmd;
    grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint,
        GRANT_PERMISSION_READ | GRANT_PERMISSION_WRITE,
        (const uint8_t *)w, sizeof(*w)
    );
    CHECK(g != GRANT_NONE);
    req.grant = g;
    req.path_length = (uint32_t)sizeof(*w);
    bool ok = vfs_call(h, &req, act);
    if (ok && act->result == VFS_RESULT_OK) {
        uint8_t *gb = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);
        if (gb != NULL) {
            memcpy(w, gb, sizeof(*w));
        }
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return ok;
}

static bool test_review_regressions(void)
{
    static struct storage_harness h;
    struct vfs_result_action act;
    enum vfs_result mres = VFS_RESULT_OK;

    CHECK(init_sh(&h));
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mext", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);

    /* Finding 2: O_SYNC pwrite (MAP_IO_FSYNC) on /dev/vdb1 calls vfs_blk_sync_dev_ex (not loop0!) */
    {
        uint32_t flushes_before = h.flushes[0];
        uint8_t sec0[512];
        memcpy(sec0, h.disk0 + PART1_START * 512U, 512U);
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/dev/vdb1",
                      VFS_OPEN_READ | VFS_OPEN_WRITE, 0U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t bfd = act.descriptor;
        CHECK(pwrite_fd(&h, bfd, 0, sec0, sizeof(sec0), true, &mres)
              && mres == VFS_RESULT_OK);
        CHECK(h.flushes[0] > flushes_before);
        CHECK(close_fd(&h, bfd));
    }

    /* Findings 1, 3, 4, 5, 8 (vfat): "..", unveil, unlinked dir, sparse gap, circular FAT, ENOSPC truncate, root refcount */
    CHECK(mount_fs(&h, "vfat", "/dev/vdb1", "/mfat", 0U, &mres) && mres == VFS_RESULT_OK);

    /* Repeated root stats return stable inode identity without leaking handles */
    {
        uint64_t root_ino = 0U;
        for (int i = 0; i < 8; ++i) {
            CHECK(path_op(&h, VFS_MESSAGE_STAT, "/mfat", 0U, 0U, &act)
                  && act.result == VFS_RESULT_OK);
            if (i == 0) {
                root_ino = act.position;
            } else {
                CHECK(act.position == root_ino);
            }
        }
    }

    /* Finding 1: ".." lookup from depth >= 2 canonicalizes st_ino & avoids bogus alias node */
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat/a", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat/a/b", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/a/b/leaf.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, (const uint8_t *)"leaf\n", 5U));
    CHECK(close_fd(&h, act.descriptor));

    /* While /mfat/a is open, stat("/mfat/a/b/..") MUST match stat("/mfat/a") exact st_ino */
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/a", VFS_OPEN_READ, 0U, &act)
          && act.result == VFS_RESULT_OK);
    uint32_t dir_a_fd = act.descriptor;
    struct vfs_result_action st_a, st_dd;
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/mfat/a", 0U, 0U, &st_a)
          && st_a.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/mfat/a/b/..", 0U, 0U, &st_dd)
          && st_dd.result == VFS_RESULT_OK);
    CHECK(st_a.position == st_dd.position && st_a.position != 0U);
    CHECK(close_fd(&h, dir_a_fd));
    /* Cold-cache path (after closing /mfat/a): open "/mfat/a/b/.." MUST recover /mfat/a's
     * canonical dirent in root_cluster (NOT b's ".." slot 1), and SETATTR must not corrupt b/".." */
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/a/b/..", VFS_OPEN_READ, 0U, &act)
          && act.result == VFS_RESULT_OK);
    uint32_t dd_fd = act.descriptor;
    CHECK(path_op(&h, VFS_MESSAGE_CHMOD, "/mfat/a/b/..", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/mfat/a/b/..", 0U, 0U, &st_dd)
          && st_dd.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_STAT, "/mfat/a", 0U, 0U, &st_a)
          && st_a.result == VFS_RESULT_OK && st_a.position == st_dd.position);
    CHECK(close_fd(&h, dd_fd));

    /* Finding 3 (vfat): create/mkdir inside an unlinked-while-open directory MUST fail ENOENT */
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat/unldir", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_CHDIR, "/mfat/unldir", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_RMDIR, "/mfat/unldir", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "ghost.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_NOT_FOUND);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "ghostsub", 0U, 0755U, &act)
          && act.result == VFS_RESULT_NOT_FOUND);
    CHECK(path_op(&h, VFS_MESSAGE_CHDIR, "/", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);

    /* Finding 4 (vfat): shrink via ftruncate then sparse pwrite past EOF MUST zero the gap */
    {
        uint8_t fill[400];
        uint8_t rd[400];
        size_t rn = 0U;
        memset(fill, 0xaa, sizeof(fill));
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/gap.bin",
                      VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t gfd = act.descriptor;
        CHECK(write_all(&h, gfd, fill, sizeof(fill)));
        CHECK(ftruncate_fd(&h, gfd, 100, &mres) && mres == VFS_RESULT_OK);
        CHECK(pwrite_fd(&h, gfd, 300, (const uint8_t *)"END", 3U, false, &mres)
              && mres == VFS_RESULT_OK);
        CHECK(close_fd(&h, gfd));
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/gap.bin", VFS_OPEN_READ, 0U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(read_all(&h, act.descriptor, rd, sizeof(rd), &rn) && rn == 303U);
        CHECK(close_fd(&h, act.descriptor));
        for (size_t i = 0U; i < 100U; ++i) {
            CHECK(rd[i] == 0xaaU);
        }
        for (size_t i = 100U; i < 300U; ++i) {
            CHECK(rd[i] == 0x00U);
        }
        CHECK(memcmp(rd + 300U, "END", 3U) == 0);
    }

    /* Finding 5 (vfat): ENOSPC during TRUNCATE grow MUST roll back clusters cleanly (no leak, FAT1==FAT2) */
    {
        struct fat32_fsinfo fsi0, fsi1;
        const uint8_t *p1_fsi = h.disk0 + PART1_START * 512U + 512U;
        CHECK(fat32_parse_fsinfo(p1_fsi, &fsi0));
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/growfail.bin",
                      VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t tfd = act.descriptor;
        CHECK(ftruncate_fd(&h, tfd, 4 * 1024 * 1024, &mres)
              && mres == VFS_RESULT_NO_SPACE);
        CHECK(close_fd(&h, tfd));
        CHECK(fat32_parse_fsinfo(p1_fsi, &fsi1));
        CHECK(fsi1.free_count == fsi0.free_count);
    }

    /* Vacated FAT32 directory slot reuse after unlink and rename */
    {
        uint8_t rb[32] = {0};
        size_t rn = 0U;

        CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat/reuse", 0U, 0755U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/reuse/A.TXT",
                      VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(write_all(&h, act.descriptor, (const uint8_t *)"ALPHA_OPEN", 10U));
        CHECK(close_fd(&h, act.descriptor));
        CHECK(path_op(&h, VFS_MESSAGE_UNLINK, "/mfat/reuse/A.TXT", 0U, 0U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/reuse/B.TXT",
                      VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t fd_b = act.descriptor;
        CHECK(write_all(&h, fd_b, (const uint8_t *)"BETA_NEW!!", 10U));
        CHECK(pread_fd(&h, fd_b, 0, rb, sizeof(rb), &rn)
              && rn == 10U && memcmp(rb, "BETA_NEW!!", 10U) == 0);
        CHECK(close_fd(&h, fd_b));

        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/reuse/C.TXT",
                      VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(write_all(&h, act.descriptor, (const uint8_t *)"CHARLIE_MV", 10U));
        CHECK(close_fd(&h, act.descriptor));
        CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, "/mfat/reuse/C.TXT", "/mfat/reuse/X.TXT", &act)
              && act.result == VFS_RESULT_OK);
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/reuse/D.TXT",
                      VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(write_all(&h, act.descriptor, (const uint8_t *)"DELTA_SLOT", 10U));
        CHECK(close_fd(&h, act.descriptor));
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/reuse/X.TXT", VFS_OPEN_READ, 0U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(pread_fd(&h, act.descriptor, 0, rb, sizeof(rb), &rn)
              && rn == 10U && memcmp(rb, "CHARLIE_MV", 10U) == 0);
        CHECK(close_fd(&h, act.descriptor));
    }

    /* Finding 8 (vfat): overwriting rename & identical self-rename */
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/rsrc.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, (const uint8_t *)"SRC", 3U));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/rdst.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(write_all(&h, act.descriptor, (const uint8_t *)"DST", 3U));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, "/mfat/rsrc.txt", "/mfat/rdst.txt", &act)
          && act.result == VFS_RESULT_OK);
    CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, "/mfat/rdst.txt", "/mfat/rdst.txt", &act)
          && act.result == VFS_RESULT_OK);

    /* Finding 5 (vfat): circular FAT chain MUST fail closed with EIO on WRITE and TRUNCATE grow */
    {
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/cyc.bin",
                      VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t cfd = act.descriptor;
        CHECK(write_all(&h, cfd, (const uint8_t *)"X", 1U));
        /* Locate cyc.bin's first cluster directly on disk and corrupt FAT1+FAT2 to self-loop */
        struct fat32_bpb bpb_val;
        uint8_t *p1 = h.disk0 + PART1_START * 512U;
        CHECK(fat32_parse_bpb(p1, PART1_SECS, &bpb_val));
        const struct fat32_bpb *bpb = &bpb_val;
        uint32_t c_clus = 0U;
        {
            uint32_t rc_cur = bpb->root_cluster;
            uint32_t hops = 0U;
            while (rc_cur >= 2U && rc_cur < FAT32_CLUSTER_EOC_MIN && hops < 64U && c_clus == 0U) {
                uint64_t lba = (uint64_t)bpb->first_data_sector
                    + (uint64_t)(rc_cur - 2U) * (uint64_t)bpb->sectors_per_cluster;
                size_t clen = (size_t)bpb->sectors_per_cluster * 512U;
                const uint8_t *dir = p1 + lba * 512U;
                for (size_t off = 0U; off + 32U <= clen; off += 32U) {
                    if (dir[off] == 0x00U) {
                        break;
                    }
                    if (dir[off] == 0xe5U || dir[off + 11U] == 0x0fU) {
                        continue;
                    }
                    uint32_t sz = (uint32_t)dir[off + 28U]
                        | ((uint32_t)dir[off + 29U] << 8)
                        | ((uint32_t)dir[off + 30U] << 16)
                        | ((uint32_t)dir[off + 31U] << 24);
                    if (sz == 1U && memcmp(dir + off, "CYC", 3U) == 0 && memcmp(dir + off + 8U, "BIN", 3U) == 0) {
                        uint32_t hi = (uint32_t)dir[off + 20U] | ((uint32_t)dir[off + 21U] << 8);
                        uint32_t lo = (uint32_t)dir[off + 26U] | ((uint32_t)dir[off + 27U] << 8);
                        c_clus = ((hi << 16) | lo) & FAT32_CLUSTER_MASK;
                        break;
                    }
                }
                const uint8_t *fe = p1 + (size_t)bpb->reserved_sectors * 512U + (size_t)rc_cur * 4U;
                rc_cur = ((uint32_t)fe[0] | ((uint32_t)fe[1] << 8)
                          | ((uint32_t)fe[2] << 16) | ((uint32_t)fe[3] << 24)) & FAT32_CLUSTER_MASK;
                ++hops;
            }
        }
        CHECK(c_clus >= 2U);
        put32(p1 + (size_t)bpb->reserved_sectors * 512U + (size_t)c_clus * 4U, c_clus);
        put32(p1 + (size_t)(bpb->reserved_sectors + bpb->fat_sectors) * 512U + (size_t)c_clus * 4U, c_clus);
        CHECK(pwrite_fd(&h, cfd, 1024, (const uint8_t *)"Y", 1U, false, &mres)
              && mres == VFS_RESULT_IO);
        CHECK(ftruncate_fd(&h, cfd, 2048, &mres) && mres == VFS_RESULT_IO);
        /* Restore EOC so clean unmount succeeds */
        put32(p1 + (size_t)bpb->reserved_sectors * 512U + (size_t)c_clus * 4U, FAT32_CLUSTER_EOC);
        put32(p1 + (size_t)(bpb->reserved_sectors + bpb->fat_sectors) * 512U + (size_t)c_clus * 4U,
              FAT32_CLUSTER_EOC);
        CHECK(close_fd(&h, cfd));
    }

    /* Finding 9 & 11 (ext2): s_state VALID_FS / ERROR_FS semantics, ENOTSUP for incompat,
     * unlinked-dir ENOENT (Finding 3), and e2v_bmap IND rollback on ENOSPC (Finding 6) */
    CHECK(mount_fs(&h, "ext2", "/dev/vdb2", "/mext", 0U, &mres) && mres == VFS_RESULT_OK);
    {
        /* While mounted RW: VALID_FS cleared, ERROR_FS NOT set! */
        const uint8_t *sb_raw = h.disk0 + PART2_START * 512U + EXT2_SUPER_OFFSET;
        uint16_t st_rw = (uint16_t)((uint16_t)sb_raw[58U] | ((uint16_t)sb_raw[59U] << 8));
        CHECK((st_rw & EXT2_VALID_FS) == 0U);
        CHECK((st_rw & EXT2_ERROR_FS) == 0U);
    }

    /* Finding 3 (ext2): create/mkdir inside unlinked-while-open directory MUST fail ENOENT */
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mext/unldir", 0U, 0755U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_CHDIR, "/mext/unldir", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_RMDIR, "/mext/unldir", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, "ghost.txt",
                  VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_NOT_FOUND);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "ghostsub", 0U, 0755U, &act)
          && act.result == VFS_RESULT_NOT_FOUND);
    CHECK(path_op(&h, VFS_MESSAGE_CHDIR, "/", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);

    /* Finding 6 (ext2): e2v_bmap rollback when IND allocates but data block hits ENOSPC */
    {
        /* Open a probe file and write 12 direct blocks (12 KiB), then fill remaining space
         * with a filler file until exactly 1 free block remains, then try writing block 12
         * of the probe file (needs IND + data = 2 blocks -> must fail NO_SPACE with 0 leaks!). */
        static uint8_t blk12[12 * 1024];
        static uint8_t blk1[1024];
        memset(blk12, 0x33, sizeof(blk12));
        memset(blk1, 0x77, sizeof(blk1));

        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mext/indtest.bin",
                      VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t ifd = act.descriptor;
        CHECK(write_all(&h, ifd, blk12, sizeof(blk12)));

        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mext/filler.bin",
                      VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t ffd = act.descriptor;
        const uint8_t *sb_e2 = h.disk0 + PART2_START * 512U + EXT2_SUPER_OFFSET;
        uint32_t fidx = 0U;
        for (;;) {
            uint32_t fb = (uint32_t)sb_e2[12U] | ((uint32_t)sb_e2[13U] << 8)
                | ((uint32_t)sb_e2[14U] << 16) | ((uint32_t)sb_e2[15U] << 24);
            if (fb <= 1U) {
                break;
            }
            CHECK(pwrite_fd(&h, ffd, (int64_t)fidx * 1024, blk1, sizeof(blk1), false, &mres));
            if (mres != VFS_RESULT_OK) {
                break;
            }
            ++fidx;
        }
        {
            uint32_t fb1 = (uint32_t)sb_e2[12U] | ((uint32_t)sb_e2[13U] << 8)
                | ((uint32_t)sb_e2[14U] << 16) | ((uint32_t)sb_e2[15U] << 24);
            CHECK(fb1 == 1U);
        }
        /* Writing lblock 12 needs 1 IND + 1 data = 2 blocks -> MUST fail NO_SPACE and free IND! */
        CHECK(pwrite_fd(&h, ifd, 12 * 1024, blk1, sizeof(blk1), false, &mres)
              && mres == VFS_RESULT_NO_SPACE);
        {
            uint32_t fb2 = (uint32_t)sb_e2[12U] | ((uint32_t)sb_e2[13U] << 8)
                | ((uint32_t)sb_e2[14U] << 16) | ((uint32_t)sb_e2[15U] << 24);
            CHECK(fb2 == 1U);
        }
        CHECK(close_fd(&h, ifd));
        CHECK(close_fd(&h, ffd));
        CHECK(path_op(&h, VFS_MESSAGE_UNLINK, "/mext/filler.bin", 0U, 0U, &act)
              && act.result == VFS_RESULT_OK);
    }

    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act)
          && act.result == VFS_RESULT_OK);
    {
        /* Clean unmount MUST restore VALID_FS */
        const uint8_t *sb_raw = h.disk0 + PART2_START * 512U + EXT2_SUPER_OFFSET;
        uint16_t st_clean = (uint16_t)((uint16_t)sb_raw[58U] | ((uint16_t)sb_raw[59U] << 8));
        CHECK((st_clean & EXT2_VALID_FS) != 0U && (st_clean & EXT2_ERROR_FS) == 0U);
    }
    CHECK(run_e2fsck_slice(h.disk0 + PART2_START * 512U, PART2_SECS * 512U));

    /* Finding 9: pre-existing EXT2_ERROR_FS MUST be preserved across RW mount + unmount */
    {
        uint8_t *sb_raw = h.disk0 + PART2_START * 512U + EXT2_SUPER_OFFSET;
        sb_raw[58U] = (uint8_t)(EXT2_ERROR_FS & 0xffU);
        sb_raw[59U] = 0U;
        CHECK(mount_fs(&h, "ext2", "/dev/vdb2", "/mext", 0U, &mres) && mres == VFS_RESULT_OK);
        CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act)
              && act.result == VFS_RESULT_OK);
        uint16_t st_after = (uint16_t)((uint16_t)sb_raw[58U] | ((uint16_t)sb_raw[59U] << 8));
        CHECK((st_after & EXT2_ERROR_FS) != 0U && (st_after & EXT2_VALID_FS) == 0U);
    }

    /* Finding 11: unknown incompat feature MUST fail with NOT_SUPPORTED (ENOTSUP) */
    {
        uint8_t *sb_raw = h.disk0 + PART2_START * 512U + EXT2_SUPER_OFFSET;
        uint8_t orig96 = sb_raw[96U];
        sb_raw[96U] |= 0x40U;
        CHECK(mount_fs(&h, "ext2", "/dev/vdb2", "/mext", 0U, &mres)
              && mres == VFS_RESULT_NOT_SUPPORTED);
        sb_raw[96U] = orig96;
    }

    /* Real Linux 256-byte-inode ext2 interoperability (mkfs.ext2 -I 256 + e2fsck -fn) */
    if (access("/usr/sbin/mkfs.ext2", X_OK) == 0 && access("/usr/sbin/e2fsck", X_OK) == 0) {
        char p256[] = "/tmp/micros-e2-256-XXXXXX";
        int tfd = mkstemp(p256);
        CHECK(tfd >= 0 && ftruncate(tfd, PART2_SECS * 512U) == 0 && close(tfd) == 0);
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "/usr/sbin/mkfs.ext2 -q -F -b 1024 -I 256 %s", p256);
        CHECK(system(cmd) == 0);
        FILE *fp = fopen(p256, "rb");
        CHECK(fp != NULL);
        CHECK(fread(h.disk1 + PART2_START * 512U, 1U, PART2_SECS * 512U, fp) == PART2_SECS * 512U);
        fclose(fp);
        unlink(p256);

        CHECK(mount_fs(&h, "ext2", "/dev/vdc2", "/mext", 0U, &mres) && mres == VFS_RESULT_OK);
        {
            const uint8_t *sb256 = h.disk1 + PART2_START * 512U + EXT2_SUPER_OFFSET;
            uint16_t isz = (uint16_t)((uint16_t)sb256[88U] | ((uint16_t)sb256[89U] << 8));
            CHECK(isz == 256U);
        }
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mext/i256.txt",
                      VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(write_all(&h, act.descriptor, (const uint8_t *)"inode-256-ok\n", 13U));
        CHECK(close_fd(&h, act.descriptor));
        CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(run_e2fsck_slice(h.disk1 + PART2_START * 512U, PART2_SECS * 512U));
    }

    /* Finding 7: CRYPT_OPEN on /dev/loop0 MUST fail EBUSY while /dev/loop0p1 is open */
    {
        static uint8_t lp_img[64 * 512];
        memset(lp_img, 0, sizeof(lp_img));
        lp_img[446U + 4U] = 0x83U;
        put32(lp_img + 446U + 8U, 16U);
        put32(lp_img + 446U + 12U, 48U);
        lp_img[510U] = 0x55U;
        lp_img[511U] = 0xaaU;
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/lp2.img",
                      VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0600U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(write_all(&h, act.descriptor, lp_img, sizeof(lp_img)));
        CHECK(close_fd(&h, act.descriptor));

        struct blkctl_wire w;
        memset(&w, 0, sizeof(w));
        w.index = BLKCTL_LOOP_AUTO;
        strcpy(w.path, "/lp2.img");
        w.path_len = (uint32_t)strlen(w.path);
        CHECK(blkctl_op(&h, BLKCTL_LOOP_ATTACH, &w, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/dev/loop0p1", VFS_OPEN_READ, 0U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t pfd = act.descriptor;

        memset(&w, 0, sizeof(w));
        strcpy(w.path, "/dev/loop0");
        w.path_len = (uint32_t)strlen(w.path);
        strcpy(w.name, "vbusy");
        w.name_len = (uint32_t)strlen(w.name);
        strcpy((char *)w.passphrase, "pass");
        w.pass_len = 4U;
        CHECK(blkctl_op(&h, BLKCTL_CRYPT_OPEN, &w, &act)
              && act.result == VFS_RESULT_BUSY);

        CHECK(close_fd(&h, pfd));
        memset(&w, 0, sizeof(w));
        w.index = 0U;
        CHECK(blkctl_op(&h, BLKCTL_LOOP_DETACH, &w, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(path_op(&h, VFS_MESSAGE_UNLINK, "/lp2.img", 0U, 0U, &act)
              && act.result == VFS_RESULT_OK);
    }

    /* Finding 1 (unveil on vfat subdir) & Finding 7 (RESCAN blocked by unveil) */
    {
        CHECK(unveil_op(&h, "/mfat/a", SANDBOX_UNVEIL_READ | SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE, 0U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(unveil_op(&h, NULL, 0U, SANDBOX_UNVEIL_FLAG_LOCK, &act)
              && act.result == VFS_RESULT_OK);
        /* Opening /mfat/a/b/leaf.txt walks ".." from b -> a and MUST succeed under unveil("/mfat/a")! */
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, "/mfat/a/b/leaf.txt", VFS_OPEN_READ, 0U, &act)
              && act.result == VFS_RESULT_OK);
        CHECK(close_fd(&h, act.descriptor));
        /* Outside unveiled /mfat/a -> MUST fail ENOENT (including RENAME escape!) */
        CHECK(path_op(&h, VFS_MESSAGE_STAT, "/mfat/rdst.txt", 0U, 0U, &act)
              && act.result == VFS_RESULT_NOT_FOUND);
        CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, "/mfat/a/b/leaf.txt", "/mfat/escaped.txt", &act)
              && act.result == VFS_RESULT_NOT_FOUND);
        /* RESCAN on un-unveiled /dev/vdc MUST fail ENOENT */
        struct blkctl_wire w;
        memset(&w, 0, sizeof(w));
        strcpy(w.path, "/dev/vdc");
        w.path_len = (uint32_t)strlen(w.path);
        CHECK(blkctl_op(&h, BLKCTL_RESCAN, &w, &act)
              && act.result == VFS_RESULT_NOT_FOUND);
    }

    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
    return true;
}

static bool test_name_max_255(void)
{
    static struct storage_harness h;
    struct vfs_result_action act;
    enum vfs_result mres = VFS_RESULT_OK;
    char long_name[VFS_NAME_MAX + 1];
    char over_name[VFS_NAME_MAX + 2];
    char ramfs_over[RAMFS_NAME_MAX + 2];
    char path[300];
    char path2[300];

    CHECK(init_sh(&h));
    memset(long_name, 'a', VFS_NAME_MAX);
    long_name[0] = 'L';
    long_name[VFS_NAME_MAX - 1] = 'Z';
    long_name[VFS_NAME_MAX] = '\0';
    memset(over_name, 'b', VFS_NAME_MAX + 1);
    over_name[VFS_NAME_MAX + 1] = '\0';
    memset(ramfs_over, 'r', RAMFS_NAME_MAX + 1);
    ramfs_over[RAMFS_NAME_MAX + 1] = '\0';

    /* 1. Legacy RAMFS root rejects >60-byte components cleanly with VFS_RESULT_RANGE
     *    (including direct UNLINK/RMDIR/RENAME mutations guarded in vfs_backend_call). */
    snprintf(path, sizeof(path), "/%s", ramfs_over);
    CHECK(path_op(&h, VFS_MESSAGE_OPEN, path, VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
          && act.result == VFS_RESULT_RANGE);
    CHECK(path_op(&h, VFS_MESSAGE_UNLINK, path, 0U, 0U, &act)
          && act.result == VFS_RESULT_RANGE);
    CHECK(path_op(&h, VFS_MESSAGE_RMDIR, path, 0U, 0U, &act)
          && act.result == VFS_RESULT_RANGE);
    CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, path, "/short", &act)
          && act.result == VFS_RESULT_RANGE);
    CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, "/short", path, &act)
          && act.result == VFS_RESULT_RANGE);

    /* 2. Mount tmpfs, vfat (/dev/vdb1), and ext2 (/dev/vdb2) and verify 255-byte names + getdents + 256-byte rejection. */
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mtmp", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mfat", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_MKDIR, "/mext", 0U, 0755U, &act) && act.result == VFS_RESULT_OK);
    CHECK(mount_fs(&h, "tmpfs", "tmpfs", "/mtmp", 0U, &mres) && mres == VFS_RESULT_OK);
    CHECK(mount_fs(&h, "vfat", "/dev/vdb1", "/mfat", 0U, &mres) && mres == VFS_RESULT_OK);
    CHECK(mount_fs(&h, "ext2", "/dev/vdb2", "/mext", 0U, &mres) && mres == VFS_RESULT_OK);

    const char *mounts[3] = {"/mtmp", "/mfat", "/mext"};
    for (size_t mi = 0U; mi < 3U; ++mi) {
        /* 256-byte name MUST fail with VFS_RESULT_RANGE (ENAMETOOLONG). */
        snprintf(path, sizeof(path), "%s/%s", mounts[mi], over_name);
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, path, VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_RANGE);

        /* 255-byte name MUST succeed for create, write, read, legacy getdents, POSIX getdents, rename, and unlink! */
        snprintf(path, sizeof(path), "%s/%s", mounts[mi], long_name);
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, path,
                      VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE, 0644U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t fd = act.descriptor;
        CHECK(write_all(&h, fd, (const uint8_t *)"NAME255!", 8U));
        uint8_t rbuf[16];
        size_t nread = 0U;
        memset(rbuf, 0, sizeof(rbuf));
        CHECK(pread_fd(&h, fd, 0, rbuf, sizeof(rbuf), &nread)
              && nread == 8U && memcmp(rbuf, "NAME255!", 8U) == 0);
        CHECK(close_fd(&h, fd));

        /* Legacy getdents (272-byte vfs_directory_record) must return the exact 255-byte name! */
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, mounts[mi], VFS_OPEN_READ | VFS_OPEN_DIRECTORY, 0U, &act)
              && act.result == VFS_RESULT_OK);
        uint32_t dfd = act.descriptor;
        bool found_legacy = false;
        static uint8_t gd_zeros[VFS_TRANSFER_MAX];
        for (int round = 0; round < 16; ++round) {
            struct vfs_request gd = vfs_core_test_request(&h.vfs, VFS_MESSAGE_GETDENTS);
            grant_t g = vfs_test_fixture_add_application_grant(
                &h.vfs.fixture, h.vfs.application_endpoint, GRANT_PERMISSION_WRITE,
                gd_zeros, sizeof(gd_zeros)
            );
            CHECK(g != GRANT_NONE);
            gd.descriptor = dfd;
            gd.grant = g;
            gd.count = (VFS_TRANSFER_MAX / VFS_DIRECTORY_RECORD_SIZE) * VFS_DIRECTORY_RECORD_SIZE;
            CHECK(vfs_call(&h, &gd, &act) && act.active && act.result == VFS_RESULT_OK);
            const uint8_t *out = vfs_test_fixture_application_bytes(&h.vfs.fixture, g);
            CHECK(out != NULL);
            if (act.transferred_count == 0U) {
                CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
                break;
            }
            CHECK(act.transferred_count % VFS_DIRECTORY_RECORD_SIZE == 0U);
            for (size_t off = 0U; off < act.transferred_count; off += VFS_DIRECTORY_RECORD_SIZE) {
                const struct vfs_directory_record *rec =
                    (const struct vfs_directory_record *)(out + off);
                CHECK(rec->size == VFS_DIRECTORY_RECORD_SIZE && rec->reserved1 == 0U);
                if (rec->name_length == VFS_NAME_MAX
                    && memcmp(rec->name, long_name, VFS_NAME_MAX) == 0) {
                    found_legacy = true;
                }
            }
            CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
        }
        CHECK(found_legacy);
        CHECK(close_fd(&h, dfd));

        /* POSIX getdents (VFS_GETDENTS_POSIX) must return exact 255-byte NUL-terminated d_name! */
        CHECK(path_op(&h, VFS_MESSAGE_OPEN, mounts[mi], VFS_OPEN_READ | VFS_OPEN_DIRECTORY, 0U, &act)
              && act.result == VFS_RESULT_OK);
        dfd = act.descriptor;
        bool found_posix = false;
        for (int round = 0; round < 16; ++round) {
            struct vfs_request gd = vfs_core_test_request(&h.vfs, VFS_MESSAGE_GETDENTS);
            grant_t g = vfs_test_fixture_add_application_grant(
                &h.vfs.fixture, h.vfs.application_endpoint, GRANT_PERMISSION_WRITE,
                gd_zeros, sizeof(gd_zeros)
            );
            CHECK(g != GRANT_NONE);
            gd.descriptor = dfd;
            gd.grant = g;
            gd.count = VFS_TRANSFER_MAX;
            gd.flags = VFS_GETDENTS_POSIX;
            CHECK(vfs_call(&h, &gd, &act) && act.active && act.result == VFS_RESULT_OK);
            const uint8_t *out = vfs_test_fixture_application_bytes(&h.vfs.fixture, g);
            CHECK(out != NULL);
            if (act.transferred_count == 0U) {
                CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
                break;
            }
            for (size_t off = 0U; off < act.transferred_count;) {
                uint16_t rlen = (uint16_t)((uint16_t)out[off + 8U]
                    | ((uint16_t)out[off + 9U] << 8));
                CHECK(rlen >= VFS_POSIX_DENT_MIN_SIZE && rlen <= VFS_POSIX_DENT_MAX_SIZE
                      && off + rlen <= act.transferred_count);
                const char *dname = (const char *)(out + off + 11U);
                if (strlen(dname) == VFS_NAME_MAX && memcmp(dname, long_name, VFS_NAME_MAX) == 0) {
                    found_posix = true;
                }
                off += rlen;
            }
            CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
        }
        CHECK(found_posix);
        CHECK(close_fd(&h, dfd));

        /* Rename 255-byte name -> another 255-byte name and unlink! */
        long_name[0] = 'R';
        snprintf(path2, sizeof(path2), "%s/%s", mounts[mi], long_name);
        CHECK(two_path_op(&h, VFS_MESSAGE_RENAME, path, path2, &act) && act.result == VFS_RESULT_OK);
        CHECK(path_op(&h, VFS_MESSAGE_UNLINK, path2, 0U, 0U, &act) && act.result == VFS_RESULT_OK);
        long_name[0] = 'L';
    }

    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mext", 0U, 0U, &act) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mfat", 0U, 0U, &act) && act.result == VFS_RESULT_OK);
    CHECK(path_op(&h, VFS_MESSAGE_UMOUNT, "/mtmp", 0U, 0U, &act) && act.result == VFS_RESULT_OK);
    CHECK(run_e2fsck_slice(h.disk0 + PART2_START * 512U, PART2_SECS * 512U));
    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
    return true;
}

int main(void)
{
    if (!test_multidisk_vfat_and_ext2_full_lifecycle()
        || !test_review_regressions()
        || !test_name_max_255()) {
        return 1;
    }
    printf("vfs-storage-fs: all tests passed\n");
    return 0;
}
