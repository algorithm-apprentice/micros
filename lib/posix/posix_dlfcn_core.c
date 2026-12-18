#include "lib/posix/posix_dlfcn_core.h"

#include <string.h>

/* ELF64 constants (little-endian RISC-V64). */
enum {
    ELF_CLASS_64 = 2,
    ELF_DATA_2LSB = 1,
    ELF_VERSION_CURRENT = 1,
    ELF_TYPE_DYN = 3,
    ELF_MACHINE_RISCV = 243,
    ELF_FLAG_RISCV_RVC = 1,
    ELF_EHDR_SIZE = 64,
    ELF_PHDR_SIZE = 56,
    ELF_DYN_SIZE = 16,
    ELF_SYM_SIZE = 24,
    ELF_RELA_SIZE = 24,
};

enum {
    PT_LOAD = 1,
    PT_DYNAMIC = 2,
    PT_INTERP = 3,
    PT_GNU_RELRO = 0x6474e552U,
};

enum {
    PF_X = 1U,
    PF_W = 2U,
    PF_R = 4U,
};

enum {
    DT_NULL = 0,
    DT_NEEDED = 1,
    DT_PLTRELSZ = 2,
    DT_HASH = 4,
    DT_STRTAB = 5,
    DT_SYMTAB = 6,
    DT_RELA = 7,
    DT_RELASZ = 8,
    DT_RELAENT = 9,
    DT_STRSZ = 10,
    DT_SYMENT = 11,
    DT_INIT = 12,
    DT_FINI = 13,
    DT_SONAME = 14,
    DT_RPATH = 15,
    DT_SYMBOLIC = 16,
    DT_REL = 17,
    DT_RELSZ = 18,
    DT_PLTREL = 20,
    DT_JMPREL = 23,
    DT_BIND_NOW = 24,
    DT_INIT_ARRAY = 25,
    DT_FINI_ARRAY = 26,
    DT_INIT_ARRAYSZ = 27,
    DT_FINI_ARRAYSZ = 28,
    DT_RUNPATH = 29,
    DT_FLAGS = 30,
    DT_RELRSZ = 35,
    DT_RELR = 36,
    DT_GNU_HASH = 0x6ffffef5U,
    DT_FLAGS_1 = 0x6ffffffbU,
};

enum {
    DF_SYMBOLIC = 0x02U,
    DF_BIND_NOW = 0x08U,
    DF_1_NOW = 0x00000001U,
    DF_1_PIE = 0x08000000U,
};

enum {
    STV_DEFAULT = 0,
    STV_INTERNAL = 1,
    STV_HIDDEN = 2,
    STV_PROTECTED = 3,
};

enum {
    SHN_UNDEF = 0,
    SHN_ABS = 0xfff1U,
};

enum {
    R_RISCV_NONE = 0,
    R_RISCV_64 = 2,
    R_RISCV_RELATIVE = 3,
    R_RISCV_COPY = 4,
    R_RISCV_JUMP_SLOT = 5,
};

static uint16_t read_u16_le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p)
{
    return (uint64_t)read_u32_le(p) | ((uint64_t)read_u32_le(p + 4) << 32);
}

static int64_t read_i64_le(const uint8_t *p)
{
    uint64_t v = read_u64_le(p);
    int64_t s = 0;

    memcpy(&s, &v, sizeof(s));
    return s;
}

static void write_u64_le(uint8_t *p, uint64_t v)
{
    for (size_t i = 0; i < 8; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xffU);
    }
}

static void set_err(char *err, size_t cap, const char *msg)
{
    size_t len;

    if (err == NULL || cap == 0) {
        return;
    }
    len = strlen(msg);
    if (len >= cap) {
        len = cap - 1U;
    }
    memcpy(err, msg, len);
    err[len] = '\0';
}

static void set_err_sym(char *err, size_t cap, const char *prefix, const char *sym)
{
    size_t plen;
    size_t slen;
    size_t off = 0;

    if (err == NULL || cap == 0) {
        return;
    }
    plen = strlen(prefix);
    if (plen >= cap) {
        plen = cap - 1U;
    }
    memcpy(err, prefix, plen);
    off = plen;
    if (sym != NULL && off + 1U < cap) {
        slen = strlen(sym);
        if (slen > cap - 1U - off) {
            slen = cap - 1U - off;
        }
        memcpy(err + off, sym, slen);
        off += slen;
    }
    err[off] = '\0';
}

static uintptr_t sym_resolve_addr(uintptr_t load_bias, uint16_t st_shndx, uint64_t st_value)
{
    if (st_shndx == SHN_ABS) {
        return (uintptr_t)st_value;
    }
    return (uintptr_t)((uint64_t)load_bias + st_value);
}

static bool va_range_valid(
    const struct micros_dl_image_plan *plan, uint64_t va, uint64_t len, uint64_t *off_out
)
{
    uint64_t rel;

    if (va < plan->min_vaddr || va > plan->max_vaddr) {
        return false;
    }
    rel = va - plan->min_vaddr;
    if (len > plan->map_size || rel > plan->map_size - len) {
        return false;
    }
    if (off_out != NULL) {
        *off_out = rel;
    }
    return true;
}

static bool va_in_load_segment_with_prot(
    const struct micros_dl_image_plan *plan,
    uint64_t va,
    uint64_t len,
    uint32_t req_prot,
    uint64_t *off_out
)
{
    if (!va_range_valid(plan, va, len, off_out)) {
        return false;
    }
    for (size_t i = 0; i < plan->load_count; ++i) {
        const struct micros_dl_segment *seg = &plan->loads[i];
        uint64_t seg_start;
        uint64_t seg_end_raw;
        uint64_t seg_end;

        if ((seg->prot & req_prot) != req_prot) {
            continue;
        }
        seg_start = seg->vaddr & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);
        if (seg->mem_size > UINT64_MAX - seg->vaddr) {
            continue;
        }
        seg_end_raw = seg->vaddr + seg->mem_size;
        if (seg_end_raw > UINT64_MAX - ((uint64_t)MICROS_DL_PAGE_SIZE - 1U)) {
            continue;
        }
        seg_end = (seg_end_raw + (uint64_t)MICROS_DL_PAGE_SIZE - 1U)
            & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);
        if (va >= seg_start && len <= seg_end - seg_start && va - seg_start <= seg_end - seg_start - len) {
            return true;
        }
    }
    return false;
}

uint32_t micros_dl_elf_hash(const char *name)
{
    uint32_t h = 0;
    const unsigned char *p = (const unsigned char *)name;

    while (*p != '\0') {
        uint32_t g;

        h = (h << 4) + (uint32_t)(*p++);
        g = h & UINT32_C(0xf0000000);
        if (g != 0) {
            h ^= g >> 24;
        }
        h &= ~g;
    }
    return h;
}

