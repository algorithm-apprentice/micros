#define _XOPEN_SOURCE 700

#include "user/posix_net_utils/nu_tls.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ==================== Strict ASN.1 DER Reader ==================== */

struct der_slice {
    const uint8_t *p;
    size_t len;
};

static bool der_read_tlv(struct der_slice *in, uint8_t *tag_out, struct der_slice *val_out, struct der_slice *raw_out)
{
    if (in->len < 2U) {
        return false;
    }
    const uint8_t *start = in->p;
    uint8_t tag = in->p[0];

    /* Reject high-tag-number multi-byte tags (unused in X.509v3 Ed25519 profile) */
    if ((tag & 0x1fU) == 0x1fU) {
        return false;
    }
    size_t off = 1U;
    uint8_t lb = in->p[off++];
    size_t vlen = 0U;

    if ((lb & 0x80U) == 0U) {
        vlen = lb;
    } else {
        size_t nbytes = lb & 0x7fU;

        /* Reject indefinite length (0x80) and > 4-byte length */
        if (nbytes == 0U || nbytes > 4U || off + nbytes > in->len) {
            return false;
        }
        /* DER minimal length: first length octet cannot be 0 */
        if (in->p[off] == 0U) {
            return false;
        }
        for (size_t i = 0U; i < nbytes; ++i) {
            vlen = (vlen << 8) | in->p[off++];
        }
        /* DER minimal length: long form forbidden for length < 128 */
        if (vlen < 128U) {
            return false;
        }
    }
    if (vlen > in->len - off) {
        return false;
    }
    if (tag_out != NULL) *tag_out = tag;
    if (val_out != NULL) {
        val_out->p = in->p + off;
        val_out->len = vlen;
    }
    if (raw_out != NULL) {
        raw_out->p = start;
        raw_out->len = off + vlen;
    }
    in->p += off + vlen;
    in->len -= off + vlen;
    return true;
}

static bool der_expect_tlv(struct der_slice *in, uint8_t want_tag, struct der_slice *val_out, struct der_slice *raw_out)
{
    uint8_t tag = 0U;

    if (!der_read_tlv(in, &tag, val_out, raw_out) || tag != want_tag) {
        return false;
    }
    return true;
}

static bool der_validate_integer(const struct der_slice *v)
{
    if (v->len == 0U) {
        return false;
    }
    if (v->len > 1U) {
        if (v->p[0] == 0x00U && (v->p[1] & 0x80U) == 0U) return false;
        if (v->p[0] == 0xffU && (v->p[1] & 0x80U) != 0U) return false;
    }
    return true;
}

static bool der_read_uint32(struct der_slice *in, uint32_t *out)
{
    struct der_slice v;

    if (!der_expect_tlv(in, 0x02U, &v, NULL) || !der_validate_integer(&v)) {
        return false;
    }
    /* Non-negative only */
    if ((v.p[0] & 0x80U) != 0U) {
        return false;
    }
    size_t i = 0U;

    if (v.len > 1U && v.p[0] == 0x00U) {
        i = 1U;
    }
    if (v.len - i > 4U) {
        return false;
    }
    uint32_t acc = 0U;

    for (; i < v.len; ++i) {
        acc = (acc << 8) | v.p[i];
    }
    *out = acc;
    return true;
}

static bool der_slice_eq(const struct der_slice *a, const uint8_t *b, size_t blen)
{
    return a->len == blen && memcmp(a->p, b, blen) == 0;
}

/* Ed25519 OID 1.3.101.112 -> 2b 65 70 */
static const uint8_t k_oid_ed25519[3] = {0x2bU, 0x65U, 0x70U};
/* CN OID 2.5.4.3 -> 55 04 03 */
static const uint8_t k_oid_cn[3] = {0x55U, 0x04U, 0x03U};
/* Standard X.509v3 extension OIDs */
static const uint8_t k_oid_ext_ski[3] = {0x55U, 0x1dU, 0x0eU}; /* 2.5.29.14 */
static const uint8_t k_oid_ext_ku[3] = {0x55U, 0x1dU, 0x0fU};  /* 2.5.29.15 */
static const uint8_t k_oid_ext_san[3] = {0x55U, 0x1dU, 0x11U}; /* 2.5.29.17 */
static const uint8_t k_oid_ext_bc[3] = {0x55U, 0x1dU, 0x13U};  /* 2.5.29.19 */
static const uint8_t k_oid_ext_aki[3] = {0x55U, 0x1dU, 0x23U}; /* 2.5.29.35 */
static const uint8_t k_oid_ext_eku[3] = {0x55U, 0x1dU, 0x25U}; /* 2.5.29.37 */
/* EKU serverAuth 1.3.6.1.5.5.7.3.1 and anyExtendedKeyUsage 2.5.29.37.0 */
static const uint8_t k_oid_eku_server[8] = {0x2bU, 0x06U, 0x01U, 0x05U, 0x05U, 0x07U, 0x03U, 0x01U};
static const uint8_t k_oid_eku_any[4] = {0x55U, 0x1dU, 0x25U, 0x00U};

static bool der_parse_ed25519_algid(struct der_slice *in)
{
    struct der_slice seq, oid;

    if (!der_expect_tlv(in, 0x30U, &seq, NULL)) {
        return false;
    }
    if (!der_expect_tlv(&seq, 0x06U, &oid, NULL)) {
        return false;
    }
    /* RFC 8410 Section 3: Ed25519 AlgorithmIdentifier MUST omit parameters */
    if (!der_slice_eq(&oid, k_oid_ed25519, sizeof(k_oid_ed25519)) || seq.len != 0U) {
        return false;
    }
    return true;
}

/* ==================== Civil Date <-> Unix Timestamp ==================== */

static bool is_leap_year(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int days_in_month(int y, int m)
{
    static const int k_mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap_year(y)) return 29;
    return k_mdays[m - 1];
}

/* Howard Hinnant's exact civil-from/to-days algorithm */
static int64_t civil_to_unix(int y, int m, int d, int hh, int mm, int ss)
{
    int64_t yr = (int64_t)y - (m <= 2 ? 1 : 0);
    int64_t era = (yr >= 0 ? yr : yr - 399) / 400;
    int64_t yoe = yr - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;

    return days * 86400 + (int64_t)hh * 3600 + (int64_t)mm * 60 + (int64_t)ss;
}

static void unix_to_civil(int64_t ts, int *y_out, int *m_out, int *d_out, int *hh_out, int *mm_out, int *ss_out)
{
    int64_t days = ts / 86400;
    int64_t rem = ts % 86400;

    if (rem < 0) {
        rem += 86400;
        --days;
    }
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp + (mp < 10 ? 3 : -9);

    y += (m <= 2 ? 1 : 0);
    *y_out = (int)y;
    *m_out = (int)m;
    *d_out = (int)d;
    *hh_out = (int)(rem / 3600);
    *mm_out = (int)((rem % 3600) / 60);
    *ss_out = (int)(rem % 60);
}

