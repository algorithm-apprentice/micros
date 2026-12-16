#include "user/posix_c17/c17_core.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Lexer Tokens ---------- */

enum c17_tok_kind {
    TK_EOF = 0,
    TK_IDENT,
    TK_NUM,
    TK_STR,
    TK_PUNCT,
    /* Keywords */
    KW_VOID,
    KW_BOOL,
    KW_CHAR,
    KW_SHORT,
    KW_INT,
    KW_LONG,
    KW_FLOAT,
    KW_DOUBLE,
    KW_SIGNED,
    KW_UNSIGNED,
    KW_GENERIC,
    KW_STRUCT,
    KW_UNION,
    KW_ENUM,
    KW_TYPEDEF,
    KW_STATIC,
    KW_EXTERN,
    KW_CONST,
    KW_VOLATILE,
    KW_RESTRICT,
    KW_INLINE,
    KW_NORETURN,
    KW_STATIC_ASSERT,
    KW_ALIGNAS,
    KW_ATTRIBUTE,
    KW_REGISTER,
    KW_AUTO,
    KW_SIZEOF,
    KW_ALIGNOF,
    KW_IF,
    KW_ELSE,
    KW_WHILE,
    KW_DO,
    KW_FOR,
    KW_SWITCH,
    KW_CASE,
    KW_DEFAULT,
    KW_BREAK,
    KW_CONTINUE,
    KW_GOTO,
    KW_RETURN,
    KW_VA_START,
    KW_VA_ARG,
};

struct c17_tok {
    uint8_t kind;        /* enum c17_tok_kind */
    uint8_t is_unsigned : 1;
    uint8_t is_long : 1;
    uint8_t is_float : 1;
    uint8_t is_double : 1;
    uint16_t file_id;
    int32_t line;
    const char *pos;
    uint32_t len;
    uint32_t str_len;
    union {
        int64_t ival;
        char *str_val;
    };
    struct c17_tok *next;
};

struct c17_tok_slab {
    struct c17_tok_slab *next;
    size_t used;
    struct c17_tok toks[512];
};

static struct c17_tok *tok_slab_alloc(struct c17_tok_slab **slabs_io)
{
    struct c17_tok_slab *s = *slabs_io;
    if (s == NULL || s->used >= 512U) {
        s = (struct c17_tok_slab *)calloc(1U, sizeof(*s));
        if (s == NULL) return NULL;
        s->next = *slabs_io;
        *slabs_io = s;
    }
    return &s->toks[s->used++];
}

static void tok_slabs_free(struct c17_tok_slab *slabs)
{
    while (slabs != NULL) {
        struct c17_tok_slab *nx = slabs->next;
        for (size_t i = 0U; i < slabs->used; ++i) {
            if (slabs->toks[i].kind == TK_STR) {
                free(slabs->toks[i].str_val);
            }
        }
        free(slabs);
        slabs = nx;
    }
}

/* ---------- Parser Scopes & State ---------- */

struct c17_sym_bind {
    char *name;
    struct c17_var *var;
    struct c17_type *typedef_ty;
    bool is_enum_const;
    int64_t enum_val;
    struct c17_sym_bind *next;
};

struct c17_tag_bind {
    char *name;
    struct c17_type *ty;
    struct c17_tag_bind *next;
};

struct c17_scope {
    struct c17_sym_bind *syms;
    struct c17_tag_bind *tags;
    struct c17_scope *parent;
};

struct c17_parser {
    struct c17_tu *tu;
    struct c17_tok *tok;
    struct c17_tok_slab *tok_slabs;
    struct c17_scope *scope;
    struct c17_func *cur_func;
    struct c17_node *cur_switch;
    int next_str_id;
    int next_tmp_id;
    int next_case_id;
    char *err_buf;
    size_t err_cap;
    bool failed;

    struct c17_type *ty_void;
    struct c17_type *ty_bool;
    struct c17_type *ty_char;
    struct c17_type *ty_uchar;
    struct c17_type *ty_short;
    struct c17_type *ty_ushort;
    struct c17_type *ty_int;
    struct c17_type *ty_uint;
    struct c17_type *ty_long;
    struct c17_type *ty_ulong;
    struct c17_type *ty_float;
    struct c17_type *ty_double;
};

static void p_err(struct c17_parser *ps, const char *msg)
{
    if (!ps->failed && ps->err_buf != NULL && ps->err_cap > 0U) {
        int ln = ps->tok != NULL ? ps->tok->line : 1;
        (void)snprintf(ps->err_buf, ps->err_cap, "line %d: %s", ln, msg);
    }
    ps->failed = true;
}

static size_t align_sz(size_t v, size_t a)
{
    return a <= 1U ? v : ((v + a - 1U) & ~(a - 1U));
}

/* ---------- Type Constructors ---------- */

static struct c17_type *new_type(
    struct c17_parser *ps,
    enum c17_type_kind kind,
    size_t size,
    size_t align,
    bool is_unsigned
)
{
    static struct c17_type oom_fallback = {
        .kind = TY_INT, .size = 4U, .align = 4U, .is_complete = true,
    };
    struct c17_type *t = (struct c17_type *)calloc(1U, sizeof(*t));

    if (t == NULL) {
        p_err(ps, "out of memory");
        oom_fallback = (struct c17_type){
            .kind = TY_INT, .size = 4U, .align = 4U, .is_complete = true,
        };
        return &oom_fallback;
    }
    t->kind = kind;
    t->size = size;
    t->align = align;
    t->is_unsigned = is_unsigned;
    t->is_complete = (kind != TY_VOID);
    t->arena_next = ps->tu->type_arena;
    ps->tu->type_arena = t;
    return t;
}

static struct c17_type *ptr_to(struct c17_parser *ps, struct c17_type *base)
{
    struct c17_type *t = new_type(ps, TY_PTR, 8U, 8U, true);
    t->base = base;
    return t;
}

static struct c17_type *array_of(struct c17_parser *ps, struct c17_type *base, size_t len, bool incomplete)
{
    struct c17_type *t = new_type(ps, TY_ARRAY, base->size * len, base->align, false);
    t->base = base;
    t->array_len = len;
    t->array_incomplete = incomplete;
    t->is_complete = !incomplete;
    return t;
}

static struct c17_type *func_type(struct c17_parser *ps, struct c17_type *ret)
{
    struct c17_type *t = new_type(ps, TY_FUNC, 8U, 8U, false);
    t->base = ret;
    return t;
}

static bool ty_is_int(const struct c17_type *t)
{
    return t != NULL && (t->kind == TY_BOOL || t->kind == TY_CHAR || t->kind == TY_SHORT
                         || t->kind == TY_INT || t->kind == TY_LONG);
}

static bool ty_is_fp(const struct c17_type *t)
{
    return t != NULL && (t->kind == TY_FLOAT || t->kind == TY_DOUBLE);
}

static bool ty_is_arith(const struct c17_type *t)
{
    return ty_is_int(t) || ty_is_fp(t);
}

static bool ty_is_ptr_like(const struct c17_type *t)
{
    return t != NULL && (t->kind == TY_PTR || t->kind == TY_ARRAY || t->kind == TY_FUNC);
}

static struct c17_type *ty_common(struct c17_parser *ps, struct c17_type *a, struct c17_type *b)
{
    if (a == NULL) return b;
    if (b == NULL) return a;
    if (a->kind == TY_PTR || a->kind == TY_ARRAY) return a;
    if (b->kind == TY_PTR || b->kind == TY_ARRAY) return b;
    if (a->kind == TY_DOUBLE || b->kind == TY_DOUBLE) return ps->ty_double;
    if (a->kind == TY_FLOAT || b->kind == TY_FLOAT) return ps->ty_float;
    if (a->size < 4U) a = ps->ty_int;
    if (b->size < 4U) b = ps->ty_int;
    if (a->size == 8U || b->size == 8U) {
        if ((a->size == 8U && a->is_unsigned) || (b->size == 8U && b->is_unsigned)) {
            return ps->ty_ulong;
        }
        return ps->ty_long;
    }
    if (a->is_unsigned || b->is_unsigned) {
        return ps->ty_uint;
    }
    return ps->ty_int;
}

static bool ty_same_generic(const struct c17_type *a, const struct c17_type *b)
{
    if (a == NULL || b == NULL) return a == b;
    if (a->kind != b->kind) return false;
    if (ty_is_int(a)) return a->is_unsigned == b->is_unsigned;
    if (a->kind == TY_PTR) return ty_same_generic(a->base, b->base);
    if (a->kind == TY_STRUCT || a->kind == TY_UNION) return a == b;
    return true;
}

/* ---------- AST & Var Constructors ---------- */

static struct c17_node *new_node(struct c17_parser *ps, enum c17_node_kind kind, struct c17_type *ty)
{
    struct c17_node_slab *s = ps->tu->node_slabs;
    if (s == NULL || s->used >= 256U) {
        s = (struct c17_node_slab *)calloc(1U, sizeof(*s));
        if (s == NULL) {
            p_err(ps, "out of memory");
            return NULL;
        }
        s->next = ps->tu->node_slabs;
        ps->tu->node_slabs = s;
    }
    struct c17_node *n = &s->nodes[s->used++];

    n->kind = (uint8_t)kind;
    n->type = ty;
    n->line = ps->tok != NULL ? ps->tok->line : 1;
    n->file_id = ps->tok != NULL ? ps->tok->file_id : 0U;
    return n;
}

static struct c17_node *new_num(struct c17_parser *ps, int64_t val, struct c17_type *ty)
{
    struct c17_node *n = new_node(ps, ND_NUM, ty != NULL ? ty : ps->ty_int);
    if (n != NULL) n->val = val;
    return n;
}

static struct c17_node *new_cast(struct c17_parser *ps, struct c17_node *expr, struct c17_type *ty)
{
    struct c17_node *n = new_node(ps, ND_CAST, ty);
    if (n != NULL) n->lhs = expr;
    return n;
}

static struct c17_node *new_unary(
    struct c17_parser *ps, enum c17_node_kind kind, struct c17_node *lhs, struct c17_type *ty
)
{
    struct c17_node *n = new_node(ps, kind, ty);
    if (n != NULL) n->lhs = lhs;
    return n;
}

static struct c17_node *new_bin(
    struct c17_parser *ps,
    enum c17_node_kind kind,
    struct c17_node *lhs,
    struct c17_node *rhs,
    struct c17_type *ty
)
{
    struct c17_node *n = new_node(ps, kind, ty);
    if (n != NULL) {
        n->lhs = lhs;
        n->rhs = rhs;
    }
    return n;
}

static struct c17_var *new_var(struct c17_parser *ps, const char *name, struct c17_type *ty)
{
    struct c17_var *v = (struct c17_var *)calloc(1U, sizeof(*v));

    if (v == NULL) {
        p_err(ps, "out of memory");
        return NULL;
    }
    v->name = c17_strdup(name);
    v->type = ty;
    v->all_next = ps->tu->var_arena;
    ps->tu->var_arena = v;
    return v;
}

/* ---------- Scope Management ---------- */

static void enter_scope(struct c17_parser *ps)
{
    struct c17_scope *sc = (struct c17_scope *)calloc(1U, sizeof(*sc));
    if (sc == NULL) {
        p_err(ps, "out of memory");
        return;
    }
    sc->parent = ps->scope;
    ps->scope = sc;
}

static void leave_scope(struct c17_parser *ps)
{
    struct c17_scope *sc = ps->scope;
    if (sc == NULL) return;
    ps->scope = sc->parent;
    struct c17_sym_bind *sb = sc->syms;
    while (sb != NULL) {
        struct c17_sym_bind *nx = sb->next;
        free(sb->name);
        free(sb);
        sb = nx;
    }
    struct c17_tag_bind *tb = sc->tags;
    while (tb != NULL) {
        struct c17_tag_bind *nx = tb->next;
        free(tb->name);
        free(tb);
        tb = nx;
    }
    free(sc);
}

static struct c17_sym_bind *scope_find_sym(struct c17_parser *ps, const char *name, bool current_only)
{
    for (struct c17_scope *sc = ps->scope; sc != NULL; sc = current_only ? NULL : sc->parent) {
        for (struct c17_sym_bind *sb = sc->syms; sb != NULL; sb = sb->next) {
            if (strcmp(sb->name, name) == 0) {
                return sb;
            }
        }
    }
    return NULL;
}

static struct c17_sym_bind *scope_add_sym(struct c17_parser *ps, const char *name)
{
    struct c17_sym_bind *sb = (struct c17_sym_bind *)calloc(1U, sizeof(*sb));
    if (sb == NULL) {
        p_err(ps, "out of memory");
        return NULL;
    }
    sb->name = c17_strdup(name);
    sb->next = ps->scope->syms;
    ps->scope->syms = sb;
    return sb;
}

static struct c17_type *scope_find_tag(struct c17_parser *ps, const char *name, bool current_only)
{
    for (struct c17_scope *sc = ps->scope; sc != NULL; sc = current_only ? NULL : sc->parent) {
        for (struct c17_tag_bind *tb = sc->tags; tb != NULL; tb = tb->next) {
            if (strcmp(tb->name, name) == 0) {
                return tb->ty;
            }
        }
    }
    return NULL;
}

static void scope_add_tag(struct c17_parser *ps, const char *name, struct c17_type *ty)
{
    struct c17_tag_bind *tb = (struct c17_tag_bind *)calloc(1U, sizeof(*tb));
    if (tb == NULL) {
        p_err(ps, "out of memory");
        return;
    }
    tb->name = c17_strdup(name);
    tb->ty = ty;
    tb->next = ps->scope->tags;
    ps->scope->tags = tb;
}

/* ---------- Lexer ---------- */

static enum c17_tok_kind keyword_kind(const char *s, size_t len)
{
    static const struct { const char *w; enum c17_tok_kind k; } kws[] = {
        {"void", KW_VOID}, {"_Bool", KW_BOOL}, {"char", KW_CHAR},
        {"short", KW_SHORT}, {"int", KW_INT}, {"long", KW_LONG},
        {"float", KW_FLOAT}, {"double", KW_DOUBLE},
        {"signed", KW_SIGNED}, {"unsigned", KW_UNSIGNED}, {"_Generic", KW_GENERIC},
        {"struct", KW_STRUCT}, {"union", KW_UNION}, {"enum", KW_ENUM},
        {"typedef", KW_TYPEDEF}, {"static", KW_STATIC}, {"extern", KW_EXTERN},
        {"const", KW_CONST}, {"volatile", KW_VOLATILE}, {"restrict", KW_RESTRICT},
        {"__const", KW_CONST}, {"__volatile__", KW_VOLATILE},
        {"__restrict", KW_RESTRICT}, {"__restrict__", KW_RESTRICT},
        {"__signed__", KW_SIGNED},
        {"inline", KW_INLINE}, {"__inline", KW_INLINE}, {"__inline__", KW_INLINE},
        {"_Noreturn", KW_NORETURN}, {"_Static_assert", KW_STATIC_ASSERT},
        {"_Alignas", KW_ALIGNAS},
        {"__attribute__", KW_ATTRIBUTE}, {"__attribute", KW_ATTRIBUTE},
        {"register", KW_REGISTER}, {"auto", KW_AUTO},
        {"sizeof", KW_SIZEOF}, {"_Alignof", KW_ALIGNOF},
        {"if", KW_IF}, {"else", KW_ELSE}, {"while", KW_WHILE}, {"do", KW_DO},
        {"for", KW_FOR}, {"switch", KW_SWITCH}, {"case", KW_CASE},
        {"default", KW_DEFAULT}, {"break", KW_BREAK}, {"continue", KW_CONTINUE},
        {"goto", KW_GOTO}, {"return", KW_RETURN},
        {"__builtin_va_start", KW_VA_START}, {"__builtin_va_arg", KW_VA_ARG},
    };
    for (size_t i = 0U; i < sizeof(kws) / sizeof(kws[0]); ++i) {
        if (strlen(kws[i].w) == len && memcmp(kws[i].w, s, len) == 0) {
            return kws[i].k;
        }
    }
    return TK_IDENT;
}

static int lex_escape(const char **pp)
{
    const char *p = *pp;
    int ch = (unsigned char)*p++;

    if (ch == 'n') ch = '\n';
    else if (ch == 't') ch = '\t';
    else if (ch == 'r') ch = '\r';
    else if (ch == 'a') ch = '\a';
    else if (ch == 'b') ch = '\b';
    else if (ch == 'f') ch = '\f';
    else if (ch == 'v') ch = '\v';
    else if (ch == '\\') ch = '\\';
    else if (ch == '\'') ch = '\'';
    else if (ch == '"') ch = '"';
    else if (ch == 'x') {
        unsigned int v = 0U;
        while (isxdigit((unsigned char)*p)) {
            unsigned int d = (unsigned int)(
                isdigit((unsigned char)*p) ? (*p - '0') : (tolower((unsigned char)*p) - 'a' + 10)
            );
            v = ((v & 0x0fffffffU) << 4) | d;
            ++p;
        }
        ch = (int)(v & 0xffU);
    } else if (ch >= '0' && ch <= '7') {
        unsigned int v = (unsigned int)(ch - '0');
        for (int i = 0; i < 2 && *p >= '0' && *p <= '7'; ++i) {
            v = (v << 3) | (unsigned int)(*p++ - '0');
        }
        ch = (int)(v & 0xffU);
    }
    *pp = p;
    return ch;
}

static uint16_t tu_intern_file(struct c17_tu *tu, const char *path)
{
    if (tu == NULL || path == NULL || path[0] == '\0') {
        return 0U;
    }
    for (size_t i = 0U; i < tu->file_count; ++i) {
        if (strcmp(tu->files[i], path) == 0) {
            return (uint16_t)(i + 1U);
        }
    }
    if (tu->file_count >= 65535U) {
        return 0U;
    }
    if (tu->file_count >= tu->file_cap) {
        size_t nc = tu->file_cap == 0U ? 8U : tu->file_cap * 2U;
        char **nf = (char **)realloc(tu->files, nc * sizeof(*nf));
        if (nf == NULL) {
            return 0U;
        }
        tu->files = nf;
        tu->file_cap = nc;
    }
    char *dup = c17_strdup(path);
    if (dup == NULL) {
        return 0U;
    }
    tu->files[tu->file_count++] = dup;
    return (uint16_t)tu->file_count;
}

