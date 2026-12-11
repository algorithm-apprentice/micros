#ifndef MICROS_USER_POSIX_LEX_YACC_CORE_H
#define MICROS_USER_POSIX_LEX_YACC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct ly_buf {
    char *data;
    size_t len;
    size_t cap;
    bool oom;
};

void ly_buf_init(struct ly_buf *b);
void ly_buf_free(struct ly_buf *b);
bool ly_buf_reserve(struct ly_buf *b, size_t extra);
bool ly_buf_putc(struct ly_buf *b, char c);
bool ly_buf_append(struct ly_buf *b, const char *s, size_t n);
bool ly_buf_puts(struct ly_buf *b, const char *s);
bool ly_buf_printf(struct ly_buf *b, const char *fmt, ...);

const char *ly_basename_ptr(const char *path);
char *ly_strndup(const char *s, size_t n);
char *ly_strdup(const char *s);
char *ly_read_stream(FILE *fp, size_t *len_out);
char *ly_read_file(const char *path, size_t *len_out);
bool ly_write_file(const char *path, const char *data, size_t len);

int ly_cmd_lex(int argc, char **argv);
int ly_cmd_yacc(int argc, char **argv);

#endif
