#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    GZIP_ID1 = 0x1f,
    GZIP_ID2 = 0x8b,
    GZIP_CM_DEFLATE = 8,
    GZIP_FTEXT = 0x01,
    GZIP_FHCRC = 0x02,
    GZIP_FEXTRA = 0x04,
    GZIP_FNAME = 0x08,
    GZIP_FCOMMENT = 0x10,
    GZIP_FRESERVED = 0xe0,
    GZIP_MAX_DECOMPRESS = 16U * 1024U * 1024U,
};

static const char *gz_basename(const char *path)
{
    const char *sl = strrchr(path, '/');

    return sl != NULL ? (sl + 1) : path;
}

bool tu_gzip_compress(
    const uint8_t *in,
    size_t in_len,
    int level,
    const char *orig_name,
    uint32_t mtime,
    struct tu_buf *out
)
{
    uint8_t hdr[10];
    uint8_t flg = 0U;
    const char *bname = (orig_name != NULL && orig_name[0] != '\0') ? gz_basename(orig_name) : NULL;

    if (bname != NULL && bname[0] != '\0') {
        flg |= GZIP_FNAME;
    }
    hdr[0] = GZIP_ID1;
    hdr[1] = GZIP_ID2;
    hdr[2] = GZIP_CM_DEFLATE;
    hdr[3] = flg;
    tu_w32(hdr + 4U, mtime);
    hdr[8] = level >= 9 ? 2U : (level <= 1 ? 4U : 0U);
    hdr[9] = 3U; /* Unix OS */
    if (!tu_buf_append(out, hdr, sizeof(hdr))) {
        return false;
    }
    if (bname != NULL && bname[0] != '\0') {
        if (!tu_buf_append(out, bname, strlen(bname) + 1U)) {
            return false;
        }
    }
    if (!tu_deflate_compress(in, in_len, level, out)) {
        return false;
    }
    uint8_t trl[8];

    tu_w32(trl, tu_crc32(in, in_len));
    tu_w32(trl + 4U, (uint32_t)(in_len & UINT32_C(0xffffffff)));
    return tu_buf_append(out, trl, sizeof(trl));
}

static void gz_set_err(char *err_buf, size_t err_cap, const char *msg)
{
    if (err_buf != NULL && err_cap > 0U) {
        (void)snprintf(err_buf, err_cap, "%s", msg);
    }
}

static bool gz_parse_header(
    const uint8_t *in,
    size_t in_len,
    size_t pos,
    size_t *data_off_out,
    const char **fname_out,
    char *err_buf,
    size_t err_cap
)
{
    if (fname_out != NULL) {
        *fname_out = NULL;
    }
    if (in_len - pos < 18U) {
        gz_set_err(err_buf, err_cap, "unexpected end of file");
        return false;
    }
    if (in[pos] != GZIP_ID1 || in[pos + 1U] != GZIP_ID2) {
        gz_set_err(err_buf, err_cap, "not in gzip format");
        return false;
    }
    if (in[pos + 2U] != GZIP_CM_DEFLATE) {
        gz_set_err(err_buf, err_cap, "unsupported compression method");
        return false;
    }
    uint8_t flg = in[pos + 3U];

    if ((flg & GZIP_FRESERVED) != 0U) {
        gz_set_err(err_buf, err_cap, "invalid gzip header flags");
        return false;
    }
    size_t cur = pos + 10U;

    if ((flg & GZIP_FEXTRA) != 0U) {
        if (in_len - cur < 2U) {
            gz_set_err(err_buf, err_cap, "truncated gzip extra field");
            return false;
        }
        uint16_t xlen = tu_r16(in + cur);

        cur += 2U;
        if (in_len - cur < (size_t)xlen) {
            gz_set_err(err_buf, err_cap, "truncated gzip extra data");
            return false;
        }
        cur += (size_t)xlen;
    }
    if ((flg & GZIP_FNAME) != 0U) {
        const uint8_t *nul = (const uint8_t *)memchr(in + cur, 0, in_len - cur);

        if (nul == NULL) {
            gz_set_err(err_buf, err_cap, "truncated gzip filename");
            return false;
        }
        if (fname_out != NULL) {
            *fname_out = (const char *)(in + cur);
        }
        cur = (size_t)(nul - in) + 1U;
    }
    if ((flg & GZIP_FCOMMENT) != 0U) {
        const uint8_t *nul = (const uint8_t *)memchr(in + cur, 0, in_len - cur);

        if (nul == NULL) {
            gz_set_err(err_buf, err_cap, "truncated gzip comment");
            return false;
        }
        cur = (size_t)(nul - in) + 1U;
    }
    if ((flg & GZIP_FHCRC) != 0U) {
        if (in_len - cur < 2U) {
            gz_set_err(err_buf, err_cap, "truncated gzip header CRC");
            return false;
        }
        uint16_t want = tu_r16(in + cur);
        uint16_t got = (uint16_t)(tu_crc32(in + pos, cur - pos) & 0xffffU);

        if (want != got) {
            gz_set_err(err_buf, err_cap, "gzip header CRC mismatch");
            return false;
        }
        cur += 2U;
    }
    if (in_len - cur < 8U) {
        gz_set_err(err_buf, err_cap, "unexpected end of file");
        return false;
    }
    *data_off_out = cur;
    return true;
}

