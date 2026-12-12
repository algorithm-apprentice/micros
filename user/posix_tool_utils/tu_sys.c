#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

static void default_shutdown_syslog(const char *msg)
{
    openlog("shutdown", LOG_PID, LOG_AUTH);
    syslog(LOG_ALERT, "%s", msg);
    closelog();
}

int (*tu_sysinfo_fn)(struct sysinfo *info) = sysinfo;
void (*tu_sync_fn)(void) = sync;
int (*tu_reboot_fn)(int howto) = reboot;
uid_t (*tu_geteuid_fn)(void) = geteuid;
unsigned int (*tu_sleep_fn)(unsigned int seconds) = sleep;
void (*tu_shutdown_syslog_fn)(const char *msg) = default_shutdown_syslog;
const char *tu_rc_shutdown_path = "/etc/rc.shutdown";
uid_t tu_rc_shutdown_expected_uid = 0U;

enum free_unit {
    FREE_UNIT_BYTES = 0,
    FREE_UNIT_KIB,
    FREE_UNIT_MIB,
    FREE_UNIT_GIB,
    FREE_UNIT_HUMAN
};

static void format_mem_value(uint64_t bytes, enum free_unit unit, char *out, size_t cap)
{
    if (unit == FREE_UNIT_BYTES) {
        (void)snprintf(out, cap, "%llu", (unsigned long long)bytes);
        return;
    }
    if (unit == FREE_UNIT_KIB) {
        (void)snprintf(out, cap, "%llu", (unsigned long long)(bytes / 1024ULL));
        return;
    }
    if (unit == FREE_UNIT_MIB) {
        (void)snprintf(out, cap, "%llu", (unsigned long long)(bytes / (1024ULL * 1024ULL)));
        return;
    }
    if (unit == FREE_UNIT_GIB) {
        (void)snprintf(
            out, cap, "%llu", (unsigned long long)(bytes / (1024ULL * 1024ULL * 1024ULL))
        );
        return;
    }
    static const char *const suffixes[4] = {"B", "Ki", "Mi", "Gi"};
    uint64_t div = 1ULL;
    size_t idx = 0U;

    while (idx < 3U && bytes >= div * 1024ULL) {
        div *= 1024ULL;
        ++idx;
    }
    if (idx == 0U) {
        (void)snprintf(out, cap, "%lluB", (unsigned long long)bytes);
        return;
    }
    uint64_t whole = bytes / div;
    uint64_t tenths = ((bytes % div) * 10ULL) / div;

    (void)snprintf(
        out, cap, "%llu.%llu%s",
        (unsigned long long)whole,
        (unsigned long long)tenths,
        suffixes[idx]
    );
}

static void print_vfs_meminfo(void)
{
    int fd = open("/proc/meminfo", O_RDONLY);

    if (fd < 0) {
        return;
    }
    char buf[384];
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);

    (void)close(fd);
    if (n <= 0) {
        return;
    }
    buf[n] = '\0';
    unsigned long long vnodes_tot = 0, vnodes_act = 0, files_act = 0;
    unsigned long long procs_act = 0, pipes_act = 0, socks_act = 0;
    bool any = false;
    char *p = buf;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (strncmp(p, "VfsVnodesTotal:", 15U) == 0) {
            vnodes_tot = strtoull(p + 15U, NULL, 10);
            any = true;
        } else if (strncmp(p, "VfsVnodesActive:", 16U) == 0) {
            vnodes_act = strtoull(p + 16U, NULL, 10);
            any = true;
        } else if (strncmp(p, "VfsOpenFilesActive:", 19U) == 0) {
            files_act = strtoull(p + 19U, NULL, 10);
            any = true;
        } else if (strncmp(p, "VfsProcessesActive:", 19U) == 0) {
            procs_act = strtoull(p + 19U, NULL, 10);
            any = true;
        } else if (strncmp(p, "VfsPipesActive:", 15U) == 0) {
            pipes_act = strtoull(p + 15U, NULL, 10);
            any = true;
        } else if (strncmp(p, "VfsSocketsActive:", 17U) == 0) {
            socks_act = strtoull(p + 17U, NULL, 10);
            any = true;
        }
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    if (any) {
        (void)printf(
            "VFS:  vnodes=%llu/%llu open_files=%llu procs=%llu pipes=%llu sockets=%llu\n",
            vnodes_act, vnodes_tot, files_act, procs_act, pipes_act, socks_act
        );
    }
}

