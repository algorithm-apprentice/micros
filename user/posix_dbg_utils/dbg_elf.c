#include "user/posix_dbg_utils/dbg_core.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *elf_type_name(uint16_t t)
{
    switch (t) {
    case DBG_ET_REL:  return "REL (Relocatable file)";
    case DBG_ET_EXEC: return "EXEC (Executable file)";
    case DBG_ET_DYN:  return "DYN (Shared object file)";
    case DBG_ET_CORE: return "CORE (Core file)";
    default:          return "UNKNOWN";
    }
}

static const char *elf_machine_name(uint16_t m)
{
    switch (m) {
    case DBG_EM_RISCV: return "RISC-V";
    case 62U:          return "AMD x86-64";
    case 183U:         return "AArch64";
    default:           return "Unknown";
    }
}

static const char *phdr_type_name(uint32_t t)
{
    switch (t) {
    case DBG_PT_NULL:    return "NULL";
    case DBG_PT_LOAD:    return "LOAD";
    case DBG_PT_DYNAMIC: return "DYNAMIC";
    case DBG_PT_INTERP:  return "INTERP";
    case DBG_PT_NOTE:      return "NOTE";
    case DBG_PT_PHDR:      return "PHDR";
    case DBG_PT_GNU_RELRO: return "GNU_RELRO";
    default:               return "OTHER";
    }
}

static const char *shdr_type_name(uint32_t t)
{
    switch (t) {
    case DBG_SHT_NULL:     return "NULL";
    case DBG_SHT_PROGBITS: return "PROGBITS";
    case DBG_SHT_SYMTAB:   return "SYMTAB";
    case DBG_SHT_STRTAB:   return "STRTAB";
    case DBG_SHT_RELA:     return "RELA";
    case DBG_SHT_HASH:     return "HASH";
    case DBG_SHT_DYNAMIC:  return "DYNAMIC";
    case DBG_SHT_NOTE:     return "NOTE";
    case DBG_SHT_NOBITS:   return "NOBITS";
    case DBG_SHT_DYNSYM:   return "DYNSYM";
    default:               return "OTHER";
    }
}

static void readelf_print_header(const struct dbg_elf *elf)
{
    printf("ELF Header:\n");
    printf("  Class:                             ELF64\n");
    printf("  Data:                              2's complement, little endian\n");
    printf("  Type:                              %s\n", elf_type_name(elf->type));
    printf("  Machine:                           %s\n", elf_machine_name(elf->machine));
    printf("  Version:                           0x%x\n", elf->version);
    printf("  Entry point address:               0x%" PRIx64 "\n", elf->entry);
    printf("  Start of program headers:          %" PRIu64 " (bytes into file)\n", elf->phoff);
    printf("  Start of section headers:          %" PRIu64 " (bytes into file)\n", elf->shoff);
    printf("  Flags:                             0x%x\n", elf->flags);
    printf("  Size of this header:               %u (bytes)\n", (unsigned)elf->ehsize);
    printf("  Number of program headers:         %u\n", (unsigned)elf->phnum);
    printf("  Number of section headers:         %u\n", (unsigned)elf->shnum);
}

static void readelf_print_phdrs(const struct dbg_elf *elf)
{
    printf("\nProgram Headers:\n");
    printf("  Type           Offset             VirtAddr           FileSiz            MemSiz             Flg Align\n");
    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        const struct dbg_elf_phdr *p = &elf->phdrs[i];
        char flg[4] = {
            (p->flags & DBG_PF_R) ? 'R' : ' ',
            (p->flags & DBG_PF_W) ? 'W' : ' ',
            (p->flags & DBG_PF_X) ? 'E' : ' ',
            '\0',
        };

        printf(
            "  %-14s 0x%016" PRIx64 " 0x%016" PRIx64 " 0x%016" PRIx64 " 0x%016" PRIx64 " %s 0x%" PRIx64 "\n",
            phdr_type_name(p->type), p->offset, p->vaddr, p->filesz, p->memsz, flg, p->align
        );
        if (p->type == DBG_PT_INTERP && p->filesz >= 2U
            && p->offset <= elf->raw_len && p->filesz <= elf->raw_len - p->offset
            && elf->raw[p->offset + p->filesz - 1U] == '\0') {
            printf("      [Requesting program interpreter: %s]\n",
                   (const char *)(elf->raw + p->offset));
        }
    }
}

