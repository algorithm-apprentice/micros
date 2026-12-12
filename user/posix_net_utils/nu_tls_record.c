#define _XOPEN_SOURCE 700

#include "user/posix_net_utils/nu_tls.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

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
#ifdef MSG_NOSIGNAL
        ssize_t w = send(fd, buf + off, len - off, MSG_NOSIGNAL);
#else
        ssize_t w = send(fd, buf + off, len - off, 0);
#endif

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

static void tls_make_nonce(const uint8_t iv[12], uint64_t seq, uint8_t nonce_out[12])
{
    memcpy(nonce_out, iv, 12U);
    for (int i = 0; i < 8; ++i) {
        nonce_out[11 - i] ^= (uint8_t)((seq >> (i * 8)) & 0xffU);
    }
}

bool tls_conn_init(struct tls_conn *c, int fd, bool is_server)
{
    if (c == NULL) {
        return false;
    }
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    c->is_server = is_server;
    c->tx_buf = (uint8_t *)malloc(TLS_MAX_CIPHERTEXT + 64U);
    c->rx_buf = (uint8_t *)malloc(TLS_MAX_CIPHERTEXT + 64U);
    c->plain_buf = (uint8_t *)malloc(TLS_MAX_CIPHERTEXT);
    c->app_buf = (uint8_t *)malloc(TLS_MAX_PLAINTEXT);
    c->hs_buf = (uint8_t *)malloc(TLS_MAX_PLAINTEXT);
    if (c->tx_buf == NULL || c->rx_buf == NULL || c->plain_buf == NULL
        || c->app_buf == NULL || c->hs_buf == NULL) {
        tls_conn_cleanup(c);
        return false;
    }
    return true;
}

void tls_conn_cleanup(struct tls_conn *c)
{
    if (c == NULL) {
        return;
    }
    if (c->tx_buf != NULL) {
        ssh_zero_mem(c->tx_buf, TLS_MAX_CIPHERTEXT + 64U);
        free(c->tx_buf);
    }
    if (c->rx_buf != NULL) {
        ssh_zero_mem(c->rx_buf, TLS_MAX_CIPHERTEXT + 64U);
        free(c->rx_buf);
    }
    if (c->plain_buf != NULL) {
        ssh_zero_mem(c->plain_buf, TLS_MAX_CIPHERTEXT);
        free(c->plain_buf);
    }
    if (c->app_buf != NULL) {
        ssh_zero_mem(c->app_buf, TLS_MAX_PLAINTEXT);
        free(c->app_buf);
    }
    if (c->hs_buf != NULL) {
        ssh_zero_mem(c->hs_buf, TLS_MAX_PLAINTEXT);
        free(c->hs_buf);
    }
    ssh_zero_mem(c, sizeof(*c));
    c->fd = -1;
}

bool tls_record_send(
    struct tls_conn *c,
    uint8_t content_type,
    const uint8_t *data,
    size_t len,
    int timeout_ms
)
{
    if (c == NULL || c->fatal_error || len > TLS_MAX_PLAINTEXT || (len > 0U && data == NULL)) {
        return false;
    }
    if (!c->tx_enc || content_type == TLS_REC_CHANGE_CIPHER_SPEC) {
        uint8_t minor = (content_type == TLS_REC_HANDSHAKE && !c->is_server && c->tx_seq == 0U)
            ? 0x01U : 0x03U;

        c->tx_buf[0] = content_type;
        c->tx_buf[1] = 0x03U;
        c->tx_buf[2] = minor;
        c->tx_buf[3] = (uint8_t)((len >> 8) & 0xffU);
        c->tx_buf[4] = (uint8_t)(len & 0xffU);
        if (len > 0U) {
            memcpy(c->tx_buf + 5U, data, len);
        }
        bool ok = sock_send_all(c->fd, c->tx_buf, 5U + len, timeout_ms, c->stop_flag);

        ssh_zero_mem(c->tx_buf, 5U + len);
        if (!ok) {
            c->fatal_error = true;
            return false;
        }
        if (content_type != TLS_REC_CHANGE_CIPHER_SPEC) {
            ++c->tx_seq;
        }
        return true;
    }

    /* Fail closed before sequence number can ever approach wraparound */
    if (c->tx_seq >= (UINT64_C(1) << 32)) {
        c->fatal_error = true;
        return false;
    }
    size_t pt_len = len + 1U;
    size_t ct_len = pt_len + 16U;

    if (ct_len > TLS_MAX_CIPHERTEXT) {
        return false;
    }
    if (len > 0U) {
        memcpy(c->plain_buf, data, len);
    }
    c->plain_buf[len] = content_type;

    /* 5-byte TLSCiphertext header is AAD per RFC 8446 Section 5.2 */
    c->tx_buf[0] = TLS_REC_APPLICATION_DATA;
    c->tx_buf[1] = 0x03U;
    c->tx_buf[2] = 0x03U;
    c->tx_buf[3] = (uint8_t)((ct_len >> 8) & 0xffU);
    c->tx_buf[4] = (uint8_t)(ct_len & 0xffU);

    uint8_t nonce[12];

    tls_make_nonce(c->tx_iv, c->tx_seq, nonce);
    bool sealed = ssh_aead_chacha20_poly1305_seal(
        c->tx_key, nonce, c->tx_buf, 5U,
        c->plain_buf, pt_len,
        c->tx_buf + 5U, c->tx_buf + 5U + pt_len
    );

    ssh_zero_mem(nonce, sizeof(nonce));
    ssh_zero_mem(c->plain_buf, pt_len);
    if (!sealed) {
        c->fatal_error = true;
        return false;
    }
    /* Consume nonce immediately upon seal so a partial/failed send can never reuse (tx_key, nonce). */
    ++c->tx_seq;
    bool ok = sock_send_all(c->fd, c->tx_buf, 5U + ct_len, timeout_ms, c->stop_flag);

    if (!ok) {
        c->fatal_error = true;
        return false;
    }
    return true;
}

