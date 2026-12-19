#ifndef MICROS_LIB_POSIX_SPAWN_CORE_H
#define MICROS_LIB_POSIX_SPAWN_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    SPAWN_FLAG_RESETIDS = 0x01,
    SPAWN_FLAG_SETPGROUP = 0x02,
    SPAWN_FLAG_SETSIGDEF = 0x04,
    SPAWN_FLAG_SETSIGMASK = 0x08,
    SPAWN_FLAG_SETSID = 0x10,
    SPAWN_FLAG_DEFINED_MASK =
        SPAWN_FLAG_RESETIDS
        | SPAWN_FLAG_SETPGROUP
        | SPAWN_FLAG_SETSIGDEF
        | SPAWN_FLAG_SETSIGMASK
        | SPAWN_FLAG_SETSID,
};

enum spawn_action_kind {
    SPAWN_ACT_NONE = 0,
    SPAWN_ACT_CLOSE = 1,
    SPAWN_ACT_DUP2 = 2,
    SPAWN_ACT_OPEN = 3,
    SPAWN_ACT_CHDIR = 4,
    SPAWN_ACT_FCHDIR = 5,
};

struct spawn_action_entry {
    enum spawn_action_kind kind;
    int fd;
    int newfd;
    int oflag;
    uint32_t mode;
    char *path;
};

struct spawn_actions_core {
    size_t count;
    size_t capacity;
    struct spawn_action_entry *actions;
};

struct spawn_attr_core {
    short flags;
    int64_t pgroup;
    uint64_t sigdefault;
    uint64_t sigmask;
};

int spawn_attr_init(struct spawn_attr_core *attr);
int spawn_attr_destroy(struct spawn_attr_core *attr);
int spawn_attr_getflags(const struct spawn_attr_core *attr, short *flags_out);
int spawn_attr_setflags(struct spawn_attr_core *attr, short flags);
int spawn_attr_getpgroup(const struct spawn_attr_core *attr, int64_t *pgroup_out);
int spawn_attr_setpgroup(struct spawn_attr_core *attr, int64_t pgroup);
int spawn_attr_getsigdefault(
    const struct spawn_attr_core *attr,
    uint64_t *sigdefault_out
);
int spawn_attr_setsigdefault(struct spawn_attr_core *attr, uint64_t sigdefault);
int spawn_attr_getsigmask(
    const struct spawn_attr_core *attr,
    uint64_t *sigmask_out
);
int spawn_attr_setsigmask(struct spawn_attr_core *attr, uint64_t sigmask);

int spawn_actions_init(struct spawn_actions_core *fa);
int spawn_actions_destroy(struct spawn_actions_core *fa);
int spawn_actions_addclose(
    struct spawn_actions_core *fa,
    int fd,
    int max_fd
);
int spawn_actions_adddup2(
    struct spawn_actions_core *fa,
    int fd,
    int newfd,
    int max_fd
);
int spawn_actions_addopen(
    struct spawn_actions_core *fa,
    int fd,
    const char *path,
    int oflag,
    uint32_t mode,
    int max_fd
);
int spawn_actions_addchdir(
    struct spawn_actions_core *fa,
    const char *path
);
int spawn_actions_addfchdir(
    struct spawn_actions_core *fa,
    int fd,
    int max_fd
);

bool spawn_actions_references_fd(
    const struct spawn_actions_core *fa,
    int fd
);

bool spawn_format_path_candidate(
    const char *dir,
    size_t dir_len,
    const char *file,
    char *out,
    size_t out_size
);

#endif
