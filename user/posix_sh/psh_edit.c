#include "user/posix_sh/psh_runtime.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------- Command History Ring ---------- */

void psh_hist_clear(struct psh_shell *sh)
{
    for (size_t i = 0U; i < sh->hist_count; ++i) {
        free(sh->history[i].line);
        sh->history[i].line = NULL;
        sh->history[i].number = 0;
    }
    sh->hist_count = 0U;
}

void psh_hist_free(struct psh_shell *sh)
{
    psh_hist_clear(sh);
}

static bool hist_is_blank(const char *s, size_t len)
{
    for (size_t i = 0U; i < len; ++i) {
        if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n') {
            return false;
        }
    }
    return true;
}

static bool hist_is_fc_cmd(const char *s, size_t len)
{
    size_t i = 0U;

    while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        ++i;
    }
    if (len - i < 2U || s[i] != 'f' || s[i + 1U] != 'c') {
        return false;
    }
    if (len - i == 2U) {
        return true;
    }
    char c = s[i + 2U];

    return c == ' ' || c == '\t';
}

void psh_hist_add(struct psh_shell *sh, const char *line, bool persist)
{
    if (sh == NULL || line == NULL) {
        return;
    }
    if (sh->hist_next_num <= 0) {
        sh->hist_next_num = 1;
    }
    size_t len = strlen(line);

    while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r')) {
        --len;
    }
    if (len == 0U || hist_is_blank(line, len) || hist_is_fc_cmd(line, len)) {
        return;
    }
    if (sh->hist_count > 0U
        && strlen(sh->history[sh->hist_count - 1U].line) == len
        && memcmp(sh->history[sh->hist_count - 1U].line, line, len) == 0) {
        return;
    }
    char *copy = (char *)malloc(len + 1U);

    if (copy == NULL) {
        return;
    }
    memcpy(copy, line, len);
    copy[len] = '\0';

    if (sh->hist_count >= PSH_HIST_CAP) {
        free(sh->history[0].line);
        memmove(&sh->history[0], &sh->history[1], (PSH_HIST_CAP - 1U) * sizeof(sh->history[0]));
        sh->hist_count = PSH_HIST_CAP - 1U;
    }
    sh->history[sh->hist_count].number = sh->hist_next_num++;
    sh->history[sh->hist_count].line = copy;
    ++sh->hist_count;

    if (persist && sh->interactive) {
        const char *hf = psh_var_get(sh, "HISTFILE");

        if (hf != NULL && hf[0] != '\0') {
            int fd = open(hf, O_WRONLY | O_CREAT | O_APPEND, (mode_t)0600);

            if (fd >= 0) {
                (void)write(fd, copy, len);
                (void)write(fd, "\n", 1U);
                (void)close(fd);
            }
        }
    }
}

void psh_hist_init(struct psh_shell *sh)
{
    if (sh == NULL) {
        return;
    }
    sh->hist_count = 0U;
    sh->hist_next_num = 1;
    if (!sh->interactive) {
        return;
    }
    const char *hf = psh_var_get(sh, "HISTFILE");

    if (hf == NULL || hf[0] == '\0') {
        return;
    }
    int fd = open(hf, O_RDONLY);

    if (fd < 0) {
        return;
    }
    char *all = psh_read_fd_all(fd);

    (void)close(fd);
    if (all == NULL) {
        return;
    }
    char *p = all;

    while (*p != '\0') {
        char *nl = strchr(p, '\n');

        if (nl != NULL) {
            *nl = '\0';
        }
        psh_hist_add(sh, p, false);
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    free(all);
}

/* ---------- history and fc Builtins ---------- */

static bool hist_parse_int(const char *s, int *out)
{
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *end = NULL;
    long v = strtol(s, &end, 10);

    if (end == s || *end != '\0' || v < INT_MIN || v > INT_MAX) {
        return false;
    }
    *out = (int)v;
    return true;
}

static int hist_resolve_spec(const struct psh_shell *sh, const char *spec)
{
    if (sh->hist_count == 0U) {
        return -1;
    }
    int num = 0;

    if (hist_parse_int(spec, &num)) {
        if (num < 0) {
            int idx = (int)sh->hist_count + num;

            if (idx < 0) idx = 0;
            if (idx >= (int)sh->hist_count) idx = (int)sh->hist_count - 1;
            return idx;
        }
        if (num == 0) {
            return (int)sh->hist_count - 1;
        }
        for (size_t i = 0U; i < sh->hist_count; ++i) {
            if (sh->history[i].number == num) {
                return (int)i;
            }
        }
        if (num < sh->history[0].number) {
            return 0;
        }
        return (int)sh->hist_count - 1;
    }
    size_t slen = strlen(spec);

    for (size_t i = sh->hist_count; i > 0U; --i) {
        if (strncmp(sh->history[i - 1U].line, spec, slen) == 0) {
            return (int)(i - 1U);
        }
    }
    return -1;
}

int psh_blt_history(struct psh_shell *sh, int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "-c") == 0) {
        psh_hist_clear(sh);
        return 0;
    }
    size_t start = 0U;

    if (argc >= 2) {
        int n = 0;

        if (!hist_parse_int(argv[1], &n) || n < 0) {
            (void)fprintf(stderr, "sh: history: invalid count '%s'\n", argv[1]);
            return 1;
        }
        if ((size_t)n < sh->hist_count) {
            start = sh->hist_count - (size_t)n;
        }
    }
    for (size_t i = start; i < sh->hist_count; ++i) {
        (void)printf("%5d  %s\n", sh->history[i].number, sh->history[i].line);
    }
    return fflush(stdout) == 0 ? 0 : 1;
}

