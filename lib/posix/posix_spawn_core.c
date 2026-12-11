#include "lib/posix/posix_spawn_core.h"
#include "lib/posix/posix_core.h"

#include <stdlib.h>
#include <string.h>

enum {
    SPN_INITIAL_CAP = 8,
    SPN_MAX_ACTIONS = 256,
};

int micros_spawn_attr_init(struct micros_spawn_attr_core *attr)
{
    if (attr == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    memset(attr, 0, sizeof(*attr));
    return 0;
}

int micros_spawn_attr_destroy(struct micros_spawn_attr_core *attr)
{
    if (attr == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    memset(attr, 0, sizeof(*attr));
    return 0;
}

int micros_spawn_attr_getflags(const struct micros_spawn_attr_core *attr, short *flags_out)
{
    if (attr == NULL || flags_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    *flags_out = attr->flags;
    return 0;
}

int micros_spawn_attr_setflags(struct micros_spawn_attr_core *attr, short flags)
{
    if (attr == NULL || ((unsigned int)(unsigned short)flags & ~(unsigned int)MICROS_SPAWN_FLAG_DEFINED_MASK) != 0U) {
        return MICROS_POSIX_EINVAL;
    }
    attr->flags = flags;
    return 0;
}

int micros_spawn_attr_getpgroup(const struct micros_spawn_attr_core *attr, int64_t *pgroup_out)
{
    if (attr == NULL || pgroup_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    *pgroup_out = attr->pgroup;
    return 0;
}

int micros_spawn_attr_setpgroup(struct micros_spawn_attr_core *attr, int64_t pgroup)
{
    if (attr == NULL || pgroup < 0) {
        return MICROS_POSIX_EINVAL;
    }
    attr->pgroup = pgroup;
    return 0;
}

int micros_spawn_attr_getsigdefault(
    const struct micros_spawn_attr_core *attr,
    uint64_t *sigdefault_out
)
{
    if (attr == NULL || sigdefault_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    *sigdefault_out = attr->sigdefault;
    return 0;
}

int micros_spawn_attr_setsigdefault(struct micros_spawn_attr_core *attr, uint64_t sigdefault)
{
    if (attr == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    attr->sigdefault = sigdefault;
    return 0;
}

int micros_spawn_attr_getsigmask(
    const struct micros_spawn_attr_core *attr,
    uint64_t *sigmask_out
)
{
    if (attr == NULL || sigmask_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    *sigmask_out = attr->sigmask;
    return 0;
}

int micros_spawn_attr_setsigmask(struct micros_spawn_attr_core *attr, uint64_t sigmask)
{
    if (attr == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    attr->sigmask = sigmask;
    return 0;
}

int micros_spawn_actions_init(struct micros_spawn_actions_core *fa)
{
    if (fa == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    fa->count = 0U;
    fa->capacity = 0U;
    fa->actions = NULL;
    return 0;
}

int micros_spawn_actions_destroy(struct micros_spawn_actions_core *fa)
{
    if (fa == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    for (size_t i = 0; i < fa->count; ++i) {
        free(fa->actions[i].path);
        fa->actions[i].path = NULL;
    }
    free(fa->actions);
    fa->actions = NULL;
    fa->count = 0U;
    fa->capacity = 0U;
    return 0;
}

static int spn_append_slot(
    struct micros_spawn_actions_core *fa,
    struct micros_spawn_action_entry **slot_out
)
{
    if (fa->count >= SPN_MAX_ACTIONS) {
        return MICROS_POSIX_ENOMEM;
    }
    if (fa->count >= fa->capacity) {
        size_t new_cap = fa->capacity == 0U ? (size_t)SPN_INITIAL_CAP : fa->capacity * 2U;
        struct micros_spawn_action_entry *grown;

        if (new_cap > SPN_MAX_ACTIONS) {
            new_cap = SPN_MAX_ACTIONS;
        }
        grown = (struct micros_spawn_action_entry *)realloc(
            fa->actions, new_cap * sizeof(*grown)
        );
        if (grown == NULL) {
            return MICROS_POSIX_ENOMEM;
        }
        fa->actions = grown;
        fa->capacity = new_cap;
    }
    *slot_out = &fa->actions[fa->count];
    memset(*slot_out, 0, sizeof(**slot_out));
    return 0;
}

static char *spn_dup_string(const char *s)
{
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1U);

    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len + 1U);
    return copy;
}

int micros_spawn_actions_addclose(
    struct micros_spawn_actions_core *fa,
    int fd,
    int max_fd
)
{
    struct micros_spawn_action_entry *slot = NULL;
    int rc;

    if (fa == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    if (fd < 0 || (max_fd > 0 && fd >= max_fd)) {
        return MICROS_POSIX_EBADF;
    }
    rc = spn_append_slot(fa, &slot);
    if (rc != 0) {
        return rc;
    }
    slot->kind = MICROS_SPAWN_ACT_CLOSE;
    slot->fd = fd;
    ++fa->count;
    return 0;
}

int micros_spawn_actions_adddup2(
    struct micros_spawn_actions_core *fa,
    int fd,
    int newfd,
    int max_fd
)
{
    struct micros_spawn_action_entry *slot = NULL;
    int rc;

    if (fa == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    if (fd < 0 || newfd < 0 || (max_fd > 0 && (fd >= max_fd || newfd >= max_fd))) {
        return MICROS_POSIX_EBADF;
    }
    rc = spn_append_slot(fa, &slot);
    if (rc != 0) {
        return rc;
    }
    slot->kind = MICROS_SPAWN_ACT_DUP2;
    slot->fd = fd;
    slot->newfd = newfd;
    ++fa->count;
    return 0;
}

int micros_spawn_actions_addopen(
    struct micros_spawn_actions_core *fa,
    int fd,
    const char *path,
    int oflag,
    uint32_t mode,
    int max_fd
)
{
    struct micros_spawn_action_entry *slot = NULL;
    char *copy;
    int rc;

    if (fa == NULL || path == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    if (fd < 0 || (max_fd > 0 && fd >= max_fd)) {
        return MICROS_POSIX_EBADF;
    }
    copy = spn_dup_string(path);
    if (copy == NULL) {
        return MICROS_POSIX_ENOMEM;
    }
    rc = spn_append_slot(fa, &slot);
    if (rc != 0) {
        free(copy);
        return rc;
    }
    slot->kind = MICROS_SPAWN_ACT_OPEN;
    slot->fd = fd;
    slot->oflag = oflag;
    slot->mode = mode;
    slot->path = copy;
    ++fa->count;
    return 0;
}

int micros_spawn_actions_addchdir(
    struct micros_spawn_actions_core *fa,
    const char *path
)
{
    struct micros_spawn_action_entry *slot = NULL;
    char *copy;
    int rc;

    if (fa == NULL || path == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    copy = spn_dup_string(path);
    if (copy == NULL) {
        return MICROS_POSIX_ENOMEM;
    }
    rc = spn_append_slot(fa, &slot);
    if (rc != 0) {
        free(copy);
        return rc;
    }
    slot->kind = MICROS_SPAWN_ACT_CHDIR;
    slot->path = copy;
    ++fa->count;
    return 0;
}

int micros_spawn_actions_addfchdir(
    struct micros_spawn_actions_core *fa,
    int fd,
    int max_fd
)
{
    struct micros_spawn_action_entry *slot = NULL;
    int rc;

    if (fa == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    if (fd < 0 || (max_fd > 0 && fd >= max_fd)) {
        return MICROS_POSIX_EBADF;
    }
    rc = spn_append_slot(fa, &slot);
    if (rc != 0) {
        return rc;
    }
    slot->kind = MICROS_SPAWN_ACT_FCHDIR;
    slot->fd = fd;
    ++fa->count;
    return 0;
}

bool micros_spawn_actions_references_fd(
    const struct micros_spawn_actions_core *fa,
    int fd
)
{
    if (fa == NULL || fd < 0) {
        return false;
    }
    for (size_t i = 0; i < fa->count; ++i) {
        const struct micros_spawn_action_entry *a = &fa->actions[i];

        if (
            a->kind == MICROS_SPAWN_ACT_CLOSE
            || a->kind == MICROS_SPAWN_ACT_OPEN
            || a->kind == MICROS_SPAWN_ACT_FCHDIR
        ) {
            if (a->fd == fd) {
                return true;
            }
        } else if (a->kind == MICROS_SPAWN_ACT_DUP2) {
            if (a->fd == fd || a->newfd == fd) {
                return true;
            }
        }
    }
    return false;
}

bool micros_spawn_format_path_candidate(
    const char *dir,
    size_t dir_len,
    const char *file,
    char *out,
    size_t out_size
)
{
    size_t file_len;
    size_t pos = 0U;

    if (file == NULL || file[0] == '\0' || out == NULL || out_size < 2U) {
        return false;
    }
    file_len = strlen(file);
    if (dir == NULL || dir_len == 0U) {
        out[pos++] = '.';
    } else {
        if (dir_len >= out_size) {
            return false;
        }
        memcpy(out, dir, dir_len);
        pos = dir_len;
    }
    if (pos > 0U && out[pos - 1U] != '/') {
        if (pos + 1U >= out_size) {
            return false;
        }
        out[pos++] = '/';
    }
    if (file_len >= out_size - pos) {
        return false;
    }
    memcpy(out + pos, file, file_len + 1U);
    return true;
}
