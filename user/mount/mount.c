/* Standalone micros mount(8) / umount(8) over <sys/mount.h> (Milestone 22.2). */

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>

static bool next_field(const char **pp, char *out, size_t cap)
{
    const char *p = *pp;
    size_t n = 0U;

    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == '\0' || *p == '\n' || *p == '\r') {
        *pp = p;
        return false;
    }
    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
        if (n + 1U < cap) {
            out[n++] = *p;
        }
        ++p;
    }
    out[n] = '\0';
    *pp = p;
    return true;
}

static bool parse_options(
    const char *opts,
    unsigned long *flags_io,
    char *data_out,
    size_t data_cap,
    bool *noauto_out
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
        } else if (
            (strncmp(tok, "size=", 5U) == 0 && len > 5U)
            || strcmp(tok, "trans=virtio") == 0
            || strcmp(tok, "version=9p2000.L") == 0
        ) {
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

static bool read_bounded_line(FILE *fp, char *buf, size_t cap, bool *truncated_out)
{
    *truncated_out = false;
    if (fgets(buf, (int)cap, fp) == NULL) {
        return false;
    }
    if (strchr(buf, '\n') == NULL && !feof(fp)) {
        int ch = fgetc(fp);

        if (ch != EOF && ch != '\n') {
            *truncated_out = true;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {
            }
        }
    }
    return true;
}

static int mount_list_active(void)
{
    FILE *fp = fopen("/proc/mounts", "r");
    char line[512];
    int rc = 0;
    bool truncated = false;

    if (fp == NULL) {
        (void)fprintf(stderr, "mount: cannot open /proc/mounts: %s\n", strerror(errno));
        return 1;
    }
    while (read_bounded_line(fp, line, sizeof(line), &truncated)) {
        const char *p = line;
        char src[128];
        char tgt[128];
        char fstype[32];
        char opts[128];

        if (truncated) {
            (void)fprintf(
                stderr,
                "mount: /proc/mounts line exceeds %zu bytes\n",
                sizeof(line) - 1U
            );
            rc = 1;
            continue;
        }
        if (
            next_field(&p, src, sizeof(src))
            && next_field(&p, tgt, sizeof(tgt))
            && next_field(&p, fstype, sizeof(fstype))
            && next_field(&p, opts, sizeof(opts))
        ) {
            (void)printf("%s on %s type %s (%s)\n", src, tgt, fstype, opts);
        }
    }
    (void)fclose(fp);
    (void)fflush(stdout);
    return rc;
}

static bool target_is_mounted(const char *target)
{
    FILE *fp = fopen("/proc/mounts", "r");
    char line[512];
    bool found = false;
    bool truncated = false;

    if (fp == NULL) {
        return false;
    }
    while (read_bounded_line(fp, line, sizeof(line), &truncated)) {
        const char *p = line;
        char src[128];
        char tgt[128];

        if (truncated) {
            continue;
        }
        if (
            next_field(&p, src, sizeof(src))
            && next_field(&p, tgt, sizeof(tgt))
            && strcmp(tgt, target) == 0
        ) {
            found = true;
            break;
        }
    }
    (void)fclose(fp);
    return found;
}

static int mount_all_fstab(void)
{
    FILE *fp = fopen("/etc/fstab", "r");
    char line[512];
    int rc = 0;
    bool truncated = false;

    if (fp == NULL) {
        (void)fprintf(stderr, "mount: cannot open /etc/fstab: %s\n", strerror(errno));
        return 1;
    }
    while (read_bounded_line(fp, line, sizeof(line), &truncated)) {
        const char *p = line;
        char src[128];
        char tgt[128];
        char fstype[32];
        char opts[128];

        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p == '#') {
            continue;
        }
        if (truncated) {
            (void)fprintf(
                stderr,
                "mount: /etc/fstab line exceeds %zu bytes\n",
                sizeof(line) - 1U
            );
            rc = 1;
            continue;
        }
        if (*p == '\0' || *p == '\n' || *p == '\r') {
            continue;
        }
        if (
            !next_field(&p, src, sizeof(src))
            || !next_field(&p, tgt, sizeof(tgt))
            || !next_field(&p, fstype, sizeof(fstype))
        ) {
            continue;
        }
        if (!next_field(&p, opts, sizeof(opts))) {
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

        if (!parse_options(opts, &flags, data, sizeof(data), &noauto)) {
            rc = 1;
            continue;
        }
        if (noauto) {
            continue;
        }
        const char *fs_arg = (flags & MS_BIND) != 0UL ? "" : fstype;
        if (mount(src, tgt, fs_arg, flags, data[0] != '\0' ? data : NULL) != 0) {
            (void)fprintf(stderr, "mount: %s on %s: %s\n", src, tgt, strerror(errno));
            rc = 1;
        }
    }
    (void)fclose(fp);
    return rc;
}

static int run_mount(int argc, char **argv)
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
        if (strcmp(argv[i], "--bind") == 0 || strcmp(argv[i], "-B") == 0) {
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
            if (!parse_options(argv[++i], &flags, data, sizeof(data), NULL)) {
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

        if (mount("", target, fstype != NULL ? fstype : "", flags,
                  data[0] != '\0' ? data : NULL) != 0) {
            (void)fprintf(stderr, "mount: remount %s: %s\n", target, strerror(errno));
            return 1;
        }
        return 0;
    }
    if (npos != 2) {
        (void)fprintf(
            stderr,
            "usage: mount [-a] [-r] [-B|--bind] [-t type] [-o opts] source target\n"
        );
        return 1;
    }
    const char *source = argv[i];
    const char *target = argv[i + 1];
    const char *fs_arg = fstype != NULL ? fstype : "";

    if ((flags & (MS_BIND | MS_REMOUNT)) == 0UL && fs_arg[0] == '\0') {
        (void)fprintf(stderr, "mount: missing -t fstype\n");
        return 1;
    }
    if (mount(source, target, fs_arg, flags, data[0] != '\0' ? data : NULL) != 0) {
        (void)fprintf(stderr, "mount: %s on %s: %s\n", source, target, strerror(errno));
        return 1;
    }
    return 0;
}

static int run_umount(int argc, char **argv)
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
        if (umount2(argv[i], flags) != 0) {
            (void)fprintf(stderr, "umount: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

int main(int argc, char **argv)
{
    const char *prog = (argc > 0 && argv[0] != NULL) ? argv[0] : "mount";
    const char *slash = strrchr(prog, '/');

    if (slash != NULL) {
        prog = slash + 1;
    }
    if (strcmp(prog, "umount") == 0) {
        return run_umount(argc, argv);
    }
    return run_mount(argc, argv);
}