static bool parse_2digits(const uint8_t *p, int *out)
{
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') {
        return false;
    }
    *out = (int)(p[0] - '0') * 10 + (int)(p[1] - '0');
    return true;
}

static bool der_parse_time(struct der_slice *in, int64_t *unix_out)
{
    uint8_t tag = 0U;
    struct der_slice v;

    if (!der_read_tlv(in, &tag, &v, NULL)) {
        return false;
    }
    int year = 0, mon = 0, day = 0, hh = 0, mm = 0, ss = 0;

    if (tag == 0x17U) { /* UTCTime: YYMMDDHHMMSSZ */
        int yy = 0;

        if (v.len != 13U || v.p[12] != 'Z'
            || !parse_2digits(v.p, &yy)
            || !parse_2digits(v.p + 2U, &mon)
            || !parse_2digits(v.p + 4U, &day)
            || !parse_2digits(v.p + 6U, &hh)
            || !parse_2digits(v.p + 8U, &mm)
            || !parse_2digits(v.p + 10U, &ss)) {
            return false;
        }
        year = (yy >= 50) ? (1900 + yy) : (2000 + yy);
    } else if (tag == 0x18U) { /* GeneralizedTime: YYYYMMDDHHMMSSZ */
        int cc = 0, yy = 0;

        if (v.len != 15U || v.p[14] != 'Z'
            || !parse_2digits(v.p, &cc)
            || !parse_2digits(v.p + 2U, &yy)
            || !parse_2digits(v.p + 4U, &mon)
            || !parse_2digits(v.p + 6U, &day)
            || !parse_2digits(v.p + 8U, &hh)
            || !parse_2digits(v.p + 10U, &mm)
            || !parse_2digits(v.p + 12U, &ss)) {
            return false;
        }
        year = cc * 100 + yy;
    } else {
        return false;
    }
    if (mon < 1 || mon > 12 || day < 1 || day > days_in_month(year, mon)
        || hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59) {
        return false;
    }
    *unix_out = civil_to_unix(year, mon, day, hh, mm, ss);
    return true;
}

static bool der_parse_name_cn(struct der_slice seq, char *cn_out, size_t cn_cap)
{
    cn_out[0] = '\0';
    while (seq.len > 0U) {
        struct der_slice rdn;

        if (!der_expect_tlv(&seq, 0x31U, &rdn, NULL) || rdn.len == 0U) {
            return false;
        }
        while (rdn.len > 0U) {
            struct der_slice atv, oid, val;
            uint8_t vtag = 0U;

            if (!der_expect_tlv(&rdn, 0x30U, &atv, NULL)
                || !der_expect_tlv(&atv, 0x06U, &oid, NULL)
                || !der_read_tlv(&atv, &vtag, &val, NULL)
                || atv.len != 0U) {
                return false;
            }
            if (der_slice_eq(&oid, k_oid_cn, sizeof(k_oid_cn))) {
                /* Accept UTF8String (0x0c), PrintableString (0x13), IA5String (0x16), Teletex (0x14) */
                if (vtag != 0x0cU && vtag != 0x13U && vtag != 0x16U && vtag != 0x14U) {
                    return false;
                }
                if (val.len >= cn_cap) {
                    return false;
                }
                for (size_t i = 0U; i < val.len; ++i) {
                    if (val.p[i] == 0U) return false;
                }
                if (val.len > 0U) {
                    memcpy(cn_out, val.p, val.len);
                }
                cn_out[val.len] = '\0';
            }
        }
    }
    return true;
}