static struct c17_tok *tokenize(
    struct c17_tu *tu,
    struct c17_tok_slab **slabs_out,
    const char *src,
    char *err_buf,
    size_t err_cap
)
{
    struct c17_tok head = {0};
    struct c17_tok *cur = &head;
    struct c17_tok_slab *slabs = NULL;
    const char *p = src;
    int line = 1;
    uint16_t cur_file_id = 0U;
    bool at_bol = true;

    while (*p != '\0') {
        if (*p == '\n') { ++line; ++p; at_bol = true; continue; }
        if (isspace((unsigned char)*p)) { ++p; continue; }
        if (at_bol && *p == '#') {
            bool updated_line = false;
            ++p;
            while (*p == ' ' || *p == '\t') ++p;
            if (strncmp(p, "line", 4U) == 0 && (p[4] == ' ' || p[4] == '\t')) {
                p += 4;
                while (*p == ' ' || *p == '\t') ++p;
            }
            if (isdigit((unsigned char)*p)) {
                char *ep = NULL;
                long nl_val = strtol(p, &ep, 10);
                if (ep != p && nl_val >= 1 && nl_val <= 2000000000L) {
                    line = (int)nl_val;
                    updated_line = true;
                    p = ep;
                    while (*p == ' ' || *p == '\t') ++p;
                    if (*p == '"') {
                        ++p;
                        struct c17_buf fb = {0};
                        while (*p != '\0' && *p != '\n' && *p != '"') {
                            if (*p == '\\' && p[1] != '\0' && p[1] != '\n') ++p;
                            (void)c17_buf_putc(&fb, (uint8_t)*p++);
                        }
                        if (*p == '"' && fb.len > 0U && c17_buf_putc(&fb, 0U)) {
                            cur_file_id = tu_intern_file(tu, (const char *)fb.data);
                        }
                        c17_buf_free(&fb);
                    }
                }
            }
            while (*p != '\0' && *p != '\n') ++p;
            if (*p == '\n') {
                ++p;
                if (!updated_line) ++line;
            }
            at_bol = true;
            continue;
        }
        at_bol = false;

        struct c17_tok *t = tok_slab_alloc(&slabs);
        if (t == NULL) goto fail;
        t->pos = p;
        t->line = line;
        t->file_id = cur_file_id;

        if (*p == '\'') {
            ++p;
            int ch = 0;
            if (*p == '\\' && p[1] != '\0') {
                ++p;
                ch = lex_escape(&p);
            } else if (*p != '\0') {
                ch = (unsigned char)*p++;
            }
            if (*p != '\'') {
                if (err_buf != NULL && err_cap > 0U) (void)snprintf(err_buf, err_cap, "line %d: unterminated char literal", line);
                goto fail;
            }
            ++p;
            t->kind = TK_NUM;
            t->ival = ch;
            t->len = (uint32_t)(p - t->pos);
            cur->next = t;
            cur = t;
            continue;
        }
        if (*p == '"') {
            struct c17_buf sb = {0};
            for (;;) {
                ++p; /* skip opening '"' */
                while (*p != '\0' && *p != '"') {
                    if (*p == '\\' && p[1] != '\0') {
                        ++p;
                        int ch = lex_escape(&p);
                        if (!c17_buf_putc(&sb, (uint8_t)ch)) { c17_buf_free(&sb); goto fail; }
                    } else {
                        if (*p == '\n') ++line;
                        if (!c17_buf_putc(&sb, (uint8_t)*p++)) { c17_buf_free(&sb); goto fail; }
                    }
                }
                if (*p != '"') {
                    c17_buf_free(&sb);
                    if (err_buf != NULL && err_cap > 0U) (void)snprintf(err_buf, err_cap, "line %d: unterminated string literal", line);
                    goto fail;
                }
                ++p; /* skip closing '"' */
                /* C17 adjacent string literal concatenation. */
                const char *q = p;
                int ql = line;
                while (*q != '\0' && isspace((unsigned char)*q)) {
                    if (*q == '\n') ++ql;
                    ++q;
                }
                if (*q == '"') {
                    p = q;
                    line = ql;
                    continue;
                }
                break;
            }
            if (!c17_buf_putc(&sb, 0U)) { c17_buf_free(&sb); goto fail; }
            t->kind = TK_STR;
            t->str_val = (char *)sb.data;
            t->str_len = (uint32_t)sb.len; /* includes NUL terminator */
            t->len = (uint32_t)(p - t->pos);
            cur->next = t;
            cur = t;
            continue;
        }
        if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) {
            bool is_fp_lit = (*p == '.');
            const char *q = p;
            if (!is_fp_lit) {
                if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
                    q += 2;
                    while (isxdigit((unsigned char)*q)) ++q;
                    if (*q == '.') {
                        is_fp_lit = true;
                    } else if (*q == 'p' || *q == 'P') {
                        is_fp_lit = true;
                    }
                } else if (!(q[0] == '0' && (q[1] == 'b' || q[1] == 'B'))) {
                    while (isdigit((unsigned char)*q)) ++q;
                    if (*q == '.' || *q == 'e' || *q == 'E') {
                        is_fp_lit = true;
                    }
                }
            }
            if (is_fp_lit) {
                char *end = NULL;
                double dv = strtod(p, &end);
                if (end == p) {
                    if (err_buf != NULL && err_cap > 0U) {
                        (void)snprintf(err_buf, err_cap, "line %d: invalid floating constant", line);
                    }
                    goto fail;
                }
                p = end;
                bool is_f = false;
                if (*p == 'f' || *p == 'F') {
                    is_f = true;
                    ++p;
                } else if (*p == 'l' || *p == 'L') {
                    ++p;
                }
                t->kind = TK_NUM;
                if (is_f) {
                    float fv = strtof(t->pos, NULL);
                    uint32_t fb = 0U;
                    memcpy(&fb, &fv, sizeof(fb));
                    t->ival = (int64_t)(uint64_t)fb;
                    t->is_float = true;
                } else {
                    uint64_t db = 0U;
                    memcpy(&db, &dv, sizeof(db));
                    t->ival = (int64_t)db;
                    t->is_double = true;
                }
                t->len = (size_t)(p - t->pos);
                cur->next = t;
                cur = t;
                continue;
            }
            char *end = NULL;
            unsigned long long uv = 0ULL;
            bool is_dec = !(p[0] == '0' && (p[1] == 'x' || p[1] == 'X'
                            || p[1] == 'b' || p[1] == 'B'
                            || (p[1] >= '0' && p[1] <= '7')));
            if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
                p += 2;
                while (*p == '0' || *p == '1') {
                    uv = (uv << 1) | (unsigned long long)(*p++ - '0');
                }
            } else {
                uv = strtoull(p, &end, 0);
                p = end;
            }
            bool is_u = false;
            bool is_l = false;
            while (*p == 'u' || *p == 'U' || *p == 'l' || *p == 'L') {
                if (*p == 'u' || *p == 'U') is_u = true;
                else is_l = true;
                ++p;
            }
            /* C17 6.4.4.1 integer constant typing on LP64. */
            if (is_dec) {
                if (!is_l && !is_u && uv > 0x7fffffffULL) is_l = true;
                if (!is_l && is_u && uv > 0xffffffffULL) is_l = true;
                if (uv > 0x7fffffffffffffffULL) {
                    is_l = true;
                    is_u = true;
                }
            } else {
                if (uv > 0x7fffffffffffffffULL) {
                    is_l = true;
                    is_u = true;
                } else if (uv > 0xffffffffULL) {
                    is_l = true;
                } else if (!is_l && uv > 0x7fffffffULL) {
                    is_u = true;
                }
            }
            t->kind = TK_NUM;
            t->ival = (int64_t)uv;
            t->is_unsigned = is_u;
            t->is_long = is_l;
            t->len = (size_t)(p - t->pos);
            cur->next = t;
            cur = t;
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_') {
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
            t->len = (size_t)(p - t->pos);
            t->kind = keyword_kind(t->pos, t->len);
            cur->next = t;
            cur = t;
            continue;
        }
        /* Multi-character punctuators */
        static const char *const mults[] = {
            "...", "<<=", ">>=",
            "==", "!=", "<=", ">=", "&&", "||", "++", "--", "->", "<<", ">>",
            "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=",
        };
        size_t plen = 1U;
        for (size_t i = 0U; i < sizeof(mults) / sizeof(mults[0]); ++i) {
            size_t ml = strlen(mults[i]);
            if (strncmp(p, mults[i], ml) == 0) {
                plen = ml;
                break;
            }
        }
        t->kind = TK_PUNCT;
        t->len = plen;
        p += plen;
        cur->next = t;
        cur = t;
    }

    struct c17_tok *eof = tok_slab_alloc(&slabs);
    if (eof == NULL) goto fail;
    eof->kind = TK_EOF;
    eof->line = line;
    eof->file_id = cur_file_id;
    cur->next = eof;
    *slabs_out = slabs;
    return head.next;

fail:
    tok_slabs_free(slabs);
    return NULL;
}

/* ---------- Token Helpers ---------- */

static bool tok_eq(const struct c17_tok *t, const char *s)
{
    return t != NULL && t->kind == TK_PUNCT && strlen(s) == t->len && memcmp(t->pos, s, t->len) == 0;
}

static bool consume(struct c17_parser *ps, const char *s)
{
    if (tok_eq(ps->tok, s)) {
        ps->tok = ps->tok->next;
        return true;
    }
    return false;
}

static void expect(struct c17_parser *ps, const char *s)
{
    if (!consume(ps, s)) {
        char msg[96];
        (void)snprintf(msg, sizeof(msg), "expected '%s'", s);
        p_err(ps, msg);
    }
}

static char *tok_ident_dup(const struct c17_tok *t)
{
    return c17_strndup(t->pos, t->len);
}

static bool is_typename_tok(struct c17_parser *ps, const struct c17_tok *t)
{
    if (t == NULL) return false;
    switch (t->kind) {
    case KW_VOID: case KW_BOOL: case KW_CHAR: case KW_SHORT: case KW_INT:
    case KW_LONG: case KW_FLOAT: case KW_DOUBLE: case KW_SIGNED: case KW_UNSIGNED:
    case KW_STRUCT: case KW_UNION:
    case KW_ENUM: case KW_TYPEDEF: case KW_STATIC: case KW_EXTERN:
    case KW_CONST: case KW_VOLATILE: case KW_RESTRICT: case KW_INLINE:
    case KW_NORETURN: case KW_ALIGNAS: case KW_ATTRIBUTE:
    case KW_REGISTER: case KW_AUTO:
        return true;
    case TK_IDENT: {
        char *nm = tok_ident_dup(t);
        struct c17_sym_bind *sb = nm != NULL ? scope_find_sym(ps, nm, false) : NULL;
        free(nm);
        return sb != NULL && sb->typedef_ty != NULL;
    }
    default:
        return false;
    }
}

/* ---------- Forward Declarations ---------- */

static struct c17_node *parse_expr(struct c17_parser *ps);
static struct c17_node *parse_assign(struct c17_parser *ps);
static struct c17_node *parse_ternary(struct c17_parser *ps);
static struct c17_node *parse_unary(struct c17_parser *ps);
static struct c17_node *parse_stmt(struct c17_parser *ps);
static struct c17_node *parse_compound_stmt(struct c17_parser *ps, bool create_scope);
static struct c17_type *parse_declspec(
    struct c17_parser *ps,
    bool *is_typedef,
    bool *is_static,
    bool *is_extern,
    size_t *align_out
);
static struct c17_type *parse_declarator(struct c17_parser *ps, struct c17_type *base, char **name_out);
static struct c17_type *parse_typename(struct c17_parser *ps);
static int64_t parse_const_int(struct c17_parser *ps);
static void parse_local_init_rec(
    struct c17_parser *ps, struct c17_node *target_expr, struct c17_type *ty,
    struct c17_node **head, struct c17_node **tail
);
static void ensure_ginit_cap(struct c17_parser *ps, struct c17_var *gvar, size_t need);
static void parse_global_init_rec(
    struct c17_parser *ps, struct c17_var *gvar, size_t off, struct c17_type *ty
);
static struct c17_var *new_temp_local(struct c17_parser *ps, struct c17_type *ty);
static void append_stmt(struct c17_node **head, struct c17_node **tail, struct c17_node *st);

static void skip_balanced_parens(struct c17_parser *ps)
{
    if (!consume(ps, "(")) return;
    int depth = 1;
    while (!ps->failed && ps->tok->kind != TK_EOF && depth > 0) {
        if (tok_eq(ps->tok, "(")) ++depth;
        else if (tok_eq(ps->tok, ")")) --depth;
        ps->tok = ps->tok->next;
    }
    if (depth > 0) {
        p_err(ps, "unterminated '('");
    }
}

static void skip_attributes(struct c17_parser *ps)
{
    while (!ps->failed && ps->tok->kind == KW_ATTRIBUTE) {
        ps->tok = ps->tok->next;
        if (!tok_eq(ps->tok, "(")) {
            p_err(ps, "expected '(' after attribute");
            return;
        }
        skip_balanced_parens(ps);
    }
}

static size_t parse_alignas(struct c17_parser *ps)
{
    ps->tok = ps->tok->next; /* consume _Alignas */
    expect(ps, "(");
    size_t al = 0U;
    if (is_typename_tok(ps, ps->tok)) {
        struct c17_type *aty = parse_typename(ps);
        if (aty != NULL && aty->align > 0U) {
            al = aty->align;
        }
    } else {
        int64_t av = parse_const_int(ps);
        if (av == 0) {
            al = 0U;
        } else if (av < 0 || ((uint64_t)av & ((uint64_t)av - 1U)) != 0U || av > 4096) {
            p_err(ps, "invalid _Alignas alignment");
        } else {
            al = (size_t)av;
        }
    }
    expect(ps, ")");
    return al;
}

static void parse_static_assert(struct c17_parser *ps)
{
    ps->tok = ps->tok->next; /* consume _Static_assert */
    expect(ps, "(");
    int64_t cond = parse_const_int(ps);
    const char *msg = "static assertion failed";
    char *msg_copy = NULL;
    if (consume(ps, ",")) {
        if (ps->tok->kind == TK_STR) {
            msg_copy = c17_strdup(ps->tok->str_val);
            if (msg_copy != NULL) msg = msg_copy;
            ps->tok = ps->tok->next;
        } else {
            p_err(ps, "expected string literal in _Static_assert");
        }
    }
    expect(ps, ")");
    expect(ps, ";");
    if (!ps->failed && cond == 0) {
        p_err(ps, msg);
    }
    free(msg_copy);
}

/* ---------- Constant Expression Evaluator ---------- */

static bool eval_const_expr(struct c17_node *n, int64_t *val_out, const char **sym_out);

static bool eval_const_addr(struct c17_node *n, int64_t *val_out, const char **sym_out)
{
    if (n == NULL) return false;
    if (n->kind == ND_VAR && n->var != NULL && n->var->is_global) {
        if (sym_out == NULL) return false;
        *sym_out = n->var->name;
        *val_out = 0;
        return true;
    }
    if (n->kind == ND_DEREF) {
        const char *sym = NULL;
        int64_t v = 0;
        if (!eval_const_expr(n->lhs, &v, &sym)) return false;
        if (sym != NULL && sym_out == NULL) return false;
        if (sym_out != NULL) *sym_out = sym;
        *val_out = v;
        return true;
    }
    if (n->kind == ND_MEMBER && n->member != NULL) {
        const char *sym = NULL;
        int64_t bv = 0;
        if (!eval_const_addr(n->lhs, &bv, &sym)) return false;
        if (sym != NULL && sym_out == NULL) return false;
        if (sym_out != NULL) *sym_out = sym;
        *val_out = (int64_t)((uint64_t)bv + (uint64_t)n->member->offset);
        return true;
    }
    return false;
}

static double fp_bits_to_double(const struct c17_type *ty, int64_t raw)
{
    if (ty != NULL && ty->kind == TY_FLOAT) {
        uint32_t fb = (uint32_t)(uint64_t)raw;
        float fv = 0.0f;
        memcpy(&fv, &fb, sizeof(fv));
        return (double)fv;
    }
    uint64_t db = (uint64_t)raw;
    double dv = 0.0;
    memcpy(&dv, &db, sizeof(dv));
    return dv;
}

static double int_val_to_double(const struct c17_type *ty, int64_t iv)
{
    if (ty == NULL) return (double)iv;
    if (ty->kind == TY_BOOL) return iv != 0 ? 1.0 : 0.0;
    if (ty->kind == TY_CHAR) return ty->is_unsigned ? (double)(uint8_t)iv : (double)(int8_t)iv;
    if (ty->kind == TY_SHORT) return ty->is_unsigned ? (double)(uint16_t)iv : (double)(int16_t)iv;
    if (ty->kind == TY_INT) return ty->is_unsigned ? (double)(uint32_t)iv : (double)(int32_t)iv;
    return ty->is_unsigned ? (double)(uint64_t)iv : (double)iv;
}

static bool eval_const_expr(struct c17_node *n, int64_t *val_out, const char **sym_out);

static bool eval_const_fp(struct c17_node *n, double *out)
{
    if (n == NULL) return false;
    if (!ty_is_fp(n->type)) {
        int64_t iv = 0;
        if (!ty_is_int(n->type) || !eval_const_expr(n, &iv, NULL)) return false;
        *out = int_val_to_double(n->type, iv);
        return true;
    }
    if (n->kind == ND_NUM) {
        *out = fp_bits_to_double(n->type, n->val);
        return true;
    }
    if (n->kind == ND_NEG) {
        double v = 0.0;
        if (!eval_const_fp(n->lhs, &v)) return false;
        *out = -v;
        return true;
    }
    if (n->kind == ND_CAST) {
        double v = 0.0;
        if (!eval_const_fp(n->lhs, &v)) return false;
        *out = n->type->kind == TY_FLOAT ? (double)(float)v : v;
        return true;
    }
    if (n->kind == ND_ADD || n->kind == ND_SUB || n->kind == ND_MUL || n->kind == ND_DIV) {
        double l = 0.0, r = 0.0;
        if (!eval_const_fp(n->lhs, &l) || !eval_const_fp(n->rhs, &r)) return false;
        if (n->kind == ND_ADD) *out = l + r;
        else if (n->kind == ND_SUB) *out = l - r;
        else if (n->kind == ND_MUL) *out = l * r;
        else *out = l / r;
        if (n->type->kind == TY_FLOAT) *out = (double)(float)*out;
        return true;
    }
    if (n->kind == ND_TERNARY) {
        int64_t c = 0;
        if (ty_is_fp(n->cond->type)) {
            double cv = 0.0;
            if (!eval_const_fp(n->cond, &cv)) return false;
            c = (cv != 0.0) ? 1 : 0;
        } else if (!eval_const_expr(n->cond, &c, NULL)) {
            return false;
        }
        return eval_const_fp(c ? n->then_b : n->else_b, out);
    }
    return false;
}

