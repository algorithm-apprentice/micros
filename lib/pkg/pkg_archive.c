#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "lib/pkg/pkg_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

/* ==================== Diagnostics & Helpers ==================== */

const char *pkg_strerror(enum pkg_error err)
{
    switch (err) {
    case PKG_OK: return "ok";
    case PKG_ERR_INVALID: return "invalid argument or metadata";
    case PKG_ERR_IO: return "I/O error";
    case PKG_ERR_NOENT: return "package or file not found";
    case PKG_ERR_EXIST: return "package or file already exists";
    case PKG_ERR_PERM: return "permission denied";
    case PKG_ERR_HASH: return "SHA-256 verification failed";
    case PKG_ERR_ARCHIVE: return "malformed or unsafe package archive";
    case PKG_ERR_DEPEND: return "unsatisfied dependency";
    case PKG_ERR_CONFLICT: return "package conflict";
    case PKG_ERR_REQUIRED: return "package is required by other installed packages";
    case PKG_ERR_CYCLE: return "dependency cycle detected";
    case PKG_ERR_LIMIT: return "package or database limit exceeded";
    case PKG_ERR_FETCH: return "remote fetch failed";
    case PKG_ERR_NOMEM: return "out of memory";
    default: return "unknown error";
    }
}

void pkg_config_init_default(struct pkg_config *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    (void)snprintf(cfg->db_dir, sizeof(cfg->db_dir), "/var/db/pkg");
    (void)snprintf(cfg->prefix, sizeof(cfg->prefix), "/usr/pkg");
    (void)snprintf(cfg->pkgin_dir, sizeof(cfg->pkgin_dir), "/var/db/pkgin");
    cfg->enforce_root = true;
}

void pkg_manifest_free(struct pkg_manifest *m)
{
    if (m == NULL) {
        return;
    }
    free(m->files);
    memset(m, 0, sizeof(*m));
}

void pkg_summary_free(struct pkg_summary_list *list)
{
    if (list == NULL) {
        return;
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

void pkg_errf(FILE *err_out, const char *fmt, ...)
{
    va_list ap;

    if (err_out == NULL) {
        return;
    }
    va_start(ap, fmt);
    (void)vfprintf(err_out, fmt, ap);
    va_end(ap);
    (void)fputc('\n', err_out);
}

bool pkg_fmt_path(char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (out == NULL || cap == 0U) {
        return false;
    }
    va_start(ap, fmt);
    n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n >= 0 && (size_t)n < cap;
}

bool pkg_is_valid_hex64(const char *s)
{
    if (s == NULL || strlen(s) != PKG_HASH_HEX_LEN) {
        return false;
    }
    for (size_t i = 0U; i < PKG_HASH_HEX_LEN; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

enum pkg_error pkg_manifest_append_file(
    struct pkg_manifest *m,
    const struct pkg_file_entry *entry
)
{
    if (m->file_count >= PKG_FILES_MAX) {
        return PKG_ERR_LIMIT;
    }
    if (m->file_count == m->file_cap) {
        size_t next_cap = m->file_cap == 0U ? 16U : m->file_cap * 2U;
        if (next_cap > PKG_FILES_MAX) {
            next_cap = PKG_FILES_MAX;
        }
        struct pkg_file_entry *grown = realloc(m->files, next_cap * sizeof(*grown));
        if (grown == NULL) {
            return PKG_ERR_NOMEM;
        }
        m->files = grown;
        m->file_cap = next_cap;
    }
    m->files[m->file_count++] = *entry;
    return PKG_OK;
}

/* ==================== FIPS 180-4 SHA-256 ==================== */

static const uint32_t k_sha256_k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static uint32_t sha_rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32U - n));
}

static uint32_t sha_rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void sha_transform(struct pkg_sha256_ctx *ctx, const uint8_t blk[64])
{
    uint32_t w[64];

    for (size_t i = 0U; i < 16U; ++i) {
        w[i] = sha_rd_be32(blk + i * 4U);
    }
    for (size_t i = 16U; i < 64U; ++i) {
        uint32_t s0 = sha_rotr32(w[i - 15U], 7U) ^ sha_rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
        uint32_t s1 = sha_rotr32(w[i - 2U], 17U) ^ sha_rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);
        w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
    }

    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];
    uint32_t f = ctx->state[5];
    uint32_t g = ctx->state[6];
    uint32_t h = ctx->state[7];

    for (size_t i = 0U; i < 64U; ++i) {
        uint32_t s1 = sha_rotr32(e, 6U) ^ sha_rotr32(e, 11U) ^ sha_rotr32(e, 25U);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k_sha256_k[i] + w[i];
        uint32_t s0 = sha_rotr32(a, 2U) ^ sha_rotr32(a, 13U) ^ sha_rotr32(a, 22U);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

void pkg_sha256_init(struct pkg_sha256_ctx *ctx)
{
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->total_bits = 0U;
    ctx->buf_len = 0U;
}

void pkg_sha256_update(struct pkg_sha256_ctx *ctx, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    ctx->total_bits += (uint64_t)len * 8U;
    while (len > 0U) {
        size_t take = 64U - ctx->buf_len;
        if (take > len) {
            take = len;
        }
        memcpy(ctx->buf + ctx->buf_len, p, take);
        ctx->buf_len += take;
        p += take;
        len -= take;
        if (ctx->buf_len == 64U) {
            sha_transform(ctx, ctx->buf);
            ctx->buf_len = 0U;
        }
    }
}

void pkg_sha256_final(struct pkg_sha256_ctx *ctx, uint8_t out[32])
{
    uint64_t bits = ctx->total_bits;

    ctx->buf[ctx->buf_len++] = 0x80U;
    if (ctx->buf_len > 56U) {
        memset(ctx->buf + ctx->buf_len, 0, 64U - ctx->buf_len);
        sha_transform(ctx, ctx->buf);
        ctx->buf_len = 0U;
    }
    memset(ctx->buf + ctx->buf_len, 0, 56U - ctx->buf_len);
    for (size_t i = 0U; i < 8U; ++i) {
        ctx->buf[56U + i] = (uint8_t)(bits >> (56U - i * 8U));
    }
    sha_transform(ctx, ctx->buf);
    for (size_t i = 0U; i < 8U; ++i) {
        out[i * 4U + 0U] = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4U + 1U] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4U + 2U] = (uint8_t)(ctx->state[i] >> 8);
        out[i * 4U + 3U] = (uint8_t)(ctx->state[i]);
    }
}

void pkg_sha256_to_hex(const uint8_t digest[32], char hex_out[PKG_HASH_HEX_LEN + 1])
{
    static const char k_hex[] = "0123456789abcdef";

    for (size_t i = 0U; i < 32U; ++i) {
        hex_out[i * 2U] = k_hex[digest[i] >> 4];
        hex_out[i * 2U + 1U] = k_hex[digest[i] & 0x0fU];
    }
    hex_out[PKG_HASH_HEX_LEN] = '\0';
}

enum pkg_error pkg_sha256_file(const char *path, char hex_out[PKG_HASH_HEX_LEN + 1])
{
    int fd;
    uint8_t buf[4096];
    struct pkg_sha256_ctx ctx;
    uint8_t digest[32];

    if (path == NULL || hex_out == NULL) {
        return PKG_ERR_INVALID;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return errno == ENOENT ? PKG_ERR_NOENT : PKG_ERR_IO;
    }
    pkg_sha256_init(&ctx);
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return PKG_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        pkg_sha256_update(&ctx, buf, (size_t)n);
    }
    (void)close(fd);
    pkg_sha256_final(&ctx, digest);
    pkg_sha256_to_hex(digest, hex_out);
    return PKG_OK;
}

/* ==================== Name, Dewey Version & Path Parsing ==================== */

bool pkg_split_name(
    const char *full_name,
    char *base_out,
    size_t base_cap,
    char *ver_out,
    size_t ver_cap
)
{
    const char *dash;
    size_t len;
    size_t base_len;
    size_t ver_len;

    if (full_name == NULL || full_name[0] == '\0' || full_name[0] == '.' || full_name[0] == '-') {
        return false;
    }
    len = strlen(full_name);
    if (len >= PKG_NAME_MAX) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)full_name[i];
        if (c <= 0x20U || c >= 0x7fU || c == '/' || c == '\\') {
            return false;
        }
    }
    if (strstr(full_name, "..") != NULL) {
        return false;
    }
    dash = strrchr(full_name, '-');
    if (dash == NULL || dash == full_name || dash[1] == '\0') {
        return false;
    }
    if (!isdigit((unsigned char)dash[1])) {
        return false;
    }
    base_len = (size_t)(dash - full_name);
    ver_len = strlen(dash + 1);
    if (base_out != NULL) {
        if (base_len >= base_cap) {
            return false;
        }
        memcpy(base_out, full_name, base_len);
        base_out[base_len] = '\0';
    }
    if (ver_out != NULL) {
        if (ver_len >= ver_cap) {
            return false;
        }
        memcpy(ver_out, dash + 1, ver_len + 1U);
    }
    return true;
}

