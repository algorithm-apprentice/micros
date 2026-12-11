#ifndef MICROS_USER_POSIX_DEV_UTILS_CORE_H
#define MICROS_USER_POSIX_DEV_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

int du_cmd_make(int argc, char **argv);
int du_cmd_vi(int argc, char **argv);
int du_cmd_ex(int argc, char **argv);

const char *du_basename_ptr(const char *path);
char *du_strdup(const char *s);
char *du_strndup(const char *s, size_t n);
int du_read_line(FILE *fp, char **buf_io, size_t *cap_io, size_t *len_out);

#endif