int psh_blt_fc(struct psh_shell *sh, int argc, char **argv)
{
    bool opt_l = false;
    bool opt_n = false;
    bool opt_r = false;
    bool opt_s = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        /* Negative numbers like -2 are operands, not option flags. */
        if (isdigit((unsigned char)argv[i][1])) {
            break;
        }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'l') opt_l = true;
            else if (*p == 'n') opt_n = true;
            else if (*p == 'r') opt_r = true;
            else if (*p == 's') opt_s = true;
            else {
                (void)fprintf(stderr, "sh: fc: unsupported option '-%c'\n", *p);
                return 1;
            }
        }
        ++i;
    }

    if (opt_s) {
        const char *old_s = NULL;
        size_t old_len = 0U;
        const char *new_s = NULL;
        const char *spec = NULL;

        if (i < argc) {
            const char *eq = strchr(argv[i], '=');

            if (eq != NULL && eq > argv[i]) {
                old_s = argv[i];
                old_len = (size_t)(eq - argv[i]);
                new_s = eq + 1;
                ++i;
            }
        }
        if (i < argc) {
            spec = argv[i];
        }
        int idx = spec != NULL ? hist_resolve_spec(sh, spec) : ((int)sh->hist_count - 1);

        if (idx < 0 || (size_t)idx >= sh->hist_count) {
            (void)fprintf(stderr, "sh: fc: no matching command in history\n");
            return 1;
        }
        const char *orig = sh->history[idx].line;
        char *cmd = NULL;

        if (old_s != NULL && old_len > 0U) {
            char *pat = (char *)malloc(old_len + 1U);

            if (pat == NULL) {
                return 1;
            }
            memcpy(pat, old_s, old_len);
            pat[old_len] = '\0';
            const char *hit = strstr(orig, pat);

            free(pat);
            if (hit != NULL) {
                size_t pre = (size_t)(hit - orig);
                size_t nlen = strlen(new_s);
                size_t tail = strlen(hit + old_len);

                cmd = (char *)malloc(pre + nlen + tail + 1U);
                if (cmd == NULL) {
                    return 1;
                }
                memcpy(cmd, orig, pre);
                memcpy(cmd + pre, new_s, nlen);
                memcpy(cmd + pre + nlen, hit + old_len, tail + 1U);
            } else {
                cmd = strdup(orig);
            }
        } else {
            cmd = strdup(orig);
        }
        if (cmd == NULL) {
            return 1;
        }
        if (sh->fc_depth >= 4) {
            (void)fprintf(stderr, "sh: fc: recursion limit exceeded\n");
            free(cmd);
            return 1;
        }
        (void)fprintf(stderr, "%s\n", cmd);
        psh_hist_add(sh, cmd, true);
        ++sh->fc_depth;
        int rc = psh_eval_string(sh, cmd);
        --sh->fc_depth;

        free(cmd);
        return rc;
    }

    if (!opt_l) {
        (void)fprintf(stderr, "sh: fc: use 'fc -l' to list or 'fc -s' to re-execute\n");
        return 1;
    }
    if (sh->hist_count == 0U) {
        return 0;
    }
    int first = (sh->hist_count > 16U) ? (int)(sh->hist_count - 16U) : 0;
    int last = (int)sh->hist_count - 1;

    if (i < argc) {
        first = hist_resolve_spec(sh, argv[i]);
        if (first < 0) {
            (void)fprintf(stderr, "sh: fc: event not found: %s\n", argv[i]);
            return 1;
        }
        if (i + 1 < argc) {
            last = hist_resolve_spec(sh, argv[i + 1]);
            if (last < 0) {
                (void)fprintf(stderr, "sh: fc: event not found: %s\n", argv[i + 1]);
                return 1;
            }
        }
    }
    if (first > last) {
        int tmp = first;

        first = last;
        last = tmp;
        opt_r = !opt_r;
    }
    if (!opt_r) {
        for (int k = first; k <= last; ++k) {
            if (opt_n) (void)printf("\t%s\n", sh->history[k].line);
            else (void)printf("%d\t%s\n", sh->history[k].number, sh->history[k].line);
        }
    } else {
        for (int k = last; k >= first; --k) {
            if (opt_n) (void)printf("\t%s\n", sh->history[k].line);
            else (void)printf("%d\t%s\n", sh->history[k].number, sh->history[k].line);
        }
    }
    return fflush(stdout) == 0 ? 0 : 1;
}

