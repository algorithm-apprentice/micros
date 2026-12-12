#include "user/posix_sh/psh_runtime.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct exe_saved_fd {
    int orig_fd;
    int saved_fd; /* -1 means orig_fd was closed prior to redir */
};

struct exe_redir_save {
    struct exe_saved_fd items[PSH_REDIR_SAVE_CAP];
    size_t count;
    pid_t hdoc_pids[PSH_REDIR_SAVE_CAP];
    size_t hdoc_pid_count;
};

static const char *exe_get_var_cb(void *ctx, const char *name)
{
    return psh_var_get((const struct psh_shell *)ctx, name);
}

static bool exe_set_var_cb(void *ctx, const char *name, const char *value)
{
    return psh_var_set((struct psh_shell *)ctx, name, value, false);
}

static __attribute__((noinline)) bool exe_cmd_subst_cb(
    void *ctx,
    const char *cmd,
    char **out_str,
    int *status_out
)
{
    struct psh_shell *sh = (struct psh_shell *)ctx;
    int pfd[2];
    pid_t pid;
    int wstatus = 0;
    char *buf;

    *out_str = NULL;
    *status_out = 0;
    if (pipe(pfd) != 0) {
        return false;
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid < 0) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        int rc;

        (void)close(pfd[0]);
        if (pfd[1] != STDOUT_FILENO) {
            if (dup2(pfd[1], STDOUT_FILENO) < 0) {
                _exit(1);
            }
            (void)close(pfd[1]);
        }
        sh->interactive = false;
        psh_jobs_prepare_child(sh, false);
        rc = psh_eval_string(sh, cmd);
        if (sh->exit_requested) {
            rc = sh->exit_code;
        }
        psh_trap_run_exit(sh);
        (void)fflush(stdout);
        (void)fflush(stderr);
        _exit(sh->exit_requested ? sh->exit_code : rc);
    }
    (void)close(pfd[1]);
    buf = psh_read_fd_all(pfd[0]);
    (void)close(pfd[0]);
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
    }
    *status_out = psh_status_from_wait(wstatus);
    if (buf == NULL) {
        return false;
    }
    *out_str = buf;
    return true;
}

static bool exe_list_dir_cb(void *ctx, const char *dir_path, char ***names_out, size_t *count_out)
{
    DIR *dir;
    struct dirent *ent;
    char **items = NULL;
    size_t count = 0;

    (void)ctx;
    dir = opendir(dir_path);
    if (dir == NULL) {
        return false;
    }
    while ((ent = readdir(dir)) != NULL) {
        char **grown = (char **)realloc(items, (count + 1U) * sizeof(*grown));
        char *dup;

        if (grown == NULL) {
            psh_free_strv(items, count);
            (void)closedir(dir);
            return false;
        }
        items = grown;
        dup = strdup(ent->d_name);
        if (dup == NULL) {
            psh_free_strv(items, count);
            (void)closedir(dir);
            return false;
        }
        items[count++] = dup;
    }
    (void)closedir(dir);
    *names_out = items;
    *count_out = count;
    return true;
}

static struct psh_expand_env exe_make_env(struct psh_shell *sh)
{
    struct psh_expand_env env = {
        .get_var = exe_get_var_cb,
        .set_var = exe_set_var_cb,
        .list_dir = exe_list_dir_cb,
        .cmd_subst = exe_cmd_subst_cb,
        .ctx = sh,
        .last_status = sh->last_status,
        .self_pid = (long)sh->root_pid,
        .last_bg_pid = (long)sh->last_bg_pid,
        .arg0 = sh->arg0,
        .argc = sh->pos_argc,
        .argv = sh->pos_argv,
        .nounset = sh->opt_nounset,
        .had_cmd_subst = false,
        .last_cmd_subst_status = 0,
        .fatal_error = false,
    };

    return env;
}

static void exe_handle_expand_failure(struct psh_shell *sh, bool unbound, bool fatal)
{
    if (unbound) {
        (void)fprintf(stderr, "sh: unbound variable\n");
    }
    if ((unbound || fatal) && !sh->interactive) {
        sh->exit_requested = true;
        sh->exit_code = 1;
    }
}

static int exe_save_fd(struct exe_redir_save *save, int fd)
{
    int dupfd;

    if (save == NULL) {
        return 0;
    }
    for (size_t i = 0; i < save->count; ++i) {
        if (save->items[i].orig_fd == fd) {
            return 0;
        }
    }
    if (save->count >= PSH_REDIR_SAVE_CAP) {
        return -1;
    }
    if (fcntl(fd, F_GETFD) < 0) {
        dupfd = -1;
    } else {
        dupfd = fcntl(fd, F_DUPFD_CLOEXEC, 10);
        if (dupfd < 0) {
            dupfd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        }
        if (dupfd < 0) {
            return -1;
        }
    }
    save->items[save->count].orig_fd = fd;
    save->items[save->count].saved_fd = dupfd;
    ++save->count;
    return 0;
}

static void exe_restore_redirs(struct exe_redir_save *save)
{
    if (save == NULL) {
        return;
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    for (size_t i = save->count; i > 0; --i) {
        struct exe_saved_fd s = save->items[i - 1U];

        if (s.saved_fd < 0) {
            (void)close(s.orig_fd);
        } else {
            (void)dup2(s.saved_fd, s.orig_fd);
            (void)close(s.saved_fd);
        }
    }
    save->count = 0;
    for (size_t i = 0; i < save->hdoc_pid_count; ++i) {
        int st = 0;

        while (waitpid(save->hdoc_pids[i], &st, 0) < 0 && errno == EINTR) {
        }
    }
    save->hdoc_pid_count = 0;
}

static void exe_write_all_fd(int fd, const char *buf, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (w == 0) {
            break;
        }
        off += (size_t)w;
    }
}