uint32_t micros_dl_gnu_hash(const char *name)
{
    uint32_t h = UINT32_C(5381);
    const unsigned char *p = (const unsigned char *)name;

    while (*p != '\0') {
        h = (h << 5) + h + (uint32_t)(*p++);
    }
    return h;
}

struct dl_mem_reader {
    const uint8_t *bytes;
    size_t size;
};

static bool dl_mem_read_at(void *ctx, uint64_t offset, uint8_t *dst, size_t length)
{
    const struct dl_mem_reader *r = (const struct dl_mem_reader *)ctx;

    if (r == NULL || r->bytes == NULL || offset > r->size || length > r->size - offset) {
        return false;
    }
    if (length > 0U) {
        memcpy(dst, r->bytes + offset, length);
    }
    return true;
}

bool micros_dl_parse_elf_stream(
    size_t file_size,
    micros_dl_read_at_fn read_at,
    void *read_ctx,
    struct micros_dl_image_plan *plan,
    char *err,
    size_t err_cap
)
{
    uint8_t ehdr[ELF_EHDR_SIZE];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_flags;
    uint64_t e_phoff;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint64_t ph_bytes;
    uint64_t min_va = UINT64_MAX;
    uint64_t max_va = 0;

    if (read_at == NULL || plan == NULL || file_size < ELF_EHDR_SIZE) {
        set_err(err, err_cap, "ELF file truncated");
        return false;
    }
    memset(plan, 0, sizeof(*plan));
    if (!read_at(read_ctx, 0U, ehdr, ELF_EHDR_SIZE)) {
        set_err(err, err_cap, "I/O error reading ELF header");
        return false;
    }
    if (
        ehdr[0] != 0x7fU
        || ehdr[1] != (uint8_t)'E'
        || ehdr[2] != (uint8_t)'L'
        || ehdr[3] != (uint8_t)'F'
        || ehdr[4] != ELF_CLASS_64
        || ehdr[5] != ELF_DATA_2LSB
        || ehdr[6] != ELF_VERSION_CURRENT
    ) {
        set_err(err, err_cap, "not a little-endian ELF64 object");
        return false;
    }
    e_type = read_u16_le(ehdr + 16);
    e_machine = read_u16_le(ehdr + 18);
    e_version = read_u32_le(ehdr + 20);
    e_phoff = read_u64_le(ehdr + 32);
    e_flags = read_u32_le(ehdr + 48);
    plan->entry_vaddr = read_u64_le(ehdr + 24);
    e_phentsize = read_u16_le(ehdr + 54);
    e_phnum = read_u16_le(ehdr + 56);

    if (e_type != ELF_TYPE_DYN || e_machine != ELF_MACHINE_RISCV || e_version != ELF_VERSION_CURRENT) {
        set_err(err, err_cap, "unsupported ELF type or architecture");
        return false;
    }
    if ((e_flags & ~(uint32_t)ELF_FLAG_RISCV_RVC) != 0U) {
        set_err(err, err_cap, "incompatible RISC-V ABI flags (expected LP64 soft-float)");
        return false;
    }
    if (e_phentsize < ELF_PHDR_SIZE || e_phnum == 0 || e_phnum > 128U) {
        set_err(err, err_cap, "invalid ELF program header table");
        return false;
    }
    ph_bytes = (uint64_t)e_phentsize * (uint64_t)e_phnum;
    if (e_phoff > file_size || ph_bytes > file_size - e_phoff) {
        set_err(err, err_cap, "ELF program headers out of bounds");
        return false;
    }

    for (uint16_t i = 0; i < e_phnum; ++i) {
        uint8_t ph[ELF_PHDR_SIZE];
        uint64_t ph_off = e_phoff + (uint64_t)i * (uint64_t)e_phentsize;

        if (!read_at(read_ctx, ph_off, ph, ELF_PHDR_SIZE)) {
            set_err(err, err_cap, "I/O error reading ELF program header");
            return false;
        }
        uint32_t p_type = read_u32_le(ph + 0);
        uint32_t p_flags = read_u32_le(ph + 4);
        uint64_t p_offset = read_u64_le(ph + 8);
        uint64_t p_vaddr = read_u64_le(ph + 16);
        uint64_t p_filesz = read_u64_le(ph + 32);
        uint64_t p_memsz = read_u64_le(ph + 40);

        if (p_type == PT_LOAD) {
            uint64_t seg_start;
            uint64_t seg_end_raw;
            uint64_t seg_end;
            uint32_t prot = MICROS_DL_PROT_NONE;

            if (p_filesz > p_memsz) {
                set_err(err, err_cap, "PT_LOAD filesz exceeds memsz");
                return false;
            }
            if (p_memsz == 0) {
                continue;
            }
            if (plan->load_count >= MICROS_DL_MAX_LOAD_SEGMENTS) {
                set_err(err, err_cap, "too many PT_LOAD segments");
                return false;
            }
            if (p_offset > file_size || p_filesz > file_size - p_offset) {
                set_err(err, err_cap, "PT_LOAD segment out of file bounds");
                return false;
            }
            if ((p_vaddr & ((uint64_t)MICROS_DL_PAGE_SIZE - 1U))
                != (p_offset & ((uint64_t)MICROS_DL_PAGE_SIZE - 1U))) {
                set_err(err, err_cap, "PT_LOAD vaddr/offset misaligned");
                return false;
            }
            if ((p_flags & PF_W) != 0 && (p_flags & PF_X) != 0) {
                set_err(err, err_cap, "W^X violation: writable and executable PT_LOAD");
                return false;
            }
            if ((p_flags & PF_R) != 0) {
                prot |= MICROS_DL_PROT_READ;
            }
            if ((p_flags & PF_W) != 0) {
                prot |= MICROS_DL_PROT_WRITE | MICROS_DL_PROT_READ;
            }
            if ((p_flags & PF_X) != 0) {
                prot |= MICROS_DL_PROT_EXEC | MICROS_DL_PROT_READ;
            }
            if (p_memsz > UINT64_MAX - p_vaddr) {
                set_err(err, err_cap, "PT_LOAD virtual address overflow");
                return false;
            }
            seg_start = p_vaddr & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);
            seg_end_raw = p_vaddr + p_memsz;
            if (seg_end_raw > UINT64_MAX - ((uint64_t)MICROS_DL_PAGE_SIZE - 1U)) {
                set_err(err, err_cap, "PT_LOAD alignment overflow");
                return false;
            }
            seg_end = (seg_end_raw + (uint64_t)MICROS_DL_PAGE_SIZE - 1U)
                & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);

            /* Reject any overlapping PT_LOAD page ranges. */
            for (size_t j = 0; j < plan->load_count; ++j) {
                uint64_t o_start = plan->loads[j].vaddr & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);
                uint64_t o_end = (plan->loads[j].vaddr + plan->loads[j].mem_size
                                  + (uint64_t)MICROS_DL_PAGE_SIZE - 1U)
                    & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);

                if (seg_start < o_end && o_start < seg_end) {
                    set_err(err, err_cap, "overlapping PT_LOAD page ranges");
                    return false;
                }
            }
            if (seg_start < min_va) {
                min_va = seg_start;
            }
            if (seg_end > max_va) {
                max_va = seg_end;
            }
            plan->loads[plan->load_count++] = (struct micros_dl_segment){
                .vaddr = p_vaddr,
                .file_offset = p_offset,
                .file_size = p_filesz,
                .mem_size = p_memsz,
                .prot = prot,
            };
        } else if (p_type == PT_DYNAMIC) {
            if (plan->has_dynamic) {
                set_err(err, err_cap, "duplicate PT_DYNAMIC segment");
                return false;
            }
            plan->has_dynamic = true;
            plan->dynamic_vaddr = p_vaddr;
            plan->dynamic_size = p_memsz;
        } else if (p_type == PT_INTERP) {
            uint8_t interp_buf[sizeof(plan->interp_path)];

            if (plan->has_interp) {
                set_err(err, err_cap, "duplicate PT_INTERP segment");
                return false;
            }
            if (p_filesz < 2U || p_filesz > sizeof(plan->interp_path)
                || p_offset > file_size || p_filesz > file_size - p_offset) {
                set_err(err, err_cap, "invalid PT_INTERP segment");
                return false;
            }
            if (!read_at(read_ctx, p_offset, interp_buf, (size_t)p_filesz)) {
                set_err(err, err_cap, "I/O error reading PT_INTERP segment");
                return false;
            }
            if (interp_buf[0] != '/' || interp_buf[p_filesz - 1U] != '\0') {
                set_err(err, err_cap, "invalid PT_INTERP segment");
                return false;
            }
            for (size_t k = 0; k + 1U < (size_t)p_filesz; ++k) {
                if (interp_buf[k] == '\0') {
                    set_err(err, err_cap, "embedded NUL in PT_INTERP");
                    return false;
                }
                plan->interp_path[k] = (char)interp_buf[k];
            }
            plan->interp_path[p_filesz - 1U] = '\0';
            plan->has_interp = true;
        } else if (p_type == PT_GNU_RELRO) {
            if (plan->has_relro) {
                set_err(err, err_cap, "duplicate PT_GNU_RELRO segment");
                return false;
            }
            if (p_memsz > 0) {
                if (p_memsz > UINT64_MAX - p_vaddr) {
                    set_err(err, err_cap, "PT_GNU_RELRO overflow");
                    return false;
                }
                plan->has_relro = true;
                plan->relro_vaddr = p_vaddr;
                plan->relro_size = p_memsz;
            }
        }
    }

    if (plan->load_count == 0 || min_va >= max_va) {
        set_err(err, err_cap, "ELF has no PT_LOAD segments");
        return false;
    }
    if (max_va - min_va > (uint64_t)MICROS_DL_MAX_IMAGE_SIZE) {
        set_err(err, err_cap, "shared object exceeds maximum image size");
        return false;
    }
    plan->min_vaddr = min_va;
    plan->max_vaddr = max_va;
    plan->map_size = max_va - min_va;

    if (plan->has_dynamic
        && !va_in_load_segment_with_prot(
            plan, plan->dynamic_vaddr, plan->dynamic_size, MICROS_DL_PROT_READ, NULL
        )) {
        set_err(err, err_cap, "PT_DYNAMIC outside readable PT_LOAD segment");
        return false;
    }
    if (plan->has_relro && !va_range_valid(plan, plan->relro_vaddr, plan->relro_size, NULL)) {
        set_err(err, err_cap, "PT_GNU_RELRO outside mapped image");
        return false;
    }
    return true;
}

