#include "user/posix_tool_utils/tu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *ar_base(const char *path)
{
    const char *sl = strrchr(path, '/');

    return sl != NULL ? (sl + 1) : path;
}

static bool parse_dec_field(const uint8_t *f, size_t n, uint64_t *out)
{
    uint64_t v = 0U;
    bool saw = false;

    for (size_t i = 0U; i < n; ++i) {
        if (f[i] == ' ' || f[i] == '\0') {
            if (saw) break;
            continue;
        }
        if (f[i] < '0' || f[i] > '9') return false;
        uint64_t d = (uint64_t)(f[i] - '0');

        if (v > (UINT64_MAX - d) / 10U) return false;
        v = v * 10U + d;
        saw = true;
    }
    *out = v;
    return saw;
}

static bool parse_oct_field(const uint8_t *f, size_t n, uint32_t *out)
{
    uint32_t v = 0U;
    bool saw = false;

    for (size_t i = 0U; i < n; ++i) {
        if (f[i] == ' ' || f[i] == '\0') {
            if (saw) break;
            continue;
        }
        if (f[i] < '0' || f[i] > '7') return false;
        v = (v << 3) | (uint32_t)(f[i] - '0');
        saw = true;
    }
    *out = saw ? v : 0644U;
    return true;
}

void tu_ar_free(struct tu_ar *ar)
{
    if (ar == NULL) return;
    for (size_t i = 0U; i < ar->count; ++i) {
        free(ar->members[i].name);
        free(ar->members[i].data);
    }
    free(ar->members);
    ar->members = NULL;
    ar->count = 0U;
    ar->cap = 0U;
}

static bool ar_push_member(
    struct tu_ar *ar,
    const char *name,
    uint64_t mtime,
    uint32_t uid,
    uint32_t gid,
    uint32_t mode,
    const uint8_t *data,
    size_t size
)
{
    if (ar->count >= ar->cap) {
        size_t ncap = ar->cap == 0U ? 16U : (ar->cap * 2U);
        struct tu_ar_member *nm = (struct tu_ar_member *)realloc(ar->members, ncap * sizeof(*nm));

        if (nm == NULL) return false;
        ar->members = nm;
        ar->cap = ncap;
    }
    char *ndup = strdup(name);
    uint8_t *ddup = (uint8_t *)malloc(size > 0U ? size : 1U);

    if (ndup == NULL || ddup == NULL) {
        free(ndup);
        free(ddup);
        return false;
    }
    if (size > 0U) {
        memcpy(ddup, data, size);
    } else {
        ddup[0] = 0U;
    }
    ar->members[ar->count++] = (struct tu_ar_member){
        .name = ndup,
        .mtime = mtime,
        .uid = uid,
        .gid = gid,
        .mode = mode,
        .data = ddup,
        .size = size,
    };
    return true;
}

