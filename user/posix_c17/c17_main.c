#include "user/posix_c17/c17_core.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool ends_with(const char *s, const char *suf)
{
    size_t sl = strlen(s);
    size_t fl = strlen(suf);
    return sl >= fl && strcmp(s + sl - fl, suf) == 0;
}

static char *replace_ext(const char *path, const char *new_ext)
{
    const char *sl = strrchr(path, '/');
    const char *base = sl != NULL ? (sl + 1) : path;
    const char *dot = strrchr(base, '.');
    size_t stem_len = dot != NULL ? (size_t)(dot - base) : strlen(base);
    size_t el = strlen(new_ext);
    char *out = (char *)malloc(stem_len + el + 1U);

    if (out == NULL) return NULL;
    memcpy(out, base, stem_len);
    memcpy(out + stem_len, new_ext, el + 1U);
    return out;
}

static bool objs_define_global(const struct c17_obj *objs, size_t count, const char *name)
{
    for (size_t i = 0U; i < count; ++i) {
        for (size_t s = 0U; s < objs[i].sym_count; ++s) {
            if (objs[i].syms[s].section != C17_SEC_UNDEF
                && objs[i].syms[s].binding == C17_BIND_GLOBAL
                && objs[i].syms[s].name != NULL
                && strcmp(objs[i].syms[s].name, name) == 0) {
                return true;
            }
        }
    }
    return false;
}

enum c17_in_kind {
    C17_IN_FILE = 0,
    C17_IN_LIB = 1,
};

struct c17_in_item {
    enum c17_in_kind kind;
    const char *arg;
};

static bool objs_push_slot(struct c17_obj **objs_io, size_t *cap_io, size_t idx)
{
    if (idx < *cap_io) {
        return true;
    }
    size_t ncap = *cap_io == 0U ? 16U : (*cap_io * 2U);

    while (ncap <= idx) {
        ncap *= 2U;
    }
    struct c17_obj *no = (struct c17_obj *)realloc(*objs_io, ncap * sizeof(*no));

    if (no == NULL) {
        return false;
    }
    memset(no + *cap_io, 0, (ncap - *cap_io) * sizeof(*no));
    *objs_io = no;
    *cap_io = ncap;
    return true;
}

static uint8_t *find_lib_in_dirs(
    const char *lib,
    const char *ext,
    const char *const *dirs,
    size_t dir_count,
    size_t *sz_out,
    char *found_path,
    size_t found_cap
)
{
    for (size_t i = 0U; i < dir_count; ++i) {
        struct c17_buf p = {0};

        if (!c17_buf_puts(&p, dirs[i])
            || !c17_buf_puts(&p, "/lib")
            || !c17_buf_puts(&p, lib)
            || !c17_buf_puts(&p, ext)) {
            c17_buf_free(&p);
            return NULL;
        }
        uint8_t *raw = c17_read_file((const char *)p.data, sz_out);

        if (raw != NULL) {
            if (found_path != NULL && found_cap > 0U) {
                (void)snprintf(found_path, found_cap, "%s", (const char *)p.data);
            }
            c17_buf_free(&p);
            return raw;
        }
        c17_buf_free(&p);
    }
    return NULL;
}

