#include "user/posix_tool_utils/tu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint32_t sha256_k[64] = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32U - n));
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24)
        | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8)
        | (uint32_t)p[3];
}

static void sha256_transform(struct tu_sha256_ctx *ctx, const uint8_t blk[64])
{
    uint32_t w[64];

    for (size_t i = 0U; i < 16U; ++i) {
        w[i] = read_be32(blk + i * 4U);
    }
    for (size_t i = 16U; i < 64U; ++i) {
        uint32_t s0 = rotr32(w[i - 15U], 7U) ^ rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
        uint32_t s1 = rotr32(w[i - 2U], 17U) ^ rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);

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
        uint32_t s1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + sha256_k[i] + w[i];
        uint32_t s0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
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

void tu_sha256_init(struct tu_sha256_ctx *ctx)
{
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->bit_count = 0U;
    ctx->block_len = 0U;
}

void tu_sha256_update(struct tu_sha256_ctx *ctx, const uint8_t *data, size_t len)
{
    size_t off = 0U;

    if (len == 0U) {
        return;
    }
    ctx->bit_count += (uint64_t)len * 8U;
    if (ctx->block_len > 0U) {
        size_t need = 64U - ctx->block_len;
        size_t take = len < need ? len : need;

        memcpy(ctx->block + ctx->block_len, data, take);
        ctx->block_len += take;
        off += take;
        if (ctx->block_len == 64U) {
            sha256_transform(ctx, ctx->block);
            ctx->block_len = 0U;
        }
    }
    while (off + 64U <= len) {
        sha256_transform(ctx, data + off);
        off += 64U;
    }
    if (off < len) {
        ctx->block_len = len - off;
        memcpy(ctx->block, data + off, ctx->block_len);
    }
}

void tu_sha256_final(struct tu_sha256_ctx *ctx, uint8_t out[32])
{
    uint64_t bits = ctx->bit_count;

    ctx->block[ctx->block_len++] = 0x80U;
    if (ctx->block_len > 56U) {
        memset(ctx->block + ctx->block_len, 0, 64U - ctx->block_len);
        sha256_transform(ctx, ctx->block);
        ctx->block_len = 0U;
    }
    memset(ctx->block + ctx->block_len, 0, 56U - ctx->block_len);
    for (int i = 0; i < 8; ++i) {
        ctx->block[56 + i] = (uint8_t)((bits >> (56 - i * 8)) & 0xffU);
    }
    sha256_transform(ctx, ctx->block);
    for (size_t i = 0U; i < 8U; ++i) {
        tu_w32_be(out + i * 4U, ctx->state[i]);
    }
    ctx->block_len = 0U;
}

void tu_sha256_hex(const uint8_t digest[32], char out[65])
{
    static const char hex[16] = "0123456789abcdef";

    for (size_t i = 0U; i < 32U; ++i) {
        out[i * 2U] = hex[(digest[i] >> 4) & 0xfU];
        out[i * 2U + 1U] = hex[digest[i] & 0xfU];
    }
    out[64] = '\0';
}

static bool sha256_fd(int fd, uint8_t out[32])
{
    struct tu_sha256_ctx ctx;
    uint8_t buf[256];

    tu_sha256_init(&ctx);
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));

        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            break;
        }
        tu_sha256_update(&ctx, buf, (size_t)n);
    }
    tu_sha256_final(&ctx, out);
    return true;
}

static bool sha256_path(const char *path, uint8_t out[32])
{
    if (strcmp(path, "-") == 0) {
        return sha256_fd(STDIN_FILENO, out);
    }
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        return false;
    }
    bool ok = sha256_fd(fd, out);
    int saved = ok ? 0 : errno;

    (void)close(fd);
    if (!ok) {
        errno = saved;
    }
    return ok;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_check_line(const char *line, char hex_out[65], const char **name_out)
{
    size_t i = 0U;

    while (line[i] == ' ' || line[i] == '\t') {
        ++i;
    }
    for (size_t j = 0U; j < 64U; ++j) {
        int nib = hex_nibble(line[i + j]);

        if (nib < 0) {
            return false;
        }
        hex_out[j] = (char)tolower((unsigned char)line[i + j]);
    }
    hex_out[64] = '\0';
    i += 64U;
    if (line[i] != ' ' || (line[i + 1U] != ' ' && line[i + 1U] != '*')) {
        return false;
    }
    i += 2U;
    if (line[i] == '\0') {
        return false;
    }
    *name_out = line + i;
    return true;
}

