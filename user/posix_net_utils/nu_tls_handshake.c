#define _XOPEN_SOURCE 700

#include "user/posix_net_utils/nu_tls.h"

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>

static bool ext_seen_add(uint16_t *seen, size_t *count, size_t cap, uint16_t et, bool *dup_out)
{
    *dup_out = false;
    for (size_t i = 0U; i < *count; ++i) {
        if (seen[i] == et) {
            *dup_out = true;
            return false;
        }
    }
    if (*count >= cap) {
        return false;
    }
    seen[(*count)++] = et;
    return true;
}

static const uint8_t k_hrr_random[32] = {
    0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11,
    0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
    0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e,
    0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c
};

static const uint8_t k_downgrade_12[8] = {0x44, 0x4f, 0x57, 0x4e, 0x47, 0x52, 0x44, 0x01};
static const uint8_t k_downgrade_11[8] = {0x44, 0x4f, 0x57, 0x4e, 0x47, 0x52, 0x44, 0x00};

/* SHA-256("") */
static const uint8_t k_empty_sha256[32] = {
    0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14,
    0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
    0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c,
    0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55
};

/* ==================== Byte Buffer Helpers ==================== */

struct tls_wbuf {
    uint8_t *p;
    size_t len;
    size_t cap;
    bool err;
};

struct tls_rbuf {
    const uint8_t *p;
    size_t pos;
    size_t len;
};

static void tw_init(struct tls_wbuf *w, uint8_t *buf, size_t cap)
{
    w->p = buf;
    w->len = 0U;
    w->cap = cap;
    w->err = false;
}

static void tw_u8(struct tls_wbuf *w, uint8_t v)
{
    if (w->err || w->len >= w->cap) { w->err = true; return; }
    w->p[w->len++] = v;
}

static void tw_u16(struct tls_wbuf *w, uint16_t v)
{
    tw_u8(w, (uint8_t)(v >> 8));
    tw_u8(w, (uint8_t)(v & 0xffU));
}

static void tw_u24(struct tls_wbuf *w, uint32_t v)
{
    tw_u8(w, (uint8_t)((v >> 16) & 0xffU));
    tw_u8(w, (uint8_t)((v >> 8) & 0xffU));
    tw_u8(w, (uint8_t)(v & 0xffU));
}

static void tw_bytes(struct tls_wbuf *w, const uint8_t *src, size_t n)
{
    if (w->err || n > w->cap - w->len) { w->err = true; return; }
    if (n > 0U) {
        memcpy(w->p + w->len, src, n);
        w->len += n;
    }
}

static void tr_init(struct tls_rbuf *r, const uint8_t *p, size_t len)
{
    r->p = p;
    r->pos = 0U;
    r->len = len;
}

static bool tr_u8(struct tls_rbuf *r, uint8_t *out)
{
    if (r->len - r->pos < 1U) return false;
    *out = r->p[r->pos++];
    return true;
}

static bool tr_u16(struct tls_rbuf *r, uint16_t *out)
{
    if (r->len - r->pos < 2U) return false;
    *out = (uint16_t)(((uint16_t)r->p[r->pos] << 8) | r->p[r->pos + 1U]);
    r->pos += 2U;
    return true;
}

static bool tr_u24(struct tls_rbuf *r, uint32_t *out)
{
    if (r->len - r->pos < 3U) return false;
    *out = ((uint32_t)r->p[r->pos] << 16) | ((uint32_t)r->p[r->pos + 1U] << 8) | r->p[r->pos + 2U];
    r->pos += 3U;
    return true;
}

static bool tr_slice(struct tls_rbuf *r, size_t n, const uint8_t **ptr_out)
{
    if (n > r->len - r->pos) return false;
    *ptr_out = r->p + r->pos;
    r->pos += n;
    return true;
}

static bool is_ip_literal(const char *host)
{
    uint8_t tmp[16];

    return inet_pton(AF_INET, host, tmp) == 1 || inet_pton(AF_INET6, host, tmp) == 1;
}

static void transcript_snapshot(const struct ssh_sha256_ctx *t, uint8_t out[32])
{
    struct ssh_sha256_ctx copy = *t;

    ssh_sha256_final(&copy, out);
    ssh_zero_mem(&copy, sizeof(copy));
}

static void build_cert_verify_input(const uint8_t transcript_hash[32], uint8_t out[130])
{
    static const char k_ctx[] = "TLS 1.3, server CertificateVerify";

    memset(out, 0x20, 64U);
    memcpy(out + 64U, k_ctx, sizeof(k_ctx)); /* includes trailing '\0' -> 34 bytes */
    memcpy(out + 98U, transcript_hash, 32U);
}

/* ==================== Handshake Message Reassembly ==================== */

static bool hs_recv_msg(
    struct tls_conn *c,
    uint8_t *htype_out,
    uint8_t *out_buf,
    size_t out_cap,
    size_t *total_len_out,
    int timeout_ms
)
{
    for (;;) {
        size_t avail = c->hs_len - c->hs_off;

        if (avail >= 4U) {
            const uint8_t *hdr = c->hs_buf + c->hs_off;
            uint8_t ht = hdr[0];
            size_t blen = ((size_t)hdr[1] << 16) | ((size_t)hdr[2] << 8) | hdr[3];
            size_t need = 4U + blen;

            if (need > out_cap || need > TLS_MAX_PLAINTEXT) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                c->fatal_error = true;
                return false;
            }
            if (avail >= need) {
                memcpy(out_buf, hdr, need);
                c->hs_off += need;
                if (c->hs_off == c->hs_len) {
                    c->hs_off = 0U;
                    c->hs_len = 0U;
                }
                *htype_out = ht;
                *total_len_out = need;
                return true;
            }
        }
        /* Compact unread handshake bytes before reading next record */
        if (c->hs_off > 0U && c->hs_len > c->hs_off) {
            memmove(c->hs_buf, c->hs_buf + c->hs_off, c->hs_len - c->hs_off);
            c->hs_len -= c->hs_off;
            c->hs_off = 0U;
        } else if (c->hs_off == c->hs_len) {
            c->hs_off = 0U;
            c->hs_len = 0U;
        }
        uint8_t ctype = 0U;
        size_t rlen = 0U;

        if (!tls_record_recv(c, &ctype, &rlen, timeout_ms)) {
            return false;
        }
        if (ctype != TLS_REC_HANDSHAKE || rlen == 0U || rlen > TLS_MAX_PLAINTEXT - c->hs_len) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
            c->fatal_error = true;
            return false;
        }
        memcpy(c->hs_buf + c->hs_len, c->plain_buf, rlen);
        c->hs_len += rlen;
        ssh_zero_mem(c->plain_buf, rlen);
    }
}

