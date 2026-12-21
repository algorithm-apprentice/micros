#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/fts.h"
#else
#include <fts.h>
#endif

struct fts_node {
    FTSENT *ent;
    struct fts_node *parent;
    struct fts_node *next;
    struct fts_node *children;
    bool visited_pre;
    bool children_built;
    bool build_failed;
    bool is_root;
    int build_errno;
    unsigned short build_err_info;
};

struct _fts {
    int options;
    int (*compar)(const FTSENT **, const FTSENT **);
    struct fts_node *cur;
    struct fts_node *root_head;
    FTSENT *root_parent;
    dev_t root_dev;
    bool done;
};

static FTSENT *fts_alloc_ent(const char *path, const char *name, short level, FTSENT *parent)
{
    size_t namelen = strlen(name);
    size_t pathlen = strlen(path);
    FTSENT *ent;

    ent = (FTSENT *)calloc(1U, sizeof(FTSENT) + namelen);
    if (ent == NULL) {
        return NULL;
    }
    ent->fts_path = (char *)malloc(pathlen + 1U);
    ent->fts_statp = (struct stat *)calloc(1U, sizeof(struct stat));
    if (ent->fts_path == NULL || ent->fts_statp == NULL) {
        free(ent->fts_path);
        free(ent->fts_statp);
        free(ent);
        return NULL;
    }
    memcpy(ent->fts_path, path, pathlen + 1U);
    memcpy(ent->fts_name, name, namelen + 1U);
    ent->fts_accpath = ent->fts_path;
    ent->fts_pathlen = pathlen;
    ent->fts_namelen = namelen;
    ent->fts_level = level;
    ent->fts_parent = parent;
    ent->fts_symfd = -1;
    ent->fts_instr = FTS_NOINSTR;
    return ent;
}

static void fts_free_ent(FTSENT *ent)
{
    if (ent == NULL) {
        return;
    }
    free(ent->fts_path);
    free(ent->fts_statp);
    free(ent);
}

/* Iterative O(N) time, O(1) stack tree deallocator. */
static void fts_free_tree(struct fts_node *root)
{
    struct fts_node *work = root;

    while (work != NULL) {
        if (work->children != NULL) {
            struct fts_node *child = work->children;

            work->children = child->next;
            child->next = work;
            work = child;
        } else {
            struct fts_node *node = work;

            work = node->next;
            fts_free_ent(node->ent);
            free(node);
        }
    }
}

static bool fts_detect_cycle(const struct fts_node *node, dev_t dev, ino_t ino)
{
    const struct fts_node *anc = node->parent;

    while (anc != NULL) {
        if (anc->ent != NULL && anc->ent->fts_dev == dev && anc->ent->fts_ino == ino) {
            node->ent->fts_cycle = anc->ent;
            return true;
        }
        anc = anc->parent;
    }
    return false;
}

static void fts_stat_node(FTS *ftsp, struct fts_node *node, bool follow)
{
    FTSENT *ent = node->ent;
    struct stat *sb = ent->fts_statp;
    int rc;

    ent->fts_errno = 0;
    ent->fts_cycle = NULL;
    if ((ftsp->options & FTS_NOSTAT) != 0 && !follow && !node->is_root) {
        rc = lstat(ent->fts_path, sb);
        if (rc != 0) {
            ent->fts_info = FTS_NSOK;
            return;
        }
        if (!S_ISDIR(sb->st_mode)) {
            ent->fts_info = FTS_NSOK;
            return;
        }
    } else {
        rc = follow ? stat(ent->fts_path, sb) : lstat(ent->fts_path, sb);
        if (rc != 0) {
            if (follow && errno == ENOENT && lstat(ent->fts_path, sb) == 0) {
                ent->fts_info = FTS_SLNONE;
                ent->fts_ino = sb->st_ino;
                ent->fts_dev = sb->st_dev;
                ent->fts_nlink = sb->st_nlink;
                return;
            }
            ent->fts_errno = errno;
            ent->fts_info = FTS_NS;
            return;
        }
    }
    ent->fts_ino = sb->st_ino;
    ent->fts_dev = sb->st_dev;
    ent->fts_nlink = sb->st_nlink;

    if (S_ISDIR(sb->st_mode)) {
        if (strcmp(ent->fts_name, ".") == 0 || strcmp(ent->fts_name, "..") == 0) {
            ent->fts_info = node->is_root ? FTS_D : FTS_DOT;
        } else if (fts_detect_cycle(node, sb->st_dev, sb->st_ino)) {
            ent->fts_info = FTS_DC;
        } else {
            ent->fts_info = FTS_D;
        }
    } else if (S_ISLNK(sb->st_mode)) {
        ent->fts_info = FTS_SL;
    } else if (S_ISREG(sb->st_mode)) {
        ent->fts_info = FTS_F;
    } else {
        ent->fts_info = FTS_DEFAULT;
    }
}

