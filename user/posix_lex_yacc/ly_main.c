#include "user/posix_lex_yacc/ly_core.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

void ly_buf_init(struct ly_buf *b)
{
    b->data = NULL;
    b->len = 0U;
    b->cap = 0U;
    b->oom = false;
}

void ly_buf_free(struct ly_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0U;
    b->cap = 0U;
    b->oom = false;
}

bool ly_buf_reserve(struct ly_buf *b, size_t extra)
{
    if (b->oom) {
        return false;
    }
    if (extra > SIZE_MAX - b->len - 1U) {
        b->oom = true;
        return false;
    }
    size_t need = b->len + extra + 1U;
    if (need <= b->cap) {
        return true;
    }
    size_t ncap = b->cap == 0U ? 256U : b->cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    char *nd = (char *)realloc(b->data, ncap);
    if (nd == NULL) {
        b->oom = true;
        return false;
    }
    b->data = nd;
    b->cap = ncap;
    b->data[b->len] = '\0';
    return true;
}

bool ly_buf_putc(struct ly_buf *b, char c)
{
    if (!ly_buf_reserve(b, 1U)) {
        return false;
    }
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
    return true;
}

bool ly_buf_append(struct ly_buf *b, const char *s, size_t n)
{
    if (n == 0U) {
        return !b->oom;
    }
    if (!ly_buf_reserve(b, n)) {
        return false;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

bool ly_buf_puts(struct ly_buf *b, const char *s)
{
    if (s == NULL) {
        return !b->oom;
    }
    return ly_buf_append(b, s, strlen(s));
}

bool ly_buf_printf(struct ly_buf *b, const char *fmt, ...)
{
    va_list ap;
    va_list ap2;
    char tmp[256];

    if (b->oom) {
        return false;
    }
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        b->oom = true;
        return false;
    }
    if ((size_t)n < sizeof(tmp)) {
        va_end(ap2);
        return ly_buf_append(b, tmp, (size_t)n);
    }
    if (!ly_buf_reserve(b, (size_t)n)) {
        va_end(ap2);
        return false;
    }
    (void)vsnprintf(b->data + b->len, (size_t)n + 1U, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
    return true;
}

const char *ly_basename_ptr(const char *path)
{
    if (path == NULL) {
        return "";
    }
    const char *sl = strrchr(path, '/');
    return sl != NULL ? (sl + 1) : path;
}

char *ly_strndup(const char *s, size_t n)
{
    char *out = (char *)malloc(n + 1U);
    if (out == NULL) {
        return NULL;
    }
    if (n > 0U && s != NULL) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
    return out;
}

char *ly_strdup(const char *s)
{
    if (s == NULL) {
        return ly_strndup("", 0U);
    }
    return ly_strndup(s, strlen(s));
}

char *ly_read_stream(FILE *fp, size_t *len_out)
{
    struct ly_buf b;
    char chunk[4096];

    ly_buf_init(&b);
    if (!ly_buf_reserve(&b, 64U)) {
        return NULL;
    }
    for (;;) {
        size_t got = fread(chunk, 1U, sizeof(chunk), fp);
        if (got > 0U && !ly_buf_append(&b, chunk, got)) {
            ly_buf_free(&b);
            return NULL;
        }
        if (got < sizeof(chunk)) {
            if (ferror(fp)) {
                ly_buf_free(&b);
                return NULL;
            }
            break;
        }
    }
    if (len_out != NULL) {
        *len_out = b.len;
    }
    return b.data;
}

char *ly_read_file(const char *path, size_t *len_out)
{
    if (path == NULL || strcmp(path, "-") == 0) {
        return ly_read_stream(stdin, len_out);
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    char *out = ly_read_stream(fp, len_out);
    (void)fclose(fp);
    return out;
}

bool ly_write_file(const char *path, const char *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return false;
    }
    bool ok = (len == 0U || fwrite(data, 1U, len, fp) == len);
    if (fclose(fp) != 0) {
        ok = false;
    }
    return ok;
}

#ifndef MICROS_HOST_TEST
int main(int argc, char **argv)
{
    if (argc <= 0 || argv == NULL || argv[0] == NULL) {
        return 1;
    }
    const char *name = ly_basename_ptr(argv[0]);
    if (strcmp(name, "lyutils") == 0) {
        if (argc < 2 || argv[1] == NULL) {
            (void)fprintf(stderr, "lyutils: usage: lyutils <lex|yacc> [args...]\n");
            return 1;
        }
        ++argv;
        --argc;
        name = ly_basename_ptr(argv[0]);
    }
    if (strcmp(name, "lex") == 0) {
        return ly_cmd_lex(argc, argv);
    }
    if (strcmp(name, "yacc") == 0) {
        return ly_cmd_yacc(argc, argv);
    }
    (void)fprintf(stderr, "lyutils: unknown applet '%s'\n", name);
    return 1;
}
#endif
