#include "user/posix_base_utils/bu_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ==================== chown / chgrp ==================== */

static bool sys_parse_uid(const char *s, uid_t *out)
{
    long v = 0;
    if (bu_parse_long(s, &v) && v >= 0) {
        *out = (uid_t)v;
        return true;
    }
    struct passwd *pw = getpwnam(s);
    if (pw != NULL) {
        *out = pw->pw_uid;
        return true;
    }
    return false;
}

static bool sys_parse_gid(const char *s, gid_t *out)
{
    long v = 0;
    if (bu_parse_long(s, &v) && v >= 0) {
        *out = (gid_t)v;
        return true;
    }
    struct group *gr = getgrnam(s);
    if (gr != NULL) {
        *out = gr->gr_gid;
        return true;
    }
    return false;
}

static int chown_tree(const char *path, uid_t uid, gid_t gid, bool recursive, bool no_deref)
{
    struct stat st;
    int rc = 0;

    if (lstat(path, &st) != 0) {
        (void)fprintf(stderr, "chown: cannot stat %s\n", path);
        return 1;
    }
    if (!(no_deref && S_ISLNK(st.st_mode))) {
        if (chown(path, uid, gid) != 0) {
            (void)fprintf(stderr, "chown: cannot change %s\n", path);
            rc = 1;
        }
    }
    if (recursive && S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(path);
        if (dir == NULL) return 1;
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            size_t len = strlen(path) + 1U + strlen(de->d_name) + 1U;
            char *sub = (char *)malloc(len);
            if (sub == NULL) { rc = 1; break; }
            (void)snprintf(sub, len, "%s/%s", path, de->d_name);
            if (chown_tree(sub, uid, gid, true, no_deref) != 0) rc = 1;
            free(sub);
        }
        (void)closedir(dir);
    }
    return rc;
}

int bu_cmd_chown(int argc, char **argv)
{
    bool recursive = false, no_deref = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'R') recursive = true;
            else if (*p == 'h') no_deref = true;
            else if (*p == 'H' || *p == 'L' || *p == 'P') { /* accepted */ }
            else return 1;
        }
        ++i;
    }
    if (argc - i < 2) return 1;
    const char *spec = argv[i++];
    uid_t uid = (uid_t)-1;
    gid_t gid = (gid_t)-1;
    const char *colon = strchr(spec, ':');

    if (colon != NULL) {
        size_t ulen = (size_t)(colon - spec);
        if (ulen > 0) {
            char *ubuf = (char *)malloc(ulen + 1U);
            if (ubuf == NULL) return 1;
            memcpy(ubuf, spec, ulen);
            ubuf[ulen] = '\0';
            bool ok = sys_parse_uid(ubuf, &uid);
            free(ubuf);
            if (!ok) return 1;
        }
        if (colon[1] != '\0' && !sys_parse_gid(colon + 1, &gid)) return 1;
    } else {
        if (!sys_parse_uid(spec, &uid)) return 1;
    }
    int rc = 0;
    for (; i < argc; ++i) {
        if (chown_tree(argv[i], uid, gid, recursive, no_deref) != 0) rc = 1;
    }
    return rc;
}

int bu_cmd_chgrp(int argc, char **argv)
{
    bool recursive = false, no_deref = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'R') recursive = true;
            else if (*p == 'h') no_deref = true;
            else if (*p == 'H' || *p == 'L' || *p == 'P') { /* accepted */ }
            else return 1;
        }
        ++i;
    }
    if (argc - i < 2) return 1;
    gid_t gid = (gid_t)-1;
    if (!sys_parse_gid(argv[i++], &gid)) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        if (chown_tree(argv[i], (uid_t)-1, gid, recursive, no_deref) != 0) rc = 1;
    }
    return rc;
}

/* ==================== uname ==================== */

int bu_cmd_uname(int argc, char **argv)
{
    unsigned int mask = 0;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'a') mask |= 0x1FU;
            else if (*p == 's') mask |= 0x01U;
            else if (*p == 'n') mask |= 0x02U;
            else if (*p == 'r') mask |= 0x04U;
            else if (*p == 'v') mask |= 0x08U;
            else if (*p == 'm') mask |= 0x10U;
            else return 1;
        }
        ++i;
    }
    if (mask == 0) mask = 0x01U;
    struct utsname *u = (struct utsname *)calloc(1U, sizeof(*u));
    if (u == NULL) return 1;
    if (uname(u) != 0) { free(u); return 1; }
    bool first = true;
    const char *parts[5] = {u->sysname, u->nodename, u->release, u->version, u->machine};
    for (unsigned int k = 0; k < 5U; ++k) {
        if ((mask & (1U << k)) != 0U) {
            (void)printf("%s%s", first ? "" : " ", parts[k]);
            first = false;
        }
    }
    (void)putchar('\n');
    (void)fflush(stdout);
    free(u);
    return 0;
}

/* ==================== tty / stty ==================== */

int bu_cmd_tty(int argc, char **argv)
{
    bool silent = false;
    if (argc > 1 && strcmp(argv[1], "-s") == 0) silent = true;
    if (!isatty(STDIN_FILENO)) {
        if (!silent) { (void)puts("not a tty"); (void)fflush(stdout); }
        return 1;
    }
    const char *name = ttyname(STDIN_FILENO);
    if (!silent) {
        (void)puts(name != NULL ? name : "/dev/tty");
        (void)fflush(stdout);
    }
    return 0;
}