static char *fts_join_path(const char *dir, const char *name)
{
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    bool need_slash = (dlen > 0U && dir[dlen - 1U] != '/');
    char *out = (char *)malloc(dlen + (need_slash ? 1U : 0U) + nlen + 1U);

    if (out == NULL) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    if (need_slash) {
        out[dlen++] = '/';
    }
    memcpy(out + dlen, name, nlen + 1U);
    return out;
}

static struct fts_node *fts_merge_lists(
    struct fts_node *a,
    struct fts_node *b,
    int (*compar)(const FTSENT **, const FTSENT **),
    struct fts_node **tail_out
)
{
    struct fts_node dummy;
    struct fts_node *tail = &dummy;

    dummy.next = NULL;
    while (a != NULL && b != NULL) {
        const FTSENT *ea = a->ent;
        const FTSENT *eb = b->ent;

        if (compar(&ea, &eb) <= 0) {
            tail->next = a;
            a = a->next;
        } else {
            tail->next = b;
            b = b->next;
        }
        tail = tail->next;
    }
    tail->next = (a != NULL) ? a : b;
    while (tail->next != NULL) {
        tail = tail->next;
    }
    *tail_out = tail;
    return dummy.next;
}

/* Reentrant, allocation-free, O(N log N) bottom-up linked-list mergesort. */
static struct fts_node *fts_sort_nodes(FTS *ftsp, struct fts_node *head)
{
    if (ftsp->compar == NULL || head == NULL || head->next == NULL) {
        return head;
    }
    for (size_t step = 1U;; step *= 2U) {
        struct fts_node *cur = head;
        struct fts_node *new_head = NULL;
        struct fts_node *new_tail = NULL;
        size_t merges = 0U;
        bool had_tail = false;

        while (cur != NULL) {
            struct fts_node *left = cur;
            struct fts_node *left_end = cur;

            for (size_t i = 1U; i < step && left_end->next != NULL; ++i) {
                left_end = left_end->next;
            }
            struct fts_node *right = left_end->next;

            left_end->next = NULL;
            if (right == NULL) {
                had_tail = true;
                if (new_tail == NULL) {
                    new_head = left;
                } else {
                    new_tail->next = left;
                }
                break;
            }
            struct fts_node *right_end = right;

            for (size_t i = 1U; i < step && right_end->next != NULL; ++i) {
                right_end = right_end->next;
            }
            cur = right_end->next;
            right_end->next = NULL;

            struct fts_node *merged_tail = NULL;
            struct fts_node *merged = fts_merge_lists(left, right, ftsp->compar, &merged_tail);

            if (new_tail == NULL) {
                new_head = merged;
            } else {
                new_tail->next = merged;
            }
            new_tail = merged_tail;
            ++merges;
        }
        head = new_head;
        if (merges == 0U || (merges == 1U && !had_tail)) {
            break;
        }
    }
    return head;
}

