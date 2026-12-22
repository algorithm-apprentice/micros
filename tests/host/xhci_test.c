#include "lib/xhci/xhci.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "xhci_test FAIL at %s:%d: %s\n",                   \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct mock_xhci {
    uint32_t usbcmd;
    uint32_t usbsts;
    uint32_t config;
    uint32_t portsc[2];
    uint64_t dcbaap;
    uint64_t crcr;
    uint64_t erstba;
    uint64_t erdp;
    uint32_t cmd_deq;
    uint32_t cmd_cycle;
    uint32_t ev_enq;
    uint32_t ev_cycle;
    uint32_t ep0_deq;
    uint32_t port0_resets;
    uint32_t active_slots;
    uint32_t disable_calls;
    bool truncate_dev_desc;
    bool saw_isp_on_data;
    struct xhci_dma *dma;
};

static uint64_t mock_v2p(void *ctx, const void *va_ptr)
{
    struct mock_xhci *m = (struct mock_xhci *)ctx;
    uintptr_t base = (uintptr_t)m->dma;
    uintptr_t va = (uintptr_t)va_ptr;

    if (va < base || va >= base + sizeof(*m->dma)) {
        return 0U;
    }
    return UINT64_C(0x8a000000) + (uint64_t)(va - base);
}

static void *mock_p2v(struct mock_xhci *m, uint64_t pa)
{
    if (pa < UINT64_C(0x8a000000) || pa >= UINT64_C(0x8a000000) + sizeof(*m->dma)) {
        return NULL;
    }
    return (uint8_t *)m->dma + (size_t)(pa - UINT64_C(0x8a000000));
}

static void mock_fence(void *ctx) { (void)ctx; }
static void mock_delay(void *ctx, uint32_t ms) { (void)ctx; (void)ms; }

static void mock_push_event(
    struct mock_xhci *m,
    uint64_t param,
    uint32_t status,
    uint32_t type,
    uint8_t slot
)
{
    struct xhci_trb *ev = &m->dma->event_ring[m->ev_enq];

    ev->param = param;
    ev->status = status;
    ev->control = (type << 10) | ((uint32_t)slot << 24) | m->ev_cycle;
    ++m->ev_enq;
    if (m->ev_enq >= XHCI_RING_TRBS) {
        m->ev_enq = 0U;
        m->ev_cycle ^= 1U;
    }
}

static struct xhci_trb *mock_next_cmd(struct mock_xhci *m)
{
    for (uint32_t guard = 0U; guard < 2U; ++guard) {
        struct xhci_trb *trb = &m->dma->cmd_ring[m->cmd_deq];
        uint32_t t = (trb->control >> 10) & 0x3fU;

        if ((trb->control & 1U) != m->cmd_cycle) {
            return NULL;
        }
        if (t == XHCI_TRB_LINK) {
            if ((trb->control & (1U << 1)) != 0U) {
                m->cmd_cycle ^= 1U;
            }
            m->cmd_deq = 0U;
            continue;
        }
        ++m->cmd_deq;
        return trb;
    }
    return NULL;
}

static uint32_t mock_rd32(void *ctx, uintptr_t base, uint32_t off)
{
    struct mock_xhci *m = (struct mock_xhci *)ctx;
    (void)base;
    if (off == XHCI_CAP_CAPLENGTH) return 0x01000040U; /* HCI 1.0, CAPLENGTH=0x40 */
    if (off == XHCI_CAP_HCSPARAMS1) return (2U << 24) | (1U << 8) | 16U; /* 2 ports, 16 slots */
    if (off == XHCI_CAP_HCSPARAMS2) return (2U << 27); /* 2 scratchpads */
    if (off == XHCI_CAP_HCCPARAMS1) return 0U; /* 32-byte contexts */
    if (off == XHCI_CAP_DBOFF) return 0x2000U;
    if (off == XHCI_CAP_RTSOFF) return 0x1000U;
    if (off == 0x40U + XHCI_OP_USBCMD) return m->usbcmd;
    if (off == 0x40U + XHCI_OP_USBSTS) return m->usbsts;
    if (off == 0x40U + XHCI_OP_PORTSC_BASE) return m->portsc[0];
    if (off == 0x40U + XHCI_OP_PORTSC_BASE + 0x10U) return m->portsc[1];
    return 0U;
}