static const char *dyn_tag_name(uint64_t tag)
{
    switch (tag) {
    case 0U:          return "NULL";
    case 1U:          return "NEEDED";
    case 2U:          return "PLTRELSZ";
    case 4U:          return "HASH";
    case 5U:          return "STRTAB";
    case 6U:          return "SYMTAB";
    case 7U:          return "RELA";
    case 8U:          return "RELASZ";
    case 9U:          return "RELAENT";
    case 10U:         return "STRSZ";
    case 11U:         return "SYMENT";
    case 12U:         return "INIT";
    case 13U:         return "FINI";
    case 14U:         return "SONAME";
    case 15U:         return "RPATH";
    case 20U:         return "PLTREL";
    case 23U:         return "JMPREL";
    case 24U:         return "BIND_NOW";
    case 25U:         return "INIT_ARRAY";
    case 26U:         return "FINI_ARRAY";
    case 27U:         return "INIT_ARRAYSZ";
    case 28U:         return "FINI_ARRAYSZ";
    case 29U:         return "RUNPATH";
    case 30U:         return "FLAGS";
    case 0x6ffffef5U: return "GNU_HASH";
    case 0x6ffffffbU: return "FLAGS_1";
    default:          return "OTHER";
    }
}

static void readelf_print_dynamic(const struct dbg_elf *elf)
{
    const struct dbg_elf_phdr *dph = NULL;
    uint64_t str_va = 0U, str_sz = 0U, str_off = 0U;
    bool has_str = false;

    for (uint16_t i = 0U; i < elf->phnum; ++i) {
        if (elf->phdrs[i].type == DBG_PT_DYNAMIC) {
            dph = &elf->phdrs[i];
            break;
        }
    }
    if (dph == NULL || dph->offset > elf->raw_len || dph->filesz > elf->raw_len - dph->offset) {
        printf("\nThere is no dynamic section in this file.\n");
        return;
    }
    for (uint64_t off = 0U; off + 16U <= dph->filesz; off += 16U) {
        uint64_t tag = dbg_r64(elf->raw + dph->offset + off);
        uint64_t val = dbg_r64(elf->raw + dph->offset + off + 8U);
        if (tag == 0U) break;
        if (tag == 5U) { has_str = true; str_va = val; }
        else if (tag == 10U) { str_sz = val; }
    }
    if (has_str) {
        has_str = false;
        for (uint16_t i = 0U; i < elf->phnum; ++i) {
            const struct dbg_elf_phdr *p = &elf->phdrs[i];
            if (p->type == DBG_PT_LOAD && p->offset <= elf->raw_len && p->filesz <= elf->raw_len - p->offset
                && str_va >= p->vaddr && str_va - p->vaddr < p->filesz) {
                str_off = p->offset + (str_va - p->vaddr);
                has_str = true;
                break;
            }
        }
    }
    printf("\nDynamic section:\n");
    printf("  Tag                Type           Name/Value\n");
    for (uint64_t off = 0U; off + 16U <= dph->filesz; off += 16U) {
        uint64_t tag = dbg_r64(elf->raw + dph->offset + off);
        uint64_t val = dbg_r64(elf->raw + dph->offset + off + 8U);

        printf("  0x%016" PRIx64 " %-14s ", tag, dyn_tag_name(tag));
        if ((tag == 1U || tag == 14U || tag == 15U || tag == 29U) && has_str && val < str_sz
            && val < elf->raw_len - str_off) {
            uint64_t pos = str_off + val;
            uint64_t rem_file = elf->raw_len - pos;
            uint64_t rem_str = str_sz - val;
            size_t maxl = (size_t)(rem_str < rem_file ? rem_str : rem_file);
            const uint8_t *s = elf->raw + pos;
            const void *nul = memchr(s, '\0', maxl);
            if (nul != NULL) {
                printf("[%s]\n", (const char *)s);
                continue;
            }
        }
        printf("0x%" PRIx64 "\n", val);
        if (tag == 0U) {
            break;
        }
    }
}

