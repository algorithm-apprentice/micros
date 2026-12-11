#include "user/posix_auth_utils/au_core.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t next_free_gid(const struct au_gr_tab *gr)
{
    uint32_t g = 1000U;

    for (;;) {
        bool used = false;
        for (size_t i = 0U; i < gr->count; ++i) {
            if (gr->items[i].gid == g) { used = true; break; }
        }
        if (!used) return g;
        ++g;
    }
}

static uint32_t next_free_uid(const struct au_pw_tab *pw)
{
    uint32_t u = 1000U;

    for (;;) {
        bool used = false;
        for (size_t i = 0U; i < pw->count; ++i) {
            if (pw->items[i].uid == u) { used = true; break; }
        }
        if (!used) return u;
        ++u;
    }
}

/* ---------- groupadd ---------- */

int au_cmd_groupadd(int argc, char **argv)
{
    bool has_gid = false;
    uint32_t gid = 0U;
    const char *gname = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-g") == 0) {
            if (i + 1 >= argc || !au_parse_u32(argv[i + 1], &gid)) {
                (void)fprintf(stderr, "groupadd: invalid -g gid\n");
                return 1;
            }
            has_gid = true;
            ++i;
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "groupadd: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (gname == NULL) {
            gname = argv[i];
        } else {
            (void)fprintf(stderr, "usage: groupadd [-g gid] group\n");
            return 1;
        }
    }
    if (au_real_uid() != 0U || au_eff_uid() != 0U) {
        (void)fprintf(stderr, "groupadd: permission denied\n");
        return 1;
    }
    if (gname == NULL || !au_valid_name(gname)) {
        (void)fprintf(stderr, "groupadd: invalid group name\n");
        return 1;
    }

    struct au_gr_tab gr = {0};

    if (!au_gr_load(&gr)) {
        (void)fprintf(stderr, "groupadd: cannot read group database\n");
        return 1;
    }
    if (au_gr_find_name(&gr, gname) != NULL) {
        (void)fprintf(stderr, "groupadd: group '%s' already exists\n", gname);
        au_gr_free(&gr);
        return 1;
    }
    if (!has_gid) {
        gid = next_free_gid(&gr);
    } else if (au_gr_find_gid(&gr, gid) != NULL) {
        (void)fprintf(stderr, "groupadd: gid %u already exists\n", (unsigned)gid);
        au_gr_free(&gr);
        return 1;
    }
    int rc = 0;

    if (!au_gr_add(&gr, gname, gid, "") || !au_gr_save(&gr)) {
        (void)fprintf(stderr, "groupadd: failed updating group database\n");
        rc = 1;
    }
    au_gr_free(&gr);
    return rc;
}

/* ---------- useradd ---------- */