bool tu_gzip_decompress(
    const uint8_t *in,
    size_t in_len,
    struct tu_buf *out,
    size_t max_out,
    char *err_buf,
    size_t err_cap
)
{
    if (in_len == 0U) {
        gz_set_err(err_buf, err_cap, "unexpected end of file");
        return false;
    }
    size_t pos = 0U;

    while (pos < in_len) {
        size_t data_off = 0U;

        if (!gz_parse_header(in, in_len, pos, &data_off, NULL, err_buf, err_cap)) {
            return false;
        }
        size_t member_out_start = out->len;
        size_t consumed = 0U;

        if (!tu_deflate_decompress(in + data_off, in_len - data_off, &consumed, out, max_out)) {
            gz_set_err(err_buf, err_cap, "invalid compressed data--format violated");
            return false;
        }
        size_t trl_off = data_off + consumed;

        if (in_len - trl_off < 8U) {
            gz_set_err(err_buf, err_cap, "unexpected end of file in trailer");
            return false;
        }
        size_t member_len = out->len - member_out_start;
        uint32_t want_crc = tu_r32(in + trl_off);
        uint32_t want_isize = tu_r32(in + trl_off + 4U);
        uint32_t got_crc = tu_crc32(
            member_len > 0U ? (out->data + member_out_start) : (const uint8_t *)"",
            member_len
        );
        uint32_t got_isize = (uint32_t)(member_len & UINT32_C(0xffffffff));

        if (got_crc != want_crc) {
            gz_set_err(err_buf, err_cap, "invalid compressed data--crc error");
            return false;
        }
        if (got_isize != want_isize) {
            gz_set_err(err_buf, err_cap, "invalid compressed data--length error");
            return false;
        }
        pos = trl_off + 8U;
    }
    return true;
}