static void split_nb_rev(const char *ver, size_t *main_len_out, uint64_t *nb_out)
{
    size_t len = strlen(ver);
    size_t i = len;

    *main_len_out = len;
    *nb_out = 0U;
    while (i > 0U && isdigit((unsigned char)ver[i - 1U])) {
        --i;
    }
    if (i >= 2U && i < len && ver[i - 2U] == 'n' && ver[i - 1U] == 'b') {
        uint64_t rev = 0U;
        for (size_t k = i; k < len; ++k) {
            uint64_t d = (uint64_t)(ver[k] - '0');
            if (rev > (UINT64_MAX - d) / 10U) {
                rev = UINT64_MAX;
                break;
            }
            rev = rev * 10U + d;
        }
        *main_len_out = i - 2U;
        *nb_out = rev;
    }
}

struct dewey_tok {
    int kind; /* 0 = end, 1 = pre-release modifier (-3..-1), 2 = number, 3 = alpha letter */
    int64_t val;
};

static struct dewey_tok next_dewey_tok(const char *s, size_t end, size_t *pos)
{
    struct dewey_tok t = {0, 0};

    while (*pos < end) {
        if (s[*pos] == '.' || s[*pos] == '_' || s[*pos] == '-') {
            ++(*pos);
            continue;
        }
        /* NetBSD Dewey treats "pl" (patchlevel) as a dot-equivalent separator. */
        if (end - *pos >= 2U && strncasecmp(s + *pos, "pl", 2U) == 0) {
            *pos += 2U;
            continue;
        }
        break;
    }
    if (*pos >= end) {
        return t;
    }
    if (isdigit((unsigned char)s[*pos])) {
        uint64_t v = 0U;
        while (*pos < end && isdigit((unsigned char)s[*pos])) {
            uint64_t d = (uint64_t)(s[*pos] - '0');
            if (v > ((uint64_t)INT64_MAX - d) / 10U) {
                v = (uint64_t)INT64_MAX;
            } else {
                v = v * 10U + d;
            }
            ++(*pos);
        }
        t.kind = 2;
        t.val = (int64_t)v;
        return t;
    }
    if (end - *pos >= 5U && strncasecmp(s + *pos, "alpha", 5U) == 0) {
        *pos += 5U;
        t.kind = 1;
        t.val = -3;
        return t;
    }
    if (end - *pos >= 4U && strncasecmp(s + *pos, "beta", 4U) == 0) {
        *pos += 4U;
        t.kind = 1;
        t.val = -2;
        return t;
    }
    if (end - *pos >= 2U && strncasecmp(s + *pos, "rc", 2U) == 0) {
        *pos += 2U;
        t.kind = 1;
        t.val = -1;
        return t;
    }
    t.kind = 3;
    t.val = (int64_t)tolower((unsigned char)s[(*pos)++]);
    return t;
}

int pkg_dewey_cmp(const char *a, const char *b)
{
    size_t alen = 0U;
    size_t blen = 0U;
    uint64_t anb = 0U;
    uint64_t bnb = 0U;
    size_t apos = 0U;
    size_t bpos = 0U;

    split_nb_rev(a, &alen, &anb);
    split_nb_rev(b, &blen, &bnb);

    for (;;) {
        struct dewey_tok ta = next_dewey_tok(a, alen, &apos);
        struct dewey_tok tb = next_dewey_tok(b, blen, &bpos);

        if (ta.kind == 0 && tb.kind == 0) {
            break;
        }
        /* Treat missing trailing component as 0 unless other side is a pre-release tag. */
        if (ta.kind == 0) {
            if (tb.kind == 1) {
                return 1;
            }
            if (tb.kind == 2 && tb.val == 0) {
                continue;
            }
            return -1;
        }
        if (tb.kind == 0) {
            if (ta.kind == 1) {
                return -1;
            }
            if (ta.kind == 2 && ta.val == 0) {
                continue;
            }
            return 1;
        }
        if (ta.kind != tb.kind) {
            /* Pre-release (kind 1) < everything; letter (kind 3) sits between 0 and 1. */
            if (ta.kind == 1) {
                return -1;
            }
            if (tb.kind == 1) {
                return 1;
            }
            if (ta.kind == 3 && tb.kind == 2) {
                return tb.val == 0 ? 1 : -1;
            }
            if (ta.kind == 2 && tb.kind == 3) {
                return ta.val == 0 ? -1 : 1;
            }
            return ta.kind < tb.kind ? -1 : 1;
        }
        if (ta.val != tb.val) {
            return ta.val < tb.val ? -1 : 1;
        }
    }
    if (anb != bnb) {
        return anb < bnb ? -1 : 1;
    }
    return 0;
}

