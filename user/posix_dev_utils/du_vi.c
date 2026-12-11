#include "user/posix_dev_utils/du_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <regex.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

enum {
    VI_KEY_ESC = 27,
    VI_KEY_UP = 1001,
    VI_KEY_DOWN = 1002,
    VI_KEY_RIGHT = 1003,
    VI_KEY_LEFT = 1004,
    VI_KEY_HOME = 1005,
    VI_KEY_END = 1006,
    VI_KEY_DEL = 1007,
    VI_KEY_EOF = -1,
    VI_MAX_COUNT = 1000000,
};

struct vi_sbuf {
    char *data;
    size_t len;
    size_t cap;
};

struct vi_line {
    char *text;
    bool gmark;
};

struct vi_state {
    struct vi_line *lines;
    size_t count;
    size_t cap;

    size_t cur_line; /* 0-based */
    size_t cur_col;  /* 0-based */
    size_t top_line; /* 0-based */

    char **undo_lines;
    size_t undo_count;
    size_t undo_line;
    size_t undo_col;
    bool has_undo;
    bool in_global;
    size_t gmark_scan_from;

    char **yank_lines;
    size_t yank_count;
    bool yank_linewise;

    size_t mark_line[26];
    size_t mark_col[26];
    bool mark_set[26];

    char search_pat[256];
    bool search_forward;
    bool has_search;

    char filename[256];
    char **files;
    size_t file_count;
    size_t file_idx;

    bool opt_number;
    bool opt_autoindent;
    bool opt_ignorecase;
    bool opt_readonly;
    int opt_tabstop;

    bool visual_mode;
    bool silent_mode;
    bool dirty;
    bool quit;
    int exit_code;

    bool raw_active;
    struct termios orig_tio;
    int rows;
    int cols;

    /* Small lookahead ring for ESC-sequence decoding. */
    unsigned char key_q[16];
    size_t key_q_head;
    size_t key_q_len;

    /* Last repeatable simple normal command (for '.'). */
    int last_cmd;
    int last_arg;
    int last_count;

    char status_msg[256];
};

/* ---------- Dynamic string buffer ---------- */

static bool vi_sb_reserve(struct vi_sbuf *sb, size_t extra)
{
    size_t need;
    size_t ncap;
    char *nb;

    if (extra > SIZE_MAX - sb->len - 1U) {
        return false;
    }
    need = sb->len + extra + 1U;
    if (need <= sb->cap) {
        return true;
    }
    ncap = sb->cap == 0U ? 64U : sb->cap * 2U;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    nb = (char *)realloc(sb->data, ncap);
    if (nb == NULL) {
        return false;
    }
    sb->data = nb;
    if (sb->len == 0U) {
        sb->data[0] = '\0';
    }
    sb->cap = ncap;
    return true;
}

static bool vi_sb_append_n(struct vi_sbuf *sb, const char *s, size_t n)
{
    if (!vi_sb_reserve(sb, n)) {
        return false;
    }
    if (n > 0U && s != NULL) {
        memcpy(sb->data + sb->len, s, n);
        sb->len += n;
    }
    sb->data[sb->len] = '\0';
    return true;
}

static bool vi_sb_append(struct vi_sbuf *sb, const char *s)
{
    return s != NULL ? vi_sb_append_n(sb, s, strlen(s)) : true;
}

static bool vi_sb_putc(struct vi_sbuf *sb, char c)
{
    return vi_sb_append_n(sb, &c, 1U);
}

static void vi_sb_free(struct vi_sbuf *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = 0U;
    sb->cap = 0U;
}

/* ---------- Line buffer helpers ---------- */

static void vi_free_str_array(char **arr, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        free(arr[i]);
    }
    free(arr);
}

static void vi_free_line_vec(struct vi_line *arr, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        free(arr[i].text);
    }
    free(arr);
}

static void vi_clear_buffer(struct vi_state *v)
{
    vi_free_line_vec(v->lines, v->count);
    v->lines = NULL;
    v->count = 0U;
    v->cap = 0U;
    v->cur_line = 0U;
    v->cur_col = 0U;
    v->top_line = 0U;
}

static bool vi_insert_line_marked(
    struct vi_state *v,
    size_t idx,
    const char *text,
    size_t len,
    bool gmark
)
{
    if (idx > v->count) {
        idx = v->count;
    }
    if (v->count >= v->cap) {
        size_t ncap = v->cap == 0U ? 16U : v->cap * 2U;
        struct vi_line *nl = (struct vi_line *)realloc(v->lines, ncap * sizeof(*nl));

        if (nl == NULL) {
            return false;
        }
        v->lines = nl;
        v->cap = ncap;
    }
    char *copy = du_strndup(text, len);

    if (copy == NULL) {
        return false;
    }
    if (idx < v->count) {
        memmove(&v->lines[idx + 1U], &v->lines[idx], (v->count - idx) * sizeof(*v->lines));
    }
    v->lines[idx] = (struct vi_line){.text = copy, .gmark = gmark};
    ++v->count;
    if (gmark && idx < v->gmark_scan_from) {
        v->gmark_scan_from = idx;
    }
    return true;
}

static bool vi_insert_line(struct vi_state *v, size_t idx, const char *text, size_t len)
{
    return vi_insert_line_marked(v, idx, text, len, false);
}

static void vi_delete_lines(struct vi_state *v, size_t start, size_t count)
{
    if (start >= v->count || count == 0U) {
        return;
    }
    if (count > v->count - start) {
        count = v->count - start;
    }
    for (size_t i = 0; i < count; ++i) {
        free(v->lines[start + i].text);
    }
    if (start + count < v->count) {
        memmove(
            &v->lines[start],
            &v->lines[start + count],
            (v->count - (start + count)) * sizeof(*v->lines)
        );
    }
    v->count -= count;
    if (start < v->gmark_scan_from) {
        v->gmark_scan_from = start;
    }
}

static void vi_clamp_cursor(struct vi_state *v, bool insert_mode)
{
    if (v->count == 0U) {
        v->cur_line = 0U;
        v->cur_col = 0U;
        return;
    }
    if (v->cur_line >= v->count) {
        v->cur_line = v->count - 1U;
    }
    size_t llen = strlen(v->lines[v->cur_line].text);

    if (insert_mode) {
        if (v->cur_col > llen) {
            v->cur_col = llen;
        }
    } else {
        if (llen == 0U) {
            v->cur_col = 0U;
        } else if (v->cur_col >= llen) {
            v->cur_col = llen - 1U;
        }
    }
}

static bool vi_ensure_nonempty(struct vi_state *v)
{
    if (v->count == 0U) {
        return vi_insert_line(v, 0U, "", 0U);
    }
    return true;
}

static void vi_save_undo(struct vi_state *v)
{
    char **snap = NULL;

    if (v->in_global) {
        return;
    }
    if (v->count > 0U) {
        snap = (char **)calloc(v->count, sizeof(*snap));
        if (snap == NULL) {
            return;
        }
        for (size_t i = 0; i < v->count; ++i) {
            snap[i] = du_strdup(v->lines[i].text);
            if (snap[i] == NULL) {
                vi_free_str_array(snap, i);
                return;
            }
        }
    }
    vi_free_str_array(v->undo_lines, v->undo_count);
    v->undo_lines = snap;
    v->undo_count = v->count;
    v->undo_line = v->cur_line;
    v->undo_col = v->cur_col;
    v->has_undo = true;
}

static bool vi_do_undo(struct vi_state *v)
{
    if (!v->has_undo) {
        (void)snprintf(v->status_msg, sizeof(v->status_msg), "Already at oldest change");
        return false;
    }
    struct vi_line *new_lines = NULL;

    if (v->undo_count > 0U) {
        new_lines = (struct vi_line *)calloc(v->undo_count, sizeof(*new_lines));
        if (new_lines == NULL) {
            return false;
        }
    }
    char **new_undo = NULL;

    if (v->count > 0U) {
        new_undo = (char **)calloc(v->count, sizeof(*new_undo));
        if (new_undo == NULL) {
            free(new_lines);
            return false;
        }
    }
    for (size_t i = 0; i < v->undo_count; ++i) {
        new_lines[i].text = v->undo_lines[i];
        new_lines[i].gmark = false;
    }
    for (size_t i = 0; i < v->count; ++i) {
        new_undo[i] = v->lines[i].text;
    }
    free(v->lines);
    free(v->undo_lines);

    size_t old_count = v->count;
    size_t old_line = v->cur_line;
    size_t old_col = v->cur_col;

    v->lines = new_lines;
    v->count = v->undo_count;
    v->cap = v->undo_count;
    v->cur_line = v->undo_line;
    v->cur_col = v->undo_col;

    v->undo_lines = new_undo;
    v->undo_count = old_count;
    v->undo_line = old_line;
    v->undo_col = old_col;
    v->dirty = true;
    vi_clamp_cursor(v, false);
    return true;
}

static void vi_set_yank_lines(struct vi_state *v, const struct vi_line *src, size_t n, bool linewise)
{
    char **copy = NULL;

    if (n > 0U) {
        copy = (char **)calloc(n, sizeof(*copy));
        if (copy == NULL) {
            return;
        }
        for (size_t i = 0; i < n; ++i) {
            copy[i] = du_strdup(src[i].text);
            if (copy[i] == NULL) {
                vi_free_str_array(copy, i);
                return;
            }
        }
    }
    vi_free_str_array(v->yank_lines, v->yank_count);
    v->yank_lines = copy;
    v->yank_count = n;
    v->yank_linewise = linewise;
}

static void vi_set_yank_str(struct vi_state *v, const char *s, size_t len, bool linewise)
{
    char *one = du_strndup(s, len);

    if (one == NULL) {
        return;
    }
    char **arr = (char **)malloc(sizeof(char *));

    if (arr == NULL) {
        free(one);
        return;
    }
    arr[0] = one;
    vi_free_str_array(v->yank_lines, v->yank_count);
    v->yank_lines = arr;
    v->yank_count = 1U;
    v->yank_linewise = linewise;
}

/* ---------- File I/O ---------- */

static bool vi_load_file(struct vi_state *v, const char *path)
{
    FILE *fp;
    char *line = NULL;
    size_t cap = 0U;
    size_t len = 0U;

    vi_clear_buffer(v);
    memset(v->mark_set, 0, sizeof(v->mark_set));
    if (path != NULL && path[0] != '\0') {
        (void)snprintf(v->filename, sizeof(v->filename), "%s", path);
    } else {
        v->filename[0] = '\0';
    }
    v->dirty = false;
    v->has_undo = false;
    if (v->filename[0] == '\0') {
        return true;
    }
    fp = fopen(v->filename, "r");
    if (fp == NULL) {
        if (errno == ENOENT) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "\"%s\" [New File]", v->filename);
            return true;
        }
        (void)snprintf(
            v->status_msg, sizeof(v->status_msg), "\"%s\" %s", v->filename, strerror(errno)
        );
        return false;
    }
    for (;;) {
        int r = du_read_line(fp, &line, &cap, &len);

        if (r <= 0) {
            break;
        }
        if (len > 0U && line[len - 1U] == '\n') {
            line[--len] = '\0';
        }
        if (!vi_insert_line(v, v->count, line, len)) {
            free(line);
            (void)fclose(fp);
            return false;
        }
    }
    free(line);
    (void)fclose(fp);
    (void)snprintf(
        v->status_msg, sizeof(v->status_msg), "\"%s\" %zuL", v->filename, v->count
    );
    return true;
}