/* ---------- Interactive VT100/Emacs Line Editor + Tab Completion ---------- */

struct ed_state {
    char *line;
    char *draft;
    char *kill;
    size_t cap;
    size_t len;
    size_t cur;
    size_t kill_len;
    int hist_idx; /* -1 == fresh/draft line */
};

static void ed_write(const struct psh_edit_io *io, const void *buf, size_t len)
{
    if (len > 0U && io->write_bytes != NULL) {
        (void)io->write_bytes(io->ctx, buf, len);
    }
}

static void ed_write_str(const struct psh_edit_io *io, const char *s)
{
    if (s != NULL) {
        ed_write(io, s, strlen(s));
    }
}

static void ed_redraw(const struct psh_edit_io *io, const char *prompt, const struct ed_state *ed)
{
    ed_write_str(io, "\r");
    ed_write_str(io, prompt);
    ed_write(io, ed->line, ed->len);
    ed_write_str(io, "\x1b[K");
    if (ed->cur < ed->len) {
        char seq[32];
        int n = snprintf(seq, sizeof(seq), "\x1b[%zuD", ed->len - ed->cur);

        if (n > 0) {
            ed_write(io, seq, (size_t)n);
        }
    }
}

static void ed_set_line(
    const struct psh_edit_io *io,
    const char *prompt,
    struct ed_state *ed,
    const char *text
)
{
    size_t tlen = strlen(text);

    if (tlen + 2U > ed->cap) {
        tlen = ed->cap > 2U ? (ed->cap - 2U) : 0U;
    }
    memcpy(ed->line, text, tlen);
    ed->line[tlen] = '\0';
    ed->len = tlen;
    ed->cur = tlen;
    ed_redraw(io, prompt, ed);
}

static void ed_insert_bytes(
    const struct psh_edit_io *io,
    const char *prompt,
    struct ed_state *ed,
    const char *bytes,
    size_t n
)
{
    if (n == 0U || ed->len + n + 2U > ed->cap) {
        return;
    }
    if (ed->cur == ed->len) {
        memcpy(ed->line + ed->len, bytes, n);
        ed->len += n;
        ed->cur = ed->len;
        ed->line[ed->len] = '\0';
        /* Fast path: simple append emits only the literal characters (zero ANSI escapes). */
        ed_write(io, bytes, n);
        return;
    }
    memmove(ed->line + ed->cur + n, ed->line + ed->cur, ed->len - ed->cur);
    memcpy(ed->line + ed->cur, bytes, n);
    ed->len += n;
    ed->cur += n;
    ed->line[ed->len] = '\0';
    ed_redraw(io, prompt, ed);
}

static void ed_save_kill(struct ed_state *ed, const char *src, size_t n)
{
    if (n == 0U) {
        return;
    }
    if (n >= ed->cap) {
        n = ed->cap - 1U;
    }
    memcpy(ed->kill, src, n);
    ed->kill[n] = '\0';
    ed->kill_len = n;
}

