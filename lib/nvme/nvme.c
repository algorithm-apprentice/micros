#include "lib/nvme/nvme.h"

static void nvme_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void nvme_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

enum {
    NVME_POLL_LIMIT = 4000000U,
    NVME_CLOCK_POLL_GUARD = 0x40000000U,
    NVME_IO_TIMEOUT_MS = 10000U,
};

static bool nvme_ops_valid(const struct nvme_mmio_ops *ops)
{
    return ops != NULL
        && ops->read32 != NULL
        && ops->write32 != NULL
        && ops->fence != NULL
        && ops->virt_to_phys != NULL;
}

static uint32_t nvme_r32(const struct nvme_mmio_ops *ops, uintptr_t base, uint32_t off)
{
    return ops->read32(ops->context, base, off);
}

static void nvme_w32(
    const struct nvme_mmio_ops *ops, uintptr_t base, uint32_t off, uint32_t val
)
{
    ops->write32(ops->context, base, off, val);
}

static uint64_t nvme_r64(const struct nvme_mmio_ops *ops, uintptr_t base, uint32_t off)
{
    if (ops->read64 != NULL) {
        return ops->read64(ops->context, base, off);
    }
    {
        uint32_t lo = nvme_r32(ops, base, off);
        uint32_t hi = nvme_r32(ops, base, off + 4U);

        return (uint64_t)lo | ((uint64_t)hi << 32);
    }
}

static void nvme_w64(
    const struct nvme_mmio_ops *ops, uintptr_t base, uint32_t off, uint64_t val
)
{
    if (ops->write64 != NULL) {
        ops->write64(ops->context, base, off, val);
        return;
    }
    nvme_w32(ops, base, off, (uint32_t)(val & UINT32_MAX));
    nvme_w32(ops, base, off + 4U, (uint32_t)(val >> 32));
}

static uint32_t nvme_le32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t nvme_le64(const uint8_t *p)
{
    return (uint64_t)nvme_le32(p) | ((uint64_t)nvme_le32(p + 4U) << 32);
}

static void nvme_fail_closed(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops
)
{
    nvme_w32(ops, dev->mmio_base, NVME_REG_CC, 0U);
    ops->fence(ops->context);
    dev->initialized = false;
}

static bool nvme_wait_ready(
    const struct nvme_mmio_ops *ops, uintptr_t base, bool want_ready
)
{
    uint32_t limit = ops->now_ms != NULL ? NVME_CLOCK_POLL_GUARD : NVME_POLL_LIMIT;
    uint64_t start_ms = 0U;
    bool have_start = false;

    for (uint32_t i = 0U; i < limit; ++i) {
        uint32_t csts = nvme_r32(ops, base, NVME_REG_CSTS);

        if (want_ready && (csts & NVME_CSTS_CFS) != 0U) {
            return false;
        }
        if (((csts & NVME_CSTS_RDY) != 0U) == want_ready) {
            return true;
        }
        if (ops->now_ms != NULL && (i & 0x3ffU) == 0x3ffU) {
            uint64_t now = ops->now_ms(ops->context);

            if (!have_start) {
                start_ms = now;
                have_start = true;
            } else if (now >= start_ms && now - start_ms >= NVME_IO_TIMEOUT_MS) {
                return false;
            }
        }
    }
    return false;
}

static uint32_t nvme_sq_doorbell_off(const struct nvme_device *dev, uint32_t qid)
{
    return NVME_REG_DBS + (2U * qid) * dev->doorbell_stride_bytes;
}

static uint32_t nvme_cq_doorbell_off(const struct nvme_device *dev, uint32_t qid)
{
    return NVME_REG_DBS + (2U * qid + 1U) * dev->doorbell_stride_bytes;
}

