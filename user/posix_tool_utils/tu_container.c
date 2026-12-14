#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __riscv
#include <sched.h>
#include <sys/cgroup.h>
#else
static int host_stub_unshare(int flags) { (void)flags; errno = ENOSYS; return -1; }
static int host_stub_cg_create(const char *n) { (void)n; errno = ENOSYS; return -1; }
static int host_stub_cg_delete(const char *n) { (void)n; errno = ENOSYS; return -1; }
static int host_stub_cg_set(const char *n, int k, uint64_t v)
{
    (void)n; (void)k; (void)v; errno = ENOSYS; return -1;
}
static int host_stub_cg_attach(const char *n, pid_t p)
{
    (void)n; (void)p; errno = ENOSYS; return -1;
}
static int host_stub_cg_stat(struct cgroup_stat *e, size_t m)
{
    (void)e; (void)m; errno = ENOSYS; return -1;
}
#endif

int (*tu_gethostname_fn)(char *name, size_t namelen) = gethostname;
int (*tu_sethostname_fn)(const char *name, size_t len) = sethostname;
#ifdef __riscv
int (*tu_unshare_fn)(int flags) = unshare;
int (*tu_cgroup_create_fn)(const char *name) = cgroup_create;
int (*tu_cgroup_delete_fn)(const char *name) = cgroup_delete;
int (*tu_cgroup_set_limit_fn)(const char *name, int kind, uint64_t value) = cgroup_set_limit;
int (*tu_cgroup_attach_fn)(const char *name, pid_t pid) = cgroup_attach;
int (*tu_cgroup_stat_fn)(struct cgroup_stat *entries, size_t max_entries) = cgroup_stat;
#else
int (*tu_unshare_fn)(int flags) = host_stub_unshare;
int (*tu_cgroup_create_fn)(const char *name) = host_stub_cg_create;
int (*tu_cgroup_delete_fn)(const char *name) = host_stub_cg_delete;
int (*tu_cgroup_set_limit_fn)(const char *name, int kind, uint64_t value) = host_stub_cg_set;
int (*tu_cgroup_attach_fn)(const char *name, pid_t pid) = host_stub_cg_attach;
int (*tu_cgroup_stat_fn)(struct cgroup_stat *entries, size_t max_entries) = host_stub_cg_stat;
#endif

static bool parse_u64_strict_size(const char *s, bool allow_suffix, uint64_t *out)
{
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    if (strcmp(s, "max") == 0) {
        *out = 0U;
        return true;
    }
    uint64_t val = 0U;
    size_t i = 0U;

    if (s[0] < '0' || s[0] > '9') {
        return false;
    }
    while (s[i] >= '0' && s[i] <= '9') {
        uint64_t d = (uint64_t)(s[i] - '0');
        if (val > (UINT64_MAX - d) / 10U) {
            return false;
        }
        val = val * 10U + d;
        ++i;
    }
    if (s[i] != '\0') {
        uint64_t mult = 1U;
        if (!allow_suffix || s[i + 1U] != '\0') {
            return false;
        }
        if (s[i] == 'k' || s[i] == 'K') {
            mult = UINT64_C(1024);
        } else if (s[i] == 'm' || s[i] == 'M') {
            mult = UINT64_C(1048576);
        } else if (s[i] == 'g' || s[i] == 'G') {
            mult = UINT64_C(1073741824);
        } else {
            return false;
        }
        if (val > UINT64_MAX / mult) {
            return false;
        }
        val *= mult;
    }
    *out = val;
    return true;
}

int tu_cmd_hostname(int argc, char **argv)
{
    bool short_mode = false;
    const char *new_name = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-s") == 0) {
            short_mode = true;
        } else if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                if (new_name != NULL || i + 2 < argc) {
                    (void)fprintf(stderr, "usage: hostname [-s] [name]\n");
                    return 1;
                }
                new_name = argv[i + 1];
            }
            break;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            (void)fprintf(stderr, "hostname: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (new_name == NULL) {
            new_name = argv[i];
        } else {
            (void)fprintf(stderr, "usage: hostname [-s] [name]\n");
            return 1;
        }
    }

    if (new_name != NULL) {
        if (tu_sethostname_fn(new_name, strlen(new_name)) != 0) {
            (void)fprintf(stderr, "hostname: cannot set hostname '%s': %s\n",
                          new_name, strerror(errno));
            return 1;
        }
        return 0;
    }

    char buf[128];
    memset(buf, 0, sizeof(buf));
    if (tu_gethostname_fn(buf, sizeof(buf)) != 0) {
        (void)fprintf(stderr, "hostname: %s\n", strerror(errno));
        return 1;
    }
    buf[sizeof(buf) - 1U] = '\0';
    if (short_mode) {
        char *dot = strchr(buf, '.');
        if (dot != NULL) {
            *dot = '\0';
        }
    }
    (void)printf("%s\n", buf);
    return 0;
}