static bool eval_const_expr(struct c17_node *n, int64_t *val_out, const char **sym_out)
{
    if (n == NULL) return false;
    if (sym_out != NULL) *sym_out = NULL;

    switch (n->kind) {
    case ND_NUM:
        if (ty_is_fp(n->type)) return false;
        *val_out = n->val;
        return true;
    case ND_STR:
        if (sym_out != NULL) {
            *sym_out = n->str_label;
            *val_out = 0;
            return true;
        }
        return false;
    case ND_VAR:
        if (sym_out != NULL && n->var != NULL && n->var->is_global
            && (n->type->kind == TY_ARRAY || n->type->kind == TY_FUNC)) {
            *sym_out = n->var->name;
            *val_out = 0;
            return true;
        }
        return false;
    case ND_ADDR:
        return eval_const_addr(n->lhs, val_out, sym_out);
    case ND_CAST: {
        if (ty_is_fp(n->type)) return false;
        if (ty_is_fp(n->lhs->type)) {
            if (!ty_is_int(n->type)) return false;
            double dv = 0.0;
            if (!eval_const_fp(n->lhs, &dv)) return false;
            if (n->type->kind == TY_BOOL) {
                *val_out = (dv != 0.0) ? 1 : 0;
                return true;
            }
            if (!(dv == dv && (dv - dv) == 0.0)) return false;
            if (n->type->is_unsigned) {
                if (dv <= -1.0 || dv >= 18446744073709551616.0) return false;
                *val_out = dv < 0.0 ? 0 : (int64_t)(uint64_t)dv;
            } else {
                if (dv < -9223372036854775808.0 || dv >= 9223372036854775808.0) return false;
                *val_out = (int64_t)dv;
            }
            if (n->type->kind == TY_CHAR) *val_out = n->type->is_unsigned ? (int64_t)(uint8_t)*val_out : (int64_t)(int8_t)*val_out;
            else if (n->type->kind == TY_SHORT) *val_out = n->type->is_unsigned ? (int64_t)(uint16_t)*val_out : (int64_t)(int16_t)*val_out;
            else if (n->type->kind == TY_INT) *val_out = n->type->is_unsigned ? (int64_t)(uint32_t)*val_out : (int64_t)(int32_t)*val_out;
            return true;
        }
        int64_t v = 0;
        const char *s = NULL;
        if (!eval_const_expr(n->lhs, &v, &s)) return false;
        if (s != NULL) {
            if (sym_out != NULL && n->type->size == 8U) {
                *sym_out = s;
                *val_out = v;
                return true;
            }
            return false;
        }
        if (n->type->kind == TY_BOOL) v = (v != 0) ? 1 : 0;
        else if (n->type->kind == TY_CHAR) v = n->type->is_unsigned ? (int64_t)(uint8_t)v : (int64_t)(int8_t)v;
        else if (n->type->kind == TY_SHORT) v = n->type->is_unsigned ? (int64_t)(uint16_t)v : (int64_t)(int16_t)v;
        else if (n->type->kind == TY_INT) v = n->type->is_unsigned ? (int64_t)(uint32_t)v : (int64_t)(int32_t)v;
        *val_out = v;
        return true;
    }
    case ND_NEG: {
        int64_t v = 0;
        if (!eval_const_expr(n->lhs, &v, NULL)) return false;
        *val_out = (int64_t)(0ULL - (uint64_t)v);
        return true;
    }
    case ND_BITNOT: {
        int64_t v = 0;
        if (!eval_const_expr(n->lhs, &v, NULL)) return false;
        *val_out = (int64_t)(~(uint64_t)v);
        return true;
    }
    case ND_LOGNOT: {
        if (ty_is_fp(n->lhs->type)) {
            double dv = 0.0;
            if (!eval_const_fp(n->lhs, &dv)) return false;
            *val_out = (dv == 0.0) ? 1 : 0;
            return true;
        }
        int64_t v = 0;
        if (!eval_const_expr(n->lhs, &v, NULL)) return false;
        *val_out = v == 0 ? 1 : 0;
        return true;
    }
    case ND_ADD:
    case ND_SUB: {
        int64_t l = 0, r = 0;
        const char *ls = NULL;
        if (!eval_const_expr(n->lhs, &l, sym_out != NULL ? &ls : NULL)) return false;
        if (!eval_const_expr(n->rhs, &r, NULL)) return false;
        if (ls != NULL && sym_out != NULL) {
            *sym_out = ls;
            *val_out = n->kind == ND_ADD ? (int64_t)((uint64_t)l + (uint64_t)r)
                                         : (int64_t)((uint64_t)l - (uint64_t)r);
            return true;
        }
        *val_out = n->kind == ND_ADD ? (int64_t)((uint64_t)l + (uint64_t)r)
                                     : (int64_t)((uint64_t)l - (uint64_t)r);
        return true;
    }
    case ND_MUL: case ND_DIV: case ND_MOD: case ND_SHL: case ND_SHR:
    case ND_LT: case ND_LE: case ND_EQ: case ND_NE:
    case ND_BITAND: case ND_BITXOR: case ND_BITOR: case ND_LOGAND: case ND_LOGOR: {
        if ((n->kind == ND_LT || n->kind == ND_LE || n->kind == ND_EQ || n->kind == ND_NE)
            && (ty_is_fp(n->lhs->type) || ty_is_fp(n->rhs->type))) {
            double dl = 0.0, dr = 0.0;
            if (!eval_const_fp(n->lhs, &dl) || !eval_const_fp(n->rhs, &dr)) return false;
            if (n->kind == ND_LT) *val_out = (dl < dr) ? 1 : 0;
            else if (n->kind == ND_LE) *val_out = (dl <= dr) ? 1 : 0;
            else if (n->kind == ND_EQ) *val_out = (dl == dr) ? 1 : 0;
            else *val_out = (dl != dr) ? 1 : 0;
            return true;
        }
        if ((n->kind == ND_LOGAND || n->kind == ND_LOGOR)
            && (ty_is_fp(n->lhs->type) || ty_is_fp(n->rhs->type))) {
            int64_t bl = 0, br = 0;
            if (ty_is_fp(n->lhs->type)) {
                double dl = 0.0;
                if (!eval_const_fp(n->lhs, &dl)) return false;
                bl = (dl != 0.0) ? 1 : 0;
            } else if (!eval_const_expr(n->lhs, &bl, NULL)) {
                return false;
            }
            if (ty_is_fp(n->rhs->type)) {
                double dr = 0.0;
                if (!eval_const_fp(n->rhs, &dr)) return false;
                br = (dr != 0.0) ? 1 : 0;
            } else if (!eval_const_expr(n->rhs, &br, NULL)) {
                return false;
            }
            *val_out = n->kind == ND_LOGAND ? ((bl && br) ? 1 : 0) : ((bl || br) ? 1 : 0);
            return true;
        }
        int64_t l = 0, r = 0;
        if (!eval_const_expr(n->lhs, &l, NULL) || !eval_const_expr(n->rhs, &r, NULL)) return false;
        switch (n->kind) {
        case ND_MUL: *val_out = (int64_t)((uint64_t)l * (uint64_t)r); return true;
        case ND_DIV:
            if (r == 0) return false;
            if (n->type->is_unsigned) *val_out = (int64_t)((uint64_t)l / (uint64_t)r);
            else if (l == INT64_MIN && r == -1) *val_out = INT64_MIN;
            else *val_out = l / r;
            return true;
        case ND_MOD:
            if (r == 0) return false;
            if (n->type->is_unsigned) *val_out = (int64_t)((uint64_t)l % (uint64_t)r);
            else if (l == INT64_MIN && r == -1) *val_out = 0;
            else *val_out = l % r;
            return true;
        case ND_SHL: *val_out = (int64_t)((uint64_t)l << ((uint64_t)r & 63U)); return true;
        case ND_SHR: {
            uint64_t sh = (uint64_t)r & 63U;
            if (n->type->is_unsigned || l >= 0) *val_out = (int64_t)((uint64_t)l >> sh);
            else *val_out = (int64_t)(~((~(uint64_t)l) >> sh));
            return true;
        }
        case ND_LT: *val_out = n->lhs->type->is_unsigned ? ((uint64_t)l < (uint64_t)r) : (l < r); return true;
        case ND_LE: *val_out = n->lhs->type->is_unsigned ? ((uint64_t)l <= (uint64_t)r) : (l <= r); return true;
        case ND_EQ: *val_out = (l == r); return true;
        case ND_NE: *val_out = (l != r); return true;
        case ND_BITAND: *val_out = l & r; return true;
        case ND_BITXOR: *val_out = l ^ r; return true;
        case ND_BITOR: *val_out = l | r; return true;
        case ND_LOGAND: *val_out = (l && r) ? 1 : 0; return true;
        case ND_LOGOR: *val_out = (l || r) ? 1 : 0; return true;
        default: return false;
        }
    }
    case ND_TERNARY: {
        int64_t c = 0;
        if (ty_is_fp(n->cond->type)) {
            double cv = 0.0;
            if (!eval_const_fp(n->cond, &cv)) return false;
            c = (cv != 0.0) ? 1 : 0;
        } else if (!eval_const_expr(n->cond, &c, NULL)) {
            return false;
        }
        return eval_const_expr(c ? n->then_b : n->else_b, val_out, sym_out);
    }
    default:
        return false;
    }
}

static int64_t parse_const_int(struct c17_parser *ps)
{
    struct c17_node *n = parse_ternary(ps);
    int64_t v = 0;

    if (!eval_const_expr(n, &v, NULL)) {
        p_err(ps, "expected integer constant expression");
        return 0;
    }
    return v;
}

/* ---------- String Literal Pool ---------- */

static char *add_rodata_string(struct c17_parser *ps, const uint8_t *bytes, size_t len)
{
    char lbl[32];
    (void)snprintf(lbl, sizeof(lbl), ".Lstr_%d", ps->next_str_id++);
    struct c17_rodata_item *it = (struct c17_rodata_item *)calloc(1U, sizeof(*it));

    if (it == NULL) {
        p_err(ps, "out of memory");
        return NULL;
    }
    it->label = c17_strdup(lbl);
    it->bytes = (uint8_t *)malloc(len);
    if (it->label == NULL || it->bytes == NULL) {
        free(it->label);
        free(it->bytes);
        free(it);
        p_err(ps, "out of memory");
        return NULL;
    }
    memcpy(it->bytes, bytes, len);
    it->len = len;
    it->next = ps->tu->rodata;
    ps->tu->rodata = it;
    return it->label;
}

/* ---------- Struct / Union / Enum Parsing ---------- */

static struct c17_type *parse_struct_union(struct c17_parser *ps, bool is_union)
{
    ps->tok = ps->tok->next; /* consume struct/union */
    char *tag = NULL;

    if (ps->tok->kind == TK_IDENT) {
        tag = tok_ident_dup(ps->tok);
        ps->tok = ps->tok->next;
    }
    if (!tok_eq(ps->tok, "{")) {
        if (tag == NULL) {
            p_err(ps, "anonymous struct/union missing body");
            return ps->ty_int;
        }
        struct c17_type *found = scope_find_tag(ps, tag, false);
        if (found != NULL) {
            free(tag);
            return found;
        }
        /* Forward declaration of incomplete tag in current scope. */
        struct c17_type *ty = new_type(ps, is_union ? TY_UNION : TY_STRUCT, 0U, 1U, false);
        ty->tag = tag;
        ty->is_complete = false;
        scope_add_tag(ps, tag, ty);
        return ty;
    }

    struct c17_type *ty = NULL;
    if (tag != NULL) {
        ty = scope_find_tag(ps, tag, true);
        if (ty == NULL) {
            ty = new_type(ps, is_union ? TY_UNION : TY_STRUCT, 0U, 1U, false);
            ty->tag = tag;
            ty->is_complete = false;
            scope_add_tag(ps, tag, ty);
        } else {
            free(tag);
        }
    } else {
        ty = new_type(ps, is_union ? TY_UNION : TY_STRUCT, 0U, 1U, false);
        ty->is_complete = false;
    }

    expect(ps, "{");
    struct c17_member mhead = {0};
    struct c17_member *mcur = &mhead;
    size_t offset = 0U;
    size_t bit_off = 0U;
    size_t max_align = 1U;
    size_t max_size = 0U;

    while (!ps->failed && ps->tok->kind != TK_EOF && !tok_eq(ps->tok, "}")) {
        if (ps->tok->kind == KW_STATIC_ASSERT) {
            parse_static_assert(ps);
            continue;
        }
        const struct c17_tok *peek = ps->tok;
        while (peek->kind == KW_CONST || peek->kind == KW_VOLATILE || peek->kind == KW_RESTRICT
               || peek->kind == KW_ALIGNAS || peek->kind == KW_ATTRIBUTE) {
            if (peek->kind == KW_ALIGNAS || peek->kind == KW_ATTRIBUTE) {
                peek = peek->next;
                if (tok_eq(peek, "(")) {
                    int d = 1;
                    peek = peek->next;
                    while (peek->kind != TK_EOF && d > 0) {
                        if (tok_eq(peek, "(")) ++d;
                        else if (tok_eq(peek, ")")) --d;
                        peek = peek->next;
                    }
                }
            } else {
                peek = peek->next;
            }
        }
        bool saw_direct_record = (peek->kind == KW_STRUCT || peek->kind == KW_UNION);
        size_t explicit_align = 0U;
        struct c17_type *base = parse_declspec(ps, NULL, NULL, NULL, &explicit_align);
        if (consume(ps, ";")) {
            /* C17 6.7.2.1p13: only an untagged direct struct/union specifier (not tagged or typedef)
             * declares an anonymous nested struct/union member. */
            if (saw_direct_record && (base->kind == TY_STRUCT || base->kind == TY_UNION)
                && base->tag == NULL && base->is_complete) {
                struct c17_member *m = (struct c17_member *)calloc(1U, sizeof(*m));
                if (m == NULL) {
                    p_err(ps, "out of memory");
                    break;
                }
                m->name = NULL;
                m->type = base;
                size_t ma = base->align > 0U ? base->align : 1U;
                if (explicit_align != 0U) {
                    if (explicit_align < ma) {
                        p_err(ps, "_Alignas cannot reduce alignment");
                    } else {
                        ma = explicit_align;
                    }
                }
                if (ma > max_align) max_align = ma;
                if (is_union) {
                    m->offset = 0U;
                    if (base->size > max_size) max_size = base->size;
                } else {
                    offset = align_sz((bit_off + 7U) / 8U, ma);
                    m->offset = offset;
                    offset += base->size;
                    bit_off = offset * 8U;
                }
                mcur->next = m;
                mcur = m;
            }
            continue;
        }
        bool first = true;

        while (!ps->failed && !consume(ps, ";")) {
            if (!first) expect(ps, ",");
            first = false;
            char *mname = NULL;
            struct c17_type *mty = base;
            if (!tok_eq(ps->tok, ":")) {
                mty = parse_declarator(ps, base, &mname);
            }
            if (consume(ps, ":")) {
                int64_t bw = parse_const_int(ps);
                if (explicit_align != 0U) {
                    free(mname);
                    p_err(ps, "_Alignas cannot be applied to bitfield");
                    break;
                }
                if (!ty_is_int(mty)) {
                    free(mname);
                    p_err(ps, "bitfield must have integer type");
                    break;
                }
                size_t unit_bits = mty->size * 8U;
                if (bw < 0 || (size_t)bw > unit_bits || (mty->kind == TY_BOOL && bw > 1)) {
                    free(mname);
                    p_err(ps, "invalid bitfield width");
                    break;
                }
                if (bw == 0 && mname != NULL) {
                    free(mname);
                    p_err(ps, "named bitfield cannot have zero width");
                    break;
                }
                /* Named bitfields contribute their storage-unit alignment; unnamed ones do not (RV64 psABI). */
                if (mname != NULL) {
                    size_t ma = mty->align > 0U ? mty->align : 1U;
                    if (ma > max_align) max_align = ma;
                }
                if (bw == 0) {
                    if (!is_union) {
                        bit_off = align_sz(bit_off, unit_bits);
                        offset = (bit_off + 7U) / 8U;
                    }
                    free(mname);
                    continue;
                }
                struct c17_member *m = (struct c17_member *)calloc(1U, sizeof(*m));
                if (m == NULL) {
                    free(mname);
                    p_err(ps, "out of memory");
                    break;
                }
                m->name = mname;
                m->type = mty;
                m->is_bitfield = true;
                m->bit_width = (uint8_t)bw;
                if (is_union) {
                    m->offset = 0U;
                    m->bit_offset = 0U;
                    size_t bbytes = ((size_t)bw + 7U) / 8U;
                    if (bbytes > max_size) max_size = bbytes;
                } else {
                    size_t unit_start = (bit_off / unit_bits) * unit_bits;
                    if ((bit_off - unit_start) + (size_t)bw > unit_bits) {
                        bit_off = unit_start + unit_bits;
                    }
                    m->offset = (bit_off / unit_bits) * mty->size;
                    m->bit_offset = (uint8_t)(bit_off % unit_bits);
                    bit_off += (size_t)bw;
                    offset = (bit_off + 7U) / 8U;
                }
                mcur->next = m;
                mcur = m;
                continue;
            }
            struct c17_member *m = (struct c17_member *)calloc(1U, sizeof(*m));

            if (m == NULL) {
                free(mname);
                p_err(ps, "out of memory");
                break;
            }
            m->name = mname;
            m->type = mty;
            size_t ma = mty->align > 0U ? mty->align : 1U;
            if (explicit_align != 0U) {
                if (explicit_align < ma) {
                    p_err(ps, "_Alignas cannot reduce alignment");
                } else {
                    ma = explicit_align;
                }
            }
            if (ma > max_align) max_align = ma;
            if (is_union) {
                m->offset = 0U;
                if (mty->size > max_size) max_size = mty->size;
            } else {
                offset = align_sz((bit_off + 7U) / 8U, ma);
                m->offset = offset;
                offset += mty->size;
                bit_off = offset * 8U;
            }
            mcur->next = m;
            mcur = m;
        }
    }
    expect(ps, "}");
    ty->members = mhead.next;
    ty->align = max_align;
    ty->size = align_sz(is_union ? max_size : ((bit_off + 7U) / 8U), max_align);
    ty->is_complete = true;
    return ty;
}

static struct c17_type *parse_enum(struct c17_parser *ps)
{
    ps->tok = ps->tok->next; /* consume enum */
    if (ps->tok->kind == TK_IDENT) {
        ps->tok = ps->tok->next;
    }
    if (consume(ps, "{")) {
        int64_t val = 0;

        while (!ps->failed && ps->tok->kind != TK_EOF && !tok_eq(ps->tok, "}")) {
            if (ps->tok->kind != TK_IDENT) {
                p_err(ps, "expected enumerator name");
                break;
            }
            char *ename = tok_ident_dup(ps->tok);
            ps->tok = ps->tok->next;
            if (consume(ps, "=")) {
                val = parse_const_int(ps);
            }
            struct c17_sym_bind *sb = scope_add_sym(ps, ename);
            if (sb != NULL) {
                sb->is_enum_const = true;
                sb->enum_val = val;
            }
            free(ename);
            ++val;
            if (!consume(ps, ",")) break;
        }
        expect(ps, "}");
    }
    return ps->ty_int;
}

/* ---------- Declaration Specifiers & Declarators ---------- */

static struct c17_type *parse_declspec(
    struct c17_parser *ps,
    bool *is_typedef,
    bool *is_static,
    bool *is_extern,
    size_t *align_out
)
{
    enum {
        SPEC_VOID = 1 << 0,
        SPEC_BOOL = 1 << 2,
        SPEC_CHAR = 1 << 4,
        SPEC_SHORT = 1 << 6,
        SPEC_INT = 1 << 8,
        SPEC_LONG = 1 << 10,
        SPEC_SIGNED = 1 << 14,
        SPEC_UNSIGNED = 1 << 16,
        SPEC_FLOAT = 1 << 18,
        SPEC_DOUBLE = 1 << 20,
    };
    int counter = 0;
    struct c17_type *ty = ps->ty_int;
    bool got_user_ty = false;

    if (is_typedef != NULL) *is_typedef = false;
    if (is_static != NULL) *is_static = false;
    if (is_extern != NULL) *is_extern = false;
    if (align_out != NULL) *align_out = 0U;

    while (!ps->failed && is_typename_tok(ps, ps->tok)) {
        enum c17_tok_kind k = ps->tok->kind;

        if (k == KW_TYPEDEF) { if (is_typedef != NULL) *is_typedef = true; ps->tok = ps->tok->next; continue; }
        if (k == KW_STATIC) { if (is_static != NULL) *is_static = true; ps->tok = ps->tok->next; continue; }
        if (k == KW_EXTERN) { if (is_extern != NULL) *is_extern = true; ps->tok = ps->tok->next; continue; }
        if (k == KW_CONST || k == KW_VOLATILE || k == KW_RESTRICT || k == KW_INLINE
            || k == KW_NORETURN || k == KW_REGISTER || k == KW_AUTO) {
            ps->tok = ps->tok->next;
            continue;
        }
        if (k == KW_ATTRIBUTE) {
            skip_attributes(ps);
            continue;
        }
        if (k == KW_ALIGNAS) {
            size_t al = parse_alignas(ps);
            if (align_out != NULL && al > *align_out) {
                *align_out = al;
            }
            continue;
        }
        if (got_user_ty || (counter != 0 && k == TK_IDENT)) {
            break;
        }
        if (k == KW_STRUCT) { ty = parse_struct_union(ps, false); got_user_ty = true; continue; }
        if (k == KW_UNION) { ty = parse_struct_union(ps, true); got_user_ty = true; continue; }
        if (k == KW_ENUM) { ty = parse_enum(ps); got_user_ty = true; continue; }
        if (k == TK_IDENT) {
            char *nm = tok_ident_dup(ps->tok);
            struct c17_sym_bind *sb = scope_find_sym(ps, nm, false);
            free(nm);
            if (sb != NULL && sb->typedef_ty != NULL) {
                ty = sb->typedef_ty;
                got_user_ty = true;
                ps->tok = ps->tok->next;
                continue;
            }
            break;
        }
        if (k == KW_VOID) counter += SPEC_VOID;
        else if (k == KW_BOOL) counter += SPEC_BOOL;
        else if (k == KW_CHAR) counter += SPEC_CHAR;
        else if (k == KW_SHORT) counter += SPEC_SHORT;
        else if (k == KW_INT) counter += SPEC_INT;
        else if (k == KW_LONG) counter += SPEC_LONG;
        else if (k == KW_FLOAT) counter += SPEC_FLOAT;
        else if (k == KW_DOUBLE) counter += SPEC_DOUBLE;
        else if (k == KW_SIGNED) counter += SPEC_SIGNED;
        else if (k == KW_UNSIGNED) counter += SPEC_UNSIGNED;
        ps->tok = ps->tok->next;
    }

    if (!got_user_ty) {
        if (counter == SPEC_VOID) ty = ps->ty_void;
        else if (counter == SPEC_BOOL) ty = ps->ty_bool;
        else if (counter == SPEC_FLOAT) ty = ps->ty_float;
        else if (counter == SPEC_DOUBLE || counter == (SPEC_LONG + SPEC_DOUBLE)) ty = ps->ty_double;
        else if (counter == SPEC_CHAR || counter == (SPEC_SIGNED + SPEC_CHAR)) ty = ps->ty_char;
        else if (counter == (SPEC_UNSIGNED + SPEC_CHAR)) ty = ps->ty_uchar;
        else if (counter == SPEC_SHORT || counter == (SPEC_SHORT + SPEC_INT)
                 || counter == (SPEC_SIGNED + SPEC_SHORT) || counter == (SPEC_SIGNED + SPEC_SHORT + SPEC_INT))
            ty = ps->ty_short;
        else if (counter == (SPEC_UNSIGNED + SPEC_SHORT) || counter == (SPEC_UNSIGNED + SPEC_SHORT + SPEC_INT))
            ty = ps->ty_ushort;
        else if (counter == 0 || counter == SPEC_INT || counter == SPEC_SIGNED || counter == (SPEC_SIGNED + SPEC_INT))
            ty = ps->ty_int;
        else if (counter == SPEC_UNSIGNED || counter == (SPEC_UNSIGNED + SPEC_INT))
            ty = ps->ty_uint;
        else if (counter == SPEC_LONG || counter == (SPEC_LONG + SPEC_INT)
                 || counter == (2 * SPEC_LONG) || counter == (2 * SPEC_LONG + SPEC_INT)
                 || counter == (SPEC_SIGNED + SPEC_LONG) || counter == (SPEC_SIGNED + SPEC_LONG + SPEC_INT)
                 || counter == (SPEC_SIGNED + 2 * SPEC_LONG) || counter == (SPEC_SIGNED + 2 * SPEC_LONG + SPEC_INT))
            ty = ps->ty_long;
        else if (counter == (SPEC_UNSIGNED + SPEC_LONG) || counter == (SPEC_UNSIGNED + SPEC_LONG + SPEC_INT)
                 || counter == (SPEC_UNSIGNED + 2 * SPEC_LONG) || counter == (SPEC_UNSIGNED + 2 * SPEC_LONG + SPEC_INT))
            ty = ps->ty_ulong;
        else {
            p_err(ps, "invalid type specifier combination");
            ty = ps->ty_int;
        }
    }
    return ty;
}

