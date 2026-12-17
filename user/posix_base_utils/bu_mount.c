#include "user/posix_base_utils/bu_core.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>

#ifdef MICROS_HOST_TEST
static int (*g_bu_mount_fn)(
    const char *source, const char *target, const char *fstype,
    unsigned long flags, const void *data
) = mount;
static int (*g_bu_umount2_fn)(const char *target, int flags) = umount2;
static const char *g_bu_proc_mounts_path = "/proc/mounts";
static const char *g_bu_fstab_path = "/etc/fstab";

void bu_mount_test_set_hooks(
    int (*mount_fn)(const char *, const char *, const char *, unsigned long, const void *),
    int (*umount2_fn)(const char *, int),
    const char *proc_mounts_path,
    const char *fstab_path
)
{
    g_bu_mount_fn = mount_fn != NULL ? mount_fn : mount;
    g_bu_umount2_fn = umount2_fn != NULL ? umount2_fn : umount2;
    g_bu_proc_mounts_path = proc_mounts_path != NULL ? proc_mounts_path : "/proc/mounts";
    g_bu_fstab_path = fstab_path != NULL ? fstab_path : "/etc/fstab";
}
#define BU_DO_MOUNT(s, t, fs, fl, d) g_bu_mount_fn((s), (t), (fs), (fl), (d))
#define BU_DO_UMOUNT2(t, fl) g_bu_umount2_fn((t), (fl))
#define BU_PROC_MOUNTS_PATH g_bu_proc_mounts_path
#define BU_FSTAB_PATH g_bu_fstab_path
#else
#define BU_DO_MOUNT(s, t, fs, fl, d) mount((s), (t), (fs), (fl), (d))
#define BU_DO_UMOUNT2(t, fl) umount2((t), (fl))
#define BU_PROC_MOUNTS_PATH "/proc/mounts"
#define BU_FSTAB_PATH "/etc/fstab"
#endif

static bool bu_mount_parse_options_ex(
    const char *opts, unsigned long *flags_io, char *data_out, size_t data_cap, bool *noauto_out
)
{
    if (noauto_out != NULL) {
        *noauto_out = false;
    }
    if (opts == NULL || *opts == '\0') {
        return true;
    }
    const char *p = opts;
    while (*p != '\0') {
        const char *comma = strchr(p, ',');
        size_t len = comma != NULL ? (size_t)(comma - p) : strlen(p);
        char tok[64];

        if (len == 0U) {
            if (comma == NULL) {
                break;
            }
            p = comma + 1;
            continue;
        }
        if (len >= sizeof(tok)) {
            (void)fprintf(stderr, "mount: option too long\n");
            return false;
        }
        memcpy(tok, p, len);
        tok[len] = '\0';

        if (strcmp(tok, "ro") == 0) {
            *flags_io |= MS_RDONLY;
        } else if (strcmp(tok, "rw") == 0) {
            *flags_io &= ~MS_RDONLY;
        } else if (strcmp(tok, "nosuid") == 0) {
            *flags_io |= MS_NOSUID;
        } else if (strcmp(tok, "suid") == 0) {
            *flags_io &= ~MS_NOSUID;
        } else if (strcmp(tok, "nodev") == 0) {
            *flags_io |= MS_NODEV;
        } else if (strcmp(tok, "dev") == 0) {
            *flags_io &= ~MS_NODEV;
        } else if (strcmp(tok, "noexec") == 0) {
            *flags_io |= MS_NOEXEC;
        } else if (strcmp(tok, "exec") == 0) {
            *flags_io &= ~MS_NOEXEC;
        } else if (strcmp(tok, "remount") == 0) {
            *flags_io |= MS_REMOUNT;
        } else if (strcmp(tok, "bind") == 0) {
            *flags_io |= MS_BIND;
        } else if (strcmp(tok, "defaults") == 0) {
            *flags_io &= ~(MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC);
        } else if (strcmp(tok, "auto") == 0) {
            if (noauto_out != NULL) {
                *noauto_out = false;
            }
        } else if (strcmp(tok, "noauto") == 0) {
            if (noauto_out != NULL) {
                *noauto_out = true;
            }
        } else if ((strncmp(tok, "size=", 5U) == 0 && len > 5U)
                   || strcmp(tok, "trans=virtio") == 0
                   || strcmp(tok, "version=9p2000.L") == 0) {
            if (data_out != NULL && data_cap > 0U) {
                size_t cur = strlen(data_out);
                size_t need = (cur > 0U ? 1U : 0U) + len + 1U;
                if (cur + need > data_cap) {
                    (void)fprintf(stderr, "mount: mount options exceed limit\n");
                    return false;
                }
                if (cur > 0U) {
                    data_out[cur++] = ',';
                }
                memcpy(data_out + cur, tok, len + 1U);
            }
        } else {
            (void)fprintf(stderr, "mount: unknown option '%s'\n", tok);
            return false;
        }

        if (comma == NULL) {
            break;
        }
        p = comma + 1;
    }
    return true;
}

