#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char b64_enc[64] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_dec_val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool b64_emit_char(struct tu_buf *out, uint8_t ch, size_t wrap_cols, size_t *col)
{
    if (!tu_buf_putc(out, ch)) {
        return false;
    }
    if (wrap_cols > 0U) {
        ++(*col);
        if (*col >= wrap_cols) {
            if (!tu_buf_putc(out, '\n')) {
                return false;
            }
            *col = 0U;
        }
    }
    return true;
}

bool tu_base64_encode(const uint8_t *in, size_t in_len, size_t wrap_cols, struct tu_buf *out)
{
    size_t col = 0U;
    size_t i = 0U;

    while (i + 3U <= in_len) {
        uint32_t v = ((uint32_t)in[i] << 16)
            | ((uint32_t)in[i + 1U] << 8)
            | (uint32_t)in[i + 2U];

        if (!b64_emit_char(out, (uint8_t)b64_enc[(v >> 18) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, (uint8_t)b64_enc[(v >> 12) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, (uint8_t)b64_enc[(v >> 6) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, (uint8_t)b64_enc[v & 0x3fU], wrap_cols, &col)) {
            return false;
        }
        i += 3U;
    }
    size_t rem = in_len - i;

    if (rem == 1U) {
        uint32_t v = (uint32_t)in[i] << 16;

        if (!b64_emit_char(out, (uint8_t)b64_enc[(v >> 18) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, (uint8_t)b64_enc[(v >> 12) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, '=', wrap_cols, &col)
            || !b64_emit_char(out, '=', wrap_cols, &col)) {
            return false;
        }
    } else if (rem == 2U) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1U] << 8);

        if (!b64_emit_char(out, (uint8_t)b64_enc[(v >> 18) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, (uint8_t)b64_enc[(v >> 12) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, (uint8_t)b64_enc[(v >> 6) & 0x3fU], wrap_cols, &col)
            || !b64_emit_char(out, '=', wrap_cols, &col)) {
            return false;
        }
    }
    if (wrap_cols > 0U && col > 0U) {
        if (!tu_buf_putc(out, '\n')) {
            return false;
        }
    }
    return true;
}

bool tu_base64_decode(const uint8_t *in, size_t in_len, bool ignore_garbage, struct tu_buf *out)
{
    int q[4];
    size_t qn = 0U;
    bool ended = false;

    for (size_t i = 0U; i < in_len; ++i) {
        uint8_t c = in[i];

        if (c == '\n' || c == '\r') {
            continue;
        }
        if (ended) {
            if (ignore_garbage) {
                continue;
            }
            return false;
        }
        if (c == '=') {
            if (qn < 2U) {
                return false;
            }
            q[qn++] = -2;
        } else {
            int val = b64_dec_val(c);

            if (val < 0) {
                if (ignore_garbage) {
                    continue;
                }
                return false;
            }
            if (qn == 3U && q[2] == -2) {
                return false;
            }
            q[qn++] = val;
        }
        if (qn == 4U) {
            if (q[2] == -2 && q[3] != -2) {
                return false;
            }
            uint32_t b0 = (uint32_t)q[0];
            uint32_t b1 = (uint32_t)q[1];
            uint8_t o0 = (uint8_t)((b0 << 2) | (b1 >> 4));

            if (!tu_buf_putc(out, o0)) {
                return false;
            }
            if (q[2] != -2) {
                uint32_t b2 = (uint32_t)q[2];
                uint8_t o1 = (uint8_t)(((b1 & 0xfU) << 4) | (b2 >> 2));

                if (!tu_buf_putc(out, o1)) {
                    return false;
                }
                if (q[3] != -2) {
                    uint32_t b3 = (uint32_t)q[3];
                    uint8_t o2 = (uint8_t)(((b2 & 0x3U) << 6) | b3);

                    if (!tu_buf_putc(out, o2)) {
                        return false;
                    }
                } else {
                    ended = true;
                }
            } else {
                ended = true;
            }
            qn = 0U;
        }
    }
    return qn == 0U;
}

static bool parse_wrap(const char *s, size_t *out)
{
    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);

    if (end == s || *end != '\0' || v > 1048576UL) {
        return false;
    }
    *out = (size_t)v;
    return true;
}

int tu_cmd_base64(int argc, char **argv)
{
    bool decode = false;
    bool ignore_garbage = false;
    size_t wrap_cols = 76U;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--decode") == 0) {
            decode = true;
        } else if (strcmp(argv[i], "--ignore-garbage") == 0) {
            ignore_garbage = true;
        } else if (strncmp(argv[i], "--wrap=", 7U) == 0) {
            if (!parse_wrap(argv[i] + 7U, &wrap_cols)) {
                (void)fprintf(stderr, "base64: invalid wrap size '%s'\n", argv[i] + 7U);
                return 2;
            }
        } else if (argv[i][1] != '-') {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                char c = argv[i][k];

                if (c == 'd') {
                    decode = true;
                } else if (c == 'i') {
                    ignore_garbage = true;
                } else if (c == 'w') {
                    const char *arg = argv[i][k + 1U] != '\0' ? &argv[i][k + 1U] : NULL;

                    if (arg == NULL) {
                        if (i + 1 >= argc) {
                            (void)fprintf(stderr, "base64: option '-w' requires an argument\n");
                            return 2;
                        }
                        arg = argv[++i];
                    }
                    if (!parse_wrap(arg, &wrap_cols)) {
                        (void)fprintf(stderr, "base64: invalid wrap size '%s'\n", arg);
                        return 2;
                    }
                    break;
                } else {
                    (void)fprintf(stderr, "base64: invalid option -- '%c'\n", c);
                    return 2;
                }
            }
        } else {
            (void)fprintf(stderr, "base64: unrecognized option '%s'\n", argv[i]);
            return 2;
        }
        ++i;
    }

    if (argc - i > 1) {
        (void)fprintf(stderr, "base64: extra operand '%s'\n", argv[i + 1]);
        return 2;
    }
    const char *path = (i < argc) ? argv[i] : "-";
    size_t in_len = 0U;
    uint8_t *in_data = (strcmp(path, "-") == 0)
        ? tu_read_fd(STDIN_FILENO, &in_len)
        : tu_read_file(path, &in_len);

    if (in_data == NULL) {
        (void)fprintf(stderr, "base64: %s: %s\n", path, strerror(errno));
        return 1;
    }
    struct tu_buf out = {0};
    bool ok = decode
        ? tu_base64_decode(in_data, in_len, ignore_garbage, &out)
        : tu_base64_encode(in_data, in_len, wrap_cols, &out);

    free(in_data);
    if (!ok) {
        tu_buf_free(&out);
        (void)fprintf(stderr, "base64: invalid input\n");
        return 1;
    }
    bool wrote = tu_write_fd(STDOUT_FILENO, out.data, out.len);

    tu_buf_free(&out);
    if (!wrote) {
        (void)fprintf(stderr, "base64: write error: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}
