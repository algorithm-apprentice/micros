#include "user/posix_utils/pu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static bool ptx_stdout_ok(void)
{
    return fflush(stdout) == 0 && !ferror(stdout);
}

static bool ptx_write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) {
            errno = EIO;
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

static char *ptx_read_line(FILE *fp, size_t *len_out, int *err_out)
{
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    int ch;

    *err_out = 0;
    for (;;) {
        ch = fgetc(fp);
        if (ch == EOF) {
            if (ferror(fp)) {
                *err_out = 1;
                free(buf);
                return NULL;
            }
            if (len == 0) {
                free(buf);
                return NULL;
            }
            break;
        }
        if (len + 2U > cap) {
            size_t ncap = cap == 0 ? 128U : cap * 2U;
            char *grown = (char *)realloc(buf, ncap);

            if (grown == NULL) {
                *err_out = 1;
                free(buf);
                return NULL;
            }
            buf = grown;
            cap = ncap;
        }
        buf[len++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }
    buf[len] = '\0';
    if (len_out != NULL) {
        *len_out = len;
    }
    return buf;
}

static FILE *ptx_open_input(const char *path, const char *prog, bool *close_out)
{
    if (path == NULL || strcmp(path, "-") == 0) {
        *close_out = false;
        return stdin;
    }
    {
        FILE *fp = fopen(path, "r");

        if (fp == NULL) {
            (void)fprintf(stderr, "%s: %s: %s\n", prog, path, strerror(errno));
            *close_out = false;
            return NULL;
        }
        *close_out = true;
        return fp;
    }
}

static bool ptx_parse_nonneg(const char *s, long *out)
{
    char *end = NULL;
    long v;

    if (s == NULL || !isdigit((unsigned char)s[0])) {
        return false;
    }
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < 0) {
        return false;
    }
    *out = v;
    return true;
}

static void ptx_wc_print(
    bool show_l, bool show_w, bool show_c,
    unsigned long lines, unsigned long words, unsigned long bytes,
    const char *name
)
{
    bool first = true;

    if (show_l) {
        (void)printf("%lu", lines);
        first = false;
    }
    if (show_w) {
        (void)printf("%s%lu", first ? "" : " ", words);
        first = false;
    }
    if (show_c) {
        (void)printf("%s%lu", first ? "" : " ", bytes);
    }
    if (name != NULL) {
        (void)printf(" %s", name);
    }
    (void)putchar('\n');
}

int pu_cmd_wc(int argc, char **argv)
{
    bool opt_l = false, opt_w = false, opt_c = false;
    unsigned long tot_l = 0, tot_w = 0, tot_c = 0;
    int opt;
    int nfiles;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "lwcm")) != -1) {
        if (opt == 'l') opt_l = true;
        else if (opt == 'w') opt_w = true;
        else if (opt == 'c' || opt == 'm') opt_c = true;
        else {
            (void)fprintf(stderr, "wc: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (!opt_l && !opt_w && !opt_c) {
        opt_l = opt_w = opt_c = true;
    }
    nfiles = argc - optind;
    for (int idx = 0; idx < (nfiles > 0 ? nfiles : 1); ++idx) {
        const char *name = nfiles > 0 ? argv[optind + idx] : NULL;
        bool need_close = false;
        FILE *fp = ptx_open_input(name, "wc", &need_close);
        unsigned long lines = 0, words = 0, bytes = 0;
        bool in_word = false;
        int ch;
        bool read_err = false;

        if (fp == NULL) {
            rc = 1;
            continue;
        }
        while ((ch = fgetc(fp)) != EOF) {
            ++bytes;
            if (ch == '\n') {
                ++lines;
            }
            if (isspace(ch)) {
                in_word = false;
            } else if (!in_word) {
                in_word = true;
                ++words;
            }
        }
        if (ferror(fp)) {
            (void)fprintf(stderr, "wc: %s: read error\n", name != NULL ? name : "-");
            read_err = true;
            rc = 1;
        }
        if (need_close) (void)fclose(fp);
        if (!read_err) {
            ptx_wc_print(opt_l, opt_w, opt_c, lines, words, bytes, name);
            tot_l += lines;
            tot_w += words;
            tot_c += bytes;
        }
    }
    if (nfiles > 1) {
        ptx_wc_print(opt_l, opt_w, opt_c, tot_l, tot_w, tot_c, "total");
    }
    return ptx_stdout_ok() ? rc : 1;
}

int pu_cmd_head(int argc, char **argv)
{
    long count = 10;
    int argi = 1;
    int nfiles;
    int rc = 0;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        if (strcmp(argv[argi], "--") == 0) {
            ++argi;
            break;
        }
        if (strcmp(argv[argi], "-n") == 0 && argi + 1 < argc) {
            if (!ptx_parse_nonneg(argv[argi + 1], &count)) {
                (void)fprintf(stderr, "head: invalid line count '%s'\n", argv[argi + 1]);
                return 1;
            }
            argi += 2;
        } else if (argv[argi][1] == 'n' && argv[argi][2] != '\0') {
            if (!ptx_parse_nonneg(argv[argi] + 2, &count)) {
                (void)fprintf(stderr, "head: invalid line count '%s'\n", argv[argi] + 2);
                return 1;
            }
            ++argi;
        } else if (isdigit((unsigned char)argv[argi][1])) {
            if (!ptx_parse_nonneg(argv[argi] + 1, &count)) {
                (void)fprintf(stderr, "head: invalid line count '%s'\n", argv[argi] + 1);
                return 1;
            }
            ++argi;
        } else {
            (void)fprintf(stderr, "head: invalid option '%s'\n", argv[argi]);
            return 1;
        }
    }
    nfiles = argc - argi;
    for (int idx = 0; idx < (nfiles > 0 ? nfiles : 1); ++idx) {
        const char *name = nfiles > 0 ? argv[argi + idx] : NULL;
        bool need_close = false;
        FILE *fp = ptx_open_input(name, "head", &need_close);
        long printed = 0;
        int io_err = 0;

        if (fp == NULL) {
            rc = 1;
            continue;
        }
        if (nfiles > 1) {
            (void)printf("%s==> %s <==\n", idx > 0 ? "\n" : "", name);
        }
        while (printed < count) {
            size_t len = 0;
            char *line = ptx_read_line(fp, &len, &io_err);

            if (line == NULL) break;
            (void)fwrite(line, 1, len, stdout);
            free(line);
            ++printed;
        }
        if (io_err != 0) {
            (void)fprintf(stderr, "head: %s: read error\n", name != NULL ? name : "-");
            rc = 1;
        }
        if (need_close) (void)fclose(fp);
    }
    return ptx_stdout_ok() ? rc : 1;
}

