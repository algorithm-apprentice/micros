#include "user/posix_dbg_utils/dbg_core.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    LDD_MAX_OBJECTS = 64,
    LDD_MAX_NEEDED = 32,
    LDD_PATH_MAX = 512,
};

struct ldd_dyn_meta {
    bool has_dynamic;
    bool has_interp;
    bool has_relro;
    bool bind_now;
    bool is_pie;
    bool has_rpath;
    bool has_runpath;
    bool has_soname;
    char interp[128];
    char soname[128];
    char rpath[LDD_PATH_MAX];
    char runpath[LDD_PATH_MAX];
    char needed[LDD_MAX_NEEDED][128];
    size_t needed_count;
};

struct ldd_visited {
    dev_t dev;
    ino_t ino;
    char path[LDD_PATH_MAX];
    char soname[128];
};

static bool ldd_vaddr_to_offset(const struct dbg_elf *elf, uint64_t va, uint64_t *off_out)
{
    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *p = &elf->phdrs[i];

        if (p->type != DBG_PT_LOAD || p->filesz == 0U
            || p->offset > elf->raw_len || p->filesz > elf->raw_len - p->offset) {
            continue;
        }
        if (va >= p->vaddr && va - p->vaddr < p->filesz) {
            *off_out = p->offset + (va - p->vaddr);
            return true;
        }
    }
    return false;
}

static bool ldd_read_dynstr(
    const struct dbg_elf *elf,
    uint64_t strtab_off,
    uint64_t strsz,
    uint64_t name_off,
    char *out,
    size_t out_cap
)
{
    if (name_off >= strsz || strtab_off > elf->raw_len || name_off >= elf->raw_len - strtab_off) {
        return false;
    }
    uint64_t pos = strtab_off + name_off;
    uint64_t rem_file = elf->raw_len - pos;
    uint64_t rem_str = strsz - name_off;
    size_t maxl = (size_t)(rem_str < rem_file ? rem_str : rem_file);
    const uint8_t *s = elf->raw + pos;
    const void *nul = memchr(s, '\0', maxl);

    if (nul == NULL) {
        return false;
    }
    size_t len = (size_t)((const uint8_t *)nul - s);
    if (len >= out_cap) {
        len = out_cap - 1U;
    }
    memcpy(out, s, len);
    out[len] = '\0';
    return true;
}

static __attribute__((noinline)) void ldd_parse_meta(const struct dbg_elf *elf, struct ldd_dyn_meta *m)
{
    uint64_t dyn_off = 0U;
    uint64_t dyn_sz = 0U;
    bool has_str = false;
    uint64_t str_va = 0U;
    uint64_t str_sz = 0U;
    uint64_t str_off = 0U;
    uint64_t needed_offs[LDD_MAX_NEEDED];
    size_t needed_n = 0U;
    uint64_t soname_off = 0U;
    uint64_t rpath_off = 0U;
    uint64_t runpath_off = 0U;

    memset(m, 0, sizeof(*m));
    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *p = &elf->phdrs[i];

        if (p->type == DBG_PT_DYNAMIC && p->offset <= elf->raw_len && p->filesz <= elf->raw_len - p->offset) {
            m->has_dynamic = true;
            dyn_off = p->offset;
            dyn_sz = p->filesz;
        } else if (p->type == DBG_PT_INTERP && p->filesz >= 2U
                   && p->offset <= elf->raw_len && p->filesz <= elf->raw_len - p->offset) {
            size_t len = (size_t)p->filesz - 1U;
            if (len >= sizeof(m->interp)) {
                len = sizeof(m->interp) - 1U;
            }
            memcpy(m->interp, elf->raw + p->offset, len);
            m->interp[len] = '\0';
            m->has_interp = true;
        } else if (p->type == DBG_PT_GNU_RELRO && p->memsz > 0U) {
            m->has_relro = true;
        }
    }
    if (!m->has_dynamic) {
        return;
    }
    for (uint64_t off = 0U; off + 16U <= dyn_sz; off += 16U) {
        uint64_t tag = dbg_r64(elf->raw + dyn_off + off);
        uint64_t val = dbg_r64(elf->raw + dyn_off + off + 8U);

        if (tag == 0U) {
            break;
        }
        switch (tag) {
        case 1U: /* DT_NEEDED */
            if (needed_n < LDD_MAX_NEEDED) {
                needed_offs[needed_n++] = val;
            }
            break;
        case 5U: /* DT_STRTAB */
            has_str = true;
            str_va = val;
            break;
        case 10U: /* DT_STRSZ */
            str_sz = val;
            break;
        case 14U: /* DT_SONAME */
            m->has_soname = true;
            soname_off = val;
            break;
        case 15U: /* DT_RPATH */
            m->has_rpath = true;
            rpath_off = val;
            break;
        case 24U: /* DT_BIND_NOW */
            m->bind_now = true;
            break;
        case 29U: /* DT_RUNPATH */
            m->has_runpath = true;
            runpath_off = val;
            break;
        case 30U: /* DT_FLAGS */
            if ((val & 0x8U) != 0U) {
                m->bind_now = true;
            }
            break;
        case 0x6ffffffbU: /* DT_FLAGS_1 */
            if ((val & 0x1U) != 0U) {
                m->bind_now = true;
            }
            if ((val & 0x08000000U) != 0U) {
                m->is_pie = true;
            }
            break;
        default:
            break;
        }
    }
    if (elf->type == DBG_ET_DYN && elf->entry != 0U) {
        m->is_pie = true;
    }
    if (!has_str || str_sz == 0U || !ldd_vaddr_to_offset(elf, str_va, &str_off)) {
        return;
    }
    if (m->has_soname) {
        (void)ldd_read_dynstr(elf, str_off, str_sz, soname_off, m->soname, sizeof(m->soname));
    }
    if (m->has_rpath) {
        (void)ldd_read_dynstr(elf, str_off, str_sz, rpath_off, m->rpath, sizeof(m->rpath));
    }
    if (m->has_runpath) {
        (void)ldd_read_dynstr(elf, str_off, str_sz, runpath_off, m->runpath, sizeof(m->runpath));
    }
    for (size_t i = 0U; i < needed_n; ++i) {
        if (ldd_read_dynstr(elf, str_off, str_sz, needed_offs[i],
                            m->needed[m->needed_count], sizeof(m->needed[0]))
            && m->needed[m->needed_count][0] != '\0') {
            ++m->needed_count;
        }
    }
}

