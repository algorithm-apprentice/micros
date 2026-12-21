#include "lib/posix/posix_sysdb_core.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef MICROS_HOST_TEST
#include <regex.h>
#endif

enum {
    PRG_MAX_INST = 512,
    PRG_MAX_CLASS = 32,
    PRG_MAX_GROUPS = 16,
    PRG_MAX_SLOTS = PRG_MAX_GROUPS * 2,
    PRG_MAX_DEPTH = 16,
    PRG_RE_DUP_MAX = 255,
};

enum prg_op {
    PRG_CHAR = 1,
    PRG_ANY,
    PRG_CLASS,
    PRG_BOL,
    PRG_EOL,
    PRG_SPLIT,
    PRG_JMP,
    PRG_SAVE,
    PRG_MATCH,
};

struct prg_inst {
    uint8_t op;
    uint8_t arg;
    uint16_t x;
    uint16_t y;
};

struct prg_prog {
    struct prg_inst *inst;
    uint16_t ninst;
    uint8_t (*classes)[32];
    uint16_t nclass;
    uint16_t ngroups;
    int cflags;
};

struct prg_frame {
    uint16_t expr_start;
    uint16_t pending_jmp;
    uint16_t group_atom_start;
    uint16_t gid;
    bool is_group;
    bool at_branch_start;
    bool after_caret;
};

struct prg_comp {
    const char *pat;
    const char *p;
    bool ere;
    bool icase;
    bool newline;
    int err;
    uint16_t ninst;
    uint16_t nclass;
    uint16_t ngroups;
    uint16_t sp;
    struct prg_frame frames[PRG_MAX_DEPTH + 1];
    struct prg_inst inst[PRG_MAX_INST];
    uint8_t classes[PRG_MAX_CLASS][32];
};

static bool prg_emit(struct prg_comp *c, uint8_t op, uint8_t arg, uint16_t x, uint16_t y)
{
    if (c->ninst >= PRG_MAX_INST) {
        c->err = PLIBC_REG_ESPACE;
        return false;
    }
    c->inst[c->ninst].op = op;
    c->inst[c->ninst].arg = arg;
    c->inst[c->ninst].x = x;
    c->inst[c->ninst].y = y;
    ++c->ninst;
    return true;
}

static bool prg_shift_range_right(struct prg_comp *c, uint16_t start, uint16_t end)
{
    if (c->ninst >= PRG_MAX_INST) {
        c->err = PLIBC_REG_ESPACE;
        return false;
    }
    for (uint16_t i = end; i > start; --i) {
        struct prg_inst ins = c->inst[i - 1U];

        if (ins.op == PRG_JMP) {
            ins.x = (uint16_t)(ins.x + 1U);
        } else if (ins.op == PRG_SPLIT) {
            ins.x = (uint16_t)(ins.x + 1U);
            ins.y = (uint16_t)(ins.y + 1U);
        }
        c->inst[i] = ins;
    }
    ++c->ninst;
    return true;
}

static bool prg_clone_range(struct prg_comp *c, uint16_t start, uint16_t end)
{
    uint16_t len = (uint16_t)(end - start);
    uint16_t dst = c->ninst;
    int delta = (int)dst - (int)start;

    if ((size_t)c->ninst + len > PRG_MAX_INST) {
        c->err = PLIBC_REG_ESPACE;
        return false;
    }
    for (uint16_t i = 0; i < len; ++i) {
        struct prg_inst ins = c->inst[start + i];

        if (ins.op == PRG_JMP) {
            ins.x = (uint16_t)((int)ins.x + delta);
        } else if (ins.op == PRG_SPLIT) {
            ins.x = (uint16_t)((int)ins.x + delta);
            ins.y = (uint16_t)((int)ins.y + delta);
        }
        c->inst[dst + i] = ins;
    }
    c->ninst = (uint16_t)(dst + len);
    return true;
}

static void prg_bm_set(uint8_t bm[32], unsigned char ch, bool icase)
{
    bm[ch >> 3] |= (uint8_t)(1U << (ch & 7U));
    if (icase) {
        unsigned char lo = (unsigned char)tolower(ch);
        unsigned char hi = (unsigned char)toupper(ch);

        bm[lo >> 3] |= (uint8_t)(1U << (lo & 7U));
        bm[hi >> 3] |= (uint8_t)(1U << (hi & 7U));
    }
}

