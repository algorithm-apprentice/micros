#include "lib/xhci/xhci.h"

#define XHCI_POLL_LIMIT 200000U

static void xhci_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static bool xhci_ops_valid(const struct xhci_mmio_ops *ops)
{
    return ops != NULL
        && ops->read32 != NULL
        && ops->write32 != NULL
        && ops->fence != NULL
        && ops->virt_to_phys != NULL;
}

static uint32_t xhci_rd32(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off
)
{
    return ops->read32(ops->context, hc->bar_base, off);
}

static void xhci_wr32(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off,
    uint32_t val
)
{
    ops->write32(ops->context, hc->bar_base, off, val);
    ops->fence(ops->context);
}

static void xhci_wr64(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off,
    uint64_t val
)
{
    xhci_wr32(hc, ops, off, (uint32_t)(val & UINT32_C(0xffffffff)));
    xhci_wr32(hc, ops, off + 4U, (uint32_t)(val >> 32));
}

static uint32_t xhci_op_rd(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off
)
{
    return xhci_rd32(hc, ops, hc->cap_length + off);
}

static void xhci_op_wr(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off,
    uint32_t val
)
{
    xhci_wr32(hc, ops, hc->cap_length + off, val);
}

static void xhci_op_wr64(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off,
    uint64_t val
)
{
    xhci_wr64(hc, ops, hc->cap_length + off, val);
}

static void xhci_ir_wr(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off,
    uint32_t val
)
{
    xhci_wr32(hc, ops, hc->rtsoff + 0x20U + off, val);
}

static void xhci_ir_wr64(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t off,
    uint64_t val
)
{
    xhci_wr64(hc, ops, hc->rtsoff + 0x20U + off, val);
}

static void xhci_ring_db(
    const struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t slot_id,
    uint32_t target
)
{
    ops->fence(ops->context);
    xhci_wr32(hc, ops, hc->dboff + slot_id * 4U, target);
}

static void xhci_put_le32(uint8_t *dst, uint32_t val)
{
    dst[0] = (uint8_t)(val & 0xffU);
    dst[1] = (uint8_t)((val >> 8) & 0xffU);
    dst[2] = (uint8_t)((val >> 16) & 0xffU);
    dst[3] = (uint8_t)((val >> 24) & 0xffU);
}

static void xhci_cmd_push(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint64_t param,
    uint32_t status,
    uint32_t trb_type,
    uint32_t extra_flags
)
{
    struct xhci_trb *ring = hc->dma->cmd_ring;

    /* Reserve final TRB (index XHCI_RING_TRBS - 1) as Link TRB wrapping to index 0. */
    if (hc->cmd_enq >= XHCI_RING_TRBS - 1U) {
        uint64_t ring_pa = ops->virt_to_phys(ops->context, ring);

        ring[XHCI_RING_TRBS - 1U].param = ring_pa;
        ring[XHCI_RING_TRBS - 1U].status = 0U;
        ops->fence(ops->context);
        ring[XHCI_RING_TRBS - 1U].control =
            (XHCI_TRB_LINK << 10) | (1U << 1) | hc->cmd_cycle;
        hc->cmd_enq = 0U;
        hc->cmd_cycle ^= 1U;
    }
    ring[hc->cmd_enq].param = param;
    ring[hc->cmd_enq].status = status;
    ops->fence(ops->context);
    ring[hc->cmd_enq].control = (trb_type << 10) | extra_flags | hc->cmd_cycle;
    ++hc->cmd_enq;
}

static void xhci_ep0_reset(struct xhci_controller *hc)
{
    xhci_zero(hc->dma->ep0_ring, sizeof(hc->dma->ep0_ring));
    hc->ep0_enq = 0U;
    hc->ep0_cycle = 1U;
}