static void ldd_extract_dir(const char *path, char *out, size_t cap)
{
    const char *sl = strrchr(path, '/');

    if (sl == NULL) {
        snprintf(out, cap, ".");
    } else if (sl == path) {
        snprintf(out, cap, "/");
    } else {
        size_t len = (size_t)(sl - path);
        if (len >= cap) {
            len = cap - 1U;
        }
        memcpy(out, path, len);
        out[len] = '\0';
    }
}

static bool ldd_expand_origin(
    const char *entry,
    size_t elen,
    const char *origin_dir,
    char *out,
    size_t cap
)
{
    size_t pos = 0U;
    size_t i = 0U;

    if (elen == 0U) {
        snprintf(out, cap, ".");
        return true;
    }
    while (i < elen) {
        size_t tok = 0U;

        if (entry[i] == '$') {
            if (i + 7U <= elen && memcmp(entry + i, "$ORIGIN", 7U) == 0
                && (i + 7U == elen || entry[i + 7U] == '/')) {
                tok = 7U;
            } else if (i + 9U <= elen && memcmp(entry + i, "${ORIGIN}", 9U) == 0) {
                tok = 9U;
            }
        }
        if (tok != 0U) {
            size_t olen = strlen(origin_dir);
            if (olen > cap - 1U - pos) {
                return false;
            }
            memcpy(out + pos, origin_dir, olen);
            pos += olen;
            i += tok;
            continue;
        }
        if (pos + 1U >= cap) {
            return false;
        }
        out[pos++] = entry[i++];
    }
    out[pos] = '\0';
    return pos > 0U;
}

static bool ldd_try_dir(const char *dir, const char *name, char *resolved, size_t cap)
{
    struct stat st;
    size_t dlen = strlen(dir);

    while (dlen > 1U && dir[dlen - 1U] == '/') {
        --dlen;
    }
    int n = snprintf(resolved, cap, "%.*s/%s", (int)dlen, dir, name);
    if (n <= 0 || (size_t)n >= cap) {
        return false;
    }
    return stat(resolved, &st) == 0 && S_ISREG(st.st_mode);
}

static bool ldd_try_colon_list(
    const char *list,
    const char *origin_dir,
    const char *name,
    char *resolved,
    size_t cap
)
{
    const char *p = list;
    char *dir;

    if (p == NULL || *p == '\0') {
        return false;
    }
    dir = (char *)malloc(LDD_PATH_MAX);
    if (dir == NULL) {
        return false;
    }
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t len = colon != NULL ? (size_t)(colon - p) : strlen(p);

        if (ldd_expand_origin(p, len, origin_dir, dir, LDD_PATH_MAX)
            && ldd_try_dir(dir, name, resolved, cap)) {
            free(dir);
            return true;
        }
        if (colon == NULL) {
            free(dir);
            return false;
        }
        p = colon + 1;
    }
}

