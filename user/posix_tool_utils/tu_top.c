#include "user/posix_tool_utils/tu_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

const char *tu_proc_root = "/proc";

static volatile sig_atomic_t top_stop_flag;

static void top_on_signal(int sig)
{
    (void)sig;
    top_stop_flag = 1;
}

struct top_proc_row {
    unsigned long pid;
    unsigned long pgid;
    unsigned long sid;
    unsigned long uid;
    unsigned long fds;
    unsigned long has_ctty;
};

static int cmp_top_proc(const void *a, const void *b)
{
    const struct top_proc_row *pa = (const struct top_proc_row *)a;
    const struct top_proc_row *pb = (const struct top_proc_row *)b;

    if (pa->pid < pb->pid) return -1;
    if (pa->pid > pb->pid) return 1;
    return 0;
}

static uint64_t top_sat_mul(uint64_t a, uint64_t b)
{
    if (a != 0ULL && b > UINT64_MAX / a) {
        return UINT64_MAX;
    }
    return a * b;
}

static void format_q16_load(unsigned long q16, char out[16])
{
    unsigned long whole = q16 >> 16;
    unsigned long frac = ((q16 & 0xffffUL) * 100UL) >> 16;

    (void)snprintf(out, 16U, "%lu.%02lu", whole, frac);
}