static bool nvme_submit_and_poll(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops,
    bool is_admin,
    const struct nvme_sqe *cmd
)
{
    struct nvme_sqe *sq = is_admin ? dev->dma->asq : dev->dma->iosq;
    volatile struct nvme_cqe *cq = is_admin ? dev->dma->acq : dev->dma->iocq;
    uint16_t *sq_tail = is_admin ? &dev->asq_tail : &dev->iosq_tail;
    uint16_t *cq_head = is_admin ? &dev->acq_head : &dev->iocq_head;
    uint8_t *cq_phase = is_admin ? &dev->acq_phase : &dev->iocq_phase;
    uint32_t qid = is_admin ? 0U : 1U;
    uint32_t sq_db = nvme_sq_doorbell_off(dev, qid);
    uint32_t cq_db = nvme_cq_doorbell_off(dev, qid);
    uint16_t cid = ++dev->next_cid;
    struct nvme_sqe sqe;
    uint16_t slot = *sq_tail;

    if (cid == 0U) {
        cid = ++dev->next_cid;
    }
    if (sq_db + 4U > dev->bar_length || cq_db + 4U > dev->bar_length) {
        return false;
    }
    nvme_copy(&sqe, cmd, sizeof(sqe));
    sqe.cid = cid;
    nvme_copy(&sq[slot], &sqe, sizeof(sqe));
    *sq_tail = (uint16_t)((slot + 1U) % NVME_QUEUE_DEPTH);

    ops->fence(ops->context);
    nvme_w32(ops, dev->mmio_base, sq_db, (uint32_t)*sq_tail);
    ops->fence(ops->context);

    {
        uint32_t limit = ops->now_ms != NULL ? NVME_CLOCK_POLL_GUARD : NVME_POLL_LIMIT;
        uint64_t start_ms = 0U;
        bool have_start = false;

        for (uint32_t i = 0U; i < limit; ++i) {
            uint16_t status;
            uint16_t got_cid;
            uint8_t phase;

            status = cq[*cq_head].status;
            phase = (uint8_t)(status & 1U);
            if (phase != *cq_phase) {
                if ((i & 0x3ffU) == 0x3ffU) {
                    if ((nvme_r32(ops, dev->mmio_base, NVME_REG_CSTS) & NVME_CSTS_CFS) != 0U) {
                        nvme_fail_closed(dev, ops);
                        return false;
                    }
                    if (ops->now_ms != NULL) {
                        uint64_t now = ops->now_ms(ops->context);

                        if (!have_start) {
                            start_ms = now;
                            have_start = true;
                        } else if (now >= start_ms && now - start_ms >= NVME_IO_TIMEOUT_MS) {
                            nvme_fail_closed(dev, ops);
                            return false;
                        }
                    }
                }
                ops->fence(ops->context);
                continue;
            }
            /* Acquire barrier: order DMA completion/payload writes before reading CQE/bounce. */
            ops->fence(ops->context);
            got_cid = cq[*cq_head].cid;
            /* Release barrier: order CQE reads before returning slot to hardware via CQ doorbell. */
            ops->fence(ops->context);
            *cq_head = (uint16_t)((*cq_head + 1U) % NVME_QUEUE_DEPTH);
            if (*cq_head == 0U) {
                *cq_phase = (uint8_t)(*cq_phase ^ 1U);
            }
            nvme_w32(ops, dev->mmio_base, cq_db, (uint32_t)*cq_head);
            ops->fence(ops->context);
            if (got_cid != cid) {
                nvme_fail_closed(dev, ops);
                return false;
            }
            return ((status >> 1) & 0x7ffU) == 0U;
        }
    }
    nvme_fail_closed(dev, ops);
    return false;
}