bool micros_dl_parse_elf(
    const uint8_t *file_bytes,
    size_t file_size,
    struct micros_dl_image_plan *plan,
    char *err,
    size_t err_cap
)
{
    struct dl_mem_reader reader = {file_bytes, file_size};

    if (file_bytes == NULL) {
        set_err(err, err_cap, "ELF file truncated");
        return false;
    }
    return micros_dl_parse_elf_stream(file_size, dl_mem_read_at, &reader, plan, err, err_cap);
}

bool micros_dl_load_segments_stream(
    size_t file_size,
    micros_dl_read_at_fn read_at,
    void *read_ctx,
    const struct micros_dl_image_plan *plan,
    uint8_t *mapped,
    size_t mapped_size,
    bool mapped_is_zeroed,
    char *err,
    size_t err_cap
)
{
    if (read_at == NULL || plan == NULL || mapped == NULL || mapped_size < plan->map_size) {
        set_err(err, err_cap, "invalid segment mapping buffer");
        return false;
    }
    if (!mapped_is_zeroed) {
        memset(mapped, 0, (size_t)plan->map_size);
    }
    for (size_t i = 0; i < plan->load_count; ++i) {
        const struct micros_dl_segment *seg = &plan->loads[i];
        uint64_t dst_off = 0;

        if (!va_range_valid(plan, seg->vaddr, seg->mem_size, &dst_off)) {
            set_err(err, err_cap, "PT_LOAD segment destination out of range");
            return false;
        }
        if (seg->file_offset > file_size || seg->file_size > file_size - seg->file_offset) {
            set_err(err, err_cap, "PT_LOAD segment source out of range");
            return false;
        }
        if (seg->file_size > 0
            && !read_at(read_ctx, seg->file_offset, mapped + dst_off, (size_t)seg->file_size)) {
            set_err(err, err_cap, "I/O error streaming PT_LOAD segment");
            return false;
        }
    }
    return true;
}

bool micros_dl_load_segments(
    const uint8_t *file_bytes,
    size_t file_size,
    const struct micros_dl_image_plan *plan,
    uint8_t *mapped,
    size_t mapped_size,
    char *err,
    size_t err_cap
)
{
    struct dl_mem_reader reader = {file_bytes, file_size};

    if (file_bytes == NULL) {
        set_err(err, err_cap, "invalid segment mapping buffer");
        return false;
    }
    return micros_dl_load_segments_stream(
        file_size, dl_mem_read_at, &reader, plan, mapped, mapped_size, false, err, err_cap
    );
}

