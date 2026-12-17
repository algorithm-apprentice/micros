#include "micros/p9_wire.h"

static uint16_t p9_get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t p9_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t p9_get_u64(const uint8_t *p)
{
    return (uint64_t)p9_get_u32(p) | ((uint64_t)p9_get_u32(p + 4) << 32);
}

static void p9_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void p9_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void p9_put_u64(uint8_t *p, uint64_t v)
{
    p9_put_u32(p, (uint32_t)(v & UINT32_C(0xffffffff)));
    p9_put_u32(p + 4, (uint32_t)(v >> 32));
}

static void p9_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    for (uint32_t i = 0U; i < len; ++i) {
        dst[i] = src[i];
    }
}

static uint32_t p9_cstr_len(const char *s, uint16_t *out_len)
{
    uint32_t n = 0U;

    if (s == NULL) {
        *out_len = 0U;
        return 1U;
    }
    while (s[n] != '\0') {
        if (n >= UINT16_MAX) {
            return 0U;
        }
        ++n;
    }
    *out_len = (uint16_t)n;
    return 1U;
}

static void p9_write_header(uint8_t *buf, uint32_t total_size, uint8_t type, uint16_t tag)
{
    p9_put_u32(buf + 0, total_size);
    buf[4] = type;
    p9_put_u16(buf + 5, tag);
}

static bool p9_append_str(
    uint8_t *buf, uint32_t cap, uint32_t *pos, const uint8_t *data, uint16_t len
)
{
    if (*pos > cap || (uint32_t)2U + (uint32_t)len > cap - *pos) {
        return false;
    }
    if (len != 0U && data == NULL) {
        return false;
    }
    p9_put_u16(buf + *pos, len);
    *pos += 2U;
    if (len != 0U) {
        p9_copy_bytes(buf + *pos, data, len);
        *pos += len;
    }
    return true;
}

static bool p9_read_qid(const uint8_t *buf, uint32_t len, uint32_t *pos, struct micros_p9_qid *out)
{
    if (*pos > len || MICROS_P9_QID_SIZE > len - *pos) {
        return false;
    }
    out->type = buf[*pos];
    out->version = p9_get_u32(buf + *pos + 1U);
    out->path = p9_get_u64(buf + *pos + 5U);
    *pos += MICROS_P9_QID_SIZE;
    return true;
}

static enum micros_p9_decode_status p9_check_reply_header(
    const uint8_t *buf,
    uint32_t len,
    uint8_t expected_type,
    uint16_t expected_tag,
    uint32_t *ecode_out
)
{
    uint32_t wire_size;
    uint8_t wire_type;
    uint16_t wire_tag;

    if (ecode_out != NULL) {
        *ecode_out = 0U;
    }
    if (buf == NULL || len < MICROS_P9_HEADER_SIZE) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    wire_size = p9_get_u32(buf);
    wire_type = buf[4];
    wire_tag = p9_get_u16(buf + 5U);
    if (wire_size != len || wire_tag != expected_tag) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    if (wire_type == MICROS_P9_RLERROR) {
        if (len != MICROS_P9_HEADER_SIZE + 4U) {
            return MICROS_P9_DECODE_MALFORMED;
        }
        if (ecode_out != NULL) {
            *ecode_out = p9_get_u32(buf + MICROS_P9_HEADER_SIZE);
        }
        return MICROS_P9_DECODE_RLERROR;
    }
    if (wire_type != expected_type) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    return MICROS_P9_DECODE_OK;
}

uint32_t micros_p9_encode_tversion(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t msize, const char *version
)
{
    uint16_t vlen = 0U;
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || version == NULL || !p9_cstr_len(version, &vlen) || cap < pos + 4U) {
        return 0U;
    }
    p9_put_u32(buf + pos, msize);
    pos += 4U;
    if (!p9_append_str(buf, cap, &pos, (const uint8_t *)version, vlen)) {
        return 0U;
    }
    p9_write_header(buf, pos, MICROS_P9_TVERSION, tag);
    return pos;
}

uint32_t micros_p9_encode_tattach(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t afid,
    const char *uname, const char *aname, uint32_t n_uname
)
{
    uint16_t ulen = 0U;
    uint16_t alen = 0U;
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (
        buf == NULL
        || !p9_cstr_len(uname, &ulen)
        || !p9_cstr_len(aname, &alen)
        || cap < pos + 8U
    ) {
        return 0U;
    }
    p9_put_u32(buf + pos, fid);
    pos += 4U;
    p9_put_u32(buf + pos, afid);
    pos += 4U;
    if (
        !p9_append_str(buf, cap, &pos, (const uint8_t *)uname, ulen)
        || !p9_append_str(buf, cap, &pos, (const uint8_t *)aname, alen)
        || 4U > cap - pos
    ) {
        return 0U;
    }
    p9_put_u32(buf + pos, n_uname);
    pos += 4U;
    p9_write_header(buf, pos, MICROS_P9_TATTACH, tag);
    return pos;
}