static struct c17_type *parse_type_suffix(struct c17_parser *ps, struct c17_type *base)
{
    if (consume(ps, "(")) {
        struct c17_type *ft = func_type(ps, base);
        struct c17_param head = {0};
        struct c17_param *cur = &head;

        if (!consume(ps, ")")) {
            if (ps->tok->kind == KW_VOID && tok_eq(ps->tok->next, ")")) {
                ps->tok = ps->tok->next->next;
            } else {
                for (;;) {
                    if (consume(ps, "...")) {
                        ft->is_variadic = true;
                        expect(ps, ")");
                        break;
                    }
                    struct c17_type *pb = parse_declspec(ps, NULL, NULL, NULL, NULL);
                    char *pname = NULL;
                    struct c17_type *pty = parse_declarator(ps, pb, &pname);

                    if (pty->kind == TY_ARRAY) {
                        pty = ptr_to(ps, pty->base);
                    } else if (pty->kind == TY_FUNC) {
                        pty = ptr_to(ps, pty);
                    }
                    struct c17_param *pm = (struct c17_param *)calloc(1U, sizeof(*pm));
                    if (pm != NULL) {
                        pm->name = pname;
                        pm->type = pty;
                        cur->next = pm;
                        cur = pm;
                    } else {
                        free(pname);
                    }
                    if (consume(ps, ")")) break;
                    expect(ps, ",");
                    if (ps->failed) break;
                }
            }
        }
        ft->params = head.next;
        return ft;
    }
    if (consume(ps, "[")) {
        bool inc = false;
        size_t len = 0U;

        /* Skip C99/C17 array parameter qualifiers (restrict, const, volatile, static). */
        while (ps->tok->kind == KW_RESTRICT || ps->tok->kind == KW_CONST
               || ps->tok->kind == KW_VOLATILE || ps->tok->kind == KW_STATIC) {
            ps->tok = ps->tok->next;
        }
        if (consume(ps, "]")) {
            inc = true;
        } else {
            int64_t n = parse_const_int(ps);
            if (n < 0) {
                p_err(ps, "negative array size");
                n = 0;
            }
            len = (size_t)n;
            expect(ps, "]");
        }
        struct c17_type *inner = parse_type_suffix(ps, base);
        return array_of(ps, inner, len, inc);
    }
    return base;
}

static struct c17_type *parse_pointers(struct c17_parser *ps, struct c17_type *base)
{
    while (consume(ps, "*")) {
        base = ptr_to(ps, base);
        while (ps->tok->kind == KW_CONST || ps->tok->kind == KW_VOLATILE || ps->tok->kind == KW_RESTRICT) {
            ps->tok = ps->tok->next;
        }
    }
    return base;
}

/* Supports nested declarators like int (*fp)(int, int) and int (*a)[4]! */
static struct c17_type *parse_declarator(struct c17_parser *ps, struct c17_type *base, char **name_out)
{
    base = parse_pointers(ps, base);
    if (consume(ps, "(")) {
        struct c17_tok *start = ps->tok;
        struct c17_type dummy = {0};
        char *ignored = NULL;
        (void)parse_declarator(ps, &dummy, &ignored);
        free(ignored);
        expect(ps, ")");
        struct c17_type *outer = parse_type_suffix(ps, base);
        struct c17_tok *after = ps->tok;
        ps->tok = start;
        struct c17_type *full = parse_declarator(ps, outer, name_out);
        ps->tok = after;
        skip_attributes(ps);
        return full;
    }
    if (name_out != NULL) {
        if (ps->tok->kind == TK_IDENT) {
            *name_out = tok_ident_dup(ps->tok);
            ps->tok = ps->tok->next;
        } else {
            *name_out = NULL;
        }
    } else if (ps->tok->kind == TK_IDENT) {
        ps->tok = ps->tok->next;
    }
    struct c17_type *res = parse_type_suffix(ps, base);
    skip_attributes(ps);
    return res;
}

static struct c17_type *parse_typename(struct c17_parser *ps)
{
    struct c17_type *base = parse_declspec(ps, NULL, NULL, NULL, NULL);
    return parse_declarator(ps, base, NULL);
}

/* ---------- Expression Construction Helpers ---------- */

static struct c17_node *cast_if_diff(struct c17_parser *ps, struct c17_node *e, struct c17_type *to)
{
    if (e == NULL || to == NULL || e->type == NULL) return e;
    if (e->type->kind == to->kind && (!ty_is_int(to) || e->type->is_unsigned == to->is_unsigned)) {
        return e;
    }
    return new_cast(ps, e, to);
}

/* C17 6.3.1.1p2 integer promotion for bitfield rvalues (matching RV64 LP64 Clang). */
static struct c17_node *promote_bitfield_rvalue(struct c17_parser *ps, struct c17_node *n)
{
    if (n == NULL || n->kind != ND_MEMBER || n->member == NULL || !n->member->is_bitfield
        || n->type == NULL) {
        return n;
    }
    uint8_t bw = n->member->bit_width;
    if (n->type->is_unsigned) {
        if (bw < 32U) return new_cast(ps, n, ps->ty_int);
        if (bw == 32U && n->type->size > 4U) return new_cast(ps, n, ps->ty_uint);
    } else {
        if (bw <= 32U && n->type->size > 4U) return new_cast(ps, n, ps->ty_int);
    }
    return n;
}

static struct c17_node *make_add(struct c17_parser *ps, struct c17_node *l, struct c17_node *r)
{
    l = promote_bitfield_rvalue(ps, l);
    r = promote_bitfield_rvalue(ps, r);
    if (ty_is_arith(l->type) && ty_is_arith(r->type)) {
        struct c17_type *ct = ty_common(ps, l->type, r->type);
        if (ty_is_fp(ct)) {
            l = cast_if_diff(ps, l, ct);
            r = cast_if_diff(ps, r, ct);
        }
        return new_bin(ps, ND_ADD, l, r, ct);
    }
    if (ty_is_int(l->type) && (r->type->kind == TY_PTR || r->type->kind == TY_ARRAY)) {
        struct c17_node *tmp = l;
        l = r;
        r = tmp;
    }
    if ((l->type->kind == TY_PTR || l->type->kind == TY_ARRAY) && ty_is_int(r->type)) {
        struct c17_type *pt = ptr_to(ps, l->type->base);
        size_t sz = l->type->base->size > 0U ? l->type->base->size : 1U;
        struct c17_node *idx = new_cast(ps, r, ps->ty_long);
        if (sz > 1U) {
            idx = new_bin(ps, ND_MUL, idx, new_num(ps, (int64_t)sz, ps->ty_long), ps->ty_long);
        }
        return new_bin(ps, ND_ADD, l, idx, pt);
    }
    p_err(ps, "invalid operands to '+'");
    return new_num(ps, 0, ps->ty_int);
}

static struct c17_node *make_sub(struct c17_parser *ps, struct c17_node *l, struct c17_node *r)
{
    l = promote_bitfield_rvalue(ps, l);
    r = promote_bitfield_rvalue(ps, r);
    if (ty_is_arith(l->type) && ty_is_arith(r->type)) {
        struct c17_type *ct = ty_common(ps, l->type, r->type);
        if (ty_is_fp(ct)) {
            l = cast_if_diff(ps, l, ct);
            r = cast_if_diff(ps, r, ct);
        }
        return new_bin(ps, ND_SUB, l, r, ct);
    }
    if ((l->type->kind == TY_PTR || l->type->kind == TY_ARRAY) && ty_is_int(r->type)) {
        struct c17_type *pt = ptr_to(ps, l->type->base);
        size_t sz = l->type->base->size > 0U ? l->type->base->size : 1U;
        struct c17_node *idx = new_cast(ps, r, ps->ty_long);
        if (sz > 1U) {
            idx = new_bin(ps, ND_MUL, idx, new_num(ps, (int64_t)sz, ps->ty_long), ps->ty_long);
        }
        return new_bin(ps, ND_SUB, l, idx, pt);
    }
    if ((l->type->kind == TY_PTR || l->type->kind == TY_ARRAY)
        && (r->type->kind == TY_PTR || r->type->kind == TY_ARRAY)) {
        size_t sz = l->type->base->size > 0U ? l->type->base->size : 1U;
        struct c17_node *diff = new_bin(ps, ND_SUB, l, r, ps->ty_long);
        if (sz > 1U) {
            diff = new_bin(ps, ND_DIV, diff, new_num(ps, (int64_t)sz, ps->ty_long), ps->ty_long);
        }
        return diff;
    }
    p_err(ps, "invalid operands to '-'");
    return new_num(ps, 0, ps->ty_int);
}

static struct c17_var *add_local_var(struct c17_parser *ps, const char *name, struct c17_type *ty)
{
    if (ps->cur_func == NULL) {
        p_err(ps, "local variable outside function");
        return NULL;
    }
    struct c17_var *v = new_var(ps, name, ty);
    if (v == NULL) return NULL;
    v->is_local = true;
    v->next = ps->cur_func->locals;
    ps->cur_func->locals = v;
    return v;
}

static struct c17_var *new_temp_local(struct c17_parser *ps, struct c17_type *ty)
{
    char nb[32];
    (void)snprintf(nb, sizeof(nb), ".Ltmp_%d", ps->next_tmp_id++);
    return add_local_var(ps, nb, ty);
}

/* Lower lhs op= rhs via a single-evaluation temp pointer statement expression. */
static struct c17_node *make_compound_assign(
    struct c17_parser *ps,
    enum c17_node_kind op,
    struct c17_node *lhs,
    struct c17_node *rhs
)
{
    if (ps->cur_func == NULL) {
        /* File-scope expression (e.g., unevaluated sizeof(a += 1)): keep type, non-const. */
        return new_bin(ps, ND_ASSIGN, lhs, rhs, lhs->type);
    }
    bool is_bf = (lhs->kind == ND_MEMBER && lhs->member != NULL && lhs->member->is_bitfield);
    struct c17_node *addr_target = is_bf ? lhs->lhs : lhs;
    struct c17_type *pt = ptr_to(ps, addr_target->type);
    struct c17_var *tv = new_temp_local(ps, pt);
    struct c17_node *tvar1 = new_node(ps, ND_VAR, pt);
    struct c17_node *tvar2 = new_node(ps, ND_VAR, pt);
    struct c17_node *tvar3 = new_node(ps, ND_VAR, pt);

    tvar1->var = tv;
    tvar2->var = tv;
    tvar3->var = tv;
    struct c17_node *s1 = new_unary(
        ps, ND_EXPR_STMT, new_bin(ps, ND_ASSIGN, tvar1, new_unary(ps, ND_ADDR, addr_target, pt), pt), ps->ty_void
    );
    struct c17_node *cur_val = new_unary(ps, ND_DEREF, tvar2, addr_target->type);
    if (is_bf) {
        struct c17_node *mr = new_unary(ps, ND_MEMBER, cur_val, lhs->type);
        mr->member = lhs->member;
        cur_val = mr;
    }
    cur_val = promote_bitfield_rvalue(ps, cur_val);
    rhs = promote_bitfield_rvalue(ps, rhs);
    struct c17_node *calc = NULL;

    if (op == ND_ADD) calc = make_add(ps, cur_val, rhs);
    else if (op == ND_SUB) calc = make_sub(ps, cur_val, rhs);
    else if (op == ND_SHL || op == ND_SHR) {
        if (ty_is_fp(cur_val->type) || ty_is_fp(rhs->type)) {
            p_err(ps, "invalid floating-point operand to shift");
        }
        struct c17_type *lt = cur_val->type->size < 4U ? ps->ty_int : cur_val->type;
        calc = new_bin(ps, op, cur_val, rhs, lt);
    } else {
        if ((op == ND_MOD || op == ND_BITAND || op == ND_BITXOR || op == ND_BITOR)
            && (ty_is_fp(cur_val->type) || ty_is_fp(rhs->type))) {
            p_err(ps, "invalid floating-point operand to integer operator");
        }
        if ((ty_is_fp(cur_val->type) || ty_is_fp(rhs->type))
            && (!ty_is_arith(cur_val->type) || !ty_is_arith(rhs->type))) {
            p_err(ps, "invalid operands to compound assignment");
        }
        struct c17_type *ct = ty_common(ps, cur_val->type, rhs->type);
        if (ty_is_fp(ct)) {
            cur_val = cast_if_diff(ps, cur_val, ct);
            rhs = cast_if_diff(ps, rhs, ct);
        }
        calc = new_bin(ps, op, cur_val, rhs, ct);
    }
    if (ty_is_fp(lhs->type) || ty_is_fp(calc->type)) {
        calc = cast_if_diff(ps, calc, lhs->type);
    }
    struct c17_node *dst = new_unary(ps, ND_DEREF, tvar3, addr_target->type);
    if (is_bf) {
        struct c17_node *mw = new_unary(ps, ND_MEMBER, dst, lhs->type);
        mw->member = lhs->member;
        dst = mw;
    }
    struct c17_node *s2 = new_unary(
        ps, ND_EXPR_STMT, new_bin(ps, ND_ASSIGN, dst, calc, lhs->type), lhs->type
    );
    s1->next = s2;
    struct c17_node *se = new_node(ps, ND_STMT_EXPR, lhs->type);
    se->body = s1;
    return se;
}

static struct c17_node *make_post_incdec(struct c17_parser *ps, struct c17_node *lhs, bool is_inc)
{
    if (ps->cur_func == NULL) {
        return new_unary(ps, is_inc ? ND_POST_INC : ND_POST_DEC, lhs, lhs->type);
    }
    bool is_bf = (lhs->kind == ND_MEMBER && lhs->member != NULL && lhs->member->is_bitfield);
    struct c17_node *addr_target = is_bf ? lhs->lhs : lhs;
    struct c17_type *pt = ptr_to(ps, addr_target->type);
    struct c17_var *pv = new_temp_local(ps, pt);
    struct c17_var *ov = new_temp_local(ps, lhs->type);

    struct c17_node *p1 = new_node(ps, ND_VAR, pt); p1->var = pv;
    struct c17_node *p2 = new_node(ps, ND_VAR, pt); p2->var = pv;
    struct c17_node *p3 = new_node(ps, ND_VAR, pt); p3->var = pv;
    struct c17_node *o1 = new_node(ps, ND_VAR, lhs->type); o1->var = ov;
    struct c17_node *o2 = new_node(ps, ND_VAR, lhs->type); o2->var = ov;
    struct c17_node *o3 = new_node(ps, ND_VAR, lhs->type); o3->var = ov;

    struct c17_node *s1 = new_unary(
        ps, ND_EXPR_STMT, new_bin(ps, ND_ASSIGN, p1, new_unary(ps, ND_ADDR, addr_target, pt), pt), ps->ty_void
    );
    struct c17_node *rd_node = new_unary(ps, ND_DEREF, p2, addr_target->type);
    if (is_bf) {
        struct c17_node *mr = new_unary(ps, ND_MEMBER, rd_node, lhs->type);
        mr->member = lhs->member;
        rd_node = mr;
    }
    struct c17_node *s2 = new_unary(
        ps, ND_EXPR_STMT, new_bin(ps, ND_ASSIGN, o1, rd_node, lhs->type), ps->ty_void
    );
    struct c17_node *step = is_inc
        ? make_add(ps, o2, new_num(ps, 1, ps->ty_int))
        : make_sub(ps, o2, new_num(ps, 1, ps->ty_int));
    struct c17_node *wr_node = new_unary(ps, ND_DEREF, p3, addr_target->type);
    if (is_bf) {
        struct c17_node *mw = new_unary(ps, ND_MEMBER, wr_node, lhs->type);
        mw->member = lhs->member;
        wr_node = mw;
    }
    struct c17_node *s3 = new_unary(
        ps, ND_EXPR_STMT, new_bin(ps, ND_ASSIGN, wr_node, step, lhs->type), ps->ty_void
    );
    struct c17_node *s4 = new_unary(ps, ND_EXPR_STMT, o3, lhs->type);
    s1->next = s2;
    s2->next = s3;
    s3->next = s4;
    struct c17_node *se = new_node(ps, ND_STMT_EXPR, lhs->type);
    se->body = s1;
    return se;
}

static struct c17_member *init_next_member(struct c17_member *m)
{
    while (m != NULL) {
        if (m->name != NULL) return m;
        if (!m->is_bitfield && (m->type->kind == TY_STRUCT || m->type->kind == TY_UNION)
            && init_next_member(m->type->members) != NULL) {
            return m;
        }
        m = m->next;
    }
    return NULL;
}

static bool find_member_path(
    struct c17_type *ty,
    const char *name,
    struct c17_member **path_out,
    size_t max_depth,
    size_t *depth_out
)
{
    if (max_depth == 0U) return false;
    for (struct c17_member *m = ty->members; m != NULL; m = m->next) {
        if (m->name != NULL && strcmp(m->name, name) == 0) {
            path_out[0] = m;
            *depth_out = 1U;
            return true;
        }
        if (m->name == NULL && !m->is_bitfield
            && (m->type->kind == TY_STRUCT || m->type->kind == TY_UNION)) {
            size_t sub_d = 0U;
            if (find_member_path(m->type, name, path_out + 1, max_depth - 1U, &sub_d)) {
                path_out[0] = m;
                *depth_out = 1U + sub_d;
                return true;
            }
        }
    }
    return false;
}