static bool extract_so_soname(
    const uint8_t *raw,
    size_t sz,
    const char *fallback_path,
    char *out,
    size_t cap
)
{
    if (sz < 64U || raw[0] != 0x7fU || raw[1] != 'E' || raw[2] != 'L' || raw[3] != 'F'
        || raw[4] != 2U || raw[5] != 1U || raw[6] != 1U) {
        return false;
    }
    uint16_t e_type = (uint16_t)((uint16_t)raw[16] | ((uint16_t)raw[17] << 8));
    uint16_t e_mach = (uint16_t)((uint16_t)raw[18] | ((uint16_t)raw[19] << 8));
    if (e_type != 3U || e_mach != 243U) {
        return false;
    }
    uint64_t phoff = c17_read_u64(raw + 32U);
    uint16_t phent = (uint16_t)((uint16_t)raw[54] | ((uint16_t)raw[55] << 8));
    uint16_t phnum = (uint16_t)((uint16_t)raw[56] | ((uint16_t)raw[57] << 8));
    bool has_dyn = false;
    uint64_t dyn_off = 0U, dyn_sz = 0U;

    if (phent >= 56U && phnum <= 64U && phoff <= sz && (uint64_t)phent * phnum <= sz - phoff) {
        for (uint16_t i = 0; i < phnum; ++i) {
            const uint8_t *ph = raw + phoff + (size_t)i * phent;
            if (c17_read_u32(ph) == 2U) { /* PT_DYNAMIC */
                dyn_off = c17_read_u64(ph + 8U);
                dyn_sz = c17_read_u64(ph + 32U);
                if (dyn_off <= sz && dyn_sz <= sz - dyn_off) {
                    has_dyn = true;
                }
                break;
            }
        }
    }
    if (has_dyn) {
        bool has_str = false, has_so = false;
        uint64_t str_va = 0U, str_sz = 0U, so_off = 0U;

        for (uint64_t off = 0U; off + 16U <= dyn_sz; off += 16U) {
            uint64_t tag = c17_read_u64(raw + dyn_off + off);
            uint64_t val = c17_read_u64(raw + dyn_off + off + 8U);
            if (tag == 0U) break;
            if (tag == 5U) { has_str = true; str_va = val; }
            else if (tag == 10U) { str_sz = val; }
            else if (tag == 14U) { has_so = true; so_off = val; }
        }
        if (has_str && has_so && so_off < str_sz) {
            for (uint16_t i = 0; i < phnum; ++i) {
                const uint8_t *ph = raw + phoff + (size_t)i * phent;
                if (c17_read_u32(ph) != 1U) continue;
                uint64_t p_off = c17_read_u64(ph + 8U);
                uint64_t p_va = c17_read_u64(ph + 16U);
                uint64_t p_fsz = c17_read_u64(ph + 32U);
                if (p_off <= sz && p_fsz <= sz - p_off
                    && str_va >= p_va && str_va - p_va < p_fsz && so_off < p_fsz - (str_va - p_va)) {
                    uint64_t fpos = p_off + (str_va - p_va) + so_off;
                    uint64_t rem_file = sz - fpos;
                    uint64_t rem_str = str_sz - so_off;
                    size_t maxl = (size_t)(rem_str < rem_file ? rem_str : rem_file);
                    const void *nul = memchr(raw + fpos, '\0', maxl);
                    if (nul != NULL) {
                        size_t slen = (size_t)((const uint8_t *)nul - (raw + fpos));
                        if (slen > 0U && slen < cap) {
                            memcpy(out, raw + fpos, slen + 1U);
                            return true;
                        }
                    }
                    break;
                }
            }
        }
    }
    const char *base = strrchr(fallback_path, '/');
    base = base != NULL ? (base + 1) : fallback_path;
    (void)snprintf(out, cap, "%s", base);
    return out[0] != '\0';
}

static bool add_needed_unique(char ***list_io, size_t *count_io, size_t *cap_io, const char *name)
{
    for (size_t i = 0U; i < *count_io; ++i) {
        if (strcmp((*list_io)[i], name) == 0) {
            return true;
        }
    }
    if (*count_io >= *cap_io) {
        size_t nc = *cap_io == 0U ? 8U : (*cap_io * 2U);
        char **nl = (char **)realloc(*list_io, nc * sizeof(*nl));
        if (nl == NULL) return false;
        *list_io = nl;
        *cap_io = nc;
    }
    char *copy = c17_strdup(name);
    if (copy == NULL) return false;
    (*list_io)[(*count_io)++] = copy;
    return true;
}

static bool append_runpath(struct c17_buf *rp, const char *dir)
{
    if (dir == NULL || dir[0] == '\0') {
        return true;
    }
    if (rp->len > 0U && !c17_buf_putc(rp, ':')) {
        return false;
    }
    return c17_buf_puts(rp, dir);
}

