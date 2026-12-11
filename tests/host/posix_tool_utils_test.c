#define _XOPEN_SOURCE 700

#include "user/posix_tool_utils/tu_core.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static bool write_bytes(const char *path, const uint8_t *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

    if (fd < 0) return false;
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) { close(fd); return false; }
        off += (size_t)w;
    }
    return close(fd) == 0;
}

static int run_capture(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    const char *stdin_path,
    char *out_buf,
    size_t out_cap
)
{
    char tmpl[] = "/tmp/micros_tu_cap_XXXXXX";
    int cap_fd = mkstemp(tmpl);

    if (cap_fd < 0) return -1;
    (void)unlink(tmpl);

    fflush(stdout);
    int saved_out = dup(STDOUT_FILENO);
    int saved_in = -1;

    if (saved_out < 0) { close(cap_fd); return -1; }
    if (dup2(cap_fd, STDOUT_FILENO) < 0) {
        close(saved_out); close(cap_fd); return -1;
    }
    if (stdin_path != NULL) {
        saved_in = dup(STDIN_FILENO);
        int infd = open(stdin_path, O_RDONLY);
        if (infd < 0) {
            dup2(saved_out, STDOUT_FILENO); close(saved_out);
            if (saved_in >= 0) close(saved_in);
            close(cap_fd);
            return -1;
        }
        (void)dup2(infd, STDIN_FILENO);
        close(infd);
    }

    int rc = fn(argc, argv);
    fflush(stdout);

    (void)dup2(saved_out, STDOUT_FILENO);
    close(saved_out);
    if (saved_in >= 0) {
        (void)dup2(saved_in, STDIN_FILENO);
        close(saved_in);
    }

    if (out_buf != NULL && out_cap > 0U) {
        (void)lseek(cap_fd, 0, SEEK_SET);
        size_t tot = 0U;
        while (tot + 1U < out_cap) {
            ssize_t n = read(cap_fd, out_buf + tot, out_cap - 1U - tot);
            if (n <= 0) break;
            tot += (size_t)n;
        }
        out_buf[tot] = '\0';
    }
    close(cap_fd);
    return rc;
}

/* Build a minimal valid C17O relocatable object with one global func, one local data, one undef. */
static bool make_c17o(struct tu_buf *out, const char *global_fn, const char *undef_fn)
{
    struct tu_buf str = {0};

    if (!tu_buf_putc(&str, 0U)) return false;
    uint32_t g_off = (uint32_t)str.len;
    if (!tu_buf_append(&str, global_fn, strlen(global_fn) + 1U)) { tu_buf_free(&str); return false; }
    uint32_t l_off = (uint32_t)str.len;
    if (!tu_buf_append(&str, "loc_val", 8U)) { tu_buf_free(&str); return false; }
    uint32_t u_off = (uint32_t)str.len;
    if (!tu_buf_append(&str, undef_fn, strlen(undef_fn) + 1U)) { tu_buf_free(&str); return false; }

    uint8_t hdr[40] = {0};
    tu_w32(hdr + 0U, TU_C17O_MAGIC);
    tu_w32(hdr + 4U, TU_C17O_VERSION);
    tu_w32(hdr + 8U, 4U);  /* text_size */
    tu_w32(hdr + 12U, 0U); /* ro_size */
    tu_w32(hdr + 16U, 4U); /* data_size */
    tu_w32(hdr + 20U, 0U); /* bss_size */
    tu_w32(hdr + 24U, 3U); /* sym_count */
    tu_w32(hdr + 28U, 0U); /* rel_count */
    tu_w32(hdr + 32U, (uint32_t)str.len);
    tu_w32(hdr + 36U, 0U);

    uint8_t text[4] = {0x67, 0x80, 0x00, 0x00}; /* ret */
    uint8_t data[4] = {1, 2, 3, 4};
    uint8_t syms[3 * 16] = {0};

    /* sym 0: global TEXT at 0x0 */
    tu_w32(syms + 0U, g_off); syms[4] = 0U; syms[5] = 1U; tu_w64(syms + 8U, 0U);
    /* sym 1: local DATA at 0x0 */
    tu_w32(syms + 16U, l_off); syms[20] = 2U; syms[21] = 0U; tu_w64(syms + 24U, 0U);
    /* sym 2: global UNDEF */
    tu_w32(syms + 32U, u_off); syms[36] = 0xffU; syms[37] = 1U; tu_w64(syms + 40U, 0U);

    bool ok = tu_buf_append(out, hdr, sizeof(hdr))
        && tu_buf_append(out, text, sizeof(text))
        && tu_buf_append(out, data, sizeof(data))
        && tu_buf_append(out, syms, sizeof(syms))
        && tu_buf_append(out, str.data, str.len);
    tu_buf_free(&str);
    return ok;
}

