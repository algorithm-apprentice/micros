#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_tool_utils/tu_core.h"
#include "micros/mfs.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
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

    /* Verify SVR4 '/' symbol index header AND decode big-endian member offsets accurately. */
    size_t lsz = 0U;
    uint8_t *ldata = tu_read_file(lib, &lsz);
    CHECK(ldata != NULL && lsz > 80U);
    CHECK(memcmp(ldata, "!<arch>\n/       ", 16U) == 0);
    const uint8_t *sym_body = ldata + TU_AR_MAGIC_LEN + TU_AR_HDR_LEN;
    uint32_t sym_n = ((uint32_t)sym_body[0] << 24) | ((uint32_t)sym_body[1] << 16)
        | ((uint32_t)sym_body[2] << 8) | (uint32_t)sym_body[3];
    CHECK(sym_n == 2U);
    uint32_t off0 = ((uint32_t)sym_body[4] << 24) | ((uint32_t)sym_body[5] << 16)
        | ((uint32_t)sym_body[6] << 8) | (uint32_t)sym_body[7];
    uint32_t off1 = ((uint32_t)sym_body[8] << 24) | ((uint32_t)sym_body[9] << 16)
        | ((uint32_t)sym_body[10] << 8) | (uint32_t)sym_body[11];
    CHECK(off0 < lsz - TU_AR_HDR_LEN && memcmp(ldata + off0, "alpha.o/", 8U) == 0);
    CHECK(off1 < lsz - TU_AR_HDR_LEN && ldata[off1] == '/' && ldata[off1 + 58U] == '`');
    const char *sname0 = (const char *)(sym_body + 12U);
    CHECK(strcmp(sname0, "alpha_add") == 0);
    CHECK(strcmp(sname0 + strlen(sname0) + 1U, "beta_mul") == 0);
    free(ldata);

    /* ar r (without -s) must preserve an existing SVR4 '/' symbol table. */
    char *av_r_keep[] = {"ar", "r", lib, o1, NULL};
    CHECK(run_capture(tu_cmd_ar, 4, av_r_keep, NULL, out, sizeof(out)) == 0);
    ldata = tu_read_file(lib, &lsz);
    CHECK(ldata != NULL && lsz > 68U && memcmp(ldata, "!<arch>\n/       ", 16U) == 0);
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

static int test_review_regressions(const char *dir)
{
    char out[1024];

    /* 1. strings -t "" must not read past NUL terminator (ASan check) and must fail cleanly. */
    char *av_st_empty[] = {"strings", "-t", "", NULL};
    CHECK(run_capture(tu_cmd_strings, 3, av_st_empty, NULL, out, sizeof(out)) != 0);

    /* 2. Crafted ELF64 PT_LOAD with p_off near UINT64_MAX must not wrap in elf_va_to_off(). */
    uint8_t bad_elf[256];
    memset(bad_elf, 0, sizeof(bad_elf));
    bad_elf[0] = 0x7f; bad_elf[1] = 'E'; bad_elf[2] = 'L'; bad_elf[3] = 'F';
    bad_elf[4] = 2; bad_elf[5] = 1; bad_elf[6] = 1;
    tu_w16(bad_elf + 16U, 3U);   /* ET_DYN */
    tu_w16(bad_elf + 18U, 243U);
    tu_w32(bad_elf + 20U, 1U);
    tu_w64(bad_elf + 32U, 64U);  /* e_phoff */
    tu_w16(bad_elf + 54U, 56U);
    tu_w16(bad_elf + 56U, 2U);   /* 2 phdrs: PT_LOAD (wrapped p_off) + PT_DYNAMIC */
    /* PHDR 0: PT_LOAD with wrapping p_off = UINT64_MAX - 0xff, p_va = 0, p_filesz = 0x1000 */
    tu_w32(bad_elf + 64U, 1U);
    tu_w64(bad_elf + 64U + 8U, UINT64_MAX - 0xffU);
    tu_w64(bad_elf + 64U + 16U, 0U);
    tu_w64(bad_elf + 64U + 32U, 0x1000U);
    tu_w64(bad_elf + 64U + 40U, 0x1000U);
    /* PHDR 1: PT_DYNAMIC pointing to bytes 176..255 */
    tu_w32(bad_elf + 120U, 2U);
    tu_w64(bad_elf + 120U + 8U, 176U);
    tu_w64(bad_elf + 120U + 32U, 80U);
    tu_w64(bad_elf + 176U, 4U); tu_w64(bad_elf + 184U, 0x100U); /* DT_HASH -> va 0x100 (wraps to 0!) */
    tu_w64(bad_elf + 192U, 5U); tu_w64(bad_elf + 200U, 0x100U); /* DT_STRTAB */
    tu_w64(bad_elf + 208U, 6U); tu_w64(bad_elf + 216U, 0x100U); /* DT_SYMTAB */
    tu_w64(bad_elf + 224U, 10U); tu_w64(bad_elf + 232U, 16U);   /* DT_STRSZ */
    tu_w64(bad_elf + 240U, 0U); tu_w64(bad_elf + 248U, 0U);     /* DT_NULL */
    struct tu_sym *syms = NULL;
    size_t sc = 0U;
    bool rec = false;
    CHECK(tu_collect_obj_symbols(bad_elf, sizeof(bad_elf), &syms, &sc, &rec) && rec && sc == 0U);
    tu_syms_free(syms, sc);

    /* 3a. strip rejects e_phoff < 64. */
    char bad_ph[256], out_ph[256];
    snprintf(bad_ph, sizeof(bad_ph), "%s/bad_ph.elf", dir);
    snprintf(out_ph, sizeof(out_ph), "%s/bad_ph.out", dir);
    uint8_t overlap_elf[128] = {0};
    overlap_elf[0] = 0x7f; overlap_elf[1] = 'E'; overlap_elf[2] = 'L'; overlap_elf[3] = 'F';
    overlap_elf[4] = 2; overlap_elf[5] = 1; overlap_elf[6] = 1;
    tu_w16(overlap_elf + 16U, 2U);
    tu_w64(overlap_elf + 32U, 32U); /* overlaps ELF header! */
    tu_w16(overlap_elf + 54U, 56U);
    tu_w16(overlap_elf + 56U, 1U);
    CHECK(write_bytes(bad_ph, overlap_elf, sizeof(overlap_elf)));
    char *av_st_bad[] = {"strip", "-o", out_ph, bad_ph, NULL};
    CHECK(run_capture(tu_cmd_strip, 4, av_st_bad, NULL, out, sizeof(out)) != 0);
    (void)unlink(bad_ph);
    (void)unlink(out_ph);

    /* 3b. strip preserves non-PT_LOAD file-backed PHDR (e.g. PT_NOTE) past PT_LOAD. */
    char note_elf[256], note_out[256];
    snprintf(note_elf, sizeof(note_elf), "%s/note.elf", dir);
    snprintf(note_out, sizeof(note_out), "%s/note.stripped", dir);
    uint8_t nbuf[384] = {0};
    nbuf[0] = 0x7f; nbuf[1] = 'E'; nbuf[2] = 'L'; nbuf[3] = 'F';
    nbuf[4] = 2; nbuf[5] = 1; nbuf[6] = 1;
    tu_w16(nbuf + 16U, 2U);
    tu_w64(nbuf + 32U, 64U);
    tu_w64(nbuf + 40U, 320U); /* trailing shdr at 320 */
    tu_w16(nbuf + 54U, 56U);
    tu_w16(nbuf + 56U, 2U);   /* PT_LOAD (0..256) + PT_NOTE (256..288) */
    tu_w16(nbuf + 58U, 64U);
    tu_w16(nbuf + 60U, 1U);
    tu_w32(nbuf + 64U, 1U); tu_w32(nbuf + 68U, 5U);
    tu_w64(nbuf + 72U, 0U); tu_w64(nbuf + 96U, 256U); tu_w64(nbuf + 104U, 256U);
    tu_w32(nbuf + 120U, 4U); /* PT_NOTE */
    tu_w64(nbuf + 128U, 256U); tu_w64(nbuf + 152U, 32U); tu_w64(nbuf + 160U, 32U);
    memcpy(nbuf + 256U, "NOTE_PAYLOAD_KEEP", 17U);
    CHECK(write_bytes(note_elf, nbuf, sizeof(nbuf)));
    char *av_st_note[] = {"strip", "-o", note_out, note_elf, NULL};
    CHECK(run_capture(tu_cmd_strip, 4, av_st_note, NULL, out, sizeof(out)) == 0);
    size_t nsz = 0U;
    uint8_t *ndata = tu_read_file(note_out, &nsz);
    CHECK(ndata != NULL && nsz == 288U && memcmp(ndata + 256U, "NOTE_PAYLOAD_KEEP", 17U) == 0);
    free(ndata);
    (void)unlink(note_elf);
    (void)unlink(note_out);

    /* 4. ar rejects empty member names on parse, rejects '.' on extract, and refuses to clobber a directory. */
    const char empty_name_ar[] = "!<arch>\n                0           0     0     644     0         `\n";
    struct tu_ar parsed = {0};
    CHECK(!tu_ar_parse((const uint8_t *)empty_name_ar, sizeof(empty_name_ar) - 1U, &parsed));

    struct tu_ar dot_ar = {0};
    struct tu_ar_member dm = {
        .name = ".",
        .mtime = UINT64_MAX, /* also verifies huge/wrapped mtime clamps cleanly */
        .uid = 0U, .gid = 0U, .mode = 0644U,
        .data = (uint8_t *)"ok", .size = 2U,
    };
    dot_ar.members = &dm;
    dot_ar.count = 1U;
    struct tu_buf dot_buf = {0};
    CHECK(tu_ar_serialize(&dot_ar, false, &dot_buf));
    char dot_path[256];
    snprintf(dot_path, sizeof(dot_path), "%s/dot.a", dir);
    CHECK(write_bytes(dot_path, dot_buf.data, dot_buf.len));
    tu_buf_free(&dot_buf);
    char *av_dot_x[] = {"ar", "x", dot_path, NULL};
    CHECK(run_capture(tu_cmd_ar, 3, av_dot_x, NULL, out, sizeof(out)) != 0);
    (void)unlink(dot_path);

    /* ar r on an existing directory must fail (EISDIR, not ENOENT) instead of treating it as new. */
    char *av_dir_r[] = {"ar", "rc", (char *)dir, NULL};
    CHECK(run_capture(tu_cmd_ar, 3, av_dir_r, NULL, out, sizeof(out)) != 0);
    return 0;
}

