#include "user/posix_c17/c17_core.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* RISC-V64 register numbers */
enum {
    R_ZERO = 0,
    R_RA = 1,
    R_SP = 2,
    R_T0 = 5,
    R_T1 = 6,
    R_T2 = 7,
    R_S0 = 8,
    R_A0 = 10,
    R_A1 = 11,
    R_A2 = 12,
    R_A3 = 13,
    R_A4 = 14,
    R_A5 = 15,
    R_A6 = 16,
    R_A7 = 17,
    R_T3 = 28,
    R_T4 = 29,
};

static const char *const rv_rname[32] = {
    "zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
    "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
    "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
    "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
};

struct cg_label {
    char *name;
    bool defined;
    size_t offset; /* byte offset in .text */
};

struct cg_jfix {
    size_t insn_off; /* byte offset of jal instruction in .text */
    size_t label_idx;
};

struct cg_loop {
    size_t break_lbl;
    size_t cont_lbl;
    bool has_cont;
};

struct cg_state {
    struct c17_obj *obj;
    struct c17_buf *asm_out;
    const struct c17_func *cur_func;
    size_t ret_lbl;

    struct cg_label *labels;
    size_t lbl_count;
    size_t lbl_cap;

    struct cg_jfix *jfixes;
    size_t jfix_count;
    size_t jfix_cap;

    struct cg_loop loops[64];
    size_t loop_depth;

    int next_lbl_id;
    int opt_level;
    bool emit_debug;
    uint32_t last_dbg_file;
    uint32_t last_dbg_line;
    uint8_t last_dbg_stmt;
    char *err_buf;
    size_t err_cap;
    bool failed;
};

static void cg_err(struct cg_state *cg, const char *msg)
{
    if (!cg->failed && cg->err_buf != NULL && cg->err_cap > 0U) {
        (void)snprintf(cg->err_buf, cg->err_cap, "codegen error: %s", msg);
    }
    cg->failed = true;
}

static void cg_asm(struct cg_state *cg, const char *fmt, ...)
{
    if (cg->asm_out == NULL) return;
    char line[160];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t take = (size_t)n < sizeof(line) ? (size_t)n : (sizeof(line) - 1U);
        (void)c17_buf_append(cg->asm_out, line, take);
    }
}

/* ---------- Object Symbol & Relocation Helpers ---------- */

static uint32_t cg_get_or_add_sym(
    struct cg_state *cg,
    const char *name,
    uint8_t section,
    uint8_t binding,
    uint64_t value,
    bool define
)
{
    struct c17_obj *o = cg->obj;

    for (size_t i = 0U; i < o->sym_count; ++i) {
        if (strcmp(o->syms[i].name, name) == 0) {
            if (define) {
                o->syms[i].section = section;
                o->syms[i].binding = binding;
                o->syms[i].value = value;
            }
            return (uint32_t)i;
        }
    }
    char *ncopy = c17_strdup(name);
    if (ncopy == NULL) {
        cg_err(cg, "out of memory");
        return 0U;
    }
    if (o->sym_count >= o->sym_cap) {
        size_t nc = o->sym_cap == 0U ? 64U : o->sym_cap * 2U;
        struct c17_obj_sym *ns = (struct c17_obj_sym *)realloc(o->syms, nc * sizeof(*ns));
        if (ns == NULL) {
            free(ncopy);
            cg_err(cg, "out of memory");
            return 0U;
        }
        o->syms = ns;
        o->sym_cap = nc;
    }
    uint32_t idx = (uint32_t)o->sym_count++;
    o->syms[idx] = (struct c17_obj_sym){
        .name = ncopy,
        .section = section,
        .binding = binding,
        .value = value,
    };
    return idx;
}

static void cg_add_reloc(
    struct cg_state *cg,
    uint8_t section,
    uint8_t kind,
    const char *sym_name,
    uint64_t offset,
    int64_t addend
)
{
    struct c17_obj *o = cg->obj;
    uint32_t sidx = cg_get_or_add_sym(cg, sym_name, C17_SEC_UNDEF, C17_BIND_GLOBAL, 0U, false);

    if (o->reloc_count >= o->reloc_cap) {
        size_t nc = o->reloc_cap == 0U ? 64U : o->reloc_cap * 2U;
        struct c17_obj_reloc *nr = (struct c17_obj_reloc *)realloc(o->relocs, nc * sizeof(*nr));
        if (nr == NULL) {
            cg_err(cg, "out of memory");
            return;
        }
        o->relocs = nr;
        o->reloc_cap = nc;
    }
    o->relocs[o->reloc_count++] = (struct c17_obj_reloc){
        .section = section,
        .kind = kind,
        .sym_idx = sidx,
        .offset = offset,
        .addend = addend,
    };
}

/* ---------- Local Branch Labels & Backpatching ---------- */

static size_t cg_new_label(struct cg_state *cg, const char *name_opt)
{
    char nb[64];

    if (name_opt == NULL) {
        (void)snprintf(nb, sizeof(nb), ".L%d", cg->next_lbl_id++);
        name_opt = nb;
    } else {
        for (size_t i = 0U; i < cg->lbl_count; ++i) {
            if (strcmp(cg->labels[i].name, name_opt) == 0) {
                return i;
            }
        }
    }
    char *ncopy = c17_strdup(name_opt);
    if (ncopy == NULL) {
        cg_err(cg, "out of memory");
        return 0U;
    }
    if (cg->lbl_count >= cg->lbl_cap) {
        size_t nc = cg->lbl_cap == 0U ? 64U : cg->lbl_cap * 2U;
        struct cg_label *nl = (struct cg_label *)realloc(cg->labels, nc * sizeof(*nl));
        if (nl == NULL) {
            free(ncopy);
            cg_err(cg, "out of memory");
            return 0U;
        }
        cg->labels = nl;
        cg->lbl_cap = nc;
    }
    size_t idx = cg->lbl_count++;
    cg->labels[idx] = (struct cg_label){.name = ncopy, .defined = false, .offset = 0U};
    return idx;
}

static size_t cg_user_label(struct cg_state *cg, const char *user_lbl)
{
    char full[128];
    (void)snprintf(full, sizeof(full), ".Lu_%s_%s", cg->cur_func->name, user_lbl);
    return cg_new_label(cg, full);
}

static size_t cg_case_label(struct cg_state *cg, int case_id)
{
    char full[64];
    (void)snprintf(full, sizeof(full), ".Lc_%d", case_id);
    return cg_new_label(cg, full);
}

static void cg_define_label(struct cg_state *cg, size_t idx)
{
    if (idx < cg->lbl_count) {
        cg->labels[idx].defined = true;
        cg->labels[idx].offset = cg->obj->text.len;
        cg_asm(cg, "%s:\n", cg->labels[idx].name);
    }
}

static void cg_emit_u32(struct cg_state *cg, uint32_t insn)
{
    if (!c17_buf_put_u32(&cg->obj->text, insn)) {
        cg_err(cg, "out of memory");
    }
}

/* ---------- RV64IM Instruction Emitters ---------- */

static uint32_t enc_r(uint32_t op, uint32_t rd, uint32_t f3, uint32_t rs1, uint32_t rs2, uint32_t f7)
{
    return ((f7 & 0x7fU) << 25) | ((rs2 & 31U) << 20) | ((rs1 & 31U) << 15)
        | ((f3 & 7U) << 12) | ((rd & 31U) << 7) | (op & 0x7fU);
}

static uint32_t enc_i(uint32_t op, uint32_t rd, uint32_t f3, uint32_t rs1, int32_t imm)
{
    return (((uint32_t)imm & 0xfffU) << 20) | ((rs1 & 31U) << 15)
        | ((f3 & 7U) << 12) | ((rd & 31U) << 7) | (op & 0x7fU);
}

static uint32_t enc_s(uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t imm)
{
    uint32_t u = (uint32_t)imm;
    return (((u >> 5) & 0x7fU) << 25) | ((rs2 & 31U) << 20) | ((rs1 & 31U) << 15)
        | ((f3 & 7U) << 12) | ((u & 0x1fU) << 7) | 0x23U;
}

static uint32_t enc_b(uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t imm)
{
    uint32_t u = (uint32_t)imm;
    return (((u >> 12) & 1U) << 31) | (((u >> 5) & 0x3fU) << 25)
        | ((rs2 & 31U) << 20) | ((rs1 & 31U) << 15) | ((f3 & 7U) << 12)
        | (((u >> 1) & 0xfU) << 8) | (((u >> 11) & 1U) << 7) | 0x63U;
}

static uint32_t enc_u(uint32_t op, uint32_t rd, int32_t imm_hi)
{
    return ((uint32_t)imm_hi & 0xfffff000U) | ((rd & 31U) << 7) | (op & 0x7fU);
}

static uint32_t enc_j(uint32_t rd, int32_t imm)
{
    uint32_t u = (uint32_t)imm;
    return (((u >> 20) & 1U) << 31) | (((u >> 1) & 0x3ffU) << 21)
        | (((u >> 11) & 1U) << 20) | (((u >> 12) & 0xffU) << 12)
        | ((rd & 31U) << 7) | 0x6fU;
}

static void emit_addi(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t imm)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 0U, rs1, imm));
    cg_asm(cg, "  addi %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], imm);
}

static void emit_addiw(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t imm)
{
    cg_emit_u32(cg, enc_i(0x1bU, rd, 0U, rs1, imm));
    cg_asm(cg, "  addiw %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], imm);
}

static void emit_ori(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t imm)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 6U, rs1, imm));
    cg_asm(cg, "  ori %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], imm);
}

static void emit_andi(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t imm)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 7U, rs1, imm));
    cg_asm(cg, "  andi %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], imm);
}

static void emit_xori(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t imm)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 4U, rs1, imm));
    cg_asm(cg, "  xori %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], imm);
}

static void emit_sltiu(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t imm)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 3U, rs1, imm));
    cg_asm(cg, "  sltiu %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], imm);
}

static void emit_slli(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t sh)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 1U, rs1, sh & 63));
    cg_asm(cg, "  slli %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], sh & 63);
}

static void emit_srli(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t sh)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 5U, rs1, sh & 63));
    cg_asm(cg, "  srli %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], sh & 63);
}

static void emit_srai(struct cg_state *cg, uint32_t rd, uint32_t rs1, int32_t sh)
{
    cg_emit_u32(cg, enc_i(0x13U, rd, 5U, rs1, 0x400 | (sh & 63)));
    cg_asm(cg, "  srai %s, %s, %d\n", rv_rname[rd], rv_rname[rs1], sh & 63);
}

static void emit_lui(struct cg_state *cg, uint32_t rd, int32_t hi20)
{
    cg_emit_u32(cg, enc_u(0x37U, rd, hi20));
    cg_asm(cg, "  lui %s, 0x%x\n", rv_rname[rd], ((uint32_t)hi20 >> 12) & 0xfffffU);
}

static void emit_op(
    struct cg_state *cg, const char *mnem, uint32_t op, uint32_t rd,
    uint32_t f3, uint32_t rs1, uint32_t rs2, uint32_t f7
)
{
    cg_emit_u32(cg, enc_r(op, rd, f3, rs1, rs2, f7));
    cg_asm(cg, "  %s %s, %s, %s\n", mnem, rv_rname[rd], rv_rname[rs1], rv_rname[rs2]);
}

static void emit_ld_off(struct cg_state *cg, uint32_t rd, uint32_t f3, uint32_t rs1, int32_t off)
{
    static const char *const mnems[8] = {"lb", "lh", "lw", "ld", "lbu", "lhu", "lwu", "ld"};
    cg_emit_u32(cg, enc_i(0x03U, rd, f3, rs1, off));
    cg_asm(cg, "  %s %s, %d(%s)\n", mnems[f3 & 7U], rv_rname[rd], off, rv_rname[rs1]);
}

static void emit_st_off(struct cg_state *cg, uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t off)
{
    static const char *const mnems[4] = {"sb", "sh", "sw", "sd"};
    cg_emit_u32(cg, enc_s(f3, rs1, rs2, off));
    cg_asm(cg, "  %s %s, %d(%s)\n", mnems[f3 & 3U], rv_rname[rs2], off, rv_rname[rs1]);
}