static bool prg_add_posix_class(uint8_t bm[32], const char *name, size_t len, bool icase)
{
    int kind = -1;

    if (len == 5 && memcmp(name, "alnum", 5) == 0) kind = 0;
    else if (len == 5 && memcmp(name, "alpha", 5) == 0) kind = 1;
    else if (len == 5 && memcmp(name, "blank", 5) == 0) kind = 2;
    else if (len == 5 && memcmp(name, "cntrl", 5) == 0) kind = 3;
    else if (len == 5 && memcmp(name, "digit", 5) == 0) kind = 4;
    else if (len == 5 && memcmp(name, "graph", 5) == 0) kind = 5;
    else if (len == 5 && memcmp(name, "lower", 5) == 0) kind = 6;
    else if (len == 5 && memcmp(name, "print", 5) == 0) kind = 7;
    else if (len == 5 && memcmp(name, "punct", 5) == 0) kind = 8;
    else if (len == 5 && memcmp(name, "space", 5) == 0) kind = 9;
    else if (len == 5 && memcmp(name, "upper", 5) == 0) kind = 10;
    else if (len == 6 && memcmp(name, "xdigit", 6) == 0) kind = 11;
    else return false;

    for (unsigned int ch = 1; ch < 256; ++ch) {
        bool match = false;

        switch (kind) {
        case 0: match = isalnum((int)ch) != 0; break;
        case 1: match = isalpha((int)ch) != 0; break;
        case 2: match = ch == ' ' || ch == '\t'; break;
        case 3: match = iscntrl((int)ch) != 0; break;
        case 4: match = isdigit((int)ch) != 0; break;
        case 5: match = isgraph((int)ch) != 0; break;
        case 6: match = islower((int)ch) != 0; break;
        case 7: match = isprint((int)ch) != 0; break;
        case 8: match = ispunct((int)ch) != 0; break;
        case 9: match = isspace((int)ch) != 0; break;
        case 10: match = isupper((int)ch) != 0; break;
        case 11: match = isxdigit((int)ch) != 0; break;
        default: break;
        }
        if (match) {
            prg_bm_set(bm, (unsigned char)ch, icase);
        }
    }
    return true;
}

static bool prg_parse_class(struct prg_comp *c)
{
    uint8_t *bm;
    uint16_t cls_id;
    bool negate = false;
    bool first = true;

    if (c->nclass >= PRG_MAX_CLASS) {
        c->err = PLIBC_REG_ESPACE;
        return false;
    }
    cls_id = c->nclass++;
    bm = c->classes[cls_id];
    memset(bm, 0, 32);

    ++c->p; /* skip '[' */
    if (*c->p == '^') {
        negate = true;
        ++c->p;
    }
    while (*c->p != '\0' && (first || *c->p != ']')) {
        first = false;
        if (c->p[0] == '[' && c->p[1] == ':') {
            const char *start = c->p + 2;
            const char *end = start;

            while (*end != '\0' && !(end[0] == ':' && end[1] == ']')) {
                ++end;
            }
            if (end[0] != ':' || end[1] != ']') {
                c->err = PLIBC_REG_EBRACK;
                return false;
            }
            if (!prg_add_posix_class(bm, start, (size_t)(end - start), c->icase)) {
                c->err = PLIBC_REG_ECTYPE;
                return false;
            }
            c->p = end + 2;
            continue;
        }
        {
            unsigned char lo = (unsigned char)*c->p++;

            if (*c->p == '-' && c->p[1] != '\0' && c->p[1] != ']') {
                unsigned char hi = (unsigned char)c->p[1];

                c->p += 2;
                if (lo > hi) {
                    c->err = PLIBC_REG_ERANGE;
                    return false;
                }
                for (unsigned int ch = lo; ch <= hi; ++ch) {
                    prg_bm_set(bm, (unsigned char)ch, c->icase);
                }
            } else {
                prg_bm_set(bm, lo, c->icase);
            }
        }
    }
    if (*c->p != ']') {
        c->err = PLIBC_REG_EBRACK;
        return false;
    }
    ++c->p;
    if (negate) {
        for (size_t i = 0; i < 32; ++i) {
            bm[i] = (uint8_t)~bm[i];
        }
        bm[0] &= (uint8_t)~1U; /* never match NUL */
        if (c->newline) {
            bm['\n' >> 3] &= (uint8_t)~(1U << ('\n' & 7U));
        }
    }
    return prg_emit(c, PRG_CLASS, (uint8_t)cls_id, 0, 0);
}

static bool prg_parse_brace(struct prg_comp *c, int *min_out, int *max_out)
{
    int min_v = 0;
    int max_v = -1;
    bool has_min = false;

    if (c->ere) {
        ++c->p; /* skip '{' */
    } else {
        c->p += 2; /* skip '\{' */
    }
    while (isdigit((unsigned char)*c->p)) {
        has_min = true;
        min_v = min_v * 10 + (*c->p - '0');
        if (min_v > PRG_RE_DUP_MAX) {
            c->err = PLIBC_REG_BADBR;
            return false;
        }
        ++c->p;
    }
    if (!has_min) {
        c->err = PLIBC_REG_BADBR;
        return false;
    }
    if (*c->p == ',') {
        ++c->p;
        if (isdigit((unsigned char)*c->p)) {
            max_v = 0;
            while (isdigit((unsigned char)*c->p)) {
                max_v = max_v * 10 + (*c->p - '0');
                if (max_v > PRG_RE_DUP_MAX) {
                    c->err = PLIBC_REG_BADBR;
                    return false;
                }
                ++c->p;
            }
            if (max_v < min_v) {
                c->err = PLIBC_REG_BADBR;
                return false;
            }
        }
    } else {
        max_v = min_v;
    }
    if (c->ere) {
        if (*c->p != '}') {
            c->err = (*c->p == '\0') ? PLIBC_REG_EBRACE : PLIBC_REG_BADBR;
            return false;
        }
        ++c->p;
    } else {
        if (c->p[0] != '\\' || c->p[1] != '}') {
            c->err = (*c->p == '\0') ? PLIBC_REG_EBRACE : PLIBC_REG_BADBR;
            return false;
        }
        c->p += 2;
    }
    *min_out = min_v;
    *max_out = max_v;
    return true;
}