static bool hs_send_msg(
    struct tls_conn *c,
    struct ssh_sha256_ctx *transcript,
    const uint8_t *msg,
    size_t msg_len,
    int timeout_ms
)
{
    if (transcript != NULL) {
        ssh_sha256_update(transcript, msg, msg_len);
    }
    size_t off = 0U;

    while (off < msg_len) {
        size_t chunk = msg_len - off;

        if (chunk > TLS_MAX_PLAINTEXT) chunk = TLS_MAX_PLAINTEXT;
        if (!tls_record_send(c, TLS_REC_HANDSHAKE, msg + off, chunk, timeout_ms)) {
            return false;
        }
        off += chunk;
    }
    return true;
}

/* ==================== Shared Key Schedule Workspace ==================== */

struct tls_hs_state {
    struct ssh_sha256_ctx transcript;
    uint8_t client_random[32];
    uint8_t server_random[32];
    uint8_t session_id[32];
    size_t session_id_len;
    uint8_t eph_sk[32];
    uint8_t eph_pk[32];
    uint8_t peer_pk[32];
    uint8_t shared[32];
    uint8_t early_sec[32];
    uint8_t hs_sec[32];
    uint8_t master_sec[32];
    uint8_t c_hs_sec[32];
    uint8_t s_hs_sec[32];
    uint8_t msg[TLS_MAX_PLAINTEXT];
    struct tls_x509_cert chain[TLS_MAX_CHAIN];
    size_t chain_len;
};

static bool derive_hs_secrets(struct tls_hs_state *s, const uint8_t ch_sh_hash[32])
{
    uint8_t zeros[32];
    uint8_t derived[32];

    memset(zeros, 0, sizeof(zeros));
    tls_hkdf_extract(zeros, 32U, zeros, 32U, s->early_sec);
    bool ok = tls_derive_secret(s->early_sec, "derived", k_empty_sha256, derived);

    if (ok) {
        tls_hkdf_extract(derived, 32U, s->shared, 32U, s->hs_sec);
        ok = tls_derive_secret(s->hs_sec, "c hs traffic", ch_sh_hash, s->c_hs_sec)
            && tls_derive_secret(s->hs_sec, "s hs traffic", ch_sh_hash, s->s_hs_sec);
    }
    ssh_zero_mem(derived, sizeof(derived));
    return ok;
}

static bool derive_app_secrets(struct tls_conn *c, struct tls_hs_state *s, const uint8_t ch_sf_hash[32])
{
    uint8_t zeros[32];
    uint8_t derived[32];

    memset(zeros, 0, sizeof(zeros));
    bool ok = tls_derive_secret(s->hs_sec, "derived", k_empty_sha256, derived);

    if (ok) {
        tls_hkdf_extract(derived, 32U, zeros, 32U, s->master_sec);
        ok = tls_derive_secret(s->master_sec, "c ap traffic", ch_sf_hash, c->c_ap_secret)
            && tls_derive_secret(s->master_sec, "s ap traffic", ch_sf_hash, c->s_ap_secret);
    }
    ssh_zero_mem(derived, sizeof(derived));
    return ok;
}

static bool compute_finished(const uint8_t base_secret[32], const uint8_t transcript_hash[32], uint8_t out[32])
{
    uint8_t fkey[32];

    if (!tls_hkdf_expand_label(base_secret, "finished", NULL, 0U, fkey, 32U)) {
        return false;
    }
    tls_hmac_sha256(fkey, 32U, transcript_hash, 32U, out);
    ssh_zero_mem(fkey, sizeof(fkey));
    return true;
}

static bool set_conn_keys(struct tls_conn *c, bool set_tx, const uint8_t secret[32])
{
    uint8_t *k = set_tx ? c->tx_key : c->rx_key;
    uint8_t *iv = set_tx ? c->tx_iv : c->rx_iv;

    if (!tls_derive_traffic_keys(secret, k, iv)) {
        return false;
    }
    if (set_tx) {
        c->tx_enc = true;
        c->tx_seq = 0U;
    } else {
        c->rx_enc = true;
        c->rx_seq = 0U;
    }
    return true;
}

/* ==================== Client Handshake (RFC 8446) ==================== */

