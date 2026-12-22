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

#include "micros/device_control.h"
#include "micros/pci_bus.h"
#include "micros/runtime.h"
#include "micros/sandbox.h"
#include "micros/sef.h"
#include "micros/syscall_abi.h"

/*
 * Dynamic RS-supervised independent user-space PCI bus enumeration and
 * delegation service (/sbin/pcid, ADR-0270). Owns FDT PCIe ECAM via RS
 * DEVICE_CONTROL policy, serves /var/run/pci.sock with VFS-verified
 * SO_PEERCRED root enforcement, and supports SEF Live Update (ADR-0269).
 */
struct pcid_ecam_ctx {
    uint64_t ecam_base;
    uint64_t ecam_size;
    uint8_t bus_start;
    uint64_t mapped_va;
    uint64_t mapped_pa;
};

static inline void pcid_mmio_fence(void)
{
#if defined(__riscv)
    __asm__ volatile("fence iorw, iorw" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static void pcid_ecam_close(struct pcid_ecam_ctx *ctx)
{
    if (ctx->mapped_va != 0U) {
        (void)micros_runtime_device_mmio_unmap(ctx->mapped_va);
        ctx->mapped_va = 0U;
        ctx->mapped_pa = 0U;
    }
}

static bool pcid_ecam_map_bdf(
    struct pcid_ecam_ctx *ctx,
    uint8_t bus,
    uint8_t dev,
    uint8_t func
)
{
    uint64_t rel_bus;
    uint64_t offset;
    uint64_t page_pa;
    struct device_mmio_map_request req;
    uint64_t va = 0U;

    if (bus < ctx->bus_start || dev >= PCIE_MAX_DEVICES || func >= PCIE_MAX_FUNCTIONS) {
        return false;
    }
    rel_bus = (uint64_t)(bus - ctx->bus_start);
    offset = (rel_bus << 20) | ((uint64_t)dev << 15) | ((uint64_t)func << 12);
    if (offset >= ctx->ecam_size || ctx->ecam_size - offset < PCIE_CONFIG_PAGE_SIZE) {
        return false;
    }
    page_pa = ctx->ecam_base + offset;
    if (ctx->mapped_va != 0U && ctx->mapped_pa == page_pa) {
        return true;
    }
    pcid_ecam_close(ctx);
    memset(&req, 0, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = page_pa;
    req.length = PCIE_CONFIG_PAGE_SIZE;
    req.quiesce_offset = DEVICE_QUIESCE_NONE;
    if (micros_runtime_device_mmio_map(&req, &va) != SYSCALL_ABI_OK) {
        return false;
    }
    ctx->mapped_va = va;
    ctx->mapped_pa = page_pa;
    return true;
}

static uint32_t pcid_cfg_read32(
    void *context,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    uint16_t reg
)
{
    struct pcid_ecam_ctx *ctx = (struct pcid_ecam_ctx *)context;
    volatile uint32_t *ptr;
    uint32_t v;

    if ((reg & 3U) != 0U || reg >= PCIE_CONFIG_PAGE_SIZE) {
        return UINT32_C(0xffffffff);
    }
    if (!pcid_ecam_map_bdf(ctx, bus, dev, func)) {
        return UINT32_C(0xffffffff);
    }
    ptr = (volatile uint32_t *)(uintptr_t)(ctx->mapped_va + (uint64_t)reg);
    pcid_mmio_fence();
    v = *ptr;
    pcid_mmio_fence();
    return v;
}

static void pcid_cfg_write32(
    void *context,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    uint16_t reg,
    uint32_t value
)
{
    struct pcid_ecam_ctx *ctx = (struct pcid_ecam_ctx *)context;
    volatile uint32_t *ptr;

    if ((reg & 3U) != 0U || reg >= PCIE_CONFIG_PAGE_SIZE) {
        return;
    }
    if (!pcid_ecam_map_bdf(ctx, bus, dev, func)) {
        return;
    }
    ptr = (volatile uint32_t *)(uintptr_t)(ctx->mapped_va + (uint64_t)reg);
    pcid_mmio_fence();
    *ptr = value;
    pcid_mmio_fence();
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

static bool try_write_statefile(const char *path, const struct pci_bus_state *st)
{
    struct pci_bus_stats_wire s;
    char buf[192];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    pci_bus_export_stats(st, &s);
    n = snprintf(
        buf,
        sizeof(buf),
        "pid=%ld devs=%u claimed=%u scans=%u reqs=%u lu_transfers=%u lu_rollbacks=%u\n",
        (long)getpid(),
        (unsigned)s.device_count,
        (unsigned)s.claimed_count,
        (unsigned)s.scan_count,
        (unsigned)s.req_count,
        (unsigned)s.lu_transfers,
        (unsigned)s.lu_rollbacks
    );
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return true;
    }
    return try_write_atomic_text(path, buf, (size_t)n);
}

static char g_peer_buf[512];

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

static struct device_slot_snapshot g_slot_snap;
static struct pci_bus_dev_wire g_list_wire[PCI_BUS_MAX_DEVICES];

static int pcid_discover_hw(
    struct pcie_bus_info *bus_info_out,
    struct pcid_ecam_ctx *ecam_out,
    struct pcie_ops *ops_out
)
{
    struct device_policy_spec policy;
    const struct device_slot_entry *ecam = NULL;
    const struct device_slot_entry *mmio = NULL;
    bool got_policy = false;

    for (int attempt = 0; attempt < 500; ++attempt) {
        memset(&policy, 0, sizeof(policy));
        if (
            micros_runtime_device_query_policy(&policy) == SYSCALL_ABI_OK
            && policy.window_count != 0U
        ) {
            got_policy = true;
            break;
        }
        sleep_ms(1L);
    }
    if (!got_policy) {
        return 10;
    }
    memset(&g_slot_snap, 0, sizeof(g_slot_snap));
    if (micros_runtime_device_query_slots(&g_slot_snap) != SYSCALL_ABI_OK) {
        return 11;
    }
    for (uint32_t i = 0U; i < g_slot_snap.slot_count && i < DEVICE_MAX_SLOTS; ++i) {
        if (g_slot_snap.slots[i].bus_kind == DEVICE_BUS_PCIE_ECAM) {
            ecam = &g_slot_snap.slots[i];
        } else if (g_slot_snap.slots[i].bus_kind == DEVICE_BUS_PCIE_MMIO) {
            mmio = &g_slot_snap.slots[i];
        }
    }
    if (ecam == NULL) {
        return 12;
    }
    memset(bus_info_out, 0, sizeof(*bus_info_out));
    bus_info_out->ecam_base = ecam->physical_base;
    bus_info_out->ecam_size = ecam->length;
    bus_info_out->intx_irqs[0] = ecam->aux & 0xffU;
    bus_info_out->intx_irqs[1] = (ecam->aux >> 8) & 0xffU;
    bus_info_out->intx_irqs[2] = (ecam->aux >> 16) & 0xffU;
    bus_info_out->intx_irqs[3] = (ecam->aux >> 24) & 0xffU;
    if (mmio != NULL) {
        bus_info_out->mmio32_base = mmio->physical_base;
        bus_info_out->mmio32_size = mmio->length;
        bus_info_out->bus_start = (uint8_t)(mmio->aux & 0xffU);
        bus_info_out->bus_end = (uint8_t)((mmio->aux >> 8) & 0xffU);
    } else {
        bus_info_out->bus_start = 0U;
        bus_info_out->bus_end = 0U;
    }

    memset(ecam_out, 0, sizeof(*ecam_out));
    ecam_out->ecam_base = bus_info_out->ecam_base;
    ecam_out->ecam_size = bus_info_out->ecam_size;
    ecam_out->bus_start = bus_info_out->bus_start;
    ops_out->context = ecam_out;
    ops_out->cfg_read32 = pcid_cfg_read32;
    ops_out->cfg_write32 = pcid_cfg_write32;
    return 0;
}

static int pcid_bind_socket(const char *sock_path)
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

static void pcid_handle_client(
    int cfd,
    struct pci_bus_state *st,
    struct pcid_ecam_ctx *ecam,
    const struct pcie_ops *ops
)
{
    struct ucred cred;
    socklen_t cred_len = (socklen_t)sizeof(cred);
    bool is_root = false;
    uint64_t peer_pid = 0U;
    struct pci_bus_req req;
    struct pci_bus_resp_hdr hdr;

    memset(&cred, 0, sizeof(cred));
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0
        && cred_len == (socklen_t)sizeof(cred)) {
        is_root = peer_is_host_root_admin(&cred);
        peer_pid = (uint64_t)cred.pid;
    }
    if (!read_full(cfd, &req, sizeof(req))) {
        return;
    }
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = PCI_BUS_PROTO_MAGIC;
    hdr.version = PCI_BUS_PROTO_VERSION;
    hdr.op = req.op;
    if (req.magic != PCI_BUS_PROTO_MAGIC || req.version != PCI_BUS_PROTO_VERSION) {
        hdr.status = PCI_BUS_ERR_INVAL;
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    ++st->req_count;

    if (req.op == PCI_BUS_OP_LIST) {
        size_t n = pci_bus_export_list(st, g_list_wire, PCI_BUS_MAX_DEVICES);

        hdr.status = PCI_BUS_OK;
        hdr.count = (uint32_t)n;
        if (write_full(cfd, &hdr, sizeof(hdr)) && n > 0U) {
            (void)write_full(cfd, g_list_wire, n * sizeof(g_list_wire[0]));
        }
        return;
    }
    if (req.op == PCI_BUS_OP_CLAIM) {
        if (memchr(req.driver_name, '\0', sizeof(req.driver_name)) == NULL) {
            hdr.status = PCI_BUS_ERR_INVAL;
        } else {
            hdr.status = pci_bus_claim(
                st, req.bus, req.dev, req.func, req.driver_name, peer_pid, is_root
            );
        }
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    if (req.op == PCI_BUS_OP_RELEASE) {
        hdr.status = pci_bus_release(st, req.bus, req.dev, req.func, is_root);
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    if (req.op == PCI_BUS_OP_ENABLE_BAR0) {
        uint64_t bbase = 0U;
        uint64_t bsize = 0U;

        if (req.reg_offset > 5U) {
            hdr.status = PCI_BUS_ERR_INVAL;
        } else {
            hdr.status = pci_bus_enable_bar(
                st, ops, req.bus, req.dev, req.func, (uint8_t)req.reg_offset,
                is_root, &bbase, &bsize
            );
            pcid_ecam_close(ecam);
        }
        hdr.aux64 = bbase;
        hdr.value = (uint32_t)bsize;
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    if (req.op == PCI_BUS_OP_CFG_READ32) {
        uint32_t val = 0U;

        hdr.status = pci_bus_cfg_read32(
            st, ops, req.bus, req.dev, req.func, req.reg_offset, is_root, &val
        );
        pcid_ecam_close(ecam);
        hdr.value = val;
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    if (req.op == PCI_BUS_OP_RESCAN) {
        if (!is_root) {
            hdr.status = PCI_BUS_ERR_PERM;
        } else {
            hdr.count = (uint32_t)pci_bus_rescan(st, ops);
            pcid_ecam_close(ecam);
            hdr.status = PCI_BUS_OK;
        }
        (void)write_full(cfd, &hdr, sizeof(hdr));
        return;
    }
    if (req.op == PCI_BUS_OP_STATS) {
        struct pci_bus_stats_wire stats;

        pci_bus_export_stats(st, &stats);
        hdr.status = PCI_BUS_OK;
        hdr.count = 1U;
        if (write_full(cfd, &hdr, sizeof(hdr))) {
            (void)write_full(cfd, &stats, sizeof(stats));
        }
        return;
    }

    hdr.status = PCI_BUS_ERR_INVAL;
    (void)write_full(cfd, &hdr, sizeof(hdr));
}

static struct pci_bus_state g_pci_state;
static struct pci_bus_lu_state g_lu_buf;

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    const char *statefile = NULL;
    const char *sock_path = PCI_BUS_SOCKET_PATH;
    struct pcie_bus_info bus_info;
    struct pcid_ecam_ctx ecam;
    struct pcie_ops ops;
    int listen_fd = -1;
    bool pidfile_written = false;
    bool statefile_written = false;
    int rc;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-S") == 0 && i + 1 < argc) {
            statefile = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        }
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)sef_lu_init();

    if (sef_lu_is_candidate()) {
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;

        memset(&g_lu_buf, 0, sizeof(g_lu_buf));
        if (!sef_lu_receive_state(&g_lu_buf, sizeof(g_lu_buf), &rx_len, &rx_ver)) {
            return 20;
        }
        rc = pcid_discover_hw(&bus_info, &ecam, &ops);
        if (rc != 0) {
            (void)sef_lu_commit(false, (uint32_t)rc);
            return 22;
        }
        pci_bus_init(&g_pci_state, &bus_info);
        (void)pci_bus_rescan(&g_pci_state, &ops);
        pcid_ecam_close(&ecam);
        if (rx_len != 0U) {
            if (rx_len != sizeof(g_lu_buf) || rx_ver != PCI_BUS_LU_VERSION
                || !pci_bus_restore_lu_state(&g_pci_state, &g_lu_buf)) {
                (void)sef_lu_commit(false, 21U);
                return 21;
            }
        }
        listen_fd = pcid_bind_socket(sock_path);
        if (listen_fd < 0) {
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (!sef_lu_commit(true, 0U)) {
            (void)close(listen_fd);
            (void)unlink(sock_path);
            return 24;
        }
    } else {
        rc = pcid_discover_hw(&bus_info, &ecam, &ops);
        if (rc != 0) {
            return rc;
        }
        pci_bus_init(&g_pci_state, &bus_info);
        (void)pci_bus_rescan(&g_pci_state, &ops);
        pcid_ecam_close(&ecam);
        listen_fd = pcid_bind_socket(sock_path);
        if (listen_fd < 0) {
            return 14;
        }
    }

    statefile_written = try_write_statefile(statefile, &g_pci_state);
    pidfile_written = try_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfd;
        int pr;

        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool handoff_ok;

            sef_lu_clear_request();
            pcid_ecam_close(&ecam);
            if (listen_fd >= 0) {
                (void)close(listen_fd);
                listen_fd = -1;
            }
            (void)unlink(sock_path);
            pci_bus_save_lu_state(&g_pci_state, &g_lu_buf);
            handoff_ok = sef_lu_handoff(&g_lu_buf, sizeof(g_lu_buf), PCI_BUS_LU_VERSION, &outcome);
            if (handoff_ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (handoff_ok && outcome == SEF_LU_ROLLBACK) {
                ++g_pci_state.lu_rollbacks;
            }
            rc = pcid_discover_hw(&bus_info, &ecam, &ops);
            if (rc != 0) {
                return rc;
            }
            listen_fd = pcid_bind_socket(sock_path);
            if (listen_fd < 0) {
                return 14;
            }
            statefile_written = try_write_statefile(statefile, &g_pci_state);
            pidfile_written = try_write_pidfile(pidfile);
            continue;
        }

        if (!statefile_written) {
            statefile_written = try_write_statefile(statefile, &g_pci_state);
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
                pcid_handle_client(cfd, &g_pci_state, &ecam, &ops);
                (void)close(cfd);
                statefile_written = try_write_statefile(statefile, &g_pci_state);
            }
        }
    }
}