static __attribute__((noinline)) bool exe_apply_heredoc(
    struct psh_shell *sh,
    const struct psh_redir *redir,
    struct exe_redir_save *save,
    bool track_in_shell
)
{
    char *expanded = NULL;
    const char *body;
    size_t blen;
    int pfd[2];
    pid_t wpid = -1;

    if (redir->kind == PSH_REDIR_HEREDOC) {
        struct psh_expand_env env = exe_make_env(sh);
        bool unbound = false;

        if (!psh_expand_heredoc(redir->target, &env, &expanded, &unbound)) {
            exe_handle_expand_failure(sh, unbound, env.fatal_error);
            return false;
        }
        body = expanded;
    } else {
        body = redir->target;
    }
    blen = strlen(body);
    if (blen > 2048U) {
        if (save != NULL) {
            if (save->hdoc_pid_count >= PSH_REDIR_SAVE_CAP) {
                free(expanded);
                return false;
            }
        } else if (track_in_shell) {
            psh_jobs_reap_hdocs(sh, false);
            if (sh->exec_hdoc_count >= PSH_REDIR_SAVE_CAP) {
                free(expanded);
                return false;
            }
        }
    }
    if (pipe(pfd) != 0) {
        free(expanded);
        return false;
    }
    if (blen <= 2048U) {
        exe_write_all_fd(pfd[1], body, blen);
        (void)close(pfd[1]);
    } else {
        (void)fflush(stdout);
        (void)fflush(stderr);
        wpid = fork();
        if (wpid < 0) {
            (void)close(pfd[0]);
            (void)close(pfd[1]);
            free(expanded);
            return false;
        }
        if (wpid == 0) {
            (void)close(pfd[0]);
            exe_write_all_fd(pfd[1], body, blen);
            (void)close(pfd[1]);
            _exit(0);
        }
        (void)close(pfd[1]);
    }
    free(expanded);
    if (pfd[0] != redir->fd) {
        if (dup2(pfd[0], redir->fd) < 0) {
            (void)close(pfd[0]);
            if (wpid > 0) {
                int st = 0;

                while (waitpid(wpid, &st, 0) < 0 && errno == EINTR) {
                }
            }
            return false;
        }
        (void)close(pfd[0]);
    }
    if (wpid > 0) {
        if (save != NULL) {
            save->hdoc_pids[save->hdoc_pid_count++] = wpid;
        } else if (track_in_shell) {
            sh->exec_hdocs[sh->exec_hdoc_count].pid = wpid;
            sh->exec_hdocs[sh->exec_hdoc_count].fd = redir->fd;
            ++sh->exec_hdoc_count;
        }
    }
    return true;
}

static __attribute__((noinline)) bool exe_apply_redirs(
    struct psh_shell *sh,
    const struct psh_redir *redirs,
    size_t count,
    struct exe_redir_save *save,
    bool track_in_shell
)
{
    struct psh_expand_env env = exe_make_env(sh);

    if (save != NULL) {
        save->count = 0;
        save->hdoc_pid_count = 0;
    }
    if (count > 0) {
        (void)fflush(stdout);
        (void)fflush(stderr);
    }
    for (size_t i = 0; i < count; ++i) {
        char *target = NULL;
        bool unbound = false;
        int target_fd = redirs[i].fd;

        if (redirs[i].kind == PSH_REDIR_HEREDOC || redirs[i].kind == PSH_REDIR_HEREDOC_LIT) {
            if (
                exe_save_fd(save, target_fd) != 0
                || !exe_apply_heredoc(sh, &redirs[i], save, track_in_shell)
            ) {
                exe_restore_redirs(save);
                return false;
            }
            continue;
        }
        if (!psh_expand_single(redirs[i].target, &env, &target, &unbound)) {
            exe_handle_expand_failure(sh, unbound, env.fatal_error);
            exe_restore_redirs(save);
            return false;
        }
        if (exe_save_fd(save, target_fd) != 0) {
            free(target);
            exe_restore_redirs(save);
            return false;
        }
        if (redirs[i].kind == PSH_REDIR_DUP_IN || redirs[i].kind == PSH_REDIR_DUP_OUT) {
            if (strcmp(target, "-") == 0) {
                (void)close(target_fd);
            } else {
                char *end = NULL;
                long src_fd;

                errno = 0;
                src_fd = strtol(target, &end, 10);
                if (
                    errno != 0
                    || end == target
                    || *end != '\0'
                    || src_fd < 0
                    || src_fd > INT_MAX
                    || dup2((int)src_fd, target_fd) < 0
                ) {
                    (void)fprintf(stderr, "sh: %s: bad file descriptor\n", target);
                    free(target);
                    exe_restore_redirs(save);
                    return false;
                }
            }
        } else {
            int oflags = O_RDONLY;
            int fd;

            if (redirs[i].kind == PSH_REDIR_OUT || redirs[i].kind == PSH_REDIR_CLOBBER) {
                oflags = O_WRONLY | O_CREAT | O_TRUNC;
            } else if (redirs[i].kind == PSH_REDIR_APPEND) {
                oflags = O_WRONLY | O_CREAT | O_APPEND;
            } else if (redirs[i].kind == PSH_REDIR_RW) {
                oflags = O_RDWR | O_CREAT;
            }
            fd = open(target, oflags, 0666);
            if (fd < 0) {
                (void)fprintf(stderr, "sh: %s: %s\n", target, strerror(errno));
                free(target);
                exe_restore_redirs(save);
                return false;
            }
            if (fd != target_fd) {
                if (dup2(fd, target_fd) < 0) {
                    (void)close(fd);
                    free(target);
                    exe_restore_redirs(save);
                    return false;
                }
                (void)close(fd);
            }
        }
        free(target);
    }
    return true;
}

static __attribute__((noinline)) bool exe_exec_with_sh_fallback(
    const char *path,
    int argc,
    char **argv,
    char **envp
)
{
    (void)execve(path, argv, envp);
    if (errno == ENOEXEC) {
        size_t extra = argc > 1 ? (size_t)(argc - 1) : 0U;
        bool need_dd = (path[0] == '-');
        char **sh_argv = (char **)malloc((extra + 4U) * sizeof(char *));

        if (sh_argv != NULL) {
            size_t k = 0U;

            sh_argv[k++] = (char *)"sh";
            if (need_dd) {
                sh_argv[k++] = (char *)"--";
            }
            sh_argv[k++] = (char *)path;
            for (size_t i = 0U; i < extra; ++i) {
                sh_argv[k++] = argv[1U + i];
            }
            sh_argv[k] = NULL;
            (void)execve("/bin/sh", sh_argv, envp);
            int saved = errno;

            free(sh_argv);
            errno = saved;
        }
        return true;
    }
    return false;
}