void tls_send_alert(struct tls_conn *c, uint8_t level, uint8_t desc, int timeout_ms)
{
    if (c == NULL || c->fd < 0 || c->fatal_error) {
        return;
    }
    uint8_t payload[2] = {level, desc};

    (void)tls_record_send(c, TLS_REC_ALERT, payload, 2U, timeout_ms);
    if (level == TLS_ALERT_FATAL) {
        c->fatal_error = true;
    }
}

bool tls_record_recv(
    struct tls_conn *c,
    uint8_t *content_type_out,
    size_t *len_out,
    int timeout_ms
)
{
    if (c == NULL || c->fatal_error || content_type_out == NULL || len_out == NULL) {
        return false;
    }
    for (;;) {
        /* Fail closed before sequence number can approach wraparound (prior to any socket I/O). */
        if (c->rx_enc && c->rx_seq >= (UINT64_C(1) << 32)) {
            c->fatal_error = true;
            return false;
        }
        uint8_t hdr[5];

        if (!sock_recv_all(c->fd, hdr, 5U, timeout_ms, c->stop_flag)) {
            c->fatal_error = true;
            return false;
        }
        uint8_t outer_type = hdr[0];
        uint16_t rec_len = (uint16_t)(((uint16_t)hdr[3] << 8) | hdr[4]);

        if (hdr[1] != 0x03U) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_PROTOCOL_VERSION, 1000);
            c->fatal_error = true;
            return false;
        }

        /* RFC 8446 Section 5: ignore a single middlebox CCS (0x01) during handshake after ServerHello/keys */
        if (outer_type == TLS_REC_CHANGE_CIPHER_SPEC) {
            uint8_t ccs = 0U;

            if (c->handshake_done || c->rx_saw_ccs || !c->rx_enc || c->hs_len != c->hs_off || rec_len != 1U
                || !sock_recv_all(c->fd, &ccs, 1U, timeout_ms, c->stop_flag)
                || ccs != 0x01U) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
                c->fatal_error = true;
                return false;
            }
            c->rx_saw_ccs = true;
            continue;
        }

        if (!c->rx_enc) {
            if (rec_len > TLS_MAX_PLAINTEXT) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_RECORD_OVERFLOW, 1000);
                c->fatal_error = true;
                return false;
            }
            if (outer_type == TLS_REC_APPLICATION_DATA) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
                c->fatal_error = true;
                return false;
            }
            if (rec_len > 0U && !sock_recv_all(c->fd, c->plain_buf, rec_len, timeout_ms, c->stop_flag)) {
                c->fatal_error = true;
                return false;
            }
            if (outer_type == TLS_REC_ALERT) {
                if (rec_len == 2U) {
                    c->last_alert = c->plain_buf[1];
                    if (c->plain_buf[1] == TLS_ALERT_CLOSE_NOTIFY) {
                        c->peer_closed = true;
                        *content_type_out = TLS_REC_ALERT;
                        *len_out = 2U;
                        return true;
                    }
                }
                c->fatal_error = true;
                return false;
            }
            *content_type_out = outer_type;
            *len_out = rec_len;
            return true;
        }

        /* Encrypted record path */
        /* Unencrypted peer alert during handshake (e.g. peer rejecting ClientHello/cert) */
        if (outer_type == TLS_REC_ALERT && !c->handshake_done && rec_len == 2U) {
            uint8_t al[2];

            if (sock_recv_all(c->fd, al, 2U, timeout_ms, c->stop_flag)) {
                c->last_alert = al[1];
            }
            c->fatal_error = true;
            return false;
        }
        if (outer_type != TLS_REC_APPLICATION_DATA) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
            c->fatal_error = true;
            return false;
        }
        if (rec_len > TLS_MAX_CIPHERTEXT) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_RECORD_OVERFLOW, 1000);
            c->fatal_error = true;
            return false;
        }
        if (rec_len < 17U) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            c->fatal_error = true;
            return false;
        }
        memcpy(c->rx_buf, hdr, 5U);
        if (!sock_recv_all(c->fd, c->rx_buf + 5U, rec_len, timeout_ms, c->stop_flag)) {
            c->fatal_error = true;
            return false;
        }

        size_t pt_len = (size_t)rec_len - 16U;
        uint8_t nonce[12];

        tls_make_nonce(c->rx_iv, c->rx_seq, nonce);
        bool opened = ssh_aead_chacha20_poly1305_open(
            c->rx_key, nonce, c->rx_buf, 5U,
            c->rx_buf + 5U, pt_len,
            c->rx_buf + 5U + pt_len,
            c->plain_buf
        );

        ssh_zero_mem(nonce, sizeof(nonce));
        if (!opened) {
            ssh_zero_mem(c->plain_buf, pt_len);
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_BAD_RECORD_MAC, 1000);
            c->fatal_error = true;
            return false;
        }
        ++c->rx_seq;

        /* Strip RFC 8446 Section 5.4 zero padding and extract inner ContentType */
        size_t idx = pt_len;

        while (idx > 0U && c->plain_buf[idx - 1U] == 0U) {
            --idx;
        }
        if (idx == 0U) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
            c->fatal_error = true;
            return false;
        }
        uint8_t inner_type = c->plain_buf[idx - 1U];
        size_t inner_len = idx - 1U;

        if (inner_len > TLS_MAX_PLAINTEXT) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_RECORD_OVERFLOW, 1000);
            c->fatal_error = true;
            return false;
        }
        if (inner_type == TLS_REC_ALERT) {
            if (inner_len != 2U) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                c->fatal_error = true;
                return false;
            }
            c->last_alert = c->plain_buf[1];
            if (c->plain_buf[1] == TLS_ALERT_CLOSE_NOTIFY) {
                c->peer_closed = true;
                *content_type_out = TLS_REC_ALERT;
                *len_out = 2U;
                return true;
            }
            c->fatal_error = true;
            return false;
        }
        *content_type_out = inner_type;
        *len_out = inner_len;
        return true;
    }
}