static bool ed_is_word_sep(char c)
{
    return c == ' ' || c == '\t' || c == ';' || c == '|' || c == '&'
        || c == '<' || c == '>' || c == '(' || c == ')' || c == '\'' || c == '"';
}

struct comp_acc {
    char *lcp;
    size_t lcp_len;
    size_t count;
    bool unique_is_dir;
};

static void comp_consider(struct comp_acc *acc, const char *cand, bool is_dir)
{
    if (acc->count == 0U) {
        acc->lcp = strdup(cand);
        if (acc->lcp == NULL) {
            return;
        }
        acc->lcp_len = strlen(cand);
        acc->unique_is_dir = is_dir;
        acc->count = 1U;
        return;
    }
    if (acc->count == 1U && strcmp(acc->lcp, cand) == 0) {
        return; /* deduplicate identical match (e.g. builtin + /bin command) */
    }
    size_t i = 0U;

    while (i < acc->lcp_len && cand[i] != '\0' && acc->lcp[i] == cand[i]) {
        ++i;
    }
    acc->lcp_len = i;
    acc->lcp[i] = '\0';
    acc->unique_is_dir = false;
    ++acc->count;
}

static void ed_complete_cmd(const struct psh_shell *sh, const char *prefix, size_t plen, struct comp_acc *acc)
{
    static const char *const builtins[] = {
        "true", "false", "exit", "return", "cd", "pwd", "echo", "export",
        "readonly", "unset", "set", "shift", "break", "continue", "umask",
        "eval", "exec", "command", "test", "read", "kill", "jobs",
        "fg", "bg", "wait", "trap", "getopts", "times", "type", "hash",
        "alias", "unalias", "history", "fc",
    };

    for (size_t i = 0U; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        if (strncmp(builtins[i], prefix, plen) == 0) {
            comp_consider(acc, builtins[i], false);
        }
    }
    const char *path = psh_var_get(sh, "PATH");

    if (path == NULL || path[0] == '\0') {
        path = "/bin:/usr/bin";
    }
    const char *p = path;
    char *dir_buf = (char *)malloc(256U);
    char *full_buf = (char *)malloc(512U);

    if (dir_buf == NULL || full_buf == NULL) {
        free(dir_buf);
        free(full_buf);
        return;
    }
    while (*p != '\0') {
        const char *col = strchr(p, ':');
        size_t dlen = col != NULL ? (size_t)(col - p) : strlen(p);

        if (dlen == 0U) {
            dir_buf[0] = '.';
            dir_buf[1] = '\0';
        } else if (dlen < 255U) {
            memcpy(dir_buf, p, dlen);
            dir_buf[dlen] = '\0';
        } else {
            dir_buf[0] = '\0';
        }
        if (dir_buf[0] != '\0') {
            DIR *dp = opendir(dir_buf);

            if (dp != NULL) {
                struct dirent *de;

                while ((de = readdir(dp)) != NULL) {
                    if (de->d_name[0] == '.') {
                        continue;
                    }
                    if (strncmp(de->d_name, prefix, plen) != 0) {
                        continue;
                    }
                    (void)snprintf(full_buf, 512U, "%s/%s", dir_buf, de->d_name);
                    struct stat st;

                    if (stat(full_buf, &st) == 0 && !S_ISDIR(st.st_mode) && access(full_buf, X_OK) == 0) {
                        comp_consider(acc, de->d_name, false);
                    }
                }
                (void)closedir(dp);
            }
        }
        if (col == NULL) {
            break;
        }
        p = col + 1;
    }
    free(dir_buf);
    free(full_buf);
}

