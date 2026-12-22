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

#include "lib/fb/bochs_fb.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "micros/device_control.h"
#include "micros/fb.h"
#include "micros/pci_bus.h"
#include "micros/runtime.h"
#include "micros/sandbox.h"
#include "micros/sef.h"
#include "micros/syscall_abi.h"
#include "micros/vt.h"

/*
 * Dynamic RS-supervised pure user-space Bochs VBE DISPI framebuffer driver
 * and 4-VT 80x25 ANSI text console renderer (/sbin/fbd, ADR-0272).
 * Receives ONLY scoped BAR0 VRAM (<= 250 pages) and BAR2 VBE registers (1 page)
 * from RS, serves /dev/fb0 via the acyclic /proc/fb_driver bridge, renders
 * /dev/vtm1..4 onto real bochs-display VRAM, serves /var/run/fb.sock, and
 * supports full SEF Live Update (ADR-0269).
 */
struct vt_screen {
    struct bochs_fb_cell cells[VT_ROWS * VT_COLS];
    uint32_t col;
    uint32_t row;
    uint8_t fg;
    uint8_t bg;
    uint8_t esc_state; /* 0=normal, 1=ESC, 2=CSI */
    uint8_t csi_priv;
    uint32_t csi_params[4];
    uint32_t csi_count;
    uint32_t csi_idx;
    bool dirty;
};

static struct bochs_fb_device g_fb;
static struct vt_screen g_vts[VT_COUNT];
static struct fb_driver_req g_drv_req;
static struct fb_driver_resp g_drv_resp;
static struct fb_sock_req g_cli_req;
static struct fb_sock_resp g_cli_resp;
static uint8_t g_vtm_tmp[256];
static char g_peer_buf[512];

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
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

static bool try_write_statefile(const char *path, const struct fb_lu_state *st)
{
    char buf[192];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(
        buf,
        sizeof(buf),
        "pid=%ld mode=%ux%ux%u reqs=%u dev_ops=%u vt_redraws=%u lu_transfers=%u lu_rollbacks=%u\n",
        (long)getpid(),
        (unsigned)st->xres,
        (unsigned)st->yres,
        (unsigned)st->bpp,
        (unsigned)st->req_count,
        (unsigned)st->dev_ops,
        (unsigned)st->vt_redraws,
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

static bool fbd_pcid_claim(const char *bdf_str, bool release)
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
        memcpy(req.driver_name, "fbd", 4U);
    }
    if (write_full(fd, &req, sizeof(req)) && read_full(fd, &hdr, sizeof(hdr))) {
        ok = (hdr.magic == PCI_BUS_PROTO_MAGIC
              && hdr.version == PCI_BUS_PROTO_VERSION
              && hdr.status == PCI_BUS_OK);
    }
    (void)close(fd);
    return ok;
}

/* --- 4-VT 80x25 ANSI/VT100 screen emulator --- */
static void vt_screen_clear(struct vt_screen *scr)
{
    for (size_t i = 0U; i < VT_ROWS * VT_COLS; ++i) {
        scr->cells[i].ch = ' ';
        scr->cells[i].fg = scr->fg;
        scr->cells[i].bg = scr->bg;
        scr->cells[i].flags = 0U;
    }
    scr->col = 0U;
    scr->row = 0U;
    scr->dirty = true;
}

static void vt_screens_init(void)
{
    for (uint32_t i = 0U; i < VT_COUNT; ++i) {
        static const uint8_t k_banner_bg[VT_COUNT] = { 4U, 2U, 5U, 6U }; /* distinct per-VT banner tint */
        char hdr[32];
        int hn;

        memset(&g_vts[i], 0, sizeof(g_vts[i]));
        g_vts[i].fg = 7U;
        g_vts[i].bg = 0U;
        vt_screen_clear(&g_vts[i]);
        /* Place concise VT identity banner on row 0 */
        hn = snprintf(hdr, sizeof(hdr), "micros VT%u (/dev/tty%u)", (unsigned)(i + 1U), (unsigned)(i + 1U));
        for (uint32_t c = 0U; c < VT_COLS; ++c) {
            g_vts[i].cells[c].ch = (c < (uint32_t)hn) ? (uint8_t)hdr[c] : (uint8_t)' ';
            g_vts[i].cells[c].fg = 15U;
            g_vts[i].cells[c].bg = k_banner_bg[i];
        }
        g_vts[i].row = 1U;
        g_vts[i].col = 0U;
        g_vts[i].dirty = true;
    }
}

