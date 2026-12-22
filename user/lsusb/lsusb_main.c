#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "micros/usb_bus.h"

static struct xhci_usb_device g_usb_devs[XHCI_MAX_DEVICES];

static bool io_read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;

    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

static bool io_write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;

    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static int usb_connect(void)
{
    struct sockaddr_un sun;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if (fd < 0) {
        return -1;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, USB_BUS_SOCKET_PATH, sizeof(sun.sun_path) - 1U);
    if (connect(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    bool verbose = false;
    struct usb_bus_req req;
    struct usb_bus_resp_hdr hdr;
    int fd;

    memset(&req, 0, sizeof(req));
    req.magic = USB_BUS_PROTO_MAGIC;
    req.version = USB_BUS_PROTO_VERSION;

    if (argc == 2 && strcmp(argv[1], "--rescan") == 0) {
        req.op = USB_BUS_OP_RESCAN;
        fd = usb_connect();
        if (fd < 0) {
            (void)fprintf(stderr, "lsusb: cannot connect to %s (is xhcid running?)\n",
                          USB_BUS_SOCKET_PATH);
            return 1;
        }
        if (!io_write_full(fd, &req, sizeof(req)) || !io_read_full(fd, &hdr, sizeof(hdr))) {
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        if (hdr.magic != USB_BUS_PROTO_MAGIC || hdr.version != USB_BUS_PROTO_VERSION
            || hdr.op != req.op || hdr.status != USB_BUS_OK) {
            (void)fprintf(stderr, "lsusb: rescan failed (%d)\n", (int)hdr.status);
            return 1;
        }
        (void)printf("usb rescan: %u device(s)\n", (unsigned)hdr.count);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--stats") == 0) {
        struct usb_bus_stats_wire sw;

        req.op = USB_BUS_OP_STATS;
        fd = usb_connect();
        if (fd < 0) {
            (void)fprintf(stderr, "lsusb: cannot connect to %s (is xhcid running?)\n",
                          USB_BUS_SOCKET_PATH);
            return 1;
        }
        if (!io_write_full(fd, &req, sizeof(req)) || !io_read_full(fd, &hdr, sizeof(hdr))
            || hdr.magic != USB_BUS_PROTO_MAGIC || hdr.version != USB_BUS_PROTO_VERSION
            || hdr.op != req.op || hdr.status != USB_BUS_OK || hdr.count != 1U
            || !io_read_full(fd, &sw, sizeof(sw))) {
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        (void)printf(
            "xhci=0x%04x ports=%u devs=%u scans=%u reqs=%u lu_transfers=%u lu_rollbacks=%u\n",
            (unsigned)sw.hci_version, (unsigned)sw.max_ports, (unsigned)sw.device_count,
            (unsigned)sw.scan_count, (unsigned)sw.req_count,
            (unsigned)sw.lu_transfers, (unsigned)sw.lu_rollbacks
        );
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-v") == 0) {
            verbose = true;
        } else {
            (void)fprintf(stderr, "usage: lsusb [-v] | --rescan | --stats\n");
            return 2;
        }
    }

    fd = usb_connect();
    if (fd < 0) {
        (void)fprintf(stderr, "lsusb: cannot connect to %s (is xhcid running?)\n",
                      USB_BUS_SOCKET_PATH);
        return 1;
    }
    req.op = USB_BUS_OP_LIST;
    if (!io_write_full(fd, &req, sizeof(req)) || !io_read_full(fd, &hdr, sizeof(hdr))
        || hdr.magic != USB_BUS_PROTO_MAGIC || hdr.version != USB_BUS_PROTO_VERSION
        || hdr.op != req.op || hdr.status != USB_BUS_OK || hdr.count > XHCI_MAX_DEVICES) {
        (void)close(fd);
        return 1;
    }
    if (hdr.count > 0U && !io_read_full(fd, g_usb_devs, (size_t)hdr.count * sizeof(g_usb_devs[0]))) {
        (void)close(fd);
        return 1;
    }
    (void)close(fd);

    for (uint32_t i = 0U; i < hdr.count; ++i) {
        const struct xhci_usb_device *d = &g_usb_devs[i];
        uint8_t cls = d->dev_class != 0U ? d->dev_class : d->iface_class;
        uint8_t sub = d->dev_class != 0U ? d->dev_subclass : d->iface_subclass;
        uint8_t pro = d->dev_class != 0U ? d->dev_proto : d->iface_proto;
        char mfg[XHCI_STR_MAX];
        char prod[XHCI_STR_MAX];

        memcpy(mfg, d->manufacturer, sizeof(mfg));
        mfg[sizeof(mfg) - 1U] = '\0';
        memcpy(prod, d->product, sizeof(prod));
        prod[sizeof(prod) - 1U] = '\0';

        (void)printf(
            "Bus 001 Device %03u: ID %04x:%04x %s%s%s (%s)\n",
            (unsigned)d->slot_id,
            (unsigned)d->vendor_id,
            (unsigned)d->product_id,
            mfg[0] != '\0' ? mfg : "",
            (mfg[0] != '\0' && prod[0] != '\0') ? " " : "",
            prod[0] != '\0' ? prod : xhci_usb_class_name(cls, sub, pro),
            xhci_usb_class_name(cls, sub, pro)
        );
        if (verbose) {
            (void)printf(
                "\tPort=%u Slot=%u USB=%x.%02x Speed=%s Class=%02x:%02x:%02x\n",
                (unsigned)d->port_num,
                (unsigned)d->slot_id,
                (unsigned)((d->bcd_usb >> 8) & 0xffU),
                (unsigned)(d->bcd_usb & 0xffU),
                xhci_speed_name(d->speed),
                (unsigned)cls,
                (unsigned)sub,
                (unsigned)pro
            );
        }
    }
    return 0;
}