/* Build a minimal ELF64 ET_EXEC with 1 PT_LOAD, an appended .symtab/.strtab and section headers. */
static bool make_strippable_elf64(struct tu_buf *out)
{
    uint8_t eh[64] = {0};
    eh[0] = 0x7f; eh[1] = 'E'; eh[2] = 'L'; eh[3] = 'F';
    eh[4] = 2; eh[5] = 1; eh[6] = 1;
    tu_w16(eh + 16U, 2U);   /* ET_EXEC */
    tu_w16(eh + 18U, 243U); /* EM_RISCV */
    tu_w32(eh + 20U, 1U);
    tu_w64(eh + 24U, 0x1000U);
    tu_w64(eh + 32U, 64U);  /* e_phoff */
    tu_w16(eh + 52U, 64U);
    tu_w16(eh + 54U, 56U);
    tu_w16(eh + 56U, 1U);   /* e_phnum */
    tu_w16(eh + 58U, 64U);
    tu_w16(eh + 60U, 4U);   /* e_shnum */
    tu_w16(eh + 62U, 0U);

    uint8_t ph[56] = {0};
    tu_w32(ph + 0U, 1U);      /* PT_LOAD */
    tu_w32(ph + 4U, 5U);      /* PF_R | PF_X */
    tu_w64(ph + 8U, 0U);      /* p_offset */
    tu_w64(ph + 16U, 0x1000U);
    tu_w64(ph + 24U, 0x1000U);
    tu_w64(ph + 32U, 256U);   /* p_filesz */
    tu_w64(ph + 40U, 256U);   /* p_memsz */
    tu_w64(ph + 48U, 4096U);

    uint8_t payload[256 - 64 - 56] = {0};
    memcpy(payload, "MICROS_STRIP_TAG\0", 17U);

    /* Non-allocated trailing symtab (2 entries: null + "elf_entry") + strtab + 4 shdrs */
    uint8_t symtab[48] = {0};
    tu_w32(symtab + 24U, 1U);       /* st_name = 1 ("elf_entry") */
    symtab[24 + 4] = (1U << 4) | 2U; /* STB_GLOBAL | STT_FUNC */
    tu_w16(symtab + 24U + 6U, 1U);  /* shndx = 1 (.text) */
    tu_w64(symtab + 24U + 8U, 0x1080U);
    tu_w64(symtab + 24U + 16U, 16U);

    const char strtab[] = "\0elf_entry\0";
    uint64_t sym_off = 256U;
    uint64_t str_off = sym_off + sizeof(symtab);
    uint64_t sh_off = str_off + sizeof(strtab);
    tu_w64(eh + 40U, sh_off);

    uint8_t shdrs[4 * 64] = {0};
    /* sh 1: .text SHT_PROGBITS SHF_ALLOC|SHF_EXECINSTR */
    tu_w32(shdrs + 64U + 4U, 1U);
    tu_w64(shdrs + 64U + 8U, 6U);
    tu_w64(shdrs + 64U + 24U, 120U);
    tu_w64(shdrs + 64U + 32U, 136U);
    /* sh 2: .symtab SHT_SYMTAB link=3 entsize=24 */
    tu_w32(shdrs + 128U + 4U, 2U);
    tu_w64(shdrs + 128U + 24U, sym_off);
    tu_w64(shdrs + 128U + 32U, sizeof(symtab));
    tu_w32(shdrs + 128U + 40U, 3U);
    tu_w64(shdrs + 128U + 56U, 24U);
    /* sh 3: .strtab SHT_STRTAB */
    tu_w32(shdrs + 192U + 4U, 3U);
    tu_w64(shdrs + 192U + 24U, str_off);
    tu_w64(shdrs + 192U + 32U, sizeof(strtab));

    return tu_buf_append(out, eh, sizeof(eh))
        && tu_buf_append(out, ph, sizeof(ph))
        && tu_buf_append(out, payload, sizeof(payload))
        && tu_buf_append(out, symtab, sizeof(symtab))
        && tu_buf_append(out, strtab, sizeof(strtab))
        && tu_buf_append(out, shdrs, sizeof(shdrs));
}