static void vt_screen_scroll(struct vt_screen *scr)
{
    /* Preserve row 0 banner; scroll rows 1..VT_ROWS-1 up by 1 */
    for (uint32_t r = 1U; r + 1U < VT_ROWS; ++r) {
        memcpy(&scr->cells[r * VT_COLS], &scr->cells[(r + 1U) * VT_COLS],
               VT_COLS * sizeof(struct bochs_fb_cell));
    }
    for (uint32_t c = 0U; c < VT_COLS; ++c) {
        struct bochs_fb_cell *cell = &scr->cells[(VT_ROWS - 1U) * VT_COLS + c];

        cell->ch = ' ';
        cell->fg = scr->fg;
        cell->bg = scr->bg;
        cell->flags = 0U;
    }
    scr->row = VT_ROWS - 1U;
}

static void vt_screen_put_byte(struct vt_screen *scr, uint8_t ch)
{
    if (scr->esc_state == 1U) {
        if (ch == '[') {
            scr->esc_state = 2U;
            scr->csi_priv = 0U;
            memset(scr->csi_params, 0, sizeof(scr->csi_params));
            scr->csi_count = 0U;
            scr->csi_idx = 0U;
        } else {
            scr->esc_state = 0U;
        }
        return;
    }
    if (scr->esc_state == 2U) {
        if (ch >= 0x30U && ch <= 0x3fU) {
            if (ch >= '0' && ch <= '9') {
                if (scr->csi_idx < 4U) {
                    if (scr->csi_count <= scr->csi_idx) {
                        scr->csi_count = scr->csi_idx + 1U;
                    }
                    scr->csi_params[scr->csi_idx] =
                        scr->csi_params[scr->csi_idx] * 10U + (uint32_t)(ch - '0');
                }
            } else if (ch == ';') {
                ++scr->csi_idx;
                if (scr->csi_idx < 4U && scr->csi_count <= scr->csi_idx) {
                    scr->csi_count = scr->csi_idx + 1U;
                }
            } else {
                /* Private parameter prefix byte ('?', '>', '<', '='): ignore sequence */
                scr->csi_priv = 1U;
            }
            return;
        }
        if (ch >= 0x20U && ch <= 0x2fU) {
            /* Intermediate CSI bytes: consume until final byte 0x40..0x7e */
            scr->csi_priv = 1U;
            return;
        }
        scr->esc_state = 0U;
        if (scr->csi_priv != 0U || ch < 0x40U || ch > 0x7eU) {
            return;
        }
        if (ch == 'J' && scr->csi_params[0] == 2U) {
            vt_screen_clear(scr);
            scr->row = 1U;
        } else if (ch == 'H') {
            uint32_t r = scr->csi_params[0] > 0U ? scr->csi_params[0] - 1U : 1U;
            uint32_t c = scr->csi_count >= 2U && scr->csi_params[1] > 0U ? scr->csi_params[1] - 1U : 0U;

            scr->row = r < VT_ROWS ? r : VT_ROWS - 1U;
            scr->col = c < VT_COLS ? c : VT_COLS - 1U;
        } else if (ch == 'm') {
            uint32_t cnt = scr->csi_count == 0U ? 1U : scr->csi_count;

            if (cnt > 4U) {
                cnt = 4U;
            }
            for (uint32_t i = 0U; i < cnt; ++i) {
                uint32_t p = scr->csi_params[i];

                if (p == 0U) { scr->fg = 7U; scr->bg = 0U; }
                else if (p >= 30U && p <= 37U) { scr->fg = (uint8_t)(p - 30U); }
                else if (p >= 40U && p <= 47U) { scr->bg = (uint8_t)(p - 40U); }
                else if (p >= 90U && p <= 97U) { scr->fg = (uint8_t)(p - 90U + 8U); }
            }
        }
        scr->dirty = true;
        return;
    }

    if (ch == 0x1bU) {
        scr->esc_state = 1U;
        return;
    }
    if (ch == '\r') {
        scr->col = 0U;
        scr->dirty = true;
        return;
    }
    if (ch == '\n') {
        ++scr->row;
        if (scr->row >= VT_ROWS) {
            vt_screen_scroll(scr);
        }
        scr->dirty = true;
        return;
    }
    if (ch == '\b' || ch == 0x7fU) {
        if (scr->col > 0U) {
            --scr->col;
            scr->cells[scr->row * VT_COLS + scr->col].ch = ' ';
        }
        scr->dirty = true;
        return;
    }
    if (ch == '\t') {
        scr->col = (scr->col + 8U) & ~7U;
        if (scr->col >= VT_COLS) {
            scr->col = 0U;
            ++scr->row;
            if (scr->row >= VT_ROWS) {
                vt_screen_scroll(scr);
            }
        }
        scr->dirty = true;
        return;
    }
    if (ch >= 0x20U && ch < 0x7fU) {
        struct bochs_fb_cell *cell = &scr->cells[scr->row * VT_COLS + scr->col];

        cell->ch = ch;
        cell->fg = scr->fg;
        cell->bg = scr->bg;
        ++scr->col;
        if (scr->col >= VT_COLS) {
            scr->col = 0U;
            ++scr->row;
            if (scr->row >= VT_ROWS) {
                vt_screen_scroll(scr);
            }
        }
        scr->dirty = true;
    }
}