static uint64_t xhci_ep0_push(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint64_t param,
    uint32_t status,
    uint32_t control_no_cycle
)
{
    struct xhci_trb *ring = hc->dma->ep0_ring;
    uint32_t idx;

    if (hc->ep0_enq >= XHCI_RING_TRBS - 1U) {
        uint64_t ring_pa = ops->virt_to_phys(ops->context, ring);

        ring[XHCI_RING_TRBS - 1U].param = ring_pa;
        ring[XHCI_RING_TRBS - 1U].status = 0U;
        ops->fence(ops->context);
        ring[XHCI_RING_TRBS - 1U].control =
            (XHCI_TRB_LINK << 10) | (1U << 1) | hc->ep0_cycle;
        hc->ep0_enq = 0U;
        hc->ep0_cycle ^= 1U;
    }
    idx = hc->ep0_enq;
    ring[idx].param = param;
    ring[idx].status = status;
    ops->fence(ops->context);
    ring[idx].control = control_no_cycle | hc->ep0_cycle;
    ++hc->ep0_enq;
    return ops->virt_to_phys(ops->context, &ring[idx]);
}

static bool xhci_wait_event(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint32_t want_type,
    struct xhci_trb *ev_out
)
{
    volatile struct xhci_trb *ring = hc->dma->event_ring;

    for (uint32_t iter = 0U; iter < XHCI_POLL_LIMIT; ++iter) {
        uint32_t ctrl;

        ops->fence(ops->context);
        ctrl = ring[hc->ev_deq].control;
        if ((ctrl & 1U) == hc->ev_cycle) {
            struct xhci_trb ev;
            uint64_t deq_pa;
            uint32_t trb_type = (ctrl >> 10) & 0x3fU;

            /* Acquire barrier after observing cycle bit before reading param/status. */
            ops->fence(ops->context);
            ev.param = ring[hc->ev_deq].param;
            ev.status = ring[hc->ev_deq].status;
            ev.control = ctrl;

            ++hc->ev_deq;
            if (hc->ev_deq >= XHCI_RING_TRBS) {
                hc->ev_deq = 0U;
                hc->ev_cycle ^= 1U;
            }
            deq_pa = ops->virt_to_phys(ops->context, &hc->dma->event_ring[hc->ev_deq]);
            xhci_ir_wr64(hc, ops, XHCI_IR_ERDP, deq_pa | (1U << 3));
            xhci_ir_wr(hc, ops, XHCI_IR_IMAN, 1U); /* clear IP */
            xhci_op_wr(hc, ops, XHCI_OP_USBSTS, XHCI_USBSTS_EINT);

            if (trb_type == want_type) {
                if (ev_out != NULL) {
                    *ev_out = ev;
                }
                return true;
            }
            /* Skip asynchronous port status change events while awaiting command/transfer. */
            continue;
        }
        if ((iter & 0x3ffU) == 0x3ffU && ops->delay_ms != NULL) {
            ops->delay_ms(ops->context, 1U);
        }
    }
    return false;
}

static void xhci_disable_slot(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint8_t slot_id
)
{
    struct xhci_trb ev;

    if (slot_id == 0U) {
        return;
    }
    xhci_cmd_push(hc, ops, 0U, 0U, XHCI_TRB_CMD_DISABLE_SLOT, ((uint32_t)slot_id << 24));
    xhci_ring_db(hc, ops, 0U, 0U);
    (void)xhci_wait_event(hc, ops, XHCI_TRB_EV_CMD_COMPLETE, &ev);
    hc->dma->dcbaa[slot_id] = 0U;
}