static int test_gzip_deflate_and_cli(const char *dir)
{
    /* 1. IEEE 802.3 CRC-32 check value ("123456789" -> 0xcbf43926). */
    CHECK(tu_crc32((const uint8_t *)"123456789", 9U) == UINT32_C(0xcbf43926));
    CHECK(tu_crc32((const uint8_t *)"", 0U) == UINT32_C(0x00000000));

    /* 2. DEFLATE/gzip round-trips: empty, small, RLE overlapping LZ77, structured text,
     *    incompressible PRNG (triggers stored fallback), and multi-block (>90 KiB) at levels 0, 1, 6, 9. */
    const uint8_t empty_in[1] = {0};
    struct tu_buf gz = {0};
    struct tu_buf dec = {0};
    char err[96] = {0};

    CHECK(tu_gzip_compress(empty_in, 0U, 6, "empty.txt", 12345U, &gz));
    CHECK(tu_gzip_decompress(gz.data, gz.len, &dec, 1024U * 1024U, err, sizeof(err)));
    CHECK(dec.len == 0U);
    tu_buf_free(&gz);
    tu_buf_free(&dec);

    /* Overlapping LZ77 RLE (dist=1, len>258) */
    size_t rle_len = 8192U;
    uint8_t *rle_in = (uint8_t *)malloc(rle_len);
    CHECK(rle_in != NULL);
    memset(rle_in, 'A', rle_len);
    for (int lvl = 0; lvl <= 9; lvl = (lvl == 0 ? 1 : (lvl == 1 ? 6 : (lvl == 6 ? 9 : 10)))) {
        CHECK(tu_gzip_compress(rle_in, rle_len, lvl, "rle.bin", 0U, &gz));
        if (lvl >= 1) {
            CHECK(gz.len < 200U); /* massive compression ratio on RLE */
        }
        CHECK(tu_gzip_decompress(gz.data, gz.len, &dec, 1024U * 1024U, err, sizeof(err)));
        CHECK(dec.len == rle_len && memcmp(dec.data, rle_in, rle_len) == 0);
        tu_buf_free(&gz);
        tu_buf_free(&dec);
    }
    free(rle_in);

    /* Multi-block (>90 KiB) mixed repetitive + pseudo-random payload exercising stored, fixed, dynamic blocks */
    size_t big_len = 96000U;
    uint8_t *big_in = (uint8_t *)malloc(big_len);
    CHECK(big_in != NULL);
    uint32_t rng = UINT32_C(0x12345678);
    for (size_t i = 0U; i < big_len; ++i) {
        if (i < 40000U) {
            static const char sample[] = "micros RISC-V64 POSIX.1-2024 microkernel DEFLATE test line 0123456789!\n";
            big_in[i] = (uint8_t)sample[i % (sizeof(sample) - 1U)];
        } else if (i < 65000U) {
            rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
            big_in[i] = (uint8_t)(rng >> 24);
        } else {
            big_in[i] = (uint8_t)((i * 7U) % 23U + 'a');
        }
    }
    CHECK(tu_gzip_compress(big_in, big_len, 6, "mixed.dat", 99U, &gz));
    CHECK(gz.len < big_len / 2U); /* must achieve real compression */
    CHECK(tu_gzip_decompress(gz.data, gz.len, &dec, 1024U * 1024U, err, sizeof(err)));
    CHECK(dec.len == big_len && memcmp(dec.data, big_in, big_len) == 0);
    tu_buf_free(&gz);
    tu_buf_free(&dec);
    free(big_in);

    /* 3. Multi-member concatenated gzip stream + optional RFC 1952 headers (FEXTRA, FNAME, FCOMMENT, FHCRC). */
    struct tu_buf m1 = {0}, m2 = {0}, combo = {0};
    const char *p1 = "first-member-payload-";
    const char *p2 = "second-member-payload!";
    /* Build m1 manually with FTEXT|FHCRC|FEXTRA|FNAME|FCOMMENT flags */
    uint8_t m1_hdr[10] = {0x1f, 0x8b, 8, 0x1f, 0, 0, 0, 0, 0, 3};
    CHECK(tu_buf_append(&m1, m1_hdr, 10U));
    uint8_t xtra[6] = {4, 0, 'M', 'C', 1, 2};
    CHECK(tu_buf_append(&m1, xtra, sizeof(xtra)));
    CHECK(tu_buf_append(&m1, "m1.txt", 7U));
    CHECK(tu_buf_append(&m1, "hdr-comment", 12U));
    uint16_t hcrc = (uint16_t)(tu_crc32(m1.data, m1.len) & 0xffffU);
    uint8_t hc_bytes[2];
    tu_w16(hc_bytes, hcrc);
    CHECK(tu_buf_append(&m1, hc_bytes, 2U));
    CHECK(tu_deflate_compress((const uint8_t *)p1, strlen(p1), 6, &m1));
    uint8_t trl[8];
    tu_w32(trl, tu_crc32((const uint8_t *)p1, strlen(p1)));
    tu_w32(trl + 4U, (uint32_t)strlen(p1));
    CHECK(tu_buf_append(&m1, trl, 8U));

    CHECK(tu_gzip_compress((const uint8_t *)p2, strlen(p2), 9, NULL, 0U, &m2));
    CHECK(tu_buf_append(&combo, m1.data, m1.len));
    CHECK(tu_buf_append(&combo, m2.data, m2.len));
    CHECK(tu_gzip_decompress(combo.data, combo.len, &dec, 1024U * 1024U, err, sizeof(err)));
    CHECK(dec.len == strlen(p1) + strlen(p2));
    CHECK(memcmp(dec.data, "first-member-payload-second-member-payload!", dec.len) == 0);

    /* Corrupt header CRC, trailer CRC, trailer ISIZE, reserved flag, and truncated stream must fail. */
    combo.data[10 + 6 + 7 + 12] ^= 0x01U; /* corrupt FHCRC */
    tu_buf_free(&dec);
    CHECK(!tu_gzip_decompress(combo.data, combo.len, &dec, 1024U * 1024U, err, sizeof(err)));
    combo.data[10 + 6 + 7 + 12] ^= 0x01U;

    combo.data[combo.len - 6U] ^= 0x80U; /* corrupt member-2 CRC */
    tu_buf_free(&dec);
    CHECK(!tu_gzip_decompress(combo.data, combo.len, &dec, 1024U * 1024U, err, sizeof(err)));
    combo.data[combo.len - 6U] ^= 0x80U;

    combo.data[combo.len - 1U] ^= 0x01U; /* corrupt member-2 ISIZE */
    tu_buf_free(&dec);
    CHECK(!tu_gzip_decompress(combo.data, combo.len, &dec, 1024U * 1024U, err, sizeof(err)));
    combo.data[combo.len - 1U] ^= 0x01U;

    combo.data[3] |= 0x20U; /* reserved flag bit */
    tu_buf_free(&dec);
    CHECK(!tu_gzip_decompress(combo.data, combo.len, &dec, 1024U * 1024U, err, sizeof(err)));
    combo.data[3] &= (uint8_t)~0x20U;

    tu_buf_free(&dec);
    CHECK(!tu_gzip_decompress(combo.data, combo.len - 10U, &dec, 1024U * 1024U, err, sizeof(err)));

    /* Max output cap must fail cleanly on zip-bomb style expansion. */
    tu_buf_free(&dec);
    CHECK(!tu_gzip_decompress(combo.data, combo.len, &dec, 10U, err, sizeof(err)));

    tu_buf_free(&m1);
    tu_buf_free(&m2);
    tu_buf_free(&combo);
    tu_buf_free(&dec);

    /* 4. Real externally produced RFC 1952 fixed-Huffman (BTYPE=1) and dynamic-Huffman (BTYPE=2) streams. */
    const uint8_t ext_gz_fixed[] = {
        0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff,
        0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0xcd, 0x4c, 0x2e,
        0xca, 0x2f, 0x56, 0x48, 0xaf, 0xca, 0x2c, 0xe0, 0xca, 0x20,
        0x4b, 0x04, 0x00, 0xa6, 0x12, 0xd2, 0x4b, 0x48, 0x00, 0x00, 0x00
    };
    CHECK(tu_gzip_decompress(ext_gz_fixed, sizeof(ext_gz_fixed), &dec, 1024U, err, sizeof(err)));
    CHECK(dec.len == 72U && memcmp(dec.data, "hello micros gzip\nhello micros gzip\nhello micros gzip\nhello micros gzip\n", 72U) == 0);
    tu_buf_free(&dec);

    const uint8_t ext_gz_dyn[] = {
        0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x03,
        0x05, 0xc1, 0xcb, 0xae, 0x82, 0x30, 0x14, 0x05, 0xd0, 0x5f,
        0xd9, 0xce, 0x41, 0x85, 0x10, 0x1d, 0x1b, 0x84, 0xd8, 0x44,
        0x85, 0xdc, 0x12, 0xe3, 0xb4, 0x29, 0x25, 0x1c, 0xed, 0x83,
        0x9c, 0x16, 0x8d, 0x7f, 0x7f, 0xd7, 0x72, 0xa4, 0x39, 0x44,
        0x50, 0x84, 0x82, 0xb6, 0x46, 0x79, 0xf4, 0x9d, 0x14, 0xcf,
        0x6d, 0x91, 0x97, 0xfb, 0xb2, 0xc2, 0x9f, 0x90, 0x75, 0xfe,
        0x38, 0x54, 0x70, 0xa4, 0x39, 0xbc, 0x0d, 0x7b, 0x63, 0xd1,
        0x49, 0x7c, 0x29, 0xcd, 0x98, 0xc2, 0xca, 0x98, 0x15, 0xa7,
        0x98, 0xe1, 0x41, 0x9c, 0x44, 0x97, 0xdf, 0x4d, 0xc2, 0x50,
        0xf7, 0x3b, 0xd1, 0x67, 0x78, 0x85, 0x95, 0xbd, 0xb2, 0x66,
        0xc4, 0xad, 0x95, 0x19, 0xbc, 0x4a, 0xf4, 0x31, 0xa8, 0x8b,
        0x23, 0x74, 0x70, 0x0b, 0x59, 0xc3, 0x19, 0x94, 0x1f, 0x31,
        0xfe, 0xbc, 0x72, 0xa4, 0x71, 0x59, 0xa7, 0xc9, 0x29, 0x8f,
        0x73, 0xd3, 0x5e, 0x4f, 0x43, 0x03, 0x1d, 0xdc, 0xc2, 0x26,
        0x46, 0x0a, 0x7e, 0x03, 0x47, 0x9a, 0x43, 0x04, 0x45, 0x28,
        0x68, 0x6b, 0x94, 0x47, 0xdf, 0x49, 0xf1, 0xdc, 0x16, 0x79,
        0xb9, 0x2f, 0x2b, 0xfc, 0x09, 0x59, 0xe7, 0x8f, 0x43, 0x05,
        0x47, 0x9a, 0xc3, 0xdb, 0xb0, 0x37, 0x16, 0x9d, 0xc4, 0x97,
        0xd2, 0x8c, 0x29, 0xac, 0x8c, 0x59, 0x71, 0x8a, 0x19, 0x1e,
        0xc4, 0x49, 0x74, 0xf9, 0xdd, 0x24, 0x0c, 0x75, 0xbf, 0x13,
        0x7d, 0x86, 0x57, 0x58, 0xd9, 0x2b, 0x6b, 0x46, 0xdc, 0x5a,
        0x99, 0xc1, 0xab, 0x44, 0x1f, 0x83, 0xba, 0x38, 0x42, 0x07,
        0xb7, 0x90, 0x35, 0x9c, 0x41, 0xf9, 0x11, 0xe3, 0xcf, 0x2b,
        0x47, 0x1a, 0x97, 0x75, 0x9a, 0x9c, 0xf2, 0x38, 0x37, 0xed,
        0xf5, 0x34, 0x34, 0xd0, 0xc1, 0x2d, 0x6c, 0x62, 0xa4, 0xe0,
        0x37, 0xf8, 0x07, 0x21, 0x3e, 0xd6, 0xd6, 0x50, 0x01, 0x00, 0x00
    };
    const char *dyn_want =
        "micros is a clean POSIX.1-2024 RISC-V64 microkernel OS with four harts, "
        "VirtIO-Net TCP/IP, journaled MFS, native C17 compiler, and dynamic Huffman DEFLATE compression! "
        "micros is a clean POSIX.1-2024 RISC-V64 microkernel OS with four harts, "
        "VirtIO-Net TCP/IP, journaled MFS, native C17 compiler, and dynamic Huffman DEFLATE compression! ";
    CHECK(tu_gzip_decompress(ext_gz_dyn, sizeof(ext_gz_dyn), &dec, 1024U, err, sizeof(err)));
    CHECK(dec.len == strlen(dyn_want) && memcmp(dec.data, dyn_want, dec.len) == 0);
    tu_buf_free(&dec);

    /* 5. CLI tests: gzip -k, -t, -l, zcat, gunzip, stdin/stdout pipe, and overwrite protection. */
    char fraw[256], fgz[256], out[2048];
    snprintf(fraw, sizeof(fraw), "%s/sample.txt", dir);
    snprintf(fgz, sizeof(fgz), "%s/sample.txt.gz", dir);
    const char *txt = "gzip cli verification line! gzip cli verification line! gzip cli verification line!\n";
    CHECK(write_bytes(fraw, (const uint8_t *)txt, strlen(txt)));

    char *av_gz[] = {"gzip", "-k", "-9", fraw, NULL};
    CHECK(run_capture(tu_cmd_gzip, 4, av_gz, NULL, out, sizeof(out)) == 0);
    CHECK(access(fraw, F_OK) == 0 && access(fgz, F_OK) == 0);

    /* Without -f, re-compressing over existing .gz must fail. */
    char *av_gz_dup[] = {"gzip", "-k", fraw, NULL};
    CHECK(run_capture(tu_cmd_gzip, 3, av_gz_dup, NULL, out, sizeof(out)) != 0);

    /* gzip -t verifies integrity. */
    char *av_t[] = {"gzip", "-t", fgz, NULL};
    CHECK(run_capture(tu_cmd_gzip, 3, av_t, NULL, out, sizeof(out)) == 0);

    /* gzip -l lists compressed/uncompressed sizes and filename. */
    char *av_l[] = {"gzip", "-l", fgz, NULL};
    CHECK(run_capture(tu_cmd_gzip, 3, av_l, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "sample.txt") != NULL && strstr(out, "ratio") != NULL);

    /* zcat prints decompressed content to stdout without removing .gz. */
    char *av_zc[] = {"zcat", fgz, NULL};
    CHECK(run_capture(tu_cmd_zcat, 2, av_zc, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, txt) == 0 && access(fgz, F_OK) == 0);

    /* gunzip -f overwrites sample.txt and unlinks sample.txt.gz. */
    char *av_gu[] = {"gunzip", "-f", fgz, NULL};
    CHECK(run_capture(tu_cmd_gunzip, 3, av_gu, NULL, out, sizeof(out)) == 0);
    CHECK(access(fgz, F_OK) != 0 && access(fraw, F_OK) == 0);
    size_t rsz = 0U;
    uint8_t *rdata = tu_read_file(fraw, &rsz);
    CHECK(rdata != NULL && rsz == strlen(txt) && memcmp(rdata, txt, rsz) == 0);
    free(rdata);

    /* Stdin -> stdout gzip -c | gunzip -c via temp file */
    char fpipe[256];
    snprintf(fpipe, sizeof(fpipe), "%s/pipe.gz", dir);
    char *av_p1[] = {"gzip", "-c", fraw, NULL};
    int saved_out = dup(STDOUT_FILENO);
    CHECK(saved_out >= 0);
    int pfd = open(fpipe, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(pfd >= 0);
    CHECK(dup2(pfd, STDOUT_FILENO) >= 0);
    (void)close(pfd);
    CHECK(tu_cmd_gzip(3, av_p1) == 0);
    (void)fflush(stdout);
    CHECK(dup2(saved_out, STDOUT_FILENO) >= 0);
    (void)close(saved_out);

    char *av_p2[] = {"gunzip", "-c", NULL};
    CHECK(run_capture(tu_cmd_gunzip, 2, av_p2, fpipe, out, sizeof(out)) == 0);
    CHECK(strcmp(out, txt) == 0);

    (void)unlink(fraw);
    (void)unlink(fgz);
    (void)unlink(fpipe);

    /* 6. Review regressions:
     *    - Cross-member LZ77 back-reference isolation (member 2 cannot copy from member 1).
     *    - out->len > max_out underflow guard in tu_deflate_decompress.
     *    - Invalid RFC 1951 blocks/trees: BTYPE=3, mismatched stored NLEN, oversubscribed/incomplete
     *      dynamic trees, missing EOB (sym 256), sym=16 at idx=0.
     *    - Skewed Fibonacci-weighted frequencies exercising Kraft length-limiting (max_bits=15).
     *    - gzip -l negative ratio in (-1.0%, 0.0%) preserves minus sign.
     *    - gunzip rejects basename-only suffix "/.../.gz" instead of stripping to directory path. */
    {
        /* Member 1: valid "HELLO". Member 2: fixed-Huffman block emitting length=3, dist=1 at pos 0
         * (bitstream LSB-first: BFINAL=1(1), BTYPE=01(2), sym 257=0000001(7 bits MSB->LSB: 1000000),
         * dist 0=00000(5), EOB 256=0000000(7)). */
        struct tu_buf xmem = {0};
        CHECK(tu_gzip_compress((const uint8_t *)"HELLO", 5U, 6, NULL, 0U, &xmem));
        const uint8_t bad_m2_hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
        /* bits: 1(bfinal) 1,0(btype=1) 0,0,0,0,0,0,1(sym257 MSB-first) 0,0,0,0,0(dist0) 0,0,0,0,0,0,0(eob) */
        const uint8_t bad_m2_def[3] = {0x03, 0x02, 0x00};
        uint8_t bad_m2_trl[8];
        tu_w32(bad_m2_trl, tu_crc32((const uint8_t *)"OOO", 3U));
        tu_w32(bad_m2_trl + 4U, 3U);
        CHECK(tu_buf_append(&xmem, bad_m2_hdr, sizeof(bad_m2_hdr)));
        CHECK(tu_buf_append(&xmem, bad_m2_def, sizeof(bad_m2_def)));
        CHECK(tu_buf_append(&xmem, bad_m2_trl, sizeof(bad_m2_trl)));
        CHECK(!tu_gzip_decompress(xmem.data, xmem.len, &dec, 1024U, err, sizeof(err)));
        tu_buf_free(&xmem);
        tu_buf_free(&dec);

        /* out->len > max_out must fail cleanly without size_t underflow. */
        CHECK(tu_buf_append(&dec, "already-too-long", 16U));
        const uint8_t empty_fixed[2] = {0x03, 0x00};
        CHECK(!tu_deflate_decompress(empty_fixed, sizeof(empty_fixed), NULL, &dec, 4U));
        tu_buf_free(&dec);

        /* Invalid RFC 1951 blocks/trees: */
        const uint8_t bad_btype3[2] = {0x07, 0x00}; /* BFINAL=1, BTYPE=11 */
        CHECK(!tu_deflate_decompress(bad_btype3, sizeof(bad_btype3), NULL, &dec, 1024U));
        tu_buf_free(&dec);

        const uint8_t bad_nlen[6] = {0x01, 0x01, 0x00, 0x00, 0x00, 'x'}; /* stored LEN=1, bad NLEN=0 */
        CHECK(!tu_deflate_decompress(bad_nlen, sizeof(bad_nlen), NULL, &dec, 1024U));
        tu_buf_free(&dec);

        /* Exact 17-bit dynamic header (BFINAL=1, BTYPE=2, HLIT=0(257), HDIST=0(1), HCLEN=0(4)):
         * cl_lens for {16, 17, 18, 0} begin at bit 17 (byte[2] bit 1). */
        /* 1. Oversubscribed cl_h: cl = {16:1, 17:1, 18:1, 0:1} -> 4 * 2^-1 = 2 > 1. */
        const uint8_t bad_dyn_over[4] = {0x05, 0x00, 0x92, 0x04};
        CHECK(!tu_deflate_decompress(bad_dyn_over, sizeof(bad_dyn_over), NULL, &dec, 1024U));
        tu_buf_free(&dec);

        /* 2. Incomplete cl_h: cl = {16:2, 17:0, 18:0, 0:0}. */
        const uint8_t bad_dyn_inc[4] = {0x05, 0x00, 0x04, 0x00};
        CHECK(!tu_deflate_decompress(bad_dyn_inc, sizeof(bad_dyn_inc), NULL, &dec, 1024U));
        tu_buf_free(&dec);

        /* 3. sym=16 at idx=0: cl = {16:1, 0:1} (sym 0='0', sym 16='1'), then bit '1' + 2-bit rep 00. */
        const uint8_t bad_dyn_rle16[4] = {0x05, 0x00, 0x02, 0x24};
        CHECK(!tu_deflate_decompress(bad_dyn_rle16, sizeof(bad_dyn_rle16), NULL, &dec, 1024U));
        tu_buf_free(&dec);

        /* 4. Missing EOB (st->lens[256] == 0): cl = {18:1, 0:1}, then sym 18(138) + sym 18(120) = 258 zeros. */
        const uint8_t bad_dyn_no_eob[6] = {0x05, 0x00, 0x80, 0xe4, 0x7f, 0x1b};
        CHECK(!tu_deflate_decompress(bad_dyn_no_eob, sizeof(bad_dyn_no_eob), NULL, &dec, 1024U));
        tu_buf_free(&dec);

        /* Skewed Fibonacci-weighted byte frequencies (F_1..F_17 = 4180 bytes, non-repeating Fisher-Yates
         * shuffle) so LZ77 cannot collapse literals, genuinely forcing raw Huffman depth > 15 and
         * exercising Kraft length-limiting in build_huff_lengths(). */
        static const uint16_t fib_counts[17] = {
            1, 1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 377, 610, 987, 1597
        };
        struct tu_buf skew = {0};
        for (size_t sym = 0U; sym < 17U; ++sym) {
            for (uint16_t k = 0U; k < fib_counts[sym]; ++k) {
                CHECK(tu_buf_putc(&skew, (uint8_t)(0x41U + sym)));
            }
        }
        uint32_t shuf_rng = UINT32_C(0x5a17c3d1);
        for (size_t i = skew.len; i > 1U; --i) {
            shuf_rng = shuf_rng * UINT32_C(1664525) + UINT32_C(1013904223);
            size_t j = (size_t)(shuf_rng % (uint32_t)i);
            uint8_t tmp = skew.data[i - 1U];
            skew.data[i - 1U] = skew.data[j];
            skew.data[j] = tmp;
        }
        CHECK(tu_gzip_compress(skew.data, skew.len, 1, "skew.bin", 0U, &gz));
        CHECK(tu_gzip_decompress(gz.data, gz.len, &dec, 1024U * 1024U, err, sizeof(err)));
        CHECK(dec.len == skew.len && memcmp(dec.data, skew.data, skew.len) == 0);
        tu_buf_free(&skew);
        tu_buf_free(&gz);
        tu_buf_free(&dec);

        /* gzip -l ratio in (-1.0%, 0.0%) must display a minus sign (e.g. "-0.8%"). */
        char finc[256], finc_gz[256];
        snprintf(finc, sizeof(finc), "%s/incomp.bin", dir);
        snprintf(finc_gz, sizeof(finc_gz), "%s/incomp.bin.gz", dir);
        uint8_t incomp[4096];
        uint32_t st_rng = UINT32_C(0x9e3779b9);
        for (size_t i = 0U; i < sizeof(incomp); ++i) {
            st_rng = st_rng * UINT32_C(1664525) + UINT32_C(1013904223);
            incomp[i] = (uint8_t)(st_rng >> 24);
        }
        CHECK(write_bytes(finc, incomp, sizeof(incomp)));
        char *av_inc_gz[] = {"gzip", "-k", finc, NULL};
        CHECK(run_capture(tu_cmd_gzip, 3, av_inc_gz, NULL, out, sizeof(out)) == 0);
        char *av_inc_l[] = {"gzip", "-l", finc_gz, NULL};
        CHECK(run_capture(tu_cmd_gzip, 3, av_inc_l, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "-0.") != NULL);
        (void)unlink(finc);
        (void)unlink(finc_gz);

        /* Basename-only ".gz" file must be rejected by gunzip (unknown suffix) instead of writing directory path. */
        char fdotgz[256];
        snprintf(fdotgz, sizeof(fdotgz), "%s/.gz", dir);
        CHECK(tu_gzip_compress((const uint8_t *)"hi", 2U, 6, NULL, 0U, &gz));
        CHECK(write_bytes(fdotgz, gz.data, gz.len));
        tu_buf_free(&gz);
        char *av_dotgz[] = {"gunzip", fdotgz, NULL};
        CHECK(run_capture(tu_cmd_gunzip, 2, av_dotgz, NULL, out, sizeof(out)) != 0);
        CHECK(access(fdotgz, F_OK) == 0);
        (void)unlink(fdotgz);
    }
    return 0;
}

static int mock_sysinfo_rc;
static struct sysinfo mock_sysinfo_val;
static int mock_sync_calls;
static int mock_reboot_calls;
static int mock_reboot_last_cmd;
static int mock_reboot_rc;
static int mock_reboot_errno;

static int test_mock_sysinfo(struct sysinfo *info)
{
    if (mock_sysinfo_rc != 0) {
        errno = EFAULT;
        return -1;
    }
    *info = mock_sysinfo_val;
    return 0;
}

static void test_mock_sync(void)
{
    ++mock_sync_calls;
}

static int test_mock_reboot(int howto)
{
    ++mock_reboot_calls;
    mock_reboot_last_cmd = howto;
    if (mock_reboot_rc != 0) {
        errno = mock_reboot_errno;
        return -1;
    }
    return 0;
}

static int test_sha256_and_base64(const char *dir)
{
    /* 1. FIPS 180-4 SHA-256 official test vectors */
    struct {
        const char *msg;
        const char *hex;
    } vecs[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {
            "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
        },
        {
            "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
            "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
            "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"
        },
    };
    for (size_t i = 0U; i < sizeof(vecs) / sizeof(vecs[0]); ++i) {
        struct tu_sha256_ctx ctx;
        uint8_t dig[32];
        char hex[65];

        tu_sha256_init(&ctx);
        tu_sha256_update(&ctx, (const uint8_t *)vecs[i].msg, strlen(vecs[i].msg));
        tu_sha256_final(&ctx, dig);
        tu_sha256_hex(dig, hex);
        CHECK(strcmp(hex, vecs[i].hex) == 0);
    }
    /* One million 'a' bytes (FIPS 180-4 long vector) */
    {
        struct tu_sha256_ctx ctx;
        uint8_t chunk[256];
        uint8_t dig[32];
        char hex[65];

        memset(chunk, 'a', sizeof(chunk));
        tu_sha256_init(&ctx);
        for (size_t rem = 1000000U; rem > 0U;) {
            size_t n = rem > sizeof(chunk) ? sizeof(chunk) : rem;
            tu_sha256_update(&ctx, chunk, n);
            rem -= n;
        }
        tu_sha256_final(&ctx, dig);
        tu_sha256_hex(dig, hex);
        CHECK(strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
    }

    /* CLI: sha256sum file, stdin, -c check (OK, -q, -s, mismatch, missing) */
    char f1[256], f2[256], fsum[256], out[2048];
    snprintf(f1, sizeof(f1), "%s/sha1.txt", dir);
    snprintf(f2, sizeof(f2), "%s/sha2.txt", dir);
    snprintf(fsum, sizeof(fsum), "%s/sums.txt", dir);
    CHECK(write_bytes(f1, (const uint8_t *)"abc", 3U));
    CHECK(write_bytes(f2, (const uint8_t *)"", 0U));

    char *av_s[] = {"sha256sum", f1, f2, NULL};
    CHECK(run_capture(tu_cmd_sha256sum, 3, av_s, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  ") != NULL);
    CHECK(strstr(out, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  ") != NULL);
    CHECK(write_bytes(fsum, (const uint8_t *)out, strlen(out)));

    /* Stdin hash */
    char *av_sin[] = {"sha256sum", NULL};
    CHECK(run_capture(tu_cmd_sha256sum, 1, av_sin, f1, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  -\n") == 0);

    /* -c verification PASS + -q + -s */
    char *av_chk[] = {"sha256sum", "-c", fsum, NULL};
    CHECK(run_capture(tu_cmd_sha256sum, 3, av_chk, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, ": OK\n") != NULL);

    char *av_chkq[] = {"sha256sum", "-c", "-q", fsum, NULL};
    CHECK(run_capture(tu_cmd_sha256sum, 4, av_chkq, NULL, out, sizeof(out)) == 0);
    CHECK(out[0] == '\0');

    /* Tamper f1 -> -c must fail and report FAILED */
    CHECK(write_bytes(f1, (const uint8_t *)"abd", 3U));
    CHECK(run_capture(tu_cmd_sha256sum, 3, av_chk, NULL, out, sizeof(out)) == 1);
    CHECK(strstr(out, ": FAILED\n") != NULL);

    char *av_chks[] = {"sha256sum", "-c", "-s", fsum, NULL};
    CHECK(run_capture(tu_cmd_sha256sum, 4, av_chks, NULL, out, sizeof(out)) == 1);
    CHECK(out[0] == '\0');

    (void)unlink(f1);
    (void)unlink(f2);
    (void)unlink(fsum);

    /* 2. RFC 4648 Base64 official vectors + wrapping + strict decoding + -i */
    struct {
        const char *plain;
        const char *enc;
    } b64v[] = {
        {"", ""},
        {"f", "Zg=="},
        {"fo", "Zm8="},
        {"foo", "Zm9v"},
        {"foob", "Zm9vYg=="},
        {"fooba", "Zm9vYmE="},
        {"foobar", "Zm9vYmFy"},
    };
    for (size_t i = 0U; i < sizeof(b64v) / sizeof(b64v[0]); ++i) {
        struct tu_buf eb = {0}, db = {0};

        CHECK(tu_base64_encode((const uint8_t *)b64v[i].plain, strlen(b64v[i].plain), 0U, &eb));
        CHECK(eb.len == strlen(b64v[i].enc) && memcmp(eb.data, b64v[i].enc, eb.len) == 0);
        CHECK(tu_base64_decode(eb.data, eb.len, false, &db));
        CHECK(db.len == strlen(b64v[i].plain) && memcmp(db.data, b64v[i].plain, db.len) == 0);
        tu_buf_free(&eb);
        tu_buf_free(&db);
    }
    /* Wrapping at 4 columns + CLI encode/decode + invalid input rejection + -i */
    char fb[256], fbe[256];
    snprintf(fb, sizeof(fb), "%s/b64.in", dir);
    snprintf(fbe, sizeof(fbe), "%s/b64.enc", dir);
    CHECK(write_bytes(fb, (const uint8_t *)"foobar", 6U));
    char *av_benc[] = {"base64", "-w", "4", fb, NULL};
    CHECK(run_capture(tu_cmd_base64, 4, av_benc, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "Zm9v\nYmFy\n") == 0);
    CHECK(write_bytes(fbe, (const uint8_t *)out, strlen(out)));

    char *av_bdec[] = {"base64", "-d", fbe, NULL};
    CHECK(run_capture(tu_cmd_base64, 3, av_bdec, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "foobar") == 0);

    /* Malformed input rejected strictly, accepted with -i */
    CHECK(write_bytes(fbe, (const uint8_t *)"Zm!9v@Ym#Fy\n", 12U));
    CHECK(run_capture(tu_cmd_base64, 3, av_bdec, NULL, out, sizeof(out)) != 0);
    char *av_bdi[] = {"base64", "-d", "-i", fbe, NULL};
    CHECK(run_capture(tu_cmd_base64, 4, av_bdi, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "foobar") == 0);

    /* Reject bad padding / dangling char / trailing bytes after '=' */
    struct tu_buf bad_dec = {0};
    CHECK(!tu_base64_decode((const uint8_t *)"Zg=", 3U, false, &bad_dec));
    tu_buf_free(&bad_dec);
    CHECK(!tu_base64_decode((const uint8_t *)"A", 1U, false, &bad_dec));
    tu_buf_free(&bad_dec);
    CHECK(!tu_base64_decode((const uint8_t *)"Zg==AAAA", 8U, false, &bad_dec));
    tu_buf_free(&bad_dec);
    CHECK(!tu_base64_decode((const uint8_t *)"Zg=A", 4U, false, &bad_dec));
    tu_buf_free(&bad_dec);

    (void)unlink(fb);
    (void)unlink(fbe);
    return 0;
}

static void build_test_tar_hdr(
    uint8_t blk[512],
    const char *name,
    char typeflag,
    unsigned mode,
    size_t size,
    const char *linkname
)
{
    memset(blk, 0, 512U);
    snprintf((char *)blk, 100U, "%s", name);
    snprintf((char *)(blk + 100U), 8U, "%07o", mode);
    memcpy(blk + 108U, "0000000", 7U);
    memcpy(blk + 116U, "0000000", 7U);
    snprintf((char *)(blk + 124U), 12U, "%011zo", size);
    memcpy(blk + 136U, "00000000000", 11U);
    blk[156U] = (uint8_t)typeflag;
    if (linkname != NULL) {
        snprintf((char *)(blk + 157U), 100U, "%s", linkname);
    }
    memcpy(blk + 257U, "ustar", 6U);
    memcpy(blk + 263U, "00", 2U);
    memset(blk + 148U, ' ', 8U);
    unsigned sum = 0U;
    for (size_t i = 0U; i < 512U; ++i) sum += blk[i];
    snprintf((char *)(blk + 148U), 7U, "%06o", sum);
    blk[155U] = ' ';
}

static int test_tar_ustar_pax_gzip_and_security(char *dir)
{
    char src[256], sub[256], dst[256], dst2[256], arc[256], arc_plain[256], out[4096];
    char p1[320], p2[320], p_hl[320], p_sl[320];

    snprintf(src, sizeof(src), "%s/tsrc", dir);
    snprintf(sub, sizeof(sub), "%s/tsrc/pkg/sub", dir);
    snprintf(dst, sizeof(dst), "%s/tdst", dir);
    snprintf(dst2, sizeof(dst2), "%s/tdst2", dir);
    snprintf(arc, sizeof(arc), "%s/pkg.tar.gz", dir);
    snprintf(arc_plain, sizeof(arc_plain), "%s/pkg.tar", dir);

    CHECK(mkdir(src, 0755) == 0);
    char pkgdir[280];
    snprintf(pkgdir, sizeof(pkgdir), "%s/pkg", src);
    CHECK(mkdir(pkgdir, 0755) == 0);
    CHECK(mkdir(sub, 0755) == 0);
    CHECK(mkdir(dst, 0755) == 0);
    CHECK(mkdir(dst2, 0755) == 0);

    snprintf(p1, sizeof(p1), "%s/alpha.txt", sub);
    snprintf(p2, sizeof(p2), "%s/run.sh", pkgdir);
    snprintf(p_hl, sizeof(p_hl), "%s/alpha_hard.txt", sub);
    snprintf(p_sl, sizeof(p_sl), "%s/alpha_sym", pkgdir);
    CHECK(write_bytes(p1, (const uint8_t *)"tar payload hello world!\n", 25U));
    CHECK(write_bytes(p2, (const uint8_t *)"#!/bin/sh\necho ok\n", 18U));
    CHECK(chmod(p2, 0755) == 0);
    CHECK(link(p1, p_hl) == 0);
    CHECK(symlink("sub/alpha.txt", p_sl) == 0);

    /* 1. Create compressed tarball with bare BSD cluster `czf` and `-C` */
    char *av_c[] = {"tar", "czf", arc, "-C", src, "pkg", NULL};
    CHECK(run_capture(tu_cmd_tar, 6, av_c, NULL, out, sizeof(out)) == 0);
    /* Verify it actually starts with gzip magic */
    size_t asz = 0U;
    uint8_t *adata = tu_read_file(arc, &asz);
    CHECK(adata != NULL && asz > 20U && adata[0] == 0x1fU && adata[1] == 0x8bU);
    free(adata);

    /* 2. List with auto-gzip detection (no -z!) and verbose -tv */
    char *av_t[] = {"tar", "-tf", arc, NULL};
    CHECK(run_capture(tu_cmd_tar, 3, av_t, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "pkg/sub/alpha.txt\n") != NULL);
    CHECK(strstr(out, "pkg/sub/alpha_hard.txt\n") != NULL);
    CHECK(strstr(out, "pkg/alpha_sym\n") != NULL);

    char *av_tv[] = {"tar", "-tvf", arc, NULL};
    CHECK(run_capture(tu_cmd_tar, 3, av_tv, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, " -> sub/alpha.txt") != NULL);
    CHECK(strstr(out, " link to pkg/sub/alpha.txt") != NULL);

    /* 3. Extract with -xzpf -C dst and verify files, executable bit, hardlink inode, and symlink */
    char *av_x[] = {"tar", "-xzpf", arc, "-C", dst, NULL};
    CHECK(run_capture(tu_cmd_tar, 5, av_x, NULL, out, sizeof(out)) == 0);

    char e1[320], e2[320], ehl[320], esl[320];
    snprintf(e1, sizeof(e1), "%s/pkg/sub/alpha.txt", dst);
    snprintf(e2, sizeof(e2), "%s/pkg/run.sh", dst);
    snprintf(ehl, sizeof(ehl), "%s/pkg/sub/alpha_hard.txt", dst);
    snprintf(esl, sizeof(esl), "%s/pkg/alpha_sym", dst);
    size_t esz = 0U;
    uint8_t *edata = tu_read_file(e1, &esz);
    CHECK(edata != NULL && esz == 25U && memcmp(edata, "tar payload hello world!\n", 25U) == 0);
    free(edata);

    struct stat st1, sthl, st2, stsl;
    CHECK(lstat(e1, &st1) == 0 && lstat(ehl, &sthl) == 0 && st1.st_ino == sthl.st_ino);
    CHECK(lstat(e2, &st2) == 0 && (st2.st_mode & 0777U) == 0755U);
    CHECK(lstat(esl, &stsl) == 0 && S_ISLNK(stsl.st_mode));
    char ltarget[64];
    ssize_t ltn = readlink(esl, ltarget, sizeof(ltarget) - 1U);
    CHECK(ltn > 0);
    ltarget[ltn] = '\0';
    CHECK(strcmp(ltarget, "sub/alpha.txt") == 0);

    /* 4. Extract with --strip-components=1 into dst2 */
    char *av_xs[] = {"tar", "-xf", arc, "--strip-components=1", "-C", dst2, NULL};
    CHECK(run_capture(tu_cmd_tar, 6, av_xs, NULL, out, sizeof(out)) == 0);
    snprintf(e1, sizeof(e1), "%s/sub/alpha.txt", dst2);
    snprintf(ehl, sizeof(ehl), "%s/sub/alpha_hard.txt", dst2);
    CHECK(lstat(e1, &st1) == 0 && lstat(ehl, &sthl) == 0 && st1.st_ino == sthl.st_ino);

    /* 5. PAX extended header round-trip for path > 260 chars */
    char deep_parent[400];
    snprintf(deep_parent, sizeof(deep_parent), "%s/paxlong", dir);
    CHECK(mkdir(deep_parent, 0755) == 0);
    char cur[512];
    snprintf(cur, sizeof(cur), "%s", deep_parent);
    for (int d = 0; d < 6; ++d) {
        size_t cl = strlen(cur);
        snprintf(cur + cl, sizeof(cur) - cl, "/segment_%02d_abcdefghijklmnopqrstuvwxyz0123456789", d);
        CHECK(mkdir(cur, 0755) == 0);
    }
    char longfile[560];
    snprintf(longfile, sizeof(longfile), "%s/deep_payload.txt", cur);
    CHECK(write_bytes(longfile, (const uint8_t *)"PAX_LONG_OK", 11U));
    char *av_pax_c[] = {"tar", "-cf", arc_plain, "-C", dir, "paxlong", NULL};
    CHECK(run_capture(tu_cmd_tar, 6, av_pax_c, NULL, out, sizeof(out)) == 0);
    char pax_dst[280];
    snprintf(pax_dst, sizeof(pax_dst), "%s/paxout", dir);
    CHECK(mkdir(pax_dst, 0755) == 0);
    char *av_pax_x[] = {"tar", "-xf", arc_plain, "-C", pax_dst, NULL};
    CHECK(run_capture(tu_cmd_tar, 5, av_pax_x, NULL, out, sizeof(out)) == 0);
    char longcheck[600];
    snprintf(
        longcheck, sizeof(longcheck),
        "%s/paxlong"
        "/segment_00_abcdefghijklmnopqrstuvwxyz0123456789"
        "/segment_01_abcdefghijklmnopqrstuvwxyz0123456789"
        "/segment_02_abcdefghijklmnopqrstuvwxyz0123456789"
        "/segment_03_abcdefghijklmnopqrstuvwxyz0123456789"
        "/segment_04_abcdefghijklmnopqrstuvwxyz0123456789"
        "/segment_05_abcdefghijklmnopqrstuvwxyz0123456789"
        "/deep_payload.txt",
        pax_dst
    );
    edata = tu_read_file(longcheck, &esz);
    CHECK(edata != NULL && esz == 11U && memcmp(edata, "PAX_LONG_OK", 11U) == 0);
    free(edata);

    /* 6. Security: reject '..' path traversal tarball (fail closed!) */
    uint8_t evil[1536];
    memset(evil, 0, sizeof(evil));
    memcpy(evil, "../escape.txt", 13U);
    memcpy(evil + 100U, "0000644", 7U);
    memcpy(evil + 108U, "0000000", 7U);
    memcpy(evil + 116U, "0000000", 7U);
    memcpy(evil + 124U, "00000000004", 11U);
    memcpy(evil + 136U, "00000000000", 11U);
    evil[156U] = '0';
    memcpy(evil + 257U, "ustar", 6U);
    memcpy(evil + 263U, "00", 2U);
    memset(evil + 148U, ' ', 8U);
    unsigned sum = 0U;
    for (size_t i = 0U; i < 512U; ++i) sum += evil[i];
    snprintf((char *)(evil + 148U), 7U, "%06o", sum);
    evil[155U] = ' ';
    memcpy(evil + 512U, "pwn!", 4U);
    char evil_tar[280];
    snprintf(evil_tar, sizeof(evil_tar), "%s/evil.tar", dir);
    CHECK(write_bytes(evil_tar, evil, sizeof(evil)));
    char *av_evil[] = {"tar", "-xf", evil_tar, "-C", dst, NULL};
    CHECK(run_capture(tu_cmd_tar, 5, av_evil, NULL, out, sizeof(out)) != 0);
    char escaped[280];
    snprintf(escaped, sizeof(escaped), "%s/escape.txt", dir);
    CHECK(access(escaped, F_OK) != 0);

    /* 7. Review security & parser regressions (Findings 1-6 + read-only dir defer): */
    {
        /* 7a. PAX rec_len integer wrap (pos + rec_len wraps) must fail cleanly without OOB/loop */
        const char *wrap_pax = "12 a=bbbbbb\n12 c=dddddd\n18446744073709551604 x=y\n";
        uint8_t pax_evil[2048];
        memset(pax_evil, 0, sizeof(pax_evil));
        build_test_tar_hdr(pax_evil, "PaxHeader/x", 'x', 0644U, strlen(wrap_pax), NULL);
        memcpy(pax_evil + 512U, wrap_pax, strlen(wrap_pax));
        build_test_tar_hdr(pax_evil + 1024U, "ok.txt", '0', 0644U, 0U, NULL);
        CHECK(write_bytes(evil_tar, pax_evil, sizeof(pax_evil)));
        char *av_px[] = {"tar", "-tf", evil_tar, NULL};
        CHECK(run_capture(tu_cmd_tar, 3, av_px, NULL, out, sizeof(out)) != 0);

        /* 7b. Symlink + directory chmod escape: symlink evil -> outside_file (0600) + dir evil/ (0777) */
        char outside_file[280];
        snprintf(outside_file, sizeof(outside_file), "%s/outside_secret.txt", dir);
        CHECK(write_bytes(outside_file, (const uint8_t *)"TOPSECRET", 9U));
        CHECK(chmod(outside_file, 0600) == 0);
        uint8_t symdir_evil[2048];
        memset(symdir_evil, 0, sizeof(symdir_evil));
        build_test_tar_hdr(symdir_evil, "evil", '2', 0777U, 0U, outside_file);
        build_test_tar_hdr(symdir_evil + 512U, "evil/", '5', 0777U, 0U, NULL);
        CHECK(write_bytes(evil_tar, symdir_evil, sizeof(symdir_evil)));
        char sec_dst[280];
        snprintf(sec_dst, sizeof(sec_dst), "%s/secdst", dir);
        CHECK(mkdir(sec_dst, 0755) == 0);
        char *av_sd[] = {"tar", "-xpf", evil_tar, "-C", sec_dst, NULL};
        CHECK(run_capture(tu_cmd_tar, 5, av_sd, NULL, out, sizeof(out)) != 0);
        struct stat ost;
        CHECK(lstat(outside_file, &ost) == 0 && (ost.st_mode & 0777U) == 0600U);

        /* 7c. Hardlink symlink-parent escape: symlink dirlink -> dir + hardlink stolen -> dirlink/outside_secret.txt */
        uint8_t hlesc[2048];
        memset(hlesc, 0, sizeof(hlesc));
        build_test_tar_hdr(hlesc, "dirlink", '2', 0777U, 0U, dir);
        build_test_tar_hdr(hlesc + 512U, "stolen", '1', 0644U, 0U, "dirlink/outside_secret.txt");
        CHECK(write_bytes(evil_tar, hlesc, sizeof(hlesc)));
        CHECK(run_capture(tu_cmd_tar, 5, av_sd, NULL, out, sizeof(out)) != 0);
        char stolen_path[320];
        snprintf(stolen_path, sizeof(stolen_path), "%s/stolen", sec_dst);
        CHECK(access(stolen_path, F_OK) != 0);

        /* 7d. Short non-tar input (< 512 bytes) and mid-header truncated archive must fail */
        CHECK(write_bytes(evil_tar, (const uint8_t *)"not a tar\n", 10U));
        CHECK(run_capture(tu_cmd_tar, 3, av_px, NULL, out, sizeof(out)) != 0);
        uint8_t trunc_arc[700];
        memset(trunc_arc, 0, sizeof(trunc_arc));
        build_test_tar_hdr(trunc_arc, "one.txt", '0', 0644U, 0U, NULL);
        trunc_arc[512] = 'X'; /* partial mid-header without EOF zero block */
        CHECK(write_bytes(evil_tar, trunc_arc, sizeof(trunc_arc)));
        CHECK(run_capture(tu_cmd_tar, 3, av_px, NULL, out, sizeof(out)) != 0);

        /* 7e. Negative GNU base-256 mode and blank all-space checksum must both fail */
        uint8_t neg256[1536];
        memset(neg256, 0, sizeof(neg256));
        build_test_tar_hdr(neg256, "neg.txt", '0', 0644U, 0U, NULL);
        memset(neg256 + 100U, 0xff, 8U); /* negative base-256 mode */
        memset(neg256 + 148U, ' ', 8U);
        unsigned nsum = 0U;
        for (size_t i = 0U; i < 512U; ++i) nsum += neg256[i];
        snprintf((char *)(neg256 + 148U), 7U, "%06o", nsum);
        neg256[155U] = ' ';
        CHECK(write_bytes(evil_tar, neg256, sizeof(neg256)));
        CHECK(run_capture(tu_cmd_tar, 3, av_px, NULL, out, sizeof(out)) != 0);

        uint8_t blank_ck[1536];
        memset(blank_ck, 0, sizeof(blank_ck));
        /* Craft non-zero block whose signed sum == 0 with all-space checksum field */
        memset(blank_ck, 0x80, 2U); /* 2 * (-128) = -256, plus 8 spaces (+256) = 0 signed sum! */
        memset(blank_ck + 148U, ' ', 8U);
        CHECK(write_bytes(evil_tar, blank_ck, sizeof(blank_ck)));
        CHECK(run_capture(tu_cmd_tar, 3, av_px, NULL, out, sizeof(out)) != 0);

        /* 7f. Read-only directory (0555) extracts child file cleanly via deferred directory chmod */
        uint8_t ro_arc[2560];
        memset(ro_arc, 0, sizeof(ro_arc));
        build_test_tar_hdr(ro_arc, "rodir/", '5', 0555U, 0U, NULL);
        build_test_tar_hdr(ro_arc + 512U, "rodir/child.txt", '0', 0644U, 2U, NULL);
        memcpy(ro_arc + 1024U, "ok", 2U);
        CHECK(write_bytes(evil_tar, ro_arc, sizeof(ro_arc)));
        CHECK(run_capture(tu_cmd_tar, 5, av_sd, NULL, out, sizeof(out)) == 0);
        char rodir[320], rochild[320];
        snprintf(rodir, sizeof(rodir), "%s/rodir", sec_dst);
        snprintf(rochild, sizeof(rochild), "%s/rodir/child.txt", sec_dst);
        CHECK(lstat(rodir, &ost) == 0 && S_ISDIR(ost.st_mode) && (ost.st_mode & 0777U) == 0555U);
        CHECK(access(rochild, R_OK) == 0);
        (void)chmod(rodir, 0755);

        (void)unlink(outside_file);
        char rmsec[320];
        snprintf(rmsec, sizeof(rmsec), "rm -rf '%s'", sec_dst);
        CHECK(system(rmsec) == 0);
    }

    /* Clean up temp trees */
    (void)unlink(evil_tar);
    (void)unlink(arc);
    (void)unlink(arc_plain);
    char rmcmd[320];
    snprintf(rmcmd, sizeof(rmcmd), "rm -rf '%s' '%s' '%s' '%s' '%s'", src, dst, dst2, deep_parent, pax_dst);
    CHECK(system(rmcmd) == 0);
    return 0;
}

static int test_free_and_power_cmds(void)
{
    char out[1024];
    int (*orig_sysinfo)(struct sysinfo *) = tu_sysinfo_fn;
    void (*orig_sync)(void) = tu_sync_fn;
    int (*orig_reboot)(int) = tu_reboot_fn;

    tu_sysinfo_fn = test_mock_sysinfo;
    tu_sync_fn = test_mock_sync;
    tu_reboot_fn = test_mock_reboot;

    /* 1. free -k, -b, -m, -h, -t with deterministic 104 MiB total, 96 MiB free */
    memset(&mock_sysinfo_val, 0, sizeof(mock_sysinfo_val));
    mock_sysinfo_rc = 0;
    mock_sysinfo_val.mem_unit = 4096U;
    mock_sysinfo_val.totalram = 26624UL; /* 104 MiB */
    mock_sysinfo_val.freeram = 24576UL;  /* 96 MiB -> 8 MiB used */

    char *av_fk[] = {"free", "-k", NULL};
    CHECK(run_capture(tu_cmd_free, 2, av_fk, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "106496") != NULL && strstr(out, "8192") != NULL && strstr(out, "98304") != NULL);

    char *av_fm[] = {"free", "-m", "-t", NULL};
    CHECK(run_capture(tu_cmd_free, 3, av_fm, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "104") != NULL && strstr(out, "8") != NULL && strstr(out, "96") != NULL);
    CHECK(strstr(out, "Total:") != NULL);

    char *av_fh[] = {"free", "-h", NULL};
    CHECK(run_capture(tu_cmd_free, 2, av_fh, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "104.0Mi") != NULL && strstr(out, "8.0Mi") != NULL && strstr(out, "96.0Mi") != NULL);

    mock_sysinfo_rc = -1;
    CHECK(run_capture(tu_cmd_free, 2, av_fk, NULL, out, sizeof(out)) == 1);

    /* 2. reboot, poweroff, halt (orderly sync, -n no-sync, -f force, -p poweroff, EPERM) */
    mock_sync_calls = 0;
    mock_reboot_calls = 0;
    mock_reboot_rc = 0;
    char *av_rb[] = {"reboot", NULL};
    CHECK(run_capture(tu_cmd_reboot, 1, av_rb, NULL, out, sizeof(out)) == 0);
    CHECK(mock_sync_calls == 1 && mock_reboot_calls == 1 && mock_reboot_last_cmd == RB_AUTOBOOT);

    char *av_po[] = {"poweroff", "-n", NULL};
    CHECK(run_capture(tu_cmd_poweroff, 2, av_po, NULL, out, sizeof(out)) == 0);
    CHECK(mock_sync_calls == 1 && mock_reboot_calls == 2 && mock_reboot_last_cmd == RB_POWER_OFF);

    char *av_ht[] = {"halt", NULL};
    CHECK(run_capture(tu_cmd_halt, 1, av_ht, NULL, out, sizeof(out)) == 0);
    CHECK(mock_sync_calls == 2 && mock_reboot_calls == 3 && mock_reboot_last_cmd == (int)RB_HALT_SYSTEM);

    char *av_htp[] = {"halt", "-p", "-f", NULL};
    CHECK(run_capture(tu_cmd_halt, 3, av_htp, NULL, out, sizeof(out)) == 0);
    CHECK(mock_sync_calls == 2 && mock_reboot_calls == 4 && (mock_reboot_last_cmd & (int)RB_POWER_OFF) == (int)RB_POWER_OFF);

    mock_reboot_rc = -1;
    mock_reboot_errno = EPERM;
    CHECK(run_capture(tu_cmd_reboot, 1, av_rb, NULL, out, sizeof(out)) == 1);

    tu_sysinfo_fn = orig_sysinfo;
    tu_sync_fn = orig_sync;
    tu_reboot_fn = orig_reboot;
    return 0;
}

static int test_top_batch(const char *dir)
{
    char pdir[256], p1[300], p42[300], s1[320], s42[320], svcs[300], out[2048];
    int (*orig_sysinfo)(struct sysinfo *) = tu_sysinfo_fn;
    const char *orig_proc = tu_proc_root;

    snprintf(pdir, sizeof(pdir), "%s/mock_proc", dir);
    snprintf(p1, sizeof(p1), "%s/1", pdir);
    snprintf(p42, sizeof(p42), "%s/42", pdir);
    snprintf(s1, sizeof(s1), "%s/status", p1);
    snprintf(s42, sizeof(s42), "%s/status", p42);
    snprintf(svcs, sizeof(svcs), "%s/services", pdir);
    CHECK(mkdir(pdir, 0755) == 0 && mkdir(p1, 0755) == 0 && mkdir(p42, 0755) == 0);
    const char *st1 = "Pid:\t1\nPgid:\t1\nSid:\t1\nUid:\t0\t0\nOpenFds:\t3\nHasCtty:\t1\n";
    const char *st42 = "Pid:\t42\nPgid:\t42\nSid:\t42\nUid:\t1000\t1000\nOpenFds:\t5\nHasCtty:\t0\n";
    const char *st_svcs =
        "ds online\nsched online endpoint=0x00001009 load_samples=12 load_runnable=1\n"
        "rs online endpoint=0x0000100a managed=1\n"
        "service web state=running endpoint=0x00002010 instance=1 restarts=0/2\n";

    CHECK(write_bytes(s1, (const uint8_t *)st1, strlen(st1)));
    CHECK(write_bytes(s42, (const uint8_t *)st42, strlen(st42)));
    CHECK(write_bytes(svcs, (const uint8_t *)st_svcs, strlen(st_svcs)));

    memset(&mock_sysinfo_val, 0, sizeof(mock_sysinfo_val));
    mock_sysinfo_rc = 0;
    mock_sysinfo_val.uptime = 3665L; /* 01:01:05 */
    mock_sysinfo_val.loads[0] = 32768UL; /* 0.50 */
    mock_sysinfo_val.loads[1] = 16384UL; /* 0.25 */
    mock_sysinfo_val.loads[2] = 65536UL; /* 1.00 */
    mock_sysinfo_val.mem_unit = 4096U;
    mock_sysinfo_val.totalram = 26624UL; /* 106496 KiB */
    mock_sysinfo_val.freeram = 24576UL;  /* 98304 KiB */
    mock_sysinfo_val.procs = 13U;
    tu_sysinfo_fn = test_mock_sysinfo;
    tu_proc_root = pdir;

    char *av_top[] = {"top", "-b", "-n", "1", NULL};
    CHECK(run_capture(tu_cmd_top, 4, av_top, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "top - up 01:01:05,  load average: 0.50, 0.25, 1.00") != NULL);
    CHECK(strstr(out, "Tasks: 13 total, 2 user procfs, 3 control-plane online, 1 managed services") != NULL);
    CHECK(strstr(out, "106496 total") != NULL && strstr(out, "8192 used") != NULL && strstr(out, "98304 free") != NULL);
    CHECK(strstr(out, "    42     42     42   1000     5    no") != NULL);

    /* -p 42 filters only PID 42 */
    char *av_top_p[] = {"top", "-b", "-n", "1", "-p", "42", NULL};
    CHECK(run_capture(tu_cmd_top, 6, av_top_p, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "    42     42") != NULL && strstr(out, "     1      1") == NULL);

    /* Combined -bn1 works identically */
    char *av_top_bn1[] = {"top", "-bn1", NULL};
    CHECK(run_capture(tu_cmd_top, 2, av_top_bn1, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "top - up 01:01:05") != NULL);

    /* Invalid -n / -d rejected (0, leading space negative, >3600s) */
    char *av_bad[] = {"top", "-n", "0", NULL};
    CHECK(run_capture(tu_cmd_top, 3, av_bad, NULL, out, sizeof(out)) == 2);
    char *av_bad_ws[] = {"top", "-n", " -1", NULL};
    CHECK(run_capture(tu_cmd_top, 3, av_bad_ws, NULL, out, sizeof(out)) == 2);
    char *av_bad_d[] = {"top", "-d", "3601", NULL};
    CHECK(run_capture(tu_cmd_top, 3, av_bad_d, NULL, out, sizeof(out)) == 2);

    /* Interactive PTY tests: (0) SIGTERM restores termios, (1) Ctrl-C restores termios, (2) master close exits without spin */
    for (int mode = 0; mode < 3; ++mode) {
        int mfd = posix_openpt(O_RDWR | O_NOCTTY);
        CHECK(mfd >= 0);
        CHECK(grantpt(mfd) == 0 && unlockpt(mfd) == 0);
        const char *sname = ptsname(mfd);
        CHECK(sname != NULL);
        int sfd = open(sname, O_RDWR | O_NOCTTY);
        CHECK(sfd >= 0);
        struct termios orig_tio;
        CHECK(tcgetattr(sfd, &orig_tio) == 0);
        orig_tio.c_lflag |= (tcflag_t)(ICANON | ECHO | ISIG);
        CHECK(tcsetattr(sfd, TCSANOW, &orig_tio) == 0);

        pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            (void)close(mfd);
            (void)dup2(sfd, STDIN_FILENO);
            (void)dup2(sfd, STDOUT_FILENO);
            (void)close(sfd);
            char *av_i[] = {"top", "-d", "5", NULL};
            int rc = tu_cmd_top(3, av_i);
            _exit(rc);
        }
        char pbuf[2048];
        size_t plen = 0U;
        bool saw_frame = false;
        while (plen + 1U < sizeof(pbuf)) {
            struct pollfd pf = {.fd = mfd, .events = POLLIN, .revents = 0};
            int pr = poll(&pf, 1U, 3000);
            CHECK(pr > 0);
            ssize_t r = read(mfd, pbuf + plen, sizeof(pbuf) - 1U - plen);
            CHECK(r > 0);
            plen += (size_t)r;
            pbuf[plen] = '\0';
            if (strstr(pbuf, "KiB Mem:") != NULL) {
                saw_frame = true;
                break;
            }
        }
        CHECK(saw_frame);
        struct termios mid_tio;
        CHECK(tcgetattr(sfd, &mid_tio) == 0);
        CHECK((mid_tio.c_lflag & (ICANON | ECHO | ISIG)) == 0U);

        if (mode == 0) {
            CHECK(kill(child, SIGTERM) == 0);
        } else if (mode == 1) {
            char ctrl_c = 3;
            CHECK(write(mfd, &ctrl_c, 1U) == 1);
        } else {
            CHECK(close(mfd) == 0);
            mfd = -1;
        }
        int status = 0;
        CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        if (mfd >= 0) {
            struct termios post_tio;
            CHECK(tcgetattr(sfd, &post_tio) == 0);
            CHECK((post_tio.c_lflag & (ICANON | ECHO | ISIG)) == (tcflag_t)(ICANON | ECHO | ISIG));
            (void)close(mfd);
        }
        (void)close(sfd);
    }

    tu_sysinfo_fn = orig_sysinfo;
    tu_proc_root = orig_proc;
    (void)unlink(s1);
    (void)unlink(s42);
    (void)unlink(svcs);
    (void)rmdir(p1);
    (void)rmdir(p42);
    (void)rmdir(pdir);
    return 0;
}

static pid_t g_daemon_pid = -1;

static void cleanup_test_daemon(void)
{
    if (g_daemon_pid > 0) {
        (void)kill(g_daemon_pid, SIGTERM);
        int st = 0;

        while (waitpid(g_daemon_pid, &st, 0) < 0 && errno == EINTR) {}
        g_daemon_pid = -1;
    }
}

static bool send_unix_dgram_len(const char *sock_path, const char *msg, size_t l)
{
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);

    if (s < 0) return false;
    struct sockaddr_un sa;

    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", sock_path);
    bool ok = sendto(s, msg, l, 0, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)) == (ssize_t)l;

    close(s);
    return ok;
}

static bool send_unix_dgram(const char *sock_path, const char *msg)
{
    return send_unix_dgram_len(sock_path, msg, strlen(msg));
}

static int test_syslogd_and_cron(const char *dir)
{
    /* 1. syslog PRI & conf parser unit tests */
    {
        int fac = 0, sev = 0;
        const char *body = NULL;

        CHECK(tu_syslog_parse_pri("<36>sshd: fail", 14U, &fac, &sev, &body));
        CHECK(fac == 4 && sev == 4 && strcmp(body, "sshd: fail") == 0);
        CHECK(tu_syslog_parse_pri("<999>raw", 8U, &fac, &sev, &body));
        CHECK(fac == 1 && sev == 5 && strcmp(body, "<999>raw") == 0);
        CHECK(tu_syslog_parse_pri("plain", 5U, &fac, &sev, &body));
        CHECK(fac == 1 && sev == 5 && strcmp(body, "plain") == 0);

        struct tu_syslog_rule r;

        CHECK(tu_syslog_parse_conf_line("auth,authpriv.warn /var/log/auth.log\n", &r));
        CHECK(r.fac_mask == ((UINT32_C(1) << 4) | (UINT32_C(1) << 10)) && r.max_sev == 4
            && strcmp(r.target, "/var/log/auth.log") == 0);
        CHECK(tu_syslog_parse_conf_line("*.* /var/log/messages", &r));
        CHECK(r.fac_mask == UINT32_C(0x00ffffff) && r.max_sev == 7);
        CHECK(tu_syslog_parse_conf_line("kern.none /var/log/k", &r) && r.max_sev == -1);
        CHECK(!tu_syslog_parse_conf_line("# comment", &r));
        CHECK(!tu_syslog_parse_conf_line("*.* relative/path", &r));
        CHECK(!tu_syslog_parse_conf_line("*.* /var/../etc/passwd", &r));
        CHECK(!tu_syslog_parse_conf_line("auth,.warn /var/log/a", &r));
    }

    /* 2. Cron expression parser & Vixie DOM/DOW matching tests */
    {
        struct tu_cron_entry e;
        struct tm tm;

        CHECK(tu_cron_parse_line("*/15 2-4 * jan,jun mon-fri echo WORK", &e));
        CHECK(!e.is_reboot && e.dom_star && !e.dow_star && strcmp(e.cmd, "echo WORK") == 0);
        memset(&tm, 0, sizeof(tm));
        tm.tm_min = 30; tm.tm_hour = 3; tm.tm_mday = 10; tm.tm_mon = 0; tm.tm_wday = 3; /* Wed Jan 10 */
        CHECK(tu_cron_match_tm(&e, &tm));
        tm.tm_wday = 0; /* Sun */
        CHECK(!tu_cron_match_tm(&e, &tm));
        tm.tm_wday = 3; tm.tm_min = 31;
        CHECK(!tu_cron_match_tm(&e, &tm));

        /* Both DOM and DOW restricted -> Vixie union (matches if EITHER matches!) */
        CHECK(tu_cron_parse_line("0 12 15 * 1 echo UNION", &e));
        CHECK(!e.dom_star && !e.dow_star);
        memset(&tm, 0, sizeof(tm));
        tm.tm_min = 0; tm.tm_hour = 12; tm.tm_mday = 15; tm.tm_mon = 4; tm.tm_wday = 3; /* 15th Wed */
        CHECK(tu_cron_match_tm(&e, &tm));
        tm.tm_mday = 10; tm.tm_wday = 1; /* 10th Mon */
        CHECK(tu_cron_match_tm(&e, &tm));
        tm.tm_mday = 10; tm.tm_wday = 3; /* 10th Wed */
        CHECK(!tu_cron_match_tm(&e, &tm));

        CHECK(tu_cron_parse_line("@reboot /bin/true", &e) && e.is_reboot && !tu_cron_match_tm(&e, &tm));
        CHECK(tu_cron_parse_line("@daily /bin/true", &e) && !e.is_reboot);
        /* DOW ranges: fri-sun, 0-7 (all 7 days!), 0-7/2, 7-7, and 7-2 rejected */
        CHECK(tu_cron_parse_line("0 9 * * fri-sun echo WKND", &e));
        CHECK(e.dow_mask == ((1U << 5) | (1U << 6) | (1U << 0)));
        CHECK(tu_cron_parse_line("0 9 * * 0-7 echo ALL", &e) && e.dow_mask == 0x7fU);
        CHECK(tu_cron_parse_line("0 9 * * 0-7/2 echo EVEN", &e)
            && e.dow_mask == ((1U << 0) | (1U << 2) | (1U << 4) | (1U << 6)));
        CHECK(tu_cron_parse_line("0 9 * * 7-7 echo SUN", &e) && e.dow_mask == 1U);
        CHECK(!tu_cron_parse_line("0 9 * * 7-2 echo BAD", &e));
        CHECK(!tu_cron_parse_line("1,2, * * * * echo BAD", &e));
        CHECK(!tu_cron_parse_line("60 * * * * bad", &e));
        CHECK(!tu_cron_parse_line("*/0 * * * * bad", &e));
        CHECK(!tu_cron_parse_line("* * * * *", &e));
        CHECK(!tu_cron_parse_line("@bogus /bin/true", &e));
    }

    /* 3. Live syslogd + log rotation + SIGHUP + crontab + crond integration */
    char sdir[220], sockp[260], confp[260], pidf[260];
    char log_msg[260], log_msg1[270], log_auth[260], log_cron[260], log_rel[260], nonsock[260];
    char spool[260], authd[260], pwf[280], spf[280], out_mark[260], rb_mark[260], env_mark[260];
    char out[2048];

    snprintf(sdir, sizeof(sdir), "%s/ops", dir);
    snprintf(sockp, sizeof(sockp), "%s/log", sdir);
    snprintf(confp, sizeof(confp), "%s/syslog.conf", sdir);
    snprintf(pidf, sizeof(pidf), "%s/syslogd.pid", sdir);
    snprintf(log_msg, sizeof(log_msg), "%s/messages", sdir);
    snprintf(log_msg1, sizeof(log_msg1), "%s/messages.1", sdir);
    snprintf(log_auth, sizeof(log_auth), "%s/auth.log", sdir);
    snprintf(log_cron, sizeof(log_cron), "%s/cron.log", sdir);
    snprintf(log_rel, sizeof(log_rel), "%s/reload.log", sdir);
    snprintf(nonsock, sizeof(nonsock), "%s/regfile", sdir);
    snprintf(spool, sizeof(spool), "%s/crontabs", sdir);
    snprintf(authd, sizeof(authd), "%s/etc", sdir);
    snprintf(pwf, sizeof(pwf), "%s/passwd", authd);
    snprintf(spf, sizeof(spf), "%s/shadow", authd);
    snprintf(out_mark, sizeof(out_mark), "%s/cron.ran", sdir);
    snprintf(rb_mark, sizeof(rb_mark), "%s/reboot.ran", sdir);
    snprintf(env_mark, sizeof(env_mark), "%s/env.out", sdir);

    CHECK(mkdir(sdir, 0755) == 0 && mkdir(spool, 0755) == 0 && mkdir(authd, 0755) == 0);
    CHECK(write_bytes(nonsock, (const uint8_t *)"x", 1U));
    /* Refuse overwriting a non-socket file */
    {
        char *av_ns[] = {"syslogd", "-s", nonsock, "-q", NULL};

        CHECK(run_capture(tu_cmd_syslogd, 4, av_ns, NULL, out, sizeof(out)) == 1);
    }

    char conf_txt[1024], sym_tgt[260], sym_real[260];

    snprintf(sym_tgt, sizeof(sym_tgt), "%s/sym.log", sdir);
    snprintf(sym_real, sizeof(sym_real), "%s/sym_real.txt", sdir);
    CHECK(write_bytes(sym_real, (const uint8_t *)"SAFE", 4U));
    CHECK(symlink(sym_real, sym_tgt) == 0);
    snprintf(
        conf_txt, sizeof(conf_txt),
        "auth,authpriv.* %s\ncron.* %s\n*.* %s\nauth.none %s\n*.* %s\n",
        log_auth, log_cron, log_msg, log_msg, sym_tgt
    );
    CHECK(write_bytes(confp, (const uint8_t *)conf_txt, strlen(conf_txt)));

    /* Spawn live syslogd with small rotation threshold (-R 280) */
    int pfd[2];

    CHECK(pipe(pfd) == 0);
    pid_t spid = fork();

    CHECK(spid >= 0);
    if (spid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        char *av_sd[] = {"syslogd", "-s", sockp, "-f", confp, "-P", pidf, "-R", "280", NULL};

        _exit(tu_cmd_syslogd(9, av_sd));
    }
    close(pfd[1]);
    g_daemon_pid = spid;
    {
        char lbuf[256];
        size_t pos = 0U;

        while (pos + 1U < sizeof(lbuf)) {
            struct pollfd pf = {.fd = pfd[0], .events = POLLIN, .revents = 0};

            CHECK(poll(&pf, 1U, 4000) > 0);
            ssize_t r = read(pfd[0], lbuf + pos, 1U);

            if (r <= 0 || lbuf[pos] == '\n') break;
            ++pos;
        }
        lbuf[pos] = '\0';
        close(pfd[0]);
        CHECK(strstr(lbuf, "listening ") != NULL);
    }

    /* Verify socket was created atomically with 0666 mode (no chmod race) */
    struct stat sock_st;

    CHECK(lstat(sockp, &sock_st) == 0 && S_ISSOCK(sock_st.st_mode) && (sock_st.st_mode & 0777) == 0666);

    /* 0-byte datagram must NOT kill syslogd! */
    CHECK(send_unix_dgram_len(sockp, "", 0U));

    /* Send auth.warn (with ESC control byte) and user.info -> verify routing & sanitization */
    CHECK(send_unix_dgram(sockp, "<36>sshd[1]: \x1b[31mAUTH_FAIL\n"));
    CHECK(send_unix_dgram(sockp, "<14>app[2]: USER_INFO_LINE_PADDING_TO_TRIGGER_ROTATION_0123456789\n"));
    CHECK(send_unix_dgram(sockp, "<14>app[3]: SECOND_LONG_LINE_AFTER_ROTATION_01234567890123456789012\n"));
    CHECK(send_unix_dgram(sockp, "<14>app[4]: THIRD_LONG_LINE_FOR_ROTATION_01234567890123456789012345\n"));

    /* Real SIGHUP config reload: add local0.* -> log_rel, SIGHUP, verify new target receives message */
    snprintf(
        conf_txt, sizeof(conf_txt),
        "auth,authpriv.* %s\ncron.* %s\n*.* %s\nauth.none %s\n*.* %s\nlocal0.* %s\n",
        log_auth, log_cron, log_msg, log_msg, sym_tgt, log_rel
    );
    CHECK(write_bytes(confp, (const uint8_t *)conf_txt, strlen(conf_txt)));
    CHECK(kill(spid, SIGHUP) == 0);
    {
        bool reloaded = false;

        for (int tries = 0; tries < 40; ++tries) {
            CHECK(send_unix_dgram(sockp, "<134>reloader: RELOAD_HIT\n"));
            (void)poll(NULL, 0U, 25);
            size_t rsz = 0U;
            uint8_t *rd = tu_read_file(log_rel, &rsz);

            if (rd != NULL) {
                reloaded = memmem(rd, rsz, "RELOAD_HIT", 10U) != NULL;
                free(rd);
                if (reloaded) break;
            }
        }
        CHECK(reloaded);
    }

    /* Create mock passwd/shadow for current user and locked user */
    char cur_user[64];

    {
        snprintf(cur_user, sizeof(cur_user), "cronusr");
        char pwl[512], spl[256];

        snprintf(
            pwl, sizeof(pwl),
            "%s:x:%u:%u:Cron:%s:/bin/sh\nlocked:x:%u:%u:Locked:%s:/bin/sh\n",
            cur_user, (unsigned)getuid(), (unsigned)getgid(), sdir,
            (unsigned)getuid(), (unsigned)getgid(), sdir
        );
        snprintf(spl, sizeof(spl), "%s:$5$x$y:0:0:99999:7:::\nlocked:!x:0:0:99999:7:::\n", cur_user);
        CHECK(write_bytes(pwf, (const uint8_t *)pwl, strlen(pwl)));
        CHECK(write_bytes(spf, (const uint8_t *)spl, strlen(spl)));
    }

    /* crontab validation: reject bad syntax, NUL byte, >64 entries; install valid crontab */
    char bad_ct[260], nul_ct[260], many_ct[260], good_ct[260], ct_txt[768];

    snprintf(bad_ct, sizeof(bad_ct), "%s/bad.ct", sdir);
    snprintf(nul_ct, sizeof(nul_ct), "%s/nul.ct", sdir);
    snprintf(many_ct, sizeof(many_ct), "%s/many.ct", sdir);
    snprintf(good_ct, sizeof(good_ct), "%s/good.ct", sdir);
    CHECK(write_bytes(bad_ct, (const uint8_t *)"99 * * * * bad\n", 15U));
    {
        const uint8_t nb[] = {'*', ' ', '*', ' ', '*', ' ', '*', ' ', '*', ' ', 'a', '\0', 'b', '\n'};

        CHECK(write_bytes(nul_ct, nb, sizeof(nb)));
    }
    {
        char *big = (char *)malloc(2048U);
        size_t p = 0U;

        CHECK(big != NULL);
        for (int k = 0; k < 66; ++k) {
            p += (size_t)snprintf(big + p, 2048U - p, "* * * * * /bin/true\n");
        }
        CHECK(write_bytes(many_ct, (const uint8_t *)big, p));
        free(big);
    }
    snprintf(
        ct_txt, sizeof(ct_txt),
        "# test crontab\n30 14 15 6 * echo CRON_OK > %s && env > %s\n@reboot echo RB_OK > %s\n",
        out_mark, env_mark, rb_mark
    );
    CHECK(write_bytes(good_ct, (const uint8_t *)ct_txt, strlen(ct_txt)));

    char *av_ct_bad[] = {"crontab", "-c", spool, bad_ct, NULL};

    CHECK(run_capture(tu_cmd_crontab, 4, av_ct_bad, NULL, out, sizeof(out)) == 1);
    char *av_ct_nul[] = {"crontab", "-c", spool, nul_ct, NULL};

    CHECK(run_capture(tu_cmd_crontab, 4, av_ct_nul, NULL, out, sizeof(out)) == 1);
    char *av_ct_many[] = {"crontab", "-c", spool, many_ct, NULL};

    CHECK(run_capture(tu_cmd_crontab, 4, av_ct_many, NULL, out, sizeof(out)) == 1);
    char *av_cr_badt[] = {"crond", "-1", "-q", "-T", "", NULL};

    CHECK(run_capture(tu_cmd_crond, 5, av_cr_badt, NULL, out, sizeof(out)) == 2);

    char *av_ct_in[] = {"crontab", "-c", spool, good_ct, NULL};

    CHECK(run_capture(tu_cmd_crontab, 4, av_ct_in, NULL, out, sizeof(out)) == 0);
    char *av_ct_ls[] = {"crontab", "-c", spool, "-l", NULL};

    CHECK(run_capture(tu_cmd_crontab, 4, av_ct_ls, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "CRON_OK") != NULL);
    /* Copy installed crontab under cur_user name for mock passwd lookup, plus locked user */
    char u_ct[280], lk_ct[280], lk_mark[260], lk_txt[300], hl_ct[280], ovl_mark[260];

    snprintf(u_ct, sizeof(u_ct), "%s/%s", spool, cur_user);
    snprintf(lk_ct, sizeof(lk_ct), "%s/locked", spool);
    snprintf(lk_mark, sizeof(lk_mark), "%s/locked.ran", sdir);
    snprintf(lk_txt, sizeof(lk_txt), "* * * * * echo NO > %s\n", lk_mark);
    snprintf(hl_ct, sizeof(hl_ct), "%s/hardlink_extra", sdir);
    snprintf(ovl_mark, sizeof(ovl_mark), "%s/ovl.ran", sdir);
    CHECK(write_bytes(u_ct, (const uint8_t *)ct_txt, strlen(ct_txt)) && chmod(u_ct, 0600) == 0);
    CHECK(write_bytes(lk_ct, (const uint8_t *)lk_txt, strlen(lk_txt)) && chmod(lk_ct, 0600) == 0);

    /* Ensure parent secret env var does NOT leak into user cron job */
    CHECK(setenv("CRON_SECRET_LEAK", "TOPSECRET", 1) == 0);

    /* Run crond -1 at 2026-06-15 14:30:00 UTC (epoch 1781533800) */
    char *av_cr1[] = {"crond", "-1", "-q", "-c", spool, "-a", authd, "-s", sockp, "-T", "1781533800", NULL};

    CHECK(run_capture(tu_cmd_crond, 11, av_cr1, NULL, out, sizeof(out)) == 0);
    (void)unsetenv("CRON_SECRET_LEAK");
    /* Run crond -1 -b for @reboot */
    char *av_crb[] = {"crond", "-1", "-b", "-q", "-c", spool, "-a", authd, "-s", sockp, NULL};

    CHECK(run_capture(tu_cmd_crond, 10, av_crb, NULL, out, sizeof(out)) == 0);

    struct stat mst;

    CHECK(stat(out_mark, &mst) == 0 && mst.st_size > 0);
    CHECK(stat(rb_mark, &mst) == 0 && mst.st_size > 0);
    CHECK(stat(lk_mark, &mst) != 0); /* locked account skipped */
    /* Verify sanitized cron environment: no CRON_SECRET_LEAK, has USER/PATH/SHELL */
    {
        size_t esz = 0U;
        uint8_t *ed = tu_read_file(env_mark, &esz);

        CHECK(ed != NULL);
        CHECK(memmem(ed, esz, "CRON_SECRET_LEAK", 16U) == NULL);
        CHECK(memmem(ed, esz, "USER=cronusr", 12U) != NULL);
        CHECK(memmem(ed, esz, "SHELL=/bin/sh", 13U) != NULL);
        free(ed);
    }

    /* Group/world-readable (0644), group-writable (0660), and hardlinked (nlink==2) crontabs must be refused */
    (void)unlink(out_mark);
    CHECK(chmod(u_ct, 0644) == 0);
    CHECK(run_capture(tu_cmd_crond, 11, av_cr1, NULL, out, sizeof(out)) == 0);
    CHECK(stat(out_mark, &mst) != 0);

    CHECK(chmod(u_ct, 0660) == 0);
    CHECK(run_capture(tu_cmd_crond, 11, av_cr1, NULL, out, sizeof(out)) == 0);
    CHECK(stat(out_mark, &mst) != 0);

    CHECK(chmod(u_ct, 0600) == 0);
    CHECK(link(u_ct, hl_ct) == 0);
    CHECK(run_capture(tu_cmd_crond, 11, av_cr1, NULL, out, sizeof(out)) == 0);
    CHECK(stat(out_mark, &mst) != 0);
    (void)unlink(hl_ct);

    /* Overlong (>511 B) comment line must NOT split and inject a trailing cron command */
    {
        char ovl[700];

        ovl[0] = '#';
        memset(ovl + 1, 'x', 514U);
        snprintf(ovl + 515, sizeof(ovl) - 515U, "* * * * * echo INJECT > %s\n", ovl_mark);
        CHECK(write_bytes(u_ct, (const uint8_t *)ovl, strlen(ovl)) && chmod(u_ct, 0600) == 0);
        CHECK(run_capture(tu_cmd_crond, 11, av_cr1, NULL, out, sizeof(out)) == 0);
        CHECK(stat(ovl_mark, &mst) != 0);
    }

    /* Remove own crontab via crontab -r */
    char *av_ct_rm[] = {"crontab", "-c", spool, "-r", NULL};

    CHECK(run_capture(tu_cmd_crontab, 4, av_ct_rm, NULL, out, sizeof(out)) == 0);

    /* Wait briefly for syslogd to flush pending datagrams, then shut it down cleanly */
    {
        size_t clen = 0U;

        for (int tries = 0; tries < 40; ++tries) {
            uint8_t *cd = tu_read_file(log_cron, &clen);

            if (cd != NULL) {
                bool ok_c = (memmem(cd, clen, "CRON_OK", 7U) != NULL
                    && memmem(cd, clen, "RB_OK", 5U) != NULL);

                free(cd);
                if (ok_c) break;
            }
            (void)poll(NULL, 0U, 25);
        }
    }
    CHECK(kill(spid, SIGTERM) == 0);
    int sst = 0;

    CHECK(waitpid(spid, &sst, 0) == spid && WIFEXITED(sst) && WEXITSTATUS(sst) == 0);
    g_daemon_pid = -1;
    CHECK(stat(pidf, &mst) != 0 && lstat(sockp, &mst) != 0);

    /* Verify auth.log (sanitized ESC), cron.log, .none suppression, symlink refusal, and rotated messages.1! */
    size_t sz = 0U;
    uint8_t *ad = tu_read_file(log_auth, &sz);

    CHECK(ad != NULL && memmem(ad, sz, "AUTH_FAIL", 9U) != NULL
        && memchr(ad, 0x1b, sz) == NULL && memmem(ad, sz, "USER_INFO", 9U) == NULL);
    free(ad);

    uint8_t *cd = tu_read_file(log_cron, &sz);

    CHECK(cd != NULL && memmem(cd, sz, "CRON_OK", 7U) != NULL && memmem(cd, sz, "RB_OK", 5U) != NULL);
    free(cd);

    CHECK(stat(log_msg1, &mst) == 0 && mst.st_size > 0);
    CHECK(stat(log_msg, &mst) == 0 && mst.st_size > 0);
    uint8_t *m1 = tu_read_file(log_msg1, &sz);
    CHECK(m1 != NULL && memmem(m1, sz, "AUTH_FAIL", 9U) == NULL);
    free(m1);
    uint8_t *m0 = tu_read_file(log_msg, &sz);
    CHECK(m0 != NULL && memmem(m0, sz, "AUTH_FAIL", 9U) == NULL);
    free(m0);
    /* Symlinked log target must NOT have been written through (O_NOFOLLOW) */
    uint8_t *sr = tu_read_file(sym_real, &sz);
    CHECK(sr != NULL && sz == 4U && memcmp(sr, "SAFE", 4U) == 0);
    free(sr);

    (void)unlink(u_ct); (void)unlink(lk_ct); (void)unlink(bad_ct); (void)unlink(nul_ct);
    (void)unlink(many_ct); (void)unlink(good_ct); (void)unlink(env_mark);
    (void)unlink(out_mark); (void)unlink(rb_mark); (void)unlink(pwf); (void)unlink(spf);
    (void)unlink(log_msg); (void)unlink(log_msg1); (void)unlink(log_auth); (void)unlink(log_cron);
    (void)unlink(log_rel); (void)unlink(sym_tgt); (void)unlink(sym_real);
    (void)unlink(confp); (void)unlink(nonsock);
    (void)rmdir(spool); (void)rmdir(authd); (void)rmdir(sdir);
    return 0;
}

static char mock_chroot_path[128];
static char mock_chdir_path[128];
static char mock_exec_file[128];
static char mock_exec_arg1[128];
static char mock_chroot_order[64];
static uid_t mock_drop_uid;
static gid_t mock_drop_gid;
static gid_t mock_drop_groups[16];
static size_t mock_drop_ngroups;
static int mock_chroot_err;
static int mock_chdir_err;
static int mock_setgroups_err;
static int mock_setgid_err;
static int mock_setuid_err;
static int mock_exec_err;

static void mock_chroot_reset(void)
{
    mock_chroot_path[0] = '\0';
    mock_chdir_path[0] = '\0';
    mock_exec_file[0] = '\0';
    mock_exec_arg1[0] = '\0';
    mock_chroot_order[0] = '\0';
    mock_drop_uid = 0;
    mock_drop_gid = 0;
    mock_drop_ngroups = 0U;
    mock_chroot_err = 0;
    mock_chdir_err = 0;
    mock_setgroups_err = 0;
    mock_setgid_err = 0;
    mock_setuid_err = 0;
    mock_exec_err = ENOENT;
}

static int mock_chroot_impl(const char *path)
{
    strncat(mock_chroot_order, "R", sizeof(mock_chroot_order) - strlen(mock_chroot_order) - 1U);
    snprintf(mock_chroot_path, sizeof(mock_chroot_path), "%s", path);
    if (mock_chroot_err != 0) { errno = mock_chroot_err; return -1; }
    return 0;
}

static int mock_chdir_impl(const char *path)
{
    strncat(mock_chroot_order, "D", sizeof(mock_chroot_order) - strlen(mock_chroot_order) - 1U);
    snprintf(mock_chdir_path, sizeof(mock_chdir_path), "%s", path);
    if (mock_chdir_err != 0) { errno = mock_chdir_err; return -1; }
    return 0;
}

static int mock_setgroups_impl(size_t n, const gid_t *list)
{
    strncat(mock_chroot_order, "G", sizeof(mock_chroot_order) - strlen(mock_chroot_order) - 1U);
    mock_drop_ngroups = n > 16U ? 16U : n;
    for (size_t i = 0U; i < mock_drop_ngroups; ++i) mock_drop_groups[i] = list[i];
    if (mock_setgroups_err != 0) { errno = mock_setgroups_err; return -1; }
    return 0;
}

static int mock_setgid_impl(gid_t g)
{
    strncat(mock_chroot_order, "g", sizeof(mock_chroot_order) - strlen(mock_chroot_order) - 1U);
    mock_drop_gid = g;
    if (mock_setgid_err != 0) { errno = mock_setgid_err; return -1; }
    return 0;
}

static int mock_setuid_impl(uid_t u)
{
    strncat(mock_chroot_order, "u", sizeof(mock_chroot_order) - strlen(mock_chroot_order) - 1U);
    mock_drop_uid = u;
    if (mock_setuid_err != 0) { errno = mock_setuid_err; return -1; }
    return 0;
}

static int mock_execvp_impl(const char *file, char *const argv[])
{
    strncat(mock_chroot_order, "E", sizeof(mock_chroot_order) - strlen(mock_chroot_order) - 1U);
    snprintf(mock_exec_file, sizeof(mock_exec_file), "%s", file);
    snprintf(mock_exec_arg1, sizeof(mock_exec_arg1), "%s", argv[1] != NULL ? argv[1] : "");
    errno = mock_exec_err;
    return -1;
}

static int test_chroot_cli(const char *dir)
{
    int (*orig_chroot)(const char *) = tu_chroot_fn;
    int (*orig_chdir)(const char *) = tu_chdir_fn;
    int (*orig_setgroups)(size_t, const gid_t *) = tu_setgroups_fn;
    int (*orig_setgid)(gid_t) = tu_setgid_fn;
    int (*orig_setuid)(uid_t) = tu_setuid_fn;
    int (*orig_execvp)(const char *, char *const[]) = tu_execvp_fn;

    tu_chroot_fn = mock_chroot_impl;
    tu_chdir_fn = mock_chdir_impl;
    tu_setgroups_fn = mock_setgroups_impl;
    tu_setgid_fn = mock_setgid_impl;
    tu_setuid_fn = mock_setuid_impl;
    tu_execvp_fn = mock_execvp_impl;

    char adir[240], pwf[260], grf[260];

    snprintf(adir, sizeof(adir), "%s/chr_etc", dir);
    snprintf(pwf, sizeof(pwf), "%s/passwd", adir);
    snprintf(grf, sizeof(grf), "%s/group", adir);
    CHECK(mkdir(adir, 0755) == 0);
    const char *pw_txt = "root:x:0:0:root:/:/bin/sh\nalice:x:1000:100:Alice:/home/alice:/bin/sh\n";
    const char *gr_txt = "dev:x:100:alice\nwheel:x:200:alice,root\n";

    CHECK(write_bytes(pwf, (const uint8_t *)pw_txt, strlen(pw_txt)));
    CHECK(write_bytes(grf, (const uint8_t *)gr_txt, strlen(gr_txt)));

    /* 1. Named --userspec=alice resolves uid/gid + supplementary groups and enforces R->D->G->g->u->E order */
    mock_chroot_reset();
    mock_exec_err = EACCES;
    char *av1[] = {"chroot", "-a", adir, "--userspec=alice", "/tmp/jail", "/bin/pwd", "-P", NULL};

    CHECK(tu_cmd_chroot(7, av1) == 126);
    CHECK(strcmp(mock_chroot_order, "RDGguE") == 0);
    CHECK(strcmp(mock_chroot_path, "/tmp/jail") == 0 && strcmp(mock_chdir_path, "/") == 0);
    CHECK(mock_drop_uid == 1000 && mock_drop_gid == 100 && mock_drop_ngroups == 2U
        && mock_drop_groups[0] == 100 && mock_drop_groups[1] == 200);
    CHECK(strcmp(mock_exec_file, "/bin/pwd") == 0 && strcmp(mock_exec_arg1, "-P") == 0);

    /* 2. Named --userspec alice:wheel overrides primary gid; ENOENT returns 127 */
    mock_chroot_reset();
    mock_exec_err = ENOENT;
    char *av2[] = {"chroot", "-a", adir, "--userspec", "alice:wheel", "/tmp/jail", "/bin/missing", NULL};

    CHECK(tu_cmd_chroot(7, av2) == 127);
    CHECK(mock_drop_uid == 1000 && mock_drop_gid == 200 && mock_drop_ngroups == 2U
        && mock_drop_groups[0] == 200 && mock_drop_groups[1] == 100);

    /* 3. Numeric UID:GID works; numeric UID without :GID rejected (125); unknown user/group rejected (125) */
    mock_chroot_reset();
    char *av3[] = {"chroot", "--userspec=1001:1002", "/tmp/jail", NULL};

    CHECK(tu_cmd_chroot(3, av3) == 127);
    CHECK(mock_drop_uid == 1001 && mock_drop_gid == 1002 && mock_drop_ngroups == 1U
        && strcmp(mock_exec_arg1, "-i") == 0);

    mock_chroot_reset();
    char *av_num_nog[] = {"chroot", "--userspec=1001", "/tmp/jail", "/bin/sh", NULL};

    CHECK(tu_cmd_chroot(4, av_num_nog) == 125 && mock_chroot_order[0] == '\0');
    char *av_badu[] = {"chroot", "-a", adir, "--userspec=nobody", "/tmp/jail", "/bin/sh", NULL};

    CHECK(tu_cmd_chroot(6, av_badu) == 125 && mock_chroot_order[0] == '\0');
    char *av_badg[] = {"chroot", "-a", adir, "--userspec=alice:nogrp", "/tmp/jail", "/bin/sh", NULL};

    CHECK(tu_cmd_chroot(6, av_badg) == 125 && mock_chroot_order[0] == '\0');

    /* 4. chroot() / chdir() / setgroups() / setgid() / setuid() failures return 125 without invoking execvp */
    mock_chroot_reset();
    mock_chroot_err = EPERM;
    char *av4[] = {"chroot", "/tmp/jail", "/bin/pwd", NULL};

    CHECK(tu_cmd_chroot(3, av4) == 125 && strcmp(mock_chroot_order, "R") == 0);

    mock_chroot_reset();
    mock_chdir_err = EACCES;
    CHECK(tu_cmd_chroot(3, av4) == 125 && strcmp(mock_chroot_order, "RD") == 0);

    mock_chroot_reset();
    mock_setgroups_err = EPERM;
    CHECK(tu_cmd_chroot(7, av1) == 125 && strcmp(mock_chroot_order, "RDG") == 0);

    mock_chroot_reset();
    mock_setgid_err = EPERM;
    CHECK(tu_cmd_chroot(7, av1) == 125 && strcmp(mock_chroot_order, "RDGg") == 0);

    mock_chroot_reset();
    mock_setuid_err = EPERM;
    CHECK(tu_cmd_chroot(7, av1) == 125 && strcmp(mock_chroot_order, "RDGgu") == 0);

    /* Malformed --userspec forms return 125 without invoking chroot */
    mock_chroot_reset();
    char *av_m1[] = {"chroot", "--userspec=", "/tmp/jail", "/bin/pwd", NULL};
    char *av_m2[] = {"chroot", "--userspec=alice:", "/tmp/jail", "/bin/pwd", NULL};
    char *av_m3[] = {"chroot", "--userspec=:dev", "/tmp/jail", "/bin/pwd", NULL};

    CHECK(tu_cmd_chroot(4, av_m1) == 125 && mock_chroot_order[0] == '\0');
    CHECK(tu_cmd_chroot(4, av_m2) == 125 && mock_chroot_order[0] == '\0');
    CHECK(tu_cmd_chroot(4, av_m3) == 125 && mock_chroot_order[0] == '\0');

    /* Supplementary group clamping when user belongs to > 16 groups in /etc/group */
    {
        char big_gr[1024];
        size_t pos = 0U;

        for (int g = 0; g < 22; ++g) {
            pos += (size_t)snprintf(big_gr + pos, sizeof(big_gr) - pos, "g%d:x:%d:alice\n", g, 300 + g);
        }
        CHECK(write_bytes(grf, (const uint8_t *)big_gr, pos));
        mock_chroot_reset();
        CHECK(tu_cmd_chroot(7, av1) == 127);
        long sys_ng = sysconf(_SC_NGROUPS_MAX);
        size_t exp_cap = (sys_ng > 0 && sys_ng < 16L) ? (size_t)sys_ng : 16U;

        CHECK(mock_drop_ngroups == exp_cap);
    }

    /* 5. Missing NEWROOT -> 125 */
    char *av5[] = {"chroot", NULL};

    CHECK(tu_cmd_chroot(1, av5) == 125);

    tu_chroot_fn = orig_chroot;
    tu_chdir_fn = orig_chdir;
    tu_setgroups_fn = orig_setgroups;
    tu_setgid_fn = orig_setgid;
    tu_setuid_fn = orig_setuid;
    tu_execvp_fn = orig_execvp;

    (void)unlink(pwf);
    (void)unlink(grf);
    (void)rmdir(adir);
    return 0;
}

static uint64_t test_mfs_fnv1a(const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint64_t h = MICROS_MFS_FNV_OFFSET;

    for (size_t i = 0U; i < len; ++i) {
        h = (h ^ p[i]) * MICROS_MFS_FNV_PRIME;
    }
    return h;
}

static bool test_mfs_rw_blk(const char *path, uint32_t blk, void *buf, bool do_write)
{
    int fd = open(path, do_write ? O_RDWR : O_RDONLY);

    if (fd < 0) return false;
    off_t off = (off_t)((uint64_t)blk * (uint64_t)MICROS_MFS_BLOCK_SIZE);
    ssize_t n = do_write
        ? pwrite(fd, buf, MICROS_MFS_BLOCK_SIZE, off)
        : pread(fd, buf, MICROS_MFS_BLOCK_SIZE, off);

    (void)close(fd);
    return n == (ssize_t)MICROS_MFS_BLOCK_SIZE;
}

static bool test_mfs_read_file(const char *path, uint8_t *buf, size_t cap, size_t *out_len)
{
    int fd = open(path, O_RDONLY);

    if (fd < 0) return false;
    size_t off = 0U;

    while (off < cap) {
        ssize_t n = read(fd, buf + off, cap - off);

        if (n < 0) {
            if (errno == EINTR) continue;
            (void)close(fd);
            return false;
        }
        if (n == 0) break;
        off += (size_t)n;
    }
    (void)close(fd);
    *out_len = off;
    return true;
}

static uint32_t test_mfs_prng(uint32_t *state)
{
    uint32_t x = *state;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static int test_mkfs_and_fsck_mfs(const char *dir)
{
    char img[320];
    char smallf[320];
    char zerof[320];
    char symf[320];
    uint8_t blk[MICROS_MFS_BLOCK_SIZE];
    uint8_t blk2[MICROS_MFS_BLOCK_SIZE];

    (void)snprintf(img, sizeof(img), "%s/vol.mfs", dir);
    (void)snprintf(smallf, sizeof(smallf), "%s/small.txt", dir);
    (void)snprintf(zerof, sizeof(zerof), "%s/zero.mfs", dir);
    (void)snprintf(symf, sizeof(symf), "%s/link.mfs", dir);

    /* 1. mkfs.mfs CLI validation, overwrite guard, O_NOFOLLOW, and default zero-file sizing. */
    {
        char *av_bad1[] = {"mkfs.mfs", NULL};
        char *av_bad2[] = {"mkfs.mfs", "-b", "10", img, NULL};
        char *av_bad3[] = {"mkfs.mfs", "-b", "99999", img, NULL};
        char *av_bad4[] = {"mkfs.mfs", "-z", img, NULL};

        CHECK(tu_cmd_mkfs_mfs(1, av_bad1) == 1);
        CHECK(tu_cmd_mkfs_mfs(4, av_bad2) == 1);
        CHECK(tu_cmd_mkfs_mfs(4, av_bad3) == 1);
        CHECK(tu_cmd_mkfs_mfs(3, av_bad4) == 1);

        /* Nonexistent path without -b must fail WITHOUT creating a stray 0-byte file! */
        {
            char nofile[320];
            struct stat st_no;

            (void)snprintf(nofile, sizeof(nofile), "%s/should_not_exist.mfs", dir);
            char *av_nob[] = {"mkfs.mfs", "-q", nofile, NULL};

            CHECK(tu_cmd_mkfs_mfs(3, av_nob) == 1);
            CHECK(stat(nofile, &st_no) != 0 && errno == ENOENT);
        }

        /* Non-zero short file (< 4096 bytes) must be protected without -f! */
        CHECK(write_bytes(smallf, (const uint8_t *)"DO_NOT_CLOBBER", 14U));
        char *av_prot[] = {"mkfs.mfs", "-q", "-b", "64", smallf, NULL};

        CHECK(tu_cmd_mkfs_mfs(5, av_prot) == 1);

        /* Pre-allocated zero file (64 blocks) formats cleanly without -b or -f. */
        int zfd = open(zerof, O_RDWR | O_CREAT | O_TRUNC, 0644);

        CHECK(zfd >= 0);
        CHECK(ftruncate(zfd, (off_t)(64U * MICROS_MFS_BLOCK_SIZE)) == 0);
        CHECK(close(zfd) == 0);
        char *av_zero[] = {"mkfs.mfs", "-q", zerof, NULL};
        char *av_chkz[] = {"fsck.mfs", "-n", "-q", zerof, NULL};

        CHECK(tu_cmd_mkfs_mfs(3, av_zero) == 0);
        CHECK(tu_cmd_fsck_mfs(4, av_chkz) == 0);

        /* Symlink refused by both mkfs.mfs and fsck.mfs (O_NOFOLLOW). */
        CHECK(symlink(zerof, symf) == 0);
        char *av_sym1[] = {"mkfs.mfs", "-q", "-f", "-b", "64", symf, NULL};
        char *av_sym2[] = {"fsck.mfs", "-n", "-q", symf, NULL};

        CHECK(tu_cmd_mkfs_mfs(6, av_sym1) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_sym2) == 8);
        CHECK(unlink(symf) == 0);
        CHECK(unlink(smallf) == 0);
        CHECK(unlink(zerof) == 0);
    }

    /* 2. Format 96-block volume -> clean check -> overwrite guard -> force reformat. */
    {
        char *av_mk[] = {"mkfs.mfs", "-q", "-b", "96", img, NULL};
        char *av_mkf[] = {"mkfs.mfs", "-q", "-f", "-b", "96", img, NULL};
        char *av_n[] = {"fsck.mfs", "-n", "-q", img, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", img, NULL};
        char *av_bad[] = {"fsck.mfs", "-n", "-y", img, NULL};

        CHECK(tu_cmd_mkfs_mfs(5, av_mk) == 0);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 0); /* Idempotent clean pass. */
        CHECK(tu_cmd_mkfs_mfs(5, av_mk) == 1); /* Refuses overwrite without -f. */
        CHECK(tu_cmd_mkfs_mfs(6, av_mkf) == 0);
        CHECK(tu_cmd_fsck_mfs(4, av_bad) == 8);
    }

    /* 3. Dirty superblock + bad checksum + non-zero reserved: verify -n is strictly read-only! */
    {
        uint8_t *snap1 = (uint8_t *)malloc(96U * MICROS_MFS_BLOCK_SIZE);
        uint8_t *snap2 = (uint8_t *)malloc(96U * MICROS_MFS_BLOCK_SIZE);

        CHECK(snap1 != NULL && snap2 != NULL);
        CHECK(test_mfs_rw_blk(img, 0, blk, false));
        struct micros_mfs_superblock *sb = (struct micros_mfs_superblock *)blk;

        sb->mount_state = MICROS_MFS_STATE_DIRTY;
        sb->reserved[17] = 0x55U;
        sb->checksum ^= UINT64_C(0x12345678);
        CHECK(test_mfs_rw_blk(img, 0, blk, true));

        size_t sz1 = 0U, sz2 = 0U;

        CHECK(test_mfs_read_file(img, snap1, 96U * MICROS_MFS_BLOCK_SIZE, &sz1) && sz1 == 96U * MICROS_MFS_BLOCK_SIZE);
        char *av_n[] = {"fsck.mfs", "-n", "-q", img, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", img, NULL};

        CHECK(tu_cmd_fsck_mfs(4, av_n) == 4);
        CHECK(test_mfs_read_file(img, snap2, 96U * MICROS_MFS_BLOCK_SIZE, &sz2) && sz2 == sz1);
        CHECK(memcmp(snap1, snap2, sz1) == 0); /* -n did NOT touch a single byte! */
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);
        free(snap1);
        free(snap2);
    }

    /* 4. Valid committed MFJ1 redo journal transaction replay AND torn journal clearing. */
    {
        struct {
            uint32_t magic;
            uint32_t count;
            struct { uint32_t target; uint32_t reserved; uint64_t checksum; } records[12];
            uint64_t checksum;
        } jhdr;
        uint32_t data_end = 96U - 13U; /* 83 */
        uint8_t new_imap[MICROS_MFS_BLOCK_SIZE];
        uint8_t new_zmap[MICROS_MFS_BLOCK_SIZE];
        uint8_t new_itab[MICROS_MFS_BLOCK_SIZE];
        uint8_t new_rdir[MICROS_MFS_BLOCK_SIZE];
        uint8_t new_data[MICROS_MFS_BLOCK_SIZE];

        CHECK(test_mfs_rw_blk(img, 1, new_imap, false));
        CHECK(test_mfs_rw_blk(img, 2, new_zmap, false));
        CHECK(test_mfs_rw_blk(img, 3, new_itab, false));
        CHECK(test_mfs_rw_blk(img, 35, new_rdir, false));
        memset(new_data, 0, sizeof(new_data));
        memcpy(new_data, "JOURNAL_REPLAY_OK", 17U);

        /* Stage a committed creation of /jfile (ino 2, data block 36) solely in the journal! */
        new_imap[2 / 8] |= (uint8_t)(1U << (2 % 8));
        new_zmap[36 / 8] |= (uint8_t)(1U << (36 % 8));
        struct micros_mfs_disk_inode *inodes = (struct micros_mfs_disk_inode *)new_itab;

        inodes[2] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U,
            .generation = 1U,
            .nlink = 1U,
            .size = 17U,
            .direct = {36U, 0, 0, 0, 0, 0, 0, 0},
        };
        struct micros_mfs_dirent *ents = (struct micros_mfs_dirent *)new_rdir;

        ents[2].inode = 2U;
        ents[2].name_len = 5U;
        ents[2].file_type = MICROS_MFS_DTYPE_REG;
        memcpy(ents[2].name, "jfile", 5U);

        /* Write journal slots 0..4 and committed header at data_end. */
        CHECK(test_mfs_rw_blk(img, data_end + 1U, new_imap, true));
        CHECK(test_mfs_rw_blk(img, data_end + 2U, new_zmap, true));
        CHECK(test_mfs_rw_blk(img, data_end + 3U, new_itab, true));
        CHECK(test_mfs_rw_blk(img, data_end + 4U, new_rdir, true));
        CHECK(test_mfs_rw_blk(img, data_end + 5U, new_data, true));
        memset(&jhdr, 0, sizeof(jhdr));
        jhdr.magic = UINT32_C(0x314a464d);
        jhdr.count = 5U;
        jhdr.records[0].target = 1U;  jhdr.records[0].checksum = test_mfs_fnv1a(new_imap, MICROS_MFS_BLOCK_SIZE);
        jhdr.records[1].target = 2U;  jhdr.records[1].checksum = test_mfs_fnv1a(new_zmap, MICROS_MFS_BLOCK_SIZE);
        jhdr.records[2].target = 3U;  jhdr.records[2].checksum = test_mfs_fnv1a(new_itab, MICROS_MFS_BLOCK_SIZE);
        jhdr.records[3].target = 35U; jhdr.records[3].checksum = test_mfs_fnv1a(new_rdir, MICROS_MFS_BLOCK_SIZE);
        jhdr.records[4].target = 36U; jhdr.records[4].checksum = test_mfs_fnv1a(new_data, MICROS_MFS_BLOCK_SIZE);
        jhdr.checksum = test_mfs_fnv1a(&jhdr, offsetof(__typeof__(jhdr), checksum));
        memset(blk, 0, sizeof(blk));
        memcpy(blk, &jhdr, sizeof(jhdr));
        CHECK(test_mfs_rw_blk(img, data_end, blk, true));

        char *av_n[] = {"fsck.mfs", "-n", "-q", img, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", img, NULL};

        CHECK(tu_cmd_fsck_mfs(4, av_n) == 4);
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);
        /* Verify journal replay actually installed data block 36 and cleared journal header! */
        CHECK(test_mfs_rw_blk(img, 36, blk, false));
        CHECK(memcmp(blk, "JOURNAL_REPLAY_OK", 17U) == 0);
        CHECK(test_mfs_rw_blk(img, data_end, blk, false));
        CHECK(blk[0] == 0U && blk[4] == 0U);

        /* Now inject a torn/corrupt journal header and verify fsck.mfs -y clears it. */
        memset(blk, 0xaa, 32U);
        CHECK(test_mfs_rw_blk(img, data_end, blk, true));
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 4);
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);
    }

    /* 5. Corrupt '.', '..', duplicate dirent, wrong dtype, dangling dirent, dir cycle,
     *    cross-linked data block, orphan regular file, dead orphan, and indirect/dindirect trees. */
    {
        /* Prepare:
         * - ino 2 ("jfile") uses block 36
         * - ino 3 ("dup_target", regular file) cross-linked to SAME block 36!
         * - ino 4 (subdir "sub") with corrupt '.', '..', cycle entry pointing back to root 1,
         *   wrong file_type on a child, duplicate name, dangling entry, and non-zero unused slot
         * - ino 5 (orphan allocated regular file with data at block 40 -> /lost+found/ino_5)
         * - ino 6 (dead orphan with nlink=0 -> reclaimed while preserving generation=7)
         * - ino 7 (regular file with single-indirect block 41 -> block 42, plus invalid past-extent ptr)
         * - ino 8 (regular file with double-indirect block 43 -> L2 block 44 -> block 45)
         */
        CHECK(test_mfs_rw_blk(img, 1, blk, false));
        for (uint32_t i = 2U; i <= 8U; ++i) blk[i / 8] |= (uint8_t)(1U << (i % 8));
        blk[99 / 8] |= (uint8_t)(1U << (99 % 8)); /* stray imap bit */
        CHECK(test_mfs_rw_blk(img, 1, blk, true));

        CHECK(test_mfs_rw_blk(img, 2, blk, false));
        blk[75 / 8] |= (uint8_t)(1U << (75 % 8)); /* leaked zmap bit */
        blk[4095] = 0xffU; /* out-of-range tail garbage beyond total_blocks */
        CHECK(test_mfs_rw_blk(img, 2, blk, true));

        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        struct micros_mfs_disk_inode *inodes = (struct micros_mfs_disk_inode *)blk;

        inodes[0].size = 123U; /* corrupt reserved inode 0 */
        inodes[0].generation = 5U;
        inodes[3] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U,
            .generation = 0U, /* invalid zero generation -> fixed to 1 */
            .nlink = 5U,      /* drifted nlink -> fixed to 1 */
            .flags = 9U,      /* non-zero flags -> fixed to 0 */
            .size = 17U,
            .direct = {36U, 999U, 0, 0, 0, 0, 0, 0}, /* 36 cross-linked with ino 2, 999 out-of-range! */
        };
        inodes[3].reserved[0] = 42U;
        inodes[4] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U,
            .generation = 2U,
            .nlink = 1U, /* wrong -> fixed to 2 */
            .size = MICROS_MFS_BLOCK_SIZE,
            .direct = {37U, 0, 0, 0, 0, 0, 0, 0},
        };
        inodes[5] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0600U,
            .generation = 3U,
            .nlink = 1U,
            .size = 11U,
            .direct = {40U, 0, 0, 0, 0, 0, 0, 0},
        };
        inodes[6] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U,
            .generation = 7U,
            .nlink = 0U, /* dead orphan */
            .size = 4U,
            .direct = {46U, 0, 0, 0, 0, 0, 0, 0},
        };
        inodes[7] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U,
            .generation = 1U,
            .nlink = 1U,
            .size = (uint64_t)(MICROS_MFS_DIRECT_BLOCKS + 1U) * MICROS_MFS_BLOCK_SIZE,
            .indirect = 41U,
        };
        inodes[8] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U,
            .generation = 1U,
            .nlink = 1U,
            .size = (uint64_t)(MICROS_MFS_SINGLE_INDIRECT_END + 1U) * MICROS_MFS_BLOCK_SIZE,
            .dindirect = 43U,
        };
        CHECK(test_mfs_rw_blk(img, 3, blk, true));

        /* Write orphan file data block 40, indirect block 41 -> 42, dindirect 43 -> 44 -> 45. */
        memset(blk, 0, sizeof(blk));
        memcpy(blk, "ORPHAN_DATA", 11U);
        CHECK(test_mfs_rw_blk(img, 40, blk, true));
        memset(blk, 0, sizeof(blk));
        ((uint32_t *)blk)[0] = 42U;
        ((uint32_t *)blk)[50] = 49U; /* past-extent pointer in indirect block -> cleared! */
        CHECK(test_mfs_rw_blk(img, 41, blk, true));
        memset(blk, 0, sizeof(blk));
        ((uint32_t *)blk)[0] = 44U;
        CHECK(test_mfs_rw_blk(img, 43, blk, true));
        memset(blk, 0, sizeof(blk));
        ((uint32_t *)blk)[0] = 45U;
        CHECK(test_mfs_rw_blk(img, 44, blk, true));

        /* Root directory: add "xlinked" (ino 3), "sub" (ino 4), "indf" (ino 7), "dindf" (ino 8),
         * plus duplicate "jfile" and dangling entry to free ino 50. */
        CHECK(test_mfs_rw_blk(img, 35, blk, false));
        struct micros_mfs_dirent *rents = (struct micros_mfs_dirent *)blk;

        rents[3] = (struct micros_mfs_dirent){.inode = 3U, .name_len = 7U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[3].name, "xlinked", 7U); /* wrong dtype DIR for REG -> fixed */
        rents[4] = (struct micros_mfs_dirent){.inode = 4U, .name_len = 3U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[4].name, "sub", 3U);
        rents[5] = (struct micros_mfs_dirent){.inode = 7U, .name_len = 4U, .file_type = MICROS_MFS_DTYPE_REG};
        memcpy(rents[5].name, "indf", 4U);
        rents[6] = (struct micros_mfs_dirent){.inode = 8U, .name_len = 5U, .file_type = MICROS_MFS_DTYPE_REG};
        memcpy(rents[6].name, "dindf", 5U);
        rents[7] = (struct micros_mfs_dirent){.inode = 2U, .name_len = 5U, .file_type = MICROS_MFS_DTYPE_REG};
        memcpy(rents[7].name, "jfile", 5U); /* duplicate name! */
        rents[8] = (struct micros_mfs_dirent){.inode = 50U, .name_len = 6U, .file_type = MICROS_MFS_DTYPE_REG};
        memcpy(rents[8].name, "dangle", 6U); /* dangling! */
        rents[9].inode = 0U;
        rents[9].name[0] = 'Z'; /* non-zero unused slot! */
        CHECK(test_mfs_rw_blk(img, 35, blk, true));

        /* Subdir block 37: corrupt '.' and '..' plus a cycle entry pointing to root inode 1! */
        memset(blk, 0, sizeof(blk));
        struct micros_mfs_dirent *sents = (struct micros_mfs_dirent *)blk;

        sents[0] = (struct micros_mfs_dirent){.inode = 99U, .name_len = 1U, .file_type = MICROS_MFS_DTYPE_REG};
        sents[0].name[0] = 'X';
        sents[1] = (struct micros_mfs_dirent){.inode = 99U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_REG};
        sents[1].name[0] = 'Y';
        sents[2] = (struct micros_mfs_dirent){.inode = 1U, .name_len = 4U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(sents[2].name, "loop", 4U); /* cycle back to root! */
        CHECK(test_mfs_rw_blk(img, 37, blk, true));

        char *av_n[] = {"fsck.mfs", "-n", "-q", img, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", img, NULL};

        CHECK(tu_cmd_fsck_mfs(4, av_n) == 4);
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);

        /* Verify repairs:
         * - ino 2 and ino 3 now own DIFFERENT data blocks with IDENTICAL payload "JOURNAL_REPLAY_OK"!
         * - dead orphan ino 6 cleared while preserving generation == 7!
         * - reserved ino 0 cleared while preserving generation == 5!
         * - orphan ino 5 reconnected into /lost+found with nlink == 1! */
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        CHECK(inodes[0].mode == 0U && inodes[0].size == 0U && inodes[0].generation == 5U);
        CHECK(inodes[6].mode == 0U && inodes[6].size == 0U && inodes[6].generation == 7U);
        CHECK(inodes[2].direct[0] == 36U);
        CHECK(inodes[3].direct[0] >= MICROS_MFS_FIRST_DATA_BLOCK && inodes[3].direct[0] != 36U);
        CHECK(inodes[3].direct[1] == 0U && inodes[3].generation == 1U && inodes[3].nlink == 1U);
        CHECK(inodes[5].nlink == 1U && inodes[5].direct[0] == 40U);
        CHECK(test_mfs_rw_blk(img, inodes[3].direct[0], blk2, false));
        CHECK(memcmp(blk2, "JOURNAL_REPLAY_OK", 17U) == 0);
    }

    /* 6. Deterministic randomized corruption & repair convergence test (prints replayable seed). */
    {
        uint32_t seed = UINT32_C(0x5a2f19d3);
        uint32_t rng = seed;
        char *av_n[] = {"fsck.mfs", "-n", "-q", img, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", img, NULL};

        for (unsigned iter = 0U; iter < 12U; ++iter) {
            uint32_t r = test_mfs_prng(&rng);

            /* Inject random recoverable faults: bitmap bits, nlink drift, dirty flag, checksum, unused slot. */
            if ((r & 1U) != 0U) {
                CHECK(test_mfs_rw_blk(img, 2, blk, false));
                uint32_t bit = 35U + (test_mfs_prng(&rng) % 45U);

                blk[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
                CHECK(test_mfs_rw_blk(img, 2, blk, true));
            }
            if ((r & 2U) != 0U) {
                CHECK(test_mfs_rw_blk(img, 0, blk, false));
                struct micros_mfs_superblock *sb = (struct micros_mfs_superblock *)blk;

                sb->mount_state = MICROS_MFS_STATE_DIRTY;
                sb->checksum ^= (uint64_t)test_mfs_prng(&rng) | 1U;
                CHECK(test_mfs_rw_blk(img, 0, blk, true));
            }
            if ((r & 4U) != 0U) {
                CHECK(test_mfs_rw_blk(img, 3, blk, false));
                struct micros_mfs_disk_inode *inodes = (struct micros_mfs_disk_inode *)blk;

                inodes[2].nlink = 10U + (iter % 5U);
                inodes[2].flags = 1U;
                CHECK(test_mfs_rw_blk(img, 3, blk, true));
            }
            if ((r & 8U) != 0U) {
                CHECK(test_mfs_rw_blk(img, 35, blk, false));
                struct micros_mfs_dirent *rents = (struct micros_mfs_dirent *)blk;

                rents[20].inode = 0U;
                rents[20].name[3] = 'Q';
                CHECK(test_mfs_rw_blk(img, 35, blk, true));
            }
            int rc_chk = tu_cmd_fsck_mfs(4, av_n);

            if (rc_chk != 0) {
                int rc_fix = tu_cmd_fsck_mfs(4, av_y);
                int rc_post = tu_cmd_fsck_mfs(4, av_n);

                if (rc_fix != 1 || rc_post != 0) {
                    fprintf(stderr, "mfs fuzz FAIL seed=0x%08x iter=%u rc_fix=%d rc_post=%d\n",
                            seed, iter, rc_fix, rc_post);
                    return 1;
                }
            }
        }
    }

    /* 7. Adversarial edge cases: cross-linked directory blocks, invalid trailing dir block,
     *    cross-linked indirect blocks, and /lost+found non-dir collision guard. */
    {
        char *av_mkf[] = {"mkfs.mfs", "-q", "-f", "-b", "96", img, NULL};
        char *av_n[] = {"fsck.mfs", "-n", "-q", img, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", img, NULL};

        CHECK(tu_cmd_mkfs_mfs(6, av_mkf) == 0);

        /* Two subdirs (ino 2 "d1", ino 3 "d2") sharing block 36, plus d1 having broken direct[1]=0;
         * two files (ino 4 "f1", ino 5 "f2") sharing single-indirect block 37 -> data block 38. */
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        struct micros_mfs_disk_inode *inodes = (struct micros_mfs_disk_inode *)blk;

        inodes[2] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U, .generation = 1U, .nlink = 2U,
            .size = 2U * MICROS_MFS_BLOCK_SIZE, .direct = {36U, 0U, 0, 0, 0, 0, 0, 0},
        };
        inodes[3] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U, .generation = 1U, .nlink = 2U,
            .size = MICROS_MFS_BLOCK_SIZE, .direct = {36U, 0, 0, 0, 0, 0, 0, 0},
        };
        inodes[4] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U, .generation = 1U, .nlink = 1U,
            .size = (uint64_t)(MICROS_MFS_DIRECT_BLOCKS + 1U) * MICROS_MFS_BLOCK_SIZE,
            .indirect = 37U,
        };
        inodes[5] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U, .generation = 1U, .nlink = 1U,
            .size = (uint64_t)(MICROS_MFS_DIRECT_BLOCKS + 1U) * MICROS_MFS_BLOCK_SIZE,
            .indirect = 37U,
        };
        CHECK(test_mfs_rw_blk(img, 3, blk, true));

        memset(blk, 0, sizeof(blk));
        struct micros_mfs_dirent *dents = (struct micros_mfs_dirent *)blk;

        dents[0] = (struct micros_mfs_dirent){.inode = 2U, .name_len = 1U, .file_type = MICROS_MFS_DTYPE_DIR};
        dents[0].name[0] = '.';
        dents[1] = (struct micros_mfs_dirent){.inode = 1U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_DIR};
        dents[1].name[0] = '.'; dents[1].name[1] = '.';
        CHECK(test_mfs_rw_blk(img, 36, blk, true));

        memset(blk, 0, sizeof(blk));
        ((uint32_t *)blk)[0] = 38U;
        CHECK(test_mfs_rw_blk(img, 37, blk, true));
        memset(blk, 0, sizeof(blk));
        memcpy(blk, "IND_CLONE_OK", 12U);
        CHECK(test_mfs_rw_blk(img, 38, blk, true));

        CHECK(test_mfs_rw_blk(img, 35, blk, false));
        struct micros_mfs_dirent *rents = (struct micros_mfs_dirent *)blk;

        rents[2] = (struct micros_mfs_dirent){.inode = 2U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[2].name, "d1", 2U);
        rents[3] = (struct micros_mfs_dirent){.inode = 3U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[3].name, "d2", 2U);
        rents[4] = (struct micros_mfs_dirent){.inode = 4U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_REG};
        memcpy(rents[4].name, "f1", 2U);
        rents[5] = (struct micros_mfs_dirent){.inode = 5U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_REG};
        memcpy(rents[5].name, "f2", 2U);
        CHECK(test_mfs_rw_blk(img, 35, blk, true));

        CHECK(tu_cmd_fsck_mfs(4, av_n) == 4);
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);

        /* Verify d1 truncated to 4096, d2 got cloned block with its own '.', and f2 cloned indirect+data! */
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        CHECK(inodes[2].size == MICROS_MFS_BLOCK_SIZE && inodes[2].direct[0] == 36U);
        CHECK(inodes[3].direct[0] >= MICROS_MFS_FIRST_DATA_BLOCK && inodes[3].direct[0] != 36U);
        CHECK(inodes[4].indirect == 37U);
        CHECK(inodes[5].indirect >= MICROS_MFS_FIRST_DATA_BLOCK && inodes[5].indirect != 37U);
        CHECK(test_mfs_rw_blk(img, inodes[5].indirect, blk2, false));
        uint32_t f2_data = ((uint32_t *)blk2)[0];

        CHECK(f2_data >= MICROS_MFS_FIRST_DATA_BLOCK && f2_data != 38U);
        CHECK(test_mfs_rw_blk(img, f2_data, blk2, false));
        CHECK(memcmp(blk2, "IND_CLONE_OK", 12U) == 0);

        /* /lost+found exists as a regular file -> orphan reconnection refuses duplicate name (rc=4)! */
        CHECK(test_mfs_rw_blk(img, 1, blk, false));
        blk[9 / 8] |= (uint8_t)(1U << (9 % 8));
        blk[10 / 8] |= (uint8_t)(1U << (10 % 8));
        CHECK(test_mfs_rw_blk(img, 1, blk, true));
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        inodes[9] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U, .generation = 1U, .nlink = 1U, .size = 0U,
        };
        inodes[10] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_REGULAR | 0644U, .generation = 1U, .nlink = 1U,
            .size = 11U, .direct = {55U, 0, 0, 0, 0, 0, 0, 0},
        };
        CHECK(test_mfs_rw_blk(img, 3, blk, true));
        memset(blk, 0, sizeof(blk));
        memcpy(blk, "SAVED_ORPHN", 11U);
        CHECK(test_mfs_rw_blk(img, 55, blk, true));
        CHECK(test_mfs_rw_blk(img, 2, blk, false));
        blk[55 / 8] |= (uint8_t)(1U << (55 % 8));
        CHECK(test_mfs_rw_blk(img, 2, blk, true));
        CHECK(test_mfs_rw_blk(img, 35, blk, false));
        rents = (struct micros_mfs_dirent *)blk;
        rents[6] = (struct micros_mfs_dirent){.inode = 9U, .name_len = 10U, .file_type = MICROS_MFS_DTYPE_REG};
        memcpy(rents[6].name, "lost+found", 10U);
        CHECK(test_mfs_rw_blk(img, 35, blk, true));
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 4); /* Unfixable orphan because /lost+found is non-dir */
        /* Verify superblock stays DIRTY when uncorrected errors remain (Finding 2 regression)! */
        CHECK(test_mfs_rw_blk(img, 0, blk, false));
        CHECK(((struct micros_mfs_superblock *)blk)->mount_state == MICROS_MFS_STATE_DIRTY);
        /* Verify no duplicate "lost+found" entry was created, and orphan ino 10's imap/zmap survived! */
        CHECK(test_mfs_rw_blk(img, 1, blk, false));
        CHECK((blk[10 / 8] & (1U << (10 % 8))) != 0U);
        CHECK(test_mfs_rw_blk(img, 2, blk, false));
        CHECK((blk[55 / 8] & (1U << (55 % 8))) != 0U);
        CHECK(test_mfs_rw_blk(img, 35, blk, false));
        int lf_hits = 0;

        for (size_t s = 2; s < MICROS_MFS_DIRENTS_PER_BLOCK; ++s) {
            if (rents[s].inode != 0U && rents[s].name_len == 10U
                && memcmp(rents[s].name, "lost+found", 10U) == 0) {
                ++lf_hits;
            }
        }
        CHECK(lf_hits == 1);
        /* Remove the blocking regular file "/lost+found" (zero slot 6 & clear ino 9 nlink) -> now fsck -y reconnects ino 10! */
        memset(&rents[6], 0, sizeof(rents[6]));
        CHECK(test_mfs_rw_blk(img, 35, blk, true));
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        inodes[9].nlink = 0U;
        CHECK(test_mfs_rw_blk(img, 3, blk, true));
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        CHECK(inodes[10].nlink == 1U && inodes[10].direct[0] == 55U);
        CHECK(test_mfs_rw_blk(img, 55, blk2, false));
        CHECK(memcmp(blk2, "SAVED_ORPHN", 11U) == 0);
    }

    /* 8. Review regressions:
     *    (a) Shared directory indirect block between two 9-block subdirs (dir1 & dir2)
     *        must clone dir2->indirect before cloning shared data block so dir1's child survives!
     *    (b) ENOSPC cloning a cross-linked directory block aborts cleanly (rc=4) without
     *        corrupting nlink or deleting live child inodes! */
    {
        char *av_mkf[] = {"mkfs.mfs", "-q", "-f", "-b", "128", img, NULL};
        char *av_n[] = {"fsck.mfs", "-n", "-q", img, NULL};
        char *av_y[] = {"fsck.mfs", "-y", "-q", img, NULL};

        CHECK(tu_cmd_mkfs_mfs(6, av_mkf) == 0);

        /* dir1 (ino 2): direct[0..7]=36..43, indirect=52 -> [0]=53 (contains sub1 ino 4 at blk 54).
         * dir2 (ino 3): direct[0..7]=44..51, indirect=52 (SHARED!) -> [0]=53 (SHARED!). */
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        struct micros_mfs_disk_inode *inodes = (struct micros_mfs_disk_inode *)blk;

        inodes[2] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U, .generation = 1U, .nlink = 3U,
            .size = 9U * MICROS_MFS_BLOCK_SIZE,
            .direct = {36U, 37U, 38U, 39U, 40U, 41U, 42U, 43U}, .indirect = 52U,
        };
        inodes[3] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U, .generation = 1U, .nlink = 2U,
            .size = 9U * MICROS_MFS_BLOCK_SIZE,
            .direct = {44U, 45U, 46U, 47U, 48U, 49U, 50U, 51U}, .indirect = 52U,
        };
        inodes[4] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U, .generation = 1U, .nlink = 2U,
            .size = MICROS_MFS_BLOCK_SIZE, .direct = {54U, 0, 0, 0, 0, 0, 0, 0},
        };
        CHECK(test_mfs_rw_blk(img, 3, blk, true));

        memset(blk, 0, sizeof(blk));
        for (uint32_t b = 37U; b <= 51U; ++b) {
            if (b != 44U) CHECK(test_mfs_rw_blk(img, b, blk, true));
        }
        /* dir1 block 0 (36), dir2 block 0 (44), sub1 block 0 (54) */
        struct micros_mfs_dirent *dents = (struct micros_mfs_dirent *)blk;

        dents[0] = (struct micros_mfs_dirent){.inode = 2U, .name_len = 1U, .file_type = MICROS_MFS_DTYPE_DIR};
        dents[0].name[0] = '.';
        dents[1] = (struct micros_mfs_dirent){.inode = 1U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_DIR};
        dents[1].name[0] = '.'; dents[1].name[1] = '.';
        CHECK(test_mfs_rw_blk(img, 36, blk, true));
        dents[0].inode = 3U;
        CHECK(test_mfs_rw_blk(img, 44, blk, true));
        dents[0].inode = 4U; dents[1].inode = 2U;
        CHECK(test_mfs_rw_blk(img, 54, blk, true));

        /* Shared indirect block 52 -> data block 53 holding sub1 (ino 4) */
        memset(blk, 0, sizeof(blk));
        ((uint32_t *)blk)[0] = 53U;
        CHECK(test_mfs_rw_blk(img, 52, blk, true));
        memset(blk, 0, sizeof(blk));
        dents[0] = (struct micros_mfs_dirent){.inode = 4U, .name_len = 4U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(dents[0].name, "sub1", 4U);
        CHECK(test_mfs_rw_blk(img, 53, blk, true));

        CHECK(test_mfs_rw_blk(img, 35, blk, false));
        struct micros_mfs_dirent *rents = (struct micros_mfs_dirent *)blk;

        rents[2] = (struct micros_mfs_dirent){.inode = 2U, .name_len = 4U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[2].name, "dir1", 4U);
        rents[3] = (struct micros_mfs_dirent){.inode = 3U, .name_len = 4U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[3].name, "dir2", 4U);
        CHECK(test_mfs_rw_blk(img, 35, blk, true));

        CHECK(tu_cmd_fsck_mfs(4, av_n) == 4);
        CHECK(tu_cmd_fsck_mfs(4, av_y) == 1);
        CHECK(tu_cmd_fsck_mfs(4, av_n) == 0);
        /* Verify dir1 kept indirect 52 -> 53 with sub1 intact, and dir2 got its own cloned indirect! */
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        CHECK(inodes[2].indirect == 52U && inodes[3].indirect != 52U && inodes[3].indirect >= MICROS_MFS_FIRST_DATA_BLOCK);
        CHECK(inodes[4].mode != 0U && inodes[4].nlink == 2U);
        CHECK(test_mfs_rw_blk(img, 52, blk, false));
        CHECK(((uint32_t *)blk)[0] == 53U);
        CHECK(test_mfs_rw_blk(img, 53, blk, false));
        CHECK(((struct micros_mfs_dirent *)blk)[0].inode == 4U);

        /* (b) ENOSPC cloning cross-linked directory block on a 64-block image with ALL data blocks busy! */
        char *av_mk64[] = {"mkfs.mfs", "-q", "-f", "-b", "64", img, NULL};

        CHECK(tu_cmd_mkfs_mfs(6, av_mk64) == 0);
        /* Fill zmap bits 35..50 (every data block in 64-block image busy!) */
        CHECK(test_mfs_rw_blk(img, 2, blk, false));
        for (uint32_t b = 35U; b < 51U; ++b) blk[b / 8U] |= (uint8_t)(1U << (b % 8U));
        CHECK(test_mfs_rw_blk(img, 2, blk, true));
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        inodes[2] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U, .generation = 1U, .nlink = 2U,
            .size = MICROS_MFS_BLOCK_SIZE, .direct = {36U, 0, 0, 0, 0, 0, 0, 0},
        };
        inodes[3] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_DIRECTORY | 0755U, .generation = 1U, .nlink = 2U,
            .size = MICROS_MFS_BLOCK_SIZE, .direct = {36U, 0, 0, 0, 0, 0, 0, 0},
        };
        inodes[4] = (struct micros_mfs_disk_inode){
            .mode = MICROS_MFS_MODE_FIFO | 0644U, .generation = 9U, .nlink = 1U, .size = 0U,
        };
        CHECK(test_mfs_rw_blk(img, 3, blk, true));
        memset(blk, 0, sizeof(blk));
        dents = (struct micros_mfs_dirent *)blk;
        dents[0] = (struct micros_mfs_dirent){.inode = 2U, .name_len = 1U, .file_type = MICROS_MFS_DTYPE_DIR};
        dents[0].name[0] = '.';
        dents[1] = (struct micros_mfs_dirent){.inode = 1U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_DIR};
        dents[1].name[0] = '.'; dents[1].name[1] = '.';
        dents[2] = (struct micros_mfs_dirent){.inode = 4U, .name_len = 5U, .file_type = MICROS_MFS_DTYPE_FIFO};
        memcpy(dents[2].name, "fifo1", 5U);
        CHECK(test_mfs_rw_blk(img, 36, blk, true));
        CHECK(test_mfs_rw_blk(img, 35, blk, false));
        rents = (struct micros_mfs_dirent *)blk;
        rents[2] = (struct micros_mfs_dirent){.inode = 2U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[2].name, "d1", 2U);
        rents[3] = (struct micros_mfs_dirent){.inode = 3U, .name_len = 2U, .file_type = MICROS_MFS_DTYPE_DIR};
        memcpy(rents[3].name, "d2", 2U);
        CHECK(test_mfs_rw_blk(img, 35, blk, true));

        CHECK(tu_cmd_fsck_mfs(4, av_y) == 4);
        /* Verify ENOSPC abort preserved live FIFO child ino 4 and did not zero it! */
        CHECK(test_mfs_rw_blk(img, 3, blk, false));
        inodes = (struct micros_mfs_disk_inode *)blk;
        CHECK(inodes[4].mode == (MICROS_MFS_MODE_FIFO | 0644U) && inodes[4].generation == 9U);
    }

    CHECK(unlink(img) == 0);
    return 0;
}