int tu_cmd_unshare(int argc, char **argv)
{
    int flags = 0;
    bool do_fork = false;
    const char *new_host = NULL;
    const char *cgroup_name = NULL;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--mount") == 0) {
            flags |= CLONE_NEWNS;
        } else if (strcmp(argv[i], "--uts") == 0) {
            flags |= CLONE_NEWUTS;
        } else if (strcmp(argv[i], "--pid") == 0) {
            flags |= CLONE_NEWPID;
            do_fork = true;
        } else if (strcmp(argv[i], "--fork") == 0) {
            do_fork = true;
        } else if (strcmp(argv[i], "--hostname") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "unshare: --hostname requires an argument\n");
                return 1;
            }
            new_host = argv[++i];
        } else if (strcmp(argv[i], "--cgroup") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "unshare: --cgroup requires an argument\n");
                return 1;
            }
            cgroup_name = argv[++i];
        } else if (argv[i][1] == '-') {
            (void)fprintf(stderr, "unshare: unknown option '%s'\n", argv[i]);
            return 1;
        } else {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                switch (argv[i][k]) {
                case 'm': flags |= CLONE_NEWNS; break;
                case 'u': flags |= CLONE_NEWUTS; break;
                case 'p': flags |= CLONE_NEWPID; do_fork = true; break;
                case 'f': do_fork = true; break;
                default:
                    (void)fprintf(stderr, "unshare: unknown option '-%c'\n", argv[i][k]);
                    return 1;
                }
            }
        }
        ++i;
    }

    if (flags == 0 && new_host == NULL && cgroup_name == NULL) {
        (void)fprintf(
            stderr,
            "usage: unshare [-m] [-u] [-p] [-f] [--hostname NAME] [--cgroup NAME] [cmd [args...]]\n"
        );
        return 1;
    }

    if (cgroup_name != NULL && tu_cgroup_attach_fn(cgroup_name, 0) != 0) {
        (void)fprintf(stderr, "unshare: cgroup_attach '%s': %s\n",
                      cgroup_name, strerror(errno));
        return 1;
    }
    if (flags != 0 && tu_unshare_fn(flags) != 0) {
        (void)fprintf(stderr, "unshare: unshare failed: %s\n", strerror(errno));
        return 1;
    }
    if (new_host != NULL && tu_sethostname_fn(new_host, strlen(new_host)) != 0) {
        (void)fprintf(stderr, "unshare: sethostname '%s': %s\n",
                      new_host, strerror(errno));
        return 1;
    }

    char *default_cmd[2] = {"/bin/sh", NULL};
    char **cmd_argv = (i < argc) ? &argv[i] : default_cmd;

    if (do_fork) {
        pid_t pid = fork();
        if (pid < 0) {
            (void)fprintf(stderr, "unshare: fork failed: %s\n", strerror(errno));
            return 1;
        }
        if (pid > 0) {
            int status = 0;
            while (waitpid(pid, &status, 0) < 0) {
                if (errno != EINTR) {
                    (void)fprintf(stderr, "unshare: waitpid failed: %s\n", strerror(errno));
                    return 1;
                }
            }
            if (WIFEXITED(status)) {
                return WEXITSTATUS(status);
            }
            if (WIFSIGNALED(status)) {
                return 128 + WTERMSIG(status);
            }
            return 1;
        }
    }

    (void)tu_execvp_fn(cmd_argv[0], cmd_argv);
    (void)fprintf(stderr, "unshare: exec '%s' failed: %s\n", cmd_argv[0], strerror(errno));
    if (do_fork) {
        _exit(127);
    }
    return 127;
}

static void print_cgroup_table(const struct cgroup_stat *entries, int count, const char *filter)
{
    (void)printf("%-16s %5s %8s %7s %9s %4s %6s %8s\n",
                 "NAME", "PIDS", "PIDS_MAX", "MEM_K", "MEM_MAX_K", "OOM", "CPU_WT", "CPU_MS");
    for (int i = 0; i < count; ++i) {
        const struct cgroup_stat *e = &entries[i];
        if (!e->in_use) {
            continue;
        }
        if (filter != NULL && strcmp(e->name, filter) != 0) {
            continue;
        }
        char pmax[16];
        char mmax[16];
        if (e->pids_max == 0U) {
            (void)snprintf(pmax, sizeof(pmax), "max");
        } else {
            (void)snprintf(pmax, sizeof(pmax), "%u", e->pids_max);
        }
        if (e->memory_max_bytes == 0U) {
            (void)snprintf(mmax, sizeof(mmax), "max");
        } else {
            (void)snprintf(mmax, sizeof(mmax), "%llu",
                           (unsigned long long)(e->memory_max_bytes / 1024U));
        }
        (void)printf("%-16s %5u %8s %7llu %9s %4u %6u %8llu\n",
                     e->name,
                     e->pids_current,
                     pmax,
                     (unsigned long long)(e->memory_current_bytes / 1024U),
                     mmax,
                     e->oom_kills,
                     e->cpu_weight,
                     (unsigned long long)(e->cpu_usage_ns / UINT64_C(1000000)));
    }
}