static void mock_wr32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct mock_xhci *m = (struct mock_xhci *)ctx;
    (void)base;
    if (off == 0x40U + XHCI_OP_USBCMD) {
        if ((val & XHCI_USBCMD_HCRST) != 0U) {
            m->usbcmd = 0U;
            m->usbsts = XHCI_USBSTS_HCH;
            m->cmd_deq = 0U;
            m->cmd_cycle = 1U;
            m->ev_enq = 0U;
            m->ev_cycle = 1U;
            return;
        }
        m->usbcmd = val;
        m->usbsts = (val & XHCI_USBCMD_RS) != 0U ? 0U : XHCI_USBSTS_HCH;
    } else if (off == 0x40U + XHCI_OP_CONFIG) {
        m->config = val;
    } else if (off == 0x40U + XHCI_OP_DCBAAP) {
        m->dcbaap = (m->dcbaap & UINT64_C(0xffffffff00000000)) | val;
    } else if (off == 0x40U + XHCI_OP_DCBAAP + 4U) {
        m->dcbaap = (m->dcbaap & UINT64_C(0xffffffff)) | ((uint64_t)val << 32);
    } else if (off == 0x40U + XHCI_OP_PORTSC_BASE) {
        if ((val & XHCI_PORTSC_PR) != 0U) {
            ++m->port0_resets;
            m->portsc[0] = XHCI_PORTSC_CCS | XHCI_PORTSC_PED | XHCI_PORTSC_PP | (XHCI_SPEED_FULL << 10);
        }
    } else if (off == 0x2000U) {
        /* Command Ring Doorbell */
        struct xhci_trb *trb = mock_next_cmd(m);
        uint32_t t;

        if (trb == NULL) {
            return;
        }
        t = (trb->control >> 10) & 0x3fU;
        if (t == XHCI_TRB_CMD_ENABLE_SLOT) {
            ++m->active_slots;
            mock_push_event(m, 0U, XHCI_CC_SUCCESS << 24, XHCI_TRB_EV_CMD_COMPLETE, 1U);
        } else if (t == XHCI_TRB_CMD_DISABLE_SLOT) {
            if (m->active_slots > 0U) {
                --m->active_slots;
            }
            ++m->disable_calls;
            mock_push_event(m, 0U, XHCI_CC_SUCCESS << 24, XHCI_TRB_EV_CMD_COMPLETE,
                            (uint8_t)((trb->control >> 24) & 0xffU));
        } else if (t == XHCI_TRB_CMD_ADDRESS_DEV) {
            m->ep0_deq = 0U;
            mock_push_event(m, 0U, XHCI_CC_SUCCESS << 24, XHCI_TRB_EV_CMD_COMPLETE, 1U);
        }
    } else if (off == 0x2004U && val == 1U) {
        /* Slot 1 EP0 Doorbell: emit authentic xHCI 1.1 Data Stage SHORT_PACKET + Status Stage SUCCESS */
        struct xhci_trb *setup = &m->dma->ep0_ring[m->ep0_deq];
        struct xhci_trb *data = &m->dma->ep0_ring[m->ep0_deq + 1U];
        struct xhci_trb *status = &m->dma->ep0_ring[m->ep0_deq + 2U];
        uint64_t data_trb_pa = mock_v2p(m, data);
        uint64_t status_trb_pa = mock_v2p(m, status);
        uint16_t wval = (uint16_t)((setup->param >> 16) & 0xffffU);
        uint8_t *buf = (uint8_t *)mock_p2v(m, data->param);

        if ((data->control & (1U << 2)) != 0U) {
            m->saw_isp_on_data = true;
        }
        m->ep0_deq += 3U;
        if (wval == 0x0100U && buf != NULL) {
            if (m->truncate_dev_desc) {
                /* Short 8-byte truncated device descriptor -> ISP Data Stage event + Status Stage event */
                memset(buf, 0, 8U);
                buf[0] = 8U; buf[1] = 1U;
                mock_push_event(m, data_trb_pa, (XHCI_CC_SHORT_PACKET << 24) | (18U - 8U),
                                XHCI_TRB_EV_TRANSFER, 1U);
                mock_push_event(m, status_trb_pa, XHCI_CC_SUCCESS << 24,
                                XHCI_TRB_EV_TRANSFER, 1U);
            } else {
                memset(buf, 0, 18U);
                buf[0] = 18U; buf[1] = 1U;
                buf[2] = 0x00U; buf[3] = 0x02U; /* USB 2.00 */
                buf[8] = 0x27U; buf[9] = 0x06U; /* QEMU vendor 0x0627 */
                buf[10] = 0x01U; buf[11] = 0x00U; /* Keyboard 0x0001 */
                buf[14] = 1U; buf[15] = 2U;
                mock_push_event(m, status_trb_pa, XHCI_CC_SUCCESS << 24,
                                XHCI_TRB_EV_TRANSFER, 1U);
            }
        } else if (wval == 0x0200U && buf != NULL) {
            /* Config (9 B) + HID Keyboard Interface (9 B) -> short packet on 64-byte request */
            memset(buf, 0, 18U);
            buf[0] = 9U; buf[1] = 2U; buf[2] = 18U;
            buf[9] = 9U; buf[10] = 4U;
            buf[14] = 0x03U; buf[15] = 0x01U; buf[16] = 0x01U;
            mock_push_event(m, data_trb_pa, (XHCI_CC_SHORT_PACKET << 24) | (64U - 18U),
                            XHCI_TRB_EV_TRANSFER, 1U);
            mock_push_event(m, status_trb_pa, XHCI_CC_SUCCESS << 24,
                            XHCI_TRB_EV_TRANSFER, 1U);
        } else if (wval == 0x0301U && buf != NULL) {
            const char *s = "QEMU";
            buf[0] = 10U; buf[1] = 3U;
            for (size_t i = 0U; i < 4U; ++i) { buf[2U + i * 2U] = (uint8_t)s[i]; buf[3U + i * 2U] = 0U; }
            mock_push_event(m, data_trb_pa, (XHCI_CC_SHORT_PACKET << 24) | (128U - 10U),
                            XHCI_TRB_EV_TRANSFER, 1U);
            mock_push_event(m, status_trb_pa, XHCI_CC_SUCCESS << 24,
                            XHCI_TRB_EV_TRANSFER, 1U);
        } else if (wval == 0x0302U && buf != NULL) {
            const char *s = "USB KBD";
            buf[0] = 16U; buf[1] = 3U;
            for (size_t i = 0U; i < 7U; ++i) { buf[2U + i * 2U] = (uint8_t)s[i]; buf[3U + i * 2U] = 0U; }
            mock_push_event(m, data_trb_pa, (XHCI_CC_SHORT_PACKET << 24) | (128U - 16U),
                            XHCI_TRB_EV_TRANSFER, 1U);
            mock_push_event(m, status_trb_pa, XHCI_CC_SUCCESS << 24,
                            XHCI_TRB_EV_TRANSFER, 1U);
        }
    }
}