int pu_cmd_tail(int argc, char **argv)
{
    long count = 10;
    bool from_start = false;
    int argi = 1;
    int nfiles;
    int rc = 0;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        const char *num = NULL;

        if (strcmp(argv[argi], "--") == 0) {
            ++argi;
            break;
        }
        if (strcmp(argv[argi], "-n") == 0 && argi + 1 < argc) {
            num = argv[argi + 1];
            argi += 2;
        } else if (argv[argi][1] == 'n' && argv[argi][2] != '\0') {
            num = argv[argi] + 2;
            ++argi;
        } else if (isdigit((unsigned char)argv[argi][1])) {
            num = argv[argi] + 1;
            ++argi;
        } else {
            (void)fprintf(stderr, "tail: invalid option '%s'\n", argv[argi]);
            return 1;
        }
        from_start = false;
        if (num[0] == '+') {
            from_start = true;
            ++num;
        } else if (num[0] == '-') {
            ++num;
        }
        if (!ptx_parse_nonneg(num, &count)) {
            (void)fprintf(stderr, "tail: invalid line count\n");
            return 1;
        }
    }
    nfiles = argc - argi;
    for (int idx = 0; idx < (nfiles > 0 ? nfiles : 1); ++idx) {
        const char *name = nfiles > 0 ? argv[argi + idx] : NULL;
        bool need_close = false;
        FILE *fp = ptx_open_input(name, "tail", &need_close);
        int io_err = 0;

        if (fp == NULL) {
            rc = 1;
            continue;
        }
        if (nfiles > 1) {
            (void)printf("%s==> %s <==\n", idx > 0 ? "\n" : "", name);
        }
        if (from_start) {
            long line_no = 0;
            size_t len = 0;
            char *line;

            while ((line = ptx_read_line(fp, &len, &io_err)) != NULL) {
                ++line_no;
                if (line_no >= count) {
                    (void)fwrite(line, 1, len, stdout);
                }
                free(line);
            }
            if (io_err != 0) {
                (void)fprintf(stderr, "tail: %s: read error\n", name != NULL ? name : "-");
                rc = 1;
            }
        } else if (count > 0) {
            size_t limit = (size_t)count;
            char **ring = NULL;
            size_t *lens = NULL;
            size_t cap = 0;
            size_t total = 0;
            size_t len = 0;
            char *line;

            while ((line = ptx_read_line(fp, &len, &io_err)) != NULL) {
                if (total < limit) {
                    if (total == cap) {
                        size_t ncap = cap == 0 ? 16U : cap * 2U;
                        char **gr;
                        size_t *gl;

                        if (ncap > limit) {
                            ncap = limit;
                        }
                        gr = (char **)realloc(ring, ncap * sizeof(*gr));
                        gl = (size_t *)realloc(lens, ncap * sizeof(*gl));
                        if (gr == NULL || gl == NULL) {
                            if (gr != NULL) ring = gr;
                            if (gl != NULL) lens = gl;
                            free(line);
                            io_err = 1;
                            break;
                        }
                        ring = gr;
                        lens = gl;
                        cap = ncap;
                    }
                    ring[total] = line;
                    lens[total] = len;
                    ++total;
                } else {
                    size_t slot = total % limit;

                    free(ring[slot]);
                    ring[slot] = line;
                    lens[slot] = len;
                    ++total;
                }
            }
            {
                size_t kept = total < limit ? total : limit;
                size_t first = total < limit ? 0 : (total % limit);

                if (io_err != 0) {
                    (void)fprintf(stderr, "tail: %s: read error\n", name != NULL ? name : "-");
                    rc = 1;
                    for (size_t k = 0; k < kept; ++k) {
                        free(ring[k]);
                    }
                } else {
                    for (size_t k = 0; k < kept; ++k) {
                        size_t slot = (first + k) % limit;

                        (void)fwrite(ring[slot], 1, lens[slot], stdout);
                        free(ring[slot]);
                    }
                }
            }
            free(ring);
            free(lens);
        }
        if (need_close) (void)fclose(fp);
    }
    return ptx_stdout_ok() ? rc : 1;
}