static uint8_t *gz_read_fd_all(int fd, size_t *size_out)
{
    struct tu_buf buf = {0};
    uint8_t tmp[256];

    for (;;) {
        ssize_t n = read(fd, tmp, sizeof(tmp));

        if (n < 0) {
            if (errno == EINTR) continue;
            tu_buf_free(&buf);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        if (!tu_buf_append(&buf, tmp, (size_t)n)) {
            tu_buf_free(&buf);
            return NULL;
        }
    }
    if (buf.data == NULL) {
        buf.data = (uint8_t *)malloc(1U);
        if (buf.data == NULL) {
            return NULL;
        }
        buf.data[0] = 0U;
    }
    *size_out = buf.len;
    return buf.data;
}

static bool gz_write_fd_all(int fd, const uint8_t *data, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) {
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

static bool gz_has_suffix(const char *s, const char *suf)
{
    const char *base = gz_basename(s);
    size_t bl = strlen(base);
    size_t fl = strlen(suf);

    return bl > fl && strcmp(base + bl - fl, suf) == 0;
}

static char *gz_make_decomp_name(const char *path)
{
    size_t len = strlen(path);

    if (gz_has_suffix(path, ".gz")) {
        char *out = (char *)malloc(len - 2U);

        if (out == NULL) return NULL;
        memcpy(out, path, len - 3U);
        out[len - 3U] = '\0';
        return out;
    }
    if (gz_has_suffix(path, ".tgz")) {
        char *out = (char *)malloc(len + 1U);

        if (out == NULL) return NULL;
        memcpy(out, path, len - 4U);
        memcpy(out + len - 4U, ".tar", 5U);
        return out;
    }
    if (gz_has_suffix(path, ".z") || gz_has_suffix(path, ".Z")) {
        char *out = (char *)malloc(len - 1U);

        if (out == NULL) return NULL;
        memcpy(out, path, len - 2U);
        out[len - 2U] = '\0';
        return out;
    }
    return NULL;
}

struct gz_opts {
    const char *prog;
    bool decomp;
    bool to_stdout;
    bool keep;
    bool force;
    bool test_only;
    bool list_only;
    bool quiet;
    int level;
};

static int gz_process_one(const struct gz_opts *opt, const char *path, bool *listed_hdr)
{
    bool is_stdin = (path == NULL || strcmp(path, "-") == 0);
    size_t in_len = 0U;
    uint32_t mode = 0644U;
    uint32_t mtime = 0U;
    uint8_t *in_data = NULL;

    if (is_stdin) {
        in_data = gz_read_fd_all(STDIN_FILENO, &in_len);
        if (in_data == NULL) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: stdin: read error\n", opt->prog);
            return 1;
        }
    } else {
        struct stat st;

        if (stat(path, &st) != 0) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: %s: %s\n", opt->prog, path, strerror(errno));
            return 1;
        }
        if (S_ISDIR(st.st_mode)) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: %s is a directory -- ignored\n", opt->prog, path);
            return 1;
        }
        mode = (uint32_t)(st.st_mode & 0777U);
        mtime = (uint32_t)st.st_mtime;
        in_data = tu_read_file(path, &in_len);
        if (in_data == NULL) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: %s: %s\n", opt->prog, path, strerror(errno));
            return 1;
        }
    }

    if (opt->list_only) {
        size_t data_off = 0U;
        const char *fname = NULL;
        char err[96] = {0};

        if (!gz_parse_header(in_data, in_len, 0U, &data_off, &fname, err, sizeof(err))) {
            if (!opt->quiet) {
                (void)fprintf(stderr, "%s: %s: %s\n", opt->prog, is_stdin ? "stdin" : path, err);
            }
            free(in_data);
            return 1;
        }
        uint32_t uncomp = tu_r32(in_data + in_len - 4U);
        char *derived = (!is_stdin && fname == NULL) ? gz_make_decomp_name(path) : NULL;
        const char *disp = fname != NULL ? fname : (derived != NULL ? derived : (is_stdin ? "stdout" : path));
        int64_t pct10 = 0;

        if (uncomp > 0U) {
            int64_t diff = (int64_t)uncomp - (int64_t)in_len;

            pct10 = (diff * 1000LL) / (int64_t)uncomp;
        }
        if (!*listed_hdr) {
            (void)printf("         compressed        uncompressed  ratio uncompressed_name\n");
            *listed_hdr = true;
        }
        bool neg = pct10 < 0;
        uint64_t ap = neg ? (uint64_t)(-(pct10 + 1)) + 1ULL : (uint64_t)pct10;
        char rbuf[32];

        (void)snprintf(
            rbuf, sizeof(rbuf), "%s%llu.%u%%",
            neg ? "-" : "", (unsigned long long)(ap / 10ULL), (unsigned)(ap % 10ULL)
        );
        (void)printf("%19zu %19lu %6s %s\n", in_len, (unsigned long)uncomp, rbuf, disp);
        free(derived);
        free(in_data);
        return 0;
    }

    struct tu_buf out = {0};
    char err[96] = {0};

    if (opt->decomp || opt->test_only) {
        if (!tu_gzip_decompress(in_data, in_len, &out, GZIP_MAX_DECOMPRESS, err, sizeof(err))) {
            if (!opt->quiet) {
                (void)fprintf(stderr, "%s: %s: %s\n", opt->prog, is_stdin ? "stdin" : path, err);
            }
            tu_buf_free(&out);
            free(in_data);
            return 1;
        }
        if (opt->test_only) {
            tu_buf_free(&out);
            free(in_data);
            return 0;
        }
        if (is_stdin || opt->to_stdout) {
            bool ok = gz_write_fd_all(STDOUT_FILENO, out.data != NULL ? out.data : (const uint8_t *)"", out.len);

            tu_buf_free(&out);
            free(in_data);
            if (!ok) {
                if (!opt->quiet) (void)fprintf(stderr, "%s: write error\n", opt->prog);
                return 1;
            }
            return 0;
        }
        char *dst = gz_make_decomp_name(path);

        if (dst == NULL) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: %s: unknown suffix -- ignored\n", opt->prog, path);
            tu_buf_free(&out);
            free(in_data);
            return 1;
        }
        if (!opt->force) {
            struct stat dst_st;

            if (stat(dst, &dst_st) == 0) {
                if (!opt->quiet) (void)fprintf(stderr, "%s: %s already exists\n", opt->prog, dst);
                free(dst);
                tu_buf_free(&out);
                free(in_data);
                return 1;
            }
        }
        bool ok = tu_write_file_atomic(dst, out.data != NULL ? out.data : (const uint8_t *)"", out.len, mode);

        if (!ok) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: %s: %s\n", opt->prog, dst, strerror(errno));
            free(dst);
            tu_buf_free(&out);
            free(in_data);
            return 1;
        }
        if (!opt->keep) {
            (void)unlink(path);
        }
        free(dst);
        tu_buf_free(&out);
        free(in_data);
        return 0;
    }

    /* Compression mode */
    if (!is_stdin && !opt->to_stdout && !opt->force && gz_has_suffix(path, ".gz")) {
        if (!opt->quiet) (void)fprintf(stderr, "%s: %s already has .gz suffix -- unchanged\n", opt->prog, path);
        free(in_data);
        return 1;
    }
    if (!tu_gzip_compress(in_data, in_len, opt->level, is_stdin ? NULL : path, mtime, &out)) {
        if (!opt->quiet) (void)fprintf(stderr, "%s: out of memory\n", opt->prog);
        tu_buf_free(&out);
        free(in_data);
        return 1;
    }
    if (is_stdin || opt->to_stdout) {
        bool ok = gz_write_fd_all(STDOUT_FILENO, out.data, out.len);

        tu_buf_free(&out);
        free(in_data);
        if (!ok) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: write error\n", opt->prog);
            return 1;
        }
        return 0;
    }
    size_t plen = strlen(path);
    char *dst = (char *)malloc(plen + 4U);

    if (dst == NULL) {
        tu_buf_free(&out);
        free(in_data);
        return 1;
    }
    memcpy(dst, path, plen);
    memcpy(dst + plen, ".gz", 4U);
    if (!opt->force) {
        struct stat dst_st;

        if (stat(dst, &dst_st) == 0) {
            if (!opt->quiet) (void)fprintf(stderr, "%s: %s already exists\n", opt->prog, dst);
            free(dst);
            tu_buf_free(&out);
            free(in_data);
            return 1;
        }
    }
    bool ok = tu_write_file_atomic(dst, out.data, out.len, mode);

    if (!ok) {
        if (!opt->quiet) (void)fprintf(stderr, "%s: %s: %s\n", opt->prog, dst, strerror(errno));
        free(dst);
        tu_buf_free(&out);
        free(in_data);
        return 1;
    }
    if (!opt->keep) {
        (void)unlink(path);
    }
    free(dst);
    tu_buf_free(&out);
    free(in_data);
    return 0;
}

