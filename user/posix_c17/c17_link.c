#include "user/posix_c17/c17_core.h"

#include <stdlib.h>
#include <string.h>

static uint64_t lnk_align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1U) & ~(a - 1U);
}

static void lnk_err(char *buf, size_t cap, const char *msg)
{
    if (buf != NULL && cap > 0U) {
        (void)snprintf(buf, cap, "%s", msg);
    }
}

void c17_obj_free(struct c17_obj *obj)
{
    if (obj == NULL) {
        return;
    }
    c17_buf_free(&obj->text);
    c17_buf_free(&obj->rodata);
    c17_buf_free(&obj->data);
    for (size_t i = 0U; i < obj->sym_count; ++i) {
        free(obj->syms[i].name);
    }
    free(obj->syms);
    free(obj->relocs);
    memset(obj, 0, sizeof(*obj));
}

/* ---------- C17O Relocatable Object Serialization ---------- */

bool c17_obj_serialize(const struct c17_obj *obj, struct c17_buf *out)
{
    struct c17_buf strtab = {0};
    uint32_t *name_offs = NULL;

    if (!c17_buf_putc(&strtab, 0U)) {
        return false;
    }
    if (obj->sym_count > 0U) {
        name_offs = (uint32_t *)calloc(obj->sym_count, sizeof(*name_offs));
        if (name_offs == NULL) {
            c17_buf_free(&strtab);
            return false;
        }
        for (size_t i = 0U; i < obj->sym_count; ++i) {
            name_offs[i] = (uint32_t)strtab.len;
            const char *nm = obj->syms[i].name != NULL ? obj->syms[i].name : "";
            if (!c17_buf_append(&strtab, nm, strlen(nm) + 1U)) {
                free(name_offs);
                c17_buf_free(&strtab);
                return false;
            }
        }
    }

    bool ok = c17_buf_put_u32(out, C17_OBJ_MAGIC)
        && c17_buf_put_u32(out, C17_OBJ_VERSION)
        && c17_buf_put_u32(out, (uint32_t)obj->text.len)
        && c17_buf_put_u32(out, (uint32_t)obj->rodata.len)
        && c17_buf_put_u32(out, (uint32_t)obj->data.len)
        && c17_buf_put_u32(out, obj->bss_size)
        && c17_buf_put_u32(out, (uint32_t)obj->sym_count)
        && c17_buf_put_u32(out, (uint32_t)obj->reloc_count)
        && c17_buf_put_u32(out, (uint32_t)strtab.len)
        && c17_buf_put_u32(out, 0U);

    if (ok && obj->text.len > 0U) ok = c17_buf_append(out, obj->text.data, obj->text.len);
    if (ok && obj->rodata.len > 0U) ok = c17_buf_append(out, obj->rodata.data, obj->rodata.len);
    if (ok && obj->data.len > 0U) ok = c17_buf_append(out, obj->data.data, obj->data.len);

    for (size_t i = 0U; ok && i < obj->sym_count; ++i) {
        ok = c17_buf_put_u32(out, name_offs[i])
            && c17_buf_putc(out, obj->syms[i].section)
            && c17_buf_putc(out, obj->syms[i].binding)
            && c17_buf_put_u16(out, 0U)
            && c17_buf_put_u64(out, obj->syms[i].value);
    }
    for (size_t i = 0U; ok && i < obj->reloc_count; ++i) {
        ok = c17_buf_putc(out, obj->relocs[i].section)
            && c17_buf_putc(out, obj->relocs[i].kind)
            && c17_buf_put_u16(out, 0U)
            && c17_buf_put_u32(out, obj->relocs[i].sym_idx)
            && c17_buf_put_u64(out, obj->relocs[i].offset)
            && c17_buf_put_u64(out, (uint64_t)obj->relocs[i].addend);
    }
    if (ok) {
        ok = c17_buf_append(out, strtab.data, strtab.len);
    }
    free(name_offs);
    c17_buf_free(&strtab);
    return ok;
}

