#include "user/posix_ssh/ssh_proto.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static inline uint32_t w_rd32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void w_wr32_be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* ==================== Wire buffer helpers ==================== */

void ssh_wbuf_init(struct ssh_buf *b, uint8_t *buf, size_t cap)
{
    b->data = buf;
    b->len = 0U;
    b->cap = cap;
    b->pos = 0U;
    b->err = (buf == NULL);
}

void ssh_rbuf_init(struct ssh_buf *b, const uint8_t *buf, size_t len)
{
    b->data = (uint8_t *)(uintptr_t)buf;
    b->len = len;
    b->cap = len;
    b->pos = 0U;
    b->err = (buf == NULL && len > 0U);
}

void ssh_put_u8(struct ssh_buf *b, uint8_t v)
{
    if (b->err || b->len + 1U > b->cap) {
        b->err = true;
        return;
    }
    b->data[b->len++] = v;
}

void ssh_put_bool(struct ssh_buf *b, bool v)
{
    ssh_put_u8(b, v ? 1U : 0U);
}

void ssh_put_u32(struct ssh_buf *b, uint32_t v)
{
    if (b->err || b->len + 4U > b->cap) {
        b->err = true;
        return;
    }
    w_wr32_be(b->data + b->len, v);
    b->len += 4U;
}

void ssh_put_raw(struct ssh_buf *b, const uint8_t *p, size_t n)
{
    if (b->err || n > b->cap - b->len) {
        b->err = true;
        return;
    }
    if (n > 0U) {
        memcpy(b->data + b->len, p, n);
        b->len += n;
    }
}

void ssh_put_str(struct ssh_buf *b, const uint8_t *p, size_t n)
{
    if (n > UINT32_MAX) {
        b->err = true;
        return;
    }
    ssh_put_u32(b, (uint32_t)n);
    ssh_put_raw(b, p, n);
}

void ssh_put_cstr(struct ssh_buf *b, const char *s)
{
    size_t n = (s != NULL) ? strlen(s) : 0U;

    ssh_put_str(b, (const uint8_t *)s, n);
}

void ssh_put_mpint_be(struct ssh_buf *b, const uint8_t *be, size_t n)
{
    size_t off = 0U;

    while (off < n && be[off] == 0U) {
        ++off;
    }
    if (off == n) {
        ssh_put_u32(b, 0U);
        return;
    }
    size_t rem = n - off;
    bool need_zero = (be[off] & 0x80U) != 0U;

    ssh_put_u32(b, (uint32_t)(rem + (need_zero ? 1U : 0U)));
    if (need_zero) {
        ssh_put_u8(b, 0U);
    }
    ssh_put_raw(b, be + off, rem);
}

bool ssh_get_u8(struct ssh_buf *b, uint8_t *out)
{
    if (b->err || b->pos + 1U > b->len) {
        b->err = true;
        return false;
    }
    *out = b->data[b->pos++];
    return true;
}

bool ssh_get_bool(struct ssh_buf *b, bool *out)
{
    uint8_t v = 0U;

    if (!ssh_get_u8(b, &v)) {
        return false;
    }
    *out = (v != 0U);
    return true;
}

bool ssh_get_u32(struct ssh_buf *b, uint32_t *out)
{
    if (b->err || b->len - b->pos < 4U) {
        b->err = true;
        return false;
    }
    *out = w_rd32_be(b->data + b->pos);
    b->pos += 4U;
    return true;
}

bool ssh_get_str(struct ssh_buf *b, const uint8_t **ptr_out, size_t *len_out)
{
    uint32_t n = 0U;

    if (!ssh_get_u32(b, &n)) {
        return false;
    }
    if ((size_t)n > b->len - b->pos) {
        b->err = true;
        return false;
    }
    if (ptr_out != NULL) *ptr_out = b->data + b->pos;
    if (len_out != NULL) *len_out = (size_t)n;
    b->pos += (size_t)n;
    return true;
}

bool ssh_get_cstr_copy(struct ssh_buf *b, char *out, size_t out_cap)
{
    const uint8_t *p = NULL;
    size_t n = 0U;

    if (!ssh_get_str(b, &p, &n) || out_cap == 0U || n >= out_cap) {
        return false;
    }
    for (size_t i = 0U; i < n; ++i) {
        if (p[i] == 0U) {
            return false;
        }
    }
    if (n > 0U) {
        memcpy(out, p, n);
    }
    out[n] = '\0';
    return true;
}

bool ssh_namelist_has(const uint8_t *list, size_t list_len, const char *tok)
{
    size_t tlen = strlen(tok);
    size_t i = 0U;

    while (i < list_len) {
        size_t s = i;

        while (i < list_len && list[i] != ',') {
            ++i;
        }
        if (i - s == tlen && memcmp(list + s, tok, tlen) == 0) {
            return true;
        }
        if (i < list_len && list[i] == ',') {
            ++i;
        }
    }
    return false;
}

/* ==================== OpenSSH Ed25519 key codec ==================== */

void ssh_ed25519_encode_pubblob(const uint8_t pk[32], uint8_t out[SSH_ED25519_PUBBLOB_LEN])
{
    struct ssh_buf b;

    ssh_wbuf_init(&b, out, SSH_ED25519_PUBBLOB_LEN);
    ssh_put_cstr(&b, "ssh-ed25519");
    ssh_put_str(&b, pk, 32U);
}

bool ssh_ed25519_decode_pubblob(const uint8_t *blob, size_t len, uint8_t pk_out[32])
{
    struct ssh_buf b;
    const uint8_t *ktype = NULL, *kbytes = NULL;
    size_t ktlen = 0U, kblen = 0U;

    ssh_rbuf_init(&b, blob, len);
    if (!ssh_get_str(&b, &ktype, &ktlen) || !ssh_get_str(&b, &kbytes, &kblen)) {
        return false;
    }
    if (b.pos != b.len || ktlen != 11U || memcmp(ktype, "ssh-ed25519", 11U) != 0 || kblen != 32U) {
        return false;
    }
    memcpy(pk_out, kbytes, 32U);
    return true;
}