static bool vi_write_range(
    struct vi_state *v,
    const char *path,
    size_t start_idx,
    size_t end_idx,
    bool force,
    bool full_file
)
{
    const char *target = (path != NULL && path[0] != '\0') ? path : v->filename;
    FILE *fp;
    size_t bytes = 0U;
    size_t lines_written = 0U;

    if (target[0] == '\0') {
        (void)snprintf(v->status_msg, sizeof(v->status_msg), "No file name");
        return false;
    }
    if (v->opt_readonly && !force && strcmp(target, v->filename) == 0) {
        (void)snprintf(v->status_msg, sizeof(v->status_msg), "File is read-only (add ! to override)");
        return false;
    }
    fp = fopen(target, "w");
    if (fp == NULL) {
        (void)snprintf(v->status_msg, sizeof(v->status_msg), "\"%s\" %s", target, strerror(errno));
        return false;
    }
    if (v->count > 0U && start_idx < v->count) {
        if (end_idx >= v->count) {
            end_idx = v->count - 1U;
        }
        for (size_t i = start_idx; i <= end_idx; ++i) {
            size_t len = strlen(v->lines[i].text);

            if (len > 0U && fwrite(v->lines[i].text, 1U, len, fp) != len) {
                (void)fclose(fp);
                (void)snprintf(v->status_msg, sizeof(v->status_msg), "Write error");
                return false;
            }
            if (fputc('\n', fp) == EOF) {
                (void)fclose(fp);
                (void)snprintf(v->status_msg, sizeof(v->status_msg), "Write error");
                return false;
            }
            bytes += len + 1U;
            ++lines_written;
        }
    }
    if (fclose(fp) != 0) {
        (void)snprintf(v->status_msg, sizeof(v->status_msg), "Write error");
        return false;
    }
    if (v->filename[0] == '\0' && path != NULL && path[0] != '\0') {
        (void)snprintf(v->filename, sizeof(v->filename), "%s", path);
    }
    if (full_file) {
        v->dirty = false;
    }
    (void)snprintf(
        v->status_msg, sizeof(v->status_msg), "\"%s\" %zuL, %zuB written",
        target, lines_written, bytes
    );
    return true;
}

/* ---------- Regex Search & Substitution ---------- */

static bool vi_search_regex(
    struct vi_state *v,
    const char *pat,
    bool forward,
    size_t start_line,
    size_t *found_line,
    size_t *found_col
)
{
    regex_t rx;
    int cflags = v->opt_ignorecase ? REG_ICASE : 0;

    if (pat == NULL || pat[0] == '\0') {
        if (!v->has_search) {
            return false;
        }
        pat = v->search_pat;
    } else {
        (void)snprintf(v->search_pat, sizeof(v->search_pat), "%s", pat);
        v->has_search = true;
    }
    if (v->count == 0U) {
        return false;
    }
    if (regcomp(&rx, pat, cflags) != 0) {
        (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid pattern");
        return false;
    }
    for (size_t step = 1U; step <= v->count; ++step) {
        size_t idx = forward
            ? ((start_line + step) % v->count)
            : ((start_line + v->count - (step % v->count)) % v->count);
        regmatch_t m;

        if (regexec(&rx, v->lines[idx].text, 1U, &m, 0) == 0) {
            regfree(&rx);
            if (found_line != NULL) {
                *found_line = idx;
            }
            if (found_col != NULL) {
                *found_col = m.rm_so >= 0 ? (size_t)m.rm_so : 0U;
            }
            return true;
        }
    }
    regfree(&rx);
    (void)snprintf(v->status_msg, sizeof(v->status_msg), "Pattern not found: %s", pat);
    return false;
}

static bool vi_subst_line(
    const regex_t *rx,
    const char *line,
    const char *repl,
    bool global,
    char **out_str,
    bool *matched_out
)
{
    struct vi_sbuf sb = {0};
    const char *p = line;
    regmatch_t pm[10];
    bool matched = false;
    int eflags = 0;

    *out_str = NULL;
    *matched_out = false;
    for (;;) {
        if (regexec(rx, p, 10U, pm, eflags) != 0) {
            if (!vi_sb_append(&sb, p)) {
                vi_sb_free(&sb);
                return false;
            }
            break;
        }
        matched = true;
        if (pm[0].rm_so > 0) {
            if (!vi_sb_append_n(&sb, p, (size_t)pm[0].rm_so)) {
                vi_sb_free(&sb);
                return false;
            }
        }
        for (const char *r = repl; *r != '\0'; ++r) {
            if (*r == '&') {
                if (!vi_sb_append_n(&sb, p + pm[0].rm_so, (size_t)(pm[0].rm_eo - pm[0].rm_so))) {
                    vi_sb_free(&sb);
                    return false;
                }
            } else if (*r == '\\' && r[1] != '\0') {
                ++r;
                if (*r == 'n') {
                    if (!vi_sb_putc(&sb, '\n')) {
                        vi_sb_free(&sb);
                        return false;
                    }
                } else if (*r >= '0' && *r <= '9') {
                    int g = *r - '0';

                    if (pm[g].rm_so >= 0 && pm[g].rm_eo >= pm[g].rm_so) {
                        if (!vi_sb_append_n(
                                &sb, p + pm[g].rm_so, (size_t)(pm[g].rm_eo - pm[g].rm_so)
                            )) {
                            vi_sb_free(&sb);
                            return false;
                        }
                    }
                } else {
                    if (!vi_sb_putc(&sb, *r)) {
                        vi_sb_free(&sb);
                        return false;
                    }
                }
            } else {
                if (!vi_sb_putc(&sb, *r)) {
                    vi_sb_free(&sb);
                    return false;
                }
            }
        }
        p += pm[0].rm_eo;
        eflags = REG_NOTBOL;
        if (!global) {
            if (!vi_sb_append(&sb, p)) {
                vi_sb_free(&sb);
                return false;
            }
            break;
        }
        if (pm[0].rm_so == pm[0].rm_eo) {
            if (*p == '\0') {
                break;
            }
            if (!vi_sb_putc(&sb, *p++)) {
                vi_sb_free(&sb);
                return false;
            }
        }
    }
    *matched_out = matched;
    *out_str = sb.data != NULL ? sb.data : du_strdup("");
    return *out_str != NULL;
}

/* ---------- Terminal Raw Mode & Rendering ---------- */

static void vi_term_write_all(const char *buf, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t n = write(STDOUT_FILENO, buf + off, len - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        off += (size_t)n;
    }
}

static void vi_term_enter_raw(struct vi_state *v)
{
    struct termios raw;

    if (v->raw_active || !isatty(STDIN_FILENO)) {
        return;
    }
    if (tcgetattr(STDIN_FILENO, &v->orig_tio) != 0) {
        return;
    }
    raw = v->orig_tio;
    raw.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
        v->raw_active = true;
    }
}

static void vi_term_leave_raw(struct vi_state *v)
{
    if (!v->raw_active) {
        return;
    }
    (void)tcsetattr(STDIN_FILENO, TCSADRAIN, &v->orig_tio);
    v->raw_active = false;
}

static void vi_update_winsize(struct vi_state *v)
{
    struct winsize ws;

    memset(&ws, 0, sizeof(ws));
    if (isatty(STDOUT_FILENO) && ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0
        && ws.ws_row >= 4 && ws.ws_col >= 20) {
        v->rows = (int)ws.ws_row;
        v->cols = (int)ws.ws_col;
    } else {
        v->rows = 24;
        v->cols = 80;
    }
}

static void vi_render(struct vi_state *v, const char *cmdline)
{
    struct vi_sbuf sb = {0};
    char esc[64];
    int text_rows;
    int num_w = 0;

    vi_update_winsize(v);
    text_rows = v->rows - 1;
    if (text_rows < 1) {
        text_rows = 1;
    }
    if (v->cur_line < v->top_line) {
        v->top_line = v->cur_line;
    } else if (v->cur_line >= v->top_line + (size_t)text_rows) {
        v->top_line = v->cur_line - (size_t)text_rows + 1U;
    }
    if (v->opt_number) {
        num_w = 6;
    }

    (void)vi_sb_append(&sb, "\033[H");
    for (int r = 0; r < text_rows; ++r) {
        size_t idx = v->top_line + (size_t)r;

        if (idx < v->count) {
            if (v->opt_number) {
                (void)snprintf(esc, sizeof(esc), "%5zu ", idx + 1U);
                (void)vi_sb_append(&sb, esc);
            }
            const char *line = v->lines[idx].text;
            size_t llen = strlen(line);
            int max_chars = v->cols - num_w;

            if (max_chars < 1) {
                max_chars = 1;
            }
            for (size_t c = 0; c < llen && (int)c < max_chars; ++c) {
                unsigned char ch = (unsigned char)line[c];

                if (ch == '\t') {
                    (void)vi_sb_putc(&sb, ' ');
                } else if (ch < 32U || ch == 127U) {
                    (void)vi_sb_putc(&sb, '?');
                } else {
                    (void)vi_sb_putc(&sb, (char)ch);
                }
            }
        } else {
            (void)vi_sb_putc(&sb, '~');
        }
        (void)vi_sb_append(&sb, "\033[K\r\n");
    }

    if (cmdline != NULL) {
        size_t clen = strlen(cmdline);

        if ((int)clen >= v->cols) {
            clen = (size_t)(v->cols - 1);
        }
        (void)vi_sb_append_n(&sb, cmdline, clen);
        (void)vi_sb_append(&sb, "\033[K");
        (void)snprintf(esc, sizeof(esc), "\033[%d;%dH", v->rows, (int)clen + 1);
        (void)vi_sb_append(&sb, esc);
    } else {
        size_t mlen = strlen(v->status_msg);

        if ((int)mlen >= v->cols) {
            mlen = (size_t)(v->cols - 1);
        }
        if (mlen > 0U) {
            (void)vi_sb_append_n(&sb, v->status_msg, mlen);
        }
        (void)vi_sb_append(&sb, "\033[K");
        int crow = (int)(v->cur_line - v->top_line) + 1;
        int ccol = num_w + (int)v->cur_col + 1;

        if (crow < 1) crow = 1;
        if (crow > text_rows) crow = text_rows;
        if (ccol < 1) ccol = 1;
        if (ccol > v->cols) ccol = v->cols;
        (void)snprintf(esc, sizeof(esc), "\033[%d;%dH", crow, ccol);
        (void)vi_sb_append(&sb, esc);
    }

    if (sb.data != NULL) {
        vi_term_write_all(sb.data, sb.len);
    }
    vi_sb_free(&sb);
}

static void vi_key_push(struct vi_state *v, unsigned char ch)
{
    if (v->key_q_len >= sizeof(v->key_q)) {
        return;
    }
    size_t tail = (v->key_q_head + v->key_q_len) % sizeof(v->key_q);

    v->key_q[tail] = ch;
    ++v->key_q_len;
}

static int vi_read_byte(struct vi_state *v, int timeout_ms)
{
    if (v->key_q_len > 0U) {
        unsigned char ch = v->key_q[v->key_q_head];

        v->key_q_head = (v->key_q_head + 1U) % sizeof(v->key_q);
        --v->key_q_len;
        return (int)ch;
    }
    if (timeout_ms >= 0) {
        struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1U, timeout_ms);

        if (pr <= 0) {
            return VI_KEY_EOF;
        }
    }
    for (;;) {
        unsigned char ch = 0U;
        ssize_t n = read(STDIN_FILENO, &ch, 1U);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return VI_KEY_EOF;
        }
        if (n == 0) {
            return VI_KEY_EOF;
        }
        return (int)ch;
    }
}