static bool xhci_ctrl_in(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint8_t slot_id,
    uint8_t bm_req_type,
    uint8_t b_request,
    uint16_t w_value,
    uint16_t w_index,
    uint16_t w_length,
    uint32_t *got_len_out
)
{
    uint64_t setup_pkt;
    uint64_t data_pa;
    uint64_t setup_trb_pa;
    uint64_t data_trb_pa;
    uint64_t status_trb_pa;
    uint32_t actual = (uint32_t)w_length;

    if (w_length == 0U || w_length > sizeof(hc->dma->ctrl_buf)) {
        return false;
    }
    xhci_zero(hc->dma->ctrl_buf, w_length);
    data_pa = ops->virt_to_phys(ops->context, hc->dma->ctrl_buf);
    if (data_pa == 0U) {
        return false;
    }

    setup_pkt = (uint64_t)bm_req_type
        | ((uint64_t)b_request << 8)
        | ((uint64_t)w_value << 16)
        | ((uint64_t)w_index << 32)
        | ((uint64_t)w_length << 48);

    /* Setup Stage: IDT=1 (bit 6), TRT=3 (IN Data Stage, bits 17:16) */
    setup_trb_pa = xhci_ep0_push(
        hc, ops, setup_pkt, 8U,
        (XHCI_TRB_SETUP_STAGE << 10) | (1U << 6) | (3U << 16)
    );
    /* Data Stage: DIR=IN (bit 16 = 1), ISP=1 (bit 2) to report exact short-packet residue */
    data_trb_pa = xhci_ep0_push(
        hc, ops, data_pa, (uint32_t)w_length,
        (XHCI_TRB_DATA_STAGE << 10) | (1U << 16) | (1U << 2)
    );
    /* Status Stage: DIR=OUT (bit 16 = 0), IOC=1 (bit 5) */
    status_trb_pa = xhci_ep0_push(
        hc, ops, 0U, 0U,
        (XHCI_TRB_STATUS_STAGE << 10) | (1U << 5)
    );
    if (setup_trb_pa == 0U || data_trb_pa == 0U || status_trb_pa == 0U) {
        return false;
    }

    xhci_ring_db(hc, ops, slot_id, 1U); /* DCI 1 = Control EP0 */
    /*
     * Per xHCI 1.1 Sections 4.10.1.1 & 4.11.2.2: on a short packet, hardware emits
     * a Data Stage SHORT_PACKET event (with actual residue) followed by the Status
     * Stage IOC SUCCESS event. Drain both and match slot_id + TRB PA cleanly.
     */
    for (uint32_t ev_i = 0U; ev_i < 4U; ++ev_i) {
        struct xhci_trb ev;
        uint8_t ev_slot;
        uint32_t cc;
        uint32_t residue;

        if (!xhci_wait_event(hc, ops, XHCI_TRB_EV_TRANSFER, &ev)) {
            return false;
        }
        ev_slot = (uint8_t)((ev.control >> 24) & 0xffU);
        if (ev_slot != slot_id) {
            continue;
        }
        cc = (ev.status >> 24) & 0xffU;
        residue = ev.status & 0xffffffU;
        if (ev.param == data_trb_pa) {
            if (cc == XHCI_CC_SHORT_PACKET) {
                actual = residue <= (uint32_t)w_length ? ((uint32_t)w_length - residue) : 0U;
                continue;
            }
            if (cc == XHCI_CC_SUCCESS) {
                actual = (uint32_t)w_length;
                continue;
            }
            return false;
        }
        if (ev.param == status_trb_pa) {
            if (cc != XHCI_CC_SUCCESS) {
                return false;
            }
            ops->fence(ops->context);
            if (got_len_out != NULL) {
                *got_len_out = actual;
            }
            return true;
        }
        if (cc != XHCI_CC_SUCCESS && cc != XHCI_CC_SHORT_PACKET) {
            return false;
        }
    }
    return false;
}

static void xhci_read_usb_string(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops,
    uint8_t slot_id,
    uint8_t str_index,
    char dst[XHCI_STR_MAX]
)
{
    uint32_t got = 0U;
    uint8_t desc_len;
    size_t out_pos = 0U;

    dst[0] = '\0';
    if (str_index == 0U) {
        return;
    }
    /* Descriptor Type 3 = STRING, LangID 0x0409 (en-US) */
    if (!xhci_ctrl_in(hc, ops, slot_id, 0x80U, 0x06U, (uint16_t)(0x0300U | str_index), 0x0409U, 128U, &got)) {
        return;
    }
    if (got < 4U || hc->dma->ctrl_buf[1] != 0x03U) {
        return;
    }
    desc_len = hc->dma->ctrl_buf[0];
    if ((uint32_t)desc_len > got) {
        desc_len = (uint8_t)got;
    }
    for (uint32_t off = 2U; off + 1U < (uint32_t)desc_len && out_pos + 1U < XHCI_STR_MAX; off += 2U) {
        uint8_t lo = hc->dma->ctrl_buf[off];
        uint8_t hi = hc->dma->ctrl_buf[off + 1U];

        if (hi == 0U && lo >= 0x20U && lo < 0x7fU) {
            dst[out_pos++] = (char)lo;
        }
    }
    dst[out_pos] = '\0';
}