static uint64_t sat_mul_u64(uint64_t a, uint64_t b)
{
    if (a != 0ULL && b > UINT64_MAX / a) {
        return UINT64_MAX;
    }
    return a * b;
}

static uint64_t sat_add_u64(uint64_t a, uint64_t b)
{
    if (b > UINT64_MAX - a) {
        return UINT64_MAX;
    }
    return a + b;
}

int tu_cmd_free(int argc, char **argv)
{
    enum free_unit unit = FREE_UNIT_KIB;
    bool show_total = false;
    bool verbose_vfs = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            break;
        }
        if (strcmp(argv[i], "--bytes") == 0) {
            unit = FREE_UNIT_BYTES;
        } else if (strcmp(argv[i], "--kibi") == 0) {
            unit = FREE_UNIT_KIB;
        } else if (strcmp(argv[i], "--mebi") == 0) {
            unit = FREE_UNIT_MIB;
        } else if (strcmp(argv[i], "--gibi") == 0) {
            unit = FREE_UNIT_GIB;
        } else if (strcmp(argv[i], "--human") == 0) {
            unit = FREE_UNIT_HUMAN;
        } else if (strcmp(argv[i], "--total") == 0) {
            show_total = true;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0' && argv[i][1] != '-') {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                switch (argv[i][k]) {
                case 'b': unit = FREE_UNIT_BYTES; break;
                case 'k': unit = FREE_UNIT_KIB; break;
                case 'm': unit = FREE_UNIT_MIB; break;
                case 'g': unit = FREE_UNIT_GIB; break;
                case 'h': unit = FREE_UNIT_HUMAN; break;
                case 't': show_total = true; break;
                case 'v': verbose_vfs = true; break;
                default:
                    (void)fprintf(stderr, "free: invalid option -- '%c'\n", argv[i][k]);
                    return 2;
                }
            }
        } else {
            (void)fprintf(stderr, "free: unrecognized option '%s'\n", argv[i]);
            return 2;
        }
    }

    struct sysinfo si;

    memset(&si, 0, sizeof(si));
    if (tu_sysinfo_fn(&si) != 0) {
        (void)fprintf(stderr, "free: sysinfo failed: %s\n", strerror(errno));
        return 1;
    }
    uint64_t munit = si.mem_unit > 0U ? (uint64_t)si.mem_unit : 1ULL;
    uint64_t mem_total = sat_mul_u64((uint64_t)si.totalram, munit);
    uint64_t mem_free = sat_mul_u64((uint64_t)si.freeram, munit);
    uint64_t mem_used = mem_total >= mem_free ? (mem_total - mem_free) : 0ULL;
    uint64_t swap_total = sat_mul_u64((uint64_t)si.totalswap, munit);
    uint64_t swap_free = sat_mul_u64((uint64_t)si.freeswap, munit);
    uint64_t swap_used = swap_total >= swap_free ? (swap_total - swap_free) : 0ULL;

    char s_tot[32], s_used[32], s_free[32];

    (void)printf("              total        used        free\n");
    format_mem_value(mem_total, unit, s_tot, sizeof(s_tot));
    format_mem_value(mem_used, unit, s_used, sizeof(s_used));
    format_mem_value(mem_free, unit, s_free, sizeof(s_free));
    (void)printf("Mem:   %12s%12s%12s\n", s_tot, s_used, s_free);

    format_mem_value(swap_total, unit, s_tot, sizeof(s_tot));
    format_mem_value(swap_used, unit, s_used, sizeof(s_used));
    format_mem_value(swap_free, unit, s_free, sizeof(s_free));
    (void)printf("Swap:  %12s%12s%12s\n", s_tot, s_used, s_free);

    if (show_total) {
        format_mem_value(sat_add_u64(mem_total, swap_total), unit, s_tot, sizeof(s_tot));
        format_mem_value(sat_add_u64(mem_used, swap_used), unit, s_used, sizeof(s_used));
        format_mem_value(sat_add_u64(mem_free, swap_free), unit, s_free, sizeof(s_free));
        (void)printf("Total: %12s%12s%12s\n", s_tot, s_used, s_free);
    }
    if (verbose_vfs) {
        print_vfs_meminfo();
    }
    return 0;
}

