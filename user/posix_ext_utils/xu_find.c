#include "user/posix_ext_utils/xu_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum find_cmp {
    FIND_CMP_EQ = 0,
    FIND_CMP_LT,
    FIND_CMP_GT,
};

enum find_node_kind {
    FN_AND = 0,
    FN_OR,
    FN_NOT,
    FN_TRUE,
    FN_FALSE,
    FN_NAME,
    FN_PATH,
    FN_TYPE,
    FN_PERM,
    FN_SIZE,
    FN_LINKS,
    FN_USER,
    FN_GROUP,
    FN_NEWER,
    FN_MTIME,
    FN_ATIME,
    FN_CTIME,
    FN_PRUNE,
    FN_PRINT,
    FN_PRINT0,
    FN_EXEC,
    FN_OK,
};

enum find_perm_mode {
    FPERM_EXACT = 0,
    FPERM_ALL,
    FPERM_ANY,
};

struct find_exec_data {
    char **tmpl;
    size_t tmpl_count;
    bool batch_plus;
    char **batch;
    size_t batch_count;
    size_t batch_cap;
    size_t batch_bytes;
};

struct find_node {
    enum find_node_kind kind;
    struct find_node *left;
    struct find_node *right;
    const char *str;
    char type_ch;
    enum find_cmp cmp;
    int64_t num;
    bool bytes_unit;
    enum find_perm_mode perm_mode;
    mode_t perm_bits;
    uid_t uid;
    gid_t gid;
    time_t ref_mtime;
    struct find_exec_data exec;
};

struct find_anc {
    dev_t dev;
    ino_t ino;
};

struct find_ctx {
    bool follow_cmdline;
    bool follow_all;
    bool post_order;
    bool has_maxdepth;
    bool has_mindepth;
    int maxdepth;
    int mindepth;
    bool has_action;
    bool pruned;
    time_t now;
    int exit_code;
    struct find_anc *anc;
    size_t anc_len;
    size_t anc_cap;
    struct find_node **exec_nodes;
    size_t exec_node_count;
    size_t exec_node_cap;
};

struct find_parser {
    char **argv;
    int argc;
    int pos;
    struct find_ctx *ctx;
    bool error;
};

static struct find_node *find_alloc_node(enum find_node_kind kind)
{
    struct find_node *n = (struct find_node *)calloc(1, sizeof(*n));

    if (n != NULL) {
        n->kind = kind;
    }
    return n;
}

static void find_free_node(struct find_node *n)
{
    if (n == NULL) {
        return;
    }
    find_free_node(n->left);
    find_free_node(n->right);
    free(n->exec.tmpl);
    for (size_t i = 0; i < n->exec.batch_count; ++i) {
        free(n->exec.batch[i]);
    }
    free(n->exec.batch);
    free(n);
}

static bool find_parse_num_cmp(const char *s, enum find_cmp *cmp, int64_t *val)
{
    if (s == NULL || *s == '\0') {
        return false;
    }
    if (*s == '+') {
        *cmp = FIND_CMP_GT;
        ++s;
    } else if (*s == '-') {
        *cmp = FIND_CMP_LT;
        ++s;
    } else {
        *cmp = FIND_CMP_EQ;
    }
    return xu_parse_i64(s, val) && *val >= 0;
}

static bool find_match_cmp(int64_t actual, enum find_cmp cmp, int64_t target)
{
    if (cmp == FIND_CMP_GT) return actual > target;
    if (cmp == FIND_CMP_LT) return actual < target;
    return actual == target;
}