static int check_list_file(const char *list_path, bool quiet, bool status_only, bool warn)
{
    size_t sz = 0U;
    uint8_t *data = (strcmp(list_path, "-") == 0)
        ? tu_read_fd(STDIN_FILENO, &sz)
        : tu_read_file(list_path, &sz);

    if (data == NULL) {
        if (!status_only) {
            (void)fprintf(stderr, "sha256sum: %s: %s\n", list_path, strerror(errno));
        }
        return 1;
    }
    size_t line_no = 0U;
    size_t pos = 0U;
    size_t checked = 0U;
    size_t bad_fmt = 0U;
    size_t bad_read = 0U;
    size_t bad_sum = 0U;

    while (pos < sz) {
        size_t start = pos;

        while (pos < sz && data[pos] != '\n') {
            ++pos;
        }
        size_t len = pos - start;

        if (pos < sz && data[pos] == '\n') {
            ++pos;
        }
        while (len > 0U && data[start + len - 1U] == '\r') {
            --len;
        }
        ++line_no;
        if (len == 0U) {
            continue;
        }
        char *line = (char *)malloc(len + 1U);

        if (line == NULL) {
            free(data);
            return 1;
        }
        memcpy(line, data + start, len);
        line[len] = '\0';

        char want[65];
        const char *fname = NULL;

        if (!parse_check_line(line, want, &fname)) {
            ++bad_fmt;
            if (warn && !status_only) {
                (void)fprintf(
                    stderr, "sha256sum: %s: %zu: improperly formatted SHA256 checksum line\n",
                    list_path, line_no
                );
            }
            free(line);
            continue;
        }
        ++checked;
        uint8_t digest[32];

        if (!sha256_path(fname, digest)) {
            ++bad_read;
            if (!status_only) {
                (void)fprintf(stderr, "sha256sum: %s: %s\n", fname, strerror(errno));
                (void)printf("%s: FAILED open or read\n", fname);
            }
        } else {
            char got[65];

            tu_sha256_hex(digest, got);
            if (strcmp(got, want) == 0) {
                if (!quiet && !status_only) {
                    (void)printf("%s: OK\n", fname);
                }
            } else {
                ++bad_sum;
                if (!status_only) {
                    (void)printf("%s: FAILED\n", fname);
                }
            }
        }
        free(line);
    }
    free(data);

    if (checked == 0U) {
        if (!status_only) {
            (void)fprintf(
                stderr, "sha256sum: %s: no properly formatted checksum lines found\n", list_path
            );
        }
        return 1;
    }
    if (!status_only && bad_fmt > 0U) {
        (void)fprintf(stderr, "sha256sum: WARNING: %zu line(s) improperly formatted\n", bad_fmt);
    }
    if (!status_only && bad_read > 0U) {
        (void)fprintf(stderr, "sha256sum: WARNING: %zu listed file(s) could not be read\n", bad_read);
    }
    if (!status_only && bad_sum > 0U) {
        (void)fprintf(stderr, "sha256sum: WARNING: %zu computed checksum(s) did NOT match\n", bad_sum);
    }
    return (bad_read == 0U && bad_sum == 0U) ? 0 : 1;
}

int tu_cmd_sha256sum(int argc, char **argv)
{
    bool check_mode = false;
    bool binary_mode = false;
    bool quiet = false;
    bool status_only = false;
    bool warn = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--check") == 0) {
            check_mode = true;
        } else if (strcmp(argv[i], "--binary") == 0) {
            binary_mode = true;
        } else if (strcmp(argv[i], "--text") == 0) {
            binary_mode = false;
        } else if (strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "--status") == 0) {
            status_only = true;
        } else if (strcmp(argv[i], "--warn") == 0) {
            warn = true;
        } else if (argv[i][1] != '-') {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                switch (argv[i][k]) {
                case 'c': check_mode = true; break;
                case 'b': binary_mode = true; break;
                case 't': binary_mode = false; break;
                case 'q': quiet = true; break;
                case 's': status_only = true; break;
                case 'w': warn = true; break;
                default:
                    (void)fprintf(stderr, "sha256sum: invalid option -- '%c'\n", argv[i][k]);
                    return 2;
                }
            }
        } else {
            (void)fprintf(stderr, "sha256sum: unrecognized option '%s'\n", argv[i]);
            return 2;
        }
        ++i;
    }

    int rc = 0;

    if (check_mode) {
        if (i >= argc) {
            return check_list_file("-", quiet, status_only, warn);
        }
        for (; i < argc; ++i) {
            if (check_list_file(argv[i], quiet, status_only, warn) != 0) {
                rc = 1;
            }
        }
        return rc;
    }

    if (i >= argc) {
        uint8_t digest[32];
        char hex[65];

        if (!sha256_fd(STDIN_FILENO, digest)) {
            (void)fprintf(stderr, "sha256sum: -: %s\n", strerror(errno));
            return 1;
        }
        tu_sha256_hex(digest, hex);
        (void)printf("%s %c-\n", hex, binary_mode ? '*' : ' ');
        return 0;
    }

    for (; i < argc; ++i) {
        uint8_t digest[32];
        char hex[65];

        if (!sha256_path(argv[i], digest)) {
            (void)fprintf(stderr, "sha256sum: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        tu_sha256_hex(digest, hex);
        (void)printf("%s %c%s\n", hex, binary_mode ? '*' : ' ', argv[i]);
    }
    return rc;
}
