#include "user/posix_base_utils/bu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <limits.h>
#include <regex.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ==================== cksum (POSIX IEEE 802.3 CRC-32) ==================== */

static uint32_t cksum_step(uint32_t crc, uint8_t b)
{
    crc ^= (uint32_t)b << 24;
    for (int bit = 0; bit < 8; ++bit) {
        if ((crc & 0x80000000U) != 0U) {
            crc = (crc << 1) ^ 0x04C11DB7U;
        } else {
            crc <<= 1;
        }
    }
    return crc;
}

static bool cksum_stream(FILE *fp, const char *name)
{
    uint32_t crc = 0U;
    uint64_t len = 0U;
    int ch;

    while ((ch = fgetc(fp)) != EOF) {
        crc = cksum_step(crc, (uint8_t)ch);
        ++len;
    }
    if (ferror(fp)) return false;
    {
        uint64_t n = len;
        while (n > 0) {
            crc = cksum_step(crc, (uint8_t)(n & 0xFFU));
            n >>= 8;
        }
    }
    crc = ~crc;
    if (name != NULL) (void)printf("%u %llu %s\n", crc, (unsigned long long)len, name);
    else (void)printf("%u %llu\n", crc, (unsigned long long)len);
    return true;
}

int bu_cmd_cksum(int argc, char **argv)
{
    int i = 1;
    int rc = 0;

    if (i < argc && strcmp(argv[i], "--") == 0) ++i;
    if (i == argc) {
        if (!cksum_stream(stdin, NULL)) rc = 1;
    } else {
        for (; i < argc; ++i) {
            FILE *fp = fopen(argv[i], "rb");
            if (fp == NULL) {
                (void)fprintf(stderr, "cksum: cannot open %s\n", argv[i]);
                rc = 1;
                continue;
            }
            if (!cksum_stream(fp, argv[i])) rc = 1;
            (void)fclose(fp);
        }
    }
    (void)fflush(stdout);
    return rc;
}

/* ==================== od ==================== */

struct od_fmt {
    char type;   /* 'o', 'x', 'd', 'u', 'c', 'a' */
    int width;   /* 1, 2, 4, 8 */
};

static void od_print_addr(uint64_t off, char radix)
{
    if (radix == 'n') return;
    if (radix == 'd') (void)printf("%07llu", (unsigned long long)off);
    else if (radix == 'x') (void)printf("%06llx", (unsigned long long)off);
    else (void)printf("%07llo", (unsigned long long)off);
}

static void od_print_row(const uint8_t *buf, size_t n, struct od_fmt fmt)
{
    if (fmt.type == 'c' || fmt.type == 'a') {
        static const char *const ascii_names[32] = {
            "nul","soh","stx","etx","eot","enq","ack","bel",
            " bs"," ht"," nl"," vt"," ff"," cr"," so"," si",
            "dle","dc1","dc2","dc3","dc4","nak","syn","etb",
            "can"," em","sub","esc"," fs"," gs"," rs"," us"
        };
        for (size_t i = 0; i < n; ++i) {
            uint8_t c = buf[i];
            if (fmt.type == 'a') {
                uint8_t lo = c & 0x7FU;
                if (lo < 32) (void)printf(" %3s", ascii_names[lo]);
                else if (lo == 127) (void)fputs(" del", stdout);
                else if (lo == ' ') (void)fputs("  sp", stdout);
                else (void)printf("   %c", (char)lo);
            } else {
                if (c == '\0') (void)fputs("  \\0", stdout);
                else if (c == '\a') (void)fputs("  \\a", stdout);
                else if (c == '\b') (void)fputs("  \\b", stdout);
                else if (c == '\f') (void)fputs("  \\f", stdout);
                else if (c == '\n') (void)fputs("  \\n", stdout);
                else if (c == '\r') (void)fputs("  \\r", stdout);
                else if (c == '\t') (void)fputs("  \\t", stdout);
                else if (c == '\v') (void)fputs("  \\v", stdout);
                else if (c >= 0x20U && c < 0x7FU) (void)printf("   %c", (char)c);
                else (void)printf(" %03o", c);
            }
        }
        return;
    }
    size_t step = (size_t)fmt.width;
    for (size_t i = 0; i < n; i += step) {
        uint64_t uv = 0;
        size_t avail = n - i < step ? n - i : step;
        for (size_t k = 0; k < avail; ++k) {
            uv |= ((uint64_t)buf[i + k]) << (8U * k);
        }
        if (fmt.type == 'x') {
            (void)printf(" %0*llx", (int)(step * 2U), (unsigned long long)uv);
        } else if (fmt.type == 'o') {
            int w = step == 1 ? 3 : (step == 2 ? 6 : (step == 4 ? 11 : 22));
            (void)printf(" %0*llo", w, (unsigned long long)uv);
        } else if (fmt.type == 'u') {
            int w = step == 1 ? 3 : (step == 2 ? 5 : (step == 4 ? 10 : 20));
            (void)printf(" %*llu", w, (unsigned long long)uv);
        } else {
            int64_t sv;
            if (step == 1) sv = (int8_t)uv;
            else if (step == 2) sv = (int16_t)uv;
            else if (step == 4) sv = (int32_t)uv;
            else sv = (int64_t)uv;
            int w = step == 1 ? 4 : (step == 2 ? 6 : (step == 4 ? 11 : 20));
            (void)printf(" %*lld", w, (long long)sv);
        }
    }
}