static bool fts_build_children(FTS *ftsp, struct fts_node *parent)
{
    DIR *dirp;
    struct dirent *dp;
    struct fts_node *head = NULL;
    struct fts_node **tail = &head;
    bool follow = (ftsp->options & FTS_LOGICAL) != 0;

    parent->children_built = true;
    parent->build_failed = false;
    parent->build_errno = 0;
    parent->build_err_info = 0;
    if ((ftsp->options & FTS_XDEV) != 0 && parent->ent->fts_dev != ftsp->root_dev) {
        return true;
    }
    dirp = opendir(parent->ent->fts_path);
    if (dirp == NULL) {
        parent->build_failed = true;
        parent->build_errno = errno;
        parent->build_err_info = FTS_DNR;
        return false;
    }
    while ((dp = readdir(dirp)) != NULL) {
        const char *name = dp->d_name;
        bool is_dot = (strcmp(name, ".") == 0 || strcmp(name, "..") == 0);
        char *child_path;
        FTSENT *ent;
        struct fts_node *child;

        if (is_dot && (ftsp->options & FTS_SEEDOT) == 0) {
            continue;
        }
        child_path = fts_join_path(parent->ent->fts_path, name);
        if (child_path == NULL) {
            (void)closedir(dirp);
            fts_free_tree(head);
            parent->build_failed = true;
            parent->build_errno = ENOMEM;
            parent->build_err_info = FTS_ERR;
            return false;
        }
        ent = fts_alloc_ent(
            child_path, name, (short)(parent->ent->fts_level + 1), parent->ent
        );
        free(child_path);
        if (ent == NULL) {
            (void)closedir(dirp);
            fts_free_tree(head);
            parent->build_failed = true;
            parent->build_errno = ENOMEM;
            parent->build_err_info = FTS_ERR;
            return false;
        }
        child = (struct fts_node *)calloc(1U, sizeof(struct fts_node));
        if (child == NULL) {
            fts_free_ent(ent);
            (void)closedir(dirp);
            fts_free_tree(head);
            parent->build_failed = true;
            parent->build_errno = ENOMEM;
            parent->build_err_info = FTS_ERR;
            return false;
        }
        child->ent = ent;
        child->parent = parent;
#if defined(DT_UNKNOWN) && defined(DT_DIR)
        if (
            (ftsp->options & FTS_NOSTAT) != 0
            && !follow
            && !is_dot
            && dp->d_type != DT_UNKNOWN
            && dp->d_type != DT_DIR
        ) {
            /* Honor d_type under FTS_NOSTAT to avoid O(N) lstat() IPCs in ls/rm -rf. */
            ent->fts_info = FTS_NSOK;
            ent->fts_ino = dp->d_ino;
            ent->fts_errno = 0;
            ent->fts_cycle = NULL;
        } else {
            fts_stat_node(ftsp, child, follow);
        }
#else
        fts_stat_node(ftsp, child, follow);
#endif
        *tail = child;
        tail = &child->next;
    }
    (void)closedir(dirp);
    parent->children = fts_sort_nodes(ftsp, head);
    return true;
}

static FTSENT *fts_link_live_list(struct fts_node *head)
{
    for (struct fts_node *n = head; n != NULL; n = n->next) {
        n->ent->fts_link = (n->next != NULL) ? n->next->ent : NULL;
    }
    return head != NULL ? head->ent : NULL;
}

static struct fts_node *fts_next_unskipped(struct fts_node *n)
{
    while (n != NULL && n->ent->fts_instr == FTS_SKIP) {
        n->ent->fts_instr = FTS_NOINSTR;
        n = n->next;
    }
    return n;
}

static FTSENT *fts_enter_node(FTS *ftsp, struct fts_node *node)
{
    ftsp->cur = node;
    if (
        node->ent->fts_instr == FTS_FOLLOW
        && (node->ent->fts_info == FTS_SL || node->ent->fts_info == FTS_SLNONE)
    ) {
        node->ent->fts_instr = FTS_NOINSTR;
        node->ent->fts_flags |= FTS_SYMFOLLOW;
        fts_stat_node(ftsp, node, true);
    }
    if (node->is_root && node->ent->fts_info == FTS_D) {
        ftsp->root_dev = node->ent->fts_dev;
    }
    node->visited_pre = true;
    return node->ent;
}

