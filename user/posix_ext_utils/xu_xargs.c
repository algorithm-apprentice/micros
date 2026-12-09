#include "user/posix_ext_utils/xu_core.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct xargs_cfg {
    size_t max_args;
    size_t max_lines;
    size_t max_chars;
    const char *replstr;
    const char *eofstr;
    bool use_delim;
    char delim;
    bool trace;
    bool prompt;
    bool exit_on_size;
    bool no_run_if_empty;
    char **base_argv;
    size_t base_argc;
    size_t base_bytes;
    int exit_code;
    bool stop_now;
};

static char *xargs_subst(const char *tmpl, const char *repl, const char *val)
{
    struct xu_buf b;
    size_t rlen = strlen(repl);
    const char *p = tmpl;

    xu_buf_init(&b);
    if (rlen == 0) {
        return strdup(tmpl);
    }
    while (*p != '\0') {
        if (strncmp(p, repl, rlen) == 0) {
            if (!xu_buf_append_str(&b, val)) {
                xu_buf_free(&b);
                return NULL;
            }
            p += rlen;
        } else {
            if (!xu_buf_push(&b, *p++)) {
                xu_buf_free(&b);
                return NULL;
            }
        }
    }
    if (!xu_buf_reserve(&b, 0U)) {
        xu_buf_free(&b);
        return NULL;
    }
    b.data[b.len] = '\0';
    return b.data;
}

static void xargs_invoke(struct xargs_cfg *cfg, char *const *argv)
{
    int st = 0;
    int eerr = 0;

    if (cfg->trace || cfg->prompt) {
        for (size_t i = 0; argv[i] != NULL; ++i) {
            (void)fprintf(stderr, "%s%s", i > 0 ? " " : "", argv[i]);
        }
        if (cfg->prompt) {
            char resp[64];
            FILE *tty = fopen("/dev/tty", "r");
            FILE *in = tty != NULL ? tty : stdin;
            bool ok;

            (void)fprintf(stderr, "?...");
            (void)fflush(stderr);
            ok = (fgets(resp, sizeof(resp), in) != NULL && (resp[0] == 'y' || resp[0] == 'Y'));
            if (tty != NULL) {
                (void)fclose(tty);
            }
            if (!ok) {
                return;
            }
        } else {
            (void)fprintf(stderr, "\n");
            (void)fflush(stderr);
        }
    }
    if (xu_spawn_and_wait(argv, &st, &eerr) != 0) {
        (void)fprintf(stderr, "xargs: %s: %s\n", argv[0], strerror(errno));
        cfg->exit_code = 1;
        cfg->stop_now = true;
        return;
    }
    if (eerr != 0) {
        (void)fprintf(stderr, "xargs: %s: %s\n", argv[0], strerror(eerr));
        cfg->exit_code = (eerr == ENOENT) ? 127 : 126;
        cfg->stop_now = true;
        return;
    }
    if (WIFSIGNALED(st)) {
        (void)fprintf(stderr, "xargs: %s: terminated by signal %d\n", argv[0], WTERMSIG(st));
        cfg->exit_code = 125;
        cfg->stop_now = true;
        return;
    }
    if (WIFEXITED(st)) {
        int code = WEXITSTATUS(st);

        if (code == 255) {
            (void)fprintf(stderr, "xargs: %s: exited with status 255; aborting\n", argv[0]);
            cfg->exit_code = 124;
            cfg->stop_now = true;
        } else if (code != 0 && cfg->exit_code == 0) {
            cfg->exit_code = 123;
        }
    }
}

static int xargs_read_delim_token(FILE *fp, char delim, struct xu_buf *tok)
{
    int ch;

    xu_buf_clear(tok);
    ch = fgetc(fp);
    if (ch == EOF) {
        return 0;
    }
    while (ch != EOF && (char)ch != delim) {
        if (!xu_buf_push(tok, (char)ch)) {
            return -1;
        }
        ch = fgetc(fp);
    }
    if (!xu_buf_reserve(tok, 0U)) {
        return -1;
    }
    tok->data[tok->len] = '\0';
    return 1;
}

/*
 * POSIX default token reader: whitespace-delimited with single/double quotes and backslash escapes.
 * Sets *ended_line = true if an unquoted newline terminated the token.
 * Returns 1 if token read, 0 on EOF, -1 on syntax/OOM error.
 */