static void emit_li(struct cg_state *cg, uint32_t rd, int64_t val)
{
    if (val >= -2048LL && val <= 2047LL) {
        emit_addi(cg, rd, R_ZERO, (int32_t)val);
        return;
    }
    if (val >= -2147483648LL && val <= 2147481599LL) {
        int32_t hi = (int32_t)((val + 0x800LL) & ~0xfffLL);
        int32_t lo = (int32_t)(val - (int64_t)hi);
        emit_lui(cg, rd, hi);
        if (lo != 0) {
            emit_addiw(cg, rd, rd, lo);
        }
        return;
    }
    /* Universal 64-bit constant builder: top 20 bits + 4 x 11-bit chunks. */
    uint64_t u = (uint64_t)val;
    int32_t top20 = (int32_t)((int64_t)u >> 44);
    int32_t hi = (int32_t)(((int64_t)top20 + 0x800LL) & ~0xfffLL);
    int32_t lo = top20 - hi;

    if (hi != 0) {
        emit_lui(cg, rd, hi);
        if (lo != 0) emit_addiw(cg, rd, rd, lo);
    } else {
        emit_addi(cg, rd, R_ZERO, lo);
    }
    for (int shift = 33; shift >= 0; shift -= 11) {
        int32_t chunk = (int32_t)((u >> (unsigned)shift) & 0x7ffU);
        emit_slli(cg, rd, rd, 11);
        if (chunk != 0) {
            emit_ori(cg, rd, rd, chunk);
        }
    }
}

static void emit_add_imm(struct cg_state *cg, uint32_t rd, uint32_t rs1, int64_t imm, uint32_t scratch)
{
    if (imm == 0) {
        if (rd != rs1) emit_addi(cg, rd, rs1, 0);
        return;
    }
    if (imm >= -2048LL && imm <= 2047LL) {
        emit_addi(cg, rd, rs1, (int32_t)imm);
        return;
    }
    emit_li(cg, scratch, imm);
    emit_op(cg, "add", 0x33U, rd, 0U, rs1, scratch, 0x00U);
}

static void emit_j(struct cg_state *cg, size_t label_idx)
{
    if (cg->jfix_count >= cg->jfix_cap) {
        size_t nc = cg->jfix_cap == 0U ? 64U : cg->jfix_cap * 2U;
        struct cg_jfix *nj = (struct cg_jfix *)realloc(cg->jfixes, nc * sizeof(*nj));
        if (nj == NULL) { cg_err(cg, "out of memory"); return; }
        cg->jfixes = nj;
        cg->jfix_cap = nc;
    }
    cg->jfixes[cg->jfix_count++] = (struct cg_jfix){
        .insn_off = cg->obj->text.len,
        .label_idx = label_idx,
    };
    cg_emit_u32(cg, enc_j(R_ZERO, 0));
    cg_asm(cg, "  j %s\n", cg->labels[label_idx].name);
}

/* Long-range conditional jumps (invert 1-insn branch over jal -> always +/- 1 MiB range). */
static void emit_jz(struct cg_state *cg, uint32_t reg, size_t label_idx)
{
    cg_emit_u32(cg, enc_b(1U, reg, R_ZERO, 8)); /* bne reg, zero, +8 */
    cg_asm(cg, "  bne %s, zero, .+8\n", rv_rname[reg]);
    emit_j(cg, label_idx);
}

static void emit_jnz(struct cg_state *cg, uint32_t reg, size_t label_idx)
{
    cg_emit_u32(cg, enc_b(0U, reg, R_ZERO, 8)); /* beq reg, zero, +8 */
    cg_asm(cg, "  beq %s, zero, .+8\n", rv_rname[reg]);
    emit_j(cg, label_idx);
}

static void emit_jeq(struct cg_state *cg, uint32_t r1, uint32_t r2, size_t label_idx)
{
    cg_emit_u32(cg, enc_b(1U, r1, r2, 8)); /* bne r1, r2, +8 */
    cg_asm(cg, "  bne %s, %s, .+8\n", rv_rname[r1], rv_rname[r2]);
    emit_j(cg, label_idx);
}

static void emit_push(struct cg_state *cg, uint32_t reg)
{
    emit_addi(cg, R_SP, R_SP, -16);
    emit_st_off(cg, 3U, R_SP, reg, 0);
}

static void emit_pop(struct cg_state *cg, uint32_t reg)
{
    emit_ld_off(cg, reg, 3U, R_SP, 0);
    emit_addi(cg, R_SP, R_SP, 16);
}

static void emit_sym_addr(struct cg_state *cg, uint32_t rd, const char *sym_name, int64_t addend)
{
    cg_add_reloc(cg, C17_SEC_TEXT, C17_REL_ADDR_PAIR, sym_name, cg->obj->text.len, addend);
    cg_emit_u32(cg, enc_u(0x17U, rd, 0)); /* auipc rd, 0 */
    cg_emit_u32(cg, enc_i(0x13U, rd, 0U, rd, 0)); /* addi rd, rd, 0 (or patched to ld for extern) */
    cg_asm(cg, "  la %s, %s\n", rv_rname[rd], sym_name);
}

static void emit_direct_call(struct cg_state *cg, const char *sym_name)
{
    cg_add_reloc(cg, C17_SEC_TEXT, C17_REL_CALL_PAIR, sym_name, cg->obj->text.len, 0);
    cg_emit_u32(cg, enc_u(0x17U, R_T1, 0)); /* auipc t1, 0 */
    cg_emit_u32(cg, enc_i(0x67U, R_RA, 0U, R_T1, 0)); /* jalr ra, 0(t1) */
    cg_asm(cg, "  call %s\n", sym_name);
}

/* ---------- Load / Store / Cast Helpers ---------- */

static bool cg_is_fp(const struct c17_type *ty)
{
    return ty != NULL && (ty->kind == TY_FLOAT || ty->kind == TY_DOUBLE);
}

static void cg_fp_to_bool_a0(struct cg_state *cg, const struct c17_type *ty)
{
    emit_addi(cg, R_A1, R_ZERO, 0);
    emit_direct_call(cg, (ty != NULL && ty->kind == TY_FLOAT) ? "__nesf2" : "__nedf2");
    emit_op(cg, "sltu", 0x33U, R_A0, 3U, R_ZERO, R_A0, 0x00U);
}

static void cg_load_scalar_off(
    struct cg_state *cg,
    uint32_t dst,
    uint32_t base,
    int32_t off,
    const struct c17_type *ty
)
{
    if (ty == NULL || ty->kind == TY_ARRAY || ty->kind == TY_FUNC
        || ty->kind == TY_STRUCT || ty->kind == TY_UNION || ty->kind == TY_VOID) {
        if (off != 0 || dst != base) emit_addi(cg, dst, base, off);
        return;
    }
    if (ty->kind == TY_BOOL || (ty->kind == TY_CHAR && ty->is_unsigned)) {
        emit_ld_off(cg, dst, 4U, base, off); /* lbu */
    } else if (ty->kind == TY_CHAR) {
        emit_ld_off(cg, dst, 0U, base, off); /* lb */
    } else if (ty->kind == TY_SHORT && ty->is_unsigned) {
        emit_ld_off(cg, dst, 5U, base, off); /* lhu */
    } else if (ty->kind == TY_SHORT) {
        emit_ld_off(cg, dst, 1U, base, off); /* lh */
    } else if (ty->kind == TY_FLOAT || (ty->kind == TY_INT && ty->is_unsigned)) {
        emit_ld_off(cg, dst, 6U, base, off); /* lwu */
    } else if (ty->kind == TY_INT) {
        emit_ld_off(cg, dst, 2U, base, off); /* lw */
    } else {
        emit_ld_off(cg, dst, 3U, base, off); /* ld */
    }
}

static bool cg_is_direct_local_scalar(const struct c17_node *n, int32_t *off_out)
{
    if (n == NULL || n->kind != ND_VAR || n->var == NULL || !n->var->is_local
        || n->type == NULL || n->type->kind == TY_ARRAY || n->type->kind == TY_FUNC
        || n->type->kind == TY_STRUCT || n->type->kind == TY_UNION || n->type->kind == TY_VOID) {
        return false;
    }
    if (n->var->stack_off < -2048 || n->var->stack_off > 2047) {
        return false;
    }
    if (off_out != NULL) *off_out = (int32_t)n->var->stack_off;
    return true;
}

static void cg_store_scalar_off(
    struct cg_state *cg,
    uint32_t base,
    uint32_t src,
    int32_t off,
    const struct c17_type *ty
)
{
    if (ty == NULL || ty->kind == TY_VOID) return;
    if (ty->kind == TY_BOOL) {
        emit_sltiu(cg, src, src, 1);
        emit_xori(cg, src, src, 1);
        emit_st_off(cg, 0U, base, src, off);
    } else if (ty->size == 1U) {
        emit_st_off(cg, 0U, base, src, off);
    } else if (ty->size == 2U) {
        emit_st_off(cg, 1U, base, src, off);
    } else if (ty->size == 4U) {
        emit_st_off(cg, 2U, base, src, off);
    } else {
        emit_st_off(cg, 3U, base, src, off);
    }
}

static void cg_load_from_a0(struct cg_state *cg, const struct c17_type *ty)
{
    if (ty == NULL || ty->kind == TY_ARRAY || ty->kind == TY_FUNC
        || ty->kind == TY_STRUCT || ty->kind == TY_UNION || ty->kind == TY_VOID) {
        return; /* Address stays in a0 */
    }
    cg_load_scalar_off(cg, R_A0, R_A0, 0, ty);
}

/* Copy `size` bytes from src (R_T3) to dst (R_T0) without touching a0..a7 or clobbering t0. */
static void cg_memcpy_t3_to_t0(struct cg_state *cg, size_t size)
{
    if (size == 0U) return;
    size_t l_loop = cg_new_label(cg, NULL);
    size_t l_done = cg_new_label(cg, NULL);
    emit_li(cg, R_T1, (int64_t)size);
    emit_addi(cg, R_T2, R_T0, 0); /* dst cursor */
    cg_define_label(cg, l_loop);
    emit_jz(cg, R_T1, l_done);
    emit_ld_off(cg, R_T4, 4U, R_T3, 0); /* lbu t4, 0(t3) */
    emit_st_off(cg, 0U, R_T2, R_T4, 0); /* sb t4, 0(t2) */
    emit_addi(cg, R_T2, R_T2, 1);
    emit_addi(cg, R_T3, R_T3, 1);
    emit_addi(cg, R_T1, R_T1, -1);
    emit_j(cg, l_loop);
    cg_define_label(cg, l_done);
}

/* Load 1..8 bytes little-endian from (base + byte_off) into dst without over-reading. */
static void cg_load_bytes_to_reg(
    struct cg_state *cg,
    uint32_t dst,
    uint32_t base,
    int32_t byte_off,
    size_t count,
    uint32_t tmp1,
    uint32_t tmp2
)
{
    if (count == 0U) {
        emit_addi(cg, dst, R_ZERO, 0);
        return;
    }
    if (count == 8U) { emit_ld_off(cg, dst, 3U, base, byte_off); return; }
    if (count == 4U) { emit_ld_off(cg, dst, 6U, base, byte_off); return; }
    if (count == 2U) { emit_ld_off(cg, dst, 5U, base, byte_off); return; }
    if (count == 1U) { emit_ld_off(cg, dst, 4U, base, byte_off); return; }
    emit_ld_off(cg, tmp1, 4U, base, byte_off + (int32_t)(count - 1U));
    for (size_t b = count - 1U; b > 0U; --b) {
        emit_slli(cg, tmp1, tmp1, 8);
        emit_ld_off(cg, tmp2, 4U, base, byte_off + (int32_t)(b - 1U));
        emit_op(cg, "or", 0x33U, tmp1, 6U, tmp1, tmp2, 0x00U);
    }
    emit_addi(cg, dst, tmp1, 0);
}

/* Store low 1..8 bytes little-endian of src to (base + byte_off) without over-writing or clobbering src. */
static void cg_store_reg_to_bytes(
    struct cg_state *cg,
    uint32_t src,
    uint32_t base,
    int32_t byte_off,
    size_t count,
    uint32_t tmp
)
{
    if (count == 0U) return;
    if (count == 8U) { emit_st_off(cg, 3U, base, src, byte_off); return; }
    if (count == 4U) { emit_st_off(cg, 2U, base, src, byte_off); return; }
    if (count == 2U) { emit_st_off(cg, 1U, base, src, byte_off); return; }
    if (count == 1U) { emit_st_off(cg, 0U, base, src, byte_off); return; }
    emit_addi(cg, tmp, src, 0);
    for (size_t b = 0U; b < count; ++b) {
        emit_st_off(cg, 0U, base, tmp, byte_off + (int32_t)b);
        if (b + 1U < count) emit_srli(cg, tmp, tmp, 8);
    }
}

