#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef MICROS_BSD_HOST_TEST
void *setmode(const char *mode_str);
mode_t getmode(const void *set, mode_t mode);
#endif

#ifndef S_ISVTX
#define S_ISVTX 01000U
#endif

#define BSD_MODE_ALL (S_ISUID | S_ISGID | S_ISVTX | S_IRWXU | S_IRWXG | S_IRWXO)

enum bsd_mode_cmd {
    BSD_MODE_ABS = 0,
    BSD_MODE_ADD = 1,
    BSD_MODE_DEL = 2,
    BSD_MODE_SET = 3,
};

struct bsd_mode_op {
    uint8_t cmd;
    uint8_t copy_from; /* 0 = none, 'u', 'g', 'o' */
    uint8_t cond_x;    /* 1 = X permission */
    uint8_t _pad;
    mode_t clear_mask; /* bits cleared by '=' before setting */
    mode_t who_mask;   /* bits allowed to be set/modified */
    mode_t perm_bits;
};

struct bsd_mode_prog {
    size_t count;
    struct bsd_mode_op ops[];
};

static mode_t bsd_expand_perm(mode_t who, char perm)
{
    mode_t m = 0U;

    switch (perm) {
    case 'r':
        m = (S_IRUSR | S_IRGRP | S_IROTH) & who;
        break;
    case 'w':
        m = (S_IWUSR | S_IWGRP | S_IWOTH) & who;
        break;
    case 'x':
        m = (S_IXUSR | S_IXGRP | S_IXOTH) & who;
        break;
    case 's':
        m = (S_ISUID | S_ISGID) & who;
        break;
    case 't':
        m = S_ISVTX & who;
        break;
    default:
        break;
    }
    return m;
}

static mode_t bsd_copy_bits(mode_t cur, char src, mode_t who)
{
    unsigned int rwx = 0U;

    if (src == 'u') {
        rwx = (cur & S_IRWXU) >> 6U;
    } else if (src == 'g') {
        rwx = (cur & S_IRWXG) >> 3U;
    } else if (src == 'o') {
        rwx = (cur & S_IRWXO);
    }
    return (mode_t)(((rwx << 6U) | (rwx << 3U) | rwx) & (unsigned int)who);
}

static bool bsd_push_op(
    struct bsd_mode_op **ops_p,
    size_t *count_p,
    size_t *cap_p,
    const struct bsd_mode_op *op
)
{
    if (*count_p >= *cap_p) {
        size_t new_cap;
        struct bsd_mode_op *nb;

        if (*cap_p == 0U) {
            new_cap = 8U;
        } else {
            if (*cap_p > SIZE_MAX / 2U) {
                return false;
            }
            new_cap = *cap_p * 2U;
        }
        if (new_cap > SIZE_MAX / sizeof(struct bsd_mode_op)) {
            return false;
        }
        nb = (struct bsd_mode_op *)realloc(*ops_p, new_cap * sizeof(struct bsd_mode_op));
        if (nb == NULL) {
            return false;
        }
        *ops_p = nb;
        *cap_p = new_cap;
    }
    (*ops_p)[(*count_p)++] = *op;
    return true;
}

static struct bsd_mode_prog *bsd_alloc_prog(size_t count)
{
    if (count > (SIZE_MAX - sizeof(struct bsd_mode_prog)) / sizeof(struct bsd_mode_op)) {
        return NULL;
    }
    return (struct bsd_mode_prog *)malloc(
        sizeof(struct bsd_mode_prog) + count * sizeof(struct bsd_mode_op)
    );
}

