#define _XOPEN_SOURCE 700

#include "user/posix_ssh/ssh_sftp.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ==================== Shared SFTP Wire Helpers ==================== */

void sftp_put_u64(struct ssh_buf *b, uint64_t v)
{
    ssh_put_u32(b, (uint32_t)(v >> 32));
    ssh_put_u32(b, (uint32_t)(v & 0xffffffffU));
}

bool sftp_get_u64(struct ssh_buf *b, uint64_t *out)
{
    uint32_t hi = 0U, lo = 0U;

    if (!ssh_get_u32(b, &hi) || !ssh_get_u32(b, &lo)) {
        return false;
    }
    *out = ((uint64_t)hi << 32) | (uint64_t)lo;
    return true;
}

void sftp_encode_attrs(struct ssh_buf *b, const struct sftp_attrs *a)
{
    uint32_t fl = a->flags & (SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_UIDGID
                              | SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_ACMODTIME);

    ssh_put_u32(b, fl);
    if ((fl & SSH_FILEXFER_ATTR_SIZE) != 0U) sftp_put_u64(b, a->size);
    if ((fl & SSH_FILEXFER_ATTR_UIDGID) != 0U) {
        ssh_put_u32(b, a->uid);
        ssh_put_u32(b, a->gid);
    }
    if ((fl & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U) ssh_put_u32(b, a->perm);
    if ((fl & SSH_FILEXFER_ATTR_ACMODTIME) != 0U) {
        ssh_put_u32(b, a->atime);
        ssh_put_u32(b, a->mtime);
    }
}

bool sftp_decode_attrs(struct ssh_buf *b, struct sftp_attrs *a)
{
    memset(a, 0, sizeof(*a));
    if (!ssh_get_u32(b, &a->flags)) return false;
    if ((a->flags & SSH_FILEXFER_ATTR_SIZE) != 0U) {
        if (!sftp_get_u64(b, &a->size)) return false;
    }
    if ((a->flags & SSH_FILEXFER_ATTR_UIDGID) != 0U) {
        if (!ssh_get_u32(b, &a->uid) || !ssh_get_u32(b, &a->gid)) return false;
    }
    if ((a->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U) {
        if (!ssh_get_u32(b, &a->perm)) return false;
    }
    if ((a->flags & SSH_FILEXFER_ATTR_ACMODTIME) != 0U) {
        if (!ssh_get_u32(b, &a->atime) || !ssh_get_u32(b, &a->mtime)) return false;
    }
    if ((a->flags & SSH_FILEXFER_ATTR_EXTENDED) != 0U) {
        uint32_t n = 0U;

        if (!ssh_get_u32(b, &n) || n > 32U) return false;
        for (uint32_t i = 0U; i < n; ++i) {
            const uint8_t *k = NULL, *v = NULL;
            size_t kl = 0U, vl = 0U;

            if (!ssh_get_str(b, &k, &kl) || !ssh_get_str(b, &v, &vl)) return false;
        }
    }
    return true;
}

bool sftp_remote_name_is_safe(const char *name)
{
    if (name == NULL || name[0] == '\0') return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    for (const char *p = name; *p != '\0'; ++p) {
        if (*p == '/') return false;
    }
    return true;
}

/* ==================== SFTP v3 Server Implementation ==================== */

struct sftp_handle {
    bool active;
    bool is_dir;
    bool append_only;
    uint32_t gen;
    int fd;
    DIR *dirp;
    char path[512];
};

struct sftp_srv {
    int in_fd;
    int out_fd;
    bool inited;
    uint32_t next_gen;
    struct sftp_handle handles[SFTP_MAX_HANDLES];
    uint8_t *rx_buf; /* SFTP_MAX_PACKET */
    uint8_t *tx_buf; /* 4 + SFTP_MAX_PACKET */
    uint8_t *io_buf; /* SFTP_SERVER_MAX_IO */
    char path1[512];
    char path2[512];
    char resolved[PATH_MAX > 512 ? PATH_MAX : 512];
};

static bool fd_read_exact(int fd, uint8_t *buf, size_t n)
{
    size_t off = 0U;

    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);

        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        off += (size_t)r;
    }
    return true;
}

