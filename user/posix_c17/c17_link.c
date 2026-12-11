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

bool c17_link_payload(
    const struct c17_obj *objs,
    size_t obj_count,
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
                    char msg[192];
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

    struct lnk_global *main_g = lnk_find_global(globs, gcount, "main");

    if (main_g == NULL || !main_g->defined || main_g->section != C17_SEC_TEXT) {
        lnk_err(err_buf, err_cap, "undefined entry symbol 'main'");
        goto cleanup;
    }

    /* Pass 2: collect external symbols needing GOT slots / PLT trampolines. */
    for (size_t oi = 0U; oi < obj_count; ++oi) {
        for (size_t ri = 0U; ri < objs[oi].reloc_count; ++ri) {
            const struct c17_obj_reloc *r = &objs[oi].relocs[ri];
            const struct c17_obj_sym *s = &objs[oi].syms[r->sym_idx];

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

    /* Compute runtime layout offsets inside the single mmap region. */
    uint64_t text_pages = lnk_align_up(m_text.len > 0U ? m_text.len : 4U, C17_PAGE_SIZE);
    uint64_t ro_pages = m_rodata.len > 0U ? lnk_align_up(m_rodata.len, C17_PAGE_SIZE) : 0U;
    uint64_t ro_va = text_pages;
    uint64_t data_va = text_pages + ro_pages;
    uint64_t bss_va = data_va + lnk_align_up(m_data.len, 8U);

    /* Ensure .data is 8-byte aligned before .bss in runtime layout. */
    if (!c17_buf_align(&m_data, 8U)) goto cleanup;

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
            };
        }
        if (g->has_plt) {
            int64_t delta = (int64_t)(data_va + g->got_off) - (int64_t)g->plt_off;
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

            if (s->section != C17_SEC_UNDEF) {
                uint64_t sb = s->section == C17_SEC_TEXT ? o_text_base[oi]
                    : (s->section == C17_SEC_RODATA ? ro_va + o_ro_base[oi]
                    : (s->section == C17_SEC_DATA ? data_va + o_data_base[oi] : bss_va + o_bss_base[oi]));
                target_va = sb + s->value;
            } else {
                struct lnk_global *g = lnk_find_global(globs, gcount, s->name);
                if (g != NULL && g->defined) {
                    uint64_t sb = g->section == C17_SEC_TEXT ? 0U
                        : (g->section == C17_SEC_RODATA ? ro_va
                        : (g->section == C17_SEC_DATA ? data_va : bss_va));
                    target_va = sb + g->offset;
                } else {
                    is_ext = true;
                    ext_g = g;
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
                uint64_t pc = o_text_base[oi] + r->offset;
                uint32_t insn0 = c17_read_u32(m_text.data + pc);
                uint32_t rd = (insn0 >> 7) & 31U;
                int32_t hi20 = 0;
                int32_t lo12 = 0;

                if (!is_ext) {
                    int64_t delta = (int64_t)(target_va + (uint64_t)r->addend) - (int64_t)pc;
                    rv_split_pcrel(delta, &hi20, &lo12);
                    c17_write_u32(m_text.data + pc, rv_auipc(rd, hi20));
                    c17_write_u32(m_text.data + pc + 4U, rv_i_type(0x13U, rd, 0U, rd, lo12));
                } else {
                    int64_t delta = (int64_t)(data_va + ext_g->got_off) - (int64_t)pc;
                    rv_split_pcrel(delta, &hi20, &lo12);
                    c17_write_u32(m_text.data + pc, rv_auipc(rd, hi20));
                    /* Load 64-bit runtime pointer from GOT slot: ld rd, lo12(rd). */
                    c17_write_u32(m_text.data + pc + 4U, rv_i_type(0x03U, rd, 3U, rd, lo12));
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
                uint64_t pc = o_text_base[oi] + r->offset;
                uint64_t dest = is_ext ? ext_g->plt_off : (target_va + (uint64_t)r->addend);
                int64_t delta = (int64_t)dest - (int64_t)pc;
                int32_t hi20 = 0;
                int32_t lo12 = 0;

                rv_split_pcrel(delta, &hi20, &lo12);
                /* auipc t1(x6), hi20; jalr ra(x1), lo12(t1) */
                c17_write_u32(m_text.data + pc, rv_auipc(6U, hi20));
                c17_write_u32(m_text.data + pc + 4U, rv_i_type(0x67U, 1U, 0U, 6U, lo12));
            } else if (r->kind == C17_REL_ABS64) {
                if (r->section != C17_SEC_RODATA && r->section != C17_SEC_DATA) {
                    lnk_err(err_buf, err_cap, "invalid ABS64 relocation section");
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
                    };
                }
            }
        }
    }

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
        && c17_buf_put_u32(payload_out, (uint32_t)main_g->offset)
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

cleanup:
    c17_buf_free(&m_text);
    c17_buf_free(&m_rodata);
    c17_buf_free(&m_data);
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