static void readelf_print_shdrs(const struct dbg_elf *elf)
{
    printf("\nSection Headers:\n");
    printf("  [Nr] Name                 Type         Address          Off      Size     Flg\n");
    for (uint16_t i = 0U; i < elf->shnum; ++i) {
        const struct dbg_elf_shdr *s = &elf->shdrs[i];
        char flg[4] = {
            (s->flags & DBG_SHF_WRITE) ? 'W' : ' ',
            (s->flags & DBG_SHF_ALLOC) ? 'A' : ' ',
            (s->flags & DBG_SHF_EXECINSTR) ? 'X' : ' ',
            '\0',
        };

        printf(
            "  [%2u] %-20.20s %-12s %016" PRIx64 " %08" PRIx64 " %08" PRIx64 " %s\n",
            (unsigned)i, dbg_elf_shname(elf, s->name_off), shdr_type_name(s->type),
            s->addr, s->offset, s->size, flg
        );
    }
}

static void readelf_print_syms(const struct dbg_elf *elf)
{
    static const char *const binds[4] = {"LOCAL", "GLOBAL", "WEAK", "OTHER"};
    static const char *const types[5] = {"NOTYPE", "OBJECT", "FUNC", "SECTION", "FILE"};

    printf("\nSymbol table (%zu entries):\n", elf->sym_count);
    printf("   Num:    Value          Size Type    Bind   Ndx Name\n");
    for (size_t i = 0U; i < elf->sym_count; ++i) {
        const struct dbg_sym *s = &elf->syms[i];
        unsigned bind = (s->info >> 4) & 0xfU;
        unsigned type = s->info & 0xfU;
        const char *bname = bind < 3U ? binds[bind] : binds[3];
        const char *tname = type < 5U ? types[type] : "OTHER";

        printf(
            "  %4zu: %016" PRIx64 " %5" PRIu64 " %-7s %-6s %3u %s\n",
            i, s->value, s->size, tname, bname, (unsigned)s->shndx, s->name
        );
    }
}

static void readelf_print_notes(const struct dbg_elf *elf)
{
    bool any = false;

    printf("\nNotes:\n");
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
            char owner[16];
            size_t ncopy = namesz < sizeof(owner) - 1U ? namesz : sizeof(owner) - 1U;

            if (name_pad > end - name_off || desc_pad > end - desc_off) {
                break;
            }
            memcpy(owner, elf->raw + name_off, ncopy);
            owner[ncopy] = '\0';
            printf(
                "  Owner: %-8s Data size: 0x%x  Type: %u%s\n",
                owner, descsz, ntype, ntype == DBG_NT_PRSTATUS ? " (NT_PRSTATUS)" : ""
            );
            any = true;
            off = desc_off + desc_pad;
        }
    }
    if (elf->core.valid) {
        printf(
            "  PRSTATUS: pid=%u signal=%u sepc=0x%016" PRIx64 " sp=0x%016" PRIx64
            " ra=0x%016" PRIx64 " s0=0x%016" PRIx64 " a0=0x%016" PRIx64 "\n",
            elf->core.pid, elf->core.cursig, elf->core.regs.sepc,
            elf->core.regs.sp, elf->core.regs.ra, elf->core.regs.s0, elf->core.regs.a0
        );
    } else if (!any) {
        printf("  (none)\n");
    }
}

static void readelf_print_debug_line(const struct dbg_elf *elf)
{
    printf("\nDecoded dump of debug contents of section .debug_line:\n");
    if (elf->dwarf_line_count == 0U) {
        printf("  (none)\n");
        return;
    }
    printf("  File name                                Line number    Starting address    Stmt\n");
    for (size_t i = 0U; i < elf->dwarf_line_count; ++i) {
        const struct dbg_line_entry *e = &elf->dwarf_lines[i];
        const char *fn = e->file_idx < elf->dwarf_file_count ? elf->dwarf_files[e->file_idx] : "?";
        if (e->end_seq) {
            printf("  %-40.40s %11s    0x%016" PRIx64 "    [end]\n", fn, "-", e->addr);
        } else {
            printf("  %-40.40s %11u    0x%016" PRIx64 "    %s\n",
                   fn, e->line, e->addr, e->is_stmt ? "x" : "");
        }
    }
}