static void cg_ld_u64_off_any(
    struct cg_state *cg, uint32_t rd, uint32_t base, int64_t off, uint32_t scratch
)
{
    if (off >= -2048LL && off <= 2047LL) {
        emit_ld_off(cg, rd, 3U, base, (int32_t)off);
        return;
    }
    emit_add_imm(cg, scratch, base, off, scratch);
    emit_ld_off(cg, rd, 3U, scratch, 0);
}

static void cg_st_u64_off_any(
    struct cg_state *cg, uint32_t base, uint32_t rs, int64_t off, uint32_t scratch
)
{
    if (off >= -2048LL && off <= 2047LL) {
        emit_st_off(cg, 3U, base, rs, (int32_t)off);
        return;
    }
    emit_add_imm(cg, scratch, base, off, scratch);
    emit_st_off(cg, 3U, scratch, rs, 0);
}

static void cg_load_bf_unit(struct cg_state *cg, uint32_t dst, uint32_t base, size_t unit_sz)
{
    if (unit_sz == 1U) emit_ld_off(cg, dst, 4U, base, 0);      /* lbu */
    else if (unit_sz == 2U) emit_ld_off(cg, dst, 5U, base, 0); /* lhu */
    else if (unit_sz == 4U) emit_ld_off(cg, dst, 6U, base, 0); /* lwu */
    else emit_ld_off(cg, dst, 3U, base, 0);                    /* ld */
}

static void cg_store_bf_unit(struct cg_state *cg, uint32_t base, uint32_t src, size_t unit_sz)
{
    if (unit_sz == 1U) emit_st_off(cg, 0U, base, src, 0);      /* sb */
    else if (unit_sz == 2U) emit_st_off(cg, 1U, base, src, 0); /* sh */
    else if (unit_sz == 4U) emit_st_off(cg, 2U, base, src, 0); /* sw */
    else emit_st_off(cg, 3U, base, src, 0);                    /* sd */
}

/* Store value in a0 to address in t0. */
static void cg_store_a0_to_t0(struct cg_state *cg, const struct c17_type *ty)
{
    if (ty == NULL || ty->kind == TY_VOID) return;
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        /* Copy ty->size bytes from src(a0) to dst(t0). */
        if (ty->size == 0U) return;
        emit_addi(cg, R_T3, R_A0, 0);
        cg_memcpy_t3_to_t0(cg, ty->size);
        emit_addi(cg, R_A0, R_T0, 0);
        return;
    }
    if (ty->kind == TY_BOOL) {
        emit_sltiu(cg, R_A0, R_A0, 1);
        emit_xori(cg, R_A0, R_A0, 1);
        emit_st_off(cg, 0U, R_T0, R_A0, 0);
    } else if (ty->size == 1U) {
        emit_st_off(cg, 0U, R_T0, R_A0, 0); /* sb */
    } else if (ty->size == 2U) {
        emit_st_off(cg, 1U, R_T0, R_A0, 0); /* sh */
    } else if (ty->size == 4U) {
        emit_st_off(cg, 2U, R_T0, R_A0, 0); /* sw */
    } else {
        emit_st_off(cg, 3U, R_T0, R_A0, 0); /* sd */
    }
}

static void cg_cast_a0(
    struct cg_state *cg,
    const struct c17_type *from,
    const struct c17_type *to
)
{
    if (to == NULL || to->kind == TY_VOID) return;
    bool from_fp = cg_is_fp(from);
    bool to_fp = cg_is_fp(to);

    if (from_fp && to_fp) {
        if (from->kind == TY_FLOAT && to->kind == TY_DOUBLE) {
            emit_direct_call(cg, "__extendsfdf2");
        } else if (from->kind == TY_DOUBLE && to->kind == TY_FLOAT) {
            emit_direct_call(cg, "__truncdfsf2");
        }
        return;
    }
    if (!from_fp && to_fp) {
        bool u64 = (from != NULL && from->size == 8U && from->is_unsigned);
        bool s64 = (from != NULL && from->size == 8U && !from->is_unsigned);
        bool u32 = (from != NULL && from->size == 4U && from->is_unsigned);
        if (to->kind == TY_DOUBLE) {
            if (u64) emit_direct_call(cg, "__floatundidf");
            else if (s64) emit_direct_call(cg, "__floatdidf");
            else if (u32) emit_direct_call(cg, "__floatunsidf");
            else emit_direct_call(cg, "__floatsidf");
        } else {
            if (u64) emit_direct_call(cg, "__floatundisf");
            else if (s64) emit_direct_call(cg, "__floatdisf");
            else if (u32) emit_direct_call(cg, "__floatunsisf");
            else emit_direct_call(cg, "__floatsisf");
        }
        return;
    }
    if (from_fp && !to_fp) {
        if (to->kind == TY_BOOL) {
            cg_fp_to_bool_a0(cg, from);
            return;
        }
        if (from->kind == TY_DOUBLE) {
            if (to->size == 8U) {
                emit_direct_call(cg, to->is_unsigned ? "__fixunsdfdi" : "__fixdfdi");
            } else if (to->size == 4U && to->is_unsigned) {
                emit_direct_call(cg, "__fixunsdfsi");
            } else {
                emit_direct_call(cg, "__fixdfsi");
            }
        } else {
            if (to->size == 8U) {
                emit_direct_call(cg, to->is_unsigned ? "__fixunssfdi" : "__fixsfdi");
            } else if (to->size == 4U && to->is_unsigned) {
                emit_direct_call(cg, "__fixunssfsi");
            } else {
                emit_direct_call(cg, "__fixsfsi");
            }
        }
        /* Fall through to mask/sign-extend sub-word integers (char/short/uint). */
    }
    if (to->kind == TY_BOOL) {
        emit_sltiu(cg, R_A0, R_A0, 1);
        emit_xori(cg, R_A0, R_A0, 1);
    } else if (to->kind == TY_CHAR) {
        if (to->is_unsigned) {
            emit_andi(cg, R_A0, R_A0, 0xff);
        } else {
            emit_slli(cg, R_A0, R_A0, 56);
            emit_srai(cg, R_A0, R_A0, 56);
        }
    } else if (to->kind == TY_SHORT) {
        emit_slli(cg, R_A0, R_A0, 48);
        if (to->is_unsigned) emit_srli(cg, R_A0, R_A0, 48);
        else emit_srai(cg, R_A0, R_A0, 48);
    } else if (to->kind == TY_INT) {
        if (to->is_unsigned) {
            emit_slli(cg, R_A0, R_A0, 32);
            emit_srli(cg, R_A0, R_A0, 32);
        } else {
            emit_addiw(cg, R_A0, R_A0, 0); /* sext.w */
        }
    }
}

/* ---------- Expression & Statement Code Generation ---------- */

static void cg_expr(struct cg_state *cg, const struct c17_node *n);
static void cg_stmt(struct cg_state *cg, const struct c17_node *n);

static void cg_cond_to_bool(struct cg_state *cg, const struct c17_node *cond)
{
    cg_expr(cg, cond);
    if (cond != NULL && cg_is_fp(cond->type)) {
        cg_fp_to_bool_a0(cg, cond->type);
    }
}

static void cg_addr(struct cg_state *cg, const struct c17_node *n)
{
    if (n == NULL) return;
    switch (n->kind) {
    case ND_VAR:
        if (n->var->is_local) {
            emit_add_imm(cg, R_A0, R_S0, (int64_t)n->var->stack_off, R_T0);
        } else {
            emit_sym_addr(cg, R_A0, n->var->name, 0);
        }
        return;
    case ND_STR:
        emit_sym_addr(cg, R_A0, n->str_label, 0);
        return;
    case ND_DEREF:
        cg_expr(cg, n->lhs);
        return;
    case ND_MEMBER:
        cg_addr(cg, n->lhs);
        if (n->member != NULL && n->member->offset > 0U) {
            emit_add_imm(cg, R_A0, R_A0, (int64_t)n->member->offset, R_T0);
        }
        return;
    case ND_COMMA:
        cg_expr(cg, n->lhs);
        cg_addr(cg, n->rhs);
        return;
    case ND_CALL:
    case ND_TERNARY:
    case ND_VA_ARG:
    case ND_ASSIGN:
        if (n->type != NULL && (n->type->kind == TY_STRUCT || n->type->kind == TY_UNION)) {
            cg_expr(cg, n);
            return;
        }
        cg_err(cg, "expression is not an lvalue");
        return;
    case ND_STMT_EXPR:
        if (!n->is_lvalue) {
            cg_err(cg, "expression is not an lvalue");
            return;
        }
        for (const struct c17_node *s = n->body; s != NULL; s = s->next) {
            if (s->next == NULL && s->kind == ND_EXPR_STMT) {
                cg_addr(cg, s->lhs);
                return;
            }
            cg_stmt(cg, s);
        }
        cg_err(cg, "expression is not an lvalue");
        return;
    default:
        cg_err(cg, "expression is not an lvalue");
        return;
    }
}

struct cg_call_scratch {
    const struct c17_node *arg_arr[32];
    int64_t slot_pos[68];
};