static int xargs_read_posix_token(FILE *fp, struct xu_buf *tok, bool *ended_line)
{
    int ch;
    bool has_tok = false;

    xu_buf_clear(tok);
    *ended_line = false;
    while ((ch = fgetc(fp)) != EOF) {
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
            continue;
        }
        break;
    }
    if (ch == EOF) {
        return 0;
    }
    while (ch != EOF) {
        if (ch == ' ' || ch == '\t' || ch == '\r') {
            break;
        }
        if (ch == '\n') {
            *ended_line = true;
            break;
        }
        if (ch == '\'' || ch == '"') {
            int quote = ch;

            has_tok = true;
            while ((ch = fgetc(fp)) != EOF && ch != quote) {
                if (ch == '\n') {
                    (void)fprintf(stderr, "xargs: unmatched quote\n");
                    return -1;
                }
                if (!xu_buf_push(tok, (char)ch)) {
                    return -1;
                }
            }
            if (ch != quote) {
                (void)fprintf(stderr, "xargs: unmatched quote\n");
                return -1;
            }
        } else if (ch == '\\') {
            int esc = fgetc(fp);

            has_tok = true;
            if (esc == EOF) {
                break;
            }
            if (!xu_buf_push(tok, (char)esc)) {
                return -1;
            }
        } else {
            has_tok = true;
            if (!xu_buf_push(tok, (char)ch)) {
                return -1;
            }
        }
        ch = fgetc(fp);
    }
    if (!has_tok) {
        return 0;
    }
    if (!xu_buf_reserve(tok, 0U)) {
        return -1;
    }
    tok->data[tok->len] = '\0';
    return 1;
}

static void xargs_run_slice(struct xargs_cfg *cfg, char **items, size_t count)
{
    char **argv;
    int st = 0;
    int eerr = 0;

    if (count == 0 || cfg->stop_now) {
        return;
    }
    argv = (char **)malloc((cfg->base_argc + count + 1U) * sizeof(char *));
    if (argv == NULL) {
        cfg->exit_code = 1;
        cfg->stop_now = true;
        return;
    }
    for (size_t i = 0; i < cfg->base_argc; ++i) {
        argv[i] = cfg->base_argv[i];
    }
    for (size_t i = 0; i < count; ++i) {
        argv[cfg->base_argc + i] = items[i];
    }
    argv[cfg->base_argc + count] = NULL;
    if (count > 1U && !cfg->trace && !cfg->prompt) {
        if (xu_spawn_and_wait(argv, &st, &eerr) != 0) {
            (void)fprintf(stderr, "xargs: %s: %s\n", argv[0], strerror(errno));
            cfg->exit_code = 1;
            cfg->stop_now = true;
            free(argv);
            return;
        }
        free(argv);
        if (eerr == E2BIG) {
            size_t mid = count / 2U;

            xargs_run_slice(cfg, items, mid);
            xargs_run_slice(cfg, items + mid, count - mid);
            return;
        }
        if (eerr != 0) {
            (void)fprintf(stderr, "xargs: %s: %s\n", cfg->base_argv[0], strerror(eerr));
            cfg->exit_code = (eerr == ENOENT) ? 127 : 126;
            cfg->stop_now = true;
            return;
        }
        if (WIFSIGNALED(st)) {
            (void)fprintf(stderr, "xargs: %s: terminated by signal %d\n", cfg->base_argv[0], WTERMSIG(st));
            cfg->exit_code = 125;
            cfg->stop_now = true;
            return;
        }
        if (WIFEXITED(st)) {
            int code = WEXITSTATUS(st);

            if (code == 255) {
                (void)fprintf(stderr, "xargs: %s: exited with status 255; aborting\n", cfg->base_argv[0]);
                cfg->exit_code = 124;
                cfg->stop_now = true;
            } else if (code != 0 && cfg->exit_code == 0) {
                cfg->exit_code = 123;
            }
        }
        return;
    }
    xargs_invoke(cfg, argv);
    free(argv);
}

static void xargs_flush_batch(struct xargs_cfg *cfg, char ***batch, size_t *count, size_t *bytes)
{
    if (*count == 0) {
        return;
    }
    xargs_run_slice(cfg, *batch, *count);
    for (size_t i = 0; i < *count; ++i) {
        free((*batch)[i]);
    }
    *count = 0;
    *bytes = cfg->base_bytes;
}