int bu_cmd_od(int argc, char **argv)
{
    char addr_radix = 'o';
    size_t skip = 0;
    size_t max_bytes = SIZE_MAX;
    bool verbose = false;
    struct od_fmt fmts[8];
    size_t nfmts = 0;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-v") == 0) { verbose = true; ++i; }
        else if (strcmp(argv[i], "-A") == 0 && i + 1 < argc) {
            addr_radix = argv[++i][0];
            if (addr_radix != 'd' && addr_radix != 'o' && addr_radix != 'x' && addr_radix != 'n') return 1;
            ++i;
        } else if (strcmp(argv[i], "-j") == 0 && i + 1 < argc) {
            if (!bu_parse_size_suffix(argv[++i], &skip)) return 1;
            ++i;
        } else if (strcmp(argv[i], "-N") == 0 && i + 1 < argc) {
            if (!bu_parse_size_suffix(argv[++i], &max_bytes)) return 1;
            ++i;
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            const char *s = argv[++i];
            if (*s == '\0') return 1;
            while (*s != '\0' && nfmts < 8U) {
                char t = *s++;
                int w;
                if (t != 'a' && t != 'c' && t != 'd' && t != 'o' && t != 'u' && t != 'x') {
                    return 1;
                }
                w = (t == 'a' || t == 'c') ? 1 : 4;
                if (t != 'a' && t != 'c') {
                    if (*s == 'C') { w = 1; ++s; }
                    else if (*s == 'S') { w = 2; ++s; }
                    else if (*s == 'I') { w = 4; ++s; }
                    else if (*s == 'L') { w = 8; ++s; }
                    else if (*s == '1' || *s == '2' || *s == '4' || *s == '8') { w = *s++ - '0'; }
                    else if (isdigit((unsigned char)*s)) return 1;
                }
                fmts[nfmts++] = (struct od_fmt){.type = t, .width = w};
            }
            ++i;
        } else if (strcmp(argv[i], "-b") == 0 && nfmts < 8U) { fmts[nfmts++] = (struct od_fmt){'o', 1}; ++i; }
        else if (strcmp(argv[i], "-c") == 0 && nfmts < 8U) { fmts[nfmts++] = (struct od_fmt){'c', 1}; ++i; }
        else if (strcmp(argv[i], "-o") == 0 && nfmts < 8U) { fmts[nfmts++] = (struct od_fmt){'o', 2}; ++i; }
        else if (strcmp(argv[i], "-d") == 0 && nfmts < 8U) { fmts[nfmts++] = (struct od_fmt){'u', 2}; ++i; }
        else if (strcmp(argv[i], "-s") == 0 && nfmts < 8U) { fmts[nfmts++] = (struct od_fmt){'d', 2}; ++i; }
        else if (strcmp(argv[i], "-x") == 0 && nfmts < 8U) { fmts[nfmts++] = (struct od_fmt){'x', 2}; ++i; }
        else return 1;
    }
    if (nfmts == 0) fmts[nfmts++] = (struct od_fmt){'o', 2};

    char *def_f[1] = {"-"};
    int nf = argc - i;
    char **files = nf > 0 ? argv + i : def_f;
    if (nf == 0) nf = 1;

    uint8_t row[16], prev[16];
    size_t row_n = 0;
    bool has_prev = false, printed_star = false;
    uint64_t off = 0, skipped = 0, read_total = 0;
    int rc = 0;

    for (int f = 0; f < nf && read_total < max_bytes; ++f) {
        bool nc = strcmp(files[f], "-") != 0;
        FILE *fp = nc ? fopen(files[f], "rb") : stdin;
        if (fp == NULL) { rc = 1; continue; }
        int ch;
        while (read_total < max_bytes && (ch = fgetc(fp)) != EOF) {
            if (skipped < skip) { ++skipped; ++off; continue; }
            row[row_n++] = (uint8_t)ch;
            ++read_total;
            if (row_n == 16U) {
                if (!verbose && has_prev && memcmp(row, prev, 16U) == 0) {
                    if (!printed_star) { (void)puts("*"); printed_star = true; }
                } else {
                    printed_star = false;
                    for (size_t k = 0; k < nfmts; ++k) {
                        if (k == 0) od_print_addr(off, addr_radix);
                        else if (addr_radix != 'n') (void)fputs("       ", stdout);
                        od_print_row(row, 16U, fmts[k]);
                        (void)putchar('\n');
                    }
                    memcpy(prev, row, 16U);
                    has_prev = true;
                }
                off += 16U;
                row_n = 0;
            }
        }
        if (nc) (void)fclose(fp);
    }
    if (row_n > 0) {
        for (size_t k = 0; k < nfmts; ++k) {
            if (k == 0) od_print_addr(off, addr_radix);
            else if (addr_radix != 'n') (void)fputs("       ", stdout);
            od_print_row(row, row_n, fmts[k]);
            (void)putchar('\n');
        }
        off += row_n;
    }
    if (addr_radix != 'n') {
        od_print_addr(off, addr_radix);
        (void)putchar('\n');
    }
    (void)fflush(stdout);
    return rc;
}

/* ==================== dd ==================== */

