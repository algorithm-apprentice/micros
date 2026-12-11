#include "user/posix_tool_utils/tu_core.h"

#include <stdlib.h>
#include <string.h>

/* ---------- IEEE 802.3 CRC-32 ---------- */

uint32_t tu_crc32(const uint8_t *data, size_t len)
{
    static uint32_t tbl[256];
    static bool ready = false;

    if (!ready) {
        for (uint32_t i = 0U; i < 256U; ++i) {
            uint32_t c = i;

            for (int k = 0; k < 8; ++k) {
                c = (c & 1U) != 0U ? (UINT32_C(0xedb88320) ^ (c >> 1)) : (c >> 1);
            }
            tbl[i] = c;
        }
        ready = true;
    }
    uint32_t crc = UINT32_C(0xffffffff);

    for (size_t i = 0U; i < len; ++i) {
        crc = tbl[(crc ^ data[i]) & 0xffU] ^ (crc >> 8);
    }
    return crc ^ UINT32_C(0xffffffff);
}

/* ---------- RFC 1951 Length, Distance & Code-Length Tables ---------- */

static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
static const uint8_t cl_order[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

/* ---------- RFC 1951 DEFLATE Decompressor ---------- */

struct bit_reader {
    const uint8_t *in;
    size_t len;
    size_t pos;
    uint32_t bitbuf;
    int bitcnt;
};

static int br_bits(struct bit_reader *br, int n)
{
    while (br->bitcnt < n) {
        if (br->pos >= br->len) {
            return -1;
        }
        br->bitbuf |= (uint32_t)br->in[br->pos++] << (unsigned)br->bitcnt;
        br->bitcnt += 8;
    }
    uint32_t v = br->bitbuf & ((UINT32_C(1) << (unsigned)n) - 1U);

    br->bitbuf >>= (unsigned)n;
    br->bitcnt -= n;
    return (int)v;
}

static void br_align_byte(struct bit_reader *br)
{
    int drop = br->bitcnt & 7;

    if (drop > 0) {
        br->bitbuf >>= (unsigned)drop;
        br->bitcnt -= drop;
    }
}

static int br_read_aligned_u16(struct bit_reader *br)
{
    int lo = br_bits(br, 8);
    int hi = br_bits(br, 8);

    if (lo < 0 || hi < 0) {
        return -1;
    }
    return lo | (hi << 8);
}

struct huff_dec {
    uint16_t count[16];
    uint16_t sym[288];
};

static bool huff_dec_build(
    struct huff_dec *h,
    const uint8_t *lens,
    int nsyms,
    bool allow_empty,
    bool allow_single
)
{
    uint16_t offs[16];
    int total = 0;

    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < nsyms; ++i) {
        if (lens[i] > 15U) {
            return false;
        }
        if (lens[i] > 0U) {
            ++h->count[lens[i]];
            ++total;
        }
    }
    if (total == 0) {
        return allow_empty;
    }
    int left = 1;

    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= (int)h->count[len];
        if (left < 0) {
            return false; /* oversubscribed */
        }
    }
    if (left > 0) {
        /* RFC 1951 permits a single-symbol code of length 1 (left == 1 << 14). */
        if (!(allow_single && total == 1 && h->count[1] == 1U)) {
            return false;
        }
    }
    offs[1] = 0U;
    for (int len = 1; len < 15; ++len) {
        offs[len + 1] = (uint16_t)(offs[len] + h->count[len]);
    }
    for (int s = 0; s < nsyms; ++s) {
        if (lens[s] > 0U) {
            h->sym[offs[lens[s]]++] = (uint16_t)s;
        }
    }
    return true;
}

