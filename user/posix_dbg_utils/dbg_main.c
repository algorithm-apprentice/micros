#include "user/posix_dbg_utils/dbg_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifndef MICROS_HOST_TEST
#include <sys/ptrace.h>
#endif

uint16_t dbg_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t dbg_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

uint64_t dbg_r64(const uint8_t *p)
{
    return (uint64_t)dbg_r32(p) | ((uint64_t)dbg_r32(p + 4U) << 32);
}

void dbg_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

void dbg_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

void dbg_w64(uint8_t *p, uint64_t v)
{
    dbg_w32(p, (uint32_t)v);
    dbg_w32(p + 4U, (uint32_t)(v >> 32));
}

uint8_t *dbg_read_file(const char *path, size_t *len_out)
{
    int fd = open(path, O_RDONLY);
    uint8_t *buf = NULL;
    size_t len = 0U;
    size_t cap = 4096U;

    if (fd < 0) {
        return NULL;
    }
    buf = (uint8_t *)malloc(cap);
    if (buf == NULL) {
        close(fd);
        return NULL;
    }
    for (;;) {
        if (len + 1024U > cap) {
            size_t ncap = cap * 2U;
            uint8_t *nb;

            if (ncap < cap) {
                free(buf);
                close(fd);
                return NULL;
            }
            nb = (uint8_t *)realloc(buf, ncap);
            if (nb == NULL) {
                free(buf);
                close(fd);
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        ssize_t n = read(fd, buf + len, cap - len);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            close(fd);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    close(fd);
    *len_out = len;
    return buf;
}

static bool elf_push_sym(
    struct dbg_elf *elf,
    size_t *cap,
    const char *name,
    uint64_t value,
    uint64_t size,
    uint8_t info,
    uint16_t shndx
)
{
    if (elf->sym_count >= *cap) {
        size_t ncap = *cap == 0U ? 32U : (*cap * 2U);
        struct dbg_sym *ns = (struct dbg_sym *)realloc(elf->syms, ncap * sizeof(*ns));

        if (ns == NULL) {
            return false;
        }
        elf->syms = ns;
        *cap = ncap;
    }
    char *dup = strdup(name);

    if (dup == NULL) {
        return false;
    }
    elf->syms[elf->sym_count++] = (struct dbg_sym){
        .name = dup,
        .value = value,
        .size = size,
        .info = info,
        .shndx = shndx,
    };
    return true;
}

static void elf_parse_core_notes(struct dbg_elf *elf)
{
    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *ph = &elf->phdrs[i];

        if (ph->type != DBG_PT_NOTE || ph->offset > elf->raw_len
            || ph->filesz > elf->raw_len - ph->offset) {
            continue;
        }
        uint64_t off = ph->offset;
        uint64_t end = ph->offset + ph->filesz;

        while (off + 12U <= end) {
            uint32_t namesz = dbg_r32(elf->raw + off);
            uint32_t descsz = dbg_r32(elf->raw + off + 4U);
            uint32_t ntype = dbg_r32(elf->raw + off + 8U);
            uint64_t name_off = off + 12U;
            uint64_t name_pad = ((uint64_t)namesz + 3U) & ~UINT64_C(3);
            uint64_t desc_off = name_off + name_pad;
            uint64_t desc_pad = ((uint64_t)descsz + 3U) & ~UINT64_C(3);

            if (name_pad > end - name_off || desc_pad > end - desc_off) {
                break;
            }
            if (
                ntype == DBG_NT_PRSTATUS
                && namesz >= 4U
                && memcmp(elf->raw + name_off, "CORE", 4U) == 0
                && descsz >= 56U + sizeof(struct dbg_regs)
                && dbg_r32(elf->raw + desc_off) == 1U
            ) {
                const uint8_t *d = elf->raw + desc_off;

                elf->core.valid = true;
                elf->core.cursig = dbg_r32(d + 4U);
                elf->core.pid = (uint32_t)dbg_r64(d + 8U);
                memcpy(&elf->core.regs, d + 56U, sizeof(struct dbg_regs));
            }
            off = desc_off + desc_pad;
        }
    }
}

static void elf_parse_symtab(struct dbg_elf *elf, uint32_t want_type)
{
    size_t cap = elf->sym_count;

    for (uint16_t i = 0U; i < elf->shnum; ++i) {
        const struct dbg_elf_shdr *sh = &elf->shdrs[i];

        if (sh->type != want_type || sh->entsize < 24U || sh->link >= elf->shnum) {
            continue;
        }
        const struct dbg_elf_shdr *str = &elf->shdrs[sh->link];

        if (sh->offset > elf->raw_len || sh->size > elf->raw_len - sh->offset
            || str->offset > elf->raw_len || str->size > elf->raw_len - str->offset) {
            continue;
        }
        uint64_t count = sh->size / sh->entsize;

        for (uint64_t j = 0U; j < count; ++j) {
            const uint8_t *e = elf->raw + sh->offset + j * sh->entsize;
            uint32_t noff = dbg_r32(e);
            uint8_t info = e[4];
            uint16_t shndx = dbg_r16(e + 6U);
            uint64_t val = dbg_r64(e + 8U);
            uint64_t sz = dbg_r64(e + 16U);

            if (noff >= str->size) {
                continue;
            }
            const char *name = (const char *)(elf->raw + str->offset + noff);
            size_t max_len = (size_t)(str->size - noff);

            if (memchr(name, '\0', max_len) == NULL || name[0] == '\0') {
                continue;
            }
            (void)elf_push_sym(elf, &cap, name, val, sz, info, shndx);
        }
    }
}

static bool elf_va_to_off(
    const struct dbg_elf *elf,
    uint64_t va,
    uint64_t span,
    uint64_t *off_out
)
{
    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *ph = &elf->phdrs[i];

        if (ph->type != DBG_PT_LOAD || ph->filesz == 0U
            || ph->offset > elf->raw_len || ph->filesz > elf->raw_len - ph->offset) {
            continue;
        }
        if (va >= ph->vaddr && va - ph->vaddr < ph->filesz
            && span <= ph->filesz - (va - ph->vaddr)) {
            uint64_t foff = ph->offset + (va - ph->vaddr);

            if (foff <= elf->raw_len && span <= elf->raw_len - foff) {
                *off_out = foff;
                return true;
            }
        }
    }
    return false;
}

static void elf_parse_pt_dynamic_syms(struct dbg_elf *elf)
{
    size_t cap = elf->sym_count;

    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *ph = &elf->phdrs[i];

        if (ph->type != DBG_PT_DYNAMIC || ph->filesz < 16U
            || ph->offset > elf->raw_len || ph->filesz > elf->raw_len - ph->offset) {
            continue;
        }
        uint64_t va_sym = 0U, va_str = 0U, va_hash = 0U, sz_str = 0U;
        uint64_t syment = 24U;
        bool has_sym = false, has_str = false, has_hash = false;

        for (uint64_t k = 0U; k + 16U <= ph->filesz; k += 16U) {
            uint64_t tag = dbg_r64(elf->raw + ph->offset + k);
            uint64_t val = dbg_r64(elf->raw + ph->offset + k + 8U);

            if (tag == 0U) {
                break;
            }
            if (tag == 4U) { va_hash = val; has_hash = true; }
            else if (tag == 5U) { va_str = val; has_str = true; }
            else if (tag == 6U) { va_sym = val; has_sym = true; }
            else if (tag == 10U) { sz_str = val; }
            else if (tag == 11U && val >= 24U) { syment = val; }
        }
        uint64_t hoff = 0U, sym_off = 0U, str_off = 0U;

        if (!has_sym || !has_str || !has_hash || sz_str == 0U
            || !elf_va_to_off(elf, va_hash, 8U, &hoff)) {
            break;
        }
        uint32_t nchain = dbg_r32(elf->raw + hoff + 4U);

        if (nchain == 0U || nchain > 65536U
            || syment > elf->raw_len / (uint64_t)nchain
            || !elf_va_to_off(elf, va_sym, (uint64_t)nchain * syment, &sym_off)
            || !elf_va_to_off(elf, va_str, sz_str, &str_off)) {
            break;
        }
        for (uint32_t j = 1U; j < nchain; ++j) {
            const uint8_t *e = elf->raw + sym_off + (uint64_t)j * syment;
            uint32_t noff = dbg_r32(e);
            uint8_t info = e[4];
            uint16_t shndx = dbg_r16(e + 6U);
            uint64_t val = dbg_r64(e + 8U);
            uint64_t sz = dbg_r64(e + 16U);

            if (noff >= sz_str) {
                continue;
            }
            const char *name = (const char *)(elf->raw + str_off + noff);
            size_t max_len = (size_t)(sz_str - noff);

            if (memchr(name, '\0', max_len) == NULL || name[0] == '\0') {
                continue;
            }
            (void)elf_push_sym(elf, &cap, name, val, sz, info, shndx);
        }
        break;
    }
}