bool tu_ar_parse(const uint8_t *data, size_t len, struct tu_ar *out)
{
    memset(out, 0, sizeof(*out));
    if (len < TU_AR_MAGIC_LEN || memcmp(data, TU_AR_MAGIC, TU_AR_MAGIC_LEN) != 0) {
        return false;
    }
    const uint8_t *longtab = NULL;
    size_t longtab_sz = 0U;
    size_t off = TU_AR_MAGIC_LEN;

    while (off < len) {
        if (len - off < TU_AR_HDR_LEN) {
            tu_ar_free(out);
            return false;
        }
        const uint8_t *h = data + off;

        if (h[58] != '`' || h[59] != '\n') {
            tu_ar_free(out);
            return false;
        }
        uint64_t mtime = 0U, uid = 0U, gid = 0U, msz = 0U;
        uint32_t mode = 0644U;

        (void)parse_dec_field(h + 16U, 12U, &mtime);
        (void)parse_dec_field(h + 28U, 6U, &uid);
        (void)parse_dec_field(h + 34U, 6U, &gid);
        (void)parse_oct_field(h + 40U, 8U, &mode);
        if (!parse_dec_field(h + 48U, 10U, &msz) || msz > len - (off + TU_AR_HDR_LEN)) {
            tu_ar_free(out);
            return false;
        }
        const uint8_t *body = data + off + TU_AR_HDR_LEN;
        size_t next_off = off + TU_AR_HDR_LEN + (size_t)msz + ((size_t)msz & 1U);

        /* Trim trailing spaces from 16-byte name field. */
        size_t nlen = 16U;

        while (nlen > 0U && h[nlen - 1U] == ' ') --nlen;
        if (nlen == 1U && h[0] == '/') {
            /* SVR4 symbol table index: record presence and skip. */
            out->has_symtab = true;
            off = next_off;
            continue;
        }
        if (nlen == 2U && h[0] == '/' && h[1] == '/') {
            /* GNU long filename table. */
            longtab = body;
            longtab_sz = (size_t)msz;
            off = next_off;
            continue;
        }
        char name_buf[256];

        if (nlen >= 2U && h[0] == '/' && isdigit((unsigned char)h[1])) {
            uint64_t loff = 0U;

            if (longtab == NULL || !parse_dec_field(h + 1U, nlen - 1U, &loff) || loff >= longtab_sz) {
                tu_ar_free(out);
                return false;
            }
            size_t k = 0U;

            while (loff + k < longtab_sz && longtab[loff + k] != '\n' && longtab[loff + k] != '\0'
                   && k + 1U < sizeof(name_buf)) {
                name_buf[k] = (char)longtab[loff + k];
                ++k;
            }
            if (k > 0U && name_buf[k - 1U] == '/') --k;
            name_buf[k] = '\0';
        } else {
            if (nlen > 0U && h[nlen - 1U] == '/') --nlen;
            if (nlen >= sizeof(name_buf)) nlen = sizeof(name_buf) - 1U;
            memcpy(name_buf, h, nlen);
            name_buf[nlen] = '\0';
        }
        if (name_buf[0] == '\0') {
            tu_ar_free(out);
            return false;
        }
        if (!ar_push_member(out, name_buf, mtime, (uint32_t)uid, (uint32_t)gid, mode, body, (size_t)msz)) {
            tu_ar_free(out);
            return false;
        }
        off = next_off;
    }
    return true;
}

static bool format_ar_hdr(
    uint8_t hdr[TU_AR_HDR_LEN],
    const char *name16,
    uint64_t mtime,
    uint32_t uid,
    uint32_t gid,
    uint32_t mode,
    size_t size
)
{
    if ((uint64_t)size > UINT64_C(9999999999)) {
        return false;
    }
    char tmp[64];

    int n = snprintf(
        tmp, sizeof(tmp),
        "%-16.16s%-12llu%-6u%-6u%-8o%-10zu`\n",
        name16,
        (unsigned long long)(mtime % UINT64_C(1000000000000)),
        (unsigned int)(uid % 1000000U),
        (unsigned int)(gid % 1000000U),
        (unsigned int)(mode & 07777U),
        size
    );
    if (n != (int)TU_AR_HDR_LEN) {
        return false;
    }
    memcpy(hdr, tmp, TU_AR_HDR_LEN);
    return true;
}

