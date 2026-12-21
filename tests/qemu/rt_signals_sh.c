#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') {
        ++s;
    }
    return s;
}

static int run_single_c_command(const char *cmd)
{
    cmd = skip_ws(cmd);
    if (*cmd == '\0') {
        return 0;
    }
    if (strncmp(cmd, "cd ", 3) == 0) {
        const char *dir = skip_ws(cmd + 3);
        if (chdir(dir) != 0) {
            (void)fprintf(stderr, "sh: cd: %s\n", dir);
            return 1;
        }
        return 0;
    }
    if (strncmp(cmd, "exit", 4) == 0 && (cmd[4] == '\0' || cmd[4] == ' ' || cmd[4] == '\t')) {
        int code = cmd[4] == '\0' ? 0 : (int)strtol(skip_ws(cmd + 4), NULL, 10);
        return code & 0xff;
    }
    if (strncmp(cmd, "echo ", 5) == 0) {
        if (puts(cmd + 5) == EOF || fflush(stdout) == EOF) {
            return 1;
        }
        return 0;
    }
    if (strncmp(cmd, "read ", 5) == 0) {
        const char *redir = strchr(cmd, '>');
        char line[256];
        size_t len;
        int fd;

        if (redir == NULL) {
            return 2;
        }
        redir = skip_ws(redir + 1);
        if (*redir == '\0') {
            return 2;
        }
        if (fgets(line, (int)sizeof(line), stdin) == NULL) {
            return 1;
        }
        len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        fd = open(redir, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            return 1;
        }
        if (len > 0 && write(fd, line, len) != (ssize_t)len) {
            (void)close(fd);
            return 1;
        }
        if (write(fd, "\n", 1) != 1 || close(fd) != 0) {
            return 1;
        }
        return 0;
    }
    return 127;
}

static int run_c_command(const char *cmd)
{
    char copy[256];
    char *cur = copy;
    int rc = 0;

    if (strlen(cmd) >= sizeof(copy)) {
        return 127;
    }
    (void)strcpy(copy, cmd);
    for (;;) {
        char *semi = strchr(cur, ';');
        if (semi != NULL) {
            *semi = '\0';
        }
        rc = run_single_c_command(cur);
        {
            const char *trimmed = skip_ws(cur);

            if (strncmp(trimmed, "exit", 4) == 0
                && (trimmed[4] == '\0' || trimmed[4] == ' ' || trimmed[4] == '\t')) {
                break;
            }
        }
        if (semi == NULL) {
            break;
        }
        cur = semi + 1;
    }
    return rc;
}

int main(int argc, char **argv)
{
    char line[256];

    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        return run_c_command(argv[2]);
    }
    (void)puts("micros posix shell 0.1.0");
    (void)fflush(stdout);
    for (;;) {
        char *cmd_argv[16];
        size_t cmd_argc = 0;
        char *p;
        size_t len;

        (void)fputs("micros$ ", stdout);
        (void)fflush(stdout);
        if (fgets(line, (int)sizeof(line), stdin) == NULL) {
            break;
        }
        len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        p = line;
        while (*p != '\0' && cmd_argc + 1 < sizeof(cmd_argv) / sizeof(cmd_argv[0])) {
            while (*p == ' ' || *p == '\t') {
                ++p;
            }
            if (*p == '\0') {
                break;
            }
            cmd_argv[cmd_argc++] = p;
            while (*p != '\0' && *p != ' ' && *p != '\t') {
                ++p;
            }
            if (*p != '\0') {
                *p++ = '\0';
            }
        }
        cmd_argv[cmd_argc] = NULL;
        if (cmd_argc == 0) {
            continue;
        }
        if (strcmp(cmd_argv[0], "exit") == 0) {
            return 0;
        }
        {
            pid_t pid = fork();
            int st = 0;

            if (pid == 0) {
                (void)execv(cmd_argv[0], cmd_argv);
                _exit(127);
            }
            if (pid > 0) {
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
                }
            }
        }
    }
    return 0;
}