int tu_cmd_cgctl(int argc, char **argv)
{
    if (argc < 2) {
        (void)fprintf(
            stderr,
            "usage: cgctl <create|delete|set|attach|run|list|stat> [args...]\n"
        );
        return 1;
    }
    const char *sub = argv[1];

    if (strcmp(sub, "create") == 0) {
        if (argc != 3) {
            (void)fprintf(stderr, "usage: cgctl create <name>\n");
            return 1;
        }
        if (tu_cgroup_create_fn(argv[2]) != 0) {
            (void)fprintf(stderr, "cgctl: create '%s': %s\n", argv[2], strerror(errno));
            return 1;
        }
        return 0;
    }
    if (strcmp(sub, "delete") == 0) {
        if (argc != 3) {
            (void)fprintf(stderr, "usage: cgctl delete <name>\n");
            return 1;
        }
        if (tu_cgroup_delete_fn(argv[2]) != 0) {
            (void)fprintf(stderr, "cgctl: delete '%s': %s\n", argv[2], strerror(errno));
            return 1;
        }
        return 0;
    }
    if (strcmp(sub, "set") == 0) {
        if (argc != 5) {
            (void)fprintf(stderr, "usage: cgctl set <name> <pids.max|memory.max|cpu.weight> <val>\n");
            return 1;
        }
        int kind = 0;
        bool allow_suffix = false;
        if (strcmp(argv[3], "pids.max") == 0) {
            kind = CGROUP_LIMIT_PIDS_MAX;
        } else if (strcmp(argv[3], "memory.max") == 0) {
            kind = CGROUP_LIMIT_MEMORY_MAX;
            allow_suffix = true;
        } else if (strcmp(argv[3], "cpu.weight") == 0) {
            kind = CGROUP_LIMIT_CPU_WEIGHT;
        } else {
            (void)fprintf(stderr, "cgctl: unknown limit '%s'\n", argv[3]);
            return 1;
        }
        uint64_t val = 0U;
        if (!parse_u64_strict_size(argv[4], allow_suffix, &val)) {
            (void)fprintf(stderr, "cgctl: invalid value '%s'\n", argv[4]);
            return 1;
        }
        if (tu_cgroup_set_limit_fn(argv[2], kind, val) != 0) {
            (void)fprintf(stderr, "cgctl: set '%s' %s: %s\n",
                          argv[2], argv[3], strerror(errno));
            return 1;
        }
        return 0;
    }
    if (strcmp(sub, "attach") == 0) {
        if (argc != 4) {
            (void)fprintf(stderr, "usage: cgctl attach <name> <pid|self>\n");
            return 1;
        }
        pid_t pid = 0;
        if (strcmp(argv[3], "self") != 0) {
            uint64_t raw = 0U;
            if (strcmp(argv[3], "max") == 0
                || !parse_u64_strict_size(argv[3], false, &raw)
                || raw == 0U
                || raw > 2147483647U) {
                (void)fprintf(stderr, "cgctl: invalid pid '%s'\n", argv[3]);
                return 1;
            }
            pid = (pid_t)raw;
        }
        if (tu_cgroup_attach_fn(argv[2], pid) != 0) {
            (void)fprintf(stderr, "cgctl: attach '%s' %d: %s\n",
                          argv[2], (int)pid, strerror(errno));
            return 1;
        }
        return 0;
    }
    if (strcmp(sub, "run") == 0) {
        if (argc < 4) {
            (void)fprintf(stderr, "usage: cgctl run <name> <cmd> [args...]\n");
            return 1;
        }
        if (tu_cgroup_attach_fn(argv[2], 0) != 0) {
            (void)fprintf(stderr, "cgctl: attach '%s': %s\n", argv[2], strerror(errno));
            return 1;
        }
        (void)tu_execvp_fn(argv[3], &argv[3]);
        (void)fprintf(stderr, "cgctl: exec '%s' failed: %s\n", argv[3], strerror(errno));
        return 127;
    }
    if (strcmp(sub, "list") == 0 || strcmp(sub, "stat") == 0) {
        if (argc > 3) {
            (void)fprintf(stderr, "usage: cgctl %s [name]\n", sub);
            return 1;
        }
        static struct cgroup_stat entries[CGROUP_MAX_COUNT];
        memset(entries, 0, sizeof(entries));
        int n = tu_cgroup_stat_fn(entries, CGROUP_MAX_COUNT);
        if (n < 0) {
            (void)fprintf(stderr, "cgctl: stat failed: %s\n", strerror(errno));
            return 1;
        }
        const char *filter = (argc == 3) ? argv[2] : NULL;
        if (filter != NULL) {
            bool found = false;
            for (int i = 0; i < n; ++i) {
                if (entries[i].in_use && strcmp(entries[i].name, filter) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                (void)fprintf(stderr, "cgctl: cgroup '%s' not found\n", filter);
                return 1;
            }
        }
        print_cgroup_table(entries, n, filter);
        return 0;
    }

    (void)fprintf(stderr, "cgctl: unknown subcommand '%s'\n", sub);
    return 1;
}
