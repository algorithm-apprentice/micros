#include "user/posix_lex_yacc/ly_core.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * POSIX.1-2024 yacc: Grammar Parser -> True LALR(1) -> Sparse C17 yyparse()
 * ========================================================================= */

enum y_assoc {
    Y_ASSOC_NONE = 0,
    Y_ASSOC_LEFT,
    Y_ASSOC_RIGHT,
    Y_ASSOC_NONASSOC
};

struct y_sym {
    char *name;
    char *type_tag;
    bool is_term;
    bool is_char_lit;
    bool explicitly_declared;
    int token_val;   /* 0=$end, 1..255=char, 256=error, >=257=named */
    int prec;
    enum y_assoc assoc;
    int compact_id;  /* 0..num_terms-1 for terms, num_terms..num_syms-1 for nonterms */
};

struct y_rule {
    int lhs_raw;     /* index into raw syms[] */
    int *rhs_raw;    /* indices into raw syms[] */
    int rhs_len;
    int rhs_cap;
    int prec_sym_raw; /* -1 if no %prec */
    char *action;
    int action_line;
    bool is_midrule;
    int mid_ref_len;       /* number of visible outer RHS items for mid-rule action */
    int *mid_ref_syms_raw; /* outer RHS raw symbol indices [0..mid_ref_len-1] */
    int lhs_id;            /* compact sym_id */
    int *rhs_id;           /* compact sym_ids */
    int prec;
    enum y_assoc assoc;
};

struct lr_item {
    int rule;
    int dot;
};

struct lr_edge {
    int sym;
    int target;
};

struct y_act_entry {
    int tok_val;
    int term_id;
    int action; /* >0 && <32767: shift(act-1); 32767: accept; <0: reduce(-act); 0: error */
};

struct y_goto_entry {
    int nt_idx;
    int target;
};

struct lr_state {
    struct lr_item *kernel;
    int kcount;
    uint64_t *kernel_la; /* kcount * twords */
    struct lr_edge *edges;
    int ecount;
    int ecap;
    int hash_next;

    int def_red;
    struct y_act_entry *acts;
    int act_cnt;
    struct y_goto_entry *gotos;
    int goto_cnt;
    struct ly_buf vdesc; /* human-readable report for -v */
};

struct prop_edge {
    int from_s;
    int from_k;
    int to_s;
    int to_k;
};

struct yacc_ctx {
    const char *in_file;
    const char *file_prefix;
    const char *sym_prefix;
    bool opt_d;
    bool opt_l;
    bool opt_t;
    bool opt_v;

    struct ly_buf top_code;
    struct ly_buf user_code;
    char *union_body;
    bool has_union;

    struct y_sym *syms;
    int sym_count;
    int sym_cap;
    int next_tok_val;
    int start_raw;

    struct y_rule *rules;
    int rule_count;
    int rule_cap;

    int num_terms;
    int num_nonterms;
    int num_syms;
    int *compact_to_raw; /* length = num_syms */
    int twords;          /* bitset words for num_terms + 1 (last bit = DUMMY) */

    bool *nullable;
    uint64_t *first_sets; /* num_syms * twords */
    int **nt_rules;       /* per nonterm list of rule indices */
    int *nt_rule_cnt;

    struct lr_state *states;
    int state_count;
    int state_cap;
    int *state_buckets;
    int state_bucket_cnt;

    int sr_conflicts;
    int rr_conflicts;
    bool has_error;
    char err_msg[256];
};

static void yacc_err(struct yacc_ctx *yc, int line, const char *msg)
{
    if (!yc->has_error) {
        yc->has_error = true;
        if (line > 0) {
            (void)snprintf(yc->err_msg, sizeof(yc->err_msg), "yacc: %s:%d: %s",
                yc->in_file != NULL ? yc->in_file : "<stdin>", line, msg);
        } else {
            (void)snprintf(yc->err_msg, sizeof(yc->err_msg), "yacc: %s", msg);
        }
    }
}