static bool nvme_build_prps(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops,
    uint32_t byte_len,
    uint64_t *prp1_out,
    uint64_t *prp2_out
)
{
    uint32_t pages;
    uint64_t pa0;

    if (byte_len == 0U || byte_len > NVME_BOUNCE_BYTES) {
        return false;
    }
    pages = (byte_len + NVME_PAGE_SIZE - 1U) / NVME_PAGE_SIZE;
    pa0 = ops->virt_to_phys(ops->context, &dev->dma->bounce[0]);
    if (pa0 == 0U || (pa0 & (NVME_PAGE_SIZE - 1U)) != 0U) {
        return false;
    }
    *prp1_out = pa0;
    if (pages == 1U) {
        *prp2_out = 0U;
        return true;
    }
    if (pages == 2U) {
        uint64_t pa1 = ops->virt_to_phys(ops->context, &dev->dma->bounce[NVME_PAGE_SIZE]);

        if (pa1 == 0U || (pa1 & (NVME_PAGE_SIZE - 1U)) != 0U) {
            return false;
        }
        *prp2_out = pa1;
        return true;
    }
    {
        uint64_t list_pa = ops->virt_to_phys(ops->context, &dev->dma->prp_list[0]);

        if (list_pa == 0U || (list_pa & (NVME_PAGE_SIZE - 1U)) != 0U) {
            return false;
        }
        for (uint32_t p = 1U; p < pages; ++p) {
            uint64_t pa = ops->virt_to_phys(
                ops->context, &dev->dma->bounce[(size_t)p * NVME_PAGE_SIZE]
            );

            if (pa == 0U || (pa & (NVME_PAGE_SIZE - 1U)) != 0U) {
                return false;
            }
            dev->dma->prp_list[p - 1U] = pa;
        }
        *prp2_out = list_pa;
        return true;
    }
}