static bool der_parse_extensions(struct der_slice exts, struct tls_x509_cert *out)
{
    bool seen_bc = false, seen_ku = false, seen_san = false;
    bool seen_ski = false, seen_aki = false, seen_eku = false;

    while (exts.len > 0U) {
        struct der_slice ext, oid, val_oct;
        uint8_t tag = 0U;
        bool critical = false;

        if (!der_expect_tlv(&exts, 0x30U, &ext, NULL)) {
            return false;
        }
        if (!der_expect_tlv(&ext, 0x06U, &oid, NULL)) {
            return false;
        }
        if (!der_read_tlv(&ext, &tag, &val_oct, NULL)) {
            return false;
        }
        if (tag == 0x01U) {
            /* DER strict boolean */
            if (val_oct.len != 1U || (val_oct.p[0] != 0x00U && val_oct.p[0] != 0xffU)) {
                return false;
            }
            critical = (val_oct.p[0] == 0xffU);
            if (!der_expect_tlv(&ext, 0x04U, &val_oct, NULL)) {
                return false;
            }
        } else if (tag != 0x04U) {
            return false;
        }
        if (ext.len != 0U) {
            return false;
        }

        if (der_slice_eq(&oid, k_oid_ext_bc, sizeof(k_oid_ext_bc))) {
            if (seen_bc) return false;
            seen_bc = true;
            struct der_slice bc_seq;

            if (!der_expect_tlv(&val_oct, 0x30U, &bc_seq, NULL) || val_oct.len != 0U) {
                return false;
            }
            out->has_basic_constraints = true;
            out->is_ca = false;
            out->has_pathlen = false;
            if (bc_seq.len > 0U && bc_seq.p[0] == 0x01U) {
                struct der_slice bv;

                if (!der_expect_tlv(&bc_seq, 0x01U, &bv, NULL)
                    || bv.len != 1U || (bv.p[0] != 0x00U && bv.p[0] != 0xffU)) {
                    return false;
                }
                out->is_ca = (bv.p[0] == 0xffU);
            }
            if (bc_seq.len > 0U) {
                uint32_t pl = 0U;

                if (!der_read_uint32(&bc_seq, &pl) || bc_seq.len != 0U) {
                    return false;
                }
                out->has_pathlen = true;
                out->pathlen = pl;
            }
        } else if (der_slice_eq(&oid, k_oid_ext_ku, sizeof(k_oid_ext_ku))) {
            if (seen_ku) return false;
            seen_ku = true;
            struct der_slice bs;

            if (!der_expect_tlv(&val_oct, 0x03U, &bs, NULL) || val_oct.len != 0U
                || bs.len < 2U || bs.p[0] > 7U) {
                return false;
            }
            uint8_t unused = bs.p[0];
            uint8_t last = bs.p[bs.len - 1U];

            if (unused > 0U && (last & ((1U << unused) - 1U)) != 0U) {
                return false;
            }
            uint32_t mask = 0U;
            size_t total_bits = (bs.len - 1U) * 8U - (size_t)unused;

            for (size_t b = 0U; b < total_bits && b < 16U; ++b) {
                uint8_t byte = bs.p[1U + (b / 8U)];

                if ((byte & (0x80U >> (b % 8U))) != 0U) {
                    mask |= (1U << b);
                }
            }
            out->has_key_usage = true;
            out->key_usage = mask;
        } else if (der_slice_eq(&oid, k_oid_ext_san, sizeof(k_oid_ext_san))) {
            if (seen_san) return false;
            seen_san = true;
            struct der_slice san_seq;

            if (!der_expect_tlv(&val_oct, 0x30U, &san_seq, NULL) || val_oct.len != 0U || san_seq.len == 0U) {
                return false;
            }
            out->has_san_ext = true;
            while (san_seq.len > 0U) {
                uint8_t gn_tag = 0U;
                struct der_slice gn_val;

                if (!der_read_tlv(&san_seq, &gn_tag, &gn_val, NULL)) {
                    return false;
                }
                if (gn_tag == 0x82U) { /* dNSName [2] IMPLICIT IA5String */
                    if (gn_val.len == 0U || gn_val.len >= TLS_MAX_SAN_STR) {
                        return false;
                    }
                    for (size_t i = 0U; i < gn_val.len; ++i) {
                        if (gn_val.p[i] < 0x21U || gn_val.p[i] > 0x7eU) {
                            return false;
                        }
                    }
                    if (out->san_count < TLS_MAX_SANS) {
                        struct tls_san_entry *e = &out->sans[out->san_count++];

                        memset(e, 0, sizeof(*e));
                        e->kind = TLS_SAN_DNS;
                        memcpy(e->dns, gn_val.p, gn_val.len);
                        e->dns[gn_val.len] = '\0';
                    }
                } else if (gn_tag == 0x87U) { /* iPAddress [7] IMPLICIT OCTET STRING */
                    if (gn_val.len != 4U && gn_val.len != 16U) {
                        return false;
                    }
                    if (out->san_count < TLS_MAX_SANS) {
                        struct tls_san_entry *e = &out->sans[out->san_count++];

                        memset(e, 0, sizeof(*e));
                        e->kind = (gn_val.len == 4U) ? TLS_SAN_IP4 : TLS_SAN_IP6;
                        memcpy(e->ip, gn_val.p, gn_val.len);
                    }
                }
            }
        } else if (der_slice_eq(&oid, k_oid_ext_ski, sizeof(k_oid_ext_ski))) {
            if (seen_ski) return false;
            seen_ski = true;
            struct der_slice v;

            if (!der_expect_tlv(&val_oct, 0x04U, &v, NULL) || val_oct.len != 0U) {
                return false;
            }
        } else if (der_slice_eq(&oid, k_oid_ext_aki, sizeof(k_oid_ext_aki))) {
            if (seen_aki) return false;
            seen_aki = true;
            struct der_slice v;

            if (!der_expect_tlv(&val_oct, 0x30U, &v, NULL) || val_oct.len != 0U) {
                return false;
            }
        } else if (der_slice_eq(&oid, k_oid_ext_eku, sizeof(k_oid_ext_eku))) {
            if (seen_eku) return false;
            seen_eku = true;
            struct der_slice eku_seq;

            if (!der_expect_tlv(&val_oct, 0x30U, &eku_seq, NULL) || val_oct.len != 0U || eku_seq.len == 0U) {
                return false;
            }
            out->has_eku = true;
            out->eku_server_auth = false;
            while (eku_seq.len > 0U) {
                struct der_slice eoid;

                if (!der_expect_tlv(&eku_seq, 0x06U, &eoid, NULL)) {
                    return false;
                }
                if (der_slice_eq(&eoid, k_oid_eku_server, sizeof(k_oid_eku_server))
                    || der_slice_eq(&eoid, k_oid_eku_any, sizeof(k_oid_eku_any))) {
                    out->eku_server_auth = true;
                }
            }
        } else if (critical) {
            /* RFC 5280 Section 4.2: MUST reject unrecognized critical extensions */
            return false;
        }
    }
    return true;
}