uint32_t micros_p9_encode_twalk(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t newfid,
    const struct micros_p9_str_slice *names, uint16_t nwname
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (
        buf == NULL
        || nwname > MICROS_P9_MAX_WELEM
        || (nwname != 0U && names == NULL)
        || cap < pos + 10U
    ) {
        return 0U;
    }
    p9_put_u32(buf + pos, fid);
    pos += 4U;
    p9_put_u32(buf + pos, newfid);
    pos += 4U;
    p9_put_u16(buf + pos, nwname);
    pos += 2U;
    for (uint16_t i = 0U; i < nwname; ++i) {
        if (names[i].len == 0U || !p9_append_str(buf, cap, &pos, names[i].data, names[i].len)) {
            return 0U;
        }
    }
    p9_write_header(buf, pos, MICROS_P9_TWALK, tag);
    return pos;
}

uint32_t micros_p9_encode_tlopen(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t flags
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 8U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE + 4U, flags);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 8U, MICROS_P9_TLOPEN, tag);
    return MICROS_P9_HEADER_SIZE + 8U;
}

uint32_t micros_p9_encode_tlcreate(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid,
    const uint8_t *name, uint16_t name_len, uint32_t flags, uint32_t mode, uint32_t gid
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || name_len == 0U || cap < pos + 4U) {
        return 0U;
    }
    p9_put_u32(buf + pos, fid);
    pos += 4U;
    if (!p9_append_str(buf, cap, &pos, name, name_len) || 12U > cap - pos) {
        return 0U;
    }
    p9_put_u32(buf + pos, flags);
    pos += 4U;
    p9_put_u32(buf + pos, mode);
    pos += 4U;
    p9_put_u32(buf + pos, gid);
    pos += 4U;
    p9_write_header(buf, pos, MICROS_P9_TLCREATE, tag);
    return pos;
}

uint32_t micros_p9_encode_tmkdir(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid,
    const uint8_t *name, uint16_t name_len, uint32_t mode, uint32_t gid
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || name_len == 0U || cap < pos + 4U) {
        return 0U;
    }
    p9_put_u32(buf + pos, dfid);
    pos += 4U;
    if (!p9_append_str(buf, cap, &pos, name, name_len) || 8U > cap - pos) {
        return 0U;
    }
    p9_put_u32(buf + pos, mode);
    pos += 4U;
    p9_put_u32(buf + pos, gid);
    pos += 4U;
    p9_write_header(buf, pos, MICROS_P9_TMKDIR, tag);
    return pos;
}

uint32_t micros_p9_encode_tsymlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid,
    const uint8_t *name, uint16_t name_len,
    const uint8_t *target, uint16_t target_len, uint32_t gid
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || name_len == 0U || target_len == 0U || cap < pos + 4U) {
        return 0U;
    }
    p9_put_u32(buf + pos, dfid);
    pos += 4U;
    if (
        !p9_append_str(buf, cap, &pos, name, name_len)
        || !p9_append_str(buf, cap, &pos, target, target_len)
        || 4U > cap - pos
    ) {
        return 0U;
    }
    p9_put_u32(buf + pos, gid);
    pos += 4U;
    p9_write_header(buf, pos, MICROS_P9_TSYMLINK, tag);
    return pos;
}

uint32_t micros_p9_encode_treadlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 4U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 4U, MICROS_P9_TREADLINK, tag);
    return MICROS_P9_HEADER_SIZE + 4U;
}

uint32_t micros_p9_encode_tlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid, uint32_t fid,
    const uint8_t *name, uint16_t name_len
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || name_len == 0U || cap < pos + 8U) {
        return 0U;
    }
    p9_put_u32(buf + pos, dfid);
    pos += 4U;
    p9_put_u32(buf + pos, fid);
    pos += 4U;
    if (!p9_append_str(buf, cap, &pos, name, name_len)) {
        return 0U;
    }
    p9_write_header(buf, pos, MICROS_P9_TLINK, tag);
    return pos;
}

uint32_t micros_p9_encode_tgetattr(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t request_mask
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 12U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_put_u64(buf + MICROS_P9_HEADER_SIZE + 4U, request_mask);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 12U, MICROS_P9_TGETATTR, tag);
    return MICROS_P9_HEADER_SIZE + 12U;
}

