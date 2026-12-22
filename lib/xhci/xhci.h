#ifndef XHCI_XHCI_H
#define XHCI_XHCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Pure user-space xHCI (USB 3.0) Host Controller Driver (ADR-0271).
 * Supports HCRST reset, DCBAA/ERST/Command/Event/EP0 rings, optional
 * scratchpad buffers, root-hub port reset, ENABLE_SLOT, ADDRESS_DEVICE,
 * and real USB GET_DESCRIPTOR (DEVICE/CONFIGURATION/STRING) Control Transfers.
 */
enum {
    XHCI_PAGE_SIZE = 4096,
    XHCI_RING_TRBS = 64,
    XHCI_MAX_DEVICES = 7,
    XHCI_MAX_SCRATCHPADS = 4,
    XHCI_DMA_PAGE_COUNT = 10, /* meta + rings/buf + input+ctx0 + ctx1..6 (3p) + 4 scratchpads */
    XHCI_STR_MAX = 48,

    /* Capability register offsets */
    XHCI_CAP_CAPLENGTH = 0x00,
    XHCI_CAP_HCSPARAMS1 = 0x04,
    XHCI_CAP_HCSPARAMS2 = 0x08,
    XHCI_CAP_HCCPARAMS1 = 0x10,
    XHCI_CAP_DBOFF = 0x14,
    XHCI_CAP_RTSOFF = 0x18,

    /* Operational register offsets (relative to bar_base + cap_length) */
    XHCI_OP_USBCMD = 0x00,
    XHCI_OP_USBSTS = 0x04,
    XHCI_OP_DNCTRL = 0x14,
    XHCI_OP_CRCR = 0x18,
    XHCI_OP_DCBAAP = 0x30,
    XHCI_OP_CONFIG = 0x38,
    XHCI_OP_PORTSC_BASE = 0x400,
    XHCI_OP_PORTSC_STRIDE = 0x10,

    /* USBCMD / USBSTS bits */
    XHCI_USBCMD_RS = 1U << 0,
    XHCI_USBCMD_HCRST = 1U << 1,
    XHCI_USBCMD_INTE = 1U << 2,
    XHCI_USBSTS_HCH = 1U << 0,
    XHCI_USBSTS_HSE = 1U << 2,
    XHCI_USBSTS_EINT = 1U << 3,
    XHCI_USBSTS_CNR = 1U << 11,

    /* PORTSC bits */
    XHCI_PORTSC_CCS = 1U << 0,
    XHCI_PORTSC_PED = 1U << 1,
    XHCI_PORTSC_PR = 1U << 4,
    XHCI_PORTSC_PP = 1U << 9,
    XHCI_PORTSC_W1C_MASK = (1U << 17) | (1U << 18) | (1U << 19)
                         | (1U << 20) | (1U << 21) | (1U << 22) | (1U << 23),

    /* Interrupter 0 register offsets (relative to bar_base + rtsoff + 0x20) */
    XHCI_IR_IMAN = 0x00,
    XHCI_IR_ERSTSZ = 0x08,
    XHCI_IR_ERSTBA = 0x10,
    XHCI_IR_ERDP = 0x18,

    /* TRB types */
    XHCI_TRB_NORMAL = 1U,
    XHCI_TRB_SETUP_STAGE = 2U,
    XHCI_TRB_DATA_STAGE = 3U,
    XHCI_TRB_STATUS_STAGE = 4U,
    XHCI_TRB_LINK = 6U,
    XHCI_TRB_CMD_ENABLE_SLOT = 9U,
    XHCI_TRB_CMD_DISABLE_SLOT = 10U,
    XHCI_TRB_CMD_ADDRESS_DEV = 11U,
    XHCI_TRB_EV_TRANSFER = 32U,
    XHCI_TRB_EV_CMD_COMPLETE = 33U,
    XHCI_TRB_EV_PORT_STATUS = 34U,

    /* TRB completion codes */
    XHCI_CC_SUCCESS = 1U,
    XHCI_CC_SHORT_PACKET = 13U,

