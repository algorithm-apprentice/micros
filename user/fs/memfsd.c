#include "lib/fs/memfs.h"
#include "user/fs/userfs_daemon.h"

/*
 * Dynamic RS-supervised pure user-space read-write in-memory POSIX filesystem
 * server (/sbin/memfsd, Milestone 24.3, ADR-0273).
 * Decoupled from VFS via /proc/fs_driver; supports full SEF Live Update with
 * compact live filesystem tree serialization (<= PM_SERVICE_LU_STATE_MAX) so
 * all in-memory directories, files, symlinks, hardlinks, and open fds survive
 * Live Update with zero data loss.
 */

static struct memfs_state g_memfs;
static struct userfs_req g_req;
static struct userfs_resp g_resp;
static uint8_t g_lu_buf[PM_SERVICE_LU_STATE_MAX];

static bool memfsd_pack_lu(const struct userfs_lu_state *st, size_t *total_out)
{
    size_t ser_len = 0U;

    if (sizeof(*st) >= sizeof(g_lu_buf)) {
        return false;
    }
    memcpy(g_lu_buf, st, sizeof(*st));
    if (!memfs_serialize(&g_memfs, g_lu_buf + sizeof(*st),
                         sizeof(g_lu_buf) - sizeof(*st), &ser_len)) {
        return false;
    }
    *total_out = sizeof(*st) + ser_len;
    return true;
}

int main(int argc, char **argv)
{
    const char *tag = "mem0";
    const char *sock_path = MEMFS_SOCKET_PATH;
    const char *pidfile = NULL;
    const char *statefile = NULL;
    struct userfs_lu_state st;
    int drv_fd = -1;
    int listen_fd = -1;
    bool pid_written = false;
    bool state_written = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            tag = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-S") == 0 && i + 1 < argc) {
            statefile = argv[++i];
        }
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)sef_lu_init();
    memset(&st, 0, sizeof(st));
    st.magic = USERFS_LU_MAGIC;
    st.version = USERFS_LU_VERSION;
    memfs_init(&g_memfs);

    if (sef_lu_is_candidate()) {
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;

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
            if (rx.magic != USERFS_LU_MAGIC || rx.version != USERFS_LU_VERSION
                || !memfs_deserialize(&g_memfs, g_lu_buf + sizeof(rx), rx_len - sizeof(rx))) {
                (void)sef_lu_commit(false, 22U);
                return 22;
            }
            st = rx;
            ++st.lu_transfers;
        }
        drv_fd = ufs_open_and_register("memfs", tag, MEMFS_ROOT_NODE_ID, false, &g_resp);
        listen_fd = ufs_bind_ctl_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (!sef_lu_commit(true, 0U)) {
            (void)close(drv_fd);
            (void)close(listen_fd);
            (void)unlink(sock_path);
            return 24;
        }
    } else {
        drv_fd = ufs_open_and_register("memfs", tag, MEMFS_ROOT_NODE_ID, false, &g_resp);
        listen_fd = ufs_bind_ctl_socket(sock_path);
        if (drv_fd < 0 || listen_fd < 0) {
            if (drv_fd >= 0) (void)close(drv_fd);
            if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
            return 11;
        }
    }

    state_written = ufs_write_statefile(statefile, "memfs", tag, &st);
    pid_written = ufs_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfds[2];

        if (sef_lu_requested()) {
            size_t packed_len = 0U;
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool ok;

            sef_lu_clear_request();
            if (!memfsd_pack_lu(&st, &packed_len)) {
                (void)sef_lu_refuse((uint32_t)ENOSPC);
                continue;
            }
            ufs_detach_lu(&drv_fd, &g_resp);
            if (listen_fd >= 0) {
                (void)close(listen_fd);
                listen_fd = -1;
            }
            (void)unlink(sock_path);

            ok = sef_lu_handoff(g_lu_buf, packed_len, USERFS_LU_VERSION, &outcome);
            if (ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            drv_fd = ufs_open_and_register("memfs", tag, MEMFS_ROOT_NODE_ID, false, &g_resp);
            listen_fd = ufs_bind_ctl_socket(sock_path);
            if (drv_fd < 0 || listen_fd < 0) {
                if (drv_fd >= 0) (void)close(drv_fd);
                if (listen_fd >= 0) { (void)close(listen_fd); (void)unlink(sock_path); }
                return 13;
            }
            state_written = ufs_write_statefile(statefile, "memfs", tag, &st);
            pid_written = ufs_write_pidfile(pidfile);
            continue;
        }

        if (!state_written) state_written = ufs_write_statefile(statefile, "memfs", tag, &st);
        if (!pid_written) pid_written = ufs_write_pidfile(pidfile);

        pfds[0] = (struct pollfd){ .fd = drv_fd, .events = POLLIN, .revents = 0 };
        pfds[1] = (struct pollfd){ .fd = listen_fd, .events = POLLIN, .revents = 0 };
        if (poll(pfds, 2U, 50) <= 0) {
            continue;
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            ssize_t n = read(drv_fd, &g_req, sizeof(g_req));

            if (n == (ssize_t)sizeof(g_req)) {
                memfs_handle_request(&g_memfs, &g_req, &g_resp);
                ++st.fs_ops;
                (void)ufs_write_full(drv_fd, &g_resp, sizeof(g_resp));
                state_written = ufs_write_statefile(statefile, "memfs", tag, &st);
            }
        }
        if ((pfds[1].revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd >= 0) {
                ufs_serve_ctl_client(cfd, "memfs", tag, false, &st);
                (void)close(cfd);
            }
        }
    }
}