void ssh_ed25519_fingerprint(const uint8_t pk[32], char out[64])
{
    uint8_t blob[SSH_ED25519_PUBBLOB_LEN];
    uint8_t digest[32];

    ssh_ed25519_encode_pubblob(pk, blob);
    ssh_sha256(blob, sizeof(blob), digest);
    memcpy(out, "SHA256:", 7U);
    (void)ssh_b64_encode(digest, 32U, out + 7U, 57U, false);
}

static bool write_all_fd(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

static char *read_file_fd(int fd, size_t max_bytes, size_t *len_out)
{
    size_t cap = 1024U;
    size_t len = 0U;
    char *buf = (char *)malloc(cap);

    if (buf == NULL) {
        return NULL;
    }
    for (;;) {
        if (len + 256U >= cap) {
            if (cap >= max_bytes) {
                free(buf);
                return NULL;
            }
            size_t ncap = cap * 2U;

            if (ncap > max_bytes) ncap = max_bytes;
            char *nb = (char *)realloc(buf, ncap);

            if (nb == NULL) {
                free(buf);
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1U);

        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    buf[len] = '\0';
    if (len_out != NULL) *len_out = len;
    return buf;
}

bool ssh_write_openssh_keypair(
    const char *priv_path,
    const uint8_t pk[32],
    const uint8_t sk[64],
    const char *comment
)
{
    if (priv_path == NULL || comment == NULL) {
        return false;
    }
    size_t clen = strlen(comment);

    if (clen > 128U) {
        return false;
    }
    uint8_t *raw = (uint8_t *)calloc(1U, 1024U);
    uint8_t *privsec = (uint8_t *)calloc(1U, 384U);
    char *b64 = (char *)calloc(1U, 1536U);
    char *pub_path = (char *)malloc(strlen(priv_path) + 8U);

    if (raw == NULL || privsec == NULL || b64 == NULL || pub_path == NULL) {
        free(raw); free(privsec); free(b64); free(pub_path);
        return false;
    }
    uint8_t pubblob[SSH_ED25519_PUBBLOB_LEN];
    uint8_t chk_bytes[4];
    bool ok = false;

    ssh_ed25519_encode_pubblob(pk, pubblob);
    if (!ssh_random_bytes(chk_bytes, 4U)) {
        goto done;
    }
    uint32_t checkint = w_rd32_be(chk_bytes);
    struct ssh_buf pb, ob;

    ssh_wbuf_init(&pb, privsec, 384U);
    ssh_put_u32(&pb, checkint);
    ssh_put_u32(&pb, checkint);
    ssh_put_cstr(&pb, "ssh-ed25519");
    ssh_put_str(&pb, pk, 32U);
    ssh_put_str(&pb, sk, 64U);
    ssh_put_str(&pb, (const uint8_t *)comment, clen);
    uint8_t pad = 1U;

    while ((pb.len % 8U) != 0U) {
        ssh_put_u8(&pb, pad++);
    }
    if (pb.err) {
        goto done;
    }

    ssh_wbuf_init(&ob, raw, 1024U);
    ssh_put_raw(&ob, (const uint8_t *)"openssh-key-v1", 15U); /* includes trailing NUL */
    ssh_put_cstr(&ob, "none");
    ssh_put_cstr(&ob, "none");
    ssh_put_cstr(&ob, "");
    ssh_put_u32(&ob, 1U);
    ssh_put_str(&ob, pubblob, sizeof(pubblob));
    ssh_put_str(&ob, privsec, pb.len);
    if (ob.err) {
        goto done;
    }

    size_t blen = ssh_b64_encode(raw, ob.len, b64, 1536U, true);
    int pfd = open(priv_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);

    if (pfd < 0) {
        goto done;
    }
    if (fchmod(pfd, 0600) != 0) {
        (void)close(pfd);
        goto done;
    }
    bool wok = write_all_fd(pfd, "-----BEGIN OPENSSH PRIVATE KEY-----\n", 36U);

    for (size_t off = 0U; wok && off < blen; off += 70U) {
        size_t chunk = (blen - off > 70U) ? 70U : (blen - off);

        wok = write_all_fd(pfd, b64 + off, chunk) && write_all_fd(pfd, "\n", 1U);
    }
    wok = wok && write_all_fd(pfd, "-----END OPENSSH PRIVATE KEY-----\n", 34U);
    if (close(pfd) != 0 || !wok) {
        goto done;
    }

    /* Write .pub file (0644) */
    (void)snprintf(pub_path, strlen(priv_path) + 8U, "%s.pub", priv_path);
    size_t pblen = ssh_b64_encode(pubblob, sizeof(pubblob), b64, 1536U, true);
    int ufd = open(pub_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

    if (ufd < 0) {
        goto done;
    }
    wok = write_all_fd(ufd, "ssh-ed25519 ", 12U)
        && write_all_fd(ufd, b64, pblen)
        && (clen == 0U || (write_all_fd(ufd, " ", 1U) && write_all_fd(ufd, comment, clen)))
        && write_all_fd(ufd, "\n", 1U);
    if (close(ufd) == 0 && wok) {
        ok = true;
    }

done:
    ssh_zero_mem(privsec, 384U);
    ssh_zero_mem(raw, 1024U);
    ssh_zero_mem(b64, 1536U);
    free(privsec);
    free(raw);
    free(b64);
    free(pub_path);
    return ok;
}

bool ssh_load_openssh_privkey(
    const char *path,
    uint8_t pk_out[32],
    uint8_t sk_out[64],
    char *comment_out,
    size_t comment_cap,
    bool enforce_mode
)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);

    if (fd < 0) {
        return false;
    }
    struct stat st;

    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)close(fd);
        return false;
    }
    if (enforce_mode && (st.st_mode & 0077) != 0) {
        (void)close(fd);
        return false;
    }
    size_t flen = 0U;
    char *text = read_file_fd(fd, 16384U, &flen);

    (void)close(fd);
    if (text == NULL) {
        return false;
    }
    static const char k_hdr[] = "-----BEGIN OPENSSH PRIVATE KEY-----";
    static const char k_ftr[] = "-----END OPENSSH PRIVATE KEY-----";
    char *h = strstr(text, k_hdr);
    char *f = (h != NULL) ? strstr(h + sizeof(k_hdr) - 1U, k_ftr) : NULL;
    uint8_t *raw = (uint8_t *)malloc(2048U);
    bool ok = false;

    if (h == NULL || f == NULL || raw == NULL) {
        goto done;
    }
    const char *body = h + sizeof(k_hdr) - 1U;
    size_t raw_len = 0U;

    if (!ssh_b64_decode(body, (size_t)(f - body), raw, 2048U, &raw_len)) {
        goto done;
    }
    if (raw_len < 15U || memcmp(raw, "openssh-key-v1", 15U) != 0) {
        goto done;
    }
    struct ssh_buf b;
    const uint8_t *cip = NULL, *kdf = NULL, *kopt = NULL, *pubb = NULL, *privb = NULL;
    size_t ciplen = 0U, kdflen = 0U, koptlen = 0U, pubblen = 0U, privblen = 0U;
    uint32_t nkeys = 0U;

    ssh_rbuf_init(&b, raw + 15U, raw_len - 15U);
    if (!ssh_get_str(&b, &cip, &ciplen) || !ssh_get_str(&b, &kdf, &kdflen)
        || !ssh_get_str(&b, &kopt, &koptlen) || !ssh_get_u32(&b, &nkeys)
        || !ssh_get_str(&b, &pubb, &pubblen) || !ssh_get_str(&b, &privb, &privblen)) {
        goto done;
    }
    if (ciplen != 4U || memcmp(cip, "none", 4U) != 0
        || kdflen != 4U || memcmp(kdf, "none", 4U) != 0
        || nkeys != 1U) {
        goto done;
    }
    uint8_t outer_pk[32];

    if (!ssh_ed25519_decode_pubblob(pubb, pubblen, outer_pk)) {
        goto done;
    }
    struct ssh_buf pb;
    uint32_t c1 = 0U, c2 = 0U;
    const uint8_t *kt = NULL, *pk = NULL, *sk = NULL, *cm = NULL;
    size_t ktlen = 0U, pklen = 0U, sklen = 0U, cmlen = 0U;

    ssh_rbuf_init(&pb, privb, privblen);
    if (!ssh_get_u32(&pb, &c1) || !ssh_get_u32(&pb, &c2) || c1 != c2
        || !ssh_get_str(&pb, &kt, &ktlen)
        || !ssh_get_str(&pb, &pk, &pklen)
        || !ssh_get_str(&pb, &sk, &sklen)
        || !ssh_get_str(&pb, &cm, &cmlen)) {
        goto done;
    }
    if (ktlen != 11U || memcmp(kt, "ssh-ed25519", 11U) != 0
        || pklen != 32U || sklen != 64U
        || !ssh_ct_eq(pk, outer_pk, 32U)
        || !ssh_ct_eq(sk + 32U, pk, 32U)) {
        goto done;
    }
    /* Verify standard 1, 2, 3, ... padding */
    uint8_t expect_pad = 1U;

    while (pb.pos < pb.len) {
        uint8_t byte = 0U;

        if (!ssh_get_u8(&pb, &byte) || byte != expect_pad++) {
            goto done;
        }
    }
    memcpy(pk_out, pk, 32U);
    memcpy(sk_out, sk, 64U);
    if (comment_out != NULL && comment_cap > 0U) {
        size_t take = (cmlen < comment_cap - 1U) ? cmlen : (comment_cap - 1U);

        if (take > 0U) memcpy(comment_out, cm, take);
        comment_out[take] = '\0';
    }
    ok = true;

done:
    if (raw != NULL) {
        ssh_zero_mem(raw, 2048U);
        free(raw);
    }
    ssh_zero_mem(text, flen);
    free(text);
    return ok;
}