bool pkg_pattern_match(const char *pattern, const char *full_name)
{
    char base[PKG_NAME_MAX];
    char ver[PKG_NAME_MAX];
    const char *op;

    if (pattern == NULL || full_name == NULL || pattern[0] == '\0') {
        return false;
    }
    if (!pkg_split_name(full_name, base, sizeof(base), ver, sizeof(ver))) {
        return false;
    }
    if (strcmp(pattern, full_name) == 0) {
        return true;
    }
    /* Check wildcard "<base>-*" */
    size_t plen = strlen(pattern);
    if (plen >= 2U && pattern[plen - 2U] == '-' && pattern[plen - 1U] == '*') {
        return strlen(base) == plen - 2U && memcmp(base, pattern, plen - 2U) == 0;
    }
    /* Check Dewey constraints "<base><op><ver>[<op><ver>...]" */
    op = pattern;
    while (*op != '\0' && *op != '<' && *op != '>' && *op != '=' && *op != '!') {
        ++op;
    }
    if (*op == '\0') {
        return false;
    }
    size_t pbase_len = (size_t)(op - pattern);
    if (pbase_len != strlen(base) || memcmp(base, pattern, pbase_len) != 0) {
        return false;
    }
    while (*op != '\0') {
        int kind = 0; /* 1:< 2:<= 3:> 4:>= 5:== 6:!= */
        if (op[0] == '<' && op[1] == '=') {
            kind = 2;
            op += 2;
        } else if (op[0] == '<') {
            kind = 1;
            op += 1;
        } else if (op[0] == '>' && op[1] == '=') {
            kind = 4;
            op += 2;
        } else if (op[0] == '>') {
            kind = 3;
            op += 1;
        } else if (op[0] == '=' && op[1] == '=') {
            kind = 5;
            op += 2;
        } else if (op[0] == '!' && op[1] == '=') {
            kind = 6;
            op += 2;
        } else {
            return false;
        }
        const char *vstart = op;
        while (*op != '\0' && *op != '<' && *op != '>' && *op != '=' && *op != '!') {
            ++op;
        }
        size_t vlen = (size_t)(op - vstart);
        if (vlen == 0U || vlen >= PKG_NAME_MAX) {
            return false;
        }
        char bound[PKG_NAME_MAX];
        memcpy(bound, vstart, vlen);
        bound[vlen] = '\0';
        int cmp = pkg_dewey_cmp(ver, bound);
        bool ok = false;
        if (kind == 1) ok = (cmp < 0);
        else if (kind == 2) ok = (cmp <= 0);
        else if (kind == 3) ok = (cmp > 0);
        else if (kind == 4) ok = (cmp >= 0);
        else if (kind == 5) ok = (cmp == 0);
        else if (kind == 6) ok = (cmp != 0);
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool pkg_parse_abs_prefix(const char *raw, char *out, size_t cap)
{
    size_t raw_len;
    size_t out_len = 0U;
    size_t i = 0U;

    if (raw == NULL || raw[0] != '/' || out == NULL || cap < 2U) {
        return false;
    }
    raw_len = strlen(raw);
    for (size_t k = 0U; k < raw_len; ++k) {
        unsigned char c = (unsigned char)raw[k];
        if (c < 0x20U || c == '\\') {
            return false;
        }
    }
    /* Canonicalize consecutive '/' into single '/' and reject '.' or '..' segments. */
    while (i < raw_len) {
        while (i < raw_len && raw[i] == '/') {
            ++i;
        }
        size_t s = i;
        while (i < raw_len && raw[i] != '/') {
            ++i;
        }
        size_t clen = i - s;
        if (clen == 0U) {
            break;
        }
        if ((clen == 1U && raw[s] == '.')
            || (clen == 2U && raw[s] == '.' && raw[s + 1U] == '.')) {
            return false;
        }
        if (out_len + 1U + clen >= cap || out_len + 1U + clen >= PKG_PATH_MAX) {
            return false;
        }
        out[out_len++] = '/';
        memcpy(out + out_len, raw + s, clen);
        out_len += clen;
    }
    if (out_len == 0U) {
        out[out_len++] = '/';
    }
    out[out_len] = '\0';
    return true;
}

bool pkg_parse_rel_path(const char *raw, char *out, size_t out_cap)
{
    size_t pos = 0U;
    size_t out_len = 0U;

    if (raw == NULL || out == NULL || out_cap == 0U) {
        return false;
    }
    while (raw[pos] == '.' && raw[pos + 1U] == '/') {
        pos += 2U;
        while (raw[pos] == '/') {
            ++pos;
        }
    }
    if (raw[pos] == '\0' || raw[pos] == '/') {
        return false;
    }
    while (raw[pos] != '\0') {
        size_t start = pos;
        size_t clen;

        while (raw[pos] != '\0' && raw[pos] != '/') {
            unsigned char c = (unsigned char)raw[pos];
            if (c < 0x20U || c == '\\') {
                return false;
            }
            ++pos;
        }
        clen = pos - start;
        if (clen == 0U) {
            return false;
        }
        if ((clen == 1U && raw[start] == '.')
            || (clen == 2U && raw[start] == '.' && raw[start + 1U] == '.')) {
            return false;
        }
        if (out_len > 0U) {
            if (out_len + 1U >= out_cap || out_len + 1U >= PKG_PATH_MAX) {
                return false;
            }
            out[out_len++] = '/';
        }
        if (out_len + clen >= out_cap || out_len + clen >= PKG_PATH_MAX) {
            return false;
        }
        memcpy(out + out_len, raw + start, clen);
        out_len += clen;
        if (raw[pos] == '/') {
            ++pos;
            while (raw[pos] == '/') {
                ++pos;
            }
        }
    }
    if (out_len == 0U) {
        return false;
    }
    out[out_len] = '\0';
    return true;
}

bool pkg_parse_symlink_target(const char *rel_link_path, const char *target)
{
    int depth = 0;
    size_t i = 0U;
    bool seen_normal = false;
    bool any_component = false;

    if (rel_link_path == NULL || target == NULL || target[0] == '\0' || target[0] == '/') {
        return false;
    }
    if (strlen(target) >= PKG_PATH_MAX) {
        return false;
    }
    for (const char *p = rel_link_path; *p != '\0'; ++p) {
        if (*p == '/') {
            ++depth;
        }
    }
    while (target[i] != '\0') {
        while (target[i] == '/') {
            ++i;
        }
        if (target[i] == '\0') {
            break;
        }
        size_t s = i;
        while (target[i] != '\0' && target[i] != '/') {
            unsigned char c = (unsigned char)target[i];
            if (c < 0x20U || c == '\\') {
                return false;
            }
            ++i;
        }
        size_t clen = i - s;
        if (clen == 1U && target[s] == '.') {
            continue;
        }
        if (clen == 2U && target[s] == '.' && target[s + 1U] == '.') {
            if (seen_normal) {
                return false;
            }
            --depth;
            if (depth < 0) {
                return false;
            }
        } else {
            seen_normal = true;
            any_component = true;
            ++depth;
        }
    }
    return any_component;
}

/* ==================== +CONTENTS and pkg_summary Parsers ==================== */

enum pkg_error pkg_manifest_parse_contents(const char *text, struct pkg_manifest *out)
{
    const char *p = text;
    bool have_name = false;
    bool have_cwd = false;

    if (text == NULL || out == NULL) {
        return PKG_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));

    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        char line[PKG_LINE_MAX];

        if (len > 0U && p[len - 1U] == '\r') {
            --len;
        }
        if (len >= sizeof(line)) {
            pkg_manifest_free(out);
            return PKG_ERR_INVALID;
        }
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl != NULL ? (nl + 1) : (p + strlen(p));

        if (len == 0U) {
            continue;
        }
        if (strncmp(line, "@name ", 6U) == 0) {
            const char *val = line + 6U;
            if (!pkg_split_name(val, out->base_name, sizeof(out->base_name),
                                out->version, sizeof(out->version))) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            (void)snprintf(out->full_name, sizeof(out->full_name), "%s", val);
            have_name = true;
        } else if (strncmp(line, "@cwd ", 5U) == 0) {
            if (!pkg_parse_abs_prefix(line + 5U, out->cwd, sizeof(out->cwd))) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            have_cwd = true;
        } else if (strncmp(line, "@pkgdep ", 8U) == 0) {
            const char *dep = line + 8U;
            if (dep[0] == '\0' || strlen(dep) >= PKG_NAME_MAX) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            if (out->dep_count >= PKG_DEPS_MAX) {
                pkg_manifest_free(out);
                return PKG_ERR_LIMIT;
            }
            (void)snprintf(out->deps[out->dep_count++], PKG_NAME_MAX, "%s", dep);
        } else if (strncmp(line, "@pkgcfl ", 8U) == 0) {
            const char *cfl = line + 8U;
            if (cfl[0] == '\0' || strlen(cfl) >= PKG_NAME_MAX) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            if (out->conflict_count >= PKG_CFLS_MAX) {
                pkg_manifest_free(out);
                return PKG_ERR_LIMIT;
            }
            (void)snprintf(out->conflicts[out->conflict_count++], PKG_NAME_MAX, "%s", cfl);
        } else if (strncmp(line, "@comment SHA256:", 16U) == 0) {
            const char *hex = line + 16U;
            if (out->file_count == 0U || !pkg_is_valid_hex64(hex)) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            struct pkg_file_entry *last = &out->files[out->file_count - 1U];
            last->kind = 0U;
            memcpy(last->sha256, hex, PKG_HASH_HEX_LEN + 1U);
        } else if (strncmp(line, "@comment SYMLINK:", 17U) == 0) {
            const char *tgt = line + 17U;
            if (out->file_count == 0U) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            struct pkg_file_entry *last = &out->files[out->file_count - 1U];
            if (!pkg_parse_symlink_target(last->rel_path, tgt)) {
                pkg_manifest_free(out);
                return PKG_ERR_ARCHIVE;
            }
            last->kind = 1U;
            (void)snprintf(last->link_target, sizeof(last->link_target), "%s", tgt);
        } else if (strncmp(line, "@mode ", 6U) == 0) {
            if (out->file_count == 0U) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            char *ep = NULL;
            unsigned long m = strtoul(line + 6U, &ep, 8);
            if (ep == line + 6U || *ep != '\0' || m > 0777UL) {
                pkg_manifest_free(out);
                return PKG_ERR_INVALID;
            }
            out->files[out->file_count - 1U].mode = (uint32_t)m;
        } else if (line[0] == '@') {
            /* Ignore benign metadata directives like @comment / @dirrm. */
            continue;
        } else {
            struct pkg_file_entry fe;
            memset(&fe, 0, sizeof(fe));
            fe.mode = 0644U;
            if (!pkg_parse_rel_path(line, fe.rel_path, sizeof(fe.rel_path))) {
                pkg_manifest_free(out);
                return PKG_ERR_ARCHIVE;
            }
            for (size_t i = 0U; i < out->file_count; ++i) {
                if (strcmp(out->files[i].rel_path, fe.rel_path) == 0) {
                    pkg_manifest_free(out);
                    return PKG_ERR_ARCHIVE;
                }
            }
            enum pkg_error rc = pkg_manifest_append_file(out, &fe);
            if (rc != PKG_OK) {
                pkg_manifest_free(out);
                return rc;
            }
        }
    }
    if (!have_name) {
        pkg_manifest_free(out);
        return PKG_ERR_INVALID;
    }
    if (!have_cwd) {
        (void)snprintf(out->cwd, sizeof(out->cwd), "/usr/pkg");
    }
    for (size_t i = 0U; i < out->file_count; ++i) {
        if (out->files[i].kind == 0U && !pkg_is_valid_hex64(out->files[i].sha256)) {
            pkg_manifest_free(out);
            return PKG_ERR_HASH;
        }
    }
    return PKG_OK;
}

