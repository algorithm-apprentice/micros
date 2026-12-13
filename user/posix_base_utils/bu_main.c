#include "user/posix_base_utils/bu_core.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *bu_basename_ptr(const char *path)
{
    const char *slash;

    if (path == NULL) {
        return "";
    }
    slash = strrchr(path, '/');
    return slash != NULL ? (slash + 1) : path;
}

int bu_read_line(FILE *fp, char **buf_io, size_t *cap_io, size_t *len_out)
{
    size_t len = 0;
    int ch;

    if (*buf_io == NULL || *cap_io == 0) {
        *cap_io = 128U;
        *buf_io = (char *)malloc(*cap_io);
        if (*buf_io == NULL) {
            *cap_io = 0;
            return -1;
        }
    }
    for (;;) {
        ch = fgetc(fp);
        if (ch == EOF) {
            if (len == 0) {
                if (len_out != NULL) *len_out = 0;
                return 0;
            }
            break;
        }
        if (len + 2U > *cap_io) {
            size_t ncap = (*cap_io) * 2U;
            char *nb;

            if (ncap < *cap_io) return -1;
            nb = (char *)realloc(*buf_io, ncap);
            if (nb == NULL) return -1;
            *buf_io = nb;
            *cap_io = ncap;
        }
        (*buf_io)[len++] = (char)ch;
        if (ch == '\n') break;
    }
    (*buf_io)[len] = '\0';
    if (len_out != NULL) *len_out = len;
    return 1;
}

bool bu_next_field(const char **p_io, char *out, size_t cap)
{
    const char *p = *p_io;
    size_t n = 0U;

    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }
    if (*p == '\0') {
        *p_io = p;
        return false;
    }
    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        if (n + 1U < cap) {
            out[n++] = *p;
        }
        ++p;
    }
    if (cap > 0U) {
        out[n] = '\0';
    }
    *p_io = p;
    return true;
}

bool bu_parse_long(const char *s, long *out)
{
    char *end = NULL;
    long v;

    if (s == NULL || *s == '\0') return false;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return false;
    *out = v;
    return true;
}

bool bu_parse_size_suffix(const char *s, size_t *out)
{
    char *end = NULL;
    unsigned long long v;
    unsigned long long mul = 1ULL;

    if (s == NULL || !isdigit((unsigned char)s[0])) return false;
    errno = 0;
    v = strtoull(s, &end, 10);
    if (errno != 0 || end == s) return false;
    if (*end == 'b' && end[1] == '\0') mul = 512ULL;
    else if ((*end == 'k' || *end == 'K') && end[1] == '\0') mul = 1024ULL;
    else if ((*end == 'm' || *end == 'M') && end[1] == '\0') mul = 1024ULL * 1024ULL;
    else if (*end == 'x' && end[1] != '\0') {
        size_t rhs = 0;
        if (!bu_parse_size_suffix(end + 1, &rhs)) return false;
        mul = (unsigned long long)rhs;
    } else if (*end != '\0') {
        return false;
    }
    if (mul != 0 && v > (unsigned long long)SIZE_MAX / mul) return false;
    *out = (size_t)(v * mul);
    return true;
}

#ifndef MICROS_HOST_TEST
struct bu_applet {
    const char *name;
    int (*fn)(int argc, char **argv);
};

static const struct bu_applet bu_applets[] = {
    {"comm", bu_cmd_comm},
    {"join", bu_cmd_join},
    {"paste", bu_cmd_paste},
    {"fold", bu_cmd_fold},
    {"split", bu_cmd_split},
    {"expand", bu_cmd_expand},
    {"unexpand", bu_cmd_unexpand},
    {"pr", bu_cmd_pr},
    {"tsort", bu_cmd_tsort},
    {"patch", bu_cmd_patch},
    {"cksum", bu_cmd_cksum},
    {"od", bu_cmd_od},
    {"dd", bu_cmd_dd},
    {"iconv", bu_cmd_iconv},
    {"printf", bu_cmd_printf},
    {"expr", bu_cmd_expr},
    {"date", bu_cmd_date},
    {"test", bu_cmd_test},
    {"[", bu_cmd_test},
    {"chown", bu_cmd_chown},
    {"chgrp", bu_cmd_chgrp},
    {"uname", bu_cmd_uname},
    {"tty", bu_cmd_tty},
    {"stty", bu_cmd_stty},
    {"nohup", bu_cmd_nohup},
    {"nice", bu_cmd_nice},
    {"renice", bu_cmd_renice},
    {"timeout", bu_cmd_timeout},
    {"kill", bu_cmd_kill},
    {"df", bu_cmd_df},
    {"du", bu_cmd_du},
    {"getconf", bu_cmd_getconf},
    {"realpath", bu_cmd_realpath},
    {"readlink", bu_cmd_readlink},
    {"file", bu_cmd_file},
    {"locale", bu_cmd_locale},
    {"localedef", bu_cmd_localedef},
    {"logname", bu_cmd_logname},
    {"logger", bu_cmd_logger},
    {"mkfifo", bu_cmd_mkfifo},
    {"pathchk", bu_cmd_pathchk},
    {"tabs", bu_cmd_tabs},
    {"tput", bu_cmd_tput},
    {"time", bu_cmd_time},
    {"who", bu_cmd_who},
    {"newgrp", bu_cmd_newgrp},
    {"lp", bu_cmd_lp},
    {"mailx", bu_cmd_mailx},
    {"mount", bu_cmd_mount},
    {"umount", bu_cmd_umount},
};

int main(int argc, char *argv[])
{
    const char *applet;
    int sub_argc = argc;
    char **sub_argv = argv;

    if (argc < 1 || argv[0] == NULL) return 127;
    applet = bu_basename_ptr(argv[0]);
    if (strcmp(applet, "butils") == 0) {
        if (argc < 2) {
            for (size_t i = 0; i < sizeof(bu_applets) / sizeof(bu_applets[0]); ++i) {
                (void)printf("%s%s", i > 0 ? " " : "", bu_applets[i].name);
            }
            (void)putchar('\n');
            return 0;
        }
        applet = argv[1];
        sub_argc = argc - 1;
        sub_argv = argv + 1;
    }
    for (size_t i = 0; i < sizeof(bu_applets) / sizeof(bu_applets[0]); ++i) {
        if (strcmp(applet, bu_applets[i].name) == 0) {
            return bu_applets[i].fn(sub_argc, sub_argv);
        }
    }
    (void)fprintf(stderr, "butils: unknown applet '%s'\n", applet);
    return 127;
}
#endif