bool dbg_elf_parse(const uint8_t *buf, size_t len, struct dbg_elf *out)
{
    memset(out, 0, sizeof(*out));
    if (buf == NULL || len < 64U) {
        return false;
    }
    if (buf[0] != DBG_ELFMAG0 || buf[1] != DBG_ELFMAG1 || buf[2] != DBG_ELFMAG2
        || buf[3] != DBG_ELFMAG3 || buf[4] != DBG_ELFCLASS64 || buf[5] != DBG_ELFDATA2LSB) {
        return false;
    }
    out->raw = (uint8_t *)malloc(len);
    if (out->raw == NULL) {
        return false;
    }
    memcpy(out->raw, buf, len);
    out->raw_len = len;
    out->type = dbg_r16(buf + 16U);
    out->machine = dbg_r16(buf + 18U);
    out->version = dbg_r32(buf + 20U);
    out->entry = dbg_r64(buf + 24U);
    out->phoff = dbg_r64(buf + 32U);
    out->shoff = dbg_r64(buf + 40U);
    out->flags = dbg_r32(buf + 48U);
    out->ehsize = dbg_r16(buf + 52U);
    out->phentsize = dbg_r16(buf + 54U);
    out->phnum = dbg_r16(buf + 56U);
    out->shentsize = dbg_r16(buf + 58U);
    out->shnum = dbg_r16(buf + 60U);
    out->shstrndx = dbg_r16(buf + 62U);

    if (out->phnum > 0U && out->phentsize >= 56U && out->phoff <= len
        && (uint64_t)out->phnum <= (len - out->phoff) / out->phentsize) {
        out->phdrs = (struct dbg_elf_phdr *)calloc(out->phnum, sizeof(*out->phdrs));
        if (out->phdrs == NULL) {
            dbg_elf_free(out);
            return false;
        }
        for (uint16_t i = 0U; i < out->phnum; ++i) {
            const uint8_t *p = buf + out->phoff + (uint64_t)i * out->phentsize;

            out->phdrs[i] = (struct dbg_elf_phdr){
                .type = dbg_r32(p),
                .flags = dbg_r32(p + 4U),
                .offset = dbg_r64(p + 8U),
                .vaddr = dbg_r64(p + 16U),
                .paddr = dbg_r64(p + 24U),
                .filesz = dbg_r64(p + 32U),
                .memsz = dbg_r64(p + 40U),
                .align = dbg_r64(p + 48U),
            };
        }
    } else {
        out->phnum = 0U;
    }

    if (out->shnum > 0U && out->shentsize >= 64U && out->shoff <= len
        && (uint64_t)out->shnum <= (len - out->shoff) / out->shentsize) {
        out->shdrs = (struct dbg_elf_shdr *)calloc(out->shnum, sizeof(*out->shdrs));
        if (out->shdrs == NULL) {
            dbg_elf_free(out);
            return false;
        }
        for (uint16_t i = 0U; i < out->shnum; ++i) {
            const uint8_t *s = buf + out->shoff + (uint64_t)i * out->shentsize;

            out->shdrs[i] = (struct dbg_elf_shdr){
                .name_off = dbg_r32(s),
                .type = dbg_r32(s + 4U),
                .flags = dbg_r64(s + 8U),
                .addr = dbg_r64(s + 16U),
                .offset = dbg_r64(s + 24U),
                .size = dbg_r64(s + 32U),
                .link = dbg_r32(s + 40U),
                .info = dbg_r32(s + 44U),
                .addralign = dbg_r64(s + 48U),
                .entsize = dbg_r64(s + 56U),
            };
        }
    } else {
        out->shnum = 0U;
    }

    elf_parse_symtab(out, DBG_SHT_SYMTAB);
    if (out->sym_count == 0U) {
        elf_parse_symtab(out, DBG_SHT_DYNSYM);
    }
    if (out->sym_count == 0U) {
        elf_parse_pt_dynamic_syms(out);
    }
    elf_parse_core_notes(out);
    dbg_dwarf_parse_lines(out);
    return true;
}