static __attribute__((noinline)) int exe_exec_file_with_path(
    const struct psh_shell *sh,
    int argc,
    char **argv,
    char **envp,
    bool default_path
)
{
    const char *cmd;
    const char *path_env;
    const char *p;
    int saved_err = ENOENT;
    char *candidate;

    if (argv == NULL || argv[0] == NULL || argv[0][0] == '\0') {
        return 127;
    }
    cmd = argv[0];
    if (strchr(cmd, '/') != NULL) {
        bool fell_back = exe_exec_with_sh_fallback(cmd, argc, argv, envp);
        int exec_err = errno;

        (void)fprintf(stderr, "sh: %s: %s\n", cmd, strerror(exec_err));
        return (!fell_back && exec_err == ENOENT) ? 127 : 126;
    }
    candidate = (char *)malloc(PATH_MAX);
    if (candidate == NULL) {
        return 126;
    }
    path_env = default_path ? "/bin:/sbin" : psh_var_get(sh, "PATH");
    if (path_env == NULL || path_env[0] == '\0') {
        path_env = "/bin:/sbin";
    }
    p = path_env;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon != NULL ? (size_t)(colon - p) : strlen(p);
        size_t cmd_len = strlen(cmd);
        size_t pos = 0;

        if (dir_len == 0) {
            candidate[pos++] = '.';
        } else if (dir_len + 1U + cmd_len < PATH_MAX) {
            memcpy(candidate, p, dir_len);
            pos = dir_len;
        } else {
            goto next_entry;
        }
        if (pos > 0 && candidate[pos - 1] != '/') {
            if (pos + 1U >= PATH_MAX) {
                goto next_entry;
            }
            candidate[pos++] = '/';
        }
        if (pos + cmd_len < PATH_MAX) {
            bool fell_back;
            int exec_err;

            memcpy(candidate + pos, cmd, cmd_len + 1U);
            fell_back = exe_exec_with_sh_fallback(candidate, argc, argv, envp);
            exec_err = errno;
            if (fell_back) {
                free(candidate);
                (void)fprintf(stderr, "sh: %s: %s\n", cmd, strerror(exec_err));
                return 126;
            }
            if (exec_err == EACCES || exec_err == EPERM) {
                saved_err = EACCES;
            } else if (exec_err != ENOENT && exec_err != ENOTDIR) {
                free(candidate);
                (void)fprintf(stderr, "sh: %s: %s\n", cmd, strerror(exec_err));
                return 126;
            }
        }
next_entry:
        if (colon == NULL) {
            break;
        }
        p = colon + 1;
    }
    free(candidate);
    (void)fprintf(stderr, "sh: %s: %s\n", cmd, saved_err == ENOENT ? "not found" : strerror(saved_err));
    return saved_err == ENOENT ? 127 : 126;
}

__attribute__((noinline)) int psh_exec_file_direct(struct psh_shell *sh, int argc, char **argv, char **envp)
{
    return exe_exec_file_with_path(sh, argc, argv, envp, false);
}

__attribute__((noinline)) char *psh_find_in_path(
    const struct psh_shell *sh,
    const char *cmd,
    bool default_path
)
{
    const char *path_env;
    const char *p;
    char *candidate;
    struct stat st;

    if (cmd == NULL || cmd[0] == '\0') {
        return NULL;
    }
    if (strchr(cmd, '/') != NULL) {
        if (stat(cmd, &st) == 0 && !S_ISDIR(st.st_mode) && access(cmd, X_OK) == 0) {
            return strdup(cmd);
        }
        return NULL;
    }
    candidate = (char *)malloc(PATH_MAX);
    if (candidate == NULL) {
        return NULL;
    }
    path_env = default_path ? "/bin:/sbin" : psh_var_get(sh, "PATH");
    if (path_env == NULL || path_env[0] == '\0') {
        path_env = "/bin:/sbin";
    }
    p = path_env;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon != NULL ? (size_t)(colon - p) : strlen(p);
        size_t cmd_len = strlen(cmd);
        size_t pos = 0;

        if (dir_len == 0) {
            candidate[pos++] = '.';
        } else if (dir_len + 1U + cmd_len < PATH_MAX) {
            memcpy(candidate, p, dir_len);
            pos = dir_len;
        } else {
            goto next_dir;
        }
        if (pos > 0 && candidate[pos - 1] != '/') {
            if (pos + 1U >= PATH_MAX) {
                goto next_dir;
            }
            candidate[pos++] = '/';
        }
        if (pos + cmd_len < PATH_MAX) {
            memcpy(candidate + pos, cmd, cmd_len + 1U);
            if (stat(candidate, &st) == 0 && !S_ISDIR(st.st_mode) && access(candidate, X_OK) == 0) {
                return candidate;
            }
        }
next_dir:
        if (colon == NULL) {
            break;
        }
        p = colon + 1;
    }
    free(candidate);
    return NULL;
}

__attribute__((noinline)) int psh_exec_external_cmd(
    struct psh_shell *sh,
    int argc,
    char **argv,
    bool default_path
)
{
    char **envp = psh_vars_build_envp(sh, NULL, NULL, 0, 8);
    pid_t pid;
    int status;

    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid < 0) {
        (void)fprintf(stderr, "sh: fork: %s\n", strerror(errno));
        psh_vars_free_envp(envp);
        return 1;
    }
    if (pid == 0) {
        if (sh->interactive) {
            pid_t self = getpid();

            (void)setpgid(0, 0);
            if (isatty(STDIN_FILENO)) {
                (void)tcsetpgrp(STDIN_FILENO, self);
            }
        }
        psh_jobs_prepare_child(sh, false);
        _exit(exe_exec_file_with_path(sh, argc, argv, envp, default_path));
    }
    if (sh->interactive) {
        (void)setpgid(pid, pid);
    }
    status = psh_job_wait_foreground(sh, sh->interactive ? pid : 0, pid, argv[0]);
    psh_vars_free_envp(envp);
    return status;
}

