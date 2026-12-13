#ifndef _MICROS_POSIX_DLFCN_H
#define _MICROS_POSIX_DLFCN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RTLD_LAZY 0x0001
#define RTLD_NOW 0x0002
#define RTLD_LOCAL 0x0000
#define RTLD_GLOBAL 0x0100

#define RTLD_NEXT ((void *)(-1))
#define RTLD_DEFAULT ((void *)0)

typedef struct {
    const char *dli_fname;
    void *dli_fbase;
    const char *dli_sname;
    void *dli_saddr;
} Dl_info_t;

void *dlopen(const char *file, int mode);
void *dlsym(void *restrict handle, const char *restrict name);
int dlclose(void *handle);
char *dlerror(void);
int dladdr(const void *restrict addr, Dl_info_t *restrict dlip);

struct micros_dl_host_export {
    const char *name;
    uintptr_t addr;
};

struct micros_dl_exec_opts {
    const char *target_path;
    int target_fd;
    const char *library_path;
    bool secure_mode;
    bool list_only;
    bool verify_only;
};

void micros_dl_register_host_exports(
    const struct micros_dl_host_export *entries,
    size_t count
);

int micros_dl_exec_pie(
    const struct micros_dl_exec_opts *opts,
    int prog_argc,
    char **prog_argv
);

#endif
