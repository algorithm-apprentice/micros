#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/p9_wire.h"

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, (uint32_t)v);
    put_u32(p + 4, (uint32_t)(v >> 32));
}

static void put_qid(uint8_t *p, uint8_t type, uint32_t ver, uint64_t path)
{
    p[0] = type;
    put_u32(p + 1, ver);
    put_u64(p + 5, path);
}

static bool test_encode_requests(void)
{
    uint8_t buf[256];
    uint32_t n;

    n = micros_p9_encode_tversion(buf, sizeof(buf), MICROS_P9_NOTAG, 8192U, "9P2000.L");
    if (n != 21U || buf[4] != MICROS_P9_TVERSION
        || memcmp(buf + 13, "9P2000.L", 8) != 0) {
        return false;
    }
    /* Buffer too small must return 0 */
    if (micros_p9_encode_tversion(buf, 20U, MICROS_P9_NOTAG, 8192U, "9P2000.L") != 0U) {
        return false;
    }

    n = micros_p9_encode_tattach(buf, sizeof(buf), 1U, 1U, MICROS_P9_NOFID, "", "", 0U);
    if (n != 7U + 4U + 4U + 2U + 2U + 4U || buf[4] != MICROS_P9_TATTACH) {
        return false;
    }

    struct micros_p9_str_slice elems[2] = {
        {(const uint8_t *)"sub", 3U},
        {(const uint8_t *)"file.txt", 8U},
    };
    n = micros_p9_encode_twalk(buf, sizeof(buf), 2U, 1U, 2U, elems, 2U);
    if (n != 7U + 4U + 4U + 2U + (2U + 3U) + (2U + 8U) || buf[4] != MICROS_P9_TWALK) {
        return false;
    }
    /* Clone walk (nwname == 0) */
    n = micros_p9_encode_twalk(buf, sizeof(buf), 3U, 1U, 3U, NULL, 0U);
    if (n != 17U) {
        return false;
    }
    /* Too many walk elements */
    if (micros_p9_encode_twalk(buf, sizeof(buf), 3U, 1U, 3U, elems, MICROS_P9_MAX_WELEM + 1U) != 0U) {
        return false;
    }

    n = micros_p9_encode_tlcreate(
        buf, sizeof(buf), 4U, 2U, (const uint8_t *)"a.c", 3U, MICROS_P9_O_RDWR, 0644U, 0U
    );
    if (n != 7U + 4U + 2U + 3U + 12U || buf[4] != MICROS_P9_TLCREATE) {
        return false;
    }

    n = micros_p9_encode_tmkdir(buf, sizeof(buf), 5U, 1U, (const uint8_t *)"dir", 3U, 0755U, 0U);
    if (n != 7U + 4U + 2U + 3U + 8U || buf[4] != MICROS_P9_TMKDIR) {
        return false;
    }

    n = micros_p9_encode_tsymlink(
        buf, sizeof(buf), 6U, 1U,
        (const uint8_t *)"lnk", 3U, (const uint8_t *)"target", 6U, 0U
    );
    if (n != 7U + 4U + 5U + 8U + 4U || buf[4] != MICROS_P9_TSYMLINK) {
        return false;
    }

    n = micros_p9_encode_tlink(buf, sizeof(buf), 7U, 1U, 2U, (const uint8_t *)"hl", 2U);
    if (n != 7U + 8U + 4U || buf[4] != MICROS_P9_TLINK) {
        return false;
    }

    struct micros_p9_setattr sa = {
        .valid = MICROS_P9_SETATTR_MODE | MICROS_P9_SETATTR_SIZE,
        .mode = 0600U,
        .size = 42U,
    };
    n = micros_p9_encode_tsetattr(buf, sizeof(buf), 8U, 2U, &sa);
    if (n != 67U || buf[4] != MICROS_P9_TSETATTR) {
        return false;
    }

    n = micros_p9_encode_twrite(
        buf, sizeof(buf), 9U, 2U, 128U, (const uint8_t *)"hello", 5U
    );
    if (n != 28U || memcmp(buf + 23U, "hello", 5U) != 0) {
        return false;
    }

    n = micros_p9_encode_trenameat(
        buf, sizeof(buf), 10U, 1U, (const uint8_t *)"old", 3U, 2U, (const uint8_t *)"new", 3U
    );
    if (n != 7U + 4U + 5U + 4U + 5U || buf[4] != MICROS_P9_TRENAMEAT) {
        return false;
    }

    n = micros_p9_encode_tunlinkat(
        buf, sizeof(buf), 11U, 1U, (const uint8_t *)"d", 1U, MICROS_P9_AT_REMOVEDIR
    );
    if (n != 7U + 4U + 3U + 4U || buf[4] != MICROS_P9_TUNLINKAT) {
        return false;
    }

    if (micros_p9_encode_tgetattr(buf, sizeof(buf), 12U, 1U, MICROS_P9_GETATTR_BASIC) != 19U
        || micros_p9_encode_tstatfs(buf, sizeof(buf), 13U, 1U) != 11U
        || micros_p9_encode_treadlink(buf, sizeof(buf), 14U, 2U) != 11U
        || micros_p9_encode_tfsync(buf, sizeof(buf), 15U, 2U, 0U) != 15U
        || micros_p9_encode_tclunk(buf, sizeof(buf), 16U, 2U) != 11U) {
        return false;
    }
    return true;
}