bool dbg_elf_load(const char *path, struct dbg_elf *out)
{
    size_t len = 0U;
    uint8_t *raw = dbg_read_file(path, &len);
    bool ok;

    if (raw == NULL) {
        return false;
    }
    ok = dbg_elf_parse(raw, len, out);
    free(raw);
    return ok;
}

void dbg_elf_free(struct dbg_elf *elf)
{
    if (elf == NULL) {
        return;
    }
    dbg_dwarf_free(elf);
    for (size_t i = 0U; i < elf->sym_count; ++i) {
        free(elf->syms[i].name);
    }
    free(elf->syms);
    free(elf->shdrs);
    free(elf->phdrs);
    free(elf->raw);
    memset(elf, 0, sizeof(*elf));
}

const char *dbg_elf_interp(const struct dbg_elf *elf)
{
    if (elf == NULL || elf->raw == NULL || elf->phdrs == NULL) {
        return NULL;
    }
    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *p = &elf->phdrs[i];
        if (p->type == DBG_PT_INTERP && p->filesz >= 2U
            && p->offset <= elf->raw_len && p->filesz <= elf->raw_len - p->offset
            && elf->raw[p->offset + p->filesz - 1U] == '\0') {
            return (const char *)(elf->raw + p->offset);
        }
    }
    return NULL;
}