static uid_t mock_sd_euid = 0U;
static unsigned int mock_sd_slept = 0U;
static int mock_sd_sleep_calls = 0;
static int mock_sd_sleep_interrupt_once = 0;
static int mock_sd_sync_calls = 0;
static int mock_sd_reboot_calls = 0;
static int mock_sd_reboot_mode = 0;
static int mock_sd_reboot_err = 0;
static char mock_sd_syslog_buf[256];
static char mock_sd_stamp_path[320];
static bool mock_sd_stamp_existed_at_sync = false;

static uid_t mock_sd_geteuid(void)
{
    return mock_sd_euid;
}

static unsigned int mock_sd_sleep(unsigned int sec)
{
    ++mock_sd_sleep_calls;
    if (mock_sd_sleep_interrupt_once > 0 && sec > 30U) {
        --mock_sd_sleep_interrupt_once;
        mock_sd_slept += 30U;
        return sec - 30U;
    }
    mock_sd_slept += sec;
    return 0U;
}

static void mock_sd_syslog(const char *msg)
{
    (void)snprintf(mock_sd_syslog_buf, sizeof(mock_sd_syslog_buf), "%s", msg);
}

static void mock_sd_sync(void)
{
    struct stat st;

    ++mock_sd_sync_calls;
    mock_sd_stamp_existed_at_sync =
        (mock_sd_stamp_path[0] != '\0' && stat(mock_sd_stamp_path, &st) == 0);
}

