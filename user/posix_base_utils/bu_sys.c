#include "user/posix_base_utils/bu_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/times.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <syslog.h>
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

static int chown_tree(
    const char *path,
    uid_t uid,
    gid_t gid,
    bool recursive,
    bool no_deref,
    char sym_mode,
    int depth
)
{
    struct stat st;
    int rc = 0;
    bool follow = (sym_mode == 'L') || (sym_mode == 'H' && depth == 0)
        || (!recursive && !no_deref);

    if ((follow ? stat(path, &st) : lstat(path, &st)) != 0) {
        (void)fprintf(stderr, "chown: cannot stat %s\n", path);
        return 1;
    }
    if (!S_ISLNK(st.st_mode)) {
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
            if (chown_tree(sub, uid, gid, true, no_deref, sym_mode, depth + 1) != 0) rc = 1;
            free(sub);
        }
        (void)closedir(dir);
    }
    return rc;
}

int bu_cmd_chown(int argc, char **argv)
{
    bool recursive = false, no_deref = false;
    char sym_mode = 'P';
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'R') recursive = true;
            else if (*p == 'h') no_deref = true;
            else if (*p == 'H' || *p == 'L' || *p == 'P') sym_mode = *p;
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
        if (chown_tree(argv[i], uid, gid, recursive, no_deref, sym_mode, 0) != 0) rc = 1;
    }
    return rc;
}

int bu_cmd_chgrp(int argc, char **argv)
{
    bool recursive = false, no_deref = false;
    char sym_mode = 'P';
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'R') recursive = true;
            else if (*p == 'h') no_deref = true;
            else if (*p == 'H' || *p == 'L' || *p == 'P') sym_mode = *p;
            else return 1;
        }
        ++i;
    }
    if (argc - i < 2) return 1;
    gid_t gid = (gid_t)-1;
    if (!sys_parse_gid(argv[i++], &gid)) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        if (chown_tree(argv[i], (uid_t)-1, gid, recursive, no_deref, sym_mode, 0) != 0) rc = 1;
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

static unsigned long stty_speed_to_baud(speed_t sp)
{
    static const struct { uint16_t code; uint16_t baud; } tab[] = {
        {B0, 0}, {B50, 50}, {B75, 75}, {B110, 110}, {B134, 134}, {B150, 150},
        {B200, 200}, {B300, 300}, {B600, 600}, {B1200, 1200}, {B1800, 1800},
        {B2400, 2400}, {B4800, 4800}, {B9600, 9600}, {B19200, 19200}, {B38400, 38400},
    };
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); ++i) {
        if ((speed_t)tab[i].code == sp) return (unsigned long)tab[i].baud;
    }
    return 38400UL;
}

static bool stty_parse_g(const char *s, struct termios *t)
{
    unsigned long vals[9];
    const char *p = s;

    for (int k = 0; k < 9; ++k) {
        char *end = NULL;
        if (!isxdigit((unsigned char)*p)) return false;
        vals[k] = strtoul(p, &end, 16);
        if (end == p) return false;
        if (k < 8) {
            if (*end != ':') return false;
            p = end + 1;
        } else {
            if (*end != '\0') return false;
        }
    }
    t->c_iflag = (tcflag_t)vals[0];
    t->c_oflag = (tcflag_t)vals[1];
    t->c_cflag = (tcflag_t)vals[2];
    t->c_lflag = (tcflag_t)vals[3];
    t->c_cc[VINTR] = (cc_t)vals[4];
    t->c_cc[VQUIT] = (cc_t)vals[5];
    t->c_cc[VERASE] = (cc_t)vals[6];
    t->c_cc[VKILL] = (cc_t)vals[7];
    t->c_cc[VEOF] = (cc_t)vals[8];
    return true;
}

int bu_cmd_stty(int argc, char **argv)
{
    struct termios t;

    if (tcgetattr(STDIN_FILENO, &t) != 0) {
        (void)fprintf(stderr, "stty: stdin is not a terminal\n");
        return 1;
    }
    if (argc == 1 || strcmp(argv[1], "-a") == 0) {
        unsigned long baud = stty_speed_to_baud(cfgetospeed(&t));
        (void)printf("speed %lu baud;\n", baud);
        (void)printf(
            "intr = ^%c; quit = ^%c; erase = ^%c; kill = ^%c; eof = ^%c;\n",
            (char)((t.c_cc[VINTR] ^ 0x40U) & 0x7FU),
            (char)((t.c_cc[VQUIT] ^ 0x40U) & 0x7FU),
            (char)((t.c_cc[VERASE] ^ 0x40U) & 0x7FU),
            (char)((t.c_cc[VKILL] ^ 0x40U) & 0x7FU),
            (char)((t.c_cc[VEOF] ^ 0x40U) & 0x7FU)
        );
        (void)printf(
            "%sicrnl %sinlcr %signcr %sixon %sopost %sonlcr %sisig %sicanon %secho %sechoe %sechok %stostop\n",
            (t.c_iflag & ICRNL) ? "" : "-",
            (t.c_iflag & INLCR) ? "" : "-",
            (t.c_iflag & IGNCR) ? "" : "-",
            (t.c_iflag & IXON) ? "" : "-",
            (t.c_oflag & OPOST) ? "" : "-",
            (t.c_oflag & ONLCR) ? "" : "-",
            (t.c_lflag & ISIG) ? "" : "-",
            (t.c_lflag & ICANON) ? "" : "-",
            (t.c_lflag & ECHO) ? "" : "-",
            (t.c_lflag & ECHOE) ? "" : "-",
            (t.c_lflag & ECHOK) ? "" : "-",
            (t.c_lflag & TOSTOP) ? "" : "-"
        );
        (void)fflush(stdout);
        return 0;
    }
    if (strcmp(argv[1], "-g") == 0) {
        (void)printf(
            "%lx:%lx:%lx:%lx:%x:%x:%x:%x:%x\n",
            (unsigned long)t.c_iflag,
            (unsigned long)t.c_oflag,
            (unsigned long)t.c_cflag,
            (unsigned long)t.c_lflag,
            (unsigned int)t.c_cc[VINTR],
            (unsigned int)t.c_cc[VQUIT],
            (unsigned int)t.c_cc[VERASE],
            (unsigned int)t.c_cc[VKILL],
            (unsigned int)t.c_cc[VEOF]
        );
        (void)fflush(stdout);
        return 0;
    }
    if (argc == 2 && strchr(argv[1], ':') != NULL) {
        if (!stty_parse_g(argv[1], &t)) return 1;
        return tcsetattr(STDIN_FILENO, TCSANOW, &t) == 0 ? 0 : 1;
    }
    for (int i = 1; i < argc; ++i) {
        const char *op = argv[i];
        bool neg = (op[0] == '-');
        const char *nm = neg ? op + 1 : op;

        if (!neg && strcmp(op, "raw") == 0) {
            t.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
            t.c_oflag &= ~(tcflag_t)OPOST;
            t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
            continue;
        }
        if (!neg && strcmp(op, "sane") == 0) {
            t.c_iflag |= (tcflag_t)ICRNL;
            t.c_oflag |= (tcflag_t)(OPOST | ONLCR);
            t.c_lflag |= (tcflag_t)(ICANON | ECHO | ECHOE | ECHOK | ISIG);
            continue;
        }
        tcflag_t *fld = NULL;
        tcflag_t bit = 0;
        if (strcmp(nm, "icrnl") == 0) { fld = &t.c_iflag; bit = ICRNL; }
        else if (strcmp(nm, "inlcr") == 0) { fld = &t.c_iflag; bit = INLCR; }
        else if (strcmp(nm, "igncr") == 0) { fld = &t.c_iflag; bit = IGNCR; }
        else if (strcmp(nm, "ixon") == 0) { fld = &t.c_iflag; bit = IXON; }
        else if (strcmp(nm, "ixany") == 0) { fld = &t.c_iflag; bit = IXANY; }
        else if (strcmp(nm, "opost") == 0) { fld = &t.c_oflag; bit = OPOST; }
        else if (strcmp(nm, "onlcr") == 0) { fld = &t.c_oflag; bit = ONLCR; }
        else if (strcmp(nm, "cread") == 0) { fld = &t.c_cflag; bit = CREAD; }
        else if (strcmp(nm, "clocal") == 0) { fld = &t.c_cflag; bit = CLOCAL; }
        else if (strcmp(nm, "isig") == 0) { fld = &t.c_lflag; bit = ISIG; }
        else if (strcmp(nm, "icanon") == 0) { fld = &t.c_lflag; bit = ICANON; }
        else if (strcmp(nm, "echo") == 0) { fld = &t.c_lflag; bit = ECHO; }
        else if (strcmp(nm, "echoe") == 0) { fld = &t.c_lflag; bit = ECHOE; }
        else if (strcmp(nm, "echok") == 0) { fld = &t.c_lflag; bit = ECHOK; }
        else if (strcmp(nm, "echonl") == 0) { fld = &t.c_lflag; bit = ECHONL; }
        else if (strcmp(nm, "noflsh") == 0) { fld = &t.c_lflag; bit = NOFLSH; }
        else if (strcmp(nm, "tostop") == 0) { fld = &t.c_lflag; bit = TOSTOP; }
        else return 1;
        if (neg) *fld &= ~bit;
        else *fld |= bit;
    }
    return tcsetattr(STDIN_FILENO, TCSANOW, &t) == 0 ? 0 : 1;
}