static bool build_client_hello(
    struct tls_hs_state *s,
    const struct tls_client_cfg *cfg,
    size_t *len_out
)
{
    if (!ssh_random_bytes(s->client_random, 32U)
        || !ssh_random_bytes(s->session_id, 32U)
        || !ssh_random_bytes(s->eph_sk, 32U)
        || !ssh_x25519_base(s->eph_pk, s->eph_sk)) {
        return false;
    }
    s->session_id_len = 32U;

    struct tls_wbuf w;

    tw_init(&w, s->msg, sizeof(s->msg));
    tw_u8(&w, TLS_HS_CLIENT_HELLO);
    tw_u24(&w, 0U); /* placeholder */
    size_t body_start = w.len;

    tw_u16(&w, TLS_VERSION_1_2);
    tw_bytes(&w, s->client_random, 32U);
    tw_u8(&w, 32U);
    tw_bytes(&w, s->session_id, 32U);
    /* Cipher suites: TLS_CHACHA20_POLY1305_SHA256 only */
    tw_u16(&w, 2U);
    tw_u16(&w, TLS_CIPHER_CHACHA20_POLY1305_SHA256);
    /* Legacy compression: null only */
    tw_u8(&w, 1U);
    tw_u8(&w, 0U);

    size_t ext_len_pos = w.len;

    tw_u16(&w, 0U); /* extensions length placeholder */
    size_t ext_start = w.len;

    /* 1. SNI (DNS hostnames only per RFC 6066) */
    if (cfg->hostname != NULL && cfg->hostname[0] != '\0' && !is_ip_literal(cfg->hostname)) {
        size_t hlen = strlen(cfg->hostname);

        if (hlen > 253U) return false;
        tw_u16(&w, TLS_EXT_SERVER_NAME);
        tw_u16(&w, (uint16_t)(hlen + 5U));
        tw_u16(&w, (uint16_t)(hlen + 3U));
        tw_u8(&w, 0U); /* host_name */
        tw_u16(&w, (uint16_t)hlen);
        tw_bytes(&w, (const uint8_t *)cfg->hostname, hlen);
    }

    /* 2. supported_versions: TLS 1.3 only */
    tw_u16(&w, TLS_EXT_SUPPORTED_VERSIONS);
    tw_u16(&w, 3U);
    tw_u8(&w, 2U);
    tw_u16(&w, TLS_VERSION_1_3);

    /* 3. supported_groups: x25519 */
    tw_u16(&w, TLS_EXT_SUPPORTED_GROUPS);
    tw_u16(&w, 4U);
    tw_u16(&w, 2U);
    tw_u16(&w, TLS_GROUP_X25519);

    /* 4. signature_algorithms: ed25519 */
    tw_u16(&w, TLS_EXT_SIGNATURE_ALGORITHMS);
    tw_u16(&w, 4U);
    tw_u16(&w, 2U);
    tw_u16(&w, TLS_SIG_ED25519);

    /* 5. key_share: x25519 32-byte pubkey */
    tw_u16(&w, TLS_EXT_KEY_SHARE);
    tw_u16(&w, 38U);
    tw_u16(&w, 36U);
    tw_u16(&w, TLS_GROUP_X25519);
    tw_u16(&w, 32U);
    tw_bytes(&w, s->eph_pk, 32U);

    /* 6. ALPN (optional) */
    if (cfg->alpn != NULL && cfg->alpn[0] != '\0') {
        size_t alen = strlen(cfg->alpn);

        if (alen > 31U) return false;
        tw_u16(&w, TLS_EXT_ALPN);
        tw_u16(&w, (uint16_t)(alen + 3U));
        tw_u16(&w, (uint16_t)(alen + 1U));
        tw_u8(&w, (uint8_t)alen);
        tw_bytes(&w, (const uint8_t *)cfg->alpn, alen);
    }

    if (w.err) return false;
    size_t ext_len = w.len - ext_start;

    w.p[ext_len_pos] = (uint8_t)((ext_len >> 8) & 0xffU);
    w.p[ext_len_pos + 1U] = (uint8_t)(ext_len & 0xffU);
    size_t body_len = w.len - body_start;

    w.p[1] = (uint8_t)((body_len >> 16) & 0xffU);
    w.p[2] = (uint8_t)((body_len >> 8) & 0xffU);
    w.p[3] = (uint8_t)(body_len & 0xffU);
    *len_out = w.len;
    return true;
}

static bool parse_server_hello(struct tls_conn *c, struct tls_hs_state *s, size_t mlen)
{
    struct tls_rbuf r;
    uint16_t legacy_ver = 0U, cs = 0U, ext_tot = 0U;
    uint8_t sid_len = 0U, comp = 0U;
    const uint8_t *rnd = NULL, *sid = NULL;

    tr_init(&r, s->msg + 4U, mlen - 4U);
    if (!tr_u16(&r, &legacy_ver) || legacy_ver != TLS_VERSION_1_2
        || !tr_slice(&r, 32U, &rnd)
        || !tr_u8(&r, &sid_len) || sid_len != s->session_id_len
        || !tr_slice(&r, sid_len, &sid)
        || !tr_u16(&r, &cs)
        || !tr_u8(&r, &comp) || comp != 0U
        || !tr_u16(&r, &ext_tot)
        || r.len - r.pos != ext_tot) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
        return false;
    }
    if (memcmp(rnd, k_hrr_random, 32U) == 0) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_HANDSHAKE_FAILURE, 1000);
        return false;
    }
    if (memcmp(rnd + 24U, k_downgrade_12, 8U) == 0
        || memcmp(rnd + 24U, k_downgrade_11, 8U) == 0) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
        return false;
    }
    if (memcmp(sid, s->session_id, sid_len) != 0 || cs != TLS_CIPHER_CHACHA20_POLY1305_SHA256) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
        return false;
    }
    memcpy(s->server_random, rnd, 32U);

    bool got_ver = false, got_ks = false;

    while (r.pos < r.len) {
        uint16_t et = 0U, el = 0U;
        const uint8_t *ep = NULL;

        if (!tr_u16(&r, &et) || !tr_u16(&r, &el) || !tr_slice(&r, el, &ep)) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            return false;
        }
        struct tls_rbuf er;

        tr_init(&er, ep, el);
        if (et == TLS_EXT_SUPPORTED_VERSIONS) {
            uint16_t v = 0U;

            if (got_ver || !tr_u16(&er, &v) || er.pos != er.len || v != TLS_VERSION_1_3) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_PROTOCOL_VERSION, 1000);
                return false;
            }
            got_ver = true;
        } else if (et == TLS_EXT_KEY_SHARE) {
            uint16_t grp = 0U, klen = 0U;
            const uint8_t *kp = NULL;

            if (got_ks || !tr_u16(&er, &grp) || !tr_u16(&er, &klen)
                || grp != TLS_GROUP_X25519 || klen != 32U
                || !tr_slice(&er, 32U, &kp) || er.pos != er.len) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
                return false;
            }
            memcpy(s->peer_pk, kp, 32U);
            got_ks = true;
        } else {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNSUPPORTED_EXTENSION, 1000);
            return false;
        }
    }
    if (!got_ver || !got_ks) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_MISSING_EXTENSION, 1000);
        return false;
    }
    return true;
}

