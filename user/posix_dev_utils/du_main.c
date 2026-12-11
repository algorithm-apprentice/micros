#include "user/posix_dev_utils/du_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *du_basename_ptr(const char *path)
{
    const char *slash;

    if (path == NULL) {
        return "";
    }
    slash = strrchr(path, '/');
    return slash != NULL ? (slash + 1) : path;
}

char *du_strndup(const char *s, size_t n)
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

char *du_strdup(const char *s)
{
    if (s == NULL) {
        return du_strndup("", 0U);
    }
    return du_strndup(s, strlen(s));
}

int du_read_line(FILE *fp, char **buf_io, size_t *cap_io, size_t *len_out)
{
    size_t len = 0U;
    int ch;

    if (*buf_io == NULL || *cap_io == 0U) {
        *cap_io = 128U;
        *buf_io = (char *)malloc(*cap_io);
        if (*buf_io == NULL) {
            *cap_io = 0U;
            return -1;
        }
    }
    for (;;) {
        ch = fgetc(fp);
        if (ch == EOF) {
            if (len == 0U) {
                if (len_out != NULL) {
                    *len_out = 0U;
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
struct du_applet {
    const char *name;
    int (*fn)(int argc, char **argv);
};

static const struct du_applet du_applets[] = {
    {"make", du_cmd_make},
    {"vi", du_cmd_vi},
    {"ex", du_cmd_ex},
};

int main(int argc, char **argv)
{
    const char *name;

    if (argc <= 0 || argv == NULL || argv[0] == NULL) {
        return 1;
    }
    name = du_basename_ptr(argv[0]);
    if (strcmp(name, "dutils") == 0) {
        if (argc < 2 || argv[1] == NULL) {
            (void)fprintf(stderr, "dutils: usage: dutils <make|vi|ex> [args...]\n");
            return 1;
        }
        ++argv;
        --argc;
        name = du_basename_ptr(argv[0]);
    }
    for (size_t i = 0; i < sizeof(du_applets) / sizeof(du_applets[0]); ++i) {
        if (strcmp(name, du_applets[i].name) == 0) {
            return du_applets[i].fn(argc, argv);
        }
    }
    (void)fprintf(stderr, "dutils: unknown applet '%s'\n", name);
    return 127;
}
#endif