static bool fd_write_exact(int fd, const uint8_t *buf, size_t n)
{
    size_t off = 0U;

    while (off < n) {
        ssize_t w = write(fd, buf + off, n - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

static uint32_t errno_to_fx(int e)
{
    if (e == ENOENT || e == ENOTDIR) return SSH_FX_NO_SUCH_FILE;
    if (e == EACCES || e == EPERM || e == EROFS) return SSH_FX_PERMISSION_DENIED;
    return SSH_FX_FAILURE;
}

static const char *fx_status_msg(uint32_t code)
{
    switch (code) {
    case SSH_FX_OK: return "Success";
    case SSH_FX_EOF: return "End of file";
    case SSH_FX_NO_SUCH_FILE: return "No such file";
    case SSH_FX_PERMISSION_DENIED: return "Permission denied";
    case SSH_FX_BAD_MESSAGE: return "Bad message";
    case SSH_FX_OP_UNSUPPORTED: return "Unsupported operation";
    default: return "Failure";
    }
}

static void stat_to_attrs(const struct stat *st, struct sftp_attrs *a)
{
    memset(a, 0, sizeof(*a));
    a->flags = SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_UIDGID
        | SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_ACMODTIME;
    a->size = st->st_size > 0 ? (uint64_t)st->st_size : 0U;
    a->uid = (uint32_t)st->st_uid;
    a->gid = (uint32_t)st->st_gid;
    a->perm = (uint32_t)st->st_mode;
    a->atime = (uint32_t)st->st_atime;
    a->mtime = (uint32_t)st->st_mtime;
}

static void format_longname(const char *name, const struct stat *st, char *out, size_t cap)
{
    char perm[11];
    mode_t m = st->st_mode;

    if (S_ISDIR(m)) perm[0] = 'd';
    else if (S_ISLNK(m)) perm[0] = 'l';
    else if (S_ISCHR(m)) perm[0] = 'c';
    else if (S_ISBLK(m)) perm[0] = 'b';
    else if (S_ISFIFO(m)) perm[0] = 'p';
    else perm[0] = '-';
    perm[1] = (m & S_IRUSR) ? 'r' : '-';
    perm[2] = (m & S_IWUSR) ? 'w' : '-';
    perm[3] = (m & S_IXUSR) ? 'x' : '-';
    perm[4] = (m & S_IRGRP) ? 'r' : '-';
    perm[5] = (m & S_IWGRP) ? 'w' : '-';
    perm[6] = (m & S_IXGRP) ? 'x' : '-';
    perm[7] = (m & S_IROTH) ? 'r' : '-';
    perm[8] = (m & S_IWOTH) ? 'w' : '-';
    perm[9] = (m & S_IXOTH) ? 'x' : '-';
    perm[10] = '\0';
    (void)snprintf(
        out, cap, "%s %3lu %-8u %-8u %8llu Jan  1 00:00 %s",
        perm,
        (unsigned long)st->st_nlink,
        (unsigned)st->st_uid,
        (unsigned)st->st_gid,
        (unsigned long long)(st->st_size > 0 ? st->st_size : 0),
        name
    );
}

static bool send_packet(struct sftp_srv *s, size_t payload_len)
{
    if (payload_len == 0U || payload_len > SFTP_MAX_PACKET) {
        return false;
    }
    s->tx_buf[0] = (uint8_t)((payload_len >> 24) & 0xffU);
    s->tx_buf[1] = (uint8_t)((payload_len >> 16) & 0xffU);
    s->tx_buf[2] = (uint8_t)((payload_len >> 8) & 0xffU);
    s->tx_buf[3] = (uint8_t)(payload_len & 0xffU);
    return fd_write_exact(s->out_fd, s->tx_buf, 4U + payload_len);
}

static bool send_status(struct sftp_srv *s, uint32_t id, uint32_t code)
{
    struct ssh_buf wb;

    ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_STATUS);
    ssh_put_u32(&wb, id);
    ssh_put_u32(&wb, code);
    ssh_put_cstr(&wb, fx_status_msg(code));
    ssh_put_cstr(&wb, "");
    return !wb.err && send_packet(s, wb.len);
}

static bool send_attrs(struct sftp_srv *s, uint32_t id, const struct stat *st)
{
    struct sftp_attrs a;
    struct ssh_buf wb;

    stat_to_attrs(st, &a);
    ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_ATTRS);
    ssh_put_u32(&wb, id);
    sftp_encode_attrs(&wb, &a);
    return !wb.err && send_packet(s, wb.len);
}

static bool send_handle(struct sftp_srv *s, uint32_t id, uint32_t slot, uint32_t gen)
{
    uint8_t hbytes[8];
    struct ssh_buf hb, wb;

    ssh_wbuf_init(&hb, hbytes, sizeof(hbytes));
    ssh_put_u32(&hb, slot);
    ssh_put_u32(&hb, gen);
    ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_HANDLE);
    ssh_put_u32(&wb, id);
    ssh_put_str(&wb, hbytes, sizeof(hbytes));
    return !wb.err && send_packet(s, wb.len);
}