void *setmode(const char *mode_str)
{
    struct bsd_mode_op *ops = NULL;
    size_t count = 0U;
    size_t cap = 0U;
    const char *p = mode_str;
    mode_t mask_cache = 0U;
    bool mask_loaded = false;

    if (mode_str == NULL || mode_str[0] == '\0') {
        errno = EINVAL;
        return NULL;
    }

    /* Fast path: pure octal mode (e.g. "0755", "4755"). */
    if (p[0] >= '0' && p[0] <= '7') {
        unsigned long val = 0UL;

        while (*p >= '0' && *p <= '7') {
            val = (val << 3U) | (unsigned long)(*p - '0');
            if (val > 07777UL) {
                errno = EINVAL;
                return NULL;
            }
            ++p;
        }
        if (*p != '\0') {
            errno = EINVAL;
            return NULL;
        }
        struct bsd_mode_prog *prog = bsd_alloc_prog(1U);

        if (prog == NULL) {
            errno = ENOMEM;
            return NULL;
        }
        prog->count = 1U;
        prog->ops[0].cmd = BSD_MODE_ABS;
        prog->ops[0].copy_from = 0U;
        prog->ops[0].cond_x = 0U;
        prog->ops[0]._pad = 0U;
        prog->ops[0].clear_mask = BSD_MODE_ALL;
        prog->ops[0].who_mask = BSD_MODE_ALL;
        prog->ops[0].perm_bits = (mode_t)val;
        return prog;
    }

    /* Symbolic mode parser: clause *(',' clause) */
    for (;;) {
        mode_t who = 0U;
        mode_t clear_mask = 0U;
        bool explicit_who = false;

        while (*p == 'u' || *p == 'g' || *p == 'o' || *p == 'a') {
            explicit_who = true;
            if (*p == 'u') {
                who |= S_IRWXU | S_ISUID;
            } else if (*p == 'g') {
                who |= S_IRWXG | S_ISGID;
            } else if (*p == 'o') {
                who |= S_IRWXO;
            } else {
                who |= BSD_MODE_ALL;
            }
            ++p;
        }
        if (explicit_who) {
            clear_mask = who;
        } else {
            if (!mask_loaded) {
                mask_cache = umask(0U);
                (void)umask(mask_cache);
                mask_loaded = true;
            }
            clear_mask = BSD_MODE_ALL;
            who = BSD_MODE_ALL & ~(mask_cache & (S_IRWXU | S_IRWXG | S_IRWXO));
        }

        if (*p != '+' && *p != '-' && *p != '=') {
            free(ops);
            errno = EINVAL;
            return NULL;
        }

        while (*p == '+' || *p == '-' || *p == '=') {
            uint8_t cmd = (*p == '+') ? BSD_MODE_ADD : ((*p == '-') ? BSD_MODE_DEL : BSD_MODE_SET);
            struct bsd_mode_op op;

            ++p;
            memset(&op, 0, sizeof(op));
            op.cmd = cmd;
            op.clear_mask = clear_mask;
            op.who_mask = who;

            if (*p == 'u' || *p == 'g' || *p == 'o') {
                op.copy_from = (uint8_t)*p++;
                if (!bsd_push_op(&ops, &count, &cap, &op)) {
                    free(ops);
                    errno = ENOMEM;
                    return NULL;
                }
                continue;
            }

            while (*p == 'r' || *p == 'w' || *p == 'x' || *p == 'X' || *p == 's' || *p == 't') {
                if (*p == 'X') {
                    op.cond_x = 1U;
                } else {
                    op.perm_bits |= bsd_expand_perm(who, *p);
                }
                ++p;
            }
            if (!bsd_push_op(&ops, &count, &cap, &op)) {
                free(ops);
                errno = ENOMEM;
                return NULL;
            }
        }

        if (*p == '\0') {
            break;
        }
        if (*p != ',') {
            free(ops);
            errno = EINVAL;
            return NULL;
        }
        ++p;
    }

    if (count == 0U) {
        free(ops);
        errno = EINVAL;
        return NULL;
    }
    struct bsd_mode_prog *prog = bsd_alloc_prog(count);

    if (prog == NULL) {
        free(ops);
        errno = ENOMEM;
        return NULL;
    }
    prog->count = count;
    memcpy(prog->ops, ops, count * sizeof(struct bsd_mode_op));
    free(ops);
    return prog;
}

mode_t getmode(const void *set, mode_t mode)
{
    const struct bsd_mode_prog *prog = (const struct bsd_mode_prog *)set;
    mode_t orig = mode;
    mode_t cur = mode & BSD_MODE_ALL;

    if (prog == NULL) {
        return cur;
    }
    for (size_t i = 0U; i < prog->count; ++i) {
        const struct bsd_mode_op *op = &prog->ops[i];
        mode_t bits = op->perm_bits;

        if (op->copy_from != 0U) {
            bits |= bsd_copy_bits(cur, (char)op->copy_from, op->who_mask);
        }
        if (op->cond_x != 0U) {
            if (S_ISDIR(orig) || (orig & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0U) {
                bits |= (S_IXUSR | S_IXGRP | S_IXOTH) & op->who_mask;
            }
        }
        bits &= op->who_mask;

        switch (op->cmd) {
        case BSD_MODE_ABS:
            cur = bits & BSD_MODE_ALL;
            break;
        case BSD_MODE_ADD:
            cur |= bits;
            break;
        case BSD_MODE_DEL:
            cur &= ~bits;
            break;
        case BSD_MODE_SET:
            cur = (cur & ~op->clear_mask) | bits;
            break;
        default:
            break;
        }
    }
    return cur & BSD_MODE_ALL;
}