static bool parse_encrypted_extensions(
    struct tls_conn *c,
    const struct tls_client_cfg *cfg,
    const uint8_t *msg,
    size_t mlen
)
{
    struct tls_rbuf r;
    uint16_t ext_tot = 0U;
    uint16_t seen[16];
    size_t seen_n = 0U;
    bool sent_sni = cfg->hostname != NULL && cfg->hostname[0] != '\0' && !is_ip_literal(cfg->hostname);
    bool sent_alpn = cfg->alpn != NULL && cfg->alpn[0] != '\0';

    tr_init(&r, msg + 4U, mlen - 4U);
    if (!tr_u16(&r, &ext_tot) || r.len - r.pos != ext_tot) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
        return false;
    }
    while (r.pos < r.len) {
        uint16_t et = 0U, el = 0U;
        const uint8_t *ep = NULL;
        bool dup = false;

        if (!tr_u16(&r, &et) || !tr_u16(&r, &el) || !tr_slice(&r, el, &ep)) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            return false;
        }
        if (!ext_seen_add(seen, &seen_n, 16U, et, &dup)) {
            tls_send_alert(c, TLS_ALERT_FATAL, dup ? TLS_ALERT_ILLEGAL_PARAMETER : TLS_ALERT_DECODE_ERROR, 1000);
            return false;
        }
        if (et == TLS_EXT_SERVER_NAME) {
            if (!sent_sni) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNSUPPORTED_EXTENSION, 1000);
                return false;
            }
            if (el != 0U) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
        } else if (et == TLS_EXT_ALPN) {
            if (!sent_alpn) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNSUPPORTED_EXTENSION, 1000);
                return false;
            }
            struct tls_rbuf er;
            uint16_t list_len = 0U;
            uint8_t plen = 0U;
            const uint8_t *pp = NULL;

            tr_init(&er, ep, el);
            if (!tr_u16(&er, &list_len) || er.len - er.pos != list_len
                || !tr_u8(&er, &plen) || plen == 0U || plen >= sizeof(c->negotiated_alpn)
                || !tr_slice(&er, plen, &pp) || er.pos != er.len) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
            if (plen != strlen(cfg->alpn) || memcmp(pp, cfg->alpn, plen) != 0) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
                return false;
            }
            memcpy(c->negotiated_alpn, pp, plen);
            c->negotiated_alpn[plen] = '\0';
        } else if (et == TLS_EXT_SUPPORTED_GROUPS) {
            /* Permitted in EncryptedExtensions per RFC 8446 Section 4.2.7 */
            struct tls_rbuf er;
            uint16_t gl = 0U;

            tr_init(&er, ep, el);
            if (!tr_u16(&er, &gl) || gl == 0U || (gl % 2U) != 0U || er.len - er.pos != gl) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
        } else if (et == TLS_EXT_KEY_SHARE || et == TLS_EXT_SUPPORTED_VERSIONS
                   || et == TLS_EXT_SIGNATURE_ALGORITHMS) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
            return false;
        } else {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNSUPPORTED_EXTENSION, 1000);
            return false;
        }
    }
    return true;
}

static bool parse_certificate_msg(struct tls_conn *c, struct tls_hs_state *s, size_t mlen)
{
    struct tls_rbuf r;
    uint8_t ctx_len = 0U;
    uint32_t list_len = 0U;

    tr_init(&r, s->msg + 4U, mlen - 4U);
    if (!tr_u8(&r, &ctx_len) || ctx_len != 0U
        || !tr_u24(&r, &list_len) || r.len - r.pos != list_len || list_len == 0U) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
        return false;
    }
    s->chain_len = 0U;
    while (r.pos < r.len) {
        uint32_t clen = 0U;
        uint16_t ext_len = 0U;
        const uint8_t *cp = NULL;

        if (!tr_u24(&r, &clen) || clen == 0U || !tr_slice(&r, clen, &cp)
            || !tr_u16(&r, &ext_len)) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            return false;
        }
        /* ClientHello never requests certificate extensions (RFC 8446 Section 4.4.2). */
        if (ext_len != 0U) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNSUPPORTED_EXTENSION, 1000);
            return false;
        }
        if (s->chain_len >= TLS_MAX_CHAIN) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_BAD_CERTIFICATE, 1000);
            return false;
        }
        if (!tls_x509_parse(cp, clen, &s->chain[s->chain_len])) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNSUPPORTED_CERTIFICATE, 1000);
            return false;
        }
        ++s->chain_len;
    }
    return s->chain_len > 0U;
}