static int alloc_handle_slot(struct sftp_srv *s)
{
    for (int i = 0; i < SFTP_MAX_HANDLES; ++i) {
        if (!s->handles[i].active) {
            return i;
        }
    }
    return -1;
}

static struct sftp_handle *decode_handle(
    struct sftp_srv *s,
    const uint8_t *hbytes,
    size_t hlen,
    bool check_kind,
    bool want_dir
)
{
    if (hlen != 8U) return NULL;
    struct ssh_buf hb;
    uint32_t slot = 0U, gen = 0U;

    ssh_rbuf_init(&hb, hbytes, hlen);
    if (!ssh_get_u32(&hb, &slot) || !ssh_get_u32(&hb, &gen)) return NULL;
    if (slot >= SFTP_MAX_HANDLES) return NULL;
    struct sftp_handle *h = &s->handles[slot];

    if (!h->active || h->gen != gen) return NULL;
    if (check_kind && h->is_dir != want_dir) return NULL;
    return h;
}

static void close_handle(struct sftp_handle *h)
{
    if (!h->active) return;
    if (h->is_dir) {
        if (h->dirp != NULL) (void)closedir(h->dirp);
    } else {
        if (h->fd >= 0) (void)close(h->fd);
    }
    memset(h, 0, sizeof(*h));
    h->fd = -1;
}

static uint32_t next_handle_gen(struct sftp_srv *s)
{
    if (++s->next_gen == 0U) {
        ++s->next_gen;
    }
    return s->next_gen;
}