static int run_power_action(const char *prog, int default_mode, int argc, char **argv)
{
    int mode = default_mode;
    bool force = false;
    bool nosync = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            break;
        }
        if (strcmp(argv[i], "--force") == 0) {
            force = true;
        } else if (strcmp(argv[i], "--no-sync") == 0) {
            nosync = true;
        } else if (strcmp(argv[i], "--poweroff") == 0) {
            mode = RB_POWER_OFF;
        } else if (strcmp(argv[i], "--reboot") == 0) {
            mode = RB_AUTOBOOT;
        } else if (strcmp(argv[i], "--halt") == 0) {
            mode = RB_HALT_SYSTEM;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0' && argv[i][1] != '-') {
            for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
                switch (argv[i][k]) {
                case 'f': force = true; break;
                case 'n': nosync = true; break;
                case 'p': mode = RB_POWER_OFF; break;
                default:
                    (void)fprintf(stderr, "%s: invalid option -- '%c'\n", prog, argv[i][k]);
                    return 2;
                }
            }
        } else {
            (void)fprintf(stderr, "%s: unrecognized option '%s'\n", prog, argv[i]);
            return 2;
        }
    }
    if (!nosync && !force) {
        tu_sync_fn();
    }
#ifdef RB_NOSYNC
    if (force) {
        mode |= RB_NOSYNC;
    }
#endif
    if (tu_reboot_fn(mode) != 0) {
        (void)fprintf(stderr, "%s: %s\n", prog, strerror(errno));
        return 1;
    }
    return 0;
}

int tu_cmd_reboot(int argc, char **argv)
{
    return run_power_action("reboot", RB_AUTOBOOT, argc, argv);
}

int tu_cmd_poweroff(int argc, char **argv)
{
    return run_power_action("poweroff", RB_POWER_OFF, argc, argv);
}

int tu_cmd_halt(int argc, char **argv)
{
    return run_power_action("halt", RB_HALT_SYSTEM, argc, argv);
}

