#ifndef MICROS_USB_BUS_H
#define MICROS_USB_BUS_H

#include <stdint.h>

#include "lib/xhci/xhci.h"

/*
 * Dynamic RS-supervised xHCI USB bus service wire protocol (/var/run/usb.sock, ADR-0271).
 */
#define USB_BUS_SOCKET_PATH "/var/run/usb.sock"
#define USB_BUS_PROTO_MAGIC UINT32_C(0x55534242)
#define USB_BUS_PROTO_VERSION UINT32_C(1)
#define USB_BUS_LU_MAGIC UINT32_C(0x5553424c)
#define USB_BUS_LU_VERSION UINT32_C(1)

enum usb_bus_op {
    USB_BUS_OP_LIST = 1,
    USB_BUS_OP_RESCAN = 2,
    USB_BUS_OP_STATS = 3,
};

enum usb_bus_status {
    USB_BUS_OK = 0,
    USB_BUS_ERR_PERM = -1,
    USB_BUS_ERR_INVAL = -22,
};

struct usb_bus_req {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t flags;
};

struct usb_bus_resp_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    int32_t status;
    uint32_t count;
    uint16_t hci_version;
    uint8_t max_ports;
    uint8_t reserved;
};

struct usb_bus_stats_wire {
    uint16_t hci_version;
    uint8_t max_ports;
    uint8_t reserved;
    uint32_t device_count;
    uint32_t scan_count;
    uint32_t req_count;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
};

struct usb_bus_lu_state {
    uint32_t magic;
    uint32_t version;
    uint32_t scan_count;
    uint32_t req_count;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
};

_Static_assert(sizeof(struct usb_bus_req) == 16U, "usb_bus_req wire ABI");
_Static_assert(sizeof(struct usb_bus_resp_hdr) == 24U, "usb_bus_resp_hdr wire ABI");
_Static_assert(sizeof(struct usb_bus_stats_wire) == 24U, "usb_bus_stats_wire wire ABI");
_Static_assert(sizeof(struct xhci_usb_device) == 112U, "xhci_usb_device wire ABI");
_Static_assert(sizeof(struct usb_bus_lu_state) <= 4096U, "usb_bus_lu_state fits SEF grant");

#endif