static int gz_run(int argc, char **argv, const char *prog, bool def_decomp, bool def_stdout)
{
    struct gz_opts opt = {
        .prog = prog,
        .decomp = def_decomp,
        .to_stdout = def_stdout,
        .keep = false,
        .force = false,
        .test_only = false,
        .list_only = false,
        .quiet = false,
        .level = 6,
    };
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--decompress") == 0 || strcmp(argv[i], "--uncompress") == 0) {
            opt.decomp = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--stdout") == 0 || strcmp(argv[i], "--to-stdout") == 0) {
            opt.to_stdout = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--keep") == 0) {
            opt.keep = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--force") == 0) {
            opt.force = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--test") == 0) {
            opt.test_only = true;
            opt.decomp = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--list") == 0) {
            opt.list_only = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--quiet") == 0) {
            opt.quiet = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--fast") == 0) {
            opt.level = 1;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--best") == 0) {
            opt.level = 9;
            ++i;
            continue;
        }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'd') opt.decomp = true;
            else if (*p == 'c') opt.to_stdout = true;
            else if (*p == 'k') opt.keep = true;
            else if (*p == 'f') opt.force = true;
            else if (*p == 't') { opt.test_only = true; opt.decomp = true; }
            else if (*p == 'l') opt.list_only = true;
            else if (*p == 'q') opt.quiet = true;
            else if (*p == 'n' || *p == 'N' || *p == 'v') { /* accepted compatibility flags */ }
            else if (*p >= '1' && *p <= '9') opt.level = *p - '0';
            else {
                (void)fprintf(stderr, "%s: invalid option '-%c'\n", prog, *p);
                return 1;
            }
        }
        ++i;
    }

    int rc = 0;
    bool listed_hdr = false;

    if (i >= argc) {
        rc = gz_process_one(&opt, NULL, &listed_hdr);
    } else {
        for (; i < argc; ++i) {
            if (gz_process_one(&opt, argv[i], &listed_hdr) != 0) {
                rc = 1;
            }
        }
    }
    return rc;
}

int tu_cmd_gzip(int argc, char **argv)
{
    return gz_run(argc, argv, "gzip", false, false);
}

int tu_cmd_gunzip(int argc, char **argv)
{
    return gz_run(argc, argv, "gunzip", true, false);
}

int tu_cmd_zcat(int argc, char **argv)
{
    return gz_run(argc, argv, "zcat", true, true);
}