int bu_cmd_stty(int argc, char **argv)
{
    struct termios t;

    if (tcgetattr(STDIN_FILENO, &t) != 0) {
        (void)fprintf(stderr, "stty: stdin is not a terminal\n");
        return 1;
    }
    if (argc == 1 || strcmp(argv[1], "-a") == 0) {
        (void)printf(
            "speed 38400 baud; %sicrnl %sonlcr %sisig %sicanon %secho\n",
            (t.c_iflag & ICRNL) ? "" : "-",
            (t.c_oflag & ONLCR) ? "" : "-",
            (t.c_lflag & ISIG) ? "" : "-",
            (t.c_lflag & ICANON) ? "" : "-",
            (t.c_lflag & ECHO) ? "" : "-"
        );
        (void)fflush(stdout);
        return 0;
    }
    if (strcmp(argv[1], "-g") == 0) {
        (void)printf(
            "%lx:%lx:%lx:%lx\n",
            (unsigned long)t.c_iflag,
            (unsigned long)t.c_oflag,
            (unsigned long)t.c_cflag,
            (unsigned long)t.c_lflag
        );
        (void)fflush(stdout);
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        const char *op = argv[i];
        if (strcmp(op, "echo") == 0) t.c_lflag |= (tcflag_t)ECHO;
        else if (strcmp(op, "-echo") == 0) t.c_lflag &= ~(tcflag_t)ECHO;
        else if (strcmp(op, "icanon") == 0) t.c_lflag |= (tcflag_t)ICANON;
        else if (strcmp(op, "-icanon") == 0) t.c_lflag &= ~(tcflag_t)ICANON;
        else if (strcmp(op, "isig") == 0) t.c_lflag |= (tcflag_t)ISIG;
        else if (strcmp(op, "-isig") == 0) t.c_lflag &= ~(tcflag_t)ISIG;
        else if (strcmp(op, "icrnl") == 0) t.c_iflag |= (tcflag_t)ICRNL;
        else if (strcmp(op, "-icrnl") == 0) t.c_iflag &= ~(tcflag_t)ICRNL;
        else if (strcmp(op, "onlcr") == 0) t.c_oflag |= (tcflag_t)ONLCR;
        else if (strcmp(op, "-onlcr") == 0) t.c_oflag &= ~(tcflag_t)ONLCR;
        else if (strcmp(op, "raw") == 0) {
            t.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
            t.c_oflag &= ~(tcflag_t)OPOST;
            t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
        } else if (strcmp(op, "sane") == 0) {
            t.c_iflag |= (tcflag_t)ICRNL;
            t.c_oflag |= (tcflag_t)(OPOST | ONLCR);
            t.c_lflag |= (tcflag_t)(ICANON | ECHO | ISIG);
        } else {
            return 1;
        }
    }
    return tcsetattr(STDIN_FILENO, TCSANOW, &t) == 0 ? 0 : 1;
}

/* ==================== nohup / nice / renice / timeout / kill ==================== */

static int sys_parse_sig(const char *s)
{
    static const struct { const char *name; int num; } sigs[] = {
        {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT}, {"ILL", SIGILL},
        {"ABRT", SIGABRT}, {"FPE", SIGFPE}, {"KILL", SIGKILL}, {"SEGV", SIGSEGV},
        {"PIPE", SIGPIPE}, {"ALRM", SIGALRM}, {"TERM", SIGTERM},
        {"USR1", SIGUSR1}, {"USR2", SIGUSR2}, {"CHLD", SIGCHLD},
        {"CONT", SIGCONT}, {"STOP", SIGSTOP}, {"TSTP", SIGTSTP},
    };
    long n = 0;

    if (bu_parse_long(s, &n) && n >= 0 && n < 64) return (int)n;
    if (strncmp(s, "SIG", 3) == 0) s += 3;
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); ++i) {
        if (strcmp(s, sigs[i].name) == 0) return sigs[i].num;
    }
    return -1;
}

int bu_cmd_kill(int argc, char **argv)
{
    int sig = SIGTERM;
    int i = 1;

    if (argc < 2) return 1;
    if (strcmp(argv[i], "-l") == 0) {
        static const char *const names[] = {
            "HUP", "INT", "QUIT", "ILL", "ABRT", "FPE", "KILL", "SEGV",
            "PIPE", "ALRM", "TERM", "USR1", "USR2", "CHLD", "CONT", "STOP", "TSTP"
        };
        if (i + 1 < argc) {
            long code = 0;
            if (!bu_parse_long(argv[i + 1], &code)) return 1;
            int s = (int)(code > 128 ? code - 128 : code);
            const char *nm = "TERM";
            if (s == SIGHUP) nm = "HUP";
            else if (s == SIGINT) nm = "INT";
            else if (s == SIGQUIT) nm = "QUIT";
            else if (s == SIGKILL) nm = "KILL";
            else if (s == SIGUSR1) nm = "USR1";
            else if (s == SIGUSR2) nm = "USR2";
            else if (s == SIGALRM) nm = "ALRM";
            else if (s == SIGPIPE) nm = "PIPE";
            (void)puts(nm);
        } else {
            for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k) {
                (void)printf("%s%s", k > 0 ? " " : "", names[k]);
            }
            (void)putchar('\n');
        }
        (void)fflush(stdout);
        return 0;
    }
    if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
        sig = sys_parse_sig(argv[i + 1]);
        if (sig < 0) return 1;
        i += 2;
    } else if (argv[i][0] == '-' && argv[i][1] != '\0' && strcmp(argv[i], "--") != 0) {
        sig = sys_parse_sig(argv[i] + 1);
        if (sig < 0) return 1;
        ++i;
    }
    if (i < argc && strcmp(argv[i], "--") == 0) ++i;
    if (i >= argc) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        long pid = 0;
        if (!bu_parse_long(argv[i], &pid) || kill((pid_t)pid, sig) != 0) {
            rc = 1;
        }
    }
    return rc;
}