bool bu_mount_parse_options(
    const char *opts, unsigned long *flags_io, char *data_out, size_t data_cap
)
{
    return bu_mount_parse_options_ex(opts, flags_io, data_out, data_cap, NULL);
}

static __attribute__((noinline)) int mount_list_active(void)
{
    FILE *fp = fopen(BU_PROC_MOUNTS_PATH, "r");
    char *line = NULL;
    size_t cap = 0U;

    if (fp == NULL) {
        (void)fprintf(stderr, "mount: cannot open %s: %s\n", BU_PROC_MOUNTS_PATH, strerror(errno));
        return 1;
    }
    while (bu_read_line(fp, &line, &cap, NULL) > 0) {
        const char *p = line;
        char src[128];
        char tgt[128];
        char fstype[32];
        char opts[128];

        if (bu_next_field(&p, src, sizeof(src))
            && bu_next_field(&p, tgt, sizeof(tgt))
            && bu_next_field(&p, fstype, sizeof(fstype))
            && bu_next_field(&p, opts, sizeof(opts))) {
            (void)printf("%s on %s type %s (%s)\n", src, tgt, fstype, opts);
        }
    }
    free(line);
    (void)fclose(fp);
    (void)fflush(stdout);
    return 0;
}

static __attribute__((noinline)) bool target_is_mounted(const char *target)
{
    FILE *fp = fopen(BU_PROC_MOUNTS_PATH, "r");
    char *line = NULL;
    size_t cap = 0U;
    bool found = false;

    if (fp == NULL) {
        return false;
    }
    while (bu_read_line(fp, &line, &cap, NULL) > 0) {
        const char *p = line;
        char src[128];
        char tgt[128];

        if (bu_next_field(&p, src, sizeof(src))
            && bu_next_field(&p, tgt, sizeof(tgt))
            && strcmp(tgt, target) == 0) {
            found = true;
            break;
        }
    }
    free(line);
    (void)fclose(fp);
    return found;
}

static __attribute__((noinline)) int mount_all_fstab(void)
{
    FILE *fp = fopen(BU_FSTAB_PATH, "r");
    char *line = NULL;
    size_t cap = 0U;
    int rc = 0;

    if (fp == NULL) {
        (void)fprintf(stderr, "mount: cannot open %s: %s\n", BU_FSTAB_PATH, strerror(errno));
        return 1;
    }
    while (bu_read_line(fp, &line, &cap, NULL) > 0) {
        const char *p = line;
        char src[128];
        char tgt[128];
        char fstype[32];
        char opts[128];

        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p == '\0' || *p == '\n' || *p == '#') {
            continue;
        }
        if (!bu_next_field(&p, src, sizeof(src))
            || !bu_next_field(&p, tgt, sizeof(tgt))
            || !bu_next_field(&p, fstype, sizeof(fstype))) {
            continue;
        }
        if (!bu_next_field(&p, opts, sizeof(opts))) {
            strcpy(opts, "defaults");
        }
        if (strcmp(tgt, "/") == 0 || strcmp(fstype, "devfs") == 0 || strcmp(fstype, "proc") == 0) {
            continue;
        }
        if (target_is_mounted(tgt)) {
            continue;
        }
        unsigned long flags = 0UL;
        char data[64] = {0};
        bool noauto = false;
        if (!bu_mount_parse_options_ex(opts, &flags, data, sizeof(data), &noauto)) {
            rc = 1;
            continue;
        }
        if (noauto) {
            continue;
        }
        const char *fs_arg = (flags & MS_BIND) != 0UL ? "" : fstype;
        if (BU_DO_MOUNT(src, tgt, fs_arg, flags, data[0] != '\0' ? data : NULL) != 0) {
            (void)fprintf(stderr, "mount: %s on %s: %s\n", src, tgt, strerror(errno));
            rc = 1;
        }
    }
    free(line);
    (void)fclose(fp);
    return rc;
}