    /* USB speed codes from PORTSC[13:10] */
    XHCI_SPEED_FULL = 1U,
    XHCI_SPEED_LOW = 2U,
    XHCI_SPEED_HIGH = 3U,
    XHCI_SPEED_SUPER = 4U,
};

struct xhci_trb {
    uint64_t param;
    uint32_t status;
    uint32_t control;
};

struct xhci_erst_entry {
    uint64_t ring_base;
    uint32_t ring_size;
    uint32_t reserved;
};

struct xhci_dma {
    /* Page 0 (4096 B) */
    uint64_t dcbaa[256];                     /* 0x000: 2048 B */
    struct xhci_erst_entry erst[4];          /* 0x800:   64 B */
    uint64_t scratch_arr[4];                 /* 0x840:   32 B */
    uint8_t pad0[928];                       /* 0x860:  928 B */
    struct xhci_trb cmd_ring[XHCI_RING_TRBS];/* 0xc00: 1024 B */

    /* Page 1 (4096 B) */
    struct xhci_trb event_ring[XHCI_RING_TRBS]; /* 0x000: 1024 B */
    struct xhci_trb ep0_ring[XHCI_RING_TRBS];   /* 0x400: 1024 B */
    uint8_t ctrl_buf[2048];                     /* 0x800: 2048 B */

    /* Pages 2..5 (16384 B): 1 input context + 7 output device contexts (2048 B each) */
    uint8_t input_ctx[2048];
    uint8_t dev_ctx[XHCI_MAX_DEVICES][2048];

    /* Pages 6..9 (16384 B): up to 4 hardware scratchpad pages */
    uint8_t scratchpad[XHCI_MAX_SCRATCHPADS][XHCI_PAGE_SIZE];
};

_Static_assert(sizeof(struct xhci_trb) == 16U, "xHCI TRB ABI");
_Static_assert(sizeof(struct xhci_erst_entry) == 16U, "xHCI ERST entry ABI");
_Static_assert(
    sizeof(struct xhci_dma) == XHCI_DMA_PAGE_COUNT * XHCI_PAGE_SIZE,
    "xHCI DMA layout must match XHCI_DMA_PAGE_COUNT pages"
);

struct xhci_mmio_ops {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    void (*fence)(void *context);
    uint64_t (*virt_to_phys)(void *context, const void *va);
    void (*delay_ms)(void *context, uint32_t ms);
};

struct xhci_usb_device {
    uint8_t port_num;       /* 1-based root hub port */
    uint8_t slot_id;        /* xHCI slot ID */
    uint8_t speed;          /* XHCI_SPEED_* */
    uint8_t dev_class;
    uint8_t dev_subclass;
    uint8_t dev_proto;
    uint8_t iface_class;
    uint8_t iface_subclass;
    uint8_t iface_proto;
    uint8_t reserved;
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t bcd_usb;
    char manufacturer[XHCI_STR_MAX];
    char product[XHCI_STR_MAX];
};

struct xhci_controller {
    uintptr_t bar_base;
    uint32_t bar_size;
    uint32_t cap_length;
    uint32_t dboff;
    uint32_t rtsoff;
    uint16_t hci_version;
    uint8_t max_slots;
    uint8_t max_ports;
    uint8_t ctx_size; /* 32 or 64 */
    bool initialized;
    struct xhci_dma *dma;

    uint32_t cmd_enq;
    uint32_t cmd_cycle;
    uint32_t ev_deq;
    uint32_t ev_cycle;
    uint32_t ep0_enq;
    uint32_t ep0_cycle;

    size_t device_count;
    struct xhci_usb_device devices[XHCI_MAX_DEVICES];
};

bool xhci_init(
    struct xhci_controller *hc,
    struct xhci_dma *dma,
    const struct xhci_mmio_ops *ops,
    uintptr_t bar_base,
    uint32_t bar_size
);

size_t xhci_enumerate_ports(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops
);

void xhci_quiesce(
    struct xhci_controller *hc,
    const struct xhci_mmio_ops *ops
);

const char *xhci_speed_name(uint8_t speed);
const char *xhci_usb_class_name(uint8_t cls, uint8_t sub, uint8_t proto);

#endif