static bool prg_apply_quantifier(struct prg_comp *c, uint16_t atom_start, uint16_t atom_end, int min_v, int max_v)
{
    if (min_v == 0 && max_v == 0) {
        c->ninst = atom_start;
        return true;
    }
    if (min_v == 0 && max_v == -1) {
        /* atom* */
        uint16_t split_pc = atom_start;
        uint16_t jmp_pc;

        if (!prg_shift_range_right(c, atom_start, atom_end)) {
            return false;
        }
        jmp_pc = c->ninst;
        if (!prg_emit(c, PRG_JMP, 0, split_pc, 0)) {
            return false;
        }
        c->inst[split_pc].op = PRG_SPLIT;
        c->inst[split_pc].arg = 0;
        c->inst[split_pc].x = (uint16_t)(split_pc + 1U);
        c->inst[split_pc].y = (uint16_t)(jmp_pc + 1U);
        return true;
    }
    if (min_v == 0 && max_v == 1) {
        /* atom? */
        uint16_t split_pc = atom_start;

        if (!prg_shift_range_right(c, atom_start, atom_end)) {
            return false;
        }
        c->inst[split_pc].op = PRG_SPLIT;
        c->inst[split_pc].arg = 0;
        c->inst[split_pc].x = (uint16_t)(split_pc + 1U);
        c->inst[split_pc].y = c->ninst;
        return true;
    }
    if (min_v >= 1 && max_v == -1) {
        /* atom{m,} */
        uint16_t last_start = atom_start;

        for (int k = 1; k < min_v; ++k) {
            last_start = c->ninst;
            if (!prg_clone_range(c, atom_start, atom_end)) {
                return false;
            }
        }
        return prg_emit(c, PRG_SPLIT, 0, last_start, (uint16_t)(c->ninst + 1U));
    }
    /* Bounded {min_v, max_v} with max_v >= 1 */
    {
        uint16_t *opt_splits = (uint16_t *)malloc((size_t)max_v * sizeof(*opt_splits));
        int nopt = 0;
        uint16_t body_start = atom_start;
        uint16_t body_end = atom_end;

        if (opt_splits == NULL) {
            c->err = PLIBC_REG_ESPACE;
            return false;
        }
        if (min_v == 0) {
            if (!prg_shift_range_right(c, atom_start, atom_end)) {
                free(opt_splits);
                return false;
            }
            c->inst[atom_start].op = PRG_SPLIT;
            c->inst[atom_start].arg = 0;
            c->inst[atom_start].x = (uint16_t)(atom_start + 1U);
            opt_splits[nopt++] = atom_start;
            body_start = (uint16_t)(atom_start + 1U);
            body_end = (uint16_t)(atom_end + 1U);
            for (int k = 1; k < max_v; ++k) {
                uint16_t spc = c->ninst;

                if (!prg_emit(c, PRG_SPLIT, 0, (uint16_t)(spc + 1U), 0)) {
                    free(opt_splits);
                    return false;
                }
                opt_splits[nopt++] = spc;
                if (!prg_clone_range(c, body_start, body_end)) {
                    free(opt_splits);
                    return false;
                }
            }
        } else {
            for (int k = 1; k < min_v; ++k) {
                if (!prg_clone_range(c, body_start, body_end)) {
                    free(opt_splits);
                    return false;
                }
            }
            for (int k = min_v; k < max_v; ++k) {
                uint16_t spc = c->ninst;

                if (!prg_emit(c, PRG_SPLIT, 0, (uint16_t)(spc + 1U), 0)) {
                    free(opt_splits);
                    return false;
                }
                opt_splits[nopt++] = spc;
                if (!prg_clone_range(c, body_start, body_end)) {
                    free(opt_splits);
                    return false;
                }
            }
        }
        for (int i = 0; i < nopt; ++i) {
            c->inst[opt_splits[i]].y = c->ninst;
        }
        free(opt_splits);
        return true;
    }
}