bool tu_ar_serialize(const struct tu_ar *ar, bool with_symtab, struct tu_buf *out)
{
    struct tu_buf longtab = {0};
    uint32_t *long_offs = NULL;
    struct tu_buf sym_names = {0};
    uint32_t *sym_m_idx = NULL;
    size_t sym_total = 0U;
    size_t sym_cap = 0U;
    bool ok = false;

    if (ar->count > 0U) {
        long_offs = (uint32_t *)malloc(ar->count * sizeof(*long_offs));
        if (long_offs == NULL) goto cleanup;
        for (size_t i = 0U; i < ar->count; ++i) {
            size_t nl = strlen(ar->members[i].name);

            if (nl > 15U) {
                long_offs[i] = (uint32_t)longtab.len;
                if (!tu_buf_append(&longtab, ar->members[i].name, nl)
                    || !tu_buf_append(&longtab, "/\n", 2U)) {
                    goto cleanup;
                }
            } else {
                long_offs[i] = UINT32_MAX;
            }
        }
    }

    if (with_symtab) {
        for (size_t i = 0U; i < ar->count; ++i) {
            struct tu_sym *syms = NULL;
            size_t sc = 0U;
            bool rec = false;

            if (tu_collect_obj_symbols(ar->members[i].data, ar->members[i].size, &syms, &sc, &rec)) {
                for (size_t s = 0U; s < sc; ++s) {
                    if (!syms[s].is_global || syms[s].is_undef || syms[s].name[0] == '\0') {
                        continue;
                    }
                    if (sym_total >= sym_cap) {
                        size_t ncap = sym_cap == 0U ? 32U : (sym_cap * 2U);
                        uint32_t *ni = (uint32_t *)realloc(sym_m_idx, ncap * sizeof(*ni));

                        if (ni == NULL) {
                            tu_syms_free(syms, sc);
                            goto cleanup;
                        }
                        sym_m_idx = ni;
                        sym_cap = ncap;
                    }
                    sym_m_idx[sym_total++] = (uint32_t)i;
                    if (!tu_buf_append(&sym_names, syms[s].name, strlen(syms[s].name) + 1U)) {
                        tu_syms_free(syms, sc);
                        goto cleanup;
                    }
                }
                tu_syms_free(syms, sc);
            }
        }
    }

    /* Compute member file offsets so the SVR4 '/' symbol table carries exact big-endian offsets. */
    size_t symtab_body_sz = sym_total > 0U ? (4U + sym_total * 4U + sym_names.len) : 0U;
    size_t cur_off = TU_AR_MAGIC_LEN;

    if (symtab_body_sz > 0U) {
        cur_off += TU_AR_HDR_LEN + symtab_body_sz + (symtab_body_sz & 1U);
    }
    if (longtab.len > 0U) {
        cur_off += TU_AR_HDR_LEN + longtab.len + (longtab.len & 1U);
    }
    uint32_t *member_offs = ar->count > 0U ? (uint32_t *)malloc(ar->count * sizeof(*member_offs)) : NULL;

    if (ar->count > 0U && member_offs == NULL) {
        goto cleanup;
    }
    for (size_t i = 0U; i < ar->count; ++i) {
        if (symtab_body_sz > 0U && cur_off > (size_t)UINT32_MAX) {
            free(member_offs);
            goto cleanup;
        }
        member_offs[i] = (uint32_t)cur_off;
        if ((uint64_t)ar->members[i].size > UINT64_C(9999999999)) {
            free(member_offs);
            goto cleanup;
        }
        cur_off += TU_AR_HDR_LEN + ar->members[i].size + (ar->members[i].size & 1U);
    }

    if (!tu_buf_append(out, TU_AR_MAGIC, TU_AR_MAGIC_LEN)) {
        free(member_offs);
        goto cleanup;
    }
    uint8_t hdr[TU_AR_HDR_LEN];

    if (symtab_body_sz > 0U) {
        if (!format_ar_hdr(hdr, "/", 0U, 0U, 0U, 0U, symtab_body_sz)
            || !tu_buf_append(out, hdr, TU_AR_HDR_LEN)) {
            free(member_offs);
            goto cleanup;
        }
        uint8_t be[4];

        tu_w32_be(be, (uint32_t)sym_total);
        if (!tu_buf_append(out, be, 4U)) {
            free(member_offs);
            goto cleanup;
        }
        for (size_t s = 0U; s < sym_total; ++s) {
            tu_w32_be(be, member_offs[sym_m_idx[s]]);
            if (!tu_buf_append(out, be, 4U)) {
                free(member_offs);
                goto cleanup;
            }
        }
        if (!tu_buf_append(out, sym_names.data, sym_names.len)
            || ((symtab_body_sz & 1U) != 0U && !tu_buf_putc(out, '\n'))) {
            free(member_offs);
            goto cleanup;
        }
    }
    if (longtab.len > 0U) {
        if (!format_ar_hdr(hdr, "//", 0U, 0U, 0U, 0U, longtab.len)
            || !tu_buf_append(out, hdr, TU_AR_HDR_LEN)
            || !tu_buf_append(out, longtab.data, longtab.len)
            || ((longtab.len & 1U) != 0U && !tu_buf_putc(out, '\n'))) {
            free(member_offs);
            goto cleanup;
        }
    }
    for (size_t i = 0U; i < ar->count; ++i) {
        char nfield[24];

        if (long_offs[i] != UINT32_MAX) {
            (void)snprintf(nfield, sizeof(nfield), "/%u", (unsigned int)long_offs[i]);
        } else {
            (void)snprintf(nfield, sizeof(nfield), "%s/", ar->members[i].name);
        }
        if (!format_ar_hdr(
                hdr, nfield, ar->members[i].mtime, ar->members[i].uid,
                ar->members[i].gid, ar->members[i].mode, ar->members[i].size
            )
            || !tu_buf_append(out, hdr, TU_AR_HDR_LEN)
            || !tu_buf_append(out, ar->members[i].data, ar->members[i].size)
            || ((ar->members[i].size & 1U) != 0U && !tu_buf_putc(out, '\n'))) {
            free(member_offs);
            goto cleanup;
        }
    }
    free(member_offs);
    ok = true;

cleanup:
    tu_buf_free(&longtab);
    free(long_offs);
    tu_buf_free(&sym_names);
    free(sym_m_idx);
    return ok;
}