static bool find_parse_perm_sym(const char *spec, mode_t *out)
{
    mode_t mode = 0;
    const char *p = spec;

    if (spec == NULL || *spec == '\0') {
        return false;
    }
    if (isdigit((unsigned char)spec[0])) {
        uint64_t v = 0;

        if (!xu_parse_u64_base(spec, 8, &v) || v > 07777U) {
            return false;
        }
        *out = (mode_t)v;
        return true;
    }
    while (*p != '\0') {
        mode_t who = 0;

        while (*p == 'u' || *p == 'g' || *p == 'o' || *p == 'a') {
            if (*p == 'u') who |= 04700U;
            else if (*p == 'g') who |= 02070U;
            else if (*p == 'o') who |= 01007U;
            else who |= 07777U;
            ++p;
        }
        if (who == 0) {
            who = 07777U;
        }
        if (*p != '+' && *p != '-' && *p != '=') {
            return false;
        }
        while (*p == '+' || *p == '-' || *p == '=') {
            char op = *p++;
            mode_t bits = 0;

            while (*p == 'r' || *p == 'w' || *p == 'x' || *p == 'X' || *p == 's' || *p == 't') {
                if (*p == 'r') bits |= 00444U;
                else if (*p == 'w') bits |= 00222U;
                else if (*p == 'x' || *p == 'X') bits |= 00111U;
                else if (*p == 's') bits |= 06000U;
                else if (*p == 't') bits |= 01000U;
                ++p;
            }
            bits &= who;
            if (op == '+') mode |= bits;
            else if (op == '-') mode &= ~bits;
            else mode = (mode & ~who) | bits;
        }
        if (*p == ',') {
            ++p;
        } else if (*p != '\0') {
            return false;
        }
    }
    *out = mode;
    return true;
}

static struct find_node *find_parse_or(struct find_parser *fp);

static bool find_register_exec(struct find_ctx *ctx, struct find_node *n)
{
    if (ctx->exec_node_count == ctx->exec_node_cap) {
        size_t ncap = ctx->exec_node_cap == 0 ? 4U : ctx->exec_node_cap * 2U;
        struct find_node **arr = (struct find_node **)realloc(
            ctx->exec_nodes, ncap * sizeof(*arr)
        );

        if (arr == NULL) {
            return false;
        }
        ctx->exec_nodes = arr;
        ctx->exec_node_cap = ncap;
    }
    ctx->exec_nodes[ctx->exec_node_count++] = n;
    return true;
}

static struct find_node *find_parse_primary(struct find_parser *fp)
{
    const char *tok;
    struct find_node *n;