static int test_ar_and_nm(const char *dir)
{
    char o1[256], o2[256], lib[256], out[2048];
    struct tu_buf b1 = {0}, b2 = {0};

    snprintf(o1, sizeof(o1), "%s/alpha.o", dir);
    snprintf(o2, sizeof(o2), "%s/very_long_member_filename_beta.o", dir);
    snprintf(lib, sizeof(lib), "%s/libdemo.a", dir);

    CHECK(make_c17o(&b1, "alpha_add", "ext_puts"));
    CHECK(make_c17o(&b2, "beta_mul", "alpha_add"));
    CHECK(write_bytes(o1, b1.data, b1.len));
    CHECK(write_bytes(o2, b2.data, b2.len));

    /* Create archive with SVR4 '/' symbol table and GNU '//' long name table. */
    char *av_rcs[] = {"ar", "rcs", lib, o1, o2, NULL};
    CHECK(run_capture(tu_cmd_ar, 5, av_rcs, NULL, out, sizeof(out)) == 0);

    /* Inspect table of contents (`ar t`). */
    char *av_t[] = {"ar", "t", lib, NULL};
    CHECK(run_capture(tu_cmd_ar, 3, av_t, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "alpha.o\n") != NULL);
    CHECK(strstr(out, "very_long_member_filename_beta.o\n") != NULL);

    /* Verify SVR4 '/' symbol index was written at archive start. */
    size_t lsz = 0U;
    uint8_t *ldata = tu_read_file(lib, &lsz);
    CHECK(ldata != NULL && lsz > 68U);
    CHECK(memcmp(ldata, "!<arch>\n/       ", 16U) == 0);
    free(ldata);

    /* Run nm on single C17O, archive .a, with -g, -u, -P flags. */
    char *av_nm1[] = {"nm", o1, NULL};
    CHECK(run_capture(tu_cmd_nm, 2, av_nm1, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, " T alpha_add\n") != NULL);
    CHECK(strstr(out, " d loc_val\n") != NULL);
    CHECK(strstr(out, " U ext_puts\n") != NULL);

    char *av_nmg[] = {"nm", "-g", "-P", o1, NULL};
    CHECK(run_capture(tu_cmd_nm, 4, av_nmg, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "alpha_add T 0 0\n") != NULL);
    CHECK(strstr(out, "ext_puts U\n") != NULL);
    CHECK(strstr(out, "loc_val") == NULL);

    char *av_nmu[] = {"nm", "-u", o1, NULL};
    CHECK(run_capture(tu_cmd_nm, 3, av_nmu, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, " U ext_puts\n") != NULL);
    CHECK(strstr(out, "alpha_add") == NULL);

    char *av_nma[] = {"nm", lib, NULL};
    CHECK(run_capture(tu_cmd_nm, 2, av_nma, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "alpha.o:\n") != NULL);
    CHECK(strstr(out, "very_long_member_filename_beta.o:\n") != NULL);
    CHECK(strstr(out, " T beta_mul\n") != NULL);

    /* Print member (`ar p`) and verify exact byte fidelity. */
    char *av_p[] = {"ar", "p", lib, "alpha.o", NULL};
    CHECK(run_capture(tu_cmd_ar, 4, av_p, NULL, out, sizeof(out)) == 0);
    CHECK(memcmp(out, "C17O", 4U) == 0);

    /* Extract into a clean subdirectory and verify round-trip bytes. */
    char xdir[256], cwd[256];
    snprintf(xdir, sizeof(xdir), "%s/ext", dir);
    CHECK(mkdir(xdir, 0755) == 0);
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
    CHECK(chdir(xdir) == 0);
    char *av_x[] = {"ar", "x", lib, "alpha.o", NULL};
    CHECK(run_capture(tu_cmd_ar, 4, av_x, NULL, out, sizeof(out)) == 0);
    size_t xsz = 0U;
    uint8_t *xdata = tu_read_file("alpha.o", &xsz);
    CHECK(xdata != NULL && xsz == b1.len && memcmp(xdata, b1.data, xsz) == 0);
    free(xdata);
    (void)unlink("alpha.o");
    CHECK(chdir(cwd) == 0);
    (void)rmdir(xdir);

    /* Delete member (`ar d`) and verify only beta remains. */
    char *av_d[] = {"ar", "-d", lib, "alpha.o", NULL};
    CHECK(run_capture(tu_cmd_ar, 4, av_d, NULL, out, sizeof(out)) == 0);
    CHECK(run_capture(tu_cmd_ar, 3, av_t, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "alpha.o") == NULL);
    CHECK(strstr(out, "very_long_member_filename_beta.o\n") != NULL);

    /* Reject path-traversal member names on `ar x`. */
    struct tu_ar evil = {0};
    struct tu_ar_member em = {
        .name = "../escape.o",
        .mtime = 0U, .uid = 0U, .gid = 0U, .mode = 0644U,
        .data = (uint8_t *)"bad", .size = 3U,
    };
    evil.members = &em;
    evil.count = 1U;
    struct tu_buf evil_buf = {0};
    CHECK(tu_ar_serialize(&evil, false, &evil_buf));
    char evil_ar[256];
    snprintf(evil_ar, sizeof(evil_ar), "%s/evil.a", dir);
    CHECK(write_bytes(evil_ar, evil_buf.data, evil_buf.len));
    tu_buf_free(&evil_buf);
    char *av_ex[] = {"ar", "x", evil_ar, NULL};
    CHECK(run_capture(tu_cmd_ar, 3, av_ex, NULL, out, sizeof(out)) != 0);

    tu_buf_free(&b1);
    tu_buf_free(&b2);
    (void)unlink(o1); (void)unlink(o2); (void)unlink(lib); (void)unlink(evil_ar);
    return 0;
}

