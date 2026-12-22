#ifndef MICROS_USER_FS_USERFS_DAEMON_H
#define MICROS_USER_FS_USERFS_DAEMON_H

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
#include <unistd.h>

#include "micros/sef.h"
#include "micros/userfs.h"

static inline bool ufs_write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static inline bool ufs_read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static inline bool ufs_pread_all(int fd, uint64_t offset, uint8_t *dst, size_t len)
{
    size_t done = 0U;

    while (done < len) {
        ssize_t n = pread(fd, dst + done, len - done, (off_t)(offset + done));

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static inline bool ufs_pwrite_all(int fd, uint64_t offset, const uint8_t *src, size_t len)
{
    size_t done = 0U;

    while (done < len) {
        ssize_t n = pwrite(fd, src + done, len - done, (off_t)(offset + done));

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static inline bool ufs_query_backing_size(int fd, uint64_t *size_out)
{
    struct stat st;
    off_t end_off;

    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        *size_out = (uint64_t)st.st_size;
        return true;
    }
    end_off = lseek(fd, 0, SEEK_END);
    if (end_off > 0) {
        *size_out = (uint64_t)end_off;
        return true;
    }
    return false;
}

static inline int ufs_open_and_register_ex(
    const char *fs_type,
    const char *tag,
    uint64_t root_node_id,
    bool readonly,
    uint32_t max_inflight,
    bool nonblock,
    struct userfs_resp *scratch_resp
)
{
    int fd = open(USERFS_DRIVER_PROC_PATH, O_RDWR | (nonblock ? O_NONBLOCK : 0));

    if (fd < 0) {
        return -1;
    }
    memset(scratch_resp, 0, sizeof(*scratch_resp));
    scratch_resp->magic = USERFS_PROTO_MAGIC;
    scratch_resp->version = USERFS_PROTO_VERSION;
    scratch_resp->op = USERFS_DRV_OP_REGISTER;
    scratch_resp->flags = readonly ? USERFS_FLAG_READONLY : 0U;
    scratch_resp->node_id = root_node_id;
    scratch_resp->max_inflight = max_inflight;
    strncpy(scratch_resp->fs_type, fs_type, sizeof(scratch_resp->fs_type) - 1U);
    strncpy(scratch_resp->tag, tag, sizeof(scratch_resp->tag) - 1U);
    if (!ufs_write_full(fd, scratch_resp, sizeof(*scratch_resp))) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static inline int ufs_open_and_register(
    const char *fs_type,
    const char *tag,
    uint64_t root_node_id,
    bool readonly,
    struct userfs_resp *scratch_resp
)
{
    return ufs_open_and_register_ex(fs_type, tag, root_node_id, readonly, 1U, false, scratch_resp);
}

static inline void ufs_detach_lu(int *drv_fd, struct userfs_resp *scratch_resp)
{
    if (*drv_fd < 0) {
        return;
    }
    memset(scratch_resp, 0, sizeof(*scratch_resp));
    scratch_resp->magic = USERFS_PROTO_MAGIC;
    scratch_resp->version = USERFS_PROTO_VERSION;
    scratch_resp->op = USERFS_DRV_OP_DETACH_LU;
    (void)ufs_write_full(*drv_fd, scratch_resp, sizeof(*scratch_resp));
    (void)close(*drv_fd);
    *drv_fd = -1;
}

static inline bool ufs_write_atomic_text(const char *path, const char *text)
{
    char tmp[160];
    int n;
    int fd;
    bool ok;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        return false;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return false;
    }
    ok = ufs_write_full(fd, text, strlen(text));
    (void)close(fd);
    if (!ok || rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

static inline bool ufs_write_pidfile(const char *pidfile)
{
    char buf[32];

    if (pidfile == NULL || pidfile[0] == '\0') {
        return true;
    }
    (void)snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
    return ufs_write_atomic_text(pidfile, buf);
}

static inline bool ufs_write_statefile(
    const char *statefile,
    const char *fs_type,
    const char *tag,
    const struct userfs_lu_state *st
)
{
    char buf[192];

    if (statefile == NULL || statefile[0] == '\0') {
        return true;
    }
    (void)snprintf(
        buf, sizeof(buf),
        "fs_type=%s tag=%s fs_ops=%u lu_transfers=%u lu_rollbacks=%u batch_max=%u pid=%ld\n",
        fs_type, tag,
        (unsigned)st->fs_ops,
        (unsigned)st->lu_transfers,
        (unsigned)st->lu_rollbacks,
        (unsigned)st->batch_max,
        (long)getpid()
    );
    return ufs_write_atomic_text(statefile, buf);
}

static inline int ufs_bind_ctl_socket(const char *sock_path)
{
    struct sockaddr_un sun;
    int fd;

    if (sock_path == NULL || sock_path[0] == '\0') {
        return -1;
    }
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
    (void)chmod(sock_path, 0600);
    if (listen(fd, 4) != 0) {
        (void)close(fd);
        (void)unlink(sock_path);
        return -1;
    }
    return fd;
}

static inline bool ufs_read_bounded(int fd, void *buf, size_t len, int timeout_ms)
{
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int pr;
        ssize_t n;

        if (sef_lu_requested()) {
            return false;
        }
        pr = poll(&pfd, 1U, timeout_ms);
        if (pr <= 0 || (pfd.revents & POLLIN) == 0) {
            return false;
        }
        n = read(fd, p + off, len - off);
        if (n <= 0) {
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static inline bool ufs_write_bounded(int fd, const void *buf, size_t len, int timeout_ms)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int pr;
        ssize_t n;

        if (sef_lu_requested()) {
            return false;
        }
        pr = poll(&pfd, 1U, timeout_ms);
        if (pr <= 0 || (pfd.revents & POLLOUT) == 0) {
            return false;
        }
        n = write(fd, p + off, len - off);
        if (n <= 0) {
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static inline void ufs_serve_ctl_client(
    int cfd,
    const char *fs_type,
    const char *tag,
    bool readonly,
    const struct userfs_lu_state *st
)
{
    struct userfs_sock_req req;
    struct userfs_sock_resp resp;
    int fl = fcntl(cfd, F_GETFL, 0);

    if (fl >= 0) {
        (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
    }
    memset(&req, 0, sizeof(req));
    if (!ufs_read_bounded(cfd, &req, sizeof(req), 50)) {
        return;
    }
    memset(&resp, 0, sizeof(resp));
    resp.magic = USERFS_PROTO_MAGIC;
    resp.version = USERFS_PROTO_VERSION;
    resp.op = req.op;
    if (req.magic != USERFS_PROTO_MAGIC || req.version != USERFS_PROTO_VERSION
        || req.op != USERFS_SOCK_OP_STATS) {
        resp.status = USERFS_ERR_INVAL;
    } else {
        resp.status = USERFS_OK;
        resp.fs_ops = st->fs_ops;
        resp.lu_transfers = st->lu_transfers;
        resp.lu_rollbacks = st->lu_rollbacks;
        resp.flags = readonly ? USERFS_FLAG_READONLY : 0U;
        strncpy(resp.fs_type, fs_type, sizeof(resp.fs_type) - 1U);
        strncpy(resp.tag, tag, sizeof(resp.tag) - 1U);
    }
    (void)ufs_write_bounded(cfd, &resp, sizeof(resp), 50);
}

#endif
