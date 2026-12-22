#include "lib/fs/vfat_fs.h"
#include "user/fs/userfs_daemon.h"

/*
 * Dynamic RS-supervised independent pure user-space Microsoft FAT32 + VFAT LFN
 * read-write filesystem server (/sbin/vfatd, Milestone 27.1, ADR-0277).
 * Performs all backing I/O over standard POSIX pread/pwrite/fsync without
 * deadlocking VFS (strictly acyclic /proc/fs_driver bridge), uses stable
 * on-disk FAT32 node_ids so live mounts and open file descriptors survive both
 * SEF Live Update and RS crash reincarnation seamlessly.
 */

static struct vfat_fs_state g_vfat;
static struct userfs_req g_req;
static struct userfs_resp g_resp;
static int g_img_fd = -1;

static bool vfd_io_read(void *ctx, uint64_t offset, uint8_t *dst, size_t len)
{
    (void)ctx;
    return g_img_fd >= 0 && ufs_pread_all(g_img_fd, offset, dst, len);
}

static bool vfd_io_write(void *ctx, uint64_t offset, const uint8_t *src, size_t len)
{
    (void)ctx;
    return g_img_fd >= 0 && ufs_pwrite_all(g_img_fd, offset, src, len);
}

static bool vfd_io_sync(void *ctx)
{
    (void)ctx;
    return g_img_fd >= 0 && fsync(g_img_fd) == 0;
}

static bool vfd_open_image(const char *path, bool readonly, const struct vfat_fs_io *io)
{
    uint64_t img_size = 0U;

    g_img_fd = open(path, readonly ? O_RDONLY : O_RDWR);
    if (g_img_fd < 0) {
        return false;
    }
    if (!ufs_query_backing_size(g_img_fd, &img_size)
        || !vfat_fs_mount(&g_vfat, io, img_size, readonly)) {
        (void)close(g_img_fd);
        g_img_fd = -1;
        return false;
    }
    return true;
}

static void vfd_close_image(bool readonly)
{
    if (g_img_fd >= 0) {
        if (!readonly) {
            (void)fsync(g_img_fd);
        }
        (void)close(g_img_fd);
        g_img_fd = -1;
    }
}

int main(int argc, char **argv)
{
    const char *img_path = NULL;
    const char *fs_type = "vfat";
    const char *tag = "vfat0";
    const char *sock_path = VFAT_SOCKET_PATH;
    const char *pidfile = NULL;
    const char *statefile = NULL;
    bool readonly = false;
    struct vfat_fs_io io = {
        .ctx = NULL,
        .read_bytes = vfd_io_read,
        .write_bytes = vfd_io_write,
        .sync_all = vfd_io_sync,
    };
    struct userfs_lu_state st;
    int drv_fd = -1;
    int listen_fd = -1;
    bool pid_written = false;
    bool state_written = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            img_path = argv[++i];
        } else if (strcmp(argv[i], "-F") == 0 && i + 1 < argc) {
            fs_type = argv[++i];
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            tag = argv[++i];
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
    if (img_path == NULL || img_path[0] == '\0') {
        (void)fprintf(stderr, "usage: vfatd -f <image> [-r] [-F type] [-t tag] [-s sock] [-P pid] [-S state]\n");
        return 2;
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)sef_lu_init();
    memset(&st, 0, sizeof(st));
    st.magic = USERFS_LU_MAGIC;
    st.version = USERFS_LU_VERSION;

    if (sef_lu_is_candidate()) {
        struct userfs_lu_state rx;
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;

        memset(&rx, 0, sizeof(rx));
        if (!sef_lu_receive_state(&rx, sizeof(rx), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            if (rx_len != sizeof(rx) || rx_ver != USERFS_LU_VERSION
                || rx.magic != USERFS_LU_MAGIC || rx.version != USERFS_LU_VERSION) {
                (void)sef_lu_commit(false, 21U);
                return 21;
            }
            st = rx;
            ++st.lu_transfers;
        }
        if (!vfd_open_image(img_path, readonly, &io)) {
            (void)sef_lu_commit(false, 22U);
            return 22;
        }
        drv_fd = ufs_open_and_register(
            fs_type, tag, vfat_fs_root_node_id(&g_vfat), g_vfat.readonly, &g_resp
        );
        listen_fd = ufs_bind_ctl_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            vfd_close_image(g_vfat.readonly);
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (!sef_lu_commit(true, 0U)) {
            (void)close(drv_fd);
            (void)close(listen_fd);
            vfd_close_image(g_vfat.readonly);
            return 24;
        }
    } else {
        if (!vfd_open_image(img_path, readonly, &io)) {
            (void)fprintf(stderr, "vfatd: failed to mount %s\n", img_path);
            return 10;
        }
        drv_fd = ufs_open_and_register(
            fs_type, tag, vfat_fs_root_node_id(&g_vfat), g_vfat.readonly, &g_resp
        );
        listen_fd = ufs_bind_ctl_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            vfd_close_image(g_vfat.readonly);
            return 11;
        }
    }

    state_written = ufs_write_statefile(statefile, fs_type, tag, &st);
    pid_written = ufs_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfds[2];

        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool ok;

            sef_lu_clear_request();
            ufs_detach_lu(&drv_fd, &g_resp);
            if (listen_fd >= 0) {
                (void)close(listen_fd);
                listen_fd = -1;
            }
            (void)unlink(sock_path);
            vfd_close_image(g_vfat.readonly);

            ok = sef_lu_handoff(&st, sizeof(st), USERFS_LU_VERSION, &outcome);
            if (ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            if (!vfd_open_image(img_path, readonly, &io)) {
                return 12;
            }
            drv_fd = ufs_open_and_register(
                fs_type, tag, vfat_fs_root_node_id(&g_vfat), g_vfat.readonly, &g_resp
            );
            listen_fd = ufs_bind_ctl_socket(sock_path);
            if (drv_fd < 0 || listen_fd < 0) {
                if (drv_fd >= 0) (void)close(drv_fd);
                if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
                vfd_close_image(g_vfat.readonly);
                return 13;
            }
            state_written = ufs_write_statefile(statefile, fs_type, tag, &st);
            pid_written = ufs_write_pidfile(pidfile);
            continue;
        }

        if (!state_written) state_written = ufs_write_statefile(statefile, fs_type, tag, &st);
        if (!pid_written) pid_written = ufs_write_pidfile(pidfile);

        pfds[0] = (struct pollfd){ .fd = drv_fd, .events = POLLIN, .revents = 0 };
        pfds[1] = (struct pollfd){ .fd = listen_fd, .events = POLLIN, .revents = 0 };
        if (poll(pfds, 2U, 50) <= 0) {
            continue;
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            ssize_t n = read(drv_fd, &g_req, sizeof(g_req));

            if (n == (ssize_t)sizeof(g_req)) {
                vfat_fs_handle_request(&g_vfat, &io, &g_req, &g_resp);
                ++st.fs_ops;
                (void)ufs_write_full(drv_fd, &g_resp, sizeof(g_resp));
                state_written = ufs_write_statefile(statefile, fs_type, tag, &st);
            }
        }
        if ((pfds[1].revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd >= 0) {
                ufs_serve_ctl_client(cfd, fs_type, tag, g_vfat.readonly, &st);
                (void)close(cfd);
            }
        }
    }
}