static int mock_sd_reboot(int howto)
{
    ++mock_sd_reboot_calls;
    mock_sd_reboot_mode = howto;
    if (mock_sd_reboot_err != 0) {
        errno = mock_sd_reboot_err;
        return -1;
    }
    return 0;
}

static void mock_sd_reset(void)
{
    mock_sd_euid = 0U;
    mock_sd_slept = 0U;
    mock_sd_sleep_calls = 0;
    mock_sd_sleep_interrupt_once = 0;
    mock_sd_sync_calls = 0;
    mock_sd_reboot_calls = 0;
    mock_sd_reboot_mode = 0;
    mock_sd_reboot_err = 0;
    mock_sd_syslog_buf[0] = '\0';
    mock_sd_stamp_existed_at_sync = false;
}

static int test_shutdown_cli(const char *dir)
{
    char rc_path[320];
    char rc_sym[320];
    char script_body[512];
    char out[512];

    (void)snprintf(rc_path, sizeof(rc_path), "%s/rc.shutdown", dir);
    (void)snprintf(rc_sym, sizeof(rc_sym), "%s/rc.shutdown.sym", dir);
    (void)snprintf(mock_sd_stamp_path, sizeof(mock_sd_stamp_path), "%s/rc_ran.stamp", dir);
    (void)snprintf(script_body, sizeof(script_body), "#!/bin/sh\necho RAN > \"%s\"\n", mock_sd_stamp_path);

    uid_t (*orig_euid)(void) = tu_geteuid_fn;
    unsigned int (*orig_sleep)(unsigned int) = tu_sleep_fn;
    void (*orig_syslog)(const char *) = tu_shutdown_syslog_fn;
    void (*orig_sync)(void) = tu_sync_fn;
    int (*orig_reboot)(int) = tu_reboot_fn;
    const char *orig_rc = tu_rc_shutdown_path;
    uid_t orig_rc_uid = tu_rc_shutdown_expected_uid;

    tu_geteuid_fn = mock_sd_geteuid;
    tu_sleep_fn = mock_sd_sleep;
    tu_shutdown_syslog_fn = mock_sd_syslog;
    tu_sync_fn = mock_sd_sync;
    tu_reboot_fn = mock_sd_reboot;
    tu_rc_shutdown_path = rc_path;
    tu_rc_shutdown_expected_uid = geteuid();

    /* 1. CLI validation & conflicting flags -> exit 2 */
    mock_sd_reset();
    {
        char *av1[] = {"shutdown", NULL};
        char *av2[] = {"shutdown", "-r", "-h", "now", NULL};
        char *av2b[] = {"shutdown", "-H", "-p", "now", NULL};
        char *av3[] = {"shutdown", "+1441", NULL};
        char *av4[] = {"shutdown", "tomorrow", NULL};
        char *av5[] = {"shutdown", "-Z", "now", NULL};

        CHECK(tu_cmd_shutdown(1, av1) == 2);
        CHECK(tu_cmd_shutdown(4, av2) == 2);
        CHECK(tu_cmd_shutdown(4, av2b) == 2);
        CHECK(tu_cmd_shutdown(2, av3) == 2);
        CHECK(tu_cmd_shutdown(2, av4) == 2);
        CHECK(tu_cmd_shutdown(3, av5) == 2);
        CHECK(mock_sd_reboot_calls == 0);
    }

    /* 2. Non-root refused even for -k dry-run */
    mock_sd_reset();
    mock_sd_euid = 1000U;
    {
        char *av[] = {"shutdown", "-k", "now", NULL};

        CHECK(tu_cmd_shutdown(3, av) == 1);
        CHECK(mock_sd_syslog_buf[0] == '\0' && mock_sd_reboot_calls == 0);
    }

    /* 3. Dry-run -k with C0 and C1 control-char message sanitization */
    mock_sd_reset();
    {
        char *av[] = {"shutdown", "-k", "-r", "now", "plan\n\t\x9b""check", NULL};
        int rc = run_capture(tu_cmd_shutdown, 5, av, NULL, out, sizeof(out));

        CHECK(rc == 0);
        CHECK(strstr(out, "shutdown: system going down for reboot [dry-run] now (plan   check)") != NULL);
        CHECK(strstr(mock_sd_syslog_buf, "reboot [dry-run] now (plan   check)") != NULL);
        CHECK(mock_sd_slept == 0U && mock_sd_sync_calls == 0 && mock_sd_reboot_calls == 0);
    }

    /* 4. Valid +2 reboot resumes interrupted sleep(), runs /etc/rc.shutdown BEFORE sync() and reboot(RB_AUTOBOOT)! */
    CHECK(write_bytes(rc_path, (const uint8_t *)script_body, strlen(script_body)));
    CHECK(chmod(rc_path, 0755) == 0);
    (void)unlink(mock_sd_stamp_path);
    mock_sd_reset();
    mock_sd_sleep_interrupt_once = 1;
    {
        char *av[] = {"shutdown", "-r", "-q", "+2", "upgrade", NULL};

        CHECK(tu_cmd_shutdown(5, av) == 0);
        CHECK(mock_sd_sleep_calls == 2 && mock_sd_slept == 120U);
        CHECK(mock_sd_stamp_existed_at_sync);
        CHECK(mock_sd_sync_calls == 1 && mock_sd_reboot_calls == 1 && mock_sd_reboot_mode == RB_AUTOBOOT);
        CHECK(strstr(mock_sd_syslog_buf, "reboot in 2 minute(s) (upgrade)") != NULL);
    }
    CHECK(unlink(mock_sd_stamp_path) == 0);

    /* 5. -H -n skips /etc/rc.shutdown and calls RB_HALT_SYSTEM; -h +0 calls RB_POWER_OFF; reboot error -> exit 1 */
    mock_sd_reset();
    {
        char *av[] = {"shutdown", "-H", "-n", "-q", "now", NULL};

        CHECK(tu_cmd_shutdown(5, av) == 0);
        CHECK(!mock_sd_stamp_existed_at_sync && mock_sd_sync_calls == 1 && mock_sd_reboot_mode == (int)RB_HALT_SYSTEM);
    }
    mock_sd_reset();
    {
        char *av[] = {"shutdown", "-h", "-n", "-q", "+0", NULL};

        CHECK(tu_cmd_shutdown(5, av) == 0);
        CHECK(mock_sd_slept == 0U && mock_sd_sync_calls == 1 && mock_sd_reboot_mode == RB_POWER_OFF);
    }
    mock_sd_reset();
    mock_sd_reboot_err = EPERM;
    {
        char *av[] = {"shutdown", "-p", "-n", "-q", "now", NULL};

        CHECK(tu_cmd_shutdown(5, av) == 1 && mock_sd_reboot_calls == 1);
    }

    /* 6. Untrusted /etc/rc.shutdown (world-writable 0777, symlink, wrong UID) refused without execution */
    CHECK(chmod(rc_path, 0777) == 0);
    mock_sd_reset();
    {
        char *av[] = {"shutdown", "-p", "-q", "now", NULL};

        CHECK(tu_cmd_shutdown(4, av) == 0);
        CHECK(!mock_sd_stamp_existed_at_sync && mock_sd_reboot_calls == 1 && mock_sd_reboot_mode == RB_POWER_OFF);
    }
    CHECK(chmod(rc_path, 0755) == 0);
    CHECK(symlink(rc_path, rc_sym) == 0);
    tu_rc_shutdown_path = rc_sym;
    mock_sd_reset();
    {
        char *av[] = {"shutdown", "-p", "-q", "now", NULL};

        CHECK(tu_cmd_shutdown(4, av) == 0);
        CHECK(!mock_sd_stamp_existed_at_sync && mock_sd_reboot_calls == 1);
    }
    CHECK(unlink(rc_sym) == 0);

    tu_rc_shutdown_path = rc_path;
    tu_rc_shutdown_expected_uid = geteuid() + 1U;
    mock_sd_reset();
    {
        char *av[] = {"shutdown", "-p", "-q", "now", NULL};

        CHECK(tu_cmd_shutdown(4, av) == 0);
        CHECK(!mock_sd_stamp_existed_at_sync && mock_sd_reboot_calls == 1);
    }

    /* Restore hooks & cleanup */
    tu_geteuid_fn = orig_euid;
    tu_sleep_fn = orig_sleep;
    tu_shutdown_syslog_fn = orig_syslog;
    tu_sync_fn = orig_sync;
    tu_reboot_fn = orig_reboot;
    tu_rc_shutdown_path = orig_rc;
    tu_rc_shutdown_expected_uid = orig_rc_uid;
    mock_sd_stamp_path[0] = '\0';
    CHECK(unlink(rc_path) == 0);
    return 0;
}