bool tls_x509_parse(const uint8_t *der, size_t der_len, struct tls_x509_cert *out)
{
    if (der == NULL || der_len == 0U || der_len > TLS_MAX_CERT_DER || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    memcpy(out->der, der, der_len);
    out->der_len = der_len;

    struct der_slice top = {.p = out->der, .len = out->der_len};
    struct der_slice cert_seq, tbs_val, tbs_raw, sig_bs;

    if (!der_expect_tlv(&top, 0x30U, &cert_seq, NULL) || top.len != 0U) {
        return false;
    }
    if (!der_expect_tlv(&cert_seq, 0x30U, &tbs_val, &tbs_raw)) {
        return false;
    }
    out->tbs_off = (size_t)(tbs_raw.p - out->der);
    out->tbs_len = tbs_raw.len;

    /* Outer signatureAlgorithm must be Ed25519 */
    if (!der_parse_ed25519_algid(&cert_seq)) {
        return false;
    }
    if (!der_expect_tlv(&cert_seq, 0x03U, &sig_bs, NULL) || cert_seq.len != 0U) {
        return false;
    }
    if (sig_bs.len != 65U || sig_bs.p[0] != 0x00U) {
        return false;
    }
    memcpy(out->sig, sig_bs.p + 1U, 64U);

    /* Parse TBSCertificate */
    out->version = 0U;
    if (tbs_val.len > 0U && tbs_val.p[0] == 0xa0U) {
        struct der_slice ver_wrap;
        uint32_t ver = 0U;

        if (!der_expect_tlv(&tbs_val, 0xa0U, &ver_wrap, NULL)
            || !der_read_uint32(&ver_wrap, &ver) || ver_wrap.len != 0U
            || ver == 0U || ver > 2U) {
            return false;
        }
        out->version = (uint8_t)ver;
    }

    /* serialNumber */
    struct der_slice serial;

    if (!der_expect_tlv(&tbs_val, 0x02U, &serial, NULL)
        || !der_validate_integer(&serial) || serial.len > sizeof(out->serial)) {
        return false;
    }
    memcpy(out->serial, serial.p, serial.len);
    out->serial_len = serial.len;

    /* tbs.signature must match outer signatureAlgorithm (Ed25519) */
    if (!der_parse_ed25519_algid(&tbs_val)) {
        return false;
    }

    /* issuer */
    struct der_slice issuer_val, issuer_raw;

    if (!der_expect_tlv(&tbs_val, 0x30U, &issuer_val, &issuer_raw)) {
        return false;
    }
    out->issuer_off = (size_t)(issuer_raw.p - out->der);
    out->issuer_len = issuer_raw.len;
    if (!der_parse_name_cn(issuer_val, out->issuer_cn, sizeof(out->issuer_cn))) {
        return false;
    }

    /* validity */
    struct der_slice validity;

    if (!der_expect_tlv(&tbs_val, 0x30U, &validity, NULL)
        || !der_parse_time(&validity, &out->not_before)
        || !der_parse_time(&validity, &out->not_after)
        || validity.len != 0U
        || out->not_before > out->not_after) {
        return false;
    }

    /* subject */
    struct der_slice subj_val, subj_raw;

    if (!der_expect_tlv(&tbs_val, 0x30U, &subj_val, &subj_raw)) {
        return false;
    }
    out->subject_off = (size_t)(subj_raw.p - out->der);
    out->subject_len = subj_raw.len;
    if (!der_parse_name_cn(subj_val, out->subject_cn, sizeof(out->subject_cn))) {
        return false;
    }

    /* subjectPublicKeyInfo (Ed25519) */
    struct der_slice spki, pk_bs;

    if (!der_expect_tlv(&tbs_val, 0x30U, &spki, NULL)
        || !der_parse_ed25519_algid(&spki)
        || !der_expect_tlv(&spki, 0x03U, &pk_bs, NULL)
        || spki.len != 0U
        || pk_bs.len != 33U || pk_bs.p[0] != 0x00U) {
        return false;
    }
    memcpy(out->pubkey, pk_bs.p + 1U, 32U);

    /* Optional issuerUniqueID [1], subjectUniqueID [2] (v2/v3 only) */
    if (tbs_val.len > 0U && tbs_val.p[0] == 0x81U) {
        struct der_slice skip;

        if (out->version < 1U || !der_expect_tlv(&tbs_val, 0x81U, &skip, NULL)) {
            return false;
        }
    }
    if (tbs_val.len > 0U && tbs_val.p[0] == 0x82U) {
        struct der_slice skip;

        if (out->version < 1U || !der_expect_tlv(&tbs_val, 0x82U, &skip, NULL)) {
            return false;
        }
    }

    /* Optional extensions [3] EXPLICIT SEQUENCE OF Extension (v3 only) */
    if (tbs_val.len > 0U) {
        struct der_slice ext_wrap, ext_seq;

        if (out->version < 2U
            || !der_expect_tlv(&tbs_val, 0xa3U, &ext_wrap, NULL)
            || !der_expect_tlv(&ext_wrap, 0x30U, &ext_seq, NULL)
            || ext_wrap.len != 0U
            || tbs_val.len != 0U) {
            return false;
        }
        if (!der_parse_extensions(ext_seq, out)) {
            return false;
        }
    }
    return true;
}

bool tls_x509_verify_sig(const struct tls_x509_cert *cert, const uint8_t issuer_pk[32])
{
    if (cert == NULL || issuer_pk == NULL || cert->tbs_len == 0U
        || cert->tbs_off + cert->tbs_len > cert->der_len) {
        return false;
    }
    return ssh_ed25519_verify(cert->sig, cert->der + cert->tbs_off, cert->tbs_len, issuer_pk);
}

/* ==================== RFC 6125 / RFC 9525 Hostname Matching ==================== */

static bool dns_eq_ci(const char *a, const char *b, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool match_dns_pattern(const char *pat, const char *host)
{
    size_t plen = strlen(pat);
    size_t hlen = strlen(host);

    if (plen == 0U || hlen == 0U) {
        return false;
    }
    /* Reject trailing dots or empty labels */
    if (pat[0] == '.' || pat[plen - 1U] == '.' || host[0] == '.' || host[hlen - 1U] == '.') {
        return false;
    }
    const char *star = strchr(pat, '*');

    if (star == NULL) {
        return plen == hlen && dns_eq_ci(pat, host, hlen);
    }
    /* RFC 6125: wildcard only allowed as sole leftmost label "*." with >= 2 remaining labels */
    if (star != pat || pat[1] != '.' || strchr(pat + 2, '*') != NULL) {
        return false;
    }
    const char *rest = pat + 2;
    const char *second_dot = strchr(rest, '.');

    if (second_dot == NULL || second_dot == rest || second_dot[1] == '\0') {
        return false;
    }
    const char *hdot = strchr(host, '.');

    if (hdot == NULL || hdot == host) {
        return false;
    }
    size_t rlen = strlen(rest);
    size_t hrlen = strlen(hdot + 1);

    return rlen == hrlen && dns_eq_ci(rest, hdot + 1, rlen);
}

bool tls_x509_match_host(const struct tls_x509_cert *cert, const char *host)
{
    if (cert == NULL || host == NULL || host[0] == '\0') {
        return false;
    }
    uint8_t ip_bin[16];
    int ip_kind = 0;

    if (inet_pton(AF_INET, host, ip_bin) == 1) {
        ip_kind = TLS_SAN_IP4;
    } else if (inet_pton(AF_INET6, host, ip_bin) == 1) {
        ip_kind = TLS_SAN_IP6;
    }

    if (ip_kind != 0) {
        size_t iplen = (ip_kind == TLS_SAN_IP4) ? 4U : 16U;

        for (size_t i = 0U; i < cert->san_count; ++i) {
            if ((int)cert->sans[i].kind == ip_kind
                && memcmp(cert->sans[i].ip, ip_bin, iplen) == 0) {
                return true;
            }
        }
        return false;
    }

    /* DNS hostname: if any SAN extension exists, match ONLY SANs (never fall back to CN) */
    if (cert->has_san_ext) {
        for (size_t i = 0U; i < cert->san_count; ++i) {
            if (cert->sans[i].kind == TLS_SAN_DNS
                && match_dns_pattern(cert->sans[i].dns, host)) {
                return true;
            }
        }
        return false;
    }
    return cert->subject_cn[0] != '\0' && match_dns_pattern(cert->subject_cn, host);
}

/* ==================== X.509v3 Chain Verification ==================== */

static bool cert_time_ok(const struct tls_x509_cert *c, int64_t now_unix, bool check_time)
{
    if (!check_time) {
        return true;
    }
    return now_unix >= c->not_before && now_unix <= c->not_after;
}

static bool cert_is_valid_ca(const struct tls_x509_cert *ca, size_t intermediates_below)
{
    if (!ca->has_basic_constraints || !ca->is_ca) {
        return false;
    }
    if (ca->has_key_usage && (ca->key_usage & TLS_KU_KEY_CERT_SIGN) == 0U) {
        return false;
    }
    if (ca->has_eku && !ca->eku_server_auth) {
        return false;
    }
    if (ca->has_pathlen && intermediates_below > (size_t)ca->pathlen) {
        return false;
    }
    return true;
}

static bool cert_name_eq(
    const struct tls_x509_cert *a,
    size_t a_off,
    size_t a_len,
    const struct tls_x509_cert *b,
    size_t b_off,
    size_t b_len
)
{
    return a_len == b_len && memcmp(a->der + a_off, b->der + b_off, a_len) == 0;
}

bool tls_x509_verify_chain(
    const struct tls_x509_cert *chain,
    size_t chain_len,
    const struct tls_x509_cert *roots,
    size_t nroots,
    const char *hostname,
    int64_t now_unix,
    bool check_time,
    uint8_t *alert_out
)
{
    if (alert_out != NULL) *alert_out = TLS_ALERT_BAD_CERTIFICATE;
    if (chain == NULL || chain_len == 0U || chain_len > TLS_MAX_CHAIN
        || roots == NULL || nroots == 0U) {
        if (alert_out != NULL) *alert_out = TLS_ALERT_UNKNOWN_CA;
        return false;
    }
    const struct tls_x509_cert *leaf = &chain[0];

    if (!cert_time_ok(leaf, now_unix, check_time)) {
        if (alert_out != NULL) *alert_out = TLS_ALERT_CERTIFICATE_EXPIRED;
        return false;
    }
    if (leaf->has_key_usage && (leaf->key_usage & TLS_KU_DIGITAL_SIGNATURE) == 0U) {
        return false;
    }
    if (leaf->has_eku && !leaf->eku_server_auth) {
        return false;
    }
    if (hostname != NULL && hostname[0] != '\0' && !tls_x509_match_host(leaf, hostname)) {
        return false;
    }

    for (size_t idx = 0U; idx < chain_len; ++idx) {
        const struct tls_x509_cert *cur = &chain[idx];

        if (!cert_time_ok(cur, now_unix, check_time)) {
            if (alert_out != NULL) *alert_out = TLS_ALERT_CERTIFICATE_EXPIRED;
            return false;
        }
        /* Check if cur itself is an exact pinned trust anchor */
        for (size_t r = 0U; r < nroots; ++r) {
            if (cur->der_len == roots[r].der_len
                && memcmp(cur->der, roots[r].der, cur->der_len) == 0) {
                if (idx == 0U || cert_is_valid_ca(&roots[r], idx - 1U)) {
                    if (alert_out != NULL) *alert_out = 0U;
                    return true;
                }
            }
        }
        /* Check if cur is directly signed by any trusted root */
        for (size_t r = 0U; r < nroots; ++r) {
            const struct tls_x509_cert *root = &roots[r];

            if (!cert_time_ok(root, now_unix, check_time)) {
                continue;
            }
            if (!cert_name_eq(cur, cur->issuer_off, cur->issuer_len, root, root->subject_off, root->subject_len)) {
                continue;
            }
            if (!cert_is_valid_ca(root, idx)) {
                continue;
            }
            if (tls_x509_verify_sig(cur, root->pubkey)) {
                if (alert_out != NULL) *alert_out = 0U;
                return true;
            }
        }
        /* Otherwise chain[idx + 1] must be a valid intermediate CA signing cur */
        if (idx + 1U >= chain_len) {
            if (alert_out != NULL) *alert_out = TLS_ALERT_UNKNOWN_CA;
            return false;
        }
        const struct tls_x509_cert *next = &chain[idx + 1U];

        if (!cert_name_eq(cur, cur->issuer_off, cur->issuer_len, next, next->subject_off, next->subject_len)
            || !cert_is_valid_ca(next, idx)
            || !tls_x509_verify_sig(cur, next->pubkey)) {
            return false;
        }
    }
    if (alert_out != NULL) *alert_out = TLS_ALERT_UNKNOWN_CA;
    return false;
}

/* ==================== PEM & File I/O ==================== */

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

static char *read_regular_file(const char *path, size_t max_bytes, bool enforce_0600, size_t *len_out)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);

    if (fd < 0) {
        return NULL;
    }
    struct stat st;

    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)close(fd);
        return NULL;
    }
    if (enforce_0600 && (st.st_mode & 0077) != 0) {
        (void)close(fd);
        return NULL;
    }
    size_t cap = 1024U;
    size_t len = 0U;
    char *buf = (char *)malloc(cap);

    if (buf == NULL) {
        (void)close(fd);
        return NULL;
    }
    for (;;) {
        if (len + 256U >= cap) {
            if (cap >= max_bytes) {
                ssh_zero_mem(buf, len);
                free(buf);
                (void)close(fd);
                return NULL;
            }
            size_t ncap = cap * 2U;

            if (ncap > max_bytes) ncap = max_bytes;
            char *nb = (char *)realloc(buf, ncap);

            if (nb == NULL) {
                ssh_zero_mem(buf, len);
                free(buf);
                (void)close(fd);
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1U);

        if (n < 0) {
            if (errno == EINTR) continue;
            ssh_zero_mem(buf, len);
            free(buf);
            (void)close(fd);
            return NULL;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    (void)close(fd);
    buf[len] = '\0';
    if (len_out != NULL) *len_out = len;
    return buf;
}

static bool write_pem_file(
    const char *path,
    const char *label,
    const uint8_t *der,
    size_t der_len,
    mode_t mode
)
{
    size_t b64_cap = ((der_len + 2U) / 3U) * 4U + 8U;
    char *b64 = (char *)malloc(b64_cap);

    if (b64 == NULL) {
        return false;
    }
    size_t blen = ssh_b64_encode(der, der_len, b64, b64_cap, true);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, mode);

    if (fd < 0) {
        ssh_zero_mem(b64, b64_cap);
        free(b64);
        return false;
    }
    if (fchmod(fd, mode) != 0) {
        (void)close(fd);
        ssh_zero_mem(b64, b64_cap);
        free(b64);
        return false;
    }
    char hdr[64], ftr[64];
    int hl = snprintf(hdr, sizeof(hdr), "-----BEGIN %s-----\n", label);
    int fl = snprintf(ftr, sizeof(ftr), "-----END %s-----\n", label);
    bool ok = hl > 0 && fl > 0 && write_all_fd(fd, hdr, (size_t)hl);

    for (size_t off = 0U; ok && off < blen; off += 64U) {
        size_t chunk = (blen - off > 64U) ? 64U : (blen - off);

        ok = write_all_fd(fd, b64 + off, chunk) && write_all_fd(fd, "\n", 1U);
    }
    ok = ok && write_all_fd(fd, ftr, (size_t)fl);
    if (close(fd) != 0) ok = false;
    ssh_zero_mem(b64, b64_cap);
    free(b64);
    return ok;
}

bool tls_pem_load_certs(const char *path, size_t max_certs, struct tls_cert_bundle *out)
{
    if (path == NULL || max_certs == 0U || max_certs > TLS_MAX_TRUST_ROOTS || out == NULL) {
        return false;
    }
    out->certs = NULL;
    out->count = 0U;
    size_t flen = 0U;
    char *text = read_regular_file(path, 65536U, false, &flen);

    if (text == NULL) {
        return false;
    }
    struct tls_x509_cert *arr = (struct tls_x509_cert *)calloc(max_certs, sizeof(*arr));
    uint8_t *der = (uint8_t *)malloc(TLS_MAX_CERT_DER);

    if (arr == NULL || der == NULL) {
        free(arr);
        free(der);
        free(text);
        return false;
    }
    static const char k_begin[] = "-----BEGIN CERTIFICATE-----";
    static const char k_end[] = "-----END CERTIFICATE-----";
    const char *p = text;
    size_t count = 0U;
    bool ok = true;

    while (count < max_certs) {
        const char *b = strstr(p, k_begin);

        if (b == NULL) break;
        b += strlen(k_begin);
        const char *e = strstr(b, k_end);

        if (e == NULL) {
            ok = false;
            break;
        }
        size_t dlen = 0U;

        if (!ssh_b64_decode(b, (size_t)(e - b), der, TLS_MAX_CERT_DER, &dlen)
            || !tls_x509_parse(der, dlen, &arr[count])) {
            ok = false;
            break;
        }
        ++count;
        p = e + strlen(k_end);
    }
    free(der);
    free(text);
    if (!ok || count == 0U) {
        free(arr);
        return false;
    }
    out->certs = arr;
    out->count = count;
    return true;
}

void tls_cert_bundle_free(struct tls_cert_bundle *b)
{
    if (b == NULL) return;
    free(b->certs);
    b->certs = NULL;
    b->count = 0U;
}

bool tls_pem_load_pkcs8_ed25519_key(
    const char *path,
    uint8_t pk_out[32],
    uint8_t sk_out[64],
    bool enforce_mode
)
{
    if (path == NULL || pk_out == NULL || sk_out == NULL) {
        return false;
    }
    size_t flen = 0U;
    char *text = read_regular_file(path, 8192U, enforce_mode, &flen);

    if (text == NULL) {
        return false;
    }
    static const char k_begin[] = "-----BEGIN PRIVATE KEY-----";
    static const char k_end[] = "-----END PRIVATE KEY-----";
    const char *b = strstr(text, k_begin);
    const char *e = (b != NULL) ? strstr(b + strlen(k_begin), k_end) : NULL;
    uint8_t der[256];
    size_t dlen = 0U;
    bool ok = false;

    if (b != NULL && e != NULL
        && ssh_b64_decode(b + strlen(k_begin), (size_t)(e - (b + strlen(k_begin))), der, sizeof(der), &dlen)) {
        struct der_slice top = {.p = der, .len = dlen};
        struct der_slice seq, priv_oct, inner_seed;
        uint32_t ver = 0U;

        if (der_expect_tlv(&top, 0x30U, &seq, NULL) && top.len == 0U
            && der_read_uint32(&seq, &ver) && (ver == 0U || ver == 1U)
            && der_parse_ed25519_algid(&seq)
            && der_expect_tlv(&seq, 0x04U, &priv_oct, NULL)
            && der_expect_tlv(&priv_oct, 0x04U, &inner_seed, NULL)
            && priv_oct.len == 0U && inner_seed.len == 32U) {
            ok = ssh_ed25519_keypair(pk_out, sk_out, inner_seed.p);
        }
    }
    ssh_zero_mem(der, sizeof(der));
    ssh_zero_mem(text, flen);
    free(text);
    return ok;
}

bool tls_pem_write_cert(const char *path, const uint8_t *der, size_t der_len)
{
    return write_pem_file(path, "CERTIFICATE", der, der_len, 0644);
}

bool tls_pem_write_pkcs8_ed25519_key(const char *path, const uint8_t seed[32])
{
    /* RFC 8410 Section 7 PKCS#8 Ed25519 PrivateKeyInfo (48 bytes exact) */
    uint8_t der[48] = {
        0x30, 0x2e,
        0x02, 0x01, 0x00,
        0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70,
        0x04, 0x22,
        0x04, 0x20
    };

    memcpy(der + 16U, seed, 32U);
    bool ok = write_pem_file(path, "PRIVATE KEY", der, sizeof(der), 0600);

    ssh_zero_mem(der, sizeof(der));
    return ok;
}

/* ==================== ASN.1 DER Builder (X.509v3 Ed25519) ==================== */

struct der_wbuf {
    uint8_t *p;
    size_t len;
    size_t cap;
    bool err;
};

static void dw_put_bytes(struct der_wbuf *w, const uint8_t *src, size_t n)
{
    if (w->err || n > w->cap - w->len) {
        w->err = true;
        return;
    }
    if (n > 0U) {
        memcpy(w->p + w->len, src, n);
        w->len += n;
    }
}

static void dw_put_u8(struct der_wbuf *w, uint8_t v)
{
    dw_put_bytes(w, &v, 1U);
}

static void dw_put_len(struct der_wbuf *w, size_t n)
{
    if (n < 128U) {
        dw_put_u8(w, (uint8_t)n);
    } else if (n < 256U) {
        dw_put_u8(w, 0x81U);
        dw_put_u8(w, (uint8_t)n);
    } else if (n < 65536U) {
        dw_put_u8(w, 0x82U);
        dw_put_u8(w, (uint8_t)(n >> 8));
        dw_put_u8(w, (uint8_t)(n & 0xffU));
    } else {
        w->err = true;
    }
}

static void dw_put_tlv(struct der_wbuf *w, uint8_t tag, const uint8_t *val, size_t vlen)
{
    dw_put_u8(w, tag);
    dw_put_len(w, vlen);
    dw_put_bytes(w, val, vlen);
}

static void dw_put_ed25519_algid(struct der_wbuf *w)
{
    static const uint8_t k_alg[7] = {0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70};

    dw_put_bytes(w, k_alg, sizeof(k_alg));
}

static void dw_put_name_cn(struct der_wbuf *w, const char *cn)
{
    size_t clen = strlen(cn);

    if (clen == 0U || clen > 95U) {
        w->err = true;
        return;
    }
    uint8_t atv_b[128], set_b[136];
    struct der_wbuf atv = {.p = atv_b, .len = 0U, .cap = sizeof(atv_b), .err = false};
    struct der_wbuf set = {.p = set_b, .len = 0U, .cap = sizeof(set_b), .err = false};

    dw_put_tlv(&atv, 0x06U, k_oid_cn, sizeof(k_oid_cn));
    dw_put_tlv(&atv, 0x0cU, (const uint8_t *)cn, clen);
    dw_put_tlv(&set, 0x30U, atv.p, atv.len);

    uint8_t rdn_b[144];
    struct der_wbuf rdn = {.p = rdn_b, .len = 0U, .cap = sizeof(rdn_b), .err = false};

    dw_put_tlv(&rdn, 0x31U, set.p, set.len);
    if (atv.err || set.err || rdn.err) {
        w->err = true;
        return;
    }
    dw_put_tlv(w, 0x30U, rdn.p, rdn.len);
}

static void dw_put_time(struct der_wbuf *w, int64_t unix_ts)
{
    int y, m, d, hh, mm, ss;

    unix_to_civil(unix_ts, &y, &m, &d, &hh, &mm, &ss);
    char buf[20];

    if (y >= 1950 && y <= 2049) {
        (void)snprintf(buf, sizeof(buf), "%02d%02d%02d%02d%02d%02dZ", y % 100, m, d, hh, mm, ss);
        dw_put_tlv(w, 0x17U, (const uint8_t *)buf, 13U);
    } else {
        (void)snprintf(buf, sizeof(buf), "%04d%02d%02d%02d%02d%02dZ", y, m, d, hh, mm, ss);
        dw_put_tlv(w, 0x18U, (const uint8_t *)buf, 15U);
    }
}

static void dw_put_ext(
    struct der_wbuf *w,
    const uint8_t *oid,
    size_t oid_len,
    bool critical,
    const uint8_t *val,
    size_t val_len
)
{
    uint8_t *tmp = (uint8_t *)malloc(val_len + 32U);

    if (tmp == NULL) {
        w->err = true;
        return;
    }
    struct der_wbuf e = {.p = tmp, .len = 0U, .cap = val_len + 32U, .err = false};

    dw_put_tlv(&e, 0x06U, oid, oid_len);
    if (critical) {
        uint8_t tr = 0xffU;

        dw_put_tlv(&e, 0x01U, &tr, 1U);
    }
    dw_put_tlv(&e, 0x04U, val, val_len);
    if (e.err) {
        w->err = true;
    } else {
        dw_put_tlv(w, 0x30U, e.p, e.len);
    }
    free(tmp);
}

static __attribute__((noinline)) bool build_extensions_der(
    const struct tls_certgen_spec *spec,
    const uint8_t issuer_pk[32],
    struct der_wbuf *out
)
{
    uint8_t *ebuf = (uint8_t *)malloc(2048U);

    if (ebuf == NULL) return false;
    struct der_wbuf exts = {.p = ebuf, .len = 0U, .cap = 2048U, .err = false};

    /* 1. BasicConstraints (critical): CA:TRUE or CA:FALSE (default omitted per DER) */
    if (spec->is_ca) {
        static const uint8_t k_bc_ca[5] = {0x30, 0x03, 0x01, 0x01, 0xff};

        dw_put_ext(&exts, k_oid_ext_bc, sizeof(k_oid_ext_bc), true, k_bc_ca, sizeof(k_bc_ca));
    } else {
        static const uint8_t k_bc_ee[2] = {0x30, 0x00};

        dw_put_ext(&exts, k_oid_ext_bc, sizeof(k_oid_ext_bc), true, k_bc_ee, sizeof(k_bc_ee));
    }

    /* 2. KeyUsage (critical) */
    if (spec->is_ca) {
        /* keyCertSign (bit 5 = 0x04) | cRLSign (bit 6 = 0x02) -> unused 1 bit */
        static const uint8_t k_ku_ca[4] = {0x03, 0x02, 0x01, 0x06};

        dw_put_ext(&exts, k_oid_ext_ku, sizeof(k_oid_ext_ku), true, k_ku_ca, sizeof(k_ku_ca));
    } else {
        /* digitalSignature (bit 0 = 0x80) -> unused 7 bits */
        static const uint8_t k_ku_ee[4] = {0x03, 0x02, 0x07, 0x80};

        dw_put_ext(&exts, k_oid_ext_ku, sizeof(k_oid_ext_ku), true, k_ku_ee, sizeof(k_ku_ee));
    }

    /* 3. ExtendedKeyUsage: serverAuth (leaf only) */
    if (!spec->is_ca) {
        uint8_t ekb[16];
        struct der_wbuf ek = {.p = ekb, .len = 0U, .cap = sizeof(ekb), .err = false};
        uint8_t ek_seq[20];
        struct der_wbuf es = {.p = ek_seq, .len = 0U, .cap = sizeof(ek_seq), .err = false};

        dw_put_tlv(&ek, 0x06U, k_oid_eku_server, sizeof(k_oid_eku_server));
        dw_put_tlv(&es, 0x30U, ek.p, ek.len);
        dw_put_ext(&exts, k_oid_ext_eku, sizeof(k_oid_ext_eku), false, es.p, es.len);
    }

    /* 4. SubjectKeyIdentifier (first 20 bytes of SHA-256(subject_pk)) */
    uint8_t s_hash[32], ski_val[22];

    ssh_sha256(spec->subject_pk, 32U, s_hash);
    ski_val[0] = 0x04U;
    ski_val[1] = 20U;
    memcpy(ski_val + 2U, s_hash, 20U);
    dw_put_ext(&exts, k_oid_ext_ski, sizeof(k_oid_ext_ski), false, ski_val, sizeof(ski_val));

    /* 5. AuthorityKeyIdentifier (first 20 bytes of SHA-256(issuer_pk)) */
    uint8_t i_hash[32], aki_val[24];

    ssh_sha256(issuer_pk, 32U, i_hash);
    aki_val[0] = 0x30U;
    aki_val[1] = 22U;
    aki_val[2] = 0x80U;
    aki_val[3] = 20U;
    memcpy(aki_val + 4U, i_hash, 20U);
    dw_put_ext(&exts, k_oid_ext_aki, sizeof(k_oid_ext_aki), false, aki_val, sizeof(aki_val));

    /* 6. SubjectAltName (if any) */
    if (spec->san_count > 0U && spec->sans != NULL) {
        uint8_t *sbuf = (uint8_t *)malloc(1024U);
        uint8_t *sseq = (uint8_t *)malloc(1056U);

        if (sbuf == NULL || sseq == NULL) {
            free(sbuf);
            free(sseq);
            free(ebuf);
            return false;
        }
        struct der_wbuf sw = {.p = sbuf, .len = 0U, .cap = 1024U, .err = false};
        struct der_wbuf sq = {.p = sseq, .len = 0U, .cap = 1056U, .err = false};

        for (size_t i = 0U; i < spec->san_count; ++i) {
            const struct tls_san_entry *e = &spec->sans[i];

            if (e->kind == TLS_SAN_DNS) {
                dw_put_tlv(&sw, 0x82U, (const uint8_t *)e->dns, strlen(e->dns));
            } else if (e->kind == TLS_SAN_IP4) {
                dw_put_tlv(&sw, 0x87U, e->ip, 4U);
            } else if (e->kind == TLS_SAN_IP6) {
                dw_put_tlv(&sw, 0x87U, e->ip, 16U);
            }
        }
        dw_put_tlv(&sq, 0x30U, sw.p, sw.len);
        if (sw.err || sq.err) {
            exts.err = true;
        } else {
            dw_put_ext(&exts, k_oid_ext_san, sizeof(k_oid_ext_san), false, sq.p, sq.len);
        }
        free(sbuf);
        free(sseq);
    }

    if (exts.err) {
        free(ebuf);
        return false;
    }
    uint8_t *wrap = (uint8_t *)malloc(exts.len + 16U);

    if (wrap == NULL) {
        free(ebuf);
        return false;
    }
    struct der_wbuf seqw = {.p = wrap, .len = 0U, .cap = exts.len + 16U, .err = false};

    dw_put_tlv(&seqw, 0x30U, exts.p, exts.len);
    dw_put_tlv(out, 0xa3U, seqw.p, seqw.len);
    bool ok = !seqw.err && !out->err;

    free(wrap);
    free(ebuf);
    return ok;
}

bool tls_x509_build_ed25519_cert(
    const struct tls_certgen_spec *spec,
    uint8_t *der_out,
    size_t der_cap,
    size_t *der_len_out
)
{
    if (spec == NULL || spec->cn == NULL || spec->cn[0] == '\0'
        || spec->subject_pk == NULL || spec->issuer_sk == NULL
        || spec->not_before > spec->not_after
        || der_out == NULL || der_len_out == NULL) {
        return false;
    }
    uint8_t *tbs_buf = (uint8_t *)malloc(3072U);
    uint8_t *tbs_tlv = (uint8_t *)malloc(3104U);
    uint8_t *body_buf = (uint8_t *)malloc(3300U);

    if (tbs_buf == NULL || tbs_tlv == NULL || body_buf == NULL) {
        free(tbs_buf); free(tbs_tlv); free(body_buf);
        return false;
    }
    struct der_wbuf tbs = {.p = tbs_buf, .len = 0U, .cap = 3072U, .err = false};

    /* version [0] EXPLICIT INTEGER (2 = v3) */
    static const uint8_t k_v3[5] = {0xa0, 0x03, 0x02, 0x01, 0x02};

    dw_put_bytes(&tbs, k_v3, sizeof(k_v3));

    /* Positive 16-byte random serial number (MSB cleared, bit 6 set to avoid leading zero) */
    uint8_t serial[16];

    if (!ssh_random_bytes(serial, sizeof(serial))) {
        free(tbs_buf); free(tbs_tlv); free(body_buf);
        return false;
    }
    serial[0] = (uint8_t)((serial[0] & 0x3fU) | 0x40U);
    dw_put_tlv(&tbs, 0x02U, serial, sizeof(serial));

    /* signature AlgorithmIdentifier */
    dw_put_ed25519_algid(&tbs);

    /* issuer Name */
    const uint8_t *issuer_pk = spec->subject_pk;

    if (spec->issuer_cert != NULL) {
        dw_put_bytes(&tbs, spec->issuer_cert->der + spec->issuer_cert->subject_off, spec->issuer_cert->subject_len);
        issuer_pk = spec->issuer_cert->pubkey;
    } else {
        dw_put_name_cn(&tbs, spec->cn);
    }

    /* validity */
    uint8_t vbuf[48];
    struct der_wbuf vw = {.p = vbuf, .len = 0U, .cap = sizeof(vbuf), .err = false};

    dw_put_time(&vw, spec->not_before);
    dw_put_time(&vw, spec->not_after);
    if (vw.err) tbs.err = true;
    dw_put_tlv(&tbs, 0x30U, vw.p, vw.len);

    /* subject Name */
    dw_put_name_cn(&tbs, spec->cn);

    /* subjectPublicKeyInfo (Ed25519: 44 bytes exact) */
    uint8_t spki[44] = {
        0x30, 0x2a,
        0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70,
        0x03, 0x21, 0x00
    };

    memcpy(spki + 12U, spec->subject_pk, 32U);
    dw_put_bytes(&tbs, spki, sizeof(spki));

    /* extensions [3] */
    if (!build_extensions_der(spec, issuer_pk, &tbs)) {
        tbs.err = true;
    }

    bool ok = false;

    if (!tbs.err) {
        struct der_wbuf tw = {.p = tbs_tlv, .len = 0U, .cap = 3104U, .err = false};

        dw_put_tlv(&tw, 0x30U, tbs.p, tbs.len);
        uint8_t sig[64];

        if (!tw.err && ssh_ed25519_sign(sig, tw.p, tw.len, spec->issuer_sk)) {
            struct der_wbuf bw = {.p = body_buf, .len = 0U, .cap = 3300U, .err = false};
            uint8_t sig_bs[65];

            sig_bs[0] = 0x00U;
            memcpy(sig_bs + 1U, sig, 64U);
            dw_put_bytes(&bw, tw.p, tw.len);
            dw_put_ed25519_algid(&bw);
            dw_put_tlv(&bw, 0x03U, sig_bs, sizeof(sig_bs));
            if (!bw.err) {
                struct der_wbuf out = {.p = der_out, .len = 0U, .cap = der_cap, .err = false};

                dw_put_tlv(&out, 0x30U, bw.p, bw.len);
                if (!out.err) {
                    *der_len_out = out.len;
                    ok = true;
                }
            }
        }
    }
    free(tbs_buf);
    free(tbs_tlv);
    free(body_buf);
    return ok;
}

void tls_x509_fingerprint_sha256(const uint8_t *der, size_t der_len, char out[96])
{
    static const char k_hex[] = "0123456789ABCDEF";
    uint8_t digest[32];

    ssh_sha256(der, der_len, digest);
    size_t pos = 0U;

    for (size_t i = 0U; i < 32U; ++i) {
        if (i > 0U) out[pos++] = ':';
        out[pos++] = k_hex[digest[i] >> 4];
        out[pos++] = k_hex[digest[i] & 0x0fU];
    }
    out[pos] = '\0';
}

bool tls_parse_san_spec(const char *spec, struct tls_san_entry *out)
{
    if (spec == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (strncmp(spec, "DNS:", 4U) == 0) {
        const char *v = spec + 4U;
        size_t l = strlen(v);

        if (l == 0U || l >= TLS_MAX_SAN_STR) return false;
        for (size_t i = 0U; i < l; ++i) {
            if (v[i] < 0x21 || v[i] > 0x7e) return false;
        }
        out->kind = TLS_SAN_DNS;
        memcpy(out->dns, v, l + 1U);
        return true;
    }
    if (strncmp(spec, "IP:", 3U) == 0) {
        const char *v = spec + 3U;

        if (inet_pton(AF_INET, v, out->ip) == 1) {
            out->kind = TLS_SAN_IP4;
            return true;
        }
        if (inet_pton(AF_INET6, v, out->ip) == 1) {
            out->kind = TLS_SAN_IP6;
            return true;
        }
        return false;
    }
    return false;
}