bool xhci_init(
    struct xhci_controller *hc,
    struct xhci_dma *dma,
    const struct xhci_mmio_ops *ops,
    uintptr_t bar_base,
    uint32_t bar_size
)
{
    uint32_t cap0;
    uint32_t hcs1;
    uint32_t hcs2;
    uint32_t hcc1;
    uint32_t max_sp;
    uint64_t dcbaa_pa;
    uint64_t cmd_pa;
    uint64_t ev_pa;
    uint64_t erst_pa;
    uint32_t slots_en;

    if (hc == NULL || dma == NULL || !xhci_ops_valid(ops) || bar_base == 0U || bar_size < 0x1000U) {
        return false;
    }
    xhci_zero(hc, sizeof(*hc));
    xhci_zero(dma, sizeof(*dma));
    hc->bar_base = bar_base;
    hc->bar_size = bar_size;
    hc->dma = dma;

    cap0 = xhci_rd32(hc, ops, XHCI_CAP_CAPLENGTH);
    hc->cap_length = cap0 & 0xffU;
    hc->hci_version = (uint16_t)((cap0 >> 16) & 0xffffU);
    hcs1 = xhci_rd32(hc, ops, XHCI_CAP_HCSPARAMS1);
    hcs2 = xhci_rd32(hc, ops, XHCI_CAP_HCSPARAMS2);
    hcc1 = xhci_rd32(hc, ops, XHCI_CAP_HCCPARAMS1);
    hc->dboff = xhci_rd32(hc, ops, XHCI_CAP_DBOFF) & ~UINT32_C(0x3);
    hc->rtsoff = xhci_rd32(hc, ops, XHCI_CAP_RTSOFF) & ~UINT32_C(0x1f);

    hc->max_slots = (uint8_t)(hcs1 & 0xffU);
    hc->max_ports = (uint8_t)((hcs1 >> 24) & 0xffU);
    hc->ctx_size = ((hcc1 & (1U << 2)) != 0U) ? 64U : 32U;

    if (
        hc->cap_length < 0x20U
        || (uint64_t)hc->cap_length + 0x400U > (uint64_t)bar_size
        || (uint64_t)hc->dboff + 8U > (uint64_t)bar_size
        || (uint64_t)hc->rtsoff + 0x40U > (uint64_t)bar_size
        || hc->max_slots == 0U
        || hc->max_ports == 0U
    ) {
        return false;
    }

    /* 0. Wait for Controller Not Ready (CNR == 0) before accessing operational registers. */
    {
        bool cnr_clear = false;

        for (uint32_t i = 0U; i < XHCI_POLL_LIMIT; ++i) {
            if ((xhci_op_rd(hc, ops, XHCI_OP_USBSTS) & XHCI_USBSTS_CNR) == 0U) {
                cnr_clear = true;
                break;
            }
            if ((i & 0x3ffU) == 0x3ffU && ops->delay_ms != NULL) {
                ops->delay_ms(ops->context, 1U);
            }
        }
        if (!cnr_clear) {
            return false;
        }
    }

    /* 1. Halt controller and require HCH == 1 before asserting HCRST (xHCI 1.1 Section 5.4.1). */
    xhci_op_wr(hc, ops, XHCI_OP_USBCMD, 0U);
    {
        bool halted = false;

        for (uint32_t i = 0U; i < XHCI_POLL_LIMIT; ++i) {
            if ((xhci_op_rd(hc, ops, XHCI_OP_USBSTS) & XHCI_USBSTS_HCH) != 0U) {
                halted = true;
                break;
            }
            if ((i & 0x3ffU) == 0x3ffU && ops->delay_ms != NULL) {
                ops->delay_ms(ops->context, 1U);
            }
        }
        if (!halted) {
            return false;
        }
    }

    /* 2. Host Controller Reset (HCRST) and wait for HCRST == 0 and CNR == 0. */
    xhci_op_wr(hc, ops, XHCI_OP_USBCMD, XHCI_USBCMD_HCRST);
    {
        bool ready = false;

        for (uint32_t i = 0U; i < XHCI_POLL_LIMIT; ++i) {
            uint32_t cmd = xhci_op_rd(hc, ops, XHCI_OP_USBCMD);
            uint32_t sts = xhci_op_rd(hc, ops, XHCI_OP_USBSTS);

            if ((cmd & XHCI_USBCMD_HCRST) == 0U && (sts & XHCI_USBSTS_CNR) == 0U) {
                ready = true;
                break;
            }
            if ((i & 0x3ffU) == 0x3ffU && ops->delay_ms != NULL) {
                ops->delay_ms(ops->context, 1U);
            }
        }
        if (!ready) {
            return false;
        }
    }

    /* 3. Program MaxSlotsEn (bounded by doorbell aperture) and optional scratchpad buffers. */
    {
        uint32_t max_db_slots = (bar_size - hc->dboff) / 4U - 1U;

        slots_en = hc->max_slots > 32U ? 32U : hc->max_slots;
        if (slots_en > max_db_slots) {
            slots_en = max_db_slots;
        }
        if (slots_en == 0U) {
            return false;
        }
        hc->max_slots = (uint8_t)slots_en;
    }
    xhci_op_wr(hc, ops, XHCI_OP_CONFIG, slots_en);
    xhci_op_wr(hc, ops, XHCI_OP_DNCTRL, 0U);

    max_sp = (((hcs2 >> 21) & 0x1fU) << 5) | ((hcs2 >> 27) & 0x1fU);
    if (max_sp > XHCI_MAX_SCRATCHPADS) {
        return false;
    }
    if (max_sp > 0U) {
        for (uint32_t s = 0U; s < max_sp; ++s) {
            dma->scratch_arr[s] = ops->virt_to_phys(ops->context, dma->scratchpad[s]);
            if (dma->scratch_arr[s] == 0U) {
                return false;
            }
        }
        dma->dcbaa[0] = ops->virt_to_phys(ops->context, dma->scratch_arr);
    }

    dcbaa_pa = ops->virt_to_phys(ops->context, dma->dcbaa);
    cmd_pa = ops->virt_to_phys(ops->context, dma->cmd_ring);
    ev_pa = ops->virt_to_phys(ops->context, dma->event_ring);
    erst_pa = ops->virt_to_phys(ops->context, dma->erst);
    if (dcbaa_pa == 0U || cmd_pa == 0U || ev_pa == 0U || erst_pa == 0U) {
        return false;
    }

    /* 4. Program DCBAAP, Command Ring (RCS=1), and Interrupter 0 Event Ring. */
    hc->cmd_enq = 0U;
    hc->cmd_cycle = 1U;
    hc->ev_deq = 0U;
    hc->ev_cycle = 1U;

    xhci_op_wr64(hc, ops, XHCI_OP_DCBAAP, dcbaa_pa);
    xhci_op_wr64(hc, ops, XHCI_OP_CRCR, cmd_pa | 1U);

    dma->erst[0].ring_base = ev_pa;
    dma->erst[0].ring_size = XHCI_RING_TRBS;
    dma->erst[0].reserved = 0U;
    ops->fence(ops->context);

    xhci_ir_wr(hc, ops, XHCI_IR_ERSTSZ, 1U);
    xhci_ir_wr64(hc, ops, XHCI_IR_ERDP, ev_pa);
    xhci_ir_wr64(hc, ops, XHCI_IR_ERSTBA, erst_pa);
    xhci_ir_wr(hc, ops, XHCI_IR_IMAN, 1U); /* clear pending, keep IE=0 for polling */

    /* 5. Start host controller (USBCMD.RS = 1) and wait for HCH == 0. */
    xhci_op_wr(hc, ops, XHCI_OP_USBCMD, XHCI_USBCMD_RS);
    for (uint32_t i = 0U; i < XHCI_POLL_LIMIT; ++i) {
        if ((xhci_op_rd(hc, ops, XHCI_OP_USBSTS) & XHCI_USBSTS_HCH) == 0U) {
            hc->initialized = true;
            return true;
        }
        if ((i & 0x3ffU) == 0x3ffU && ops->delay_ms != NULL) {
            ops->delay_ms(ops->context, 1U);
        }
    }
    xhci_op_wr(hc, ops, XHCI_OP_USBCMD, 0U);
    return false;
}