int au_cmd_useradd(int argc, char **argv)
{
    bool has_uid = false;
    uint32_t uid = 0U;
    const char *gid_arg = NULL;
    const char *supp_arg = NULL;
    const char *home_arg = NULL;
    const char *shell_arg = "/bin/sh";
    const char *gecos_arg = NULL;
    bool create_home = false;
    const char *uname = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-u") == 0) {
            if (i + 1 >= argc || !au_parse_u32(argv[i + 1], &uid)) {
                (void)fprintf(stderr, "useradd: invalid -u uid\n");
                return 1;
            }
            has_uid = true;
            ++i;
        } else if (strcmp(argv[i], "-g") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "useradd: -g requires argument\n"); return 1; }
            gid_arg = argv[++i];
        } else if (strcmp(argv[i], "-G") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "useradd: -G requires argument\n"); return 1; }
            supp_arg = argv[++i];
        } else if (strcmp(argv[i], "-d") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "useradd: -d requires argument\n"); return 1; }
            home_arg = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "useradd: -s requires argument\n"); return 1; }
            shell_arg = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "useradd: -c requires argument\n"); return 1; }
            gecos_arg = argv[++i];
        } else if (strcmp(argv[i], "-m") == 0) {
            create_home = true;
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "useradd: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (uname == NULL) {
            uname = argv[i];
        } else {
            (void)fprintf(stderr, "usage: useradd [-u uid] [-g group] [-G groups] [-d home] [-s shell] [-c gecos] [-m] user\n");
            return 1;
        }
    }
    if (au_real_uid() != 0U || au_eff_uid() != 0U) {
        (void)fprintf(stderr, "useradd: permission denied\n");
        return 1;
    }
    if (uname == NULL || !au_valid_name(uname)) {
        (void)fprintf(stderr, "useradd: invalid user name\n");
        return 1;
    }
    char default_home[AU_NAME_MAX + 16];
    (void)snprintf(default_home, sizeof(default_home), "/home/%s", uname);
    const char *home = home_arg != NULL ? home_arg : default_home;
    const char *gecos = gecos_arg != NULL ? gecos_arg : uname;

    if (!au_valid_abs_path(home) || !au_valid_abs_path(shell_arg) || !au_valid_field(gecos)) {
        (void)fprintf(stderr, "useradd: invalid home, shell, or gecos field\n");
        return 1;
    }

    struct au_pw_tab pw = {0};
    struct au_sp_tab sp = {0};
    struct au_gr_tab gr = {0};
    int rc = 1;

    if (!au_pw_load(&pw) || !au_sp_load(&sp, true) || !au_gr_load(&gr)) {
        (void)fprintf(stderr, "useradd: cannot read account databases\n");
        goto cleanup;
    }
    if (au_pw_find_name(&pw, uname) != NULL) {
        (void)fprintf(stderr, "useradd: user '%s' already exists\n", uname);
        goto cleanup;
    }
    if (!has_uid) {
        uid = next_free_uid(&pw);
    } else if (au_pw_find_uid(&pw, uid) != NULL) {
        (void)fprintf(stderr, "useradd: uid %u already exists\n", (unsigned)uid);
        goto cleanup;
    }

    uint32_t gid = 0U;
    bool gr_dirty = false;

    if (gid_arg != NULL) {
        if (au_parse_u32(gid_arg, &gid)) {
            if (au_gr_find_gid(&gr, gid) == NULL) {
                (void)fprintf(stderr, "useradd: gid %u does not exist\n", (unsigned)gid);
                goto cleanup;
            }
        } else {
            struct au_gr_rec *g = au_gr_find_name(&gr, gid_arg);
            if (g == NULL) {
                (void)fprintf(stderr, "useradd: group '%s' does not exist\n", gid_arg);
                goto cleanup;
            }
            gid = g->gid;
        }
    } else {
        struct au_gr_rec *g = au_gr_find_name(&gr, uname);
        if (g != NULL) {
            gid = g->gid;
        } else {
            gid = next_free_gid(&gr);
            if (!au_gr_add(&gr, uname, gid, "")) {
                goto cleanup;
            }
            gr_dirty = true;
        }
    }

    if (supp_arg != NULL && supp_arg[0] != '\0') {
        const char *p = supp_arg;
        while (*p != '\0') {
            const char *cm = strchr(p, ',');
            size_t len = cm != NULL ? (size_t)(cm - p) : strlen(p);
            if (len == 0U || len > AU_NAME_MAX) {
                (void)fprintf(stderr, "useradd: invalid supplementary group list\n");
                goto cleanup;
            }
            char gn[AU_NAME_MAX + 1];
            memcpy(gn, p, len);
            gn[len] = '\0';
            struct au_gr_rec *sg = au_gr_find_name(&gr, gn);
            if (sg == NULL) {
                (void)fprintf(stderr, "useradd: supplementary group '%s' does not exist\n", gn);
                goto cleanup;
            }
            if (!au_gr_member_add(sg, uname)) goto cleanup;
            gr_dirty = true;
            p = cm != NULL ? (cm + 1) : (p + len);
        }
    }

    if (!au_pw_add(&pw, uname, "x", uid, gid, gecos, home, shell_arg)
        || !au_sp_set(&sp, uname, "!")) {
        (void)fprintf(stderr, "useradd: out of memory\n");
        goto cleanup;
    }
    if ((gr_dirty && !au_gr_save(&gr)) || !au_sp_save(&sp) || !au_pw_save(&pw)) {
        (void)fprintf(stderr, "useradd: failed saving account databases\n");
        goto cleanup;
    }

    if (create_home) {
        if (mkdir(home, 0755) != 0 && errno != EEXIST) {
            (void)fprintf(stderr, "useradd: cannot create home '%s': %s\n", home, strerror(errno));
            goto cleanup;
        }
#ifndef MICROS_HOST_TEST
        if (chown(home, (uid_t)uid, (gid_t)gid) != 0) {
            (void)fprintf(stderr, "useradd: warning: chown '%s': %s\n", home, strerror(errno));
        }
#endif
    }
    rc = 0;

cleanup:
    au_gr_free(&gr);
    au_sp_free(&sp);
    au_pw_free(&pw);
    return rc;
}

/* ---------- userdel ---------- */

static bool safe_to_remove_home(const char *path)
{
    if (path == NULL || path[0] != '/' || strcmp(path, "/") == 0) return false;
    static const char *const protected_dirs[] = {
        "/bin", "/sbin", "/etc", "/dev", "/proc", "/tmp", "/lib", "/usr", "/persist", "/home"
    };
    for (size_t i = 0U; i < sizeof(protected_dirs) / sizeof(protected_dirs[0]); ++i) {
        if (strcmp(path, protected_dirs[i]) == 0) return false;
    }
    return true;
}