const char *dbg_elf_shname(const struct dbg_elf *elf, uint32_t name_off)
{
    if (elf == NULL || elf->shstrndx >= elf->shnum) {
        return "";
    }
    const struct dbg_elf_shdr *str = &elf->shdrs[elf->shstrndx];

    if (str->offset > elf->raw_len || str->size > elf->raw_len - str->offset
        || name_off >= str->size) {
        return "";
    }
    const char *p = (const char *)(elf->raw + str->offset + name_off);

    if (memchr(p, '\0', (size_t)(str->size - name_off)) == NULL) {
        return "";
    }
    return p;
}

const struct dbg_sym *dbg_elf_find_sym_name(const struct dbg_elf *elf, const char *name)
{
    if (elf == NULL || name == NULL) {
        return NULL;
    }
    for (size_t i = 0U; i < elf->sym_count; ++i) {
        if (strcmp(elf->syms[i].name, name) == 0 && elf->syms[i].shndx != 0U) {
            return &elf->syms[i];
        }
    }
    return NULL;
}

static bool dbg_sym_is_addressable(const struct dbg_sym *s)
{
    uint8_t stype = (uint8_t)(s->info & 0xfU);

    if (s->shndx == 0U || s->shndx >= 0xff00U || s->name == NULL || s->name[0] == '\0') {
        return false;
    }
    if (stype == 3U || stype == 4U) { /* STT_SECTION, STT_FILE */
        return false;
    }
    if (s->name[0] == '$' && (s->name[1] == 'x' || s->name[1] == 'd' || s->name[1] == 'a')) {
        return false;
    }
    return true;
}