static bool derive_gnu_hash_sym_count(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    uint64_t gnu_hash_va,
    uint32_t *sym_count_out
)
{
    uint64_t off = 0;
    uint32_t nbuckets;
    uint32_t symoffset;
    uint32_t bloom_size;
    uint32_t bloom_shift;
    uint64_t header_bytes;
    uint64_t buckets_off;
    uint64_t chains_off;
    uint32_t max_sym = 0;

    if (!va_in_load_segment_with_prot(plan, gnu_hash_va, 16U, MICROS_DL_PROT_READ, &off)) {
        return false;
    }
    nbuckets = read_u32_le(mapped + off + 0);
    symoffset = read_u32_le(mapped + off + 4);
    bloom_size = read_u32_le(mapped + off + 8);
    bloom_shift = read_u32_le(mapped + off + 12);
    if (
        nbuckets == 0 || nbuckets > MICROS_DL_MAX_HASH_STEPS
        || symoffset >= MICROS_DL_MAX_HASH_STEPS
        || bloom_size == 0 || bloom_size > 4096U
        || bloom_shift >= 32U
    ) {
        return false;
    }
    header_bytes = 16U + (uint64_t)bloom_size * 8U + (uint64_t)nbuckets * 4U;
    if (!va_in_load_segment_with_prot(plan, gnu_hash_va, header_bytes, MICROS_DL_PROT_READ, &off)) {
        return false;
    }
    buckets_off = off + 16U + (uint64_t)bloom_size * 8U;
    chains_off = buckets_off + (uint64_t)nbuckets * 4U;

    for (uint32_t i = 0; i < nbuckets; ++i) {
        uint32_t b = read_u32_le(mapped + buckets_off + (uint64_t)i * 4U);

        if (b >= MICROS_DL_MAX_HASH_STEPS) {
            return false;
        }
        if (b > max_sym) {
            max_sym = b;
        }
    }
    if (max_sym < symoffset) {
        *sym_count_out = symoffset;
        return true;
    }
    for (uint32_t steps = 0; steps < MICROS_DL_MAX_HASH_STEPS; ++steps) {
        uint64_t c_idx;
        uint64_t c_va;
        uint64_t c_off = 0;
        uint32_t val;

        if (max_sym >= MICROS_DL_MAX_HASH_STEPS) {
            return false;
        }
        c_idx = (uint64_t)(max_sym - symoffset);
        c_va = plan->min_vaddr + chains_off + c_idx * 4U;
        if (!va_in_load_segment_with_prot(plan, c_va, 4U, MICROS_DL_PROT_READ, &c_off)) {
            return false;
        }
        val = read_u32_le(mapped + c_off);
        if ((val & 1U) != 0) {
            *sym_count_out = max_sym + 1U;
            return true;
        }
        ++max_sym;
    }
    return false;
}

