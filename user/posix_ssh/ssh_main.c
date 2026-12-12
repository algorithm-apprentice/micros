#include "user/posix_ssh/ssh_proto.h"
#include "user/posix_ssh/ssh_sftp.h"

#include <stdio.h>
#include <string.h>

#ifndef MICROS_HOST_TEST
static const char *ssh_basename(const char *p)
{
    if (p == NULL) return "";
    const char *s = strrchr(p, '/');

    return (s != NULL && s[1] != '\0') ? (s + 1) : p;
}

int main(int argc, char **argv)
{
    if (argc <= 0 || argv == NULL || argv[0] == NULL) {
        return 1;
    }
    const char *name = ssh_basename(argv[0]);

    if (strcmp(name, "sshutils") == 0) {
        if (argc < 2 || argv[1] == NULL) {
            (void)fprintf(stderr, "usage: sshutils <ssh|sshd|ssh-keygen|sftp|scp> [args...]\n");
            return 1;
        }
        ++argv;
        --argc;
        name = ssh_basename(argv[0]);
    }
    if (strcmp(name, "ssh") == 0) return ssh_cmd_ssh(argc, argv);
    if (strcmp(name, "sshd") == 0) return ssh_cmd_sshd(argc, argv);
    if (strcmp(name, "ssh-keygen") == 0) return ssh_cmd_keygen(argc, argv);
    if (strcmp(name, "sftp") == 0) return ssh_cmd_sftp(argc, argv);
    if (strcmp(name, "scp") == 0) return ssh_cmd_scp(argc, argv);
    (void)fprintf(stderr, "sshutils: unknown applet '%s'\n", name);
    return 1;
}
#endif