bool tls_handshake_client(
    struct tls_conn *c,
    const struct tls_client_cfg *cfg,
    int timeout_ms
)
{
    if (c == NULL || cfg == NULL || c->is_server) {
        return false;
    }
    struct tls_hs_state *s = (struct tls_hs_state *)calloc(1U, sizeof(*s));

    if (s == NULL) {
        return false;
    }
    bool ok = false;

    ssh_sha256_init(&s->transcript);

    /* 1. Build & send ClientHello */
    size_t ch_len = 0U;

    if (!build_client_hello(s, cfg, &ch_len)
        || !hs_send_msg(c, &s->transcript, s->msg, ch_len, timeout_ms)) {
        goto done;
    }

    /* 2. Receive ServerHello (plaintext) */
    uint8_t ht = 0U;
    size_t mlen = 0U;

    if (!hs_recv_msg(c, &ht, s->msg, sizeof(s->msg), &mlen, timeout_ms)) {
        goto done;
    }
    if (ht != TLS_HS_SERVER_HELLO) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    /* RFC 8446 Section 5.1: no buffered handshake bytes may span key change */
    if (c->hs_off != c->hs_len) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (!parse_server_hello(c, s, mlen)) {
        goto done;
    }
    ssh_sha256_update(&s->transcript, s->msg, mlen);

    /* 3. X25519 shared secret + handshake traffic keys */
    if (!ssh_x25519(s->shared, s->eph_sk, s->peer_pk)) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
        goto done;
    }
    uint8_t th[32];

    transcript_snapshot(&s->transcript, th);
    if (!derive_hs_secrets(s, th)
        || !set_conn_keys(c, false, s->s_hs_sec)
        || !set_conn_keys(c, true, s->c_hs_sec)) {
        goto done;
    }

    /* 4. EncryptedExtensions */
    if (!hs_recv_msg(c, &ht, s->msg, sizeof(s->msg), &mlen, timeout_ms)) {
        goto done;
    }
    if (ht != TLS_HS_ENCRYPTED_EXTENSIONS) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (!parse_encrypted_extensions(c, cfg, s->msg, mlen)) {
        goto done;
    }
    ssh_sha256_update(&s->transcript, s->msg, mlen);

    /* 5. Certificate */
    if (!hs_recv_msg(c, &ht, s->msg, sizeof(s->msg), &mlen, timeout_ms)) {
        goto done;
    }
    if (ht != TLS_HS_CERTIFICATE) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (!parse_certificate_msg(c, s, mlen)) {
        goto done;
    }
    ssh_sha256_update(&s->transcript, s->msg, mlen);

    /* 6. CertificateVerify (MUST verify Ed25519 signature over CH..Certificate) */
    uint8_t cv_hash[32];

    transcript_snapshot(&s->transcript, cv_hash);
    if (!hs_recv_msg(c, &ht, s->msg, sizeof(s->msg), &mlen, timeout_ms)) {
        goto done;
    }
    if (ht != TLS_HS_CERTIFICATE_VERIFY) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    {
        struct tls_rbuf r;
        uint16_t sig_alg = 0U, sig_len = 0U;
        const uint8_t *sigp = NULL;

        tr_init(&r, s->msg + 4U, mlen - 4U);
        if (!tr_u16(&r, &sig_alg) || sig_alg != TLS_SIG_ED25519
            || !tr_u16(&r, &sig_len) || sig_len != 64U
            || !tr_slice(&r, 64U, &sigp) || r.pos != r.len) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            goto done;
        }
        uint8_t cv_in[130];

        build_cert_verify_input(cv_hash, cv_in);
        if (!ssh_ed25519_verify(sigp, cv_in, sizeof(cv_in), s->chain[0].pubkey)) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECRYPT_ERROR, 1000);
            goto done;
        }
    }
    ssh_sha256_update(&s->transcript, s->msg, mlen);

    /* 7. X.509v3 chain + hostname/IP verification */
    if (!cfg->insecure_skip_verify) {
        uint8_t alert_code = TLS_ALERT_BAD_CERTIFICATE;

        if (!tls_x509_verify_chain(
                s->chain, s->chain_len, cfg->roots, cfg->nroots,
                cfg->hostname, cfg->now_unix, cfg->check_time, &alert_code)) {
            c->last_alert = alert_code;
            tls_send_alert(c, TLS_ALERT_FATAL, alert_code, 1000);
            goto done;
        }
    }

    /* 8. Server Finished */
    uint8_t sf_hash[32], exp_fin[32];

    transcript_snapshot(&s->transcript, sf_hash);
    if (!hs_recv_msg(c, &ht, s->msg, sizeof(s->msg), &mlen, timeout_ms)) {
        goto done;
    }
    if (ht != TLS_HS_FINISHED || mlen != 36U) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (c->hs_off != c->hs_len) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (!compute_finished(s->s_hs_sec, sf_hash, exp_fin)
        || !ssh_ct_eq(exp_fin, s->msg + 4U, 32U)) {
        ssh_zero_mem(exp_fin, sizeof(exp_fin));
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECRYPT_ERROR, 1000);
        goto done;
    }
    ssh_zero_mem(exp_fin, sizeof(exp_fin));
    ssh_sha256_update(&s->transcript, s->msg, mlen);

    /* 9. Derive application traffic secrets from Transcript(CH..SF) */
    uint8_t app_hash[32], cli_fin[32];

    transcript_snapshot(&s->transcript, app_hash);
    if (!derive_app_secrets(c, s, app_hash)
        || !compute_finished(s->c_hs_sec, app_hash, cli_fin)) {
        goto done;
    }

    /* 10. Optional RFC 8446 Appendix D.4 middlebox CCS + Client Finished (encrypted under c_hs_sec) */
    {
        uint8_t ccs = 0x01U;

        (void)tls_record_send(c, TLS_REC_CHANGE_CIPHER_SPEC, &ccs, 1U, timeout_ms);
    }
    {
        uint8_t fin_msg[36];

        fin_msg[0] = TLS_HS_FINISHED;
        fin_msg[1] = 0U;
        fin_msg[2] = 0U;
        fin_msg[3] = 32U;
        memcpy(fin_msg + 4U, cli_fin, 32U);
        ssh_zero_mem(cli_fin, sizeof(cli_fin));
        if (!hs_send_msg(c, &s->transcript, fin_msg, sizeof(fin_msg), timeout_ms)) {
            ssh_zero_mem(fin_msg, sizeof(fin_msg));
            goto done;
        }
        ssh_zero_mem(fin_msg, sizeof(fin_msg));
    }

    /* 11. Switch to application traffic keys */
    if (!set_conn_keys(c, true, c->c_ap_secret)
        || !set_conn_keys(c, false, c->s_ap_secret)) {
        goto done;
    }
    c->handshake_done = true;
    ok = true;

done:
    if (!ok) c->fatal_error = true;
    ssh_zero_mem(s, sizeof(*s));
    free(s);
    return ok;
}

/* ==================== Server Handshake (RFC 8446) ==================== */

