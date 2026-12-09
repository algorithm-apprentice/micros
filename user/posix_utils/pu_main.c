#include "user/posix_utils/pu_core.h"

#include <stdio.h>
#include <string.h>

struct pum_applet {
    const char *name;
    int (*fn)(int argc, char **argv);
};

static const struct pum_applet pum_applets[] = {
    {"mkdir", pu_cmd_mkdir},
    {"rmdir", pu_cmd_rmdir},
    {"rm", pu_cmd_rm},
    {"cp", pu_cmd_cp},
    {"mv", pu_cmd_mv},
    {"ln", pu_cmd_ln},
    {"touch", pu_cmd_touch},
    {"chmod", pu_cmd_chmod},
    {"ls", pu_cmd_ls},
    {"cat", pu_cmd_cat},
    {"wc", pu_cmd_wc},
    {"head", pu_cmd_head},
    {"tail", pu_cmd_tail},
    {"grep", pu_cmd_grep},
    {"sort", pu_cmd_sort},
    {"uniq", pu_cmd_uniq},
    {"cut", pu_cmd_cut},
    {"tr", pu_cmd_tr},
    {"tee", pu_cmd_tee},
    {"cmp", pu_cmd_cmp},
    {"basename", pu_cmd_basename},
    {"dirname", pu_cmd_dirname},
    {"id", pu_cmd_id},
    {"env", pu_cmd_env},
    {"sleep", pu_cmd_sleep},
    {"echo", pu_cmd_echo},
    {"pwd", pu_cmd_pwd},
    {"true", pu_cmd_true},
    {"false", pu_cmd_false},
    {"uptime", pu_cmd_uptime},
};

static const char *pum_basename_ptr(const char *path)
{
    const char *slash;

    if (path == NULL) {
        return "";
    }
    slash = strrchr(path, '/');
    return slash != NULL ? (slash + 1) : path;
}

int main(int argc, char *argv[])
{
    const char *applet;
    int sub_argc = argc;
    char **sub_argv = argv;

    if (argc < 1 || argv[0] == NULL) {
        return 127;
    }
    applet = pum_basename_ptr(argv[0]);
    if (strcmp(applet, "putils") == 0) {
        if (argc < 2) {
            for (size_t i = 0; i < sizeof(pum_applets) / sizeof(pum_applets[0]); ++i) {
                (void)printf("%s%s", i > 0 ? " " : "", pum_applets[i].name);
            }
            (void)putchar('\n');
            return 0;
        }
        applet = argv[1];
        sub_argc = argc - 1;
        sub_argv = argv + 1;
    }
    for (size_t i = 0; i < sizeof(pum_applets) / sizeof(pum_applets[0]); ++i) {
        if (strcmp(applet, pum_applets[i].name) == 0) {
            return pum_applets[i].fn(sub_argc, sub_argv);
        }
    }
    (void)fprintf(stderr, "putils: unknown applet '%s'\n", applet);
    return 127;
}