FTS *fts_open(
    char *const *path_argv,
    int options,
    int (*compar)(const FTSENT **, const FTSENT **)
)
{
    FTS *ftsp;
    struct fts_node *head = NULL;
    struct fts_node **tail = &head;
    bool follow;

    if (path_argv == NULL || (options & ~FTS_OPTIONMASK) != 0) {
        errno = EINVAL;
        return NULL;
    }
    if ((options & FTS_LOGICAL) != 0 && (options & FTS_PHYSICAL) != 0) {
        errno = EINVAL;
        return NULL;
    }
    if ((options & (FTS_LOGICAL | FTS_PHYSICAL)) == 0) {
        errno = EINVAL;
        return NULL;
    }
    ftsp = (FTS *)calloc(1U, sizeof(FTS));
    if (ftsp == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    ftsp->root_parent = fts_alloc_ent("", "", FTS_ROOTPARENTLEVEL, NULL);
    if (ftsp->root_parent == NULL) {
        free(ftsp);
        errno = ENOMEM;
        return NULL;
    }
    ftsp->options = options;
    ftsp->compar = compar;
    follow = (options & (FTS_LOGICAL | FTS_COMFOLLOW)) != 0;

    for (size_t i = 0U; path_argv[i] != NULL; ++i) {
        const char *p = path_argv[i];
        FTSENT *ent;
        struct fts_node *node;

        if (p[0] == '\0') {
            fts_free_tree(head);
            fts_free_ent(ftsp->root_parent);
            free(ftsp);
            errno = ENOENT;
            return NULL;
        }
        ent = fts_alloc_ent(p, p, FTS_ROOTLEVEL, ftsp->root_parent);
        if (ent == NULL) {
            fts_free_tree(head);
            fts_free_ent(ftsp->root_parent);
            free(ftsp);
            errno = ENOMEM;
            return NULL;
        }
        node = (struct fts_node *)calloc(1U, sizeof(struct fts_node));
        if (node == NULL) {
            fts_free_ent(ent);
            fts_free_tree(head);
            fts_free_ent(ftsp->root_parent);
            free(ftsp);
            errno = ENOMEM;
            return NULL;
        }
        node->ent = ent;
        node->is_root = true;
        fts_stat_node(ftsp, node, follow);
        *tail = node;
        tail = &node->next;
    }
    ftsp->root_head = fts_sort_nodes(ftsp, head);
    ftsp->cur = NULL;
    return ftsp;
}

FTSENT *fts_read(FTS *ftsp)
{
    struct fts_node *node;

    if (ftsp == NULL) {
        errno = EINVAL;
        return NULL;
    }

    if (ftsp->done) {
        errno = 0;
        return NULL;
    }
    if (ftsp->cur == NULL) {
        node = fts_next_unskipped(ftsp->root_head);
        if (node == NULL) {
            ftsp->done = true;
            errno = 0;
            return NULL;
        }
        return fts_enter_node(ftsp, node);
    }

    node = ftsp->cur;
    if (node->ent->fts_instr == FTS_AGAIN) {
        node->ent->fts_instr = FTS_NOINSTR;
        return node->ent;
    }
    if (
        node->ent->fts_instr == FTS_FOLLOW
        && (node->ent->fts_info == FTS_SL || node->ent->fts_info == FTS_SLNONE)
    ) {
        node->ent->fts_instr = FTS_NOINSTR;
        node->ent->fts_flags |= FTS_SYMFOLLOW;
        fts_stat_node(ftsp, node, true);
        return node->ent;
    }

    if (node->ent->fts_info == FTS_D && node->ent->fts_instr != FTS_SKIP) {
        if (!node->children_built) {
            (void)fts_build_children(ftsp, node);
        }
        if (node->build_failed) {
            node->ent->fts_errno = node->build_errno;
            node->ent->fts_info = node->build_err_info;
            return node->ent;
        }
        struct fts_node *first_child = fts_next_unskipped(node->children);

        if (first_child != NULL) {
            return fts_enter_node(ftsp, first_child);
        }
        fts_free_tree(node->children);
        node->children = NULL;
        node->ent->fts_info = FTS_DP;
        return node->ent;
    }

    /* Advance to next unskipped sibling, or finish parent directory (post-order FTS_DP). */
    for (;;) {
        struct fts_node *sib = fts_next_unskipped(node->next);

        if (sib != NULL) {
            return fts_enter_node(ftsp, sib);
        }
        if (node->parent == NULL) {
            ftsp->cur = NULL;
            ftsp->done = true;
            errno = 0;
            return NULL;
        }
        node = node->parent;
        fts_free_tree(node->children);
        node->children = NULL;
        node->ent->fts_info = FTS_DP;
        ftsp->cur = node;
        return node->ent;
    }
}

FTSENT *fts_children(FTS *ftsp, int instr)
{
    struct fts_node *cur;

    if (ftsp == NULL || (instr != 0 && instr != FTS_NAMEONLY)) {
        errno = EINVAL;
        return NULL;
    }
    cur = ftsp->cur;
    if (cur == NULL) {
        errno = 0;
        return fts_link_live_list(ftsp->root_head);
    }
    if (cur->ent->fts_info != FTS_D) {
        errno = 0;
        return NULL;
    }
    if (!cur->children_built) {
        (void)fts_build_children(ftsp, cur);
    }
    if (cur->build_failed) {
        errno = cur->build_errno;
        return NULL;
    }
    errno = 0;
    return fts_link_live_list(cur->children);
}

int fts_set(FTS *ftsp, FTSENT *f, int instr)
{
    if (
        ftsp == NULL
        || f == NULL
        || (instr != FTS_AGAIN && instr != FTS_FOLLOW && instr != FTS_NOINSTR && instr != FTS_SKIP)
    ) {
        errno = EINVAL;
        return -1;
    }
    f->fts_instr = (unsigned short)instr;
    return 0;
}

int fts_close(FTS *ftsp)
{
    if (ftsp == NULL) {
        errno = EINVAL;
        return -1;
    }
    fts_free_tree(ftsp->root_head);
    fts_free_ent(ftsp->root_parent);
    free(ftsp);
    return 0;
}