static struct c17_node *build_member_node(
    struct c17_parser *ps,
    struct c17_node *base,
    struct c17_type *ty,
    const char *name,
    struct c17_member **top_member_out,
    struct c17_type **leaf_ty_out,
    bool *in_anon_struct_out
)
{
    struct c17_member *path[16];
    size_t plen = 0U;
    if (!find_member_path(ty, name, path, 16U, &plen) || plen == 0U) {
        return NULL;
    }
    struct c17_node *cur = base;
    bool in_anon_struct = false;
    for (size_t i = 0U; i < plen; ++i) {
        if (i + 1U < plen && path[i]->type->kind == TY_STRUCT) {
            in_anon_struct = true;
        }
        struct c17_node *mn = new_unary(ps, ND_MEMBER, cur, path[i]->type);
        mn->member = path[i];
        cur = mn;
    }
    if (top_member_out != NULL) *top_member_out = path[0];
    if (leaf_ty_out != NULL) *leaf_ty_out = path[plen - 1U]->type;
    if (in_anon_struct_out != NULL) *in_anon_struct_out = in_anon_struct;
    return cur;
}

/* ---------- Expression Parser ---------- */

static bool is_compound_literal_start(struct c17_parser *ps)
{
    if (!tok_eq(ps->tok, "(") || !is_typename_tok(ps, ps->tok->next)) {
        return false;
    }
    const struct c17_tok *t = ps->tok->next;
    int depth = 1;

    while (t != NULL && t->kind != TK_EOF && depth > 0) {
        if (tok_eq(t, "(")) ++depth;
        else if (tok_eq(t, ")")) --depth;
        t = t->next;
    }
    return depth == 0 && t != NULL && tok_eq(t, "{");
}

static struct c17_node *parse_primary(struct c17_parser *ps)
{
    if (is_compound_literal_start(ps)) {
        ps->tok = ps->tok->next; /* consume '(' */
        struct c17_type *ty = parse_typename(ps);
        expect(ps, ")");
        if (ps->cur_func != NULL) {
            struct c17_var *tv = new_temp_local(ps, ty);
            struct c17_node *vn = new_node(ps, ND_VAR, ty);
            struct c17_node *ret = new_node(ps, ND_VAR, ty);
            struct c17_node *head = NULL;
            struct c17_node *tail = NULL;
            struct c17_node *z = NULL;

            vn->var = tv;
            ret->var = tv;
            if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
                z = new_node(ps, ND_INIT_ZERO, ty);
                z->var = tv;
                append_stmt(&head, &tail, z);
            }
            parse_local_init_rec(ps, vn, ty, &head, &tail);
            if (z != NULL) {
                z->type = tv->type;
            }
            ret->type = tv->type;
            append_stmt(&head, &tail, new_unary(ps, ND_EXPR_STMT, ret, tv->type));
            struct c17_node *se = new_node(ps, ND_STMT_EXPR, tv->type);
            se->body = head;
            se->is_lvalue = true;
            return se;
        }
        char cnm[48];
        (void)snprintf(cnm, sizeof(cnm), ".Lclit_%d", ps->next_tmp_id++);
        struct c17_var *gv = new_var(ps, cnm, ty);
        gv->is_global = true;
        gv->is_static = true;
        gv->is_defined = true;
        gv->has_init = true;
        gv->next = ps->tu->globals;
        ps->tu->globals = gv;
        if (ty->size > 0U) ensure_ginit_cap(ps, gv, ty->size);
        parse_global_init_rec(ps, gv, 0U, ty);
        struct c17_node *gn = new_node(ps, ND_VAR, gv->type);
        gn->var = gv;
        return gn;
    }
    if (consume(ps, "(")) {
        struct c17_node *n = parse_expr(ps);
        expect(ps, ")");
        return n;
    }
    if (ps->tok->kind == KW_VA_START) {
        ps->tok = ps->tok->next;
        expect(ps, "(");
        struct c17_node *ap = parse_assign(ps);
        expect(ps, ",");
        struct c17_node *last = parse_assign(ps);
        expect(ps, ")");
        struct c17_node *n = new_node(ps, ND_VA_START, ps->ty_void);
        n->lhs = ap;
        n->rhs = last;
        return n;
    }
    if (ps->tok->kind == KW_VA_ARG) {
        ps->tok = ps->tok->next;
        expect(ps, "(");
        struct c17_node *ap = parse_assign(ps);
        expect(ps, ",");
        struct c17_type *ty = parse_typename(ps);
        expect(ps, ")");
        struct c17_node *n = new_node(ps, ND_VA_ARG, ty);
        n->lhs = ap;
        return n;
    }
    if (ps->tok->kind == KW_GENERIC) {
        ps->tok = ps->tok->next;
        expect(ps, "(");
        struct c17_node *ctrl = parse_assign(ps);
        struct c17_type *cty = ctrl != NULL ? ctrl->type : ps->ty_int;
        if (cty->kind == TY_ARRAY) cty = ptr_to(ps, cty->base);
        else if (cty->kind == TY_FUNC) cty = ptr_to(ps, cty);
        expect(ps, ",");
        struct c17_node *matched = NULL;
        struct c17_node *def_expr = NULL;
        for (;;) {
            if (ps->tok->kind == KW_DEFAULT) {
                ps->tok = ps->tok->next;
                expect(ps, ":");
                def_expr = parse_assign(ps);
            } else {
                struct c17_type *aty = parse_typename(ps);
                expect(ps, ":");
                struct c17_node *ae = parse_assign(ps);
                if (matched == NULL && ty_same_generic(cty, aty)) {
                    matched = ae;
                }
            }
            if (consume(ps, ")")) break;
            expect(ps, ",");
            if (ps->failed || ps->tok->kind == TK_EOF) break;
        }
        if (matched != NULL) return matched;
        if (def_expr != NULL) return def_expr;
        p_err(ps, "no matching type in _Generic");
        return new_num(ps, 0, ps->ty_int);
    }
    if (ps->tok->kind == TK_NUM) {
        struct c17_type *ty = ps->tok->is_float
            ? ps->ty_float
            : (ps->tok->is_double
                ? ps->ty_double
                : (ps->tok->is_long
                    ? (ps->tok->is_unsigned ? ps->ty_ulong : ps->ty_long)
                    : (ps->tok->is_unsigned ? ps->ty_uint : ps->ty_int)));
        struct c17_node *n = new_num(ps, ps->tok->ival, ty);
        ps->tok = ps->tok->next;
        return n;
    }
    if (ps->tok->kind == TK_STR) {
        char *lbl = add_rodata_string(ps, (const uint8_t *)ps->tok->str_val, ps->tok->str_len);
        struct c17_type *ty = array_of(ps, ps->ty_char, ps->tok->str_len, false);
        struct c17_node *n = new_node(ps, ND_STR, ty);
        n->str_label = lbl;
        n->val = (int64_t)ps->tok->str_len;
        ps->tok = ps->tok->next;
        return n;
    }
    if (ps->tok->kind == TK_IDENT) {
        char *nm = tok_ident_dup(ps->tok);
        ps->tok = ps->tok->next;
        if (tok_eq(ps->tok, "(")) {
            if (strcmp(nm, "__builtin_huge_val") == 0
                || strcmp(nm, "__builtin_huge_vall") == 0
                || strcmp(nm, "__builtin_inf") == 0) {
                free(nm);
                ps->tok = ps->tok->next;
                expect(ps, ")");
                return new_num(ps, (int64_t)UINT64_C(0x7ff0000000000000), ps->ty_double);
            }
            if (strcmp(nm, "__builtin_huge_valf") == 0 || strcmp(nm, "__builtin_inff") == 0) {
                free(nm);
                ps->tok = ps->tok->next;
                expect(ps, ")");
                return new_num(ps, (int64_t)UINT64_C(0x7f800000), ps->ty_float);
            }
            if (strcmp(nm, "__builtin_nanf") == 0 || strcmp(nm, "__builtin_nan") == 0) {
                bool is_f = (nm[13] == 'f');
                free(nm);
                ps->tok = ps->tok->next;
                if (!tok_eq(ps->tok, ")")) {
                    (void)parse_assign(ps);
                }
                expect(ps, ")");
                return is_f
                    ? new_num(ps, (int64_t)UINT64_C(0x7fc00000), ps->ty_float)
                    : new_num(ps, (int64_t)UINT64_C(0x7ff8000000000000), ps->ty_double);
            }
        }
        if ((strcmp(nm, "__func__") == 0 || strcmp(nm, "__FUNCTION__") == 0)
            && ps->cur_func != NULL) {
            free(nm);
            size_t flen = strlen(ps->cur_func->name) + 1U;
            char *lbl = add_rodata_string(ps, (const uint8_t *)ps->cur_func->name, flen);
            struct c17_type *ty = array_of(ps, ps->ty_char, flen, false);
            struct c17_node *n = new_node(ps, ND_STR, ty);
            n->str_label = lbl;
            n->val = (int64_t)flen;
            return n;
        }
        struct c17_sym_bind *sb = scope_find_sym(ps, nm, false);

        if (sb != NULL && sb->is_enum_const) {
            free(nm);
            return new_num(ps, sb->enum_val, ps->ty_int);
        }
        if (sb == NULL || sb->var == NULL) {
            char msg[128];
            (void)snprintf(msg, sizeof(msg), "undeclared identifier '%s'", nm);
            free(nm);
            p_err(ps, msg);
            return new_num(ps, 0, ps->ty_int);
        }
        free(nm);
        struct c17_node *n = new_node(ps, ND_VAR, sb->var->type);
        n->var = sb->var;
        return n;
    }
    p_err(ps, "expected expression");
    if (ps->tok->kind != TK_EOF) ps->tok = ps->tok->next;
    return new_num(ps, 0, ps->ty_int);
}

static struct c17_node *parse_postfix(struct c17_parser *ps)
{
    struct c17_node *n = parse_primary(ps);

    while (!ps->failed) {
        if (consume(ps, "(")) {
            struct c17_type *ft = n->type;
            if (ft->kind == TY_PTR && ft->base != NULL && ft->base->kind == TY_FUNC) {
                ft = ft->base;
            }
            struct c17_type *ret_ty = (ft->kind == TY_FUNC && ft->base != NULL) ? ft->base : ps->ty_int;
            struct c17_node ahead = {0};
            struct c17_node *acur = &ahead;
            struct c17_param *pm = (ft->kind == TY_FUNC) ? ft->params : NULL;

            if (!consume(ps, ")")) {
                for (;;) {
                    struct c17_node *arg = parse_assign(ps);
                    if (arg != NULL && arg->type != NULL) {
                        if (pm != NULL && pm->type != NULL) {
                            if (pm->type->kind == TY_STRUCT || pm->type->kind == TY_UNION) {
                                if (arg->type != pm->type) {
                                    p_err(ps, "incompatible struct/union argument type");
                                }
                            } else if (arg->type->kind == TY_STRUCT || arg->type->kind == TY_UNION) {
                                p_err(ps, "passing struct/union to non-aggregate parameter");
                            } else if (ty_is_arith(pm->type) || pm->type->kind == TY_PTR) {
                                arg = cast_if_diff(ps, arg, pm->type);
                            }
                        } else if (arg->type->kind == TY_STRUCT || arg->type->kind == TY_UNION) {
                            /* Struct/union passed to variadic or unprototyped function: pass as-is. */
                        } else {
                            arg = promote_bitfield_rvalue(ps, arg);
                            if (ty_is_int(arg->type) && arg->type->size < 4U) {
                                /* Default argument promotion for variadic/unprototyped calls. */
                                arg = new_cast(ps, arg, ps->ty_int);
                            } else if (arg->type->kind == TY_FLOAT) {
                                /* C17 6.5.2.2p6: float promotes to double in variadic/unprototyped calls. */
                                arg = new_cast(ps, arg, ps->ty_double);
                            }
                        }
                    }
                    if (pm != NULL) pm = pm->next;
                    acur->next = arg;
                    acur = arg;
                    if (consume(ps, ")")) break;
                    expect(ps, ",");
                    if (ps->failed) break;
                }
            }
            struct c17_node *call = new_node(ps, ND_CALL, ret_ty);
            call->lhs = n;
            call->args = ahead.next;
            if ((ret_ty->kind == TY_STRUCT || ret_ty->kind == TY_UNION) && ps->cur_func != NULL) {
                call->ret_var = new_temp_local(ps, ret_ty);
            }
            n = call;
            continue;
        }
        if (consume(ps, "[")) {
            struct c17_node *idx = parse_expr(ps);
            expect(ps, "]");
            struct c17_node *sum = make_add(ps, n, idx);
            struct c17_type *bt = (sum->type->kind == TY_PTR || sum->type->kind == TY_ARRAY)
                ? sum->type->base : ps->ty_int;
            n = new_unary(ps, ND_DEREF, sum, bt);
            continue;
        }
        if (tok_eq(ps->tok, ".") || tok_eq(ps->tok, "->")) {
            bool is_arrow = tok_eq(ps->tok, "->");
            ps->tok = ps->tok->next;
            struct c17_node *base = n;

            if (is_arrow) {
                if (base->type->kind != TY_PTR) {
                    p_err(ps, "'->' requires pointer operand");
                    return n;
                }
                base = new_unary(ps, ND_DEREF, base, base->type->base);
            }
            if (base->type->kind != TY_STRUCT && base->type->kind != TY_UNION) {
                p_err(ps, "member access on non-struct/union");
                return n;
            }
            if (ps->tok->kind != TK_IDENT) {
                p_err(ps, "expected member name");
                return n;
            }
            char *mn = tok_ident_dup(ps->tok);
            ps->tok = ps->tok->next;
            struct c17_node *mnod = build_member_node(ps, base, base->type, mn, NULL, NULL, NULL);
            if (mnod == NULL) {
                char msg[128];
                (void)snprintf(msg, sizeof(msg), "no member named '%s'", mn);
                free(mn);
                p_err(ps, msg);
                return n;
            }
            free(mn);
            n = mnod;
            continue;
        }
        if (consume(ps, "++")) {
            n = make_post_incdec(ps, n, true);
            continue;
        }
        if (consume(ps, "--")) {
            n = make_post_incdec(ps, n, false);
            continue;
        }
        break;
    }
    return n;
}

static struct c17_node *parse_cast(struct c17_parser *ps);

static struct c17_node *parse_unary(struct c17_parser *ps)
{
    if (consume(ps, "+")) {
        struct c17_node *x = promote_bitfield_rvalue(ps, parse_cast(ps));
        if (ty_is_int(x->type) && x->type->size < 4U) {
            x = new_cast(ps, x, ps->ty_int);
        }
        return x;
    }
    if (consume(ps, "-")) {
        struct c17_node *x = promote_bitfield_rvalue(ps, parse_cast(ps));
        struct c17_type *t = (ty_is_int(x->type) && x->type->size < 4U) ? ps->ty_int : x->type;
        return new_unary(ps, ND_NEG, x, t);
    }
    if (consume(ps, "~")) {
        struct c17_node *x = promote_bitfield_rvalue(ps, parse_cast(ps));
        if (ty_is_fp(x->type)) p_err(ps, "invalid floating-point operand to '~'");
        struct c17_type *t = x->type->size < 4U ? ps->ty_int : x->type;
        return new_unary(ps, ND_BITNOT, x, t);
    }
    if (consume(ps, "!")) {
        return new_unary(ps, ND_LOGNOT, parse_cast(ps), ps->ty_int);
    }
    if (consume(ps, "&")) {
        struct c17_node *x = parse_cast(ps);
        if (x->kind == ND_CALL || x->kind == ND_TERNARY || x->kind == ND_VA_ARG
            || x->kind == ND_ASSIGN) {
            p_err(ps, "cannot take address of non-lvalue expression");
        } else if (x->kind == ND_MEMBER && x->member != NULL && x->member->is_bitfield) {
            p_err(ps, "cannot take address of bitfield");
        }
        return new_unary(ps, ND_ADDR, x, ptr_to(ps, x->type));
    }
    if (consume(ps, "*")) {
        struct c17_node *x = parse_cast(ps);
        if (x->type->kind != TY_PTR && x->type->kind != TY_ARRAY) {
            p_err(ps, "invalid pointer dereference");
            return new_num(ps, 0, ps->ty_int);
        }
        return new_unary(ps, ND_DEREF, x, x->type->base);
    }
    if (consume(ps, "++")) {
        return make_compound_assign(ps, ND_ADD, parse_unary(ps), new_num(ps, 1, ps->ty_int));
    }
    if (consume(ps, "--")) {
        return make_compound_assign(ps, ND_SUB, parse_unary(ps), new_num(ps, 1, ps->ty_int));
    }
    if (ps->tok->kind == KW_SIZEOF) {
        ps->tok = ps->tok->next;
        if (tok_eq(ps->tok, "(") && is_typename_tok(ps, ps->tok->next) && !is_compound_literal_start(ps)) {
            ps->tok = ps->tok->next;
            struct c17_type *ty = parse_typename(ps);
            expect(ps, ")");
            return new_num(ps, (int64_t)ty->size, ps->ty_ulong);
        }
        struct c17_node *x = parse_unary(ps);
        if (x->kind == ND_MEMBER && x->member != NULL && x->member->is_bitfield) {
            p_err(ps, "cannot apply sizeof to bitfield");
        }
        return new_num(ps, (int64_t)x->type->size, ps->ty_ulong);
    }
    if (ps->tok->kind == KW_ALIGNOF) {
        ps->tok = ps->tok->next;
        expect(ps, "(");
        struct c17_type *ty = parse_typename(ps);
        expect(ps, ")");
        return new_num(ps, (int64_t)ty->align, ps->ty_ulong);
    }
    return parse_postfix(ps);
}

static struct c17_node *parse_cast(struct c17_parser *ps)
{
    if (tok_eq(ps->tok, "(") && is_typename_tok(ps, ps->tok->next) && !is_compound_literal_start(ps)) {
        ps->tok = ps->tok->next;
        struct c17_type *ty = parse_typename(ps);
        expect(ps, ")");
        struct c17_node *op = parse_cast(ps);
        if ((ty_is_fp(ty) && ty_is_ptr_like(op->type))
            || (ty->kind == TY_PTR && ty_is_fp(op->type))) {
            p_err(ps, "invalid cast between pointer and floating-point type");
        }
        return new_cast(ps, op, ty);
    }
    return parse_unary(ps);
}

static struct c17_node *parse_mul(struct c17_parser *ps)
{
    struct c17_node *n = parse_cast(ps);
    for (;;) {
        if (consume(ps, "*")) {
            struct c17_node *r = promote_bitfield_rvalue(ps, parse_cast(ps));
            n = promote_bitfield_rvalue(ps, n);
            if ((ty_is_fp(n->type) || ty_is_fp(r->type))
                && (!ty_is_arith(n->type) || !ty_is_arith(r->type))) {
                p_err(ps, "invalid operands to '*'");
                return new_num(ps, 0, ps->ty_int);
            }
            struct c17_type *ct = ty_common(ps, n->type, r->type);
            if (ty_is_fp(ct)) {
                n = cast_if_diff(ps, n, ct);
                r = cast_if_diff(ps, r, ct);
            }
            n = new_bin(ps, ND_MUL, n, r, ct);
        } else if (consume(ps, "/")) {
            struct c17_node *r = promote_bitfield_rvalue(ps, parse_cast(ps));
            n = promote_bitfield_rvalue(ps, n);
            if ((ty_is_fp(n->type) || ty_is_fp(r->type))
                && (!ty_is_arith(n->type) || !ty_is_arith(r->type))) {
                p_err(ps, "invalid operands to '/'");
                return new_num(ps, 0, ps->ty_int);
            }
            struct c17_type *ct = ty_common(ps, n->type, r->type);
            if (ty_is_fp(ct)) {
                n = cast_if_diff(ps, n, ct);
                r = cast_if_diff(ps, r, ct);
            }
            n = new_bin(ps, ND_DIV, n, r, ct);
        } else if (consume(ps, "%")) {
            struct c17_node *r = promote_bitfield_rvalue(ps, parse_cast(ps));
            n = promote_bitfield_rvalue(ps, n);
            if (ty_is_fp(n->type) || ty_is_fp(r->type)) {
                p_err(ps, "invalid floating-point operand to '%'");
            }
            n = new_bin(ps, ND_MOD, n, r, ty_common(ps, n->type, r->type));
        } else {
            break;
        }
    }
    return n;
}

