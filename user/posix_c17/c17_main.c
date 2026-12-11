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

static uint8_t *find_archive_in_dirs(
    const char *lib,
    const char *const *dirs,
    size_t dir_count,
    size_t *sz_out
)
{
    for (size_t i = 0U; i < dir_count; ++i) {
        struct c17_buf p = {0};

        if (!c17_buf_puts(&p, dirs[i])
            || !c17_buf_puts(&p, "/lib")
            || !c17_buf_puts(&p, lib)
            || !c17_buf_puts(&p, ".a")) {
            c17_buf_free(&p);
            return NULL;
        }
        uint8_t *raw = c17_read_file((const char *)p.data, sz_out);

        c17_buf_free(&p);
        if (raw != NULL) {
            return raw;
        }
    }
    return NULL;
}

static bool is_builtin_sys_lib(const char *lib)
{
    return strcmp(lib, "c") == 0
        || strcmp(lib, "m") == 0
        || strcmp(lib, "pthread") == 0
        || strcmp(lib, "dl") == 0
        || strcmp(lib, "rt") == 0;
}

int c17_cmd_main(int argc, char **argv)
{
    bool mode_E = false;
    bool mode_S = false;
    bool mode_c = false;
    bool mode_shared = false;
    bool link_libl = false;
    bool link_liby = false;
    const char *out_path = NULL;
    const char *crt0_path = getenv("MICROS_CRT0");
    struct c17_in_item *inputs = NULL;
    size_t in_count = 0U;
    size_t file_in_count = 0U;
    const char **inc_dirs = NULL;
    size_t inc_count = 0U;
    const char **lib_dirs = NULL;
    size_t lib_dir_count = 0U;
    struct c17_pp_defop *pp_ops = NULL;
    size_t op_count = 0U;
    int rc = 0;
    char err[256];

    if (crt0_path == NULL || crt0_path[0] == '\0') {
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
        if (strncmp(a, "-O", 2) == 0 || strcmp(a, "-g") == 0 || strncmp(a, "-W", 2) == 0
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
            size_t asz = 0U;
            uint8_t *ar_raw = find_archive_in_dirs(lib, lib_dirs, lib_dir_count, &asz);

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
                static const char *const default_dirs[] = {"/lib", "/usr/lib"};
                ar_raw = find_archive_in_dirs(lib, default_dirs, 2U, &asz);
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
        bool ok = c17_codegen(tu, &objs[obj_count], mode_S ? &asm_buf : NULL, err, sizeof(err));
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

        if (mode_shared) {
            struct c17_buf elf = {0};

            err[0] = '\0';
            if (!c17_link_shared(objs, obj_count, &elf, err, sizeof(err))) {
                (void)fprintf(stderr, "c17: link error: %s\n", err[0] != '\0' ? err : "shared link failed");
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