int bu_cmd_nohup(int argc, char **argv)
{
    int i = 1;
    if (i < argc && strcmp(argv[i], "--") == 0) ++i;
    if (i >= argc) return 125;
    (void)signal(SIGHUP, SIG_IGN);
    if (isatty(STDOUT_FILENO)) {
        int fd = open("nohup.out", O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) {
            (void)dup2(fd, STDOUT_FILENO);
            if (isatty(STDERR_FILENO)) (void)dup2(fd, STDERR_FILENO);
            (void)close(fd);
        }
    }
    (void)execvp(argv[i], argv + i);
    return errno == ENOENT ? 127 : 126;
}

int bu_cmd_nice(int argc, char **argv)
{
    int i = 1;
    long inc = 10;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            if (!bu_parse_long(argv[++i], &inc)) return 125;
            ++i;
        } else return 125;
    }
    (void)inc;
    if (i >= argc) return 125;
    (void)execvp(argv[i], argv + i);
    return errno == ENOENT ? 127 : 126;
}

int bu_cmd_renice(int argc, char **argv)
{
    int i = 1;
    long inc = 0;

    if (i + 1 < argc && strcmp(argv[i], "-n") == 0) {
        if (!bu_parse_long(argv[i + 1], &inc)) return 1;
        i += 2;
    }
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "-g") == 0 || strcmp(argv[i], "-u") == 0) {
            ++i;
        } else break;
    }
    (void)inc;
    if (i >= argc) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        long pid = 0;
        if (!bu_parse_long(argv[i], &pid) || pid <= 0 || kill((pid_t)pid, 0) != 0) rc = 1;
    }
    return rc;
}

static bool parse_duration_ms(const char *s, uint64_t *ms_out)
{
    char *end = NULL;
    double v = strtod(s, &end);
    double mul = 1000.0;

    if (end == s || v < 0.0) return false;
    if (*end == 's' && end[1] == '\0') mul = 1000.0;
    else if (*end == 'm' && end[1] == '\0') mul = 60000.0;
    else if (*end == 'h' && end[1] == '\0') mul = 3600000.0;
    else if (*end == 'd' && end[1] == '\0') mul = 86400000.0;
    else if (*end != '\0') return false;
    *ms_out = (uint64_t)(v * mul);
    return true;
}

int bu_cmd_timeout(int argc, char **argv)
{
    int sig = SIGTERM;
    uint64_t kill_after_ms = 0;
    bool has_kill_after = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sig = sys_parse_sig(argv[++i]);
            if (sig < 0) return 125;
            ++i;
        } else if (strcmp(argv[i], "-k") == 0 && i + 1 < argc) {
            if (!parse_duration_ms(argv[++i], &kill_after_ms)) return 125;
            has_kill_after = true;
            ++i;
        } else if (strcmp(argv[i], "--foreground") == 0 || strcmp(argv[i], "--preserve-status") == 0) {
            ++i;
        } else return 125;
    }
    if (argc - i < 2) return 125;
    uint64_t dur_ms = 0;
    if (!parse_duration_ms(argv[i++], &dur_ms)) return 125;

    pid_t pid = fork();
    if (pid < 0) return 125;
    if (pid == 0) {
        (void)execvp(argv[i], argv + i);
        _exit(errno == ENOENT ? 127 : 126);
    }
    struct timespec start;
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    bool timed_out = false;
    bool sent_kill = false;
    int status = 0;

    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) break;
        struct timespec now;
        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t elapsed_ms = (uint64_t)(now.tv_sec - start.tv_sec) * 1000ULL
            + (uint64_t)((now.tv_nsec - start.tv_nsec) / 1000000L);
        if (!timed_out && elapsed_ms >= dur_ms) {
            timed_out = true;
            (void)kill(pid, sig);
        } else if (timed_out && has_kill_after && !sent_kill && elapsed_ms >= dur_ms + kill_after_ms) {
            sent_kill = true;
            (void)kill(pid, SIGKILL);
        }
        struct timespec sl = {.tv_sec = 0, .tv_nsec = 10000000L};
        (void)nanosleep(&sl, NULL);
    }
    if (timed_out) return 124;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

/* ==================== df / du ==================== */

int bu_cmd_df(int argc, char **argv)
{
    bool kb = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'k') kb = true;
            else if (*p == 'P') { /* POSIX format */ }
            else return 1;
        }
        ++i;
    }
    (void)printf("Filesystem %s Used Available Capacity Mounted on\n", kb ? "1024-blocks" : "512-blocks");
    char *def_p[1] = {"/"};
    int np = argc - i;
    char **paths = np > 0 ? argv + i : def_p;
    if (np == 0) np = 1;
    int rc = 0;
    for (int k = 0; k < np; ++k) {
        struct stat st;
        if (stat(paths[k], &st) != 0) { rc = 1; continue; }
        unsigned long total = kb ? 1024UL : 2048UL;
        unsigned long used = (unsigned long)(st.st_blocks > 0 ? (kb ? (st.st_blocks + 1) / 2 : st.st_blocks) : 1);
        if (used > total) total = used;
        unsigned long avail = total - used;
        unsigned long pct = total > 0 ? (used * 100UL) / total : 0UL;
        (void)printf("rootfs %lu %lu %lu %lu%% %s\n", total, used, avail, pct, paths[k]);
    }
    (void)fflush(stdout);
    return rc;
}