static enum pkg_error summary_push(
    struct pkg_summary_list *out,
    const struct pkg_summary_entry *ent
)
{
    if (out->count >= PKG_REPO_MAX) {
        return PKG_ERR_LIMIT;
    }
    if (out->count == out->cap) {
        size_t ncap = out->cap == 0U ? 16U : out->cap * 2U;
        if (ncap > PKG_REPO_MAX) {
            ncap = PKG_REPO_MAX;
        }
        struct pkg_summary_entry *grown = realloc(out->items, ncap * sizeof(*grown));
        if (grown == NULL) {
            return PKG_ERR_NOMEM;
        }
        out->items = grown;
        out->cap = ncap;
    }
    out->items[out->count++] = *ent;
    return PKG_OK;
}

static bool is_safe_pattern_token(const char *s)
{
    if (s == NULL || s[0] == '\0' || strlen(s) >= PKG_NAME_MAX) {
        return false;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20U || c >= 0x7fU || c == '/' || c == '\\') {
            return false;
        }
    }
    return true;
}

static bool is_safe_file_name(const char *s)
{
    if (s == NULL || s[0] == '\0' || s[0] == '.' || s[0] == '-' || strlen(s) >= PKG_NAME_MAX) {
        return false;
    }
    if (strstr(s, "..") != NULL) {
        return false;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20U || c >= 0x7fU || c == '/' || c == '\\' || c == '?' || c == '#') {
            return false;
        }
    }
    return true;
}

static bool summary_entry_valid(const struct pkg_summary_entry *e)
{
    if (e->full_name[0] == '\0' || !is_safe_file_name(e->file_name)) {
        return false;
    }
    if (!pkg_is_valid_hex64(e->file_sha256)) {
        return false;
    }
    return true;
}

enum pkg_error pkg_summary_parse(const char *text, struct pkg_summary_list *out)
{
    const char *p = text;
    struct pkg_summary_entry *cur;
    bool in_stanza = false;
    enum pkg_error rc = PKG_OK;

    if (text == NULL || out == NULL) {
        return PKG_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));
    cur = calloc(1U, sizeof(*cur));
    if (cur == NULL) {
        return PKG_ERR_NOMEM;
    }

    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        char line[PKG_LINE_MAX];

        if (len > 0U && p[len - 1U] == '\r') {
            --len;
        }
        if (len >= sizeof(line)) {
            rc = PKG_ERR_INVALID;
            goto fail;
        }
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl != NULL ? (nl + 1) : (p + strlen(p));

        if (len == 0U) {
            if (in_stanza) {
                if (!summary_entry_valid(cur)) {
                    rc = PKG_ERR_INVALID;
                    goto fail;
                }
                rc = summary_push(out, cur);
                if (rc != PKG_OK) {
                    goto fail;
                }
                memset(cur, 0, sizeof(*cur));
                in_stanza = false;
            }
            continue;
        }
        char *eq = strchr(line, '=');
        if (eq == NULL) {
            rc = PKG_ERR_INVALID;
            goto fail;
        }
        *eq = '\0';
        const char *key = line;
        const char *val = eq + 1;
        in_stanza = true;

        if (strcmp(key, "PKGNAME") == 0) {
            if (!pkg_split_name(val, cur->base_name, sizeof(cur->base_name),
                                cur->version, sizeof(cur->version))) {
                rc = PKG_ERR_INVALID;
                goto fail;
            }
            (void)snprintf(cur->full_name, sizeof(cur->full_name), "%s", val);
        } else if (strcmp(key, "COMMENT") == 0) {
            (void)snprintf(cur->comment, sizeof(cur->comment), "%s", val);
        } else if (strcmp(key, "MACHINE_ARCH") == 0) {
            (void)snprintf(cur->machine_arch, sizeof(cur->machine_arch), "%s", val);
        } else if (strcmp(key, "FILE_NAME") == 0) {
            if (!is_safe_file_name(val)) {
                rc = PKG_ERR_INVALID;
                goto fail;
            }
            (void)snprintf(cur->file_name, sizeof(cur->file_name), "%s", val);
        } else if (strcmp(key, "FILE_SHA256") == 0) {
            if (!pkg_is_valid_hex64(val)) {
                rc = PKG_ERR_HASH;
                goto fail;
            }
            memcpy(cur->file_sha256, val, PKG_HASH_HEX_LEN + 1U);
        } else if (strcmp(key, "FILE_SIZE") == 0) {
            char *ep = NULL;
            if (!isdigit((unsigned char)val[0])) {
                rc = PKG_ERR_INVALID;
                goto fail;
            }
            errno = 0;
            unsigned long long sz = strtoull(val, &ep, 10);
            if (errno == ERANGE || ep == val || *ep != '\0') {
                rc = PKG_ERR_INVALID;
                goto fail;
            }
            cur->file_size = (uint64_t)sz;
        } else if (strcmp(key, "DEPENDS") == 0) {
            if (!is_safe_pattern_token(val)) {
                rc = PKG_ERR_INVALID;
                goto fail;
            }
            if (cur->dep_count >= PKG_DEPS_MAX) {
                rc = PKG_ERR_LIMIT;
                goto fail;
            }
            (void)snprintf(cur->deps[cur->dep_count++], PKG_NAME_MAX, "%s", val);
        } else if (strcmp(key, "CONFLICTS") == 0) {
            if (!is_safe_pattern_token(val)) {
                rc = PKG_ERR_INVALID;
                goto fail;
            }
            if (cur->conflict_count >= PKG_CFLS_MAX) {
                rc = PKG_ERR_LIMIT;
                goto fail;
            }
            (void)snprintf(cur->conflicts[cur->conflict_count++], PKG_NAME_MAX, "%s", val);
        }
    }
    if (in_stanza) {
        if (!summary_entry_valid(cur)) {
            rc = PKG_ERR_INVALID;
            goto fail;
        }
        rc = summary_push(out, cur);
        if (rc != PKG_OK) {
            goto fail;
        }
    }
    free(cur);
    return PKG_OK;

fail:
    free(cur);
    pkg_summary_free(out);
    return rc;
}

enum pkg_error pkg_summary_load_file(const char *path, struct pkg_summary_list *out)
{
    gzFile gz;
    char *buf = NULL;
    size_t len = 0U;
    size_t cap = 4096U;
    enum pkg_error rc;