static void cg_call(struct cg_state *cg, const struct c17_node *n)
{
    struct cg_call_scratch *sc = (struct cg_call_scratch *)calloc(1U, sizeof(*sc));
    if (sc == NULL) {
        cg_err(cg, "out of memory");
        return;
    }
    size_t argc = 0U;

    for (const struct c17_node *a = n->args; a != NULL; a = a->next) {
        if (argc >= 32U) {
            free(sc);
            cg_err(cg, "too many call arguments (max 32)");
            return;
        }
        sc->arg_arr[argc++] = a;
    }
    bool is_direct = (n->lhs->kind == ND_VAR && n->lhs->var != NULL && n->lhs->var->is_func);
    bool ret_agg = (n->type != NULL && (n->type->kind == TY_STRUCT || n->type->kind == TY_UNION));
    bool ret_sret = (ret_agg && n->type->size > 16U);

    const struct c17_type *ft = n->lhs->type;
    if (ft != NULL && ft->kind == TY_PTR && ft->base != NULL && ft->base->kind == TY_FUNC) {
        ft = ft->base;
    }
    size_t fixed_params = 0U;
    bool callee_variadic = false;
    if (ft != NULL && ft->kind == TY_FUNC && ft->is_variadic) {
        callee_variadic = true;
        for (const struct c17_param *pm = ft->params; pm != NULL; pm = pm->next) {
            ++fixed_params;
        }
    }

    size_t nslots = 0U;
    int64_t pushed_bytes = 0;
    int64_t fn_pos = 0;

    if (!is_direct) {
        cg_expr(cg, n->lhs);
        emit_push(cg, R_A0);
        pushed_bytes += 16;
        fn_pos = pushed_bytes;
    }
    if (ret_sret) {
        if (n->ret_var == NULL) {
            free(sc);
            cg_err(cg, "missing return temporary for struct/union call");
            return;
        }
        emit_add_imm(cg, R_A0, R_S0, (int64_t)n->ret_var->stack_off, R_T0);
        emit_push(cg, R_A0);
        pushed_bytes += 16;
        sc->slot_pos[nslots++] = pushed_bytes;
    }
    for (size_t i = 0U; i < argc; ++i) {
        const struct c17_type *aty = sc->arg_arr[i]->type;
        if (aty != NULL && (aty->kind == TY_STRUCT || aty->kind == TY_UNION)) {
            size_t sz = aty->size;
            if (sz == 0U) {
                cg_expr(cg, sc->arg_arr[i]);
                continue;
            }
            if (sz <= 8U) {
                if (nslots >= 66U) { free(sc); cg_err(cg, "too many call argument slots"); return; }
                cg_expr(cg, sc->arg_arr[i]);
                cg_load_bytes_to_reg(cg, R_A0, R_A0, 0, sz, R_T3, R_T4);
                emit_push(cg, R_A0);
                pushed_bytes += 16;
                sc->slot_pos[nslots++] = pushed_bytes;
            } else if (sz <= 16U) {
                bool is_va_arg = (callee_variadic && i >= fixed_params);
                if (aty->align >= 16U && (is_va_arg || nslots >= 8U) && (nslots & 1U) != 0U) {
                    if (nslots >= 66U) { free(sc); cg_err(cg, "too many call argument slots"); return; }
                    sc->slot_pos[nslots++] = -1;
                }
                if (nslots + 2U > 66U) { free(sc); cg_err(cg, "too many call argument slots"); return; }
                cg_expr(cg, sc->arg_arr[i]);
                emit_addi(cg, R_T2, R_A0, 0);
                emit_ld_off(cg, R_T0, 3U, R_T2, 0);
                cg_load_bytes_to_reg(cg, R_T1, R_T2, 8, sz - 8U, R_T3, R_T4);
                emit_push(cg, R_T0);
                pushed_bytes += 16;
                sc->slot_pos[nslots++] = pushed_bytes;
                emit_push(cg, R_T1);
                pushed_bytes += 16;
                sc->slot_pos[nslots++] = pushed_bytes;
            } else {
                if (nslots >= 66U) { free(sc); cg_err(cg, "too many call argument slots"); return; }
                cg_expr(cg, sc->arg_arr[i]);
                int64_t cbytes = (int64_t)((sz + 15U) & ~((size_t)15U));
                emit_addi(cg, R_T3, R_A0, 0);
                emit_add_imm(cg, R_SP, R_SP, -cbytes, R_T0);
                pushed_bytes += cbytes;
                emit_addi(cg, R_T0, R_SP, 0);
                cg_memcpy_t3_to_t0(cg, sz);
                emit_push(cg, R_T0);
                pushed_bytes += 16;
                sc->slot_pos[nslots++] = pushed_bytes;
            }
        } else {
            if (nslots >= 66U) { free(sc); cg_err(cg, "too many call argument slots"); return; }
            cg_expr(cg, sc->arg_arr[i]);
            emit_push(cg, R_A0);
            pushed_bytes += 16;
            sc->slot_pos[nslots++] = pushed_bytes;
        }
    }

    size_t stack_slots = nslots > 8U ? (nslots - 8U) : 0U;
    size_t reg_slots = nslots < 8U ? nslots : 8U;
    int64_t out_bytes = (int64_t)(((stack_slots * 8U) + 15U) & ~((size_t)15U));

    if (pushed_bytes > 0 || out_bytes > 0) {
        emit_addi(cg, R_T2, R_SP, 0);
    }
    if (out_bytes > 0) {
        emit_add_imm(cg, R_SP, R_SP, -out_bytes, R_T0);
        for (size_t j = 0U; j < stack_slots; ++j) {
            int64_t sp_slot = sc->slot_pos[8U + j];
            if (sp_slot < 0) {
                emit_addi(cg, R_T0, R_ZERO, 0);
            } else {
                cg_ld_u64_off_any(cg, R_T0, R_T2, pushed_bytes - sp_slot, R_T3);
            }
            cg_st_u64_off_any(cg, R_SP, R_T0, (int64_t)(j * 8U), R_T3);
        }
    }
    for (size_t i = 0U; i < reg_slots; ++i) {
        if (sc->slot_pos[i] < 0) {
            emit_addi(cg, (uint32_t)(R_A0 + i), R_ZERO, 0);
        } else {
            cg_ld_u64_off_any(cg, (uint32_t)(R_A0 + i), R_T2, pushed_bytes - sc->slot_pos[i], R_T3);
        }
    }
    if (!is_direct) {
        cg_ld_u64_off_any(cg, R_T1, R_T2, pushed_bytes - fn_pos, R_T3);
    }
    free(sc);
    if (is_direct) {
        emit_direct_call(cg, n->lhs->var->name);
    } else {
        cg_emit_u32(cg, enc_i(0x67U, R_RA, 0U, R_T1, 0));
        cg_asm(cg, "  jalr ra, 0(t1)\n");
    }
    if (out_bytes + pushed_bytes > 0) {
        emit_add_imm(cg, R_SP, R_SP, out_bytes + pushed_bytes, R_T0);
    }
    if (ret_agg) {
        if (n->ret_var == NULL) {
            cg_err(cg, "missing return temporary for struct/union call");
            return;
        }
        emit_add_imm(cg, R_T0, R_S0, (int64_t)n->ret_var->stack_off, R_T2);
        if (n->type->size >= 1U && n->type->size <= 8U) {
            cg_store_reg_to_bytes(cg, R_A0, R_T0, 0, n->type->size, R_T3);
        } else if (n->type->size >= 9U && n->type->size <= 16U) {
            emit_st_off(cg, 3U, R_T0, R_A0, 0);
            cg_store_reg_to_bytes(cg, R_A1, R_T0, 8, n->type->size - 8U, R_T3);
        }
        emit_addi(cg, R_A0, R_T0, 0);
    }
}