static bool test_decode_replies_and_adversarial(void)
{
    uint8_t buf[256];
    uint32_t ecode = 0U;

    /* Rversion */
    put_u32(buf, 21U);
    buf[4] = MICROS_P9_RVERSION;
    put_u16(buf + 5, MICROS_P9_NOTAG);
    put_u32(buf + 7, 8192U);
    put_u16(buf + 11, 8U);
    memcpy(buf + 13, "9P2000.L", 8U);

    uint32_t msize = 0U;
    const uint8_t *ver = NULL;
    uint16_t vlen = 0U;
    if (micros_p9_decode_rversion(buf, 21U, MICROS_P9_NOTAG, &msize, &ver, &vlen, &ecode)
        != MICROS_P9_DECODE_OK
        || msize != 8192U || vlen != 8U || memcmp(ver, "9P2000.L", 8U) != 0) {
        return false;
    }
    /* Wrong tag rejected */
    if (micros_p9_decode_rversion(buf, 21U, 1U, &msize, &ver, &vlen, &ecode)
        != MICROS_P9_DECODE_MALFORMED) {
        return false;
    }
    /* Size mismatch rejected */
    if (micros_p9_decode_rversion(buf, 20U, MICROS_P9_NOTAG, &msize, &ver, &vlen, &ecode)
        != MICROS_P9_DECODE_MALFORMED) {
        return false;
    }

    /* Rlerror */
    put_u32(buf, 11U);
    buf[4] = MICROS_P9_RLERROR;
    put_u16(buf + 5, 7U);
    put_u32(buf + 7, MICROS_P9_ENOENT);
    if (micros_p9_decode_empty_reply(buf, 11U, MICROS_P9_RCLUNK, 7U, &ecode)
        != MICROS_P9_DECODE_RLERROR || ecode != MICROS_P9_ENOENT) {
        return false;
    }
    /* Malformed Rlerror (wrong length) */
    put_u32(buf, 10U);
    if (micros_p9_decode_empty_reply(buf, 10U, MICROS_P9_RCLUNK, 7U, &ecode)
        != MICROS_P9_DECODE_MALFORMED) {
        return false;
    }

    /* Rgetattr (160 bytes exact) */
    memset(buf, 0, sizeof(buf));
    put_u32(buf, 160U);
    buf[4] = MICROS_P9_RGETATTR;
    put_u16(buf + 5, 9U);
    put_u64(buf + 7, MICROS_P9_GETATTR_BASIC);
    put_qid(buf + 15, MICROS_P9_QTFILE, 3U, UINT64_C(0x123456789abcdef0));
    put_u32(buf + 28, 0100644U);
    put_u32(buf + 32, 1000U);
    put_u32(buf + 36, 1001U);
    put_u64(buf + 40, 2U); /* nlink */
    put_u64(buf + 56, 4096U); /* size */
    put_u64(buf + 80, 1700000001U); /* atime_sec */
    put_u64(buf + 96, 1700000002U); /* mtime_sec */
    put_u64(buf + 112, 1700000003U); /* ctime_sec */

    struct micros_p9_getattr ga;
    if (micros_p9_decode_rgetattr(buf, 160U, 9U, &ga, &ecode) != MICROS_P9_DECODE_OK
        || ga.qid.path != UINT64_C(0x123456789abcdef0)
        || ga.mode != 0100644U || ga.uid != 1000U || ga.gid != 1001U
        || ga.nlink != 2U || ga.size != 4096U
        || ga.atime_sec != 1700000001U || ga.mtime_sec != 1700000002U
        || ga.ctime_sec != 1700000003U) {
        return false;
    }

    /* Rstatfs (67 bytes exact) */
    memset(buf, 0, sizeof(buf));
    put_u32(buf, 67U);
    buf[4] = MICROS_P9_RSTATFS;
    put_u16(buf + 5, 10U);
    put_u32(buf + 7, 0x01021997U);
    put_u32(buf + 11, 4096U);
    put_u64(buf + 15, 10000U);
    put_u64(buf + 23, 8000U);
    put_u64(buf + 31, 7500U);
    put_u64(buf + 39, 5000U);
    put_u64(buf + 47, 4500U);
    put_u64(buf + 55, 0xdeadbeefU);
    put_u32(buf + 63, 255U);

    struct micros_p9_statfs sf;
    if (micros_p9_decode_rstatfs(buf, 67U, 10U, &sf, &ecode) != MICROS_P9_DECODE_OK
        || sf.bsize != 4096U || sf.blocks != 10000U || sf.bavail != 7500U
        || sf.namelen != 255U) {
        return false;
    }

    /* Rreaddir + entry iterator */
    uint8_t ddata[128];
    uint32_t dpos = 0U;
    put_qid(ddata + dpos, MICROS_P9_QTDIR, 0U, 100U);
    put_u64(ddata + dpos + 13U, 11U);
    ddata[dpos + 21U] = MICROS_P9_DT_DIR;
    put_u16(ddata + dpos + 22U, 1U);
    ddata[dpos + 24U] = '.';
    dpos += 25U;

    put_qid(ddata + dpos, MICROS_P9_QTFILE, 1U, 200U);
    put_u64(ddata + dpos + 13U, 0x7fffffffffffffffULL);
    ddata[dpos + 21U] = MICROS_P9_DT_REG;
    put_u16(ddata + dpos + 22U, 5U);
    memcpy(ddata + dpos + 24U, "hello", 5U);
    dpos += 29U;

    put_u32(buf, 11U + dpos);
    buf[4] = MICROS_P9_RREADDIR;
    put_u16(buf + 5, 11U);
    put_u32(buf + 7, dpos);
    memcpy(buf + 11U, ddata, dpos);

    const uint8_t *out_data = NULL;
    uint32_t out_cnt = 0U;
    if (micros_p9_decode_rread_or_rreaddir(
            buf, 11U + dpos, MICROS_P9_RREADDIR, 11U, &out_data, &out_cnt, &ecode
        ) != MICROS_P9_DECODE_OK || out_cnt != dpos) {
        return false;
    }
    uint32_t cur = 0U;
    struct micros_p9_dirent_view ev;
    if (!micros_p9_readdir_next(out_data, out_cnt, &cur, &ev)
        || ev.qid.path != 100U || ev.offset != 11U || ev.type != MICROS_P9_DT_DIR
        || ev.name_len != 1U || ev.name[0] != '.') {
        return false;
    }
    if (!micros_p9_readdir_next(out_data, out_cnt, &cur, &ev)
        || ev.qid.path != 200U || ev.offset != 0x7fffffffffffffffULL
        || ev.type != MICROS_P9_DT_REG || ev.name_len != 5U
        || memcmp(ev.name, "hello", 5U) != 0) {
        return false;
    }
    if (micros_p9_readdir_next(out_data, out_cnt, &cur, &ev) || cur != out_cnt) {
        return false;
    }
    /* Truncated dirent rejected cleanly */
    cur = 0U;
    if (micros_p9_readdir_next(out_data, out_cnt - 1U, &cur, &ev)
        && micros_p9_readdir_next(out_data, out_cnt - 1U, &cur, &ev)) {
        return false;
    }
    return true;
}

int main(void)
{
    if (!test_encode_requests()) {
        fprintf(stderr, "FAIL: test_encode_requests\n");
        return 1;
    }
    if (!test_decode_replies_and_adversarial()) {
        fprintf(stderr, "FAIL: test_decode_replies_and_adversarial\n");
        return 1;
    }
    printf("p9-wire: all tests passed\n");
    return 0;
}