static bool ptx_fixed_match(const char *pat, const char *line, bool icase)
{
    size_t plen = strlen(pat);

    if (plen == 0) {
        return true;
    }
    for (const char *p = line; *p != '\0'; ++p) {
        if (icase) {
            if (strncasecmp(p, pat, plen) == 0) return true;
        } else {
            if (strncmp(p, pat, plen) == 0) return true;
        }
    }
    return false;
}

static int ptx_grep_match_any(
    const char *const *patterns,
    size_t npats,
    const char *line,
    bool fixed,
    bool icase
)
{
    for (size_t i = 0; i < npats; ++i) {
        int m = fixed
            ? (ptx_fixed_match(patterns[i], line, icase) ? 1 : 0)
            : pu_bre_match(patterns[i], line, icase);

        if (m != 0) {
            return m;
        }
    }
    return 0;
}

int pu_cmd_grep(int argc, char **argv)
{
    bool icase = false, invert = false, line_nums = false, count_only = false;
    bool quiet = false, fixed = false, list_files = false;
    int opt;
    const char **patterns = NULL;
    size_t npats = 0;
    size_t pcap = 0;
    int nfiles;
    bool any_match = false;
    bool had_error = false;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "ivncqFle:")) != -1) {
        if (opt == 'i') icase = true;
        else if (opt == 'v') invert = true;
        else if (opt == 'n') line_nums = true;
        else if (opt == 'c') count_only = true;
        else if (opt == 'q') quiet = true;
        else if (opt == 'F') fixed = true;
        else if (opt == 'l') list_files = true;
        else if (opt == 'e') {
            if (npats == pcap) {
                size_t ncap = pcap == 0 ? 4U : pcap * 2U;
                const char **grown = (const char **)realloc(
                    (void *)patterns, ncap * sizeof(*grown)
                );

                if (grown == NULL) {
                    free((void *)patterns);
                    return 2;
                }
                patterns = grown;
                pcap = ncap;
            }
            patterns[npats++] = optarg;
        } else {
            (void)fprintf(stderr, "grep: invalid option -%c\n", optopt);
            free((void *)patterns);
            return 2;
        }
    }
    if (npats == 0) {
        if (optind >= argc) {
            (void)fprintf(stderr, "grep: missing pattern\n");
            free((void *)patterns);
            return 2;
        }
        patterns = (const char **)malloc(sizeof(*patterns));
        if (patterns == NULL) {
            return 2;
        }
        patterns[0] = argv[optind++];
        npats = 1;
    }
    if (!fixed) {
        for (size_t i = 0; i < npats; ++i) {
            if (pu_bre_match(patterns[i], "", icase) < 0) {
                (void)fprintf(stderr, "grep: invalid regular expression\n");
                free((void *)patterns);
                return 2;
            }
        }
    }
    nfiles = argc - optind;
    for (int idx = 0; idx < (nfiles > 0 ? nfiles : 1); ++idx) {
        const char *name = nfiles > 0 ? argv[optind + idx] : NULL;
        bool need_close = false;
        FILE *fp = ptx_open_input(name, "grep", &need_close);
        unsigned long lno = 0;
        unsigned long matches = 0;
        size_t len = 0;
        int io_err = 0;
        char *line;

        if (fp == NULL) {
            had_error = true;
            continue;
        }
        while ((line = ptx_read_line(fp, &len, &io_err)) != NULL) {
            bool had_nl = len > 0 && line[len - 1U] == '\n';
            int m;

            ++lno;
            if (had_nl) {
                line[len - 1U] = '\0';
            }
            m = ptx_grep_match_any(patterns, npats, line, fixed, icase);
            if (m < 0) {
                free(line);
                if (need_close) (void)fclose(fp);
                free((void *)patterns);
                return 2;
            }
            if (invert ? (m == 0) : (m == 1)) {
                ++matches;
                any_match = true;
                if (quiet) {
                    free(line);
                    if (need_close) (void)fclose(fp);
                    free((void *)patterns);
                    return 0;
                }
                if (list_files) {
                    (void)printf("%s\n", name != NULL ? name : "(standard input)");
                    free(line);
                    break;
                }
                if (!count_only) {
                    if (nfiles > 1 && name != NULL) (void)printf("%s:", name);
                    if (line_nums) (void)printf("%lu:", lno);
                    (void)printf("%s\n", line);
                }
            }
            free(line);
        }
        if (io_err != 0 || ferror(fp)) {
            (void)fprintf(stderr, "grep: %s: read error\n", name != NULL ? name : "-");
            had_error = true;
        }
        if (count_only && !quiet && !list_files && io_err == 0) {
            if (nfiles > 1 && name != NULL) (void)printf("%s:", name);
            (void)printf("%lu\n", matches);
        }
        if (need_close) (void)fclose(fp);
    }
    free((void *)patterns);
    if (!ptx_stdout_ok() || had_error) return 2;
    return any_match ? 0 : 1;
}