int bu_cmd_mount(int argc, char **argv)
{
    bool opt_all = false;
    const char *fstype = NULL;
    unsigned long flags = 0UL;
    char data[64] = {0};
    int i = 1;

    if (argc == 1) {
        return mount_list_active();
    }
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--bind") == 0) {
            flags |= MS_BIND;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "-a") == 0) {
            opt_all = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "-r") == 0) {
            flags |= MS_RDONLY;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "-B") == 0) {
            flags |= MS_BIND;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "-t") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "mount: -t requires an argument\n");
                return 1;
            }
            fstype = argv[++i];
            ++i;
            continue;
        }
        if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "mount: -o requires an argument\n");
                return 1;
            }
            if (!bu_mount_parse_options(argv[++i], &flags, data, sizeof(data))) {
                return 1;
            }
            ++i;
            continue;
        }
        (void)fprintf(stderr, "mount: unknown flag '%s'\n", argv[i]);
        return 1;
    }
    if (opt_all) {
        if (i != argc) {
            (void)fprintf(stderr, "mount: -a takes no operands\n");
            return 1;
        }
        return mount_all_fstab();
    }
    int npos = argc - i;
    if ((flags & MS_REMOUNT) != 0UL && npos == 1) {
        const char *target = argv[i];
        if (BU_DO_MOUNT("", target, fstype != NULL ? fstype : "", flags,
                        data[0] != '\0' ? data : NULL) != 0) {
            (void)fprintf(stderr, "mount: remount %s: %s\n", target, strerror(errno));
            return 1;
        }
        return 0;
    }
    if (npos != 2) {
        (void)fprintf(stderr, "usage: mount [-a] [-r] [-B|--bind] [-t type] [-o opts] source target\n");
        return 1;
    }
    const char *source = argv[i];
    const char *target = argv[i + 1];
    const char *fs_arg = fstype != NULL ? fstype : ((flags & MS_BIND) != 0UL ? "" : "");
    if ((flags & (MS_BIND | MS_REMOUNT)) == 0UL && (fs_arg == NULL || fs_arg[0] == '\0')) {
        (void)fprintf(stderr, "mount: missing -t fstype\n");
        return 1;
    }
    if (BU_DO_MOUNT(source, target, fs_arg, flags, data[0] != '\0' ? data : NULL) != 0) {
        (void)fprintf(stderr, "mount: %s on %s: %s\n", source, target, strerror(errno));
        return 1;
    }
    return 0;
}

int bu_cmd_umount(int argc, char **argv)
{
    int flags = 0;
    int i = 1;
    int rc = 0;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "-f") == 0) {
            flags |= MNT_FORCE;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "-l") == 0) {
            flags |= MNT_DETACH;
            ++i;
            continue;
        }
        (void)fprintf(stderr, "umount: unknown flag '%s'\n", argv[i]);
        return 1;
    }
    if (i >= argc) {
        (void)fprintf(stderr, "usage: umount [-f] [-l] target...\n");
        return 1;
    }
    for (; i < argc; ++i) {
        if (BU_DO_UMOUNT2(argv[i], flags) != 0) {
            (void)fprintf(stderr, "umount: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}
