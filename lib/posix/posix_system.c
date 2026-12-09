#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

struct popen_entry {
    bool in_use;
    FILE *stream;
    pid_t pid;
    int fd;
};

static struct popen_entry popen_table[FOPEN_MAX];

int system(const char *command)
{
    struct sigaction ign;
    struct sigaction old_int;
    struct sigaction old_quit;
    sigset_t block_chld;
    sigset_t old_mask;
    pid_t pid;
    int status = 0;
    int saved_errno = 0;
    bool failed = false;

    if (command == NULL) {
        return access("/bin/sh", X_OK) == 0 ? 1 : 0;
    }
    micros_posix_testcancel_if_active();

    ign = (struct sigaction){0};
    ign.sa_handler = SIG_IGN;
    (void)sigemptyset(&ign.sa_mask);
    if (sigaction(SIGINT, &ign, &old_int) != 0) {
        return -1;
    }
    if (sigaction(SIGQUIT, &ign, &old_quit) != 0) {
        saved_errno = errno;
        (void)sigaction(SIGINT, &old_int, NULL);
        errno = saved_errno;
        return -1;
    }
    (void)sigemptyset(&block_chld);
    (void)sigaddset(&block_chld, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &block_chld, &old_mask) != 0) {
        saved_errno = errno;
        (void)sigaction(SIGINT, &old_int, NULL);
        (void)sigaction(SIGQUIT, &old_quit, NULL);
        errno = saved_errno;
        return -1;
    }

    (void)fflush(NULL);
    pid = fork();
    if (pid == 0) {
        (void)sigaction(SIGINT, &old_int, NULL);
        (void)sigaction(SIGQUIT, &old_quit, NULL);
        (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
        (void)execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        saved_errno = errno;
        failed = true;
    } else {
        while (waitpid(pid, &status, 0) < 0) {
            if (errno == EINTR) {
                continue;
            }
            saved_errno = errno;
            failed = true;
            break;
        }
    }

    (void)sigaction(SIGINT, &old_int, NULL);
    (void)sigaction(SIGQUIT, &old_quit, NULL);
    (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
    if (failed) {
        errno = saved_errno;
        return -1;
    }
    return status;
}

FILE *popen(const char *command, const char *mode)
{
    bool is_read;
    bool cloexec = false;
    int slot = -1;
    int pfd[2];
    int parent_fd;
    int child_fd;
    pid_t pid;
    FILE *fp;

    if (command == NULL || mode == NULL) {
        errno = EINVAL;
        return NULL;
    }
    if (mode[0] == 'r') {
        is_read = true;
    } else if (mode[0] == 'w') {
        is_read = false;
    } else {
        errno = EINVAL;
        return NULL;
    }
    if (mode[1] == 'e' && mode[2] == '\0') {
        cloexec = true;
    } else if (mode[1] != '\0') {
        errno = EINVAL;
        return NULL;
    }

    for (int i = 0; i < FOPEN_MAX; ++i) {
        if (!popen_table[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        errno = EMFILE;
        return NULL;
    }
    popen_table[slot] = (struct popen_entry){
        .in_use = true,
        .stream = NULL,
        .pid = -1,
        .fd = -1,
    };
    if (pipe(pfd) != 0) {
        popen_table[slot] = (struct popen_entry){0};
        return NULL;
    }
    parent_fd = is_read ? pfd[0] : pfd[1];
    child_fd = is_read ? pfd[1] : pfd[0];
    if (cloexec) {
        (void)fcntl(parent_fd, F_SETFD, FD_CLOEXEC);
    }

    (void)fflush(NULL);
    pid = fork();
    if (pid < 0) {
        int saved_errno = errno;

        popen_table[slot] = (struct popen_entry){0};
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        errno = saved_errno;
        return NULL;
    }
    if (pid == 0) {
        int target_fd = is_read ? STDOUT_FILENO : STDIN_FILENO;

        (void)close(parent_fd);
        if (child_fd != target_fd) {
            if (dup2(child_fd, target_fd) < 0) {
                _exit(127);
            }
            (void)close(child_fd);
        }
        for (int i = 0; i < FOPEN_MAX; ++i) {
            if (popen_table[i].in_use && popen_table[i].fd >= 0 && popen_table[i].fd != target_fd) {
                (void)close(popen_table[i].fd);
            }
        }
        (void)execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }

    (void)close(child_fd);
    fp = fdopen(parent_fd, is_read ? "r" : "w");
    if (fp == NULL) {
        int saved_errno = errno;
        int ignored = 0;

        popen_table[slot] = (struct popen_entry){0};
        (void)close(parent_fd);
        while (waitpid(pid, &ignored, 0) < 0 && errno == EINTR) {
        }
        errno = saved_errno;
        return NULL;
    }
    popen_table[slot] = (struct popen_entry){
        .in_use = true,
        .stream = fp,
        .pid = pid,
        .fd = parent_fd,
    };
    return fp;
}

int pclose(FILE *stream)
{
    int slot = -1;
    pid_t pid;
    int status = 0;

    if (stream == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    for (int i = 0; i < FOPEN_MAX; ++i) {
        if (popen_table[i].in_use && popen_table[i].stream == stream) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    pid = popen_table[slot].pid;
    popen_table[slot] = (struct popen_entry){0};
    (void)fclose(stream);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR) {
            continue;
        }
        return -1;
    }
    return status;
}