static bool ldd_find_library(
    const char *name,
    const char *origin_dir,
    const struct ldd_dyn_meta *parent_meta,
    const char *env_ld_path,
    char *resolved,
    size_t cap
)
{
    struct stat st;

    if (strchr(name, '/') != NULL) {
        snprintf(resolved, cap, "%s", name);
        return stat(resolved, &st) == 0 && S_ISREG(st.st_mode);
    }
    if (parent_meta->has_rpath && !parent_meta->has_runpath
        && ldd_try_colon_list(parent_meta->rpath, origin_dir, name, resolved, cap)) {
        return true;
    }
    if (env_ld_path != NULL && env_ld_path[0] != '\0'
        && ldd_try_colon_list(env_ld_path, origin_dir, name, resolved, cap)) {
        return true;
    }
    if (parent_meta->has_runpath
        && ldd_try_colon_list(parent_meta->runpath, origin_dir, name, resolved, cap)) {
        return true;
    }
    if (origin_dir[0] != '\0' && ldd_try_dir(origin_dir, name, resolved, cap)) {
        return true;
    }
    static const char *const defaults[] = {"/lib", "/usr/lib"};
    for (size_t i = 0U; i < sizeof(defaults) / sizeof(defaults[0]); ++i) {
        if (ldd_try_dir(defaults[i], name, resolved, cap)) {
            return true;
        }
    }
    return false;
}

static bool ldd_already_visited(
    const struct ldd_visited *vis,
    size_t vis_count,
    dev_t dev,
    ino_t ino,
    const char *name
)
{
    for (size_t i = 0U; i < vis_count; ++i) {
        if (vis[i].dev == dev && vis[i].ino == ino) {
            return true;
        }
        if (name != NULL && vis[i].soname[0] != '\0' && strcmp(vis[i].soname, name) == 0) {
            return true;
        }
    }
    return false;
}

static void ldd_walk_deps(
    const char *obj_path,
    const struct ldd_dyn_meta *meta,
    const char *env_ld_path,
    struct ldd_visited *vis,
    size_t *vis_count,
    bool verbose,
    FILE *out,
    bool *any_missing
)
{
    char *origin_dir = (char *)malloc(LDD_PATH_MAX);
    char *resolved = (char *)malloc(LDD_PATH_MAX);

    if (origin_dir == NULL || resolved == NULL) {
        free(origin_dir);
        free(resolved);
        return;
    }
    ldd_extract_dir(obj_path, origin_dir, LDD_PATH_MAX);
    for (size_t i = 0U; i < meta->needed_count; ++i) {
        const char *dep = meta->needed[i];
        struct stat st;

        if (strchr(dep, '/') == NULL) {
            bool soname_seen = false;
            for (size_t k = 0U; k < *vis_count; ++k) {
                if (vis[k].soname[0] != '\0' && strcmp(vis[k].soname, dep) == 0) {
                    soname_seen = true;
                    break;
                }
            }
            if (soname_seen) {
                continue;
            }
        }
        if (!ldd_find_library(dep, origin_dir, meta, env_ld_path, resolved, LDD_PATH_MAX)
            || stat(resolved, &st) != 0) {
            fprintf(out, "\t%s => not found\n", dep);
            *any_missing = true;
            continue;
        }
        if (ldd_already_visited(vis, *vis_count, st.st_dev, st.st_ino, dep)) {
            continue;
        }
        struct dbg_elf *dep_elf = (struct dbg_elf *)calloc(1U, sizeof(*dep_elf));
        struct ldd_dyn_meta *dep_meta = (struct ldd_dyn_meta *)calloc(1U, sizeof(*dep_meta));
        if (dep_elf == NULL || dep_meta == NULL) {
            free(dep_elf);
            free(dep_meta);
            continue;
        }
        bool loaded = dbg_elf_load(resolved, dep_elf);

        if (loaded) {
            ldd_parse_meta(dep_elf, dep_meta);
        }
        bool recorded = (*vis_count < LDD_MAX_OBJECTS);
        if (recorded) {
            vis[*vis_count].dev = st.st_dev;
            vis[*vis_count].ino = st.st_ino;
            snprintf(vis[*vis_count].path, sizeof(vis[*vis_count].path), "%s", resolved);
            snprintf(vis[*vis_count].soname, sizeof(vis[*vis_count].soname), "%s",
                     dep_meta->has_soname ? dep_meta->soname : dep);
            ++(*vis_count);
        }
        fprintf(out, "\t%s => %s", dep, resolved);
        if (verbose) {
            fprintf(out, " [%s%s]",
                    dep_meta->has_relro ? (dep_meta->bind_now ? "FULL-RELRO" : "PARTIAL-RELRO") : "NO-RELRO",
                    dep_meta->has_runpath ? ", RUNPATH" : (dep_meta->has_rpath ? ", RPATH" : ""));
        }
        fprintf(out, "\n");
        if (loaded) {
            if (recorded) {
                ldd_walk_deps(resolved, dep_meta, env_ld_path, vis, vis_count, verbose, out, any_missing);
            }
            dbg_elf_free(dep_elf);
        }
        free(dep_elf);
        free(dep_meta);
    }
    free(origin_dir);
    free(resolved);
}

