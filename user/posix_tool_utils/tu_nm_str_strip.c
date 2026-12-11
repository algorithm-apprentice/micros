#include "user/posix_tool_utils/tu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------- nm ---------- */

static int nm_cmp_name(const void *a, const void *b)
{
    const struct tu_sym *sa = (const struct tu_sym *)a;
    const struct tu_sym *sb = (const struct tu_sym *)b;

    return strcmp(sa->name, sb->name);
}

static int nm_cmp_value(const void *a, const void *b)
{
    const struct tu_sym *sa = (const struct tu_sym *)a;
    const struct tu_sym *sb = (const struct tu_sym *)b;

    if (sa->is_undef != sb->is_undef) return sa->is_undef ? -1 : 1;
    if (sa->value < sb->value) return -1;
    if (sa->value > sb->value) return 1;
    return strcmp(sa->name, sb->name);
}

static void nm_print_syms(
    struct tu_sym *syms,
    size_t count,
    bool opt_g,
    bool opt_u,
    bool opt_P,
    bool opt_p,
    bool opt_n
)
{
    if (!opt_p && count > 1U) {
        qsort(syms, count, sizeof(*syms), opt_n ? nm_cmp_value : nm_cmp_name);
    }
    for (size_t i = 0U; i < count; ++i) {
        if (opt_g && !syms[i].is_global) continue;
        if (opt_u && !syms[i].is_undef) continue;
        if (opt_P) {
            if (syms[i].is_undef) {
                (void)printf("%s %c\n", syms[i].name, syms[i].type_ch);
            } else {
                (void)printf("%s %c %llx %llx\n",
                    syms[i].name, syms[i].type_ch,
                    (unsigned long long)syms[i].value,
                    (unsigned long long)syms[i].size);
            }
        } else {
            if (syms[i].is_undef) {
                (void)printf("                 %c %s\n", syms[i].type_ch, syms[i].name);
            } else {
                (void)printf("%016llx %c %s\n",
                    (unsigned long long)syms[i].value, syms[i].type_ch, syms[i].name);
            }
        }
    }
}

int tu_cmd_nm(int argc, char **argv)
{
    bool opt_g = false, opt_u = false, opt_P = false, opt_p = false, opt_n = false;
    bool end_opts = false;
    int first_file = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = true;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != '\0') {
            for (const char *k = a + 1; *k != '\0'; ++k) {
                if (*k == 'g') opt_g = true;
                else if (*k == 'u') opt_u = true;
                else if (*k == 'P') opt_P = true;
                else if (*k == 'p') opt_p = true;
                else if (*k == 'n' || *k == 'v') opt_n = true;
                else {
                    (void)fprintf(stderr, "nm: unknown option '-%c'\n", *k);
                    return 1;
                }
            }
        } else {
            first_file = i;
            break;
        }
    }
    char *def_files[1] = {"a.out"};
    char **files = first_file < argc ? (argv + first_file) : def_files;
    int fcnt = first_file < argc ? (argc - first_file) : 1;
    int rc = 0;

    for (int f = 0; f < fcnt; ++f) {
        size_t sz = 0U;
        uint8_t *data = tu_read_file(files[f], &sz);

        if (data == NULL) {
            (void)fprintf(stderr, "nm: '%s': %s\n", files[f], strerror(errno));
            rc = 1;
            continue;
        }
        if (sz >= TU_AR_MAGIC_LEN && memcmp(data, TU_AR_MAGIC, TU_AR_MAGIC_LEN) == 0) {
            struct tu_ar ar = {0};

            if (!tu_ar_parse(data, sz, &ar)) {
                (void)fprintf(stderr, "nm: '%s': malformed archive\n", files[f]);
                free(data);
                rc = 1;
                continue;
            }
            for (size_t m = 0U; m < ar.count; ++m) {
                struct tu_sym *syms = NULL;
                size_t sc = 0U;
                bool rec = false;

                if (tu_collect_obj_symbols(ar.members[m].data, ar.members[m].size, &syms, &sc, &rec)) {
                    (void)printf("\n%s:\n", ar.members[m].name);
                    nm_print_syms(syms, sc, opt_g, opt_u, opt_P, opt_p, opt_n);
                    tu_syms_free(syms, sc);
                }
            }
            tu_ar_free(&ar);
        } else {
            struct tu_sym *syms = NULL;
            size_t sc = 0U;
            bool rec = false;

            if (!tu_collect_obj_symbols(data, sz, &syms, &sc, &rec)) {
                (void)fprintf(stderr, "nm: '%s': file format not recognized\n", files[f]);
                rc = 1;
            } else {
                if (fcnt > 1) {
                    (void)printf("\n%s:\n", files[f]);
                }
                nm_print_syms(syms, sc, opt_g, opt_u, opt_P, opt_p, opt_n);
                tu_syms_free(syms, sc);
            }
        }
        free(data);
    }
    return rc;
}