static unsigned dbg_sym_priority(const struct dbg_sym *s)
{
    uint8_t stype = (uint8_t)(s->info & 0xfU);
    uint8_t sbind = (uint8_t)(s->info >> 4);
    unsigned prio = 0U;

    if (stype == 2U) { /* STT_FUNC */
        prio += 4U;
    } else if (stype == 1U) { /* STT_OBJECT */
        prio += 2U;
    }
    if (sbind != 0U) { /* STB_GLOBAL / STB_WEAK */
        prio += 1U;
    }
    return prio;
}

const struct dbg_sym *dbg_elf_find_sym_addr(
    const struct dbg_elf *elf,
    uint64_t addr,
    uint64_t *offset_out
)
{
    const struct dbg_sym *best = NULL;
    uint64_t best_diff = UINT64_MAX;
    unsigned best_prio = 0U;

    if (elf == NULL) {
        return NULL;
    }
    for (size_t i = 0U; i < elf->sym_count; ++i) {
        const struct dbg_sym *s = &elf->syms[i];

        if (!dbg_sym_is_addressable(s) || s->value > addr) {
            continue;
        }
        uint64_t diff = addr - s->value;

        if (s->size > 0U && diff >= s->size) {
            continue;
        }
        unsigned prio = dbg_sym_priority(s);

        if (diff < best_diff || (diff == best_diff && prio > best_prio)) {
            best = s;
            best_diff = diff;
            best_prio = prio;
        }
    }
    if (best == NULL) {
        /* Fallback: closest defined symbol within 64 KiB for stripped-size symbols */
        for (size_t i = 0U; i < elf->sym_count; ++i) {
            const struct dbg_sym *s = &elf->syms[i];

            if (!dbg_sym_is_addressable(s) || s->value > addr) {
                continue;
            }
            uint64_t diff = addr - s->value;
            unsigned prio = dbg_sym_priority(s);

            if (diff < UINT64_C(65536)
                && (diff < best_diff || (diff == best_diff && prio > best_prio))) {
                best = s;
                best_diff = diff;
                best_prio = prio;
            }
        }
    }
    if (best != NULL && offset_out != NULL) {
        *offset_out = best_diff;
    }
    return best;
}

bool dbg_elf_read_vaddr(
    const struct dbg_elf *elf,
    uint64_t vaddr,
    uint8_t *out,
    size_t len
)
{
    if (elf == NULL || out == NULL || len == 0U) {
        return false;
    }
    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *ph = &elf->phdrs[i];

        if (ph->type != DBG_PT_LOAD || ph->filesz == 0U
            || ph->offset > elf->raw_len || ph->filesz > elf->raw_len - ph->offset) {
            continue;
        }
        if (vaddr >= ph->vaddr && vaddr - ph->vaddr < ph->filesz
            && len <= ph->filesz - (vaddr - ph->vaddr)) {
            uint64_t foff = ph->offset + (vaddr - ph->vaddr);

            if (foff <= elf->raw_len && len <= elf->raw_len - foff) {
                memcpy(out, elf->raw + foff, len);
                return true;
            }
        }
    }
    return false;
}

#ifndef MICROS_HOST_TEST
_Static_assert(sizeof(struct dbg_regs) == sizeof(struct ptrace_regs), "dbg_regs ABI mismatch");

static int live_getregs(void *ctx, pid_t pid, struct dbg_regs *regs)
{
    struct ptrace_regs pr;

    (void)ctx;
    if (ptrace(PTRACE_GETREGS, pid, NULL, &pr) != 0) {
        return -1;
    }
    memcpy(regs, &pr, sizeof(*regs));
    return 0;
}

static int live_setregs(void *ctx, pid_t pid, const struct dbg_regs *regs)
{
    struct ptrace_regs pr;

    (void)ctx;
    memcpy(&pr, regs, sizeof(pr));
    return ptrace(PTRACE_SETREGS, pid, NULL, &pr) == 0 ? 0 : -1;
}