static bool prg_compile_pattern(struct prg_comp *c)
{
    c->sp = 1;
    c->frames[0].expr_start = c->ninst;
    c->frames[0].pending_jmp = 0;
    c->frames[0].group_atom_start = 0;
    c->frames[0].gid = 0;
    c->frames[0].is_group = false;
    c->frames[0].at_branch_start = true;
    c->frames[0].after_caret = false;

    for (;;) {
        struct prg_frame *fr = &c->frames[c->sp - 1U];
        uint16_t atom_start = 0;
        uint16_t atom_end = 0;
        bool quantifiable = true;

        if (*c->p == '\0') {
            if (c->sp != 1U) {
                c->err = PLIBC_REG_EPAREN;
                return false;
            }
            if (fr->pending_jmp != 0) {
                c->inst[fr->pending_jmp].x = c->ninst;
                fr->pending_jmp = 0;
            }
            return true;
        }
        if (c->ere && *c->p == '|') {
            uint16_t split_pc = fr->expr_start;
            uint16_t jmp_pc;

            ++c->p;
            if (fr->pending_jmp != 0) {
                c->inst[fr->pending_jmp].x = c->ninst;
                fr->pending_jmp = 0;
            }
            if (!prg_shift_range_right(c, fr->expr_start, c->ninst)) {
                return false;
            }
            jmp_pc = c->ninst;
            if (!prg_emit(c, PRG_JMP, 0, 0, 0)) {
                return false;
            }
            c->inst[split_pc].op = PRG_SPLIT;
            c->inst[split_pc].arg = 0;
            c->inst[split_pc].x = (uint16_t)(split_pc + 1U);
            c->inst[split_pc].y = c->ninst;
            fr->pending_jmp = jmp_pc;
            fr->at_branch_start = true;
            fr->after_caret = false;
            continue;
        }
        if ((c->ere && *c->p == ')') || (!c->ere && c->p[0] == '\\' && c->p[1] == ')')) {
            uint16_t gid;

            if (!fr->is_group) {
                c->err = PLIBC_REG_EPAREN;
                return false;
            }
            c->p += c->ere ? 1 : 2;
            if (fr->pending_jmp != 0) {
                c->inst[fr->pending_jmp].x = c->ninst;
                fr->pending_jmp = 0;
            }
            gid = fr->gid;
            if (!prg_emit(c, PRG_SAVE, (uint8_t)(gid * 2U + 1U), 0, 0)) {
                return false;
            }
            --c->sp;
            fr = &c->frames[c->sp - 1U];
            atom_start = fr->group_atom_start;
            atom_end = c->ninst;
            fr->at_branch_start = false;
            fr->after_caret = false;
            goto check_quantifier;
        }
        if ((c->ere && *c->p == '(') || (!c->ere && c->p[0] == '\\' && c->p[1] == '(')) {
            uint16_t gid;
            struct prg_frame *child;

            if (c->sp >= PRG_MAX_DEPTH || c->ngroups >= PRG_MAX_GROUPS) {
                c->err = PLIBC_REG_ESPACE;
                return false;
            }
            c->p += c->ere ? 1 : 2;
            gid = c->ngroups++;
            fr->group_atom_start = c->ninst;
            if (!prg_emit(c, PRG_SAVE, (uint8_t)(gid * 2U), 0, 0)) {
                return false;
            }
            child = &c->frames[c->sp++];
            child->expr_start = c->ninst;
            child->pending_jmp = 0;
            child->group_atom_start = 0;
            child->gid = gid;
            child->is_group = true;
            child->at_branch_start = true;
            child->after_caret = false;
            continue;
        }

        atom_start = c->ninst;
        if (*c->p == '^' && (c->ere || fr->at_branch_start)) {
            ++c->p;
            if (!prg_emit(c, PRG_BOL, 0, 0, 0)) return false;
            fr->at_branch_start = false;
            fr->after_caret = true;
            continue;
        }
        if (
            *c->p == '$'
            && (c->ere || c->p[1] == '\0' || (c->p[1] == '\\' && c->p[2] == ')'))
        ) {
            ++c->p;
            if (!prg_emit(c, PRG_EOL, 0, 0, 0)) return false;
            fr->at_branch_start = false;
            fr->after_caret = false;
            continue;
        }
        if (c->ere && (*c->p == '*' || *c->p == '+' || *c->p == '?' || *c->p == '{')) {
            c->err = PLIBC_REG_BADRPT;
            return false;
        }
        if (!c->ere && *c->p == '*') {
            if (fr->at_branch_start || fr->after_caret) {
                ++c->p;
                if (!prg_emit(c, PRG_CHAR, (uint8_t)'*', 0, 0)) return false;
            } else {
                c->err = PLIBC_REG_BADRPT;
                return false;
            }
        } else if (*c->p == '.') {
            ++c->p;
            if (!prg_emit(c, PRG_ANY, 0, 0, 0)) return false;
        } else if (*c->p == '[') {
            if (!prg_parse_class(c)) return false;
        } else if (*c->p == '\\') {
            if (c->p[1] == '\0') {
                c->err = PLIBC_REG_EESCAPE;
                return false;
            }
            if (!c->ere && c->p[1] >= '1' && c->p[1] <= '9') {
                c->err = PLIBC_REG_ESUBREG;
                return false;
            }
            if (!c->ere && c->p[1] == '{') {
                c->err = PLIBC_REG_BADRPT;
                return false;
            }
            if (!prg_emit(c, PRG_CHAR, (uint8_t)(unsigned char)c->p[1], 0, 0)) return false;
            c->p += 2;
        } else {
            if (!prg_emit(c, PRG_CHAR, (uint8_t)(unsigned char)*c->p, 0, 0)) return false;
            ++c->p;
        }
        fr->at_branch_start = false;
        fr->after_caret = false;
        atom_end = c->ninst;

check_quantifier:
        if (quantifiable) {
            if (*c->p == '*') {
                ++c->p;
                if (!prg_apply_quantifier(c, atom_start, atom_end, 0, -1)) return false;
            } else if (c->ere && *c->p == '+') {
                ++c->p;
                if (!prg_apply_quantifier(c, atom_start, atom_end, 1, -1)) return false;
            } else if (c->ere && *c->p == '?') {
                ++c->p;
                if (!prg_apply_quantifier(c, atom_start, atom_end, 0, 1)) return false;
            } else if ((c->ere && *c->p == '{') || (!c->ere && c->p[0] == '\\' && c->p[1] == '{')) {
                int min_v = 0;
                int max_v = 0;

                if (!prg_parse_brace(c, &min_v, &max_v)) return false;
                if (!prg_apply_quantifier(c, atom_start, atom_end, min_v, max_v)) return false;
            }
        }
    }
}