static struct c17_node *parse_add(struct c17_parser *ps)
{
    struct c17_node *n = parse_mul(ps);
    for (;;) {
        if (consume(ps, "+")) n = make_add(ps, n, parse_mul(ps));
        else if (consume(ps, "-")) n = make_sub(ps, n, parse_mul(ps));
        else break;
    }
    return n;
}

static struct c17_node *parse_shift(struct c17_parser *ps)
{
    struct c17_node *n = parse_add(ps);
    for (;;) {
        if (consume(ps, "<<")) {
            struct c17_node *r = promote_bitfield_rvalue(ps, parse_add(ps));
            n = promote_bitfield_rvalue(ps, n);
            if (ty_is_fp(n->type) || ty_is_fp(r->type)) p_err(ps, "invalid floating-point operand to '<<'");
            struct c17_type *lt = n->type->size < 4U ? ps->ty_int : n->type;
            n = new_bin(ps, ND_SHL, n, r, lt);
        } else if (consume(ps, ">>")) {
            struct c17_node *r = promote_bitfield_rvalue(ps, parse_add(ps));
            n = promote_bitfield_rvalue(ps, n);
            if (ty_is_fp(n->type) || ty_is_fp(r->type)) p_err(ps, "invalid floating-point operand to '>>'");
            struct c17_type *lt = n->type->size < 4U ? ps->ty_int : n->type;
            n = new_bin(ps, ND_SHR, n, r, lt);
        } else break;
    }
    return n;
}

static struct c17_node *make_cmp(
    struct c17_parser *ps,
    enum c17_node_kind kind,
    struct c17_node *l,
    struct c17_node *r
)
{
    l = promote_bitfield_rvalue(ps, l);
    r = promote_bitfield_rvalue(ps, r);
    if (ty_is_fp(l->type) || ty_is_fp(r->type)) {
        if (!ty_is_arith(l->type) || !ty_is_arith(r->type)) {
            p_err(ps, "invalid operands to comparison");
            return new_num(ps, 0, ps->ty_int);
        }
        struct c17_type *ct = ty_common(ps, l->type, r->type);
        l = cast_if_diff(ps, l, ct);
        r = cast_if_diff(ps, r, ct);
    }
    return new_bin(ps, kind, l, r, ps->ty_int);
}

static struct c17_node *parse_rel(struct c17_parser *ps)
{
    struct c17_node *n = parse_shift(ps);
    for (;;) {
        if (consume(ps, "<")) n = make_cmp(ps, ND_LT, n, parse_shift(ps));
        else if (consume(ps, "<=")) n = make_cmp(ps, ND_LE, n, parse_shift(ps));
        else if (consume(ps, ">")) n = make_cmp(ps, ND_LT, parse_shift(ps), n);
        else if (consume(ps, ">=")) n = make_cmp(ps, ND_LE, parse_shift(ps), n);
        else break;
    }
    return n;
}

static struct c17_node *parse_eq(struct c17_parser *ps)
{
    struct c17_node *n = parse_rel(ps);
    for (;;) {
        if (consume(ps, "==")) n = make_cmp(ps, ND_EQ, n, parse_rel(ps));
        else if (consume(ps, "!=")) n = make_cmp(ps, ND_NE, n, parse_rel(ps));
        else break;
    }
    return n;
}

static struct c17_node *parse_bitand(struct c17_parser *ps)
{
    struct c17_node *n = parse_eq(ps);
    while (consume(ps, "&")) {
        struct c17_node *r = promote_bitfield_rvalue(ps, parse_eq(ps));
        n = promote_bitfield_rvalue(ps, n);
        if (ty_is_fp(n->type) || ty_is_fp(r->type)) p_err(ps, "invalid floating-point operand to '&'");
        n = new_bin(ps, ND_BITAND, n, r, ty_common(ps, n->type, r->type));
    }
    return n;
}

static struct c17_node *parse_bitxor(struct c17_parser *ps)
{
    struct c17_node *n = parse_bitand(ps);
    while (consume(ps, "^")) {
        struct c17_node *r = promote_bitfield_rvalue(ps, parse_bitand(ps));
        n = promote_bitfield_rvalue(ps, n);
        if (ty_is_fp(n->type) || ty_is_fp(r->type)) p_err(ps, "invalid floating-point operand to '^'");
        n = new_bin(ps, ND_BITXOR, n, r, ty_common(ps, n->type, r->type));
    }
    return n;
}

static struct c17_node *parse_bitor(struct c17_parser *ps)
{
    struct c17_node *n = parse_bitxor(ps);
    while (consume(ps, "|")) {
        struct c17_node *r = promote_bitfield_rvalue(ps, parse_bitxor(ps));
        n = promote_bitfield_rvalue(ps, n);
        if (ty_is_fp(n->type) || ty_is_fp(r->type)) p_err(ps, "invalid floating-point operand to '|'");
        n = new_bin(ps, ND_BITOR, n, r, ty_common(ps, n->type, r->type));
    }
    return n;
}

static struct c17_node *parse_logand(struct c17_parser *ps)
{
    struct c17_node *n = parse_bitor(ps);
    while (consume(ps, "&&")) {
        n = new_bin(ps, ND_LOGAND, n, parse_bitor(ps), ps->ty_int);
    }
    return n;
}

static struct c17_node *parse_logor(struct c17_parser *ps)
{
    struct c17_node *n = parse_logand(ps);
    while (consume(ps, "||")) {
        n = new_bin(ps, ND_LOGOR, n, parse_logand(ps), ps->ty_int);
    }
    return n;
}

static struct c17_node *parse_ternary(struct c17_parser *ps)
{
    struct c17_node *c = parse_logor(ps);
    if (consume(ps, "?")) {
        struct c17_node *t = promote_bitfield_rvalue(ps, parse_expr(ps));
        expect(ps, ":");
        struct c17_node *f = promote_bitfield_rvalue(ps, parse_ternary(ps));
        if ((ty_is_fp(t->type) || ty_is_fp(f->type))
            && (!ty_is_arith(t->type) || !ty_is_arith(f->type))) {
            p_err(ps, "incompatible operand types in '?:'");
            return new_num(ps, 0, ps->ty_int);
        }
        struct c17_type *rt = NULL;
        if (t->type->kind == TY_VOID || f->type->kind == TY_VOID) {
            rt = ps->ty_void;
        } else if (t->type->kind == TY_STRUCT || t->type->kind == TY_UNION
                   || f->type->kind == TY_STRUCT || f->type->kind == TY_UNION) {
            if (t->type != f->type) {
                p_err(ps, "incompatible struct/union types in '?:'");
                return new_num(ps, 0, ps->ty_int);
            }
            rt = t->type;
        } else {
            rt = ty_is_ptr_like(t->type) ? t->type
                : (ty_is_ptr_like(f->type) ? f->type : ty_common(ps, t->type, f->type));
        }
        if (ty_is_fp(rt)) {
            t = cast_if_diff(ps, t, rt);
            f = cast_if_diff(ps, f, rt);
        }
        struct c17_node *n = new_node(ps, ND_TERNARY, rt);
        n->cond = c;
        n->then_b = t;
        n->else_b = f;
        return n;
    }
    return c;
}

static struct c17_node *parse_assign(struct c17_parser *ps)
{
    struct c17_node *n = parse_ternary(ps);
    if (consume(ps, "=")) {
        struct c17_node *rhs = parse_assign(ps);
        if (ty_is_fp(n->type) || ty_is_fp(rhs->type)) {
            if (!ty_is_arith(n->type) || !ty_is_arith(rhs->type)) {
                p_err(ps, "incompatible floating-point assignment");
                return new_num(ps, 0, ps->ty_int);
            }
            rhs = cast_if_diff(ps, rhs, n->type);
        }
        return new_bin(ps, ND_ASSIGN, n, rhs, n->type);
    }
    if (consume(ps, "+=")) return make_compound_assign(ps, ND_ADD, n, parse_assign(ps));
    if (consume(ps, "-=")) return make_compound_assign(ps, ND_SUB, n, parse_assign(ps));
    if (consume(ps, "*=")) return make_compound_assign(ps, ND_MUL, n, parse_assign(ps));
    if (consume(ps, "/=")) return make_compound_assign(ps, ND_DIV, n, parse_assign(ps));
    if (consume(ps, "%=")) return make_compound_assign(ps, ND_MOD, n, parse_assign(ps));
    if (consume(ps, "<<=")) return make_compound_assign(ps, ND_SHL, n, parse_assign(ps));
    if (consume(ps, ">>=")) return make_compound_assign(ps, ND_SHR, n, parse_assign(ps));
    if (consume(ps, "&=")) return make_compound_assign(ps, ND_BITAND, n, parse_assign(ps));
    if (consume(ps, "^=")) return make_compound_assign(ps, ND_BITXOR, n, parse_assign(ps));
    if (consume(ps, "|=")) return make_compound_assign(ps, ND_BITOR, n, parse_assign(ps));
    return n;
}

static struct c17_node *parse_expr(struct c17_parser *ps)
{
    struct c17_node *n = parse_assign(ps);
    while (consume(ps, ",")) {
        struct c17_node *r = parse_assign(ps);
        n = new_bin(ps, ND_COMMA, n, r, r->type);
    }
    return n;
}

/* ---------- Local & Global Initializer Parsing ---------- */

static void append_stmt(struct c17_node **head, struct c17_node **tail, struct c17_node *st)
{
    if (st == NULL) return;
    if (*head == NULL) *head = st;
    else (*tail)->next = st;
    *tail = st;
    while ((*tail)->next != NULL) *tail = (*tail)->next;
}

static bool is_braced_str_init(const struct c17_tok *t)
{
    if (t == NULL || !tok_eq(t, "{") || t->next == NULL || t->next->kind != TK_STR) {
        return false;
    }
    const struct c17_tok *after = t->next->next;
    if (after == NULL) return false;
    if (tok_eq(after, "}")) return true;
    return tok_eq(after, ",") && after->next != NULL && tok_eq(after->next, "}");
}

enum { C17_INIT_MAX_DEPTH = 32 };

struct c17_linit_frame {
    struct c17_type *ty;
    size_t idx;
    struct c17_member *mem;
    struct c17_node *expr;
};

static bool linit_frame_leaf(
    struct c17_parser *ps,
    const struct c17_linit_frame *f,
    struct c17_node **expr_out,
    struct c17_type **ty_out
)
{
    if (f->ty->kind == TY_ARRAY) {
        if (!f->ty->array_incomplete && f->idx >= f->ty->array_len) {
            return false;
        }
        *expr_out = new_unary(
            ps, ND_DEREF, make_add(ps, f->expr, new_num(ps, (int64_t)f->idx, ps->ty_long)), f->ty->base
        );
        *ty_out = f->ty->base;
        return true;
    }
    if (f->mem == NULL) {
        return false;
    }
    struct c17_node *me = new_unary(ps, ND_MEMBER, f->expr, f->mem->type);
    me->member = f->mem;
    *expr_out = me;
    *ty_out = f->mem->type;
    return true;
}

static void linit_cursor_advance(struct c17_linit_frame *stack, size_t *depth)
{
    while (*depth > 0U) {
        struct c17_linit_frame *f = &stack[*depth - 1U];
        if (f->ty->kind == TY_ARRAY) {
            ++f->idx;
            if (f->ty->array_incomplete || f->idx < f->ty->array_len) {
                break;
            }
            --(*depth);
        } else if (f->ty->kind == TY_STRUCT) {
            f->mem = init_next_member(f->mem != NULL ? f->mem->next : NULL);
            if (f->mem != NULL) {
                break;
            }
            --(*depth);
        } else {
            f->mem = NULL;
            --(*depth);
        }
    }
}

static bool is_plain_str_init_tok(const struct c17_tok *t)
{
    if (t == NULL || t->kind != TK_STR) return false;
    return t->next == NULL || tok_eq(t->next, ",") || tok_eq(t->next, "}") || tok_eq(t->next, ";");
}

static void emit_local_init_assign(
    struct c17_parser *ps,
    struct c17_node *target_expr,
    struct c17_type *ty,
    struct c17_node *val,
    struct c17_node **head,
    struct c17_node **tail
)
{
    if (ps->failed || val == NULL) return;
    if (ty->kind == TY_ARRAY
        || ((ty->kind == TY_STRUCT || ty->kind == TY_UNION) && val->type != ty)) {
        p_err(ps, "incompatible aggregate initializer");
        return;
    }
    if (ty_is_fp(ty) || ty_is_fp(val->type)) {
        if (!ty_is_arith(ty) || !ty_is_arith(val->type)) {
            p_err(ps, "incompatible floating-point initializer");
        } else {
            val = cast_if_diff(ps, val, ty);
        }
    }
    append_stmt(head, tail, new_unary(ps, ND_EXPR_STMT, new_bin(ps, ND_ASSIGN, target_expr, val, ty), ps->ty_void));
}

static void parse_local_init_rec(
    struct c17_parser *ps,
    struct c17_node *target_expr,
    struct c17_type *ty,
    struct c17_node **head,
    struct c17_node **tail
)
{
    if (ty->kind == TY_ARRAY && ty->base->kind == TY_CHAR && is_braced_str_init(ps->tok)) {
        ps->tok = ps->tok->next; /* consume '{' */
        parse_local_init_rec(ps, target_expr, ty, head, tail);
        (void)consume(ps, ",");
        expect(ps, "}");
        return;
    }
    if (ty->kind == TY_ARRAY && ty->base->kind == TY_CHAR && is_plain_str_init_tok(ps->tok)) {
        size_t slen = ps->tok->str_len;
        const char *sdata = ps->tok->str_val;
        if (ty->array_incomplete) {
            ty->array_len = slen;
            ty->size = slen;
            ty->array_incomplete = false;
            ty->is_complete = true;
        }
        size_t copy_n = slen < ty->array_len ? slen : ty->array_len;
        for (size_t i = 0U; i < copy_n; ++i) {
            struct c17_node *elem = new_unary(
                ps, ND_DEREF, make_add(ps, target_expr, new_num(ps, (int64_t)i, ps->ty_long)), ps->ty_char
            );
            append_stmt(
                head, tail,
                new_unary(ps, ND_EXPR_STMT, new_bin(ps, ND_ASSIGN, elem, new_num(ps, (unsigned char)sdata[i], ps->ty_char), ps->ty_char), ps->ty_void)
            );
        }
        ps->tok = ps->tok->next;
        return;
    }
    if ((ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_UNION) && consume(ps, "{")) {
        struct c17_linit_frame *stack = (struct c17_linit_frame *)calloc(
            C17_INIT_MAX_DEPTH, sizeof(*stack)
        );
        if (stack == NULL) {
            p_err(ps, "out of memory");
            return;
        }
        size_t depth = 1U;
        size_t max_len = 0U;

        stack[0] = (struct c17_linit_frame){
            .ty = ty,
            .idx = 0U,
            .mem = (ty->kind == TY_ARRAY) ? NULL : init_next_member(ty->members),
            .expr = target_expr,
        };
        if (ty->kind != TY_ARRAY && stack[0].mem == NULL) {
            depth = 0U;
        }

        while (!ps->failed && !tok_eq(ps->tok, "}") && ps->tok->kind != TK_EOF) {
            bool designated = (tok_eq(ps->tok, ".") || tok_eq(ps->tok, "["));

            if (designated) {
                depth = 1U;
                stack[0] = (struct c17_linit_frame){
                    .ty = ty, .idx = 0U, .mem = NULL, .expr = target_expr,
                };
                bool first_desig = true;

                while (!ps->failed && (tok_eq(ps->tok, ".") || tok_eq(ps->tok, "["))) {
                    if (!first_desig) {
                        struct c17_node *ce = NULL;
                        struct c17_type *ct = NULL;
                        if (!linit_frame_leaf(ps, &stack[depth - 1U], &ce, &ct)
                            || depth >= C17_INIT_MAX_DEPTH) {
                            p_err(ps, "invalid nested designator");
                            break;
                        }
                        stack[depth++] = (struct c17_linit_frame){
                            .ty = ct, .idx = 0U, .mem = NULL, .expr = ce,
                        };
                    }
                    first_desig = false;
                    struct c17_linit_frame *top = &stack[depth - 1U];

                    if (consume(ps, "[")) {
                        int64_t di = parse_const_int(ps);
                        expect(ps, "]");
                        if (top->ty->kind != TY_ARRAY || di < 0
                            || (!top->ty->array_incomplete && (size_t)di >= top->ty->array_len)) {
                            p_err(ps, "array designator index out of bounds");
                            break;
                        }
                        top->idx = (size_t)di;
                    } else if (consume(ps, ".")) {
                        if (ps->tok->kind != TK_IDENT
                            || (top->ty->kind != TY_STRUCT && top->ty->kind != TY_UNION)) {
                            p_err(ps, "invalid member designator");
                            break;
                        }
                        char *mn = tok_ident_dup(ps->tok);
                        ps->tok = ps->tok->next;
                        struct c17_member *mpath[16];
                        size_t mplen = 0U;
                        bool found = find_member_path(top->ty, mn, mpath, 16U, &mplen);
                        free(mn);
                        if (!found || mplen == 0U) {
                            p_err(ps, "unknown member in designator");
                            break;
                        }
                        for (size_t k = 0U; k < mplen; ++k) {
                            stack[depth - 1U].mem = mpath[k];
                            if (k + 1U < mplen) {
                                if (depth >= C17_INIT_MAX_DEPTH) {
                                    p_err(ps, "designator nesting too deep");
                                    break;
                                }
                                struct c17_node *mid = new_unary(ps, ND_MEMBER, stack[depth - 1U].expr, mpath[k]->type);
                                mid->member = mpath[k];
                                stack[depth++] = (struct c17_linit_frame){
                                    .ty = mpath[k]->type, .idx = 0U, .mem = NULL, .expr = mid,
                                };
                            }
                        }
                    }
                }
                expect(ps, "=");
                if (ps->failed) break;
                if (ty->kind == TY_ARRAY && stack[0].idx + 1U > max_len) {
                    max_len = stack[0].idx + 1U;
                }
                struct c17_node *leaf_expr = NULL;
                struct c17_type *leaf_ty = NULL;
                if (linit_frame_leaf(ps, &stack[depth - 1U], &leaf_expr, &leaf_ty)) {
                    parse_local_init_rec(ps, leaf_expr, leaf_ty, head, tail);
                } else {
                    (void)parse_assign(ps);
                }
                linit_cursor_advance(stack, &depth);
            } else if (depth == 0U) {
                (void)parse_assign(ps);
            } else {
                if (ty->kind == TY_ARRAY && stack[0].idx + 1U > max_len) {
                    max_len = stack[0].idx + 1U;
                }
                struct c17_node *leaf_expr = NULL;
                struct c17_type *leaf_ty = NULL;
                if (!linit_frame_leaf(ps, &stack[depth - 1U], &leaf_expr, &leaf_ty)) {
                    (void)parse_assign(ps);
                } else if (tok_eq(ps->tok, "{")) {
                    parse_local_init_rec(ps, leaf_expr, leaf_ty, head, tail);
                } else if (is_plain_str_init_tok(ps->tok)) {
                    while (!ps->failed && depth < C17_INIT_MAX_DEPTH
                           && ((leaf_ty->kind == TY_ARRAY && leaf_ty->base->kind != TY_CHAR)
                               || leaf_ty->kind == TY_STRUCT || leaf_ty->kind == TY_UNION)) {
                        struct c17_member *fm = (leaf_ty->kind == TY_ARRAY)
                            ? NULL : init_next_member(leaf_ty->members);
                        if (leaf_ty->kind != TY_ARRAY && fm == NULL) break;
                        stack[depth++] = (struct c17_linit_frame){
                            .ty = leaf_ty, .idx = 0U, .mem = fm, .expr = leaf_expr,
                        };
                        if (!linit_frame_leaf(ps, &stack[depth - 1U], &leaf_expr, &leaf_ty)) break;
                    }
                    parse_local_init_rec(ps, leaf_expr, leaf_ty, head, tail);
                } else {
                    struct c17_node *val = parse_assign(ps);
                    while (!ps->failed && depth < C17_INIT_MAX_DEPTH
                           && (leaf_ty->kind == TY_ARRAY
                               || ((leaf_ty->kind == TY_STRUCT || leaf_ty->kind == TY_UNION)
                                   && val->type != leaf_ty))) {
                        struct c17_member *fm = (leaf_ty->kind == TY_ARRAY)
                            ? NULL : init_next_member(leaf_ty->members);
                        if (leaf_ty->kind != TY_ARRAY && fm == NULL) break;
                        stack[depth++] = (struct c17_linit_frame){
                            .ty = leaf_ty, .idx = 0U, .mem = fm, .expr = leaf_expr,
                        };
                        if (!linit_frame_leaf(ps, &stack[depth - 1U], &leaf_expr, &leaf_ty)) break;
                    }
                    emit_local_init_assign(ps, leaf_expr, leaf_ty, val, head, tail);
                }
                linit_cursor_advance(stack, &depth);
            }
            if (!consume(ps, ",")) break;
        }
        expect(ps, "}");
        free(stack);
        if (ty->kind == TY_ARRAY && ty->array_incomplete) {
            ty->array_len = max_len;
            ty->size = max_len * ty->base->size;
            ty->array_incomplete = false;
            ty->is_complete = true;
        }
        return;
    }
    if (consume(ps, "{")) {
        parse_local_init_rec(ps, target_expr, ty, head, tail);
        (void)consume(ps, ",");
        expect(ps, "}");
        return;
    }
    struct c17_node *val = parse_assign(ps);
    emit_local_init_assign(ps, target_expr, ty, val, head, tail);
}

