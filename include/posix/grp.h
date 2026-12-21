#ifndef _MICROS_POSIX_GRP_H
#define _MICROS_POSIX_GRP_H

#include <stddef.h>
#include <sys/types.h>

struct group {
    char *gr_name;
    char *gr_passwd;
    gid_t gr_gid;
    char **gr_mem;
};

struct group *getgrnam(const char *name);
struct group *getgrgid(gid_t gid);
int getgrnam_r(
    const char *name,
    struct group *grp,
    char *buffer,
    size_t bufsize,
    struct group **result
);
int getgrgid_r(
    gid_t gid,
    struct group *grp,
    char *buffer,
    size_t bufsize,
    struct group **result
);
struct group *getgrent(void);
void setgrent(void);
void endgrent(void);
const char *group_from_gid(gid_t gid, int nogroup);
int gid_from_group(const char *name, gid_t *gid);
int getgrouplist(const char *user, gid_t group, gid_t *groups, int *ngroups);

#endif
