#ifndef MICROS_USER_POSIX_LANG_UTILS_CORE_H
#define MICROS_USER_POSIX_LANG_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

int lu_cmd_ed(int argc, char **argv);
int lu_cmd_bc(int argc, char **argv);
int lu_cmd_m4(int argc, char **argv);

const char *lu_basename_ptr(const char *path);
int lu_read_line(FILE *fp, char **buf_io, size_t *cap_io, size_t *len_out);

#endif