static __attribute__((noinline)) bool parse_wl_option(
    const char *opt,
    struct c17_buf *runpath_buf,
    char **soname_io,
    bool *mode_pie,
    bool *mode_no_pie,
    bool *mode_static,
    bool *use_rpath
)
{
    const char *p = opt;

    while (*p != '\0') {
        const char *comma = strchr(p, ',');
        size_t len = comma != NULL ? (size_t)(comma - p) : strlen(p);
        char tok[256];
        char val[256];

        if (len == 0U || len >= sizeof(tok)) {
            return false;
        }
        memcpy(tok, p, len);
        tok[len] = '\0';
        p = comma != NULL ? (comma + 1) : (p + len);

        if (strcmp(tok, "-rpath") == 0) {
            if (*p == '\0') return false;
            const char *c2 = strchr(p, ',');
            size_t l2 = c2 != NULL ? (size_t)(c2 - p) : strlen(p);
            if (l2 == 0U || l2 >= sizeof(val)) return false;
            memcpy(val, p, l2);
            val[l2] = '\0';
            if (!append_runpath(runpath_buf, val)) return false;
            p = c2 != NULL ? (c2 + 1) : (p + l2);
            continue;
        }
        if (strncmp(tok, "-rpath=", 7U) == 0) {
            if (!append_runpath(runpath_buf, tok + 7)) return false;
            continue;
        }
        if (strcmp(tok, "-soname") == 0) {
            if (*p == '\0') return false;
            const char *c2 = strchr(p, ',');
            size_t l2 = c2 != NULL ? (size_t)(c2 - p) : strlen(p);
            if (l2 == 0U || l2 >= sizeof(val)) return false;
            memcpy(val, p, l2);
            val[l2] = '\0';
            free(*soname_io);
            *soname_io = c17_strdup(val);
            if (*soname_io == NULL) return false;
            p = c2 != NULL ? (c2 + 1) : (p + l2);
            continue;
        }
        if (strncmp(tok, "-soname=", 8U) == 0) {
            free(*soname_io);
            *soname_io = c17_strdup(tok + 8);
            if (*soname_io == NULL) return false;
            continue;
        }
        if (strcmp(tok, "-pie") == 0) {
            *mode_pie = true;
            *mode_no_pie = false;
            *mode_static = false;
            continue;
        }
        if (strcmp(tok, "-z") == 0) {
            if (*p == '\0') return false;
            const char *c2 = strchr(p, ',');
            size_t l2 = c2 != NULL ? (size_t)(c2 - p) : strlen(p);
            if (l2 == 0U) return false;
            p = c2 != NULL ? (c2 + 1) : (p + l2);
            continue;
        }
        if (strcmp(tok, "--as-needed") == 0 || strcmp(tok, "--no-as-needed") == 0
            || strcmp(tok, "--enable-new-dtags") == 0) {
            continue;
        }
        if (strcmp(tok, "--disable-new-dtags") == 0) {
            *use_rpath = true;
            continue;
        }
        return false;
    }
    return true;
}

static bool is_builtin_sys_lib(const char *lib)
{
    return strcmp(lib, "c") == 0
        || strcmp(lib, "m") == 0
        || strcmp(lib, "pthread") == 0
        || strcmp(lib, "dl") == 0
        || strcmp(lib, "rt") == 0;
}

static __attribute__((noinline)) int try_link_shared_flag(
    const char *lib,
    const char *const *lib_dirs,
    size_t lib_dir_count,
    char ***needed_libs,
    size_t *needed_count,
    size_t *needed_cap
)
{
    static const char *const default_dirs[] = {"/lib", "/usr/lib"};
    char found_so[256];
    char sn[128];
    size_t asz = 0U;
    uint8_t *so_raw = find_lib_in_dirs(
        lib, ".so", lib_dirs, lib_dir_count, &asz, found_so, sizeof(found_so)
    );

    if (so_raw == NULL && !is_builtin_sys_lib(lib)) {
        so_raw = find_lib_in_dirs(
            lib, ".so", default_dirs, 2U, &asz, found_so, sizeof(found_so)
        );
    }
    if (so_raw == NULL) {
        return 0; /* not found; fall back to .a */
    }
    bool ok_so = extract_so_soname(so_raw, asz, found_so, sn, sizeof(sn));
    free(so_raw);
    if (!ok_so || !add_needed_unique(needed_libs, needed_count, needed_cap, sn)) {
        (void)fprintf(stderr, "c17: invalid shared library '%s'\n", found_so);
        return -1;
    }
    return 1;
}

static __attribute__((noinline)) bool record_direct_so(
    const char *path,
    const uint8_t *raw,
    size_t sz,
    char ***needed_libs,
    size_t *needed_count,
    size_t *needed_cap
)
{
    char sn[128];

    if (!extract_so_soname(raw, sz, path, sn, sizeof(sn))
        || !add_needed_unique(needed_libs, needed_count, needed_cap, sn)) {
        (void)fprintf(stderr, "c17: invalid shared library '%s'\n", path);
        return false;
    }
    return true;
}