static bool test_xhci_init_enumerate_wrap_and_cleanup(void)
{
    static struct xhci_dma dma;
    static struct mock_xhci mock;
    struct xhci_controller hc;
    struct xhci_mmio_ops ops = {
        .context = &mock,
        .read32 = mock_rd32,
        .write32 = mock_wr32,
        .fence = mock_fence,
        .virt_to_phys = mock_v2p,
        .delay_ms = mock_delay,
    };

    memset(&mock, 0, sizeof(mock));
    mock.dma = &dma;
    mock.usbsts = XHCI_USBSTS_HCH;
    mock.portsc[0] = XHCI_PORTSC_CCS | XHCI_PORTSC_PP; /* Connected USB2 device needing reset */
    mock.portsc[1] = XHCI_PORTSC_PP;

    CHECK(xhci_init(&hc, &dma, &ops, 0x43000000U, 0x4000U));
    CHECK(hc.hci_version == 0x0100U && hc.max_ports == 2U);
    CHECK(dma.dcbaa[0] != 0U && dma.scratch_arr[0] != 0U && dma.scratch_arr[1] != 0U);

    /* 1. Truncated Device Descriptor (< 18 B) must be rejected AND disable slot cleanly (no leak!) */
    mock.truncate_dev_desc = true;
    CHECK(xhci_enumerate_ports(&hc, &ops) == 0U);
    CHECK(mock.saw_isp_on_data);
    CHECK(mock.active_slots == 0U && mock.disable_calls == 1U && dma.dcbaa[1] == 0U);
    mock.truncate_dev_desc = false;

    /* 2. Normal enumeration with dual Data Stage SHORT_PACKET + Status Stage SUCCESS events */
    CHECK(xhci_enumerate_ports(&hc, &ops) == 1U);
    CHECK(hc.devices[0].port_num == 1U && hc.devices[0].slot_id == 1U);
    CHECK(hc.devices[0].vendor_id == 0x0627U && hc.devices[0].product_id == 0x0001U);
    CHECK(hc.devices[0].iface_class == 0x03U && hc.devices[0].iface_subclass == 0x01U);
    CHECK(strcmp(hc.devices[0].manufacturer, "QEMU") == 0);
    CHECK(strcmp(hc.devices[0].product, "USB KBD") == 0);
    CHECK(strcmp(xhci_usb_class_name(0x03U, 0x01U, 0x01U), "HID Keyboard") == 0);
    CHECK(mock.active_slots == 1U);

    /* 3. Repeated rescans (> 25 iterations) exercise Link TRB + cycle flip on Command & Event rings + port reset */
    {
        uint32_t resets_before = mock.port0_resets;

        for (uint32_t r = 0U; r < 26U; ++r) {
            CHECK(xhci_enumerate_ports(&hc, &ops) == 1U);
            CHECK(hc.devices[0].vendor_id == 0x0627U && mock.active_slots == 1U);
        }
        CHECK(mock.port0_resets == resets_before + 26U);
        CHECK(hc.cmd_cycle == 0U); /* Wrapped Command Ring via Link TRB */
    }

    xhci_quiesce(&hc, &ops);
    CHECK(!hc.initialized && (mock.usbsts & XHCI_USBSTS_HCH) != 0U);
    return true;
}

int main(void)
{
    if (!test_xhci_init_enumerate_wrap_and_cleanup()) {
        return 1;
    }
    printf("xhci_test: PASS\n");
    return 0;
}
