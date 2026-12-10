#include "user/posix_lang_utils/lu_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *lu_basename_ptr(const char *path)
{
    const char *slash;

    if (path == NULL) {
        return "";
    }
    slash = strrchr(path, '/');
    return slash != NULL ? (slash + 1) : path;
}

int lu_read_line(FILE *fp, char **buf_io, size_t *cap_io, size_t *len_out)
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
                if (len_out != NULL) {
                    *len_out = 0;
                }
                return 0;
            }
            break;
        }
        if (len + 2U > *cap_io) {
            size_t ncap = (*cap_io) * 2U;
            char *nb;

            if (ncap < *cap_io) {
                return -1;
            }
            nb = (char *)realloc(*buf_io, ncap);
            if (nb == NULL) {
                return -1;
            }
            *buf_io = nb;
            *cap_io = ncap;
        }
        (*buf_io)[len++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }
    (*buf_io)[len] = '\0';
    if (len_out != NULL) {
        *len_out = len;
    }
    return 1;
}

#ifndef MICROS_HOST_TEST
struct lu_applet {
    const char *name;
    int (*fn)(int argc, char **argv);
};

static const struct lu_applet lu_applets[] = {
    {"ed", lu_cmd_ed},
    {"bc", lu_cmd_bc},
    {"m4", lu_cmd_m4},
    {"gencat", lu_cmd_gencat},
    {"msgfmt", lu_cmd_msgfmt},
    {"xgettext", lu_cmd_xgettext},
    {"gettext", lu_cmd_gettext},
    {"ngettext", lu_cmd_ngettext},
};

int main(int argc, char *argv[])
{
    const char *applet;
    int sub_argc = argc;
    char **sub_argv = argv;

    if (argc < 1 || argv[0] == NULL) {
        return 127;
    }
    applet = lu_basename_ptr(argv[0]);
    if (strcmp(applet, "lutils") == 0) {
        if (argc < 2) {
            for (size_t i = 0; i < sizeof(lu_applets) / sizeof(lu_applets[0]); ++i) {
                (void)printf("%s%s", i > 0 ? " " : "", lu_applets[i].name);
            }
            (void)putchar('\n');
            return 0;
        }
        applet = argv[1];
        sub_argc = argc - 1;
        sub_argv = argv + 1;
    }
    for (size_t i = 0; i < sizeof(lu_applets) / sizeof(lu_applets[0]); ++i) {
        if (strcmp(applet, lu_applets[i].name) == 0) {
            return lu_applets[i].fn(sub_argc, sub_argv);
        }
    }
    (void)fprintf(stderr, "lutils: unknown applet '%s'\n", applet);
    return 127;
}
#endif