static __attribute__((noinline)) int exe_run_function(
    struct psh_shell *sh,
    const struct psh_node *func_body,
    int argc,
    char **argv
)
{
    struct psh_node *body_copy;
    char **saved_argv;
    int saved_argc;
    int status;

    if (sh->func_depth >= PSH_MAX_FUNC_DEPTH) {
        (void)fprintf(stderr, "sh: %s: function recursion limit exceeded\n", argv[0]);
        return 1;
    }
    body_copy = psh_node_clone(func_body);
    if (body_copy == NULL) {
        return 1;
    }
    saved_argv = sh->pos_argv;
    saved_argc = sh->pos_argc;
    sh->pos_argv = NULL;
    sh->pos_argc = 0;
    psh_set_positional(sh, argv + 1, argc > 0 ? argc - 1 : 0);
    ++sh->func_depth;
    status = psh_exec_node(sh, body_copy);
    if (sh->return_requested) {
        status = sh->return_code;
        sh->return_requested = false;
    }
    --sh->func_depth;
    psh_free_strv(sh->pos_argv, (size_t)sh->pos_argc);
    sh->pos_argv = saved_argv;
    sh->pos_argc = saved_argc;
    psh_node_free(body_copy);
    return status;
}

static __attribute__((noinline)) int exe_run_simple(struct psh_shell *sh, const struct psh_node *node, bool in_child)
{
    struct psh_expand_env env = exe_make_env(sh);
    char **argv = NULL;
    size_t argc = 0;
    bool unbound = false;
    char **as_names = NULL;
    char **as_vals = NULL;
    size_t as_count = node->u.simple.assign_count;
    int status = 0;

    if (!psh_expand_words(node->u.simple.words, node->u.simple.word_count, &env, &argv, &argc, &unbound)) {
        exe_handle_expand_failure(sh, unbound, env.fatal_error);
        return 1;
    }

    /* Assignment-only or redirection-only command: expand & apply left-to-right! */
    if (argc == 0) {
        bool had_subst = env.had_cmd_subst;
        int subst_status = env.last_cmd_subst_status;

        for (size_t i = 0; i < as_count; ++i) {
            const char *eq = strchr(node->u.simple.assigns[i], '=');
            size_t nlen = (size_t)(eq - node->u.simple.assigns[i]);
            char *name = strndup(node->u.simple.assigns[i], nlen);
            char *val = NULL;

            env = exe_make_env(sh);
            if (name == NULL || !psh_expand_single(eq + 1, &env, &val, &unbound)) {
                exe_handle_expand_failure(sh, unbound, env.fatal_error);
                free(name);
                free(val);
                psh_free_strv(argv, argc);
                return 1;
            }
            if (env.had_cmd_subst) {
                had_subst = true;
                subst_status = env.last_cmd_subst_status;
            }
            if (!psh_var_set(sh, name, val, false)) {
                free(name);
                free(val);
                psh_free_strv(argv, argc);
                if (!sh->interactive) {
                    sh->exit_requested = true;
                    sh->exit_code = 1;
                }
                return 1;
            }
            free(name);
            free(val);
        }
        if (node->redir_count > 0) {
            struct exe_redir_save *save = (struct exe_redir_save *)calloc(1, sizeof(*save));

            if (save == NULL || !exe_apply_redirs(sh, node->redirs, node->redir_count, save, false)) {
                status = 1;
            } else {
                exe_restore_redirs(save);
                status = had_subst ? subst_status : 0;
            }
            free(save);
        } else {
            status = had_subst ? subst_status : 0;
        }
        psh_free_strv(argv, argc);
        return status;
    }

    if (as_count > 0) {
        as_names = (char **)calloc(as_count, sizeof(char *));
        as_vals = (char **)calloc(as_count, sizeof(char *));
        if (as_names == NULL || as_vals == NULL) {
            free(as_names);
            free(as_vals);
            psh_free_strv(argv, argc);
            return 1;
        }
        for (size_t i = 0; i < as_count; ++i) {
            const char *eq = strchr(node->u.simple.assigns[i], '=');
            size_t nlen = (size_t)(eq - node->u.simple.assigns[i]);

            as_names[i] = strndup(node->u.simple.assigns[i], nlen);
            if (as_names[i] == NULL || !psh_expand_single(eq + 1, &env, &as_vals[i], &unbound)) {
                exe_handle_expand_failure(sh, unbound, env.fatal_error);
                psh_free_strv(as_names, i + 1U);
                psh_free_strv(as_vals, i + 1U);
                psh_free_strv(argv, argc);
                return 1;
            }
        }
    }

    if (sh->opt_xtrace) {
        (void)fprintf(stderr, "+");
        for (size_t i = 0; i < argc; ++i) {
            (void)fprintf(stderr, " %s", argv[i]);
        }
        (void)fprintf(stderr, "\n");
    }

    /* Alias expansion for unquoted literal simple command name. */
    if (
        argc > 0 && node->u.simple.word_count > 0 && node->u.simple.words[0] != NULL
        && strpbrk(node->u.simple.words[0], "'\"\\$`*?[") == NULL
        && strcmp(node->u.simple.words[0], argv[0]) == 0
        && sh->alias_depth < 16
    ) {
        bool already_active = false;
        const char *aval;

        for (int a = 0; a < sh->alias_depth; ++a) {
            if (strcmp(sh->active_aliases[a], argv[0]) == 0) {
                already_active = true;
                break;
            }
        }
        aval = already_active ? NULL : psh_alias_get(sh, argv[0]);
        if (aval != NULL) {
            size_t cap = strlen(aval) + 1U;
            char *buf;
            size_t pos = 0;
            struct exe_redir_save *save = NULL;
            int status;

            for (size_t i = 0; i < as_count; ++i) {
                cap += strlen(as_names[i]) + 4U + strlen(as_vals[i]) * 4U;
            }
            for (size_t i = 1; i < argc; ++i) {
                cap += 3U + strlen(argv[i]) * 4U;
            }
            buf = (char *)malloc(cap);
            if (buf == NULL) {
                psh_free_strv(as_names, as_count);
                psh_free_strv(as_vals, as_count);
                psh_free_strv(argv, argc);
                return 1;
            }
            for (size_t i = 0; i < as_count; ++i) {
                size_t nl = strlen(as_names[i]);
                memcpy(buf + pos, as_names[i], nl);
                pos += nl;
                buf[pos++] = '=';
                buf[pos++] = '\'';
                for (const char *s = as_vals[i]; *s != '\0'; ++s) {
                    if (*s == '\'') {
                        memcpy(buf + pos, "'\\''", 4U);
                        pos += 4U;
                    } else {
                        buf[pos++] = *s;
                    }
                }
                buf[pos++] = '\'';
                buf[pos++] = ' ';
            }
            {
                size_t al = strlen(aval);
                memcpy(buf + pos, aval, al);
                pos += al;
            }
            for (size_t i = 1; i < argc; ++i) {
                buf[pos++] = ' ';
                buf[pos++] = '\'';
                for (const char *s = argv[i]; *s != '\0'; ++s) {
                    if (*s == '\'') {
                        memcpy(buf + pos, "'\\''", 4U);
                        pos += 4U;
                    } else {
                        buf[pos++] = *s;
                    }
                }
                buf[pos++] = '\'';
            }
            buf[pos] = '\0';
            if (node->redir_count > 0) {
                save = (struct exe_redir_save *)calloc(1, sizeof(*save));
                if (save == NULL || !exe_apply_redirs(sh, node->redirs, node->redir_count, save, false)) {
                    free(save);
                    free(buf);
                    psh_free_strv(as_names, as_count);
                    psh_free_strv(as_vals, as_count);
                    psh_free_strv(argv, argc);
                    return 1;
                }
            }
            sh->active_aliases[sh->alias_depth++] = argv[0];
            status = psh_eval_string(sh, buf);
            --sh->alias_depth;
            if (save != NULL) {
                exe_restore_redirs(save);
                free(save);
            }
            free(buf);
            psh_free_strv(as_names, as_count);
            psh_free_strv(as_vals, as_count);
            psh_free_strv(argv, argc);
            return status;
        }
    }

    /* POSIX command search order: special builtin -> shell function -> regular builtin -> external. */
    {
        bool is_special = psh_is_special_builtin(argv[0]);
        const struct psh_node *func_body = is_special ? NULL : psh_func_get(sh, argv[0]);
        bool is_builtin = is_special || (func_body == NULL && psh_is_builtin(argv[0]));

        if (is_builtin || func_body != NULL) {
            bool is_exec = is_builtin && (strcmp(argv[0], "exec") == 0);
            struct exe_redir_save *save = NULL;
            char **old_vals = NULL;
            bool *had_old = NULL;
            bool *was_exp = NULL;
            size_t saved_count = 0;

            if (node->redir_count > 0) {
                if (!is_exec) {
                    save = (struct exe_redir_save *)calloc(1, sizeof(*save));
                    if (save == NULL) {
                        psh_free_strv(as_names, as_count);
                        psh_free_strv(as_vals, as_count);
                        psh_free_strv(argv, argc);
                        return 1;
                    }
                }
                if (!exe_apply_redirs(sh, node->redirs, node->redir_count, save, is_exec && !in_child)) {
                    free(save);
                    psh_free_strv(as_names, as_count);
                    psh_free_strv(as_vals, as_count);
                    psh_free_strv(argv, argc);
                    return 1;
                }
            }
            if (as_count > 0) {
                if (is_special) {
                    /* POSIX 2.9.1: prefix assignments persist for special builtins. */
                    for (size_t i = 0; i < as_count; ++i) {
                        if (!psh_var_set(sh, as_names[i], as_vals[i], is_exec)) {
                            if (save != NULL) {
                                exe_restore_redirs(save);
                                free(save);
                            }
                            psh_free_strv(as_names, as_count);
                            psh_free_strv(as_vals, as_count);
                            psh_free_strv(argv, argc);
                            if (!sh->interactive) {
                                sh->exit_requested = true;
                                sh->exit_code = 1;
                            }
                            return 1;
                        }
                    }
                } else {
                    /* POSIX 2.9.1: temporary exported assignments for functions and regular builtins. */
                    old_vals = (char **)calloc(as_count, sizeof(char *));
                    had_old = (bool *)calloc(as_count, sizeof(bool));
                    was_exp = (bool *)calloc(as_count, sizeof(bool));
                    if (old_vals == NULL || had_old == NULL || was_exp == NULL) {
                        free(old_vals);
                        free(had_old);
                        free(was_exp);
                        if (save != NULL) {
                            exe_restore_redirs(save);
                            free(save);
                        }
                        psh_free_strv(as_names, as_count);
                        psh_free_strv(as_vals, as_count);
                        psh_free_strv(argv, argc);
                        return 1;
                    }
                    for (size_t i = 0; i < as_count; ++i) {
                        const char *cur = psh_var_get(sh, as_names[i]);

                        was_exp[i] = psh_var_is_exported(sh, as_names[i]);
                        if (cur != NULL) {
                            had_old[i] = true;
                            old_vals[i] = strdup(cur);
                            if (old_vals[i] == NULL) {
                                for (size_t k = saved_count; k > 0; --k) {
                                    size_t idx = k - 1U;

                                    psh_var_restore(sh, as_names[idx], had_old[idx], old_vals[idx], was_exp[idx]);
                                    free(old_vals[idx]);
                                }
                                free(old_vals);
                                free(had_old);
                                free(was_exp);
                                if (save != NULL) {
                                    exe_restore_redirs(save);
                                    free(save);
                                }
                                psh_free_strv(as_names, as_count);
                                psh_free_strv(as_vals, as_count);
                                psh_free_strv(argv, argc);
                                return 1;
                            }
                        }
                        if (!psh_var_set(sh, as_names[i], as_vals[i], true)) {
                            free(old_vals[i]);
                            for (size_t k = saved_count; k > 0; --k) {
                                size_t idx = k - 1U;

                                psh_var_restore(sh, as_names[idx], had_old[idx], old_vals[idx], was_exp[idx]);
                                free(old_vals[idx]);
                            }
                            free(old_vals);
                            free(had_old);
                            free(was_exp);
                            if (save != NULL) {
                                exe_restore_redirs(save);
                                free(save);
                            }
                            psh_free_strv(as_names, as_count);
                            psh_free_strv(as_vals, as_count);
                            psh_free_strv(argv, argc);
                            return 1;
                        }
                        saved_count = i + 1U;
                    }
                }
            }
            status = func_body != NULL
                ? exe_run_function(sh, func_body, (int)argc, argv)
                : psh_run_builtin(sh, (int)argc, argv);
            if (!is_special && saved_count > 0) {
                for (size_t i = saved_count; i > 0; --i) {
                    size_t idx = i - 1U;

                    psh_var_restore(sh, as_names[idx], had_old[idx], old_vals[idx], was_exp[idx]);
                    free(old_vals[idx]);
                }
            }
            free(old_vals);
            free(had_old);
            free(was_exp);
            if (save != NULL) {
                exe_restore_redirs(save);
                free(save);
            }
            psh_free_strv(as_names, as_count);
            psh_free_strv(as_vals, as_count);
            psh_free_strv(argv, argc);
            return status;
        }
    }

    /* External command */
    {
        char **envp = psh_vars_build_envp(sh, as_names, as_vals, as_count, 8);
        pid_t pid;

        if (in_child) {
            if (!exe_apply_redirs(sh, node->redirs, node->redir_count, NULL, false)) {
                _exit(1);
            }
            _exit(psh_exec_file_direct(sh, (int)argc, argv, envp));
        }
        (void)fflush(stdout);
        (void)fflush(stderr);
        pid = fork();
        if (pid < 0) {
            (void)fprintf(stderr, "sh: fork: %s\n", strerror(errno));
            psh_vars_free_envp(envp);
            psh_free_strv(as_names, as_count);
            psh_free_strv(as_vals, as_count);
            psh_free_strv(argv, argc);
            return 1;
        }
        if (pid == 0) {
            if (sh->interactive) {
                pid_t self = getpid();

                (void)setpgid(0, 0);
                if (isatty(STDIN_FILENO)) {
                    (void)tcsetpgrp(STDIN_FILENO, self);
                }
            }
            psh_jobs_prepare_child(sh, false);
            if (!exe_apply_redirs(sh, node->redirs, node->redir_count, NULL, false)) {
                _exit(1);
            }
            _exit(psh_exec_file_direct(sh, (int)argc, argv, envp));
        }
        if (sh->interactive) {
            (void)setpgid(pid, pid);
        }
        status = psh_job_wait_foreground(sh, sh->interactive ? pid : 0, pid, argv[0]);
        psh_vars_free_envp(envp);
    }
    psh_free_strv(as_names, as_count);
    psh_free_strv(as_vals, as_count);
    psh_free_strv(argv, argc);
    return status;
}