static int vi_read_key(struct vi_state *v)
{
    int ch = vi_read_byte(v, -1);

    if (ch != VI_KEY_ESC) {
        return ch;
    }
    int b1 = vi_read_byte(v, 50);

    if (b1 == VI_KEY_EOF) {
        return VI_KEY_ESC;
    }
    if (b1 != '[') {
        vi_key_push(v, (unsigned char)b1);
        return VI_KEY_ESC;
    }
    int b2 = vi_read_byte(v, 50);

    if (b2 == VI_KEY_EOF) {
        vi_key_push(v, (unsigned char)'[');
        return VI_KEY_ESC;
    }
    switch (b2) {
    case 'A':
        return VI_KEY_UP;
    case 'B':
        return VI_KEY_DOWN;
    case 'C':
        return VI_KEY_RIGHT;
    case 'D':
        return VI_KEY_LEFT;
    case 'H':
        return VI_KEY_HOME;
    case 'F':
        return VI_KEY_END;
    default:
        if (b2 >= 0x20 && b2 <= 0x3F) {
            int code = (b2 >= '0' && b2 <= '9') ? (b2 - '0') : -1;
            bool simple_num = (b2 >= '0' && b2 <= '9');
            int bnext = vi_read_byte(v, 50);

            while (bnext >= 0x20 && bnext <= 0x3F) {
                if (simple_num && bnext >= '0' && bnext <= '9') {
                    if (code < 1000) {
                        code = code * 10 + (bnext - '0');
                    }
                } else {
                    simple_num = false;
                }
                bnext = vi_read_byte(v, 50);
            }
            if (simple_num && bnext == '~') {
                if (code == 3) return VI_KEY_DEL;
                if (code == 1 || code == 7) return VI_KEY_HOME;
                if (code == 4 || code == 8) return VI_KEY_END;
            }
            return 0; /* Consume remaining CSI sequence cleanly without mutating text. */
        }
        return 0;
    }
}

/* ---------- Ex Command Parser & Execution ---------- */

static const char *vi_skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    return p;
}

static bool vi_parse_single_addr(
    struct vi_state *v,
    const char **pp,
    long *addr_out,
    bool *has_addr_out
)
{
    const char *p = vi_skip_ws(*pp);
    long base = 0;
    bool has = false;

    if (*p == '.') {
        base = v->count > 0U ? (long)(v->cur_line + 1U) : 0;
        has = true;
        ++p;
    } else if (*p == '$') {
        base = (long)v->count;
        has = true;
        ++p;
    } else if (isdigit((unsigned char)*p)) {
        base = 0;
        while (isdigit((unsigned char)*p)) {
            long digit = (long)(*p - '0');

            if (base > (LONG_MAX - digit) / 10L) {
                (void)snprintf(v->status_msg, sizeof(v->status_msg), "Address overflow");
                return false;
            }
            base = base * 10L + digit;
            ++p;
        }
        has = true;
    } else if (*p == '\'' && p[1] >= 'a' && p[1] <= 'z') {
        int mi = p[1] - 'a';

        if (!v->mark_set[mi] || v->mark_line[mi] >= v->count) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Mark not set");
            return false;
        }
        base = (long)(v->mark_line[mi] + 1U);
        has = true;
        p += 2;
    } else if (*p == '/' || *p == '?') {
        char delim = *p++;
        const char *start = p;

        while (*p != '\0' && *p != delim) {
            if (*p == '\\' && p[1] != '\0') {
                p += 2;
            } else {
                ++p;
            }
        }
        char *pat = du_strndup(start, (size_t)(p - start));

        if (*p == delim) {
            ++p;
        }
        size_t fl = 0U;
        bool ok = pat != NULL && vi_search_regex(v, pat, delim == '/', v->cur_line, &fl, NULL);

        free(pat);
        if (!ok) {
            return false;
        }
        base = (long)(fl + 1U);
        has = true;
    } else if (*p == '+' || *p == '-') {
        base = v->count > 0U ? (long)(v->cur_line + 1U) : 0;
        has = true;
    }

    while (has && (*p == '+' || *p == '-')) {
        int sign = (*p == '+') ? 1 : -1;
        long delta = 0;

        ++p;
        if (isdigit((unsigned char)*p)) {
            while (isdigit((unsigned char)*p)) {
                long digit = (long)(*p - '0');

                if (delta > (LONG_MAX - digit) / 10L) {
                    (void)snprintf(v->status_msg, sizeof(v->status_msg), "Address overflow");
                    return false;
                }
                delta = delta * 10L + digit;
                ++p;
            }
        } else {
            delta = 1;
        }
        if (sign > 0) {
            if (base > LONG_MAX - delta) {
                (void)snprintf(v->status_msg, sizeof(v->status_msg), "Address overflow");
                return false;
            }
            base += delta;
        } else {
            if (base < LONG_MIN + delta) {
                (void)snprintf(v->status_msg, sizeof(v->status_msg), "Address overflow");
                return false;
            }
            base -= delta;
        }
    }

    *pp = p;
    *addr_out = base;
    *has_addr_out = has;
    return true;
}

static bool vi_exec_ex_cmd(struct vi_state *v, const char *cmdline, FILE *in_fp);

static bool vi_ex_read_insert_block(struct vi_state *v, size_t insert_at, FILE *in_fp)
{
    char *line = NULL;
    size_t cap = 0U;
    size_t len = 0U;
    size_t pos = insert_at;

    if (in_fp == NULL) {
        return true;
    }
    for (;;) {
        int r = du_read_line(in_fp, &line, &cap, &len);

        if (r <= 0) {
            break;
        }
        if (len > 0U && line[len - 1U] == '\n') {
            line[--len] = '\0';
        }
        if (len == 1U && line[0] == '.') {
            break;
        }
        if (!vi_insert_line(v, pos, line, len)) {
            free(line);
            return false;
        }
        v->cur_line = pos;
        ++pos;
        v->dirty = true;
    }
    free(line);
    return true;
}

static bool vi_ex_shell(struct vi_state *v, const char *cmd)
{
    bool was_raw = v->raw_active;
    pid_t pid;
    int st = 0;

    if (was_raw) {
        vi_term_leave_raw(v);
        vi_term_write_all("\r\n", 2U);
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid == 0) {
        (void)execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
    }
    if (was_raw) {
        vi_term_enter_raw(v);
    }
    return pid > 0;
}

static void vi_ex_print_line(const struct vi_state *v, size_t idx, bool show_num, bool list_mode)
{
    const char *s = v->lines[idx].text;

    if (show_num) {
        (void)printf("%6zu\t", idx + 1U);
    }
    if (!list_mode) {
        (void)printf("%s\n", s);
        return;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        if (*p == '\t') {
            (void)fputs("\\t", stdout);
        } else if (*p == '\\') {
            (void)fputs("\\\\", stdout);
        } else if ((unsigned char)*p < 32U || (unsigned char)*p == 127U) {
            (void)printf("\\%03o", (unsigned char)*p);
        } else {
            (void)fputc(*p, stdout);
        }
    }
    (void)fputs("$\n", stdout);
}

