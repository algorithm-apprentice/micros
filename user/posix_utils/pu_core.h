#ifndef MICROS_USER_POSIX_UTILS_CORE_H
#define MICROS_USER_POSIX_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PU_BRE_ATOM_MAX = 60,
    PU_CUT_RANGE_MAX = 32,
};

struct pu_range {
    size_t start; /* 1-based inclusive */
    size_t end;   /* 1-based inclusive; SIZE_MAX means open-ended */
};

/* Returns 1 on match, 0 on no match, -1 on invalid BRE syntax/overflow. */
int pu_bre_match(const char *pattern, const char *line, bool icase);

/* Parses octal or symbolic chmod spec against cur_mode and umask_val. */
bool pu_parse_mode(
    const char *spec,
    unsigned int cur_mode,
    unsigned int umask_val,
    unsigned int *out_mode
);

bool pu_basename(const char *path, const char *suffix, char *out, size_t cap);
bool pu_dirname(const char *path, char *out, size_t cap);

bool pu_expand_tr_set(
    const char *spec,
    unsigned char *out,
    size_t cap,
    size_t *out_len
);

bool pu_parse_cut_ranges(
    const char *spec,
    struct pu_range *ranges,
    size_t max_ranges,
    size_t *count_out
);
bool pu_in_ranges(size_t index1, const struct pu_range *ranges, size_t count);

void pu_format_ls_mode(unsigned int mode, char out[11]);

int pu_compare_lines(const char *a, const char *b, bool numeric, bool icase, bool reverse);

/* Applets (implemented in pu_fs.c, pu_text.c, pu_sys.c) */
int pu_cmd_mkdir(int argc, char **argv);
int pu_cmd_rmdir(int argc, char **argv);
int pu_cmd_rm(int argc, char **argv);
int pu_cmd_cp(int argc, char **argv);
int pu_cmd_mv(int argc, char **argv);
int pu_cmd_ln(int argc, char **argv);
int pu_cmd_touch(int argc, char **argv);
int pu_cmd_chmod(int argc, char **argv);
int pu_cmd_ls(int argc, char **argv);
int pu_cmd_cat(int argc, char **argv);

int pu_cmd_wc(int argc, char **argv);
int pu_cmd_head(int argc, char **argv);
int pu_cmd_tail(int argc, char **argv);
int pu_cmd_grep(int argc, char **argv);
int pu_cmd_sort(int argc, char **argv);
int pu_cmd_uniq(int argc, char **argv);
int pu_cmd_cut(int argc, char **argv);
int pu_cmd_tr(int argc, char **argv);
int pu_cmd_tee(int argc, char **argv);
int pu_cmd_cmp(int argc, char **argv);

int pu_cmd_basename(int argc, char **argv);
int pu_cmd_dirname(int argc, char **argv);
int pu_cmd_id(int argc, char **argv);
int pu_cmd_env(int argc, char **argv);
int pu_cmd_sleep(int argc, char **argv);
int pu_cmd_echo(int argc, char **argv);
int pu_cmd_pwd(int argc, char **argv);
int pu_cmd_true(int argc, char **argv);
int pu_cmd_false(int argc, char **argv);
int pu_cmd_uptime(int argc, char **argv);

#endif