static bool apply_attrs_path(const char *path, const struct sftp_attrs *a, int *err_out)
{
    if ((a->flags & SSH_FILEXFER_ATTR_SIZE) != 0U) {
        if (a->size > (uint64_t)INT64_MAX) {
            *err_out = EINVAL;
            return false;
        }
        if (truncate(path, (off_t)a->size) != 0) {
            *err_out = errno;
            return false;
        }
    }
    /* Apply ownership BEFORE permissions so chown does not strip setuid/setgid bits. */
    if ((a->flags & SSH_FILEXFER_ATTR_UIDGID) != 0U) {
        if (chown(path, (uid_t)a->uid, (gid_t)a->gid) != 0) {
            *err_out = errno;
            return false;
        }
    }
    if ((a->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U) {
        if (chmod(path, (mode_t)(a->perm & 07777U)) != 0) {
            *err_out = errno;
            return false;
        }
    }
    if ((a->flags & SSH_FILEXFER_ATTR_ACMODTIME) != 0U) {
        struct timespec ts[2];

        ts[0].tv_sec = (time_t)a->atime;
        ts[0].tv_nsec = 0;
        ts[1].tv_sec = (time_t)a->mtime;
        ts[1].tv_nsec = 0;
        if (utimensat(AT_FDCWD, path, ts, 0) != 0) {
            *err_out = errno;
            return false;
        }
    }
    return true;
}

static bool apply_attrs_fd(int fd, const struct sftp_attrs *a, int *err_out)
{
    if ((a->flags & SSH_FILEXFER_ATTR_SIZE) != 0U) {
        if (a->size > (uint64_t)INT64_MAX) {
            *err_out = EINVAL;
            return false;
        }
        if (ftruncate(fd, (off_t)a->size) != 0) {
            *err_out = errno;
            return false;
        }
    }
    if ((a->flags & SSH_FILEXFER_ATTR_UIDGID) != 0U) {
        if (fchown(fd, (uid_t)a->uid, (gid_t)a->gid) != 0) {
            *err_out = errno;
            return false;
        }
    }
    if ((a->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U) {
        if (fchmod(fd, (mode_t)(a->perm & 07777U)) != 0) {
            *err_out = errno;
            return false;
        }
    }
    if ((a->flags & SSH_FILEXFER_ATTR_ACMODTIME) != 0U) {
        struct timespec ts[2];

        ts[0].tv_sec = (time_t)a->atime;
        ts[0].tv_nsec = 0;
        ts[1].tv_sec = (time_t)a->mtime;
        ts[1].tv_nsec = 0;
        if (futimens(fd, ts) != 0) {
            *err_out = errno;
            return false;
        }
    }
    return true;
}

static __attribute__((noinline)) bool handle_readdir(struct sftp_srv *s, uint32_t id, struct sftp_handle *h)
{
    struct ssh_buf wb;
    int dfd = dirfd(h->dirp);
    int rd_err = 0;

    ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_NAME);
    ssh_put_u32(&wb, id);
    size_t count_pos = wb.len;

    ssh_put_u32(&wb, 0U);
    uint32_t count = 0U;

    while (count < 32U && wb.len + 768U < SFTP_MAX_PACKET) {
        errno = 0;
        struct dirent *de = readdir(h->dirp);

        if (de == NULL) {
            rd_err = errno;
            break;
        }
        struct stat st;
        struct sftp_attrs a;

        memset(&st, 0, sizeof(st));
        memset(&a, 0, sizeof(a));
        if (dfd >= 0 && fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            stat_to_attrs(&st, &a);
            format_longname(de->d_name, &st, s->resolved, sizeof(s->resolved));
        } else {
            (void)snprintf(s->resolved, sizeof(s->resolved), "?--------- ? ? ? ? ? ? %s", de->d_name);
        }
        ssh_put_cstr(&wb, de->d_name);
        ssh_put_cstr(&wb, s->resolved);
        sftp_encode_attrs(&wb, &a);
        if (wb.err) break;
        ++count;
    }
    if (count == 0U) {
        if (rd_err != 0) {
            return send_status(s, id, errno_to_fx(rd_err));
        }
        return send_status(s, id, SSH_FX_EOF);
    }
    wb.data[count_pos] = (uint8_t)((count >> 24) & 0xffU);
    wb.data[count_pos + 1U] = (uint8_t)((count >> 16) & 0xffU);
    wb.data[count_pos + 2U] = (uint8_t)((count >> 8) & 0xffU);
    wb.data[count_pos + 3U] = (uint8_t)(count & 0xffU);
    return !wb.err && send_packet(s, wb.len);
}

static __attribute__((noinline)) bool dispatch_request(struct sftp_srv *s, size_t pkt_len)
{
    struct ssh_buf rb;
    uint8_t mtype = 0U;

    ssh_rbuf_init(&rb, s->rx_buf, pkt_len);
    if (!ssh_get_u8(&rb, &mtype)) {
        return false;
    }
    if (mtype == SSH_FXP_INIT) {
        uint32_t cver = 0U;

        if (s->inited || !ssh_get_u32(&rb, &cver)) {
            return false;
        }
        s->inited = true;
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
        ssh_put_u8(&wb, SSH_FXP_VERSION);
        ssh_put_u32(&wb, SFTP_VERSION);
        return !wb.err && send_packet(s, wb.len);
    }
    if (!s->inited) {
        return false;
    }

    uint32_t id = 0U;

    if (!ssh_get_u32(&rb, &id)) {
        return false;
    }

    if (mtype == SSH_FXP_OPEN) {
        uint32_t pflags = 0U;
        struct sftp_attrs a;

        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))
            || !ssh_get_u32(&rb, &pflags) || !sftp_decode_attrs(&rb, &a)) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        if ((pflags & (SSH_FXF_READ | SSH_FXF_WRITE)) == 0U) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        int slot = alloc_handle_slot(s);

        if (slot < 0) return send_status(s, id, SSH_FX_FAILURE);
        int oflags = O_CLOEXEC;

        if ((pflags & SSH_FXF_READ) != 0U && (pflags & SSH_FXF_WRITE) != 0U) oflags |= O_RDWR;
        else if ((pflags & SSH_FXF_WRITE) != 0U) oflags |= O_WRONLY;
        else oflags |= O_RDONLY;
        if ((pflags & SSH_FXF_APPEND) != 0U) oflags |= O_APPEND;
        if ((pflags & SSH_FXF_CREAT) != 0U) {
            oflags |= O_CREAT;
            if ((pflags & SSH_FXF_EXCL) != 0U) oflags |= O_EXCL;
        }
        if ((pflags & SSH_FXF_TRUNC) != 0U && (pflags & SSH_FXF_WRITE) != 0U) {
            oflags |= O_TRUNC;
        }

        mode_t mode = ((a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U)
            ? (mode_t)(a.perm & 0777U) : (mode_t)0644;
        int fd = open(s->path1, oflags, mode);

        if (fd < 0) return send_status(s, id, errno_to_fx(errno));
        struct stat st;

        if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) {
            (void)close(fd);
            return send_status(s, id, SSH_FX_FAILURE);
        }
        struct sftp_handle *h = &s->handles[slot];

        memset(h, 0, sizeof(*h));
        h->active = true;
        h->is_dir = false;
        h->append_only = (pflags & SSH_FXF_APPEND) != 0U;
        h->gen = next_handle_gen(s);
        h->fd = fd;
        return send_handle(s, id, (uint32_t)slot, h->gen);
    }

    if (mtype == SSH_FXP_CLOSE) {
        const uint8_t *hp = NULL;
        size_t hl = 0U;

        if (!ssh_get_str(&rb, &hp, &hl)) return send_status(s, id, SSH_FX_BAD_MESSAGE);
        struct sftp_handle *h = decode_handle(s, hp, hl, false, false);

        if (h == NULL) return send_status(s, id, SSH_FX_FAILURE);
        close_handle(h);
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_READ) {
        const uint8_t *hp = NULL;
        size_t hl = 0U;
        uint64_t off = 0U;
        uint32_t rlen = 0U;

        if (!ssh_get_str(&rb, &hp, &hl) || !sftp_get_u64(&rb, &off) || !ssh_get_u32(&rb, &rlen)) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        struct sftp_handle *h = decode_handle(s, hp, hl, true, false);

        if (h == NULL || off > (uint64_t)INT64_MAX) return send_status(s, id, SSH_FX_FAILURE);
        size_t want = rlen > SFTP_SERVER_MAX_IO ? SFTP_SERVER_MAX_IO : (size_t)rlen;
        ssize_t n;

        do {
            n = pread(h->fd, s->io_buf, want, (off_t)off);
        } while (n < 0 && errno == EINTR);
        if (n < 0) return send_status(s, id, errno_to_fx(errno));
        if (n == 0) return send_status(s, id, SSH_FX_EOF);
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
        ssh_put_u8(&wb, SSH_FXP_DATA);
        ssh_put_u32(&wb, id);
        ssh_put_str(&wb, s->io_buf, (size_t)n);
        return !wb.err && send_packet(s, wb.len);
    }

    if (mtype == SSH_FXP_WRITE) {
        const uint8_t *hp = NULL, *dp = NULL;
        size_t hl = 0U, dl = 0U;
        uint64_t off = 0U;

        if (!ssh_get_str(&rb, &hp, &hl) || !sftp_get_u64(&rb, &off) || !ssh_get_str(&rb, &dp, &dl)) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        struct sftp_handle *h = decode_handle(s, hp, hl, true, false);

        if (h == NULL || off > (uint64_t)INT64_MAX || dl > (uint64_t)INT64_MAX - off) {
            return send_status(s, id, SSH_FX_FAILURE);
        }
        size_t done = 0U;

        while (done < dl) {
            ssize_t w = h->append_only
                ? write(h->fd, dp + done, dl - done)
                : pwrite(h->fd, dp + done, dl - done, (off_t)(off + (uint64_t)done));

            if (w < 0) {
                if (errno == EINTR) continue;
                return send_status(s, id, errno_to_fx(errno));
            }
            if (w == 0) return send_status(s, id, SSH_FX_FAILURE);
            done += (size_t)w;
        }
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_LSTAT || mtype == SSH_FXP_STAT) {
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        struct stat st;
        int rc = (mtype == SSH_FXP_LSTAT) ? lstat(s->path1, &st) : stat(s->path1, &st);

        if (rc != 0) return send_status(s, id, errno_to_fx(errno));
        return send_attrs(s, id, &st);
    }

    if (mtype == SSH_FXP_FSTAT) {
        const uint8_t *hp = NULL;
        size_t hl = 0U;

        if (!ssh_get_str(&rb, &hp, &hl)) return send_status(s, id, SSH_FX_BAD_MESSAGE);
        struct sftp_handle *h = decode_handle(s, hp, hl, true, false);

        if (h == NULL) return send_status(s, id, SSH_FX_FAILURE);
        struct stat st;

        if (fstat(h->fd, &st) != 0) return send_status(s, id, errno_to_fx(errno));
        return send_attrs(s, id, &st);
    }

    if (mtype == SSH_FXP_SETSTAT) {
        struct sftp_attrs a;

        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1)) || !sftp_decode_attrs(&rb, &a)) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        int err = 0;

        if (!apply_attrs_path(s->path1, &a, &err)) return send_status(s, id, errno_to_fx(err));
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_FSETSTAT) {
        const uint8_t *hp = NULL;
        size_t hl = 0U;
        struct sftp_attrs a;

        if (!ssh_get_str(&rb, &hp, &hl) || !sftp_decode_attrs(&rb, &a)) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        struct sftp_handle *h = decode_handle(s, hp, hl, true, false);

        if (h == NULL) return send_status(s, id, SSH_FX_FAILURE);
        int err = 0;

        if (!apply_attrs_fd(h->fd, &a, &err)) return send_status(s, id, errno_to_fx(err));
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_OPENDIR) {
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        int slot = alloc_handle_slot(s);

        if (slot < 0) return send_status(s, id, SSH_FX_FAILURE);
        const char *dp = (s->path1[0] == '\0') ? "." : s->path1;
        DIR *dirp = opendir(dp);

        if (dirp == NULL) return send_status(s, id, errno_to_fx(errno));
        struct sftp_handle *h = &s->handles[slot];

        memset(h, 0, sizeof(*h));
        h->active = true;
        h->is_dir = true;
        h->gen = next_handle_gen(s);
        h->fd = -1;
        h->dirp = dirp;
        (void)snprintf(h->path, sizeof(h->path), "%s", dp);
        return send_handle(s, id, (uint32_t)slot, h->gen);
    }

    if (mtype == SSH_FXP_READDIR) {
        const uint8_t *hp = NULL;
        size_t hl = 0U;

        if (!ssh_get_str(&rb, &hp, &hl)) return send_status(s, id, SSH_FX_BAD_MESSAGE);
        struct sftp_handle *h = decode_handle(s, hp, hl, true, true);

        if (h == NULL) return send_status(s, id, SSH_FX_FAILURE);
        return handle_readdir(s, id, h);
    }

    if (mtype == SSH_FXP_REMOVE) {
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        if (unlink(s->path1) != 0) return send_status(s, id, errno_to_fx(errno));
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_MKDIR) {
        struct sftp_attrs a;

        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1)) || !sftp_decode_attrs(&rb, &a)) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        mode_t mode = ((a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U)
            ? (mode_t)(a.perm & 0777U) : (mode_t)0755;

        if (mkdir(s->path1, mode) != 0) return send_status(s, id, errno_to_fx(errno));
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_RMDIR) {
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        if (rmdir(s->path1) != 0) return send_status(s, id, errno_to_fx(errno));
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_REALPATH) {
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        const char *q = (s->path1[0] == '\0') ? "." : s->path1;

        if (realpath(q, s->resolved) == NULL) {
            return send_status(s, id, errno_to_fx(errno));
        }
        struct ssh_buf wb;
        struct sftp_attrs empty;

        memset(&empty, 0, sizeof(empty));
        ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
        ssh_put_u8(&wb, SSH_FXP_NAME);
        ssh_put_u32(&wb, id);
        ssh_put_u32(&wb, 1U);
        ssh_put_cstr(&wb, s->resolved);
        ssh_put_cstr(&wb, s->resolved);
        sftp_encode_attrs(&wb, &empty);
        return !wb.err && send_packet(s, wb.len);
    }

    if (mtype == SSH_FXP_RENAME) {
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))
            || !ssh_get_cstr_copy(&rb, s->path2, sizeof(s->path2))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        struct stat st1, st2;

        if (lstat(s->path1, &st1) != 0) {
            return send_status(s, id, errno_to_fx(errno));
        }
        /* SFTP v3 draft-02 Section 6.5: RENAME fails if target already exists;
         * use atomic link+unlink for non-directories (matching OpenSSH sftp-server). */
        if (S_ISREG(st1.st_mode) || S_ISLNK(st1.st_mode)) {
            if (link(s->path1, s->path2) == 0) {
                if (unlink(s->path1) != 0) {
                    int ue = errno;

                    (void)unlink(s->path2);
                    return send_status(s, id, errno_to_fx(ue));
                }
                return send_status(s, id, SSH_FX_OK);
            }
            if (errno == EEXIST) {
                return send_status(s, id, SSH_FX_FAILURE);
            }
            if (errno != EXDEV && errno != EPERM && errno != EOPNOTSUPP) {
                return send_status(s, id, errno_to_fx(errno));
            }
        }
        if (lstat(s->path2, &st2) == 0) {
            return send_status(s, id, SSH_FX_FAILURE);
        }
        if (rename(s->path1, s->path2) != 0) return send_status(s, id, errno_to_fx(errno));
        return send_status(s, id, SSH_FX_OK);
    }

    if (mtype == SSH_FXP_READLINK) {
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        ssize_t n = readlink(s->path1, s->resolved, sizeof(s->resolved) - 1U);

        if (n < 0) return send_status(s, id, errno_to_fx(errno));
        s->resolved[n] = '\0';
        struct ssh_buf wb;
        struct sftp_attrs empty;

        memset(&empty, 0, sizeof(empty));
        ssh_wbuf_init(&wb, s->tx_buf + 4U, SFTP_MAX_PACKET);
        ssh_put_u8(&wb, SSH_FXP_NAME);
        ssh_put_u32(&wb, id);
        ssh_put_u32(&wb, 1U);
        ssh_put_cstr(&wb, s->resolved);
        ssh_put_cstr(&wb, s->resolved);
        sftp_encode_attrs(&wb, &empty);
        return !wb.err && send_packet(s, wb.len);
    }

    if (mtype == SSH_FXP_SYMLINK) {
        /* Matches OpenSSH sftp-server order: targetpath (p1), linkpath (p2) */
        if (!ssh_get_cstr_copy(&rb, s->path1, sizeof(s->path1))
            || !ssh_get_cstr_copy(&rb, s->path2, sizeof(s->path2))) {
            return send_status(s, id, SSH_FX_BAD_MESSAGE);
        }
        if (symlink(s->path1, s->path2) != 0) return send_status(s, id, errno_to_fx(errno));
        return send_status(s, id, SSH_FX_OK);
    }

    return send_status(s, id, SSH_FX_OP_UNSUPPORTED);
}