bool tls_apply_key_update(struct tls_conn *c, bool update_tx)
{
    uint8_t *secret = NULL;
    uint8_t *key = NULL;
    uint8_t *iv = NULL;
    uint64_t *seq = NULL;

    if (update_tx) {
        secret = c->is_server ? c->s_ap_secret : c->c_ap_secret;
        key = c->tx_key;
        iv = c->tx_iv;
        seq = &c->tx_seq;
    } else {
        secret = c->is_server ? c->c_ap_secret : c->s_ap_secret;
        key = c->rx_key;
        iv = c->rx_iv;
        seq = &c->rx_seq;
    }
    uint8_t next_sec[32];

    if (!tls_hkdf_expand_label(secret, "traffic upd", NULL, 0U, next_sec, 32U)) {
        return false;
    }
    memcpy(secret, next_sec, 32U);
    ssh_zero_mem(next_sec, sizeof(next_sec));
    if (!tls_derive_traffic_keys(secret, key, iv)) {
        return false;
    }
    *seq = 0U;
    return true;
}

static bool handle_post_handshake(struct tls_conn *c, const uint8_t *buf, size_t len, int timeout_ms)
{
    size_t off = 0U;

    while (off < len) {
        if (len - off < 4U) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            c->fatal_error = true;
            return false;
        }
        uint8_t ht = buf[off];
        size_t hlen = ((size_t)buf[off + 1U] << 16) | ((size_t)buf[off + 2U] << 8) | buf[off + 3U];

        off += 4U;
        if (hlen > len - off) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            c->fatal_error = true;
            return false;
        }
        if (ht == TLS_HS_NEW_SESSION_TICKET) {
            /* Only valid from server -> client */
            if (c->is_server) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
                c->fatal_error = true;
                return false;
            }
        } else if (ht == TLS_HS_KEY_UPDATE) {
            if (hlen != 1U) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                c->fatal_error = true;
                return false;
            }
            /* RFC 8446 Section 5.1: KeyUpdate must end at record boundary (no coalesced trailing messages). */
            if (off + hlen != len) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
                c->fatal_error = true;
                return false;
            }
            uint8_t req = buf[off];

            if (req != 0U && req != 1U) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
                c->fatal_error = true;
                return false;
            }
            if (!tls_apply_key_update(c, false)) {
                c->fatal_error = true;
                return false;
            }
            if (req == 1U) {
                uint8_t ku[5] = {TLS_HS_KEY_UPDATE, 0x00U, 0x00U, 0x01U, 0x00U};

                if (!tls_record_send(c, TLS_REC_HANDSHAKE, ku, sizeof(ku), timeout_ms)
                    || !tls_apply_key_update(c, true)) {
                    c->fatal_error = true;
                    return false;
                }
            }
        } else {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
            c->fatal_error = true;
            return false;
        }
        off += hlen;
    }
    return true;
}