static void ed_complete_path(const char *word, size_t wlen, struct comp_acc *acc, size_t *base_off_out)
{
    const char *sl = NULL;

    for (size_t i = wlen; i > 0U; --i) {
        if (word[i - 1U] == '/') {
            sl = word + i - 1U;
            break;
        }
    }
    size_t dir_len = sl != NULL ? (size_t)(sl - word + 1) : 0U;
    const char *base = word + dir_len;
    size_t blen = wlen - dir_len;
    char *dir_str = (char *)malloc(dir_len + 2U);
    char *full_buf = (char *)malloc(dir_len + 260U);

    *base_off_out = dir_len;
    if (dir_str == NULL || full_buf == NULL) {
        free(dir_str);
        free(full_buf);
        return;
    }
    if (dir_len == 0U) {
        dir_str[0] = '.';
        dir_str[1] = '\0';
    } else {
        memcpy(dir_str, word, dir_len);
        dir_str[dir_len] = '\0';
    }
    DIR *dp = opendir(dir_str);

    if (dp != NULL) {
        struct dirent *de;

        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                continue;
            }
            if (de->d_name[0] == '.' && (blen == 0U || base[0] != '.')) {
                continue;
            }
            if (strncmp(de->d_name, base, blen) != 0) {
                continue;
            }
            bool is_dir = false;
            struct stat st;

            if (dir_len == 0U) {
                (void)snprintf(full_buf, 260U, "%s", de->d_name);
            } else {
                (void)snprintf(full_buf, dir_len + 260U, "%s%s", dir_str, de->d_name);
            }
            if (stat(full_buf, &st) == 0 && S_ISDIR(st.st_mode)) {
                is_dir = true;
            }
            comp_consider(acc, de->d_name, is_dir);
        }
        (void)closedir(dp);
    }
    free(dir_str);
    free(full_buf);
}

static bool ed_in_quotes(const char *line, size_t cur)
{
    bool in_sq = false;
    bool in_dq = false;

    for (size_t i = 0U; i < cur; ++i) {
        char c = line[i];

        if (!in_sq && c == '\\' && i + 1U < cur) {
            ++i;
            continue;
        }
        if (!in_dq && c == '\'') {
            in_sq = !in_sq;
        } else if (!in_sq && c == '"') {
            in_dq = !in_dq;
        }
    }
    return in_sq || in_dq;
}

static void ed_do_tab_complete(
    const struct psh_shell *sh,
    const struct psh_edit_io *io,
    const char *prompt,
    struct ed_state *ed
)
{
    size_t wstart = ed->cur;

    while (wstart > 0U && !ed_is_word_sep(ed->line[wstart - 1U])) {
        --wstart;
    }
    size_t wlen = ed->cur - wstart;
    bool has_slash = false;

    for (size_t i = 0U; i < wlen; ++i) {
        if (ed->line[wstart + i] == '/') {
            has_slash = true;
            break;
        }
    }
    /* Command position if only whitespace or command separators precede wstart. */
    bool is_cmd_pos = true;
    size_t scan = wstart;

    while (scan > 0U && (ed->line[scan - 1U] == ' ' || ed->line[scan - 1U] == '\t')) {
        --scan;
    }
    if (scan > 0U) {
        char prev = ed->line[scan - 1U];

        if (prev != ';' && prev != '|' && prev != '&' && prev != '(') {
            is_cmd_pos = false;
        }
    }
    struct comp_acc acc = {0};
    size_t base_off = 0U;

    if (is_cmd_pos && !has_slash) {
        if (wlen > 0U) {
            ed_complete_cmd(sh, ed->line + wstart, wlen, &acc);
        }
    } else {
        ed_complete_path(ed->line + wstart, wlen, &acc, &base_off);
    }
    if (acc.count == 0U || acc.lcp == NULL) {
        free(acc.lcp);
        return;
    }
    size_t prefix_len = wlen - base_off;
    size_t ins_len = acc.lcp_len > prefix_len ? (acc.lcp_len - prefix_len) : 0U;
    size_t total_add = ins_len + (acc.count == 1U ? 1U : 0U);

    if (total_add > 0U && ed->len + total_add + 2U <= ed->cap) {
        if (ins_len > 0U) {
            ed_insert_bytes(io, prompt, ed, acc.lcp + prefix_len, ins_len);
        }
        if (acc.count == 1U) {
            char trail = acc.unique_is_dir ? '/' : ' ';

            ed_insert_bytes(io, prompt, ed, &trail, 1U);
        }
    }
    free(acc.lcp);
}

static void ed_hist_up(
    const struct psh_shell *sh,
    const struct psh_edit_io *io,
    const char *prompt,
    struct ed_state *ed
)
{
    if (sh->hist_count == 0U) {
        return;
    }
    if (ed->hist_idx < 0) {
        memcpy(ed->draft, ed->line, ed->len + 1U);
        ed->hist_idx = (int)sh->hist_count - 1;
    } else if (ed->hist_idx > 0) {
        --ed->hist_idx;
    } else {
        return;
    }
    ed_set_line(io, prompt, ed, sh->history[ed->hist_idx].line);
}