static char mock_swapon_path[256];
static int mock_swapon_flags;
static int mock_swapon_calls;
static char mock_swapoff_path[256];
static int mock_swapoff_calls;

static int mock_swapon(const char *path, int flags)
{
    (void)snprintf(mock_swapon_path, sizeof(mock_swapon_path), "%s", path);
    mock_swapon_flags = flags;
    ++mock_swapon_calls;
    return 0;
}

static int mock_swapoff(const char *path)
{
    (void)snprintf(mock_swapoff_path, sizeof(mock_swapoff_path), "%s", path);
    ++mock_swapoff_calls;
    return 0;
}

static int test_swap_tools(const char *dir)
{
    char swp[256], tiny[256], pswaps[256], out[1024];
    int (*orig_on)(const char *, int) = tu_swapon_fn;
    int (*orig_off)(const char *) = tu_swapoff_fn;
    const char *orig_ps = tu_proc_swaps_path;

    (void)snprintf(swp, sizeof(swp), "%s/swapfile", dir);
    (void)snprintf(tiny, sizeof(tiny), "%s/tiny", dir);
    (void)snprintf(pswaps, sizeof(pswaps), "%s/proc_swaps", dir);

    /* 1. Too-small file rejected by mkswap. */
    uint8_t small[4096];
    memset(small, 0, sizeof(small));
    CHECK(write_bytes(tiny, small, sizeof(small)));
    char *av_tiny[] = {"mkswap", tiny, NULL};
    CHECK(run_capture(tu_cmd_mkswap, 2, av_tiny, NULL, out, sizeof(out)) == 1);

    /* 2. Valid 36 KiB file (1 header + 8 swap pages) formatted cleanly with MICROSSWP1 + FNV-1a. */
    int fd = open(swp, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && ftruncate(fd, 9 * 4096) == 0 && close(fd) == 0);
    char *av_mk[] = {"mkswap", "-L", "myswap", swp, NULL};
    CHECK(run_capture(tu_cmd_mkswap, 4, av_mk, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "size = 32 KiB (8 pages)") != NULL);

    size_t sz = 0;
    uint8_t *raw = tu_read_file(swp, &sz);
    CHECK(raw != NULL && sz == 9U * 4096U);
    CHECK(tu_r32(raw + 0U) == 1U && tu_r32(raw + 4U) == 4096U && tu_r32(raw + 8U) == 8U);
    CHECK(memcmp(raw + 4086U, "MICROSSWP1", 10U) == 0);
    CHECK(memcmp(raw + 24U, "myswap", 6U) == 0);
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < 16U; ++i) { h ^= raw[i]; h *= UINT64_C(0x100000001b3); }
    for (size_t i = 4086U; i < 4096U; ++i) { h ^= raw[i]; h *= UINT64_C(0x100000001b3); }
    CHECK(tu_r64(raw + 16U) == h);
    free(raw);

    /* 3. swapon -p, swapon -s, swapoff, swapoff -a. */
    tu_swapon_fn = mock_swapon;
    tu_swapoff_fn = mock_swapoff;
    tu_proc_swaps_path = pswaps;
    mock_swapon_calls = 0;
    mock_swapoff_calls = 0;
    const char *fake_ps =
        "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n"
        "/persist/swapfile\tfile\t\t2048\t\t64\t\t10\n";
    CHECK(write_bytes(pswaps, (const uint8_t *)fake_ps, strlen(fake_ps)));

    char *av_badp[] = {"swapon", "-p", "", swp, NULL};
    CHECK(tu_cmd_swapon(4, av_badp) != 0 && mock_swapon_calls == 0);

    char *av_on[] = {"swapon", "-p", "10", swp, NULL};
    CHECK(tu_cmd_swapon(4, av_on) == 0);
    CHECK(mock_swapon_calls == 1 && strcmp(mock_swapon_path, swp) == 0
          && mock_swapon_flags == (0x8000 | 10));

    char *av_show[] = {"swapon", "-s", NULL};
    CHECK(run_capture(tu_cmd_swapon, 2, av_show, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "/persist/swapfile") != NULL);

    char *av_off[] = {"swapoff", swp, NULL};
    CHECK(tu_cmd_swapoff(2, av_off) == 0);
    CHECK(mock_swapoff_calls == 1 && strcmp(mock_swapoff_path, swp) == 0);

    char *av_offa[] = {"swapoff", "-a", NULL};
    CHECK(tu_cmd_swapoff(2, av_offa) == 0);
    CHECK(mock_swapoff_calls == 2 && strcmp(mock_swapoff_path, "/persist/swapfile") == 0);

    tu_swapon_fn = orig_on;
    tu_swapoff_fn = orig_off;
    tu_proc_swaps_path = orig_ps;
    (void)unlink(swp);
    (void)unlink(tiny);
    (void)unlink(pswaps);
    return 0;
}