static void cg_expr(struct cg_state *cg, const struct c17_node *n)
{
    if (n == NULL || cg->failed) return;

    switch (n->kind) {
    case ND_NUM:
        emit_li(cg, R_A0, n->val);
        return;
    case ND_STR:
        emit_sym_addr(cg, R_A0, n->str_label, 0);
        return;
    case ND_VAR: {
        int32_t loff = 0;
        if (cg->opt_level >= 1 && cg_is_direct_local_scalar(n, &loff)) {
            cg_load_scalar_off(cg, R_A0, R_S0, loff, n->type);
            return;
        }
        cg_addr(cg, n);
        cg_load_from_a0(cg, n->type);
        return;
    }
    case ND_MEMBER:
        cg_addr(cg, n);
        if (n->member != NULL && n->member->is_bitfield) {
            const struct c17_member *bm = n->member;
            cg_load_bf_unit(cg, R_A0, R_A0, bm->type->size);
            if (bm->type->kind == TY_BOOL) {
                if (bm->bit_offset > 0U) emit_srli(cg, R_A0, R_A0, (int32_t)bm->bit_offset);
                emit_andi(cg, R_A0, R_A0, 1);
            } else {
                int32_t lsh = 64 - (int32_t)(bm->bit_offset + bm->bit_width);
                int32_t rsh = 64 - (int32_t)bm->bit_width;
                if (lsh > 0) emit_slli(cg, R_A0, R_A0, lsh);
                if (rsh > 0) {
                    if (bm->type->is_unsigned) emit_srli(cg, R_A0, R_A0, rsh);
                    else emit_srai(cg, R_A0, R_A0, rsh);
                }
            }
            return;
        }
        cg_load_from_a0(cg, n->type);
        return;
    case ND_ADDR:
        cg_addr(cg, n->lhs);
        return;
    case ND_DEREF:
        cg_expr(cg, n->lhs);
        cg_load_from_a0(cg, n->type);
        return;
    case ND_CAST:
        cg_expr(cg, n->lhs);
        cg_cast_a0(cg, n->lhs->type, n->type);
        return;
    case ND_NEG:
        cg_expr(cg, n->lhs);
        if (n->type->kind == TY_DOUBLE) {
            emit_li(cg, R_T0, (int64_t)UINT64_C(0x8000000000000000));
            emit_op(cg, "xor", 0x33U, R_A0, 4U, R_A0, R_T0, 0x00U);
        } else if (n->type->kind == TY_FLOAT) {
            emit_li(cg, R_T0, (int64_t)UINT64_C(0x80000000));
            emit_op(cg, "xor", 0x33U, R_A0, 4U, R_A0, R_T0, 0x00U);
        } else if (n->type->size == 4U) {
            emit_op(cg, "subw", 0x3bU, R_A0, 0U, R_ZERO, R_A0, 0x20U);
            if (n->type->is_unsigned) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, "sub", 0x33U, R_A0, 0U, R_ZERO, R_A0, 0x20U);
        }
        return;
    case ND_BITNOT:
        cg_expr(cg, n->lhs);
        emit_xori(cg, R_A0, R_A0, -1);
        if (n->type->size <= 4U) cg_cast_a0(cg, n->type, n->type);
        return;
    case ND_LOGNOT:
        cg_cond_to_bool(cg, n->lhs);
        emit_sltiu(cg, R_A0, R_A0, 1);
        return;
    case ND_ASSIGN:
        if (n->lhs->kind == ND_MEMBER && n->lhs->member != NULL && n->lhs->member->is_bitfield) {
            const struct c17_member *bm = n->lhs->member;
            cg_addr(cg, n->lhs);
            emit_push(cg, R_A0);
            cg_expr(cg, n->rhs);
            emit_pop(cg, R_T0);
            if (bm->type->kind == TY_BOOL) {
                emit_sltiu(cg, R_A0, R_A0, 1);
                emit_xori(cg, R_A0, R_A0, 1);
            }
            uint64_t fmask = bm->bit_width >= 64U
                ? UINT64_MAX : ((UINT64_C(1) << bm->bit_width) - 1U);
            uint64_t smask = fmask << bm->bit_offset;
            if (bm->bit_width < 64U) {
                int32_t sh = 64 - (int32_t)bm->bit_width;
                emit_slli(cg, R_T2, R_A0, sh);
                emit_srli(cg, R_T2, R_T2, sh);
            } else {
                emit_addi(cg, R_T2, R_A0, 0);
            }
            if (bm->bit_offset > 0U) {
                emit_slli(cg, R_T2, R_T2, (int32_t)bm->bit_offset);
            }
            cg_load_bf_unit(cg, R_T1, R_T0, bm->type->size);
            emit_li(cg, R_T3, (int64_t)(~smask));
            emit_op(cg, "and", 0x33U, R_T1, 7U, R_T1, R_T3, 0x00U);
            emit_op(cg, "or", 0x33U, R_T1, 6U, R_T1, R_T2, 0x00U);
            cg_store_bf_unit(cg, R_T0, R_T1, bm->type->size);
            if (bm->type->kind != TY_BOOL && bm->bit_width < 64U) {
                int32_t sh = 64 - (int32_t)bm->bit_width;
                emit_slli(cg, R_A0, R_A0, sh);
                if (bm->type->is_unsigned) emit_srli(cg, R_A0, R_A0, sh);
                else emit_srai(cg, R_A0, R_A0, sh);
            }
            return;
        }
        {
            int32_t loff = 0;
            if (cg->opt_level >= 1 && cg_is_direct_local_scalar(n->lhs, &loff)) {
                cg_expr(cg, n->rhs);
                cg_store_scalar_off(cg, R_S0, R_A0, loff, n->lhs->type);
                cg_cast_a0(cg, n->lhs->type, n->lhs->type);
                return;
            }
        }
        cg_addr(cg, n->lhs);
        emit_push(cg, R_A0);
        cg_expr(cg, n->rhs);
        emit_pop(cg, R_T0);
        cg_store_a0_to_t0(cg, n->lhs->type);
        if (n->lhs->type->kind != TY_STRUCT && n->lhs->type->kind != TY_UNION) {
            cg_cast_a0(cg, n->lhs->type, n->lhs->type);
        }
        return;
    case ND_COMMA:
        cg_expr(cg, n->lhs);
        cg_expr(cg, n->rhs);
        return;
    case ND_LOGAND: {
        size_t l_false = cg_new_label(cg, NULL);
        size_t l_end = cg_new_label(cg, NULL);
        cg_cond_to_bool(cg, n->lhs);
        emit_jz(cg, R_A0, l_false);
        cg_cond_to_bool(cg, n->rhs);
        emit_jz(cg, R_A0, l_false);
        emit_addi(cg, R_A0, R_ZERO, 1);
        emit_j(cg, l_end);
        cg_define_label(cg, l_false);
        emit_addi(cg, R_A0, R_ZERO, 0);
        cg_define_label(cg, l_end);
        return;
    }
    case ND_LOGOR: {
        size_t l_true = cg_new_label(cg, NULL);
        size_t l_end = cg_new_label(cg, NULL);
        cg_cond_to_bool(cg, n->lhs);
        emit_jnz(cg, R_A0, l_true);
        cg_cond_to_bool(cg, n->rhs);
        emit_jnz(cg, R_A0, l_true);
        emit_addi(cg, R_A0, R_ZERO, 0);
        emit_j(cg, l_end);
        cg_define_label(cg, l_true);
        emit_addi(cg, R_A0, R_ZERO, 1);
        cg_define_label(cg, l_end);
        return;
    }
    case ND_TERNARY: {
        size_t l_else = cg_new_label(cg, NULL);
        size_t l_end = cg_new_label(cg, NULL);
        cg_cond_to_bool(cg, n->cond);
        emit_jz(cg, R_A0, l_else);
        cg_expr(cg, n->then_b);
        if (n->type != NULL && n->type->kind != TY_VOID && n->type->kind != TY_STRUCT && n->type->kind != TY_UNION) {
            cg_cast_a0(cg, n->then_b->type, n->type);
        }
        emit_j(cg, l_end);
        cg_define_label(cg, l_else);
        cg_expr(cg, n->else_b);
        if (n->type != NULL && n->type->kind != TY_VOID && n->type->kind != TY_STRUCT && n->type->kind != TY_UNION) {
            cg_cast_a0(cg, n->else_b->type, n->type);
        }
        cg_define_label(cg, l_end);
        return;
    }
    case ND_STMT_EXPR:
        for (const struct c17_node *s = n->body; s != NULL; s = s->next) {
            cg_stmt(cg, s);
        }
        return;
    case ND_VA_START: {
        /* Set ap = s0 + va_area_off + cur_func->va_start_slots * 8. */
        cg_addr(cg, n->lhs);
        emit_push(cg, R_A0);
        int64_t off = (int64_t)cg->cur_func->va_area_off + (int64_t)(cg->cur_func->va_start_slots * 8U);
        emit_add_imm(cg, R_A0, R_S0, off, R_T0);
        emit_pop(cg, R_T0);
        emit_st_off(cg, 3U, R_T0, R_A0, 0);
        return;
    }
    case ND_VA_ARG: {
        /* Load current ap ptr, advance *ap per RV64 LP64 psABI, return value/address in a0. */
        cg_addr(cg, n->lhs);
        emit_addi(cg, R_T0, R_A0, 0);      /* t0 = &ap */
        emit_ld_off(cg, R_A0, 3U, R_T0, 0); /* a0 = ap */
        if (n->type != NULL && (n->type->kind == TY_STRUCT || n->type->kind == TY_UNION)) {
            size_t sz = n->type->size;
            if (sz == 0U) {
                return;
            }
            if (sz <= 8U) {
                emit_addi(cg, R_T1, R_A0, 8);
                emit_st_off(cg, 3U, R_T0, R_T1, 0);
                return; /* a0 = address of struct in va_area/stack */
            }
            if (sz <= 16U) {
                if (n->type->align >= 16U) {
                    emit_addi(cg, R_A0, R_A0, 15);
                    emit_andi(cg, R_A0, R_A0, -16);
                }
                emit_addi(cg, R_T1, R_A0, 16);
                emit_st_off(cg, 3U, R_T0, R_T1, 0);
                return; /* a0 = address of 2-slot struct */
            }
            /* >16B struct passed by reference pointer in 1 slot. */
            emit_addi(cg, R_T1, R_A0, 8);
            emit_st_off(cg, 3U, R_T0, R_T1, 0);
            emit_ld_off(cg, R_A0, 3U, R_A0, 0);
            return;
        }
        emit_addi(cg, R_T1, R_A0, 8);       /* t1 = ap + 8 */
        emit_st_off(cg, 3U, R_T0, R_T1, 0); /* ap = t1 */
        cg_load_from_a0(cg, n->type);
        return;
    }
    case ND_CALL:
        cg_call(cg, n);
        return;
    default:
        break;
    }

    /* Binary arithmetic / bitwise / comparison operators. */
    bool is_fp_bin = (cg_is_fp(n->lhs->type) || cg_is_fp(n->rhs->type));
    bool is32 = (n->type != NULL && n->type->size == 4U);
    bool is_u = (n->type != NULL && n->type->is_unsigned);
    int32_t rhs_loff = 0;

    if (cg->opt_level >= 1 && !is_fp_bin && n->rhs->kind == ND_NUM) {
        int64_t imm = n->rhs->val;
        cg_expr(cg, n->lhs);
        if (n->kind == ND_ADD && imm >= -2048LL && imm <= 2047LL) {
            if (is32) {
                emit_addiw(cg, R_A0, R_A0, (int32_t)imm);
                if (is_u) cg_cast_a0(cg, n->type, n->type);
            } else if (imm != 0) {
                emit_addi(cg, R_A0, R_A0, (int32_t)imm);
            }
            return;
        }
        if (n->kind == ND_SUB && imm >= -2047LL && imm <= 2048LL) {
            if (is32) {
                emit_addiw(cg, R_A0, R_A0, (int32_t)(-imm));
                if (is_u) cg_cast_a0(cg, n->type, n->type);
            } else if (imm != 0) {
                emit_addi(cg, R_A0, R_A0, (int32_t)(-imm));
            }
            return;
        }
        if ((n->kind == ND_BITAND || n->kind == ND_BITOR || n->kind == ND_BITXOR)
            && imm >= -2048LL && imm <= 2047LL) {
            if (n->kind == ND_BITAND) emit_andi(cg, R_A0, R_A0, (int32_t)imm);
            else if (n->kind == ND_BITOR) emit_ori(cg, R_A0, R_A0, (int32_t)imm);
            else emit_xori(cg, R_A0, R_A0, (int32_t)imm);
            if (is32) cg_cast_a0(cg, n->type, n->type);
            return;
        }
        if ((n->kind == ND_SHL || n->kind == ND_SHR)
            && imm >= 0 && imm < (is32 ? 32LL : 64LL)) {
            if (is32) {
                if (n->kind == ND_SHL) {
                    cg_emit_u32(cg, enc_i(0x1bU, R_A0, 1U, R_A0, (int32_t)imm));
                    cg_asm(cg, "  slliw a0, a0, %d\n", (int)imm);
                } else {
                    cg_emit_u32(cg, enc_i(0x1bU, R_A0, 5U, R_A0, (int32_t)(imm | (is_u ? 0LL : 0x400LL))));
                    cg_asm(cg, "  %s a0, a0, %d\n", is_u ? "srliw" : "sraiw", (int)imm);
                }
                if (is_u) cg_cast_a0(cg, n->type, n->type);
            } else {
                if (n->kind == ND_SHL) emit_slli(cg, R_A0, R_A0, (int32_t)imm);
                else if (is_u) emit_srli(cg, R_A0, R_A0, (int32_t)imm);
                else emit_srai(cg, R_A0, R_A0, (int32_t)imm);
            }
            return;
        }
        if (n->kind == ND_MUL && imm > 0 && (((uint64_t)imm) & ((uint64_t)imm - 1U)) == 0U) {
            int32_t sh = 0;
            uint64_t uv = (uint64_t)imm;
            while (uv > 1U) { uv >>= 1U; ++sh; }
            if (is32 && sh < 32) {
                if (sh > 0) {
                    cg_emit_u32(cg, enc_i(0x1bU, R_A0, 1U, R_A0, sh));
                    cg_asm(cg, "  slliw a0, a0, %d\n", (int)sh);
                } else {
                    emit_addiw(cg, R_A0, R_A0, 0);
                }
                if (is_u) cg_cast_a0(cg, n->type, n->type);
                return;
            }
            if (!is32 && sh < 64) {
                if (sh > 0) emit_slli(cg, R_A0, R_A0, sh);
                return;
            }
        }
        emit_addi(cg, R_T0, R_A0, 0);
        emit_li(cg, R_T1, imm);
    } else if (cg->opt_level >= 1 && !is_fp_bin && cg_is_direct_local_scalar(n->rhs, &rhs_loff)) {
        cg_expr(cg, n->lhs);
        emit_addi(cg, R_T0, R_A0, 0);
        cg_load_scalar_off(cg, R_T1, R_S0, rhs_loff, n->rhs->type);
    } else {
        cg_expr(cg, n->lhs);
        emit_push(cg, R_A0);
        cg_expr(cg, n->rhs);
        emit_addi(cg, R_T1, R_A0, 0);
        emit_pop(cg, R_T0);
    }

    if (is_fp_bin) {
        bool is_f32 = (n->lhs->type != NULL && n->lhs->type->kind == TY_FLOAT
                       && n->rhs->type != NULL && n->rhs->type->kind == TY_FLOAT);
        emit_addi(cg, R_A0, R_T0, 0);
        emit_addi(cg, R_A1, R_T1, 0);
        switch (n->kind) {
        case ND_ADD: emit_direct_call(cg, is_f32 ? "__addsf3" : "__adddf3"); return;
        case ND_SUB: emit_direct_call(cg, is_f32 ? "__subsf3" : "__subdf3"); return;
        case ND_MUL: emit_direct_call(cg, is_f32 ? "__mulsf3" : "__muldf3"); return;
        case ND_DIV: emit_direct_call(cg, is_f32 ? "__divsf3" : "__divdf3"); return;
        case ND_EQ:
            emit_direct_call(cg, is_f32 ? "__eqsf2" : "__eqdf2");
            emit_sltiu(cg, R_A0, R_A0, 1);
            return;
        case ND_NE:
            emit_direct_call(cg, is_f32 ? "__nesf2" : "__nedf2");
            emit_op(cg, "sltu", 0x33U, R_A0, 3U, R_ZERO, R_A0, 0x00U);
            return;
        case ND_LT:
            emit_direct_call(cg, is_f32 ? "__ltsf2" : "__ltdf2");
            emit_op(cg, "slt", 0x33U, R_A0, 2U, R_A0, R_ZERO, 0x00U);
            return;
        case ND_LE:
            emit_direct_call(cg, is_f32 ? "__lesf2" : "__ledf2");
            emit_op(cg, "slt", 0x33U, R_A0, 2U, R_ZERO, R_A0, 0x00U);
            emit_xori(cg, R_A0, R_A0, 1);
            return;
        default:
            cg_err(cg, "unsupported floating-point operator");
            return;
        }
    }

    bool lhs_ptr = n->lhs->type != NULL && (n->lhs->type->kind == TY_PTR || n->lhs->type->kind == TY_ARRAY);
    bool rhs_ptr = n->rhs->type != NULL && (n->rhs->type->kind == TY_PTR || n->rhs->type->kind == TY_ARRAY);
    bool lhs_u64 = n->lhs->type != NULL && n->lhs->type->size == 8U && n->lhs->type->is_unsigned;
    bool rhs_u64 = n->rhs->type != NULL && n->rhs->type->size == 8U && n->rhs->type->is_unsigned;
    bool both_le32 = !lhs_ptr && !rhs_ptr
        && n->lhs->type != NULL && n->rhs->type != NULL
        && n->lhs->type->size <= 4U && n->rhs->type->size <= 4U;
    bool cmp_u32 = both_le32
        && ((n->lhs->type->size == 4U && n->lhs->type->is_unsigned)
            || (n->rhs->type->size == 4U && n->rhs->type->is_unsigned));
    bool cmp_u = lhs_ptr || rhs_ptr || lhs_u64 || rhs_u64 || cmp_u32;

    if (cmp_u32 && (n->kind == ND_EQ || n->kind == ND_NE || n->kind == ND_LT || n->kind == ND_LE)) {
        emit_slli(cg, R_T0, R_T0, 32);
        emit_srli(cg, R_T0, R_T0, 32);
        emit_slli(cg, R_T1, R_T1, 32);
        emit_srli(cg, R_T1, R_T1, 32);
    }

    switch (n->kind) {
    case ND_ADD:
        if (is32) {
            emit_op(cg, "addw", 0x3bU, R_A0, 0U, R_T0, R_T1, 0x00U);
            if (is_u) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, "add", 0x33U, R_A0, 0U, R_T0, R_T1, 0x00U);
        }
        return;
    case ND_SUB:
        if (is32) {
            emit_op(cg, "subw", 0x3bU, R_A0, 0U, R_T0, R_T1, 0x20U);
            if (is_u) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, "sub", 0x33U, R_A0, 0U, R_T0, R_T1, 0x20U);
        }
        return;
    case ND_MUL:
        if (is32) {
            emit_op(cg, "mulw", 0x3bU, R_A0, 0U, R_T0, R_T1, 0x01U);
            if (is_u) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, "mul", 0x33U, R_A0, 0U, R_T0, R_T1, 0x01U);
        }
        return;
    case ND_DIV:
        if (is32) {
            emit_op(cg, is_u ? "divuw" : "divw", 0x3bU, R_A0, is_u ? 5U : 4U, R_T0, R_T1, 0x01U);
            if (is_u) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, is_u ? "divu" : "div", 0x33U, R_A0, is_u ? 5U : 4U, R_T0, R_T1, 0x01U);
        }
        return;
    case ND_MOD:
        if (is32) {
            emit_op(cg, is_u ? "remuw" : "remw", 0x3bU, R_A0, is_u ? 7U : 6U, R_T0, R_T1, 0x01U);
            if (is_u) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, is_u ? "remu" : "rem", 0x33U, R_A0, is_u ? 7U : 6U, R_T0, R_T1, 0x01U);
        }
        return;
    case ND_SHL:
        if (is32) {
            emit_op(cg, "sllw", 0x3bU, R_A0, 1U, R_T0, R_T1, 0x00U);
            if (is_u) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, "sll", 0x33U, R_A0, 1U, R_T0, R_T1, 0x00U);
        }
        return;
    case ND_SHR:
        if (is32) {
            emit_op(cg, is_u ? "srlw" : "sraw", 0x3bU, R_A0, 5U, R_T0, R_T1, is_u ? 0x00U : 0x20U);
            if (is_u) cg_cast_a0(cg, n->type, n->type);
        } else {
            emit_op(cg, is_u ? "srl" : "sra", 0x33U, R_A0, 5U, R_T0, R_T1, is_u ? 0x00U : 0x20U);
        }
        return;
    case ND_BITAND:
        emit_op(cg, "and", 0x33U, R_A0, 7U, R_T0, R_T1, 0x00U);
        if (is32) cg_cast_a0(cg, n->type, n->type);
        return;
    case ND_BITXOR:
        emit_op(cg, "xor", 0x33U, R_A0, 4U, R_T0, R_T1, 0x00U);
        if (is32) cg_cast_a0(cg, n->type, n->type);
        return;
    case ND_BITOR:
        emit_op(cg, "or", 0x33U, R_A0, 6U, R_T0, R_T1, 0x00U);
        if (is32) cg_cast_a0(cg, n->type, n->type);
        return;
    case ND_EQ:
        emit_op(cg, "xor", 0x33U, R_A0, 4U, R_T0, R_T1, 0x00U);
        emit_sltiu(cg, R_A0, R_A0, 1);
        return;
    case ND_NE:
        emit_op(cg, "xor", 0x33U, R_A0, 4U, R_T0, R_T1, 0x00U);
        emit_op(cg, "sltu", 0x33U, R_A0, 3U, R_ZERO, R_A0, 0x00U);
        return;
    case ND_LT:
        emit_op(cg, cmp_u ? "sltu" : "slt", 0x33U, R_A0, cmp_u ? 3U : 2U, R_T0, R_T1, 0x00U);
        return;
    case ND_LE:
        emit_op(cg, cmp_u ? "sltu" : "slt", 0x33U, R_A0, cmp_u ? 3U : 2U, R_T1, R_T0, 0x00U);
        emit_xori(cg, R_A0, R_A0, 1);
        return;
    default:
        cg_err(cg, "unsupported expression node");
        return;
    }
}