static uint32_t xhci_default_ep0_mps(uint8_t speed)
{
    if (speed == XHCI_SPEED_LOW || speed == XHCI_SPEED_FULL) {
        return 8U;
    }
    if (speed == XHCI_SPEED_HIGH) {
        return 64U;
    }
    return 512U;
}

size_t xhci_enumerate_ports(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops
)
{
    bool is_rescan;

    if (hc == NULL || !hc->initialized || !xhci_ops_valid(ops)) {
        return 0U;
    }
    is_rescan = (hc->device_count > 0U);
    /* Release previously allocated slots before rescanning to prevent slot leaks. */
    for (size_t i = 0U; i < hc->device_count; ++i) {
        xhci_disable_slot(hc, ops, hc->devices[i].slot_id);
    }
    hc->device_count = 0U;
    xhci_zero(hc->devices, sizeof(hc->devices));

    for (uint8_t p = 0U; p < hc->max_ports && hc->device_count < XHCI_MAX_DEVICES; ++p) {
        uint32_t port_off = XHCI_OP_PORTSC_BASE + (uint32_t)p * XHCI_OP_PORTSC_STRIDE;
        uint32_t portsc;
        uint8_t speed;
        struct xhci_trb ev;
        uint8_t slot_id;
        uint32_t csz = hc->ctx_size;
        uint8_t *ictx = hc->dma->input_ctx;
        uint8_t *octx;
        uint64_t octx_pa;
        uint64_t ictx_pa;
        uint64_t ep0_pa;
        uint32_t mps;
        uint32_t got = 0U;
        struct xhci_usb_device *udev;

        if ((uint64_t)hc->cap_length + (uint64_t)port_off + 4U > (uint64_t)hc->bar_size) {
            break;
        }
        portsc = xhci_op_rd(hc, ops, port_off);
        if ((portsc & XHCI_PORTSC_CCS) == 0U) {
            continue;
        }
        /* Reset connected port if not yet enabled or on rescan (returns device to Default state). */
        if ((portsc & XHCI_PORTSC_PED) == 0U || is_rescan) {
            xhci_op_wr(hc, ops, port_off, XHCI_PORTSC_PP | XHCI_PORTSC_PR | XHCI_PORTSC_W1C_MASK);
            for (uint32_t i = 0U; i < XHCI_POLL_LIMIT; ++i) {
                portsc = xhci_op_rd(hc, ops, port_off);
                if ((portsc & XHCI_PORTSC_PR) == 0U && (portsc & XHCI_PORTSC_PED) != 0U) {
                    break;
                }
                if ((i & 0x3ffU) == 0x3ffU && ops->delay_ms != NULL) {
                    ops->delay_ms(ops->context, 1U);
                }
            }
            if ((portsc & XHCI_PORTSC_PED) == 0U) {
                continue;
            }
            xhci_op_wr(hc, ops, port_off, XHCI_PORTSC_PP | XHCI_PORTSC_W1C_MASK);
        }
        speed = (uint8_t)((portsc >> 10) & 0x0fU);
        if (speed == 0U) {
            continue;
        }

        /* 1. ENABLE_SLOT command */
        xhci_cmd_push(hc, ops, 0U, 0U, XHCI_TRB_CMD_ENABLE_SLOT, 0U);
        xhci_ring_db(hc, ops, 0U, 0U);
        if (!xhci_wait_event(hc, ops, XHCI_TRB_EV_CMD_COMPLETE, &ev)) {
            continue;
        }
        if (((ev.status >> 24) & 0xffU) != XHCI_CC_SUCCESS) {
            continue;
        }
        slot_id = (uint8_t)((ev.control >> 24) & 0xffU);
        if (
            slot_id == 0U
            || slot_id > hc->max_slots
            || (uint64_t)hc->dboff + (uint64_t)slot_id * 4U + 4U > (uint64_t)hc->bar_size
        ) {
            if (slot_id != 0U) {
                xhci_disable_slot(hc, ops, slot_id);
            }
            continue;
        }

        /* 2. Build Input Context & Output Device Context for ADDRESS_DEVICE */
        octx = hc->dma->dev_ctx[hc->device_count];
        xhci_zero(octx, 2048U);
        xhci_zero(ictx, 2048U);
        xhci_ep0_reset(hc);

        octx_pa = ops->virt_to_phys(ops->context, octx);
        ictx_pa = ops->virt_to_phys(ops->context, ictx);
        ep0_pa = ops->virt_to_phys(ops->context, hc->dma->ep0_ring);
        if (octx_pa == 0U || ictx_pa == 0U || ep0_pa == 0U) {
            xhci_disable_slot(hc, ops, slot_id);
            continue;
        }
        hc->dma->dcbaa[slot_id] = octx_pa;

        /* Input Control Context: Add Slot (bit 0) + EP0 (bit 1) */
        xhci_put_le32(&ictx[4], (1U << 0) | (1U << 1));
        /* Slot Context: Speed[23:20], Context Entries = 1 [31:27], Root Hub Port [23:16] (1-based) */
        xhci_put_le32(&ictx[csz + 0U], ((uint32_t)speed << 20) | (1U << 27));
        xhci_put_le32(&ictx[csz + 4U], ((uint32_t)(p + 1U)) << 16);
        /* EP0 Context: CErr=3 [2:1], EP Type=4 (Control) [5:3], MaxPacketSize [31:16] */
        mps = xhci_default_ep0_mps(speed);
        xhci_put_le32(&ictx[2U * csz + 4U], (3U << 1) | (4U << 3) | (mps << 16));
        xhci_put_le32(&ictx[2U * csz + 8U], (uint32_t)(ep0_pa & ~UINT64_C(0xf)) | 1U);
        xhci_put_le32(&ictx[2U * csz + 12U], (uint32_t)(ep0_pa >> 32));
        xhci_put_le32(&ictx[2U * csz + 16U], 8U);
        ops->fence(ops->context);

        xhci_cmd_push(hc, ops, ictx_pa, 0U, XHCI_TRB_CMD_ADDRESS_DEV, ((uint32_t)slot_id << 24));
        xhci_ring_db(hc, ops, 0U, 0U);
        if (!xhci_wait_event(hc, ops, XHCI_TRB_EV_CMD_COMPLETE, &ev)) {
            xhci_disable_slot(hc, ops, slot_id);
            continue;
        }
        if (((ev.status >> 24) & 0xffU) != XHCI_CC_SUCCESS) {
            xhci_disable_slot(hc, ops, slot_id);
            continue;
        }

        /* 3. GET_DESCRIPTOR (DEVICE, 18 bytes) */
        if (!xhci_ctrl_in(hc, ops, slot_id, 0x80U, 0x06U, 0x0100U, 0U, 18U, &got) || got < 18U) {
            xhci_disable_slot(hc, ops, slot_id);
            continue;
        }
        udev = &hc->devices[hc->device_count];
        xhci_zero(udev, sizeof(*udev));
        udev->port_num = (uint8_t)(p + 1U);
        udev->slot_id = slot_id;
        udev->speed = speed;
        udev->bcd_usb = (uint16_t)hc->dma->ctrl_buf[2] | ((uint16_t)hc->dma->ctrl_buf[3] << 8);
        udev->dev_class = hc->dma->ctrl_buf[4];
        udev->dev_subclass = hc->dma->ctrl_buf[5];
        udev->dev_proto = hc->dma->ctrl_buf[6];
        udev->vendor_id = (uint16_t)hc->dma->ctrl_buf[8] | ((uint16_t)hc->dma->ctrl_buf[9] << 8);
        udev->product_id = (uint16_t)hc->dma->ctrl_buf[10] | ((uint16_t)hc->dma->ctrl_buf[11] << 8);
        {
            uint8_t i_mfg = hc->dma->ctrl_buf[14];
            uint8_t i_prod = hc->dma->ctrl_buf[15];

            /* 4. GET_DESCRIPTOR (CONFIGURATION, first 64 bytes) to read Interface 0 class */
            if (xhci_ctrl_in(hc, ops, slot_id, 0x80U, 0x06U, 0x0200U, 0U, 64U, &got) && got >= 9U) {
                uint32_t total = (uint32_t)hc->dma->ctrl_buf[2]
                    | ((uint32_t)hc->dma->ctrl_buf[3] << 8);
                uint32_t limit = (total >= 9U && total < got) ? total : got;
                uint32_t off = 0U;

                while (off + 2U <= limit) {
                    uint8_t dlen = hc->dma->ctrl_buf[off];
                    uint8_t dtype = hc->dma->ctrl_buf[off + 1U];

                    if (dlen < 2U || off + dlen > limit) {
                        break;
                    }
                    if (dtype == 0x04U && dlen >= 9U) { /* Interface descriptor */
                        udev->iface_class = hc->dma->ctrl_buf[off + 5U];
                        udev->iface_subclass = hc->dma->ctrl_buf[off + 6U];
                        udev->iface_proto = hc->dma->ctrl_buf[off + 7U];
                        break;
                    }
                    off += dlen;
                }
            }
            /* 5. Read ASCII manufacturer & product strings */
            xhci_read_usb_string(hc, ops, slot_id, i_mfg, udev->manufacturer);
            xhci_read_usb_string(hc, ops, slot_id, i_prod, udev->product);
        }
        ++hc->device_count;
    }
    return hc->device_count;
}