static bool parse_client_hello(
    struct tls_conn *c,
    struct tls_hs_state *s,
    const struct tls_server_cfg *cfg,
    size_t mlen,
    bool *alpn_match_out
)
{
    struct tls_rbuf r;
    uint16_t legacy_ver = 0U, cs_len = 0U, ext_tot = 0U;
    uint8_t sid_len = 0U, comp_len = 0U;
    const uint8_t *rnd = NULL, *sid = NULL, *csp = NULL, *compp = NULL;

    *alpn_match_out = false;
    tr_init(&r, s->msg + 4U, mlen - 4U);
    if (!tr_u16(&r, &legacy_ver) || legacy_ver != TLS_VERSION_1_2
        || !tr_slice(&r, 32U, &rnd)
        || !tr_u8(&r, &sid_len) || sid_len > 32U || !tr_slice(&r, sid_len, &sid)
        || !tr_u16(&r, &cs_len) || cs_len == 0U || (cs_len % 2U) != 0U || !tr_slice(&r, cs_len, &csp)
        || !tr_u8(&r, &comp_len) || comp_len == 0U || !tr_slice(&r, comp_len, &compp)
        || !tr_u16(&r, &ext_tot) || r.len - r.pos != ext_tot) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
        return false;
    }
    memcpy(s->client_random, rnd, 32U);
    if (sid_len > 0U) memcpy(s->session_id, sid, sid_len);
    s->session_id_len = sid_len;

    bool has_cs = false;

    for (size_t i = 0U; i < cs_len; i += 2U) {
        uint16_t cs = (uint16_t)(((uint16_t)csp[i] << 8) | csp[i + 1U]);

        if (cs == TLS_CIPHER_CHACHA20_POLY1305_SHA256) {
            has_cs = true;
            break;
        }
    }
    /* RFC 8446 Section 4.1.2: legacy_compression_methods MUST be exact 1-byte {0x00} */
    if (comp_len != 1U || compp[0] != 0U) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
        return false;
    }
    if (!has_cs) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_HANDSHAKE_FAILURE, 1000);
        return false;
    }

    bool has_v13 = false, has_ed25519 = false, has_x25519_ks = false;
    uint16_t seen_ext[32];
    size_t seen_ext_n = 0U;

    while (r.pos < r.len) {
        uint16_t et = 0U, el = 0U;
        const uint8_t *ep = NULL;
        bool dup = false;

        if (!tr_u16(&r, &et) || !tr_u16(&r, &el) || !tr_slice(&r, el, &ep)) {
            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
            return false;
        }
        if (!ext_seen_add(seen_ext, &seen_ext_n, 32U, et, &dup)) {
            tls_send_alert(c, TLS_ALERT_FATAL, dup ? TLS_ALERT_ILLEGAL_PARAMETER : TLS_ALERT_DECODE_ERROR, 1000);
            return false;
        }
        struct tls_rbuf er;

        tr_init(&er, ep, el);
        if (et == TLS_EXT_SUPPORTED_VERSIONS) {
            uint8_t vl = 0U;

            if (!tr_u8(&er, &vl) || vl == 0U || (vl % 2U) != 0U || er.len - er.pos != vl) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
            while (er.pos < er.len) {
                uint16_t v = 0U;

                (void)tr_u16(&er, &v);
                if (v == TLS_VERSION_1_3) has_v13 = true;
            }
        } else if (et == TLS_EXT_SIGNATURE_ALGORITHMS) {
            uint16_t sl = 0U;

            if (!tr_u16(&er, &sl) || sl == 0U || (sl % 2U) != 0U || er.len - er.pos != sl) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
            while (er.pos < er.len) {
                uint16_t sa = 0U;

                (void)tr_u16(&er, &sa);
                if (sa == TLS_SIG_ED25519) has_ed25519 = true;
            }
        } else if (et == TLS_EXT_KEY_SHARE) {
            uint16_t kl = 0U;
            uint16_t seen_grp[16];
            size_t seen_grp_n = 0U;

            if (!tr_u16(&er, &kl) || er.len - er.pos != kl) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
            while (er.pos < er.len) {
                uint16_t grp = 0U, klen = 0U;
                const uint8_t *kp = NULL;
                bool gdup = false;

                if (!tr_u16(&er, &grp) || !tr_u16(&er, &klen) || !tr_slice(&er, klen, &kp)) {
                    tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                    return false;
                }
                if (!ext_seen_add(seen_grp, &seen_grp_n, 16U, grp, &gdup)) {
                    tls_send_alert(c, TLS_ALERT_FATAL, gdup ? TLS_ALERT_ILLEGAL_PARAMETER : TLS_ALERT_DECODE_ERROR, 1000);
                    return false;
                }
                if (grp == TLS_GROUP_X25519) {
                    if (klen != 32U) {
                        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
                        return false;
                    }
                    memcpy(s->peer_pk, kp, 32U);
                    has_x25519_ks = true;
                }
            }
        } else if (et == TLS_EXT_SERVER_NAME) {
            uint16_t nl = 0U;

            if (!tr_u16(&er, &nl) || nl == 0U || er.len - er.pos != nl) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
            while (er.pos < er.len) {
                uint8_t nt = 0U;
                uint16_t hlen = 0U;
                const uint8_t *hp = NULL;

                if (!tr_u8(&er, &nt) || !tr_u16(&er, &hlen) || hlen == 0U || !tr_slice(&er, hlen, &hp)) {
                    tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                    return false;
                }
                if (nt == 0U) {
                    if (hlen >= sizeof(c->peer_sni)) {
                        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                        return false;
                    }
                    for (size_t i = 0U; i < hlen; ++i) {
                        if (hp[i] == 0U) {
                            tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                            return false;
                        }
                    }
                    memcpy(c->peer_sni, hp, hlen);
                    c->peer_sni[hlen] = '\0';
                }
            }
        } else if (et == TLS_EXT_ALPN) {
            uint16_t al = 0U;
            size_t want_len = (cfg->alpn != NULL) ? strlen(cfg->alpn) : 0U;

            if (!tr_u16(&er, &al) || al == 0U || er.len - er.pos != al) {
                tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                return false;
            }
            while (er.pos < er.len) {
                uint8_t pl = 0U;
                const uint8_t *pp = NULL;

                if (!tr_u8(&er, &pl) || pl == 0U || !tr_slice(&er, pl, &pp)) {
                    tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECODE_ERROR, 1000);
                    return false;
                }
                if (want_len > 0U && !*alpn_match_out && pl == want_len && memcmp(pp, cfg->alpn, want_len) == 0) {
                    *alpn_match_out = true;
                    if (want_len < sizeof(c->negotiated_alpn)) {
                        memcpy(c->negotiated_alpn, cfg->alpn, want_len + 1U);
                    }
                }
            }
        }
    }

    if (!has_v13) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_PROTOCOL_VERSION, 1000);
        return false;
    }
    if (!has_ed25519 || !has_x25519_ks) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_HANDSHAKE_FAILURE, 1000);
        return false;
    }
    return true;
}