static bool vi_exec_ex_cmd(struct vi_state *v, const char *cmdline, FILE *in_fp)
{
    const char *p = vi_skip_ws(cmdline);
    long raw_addr1 = 0;
    long raw_addr2 = 0;
    int addr_count = 0;

    while (*p == ':') {
        ++p;
    }
    p = vi_skip_ws(p);
    if (*p == '\0' || *p == '"') {
        return true;
    }

    if (*p == '%') {
        raw_addr1 = v->count > 0U ? 1 : 0;
        raw_addr2 = (long)v->count;
        addr_count = 2;
        ++p;
    } else {
        bool has1 = false;

        if (!vi_parse_single_addr(v, &p, &raw_addr1, &has1)) {
            return false;
        }
        if (has1) {
            addr_count = 1;
            raw_addr2 = raw_addr1;
            p = vi_skip_ws(p);
            if (*p == ',' || *p == ';') {
                char sep = *p++;

                if (sep == ';') {
                    if (raw_addr1 < 1 || (size_t)raw_addr1 > v->count) {
                        (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid address");
                        return false;
                    }
                    v->cur_line = (size_t)(raw_addr1 - 1);
                }
                bool has2 = false;

                if (!vi_parse_single_addr(v, &p, &raw_addr2, &has2)) {
                    return false;
                }
                if (has2) {
                    addr_count = 2;
                }
            }
        }
    }

    p = vi_skip_ws(p);

    /* Bare address: validate and move cursor to line. */
    if (*p == '\0') {
        if (addr_count > 0) {
            if (raw_addr2 < 0 || (size_t)raw_addr2 > v->count) {
                (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid address");
                return false;
            }
            if (v->count > 0U) {
                v->cur_line = raw_addr2 > 0 ? (size_t)(raw_addr2 - 1) : 0U;
                vi_clamp_cursor(v, false);
                if (!v->visual_mode && !v->silent_mode) {
                    vi_ex_print_line(v, v->cur_line, v->opt_number, false);
                }
            }
        }
        return true;
    }

    if (*p == '!') {
        return vi_ex_shell(v, p + 1);
    }
    if (*p == '=') {
        if (addr_count > 0 && (raw_addr2 < 0 || (size_t)raw_addr2 > v->count)) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid address");
            return false;
        }
        long val = addr_count > 0 ? raw_addr2 : (long)v->count;

        if (!v->visual_mode) {
            (void)printf("%ld\n", val);
        } else {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "%ld", val);
        }
        return true;
    }

    /* Extract alphabetic command word. */
    char cmd[32];
    size_t clen = 0U;

    while (isalpha((unsigned char)*p) && clen + 1U < sizeof(cmd)) {
        cmd[clen++] = *p++;
    }
    cmd[clen] = '\0';
    bool force = false;

    if (*p == '!' && strcmp(cmd, "s") != 0 && strcmp(cmd, "substitute") != 0
        && strcmp(cmd, "g") != 0 && strcmp(cmd, "global") != 0
        && strcmp(cmd, "v") != 0 && strcmp(cmd, "vglobal") != 0) {
        force = true;
        ++p;
    }

    bool allows_zero = strcmp(cmd, "a") == 0 || strcmp(cmd, "append") == 0
        || strcmp(cmd, "i") == 0 || strcmp(cmd, "insert") == 0
        || strcmp(cmd, "pu") == 0 || strcmp(cmd, "put") == 0
        || strcmp(cmd, "r") == 0 || strcmp(cmd, "read") == 0;

    /* Strict range validation (preserve raw_addr1/raw_addr2 for 0a, 0pu, 0r!). */
    size_t r1 = v->count > 0U ? v->cur_line : 0U;
    size_t r2 = r1;

    if (addr_count > 0) {
        if (
            raw_addr1 < 0 || raw_addr2 < 0
            || (size_t)raw_addr1 > v->count || (size_t)raw_addr2 > v->count
            || raw_addr1 > raw_addr2
        ) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid address range");
            return false;
        }
        if (!allows_zero && v->count > 0U && (raw_addr1 == 0 || raw_addr2 == 0)) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid address");
            return false;
        }
        r1 = raw_addr1 > 0 ? (size_t)(raw_addr1 - 1) : 0U;
        r2 = raw_addr2 > 0 ? (size_t)(raw_addr2 - 1) : 0U;
    }

    if (strcmp(cmd, "q") == 0 || strcmp(cmd, "quit") == 0) {
        if (v->dirty && !force) {
            (void)snprintf(
                v->status_msg, sizeof(v->status_msg),
                "No write since last change (add ! to override)"
            );
            return false;
        }
        v->quit = true;
        return true;
    }
    if (strcmp(cmd, "w") == 0 || strcmp(cmd, "write") == 0) {
        const char *arg = vi_skip_ws(p);
        size_t ws = addr_count > 0 ? r1 : 0U;
        size_t we = addr_count > 0 ? r2 : (v->count > 0U ? v->count - 1U : 0U);
        bool full = (addr_count == 0) || (ws == 0U && (v->count == 0U || we == v->count - 1U));

        return vi_write_range(v, arg, ws, we, force, full);
    }
    if (strcmp(cmd, "wq") == 0 || strcmp(cmd, "x") == 0 || strcmp(cmd, "xit") == 0) {
        const char *arg = vi_skip_ws(p);
        bool need_write = (strcmp(cmd, "wq") == 0) || v->dirty || arg[0] != '\0';

        if (need_write) {
            if (!vi_write_range(
                    v, arg, 0U, v->count > 0U ? v->count - 1U : 0U, force, true
                )) {
                return false;
            }
        }
        v->quit = true;
        return true;
    }
    if (strcmp(cmd, "e") == 0 || strcmp(cmd, "edit") == 0) {
        const char *arg = vi_skip_ws(p);

        if (v->dirty && !force) {
            (void)snprintf(
                v->status_msg, sizeof(v->status_msg),
                "No write since last change (add ! to override)"
            );
            return false;
        }
        return vi_load_file(v, arg[0] != '\0' ? arg : v->filename);
    }
    if (strcmp(cmd, "f") == 0 || strcmp(cmd, "file") == 0) {
        const char *arg = vi_skip_ws(p);

        if (arg[0] != '\0') {
            (void)snprintf(v->filename, sizeof(v->filename), "%s", arg);
        }
        (void)snprintf(
            v->status_msg, sizeof(v->status_msg), "\"%s\"%s %zu lines",
            v->filename[0] != '\0' ? v->filename : "[No Name]",
            v->dirty ? " [Modified]" : "",
            v->count
        );
        if (!v->visual_mode && !v->silent_mode) {
            (void)printf("%s\n", v->status_msg);
        }
        return true;
    }
    if (strcmp(cmd, "next") == 0
        || (strcmp(cmd, "n") == 0 && addr_count == 0 && v->file_count > 1U && v->visual_mode)) {
        if (v->dirty && !force) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "No write since last change");
            return false;
        }
        if (v->file_idx + 1U >= v->file_count) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "No more files to edit");
            return false;
        }
        ++v->file_idx;
        return vi_load_file(v, v->files[v->file_idx]);
    }
    if (strcmp(cmd, "rew") == 0 || strcmp(cmd, "rewind") == 0) {
        if (v->dirty && !force) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "No write since last change");
            return false;
        }
        if (v->file_count == 0U) {
            return true;
        }
        v->file_idx = 0U;
        return vi_load_file(v, v->files[0]);
    }
    if (strcmp(cmd, "args") == 0) {
        struct vi_sbuf sb = {0};

        for (size_t i = 0; i < v->file_count; ++i) {
            if (i > 0U) (void)vi_sb_putc(&sb, ' ');
            if (i == v->file_idx) (void)vi_sb_putc(&sb, '[');
            (void)vi_sb_append(&sb, v->files[i]);
            if (i == v->file_idx) (void)vi_sb_putc(&sb, ']');
        }
        (void)snprintf(
            v->status_msg, sizeof(v->status_msg), "%s", sb.data != NULL ? sb.data : ""
        );
        if (!v->visual_mode && !v->silent_mode) {
            (void)printf("%s\n", v->status_msg);
        }
        vi_sb_free(&sb);
        return true;
    }
    if (strcmp(cmd, "p") == 0 || strcmp(cmd, "print") == 0
        || strcmp(cmd, "l") == 0 || strcmp(cmd, "list") == 0
        || strcmp(cmd, "n") == 0 || strcmp(cmd, "number") == 0) {
        bool num = v->opt_number || strcmp(cmd, "n") == 0 || strcmp(cmd, "number") == 0;
        bool lst = strcmp(cmd, "l") == 0 || strcmp(cmd, "list") == 0;

        if (v->count == 0U) {
            return true;
        }
        for (size_t i = r1; i <= r2; ++i) {
            vi_ex_print_line(v, i, num, lst);
            v->cur_line = i;
        }
        return true;
    }
    if (strcmp(cmd, "a") == 0 || strcmp(cmd, "append") == 0) {
        size_t pos = (v->count == 0U || (addr_count > 0 && raw_addr2 == 0)) ? 0U : (r2 + 1U);

        vi_save_undo(v);
        return vi_ex_read_insert_block(v, pos, in_fp);
    }
    if (strcmp(cmd, "i") == 0 || strcmp(cmd, "insert") == 0) {
        size_t pos = (v->count == 0U || (addr_count > 0 && raw_addr1 == 0)) ? 0U : r1;

        vi_save_undo(v);
        return vi_ex_read_insert_block(v, pos, in_fp);
    }
    if (strcmp(cmd, "c") == 0 || strcmp(cmd, "change") == 0) {
        vi_save_undo(v);
        if (v->count > 0U) {
            vi_set_yank_lines(v, &v->lines[r1], r2 - r1 + 1U, true);
            vi_delete_lines(v, r1, r2 - r1 + 1U);
            v->dirty = true;
        }
        return vi_ex_read_insert_block(v, r1, in_fp);
    }
    if (strcmp(cmd, "d") == 0 || strcmp(cmd, "delete") == 0) {
        if (v->count == 0U) {
            return true;
        }
        vi_save_undo(v);
        vi_set_yank_lines(v, &v->lines[r1], r2 - r1 + 1U, true);
        vi_delete_lines(v, r1, r2 - r1 + 1U);
        v->cur_line = r1;
        vi_clamp_cursor(v, false);
        v->dirty = true;
        return true;
    }
    if (strcmp(cmd, "y") == 0 || strcmp(cmd, "yank") == 0) {
        if (v->count == 0U) {
            return true;
        }
        vi_set_yank_lines(v, &v->lines[r1], r2 - r1 + 1U, true);
        return true;
    }
    if (strcmp(cmd, "pu") == 0 || strcmp(cmd, "put") == 0) {
        if (v->yank_count == 0U) {
            return true;
        }
        size_t pos = (v->count == 0U || (addr_count > 0 && raw_addr2 == 0)) ? 0U : (r2 + 1U);

        vi_save_undo(v);
        for (size_t i = 0; i < v->yank_count; ++i) {
            if (!vi_insert_line(v, pos + i, v->yank_lines[i], strlen(v->yank_lines[i]))) {
                return false;
            }
            v->cur_line = pos + i;
        }
        v->dirty = true;
        return true;
    }
    if (strcmp(cmd, "m") == 0 || strcmp(cmd, "move") == 0
        || strcmp(cmd, "t") == 0 || strcmp(cmd, "co") == 0 || strcmp(cmd, "copy") == 0) {
        bool is_move = (strcmp(cmd, "m") == 0 || strcmp(cmd, "move") == 0);
        long dest = 0;
        bool has_dest = false;

        if (!vi_parse_single_addr(v, &p, &dest, &has_dest) || !has_dest) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Destination address required");
            return false;
        }
        if (dest < 0 || (size_t)dest > v->count || v->count == 0U) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid destination");
            return false;
        }
        if (is_move && (size_t)dest > r1 && (size_t)dest <= r2 + 1U) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Cannot move into self");
            return false;
        }
        size_t n = r2 - r1 + 1U;
        struct vi_line *tmp = (struct vi_line *)calloc(n, sizeof(*tmp));

        if (tmp == NULL) {
            return false;
        }
        for (size_t i = 0; i < n; ++i) {
            tmp[i].text = du_strdup(v->lines[r1 + i].text);
            tmp[i].gmark = is_move ? v->lines[r1 + i].gmark : false;
            if (tmp[i].text == NULL) {
                vi_free_line_vec(tmp, i);
                return false;
            }
        }
        vi_save_undo(v);
        size_t insert_at = (size_t)dest;

        if (is_move) {
            vi_delete_lines(v, r1, n);
            if (insert_at > r1) {
                insert_at -= n;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            if (!vi_insert_line_marked(
                    v, insert_at + i, tmp[i].text, strlen(tmp[i].text), tmp[i].gmark
                )) {
                vi_free_line_vec(tmp, n);
                return false;
            }
            v->cur_line = insert_at + i;
        }
        vi_free_line_vec(tmp, n);
        v->dirty = true;
        return true;
    }
    if (strcmp(cmd, "j") == 0 || strcmp(cmd, "join") == 0) {
        if (v->count < 2U) {
            return true;
        }
        size_t j1 = r1;
        size_t j2 = addr_count == 2 ? r2 : (r1 + 1U < v->count ? r1 + 1U : r1);

        if (j2 <= j1) {
            return true;
        }
        struct vi_sbuf sb = {0};

        if (!vi_sb_append(&sb, v->lines[j1].text)) {
            vi_sb_free(&sb);
            return false;
        }
        for (size_t i = j1 + 1U; i <= j2; ++i) {
            const char *s = force ? v->lines[i].text : vi_skip_ws(v->lines[i].text);

            if (!force && sb.len > 0U && s[0] != '\0' && sb.data[sb.len - 1U] != ' ') {
                if (!vi_sb_putc(&sb, ' ')) {
                    vi_sb_free(&sb);
                    return false;
                }
            }
            if (!vi_sb_append(&sb, s)) {
                vi_sb_free(&sb);
                return false;
            }
        }
        char *joined = sb.data != NULL ? sb.data : du_strdup("");

        if (joined == NULL) {
            return false;
        }
        vi_save_undo(v);
        free(v->lines[j1].text);
        v->lines[j1].text = joined;
        vi_delete_lines(v, j1 + 1U, j2 - j1);
        v->cur_line = j1;
        v->dirty = true;
        return true;
    }
    if (strcmp(cmd, "r") == 0 || strcmp(cmd, "read") == 0) {
        const char *arg = vi_skip_ws(p);
        size_t pos = (v->count == 0U || (addr_count > 0 && raw_addr2 == 0)) ? 0U : (r2 + 1U);
        FILE *fp = NULL;
        bool is_pipe = false;

        if (arg[0] == '!') {
            fp = popen(arg + 1, "r");
            is_pipe = true;
        } else {
            fp = fopen(arg[0] != '\0' ? arg : v->filename, "r");
        }
        if (fp == NULL) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Cannot open '%s'", arg);
            return false;
        }
        vi_save_undo(v);
        char *line = NULL;
        size_t cap = 0U;
        size_t len = 0U;

        for (;;) {
            int r = du_read_line(fp, &line, &cap, &len);

            if (r <= 0) {
                break;
            }
            if (len > 0U && line[len - 1U] == '\n') {
                line[--len] = '\0';
            }
            if (!vi_insert_line(v, pos, line, len)) {
                break;
            }
            v->cur_line = pos;
            ++pos;
            v->dirty = true;
        }
        free(line);
        if (is_pipe) {
            (void)pclose(fp);
        } else {
            (void)fclose(fp);
        }
        return true;
    }
    if (strcmp(cmd, "s") == 0 || strcmp(cmd, "substitute") == 0) {
        if (v->count == 0U) {
            return true;
        }
        if (*p == '\0') {
            return false;
        }
        char delim = *p++;
        const char *pat_start = p;

        while (*p != '\0' && *p != delim) {
            if (*p == '\\' && p[1] != '\0') p += 2;
            else ++p;
        }
        char *pat = du_strndup(pat_start, (size_t)(p - pat_start));

        if (*p == delim) ++p;
        const char *rep_start = p;

        while (*p != '\0' && *p != delim) {
            if (*p == '\\' && p[1] != '\0') p += 2;
            else ++p;
        }
        char *rep = du_strndup(rep_start, (size_t)(p - rep_start));

        if (*p == delim) ++p;
        bool flag_g = false;
        bool flag_p = false;
        bool flag_i = v->opt_ignorecase;

        while (*p != '\0') {
            if (*p == 'g') flag_g = true;
            else if (*p == 'p') flag_p = true;
            else if (*p == 'i') flag_i = true;
            ++p;
        }
        const char *use_pat = (pat != NULL && pat[0] != '\0')
            ? pat : (v->has_search ? v->search_pat : "");
        regex_t rx;

        if (use_pat[0] == '\0' || regcomp(&rx, use_pat, flag_i ? REG_ICASE : 0) != 0) {
            free(pat);
            free(rep);
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Invalid substitute pattern");
            return false;
        }
        if (pat != NULL && pat[0] != '\0') {
            (void)snprintf(v->search_pat, sizeof(v->search_pat), "%s", pat);
            v->has_search = true;
        }
        bool any_match = false;
        bool saved_undo = false;
        size_t i = r1;
        size_t end = r2;

        while (i <= end && i < v->count) {
            char *replaced = NULL;
            bool matched = false;

            if (!vi_subst_line(
                    &rx, v->lines[i].text, rep != NULL ? rep : "", flag_g, &replaced, &matched
                )) {
                regfree(&rx);
                free(pat);
                free(rep);
                return false;
            }
            if (matched) {
                if (!saved_undo) {
                    vi_save_undo(v);
                    saved_undo = true;
                }
                any_match = true;
                v->dirty = true;
                if (strchr(replaced, '\n') == NULL) {
                    free(v->lines[i].text);
                    v->lines[i].text = replaced;
                    v->cur_line = i;
                } else {
                    const char *seg = replaced;
                    size_t ins = i;
                    bool first = true;

                    for (;;) {
                        const char *nl = strchr(seg, '\n');
                        size_t slen = nl != NULL ? (size_t)(nl - seg) : strlen(seg);

                        if (first) {
                            char *first_copy = du_strndup(seg, slen);

                            if (first_copy == NULL) {
                                free(replaced);
                                regfree(&rx);
                                free(pat);
                                free(rep);
                                return false;
                            }
                            free(v->lines[ins].text);
                            v->lines[ins].text = first_copy;
                            first = false;
                        } else {
                            ++ins;
                            if (!vi_insert_line(v, ins, seg, slen)) {
                                free(replaced);
                                regfree(&rx);
                                free(pat);
                                free(rep);
                                return false;
                            }
                            ++end;
                        }
                        v->cur_line = ins;
                        if (nl == NULL) {
                            break;
                        }
                        seg = nl + 1;
                    }
                    i = ins;
                    free(replaced);
                }
                if (flag_p && !v->visual_mode) {
                    vi_ex_print_line(v, v->cur_line, v->opt_number, false);
                }
            } else {
                free(replaced);
            }
            ++i;
        }
        regfree(&rx);
        free(pat);
        free(rep);
        if (!any_match) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Substitute pattern not found");
        }
        return any_match;
    }
    if (strcmp(cmd, "g") == 0 || strcmp(cmd, "global") == 0
        || strcmp(cmd, "v") == 0 || strcmp(cmd, "vglobal") == 0) {
        if (v->in_global) {
            (void)snprintf(v->status_msg, sizeof(v->status_msg), "Cannot nest global commands");
            return false;
        }
        bool invert = (strcmp(cmd, "v") == 0 || strcmp(cmd, "vglobal") == 0);

        if (*p == '!') {
            invert = !invert;
            ++p;
        }
        if (*p == '\0' || v->count == 0U) {
            return true;
        }
        char delim = *p++;
        const char *pat_start = p;

        while (*p != '\0' && *p != delim) {
            if (*p == '\\' && p[1] != '\0') p += 2;
            else ++p;
        }
        char *pat = du_strndup(pat_start, (size_t)(p - pat_start));

        if (*p == delim) ++p;
        const char *subcmd = (*p != '\0') ? p : "p";
        size_t g1 = addr_count > 0 ? r1 : 0U;
        size_t g2 = addr_count > 0 ? r2 : (v->count - 1U);
        regex_t rx;

        if (pat == NULL || regcomp(&rx, pat, v->opt_ignorecase ? REG_ICASE : 0) != 0) {
            free(pat);
            return false;
        }
        free(pat);
        for (size_t i = 0; i < v->count; ++i) {
            v->lines[i].gmark = false;
        }
        bool any_marked = false;

        for (size_t i = g1; i <= g2 && i < v->count; ++i) {
            bool m = (regexec(&rx, v->lines[i].text, 0U, NULL, 0) == 0);

            if (m != invert) {
                v->lines[i].gmark = true;
                any_marked = true;
            }
        }
        regfree(&rx);
        if (!any_marked) {
            return true;
        }
        vi_save_undo(v);
        v->in_global = true;
        v->gmark_scan_from = g1;
        bool g_ok = true;

        for (;;) {
            size_t next_idx = v->count;

            for (size_t i = v->gmark_scan_from; i < v->count; ++i) {
                if (v->lines[i].gmark) {
                    next_idx = i;
                    break;
                }
            }
            if (next_idx >= v->count) {
                break;
            }
            v->lines[next_idx].gmark = false;
            v->gmark_scan_from = next_idx + 1U;
            v->cur_line = next_idx;
            if (!vi_exec_ex_cmd(v, subcmd, in_fp)) {
                g_ok = false;
                break;
            }
            if (v->quit) {
                break;
            }
        }
        v->in_global = false;
        return g_ok;
    }
    if (strcmp(cmd, "u") == 0 || strcmp(cmd, "undo") == 0) {
        return vi_do_undo(v);
    }
    if (strcmp(cmd, "set") == 0) {
        const char *arg = vi_skip_ws(p);

        if (arg[0] == '\0' || strcmp(arg, "all") == 0) {
            (void)snprintf(
                v->status_msg, sizeof(v->status_msg),
                "%snumber %sautoindent %signorecase %sreadonly tabstop=%d",
                v->opt_number ? "" : "no",
                v->opt_autoindent ? "" : "no",
                v->opt_ignorecase ? "" : "no",
                v->opt_readonly ? "" : "no",
                v->opt_tabstop
            );
            if (!v->visual_mode && !v->silent_mode) {
                (void)printf("%s\n", v->status_msg);
            }
            return true;
        }
        while (*arg != '\0') {
            arg = vi_skip_ws(arg);
            if (*arg == '\0') break;
            const char *start = arg;

            while (*arg != '\0' && !isspace((unsigned char)*arg)) ++arg;
            size_t tok_len = (size_t)(arg - start);

            if (tok_len == 6 && strncmp(start, "number", 6) == 0) v->opt_number = true;
            else if (tok_len == 2 && strncmp(start, "nu", 2) == 0) v->opt_number = true;
            else if (tok_len == 8 && strncmp(start, "nonumber", 8) == 0) v->opt_number = false;
            else if (tok_len == 4 && strncmp(start, "nonu", 4) == 0) v->opt_number = false;
            else if (tok_len == 10 && strncmp(start, "autoindent", 10) == 0) v->opt_autoindent = true;
            else if (tok_len == 2 && strncmp(start, "ai", 2) == 0) v->opt_autoindent = true;
            else if (tok_len == 12 && strncmp(start, "noautoindent", 12) == 0) v->opt_autoindent = false;
            else if (tok_len == 4 && strncmp(start, "noai", 4) == 0) v->opt_autoindent = false;
            else if (tok_len == 10 && strncmp(start, "ignorecase", 10) == 0) v->opt_ignorecase = true;
            else if (tok_len == 2 && strncmp(start, "ic", 2) == 0) v->opt_ignorecase = true;
            else if (tok_len == 12 && strncmp(start, "noignorecase", 12) == 0) v->opt_ignorecase = false;
            else if (tok_len == 4 && strncmp(start, "noic", 4) == 0) v->opt_ignorecase = false;
            else if (tok_len == 8 && strncmp(start, "readonly", 8) == 0) v->opt_readonly = true;
            else if (tok_len == 2 && strncmp(start, "ro", 2) == 0) v->opt_readonly = true;
            else if (tok_len == 10 && strncmp(start, "noreadonly", 10) == 0) v->opt_readonly = false;
            else if (tok_len == 4 && strncmp(start, "noro", 4) == 0) v->opt_readonly = false;
            else if (tok_len > 8 && strncmp(start, "tabstop=", 8) == 0) {
                char *endp = NULL;
                long ts = strtol(start + 8, &endp, 10);
                if (endp == start + tok_len && ts >= 1L && ts <= 32L) v->opt_tabstop = (int)ts;
            } else if (tok_len > 3 && strncmp(start, "ts=", 3) == 0) {
                char *endp = NULL;
                long ts = strtol(start + 3, &endp, 10);
                if (endp == start + tok_len && ts >= 1L && ts <= 32L) v->opt_tabstop = (int)ts;
            }
        }
        return true;
    }
    if (strcmp(cmd, "vi") == 0 || strcmp(cmd, "visual") == 0) {
        v->visual_mode = true;
        return true;
    }
    (void)snprintf(v->status_msg, sizeof(v->status_msg), "Unknown command: %s", cmd);
    return false;
}