static char mock_host_buf[64] = "micros.local";
static int mock_unshare_flags;
static int mock_unshare_calls;
static char mock_cg_last_name[64];
static int mock_cg_last_kind;
static uint64_t mock_cg_last_val;
static pid_t mock_cg_last_pid;
static int mock_cg_calls;
static char mock_exec_cmd[64];

static int mock_gethostname(char *name, size_t namelen)
{
    (void)snprintf(name, namelen, "%s", mock_host_buf);
    return 0;
}

static int mock_sethostname(const char *name, size_t len)
{
    if (len >= sizeof(mock_host_buf)) {
        errno = EINVAL;
        return -1;
    }
    memcpy(mock_host_buf, name, len);
    mock_host_buf[len] = '\0';
    return 0;
}

static int mock_unshare(int flags)
{
    mock_unshare_flags = flags;
    ++mock_unshare_calls;
    return 0;
}

static int mock_cg_create(const char *name)
{
    (void)snprintf(mock_cg_last_name, sizeof(mock_cg_last_name), "%s", name);
    ++mock_cg_calls;
    return 0;
}

static int mock_cg_delete(const char *name)
{
    (void)snprintf(mock_cg_last_name, sizeof(mock_cg_last_name), "%s", name);
    ++mock_cg_calls;
    return 0;
}