int bu_cmd_dd(int argc, char **argv)
{
    const char *if_path = NULL;
    const char *of_path = NULL;
    size_t ibs = 512U, obs = 512U;
    bool has_bs = false;
    size_t count = SIZE_MAX, skip = 0, seek = 0;
    bool conv_lcase = false, conv_ucase = false, conv_swab = false;
    bool conv_notrunc = false, conv_sync = false, conv_noerror = false;

    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "if=", 3) == 0) if_path = argv[i] + 3;
        else if (strncmp(argv[i], "of=", 3) == 0) of_path = argv[i] + 3;
        else if (strncmp(argv[i], "bs=", 3) == 0) {
            if (!bu_parse_size_suffix(argv[i] + 3, &ibs) || ibs == 0) return 1;
            obs = ibs;
            has_bs = true;
        } else if (strncmp(argv[i], "ibs=", 4) == 0) {
            if (!bu_parse_size_suffix(argv[i] + 4, &ibs) || ibs == 0) return 1;
        } else if (strncmp(argv[i], "obs=", 4) == 0) {
            if (!bu_parse_size_suffix(argv[i] + 4, &obs) || obs == 0) return 1;
        } else if (strncmp(argv[i], "count=", 6) == 0) {
            if (!bu_parse_size_suffix(argv[i] + 6, &count)) return 1;
        } else if (strncmp(argv[i], "skip=", 5) == 0) {
            if (!bu_parse_size_suffix(argv[i] + 5, &skip)) return 1;
        } else if (strncmp(argv[i], "seek=", 5) == 0) {
            if (!bu_parse_size_suffix(argv[i] + 5, &seek)) return 1;
        } else if (strncmp(argv[i], "conv=", 5) == 0) {
            const char *p = argv[i] + 5;
            while (*p != '\0') {
                const char *comma = strchr(p, ',');
                size_t len = comma != NULL ? (size_t)(comma - p) : strlen(p);
                if (len == 5 && memcmp(p, "lcase", 5) == 0) conv_lcase = true;
                else if (len == 5 && memcmp(p, "ucase", 5) == 0) conv_ucase = true;
                else if (len == 4 && memcmp(p, "swab", 4) == 0) conv_swab = true;
                else if (len == 7 && memcmp(p, "notrunc", 7) == 0) conv_notrunc = true;
                else if (len == 4 && memcmp(p, "sync", 4) == 0) conv_sync = true;
                else if (len == 7 && memcmp(p, "noerror", 7) == 0) conv_noerror = true;
                else return 1;
                p = comma != NULL ? comma + 1 : p + len;
            }
        } else {
            (void)fprintf(stderr, "dd: unknown operand %s\n", argv[i]);
            return 1;
        }
    }
    int in_fd = if_path != NULL ? open(if_path, O_RDONLY) : STDIN_FILENO;
    if (in_fd < 0) return 1;
    int out_flags = O_WRONLY | O_CREAT | (conv_notrunc ? 0 : O_TRUNC);
    int out_fd = of_path != NULL ? open(of_path, out_flags, 0666) : STDOUT_FILENO;
    if (out_fd < 0) {
        if (if_path != NULL) (void)close(in_fd);
        return 1;
    }
    uint8_t *ibuf = (uint8_t *)malloc(ibs);
    uint8_t *obuf = (uint8_t *)malloc(obs);
    if (ibuf == NULL || obuf == NULL) {
        free(ibuf); free(obuf);
        if (if_path != NULL) (void)close(in_fd);
        if (of_path != NULL) (void)close(out_fd);
        return 1;
    }
    for (size_t s = 0; s < skip; ++s) {
        ssize_t r = read(in_fd, ibuf, ibs);
        if (r <= 0) break;
    }
    if (seek > 0) {
        if (seek > (size_t)INT64_MAX / obs) {
            free(ibuf); free(obuf);
            if (if_path != NULL) (void)close(in_fd);
            if (of_path != NULL) (void)close(out_fd);
            return 1;
        }
        (void)lseek(out_fd, (off_t)(seek * obs), SEEK_SET);
    }
    size_t in_full = 0, in_part = 0, out_full = 0, out_part = 0, opos = 0;
    int rc = 0;
    for (size_t blk = 0; blk < count; ++blk) {
        ssize_t n = read(in_fd, ibuf, ibs);
        if (n < 0) {
            rc = 1;
            if (conv_noerror) {
                if (conv_sync) {
                    memset(ibuf, 0, ibs);
                    n = (ssize_t)ibs;
                } else {
                    continue;
                }
            } else {
                break;
            }
        }
        if (n == 0) break;
        size_t got = (size_t)n;
        if (got == ibs) ++in_full;
        else {
            ++in_part;
            if (conv_sync) {
                memset(ibuf + got, 0, ibs - got);
                got = ibs;
            }
        }
        if (conv_swab) {
            for (size_t k = 0; k + 1U < got; k += 2U) {
                uint8_t tmp = ibuf[k];
                ibuf[k] = ibuf[k + 1U];
                ibuf[k + 1U] = tmp;
            }
        }
        if (conv_lcase) {
            for (size_t k = 0; k < got; ++k) ibuf[k] = (uint8_t)tolower(ibuf[k]);
        } else if (conv_ucase) {
            for (size_t k = 0; k < got; ++k) ibuf[k] = (uint8_t)toupper(ibuf[k]);
        }
        if (has_bs && !conv_sync && !conv_swab && !conv_lcase && !conv_ucase) {
            ssize_t w = write(out_fd, ibuf, got);
            if (w != (ssize_t)got) { rc = 1; break; }
            if (got == obs) ++out_full;
            else ++out_part;
            continue;
        }
        size_t off = 0;
        while (off < got) {
            size_t take = obs - opos;
            if (take > got - off) take = got - off;
            memcpy(obuf + opos, ibuf + off, take);
            opos += take;
            off += take;
            if (opos == obs) {
                if (write(out_fd, obuf, obs) != (ssize_t)obs) { rc = 1; break; }
                ++out_full;
                opos = 0;
            }
        }
        if (rc != 0 && !conv_noerror) break;
    }
    if (rc == 0 && opos > 0) {
        if (write(out_fd, obuf, opos) != (ssize_t)opos) rc = 1;
        else ++out_part;
    }
    free(ibuf);
    free(obuf);
    if (if_path != NULL) (void)close(in_fd);
    if (of_path != NULL) (void)close(out_fd);
    (void)fprintf(stderr, "%zu+%zu records in\n%zu+%zu records out\n", in_full, in_part, out_full, out_part);
    return rc;
}

