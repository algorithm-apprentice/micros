#include "user/posix_utils/pu_core.h"

#include <ctype.h>
#include <errno.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__has_include)
#if __has_include(<sys/sysinfo.h>)
#define PU_HAVE_SYSINFO 1
#include <sys/sysinfo.h>
#endif
#elif defined(__linux__) || defined(__riscv)
#define PU_HAVE_SYSINFO 1
#include <sys/sysinfo.h>
#endif
#include <time.h>
#include <unistd.h>

extern char **environ;

static bool pus_stdout_ok(void)
{
    return fflush(stdout) == 0 && !ferror(stdout);
}

int pu_cmd_basename(int argc, char **argv)
{
    int argi = 1;
    char *out;

    if (argi < argc && strcmp(argv[argi], "--") == 0) {
        ++argi;
    }
    if (argc - argi < 1 || argc - argi > 2) {
        (void)fprintf(stderr, "basename: usage: basename string [suffix]\n");
        return 1;
    }
    out = (char *)malloc(PATH_MAX);
    if (out == NULL) {
        return 1;
    }
    if (!pu_basename(argv[argi], argc - argi == 2 ? argv[argi + 1] : NULL, out, PATH_MAX)) {
        free(out);
        return 1;
    }
    (void)printf("%s\n", out);
    free(out);
    return pus_stdout_ok() ? 0 : 1;
}

int pu_cmd_dirname(int argc, char **argv)
{
    int argi = 1;
    char *out;

    if (argi < argc && strcmp(argv[argi], "--") == 0) {
        ++argi;
    }
    if (argc - argi != 1) {
        (void)fprintf(stderr, "dirname: usage: dirname string\n");
        return 1;
    }
    out = (char *)malloc(PATH_MAX);
    if (out == NULL) {
        return 1;
    }
    if (!pu_dirname(argv[argi], out, PATH_MAX)) {
        free(out);
        return 1;
    }
    (void)printf("%s\n", out);
    free(out);
    return pus_stdout_ok() ? 0 : 1;
}

int pu_cmd_id(int argc, char **argv)
{
    bool opt_u = false;
    bool opt_g = false;
    bool opt_r = false;
    bool opt_n = false;
    int opt;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "ugrn")) != -1) {
        if (opt == 'u') opt_u = true;
        else if (opt == 'g') opt_g = true;
        else if (opt == 'r') opt_r = true;
        else if (opt == 'n') opt_n = true;
        else {
            (void)fprintf(stderr, "id: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (opt_u && opt_g) {
        (void)fprintf(stderr, "id: cannot specify both -u and -g\n");
        return 1;
    }
    if ((opt_r || opt_n) && !opt_u && !opt_g) {
        (void)fprintf(stderr, "id: -r and -n require -u or -g\n");
        return 1;
    }
    if (optind < argc) {
        (void)fprintf(stderr, "id: user lookup '%s' not supported\n", argv[optind]);
        return 1;
    }
    if (opt_u) {
        uid_t u = opt_r ? getuid() : geteuid();
        if (opt_n) {
            struct passwd *pw = getpwuid(u);
            if (pw != NULL && pw->pw_name != NULL) {
                (void)printf("%s\n", pw->pw_name);
            } else {
                (void)printf("%u\n", (unsigned int)u);
            }
        } else {
            (void)printf("%u\n", (unsigned int)u);
        }
    } else if (opt_g) {
        gid_t g = opt_r ? getgid() : getegid();
        if (opt_n) {
            struct group *gr = getgrgid(g);
            if (gr != NULL && gr->gr_name != NULL) {
                (void)printf("%s\n", gr->gr_name);
            } else {
                (void)printf("%u\n", (unsigned int)g);
            }
        } else {
            (void)printf("%u\n", (unsigned int)g);
        }
    } else {
        (void)printf("uid=%u gid=%u\n", (unsigned int)getuid(), (unsigned int)getgid());
    }
    return pus_stdout_ok() ? 0 : 1;
}

int pu_cmd_env(int argc, char **argv)
{
    static char *empty_env[1] = {NULL};
    int i = 1;

    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "-") == 0) {
            environ = empty_env;
            ++i;
        } else {
            (void)fprintf(stderr, "env: invalid option '%s'\n", argv[i]);
            return 125;
        }
    }
    while (i < argc && strchr(argv[i], '=') != NULL) {
        const char *eq = strchr(argv[i], '=');
        size_t nlen = (size_t)(eq - argv[i]);
        char *name = strndup(argv[i], nlen);

        if (name == NULL || setenv(name, eq + 1, 1) != 0) {
            free(name);
            return 125;
        }
        free(name);
        ++i;
    }
    if (i >= argc) {
        if (environ != NULL) {
            for (size_t k = 0; environ[k] != NULL; ++k) {
                (void)printf("%s\n", environ[k]);
            }
        }
        return pus_stdout_ok() ? 0 : 125;
    }
    (void)execvp(argv[i], argv + i);
    {
        int err = errno;

        (void)fprintf(stderr, "env: %s: %s\n", argv[i], strerror(err));
        return err == ENOENT ? 127 : 126;
    }
}