uint32_t micros_p9_encode_tsetattr(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid,
    const struct micros_p9_setattr *attr
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || attr == NULL || cap < MICROS_P9_HEADER_SIZE + 60U) {
        return 0U;
    }
    p9_put_u32(buf + pos, fid);
    pos += 4U;
    p9_put_u32(buf + pos, attr->valid);
    pos += 4U;
    p9_put_u32(buf + pos, attr->mode);
    pos += 4U;
    p9_put_u32(buf + pos, attr->uid);
    pos += 4U;
    p9_put_u32(buf + pos, attr->gid);
    pos += 4U;
    p9_put_u64(buf + pos, attr->size);
    pos += 8U;
    p9_put_u64(buf + pos, attr->atime_sec);
    pos += 8U;
    p9_put_u64(buf + pos, attr->atime_nsec);
    pos += 8U;
    p9_put_u64(buf + pos, attr->mtime_sec);
    pos += 8U;
    p9_put_u64(buf + pos, attr->mtime_nsec);
    pos += 8U;
    p9_write_header(buf, pos, MICROS_P9_TSETATTR, tag);
    return pos;
}

uint32_t micros_p9_encode_tstatfs(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 4U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 4U, MICROS_P9_TSTATFS, tag);
    return MICROS_P9_HEADER_SIZE + 4U;
}

uint32_t micros_p9_encode_tread(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset, uint32_t count
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 16U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_put_u64(buf + MICROS_P9_HEADER_SIZE + 4U, offset);
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE + 12U, count);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 16U, MICROS_P9_TREAD, tag);
    return MICROS_P9_HEADER_SIZE + 16U;
}

uint32_t micros_p9_encode_twrite(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset,
    const uint8_t *data, uint32_t count
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE + 16U;

    if (
        buf == NULL
        || (count != 0U && data == NULL)
        || cap < pos
        || count > cap - pos
    ) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_put_u64(buf + MICROS_P9_HEADER_SIZE + 4U, offset);
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE + 12U, count);
    if (count != 0U) {
        p9_copy_bytes(buf + pos, data, count);
        pos += count;
    }
    p9_write_header(buf, pos, MICROS_P9_TWRITE, tag);
    return pos;
}

uint32_t micros_p9_encode_treaddir(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset, uint32_t count
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 16U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_put_u64(buf + MICROS_P9_HEADER_SIZE + 4U, offset);
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE + 12U, count);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 16U, MICROS_P9_TREADDIR, tag);
    return MICROS_P9_HEADER_SIZE + 16U;
}

uint32_t micros_p9_encode_tfsync(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t datasync
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 8U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE + 4U, datasync);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 8U, MICROS_P9_TFSYNC, tag);
    return MICROS_P9_HEADER_SIZE + 8U;
}

uint32_t micros_p9_encode_tunlinkat(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dirfd,
    const uint8_t *name, uint16_t name_len, uint32_t flags
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || name_len == 0U || cap < pos + 4U) {
        return 0U;
    }
    p9_put_u32(buf + pos, dirfd);
    pos += 4U;
    if (!p9_append_str(buf, cap, &pos, name, name_len) || 4U > cap - pos) {
        return 0U;
    }
    p9_put_u32(buf + pos, flags);
    pos += 4U;
    p9_write_header(buf, pos, MICROS_P9_TUNLINKAT, tag);
    return pos;
}

uint32_t micros_p9_encode_trenameat(
    uint8_t *buf, uint32_t cap, uint16_t tag,
    uint32_t olddirfid, const uint8_t *oldname, uint16_t oldname_len,
    uint32_t newdirfid, const uint8_t *newname, uint16_t newname_len
)
{
    uint32_t pos = MICROS_P9_HEADER_SIZE;

    if (buf == NULL || oldname_len == 0U || newname_len == 0U || cap < pos + 4U) {
        return 0U;
    }
    p9_put_u32(buf + pos, olddirfid);
    pos += 4U;
    if (!p9_append_str(buf, cap, &pos, oldname, oldname_len) || 4U > cap - pos) {
        return 0U;
    }
    p9_put_u32(buf + pos, newdirfid);
    pos += 4U;
    if (!p9_append_str(buf, cap, &pos, newname, newname_len)) {
        return 0U;
    }
    p9_write_header(buf, pos, MICROS_P9_TRENAMEAT, tag);
    return pos;
}

