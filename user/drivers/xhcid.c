#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "lib/virtio/virtio_mmio_user.h"
#include "lib/xhci/xhci.h"
#include "micros/device_control.h"
#include "micros/pci_bus.h"
#include "micros/runtime.h"
#include "micros/sandbox.h"
#include "micros/sef.h"
#include "micros/syscall_abi.h"
#include "micros/usb_bus.h"

/*
 * Dynamic RS-supervised pure user-space xHCI (USB 3.0) Host Controller daemon
 * (/sbin/xhcid, ADR-0271). Receives ONLY its scoped 16 KiB BAR0 MMIO window
 * and bounded DMA pages from RS (never ECAM), optionally claims its BDF in
 * /sbin/pcid, enumerates real USB devices via xHCI TRBs, serves
 * /var/run/usb.sock, and supports full SEF Live Update (ADR-0269).
 */
_Static_assert(
    XHCI_DMA_PAGE_COUNT <= VIRTIO_DMA_REGION_MAX_PAGES
        && XHCI_DMA_PAGE_COUNT <= DEVICE_DMA_PIN_BATCH_MAX,
    "xHCI DMA page count must fit dma_region and pin batch"
);

static uint8_t g_xhci_dma_raw[sizeof(struct xhci_dma) + VIRTIO_DMA_PAGE_SIZE];
static struct virtio_dma_region g_dma_reg;
static struct xhci_controller g_hc;
static char g_peer_buf[512];

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static void xhci_user_delay_ms(void *ctx, uint32_t ms)
{
    (void)ctx;
    sleep_ms((long)ms);
}

static bool read_proc_small(const char *path, char *buf, size_t cap)
{
    int fd;
    ssize_t n;

    if (cap < 2U) {
        return false;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    n = read(fd, buf, cap - 1U);
    (void)close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    return true;
}

static bool peer_is_host_root_admin(const struct ucred *cred)
{
    char path[64];
    const char *sb;
    const char *pl;
    char *end = NULL;
    unsigned long flags;
    unsigned long pledge;
    int pn;

    if (cred == NULL || cred->uid != 0 || cred->pid <= 0) {
        return false;
    }
    pn = snprintf(path, sizeof(path), "/proc/%ld/ns", (long)cred->pid);
    if (pn <= 0 || (size_t)pn >= sizeof(path)
        || !read_proc_small(path, g_peer_buf, sizeof(g_peer_buf))) {
        return false;
    }
    if (strcmp(g_peer_buf, "uts:[0]\npid:[0]\nmnt:[0]\nnet:[0]\n") != 0) {
        return false;
    }
    pn = snprintf(path, sizeof(path), "/proc/%ld/status", (long)cred->pid);
    if (pn <= 0 || (size_t)pn >= sizeof(path)
        || !read_proc_small(path, g_peer_buf, sizeof(g_peer_buf))) {
        return false;
    }
    sb = strstr(g_peer_buf, "\nSandbox:\tflags=0x");
    if (sb == NULL) {
        return false;
    }
    flags = strtoul(sb + 18, &end, 16);
    if (end == sb + 18 || strncmp(end, " pledge=0x", 10U) != 0) {
        return false;
    }
    pl = end + 10;
    pledge = strtoul(pl, &end, 16);
    if (end == pl) {
        return false;
    }
    if ((flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U && (pledge & SANDBOX_PLEDGE_ADMIN) == 0U) {
        return false;
    }
    return true;
}

static bool try_write_atomic_text(const char *path, const char *text, size_t len)
{
    char tmp[256];
    int tn;
    int fd;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    tn = snprintf(tmp, sizeof(tmp), "%s.%ld.tmp", path, (long)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) {
        return true;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return errno != EBUSY;
    }
    {
        ssize_t wn = write(fd, text, len);
        int saved_errno = errno;

        (void)close(fd);
        if (wn != (ssize_t)len) {
            (void)unlink(tmp);
            return saved_errno != EBUSY;
        }
    }
    if (rename(tmp, path) != 0) {
        int saved_errno = errno;

        (void)unlink(tmp);
        return saved_errno != EBUSY;
    }
    return true;
}

static bool try_write_pidfile(const char *path)
{
    char buf[32];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return true;
    }
    return try_write_atomic_text(path, buf, (size_t)n);
}

static bool try_write_statefile(const char *path, const struct usb_bus_lu_state *st)
{
    char buf[192];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(
        buf,
        sizeof(buf),
        "pid=%ld hci=0x%04x ports=%u devs=%zu scans=%u reqs=%u lu_transfers=%u lu_rollbacks=%u\n",
        (long)getpid(),
        (unsigned)g_hc.hci_version,
        (unsigned)g_hc.max_ports,
        g_hc.device_count,
        (unsigned)st->scan_count,
        (unsigned)st->req_count,
        (unsigned)st->lu_transfers,
        (unsigned)st->lu_rollbacks
    );
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return true;
    }
    return try_write_atomic_text(path, buf, (size_t)n);
}