static __attribute__((noinline)) bool parse_proc_status(
    const char *root,
    unsigned long pid,
    struct top_proc_row *row
)
{
    char path[128];

    (void)snprintf(path, sizeof(path), "%s/%lu/status", root, pid);
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        return false;
    }
    char buf[256];
    size_t len = 0U;

    while (len + 1U < sizeof(buf)) {
        ssize_t n = read(fd, buf + len, sizeof(buf) - 1U - len);

        if (n < 0) {
            if (errno == EINTR) continue;
            (void)close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    (void)close(fd);
    if (len == 0U) {
        return false;
    }
    buf[len] = '\0';
    memset(row, 0, sizeof(*row));
    row->pid = pid;
    char *p = buf;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (strncmp(p, "Pid:", 4U) == 0) {
            row->pid = strtoul(p + 4U, NULL, 10);
        } else if (strncmp(p, "Pgid:", 5U) == 0) {
            row->pgid = strtoul(p + 5U, NULL, 10);
        } else if (strncmp(p, "Sid:", 4U) == 0) {
            row->sid = strtoul(p + 4U, NULL, 10);
        } else if (strncmp(p, "Uid:", 4U) == 0) {
            row->uid = strtoul(p + 4U, NULL, 10);
        } else if (strncmp(p, "OpenFds:", 8U) == 0) {
            row->fds = strtoul(p + 8U, NULL, 10);
        } else if (strncmp(p, "HasCtty:", 8U) == 0) {
            row->has_ctty = strtoul(p + 8U, NULL, 10);
        }
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    return true;
}

static __attribute__((noinline)) void read_services_summary(
    const char *root,
    unsigned long *online_cp_out,
    unsigned long *managed_out
)
{
    *online_cp_out = 0UL;
    *managed_out = 0UL;
    char path[128];

    (void)snprintf(path, sizeof(path), "%s/services", root);
    size_t sz = 0U;
    uint8_t *raw = tu_read_file(path, &sz);

    if (raw == NULL) {
        return;
    }
    char *buf = (char *)malloc(sz + 1U);

    if (buf == NULL) {
        free(raw);
        return;
    }
    memcpy(buf, raw, sz);
    buf[sz] = '\0';
    free(raw);
    char *p = buf;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        if (strncmp(p, "ds online", 9U) == 0
            || strncmp(p, "sched online", 12U) == 0
            || strncmp(p, "rs online", 9U) == 0) {
            ++(*online_cp_out);
        } else if (strncmp(p, "service ", 8U) == 0) {
            ++(*managed_out);
        }
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    free(buf);
}

static bool name_is_pid(const char *s, unsigned long *pid_out)
{
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    for (size_t i = 0U; s[i] != '\0'; ++i) {
        if (!isdigit((unsigned char)s[i])) {
            return false;
        }
    }
    unsigned long v = strtoul(s, NULL, 10);

    if (v == 0UL) {
        return false;
    }
    *pid_out = v;
    return true;
}

static __attribute__((noinline)) int render_top_frame(bool clear_screen, unsigned long filter_pid)
{
    const char *root = (tu_proc_root != NULL && tu_proc_root[0] != '\0') ? tu_proc_root : "/proc";
    struct sysinfo si;

    memset(&si, 0, sizeof(si));
    if (tu_sysinfo_fn(&si) != 0) {
        (void)fprintf(stderr, "top: sysinfo failed: %s\n", strerror(errno));
        return 1;
    }
    unsigned long up_sec = si.uptime > 0 ? (unsigned long)si.uptime : 0UL;
    unsigned long up_d = up_sec / 86400UL;
    unsigned long up_h = (up_sec % 86400UL) / 3600UL;
    unsigned long up_m = (up_sec % 3600UL) / 60UL;
    unsigned long up_s = up_sec % 60UL;
    char l1[16], l5[16], l15[16];

    format_q16_load(si.loads[0], l1);
    format_q16_load(si.loads[1], l5);
    format_q16_load(si.loads[2], l15);

    uint64_t munit = si.mem_unit > 0U ? (uint64_t)si.mem_unit : 1ULL;
    uint64_t mem_tot_k = top_sat_mul((uint64_t)si.totalram, munit) / 1024ULL;
    uint64_t mem_free_k = top_sat_mul((uint64_t)si.freeram, munit) / 1024ULL;
    uint64_t mem_used_k = mem_tot_k >= mem_free_k ? (mem_tot_k - mem_free_k) : 0ULL;

    struct top_proc_row *rows = NULL;
    size_t row_cnt = 0U, row_cap = 0U;
    DIR *dir = opendir(root);

    if (dir == NULL) {
        (void)fprintf(stderr, "top: cannot open %s: %s\n", root, strerror(errno));
        return 1;
    }
    struct dirent *de;

    while ((de = readdir(dir)) != NULL) {
        unsigned long pid = 0UL;

        if (!name_is_pid(de->d_name, &pid)) {
            continue;
        }
        if (filter_pid != 0UL && pid != filter_pid) {
            continue;
        }
        struct top_proc_row row;

        if (!parse_proc_status(root, pid, &row)) {
            continue;
        }
        if (row_cnt >= row_cap) {
            size_t nc = row_cap == 0U ? 16U : (row_cap * 2U);
            struct top_proc_row *nr = (struct top_proc_row *)realloc(rows, nc * sizeof(*nr));

            if (nr == NULL) {
                break;
            }
            rows = nr;
            row_cap = nc;
        }
        rows[row_cnt++] = row;
    }
    (void)closedir(dir);
    if (row_cnt > 1U) {
        qsort(rows, row_cnt, sizeof(*rows), cmp_top_proc);
    }

    unsigned long cp_online = 0UL, managed_svcs = 0UL;

    read_services_summary(root, &cp_online, &managed_svcs);

    if (clear_screen) {
        (void)fputs("\033[H\033[2J", stdout);
    }
    if (up_d > 0UL) {
        (void)printf(
            "top - up %lu day(s), %02lu:%02lu:%02lu,  load average: %s, %s, %s\n",
            up_d, up_h, up_m, up_s, l1, l5, l15
        );
    } else {
        (void)printf(
            "top - up %02lu:%02lu:%02lu,  load average: %s, %s, %s\n",
            up_h, up_m, up_s, l1, l5, l15
        );
    }
    (void)printf(
        "Tasks: %u total, %zu user procfs, %lu control-plane online, %lu managed services\n",
        (unsigned)si.procs, row_cnt, cp_online, managed_svcs
    );
    (void)printf(
        "KiB Mem: %10llu total, %10llu used, %10llu free\n",
        (unsigned long long)mem_tot_k,
        (unsigned long long)mem_used_k,
        (unsigned long long)mem_free_k
    );
    (void)printf("\n%6s %6s %6s %6s %5s %5s\n", "PID", "PGID", "SID", "UID", "FDS", "CTTY");
    for (size_t i = 0U; i < row_cnt; ++i) {
        (void)printf(
            "%6lu %6lu %6lu %6lu %5lu %5s\n",
            rows[i].pid,
            rows[i].pgid,
            rows[i].sid,
            rows[i].uid,
            rows[i].fds,
            rows[i].has_ctty != 0UL ? "yes" : "no"
        );
    }
    (void)fflush(stdout);
    free(rows);
    return 0;
}

static bool parse_delay_ms(const char *s, long *out_ms)
{
    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    unsigned long sec = 0UL;
    unsigned long ms = 0UL;
    size_t i = 0U;
    bool any = false;

    while (isdigit((unsigned char)s[i])) {
        unsigned long d = (unsigned long)(s[i] - '0');

        if (sec > (3600UL - d) / 10UL) return false;
        sec = sec * 10UL + d;
        any = true;
        ++i;
    }
    if (s[i] == '.') {
        ++i;
        unsigned long scale = 100UL;

        while (isdigit((unsigned char)s[i])) {
            unsigned long d = (unsigned long)(s[i] - '0');

            any = true;
            if (scale > 0UL) {
                ms += d * scale;
                scale /= 10UL;
            }
            if (sec == 3600UL && d != 0UL) {
                return false;
            }
            ++i;
        }
    }
    if (!any || s[i] != '\0') {
        return false;
    }
    long total = (long)(sec * 1000UL + ms);

    if (total < 10L) {
        total = 10L;
    }
    *out_ms = total;
    return true;
}

static bool parse_pos_ul(const char *s, unsigned long max_v, unsigned long *out)
{
    if (s == NULL || !isdigit((unsigned char)s[0])) {
        return false;
    }
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v == 0UL || v > max_v) {
        return false;
    }
    *out = v;
    return true;
}