bool micros_dl_parse_dynamic(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    struct micros_dl_dynamic_info *dyn,
    char *err,
    size_t err_cap
)
{
    uint64_t dyn_off = 0;
    size_t max_entries;
    uint64_t relsz = 0;
    uint64_t relrsz = 0;
    bool has_rel = false;
    bool has_relr = false;

    if (mapped == NULL || plan == NULL || dyn == NULL) {
        set_err(err, err_cap, "invalid dynamic parse arguments");
        return false;
    }
    memset(dyn, 0, sizeof(*dyn));
    if (!plan->has_dynamic) {
        return true;
    }
    if (!va_in_load_segment_with_prot(
            plan, plan->dynamic_vaddr, plan->dynamic_size, MICROS_DL_PROT_READ, &dyn_off
        )) {
        set_err(err, err_cap, "PT_DYNAMIC out of readable segment");
        return false;
    }
    max_entries = (size_t)(plan->dynamic_size / ELF_DYN_SIZE);
    for (size_t i = 0; i < max_entries; ++i) {
        const uint8_t *ent = mapped + dyn_off + i * ELF_DYN_SIZE;
        uint64_t tag = read_u64_le(ent);
        uint64_t val = read_u64_le(ent + 8);

        if (tag == DT_NULL) {
            break;
        }
        switch (tag) {
        case DT_NEEDED:
            if (dyn->needed_count >= MICROS_DL_MAX_NEEDED) {
                set_err(err, err_cap, "too many DT_NEEDED entries");
                return false;
            }
            dyn->needed_offs[dyn->needed_count++] = val;
            break;
        case DT_SYMTAB:
            dyn->has_symtab = true;
            dyn->symtab_va = val;
            break;
        case DT_SYMENT:
            dyn->syment = val;
            break;
        case DT_STRTAB:
            dyn->has_strtab = true;
            dyn->strtab_va = val;
            break;
        case DT_STRSZ:
            dyn->strsz = val;
            break;
        case DT_HASH:
            dyn->has_hash = true;
            dyn->hash_va = val;
            break;
        case DT_GNU_HASH:
            dyn->has_gnu_hash = true;
            dyn->gnu_hash_va = val;
            break;
        case DT_RELA:
            dyn->has_rela = true;
            dyn->rela_va = val;
            break;
        case DT_RELASZ:
            dyn->relasz = val;
            break;
        case DT_RELAENT:
            dyn->relaent = val;
            break;
        case DT_REL:
            has_rel = true;
            break;
        case DT_RELSZ:
            relsz = val;
            break;
        case DT_RELR:
            has_relr = true;
            break;
        case DT_RELRSZ:
            relrsz = val;
            break;
        case DT_JMPREL:
            dyn->has_jmprel = true;
            dyn->jmprel_va = val;
            break;
        case DT_PLTRELSZ:
            dyn->pltrelsz = val;
            break;
        case DT_PLTREL:
            dyn->pltrel_type = val;
            break;
        case DT_INIT:
            if (val != 0) {
                dyn->has_init = true;
                dyn->init_va = val;
            }
            break;
        case DT_FINI:
            if (val != 0) {
                dyn->has_fini = true;
                dyn->fini_va = val;
            }
            break;
        case DT_INIT_ARRAY:
            dyn->has_init_array = true;
            dyn->init_array_va = val;
            break;
        case DT_INIT_ARRAYSZ:
            dyn->init_arraysz = val;
            break;
        case DT_FINI_ARRAY:
            dyn->has_fini_array = true;
            dyn->fini_array_va = val;
            break;
        case DT_FINI_ARRAYSZ:
            dyn->fini_arraysz = val;
            break;
        case DT_SONAME:
            dyn->has_soname = true;
            dyn->soname_off = val;
            break;
        case DT_RPATH:
            dyn->has_rpath = true;
            dyn->rpath_off = val;
            break;
        case DT_RUNPATH:
            dyn->has_runpath = true;
            dyn->runpath_off = val;
            break;
        case DT_SYMBOLIC:
            dyn->symbolic = true;
            break;
        case DT_BIND_NOW:
            dyn->bind_now = true;
            break;
        case DT_FLAGS:
            if ((val & DF_SYMBOLIC) != 0) {
                dyn->symbolic = true;
            }
            if ((val & DF_BIND_NOW) != 0) {
                dyn->bind_now = true;
            }
            break;
        case DT_FLAGS_1:
            if ((val & DF_1_NOW) != 0) {
                dyn->bind_now = true;
            }
            if ((val & DF_1_PIE) != 0) {
                dyn->is_pie = true;
            }
            break;
        default:
            break;
        }
    }

    if ((has_rel && relsz > 0) || (has_relr && relrsz > 0)) {
        set_err(err, err_cap, "unsupported DT_REL or DT_RELR relocation format");
        return false;
    }

    if (dyn->has_strtab) {
        if (!va_in_load_segment_with_prot(plan, dyn->strtab_va, dyn->strsz, MICROS_DL_PROT_READ, NULL)) {
            set_err(err, err_cap, "DT_STRTAB out of readable segment");
            return false;
        }
    }
    if (dyn->has_symtab) {
        if (dyn->syment != 0 && dyn->syment != ELF_SYM_SIZE) {
            set_err(err, err_cap, "unsupported DT_SYMENT size");
            return false;
        }
        if (!va_in_load_segment_with_prot(plan, dyn->symtab_va, 0, MICROS_DL_PROT_READ, NULL)) {
            set_err(err, err_cap, "DT_SYMTAB out of readable segment");
            return false;
        }
    }
    if (dyn->has_hash) {
        uint64_t h_off = 0;
        uint32_t nbucket;
        uint32_t nchain;
        uint64_t total_hash_bytes;

        if (!va_in_load_segment_with_prot(plan, dyn->hash_va, 8U, MICROS_DL_PROT_READ, &h_off)) {
            set_err(err, err_cap, "DT_HASH header out of readable segment");
            return false;
        }
        nbucket = read_u32_le(mapped + h_off);
        nchain = read_u32_le(mapped + h_off + 4);
        if (nbucket == 0 || nbucket > MICROS_DL_MAX_HASH_STEPS || nchain > MICROS_DL_MAX_HASH_STEPS) {
            set_err(err, err_cap, "DT_HASH dimensions invalid");
            return false;
        }
        total_hash_bytes = 8U + ((uint64_t)nbucket + (uint64_t)nchain) * 4U;
        if (!va_in_load_segment_with_prot(plan, dyn->hash_va, total_hash_bytes, MICROS_DL_PROT_READ, NULL)) {
            set_err(err, err_cap, "DT_HASH table out of readable segment");
            return false;
        }
        dyn->sym_count = nchain;
    }
    if (dyn->has_gnu_hash) {
        uint32_t gnu_count = 0;

        if (!derive_gnu_hash_sym_count(mapped, plan, dyn->gnu_hash_va, &gnu_count)) {
            set_err(err, err_cap, "DT_GNU_HASH invalid or out of readable segment");
            return false;
        }
        if (gnu_count > dyn->sym_count) {
            dyn->sym_count = gnu_count;
        }
    }
    if (dyn->has_symtab && dyn->sym_count > 0) {
        uint64_t sym_bytes = (uint64_t)dyn->sym_count * ELF_SYM_SIZE;

        if (!va_in_load_segment_with_prot(plan, dyn->symtab_va, sym_bytes, MICROS_DL_PROT_READ, NULL)) {
            set_err(err, err_cap, "DT_SYMTAB exceeds readable segment");
            return false;
        }
    }
    if (dyn->has_rela && dyn->relasz > 0) {
        if ((dyn->relaent != 0 && dyn->relaent != ELF_RELA_SIZE)
            || (dyn->relasz % ELF_RELA_SIZE) != 0
            || !va_in_load_segment_with_prot(plan, dyn->rela_va, dyn->relasz, MICROS_DL_PROT_READ, NULL)) {
            set_err(err, err_cap, "DT_RELA invalid or out of readable segment");
            return false;
        }
    }
    if (dyn->has_jmprel && dyn->pltrelsz > 0) {
        if (dyn->pltrel_type != DT_RELA
            || (dyn->pltrelsz % ELF_RELA_SIZE) != 0
            || !va_in_load_segment_with_prot(plan, dyn->jmprel_va, dyn->pltrelsz, MICROS_DL_PROT_READ, NULL)) {
            set_err(err, err_cap, "DT_JMPREL invalid or out of readable segment");
            return false;
        }
    }
    if (dyn->has_init
        && !va_in_load_segment_with_prot(plan, dyn->init_va, 2U, MICROS_DL_PROT_EXEC, NULL)) {
        set_err(err, err_cap, "DT_INIT out of executable segment");
        return false;
    }
    if (dyn->has_fini
        && !va_in_load_segment_with_prot(plan, dyn->fini_va, 2U, MICROS_DL_PROT_EXEC, NULL)) {
        set_err(err, err_cap, "DT_FINI out of executable segment");
        return false;
    }
    if (dyn->has_init_array && dyn->init_arraysz > 0) {
        if ((dyn->init_arraysz % 8U) != 0
            || !va_in_load_segment_with_prot(
                plan, dyn->init_array_va, dyn->init_arraysz, MICROS_DL_PROT_READ, NULL
            )) {
            set_err(err, err_cap, "DT_INIT_ARRAY invalid or out of readable segment");
            return false;
        }
    }
    if (dyn->has_fini_array && dyn->fini_arraysz > 0) {
        if ((dyn->fini_arraysz % 8U) != 0
            || !va_in_load_segment_with_prot(
                plan, dyn->fini_array_va, dyn->fini_arraysz, MICROS_DL_PROT_READ, NULL
            )) {
            set_err(err, err_cap, "DT_FINI_ARRAY invalid or out of readable segment");
            return false;
        }
    }
    return true;
}

const char *micros_dl_dyn_string(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uint64_t offset
)
{
    uint64_t base_off = 0;
    const char *str;
    size_t max_len;

    if (mapped == NULL || plan == NULL || dyn == NULL || !dyn->has_strtab || offset >= dyn->strsz) {
        return NULL;
    }
    if (!va_in_load_segment_with_prot(plan, dyn->strtab_va, dyn->strsz, MICROS_DL_PROT_READ, &base_off)) {
        return NULL;
    }
    str = (const char *)(mapped + base_off + offset);
    max_len = (size_t)(dyn->strsz - offset);
    if (memchr(str, '\0', max_len) == NULL) {
        return NULL;
    }
    return str;
}

