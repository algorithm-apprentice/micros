#include "user/posix_auth_utils/au_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef MICROS_HOST_TEST
static bool ensure_stdio_fds(void)
{
    for (int fd = 0; fd <= 2; ++fd) {
        if (fcntl(fd, F_GETFD) >= 0) continue;
        if (errno != EBADF) return false;
        int nfd = open("/dev/null", O_RDWR);
        if (nfd < 0) return false;
        if (nfd != fd) {
            if (dup2(nfd, fd) < 0) {
                (void)close(nfd);
                return false;
            }
            (void)close(nfd);
        }
    }
    return true;
}

static const char *au_basename(const char *path)
{
    const char *sl = strrchr(path, '/');

    return sl != NULL ? (sl + 1) : path;
}

int main(int argc, char **argv)
{
    if (!ensure_stdio_fds()) {
        return 1;
    }
    const char *prog = (argc > 0 && argv[0] != NULL) ? au_basename(argv[0]) : "autils";

    if (strcmp(prog, "autils") == 0) {
        if (argc < 2) {
            (void)fprintf(stderr, "usage: autils <login|passwd|su|sudo|visudo|useradd|userdel|groupadd> [args...]\n");
            return 1;
        }
        prog = argv[1];
        --argc;
        ++argv;
    }
    if (strcmp(prog, "passwd") == 0) return au_cmd_passwd(argc, argv);
    if (strcmp(prog, "su") == 0) return au_cmd_su(argc, argv);
    if (strcmp(prog, "sudo") == 0) return au_cmd_sudo(argc, argv);
    if (strcmp(prog, "visudo") == 0) return au_cmd_visudo(argc, argv);
    if (strcmp(prog, "login") == 0) return au_cmd_login(argc, argv);
    if (strcmp(prog, "groupadd") == 0) return au_cmd_groupadd(argc, argv);
    if (strcmp(prog, "useradd") == 0) return au_cmd_useradd(argc, argv);
    if (strcmp(prog, "userdel") == 0) return au_cmd_userdel(argc, argv);
    (void)fprintf(stderr, "autils: unknown applet '%s'\n", prog);
    return 1;
}
#endif