static bool query_proc_vt(uint32_t *active_out, uint32_t *gen_out)
{
    char buf[64];
    const char *ap;
    const char *gp;

    if (!read_proc_small("/proc/vt", buf, sizeof(buf))) {
        return false;
    }
    ap = strstr(buf, "active=");
    gp = strstr(buf, "gen=");
    if (ap == NULL || gp == NULL) {
        return false;
    }
    *active_out = (uint32_t)strtoul(ap + 7, NULL, 10);
    *gen_out = (uint32_t)strtoul(gp + 4, NULL, 10);
    return *active_out >= 1U && *active_out <= VT_COUNT;
}

static int fbd_hw_attach(
    uint64_t *vram_va_out,
    uint64_t *reg_va_out,
    struct bochs_fb_ops *ops_out,
    uint32_t xres,
    uint32_t yres,
    uint32_t bpp
)
{
    struct device_policy_spec policy;
    struct device_mmio_map_request req;
    bool got_policy = false;
    uint64_t vram_va = 0U;
    uint64_t reg_va = 0U;

    for (int attempt = 0; attempt < 500; ++attempt) {
        memset(&policy, 0, sizeof(policy));
        if (
            micros_runtime_device_query_policy(&policy) == SYSCALL_ABI_OK
            && policy.window_count >= 2U
            && policy.windows[0].length >= 4096U
            && policy.windows[1].length >= 0x1000U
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
    for (int attempt = 0; attempt < 200; ++attempt) {
        micros_runtime_result_t mr = micros_runtime_device_mmio_map(&req, &vram_va);

        if (mr == SYSCALL_ABI_OK) {
            break;
        }
        if (mr != SYSCALL_ABI_STATE) {
            return 11;
        }
        sleep_ms(1L);
    }
    if (vram_va == 0U) {
        return 11;
    }

    memset(&req, 0, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = policy.windows[1].physical_base;
    req.length = policy.windows[1].length;
    req.quiesce_offset = policy.windows[1].quiesce_offset;
    req.quiesce_value = policy.windows[1].quiesce_value;
    for (int attempt = 0; attempt < 200; ++attempt) {
        micros_runtime_result_t mr = micros_runtime_device_mmio_map(&req, &reg_va);

        if (mr == SYSCALL_ABI_OK) {
            break;
        }
        if (mr != SYSCALL_ABI_STATE) {
            (void)micros_runtime_device_mmio_unmap(vram_va);
            return 12;
        }
        sleep_ms(1L);
    }
    if (reg_va == 0U) {
        (void)micros_runtime_device_mmio_unmap(vram_va);
        return 12;
    }

    ops_out->context = NULL;
    ops_out->read16 = virtio_user_mmio_read16;
    ops_out->write16 = virtio_user_mmio_write16;
    ops_out->fence = virtio_user_fence;

    if (
        !bochs_fb_init(
            &g_fb, ops_out,
            (uintptr_t)vram_va, policy.windows[0].physical_base, (uint32_t)policy.windows[0].length,
            (uintptr_t)reg_va, (uint32_t)policy.windows[1].length,
            xres, yres, bpp
        )
    ) {
        (void)micros_runtime_device_mmio_unmap(reg_va);
        (void)micros_runtime_device_mmio_unmap(vram_va);
        return 13;
    }
    *vram_va_out = vram_va;
    *reg_va_out = reg_va;
    return 0;
}

static void fbd_hw_detach(uint64_t *vram_va, uint64_t *reg_va)
{
    if (*reg_va != 0U) {
        (void)micros_runtime_device_mmio_unmap(*reg_va);
        *reg_va = 0U;
    }
    if (*vram_va != 0U) {
        (void)micros_runtime_device_mmio_unmap(*vram_va);
        *vram_va = 0U;
    }
    g_fb.initialized = false;
}

static int fbd_register_vfs(void)
{
    int fd = open(FB_DRIVER_PROC_PATH, O_RDWR | O_NONBLOCK);

    if (fd < 0) {
        return -1;
    }
    memset(&g_drv_resp, 0, sizeof(g_drv_resp));
    g_drv_resp.op = FB_DRV_OP_REGISTER;
    g_drv_resp.fix = g_fb.fix;
    g_drv_resp.var = g_fb.var;
    if (write(fd, &g_drv_resp, sizeof(g_drv_resp)) != (ssize_t)sizeof(g_drv_resp)) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static void fbd_write_drv_resp(int drv_fd)
{
    for (;;) {
        ssize_t wn = write(drv_fd, &g_drv_resp, sizeof(g_drv_resp));

        if (wn == (ssize_t)sizeof(g_drv_resp)) {
            return;
        }
        if (wn < 0 && errno == EINTR) {
            continue;
        }
        return;
    }
}

static void fbd_refresh_vfs_screeninfo(int drv_fd)
{
    if (drv_fd < 0) {
        return;
    }
    memset(&g_drv_resp, 0, sizeof(g_drv_resp));
    g_drv_resp.op = FB_DRV_OP_REGISTER;
    g_drv_resp.fix = g_fb.fix;
    g_drv_resp.var = g_fb.var;
    fbd_write_drv_resp(drv_fd);
}

static void fbd_service_dev_fb0(
    int drv_fd,
    const struct bochs_fb_ops *ops,
    struct fb_lu_state *st
)
{
    ssize_t n = read(drv_fd, &g_drv_req, sizeof(g_drv_req));

    if (n != (ssize_t)sizeof(g_drv_req)) {
        return;
    }
    memset(&g_drv_resp, 0, sizeof(g_drv_resp));
    g_drv_resp.req_id = g_drv_req.req_id;
    g_drv_resp.op = g_drv_req.op;
    ++st->dev_ops;

    if (g_drv_req.op == FB_DRV_OP_READ) {
        size_t req_len = g_drv_req.length <= FB_DRIVER_CHUNK_MAX
            ? (size_t)g_drv_req.length : (size_t)FB_DRIVER_CHUNK_MAX;
        size_t got = bochs_fb_read_bytes(&g_fb, ops, g_drv_req.offset, g_drv_resp.data, req_len);

        g_drv_resp.status = 0;
        g_drv_resp.length = (uint32_t)got;
    } else if (g_drv_req.op == FB_DRV_OP_WRITE) {
        size_t req_len = g_drv_req.length <= FB_DRIVER_CHUNK_MAX
            ? (size_t)g_drv_req.length : (size_t)FB_DRIVER_CHUNK_MAX;
        size_t put = bochs_fb_write_bytes(&g_fb, ops, g_drv_req.offset, g_drv_req.data, req_len);

        g_drv_resp.status = 0;
        g_drv_resp.length = (uint32_t)put;
    } else if (g_drv_req.op == FB_DRV_OP_SET_VAR) {
        if (bochs_fb_set_mode(&g_fb, ops, g_drv_req.var.xres, g_drv_req.var.yres,
                              g_drv_req.var.bits_per_pixel)) {
            st->xres = g_fb.var.xres;
            st->yres = g_fb.var.yres;
            st->bpp = g_fb.var.bits_per_pixel;
            g_drv_resp.status = 0;
        } else {
            g_drv_resp.status = -EINVAL;
        }
    } else {
        g_drv_resp.status = -EINVAL;
    }
    g_drv_resp.fix = g_fb.fix;
    g_drv_resp.var = g_fb.var;
    fbd_write_drv_resp(drv_fd);
}

static int fbd_bind_socket(const char *sock_path)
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

static __attribute__((noinline)) void fbd_handle_client(
    int cfd,
    int drv_fd,
    const struct bochs_fb_ops *ops,
    struct fb_lu_state *st,
    uint32_t active_vt
)
{
    struct ucred cred;
    socklen_t cred_len = (socklen_t)sizeof(cred);
    bool is_root = false;

    memset(&cred, 0, sizeof(cred));
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0
        && cred_len == (socklen_t)sizeof(cred)) {
        is_root = peer_is_host_root_admin(&cred);
    }
    if (!read_full(cfd, &g_cli_req, sizeof(g_cli_req))) {
        return;
    }
    memset(&g_cli_resp, 0, sizeof(g_cli_resp));
    g_cli_resp.magic = FB_PROTO_MAGIC;
    g_cli_resp.version = FB_PROTO_VERSION;
    g_cli_resp.op = g_cli_req.op;
    if (g_cli_req.magic != FB_PROTO_MAGIC || g_cli_req.version != FB_PROTO_VERSION || g_cli_req.flags != 0U) {
        g_cli_resp.status = FB_SOCK_ERR_INVAL;
        (void)write_full(cfd, &g_cli_resp, sizeof(g_cli_resp));
        return;
    }
    ++st->req_count;

    if (g_cli_req.op == FB_SOCK_OP_INFO || g_cli_req.op == FB_SOCK_OP_STATS) {
        g_cli_resp.active_vt = active_vt;
        g_cli_resp.fix = g_fb.fix;
        if (!is_root) {
            g_cli_resp.fix.smem_start = 0U;
        }
        g_cli_resp.var = g_fb.var;
        g_cli_resp.status = FB_SOCK_OK;
    } else if (g_cli_req.op == FB_SOCK_OP_READ_PIXEL) {
        if (!is_root) {
            g_cli_resp.status = FB_SOCK_ERR_PERM;
        } else if (g_cli_req.x >= g_fb.var.xres || g_cli_req.y >= g_fb.var.yres) {
            g_cli_resp.status = FB_SOCK_ERR_INVAL;
        } else {
            g_cli_resp.active_vt = active_vt;
            g_cli_resp.pixel = bochs_fb_get_pixel(&g_fb, g_cli_req.x, g_cli_req.y);
            g_cli_resp.status = FB_SOCK_OK;
        }
    } else if (g_cli_req.op == FB_SOCK_OP_SET_MODE) {
        if (!is_root) {
            g_cli_resp.status = FB_SOCK_ERR_PERM;
        } else if (bochs_fb_set_mode(&g_fb, ops, g_cli_req.w, g_cli_req.h, g_cli_req.bpp)) {
            st->xres = g_fb.var.xres;
            st->yres = g_fb.var.yres;
            st->bpp = g_fb.var.bits_per_pixel;
            fbd_refresh_vfs_screeninfo(drv_fd);
            g_cli_resp.active_vt = active_vt;
            g_cli_resp.fix = g_fb.fix;
            g_cli_resp.var = g_fb.var;
            g_cli_resp.status = FB_SOCK_OK;
        } else {
            g_cli_resp.status = FB_SOCK_ERR_INVAL;
        }
    } else if (g_cli_req.op == FB_SOCK_OP_FILL_RECT) {
        if (!is_root) {
            g_cli_resp.status = FB_SOCK_ERR_PERM;
        } else {
            bochs_fb_fill_rect(&g_fb, ops, g_cli_req.x, g_cli_req.y, g_cli_req.w, g_cli_req.h, g_cli_req.fg);
            g_cli_resp.active_vt = active_vt;
            g_cli_resp.status = FB_SOCK_OK;
        }
    } else if (g_cli_req.op == FB_SOCK_OP_DRAW_TEXT) {
        if (!is_root) {
            g_cli_resp.status = FB_SOCK_ERR_PERM;
        } else {
            size_t tlen = g_cli_req.text_len <= sizeof(g_cli_req.text)
                ? (size_t)g_cli_req.text_len : sizeof(g_cli_req.text);

            bochs_fb_draw_text(&g_fb, ops, g_cli_req.x, g_cli_req.y, g_cli_req.text, tlen,
                               g_cli_req.fg, g_cli_req.bg);
            g_cli_resp.active_vt = active_vt;
            g_cli_resp.status = FB_SOCK_OK;
        }
    } else {
        g_cli_resp.status = FB_SOCK_ERR_INVAL;
    }

    if (g_cli_resp.status == FB_SOCK_OK) {
        g_cli_resp.req_count = st->req_count;
        g_cli_resp.dev_ops = st->dev_ops;
        g_cli_resp.vt_redraws = st->vt_redraws;
        g_cli_resp.lu_transfers = st->lu_transfers;
        g_cli_resp.lu_rollbacks = st->lu_rollbacks;
    }
    (void)write_full(cfd, &g_cli_resp, sizeof(g_cli_resp));
}

static bool fbd_pump_vts(
    const int vtm_fds[VT_COUNT],
    const struct bochs_fb_ops *ops,
    struct fb_lu_state *st,
    uint32_t *active_vt,
    uint32_t *last_vt_gen
)
{
    uint32_t cur_vt = *active_vt;
    uint32_t cur_gen = *last_vt_gen;

    for (uint32_t i = 0U; i < VT_COUNT; ++i) {
        if (vtm_fds[i] < 0) {
            continue;
        }
        for (uint32_t burst = 0U; burst < 16U; ++burst) {
            ssize_t rn = read(vtm_fds[i], g_vtm_tmp, sizeof(g_vtm_tmp));

            if (rn <= 0) {
                break;
            }
            for (ssize_t k = 0; k < rn; ++k) {
                vt_screen_put_byte(&g_vts[i], g_vtm_tmp[k]);
            }
        }
    }
    if (query_proc_vt(&cur_vt, &cur_gen)) {
        if (cur_vt != *active_vt || cur_gen != *last_vt_gen) {
            *active_vt = cur_vt;
            *last_vt_gen = cur_gen;
            g_vts[*active_vt - 1U].dirty = true;
        }
    }
    if (g_vts[*active_vt - 1U].dirty) {
        bochs_fb_render_cells(&g_fb, ops, g_vts[*active_vt - 1U].cells,
                              VT_COLS, VT_ROWS,
                              g_vts[*active_vt - 1U].col, g_vts[*active_vt - 1U].row);
        g_vts[*active_vt - 1U].dirty = false;
        ++st->vt_redraws;
        return true;
    }
    return false;
}

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    const char *statefile = NULL;
    const char *bdf_str = NULL;
    const char *sock_path = FB_SOCKET_PATH;
    struct bochs_fb_ops ops;
    struct fb_lu_state st;
    uint64_t vram_va = 0U;
    uint64_t reg_va = 0U;
    int drv_fd = -1;
    int listen_fd = -1;
    int vtm_fds[VT_COUNT] = { -1, -1, -1, -1 };
    uint32_t active_vt = 1U;
    uint32_t last_vt_gen = 0U;
    bool pidfile_written = false;
    bool statefile_written = false;
    bool pcid_claimed = false;
    bool is_lu_candidate = false;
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
    memset(&st, 0, sizeof(st));
    st.magic = FB_LU_MAGIC;
    st.version = FB_LU_VERSION;
    st.xres = BOCHS_FB_DEFAULT_XRES;
    st.yres = BOCHS_FB_DEFAULT_YRES;
    st.bpp = BOCHS_FB_DEFAULT_BPP;
    vt_screens_init();

    is_lu_candidate = sef_lu_is_candidate();
    if (is_lu_candidate) {
        struct fb_lu_state rx;
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;

        memset(&rx, 0, sizeof(rx));
        if (!sef_lu_receive_state(&rx, sizeof(rx), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            if (rx_len != sizeof(rx) || rx_ver != FB_LU_VERSION
                || rx.magic != FB_LU_MAGIC || rx.version != FB_LU_VERSION) {
                (void)sef_lu_commit(false, 21U);
                return 21;
            }
            st = rx;
            ++st.lu_transfers;
        }
        rc = fbd_hw_attach(&vram_va, &reg_va, &ops, st.xres, st.yres, st.bpp);
        if (rc != 0) {
            (void)sef_lu_commit(false, (uint32_t)rc);
            return 22;
        }
        drv_fd = fbd_register_vfs();
        listen_fd = fbd_bind_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            fbd_hw_detach(&vram_va, &reg_va);
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (!sef_lu_commit(true, 0U)) {
            (void)close(drv_fd);
            (void)close(listen_fd);
            (void)unlink(sock_path);
            fbd_hw_detach(&vram_va, &reg_va);
            return 24;
        }
    } else {
        rc = fbd_hw_attach(&vram_va, &reg_va, &ops, st.xres, st.yres, st.bpp);
        if (rc != 0) {
            return rc;
        }
        drv_fd = fbd_register_vfs();
        listen_fd = fbd_bind_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            fbd_hw_detach(&vram_va, &reg_va);
            return 14;
        }
    }

    for (uint32_t i = 0U; i < VT_COUNT; ++i) {
        char vp[16] = "/dev/vtm1";

        vp[8] = (char)('1' + i);
        vtm_fds[i] = open(vp, O_RDONLY | O_NONBLOCK);
    }
    pcid_claimed = fbd_pcid_claim(bdf_str, false);
    if (query_proc_vt(&active_vt, &last_vt_gen)) {
        if (!is_lu_candidate) {
            bochs_fb_render_cells(&g_fb, &ops, g_vts[active_vt - 1U].cells,
                                  VT_COLS, VT_ROWS, g_vts[active_vt - 1U].col, g_vts[active_vt - 1U].row);
            ++st.vt_redraws;
        }
        g_vts[active_vt - 1U].dirty = false;
    }
    statefile_written = try_write_statefile(statefile, &st);
    pidfile_written = try_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfds[2 + VT_COUNT];
        nfds_t nfds = 0U;

        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool handoff_ok;

            sef_lu_clear_request();
            if (pcid_claimed) {
                (void)fbd_pcid_claim(bdf_str, true);
                pcid_claimed = false;
            }
            for (uint32_t i = 0U; i < VT_COUNT; ++i) {
                if (vtm_fds[i] >= 0) {
                    (void)close(vtm_fds[i]);
                    vtm_fds[i] = -1;
                }
            }
            if (drv_fd >= 0) { (void)close(drv_fd); drv_fd = -1; }
            if (listen_fd >= 0) { (void)close(listen_fd); listen_fd = -1; }
            (void)unlink(sock_path);
            fbd_hw_detach(&vram_va, &reg_va);

            handoff_ok = sef_lu_handoff(&st, sizeof(st), FB_LU_VERSION, &outcome);
            if (handoff_ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (handoff_ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            rc = fbd_hw_attach(&vram_va, &reg_va, &ops, st.xres, st.yres, st.bpp);
            if (rc != 0) {
                return rc;
            }
            drv_fd = fbd_register_vfs();
            listen_fd = fbd_bind_socket(sock_path);
            if (drv_fd < 0 || listen_fd < 0) {
                if (drv_fd >= 0) (void)close(drv_fd);
                if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
                fbd_hw_detach(&vram_va, &reg_va);
                return 14;
            }
            for (uint32_t i = 0U; i < VT_COUNT; ++i) {
                char vp[16] = "/dev/vtm1";

                vp[8] = (char)('1' + i);
                vtm_fds[i] = open(vp, O_RDONLY | O_NONBLOCK);
            }
            pcid_claimed = fbd_pcid_claim(bdf_str, false);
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

        pfds[nfds++] = (struct pollfd){ .fd = listen_fd, .events = POLLIN, .revents = 0 };
        pfds[nfds++] = (struct pollfd){ .fd = drv_fd, .events = POLLIN, .revents = 0 };
        for (uint32_t i = 0U; i < VT_COUNT; ++i) {
            if (vtm_fds[i] >= 0) {
                pfds[nfds++] = (struct pollfd){ .fd = vtm_fds[i], .events = POLLIN, .revents = 0 };
            }
        }
        (void)poll(pfds, nfds, 25);

        /* Drain VT output & flush active VT redraw BEFORE serving fb.sock clients so
         * FB_SOCK_OP_STATS / FB_SOCK_OP_READ_PIXEL observe up-to-date VT state and pixels. */
        if (fbd_pump_vts(vtm_fds, &ops, &st, &active_vt, &last_vt_gen)) {
            statefile_written = try_write_statefile(statefile, &st);
        }
        if ((pfds[1].revents & POLLIN) != 0) {
            fbd_service_dev_fb0(drv_fd, &ops, &st);
            statefile_written = try_write_statefile(statefile, &st);
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd >= 0) {
                fbd_handle_client(cfd, drv_fd, &ops, &st, active_vt);
                (void)close(cfd);
                statefile_written = try_write_statefile(statefile, &st);
            }
        }
    }
}