static void ed_hist_down(
    const struct psh_shell *sh,
    const struct psh_edit_io *io,
    const char *prompt,
    struct ed_state *ed
)
{
    if (ed->hist_idx < 0) {
        return;
    }
    if (ed->hist_idx + 1 < (int)sh->hist_count) {
        ++ed->hist_idx;
        ed_set_line(io, prompt, ed, sh->history[ed->hist_idx].line);
    } else {
        ed->hist_idx = -1;
        ed_set_line(io, prompt, ed, ed->draft);
    }
}

static void ed_backspace(const struct psh_edit_io *io, const char *prompt, struct ed_state *ed)
{
    if (ed->cur == 0U) {
        return;
    }
    if (ed->cur == ed->len) {
        --ed->len;
        --ed->cur;
        ed->line[ed->len] = '\0';
        ed_write(io, "\b \b", 3U);
        return;
    }
    memmove(ed->line + ed->cur - 1U, ed->line + ed->cur, ed->len - ed->cur);
    --ed->len;
    --ed->cur;
    ed->line[ed->len] = '\0';
    ed_redraw(io, prompt, ed);
}

static void ed_delete_char(const struct psh_edit_io *io, const char *prompt, struct ed_state *ed)
{
    if (ed->cur >= ed->len) {
        return;
    }
    memmove(ed->line + ed->cur, ed->line + ed->cur + 1U, ed->len - ed->cur - 1U);
    --ed->len;
    ed->line[ed->len] = '\0';
    ed_redraw(io, prompt, ed);
}

static int ed_next_byte(struct psh_shell *sh, const struct psh_edit_io *io, uint8_t *out)
{
    if (sh->tty_rx_pos < sh->tty_rx_len) {
        *out = sh->tty_rx_buf[sh->tty_rx_pos++];
        return 1;
    }
    if (io->read_chunk != NULL) {
        int n = io->read_chunk(io->ctx, sh->tty_rx_buf, sizeof(sh->tty_rx_buf));

        if (n <= 0) {
            return n;
        }
        sh->tty_rx_len = (size_t)n;
        sh->tty_rx_pos = 1U;
        *out = sh->tty_rx_buf[0];
        return 1;
    }
    return io->read_byte(io->ctx, out);
}

static int ed_handle_escape(
    struct psh_shell *sh,
    const struct psh_edit_io *io,
    const char *prompt,
    struct ed_state *ed
)
{
    uint8_t b1 = 0U;
    int r = ed_next_byte(sh, io, &b1);

    if (r <= 0) {
        return r;
    }
    if (b1 != '[' && b1 != 'O') {
        return 1;
    }
    uint8_t b2 = 0U;

    r = ed_next_byte(sh, io, &b2);
    if (r <= 0) {
        return r;
    }
    if (b1 == 'O') {
        if (b2 == 'A') ed_hist_up(sh, io, prompt, ed);
        else if (b2 == 'B') ed_hist_down(sh, io, prompt, ed);
        else if (b2 == 'C' && ed->cur < ed->len) { ++ed->cur; ed_write_str(io, "\x1b[C"); }
        else if (b2 == 'D' && ed->cur > 0U) { --ed->cur; ed_write_str(io, "\x1b[D"); }
        else if (b2 == 'H' && ed->cur > 0U) { ed->cur = 0U; ed_redraw(io, prompt, ed); }
        else if (b2 == 'F' && ed->cur < ed->len) { ed->cur = ed->len; ed_redraw(io, prompt, ed); }
        return 1;
    }
    /* CSI sequence: ESC [ ... */
    if (b2 == 'A') { ed_hist_up(sh, io, prompt, ed); return 1; }
    if (b2 == 'B') { ed_hist_down(sh, io, prompt, ed); return 1; }
    if (b2 == 'C') {
        if (ed->cur < ed->len) { ++ed->cur; ed_write_str(io, "\x1b[C"); }
        return 1;
    }
    if (b2 == 'D') {
        if (ed->cur > 0U) { --ed->cur; ed_write_str(io, "\x1b[D"); }
        return 1;
    }
    if (b2 == 'H') {
        if (ed->cur > 0U) { ed->cur = 0U; ed_redraw(io, prompt, ed); }
        return 1;
    }
    if (b2 == 'F') {
        if (ed->cur < ed->len) { ed->cur = ed->len; ed_redraw(io, prompt, ed); }
        return 1;
    }
    /* Parameterized CSI sequences like ESC[3~ (Delete), ESC[1~ (Home), ESC[4~ (End).
     * Accumulate full first decimal parameter so multi-digit keys (e.g. ESC[15~ F5) are ignored. */
    int param = 0;
    bool has_param = false;
    bool in_first = true;
    uint8_t cur = b2;

    while (cur >= 0x20U && cur <= 0x3fU) {
        if (in_first && cur >= '0' && cur <= '9') {
            has_param = true;
            if (param < 10000) {
                param = param * 10 + (int)(cur - '0');
            }
        } else {
            in_first = false;
        }
        r = ed_next_byte(sh, io, &cur);
        if (r <= 0) {
            return r;
        }
    }
    if (cur == '~' && has_param) {
        if (param == 3) ed_delete_char(io, prompt, ed);
        else if ((param == 1 || param == 7) && ed->cur > 0U) {
            ed->cur = 0U;
            ed_redraw(io, prompt, ed);
        } else if ((param == 4 || param == 8) && ed->cur < ed->len) {
            ed->cur = ed->len;
            ed_redraw(io, prompt, ed);
        }
    }
    return 1;
}