static bool rm_tree(const char *path, int depth)
{
    if (depth > 16) return false;
    struct stat st;

    if (lstat(path, &st) != 0) {
        return errno == ENOENT;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path) == 0;
    }
    DIR *d = opendir(path);

    if (d == NULL) return false;
    bool ok = true;
    struct dirent *ent;

    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        size_t plen = strlen(path);
        size_t nlen = strlen(ent->d_name);
        char *child = (char *)malloc(plen + 1U + nlen + 1U);

        if (child == NULL) { ok = false; break; }
        memcpy(child, path, plen);
        child[plen] = '/';
        memcpy(child + plen + 1U, ent->d_name, nlen + 1U);
        if (!rm_tree(child, depth + 1)) ok = false;
        free(child);
    }
    (void)closedir(d);
    if (ok && rmdir(path) != 0) ok = false;
    return ok;
}

int au_cmd_userdel(int argc, char **argv)
{
    bool remove_home = false;
    const char *uname = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-r") == 0) remove_home = true;
        else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "userdel: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (uname == NULL) {
            uname = argv[i];
        } else {
            (void)fprintf(stderr, "usage: userdel [-r] user\n");
            return 1;
        }
    }
    if (au_real_uid() != 0U || au_eff_uid() != 0U) {
        (void)fprintf(stderr, "userdel: permission denied\n");
        return 1;
    }
    if (uname == NULL || !au_valid_name(uname)) {
        (void)fprintf(stderr, "userdel: invalid user name\n");
        return 1;
    }

    struct au_pw_tab pw = {0};
    struct au_sp_tab sp = {0};
    struct au_gr_tab gr = {0};
    int rc = 1;
    char *home_copy = NULL;

    if (!au_pw_load(&pw) || !au_sp_load(&sp, true) || !au_gr_load(&gr)) {
        (void)fprintf(stderr, "userdel: cannot read account databases\n");
        goto cleanup;
    }
    size_t pidx = SIZE_MAX;

    for (size_t i = 0U; i < pw.count; ++i) {
        if (strcmp(pw.items[i].name, uname) == 0) {
            pidx = i;
            break;
        }
    }
    if (pidx == SIZE_MAX) {
        (void)fprintf(stderr, "userdel: unknown user '%s'\n", uname);
        goto cleanup;
    }
    if (pw.items[pidx].uid == 0U || strcmp(uname, "root") == 0) {
        (void)fprintf(stderr, "userdel: refusing to delete root account\n");
        goto cleanup;
    }
    home_copy = strdup(pw.items[pidx].dir);

    /* Remove from passwd. */
    free(pw.items[pidx].name); free(pw.items[pidx].passwd);
    free(pw.items[pidx].gecos); free(pw.items[pidx].dir); free(pw.items[pidx].shell);
    for (size_t i = pidx + 1U; i < pw.count; ++i) pw.items[i - 1U] = pw.items[i];
    --pw.count;

    /* Remove from shadow if present. */
    size_t sw = 0U;
    for (size_t i = 0U; i < sp.count; ++i) {
        if (strcmp(sp.items[i].name, uname) == 0) {
            au_zero_mem(sp.items[i].hash, strlen(sp.items[i].hash));
            free(sp.items[i].name); free(sp.items[i].hash); free(sp.items[i].rest);
        } else {
            sp.items[sw++] = sp.items[i];
        }
    }
    sp.count = sw;

    /* Remove from supplementary group memberships. */
    bool gr_dirty = false;
    for (size_t i = 0U; i < gr.count; ++i) {
        if (au_gr_has_member(&gr.items[i], uname)) {
            if (!au_gr_member_remove(&gr.items[i], uname)) goto cleanup;
            gr_dirty = true;
        }
    }

    if (!au_pw_save(&pw) || !au_sp_save(&sp) || (gr_dirty && !au_gr_save(&gr))) {
        (void)fprintf(stderr, "userdel: failed saving account databases\n");
        goto cleanup;
    }
    if (remove_home && home_copy != NULL && safe_to_remove_home(home_copy)) {
        if (!rm_tree(home_copy, 0)) {
            (void)fprintf(stderr, "userdel: warning: failed removing '%s'\n", home_copy);
            goto cleanup;
        }
    }
    rc = 0;

cleanup:
    free(home_copy);
    au_gr_free(&gr);
    au_sp_free(&sp);
    au_pw_free(&pw);
    return rc;
}
