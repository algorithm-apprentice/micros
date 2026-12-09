#include "user/posix_ext_utils/xu_core.h"

#include <stdio.h>
#include <string.h>

struct xu_applet {
    const char *name;
    int (*fn)(int argc, char **argv);
};

static const struct xu_applet xu_applets[] = {
    {"sed", xu_cmd_sed},
    {"awk", xu_cmd_awk},
    {"find", xu_cmd_find},
    {"xargs", xu_cmd_xargs},
    {"diff", xu_cmd_diff},
    {"pax", xu_cmd_pax},
};

int main(int argc, char *argv[])
{
    const char *applet;
    int sub_argc = argc;
    char **sub_argv = argv;

    if (argc < 1 || argv[0] == NULL) {
        return 127;
    }
    applet = xu_basename_ptr(argv[0]);
    if (strcmp(applet, "xutils") == 0) {
        if (argc < 2) {
            for (size_t i = 0; i < sizeof(xu_applets) / sizeof(xu_applets[0]); ++i) {
                (void)printf("%s%s", i > 0 ? " " : "", xu_applets[i].name);
            }
            (void)putchar('\n');
            return 0;
        }
        applet = argv[1];
        sub_argc = argc - 1;
        sub_argv = argv + 1;
    }
    for (size_t i = 0; i < sizeof(xu_applets) / sizeof(xu_applets[0]); ++i) {
        if (strcmp(applet, xu_applets[i].name) == 0) {
            return xu_applets[i].fn(sub_argc, sub_argv);
        }
    }
    (void)fprintf(stderr, "xutils: unknown applet '%s'\n", applet);
    return 127;
}