static void exe_wire_pipe_fds(int prev_read, int pfd0, int pfd1)
{
    if (prev_read >= 0 && prev_read == STDOUT_FILENO && pfd1 >= 0) {
        int moved = fcntl(prev_read, F_DUPFD, 3);

        if (moved >= 0) {
            (void)close(prev_read);
            prev_read = moved;
        }
    }
    if (prev_read >= 0 && prev_read != STDIN_FILENO) {
        (void)dup2(prev_read, STDIN_FILENO);
        (void)close(prev_read);
    }
    if (pfd1 >= 0) {
        if (pfd0 >= 0 && pfd0 != STDOUT_FILENO && pfd0 != STDIN_FILENO) {
            (void)close(pfd0);
        }
        if (pfd1 != STDOUT_FILENO) {
            (void)dup2(pfd1, STDOUT_FILENO);
            (void)close(pfd1);
        }
        if (pfd0 == STDOUT_FILENO && pfd1 != STDOUT_FILENO) {
            /* pfd0 was already replaced by dup2 onto STDOUT_FILENO */
        } else if (pfd0 == STDIN_FILENO && prev_read < 0) {
            (void)close(pfd0);
        }
    }
}

static __attribute__((noinline)) int exe_run_pipe(struct psh_shell *sh, const struct psh_node *node)
{
    size_t n = node->u.pipe.stage_count;
    bool prev_cond = sh->in_condition;
    int status = 0;

    if (node->u.pipe.negated) {
        sh->in_condition = true;
    }
    if (n == 1) {
        status = psh_exec_node(sh, node->u.pipe.stages[0]);
        sh->in_condition = prev_cond;
        return node->u.pipe.negated ? (status == 0 ? 1 : 0) : status;
    }
    {
        pid_t *pids = (pid_t *)calloc(n, sizeof(pid_t));
        size_t spawned = 0;
        int prev_read = -1;
        pid_t pgid = 0;
        pid_t last_pid = -1;
        bool failed = false;

        if (pids == NULL) {
            sh->in_condition = prev_cond;
            return 1;
        }
        (void)fflush(stdout);
        (void)fflush(stderr);
        for (size_t i = 0; i < n; ++i) {
            int pfd[2] = {-1, -1};
            pid_t pid;

            if (i + 1U < n && pipe(pfd) != 0) {
                failed = true;
                break;
            }
            pid = fork();
            if (pid < 0) {
                if (pfd[0] >= 0) (void)close(pfd[0]);
                if (pfd[1] >= 0) (void)close(pfd[1]);
                failed = true;
                break;
            }
            if (pid == 0) {
                if (sh->interactive) {
                    pid_t target_pgid = pgid > 0 ? pgid : getpid();

                    (void)setpgid(0, target_pgid);
                    if (i == 0 && isatty(STDIN_FILENO)) {
                        (void)tcsetpgrp(STDIN_FILENO, target_pgid);
                    }
                }
                psh_jobs_prepare_child(sh, false);
                exe_wire_pipe_fds(prev_read, pfd[0], pfd[1]);
                if (node->u.pipe.stages[i]->kind == PSH_NODE_SIMPLE) {
                    _exit(exe_run_simple(sh, node->u.pipe.stages[i], true));
                }
                _exit(psh_exec_node(sh, node->u.pipe.stages[i]));
            }
            pids[spawned++] = pid;
            if (pgid == 0) {
                pgid = pid;
            }
            if (sh->interactive) {
                (void)setpgid(pid, pgid);
            }
            if (prev_read >= 0) {
                (void)close(prev_read);
            }
            if (pfd[1] >= 0) {
                (void)close(pfd[1]);
            }
            prev_read = pfd[0];
            last_pid = pid;
        }
        if (failed && prev_read >= 0) {
            (void)close(prev_read);
        }
        if (!failed && sh->interactive) {
            status = psh_job_wait_foreground(sh, pgid, last_pid, "pipeline");
        } else {
            for (size_t k = 0; k < spawned; ++k) {
                int st = 0;
                pid_t r;

                do {
                    r = waitpid(pids[k], &st, 0);
                } while (r < 0 && errno == EINTR);
                if (!failed && r == last_pid) {
                    status = psh_status_from_wait(st);
                }
            }
            if (failed) {
                status = 1;
            }
        }
        free(pids);
    }
    sh->in_condition = prev_cond;
    return node->u.pipe.negated ? (status == 0 ? 1 : 0) : status;
}