    if (path == NULL || out == NULL) {
        return PKG_ERR_INVALID;
    }
    gz = gzopen(path, "rb");
    if (gz == NULL) {
        return errno == ENOENT ? PKG_ERR_NOENT : PKG_ERR_IO;
    }
    buf = malloc(cap);
    if (buf == NULL) {
        (void)gzclose(gz);
        return PKG_ERR_NOMEM;
    }
    for (;;) {
        if (len + 4096U >= cap) {
            if (cap >= 1024U * 1024U) {
                free(buf);
                (void)gzclose(gz);
                return PKG_ERR_LIMIT;
            }
            cap *= 2U;
            char *grown = realloc(buf, cap);
            if (grown == NULL) {
                free(buf);
                (void)gzclose(gz);
                return PKG_ERR_NOMEM;
            }
            buf = grown;
        }
        int n = gzread(gz, buf + len, 4096U);
        if (n < 0) {
            free(buf);
            (void)gzclose(gz);
            return PKG_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    if (gzclose(gz) != Z_OK) {
        free(buf);
        return PKG_ERR_IO;
    }
    buf[len] = '\0';
    rc = pkg_summary_parse(buf, out);
    free(buf);
    return rc;
}

/* ==================== POSIX ustar + zlib (.tgz) Engine ==================== */

static bool ustar_parse_octal(const uint8_t *field, size_t n, uint64_t *out)
{
    size_t i = 0U;
    uint64_t val = 0U;
    bool any = false;

    while (i < n && (field[i] == ' ' || field[i] == '\0')) {
        ++i;
    }
    while (i < n && field[i] != '\0' && field[i] != ' ') {
        if (field[i] < '0' || field[i] > '7') {
            return false;
        }
        if (val > (UINT64_MAX >> 3)) {
            return false;
        }
        val = (val << 3) | (uint64_t)(field[i] - '0');
        any = true;
        ++i;
    }
    *out = any ? val : 0U;
    return true;
}

static bool ustar_block_is_zero(const uint8_t blk[512])
{
    for (size_t i = 0U; i < 512U; ++i) {
        if (blk[i] != 0U) {
            return false;
        }
    }
    return true;
}

static bool ustar_verify_checksum(const uint8_t blk[512])
{
    uint64_t stored = 0U;
    uint64_t usum = 0U;
    int64_t ssum = 0;

    if (!ustar_parse_octal(blk + 148U, 8U, &stored)) {
        return false;
    }
    for (size_t i = 0U; i < 512U; ++i) {
        uint8_t b = (i >= 148U && i < 156U) ? (uint8_t)' ' : blk[i];
        usum += (uint64_t)b;
        ssum += (int64_t)(int8_t)b;
    }
    return stored == usum || (ssum >= 0 && stored == (uint64_t)ssum);
}

static bool gz_read_exact(gzFile gz, void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    size_t left = n;

    while (left > 0U) {
        unsigned chunk = left > 65536U ? 65536U : (unsigned)left;
        int got = gzread(gz, p, chunk);
        if (got <= 0) {
            return false;
        }
        p += (size_t)got;
        left -= (size_t)got;
    }
    return true;
}

static bool gz_write_exact(gzFile gz, const void *src, size_t n)
{
    const uint8_t *p = (const uint8_t *)src;
    size_t left = n;

    while (left > 0U) {
        unsigned chunk = left > 65536U ? 65536U : (unsigned)left;
        int put = gzwrite(gz, p, chunk);
        if (put <= 0 || (unsigned)put != chunk) {
            return false;
        }
        p += (size_t)put;
        left -= (size_t)put;
    }
    return true;
}

static bool ustar_write_header(
    gzFile gz,
    const char *path,
    char typeflag,
    uint32_t mode,
    uint64_t size,
    const char *linkname
)
{
    uint8_t hdr[512];
    size_t plen = strlen(path);
    uint64_t sum = 0U;

    memset(hdr, 0, sizeof(hdr));
    if (plen <= 100U) {
        memcpy(hdr, path, plen);
    } else {
        const char *split = NULL;
        for (size_t i = 0U; i < plen; ++i) {
            if (path[i] == '/' && i <= 155U && (plen - i - 1U) <= 100U) {
                split = path + i;
            }
        }
        if (split == NULL) {
            return false;
        }
        size_t pfx_len = (size_t)(split - path);
        size_t name_len = plen - pfx_len - 1U;
        memcpy(hdr + 345U, path, pfx_len);
        memcpy(hdr, split + 1, name_len);
    }
    (void)snprintf((char *)(hdr + 100U), 8U, "%07o", (unsigned)(mode & 0777U));
    (void)snprintf((char *)(hdr + 108U), 8U, "%07o", 0U);
    (void)snprintf((char *)(hdr + 116U), 8U, "%07o", 0U);
    (void)snprintf((char *)(hdr + 124U), 12U, "%011llo", (unsigned long long)size);
    (void)snprintf((char *)(hdr + 136U), 12U, "%011o", 0U);
    memset(hdr + 148U, ' ', 8U);
    hdr[156U] = (uint8_t)typeflag;
    if (linkname != NULL) {
        size_t llen = strlen(linkname);
        if (llen > 100U) {
            return false;
        }
        memcpy(hdr + 157U, linkname, llen);
    }
    memcpy(hdr + 257U, "ustar", 6U);
    hdr[263U] = '0';
    hdr[264U] = '0';
    (void)snprintf((char *)(hdr + 265U), 32U, "root");
    (void)snprintf((char *)(hdr + 297U), 32U, "wheel");

    for (size_t i = 0U; i < 512U; ++i) {
        sum += (uint64_t)hdr[i];
    }
    (void)snprintf((char *)(hdr + 148U), 7U, "%06llo", (unsigned long long)sum);
    hdr[154U] = '\0';
    hdr[155U] = ' ';
    return gz_write_exact(gz, hdr, sizeof(hdr));
}

static bool ustar_write_mem(gzFile gz, const char *name, const void *data, size_t len, uint32_t mode)
{
    uint8_t pad[512];
    size_t rem = len % 512U;

    if (!ustar_write_header(gz, name, '0', mode, (uint64_t)len, NULL)) {
        return false;
    }
    if (len > 0U && !gz_write_exact(gz, data, len)) {
        return false;
    }
    if (rem != 0U) {
        memset(pad, 0, sizeof(pad));
        if (!gz_write_exact(gz, pad, 512U - rem)) {
            return false;
        }
    }
    return true;
}

static bool ustar_write_file(gzFile gz, const char *rel_name, const char *host_path, uint32_t mode, uint64_t size)
{
    int fd = open(host_path, O_RDONLY);
    uint8_t buf[4096];
    uint64_t written = 0U;
    uint8_t pad[512];
    size_t rem;

    if (fd < 0) {
        return false;
    }
    if (!ustar_write_header(gz, rel_name, '0', mode, size, NULL)) {
        (void)close(fd);
        return false;
    }
    while (written < size) {
        size_t want = (size - written) > sizeof(buf) ? sizeof(buf) : (size_t)(size - written);
        ssize_t n = read(fd, buf, want);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return false;
        }
        if (n == 0) {
            (void)close(fd);
            return false;
        }
        if (!gz_write_exact(gz, buf, (size_t)n)) {
            (void)close(fd);
            return false;
        }
        written += (uint64_t)n;
    }
    (void)close(fd);
    rem = (size_t)(size % 512U);
    if (rem != 0U) {
        memset(pad, 0, sizeof(pad));
        if (!gz_write_exact(gz, pad, 512U - rem)) {
            return false;
        }
    }
    return true;
}

static int file_entry_cmp(const void *a, const void *b)
{
    const struct pkg_file_entry *fa = (const struct pkg_file_entry *)a;
    const struct pkg_file_entry *fb = (const struct pkg_file_entry *)b;

    return strcmp(fa->rel_path, fb->rel_path);
}

static enum pkg_error collect_stage_tree(
    const char *stage_root,
    const char *rel_dir,
    struct pkg_manifest *m,
    unsigned depth
)
{
    char dir_path[PKG_PATH_MAX];
    DIR *dp;
    struct dirent *de;

    if (depth > PKG_MAX_DIR_DEPTH) {
        return PKG_ERR_LIMIT;
    }
    if (rel_dir[0] == '\0') {
        if (!pkg_fmt_path(dir_path, sizeof(dir_path), "%s", stage_root)) {
            return PKG_ERR_INVALID;
        }
    } else if (!pkg_fmt_path(dir_path, sizeof(dir_path), "%s/%s", stage_root, rel_dir)) {
        return PKG_ERR_INVALID;
    }
    dp = opendir(dir_path);
    if (dp == NULL) {
        return PKG_ERR_IO;
    }
    while ((de = readdir(dp)) != NULL) {
        char child_rel[PKG_PATH_MAX];
        char child_abs[PKG_PATH_MAX];
        struct stat st;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        if (rel_dir[0] == '\0') {
            if (!pkg_fmt_path(child_rel, sizeof(child_rel), "%s", de->d_name)) {
                (void)closedir(dp);
                return PKG_ERR_INVALID;
            }
        } else if (!pkg_fmt_path(child_rel, sizeof(child_rel), "%s/%s", rel_dir, de->d_name)) {
            (void)closedir(dp);
            return PKG_ERR_INVALID;
        }
        if (!pkg_fmt_path(child_abs, sizeof(child_abs), "%s/%s", stage_root, child_rel)) {
            (void)closedir(dp);
            return PKG_ERR_INVALID;
        }
        if (lstat(child_abs, &st) != 0) {
            (void)closedir(dp);
            return PKG_ERR_IO;
        }
        if (S_ISDIR(st.st_mode)) {
            enum pkg_error rc = collect_stage_tree(stage_root, child_rel, m, depth + 1U);
            if (rc != PKG_OK) {
                (void)closedir(dp);
                return rc;
            }
        } else if (S_ISREG(st.st_mode)) {
            struct pkg_file_entry fe;
            memset(&fe, 0, sizeof(fe));
            if (!pkg_parse_rel_path(child_rel, fe.rel_path, sizeof(fe.rel_path))) {
                (void)closedir(dp);
                return PKG_ERR_ARCHIVE;
            }
            if ((st.st_mode & 06000U) != 0U || (uint64_t)st.st_size > PKG_MEMBER_MAX_BYTES) {
                (void)closedir(dp);
                return PKG_ERR_ARCHIVE;
            }
            fe.kind = 0U;
            fe.mode = (uint32_t)(st.st_mode & 0777U);
            enum pkg_error rc = pkg_sha256_file(child_abs, fe.sha256);
            if (rc != PKG_OK) {
                (void)closedir(dp);
                return rc;
            }
            rc = pkg_manifest_append_file(m, &fe);
            if (rc != PKG_OK) {
                (void)closedir(dp);
                return rc;
            }
        } else if (S_ISLNK(st.st_mode)) {
            struct pkg_file_entry fe;
            ssize_t rlen;
            memset(&fe, 0, sizeof(fe));
            if (!pkg_parse_rel_path(child_rel, fe.rel_path, sizeof(fe.rel_path))) {
                (void)closedir(dp);
                return PKG_ERR_ARCHIVE;
            }
            rlen = readlink(child_abs, fe.link_target, sizeof(fe.link_target) - 1U);
            if (rlen <= 0 || (size_t)rlen >= sizeof(fe.link_target)) {
                (void)closedir(dp);
                return PKG_ERR_IO;
            }
            fe.link_target[rlen] = '\0';
            if (!pkg_parse_symlink_target(fe.rel_path, fe.link_target)) {
                (void)closedir(dp);
                return PKG_ERR_ARCHIVE;
            }
            fe.kind = 1U;
            fe.mode = 0777U;
            enum pkg_error rc = pkg_manifest_append_file(m, &fe);
            if (rc != PKG_OK) {
                (void)closedir(dp);
                return rc;
            }
        } else {
            (void)closedir(dp);
            return PKG_ERR_ARCHIVE;
        }
    }
    (void)closedir(dp);
    return PKG_OK;
}

enum pkg_error pkg_create(
    const struct pkg_create_spec *spec,
    const char *out_tgz_path,
    FILE *err_out
)
{
    struct pkg_manifest *m = NULL;
    char prefix[PKG_PATH_MAX];
    char tmp_path[PKG_PATH_MAX];
    char *contents = NULL;
    size_t contents_cap = 16384U;
    size_t contents_len = 0U;
    char build_info[256];
    const char *comment;
    const char *desc;
    int tmp_fd = -1;
    gzFile gz = NULL;
    enum pkg_error rc;

    if (spec == NULL || spec->full_name == NULL || spec->stage_dir == NULL
        || out_tgz_path == NULL) {
        return PKG_ERR_INVALID;
    }
    if (spec->dep_count > PKG_DEPS_MAX || spec->conflict_count > PKG_CFLS_MAX) {
        return PKG_ERR_LIMIT;
    }
    for (size_t i = 0U; i < spec->dep_count; ++i) {
        if (!is_safe_pattern_token(spec->deps[i])) {
            pkg_errf(err_out, "pkg_create: invalid dependency specification");
            return PKG_ERR_INVALID;
        }
    }
    for (size_t i = 0U; i < spec->conflict_count; ++i) {
        if (!is_safe_pattern_token(spec->conflicts[i])) {
            pkg_errf(err_out, "pkg_create: invalid conflict specification");
            return PKG_ERR_INVALID;
        }
    }
    m = calloc(1U, sizeof(*m));
    if (m == NULL) {
        return PKG_ERR_NOMEM;
    }

    if (!pkg_split_name(spec->full_name, m->base_name, sizeof(m->base_name),
                        m->version, sizeof(m->version))) {
        pkg_errf(err_out, "pkg_create: invalid package name '%s'", spec->full_name);
        free(m);
        return PKG_ERR_INVALID;
    }
    if (!pkg_parse_abs_prefix(spec->prefix != NULL ? spec->prefix : "/usr/pkg",
                              prefix, sizeof(prefix))) {
        pkg_errf(err_out, "pkg_create: invalid prefix");
        free(m);
        return PKG_ERR_INVALID;
    }
    rc = collect_stage_tree(spec->stage_dir, "", m, 0U);
    if (rc != PKG_OK) {
        pkg_errf(err_out, "pkg_create: failed to scan '%s': %s", spec->stage_dir, pkg_strerror(rc));
        pkg_manifest_free(m);
        free(m);
        return rc;
    }
    if (m->file_count == 0U) {
        pkg_errf(err_out, "pkg_create: stage directory '%s' has no files", spec->stage_dir);
        pkg_manifest_free(m);
        free(m);
        return PKG_ERR_INVALID;
    }
    qsort(m->files, m->file_count, sizeof(m->files[0]), file_entry_cmp);

    contents = malloc(contents_cap);
    if (contents == NULL) {
        pkg_manifest_free(m);
        free(m);
        return PKG_ERR_NOMEM;
    }
    int w = snprintf(contents, contents_cap, "@name %s\n@cwd %s\n", spec->full_name, prefix);
    if (w < 0 || (size_t)w >= contents_cap) {
        free(contents);
        pkg_manifest_free(m);
        free(m);
        return PKG_ERR_LIMIT;
    }
    contents_len = (size_t)w;

    for (size_t i = 0U; i < spec->dep_count; ++i) {
        w = snprintf(contents + contents_len, contents_cap - contents_len,
                     "@pkgdep %s\n", spec->deps[i]);
        if (w < 0 || contents_len + (size_t)w >= contents_cap) {
            free(contents);
            pkg_manifest_free(m);
            free(m);
            return PKG_ERR_LIMIT;
        }
        contents_len += (size_t)w;
    }
    for (size_t i = 0U; i < spec->conflict_count; ++i) {
        w = snprintf(contents + contents_len, contents_cap - contents_len,
                     "@pkgcfl %s\n", spec->conflicts[i]);
        if (w < 0 || contents_len + (size_t)w >= contents_cap) {
            free(contents);
            pkg_manifest_free(m);
            free(m);
            return PKG_ERR_LIMIT;
        }
        contents_len += (size_t)w;
    }
    for (size_t i = 0U; i < m->file_count; ++i) {
        const struct pkg_file_entry *fe = &m->files[i];
        if (contents_len + 512U >= contents_cap) {
            contents_cap *= 2U;
            char *grown = realloc(contents, contents_cap);
            if (grown == NULL) {
                free(contents);
                pkg_manifest_free(m);
                free(m);
                return PKG_ERR_NOMEM;
            }
            contents = grown;
        }
        if (fe->kind == 0U) {
            w = snprintf(contents + contents_len, contents_cap - contents_len,
                         "%s\n@mode %04o\n@comment SHA256:%s\n",
                         fe->rel_path, (unsigned)fe->mode, fe->sha256);
        } else {
            w = snprintf(contents + contents_len, contents_cap - contents_len,
                         "%s\n@comment SYMLINK:%s\n",
                         fe->rel_path, fe->link_target);
        }
        if (w < 0 || contents_len + (size_t)w >= contents_cap) {
            free(contents);
            pkg_manifest_free(m);
            free(m);
            return PKG_ERR_LIMIT;
        }
        contents_len += (size_t)w;
    }

    comment = (spec->comment != NULL && spec->comment[0] != '\0') ? spec->comment : spec->full_name;
    desc = (spec->desc != NULL && spec->desc[0] != '\0') ? spec->desc : comment;
    (void)snprintf(
        build_info,
        sizeof(build_info),
        "OPSYS=micros\nOS_VERSION=0.1.0\nMACHINE_ARCH=riscv64\nPKGTOOLS_VERSION=20261222\n"
    );

    char comment_nl[PKG_LINE_MAX + 2];
    char desc_nl[PKG_LINE_MAX + 2];
    int cl = snprintf(comment_nl, sizeof(comment_nl), "%s\n", comment);
    int dl = snprintf(desc_nl, sizeof(desc_nl), "%s\n", desc);
    if (cl < 0 || (size_t)cl >= sizeof(comment_nl)
        || dl < 0 || (size_t)dl >= sizeof(desc_nl)) {
        free(contents);
        pkg_manifest_free(m);
        free(m);
        pkg_errf(err_out, "pkg_create: comment or description too long");
        return PKG_ERR_LIMIT;
    }

    if (!pkg_fmt_path(tmp_path, sizeof(tmp_path), "%s.tmp.XXXXXX", out_tgz_path)) {
        free(contents);
        pkg_manifest_free(m);
        free(m);
        return PKG_ERR_INVALID;
    }
    tmp_fd = mkstemp(tmp_path);
    if (tmp_fd < 0) {
        free(contents);
        pkg_manifest_free(m);
        free(m);
        return PKG_ERR_IO;
    }
    (void)chmod(tmp_path, 0644);
    gz = gzdopen(tmp_fd, "wb6");
    if (gz == NULL) {
        (void)close(tmp_fd);
        (void)unlink(tmp_path);
        free(contents);
        pkg_manifest_free(m);
        free(m);
        return PKG_ERR_IO;
    }

    bool ok = ustar_write_mem(gz, "+CONTENTS", contents, contents_len, 0644U)
        && ustar_write_mem(gz, "+COMMENT", comment_nl, (size_t)cl, 0644U)
        && ustar_write_mem(gz, "+DESC", desc_nl, (size_t)dl, 0644U)
        && ustar_write_mem(gz, "+BUILD_INFO", build_info, strlen(build_info), 0644U);

    for (size_t i = 0U; ok && i < m->file_count; ++i) {
        const struct pkg_file_entry *fe = &m->files[i];
        char abs_src[PKG_PATH_MAX];
        struct stat st;

        if (!pkg_fmt_path(abs_src, sizeof(abs_src), "%s/%s", spec->stage_dir, fe->rel_path)) {
            ok = false;
            break;
        }
        if (fe->kind == 0U) {
            if (lstat(abs_src, &st) != 0 || !S_ISREG(st.st_mode)) {
                ok = false;
                break;
            }
            ok = ustar_write_file(gz, fe->rel_path, abs_src, fe->mode, (uint64_t)st.st_size);
        } else {
            ok = ustar_write_header(gz, fe->rel_path, '2', 0777U, 0U, fe->link_target);
        }
    }
    if (ok) {
        uint8_t eof_blks[1024];
        memset(eof_blks, 0, sizeof(eof_blks));
        ok = gz_write_exact(gz, eof_blks, sizeof(eof_blks));
    }
    if (gzclose(gz) != Z_OK) {
        ok = false;
    }
    free(contents);
    pkg_manifest_free(m);
    free(m);

    if (!ok) {
        (void)unlink(tmp_path);
        pkg_errf(err_out, "pkg_create: failed writing archive '%s'", out_tgz_path);
        return PKG_ERR_IO;
    }
    if (rename(tmp_path, out_tgz_path) != 0) {
        (void)unlink(tmp_path);
        pkg_errf(err_out, "pkg_create: rename failed for '%s'", out_tgz_path);
        return PKG_ERR_IO;
    }
    return PKG_OK;
}

static bool is_meta_name(const char *name)
{
    return strcmp(name, "+CONTENTS") == 0
        || strcmp(name, "+COMMENT") == 0
        || strcmp(name, "+DESC") == 0
        || strcmp(name, "+BUILD_INFO") == 0;
}

struct extracted_table {
    char paths[PKG_FILES_MAX][PKG_PATH_MAX];
    char hashes[PKG_FILES_MAX][PKG_HASH_HEX_LEN + 1];
    char links[PKG_FILES_MAX][PKG_PATH_MAX];
    uint8_t kinds[PKG_FILES_MAX];
    size_t count;
};

enum pkg_error pkg_extract_and_verify_tgz(
    const char *tgz_path,
    const char *stage_dir,
    struct pkg_manifest *manifest_out,
    char **raw_contents_out,
    char **raw_comment_out,
    char **raw_desc_out,
    char **raw_build_info_out,
    FILE *err_out
)
{
    gzFile gz = NULL;
    uint8_t hdr[512];
    uint64_t total_bytes = 0U;
    char *raw_contents = NULL;
    char *raw_comment = NULL;
    char *raw_desc = NULL;
    char *raw_binfo = NULL;
    struct extracted_table *et = NULL;
    enum pkg_error rc = PKG_OK;

    memset(manifest_out, 0, sizeof(*manifest_out));
    *raw_contents_out = NULL;
    *raw_comment_out = NULL;
    *raw_desc_out = NULL;
    *raw_build_info_out = NULL;

    et = calloc(1U, sizeof(*et));
    if (et == NULL) {
        return PKG_ERR_NOMEM;
    }

    gz = gzopen(tgz_path, "rb");
    if (gz == NULL) {
        free(et);
        pkg_errf(err_out, "cannot open package '%s': %s", tgz_path, strerror(errno));
        return errno == ENOENT ? PKG_ERR_NOENT : PKG_ERR_IO;
    }

    for (;;) {
        int got = gzread(gz, hdr, sizeof(hdr));
        if (got == 0) {
            int zerr = Z_OK;
            (void)gzerror(gz, &zerr);
            if (zerr != Z_OK || !gzeof(gz)) {
                rc = PKG_ERR_ARCHIVE;
                pkg_errf(err_out, "gzip stream error in '%s'", tgz_path);
                goto fail;
            }
            break;
        }
        if (got < 0) {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "corrupt gzip data in '%s'", tgz_path);
            goto fail;
        }
        if (got != (int)sizeof(hdr)) {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "truncated tar header in '%s'", tgz_path);
            goto fail;
        }
        if (ustar_block_is_zero(hdr)) {
            /* Drain remaining zero padding to gzip EOF so zlib verifies CRC32 & ISIZE. */
            for (;;) {
                int tail = gzread(gz, hdr, sizeof(hdr));
                if (tail < 0) {
                    rc = PKG_ERR_ARCHIVE;
                    pkg_errf(err_out, "corrupt gzip trailer in '%s'", tgz_path);
                    goto fail;
                }
                if (tail == 0) {
                    int zerr = Z_OK;
                    (void)gzerror(gz, &zerr);
                    if (zerr != Z_OK || !gzeof(gz)) {
                        rc = PKG_ERR_ARCHIVE;
                        pkg_errf(err_out, "invalid gzip trailer in '%s'", tgz_path);
                        goto fail;
                    }
                    break;
                }
                for (int bi = 0; bi < tail; ++bi) {
                    if (hdr[bi] != 0U) {
                        rc = PKG_ERR_ARCHIVE;
                        pkg_errf(err_out, "non-zero trailing data after tar EOF in '%s'", tgz_path);
                        goto fail;
                    }
                }
            }
            break;
        }
        if (!ustar_verify_checksum(hdr)) {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "invalid tar header checksum in '%s'", tgz_path);
            goto fail;
        }

        char raw_name[PKG_PATH_MAX + 64];
        char name_part[101];
        char pfx_part[156];
        char rel_path[PKG_PATH_MAX];
        char typeflag = (char)hdr[156U];
        uint64_t mode_u64 = 0U;
        uint64_t size_u64 = 0U;

        memcpy(name_part, hdr, 100U);
        name_part[100U] = '\0';
        memcpy(pfx_part, hdr + 345U, 155U);
        pfx_part[155U] = '\0';
        if (pfx_part[0] != '\0') {
            if (!pkg_fmt_path(raw_name, sizeof(raw_name), "%s/%s", pfx_part, name_part)) {
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
        } else {
            (void)snprintf(raw_name, sizeof(raw_name), "%s", name_part);
        }

        if (!ustar_parse_octal(hdr + 100U, 8U, &mode_u64)
            || !ustar_parse_octal(hdr + 124U, 12U, &size_u64)) {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "invalid octal header field in '%s'", tgz_path);
            goto fail;
        }
        if ((mode_u64 & 06000U) != 0U) {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "refusing setuid/setgid member '%s'", raw_name);
            goto fail;
        }
        if (size_u64 > PKG_MEMBER_MAX_BYTES || total_bytes + size_u64 > PKG_TOTAL_MAX_BYTES) {
            rc = PKG_ERR_LIMIT;
            pkg_errf(err_out, "package member '%s' exceeds size limit", raw_name);
            goto fail;
        }
        total_bytes += size_u64;

        /* Strip trailing slash for directory entries before path parsing. */
        size_t rn_len = strlen(raw_name);
        if (typeflag == '5') {
            if (size_u64 != 0U) {
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
            if (rn_len > 1U && raw_name[rn_len - 1U] == '/') {
                raw_name[rn_len - 1U] = '\0';
            }
            if (strcmp(raw_name, ".") == 0) {
                continue;
            }
        }
        if (!pkg_parse_rel_path(raw_name, rel_path, sizeof(rel_path))) {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "unsafe archive member path '%s'", raw_name);
            goto fail;
        }

        if (is_meta_name(rel_path)) {
            if (typeflag != '0' && typeflag != '\0') {
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
            if (size_u64 > 262144U) {
                rc = PKG_ERR_LIMIT;
                goto fail;
            }
            char *mbuf = malloc((size_t)size_u64 + 1U);
            if (mbuf == NULL) {
                rc = PKG_ERR_NOMEM;
                goto fail;
            }
            if (size_u64 > 0U && !gz_read_exact(gz, mbuf, (size_t)size_u64)) {
                free(mbuf);
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
            mbuf[size_u64] = '\0';
            size_t rem = (size_t)(size_u64 % 512U);
            if (rem != 0U) {
                uint8_t pad[512];
                if (!gz_read_exact(gz, pad, 512U - rem)) {
                    free(mbuf);
                    rc = PKG_ERR_ARCHIVE;
                    goto fail;
                }
            }
            char **slot = NULL;
            if (strcmp(rel_path, "+CONTENTS") == 0) slot = &raw_contents;
            else if (strcmp(rel_path, "+COMMENT") == 0) slot = &raw_comment;
            else if (strcmp(rel_path, "+DESC") == 0) slot = &raw_desc;
            else if (strcmp(rel_path, "+BUILD_INFO") == 0) slot = &raw_binfo;
            if (slot == NULL || *slot != NULL) {
                free(mbuf);
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
            *slot = mbuf;
            continue;
        }

        if (typeflag == '5') {
            if (size_u64 != 0U) {
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
            rc = pkg_mkdirs_under(stage_dir, rel_path);
            if (rc != PKG_OK) {
                goto fail;
            }
            continue;
        }

        if (typeflag != '0' && typeflag != '\0' && typeflag != '2') {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "unsupported archive member type '%c' for '%s'", typeflag, rel_path);
            goto fail;
        }
        if (et->count >= PKG_FILES_MAX) {
            rc = PKG_ERR_LIMIT;
            goto fail;
        }
        for (size_t i = 0U; i < et->count; ++i) {
            if (strcmp(et->paths[i], rel_path) == 0) {
                rc = PKG_ERR_ARCHIVE;
                pkg_errf(err_out, "duplicate archive member '%s'", rel_path);
                goto fail;
            }
        }

        /* Ensure parent directory inside stage_dir exists safely. */
        char parent_rel[PKG_PATH_MAX];
        char dst_abs[PKG_PATH_MAX];
        (void)snprintf(parent_rel, sizeof(parent_rel), "%s", rel_path);
        char *slash = strrchr(parent_rel, '/');
        if (slash != NULL) {
            *slash = '\0';
            rc = pkg_mkdirs_under(stage_dir, parent_rel);
            if (rc != PKG_OK) {
                goto fail;
            }
        }
        if (!pkg_fmt_path(dst_abs, sizeof(dst_abs), "%s/%s", stage_dir, rel_path)) {
            rc = PKG_ERR_INVALID;
            goto fail;
        }

        if (typeflag == '2') {
            char link_tgt[101];
            if (size_u64 != 0U) {
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
            memcpy(link_tgt, hdr + 157U, 100U);
            link_tgt[100U] = '\0';
            if (!pkg_parse_symlink_target(rel_path, link_tgt)) {
                rc = PKG_ERR_ARCHIVE;
                pkg_errf(err_out, "unsafe symlink '%s' -> '%s'", rel_path, link_tgt);
                goto fail;
            }
            if (symlink(link_tgt, dst_abs) != 0) {
                rc = PKG_ERR_IO;
                goto fail;
            }
            (void)snprintf(et->paths[et->count], PKG_PATH_MAX, "%s", rel_path);
            et->hashes[et->count][0] = '\0';
            (void)snprintf(et->links[et->count], PKG_PATH_MAX, "%s", link_tgt);
            et->kinds[et->count] = 1U;
            ++et->count;
            continue;
        }

        /* Regular file: stream out while hashing SHA-256 in a single pass. */
        int fd = open(dst_abs, O_WRONLY | O_CREAT | O_EXCL, (mode_t)(mode_u64 & 0777U));
        if (fd < 0) {
            rc = PKG_ERR_IO;
            goto fail;
        }
        struct pkg_sha256_ctx sctx;
        uint8_t digest[32];
        uint8_t buf[4096];
        uint64_t left = size_u64;

        pkg_sha256_init(&sctx);
        while (left > 0U) {
            size_t want = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
            if (!gz_read_exact(gz, buf, want)) {
                (void)close(fd);
                rc = PKG_ERR_ARCHIVE;
                pkg_errf(err_out, "truncated file data for '%s'", rel_path);
                goto fail;
            }
            pkg_sha256_update(&sctx, buf, want);
            size_t woff = 0U;
            while (woff < want) {
                ssize_t wn = write(fd, buf + woff, want - woff);
                if (wn < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    (void)close(fd);
                    rc = PKG_ERR_IO;
                    goto fail;
                }
                woff += (size_t)wn;
            }
            left -= (uint64_t)want;
        }
        (void)chmod(dst_abs, (mode_t)(mode_u64 & 0777U));
        (void)close(fd);

        size_t rem = (size_t)(size_u64 % 512U);
        if (rem != 0U) {
            uint8_t pad[512];
            if (!gz_read_exact(gz, pad, 512U - rem)) {
                rc = PKG_ERR_ARCHIVE;
                goto fail;
            }
        }
        pkg_sha256_final(&sctx, digest);
        (void)snprintf(et->paths[et->count], PKG_PATH_MAX, "%s", rel_path);
        pkg_sha256_to_hex(digest, et->hashes[et->count]);
        et->links[et->count][0] = '\0';
        et->kinds[et->count] = 0U;
        ++et->count;
    }

    if (gzclose(gz) != Z_OK) {
        gz = NULL;
        rc = PKG_ERR_ARCHIVE;
        goto fail;
    }
    gz = NULL;

    if (raw_contents == NULL) {
        rc = PKG_ERR_ARCHIVE;
        pkg_errf(err_out, "package '%s' missing +CONTENTS", tgz_path);
        goto fail;
    }
    rc = pkg_manifest_parse_contents(raw_contents, manifest_out);
    if (rc != PKG_OK) {
        pkg_errf(err_out, "invalid +CONTENTS in '%s': %s", tgz_path, pkg_strerror(rc));
        goto fail;
    }
    if (raw_comment != NULL) {
        size_t cl = strlen(raw_comment);
        while (cl > 0U && (raw_comment[cl - 1U] == '\n' || raw_comment[cl - 1U] == '\r')) {
            --cl;
        }
        size_t take = cl < sizeof(manifest_out->comment) - 1U ? cl : sizeof(manifest_out->comment) - 1U;
        memcpy(manifest_out->comment, raw_comment, take);
        manifest_out->comment[take] = '\0';
    }

    /* Strict bijection: every extracted member must match +CONTENTS and vice versa. */
    if (et->count != manifest_out->file_count) {
        rc = PKG_ERR_ARCHIVE;
        pkg_errf(err_out, "archive file count (%zu) != +CONTENTS count (%zu)",
                 et->count, manifest_out->file_count);
        goto fail;
    }
    for (size_t i = 0U; i < manifest_out->file_count; ++i) {
        const struct pkg_file_entry *fe = &manifest_out->files[i];
        bool matched = false;

        for (size_t j = 0U; j < et->count; ++j) {
            if (strcmp(et->paths[j], fe->rel_path) != 0) {
                continue;
            }
            if (et->kinds[j] != fe->kind) {
                rc = PKG_ERR_ARCHIVE;
                pkg_errf(err_out, "member type mismatch for '%s'", fe->rel_path);
                goto fail;
            }
            if (fe->kind == 0U && strcmp(et->hashes[j], fe->sha256) != 0) {
                rc = PKG_ERR_HASH;
                pkg_errf(err_out, "SHA-256 mismatch for '%s'", fe->rel_path);
                goto fail;
            }
            if (fe->kind == 1U && strcmp(et->links[j], fe->link_target) != 0) {
                rc = PKG_ERR_ARCHIVE;
                pkg_errf(err_out, "symlink target mismatch for '%s'", fe->rel_path);
                goto fail;
            }
            matched = true;
            break;
        }
        if (!matched) {
            rc = PKG_ERR_ARCHIVE;
            pkg_errf(err_out, "file '%s' listed in +CONTENTS missing from archive", fe->rel_path);
            goto fail;
        }
    }

    free(et);
    *raw_contents_out = raw_contents;
    *raw_comment_out = raw_comment;
    *raw_desc_out = raw_desc;
    *raw_build_info_out = raw_binfo;
    return PKG_OK;

fail:
    if (gz != NULL) {
        (void)gzclose(gz);
    }
    free(et);
    free(raw_contents);
    free(raw_comment);
    free(raw_desc);
    free(raw_binfo);
    pkg_manifest_free(manifest_out);
    return rc;
}
