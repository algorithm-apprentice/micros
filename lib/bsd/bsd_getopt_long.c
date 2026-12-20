#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/getopt.h"
#else
#include <getopt.h>
#endif

static int gl_nextchar = 0;
static int gl_nonopt_start = -1;
static int gl_nonopt_end = -1;
static int gl_last_optind = -1;
static char *const *gl_last_argv = NULL;
static const char *gl_last_arg = NULL;

static void gl_reset_state(void)
{
    gl_nextchar = 0;
    gl_nonopt_start = -1;
    gl_nonopt_end = -1;
}

static void gl_reverse(char **argv, int lo, int hi)
{
    while (lo < hi - 1) {
        char *tmp = argv[lo];

        argv[lo] = argv[hi - 1];
        argv[hi - 1] = tmp;
        ++lo;
        --hi;
    }
}

/* Move argv[mid..end) ahead of argv[start..mid) in place, preserving relative order. */
static void gl_rotate(char **argv, int start, int mid, int end)
{
    if (start >= mid || mid >= end) {
        return;
    }
    gl_reverse(argv, start, mid);
    gl_reverse(argv, mid, end);
    gl_reverse(argv, start, end);
}

static int gl_match_long(
    int argc,
    char *const argv[],
    const char *arg,
    const struct option *longopts,
    int *longindex,
    bool quiet,
    const char *prog
)
{
    const char *eq = strchr(arg, '=');
    size_t namelen = (eq != NULL) ? (size_t)(eq - arg) : strlen(arg);
    int exact = -1;
    int match = -1;
    int matches = 0;

    if (longopts != NULL && namelen > 0U) {
        for (int i = 0; longopts[i].name != NULL; ++i) {
            size_t len = strlen(longopts[i].name);

            if (namelen <= len && strncmp(longopts[i].name, arg, namelen) == 0) {
                if (namelen == len) {
                    exact = i;
                    matches = 1;
                    break;
                }
                match = i;
                ++matches;
            }
        }
    }
    if (exact >= 0) {
        match = exact;
    }
    if (matches != 1 || match < 0) {
        if (!quiet && opterr != 0) {
            (void)fprintf(
                stderr, "%s: %s option '--%.*s'\n",
                prog, matches > 1 ? "ambiguous" : "unrecognized",
                (int)namelen, arg
            );
        }
        ++optind;
        optopt = 0;
        return '?';
    }
    if (longindex != NULL) {
        *longindex = match;
    }
    ++optind;
    if (longopts[match].has_arg == required_argument) {
        if (eq != NULL) {
            optarg = (char *)(eq + 1);
        } else if (optind < argc) {
            optarg = argv[optind++];
        } else {
            if (!quiet && opterr != 0) {
                (void)fprintf(
                    stderr, "%s: option '--%s' requires an argument\n",
                    prog, longopts[match].name
                );
            }
            optopt = longopts[match].val;
            return quiet ? ':' : '?';
        }
    } else if (longopts[match].has_arg == optional_argument) {
        optarg = (eq != NULL) ? (char *)(eq + 1) : NULL;
    } else {
        if (eq != NULL) {
            if (!quiet && opterr != 0) {
                (void)fprintf(
                    stderr, "%s: option '--%s' doesn't allow an argument\n",
                    prog, longopts[match].name
                );
            }
            optopt = longopts[match].val;
            return '?';
        }
        optarg = NULL;
    }
    if (longopts[match].flag != NULL) {
        *longopts[match].flag = longopts[match].val;
        return 0;
    }
    return longopts[match].val;
}

static int gl_save_and_return(int argc, char *const argv[], int ret)
{
    gl_last_optind = optind;
    gl_last_argv = argv;
    gl_last_arg = (optind >= 0 && optind < argc) ? argv[optind] : NULL;
    return ret;
}