int plibc_regcomp(
    struct plibc_regex *preg,
    const char *pattern,
    int cflags
)
{
    struct prg_comp *c;
    struct prg_prog *prog;
    int err;

    if (preg == NULL || pattern == NULL) {
        return PLIBC_REG_BADPAT;
    }
    preg->re_nsub = 0;
    preg->impl = NULL;
    c = (struct prg_comp *)calloc(1, sizeof(*c));
    if (c == NULL) {
        return PLIBC_REG_ESPACE;
    }
    c->pat = pattern;
    c->p = pattern;
    c->ere = (cflags & PLIBC_REG_EXTENDED) != 0;
    c->icase = (cflags & PLIBC_REG_ICASE) != 0;
    c->newline = (cflags & PLIBC_REG_NEWLINE) != 0;
    c->ngroups = 1; /* group 0 = full match */

    if (!prg_emit(c, PRG_SAVE, 0, 0, 0)) {
        err = c->err;
        free(c);
        return err;
    }
    if (!prg_compile_pattern(c)) {
        err = c->err != 0 ? c->err : PLIBC_REG_BADPAT;
        free(c);
        return err;
    }
    if (!prg_emit(c, PRG_SAVE, 1, 0, 0) || !prg_emit(c, PRG_MATCH, 0, 0, 0)) {
        err = c->err;
        free(c);
        return err;
    }

    prog = (struct prg_prog *)calloc(1, sizeof(*prog));
    if (prog == NULL) {
        free(c);
        return PLIBC_REG_ESPACE;
    }
    prog->inst = (struct prg_inst *)malloc((size_t)c->ninst * sizeof(*prog->inst));
    if (prog->inst == NULL) {
        free(prog);
        free(c);
        return PLIBC_REG_ESPACE;
    }
    memcpy(prog->inst, c->inst, (size_t)c->ninst * sizeof(*prog->inst));
    prog->ninst = c->ninst;
    if (c->nclass > 0) {
        prog->classes = (uint8_t (*)[32])malloc((size_t)c->nclass * 32U);
        if (prog->classes == NULL) {
            free(prog->inst);
            free(prog);
            free(c);
            return PLIBC_REG_ESPACE;
        }
        memcpy(prog->classes, c->classes, (size_t)c->nclass * 32U);
    }
    prog->nclass = c->nclass;
    prog->ngroups = c->ngroups;
    prog->cflags = cflags;
    preg->re_nsub = (size_t)(c->ngroups > 0 ? c->ngroups - 1U : 0U);
    preg->impl = prog;
    free(c);
    return 0;
}

struct prg_thread {
    uint16_t pc;
    int64_t saved[PRG_MAX_SLOTS];
};

struct prg_vm_state {
    struct prg_thread *cur;
    struct prg_thread *next;
    struct prg_thread *eps;
    struct prg_thread scratch;
    int64_t best[PRG_MAX_SLOTS];
    int64_t init_saved[PRG_MAX_SLOTS];
    uint32_t *visited;
    uint32_t gen;
    uint16_t cur_len;
    uint16_t next_len;
    uint16_t ninst;
    uint16_t eps_cap;
};

static bool prg_is_bol(const char *str, size_t sp, int cflags, int eflags)
{
    if (sp == 0) {
        return (eflags & PLIBC_REG_NOTBOL) == 0;
    }
    return (cflags & PLIBC_REG_NEWLINE) != 0 && str[sp - 1U] == '\n';
}

static bool prg_is_eol(const char *str, size_t sp, size_t slen, int cflags, int eflags)
{
    if (sp == slen) {
        return (eflags & PLIBC_REG_NOTEOL) == 0;
    }
    return (cflags & PLIBC_REG_NEWLINE) != 0 && str[sp] == '\n';
}