/* ---------- Visual Mode Word & Character Helpers ---------- */

static int vi_char_class(unsigned char c)
{
    if (isspace(c)) return 0;
    if (isalnum(c) || c == '_') return 1;
    return 2;
}

static size_t vi_word_forward_col(const char *s, size_t start_col, int count)
{
    size_t len = strlen(s);
    size_t c = start_col;

    for (int k = 0; k < count && c < len; ++k) {
        int cls = vi_char_class((unsigned char)s[c]);

        while (c < len && vi_char_class((unsigned char)s[c]) == cls) {
            ++c;
        }
        while (c < len && isspace((unsigned char)s[c])) {
            ++c;
        }
    }
    return c;
}

static void vi_move_word_next(struct vi_state *v)
{
    if (v->count == 0U) return;
    const char *s = v->lines[v->cur_line].text;
    size_t len = strlen(s);
    size_t c = v->cur_col;

    if (c < len) {
        int cls = vi_char_class((unsigned char)s[c]);

        while (c < len && vi_char_class((unsigned char)s[c]) == cls) {
            ++c;
        }
        while (c < len && isspace((unsigned char)s[c])) {
            ++c;
        }
        if (c < len) {
            v->cur_col = c;
            return;
        }
    }
    if (v->cur_line + 1U < v->count) {
        ++v->cur_line;
        s = v->lines[v->cur_line].text;
        c = 0U;
        while (s[c] != '\0' && isspace((unsigned char)s[c])) {
            ++c;
        }
        v->cur_col = c;
        vi_clamp_cursor(v, false);
    }
}

static void vi_move_word_prev(struct vi_state *v)
{
    if (v->count == 0U) return;
    const char *s = v->lines[v->cur_line].text;
    size_t c = v->cur_col;

    if (c == 0U) {
        if (v->cur_line == 0U) return;
        --v->cur_line;
        s = v->lines[v->cur_line].text;
        c = strlen(s);
    }
    while (c > 0U && isspace((unsigned char)s[c - 1U])) {
        --c;
    }
    if (c > 0U) {
        int cls = vi_char_class((unsigned char)s[c - 1U]);

        while (c > 0U && vi_char_class((unsigned char)s[c - 1U]) == cls) {
            --c;
        }
    }
    v->cur_col = c;
}

static void vi_move_word_end(struct vi_state *v)
{
    if (v->count == 0U) return;
    const char *s = v->lines[v->cur_line].text;
    size_t len = strlen(s);
    size_t c = v->cur_col;

    if (len == 0U) return;
    if (c + 1U < len) ++c;
    while (c < len && isspace((unsigned char)s[c])) ++c;
    if (c < len) {
        int cls = vi_char_class((unsigned char)s[c]);

        while (c + 1U < len && vi_char_class((unsigned char)s[c + 1U]) == cls) {
            ++c;
        }
        v->cur_col = c;
    }
}