    if (fp->pos >= fp->argc) {
        fp->error = true;
        return NULL;
    }
    tok = fp->argv[fp->pos++];
    if (strcmp(tok, "(") == 0) {
        n = find_parse_or(fp);
        if (n == NULL || fp->pos >= fp->argc || strcmp(fp->argv[fp->pos], ")") != 0) {
            (void)fprintf(stderr, "find: missing ')'\n");
            find_free_node(n);
            fp->error = true;
            return NULL;
        }
        ++fp->pos;
        return n;
    }
    if (strcmp(tok, "!") == 0 || strcmp(tok, "-not") == 0) {
        struct find_node *sub = find_parse_primary(fp);

        if (sub == NULL) {
            fp->error = true;
            return NULL;
        }
        n = find_alloc_node(FN_NOT);
        if (n == NULL) {
            find_free_node(sub);
            fp->error = true;
            return NULL;
        }
        n->left = sub;
        return n;
    }
    if (strcmp(tok, "-true") == 0) {
        return find_alloc_node(FN_TRUE);
    }
    if (strcmp(tok, "-false") == 0) {
        return find_alloc_node(FN_FALSE);
    }
    if (strcmp(tok, "-depth") == 0) {
        fp->ctx->post_order = true;
        return find_alloc_node(FN_TRUE);
    }
    if (strcmp(tok, "-prune") == 0) {
        return find_alloc_node(FN_PRUNE);
    }
    if (strcmp(tok, "-print") == 0) {
        fp->ctx->has_action = true;
        return find_alloc_node(FN_PRINT);
    }
    if (strcmp(tok, "-print0") == 0) {
        fp->ctx->has_action = true;
        return find_alloc_node(FN_PRINT0);
    }
    if (strcmp(tok, "-maxdepth") == 0 || strcmp(tok, "-mindepth") == 0) {
        int64_t v = 0;

        if (fp->pos >= fp->argc || !xu_parse_i64(fp->argv[fp->pos], &v) || v < 0 || v > INT_MAX) {
            (void)fprintf(stderr, "find: invalid argument to %s\n", tok);
            fp->error = true;
            return NULL;
        }
        ++fp->pos;
        if (tok[2] == 'a') {
            fp->ctx->has_maxdepth = true;
            fp->ctx->maxdepth = (int)v;
        } else {
            fp->ctx->has_mindepth = true;
            fp->ctx->mindepth = (int)v;
        }
        return find_alloc_node(FN_TRUE);
    }
    if (strcmp(tok, "-name") == 0 || strcmp(tok, "-path") == 0) {
        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to %s\n", tok);
            fp->error = true;
            return NULL;
        }
        n = find_alloc_node(tok[1] == 'n' ? FN_NAME : FN_PATH);
        if (n == NULL) {
            fp->error = true;
            return NULL;
        }
        n->str = fp->argv[fp->pos++];
        return n;
    }
    if (strcmp(tok, "-type") == 0) {
        const char *arg;

        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to -type\n");
            fp->error = true;
            return NULL;
        }
        arg = fp->argv[fp->pos++];
        if (strlen(arg) != 1U || strchr("fdlbcps", arg[0]) == NULL) {
            (void)fprintf(stderr, "find: unknown type '%s'\n", arg);
            fp->error = true;
            return NULL;
        }
        n = find_alloc_node(FN_TYPE);
        if (n == NULL) {
            fp->error = true;
            return NULL;
        }
        n->type_ch = arg[0];
        return n;
    }
    if (strcmp(tok, "-perm") == 0) {
        const char *arg;
        enum find_perm_mode pm = FPERM_EXACT;
        mode_t bits = 0;

        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to -perm\n");
            fp->error = true;
            return NULL;
        }
        arg = fp->argv[fp->pos++];
        if (arg[0] == '-') {
            pm = FPERM_ALL;
            ++arg;
        } else if (arg[0] == '/') {
            pm = FPERM_ANY;
            ++arg;
        }
        if (!find_parse_perm_sym(arg, &bits)) {
            (void)fprintf(stderr, "find: invalid mode '%s'\n", arg);
            fp->error = true;
            return NULL;
        }
        n = find_alloc_node(FN_PERM);
        if (n == NULL) {
            fp->error = true;
            return NULL;
        }
        n->perm_mode = pm;
        n->perm_bits = bits;
        return n;
    }
    if (strcmp(tok, "-size") == 0) {
        const char *arg;
        char buf[64];
        size_t alen;
        bool bytes = false;

        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to -size\n");
            fp->error = true;
            return NULL;
        }
        arg = fp->argv[fp->pos++];
        alen = strlen(arg);
        if (alen == 0 || alen >= sizeof(buf)) {
            (void)fprintf(stderr, "find: invalid -size '%s'\n", arg);
            fp->error = true;
            return NULL;
        }
        memcpy(buf, arg, alen + 1U);
        if (buf[alen - 1U] == 'c') {
            bytes = true;
            buf[alen - 1U] = '\0';
        }
        n = find_alloc_node(FN_SIZE);
        if (n == NULL || !find_parse_num_cmp(buf, &n->cmp, &n->num)) {
            find_free_node(n);
            (void)fprintf(stderr, "find: invalid -size '%s'\n", arg);
            fp->error = true;
            return NULL;
        }
        n->bytes_unit = bytes;
        return n;
    }
    if (strcmp(tok, "-links") == 0) {
        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to -links\n");
            fp->error = true;
            return NULL;
        }
        n = find_alloc_node(FN_LINKS);
        if (n == NULL || !find_parse_num_cmp(fp->argv[fp->pos++], &n->cmp, &n->num)) {
            find_free_node(n);
            fp->error = true;
            return NULL;
        }
        return n;
    }
    if (strcmp(tok, "-mtime") == 0 || strcmp(tok, "-atime") == 0 || strcmp(tok, "-ctime") == 0) {
        enum find_node_kind k = tok[1] == 'm' ? FN_MTIME : (tok[1] == 'a' ? FN_ATIME : FN_CTIME);

        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to %s\n", tok);
            fp->error = true;
            return NULL;
        }
        n = find_alloc_node(k);
        if (n == NULL || !find_parse_num_cmp(fp->argv[fp->pos++], &n->cmp, &n->num)) {
            find_free_node(n);
            fp->error = true;
            return NULL;
        }
        return n;
    }
    if (strcmp(tok, "-user") == 0) {
        const char *arg;
        struct passwd *pw;
        int64_t v = 0;

        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to -user\n");
            fp->error = true;
            return NULL;
        }
        arg = fp->argv[fp->pos++];
        n = find_alloc_node(FN_USER);
        if (n == NULL) {
            fp->error = true;
            return NULL;
        }
        pw = getpwnam(arg);
        if (pw != NULL) {
            n->uid = pw->pw_uid;
        } else if (xu_parse_i64(arg, &v) && v >= 0) {
            n->uid = (uid_t)v;
        } else {
            find_free_node(n);
            (void)fprintf(stderr, "find: unknown user '%s'\n", arg);
            fp->error = true;
            return NULL;
        }
        return n;
    }
    if (strcmp(tok, "-group") == 0) {
        const char *arg;
        struct group *gr;
        int64_t v = 0;

        if (fp->pos >= fp->argc) {
            (void)fprintf(stderr, "find: missing argument to -group\n");
            fp->error = true;
            return NULL;
        }
        arg = fp->argv[fp->pos++];
        n = find_alloc_node(FN_GROUP);
        if (n == NULL) {
            fp->error = true;
            return NULL;
        }
        gr = getgrnam(arg);
        if (gr != NULL) {
            n->gid = gr->gr_gid;
        } else if (xu_parse_i64(arg, &v) && v >= 0) {
            n->gid = (gid_t)v;
        } else {
            find_free_node(n);
            (void)fprintf(stderr, "find: unknown group '%s'\n", arg);
            fp->error = true;
            return NULL;
        }
        return n;
    }
    if (strcmp(tok, "-newer") == 0) {
        struct stat st;

        if (fp->pos >= fp->argc || stat(fp->argv[fp->pos], &st) != 0) {
            (void)fprintf(stderr, "find: invalid -newer operand\n");
            fp->error = true;
            return NULL;
        }
        ++fp->pos;
        n = find_alloc_node(FN_NEWER);
        if (n == NULL) {
            fp->error = true;
            return NULL;
        }
        n->ref_mtime = st.st_mtime;
        return n;
    }
    if (strcmp(tok, "-exec") == 0 || strcmp(tok, "-ok") == 0) {
        bool is_ok = (tok[1] == 'o');
        int start = fp->pos;
        int end = start;
        bool plus = false;
        size_t count;

        while (end < fp->argc) {
            if (strcmp(fp->argv[end], ";") == 0) {
                break;
            }
            if (!is_ok && strcmp(fp->argv[end], "+") == 0 && end > start && strcmp(fp->argv[end - 1], "{}") == 0) {
                plus = true;
                break;
            }
            ++end;
        }
        if (end >= fp->argc || end == start) {
            (void)fprintf(stderr, "find: missing terminator for %s\n", tok);
            fp->error = true;
            return NULL;
        }
        fp->ctx->has_action = true;
        n = find_alloc_node(is_ok ? FN_OK : FN_EXEC);
        if (n == NULL) {
            fp->error = true;
            return NULL;
        }
        count = (size_t)(end - start - (plus ? 1 : 0));
        if (count == 0) {
            find_free_node(n);
            fp->error = true;
            return NULL;
        }
        n->exec.tmpl = (char **)malloc(count * sizeof(char *));
        if (n->exec.tmpl == NULL) {
            find_free_node(n);
            fp->error = true;
            return NULL;
        }
        for (size_t i = 0; i < count; ++i) {
            n->exec.tmpl[i] = fp->argv[start + (int)i];
        }
        n->exec.tmpl_count = count;
        n->exec.batch_plus = plus;
        if (plus && !find_register_exec(fp->ctx, n)) {
            find_free_node(n);
            fp->error = true;
            return NULL;
        }
        fp->pos = end + 1;
        return n;
    }
    (void)fprintf(stderr, "find: unknown primary '%s'\n", tok);
    fp->error = true;
    return NULL;
}