static void cg_record_line(struct cg_state *cg, uint16_t file_id, int line, bool is_stmt)
{
    if (!cg->emit_debug || cg->failed || file_id == 0U || line <= 0) {
        return;
    }
    struct c17_obj *o = cg->obj;
    uint64_t off = (uint64_t)o->text.len;
    uint32_t fidx = (uint32_t)file_id;
    uint32_t ln = (uint32_t)line;
    uint8_t st = is_stmt ? 1U : 0U;

    if (fidx > o->debug_file_count) {
        return;
    }
    if (o->line_count > 0U && o->lines[o->line_count - 1U].offset == off) {
        o->lines[o->line_count - 1U].file_idx = fidx;
        o->lines[o->line_count - 1U].line = ln;
        o->lines[o->line_count - 1U].is_stmt = st;
        cg->last_dbg_file = fidx;
        cg->last_dbg_line = ln;
        cg->last_dbg_stmt = st;
        return;
    }
    if (cg->last_dbg_file == fidx && cg->last_dbg_line == ln && cg->last_dbg_stmt == st) {
        return;
    }
    if (o->line_count >= o->line_cap) {
        size_t nc = o->line_cap == 0U ? 64U : o->line_cap * 2U;
        struct c17_obj_line *nl = (struct c17_obj_line *)realloc(o->lines, nc * sizeof(*nl));
        if (nl == NULL) {
            cg_err(cg, "out of memory");
            return;
        }
        o->lines = nl;
        o->line_cap = nc;
    }
    o->lines[o->line_count++] = (struct c17_obj_line){
        .offset = off,
        .file_idx = fidx,
        .line = ln,
        .is_stmt = st,
    };
    cg->last_dbg_file = fidx;
    cg->last_dbg_line = ln;
    cg->last_dbg_stmt = st;
}

static void cg_stmt(struct cg_state *cg, const struct c17_node *n)
{
    if (n == NULL || cg->failed) return;

    switch (n->kind) {
    case ND_BLOCK:
        for (const struct c17_node *s = n->body; s != NULL; s = s->next) {
            cg_stmt(cg, s);
        }
        return;
    case ND_EXPR_STMT:
        cg_record_line(cg, n->file_id, n->line, true);
        cg_expr(cg, n->lhs);
        return;
    case ND_INIT_ZERO: {
        cg_record_line(cg, n->file_id, n->line, true);
        size_t sz = n->type != NULL ? n->type->size : 0U;
        if (sz == 0U || n->var == NULL) return;
        size_t l_loop = cg_new_label(cg, NULL);
        size_t l_done = cg_new_label(cg, NULL);
        emit_add_imm(cg, R_T0, R_S0, (int64_t)n->var->stack_off, R_T2);
        emit_li(cg, R_T1, (int64_t)sz);
        cg_define_label(cg, l_loop);
        emit_jz(cg, R_T1, l_done);
        emit_st_off(cg, 0U, R_T0, R_ZERO, 0);
        emit_addi(cg, R_T0, R_T0, 1);
        emit_addi(cg, R_T1, R_T1, -1);
        emit_j(cg, l_loop);
        cg_define_label(cg, l_done);
        return;
    }
    case ND_RETURN:
        cg_record_line(cg, n->file_id, n->line, true);
        if (n->lhs != NULL) {
            cg_expr(cg, n->lhs);
            if (cg->cur_func->type != NULL && cg->cur_func->type->base != NULL) {
                const struct c17_type *rty = cg->cur_func->type->base;
                if (rty->kind == TY_STRUCT || rty->kind == TY_UNION) {
                    if (rty->size >= 1U && rty->size <= 8U) {
                        cg_load_bytes_to_reg(cg, R_A0, R_A0, 0, rty->size, R_T3, R_T4);
                    } else if (rty->size >= 9U && rty->size <= 16U) {
                        emit_addi(cg, R_T2, R_A0, 0);
                        emit_ld_off(cg, R_A0, 3U, R_T2, 0);
                        cg_load_bytes_to_reg(cg, R_A1, R_T2, 8, rty->size - 8U, R_T3, R_T4);
                    } else if (rty->size > 16U) {
                        emit_addi(cg, R_T3, R_A0, 0);
                        cg_ld_u64_off_any(cg, R_T0, R_S0, (int64_t)cg->cur_func->sret_off, R_T2);
                        cg_memcpy_t3_to_t0(cg, rty->size);
                        emit_addi(cg, R_A0, R_T0, 0);
                    }
                } else {
                    cg_cast_a0(cg, n->lhs->type, rty);
                }
            }
        }
        emit_j(cg, cg->ret_lbl);
        return;
    case ND_IF: {
        cg_record_line(cg, n->file_id, n->line, true);
        size_t l_else = cg_new_label(cg, NULL);
        size_t l_end = cg_new_label(cg, NULL);
        cg_cond_to_bool(cg, n->cond);
        emit_jz(cg, R_A0, l_else);
        cg_stmt(cg, n->then_b);
        emit_j(cg, l_end);
        cg_define_label(cg, l_else);
        if (n->else_b != NULL) {
            cg_stmt(cg, n->else_b);
        }
        cg_define_label(cg, l_end);
        return;
    }
    case ND_WHILE: {
        size_t l_cond = cg_new_label(cg, NULL);
        size_t l_end = cg_new_label(cg, NULL);
        if (cg->loop_depth >= 64U) { cg_err(cg, "loop nesting too deep"); return; }
        cg->loops[cg->loop_depth++] = (struct cg_loop){.break_lbl = l_end, .cont_lbl = l_cond, .has_cont = true};
        cg_define_label(cg, l_cond);
        cg_record_line(cg, n->file_id, n->line, true);
        cg_cond_to_bool(cg, n->cond);
        emit_jz(cg, R_A0, l_end);
        cg_stmt(cg, n->body);
        emit_j(cg, l_cond);
        cg_define_label(cg, l_end);
        --cg->loop_depth;
        return;
    }
    case ND_DO_WHILE: {
        size_t l_body = cg_new_label(cg, NULL);
        size_t l_cond = cg_new_label(cg, NULL);
        size_t l_end = cg_new_label(cg, NULL);
        if (cg->loop_depth >= 64U) { cg_err(cg, "loop nesting too deep"); return; }
        cg->loops[cg->loop_depth++] = (struct cg_loop){.break_lbl = l_end, .cont_lbl = l_cond, .has_cont = true};
        cg_define_label(cg, l_body);
        cg_stmt(cg, n->body);
        cg_define_label(cg, l_cond);
        if (n->cond != NULL) cg_record_line(cg, n->cond->file_id, n->cond->line, true);
        cg_cond_to_bool(cg, n->cond);
        emit_jnz(cg, R_A0, l_body);
        cg_define_label(cg, l_end);
        --cg->loop_depth;
        return;
    }
    case ND_FOR: {
        size_t l_cond = cg_new_label(cg, NULL);
        size_t l_cont = cg_new_label(cg, NULL);
        size_t l_end = cg_new_label(cg, NULL);
        if (cg->loop_depth >= 64U) { cg_err(cg, "loop nesting too deep"); return; }
        cg_record_line(cg, n->file_id, n->line, true);
        if (n->init_b != NULL) cg_stmt(cg, n->init_b);
        cg->loops[cg->loop_depth++] = (struct cg_loop){.break_lbl = l_end, .cont_lbl = l_cont, .has_cont = true};
        cg_define_label(cg, l_cond);
        if (n->cond != NULL) {
            cg_record_line(cg, n->cond->file_id, n->cond->line, true);
            cg_cond_to_bool(cg, n->cond);
            emit_jz(cg, R_A0, l_end);
        }
        cg_stmt(cg, n->body);
        cg_define_label(cg, l_cont);
        if (n->inc_b != NULL) {
            cg_record_line(cg, n->inc_b->file_id, n->inc_b->line, true);
            cg_expr(cg, n->inc_b);
        }
        emit_j(cg, l_cond);
        cg_define_label(cg, l_end);
        --cg->loop_depth;
        return;
    }
    case ND_SWITCH: {
        cg_record_line(cg, n->file_id, n->line, true);
        size_t l_end = cg_new_label(cg, NULL);
        if (cg->loop_depth >= 64U) { cg_err(cg, "switch nesting too deep"); return; }
        cg_expr(cg, n->cond);
        for (const struct c17_node *c = n->cases; c != NULL; c = c->case_next) {
            emit_li(cg, R_T0, c->val);
            emit_jeq(cg, R_A0, R_T0, cg_case_label(cg, c->case_label_id));
        }
        if (n->default_case != NULL) {
            emit_j(cg, cg_case_label(cg, n->default_case->case_label_id));
        } else {
            emit_j(cg, l_end);
        }
        cg->loops[cg->loop_depth++] = (struct cg_loop){.break_lbl = l_end, .cont_lbl = 0U, .has_cont = false};
        cg_stmt(cg, n->body);
        cg_define_label(cg, l_end);
        --cg->loop_depth;
        return;
    }
    case ND_CASE:
    case ND_DEFAULT:
        cg_define_label(cg, cg_case_label(cg, n->case_label_id));
        cg_stmt(cg, n->body);
        return;
    case ND_BREAK:
        cg_record_line(cg, n->file_id, n->line, true);
        if (cg->loop_depth == 0U) { cg_err(cg, "break outside loop/switch"); return; }
        emit_j(cg, cg->loops[cg->loop_depth - 1U].break_lbl);
        return;
    case ND_CONTINUE:
        cg_record_line(cg, n->file_id, n->line, true);
        for (size_t i = cg->loop_depth; i > 0U; --i) {
            if (cg->loops[i - 1U].has_cont) {
                emit_j(cg, cg->loops[i - 1U].cont_lbl);
                return;
            }
        }
        cg_err(cg, "continue outside loop");
        return;
    case ND_GOTO:
        cg_record_line(cg, n->file_id, n->line, true);
        emit_j(cg, cg_user_label(cg, n->label_name));
        return;
    case ND_LABEL:
        cg_define_label(cg, cg_user_label(cg, n->label_name));
        cg_stmt(cg, n->body);
        return;
    default:
        cg_err(cg, "unsupported statement node");
        return;
    }
}

/* ---------- Post-Emission Basic-Block RV64 Peephole Pass ---------- */

