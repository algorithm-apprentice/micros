#include <time.h>

#include "lib/fs/p9_fs.h"
#include "lib/virtio/virtio_9p.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "micros/device_control.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "user/fs/userfs_daemon.h"

/*
 * Dynamic RS-supervised independent pure user-space VirtIO-9p (9P2000.L)
 * filesystem server (/sbin/p9fsd, Milestone 27.1, ADR-0277).
 * Receives exclusive VirtIO-9p MMIO (1 page, 0x70:0 crash quiesce) and 7 DMA
 * pages from RS via DEVICE_CONTROL, negotiates 9P2000.L directly with the host,
 * registers ("9p", tag) on /proc/fs_driver, and supports SEF Live Update with
 * open-handle path serialization & hardware handoff as well as RS crash recovery.
 */

struct p9d_dma_arena {
    struct virtio_9p_queue_pool queues;
    struct virtio_9p_bounce bounce;
};

_Static_assert(
    sizeof(struct p9d_dma_arena) == 7U * 4096U,
    "p9d_dma_arena must occupy exactly 7 DMA pages"
);

static uint8_t g_p9_dma_raw[sizeof(struct p9d_dma_arena) + VIRTIO_DMA_PAGE_SIZE];
static struct virtio_dma_region g_dma_reg;
static struct virtio_mmio_ops g_mmio_ops;
static struct virtio_9p_device g_v9p_dev;
static uint64_t g_mapped_va;
static bool g_hw_attached;

static struct p9_fs_state g_p9;
static struct userfs_req g_req;
static struct userfs_resp g_resp;
static uint8_t g_lu_buf[PM_SERVICE_LU_STATE_MAX];

static struct p9d_dma_arena *p9d_dma_arena(void)
{
    return (struct p9d_dma_arena *)virtio_align_page(g_p9_dma_raw);
}

static void p9d_sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static bool p9d_io_transact(
    void *ctx,
    const uint8_t *tx,
    uint32_t tx_len,
    uint8_t *rx,
    uint32_t rx_cap,
    uint32_t *rx_len_out
)
{
    struct virtio_9p_bounce *bounce = &p9d_dma_arena()->bounce;
    uint32_t got = 0U;

    (void)ctx;
    if (!g_hw_attached || tx_len > P9_MAX_MESSAGE_SIZE || rx_cap > P9_MAX_MESSAGE_SIZE) {
        return false;
    }
    memcpy(bounce->tx, tx, tx_len);
    if (!virtio_9p_transact(&g_v9p_dev, bounce, &g_mmio_ops, tx_len, rx_cap, &got)) {
        return false;
    }
    memcpy(rx, bounce->rx, got);
    *rx_len_out = got;
    return true;
}

static bool p9d_hw_attach(bool readonly, const struct p9_fs_io *io)
{
    struct device_policy_spec policy;
    struct device_mmio_map_request req;
    struct p9d_dma_arena *arena = p9d_dma_arena();
    bool got_policy = false;
    uint64_t mapped_va = 0U;

    for (int attempt = 0; attempt < 500; ++attempt) {
        memset(&policy, 0, sizeof(policy));
        if (micros_runtime_device_query_policy(&policy) == SYSCALL_ABI_OK
            && policy.window_count != 0U
            && policy.windows[0].length >= 0x1000U
            && policy.max_dma_pages >= 7U) {
            got_policy = true;
            break;
        }
        p9d_sleep_ms(1L);
    }
    if (!got_policy) {
        return false;
    }

    memset(&req, 0, sizeof(req));
    req.version = DEVICE_CONTROL_VERSION;
    req.physical_base = policy.windows[0].physical_base;
    req.length = policy.windows[0].length;
    req.quiesce_offset = policy.windows[0].quiesce_offset;
    req.quiesce_value = policy.windows[0].quiesce_value;
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (micros_runtime_device_mmio_map(&req, &mapped_va) == SYSCALL_ABI_OK) {
            break;
        }
        mapped_va = 0U;
        p9d_sleep_ms(1L);
    }
    if (mapped_va == 0U) {
        return false;
    }

    memset(&g_dma_reg, 0, sizeof(g_dma_reg));
    g_dma_reg.va_base = (uintptr_t)arena;
    g_dma_reg.page_count = sizeof(*arena) / VIRTIO_DMA_PAGE_SIZE;
    if (micros_runtime_device_dma_pin(g_dma_reg.va_base, g_dma_reg.page_count, g_dma_reg.pas)
        != SYSCALL_ABI_OK) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        return false;
    }
    g_mmio_ops = virtio_user_make_ops(&g_dma_reg);
    if (!virtio_9p_init_mapped(
            &g_v9p_dev,
            &arena->queues.queues[0],
            &g_mmio_ops,
            (uintptr_t)mapped_va,
            policy.windows[0].physical_base,
            0U,
            0U,
            0U
        )) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
        return false;
    }

    g_mapped_va = mapped_va;
    g_hw_attached = true;
    if (!p9_fs_mount(&g_p9, io, g_v9p_dev.info.max_message_size, readonly)) {
        g_mmio_ops.write32(g_mmio_ops.context, (uintptr_t)g_mapped_va, VIRTIO_MMIO_REG_STATUS, 0U);
        g_mmio_ops.fence(g_mmio_ops.context);
        virtio_9p_reset(&g_v9p_dev);
        (void)micros_runtime_device_mmio_unmap(g_mapped_va);
        (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
        g_mapped_va = 0U;
        g_hw_attached = false;
        return false;
    }
    return true;
}