int c17_cmd_main(int argc, char **argv)
{
    bool mode_E = false;
    bool mode_S = false;
    bool mode_c = false;
    bool mode_shared = false;
    bool mode_pie = false;
    bool mode_no_pie = false;
    bool mode_static = false;
    int opt_level = 1;
    bool emit_debug = false;
    bool explicit_crt0 = false;
    bool use_rpath = false;
    bool link_libl = false;
    bool link_liby = false;
    const char *out_path = NULL;
    const char *env_crt0 = getenv("MICROS_CRT0");
    const char *crt0_path = env_crt0;
    struct c17_in_item *inputs = NULL;
    size_t in_count = 0U;
    size_t file_in_count = 0U;
    const char **inc_dirs = NULL;
    size_t inc_count = 0U;
    const char **lib_dirs = NULL;
    size_t lib_dir_count = 0U;
    struct c17_pp_defop *pp_ops = NULL;
    size_t op_count = 0U;
    struct c17_buf runpath_buf = {0};
    char *soname = NULL;
    char **needed_libs = NULL;
    size_t needed_count = 0U;
    size_t needed_cap = 0U;
    int rc = 0;
    char err[256];

    if (crt0_path != NULL && crt0_path[0] != '\0') {
        explicit_crt0 = true;
    } else {
        crt0_path = "/lib/crt0.elf";
    }

    size_t arg_cap = (size_t)(argc > 0 ? argc : 1);
    inputs = (struct c17_in_item *)calloc(arg_cap, sizeof(*inputs));
    inc_dirs = (const char **)calloc(arg_cap + 1U, sizeof(char *));
    lib_dirs = (const char **)calloc(arg_cap, sizeof(char *));
    pp_ops = (struct c17_pp_defop *)calloc(arg_cap, sizeof(*pp_ops));
    if (inputs == NULL || inc_dirs == NULL || lib_dirs == NULL || pp_ops == NULL) {
        (void)fprintf(stderr, "c17: out of memory\n");
        free(inputs); free(inc_dirs); free(lib_dirs); free(pp_ops);
        return 1;
    }

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (strcmp(a, "-E") == 0) { mode_E = true; continue; }
        if (strcmp(a, "-S") == 0) { mode_S = true; continue; }
        if (strcmp(a, "-c") == 0) { mode_c = true; continue; }
        if (strcmp(a, "-shared") == 0) { mode_shared = true; continue; }
        if (strcmp(a, "-pie") == 0) { mode_pie = true; mode_no_pie = false; mode_static = false; continue; }
        if (strcmp(a, "-no-pie") == 0 || strcmp(a, "-nopie") == 0) {
            mode_no_pie = true;
            mode_pie = false;
            continue;
        }
        if (strcmp(a, "-static") == 0) {
            mode_static = true;
            mode_no_pie = true;
            mode_pie = false;
            continue;
        }
        if (strcmp(a, "-rpath") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -rpath requires argument\n"); rc = 1; goto done; }
            if (!append_runpath(&runpath_buf, argv[++i])) { rc = 1; goto done; }
            continue;
        }
        if (strcmp(a, "-soname") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -soname requires argument\n"); rc = 1; goto done; }
            free(soname);
            soname = c17_strdup(argv[++i]);
            if (soname == NULL) { rc = 1; goto done; }
            continue;
        }
        if (strncmp(a, "-Wl,", 4U) == 0) {
            if (!parse_wl_option(a + 4, &runpath_buf, &soname, &mode_pie, &mode_no_pie, &mode_static, &use_rpath)) {
                (void)fprintf(stderr, "c17: invalid linker option '%s'\n", a);
                rc = 1;
                goto done;
            }
            continue;
        }
        if (strcmp(a, "-o") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -o requires argument\n"); rc = 1; goto done; }
            out_path = argv[++i];
            continue;
        }
        if (strncmp(a, "-o", 2) == 0 && a[2] != '\0') { out_path = a + 2; continue; }
        if (strcmp(a, "-I") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -I requires argument\n"); rc = 1; goto done; }
            inc_dirs[inc_count++] = argv[++i];
            continue;
        }
        if (strncmp(a, "-I", 2) == 0 && a[2] != '\0') { inc_dirs[inc_count++] = a + 2; continue; }
        if (strcmp(a, "-D") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -D requires argument\n"); rc = 1; goto done; }
            pp_ops[op_count++] = (struct c17_pp_defop){.is_undef = false, .arg = argv[++i]};
            continue;
        }
        if (strncmp(a, "-D", 2) == 0 && a[2] != '\0') {
            pp_ops[op_count++] = (struct c17_pp_defop){.is_undef = false, .arg = a + 2};
            continue;
        }
        if (strcmp(a, "-U") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -U requires argument\n"); rc = 1; goto done; }
            pp_ops[op_count++] = (struct c17_pp_defop){.is_undef = true, .arg = argv[++i]};
            continue;
        }
        if (strncmp(a, "-U", 2) == 0 && a[2] != '\0') {
            pp_ops[op_count++] = (struct c17_pp_defop){.is_undef = true, .arg = a + 2};
            continue;
        }
        if (strcmp(a, "--crt0") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: --crt0 requires argument\n"); rc = 1; goto done; }
            crt0_path = argv[++i];
            explicit_crt0 = true;
            continue;
        }
        if (strcmp(a, "-L") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -L requires argument\n"); rc = 1; goto done; }
            lib_dirs[lib_dir_count++] = argv[++i];
            continue;
        }
        if (strncmp(a, "-L", 2) == 0 && a[2] != '\0') {
            lib_dirs[lib_dir_count++] = a + 2;
            continue;
        }
        if (strcmp(a, "-l") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "c17: -l requires argument\n"); rc = 1; goto done; }
            inputs[in_count++] = (struct c17_in_item){.kind = C17_IN_LIB, .arg = argv[++i]};
            continue;
        }
        if (strncmp(a, "-l", 2) == 0 && a[2] != '\0') {
            inputs[in_count++] = (struct c17_in_item){.kind = C17_IN_LIB, .arg = a + 2};
            continue;
        }
        if (strcmp(a, "-O0") == 0) {
            opt_level = 0;
            continue;
        }
        if (strncmp(a, "-O", 2) == 0) {
            opt_level = 1;
            continue;
        }
        if (strcmp(a, "-g0") == 0) {
            emit_debug = false;
            continue;
        }
        if (strcmp(a, "-g") == 0 || strcmp(a, "-g1") == 0 || strcmp(a, "-g2") == 0
            || strcmp(a, "-g3") == 0 || strcmp(a, "-ggdb") == 0) {
            emit_debug = true;
            continue;
        }
        if (strncmp(a, "-W", 2) == 0
            || strncmp(a, "-std=", 5) == 0
            || strcmp(a, "-fPIC") == 0 || strcmp(a, "-fpic") == 0
            || strcmp(a, "-fPIE") == 0 || strcmp(a, "-fpie") == 0
            || strcmp(a, "-rdynamic") == 0
            || strcmp(a, "-s") == 0 || strcmp(a, "-pthread") == 0) {
            continue;
        }
        if (a[0] == '-' && a[1] != '\0') {
            (void)fprintf(stderr, "c17: unknown option '%s'\n", a);
            rc = 1;
            goto done;
        }
        inputs[in_count++] = (struct c17_in_item){.kind = C17_IN_FILE, .arg = a};
        ++file_in_count;
    }

    if (file_in_count == 0U) {
        (void)fprintf(stderr, "c17: no input files\n");
        rc = 1;
        goto done;
    }

    /* On micros target (identified by /lib/crt0.elf), search /usr/include by default. */
    if (access("/lib/crt0.elf", R_OK) == 0 && access("/usr/include/stdio.h", R_OK) == 0) {
        bool has_sys_inc = false;

        for (size_t i = 0U; i < inc_count; ++i) {
            if (strcmp(inc_dirs[i], "/usr/include") == 0) {
                has_sys_inc = true;
                break;
            }
        }
        if (!has_sys_inc) {
            inc_dirs[inc_count++] = "/usr/include";
        }
    }

    struct c17_pp_opt pp_opt = {
        .inc_dirs = inc_dirs, .inc_count = inc_count,
        .ops = pp_ops, .op_count = op_count,
    };

    if (mode_E) {
        struct c17_buf all_out = {0};

        for (size_t i = 0U; i < in_count; ++i) {
            if (inputs[i].kind != C17_IN_FILE) continue;
            size_t sz = 0U;
            uint8_t *raw = c17_read_file(inputs[i].arg, &sz);

            if (raw == NULL) {
                (void)fprintf(stderr, "c17: cannot read '%s'\n", inputs[i].arg);
                c17_buf_free(&all_out);
                rc = 1;
                goto done;
            }
            err[0] = '\0';
            char *pp = c17_preprocess(inputs[i].arg, (const char *)raw, &pp_opt, err, sizeof(err));
            free(raw);
            if (pp == NULL) {
                (void)fprintf(stderr, "c17: %s\n", err[0] != '\0' ? err : "preprocess failed");
                c17_buf_free(&all_out);
                rc = 1;
                goto done;
            }
            (void)c17_buf_puts(&all_out, pp);
            free(pp);
        }
        if (out_path != NULL && strcmp(out_path, "-") != 0) {
            if (!c17_write_file(out_path, all_out.data, all_out.len, 0644)) {
                (void)fprintf(stderr, "c17: cannot write '%s'\n", out_path);
                rc = 1;
            }
        } else if (all_out.len > 0U) {
            (void)fwrite(all_out.data, 1U, all_out.len, stdout);
        }
        c17_buf_free(&all_out);
        goto done;
    }

    struct c17_obj *objs = NULL;
    size_t obj_count = 0U;
    size_t obj_cap = 0U;

    for (size_t i = 0U; i < in_count; ++i) {
        if (inputs[i].kind == C17_IN_LIB) {
            if (mode_S || mode_c) {
                continue;
            }
            const char *lib = inputs[i].arg;
            static const char *const default_dirs[] = {"/lib", "/usr/lib"};
            size_t asz = 0U;

            if (!mode_static) {
                int sres = try_link_shared_flag(
                    lib, lib_dirs, lib_dir_count,
                    &needed_libs, &needed_count, &needed_cap
                );
                if (sres < 0) {
                    rc = 1;
                    break;
                }
                if (sres > 0) {
                    continue;
                }
            }

            uint8_t *ar_raw = find_lib_in_dirs(lib, ".a", lib_dirs, lib_dir_count, &asz, NULL, 0U);

            if (ar_raw == NULL && strcmp(lib, "l") == 0) {
                link_libl = true;
                continue;
            }
            if (ar_raw == NULL && strcmp(lib, "y") == 0) {
                link_liby = true;
                continue;
            }
            if (ar_raw == NULL && is_builtin_sys_lib(lib)) {
                continue;
            }
            if (ar_raw == NULL) {
                ar_raw = find_lib_in_dirs(lib, ".a", default_dirs, 2U, &asz, NULL, 0U);
            }
            if (ar_raw != NULL) {
                err[0] = '\0';
                bool ok = c17_ar_extract_needed(
                    ar_raw, asz, &objs, &obj_count, &obj_cap, err, sizeof(err)
                );
                free(ar_raw);
                if (!ok) {
                    (void)fprintf(stderr, "c17: -l%s: %s\n", lib, err);
                    rc = 1;
                    break;
                }
            } else {
                (void)fprintf(stderr, "c17: cannot find -l%s\n", lib);
                rc = 1;
                break;
            }
            continue;
        }

        const char *path = inputs[i].arg;
        size_t sz = 0U;
        uint8_t *raw = c17_read_file(path, &sz);

        if (raw == NULL) {
            (void)fprintf(stderr, "c17: cannot read '%s'\n", path);
            rc = 1;
            break;
        }
        if (!mode_S && !mode_c && ends_with(path, ".so")) {
            bool ok_so = record_direct_so(
                path, raw, sz, &needed_libs, &needed_count, &needed_cap
            );
            free(raw);
            if (!ok_so) {
                rc = 1;
                break;
            }
            continue;
        }
        if (!mode_S && !mode_c && ends_with(path, ".a")) {
            err[0] = '\0';
            bool ok = c17_ar_extract_needed(raw, sz, &objs, &obj_count, &obj_cap, err, sizeof(err));
            free(raw);
            if (!ok) {
                (void)fprintf(stderr, "c17: %s: %s\n", path, err);
                rc = 1;
                break;
            }
            continue;
        }
        if (!objs_push_slot(&objs, &obj_cap, obj_count)) {
            free(raw);
            (void)fprintf(stderr, "c17: out of memory\n");
            rc = 1;
            break;
        }
        if (!mode_S && !mode_c && ends_with(path, ".o")) {
            err[0] = '\0';
            bool ok = c17_obj_deserialize(raw, sz, &objs[obj_count], err, sizeof(err));
            free(raw);
            if (!ok) {
                (void)fprintf(stderr, "c17: %s: %s\n", path, err);
                rc = 1;
                break;
            }
            ++obj_count;
            continue;
        }

        err[0] = '\0';
        char *pp = c17_preprocess(path, (const char *)raw, &pp_opt, err, sizeof(err));
        free(raw);
        if (pp == NULL) {
            (void)fprintf(stderr, "c17: %s\n", err[0] != '\0' ? err : "preprocess failed");
            rc = 1;
            break;
        }
        struct c17_tu *tu = c17_parse(pp, err, sizeof(err));
        free(pp);
        if (tu == NULL) {
            (void)fprintf(stderr, "c17: %s: %s\n", path, err[0] != '\0' ? err : "parse failed");
            rc = 1;
            break;
        }
        struct c17_buf asm_buf = {0};
        bool ok = c17_codegen_ex(
            tu, &objs[obj_count], mode_S ? &asm_buf : NULL, opt_level, emit_debug, err, sizeof(err)
        );
        c17_tu_free(tu);
        if (!ok) {
            c17_buf_free(&asm_buf);
            (void)fprintf(stderr, "c17: %s: %s\n", path, err[0] != '\0' ? err : "codegen failed");
            rc = 1;
            break;
        }
        ++obj_count;
        if (mode_S) {
            char *auto_out = (out_path != NULL && file_in_count == 1U) ? NULL : replace_ext(path, ".s");
            const char *dest = auto_out != NULL ? auto_out : out_path;
            if (dest == NULL || !c17_write_file(dest, asm_buf.data, asm_buf.len, 0644)) {
                (void)fprintf(stderr, "c17: cannot write '%s'\n", dest != NULL ? dest : "?");
                rc = 1;
            }
            free(auto_out);
            c17_buf_free(&asm_buf);
            if (rc != 0) break;
        } else if (mode_c) {
            struct c17_buf ob = {0};
            if (!c17_obj_serialize(&objs[obj_count - 1U], &ob)) {
                (void)fprintf(stderr, "c17: object serialization failed\n");
                c17_buf_free(&ob);
                rc = 1;
                break;
            }
            char *auto_out = (out_path != NULL && file_in_count == 1U) ? NULL : replace_ext(path, ".o");
            const char *dest = auto_out != NULL ? auto_out : out_path;
            if (dest == NULL || !c17_write_file(dest, ob.data, ob.len, 0644)) {
                (void)fprintf(stderr, "c17: cannot write '%s'\n", dest != NULL ? dest : "?");
                rc = 1;
            }
            free(auto_out);
            c17_buf_free(&ob);
            if (rc != 0) break;
        }
    }

    if (rc == 0 && !mode_S && !mode_c && !mode_shared) {
        if (link_libl || link_liby) {
            struct c17_buf stub = {0};
            bool need_stub = false;
            bool stub_ok = true;
            if (link_libl && !objs_define_global(objs, obj_count, "yywrap")) {
                stub_ok = stub_ok && c17_buf_puts(&stub, "int yywrap(void) { return 1; }\n");
                need_stub = true;
            }
            if (link_liby && !objs_define_global(objs, obj_count, "yyerror")) {
                stub_ok = stub_ok && c17_buf_puts(&stub,
                    "#include <stdio.h>\n"
                    "int yyerror(const char *msg) { fprintf(stderr, \"%s\\n\", msg ? msg : \"syntax error\"); return 0; }\n");
                need_stub = true;
            }
            if (!objs_define_global(objs, obj_count, "main")) {
                if (link_liby && (objs_define_global(objs, obj_count, "yyparse") || !link_libl)) {
                    stub_ok = stub_ok && c17_buf_puts(&stub,
                        "extern int yyparse(void);\nint main(void) { return yyparse(); }\n");
                    need_stub = true;
                } else if (link_libl) {
                    stub_ok = stub_ok && c17_buf_puts(&stub,
                        "extern int yylex(void);\nint main(void) { while (yylex() != 0) {} return 0; }\n");
                    need_stub = true;
                }
            }
            if (!stub_ok || (need_stub && !objs_push_slot(&objs, &obj_cap, obj_count))) {
                (void)fprintf(stderr, "c17: out of memory synthesizing -ll/-ly stub\n");
                rc = 1;
            } else if (need_stub && stub.data != NULL) {
                struct c17_pp_opt lib_pp_opt = {0};
                err[0] = '\0';
                char *pp = c17_preprocess("<libly>", (const char *)stub.data, &lib_pp_opt, err, sizeof(err));
                struct c17_tu *tu = pp != NULL ? c17_parse(pp, err, sizeof(err)) : NULL;
                free(pp);
                if (tu == NULL || !c17_codegen(tu, &objs[obj_count], NULL, err, sizeof(err))) {
                    (void)fprintf(stderr, "c17: runtime library synthesis failed: %s\n", err);
                    rc = 1;
                } else {
                    ++obj_count;
                }
                c17_tu_free(tu);
            }
            c17_buf_free(&stub);
        }
    }

    if (rc == 0 && !mode_S && !mode_c) {
        const char *dest = out_path != NULL ? out_path : "a.out";
        bool emit_pie = !mode_shared
            && (mode_pie || needed_count > 0U || (!mode_no_pie && !mode_static && !explicit_crt0));

        if (!mode_shared && needed_count > 0U && (mode_no_pie || mode_static || (explicit_crt0 && !mode_pie))) {
            (void)fprintf(stderr, "c17: cannot link shared libraries with -no-pie/-static/--crt0\n");
            rc = 1;
        } else if (mode_shared || emit_pie) {
            struct c17_buf elf = {0};
            struct c17_link_dyn_opts dopts = {
                .is_pie = emit_pie,
                .interp_path = "/lib/ld.so",
                .soname = soname,
                .needed = (const char *const *)needed_libs,
                .needed_count = needed_count,
                .runpath = runpath_buf.len > 0U ? (const char *)runpath_buf.data : NULL,
                .use_rpath = use_rpath,
            };

            err[0] = '\0';
            if (!c17_link_dyn(objs, obj_count, &dopts, &elf, err, sizeof(err))) {
                (void)fprintf(stderr, "c17: link error: %s\n", err[0] != '\0' ? err : "dynamic link failed");
                rc = 1;
            } else if (!c17_write_file(dest, elf.data, elf.len, 0755)) {
                (void)fprintf(stderr, "c17: cannot write '%s'\n", dest);
                rc = 1;
            }
            c17_buf_free(&elf);
        } else {
            struct c17_buf payload = {0};

            err[0] = '\0';
            if (!c17_link_payload(objs, obj_count, &payload, err, sizeof(err))) {
                (void)fprintf(stderr, "c17: link error: %s\n", err[0] != '\0' ? err : "link failed");
                rc = 1;
            } else if (strcmp(crt0_path, "none") == 0) {
                if (!c17_write_file(dest, payload.data, payload.len, 0755)) {
                    (void)fprintf(stderr, "c17: cannot write '%s'\n", dest);
                    rc = 1;
                }
            } else {
                size_t crt_sz = 0U;
                uint8_t *crt = c17_read_file(crt0_path, &crt_sz);

                if (crt == NULL) {
                    (void)fprintf(stderr, "c17: cannot read runtime '%s'\n", crt0_path);
                    rc = 1;
                } else {
                    struct c17_buf elf = {0};

                    if (!c17_package_elf(crt, crt_sz, payload.data, payload.len, &elf, err, sizeof(err))) {
                        (void)fprintf(stderr, "c17: %s\n", err);
                        rc = 1;
                    } else if (!c17_write_file(dest, elf.data, elf.len, 0755)) {
                        (void)fprintf(stderr, "c17: cannot write '%s'\n", dest);
                        rc = 1;
                    }
                    c17_buf_free(&elf);
                    free(crt);
                }
            }
            c17_buf_free(&payload);
        }
    }

    for (size_t i = 0U; i < obj_count; ++i) {
        c17_obj_free(&objs[i]);
    }
    free(objs);

done:
    for (size_t i = 0U; i < needed_count; ++i) {
        free(needed_libs[i]);
    }
    free(needed_libs);
    free(soname);
    c17_buf_free(&runpath_buf);
    free(inputs);
    free(inc_dirs);
    free(lib_dirs);
    free(pp_ops);
    return rc;
}

#ifndef MICROS_HOST_TEST
int main(int argc, char **argv)
{
    return c17_cmd_main(argc, argv);
}
#endif
