#ifndef MICROS_LIB_POSIX_SPAWN_CORE_H
#define MICROS_LIB_POSIX_SPAWN_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_SPAWN_FLAG_RESETIDS = 0x01,
    MICROS_SPAWN_FLAG_SETPGROUP = 0x02,
    MICROS_SPAWN_FLAG_SETSIGDEF = 0x04,
    MICROS_SPAWN_FLAG_SETSIGMASK = 0x08,
    MICROS_SPAWN_FLAG_SETSID = 0x10,
    MICROS_SPAWN_FLAG_DEFINED_MASK =
        MICROS_SPAWN_FLAG_RESETIDS
        | MICROS_SPAWN_FLAG_SETPGROUP
        | MICROS_SPAWN_FLAG_SETSIGDEF
        | MICROS_SPAWN_FLAG_SETSIGMASK
        | MICROS_SPAWN_FLAG_SETSID,
};

enum micros_spawn_action_kind {
    MICROS_SPAWN_ACT_NONE = 0,
    MICROS_SPAWN_ACT_CLOSE = 1,
    MICROS_SPAWN_ACT_DUP2 = 2,
    MICROS_SPAWN_ACT_OPEN = 3,
    MICROS_SPAWN_ACT_CHDIR = 4,
    MICROS_SPAWN_ACT_FCHDIR = 5,
};

struct micros_spawn_action_entry {
    enum micros_spawn_action_kind kind;
    int fd;
    int newfd;
    int oflag;
    uint32_t mode;
    char *path;
};

struct micros_spawn_actions_core {
    size_t count;
    size_t capacity;
    struct micros_spawn_action_entry *actions;
};

struct micros_spawn_attr_core {
    short flags;
    int64_t pgroup;
    uint64_t sigdefault;
    uint64_t sigmask;
};

int micros_spawn_attr_init(struct micros_spawn_attr_core *attr);
int micros_spawn_attr_destroy(struct micros_spawn_attr_core *attr);
int micros_spawn_attr_getflags(const struct micros_spawn_attr_core *attr, short *flags_out);
int micros_spawn_attr_setflags(struct micros_spawn_attr_core *attr, short flags);
int micros_spawn_attr_getpgroup(const struct micros_spawn_attr_core *attr, int64_t *pgroup_out);
int micros_spawn_attr_setpgroup(struct micros_spawn_attr_core *attr, int64_t pgroup);
int micros_spawn_attr_getsigdefault(
    const struct micros_spawn_attr_core *attr,
    uint64_t *sigdefault_out
);
int micros_spawn_attr_setsigdefault(struct micros_spawn_attr_core *attr, uint64_t sigdefault);
int micros_spawn_attr_getsigmask(
    const struct micros_spawn_attr_core *attr,
    uint64_t *sigmask_out
);
int micros_spawn_attr_setsigmask(struct micros_spawn_attr_core *attr, uint64_t sigmask);

int micros_spawn_actions_init(struct micros_spawn_actions_core *fa);
int micros_spawn_actions_destroy(struct micros_spawn_actions_core *fa);
int micros_spawn_actions_addclose(
    struct micros_spawn_actions_core *fa,
    int fd,
    int max_fd
);
int micros_spawn_actions_adddup2(
    struct micros_spawn_actions_core *fa,
    int fd,
    int newfd,
    int max_fd
);
int micros_spawn_actions_addopen(
    struct micros_spawn_actions_core *fa,
    int fd,
    const char *path,
    int oflag,
    uint32_t mode,
    int max_fd
);
int micros_spawn_actions_addchdir(
    struct micros_spawn_actions_core *fa,
    const char *path
);
int micros_spawn_actions_addfchdir(
    struct micros_spawn_actions_core *fa,
    int fd,
    int max_fd
);

bool micros_spawn_actions_references_fd(
    const struct micros_spawn_actions_core *fa,
    int fd
);

bool micros_spawn_format_path_candidate(
    const char *dir,
    size_t dir_len,
    const char *file,
    char *out,
    size_t out_size
);

#endif