int xu_cmd_xargs(int argc, char **argv)
{
    static char default_cmd_str[] = "echo";
    char *default_argv[1] = {default_cmd_str};
    struct xargs_cfg cfg;
    int opt;
    struct xu_buf tok;
    char **batch = NULL;
    size_t batch_count = 0;
    size_t batch_cap = 0;
    size_t batch_bytes = 0;
    size_t line_count = 0;
    bool invoked_any = false;

    memset(&cfg, 0, sizeof(cfg));
    {
        long arg_max = sysconf(_SC_ARG_MAX);

        if (arg_max > 2048L && arg_max <= 34816L) {
            cfg.max_chars = (size_t)(arg_max - 1024L);
        } else {
            cfg.max_chars = 32768U;
        }
    }
    xu_buf_init(&tok);

    xu_reset_getopt();
    while ((opt = getopt(argc, argv,
#ifdef __GLIBC__
        "+"
#endif
        "0d:E:I:L:n:prs:tx")) != -1) {
        int64_t v = 0;

        switch (opt) {
        case '0':
            cfg.use_delim = true;
            cfg.delim = '\0';
            break;
        case 'd':
            cfg.use_delim = true;
            if (optarg[0] == '\\' && optarg[1] == 'n' && optarg[2] == '\0') {
                cfg.delim = '\n';
            } else if (optarg[0] == '\\' && optarg[1] == 't' && optarg[2] == '\0') {
                cfg.delim = '\t';
            } else if (optarg[0] == '\\' && optarg[1] == '0' && optarg[2] == '\0') {
                cfg.delim = '\0';
            } else if (optarg[0] != '\0' && optarg[1] == '\0') {
                cfg.delim = optarg[0];
            } else {
                (void)fprintf(stderr, "xargs: invalid delimiter '%s'\n", optarg);
                return 1;
            }
            break;
        case 'E':
            cfg.eofstr = optarg;
            break;
        case 'I':
            cfg.replstr = optarg;
            cfg.max_args = 0;
            cfg.max_lines = 0;
            break;
        case 'L':
            if (!xu_parse_i64(optarg, &v) || v <= 0) {
                (void)fprintf(stderr, "xargs: invalid -L '%s'\n", optarg);
                return 1;
            }
            cfg.max_lines = (size_t)v;
            cfg.max_args = 0;
            cfg.replstr = NULL;
            break;
        case 'n':
            if (!xu_parse_i64(optarg, &v) || v <= 0) {
                (void)fprintf(stderr, "xargs: invalid -n '%s'\n", optarg);
                return 1;
            }
            cfg.max_args = (size_t)v;
            cfg.max_lines = 0;
            cfg.replstr = NULL;
            break;
        case 'p':
            cfg.prompt = true;
            cfg.trace = true;
            break;
        case 'r':
            cfg.no_run_if_empty = true;
            break;
        case 's':
            if (!xu_parse_i64(optarg, &v) || v <= 0) {
                (void)fprintf(stderr, "xargs: invalid -s '%s'\n", optarg);
                return 1;
            }
            cfg.max_chars = (size_t)v;
            break;
        case 't':
            cfg.trace = true;
            break;
        case 'x':
            cfg.exit_on_size = true;
            break;
        default:
            (void)fprintf(stderr, "xargs: invalid option -%c\n", optopt);
            return 1;
        }
    }

    if (optind < argc) {
        cfg.base_argv = &argv[optind];
        cfg.base_argc = (size_t)(argc - optind);
    } else {
        cfg.base_argv = default_argv;
        cfg.base_argc = 1U;
    }
    for (size_t i = 0; i < cfg.base_argc; ++i) {
        cfg.base_bytes += strlen(cfg.base_argv[i]) + 1U;
    }

    if (cfg.replstr != NULL) {
        bool had_nl = false;

        while (!cfg.stop_now) {
            const char *line;
            char **built;
            size_t total_bytes = 0;

            if (cfg.use_delim) {
                int rr = xargs_read_delim_token(stdin, cfg.delim, &tok);

                if (rr < 0) { cfg.exit_code = 1; break; }
                if (rr == 0) break;
                line = tok.data != NULL ? tok.data : "";
            } else {
                if (!xu_read_line(stdin, &tok, &had_nl)) break;
                line = tok.data != NULL ? tok.data : "";
                while (*line == ' ' || *line == '\t') {
                    ++line;
                }
                if (*line == '\0') {
                    continue;
                }
                if (cfg.eofstr != NULL && cfg.eofstr[0] != '\0' && strcmp(line, cfg.eofstr) == 0) {
                    break;
                }
            }
            built = (char **)calloc(cfg.base_argc + 1U, sizeof(char *));
            if (built == NULL) {
                cfg.exit_code = 1;
                break;
            }
            for (size_t i = 0; i < cfg.base_argc; ++i) {
                built[i] = xargs_subst(cfg.base_argv[i], cfg.replstr, line);
                if (built[i] == NULL) {
                    for (size_t k = 0; k < i; ++k) free(built[k]);
                    free(built);
                    cfg.exit_code = 1;
                    cfg.stop_now = true;
                    break;
                }
                total_bytes += strlen(built[i]) + 1U;
            }
            if (cfg.stop_now) {
                break;
            }
            if (total_bytes > cfg.max_chars) {
                (void)fprintf(stderr, "xargs: command line too long\n");
                for (size_t i = 0; i < cfg.base_argc; ++i) free(built[i]);
                free(built);
                cfg.exit_code = 1;
                break;
            }
            invoked_any = true;
            xargs_invoke(&cfg, built);
            for (size_t i = 0; i < cfg.base_argc; ++i) {
                free(built[i]);
            }
            free(built);
        }
        xu_buf_free(&tok);
        return cfg.exit_code;
    }

    batch_bytes = cfg.base_bytes;
    while (!cfg.stop_now) {
        bool ended_line = false;
        int rr = cfg.use_delim
            ? xargs_read_delim_token(stdin, cfg.delim, &tok)
            : xargs_read_posix_token(stdin, &tok, &ended_line);
        size_t tlen;
        char *dup;

        if (rr < 0) {
            cfg.exit_code = 1;
            break;
        }
        if (rr == 0) {
            break;
        }
        if (!cfg.use_delim && cfg.eofstr != NULL && cfg.eofstr[0] != '\0' && strcmp(tok.data, cfg.eofstr) == 0) {
            break;
        }
        tlen = tok.len + 1U;
        if (cfg.base_bytes + tlen > cfg.max_chars) {
            (void)fprintf(stderr, "xargs: argument too long for -s\n");
            cfg.exit_code = 1;
            cfg.stop_now = true;
            break;
        }
        if (batch_count > 0 && batch_bytes + tlen > cfg.max_chars) {
            if (cfg.exit_on_size && (cfg.max_args > 0 || cfg.max_lines > 0)) {
                (void)fprintf(stderr, "xargs: command line limit exceeded\n");
                cfg.exit_code = 1;
                cfg.stop_now = true;
                break;
            }
            invoked_any = true;
            xargs_flush_batch(&cfg, &batch, &batch_count, &batch_bytes);
            line_count = 0;
            if (cfg.stop_now) {
                break;
            }
        }
        if (batch_count == batch_cap) {
            size_t ncap = batch_cap == 0 ? 16U : batch_cap * 2U;
            char **nb = (char **)realloc(batch, ncap * sizeof(*nb));

            if (nb == NULL) {
                cfg.exit_code = 1;
                break;
            }
            batch = nb;
            batch_cap = ncap;
        }
        dup = strdup(tok.data != NULL ? tok.data : "");
        if (dup == NULL) {
            cfg.exit_code = 1;
            break;
        }
        batch[batch_count++] = dup;
        batch_bytes += tlen;
        if (ended_line) {
            ++line_count;
        }
        if (
            (cfg.max_args > 0 && batch_count >= cfg.max_args)
            || (cfg.max_lines > 0 && line_count >= cfg.max_lines)
        ) {
            invoked_any = true;
            xargs_flush_batch(&cfg, &batch, &batch_count, &batch_bytes);
            line_count = 0;
        }
    }
    if (!cfg.stop_now && batch_count > 0) {
        invoked_any = true;
        xargs_flush_batch(&cfg, &batch, &batch_count, &batch_bytes);
    } else {
        for (size_t i = 0; i < batch_count; ++i) {
            free(batch[i]);
        }
    }
    if (!invoked_any && !cfg.no_run_if_empty && !cfg.stop_now && cfg.exit_code == 0) {
        char **argv0 = (char **)malloc((cfg.base_argc + 1U) * sizeof(char *));

        if (argv0 != NULL) {
            for (size_t i = 0; i < cfg.base_argc; ++i) {
                argv0[i] = cfg.base_argv[i];
            }
            argv0[cfg.base_argc] = NULL;
            xargs_invoke(&cfg, argv0);
            free(argv0);
        }
    }
    free(batch);
    xu_buf_free(&tok);
    return cfg.exit_code;
}