static void p9d_hw_detach(const struct p9_fs_io *io)
{
    if (!g_hw_attached) {
        return;
    }
    p9_fs_unmount(&g_p9, io);
    /* Strict teardown order: quiesce device & unmap MMIO BEFORE unpinning DMA. */
    g_mmio_ops.write32(g_mmio_ops.context, (uintptr_t)g_mapped_va, VIRTIO_MMIO_REG_STATUS, 0U);
    g_mmio_ops.fence(g_mmio_ops.context);
    virtio_9p_reset(&g_v9p_dev);
    (void)micros_runtime_device_mmio_unmap(g_mapped_va);
    (void)micros_runtime_device_dma_unpin(g_dma_reg.va_base, g_dma_reg.page_count);
    g_mapped_va = 0U;
    g_hw_attached = false;
}

static bool p9d_pack_lu(const struct userfs_lu_state *st, size_t *total_out)
{
    size_t ser_len = 0U;

    if (sizeof(*st) >= sizeof(g_lu_buf)) {
        return false;
    }
    memcpy(g_lu_buf, st, sizeof(*st));
    if (!p9_fs_serialize(&g_p9, g_lu_buf + sizeof(*st), sizeof(g_lu_buf) - sizeof(*st), &ser_len)) {
        return false;
    }
    *total_out = sizeof(*st) + ser_len;
    return true;
}