int dbg_cmd_readelf(int argc, char **argv)
{
    bool show_h = false;
    bool show_l = false;
    bool show_S = false;
    bool show_s = false;
    bool show_n = false;
    bool show_d = false;
    bool show_wL = false;
    int first_file = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "--") == 0) {
                first_file = i + 1;
                break;
            }
            if (strcmp(a, "--dynamic") == 0) {
                show_d = true;
                continue;
            }
            if (strcmp(a, "--debug-dump=decodedline") == 0 || strcmp(a, "-wL") == 0) {
                show_wL = true;
                continue;
            }
            for (const char *p = a + 1; *p != '\0'; ++p) {
                switch (*p) {
                case 'h': show_h = true; break;
                case 'l': show_l = true; break;
                case 'S': show_S = true; break;
                case 's': show_s = true; break;
                case 'n': show_n = true; break;
                case 'd': show_d = true; break;
                case 'a': show_h = show_l = show_S = show_s = show_n = show_d = true; break;
                default:
                    fprintf(stderr, "readelf: unknown option -%c\n", *p);
                    return 2;
                }
            }
        } else {
            first_file = i;
            break;
        }
    }
    if (first_file >= argc) {
        fprintf(stderr, "usage: readelf [-hlSsnda] [-wL|--debug-dump=decodedline] <file...>\n");
        return 2;
    }
    if (!show_h && !show_l && !show_S && !show_s && !show_n && !show_d && !show_wL) {
        show_h = true;
    }
    int rc = 0;
    struct dbg_elf *elf = (struct dbg_elf *)calloc(1U, sizeof(*elf));
    if (elf == NULL) {
        return 1;
    }

    for (int i = first_file; i < argc; ++i) {
        if (!dbg_elf_load(argv[i], elf)) {
            fprintf(stderr, "readelf: cannot read ELF64 file '%s'\n", argv[i]);
            rc = 1;
            continue;
        }
        if (argc - first_file > 1) {
            printf("\nFile: %s\n", argv[i]);
        }
        if (show_h) readelf_print_header(elf);
        if (show_l) readelf_print_phdrs(elf);
        if (show_S) readelf_print_shdrs(elf);
        if (show_s) readelf_print_syms(elf);
        if (show_d) readelf_print_dynamic(elf);
        if (show_n) readelf_print_notes(elf);
        if (show_wL) readelf_print_debug_line(elf);
        dbg_elf_free(elf);
    }
    free(elf);
    return rc;
}

static void objdump_disas_range(
    const struct dbg_elf *elf,
    const char *label,
    uint64_t base_va,
    const uint8_t *bytes,
    size_t len
)
{
    char text[96];
    size_t pos = 0U;

    printf("\nDisassembly of %s:\n", label);
    while (pos < len) {
        uint64_t pc = base_va + pos;
        uint64_t off = 0U;
        const struct dbg_sym *sym = dbg_elf_find_sym_addr(elf, pc, &off);

        if (sym != NULL && off == 0U) {
            printf("\n%016" PRIx64 " <%s>:\n", pc, sym->name);
        }
        size_t step = dbg_rv64_disas(pc, bytes + pos, len - pos, text, sizeof(text));

        if (step == 0U) {
            break;
        }
        if (step == 2U) {
            printf("  %8" PRIx64 ":\t%04x      \t%s\n", pc, (unsigned)dbg_r16(bytes + pos), text);
        } else {
            printf("  %8" PRIx64 ":\t%08x  \t%s\n", pc, dbg_r32(bytes + pos), text);
        }
        pos += step;
    }
}

static void objdump_hex_dump(const char *name, uint64_t base_va, const uint8_t *bytes, size_t len)
{
    printf("\nContents of section %s:\n", name);
    for (size_t i = 0U; i < len; i += 16U) {
        printf(" %08" PRIx64 " ", base_va + i);
        for (size_t j = 0U; j < 16U; ++j) {
            if (i + j < len) {
                printf("%02x", (unsigned)bytes[i + j]);
            } else {
                printf("  ");
            }
            if ((j & 3U) == 3U) {
                putchar(' ');
            }
        }
        putchar(' ');
        for (size_t j = 0U; j < 16U && i + j < len; ++j) {
            unsigned char c = bytes[i + j];

            putchar((c >= 32U && c < 127U) ? (int)c : '.');
        }
        putchar('\n');
    }
}