void xhci_quiesce(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops
)
{
    if (hc == NULL || !hc->initialized || !xhci_ops_valid(ops)) {
        return;
    }
    xhci_op_wr(hc, ops, XHCI_OP_USBCMD, 0U);
    for (uint32_t i = 0U; i < 10000U; ++i) {
        if ((xhci_op_rd(hc, ops, XHCI_OP_USBSTS) & XHCI_USBSTS_HCH) != 0U) {
            break;
        }
    }
    hc->initialized = false;
}

const char *xhci_speed_name(uint8_t speed)
{
    switch (speed) {
    case XHCI_SPEED_LOW: return "1.5M (Low)";
    case XHCI_SPEED_FULL: return "12M (Full)";
    case XHCI_SPEED_HIGH: return "480M (High)";
    case XHCI_SPEED_SUPER: return "5000M (Super)";
    default: return "unknown";
    }
}

const char *xhci_usb_class_name(uint8_t cls, uint8_t sub, uint8_t proto)
{
    if (cls == 0x03U) {
        if (sub == 0x01U && proto == 0x01U) {
            return "HID Keyboard";
        }
        if (sub == 0x01U && proto == 0x02U) {
            return "HID Mouse";
        }
        return "HID";
    }
    if (cls == 0x08U) {
        return "Mass Storage";
    }
    if (cls == 0x09U) {
        return "Hub";
    }
    if (cls == 0x02U) {
        return "Communications";
    }
    return "USB Device";
}