bool tls_handshake_server(
    struct tls_conn *c,
    const struct tls_server_cfg *cfg,
    int timeout_ms
)
{
    if (c == NULL || cfg == NULL || !c->is_server
        || cfg->chain == NULL || cfg->chain_len == 0U || cfg->chain_len > TLS_MAX_CHAIN
        || cfg->sk == NULL) {
        return false;
    }
    struct tls_hs_state *s = (struct tls_hs_state *)calloc(1U, sizeof(*s));

    if (s == NULL) {
        return false;
    }
    bool ok = false;

    ssh_sha256_init(&s->transcript);

    /* 1. Receive ClientHello */
    uint8_t ht = 0U;
    size_t mlen = 0U;
    bool alpn_match = false;

    if (!hs_recv_msg(c, &ht, s->msg, sizeof(s->msg), &mlen, timeout_ms)) {
        goto done;
    }
    if (ht != TLS_HS_CLIENT_HELLO) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (c->hs_off != c->hs_len) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (!parse_client_hello(c, s, cfg, mlen, &alpn_match)) {
        goto done;
    }
    ssh_sha256_update(&s->transcript, s->msg, mlen);

    /* 2. Generate ephemeral X25519 keypair + shared secret */
    if (!ssh_random_bytes(s->server_random, 32U)
        || !ssh_random_bytes(s->eph_sk, 32U)
        || !ssh_x25519_base(s->eph_pk, s->eph_sk)
        || !ssh_x25519(s->shared, s->eph_sk, s->peer_pk)) {
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_ILLEGAL_PARAMETER, 1000);
        goto done;
    }

    /* 3. Build & send ServerHello */
    {
        struct tls_wbuf w;

        tw_init(&w, s->msg, sizeof(s->msg));
        tw_u8(&w, TLS_HS_SERVER_HELLO);
        tw_u24(&w, 0U);
        size_t bs = w.len;

        tw_u16(&w, TLS_VERSION_1_2);
        tw_bytes(&w, s->server_random, 32U);
        tw_u8(&w, (uint8_t)s->session_id_len);
        if (s->session_id_len > 0U) {
            tw_bytes(&w, s->session_id, s->session_id_len);
        }
        tw_u16(&w, TLS_CIPHER_CHACHA20_POLY1305_SHA256);
        tw_u8(&w, 0U); /* legacy compression null */
        /* Extensions: supported_versions (6 B) + key_share (40 B) = 46 B */
        tw_u16(&w, 46U);
        tw_u16(&w, TLS_EXT_SUPPORTED_VERSIONS);
        tw_u16(&w, 2U);
        tw_u16(&w, TLS_VERSION_1_3);
        tw_u16(&w, TLS_EXT_KEY_SHARE);
        tw_u16(&w, 36U);
        tw_u16(&w, TLS_GROUP_X25519);
        tw_u16(&w, 32U);
        tw_bytes(&w, s->eph_pk, 32U);
        size_t bl = w.len - bs;

        w.p[1] = (uint8_t)((bl >> 16) & 0xffU);
        w.p[2] = (uint8_t)((bl >> 8) & 0xffU);
        w.p[3] = (uint8_t)(bl & 0xffU);
        if (w.err || !hs_send_msg(c, &s->transcript, w.p, w.len, timeout_ms)) {
            goto done;
        }
    }

    /* 4. RFC 8446 Appendix D.4 middlebox CCS if client sent legacy_session_id */
    if (s->session_id_len > 0U) {
        uint8_t ccs = 0x01U;

        if (!tls_record_send(c, TLS_REC_CHANGE_CIPHER_SPEC, &ccs, 1U, timeout_ms)) {
            goto done;
        }
    }

    /* 5. Derive handshake traffic keys */
    uint8_t th[32];

    transcript_snapshot(&s->transcript, th);
    if (!derive_hs_secrets(s, th)
        || !set_conn_keys(c, true, s->s_hs_sec)
        || !set_conn_keys(c, false, s->c_hs_sec)) {
        goto done;
    }

    /* 6. Send EncryptedExtensions */
    {
        struct tls_wbuf w;

        tw_init(&w, s->msg, sizeof(s->msg));
        tw_u8(&w, TLS_HS_ENCRYPTED_EXTENSIONS);
        tw_u24(&w, 0U);
        size_t bs = w.len;

        if (alpn_match) {
            size_t al = strlen(cfg->alpn);

            tw_u16(&w, (uint16_t)(al + 7U));
            tw_u16(&w, TLS_EXT_ALPN);
            tw_u16(&w, (uint16_t)(al + 3U));
            tw_u16(&w, (uint16_t)(al + 1U));
            tw_u8(&w, (uint8_t)al);
            tw_bytes(&w, (const uint8_t *)cfg->alpn, al);
        } else {
            tw_u16(&w, 0U);
        }
        size_t bl = w.len - bs;

        w.p[1] = (uint8_t)((bl >> 16) & 0xffU);
        w.p[2] = (uint8_t)((bl >> 8) & 0xffU);
        w.p[3] = (uint8_t)(bl & 0xffU);
        if (w.err || !hs_send_msg(c, &s->transcript, w.p, w.len, timeout_ms)) {
            goto done;
        }
    }

    /* 7. Send Certificate */
    {
        struct tls_wbuf w;

        tw_init(&w, s->msg, sizeof(s->msg));
        tw_u8(&w, TLS_HS_CERTIFICATE);
        tw_u24(&w, 0U);
        size_t bs = w.len;

        tw_u8(&w, 0U); /* certificate_request_context = empty */
        size_t list_pos = w.len;

        tw_u24(&w, 0U);
        size_t list_start = w.len;

        for (size_t i = 0U; i < cfg->chain_len; ++i) {
            tw_u24(&w, (uint32_t)cfg->chain[i].der_len);
            tw_bytes(&w, cfg->chain[i].der, cfg->chain[i].der_len);
            tw_u16(&w, 0U); /* per-cert extensions empty */
        }
        if (w.err) goto done;
        size_t ll = w.len - list_start;

        w.p[list_pos] = (uint8_t)((ll >> 16) & 0xffU);
        w.p[list_pos + 1U] = (uint8_t)((ll >> 8) & 0xffU);
        w.p[list_pos + 2U] = (uint8_t)(ll & 0xffU);
        size_t bl = w.len - bs;

        w.p[1] = (uint8_t)((bl >> 16) & 0xffU);
        w.p[2] = (uint8_t)((bl >> 8) & 0xffU);
        w.p[3] = (uint8_t)(bl & 0xffU);
        if (!hs_send_msg(c, &s->transcript, w.p, w.len, timeout_ms)) {
            goto done;
        }
    }

    /* 8. Send CertificateVerify (Ed25519) */
    {
        uint8_t cv_hash[32], cv_in[130], sig[64];

        transcript_snapshot(&s->transcript, cv_hash);
        build_cert_verify_input(cv_hash, cv_in);
        if (!ssh_ed25519_sign(sig, cv_in, sizeof(cv_in), cfg->sk)) {
            goto done;
        }
        uint8_t cv_msg[72];

        cv_msg[0] = TLS_HS_CERTIFICATE_VERIFY;
        cv_msg[1] = 0U;
        cv_msg[2] = 0U;
        cv_msg[3] = 68U;
        cv_msg[4] = (uint8_t)(TLS_SIG_ED25519 >> 8);
        cv_msg[5] = (uint8_t)(TLS_SIG_ED25519 & 0xffU);
        cv_msg[6] = 0U;
        cv_msg[7] = 64U;
        memcpy(cv_msg + 8U, sig, 64U);
        if (!hs_send_msg(c, &s->transcript, cv_msg, sizeof(cv_msg), timeout_ms)) {
            goto done;
        }
    }

    /* 9. Send Server Finished */
    {
        uint8_t sf_hash[32], srv_fin[32], fin_msg[36];

        transcript_snapshot(&s->transcript, sf_hash);
        if (!compute_finished(s->s_hs_sec, sf_hash, srv_fin)) {
            goto done;
        }
        fin_msg[0] = TLS_HS_FINISHED;
        fin_msg[1] = 0U;
        fin_msg[2] = 0U;
        fin_msg[3] = 32U;
        memcpy(fin_msg + 4U, srv_fin, 32U);
        ssh_zero_mem(srv_fin, sizeof(srv_fin));
        if (!hs_send_msg(c, &s->transcript, fin_msg, sizeof(fin_msg), timeout_ms)) {
            ssh_zero_mem(fin_msg, sizeof(fin_msg));
            goto done;
        }
        ssh_zero_mem(fin_msg, sizeof(fin_msg));
    }

    /* 10. Derive application traffic secrets from Transcript(CH..SF) */
    uint8_t app_hash[32], exp_cli_fin[32];

    transcript_snapshot(&s->transcript, app_hash);
    if (!derive_app_secrets(c, s, app_hash)
        || !compute_finished(s->c_hs_sec, app_hash, exp_cli_fin)) {
        goto done;
    }

    /* 11. Switch tx to s_ap_secret immediately per RFC 8446; receive & verify Client Finished under c_hs_sec */
    if (!set_conn_keys(c, true, c->s_ap_secret)) {
        ssh_zero_mem(exp_cli_fin, sizeof(exp_cli_fin));
        goto done;
    }
    if (!hs_recv_msg(c, &ht, s->msg, sizeof(s->msg), &mlen, timeout_ms)) {
        ssh_zero_mem(exp_cli_fin, sizeof(exp_cli_fin));
        goto done;
    }
    if (ht != TLS_HS_FINISHED || mlen != 36U) {
        ssh_zero_mem(exp_cli_fin, sizeof(exp_cli_fin));
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (c->hs_off != c->hs_len) {
        ssh_zero_mem(exp_cli_fin, sizeof(exp_cli_fin));
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_UNEXPECTED_MESSAGE, 1000);
        goto done;
    }
    if (!ssh_ct_eq(exp_cli_fin, s->msg + 4U, 32U)) {
        ssh_zero_mem(exp_cli_fin, sizeof(exp_cli_fin));
        tls_send_alert(c, TLS_ALERT_FATAL, TLS_ALERT_DECRYPT_ERROR, 1000);
        goto done;
    }
    ssh_zero_mem(exp_cli_fin, sizeof(exp_cli_fin));

    /* 12. Switch rx to c_ap_secret */
    if (!set_conn_keys(c, false, c->c_ap_secret)) {
        goto done;
    }
    c->handshake_done = true;
    ok = true;

done:
    if (!ok) c->fatal_error = true;
    ssh_zero_mem(s, sizeof(*s));
    free(s);
    return ok;
}