static bool name_requested(const char *mname, char **files, int file_cnt)
{
    if (file_cnt == 0) return true;
    for (int i = 0; i < file_cnt; ++i) {
        if (strcmp(mname, files[i]) == 0 || strcmp(mname, ar_base(files[i])) == 0) {
            return true;
        }
    }
    return false;
}

int tu_cmd_ar(int argc, char **argv)
{
    char op = '\0';
    bool opt_c = false;
    bool opt_s = false;
    bool opt_v = false;
    bool opt_u = false;
    int argi = 1;

    if (argc < 3) {
        (void)fprintf(stderr, "usage: ar [-]{r|q|t|x|p|d|s}[csuv] archive [file...]\n");
        return 1;
    }
    /* Support both traditional key-letter arg (`ar rcs lib.a ...`) and dashed POSIX flags (`ar -r -c -s`). */
    if (argv[argi][0] != '-') {
        const char *k = argv[argi++];

        for (; *k != '\0'; ++k) {
            if (*k == 'r' || *k == 'q' || *k == 't' || *k == 'x' || *k == 'p' || *k == 'd') {
                op = *k;
            } else if (*k == 'c') opt_c = true;
            else if (*k == 's') opt_s = true;
            else if (*k == 'v') opt_v = true;
            else if (*k == 'u') opt_u = true;
            else {
                (void)fprintf(stderr, "ar: unknown key '%c'\n", *k);
                return 1;
            }
        }
    } else {
        while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
            if (strcmp(argv[argi], "--") == 0) {
                ++argi;
                break;
            }
            for (const char *k = argv[argi] + 1; *k != '\0'; ++k) {
                if (*k == 'r' || *k == 'q' || *k == 't' || *k == 'x' || *k == 'p' || *k == 'd') {
                    op = *k;
                } else if (*k == 'c') opt_c = true;
                else if (*k == 's') opt_s = true;
                else if (*k == 'v') opt_v = true;
                else if (*k == 'u') opt_u = true;
                else {
                    (void)fprintf(stderr, "ar: unknown option '-%c'\n", *k);
                    return 1;
                }
            }
            ++argi;
        }
    }
    if (op == '\0' && opt_s) {
        op = 's';
    }
    if (op == '\0' || argi >= argc) {
        (void)fprintf(stderr, "usage: ar [-]{r|q|t|x|p|d|s}[csuv] archive [file...]\n");
        return 1;
    }
    const char *arch_path = argv[argi++];
    char **files = argv + argi;
    int file_cnt = argc - argi;
    struct tu_ar ar = {0};
    bool existed = false;

    {
        size_t asz = 0U;
        uint8_t *adata = tu_read_file(arch_path, &asz);

        if (adata != NULL) {
            existed = true;
            bool parsed = tu_ar_parse(adata, asz, &ar);

            free(adata);
            if (!parsed) {
                (void)fprintf(stderr, "ar: '%s': invalid archive format\n", arch_path);
                return 1;
            }
        } else if (errno != ENOENT || (op != 'r' && op != 'q')) {
            (void)fprintf(stderr, "ar: cannot open '%s': %s\n", arch_path, strerror(errno));
            return 1;
        }
    }

    int rc = 0;

    if (op == 't') {
        for (size_t i = 0U; i < ar.count; ++i) {
            if (!name_requested(ar.members[i].name, files, file_cnt)) continue;
            if (opt_v) {
                (void)printf("%06o %u/%u %6zu %s\n",
                    (unsigned int)(ar.members[i].mode & 0777U),
                    (unsigned int)ar.members[i].uid,
                    (unsigned int)ar.members[i].gid,
                    ar.members[i].size,
                    ar.members[i].name);
            } else {
                (void)printf("%s\n", ar.members[i].name);
            }
        }
    } else if (op == 'p') {
        for (size_t i = 0U; i < ar.count; ++i) {
            if (!name_requested(ar.members[i].name, files, file_cnt)) continue;
            if (opt_v) {
                (void)printf("\n<%s>\n\n", ar.members[i].name);
            }
            if (ar.members[i].size > 0U
                && fwrite(ar.members[i].data, 1U, ar.members[i].size, stdout) != ar.members[i].size) {
                rc = 1;
                break;
            }
        }
    } else if (op == 'x') {
        for (size_t i = 0U; i < ar.count; ++i) {
            if (!name_requested(ar.members[i].name, files, file_cnt)) continue;
            if (ar.members[i].name[0] == '\0'
                || strchr(ar.members[i].name, '/') != NULL
                || strcmp(ar.members[i].name, ".") == 0
                || strcmp(ar.members[i].name, "..") == 0) {
                (void)fprintf(stderr, "ar: refusing unsafe member path '%s'\n", ar.members[i].name);
                rc = 1;
                break;
            }
            if (!tu_write_file_atomic(
                    ar.members[i].name, ar.members[i].data, ar.members[i].size,
                    ar.members[i].mode != 0U ? ar.members[i].mode : 0644U)) {
                (void)fprintf(stderr, "ar: cannot extract '%s': %s\n", ar.members[i].name, strerror(errno));
                rc = 1;
                break;
            }
            if (opt_v) (void)printf("x - %s\n", ar.members[i].name);
        }
    } else if (op == 'd') {
        size_t w = 0U;

        for (size_t i = 0U; i < ar.count; ++i) {
            if (file_cnt > 0 && name_requested(ar.members[i].name, files, file_cnt)) {
                if (opt_v) (void)printf("d - %s\n", ar.members[i].name);
                free(ar.members[i].name);
                free(ar.members[i].data);
            } else {
                ar.members[w++] = ar.members[i];
            }
        }
        ar.count = w;
        struct tu_buf out = {0};

        if (!tu_ar_serialize(&ar, opt_s || ar.has_symtab, &out)
            || !tu_write_file_atomic(arch_path, out.data, out.len, 0644U)) {
            (void)fprintf(stderr, "ar: failed writing '%s'\n", arch_path);
            rc = 1;
        }
        tu_buf_free(&out);
    } else if (op == 'r' || op == 'q' || op == 's') {
        if (!existed && !opt_c && op != 's') {
            (void)fprintf(stderr, "ar: creating %s\n", arch_path);
        }
        for (int f = 0; f < file_cnt && op != 's'; ++f) {
            struct stat st;
            size_t fsz = 0U;
            uint8_t *fdata = tu_read_file(files[f], &fsz);

            if (fdata == NULL) {
                (void)fprintf(stderr, "ar: cannot read '%s': %s\n", files[f], strerror(errno));
                rc = 1;
                break;
            }
            uint64_t mt = 0U;
            uint32_t uid = 0U, gid = 0U, mode = 0644U;

            if (stat(files[f], &st) == 0) {
                mt = st.st_mtime > 0 ? (uint64_t)st.st_mtime : 0U;
                uid = (uint32_t)st.st_uid;
                gid = (uint32_t)st.st_gid;
                mode = (uint32_t)(st.st_mode & 0777U);
            }
            const char *mname = ar_base(files[f]);
            size_t found_idx = SIZE_MAX;

            if (op == 'r') {
                for (size_t i = 0U; i < ar.count; ++i) {
                    if (strcmp(ar.members[i].name, mname) == 0) {
                        found_idx = i;
                        break;
                    }
                }
            }
            if (found_idx != SIZE_MAX) {
                if (!opt_u || mt > ar.members[found_idx].mtime) {
                    free(ar.members[found_idx].data);
                    ar.members[found_idx].data = fdata;
                    ar.members[found_idx].size = fsz;
                    ar.members[found_idx].mtime = mt;
                    ar.members[found_idx].uid = uid;
                    ar.members[found_idx].gid = gid;
                    ar.members[found_idx].mode = mode;
                    if (opt_v) (void)printf("r - %s\n", mname);
                } else {
                    free(fdata);
                }
            } else {
                bool pushed = ar_push_member(&ar, mname, mt, uid, gid, mode, fdata, fsz);

                free(fdata);
                if (!pushed) {
                    rc = 1;
                    break;
                }
                if (opt_v) (void)printf("a - %s\n", mname);
            }
        }
        if (rc == 0) {
            struct tu_buf out = {0};

            if (!tu_ar_serialize(&ar, opt_s || op == 's' || ar.has_symtab, &out)
                || !tu_write_file_atomic(arch_path, out.data, out.len, 0644U)) {
                (void)fprintf(stderr, "ar: failed writing '%s'\n", arch_path);
                rc = 1;
            }
            tu_buf_free(&out);
        }
    }

    tu_ar_free(&ar);
    return rc;
}