static void clear_ginit_relocs(struct c17_var *gvar, size_t off, size_t size)
{
    struct c17_grel **pp = &gvar->init_relocs;

    while (*pp != NULL) {
        struct c17_grel *gr = *pp;

        if (gr->offset < off + size && gr->offset + 8U > off) {
            *pp = gr->next;
            free(gr->sym_name);
            free(gr);
        } else {
            pp = &gr->next;
        }
    }
}

static void write_ginit_scalar(
    struct c17_parser *ps,
    struct c17_var *gvar,
    size_t off,
    struct c17_type *ty,
    struct c17_node *expr
)
{
    if (off + ty->size > gvar->init_size) return;
    if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        p_err(ps, "incompatible aggregate global initializer");
        return;
    }
    clear_ginit_relocs(gvar, off, ty->size);
    if (ty_is_fp(ty)) {
        double dv = 0.0;
        if (!eval_const_fp(expr, &dv)) {
            p_err(ps, "non-constant floating-point global initializer");
            return;
        }
        if (ty->kind == TY_FLOAT) {
            float fv = (float)dv;
            uint32_t fb = 0U;
            memcpy(&fb, &fv, sizeof(fb));
            c17_write_u32(gvar->init_data + off, fb);
        } else {
            uint64_t db = 0U;
            memcpy(&db, &dv, sizeof(db));
            c17_write_u64(gvar->init_data + off, db);
        }
        return;
    }
    if (ty_is_int(ty) && expr != NULL && ty_is_fp(expr->type)) {
        expr = cast_if_diff(ps, expr, ty);
    }
    int64_t v = 0;
    const char *sym = NULL;

    if (!eval_const_expr(expr, &v, &sym)) {
        p_err(ps, "non-constant global initializer");
        return;
    }
    if (sym != NULL) {
        if (ty->size != 8U) {
            p_err(ps, "pointer relocation in non-64-bit global");
            return;
        }
        struct c17_grel *gr = (struct c17_grel *)calloc(1U, sizeof(*gr));
        if (gr != NULL) {
            gr->offset = off;
            gr->sym_name = c17_strdup(sym);
            gr->addend = v;
            gr->next = gvar->init_relocs;
            gvar->init_relocs = gr;
        }
        c17_write_u64(gvar->init_data + off, 0U);
        return;
    }
    if (ty->size == 1U) gvar->init_data[off] = (uint8_t)v;
    else if (ty->size == 2U) c17_write_u16(gvar->init_data + off, (uint16_t)v);
    else if (ty->size == 4U) c17_write_u32(gvar->init_data + off, (uint32_t)v);
    else if (ty->size == 8U) c17_write_u64(gvar->init_data + off, (uint64_t)v);
}

static void ensure_ginit_cap(struct c17_parser *ps, struct c17_var *gvar, size_t need)
{
    if (need <= gvar->init_size) return;
    uint8_t *nb = (uint8_t *)realloc(gvar->init_data, need);
    if (nb == NULL) {
        p_err(ps, "out of memory");
        return;
    }
    memset(nb + gvar->init_size, 0, need - gvar->init_size);
    gvar->init_data = nb;
    gvar->init_size = need;
}

static void write_ginit_bitfield(
    struct c17_parser *ps,
    struct c17_var *gvar,
    size_t off,
    const struct c17_member *bm,
    struct c17_node *expr
)
{
    size_t usz = bm->type->size;
    if (off + usz > gvar->init_size) return;
    if (expr != NULL && ty_is_fp(expr->type)) {
        expr = cast_if_diff(ps, expr, bm->type);
    }
    int64_t v = 0;
    const char *sym = NULL;
    if (!eval_const_expr(expr, &v, &sym) || sym != NULL) {
        p_err(ps, "non-constant bitfield global initializer");
        return;
    }
    clear_ginit_relocs(gvar, off, usz);
    uint64_t uv = (bm->type->kind == TY_BOOL) ? (v != 0 ? 1U : 0U) : (uint64_t)v;
    uint64_t fmask = bm->bit_width >= 64U
        ? UINT64_MAX : ((UINT64_C(1) << bm->bit_width) - 1U);
    uint64_t smask = fmask << bm->bit_offset;
    uint64_t cur = 0U;

    if (usz == 1U) cur = gvar->init_data[off];
    else if (usz == 2U) cur = c17_read_u16(gvar->init_data + off);
    else if (usz == 4U) cur = c17_read_u32(gvar->init_data + off);
    else cur = c17_read_u64(gvar->init_data + off);

    cur = (cur & ~smask) | ((uv & fmask) << bm->bit_offset);

    if (usz == 1U) gvar->init_data[off] = (uint8_t)cur;
    else if (usz == 2U) c17_write_u16(gvar->init_data + off, (uint16_t)cur);
    else if (usz == 4U) c17_write_u32(gvar->init_data + off, (uint32_t)cur);
    else c17_write_u64(gvar->init_data + off, cur);
}

static void parse_ginit_bitfield(
    struct c17_parser *ps,
    struct c17_var *gvar,
    size_t off,
    const struct c17_member *bm
)
{
    if (consume(ps, "{")) {
        parse_ginit_bitfield(ps, gvar, off, bm);
        (void)consume(ps, ",");
        expect(ps, "}");
        return;
    }
    struct c17_node *e = parse_assign(ps);
    write_ginit_bitfield(ps, gvar, off, bm, e);
}

struct c17_ginit_frame {
    struct c17_type *ty;
    size_t idx;
    struct c17_member *mem;
    size_t off;
};

static bool ginit_frame_leaf(
    const struct c17_ginit_frame *f,
    size_t *off_out,
    struct c17_type **ty_out,
    struct c17_member **mem_out
)
{
    if (f->ty->kind == TY_ARRAY) {
        if (!f->ty->array_incomplete && f->idx >= f->ty->array_len) {
            return false;
        }
        *off_out = f->off + f->idx * f->ty->base->size;
        *ty_out = f->ty->base;
        if (mem_out != NULL) *mem_out = NULL;
        return true;
    }
    if (f->mem == NULL) {
        return false;
    }
    *off_out = f->off + f->mem->offset;
    *ty_out = f->mem->type;
    if (mem_out != NULL) *mem_out = f->mem;
    return true;
}

static void ginit_cursor_advance(struct c17_ginit_frame *stack, size_t *depth)
{
    while (*depth > 0U) {
        struct c17_ginit_frame *f = &stack[*depth - 1U];
        if (f->ty->kind == TY_ARRAY) {
            ++f->idx;
            if (f->ty->array_incomplete || f->idx < f->ty->array_len) {
                break;
            }
            --(*depth);
        } else if (f->ty->kind == TY_STRUCT) {
            f->mem = init_next_member(f->mem != NULL ? f->mem->next : NULL);
            if (f->mem != NULL) {
                break;
            }
            --(*depth);
        } else {
            f->mem = NULL;
            --(*depth);
        }
    }
}

static void parse_global_init_rec(
    struct c17_parser *ps,
    struct c17_var *gvar,
    size_t off,
    struct c17_type *ty
)
{
    if (ty->kind == TY_ARRAY && ty->base->kind == TY_CHAR && is_braced_str_init(ps->tok)) {
        ps->tok = ps->tok->next; /* consume '{' */
        parse_global_init_rec(ps, gvar, off, ty);
        (void)consume(ps, ",");
        expect(ps, "}");
        return;
    }
    if (ty->kind == TY_ARRAY && ty->base->kind == TY_CHAR && is_plain_str_init_tok(ps->tok)) {
        size_t slen = ps->tok->str_len;
        if (ty->array_incomplete) {
            ty->array_len = slen;
            ty->size = slen;
            ty->array_incomplete = false;
            ty->is_complete = true;
            ensure_ginit_cap(ps, gvar, off + slen);
        }
        size_t cn = slen < ty->array_len ? slen : ty->array_len;
        if (off + cn <= gvar->init_size) {
            clear_ginit_relocs(gvar, off, cn);
            memcpy(gvar->init_data + off, ps->tok->str_val, cn);
        }
        ps->tok = ps->tok->next;
        return;
    }
    if ((ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_UNION) && consume(ps, "{")) {
        struct c17_ginit_frame *stack = (struct c17_ginit_frame *)calloc(
            C17_INIT_MAX_DEPTH, sizeof(*stack)
        );
        if (stack == NULL) {
            p_err(ps, "out of memory");
            return;
        }
        size_t depth = 1U;
        size_t max_len = 0U;

        stack[0] = (struct c17_ginit_frame){
            .ty = ty,
            .idx = 0U,
            .mem = (ty->kind == TY_ARRAY) ? NULL : init_next_member(ty->members),
            .off = off,
        };
        if (ty->kind != TY_ARRAY && stack[0].mem == NULL) {
            depth = 0U;
        }

        while (!ps->failed && !tok_eq(ps->tok, "}") && ps->tok->kind != TK_EOF) {
            bool designated = (tok_eq(ps->tok, ".") || tok_eq(ps->tok, "["));

            if (designated) {
                depth = 1U;
                stack[0] = (struct c17_ginit_frame){
                    .ty = ty, .idx = 0U, .mem = NULL, .off = off,
                };
                bool first_desig = true;

                while (!ps->failed && (tok_eq(ps->tok, ".") || tok_eq(ps->tok, "["))) {
                    if (!first_desig) {
                        size_t co = 0U;
                        struct c17_type *ct = NULL;
                        if (!ginit_frame_leaf(&stack[depth - 1U], &co, &ct, NULL)
                            || depth >= C17_INIT_MAX_DEPTH) {
                            p_err(ps, "invalid nested designator");
                            break;
                        }
                        stack[depth++] = (struct c17_ginit_frame){
                            .ty = ct, .idx = 0U, .mem = NULL, .off = co,
                        };
                    }
                    first_desig = false;
                    struct c17_ginit_frame *top = &stack[depth - 1U];

                    if (consume(ps, "[")) {
                        int64_t di = parse_const_int(ps);
                        expect(ps, "]");
                        if (top->ty->kind != TY_ARRAY || di < 0
                            || (!top->ty->array_incomplete && (size_t)di >= top->ty->array_len)) {
                            p_err(ps, "array designator index out of bounds");
                            break;
                        }
                        top->idx = (size_t)di;
                    } else if (consume(ps, ".")) {
                        if (ps->tok->kind != TK_IDENT
                            || (top->ty->kind != TY_STRUCT && top->ty->kind != TY_UNION)) {
                            p_err(ps, "invalid member designator");
                            break;
                        }
                        char *mn = tok_ident_dup(ps->tok);
                        ps->tok = ps->tok->next;
                        struct c17_member *mpath[16];
                        size_t mplen = 0U;
                        bool found = find_member_path(top->ty, mn, mpath, 16U, &mplen);
                        free(mn);
                        if (!found || mplen == 0U) {
                            p_err(ps, "unknown member in designator");
                            break;
                        }
                        for (size_t k = 0U; k < mplen; ++k) {
                            stack[depth - 1U].mem = mpath[k];
                            if (k + 1U < mplen) {
                                if (depth >= C17_INIT_MAX_DEPTH) {
                                    p_err(ps, "designator nesting too deep");
                                    break;
                                }
                                size_t sub_off = stack[depth - 1U].off + mpath[k]->offset;
                                stack[depth++] = (struct c17_ginit_frame){
                                    .ty = mpath[k]->type, .idx = 0U, .mem = NULL, .off = sub_off,
                                };
                            }
                        }
                    }
                }
                expect(ps, "=");
                if (ps->failed) break;
                if (ty->kind == TY_ARRAY && ty->array_incomplete) {
                    ensure_ginit_cap(ps, gvar, off + (stack[0].idx + 1U) * ty->base->size);
                }
                if (ty->kind == TY_ARRAY && stack[0].idx + 1U > max_len) {
                    max_len = stack[0].idx + 1U;
                }
                size_t leaf_off = 0U;
                struct c17_type *leaf_ty = NULL;
                struct c17_member *leaf_mem = NULL;
                if (ginit_frame_leaf(&stack[depth - 1U], &leaf_off, &leaf_ty, &leaf_mem)) {
                    if (leaf_mem != NULL && leaf_mem->is_bitfield) {
                        parse_ginit_bitfield(ps, gvar, leaf_off, leaf_mem);
                    } else {
                        parse_global_init_rec(ps, gvar, leaf_off, leaf_ty);
                    }
                } else {
                    (void)parse_assign(ps);
                }
                ginit_cursor_advance(stack, &depth);
            } else if (depth == 0U) {
                (void)parse_assign(ps);
            } else {
                if (ty->kind == TY_ARRAY && ty->array_incomplete) {
                    ensure_ginit_cap(ps, gvar, off + (stack[0].idx + 1U) * ty->base->size);
                }
                if (ty->kind == TY_ARRAY && stack[0].idx + 1U > max_len) {
                    max_len = stack[0].idx + 1U;
                }
                size_t leaf_off = 0U;
                struct c17_type *leaf_ty = NULL;
                struct c17_member *leaf_mem = NULL;
                if (!ginit_frame_leaf(&stack[depth - 1U], &leaf_off, &leaf_ty, &leaf_mem)) {
                    (void)parse_assign(ps);
                } else if (tok_eq(ps->tok, "{")) {
                    if (leaf_mem != NULL && leaf_mem->is_bitfield) {
                        parse_ginit_bitfield(ps, gvar, leaf_off, leaf_mem);
                    } else {
                        parse_global_init_rec(ps, gvar, leaf_off, leaf_ty);
                    }
                } else {
                    while (!ps->failed && depth < C17_INIT_MAX_DEPTH
                           && (leaf_ty->kind == TY_STRUCT || leaf_ty->kind == TY_UNION
                               || (leaf_ty->kind == TY_ARRAY
                                   && !(leaf_ty->base->kind == TY_CHAR && is_plain_str_init_tok(ps->tok))))) {
                        struct c17_member *fm = (leaf_ty->kind == TY_ARRAY)
                            ? NULL : init_next_member(leaf_ty->members);
                        if (leaf_ty->kind != TY_ARRAY && fm == NULL) break;
                        stack[depth++] = (struct c17_ginit_frame){
                            .ty = leaf_ty, .idx = 0U, .mem = fm, .off = leaf_off,
                        };
                        if (!ginit_frame_leaf(&stack[depth - 1U], &leaf_off, &leaf_ty, &leaf_mem)) break;
                    }
                    if (leaf_mem != NULL && leaf_mem->is_bitfield) {
                        parse_ginit_bitfield(ps, gvar, leaf_off, leaf_mem);
                    } else {
                        parse_global_init_rec(ps, gvar, leaf_off, leaf_ty);
                    }
                }
                ginit_cursor_advance(stack, &depth);
            }
            if (!consume(ps, ",")) break;
        }
        expect(ps, "}");
        free(stack);
        if (ty->kind == TY_ARRAY && ty->array_incomplete) {
            ty->array_len = max_len;
            ty->size = max_len * ty->base->size;
            ty->array_incomplete = false;
            ty->is_complete = true;
        }
        return;
    }
    if (consume(ps, "{")) {
        parse_global_init_rec(ps, gvar, off, ty);
        (void)consume(ps, ",");
        expect(ps, "}");
        return;
    }
    struct c17_node *e = parse_assign(ps);
    write_ginit_scalar(ps, gvar, off, ty, e);
}

/* ---------- Declaration & Statement Parser ---------- */

static struct c17_node *parse_local_decl(struct c17_parser *ps)
{
    bool is_typedef = false, is_static = false, is_extern = false;
    size_t explicit_align = 0U;
    struct c17_type *base = parse_declspec(ps, &is_typedef, &is_static, &is_extern, &explicit_align);
    struct c17_node *head = NULL;
    struct c17_node *tail = NULL;
    bool first = true;

    while (!ps->failed && !consume(ps, ";")) {
        if (!first) expect(ps, ",");
        first = false;
        int decl_line = ps->tok->line;
        uint16_t decl_file = ps->tok->file_id;
        char *nm = NULL;
        struct c17_type *ty = parse_declarator(ps, base, &nm);

        if (nm == NULL) {
            continue;
        }
        if (is_typedef) {
            if (explicit_align != 0U) p_err(ps, "_Alignas cannot be applied to typedef");
            struct c17_sym_bind *sb = scope_add_sym(ps, nm);
            if (sb != NULL) sb->typedef_ty = ty;
            free(nm);
            continue;
        }
        if (is_extern || ty->kind == TY_FUNC) {
            if (ty->kind == TY_FUNC && explicit_align != 0U) {
                p_err(ps, "_Alignas cannot be applied to function");
            } else if (explicit_align != 0U) {
                size_t nat_al = ty->align > 0U ? ty->align : 1U;
                if (explicit_align < nat_al) {
                    p_err(ps, "_Alignas cannot reduce alignment");
                }
            }
            struct c17_sym_bind *sb = scope_find_sym(ps, nm, false);
            if (sb == NULL) {
                struct c17_var *gv = new_var(ps, nm, ty);
                gv->is_global = true;
                gv->is_extern = true;
                gv->is_func = (ty->kind == TY_FUNC);
                if (explicit_align > gv->explicit_align) gv->explicit_align = explicit_align;
                gv->next = ps->tu->globals;
                ps->tu->globals = gv;
                sb = scope_add_sym(ps, nm);
                if (sb != NULL) sb->var = gv;
            }
            free(nm);
            continue;
        }
        if (explicit_align != 0U) {
            size_t nat_al = ty->align > 0U ? ty->align : 1U;
            if (explicit_align < nat_al) {
                p_err(ps, "_Alignas cannot reduce alignment");
            }
        }
        if (is_static) {
            /* Function-local static lives in .data/.bss with unique internal name. */
            char snm[96];
            (void)snprintf(snm, sizeof(snm), ".Lstat_%s_%d", nm, ps->next_tmp_id++);
            struct c17_var *sv = new_var(ps, snm, ty);
            sv->is_global = true;
            sv->is_static = true;
            sv->is_defined = true;
            sv->explicit_align = explicit_align;
            sv->next = ps->tu->globals;
            ps->tu->globals = sv;
            struct c17_sym_bind *sb = scope_add_sym(ps, nm);
            if (sb != NULL) sb->var = sv;
            free(nm);
            if (consume(ps, "=")) {
                sv->has_init = true;
                if (ty->size > 0U) ensure_ginit_cap(ps, sv, ty->size);
                parse_global_init_rec(ps, sv, 0U, ty);
            }
            continue;
        }
        struct c17_var *lv = add_local_var(ps, nm, ty);
        if (lv != NULL) lv->explicit_align = explicit_align;
        struct c17_sym_bind *sb = scope_add_sym(ps, nm);
        if (sb != NULL) sb->var = lv;
        free(nm);

        if (consume(ps, "=")) {
            struct c17_node *prev_tail = tail;
            struct c17_node *vn = new_node(ps, ND_VAR, ty);
            struct c17_node *z = NULL;
            vn->var = lv;
            if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
                /* Zero-fill aggregate first so omitted elements are 0 per C17. */
                z = new_node(ps, ND_INIT_ZERO, ty);
                z->var = lv;
                append_stmt(&head, &tail, z);
            }
            parse_local_init_rec(ps, vn, ty, &head, &tail);
            if (z != NULL) {
                z->type = lv->type;
            }
            for (struct c17_node *s = prev_tail != NULL ? prev_tail->next : head;
                 s != NULL; s = s->next) {
                s->line = decl_line;
                s->file_id = decl_file;
            }
        }
    }
    return head;
}