static unsigned long du_walk(const char *path, bool all, bool summary, bool kb, int depth)
{
    struct stat st;
    if (lstat(path, &st) != 0) return 0UL;
    unsigned long blocks = (unsigned long)(st.st_blocks > 0 ? st.st_blocks : ((st.st_size + 511) / 512));
    if (blocks == 0 && st.st_size > 0) blocks = 1UL;

    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(path);
        if (dir != NULL) {
            struct dirent *de;
            while ((de = readdir(dir)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                size_t len = strlen(path) + 1U + strlen(de->d_name) + 1U;
                char *sub = (char *)malloc(len);
                if (sub == NULL) break;
                (void)snprintf(sub, len, "%s/%s", path, de->d_name);
                blocks += du_walk(sub, all, summary, kb, depth + 1);
                free(sub);
            }
            (void)closedir(dir);
        }
        if (!summary || depth == 0) {
            (void)printf("%lu\t%s\n", kb ? (blocks + 1UL) / 2UL : blocks, path);
        }
    } else if ((all && !summary) || depth == 0) {
        (void)printf("%lu\t%s\n", kb ? (blocks + 1UL) / 2UL : blocks, path);
    }
    return blocks;
}

int bu_cmd_du(int argc, char **argv)
{
    bool all = false, summary = false, kb = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'a') all = true;
            else if (*p == 's') summary = true;
            else if (*p == 'k') kb = true;
            else if (*p == 'x' || *p == 'H' || *p == 'L') { /* accepted */ }
            else return 1;
        }
        ++i;
    }
    char *def_p[1] = {"."};
    int np = argc - i;
    char **paths = np > 0 ? argv + i : def_p;
    if (np == 0) np = 1;
    int rc = 0;
    for (int k = 0; k < np; ++k) {
        struct stat st;
        if (lstat(paths[k], &st) != 0) { rc = 1; continue; }
        (void)du_walk(paths[k], all, summary, kb, 0);
    }
    (void)fflush(stdout);
    return rc;
}

/* ==================== getconf ==================== */

int bu_cmd_getconf(int argc, char **argv)
{
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-v") == 0) i += 2;
    if (i >= argc) return 1;
    const char *name = argv[i];
    const char *path = (i + 1 < argc) ? argv[i + 1] : NULL;

    if (strcmp(name, "PATH") == 0) {
        (void)puts("/bin:/usr/bin");
        (void)fflush(stdout);
        return 0;
    }
    static const struct { const char *name; int id; } sc_tab[] = {
        {"_POSIX_VERSION", _SC_VERSION},
        {"POSIX_VERSION", _SC_VERSION},
        {"PAGESIZE", _SC_PAGESIZE},
        {"PAGE_SIZE", _SC_PAGESIZE},
        {"CLK_TCK", _SC_CLK_TCK},
        {"OPEN_MAX", _SC_OPEN_MAX},
        {"ARG_MAX", _SC_ARG_MAX},
        {"CHILD_MAX", _SC_CHILD_MAX},
        {"LINE_MAX", _SC_LINE_MAX},
        {"NGROUPS_MAX", _SC_NGROUPS_MAX},
        {"_POSIX_THREADS", _SC_THREADS},
        {"_POSIX_TIMERS", _SC_TIMERS},
        {"_POSIX_ASYNCHRONOUS_IO", _SC_ASYNCHRONOUS_IO},
        {"_POSIX_THREAD_SAFE_FUNCTIONS", _SC_THREAD_SAFE_FUNCTIONS},
        {"_POSIX_MESSAGE_PASSING", _SC_MESSAGE_PASSING},
        {"_POSIX_REALTIME_SIGNALS", _SC_REALTIME_SIGNALS},
        {"_POSIX_SEMAPHORES", _SC_SEMAPHORES},
        {"_POSIX_SHELL", _SC_SHELL},
        {"POSIX2_VERSION", _SC_2_VERSION},
    };
    if (path != NULL) {
        static const struct { const char *name; int id; } pc_tab[] = {
            {"LINK_MAX", _PC_LINK_MAX}, {"MAX_CANON", _PC_MAX_CANON},
            {"MAX_INPUT", _PC_MAX_INPUT}, {"NAME_MAX", _PC_NAME_MAX},
            {"PATH_MAX", _PC_PATH_MAX}, {"PIPE_BUF", _PC_PIPE_BUF},
            {"_POSIX_CHOWN_RESTRICTED", _PC_CHOWN_RESTRICTED},
            {"_POSIX_NO_TRUNC", _PC_NO_TRUNC},
        };
        for (size_t k = 0; k < sizeof(pc_tab) / sizeof(pc_tab[0]); ++k) {
            if (strcmp(name, pc_tab[k].name) == 0) {
                long v = pathconf(path, pc_tab[k].id);
                if (v < 0) (void)puts("undefined");
                else (void)printf("%ld\n", v);
                (void)fflush(stdout);
                return 0;
            }
        }
        return 1;
    }
    for (size_t k = 0; k < sizeof(sc_tab) / sizeof(sc_tab[0]); ++k) {
        if (strcmp(name, sc_tab[k].name) == 0) {
            long v = sysconf(sc_tab[k].id);
            if (v < 0) (void)puts("undefined");
            else (void)printf("%ld\n", v);
            (void)fflush(stdout);
            return 0;
        }
    }
    (void)fprintf(stderr, "getconf: unknown variable %s\n", name);
    return 1;
}

/* ==================== realpath / readlink ==================== */