static int huff_decode(struct bit_reader *br, const struct huff_dec *h)
{
    int code = 0;
    int first = 0;
    int idx = 0;

    for (int len = 1; len <= 15; ++len) {
        int b = br_bits(br, 1);

        if (b < 0) {
            return -1;
        }
        code |= b;
        int cnt = (int)h->count[len];

        if (code - cnt < first) {
            return (int)h->sym[idx + (code - first)];
        }
        idx += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

struct inf_state {
    struct huff_dec lit_h;
    struct huff_dec dist_h;
    struct huff_dec cl_h;
    uint8_t lens[288 + 32];
};

static bool inf_build_fixed(struct inf_state *st)
{
    for (int i = 0; i <= 143; ++i) st->lens[i] = 8U;
    for (int i = 144; i <= 255; ++i) st->lens[i] = 9U;
    for (int i = 256; i <= 279; ++i) st->lens[i] = 7U;
    for (int i = 280; i <= 287; ++i) st->lens[i] = 8U;
    if (!huff_dec_build(&st->lit_h, st->lens, 288, false, false)) {
        return false;
    }
    for (int i = 0; i < 32; ++i) st->lens[i] = 5U;
    return huff_dec_build(&st->dist_h, st->lens, 32, false, false);
}

static bool inf_read_dynamic(struct bit_reader *br, struct inf_state *st)
{
    int hlit = br_bits(br, 5);
    int hdist = br_bits(br, 5);
    int hclen = br_bits(br, 4);

    if (hlit < 0 || hdist < 0 || hclen < 0) {
        return false;
    }
    hlit += 257;
    hdist += 1;
    hclen += 4;
    if (hlit > 286 || hdist > 32) {
        return false;
    }
    uint8_t cl_lens[19];

    memset(cl_lens, 0, sizeof(cl_lens));
    for (int i = 0; i < hclen; ++i) {
        int v = br_bits(br, 3);

        if (v < 0) {
            return false;
        }
        cl_lens[cl_order[i]] = (uint8_t)v;
    }
    if (!huff_dec_build(&st->cl_h, cl_lens, 19, false, false)) {
        return false;
    }
    int total = hlit + hdist;
    int idx = 0;

    while (idx < total) {
        int sym = huff_decode(br, &st->cl_h);

        if (sym < 0) {
            return false;
        }
        if (sym < 16) {
            st->lens[idx++] = (uint8_t)sym;
        } else if (sym == 16) {
            int rep = br_bits(br, 2);

            if (rep < 0 || idx == 0) {
                return false;
            }
            rep += 3;
            uint8_t prev = st->lens[idx - 1];

            if (idx + rep > total) {
                return false;
            }
            for (int r = 0; r < rep; ++r) {
                st->lens[idx++] = prev;
            }
        } else if (sym == 17) {
            int rep = br_bits(br, 3);

            if (rep < 0) {
                return false;
            }
            rep += 3;
            if (idx + rep > total) {
                return false;
            }
            for (int r = 0; r < rep; ++r) {
                st->lens[idx++] = 0U;
            }
        } else if (sym == 18) {
            int rep = br_bits(br, 7);

            if (rep < 0) {
                return false;
            }
            rep += 11;
            if (idx + rep > total) {
                return false;
            }
            for (int r = 0; r < rep; ++r) {
                st->lens[idx++] = 0U;
            }
        } else {
            return false;
        }
    }
    if (st->lens[256] == 0U) {
        return false; /* EOB symbol 256 must have non-zero code length */
    }
    if (!huff_dec_build(&st->lit_h, st->lens, hlit, false, true)) {
        return false;
    }
    return huff_dec_build(&st->dist_h, st->lens + hlit, hdist, true, true);
}

static bool inf_decode_codes(
    struct bit_reader *br,
    const struct inf_state *st,
    struct tu_buf *out,
    size_t out_start,
    size_t max_out
)
{
    for (;;) {
        int sym = huff_decode(br, &st->lit_h);

        if (sym < 0) {
            return false;
        }
        if (sym < 256) {
            if (out->len >= max_out || !tu_buf_putc(out, (uint8_t)sym)) {
                return false;
            }
            continue;
        }
        if (sym == 256) {
            return true;
        }
        if (sym > 285) {
            return false;
        }
        int li = sym - 257;
        int lex = len_extra[li] > 0U ? br_bits(br, (int)len_extra[li]) : 0;

        if (lex < 0) {
            return false;
        }
        size_t match_len = (size_t)len_base[li] + (size_t)lex;
        int dsym = huff_decode(br, &st->dist_h);

        if (dsym < 0 || dsym >= 30) {
            return false;
        }
        int dex = dist_extra[dsym] > 0U ? br_bits(br, (int)dist_extra[dsym]) : 0;

        if (dex < 0) {
            return false;
        }
        size_t dist = (size_t)dist_base[dsym] + (size_t)dex;

        if (dist == 0U || dist > (out->len - out_start) || match_len > max_out - out->len) {
            return false;
        }
        if (!tu_buf_reserve(out, match_len)) {
            return false;
        }
        /* Byte-by-byte copy handles overlapping RLE distances (dist < match_len). */
        for (size_t k = 0U; k < match_len; ++k) {
            out->data[out->len] = out->data[out->len - dist];
            ++out->len;
        }
    }
}

bool tu_deflate_decompress(
    const uint8_t *in,
    size_t in_len,
    size_t *in_consumed_out,
    struct tu_buf *out,
    size_t max_out
)
{
    if (out == NULL || out->len > max_out) {
        return false;
    }
    struct inf_state *st = (struct inf_state *)calloc(1U, sizeof(*st));

    if (st == NULL) {
        return false;
    }
    size_t out_start = out->len;
    struct bit_reader br = {.in = in, .len = in_len, .pos = 0U, .bitbuf = 0U, .bitcnt = 0};
    bool ok = true;

    for (;;) {
        int bfinal = br_bits(&br, 1);
        int btype = br_bits(&br, 2);

        if (bfinal < 0 || btype < 0) {
            ok = false;
            break;
        }
        if (btype == 0) {
            br_align_byte(&br);
            int blen = br_read_aligned_u16(&br);
            int bnlen = br_read_aligned_u16(&br);

            if (blen < 0 || bnlen < 0 || ((blen ^ 0xffff) != bnlen)) {
                ok = false;
                break;
            }
            /* Rewind any full unread bytes still sitting in bitbuf back to br.pos. */
            while (br.bitcnt >= 8) {
                --br.pos;
                br.bitcnt -= 8;
            }
            br.bitbuf = 0U;
            br.bitcnt = 0;
            if ((size_t)blen > br.len - br.pos || (size_t)blen > max_out - out->len) {
                ok = false;
                break;
            }
            if ((size_t)blen > 0U && !tu_buf_append(out, br.in + br.pos, (size_t)blen)) {
                ok = false;
                break;
            }
            br.pos += (size_t)blen;
        } else if (btype == 1) {
            if (!inf_build_fixed(st) || !inf_decode_codes(&br, st, out, out_start, max_out)) {
                ok = false;
                break;
            }
        } else if (btype == 2) {
            if (!inf_read_dynamic(&br, st) || !inf_decode_codes(&br, st, out, out_start, max_out)) {
                ok = false;
                break;
            }
        } else {
            ok = false;
            break;
        }
        if (bfinal != 0) {
            break;
        }
    }
    if (ok && in_consumed_out != NULL) {
        br_align_byte(&br);
        while (br.bitcnt >= 8) {
            --br.pos;
            br.bitcnt -= 8;
        }
        *in_consumed_out = br.pos;
    }
    free(st);
    return ok;
}

/* ---------- RFC 1951 DEFLATE Compressor ---------- */

enum {
    DEF_WIN_SIZE = 32768,
    DEF_WIN_MASK = 32767,
    DEF_HASH_SIZE = 4096,
    DEF_HASH_MASK = 4095,
    DEF_MAX_MATCH = 258,
    DEF_BLOCK_TOKENS = 16384,
};

struct bit_writer {
    struct tu_buf *out;
    uint32_t bitbuf;
    int bitcnt;
    bool failed;
};

static void bw_bits(struct bit_writer *bw, uint32_t val, int n)
{
    if (bw->failed) {
        return;
    }
    bw->bitbuf |= (val & ((UINT32_C(1) << (unsigned)n) - 1U)) << (unsigned)bw->bitcnt;
    bw->bitcnt += n;
    while (bw->bitcnt >= 8) {
        if (!tu_buf_putc(bw->out, (uint8_t)(bw->bitbuf & 0xffU))) {
            bw->failed = true;
            return;
        }
        bw->bitbuf >>= 8;
        bw->bitcnt -= 8;
    }
}

static void bw_flush_byte(struct bit_writer *bw)
{
    if (bw->failed) {
        return;
    }
    if (bw->bitcnt > 0) {
        if (!tu_buf_putc(bw->out, (uint8_t)(bw->bitbuf & 0xffU))) {
            bw->failed = true;
            return;
        }
        bw->bitbuf = 0U;
        bw->bitcnt = 0;
    }
}

static uint16_t bit_reverse(uint16_t code, int len)
{
    uint16_t rev = 0U;

    for (int i = 0; i < len; ++i) {
        rev = (uint16_t)((rev << 1) | (code & 1U));
        code >>= 1;
    }
    return rev;
}

static void build_canonical_codes(const uint8_t *lens, int nsyms, uint16_t *codes_out)
{
    uint16_t bl_count[16];
    uint16_t next_code[16];

    memset(bl_count, 0, sizeof(bl_count));
    for (int i = 0; i < nsyms; ++i) {
        if (lens[i] > 0U && lens[i] <= 15U) {
            ++bl_count[lens[i]];
        }
    }
    uint16_t code = 0U;

    next_code[0] = 0U;
    for (int b = 1; b <= 15; ++b) {
        code = (uint16_t)((code + bl_count[b - 1]) << 1);
        next_code[b] = code;
    }
    for (int i = 0; i < nsyms; ++i) {
        uint8_t l = lens[i];

        if (l > 0U) {
            codes_out[i] = bit_reverse(next_code[l]++, (int)l);
        } else {
            codes_out[i] = 0U;
        }
    }
}

/* Length-limited canonical Huffman bit lengths with exact Kraft-sum balancing. */
struct huff_node {
    uint32_t freq;
    int16_t sym;
    int16_t left;
    int16_t right;
    int16_t depth;
};

struct huff_work {
    struct huff_node nodes[288 * 2];
    int16_t active[288];
    int16_t order[288];
};

static void build_huff_lengths(
    struct huff_work *w,
    const uint32_t *freqs,
    int nsyms,
    int max_bits,
    uint8_t *lens_out
)
{
    memset(lens_out, 0, (size_t)nsyms);
    int n_act = 0;

    for (int i = 0; i < nsyms; ++i) {
        if (freqs[i] > 0U) {
            w->nodes[n_act] = (struct huff_node){
                .freq = freqs[i], .sym = (int16_t)i, .left = -1, .right = -1, .depth = 0
            };
            w->active[n_act] = (int16_t)n_act;
            w->order[n_act] = (int16_t)i;
            ++n_act;
        }
    }
    if (n_act == 0) {
        return;
    }
    if (n_act == 1) {
        lens_out[w->order[0]] = 1U;
        return;
    }

    int pool_n = n_act;
    int next_node = n_act;

    while (pool_n > 1) {
        int m1 = 0;

        for (int i = 1; i < pool_n; ++i) {
            if (w->nodes[w->active[i]].freq < w->nodes[w->active[m1]].freq) {
                m1 = i;
            }
        }
        int16_t n1 = w->active[m1];

        w->active[m1] = w->active[--pool_n];

        int m2 = 0;

        for (int i = 1; i < pool_n; ++i) {
            if (w->nodes[w->active[i]].freq < w->nodes[w->active[m2]].freq) {
                m2 = i;
            }
        }
        int16_t n2 = w->active[m2];

        w->nodes[next_node] = (struct huff_node){
            .freq = w->nodes[n1].freq + w->nodes[n2].freq,
            .sym = -1,
            .left = n1,
            .right = n2,
            .depth = 0
        };
        w->active[m2] = (int16_t)next_node;
        ++next_node;
    }

    /* Propagate depths top-down from the root (next_node - 1). */
    for (int i = next_node - 1; i >= n_act; --i) {
        int16_t d = (int16_t)(w->nodes[i].depth + 1);

        w->nodes[w->nodes[i].left].depth = d;
        w->nodes[w->nodes[i].right].depth = d;
    }

    uint16_t bl_count[16];

    memset(bl_count, 0, sizeof(bl_count));
    for (int i = 0; i < n_act; ++i) {
        int d = w->nodes[i].depth;

        if (d > max_bits) {
            d = max_bits;
        }
        ++bl_count[d];
    }

    uint32_t target = UINT32_C(1) << (unsigned)max_bits;
    uint32_t kraft = 0U;

    for (int b = 1; b <= max_bits; ++b) {
        kraft += (uint32_t)bl_count[b] << (unsigned)(max_bits - b);
    }
    while (kraft > target) {
        int b = max_bits - 1;

        while (b > 0 && bl_count[b] == 0U) {
            --b;
        }
        if (b <= 0 || bl_count[max_bits] == 0U) {
            break;
        }
        --bl_count[b];
        bl_count[b + 1] = (uint16_t)(bl_count[b + 1] + 2U);
        --bl_count[max_bits];
        --kraft;
    }

    /* Sort active symbols by frequency descending so higher frequencies get shorter codes. */
    for (int i = 1; i < n_act; ++i) {
        int16_t key = w->order[i];
        uint32_t kf = freqs[key];
        int j = i - 1;

        while (j >= 0 && freqs[w->order[j]] < kf) {
            w->order[j + 1] = w->order[j];
            --j;
        }
        w->order[j + 1] = key;
    }
    int pos = 0;

    for (int b = 1; b <= max_bits; ++b) {
        for (uint16_t k = 0U; k < bl_count[b]; ++k) {
            lens_out[w->order[pos++]] = (uint8_t)b;
        }
    }
}

struct lz_tok {
    uint16_t lit_len; /* literal 0..255 if dist == 0, else match length 3..258 */
    uint16_t dist;    /* 0 for literal, 1..32768 for match */
};

struct rle_item {
    uint8_t sym;
    uint8_t extra;
};

struct def_state {
    int32_t head[DEF_HASH_SIZE];
    int32_t prev[DEF_WIN_SIZE];
    struct lz_tok toks[DEF_BLOCK_TOKENS];
    uint32_t lit_freq[286];
    uint32_t dist_freq[30];
    uint32_t cl_freq[19];
    uint8_t dyn_lit_len[286];
    uint8_t dyn_dist_len[30];
    uint8_t cl_len[19];
    uint16_t dyn_lit_code[286];
    uint16_t dyn_dist_code[30];
    uint16_t cl_code[19];
    uint8_t fix_lit_len[288];
    uint16_t fix_lit_code[288];
    uint8_t fix_dist_len[32];
    uint16_t fix_dist_code[32];
    uint8_t combined_len[286 + 30];
    struct rle_item rle[286 + 30];
    struct huff_work hw;
};

static int length_to_code(int len)
{
    for (int i = 0; i < 29; ++i) {
        int max_l = (i == 28) ? 258 : ((int)len_base[i + 1] - 1);

        if (len <= max_l) {
            return i;
        }
    }
    return 28;
}

static int dist_to_code(int dist)
{
    for (int i = 0; i < 30; ++i) {
        int max_d = (i == 29) ? 32768 : ((int)dist_base[i + 1] - 1);

        if (dist <= max_d) {
            return i;
        }
    }
    return 29;
}

static size_t rle_encode_lens(const uint8_t *lens, int count, struct rle_item *out, uint32_t *cl_freq)
{
    size_t n = 0U;
    int i = 0;

    memset(cl_freq, 0, 19U * sizeof(*cl_freq));
    while (i < count) {
        uint8_t v = lens[i];
        int total_run = 1;

        while (i + total_run < count && lens[i + total_run] == v) {
            ++total_run;
        }
        int run = total_run;

        if (v == 0U) {
            while (run >= 11) {
                int take = run > 138 ? 138 : run;

                out[n++] = (struct rle_item){.sym = 18U, .extra = (uint8_t)(take - 11)};
                ++cl_freq[18];
                run -= take;
            }
            if (run >= 3) {
                out[n++] = (struct rle_item){.sym = 17U, .extra = (uint8_t)(run - 3)};
                ++cl_freq[17];
                run = 0;
            }
            while (run > 0) {
                out[n++] = (struct rle_item){.sym = 0U, .extra = 0U};
                ++cl_freq[0];
                --run;
            }
        } else {
            out[n++] = (struct rle_item){.sym = v, .extra = 0U};
            ++cl_freq[v];
            --run;
            while (run >= 3) {
                int take = run > 6 ? 6 : run;

                out[n++] = (struct rle_item){.sym = 16U, .extra = (uint8_t)(take - 3)};
                ++cl_freq[16];
                run -= take;
            }
            while (run > 0) {
                out[n++] = (struct rle_item){.sym = v, .extra = 0U};
                ++cl_freq[v];
                --run;
            }
        }
        i += total_run;
    }
    return n;
}

static uint64_t calc_tree_payload_bits(
    const struct def_state *st,
    const uint8_t *lit_l,
    const uint8_t *dist_l
)
{
    uint64_t bits = 0U;

    for (int i = 0; i < 286; ++i) {
        if (st->lit_freq[i] > 0U) {
            bits += (uint64_t)st->lit_freq[i] * (uint64_t)lit_l[i];
            if (i >= 257) {
                bits += (uint64_t)st->lit_freq[i] * (uint64_t)len_extra[i - 257];
            }
        }
    }
    for (int i = 0; i < 30; ++i) {
        if (st->dist_freq[i] > 0U) {
            bits += (uint64_t)st->dist_freq[i] * ((uint64_t)dist_l[i] + (uint64_t)dist_extra[i]);
        }
    }
    return bits;
}

static void emit_stored_blocks(
    struct bit_writer *bw,
    const uint8_t *raw,
    size_t raw_len,
    bool is_final
)
{
    size_t off = 0U;

    do {
        size_t chunk = raw_len - off;

        if (chunk > 65535U) {
            chunk = 65535U;
        }
        bool last = is_final && (off + chunk == raw_len);

        bw_bits(bw, last ? 1U : 0U, 1);
        bw_bits(bw, 0U, 2);
        bw_flush_byte(bw);
        if (bw->failed) {
            return;
        }
        uint8_t hdr[4];
        uint16_t l16 = (uint16_t)chunk;
        uint16_t nl16 = (uint16_t)~l16;

        tu_w16(hdr, l16);
        tu_w16(hdr + 2U, nl16);
        if (!tu_buf_append(bw->out, hdr, 4U)
            || (chunk > 0U && !tu_buf_append(bw->out, raw + off, chunk))) {
            bw->failed = true;
            return;
        }
        off += chunk;
    } while (off < raw_len);
}

static void emit_huff_tokens(
    struct bit_writer *bw,
    const struct def_state *st,
    size_t tok_cnt,
    const uint16_t *lit_c,
    const uint8_t *lit_l,
    const uint16_t *dist_c,
    const uint8_t *dist_l
)
{
    for (size_t i = 0U; i < tok_cnt; ++i) {
        if (st->toks[i].dist == 0U) {
            uint16_t lit = st->toks[i].lit_len;

            bw_bits(bw, lit_c[lit], (int)lit_l[lit]);
        } else {
            int lc = length_to_code((int)st->toks[i].lit_len);
            int lsym = 257 + lc;

            bw_bits(bw, lit_c[lsym], (int)lit_l[lsym]);
            if (len_extra[lc] > 0U) {
                bw_bits(bw, (uint32_t)(st->toks[i].lit_len - len_base[lc]), (int)len_extra[lc]);
            }
            int dc = dist_to_code((int)st->toks[i].dist);

            bw_bits(bw, dist_c[dc], (int)dist_l[dc]);
            if (dist_extra[dc] > 0U) {
                bw_bits(bw, (uint32_t)(st->toks[i].dist - dist_base[dc]), (int)dist_extra[dc]);
            }
        }
    }
    bw_bits(bw, lit_c[256], (int)lit_l[256]); /* EOB */
}

static void flush_block(
    struct bit_writer *bw,
    struct def_state *st,
    const uint8_t *raw,
    size_t raw_len,
    size_t tok_cnt,
    bool is_final
)
{
    st->lit_freq[256] = 1U;

    /* 1. Compute stored cost. */
    size_t stored_chunks = raw_len == 0U ? 1U : ((raw_len + 65534U) / 65535U);
    uint64_t stored_bits = (uint64_t)stored_chunks * (3U + 7U + 32U) + (uint64_t)raw_len * 8U;

    /* 2. Compute fixed Huffman cost. */
    uint64_t fixed_bits = 3U + calc_tree_payload_bits(st, st->fix_lit_len, st->fix_dist_len);

    /* 3. Build dynamic Huffman trees and compute dynamic cost. */
    build_huff_lengths(&st->hw, st->lit_freq, 286, 15, st->dyn_lit_len);
    build_huff_lengths(&st->hw, st->dist_freq, 30, 15, st->dyn_dist_len);

    int hlit = 286;

    while (hlit > 257 && st->dyn_lit_len[hlit - 1] == 0U) {
        --hlit;
    }
    int hdist = 30;

    while (hdist > 1 && st->dyn_dist_len[hdist - 1] == 0U) {
        --hdist;
    }
    memcpy(st->combined_len, st->dyn_lit_len, (size_t)hlit);
    memcpy(st->combined_len + hlit, st->dyn_dist_len, (size_t)hdist);
    size_t rle_n = rle_encode_lens(st->combined_len, hlit + hdist, st->rle, st->cl_freq);

    build_huff_lengths(&st->hw, st->cl_freq, 19, 7, st->cl_len);
    int hclen = 19;

    while (hclen > 4 && st->cl_len[cl_order[hclen - 1]] == 0U) {
        --hclen;
    }
    uint64_t dyn_bits = 3U + 14U + (uint64_t)hclen * 3U;

    for (size_t i = 0U; i < rle_n; ++i) {
        uint8_t s = st->rle[i].sym;

        dyn_bits += (uint64_t)st->cl_len[s];
        if (s == 16U) dyn_bits += 2U;
        else if (s == 17U) dyn_bits += 3U;
        else if (s == 18U) dyn_bits += 7U;
    }
    dyn_bits += calc_tree_payload_bits(st, st->dyn_lit_len, st->dyn_dist_len);

    /* Pick minimum-cost encoding among stored, fixed, and dynamic. */
    if (stored_bits <= fixed_bits && stored_bits <= dyn_bits) {
        emit_stored_blocks(bw, raw, raw_len, is_final);
    } else if (fixed_bits <= dyn_bits) {
        bw_bits(bw, is_final ? 1U : 0U, 1);
        bw_bits(bw, 1U, 2);
        emit_huff_tokens(
            bw, st, tok_cnt, st->fix_lit_code, st->fix_lit_len, st->fix_dist_code, st->fix_dist_len
        );
    } else {
        build_canonical_codes(st->dyn_lit_len, hlit, st->dyn_lit_code);
        build_canonical_codes(st->dyn_dist_len, hdist, st->dyn_dist_code);
        build_canonical_codes(st->cl_len, 19, st->cl_code);

        bw_bits(bw, is_final ? 1U : 0U, 1);
        bw_bits(bw, 2U, 2);
        bw_bits(bw, (uint32_t)(hlit - 257), 5);
        bw_bits(bw, (uint32_t)(hdist - 1), 5);
        bw_bits(bw, (uint32_t)(hclen - 4), 4);
        for (int i = 0; i < hclen; ++i) {
            bw_bits(bw, st->cl_len[cl_order[i]], 3);
        }
        for (size_t i = 0U; i < rle_n; ++i) {
            uint8_t s = st->rle[i].sym;

            bw_bits(bw, st->cl_code[s], (int)st->cl_len[s]);
            if (s == 16U) bw_bits(bw, st->rle[i].extra, 2);
            else if (s == 17U) bw_bits(bw, st->rle[i].extra, 3);
            else if (s == 18U) bw_bits(bw, st->rle[i].extra, 7);
        }
        emit_huff_tokens(
            bw, st, tok_cnt, st->dyn_lit_code, st->dyn_lit_len, st->dyn_dist_code, st->dyn_dist_len
        );
    }
    memset(st->lit_freq, 0, sizeof(st->lit_freq));
    memset(st->dist_freq, 0, sizeof(st->dist_freq));
}

static uint32_t lz_hash3(const uint8_t *p)
{
    return ((((uint32_t)p[0] * 31U + (uint32_t)p[1]) * 31U) + (uint32_t)p[2]) & DEF_HASH_MASK;
}

static void lz_find_match(
    const struct def_state *st,
    const uint8_t *in,
    size_t in_len,
    size_t pos,
    int max_chain,
    int *best_len_out,
    int *best_dist_out
)
{
    int best_len = 2;
    int best_dist = 0;

    if (pos + 3U > in_len) {
        *best_len_out = 0;
        *best_dist_out = 0;
        return;
    }
    uint32_t h = lz_hash3(in + pos);
    int32_t cur = st->head[h];
    int limit = max_chain;
    size_t max_l = in_len - pos;

    if (max_l > DEF_MAX_MATCH) {
        max_l = DEF_MAX_MATCH;
    }
    while (cur >= 0 && limit-- > 0) {
        size_t dist = pos - (size_t)cur;

        if (dist == 0U || dist > DEF_WIN_SIZE) {
            break;
        }
        const uint8_t *cand = in + (size_t)cur;
        const uint8_t *src = in + pos;

        if (cand[best_len] == src[best_len] && cand[0] == src[0] && cand[1] == src[1]) {
            size_t ml = 2U;

            while (ml < max_l && cand[ml] == src[ml]) {
                ++ml;
            }
            if ((int)ml > best_len) {
                best_len = (int)ml;
                best_dist = (int)dist;
                if (best_len == (int)max_l) {
                    break;
                }
            }
        }
        int32_t next = st->prev[(size_t)cur & DEF_WIN_MASK];

        if (next >= cur) {
            break;
        }
        cur = next;
    }
    *best_len_out = best_dist > 0 ? best_len : 0;
    *best_dist_out = best_dist;
}

static void lz_insert(struct def_state *st, const uint8_t *in, size_t in_len, size_t pos)
{
    if (pos + 3U > in_len) {
        return;
    }
    uint32_t h = lz_hash3(in + pos);

    st->prev[pos & DEF_WIN_MASK] = st->head[h];
    st->head[h] = (int32_t)pos;
}

bool tu_deflate_compress(const uint8_t *in, size_t in_len, int level, struct tu_buf *out)
{
    static const int chain_table[10] = {0, 4, 8, 12, 16, 24, 36, 48, 72, 112};

    if (level < 0) level = 6;
    if (level > 9) level = 9;

    struct bit_writer bw = {.out = out, .bitbuf = 0U, .bitcnt = 0, .failed = false};

    if (level == 0 || in_len == 0U || in_len > (size_t)INT32_MAX) {
        emit_stored_blocks(&bw, in, in_len, true);
        bw_flush_byte(&bw);
        return !bw.failed;
    }

    struct def_state *st = (struct def_state *)calloc(1U, sizeof(*st));

    if (st == NULL) {
        return false;
    }
    for (int i = 0; i < DEF_HASH_SIZE; ++i) st->head[i] = -1;
    for (int i = 0; i < DEF_WIN_SIZE; ++i) st->prev[i] = -1;
    for (int i = 0; i <= 143; ++i) st->fix_lit_len[i] = 8U;
    for (int i = 144; i <= 255; ++i) st->fix_lit_len[i] = 9U;
    for (int i = 256; i <= 279; ++i) st->fix_lit_len[i] = 7U;
    for (int i = 280; i <= 287; ++i) st->fix_lit_len[i] = 8U;
    build_canonical_codes(st->fix_lit_len, 288, st->fix_lit_code);
    for (int i = 0; i < 32; ++i) st->fix_dist_len[i] = 5U;
    build_canonical_codes(st->fix_dist_len, 32, st->fix_dist_code);

    int max_chain = chain_table[level];
    bool use_lazy = (level >= 4);
    size_t pos = 0U;
    size_t block_start = 0U;
    size_t tok_cnt = 0U;

    while (pos < in_len && !bw.failed) {
        int mlen = 0;
        int mdist = 0;

        lz_find_match(st, in, in_len, pos, max_chain, &mlen, &mdist);
        lz_insert(st, in, in_len, pos);

        /* Lazy evaluation: prefer a strictly longer match at pos + 1 if present. */
        if (use_lazy && mlen >= 3 && mlen < 64 && pos + 1U < in_len) {
            int nlen = 0;
            int ndist = 0;

            lz_find_match(st, in, in_len, pos + 1U, max_chain / 2 + 1, &nlen, &ndist);
            if (nlen > mlen) {
                mlen = 0;
            }
        }
        if (mlen >= 3) {
            st->toks[tok_cnt++] = (struct lz_tok){.lit_len = (uint16_t)mlen, .dist = (uint16_t)mdist};
            ++st->lit_freq[257 + length_to_code(mlen)];
            ++st->dist_freq[dist_to_code(mdist)];
            for (int k = 1; k < mlen; ++k) {
                lz_insert(st, in, in_len, pos + (size_t)k);
            }
            pos += (size_t)mlen;
        } else {
            uint8_t b = in[pos++];

            st->toks[tok_cnt++] = (struct lz_tok){.lit_len = b, .dist = 0U};
            ++st->lit_freq[b];
        }
        if (tok_cnt >= DEF_BLOCK_TOKENS || pos == in_len) {
            flush_block(&bw, st, in + block_start, pos - block_start, tok_cnt, pos == in_len);
            block_start = pos;
            tok_cnt = 0U;
        }
    }
    bw_flush_byte(&bw);
    free(st);
    return !bw.failed;
}