static bool find_starts_primary(const char *tok)
{
    if (tok == NULL) return false;
    if (strcmp(tok, ")") == 0 || strcmp(tok, "-o") == 0 || strcmp(tok, "-or") == 0) {
        return false;
    }
    if (strcmp(tok, "-a") == 0 || strcmp(tok, "-and") == 0) {
        return false;
    }
    return true;
}

static struct find_node *find_parse_and(struct find_parser *fp)
{
    struct find_node *left = find_parse_primary(fp);

    while (left != NULL && fp->pos < fp->argc) {
        struct find_node *right;
        struct find_node *comb;

        if (strcmp(fp->argv[fp->pos], "-a") == 0 || strcmp(fp->argv[fp->pos], "-and") == 0) {
            ++fp->pos;
        } else if (!find_starts_primary(fp->argv[fp->pos])) {
            break;
        }
        right = find_parse_primary(fp);
        if (right == NULL) {
            find_free_node(left);
            return NULL;
        }
        comb = find_alloc_node(FN_AND);
        if (comb == NULL) {
            find_free_node(left);
            find_free_node(right);
            fp->error = true;
            return NULL;
        }
        comb->left = left;
        comb->right = right;
        left = comb;
    }
    return left;
}

static struct find_node *find_parse_or(struct find_parser *fp)
{
    struct find_node *left = find_parse_and(fp);