static bool ptx_sort_numeric;
static bool ptx_sort_icase;
static bool ptx_sort_reverse;

static int ptx_sort_cmp(const void *a, const void *b)
{
    return pu_compare_lines(
        *(const char *const *)a, *(const char *const *)b,
        ptx_sort_numeric, ptx_sort_icase, ptx_sort_reverse
    );
}

int pu_cmd_sort(int argc, char **argv)
{
    bool opt_r = false, opt_n = false, opt_u = false, opt_f = false;
    int opt;
    int nfiles;
    char **lines = NULL;
    size_t count = 0;
    size_t cap = 0;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "rnuf")) != -1) {
        if (opt == 'r') opt_r = true;
        else if (opt == 'n') opt_n = true;
        else if (opt == 'u') opt_u = true;
        else if (opt == 'f') opt_f = true;
        else {
            (void)fprintf(stderr, "sort: invalid option -%c\n", optopt);
            return 2;
        }
    }
    nfiles = argc - optind;
    for (int idx = 0; idx < (nfiles > 0 ? nfiles : 1) && rc == 0; ++idx) {
        const char *name = nfiles > 0 ? argv[optind + idx] : NULL;
        bool need_close = false;
        FILE *fp = ptx_open_input(name, "sort", &need_close);
        size_t len = 0;
        int io_err = 0;
        char *line;

        if (fp == NULL) {
            rc = 2;
            break;
        }
        while ((line = ptx_read_line(fp, &len, &io_err)) != NULL) {
            if (len > 0 && line[len - 1U] == '\n') {
                line[len - 1U] = '\0';
            }
            if (count == cap) {
                size_t ncap = cap == 0 ? 32U : cap * 2U;
                char **grown = (char **)realloc(lines, ncap * sizeof(*grown));

                if (grown == NULL) {
                    free(line);
                    rc = 2;
                    break;
                }
                lines = grown;
                cap = ncap;
            }
            lines[count++] = line;
        }
        if (io_err != 0) {
            (void)fprintf(stderr, "sort: %s: read error\n", name != NULL ? name : "-");
            rc = 2;
        }
        if (need_close) (void)fclose(fp);
    }
    if (rc == 0) {
        if (count > 1) {
            ptx_sort_numeric = opt_n;
            ptx_sort_icase = opt_f;
            ptx_sort_reverse = opt_r;
            qsort(lines, count, sizeof(lines[0]), ptx_sort_cmp);
        }
        for (size_t i = 0; i < count; ++i) {
            if (
                opt_u && i > 0
                && pu_compare_lines(lines[i - 1U], lines[i], opt_n, opt_f, false) == 0
            ) {
                continue;
            }
            (void)printf("%s\n", lines[i]);
        }
    }
    for (size_t i = 0; i < count; ++i) {
        free(lines[i]);
    }
    free(lines);
    if (rc != 0) return rc;
    return ptx_stdout_ok() ? 0 : 2;
}