bool nvme_init(
    struct nvme_device *dev,
    struct nvme_dma *dma,
    const struct nvme_mmio_ops *ops,
    uintptr_t mmio_base,
    uint32_t bar_length,
    uint32_t irq_source,
    bool use_irq
)
{
    uint64_t cap;
    uint32_t mqes;
    uint32_t dstrd;
    uint32_t mpsmin;
    uint64_t asq_pa;
    uint64_t acq_pa;
    uint64_t iosq_pa;
    uint64_t iocq_pa;
    uint64_t bounce0_pa;
    struct nvme_sqe cmd;
    uint32_t cc;
    uint32_t nn;
    uint8_t flbas;
    uint32_t lbaf;
    uint32_t lbads;
    uint32_t ms;

    if (
        dev == NULL
        || dma == NULL
        || !nvme_ops_valid(ops)
        || mmio_base == 0U
        || bar_length < NVME_REG_DBS + 16U
    ) {
        return false;
    }
    nvme_zero(dev, sizeof(*dev));
    nvme_zero(dma, sizeof(*dma));
    dev->dma = dma;
    dev->mmio_base = mmio_base;
    dev->bar_length = bar_length;
    dev->irq_source = irq_source;
    dev->acq_phase = 1U;
    dev->iocq_phase = 1U;

    cap = nvme_r64(ops, mmio_base, NVME_REG_CAP);
    if (cap == 0U || cap == UINT64_MAX) {
        return false;
    }
    mqes = (uint32_t)(cap & 0xffffU) + 1U;
    dstrd = (uint32_t)((cap >> 32) & 0xfU);
    mpsmin = (uint32_t)((cap >> 48) & 0xfU);
    if (
        mqes < NVME_QUEUE_DEPTH
        || ((cap >> 37) & 1U) == 0U
        || mpsmin != 0U
        || dstrd > 8U
    ) {
        return false;
    }
    dev->max_queue_entries = mqes;
    dev->doorbell_stride_bytes = UINT32_C(4) << dstrd;
    if (nvme_cq_doorbell_off(dev, 1U) + 4U > bar_length) {
        return false;
    }

    asq_pa = ops->virt_to_phys(ops->context, &dma->asq[0]);
    acq_pa = ops->virt_to_phys(ops->context, &dma->acq[0]);
    iosq_pa = ops->virt_to_phys(ops->context, &dma->iosq[0]);
    iocq_pa = ops->virt_to_phys(ops->context, &dma->iocq[0]);
    bounce0_pa = ops->virt_to_phys(ops->context, &dma->bounce[0]);
    if (
        asq_pa == 0U || acq_pa == 0U || iosq_pa == 0U || iocq_pa == 0U || bounce0_pa == 0U
        || ((asq_pa | acq_pa | iosq_pa | iocq_pa | bounce0_pa) & (NVME_PAGE_SIZE - 1U)) != 0U
    ) {
        return false;
    }

    /* 1. Disable controller and wait for CSTS.RDY == 0. */
    nvme_w32(ops, mmio_base, NVME_REG_INTMS, 0xffffffffU);
    nvme_w32(ops, mmio_base, NVME_REG_CC, 0U);
    ops->fence(ops->context);
    if (!nvme_wait_ready(ops, mmio_base, false)) {
        return false;
    }

    /* 2. Configure Admin Submission/Completion Queues and enable controller. */
    nvme_w32(
        ops, mmio_base, NVME_REG_AQA,
        ((uint32_t)(NVME_QUEUE_DEPTH - 1U) << 16) | (uint32_t)(NVME_QUEUE_DEPTH - 1U)
    );
    nvme_w64(ops, mmio_base, NVME_REG_ASQ, asq_pa);
    nvme_w64(ops, mmio_base, NVME_REG_ACQ, acq_pa);
    ops->fence(ops->context);

    cc = NVME_CC_EN | NVME_CC_IOSQES_64B | NVME_CC_IOCQES_16B;
    nvme_w32(ops, mmio_base, NVME_REG_CC, cc);
    ops->fence(ops->context);
    if (!nvme_wait_ready(ops, mmio_base, true)) {
        return false;
    }
    if (use_irq) {
        nvme_w32(ops, mmio_base, NVME_REG_INTMC, 0xffffffffU);
        ops->fence(ops->context);
    }

    /* 3. Identify Controller (CNS = 1). */
    nvme_zero(dma->bounce, NVME_PAGE_SIZE);
    nvme_zero(&cmd, sizeof(cmd));
    cmd.opcode = NVME_ADMIN_IDENTIFY;
    cmd.nsid = 0U;
    cmd.prp1 = bounce0_pa;
    cmd.cdw10 = 1U;
    if (!nvme_submit_and_poll(dev, ops, true, &cmd)) {
        nvme_fail_closed(dev, ops);
        return false;
    }
    nn = nvme_le32(&dma->bounce[516]);
    if (nn == 0U) {
        nvme_fail_closed(dev, ops);
        return false;
    }
    {
        uint8_t mdts = dma->bounce[77];
        uint32_t max_io = NVME_BOUNCE_BYTES;

        if (mdts != 0U && mdts < 16U) {
            uint32_t limit = NVME_PAGE_SIZE << mdts;

            if (limit < max_io) {
                max_io = limit;
            }
        }
        dev->max_io_bytes = max_io;
    }

    /* 4. Identify Namespace 1 (CNS = 0, NSID = 1). */
    nvme_zero(dma->bounce, NVME_PAGE_SIZE);
    nvme_zero(&cmd, sizeof(cmd));
    cmd.opcode = NVME_ADMIN_IDENTIFY;
    cmd.nsid = 1U;
    cmd.prp1 = bounce0_pa;
    cmd.cdw10 = 0U;
    if (!nvme_submit_and_poll(dev, ops, true, &cmd)) {
        nvme_fail_closed(dev, ops);
        return false;
    }
    dev->nsid = 1U;
    dev->lba_count = nvme_le64(&dma->bounce[0]);
    flbas = dma->bounce[26] & 0x0fU;
    lbaf = nvme_le32(&dma->bounce[128U + (size_t)flbas * 4U]);
    ms = lbaf & 0xffffU;
    lbads = (lbaf >> 16) & 0xffU;
    if (dev->lba_count == 0U || ms != 0U || (lbads != 9U && lbads != 12U)) {
        nvme_fail_closed(dev, ops);
        return false;
    }
    dev->lba_size = UINT32_C(1) << lbads;
    if (
        dev->max_io_bytes < dev->lba_size
        || dev->lba_count > UINT64_MAX / (dev->lba_size / BLK_SECTOR_SIZE)
    ) {
        nvme_fail_closed(dev, ops);
        return false;
    }

    /* 5. Create I/O Completion Queue 1 (QID = 1, physically contiguous). */
    nvme_zero(&cmd, sizeof(cmd));
    cmd.opcode = NVME_ADMIN_CREATE_IOCQ;
    cmd.prp1 = iocq_pa;
    cmd.cdw10 = ((uint32_t)(NVME_QUEUE_DEPTH - 1U) << 16) | 1U;
    cmd.cdw11 = (use_irq ? 2U : 0U) | 1U; /* PC=1, IEN=use_irq, IV=0 */
    if (!nvme_submit_and_poll(dev, ops, true, &cmd)) {
        nvme_fail_closed(dev, ops);
        return false;
    }

    /* 6. Create I/O Submission Queue 1 (QID = 1 -> CQID = 1, physically contiguous). */
    nvme_zero(&cmd, sizeof(cmd));
    cmd.opcode = NVME_ADMIN_CREATE_IOSQ;
    cmd.prp1 = iosq_pa;
    cmd.cdw10 = ((uint32_t)(NVME_QUEUE_DEPTH - 1U) << 16) | 1U;
    cmd.cdw11 = (1U << 16) | 1U; /* CQID=1, PC=1 */
    if (!nvme_submit_and_poll(dev, ops, true, &cmd)) {
        nvme_fail_closed(dev, ops);
        return false;
    }

    dev->info.version = BLK_DEVICE_INFO_VERSION;
    dev->info.flags = BLK_INFO_FLAG_FLUSH;
    dev->info.capacity_sectors = dev->lba_count * (dev->lba_size / BLK_SECTOR_SIZE);
    dev->info.sector_size = BLK_SECTOR_SIZE;
    dev->info.max_transfer_sectors = BLK_MAX_TRANSFER_SECTORS;
    dev->info.reserved = 0U;
    dev->initialized = true;
    return true;
}