/* ==================== nohup / nice / renice / timeout / kill ==================== */

static const struct { char name[5]; uint8_t num; } sys_sigs[] = {
    {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT}, {"ILL", SIGILL},
    {"ABRT", SIGABRT}, {"FPE", SIGFPE}, {"KILL", SIGKILL}, {"SEGV", SIGSEGV},
    {"PIPE", SIGPIPE}, {"ALRM", SIGALRM}, {"TERM", SIGTERM},
    {"USR1", SIGUSR1}, {"USR2", SIGUSR2}, {"CHLD", SIGCHLD},
    {"CONT", SIGCONT}, {"STOP", SIGSTOP}, {"TSTP", SIGTSTP},
};

static int sys_parse_sig(const char *s)
{
    long n = 0;

    if (bu_parse_long(s, &n) && n >= 0 && n < 64) return (int)n;
    if (strncmp(s, "SIG", 3) == 0) s += 3;
    for (size_t i = 0; i < sizeof(sys_sigs) / sizeof(sys_sigs[0]); ++i) {
        if (strcmp(s, sys_sigs[i].name) == 0) return sys_sigs[i].num;
    }
    return -1;
}

int bu_cmd_kill(int argc, char **argv)
{
    int sig = SIGTERM;
    int i = 1;

    if (argc < 2) return 1;
    if (strcmp(argv[i], "-l") == 0) {
        if (i + 1 < argc) {
            long code = 0;
            if (!bu_parse_long(argv[i + 1], &code) || code < 0) return 1;
            int s = (int)(code > 128 ? code - 128 : code);
            const char *nm = NULL;
            for (size_t k = 0; k < sizeof(sys_sigs) / sizeof(sys_sigs[0]); ++k) {
                if (sys_sigs[k].num == s) { nm = sys_sigs[k].name; break; }
            }
            if (nm == NULL) return 1;
            (void)puts(nm);
        } else {
            for (size_t k = 0; k < sizeof(sys_sigs) / sizeof(sys_sigs[0]); ++k) {
                (void)printf("%s%s", k > 0 ? " " : "", sys_sigs[k].name);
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
        if (fd < 0) {
            const char *home = getenv("HOME");
            if (home != NULL && home[0] != '\0') {
                size_t len = strlen(home) + 12U;
                char *alt = (char *)malloc(len);
                if (alt != NULL) {
                    (void)snprintf(alt, len, "%s/nohup.out", home);
                    fd = open(alt, O_WRONLY | O_CREAT | O_APPEND, 0600);
                    free(alt);
                }
            }
        }
        if (fd < 0) {
            (void)fprintf(stderr, "nohup: cannot open nohup.out\n");
            return 126;
        }
        (void)dup2(fd, STDOUT_FILENO);
        (void)close(fd);
    }
    if (isatty(STDERR_FILENO)) {
        (void)dup2(STDOUT_FILENO, STDERR_FILENO);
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
        if (strcmp(argv[i], "-n") == 0) {
            if (i + 1 >= argc || !bu_parse_long(argv[++i], &inc)) return 125;
            ++i;
        } else if (strncmp(argv[i], "-n", 2U) == 0) {
            if (!bu_parse_long(argv[i] + 2, &inc)) return 125;
            ++i;
        } else return 125;
    }
    if (i >= argc) return 125;
    int adj = inc < INT_MIN ? INT_MIN : (inc > INT_MAX ? INT_MAX : (int)inc);
    errno = 0;
    if (nice(adj) == -1 && errno != 0) {
        (void)fprintf(stderr, "nice: cannot set niceness: %s\n", strerror(errno));
    }
    (void)execvp(argv[i], argv + i);
    return errno == ENOENT ? 127 : 126;
}

int bu_cmd_renice(int argc, char **argv)
{
    int i = 1;
    long inc = 0;
    bool has_n = false;
    int which = PRIO_PROCESS;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-n") == 0) {
            if (i + 1 >= argc || !bu_parse_long(argv[++i], &inc)) return 1;
            has_n = true;
            ++i;
        } else if (strncmp(argv[i], "-n", 2U) == 0) {
            if (!bu_parse_long(argv[i] + 2, &inc)) return 1;
            has_n = true;
            ++i;
        } else if (strcmp(argv[i], "-p") == 0) {
            which = PRIO_PROCESS;
            ++i;
        } else if (strcmp(argv[i], "-g") == 0) {
            which = PRIO_PGRP;
            ++i;
        } else if (strcmp(argv[i], "-u") == 0) {
            which = PRIO_USER;
            ++i;
        } else return 1;
    }
    if (!has_n || i >= argc) return 1;
    int64_t clamped_inc = inc < -40 ? -40 : (inc > 40 ? 40 : (int64_t)inc);
    int rc = 0;
    for (; i < argc; ++i) {
        id_t who = 0;
        if (which == PRIO_USER) {
            uid_t uid = 0;
            if (!sys_parse_uid(argv[i], &uid)) { rc = 1; continue; }
            if (uid == 0 && getuid() != 0) {
                (void)fprintf(stderr, "renice: %s: %s\n", argv[i], strerror(EPERM));
                rc = 1;
                continue;
            }
            who = (id_t)uid;
        } else {
            long id = 0;
            if (!bu_parse_long(argv[i], &id) || id <= 0) { rc = 1; continue; }
            who = (id_t)id;
        }
        errno = 0;
        int cur = getpriority(which, who);
        if (cur == -1 && errno != 0) {
            (void)fprintf(stderr, "renice: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        int64_t next = (int64_t)cur + clamped_inc;
        if (next < -20) next = -20;
        if (next > 19) next = 19;
        if (setpriority(which, who, (int)next) != 0) {
            (void)fprintf(stderr, "renice: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static bool parse_duration_ms(const char *s, uint64_t *ms_out)
{
    char *end = NULL;
    double v = strtod(s, &end);
    double mul = 1000.0;
    double scaled;

    if (end == s || !isfinite(v) || v < 0.0) return false;
    if (*end == 's' && end[1] == '\0') mul = 1000.0;
    else if (*end == 'm' && end[1] == '\0') mul = 60000.0;
    else if (*end == 'h' && end[1] == '\0') mul = 3600000.0;
    else if (*end == 'd' && end[1] == '\0') mul = 86400000.0;
    else if (*end != '\0') return false;
    scaled = v * mul;
    if (!isfinite(scaled) || scaled >= 1.0e18) return false;
    *ms_out = (uint64_t)scaled;
    return true;
}

int bu_cmd_timeout(int argc, char **argv)
{
    int sig = SIGTERM;
    uint64_t kill_after_ms = 0;
    bool has_kill_after = false;
    bool preserve_status = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sig = sys_parse_sig(argv[++i]);
            if (sig < 0) return 125;
            ++i;
        } else if (strcmp(argv[i], "-k") == 0 && i + 1 < argc) {
            if (!parse_duration_ms(argv[++i], &kill_after_ms)) return 125;
            has_kill_after = (kill_after_ms > 0);
            ++i;
        } else if (strcmp(argv[i], "--foreground") == 0) {
            ++i;
        } else if (strcmp(argv[i], "--preserve-status") == 0) {
            preserve_status = true;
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
        pid_t r = waitpid(pid, &status, dur_ms == 0 ? 0 : WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) break;
        if (dur_ms == 0) continue;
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
    if (timed_out && !preserve_status) return 124;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

/* ==================== df / du ==================== */

static uint64_t df_scale_blocks(uint64_t blocks, uint64_t frsize, uint64_t unit)
{
    if (frsize == 0) frsize = 512ULL;
    if (frsize >= unit && (frsize % unit) == 0) {
        uint64_t mul = frsize / unit;
        return blocks > UINT64_MAX / mul ? UINT64_MAX : blocks * mul;
    }
    if (unit > frsize && (unit % frsize) == 0) {
        return blocks / (unit / frsize);
    }
    uint64_t q = blocks / unit;
    uint64_t r = blocks % unit;
    uint64_t hi = (q > UINT64_MAX / frsize) ? UINT64_MAX : q * frsize;
    uint64_t lo = (r > UINT64_MAX / frsize) ? ((r / unit) * frsize) : ((r * frsize) / unit);
    return (hi > UINT64_MAX - lo) ? UINT64_MAX : (hi + lo);
}

static uint64_t df_percent_ceil(uint64_t used, uint64_t avail)
{
    uint64_t denom = (used > UINT64_MAX - avail) ? UINT64_MAX : (used + avail);
    if (denom == 0) return 0ULL;
    if (used <= (UINT64_MAX - (denom - 1ULL)) / 100ULL) {
        return (used * 100ULL + denom - 1ULL) / denom;
    }
    uint64_t step = denom / 100ULL;
    if (step == 0) return 100ULL;
    uint64_t pct = (used + step - 1ULL) / step;
    return pct > 100ULL ? 100ULL : pct;
}

static __attribute__((noinline)) int df_print_row(
    const char *fs_name, const char *mounted_on, const char *stat_path, uint64_t unit
)
{
    struct statvfs sv;

    if (statvfs(stat_path, &sv) != 0) {
        (void)fprintf(stderr, "df: %s: %s\n", stat_path, strerror(errno));
        return 1;
    }
    uint64_t fr = sv.f_frsize != 0 ? (uint64_t)sv.f_frsize : (uint64_t)sv.f_bsize;
    uint64_t total = df_scale_blocks((uint64_t)sv.f_blocks, fr, unit);
    uint64_t used_raw = (sv.f_blocks >= sv.f_bfree) ? (uint64_t)(sv.f_blocks - sv.f_bfree) : 0ULL;
    uint64_t used = df_scale_blocks(used_raw, fr, unit);
    uint64_t avail = df_scale_blocks((uint64_t)sv.f_bavail, fr, unit);
    uint64_t pct = df_percent_ceil(used, avail);
    (void)printf("%s %llu %llu %llu %llu%% %s\n",
        fs_name, (unsigned long long)total, (unsigned long long)used,
        (unsigned long long)avail, (unsigned long long)pct, mounted_on);
    return 0;
}

static __attribute__((noinline)) bool df_lookup_mount(
    const char *path, char *fs_out, size_t fs_cap, char *mnt_out, size_t mnt_cap
)
{
    struct stat pst;
    FILE *fp;
    char *line = NULL;
    size_t cap = 0U;
    bool found = false;
    size_t best_len = 0U;

    if (stat(path, &pst) != 0) {
        return false;
    }
    fp = fopen("/proc/mounts", "r");
    if (fp == NULL) {
        return false;
    }
    while (bu_read_line(fp, &line, &cap, NULL) > 0) {
        const char *p = line;
        char src[128];
        char tgt[128];
        char fstype[32];
        struct stat mst;

        if (!bu_next_field(&p, src, sizeof(src))
            || !bu_next_field(&p, tgt, sizeof(tgt))
            || !bu_next_field(&p, fstype, sizeof(fstype))) {
            continue;
        }
        if ((strcmp(fstype, "devfs") == 0 || strcmp(fstype, "proc") == 0)
            && strcmp(path, tgt) != 0) {
            continue;
        }
        if (stat(tgt, &mst) == 0 && mst.st_dev == pst.st_dev) {
            size_t tlen = strlen(tgt);
            if (!found || tlen >= best_len) {
                (void)snprintf(fs_out, fs_cap, "%s", src);
                (void)snprintf(mnt_out, mnt_cap, "%s", tgt);
                best_len = tlen;
                found = true;
            }
        }
    }
    free(line);
    (void)fclose(fp);
    return found;
}

static __attribute__((noinline)) int df_print_all_mounts(uint64_t unit)
{
    FILE *fp = fopen("/proc/mounts", "r");
    int shown = 0;
    int rc = 0;

    if (fp != NULL) {
        char *line = NULL;
        size_t cap = 0U;
        while (bu_read_line(fp, &line, &cap, NULL) > 0) {
            const char *p = line;
            char src[128];
            char tgt[128];
            char fstype[32];
            if (!bu_next_field(&p, src, sizeof(src))
                || !bu_next_field(&p, tgt, sizeof(tgt))
                || !bu_next_field(&p, fstype, sizeof(fstype))) {
                continue;
            }
            if (strcmp(fstype, "devfs") == 0 || strcmp(fstype, "proc") == 0) {
                continue;
            }
            if (df_print_row(src, tgt, tgt, unit) != 0) {
                rc = 1;
            }
            ++shown;
        }
        free(line);
        (void)fclose(fp);
    }
    if (shown == 0) {
        if (df_print_row("rootfs", "/", "/", unit) != 0) {
            rc = 1;
        }
    }
    return rc;
}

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
    int np = argc - i;
    int rc = 0;
    uint64_t unit = kb ? 1024ULL : 512ULL;
    if (np == 0) {
        rc = df_print_all_mounts(unit);
    } else {
        for (int k = 0; k < np; ++k) {
            char fs_buf[128];
            char mnt_buf[128];
            const char *fs_name = "rootfs";
            const char *mnt_name = argv[i + k];
            if (df_lookup_mount(argv[i + k], fs_buf, sizeof(fs_buf), mnt_buf, sizeof(mnt_buf))) {
                fs_name = fs_buf;
                mnt_name = mnt_buf;
            }
            if (df_print_row(fs_name, mnt_name, argv[i + k], unit) != 0) {
                rc = 1;
            }
        }
    }
    (void)fflush(stdout);
    return rc;
}

struct du_seen {
    dev_t dev;
    ino_t ino;
};

struct du_ctx {
    bool all;
    bool summary;
    bool kb;
    bool one_fs;
    char sym_mode;
    dev_t root_dev;
    struct du_seen *seen;
    size_t seen_count;
    size_t seen_cap;
};

static bool du_mark_seen(struct du_ctx *ctx, dev_t dev, ino_t ino)
{
    for (size_t i = 0; i < ctx->seen_count; ++i) {
        if (ctx->seen[i].dev == dev && ctx->seen[i].ino == ino) return true;
    }
    if (ctx->seen_count == ctx->seen_cap) {
        size_t nc = ctx->seen_cap == 0 ? 32U : ctx->seen_cap * 2U;
        struct du_seen *ns = (struct du_seen *)realloc(ctx->seen, nc * sizeof(*ns));
        if (ns == NULL) return false;
        ctx->seen = ns;
        ctx->seen_cap = nc;
    }
    ctx->seen[ctx->seen_count++] = (struct du_seen){.dev = dev, .ino = ino};
    return false;
}

static unsigned long du_walk(struct du_ctx *ctx, const char *path, int depth)
{
    struct stat st;
    bool follow = (ctx->sym_mode == 'L') || (ctx->sym_mode == 'H' && depth == 0);
    if ((follow ? stat(path, &st) : lstat(path, &st)) != 0) return 0UL;
    if (ctx->one_fs && depth > 0 && st.st_dev != ctx->root_dev) return 0UL;
    if (!S_ISDIR(st.st_mode) && st.st_nlink > 1 && du_mark_seen(ctx, st.st_dev, st.st_ino)) {
        return 0UL;
    }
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
                blocks += du_walk(ctx, sub, depth + 1);
                free(sub);
            }
            (void)closedir(dir);
        }
        if (!ctx->summary || depth == 0) {
            (void)printf("%lu\t%s\n", ctx->kb ? (blocks + 1UL) / 2UL : blocks, path);
        }
    } else if ((ctx->all && !ctx->summary) || depth == 0) {
        (void)printf("%lu\t%s\n", ctx->kb ? (blocks + 1UL) / 2UL : blocks, path);
    }
    return blocks;
}

int bu_cmd_du(int argc, char **argv)
{
    struct du_ctx ctx = {.sym_mode = 'P'};
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'a') ctx.all = true;
            else if (*p == 's') ctx.summary = true;
            else if (*p == 'k') ctx.kb = true;
            else if (*p == 'x') ctx.one_fs = true;
            else if (*p == 'H' || *p == 'L' || *p == 'P') ctx.sym_mode = *p;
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
        bool follow = (ctx.sym_mode == 'L' || ctx.sym_mode == 'H');
        if ((follow ? stat(paths[k], &st) : lstat(paths[k], &st)) != 0) { rc = 1; continue; }
        ctx.root_dev = st.st_dev;
        (void)du_walk(&ctx, paths[k], 0);
    }
    free(ctx.seen);
    (void)fflush(stdout);
    return rc;
}

/* ==================== getconf ==================== */

static int getconf_lookup(const char *names, const uint16_t *ids, size_t count, const char *key)
{
    const char *p = names;

    for (size_t k = 0; k < count; ++k) {
        if (strcmp(key, p) == 0) {
            return (int)ids[k];
        }
        p += strlen(p) + 1U;
    }
    return -1;
}

int bu_cmd_getconf(int argc, char **argv)
{
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-v") == 0) i += 2;
    if (i >= argc) return 1;
    const char *name = argv[i];
    const char *path = (i + 1 < argc) ? argv[i + 1] : NULL;
    const char *norm = (name[0] == '_'
        && (strncmp(name + 1, "POSIX", 5) == 0 || strncmp(name + 1, "XOPEN", 5) == 0))
        ? (name + 1) : name;

    if (path != NULL) {
        static const char pc_names[] =
            "LINK_MAX\0MAX_CANON\0MAX_INPUT\0NAME_MAX\0PATH_MAX\0PIPE_BUF\0"
            "POSIX_CHOWN_RESTRICTED\0POSIX_NO_TRUNC\0";
        static const uint16_t pc_ids[] = {
            _PC_LINK_MAX, _PC_MAX_CANON, _PC_MAX_INPUT, _PC_NAME_MAX,
            _PC_PATH_MAX, _PC_PIPE_BUF, _PC_CHOWN_RESTRICTED, _PC_NO_TRUNC,
        };
        int id = getconf_lookup(pc_names, pc_ids, sizeof(pc_ids) / sizeof(pc_ids[0]), norm);
        if (id < 0) return 1;
        errno = 0;
        long v = pathconf(path, id);
        if (v < 0) {
            if (errno != 0) return 1;
            (void)puts("undefined");
        } else {
            (void)printf("%ld\n", v);
        }
        (void)fflush(stdout);
        return 0;
    }
    {
        static const char cs_names[] =
            "PATH\0"
#ifdef _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS
            "POSIX_V8_WIDTH_RESTRICTED_ENVS\0V8_ENV\0"
            "POSIX_V8_LP64_OFF64_CFLAGS\0POSIX_V8_LP64_OFF64_LDFLAGS\0POSIX_V8_LP64_OFF64_LIBS\0"
            "POSIX_V8_LPBIG_OFFBIG_CFLAGS\0POSIX_V8_LPBIG_OFFBIG_LDFLAGS\0POSIX_V8_LPBIG_OFFBIG_LIBS\0"
            "POSIX_V8_ILP32_OFF32_CFLAGS\0POSIX_V8_ILP32_OFF32_LDFLAGS\0POSIX_V8_ILP32_OFF32_LIBS\0"
            "POSIX_V8_ILP32_OFFBIG_CFLAGS\0POSIX_V8_ILP32_OFFBIG_LDFLAGS\0POSIX_V8_ILP32_OFFBIG_LIBS\0"
            "POSIX_V8_THREADS_CFLAGS\0POSIX_V8_THREADS_LDFLAGS\0"
#endif
        ;
        static const uint16_t cs_ids[] = {
            _CS_PATH,
#ifdef _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS
            _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS, _CS_V8_ENV,
            _CS_POSIX_V8_LP64_OFF64_CFLAGS, _CS_POSIX_V8_LP64_OFF64_LDFLAGS, _CS_POSIX_V8_LP64_OFF64_LIBS,
            _CS_POSIX_V8_LPBIG_OFFBIG_CFLAGS, _CS_POSIX_V8_LPBIG_OFFBIG_LDFLAGS, _CS_POSIX_V8_LPBIG_OFFBIG_LIBS,
            _CS_POSIX_V8_ILP32_OFF32_CFLAGS, _CS_POSIX_V8_ILP32_OFF32_LDFLAGS, _CS_POSIX_V8_ILP32_OFF32_LIBS,
            _CS_POSIX_V8_ILP32_OFFBIG_CFLAGS, _CS_POSIX_V8_ILP32_OFFBIG_LDFLAGS, _CS_POSIX_V8_ILP32_OFFBIG_LIBS,
            _CS_POSIX_V8_THREADS_CFLAGS, _CS_POSIX_V8_THREADS_LDFLAGS,
#endif
        };
        int cid = getconf_lookup(cs_names, cs_ids, sizeof(cs_ids) / sizeof(cs_ids[0]), name);
        if (cid >= 0) {
            char cbuf[128];
            size_t n;

            errno = 0;
            n = confstr(cid, cbuf, sizeof(cbuf));
            if (n == 0) {
                if (errno != 0) return 1;
                (void)puts("undefined");
            } else {
                (void)puts(cbuf);
            }
            (void)fflush(stdout);
            return 0;
        }
    }
    {
        static const struct {
            const char *name;
            int id;
        } sc_table[] = {
            {"POSIX_VERSION", _SC_VERSION},
            {"POSIX2_VERSION", _SC_2_VERSION},
            {"PAGESIZE", _SC_PAGESIZE},
            {"PAGE_SIZE", _SC_PAGESIZE},
            {"CLK_TCK", _SC_CLK_TCK},
            {"OPEN_MAX", _SC_OPEN_MAX},
            {"ARG_MAX", _SC_ARG_MAX},
            {"CHILD_MAX", _SC_CHILD_MAX},
            {"LINE_MAX", _SC_LINE_MAX},
            {"NGROUPS_MAX", _SC_NGROUPS_MAX},
            {"HOST_NAME_MAX", _SC_HOST_NAME_MAX},
            {"LOGIN_NAME_MAX", _SC_LOGIN_NAME_MAX},
            {"TTY_NAME_MAX", _SC_TTY_NAME_MAX},
#ifdef _SC_SYMLOOP_MAX
            {"SYMLOOP_MAX", _SC_SYMLOOP_MAX},
#endif
#ifdef _SC_IOV_MAX
            {"IOV_MAX", _SC_IOV_MAX},
#endif
            {"STREAM_MAX", _SC_STREAM_MAX},
            {"TZNAME_MAX", _SC_TZNAME_MAX},
            {"GETGR_R_SIZE_MAX", _SC_GETGR_R_SIZE_MAX},
            {"GETPW_R_SIZE_MAX", _SC_GETPW_R_SIZE_MAX},
            {"SEM_NSEMS_MAX", _SC_SEM_NSEMS_MAX},
            {"SEM_VALUE_MAX", _SC_SEM_VALUE_MAX},
            {"MQ_OPEN_MAX", _SC_MQ_OPEN_MAX},
            {"MQ_PRIO_MAX", _SC_MQ_PRIO_MAX},
            {"RTSIG_MAX", _SC_RTSIG_MAX},
            {"SIGQUEUE_MAX", _SC_SIGQUEUE_MAX},
            {"TIMER_MAX", _SC_TIMER_MAX},
            {"DELAYTIMER_MAX", _SC_DELAYTIMER_MAX},
            {"AIO_MAX", _SC_AIO_MAX},
            {"AIO_LISTIO_MAX", _SC_AIO_LISTIO_MAX},
            {"AIO_PRIO_DELTA_MAX", _SC_AIO_PRIO_DELTA_MAX},
            {"PTHREAD_KEYS_MAX", _SC_THREAD_KEYS_MAX},
            {"PTHREAD_STACK_MIN", _SC_THREAD_STACK_MIN},
            {"PTHREAD_THREADS_MAX", _SC_THREAD_THREADS_MAX},
            {"PTHREAD_DESTRUCTOR_ITERATIONS", _SC_THREAD_DESTRUCTOR_ITERATIONS},
            {"POSIX_JOB_CONTROL", _SC_JOB_CONTROL},
            {"POSIX_SAVED_IDS", _SC_SAVED_IDS},
            {"POSIX_THREADS", _SC_THREADS},
            {"POSIX_THREAD_ATTR_STACKADDR", _SC_THREAD_ATTR_STACKADDR},
            {"POSIX_THREAD_ATTR_STACKSIZE", _SC_THREAD_ATTR_STACKSIZE},
            {"POSIX_THREAD_PROCESS_SHARED", _SC_THREAD_PROCESS_SHARED},
            {"POSIX_THREAD_SAFE_FUNCTIONS", _SC_THREAD_SAFE_FUNCTIONS},
            {"POSIX_TIMERS", _SC_TIMERS},
            {"POSIX_MONOTONIC_CLOCK", _SC_MONOTONIC_CLOCK},
            {"POSIX_CLOCK_SELECTION", _SC_CLOCK_SELECTION},
            {"POSIX_TIMEOUTS", _SC_TIMEOUTS},
            {"POSIX_MAPPED_FILES", _SC_MAPPED_FILES},
            {"POSIX_MEMORY_PROTECTION", _SC_MEMORY_PROTECTION},
            {"POSIX_SHARED_MEMORY_OBJECTS", _SC_SHARED_MEMORY_OBJECTS},
            {"POSIX_SEMAPHORES", _SC_SEMAPHORES},
            {"POSIX_MESSAGE_PASSING", _SC_MESSAGE_PASSING},
            {"POSIX_FSYNC", _SC_FSYNC},
            {"POSIX_BARRIERS", _SC_BARRIERS},
            {"POSIX_SPIN_LOCKS", _SC_SPIN_LOCKS},
            {"POSIX_READER_WRITER_LOCKS", _SC_READER_WRITER_LOCKS},
            {"POSIX_REGEXP", _SC_REGEXP},
            {"POSIX_SHELL", _SC_SHELL},
            {"POSIX_REALTIME_SIGNALS", _SC_REALTIME_SIGNALS},
            {"POSIX_ASYNCHRONOUS_IO", _SC_ASYNCHRONOUS_IO},
            {"POSIX_CPUTIME", _SC_CPUTIME},
            {"POSIX_THREAD_CPUTIME", _SC_THREAD_CPUTIME},
            {"POSIX_SYNCHRONIZED_IO", _SC_SYNCHRONIZED_IO},
            {"POSIX_SPAWN", _SC_SPAWN},
            {"POSIX_MEMLOCK", _SC_MEMLOCK},
            {"POSIX_MEMLOCK_RANGE", _SC_MEMLOCK_RANGE},
            {"POSIX_PRIORITIZED_IO", _SC_PRIORITIZED_IO},
            {"POSIX_RAW_SOCKETS", _SC_RAW_SOCKETS},
            {"POSIX_IPV6", _SC_IPV6},
            {"POSIX_TYPED_MEMORY_OBJECTS", _SC_TYPED_MEMORY_OBJECTS},
            {"XOPEN_VERSION", _SC_XOPEN_VERSION},
            {"XOPEN_UNIX", _SC_XOPEN_UNIX},
            {"XOPEN_CRYPT", _SC_XOPEN_CRYPT},
            {"XOPEN_SHM", _SC_XOPEN_SHM},
#ifdef _SC_NPROCESSORS_ONLN
            {"NPROCESSORS_ONLN", _SC_NPROCESSORS_ONLN},
#endif
#ifdef _SC_NPROCESSORS_CONF
            {"NPROCESSORS_CONF", _SC_NPROCESSORS_CONF},
#endif
#ifdef _SC_V8_LP64_OFF64
            {"POSIX_V8_LP64_OFF64", _SC_V8_LP64_OFF64},
            {"POSIX_V8_LPBIG_OFFBIG", _SC_V8_LPBIG_OFFBIG},
            {"POSIX_V8_ILP32_OFF32", _SC_V8_ILP32_OFF32},
            {"POSIX_V8_ILP32_OFFBIG", _SC_V8_ILP32_OFFBIG},
#endif
        };
        int sid = -1;
        for (size_t si = 0U; si < sizeof(sc_table) / sizeof(sc_table[0]); ++si) {
            if (strcmp(norm, sc_table[si].name) == 0) {
                sid = sc_table[si].id;
                break;
            }
        }
        if (sid >= 0) {
            errno = 0;
            long v = sysconf(sid);
            if (v < 0) {
                if (errno != 0) return 1;
                (void)puts("undefined");
            } else {
                (void)printf("%ld\n", v);
            }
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
        bool had_trailing_slash = (*p == '/');
        const char *after = p;
        while (*after == '/') ++after;
        bool is_last = (*after == '\0');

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
            int wn;
            if (lbuf[0] == '/') {
                wn = snprintf(comb, cap, "%s%s", lbuf, p);
            } else {
                res[prev_rlen] = '\0';
                wn = snprintf(comb, cap, "%s/%s%s", prev_rlen > 1U ? res : "", lbuf, p);
            }
            free(lbuf);
            if (wn < 0 || (size_t)wn >= cap) {
                free(comb);
                free(res);
                free(work);
                return false;
            }
            ok = sys_canonicalize(comb, require_all, out, cap, depth + 1);
            free(comb);
            free(res);
            free(work);
            return ok;
        }
        if (had_trailing_slash && !S_ISDIR(st.st_mode)) {
            ok = false;
            break;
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

static const char *locale_eff_cat(const char *cat_env, const char *lcall, const char *lang, bool *implicit_out)
{
    const char *v;

    if (lcall != NULL && lcall[0] != '\0') {
        *implicit_out = true;
        return lcall;
    }
    v = getenv(cat_env);
    if (v != NULL && v[0] != '\0') {
        *implicit_out = false;
        return v;
    }
    *implicit_out = true;
    return (lang != NULL && lang[0] != '\0') ? lang : "POSIX";
}

int bu_cmd_locale(int argc, char **argv)
{
    bool show_k = false, show_c = false;
    int i = 1;
    (void)setlocale(LC_ALL, "");

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-a") == 0) {
            (void)puts("C");
            (void)puts("POSIX");
            (void)puts("C.UTF-8");
            (void)fflush(stdout);
            return 0;
        }
        if (strcmp(argv[i], "-m") == 0) {
            (void)puts("UTF-8");
            (void)puts("ISO-8859-1");
            (void)puts("US-ASCII");
            (void)fflush(stdout);
            return 0;
        }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'k') show_k = true;
            else if (*p == 'c') show_c = true;
            else return 1;
        }
        ++i;
    }
    if (i < argc) {
        int rc = 0;
        for (; i < argc; ++i) {
            if (strcmp(argv[i], "charmap") == 0 || strcmp(argv[i], "CODESET") == 0) {
                const char *cs = nl_langinfo(CODESET);
                if (show_c) (void)puts("LC_CTYPE");
                if (show_k) (void)printf("%s=\"%s\"\n", argv[i], cs != NULL ? cs : "ASCII");
                else (void)puts(cs != NULL ? cs : "ASCII");
            } else if (strcmp(argv[i], "decimal_point") == 0) {
                const char *dp = nl_langinfo(RADIXCHAR);
                if (show_c) (void)puts("LC_NUMERIC");
                if (show_k) (void)printf("decimal_point=\"%s\"\n", dp != NULL ? dp : ".");
                else (void)puts(dp != NULL ? dp : ".");
            } else if (strcmp(argv[i], "LC_CTYPE") == 0) {
                const char *cs = nl_langinfo(CODESET);
                if (show_c) (void)puts("LC_CTYPE");
                if (show_k) (void)printf("charmap=\"%s\"\n", cs != NULL ? cs : "ASCII");
                else (void)puts(cs != NULL ? cs : "ASCII");
            } else if (strcmp(argv[i], "LC_NUMERIC") == 0) {
                const char *dp = nl_langinfo(RADIXCHAR);
                if (show_c) (void)puts("LC_NUMERIC");
                if (show_k) (void)printf("decimal_point=\"%s\"\n", dp != NULL ? dp : ".");
                else (void)puts(dp != NULL ? dp : ".");
            } else {
                rc = 1;
            }
        }
        (void)fflush(stdout);
        return rc;
    }
    static const char *const cats[] = {
        "LC_CTYPE", "LC_NUMERIC", "LC_TIME", "LC_COLLATE", "LC_MONETARY", "LC_MESSAGES"
    };
    const char *lang = getenv("LANG");
    const char *lcall = getenv("LC_ALL");
    (void)printf("LANG=%s\n", lang != NULL ? lang : "");
    for (size_t k = 0; k < sizeof(cats) / sizeof(cats[0]); ++k) {
        bool impl = true;
        const char *v = locale_eff_cat(cats[k], lcall, lang, &impl);
        if (impl) (void)printf("%s=\"%s\"\n", cats[k], v);
        else (void)printf("%s=%s\n", cats[k], v);
    }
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
    bool known_cm = (
        strcmp(charmap, "UTF-8") == 0 || strcmp(charmap, "UTF8") == 0
        || strcmp(charmap, "ASCII") == 0 || strcmp(charmap, "US-ASCII") == 0
        || strcmp(charmap, "POSIX") == 0 || strcmp(charmap, "ISO-8859-1") == 0
    );
    if (!known_cm) {
        FILE *cfp = fopen(charmap, "r");
        if (cfp == NULL) {
            (void)fprintf(stderr, "localedef: unsupported charmap %s\n", charmap);
            return 4;
        }
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        bool saw_start = false, saw_end = false;
        while (bu_read_line(cfp, &lbuf, &lcap, &llen) > 0) {
            if (strncmp(lbuf, "CHARMAP", 7) == 0) saw_start = true;
            else if (strncmp(lbuf, "END CHARMAP", 11) == 0) saw_end = true;
        }
        free(lbuf);
        (void)fclose(cfp);
        if (!saw_start || !saw_end) return 2;
    }
    if (src != NULL) {
        FILE *fp = fopen(src, "r");
        if (fp == NULL) return 2;
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        bool in_cat = false;
        while (bu_read_line(fp, &lbuf, &lcap, &llen) > 0) {
            const char *p = lbuf;
            while (*p == ' ' || *p == '\t') ++p;
            if (*p == '\0' || *p == '\n' || *p == '#' || *p == '%') continue;
            if (strncmp(p, "LC_", 3) == 0) in_cat = true;
            else if (strncmp(p, "END ", 4) == 0) in_cat = false;
        }
        free(lbuf);
        (void)fclose(fp);
        if (in_cat) return 2;
    }
    const char *name = argv[i];
    if (strchr(name, '/') != NULL) {
        FILE *out = fopen(name, "w");
        if (out == NULL) return 4;
        (void)fprintf(out, "LOCALE=%s\nCHARMAP=%s\n", name, charmap);
        if (fclose(out) != 0) return 4;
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

static bool logger_ci_eq(const char *a, size_t alen, const char *b)
{
    if (strlen(b) != alen) return false;
    for (size_t i = 0U; i < alen; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

static bool logger_parse_pri(const char *s, int *fac_out, int *sev_out)
{
    static const struct { const char *name; int val; } k_facs[] = {
        {"kern", LOG_KERN}, {"user", LOG_USER}, {"mail", LOG_MAIL},
        {"daemon", LOG_DAEMON}, {"auth", LOG_AUTH}, {"syslog", LOG_SYSLOG},
        {"lpr", LOG_LPR}, {"news", LOG_NEWS}, {"uucp", LOG_UUCP},
        {"cron", LOG_CRON}, {"authpriv", (10 << 3)}, {"ftp", (11 << 3)},
        {"local0", LOG_LOCAL0}, {"local1", LOG_LOCAL1}, {"local2", LOG_LOCAL2},
        {"local3", LOG_LOCAL3}, {"local4", LOG_LOCAL4}, {"local5", LOG_LOCAL5},
        {"local6", LOG_LOCAL6}, {"local7", LOG_LOCAL7},
    };
    static const struct { const char *name; int val; } k_sevs[] = {
        {"emerg", LOG_EMERG}, {"panic", LOG_EMERG}, {"alert", LOG_ALERT},
        {"crit", LOG_CRIT}, {"err", LOG_ERR}, {"error", LOG_ERR},
        {"warning", LOG_WARNING}, {"warn", LOG_WARNING},
        {"notice", LOG_NOTICE}, {"info", LOG_INFO}, {"debug", LOG_DEBUG},
    };
    const char *dot = strchr(s, '.');
    int fac = LOG_USER;
    const char *sev_s = s;

    if (dot != NULL) {
        size_t fl = (size_t)(dot - s);
        bool ffound = false;

        for (size_t k = 0U; k < sizeof(k_facs) / sizeof(k_facs[0]); ++k) {
            if (logger_ci_eq(s, fl, k_facs[k].name)) {
                fac = k_facs[k].val;
                ffound = true;
                break;
            }
        }
        if (!ffound) return false;
        sev_s = dot + 1;
    }
    size_t sl = strlen(sev_s);

    for (size_t k = 0U; k < sizeof(k_sevs) / sizeof(k_sevs[0]); ++k) {
        if (logger_ci_eq(sev_s, sl, k_sevs[k].name)) {
            *fac_out = fac;
            *sev_out = k_sevs[k].val;
            return true;
        }
    }
    return false;
}

int bu_cmd_logger(int argc, char **argv)
{
    const char *tag = NULL;
    int fac = LOG_USER;
    int sev = LOG_NOTICE;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-t") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "logger: -t requires an argument\n");
                return 1;
            }
            tag = argv[++i];
            ++i;
        } else if (strcmp(argv[i], "-p") == 0) {
            if (i + 1 >= argc || !logger_parse_pri(argv[++i], &fac, &sev)) {
                (void)fprintf(stderr, "logger: invalid priority\n");
                return 1;
            }
            ++i;
        } else {
            break;
        }
    }

    const char *log_path = getenv("MICROS_LOG_FILE");

    if (log_path != NULL && log_path[0] != '\0') {
        FILE *fp = fopen(log_path, "a");

        if (fp == NULL) return 0;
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

    openlog(tag != NULL && tag[0] != '\0' ? tag : "logger", LOG_PID, fac);
    if (i < argc) {
        char *msg = (char *)malloc(1024U);

        if (msg != NULL) {
            size_t pos = 0U;

            for (int k = i; k < argc && pos + 2U < 1024U; ++k) {
                if (k > i) msg[pos++] = ' ';
                size_t l = strlen(argv[k]);

                if (l > 1023U - pos) l = 1023U - pos;
                memcpy(msg + pos, argv[k], l);
                pos += l;
            }
            msg[pos] = '\0';
            syslog(fac | sev, "%s", msg);
            free(msg);
        }
    } else {
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;

        while (bu_read_line(stdin, &lbuf, &lcap, &llen) > 0) {
            while (llen > 0U && (lbuf[llen - 1U] == '\n' || lbuf[llen - 1U] == '\r')) {
                lbuf[--llen] = '\0';
            }
            if (llen > 0U) {
                syslog(fac | sev, "%s", lbuf);
            }
        }
        free(lbuf);
    }
    closelog();
    return 0;
}

int bu_cmd_mkfifo(int argc, char **argv)
{
    mode_t mode = 0666;
    bool has_mode = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            char *end = NULL;
            unsigned long m = strtoul(argv[++i], &end, 8);
            if (end == argv[i] || *end != '\0' || m > 07777UL) return 1;
            mode = (mode_t)m;
            has_mode = true;
            ++i;
        } else return 1;
    }
    if (i >= argc) return 1;
    int rc = 0;
    for (; i < argc; ++i) {
        if (mkfifo(argv[i], mode) != 0) {
            (void)fprintf(stderr, "mkfifo: cannot create %s\n", argv[i]);
            rc = 1;
        } else if (has_mode && chmod(argv[i], mode) != 0) {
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
    if (usr == NULL || usr[0] == '\0') {
        struct passwd *pw = getpwuid(getuid());
        usr = pw != NULL ? pw->pw_name : "root";
    }
    if (quick) {
        (void)printf("%s\n# users=1\n", usr);
    } else {
        const char *tty = isatty(STDIN_FILENO) ? ttyname(STDIN_FILENO) : "console";
        time_t now = time(NULL);
        struct tm tmv;
        char tbuf[32] = "1970-01-01 00:00";
        if (localtime_r(&now, &tmv) != NULL) {
            (void)strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M", &tmv);
        }
        if (hdr) (void)puts("NAME     LINE     TIME");
        (void)printf("%-8s %-8s %s\n", usr, tty != NULL ? tty : "console", tbuf);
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

    char *stdin_buf = NULL;
    size_t stdin_len = 0;
    bool stdin_loaded = false;
    for (long c = 0; c < copies; ++c) {
        for (int f = 0; f < nf; ++f) {
            if (strcmp(files[f], "-") == 0) {
                if (!stdin_loaded) {
                    size_t scap = 256U;
                    stdin_buf = (char *)malloc(scap);
                    if (stdin_buf == NULL) { (void)fclose(out); return 1; }
                    int ch;
                    while ((ch = fgetc(stdin)) != EOF) {
                        if (stdin_len == scap) {
                            scap *= 2U;
                            char *nb = (char *)realloc(stdin_buf, scap);
                            if (nb == NULL) { free(stdin_buf); (void)fclose(out); return 1; }
                            stdin_buf = nb;
                        }
                        stdin_buf[stdin_len++] = (char)ch;
                    }
                    stdin_loaded = true;
                }
                if (stdin_len > 0 && fwrite(stdin_buf, 1U, stdin_len, out) != stdin_len) {
                    free(stdin_buf);
                    (void)fclose(out);
                    return 1;
                }
            } else {
                FILE *in = fopen(files[f], "rb");
                if (in == NULL) { free(stdin_buf); (void)fclose(out); return 1; }
                int ch;
                while ((ch = fgetc(in)) != EOF) (void)fputc(ch, out);
                (void)fclose(in);
            }
        }
    }
    free(stdin_buf);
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
    bool check_only = false;
    bool read_mode = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) { subject = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) { mbox_path = argv[++i]; read_mode = true; ++i; }
        else if (strcmp(argv[i], "-H") == 0) { headers_only = true; read_mode = true; ++i; }
        else if (strcmp(argv[i], "-e") == 0) { check_only = true; read_mode = true; ++i; }
        else if (strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "-i") == 0) { ++i; }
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
        int nrecips = argc - i;
        int rc = 0;
        for (int r = i; r < argc; ++r) {
            char mpath[128];
            const char *dest;
            if (nrecips == 1 && mbox_path != NULL && mbox_path[0] != '\0') {
                dest = mbox_path;
            } else {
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
    /* Read / check / header summary mode */
    if (mbox_path == NULL || mbox_path[0] == '\0') mbox_path = "/tmp/mail_root";
    FILE *fp = fopen(mbox_path, "r");
    if (fp == NULL) {
        if (!check_only) {
            (void)puts("No mail.");
            (void)fflush(stdout);
        }
        return 1;
    }
    if (check_only) {
        int ch = fgetc(fp);
        (void)fclose(fp);
        return ch == EOF ? 1 : 0;
    }
    char *lbuf = NULL;
    size_t lcap = 0, llen = 0;
    unsigned int msg_no = 0;
    char cur_from[64] = "";
    char cur_subj[128] = "";
    bool in_msg = false;
    bool in_hdr = false;

    while (bu_read_line(fp, &lbuf, &lcap, &llen) > 0) {
        if (llen > 0 && lbuf[llen - 1U] == '\n') lbuf[--llen] = '\0';
        if (strncmp(lbuf, "From ", 5) == 0) {
            if (in_msg && headers_only) {
                (void)printf("%3u %-12s %s\n", msg_no, cur_from, cur_subj);
            }
            ++msg_no;
            in_msg = true;
            in_hdr = true;
            (void)snprintf(cur_from, sizeof(cur_from), "%s", lbuf + 5);
            cur_subj[0] = '\0';
        } else if (in_msg && in_hdr) {
            if (lbuf[0] == '\0') {
                in_hdr = false;
            } else if (strncmp(lbuf, "Subject: ", 9) == 0) {
                (void)snprintf(cur_subj, sizeof(cur_subj), "%s", lbuf + 9);
            }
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