int psh_edit_line(
    struct psh_shell *sh,
    const char *prompt,
    char *buf,
    size_t cap,
    const struct psh_edit_io *io
)
{
    if (sh == NULL || buf == NULL || cap < 3U || io == NULL
        || (io->read_byte == NULL && io->read_chunk == NULL)) {
        return -1;
    }
    struct ed_state *ed = (struct ed_state *)calloc(1U, sizeof(*ed));

    if (ed == NULL) {
        return -1;
    }
    ed->line = (char *)calloc(1U, cap);
    ed->draft = (char *)calloc(1U, cap);
    ed->kill = (char *)calloc(1U, cap);
    ed->cap = cap;
    ed->hist_idx = -1;
    if (ed->line == NULL || ed->draft == NULL || ed->kill == NULL) {
        free(ed->line);
        free(ed->draft);
        free(ed->kill);
        free(ed);
        return -1;
    }

    int rc = 0;

    for (;;) {
        uint8_t ch = 0U;
        int r = ed_next_byte(sh, io, &ch);

        if (r < 0) {
            sh->tty_rx_pos = 0U;
            sh->tty_rx_len = 0U;
            rc = r; /* -2 EINTR or -1 error */
            break;
        }
        if (r == 0) {
            sh->tty_rx_pos = 0U;
            sh->tty_rx_len = 0U;
            if (ed->len == 0U) {
                rc = 0;
            } else {
                memcpy(buf, ed->line, ed->len);
                buf[ed->len] = '\n';
                buf[ed->len + 1U] = '\0';
                rc = (int)(ed->len + 1U);
            }
            break;
        }
        if (ch == '\r' || ch == '\n') {
            if (ed->cur < ed->len) {
                char seq[32];
                int n = snprintf(seq, sizeof(seq), "\x1b[%zuC", ed->len - ed->cur);

                if (n > 0) {
                    ed_write(io, seq, (size_t)n);
                }
            }
            ed_write(io, "\n", 1U);
            memcpy(buf, ed->line, ed->len);
            buf[ed->len] = '\n';
            buf[ed->len + 1U] = '\0';
            rc = (int)(ed->len + 1U);
            break;
        }
        if (ch == 0x03U) { /* Ctrl-C */
            sh->tty_rx_pos = 0U;
            sh->tty_rx_len = 0U;
            ed_write_str(io, "^C\n");
            rc = -3;
            break;
        }
        if (ch == 0x04U) { /* Ctrl-D */
            if (ed->len == 0U) {
                sh->tty_rx_pos = 0U;
                sh->tty_rx_len = 0U;
                rc = 0;
                break;
            }
            ed_delete_char(io, prompt, ed);
            continue;
        }
        if (ch == 0x7fU || ch == 0x08U) { /* DEL / Backspace / Ctrl-H */
            ed_backspace(io, prompt, ed);
            continue;
        }
        if (ch == '\t') {
            if (ed_in_quotes(ed->line, ed->cur)) {
                char c = '\t';

                ed_insert_bytes(io, prompt, ed, &c, 1U);
            } else {
                ed_do_tab_complete(sh, io, prompt, ed);
            }
            continue;
        }
        if (ch == 0x01U) { /* Ctrl-A: Home */
            if (ed->cur > 0U) { ed->cur = 0U; ed_redraw(io, prompt, ed); }
            continue;
        }
        if (ch == 0x05U) { /* Ctrl-E: End */
            if (ed->cur < ed->len) { ed->cur = ed->len; ed_redraw(io, prompt, ed); }
            continue;
        }
        if (ch == 0x02U) { /* Ctrl-B: Left */
            if (ed->cur > 0U) { --ed->cur; ed_write_str(io, "\x1b[D"); }
            continue;
        }
        if (ch == 0x06U) { /* Ctrl-F: Right */
            if (ed->cur < ed->len) { ++ed->cur; ed_write_str(io, "\x1b[C"); }
            continue;
        }
        if (ch == 0x10U) { /* Ctrl-P: History Up */
            ed_hist_up(sh, io, prompt, ed);
            continue;
        }
        if (ch == 0x0eU) { /* Ctrl-N: History Down */
            ed_hist_down(sh, io, prompt, ed);
            continue;
        }
        if (ch == 0x0bU) { /* Ctrl-K: Kill to end of line */
            if (ed->cur < ed->len) {
                ed_save_kill(ed, ed->line + ed->cur, ed->len - ed->cur);
                ed->len = ed->cur;
                ed->line[ed->len] = '\0';
                ed_redraw(io, prompt, ed);
            }
            continue;
        }
        if (ch == 0x15U) { /* Ctrl-U: Kill to start of line */
            if (ed->cur > 0U) {
                ed_save_kill(ed, ed->line, ed->cur);
                memmove(ed->line, ed->line + ed->cur, ed->len - ed->cur);
                ed->len -= ed->cur;
                ed->cur = 0U;
                ed->line[ed->len] = '\0';
                ed_redraw(io, prompt, ed);
            }
            continue;
        }
        if (ch == 0x17U) { /* Ctrl-W: Kill previous word */
            size_t end = ed->cur;
            size_t start = end;

            while (start > 0U && (ed->line[start - 1U] == ' ' || ed->line[start - 1U] == '\t')) {
                --start;
            }
            while (start > 0U && ed->line[start - 1U] != ' ' && ed->line[start - 1U] != '\t') {
                --start;
            }
            if (start < end) {
                ed_save_kill(ed, ed->line + start, end - start);
                memmove(ed->line + start, ed->line + end, ed->len - end);
                ed->len -= (end - start);
                ed->cur = start;
                ed->line[ed->len] = '\0';
                ed_redraw(io, prompt, ed);
            }
            continue;
        }
        if (ch == 0x19U) { /* Ctrl-Y: Yank */
            if (ed->kill_len > 0U) {
                ed_insert_bytes(io, prompt, ed, ed->kill, ed->kill_len);
            }
            continue;
        }
        if (ch == 0x0cU) { /* Ctrl-L: Clear screen & redraw */
            ed_write_str(io, "\x1b[2J\x1b[H");
            ed_redraw(io, prompt, ed);
            continue;
        }
        if (ch == 0x1bU) { /* ESC sequence */
            int er = ed_handle_escape(sh, io, prompt, ed);

            if (er < 0) {
                sh->tty_rx_pos = 0U;
                sh->tty_rx_len = 0U;
                rc = er;
                break;
            }
            continue;
        }
        if (ch >= 0x20U && ch <= 0x7eU) {
            char run[128];
            size_t rn = 0U;

            run[rn++] = (char)ch;
            /* Coalesce already-buffered printable characters into a single insert/write IPC. */
            while (rn < sizeof(run) && sh->tty_rx_pos < sh->tty_rx_len) {
                uint8_t nxt = sh->tty_rx_buf[sh->tty_rx_pos];

                if (nxt < 0x20U || nxt > 0x7eU) {
                    break;
                }
                if (ed->len + rn + 2U >= ed->cap) {
                    break;
                }
                run[rn++] = (char)nxt;
                ++sh->tty_rx_pos;
            }
            ed_insert_bytes(io, prompt, ed, run, rn);
        }
    }

    free(ed->line);
    free(ed->draft);
    free(ed->kill);
    free(ed);
    return rc;
}
