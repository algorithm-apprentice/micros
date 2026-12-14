#include "user/posix_dbg_utils/dbg_core.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef MICROS_HOST_TEST
#include <sys/sandbox.h>
#endif

enum {
    SB_MAX_UNVEILS = 16,
    SB_PATH_MAX = 256,
};

struct sb_unveil_spec {
    char path[SB_PATH_MAX];
    char perms[8];
};

static bool sb_resolve_in_path(const char *cmd, char *out, size_t cap)
{
    struct stat st;

    if (cmd == NULL || cmd[0] == '\0') {
        return false;
    }
    if (strchr(cmd, '/') != NULL) {
        size_t clen = strlen(cmd);

        if (clen >= cap) {
            return false;
        }
        if (stat(cmd, &st) == 0 && S_ISREG(st.st_mode)) {
            memcpy(out, cmd, clen + 1U);
            return true;
        }
        return false;
    }
    const char *path_env = getenv("PATH");
    if (path_env == NULL || path_env[0] == '\0') {
        path_env = "/bin:/sbin:/usr/bin";
    }
    const char *p = path_env;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon != NULL ? (size_t)(colon - p) : strlen(p);

        if (dlen > 0U && dlen + 1U + strlen(cmd) < cap) {
            memcpy(out, p, dlen);
            out[dlen] = '/';
            (void)snprintf(out + dlen + 1U, cap - dlen - 1U, "%s", cmd);
            if (stat(out, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111U) != 0U) {
                return true;
            }
        }
        if (colon == NULL) {
            break;
        }
        p = colon + 1;
    }
    return false;
}

static bool sb_parse_unveil_arg(const char *arg, struct sb_unveil_spec *spec)
{
    const char *colon = strrchr(arg, ':');

    if (colon == NULL || colon == arg) {
        return false;
    }
    size_t plen = (size_t)(colon - arg);
    size_t mlen = strlen(colon + 1);
    if (plen >= sizeof(spec->path) || mlen >= sizeof(spec->perms)) {
        return false;
    }
    memcpy(spec->path, arg, plen);
    spec->path[plen] = '\0';
    memcpy(spec->perms, colon + 1, mlen + 1U);
    return true;
}