static bool nvme_io_lba(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops,
    uint8_t opcode,
    uint64_t lba,
    uint32_t nlb
)
{
    struct nvme_sqe cmd;
    uint64_t prp1 = 0U;
    uint64_t prp2 = 0U;
    uint32_t byte_len;

    if (
        nlb == 0U
        || nlb > dev->max_io_bytes / dev->lba_size
        || nlb > dev->lba_count
        || lba > dev->lba_count - nlb
    ) {
        return false;
    }
    byte_len = nlb * dev->lba_size;
    if (!nvme_build_prps(dev, ops, byte_len, &prp1, &prp2)) {
        return false;
    }
    nvme_zero(&cmd, sizeof(cmd));
    cmd.opcode = opcode;
    cmd.nsid = dev->nsid;
    cmd.prp1 = prp1;
    cmd.prp2 = prp2;
    cmd.cdw10 = (uint32_t)(lba & UINT32_MAX);
    cmd.cdw11 = (uint32_t)(lba >> 32);
    cmd.cdw12 = nlb - 1U;
    return nvme_submit_and_poll(dev, ops, false, &cmd);
}

bool nvme_read(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    uint8_t *dst
)
{
    uint32_t spb;

    if (
        dev == NULL
        || !dev->initialized
        || !nvme_ops_valid(ops)
        || dst == NULL
        || sector_count == 0U
        || sector_count > NVME_MAX_TRANSFER_SECTORS
        || sector_lba > dev->info.capacity_sectors
        || sector_count > dev->info.capacity_sectors - sector_lba
    ) {
        return false;
    }
    spb = dev->lba_size / BLK_SECTOR_SIZE;
    if (spb == 1U) {
        uint32_t max_sec = dev->max_io_bytes / BLK_SECTOR_SIZE;
        uint64_t cur_sec = sector_lba;
        uint32_t rem_sec = sector_count;
        uint8_t *out = dst;

        while (rem_sec != 0U) {
            uint32_t take_sec = rem_sec < max_sec ? rem_sec : max_sec;
            size_t byte_len = (size_t)take_sec * BLK_SECTOR_SIZE;

            if (!nvme_io_lba(dev, ops, NVME_CMD_READ, cur_sec, take_sec)) {
                return false;
            }
            nvme_copy(out, dev->dma->bounce, byte_len);
            cur_sec += take_sec;
            rem_sec -= take_sec;
            out += byte_len;
        }
        return true;
    }
    /* Native 4 KiB LBA path (spb == 8): chunked so even unaligned 32-sector reads succeed. */
    {
        uint32_t max_blks = dev->max_io_bytes / dev->lba_size;
        uint64_t cur_sec = sector_lba;
        uint32_t rem_sec = sector_count;
        uint8_t *out = dst;

        while (rem_sec != 0U) {
            uint64_t first_blk = cur_sec / spb;
            uint32_t head_sec = (uint32_t)(cur_sec % spb);
            uint32_t max_sec = max_blks * spb - head_sec;
            uint32_t take_sec = rem_sec < max_sec ? rem_sec : max_sec;
            uint32_t blk_count = (head_sec + take_sec + spb - 1U) / spb;

            if (!nvme_io_lba(dev, ops, NVME_CMD_READ, first_blk, blk_count)) {
                return false;
            }
            nvme_copy(
                out,
                dev->dma->bounce + (size_t)head_sec * BLK_SECTOR_SIZE,
                (size_t)take_sec * BLK_SECTOR_SIZE
            );
            cur_sec += take_sec;
            rem_sec -= take_sec;
            out += (size_t)take_sec * BLK_SECTOR_SIZE;
        }
        return true;
    }
}