static bool symbol_matches_index(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    uint32_t sym_idx,
    const char *name,
    uintptr_t *addr_out,
    uint64_t *size_out,
    uint8_t *bind_out
)
{
    uint64_t sym_off = 0;
    const uint8_t *sym;
    uint32_t st_name;
    uint8_t st_info;
    uint8_t st_other;
    uint8_t bind;
    uint8_t vis;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
    const char *cand;

    if (sym_idx >= dyn->sym_count) {
        return false;
    }
    if (!va_in_load_segment_with_prot(
            plan, dyn->symtab_va + (uint64_t)sym_idx * ELF_SYM_SIZE, ELF_SYM_SIZE, MICROS_DL_PROT_READ, &sym_off
        )) {
        return false;
    }
    sym = mapped + sym_off;
    st_name = read_u32_le(sym + 0);
    st_info = sym[4];
    st_other = sym[5];
    st_shndx = read_u16_le(sym + 6);
    st_value = read_u64_le(sym + 8);
    st_size = read_u64_le(sym + 16);
    bind = (uint8_t)(st_info >> 4);
    vis = (uint8_t)(st_other & 0x3U);

    if (
        st_shndx == SHN_UNDEF
        || (bind != MICROS_DL_STB_GLOBAL && bind != MICROS_DL_STB_WEAK)
        || vis == STV_HIDDEN
        || vis == STV_INTERNAL
    ) {
        return false;
    }
    cand = micros_dl_dyn_string(mapped, plan, dyn, st_name);
    if (cand == NULL || strcmp(cand, name) != 0) {
        return false;
    }
    if (addr_out != NULL) {
        *addr_out = sym_resolve_addr(load_bias, st_shndx, st_value);
    }
    if (size_out != NULL) {
        *size_out = st_size;
    }
    if (bind_out != NULL) {
        *bind_out = bind;
    }
    return true;
}

bool micros_dl_lookup_symbol(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    const char *name,
    uintptr_t *addr_out,
    uint64_t *size_out,
    uint8_t *bind_out
)
{
    if (mapped == NULL || plan == NULL || dyn == NULL || name == NULL || !dyn->has_symtab || !dyn->has_strtab) {
        return false;
    }

    if (dyn->has_gnu_hash) {
        uint64_t off = 0;
        uint32_t nbuckets;
        uint32_t symoffset;
        uint32_t bloom_size;
        uint32_t bloom_shift;
        uint32_t h;
        uint64_t bloom_word;
        uint64_t mask;
        uint64_t buckets_off;
        uint64_t chains_off;
        uint32_t idx;

        if (!va_in_load_segment_with_prot(plan, dyn->gnu_hash_va, 16U, MICROS_DL_PROT_READ, &off)) {
            return false;
        }
        nbuckets = read_u32_le(mapped + off + 0);
        symoffset = read_u32_le(mapped + off + 4);
        bloom_size = read_u32_le(mapped + off + 8);
        bloom_shift = read_u32_le(mapped + off + 12);
        if (
            nbuckets == 0 || nbuckets > MICROS_DL_MAX_HASH_STEPS
            || symoffset >= MICROS_DL_MAX_HASH_STEPS
            || bloom_size == 0 || bloom_size > 4096U
            || bloom_shift >= 32U
            || !va_in_load_segment_with_prot(
                plan,
                dyn->gnu_hash_va,
                16U + (uint64_t)bloom_size * 8U + (uint64_t)nbuckets * 4U,
                MICROS_DL_PROT_READ,
                &off
            )
        ) {
            return false;
        }
        h = micros_dl_gnu_hash(name);
        bloom_word = read_u64_le(mapped + off + 16U + (uint64_t)((h / 64U) % bloom_size) * 8U);
        mask = (UINT64_C(1) << (h & 63U)) | (UINT64_C(1) << (((uint64_t)h >> bloom_shift) & 63U));
        if ((bloom_word & mask) != mask) {
            return false;
        }
        buckets_off = off + 16U + (uint64_t)bloom_size * 8U;
        chains_off = buckets_off + (uint64_t)nbuckets * 4U;
        idx = read_u32_le(mapped + buckets_off + (uint64_t)(h % nbuckets) * 4U);
        if (idx < symoffset || idx >= dyn->sym_count) {
            return false;
        }
        for (uint32_t steps = 0; steps < MICROS_DL_MAX_HASH_STEPS && idx < dyn->sym_count; ++steps) {
            uint64_t c_va = plan->min_vaddr + chains_off + (uint64_t)(idx - symoffset) * 4U;
            uint64_t c_off = 0;
            uint32_t chain_val;

            if (!va_in_load_segment_with_prot(plan, c_va, 4U, MICROS_DL_PROT_READ, &c_off)) {
                return false;
            }
            chain_val = read_u32_le(mapped + c_off);
            if (((chain_val ^ h) & ~UINT32_C(1)) == 0) {
                if (symbol_matches_index(mapped, plan, dyn, load_bias, idx, name, addr_out, size_out, bind_out)) {
                    return true;
                }
            }
            if ((chain_val & 1U) != 0) {
                return false;
            }
            ++idx;
        }
        return false;
    }

    if (dyn->has_hash) {
        uint64_t off = 0;
        uint32_t nbucket;
        uint32_t nchain;
        uint32_t h;
        uint32_t idx;

        if (!va_in_load_segment_with_prot(plan, dyn->hash_va, 8U, MICROS_DL_PROT_READ, &off)) {
            return false;
        }
        nbucket = read_u32_le(mapped + off);
        nchain = read_u32_le(mapped + off + 4);
        if (nbucket == 0 || nbucket > MICROS_DL_MAX_HASH_STEPS || nchain > MICROS_DL_MAX_HASH_STEPS
            || !va_in_load_segment_with_prot(
                plan, dyn->hash_va, 8U + ((uint64_t)nbucket + (uint64_t)nchain) * 4U, MICROS_DL_PROT_READ, &off
            )) {
            return false;
        }
        h = micros_dl_elf_hash(name);
        idx = read_u32_le(mapped + off + 8U + (uint64_t)(h % nbucket) * 4U);
        for (uint32_t steps = 0; steps < nchain && idx != 0; ++steps) {
            if (idx >= nchain) {
                return false;
            }
            if (symbol_matches_index(mapped, plan, dyn, load_bias, idx, name, addr_out, size_out, bind_out)) {
                return true;
            }
            idx = read_u32_le(mapped + off + 8U + (uint64_t)(nbucket + idx) * 4U);
        }
        return false;
    }

    return false;
}