uint32_t micros_p9_encode_tclunk(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
)
{
    if (buf == NULL || cap < MICROS_P9_HEADER_SIZE + 4U) {
        return 0U;
    }
    p9_put_u32(buf + MICROS_P9_HEADER_SIZE, fid);
    p9_write_header(buf, MICROS_P9_HEADER_SIZE + 4U, MICROS_P9_TCLUNK, tag);
    return MICROS_P9_HEADER_SIZE + 4U;
}

enum micros_p9_decode_status micros_p9_decode_rversion(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    uint32_t *msize_out, const uint8_t **version_out, uint16_t *version_len_out,
    uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, MICROS_P9_RVERSION, expected_tag, ecode_out
    );
    uint16_t vlen;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len < MICROS_P9_HEADER_SIZE + 6U) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    vlen = p9_get_u16(buf + MICROS_P9_HEADER_SIZE + 4U);
    if ((uint32_t)(MICROS_P9_HEADER_SIZE + 6U) + (uint32_t)vlen != len) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    if (msize_out != NULL) {
        *msize_out = p9_get_u32(buf + MICROS_P9_HEADER_SIZE);
    }
    if (version_out != NULL) {
        *version_out = buf + MICROS_P9_HEADER_SIZE + 6U;
    }
    if (version_len_out != NULL) {
        *version_len_out = vlen;
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rqid(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    struct micros_p9_qid *qid_out, uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, expected_type, expected_tag, ecode_out
    );
    uint32_t pos = MICROS_P9_HEADER_SIZE;
    struct micros_p9_qid qid;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len != MICROS_P9_HEADER_SIZE + MICROS_P9_QID_SIZE || !p9_read_qid(buf, len, &pos, &qid)) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    if (qid_out != NULL) {
        *qid_out = qid;
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rwalk(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct micros_p9_qid *qids_out, uint16_t max_qids, uint16_t *nwqid_out,
    uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, MICROS_P9_RWALK, expected_tag, ecode_out
    );
    uint32_t pos = MICROS_P9_HEADER_SIZE;
    uint16_t nwqid;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len < pos + 2U) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    nwqid = p9_get_u16(buf + pos);
    pos += 2U;
    if (
        nwqid > max_qids
        || nwqid > MICROS_P9_MAX_WELEM
        || pos + (uint32_t)nwqid * MICROS_P9_QID_SIZE != len
    ) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    for (uint16_t i = 0U; i < nwqid; ++i) {
        struct micros_p9_qid qid;

        if (!p9_read_qid(buf, len, &pos, &qid)) {
            return MICROS_P9_DECODE_MALFORMED;
        }
        if (qids_out != NULL) {
            qids_out[i] = qid;
        }
    }
    if (nwqid_out != NULL) {
        *nwqid_out = nwqid;
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rlopen_or_lcreate(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    struct micros_p9_qid *qid_out, uint32_t *iounit_out, uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, expected_type, expected_tag, ecode_out
    );
    uint32_t pos = MICROS_P9_HEADER_SIZE;
    struct micros_p9_qid qid;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len != MICROS_P9_HEADER_SIZE + MICROS_P9_QID_SIZE + 4U || !p9_read_qid(buf, len, &pos, &qid)) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    if (qid_out != NULL) {
        *qid_out = qid;
    }
    if (iounit_out != NULL) {
        *iounit_out = p9_get_u32(buf + pos);
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rreadlink(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    const uint8_t **target_out, uint16_t *target_len_out, uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, MICROS_P9_RREADLINK, expected_tag, ecode_out
    );
    uint16_t tlen;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len < MICROS_P9_HEADER_SIZE + 2U) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    tlen = p9_get_u16(buf + MICROS_P9_HEADER_SIZE);
    if ((uint32_t)(MICROS_P9_HEADER_SIZE + 2U) + (uint32_t)tlen != len) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    if (target_out != NULL) {
        *target_out = buf + MICROS_P9_HEADER_SIZE + 2U;
    }
    if (target_len_out != NULL) {
        *target_len_out = tlen;
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rgetattr(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct micros_p9_getattr *out, uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, MICROS_P9_RGETATTR, expected_tag, ecode_out
    );
    uint32_t pos = MICROS_P9_HEADER_SIZE;
    struct micros_p9_getattr attr;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len != MICROS_P9_HEADER_SIZE + 153U) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    attr.valid = p9_get_u64(buf + pos);
    pos += 8U;
    if (!p9_read_qid(buf, len, &pos, &attr.qid)) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    attr.mode = p9_get_u32(buf + pos);
    pos += 4U;
    attr.uid = p9_get_u32(buf + pos);
    pos += 4U;
    attr.gid = p9_get_u32(buf + pos);
    pos += 4U;
    attr.nlink = p9_get_u64(buf + pos);
    pos += 8U;
    attr.rdev = p9_get_u64(buf + pos);
    pos += 8U;
    attr.size = p9_get_u64(buf + pos);
    pos += 8U;
    attr.blksize = p9_get_u64(buf + pos);
    pos += 8U;
    attr.blocks = p9_get_u64(buf + pos);
    pos += 8U;
    attr.atime_sec = p9_get_u64(buf + pos);
    pos += 8U;
    attr.atime_nsec = p9_get_u64(buf + pos);
    pos += 8U;
    attr.mtime_sec = p9_get_u64(buf + pos);
    pos += 8U;
    attr.mtime_nsec = p9_get_u64(buf + pos);
    pos += 8U;
    attr.ctime_sec = p9_get_u64(buf + pos);
    pos += 8U;
    attr.ctime_nsec = p9_get_u64(buf + pos);
    if (out != NULL) {
        *out = attr;
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rstatfs(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct micros_p9_statfs *out, uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, MICROS_P9_RSTATFS, expected_tag, ecode_out
    );
    uint32_t pos = MICROS_P9_HEADER_SIZE;
    struct micros_p9_statfs sf;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len != MICROS_P9_HEADER_SIZE + 60U) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    sf.type = p9_get_u32(buf + pos);
    pos += 4U;
    sf.bsize = p9_get_u32(buf + pos);
    pos += 4U;
    sf.blocks = p9_get_u64(buf + pos);
    pos += 8U;
    sf.bfree = p9_get_u64(buf + pos);
    pos += 8U;
    sf.bavail = p9_get_u64(buf + pos);
    pos += 8U;
    sf.files = p9_get_u64(buf + pos);
    pos += 8U;
    sf.ffree = p9_get_u64(buf + pos);
    pos += 8U;
    sf.fsid = p9_get_u64(buf + pos);
    pos += 8U;
    sf.namelen = p9_get_u32(buf + pos);
    if (out != NULL) {
        *out = sf;
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rread_or_rreaddir(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    const uint8_t **data_out, uint32_t *count_out, uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, expected_type, expected_tag, ecode_out
    );
    uint32_t count;

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len < MICROS_P9_HEADER_SIZE + 4U) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    count = p9_get_u32(buf + MICROS_P9_HEADER_SIZE);
    if (count > len - (MICROS_P9_HEADER_SIZE + 4U)
        || count != len - (MICROS_P9_HEADER_SIZE + 4U)) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    if (data_out != NULL) {
        *data_out = buf + MICROS_P9_HEADER_SIZE + 4U;
    }
    if (count_out != NULL) {
        *count_out = count;
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_rwrite(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    uint32_t *count_out, uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, MICROS_P9_RWRITE, expected_tag, ecode_out
    );

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len != MICROS_P9_HEADER_SIZE + 4U) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    if (count_out != NULL) {
        *count_out = p9_get_u32(buf + MICROS_P9_HEADER_SIZE);
    }
    return MICROS_P9_DECODE_OK;
}