static int y_find_sym(const struct yacc_ctx *yc, const char *name)
{
    for (int i = 0; i < yc->sym_count; ++i) {
        if (strcmp(yc->syms[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static int y_intern_sym(struct yacc_ctx *yc, const char *name, bool is_term, bool is_char, int tok_val)
{
    int id = -1;
    if (is_char && tok_val > 0) {
        for (int i = 2; i < yc->sym_count; ++i) {
            if (yc->syms[i].is_char_lit && yc->syms[i].token_val == tok_val) {
                id = i;
                break;
            }
        }
    }
    if (id < 0) {
        id = y_find_sym(yc, name);
    }
    if (id >= 0) {
        if (is_term) {
            yc->syms[id].is_term = true;
            if (tok_val >= 0 && yc->syms[id].token_val < 0) {
                yc->syms[id].token_val = tok_val;
            }
        }
        return id;
    }
    if (yc->sym_count >= yc->sym_cap) {
        int nc = yc->sym_cap == 0 ? 64 : yc->sym_cap * 2;
        struct y_sym *ns = (struct y_sym *)realloc(yc->syms, (size_t)nc * sizeof(*ns));
        if (ns == NULL) {
            yacc_err(yc, 0, "out of memory");
            return -1;
        }
        yc->syms = ns;
        yc->sym_cap = nc;
    }
    char *dup = ly_strdup(name);
    if (dup == NULL) {
        yacc_err(yc, 0, "out of memory");
        return -1;
    }
    id = yc->sym_count++;
    memset(&yc->syms[id], 0, sizeof(yc->syms[id]));
    yc->syms[id].name = dup;
    yc->syms[id].is_term = is_term;
    yc->syms[id].is_char_lit = is_char;
    yc->syms[id].token_val = tok_val;
    yc->syms[id].compact_id = -1;
    return id;
}

static int y_add_rule(struct yacc_ctx *yc, int lhs_raw)
{
    if (yc->rule_count >= yc->rule_cap) {
        int nc = yc->rule_cap == 0 ? 64 : yc->rule_cap * 2;
        struct y_rule *nr = (struct y_rule *)realloc(yc->rules, (size_t)nc * sizeof(*nr));
        if (nr == NULL) {
            yacc_err(yc, 0, "out of memory");
            return -1;
        }
        yc->rules = nr;
        yc->rule_cap = nc;
    }
    int id = yc->rule_count++;
    memset(&yc->rules[id], 0, sizeof(yc->rules[id]));
    yc->rules[id].lhs_raw = lhs_raw;
    yc->rules[id].prec_sym_raw = -1;
    return id;
}

static bool y_rule_push_rhs(struct yacc_ctx *yc, int rule_id, int sym_raw)
{
    struct y_rule *r = &yc->rules[rule_id];
    if (r->rhs_len >= r->rhs_cap) {
        int nc = r->rhs_cap == 0 ? 8 : r->rhs_cap * 2;
        int *nr = (int *)realloc(r->rhs_raw, (size_t)nc * sizeof(int));
        if (nr == NULL) {
            yacc_err(yc, 0, "out of memory");
            return false;
        }
        r->rhs_raw = nr;
        r->rhs_cap = nc;
    }
    r->rhs_raw[r->rhs_len++] = sym_raw;
    return true;
}

/* -------- Grammar Tokenizer & Parser -------- */

enum ytok_kind {
    YT_EOF = 0,
    YT_MARK,      /* %% */
    YT_LCURL,     /* %{ ... %} */
    YT_DIRECTIVE, /* %token, %left, ... */
    YT_TAG,       /* <ident> */
    YT_IDENT,
    YT_CHAR,      /* 'x' */
    YT_NUM,
    YT_COLON,
    YT_BAR,
    YT_SEMI,
    YT_ACTION     /* { ... } */
};

struct y_lexer {
    struct yacc_ctx *yc;
    const char *src;
    size_t len;
    size_t pos;
    int line;
    bool has_peek;
    enum ytok_kind pk_kind;
    char *pk_text;
    int pk_val;
    int pk_line;
};

static void ylex_skip_ws(struct y_lexer *yl)
{
    while (yl->pos < yl->len) {
        char c = yl->src[yl->pos];
        if (c == '\n') {
            ++yl->line;
            ++yl->pos;
        } else if (isspace((unsigned char)c)) {
            ++yl->pos;
        } else if (c == '/' && yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '*') {
            yl->pos += 2U;
            while (yl->pos < yl->len) {
                if (yl->src[yl->pos] == '\n') ++yl->line;
                if (yl->src[yl->pos] == '*' && yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '/') {
                    yl->pos += 2U;
                    break;
                }
                ++yl->pos;
            }
        } else if (c == '/' && yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '/') {
            while (yl->pos < yl->len && yl->src[yl->pos] != '\n') ++yl->pos;
        } else {
            break;
        }
    }
}

static bool ylex_scan_braced(struct y_lexer *yl, struct ly_buf *out)
{
    int depth = 0;
    while (yl->pos < yl->len) {
        char c = yl->src[yl->pos];
        if (c == '\n') ++yl->line;
        if (c == '"' || c == '\'') {
            char q = c;
            (void)ly_buf_putc(out, yl->src[yl->pos++]);
            while (yl->pos < yl->len) {
                char sc = yl->src[yl->pos];
                if (sc == '\n') ++yl->line;
                (void)ly_buf_putc(out, yl->src[yl->pos++]);
                if (sc == '\\' && yl->pos < yl->len) {
                    if (yl->src[yl->pos] == '\n') ++yl->line;
                    (void)ly_buf_putc(out, yl->src[yl->pos++]);
                } else if (sc == q) {
                    break;
                }
            }
            continue;
        }
        if (c == '/' && yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '*') {
            (void)ly_buf_append(out, "/*", 2U);
            yl->pos += 2U;
            while (yl->pos < yl->len) {
                if (yl->src[yl->pos] == '\n') ++yl->line;
                if (yl->src[yl->pos] == '*' && yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '/') {
                    (void)ly_buf_append(out, "*/", 2U);
                    yl->pos += 2U;
                    break;
                }
                (void)ly_buf_putc(out, yl->src[yl->pos++]);
            }
            continue;
        }
        if (c == '/' && yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '/') {
            while (yl->pos < yl->len && yl->src[yl->pos] != '\n') {
                (void)ly_buf_putc(out, yl->src[yl->pos++]);
            }
            continue;
        }
        if (c == '{') ++depth;
        else if (c == '}') --depth;
        (void)ly_buf_putc(out, yl->src[yl->pos++]);
        if (depth == 0) {
            return true;
        }
    }
    return false;
}

static enum ytok_kind ylex_next(struct y_lexer *yl, char **text_out, int *val_out, int *line_out)
{
    if (yl->has_peek) {
        yl->has_peek = false;
        if (text_out != NULL) *text_out = yl->pk_text;
        else free(yl->pk_text);
        yl->pk_text = NULL;
        if (val_out != NULL) *val_out = yl->pk_val;
        if (line_out != NULL) *line_out = yl->pk_line;
        return yl->pk_kind;
    }

    if (text_out != NULL) *text_out = NULL;
    if (val_out != NULL) *val_out = 0;

    ylex_skip_ws(yl);
    int sline = yl->line;
    if (line_out != NULL) *line_out = sline;
    if (yl->pos >= yl->len) {
        return YT_EOF;
    }

    char c = yl->src[yl->pos];
    if (c == '%') {
        if (yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '%') {
            yl->pos += 2U;
            return YT_MARK;
        }
        if (yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '{') {
            yl->pos += 2U;
            struct ly_buf b;
            ly_buf_init(&b);
            bool closed = false;
            while (yl->pos < yl->len) {
                if (yl->src[yl->pos] == '%' && yl->pos + 1U < yl->len && yl->src[yl->pos + 1U] == '}') {
                    yl->pos += 2U;
                    closed = true;
                    break;
                }
                if (yl->src[yl->pos] == '\n') ++yl->line;
                (void)ly_buf_putc(&b, yl->src[yl->pos++]);
            }
            if (!closed) {
                ly_buf_free(&b);
                yacc_err(yl->yc, sline, "unterminated %{ ... %} block");
                return YT_EOF;
            }
            if (b.oom) {
                ly_buf_free(&b);
                yacc_err(yl->yc, sline, "out of memory");
                return YT_EOF;
            }
            if (text_out != NULL) {
                *text_out = b.data != NULL ? b.data : ly_strdup("");
                if (*text_out == NULL) {
                    yacc_err(yl->yc, sline, "out of memory");
                    return YT_EOF;
                }
            } else {
                ly_buf_free(&b);
            }
            return YT_LCURL;
        }
        ++yl->pos;
        size_t s = yl->pos;
        while (yl->pos < yl->len && (isalpha((unsigned char)yl->src[yl->pos]) || yl->src[yl->pos] == '_' || yl->src[yl->pos] == '-')) {
            ++yl->pos;
        }
        if (text_out != NULL) {
            *text_out = ly_strndup(yl->src + s, yl->pos - s);
            if (*text_out == NULL) {
                yacc_err(yl->yc, sline, "out of memory");
                return YT_EOF;
            }
        }
        return YT_DIRECTIVE;
    }
    if (c == ':') { ++yl->pos; return YT_COLON; }
    if (c == '|') { ++yl->pos; return YT_BAR; }
    if (c == ';') { ++yl->pos; return YT_SEMI; }
    if (c == '<') {
        ++yl->pos;
        while (yl->pos < yl->len && isspace((unsigned char)yl->src[yl->pos])) {
            if (yl->src[yl->pos] == '\n') ++yl->line;
            ++yl->pos;
        }
        size_t s = yl->pos;
        while (yl->pos < yl->len && (isalnum((unsigned char)yl->src[yl->pos]) || yl->src[yl->pos] == '_')) {
            ++yl->pos;
        }
        size_t nlen = yl->pos - s;
        while (yl->pos < yl->len && isspace((unsigned char)yl->src[yl->pos])) {
            if (yl->src[yl->pos] == '\n') ++yl->line;
            ++yl->pos;
        }
        if (yl->pos >= yl->len || yl->src[yl->pos] != '>' || nlen == 0U) {
            yacc_err(yl->yc, sline, "malformed <type> tag");
            return YT_EOF;
        }
        ++yl->pos;
        if (text_out != NULL) {
            *text_out = ly_strndup(yl->src + s, nlen);
            if (*text_out == NULL) {
                yacc_err(yl->yc, sline, "out of memory");
                return YT_EOF;
            }
        }
        return YT_TAG;
    }
    if (c == '{') {
        struct ly_buf b;
        ly_buf_init(&b);
        if (!ylex_scan_braced(yl, &b)) {
            ly_buf_free(&b);
            yacc_err(yl->yc, sline, "unterminated '{ ... }' block");
            return YT_EOF;
        }
        if (b.oom || b.data == NULL) {
            ly_buf_free(&b);
            yacc_err(yl->yc, sline, "out of memory");
            return YT_EOF;
        }
        if (text_out != NULL) *text_out = b.data;
        else ly_buf_free(&b);
        return YT_ACTION;
    }
    if (c == '\'') {
        size_t s = yl->pos++;
        int ch = 0;
        if (yl->pos < yl->len && yl->src[yl->pos] == '\\') {
            ++yl->pos;
            if (yl->pos >= yl->len) {
                yacc_err(yl->yc, sline, "unterminated character literal");
                return YT_EOF;
            }
            char ec = yl->src[yl->pos++];
            switch (ec) {
            case 'n': ch = '\n'; break;
            case 't': ch = '\t'; break;
            case 'r': ch = '\r'; break;
            case 'f': ch = '\f'; break;
            case 'v': ch = '\v'; break;
            case 'b': ch = '\b'; break;
            case 'a': ch = '\a'; break;
            case '\'': ch = '\''; break;
            case '\\': ch = '\\'; break;
            case 'x': {
                unsigned int v = 0U;
                while (yl->pos < yl->len && isxdigit((unsigned char)yl->src[yl->pos])) {
                    char h = yl->src[yl->pos++];
                    unsigned int d = (unsigned int)(isdigit((unsigned char)h)
                        ? (h - '0') : (tolower((unsigned char)h) - 'a' + 10));
                    v = (v << 4) | d;
                }
                ch = (int)(v & 0xffU);
                break;
            }
            default:
                if (ec >= '0' && ec <= '7') {
                    unsigned int v = (unsigned int)(ec - '0');
                    for (int k = 0; k < 2 && yl->pos < yl->len
                        && yl->src[yl->pos] >= '0' && yl->src[yl->pos] <= '7'; ++k) {
                        v = (v << 3) | (unsigned int)(yl->src[yl->pos++] - '0');
                    }
                    ch = (int)(v & 0xffU);
                } else {
                    ch = (unsigned char)ec;
                }
                break;
            }
        } else if (yl->pos < yl->len) {
            ch = (unsigned char)yl->src[yl->pos++];
        }
        if (yl->pos >= yl->len || yl->src[yl->pos] != '\'') {
            yacc_err(yl->yc, sline, "unterminated character literal");
            return YT_EOF;
        }
        ++yl->pos;
        if (ch == 0) {
            yacc_err(yl->yc, sline, "NUL character literal '\\0' is not allowed as a token");
            return YT_EOF;
        }
        if (text_out != NULL) {
            *text_out = ly_strndup(yl->src + s, yl->pos - s);
            if (*text_out == NULL) {
                yacc_err(yl->yc, sline, "out of memory");
                return YT_EOF;
            }
        }
        if (val_out != NULL) *val_out = ch;
        return YT_CHAR;
    }
    if (isdigit((unsigned char)c)) {
        int v = 0;
        while (yl->pos < yl->len && isdigit((unsigned char)yl->src[yl->pos])) {
            if (v < 100000) v = v * 10 + (yl->src[yl->pos] - '0');
            ++yl->pos;
        }
        if (val_out != NULL) *val_out = v;
        return YT_NUM;
    }
    if (isalpha((unsigned char)c) || c == '_' || c == '.') {
        size_t s = yl->pos++;
        while (yl->pos < yl->len && (isalnum((unsigned char)yl->src[yl->pos]) || yl->src[yl->pos] == '_' || yl->src[yl->pos] == '.')) {
            ++yl->pos;
        }
        if (text_out != NULL) {
            *text_out = ly_strndup(yl->src + s, yl->pos - s);
            if (*text_out == NULL) {
                yacc_err(yl->yc, sline, "out of memory");
                return YT_EOF;
            }
        }
        return YT_IDENT;
    }

    yacc_err(yl->yc, sline, "unexpected character in grammar");
    ++yl->pos;
    return YT_EOF;
}

static enum ytok_kind ylex_peek(struct y_lexer *yl)
{
    if (!yl->has_peek) {
        yl->pk_kind = ylex_next(yl, &yl->pk_text, &yl->pk_val, &yl->pk_line);
        yl->has_peek = true;
    }
    return yl->pk_kind;
}

static bool ylex_next_is_colon(struct y_lexer *yl)
{
    /* Look ahead past whitespace/comments without mutating lexer state. */
    size_t saved_pos = yl->pos;
    int saved_line = yl->line;
    ylex_skip_ws(yl);
    bool is_col = (yl->pos < yl->len && yl->src[yl->pos] == ':');
    yl->pos = saved_pos;
    yl->line = saved_line;
    return is_col;
}

static bool parse_yacc_grammar(struct yacc_ctx *yc, const char *src, size_t len)
{
    struct y_lexer yl;
    memset(&yl, 0, sizeof(yl));
    yl.yc = yc;
    yl.src = src;
    yl.len = len;
    yl.line = 1;

    yc->next_tok_val = 257;
    yc->start_raw = -1;

    /* Pre-register built-in symbols: 0=$end, 1=error, 2=$accept. */
    if (y_intern_sym(yc, "$end", true, false, 0) < 0
        || y_intern_sym(yc, "error", true, false, 256) < 0
        || y_intern_sym(yc, "$accept", false, false, -1) < 0) {
        return false;
    }
    /* Reserve rule 0 for augmented rule: $accept -> start_sym. */
    if (y_add_rule(yc, 2) < 0) {
        return false;
    }

    int cur_prec = 0;
    bool seen_mark = false;

    /* Section 1: Declarations */
    while (!yc->has_error) {
        char *txt = NULL;
        int val = 0;
        int line = 0;
        enum ytok_kind k = ylex_next(&yl, &txt, &val, &line);

        if (k == YT_MARK) {
            free(txt);
            seen_mark = true;
            break;
        }
        if (k == YT_EOF) {
            free(txt);
            break;
        }
        if (k == YT_LCURL) {
            if (!yc->opt_l) {
                (void)ly_buf_printf(&yc->top_code, "#line %d \"%s\"\n", line,
                    yc->in_file != NULL ? yc->in_file : "<stdin>");
            }
            (void)ly_buf_puts(&yc->top_code, txt);
            (void)ly_buf_putc(&yc->top_code, '\n');
            free(txt);
            continue;
        }
        if (k != YT_DIRECTIVE || txt == NULL) {
            free(txt);
            yacc_err(yc, line, "expected declaration directive in section 1");
            break;
        }

        if (strcmp(txt, "union") == 0) {
            free(txt);
            char *body = NULL;
            if (ylex_next(&yl, &body, NULL, &line) != YT_ACTION || body == NULL) {
                free(body);
                yacc_err(yc, line, "expected '{ ... }' after %union");
                break;
            }
            free(yc->union_body);
            yc->union_body = body;
            yc->has_union = true;
        } else if (strcmp(txt, "start") == 0) {
            free(txt);
            char *sname = NULL;
            if (ylex_next(&yl, &sname, NULL, &line) != YT_IDENT || sname == NULL) {
                free(sname);
                yacc_err(yc, line, "expected symbol name after %start");
                break;
            }
            yc->start_raw = y_intern_sym(yc, sname, false, false, -1);
            free(sname);
        } else if (strcmp(txt, "token") == 0 || strcmp(txt, "left") == 0
                   || strcmp(txt, "right") == 0 || strcmp(txt, "nonassoc") == 0
                   || strcmp(txt, "type") == 0) {
            bool is_type = strcmp(txt, "type") == 0;
            enum y_assoc assoc = Y_ASSOC_NONE;
            int prec = 0;
            if (strcmp(txt, "left") == 0) { assoc = Y_ASSOC_LEFT; prec = ++cur_prec; }
            else if (strcmp(txt, "right") == 0) { assoc = Y_ASSOC_RIGHT; prec = ++cur_prec; }
            else if (strcmp(txt, "nonassoc") == 0) { assoc = Y_ASSOC_NONASSOC; prec = ++cur_prec; }
            free(txt);

            char *tag = NULL;
            if (ylex_peek(&yl) == YT_TAG) {
                (void)ylex_next(&yl, &tag, NULL, NULL);
            }
            if (is_type && tag == NULL) {
                yacc_err(yc, line, "%type requires <tag>");
                break;
            }
            while (!yc->has_error) {
                enum ytok_kind pk = ylex_peek(&yl);
                if (pk != YT_IDENT && pk != YT_CHAR) {
                    break;
                }
                char *sname = NULL;
                int sval = 0;
                int sline = 0;
                enum ytok_kind sk = ylex_next(&yl, &sname, &sval, &sline);
                bool is_chr = (sk == YT_CHAR);
                int sid = y_intern_sym(yc, sname, !is_type || is_chr, is_chr, is_chr ? sval : -1);
                free(sname);
                if (sid < 0) break;
                if (!is_type) {
                    yc->syms[sid].is_term = true;
                    yc->syms[sid].explicitly_declared = true;
                }
                if (prec > 0) {
                    yc->syms[sid].prec = prec;
                    yc->syms[sid].assoc = assoc;
                }
                if (tag != NULL) {
                    char *tdup = ly_strdup(tag);
                    if (tdup == NULL) {
                        yacc_err(yc, sline, "out of memory");
                        break;
                    }
                    free(yc->syms[sid].type_tag);
                    yc->syms[sid].type_tag = tdup;
                }
                if (!is_type && ylex_peek(&yl) == YT_NUM) {
                    int explicit_num = 0;
                    int nline = 0;
                    (void)ylex_next(&yl, NULL, &explicit_num, &nline);
                    if (is_chr) {
                        yacc_err(yc, nline, "character literal token cannot have an explicit number");
                        break;
                    }
                    if (explicit_num < 1 || explicit_num > 32767 || explicit_num == 256) {
                        yacc_err(yc, nline, "explicit token number out of valid range (1..32767, excluding 256)");
                        break;
                    }
                    yc->syms[sid].token_val = explicit_num;
                    if (explicit_num >= yc->next_tok_val) {
                        yc->next_tok_val = explicit_num + 1;
                    }
                }
            }
            free(tag);
        } else {
            free(txt);
            yacc_err(yc, line, "unknown % directive in section 1");
            break;
        }
    }

    if (!yc->has_error && !seen_mark) {
        yacc_err(yc, yl.line, "missing %% before rules section");
    }

    /* Section 2: Grammar Rules */
    int mid_counter = 0;
    while (!yc->has_error) {
        enum ytok_kind pk = ylex_peek(&yl);
        if (pk == YT_EOF) {
            break;
        }
        if (pk == YT_MARK) {
            (void)ylex_next(&yl, NULL, NULL, NULL);
            if (yl.pos < yl.len) {
                (void)ly_buf_append(&yc->user_code, yl.src + yl.pos, yl.len - yl.pos);
            }
            break;
        }
        if (pk == YT_SEMI) {
            (void)ylex_next(&yl, NULL, NULL, NULL);
            continue;
        }
        char *lhs_name = NULL;
        int lhs_line = 0;
        if (ylex_next(&yl, &lhs_name, NULL, &lhs_line) != YT_IDENT || lhs_name == NULL) {
            free(lhs_name);
            yacc_err(yc, lhs_line, "expected nonterminal identifier at start of rule");
            break;
        }
        int lhs_raw = y_intern_sym(yc, lhs_name, false, false, -1);
        free(lhs_name);
        if (lhs_raw < 0) break;
        if (yc->syms[lhs_raw].is_term) {
            yacc_err(yc, lhs_line, "terminal symbol cannot appear on LHS of rule");
            break;
        }
        if (yc->start_raw < 0) {
            yc->start_raw = lhs_raw;
        }
        if (ylex_next(&yl, NULL, NULL, &lhs_line) != YT_COLON) {
            yacc_err(yc, lhs_line, "expected ':' after LHS nonterminal");
            break;
        }

        /* Parse one or more '|'-separated alternatives for lhs_raw. */
        for (;;) {
            int rid = y_add_rule(yc, lhs_raw);
            if (rid < 0) break;

            char *pending_act = NULL;
            int pending_act_line = 0;

            while (!yc->has_error) {
                enum ytok_kind nk = ylex_peek(&yl);
                if (nk == YT_BAR || nk == YT_SEMI || nk == YT_MARK || nk == YT_EOF) {
                    break;
                }
                if (nk == YT_IDENT && ylex_next_is_colon(&yl)) {
                    break;
                }

                /* If we had a pending action and another grammar symbol/action follows,
                 * promote that pending action into a synthetic mid-rule nonterminal $@N.
                 * If %prec was already seen, another action/symbol after it is invalid. */
                if (pending_act != NULL && nk != YT_DIRECTIVE) {
                    if (yc->rules[rid].prec_sym_raw >= 0) {
                        yacc_err(yc, pending_act_line, "unexpected token or action after %prec");
                        break;
                    }
                    char mname[32];
                    (void)snprintf(mname, sizeof(mname), "$@%d", ++mid_counter);
                    int msym = y_intern_sym(yc, mname, false, false, -1);
                    int mrid = y_add_rule(yc, msym);
                    if (msym < 0 || mrid < 0) {
                        free(pending_act);
                        pending_act = NULL;
                        break;
                    }
                    int cur_len = yc->rules[rid].rhs_len;
                    yc->rules[mrid].is_midrule = true;
                    yc->rules[mrid].mid_ref_len = cur_len;
                    yc->rules[mrid].action = pending_act;
                    yc->rules[mrid].action_line = pending_act_line;
                    pending_act = NULL;
                    if (cur_len > 0) {
                        yc->rules[mrid].mid_ref_syms_raw = (int *)malloc((size_t)cur_len * sizeof(int));
                        if (yc->rules[mrid].mid_ref_syms_raw == NULL) {
                            yacc_err(yc, pending_act_line, "out of memory");
                            break;
                        }
                        memcpy(yc->rules[mrid].mid_ref_syms_raw, yc->rules[rid].rhs_raw,
                            (size_t)cur_len * sizeof(int));
                    }
                    if (!y_rule_push_rhs(yc, rid, msym)) break;
                }

                char *itxt = NULL;
                int ival = 0;
                int iline = 0;
                enum ytok_kind ik = ylex_next(&yl, &itxt, &ival, &iline);

                if (ik == YT_IDENT) {
                    int sid = y_intern_sym(yc, itxt, false, false, -1);
                    free(itxt);
                    if (sid < 0 || !y_rule_push_rhs(yc, rid, sid)) break;
                } else if (ik == YT_CHAR) {
                    int sid = y_intern_sym(yc, itxt, true, true, ival);
                    free(itxt);
                    if (sid < 0 || !y_rule_push_rhs(yc, rid, sid)) break;
                } else if (ik == YT_ACTION) {
                    if (pending_act != NULL) {
                        free(itxt);
                        yacc_err(yc, iline, "duplicate action in rule alternative");
                        break;
                    }
                    pending_act = itxt;
                    pending_act_line = iline;
                } else if (ik == YT_DIRECTIVE && itxt != NULL && strcmp(itxt, "prec") == 0) {
                    free(itxt);
                    char *ptxt = NULL;
                    int pval = 0;
                    int pline = 0;
                    enum ytok_kind ptk = ylex_next(&yl, &ptxt, &pval, &pline);
                    if (ptk != YT_IDENT && ptk != YT_CHAR) {
                        free(ptxt);
                        yacc_err(yc, pline, "expected terminal after %prec");
                        break;
                    }
                    int psid = y_intern_sym(yc, ptxt, ptk == YT_CHAR, ptk == YT_CHAR,
                        ptk == YT_CHAR ? pval : -1);
                    free(ptxt);
                    if (psid < 0 || !yc->syms[psid].is_term) {
                        yacc_err(yc, pline, "%prec symbol must be a terminal");
                        break;
                    }
                    yc->rules[rid].prec_sym_raw = psid;
                } else {
                    free(itxt);
                    yacc_err(yc, iline, "unexpected token in rule alternative");
                    break;
                }
            }

            if (pending_act != NULL) {
                yc->rules[rid].action = pending_act;
                yc->rules[rid].action_line = pending_act_line;
            }

            if (yc->has_error) break;
            if (ylex_peek(&yl) == YT_BAR) {
                (void)ylex_next(&yl, NULL, NULL, NULL);
                continue;
            }
            if (ylex_peek(&yl) == YT_SEMI) {
                (void)ylex_next(&yl, NULL, NULL, NULL);
            }
            break;
        }
    }

    free(yl.pk_text);

    if (!yc->has_error && (yc->top_code.oom || yc->user_code.oom)) {
        yacc_err(yc, 0, "out of memory");
    }
    if (!yc->has_error && (yc->start_raw < 0 || yc->rule_count <= 1)) {
        yacc_err(yc, 0, "grammar contains no rules");
    }
    if (!yc->has_error && yc->syms[yc->start_raw].is_term) {
        yacc_err(yc, 0, "%start symbol must be a nonterminal");
    }
    if (!yc->has_error) {
        /* Complete augmented rule 0: $accept -> start_sym */
        if (!y_rule_push_rhs(yc, 0, yc->start_raw)) {
            return false;
        }
    }
    return !yc->has_error;
}

/* -------- Symbol Compaction, FIRST Sets, and True LALR(1) -------- */

static bool finalize_symbols_and_first(struct yacc_ctx *yc)
{
    /* Assign token numbers to named terminals that did not get an explicit number. */
    for (int i = 0; i < yc->sym_count; ++i) {
        if (yc->syms[i].is_term && yc->syms[i].token_val < 0) {
            if (yc->next_tok_val > 32767) {
                yacc_err(yc, 0, "token value exceeds 16-bit signed table limit");
                return false;
            }
            yc->syms[i].token_val = yc->next_tok_val++;
        }
    }
    /* Reject duplicate numeric token values across distinct terminals. */
    for (int i = 0; i < yc->sym_count; ++i) {
        if (!yc->syms[i].is_term) continue;
        for (int j = i + 1; j < yc->sym_count; ++j) {
            if (yc->syms[j].is_term && yc->syms[i].token_val == yc->syms[j].token_val) {
                char msg[192];
                (void)snprintf(msg, sizeof(msg), "duplicate token number %d for '%s' and '%s'",
                    yc->syms[i].token_val, yc->syms[i].name, yc->syms[j].name);
                yacc_err(yc, 0, msg);
                return false;
            }
        }
    }

    int nt_cnt = 0;
    int t_cnt = 0;
    for (int i = 0; i < yc->sym_count; ++i) {
        if (yc->syms[i].is_term) ++t_cnt;
        else ++nt_cnt;
    }
    yc->num_terms = t_cnt;
    yc->num_nonterms = nt_cnt;
    yc->num_syms = t_cnt + nt_cnt;
    yc->twords = (t_cnt + 1 + 63) / 64;

    yc->compact_to_raw = (int *)malloc((size_t)yc->num_syms * sizeof(int));
    if (yc->compact_to_raw == NULL) {
        yacc_err(yc, 0, "out of memory");
        return false;
    }
    int ti = 0;
    int nti = t_cnt;
    for (int i = 0; i < yc->sym_count; ++i) {
        if (yc->syms[i].is_term) {
            yc->syms[i].compact_id = ti;
            yc->compact_to_raw[ti++] = i;
        } else {
            yc->syms[i].compact_id = nti;
            yc->compact_to_raw[nti++] = i;
        }
    }

    /* Map rules to compact ids and resolve rule precedence/associativity. */
    yc->nt_rule_cnt = (int *)calloc((size_t)nt_cnt, sizeof(int));
    yc->nt_rules = (int **)calloc((size_t)nt_cnt, sizeof(int *));
    if (yc->nt_rule_cnt == NULL || yc->nt_rules == NULL) {
        yacc_err(yc, 0, "out of memory");
        return false;
    }

    for (int r = 0; r < yc->rule_count; ++r) {
        struct y_rule *rl = &yc->rules[r];
        rl->lhs_id = yc->syms[rl->lhs_raw].compact_id;
        ++yc->nt_rule_cnt[rl->lhs_id - t_cnt];
        if (rl->rhs_len > 0) {
            rl->rhs_id = (int *)malloc((size_t)rl->rhs_len * sizeof(int));
            if (rl->rhs_id == NULL) {
                yacc_err(yc, 0, "out of memory");
                return false;
            }
            int last_term_raw = -1;
            for (int i = 0; i < rl->rhs_len; ++i) {
                int raw = rl->rhs_raw[i];
                rl->rhs_id[i] = yc->syms[raw].compact_id;
                if (yc->syms[raw].is_term) {
                    last_term_raw = raw;
                }
            }
            int psym = rl->prec_sym_raw >= 0 ? rl->prec_sym_raw : last_term_raw;
            if (psym >= 0) {
                rl->prec = yc->syms[psym].prec;
                rl->assoc = yc->syms[psym].assoc;
            }
        } else if (rl->prec_sym_raw >= 0) {
            rl->prec = yc->syms[rl->prec_sym_raw].prec;
            rl->assoc = yc->syms[rl->prec_sym_raw].assoc;
        }
    }

    for (int nt = 0; nt < nt_cnt; ++nt) {
        if (yc->nt_rule_cnt[nt] > 0) {
            yc->nt_rules[nt] = (int *)malloc((size_t)yc->nt_rule_cnt[nt] * sizeof(int));
            if (yc->nt_rules[nt] == NULL) {
                yacc_err(yc, 0, "out of memory");
                return false;
            }
        }
        yc->nt_rule_cnt[nt] = 0;
    }
    for (int r = 0; r < yc->rule_count; ++r) {
        int nt = yc->rules[r].lhs_id - t_cnt;
        yc->nt_rules[nt][yc->nt_rule_cnt[nt]++] = r;
    }

    /* Check that every nonterminal (other than $accept) has at least one rule. */
    for (int nt = 1; nt < nt_cnt; ++nt) {
        if (yc->nt_rule_cnt[nt] == 0) {
            char msg[160];
            (void)snprintf(msg, sizeof(msg), "nonterminal '%s' has no defining rules",
                yc->syms[yc->compact_to_raw[t_cnt + nt]].name);
            yacc_err(yc, 0, msg);
            return false;
        }
    }

    /* Compute nullable[] and FIRST[] bitsets. */
    yc->nullable = (bool *)calloc((size_t)yc->num_syms, sizeof(bool));
    yc->first_sets = (uint64_t *)calloc((size_t)yc->num_syms * (size_t)yc->twords, sizeof(uint64_t));
    if (yc->nullable == NULL || yc->first_sets == NULL) {
        yacc_err(yc, 0, "out of memory");
        return false;
    }
    for (int t = 0; t < t_cnt; ++t) {
        yc->first_sets[(size_t)t * (size_t)yc->twords + (size_t)(t >> 6)] |= (UINT64_C(1) << (t & 63));
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (int r = 0; r < yc->rule_count; ++r) {
            const struct y_rule *rl = &yc->rules[r];
            uint64_t *lhs_f = yc->first_sets + (size_t)rl->lhs_id * (size_t)yc->twords;
            bool all_null = true;
            for (int i = 0; i < rl->rhs_len; ++i) {
                int sid = rl->rhs_id[i];
                const uint64_t *sf = yc->first_sets + (size_t)sid * (size_t)yc->twords;
                for (int w = 0; w < yc->twords; ++w) {
                    uint64_t nw = lhs_f[w] | sf[w];
                    if (nw != lhs_f[w]) {
                        lhs_f[w] = nw;
                        changed = true;
                    }
                }
                if (!yc->nullable[sid]) {
                    all_null = false;
                    break;
                }
            }
            if (all_null && !yc->nullable[rl->lhs_id]) {
                yc->nullable[rl->lhs_id] = true;
                changed = true;
            }
        }
    }
    return true;
}

static int cmp_lr_item(const void *a, const void *b)
{
    const struct lr_item *x = (const struct lr_item *)a;
    const struct lr_item *y = (const struct lr_item *)b;
    if (x->rule != y->rule) return x->rule < y->rule ? -1 : 1;
    if (x->dot != y->dot) return x->dot < y->dot ? -1 : 1;
    return 0;
}

static uint64_t hash_kernel(const struct lr_item *k, int n)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (int i = 0; i < n; ++i) {
        h ^= (uint64_t)(uint32_t)k[i].rule;
        h *= UINT64_C(1099511628211);
        h ^= (uint64_t)(uint32_t)k[i].dot;
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static int lr0_intern_state(struct yacc_ctx *yc, const struct lr_item *kernel, int kcount)
{
    uint64_t h = hash_kernel(kernel, kcount);
    int bkt = (int)(h & (uint64_t)(yc->state_bucket_cnt - 1));
    for (int id = yc->state_buckets[bkt]; id >= 0; id = yc->states[id].hash_next) {
        if (yc->states[id].kcount == kcount
            && memcmp(yc->states[id].kernel, kernel, (size_t)kcount * sizeof(*kernel)) == 0) {
            return id;
        }
    }
    if (yc->state_count >= yc->state_cap) {
        int nc = yc->state_cap == 0 ? 64 : yc->state_cap * 2;
        if (nc > 16384) {
            yacc_err(yc, 0, "LALR(1) state limit exceeded");
            return -1;
        }
        struct lr_state *ns = (struct lr_state *)realloc(yc->states, (size_t)nc * sizeof(*ns));
        if (ns == NULL) {
            yacc_err(yc, 0, "out of memory");
            return -1;
        }
        yc->states = ns;
        yc->state_cap = nc;
    }
    int id = yc->state_count++;
    struct lr_state *st = &yc->states[id];
    memset(st, 0, sizeof(*st));
    ly_buf_init(&st->vdesc);
    st->kernel = (struct lr_item *)malloc((size_t)kcount * sizeof(*kernel));
    st->kernel_la = (uint64_t *)calloc((size_t)kcount * (size_t)yc->twords, sizeof(uint64_t));
    if (st->kernel == NULL || st->kernel_la == NULL) {
        yacc_err(yc, 0, "out of memory");
        return -1;
    }
    memcpy(st->kernel, kernel, (size_t)kcount * sizeof(*kernel));
    st->kcount = kcount;
    st->hash_next = yc->state_buckets[bkt];
    yc->state_buckets[bkt] = id;
    return id;
}

static int state_find_goto(const struct lr_state *st, int sym)
{
    for (int i = 0; i < st->ecount; ++i) {
        if (st->edges[i].sym == sym) {
            return st->edges[i].target;
        }
    }
    return -1;
}

static int state_find_kernel_idx(const struct lr_state *st, int rule, int dot)
{
    for (int k = 0; k < st->kcount; ++k) {
        if (st->kernel[k].rule == rule && st->kernel[k].dot == dot) {
            return k;
        }
    }
    return -1;
}

static bool build_lr0_automaton(struct yacc_ctx *yc)
{
    yc->state_bucket_cnt = 4096;
    yc->state_buckets = (int *)malloc((size_t)yc->state_bucket_cnt * sizeof(int));
    if (yc->state_buckets == NULL) {
        yacc_err(yc, 0, "out of memory");
        return false;
    }
    for (int i = 0; i < yc->state_bucket_cnt; ++i) {
        yc->state_buckets[i] = -1;
    }

    struct lr_item init_k = {.rule = 0, .dot = 0};
    if (lr0_intern_state(yc, &init_k, 1) < 0) {
        return false;
    }

    int max_clos = yc->rule_count + 256;
    struct lr_item *clos = (struct lr_item *)malloc((size_t)max_clos * sizeof(*clos));
    bool *nt_seen = (bool *)malloc((size_t)yc->num_nonterms * sizeof(bool));
    int *sym_used = (int *)malloc((size_t)yc->num_syms * sizeof(int));
    struct lr_item *next_k = (struct lr_item *)malloc((size_t)max_clos * sizeof(*next_k));
    if (clos == NULL || nt_seen == NULL || sym_used == NULL || next_k == NULL) {
        free(clos); free(nt_seen); free(sym_used); free(next_k);
        yacc_err(yc, 0, "out of memory");
        return false;
    }

    for (int s = 0; s < yc->state_count && !yc->has_error; ++s) {
        int kc = yc->states[s].kcount;
        if (kc + yc->rule_count > max_clos) {
            max_clos = kc + yc->rule_count + 64;
            struct lr_item *nc = (struct lr_item *)realloc(clos, (size_t)max_clos * sizeof(*nc));
            struct lr_item *nk = (struct lr_item *)realloc(next_k, (size_t)max_clos * sizeof(*nk));
            if (nc == NULL || nk == NULL) {
                free(nc != NULL ? nc : clos);
                free(nk != NULL ? nk : next_k);
                free(nt_seen); free(sym_used);
                yacc_err(yc, 0, "out of memory");
                return false;
            }
            clos = nc;
            next_k = nk;
        }
        memcpy(clos, yc->states[s].kernel, (size_t)kc * sizeof(*clos));
        int cc = kc;
        memset(nt_seen, 0, (size_t)yc->num_nonterms * sizeof(bool));

        for (int i = 0; i < cc; ++i) {
            const struct y_rule *rl = &yc->rules[clos[i].rule];
            if (clos[i].dot < rl->rhs_len) {
                int x = rl->rhs_id[clos[i].dot];
                if (x >= yc->num_terms) {
                    int nt = x - yc->num_terms;
                    if (!nt_seen[nt]) {
                        nt_seen[nt] = true;
                        for (int j = 0; j < yc->nt_rule_cnt[nt]; ++j) {
                            clos[cc++] = (struct lr_item){.rule = yc->nt_rules[nt][j], .dot = 0};
                        }
                    }
                }
            }
        }

        /* Collect unique transition symbols in deterministic order. */
        int scnt = 0;
        for (int i = 0; i < cc; ++i) {
            const struct y_rule *rl = &yc->rules[clos[i].rule];
            if (clos[i].dot < rl->rhs_len) {
                int x = rl->rhs_id[clos[i].dot];
                bool dup = false;
                for (int j = 0; j < scnt; ++j) {
                    if (sym_used[j] == x) { dup = true; break; }
                }
                if (!dup) sym_used[scnt++] = x;
            }
        }

        for (int si = 0; si < scnt && !yc->has_error; ++si) {
            int x = sym_used[si];
            int nkc = 0;
            for (int i = 0; i < cc; ++i) {
                const struct y_rule *rl = &yc->rules[clos[i].rule];
                if (clos[i].dot < rl->rhs_len && rl->rhs_id[clos[i].dot] == x) {
                    next_k[nkc++] = (struct lr_item){.rule = clos[i].rule, .dot = clos[i].dot + 1};
                }
            }
            qsort(next_k, (size_t)nkc, sizeof(*next_k), cmp_lr_item);
            /* Deduplicate sorted kernel items. */
            int uk = 0;
            for (int i = 0; i < nkc; ++i) {
                if (uk == 0 || cmp_lr_item(&next_k[i], &next_k[uk - 1]) != 0) {
                    next_k[uk++] = next_k[i];
                }
            }
            int tgt = lr0_intern_state(yc, next_k, uk);
            if (tgt < 0) break;

            struct lr_state *st = &yc->states[s];
            if (st->ecount >= st->ecap) {
                int nc = st->ecap == 0 ? 8 : st->ecap * 2;
                struct lr_edge *ne = (struct lr_edge *)realloc(st->edges, (size_t)nc * sizeof(*ne));
                if (ne == NULL) {
                    yacc_err(yc, 0, "out of memory");
                    break;
                }
                st->edges = ne;
                st->ecap = nc;
            }
            st->edges[st->ecount++] = (struct lr_edge){.sym = x, .target = tgt};
        }
    }

    free(clos);
    free(nt_seen);
    free(sym_used);
    free(next_k);
    return !yc->has_error;
}

static void lr1_closure_work(
    const struct yacc_ctx *yc,
    const struct lr_item *seeds,
    const uint64_t *seed_la,
    int seed_cnt,
    uint64_t *clos_la,
    int *queue,
    bool *in_q,
    uint64_t *beta_la
)
{
    int tw = yc->twords;
    int total = seed_cnt + yc->rule_count;
    memset(clos_la, 0, (size_t)total * (size_t)tw * sizeof(uint64_t));
    memset(in_q, 0, (size_t)total * sizeof(bool));

    int qh = 0;
    int qt = 0;
    for (int i = 0; i < seed_cnt; ++i) {
        memcpy(clos_la + (size_t)i * (size_t)tw, seed_la + (size_t)i * (size_t)tw,
            (size_t)tw * sizeof(uint64_t));
        queue[qt++] = i;
        in_q[i] = true;
    }

    while (qh != qt) {
        int idx = queue[qh++];
        if (qh == total + 1) qh = 0;
        in_q[idx] = false;

        int rule = idx < seed_cnt ? seeds[idx].rule : (idx - seed_cnt);
        int dot = idx < seed_cnt ? seeds[idx].dot : 0;
        const struct y_rule *rl = &yc->rules[rule];
        if (dot >= rl->rhs_len) continue;
        int B = rl->rhs_id[dot];
        if (B < yc->num_terms) continue;

        /* Compute FIRST(rhs[dot+1 .. end] followed by clos_la[idx]). */
        memset(beta_la, 0, (size_t)tw * sizeof(uint64_t));
        bool all_null = true;
        for (int p = dot + 1; p < rl->rhs_len; ++p) {
            int sid = rl->rhs_id[p];
            const uint64_t *sf = yc->first_sets + (size_t)sid * (size_t)tw;
            for (int w = 0; w < tw; ++w) beta_la[w] |= sf[w];
            if (!yc->nullable[sid]) {
                all_null = false;
                break;
            }
        }
        if (all_null) {
            const uint64_t *ila = clos_la + (size_t)idx * (size_t)tw;
            for (int w = 0; w < tw; ++w) beta_la[w] |= ila[w];
        }

        int nt = B - yc->num_terms;
        for (int j = 0; j < yc->nt_rule_cnt[nt]; ++j) {
            int r2 = yc->nt_rules[nt][j];
            int dst = seed_cnt + r2;
            uint64_t *dla = clos_la + (size_t)dst * (size_t)tw;
            bool added = false;
            for (int w = 0; w < tw; ++w) {
                uint64_t nw = dla[w] | beta_la[w];
                if (nw != dla[w]) {
                    dla[w] = nw;
                    added = true;
                }
            }
            if (added && !in_q[dst]) {
                queue[qt++] = dst;
                if (qt == total + 1) qt = 0;
                in_q[dst] = true;
            }
        }
    }
}

static bool compute_lalr1_lookaheads(struct yacc_ctx *yc)
{
    int tw = yc->twords;
    int dummy_bit = yc->num_terms;
    uint64_t dummy_mask = UINT64_C(1) << (dummy_bit & 63);
    int dummy_word = dummy_bit >> 6;

    /* Initial lookahead: state 0 kernel item 0 ($accept -> . start) gets $end (bit 0). */
    yc->states[0].kernel_la[0] |= UINT64_C(1);

    struct prop_edge *props = NULL;
    size_t pcnt = 0U;
    size_t pcap = 0U;

    int total = 1 + yc->rule_count;
    uint64_t *clos_la = (uint64_t *)malloc((size_t)total * (size_t)tw * sizeof(uint64_t));
    int *queue = (int *)malloc((size_t)(total + 1) * sizeof(int));
    bool *in_q = (bool *)malloc((size_t)total * sizeof(bool));
    uint64_t *seed_la = (uint64_t *)calloc((size_t)tw, sizeof(uint64_t));
    uint64_t *beta_la = (uint64_t *)malloc((size_t)tw * sizeof(uint64_t));
    if (clos_la == NULL || queue == NULL || in_q == NULL || seed_la == NULL || beta_la == NULL) {
        free(clos_la); free(queue); free(in_q); free(seed_la); free(beta_la);
        yacc_err(yc, 0, "out of memory");
        return false;
    }
    seed_la[dummy_word] = dummy_mask;

    for (int s = 0; s < yc->state_count && !yc->has_error; ++s) {
        for (int k = 0; k < yc->states[s].kcount && !yc->has_error; ++k) {
            struct lr_item seed = yc->states[s].kernel[k];
            lr1_closure_work(yc, &seed, seed_la, 1, clos_la, queue, in_q, beta_la);

            for (int idx = 0; idx < total; ++idx) {
                const uint64_t *la = clos_la + (size_t)idx * (size_t)tw;
                bool nonempty = false;
                for (int w = 0; w < tw; ++w) {
                    if (la[w] != 0U) { nonempty = true; break; }
                }
                if (!nonempty) continue;

                int r = idx == 0 ? seed.rule : (idx - 1);
                int d = idx == 0 ? seed.dot : 0;
                const struct y_rule *rl = &yc->rules[r];
                if (d >= rl->rhs_len) continue;

                int x = rl->rhs_id[d];
                int t = state_find_goto(&yc->states[s], x);
                if (t < 0) continue;
                int k2 = state_find_kernel_idx(&yc->states[t], r, d + 1);
                if (k2 < 0) continue;

                if ((la[dummy_word] & dummy_mask) != 0U) {
                    if (pcnt >= pcap) {
                        size_t nc = pcap == 0U ? 128U : pcap * 2U;
                        struct prop_edge *np = (struct prop_edge *)realloc(props, nc * sizeof(*np));
                        if (np == NULL) {
                            yacc_err(yc, 0, "out of memory");
                            break;
                        }
                        props = np;
                        pcap = nc;
                    }
                    props[pcnt++] = (struct prop_edge){.from_s = s, .from_k = k, .to_s = t, .to_k = k2};
                }
                uint64_t *dst_la = yc->states[t].kernel_la + (size_t)k2 * (size_t)tw;
                for (int w = 0; w < tw; ++w) {
                    uint64_t bits = la[w];
                    if (w == dummy_word) bits &= ~dummy_mask;
                    dst_la[w] |= bits;
                }
            }
        }
    }

    /* Fixed-point propagation of lookaheads along all recorded edges. */
    bool changed = !yc->has_error;
    while (changed) {
        changed = false;
        for (size_t i = 0U; i < pcnt; ++i) {
            const struct prop_edge *e = &props[i];
            const uint64_t *src = yc->states[e->from_s].kernel_la + (size_t)e->from_k * (size_t)tw;
            uint64_t *dst = yc->states[e->to_s].kernel_la + (size_t)e->to_k * (size_t)tw;
            for (int w = 0; w < tw; ++w) {
                uint64_t nw = dst[w] | src[w];
                if (nw != dst[w]) {
                    dst[w] = nw;
                    changed = true;
                }
            }
        }
    }

    free(props);
    free(clos_la);
    free(queue);
    free(in_q);
    free(seed_la);
    free(beta_la);
    return !yc->has_error;
}

static int cmp_act_entry(const void *a, const void *b)
{
    const struct y_act_entry *x = (const struct y_act_entry *)a;
    const struct y_act_entry *y = (const struct y_act_entry *)b;
    return x->tok_val < y->tok_val ? -1 : (x->tok_val > y->tok_val ? 1 : 0);
}

static bool build_action_goto_tables(struct yacc_ctx *yc)
{
    int tw = yc->twords;
    int max_k = 1;
    for (int s = 0; s < yc->state_count; ++s) {
        if (yc->states[s].kcount > max_k) max_k = yc->states[s].kcount;
    }
    int max_tot = max_k + yc->rule_count;
    uint64_t *clos_la = (uint64_t *)malloc((size_t)max_tot * (size_t)tw * sizeof(uint64_t));
    int *queue = (int *)malloc((size_t)(max_tot + 1) * sizeof(int));
    bool *in_q = (bool *)malloc((size_t)max_tot * sizeof(bool));
    uint64_t *beta_la = (uint64_t *)malloc((size_t)tw * sizeof(uint64_t));
    uint64_t *red_la = (uint64_t *)malloc((size_t)yc->rule_count * (size_t)tw * sizeof(uint64_t));
    int *row_act = (int *)malloc((size_t)yc->num_terms * sizeof(int));
    if (clos_la == NULL || queue == NULL || in_q == NULL || beta_la == NULL
        || red_la == NULL || row_act == NULL) {
        free(clos_la); free(queue); free(in_q); free(beta_la); free(red_la); free(row_act);
        yacc_err(yc, 0, "out of memory");
        return false;
    }

    for (int s = 0; s < yc->state_count && !yc->has_error; ++s) {
        struct lr_state *st = &yc->states[s];
        lr1_closure_work(yc, st->kernel, st->kernel_la, st->kcount, clos_la, queue, in_q, beta_la);

        if (yc->opt_v) {
            (void)ly_buf_printf(&st->vdesc, "state %d\n", s);
            for (int k = 0; k < st->kcount; ++k) {
                const struct y_rule *rl = &yc->rules[st->kernel[k].rule];
                (void)ly_buf_printf(&st->vdesc, "\t%s :", yc->syms[rl->lhs_raw].name);
                for (int i = 0; i <= rl->rhs_len; ++i) {
                    if (i == st->kernel[k].dot) (void)ly_buf_puts(&st->vdesc, " .");
                    if (i < rl->rhs_len) {
                        (void)ly_buf_printf(&st->vdesc, " %s", yc->syms[rl->rhs_raw[i]].name);
                    }
                }
                (void)ly_buf_printf(&st->vdesc, "  (%d)\n", st->kernel[k].rule);
            }
            (void)ly_buf_putc(&st->vdesc, '\n');
        }

        /* Collect full lookahead sets for every completed (reducible) rule in state s. */
        memset(red_la, 0, (size_t)yc->rule_count * (size_t)tw * sizeof(uint64_t));
        int tot = st->kcount + yc->rule_count;
        for (int idx = 0; idx < tot; ++idx) {
            int r = idx < st->kcount ? st->kernel[idx].rule : (idx - st->kcount);
            int d = idx < st->kcount ? st->kernel[idx].dot : 0;
            if (d == yc->rules[r].rhs_len) {
                const uint64_t *src = clos_la + (size_t)idx * (size_t)tw;
                uint64_t *dst = red_la + (size_t)r * (size_t)tw;
                for (int w = 0; w < tw; ++w) dst[w] |= src[w];
            }
        }

        /* Compute per-terminal action with POSIX conflict resolution. */
        const int y_act_nonassoc = -32767;
        bool has_nonassoc_err = false;
        for (int t = 0; t < yc->num_terms; ++t) {
            row_act[t] = 0;
            int sh = state_find_goto(st, t);
            if (sh >= 0) {
                row_act[t] = sh + 1; /* shift to sh */
            }
            const struct y_sym *tsym = &yc->syms[yc->compact_to_raw[t]];

            for (int r = 0; r < yc->rule_count; ++r) {
                if ((red_la[(size_t)r * (size_t)tw + (size_t)(t >> 6)] & (UINT64_C(1) << (t & 63))) == 0U) {
                    continue;
                }
                int cand = (r == 0 && t == 0) ? 32767 : -r;
                if (row_act[t] == 0) {
                    row_act[t] = cand;
                } else if (row_act[t] == y_act_nonassoc) {
                    /* %nonassoc error already decided on this terminal; ignore later rules. */
                } else if (row_act[t] > 0 && row_act[t] < 32767 && cand < 0) {
                    /* Shift/Reduce conflict on terminal t against rule r. */
                    int rprec = yc->rules[r].prec;
                    int tprec = tsym->prec;
                    if (rprec > 0 && tprec > 0) {
                        if (tprec > rprec) {
                            /* Shift wins by precedence. */
                        } else if (rprec > tprec) {
                            row_act[t] = cand; /* Reduce wins by precedence. */
                        } else if (tsym->assoc == Y_ASSOC_LEFT) {
                            row_act[t] = cand;
                        } else if (tsym->assoc == Y_ASSOC_RIGHT) {
                            /* Shift wins. */
                        } else {
                            /* %nonassoc -> syntax error, no conflict reported. */
                            row_act[t] = y_act_nonassoc;
                            has_nonassoc_err = true;
                        }
                    } else {
                        ++yc->sr_conflicts;
                        if (yc->opt_v) {
                            (void)ly_buf_printf(&st->vdesc,
                                "\t%s: shift/reduce conflict (shift %d, reduce %d) -> shift\n",
                                tsym->name, row_act[t] - 1, r);
                        }
                    }
                } else if ((row_act[t] < 0 || row_act[t] == 32767) && cand < 0) {
                    /* Reduce/Reduce conflict (including accept vs reduce on $end): earlier rule wins. */
                    ++yc->rr_conflicts;
                    if (yc->opt_v) {
                        if (row_act[t] == 32767) {
                            (void)ly_buf_printf(&st->vdesc,
                                "\t%s: reduce/reduce conflict (accept, reduce %d) -> accept\n",
                                tsym->name, r);
                        } else {
                            (void)ly_buf_printf(&st->vdesc,
                                "\t%s: reduce/reduce conflict (reduce %d, reduce %d) -> reduce %d\n",
                                tsym->name, -row_act[t], r, -row_act[t]);
                        }
                    }
                }
            }
            if (row_act[t] == y_act_nonassoc) {
                row_act[t] = 0;
            }
        }

        /* Pure-reduce optimization: if a state has NO shifts, NO accept, and at most one
         * reduction rule across all terminals, store it as def_red[s] with 0 sparse rows. */
        int only_red = 0;
        bool pure_reduce = !has_nonassoc_err;
        int non_err_cnt = 0;
        for (int t = 0; t < yc->num_terms; ++t) {
            int a = row_act[t];
            if (a == 0) continue;
            ++non_err_cnt;
            if (a > 0) {
                pure_reduce = false;
            } else if (only_red == 0) {
                only_red = -a;
            } else if (only_red != -a) {
                pure_reduce = false;
            }
        }

        if (pure_reduce && only_red > 0) {
            st->def_red = only_red;
            st->act_cnt = 0;
            if (yc->opt_v) {
                (void)ly_buf_printf(&st->vdesc, "\t.  reduce %d\n", only_red);
            }
        } else {
            st->def_red = 0;
            if (non_err_cnt > 0) {
                st->acts = (struct y_act_entry *)malloc((size_t)non_err_cnt * sizeof(*st->acts));
                if (st->acts == NULL) {
                    yacc_err(yc, 0, "out of memory");
                    break;
                }
                int idx = 0;
                for (int t = 0; t < yc->num_terms; ++t) {
                    int a = row_act[t];
                    if (a == 0) continue;
                    const struct y_sym *tsym = &yc->syms[yc->compact_to_raw[t]];
                    st->acts[idx++] = (struct y_act_entry){
                        .tok_val = tsym->token_val,
                        .term_id = t,
                        .action = a,
                    };
                    if (yc->opt_v) {
                        if (a == 32767) {
                            (void)ly_buf_printf(&st->vdesc, "\t%s  accept\n", tsym->name);
                        } else if (a > 0) {
                            (void)ly_buf_printf(&st->vdesc, "\t%s  shift %d\n", tsym->name, a - 1);
                        } else {
                            (void)ly_buf_printf(&st->vdesc, "\t%s  reduce %d\n", tsym->name, -a);
                        }
                    }
                }
                st->act_cnt = idx;
                qsort(st->acts, (size_t)st->act_cnt, sizeof(*st->acts), cmp_act_entry);
            }
        }

        /* Collect GOTO entries for nonterminals. */
        int gcnt = 0;
        for (int i = 0; i < st->ecount; ++i) {
            if (st->edges[i].sym >= yc->num_terms) ++gcnt;
        }
        if (gcnt > 0) {
            st->gotos = (struct y_goto_entry *)malloc((size_t)gcnt * sizeof(*st->gotos));
            if (st->gotos == NULL) {
                yacc_err(yc, 0, "out of memory");
                break;
            }
            int gi = 0;
            for (int i = 0; i < st->ecount; ++i) {
                if (st->edges[i].sym >= yc->num_terms) {
                    int nt = st->edges[i].sym - yc->num_terms;
                    st->gotos[gi++] = (struct y_goto_entry){.nt_idx = nt, .target = st->edges[i].target};
                    if (yc->opt_v) {
                        (void)ly_buf_printf(&st->vdesc, "\t%s  goto %d\n",
                            yc->syms[yc->compact_to_raw[st->edges[i].sym]].name,
                            st->edges[i].target);
                    }
                }
            }
            st->goto_cnt = gi;
        }
        if (yc->opt_v) {
            (void)ly_buf_putc(&st->vdesc, '\n');
            if (st->vdesc.oom) {
                yacc_err(yc, 0, "out of memory");
                break;
            }
        }
    }

    free(clos_la);
    free(queue);
    free(in_q);
    free(beta_la);
    free(red_la);
    free(row_act);
    return !yc->has_error;
}

/* -------- Action Rewriting & Code Generation -------- */

static bool emit_rewritten_action(struct yacc_ctx *yc, const struct y_rule *rl, struct ly_buf *out)
{
    const char *p = rl->action;
    if (p == NULL) {
        return true;
    }
    int ref_len = rl->is_midrule ? rl->mid_ref_len : rl->rhs_len;
    const int *ref_syms = rl->is_midrule ? rl->mid_ref_syms_raw : rl->rhs_raw;

    while (*p != '\0') {
        if (*p == '"' || *p == '\'') {
            char q = *p;
            (void)ly_buf_putc(out, *p++);
            while (*p != '\0') {
                char sc = *p++;
                (void)ly_buf_putc(out, sc);
                if (sc == '\\' && *p != '\0') {
                    (void)ly_buf_putc(out, *p++);
                } else if (sc == q) {
                    break;
                }
            }
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            (void)ly_buf_append(out, "/*", 2U);
            p += 2;
            while (*p != '\0') {
                if (p[0] == '*' && p[1] == '/') {
                    (void)ly_buf_append(out, "*/", 2U);
                    p += 2;
                    break;
                }
                (void)ly_buf_putc(out, *p++);
            }
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            while (*p != '\0' && *p != '\n') (void)ly_buf_putc(out, *p++);
            continue;
        }
        if (*p == '$') {
            const char *q = p + 1;
            char explicit_tag[128];
            explicit_tag[0] = '\0';
            if (*q == '<') {
                ++q;
                size_t tl = 0U;
                while (*q != '\0' && *q != '>') {
                    if (tl + 1U < sizeof(explicit_tag)) explicit_tag[tl++] = *q;
                    ++q;
                }
                explicit_tag[tl] = '\0';
                if (*q == '>') ++q;
            }
            if (*q == '$') {
                ++q;
                const char *tag = explicit_tag[0] != '\0'
                    ? explicit_tag : yc->syms[rl->lhs_raw].type_tag;
                if (tag != NULL && tag[0] != '\0') {
                    (void)ly_buf_printf(out, "(yyval.%s)", tag);
                } else {
                    (void)ly_buf_puts(out, "yyval");
                }
                p = q;
                continue;
            }
            if (isdigit((unsigned char)*q) || (*q == '-' && isdigit((unsigned char)q[1]))) {
                bool neg = false;
                if (*q == '-') { neg = true; ++q; }
                unsigned int uval = 0U;
                while (isdigit((unsigned char)*q)) {
                    if (uval > 100000U) {
                        yacc_err(yc, rl->action_line, "semantic value $n out of range");
                        return false;
                    }
                    uval = uval * 10U + (unsigned int)(*q - '0');
                    ++q;
                }
                int idx = neg ? -(int)uval : (int)uval;
                if (idx > ref_len) {
                    yacc_err(yc, rl->action_line, "semantic value $n exceeds RHS length");
                    return false;
                }
                int off = idx - ref_len;
                const char *tag = NULL;
                if (explicit_tag[0] != '\0') {
                    tag = explicit_tag;
                } else if (idx >= 1 && idx <= ref_len) {
                    tag = yc->syms[ref_syms[idx - 1]].type_tag;
                }
                if (tag != NULL && tag[0] != '\0') {
                    (void)ly_buf_printf(out, "(yyvsp[%d].%s)", off, tag);
                } else {
                    (void)ly_buf_printf(out, "yyvsp[%d]", off);
                }
                p = q;
                continue;
            }
        }
        (void)ly_buf_putc(out, *p++);
    }
    return true;
}

static void emit_prefix_defines(const struct yacc_ctx *yc, struct ly_buf *out)
{
    if (strcmp(yc->sym_prefix, "yy") == 0) {
        return;
    }
    const char *p = yc->sym_prefix;
    (void)ly_buf_printf(out,
        "#define yyparse %sparse\n"
        "#define yylex %slex\n"
        "#define yyerror %serror\n"
        "#define yylval %slval\n"
        "#define yychar %schar\n"
        "#define yydebug %sdebug\n"
        "#define yynerrs %snerrs\n\n",
        p, p, p, p, p, p, p);
}

static void emit_token_header_defs(const struct yacc_ctx *yc, struct ly_buf *out)
{
    for (int i = 2; i < yc->sym_count; ++i) {
        const struct y_sym *s = &yc->syms[i];
        if (s->is_term && !s->is_char_lit && s->token_val > 0) {
            (void)ly_buf_printf(out, "#define %s %d\n", s->name, s->token_val);
        }
    }
    (void)ly_buf_putc(out, '\n');
    if (yc->has_union) {
        (void)ly_buf_printf(out,
            "#ifndef YYSTYPE_IS_DECLARED\n"
            "#define YYSTYPE_IS_DECLARED 1\n"
            "typedef union %s YYSTYPE;\n"
            "#endif\n",
            yc->union_body);
    } else {
        (void)ly_buf_puts(out,
            "#ifndef YYSTYPE\n"
            "#define YYSTYPE int\n"
            "#endif\n");
    }
}

static void emit_yacc_h(const struct yacc_ctx *yc, struct ly_buf *out)
{
    (void)ly_buf_puts(out, "/* Generated by micros POSIX yacc */\n");
    emit_token_header_defs(yc, out);
    (void)ly_buf_printf(out, "extern YYSTYPE %slval;\n", yc->sym_prefix);
}

static bool emit_yacc_c(struct yacc_ctx *yc, struct ly_buf *out)
{
    (void)ly_buf_puts(out,
        "/* Generated by micros POSIX yacc */\n"
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n\n"
    );
    emit_prefix_defines(yc, out);
    if (yc->opt_t) {
        (void)ly_buf_puts(out, "#ifndef YYDEBUG\n#define YYDEBUG 1\n#endif\n");
    } else {
        (void)ly_buf_puts(out, "#ifndef YYDEBUG\n#define YYDEBUG 0\n#endif\n");
    }
    if (yc->top_code.len > 0U) {
        (void)ly_buf_append(out, yc->top_code.data, yc->top_code.len);
        (void)ly_buf_putc(out, '\n');
    }
    emit_token_header_defs(yc, out);
    (void)ly_buf_putc(out, '\n');

    (void)ly_buf_puts(out,
        "extern int yylex(void);\n"
        "extern int yyerror(const char *);\n\n"
        "YYSTYPE yylval;\n"
        "int yychar = -1;\n"
        "int yynerrs = 0;\n"
        "int yydebug = 0;\n\n"
        "#ifndef YYINITDEPTH\n"
        "#define YYINITDEPTH 64\n"
        "#endif\n"
        "#ifndef YYMAXDEPTH\n"
        "#define YYMAXDEPTH 10000\n"
        "#endif\n"
        "#define YYERRCODE 256\n"
        "#define YYACCEPT_ACT 32767\n\n"
    );

    /* Rule metadata tables: yy_rule_lhs (nt_idx), yy_rule_len */
    (void)ly_buf_printf(out, "static const short yy_rule_lhs[%d] = {\n", yc->rule_count);
    for (int r = 0; r < yc->rule_count; ++r) {
        (void)ly_buf_printf(out, "%5d%s%s",
            yc->rules[r].lhs_id - yc->num_terms,
            r + 1 < yc->rule_count ? "," : "",
            (r % 12 == 11 || r + 1 == yc->rule_count) ? "\n" : "");
    }
    (void)ly_buf_puts(out, "};\n\n");

    (void)ly_buf_printf(out, "static const short yy_rule_len[%d] = {\n", yc->rule_count);
    for (int r = 0; r < yc->rule_count; ++r) {
        (void)ly_buf_printf(out, "%5d%s%s",
            yc->rules[r].rhs_len,
            r + 1 < yc->rule_count ? "," : "",
            (r % 12 == 11 || r + 1 == yc->rule_count) ? "\n" : "");
    }
    (void)ly_buf_puts(out, "};\n\n");

    /* Default reductions & sparse ACTION rows */
    int scnt = yc->state_count;
    int total_acts = 0;
    int total_gotos = 0;
    for (int s = 0; s < scnt; ++s) {
        total_acts += yc->states[s].act_cnt;
        total_gotos += yc->states[s].goto_cnt;
    }

    (void)ly_buf_printf(out, "static const short yy_def_red[%d] = {\n", scnt);
    for (int s = 0; s < scnt; ++s) {
        (void)ly_buf_printf(out, "%5d%s%s",
            yc->states[s].def_red,
            s + 1 < scnt ? "," : "",
            (s % 12 == 11 || s + 1 == scnt) ? "\n" : "");
    }
    (void)ly_buf_puts(out, "};\n\n");

    (void)ly_buf_printf(out, "static const int yy_act_off[%d] = {\n", scnt);
    int cur = 0;
    for (int s = 0; s < scnt; ++s) {
        (void)ly_buf_printf(out, "%6d%s%s", cur, s + 1 < scnt ? "," : "",
            (s % 10 == 9 || s + 1 == scnt) ? "\n" : "");
        cur += yc->states[s].act_cnt;
    }
    (void)ly_buf_puts(out, "};\n");

    (void)ly_buf_printf(out, "static const short yy_act_len[%d] = {\n", scnt);
    for (int s = 0; s < scnt; ++s) {
        (void)ly_buf_printf(out, "%5d%s%s", yc->states[s].act_cnt, s + 1 < scnt ? "," : "",
            (s % 12 == 11 || s + 1 == scnt) ? "\n" : "");
    }
    (void)ly_buf_puts(out, "};\n");

    int atab = total_acts > 0 ? total_acts : 1;
    (void)ly_buf_printf(out, "static const short yy_act_tok[%d] = {\n", atab);
    if (total_acts == 0) {
        (void)ly_buf_puts(out, "  0\n");
    } else {
        int k = 0;
        for (int s = 0; s < scnt; ++s) {
            for (int i = 0; i < yc->states[s].act_cnt; ++i) {
                ++k;
                (void)ly_buf_printf(out, "%6d%s%s", yc->states[s].acts[i].tok_val,
                    k < total_acts ? "," : "", (k % 10 == 0 || k == total_acts) ? "\n" : "");
            }
        }
    }
    (void)ly_buf_puts(out, "};\n");

    (void)ly_buf_printf(out, "static const short yy_act_val[%d] = {\n", atab);
    if (total_acts == 0) {
        (void)ly_buf_puts(out, "  0\n");
    } else {
        int k = 0;
        for (int s = 0; s < scnt; ++s) {
            for (int i = 0; i < yc->states[s].act_cnt; ++i) {
                ++k;
                (void)ly_buf_printf(out, "%6d%s%s", yc->states[s].acts[i].action,
                    k < total_acts ? "," : "", (k % 10 == 0 || k == total_acts) ? "\n" : "");
            }
        }
    }
    (void)ly_buf_puts(out, "};\n\n");

    /* Sparse GOTO rows */
    (void)ly_buf_printf(out, "static const int yy_goto_off[%d] = {\n", scnt);
    cur = 0;
    for (int s = 0; s < scnt; ++s) {
        (void)ly_buf_printf(out, "%6d%s%s", cur, s + 1 < scnt ? "," : "",
            (s % 10 == 9 || s + 1 == scnt) ? "\n" : "");
        cur += yc->states[s].goto_cnt;
    }
    (void)ly_buf_puts(out, "};\n");

    (void)ly_buf_printf(out, "static const short yy_goto_len[%d] = {\n", scnt);
    for (int s = 0; s < scnt; ++s) {
        (void)ly_buf_printf(out, "%5d%s%s", yc->states[s].goto_cnt, s + 1 < scnt ? "," : "",
            (s % 12 == 11 || s + 1 == scnt) ? "\n" : "");
    }
    (void)ly_buf_puts(out, "};\n");

    int gtab = total_gotos > 0 ? total_gotos : 1;
    (void)ly_buf_printf(out, "static const short yy_goto_lhs[%d] = {\n", gtab);
    if (total_gotos == 0) {
        (void)ly_buf_puts(out, "  0\n");
    } else {
        int k = 0;
        for (int s = 0; s < scnt; ++s) {
            for (int i = 0; i < yc->states[s].goto_cnt; ++i) {
                ++k;
                (void)ly_buf_printf(out, "%5d%s%s", yc->states[s].gotos[i].nt_idx,
                    k < total_gotos ? "," : "", (k % 12 == 0 || k == total_gotos) ? "\n" : "");
            }
        }
    }
    (void)ly_buf_puts(out, "};\n");

    (void)ly_buf_printf(out, "static const short yy_goto_dst[%d] = {\n", gtab);
    if (total_gotos == 0) {
        (void)ly_buf_puts(out, "  0\n");
    } else {
        int k = 0;
        for (int s = 0; s < scnt; ++s) {
            for (int i = 0; i < yc->states[s].goto_cnt; ++i) {
                ++k;
                (void)ly_buf_printf(out, "%5d%s%s", yc->states[s].gotos[i].target,
                    k < total_gotos ? "," : "", (k % 12 == 0 || k == total_gotos) ? "\n" : "");
            }
        }
    }
    (void)ly_buf_puts(out, "};\n\n");

    /* Lookup helpers + yyparse() */
    (void)ly_buf_puts(out,
        "static int yy_lookup_act(int state, int tok)\n"
        "{\n"
        "    int lo = yy_act_off[state];\n"
        "    int hi = lo + yy_act_len[state] - 1;\n"
        "    while (lo <= hi) {\n"
        "        int mid = lo + (hi - lo) / 2;\n"
        "        int t = yy_act_tok[mid];\n"
        "        if (t == tok) return yy_act_val[mid];\n"
        "        if (t < tok) lo = mid + 1;\n"
        "        else hi = mid - 1;\n"
        "    }\n"
        "    return 0;\n"
        "}\n\n"
        "static int yy_lookup_goto(int state, int nt)\n"
        "{\n"
        "    int off = yy_goto_off[state];\n"
        "    int len = yy_goto_len[state];\n"
        "    for (int i = 0; i < len; ++i) {\n"
        "        if (yy_goto_lhs[off + i] == nt) return yy_goto_dst[off + i];\n"
        "    }\n"
        "    return -1;\n"
        "}\n\n"
        "int yyparse(void)\n"
        "{\n"
        "    short yyssa[YYINITDEPTH];\n"
        "    YYSTYPE yyvsa[YYINITDEPTH];\n"
        "    short *yyss = yyssa;\n"
        "    YYSTYPE *yyvs = yyvsa;\n"
        "    int yycap = YYINITDEPTH;\n"
        "    int yytop = 0;\n"
        "    int yystate = 0;\n"
        "    int yyerrstatus = 0;\n"
        "    int yyrc = 0;\n"
        "    YYSTYPE yyval;\n"
        "    memset(&yyval, 0, sizeof(yyval));\n"
        "    yychar = -1;\n"
        "    yynerrs = 0;\n"
        "    yyss[0] = 0;\n"
        "    yyvs[0] = yyval;\n\n"
        "#define YYACCEPT do { yyrc = 0; goto yyreturn; } while (0)\n"
        "#define YYABORT do { yyrc = 1; goto yyreturn; } while (0)\n"
        "#define YYERROR goto yyerrlab1\n"
        "#define yyerrok (yyerrstatus = 0)\n"
        "#define yyclearin (yychar = -1)\n"
        "#define YY_ENSURE_STACK() do { \\\n"
        "    if (yytop + 1 >= yycap) { \\\n"
        "        int yy_nc = yycap * 2; \\\n"
        "        if (yy_nc > YYMAXDEPTH) yy_nc = YYMAXDEPTH; \\\n"
        "        if (yytop + 1 >= yy_nc) { \\\n"
        "            (void)yyerror(\"yacc stack overflow\"); \\\n"
        "            yyrc = 1; goto yyreturn; \\\n"
        "        } \\\n"
        "        short *yy_nss = (short *)malloc((size_t)yy_nc * sizeof(short)); \\\n"
        "        YYSTYPE *yy_nvs = (YYSTYPE *)malloc((size_t)yy_nc * sizeof(YYSTYPE)); \\\n"
        "        if (yy_nss == NULL || yy_nvs == NULL) { \\\n"
        "            free(yy_nss); free(yy_nvs); \\\n"
        "            (void)yyerror(\"out of memory\"); \\\n"
        "            yyrc = 1; goto yyreturn; \\\n"
        "        } \\\n"
        "        memcpy(yy_nss, yyss, (size_t)(yytop + 1) * sizeof(short)); \\\n"
        "        memcpy(yy_nvs, yyvs, (size_t)(yytop + 1) * sizeof(YYSTYPE)); \\\n"
        "        if (yyss != yyssa) free(yyss); \\\n"
        "        if (yyvs != yyvsa) free(yyvs); \\\n"
        "        yyss = yy_nss; yyvs = yy_nvs; yycap = yy_nc; \\\n"
        "    } \\\n"
        "} while (0)\n\n"
        "    for (;;) {\n"
        "        int yyact = 0;\n"
        "        if (yy_def_red[yystate] > 0) {\n"
        "            yyact = -yy_def_red[yystate];\n"
        "        } else {\n"
        "            if (yychar < 0) {\n"
        "                yychar = yylex();\n"
        "                if (yychar < 0) yychar = 0;\n"
        "            }\n"
        "            yyact = yy_lookup_act(yystate, yychar);\n"
        "        }\n"
        "        if (yyact == YYACCEPT_ACT) {\n"
        "            yyrc = 0;\n"
        "            goto yyreturn;\n"
        "        }\n"
        "        if (yyact > 0) {\n"
        "            int yynext = yyact - 1;\n"
        "            if (YYDEBUG && yydebug) {\n"
        "                (void)fprintf(stderr, \"yydebug: state %d shift token %d -> state %d\\n\", yystate, yychar, yynext);\n"
        "            }\n"
        "            YY_ENSURE_STACK();\n"
        "            ++yytop;\n"
        "            yyss[yytop] = (short)yynext;\n"
        "            yyvs[yytop] = yylval;\n"
        "            yystate = yynext;\n"
        "            yychar = -1;\n"
        "            if (yyerrstatus > 0) --yyerrstatus;\n"
        "            continue;\n"
        "        }\n"
        "        if (yyact < 0) {\n"
        "            int yyrule = -yyact;\n"
        "            int yylen = yy_rule_len[yyrule];\n"
        "            YYSTYPE *yyvsp = &yyvs[yytop];\n"
        "            if (YYDEBUG && yydebug) {\n"
        "                (void)fprintf(stderr, \"yydebug: state %d reduce rule %d (len %d)\\n\", yystate, yyrule, yylen);\n"
        "            }\n"
        "            if (yylen > 0) {\n"
        "                yyval = yyvsp[1 - yylen];\n"
        "            } else {\n"
        "                memset(&yyval, 0, sizeof(yyval));\n"
        "            }\n"
        "            switch (yyrule) {\n"
    );

    for (int r = 1; r < yc->rule_count; ++r) {
        if (yc->rules[r].action != NULL) {
            (void)ly_buf_printf(out, "            case %d:\n", r);
            if (!yc->opt_l && yc->rules[r].action_line > 0) {
                (void)ly_buf_printf(out, "#line %d \"%s\"\n",
                    yc->rules[r].action_line, yc->in_file != NULL ? yc->in_file : "<stdin>");
            }
            if (!emit_rewritten_action(yc, &yc->rules[r], out)) {
                return false;
            }
            (void)ly_buf_puts(out, "\n                break;\n");
        }
    }

    (void)ly_buf_puts(out,
        "            default:\n"
        "                break;\n"
        "            }\n"
        "            yytop -= yylen;\n"
        "            int yybase = yyss[yytop];\n"
        "            int yygoto = yy_lookup_goto(yybase, yy_rule_lhs[yyrule]);\n"
        "            if (yygoto < 0) {\n"
        "                yyrc = 1;\n"
        "                goto yyreturn;\n"
        "            }\n"
        "            YY_ENSURE_STACK();\n"
        "            ++yytop;\n"
        "            yyss[yytop] = (short)yygoto;\n"
        "            yyvs[yytop] = yyval;\n"
        "            yystate = yygoto;\n"
        "            continue;\n"
        "        }\n"
        "        /* Syntax error handling and POSIX error-token recovery */\n"
        "        if (yyerrstatus == 0) {\n"
        "            ++yynerrs;\n"
        "            (void)yyerror(\"syntax error\");\n"
        "        }\n"
        "        if (yyerrstatus == 3) {\n"
        "            if (yychar == 0) {\n"
        "                yyrc = 1;\n"
        "                goto yyreturn;\n"
        "            }\n"
        "            yychar = -1;\n"
        "            continue;\n"
        "        }\n"
        "        goto yyerrlab1;\n"
        "yyerrlab1:\n"
        "        yyerrstatus = 3;\n"
        "        for (;;) {\n"
        "            int yyerr_act = yy_lookup_act(yystate, YYERRCODE);\n"
        "            if (yyerr_act > 0 && yyerr_act < YYACCEPT_ACT) {\n"
        "                YY_ENSURE_STACK();\n"
        "                ++yytop;\n"
        "                yyss[yytop] = (short)(yyerr_act - 1);\n"
        "                yyvs[yytop] = yylval;\n"
        "                yystate = yyerr_act - 1;\n"
        "                break;\n"
        "            }\n"
        "            if (yytop <= 0) {\n"
        "                yyrc = 1;\n"
        "                goto yyreturn;\n"
        "            }\n"
        "            --yytop;\n"
        "            yystate = yyss[yytop];\n"
        "        }\n"
        "    }\n"
        "yyreturn:\n"
        "#undef YY_ENSURE_STACK\n"
        "#undef YYACCEPT\n"
        "#undef YYABORT\n"
        "#undef YYERROR\n"
        "#undef yyerrok\n"
        "#undef yyclearin\n"
        "    if (yyss != yyssa) free(yyss);\n"
        "    if (yyvs != yyvsa) free(yyvs);\n"
        "    return yyrc;\n"
        "}\n\n"
    );

    if (yc->user_code.len > 0U) {
        (void)ly_buf_append(out, yc->user_code.data, yc->user_code.len);
        (void)ly_buf_putc(out, '\n');
    }
    return true;
}

static void emit_yacc_output(const struct yacc_ctx *yc, struct ly_buf *out)
{
    (void)ly_buf_puts(out, "Rules:\n");
    for (int r = 0; r < yc->rule_count; ++r) {
        const struct y_rule *rl = &yc->rules[r];
        (void)ly_buf_printf(out, "  (%d) %s ->", r, yc->syms[rl->lhs_raw].name);
        if (rl->rhs_len == 0) {
            (void)ly_buf_puts(out, " /* empty */");
        } else {
            for (int i = 0; i < rl->rhs_len; ++i) {
                (void)ly_buf_printf(out, " %s", yc->syms[rl->rhs_raw[i]].name);
            }
        }
        (void)ly_buf_putc(out, '\n');
    }
    (void)ly_buf_printf(out, "\nSummary: %d terminals, %d nonterminals, %d rules, %d states\n",
        yc->num_terms, yc->num_nonterms, yc->rule_count, yc->state_count);
    if (yc->sr_conflicts > 0 || yc->rr_conflicts > 0) {
        (void)ly_buf_printf(out, "Conflicts: %d shift/reduce, %d reduce/reduce\n",
            yc->sr_conflicts, yc->rr_conflicts);
    }
    (void)ly_buf_putc(out, '\n');
    for (int s = 0; s < yc->state_count; ++s) {
        if (yc->states[s].vdesc.len > 0U) {
            (void)ly_buf_append(out, yc->states[s].vdesc.data, yc->states[s].vdesc.len);
        }
    }
}

static void yacc_ctx_free(struct yacc_ctx *yc)
{
    ly_buf_free(&yc->top_code);
    ly_buf_free(&yc->user_code);
    free(yc->union_body);
    for (int i = 0; i < yc->sym_count; ++i) {
        free(yc->syms[i].name);
        free(yc->syms[i].type_tag);
    }
    free(yc->syms);
    for (int r = 0; r < yc->rule_count; ++r) {
        free(yc->rules[r].rhs_raw);
        free(yc->rules[r].rhs_id);
        free(yc->rules[r].action);
        free(yc->rules[r].mid_ref_syms_raw);
    }
    free(yc->rules);
    free(yc->compact_to_raw);
    free(yc->nullable);
    free(yc->first_sets);
    if (yc->nt_rules != NULL) {
        for (int nt = 0; nt < yc->num_nonterms; ++nt) {
            free(yc->nt_rules[nt]);
        }
        free(yc->nt_rules);
    }
    free(yc->nt_rule_cnt);
    for (int s = 0; s < yc->state_count; ++s) {
        free(yc->states[s].kernel);
        free(yc->states[s].kernel_la);
        free(yc->states[s].edges);
        free(yc->states[s].acts);
        free(yc->states[s].gotos);
        ly_buf_free(&yc->states[s].vdesc);
    }
    free(yc->states);
    free(yc->state_buckets);
}

int ly_cmd_yacc(int argc, char **argv)
{
    struct yacc_ctx *yc = (struct yacc_ctx *)calloc(1U, sizeof(*yc));
    if (yc == NULL) {
        (void)fprintf(stderr, "yacc: out of memory\n");
        return 1;
    }
    ly_buf_init(&yc->top_code);
    ly_buf_init(&yc->user_code);
    yc->file_prefix = "y";
    yc->sym_prefix = "yy";

    int file_idx = -1;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) {
            if (i + 1 < argc) file_idx = i + 1;
            break;
        }
        if (a[0] != '-' || a[1] == '\0') {
            file_idx = i;
            break;
        }
        for (size_t j = 1U; a[j] != '\0'; ++j) {
            char opt = a[j];
            if (opt == 'd') {
                yc->opt_d = true;
            } else if (opt == 'l') {
                yc->opt_l = true;
            } else if (opt == 't') {
                yc->opt_t = true;
            } else if (opt == 'v') {
                yc->opt_v = true;
            } else if (opt == 'b' || opt == 'p') {
                const char *val = NULL;
                if (a[j + 1U] != '\0') {
                    val = a + j + 1U;
                    j = strlen(a) - 1U;
                } else if (i + 1 < argc) {
                    val = argv[++i];
                } else {
                    (void)fprintf(stderr, "yacc: option '-%c' requires an argument\n", opt);
                    free(yc);
                    return 1;
                }
                if (opt == 'b') yc->file_prefix = val;
                else yc->sym_prefix = val;
            } else {
                (void)fprintf(stderr, "yacc: invalid option -- '%c'\n", opt);
                free(yc);
                return 1;
            }
        }
    }

    if (file_idx < 0 || file_idx + 1 < argc) {
        (void)fprintf(stderr, "yacc: usage: yacc [-dltv] [-b file_prefix] [-p sym_prefix] grammar\n");
        free(yc);
        return 1;
    }

    yc->in_file = argv[file_idx];
    size_t len = 0U;
    char *src = ly_read_file(yc->in_file, &len);
    if (src == NULL) {
        (void)fprintf(stderr, "yacc: cannot open '%s'\n", yc->in_file);
        free(yc);
        return 1;
    }

    bool ok = parse_yacc_grammar(yc, src, len);
    free(src);
    if (ok) ok = finalize_symbols_and_first(yc);
    if (ok) ok = build_lr0_automaton(yc);
    if (ok) ok = compute_lalr1_lookaheads(yc);
    if (ok) ok = build_action_goto_tables(yc);

    if (!ok) {
        (void)fprintf(stderr, "%s\n", yc->err_msg[0] != '\0' ? yc->err_msg : "yacc: failed");
        yacc_ctx_free(yc);
        free(yc);
        return 1;
    }

    if (yc->sr_conflicts > 0 || yc->rr_conflicts > 0) {
        (void)fprintf(stderr, "yacc: %d shift/reduce, %d reduce/reduce conflicts\n",
            yc->sr_conflicts, yc->rr_conflicts);
    }

    int rc = 0;
    struct ly_buf path_b;
    ly_buf_init(&path_b);
    struct ly_buf c_out;
    ly_buf_init(&c_out);
    if (!emit_yacc_c(yc, &c_out) || c_out.oom) {
        (void)fprintf(stderr, "%s\n", yc->err_msg[0] != '\0' ? yc->err_msg : "yacc: code generation failed");
        rc = 1;
    } else {
        path_b.len = 0U;
        if (!ly_buf_printf(&path_b, "%s.tab.c", yc->file_prefix)
            || !ly_write_file(path_b.data, c_out.data, c_out.len)) {
            (void)fprintf(stderr, "yacc: cannot write '%s.tab.c'\n", yc->file_prefix);
            rc = 1;
        }
    }
    ly_buf_free(&c_out);

    if (rc == 0 && yc->opt_d) {
        struct ly_buf h_out;
        ly_buf_init(&h_out);
        emit_yacc_h(yc, &h_out);
        path_b.len = 0U;
        if (h_out.oom || !ly_buf_printf(&path_b, "%s.tab.h", yc->file_prefix)
            || !ly_write_file(path_b.data, h_out.data, h_out.len)) {
            (void)fprintf(stderr, "yacc: cannot write '%s.tab.h'\n", yc->file_prefix);
            rc = 1;
        }
        ly_buf_free(&h_out);
    }

    if (rc == 0 && yc->opt_v) {
        struct ly_buf v_out;
        ly_buf_init(&v_out);
        emit_yacc_output(yc, &v_out);
        path_b.len = 0U;
        if (v_out.oom || !ly_buf_printf(&path_b, "%s.output", yc->file_prefix)
            || !ly_write_file(path_b.data, v_out.data, v_out.len)) {
            (void)fprintf(stderr, "yacc: cannot write '%s.output'\n", yc->file_prefix);
            rc = 1;
        }
        ly_buf_free(&v_out);
    }

    ly_buf_free(&path_b);
    yacc_ctx_free(yc);
    free(yc);
    return rc;
}
