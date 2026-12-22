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
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "lib/virtio/virtio_input.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "micros/device_control.h"
#include "micros/input.h"
#include "micros/runtime.h"
#include "micros/sef.h"
#include "micros/syscall_abi.h"
#include "micros/vt.h"

/*
 * Dynamic RS-supervised pure user-space VirtIO-Input (keyboard) driver
 * (/sbin/inputd, ADR-0272). Receives ONLY 1 MMIO page (0x70:0 crash quiesce)
 * and 1 DMA page from RS, drains real virtio-keyboard-device evdev events,
 * feeds /dev/input/event0 via /proc/input_driver, handles Alt+F1..F4 VT
 * switching via /dev/tty0 ioctl(VT_ACTIVATE), injects translated keystrokes
 * into the active VT via /dev/vtm0, serves /var/run/input.sock, and supports
 * full SEF Live Update (ADR-0269).
 */
_Static_assert(
    VIRTIO_INPUT_DMA_PAGE_COUNT <= VIRTIO_DMA_REGION_MAX_PAGES
        && VIRTIO_INPUT_DMA_PAGE_COUNT <= DEVICE_DMA_PIN_BATCH_MAX,
    "virtio-input DMA page count must fit region and pin batch"
);

static uint8_t g_in_dma_raw[sizeof(struct virtio_input_dma) + VIRTIO_DMA_PAGE_SIZE];
static struct virtio_dma_region g_dma_reg;
static struct virtio_input_device g_dev;

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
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

static bool try_write_statefile(const char *path, const struct input_lu_state *st)
{
    char buf[192];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(
        buf,
        sizeof(buf),
        "pid=%ld dev=\"%s\" hw_events=%u vt_switches=%u lu_transfers=%u lu_rollbacks=%u\n",
        (long)getpid(),
        g_dev.dev_name,
        (unsigned)st->hw_events,
        (unsigned)st->vt_switches,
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

static int inputd_hw_attach(
    uint64_t *mapped_va_out,
    struct virtio_input_dma *dma,
    struct virtio_mmio_ops *ops_out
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
            && policy.max_dma_pages >= VIRTIO_INPUT_DMA_PAGE_COUNT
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
        micros_runtime_result_t mr = micros_runtime_device_mmio_map(&req, &mapped_va);

        if (mr == SYSCALL_ABI_OK) {
            break;
        }
        if (mr != SYSCALL_ABI_STATE) {
            return 11;
        }
        sleep_ms(1L);
    }
    if (mapped_va == 0U) {
        return 11;
    }

    memset(dma, 0, sizeof(*dma));
    memset(&g_dma_reg, 0, sizeof(g_dma_reg));
    g_dma_reg.va_base = (uintptr_t)dma;
    g_dma_reg.page_count = VIRTIO_INPUT_DMA_PAGE_COUNT;
    if (
        micros_runtime_device_dma_pin(
            g_dma_reg.va_base, g_dma_reg.page_count, g_dma_reg.pas
        ) != SYSCALL_ABI_OK
    ) {
        g_dma_reg.page_count = 0U;
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        return 12;
    }

    *ops_out = virtio_user_make_ops(&g_dma_reg);
    if (!virtio_input_init_mapped(&g_dev, dma, ops_out, (uintptr_t)mapped_va, 0U)) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
        g_dma_reg.page_count = 0U;
        return 13;
    }
    *mapped_va_out = mapped_va;
    return 0;
}