/* ---------- strings ---------- */

static void strings_flush(
    const char *run,
    size_t rlen,
    uint64_t start_off,
    char radix
)
{
    if (radix == 'd') (void)printf("%7llu ", (unsigned long long)start_off);
    else if (radix == 'o') (void)printf("%7llo ", (unsigned long long)start_off);
    else if (radix == 'x') (void)printf("%7llx ", (unsigned long long)start_off);
    (void)fwrite(run, 1U, rlen, stdout);
    (void)putchar('\n');
}

static int strings_scan_fd(int fd, size_t min_len, char radix)
{
    char *run = (char *)malloc(min_len + 1U);
    uint8_t buf[256];

    if (run == NULL) return 1;
    size_t rlen = 0U;
    uint64_t off = 0U;
    uint64_t run_start = 0U;
    bool printing = false;

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));

        if (n < 0) {
            if (errno == EINTR) continue;
            free(run);
            return 1;
        }
        if (n == 0) break;
        for (ssize_t i = 0; i < n; ++i, ++off) {
            unsigned char c = buf[i];

            if ((c >= 0x20U && c <= 0x7eU) || c == '\t') {
                if (!printing) {
                    if (rlen == 0U) run_start = off;
                    run[rlen++] = (char)c;
                    if (rlen >= min_len) {
                        if (radix == 'd') (void)printf("%7llu ", (unsigned long long)run_start);
                        else if (radix == 'o') (void)printf("%7llo ", (unsigned long long)run_start);
                        else if (radix == 'x') (void)printf("%7llx ", (unsigned long long)run_start);
                        (void)fwrite(run, 1U, rlen, stdout);
                        rlen = 0U;
                        printing = true;
                    }
                } else {
                    (void)putchar((int)c);
                }
            } else {
                if (printing) {
                    (void)putchar('\n');
                    printing = false;
                }
                rlen = 0U;
            }
        }
    }
    if (printing) {
        (void)putchar('\n');
    } else if (rlen >= min_len) {
        strings_flush(run, rlen, run_start, radix);
    }
    free(run);
    return 0;
}