static void ptx_uniq_emit(
    FILE *out, const char *line, unsigned long run,
    bool opt_c, bool opt_d, bool opt_u
)
{
    if ((opt_d && run < 2U) || (opt_u && run != 1U)) {
        return;
    }
    if (opt_c) {
        (void)fprintf(out, "%lu %s\n", run, line);
    } else {
        (void)fprintf(out, "%s\n", line);
    }
}

int pu_cmd_uniq(int argc, char **argv)
{
    bool opt_c = false, opt_d = false, opt_u = false, opt_i = false;
    int opt;
    bool close_in = false;
    bool close_out = false;
    FILE *in_fp;
    FILE *out_fp = stdout;
    char *prev = NULL;
    unsigned long run = 0;
    size_t len = 0;
    int io_err = 0;
    int rc = 0;
    char *line;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "cdui")) != -1) {
        if (opt == 'c') opt_c = true;
        else if (opt == 'd') opt_d = true;
        else if (opt == 'u') opt_u = true;
        else if (opt == 'i') opt_i = true;
        else {
            (void)fprintf(stderr, "uniq: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (argc - optind > 2) {
        (void)fprintf(stderr, "uniq: extra operand '%s'\n", argv[optind + 2]);
        return 1;
    }
    in_fp = ptx_open_input(optind < argc ? argv[optind] : NULL, "uniq", &close_in);
    if (in_fp == NULL) {
        return 1;
    }
    if (optind + 1 < argc && strcmp(argv[optind + 1], "-") != 0) {
        out_fp = fopen(argv[optind + 1], "w");
        if (out_fp == NULL) {
            (void)fprintf(stderr, "uniq: %s: %s\n", argv[optind + 1], strerror(errno));
            if (close_in) (void)fclose(in_fp);
            return 1;
        }
        close_out = true;
    }
    while ((line = ptx_read_line(in_fp, &len, &io_err)) != NULL) {
        bool same;

        if (len > 0 && line[len - 1U] == '\n') {
            line[len - 1U] = '\0';
        }
        if (prev == NULL) {
            prev = line;
            run = 1;
            continue;
        }
        same = opt_i ? (strcasecmp(prev, line) == 0) : (strcmp(prev, line) == 0);
        if (same) {
            ++run;
            free(line);
        } else {
            ptx_uniq_emit(out_fp, prev, run, opt_c, opt_d, opt_u);
            free(prev);
            prev = line;
            run = 1;
        }
    }
    if (io_err != 0) {
        (void)fprintf(stderr, "uniq: read error\n");
        rc = 1;
    } else if (prev != NULL) {
        ptx_uniq_emit(out_fp, prev, run, opt_c, opt_d, opt_u);
    }
    free(prev);
    if (close_in) (void)fclose(in_fp);
    if (fflush(out_fp) != 0 || ferror(out_fp)) {
        rc = 1;
    }
    if (close_out && fclose(out_fp) != 0) {
        rc = 1;
    }
    return rc;
}

int pu_cmd_cut(int argc, char **argv)
{
    char delim = '\t';
    bool by_field = false;
    bool by_char = false;
    bool suppress = false;
    const char *list_spec = NULL;
    struct pu_range *ranges;
    size_t rcount = 0;
    int opt;
    int nfiles;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "d:f:c:b:s")) != -1) {
        if (opt == 'd') {
            if (strlen(optarg) != 1U) {
                (void)fprintf(stderr, "cut: delimiter must be a single character\n");
                return 1;
            }
            delim = optarg[0];
        } else if (opt == 'f') {
            by_field = true;
            list_spec = optarg;
        } else if (opt == 'c' || opt == 'b') {
            by_char = true;
            list_spec = optarg;
        } else if (opt == 's') {
            suppress = true;
        } else {
            (void)fprintf(stderr, "cut: invalid option -%c\n", optopt);
            return 1;
        }
    }
    ranges = (struct pu_range *)malloc(PU_CUT_RANGE_MAX * sizeof(*ranges));
    if (ranges == NULL) {
        return 1;
    }
    if (
        (by_field == by_char)
        || !pu_parse_cut_ranges(list_spec, ranges, PU_CUT_RANGE_MAX, &rcount)
    ) {
        (void)fprintf(stderr, "cut: invalid range specification\n");
        free(ranges);
        return 1;
    }
    nfiles = argc - optind;
    for (int idx = 0; idx < (nfiles > 0 ? nfiles : 1); ++idx) {
        const char *name = nfiles > 0 ? argv[optind + idx] : NULL;
        bool need_close = false;
        FILE *fp = ptx_open_input(name, "cut", &need_close);
        size_t len = 0;
        int io_err = 0;
        char *line;

        if (fp == NULL) {
            rc = 1;
            continue;
        }
        while ((line = ptx_read_line(fp, &len, &io_err)) != NULL) {
            if (len > 0 && line[len - 1U] == '\n') {
                line[--len] = '\0';
            }
            if (by_char) {
                for (size_t i = 0; i < len; ++i) {
                    if (pu_in_ranges(i + 1U, ranges, rcount)) {
                        (void)putchar((unsigned char)line[i]);
                    }
                }
                (void)putchar('\n');
            } else if (strchr(line, (unsigned char)delim) == NULL) {
                if (!suppress) {
                    (void)printf("%s\n", line);
                }
            } else {
                size_t field = 1;
                const char *p = line;
                bool first_out = true;

                for (;;) {
                    const char *next = strchr(p, (unsigned char)delim);
                    size_t flen = next != NULL ? (size_t)(next - p) : strlen(p);

                    if (pu_in_ranges(field, ranges, rcount)) {
                        if (!first_out) {
                            (void)putchar((unsigned char)delim);
                        }
                        if (flen > 0) {
                            (void)fwrite(p, 1, flen, stdout);
                        }
                        first_out = false;
                    }
                    if (next == NULL) break;
                    p = next + 1;
                    ++field;
                }
                (void)putchar('\n');
            }
            free(line);
        }
        if (io_err != 0) {
            (void)fprintf(stderr, "cut: %s: read error\n", name != NULL ? name : "-");
            rc = 1;
        }
        if (need_close) (void)fclose(fp);
    }
    free(ranges);
    return ptx_stdout_ok() ? rc : 1;
}