static void inputd_hw_detach(uint64_t *mapped_va, const struct virtio_mmio_ops *ops)
{
    if (*mapped_va != 0U) {
        virtio_input_quiesce(&g_dev, ops);
        (void)micros_runtime_device_mmio_unmap(*mapped_va);
        *mapped_va = 0U;
    }
    if (g_dma_reg.page_count != 0U) {
        (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
        g_dma_reg.page_count = 0U;
    }
}

static int inputd_open_vfs_driver(void)
{
    int fd = open(INPUT_DRIVER_PROC_PATH, O_WRONLY);
    struct input_driver_packet pkt;

    if (fd < 0) {
        return -1;
    }
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = INPUT_DRV_MSG_SET_NAME;
    strncpy(pkt.u.name, g_dev.dev_name, sizeof(pkt.u.name) - 1U);
    (void)write(fd, &pkt, sizeof(pkt));
    return fd;
}

static int inputd_bind_socket(const char *sock_path)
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

static bool inputd_drain_hw(
    const struct virtio_mmio_ops *ops,
    int drv_fd,
    int vtm0_fd,
    int tty0_fd,
    struct input_lu_state *st
)
{
    struct virtio_input_event raw;
    bool got_any = false;

    while (virtio_input_poll_event(&g_dev, ops, &raw)) {
        struct input_driver_packet pkt;
        struct timespec ts;

        got_any = true;
        ++st->hw_events;
        memset(&ts, 0, sizeof(ts));
        (void)clock_gettime(CLOCK_MONOTONIC, &ts);

        memset(&pkt, 0, sizeof(pkt));
        pkt.kind = INPUT_DRV_MSG_EVENT;
        pkt.u.ev.tv_sec = (int64_t)ts.tv_sec;
        pkt.u.ev.tv_usec = (int64_t)(ts.tv_nsec / 1000L);
        pkt.u.ev.type = raw.type;
        pkt.u.ev.code = raw.code;
        pkt.u.ev.value = (int32_t)raw.value;
        if (drv_fd >= 0) {
            (void)write(drv_fd, &pkt, sizeof(pkt));
        }

        if (raw.type == EV_KEY) {
            struct virtio_input_key_action act;

            virtio_input_translate_key(&st->mod_mask, raw.code, raw.value, &act);
            if (act.vt_switch != 0U && tty0_fd >= 0) {
                if (ioctl(tty0_fd, VT_ACTIVATE, (int)act.vt_switch) == 0) {
                    ++st->vt_switches;
                }
            } else if (act.text_len > 0U && vtm0_fd >= 0) {
                (void)write(vtm0_fd, act.text, act.text_len);
            }
        }
    }
    if (got_any) {
        virtio_input_ack_irq(&g_dev, ops);
    }
    return got_any;
}

static void inputd_handle_client(int cfd, const struct input_lu_state *st)
{
    struct input_sock_req req;
    struct input_sock_resp resp;

    if (!read_full(cfd, &req, sizeof(req))) {
        return;
    }
    memset(&resp, 0, sizeof(resp));
    resp.magic = INPUT_PROTO_MAGIC;
    resp.version = INPUT_PROTO_VERSION;
    resp.op = req.op;
    if (req.magic != INPUT_PROTO_MAGIC || req.version != INPUT_PROTO_VERSION
        || req.flags != 0U || req.op != INPUT_SOCK_OP_STATS) {
        resp.status = -EINVAL;
        (void)write_full(cfd, &resp, sizeof(resp));
        return;
    }
    resp.status = 0;
    resp.hw_events = st->hw_events;
    resp.vt_switches = st->vt_switches;
    resp.lu_transfers = st->lu_transfers;
    resp.lu_rollbacks = st->lu_rollbacks;
    strncpy(resp.dev_name, g_dev.dev_name, sizeof(resp.dev_name) - 1U);
    (void)write_full(cfd, &resp, sizeof(resp));
}

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    const char *statefile = NULL;
    const char *sock_path = INPUT_SOCKET_PATH;
    struct virtio_input_dma *dma;
    struct virtio_mmio_ops ops;
    struct input_lu_state st;
    uint64_t mapped_va = 0U;
    int drv_fd = -1;
    int vtm0_fd = -1;
    int tty0_fd = -1;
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
    dma = (struct virtio_input_dma *)virtio_align_page(g_in_dma_raw);
    memset(&st, 0, sizeof(st));
    st.magic = INPUT_LU_MAGIC;
    st.version = INPUT_LU_VERSION;

    if (sef_lu_is_candidate()) {
        struct input_lu_state rx;
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;

        memset(&rx, 0, sizeof(rx));
        if (!sef_lu_receive_state(&rx, sizeof(rx), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            if (rx_len != sizeof(rx) || rx_ver != INPUT_LU_VERSION
                || rx.magic != INPUT_LU_MAGIC || rx.version != INPUT_LU_VERSION) {
                (void)sef_lu_commit(false, 21U);
                return 21;
            }
            st = rx;
            ++st.lu_transfers;
        }
        rc = inputd_hw_attach(&mapped_va, dma, &ops);
        if (rc != 0) {
            (void)sef_lu_commit(false, (uint32_t)rc);
            return 22;
        }
        drv_fd = inputd_open_vfs_driver();
        listen_fd = inputd_bind_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            inputd_hw_detach(&mapped_va, &ops);
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (!sef_lu_commit(true, 0U)) {
            (void)close(drv_fd);
            (void)close(listen_fd);
            (void)unlink(sock_path);
            inputd_hw_detach(&mapped_va, &ops);
            return 24;
        }
    } else {
        rc = inputd_hw_attach(&mapped_va, dma, &ops);
        if (rc != 0) {
            return rc;
        }
        drv_fd = inputd_open_vfs_driver();
        listen_fd = inputd_bind_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            inputd_hw_detach(&mapped_va, &ops);
            return 14;
        }
    }

    vtm0_fd = open("/dev/vtm0", O_WRONLY);
    tty0_fd = open("/dev/tty0", O_RDWR);
    statefile_written = try_write_statefile(statefile, &st);
    pidfile_written = try_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfd;
        int pr;

        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool handoff_ok;

            sef_lu_clear_request();
            if (vtm0_fd >= 0) { (void)close(vtm0_fd); vtm0_fd = -1; }
            if (tty0_fd >= 0) { (void)close(tty0_fd); tty0_fd = -1; }
            if (drv_fd >= 0) { (void)close(drv_fd); drv_fd = -1; }
            if (listen_fd >= 0) { (void)close(listen_fd); listen_fd = -1; }
            (void)unlink(sock_path);
            inputd_hw_detach(&mapped_va, &ops);

            handoff_ok = sef_lu_handoff(&st, sizeof(st), INPUT_LU_VERSION, &outcome);
            if (handoff_ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (handoff_ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            rc = inputd_hw_attach(&mapped_va, dma, &ops);
            if (rc != 0) {
                return rc;
            }
            drv_fd = inputd_open_vfs_driver();
            listen_fd = inputd_bind_socket(sock_path);
            if (drv_fd < 0 || listen_fd < 0) {
                if (drv_fd >= 0) (void)close(drv_fd);
                if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
                inputd_hw_detach(&mapped_va, &ops);
                return 14;
            }
            vtm0_fd = open("/dev/vtm0", O_WRONLY);
            tty0_fd = open("/dev/tty0", O_RDWR);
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

        if (inputd_drain_hw(&ops, drv_fd, vtm0_fd, tty0_fd, &st)) {
            statefile_written = try_write_statefile(statefile, &st);
        }

        pfd.fd = listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, 10);
        if (pr > 0 && (pfd.revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd >= 0) {
                inputd_handle_client(cfd, &st);
                (void)close(cfd);
            }
        }
    }
}