static void vi_move_match_bracket(struct vi_state *v)
{
    if (v->count == 0U) return;
    const char *s = v->lines[v->cur_line].text;
    size_t len = strlen(s);
    size_t c = v->cur_col;

    while (c < len && strchr("()[]{}", s[c]) == NULL) {
        ++c;
    }
    if (c >= len) return;
    char open_ch = s[c];
    char close_ch = 0;
    int dir = 1;

    if (open_ch == '(') close_ch = ')';
    else if (open_ch == '[') close_ch = ']';
    else if (open_ch == '{') close_ch = '}';
    else if (open_ch == ')') { close_ch = '('; dir = -1; }
    else if (open_ch == ']') { close_ch = '['; dir = -1; }
    else if (open_ch == '}') { close_ch = '{'; dir = -1; }
    else return;

    int depth = 0;
    size_t row = v->cur_line;
    size_t col = c;

    for (;;) {
        char cur = v->lines[row].text[col];

        if (cur == open_ch) ++depth;
        else if (cur == close_ch) {
            --depth;
            if (depth == 0) {
                v->cur_line = row;
                v->cur_col = col;
                return;
            }
        }
        if (dir > 0) {
            if (col + 1U < strlen(v->lines[row].text)) {
                ++col;
            } else if (row + 1U < v->count) {
                ++row;
                col = 0U;
                while (row < v->count && v->lines[row].text[0] == '\0') {
                    ++row;
                }
                if (row >= v->count) return;
            } else {
                return;
            }
        } else {
            if (col > 0U) {
                --col;
            } else if (row > 0U) {
                --row;
                while (row > 0U && v->lines[row].text[0] == '\0') {
                    --row;
                }
                size_t rl = strlen(v->lines[row].text);

                if (rl == 0U) return;
                col = rl - 1U;
            } else {
                return;
            }
        }
    }
}

static bool vi_line_insert_char(struct vi_state *v, size_t row, size_t col, char ch)
{
    char *s = v->lines[row].text;
    size_t len = strlen(s);
    char *ns = (char *)malloc(len + 2U);

    if (ns == NULL) {
        return false;
    }
    if (col > len) col = len;
    if (col > 0U) memcpy(ns, s, col);
    ns[col] = ch;
    memcpy(ns + col + 1U, s + col, len - col + 1U);
    free(s);
    v->lines[row].text = ns;
    return true;
}

static void vi_line_delete_range(struct vi_state *v, size_t row, size_t start, size_t count)
{
    char *s = v->lines[row].text;
    size_t len = strlen(s);

    if (start >= len || count == 0U) return;
    if (count > len - start) count = len - start;
    memmove(s + start, s + start + count, len - (start + count) + 1U);
}

static void vi_enter_insert_mode(struct vi_state *v, bool replace_mode)
{
    if (!vi_ensure_nonempty(v)) {
        return;
    }
    (void)snprintf(
        v->status_msg, sizeof(v->status_msg), "%s", replace_mode ? "-- REPLACE --" : "-- INSERT --"
    );
    for (;;) {
        vi_clamp_cursor(v, true);
        vi_render(v, NULL);
        int key = vi_read_key(v);

        if (key == VI_KEY_ESC || key == VI_KEY_EOF) {
            if (v->cur_col > 0U) {
                --v->cur_col;
            }
            v->status_msg[0] = '\0';
            vi_clamp_cursor(v, false);
            return;
        }
        if (key == '\r' || key == '\n') {
            char *s = v->lines[v->cur_line].text;
            size_t len = strlen(s);
            size_t col = v->cur_col > len ? len : v->cur_col;
            size_t indent = 0U;

            if (v->opt_autoindent) {
                while (s[indent] == ' ' || s[indent] == '\t') {
                    ++indent;
                }
            }
            struct vi_sbuf next_sb = {0};

            if (indent > 0U && !vi_sb_append_n(&next_sb, s, indent)) {
                vi_sb_free(&next_sb);
                continue;
            }
            if (!vi_sb_append(&next_sb, s + col)) {
                vi_sb_free(&next_sb);
                continue;
            }
            if (!vi_insert_line(
                    v, v->cur_line + 1U, next_sb.data != NULL ? next_sb.data : "", next_sb.len
                )) {
                vi_sb_free(&next_sb);
                continue;
            }
            v->lines[v->cur_line].text[col] = '\0';
            vi_sb_free(&next_sb);
            ++v->cur_line;
            v->cur_col = indent;
            v->dirty = true;
            continue;
        }
        if (key == 127 || key == '\b') {
            if (v->cur_col > 0U) {
                --v->cur_col;
                vi_line_delete_range(v, v->cur_line, v->cur_col, 1U);
                v->dirty = true;
            } else if (v->cur_line > 0U) {
                size_t prev_len = strlen(v->lines[v->cur_line - 1U].text);
                struct vi_sbuf sb = {0};

                if (
                    vi_sb_append(&sb, v->lines[v->cur_line - 1U].text)
                    && vi_sb_append(&sb, v->lines[v->cur_line].text)
                ) {
                    char *merged = sb.data != NULL ? sb.data : du_strdup("");

                    if (merged != NULL) {
                        free(v->lines[v->cur_line - 1U].text);
                        v->lines[v->cur_line - 1U].text = merged;
                        vi_delete_lines(v, v->cur_line, 1U);
                        --v->cur_line;
                        v->cur_col = prev_len;
                        v->dirty = true;
                    }
                } else {
                    vi_sb_free(&sb);
                }
            }
            continue;
        }
        if (key == VI_KEY_LEFT) {
            if (v->cur_col > 0U) --v->cur_col;
            continue;
        }
        if (key == VI_KEY_RIGHT) {
            if (v->cur_col < strlen(v->lines[v->cur_line].text)) ++v->cur_col;
            continue;
        }
        if (key == VI_KEY_UP) {
            if (v->cur_line > 0U) --v->cur_line;
            continue;
        }
        if (key == VI_KEY_DOWN) {
            if (v->cur_line + 1U < v->count) ++v->cur_line;
            continue;
        }
        if (key == '\t' || (key >= 32 && key < 127)) {
            if (replace_mode && v->cur_col < strlen(v->lines[v->cur_line].text)) {
                v->lines[v->cur_line].text[v->cur_col] = (char)key;
                ++v->cur_col;
                v->dirty = true;
            } else if (vi_line_insert_char(v, v->cur_line, v->cur_col, (char)key)) {
                ++v->cur_col;
                v->dirty = true;
            }
        }
    }
}

static bool vi_read_prompt(struct vi_state *v, char prefix, char *out, size_t out_cap)
{
    size_t len = 1U;

    out[0] = prefix;
    out[1] = '\0';
    for (;;) {
        vi_render(v, out);
        int key = vi_read_key(v);

        if (key == VI_KEY_ESC || key == VI_KEY_EOF) {
            out[0] = '\0';
            return false;
        }
        if (key == '\r' || key == '\n') {
            return true;
        }
        if (key == 127 || key == '\b') {
            if (len <= 1U) {
                out[0] = '\0';
                return false;
            }
            out[--len] = '\0';
            continue;
        }
        if (key >= 32 && key < 127 && len + 1U < out_cap) {
            out[len++] = (char)key;
            out[len] = '\0';
        }
    }
}

static void vi_exec_simple_edit(struct vi_state *v, int cmd, int arg, int count)
{
    if (count < 1) count = 1;
    if ((cmd == 'p' || cmd == 'P') && v->yank_count > 0U && v->yank_linewise && v->count == 0U) {
        vi_save_undo(v);
        for (size_t i = 0; i < v->yank_count; ++i) {
            (void)vi_insert_line(v, i, v->yank_lines[i], strlen(v->yank_lines[i]));
        }
        v->cur_line = 0U;
        v->cur_col = 0U;
        v->dirty = true;
        vi_clamp_cursor(v, false);
        return;
    }
    if (!vi_ensure_nonempty(v)) return;
    vi_clamp_cursor(v, false);

    if (cmd == 'x' || cmd == VI_KEY_DEL) {
        size_t len = strlen(v->lines[v->cur_line].text);

        if (len == 0U) return;
        size_t n = (size_t)count;

        if (n > len - v->cur_col) n = len - v->cur_col;
        vi_save_undo(v);
        vi_set_yank_str(v, v->lines[v->cur_line].text + v->cur_col, n, false);
        vi_line_delete_range(v, v->cur_line, v->cur_col, n);
        v->dirty = true;
        vi_clamp_cursor(v, false);
    } else if (cmd == 'X') {
        if (v->cur_col == 0U) return;
        size_t n = (size_t)count > v->cur_col ? v->cur_col : (size_t)count;

        vi_save_undo(v);
        vi_set_yank_str(v, v->lines[v->cur_line].text + v->cur_col - n, n, false);
        vi_line_delete_range(v, v->cur_line, v->cur_col - n, n);
        v->cur_col -= n;
        v->dirty = true;
    } else if (cmd == 'r') {
        size_t len = strlen(v->lines[v->cur_line].text);

        if (len == 0U || v->cur_col + (size_t)count > len) return;
        vi_save_undo(v);
        for (int k = 0; k < count; ++k) {
            v->lines[v->cur_line].text[v->cur_col + (size_t)k] = (char)arg;
        }
        v->cur_col += (size_t)(count - 1);
        v->dirty = true;
    } else if (cmd == '~') {
        size_t len = strlen(v->lines[v->cur_line].text);

        if (len == 0U) return;
        vi_save_undo(v);
        for (int k = 0; k < count && v->cur_col < len; ++k) {
            unsigned char ch = (unsigned char)v->lines[v->cur_line].text[v->cur_col];

            if (islower(ch)) v->lines[v->cur_line].text[v->cur_col] = (char)toupper(ch);
            else if (isupper(ch)) v->lines[v->cur_line].text[v->cur_col] = (char)tolower(ch);
            if (v->cur_col + 1U >= len) break;
            ++v->cur_col;
        }
        v->dirty = true;
    } else if (cmd == 'J') {
        if (v->cur_line + 1U >= v->count) return;
        size_t end = v->cur_line + (size_t)(count > 1 ? count - 1 : 1);

        if (end >= v->count) end = v->count - 1U;
        char exbuf[64];

        (void)snprintf(exbuf, sizeof(exbuf), "%zu,%zuj", v->cur_line + 1U, end + 1U);
        (void)vi_exec_ex_cmd(v, exbuf, NULL);
    } else if (cmd == 'D') {
        size_t len = strlen(v->lines[v->cur_line].text);

        if (v->cur_col >= len) return;
        vi_save_undo(v);
        vi_set_yank_str(v, v->lines[v->cur_line].text + v->cur_col, len - v->cur_col, false);
        v->lines[v->cur_line].text[v->cur_col] = '\0';
        v->dirty = true;
        vi_clamp_cursor(v, false);
    } else if (cmd == 'd' && arg == 'd') {
        size_t n = (size_t)count;

        if (n > v->count - v->cur_line) n = v->count - v->cur_line;
        vi_save_undo(v);
        vi_set_yank_lines(v, &v->lines[v->cur_line], n, true);
        vi_delete_lines(v, v->cur_line, n);
        v->dirty = true;
        vi_clamp_cursor(v, false);
    } else if (cmd == 'd' && arg == 'w') {
        size_t start_line = v->cur_line;
        size_t start_col = v->cur_col;
        size_t end_col = vi_word_forward_col(v->lines[start_line].text, start_col, count);

        if (end_col > start_col) {
            vi_save_undo(v);
            vi_set_yank_str(v, v->lines[start_line].text + start_col, end_col - start_col, false);
            vi_line_delete_range(v, start_line, start_col, end_col - start_col);
            v->dirty = true;
            vi_clamp_cursor(v, false);
        }
    } else if (cmd == 'd' && arg == '$') {
        vi_exec_simple_edit(v, 'D', 0, 1);
    } else if (cmd == 'd' && arg == '0') {
        if (v->cur_col == 0U) return;
        vi_save_undo(v);
        vi_set_yank_str(v, v->lines[v->cur_line].text, v->cur_col, false);
        vi_line_delete_range(v, v->cur_line, 0U, v->cur_col);
        v->cur_col = 0U;
        v->dirty = true;
    } else if (cmd == 'p' || cmd == 'P') {
        if (v->yank_count == 0U) return;
        vi_save_undo(v);
        if (v->yank_linewise) {
            size_t pos = (cmd == 'p') ? (v->cur_line + 1U) : v->cur_line;

            for (size_t i = 0; i < v->yank_count; ++i) {
                (void)vi_insert_line(v, pos + i, v->yank_lines[i], strlen(v->yank_lines[i]));
            }
            v->cur_line = pos;
            v->cur_col = 0U;
        } else {
            size_t len = strlen(v->lines[v->cur_line].text);
            size_t pos = (cmd == 'p' && len > 0U) ? (v->cur_col + 1U) : v->cur_col;
            const char *txt = v->yank_lines[0];
            size_t tlen = strlen(txt);
            struct vi_sbuf sb = {0};

            if (
                vi_sb_append_n(&sb, v->lines[v->cur_line].text, pos)
                && vi_sb_append_n(&sb, txt, tlen)
                && vi_sb_append(&sb, v->lines[v->cur_line].text + pos)
            ) {
                char *nl = sb.data != NULL ? sb.data : du_strdup("");

                if (nl != NULL) {
                    free(v->lines[v->cur_line].text);
                    v->lines[v->cur_line].text = nl;
                    v->cur_col = pos + (tlen > 0U ? tlen - 1U : 0U);
                }
            } else {
                vi_sb_free(&sb);
            }
        }
        v->dirty = true;
        vi_clamp_cursor(v, false);
    } else if (cmd == '>' || cmd == '<') {
        vi_save_undo(v);
        for (int k = 0; k < count && v->cur_line + (size_t)k < v->count; ++k) {
            size_t row = v->cur_line + (size_t)k;

            if (cmd == '>') {
                (void)vi_line_insert_char(v, row, 0U, '\t');
            } else if (v->lines[row].text[0] == '\t') {
                vi_line_delete_range(v, row, 0U, 1U);
            } else {
                size_t sp = 0U;

                while (sp < (size_t)v->opt_tabstop && v->lines[row].text[sp] == ' ') ++sp;
                vi_line_delete_range(v, row, 0U, sp);
            }
        }
        v->dirty = true;
        vi_clamp_cursor(v, false);
    }
}