static int32_t rv_imm_i(uint32_t insn)
{
    return (int32_t)insn >> 20;
}

static int32_t rv_imm_s(uint32_t insn)
{
    uint32_t packed = (insn & UINT32_C(0xfe000000)) | ((insn & UINT32_C(0x00000f80)) << 13);
    return (int32_t)packed >> 20;
}

static bool rv_is_addi(uint32_t insn, uint32_t *rd, uint32_t *rs1, int32_t *imm)
{
    if ((insn & 0x7fU) != 0x13U || ((insn >> 12) & 0x7U) != 0U) return false;
    *rd = (insn >> 7) & 0x1fU;
    *rs1 = (insn >> 15) & 0x1fU;
    *imm = rv_imm_i(insn);
    return true;
}

static bool rv_is_sext_w_producer(uint32_t insn, uint32_t rd_want)
{
    if (rd_want == 0U) return false;
    uint32_t op = insn & 0x7fU;
    uint32_t rd = (insn >> 7) & 0x1fU;
    uint32_t f3 = (insn >> 12) & 0x7U;
    if (rd != rd_want) return false;
    if (op == 0x1bU || op == 0x3bU) return true;
    if (op == 0x03U && f3 == 2U) return true; /* lw */
    return false;
}

static void cg_peephole_optimize(struct cg_state *cg)
{
    struct c17_obj *o = cg->obj;

    for (int pass = 0; pass < 4 && !cg->failed; ++pass) {
        size_t n = o->text.len / 4U;
        if (n < 2U) break;

        uint32_t *insns = (uint32_t *)malloc(n * sizeof(uint32_t));
        uint8_t *pinned = (uint8_t *)calloc(n + 1U, 1U);
        uint8_t *is_target = (uint8_t *)calloc(n + 1U, 1U);
        uint8_t *deleted = (uint8_t *)calloc(n + 1U, 1U);
        size_t *jfix_at = (size_t *)malloc(n * sizeof(size_t));
        size_t *map = (size_t *)malloc((n + 1U) * sizeof(size_t));

        if (insns == NULL || pinned == NULL || is_target == NULL
            || deleted == NULL || jfix_at == NULL || map == NULL) {
            free(insns); free(pinned); free(is_target);
            free(deleted); free(jfix_at); free(map);
            return;
        }
        for (size_t i = 0U; i < n; ++i) {
            insns[i] = c17_read_u32(o->text.data + i * 4U);
            jfix_at[i] = (size_t)-1;
        }
        for (size_t i = 0U; i < cg->lbl_count; ++i) {
            if (cg->labels[i].defined && cg->labels[i].offset / 4U <= n) {
                is_target[cg->labels[i].offset / 4U] = 1U;
            }
        }
        for (size_t i = 0U; i < o->sym_count; ++i) {
            if (o->syms[i].section == C17_SEC_TEXT && o->syms[i].value / 4U <= n) {
                is_target[o->syms[i].value / 4U] = 1U;
            }
        }
        for (size_t i = 0U; i < o->reloc_count; ++i) {
            if (o->relocs[i].section == C17_SEC_TEXT) {
                size_t ri = (size_t)(o->relocs[i].offset / 4U);
                if (ri < n) pinned[ri] = 1U;
                if (ri + 1U < n) pinned[ri + 1U] = 1U;
            }
        }
        for (size_t i = 0U; i < cg->jfix_count; ++i) {
            size_t ji = cg->jfixes[i].insn_off / 4U;
            if (ji < n) {
                pinned[ji] = 1U;
                jfix_at[ji] = i;
                if (ji > 0U && (insns[ji - 1U] & 0x7fU) == 0x63U) {
                    pinned[ji - 1U] = 1U;
                }
            }
        }
        for (size_t i = 0U; i < n; ++i) {
            uint32_t op = insns[i] & 0x7fU;
            if (op == 0x63U || op == 0x67U || op == 0x6fU) {
                pinned[i] = 1U;
            }
            if (op == 0x63U && i + 2U <= n) {
                is_target[i + 2U] = 1U;
            }
        }

        bool changed = false;
        for (size_t i = 0U; i < n; ++i) {
            if (deleted[i]) continue;

            /* Rule 7: Fall-through unconditional j L where L == i + 1 (not preceded by B-branch). */
            if (jfix_at[i] != (size_t)-1) {
                size_t ji = jfix_at[i];
                size_t lidx = cg->jfixes[ji].label_idx;
                if (lidx < cg->lbl_count && cg->labels[lidx].defined
                    && cg->labels[lidx].offset == (i + 1U) * 4U
                    && (i == 0U || (insns[i - 1U] & 0x7fU) != 0x63U)) {
                    deleted[i] = 1U;
                    cg->jfixes[ji].label_idx = (size_t)-1;
                    changed = true;
                    continue;
                }
            }
            if (pinned[i]) continue;

            /* Rule 1: Dead no-op addi rd, rd, 0. */
            uint32_t rd1 = 0U, rs1 = 0U;
            int32_t imm1 = 0;
            if (rv_is_addi(insns[i], &rd1, &rs1, &imm1) && rd1 == rs1 && imm1 == 0) {
                deleted[i] = 1U;
                changed = true;
                continue;
            }

            /* Rule 3: Immediate push-pop fold:
             *   addi sp, sp, -16; sd rs, 0(sp); ld rd, 0(sp); addi sp, sp, 16 -> mv rd, rs (or nop). */
            if (i + 3U < n
                && !pinned[i + 1U] && !pinned[i + 2U] && !pinned[i + 3U]
                && !is_target[i + 1U] && !is_target[i + 2U] && !is_target[i + 3U]
                && rv_is_addi(insns[i], &rd1, &rs1, &imm1)
                && rd1 == R_SP && rs1 == R_SP && imm1 == -16) {
                uint32_t i1 = insns[i + 1U];
                uint32_t i2 = insns[i + 2U];
                uint32_t rd3 = 0U, rs3 = 0U;
                int32_t imm3 = 0;
                if ((i1 & 0x7fU) == 0x23U && ((i1 >> 12) & 0x7U) == 3U
                    && ((i1 >> 15) & 0x1fU) == R_SP && rv_imm_s(i1) == 0
                    && (i2 & 0x7fU) == 0x03U && ((i2 >> 12) & 0x7U) == 3U
                    && ((i2 >> 15) & 0x1fU) == R_SP && rv_imm_i(i2) == 0
                    && rv_is_addi(insns[i + 3U], &rd3, &rs3, &imm3)
                    && rd3 == R_SP && rs3 == R_SP && imm3 == 16) {
                    uint32_t src = (i1 >> 20) & 0x1fU;
                    uint32_t dst = (i2 >> 7) & 0x1fU;
                    if (src != R_SP && dst != R_SP) {
                        if (dst == src) {
                            deleted[i] = 1U;
                        } else {
                            insns[i] = enc_i(0x13U, dst, 0U, src, 0);
                        }
                        deleted[i + 1U] = 1U;
                        deleted[i + 2U] = 1U;
                        deleted[i + 3U] = 1U;
                        changed = true;
                        i += 3U;
                        continue;
                    }
                }
            }

            if (i + 1U < n && !pinned[i + 1U] && !is_target[i + 1U]) {
                uint32_t rd2 = 0U, rs2 = 0U;
                int32_t imm2 = 0;

                /* Rule 2: Consecutive addi sp, sp, K1; addi sp, sp, K2. */
                if (rv_is_addi(insns[i], &rd1, &rs1, &imm1)
                    && rd1 == R_SP && rs1 == R_SP
                    && rv_is_addi(insns[i + 1U], &rd2, &rs2, &imm2)
                    && rd2 == R_SP && rs2 == R_SP) {
                    int32_t sum = imm1 + imm2;
                    if (sum >= -2048 && sum <= 2047) {
                        if (sum == 0) {
                            deleted[i] = 1U;
                        } else {
                            insns[i] = enc_i(0x13U, R_SP, 0U, R_SP, sum);
                        }
                        deleted[i + 1U] = 1U;
                        changed = true;
                        ++i;
                        continue;
                    }
                }

                /* Rule 4: sd rs, off(s0); ld rs, off(s0) -> drop redundant reload. */
                if ((insns[i] & 0x7fU) == 0x23U && ((insns[i] >> 12) & 0x7U) == 3U
                    && ((insns[i] >> 15) & 0x1fU) == R_S0
                    && (insns[i + 1U] & 0x7fU) == 0x03U && ((insns[i + 1U] >> 12) & 0x7U) == 3U
                    && ((insns[i + 1U] >> 15) & 0x1fU) == R_S0
                    && ((insns[i] >> 20) & 0x1fU) == ((insns[i + 1U] >> 7) & 0x1fU)
                    && rv_imm_s(insns[i]) == rv_imm_i(insns[i + 1U])) {
                    deleted[i + 1U] = 1U;
                    changed = true;
                    ++i;
                    continue;
                }

                /* Rule 5: Redundant sext.w (addiw rd, rd, 0) after 32-bit sign-extending op. */
                if ((insns[i + 1U] & 0x7fU) == 0x1bU && ((insns[i + 1U] >> 12) & 0x7U) == 0U
                    && rv_imm_i(insns[i + 1U]) == 0
                    && ((insns[i + 1U] >> 7) & 0x1fU) == ((insns[i + 1U] >> 15) & 0x1fU)
                    && rv_is_sext_w_producer(insns[i], (insns[i + 1U] >> 7) & 0x1fU)) {
                    deleted[i + 1U] = 1U;
                    changed = true;
                    ++i;
                    continue;
                }

                /* Rule 6: Redundant back-and-forth mv r2, r1; mv r1, r2 -> drop second. */
                if (rv_is_addi(insns[i], &rd1, &rs1, &imm1) && imm1 == 0 && rd1 != 0U && rs1 != 0U
                    && rv_is_addi(insns[i + 1U], &rd2, &rs2, &imm2) && imm2 == 0
                    && rd2 == rs1 && rs2 == rd1) {
                    deleted[i + 1U] = 1U;
                    changed = true;
                    ++i;
                    continue;
                }
            }
        }

        if (changed) {
            size_t dst = 0U;
            for (size_t i = 0U; i < n; ++i) {
                map[i] = dst;
                if (!deleted[i]) {
                    c17_write_u32(o->text.data + dst * 4U, insns[i]);
                    ++dst;
                }
            }
            map[n] = dst;
            o->text.len = dst * 4U;

            for (size_t i = 0U; i < cg->lbl_count; ++i) {
                if (cg->labels[i].defined) {
                    cg->labels[i].offset = map[cg->labels[i].offset / 4U] * 4U;
                }
            }
            size_t nj = 0U;
            for (size_t i = 0U; i < cg->jfix_count; ++i) {
                if (cg->jfixes[i].label_idx == (size_t)-1) continue;
                cg->jfixes[nj] = cg->jfixes[i];
                cg->jfixes[nj].insn_off = map[cg->jfixes[nj].insn_off / 4U] * 4U;
                ++nj;
            }
            cg->jfix_count = nj;
            for (size_t i = 0U; i < o->sym_count; ++i) {
                if (o->syms[i].section == C17_SEC_TEXT) {
                    o->syms[i].value = (uint64_t)(map[o->syms[i].value / 4U] * 4U);
                }
            }
            for (size_t i = 0U; i < o->reloc_count; ++i) {
                if (o->relocs[i].section == C17_SEC_TEXT) {
                    o->relocs[i].offset = (uint64_t)(map[o->relocs[i].offset / 4U] * 4U);
                }
            }
            size_t nl = 0U;
            for (size_t i = 0U; i < o->line_count; ++i) {
                size_t old_idx = (size_t)(o->lines[i].offset / 4U);
                uint64_t noff = old_idx <= n ? (uint64_t)(map[old_idx] * 4U) : o->text.len;
                if (noff >= o->text.len) continue;
                struct c17_obj_line row = o->lines[i];
                row.offset = noff;
                if (nl > 0U && o->lines[nl - 1U].offset == noff) {
                    o->lines[nl - 1U] = row;
                } else if (nl > 0U && o->lines[nl - 1U].file_idx == row.file_idx
                           && o->lines[nl - 1U].line == row.line
                           && o->lines[nl - 1U].is_stmt == row.is_stmt) {
                    continue;
                } else {
                    o->lines[nl++] = row;
                }
            }
            o->line_count = nl;
        }

        free(insns); free(pinned); free(is_target);
        free(deleted); free(jfix_at); free(map);
        if (!changed) break;
    }
}