/* ==================== iconv ==================== */

int bu_cmd_iconv(int argc, char **argv)
{
    const char *from = "UTF-8";
    const char *to = "UTF-8";
    bool omit_invalid = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) { from = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) { to = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-c") == 0) { omit_invalid = true; ++i; }
        else if (strcmp(argv[i], "-s") == 0) { ++i; }
        else return 1;
    }
    iconv_t cd = iconv_open(to, from);
    if (cd == (iconv_t)-1) {
        (void)fprintf(stderr, "iconv: unsupported conversion %s -> %s\n", from, to);
        return 1;
    }
    char *def_f[1] = {"-"};
    int nf = argc - i;
    char **files = nf > 0 ? argv + i : def_f;
    if (nf == 0) nf = 1;
    char *inbuf = (char *)malloc(512U);
    char *outbuf = (char *)malloc(1024U);
    int rc = 0;
    if (inbuf == NULL || outbuf == NULL) {
        free(inbuf); free(outbuf);
        (void)iconv_close(cd);
        return 1;
    }
    for (int f = 0; f < nf; ++f) {
        bool nc = strcmp(files[f], "-") != 0;
        FILE *fp = nc ? fopen(files[f], "rb") : stdin;
        if (fp == NULL) { rc = 1; continue; }
        size_t rem = 0;
        bool file_err = false;
        for (;;) {
            size_t got = fread(inbuf + rem, 1U, 512U - rem, fp);
            size_t total = rem + got;
            if (total == 0) break;
            char *pin = inbuf;
            size_t inleft = total;
            while (inleft > 0) {
                char *pout = outbuf;
                size_t outleft = 1024U;
                size_t r = iconv(cd, &pin, &inleft, &pout, &outleft);
                if (pout > outbuf) {
                    (void)fwrite(outbuf, 1U, (size_t)(pout - outbuf), stdout);
                }
                if (r == (size_t)-1) {
                    if (errno == E2BIG) continue;
                    if (errno == EINVAL && got > 0) break;
                    if (errno == EILSEQ && omit_invalid) {
                        ++pin;
                        --inleft;
                        continue;
                    }
                    file_err = true;
                    rc = 1;
                    break;
                }
            }
            if (file_err) break;
            if (inleft > 0 && got > 0) {
                memmove(inbuf, pin, inleft);
                rem = inleft;
            } else {
                rem = 0;
                if (got == 0) break;
            }
        }
        if (nc) (void)fclose(fp);
    }
    free(inbuf);
    free(outbuf);
    (void)iconv_close(cd);
    (void)fflush(stdout);
    return rc;
}

/* ==================== printf ==================== */

static int pf_hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool pf_print_escaped(const char *s, bool is_b)
{
    for (const char *p = s; *p != '\0'; ++p) {
        if (*p != '\\' || p[1] == '\0') {
            (void)putchar(*p);
            continue;
        }
        ++p;
        if (is_b && *p == 'c') return false;
        if (*p == 'a') (void)putchar('\a');
        else if (*p == 'b') (void)putchar('\b');
        else if (*p == 'f') (void)putchar('\f');
        else if (*p == 'n') (void)putchar('\n');
        else if (*p == 'r') (void)putchar('\r');
        else if (*p == 't') (void)putchar('\t');
        else if (*p == 'v') (void)putchar('\v');
        else if (*p == '\\') (void)putchar('\\');
        else if (*p == '"' || *p == '\'') (void)putchar(*p);
        else if (*p >= '0' && *p <= '7') {
            unsigned int v = 0;
            int cnt = 0;
            if (is_b && *p == '0' && p[1] >= '0' && p[1] <= '7') ++p;
            while (cnt < 3 && *p >= '0' && *p <= '7') {
                v = v * 8U + (unsigned int)(*p - '0');
                ++p;
                ++cnt;
            }
            --p;
            (void)putchar((int)(v & 0xFFU));
        } else if (*p == 'x' && pf_hex(p[1]) >= 0) {
            unsigned int v = (unsigned int)pf_hex(*++p);
            if (pf_hex(p[1]) >= 0) v = (v << 4) | (unsigned int)pf_hex(*++p);
            (void)putchar((int)v);
        } else {
            (void)putchar('\\');
            (void)putchar(*p);
        }
    }
    return true;
}

static long long pf_arg_ll(const char *s)
{
    if (s == NULL || *s == '\0') return 0;
    if ((s[0] == '\'' || s[0] == '"') && s[1] != '\0') return (unsigned char)s[1];
    return strtoll(s, NULL, 0);
}

static unsigned long long pf_arg_ull(const char *s)
{
    if (s == NULL || *s == '\0') return 0;
    if ((s[0] == '\'' || s[0] == '"') && s[1] != '\0') return (unsigned char)s[1];
    return strtoull(s, NULL, 0);
}