bool ssh_parse_openssh_pubkey_line(
    const char *line,
    uint8_t pk_out[32],
    char *comment_out,
    size_t comment_cap
)
{
    if (line == NULL) {
        return false;
    }
    const char *p = line;

    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0' || *p == '#' || *p == '\n' || *p == '\r') {
        return false;
    }
    if (strncmp(p, "ssh-ed25519", 11U) != 0 || (p[11] != ' ' && p[11] != '\t')) {
        return false;
    }
    p += 11U;
    while (*p == ' ' || *p == '\t') ++p;
    const char *b_start = p;

    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        ++p;
    }
    size_t b_len = (size_t)(p - b_start);

    if (b_len == 0U || b_len > 256U) {
        return false;
    }
    uint8_t blob[128];
    size_t blob_len = 0U;

    if (!ssh_b64_decode(b_start, b_len, blob, sizeof(blob), &blob_len)) {
        return false;
    }
    if (!ssh_ed25519_decode_pubblob(blob, blob_len, pk_out)) {
        return false;
    }
    if (comment_out != NULL && comment_cap > 0U) {
        while (*p == ' ' || *p == '\t') ++p;
        const char *c_start = p;

        while (*p != '\0' && *p != '\r' && *p != '\n') ++p;
        size_t clen = (size_t)(p - c_start);

        if (clen >= comment_cap) clen = comment_cap - 1U;
        if (clen > 0U) memcpy(comment_out, c_start, clen);
        comment_out[clen] = '\0';
    }
    return true;
}

bool ssh_authorized_keys_match(const char *path, const uint8_t pk[32], uid_t expected_uid)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);

    if (fd < 0) {
        return false;
    }
    struct stat st;

    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)close(fd);
        return false;
    }
    /* Refuse group- or world-writable authorized_keys and foreign owners */
    if ((st.st_mode & 0022) != 0 || (st.st_uid != expected_uid && st.st_uid != 0)) {
        (void)close(fd);
        return false;
    }
    size_t flen = 0U;
    char *text = read_file_fd(fd, 32768U, &flen);

    (void)close(fd);
    if (text == NULL) {
        return false;
    }
    bool found = false;
    char *p = text;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) *nl = '\0';
        uint8_t cand[32];

        if (ssh_parse_openssh_pubkey_line(p, cand, NULL, 0U) && ssh_ct_eq(cand, pk, 32U)) {
            found = true;
            break;
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    free(text);
    return found;
}