int dbg_sandbox_run(
    const struct dbg_sandbox_ops *ops,
    int argc,
    char **argv,
    FILE *err_stream
)
{
    bool set_nnp = true; /* Default ON so sandboxed children can never escalate via setuid. */
    bool error_mode = false;
    const char *promises = NULL;
    struct sb_unveil_spec *unveils = NULL;
    size_t unveil_count = 0U;
    int cmd_idx = argc;
    int rc = 2;

    unveils = (struct sb_unveil_spec *)calloc(SB_MAX_UNVEILS, sizeof(*unveils));
    if (unveils == NULL) {
        (void)fprintf(err_stream, "sandbox: out of memory\n");
        return 1;
    }

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) {
            cmd_idx = i + 1;
            break;
        }
        if (a[0] != '-' || a[1] == '\0') {
            cmd_idx = i;
            break;
        }
        if (strcmp(a, "-N") == 0 || strcmp(a, "--no-new-privs") == 0) {
            set_nnp = true;
        } else if (strcmp(a, "-e") == 0 || strcmp(a, "--error") == 0) {
            error_mode = true;
        } else if (strcmp(a, "-p") == 0 || strcmp(a, "--pledge") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(err_stream, "sandbox: %s requires promise list\n", a);
                goto out;
            }
            promises = argv[++i];
        } else if (strcmp(a, "-u") == 0 || strcmp(a, "--unveil") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(err_stream, "sandbox: %s requires path:perms\n", a);
                goto out;
            }
            if (unveil_count >= SB_MAX_UNVEILS) {
                (void)fprintf(err_stream, "sandbox: too many -u entries (max %u)\n", (unsigned)SB_MAX_UNVEILS);
                goto out;
            }
            if (!sb_parse_unveil_arg(argv[++i], &unveils[unveil_count])) {
                (void)fprintf(err_stream, "sandbox: invalid -u specification (expected path:perms)\n");
                goto out;
            }
            ++unveil_count;
        } else {
            (void)fprintf(
                err_stream,
                "usage: sandbox [-N] [-e] [-p promises] [-u path:perms]... [--] <command> [args...]\n"
            );
            goto out;
        }
    }

    if (cmd_idx >= argc) {
        (void)fprintf(
            err_stream,
            "usage: sandbox [-N] [-e] [-p promises] [-u path:perms]... [--] <command> [args...]\n"
        );
        goto out;
    }

    char *resolved = (char *)malloc(SB_PATH_MAX);
    char *exec_prom = (char *)malloc(256U);
    if (resolved == NULL || exec_prom == NULL) {
        free(resolved);
        free(exec_prom);
        (void)fprintf(err_stream, "sandbox: out of memory\n");
        rc = 1;
        goto out;
    }

    if (!sb_resolve_in_path(argv[cmd_idx], resolved, SB_PATH_MAX)) {
        (void)fprintf(err_stream, "sandbox: %s: command not found\n", argv[cmd_idx]);
        free(resolved);
        free(exec_prom);
        rc = 127;
        goto out;
    }

    if (set_nnp && ops->set_no_new_privs(ops->ctx) != 0) {
        (void)fprintf(err_stream, "sandbox: failed setting NO_NEW_PRIVS: %s\n", strerror(errno));
        free(resolved);
        free(exec_prom);
        rc = 1;
        goto out;
    }

    if (unveil_count > 0U) {
        bool target_covered = false;
        for (size_t i = 0U; i < unveil_count; ++i) {
            if (strcmp(unveils[i].path, resolved) == 0 && strchr(unveils[i].perms, 'x') != NULL) {
                target_covered = true;
            }
            if (ops->unveil_exec(ops->ctx, unveils[i].path, unveils[i].perms) != 0) {
                (void)fprintf(
                    err_stream, "sandbox: unveil(%s, %s) failed: %s\n",
                    unveils[i].path, unveils[i].perms, strerror(errno)
                );
                free(resolved);
                free(exec_prom);
                rc = 1;
                goto out;
            }
        }
        /* Always unveil the resolved executable with 'x' if not already explicitly listed,
         * unless the user explicitly veiled it with empty permissions "". */
        if (!target_covered) {
            bool explicit_same = false;
            for (size_t i = 0U; i < unveil_count; ++i) {
                if (strcmp(unveils[i].path, resolved) == 0) {
                    explicit_same = true;
                    break;
                }
            }
            if (!explicit_same) {
                if (ops->unveil_exec(ops->ctx, resolved, "rx") != 0) {
                    (void)fprintf(
                        err_stream, "sandbox: unveil(%s, rx) failed: %s\n",
                        resolved, strerror(errno)
                    );
                    free(resolved);
                    free(exec_prom);
                    rc = 1;
                    goto out;
                }
            }
        }
        if (ops->unveil_lock_exec(ops->ctx) != 0) {
            (void)fprintf(err_stream, "sandbox: unveil lock failed: %s\n", strerror(errno));
            free(resolved);
            free(exec_prom);
            rc = 1;
            goto out;
        }
    }

    if (promises != NULL) {
        int n = error_mode
            ? snprintf(exec_prom, 256U, "%s error", promises)
            : snprintf(exec_prom, 256U, "%s", promises);

        if (n < 0 || (size_t)n >= 256U) {
            (void)fprintf(err_stream, "sandbox: promise list too long\n");
            free(resolved);
            free(exec_prom);
            rc = 1;
            goto out;
        }
        if (ops->pledge(ops->ctx, "stdio rpath exec", exec_prom) != 0) {
            (void)fprintf(err_stream, "sandbox: pledge(%s) failed: %s\n", exec_prom, strerror(errno));
            free(resolved);
            free(exec_prom);
            rc = 1;
            goto out;
        }
    }

    rc = ops->exec_cmd(ops->ctx, resolved, argv + cmd_idx);
    if (rc != 0) {
        (void)fprintf(err_stream, "sandbox: exec %s failed: %s\n", resolved, strerror(errno));
    }
    free(resolved);
    free(exec_prom);

out:
    free(unveils);
    return rc;
}

#ifndef MICROS_HOST_TEST
static int live_sb_nnp(void *ctx)
{
    (void)ctx;
    return prctl(PR_SET_NO_NEW_PRIVS, 1UL);
}

static int live_sb_unveil_exec(void *ctx, const char *path, const char *perms)
{
    (void)ctx;
    return unveil_flags(path, perms, UNVEIL_PERSIST_EXEC);
}

static int live_sb_unveil_lock_exec(void *ctx)
{
    (void)ctx;
    return unveil_flags(NULL, NULL, UNVEIL_PERSIST_EXEC);
}

static int live_sb_pledge(void *ctx, const char *promises, const char *execpromises)
{
    (void)ctx;
    return pledge(promises, execpromises);
}

static int live_sb_exec(void *ctx, const char *path, char *const argv[])
{
    (void)ctx;
    execv(path, argv);
    return 126;
}

int dbg_cmd_sandbox(int argc, char **argv)
{
    static const struct dbg_sandbox_ops live_ops = {
        .ctx = NULL,
        .set_no_new_privs = live_sb_nnp,
        .unveil_exec = live_sb_unveil_exec,
        .unveil_lock_exec = live_sb_unveil_lock_exec,
        .pledge = live_sb_pledge,
        .exec_cmd = live_sb_exec,
    };

    return dbg_sandbox_run(&live_ops, argc, argv, stderr);
}
#endif