enum micros_p9_decode_status micros_p9_decode_empty_reply(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    uint32_t *ecode_out
)
{
    enum micros_p9_decode_status st = p9_check_reply_header(
        buf, len, expected_type, expected_tag, ecode_out
    );

    if (st != MICROS_P9_DECODE_OK) {
        return st;
    }
    if (len != MICROS_P9_HEADER_SIZE) {
        return MICROS_P9_DECODE_MALFORMED;
    }
    return MICROS_P9_DECODE_OK;
}

bool micros_p9_readdir_next(
    const uint8_t *data, uint32_t data_len, uint32_t *cursor,
    struct micros_p9_dirent_view *entry_out
)
{
    uint32_t pos;
    struct micros_p9_dirent_view ev;

    if (data == NULL || cursor == NULL || entry_out == NULL || *cursor >= data_len) {
        return false;
    }
    pos = *cursor;
    /* Entry header: qid[13] + offset[8] + type[1] + name_len[2] = 24 bytes */
    if (24U > data_len - pos) {
        return false;
    }
    if (!p9_read_qid(data, data_len, &pos, &ev.qid)) {
        return false;
    }
    ev.offset = p9_get_u64(data + pos);
    pos += 8U;
    ev.type = data[pos++];
    ev.name_len = p9_get_u16(data + pos);
    pos += 2U;
    if ((uint32_t)ev.name_len > data_len - pos) {
        return false;
    }
    ev.name = data + pos;
    pos += ev.name_len;
    *cursor = pos;
    *entry_out = ev;
    return true;
}