static int live_peek(void *ctx, pid_t pid, uint64_t addr, uint64_t *word_out, bool text)
{
    long v;

    (void)ctx;
    errno = 0;
    v = ptrace(text ? PTRACE_PEEKTEXT : PTRACE_PEEKDATA, pid, (void *)(uintptr_t)addr, NULL);
    if (v == -1 && errno != 0) {
        return -1;
    }
    *word_out = (uint64_t)v;
    return 0;
}

static int live_poke(void *ctx, pid_t pid, uint64_t addr, uint64_t word, bool text)
{
    (void)ctx;
    return ptrace(
        text ? PTRACE_POKETEXT : PTRACE_POKEDATA, pid,
        (void *)(uintptr_t)addr, (void *)(uintptr_t)word
    ) == 0 ? 0 : -1;
}

static int live_cont(void *ctx, pid_t pid, int sig, bool syscall_mode)
{
    (void)ctx;
    return ptrace(
        syscall_mode ? PTRACE_SYSCALL : PTRACE_CONT, pid,
        NULL, (void *)(uintptr_t)(unsigned int)sig
    ) == 0 ? 0 : -1;
}

static int live_attach(void *ctx, pid_t pid)
{
    (void)ctx;
    return ptrace(PTRACE_ATTACH, pid, NULL, NULL) == 0 ? 0 : -1;
}

static int live_detach(void *ctx, pid_t pid, int sig)
{
    (void)ctx;
    return ptrace(PTRACE_DETACH, pid, NULL, (void *)(uintptr_t)(unsigned int)sig) == 0 ? 0 : -1;
}

static int live_kill(void *ctx, pid_t pid)
{
    (void)ctx;
    return ptrace(PTRACE_KILL, pid, NULL, NULL) == 0 ? 0 : -1;
}

static int live_setoptions(void *ctx, pid_t pid, unsigned long opts)
{
    (void)ctx;
    return ptrace(PTRACE_SETOPTIONS, pid, NULL, (void *)(uintptr_t)opts) == 0 ? 0 : -1;
}

static int live_geteventmsg(void *ctx, pid_t pid, unsigned long *event_out)
{
    (void)ctx;
    return ptrace(PTRACE_GETEVENTMSG, pid, NULL, event_out) == 0 ? 0 : -1;
}

static pid_t live_wait_stop(void *ctx, pid_t pid, int *wstatus)
{
    pid_t r;

    (void)ctx;
    do {
        r = waitpid(pid, wstatus, 0);
    } while (r < 0 && errno == EINTR);
    return r;
}

static pid_t live_spawn_traced(void *ctx, char *const argv[])
{
    pid_t pid;

    (void)ctx;
    pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) != 0) {
            _exit(126);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    return pid;
}

static const struct dbg_target_ops g_live_ops = {
    .ctx = NULL,
    .getregs = live_getregs,
    .setregs = live_setregs,
    .peek = live_peek,
    .poke = live_poke,
    .cont = live_cont,
    .attach = live_attach,
    .detach = live_detach,
    .kill_target = live_kill,
    .setoptions = live_setoptions,
    .geteventmsg = live_geteventmsg,
    .wait_stop = live_wait_stop,
    .spawn_traced = live_spawn_traced,
};

const struct dbg_target_ops *dbg_live_target_ops(void)
{
    return &g_live_ops;
}

static char *live_perf_read_proc(void *ctx, const char *path)
{
    size_t len = 0U;
    uint8_t *raw;
    char *text;

    (void)ctx;
    raw = dbg_read_file(path, &len);
    if (raw == NULL) {
        return NULL;
    }
    text = (char *)realloc(raw, len + 1U);
    if (text == NULL) {
        free(raw);
        return NULL;
    }
    text[len] = '\0';
    return text;
}