/* ---------- Translation Unit Codegen ---------- */

bool c17_codegen_ex(
    const struct c17_tu *tu,
    struct c17_obj *obj_out,
    struct c17_buf *asm_out,
    int opt_level,
    bool emit_debug,
    char *err_buf,
    size_t err_cap
)
{
    memset(obj_out, 0, sizeof(*obj_out));
    struct cg_state *cg = (struct cg_state *)calloc(1U, sizeof(*cg));

    if (cg == NULL) {
        return false;
    }
    cg->obj = obj_out;
    cg->asm_out = asm_out;
    cg->opt_level = opt_level;
    cg->emit_debug = emit_debug;
    cg->err_buf = err_buf;
    cg->err_cap = err_cap;

    if (emit_debug && tu->file_count > 0U) {
        obj_out->debug_files = (char **)calloc(tu->file_count, sizeof(char *));
        if (obj_out->debug_files == NULL) {
            cg_err(cg, "out of memory");
        } else {
            obj_out->debug_file_cap = tu->file_count;
            for (size_t i = 0U; i < tu->file_count; ++i) {
                obj_out->debug_files[i] = c17_strdup(tu->files[i]);
                if (obj_out->debug_files[i] == NULL) {
                    cg_err(cg, "out of memory");
                    break;
                }
                obj_out->debug_file_count = i + 1U;
            }
        }
    }

    /* 1. Emit .rodata string literals. */
    if (tu->rodata != NULL) {
        cg_asm(cg, ".section .rodata\n");
    }
    for (const struct c17_rodata_item *r = tu->rodata; r != NULL && !cg->failed; r = r->next) {
        uint64_t off = obj_out->rodata.len;
        (void)cg_get_or_add_sym(cg, r->label, C17_SEC_RODATA, C17_BIND_LOCAL, off, true);
        if (!c17_buf_append(&obj_out->rodata, r->bytes, r->len)) {
            cg_err(cg, "out of memory");
        }
        cg_asm(cg, "%s:\n  .asciz \"...\" # %zu bytes\n", r->label, r->len);
    }

    /* 2. Emit .data and .bss globals. */
    for (const struct c17_var *g = tu->globals; g != NULL && !cg->failed; g = g->next) {
        if (g->is_func || !g->is_defined) continue;
        size_t sz = g->type->size > 0U ? g->type->size : 1U;
        size_t al = g->type->align > 0U ? g->type->align : 1U;
        if (g->explicit_align > al) al = g->explicit_align;
        uint8_t bind = g->is_static ? C17_BIND_LOCAL : C17_BIND_GLOBAL;

        if (g->has_init) {
            (void)c17_buf_align(&obj_out->data, al);
            uint64_t off = obj_out->data.len;
            (void)cg_get_or_add_sym(cg, g->name, C17_SEC_DATA, bind, off, true);
            size_t copy_n = g->init_size < sz ? g->init_size : sz;
            if (copy_n > 0U && !c17_buf_append(&obj_out->data, g->init_data, copy_n)) {
                cg_err(cg, "out of memory");
            }
            if (sz > copy_n) {
                size_t zlen = sz - copy_n;

                if (!c17_buf_reserve(&obj_out->data, zlen)) {
                    cg_err(cg, "out of memory");
                } else {
                    memset(obj_out->data.data + obj_out->data.len, 0, zlen);
                    obj_out->data.len += zlen;
                    obj_out->data.data[obj_out->data.len] = 0U;
                }
            }
            for (const struct c17_grel *gr = g->init_relocs; gr != NULL; gr = gr->next) {
                cg_add_reloc(cg, C17_SEC_DATA, C17_REL_ABS64, gr->sym_name, off + gr->offset, gr->addend);
            }
        } else {
            uint64_t bss_al = al > 1U ? al : 1U;
            uint64_t aligned = ((uint64_t)obj_out->bss_size + bss_al - 1U) & ~(bss_al - 1U);
            (void)cg_get_or_add_sym(cg, g->name, C17_SEC_BSS, bind, aligned, true);
            obj_out->bss_size = (uint32_t)(aligned + sz);
        }
    }

    /* 3. Emit .text functions. */
    cg_asm(cg, ".section .text\n");
    for (const struct c17_func *fn = tu->funcs; fn != NULL && !cg->failed; fn = fn->next) {
        (void)c17_buf_align(&obj_out->text, 4U);
        uint64_t fn_off = obj_out->text.len;
        uint8_t bind = fn->is_static ? C17_BIND_LOCAL : C17_BIND_GLOBAL;
        (void)cg_get_or_add_sym(cg, fn->name, C17_SEC_TEXT, bind, fn_off, true);
        if (!fn->is_static) cg_asm(cg, ".globl %s\n", fn->name);
        cg_asm(cg, "%s:\n", fn->name);

        cg->cur_func = fn;
        cg->ret_lbl = cg_new_label(cg, NULL);
        cg->last_dbg_file = 0U;
        cg->last_dbg_line = 0U;
        cg->last_dbg_stmt = 0U;
        cg_record_line(cg, fn->file_id, fn->line, false);

        /* Prologue: save ra & s0, set s0 = caller sp, allocate frame.
         * For variadic functions, reserve an 80-byte initial block so a0..a7 sit at
         * [s0-64 .. s0-8] contiguously below caller stack args [s0+0 ..], matching RV64 psABI,
         * while saved ra/s0 sit at [s0-72]/[s0-80]. */
        int init_frame = fn->is_variadic ? 80 : 16;
        emit_addi(cg, R_SP, R_SP, -init_frame);
        emit_st_off(cg, 3U, R_SP, R_RA, 8);
        emit_st_off(cg, 3U, R_SP, R_S0, 0);
        emit_addi(cg, R_S0, R_SP, init_frame);
        int extra_frame = fn->stack_size - init_frame;
        if (extra_frame > 0) {
            emit_add_imm(cg, R_SP, R_SP, -(int64_t)extra_frame, R_T0);
        }
        /* Variadic register save area: spill a0..a7 at [s0-64 .. s0-8]. */
        if (fn->is_variadic) {
            for (int r = 0; r < 8; ++r) {
                emit_st_off(cg, 3U, R_S0, (uint32_t)(R_A0 + r), fn->va_area_off + r * 8);
            }
        }
        /* Save hidden sret pointer (a0) for >16B struct/union returns. */
        size_t slot = 0U;
        if (fn->type != NULL && fn->type->base != NULL
            && (fn->type->base->kind == TY_STRUCT || fn->type->base->kind == TY_UNION)
            && fn->type->base->size > 16U) {
            cg_st_u64_off_any(cg, R_S0, R_A0, (int64_t)fn->sret_off, R_T0);
            slot = 1U;
        }
        /* Copy parameters into their local stack slots per RV64 LP64 psABI (without clobbering a0..a7). */
        for (size_t i = 0U; i < fn->param_count; ++i) {
            struct c17_var *pv = fn->params[i];
            const struct c17_type *pty = pv->type;
            emit_add_imm(cg, R_T0, R_S0, (int64_t)pv->stack_off, R_T2);
            if (pty->kind == TY_STRUCT || pty->kind == TY_UNION) {
                size_t sz = pty->size;
                if (sz == 0U) {
                    continue;
                }
                if (sz <= 8U) {
                    uint32_t src_reg = R_T1;
                    if (slot < 8U) {
                        src_reg = (uint32_t)(R_A0 + slot);
                    } else {
                        cg_ld_u64_off_any(cg, R_T1, R_S0, (int64_t)((slot - 8U) * 8U), R_T2);
                    }
                    cg_store_reg_to_bytes(cg, src_reg, R_T0, 0, sz, R_T3);
                    ++slot;
                } else if (sz <= 16U) {
                    if (pty->align >= 16U && slot >= 8U && (slot & 1U) != 0U) {
                        ++slot;
                    }
                    uint32_t r0 = R_T1;
                    if (slot < 8U) {
                        r0 = (uint32_t)(R_A0 + slot);
                    } else {
                        cg_ld_u64_off_any(cg, R_T1, R_S0, (int64_t)((slot - 8U) * 8U), R_T2);
                    }
                    emit_st_off(cg, 3U, R_T0, r0, 0);
                    ++slot;
                    uint32_t r1 = R_T1;
                    if (slot < 8U) {
                        r1 = (uint32_t)(R_A0 + slot);
                    } else {
                        cg_ld_u64_off_any(cg, R_T1, R_S0, (int64_t)((slot - 8U) * 8U), R_T2);
                    }
                    cg_store_reg_to_bytes(cg, r1, R_T0, 8, sz - 8U, R_T3);
                    ++slot;
                } else {
                    /* >16B struct/union: caller passed pointer to copy in 1 slot. */
                    if (slot < 8U) {
                        emit_addi(cg, R_T3, (uint32_t)(R_A0 + slot), 0);
                    } else {
                        cg_ld_u64_off_any(cg, R_T3, R_S0, (int64_t)((slot - 8U) * 8U), R_T2);
                    }
                    cg_memcpy_t3_to_t0(cg, sz);
                    ++slot;
                }
            } else {
                uint32_t src_reg = R_T1;
                if (slot < 8U) {
                    src_reg = (uint32_t)(R_A0 + slot);
                } else {
                    cg_ld_u64_off_any(cg, R_T1, R_S0, (int64_t)((slot - 8U) * 8U), R_T2);
                }
                if (pty->size == 1U) emit_st_off(cg, 0U, R_T0, src_reg, 0);
                else if (pty->size == 2U) emit_st_off(cg, 1U, R_T0, src_reg, 0);
                else if (pty->size == 4U) emit_st_off(cg, 2U, R_T0, src_reg, 0);
                else emit_st_off(cg, 3U, R_T0, src_reg, 0);
                ++slot;
            }
        }

        cg_stmt(cg, fn->body);

        /* Default return 0 for main() per C17 5.1.2.2.3. */
        if (strcmp(fn->name, "main") == 0) {
            emit_addi(cg, R_A0, R_ZERO, 0);
        }
        cg_define_label(cg, cg->ret_lbl);
        emit_addi(cg, R_SP, R_S0, -init_frame);
        emit_ld_off(cg, R_RA, 3U, R_SP, 8);
        emit_ld_off(cg, R_S0, 3U, R_SP, 0);
        emit_addi(cg, R_SP, R_SP, init_frame);
        cg_emit_u32(cg, enc_i(0x67U, R_ZERO, 0U, R_RA, 0)); /* ret */
        cg_asm(cg, "  ret\n");
    }

    /* 3b. Basic-block RV64 peephole optimization pass (before jump backpatching). */
    if (!cg->failed && cg->opt_level >= 1 && cg->asm_out == NULL) {
        cg_peephole_optimize(cg);
    }

    /* 4. Patch all local jump targets in .text. */
    for (size_t i = 0U; i < cg->jfix_count && !cg->failed; ++i) {
        size_t lidx = cg->jfixes[i].label_idx;

        if (lidx >= cg->lbl_count || !cg->labels[lidx].defined) {
            char msg[128];
            (void)snprintf(msg, sizeof(msg), "undefined label '%s'",
                           lidx < cg->lbl_count ? cg->labels[lidx].name : "?");
            cg_err(cg, msg);
            break;
        }
        int64_t delta = (int64_t)cg->labels[lidx].offset - (int64_t)cg->jfixes[i].insn_off;

        if (delta < -1048576LL || delta > 1048574LL) {
            cg_err(cg, "branch target out of jal range");
            break;
        }
        c17_write_u32(obj_out->text.data + cg->jfixes[i].insn_off, enc_j(R_ZERO, (int32_t)delta));
    }

    bool ok = !cg->failed;
    for (size_t i = 0U; i < cg->lbl_count; ++i) free(cg->labels[i].name);
    free(cg->labels);
    free(cg->jfixes);
    free(cg);
    if (!ok) {
        c17_obj_free(obj_out);
    }
    return ok;
}

bool c17_codegen_opt(
    const struct c17_tu *tu,
    struct c17_obj *obj_out,
    struct c17_buf *asm_out,
    int opt_level,
    char *err_buf,
    size_t err_cap
)
{
    return c17_codegen_ex(tu, obj_out, asm_out, opt_level, false, err_buf, err_cap);
}

bool c17_codegen(
    const struct c17_tu *tu,
    struct c17_obj *obj_out,
    struct c17_buf *asm_out,
    char *err_buf,
    size_t err_cap
)
{
    return c17_codegen_ex(tu, obj_out, asm_out, 1, false, err_buf, err_cap);
}
