#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "micros/pci_bus.h"

static bool io_read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;

    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);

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
        ssize_t n = write(fd, p + sent, len - sent);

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

static int pci_connect(void)
{
    struct sockaddr_un sun;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if (fd < 0) {
        return -1;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, PCI_BUS_SOCKET_PATH, sizeof(sun.sun_path) - 1U);
    if (connect(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static int pci_call(
    const struct pci_bus_req *req,
    struct pci_bus_resp_hdr *hdr_out,
    void *payload_out,
    size_t payload_cap
)
{
    int fd = pci_connect();

    if (fd < 0) {
        (void)fprintf(stderr, "lspci: cannot connect to %s (is pcid running?)\n",
                      PCI_BUS_SOCKET_PATH);
        return -1;
    }
    if (!io_write_full(fd, req, sizeof(*req)) || !io_read_full(fd, hdr_out, sizeof(*hdr_out))) {
        (void)close(fd);
        (void)fprintf(stderr, "lspci: IPC error talking to pcid\n");
        return -1;
    }
    if (
        hdr_out->magic != PCI_BUS_PROTO_MAGIC
        || hdr_out->version != PCI_BUS_PROTO_VERSION
    ) {
        (void)close(fd);
        (void)fprintf(stderr, "lspci: malformed response from pcid\n");
        return -1;
    }
    if (hdr_out->status == PCI_BUS_OK && payload_out != NULL && payload_cap > 0U) {
        if (!io_read_full(fd, payload_out, payload_cap)) {
            (void)close(fd);
            (void)fprintf(stderr, "lspci: truncated payload from pcid\n");
            return -1;
        }
    }
    (void)close(fd);
    return 0;
}

static const char *status_str(int32_t st)
{
    switch (st) {
    case PCI_BUS_OK: return "ok";
    case PCI_BUS_ERR_PERM: return "permission denied";
    case PCI_BUS_ERR_NOENT: return "device not found";
    case PCI_BUS_ERR_BUSY: return "device already claimed";
    case PCI_BUS_ERR_NODEV: return "no assignable BAR0";
    default: return "invalid request";
    }
}

static struct pci_bus_dev_wire g_devs[PCI_BUS_MAX_DEVICES];

int main(int argc, char **argv)
{
    bool verbose = false;
    bool numeric = false;
    bool hexdump = false;
    struct pci_bus_req req;
    struct pci_bus_resp_hdr hdr;

    memset(&req, 0, sizeof(req));
    req.magic = PCI_BUS_PROTO_MAGIC;
    req.version = PCI_BUS_PROTO_VERSION;

    if (argc >= 2 && strcmp(argv[1], "--claim") == 0) {
        if (argc != 4 || !pci_bus_parse_bdf(argv[2], &req.bus, &req.dev, &req.func)) {
            (void)fprintf(stderr, "usage: lspci --claim BB:DD.F <driver>\n");
            return 2;
        }
        if (argv[3][0] == '\0' || strlen(argv[3]) >= sizeof(req.driver_name)) {
            (void)fprintf(stderr, "lspci: invalid driver name (1..%zu chars)\n",
                          sizeof(req.driver_name) - 1U);
            return 2;
        }
        req.op = PCI_BUS_OP_CLAIM;
        memcpy(req.driver_name, argv[3], strlen(argv[3]) + 1U);
        if (pci_call(&req, &hdr, NULL, 0U) != 0) {
            return 1;
        }
        if (hdr.status != PCI_BUS_OK) {
            (void)fprintf(stderr, "lspci: claim %s: %s\n", argv[2], status_str(hdr.status));
            return 1;
        }
        (void)printf("pci %s claimed by %s\n", argv[2], argv[3]);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--release") == 0) {
        if (argc != 3 || !pci_bus_parse_bdf(argv[2], &req.bus, &req.dev, &req.func)) {
            (void)fprintf(stderr, "usage: lspci --release BB:DD.F\n");
            return 2;
        }
        req.op = PCI_BUS_OP_RELEASE;
        if (pci_call(&req, &hdr, NULL, 0U) != 0) {
            return 1;
        }
        if (hdr.status != PCI_BUS_OK) {
            (void)fprintf(stderr, "lspci: release %s: %s\n", argv[2], status_str(hdr.status));
            return 1;
        }
        (void)printf("pci %s released\n", argv[2]);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--enable-bar0") == 0) {
        if (argc != 3 || !pci_bus_parse_bdf(argv[2], &req.bus, &req.dev, &req.func)) {
            (void)fprintf(stderr, "usage: lspci --enable-bar0 BB:DD.F\n");
            return 2;
        }
        req.op = PCI_BUS_OP_ENABLE_BAR0;
        req.reg_offset = 0U;
        if (pci_call(&req, &hdr, NULL, 0U) != 0) {
            return 1;
        }
        if (hdr.status != PCI_BUS_OK) {
            (void)fprintf(stderr, "lspci: enable-bar0 %s: %s\n", argv[2], status_str(hdr.status));
            return 1;
        }
        (void)printf("pci %s bar0=0x%llx size=0x%x\n",
                     argv[2], (unsigned long long)hdr.aux64, (unsigned)hdr.value);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--enable-bar") == 0) {
        if (
            argc != 4
            || !pci_bus_parse_bdf(argv[2], &req.bus, &req.dev, &req.func)
            || argv[3][0] < '0' || argv[3][0] > '5' || argv[3][1] != '\0'
        ) {
            (void)fprintf(stderr, "usage: lspci --enable-bar BB:DD.F <0..5>\n");
            return 2;
        }
        req.op = PCI_BUS_OP_ENABLE_BAR0;
        req.reg_offset = (uint32_t)(argv[3][0] - '0');
        if (pci_call(&req, &hdr, NULL, 0U) != 0) {
            return 1;
        }
        if (hdr.status != PCI_BUS_OK) {
            (void)fprintf(stderr, "lspci: enable-bar %s %s: %s\n",
                          argv[2], argv[3], status_str(hdr.status));
            return 1;
        }
        (void)printf("pci %s bar%u=0x%llx size=0x%x\n",
                     argv[2], (unsigned)req.reg_offset,
                     (unsigned long long)hdr.aux64, (unsigned)hdr.value);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--rescan") == 0) {
        req.op = PCI_BUS_OP_RESCAN;
        if (pci_call(&req, &hdr, NULL, 0U) != 0) {
            return 1;
        }
        if (hdr.status != PCI_BUS_OK) {
            (void)fprintf(stderr, "lspci: rescan: %s\n", status_str(hdr.status));
            return 1;
        }
        (void)printf("pci rescan: %u device(s)\n", (unsigned)hdr.count);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--stats") == 0) {
        struct pci_bus_stats_wire stats;

        req.op = PCI_BUS_OP_STATS;
        if (pci_call(&req, &hdr, &stats, sizeof(stats)) != 0 || hdr.status != PCI_BUS_OK) {
            return 1;
        }
        (void)printf(
            "devs=%u claimed=%u scans=%u reqs=%u lu_transfers=%u lu_rollbacks=%u mmio32_cursor=0x%llx\n",
            (unsigned)stats.device_count,
            (unsigned)stats.claimed_count,
            (unsigned)stats.scan_count,
            (unsigned)stats.req_count,
            (unsigned)stats.lu_transfers,
            (unsigned)stats.lu_rollbacks,
            (unsigned long long)stats.mmio32_cursor
        );
        return 0;
    }

    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] == '-') {
            for (size_t j = 1U; argv[i][j] != '\0'; ++j) {
                if (argv[i][j] == 'v') {
                    verbose = true;
                } else if (argv[i][j] == 'n') {
                    numeric = true;
                } else if (argv[i][j] == 'x') {
                    hexdump = true;
                } else {
                    (void)fprintf(stderr, "usage: lspci [-vnx] | --claim|--release|--enable-bar0|--rescan|--stats\n");
                    return 2;
                }
            }
        }
    }

    {
        int fd = pci_connect();
        size_t n;

        if (fd < 0) {
            (void)fprintf(stderr, "lspci: cannot connect to %s (is pcid running?)\n",
                          PCI_BUS_SOCKET_PATH);
            return 1;
        }
        req.op = PCI_BUS_OP_LIST;
        if (!io_write_full(fd, &req, sizeof(req)) || !io_read_full(fd, &hdr, sizeof(hdr))) {
            (void)close(fd);
            return 1;
        }
        if (
            hdr.magic != PCI_BUS_PROTO_MAGIC
            || hdr.version != PCI_BUS_PROTO_VERSION
            || hdr.status != PCI_BUS_OK
            || hdr.count > PCI_BUS_MAX_DEVICES
        ) {
            (void)close(fd);
            return 1;
        }
        n = (size_t)hdr.count;
        if (n > 0U && !io_read_full(fd, g_devs, n * sizeof(g_devs[0]))) {
            (void)close(fd);
            return 1;
        }
        (void)close(fd);

        for (size_t i = 0U; i < n; ++i) {
            const struct pci_bus_dev_wire *d = &g_devs[i];

            if (numeric) {
                (void)printf(
                    "%02x:%02x.%u %02x%02x: %04x:%04x (rev %02x)\n",
                    (unsigned)d->bus, (unsigned)d->dev, (unsigned)d->func,
                    (unsigned)d->class_code, (unsigned)d->subclass,
                    (unsigned)d->vendor_id, (unsigned)d->device_id,
                    (unsigned)d->rev_id
                );
            } else {
                (void)printf(
                    "%02x:%02x.%u %s: %s [%04x:%04x] (rev %02x)\n",
                    (unsigned)d->bus, (unsigned)d->dev, (unsigned)d->func,
                    pci_bus_class_name(d->class_code, d->subclass),
                    pci_bus_vendor_name(d->vendor_id),
                    (unsigned)d->vendor_id, (unsigned)d->device_id,
                    (unsigned)d->rev_id
                );
            }
            if (verbose) {
                if (d->irq_pin != 0U) {
                    (void)printf("\tInterrupt: pin INT%c routed to PLIC IRQ %u\n",
                                 'A' + (int)((d->irq_pin - 1U) & 3U),
                                 (unsigned)d->irq_source);
                }
                if (d->bar0_size != 0U) {
                    (void)printf("\tRegion 0: Memory at 0x%llx (%s, size=0x%llx)\n",
                                 (unsigned long long)d->bar0_base,
                                 d->bar0_is_64bit != 0U ? "64-bit" : "32-bit",
                                 (unsigned long long)d->bar0_size);
                }
                if (d->claimed != 0U) {
                    (void)printf("\tDriver in use: %s (pid=%llu)\n",
                                 d->driver_name, (unsigned long long)d->owner_pid);
                }
            }
            if (hexdump) {
                for (uint32_t row = 0U; row < 64U; row += 16U) {
                    (void)printf("%02x:", (unsigned)row);
                    for (uint32_t off = row; off < row + 16U; off += 4U) {
                        struct pci_bus_req creq;
                        struct pci_bus_resp_hdr chdr;

                        memset(&creq, 0, sizeof(creq));
                        creq.magic = PCI_BUS_PROTO_MAGIC;
                        creq.version = PCI_BUS_PROTO_VERSION;
                        creq.op = PCI_BUS_OP_CFG_READ32;
                        creq.bus = d->bus;
                        creq.dev = d->dev;
                        creq.func = d->func;
                        creq.reg_offset = off;
                        if (pci_call(&creq, &chdr, NULL, 0U) == 0 && chdr.status == PCI_BUS_OK) {
                            uint32_t v = chdr.value;
                            (void)printf(" %02x %02x %02x %02x",
                                         (unsigned)(v & 0xffU),
                                         (unsigned)((v >> 8) & 0xffU),
                                         (unsigned)((v >> 16) & 0xffU),
                                         (unsigned)((v >> 24) & 0xffU));
                        } else {
                            (void)printf(" ff ff ff ff");
                        }
                    }
                    (void)printf("\n");
                }
            }
        }
    }
    return 0;
}