static bool read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;

    while (got < len) {
        struct pollfd pfd;
        int pr;
        ssize_t n;

        if (sef_lu_requested()) {
            return false;
        }
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, 250);
        if (pr <= 0 || (pfd.revents & (POLLERR | POLLNVAL)) != 0) {
            return false;
        }
        n = recv(fd, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR && !sef_lu_requested()) {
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

static bool write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;

    while (sent < len) {
        struct pollfd pfd;
        int pr;
        ssize_t n;

        if (sef_lu_requested()) {
            return false;
        }
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        pr = poll(&pfd, 1, 250);
        if (pr <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            return false;
        }
        n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR && !sef_lu_requested()) {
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

static bool xhcid_pcid_claim(const char *bdf_str, bool release)
{
    struct sockaddr_un sun;
    struct pci_bus_req req;
    struct pci_bus_resp_hdr hdr;
    uint8_t b, d, f;
    int fd;
    bool ok = false;

    if (bdf_str == NULL || !pci_bus_parse_bdf(bdf_str, &b, &d, &f)) {
        return false;
    }
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, PCI_BUS_SOCKET_PATH, sizeof(sun.sun_path) - 1U);
    if (connect(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return false;
    }
    memset(&req, 0, sizeof(req));
    req.magic = PCI_BUS_PROTO_MAGIC;
    req.version = PCI_BUS_PROTO_VERSION;
    req.op = release ? PCI_BUS_OP_RELEASE : PCI_BUS_OP_CLAIM;
    req.bus = b;
    req.dev = d;
    req.func = f;
    if (!release) {
        memcpy(req.driver_name, "xhcid", 6U);
    }
    if (write_full(fd, &req, sizeof(req)) && read_full(fd, &hdr, sizeof(hdr))) {
        ok = (hdr.magic == PCI_BUS_PROTO_MAGIC
              && hdr.version == PCI_BUS_PROTO_VERSION
              && hdr.status == PCI_BUS_OK);
    }
    (void)close(fd);
    return ok;
}

static int xhcid_hw_attach(
    uint64_t *mapped_va_out,
    struct xhci_dma *dma,
    struct xhci_mmio_ops *ops_out
)
{
    struct device_policy_spec policy;
    struct device_mmio_map_request req;
    bool got_policy = false;
    uint64_t mapped_va = 0U;

    for (int attempt = 0; attempt < 500; ++attempt) {
        memset(&policy, 0, sizeof(policy));
        if (
            micros_runtime_device_query_policy(&policy) == SYSCALL_ABI_OK
            && policy.window_count != 0U
            && policy.windows[0].length >= 0x1000U
            && policy.max_dma_pages >= XHCI_DMA_PAGE_COUNT
        ) {
            got_policy = true;
            break;
        }
        sleep_ms(1L);
    }
    if (!got_policy) {
        return 10;
    }

    memset(&req, 0, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = policy.windows[0].physical_base;
    req.length = policy.windows[0].length;
    req.quiesce_offset = policy.windows[0].quiesce_offset;
    req.quiesce_value = policy.windows[0].quiesce_value;
    {
        micros_runtime_result_t map_rc = SYSCALL_ABI_STATE;

        for (int attempt = 0; attempt < 200; ++attempt) {
            map_rc = micros_runtime_device_mmio_map(&req, &mapped_va);
            if (map_rc == SYSCALL_ABI_OK || map_rc != SYSCALL_ABI_STATE) {
                break;
            }
            sleep_ms(1L);
        }
        if (map_rc != SYSCALL_ABI_OK) {
            return 11;
        }
    }

    memset(dma, 0, sizeof(*dma));
    memset(&g_dma_reg, 0, sizeof(g_dma_reg));
    g_dma_reg.va_base = (uintptr_t)dma;
    g_dma_reg.page_count = XHCI_DMA_PAGE_COUNT;
    if (
        micros_runtime_device_dma_pin(
            g_dma_reg.va_base, g_dma_reg.page_count, g_dma_reg.pas
        ) != SYSCALL_ABI_OK
    ) {
        g_dma_reg.page_count = 0U;
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        return 12;
    }

    ops_out->context = &g_dma_reg;
    ops_out->read32 = virtio_user_mmio_read32;
    ops_out->write32 = virtio_user_mmio_write32;
    ops_out->fence = virtio_user_fence;
    ops_out->virt_to_phys = virtio_user_virt_to_phys;
    ops_out->delay_ms = xhci_user_delay_ms;

    if (!xhci_init(&g_hc, dma, ops_out, (uintptr_t)mapped_va, (uint32_t)policy.windows[0].length)) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
        g_dma_reg.page_count = 0U;
        return 13;
    }
    /* Verify RS crash-quiesce rule targets USBCMD (= CAPLENGTH + 0) with value 0 (halt). */
    if (
        policy.windows[0].quiesce_offset != DEVICE_QUIESCE_NONE
        && (policy.windows[0].quiesce_offset != g_hc.cap_length + XHCI_OP_USBCMD
            || policy.windows[0].quiesce_value != 0U)
    ) {
        xhci_quiesce(&g_hc, ops_out);
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
        g_dma_reg.page_count = 0U;
        return 15;
    }
    *mapped_va_out = mapped_va;
    return 0;
}

static void xhcid_hw_detach(uint64_t *mapped_va, const struct xhci_mmio_ops *ops)
{
    if (*mapped_va != 0U) {
        xhci_quiesce(&g_hc, ops);
        (void)micros_runtime_device_mmio_unmap(*mapped_va);
        *mapped_va = 0U;
    }
    if (g_dma_reg.page_count != 0U) {
        (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
        g_dma_reg.page_count = 0U;
    }
}

static int xhcid_bind_socket(const char *sock_path)
{
    struct sockaddr_un sun;
    int fd;

    (void)unlink(sock_path);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, sock_path, sizeof(sun.sun_path) - 1U);
    if (bind(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return -1;
    }
    (void)chmod(sock_path, 0666);
    if (listen(fd, 8) != 0) {
        (void)close(fd);
        (void)unlink(sock_path);
        return -1;
    }
    return fd;
}

static void xhcid_handle_client(
    int cfd,
    struct usb_bus_lu_state *st,
    const struct xhci_mmio_ops *ops
)
{
    struct ucred cred;
    socklen_t cred_len = (socklen_t)sizeof(cred);
    bool is_root = false;
    struct usb_bus_req req;
    struct usb_bus_resp_hdr hdr;

    memset(&cred, 0, sizeof(cred));
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0
        && cred_len == (socklen_t)sizeof(cred)) {
        is_root = peer_is_host_root_admin(&cred);
    }
    if (!read_full(cfd, &req, sizeof(req))) {
        return;
    }
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = USB_BUS_PROTO_MAGIC;
    hdr.version = USB_BUS_PROTO_VERSION;
    hdr.op = req.op;
    hdr.hci_version = g_hc.hci_version;
    hdr.max_ports = g_hc.max_ports;
    if (req.magic != USB_BUS_PROTO_MAGIC || req.version != USB_BUS_PROTO_VERSION || req.flags != 0U) {
        hdr.status = USB_BUS_ERR_INVAL;
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    ++st->req_count;

    if (req.op == USB_BUS_OP_LIST) {
        hdr.status = USB_BUS_OK;
        hdr.count = (uint32_t)g_hc.device_count;
        if (write_full(cfd, &hdr, sizeof(hdr)) && g_hc.device_count > 0U) {
            (void)write_full(cfd, g_hc.devices, g_hc.device_count * sizeof(g_hc.devices[0]));
        }
        return;
    }
    if (req.op == USB_BUS_OP_RESCAN) {
        if (!is_root) {
            hdr.status = USB_BUS_ERR_PERM;
        } else {
            hdr.count = (uint32_t)xhci_enumerate_ports(&g_hc, ops);
            ++st->scan_count;
            hdr.status = USB_BUS_OK;
        }
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    if (req.op == USB_BUS_OP_STATS) {
        struct usb_bus_stats_wire sw;

        memset(&sw, 0, sizeof(sw));
        sw.hci_version = g_hc.hci_version;
        sw.max_ports = g_hc.max_ports;
        sw.device_count = (uint32_t)g_hc.device_count;
        sw.scan_count = st->scan_count;
        sw.req_count = st->req_count;
        sw.lu_transfers = st->lu_transfers;
        sw.lu_rollbacks = st->lu_rollbacks;
        hdr.status = USB_BUS_OK;
        hdr.count = 1U;
        if (write_full(cfd, &hdr, sizeof(hdr))) {
            (void)write_full(cfd, &sw, sizeof(sw));
        }
        return;
    }
    hdr.status = USB_BUS_ERR_INVAL;
    (void)write_full(cfd, &hdr, sizeof(hdr));
}

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    const char *statefile = NULL;
    const char *bdf_str = NULL;
    const char *sock_path = USB_BUS_SOCKET_PATH;
    struct xhci_dma *dma;
    struct xhci_mmio_ops ops;
    struct usb_bus_lu_state st;
    uint64_t mapped_va = 0U;
    int listen_fd = -1;
    bool pidfile_written = false;
    bool statefile_written = false;
    bool pcid_claimed = false;
    int rc;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-S") == 0 && i + 1 < argc) {
            statefile = argv[++i];
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            bdf_str = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        }
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)sef_lu_init();
    dma = (struct xhci_dma *)virtio_align_page(g_xhci_dma_raw);
    memset(&st, 0, sizeof(st));
    st.magic = USB_BUS_LU_MAGIC;
    st.version = USB_BUS_LU_VERSION;

    if (sef_lu_is_candidate()) {
        struct usb_bus_lu_state rx;
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;

        memset(&rx, 0, sizeof(rx));
        if (!sef_lu_receive_state(&rx, sizeof(rx), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            if (rx_len != sizeof(rx) || rx_ver != USB_BUS_LU_VERSION
                || rx.magic != USB_BUS_LU_MAGIC || rx.version != USB_BUS_LU_VERSION) {
                (void)sef_lu_commit(false, 21U);
                return 21;
            }
            st = rx;
            ++st.lu_transfers;
        }
        rc = xhcid_hw_attach(&mapped_va, dma, &ops);
        if (rc != 0) {
            (void)sef_lu_commit(false, (uint32_t)rc);
            return 22;
        }
        (void)xhci_enumerate_ports(&g_hc, &ops);
        ++st.scan_count;
        listen_fd = xhcid_bind_socket(sock_path);
        if (listen_fd < 0) {
            xhcid_hw_detach(&mapped_va, &ops);
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (!sef_lu_commit(true, 0U)) {
            /* Do not unlink sock_path: S_old may already have rolled back and rebound it. */
            (void)close(listen_fd);
            xhcid_hw_detach(&mapped_va, &ops);
            return 24;
        }
    } else {
        rc = xhcid_hw_attach(&mapped_va, dma, &ops);
        if (rc != 0) {
            return rc;
        }
        (void)xhci_enumerate_ports(&g_hc, &ops);
        ++st.scan_count;
        listen_fd = xhcid_bind_socket(sock_path);
        if (listen_fd < 0) {
            xhcid_hw_detach(&mapped_va, &ops);
            return 14;
        }
    }

    pcid_claimed = xhcid_pcid_claim(bdf_str, false);
    statefile_written = try_write_statefile(statefile, &st);
    pidfile_written = try_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfd;
        int pr;

        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool handoff_ok;

            sef_lu_clear_request();
            if (pcid_claimed) {
                (void)xhcid_pcid_claim(bdf_str, true);
                pcid_claimed = false;
            }
            if (listen_fd >= 0) {
                (void)close(listen_fd);
                listen_fd = -1;
            }
            (void)unlink(sock_path);
            xhcid_hw_detach(&mapped_va, &ops);
            handoff_ok = sef_lu_handoff(&st, sizeof(st), USB_BUS_LU_VERSION, &outcome);
            if (handoff_ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (handoff_ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            rc = xhcid_hw_attach(&mapped_va, dma, &ops);
            if (rc != 0) {
                return rc;
            }
            (void)xhci_enumerate_ports(&g_hc, &ops);
            ++st.scan_count;
            listen_fd = xhcid_bind_socket(sock_path);
            if (listen_fd < 0) {
                xhcid_hw_detach(&mapped_va, &ops);
                return 14;
            }
            pcid_claimed = xhcid_pcid_claim(bdf_str, false);
            statefile_written = try_write_statefile(statefile, &st);
            pidfile_written = try_write_pidfile(pidfile);
            continue;
        }
        if (!statefile_written) {
            statefile_written = try_write_statefile(statefile, &st);
        }
        if (!pidfile_written) {
            pidfile_written = try_write_pidfile(pidfile);
        }

        pfd.fd = listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, 50);
        if (pr > 0 && (pfd.revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd >= 0) {
                xhcid_handle_client(cfd, &st, &ops);
                (void)close(cfd);
                statefile_written = try_write_statefile(statefile, &st);
            }
        }
    }
}