static struct c17_node *parse_compound_stmt(struct c17_parser *ps, bool create_scope)
{
    expect(ps, "{");
    if (create_scope) enter_scope(ps);
    struct c17_node *head = NULL;
    struct c17_node *tail = NULL;

    while (!ps->failed && ps->tok->kind != TK_EOF && !tok_eq(ps->tok, "}")) {
        if (ps->tok->kind == KW_STATIC_ASSERT) {
            parse_static_assert(ps);
        } else if (is_typename_tok(ps, ps->tok) && !tok_eq(ps->tok->next, ":")) {
            append_stmt(&head, &tail, parse_local_decl(ps));
        } else {
            append_stmt(&head, &tail, parse_stmt(ps));
        }
    }
    expect(ps, "}");
    if (create_scope) leave_scope(ps);
    struct c17_node *blk = new_node(ps, ND_BLOCK, ps->ty_void);
    blk->body = head;
    return blk;
}

static struct c17_node *parse_stmt_inner(struct c17_parser *ps)
{
    if (tok_eq(ps->tok, "{")) {
        return parse_compound_stmt(ps, true);
    }
    if (consume(ps, ";")) {
        return new_node(ps, ND_BLOCK, ps->ty_void);
    }
    if (ps->tok->kind == KW_RETURN) {
        ps->tok = ps->tok->next;
        struct c17_node *n = new_node(ps, ND_RETURN, ps->ty_void);
        if (!consume(ps, ";")) {
            n->lhs = parse_expr(ps);
            expect(ps, ";");
            if (ps->cur_func != NULL && ps->cur_func->type != NULL && ps->cur_func->type->base != NULL) {
                struct c17_type *rt = ps->cur_func->type->base;
                if ((rt->kind == TY_STRUCT || rt->kind == TY_UNION)
                    && (n->lhs == NULL || n->lhs->type != rt)) {
                    p_err(ps, "incompatible struct/union return type");
                }
            }
        }
        return n;
    }
    if (ps->tok->kind == KW_IF) {
        ps->tok = ps->tok->next;
        struct c17_node *n = new_node(ps, ND_IF, ps->ty_void);
        expect(ps, "(");
        n->cond = parse_expr(ps);
        expect(ps, ")");
        n->then_b = parse_stmt(ps);
        if (ps->tok->kind == KW_ELSE) {
            ps->tok = ps->tok->next;
            n->else_b = parse_stmt(ps);
        }
        return n;
    }
    if (ps->tok->kind == KW_WHILE) {
        ps->tok = ps->tok->next;
        struct c17_node *n = new_node(ps, ND_WHILE, ps->ty_void);
        expect(ps, "(");
        n->cond = parse_expr(ps);
        expect(ps, ")");
        n->body = parse_stmt(ps);
        return n;
    }
    if (ps->tok->kind == KW_DO) {
        ps->tok = ps->tok->next;
        struct c17_node *n = new_node(ps, ND_DO_WHILE, ps->ty_void);
        n->body = parse_stmt(ps);
        if (ps->tok->kind == KW_WHILE) ps->tok = ps->tok->next;
        else p_err(ps, "expected 'while' after do body");
        expect(ps, "(");
        n->cond = parse_expr(ps);
        expect(ps, ")");
        expect(ps, ";");
        return n;
    }
    if (ps->tok->kind == KW_FOR) {
        ps->tok = ps->tok->next;
        enter_scope(ps);
        struct c17_node *n = new_node(ps, ND_FOR, ps->ty_void);
        expect(ps, "(");
        if (!consume(ps, ";")) {
            if (is_typename_tok(ps, ps->tok)) {
                struct c17_node *blk = new_node(ps, ND_BLOCK, ps->ty_void);
                blk->body = parse_local_decl(ps);
                n->init_b = blk;
            } else {
                n->init_b = new_unary(ps, ND_EXPR_STMT, parse_expr(ps), ps->ty_void);
                expect(ps, ";");
            }
        }
        if (!consume(ps, ";")) {
            n->cond = parse_expr(ps);
            expect(ps, ";");
        }
        if (!consume(ps, ")")) {
            n->inc_b = parse_expr(ps);
            expect(ps, ")");
        }
        n->body = parse_stmt(ps);
        leave_scope(ps);
        return n;
    }
    if (ps->tok->kind == KW_SWITCH) {
        ps->tok = ps->tok->next;
        struct c17_node *n = new_node(ps, ND_SWITCH, ps->ty_void);
        expect(ps, "(");
        n->cond = parse_expr(ps);
        if (ty_is_fp(n->cond->type)) {
            p_err(ps, "switch quantity not an integer");
        }
        expect(ps, ")");
        struct c17_node *prev_sw = ps->cur_switch;
        ps->cur_switch = n;
        n->body = parse_stmt(ps);
        ps->cur_switch = prev_sw;
        return n;
    }
    if (ps->tok->kind == KW_CASE) {
        ps->tok = ps->tok->next;
        int64_t val = parse_const_int(ps);
        expect(ps, ":");
        struct c17_node *n = new_node(ps, ND_CASE, ps->ty_void);
        n->val = val;
        n->case_label_id = ps->next_case_id++;
        if (ps->cur_switch == NULL) {
            p_err(ps, "case outside switch");
        } else {
            n->case_next = ps->cur_switch->cases;
            ps->cur_switch->cases = n;
        }
        n->body = parse_stmt(ps);
        return n;
    }
    if (ps->tok->kind == KW_DEFAULT) {
        ps->tok = ps->tok->next;
        expect(ps, ":");
        struct c17_node *n = new_node(ps, ND_DEFAULT, ps->ty_void);
        n->case_label_id = ps->next_case_id++;
        if (ps->cur_switch == NULL) {
            p_err(ps, "default outside switch");
        } else {
            ps->cur_switch->default_case = n;
        }
        n->body = parse_stmt(ps);
        return n;
    }
    if (ps->tok->kind == KW_BREAK) {
        ps->tok = ps->tok->next;
        expect(ps, ";");
        return new_node(ps, ND_BREAK, ps->ty_void);
    }
    if (ps->tok->kind == KW_CONTINUE) {
        ps->tok = ps->tok->next;
        expect(ps, ";");
        return new_node(ps, ND_CONTINUE, ps->ty_void);
    }
    if (ps->tok->kind == KW_GOTO) {
        ps->tok = ps->tok->next;
        struct c17_node *n = new_node(ps, ND_GOTO, ps->ty_void);
        if (ps->tok->kind != TK_IDENT) {
            p_err(ps, "expected label name after goto");
        } else {
            n->label_name = tok_ident_dup(ps->tok);
            ps->tok = ps->tok->next;
        }
        expect(ps, ";");
        return n;
    }
    if (ps->tok->kind == TK_IDENT && tok_eq(ps->tok->next, ":")) {
        struct c17_node *n = new_node(ps, ND_LABEL, ps->ty_void);
        n->label_name = tok_ident_dup(ps->tok);
        ps->tok = ps->tok->next->next;
        n->body = parse_stmt(ps);
        return n;
    }
    struct c17_node *e = parse_expr(ps);
    expect(ps, ";");
    return new_unary(ps, ND_EXPR_STMT, e, ps->ty_void);
}

static struct c17_node *parse_stmt(struct c17_parser *ps)
{
    int st_line = ps->tok != NULL ? ps->tok->line : 1;
    uint16_t st_file = ps->tok != NULL ? ps->tok->file_id : 0U;
    struct c17_node *n = parse_stmt_inner(ps);

    if (n != NULL && n->kind != ND_BLOCK) {
        n->line = st_line;
        n->file_id = st_file;
    }
    return n;
}

/* ---------- Top-Level Translation Unit Parser ---------- */

static void parse_top_level(struct c17_parser *ps)
{
    if (ps->tok->kind == KW_STATIC_ASSERT) {
        parse_static_assert(ps);
        return;
    }
    bool is_typedef = false, is_static = false, is_extern = false;
    size_t explicit_align = 0U;
    struct c17_type *base = parse_declspec(ps, &is_typedef, &is_static, &is_extern, &explicit_align);

    if (consume(ps, ";")) {
        return;
    }
    bool first = true;

    while (!ps->failed && ps->tok->kind != TK_EOF) {
        if (!first) {
            if (consume(ps, ";")) return;
            expect(ps, ",");
        }
        first = false;
        int decl_line = ps->tok->line;
        uint16_t decl_file = ps->tok->file_id;
        char *nm = NULL;
        struct c17_type *ty = parse_declarator(ps, base, &nm);

        if (nm == NULL) {
            if (!consume(ps, ";")) {
                p_err(ps, "expected declaration");
            }
            return;
        }
        if (is_typedef) {
            if (explicit_align != 0U) p_err(ps, "_Alignas cannot be applied to typedef");
            struct c17_sym_bind *sb = scope_add_sym(ps, nm);
            if (sb != NULL) sb->typedef_ty = ty;
            free(nm);
            if (consume(ps, ";")) return;
            continue;
        }
        if (ty->kind == TY_FUNC) {
            if (explicit_align != 0U) p_err(ps, "_Alignas cannot be applied to function");
            struct c17_sym_bind *sb = scope_find_sym(ps, nm, true);
            struct c17_var *fv = (sb != NULL && sb->var != NULL) ? sb->var : NULL;

            if (fv == NULL) {
                fv = new_var(ps, nm, ty);
                fv->is_global = true;
                fv->is_static = is_static;
                fv->is_func = true;
                fv->next = ps->tu->globals;
                ps->tu->globals = fv;
                sb = scope_add_sym(ps, nm);
                if (sb != NULL) sb->var = fv;
            } else {
                fv->type = ty;
            }
            if (tok_eq(ps->tok, "{")) {
                fv->is_defined = true;
                struct c17_func *fn = (struct c17_func *)calloc(1U, sizeof(*fn));
                if (fn == NULL) {
                    free(nm);
                    p_err(ps, "out of memory");
                    return;
                }
                fn->name = nm;
                fn->type = ty;
                fn->line = decl_line;
                fn->file_id = decl_file;
                fn->is_static = is_static;
                fn->is_variadic = ty->is_variadic;
                ps->cur_func = fn;
                enter_scope(ps);
                size_t pi = 0U;
                size_t va_slots = 0U;
                if (ty->base != NULL && (ty->base->kind == TY_STRUCT || ty->base->kind == TY_UNION)
                    && ty->base->size > 16U) {
                    va_slots = 1U; /* hidden sret pointer in a0 */
                }
                for (struct c17_param *pm = ty->params; pm != NULL; pm = pm->next) {
                    if (pi >= 32U) {
                        p_err(ps, "too many function parameters (max 32)");
                        break;
                    }
                    const char *pnm = pm->name != NULL ? pm->name : ".Lanon_param";
                    struct c17_var *pv = add_local_var(ps, pnm, pm->type);
                    fn->params[pi++] = pv;
                    if (pm->name != NULL) {
                        struct c17_sym_bind *psb = scope_add_sym(ps, pm->name);
                        if (psb != NULL) psb->var = pv;
                    }
                    if (pm->type != NULL && (pm->type->kind == TY_STRUCT || pm->type->kind == TY_UNION)) {
                        if (pm->type->size == 0U) {
                            /* 0 slots */
                        } else if (pm->type->size <= 8U || pm->type->size > 16U) {
                            ++va_slots;
                        } else {
                            if (pm->type->align >= 16U && va_slots >= 8U && (va_slots & 1U) != 0U) {
                                ++va_slots;
                            }
                            va_slots += 2U;
                        }
                    } else {
                        ++va_slots;
                    }
                }
                fn->param_count = pi;
                fn->va_start_slots = va_slots;
                fn->body = parse_compound_stmt(ps, false);
                leave_scope(ps);
                ps->cur_func = NULL;

                /* Variadic layout: [s0-64..s0-8] = a0..a7 contiguous with [s0+0..] stack args,
                 * [s0-72] = saved ra, [s0-80] = saved s0; locals start below -80 (or -16). */
                int off = fn->is_variadic ? 80 : 16;
                fn->va_area_off = -64;
                if (ty->base != NULL && (ty->base->kind == TY_STRUCT || ty->base->kind == TY_UNION)
                    && ty->base->size > 16U) {
                    off += 8;
                    off = (int)align_sz((size_t)off, 8U);
                    fn->sret_off = -off;
                }
                for (struct c17_var *lv = fn->locals; lv != NULL; lv = lv->next) {
                    size_t sz = lv->type->size > 0U ? lv->type->size : 8U;
                    size_t al = lv->type->align > 0U ? lv->type->align : 8U;
                    if (lv->explicit_align > al) al = lv->explicit_align;
                    if (al < 8U) al = 8U;
                    off += (int)sz;
                    off = (int)align_sz((size_t)off, al);
                    lv->stack_off = -off;
                }
                fn->stack_size = (int)align_sz((size_t)off, 16U);

                /* Append function in source order. */
                struct c17_func **tail = &ps->tu->funcs;
                while (*tail != NULL) tail = &(*tail)->next;
                *tail = fn;
                return;
            }
            free(nm);
            if (consume(ps, ";")) return;
            continue;
        }

        /* Global variable declaration/definition. */
        if (explicit_align != 0U) {
            size_t nat_al = ty->align > 0U ? ty->align : 1U;
            if (explicit_align < nat_al) {
                p_err(ps, "_Alignas cannot reduce alignment");
            }
        }
        struct c17_sym_bind *sb = scope_find_sym(ps, nm, true);
        struct c17_var *gv = (sb != NULL && sb->var != NULL) ? sb->var : NULL;

        if (gv == NULL) {
            gv = new_var(ps, nm, ty);
            gv->is_global = true;
            gv->is_static = is_static;
            gv->is_extern = is_extern;
            gv->is_defined = !is_extern;
            gv->explicit_align = explicit_align;
            gv->next = ps->tu->globals;
            ps->tu->globals = gv;
            sb = scope_add_sym(ps, nm);
            if (sb != NULL) sb->var = gv;
        } else {
            if (explicit_align > gv->explicit_align) {
                gv->explicit_align = explicit_align;
            }
            if (!is_extern) {
                gv->is_extern = false;
                gv->is_defined = true;
                if (gv->type->array_incomplete && !ty->array_incomplete) {
                    gv->type = ty;
                }
            }
        }
        free(nm);
        if (consume(ps, "=")) {
            gv->is_defined = true;
            gv->is_extern = false;
            gv->has_init = true;
            if (gv->type->size > 0U) ensure_ginit_cap(ps, gv, gv->type->size);
            parse_global_init_rec(ps, gv, 0U, gv->type);
        }
        if (consume(ps, ";")) return;
    }
}

struct c17_tu *c17_parse(const char *pp_text, char *err_buf, size_t err_cap)
{
    struct c17_tu *tu = (struct c17_tu *)calloc(1U, sizeof(*tu));
    if (tu == NULL) {
        return NULL;
    }
    struct c17_tok_slab *tok_slabs = NULL;
    struct c17_tok *toks = tokenize(tu, &tok_slabs, pp_text, err_buf, err_cap);
    if (toks == NULL) {
        c17_tu_free(tu);
        return NULL;
    }
    struct c17_parser *ps = (struct c17_parser *)calloc(1U, sizeof(*ps));

    if (ps == NULL) {
        c17_tu_free(tu);
        tok_slabs_free(tok_slabs);
        return NULL;
    }
    ps->tu = tu;
    ps->tok = toks;
    ps->tok_slabs = tok_slabs;
    ps->err_buf = err_buf;
    ps->err_cap = err_cap;

    ps->ty_void = new_type(ps, TY_VOID, 0U, 1U, false);
    ps->ty_bool = new_type(ps, TY_BOOL, 1U, 1U, true);
    ps->ty_char = new_type(ps, TY_CHAR, 1U, 1U, false);
    ps->ty_uchar = new_type(ps, TY_CHAR, 1U, 1U, true);
    ps->ty_short = new_type(ps, TY_SHORT, 2U, 2U, false);
    ps->ty_ushort = new_type(ps, TY_SHORT, 2U, 2U, true);
    ps->ty_int = new_type(ps, TY_INT, 4U, 4U, false);
    ps->ty_uint = new_type(ps, TY_INT, 4U, 4U, true);
    ps->ty_long = new_type(ps, TY_LONG, 8U, 8U, false);
    ps->ty_ulong = new_type(ps, TY_LONG, 8U, 8U, true);
    ps->ty_float = new_type(ps, TY_FLOAT, 4U, 4U, false);
    ps->ty_double = new_type(ps, TY_DOUBLE, 8U, 8U, false);

    enter_scope(ps);
    while (!ps->failed && ps->tok->kind != TK_EOF) {
        struct c17_tok *before = ps->tok;

        parse_top_level(ps);
        if (!ps->failed && ps->tok == before) {
            p_err(ps, "unexpected token at file scope");
            break;
        }
    }
    while (ps->scope != NULL) {
        leave_scope(ps);
    }

    tok_slabs_free(ps->tok_slabs);
    bool failed = ps->failed;
    free(ps);
    if (failed) {
        c17_tu_free(tu);
        return NULL;
    }
    return tu;
}

void c17_tu_free(struct c17_tu *tu)
{
    if (tu == NULL) return;
    for (struct c17_func *f = tu->funcs; f != NULL; ) {
        struct c17_func *nx = f->next;
        free(f->name);
        free(f);
        f = nx;
    }
    for (struct c17_rodata_item *r = tu->rodata; r != NULL; ) {
        struct c17_rodata_item *nx = r->next;
        free(r->label);
        free(r->bytes);
        free(r);
        r = nx;
    }
    for (struct c17_var *v = tu->var_arena; v != NULL; ) {
        struct c17_var *nx = v->all_next;
        free(v->name);
        free(v->init_data);
        for (struct c17_grel *g = v->init_relocs; g != NULL; ) {
            struct c17_grel *gn = g->next;
            free(g->sym_name);
            free(g);
            g = gn;
        }
        free(v);
        v = nx;
    }
    for (struct c17_node_slab *s = tu->node_slabs; s != NULL; ) {
        struct c17_node_slab *nx = s->next;
        for (size_t i = 0U; i < s->used; ++i) {
            if (s->nodes[i].kind == ND_GOTO || s->nodes[i].kind == ND_LABEL) {
                free(s->nodes[i].label_name);
            }
        }
        free(s);
        s = nx;
    }
    for (struct c17_type *t = tu->type_arena; t != NULL; ) {
        struct c17_type *nx = t->arena_next;
        free(t->tag);
        for (struct c17_member *m = t->members; m != NULL; ) {
            struct c17_member *mn = m->next;
            free(m->name);
            free(m);
            m = mn;
        }
        for (struct c17_param *p = t->params; p != NULL; ) {
            struct c17_param *pn = p->next;
            free(p->name);
            free(p);
            p = pn;
        }
        free(t);
        t = nx;
    }
    for (size_t i = 0U; i < tu->file_count; ++i) {
        free(tu->files[i]);
    }
    free(tu->files);
    free(tu);
}