bool c17_obj_deserialize(
    const uint8_t *bytes,
    size_t size,
    struct c17_obj *out,
    char *err_buf,
    size_t err_cap
)
{
    memset(out, 0, sizeof(*out));
    if (size < 40U || c17_read_u32(bytes) != C17_OBJ_MAGIC || c17_read_u32(bytes + 4U) != C17_OBJ_VERSION) {
        lnk_err(err_buf, err_cap, "invalid C17O object file");
        return false;
    }
    uint32_t text_sz = c17_read_u32(bytes + 8U);
    uint32_t ro_sz = c17_read_u32(bytes + 12U);
    uint32_t data_sz = c17_read_u32(bytes + 16U);
    uint32_t bss_sz = c17_read_u32(bytes + 20U);
    uint32_t sym_cnt = c17_read_u32(bytes + 24U);
    uint32_t rel_cnt = c17_read_u32(bytes + 28U);
    uint32_t str_sz = c17_read_u32(bytes + 32U);

    uint64_t off = 40U;

    if (
        text_sz > size - off
        || ro_sz > size - off - text_sz
        || data_sz > size - off - text_sz - ro_sz
    ) {
        lnk_err(err_buf, err_cap, "truncated or corrupt C17O object file");
        return false;
    }
    uint64_t off_ro = off + text_sz;
    uint64_t off_data = off_ro + ro_sz;
    uint64_t off_sym = off_data + data_sz;

    if ((uint64_t)sym_cnt > (size - off_sym) / 16U) {
        lnk_err(err_buf, err_cap, "truncated or corrupt C17O object file");
        return false;
    }
    uint64_t off_rel = off_sym + (uint64_t)sym_cnt * 16U;

    if ((uint64_t)rel_cnt > (size - off_rel) / 24U) {
        lnk_err(err_buf, err_cap, "truncated or corrupt C17O object file");
        return false;
    }
    uint64_t off_str = off_rel + (uint64_t)rel_cnt * 24U;

    if (str_sz == 0U || str_sz > size - off_str || bytes[off_str + str_sz - 1U] != 0U) {
        lnk_err(err_buf, err_cap, "truncated or corrupt C17O object file");
        return false;
    }
    if (
        (text_sz > 0U && !c17_buf_append(&out->text, bytes + off, text_sz))
        || (ro_sz > 0U && !c17_buf_append(&out->rodata, bytes + off_ro, ro_sz))
        || (data_sz > 0U && !c17_buf_append(&out->data, bytes + off_data, data_sz))
    ) {
        c17_obj_free(out);
        lnk_err(err_buf, err_cap, "out of memory reading object");
        return false;
    }
    out->bss_size = bss_sz;
    if (sym_cnt > 0U) {
        out->syms = (struct c17_obj_sym *)calloc(sym_cnt, sizeof(*out->syms));
        if (out->syms == NULL) {
            c17_obj_free(out);
            return false;
        }
        out->sym_cap = sym_cnt;
        const char *strtab = (const char *)(bytes + off_str);

        for (uint32_t i = 0U; i < sym_cnt; ++i) {
            const uint8_t *sp = bytes + off_sym + (uint64_t)i * 16U;
            uint32_t noff = c17_read_u32(sp);
            uint8_t sec = sp[4];
            uint8_t bind = sp[5];

            if (
                noff >= str_sz
                || (sec > C17_SEC_BSS && sec != C17_SEC_UNDEF)
                || (bind != C17_BIND_LOCAL && bind != C17_BIND_GLOBAL)
            ) {
                c17_obj_free(out);
                lnk_err(err_buf, err_cap, "bad symbol entry in object");
                return false;
            }
            out->syms[i].name = c17_strdup(strtab + noff);
            out->syms[i].section = sec;
            out->syms[i].binding = bind;
            out->syms[i].value = c17_read_u64(sp + 8U);
            out->sym_count = i + 1U;
            if (out->syms[i].name == NULL) {
                c17_obj_free(out);
                return false;
            }
        }
    }
    if (rel_cnt > 0U) {
        out->relocs = (struct c17_obj_reloc *)calloc(rel_cnt, sizeof(*out->relocs));
        if (out->relocs == NULL) {
            c17_obj_free(out);
            return false;
        }
        out->reloc_cap = rel_cnt;
        out->reloc_count = rel_cnt;
        for (uint32_t i = 0U; i < rel_cnt; ++i) {
            const uint8_t *rp = bytes + off_rel + (uint64_t)i * 24U;
            uint8_t rsec = rp[0];
            uint8_t rkind = rp[1];
            uint32_t sidx = c17_read_u32(rp + 4U);
            uint64_t roff = c17_read_u64(rp + 8U);
            uint64_t slen = rsec == C17_SEC_TEXT ? text_sz
                : (rsec == C17_SEC_RODATA ? ro_sz : data_sz);

            if (
                sidx >= out->sym_count
                || rsec > C17_SEC_DATA
                || (rkind != C17_REL_ADDR_PAIR && rkind != C17_REL_CALL_PAIR && rkind != C17_REL_ABS64)
                || ((rkind == C17_REL_ADDR_PAIR || rkind == C17_REL_CALL_PAIR)
                    && (rsec != C17_SEC_TEXT || (roff & 3U) != 0U))
                || (rkind == C17_REL_ABS64 && rsec == C17_SEC_TEXT)
                || roff > slen || slen - roff < 8U
            ) {
                c17_obj_free(out);
                lnk_err(err_buf, err_cap, "bad relocation entry in object");
                return false;
            }
            out->relocs[i].section = rsec;
            out->relocs[i].kind = rkind;
            out->relocs[i].sym_idx = sidx;
            out->relocs[i].offset = roff;
            out->relocs[i].addend = (int64_t)c17_read_u64(rp + 16U);
        }
    }
    return true;
}

/* ---------- RISC-V64 Instruction Patching ---------- */

static uint32_t rv_auipc(uint32_t rd, int32_t hi20)
{
    return ((uint32_t)hi20 & 0xfffff000U) | ((rd & 31U) << 7) | 0x17U;
}

static uint32_t rv_i_type(uint32_t opcode, uint32_t rd, uint32_t funct3, uint32_t rs1, int32_t imm12)
{
    return (((uint32_t)imm12 & 0xfffU) << 20)
        | ((rs1 & 31U) << 15)
        | ((funct3 & 7U) << 12)
        | ((rd & 31U) << 7)
        | (opcode & 0x7fU);
}

static void rv_split_pcrel(int64_t delta, int32_t *hi20_out, int32_t *lo12_out)
{
    int64_t hi = (delta + 0x800LL) & ~0xfffLL;
    int64_t lo = delta - hi;

    *hi20_out = (int32_t)hi;
    *lo12_out = (int32_t)lo;
}

/* ---------- Multi-Object Linker -> C17B Payload ---------- */

struct lnk_global {
    char *name;
    bool defined;
    uint8_t section;
    uint64_t offset; /* offset within merged section */
    uint64_t got_off; /* offset within merged data section (for externs) */
    uint64_t plt_off; /* offset within merged text section (for extern calls) */
    bool has_got;
    bool has_plt;
};

struct lnk_int_fixup {
    uint64_t patch_off;
    uint64_t target_off;
};

struct lnk_ext_fixup {
    uint64_t patch_off;
    char *name;
    int64_t addend;
    size_t glob_idx;
};

static struct lnk_global *lnk_find_global(
    struct lnk_global *globs,
    size_t count,
    const char *name
)
{
    for (size_t i = 0U; i < count; ++i) {
        if (strcmp(globs[i].name, name) == 0) {
            return &globs[i];
        }
    }
    return NULL;
}

static uint32_t lnk_elf_hash(const char *name)
{
    uint32_t h = 0U;

    while (*name != '\0') {
        h = (h << 4) + (uint8_t)*name++;
        uint32_t g = h & UINT32_C(0xf0000000);

        if (g != 0U) {
            h ^= g >> 24;
        }
        h &= ~g;
    }
    return h;
}

static bool lnk_pad_to(struct c17_buf *b, size_t target_len)
{
    if (b->len >= target_len) {
        return true;
    }
    size_t need = target_len - b->len;

    if (!c17_buf_reserve(b, need)) {
        return false;
    }
    memset(b->data + b->len, 0, need);
    b->len += need;
    b->data[b->len] = 0U;
    return true;
}

static bool lnk_emit_phdr(
    struct c17_buf *b,
    uint32_t type,
    uint32_t flags,
    uint64_t offset,
    uint64_t vaddr,
    uint64_t filesz,
    uint64_t memsz,
    uint64_t align
)
{
    return c17_buf_put_u32(b, type)
        && c17_buf_put_u32(b, flags)
        && c17_buf_put_u64(b, offset)
        && c17_buf_put_u64(b, vaddr)
        && c17_buf_put_u64(b, vaddr)
        && c17_buf_put_u64(b, filesz)
        && c17_buf_put_u64(b, memsz)
        && c17_buf_put_u64(b, align);
}

static bool lnk_emit_dyn(struct c17_buf *b, uint64_t tag, uint64_t val)
{
    return c17_buf_put_u64(b, tag) && c17_buf_put_u64(b, val);
}