static bool sys_canonicalize(const char *input, bool require_all, char *out, size_t cap, int depth)
{
    if (depth > 16 || input == NULL || input[0] == '\0') return false;
    char *work = (char *)malloc(cap);
    if (work == NULL) return false;
    if (input[0] == '/') {
        if (strlen(input) + 1U > cap) { free(work); return false; }
        strcpy(work, input);
    } else {
        if (getcwd(work, cap) == NULL) { free(work); return false; }
        size_t cl = strlen(work);
        size_t il = strlen(input);
        if (cl + 1U + il + 1U > cap) { free(work); return false; }
        if (cl == 0 || work[cl - 1U] != '/') work[cl++] = '/';
        memcpy(work + cl, input, il + 1U);
    }
    char *res = (char *)malloc(cap);
    if (res == NULL) { free(work); return false; }
    res[0] = '/';
    res[1] = '\0';
    size_t rlen = 1U;

    const char *p = work;
    bool ok = true;
    while (*p != '\0') {
        while (*p == '/') ++p;
        if (*p == '\0') break;
        const char *seg = p;
        while (*p != '\0' && *p != '/') ++p;
        size_t slen = (size_t)(p - seg);
        bool is_last = (*p == '\0');

        if (slen == 1U && seg[0] == '.') continue;
        if (slen == 2U && seg[0] == '.' && seg[1] == '.') {
            if (rlen > 1U) {
                while (rlen > 1U && res[rlen - 1U] != '/') --rlen;
                if (rlen > 1U) --rlen;
                res[rlen] = '\0';
            }
            continue;
        }
        size_t prev_rlen = rlen;
        if (rlen > 1U) {
            if (rlen + 1U >= cap) { ok = false; break; }
            res[rlen++] = '/';
        }
        if (rlen + slen >= cap) { ok = false; break; }
        memcpy(res + rlen, seg, slen);
        rlen += slen;
        res[rlen] = '\0';

        struct stat st;
        if (lstat(res, &st) != 0) {
            if (require_all || !is_last) { ok = false; break; }
            continue;
        }
        if (S_ISLNK(st.st_mode)) {
            char *lbuf = (char *)malloc(cap);
            if (lbuf == NULL) { ok = false; break; }
            ssize_t ln = readlink(res, lbuf, cap - 1U);
            if (ln < 0) { free(lbuf); ok = false; break; }
            lbuf[ln] = '\0';
            char *comb = (char *)malloc(cap);
            if (comb == NULL) { free(lbuf); ok = false; break; }
            if (lbuf[0] == '/') {
                (void)snprintf(comb, cap, "%s%s", lbuf, p);
            } else {
                res[prev_rlen] = '\0';
                (void)snprintf(comb, cap, "%s/%s%s", prev_rlen > 1U ? res : "", lbuf, p);
            }
            free(lbuf);
            ok = sys_canonicalize(comb, require_all, out, cap, depth + 1);
            free(comb);
            free(res);
            free(work);
            return ok;
        }
    }
    if (ok) strcpy(out, res);
    free(res);
    free(work);
    return ok;
}

int bu_cmd_realpath(int argc, char **argv)
{
    bool require_all = true;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-e") == 0) { require_all = true; ++i; }
        else if (strcmp(argv[i], "-E") == 0) { require_all = false; ++i; }
        else return 1;
    }
    if (i >= argc) return 1;
    char *out = (char *)malloc(PATH_MAX);
    if (out == NULL) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        if (!sys_canonicalize(argv[i], require_all, out, PATH_MAX, 0)) {
            rc = 1;
        } else {
            (void)puts(out);
        }
    }
    free(out);
    (void)fflush(stdout);
    return rc;
}

int bu_cmd_readlink(int argc, char **argv)
{
    bool no_nl = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-n") == 0) { no_nl = true; ++i; }
        else return 1;
    }
    if (i >= argc) return 1;
    char *buf = (char *)malloc(PATH_MAX);
    if (buf == NULL) return 1;
    ssize_t n = readlink(argv[i], buf, PATH_MAX - 1U);
    if (n < 0) { free(buf); return 1; }
    buf[n] = '\0';
    (void)fputs(buf, stdout);
    if (!no_nl) (void)putchar('\n');
    (void)fflush(stdout);
    free(buf);
    return 0;
}

/* ==================== file ==================== */

int bu_cmd_file(int argc, char **argv)
{
    bool no_deref = false, brief = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-h") == 0) { no_deref = true; ++i; }
        else if (strcmp(argv[i], "-b") == 0) { brief = true; ++i; }
        else if (strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "-d") == 0) { ++i; }
        else return 1;
    }
    if (i >= argc) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        struct stat st;
        const char *desc = "data";
        if ((no_deref ? lstat(argv[i], &st) : stat(argv[i], &st)) != 0) {
            if (!brief) (void)printf("%s: cannot open\n", argv[i]);
            rc = 1;
            continue;
        }
        if (S_ISDIR(st.st_mode)) desc = "directory";
        else if (S_ISLNK(st.st_mode)) desc = "symbolic link";
        else if (S_ISFIFO(st.st_mode)) desc = "fifo (named pipe)";
        else if (S_ISCHR(st.st_mode)) desc = "character special";
        else if (S_ISBLK(st.st_mode)) desc = "block special";
        else if (S_ISSOCK(st.st_mode)) desc = "socket";
        else if (st.st_size == 0) desc = "empty";
        else {
            FILE *fp = fopen(argv[i], "rb");
            if (fp != NULL) {
                uint8_t hdr[64];
                size_t n = fread(hdr, 1U, sizeof(hdr), fp);
                (void)fclose(fp);
                if (n >= 4 && hdr[0] == 0x7FU && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F') {
                    desc = "ELF executable";
                } else if (n >= 2 && hdr[0] == '#' && hdr[1] == '!') {
                    desc = "commands text";
                } else {
                    bool is_bin = false, has_high = false;
                    for (size_t k = 0; k < n; ++k) {
                        if (hdr[k] == 0 || (hdr[k] < 0x20U && hdr[k] != '\t' && hdr[k] != '\n' && hdr[k] != '\r' && hdr[k] != '\f')) {
                            is_bin = true;
                            break;
                        }
                        if (hdr[k] >= 0x80U) has_high = true;
                    }
                    if (!is_bin) desc = has_high ? "UTF-8 Unicode text" : "ASCII text";
                }
            }
        }
        if (brief) (void)puts(desc);
        else (void)printf("%s: %s\n", argv[i], desc);
    }
    (void)fflush(stdout);
    return rc;
}