    while (left != NULL && fp->pos < fp->argc) {
        struct find_node *right;
        struct find_node *comb;

        if (strcmp(fp->argv[fp->pos], "-o") != 0 && strcmp(fp->argv[fp->pos], "-or") != 0) {
            break;
        }
        ++fp->pos;
        right = find_parse_and(fp);
        if (right == NULL) {
            find_free_node(left);
            return NULL;
        }
        comb = find_alloc_node(FN_OR);
        if (comb == NULL) {
            find_free_node(left);
            find_free_node(right);
            fp->error = true;
            return NULL;
        }
        comb->left = left;
        comb->right = right;
        left = comb;
    }
    return left;
}

static char *find_subst_braces(const char *tmpl, const char *path)
{
    struct xu_buf b;
    const char *p = tmpl;

    xu_buf_init(&b);
    while (*p != '\0') {
        if (p[0] == '{' && p[1] == '}') {
            if (!xu_buf_append_str(&b, path)) {
                xu_buf_free(&b);
                return NULL;
            }
            p += 2;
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

static void find_run_batch_slice(
    struct find_ctx *ctx,
    struct find_node *n,
    char **items,
    size_t count
)
{
    char **argv;
    size_t total;
    int st = 0;
    int eerr = 0;

    if (count == 0) {
        return;
    }
    total = n->exec.tmpl_count + count;
    argv = (char **)malloc((total + 1U) * sizeof(char *));
    if (argv == NULL) {
        ctx->exit_code = 1;
        return;
    }
    for (size_t i = 0; i < n->exec.tmpl_count; ++i) {
        argv[i] = n->exec.tmpl[i];
    }
    for (size_t i = 0; i < count; ++i) {
        argv[n->exec.tmpl_count + i] = items[i];
    }
    argv[total] = NULL;
    if (xu_spawn_and_wait(argv, &st, &eerr) != 0) {
        free(argv);
        ctx->exit_code = 1;
        return;
    }
    free(argv);
    if (eerr == E2BIG && count > 1U) {
        size_t mid = count / 2U;

        find_run_batch_slice(ctx, n, items, mid);
        find_run_batch_slice(ctx, n, items + mid, count - mid);
        return;
    }
    if (eerr != 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        ctx->exit_code = 1;
    }
}

static void find_flush_batch(struct find_ctx *ctx, struct find_node *n)
{
    if (n->exec.batch_count == 0) {
        return;
    }
    find_run_batch_slice(ctx, n, n->exec.batch, n->exec.batch_count);
    for (size_t i = 0; i < n->exec.batch_count; ++i) {
        free(n->exec.batch[i]);
    }
    n->exec.batch_count = 0;
    n->exec.batch_bytes = 0;
}

static bool find_run_exec(struct find_ctx *ctx, struct find_node *n, const char *path, bool prompt)
{
    if (n->exec.batch_plus) {
        size_t plen = strlen(path) + 1U;
        char *dup;

        if (n->exec.batch_count >= 64U || (n->exec.batch_count > 0 && n->exec.batch_bytes + plen > 16384U)) {
            find_flush_batch(ctx, n);
        }
        if (n->exec.batch_count == n->exec.batch_cap) {
            size_t ncap = n->exec.batch_cap == 0 ? 16U : n->exec.batch_cap * 2U;
            char **nb = (char **)realloc(n->exec.batch, ncap * sizeof(*nb));

            if (nb == NULL) {
                ctx->exit_code = 1;
                return true;
            }
            n->exec.batch = nb;
            n->exec.batch_cap = ncap;
        }
        dup = strdup(path);
        if (dup == NULL) {
            ctx->exit_code = 1;
            return true;
        }
        n->exec.batch[n->exec.batch_count++] = dup;
        n->exec.batch_bytes += plen;
        return true;
    }
    if (prompt) {
        char resp[64];

        (void)fprintf(stderr, "< %s ... %s > ? ", n->exec.tmpl[0], path);
        (void)fflush(stderr);
        if (fgets(resp, sizeof(resp), stdin) == NULL || (resp[0] != 'y' && resp[0] != 'Y')) {
            return false;
        }
    }
    {
        char **argv = (char **)calloc(n->exec.tmpl_count + 1U, sizeof(char *));
        int st = 0;
        int eerr = 0;
        bool ok = false;

        if (argv == NULL) {
            ctx->exit_code = 1;
            return false;
        }
        for (size_t i = 0; i < n->exec.tmpl_count; ++i) {
            argv[i] = find_subst_braces(n->exec.tmpl[i], path);
            if (argv[i] == NULL) {
                for (size_t k = 0; k < i; ++k) free(argv[k]);
                free(argv);
                ctx->exit_code = 1;
                return false;
            }
        }
        if (xu_spawn_and_wait(argv, &st, &eerr) == 0 && eerr == 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
            ok = true;
        }
        for (size_t i = 0; i < n->exec.tmpl_count; ++i) {
            free(argv[i]);
        }
        free(argv);
        return ok;
    }
}

static bool find_eval(struct find_ctx *ctx, struct find_node *n, const char *path, const struct stat *st)
{
    if (n == NULL) {
        return true;
    }
    switch (n->kind) {
    case FN_TRUE:
        return true;
    case FN_FALSE:
        return false;
    case FN_NOT:
        return !find_eval(ctx, n->left, path, st);
    case FN_AND:
        return find_eval(ctx, n->left, path, st) && find_eval(ctx, n->right, path, st);
    case FN_OR:
        return find_eval(ctx, n->left, path, st) || find_eval(ctx, n->right, path, st);
    case FN_NAME: {
        size_t plen = strlen(path);
        const char *base;
        char *trimmed = NULL;
        bool matched;

        while (plen > 1U && path[plen - 1U] == '/') {
            --plen;
        }
        if (plen == 1U && path[0] == '/') {
            base = "/";
        } else {
            const char *p = path + plen;

            while (p > path && p[-1] != '/') {
                --p;
            }
            trimmed = strndup(p, (size_t)((path + plen) - p));
            base = trimmed != NULL ? trimmed : "";
        }
        matched = (fnmatch(n->str, base, 0) == 0);
        free(trimmed);
        return matched;
    }
    case FN_PATH:
        return fnmatch(n->str, path, 0) == 0;
    case FN_TYPE:
        if (n->type_ch == 'f') return S_ISREG(st->st_mode);
        if (n->type_ch == 'd') return S_ISDIR(st->st_mode);
        if (n->type_ch == 'l') return S_ISLNK(st->st_mode);
        if (n->type_ch == 'p') return S_ISFIFO(st->st_mode);
        if (n->type_ch == 'c') return S_ISCHR(st->st_mode);
        if (n->type_ch == 's') return S_ISSOCK(st->st_mode);
        return false;
    case FN_PERM: {
        mode_t m = st->st_mode & 07777U;

        if (n->perm_mode == FPERM_EXACT) return m == n->perm_bits;
        if (n->perm_mode == FPERM_ALL) return (m & n->perm_bits) == n->perm_bits;
        return n->perm_bits == 0 ? true : ((m & n->perm_bits) != 0);
    }
    case FN_SIZE: {
        int64_t sz = (int64_t)st->st_size;
        int64_t val = n->bytes_unit ? sz : (sz == 0 ? 0 : ((sz + 511) / 512));

        return find_match_cmp(val, n->cmp, n->num);
    }
    case FN_LINKS:
        return find_match_cmp((int64_t)st->st_nlink, n->cmp, n->num);
    case FN_USER:
        return st->st_uid == n->uid;
    case FN_GROUP:
        return st->st_gid == n->gid;
    case FN_NEWER:
        return st->st_mtime > n->ref_mtime;
    case FN_MTIME:
    case FN_ATIME:
    case FN_CTIME: {
        time_t ts = n->kind == FN_MTIME ? st->st_mtime : (n->kind == FN_ATIME ? st->st_atime : st->st_ctime);
        int64_t diff = (int64_t)(ctx->now - ts);
        int64_t days = diff >= 0 ? (diff / 86400) : -((-diff + 86399) / 86400);

        return find_match_cmp(days, n->cmp, n->num);
    }
    case FN_PRUNE:
        if (!ctx->post_order) {
            ctx->pruned = true;
        }
        return true;
    case FN_PRINT:
        (void)printf("%s\n", path);
        return true;
    case FN_PRINT0:
        (void)fwrite(path, 1, strlen(path) + 1U, stdout);
        return true;
    case FN_EXEC:
        return find_run_exec(ctx, n, path, false);
    case FN_OK:
        return find_run_exec(ctx, n, path, true);
    default:
        return false;
    }
}

static int find_cmp_strptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;

    return strcmp(sa, sb);
}

static bool find_anc_contains(const struct find_ctx *ctx, dev_t dev, ino_t ino)
{
    for (size_t i = 0; i < ctx->anc_len; ++i) {
        if (ctx->anc[i].dev == dev && ctx->anc[i].ino == ino) {
            return true;
        }
    }
    return false;
}

static bool find_anc_push(struct find_ctx *ctx, dev_t dev, ino_t ino)
{
    if (ctx->anc_len == ctx->anc_cap) {
        size_t ncap = ctx->anc_cap == 0 ? 16U : ctx->anc_cap * 2U;
        struct find_anc *na = (struct find_anc *)realloc(ctx->anc, ncap * sizeof(*na));

        if (na == NULL) {
            return false;
        }
        ctx->anc = na;
        ctx->anc_cap = ncap;
    }
    ctx->anc[ctx->anc_len].dev = dev;
    ctx->anc[ctx->anc_len].ino = ino;
    ++ctx->anc_len;
    return true;
}

static void find_walk(struct find_ctx *ctx, struct find_node *expr, const char *path, int depth)
{
    struct stat st;
    int sres;
    bool follow = ctx->follow_all || (ctx->follow_cmdline && depth == 0);
    bool should_descend;

    if (depth > 128) {
        (void)fprintf(stderr, "find: %s: directory depth limit exceeded\n", path);
        ctx->exit_code = 1;
        return;
    }
    sres = follow ? stat(path, &st) : lstat(path, &st);
    if (sres != 0 && follow && errno == ENOENT) {
        sres = lstat(path, &st);
    }
    if (sres != 0) {
        (void)fprintf(stderr, "find: %s: %s\n", path, strerror(errno));
        ctx->exit_code = 1;
        return;
    }
    ctx->pruned = false;
    if (!ctx->post_order) {
        if (!ctx->has_mindepth || depth >= ctx->mindepth) {
            (void)find_eval(ctx, expr, path, &st);
        }
    }
    should_descend = S_ISDIR(st.st_mode)
        && !ctx->pruned
        && (!ctx->has_maxdepth || depth < ctx->maxdepth);
    if (should_descend) {
        if (ctx->follow_all && find_anc_contains(ctx, st.st_dev, st.st_ino)) {
            (void)fprintf(stderr, "find: %s: filesystem loop detected\n", path);
            ctx->exit_code = 1;
        } else {
            DIR *dp = opendir(path);

            if (dp == NULL) {
                (void)fprintf(stderr, "find: %s: %s\n", path, strerror(errno));
                ctx->exit_code = 1;
            } else {
                char **names = NULL;
                size_t ncount = 0;
                size_t ncap = 0;
                struct dirent *de;

                bool pushed_anc = false;

                if (ctx->follow_all) {
                    pushed_anc = find_anc_push(ctx, st.st_dev, st.st_ino);
                }
                while ((de = readdir(dp)) != NULL) {
                    char *dup;

                    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                        continue;
                    }
                    if (ncount == ncap) {
                        size_t next_cap = ncap == 0 ? 16U : ncap * 2U;
                        char **nn = (char **)realloc(names, next_cap * sizeof(*nn));

                        if (nn == NULL) {
                            ctx->exit_code = 1;
                            break;
                        }
                        names = nn;
                        ncap = next_cap;
                    }
                    dup = strdup(de->d_name);
                    if (dup == NULL) {
                        ctx->exit_code = 1;
                        break;
                    }
                    names[ncount++] = dup;
                }
                (void)closedir(dp);
                if (ncount > 1U) {
                    qsort(names, ncount, sizeof(*names), find_cmp_strptr);
                }
                for (size_t i = 0; i < ncount; ++i) {
                    char *child = xu_join_path(path, names[i]);

                    free(names[i]);
                    if (child != NULL) {
                        find_walk(ctx, expr, child, depth + 1);
                        free(child);
                    } else {
                        ctx->exit_code = 1;
                    }
                }
                free(names);
                if (pushed_anc && ctx->anc_len > 0) {
                    --ctx->anc_len;
                }
            }
        }
    }
    if (ctx->post_order) {
        if (!ctx->has_mindepth || depth >= ctx->mindepth) {
            (void)find_eval(ctx, expr, path, &st);
        }
    }
}

int xu_cmd_find(int argc, char **argv)
{
    struct find_ctx ctx;
    struct find_parser fp;
    struct find_node *expr = NULL;
    const char *default_paths[1] = {"."};
    const char **paths = NULL;
    size_t path_count = 0;
    int i = 1;

    memset(&ctx, 0, sizeof(ctx));
    ctx.now = time(NULL);

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "-H") == 0) {
            ctx.follow_cmdline = true;
            ctx.follow_all = false;
            ++i;
        } else if (strcmp(argv[i], "-L") == 0) {
            ctx.follow_all = true;
            ctx.follow_cmdline = false;
            ++i;
        } else if (strcmp(argv[i], "-P") == 0) {
            ctx.follow_all = false;
            ctx.follow_cmdline = false;
            ++i;
        } else {
            break;
        }
    }
    {
        int pstart = i;

        while (i < argc && argv[i][0] != '-' && strcmp(argv[i], "(") != 0 && strcmp(argv[i], "!") != 0) {
            ++i;
        }
        path_count = (size_t)(i - pstart);
        if (path_count == 0) {
            paths = default_paths;
            path_count = 1U;
        } else {
            paths = (const char **)&argv[pstart];
        }
    }

    fp.argv = argv;
    fp.argc = argc;
    fp.pos = i;
    fp.ctx = &ctx;
    fp.error = false;
    if (fp.pos < argc) {
        expr = find_parse_or(&fp);
        if (fp.error || expr == NULL || fp.pos != argc) {
            if (!fp.error) {
                (void)fprintf(stderr, "find: unexpected token '%s'\n", fp.pos < argc ? argv[fp.pos] : "");
            }
            find_free_node(expr);
            free(ctx.exec_nodes);
            return 1;
        }
    }
    if (!ctx.has_action) {
        struct find_node *pr = find_alloc_node(FN_PRINT);

        if (pr == NULL) {
            find_free_node(expr);
            free(ctx.exec_nodes);
            return 1;
        }
        if (expr == NULL) {
            expr = pr;
        } else {
            struct find_node *andn = find_alloc_node(FN_AND);

            if (andn == NULL) {
                find_free_node(expr);
                find_free_node(pr);
                free(ctx.exec_nodes);
                return 1;
            }
            andn->left = expr;
            andn->right = pr;
            expr = andn;
        }
    }

    for (size_t p = 0; p < path_count; ++p) {
        find_walk(&ctx, expr, paths[p], 0);
    }
    for (size_t e = 0; e < ctx.exec_node_count; ++e) {
        find_flush_batch(&ctx, ctx.exec_nodes[e]);
    }
    (void)fflush(stdout);
    find_free_node(expr);
    free(ctx.anc);
    free(ctx.exec_nodes);
    return ctx.exit_code;
}