static bool lnk_emit_shared_elf(
    struct c17_buf *out,
    const struct c17_buf *m_text,
    const struct c17_buf *m_rodata,
    const struct c17_buf *m_data,
    uint64_t m_bss,
    uint64_t text_base_va,
    uint64_t text_pages,
    uint64_t ro_va,
    uint64_t ro_pages,
    uint64_t data_va,
    uint64_t bss_va,
    const struct lnk_global *globs,
    size_t gcount,
    const struct c17_buf *dynstr,
    const uint32_t *dyn_noffs,
    uint64_t dynsym_off,
    uint64_t hash_off,
    uint64_t rela_off,
    uint64_t dyn_off,
    uint64_t nbucket,
    uint64_t nchain,
    uint64_t rela_est,
    uint64_t dyn_sz,
    const struct lnk_int_fixup *ifix,
    size_t ifix_cnt,
    const struct lnk_ext_fixup *efix,
    size_t efix_cnt
)
{
    uint64_t rw_filesz = m_data->len;
    uint64_t rw_memsz = lnk_align_up(m_data->len + m_bss, 8U);

    if (rw_memsz == 0U) {
        rw_memsz = 8U;
    }
    static const uint8_t e_ident[16] = {
        0x7fU, 'E', 'L', 'F', 2U, 1U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
    };
    bool ok = c17_buf_append(out, e_ident, 16U)
        && c17_buf_put_u16(out, 3U)      /* ET_DYN */
        && c17_buf_put_u16(out, 243U)    /* EM_RISCV */
        && c17_buf_put_u32(out, 1U)      /* EV_CURRENT */
        && c17_buf_put_u64(out, 0U)      /* e_entry */
        && c17_buf_put_u64(out, 64U)     /* e_phoff */
        && c17_buf_put_u64(out, 0U)      /* e_shoff */
        && c17_buf_put_u32(out, 0U)      /* e_flags */
        && c17_buf_put_u16(out, 64U)     /* e_ehsize */
        && c17_buf_put_u16(out, 56U)     /* e_phentsize */
        && c17_buf_put_u16(out, 4U)      /* e_phnum */
        && c17_buf_put_u16(out, 64U)     /* e_shentsize */
        && c17_buf_put_u16(out, 0U)      /* e_shnum */
        && c17_buf_put_u16(out, 0U)      /* e_shstrndx */
        && lnk_emit_phdr(out, 1U, 5U, 0U, 0U, text_pages, text_pages, C17_PAGE_SIZE)
        && lnk_emit_phdr(out, 1U, 4U, ro_va, ro_va, ro_pages, ro_pages, C17_PAGE_SIZE)
        && lnk_emit_phdr(out, 1U, 6U, data_va, data_va, rw_filesz, rw_memsz, C17_PAGE_SIZE)
        && lnk_emit_phdr(out, 2U, 4U, ro_va + dyn_off, ro_va + dyn_off, dyn_sz, dyn_sz, 8U);

    if (ok && m_text->len > 0U) ok = c17_buf_append(out, m_text->data, m_text->len);
    if (ok) ok = lnk_pad_to(out, (size_t)ro_va);
    if (ok && m_rodata->len > 0U) ok = c17_buf_append(out, m_rodata->data, m_rodata->len);
    if (ok) ok = lnk_pad_to(out, (size_t)(ro_va + dynsym_off));

    if (ok) {
        uint8_t zsym[24] = {0};
        ok = c17_buf_append(out, zsym, 24U);
    }
    for (size_t gi = 0U; ok && gi < gcount; ++gi) {
        const struct lnk_global *g = &globs[gi];
        uint8_t st_type = !g->defined ? 0U : (g->section == C17_SEC_TEXT ? 2U : 1U);
        uint8_t st_info = (uint8_t)((1U << 4) | st_type); /* STB_GLOBAL */
        uint16_t st_shndx = 0U;
        uint64_t st_val = 0U;
        uint64_t st_sz = 0U;

        if (g->defined) {
            if (g->section == C17_SEC_TEXT) {
                uint64_t end_off = m_text->len;
                for (size_t oj = 0U; oj < gcount; ++oj) {
                    if (globs[oj].defined && globs[oj].section == C17_SEC_TEXT
                        && globs[oj].offset > g->offset && globs[oj].offset < end_off) {
                        end_off = globs[oj].offset;
                    }
                }
                st_shndx = 1U;
                st_val = text_base_va + g->offset;
                st_sz = end_off > g->offset ? (end_off - g->offset) : 4U;
            } else if (g->section == C17_SEC_RODATA) {
                st_shndx = 2U; st_val = ro_va + g->offset; st_sz = 0U;
            } else if (g->section == C17_SEC_DATA) {
                st_shndx = 3U; st_val = data_va + g->offset; st_sz = 0U;
            } else {
                st_shndx = 3U; st_val = bss_va + g->offset; st_sz = 0U;
            }
        }
        ok = c17_buf_put_u32(out, dyn_noffs[gi])
            && c17_buf_putc(out, st_info)
            && c17_buf_putc(out, 0U)
            && c17_buf_put_u16(out, st_shndx)
            && c17_buf_put_u64(out, st_val)
            && c17_buf_put_u64(out, st_sz);
    }
    if (ok) ok = c17_buf_append(out, dynstr->data, dynstr->len);
    if (ok) ok = lnk_pad_to(out, (size_t)(ro_va + hash_off));

    if (ok) {
        uint32_t *buckets = (uint32_t *)calloc((size_t)nbucket, sizeof(uint32_t));
        uint32_t *chains = (uint32_t *)calloc((size_t)nchain, sizeof(uint32_t));

        if (buckets == NULL || chains == NULL) {
            free(buckets);
            free(chains);
            return false;
        }
        for (size_t gi = 0U; gi < gcount; ++gi) {
            uint32_t sym_idx = (uint32_t)(gi + 1U);
            uint32_t b = lnk_elf_hash(globs[gi].name) % (uint32_t)nbucket;
            chains[sym_idx] = buckets[b];
            buckets[b] = sym_idx;
        }
        ok = c17_buf_put_u32(out, (uint32_t)nbucket)
            && c17_buf_put_u32(out, (uint32_t)nchain);
        for (uint64_t b = 0U; ok && b < nbucket; ++b) {
            ok = c17_buf_put_u32(out, buckets[b]);
        }
        for (uint64_t c = 0U; ok && c < nchain; ++c) {
            ok = c17_buf_put_u32(out, chains[c]);
        }
        free(buckets);
        free(chains);
    }
    if (ok) ok = lnk_pad_to(out, (size_t)(ro_va + rela_off));

    for (size_t i = 0U; ok && i < ifix_cnt; ++i) {
        ok = c17_buf_put_u64(out, ifix[i].patch_off)
            && c17_buf_put_u64(out, UINT64_C(3))
            && c17_buf_put_u64(out, ifix[i].target_off);
    }
    for (size_t i = 0U; ok && i < efix_cnt; ++i) {
        uint64_t r_info = (((uint64_t)(efix[i].glob_idx + 1U)) << 32) | UINT64_C(2);
        ok = c17_buf_put_u64(out, efix[i].patch_off)
            && c17_buf_put_u64(out, r_info)
            && c17_buf_put_u64(out, (uint64_t)efix[i].addend);
    }
    if (ok) ok = lnk_pad_to(out, (size_t)(ro_va + dyn_off));

    if (ok) {
        uint64_t actual_rela_sz = (uint64_t)(ifix_cnt + efix_cnt) * 24U;
        uint64_t dynstr_off = dynsym_off + nchain * 24U;
        ok = lnk_emit_dyn(out, 4U, ro_va + hash_off)     /* DT_HASH */
            && lnk_emit_dyn(out, 5U, ro_va + dynstr_off) /* DT_STRTAB */
            && lnk_emit_dyn(out, 6U, ro_va + dynsym_off) /* DT_SYMTAB */
            && lnk_emit_dyn(out, 10U, dynstr->len)       /* DT_STRSZ */
            && lnk_emit_dyn(out, 11U, 24U);              /* DT_SYMENT */
        if (ok && rela_est > 0U) {
            ok = lnk_emit_dyn(out, 7U, ro_va + rela_off) /* DT_RELA */
                && lnk_emit_dyn(out, 8U, actual_rela_sz) /* DT_RELASZ */
                && lnk_emit_dyn(out, 9U, 24U);           /* DT_RELAENT */
        }
        if (ok) ok = lnk_emit_dyn(out, 0U, 0U);          /* DT_NULL */
    }
    if (ok) ok = lnk_pad_to(out, (size_t)data_va);
    if (ok && m_data->len > 0U) ok = c17_buf_append(out, m_data->data, m_data->len);
    return ok;
}