bool nvme_write(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    const uint8_t *src
)
{
    uint32_t spb;

    if (
        dev == NULL
        || !dev->initialized
        || !nvme_ops_valid(ops)
        || src == NULL
        || sector_count == 0U
        || sector_count > NVME_MAX_TRANSFER_SECTORS
        || sector_lba > dev->info.capacity_sectors
        || sector_count > dev->info.capacity_sectors - sector_lba
    ) {
        return false;
    }
    spb = dev->lba_size / BLK_SECTOR_SIZE;
    if (spb == 1U) {
        uint32_t max_sec = dev->max_io_bytes / BLK_SECTOR_SIZE;
        uint64_t cur_sec = sector_lba;
        uint32_t rem_sec = sector_count;
        const uint8_t *in = src;

        while (rem_sec != 0U) {
            uint32_t take_sec = rem_sec < max_sec ? rem_sec : max_sec;
            size_t byte_len = (size_t)take_sec * BLK_SECTOR_SIZE;

            nvme_copy(dev->dma->bounce, in, byte_len);
            if (!nvme_io_lba(dev, ops, NVME_CMD_WRITE, cur_sec, take_sec)) {
                return false;
            }
            cur_sec += take_sec;
            rem_sec -= take_sec;
            in += byte_len;
        }
        return true;
    }
    /* Native 4 KiB LBA path (spb == 8): chunked with RMW on partial edge blocks. */
    {
        uint32_t max_blks = dev->max_io_bytes / dev->lba_size;
        uint64_t cur_sec = sector_lba;
        uint32_t rem_sec = sector_count;
        const uint8_t *in = src;

        while (rem_sec != 0U) {
            uint64_t first_blk = cur_sec / spb;
            uint32_t head_sec = (uint32_t)(cur_sec % spb);
            uint32_t max_sec = max_blks * spb - head_sec;
            uint32_t take_sec = rem_sec < max_sec ? rem_sec : max_sec;
            uint32_t blk_count = (head_sec + take_sec + spb - 1U) / spb;
            size_t head_off = (size_t)head_sec * BLK_SECTOR_SIZE;
            size_t byte_len = (size_t)take_sec * BLK_SECTOR_SIZE;

            if (head_off != 0U || (byte_len % dev->lba_size) != 0U) {
                if (!nvme_io_lba(dev, ops, NVME_CMD_READ, first_blk, blk_count)) {
                    return false;
                }
            }
            nvme_copy(dev->dma->bounce + head_off, in, byte_len);
            if (!nvme_io_lba(dev, ops, NVME_CMD_WRITE, first_blk, blk_count)) {
                return false;
            }
            cur_sec += take_sec;
            rem_sec -= take_sec;
            in += byte_len;
        }
        return true;
    }
}

bool nvme_flush(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops
)
{
    struct nvme_sqe cmd;

    if (dev == NULL || !dev->initialized || !nvme_ops_valid(ops)) {
        return false;
    }
    nvme_zero(&cmd, sizeof(cmd));
    cmd.opcode = NVME_CMD_FLUSH;
    cmd.nsid = dev->nsid;
    return nvme_submit_and_poll(dev, ops, false, &cmd);
}