int dbg_ldd_run(int argc, char **argv, FILE *out_stream, FILE *err_stream)
{
    bool verbose = false;
    int first_file = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "--") == 0) {
                first_file = i + 1;
                break;
            }
            if (strcmp(a, "-v") == 0 || strcmp(a, "--verbose") == 0) {
                verbose = true;
                continue;
            }
            if (strcmp(a, "-r") == 0 || strcmp(a, "-d") == 0 || strcmp(a, "-u") == 0) {
                continue;
            }
            fprintf(err_stream, "ldd: unknown option '%s'\n", a);
            return 2;
        }
        first_file = i;
        break;
    }
    if (first_file >= argc) {
        fprintf(err_stream, "usage: ldd [-v] <file...>\n");
        return 2;
    }

    const char *env_ld_path = getenv("LD_LIBRARY_PATH");
    int rc = 0;

    for (int i = first_file; i < argc; ++i) {
        const char *path = argv[i];
        struct dbg_elf *elf;
        struct ldd_dyn_meta *meta;
        struct stat st;

        if (argc - first_file > 1) {
            fprintf(out_stream, "%s:\n", path);
        }
        elf = (struct dbg_elf *)calloc(1U, sizeof(*elf));
        meta = (struct ldd_dyn_meta *)calloc(1U, sizeof(*meta));
        if (elf == NULL || meta == NULL) {
            free(elf);
            free(meta);
            fprintf(err_stream, "ldd: out of memory\n");
            return 1;
        }
        if (!dbg_elf_load(path, elf)) {
            free(elf);
            free(meta);
            fprintf(err_stream, "ldd: %s: not a valid ELF64 file\n", path);
            rc = 1;
            continue;
        }
        ldd_parse_meta(elf, meta);
        if (!meta->has_dynamic) {
            fprintf(out_stream, "\tnot a dynamic executable\n");
            free(meta);
            dbg_elf_free(elf);
            free(elf);
            continue;
        }

        struct ldd_visited *vis = (struct ldd_visited *)calloc(LDD_MAX_OBJECTS, sizeof(*vis));
        size_t vis_count = 0U;
        bool any_missing = false;

        if (vis == NULL) {
            free(meta);
            dbg_elf_free(elf);
            free(elf);
            fprintf(err_stream, "ldd: out of memory\n");
            return 1;
        }
        if (stat(path, &st) == 0) {
            vis[0].dev = st.st_dev;
            vis[0].ino = st.st_ino;
            snprintf(vis[0].path, sizeof(vis[0].path), "%s", path);
            snprintf(vis[0].soname, sizeof(vis[0].soname), "%s", meta->soname);
            vis_count = 1U;
        }

        if (verbose) {
            fprintf(out_stream, "\t# type=%s relro=%s bind_now=%s",
                    meta->is_pie ? "PIE" : (elf->type == DBG_ET_DYN ? "SHARED" : "EXEC"),
                    meta->has_relro ? "yes" : "no",
                    meta->bind_now ? "yes" : "no");
            if (meta->has_soname) {
                fprintf(out_stream, " soname=%s", meta->soname);
            }
            if (meta->has_runpath) {
                fprintf(out_stream, " runpath=%s", meta->runpath);
            } else if (meta->has_rpath) {
                fprintf(out_stream, " rpath=%s", meta->rpath);
            }
            fprintf(out_stream, "\n");
        }

        ldd_walk_deps(path, meta, env_ld_path, vis, &vis_count, verbose, out_stream, &any_missing);
        if (meta->has_interp) {
            if (stat(meta->interp, &st) == 0 && S_ISREG(st.st_mode)) {
                fprintf(out_stream, "\t%s => %s\n", meta->interp, meta->interp);
            } else {
                fprintf(out_stream, "\t%s => not found\n", meta->interp);
                any_missing = true;
            }
        }
        if (any_missing) {
            rc = 1;
        }
        free(vis);
        free(meta);
        dbg_elf_free(elf);
        free(elf);
    }
    return rc;
}

int dbg_cmd_ldd(int argc, char **argv)
{
    return dbg_ldd_run(argc, argv, stdout, stderr);
}