bool tls_has_pending_rx(const struct tls_conn *c)
{
    return c != NULL && c->app_off < c->app_len;
}

ssize_t tls_read(struct tls_conn *c, void *buf, size_t cap, int timeout_ms)
{
    if (c == NULL || !c->handshake_done || c->fatal_error || (cap > 0U && buf == NULL)) {
        return -1;
    }
    if (cap == 0U) {
        return 0;
    }
    if (c->app_off < c->app_len) {
        size_t avail = c->app_len - c->app_off;
        size_t take = avail < cap ? avail : cap;

        memcpy(buf, c->app_buf + c->app_off, take);
        c->app_off += take;
        if (c->app_off == c->app_len) {
            c->app_off = 0U;
            c->app_len = 0U;
        }
        return (ssize_t)take;
    }
    if (c->peer_closed) {
        return 0;
    }
    int non_app_recs = 0;

    for (;;) {
        uint8_t ctype = 0U;
        size_t rlen = 0U;

        if (!tls_record_recv(c, &ctype, &rlen, timeout_ms)) {
            return -1;
        }
        if (ctype == TLS_REC_ALERT && c->peer_closed) {
            return 0;
        }
        if (ctype == TLS_REC_HANDSHAKE) {
            /* RFC 8446 Section 5.1: zero-length handshake records are forbidden. */
            if (rlen == 0U || ++non_app_recs > 16) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
                c->fatal_error = true;
                return -1;
            }
            /* Copy out of plain_buf before handle_post_handshake might send KeyUpdate */
            uint8_t *tmp = (uint8_t *)malloc(rlen);

            if (tmp == NULL) {
                ssh_zero_mem(c->plain_buf, rlen);
                c->fatal_error = true;
                return -1;
            }
            memcpy(tmp, c->plain_buf, rlen);
            ssh_zero_mem(c->plain_buf, rlen);
            bool ok = handle_post_handshake(c, tmp, rlen, timeout_ms);

            ssh_zero_mem(tmp, rlen);
            free(tmp);
            if (!ok) return -1;
            continue;
        }
        if (ctype != TLS_REC_APPLICATION_DATA) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
            c->fatal_error = true;
            return -1;
        }
        if (rlen == 0U) {
            if (++non_app_recs > 16) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
                c->fatal_error = true;
                return -1;
            }
            continue;
        }
        size_t take = rlen < cap ? rlen : cap;

        memcpy(buf, c->plain_buf, take);
        if (rlen > take) {
            memcpy(c->app_buf, c->plain_buf + take, rlen - take);
            c->app_off = 0U;
            c->app_len = rlen - take;
        }
        ssh_zero_mem(c->plain_buf, rlen);
        return (ssize_t)take;
    }
}

ssize_t tls_write(struct tls_conn *c, const void *buf, size_t len, int timeout_ms)
{
    if (c == NULL || !c->handshake_done || c->fatal_error || c->local_closed
        || (len > 0U && buf == NULL)) {
        return -1;
    }
    if (len == 0U) {
        return 0;
    }
    size_t chunk = len > TLS_MAX_PLAINTEXT ? TLS_MAX_PLAINTEXT : len;

    if (!tls_record_send(c, TLS_REC_APPLICATION_DATA, (const uint8_t *)buf, chunk, timeout_ms)) {
        return -1;
    }
    return (ssize_t)chunk;
}

bool tls_write_all(struct tls_conn *c, const void *buf, size_t len, int timeout_ms)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t w = tls_write(c, p + off, len - off, timeout_ms);

        if (w <= 0) {
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

bool tls_shutdown(struct tls_conn *c, int timeout_ms)
{
    if (c == NULL || !c->handshake_done || c->fatal_error) {
        return false;
    }
    if (!c->local_closed) {
        c->local_closed = true;
        uint8_t al[2] = {TLS_ALERT_WARNING, TLS_ALERT_CLOSE_NOTIFY};

        return tls_record_send(c, TLS_REC_ALERT, al, 2U, timeout_ms);
    }
    return true;
}