int tu_cmd_strings(int argc, char **argv)
{
    size_t min_len = 4U;
    char radix = '\0';
    bool end_opts = false;
    int first_file = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = true;
            continue;
        }
        if (!end_opts && strcmp(a, "-a") == 0) {
            continue;
        }
        if (!end_opts && strcmp(a, "-n") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "strings: -n requires length\n");
                return 1;
            }
            char *ep = NULL;
            unsigned long v = strtoul(argv[++i], &ep, 10);

            if (ep == NULL || *ep != '\0' || v < 1UL || v > 4096UL) {
                (void)fprintf(stderr, "strings: invalid -n value\n");
                return 1;
            }
            min_len = (size_t)v;
            continue;
        }
        if (!end_opts && strcmp(a, "-t") == 0) {
            if (i + 1 >= argc
                || (argv[i + 1][0] != 'd' && argv[i + 1][0] != 'o' && argv[i + 1][0] != 'x')
                || argv[i + 1][1] != '\0') {
                (void)fprintf(stderr, "strings: -t requires d, o, or x\n");
                return 1;
            }
            radix = argv[++i][0];
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != '\0') {
            (void)fprintf(stderr, "strings: unknown option '%s'\n", a);
            return 1;
        }
        first_file = i;
        break;
    }

    if (first_file >= argc) {
        return strings_scan_fd(STDIN_FILENO, min_len, radix);
    }
    int rc = 0;

    for (int i = first_file; i < argc; ++i) {
        if (strcmp(argv[i], "-") == 0) {
            if (strings_scan_fd(STDIN_FILENO, min_len, radix) != 0) rc = 1;
            continue;
        }
        int fd = open(argv[i], O_RDONLY);

        if (fd < 0) {
            (void)fprintf(stderr, "strings: '%s': %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        if (strings_scan_fd(fd, min_len, radix) != 0) rc = 1;
        (void)close(fd);
    }
    return rc;
}

/* ---------- strip ---------- */

static int strip_elf64_file(const char *in_path, const char *out_path)
{
    struct stat st;
    uint32_t mode = 0755U;

    if (stat(in_path, &st) == 0) {
        mode = (uint32_t)(st.st_mode & 0777U);
    }
    size_t sz = 0U;
    uint8_t *data = tu_read_file(in_path, &sz);

    if (data == NULL) {
        (void)fprintf(stderr, "strip: '%s': %s\n", in_path, strerror(errno));
        return 1;
    }
    if (sz < 64U || data[0] != 0x7fU || data[1] != 'E' || data[2] != 'L' || data[3] != 'F'
        || data[4] != 2U || data[5] != 1U) {
        (void)fprintf(stderr, "strip: '%s': not a little-endian ELF64 binary\n", in_path);
        free(data);
        return 1;
    }
    uint16_t e_type = tu_r16(data + 16U);
    uint64_t phoff = tu_r64(data + 32U);
    uint16_t phent = tu_r16(data + 54U);
    uint16_t phnum = tu_r16(data + 56U);

    if ((e_type != 2U && e_type != 3U) || phent < 56U || phnum == 0U
        || phoff < 64U || phoff > sz || (uint64_t)phnum * phent > sz - phoff) {
        (void)fprintf(stderr, "strip: '%s': unsupported or malformed ELF64 program headers\n", in_path);
        free(data);
        return 1;
    }
    uint64_t keep_end = phoff + (uint64_t)phnum * phent;

    for (uint16_t i = 0U; i < phnum; ++i) {
        const uint8_t *ph = data + phoff + (uint64_t)i * phent;
        uint32_t p_type = tu_r32(ph);
        uint64_t p_off = tu_r64(ph + 8U);
        uint64_t p_filesz = tu_r64(ph + 32U);

        if (p_type == 0U || (p_filesz == 0U && p_type != 1U && p_type != 2U)) {
            continue;
        }
        if (p_off > sz || p_filesz > sz - p_off) {
            (void)fprintf(stderr, "strip: '%s': corrupt program header bounds\n", in_path);
            free(data);
            return 1;
        }
        if (p_off + p_filesz > keep_end) {
            keep_end = p_off + p_filesz;
        }
    }
    if (keep_end < 64U) keep_end = 64U;
    if (keep_end > sz) keep_end = sz;

    /* Clear section header table pointers; all allocatable runtime segments remain byte-identical. */
    tu_w64(data + 40U, 0U);
    tu_w16(data + 60U, 0U);
    tu_w16(data + 62U, 0U);

    bool ok = tu_write_file_atomic(out_path, data, (size_t)keep_end, mode);

    free(data);
    if (!ok) {
        (void)fprintf(stderr, "strip: failed writing '%s'\n", out_path);
        return 1;
    }
    return 0;
}

int tu_cmd_strip(int argc, char **argv)
{
    const char *out_path = NULL;
    bool end_opts = false;
    int first_file = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = true;
            continue;
        }
        if (!end_opts && strcmp(a, "-o") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "strip: -o requires output path\n");
                return 1;
            }
            out_path = argv[++i];
            continue;
        }
        if (!end_opts && (strcmp(a, "-s") == 0 || strcmp(a, "-g") == 0 || strcmp(a, "-x") == 0)) {
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != '\0') {
            (void)fprintf(stderr, "strip: unknown option '%s'\n", a);
            return 1;
        }
        first_file = i;
        break;
    }
    if (first_file >= argc) {
        (void)fprintf(stderr, "usage: strip [-o output] file...\n");
        return 1;
    }
    if (out_path != NULL && argc - first_file > 1) {
        (void)fprintf(stderr, "strip: -o cannot be used with multiple input files\n");
        return 1;
    }
    int rc = 0;

    for (int i = first_file; i < argc; ++i) {
        if (strip_elf64_file(argv[i], out_path != NULL ? out_path : argv[i]) != 0) {
            rc = 1;
        }
    }
    return rc;
}