static __attribute__((noinline)) int exe_run_background(struct psh_shell *sh, const struct psh_node *node)
{
    bool was_interactive = sh->interactive;
    pid_t pid;

    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid < 0) {
        return 1;
    }
    if (pid == 0) {
        if (was_interactive) {
            (void)setpgid(0, 0);
        }
        psh_jobs_prepare_child(sh, !was_interactive);
        if (node->kind == PSH_NODE_SIMPLE) {
            _exit(exe_run_simple(sh, node, true));
        }
        _exit(psh_exec_node(sh, node));
    }
    if (was_interactive) {
        (void)setpgid(pid, pid);
    }
    sh->last_bg_pid = pid;
    (void)psh_job_add(sh, was_interactive ? pid : sh->shell_pgid, pid, "bg");
    return 0;
}

static __attribute__((noinline)) int exe_run_case(struct psh_shell *sh, const struct psh_node *node)
{
    struct psh_expand_env env = exe_make_env(sh);
    char *subject = NULL;
    bool unbound = false;
    int status = 0;

    if (!psh_expand_single(node->u.case_cmd.word, &env, &subject, &unbound)) {
        exe_handle_expand_failure(sh, unbound, env.fatal_error);
        return 1;
    }
    for (size_t i = 0; i < node->u.case_cmd.item_count; ++i) {
        const struct psh_case_item *item = &node->u.case_cmd.items[i];
        bool matched = false;

        for (size_t p = 0; p < item->pattern_count; ++p) {
            char *pat = NULL;

            env = exe_make_env(sh);
            if (!psh_expand_pattern(item->patterns[p], &env, &pat, &unbound)) {
                exe_handle_expand_failure(sh, unbound, env.fatal_error);
                free(subject);
                return 1;
            }
            if (psh_pattern_match(pat, subject)) {
                matched = true;
            }
            free(pat);
            if (matched) {
                break;
            }
        }
        if (matched) {
            if (item->body != NULL) {
                status = psh_exec_node(sh, item->body);
            } else {
                status = 0;
            }
            break;
        }
    }
    free(subject);
    return status;
}