static void prg_add_thread(
    const struct prg_prog *prog,
    struct prg_vm_state *vm,
    struct prg_thread *list,
    uint16_t *list_len,
    uint16_t start_pc,
    const int64_t saved_in[PRG_MAX_SLOTS],
    const char *str,
    size_t sp,
    size_t slen,
    int eflags
)
{
    uint16_t esp = 0;

    vm->eps[esp].pc = start_pc;
    memcpy(vm->eps[esp].saved, saved_in, sizeof(vm->eps[esp].saved));
    ++esp;

    while (esp > 0) {
        const struct prg_inst *ins;

        vm->scratch = vm->eps[--esp];
        if (vm->scratch.pc >= vm->ninst || vm->visited[vm->scratch.pc] == vm->gen) {
            continue;
        }
        vm->visited[vm->scratch.pc] = vm->gen;
        ins = &prog->inst[vm->scratch.pc];
        switch (ins->op) {
        case PRG_JMP:
            vm->scratch.pc = ins->x;
            if (esp < vm->eps_cap) vm->eps[esp++] = vm->scratch;
            break;
        case PRG_SPLIT:
            /* Push y first so x runs first (greedy priority). */
            if (esp + 2U <= vm->eps_cap) {
                vm->eps[esp] = vm->scratch;
                vm->eps[esp].pc = ins->y;
                ++esp;
                vm->eps[esp] = vm->scratch;
                vm->eps[esp].pc = ins->x;
                ++esp;
            }
            break;
        case PRG_SAVE:
            if (ins->arg < PRG_MAX_SLOTS) {
                vm->scratch.saved[ins->arg] = (int64_t)sp;
            }
            vm->scratch.pc = (uint16_t)(vm->scratch.pc + 1U);
            if (esp < vm->eps_cap) vm->eps[esp++] = vm->scratch;
            break;
        case PRG_BOL:
            if (prg_is_bol(str, sp, prog->cflags, eflags)) {
                vm->scratch.pc = (uint16_t)(vm->scratch.pc + 1U);
                if (esp < vm->eps_cap) vm->eps[esp++] = vm->scratch;
            }
            break;
        case PRG_EOL:
            if (prg_is_eol(str, sp, slen, prog->cflags, eflags)) {
                vm->scratch.pc = (uint16_t)(vm->scratch.pc + 1U);
                if (esp < vm->eps_cap) vm->eps[esp++] = vm->scratch;
            }
            break;
        default:
            if (*list_len < vm->ninst) {
                list[(*list_len)++] = vm->scratch;
            }
            break;
        }
    }
}

int plibc_regexec(
    const struct plibc_regex *preg,
    const char *string,
    size_t nmatch,
    struct plibc_regmatch *pmatch,
    int eflags
)
{
    const struct prg_prog *prog;
    struct prg_vm_state *vm;
    const char *slice;
    size_t start_off = 0U;
    size_t slen;
    bool have_match = false;
    bool icase;
    bool newline;

    if (preg == NULL || preg->impl == NULL || string == NULL) {
        return PLIBC_REG_BADPAT;
    }
    prog = (const struct prg_prog *)preg->impl;
    icase = (prog->cflags & PLIBC_REG_ICASE) != 0;
    newline = (prog->cflags & PLIBC_REG_NEWLINE) != 0;
    if ((eflags & PLIBC_REG_STARTEND) != 0) {
        if (pmatch == NULL || pmatch[0].rm_so < 0 || pmatch[0].rm_eo < pmatch[0].rm_so) {
            return PLIBC_REG_INVARG;
        }
        start_off = (size_t)pmatch[0].rm_so;
        slen = (size_t)(pmatch[0].rm_eo - pmatch[0].rm_so);
        slice = string + start_off;
    } else {
        slice = string;
        slen = strlen(string);
    }

    vm = (struct prg_vm_state *)calloc(1, sizeof(*vm));
    if (vm == NULL) {
        return PLIBC_REG_ESPACE;
    }
    vm->ninst = prog->ninst;
    vm->eps_cap = (uint16_t)(prog->ninst * 2U + 2U);
    vm->cur = (struct prg_thread *)malloc((size_t)vm->ninst * sizeof(*vm->cur));
    vm->next = (struct prg_thread *)malloc((size_t)vm->ninst * sizeof(*vm->next));
    vm->eps = (struct prg_thread *)malloc((size_t)vm->eps_cap * sizeof(*vm->eps));
    vm->visited = (uint32_t *)calloc((size_t)vm->ninst, sizeof(*vm->visited));
    if (vm->cur == NULL || vm->next == NULL || vm->eps == NULL || vm->visited == NULL) {
        free(vm->cur);
        free(vm->next);
        free(vm->eps);
        free(vm->visited);
        free(vm);
        return PLIBC_REG_ESPACE;
    }

    for (size_t i = 0; i < PRG_MAX_SLOTS; ++i) {
        vm->init_saved[i] = -1;
        vm->best[i] = -1;
    }

    vm->gen = 1;
    prg_add_thread(prog, vm, vm->cur, &vm->cur_len, 0, vm->init_saved, slice, 0, slen, eflags);

    for (size_t sp = 0; sp <= slen; ++sp) {
        unsigned char ch = sp < slen ? (unsigned char)slice[sp] : 0;

        /* Check matches at current sp (leftmost-longest POSIX priority). */
        for (uint16_t i = 0; i < vm->cur_len; ++i) {
            if (prog->inst[vm->cur[i].pc].op == PRG_MATCH) {
                int64_t s0 = vm->cur[i].saved[0];
                int64_t e0 = vm->cur[i].saved[1];

                if (
                    !have_match
                    || s0 < vm->best[0]
                    || (s0 == vm->best[0] && e0 > vm->best[1])
                ) {
                    memcpy(vm->best, vm->cur[i].saved, sizeof(vm->best));
                    have_match = true;
                }
            }
        }
        if (sp == slen) {
            break;
        }
        vm->next_len = 0;
        ++vm->gen;
        for (uint16_t i = 0; i < vm->cur_len; ++i) {
            const struct prg_inst *ins = &prog->inst[vm->cur[i].pc];
            bool ok = false;

            if (have_match && vm->cur[i].saved[0] > vm->best[0]) {
                continue;
            }
            if (ins->op == PRG_CHAR) {
                ok = icase ? (tolower(ins->arg) == tolower(ch)) : (ins->arg == ch);
            } else if (ins->op == PRG_ANY) {
                ok = !newline || ch != '\n';
            } else if (ins->op == PRG_CLASS) {
                ok = (prog->classes[ins->arg][ch >> 3] & (uint8_t)(1U << (ch & 7U))) != 0;
            }
            if (ok) {
                prg_add_thread(
                    prog, vm, vm->next, &vm->next_len,
                    (uint16_t)(vm->cur[i].pc + 1U),
                    vm->cur[i].saved, slice, sp + 1U, slen, eflags
                );
            }
        }
        /* Spawn a new candidate starting at sp + 1 only if we haven't found a match yet. */
        if (!have_match) {
            prg_add_thread(
                prog, vm, vm->next, &vm->next_len,
                0, vm->init_saved, slice, sp + 1U, slen, eflags
            );
        }
        {
            struct prg_thread *tmp = vm->cur;

            vm->cur = vm->next;
            vm->next = tmp;
            vm->cur_len = vm->next_len;
        }
        if (have_match && vm->cur_len == 0) {
            break;
        }
    }

    if (have_match && (prog->cflags & PLIBC_REG_NOSUB) == 0 && pmatch != NULL && nmatch > 0) {
        for (size_t i = 0; i < nmatch; ++i) {
            if (i < PRG_MAX_GROUPS && i < prog->ngroups) {
                pmatch[i].rm_so = vm->best[i * 2U] >= 0 ? (vm->best[i * 2U] + (int64_t)start_off) : -1;
                pmatch[i].rm_eo = vm->best[i * 2U + 1U] >= 0 ? (vm->best[i * 2U + 1U] + (int64_t)start_off) : -1;
            } else {
                pmatch[i].rm_so = -1;
                pmatch[i].rm_eo = -1;
            }
        }
    }
    free(vm->cur);
    free(vm->next);
    free(vm->eps);
    free(vm->visited);
    free(vm);
    return have_match ? 0 : PLIBC_REG_NOMATCH;
}

