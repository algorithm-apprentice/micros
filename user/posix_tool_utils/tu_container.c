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
static int riscv_getaffinity_mask(pid_t pid, uint64_t *mask_out)
{
    cpu_set_t set;
    uint64_t m = 0U;

    CPU_ZERO(&set);
    if (sched_getaffinity(pid, sizeof(set), &set) != 0) {
        return -1;
    }
    for (int i = 0; i < 64; ++i) {
        if (CPU_ISSET(i, &set)) {
            m |= UINT64_C(1) << (unsigned int)i;
        }
    }
    *mask_out = m;
    return 0;
}
static int riscv_setaffinity_mask(pid_t pid, uint64_t mask)
{
    cpu_set_t set;

    CPU_ZERO(&set);
    for (int i = 0; i < 64; ++i) {
        if ((mask & (UINT64_C(1) << (unsigned int)i)) != 0U) {
            CPU_SET(i, &set);
        }
    }
    return sched_setaffinity(pid, sizeof(set), &set);
}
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
static int host_stub_getaffinity(pid_t p, uint64_t *m)
{
    (void)p; (void)m; errno = ENOSYS; return -1;
}
static int host_stub_setaffinity(pid_t p, uint64_t m)
{
    (void)p; (void)m; errno = ENOSYS; return -1;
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
int (*tu_getaffinity_mask_fn)(pid_t pid, uint64_t *mask_out) = riscv_getaffinity_mask;
int (*tu_setaffinity_mask_fn)(pid_t pid, uint64_t mask) = riscv_setaffinity_mask;
#else
int (*tu_unshare_fn)(int flags) = host_stub_unshare;
int (*tu_cgroup_create_fn)(const char *name) = host_stub_cg_create;
int (*tu_cgroup_delete_fn)(const char *name) = host_stub_cg_delete;
int (*tu_cgroup_set_limit_fn)(const char *name, int kind, uint64_t value) = host_stub_cg_set;
int (*tu_cgroup_attach_fn)(const char *name, pid_t pid) = host_stub_cg_attach;
int (*tu_cgroup_stat_fn)(struct cgroup_stat *entries, size_t max_entries) = host_stub_cg_stat;
int (*tu_getaffinity_mask_fn)(pid_t pid, uint64_t *mask_out) = host_stub_getaffinity;
int (*tu_setaffinity_mask_fn)(pid_t pid, uint64_t mask) = host_stub_setaffinity;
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
        } else if (strcmp(argv[i], "--net") == 0) {
            flags |= CLONE_NEWNET;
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
                case 'n': flags |= CLONE_NEWNET; break;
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
            "usage: unshare [-m] [-u] [-p] [-n] [-f] [--hostname NAME] [--cgroup NAME] [cmd [args...]]\n"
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

/* ---------- taskset (CPU affinity tool, ADR-0249) ---------- */

static bool taskset_parse_hex_mask(const char *s, uint64_t *out)
{
    uint64_t v = 0U;
    size_t digits = 0U;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    if (s[0] == '\0') {
        return false;
    }
    while (*s != '\0') {
        uint64_t d;
        char c = *s++;

        if (c >= '0' && c <= '9') {
            d = (uint64_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = (uint64_t)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            d = (uint64_t)(c - 'A' + 10);
        } else {
            return false;
        }
        if (digits >= 16U) {
            return false;
        }
        v = (v << 4) | d;
        ++digits;
    }
    if (v == 0U) {
        return false;
    }
    *out = v;
    return true;
}

static bool taskset_parse_dec_u32(const char **p, uint32_t *out)
{
    const char *s = *p;
    uint64_t v = 0U;

    if (s[0] < '0' || s[0] > '9') {
        return false;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10U + (uint64_t)(*s - '0');
        if (v > 63U) {
            return false;
        }
        ++s;
    }
    *p = s;
    *out = (uint32_t)v;
    return true;
}

static bool taskset_parse_cpu_list(const char *s, uint64_t *out)
{
    uint64_t mask = 0U;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    while (*s != '\0') {
        uint32_t lo = 0U;
        uint32_t hi = 0U;
        uint32_t stride = 1U;

        if (!taskset_parse_dec_u32(&s, &lo)) {
            return false;
        }
        hi = lo;
        if (*s == '-') {
            ++s;
            if (!taskset_parse_dec_u32(&s, &hi) || hi < lo) {
                return false;
            }
            if (*s == ':') {
                ++s;
                if (!taskset_parse_dec_u32(&s, &stride) || stride == 0U) {
                    return false;
                }
            }
        }
        for (uint32_t cpu = lo; cpu <= hi; cpu += stride) {
            mask |= UINT64_C(1) << cpu;
            if (hi - cpu < stride) {
                break;
            }
        }
        if (*s == ',') {
            ++s;
            if (*s == '\0') {
                return false;
            }
        } else if (*s != '\0') {
            return false;
        }
    }
    if (mask == 0U) {
        return false;
    }
    *out = mask;
    return true;
}

static void taskset_format_cpu_list(uint64_t mask, char *buf, size_t cap)
{
    size_t pos = 0U;
    bool first = true;
    int i = 0;

    buf[0] = '\0';
    while (i < 64) {
        if ((mask & (UINT64_C(1) << (unsigned int)i)) == 0U) {
            ++i;
            continue;
        }
        int start = i;
        while (i + 1 < 64 && (mask & (UINT64_C(1) << (unsigned int)(i + 1))) != 0U) {
            ++i;
        }
        int end = i;
        int n;
        if (!first && pos + 1U < cap) {
            buf[pos++] = ',';
        }
        first = false;
        if (end >= start + 2) {
            n = snprintf(buf + pos, cap - pos, "%d-%d", start, end);
        } else if (end == start + 1) {
            n = snprintf(buf + pos, cap - pos, "%d,%d", start, end);
        } else {
            n = snprintf(buf + pos, cap - pos, "%d", start);
        }
        if (n > 0 && (size_t)n < cap - pos) {
            pos += (size_t)n;
        }
        ++i;
    }
}

static bool taskset_parse_pid(const char *s, pid_t *out)
{
    uint64_t v = 0U;

    if (s == NULL || s[0] < '0' || s[0] > '9') {
        return false;
    }
    for (size_t i = 0U; s[i] != '\0'; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10U + (uint64_t)(s[i] - '0');
        if (v > 2147483647U) {
            return false;
        }
    }
    if (v == 0U) {
        return false;
    }
    *out = (pid_t)v;
    return true;
}

static void taskset_print_affinity(pid_t pid, const char *which, uint64_t mask, bool cpu_list)
{
    if (cpu_list) {
        char list_buf[128];

        taskset_format_cpu_list(mask, list_buf, sizeof(list_buf));
        (void)printf("pid %d's %s affinity list: %s\n", (int)pid, which, list_buf);
    } else {
        (void)printf("pid %d's %s affinity mask: %llx\n", (int)pid, which, (unsigned long long)mask);
    }
}

int tu_cmd_taskset(int argc, char **argv)
{
    bool pid_mode = false;
    bool list_mode = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--pid") == 0) {
            pid_mode = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--cpu-list") == 0) {
            list_mode = true;
            ++i;
            continue;
        }
        if (argv[i][1] == '-') {
            (void)fprintf(stderr, "taskset: unknown option '%s'\n", argv[i]);
            return 1;
        }
        for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
            if (argv[i][k] == 'p') {
                pid_mode = true;
            } else if (argv[i][k] == 'c') {
                list_mode = true;
            } else {
                (void)fprintf(stderr, "taskset: unknown option '-%c'\n", argv[i][k]);
                return 1;
            }
        }
        ++i;
    }

    if (pid_mode) {
        if (argc - i == 1) {
            pid_t pid = 0;
            uint64_t cur_mask = 0U;

            if (!taskset_parse_pid(argv[i], &pid)) {
                (void)fprintf(stderr, "taskset: invalid pid '%s'\n", argv[i]);
                return 1;
            }
            if (tu_getaffinity_mask_fn(pid, &cur_mask) != 0) {
                (void)fprintf(stderr, "taskset: failed to get pid %d's affinity: %s\n",
                              (int)pid, strerror(errno));
                return 1;
            }
            taskset_print_affinity(pid, "current", cur_mask, list_mode);
            return 0;
        }
        if (argc - i == 2) {
            uint64_t new_mask = 0U;
            uint64_t cur_mask = 0U;
            pid_t pid = 0;
            bool parsed = list_mode
                ? taskset_parse_cpu_list(argv[i], &new_mask)
                : taskset_parse_hex_mask(argv[i], &new_mask);

            if (!parsed) {
                (void)fprintf(stderr, "taskset: invalid %s '%s'\n",
                              list_mode ? "cpu list" : "mask", argv[i]);
                return 1;
            }
            if (!taskset_parse_pid(argv[i + 1], &pid)) {
                (void)fprintf(stderr, "taskset: invalid pid '%s'\n", argv[i + 1]);
                return 1;
            }
            if (tu_getaffinity_mask_fn(pid, &cur_mask) != 0) {
                (void)fprintf(stderr, "taskset: failed to get pid %d's affinity: %s\n",
                              (int)pid, strerror(errno));
                return 1;
            }
            taskset_print_affinity(pid, "current", cur_mask, list_mode);
            if (tu_setaffinity_mask_fn(pid, new_mask) != 0) {
                (void)fprintf(stderr, "taskset: failed to set pid %d's affinity: %s\n",
                              (int)pid, strerror(errno));
                return 1;
            }
            if (tu_getaffinity_mask_fn(pid, &cur_mask) != 0) {
                cur_mask = new_mask;
            }
            taskset_print_affinity(pid, "new", cur_mask, list_mode);
            return 0;
        }
        (void)fprintf(stderr, "usage: taskset [-c] -p [mask|list] <pid>\n");
        return 1;
    }

    if (argc - i < 2) {
        (void)fprintf(stderr, "usage: taskset [-c] <mask|list> <cmd> [args...]\n");
        return 1;
    }
    {
        uint64_t new_mask = 0U;
        bool parsed = list_mode
            ? taskset_parse_cpu_list(argv[i], &new_mask)
            : taskset_parse_hex_mask(argv[i], &new_mask);

        if (!parsed) {
            (void)fprintf(stderr, "taskset: invalid %s '%s'\n",
                          list_mode ? "cpu list" : "mask", argv[i]);
            return 1;
        }
        if (tu_setaffinity_mask_fn(0, new_mask) != 0) {
            (void)fprintf(stderr, "taskset: failed to set affinity: %s\n", strerror(errno));
            return 1;
        }
        (void)tu_execvp_fn(argv[i + 1], &argv[i + 1]);
        (void)fprintf(stderr, "taskset: exec '%s' failed: %s\n", argv[i + 1], strerror(errno));
        return 127;
    }
}