int bu_cmd_printf(int argc, char **argv)
{
    int i = 1;
    if (i < argc && strcmp(argv[i], "--") == 0) ++i;
    if (i >= argc) {
        (void)fprintf(stderr, "printf: usage: printf format [argument...]\n");
        return 1;
    }
    const char *fmt = argv[i++];
    int arg_idx = i;
    bool stop = false;

    do {
        int start_idx = arg_idx;
        for (const char *p = fmt; *p != '\0' && !stop; ++p) {
            if (*p == '\\' && p[1] != '\0') {
                char seq[8];
                size_t k = 0;
                seq[k++] = *p++;
                seq[k++] = *p;
                if (*p >= '0' && *p <= '7') {
                    for (int d = 0; d < 2 && p[1] >= '0' && p[1] <= '7'; ++d) seq[k++] = *++p;
                } else if (*p == 'x' && pf_hex(p[1]) >= 0) {
                    seq[k++] = *++p;
                    if (pf_hex(p[1]) >= 0) seq[k++] = *++p;
                }
                seq[k] = '\0';
                (void)pf_print_escaped(seq, false);
                continue;
            }
            if (*p != '%') { (void)putchar(*p); continue; }
            if (p[1] == '%') { (void)putchar('%'); ++p; continue; }

            char spec[64];
            size_t sl = 0;
            bool seen_minus = false, seen_plus = false, seen_sp = false, seen_hash = false, seen_zero = false;
            spec[sl++] = *p++;
            while (*p == '-' || *p == '+' || *p == ' ' || *p == '#' || *p == '0') {
                bool add = false;
                if (*p == '-' && !seen_minus) { seen_minus = true; add = true; }
                else if (*p == '+' && !seen_plus) { seen_plus = true; add = true; }
                else if (*p == ' ' && !seen_sp) { seen_sp = true; add = true; }
                else if (*p == '#' && !seen_hash) { seen_hash = true; add = true; }
                else if (*p == '0' && !seen_zero) { seen_zero = true; add = true; }
                if (add && sl + 6U < sizeof(spec)) spec[sl++] = *p;
                ++p;
            }
            if (*p == '*') {
                const char *wa = arg_idx < argc ? argv[arg_idx++] : "0";
                long long wll = pf_arg_ll(wa);
                if (wll < 0) {
                    if (!seen_minus && sl + 6U < sizeof(spec)) { spec[sl++] = '-'; seen_minus = true; }
                    wll = (wll == LLONG_MIN) ? (long long)INT_MAX : -wll;
                }
                if (wll > INT_MAX) wll = INT_MAX;
                int wn = snprintf(spec + sl, sizeof(spec) - sl, "%d", (int)wll);
                if (wn < 0 || (size_t)wn + 6U >= sizeof(spec) - sl) return 1;
                sl += (size_t)wn;
                ++p;
            } else {
                while (isdigit((unsigned char)*p)) {
                    if (sl + 16U < sizeof(spec)) spec[sl++] = *p;
                    ++p;
                }
            }
            if (*p == '.') {
                ++p;
                if (*p == '*') {
                    const char *pa = arg_idx < argc ? argv[arg_idx++] : "0";
                    long long pr = pf_arg_ll(pa);
                    if (pr >= 0) {
                        if (pr > INT_MAX) pr = INT_MAX;
                        int pn = snprintf(spec + sl, sizeof(spec) - sl, ".%d", (int)pr);
                        if (pn < 0 || (size_t)pn + 6U >= sizeof(spec) - sl) return 1;
                        sl += (size_t)pn;
                    }
                    ++p;
                } else {
                    if (sl + 6U >= sizeof(spec)) return 1;
                    spec[sl++] = '.';
                    while (isdigit((unsigned char)*p)) {
                        if (sl + 6U < sizeof(spec)) spec[sl++] = *p;
                        ++p;
                    }
                }
            }
            char conv = *p;
            if (conv == '\0' || sl + 4U >= sizeof(spec)) break;
            const char *arg = arg_idx < argc ? argv[arg_idx++] : "";
            if (conv == 'b') {
                if (!pf_print_escaped(arg, true)) stop = true;
            } else if (conv == 's') {
                spec[sl++] = 's';
                spec[sl] = '\0';
                (void)printf(spec, arg);
            } else if (conv == 'c') {
                spec[sl++] = 'c';
                spec[sl] = '\0';
                (void)printf(spec, (int)(unsigned char)arg[0]);
            } else if (conv == 'd' || conv == 'i') {
                spec[sl++] = 'l'; spec[sl++] = 'l'; spec[sl++] = 'd'; spec[sl] = '\0';
                (void)printf(spec, pf_arg_ll(arg));
            } else if (conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X') {
                spec[sl++] = 'l'; spec[sl++] = 'l'; spec[sl++] = conv; spec[sl] = '\0';
                (void)printf(spec, pf_arg_ull(arg));
            } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G') {
                spec[sl++] = conv; spec[sl] = '\0';
                (void)printf(spec, arg[0] != '\0' ? strtod(arg, NULL) : 0.0);
            } else {
                (void)putchar(conv);
            }
        }
        if (arg_idx == start_idx) break;
    } while (arg_idx < argc && !stop);

    (void)fflush(stdout);
    return 0;
}

/* ==================== expr ==================== */