size_t plibc_regerror(
    int errcode,
    const struct plibc_regex *preg,
    char *errbuf,
    size_t errbuf_size
)
{
    const char *msg;
    size_t len;

    (void)preg;
    switch (errcode) {
    case 0: msg = "Success"; break;
    case PLIBC_REG_NOMATCH: msg = "No match"; break;
    case PLIBC_REG_BADPAT: msg = "Invalid regular expression"; break;
    case PLIBC_REG_ECOLLATE: msg = "Invalid collating element"; break;
    case PLIBC_REG_ECTYPE: msg = "Invalid character class"; break;
    case PLIBC_REG_EESCAPE: msg = "Trailing backslash"; break;
    case PLIBC_REG_ESUBREG: msg = "Invalid backreference"; break;
    case PLIBC_REG_EBRACK: msg = "Unmatched bracket"; break;
    case PLIBC_REG_EPAREN: msg = "Unmatched parenthesis"; break;
    case PLIBC_REG_EBRACE: msg = "Unmatched brace"; break;
    case PLIBC_REG_BADBR: msg = "Invalid repetition count"; break;
    case PLIBC_REG_ERANGE: msg = "Invalid character range"; break;
    case PLIBC_REG_ESPACE: msg = "Out of memory"; break;
    case PLIBC_REG_BADRPT: msg = "Invalid repetition operator"; break;
    case PLIBC_REG_INVARG: msg = "Invalid argument"; break;
    default: msg = "Unknown regex error"; break;
    }
    len = strlen(msg);
    if (errbuf != NULL && errbuf_size > 0) {
        size_t copy = len < (errbuf_size - 1U) ? len : (errbuf_size - 1U);

        memcpy(errbuf, msg, copy);
        errbuf[copy] = '\0';
    }
    return len + 1U;
}

void plibc_regfree(struct plibc_regex *preg)
{
    struct prg_prog *prog;

    if (preg == NULL || preg->impl == NULL) {
        return;
    }
    prog = (struct prg_prog *)preg->impl;
    free(prog->inst);
    free(prog->classes);
    free(prog);
    preg->impl = NULL;
    preg->re_nsub = 0;
}