int ssh_sftp_server_run(int in_fd, int out_fd)
{
    struct sftp_srv *s = (struct sftp_srv *)calloc(1U, sizeof(*s));

    if (s == NULL) {
        return 1;
    }
    s->in_fd = in_fd;
    s->out_fd = out_fd;
    for (int i = 0; i < SFTP_MAX_HANDLES; ++i) {
        s->handles[i].fd = -1;
    }
    s->rx_buf = (uint8_t *)malloc(SFTP_MAX_PACKET);
    s->tx_buf = (uint8_t *)malloc(4U + SFTP_MAX_PACKET);
    s->io_buf = (uint8_t *)malloc(SFTP_SERVER_MAX_IO);
    if (s->rx_buf == NULL || s->tx_buf == NULL || s->io_buf == NULL) {
        free(s->rx_buf); free(s->tx_buf); free(s->io_buf); free(s);
        return 1;
    }

    int rc = 0;

    for (;;) {
        uint8_t hdr[4];
        size_t got = 0U;

        while (got < 4U) {
            ssize_t r = read(s->in_fd, hdr + got, 4U - got);

            if (r < 0) {
                if (errno == EINTR) continue;
                rc = 1;
                goto done;
            }
            if (r == 0) {
                if (got != 0U) rc = 1;
                goto done;
            }
            got += (size_t)r;
        }
        uint32_t pkt_len = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16)
            | ((uint32_t)hdr[2] << 8) | (uint32_t)hdr[3];

        if (pkt_len == 0U || pkt_len > SFTP_MAX_PACKET) {
            rc = 1;
            break;
        }
        if (!fd_read_exact(s->in_fd, s->rx_buf, (size_t)pkt_len)) {
            rc = 1;
            break;
        }
        if (!dispatch_request(s, (size_t)pkt_len)) {
            rc = 1;
            break;
        }
    }

done:
    for (int i = 0; i < SFTP_MAX_HANDLES; ++i) {
        close_handle(&s->handles[i]);
    }
    free(s->rx_buf);
    free(s->tx_buf);
    free(s->io_buf);
    free(s);
    return rc;
}