struct expr_ctx {
    int argc;
    char **argv;
    int pos;
    bool syntax_err;
    bool eval_err;
    bool suppress;
};

struct expr_val {
    bool is_num;
    long long num;
    char *str;
};

static void ev_free(struct expr_val *v)
{
    free(v->str);
    v->str = NULL;
}

static struct expr_val ev_num(long long n)
{
    char buf[32];
    (void)snprintf(buf, sizeof(buf), "%lld", n);
    size_t len = strlen(buf);
    char *s = (char *)malloc(len + 1U);
    if (s != NULL) memcpy(s, buf, len + 1U);
    return (struct expr_val){.is_num = true, .num = n, .str = s};
}

static struct expr_val ev_str(const char *s)
{
    char *end = NULL;
    size_t len = strlen(s);
    char *cp = (char *)malloc(len + 1U);
    if (cp != NULL) memcpy(cp, s, len + 1U);
    errno = 0;
    long long v = strtoll(s, &end, 10);
    bool is_n = (s[0] != '\0' && errno == 0 && end != s && *end == '\0'
        && (isdigit((unsigned char)s[0]) || (s[0] == '-' && isdigit((unsigned char)s[1]))));
    return (struct expr_val){.is_num = is_n, .num = is_n ? v : 0, .str = cp};
}

static bool ev_truth(const struct expr_val *v)
{
    if (v->is_num) return v->num != 0;
    return v->str != NULL && v->str[0] != '\0';
}

static const char *ex_peek(const struct expr_ctx *c)
{
    return c->pos < c->argc ? c->argv[c->pos] : NULL;
}

static struct expr_val ex_parse_or(struct expr_ctx *c);

static struct expr_val ex_parse_primary(struct expr_ctx *c)
{
    const char *t = ex_peek(c);
    if (t == NULL) { c->syntax_err = true; return ev_num(0); }
    if (strcmp(t, "(") == 0) {
        ++c->pos;
        struct expr_val v = ex_parse_or(c);
        if (ex_peek(c) != NULL && strcmp(ex_peek(c), ")") == 0) ++c->pos;
        else c->syntax_err = true;
        return v;
    }
    ++c->pos;
    return ev_str(t);
}

static struct expr_val ex_parse_colon(struct expr_ctx *c)
{
    struct expr_val lhs = ex_parse_primary(c);
    while (ex_peek(c) != NULL && strcmp(ex_peek(c), ":") == 0) {
        ++c->pos;
        struct expr_val rhs = ex_parse_primary(c);
        const char *str = lhs.str != NULL ? lhs.str : "";
        const char *pat = rhs.str != NULL ? rhs.str : "";
        size_t plen = strlen(pat);
        char *anchored = (char *)malloc(plen + 2U);
        struct expr_val res = ev_num(0);

        if (anchored != NULL) {
            if (pat[0] == '^') {
                memcpy(anchored, pat, plen + 1U);
            } else {
                anchored[0] = '^';
                memcpy(anchored + 1U, pat, plen + 1U);
            }
            if (!c->suppress) {
                regex_t re;
                if (regcomp(&re, anchored, 0) == 0) {
                    regmatch_t pm[2];
                    if (regexec(&re, str, 2, pm, 0) == 0) {
                        if (re.re_nsub > 0) {
                            if (pm[1].rm_so >= 0 && pm[1].rm_eo >= pm[1].rm_so) {
                                size_t mlen = (size_t)(pm[1].rm_eo - pm[1].rm_so);
                                char *sub = (char *)malloc(mlen + 1U);
                                if (sub != NULL) {
                                    memcpy(sub, str + pm[1].rm_so, mlen);
                                    sub[mlen] = '\0';
                                    ev_free(&res);
                                    res = ev_str(sub);
                                    free(sub);
                                }
                            } else {
                                ev_free(&res);
                                res = ev_str("");
                            }
                        } else {
                            ev_free(&res);
                            res = ev_num((long long)(pm[0].rm_eo - pm[0].rm_so));
                        }
                    } else if (re.re_nsub > 0) {
                        ev_free(&res);
                        res = ev_str("");
                    }
                    regfree(&re);
                } else {
                    c->syntax_err = true;
                }
            }
            free(anchored);
        }
        ev_free(&lhs);
        ev_free(&rhs);
        lhs = res;
    }
    return lhs;
}

static struct expr_val ex_parse_mul(struct expr_ctx *c)
{
    struct expr_val lhs = ex_parse_colon(c);
    while (ex_peek(c) != NULL && (strcmp(ex_peek(c), "*") == 0 || strcmp(ex_peek(c), "/") == 0 || strcmp(ex_peek(c), "%") == 0)) {
        char op = ex_peek(c)[0];
        ++c->pos;
        struct expr_val rhs = ex_parse_colon(c);
        long long res = 0;
        if (!c->suppress) {
            if (!lhs.is_num || !rhs.is_num) { c->syntax_err = true; ev_free(&lhs); ev_free(&rhs); return ev_num(0); }
            if (op == '*') {
                if (__builtin_mul_overflow(lhs.num, rhs.num, &res)) { c->eval_err = true; ev_free(&lhs); ev_free(&rhs); return ev_num(0); }
            } else if (rhs.num == 0 || (lhs.num == LLONG_MIN && rhs.num == -1)) {
                c->eval_err = true; ev_free(&lhs); ev_free(&rhs); return ev_num(0);
            } else if (op == '/') {
                res = lhs.num / rhs.num;
            } else {
                res = lhs.num % rhs.num;
            }
        }
        ev_free(&lhs);
        ev_free(&rhs);
        lhs = ev_num(res);
    }
    return lhs;
}