#ifndef MICROS_HOST_TEST
_Static_assert(PLIBC_REG_EXTENDED == REG_EXTENDED, "REG_EXTENDED mismatch");
_Static_assert(PLIBC_REG_ICASE == REG_ICASE, "REG_ICASE mismatch");
_Static_assert(PLIBC_REG_NOSUB == REG_NOSUB, "REG_NOSUB mismatch");
_Static_assert(PLIBC_REG_NEWLINE == REG_NEWLINE, "REG_NEWLINE mismatch");
_Static_assert(PLIBC_REG_NOTBOL == REG_NOTBOL, "REG_NOTBOL mismatch");
_Static_assert(PLIBC_REG_NOTEOL == REG_NOTEOL, "REG_NOTEOL mismatch");
_Static_assert(PLIBC_REG_STARTEND == REG_STARTEND, "REG_STARTEND mismatch");
_Static_assert(PLIBC_REG_NOMATCH == REG_NOMATCH, "REG_NOMATCH mismatch");
_Static_assert(PLIBC_REG_BADPAT == REG_BADPAT, "REG_BADPAT mismatch");
_Static_assert(PLIBC_REG_ECOLLATE == REG_ECOLLATE, "REG_ECOLLATE mismatch");
_Static_assert(PLIBC_REG_ECTYPE == REG_ECTYPE, "REG_ECTYPE mismatch");
_Static_assert(PLIBC_REG_EESCAPE == REG_EESCAPE, "REG_EESCAPE mismatch");
_Static_assert(PLIBC_REG_ESUBREG == REG_ESUBREG, "REG_ESUBREG mismatch");
_Static_assert(PLIBC_REG_EBRACK == REG_EBRACK, "REG_EBRACK mismatch");
_Static_assert(PLIBC_REG_EPAREN == REG_EPAREN, "REG_EPAREN mismatch");
_Static_assert(PLIBC_REG_EBRACE == REG_EBRACE, "REG_EBRACE mismatch");
_Static_assert(PLIBC_REG_BADBR == REG_BADBR, "REG_BADBR mismatch");
_Static_assert(PLIBC_REG_ERANGE == REG_ERANGE, "REG_ERANGE mismatch");
_Static_assert(PLIBC_REG_ESPACE == REG_ESPACE, "REG_ESPACE mismatch");
_Static_assert(PLIBC_REG_BADRPT == REG_BADRPT, "REG_BADRPT mismatch");
_Static_assert(PLIBC_REG_INVARG == REG_INVARG, "REG_INVARG mismatch");

int regcomp(regex_t *restrict preg, const char *restrict pattern, int cflags)
{
    struct plibc_regex tmp;
    int rc;

    if (preg == NULL) {
        return REG_BADPAT;
    }
    tmp.re_nsub = 0;
    tmp.impl = NULL;
    rc = plibc_regcomp(&tmp, pattern, cflags);
    preg->re_nsub = tmp.re_nsub;
    preg->__re_impl = tmp.impl;
    return rc;
}

int regexec(
    const regex_t *restrict preg,
    const char *restrict string,
    size_t nmatch,
    regmatch_t pmatch[restrict],
    int eflags
)
{
    struct plibc_regex tmp;
    const struct prg_prog *prog;
    struct plibc_regmatch *m = NULL;
    bool use_se = (eflags & REG_STARTEND) != 0;
    bool want_sub = false;
    size_t cap = nmatch;
    int rc;

    if (preg == NULL || preg->__re_impl == NULL) {
        return REG_BADPAT;
    }
    if (use_se && pmatch == NULL) {
        return REG_INVARG;
    }
    prog = (const struct prg_prog *)preg->__re_impl;
    tmp.re_nsub = preg->re_nsub;
    tmp.impl = preg->__re_impl;
    want_sub = (prog->cflags & PLIBC_REG_NOSUB) == 0 && pmatch != NULL && nmatch > 0;
    if (want_sub || use_se) {
        if (!want_sub) {
            cap = 1U;
        } else if (cap > PRG_MAX_GROUPS) {
            cap = PRG_MAX_GROUPS;
        }
        m = (struct plibc_regmatch *)malloc(cap * sizeof(*m));
        if (m == NULL) {
            return REG_ESPACE;
        }
        if (use_se) {
            m[0].rm_so = (int64_t)pmatch[0].rm_so;
            m[0].rm_eo = (int64_t)pmatch[0].rm_eo;
        }
    }
    rc = plibc_regexec(&tmp, string, want_sub ? cap : 0U, m, eflags);
    if (rc == 0 && want_sub && m != NULL) {
        for (size_t i = 0; i < nmatch; ++i) {
            if (i < cap) {
                pmatch[i].rm_so = (regoff_t)m[i].rm_so;
                pmatch[i].rm_eo = (regoff_t)m[i].rm_eo;
            } else {
                pmatch[i].rm_so = -1;
                pmatch[i].rm_eo = -1;
            }
        }
    }
    free(m);
    return rc;
}

size_t regerror(
    int errcode,
    const regex_t *restrict preg,
    char *restrict errbuf,
    size_t errbuf_size
)
{
    struct plibc_regex tmp;

    tmp.re_nsub = preg != NULL ? preg->re_nsub : 0;
    tmp.impl = preg != NULL ? preg->__re_impl : NULL;
    return plibc_regerror(errcode, preg != NULL ? &tmp : NULL, errbuf, errbuf_size);
}

void regfree(regex_t *preg)
{
    struct plibc_regex tmp;

    if (preg == NULL) {
        return;
    }
    tmp.re_nsub = preg->re_nsub;
    tmp.impl = preg->__re_impl;
    plibc_regfree(&tmp);
    preg->__re_impl = NULL;
    preg->re_nsub = 0;
}
#endif