int tu_cmd_top(int argc, char **argv)
{
    bool batch = false;
    bool has_iters = false;
    unsigned long iters = 1UL;
    long delay_ms = 1000L;
    unsigned long filter_pid = 0UL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                (void)fprintf(stderr, "usage: top [-b] [-n count] [-d seconds] [-p pid]\n");
                return 2;
            }
            break;
        }
        if (argv[i][0] != '-' || argv[i][1] == '\0') {
            (void)fprintf(stderr, "usage: top [-b] [-n count] [-d seconds] [-p pid]\n");
            return 2;
        }
        for (size_t k = 1U; argv[i][k] != '\0'; ++k) {
            char opt = argv[i][k];
            const char *val = NULL;

            if (opt == 'b') {
                batch = true;
                continue;
            }
            if (opt == 'n' || opt == 'd' || opt == 'p') {
                if (argv[i][k + 1U] != '\0') {
                    val = &argv[i][k + 1U];
                } else if (i + 1 < argc) {
                    val = argv[++i];
                } else {
                    (void)fprintf(stderr, "top: option -%c requires an argument\n", opt);
                    return 2;
                }
                if (opt == 'n') {
                    if (!parse_pos_ul(val, 1000000UL, &iters)) {
                        (void)fprintf(stderr, "top: invalid -n count\n");
                        return 2;
                    }
                    has_iters = true;
                } else if (opt == 'd') {
                    if (!parse_delay_ms(val, &delay_ms)) {
                        (void)fprintf(stderr, "top: invalid -d delay\n");
                        return 2;
                    }
                } else {
                    if (!parse_pos_ul(val, 4194304UL, &filter_pid)) {
                        (void)fprintf(stderr, "top: invalid -p pid\n");
                        return 2;
                    }
                }
                break;
            }
            (void)fprintf(stderr, "usage: top [-b] [-n count] [-d seconds] [-p pid]\n");
            return 2;
        }
    }

    bool interactive = !batch && isatty(STDOUT_FILENO) != 0 && isatty(STDIN_FILENO) != 0;

    if (!has_iters) {
        iters = interactive ? 0UL : 1UL; /* 0 == infinite until 'q' or signal in interactive TTY */
    }
    struct termios saved_tio;
    bool raw_enabled = false;
    struct sigaction old_int, old_term, old_hup;
    bool sig_int_ok = false, sig_term_ok = false, sig_hup_ok = false;

    top_stop_flag = 0;
    if (interactive) {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = top_on_signal;
        (void)sigemptyset(&sa.sa_mask);
        sig_int_ok = sigaction(SIGINT, &sa, &old_int) == 0;
        sig_term_ok = sigaction(SIGTERM, &sa, &old_term) == 0;
        sig_hup_ok = sigaction(SIGHUP, &sa, &old_hup) == 0;
        if (tcgetattr(STDIN_FILENO, &saved_tio) == 0) {
            struct termios raw = saved_tio;

            raw.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG);
            raw.c_cc[VMIN] = 0;
            raw.c_cc[VTIME] = 0;
            if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
                raw_enabled = true;
            }
        }
    }

    int rc = 0;

    for (unsigned long step = 0UL; !top_stop_flag && (iters == 0UL || step < iters); ++step) {
        if (step > 0UL && !interactive) {
            (void)putchar('\n');
        }
        rc = render_top_frame(interactive, filter_pid);
        if (rc != 0 || top_stop_flag) {
            break;
        }
        if (iters != 0UL && step + 1UL >= iters) {
            break;
        }
        if (interactive) {
            struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
            int pr = poll(&pfd, 1U, (int)delay_ms);

            if (top_stop_flag) {
                break;
            }
            if (pr < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (pr > 0) {
                if ((pfd.revents & POLLIN) != 0) {
                    char ch = 0;
                    ssize_t r = read(STDIN_FILENO, &ch, 1U);

                    if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) {
                        break;
                    }
                    if (r == 1 && (ch == 'q' || ch == 'Q' || ch == 3)) {
                        break;
                    }
                } else if ((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
                    break;
                }
            }
        } else {
            struct timespec ts;

            ts.tv_sec = delay_ms / 1000L;
            ts.tv_nsec = (delay_ms % 1000L) * 1000000L;
            (void)nanosleep(&ts, NULL);
        }
    }
    if (raw_enabled) {
        (void)tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio);
    }
    if (sig_int_ok) (void)sigaction(SIGINT, &old_int, NULL);
    if (sig_term_ok) (void)sigaction(SIGTERM, &old_term, NULL);
    if (sig_hup_ok) (void)sigaction(SIGHUP, &old_hup, NULL);
    return rc;
}