/* ==================== Socket timed I/O ==================== */

static bool sock_wait_io(
    int fd,
    short events,
    int timeout_ms,
    const volatile sig_atomic_t *stop_flag
)
{
    for (;;) {
        if (stop_flag != NULL && *stop_flag != 0) {
            return false;
        }
        struct pollfd pfd = {.fd = fd, .events = events, .revents = 0};
        int r = poll(&pfd, 1U, timeout_ms);

        if (r < 0) {
            if (errno == EINTR) {
                if (stop_flag != NULL && *stop_flag != 0) return false;
                continue;
            }
            return false;
        }
        if (r == 0) {
            return false;
        }
        if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) {
            return false;
        }
        if ((pfd.revents & (events | POLLHUP)) != 0) {
            return true;
        }
    }
}

static bool sock_send_all(
    int fd,
    const uint8_t *buf,
    size_t len,
    int timeout_ms,
    const volatile sig_atomic_t *stop_flag
)
{
    size_t off = 0U;

    while (off < len) {
        if (timeout_ms >= 0 && !sock_wait_io(fd, POLLOUT, timeout_ms, stop_flag)) {
            return false;
        }
        ssize_t w = send(fd, buf + off, len - off, 0);

        if (w < 0) {
            if (errno == EINTR) {
                if (stop_flag != NULL && *stop_flag != 0) return false;
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        if (w == 0) {
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

static bool sock_recv_all(
    int fd,
    uint8_t *buf,
    size_t len,
    int timeout_ms,
    const volatile sig_atomic_t *stop_flag
)
{
    size_t off = 0U;

    while (off < len) {
        if (timeout_ms >= 0 && !sock_wait_io(fd, POLLIN, timeout_ms, stop_flag)) {
            return false;
        }
        ssize_t r = recv(fd, buf + off, len - off, 0);

        if (r < 0) {
            if (errno == EINTR) {
                if (stop_flag != NULL && *stop_flag != 0) return false;
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        if (r == 0) {
            return false;
        }
        off += (size_t)r;
    }
    return true;
}

/* ==================== SSH-2 Transport Layer ==================== */

bool ssh_conn_init(struct ssh_conn *c, int fd, bool is_server)
{
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    c->is_server = is_server;
    (void)snprintf(c->local_banner, sizeof(c->local_banner), "%s", SSH_LOCAL_BANNER);
    c->io_buf = (uint8_t *)malloc(SSH_MAX_PACKET_LEN + 64U);
    c->pkt_buf = (uint8_t *)malloc(SSH_MAX_PACKET_LEN + 64U);
    c->tx_buf = (uint8_t *)malloc(SSH_MAX_PACKET_LEN + 64U);
    if (c->io_buf == NULL || c->pkt_buf == NULL || c->tx_buf == NULL) {
        ssh_conn_cleanup(c);
        return false;
    }
    return true;
}

void ssh_conn_cleanup(struct ssh_conn *c)
{
    if (c->io_buf != NULL) {
        ssh_zero_mem(c->io_buf, SSH_MAX_PACKET_LEN + 64U);
        free(c->io_buf);
        c->io_buf = NULL;
    }
    if (c->pkt_buf != NULL) {
        ssh_zero_mem(c->pkt_buf, SSH_MAX_PACKET_LEN + 64U);
        free(c->pkt_buf);
        c->pkt_buf = NULL;
    }
    if (c->tx_buf != NULL) {
        ssh_zero_mem(c->tx_buf, SSH_MAX_PACKET_LEN + 64U);
        free(c->tx_buf);
        c->tx_buf = NULL;
    }
    ssh_zero_mem(c->tx_key, sizeof(c->tx_key));
    ssh_zero_mem(c->rx_key, sizeof(c->rx_key));
    ssh_zero_mem(c->session_id, sizeof(c->session_id));
}

bool ssh_conn_exchange_banners(struct ssh_conn *c, int timeout_ms)
{
    char line[SSH_BANNER_MAX + 3];
    size_t l = strlen(c->local_banner);

    memcpy(line, c->local_banner, l);
    line[l] = '\r';
    line[l + 1U] = '\n';
    if (!sock_send_all(c->fd, (const uint8_t *)line, l + 2U, timeout_ms, c->stop_flag)) {
        return false;
    }
    for (int tries = 0; tries < 16; ++tries) {
        size_t pos = 0U;
        bool got_nl = false;

        while (pos < SSH_BANNER_MAX) {
            uint8_t ch = 0U;

            if (!sock_recv_all(c->fd, &ch, 1U, timeout_ms, c->stop_flag)) {
                return false;
            }
            if (ch == '\0') {
                return false;
            }
            if (ch == '\n') {
                got_nl = true;
                break;
            }
            c->peer_banner[pos++] = (char)ch;
        }
        if (!got_nl) {
            return false;
        }
        if (pos > 0U && c->peer_banner[pos - 1U] == '\r') {
            --pos;
        }
        c->peer_banner[pos] = '\0';
        if (strncmp(c->peer_banner, "SSH-2.0-", 8U) == 0) {
            return true;
        }
        if (c->is_server) {
            /* RFC 4253: client must not send pre-banner lines */
            return false;
        }
    }
    return false;
}

bool ssh_conn_send_packet(struct ssh_conn *c, const uint8_t *payload, size_t payload_len, int timeout_ms)
{
    if (payload_len == 0U || payload_len > SSH_MAX_PACKET_LEN - 32U) {
        return false;
    }
    if (c->encrypted_tx && c->tx_enc_count >= (UINT64_C(1) << 31)) {
        /* Fail closed before uint32_t seqno wraparound can ever reuse a ChaCha20-Poly1305 nonce. */
        return false;
    }
    size_t block = 8U;
    /* Under chacha20-poly1305@openssh.com, 4-byte length is AAD (not included in block multiple) */
    size_t pad_basis = c->encrypted_tx ? (1U + payload_len) : (4U + 1U + payload_len);
    size_t pad_len = block - (pad_basis % block);

    if (pad_len < 4U) {
        pad_len += block;
    }
    size_t pkt_len = 1U + payload_len + pad_len;
    size_t total_plain = 4U + pkt_len;

    if (total_plain + 16U > SSH_MAX_PACKET_LEN + 64U) {
        return false;
    }
    uint8_t *plain = c->tx_buf;

    w_wr32_be(plain, (uint32_t)pkt_len);
    plain[4] = (uint8_t)pad_len;
    memcpy(plain + 5U, payload, payload_len);
    if (!ssh_random_bytes(plain + 5U + payload_len, pad_len)) {
        memset(plain + 5U + payload_len, 0, pad_len);
    }

    bool ok;

    if (c->encrypted_tx) {
        ssh_openssh_chacha_encrypt_packet(c->tx_key, c->tx_seqno, plain, total_plain, c->io_buf);
        ssh_zero_mem(plain, total_plain);
        ok = sock_send_all(c->fd, c->io_buf, total_plain + 16U, timeout_ms, c->stop_flag);
    } else {
        ok = sock_send_all(c->fd, plain, total_plain, timeout_ms, c->stop_flag);
        ssh_zero_mem(plain, total_plain);
    }
    if (ok) {
        ++c->tx_seqno;
        if (c->encrypted_tx) {
            ++c->tx_enc_count;
        }
    }
    return ok;
}

bool ssh_conn_recv_packet(struct ssh_conn *c, size_t *payload_len_out, int timeout_ms)
{
    for (;;) {
        if (c->encrypted_rx && c->rx_enc_count >= (UINT64_C(1) << 31)) {
            return false;
        }
        if (!sock_recv_all(c->fd, c->io_buf, 4U, timeout_ms, c->stop_flag)) {
            return false;
        }
        uint32_t pkt_len = c->encrypted_rx
            ? ssh_openssh_chacha_decrypt_length(c->rx_key, c->rx_seqno, c->io_buf)
            : w_rd32_be(c->io_buf);

        if (pkt_len < 6U || pkt_len > SSH_MAX_PACKET_LEN) {
            return false;
        }
        if (c->encrypted_rx) {
            if ((pkt_len % 8U) != 0U) {
                return false;
            }
            if (!sock_recv_all(c->fd, c->io_buf + 4U, (size_t)pkt_len + 16U, timeout_ms, c->stop_flag)) {
                return false;
            }
            if (!ssh_openssh_chacha_decrypt_packet(
                c->rx_key, c->rx_seqno, c->io_buf, 4U + (size_t)pkt_len,
                c->io_buf + 4U + (size_t)pkt_len, c->pkt_buf
            )) {
                return false;
            }
        } else {
            if (((4U + pkt_len) % 8U) != 0U) {
                return false;
            }
            if (!sock_recv_all(c->fd, c->pkt_buf, (size_t)pkt_len, timeout_ms, c->stop_flag)) {
                return false;
            }
        }
        ++c->rx_seqno;
        if (c->encrypted_rx) {
            ++c->rx_enc_count;
        }

        uint8_t pad_len = c->pkt_buf[0];

        if (pad_len < 4U || (size_t)pad_len + 1U >= (size_t)pkt_len) {
            return false;
        }
        size_t plen = (size_t)pkt_len - 1U - (size_t)pad_len;

        memmove(c->pkt_buf, c->pkt_buf + 1U, plen);
        uint8_t mtype = c->pkt_buf[0];

        /* RFC 8308: EXT_INFO is only valid after initial NEWKEYS (encrypted_rx). */
        if (mtype == SSH_MSG_EXT_INFO) {
            if (!c->encrypted_rx) {
                return false;
            }
            continue;
        }
        /* Skip transport-level IGNORE/DEBUG outside strict initial KEX */
        if (mtype == SSH_MSG_IGNORE || mtype == SSH_MSG_DEBUG) {
            if (c->strict_kex && !c->encrypted_rx) {
                return false;
            }
            continue;
        }
        if (mtype == SSH_MSG_DISCONNECT) {
            return false;
        }
        *payload_len_out = plen;
        return true;
    }
}

void ssh_conn_send_disconnect(struct ssh_conn *c, uint32_t reason, const char *desc)
{
    uint8_t buf[160];
    struct ssh_buf b;

    ssh_wbuf_init(&b, buf, sizeof(buf));
    ssh_put_u8(&b, SSH_MSG_DISCONNECT);
    ssh_put_u32(&b, reason);
    ssh_put_cstr(&b, desc != NULL ? desc : "");
    ssh_put_cstr(&b, "");
    if (!b.err) {
        (void)ssh_conn_send_packet(c, buf, b.len, 1000);
    }
}

/* ==================== KEX (curve25519-sha256 + ssh-ed25519) ==================== */

static bool build_kexinit(bool is_server, uint8_t *out, size_t out_cap, size_t *len_out)
{
    uint8_t cookie[16];
    struct ssh_buf b;

    if (!ssh_random_bytes(cookie, sizeof(cookie))) {
        return false;
    }
    ssh_wbuf_init(&b, out, out_cap);
    ssh_put_u8(&b, SSH_MSG_KEXINIT);
    ssh_put_raw(&b, cookie, 16U);
    ssh_put_cstr(
        &b,
        is_server
            ? "curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-s-v00@openssh.com"
            : "curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-c-v00@openssh.com"
    );
    ssh_put_cstr(&b, "ssh-ed25519");
    ssh_put_cstr(&b, "chacha20-poly1305@openssh.com");
    ssh_put_cstr(&b, "chacha20-poly1305@openssh.com");
    ssh_put_cstr(&b, "hmac-sha2-256");
    ssh_put_cstr(&b, "hmac-sha2-256");
    ssh_put_cstr(&b, "none");
    ssh_put_cstr(&b, "none");
    ssh_put_cstr(&b, "");
    ssh_put_cstr(&b, "");
    ssh_put_bool(&b, false);
    ssh_put_u32(&b, 0U);
    if (b.err) {
        return false;
    }
    *len_out = b.len;
    return true;
}

static bool namelist_first_is(const uint8_t *list, size_t list_len, const char *tok)
{
    size_t tlen = strlen(tok);
    size_t first_len = 0U;

    while (first_len < list_len && list[first_len] != ',') {
        ++first_len;
    }
    return first_len == tlen && memcmp(list, tok, tlen) == 0;
}

static bool parse_peer_kexinit(
    const uint8_t *pkt,
    size_t len,
    bool peer_is_client,
    bool *strict_kex_out,
    bool *skip_guessed_out
)
{
    if (len < 17U || pkt[0] != SSH_MSG_KEXINIT) {
        return false;
    }
    struct ssh_buf b;
    const uint8_t *kex = NULL, *hk = NULL, *c2s = NULL, *s2c = NULL;
    const uint8_t *m1 = NULL, *m2 = NULL, *comp1 = NULL, *comp2 = NULL, *l1 = NULL, *l2 = NULL;
    size_t kexl = 0U, hkl = 0U, c2sl = 0U, s2cl = 0U;
    size_t m1l = 0U, m2l = 0U, comp1l = 0U, comp2l = 0U, l1l = 0U, l2l = 0U;
    bool fkpf = false;
    uint32_t res = 0U;

    ssh_rbuf_init(&b, pkt + 17U, len - 17U);
    if (!ssh_get_str(&b, &kex, &kexl) || !ssh_get_str(&b, &hk, &hkl)
        || !ssh_get_str(&b, &c2s, &c2sl) || !ssh_get_str(&b, &s2c, &s2cl)
        || !ssh_get_str(&b, &m1, &m1l) || !ssh_get_str(&b, &m2, &m2l)
        || !ssh_get_str(&b, &comp1, &comp1l) || !ssh_get_str(&b, &comp2, &comp2l)
        || !ssh_get_str(&b, &l1, &l1l) || !ssh_get_str(&b, &l2, &l2l)
        || !ssh_get_bool(&b, &fkpf) || !ssh_get_u32(&b, &res)) {
        return false;
    }
    bool ok_kex = ssh_namelist_has(kex, kexl, "curve25519-sha256")
        || ssh_namelist_has(kex, kexl, "curve25519-sha256@libssh.org");
    bool ok_hk = ssh_namelist_has(hk, hkl, "ssh-ed25519");
    bool ok_c2s = ssh_namelist_has(c2s, c2sl, "chacha20-poly1305@openssh.com");
    bool ok_s2c = ssh_namelist_has(s2c, s2cl, "chacha20-poly1305@openssh.com");
    bool ok_comp = ssh_namelist_has(comp1, comp1l, "none")
        && ssh_namelist_has(comp2, comp2l, "none");

    if (!ok_kex || !ok_hk || !ok_c2s || !ok_s2c || !ok_comp) {
        return false;
    }
    if (strict_kex_out != NULL) {
        const char *st_tok = peer_is_client
            ? "kex-strict-c-v00@openssh.com" : "kex-strict-s-v00@openssh.com";

        *strict_kex_out = ssh_namelist_has(kex, kexl, st_tok);
    }
    if (skip_guessed_out != NULL) {
        bool first_kex_ok = namelist_first_is(kex, kexl, "curve25519-sha256")
            || namelist_first_is(kex, kexl, "curve25519-sha256@libssh.org");
        bool first_hk_ok = namelist_first_is(hk, hkl, "ssh-ed25519");

        *skip_guessed_out = fkpf && (!first_kex_ok || !first_hk_ok);
    }
    return true;
}

static void sha256_update_ssh_str(struct ssh_sha256_ctx *sha, const uint8_t *p, size_t n)
{
    uint8_t lbuf[4];

    w_wr32_be(lbuf, (uint32_t)n);
    ssh_sha256_update(sha, lbuf, 4U);
    if (n > 0U) {
        ssh_sha256_update(sha, p, n);
    }
}

static __attribute__((noinline)) void compute_kex_hash_and_keys(
    const char *vc,
    const char *vs,
    const uint8_t *ic, size_t ic_len,
    const uint8_t *is, size_t is_len,
    const uint8_t ks[SSH_ED25519_PUBBLOB_LEN],
    const uint8_t qc[32],
    const uint8_t qs[32],
    const uint8_t shared_k[32],
    uint8_t h_out[32],
    uint8_t session_id[32],
    bool *has_session_id,
    uint8_t c2s_key[64],
    uint8_t s2c_key[64]
)
{
    uint8_t mpint_buf[40];
    struct ssh_buf mb;
    struct ssh_sha256_ctx sha;

    ssh_wbuf_init(&mb, mpint_buf, sizeof(mpint_buf));
    ssh_put_mpint_be(&mb, shared_k, 32U);

    ssh_sha256_init(&sha);
    sha256_update_ssh_str(&sha, (const uint8_t *)vc, strlen(vc));
    sha256_update_ssh_str(&sha, (const uint8_t *)vs, strlen(vs));
    sha256_update_ssh_str(&sha, ic, ic_len);
    sha256_update_ssh_str(&sha, is, is_len);
    sha256_update_ssh_str(&sha, ks, SSH_ED25519_PUBBLOB_LEN);
    sha256_update_ssh_str(&sha, qc, 32U);
    sha256_update_ssh_str(&sha, qs, 32U);
    ssh_sha256_update(&sha, mpint_buf, mb.len);
    ssh_sha256_final(&sha, h_out);

    if (!*has_session_id) {
        memcpy(session_id, h_out, 32U);
        *has_session_id = true;
    }

    /* RFC 4253 Section 7.2: 64-byte keys for chacha20-poly1305@openssh.com ('C' = c2s, 'D' = s2c) */
    uint8_t *keys[2] = {c2s_key, s2c_key};
    uint8_t letters[2] = {'C', 'D'};

    for (size_t idx = 0U; idx < 2U; ++idx) {
        ssh_sha256_init(&sha);
        ssh_sha256_update(&sha, mpint_buf, mb.len);
        ssh_sha256_update(&sha, h_out, 32U);
        ssh_sha256_update(&sha, &letters[idx], 1U);
        ssh_sha256_update(&sha, session_id, 32U);
        ssh_sha256_final(&sha, keys[idx]);

        ssh_sha256_init(&sha);
        ssh_sha256_update(&sha, mpint_buf, mb.len);
        ssh_sha256_update(&sha, h_out, 32U);
        ssh_sha256_update(&sha, keys[idx], 32U);
        ssh_sha256_final(&sha, keys[idx] + 32U);
    }
    ssh_zero_mem(mpint_buf, sizeof(mpint_buf));
}

struct kex_scratch {
    uint8_t eph_sk[32];
    uint8_t qs[32];
    uint8_t qc[32];
    uint8_t shared_k[32];
    uint8_t h[32];
    uint8_t c2s_key[64];
    uint8_t s2c_key[64];
    uint8_t ks[SSH_ED25519_PUBBLOB_LEN];
    uint8_t sig[64];
    uint8_t sig_blob[96];
};

bool ssh_conn_kex_server(
    struct ssh_conn *c,
    const uint8_t host_pk[32],
    const uint8_t host_sk[64],
    int timeout_ms
)
{
    uint8_t *is_buf = (uint8_t *)malloc(512U);
    uint8_t *ic_buf = NULL;
    struct kex_scratch *k = (struct kex_scratch *)calloc(1U, sizeof(*k));
    size_t is_len = 0U, ic_len = 0U;
    bool ok = false;

    if (is_buf == NULL || k == NULL || !build_kexinit(true, is_buf, 512U, &is_len)) {
        goto done;
    }
    if (!ssh_conn_send_packet(c, is_buf, is_len, timeout_ms)) {
        goto done;
    }
    if (!ssh_conn_recv_packet(c, &ic_len, timeout_ms) || ic_len == 0U || ic_len > 8192U) {
        goto done;
    }
    ic_buf = (uint8_t *)malloc(ic_len);
    if (ic_buf == NULL) {
        goto done;
    }
    memcpy(ic_buf, c->pkt_buf, ic_len);
    bool strict = false;
    bool skip_guessed = false;

    if (!parse_peer_kexinit(ic_buf, ic_len, true, &strict, &skip_guessed)) {
        ssh_conn_send_disconnect(c, SSH_DISCONNECT_KEY_EXCHANGE_FAILED, "no matching algorithms");
        goto done;
    }
    if (!c->has_session_id && strict) {
        if (c->rx_seqno != 1U) {
            ssh_conn_send_disconnect(c, SSH_DISCONNECT_PROTOCOL_ERROR, "strict kex violation");
            goto done;
        }
        c->strict_kex = true;
    }

    size_t rlen = 0U;

    if (skip_guessed && !ssh_conn_recv_packet(c, &rlen, timeout_ms)) {
        goto done;
    }
    if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen < 5U || c->pkt_buf[0] != SSH_MSG_KEX_ECDH_INIT) {
        goto done;
    }
    struct ssh_buf rb;
    const uint8_t *qcp = NULL;
    size_t qcl = 0U;

    ssh_rbuf_init(&rb, c->pkt_buf + 1U, rlen - 1U);
    if (!ssh_get_str(&rb, &qcp, &qcl) || qcl != 32U) {
        goto done;
    }
    memcpy(k->qc, qcp, 32U);

    if (!ssh_random_bytes(k->eph_sk, 32U) || !ssh_x25519_base(k->qs, k->eph_sk)
        || !ssh_x25519(k->shared_k, k->eph_sk, k->qc)) {
        ssh_conn_send_disconnect(c, SSH_DISCONNECT_KEY_EXCHANGE_FAILED, "invalid ecdh key");
        goto done;
    }
    ssh_ed25519_encode_pubblob(host_pk, k->ks);
    compute_kex_hash_and_keys(
        c->peer_banner, c->local_banner,
        ic_buf, ic_len, is_buf, is_len,
        k->ks, k->qc, k->qs, k->shared_k, k->h, c->session_id, &c->has_session_id, k->c2s_key, k->s2c_key
    );
    if (!ssh_ed25519_sign(k->sig, k->h, 32U, host_sk)) {
        goto done;
    }

    struct ssh_buf sb;

    ssh_wbuf_init(&sb, k->sig_blob, sizeof(k->sig_blob));
    ssh_put_cstr(&sb, "ssh-ed25519");
    ssh_put_str(&sb, k->sig, 64U);

    struct ssh_buf wb;

    ssh_wbuf_init(&wb, is_buf, 512U);
    ssh_put_u8(&wb, SSH_MSG_KEX_ECDH_REPLY);
    ssh_put_str(&wb, k->ks, sizeof(k->ks));
    ssh_put_str(&wb, k->qs, 32U);
    ssh_put_str(&wb, k->sig_blob, sb.len);
    if (wb.err || !ssh_conn_send_packet(c, is_buf, wb.len, timeout_ms)) {
        goto done;
    }

    uint8_t nk = SSH_MSG_NEWKEYS;

    if (!ssh_conn_send_packet(c, &nk, 1U, timeout_ms)) {
        goto done;
    }
    memcpy(c->tx_key, k->s2c_key, 64U);
    c->encrypted_tx = true;
    c->tx_enc_count = 0U;
    if (c->strict_kex) {
        c->tx_seqno = 0U;
    }

    if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen != 1U || c->pkt_buf[0] != SSH_MSG_NEWKEYS) {
        goto done;
    }
    memcpy(c->rx_key, k->c2s_key, 64U);
    c->encrypted_rx = true;
    c->rx_enc_count = 0U;
    if (c->strict_kex) {
        c->rx_seqno = 0U;
    }
    ok = true;

done:
    if (k != NULL) {
        ssh_zero_mem(k, sizeof(*k));
        free(k);
    }
    free(is_buf);
    free(ic_buf);
    return ok;
}

bool ssh_conn_kex_client(
    struct ssh_conn *c,
    uint8_t server_pk_out[32],
    int timeout_ms
)
{
    uint8_t *ic_buf = (uint8_t *)malloc(512U);
    uint8_t *is_buf = NULL;
    size_t ic_len = 0U, is_len = 0U;
    uint8_t eph_sk[32], qc[32], qs[32], shared_k[32], h[32];
    uint8_t c2s_key[64], s2c_key[64];
    bool ok = false;

    if (ic_buf == NULL || !build_kexinit(false, ic_buf, 512U, &ic_len)) {
        goto done;
    }
    if (!ssh_conn_send_packet(c, ic_buf, ic_len, timeout_ms)) {
        goto done;
    }
    if (!ssh_conn_recv_packet(c, &is_len, timeout_ms) || is_len == 0U || is_len > 8192U) {
        goto done;
    }
    is_buf = (uint8_t *)malloc(is_len);
    if (is_buf == NULL) {
        goto done;
    }
    memcpy(is_buf, c->pkt_buf, is_len);
    bool strict = false;
    bool skip_guessed = false;

    if (!parse_peer_kexinit(is_buf, is_len, false, &strict, &skip_guessed)) {
        ssh_conn_send_disconnect(c, SSH_DISCONNECT_KEY_EXCHANGE_FAILED, "no matching algorithms");
        goto done;
    }
    if (!c->has_session_id && strict) {
        if (c->rx_seqno != 1U) {
            ssh_conn_send_disconnect(c, SSH_DISCONNECT_PROTOCOL_ERROR, "strict kex violation");
            goto done;
        }
        c->strict_kex = true;
    }

    if (!ssh_random_bytes(eph_sk, 32U) || !ssh_x25519_base(qc, eph_sk)) {
        goto done;
    }
    uint8_t init_pkt[48];
    struct ssh_buf wb;

    ssh_wbuf_init(&wb, init_pkt, sizeof(init_pkt));
    ssh_put_u8(&wb, SSH_MSG_KEX_ECDH_INIT);
    ssh_put_str(&wb, qc, 32U);
    if (wb.err || !ssh_conn_send_packet(c, init_pkt, wb.len, timeout_ms)) {
        goto done;
    }

    size_t rlen = 0U;

    if (skip_guessed && !ssh_conn_recv_packet(c, &rlen, timeout_ms)) {
        goto done;
    }
    if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen < 5U || c->pkt_buf[0] != SSH_MSG_KEX_ECDH_REPLY) {
        goto done;
    }
    struct ssh_buf rb, sb;
    const uint8_t *ks = NULL, *qsp = NULL, *sigb = NULL;
    const uint8_t *salg = NULL, *sraw = NULL;
    size_t ksl = 0U, qsl = 0U, sigbl = 0U, salgl = 0U, srawl = 0U;

    ssh_rbuf_init(&rb, c->pkt_buf + 1U, rlen - 1U);
    if (!ssh_get_str(&rb, &ks, &ksl) || !ssh_get_str(&rb, &qsp, &qsl)
        || !ssh_get_str(&rb, &sigb, &sigbl)
        || ksl != SSH_ED25519_PUBBLOB_LEN || qsl != 32U) {
        goto done;
    }
    uint8_t host_pk[32];

    if (!ssh_ed25519_decode_pubblob(ks, ksl, host_pk)) {
        goto done;
    }
    ssh_rbuf_init(&sb, sigb, sigbl);
    if (!ssh_get_str(&sb, &salg, &salgl) || !ssh_get_str(&sb, &sraw, &srawl)
        || salgl != 11U || memcmp(salg, "ssh-ed25519", 11U) != 0 || srawl != 64U) {
        goto done;
    }
    memcpy(qs, qsp, 32U);
    if (!ssh_x25519(shared_k, eph_sk, qs)) {
        ssh_conn_send_disconnect(c, SSH_DISCONNECT_KEY_EXCHANGE_FAILED, "invalid peer ecdh key");
        goto done;
    }
    compute_kex_hash_and_keys(
        c->local_banner, c->peer_banner,
        ic_buf, ic_len, is_buf, is_len,
        ks, qc, qs, shared_k, h, c->session_id, &c->has_session_id, c2s_key, s2c_key
    );
    if (!ssh_ed25519_verify(sraw, h, 32U, host_pk)) {
        ssh_conn_send_disconnect(c, SSH_DISCONNECT_KEY_EXCHANGE_FAILED, "host key signature invalid");
        goto done;
    }

    uint8_t nk = SSH_MSG_NEWKEYS;

    if (!ssh_conn_send_packet(c, &nk, 1U, timeout_ms)) {
        goto done;
    }
    memcpy(c->tx_key, c2s_key, 64U);
    c->encrypted_tx = true;
    c->tx_enc_count = 0U;
    if (c->strict_kex) {
        c->tx_seqno = 0U;
    }

    if (!ssh_conn_recv_packet(c, &rlen, timeout_ms) || rlen != 1U || c->pkt_buf[0] != SSH_MSG_NEWKEYS) {
        goto done;
    }
    memcpy(c->rx_key, s2c_key, 64U);
    c->encrypted_rx = true;
    c->rx_enc_count = 0U;
    if (c->strict_kex) {
        c->rx_seqno = 0U;
    }
    if (server_pk_out != NULL) {
        memcpy(server_pk_out, host_pk, 32U);
    }
    ok = true;

done:
    ssh_zero_mem(eph_sk, sizeof(eph_sk));
    ssh_zero_mem(shared_k, sizeof(shared_k));
    ssh_zero_mem(c2s_key, sizeof(c2s_key));
    ssh_zero_mem(s2c_key, sizeof(s2c_key));
    free(ic_buf);
    free(is_buf);
    return ok;
}

bool ssh_build_pubkey_auth_sigdata(
    const uint8_t session_id[32],
    const char *user,
    const uint8_t pk[32],
    uint8_t *out,
    size_t out_cap,
    size_t *out_len
)
{
    uint8_t pubblob[SSH_ED25519_PUBBLOB_LEN];
    struct ssh_buf b;

    ssh_ed25519_encode_pubblob(pk, pubblob);
    ssh_wbuf_init(&b, out, out_cap);
    ssh_put_str(&b, session_id, 32U);
    ssh_put_u8(&b, SSH_MSG_USERAUTH_REQUEST);
    ssh_put_cstr(&b, user);
    ssh_put_cstr(&b, "ssh-connection");
    ssh_put_cstr(&b, "publickey");
    ssh_put_bool(&b, true);
    ssh_put_cstr(&b, "ssh-ed25519");
    ssh_put_str(&b, pubblob, sizeof(pubblob));
    if (b.err) {
        return false;
    }
    *out_len = b.len;
    return true;
}