static bool parse_shutdown_delay(const char *spec, unsigned int *mins_out)
{
    if (spec == NULL || spec[0] == '\0') return false;
    if (strcmp(spec, "now") == 0) {
        *mins_out = 0U;
        return true;
    }
    if (spec[0] != '+' || spec[1] < '0' || spec[1] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long val = strtoul(spec + 1, &end, 10);

    if (errno == ERANGE || end == spec + 1 || *end != '\0' || val > 1440UL) {
        return false;
    }
    *mins_out = (unsigned int)val;
    return true;
}

static __attribute__((noinline)) void run_rc_shutdown_script(void)
{
    const char *path = tu_rc_shutdown_path;
    struct stat st;

    if (path == NULL || path[0] == '\0') return;
    if (lstat(path, &st) != 0) {
        if (errno != ENOENT) {
            (void)fprintf(stderr, "shutdown: cannot stat '%s': %s\n", path, strerror(errno));
        }
        return;
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != tu_rc_shutdown_expected_uid
        || (st.st_mode & (mode_t)0022) != 0) {
        (void)fprintf(stderr, "shutdown: refusing untrusted '%s'\n", path);
        return;
    }
    (void)fflush(NULL);
    pid_t pid = fork();

    if (pid < 0) {
        (void)fprintf(stderr, "shutdown: fork failed for '%s': %s\n", path, strerror(errno));
        return;
    }
    if (pid == 0) {
        char *const sh_argv[] = {(char *)"sh", (char *)path, NULL};
        char *const sh_envp[] = {(char *)"PATH=/bin:/sbin", NULL};

        (void)execve("/bin/sh", sh_argv, sh_envp);
        _exit(127);
    }
    int status = 0;
    pid_t w;

    do {
        w = waitpid(pid, &status, 0);
    } while (w < 0 && errno == EINTR);
    if (w < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        (void)fprintf(stderr, "shutdown: '%s' exited abnormally; proceeding\n", path);
    }
}

static __attribute__((noinline)) void shutdown_emit_notice(
    const char *action,
    unsigned int delay_min,
    bool dry_run,
    bool quiet,
    const char *user_msg
)
{
    char notice[256];

    if (delay_min == 0U) {
        if (user_msg[0] != '\0') {
            (void)snprintf(
                notice, sizeof(notice),
                "system going down for %s%s now (%s)",
                action, dry_run ? " [dry-run]" : "", user_msg
            );
        } else {
            (void)snprintf(
                notice, sizeof(notice),
                "system going down for %s%s now",
                action, dry_run ? " [dry-run]" : ""
            );
        }
    } else {
        if (user_msg[0] != '\0') {
            (void)snprintf(
                notice, sizeof(notice),
                "system going down for %s%s in %u minute(s) (%s)",
                action, dry_run ? " [dry-run]" : "", delay_min, user_msg
            );
        } else {
            (void)snprintf(
                notice, sizeof(notice),
                "system going down for %s%s in %u minute(s)",
                action, dry_run ? " [dry-run]" : "", delay_min
            );
        }
    }
    if (tu_shutdown_syslog_fn != NULL) {
        tu_shutdown_syslog_fn(notice);
    }
    if (!quiet) {
        (void)fprintf(stdout, "shutdown: %s\n", notice);
        (void)fflush(stdout);
    }
}

int tu_cmd_shutdown(int argc, char **argv)
{
    int mode = RB_POWER_OFF;
    bool has_reboot = false;
    bool has_poweroff = false;
    bool has_halt = false;
    bool dry_run = false;
    bool skip_rc = false;
    bool quiet = false;
    int argi = 1;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        if (strcmp(argv[argi], "--") == 0) {
            ++argi;
            break;
        }
        for (size_t k = 1U; argv[argi][k] != '\0'; ++k) {
            switch (argv[argi][k]) {
            case 'h':
            case 'p':
                mode = RB_POWER_OFF;
                has_poweroff = true;
                break;
            case 'H':
                mode = (int)RB_HALT_SYSTEM;
                has_halt = true;
                break;
            case 'r':
                mode = RB_AUTOBOOT;
                has_reboot = true;
                break;
            case 'k':
                dry_run = true;
                break;
            case 'n':
                skip_rc = true;
                break;
            case 'q':
                quiet = true;
                break;
            default:
                (void)fprintf(stderr, "usage: shutdown [-h | -H | -p | -r] [-k] [-n] [-q] <now | +m> [message...]\n");
                return 2;
            }
        }
        ++argi;
    }
    if ((int)has_reboot + (int)has_poweroff + (int)has_halt > 1) {
        (void)fprintf(stderr, "shutdown: conflicting action options\n");
        return 2;
    }
    if (argi >= argc) {
        (void)fprintf(stderr, "usage: shutdown [-h | -H | -p | -r] [-k] [-n] [-q] <now | +m> [message...]\n");
        return 2;
    }
    unsigned int delay_min = 0U;

    if (!parse_shutdown_delay(argv[argi], &delay_min)) {
        (void)fprintf(stderr, "shutdown: invalid time '%s' (expected 'now' or '+0..+1440')\n", argv[argi]);
        return 2;
    }
    ++argi;

    if (tu_geteuid_fn() != 0U) {
        (void)fprintf(stderr, "shutdown: Operation not permitted\n");
        return 1;
    }

    char msg[160];
    size_t pos = 0U;

    msg[0] = '\0';
    for (int i = argi; i < argc && pos + 1U < sizeof(msg); ++i) {
        if (i > argi && pos + 1U < sizeof(msg)) {
            msg[pos++] = ' ';
        }
        for (const char *s = argv[i]; *s != '\0' && pos + 1U < sizeof(msg); ++s) {
            unsigned char ch = (unsigned char)*s;

            msg[pos++] = (ch < 0x20U || (ch >= 0x7fU && ch <= 0x9fU)) ? ' ' : (char)ch;
        }
    }
    msg[pos] = '\0';

    const char *action = (mode == (int)RB_AUTOBOOT) ? "reboot"
        : ((mode == (int)RB_HALT_SYSTEM) ? "halt" : "poweroff");

    shutdown_emit_notice(action, delay_min, dry_run, quiet, msg);
    if (dry_run) {
        return 0;
    }
    if (delay_min > 0U && tu_sleep_fn != NULL) {
        unsigned int rem = delay_min * 60U;

        while (rem > 0U) {
            rem = tu_sleep_fn(rem);
        }
    }
    if (!skip_rc) {
        run_rc_shutdown_script();
    }
    tu_sync_fn();
    if (tu_reboot_fn(mode) != 0) {
        (void)fprintf(stderr, "shutdown: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}