/* ==================== locale / localedef ==================== */

int bu_cmd_locale(int argc, char **argv)
{
    int i = 1;
    (void)setlocale(LC_ALL, "");

    if (i < argc && strcmp(argv[i], "-a") == 0) {
        (void)puts("C");
        (void)puts("POSIX");
        (void)puts("C.UTF-8");
        (void)fflush(stdout);
        return 0;
    }
    if (i < argc && strcmp(argv[i], "-m") == 0) {
        (void)puts("UTF-8");
        (void)puts("ISO-8859-1");
        (void)puts("US-ASCII");
        (void)fflush(stdout);
        return 0;
    }
    if (i < argc && (strcmp(argv[i], "-k") == 0 || strcmp(argv[i], "-c") == 0)) {
        bool show_k = (strcmp(argv[i], "-k") == 0);
        ++i;
        for (; i < argc; ++i) {
            if (strcmp(argv[i], "charmap") == 0 || strcmp(argv[i], "CODESET") == 0) {
                const char *cs = nl_langinfo(CODESET);
                if (show_k) (void)printf("%s=\"%s\"\n", argv[i], cs != NULL ? cs : "ASCII");
                else (void)puts(cs != NULL ? cs : "ASCII");
            } else if (strcmp(argv[i], "decimal_point") == 0) {
                const char *dp = nl_langinfo(RADIXCHAR);
                if (show_k) (void)printf("decimal_point=\"%s\"\n", dp != NULL ? dp : ".");
                else (void)puts(dp != NULL ? dp : ".");
            }
        }
        (void)fflush(stdout);
        return 0;
    }
    const char *lang = getenv("LANG");
    const char *lcall = getenv("LC_ALL");
    const char *eff = lcall != NULL && lcall[0] != '\0' ? lcall : (lang != NULL && lang[0] != '\0' ? lang : "POSIX");
    (void)printf("LANG=%s\n", lang != NULL ? lang : "");
    (void)printf("LC_CTYPE=\"%s\"\n", eff);
    (void)printf("LC_NUMERIC=\"%s\"\n", eff);
    (void)printf("LC_TIME=\"%s\"\n", eff);
    (void)printf("LC_COLLATE=\"%s\"\n", eff);
    (void)printf("LC_MONETARY=\"%s\"\n", eff);
    (void)printf("LC_MESSAGES=\"%s\"\n", eff);
    (void)printf("LC_ALL=%s\n", lcall != NULL ? lcall : "");
    (void)fflush(stdout);
    return 0;
}

int bu_cmd_localedef(int argc, char **argv)
{
    const char *charmap = "UTF-8";
    const char *src = NULL;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-c") == 0) { ++i; }
        else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) { charmap = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) { src = argv[++i]; ++i; }
        else return 2;
    }
    if (i >= argc) return 2;
    if (src != NULL) {
        FILE *fp = fopen(src, "r");
        if (fp == NULL) return 2;
        (void)fclose(fp);
    }
    if (
        strcmp(charmap, "UTF-8") != 0 && strcmp(charmap, "UTF8") != 0
        && strcmp(charmap, "ASCII") != 0 && strcmp(charmap, "US-ASCII") != 0
        && strcmp(charmap, "POSIX") != 0 && strcmp(charmap, "ISO-8859-1") != 0
    ) {
        (void)fprintf(stderr, "localedef: unsupported charmap %s\n", charmap);
        return 4;
    }
    const char *name = argv[i];
    if (strchr(name, '/') != NULL) {
        FILE *out = fopen(name, "w");
        if (out == NULL) return 4;
        (void)fprintf(out, "LOCALE=%s\nCHARMAP=%s\n", name, charmap);
        (void)fclose(out);
    }
    return 0;
}

/* ==================== logname / logger / mkfifo / pathchk ==================== */

int bu_cmd_logname(int argc, char **argv)
{
    (void)argc; (void)argv;
    const char *nm = getlogin();
    if (nm == NULL || nm[0] == '\0') {
        struct passwd *pw = getpwuid(getuid());
        nm = pw != NULL ? pw->pw_name : "root";
    }
    (void)puts(nm);
    (void)fflush(stdout);
    return 0;
}

int bu_cmd_logger(int argc, char **argv)
{
    const char *log_path = getenv("MICROS_LOG_FILE");
    FILE *fp = fopen(log_path != NULL && log_path[0] != '\0' ? log_path : "/tmp/syslog", "a");
    if (fp == NULL) return 0; /* POSIX allows implementation-defined log sink */
    int i = 1;
    if (i < argc && strcmp(argv[i], "--") == 0) ++i;
    if (i < argc) {
        for (int k = i; k < argc; ++k) {
            (void)fprintf(fp, "%s%s", k > i ? " " : "", argv[k]);
        }
        (void)fputc('\n', fp);
    } else {
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        while (bu_read_line(stdin, &lbuf, &lcap, &llen) > 0) {
            (void)fwrite(lbuf, 1U, llen, fp);
        }
        free(lbuf);
    }
    (void)fclose(fp);
    return 0;
}