int pu_cmd_sleep(int argc, char **argv)
{
    int argi = 1;
    const char *p;
    time_t sec = 0;
    long nsec = 0;
    bool has_digit = false;
    struct timespec req;

    if (argi < argc && strcmp(argv[argi], "--") == 0) {
        ++argi;
    }
    if (argc - argi != 1 || argv[argi][0] == '\0') {
        (void)fprintf(stderr, "sleep: usage: sleep seconds\n");
        return 1;
    }
    p = argv[argi];
    while (isdigit((unsigned char)*p)) {
        has_digit = true;
        if (sec > 3600000) {
            return 1;
        }
        sec = sec * 10 + (*p++ - '0');
    }
    if (*p == '.') {
        long mult = 100000000L;

        ++p;
        while (isdigit((unsigned char)*p)) {
            has_digit = true;
            if (mult > 0) {
                nsec += (*p - '0') * mult;
                mult /= 10;
            }
            ++p;
        }
    }
    if (!has_digit || *p != '\0') {
        (void)fprintf(stderr, "sleep: invalid time interval '%s'\n", argv[argi]);
        return 1;
    }
    req.tv_sec = sec;
    req.tv_nsec = nsec;
    return nanosleep(&req, NULL) == 0 ? 0 : 1;
}

int pu_cmd_echo(int argc, char **argv)
{
    int i = 1;
    bool nl = true;

    if (argc > 1 && strcmp(argv[1], "-n") == 0) {
        nl = false;
        i = 2;
    }
    for (; i < argc; ++i) {
        if (i > (nl ? 1 : 2)) {
            (void)putchar(' ');
        }
        (void)fputs(argv[i], stdout);
    }
    if (nl) {
        (void)putchar('\n');
    }
    return pus_stdout_ok() ? 0 : 1;
}

int pu_cmd_pwd(int argc, char **argv)
{
    int opt;
    char *cwd;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "LP")) != -1) {
        if (opt != 'L' && opt != 'P') {
            (void)fprintf(stderr, "pwd: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (optind < argc) {
        (void)fprintf(stderr, "pwd: extra operand '%s'\n", argv[optind]);
        return 1;
    }
    cwd = (char *)malloc(PATH_MAX);
    if (cwd == NULL || getcwd(cwd, PATH_MAX) == NULL) {
        free(cwd);
        return 1;
    }
    (void)printf("%s\n", cwd);
    free(cwd);
    return pus_stdout_ok() ? 0 : 1;
}

int pu_cmd_true(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return 0;
}

int pu_cmd_false(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return 1;
}

#ifdef PU_HAVE_SYSINFO
static void pu_format_load_q16(unsigned long fixed, unsigned long *whole_out, unsigned long *frac_out)
{
    unsigned long scale = 1UL << SI_LOAD_SHIFT;
    unsigned long whole = fixed / scale;
    unsigned long rem = fixed % scale;
    unsigned long frac = (rem * 100UL + (scale / 2UL)) / scale;

    if (frac >= 100UL) {
        ++whole;
        frac -= 100UL;
    }
    *whole_out = whole;
    *frac_out = frac;
}
#endif

int pu_cmd_uptime(int argc, char **argv)
{
    if (argc > 1) {
        (void)fprintf(stderr, "uptime: extra operand '%s'\n", argv[1]);
        return 1;
    }
#ifdef PU_HAVE_SYSINFO
    {
        struct sysinfo si;
        unsigned long w1, f1, w5, f5, w15, f15;

        if (sysinfo(&si) != 0) {
            (void)fprintf(stderr, "uptime: sysinfo failed\n");
            return 1;
        }
        pu_format_load_q16(si.loads[0], &w1, &f1);
        pu_format_load_q16(si.loads[1], &w5, &f5);
        pu_format_load_q16(si.loads[2], &w15, &f15);
        (void)printf(
            "up %lds, %u procs, load average: %lu.%02lu, %lu.%02lu, %lu.%02lu\n",
            si.uptime,
            (unsigned int)si.procs,
            w1, f1, w5, f5, w15, f15
        );
    }
#else
    {
        double loads[3] = {0.0, 0.0, 0.0};

        if (getloadavg(loads, 3) < 0) {
            (void)fprintf(stderr, "uptime: getloadavg failed\n");
            return 1;
        }
        (void)printf(
            "up 0s, 0 procs, load average: %.2f, %.2f, %.2f\n",
            loads[0], loads[1], loads[2]
        );
    }
#endif
    return pus_stdout_ok() ? 0 : 1;
}