static void vi_run_visual(struct vi_state *v)
{
    char prompt[256];

    vi_term_enter_raw(v);
    while (!v->quit && v->visual_mode) {
        vi_clamp_cursor(v, false);
        vi_render(v, NULL);

        int count = 0;
        int key = vi_read_key(v);

        if (key == VI_KEY_EOF) {
            v->quit = true;
            break;
        }
        v->status_msg[0] = '\0';
        if (key >= '1' && key <= '9') {
            count = key - '0';
            key = vi_read_key(v);
            while (key >= '0' && key <= '9') {
                if (count < VI_MAX_COUNT) {
                    int d = key - '0';

                    if (count > (VI_MAX_COUNT - d) / 10) {
                        count = VI_MAX_COUNT;
                    } else {
                        count = count * 10 + d;
                    }
                }
                key = vi_read_key(v);
            }
        }
        int n = count > 0 ? count : 1;

        switch (key) {
        case 'h':
        case VI_KEY_LEFT:
            v->cur_col = v->cur_col > (size_t)n ? v->cur_col - (size_t)n : 0U;
            break;
        case 'l':
        case ' ':
        case VI_KEY_RIGHT:
            v->cur_col += (size_t)n;
            break;
        case 'j':
        case '+':
        case '\r':
        case '\n':
        case VI_KEY_DOWN:
            if (v->count > 0U) {
                v->cur_line = (v->cur_line + (size_t)n < v->count)
                    ? v->cur_line + (size_t)n : (v->count - 1U);
            }
            break;
        case 'k':
        case '-':
        case VI_KEY_UP:
            v->cur_line = v->cur_line > (size_t)n ? v->cur_line - (size_t)n : 0U;
            break;
        case '0':
        case VI_KEY_HOME:
            v->cur_col = 0U;
            break;
        case '^':
            if (v->count > 0U) {
                size_t c = 0U;

                while (v->lines[v->cur_line].text[c] == ' '
                       || v->lines[v->cur_line].text[c] == '\t') {
                    ++c;
                }
                v->cur_col = c;
            }
            break;
        case '$':
        case VI_KEY_END:
            if (v->count > 0U) {
                size_t len = strlen(v->lines[v->cur_line].text);
                v->cur_col = len > 0U ? len - 1U : 0U;
            }
            break;
        case 'w':
            for (int k = 0; k < n; ++k) {
                size_t pl = v->cur_line;
                size_t pc = v->cur_col;

                vi_move_word_next(v);
                if (v->cur_line == pl && v->cur_col == pc) break;
            }
            break;
        case 'b':
            for (int k = 0; k < n; ++k) {
                size_t pl = v->cur_line;
                size_t pc = v->cur_col;

                vi_move_word_prev(v);
                if (v->cur_line == pl && v->cur_col == pc) break;
            }
            break;
        case 'e':
            for (int k = 0; k < n; ++k) {
                size_t pl = v->cur_line;
                size_t pc = v->cur_col;

                vi_move_word_end(v);
                if (v->cur_line == pl && v->cur_col == pc) break;
            }
            break;
        case '%':
            vi_move_match_bracket(v);
            break;
        case 'G':
            if (v->count > 0U) {
                if (count > 0) {
                    v->cur_line = (size_t)count <= v->count ? (size_t)(count - 1) : (v->count - 1U);
                } else {
                    v->cur_line = v->count - 1U;
                }
                v->cur_col = 0U;
            }
            break;
        case 'g': {
            int k2 = vi_read_key(v);

            if (k2 == 'g') {
                v->cur_line = (count > 0 && (size_t)count <= v->count) ? (size_t)(count - 1) : 0U;
                v->cur_col = 0U;
            }
            break;
        }
        case 'H':
            v->cur_line = v->top_line;
            v->cur_col = 0U;
            break;
        case 'M': {
            size_t half = (size_t)((v->rows - 1) / 2);
            v->cur_line = v->top_line + half;
            if (v->count > 0U && v->cur_line >= v->count) v->cur_line = v->count - 1U;
            v->cur_col = 0U;
            break;
        }
        case 'L': {
            size_t bot = v->top_line + (size_t)(v->rows > 2 ? v->rows - 2 : 0);
            v->cur_line = (v->count > 0U && bot < v->count)
                ? bot : (v->count > 0U ? v->count - 1U : 0U);
            v->cur_col = 0U;
            break;
        }
        case 6: /* Ctrl-F */
        case 4: /* Ctrl-D */ {
            size_t step = (size_t)(key == 6 ? (v->rows - 2) : ((v->rows - 1) / 2));

            if (step < 1U) step = 1U;
            if (v->count > 0U) {
                v->cur_line = (v->cur_line + step < v->count) ? (v->cur_line + step) : (v->count - 1U);
            }
            break;
        }
        case 2:  /* Ctrl-B */
        case 21: /* Ctrl-U */ {
            size_t step = (size_t)(key == 2 ? (v->rows - 2) : ((v->rows - 1) / 2));

            if (step < 1U) step = 1U;
            v->cur_line = v->cur_line > step ? (v->cur_line - step) : 0U;
            break;
        }
        case 'f':
        case 'F':
        case 't':
        case 'T': {
            int tc = vi_read_key(v);

            if (v->count == 0U || tc < 32 || tc >= 127) break;
            const char *s = v->lines[v->cur_line].text;
            size_t len = strlen(s);
            bool fwd = (key == 'f' || key == 't');
            size_t c = v->cur_col;

            for (int k = 0; k < n; ++k) {
                size_t prev = c;

                if (fwd) {
                    size_t p = c + 1U;

                    while (p < len && s[p] != (char)tc) ++p;
                    if (p < len) c = (key == 't' && p > 0U) ? (p - 1U) : p;
                } else {
                    if (c == 0U) break;
                    size_t p = c - 1U;

                    while (p > 0U && s[p] != (char)tc) --p;
                    if (s[p] == (char)tc) c = (key == 'T' && p + 1U < len) ? (p + 1U) : p;
                }
                if (c == prev) break;
            }
            v->cur_col = c;
            break;
        }
        case 'i':
            vi_save_undo(v);
            vi_enter_insert_mode(v, false);
            break;
        case 'I':
            vi_save_undo(v);
            if (vi_ensure_nonempty(v)) {
                size_t c = 0U;

                while (v->lines[v->cur_line].text[c] == ' '
                       || v->lines[v->cur_line].text[c] == '\t') {
                    ++c;
                }
                v->cur_col = c;
                vi_enter_insert_mode(v, false);
            }
            break;
        case 'a':
            vi_save_undo(v);
            if (vi_ensure_nonempty(v)) {
                if (strlen(v->lines[v->cur_line].text) > 0U) ++v->cur_col;
                vi_enter_insert_mode(v, false);
            }
            break;
        case 'A':
            vi_save_undo(v);
            if (vi_ensure_nonempty(v)) {
                v->cur_col = strlen(v->lines[v->cur_line].text);
                vi_enter_insert_mode(v, false);
            }
            break;
        case 'o':
        case 'O':
            vi_save_undo(v);
            if (v->count == 0U) {
                (void)vi_insert_line(v, 0U, "", 0U);
                v->cur_line = 0U;
            } else if (key == 'o') {
                (void)vi_insert_line(v, v->cur_line + 1U, "", 0U);
                ++v->cur_line;
            } else {
                (void)vi_insert_line(v, v->cur_line, "", 0U);
            }
            v->cur_col = 0U;
            v->dirty = true;
            vi_enter_insert_mode(v, false);
            break;
        case 'R':
            vi_save_undo(v);
            vi_enter_insert_mode(v, true);
            break;
        case 's':
            vi_save_undo(v);
            if (vi_ensure_nonempty(v)) {
                size_t len = strlen(v->lines[v->cur_line].text);

                if (len > 0U && v->cur_col < len) {
                    size_t del = (size_t)n > (len - v->cur_col) ? (len - v->cur_col) : (size_t)n;

                    vi_set_yank_str(v, v->lines[v->cur_line].text + v->cur_col, del, false);
                    vi_line_delete_range(v, v->cur_line, v->cur_col, del);
                    v->dirty = true;
                }
                /* Keep cur_col at deletion point (unclamped) for insert mode at EOL. */
                vi_enter_insert_mode(v, false);
            }
            break;
        case 'S':
            vi_save_undo(v);
            if (vi_ensure_nonempty(v)) {
                v->lines[v->cur_line].text[0] = '\0';
                v->cur_col = 0U;
                v->dirty = true;
                vi_enter_insert_mode(v, false);
            }
            break;
        case 'C':
            vi_save_undo(v);
            if (vi_ensure_nonempty(v)) {
                size_t len = strlen(v->lines[v->cur_line].text);

                if (v->cur_col < len) {
                    vi_set_yank_str(
                        v, v->lines[v->cur_line].text + v->cur_col, len - v->cur_col, false
                    );
                    v->lines[v->cur_line].text[v->cur_col] = '\0';
                    v->dirty = true;
                }
                vi_enter_insert_mode(v, false);
            }
            break;
        case 'x':
        case VI_KEY_DEL:
        case 'X':
        case '~':
        case 'J':
        case 'D':
        case 'p':
        case 'P':
            vi_exec_simple_edit(v, key, 0, n);
            v->last_cmd = key;
            v->last_arg = 0;
            v->last_count = n;
            break;
        case 'r': {
            int rc = vi_read_key(v);

            if (rc >= 32 && rc < 127) {
                vi_exec_simple_edit(v, 'r', rc, n);
                v->last_cmd = 'r';
                v->last_arg = rc;
                v->last_count = n;
            }
            break;
        }
        case 'd': {
            int m = vi_read_key(v);

            if (m == 'd' || m == 'w' || m == '$' || m == '0') {
                vi_exec_simple_edit(v, 'd', m, n);
                v->last_cmd = 'd';
                v->last_arg = m;
                v->last_count = n;
            } else if (m == 'j') {
                if (v->cur_line + 1U < v->count) {
                    vi_exec_simple_edit(v, 'd', 'd', n + 1);
                }
            } else if (m == 'k') {
                if (v->cur_line > 0U) {
                    size_t up = (size_t)n > v->cur_line ? v->cur_line : (size_t)n;

                    v->cur_line -= up;
                    vi_exec_simple_edit(v, 'd', 'd', (int)(up + 1U));
                }
            }
            break;
        }
        case 'c': {
            int m = vi_read_key(v);

            if (m == 'c') {
                vi_save_undo(v);
                if (vi_ensure_nonempty(v)) {
                    size_t del = (size_t)n > (v->count - v->cur_line)
                        ? (v->count - v->cur_line) : (size_t)n;
                    vi_set_yank_lines(v, &v->lines[v->cur_line], del, true);
                    if (del > 1U) {
                        vi_delete_lines(v, v->cur_line + 1U, del - 1U);
                    }
                    v->lines[v->cur_line].text[0] = '\0';
                    v->cur_col = 0U;
                    v->dirty = true;
                    vi_enter_insert_mode(v, false);
                }
            } else if (m == 'w' || m == '$' || m == '0') {
                if (vi_ensure_nonempty(v)) {
                    const char *s = v->lines[v->cur_line].text;
                    size_t len = strlen(s);
                    size_t start_col = v->cur_col;
                    size_t end_col = start_col;

                    if (m == 'w') {
                        size_t c = start_col;

                        for (int k = 0; k < n && c < len; ++k) {
                            if (k > 0) {
                                while (c < len && isspace((unsigned char)s[c])) ++c;
                            }
                            if (c < len) {
                                int cls = vi_char_class((unsigned char)s[c]);

                                while (c < len && vi_char_class((unsigned char)s[c]) == cls) {
                                    ++c;
                                }
                            }
                        }
                        end_col = c;
                    } else if (m == '$') {
                        end_col = len;
                    } else {
                        end_col = start_col;
                        start_col = 0U;
                    }
                    vi_save_undo(v);
                    if (end_col > start_col) {
                        vi_set_yank_str(
                            v, v->lines[v->cur_line].text + start_col, end_col - start_col, false
                        );
                        vi_line_delete_range(v, v->cur_line, start_col, end_col - start_col);
                        v->dirty = true;
                    }
                    v->cur_col = start_col;
                    vi_enter_insert_mode(v, false);
                }
            }
            break;
        }
        case 'y': {
            int m = vi_read_key(v);

            if (v->count == 0U) break;
            if (m == 'y') {
                size_t yn = (size_t)n > (v->count - v->cur_line)
                    ? (v->count - v->cur_line) : (size_t)n;
                vi_set_yank_lines(v, &v->lines[v->cur_line], yn, true);
            } else if (m == '$') {
                size_t len = strlen(v->lines[v->cur_line].text);
                vi_set_yank_str(
                    v, v->lines[v->cur_line].text + v->cur_col, len - v->cur_col, false
                );
            } else if (m == 'w') {
                size_t sl = v->cur_line;
                size_t sc = v->cur_col;
                size_t ec = vi_word_forward_col(v->lines[sl].text, sc, n);

                if (ec > sc) {
                    vi_set_yank_str(v, v->lines[sl].text + sc, ec - sc, false);
                }
            }
            break;
        }
        case 'Y':
            if (v->count > 0U) {
                size_t yn = (size_t)n > (v->count - v->cur_line)
                    ? (v->count - v->cur_line) : (size_t)n;
                vi_set_yank_lines(v, &v->lines[v->cur_line], yn, true);
            }
            break;
        case '>':
        case '<': {
            int m = vi_read_key(v);

            if (m == key) {
                vi_exec_simple_edit(v, key, 0, n);
                v->last_cmd = key;
                v->last_arg = 0;
                v->last_count = n;
            }
            break;
        }
        case 'u':
            (void)vi_do_undo(v);
            break;
        case '.':
            if (v->last_cmd != 0) {
                vi_exec_simple_edit(v, v->last_cmd, v->last_arg, count > 0 ? count : v->last_count);
            }
            break;
        case 'm': {
            int mk = vi_read_key(v);

            if (mk >= 'a' && mk <= 'z') {
                v->mark_line[mk - 'a'] = v->cur_line;
                v->mark_col[mk - 'a'] = v->cur_col;
                v->mark_set[mk - 'a'] = true;
            }
            break;
        }
        case '\'':
        case '`': {
            int mk = vi_read_key(v);

            if (mk >= 'a' && mk <= 'z' && v->mark_set[mk - 'a']) {
                v->cur_line = v->mark_line[mk - 'a'];
                v->cur_col = (key == '`') ? v->mark_col[mk - 'a'] : 0U;
            }
            break;
        }
        case '/':
        case '?':
            if (vi_read_prompt(v, (char)key, prompt, sizeof(prompt))) {
                size_t fl = 0U;
                size_t fc = 0U;

                v->search_forward = (key == '/');
                if (vi_search_regex(v, prompt + 1, v->search_forward, v->cur_line, &fl, &fc)) {
                    v->cur_line = fl;
                    v->cur_col = fc;
                }
            }
            break;
        case 'n':
        case 'N': {
            bool fwd = (key == 'n') ? v->search_forward : !v->search_forward;
            size_t fl = 0U;
            size_t fc = 0U;

            if (vi_search_regex(v, "", fwd, v->cur_line, &fl, &fc)) {
                v->cur_line = fl;
                v->cur_col = fc;
            }
            break;
        }
        case ':':
            if (vi_read_prompt(v, ':', prompt, sizeof(prompt))) {
                (void)vi_exec_ex_cmd(v, prompt + 1, NULL);
            }
            break;
        case 'Q':
            v->visual_mode = false;
            break;
        case 'Z': {
            int z2 = vi_read_key(v);

            if (z2 == 'Z') {
                (void)vi_exec_ex_cmd(v, "x", NULL);
            } else if (z2 == 'Q') {
                (void)vi_exec_ex_cmd(v, "q!", NULL);
            }
            break;
        }
        case 7: /* Ctrl-G */
            (void)snprintf(
                v->status_msg, sizeof(v->status_msg), "\"%s\"%s line %zu of %zu",
                v->filename[0] != '\0' ? v->filename : "[No Name]",
                v->dirty ? " [Modified]" : "",
                v->count > 0U ? v->cur_line + 1U : 0U,
                v->count
            );
            break;
        case 12: /* Ctrl-L */
            vi_term_write_all("\033[2J", 4U);
            break;
        default:
            break;
        }
    }
    vi_term_leave_raw(v);
    if (isatty(STDOUT_FILENO)) {
        vi_term_write_all("\033[999;1H\r\n", 10U);
    }
}