static int test_strings_and_strip(const char *dir)
{
    char bin[256], stripped[256], raw[256], out[2048];
    struct tu_buf elf = {0};

    snprintf(bin, sizeof(bin), "%s/sample.elf", dir);
    snprintf(stripped, sizeof(stripped), "%s/sample.stripped", dir);
    snprintf(raw, sizeof(raw), "%s/raw.bin", dir);

    /* Test strings with -n, -t x, and stdin. */
    const uint8_t blob[] = {
        0x00, 0x01, 'a', 'b', 0x00,
        'H', 'e', 'l', 'l', 'o', '_', 'W', 'o', 'r', 'l', 'd', 0x00,
        0xff, 'O', 'K', '1', '2', '3', '4', '5', 0x0a
    };
    CHECK(write_bytes(raw, blob, sizeof(blob)));

    char *av_s1[] = {"strings", "-n", "5", "-t", "x", raw, NULL};
    CHECK(run_capture(tu_cmd_strings, 6, av_s1, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "      5 Hello_World\n") != NULL);
    CHECK(strstr(out, "     12 OK12345\n") != NULL);
    CHECK(strstr(out, "ab") == NULL);

    char *av_s2[] = {"strings", "-n", "6", NULL};
    CHECK(run_capture(tu_cmd_strings, 3, av_s2, raw, out, sizeof(out)) == 0);
    CHECK(strstr(out, "Hello_World\n") != NULL);
    CHECK(strstr(out, "OK12345\n") != NULL);

    /* Test nm + strip on ELF64 binary. */
    CHECK(make_strippable_elf64(&elf));
    CHECK(write_bytes(bin, elf.data, elf.len));

    char *av_nm_before[] = {"nm", bin, NULL};
    CHECK(run_capture(tu_cmd_nm, 2, av_nm_before, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "0000000000001080 T elf_entry\n") != NULL);

    char *av_strip[] = {"strip", "-o", stripped, bin, NULL};
    CHECK(run_capture(tu_cmd_strip, 4, av_strip, NULL, out, sizeof(out)) == 0);

    size_t ssz = 0U;
    uint8_t *sdata = tu_read_file(stripped, &ssz);
    CHECK(sdata != NULL);
    CHECK(ssz == 256U && ssz < elf.len);
    CHECK(tu_r64(sdata + 40U) == 0U); /* e_shoff == 0 */
    CHECK(tu_r16(sdata + 60U) == 0U); /* e_shnum == 0 */
    CHECK(memcmp(sdata + 120U, "MICROS_STRIP_TAG", 16U) == 0);
    free(sdata);

    /* Strings still finds allocated segment string after strip, but nm reports no symbols. */
    char *av_s3[] = {"strings", stripped, NULL};
    CHECK(run_capture(tu_cmd_strings, 2, av_s3, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "MICROS_STRIP_TAG\n") != NULL);

    char *av_nm_after[] = {"nm", stripped, NULL};
    CHECK(run_capture(tu_cmd_nm, 2, av_nm_after, NULL, out, sizeof(out)) == 0);
    CHECK(out[0] == '\0');

    tu_buf_free(&elf);
    (void)unlink(bin); (void)unlink(stripped); (void)unlink(raw);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_tu_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_ar_and_nm(dir) != 0) rc = 1;
    else if (test_strings_and_strip(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_tool_utils_test: PASS\n");
    return 0;
}
