#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

uint16_t tu_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t tu_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

uint64_t tu_r64(const uint8_t *p)
{
    return (uint64_t)tu_r32(p) | ((uint64_t)tu_r32(p + 4U) << 32);
}

void tu_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

void tu_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

void tu_w64(uint8_t *p, uint64_t v)
{
    tu_w32(p, (uint32_t)v);
    tu_w32(p + 4U, (uint32_t)(v >> 32));
}

void tu_w32_be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xffU);
    p[1] = (uint8_t)((v >> 16) & 0xffU);
    p[2] = (uint8_t)((v >> 8) & 0xffU);
    p[3] = (uint8_t)(v & 0xffU);
}

bool tu_buf_reserve(struct tu_buf *b, size_t extra)
{
    if (extra > SIZE_MAX - b->len) {
        return false;
    }
    size_t need = b->len + extra;

    if (need <= b->cap) {
        return true;
    }
    size_t ncap = b->cap == 0U ? 256U : b->cap;

    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    uint8_t *nd = (uint8_t *)realloc(b->data, ncap);

    if (nd == NULL) {
        return false;
    }
    b->data = nd;
    b->cap = ncap;
    return true;
}

bool tu_buf_append(struct tu_buf *b, const void *src, size_t n)
{
    if (n == 0U) {
        return true;
    }
    if (!tu_buf_reserve(b, n)) {
        return false;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return true;
}

bool tu_buf_putc(struct tu_buf *b, uint8_t ch)
{
    return tu_buf_append(b, &ch, 1U);
}

void tu_buf_free(struct tu_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0U;
    b->cap = 0U;
}

uint8_t *tu_read_fd(int fd, size_t *size_out)
{
    struct tu_buf buf = {0};
    uint8_t tmp[256];

    for (;;) {
        ssize_t n = read(fd, tmp, sizeof(tmp));

        if (n < 0) {
            if (errno == EINTR) continue;
            tu_buf_free(&buf);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        if (!tu_buf_append(&buf, tmp, (size_t)n)) {
            tu_buf_free(&buf);
            return NULL;
        }
    }
    if (buf.data == NULL) {
        buf.data = (uint8_t *)malloc(1U);
        if (buf.data == NULL) {
            return NULL;
        }
        buf.data[0] = 0U;
    }
    *size_out = buf.len;
    return buf.data;
}

uint8_t *tu_read_file(const char *path, size_t *size_out)
{
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        return NULL;
    }
    uint8_t *data = tu_read_fd(fd, size_out);
    int saved = data == NULL ? errno : 0;

    (void)close(fd);
    if (data == NULL) {
        errno = saved;
    }
    return data;
}

bool tu_write_fd(int fd, const uint8_t *data, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) {
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

bool tu_write_file_atomic(const char *path, const uint8_t *data, size_t len, uint32_t mode)
{
    const char *sl = strrchr(path, '/');
    size_t dlen = sl != NULL ? (size_t)(sl - path + 1) : 0U;
    char *tmp = (char *)malloc(dlen + 32U);

    if (tmp == NULL) {
        return false;
    }
    if (dlen > 0U) {
        memcpy(tmp, path, dlen);
    }
    (void)snprintf(tmp + dlen, 32U, ".tu.%lu", (unsigned long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, (mode_t)(mode & 0777U));

    if (fd < 0) {
        int saved = errno;
        free(tmp);
        errno = saved;
        return false;
    }
    bool ok = tu_write_fd(fd, data, len);
    int saved_err = ok ? 0 : errno;

    if (close(fd) != 0 && ok) {
        ok = false;
        saved_err = errno;
    }
    if (ok) {
        if (rename(tmp, path) != 0) {
            ok = false;
            saved_err = errno;
        }
    }
    if (!ok) {
        (void)unlink(tmp);
        errno = saved_err;
    }
    free(tmp);
    return ok;
}

void tu_syms_free(struct tu_sym *syms, size_t count)
{
    if (syms == NULL) {
        return;
    }
    for (size_t i = 0U; i < count; ++i) {
        free(syms[i].name);
    }
    free(syms);
}

static bool push_sym(
    struct tu_sym **arr,
    size_t *cnt,
    size_t *cap,
    const char *name,
    uint64_t value,
    uint64_t size,
    char type_ch,
    bool is_global,
    bool is_undef
)
{
    if (*cnt >= *cap) {
        size_t ncap = *cap == 0U ? 32U : (*cap * 2U);
        struct tu_sym *na = (struct tu_sym *)realloc(*arr, ncap * sizeof(*na));

        if (na == NULL) {
            return false;
        }
        *arr = na;
        *cap = ncap;
    }
    char *dup = strdup(name);

    if (dup == NULL) {
        return false;
    }
    (*arr)[(*cnt)++] = (struct tu_sym){
        .name = dup,
        .value = value,
        .size = size,
        .type_ch = type_ch,
        .is_global = is_global,
        .is_undef = is_undef,
    };
    return true;
}

static bool collect_c17o_syms(
    const uint8_t *data,
    size_t len,
    struct tu_sym **out_syms,
    size_t *out_count
)
{
    if (len < 40U || tu_r32(data) != TU_C17O_MAGIC || tu_r32(data + 4U) != TU_C17O_VERSION) {
        return false;
    }
    uint32_t text_sz = tu_r32(data + 8U);
    uint32_t ro_sz = tu_r32(data + 12U);
    uint32_t data_sz = tu_r32(data + 16U);
    uint32_t sym_cnt = tu_r32(data + 24U);
    uint32_t rel_cnt = tu_r32(data + 28U);
    uint32_t str_sz = tu_r32(data + 32U);
    uint64_t off = 40U;

    if (text_sz > len - off || ro_sz > len - off - text_sz || data_sz > len - off - text_sz - ro_sz) {
        return false;
    }
    uint64_t off_sym = off + text_sz + ro_sz + data_sz;

    if ((uint64_t)sym_cnt > (len - off_sym) / 16U) {
        return false;
    }
    uint64_t off_rel = off_sym + (uint64_t)sym_cnt * 16U;

    if ((uint64_t)rel_cnt > (len - off_rel) / 24U) {
        return false;
    }
    uint64_t off_str = off_rel + (uint64_t)rel_cnt * 24U;

    if (str_sz == 0U || str_sz > len - off_str || data[off_str + str_sz - 1U] != 0U) {
        return false;
    }
    struct tu_sym *syms = NULL;
    size_t cnt = 0U;
    size_t cap = 0U;

    for (uint32_t i = 0U; i < sym_cnt; ++i) {
        const uint8_t *s = data + off_sym + (uint64_t)i * 16U;
        uint32_t noff = tu_r32(s);
        uint8_t sec = s[4];
        uint8_t bind = s[5];
        uint64_t val = tu_r64(s + 8U);

        if (noff >= str_sz) {
            tu_syms_free(syms, cnt);
            return false;
        }
        const char *nm = (const char *)(data + off_str + noff);
        bool glob = (bind != 0U);
        bool undef = (sec == 0xffU);
        char ch = '?';

        if (undef) ch = 'U';
        else if (sec == 0U) ch = glob ? 'T' : 't';
        else if (sec == 1U) ch = glob ? 'R' : 'r';
        else if (sec == 2U) ch = glob ? 'D' : 'd';
        else if (sec == 3U) ch = glob ? 'B' : 'b';
        if (!push_sym(&syms, &cnt, &cap, nm, val, 0U, ch, glob, undef)) {
            tu_syms_free(syms, cnt);
            return false;
        }
    }
    *out_syms = syms;
    *out_count = cnt;
    return true;
}

static bool elf_va_to_off(const uint8_t *data, size_t len, uint64_t va, uint64_t need, uint64_t *off_out)
{
    uint64_t phoff = tu_r64(data + 32U);
    uint16_t phent = tu_r16(data + 54U);
    uint16_t phnum = tu_r16(data + 56U);

    if (phent < 56U || phoff > len || (uint64_t)phnum * phent > len - phoff) {
        return false;
    }
    for (uint16_t i = 0U; i < phnum; ++i) {
        const uint8_t *ph = data + phoff + (uint64_t)i * phent;

        if (tu_r32(ph) != 1U) continue; /* PT_LOAD */
        uint64_t p_off = tu_r64(ph + 8U);
        uint64_t p_va = tu_r64(ph + 16U);
        uint64_t p_filesz = tu_r64(ph + 32U);

        if (p_off <= len && p_filesz <= len - p_off
            && va >= p_va && va - p_va <= p_filesz && need <= p_filesz - (va - p_va)) {
            *off_out = p_off + (va - p_va);
            return true;
        }
    }
    return false;
}

static char elf_sym_letter(
    const uint8_t *data,
    size_t len,
    uint64_t shoff,
    uint16_t shent,
    uint16_t shnum,
    uint16_t shndx,
    uint8_t info
)
{
    uint8_t bind = (uint8_t)(info >> 4);
    uint8_t type = (uint8_t)(info & 0xfU);
    bool glob = (bind != 0U);

    if (shndx == 0U) return 'U';
    if (shndx == 0xfff1U) return glob ? 'A' : 'a';
    if (shndx == 0xfff2U) return 'C';
    if (bind == 2U) return (type == 2U) ? 'W' : 'V';
    if (shoff != 0U && shndx < shnum && shent >= 64U
        && shoff <= len && (uint64_t)shnum * shent <= len - shoff) {
        const uint8_t *sh = data + shoff + (uint64_t)shndx * shent;
        uint32_t stype = tu_r32(sh + 4U);
        uint64_t sflags = tu_r64(sh + 8U);

        if (stype == 8U) return glob ? 'B' : 'b'; /* SHT_NOBITS */
        if ((sflags & 4U) != 0U) return glob ? 'T' : 't'; /* SHF_EXECINSTR */
        if ((sflags & 1U) != 0U) return glob ? 'D' : 'd'; /* SHF_WRITE */
        if ((sflags & 2U) != 0U) return glob ? 'R' : 'r'; /* SHF_ALLOC */
    }
    if (type == 2U) return glob ? 'T' : 't';
    if (type == 1U) return glob ? 'D' : 'd';
    return glob ? 'T' : 't';
}

static bool collect_elf64_syms(
    const uint8_t *data,
    size_t len,
    struct tu_sym **out_syms,
    size_t *out_count
)
{
    if (len < 64U || data[0] != 0x7fU || data[1] != 'E' || data[2] != 'L' || data[3] != 'F'
        || data[4] != 2U || data[5] != 1U) {
        return false;
    }
    uint64_t shoff = tu_r64(data + 40U);
    uint16_t shent = tu_r16(data + 58U);
    uint16_t shnum = tu_r16(data + 60U);
    uint64_t sym_off = 0U;
    uint64_t sym_cnt = 0U;
    uint64_t str_off = 0U;
    uint64_t str_sz = 0U;
    bool found = false;

    /* 1. Try SHT_SYMTAB (2) then SHT_DYNSYM (11) from section headers. */
    if (shoff != 0U && shent >= 64U && shnum > 0U && shoff <= len
        && (uint64_t)shnum * shent <= len - shoff) {
        for (int pass = 0; pass < 2 && !found; ++pass) {
            uint32_t want = (pass == 0) ? 2U : 11U;

            for (uint16_t i = 0U; i < shnum; ++i) {
                const uint8_t *sh = data + shoff + (uint64_t)i * shent;

                if (tu_r32(sh + 4U) != want) continue;
                uint64_t so = tu_r64(sh + 24U);
                uint64_t ss = tu_r64(sh + 32U);
                uint32_t lk = tu_r32(sh + 40U);
                uint64_t es = tu_r64(sh + 56U);

                if (es == 0U) es = 24U;
                if (es != 24U || lk >= shnum || so > len || ss > len - so) continue;
                const uint8_t *strsh = data + shoff + (uint64_t)lk * shent;
                uint64_t to = tu_r64(strsh + 24U);
                uint64_t ts = tu_r64(strsh + 32U);

                if (to > len || ts > len - to || ts == 0U) continue;
                sym_off = so;
                sym_cnt = ss / 24U;
                str_off = to;
                str_sz = ts;
                found = true;
                break;
            }
        }
    }

    /* 2. Fallback: PT_DYNAMIC (for stripped ET_DYN shared libraries like c17 -shared). */
    if (!found) {
        uint64_t phoff = tu_r64(data + 32U);
        uint16_t phent = tu_r16(data + 54U);
        uint16_t phnum = tu_r16(data + 56U);

        if (phent >= 56U && phoff <= len && (uint64_t)phnum * phent <= len - phoff) {
            for (uint16_t i = 0U; i < phnum; ++i) {
                const uint8_t *ph = data + phoff + (uint64_t)i * phent;

                if (tu_r32(ph) != 2U) continue; /* PT_DYNAMIC */
                uint64_t doff = tu_r64(ph + 8U);
                uint64_t dsz = tu_r64(ph + 32U);

                if (doff > len || dsz > len - doff) break;
                uint64_t va_sym = 0U, va_str = 0U, va_hash = 0U, sz_str = 0U;
                bool has_sym = false, has_str = false, has_hash = false;

                for (uint64_t k = 0U; k + 16U <= dsz; k += 16U) {
                    uint64_t tag = tu_r64(data + doff + k);
                    uint64_t val = tu_r64(data + doff + k + 8U);

                    if (tag == 0U) break;
                    if (tag == 6U) { va_sym = val; has_sym = true; }
                    else if (tag == 5U) { va_str = val; has_str = true; }
                    else if (tag == 10U) { sz_str = val; }
                    else if (tag == 4U) { va_hash = val; has_hash = true; }
                }
                uint64_t hoff = 0U;

                if (has_sym && has_str && has_hash && sz_str > 0U
                    && elf_va_to_off(data, len, va_hash, 8U, &hoff)) {
                    uint32_t nchain = tu_r32(data + hoff + 4U);

                    if (nchain > 0U && nchain <= 65536U
                        && elf_va_to_off(data, len, va_sym, (uint64_t)nchain * 24U, &sym_off)
                        && elf_va_to_off(data, len, va_str, sz_str, &str_off)) {
                        sym_cnt = nchain;
                        str_sz = sz_str;
                        found = true;
                    }
                }
                break;
            }
        }
    }

    struct tu_sym *syms = NULL;
    size_t cnt = 0U;
    size_t cap = 0U;

    if (found) {
        for (uint64_t i = 1U; i < sym_cnt; ++i) {
            const uint8_t *s = data + sym_off + i * 24U;
            uint32_t st_name = tu_r32(s);
            uint8_t st_info = s[4];
            uint16_t st_shndx = tu_r16(s + 6U);
            uint64_t st_val = tu_r64(s + 8U);
            uint64_t st_sz = tu_r64(s + 16U);
            uint8_t type = (uint8_t)(st_info & 0xfU);

            if (st_name == 0U || st_name >= str_sz || type == 3U || type == 4U) {
                continue;
            }
            const char *nm = (const char *)(data + str_off + st_name);

            if (memchr(nm, '\0', (size_t)(str_sz - st_name)) == NULL || nm[0] == '\0') {
                continue;
            }
            char ch = elf_sym_letter(data, len, shoff, shent, shnum, st_shndx, st_info);
            bool glob = ((st_info >> 4) != 0U);
            bool undef = (st_shndx == 0U);

            if (!push_sym(&syms, &cnt, &cap, nm, st_val, st_sz, ch, glob, undef)) {
                tu_syms_free(syms, cnt);
                return false;
            }
        }
    }
    *out_syms = syms;
    *out_count = cnt;
    return true;
}

bool tu_collect_obj_symbols(
    const uint8_t *data,
    size_t len,
    struct tu_sym **out_syms,
    size_t *out_count,
    bool *out_recognized
)
{
    *out_syms = NULL;
    *out_count = 0U;
    *out_recognized = false;
    if (len >= 40U && tu_r32(data) == TU_C17O_MAGIC && tu_r32(data + 4U) == TU_C17O_VERSION) {
        *out_recognized = true;
        return collect_c17o_syms(data, len, out_syms, out_count);
    }
    if (len >= 64U && data[0] == 0x7fU && data[1] == 'E' && data[2] == 'L' && data[3] == 'F'
        && data[4] == 2U && data[5] == 1U) {
        *out_recognized = true;
        return collect_elf64_syms(data, len, out_syms, out_count);
    }
    return false;
}

#ifndef MICROS_HOST_TEST
static const char *tu_basename(const char *path)
{
    const char *sl = strrchr(path, '/');

    return sl != NULL ? (sl + 1) : path;
}

int main(int argc, char **argv)
{
    const char *prog = (argc > 0 && argv[0] != NULL) ? tu_basename(argv[0]) : "tutils";

    if (strcmp(prog, "tutils") == 0) {
        if (argc < 2) {
            (void)fprintf(
                stderr,
                "usage: tutils <ar|nm|strings|strip|gzip|gunzip|zcat|tar|sha256sum|base64|free|reboot|poweroff|halt|top|syslogd|crond|crontab|chroot|mkfs.mfs|fsck.mfs|mkfs.vfat|mkfs.ext2|shutdown|mkswap|swapon|swapoff|hostname|unshare|cgctl|taskset|losetup|cryptsetup> [args...]\n"
            );
            return 1;
        }
        prog = argv[1];
        --argc;
        ++argv;
    }
    if (strcmp(prog, "ar") == 0) return tu_cmd_ar(argc, argv);
    if (strcmp(prog, "nm") == 0) return tu_cmd_nm(argc, argv);
    if (strcmp(prog, "strings") == 0) return tu_cmd_strings(argc, argv);
    if (strcmp(prog, "strip") == 0) return tu_cmd_strip(argc, argv);
    if (strcmp(prog, "gzip") == 0) return tu_cmd_gzip(argc, argv);
    if (strcmp(prog, "gunzip") == 0) return tu_cmd_gunzip(argc, argv);
    if (strcmp(prog, "zcat") == 0) return tu_cmd_zcat(argc, argv);
    if (strcmp(prog, "tar") == 0) return tu_cmd_tar(argc, argv);
    if (strcmp(prog, "sha256sum") == 0) return tu_cmd_sha256sum(argc, argv);
    if (strcmp(prog, "base64") == 0) return tu_cmd_base64(argc, argv);
    if (strcmp(prog, "free") == 0) return tu_cmd_free(argc, argv);
    if (strcmp(prog, "reboot") == 0) return tu_cmd_reboot(argc, argv);
    if (strcmp(prog, "poweroff") == 0) return tu_cmd_poweroff(argc, argv);
    if (strcmp(prog, "halt") == 0) return tu_cmd_halt(argc, argv);
    if (strcmp(prog, "top") == 0) return tu_cmd_top(argc, argv);
    if (strcmp(prog, "syslogd") == 0) return tu_cmd_syslogd(argc, argv);
    if (strcmp(prog, "crond") == 0) return tu_cmd_crond(argc, argv);
    if (strcmp(prog, "crontab") == 0) return tu_cmd_crontab(argc, argv);
    if (strcmp(prog, "chroot") == 0) return tu_cmd_chroot(argc, argv);
    if (strcmp(prog, "mkfs.mfs") == 0) return tu_cmd_mkfs_mfs(argc, argv);
    if (strcmp(prog, "fsck.mfs") == 0) return tu_cmd_fsck_mfs(argc, argv);
    if (strcmp(prog, "mkfs.vfat") == 0) return tu_cmd_mkfs_vfat(argc, argv);
    if (strcmp(prog, "mkfs.ext2") == 0) return tu_cmd_mkfs_ext2(argc, argv);
    if (strcmp(prog, "shutdown") == 0) return tu_cmd_shutdown(argc, argv);
    if (strcmp(prog, "mkswap") == 0) return tu_cmd_mkswap(argc, argv);
    if (strcmp(prog, "swapon") == 0) return tu_cmd_swapon(argc, argv);
    if (strcmp(prog, "swapoff") == 0) return tu_cmd_swapoff(argc, argv);
    if (strcmp(prog, "hostname") == 0) return tu_cmd_hostname(argc, argv);
    if (strcmp(prog, "unshare") == 0) return tu_cmd_unshare(argc, argv);
    if (strcmp(prog, "nsenter") == 0) return tu_cmd_nsenter(argc, argv);
    if (strcmp(prog, "cgctl") == 0) return tu_cmd_cgctl(argc, argv);
    if (strcmp(prog, "taskset") == 0) return tu_cmd_taskset(argc, argv);
    if (strcmp(prog, "losetup") == 0) return tu_cmd_losetup(argc, argv);
    if (strcmp(prog, "cryptsetup") == 0) return tu_cmd_cryptsetup(argc, argv);
    (void)fprintf(stderr, "tutils: unknown applet '%s'\n", prog);
    return 1;
}
#endif
