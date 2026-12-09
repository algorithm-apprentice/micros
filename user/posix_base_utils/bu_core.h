#ifndef MICROS_USER_POSIX_BASE_UTILS_CORE_H
#define MICROS_USER_POSIX_BASE_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

const char *bu_basename_ptr(const char *path);
int bu_read_line(FILE *fp, char **buf_io, size_t *cap_io, size_t *len_out);
bool bu_parse_long(const char *s, long *out);
bool bu_parse_size_suffix(const char *s, size_t *out);

/* bu_text.c */
int bu_cmd_comm(int argc, char **argv);
int bu_cmd_join(int argc, char **argv);
int bu_cmd_paste(int argc, char **argv);
int bu_cmd_fold(int argc, char **argv);
int bu_cmd_split(int argc, char **argv);
int bu_cmd_expand(int argc, char **argv);
int bu_cmd_unexpand(int argc, char **argv);
int bu_cmd_pr(int argc, char **argv);
int bu_cmd_tsort(int argc, char **argv);
int bu_cmd_patch(int argc, char **argv);

/* bu_fmt.c */
int bu_cmd_cksum(int argc, char **argv);
int bu_cmd_od(int argc, char **argv);
int bu_cmd_dd(int argc, char **argv);
int bu_cmd_iconv(int argc, char **argv);
int bu_cmd_printf(int argc, char **argv);
int bu_cmd_expr(int argc, char **argv);
int bu_cmd_date(int argc, char **argv);
int bu_cmd_test(int argc, char **argv);

/* bu_sys.c */
int bu_cmd_chown(int argc, char **argv);
int bu_cmd_chgrp(int argc, char **argv);
int bu_cmd_uname(int argc, char **argv);
int bu_cmd_tty(int argc, char **argv);
int bu_cmd_stty(int argc, char **argv);
int bu_cmd_nohup(int argc, char **argv);
int bu_cmd_nice(int argc, char **argv);
int bu_cmd_renice(int argc, char **argv);
int bu_cmd_timeout(int argc, char **argv);
int bu_cmd_kill(int argc, char **argv);
int bu_cmd_df(int argc, char **argv);
int bu_cmd_du(int argc, char **argv);
int bu_cmd_getconf(int argc, char **argv);
int bu_cmd_realpath(int argc, char **argv);
int bu_cmd_readlink(int argc, char **argv);
int bu_cmd_file(int argc, char **argv);
int bu_cmd_locale(int argc, char **argv);
int bu_cmd_localedef(int argc, char **argv);
int bu_cmd_logname(int argc, char **argv);
int bu_cmd_logger(int argc, char **argv);
int bu_cmd_mkfifo(int argc, char **argv);
int bu_cmd_pathchk(int argc, char **argv);
int bu_cmd_tabs(int argc, char **argv);
int bu_cmd_tput(int argc, char **argv);
int bu_cmd_time(int argc, char **argv);
int bu_cmd_who(int argc, char **argv);
int bu_cmd_newgrp(int argc, char **argv);
int bu_cmd_lp(int argc, char **argv);
int bu_cmd_mailx(int argc, char **argv);

#endif