bool micros_dl_lookup_addr(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    uintptr_t target_addr,
    const char **name_out,
    uintptr_t *addr_out
)
{
    bool found = false;
    const char *best_name = NULL;
    uintptr_t best_addr = 0;
    uint8_t best_bind = MICROS_DL_STB_WEAK;
    uint64_t best_size = 0;

    if (mapped == NULL || plan == NULL || dyn == NULL || !dyn->has_symtab || !dyn->has_strtab) {
        return false;
    }
    for (uint32_t idx = 1U; idx < dyn->sym_count; ++idx) {
        uint64_t sym_off = 0;
        const uint8_t *sym;
        uint32_t st_name;
        uint8_t bind;
        uint8_t vis;
        uint16_t st_shndx;
        uint64_t st_value;
        uint64_t st_size;
        uintptr_t saddr;
        const char *sname;

        if (!va_in_load_segment_with_prot(
                plan, dyn->symtab_va + (uint64_t)idx * ELF_SYM_SIZE, ELF_SYM_SIZE,
                MICROS_DL_PROT_READ, &sym_off
            )) {
            break;
        }
        sym = mapped + sym_off;
        st_name = read_u32_le(sym + 0);
        bind = (uint8_t)(sym[4] >> 4);
        vis = (uint8_t)(sym[5] & 0x3U);
        st_shndx = read_u16_le(sym + 6);
        st_value = read_u64_le(sym + 8);
        st_size = read_u64_le(sym + 16);
        {
            uint8_t type = (uint8_t)(sym[4] & 0xfU);

            if (st_name == 0 || st_shndx == SHN_UNDEF || st_shndx >= 0xff00U
                || type == 3U || type == 4U || type == 6U
                || (bind != MICROS_DL_STB_GLOBAL && bind != MICROS_DL_STB_WEAK)
                || vis == STV_HIDDEN || vis == STV_INTERNAL
                || !va_range_valid(plan, st_value, st_size > 0 ? st_size : 1U, NULL)) {
                continue;
            }
        }
        saddr = sym_resolve_addr(load_bias, st_shndx, st_value);
        if (target_addr < saddr) {
            continue;
        }
        if (st_size > 0) {
            if ((uint64_t)(target_addr - saddr) >= st_size) {
                continue;
            }
        } else if (target_addr != saddr) {
            continue;
        }
        sname = micros_dl_dyn_string(mapped, plan, dyn, st_name);
        if (sname == NULL || sname[0] == '\0') {
            continue;
        }
        if (!found || saddr > best_addr
            || (saddr == best_addr && bind == MICROS_DL_STB_GLOBAL && best_bind != MICROS_DL_STB_GLOBAL)
            || (saddr == best_addr && bind == best_bind && st_size > best_size)) {
            found = true;
            best_name = sname;
            best_addr = saddr;
            best_bind = bind;
            best_size = st_size;
        }
    }
    if (!found) {
        return false;
    }
    if (name_out != NULL) {
        *name_out = best_name;
    }
    if (addr_out != NULL) {
        *addr_out = best_addr;
    }
    return true;
}

static bool apply_rela_table(
    uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    uint64_t table_va,
    uint64_t table_sz,
    micros_dl_resolve_fn resolver,
    void *resolver_ctx,
    char *err,
    size_t err_cap
)
{
    uint64_t tab_off = 0;
    size_t count = (size_t)(table_sz / ELF_RELA_SIZE);

    if (count == 0) {
        return true;
    }
    if (!va_in_load_segment_with_prot(plan, table_va, table_sz, MICROS_DL_PROT_READ, &tab_off)) {
        set_err(err, err_cap, "relocation table out of readable segment");
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *rel = mapped + tab_off + i * ELF_RELA_SIZE;
        uint64_t r_offset = read_u64_le(rel + 0);
        uint64_t r_info = read_u64_le(rel + 8);
        int64_t r_addend = read_i64_le(rel + 16);
        uint32_t r_type = (uint32_t)(r_info & UINT64_C(0xffffffff));
        uint32_t r_sym = (uint32_t)(r_info >> 32);
        uint64_t dst_off = 0;

        if (r_type == R_RISCV_NONE) {
            continue;
        }
        if (r_type == R_RISCV_RELATIVE) {
            if (!va_in_load_segment_with_prot(plan, r_offset, 8U, MICROS_DL_PROT_WRITE, &dst_off)) {
                set_err(err, err_cap, "R_RISCV_RELATIVE target out of writable segment");
                return false;
            }
            write_u64_le(mapped + dst_off, (uint64_t)load_bias + (uint64_t)r_addend);
            continue;
        }
        if (r_type != R_RISCV_64 && r_type != R_RISCV_JUMP_SLOT && r_type != R_RISCV_COPY) {
            set_err(err, err_cap, "unsupported RISC-V relocation type");
            return false;
        }
        if (r_type == R_RISCV_COPY && r_sym == 0) {
            set_err(err, err_cap, "R_RISCV_COPY requires a non-zero symbol index");
            return false;
        }

        uintptr_t sym_addr = 0;
        uint64_t sym_size = 0;

        if (r_sym != 0) {
            uint64_t sym_off = 0;
            const uint8_t *sym;
            uint32_t st_name;
            uint8_t st_info;
            uint8_t st_other;
            uint8_t bind;
            uint8_t vis;
            uint16_t st_shndx;
            uint64_t st_value;
            uint64_t st_size;
            const char *sym_name;

            if (!dyn->has_symtab || r_sym >= dyn->sym_count
                || !va_in_load_segment_with_prot(
                    plan, dyn->symtab_va + (uint64_t)r_sym * ELF_SYM_SIZE, ELF_SYM_SIZE, MICROS_DL_PROT_READ, &sym_off
                )) {
                set_err(err, err_cap, "relocation symbol index out of bounds");
                return false;
            }
            sym = mapped + sym_off;
            st_name = read_u32_le(sym + 0);
            st_info = sym[4];
            st_other = sym[5];
            st_shndx = read_u16_le(sym + 6);
            st_value = read_u64_le(sym + 8);
            st_size = read_u64_le(sym + 16);
            bind = (uint8_t)(st_info >> 4);
            vis = (uint8_t)(st_other & 0x3U);

            if (bind == MICROS_DL_STB_LOCAL && st_shndx == SHN_UNDEF) {
                set_err(err, err_cap, "undefined local symbol in relocation");
                return false;
            }
            if (r_type != R_RISCV_COPY && st_shndx != SHN_UNDEF
                && (bind == MICROS_DL_STB_LOCAL || vis == STV_HIDDEN || vis == STV_INTERNAL || vis == STV_PROTECTED)) {
                sym_addr = sym_resolve_addr(load_bias, st_shndx, st_value);
                sym_size = st_size;
            } else {
                bool found = false;

                sym_name = micros_dl_dyn_string(mapped, plan, dyn, st_name);
                if (sym_name == NULL) {
                    set_err(err, err_cap, "relocation symbol name out of bounds");
                    return false;
                }
                if (dyn->symbolic && st_shndx != SHN_UNDEF && r_type != R_RISCV_COPY) {
                    sym_addr = sym_resolve_addr(load_bias, st_shndx, st_value);
                    sym_size = st_size;
                    found = true;
                } else if (resolver != NULL) {
                    found = resolver(resolver_ctx, sym_name, r_type == R_RISCV_COPY, &sym_addr, &sym_size);
                }
                if (!found) {
                    if (st_shndx != SHN_UNDEF && r_type != R_RISCV_COPY) {
                        sym_addr = sym_resolve_addr(load_bias, st_shndx, st_value);
                        sym_size = st_size;
                    } else if (bind == MICROS_DL_STB_WEAK && r_type != R_RISCV_COPY) {
                        sym_addr = 0;
                        sym_size = 0;
                    } else {
                        set_err_sym(err, err_cap, "undefined symbol: ", sym_name);
                        return false;
                    }
                }
            }
            if (r_type == R_RISCV_COPY) {
                uint64_t copy_len = st_size;

                if (copy_len > 0) {
                    if (sym_addr == 0 || sym_size < copy_len
                        || !va_in_load_segment_with_prot(plan, r_offset, copy_len, MICROS_DL_PROT_WRITE, &dst_off)) {
                        set_err(err, err_cap, "R_RISCV_COPY source size or destination invalid");
                        return false;
                    }
                    memmove(mapped + dst_off, (const void *)sym_addr, (size_t)copy_len);
                }
                continue;
            }
        }

        if (!va_in_load_segment_with_prot(plan, r_offset, 8U, MICROS_DL_PROT_WRITE, &dst_off)) {
            set_err(err, err_cap, "relocation target out of writable segment");
            return false;
        }
        write_u64_le(mapped + dst_off, (uint64_t)sym_addr + (uint64_t)r_addend);
    }
    return true;
}