static int live_perf_write_proc(void *ctx, const char *path, const char *data, size_t len)
{
    int fd;
    size_t off = 0U;

    (void)ctx;
    fd = open(path, O_WRONLY);
    if (fd < 0) {
        return -1;
    }
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            int saved = errno;

            close(fd);
            errno = saved;
            return -1;
        }
        if (n == 0) {
            close(fd);
            errno = EIO;
            return -1;
        }
        off += (size_t)n;
    }
    close(fd);
    return 0;
}

static int live_perf_sleep_ms(void *ctx, unsigned ms)
{
    struct timespec ts;

    (void)ctx;
    ts.tv_sec = (time_t)(ms / 1000U);
    ts.tv_nsec = (long)((ms % 1000U) * 1000000UL);
    while (nanosleep(&ts, &ts) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

static int live_perf_run_cmd(
    void *ctx,
    char *const argv[],
    int (*on_poll)(void *poll_ctx),
    void *poll_ctx,
    int *exit_status_out
)
{
    pid_t pid = fork();

    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    for (;;) {
        int st = 0;
        pid_t r = waitpid(pid, &st, on_poll != NULL ? WNOHANG : 0);

        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (r == pid) {
            if (exit_status_out != NULL) {
                if (WIFEXITED(st)) {
                    *exit_status_out = WEXITSTATUS(st);
                } else if (WIFSIGNALED(st)) {
                    *exit_status_out = 128 + WTERMSIG(st);
                } else {
                    *exit_status_out = 1;
                }
            }
            return 0;
        }
        if (on_poll != NULL) {
            (void)on_poll(poll_ctx);
        }
        (void)live_perf_sleep_ms(ctx, 20U);
    }
}

static uint64_t live_perf_now_ns(void *ctx)
{
    struct timespec ts;

    (void)ctx;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static const struct dbg_perf_ops g_live_perf_ops = {
    .ctx = NULL,
    .read_proc = live_perf_read_proc,
    .write_proc = live_perf_write_proc,
    .sleep_ms = live_perf_sleep_ms,
    .run_cmd = live_perf_run_cmd,
    .now_ns = live_perf_now_ns,
};

const struct dbg_perf_ops *dbg_live_perf_ops(void)
{
    return &g_live_perf_ops;
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');

    return s != NULL ? s + 1 : p;
}

int main(int argc, char **argv)
{
    const char *cmd = (argc > 0 && argv[0] != NULL) ? base_name(argv[0]) : "dbgutils";

    if (strcmp(cmd, "dbgutils") == 0) {
        if (argc < 2) {
            fprintf(stderr, "usage: dbgutils <strace|readelf|objdump|mdb|perf|vmstat|ldd|sandbox> [args...]\n");
            return 2;
        }
        ++argv;
        --argc;
        cmd = base_name(argv[0]);
    }
    if (strcmp(cmd, "readelf") == 0) {
        return dbg_cmd_readelf(argc, argv);
    }
    if (strcmp(cmd, "objdump") == 0) {
        return dbg_cmd_objdump(argc, argv);
    }
    if (strcmp(cmd, "strace") == 0) {
        return dbg_cmd_strace(argc, argv);
    }
    if (strcmp(cmd, "mdb") == 0) {
        return dbg_cmd_mdb(argc, argv);
    }
    if (strcmp(cmd, "perf") == 0) {
        return dbg_cmd_perf(argc, argv);
    }
    if (strcmp(cmd, "vmstat") == 0) {
        return dbg_cmd_vmstat(argc, argv);
    }
    if (strcmp(cmd, "ldd") == 0) {
        return dbg_cmd_ldd(argc, argv);
    }
    if (strcmp(cmd, "sandbox") == 0) {
        return dbg_cmd_sandbox(argc, argv);
    }
    fprintf(stderr, "dbgutils: unknown applet '%s'\n", cmd);
    return 127;
}
#else
const struct dbg_target_ops *dbg_live_target_ops(void)
{
    return NULL;
}

const struct dbg_perf_ops *dbg_live_perf_ops(void)
{
    return NULL;
}
#endif