int psh_exec_node(struct psh_shell *sh, const struct psh_node *node)
{
    int status = 0;
    struct exe_redir_save *save = NULL;

    if (
        node == NULL
        || sh->exit_requested
        || sh->return_requested
        || sh->break_count > 0
        || sh->continue_count > 0
    ) {
        return sh->last_status;
    }
    if (
        node->kind != PSH_NODE_SIMPLE
        && node->kind != PSH_NODE_SUBSHELL
        && node->kind != PSH_NODE_FUNCDEF
        && node->redir_count > 0
    ) {
        save = (struct exe_redir_save *)calloc(1, sizeof(*save));
        if (save == NULL || !exe_apply_redirs(sh, node->redirs, node->redir_count, save, false)) {
            free(save);
            sh->last_status = 1;
            if (sh->opt_errexit && !sh->in_condition && !sh->exit_requested) {
                sh->exit_requested = true;
                sh->exit_code = 1;
            }
            return 1;
        }
    }

    switch (node->kind) {
    case PSH_NODE_SIMPLE:
        status = exe_run_simple(sh, node, false);
        sh->last_status = status;
        if (sh->opt_errexit && !sh->in_condition && status != 0 && !sh->exit_requested) {
            sh->exit_requested = true;
            sh->exit_code = status;
        }
        break;
    case PSH_NODE_PIPE:
        status = exe_run_pipe(sh, node);
        sh->last_status = status;
        if (sh->opt_errexit && !sh->in_condition && status != 0 && !sh->exit_requested && !node->u.pipe.negated) {
            sh->exit_requested = true;
            sh->exit_code = status;
        }
        break;
    case PSH_NODE_AND: {
        bool prev_cond = sh->in_condition;

        sh->in_condition = true;
        status = psh_exec_node(sh, node->u.pair.left);
        sh->in_condition = prev_cond;
        if (
            status == 0
            && !sh->exit_requested
            && !sh->return_requested
            && sh->break_count == 0
            && sh->continue_count == 0
        ) {
            status = psh_exec_node(sh, node->u.pair.right);
        }
        sh->last_status = status;
        break;
    }
    case PSH_NODE_OR: {
        bool prev_cond = sh->in_condition;

        sh->in_condition = true;
        status = psh_exec_node(sh, node->u.pair.left);
        sh->in_condition = prev_cond;
        if (
            status != 0
            && !sh->exit_requested
            && !sh->return_requested
            && sh->break_count == 0
            && sh->continue_count == 0
        ) {
            status = psh_exec_node(sh, node->u.pair.right);
        }
        sh->last_status = status;
        break;
    }
    case PSH_NODE_LIST:
        for (size_t i = 0; i < node->u.list.count; ++i) {
            if (
                sh->exit_requested
                || sh->return_requested
                || sh->break_count > 0
                || sh->continue_count > 0
            ) {
                break;
            }
            if (node->u.list.items[i].async) {
                status = exe_run_background(sh, node->u.list.items[i].cmd);
                sh->last_status = status;
            } else {
                status = psh_exec_node(sh, node->u.list.items[i].cmd);
                psh_trap_run_pending(sh);
            }
        }
        break;
    case PSH_NODE_SUBSHELL: {
        pid_t pid;

        (void)fflush(stdout);
        (void)fflush(stderr);
        pid = fork();
        if (pid < 0) {
            status = 1;
        } else if (pid == 0) {
            if (sh->interactive) {
                pid_t self = getpid();

                (void)setpgid(0, 0);
                if (isatty(STDIN_FILENO)) {
                    (void)tcsetpgrp(STDIN_FILENO, self);
                }
            }
            psh_jobs_prepare_child(sh, false);
            if (!exe_apply_redirs(sh, node->redirs, node->redir_count, NULL, true)) {
                _exit(1);
            }
            status = psh_exec_node(sh, node->u.subshell.body);
            if (sh->exit_requested) {
                status = sh->exit_code;
            }
            psh_trap_run_exit(sh);
            psh_jobs_reap_hdocs(sh, true);
            _exit(sh->exit_requested ? sh->exit_code : status);
        } else {
            if (sh->interactive) {
                (void)setpgid(pid, pid);
            }
            status = psh_job_wait_foreground(sh, sh->interactive ? pid : 0, pid, "subshell");
        }
        sh->last_status = status;
        if (sh->opt_errexit && !sh->in_condition && status != 0 && !sh->exit_requested) {
            sh->exit_requested = true;
            sh->exit_code = status;
        }
        break;
    }
    case PSH_NODE_BRACE:
        status = psh_exec_node(sh, node->u.subshell.body);
        sh->last_status = status;
        break;
    case PSH_NODE_IF: {
        bool prev_cond = sh->in_condition;
        int cond_st;

        sh->in_condition = true;
        cond_st = psh_exec_node(sh, node->u.if_cmd.cond);
        sh->in_condition = prev_cond;
        if (cond_st == 0) {
            status = psh_exec_node(sh, node->u.if_cmd.then_body);
        } else if (node->u.if_cmd.else_body != NULL) {
            status = psh_exec_node(sh, node->u.if_cmd.else_body);
        } else {
            status = 0;
        }
        sh->last_status = status;
        break;
    }
    case PSH_NODE_WHILE: {
        bool prev_cond = sh->in_condition;

        ++sh->loop_depth;
        status = 0;
        while (!sh->exit_requested && !sh->return_requested) {
            int cond_st;

            sh->in_condition = true;
            cond_st = psh_exec_node(sh, node->u.while_cmd.cond);
            sh->in_condition = prev_cond;
            if (sh->exit_requested || sh->return_requested) {
                break;
            }
            if (node->u.while_cmd.until ? (cond_st == 0) : (cond_st != 0)) {
                break;
            }
            status = psh_exec_node(sh, node->u.while_cmd.body);
            if (sh->return_requested) {
                break;
            }
            if (sh->break_count > 0) {
                --sh->break_count;
                break;
            }
            if (sh->continue_count > 0) {
                --sh->continue_count;
                if (sh->continue_count > 0) {
                    break;
                }
            }
            psh_trap_run_pending(sh);
        }
        --sh->loop_depth;
        sh->last_status = status;
        break;
    }
    case PSH_NODE_FOR: {
        struct psh_expand_env env = exe_make_env(sh);
        char **items = NULL;
        size_t count = 0;
        bool unbound = false;

        if (node->u.for_cmd.has_in) {
            if (!psh_expand_words(node->u.for_cmd.words, node->u.for_cmd.word_count, &env, &items, &count, &unbound)) {
                exe_handle_expand_failure(sh, unbound, env.fatal_error);
                status = 1;
                sh->last_status = status;
                break;
            }
        } else if (sh->pos_argc > 0) {
            /* Snapshot positional params so shift/set -- inside loop never causes UAF. */
            items = (char **)calloc((size_t)sh->pos_argc + 1U, sizeof(char *));
            if (items == NULL) {
                status = 1;
                sh->last_status = status;
                break;
            }
            for (int k = 0; k < sh->pos_argc; ++k) {
                items[k] = strdup(sh->pos_argv[k]);
                if (items[k] == NULL) {
                    psh_free_strv(items, (size_t)k);
                    items = NULL;
                    status = 1;
                    sh->last_status = status;
                    break;
                }
            }
            if (items == NULL) {
                break;
            }
            count = (size_t)sh->pos_argc;
        }
        ++sh->loop_depth;
        status = 0;
        for (size_t i = 0; i < count && !sh->exit_requested && !sh->return_requested; ++i) {
            if (!psh_var_set(sh, node->u.for_cmd.var_name, items[i], false)) {
                status = 1;
                break;
            }
            status = psh_exec_node(sh, node->u.for_cmd.body);
            if (sh->return_requested) {
                break;
            }
            if (sh->break_count > 0) {
                --sh->break_count;
                break;
            }
            if (sh->continue_count > 0) {
                --sh->continue_count;
                if (sh->continue_count > 0) {
                    break;
                }
            }
            psh_trap_run_pending(sh);
        }
        --sh->loop_depth;
        psh_free_strv(items, count);
        sh->last_status = status;
        break;
    }
    case PSH_NODE_CASE:
        status = exe_run_case(sh, node);
        sh->last_status = status;
        break;
    case PSH_NODE_FUNCDEF:
        status = psh_func_set(sh, node->u.funcdef.name, node->u.funcdef.body) ? 0 : 1;
        sh->last_status = status;
        break;
    }

    if (save != NULL) {
        exe_restore_redirs(save);
        free(save);
    }
    return status;
}

int psh_eval_string(struct psh_shell *sh, const char *script)
{
    struct psh_node *root = NULL;
    enum psh_parse_status st = psh_parse_string(script, &root);
    int rc;

    if (st == PSH_PARSE_EMPTY) {
        return sh->last_status;
    }
    if (st != PSH_PARSE_OK) {
        (void)fprintf(stderr, "sh: syntax error\n");
        sh->last_status = 2;
        return 2;
    }
    rc = psh_exec_node(sh, root);
    psh_node_free(root);
    psh_trap_run_pending(sh);
    return rc;
}