static int getopt_long_impl(
    int argc,
    char *const argv[],
    const char *optstring,
    const struct option *longopts,
    int *longindex,
    bool long_only
)
{
    enum {
        GL_PERMUTE = 0,
        GL_REQUIRE_ORDER = 1,
        GL_RETURN_IN_ORDER = 2,
    } mode = GL_PERMUTE;
    bool quiet;
    const char *spec = optstring;
    const char *prog = (argc > 0 && argv != NULL && argv[0] != NULL) ? argv[0] : "";

    if (argv == NULL || optstring == NULL) {
        return -1;
    }
#ifndef MICROS_BSD_HOST_TEST
    if (optreset != 0) {
        optreset = 0;
        if (optind <= 0) {
            optind = 1;
        }
        gl_reset_state();
    } else
#endif
    if (optind <= 0) {
        optind = 1;
        gl_reset_state();
    } else if (
        optind != gl_last_optind
        || argv != gl_last_argv
        || (optind < argc ? argv[optind] : NULL) != gl_last_arg
    ) {
        gl_reset_state();
    }

    optarg = NULL;
    if (spec[0] == '+') {
        mode = GL_REQUIRE_ORDER;
        ++spec;
    } else if (spec[0] == '-') {
        mode = GL_RETURN_IN_ORDER;
        ++spec;
    }
    quiet = (spec[0] == ':');
    if (quiet) {
        ++spec;
    }

    if (gl_nextchar == 0) {
        /* Commit permutation for the option (and any separate argument) parsed in the prior call. */
        if (gl_nonopt_start != -1 && gl_nonopt_end != -1) {
            if (optind > gl_nonopt_end) {
                int nopts = optind - gl_nonopt_end;

                gl_rotate((char **)argv, gl_nonopt_start, gl_nonopt_end, optind);
                gl_nonopt_start += nopts;
                gl_nonopt_end = optind;
            }
            if (gl_nonopt_start >= gl_nonopt_end) {
                gl_nonopt_start = -1;
                gl_nonopt_end = -1;
            }
        }

        if (optind >= argc || argv[optind] == NULL) {
            if (gl_nonopt_start != -1) {
                optind = gl_nonopt_start;
                gl_nonopt_start = -1;
                gl_nonopt_end = -1;
            }
            return gl_save_and_return(argc, argv, -1);
        }

        if (argv[optind][0] != '-' || argv[optind][1] == '\0') {
            if (mode == GL_RETURN_IN_ORDER) {
                optarg = argv[optind++];
                return gl_save_and_return(argc, argv, 1);
            }
            if (mode == GL_REQUIRE_ORDER) {
                return gl_save_and_return(argc, argv, -1);
            }
            if (gl_nonopt_start == -1) {
                gl_nonopt_start = optind;
            }
            while (
                optind < argc
                && argv[optind] != NULL
                && (argv[optind][0] != '-' || argv[optind][1] == '\0')
            ) {
                ++optind;
            }
            gl_nonopt_end = optind;
            if (optind >= argc || argv[optind] == NULL) {
                optind = gl_nonopt_start;
                gl_nonopt_start = -1;
                gl_nonopt_end = -1;
                return gl_save_and_return(argc, argv, -1);
            }
        }

        if (strcmp(argv[optind], "--") == 0) {
            ++optind;
            if (gl_nonopt_start != -1 && gl_nonopt_end != -1) {
                gl_rotate((char **)argv, gl_nonopt_start, gl_nonopt_end, optind);
                optind = gl_nonopt_start + 1;
                gl_nonopt_start = -1;
                gl_nonopt_end = -1;
            }
            return gl_save_and_return(argc, argv, -1);
        }

        if (argv[optind][1] == '-') {
            int ret = gl_match_long(
                argc, argv, argv[optind] + 2, longopts, longindex, quiet, prog
            );

            return gl_save_and_return(argc, argv, ret);
        }
        if (long_only && longopts != NULL) {
            const char *cand = argv[optind] + 1;
            const char *eq = strchr(cand, '=');
            size_t len = eq != NULL ? (size_t)(eq - cand) : strlen(cand);

            if (len > 0U && (len > 1U || strchr(spec, cand[0]) == NULL)) {
                for (int i = 0; longopts[i].name != NULL; ++i) {
                    if (strncmp(longopts[i].name, cand, len) == 0) {
                        int ret = gl_match_long(
                            argc, argv, cand, longopts, longindex, quiet, prog
                        );

                        return gl_save_and_return(argc, argv, ret);
                    }
                }
            }
        }
        gl_nextchar = 1;
    }

    if (optind >= argc || argv[optind] == NULL) {
        gl_reset_state();
        return gl_save_and_return(argc, argv, -1);
    }

    {
        const char *cur = argv[optind];
        size_t cur_len = strlen(cur);

        if (gl_nextchar < 1 || (size_t)gl_nextchar >= cur_len) {
            gl_nextchar = 0;
            ++optind;
            return gl_save_and_return(argc, argv, -1);
        }

        int c = (unsigned char)cur[gl_nextchar++];
        const char *p = strchr(spec, c);

        if (c == ':' || p == NULL) {
            if (!quiet && opterr != 0) {
                (void)fprintf(stderr, "%s: invalid option -- '%c'\n", prog, c);
            }
            optopt = c;
            if (cur[gl_nextchar] == '\0') {
                ++optind;
                gl_nextchar = 0;
            }
            return gl_save_and_return(argc, argv, '?');
        }
        if (p[1] == ':') {
            if (cur[gl_nextchar] != '\0') {
                optarg = (char *)(cur + gl_nextchar);
                ++optind;
                gl_nextchar = 0;
            } else if (p[2] == ':') {
                optarg = NULL;
                ++optind;
                gl_nextchar = 0;
            } else if (optind + 1 < argc) {
                optarg = argv[optind + 1];
                optind += 2;
                gl_nextchar = 0;
            } else {
                if (!quiet && opterr != 0) {
                    (void)fprintf(
                        stderr, "%s: option requires an argument -- '%c'\n", prog, c
                    );
                }
                optopt = c;
                ++optind;
                gl_nextchar = 0;
                return gl_save_and_return(argc, argv, quiet ? ':' : '?');
            }
        } else if (cur[gl_nextchar] == '\0') {
            ++optind;
            gl_nextchar = 0;
        }
        return gl_save_and_return(argc, argv, c);
    }
}

int getopt_long(
    int argc,
    char *const argv[],
    const char *optstring,
    const struct option *longopts,
    int *longindex
)
{
    return getopt_long_impl(argc, argv, optstring, longopts, longindex, false);
}

int getopt_long_only(
    int argc,
    char *const argv[],
    const char *optstring,
    const struct option *longopts,
    int *longindex
)
{
    return getopt_long_impl(argc, argv, optstring, longopts, longindex, true);
}
