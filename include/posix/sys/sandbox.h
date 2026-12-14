#ifndef _MICROS_POSIX_SYS_SANDBOX_H
#define _MICROS_POSIX_SYS_SANDBOX_H

#ifdef __cplusplus
extern "C" {
#endif

#define PR_SET_NO_NEW_PRIVS 38
#define PR_GET_NO_NEW_PRIVS 39

#define UNVEIL_PERSIST_EXEC 0x2U

int pledge(const char *promises, const char *execpromises);
int unveil(const char *path, const char *permissions);
int unveil_flags(const char *path, const char *permissions, unsigned int flags);
int prctl(int option, ...);
int micros_set_no_new_privs(void);
int micros_get_no_new_privs(void);

#ifdef __cplusplus
}
#endif

#endif