int pu_cmd_tr(int argc, char **argv)
{
    bool del = false;
    bool squeeze = false;
    int opt;
    int nops;
    unsigned char *set1;
    unsigned char *set2;
    size_t len1 = 0;
    size_t len2 = 0;
    unsigned char *tables;
    unsigned char *map;
    uint8_t *del_mask;
    uint8_t *sq_mask;
    int prev = -1;
    int ch;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "ds")) != -1) {
        if (opt == 'd') del = true;
        else if (opt == 's') squeeze = true;
        else {
            (void)fprintf(stderr, "tr: invalid option -%c\n", optopt);
            return 1;
        }
    }
    nops = argc - optind;
    if (
        (del && !squeeze && nops != 1)
        || (!del && squeeze && nops != 1 && nops != 2)
        || ((!del && !squeeze) && nops != 2)
        || ((del && squeeze) && nops != 2)
    ) {
        (void)fprintf(stderr, "tr: invalid operand count\n");
        return 1;
    }
    set1 = (unsigned char *)malloc(256);
    set2 = (unsigned char *)malloc(256);
    tables = (unsigned char *)calloc(768, 1);
    if (set1 == NULL || set2 == NULL || tables == NULL) {
        free(set1);
        free(set2);
        free(tables);
        return 1;
    }
    map = tables;
    del_mask = tables + 256;
    sq_mask = tables + 512;
    if (!pu_expand_tr_set(argv[optind], set1, 256, &len1)) {
        (void)fprintf(stderr, "tr: invalid set1\n");
        free(set1);
        free(set2);
        free(tables);
        return 1;
    }
    if (nops == 2) {
        if (!pu_expand_tr_set(argv[optind + 1], set2, 256, &len2)) {
            (void)fprintf(stderr, "tr: invalid set2\n");
            free(set1);
            free(set2);
            free(tables);
            return 1;
        }
        if (!del && len1 > 0 && len2 == 0) {
            (void)fprintf(stderr, "tr: empty set2\n");
            free(set1);
            free(set2);
            free(tables);
            return 1;
        }
    }
    for (int i = 0; i < 256; ++i) {
        map[i] = (unsigned char)i;
    }
    if (del) {
        for (size_t i = 0; i < len1; ++i) del_mask[set1[i]] = 1;
        if (squeeze) {
            for (size_t i = 0; i < len2; ++i) sq_mask[set2[i]] = 1;
        }
    } else if (nops == 2) {
        for (size_t i = 0; i < len1; ++i) {
            map[set1[i]] = set2[i < len2 ? i : (len2 - 1U)];
        }
        if (squeeze) {
            for (size_t i = 0; i < len2; ++i) sq_mask[set2[i]] = 1;
        }
    } else if (squeeze) {
        for (size_t i = 0; i < len1; ++i) sq_mask[set1[i]] = 1;
    }
    free(set1);
    free(set2);

    while ((ch = getchar()) != EOF) {
        unsigned char c = (unsigned char)ch;

        if (del && del_mask[c] != 0) {
            continue;
        }
        c = map[c];
        if (squeeze && sq_mask[c] != 0 && prev == (int)c) {
            continue;
        }
        prev = (int)c;
        if (putchar((int)c) == EOF) {
            rc = 1;
            break;
        }
    }
    if (ferror(stdin)) {
        (void)fprintf(stderr, "tr: read error\n");
        rc = 1;
    }
    free(tables);
    return (rc == 0 && ptx_stdout_ok()) ? 0 : 1;
}