static int mock_cg_set(const char *name, int kind, uint64_t val)
{
    (void)snprintf(mock_cg_last_name, sizeof(mock_cg_last_name), "%s", name);
    mock_cg_last_kind = kind;
    mock_cg_last_val = val;
    ++mock_cg_calls;
    return 0;
}

static int mock_cg_attach(const char *name, pid_t pid)
{
    (void)snprintf(mock_cg_last_name, sizeof(mock_cg_last_name), "%s", name);
    mock_cg_last_pid = pid;
    ++mock_cg_calls;
    return 0;
}

static int mock_cg_stat(struct cgroup_stat *entries, size_t max_entries)
{
    if (max_entries < 2U) {
        return 0;
    }
    memset(entries, 0, sizeof(*entries) * 2U);
    entries[0].in_use = 1U;
    entries[0].id = 0U;
    entries[0].pids_current = 3U;
    entries[0].cpu_weight = 100U;
    (void)snprintf(entries[0].name, sizeof(entries[0].name), "/");
    entries[1].in_use = 1U;
    entries[1].id = 1U;
    entries[1].pids_current = 1U;
    entries[1].pids_max = 4U;
    entries[1].memory_current_bytes = 32768U;
    entries[1].memory_max_bytes = 262144U;
    entries[1].oom_kills = 1U;
    entries[1].cpu_weight = 250U;
    entries[1].cpu_usage_ns = UINT64_C(12000000);
    (void)snprintf(entries[1].name, sizeof(entries[1].name), "web");
    return 2;
}

static int mock_container_execvp(const char *file, char *const argv[])
{
    (void)argv;
    (void)snprintf(mock_exec_cmd, sizeof(mock_exec_cmd), "%s", file);
    errno = ENOENT;
    return -1;
}

static uint64_t mock_aff_mask = 0x0fU;
static pid_t mock_aff_pid = -1;
static int mock_getaff(pid_t pid, uint64_t *mask_out)
{
    mock_aff_pid = pid;
    *mask_out = mock_aff_mask;
    return 0;
}
static int mock_setaff(pid_t pid, uint64_t mask)
{
    mock_aff_pid = pid;
    mock_aff_mask = mask;
    return 0;
}

static int mock_setns_count = 0;
static int mock_setns_ids[4];
static int mock_setns_types[4];
static int mock_setns(int ns_id, int nstype)
{
    if (mock_setns_count < 4) {
        mock_setns_ids[mock_setns_count] = ns_id;
        mock_setns_types[mock_setns_count] = nstype;
    }
    ++mock_setns_count;
    return 0;
}