static struct expr_val ex_parse_add(struct expr_ctx *c)
{
    struct expr_val lhs = ex_parse_mul(c);
    while (ex_peek(c) != NULL && (strcmp(ex_peek(c), "+") == 0 || strcmp(ex_peek(c), "-") == 0)) {
        char op = ex_peek(c)[0];
        ++c->pos;
        struct expr_val rhs = ex_parse_mul(c);
        long long res = 0;
        if (!c->suppress) {
            if (!lhs.is_num || !rhs.is_num) { c->syntax_err = true; ev_free(&lhs); ev_free(&rhs); return ev_num(0); }
            bool ovf = (op == '+')
                ? __builtin_add_overflow(lhs.num, rhs.num, &res)
                : __builtin_sub_overflow(lhs.num, rhs.num, &res);
            if (ovf) { c->eval_err = true; ev_free(&lhs); ev_free(&rhs); return ev_num(0); }
        }
        ev_free(&lhs);
        ev_free(&rhs);
        lhs = ev_num(res);
    }
    return lhs;
}

static struct expr_val ex_parse_rel(struct expr_ctx *c)
{
    struct expr_val lhs = ex_parse_add(c);
    while (
        ex_peek(c) != NULL
        && (strcmp(ex_peek(c), "=") == 0 || strcmp(ex_peek(c), "!=") == 0
            || strcmp(ex_peek(c), "<") == 0 || strcmp(ex_peek(c), "<=") == 0
            || strcmp(ex_peek(c), ">") == 0 || strcmp(ex_peek(c), ">=") == 0)
    ) {
        const char *op = ex_peek(c);
        ++c->pos;
        struct expr_val rhs = ex_parse_add(c);
        int cmp;
        if (lhs.is_num && rhs.is_num) cmp = (lhs.num < rhs.num) ? -1 : (lhs.num > rhs.num ? 1 : 0);
        else cmp = strcmp(lhs.str != NULL ? lhs.str : "", rhs.str != NULL ? rhs.str : "");
        bool ok = false;
        if (strcmp(op, "=") == 0) ok = (cmp == 0);
        else if (strcmp(op, "!=") == 0) ok = (cmp != 0);
        else if (strcmp(op, "<") == 0) ok = (cmp < 0);
        else if (strcmp(op, "<=") == 0) ok = (cmp <= 0);
        else if (strcmp(op, ">") == 0) ok = (cmp > 0);
        else ok = (cmp >= 0);
        ev_free(&lhs);
        ev_free(&rhs);
        lhs = ev_num(ok ? 1 : 0);
    }
    return lhs;
}

static struct expr_val ex_parse_and(struct expr_ctx *c)
{
    struct expr_val lhs = ex_parse_rel(c);
    while (ex_peek(c) != NULL && strcmp(ex_peek(c), "&") == 0) {
        bool prev_sup = c->suppress;
        ++c->pos;
        if (!ev_truth(&lhs)) c->suppress = true;
        struct expr_val rhs = ex_parse_rel(c);
        c->suppress = prev_sup;
        if (ev_truth(&lhs) && ev_truth(&rhs)) {
            ev_free(&rhs);
        } else {
            ev_free(&lhs);
            ev_free(&rhs);
            lhs = ev_num(0);
        }
    }
    return lhs;
}

static struct expr_val ex_parse_or(struct expr_ctx *c)
{
    struct expr_val lhs = ex_parse_and(c);
    while (ex_peek(c) != NULL && strcmp(ex_peek(c), "|") == 0) {
        bool prev_sup = c->suppress;
        ++c->pos;
        if (ev_truth(&lhs)) c->suppress = true;
        struct expr_val rhs = ex_parse_and(c);
        c->suppress = prev_sup;
        if (ev_truth(&lhs)) {
            ev_free(&rhs);
        } else if (ev_truth(&rhs)) {
            ev_free(&lhs);
            lhs = rhs;
        } else {
            ev_free(&lhs);
            ev_free(&rhs);
            lhs = ev_num(0);
        }
    }
    return lhs;
}

int bu_cmd_expr(int argc, char **argv)
{
    int i = 1;
    if (i < argc && strcmp(argv[i], "--") == 0) ++i;
    if (i >= argc) return 2;
    struct expr_ctx ctx = {.argc = argc, .argv = argv, .pos = i};
    struct expr_val v = ex_parse_or(&ctx);
    if (ctx.pos != argc) ctx.syntax_err = true;
    if (ctx.syntax_err || ctx.eval_err) {
        ev_free(&v);
        return 2;
    }
    (void)puts(v.str != NULL ? v.str : "");
    (void)fflush(stdout);
    int rc = ev_truth(&v) ? 0 : 1;
    ev_free(&v);
    return rc;
}

/* ==================== date ==================== */

int bu_cmd_date(int argc, char **argv)
{
    bool utc = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-u") == 0) { utc = true; ++i; }
        else return 1;
    }
    const char *fmt = "%a %b %e %H:%M:%S %Z %Y";
    if (i < argc) {
        if (argv[i][0] != '+') return 1;
        fmt = argv[i] + 1;
    }
    time_t now = time(NULL);
    struct tm tm_val;
    if (utc) {
        if (gmtime_r(&now, &tm_val) == NULL) return 1;
    } else {
        if (localtime_r(&now, &tm_val) == NULL) return 1;
    }
    char out[256];
    if (strftime(out, sizeof(out), fmt, &tm_val) == 0 && fmt[0] != '\0') {
        return 1;
    }
    (void)puts(out);
    (void)fflush(stdout);
    return 0;
}