int bu_cmd_mkfifo(int argc, char **argv)
{
    mode_t mode = 0666;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            char *end = NULL;
            unsigned long m = strtoul(argv[++i], &end, 8);
            if (end == argv[i] || *end != '\0' || m > 07777UL) return 1;
            mode = (mode_t)m;
            ++i;
        } else return 1;
    }
    if (i >= argc) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        if (mkfifo(argv[i], mode) != 0) {
            (void)fprintf(stderr, "mkfifo: cannot create %s\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}

static bool pathchk_portable_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
        || c == '.' || c == '_' || c == '-';
}

int bu_cmd_pathchk(int argc, char **argv)
{
    bool posix_port = false, no_leading_dash = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'p') posix_port = true;
            else if (*p == 'P') no_leading_dash = true;
            else return 1;
        }
        ++i;
    }
    if (i >= argc) return 1;
    size_t max_path = posix_port ? 256U : (size_t)PATH_MAX;
    size_t max_name = posix_port ? 14U : (size_t)NAME_MAX;
    int rc = 0;

    for (; i < argc; ++i) {
        const char *s = argv[i];
        size_t len = strlen(s);
        if (len == 0) {
            if (no_leading_dash || posix_port) { (void)fprintf(stderr, "pathchk: empty pathname\n"); rc = 1; }
            continue;
        }
        if (len >= max_path) {
            (void)fprintf(stderr, "pathchk: pathname too long: %s\n", s);
            rc = 1;
            continue;
        }
        const char *p = s;
        while (*p != '\0') {
            while (*p == '/') ++p;
            if (*p == '\0') break;
            const char *comp = p;
            while (*p != '\0' && *p != '/') ++p;
            size_t clen = (size_t)(p - comp);
            if (clen > max_name) {
                (void)fprintf(stderr, "pathchk: component too long in %s\n", s);
                rc = 1;
                break;
            }
            if (no_leading_dash && comp[0] == '-') {
                (void)fprintf(stderr, "pathchk: leading '-' in %s\n", s);
                rc = 1;
                break;
            }
            if (posix_port) {
                bool bad = false;
                for (size_t k = 0; k < clen; ++k) {
                    if (!pathchk_portable_char(comp[k])) { bad = true; break; }
                }
                if (bad) {
                    (void)fprintf(stderr, "pathchk: non-portable char in %s\n", s);
                    rc = 1;
                    break;
                }
            }
        }
    }
    return rc;
}

/* ==================== tabs / tput / time / who / newgrp ==================== */

int bu_cmd_tabs(int argc, char **argv)
{
    long n = 8;
    if (argc > 1 && argv[1][0] == '-' && isdigit((unsigned char)argv[1][1])) {
        if (!bu_parse_long(argv[1] + 1, &n) || n < 0 || n > 40) return 1;
    }
    (void)fputs("\r\033[3g", stdout);
    if (n > 0) {
        for (long col = n; col <= 80; col += n) {
            for (long s = 0; s < n; ++s) (void)putchar(' ');
            (void)fputs("\033H", stdout);
        }
    }
    (void)putchar('\r');
    (void)fflush(stdout);
    return 0;
}

int bu_cmd_tput(int argc, char **argv)
{
    if (argc < 2) return 2;
    const char *cap = argv[1];
    if (strcmp(cap, "clear") == 0) (void)fputs("\033[2J\033[H", stdout);
    else if (strcmp(cap, "init") == 0 || strcmp(cap, "reset") == 0) (void)fputs("\033c", stdout);
    else if (strcmp(cap, "bold") == 0) (void)fputs("\033[1m", stdout);
    else if (strcmp(cap, "sgr0") == 0) (void)fputs("\033[0m", stdout);
    else if (strcmp(cap, "cols") == 0) (void)puts("80");
    else if (strcmp(cap, "lines") == 0) (void)puts("24");
    else return 4;
    (void)fflush(stdout);
    return 0;
}