int pu_cmd_tee(int argc, char **argv)
{
    bool append = false;
    int opt;
    int nfiles;
    int *fds = NULL;
    char *buf;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "ai")) != -1) {
        if (opt == 'a') append = true;
        else if (opt == 'i') (void)signal(SIGINT, SIG_IGN);
        else {
            (void)fprintf(stderr, "tee: invalid option -%c\n", optopt);
            return 1;
        }
    }
    nfiles = argc - optind;
    if (nfiles > 0) {
        fds = (int *)malloc((size_t)nfiles * sizeof(int));
        if (fds == NULL) {
            return 1;
        }
        for (int i = 0; i < nfiles; ++i) {
            fds[i] = open(
                argv[optind + i],
                O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC),
                0666
            );
            if (fds[i] < 0) {
                (void)fprintf(stderr, "tee: %s: %s\n", argv[optind + i], strerror(errno));
                rc = 1;
            }
        }
    }
    buf = (char *)malloc(1024);
    if (buf == NULL) {
        for (int i = 0; i < nfiles; ++i) {
            if (fds[i] >= 0) (void)close(fds[i]);
        }
        free(fds);
        return 1;
    }
    for (;;) {
        ssize_t n = read(STDIN_FILENO, buf, 1024);

        if (n < 0) {
            if (errno == EINTR) continue;
            rc = 1;
            break;
        }
        if (n == 0) break;
        if (!ptx_write_all(STDOUT_FILENO, buf, (size_t)n)) {
            rc = 1;
        }
        for (int i = 0; i < nfiles; ++i) {
            if (fds[i] >= 0 && !ptx_write_all(fds[i], buf, (size_t)n)) {
                rc = 1;
            }
        }
    }
    free(buf);
    for (int i = 0; i < nfiles; ++i) {
        if (fds[i] >= 0 && close(fds[i]) != 0) rc = 1;
    }
    free(fds);
    return rc;
}