/* ==================== test / [ ==================== */

struct tst_ctx {
    int argc;
    char **argv;
    int pos;
    bool err;
};

static bool tst_or(struct tst_ctx *c);

static bool tst_is_binop(const char *op)
{
    return strcmp(op, "=") == 0 || strcmp(op, "==") == 0 || strcmp(op, "!=") == 0
        || strcmp(op, "-eq") == 0 || strcmp(op, "-ne") == 0 || strcmp(op, "-gt") == 0
        || strcmp(op, "-ge") == 0 || strcmp(op, "-lt") == 0 || strcmp(op, "-le") == 0;
}

static bool tst_eval_binop(struct tst_ctx *c, const char *a, const char *op, const char *b)
{
    if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0) return strcmp(a, b) == 0;
    if (strcmp(op, "!=") == 0) return strcmp(a, b) != 0;
    long la = 0, lb = 0;
    if (!bu_parse_long(a, &la) || !bu_parse_long(b, &lb)) { c->err = true; return false; }
    if (strcmp(op, "-eq") == 0) return la == lb;
    if (strcmp(op, "-ne") == 0) return la != lb;
    if (strcmp(op, "-gt") == 0) return la > lb;
    if (strcmp(op, "-ge") == 0) return la >= lb;
    if (strcmp(op, "-lt") == 0) return la < lb;
    return la <= lb;
}

static bool tst_primary(struct tst_ctx *c)
{
    if (c->pos >= c->argc) { c->err = true; return false; }
    const char *a = c->argv[c->pos];
    int rem = c->argc - c->pos;

    /* POSIX 1-argument rule: non-empty string is true even for "!" or "(". */
    if (rem == 1) {
        ++c->pos;
        return a[0] != '\0';
    }
    /* Check binary primary BEFORE "!" / "(" so [ ! = ! ] and [ "(" = "(" ] work. */
    if (rem >= 3 && tst_is_binop(c->argv[c->pos + 1])) {
        const char *op = c->argv[c->pos + 1];
        const char *b = c->argv[c->pos + 2];
        c->pos += 3;
        return tst_eval_binop(c, a, op, b);
    }
    if (strcmp(a, "(") == 0) {
        ++c->pos;
        bool r = tst_or(c);
        if (c->pos < c->argc && strcmp(c->argv[c->pos], ")") == 0) ++c->pos;
        else c->err = true;
        return r;
    }
    if (strcmp(a, "!") == 0) {
        ++c->pos;
        return !tst_primary(c);
    }
    if (a[0] == '-' && a[1] != '\0' && a[2] == '\0' && rem >= 2) {
        const char *arg = c->argv[c->pos + 1];
        struct stat st;
        char f = a[1];

        c->pos += 2;
        if (f == 'z') return arg[0] == '\0';
        if (f == 'n') return arg[0] != '\0';
        if (f == 't') {
            long fd = 1;
            return bu_parse_long(arg, &fd) && isatty((int)fd) != 0;
        }
        if (f == 'L' || f == 'h') return lstat(arg, &st) == 0 && S_ISLNK(st.st_mode);
        if (stat(arg, &st) != 0) return false;
        if (f == 'e') return true;
        if (f == 'f') return S_ISREG(st.st_mode);
        if (f == 'd') return S_ISDIR(st.st_mode);
        if (f == 'p') return S_ISFIFO(st.st_mode);
        if (f == 'c') return S_ISCHR(st.st_mode);
        if (f == 'b') return S_ISBLK(st.st_mode);
        if (f == 'S') return S_ISSOCK(st.st_mode);
        if (f == 's') return st.st_size > 0;
        if (f == 'u') return (st.st_mode & S_ISUID) != 0;
        if (f == 'g') return (st.st_mode & S_ISGID) != 0;
        if (f == 'r') return access(arg, R_OK) == 0;
        if (f == 'w') return access(arg, W_OK) == 0;
        if (f == 'x') return access(arg, X_OK) == 0;
        c->err = true;
        return false;
    }
    ++c->pos;
    return a[0] != '\0';
}

static bool tst_and(struct tst_ctx *c)
{
    bool v = tst_primary(c);
    while (c->pos < c->argc && strcmp(c->argv[c->pos], "-a") == 0) {
        ++c->pos;
        bool r = tst_primary(c);
        v = v && r;
    }
    return v;
}

static bool tst_or(struct tst_ctx *c)
{
    bool v = tst_and(c);
    while (c->pos < c->argc && strcmp(c->argv[c->pos], "-o") == 0) {
        ++c->pos;
        bool r = tst_and(c);
        v = v || r;
    }
    return v;
}

int bu_cmd_test(int argc, char **argv)
{
    bool bracket = (argc > 0 && strcmp(bu_basename_ptr(argv[0]), "[") == 0);
    int end = argc;

    if (bracket) {
        if (argc < 2 || strcmp(argv[argc - 1], "]") != 0) return 2;
        end = argc - 1;
    }
    if (end <= 1) return 1;
    struct tst_ctx c = {.argc = end, .argv = argv, .pos = 1, .err = false};
    bool r = tst_or(&c);
    if (c.err || c.pos != end) return 2;
    return r ? 0 : 1;
}
