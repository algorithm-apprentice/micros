#ifndef _MICROS_POSIX_PWD_H
#define _MICROS_POSIX_PWD_H

#include <stddef.h>
#include <sys/types.h>

struct passwd {
    char *pw_name;
    char *pw_passwd;
    uid_t pw_uid;
    gid_t pw_gid;
    char *pw_gecos;
    char *pw_dir;
    char *pw_shell;
};

struct passwd *getpwnam(const char *name);
struct passwd *getpwuid(uid_t uid);
int getpwnam_r(
    const char *name,
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
);
int getpwuid_r(
    uid_t uid,
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
);
struct passwd *getpwent(void);
int getpwent_r(
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
);
void setpwent(void);
void endpwent(void);
const char *user_from_uid(uid_t uid, int nouser);
int uid_from_user(const char *name, uid_t *uid);

#endif