int bu_cmd_time(int argc, char **argv)
{
    int i = 1;
    if (i < argc && strcmp(argv[i], "-p") == 0) ++i;
    if (i >= argc) return 0;

    struct timespec t0, t1;
    struct tms tm0, tm1;
    (void)clock_gettime(CLOCK_MONOTONIC, &t0);
    (void)times(&tm0);

    pid_t pid = fork();
    if (pid < 0) return 126;
    if (pid == 0) {
        (void)execvp(argv[i], argv + i);
        _exit(errno == ENOENT ? 127 : 126);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    (void)clock_gettime(CLOCK_MONOTONIC, &t1);
    (void)times(&tm1);

    long clk = sysconf(_SC_CLK_TCK);
    if (clk <= 0) clk = 100;
    double real_s = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    double user_s = (double)(tm1.tms_cutime - tm0.tms_cutime) / (double)clk;
    double sys_s = (double)(tm1.tms_cstime - tm0.tms_cstime) / (double)clk;
    (void)fprintf(stderr, "real %.2f\nuser %.2f\nsys %.2f\n", real_s, user_s, sys_s);

    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

int bu_cmd_who(int argc, char **argv)
{
    bool quick = false, hdr = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-q") == 0) quick = true;
        else if (strcmp(argv[i], "-H") == 0) hdr = true;
    }
    const char *usr = getlogin();
    if (usr == NULL || usr[0] == '\0') usr = "root";
    if (quick) {
        (void)printf("%s\n# users=1\n", usr);
    } else {
        const char *tty = isatty(STDIN_FILENO) ? ttyname(STDIN_FILENO) : "console";
        if (hdr) (void)puts("NAME     LINE     TIME");
        (void)printf("%-8s %-8s 1970-01-01 00:00\n", usr, tty != NULL ? tty : "console");
    }
    (void)fflush(stdout);
    return 0;
}

int bu_cmd_newgrp(int argc, char **argv)
{
    int i = 1;
    if (i < argc && strcmp(argv[i], "-l") == 0) ++i;
    if (i < argc) {
        gid_t gid = 0;
        if (!sys_parse_gid(argv[i], &gid)) return 1;
        if (setgid(gid) != 0) return 1;
    }
    const char *sh = getenv("SHELL");
    if (sh == NULL || sh[0] == '\0') sh = "/bin/sh";
    char *sh_argv[2] = {(char *)sh, NULL};
    (void)execv(sh, sh_argv);
    return 127;
}

/* ==================== lp / mailx ==================== */

int bu_cmd_lp(int argc, char **argv)
{
    const char *dest = getenv("LPDEST");
    long copies = 1;
    const char *title = NULL;
    int i = 1;

    if (dest == NULL || dest[0] == '\0') dest = "default";
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-c") == 0) { ++i; }
        else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) { dest = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) { title = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            if (!bu_parse_long(argv[++i], &copies) || copies < 1) return 1;
            ++i;
        } else return 1;
    }
    const char *spool = getenv("MICROS_LP_SPOOL");
    FILE *out = fopen(spool != NULL && spool[0] != '\0' ? spool : "/tmp/lp_spool", "a");
    if (out == NULL) return 1;
    if (title != NULL) (void)fprintf(out, "=== %s ===\n", title);
    char *def_f[1] = {"-"};
    int nf = argc - i;
    char **files = nf > 0 ? argv + i : def_f;
    if (nf == 0) nf = 1;

    for (long c = 0; c < copies; ++c) {
        for (int f = 0; f < nf; ++f) {
            bool nc = strcmp(files[f], "-") != 0;
            FILE *in = nc ? fopen(files[f], "rb") : stdin;
            if (in == NULL) { (void)fclose(out); return 1; }
            int ch;
            while ((ch = fgetc(in)) != EOF) (void)fputc(ch, out);
            if (nc) (void)fclose(in);
        }
    }
    (void)fclose(out);
    static unsigned int job_seq = 0;
    (void)printf("request id is %s-%u (%d file(s))\n", dest, ++job_seq, nf);
    (void)fflush(stdout);
    return 0;
}

int bu_cmd_mailx(int argc, char **argv)
{
    const char *subject = "(no subject)";
    const char *mbox_path = getenv("MAIL");
    bool headers_only = false;
    bool read_mode = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) { subject = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) { mbox_path = argv[++i]; read_mode = true; ++i; }
        else if (strcmp(argv[i], "-H") == 0) { headers_only = true; read_mode = true; ++i; }
        else if (strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "-e") == 0 || strcmp(argv[i], "-i") == 0) { ++i; }
        else return 1;
    }
    if (i < argc && !read_mode) {
        /* Send mode: read message body from stdin and append to each recipient mbox */
        char *body = NULL;
        size_t bcap = 256U, blen = 0;
        body = (char *)malloc(bcap);
        if (body == NULL) return 1;
        int ch;
        while ((ch = fgetc(stdin)) != EOF) {
            if (blen + 2U > bcap) {
                bcap *= 2U;
                char *nb = (char *)realloc(body, bcap);
                if (nb == NULL) { free(body); return 1; }
                body = nb;
            }
            body[blen++] = (char)ch;
        }
        body[blen] = '\0';
        const char *sender = getlogin();
        if (sender == NULL || sender[0] == '\0') sender = "root";
        int rc = 0;
        for (int r = i; r < argc; ++r) {
            char mpath[128];
            const char *dest = mbox_path;
            if (dest == NULL || dest[0] == '\0') {
                (void)snprintf(mpath, sizeof(mpath), "/tmp/mail_%s", argv[r]);
                dest = mpath;
            }
            FILE *fp = fopen(dest, "a");
            if (fp == NULL) { rc = 1; continue; }
            (void)fprintf(fp, "From %s\nTo: %s\nSubject: %s\n\n%s%s",
                sender, argv[r], subject, body, (blen > 0 && body[blen - 1U] == '\n') ? "" : "\n");
            if (fclose(fp) != 0) rc = 1;
        }
        free(body);
        return rc;
    }
    /* Read / header summary mode */
    if (mbox_path == NULL || mbox_path[0] == '\0') mbox_path = "/tmp/mail_root";
    FILE *fp = fopen(mbox_path, "r");
    if (fp == NULL) {
        (void)puts("No mail.");
        (void)fflush(stdout);
        return 1;
    }
    char *lbuf = NULL;
    size_t lcap = 0, llen = 0;
    unsigned int msg_no = 0;
    char cur_from[64] = "";
    char cur_subj[128] = "";
    bool in_msg = false;

    while (bu_read_line(fp, &lbuf, &lcap, &llen) > 0) {
        if (llen > 0 && lbuf[llen - 1U] == '\n') lbuf[--llen] = '\0';
        if (strncmp(lbuf, "From ", 5) == 0) {
            if (in_msg && headers_only) {
                (void)printf("%3u %-12s %s\n", msg_no, cur_from, cur_subj);
            }
            ++msg_no;
            in_msg = true;
            (void)snprintf(cur_from, sizeof(cur_from), "%s", lbuf + 5);
            cur_subj[0] = '\0';
        } else if (in_msg && strncmp(lbuf, "Subject: ", 9) == 0) {
            (void)snprintf(cur_subj, sizeof(cur_subj), "%s", lbuf + 9);
        }
        if (!headers_only) {
            (void)puts(lbuf);
        }
    }
    if (in_msg && headers_only) {
        (void)printf("%3u %-12s %s\n", msg_no, cur_from, cur_subj);
    }
    free(lbuf);
    (void)fclose(fp);
    (void)fflush(stdout);
    return 0;
}