static int test_container_tools(void)
{
    char out[1024];
    int (*orig_geth)(char *, size_t) = tu_gethostname_fn;
    int (*orig_seth)(const char *, size_t) = tu_sethostname_fn;
    int (*orig_unsh)(int) = tu_unshare_fn;
    int (*orig_setns)(int, int) = tu_setns_fn;
    const char *orig_proc_root = tu_nsenter_proc_root;
    int (*orig_cgc)(const char *) = tu_cgroup_create_fn;
    int (*orig_cgd)(const char *) = tu_cgroup_delete_fn;
    int (*orig_cgs)(const char *, int, uint64_t) = tu_cgroup_set_limit_fn;
    int (*orig_cga)(const char *, pid_t) = tu_cgroup_attach_fn;
    int (*orig_cgst)(struct cgroup_stat *, size_t) = tu_cgroup_stat_fn;
    int (*orig_getaff)(pid_t, uint64_t *) = tu_getaffinity_mask_fn;
    int (*orig_setaff)(pid_t, uint64_t) = tu_setaffinity_mask_fn;
    int (*orig_exec)(const char *, char *const[]) = tu_execvp_fn;

    tu_gethostname_fn = mock_gethostname;
    tu_sethostname_fn = mock_sethostname;
    tu_unshare_fn = mock_unshare;
    tu_setns_fn = mock_setns;
    tu_cgroup_create_fn = mock_cg_create;
    tu_cgroup_delete_fn = mock_cg_delete;
    tu_cgroup_set_limit_fn = mock_cg_set;
    tu_cgroup_attach_fn = mock_cg_attach;
    tu_cgroup_stat_fn = mock_cg_stat;
    tu_getaffinity_mask_fn = mock_getaff;
    tu_setaffinity_mask_fn = mock_setaff;
    tu_execvp_fn = mock_container_execvp;

    /* 1. hostname [-s] [name] */
    (void)snprintf(mock_host_buf, sizeof(mock_host_buf), "micros.local");
    char *av_h1[] = {"hostname", NULL};
    CHECK(run_capture(tu_cmd_hostname, 1, av_h1, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "micros.local\n") == 0);

    char *av_hs[] = {"hostname", "-s", NULL};
    CHECK(run_capture(tu_cmd_hostname, 2, av_hs, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "micros\n") == 0);

    char *av_hset[] = {"hostname", "box1", NULL};
    CHECK(tu_cmd_hostname(2, av_hset) == 0 && strcmp(mock_host_buf, "box1") == 0);

    /* 2. unshare -mun --hostname box2 --cgroup web /bin/true */
    mock_unshare_calls = 0;
    mock_cg_calls = 0;
    mock_exec_cmd[0] = '\0';
    char *av_u[] = {"unshare", "-mun", "--hostname", "box2", "--cgroup", "web", "/bin/true", NULL};
    CHECK(tu_cmd_unshare(7, av_u) == 127);
    CHECK(mock_unshare_calls == 1 && mock_unshare_flags == (CLONE_NEWNS | CLONE_NEWUTS | CLONE_NEWNET));
    CHECK(strcmp(mock_host_buf, "box2") == 0);
    CHECK(strcmp(mock_cg_last_name, "web") == 0 && mock_cg_last_pid == 0);
    CHECK(strcmp(mock_exec_cmd, "/bin/true") == 0);

    /* 2b. unshare --hostname without -u must be rejected */
    char *av_ubad[] = {"unshare", "-n", "--hostname", "bad", "/bin/true", NULL};
    CHECK(tu_cmd_unshare(5, av_ubad) == 1);

    /* 2c. unshare -p --cgroup web attaches child PID (> 0), NOT parent (0) -> pids.max=1 works! */
    mock_unshare_calls = 0;
    mock_cg_calls = 0;
    mock_cg_last_pid = -1;
    char *av_up[] = {"unshare", "-p", "--cgroup", "web", "/bin/true", NULL};
    CHECK(tu_cmd_unshare(5, av_up) == 127);
    CHECK(mock_unshare_calls == 1 && mock_unshare_flags == CLONE_NEWPID);
    CHECK(mock_cg_calls == 1 && strcmp(mock_cg_last_name, "web") == 0 && mock_cg_last_pid > 0);

    /* 2d. nsenter -t <pid> reading /proc/<pid>/ns and explicit -n=ID mode */
    {
        char proc_tmpl[] = "/tmp/micros_nsenter_XXXXXX";
        char *pdir = mkdtemp(proc_tmpl);
        char piddir[128], nsfile[160];

        CHECK(pdir != NULL);
        (void)snprintf(piddir, sizeof(piddir), "%s/42", pdir);
        (void)snprintf(nsfile, sizeof(nsfile), "%s/42/ns", pdir);
        CHECK(mkdir(piddir, 0755) == 0);
        FILE *fp = fopen(nsfile, "w");
        CHECK(fp != NULL);
        (void)fputs("uts:[2]\npid:[3]\nmnt:[4]\nnet:[1]\n", fp);
        (void)fclose(fp);

        tu_nsenter_proc_root = pdir;
        mock_setns_count = 0;
        mock_exec_cmd[0] = '\0';
        char *av_ne1[] = {"nsenter", "-t", "42", "-m", "-u", "-n", "/bin/true", NULL};
        CHECK(tu_cmd_nsenter(7, av_ne1) == 127);
        CHECK(mock_setns_count == 3);
        CHECK(mock_setns_types[0] == CLONE_NEWNS && mock_setns_ids[0] == 4);
        CHECK(mock_setns_types[1] == CLONE_NEWUTS && mock_setns_ids[1] == 2);
        CHECK(mock_setns_types[2] == CLONE_NEWNET && mock_setns_ids[2] == 1);
        CHECK(strcmp(mock_exec_cmd, "/bin/true") == 0);

        mock_setns_count = 0;
        mock_exec_cmd[0] = '\0';
        char *av_ne2[] = {"nsenter", "-n=2", "/bin/true", NULL};
        CHECK(tu_cmd_nsenter(3, av_ne2) == 127);
        CHECK(mock_setns_count == 1 && mock_setns_types[0] == CLONE_NEWNET && mock_setns_ids[0] == 2);

        char *av_ne_bad[] = {"nsenter", "-n", "/bin/true", NULL};
        CHECK(tu_cmd_nsenter(3, av_ne_bad) == 1);

        /* Review regression: malformed /proc/<pid>/ns missing a key returns 1 safely (NUL-terminated) */
        fp = fopen(nsfile, "w");
        CHECK(fp != NULL);
        (void)fputs("uts:[2]\npid:[3]\n", fp);
        (void)fclose(fp);
        char *av_ne_mal[] = {"nsenter", "-t", "42", "-n", "/bin/true", NULL};
        CHECK(tu_cmd_nsenter(5, av_ne_mal) == 1);

        tu_nsenter_proc_root = orig_proc_root;
        (void)unlink(nsfile);
        (void)rmdir(piddir);
        (void)rmdir(pdir);
    }

    /* 3. cgctl create / set / attach / list / stat / delete */
    mock_cg_calls = 0;
    char *av_cc[] = {"cgctl", "create", "web", NULL};
    CHECK(tu_cmd_cgctl(3, av_cc) == 0 && strcmp(mock_cg_last_name, "web") == 0);

    char *av_sm[] = {"cgctl", "set", "web", "memory.max", "256k", NULL};
    CHECK(tu_cmd_cgctl(5, av_sm) == 0 && mock_cg_last_kind == CGROUP_LIMIT_MEMORY_MAX
          && mock_cg_last_val == 262144U);

    char *av_sp[] = {"cgctl", "set", "web", "pids.max", "max", NULL};
    CHECK(tu_cmd_cgctl(5, av_sp) == 0 && mock_cg_last_kind == CGROUP_LIMIT_PIDS_MAX
          && mock_cg_last_val == 0U);

    char *av_sw[] = {"cgctl", "set", "web", "cpu.weight", "250", NULL};
    CHECK(tu_cmd_cgctl(5, av_sw) == 0 && mock_cg_last_kind == CGROUP_LIMIT_CPU_WEIGHT
          && mock_cg_last_val == 250U);

    char *av_at[] = {"cgctl", "attach", "web", "42", NULL};
    CHECK(tu_cmd_cgctl(4, av_at) == 0 && mock_cg_last_pid == 42);

    char *av_at_bad[] = {"cgctl", "attach", "web", "max", NULL};
    CHECK(tu_cmd_cgctl(4, av_at_bad) != 0);
    char *av_at_zero[] = {"cgctl", "attach", "web", "0", NULL};
    CHECK(tu_cmd_cgctl(4, av_at_zero) != 0);

    char *av_ls[] = {"cgctl", "list", NULL};
    CHECK(run_capture(tu_cmd_cgctl, 2, av_ls, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "web") != NULL && strstr(out, "256") != NULL && strstr(out, "250") != NULL);

    char *av_bad[] = {"cgctl", "stat", "missing", NULL};
    CHECK(tu_cmd_cgctl(3, av_bad) != 0);

    char *av_del[] = {"cgctl", "delete", "web", NULL};
    CHECK(tu_cmd_cgctl(3, av_del) == 0);

    /* 4. taskset [-c] [-p] mask/list pid/cmd */
    mock_aff_mask = 0x0fU;
    mock_aff_pid = -1;
    char *av_ts1[] = {"taskset", "-p", "42", NULL};
    CHECK(run_capture(tu_cmd_taskset, 3, av_ts1, NULL, out, sizeof(out)) == 0);
    CHECK(mock_aff_pid == 42 && strstr(out, "pid 42's current affinity mask: f") != NULL);

    char *av_ts2[] = {"taskset", "-pc", "42", NULL};
    CHECK(run_capture(tu_cmd_taskset, 3, av_ts2, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "pid 42's current affinity list: 0-3") != NULL);

    char *av_ts3[] = {"taskset", "-pc", "0-3:2", "42", NULL};
    CHECK(run_capture(tu_cmd_taskset, 4, av_ts3, NULL, out, sizeof(out)) == 0);
    CHECK(mock_aff_pid == 42 && mock_aff_mask == 0x05U);
    CHECK(strstr(out, "pid 42's new affinity list: 0,2") != NULL);

    mock_exec_cmd[0] = '\0';
    char *av_ts4[] = {"taskset", "0xa", "/bin/true", NULL};
    CHECK(tu_cmd_taskset(3, av_ts4) == 127);
    CHECK(mock_aff_pid == 0 && mock_aff_mask == 0x0aU && strcmp(mock_exec_cmd, "/bin/true") == 0);

    char *av_ts_b1[] = {"taskset", "0", "/bin/true", NULL};
    CHECK(tu_cmd_taskset(3, av_ts_b1) != 0);
    char *av_ts_b2[] = {"taskset", "-c", "3-1", "/bin/true", NULL};
    CHECK(tu_cmd_taskset(4, av_ts_b2) != 0);
    char *av_ts_b3[] = {"taskset", "-p", "0", NULL};
    CHECK(tu_cmd_taskset(3, av_ts_b3) != 0);

    tu_gethostname_fn = orig_geth;
    tu_sethostname_fn = orig_seth;
    tu_unshare_fn = orig_unsh;
    tu_setns_fn = orig_setns;
    tu_nsenter_proc_root = orig_proc_root;
    tu_cgroup_create_fn = orig_cgc;
    tu_cgroup_delete_fn = orig_cgd;
    tu_cgroup_set_limit_fn = orig_cgs;
    tu_cgroup_attach_fn = orig_cga;
    tu_cgroup_stat_fn = orig_cgst;
    tu_getaffinity_mask_fn = orig_getaff;
    tu_setaffinity_mask_fn = orig_setaff;
    tu_execvp_fn = orig_exec;
    return 0;
}

static struct micros_blkdev_status mock_loops[4];
static bool mock_loop_used[4];
static struct micros_blkdev_status mock_crypts[4];
static bool mock_crypt_used[4];

static int mock_loop_find(void)
{
    for (int i = 0; i < 4; ++i) {
        if (!mock_loop_used[i]) return i;
    }
    errno = ENOSPC;
    return -1;
}

static int mock_loop_attach(int idx, const char *path, unsigned int fl, int *assigned)
{
    if (idx < 0) idx = mock_loop_find();
    if (idx < 0 || idx >= 4) { errno = EINVAL; return -1; }
    if (mock_loop_used[idx]) { errno = EBUSY; return -1; }
    mock_loop_used[idx] = true;
    memset(&mock_loops[idx], 0, sizeof(mock_loops[idx]));
    mock_loops[idx].flags = MICROS_BLKDEV_ACTIVE | fl;
    mock_loops[idx].size_bytes = 262144U;
    snprintf(mock_loops[idx].backing_path, sizeof(mock_loops[idx].backing_path), "%s", path);
    if (assigned != NULL) *assigned = idx;
    return 0;
}

static int mock_loop_detach(int idx)
{
    if (idx < 0 || idx >= 4 || !mock_loop_used[idx]) { errno = ENXIO; return -1; }
    mock_loop_used[idx] = false;
    memset(&mock_loops[idx], 0, sizeof(mock_loops[idx]));
    return 0;
}

static int mock_loop_status(int idx, struct micros_blkdev_status *st)
{
    if (idx < 0 || idx >= 4 || !mock_loop_used[idx]) { errno = ENXIO; return -1; }
    *st = mock_loops[idx];
    return 0;
}

static int mock_crypt_open(const char *path, const char *name, const void *pw, size_t pwlen, unsigned int fl)
{
    (void)pw; (void)pwlen;
    for (int i = 0; i < 4; ++i) {
        if (!mock_crypt_used[i]) {
            mock_crypt_used[i] = true;
            memset(&mock_crypts[i], 0, sizeof(mock_crypts[i]));
            mock_crypts[i].flags = MICROS_BLKDEV_ACTIVE | fl;
            mock_crypts[i].sector_size = 4096U;
            mock_crypts[i].data_blocks = 64U;
            mock_crypts[i].size_bytes = 64U * 4096U;
            snprintf(mock_crypts[i].name, sizeof(mock_crypts[i].name), "%s", name);
            snprintf(mock_crypts[i].backing_path, sizeof(mock_crypts[i].backing_path), "%s", path);
            return 0;
        }
    }
    errno = ENOSPC;
    return -1;
}

static int mock_crypt_close(const char *name)
{
    for (int i = 0; i < 4; ++i) {
        if (mock_crypt_used[i] && strcmp(mock_crypts[i].name, name) == 0) {
            mock_crypt_used[i] = false;
            memset(&mock_crypts[i], 0, sizeof(mock_crypts[i]));
            return 0;
        }
    }
    errno = ENOENT;
    return -1;
}

static int mock_crypt_status(const char *name, struct micros_blkdev_status *st)
{
    for (int i = 0; i < 4; ++i) {
        if (mock_crypt_used[i] && strcmp(mock_crypts[i].name, name) == 0) {
            *st = mock_crypts[i];
            return 0;
        }
    }
    errno = ENOENT;
    return -1;
}

static int test_blk_tools(const char *dir)
{
    int (*orig_la)(int, const char *, unsigned int, int *) = tu_loop_attach_fn;
    int (*orig_ld)(int) = tu_loop_detach_fn;
    int (*orig_lf)(void) = tu_loop_find_free_fn;
    int (*orig_ls)(int, struct micros_blkdev_status *) = tu_loop_status_fn;
    int (*orig_co)(const char *, const char *, const void *, size_t, unsigned int) = tu_crypt_open_fn;
    int (*orig_cc)(const char *) = tu_crypt_close_fn;
    int (*orig_cs)(const char *, struct micros_blkdev_status *) = tu_crypt_status_fn;
    char out[2048];
    char img[320];
    char kf1[320];
    char kf2[320];

    memset(mock_loop_used, 0, sizeof(mock_loop_used));
    memset(mock_crypt_used, 0, sizeof(mock_crypt_used));
    tu_loop_attach_fn = mock_loop_attach;
    tu_loop_detach_fn = mock_loop_detach;
    tu_loop_find_free_fn = mock_loop_find;
    tu_loop_status_fn = mock_loop_status;
    tu_crypt_open_fn = mock_crypt_open;
    tu_crypt_close_fn = mock_crypt_close;
    tu_crypt_status_fn = mock_crypt_status;

    /* 1. losetup -f, -f --show, -a, -d, invalid device */
    {
        char *av_f[] = {"losetup", "-f", NULL};
        CHECK(run_capture(tu_cmd_losetup, 2, av_f, NULL, out, sizeof(out)) == 0);
        CHECK(strcmp(out, "/dev/loop0\n") == 0);

        char *av_att[] = {"losetup", "-f", "--show", "/persist/d.img", NULL};
        CHECK(run_capture(tu_cmd_losetup, 4, av_att, NULL, out, sizeof(out)) == 0);
        CHECK(strcmp(out, "/dev/loop0\n") == 0);

        char *av_a[] = {"losetup", "-a", NULL};
        CHECK(run_capture(tu_cmd_losetup, 2, av_a, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "/dev/loop0: [rw] 262144 /persist/d.img") != NULL);

        char *av_d[] = {"losetup", "-d", "/dev/loop0", NULL};
        CHECK(run_capture(tu_cmd_losetup, 3, av_d, NULL, out, sizeof(out)) == 0);

        char *av_bad[] = {"losetup", "-d", "/dev/null", NULL};
        CHECK(run_capture(tu_cmd_losetup, 3, av_bad, NULL, out, sizeof(out)) != 0);
    }

    /* 2. cryptsetup luksFormat, luksDump, luksAddKey, luksKillSlot, luksOpen, status, luksClose */
    snprintf(img, sizeof(img), "%s/crypt.img", dir);
    snprintf(kf1, sizeof(kf1), "%s/key1.txt", dir);
    snprintf(kf2, sizeof(kf2), "%s/key2.txt", dir);
    {
        int fd = open(img, O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(fd >= 0 && ftruncate(fd, 16 * 4096) == 0);
        close(fd);
        CHECK(write_bytes(kf1, (const uint8_t *)"alpha-pass", 10U));
        CHECK(write_bytes(kf2, (const uint8_t *)"beta-pass!", 10U));

        char *av_fmt[] = {"cryptsetup", "luksFormat", "-i", "16", "-d", kf1, img, NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 7, av_fmt, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "Formatted MCRYPT1 volume") != NULL);

        char *av_dmp[] = {"cryptsetup", "luksDump", img, NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 3, av_dmp, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "Cipher:         chacha20-poly1305") != NULL);
        CHECK(strstr(out, "Key Slot 0:     ENABLED") != NULL);
        CHECK(strstr(out, "Key Slot 1:     DISABLED") != NULL);

        char *av_add[] = {"cryptsetup", "luksAddKey", "-i", "16", "-d", kf1, "--new-key-file", kf2, img, NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 9, av_add, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "Key slot 1 enabled.") != NULL);

        char *av_kill[] = {"cryptsetup", "luksKillSlot", "-d", kf2, img, "0", NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 6, av_kill, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "Key slot 0 disabled.") != NULL);

        /* Killing last active slot must fail! */
        char *av_kill2[] = {"cryptsetup", "luksKillSlot", "-d", kf2, img, "1", NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 6, av_kill2, NULL, out, sizeof(out)) != 0);

        char *av_opn[] = {"cryptsetup", "luksOpen", "-d", kf2, img, "vault", NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 6, av_opn, NULL, out, sizeof(out)) == 0);

        char *av_st[] = {"cryptsetup", "status", "vault", NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 3, av_st, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "/dev/mapper/vault is active.") != NULL);

        char *av_cls[] = {"cryptsetup", "luksClose", "vault", NULL};
        CHECK(run_capture(tu_cmd_cryptsetup, 3, av_cls, NULL, out, sizeof(out)) == 0);
    }
    (void)unlink(img);
    (void)unlink(kf1);
    (void)unlink(kf2);

    tu_loop_attach_fn = orig_la;
    tu_loop_detach_fn = orig_ld;
    tu_loop_find_free_fn = orig_lf;
    tu_loop_status_fn = orig_ls;
    tu_crypt_open_fn = orig_co;
    tu_crypt_close_fn = orig_cc;
    tu_crypt_status_fn = orig_cs;
    return 0;
}

static int test_mkfs_vfat_and_ext2(const char *dir)
{
    char fat_img[256];
    char e2_img[256];
    char tiny_img[256];

    snprintf(fat_img, sizeof(fat_img), "%s/vfat.img", dir);
    snprintf(e2_img, sizeof(e2_img), "%s/ext2.img", dir);
    snprintf(tiny_img, sizeof(tiny_img), "%s/tiny.img", dir);

    /* Create 512 KiB sparse files for vfat/ext2 and 4 KiB tiny file */
    int fd = open(fat_img, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && ftruncate(fd, 512 * 1024) == 0 && close(fd) == 0);
    fd = open(e2_img, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && ftruncate(fd, 512 * 1024) == 0 && close(fd) == 0);
    fd = open(tiny_img, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && ftruncate(fd, 4096) == 0 && close(fd) == 0);

    char *av_fat[] = {"mkfs.vfat", "-F", "32", "-n", "TESTFAT", "-s", "1", "-q", fat_img, NULL};
    char *av_fat_bad[] = {"mkfs.vfat", "-F", "16", fat_img, NULL};
    char *av_fat_bad_spc[] = {"mkfs.vfat", "-s", "4abc", fat_img, NULL};
    char *av_fat_tiny[] = {"mkfs.vfat", "-q", tiny_img, NULL};
    CHECK(tu_cmd_mkfs_vfat(9, av_fat) == 0);
    CHECK(tu_cmd_mkfs_vfat(4, av_fat_bad) != 0);
    CHECK(tu_cmd_mkfs_vfat(4, av_fat_bad_spc) != 0);
    CHECK(tu_cmd_mkfs_vfat(3, av_fat_tiny) != 0);

    char *av_e2[] = {"mkfs.ext2", "-b", "1024", "-L", "TESTE2", "-F", "-q", e2_img, NULL};
    char *av_e2_bad[] = {"mkfs.ext2", "-b", "512", e2_img, NULL};
    char *av_e2_bad_bs[] = {"mkfs.ext2", "-b", "1024xyz", e2_img, NULL};
    char *av_e2_tiny[] = {"mkfs.ext2", "-q", tiny_img, NULL};
    CHECK(tu_cmd_mkfs_ext2(8, av_e2) == 0);
    CHECK(tu_cmd_mkfs_ext2(4, av_e2_bad) != 0);
    CHECK(tu_cmd_mkfs_ext2(4, av_e2_bad_bs) != 0);
    CHECK(tu_cmd_mkfs_ext2(3, av_e2_tiny) != 0);

    if (access("/usr/sbin/e2fsck", X_OK) == 0) {
        char cmd[320];
        snprintf(cmd, sizeof(cmd), "/usr/sbin/e2fsck -fn %s >/dev/null 2>&1", e2_img);
        CHECK(system(cmd) == 0);
    }
    (void)unlink(fat_img);
    (void)unlink(e2_img);
    (void)unlink(tiny_img);
    return 0;
}

int main(void)
{
    atexit(cleanup_test_daemon);
    char tmpl[] = "/tmp/micros_tu_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_ar_and_nm(dir) != 0) rc = 1;
    else if (test_strings_and_strip(dir) != 0) rc = 1;
    else if (test_review_regressions(dir) != 0) rc = 1;
    else if (test_gzip_deflate_and_cli(dir) != 0) rc = 1;
    else if (test_sha256_and_base64(dir) != 0) rc = 1;
    else if (test_tar_ustar_pax_gzip_and_security(dir) != 0) rc = 1;
    else if (test_free_and_power_cmds() != 0) rc = 1;
    else if (test_top_batch(dir) != 0) rc = 1;
    else if (test_syslogd_and_cron(dir) != 0) rc = 1;
    else if (test_chroot_cli(dir) != 0) rc = 1;
    else if (test_mkfs_and_fsck_mfs(dir) != 0) rc = 1;
    else if (test_shutdown_cli(dir) != 0) rc = 1;
    else if (test_swap_tools(dir) != 0) rc = 1;
    else if (test_container_tools() != 0) rc = 1;
    else if (test_blk_tools(dir) != 0) rc = 1;
    else if (test_mkfs_vfat_and_ext2(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_tool_utils_test: PASS\n");
    return 0;
}