bool micros_dl_apply_relocations(
    uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    micros_dl_resolve_fn resolver,
    void *resolver_ctx,
    char *err,
    size_t err_cap
)
{
    if (mapped == NULL || plan == NULL || dyn == NULL) {
        set_err(err, err_cap, "invalid relocation arguments");
        return false;
    }
    if (dyn->has_rela && dyn->relasz > 0) {
        if (!apply_rela_table(
                mapped, plan, dyn, load_bias, dyn->rela_va, dyn->relasz,
                resolver, resolver_ctx, err, err_cap
            )) {
            return false;
        }
    }
    if (dyn->has_jmprel && dyn->pltrelsz > 0) {
        if (!apply_rela_table(
                mapped, plan, dyn, load_bias, dyn->jmprel_va, dyn->pltrelsz,
                resolver, resolver_ctx, err, err_cap
            )) {
            return false;
        }
    }
    return true;
}

static uint32_t page_final_prot(const struct micros_dl_image_plan *plan, uint64_t page_va)
{
    uint32_t prot = MICROS_DL_PROT_NONE;
    uint64_t page_end = page_va + (uint64_t)MICROS_DL_PAGE_SIZE;

    for (size_t i = 0; i < plan->load_count; ++i) {
        const struct micros_dl_segment *seg = &plan->loads[i];
        uint64_t s_start = seg->vaddr & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);
        uint64_t s_end = (seg->vaddr + seg->mem_size + (uint64_t)MICROS_DL_PAGE_SIZE - 1U)
            & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);

        if (page_va >= s_start && page_end <= s_end) {
            prot = seg->prot;
            break;
        }
    }
    if (plan->has_relro && (prot & MICROS_DL_PROT_WRITE) != 0) {
        uint64_t r_start = plan->relro_vaddr & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);
        uint64_t r_end = (plan->relro_vaddr + plan->relro_size)
            & ~((uint64_t)MICROS_DL_PAGE_SIZE - 1U);

        if (page_va >= r_start && page_end <= r_end) {
            prot = MICROS_DL_PROT_READ;
        }
    }
    return prot;
}

bool micros_dl_build_protect_plan(
    const struct micros_dl_image_plan *plan,
    struct micros_dl_protect_run *runs,
    size_t max_runs,
    size_t *run_count_out,
    char *err,
    size_t err_cap
)
{
    size_t count = 0;

    if (plan == NULL || runs == NULL || run_count_out == NULL || max_runs == 0) {
        set_err(err, err_cap, "invalid protect plan arguments");
        return false;
    }
    for (uint64_t off = 0; off < plan->map_size; off += (uint64_t)MICROS_DL_PAGE_SIZE) {
        uint32_t prot = page_final_prot(plan, plan->min_vaddr + off);

        if (count > 0 && runs[count - 1U].prot == prot
            && runs[count - 1U].offset + runs[count - 1U].length == off) {
            runs[count - 1U].length += (uint64_t)MICROS_DL_PAGE_SIZE;
        } else {
            if (count >= max_runs) {
                set_err(err, err_cap, "too many protection runs");
                return false;
            }
            runs[count++] = (struct micros_dl_protect_run){
                .offset = off,
                .length = (uint64_t)MICROS_DL_PAGE_SIZE,
                .prot = prot,
            };
        }
    }
    *run_count_out = count;
    return true;
}

bool micros_dl_validate_pie_entry(
    const struct micros_dl_image_plan *plan,
    char *err,
    size_t err_cap
)
{
    if (plan == NULL || plan->entry_vaddr == 0U || (plan->entry_vaddr & 1U) != 0U) {
        set_err(err, err_cap, "PIE executable has invalid e_entry");
        return false;
    }
    if (!va_in_load_segment_with_prot(plan, plan->entry_vaddr, 4U, MICROS_DL_PROT_EXEC, NULL)) {
        set_err(err, err_cap, "PIE e_entry outside executable PT_LOAD segment");
        return false;
    }
    return true;
}

bool micros_dl_expand_rpath_entry(
    const char *entry,
    size_t entry_len,
    const char *origin_dir,
    bool secure_mode,
    char *out,
    size_t out_cap
)
{
    size_t pos = 0U;
    size_t i = 0U;

    if (entry == NULL || out == NULL || out_cap < 2U) {
        return false;
    }
    if (entry_len == 0U) {
        if (secure_mode) {
            return false;
        }
        out[0] = '.';
        out[1] = '\0';
        return true;
    }
    if (secure_mode && entry[0] != '/') {
        return false;
    }
    while (i < entry_len) {
        size_t tok_len = 0U;

        if (entry[i] == '$') {
            if (i + 7U <= entry_len && memcmp(entry + i, "$ORIGIN", 7U) == 0
                && (i + 7U == entry_len || entry[i + 7U] == '/')) {
                tok_len = 7U;
            } else if (i + 9U <= entry_len && memcmp(entry + i, "${ORIGIN}", 9U) == 0) {
                tok_len = 9U;
            }
        }
        if (tok_len != 0U) {
            size_t olen;

            if (secure_mode || origin_dir == NULL || origin_dir[0] == '\0') {
                return false;
            }
            olen = strlen(origin_dir);
            if (olen > out_cap - 1U - pos) {
                return false;
            }
            memcpy(out + pos, origin_dir, olen);
            pos += olen;
            i += tok_len;
            continue;
        }
        if (pos + 1U >= out_cap) {
            return false;
        }
        out[pos++] = entry[i++];
    }
    out[pos] = '\0';
    return pos > 0U && (!secure_mode || out[0] == '/');
}