int dbg_cmd_objdump(int argc, char **argv)
{
    bool opt_d = false;
    bool opt_f = false;
    bool opt_h = false;
    bool opt_t = false;
    bool opt_s = false;
    int first_file = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "--") == 0) {
                first_file = i + 1;
                break;
            }
            for (const char *p = a + 1; *p != '\0'; ++p) {
                switch (*p) {
                case 'd': opt_d = true; break;
                case 'f': opt_f = true; break;
                case 'h': opt_h = true; break;
                case 't': opt_t = true; break;
                case 's': opt_s = true; break;
                default:
                    fprintf(stderr, "objdump: unknown option -%c\n", *p);
                    return 2;
                }
            }
        } else {
            first_file = i;
            break;
        }
    }
    if (first_file >= argc || (!opt_d && !opt_f && !opt_h && !opt_t && !opt_s)) {
        fprintf(stderr, "usage: objdump [-dfhts] <file...>\n");
        return 2;
    }
    int rc = 0;
    struct dbg_elf *elf = (struct dbg_elf *)calloc(1U, sizeof(*elf));
    if (elf == NULL) {
        return 1;
    }

    for (int i = first_file; i < argc; ++i) {
        if (!dbg_elf_load(argv[i], elf)) {
            fprintf(stderr, "objdump: cannot read ELF64 file '%s'\n", argv[i]);
            rc = 1;
            continue;
        }
        printf("\n%s:     file format elf64-littleriscv\n", argv[i]);
        if (opt_f) {
            printf("architecture: riscv:rv64, flags 0x%08x\n", elf->flags);
            printf("start address 0x%016" PRIx64 "\n", elf->entry);
        }
        if (opt_h) {
            readelf_print_shdrs(elf);
        }
        if (opt_t) {
            readelf_print_syms(elf);
        }
        if (opt_s) {
            for (uint16_t k = 0U; k < elf->shnum; ++k) {
                const struct dbg_elf_shdr *sh = &elf->shdrs[k];

                if (sh->type == DBG_SHT_NULL || sh->type == DBG_SHT_NOBITS || sh->size == 0U
                    || sh->offset > elf->raw_len || sh->size > elf->raw_len - sh->offset) {
                    continue;
                }
                objdump_hex_dump(
                    dbg_elf_shname(elf, sh->name_off), sh->addr,
                    elf->raw + sh->offset, (size_t)sh->size
                );
            }
        }
        if (opt_d) {
            bool did_any = false;

            for (uint16_t k = 0U; k < elf->shnum; ++k) {
                const struct dbg_elf_shdr *sh = &elf->shdrs[k];

                if ((sh->flags & DBG_SHF_EXECINSTR) == 0U || sh->size == 0U
                    || sh->offset > elf->raw_len || sh->size > elf->raw_len - sh->offset) {
                    continue;
                }
                objdump_disas_range(
                    elf, dbg_elf_shname(elf, sh->name_off), sh->addr,
                    elf->raw + sh->offset, (size_t)sh->size
                );
                did_any = true;
            }
            if (!did_any) {
                for (uint16_t k = 0U; k < elf->phnum; ++k) {
                    const struct dbg_elf_phdr *ph = &elf->phdrs[k];

                    if (ph->type != DBG_PT_LOAD || (ph->flags & DBG_PF_X) == 0U
                        || ph->filesz == 0U || ph->offset > elf->raw_len
                        || ph->filesz > elf->raw_len - ph->offset
                        || ph->filesz > UINT64_MAX - ph->vaddr) {
                        continue;
                    }
                    uint64_t start_va = ph->vaddr;
                    uint64_t end_va = ph->vaddr + ph->filesz;
                    uint64_t fn_min = UINT64_MAX;
                    uint64_t fn_max = 0U;

                    for (size_t si = 0U; si < elf->sym_count; ++si) {
                        const struct dbg_sym *s = &elf->syms[si];

                        if (s->shndx == 0U || (s->info & 0xfU) != 2U) {
                            continue;
                        }
                        if (s->value >= ph->vaddr && s->value < end_va) {
                            uint64_t rem = end_va - s->value;
                            uint64_t send = (s->size > 0U && s->size < rem)
                                ? (s->value + s->size) : end_va;

                            if (s->value < fn_min) {
                                fn_min = s->value;
                            }
                            if (send > fn_max) {
                                fn_max = send;
                            }
                        }
                    }
                    if (fn_min < fn_max && fn_min >= ph->vaddr && fn_max <= end_va) {
                        start_va = fn_min;
                        end_va = fn_max;
                    }
                    objdump_disas_range(
                        elf, "PT_LOAD(X)", start_va,
                        elf->raw + ph->offset + (start_va - ph->vaddr),
                        (size_t)(end_va - start_va)
                    );
                }
            }
        }
        dbg_elf_free(elf);
    }
    free(elf);
    return rc;
}