static bool c17_link_core(
    const struct c17_obj *objs,
    size_t obj_count,
    bool is_shared,
    struct c17_buf *payload_out,
    char *err_buf,
    size_t err_cap
)
{
    if (obj_count == 0U || objs == NULL) {
        lnk_err(err_buf, err_cap, "no input objects");
        return false;
    }
    struct c17_buf m_text = {0};
    struct c17_buf m_rodata = {0};
    struct c17_buf m_data = {0};
    uint64_t m_bss = 0U;
    uint64_t *o_text_base = (uint64_t *)calloc(obj_count, sizeof(uint64_t));
    uint64_t *o_ro_base = (uint64_t *)calloc(obj_count, sizeof(uint64_t));
    uint64_t *o_data_base = (uint64_t *)calloc(obj_count, sizeof(uint64_t));
    uint64_t *o_bss_base = (uint64_t *)calloc(obj_count, sizeof(uint64_t));
    struct lnk_global *globs = NULL;
    size_t gcount = 0U;
    size_t gcap = 0U;
    struct lnk_int_fixup *ifix = NULL;
    size_t ifix_cnt = 0U;
    size_t ifix_cap = 0U;
    struct lnk_ext_fixup *efix = NULL;
    size_t efix_cnt = 0U;
    size_t efix_cap = 0U;
    struct c17_buf dynstr = {0};
    uint32_t *dyn_noffs = NULL;
    bool ok = false;

    if (o_text_base == NULL || o_ro_base == NULL || o_data_base == NULL || o_bss_base == NULL) {
        lnk_err(err_buf, err_cap, "linker out of memory");
        goto cleanup;
    }

    /* Pass 1: merge sections and collect global symbol definitions. */
    for (size_t oi = 0U; oi < obj_count; ++oi) {
        if (!c17_buf_align(&m_text, 4U) || !c17_buf_align(&m_rodata, 8U) || !c17_buf_align(&m_data, 8U)) {
            goto cleanup;
        }
        m_bss = lnk_align_up(m_bss, 8U);
        o_text_base[oi] = m_text.len;
        o_ro_base[oi] = m_rodata.len;
        o_data_base[oi] = m_data.len;
        o_bss_base[oi] = m_bss;

        if (objs[oi].text.len > 0U && !c17_buf_append(&m_text, objs[oi].text.data, objs[oi].text.len)) goto cleanup;
        if (objs[oi].rodata.len > 0U && !c17_buf_append(&m_rodata, objs[oi].rodata.data, objs[oi].rodata.len)) goto cleanup;
        if (objs[oi].data.len > 0U && !c17_buf_append(&m_data, objs[oi].data.data, objs[oi].data.len)) goto cleanup;
        m_bss += objs[oi].bss_size;

        for (size_t si = 0U; si < objs[oi].sym_count; ++si) {
            const struct c17_obj_sym *s = &objs[oi].syms[si];

            if (s->binding != C17_BIND_GLOBAL || s->section == C17_SEC_UNDEF) {
                continue;
            }
            struct lnk_global *g = lnk_find_global(globs, gcount, s->name);
            uint64_t sec_base = s->section == C17_SEC_TEXT ? o_text_base[oi]
                : (s->section == C17_SEC_RODATA ? o_ro_base[oi]
                : (s->section == C17_SEC_DATA ? o_data_base[oi] : o_bss_base[oi]));

            if (g != NULL) {
                if (g->defined) {
                    char msg[128];
                    (void)snprintf(msg, sizeof(msg), "duplicate global symbol '%s'", s->name);
                    lnk_err(err_buf, err_cap, msg);
                    goto cleanup;
                }
                g->defined = true;
                g->section = s->section;
                g->offset = sec_base + s->value;
            } else {
                char *ncopy = c17_strdup(s->name);
                if (ncopy == NULL) goto cleanup;
                if (gcount >= gcap) {
                    size_t nc = gcap == 0U ? 32U : gcap * 2U;
                    struct lnk_global *ng = (struct lnk_global *)realloc(globs, nc * sizeof(*ng));
                    if (ng == NULL) { free(ncopy); goto cleanup; }
                    globs = ng;
                    gcap = nc;
                }
                globs[gcount++] = (struct lnk_global){
                    .name = ncopy,
                    .defined = true,
                    .section = s->section,
                    .offset = sec_base + s->value,
                };
            }
        }
    }

    uint64_t main_off = 0U;
    if (!is_shared) {
        struct lnk_global *main_g = lnk_find_global(globs, gcount, "main");
        if (main_g == NULL || !main_g->defined || main_g->section != C17_SEC_TEXT) {
            lnk_err(err_buf, err_cap, "undefined entry symbol 'main'");
            goto cleanup;
        }
        main_off = main_g->offset;
    }

    /* Pass 2: collect external symbols needing GOT slots / PLT trampolines. */
    size_t abs64_total = 0U;
    for (size_t oi = 0U; oi < obj_count; ++oi) {
        for (size_t ri = 0U; ri < objs[oi].reloc_count; ++ri) {
            const struct c17_obj_reloc *r = &objs[oi].relocs[ri];
            const struct c17_obj_sym *s = &objs[oi].syms[r->sym_idx];

            if (r->kind == C17_REL_ABS64) {
                ++abs64_total;
            }
            if (s->section != C17_SEC_UNDEF) {
                continue;
            }
            struct lnk_global *g = lnk_find_global(globs, gcount, s->name);

            if (g != NULL && g->defined) {
                continue;
            }
            if (g == NULL) {
                char *ncopy = c17_strdup(s->name);
                if (ncopy == NULL) goto cleanup;
                if (gcount >= gcap) {
                    size_t nc = gcap == 0U ? 32U : gcap * 2U;
                    struct lnk_global *ng = (struct lnk_global *)realloc(globs, nc * sizeof(*ng));
                    if (ng == NULL) { free(ncopy); goto cleanup; }
                    globs = ng;
                    gcap = nc;
                }
                globs[gcount] = (struct lnk_global){
                    .name = ncopy,
                    .defined = false,
                    .section = C17_SEC_UNDEF,
                };
                g = &globs[gcount++];
            }
            if (r->kind == C17_REL_ADDR_PAIR || r->kind == C17_REL_CALL_PAIR) {
                if (!g->has_got) {
                    if (!c17_buf_align(&m_data, 8U)) goto cleanup;
                    g->got_off = m_data.len;
                    g->has_got = true;
                    if (!c17_buf_put_u64(&m_data, 0U)) goto cleanup;
                }
            }
            if (r->kind == C17_REL_CALL_PAIR && !g->has_plt) {
                if (!c17_buf_align(&m_text, 4U)) goto cleanup;
                g->plt_off = m_text.len;
                g->has_plt = true;
                /* Placeholder 12-byte PLT stub: auipc t1, hi20; ld t1, lo12(t1); jalr zero, 0(t1) */
                if (!c17_buf_put_u32(&m_text, 0U)
                    || !c17_buf_put_u32(&m_text, 0U)
                    || !c17_buf_put_u32(&m_text, rv_i_type(0x67U, 0U, 0U, 6U, 0))) {
                    goto cleanup;
                }
            }
        }
    }

    const uint64_t text_base_va = is_shared ? UINT64_C(0x120) : UINT64_C(0);
    uint64_t text_pages = lnk_align_up(text_base_va + (m_text.len > 0U ? m_text.len : 4U), C17_PAGE_SIZE);
    uint64_t ro_va = text_pages;
    uint64_t ro_pages = m_rodata.len > 0U ? lnk_align_up(m_rodata.len, C17_PAGE_SIZE) : 0U;

    uint64_t dynsym_off = 0U, hash_off = 0U, rela_off = 0U, dyn_off = 0U;
    uint64_t nbucket = 1U, nchain = 1U, rela_est = 0U, dyn_sz = 0U;

    if (is_shared) {
        size_t got_cnt = 0U;
        for (size_t gi = 0U; gi < gcount; ++gi) {
            if (!globs[gi].defined && globs[gi].has_got) {
                ++got_cnt;
            }
        }
        rela_est = (uint64_t)(got_cnt + abs64_total);
        if (!c17_buf_putc(&dynstr, 0U)) goto cleanup;
        if (gcount > 0U) {
            dyn_noffs = (uint32_t *)calloc(gcount, sizeof(*dyn_noffs));
            if (dyn_noffs == NULL) goto cleanup;
            for (size_t gi = 0U; gi < gcount; ++gi) {
                dyn_noffs[gi] = (uint32_t)dynstr.len;
                if (!c17_buf_append(&dynstr, globs[gi].name, strlen(globs[gi].name) + 1U)) goto cleanup;
            }
        }
        nchain = (uint64_t)gcount + 1U;
        nbucket = gcount > 0U ? (uint64_t)gcount : 1U;
        dynsym_off = lnk_align_up(m_rodata.len, 8U);
        uint64_t dynstr_off = dynsym_off + nchain * 24U;
        hash_off = lnk_align_up(dynstr_off + dynstr.len, 8U);
        rela_off = lnk_align_up(hash_off + (2U + nbucket + nchain) * 4U, 8U);
        dyn_off = rela_off + rela_est * 24U;
        dyn_sz = (rela_est > 0U ? 9U : 6U) * 16U;
        ro_pages = lnk_align_up(dyn_off + dyn_sz, C17_PAGE_SIZE);
    }

    uint64_t data_va = ro_va + ro_pages;
    if (!c17_buf_align(&m_data, 8U)) goto cleanup;
    uint64_t bss_va = data_va + m_data.len;

    /* Emit PLT stubs and GOT external fixups. */
    for (size_t gi = 0U; gi < gcount; ++gi) {
        struct lnk_global *g = &globs[gi];

        if (g->defined) {
            continue;
        }
        if (g->has_got) {
            char *ename = c17_strdup(g->name);
            if (ename == NULL) goto cleanup;
            if (efix_cnt >= efix_cap) {
                size_t nc = efix_cap == 0U ? 32U : efix_cap * 2U;
                struct lnk_ext_fixup *ne = (struct lnk_ext_fixup *)realloc(efix, nc * sizeof(*ne));
                if (ne == NULL) { free(ename); goto cleanup; }
                efix = ne;
                efix_cap = nc;
            }
            efix[efix_cnt++] = (struct lnk_ext_fixup){
                .patch_off = data_va + g->got_off,
                .name = ename,
                .addend = 0,
                .glob_idx = gi,
            };
        }
        if (g->has_plt) {
            int64_t delta = (int64_t)(data_va + g->got_off) - (int64_t)(text_base_va + g->plt_off);
            int32_t hi20 = 0;
            int32_t lo12 = 0;

            rv_split_pcrel(delta, &hi20, &lo12);
            /* auipc t1(x6), hi20; ld t1(x6), lo12(t1); jalr x0, 0(t1) */
            c17_write_u32(m_text.data + g->plt_off, rv_auipc(6U, hi20));
            c17_write_u32(m_text.data + g->plt_off + 4U, rv_i_type(0x03U, 6U, 3U, 6U, lo12));
        }
    }

    /* Pass 3: apply all object relocations. */
    for (size_t oi = 0U; oi < obj_count; ++oi) {
        for (size_t ri = 0U; ri < objs[oi].reloc_count; ++ri) {
            const struct c17_obj_reloc *r = &objs[oi].relocs[ri];
            const struct c17_obj_sym *s = &objs[oi].syms[r->sym_idx];

            bool is_ext = false;
            uint64_t target_va = 0U;
            struct lnk_global *ext_g = NULL;
            size_t ext_gi = 0U;

            if (s->section != C17_SEC_UNDEF) {
                uint64_t sb = s->section == C17_SEC_TEXT ? (text_base_va + o_text_base[oi])
                    : (s->section == C17_SEC_RODATA ? (ro_va + o_ro_base[oi])
                    : (s->section == C17_SEC_DATA ? (data_va + o_data_base[oi]) : (bss_va + o_bss_base[oi])));
                target_va = sb + s->value;
            } else {
                struct lnk_global *g = lnk_find_global(globs, gcount, s->name);
                if (g != NULL && g->defined) {
                    uint64_t sb = g->section == C17_SEC_TEXT ? text_base_va
                        : (g->section == C17_SEC_RODATA ? ro_va
                        : (g->section == C17_SEC_DATA ? data_va : bss_va));
                    target_va = sb + g->offset;
                } else {
                    if (g == NULL) {
                        lnk_err(err_buf, err_cap, "unresolved external symbol table entry");
                        goto cleanup;
                    }
                    is_ext = true;
                    ext_g = g;
                    ext_gi = (size_t)(g - globs);
                }
            }

            if (r->kind == C17_REL_ADDR_PAIR) {
                if (
                    r->section != C17_SEC_TEXT
                    || (r->offset & 3U) != 0U
                    || r->offset > objs[oi].text.len
                    || objs[oi].text.len - r->offset < 8U
                ) {
                    lnk_err(err_buf, err_cap, "relocation out of .text bounds");
                    goto cleanup;
                }
                uint64_t text_off = o_text_base[oi] + r->offset;
                uint64_t pc = text_base_va + text_off;
                uint32_t insn0 = c17_read_u32(m_text.data + text_off);
                uint32_t rd = (insn0 >> 7) & 31U;
                int32_t hi20 = 0;
                int32_t lo12 = 0;

                if (!is_ext) {
                    int64_t delta = (int64_t)(target_va + (uint64_t)r->addend) - (int64_t)pc;
                    rv_split_pcrel(delta, &hi20, &lo12);
                    c17_write_u32(m_text.data + text_off, rv_auipc(rd, hi20));
                    c17_write_u32(m_text.data + text_off + 4U, rv_i_type(0x13U, rd, 0U, rd, lo12));
                } else {
                    int64_t delta = (int64_t)(data_va + ext_g->got_off) - (int64_t)pc;
                    rv_split_pcrel(delta, &hi20, &lo12);
                    c17_write_u32(m_text.data + text_off, rv_auipc(rd, hi20));
                    /* Load 64-bit runtime pointer from GOT slot: ld rd, lo12(rd). */
                    c17_write_u32(m_text.data + text_off + 4U, rv_i_type(0x03U, rd, 3U, rd, lo12));
                }
            } else if (r->kind == C17_REL_CALL_PAIR) {
                if (
                    r->section != C17_SEC_TEXT
                    || (r->offset & 3U) != 0U
                    || r->offset > objs[oi].text.len
                    || objs[oi].text.len - r->offset < 8U
                ) {
                    lnk_err(err_buf, err_cap, "call relocation out of .text bounds");
                    goto cleanup;
                }
                uint64_t text_off = o_text_base[oi] + r->offset;
                uint64_t pc = text_base_va + text_off;
                uint64_t dest = is_ext ? (text_base_va + ext_g->plt_off) : (target_va + (uint64_t)r->addend);
                int64_t delta = (int64_t)dest - (int64_t)pc;
                int32_t hi20 = 0;
                int32_t lo12 = 0;

                rv_split_pcrel(delta, &hi20, &lo12);
                /* auipc t1(x6), hi20; jalr ra(x1), lo12(t1) */
                c17_write_u32(m_text.data + text_off, rv_auipc(6U, hi20));
                c17_write_u32(m_text.data + text_off + 4U, rv_i_type(0x67U, 1U, 0U, 6U, lo12));
            } else if (r->kind == C17_REL_ABS64) {
                if (r->section != C17_SEC_RODATA && r->section != C17_SEC_DATA) {
                    lnk_err(err_buf, err_cap, "invalid ABS64 relocation section");
                    goto cleanup;
                }
                if (is_shared && r->section != C17_SEC_DATA) {
                    lnk_err(err_buf, err_cap, "shared library relocation in read-only section");
                    goto cleanup;
                }
                uint64_t slen = r->section == C17_SEC_RODATA ? objs[oi].rodata.len : objs[oi].data.len;
                if (r->offset > slen || slen - r->offset < 8U) {
                    lnk_err(err_buf, err_cap, "ABS64 relocation out of bounds");
                    goto cleanup;
                }
                uint64_t patch_off = (r->section == C17_SEC_RODATA ? ro_va + o_ro_base[oi]
                    : data_va + o_data_base[oi]) + r->offset;

                if (!is_ext) {
                    if (ifix_cnt >= ifix_cap) {
                        size_t nc = ifix_cap == 0U ? 32U : ifix_cap * 2U;
                        struct lnk_int_fixup *ni = (struct lnk_int_fixup *)realloc(ifix, nc * sizeof(*ni));
                        if (ni == NULL) goto cleanup;
                        ifix = ni;
                        ifix_cap = nc;
                    }
                    ifix[ifix_cnt++] = (struct lnk_int_fixup){
                        .patch_off = patch_off,
                        .target_off = target_va + (uint64_t)r->addend,
                    };
                } else {
                    char *ename = c17_strdup(ext_g->name);
                    if (ename == NULL) goto cleanup;
                    if (efix_cnt >= efix_cap) {
                        size_t nc = efix_cap == 0U ? 32U : efix_cap * 2U;
                        struct lnk_ext_fixup *ne = (struct lnk_ext_fixup *)realloc(efix, nc * sizeof(*ne));
                        if (ne == NULL) { free(ename); goto cleanup; }
                        efix = ne;
                        efix_cap = nc;
                    }
                    efix[efix_cnt++] = (struct lnk_ext_fixup){
                        .patch_off = patch_off,
                        .name = ename,
                        .addend = r->addend,
                        .glob_idx = ext_gi,
                    };
                }
            }
        }
    }

    if (!is_shared) {
        /* Build C17B string table for external fixups. */
        struct c17_buf strtab = {0};
        uint32_t *ext_noffs = NULL;

        if (!c17_buf_putc(&strtab, 0U)) goto cleanup;
        if (efix_cnt > 0U) {
            ext_noffs = (uint32_t *)calloc(efix_cnt, sizeof(*ext_noffs));
            if (ext_noffs == NULL) {
                c17_buf_free(&strtab);
                goto cleanup;
            }
            for (size_t i = 0U; i < efix_cnt; ++i) {
                ext_noffs[i] = (uint32_t)strtab.len;
                const char *nm = efix[i].name != NULL ? efix[i].name : "";
                if (!c17_buf_append(&strtab, nm, strlen(nm) + 1U)) {
                    free(ext_noffs);
                    c17_buf_free(&strtab);
                    goto cleanup;
                }
            }
        }

        ok = c17_buf_append(payload_out, C17_BIN_MAGIC, 16U)
            && c17_buf_put_u32(payload_out, C17_BIN_VERSION)
            && c17_buf_put_u32(payload_out, 0U)
            && c17_buf_put_u32(payload_out, (uint32_t)m_text.len)
            && c17_buf_put_u32(payload_out, (uint32_t)m_rodata.len)
            && c17_buf_put_u32(payload_out, (uint32_t)m_data.len)
            && c17_buf_put_u32(payload_out, (uint32_t)m_bss)
            && c17_buf_put_u32(payload_out, (uint32_t)main_off)
            && c17_buf_put_u32(payload_out, (uint32_t)ifix_cnt)
            && c17_buf_put_u32(payload_out, (uint32_t)efix_cnt)
            && c17_buf_put_u32(payload_out, (uint32_t)strtab.len)
            && c17_buf_put_u32(payload_out, 0U)
            && c17_buf_put_u32(payload_out, 0U);

        if (ok && m_text.len > 0U) ok = c17_buf_append(payload_out, m_text.data, m_text.len);
        if (ok && m_rodata.len > 0U) ok = c17_buf_append(payload_out, m_rodata.data, m_rodata.len);
        if (ok && m_data.len > 0U) ok = c17_buf_append(payload_out, m_data.data, m_data.len);

        for (size_t i = 0U; ok && i < ifix_cnt; ++i) {
            ok = c17_buf_put_u64(payload_out, ifix[i].patch_off)
                && c17_buf_put_u64(payload_out, ifix[i].target_off);
        }
        for (size_t i = 0U; ok && i < efix_cnt; ++i) {
            ok = c17_buf_put_u64(payload_out, efix[i].patch_off)
                && c17_buf_put_u32(payload_out, ext_noffs[i])
                && c17_buf_put_u32(payload_out, 0U)
                && c17_buf_put_u64(payload_out, (uint64_t)efix[i].addend);
        }
        if (ok) {
            ok = c17_buf_append(payload_out, strtab.data, strtab.len);
        }
        free(ext_noffs);
        c17_buf_free(&strtab);
    } else {
        ok = lnk_emit_shared_elf(
            payload_out, &m_text, &m_rodata, &m_data, m_bss,
            text_base_va, text_pages, ro_va, ro_pages, data_va, bss_va,
            globs, gcount, &dynstr, dyn_noffs,
            dynsym_off, hash_off, rela_off, dyn_off, nbucket, nchain, rela_est, dyn_sz,
            ifix, ifix_cnt, efix, efix_cnt
        );
    }

cleanup:
    c17_buf_free(&m_text);
    c17_buf_free(&m_rodata);
    c17_buf_free(&m_data);
    c17_buf_free(&dynstr);
    free(dyn_noffs);
    free(o_text_base);
    free(o_ro_base);
    free(o_data_base);
    free(o_bss_base);
    for (size_t i = 0U; i < gcount; ++i) free(globs[i].name);
    free(globs);
    free(ifix);
    for (size_t i = 0U; i < efix_cnt; ++i) free(efix[i].name);
    free(efix);
    return ok;
}