static void vi_run_ex(struct vi_state *v)
{
    char *line = NULL;
    size_t cap = 0U;
    size_t len = 0U;

    while (!v->quit && !v->visual_mode) {
        if (!v->silent_mode && isatty(STDIN_FILENO)) {
            (void)fputc(':', stdout);
            (void)fflush(stdout);
        }
        int r = du_read_line(stdin, &line, &cap, &len);

        if (r <= 0) {
            v->quit = true;
            break;
        }
        if (len > 0U && line[len - 1U] == '\n') {
            line[--len] = '\0';
        }
        if (len > 0U && line[len - 1U] == '\r') {
            line[--len] = '\0';
        }
        if (!vi_exec_ex_cmd(v, line, stdin)) {
            v->exit_code = 1;
            if (!v->silent_mode && v->status_msg[0] != '\0') {
                (void)fprintf(stderr, "%s\n", v->status_msg);
            }
        }
    }
    free(line);
}

static void vi_destroy(struct vi_state *v)
{
    vi_term_leave_raw(v);
    vi_free_line_vec(v->lines, v->count);
    vi_free_str_array(v->undo_lines, v->undo_count);
    vi_free_str_array(v->yank_lines, v->yank_count);
    vi_free_str_array(v->files, v->file_count);
    free(v);
}

static int vi_ex_main_common(int argc, char **argv, bool start_visual)
{
    struct vi_state *v = (struct vi_state *)calloc(1U, sizeof(*v));
    char *init_cmds[16];
    size_t init_cmd_count = 0U;
    bool opts_done = false;
    int exit_code = 0;

    if (v == NULL) {
        (void)fprintf(stderr, "%s: out of memory\n", start_visual ? "vi" : "ex");
        return 1;
    }
    v->visual_mode = start_visual;
    v->opt_tabstop = 8;
    v->search_forward = true;
    v->rows = 24;
    v->cols = 80;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];

        if (!opts_done && strcmp(arg, "--") == 0) {
            opts_done = true;
            continue;
        }
        if (!opts_done && arg[0] == '+' && arg[1] != '\0') {
            if (init_cmd_count < 16U) {
                init_cmds[init_cmd_count++] = du_strdup(arg + 1);
            }
            continue;
        }
        if (!opts_done && arg[0] == '-' && arg[1] != '\0') {
            for (size_t k = 1U; arg[k] != '\0'; ++k) {
                char opt = arg[k];

                if (opt == 'c') {
                    const char *val = (arg[k + 1U] != '\0') ? (arg + k + 1U) : NULL;

                    if (val == NULL) {
                        if (i + 1 >= argc) {
                            (void)fprintf(stderr, "%s: -c requires an argument\n", argv[0]);
                            exit_code = 1;
                            goto done;
                        }
                        val = argv[++i];
                    }
                    if (init_cmd_count < 16U) {
                        init_cmds[init_cmd_count++] = du_strdup(val);
                    }
                    break;
                } else if (opt == 'R') {
                    v->opt_readonly = true;
                } else if (opt == 's') {
                    v->silent_mode = true;
                } else if (opt == 'r') {
                    /* Accepted for POSIX compatibility. */
                } else if (opt == 'v') {
                    v->visual_mode = true;
                } else {
                    (void)fprintf(stderr, "%s: unknown option -%c\n", argv[0], opt);
                    exit_code = 1;
                    goto done;
                }
            }
            continue;
        }
        char *fcopy = du_strdup(arg);

        if (fcopy == NULL) {
            exit_code = 1;
            goto done;
        }
        char **nf = (char **)realloc(v->files, (v->file_count + 1U) * sizeof(*nf));

        if (nf == NULL) {
            free(fcopy);
            exit_code = 1;
            goto done;
        }
        v->files = nf;
        v->files[v->file_count++] = fcopy;
    }

    if (v->file_count > 0U) {
        if (!vi_load_file(v, v->files[0])) {
            exit_code = 1;
            goto done;
        }
    }

    /* Execute initial -c / + commands in order. */
    for (size_t i = 0; i < init_cmd_count && !v->quit; ++i) {
        if (init_cmds[i] != NULL) {
            if (!vi_exec_ex_cmd(v, init_cmds[i], NULL)) {
                if (!v->visual_mode) {
                    v->exit_code = 1;
                }
                if (!v->silent_mode && !v->visual_mode && v->status_msg[0] != '\0') {
                    (void)fprintf(stderr, "%s\n", v->status_msg);
                }
            }
        }
    }

    while (!v->quit) {
        if (v->visual_mode) {
            vi_run_visual(v);
        } else {
            vi_run_ex(v);
        }
    }
    exit_code = v->exit_code;

done:
    for (size_t i = 0; i < init_cmd_count; ++i) {
        free(init_cmds[i]);
    }
    vi_destroy(v);
    return exit_code;
}

int du_cmd_vi(int argc, char **argv)
{
    return vi_ex_main_common(argc, argv, true);
}

int du_cmd_ex(int argc, char **argv)
{
    return vi_ex_main_common(argc, argv, false);
}