int main(int argc, char **argv)
{
    const char *fs_type = "9p";
    const char *tag_arg = NULL;
    const char *sock_path = P9FS_SOCKET_PATH;
    const char *pidfile = NULL;
    const char *statefile = NULL;
    bool readonly = false;
    char active_tag[USERFS_TAG_MAX];
    struct p9_fs_io io = { .ctx = NULL, .transact = p9d_io_transact };
    struct userfs_lu_state st;
    int drv_fd = -1;
    int listen_fd = -1;
    bool pid_written = false;
    bool state_written = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-F") == 0 && i + 1 < argc) {
            fs_type = argv[++i];
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            tag_arg = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-S") == 0 && i + 1 < argc) {
            statefile = argv[++i];
        } else if (strcmp(argv[i], "-r") == 0) {
            readonly = true;
        }
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)sef_lu_init();
    memset(&st, 0, sizeof(st));
    st.magic = USERFS_LU_MAGIC;
    st.version = USERFS_LU_VERSION;
    memset(active_tag, 0, sizeof(active_tag));

    if (sef_lu_is_candidate()) {
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;
        bool have_ser = false;

        if (!sef_lu_receive_state(g_lu_buf, sizeof(g_lu_buf), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            struct userfs_lu_state rx;

            if (rx_len < sizeof(rx) || rx_ver != USERFS_LU_VERSION) {
                (void)sef_lu_commit(false, 21U);
                return 21;
            }
            memcpy(&rx, g_lu_buf, sizeof(rx));
            if (rx.magic != USERFS_LU_MAGIC || rx.version != USERFS_LU_VERSION) {
                (void)sef_lu_commit(false, 22U);
                return 22;
            }
            st = rx;
            ++st.lu_transfers;
            have_ser = rx_len > sizeof(rx);
        }
        if (!p9d_hw_attach(readonly, &io)) {
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (have_ser && !p9_fs_deserialize(
                &g_p9, &io, g_lu_buf + sizeof(st), rx_len - sizeof(st)
            )) {
            p9d_hw_detach(&io);
            (void)sef_lu_commit(false, 24U);
            return 24;
        }
        strncpy(
            active_tag,
            (tag_arg != NULL && tag_arg[0] != '\0') ? tag_arg : g_v9p_dev.info.tag,
            sizeof(active_tag) - 1U
        );
        drv_fd = ufs_open_and_register(
            fs_type, active_tag, p9_fs_root_node_id(&g_p9), g_p9.readonly, &g_resp
        );
        listen_fd = ufs_bind_ctl_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            p9d_hw_detach(&io);
            (void)sef_lu_commit(false, 25U);
            return 25;
        }
        if (!sef_lu_commit(true, 0U)) {
            (void)close(drv_fd);
            (void)close(listen_fd);
            p9d_hw_detach(&io);
            return 26;
        }
    } else {
        if (!p9d_hw_attach(readonly, &io)) {
            (void)fprintf(stderr, "p9fsd: failed to attach VirtIO-9p hardware\n");
            return 10;
        }
        strncpy(
            active_tag,
            (tag_arg != NULL && tag_arg[0] != '\0') ? tag_arg : g_v9p_dev.info.tag,
            sizeof(active_tag) - 1U
        );
        drv_fd = ufs_open_and_register(
            fs_type, active_tag, p9_fs_root_node_id(&g_p9), g_p9.readonly, &g_resp
        );
        listen_fd = ufs_bind_ctl_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            p9d_hw_detach(&io);
            return 11;
        }
    }

    state_written = ufs_write_statefile(statefile, fs_type, active_tag, &st);
    pid_written = ufs_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfds[2];

        if (sef_lu_requested()) {
            size_t packed_len = 0U;
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool ok;

            sef_lu_clear_request();
            if (!p9d_pack_lu(&st, &packed_len)) {
                (void)sef_lu_refuse((uint32_t)ENOSPC);
                continue;
            }
            ufs_detach_lu(&drv_fd, &g_resp);
            if (listen_fd >= 0) {
                (void)close(listen_fd);
                listen_fd = -1;
            }
            (void)unlink(sock_path);
            p9d_hw_detach(&io);

            ok = sef_lu_handoff(g_lu_buf, packed_len, USERFS_LU_VERSION, &outcome);
            if (ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            if (!p9d_hw_attach(readonly, &io)) {
                return 12;
            }
            if (packed_len > sizeof(st)
                && !p9_fs_deserialize(&g_p9, &io, g_lu_buf + sizeof(st), packed_len - sizeof(st))) {
                p9d_hw_detach(&io);
                return 14;
            }
            drv_fd = ufs_open_and_register(
                fs_type, active_tag, p9_fs_root_node_id(&g_p9), g_p9.readonly, &g_resp
            );
            listen_fd = ufs_bind_ctl_socket(sock_path);
            if (drv_fd < 0 || listen_fd < 0) {
                if (drv_fd >= 0) (void)close(drv_fd);
                if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
                p9d_hw_detach(&io);
                return 13;
            }
            state_written = ufs_write_statefile(statefile, fs_type, active_tag, &st);
            pid_written = ufs_write_pidfile(pidfile);
            continue;
        }

        if (!state_written) state_written = ufs_write_statefile(statefile, fs_type, active_tag, &st);
        if (!pid_written) pid_written = ufs_write_pidfile(pidfile);

        pfds[0] = (struct pollfd){ .fd = drv_fd, .events = POLLIN, .revents = 0 };
        pfds[1] = (struct pollfd){ .fd = listen_fd, .events = POLLIN, .revents = 0 };
        if (poll(pfds, 2U, 50) <= 0) {
            continue;
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            ssize_t n = read(drv_fd, &g_req, sizeof(g_req));

            if (n == (ssize_t)sizeof(g_req)) {
                p9_fs_handle_request(&g_p9, &io, &g_req, &g_resp);
                ++st.fs_ops;
                (void)ufs_write_full(drv_fd, &g_resp, sizeof(g_resp));
                state_written = ufs_write_statefile(statefile, fs_type, active_tag, &st);
            }
        }
        if ((pfds[1].revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd >= 0) {
                ufs_serve_ctl_client(cfd, fs_type, active_tag, g_p9.readonly, &st);
                (void)close(cfd);
            }
        }
    }
}