bool c17_link_payload(
    const struct c17_obj *objs,
    size_t obj_count,
    struct c17_buf *payload_out,
    char *err_buf,
    size_t err_cap
)
{
    return c17_link_core(objs, obj_count, false, payload_out, err_buf, err_cap);
}

bool c17_link_shared(
    const struct c17_obj *objs,
    size_t obj_count,
    struct c17_buf *elf_out,
    char *err_buf,
    size_t err_cap
)
{
    return c17_link_core(objs, obj_count, true, elf_out, err_buf, err_cap);
}

/* ---------- Static Archive (.a) Fixed-Point Selective Extraction ---------- */

static bool ar_parse_dec(const uint8_t *f, size_t n, uint64_t *out)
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

static bool objs_have_defined_global(const struct c17_obj *objs, size_t cnt, const char *name)
{
    for (size_t i = 0U; i < cnt; ++i) {
        for (size_t s = 0U; s < objs[i].sym_count; ++s) {
            if (objs[i].syms[s].binding == C17_BIND_GLOBAL
                && objs[i].syms[s].section != C17_SEC_UNDEF
                && strcmp(objs[i].syms[s].name, name) == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool objs_need_symbol(const struct c17_obj *objs, size_t cnt, const char *name)
{
    if (objs_have_defined_global(objs, cnt, name)) {
        return false;
    }
    for (size_t i = 0U; i < cnt; ++i) {
        for (size_t s = 0U; s < objs[i].sym_count; ++s) {
            if (objs[i].syms[s].section == C17_SEC_UNDEF
                && strcmp(objs[i].syms[s].name, name) == 0) {
                return true;
            }
        }
    }
    return false;
}

bool c17_ar_extract_needed(
    const uint8_t *ar_bytes,
    size_t ar_size,
    struct c17_obj **objs_io,
    size_t *obj_count_io,
    size_t *obj_cap_io,
    char *err_buf,
    size_t err_cap
)
{
    if (ar_size < 8U || memcmp(ar_bytes, "!<arch>\n", 8U) != 0) {
        lnk_err(err_buf, err_cap, "invalid static archive (.a)");
        return false;
    }
    struct c17_obj *members = NULL;
    bool *pulled = NULL;
    size_t mcnt = 0U;
    size_t mcap = 0U;
    size_t off = 8U;
    bool ok = false;

    while (off < ar_size) {
        if (ar_size - off < 60U) {
            lnk_err(err_buf, err_cap, "truncated archive header");
            goto done;
        }
        const uint8_t *h = ar_bytes + off;
        if (h[58] != '`' || h[59] != '\n') {
            lnk_err(err_buf, err_cap, "corrupt archive header magic");
            goto done;
        }
        uint64_t msz = 0U;
        if (!ar_parse_dec(h + 48U, 10U, &msz) || msz > ar_size - (off + 60U)) {
            lnk_err(err_buf, err_cap, "corrupt archive member size");
            goto done;
        }
        const uint8_t *body = ar_bytes + off + 60U;
        size_t next_off = off + 60U + (size_t)msz + ((size_t)msz & 1U);
        size_t nlen = 16U;
        while (nlen > 0U && h[nlen - 1U] == ' ') --nlen;

        if ((nlen == 1U && h[0] == '/') || (nlen == 2U && h[0] == '/' && h[1] == '/')) {
            off = next_off;
            continue;
        }
        if (msz >= 40U && c17_read_u32(body) == C17_OBJ_MAGIC) {
            if (mcnt >= mcap) {
                size_t nc = mcap == 0U ? 16U : mcap * 2U;
                struct c17_obj *nm = (struct c17_obj *)realloc(members, nc * sizeof(*nm));
                bool *np = (bool *)realloc(pulled, nc * sizeof(*np));
                if (nm == NULL || np == NULL) {
                    if (nm != NULL) members = nm;
                    if (np != NULL) pulled = np;
                    lnk_err(err_buf, err_cap, "out of memory reading archive");
                    goto done;
                }
                members = nm;
                pulled = np;
                mcap = nc;
            }
            if (!c17_obj_deserialize(body, (size_t)msz, &members[mcnt], err_buf, err_cap)) {
                goto done;
            }
            pulled[mcnt] = false;
            ++mcnt;
        }
        off = next_off;
    }

    bool progress = true;
    while (progress) {
        progress = false;
        for (size_t m = 0U; m < mcnt; ++m) {
            if (pulled[m]) continue;
            bool needed = false;
            for (size_t s = 0U; s < members[m].sym_count; ++s) {
                if (members[m].syms[s].binding == C17_BIND_GLOBAL
                    && members[m].syms[s].section != C17_SEC_UNDEF
                    && objs_need_symbol(*objs_io, *obj_count_io, members[m].syms[s].name)) {
                    needed = true;
                    break;
                }
            }
            if (!needed) continue;
            if (*obj_count_io >= *obj_cap_io) {
                size_t nc = *obj_cap_io == 0U ? 16U : (*obj_cap_io * 2U);
                struct c17_obj *no = (struct c17_obj *)realloc(*objs_io, nc * sizeof(*no));
                if (no == NULL) {
                    lnk_err(err_buf, err_cap, "out of memory linking archive");
                    goto done;
                }
                *objs_io = no;
                *obj_cap_io = nc;
            }
            (*objs_io)[(*obj_count_io)++] = members[m];
            memset(&members[m], 0, sizeof(members[m]));
            pulled[m] = true;
            progress = true;
        }
    }
    ok = true;

done:
    for (size_t m = 0U; m < mcnt; ++m) {
        if (!pulled[m]) c17_obj_free(&members[m]);
    }
    free(members);
    free(pulled);
    return ok;
}

/* ---------- Package C17B Payload into 3-Segment W^X ELF64 (/lib/crt0.elf) ---------- */

bool c17_package_elf(
    const uint8_t *crt0_bytes,
    size_t crt0_size,
    const uint8_t *payload_bytes,
    size_t payload_size,
    struct c17_buf *elf_out,
    char *err_buf,
    size_t err_cap
)
{
    if (
        crt0_size < 64U + 3U * 56U
        || crt0_bytes[0] != 0x7fU || crt0_bytes[1] != 'E'
        || crt0_bytes[2] != 'L' || crt0_bytes[3] != 'F'
        || crt0_bytes[4] != 2U || crt0_bytes[5] != 1U
        || c17_read_u16(crt0_bytes + 16U) != 2U
        || c17_read_u16(crt0_bytes + 18U) != 243U
        || c17_read_u64(crt0_bytes + 32U) != 64U
        || c17_read_u16(crt0_bytes + 54U) != 56U
        || c17_read_u16(crt0_bytes + 56U) != 3U
    ) {
        lnk_err(err_buf, err_cap, "invalid crt0.elf runtime template");
        return false;
    }

    const size_t ph2_off = 64U + 2U * 56U;
    uint64_t seg0_memsz = c17_read_u64(crt0_bytes + 64U + 40U);
    uint64_t seg1_memsz = c17_read_u64(crt0_bytes + 64U + 56U + 40U);
    uint64_t seg2_off = c17_read_u64(crt0_bytes + ph2_off + 8U);
    uint64_t seg2_vaddr = c17_read_u64(crt0_bytes + ph2_off + 16U);
    uint64_t seg2_filesz = c17_read_u64(crt0_bytes + ph2_off + 32U);
    uint64_t seg2_memsz = c17_read_u64(crt0_bytes + ph2_off + 40U);

    if (
        payload_size == 0U
        || payload_size > 512U * 1024U
        || seg0_memsz > 512U * 1024U
        || seg1_memsz > 512U * 1024U
        || seg2_memsz > 512U * 1024U
        || (seg0_memsz % C17_PAGE_SIZE) != 0U
        || (seg1_memsz % C17_PAGE_SIZE) != 0U
        || (seg2_memsz % C17_PAGE_SIZE) != 0U
        || seg2_off > crt0_size
        || seg2_filesz > crt0_size - seg2_off
        || seg2_filesz > seg2_memsz
    ) {
        lnk_err(err_buf, err_cap, "malformed segment 2 or oversized payload in crt0.elf");
        return false;
    }

    /* Locate "MICROS_C17_ANCH\0" anchor inside Segment 2's file-backed .data bytes. */
    size_t anchor_off = 0U;
    bool found_anchor = false;

    for (size_t off = (size_t)seg2_off; off + 32U <= (size_t)(seg2_off + seg2_filesz); off += 8U) {
        if (memcmp(crt0_bytes + off, C17_ANCHOR_MAGIC, 16U) == 0) {
            anchor_off = off;
            found_anchor = true;
            break;
        }
    }
    if (!found_anchor) {
        lnk_err(err_buf, err_cap, "crt0.elf missing MICROS_C17_ANCH anchor");
        return false;
    }

    uint64_t payload_va = seg2_vaddr + seg2_memsz;
    uint64_t payload_pages = lnk_align_up(payload_size, C17_PAGE_SIZE);
    uint64_t new_seg2_filesz = seg2_memsz + payload_size;
    uint64_t new_seg2_memsz = seg2_memsz + payload_pages;
    uint64_t total_pages = (seg0_memsz + seg1_memsz + new_seg2_memsz) / C17_PAGE_SIZE;

    if (total_pages > 127U || seg2_off + new_seg2_filesz > 512U * 1024U) {
        lnk_err(err_buf, err_cap, "output executable exceeds 127-page / 512 KiB limit");
        return false;
    }

    /* Copy template up to end of Segment 2's file-backed data, zero-pad .bss, then append payload. */
    if (!c17_buf_append(elf_out, crt0_bytes, (size_t)(seg2_off + seg2_filesz))) {
        return false;
    }
    size_t bss_pad = (size_t)(seg2_memsz - seg2_filesz);

    if (bss_pad > 0U) {
        if (!c17_buf_reserve(elf_out, bss_pad)) {
            return false;
        }
        memset(elf_out->data + elf_out->len, 0, bss_pad);
        elf_out->len += bss_pad;
        elf_out->data[elf_out->len] = 0U;
    }
    if (!c17_buf_append(elf_out, payload_bytes, payload_size)) {
        return false;
    }

    /* Patch ELF header (clear stale section headers), Segment 2 sizes, and crt0 anchor. */
    c17_write_u64(elf_out->data + 40U, 0U); /* e_shoff = 0 */
    c17_write_u16(elf_out->data + 60U, 0U); /* e_shnum = 0 */
    c17_write_u16(elf_out->data + 62U, 0U); /* e_shstrndx = 0 */
    c17_write_u64(elf_out->data + ph2_off + 32U, new_seg2_filesz);
    c17_write_u64(elf_out->data + ph2_off + 40U, new_seg2_memsz);
    c17_write_u64(elf_out->data + anchor_off + 16U, payload_va);
    c17_write_u64(elf_out->data + anchor_off + 24U, payload_size);
    return true;
}