int pu_cmd_cmp(int argc, char **argv)
{
    bool silent = false;
    int opt;
    bool c1 = false, c2 = false;
    FILE *f1;
    FILE *f2;
    unsigned long byte_no = 0;
    unsigned long line_no = 1;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "s")) != -1) {
        if (opt == 's') silent = true;
        else {
            (void)fprintf(stderr, "cmp: invalid option -%c\n", optopt);
            return 2;
        }
    }
    if (argc - optind != 2) {
        (void)fprintf(stderr, "cmp: usage: cmp [-s] file1 file2\n");
        return 2;
    }
    if (strcmp(argv[optind], "-") == 0 && strcmp(argv[optind + 1], "-") == 0) {
        return 0;
    }
    f1 = ptx_open_input(argv[optind], "cmp", &c1);
    f2 = ptx_open_input(argv[optind + 1], "cmp", &c2);
    if (f1 == NULL || f2 == NULL) {
        if (c1 && f1 != NULL) (void)fclose(f1);
        if (c2 && f2 != NULL) (void)fclose(f2);
        return 2;
    }
    for (;;) {
        int a = fgetc(f1);
        int b = fgetc(f2);

        if (ferror(f1) || ferror(f2)) {
            (void)fprintf(stderr, "cmp: read error\n");
            rc = 2;
            break;
        }
        if (a == EOF && b == EOF) {
            break;
        }
        ++byte_no;
        if (a != b) {
            if (!silent) {
                if (a == EOF || b == EOF) {
                    (void)fprintf(
                        stderr,
                        "cmp: EOF on %s\n",
                        a == EOF ? argv[optind] : argv[optind + 1]
                    );
                } else {
                    (void)printf(
                        "%s %s differ: byte %lu, line %lu\n",
                        argv[optind], argv[optind + 1], byte_no, line_no
                    );
                }
            }
            rc = 1;
            break;
        }
        if (a == '\n') {
            ++line_no;
        }
    }
    if (c1) (void)fclose(f1);
    if (c2) (void)fclose(f2);
    if (!ptx_stdout_ok()) return 2;
    return rc;
}
