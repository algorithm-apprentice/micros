#include "user/posix_dbg_utils/dbg_core.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *const rv64_abi_names[32] = {
    "zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
    "s0",   "s1", "a0", "a1", "a2", "a3", "a4", "a5",
    "a6",   "a7", "s2", "s3", "s4", "s5", "s6", "s7",
    "s8",   "s9", "s10", "s11", "t3", "t4", "t5", "t6",
};

const char *dbg_rv64_reg_name(unsigned regno)
{
    return rv64_abi_names[regno & 31U];
}

uint64_t dbg_regs_get_gpr(const struct dbg_regs *regs, unsigned regno)
{
    if (regs == NULL) {
        return 0;
    }
    switch (regno & 31U) {
    case 0:  return 0;
    case 1:  return regs->ra;
    case 2:  return regs->sp;
    case 3:  return regs->gp;
    case 4:  return regs->tp;
    case 5:  return regs->t0;
    case 6:  return regs->t1;
    case 7:  return regs->t2;
    case 8:  return regs->s0;
    case 9:  return regs->s1;
    case 10: return regs->a0;
    case 11: return regs->a1;
    case 12: return regs->a2;
    case 13: return regs->a3;
    case 14: return regs->a4;
    case 15: return regs->a5;
    case 16: return regs->a6;
    case 17: return regs->a7;
    case 18: return regs->s2;
    case 19: return regs->s3;
    case 20: return regs->s4;
    case 21: return regs->s5;
    case 22: return regs->s6;
    case 23: return regs->s7;
    case 24: return regs->s8;
    case 25: return regs->s9;
    case 26: return regs->s10;
    case 27: return regs->s11;
    case 28: return regs->t3;
    case 29: return regs->t4;
    case 30: return regs->t5;
    case 31: return regs->t6;
    default: return 0;
    }
}

static uint64_t *regs_slot_by_name(struct dbg_regs *regs, const char *name)
{
    if (regs == NULL || name == NULL) {
        return NULL;
    }
    if (name[0] == '$') {
        ++name;
    }
    if (strcmp(name, "pc") == 0 || strcmp(name, "sepc") == 0) {
        return &regs->sepc;
    }
    if (strcmp(name, "sstatus") == 0) {
        return &regs->sstatus;
    }
    if (strcmp(name, "fp") == 0) {
        return &regs->s0;
    }
    uint64_t *slots[32] = {
        NULL,      &regs->ra, &regs->sp,  &regs->gp,  &regs->tp,  &regs->t0,  &regs->t1,  &regs->t2,
        &regs->s0, &regs->s1, &regs->a0,  &regs->a1,  &regs->a2,  &regs->a3,  &regs->a4,  &regs->a5,
        &regs->a6, &regs->a7, &regs->s2,  &regs->s3,  &regs->s4,  &regs->s5,  &regs->s6,  &regs->s7,
        &regs->s8, &regs->s9, &regs->s10, &regs->s11, &regs->t3,  &regs->t4,  &regs->t5,  &regs->t6,
    };

    for (unsigned i = 1U; i < 32U; ++i) {
        if (strcmp(name, rv64_abi_names[i]) == 0) {
            return slots[i];
        }
    }
    if (name[0] == 'x' && name[1] >= '0' && name[1] <= '9') {
        unsigned idx = (unsigned)(name[1] - '0');

        if (name[2] == '\0') {
            return idx == 0U ? NULL : slots[idx];
        }
        if (name[2] >= '0' && name[2] <= '9' && name[3] == '\0') {
            idx = idx * 10U + (unsigned)(name[2] - '0');
            if (idx >= 1U && idx < 32U) {
                return slots[idx];
            }
        }
    }
    return NULL;
}

bool dbg_regs_set_by_name(struct dbg_regs *regs, const char *name, uint64_t val)
{
    uint64_t *slot = regs_slot_by_name(regs, name);

    if (slot == NULL) {
        return false;
    }
    *slot = val;
    return true;
}

bool dbg_regs_get_by_name(const struct dbg_regs *regs, const char *name, uint64_t *val_out)
{
    if (regs == NULL || name == NULL || val_out == NULL) {
        return false;
    }
    const char *p = name[0] == '$' ? name + 1 : name;

    if (strcmp(p, "zero") == 0 || strcmp(p, "x0") == 0) {
        *val_out = 0;
        return true;
    }
    struct dbg_regs copy = *regs;
    uint64_t *slot = regs_slot_by_name(&copy, name);

    if (slot == NULL) {
        return false;
    }
    *val_out = *slot;
    return true;
}

static int64_t sext(uint64_t val, unsigned bits)
{
    uint64_t mask = UINT64_C(1) << (bits - 1U);

    val &= (mask << 1) - 1U;
    return (int64_t)((val ^ mask) - mask);
}

static int64_t rvc_cj_imm(uint16_t insn)
{
    uint32_t u =
        (((uint32_t)(insn >> 12) & 1U) << 11)
        | (((uint32_t)(insn >> 8) & 1U) << 10)
        | (((uint32_t)(insn >> 9) & 3U) << 8)
        | (((uint32_t)(insn >> 6) & 1U) << 7)
        | (((uint32_t)(insn >> 7) & 1U) << 6)
        | (((uint32_t)(insn >> 2) & 1U) << 5)
        | (((uint32_t)(insn >> 11) & 1U) << 4)
        | (((uint32_t)(insn >> 3) & 7U) << 1);

    return sext(u, 12U);
}

static int64_t rvc_cb_imm(uint16_t insn)
{
    uint32_t u =
        (((uint32_t)(insn >> 12) & 1U) << 8)
        | (((uint32_t)(insn >> 5) & 3U) << 6)
        | (((uint32_t)(insn >> 2) & 1U) << 5)
        | (((uint32_t)(insn >> 10) & 3U) << 3)
        | (((uint32_t)(insn >> 3) & 3U) << 1);

    return sext(u, 9U);
}

static int64_t rv32_b_imm(uint32_t insn)
{
    uint32_t u =
        (((insn >> 31) & 1U) << 12)
        | (((insn >> 7) & 1U) << 11)
        | (((insn >> 25) & 0x3fU) << 5)
        | (((insn >> 8) & 0xfU) << 1);

    return sext(u, 13U);
}

static int64_t rv32_j_imm(uint32_t insn)
{
    uint32_t u =
        (((insn >> 31) & 1U) << 20)
        | (((insn >> 12) & 0xffU) << 12)
        | (((insn >> 20) & 1U) << 11)
        | (((insn >> 21) & 0x3ffU) << 1);

    return sext(u, 21U);
}

static int64_t rv32_i_imm(uint32_t insn)
{
    return sext(insn >> 20, 12U);
}

static int64_t rv32_s_imm(uint32_t insn)
{
    uint32_t u = (((insn >> 25) & 0x7fU) << 5) | ((insn >> 7) & 0x1fU);

    return sext(u, 12U);
}

static void disas_rvc(uint64_t pc, uint16_t insn, char *out, size_t cap)
{
    unsigned op = insn & 3U;
    unsigned f3 = (insn >> 13) & 7U;

    if (insn == 0U) {
        (void)snprintf(out, cap, "unimp");
        return;
    }
    if (op == 0U) {
        unsigned rdp = 8U + ((insn >> 2) & 7U);
        unsigned rs1p = 8U + ((insn >> 7) & 7U);

        if (f3 == 0U) {
            uint32_t nzuimm =
                (((uint32_t)(insn >> 7) & 0xfU) << 6)
                | (((uint32_t)(insn >> 11) & 3U) << 4)
                | (((uint32_t)(insn >> 5) & 1U) << 3)
                | (((uint32_t)(insn >> 6) & 1U) << 2);

            if (nzuimm != 0U) {
                (void)snprintf(out, cap, "c.addi4spn %s, sp, %u", rv64_abi_names[rdp], nzuimm);
                return;
            }
        } else if (f3 == 2U || f3 == 6U) {
            uint32_t off =
                (((uint32_t)(insn >> 5) & 1U) << 6)
                | (((uint32_t)(insn >> 10) & 7U) << 3)
                | (((uint32_t)(insn >> 6) & 1U) << 2);

            (void)snprintf(
                out, cap, "%s %s, %u(%s)",
                f3 == 2U ? "c.lw" : "c.sw", rv64_abi_names[rdp], off, rv64_abi_names[rs1p]
            );
            return;
        } else if (f3 == 3U || f3 == 7U) {
            uint32_t off =
                (((uint32_t)(insn >> 5) & 3U) << 6)
                | (((uint32_t)(insn >> 10) & 7U) << 3);

            (void)snprintf(
                out, cap, "%s %s, %u(%s)",
                f3 == 3U ? "c.ld" : "c.sd", rv64_abi_names[rdp], off, rv64_abi_names[rs1p]
            );
            return;
        }
    } else if (op == 1U) {
        unsigned rd = (insn >> 7) & 31U;
        unsigned rdp = 8U + ((insn >> 7) & 7U);
        unsigned rs2p = 8U + ((insn >> 2) & 7U);
        int64_t nzimm = sext((((uint32_t)(insn >> 12) & 1U) << 5) | ((insn >> 2) & 0x1fU), 6U);

        if (f3 == 0U) {
            if (rd == 0U && nzimm == 0) {
                (void)snprintf(out, cap, "c.nop");
            } else {
                (void)snprintf(out, cap, "c.addi %s, %" PRId64, rv64_abi_names[rd], nzimm);
            }
            return;
        }
        if (f3 == 1U && rd != 0U) {
            (void)snprintf(out, cap, "c.addiw %s, %" PRId64, rv64_abi_names[rd], nzimm);
            return;
        }
        if (f3 == 2U && rd != 0U) {
            (void)snprintf(out, cap, "c.li %s, %" PRId64, rv64_abi_names[rd], nzimm);
            return;
        }
        if (f3 == 3U && rd != 0U) {
            if (rd == 2U) {
                uint32_t u =
                    (((uint32_t)(insn >> 12) & 1U) << 9)
                    | (((uint32_t)(insn >> 3) & 3U) << 7)
                    | (((uint32_t)(insn >> 5) & 1U) << 6)
                    | (((uint32_t)(insn >> 2) & 1U) << 5)
                    | (((uint32_t)(insn >> 6) & 1U) << 4);

                (void)snprintf(out, cap, "c.addi16sp sp, %" PRId64, sext(u, 10U));
            } else {
                (void)snprintf(out, cap, "c.lui %s, 0x%" PRIx64,
                               rv64_abi_names[rd], (uint64_t)(nzimm & 0xfffff));
            }
            return;
        }
        if (f3 == 4U) {
            unsigned sub = (insn >> 10) & 3U;
            uint32_t shamt = (((uint32_t)(insn >> 12) & 1U) << 5) | ((insn >> 2) & 0x1fU);

            if (sub == 0U) {
                (void)snprintf(out, cap, "c.srli %s, %u", rv64_abi_names[rdp], shamt);
                return;
            }
            if (sub == 1U) {
                (void)snprintf(out, cap, "c.srai %s, %u", rv64_abi_names[rdp], shamt);
                return;
            }
            if (sub == 2U) {
                (void)snprintf(out, cap, "c.andi %s, %" PRId64, rv64_abi_names[rdp], nzimm);
                return;
            }
            unsigned b12 = (insn >> 12) & 1U;
            unsigned f2 = (insn >> 5) & 3U;
            const char *mn = NULL;

            if (b12 == 0U) {
                static const char *const ops[4] = {"c.sub", "c.xor", "c.or", "c.and"};
                mn = ops[f2];
            } else if (f2 == 0U) {
                mn = "c.subw";
            } else if (f2 == 1U) {
                mn = "c.addw";
            }
            if (mn != NULL) {
                (void)snprintf(out, cap, "%s %s, %s", mn, rv64_abi_names[rdp], rv64_abi_names[rs2p]);
                return;
            }
        }
        if (f3 == 5U) {
            uint64_t tgt = pc + (uint64_t)rvc_cj_imm(insn);

            (void)snprintf(out, cap, "c.j 0x%" PRIx64, tgt);
            return;
        }
        if (f3 == 6U || f3 == 7U) {
            uint64_t tgt = pc + (uint64_t)rvc_cb_imm(insn);

            (void)snprintf(
                out, cap, "%s %s, 0x%" PRIx64,
                f3 == 6U ? "c.beqz" : "c.bnez", rv64_abi_names[rdp], tgt
            );
            return;
        }
    } else if (op == 2U) {
        unsigned rd = (insn >> 7) & 31U;
        unsigned rs2 = (insn >> 2) & 31U;
        unsigned b12 = (insn >> 12) & 1U;

        if (f3 == 0U && rd != 0U) {
            uint32_t shamt = (b12 << 5) | rs2;

            (void)snprintf(out, cap, "c.slli %s, %u", rv64_abi_names[rd], shamt);
            return;
        }
        if (f3 == 2U && rd != 0U) {
            uint32_t off =
                (((uint32_t)(insn >> 2) & 3U) << 6)
                | (b12 << 5)
                | (((uint32_t)(insn >> 4) & 7U) << 2);

            (void)snprintf(out, cap, "c.lwsp %s, %u(sp)", rv64_abi_names[rd], off);
            return;
        }
        if (f3 == 3U && rd != 0U) {
            uint32_t off =
                (((uint32_t)(insn >> 2) & 7U) << 6)
                | (b12 << 5)
                | (((uint32_t)(insn >> 5) & 3U) << 3);

            (void)snprintf(out, cap, "c.ldsp %s, %u(sp)", rv64_abi_names[rd], off);
            return;
        }
        if (f3 == 4U) {
            if (b12 == 0U && rs2 == 0U && rd != 0U) {
                (void)snprintf(out, cap, "c.jr %s", rv64_abi_names[rd]);
                return;
            }
            if (b12 == 0U && rd != 0U && rs2 != 0U) {
                (void)snprintf(out, cap, "c.mv %s, %s", rv64_abi_names[rd], rv64_abi_names[rs2]);
                return;
            }
            if (b12 == 1U && rd == 0U && rs2 == 0U) {
                (void)snprintf(out, cap, "c.ebreak");
                return;
            }
            if (b12 == 1U && rs2 == 0U && rd != 0U) {
                (void)snprintf(out, cap, "c.jalr %s", rv64_abi_names[rd]);
                return;
            }
            if (b12 == 1U && rd != 0U && rs2 != 0U) {
                (void)snprintf(out, cap, "c.add %s, %s", rv64_abi_names[rd], rv64_abi_names[rs2]);
                return;
            }
        }
        if (f3 == 6U) {
            uint32_t off =
                (((uint32_t)(insn >> 7) & 3U) << 6)
                | (((uint32_t)(insn >> 9) & 0xfU) << 2);

            (void)snprintf(out, cap, "c.swsp %s, %u(sp)", rv64_abi_names[rs2], off);
            return;
        }
        if (f3 == 7U) {
            uint32_t off =
                (((uint32_t)(insn >> 7) & 7U) << 6)
                | (((uint32_t)(insn >> 10) & 7U) << 3);

            (void)snprintf(out, cap, "c.sdsp %s, %u(sp)", rv64_abi_names[rs2], off);
            return;
        }
    }
    (void)snprintf(out, cap, ".2byte 0x%04x", (unsigned)insn);
}

static void disas_rv32(uint64_t pc, uint32_t insn, char *out, size_t cap)
{
    unsigned opcode = insn & 0x7fU;
    unsigned rd = (insn >> 7) & 31U;
    unsigned f3 = (insn >> 12) & 7U;
    unsigned rs1 = (insn >> 15) & 31U;
    unsigned rs2 = (insn >> 20) & 31U;
    unsigned f7 = (insn >> 25) & 0x7fU;

    switch (opcode) {
    case 0x37U: /* LUI */
        (void)snprintf(out, cap, "lui %s, 0x%x", rv64_abi_names[rd], (insn >> 12) & 0xfffffU);
        return;
    case 0x17U: /* AUIPC */
        (void)snprintf(out, cap, "auipc %s, 0x%x", rv64_abi_names[rd], (insn >> 12) & 0xfffffU);
        return;
    case 0x6fU: { /* JAL */
        uint64_t tgt = pc + (uint64_t)rv32_j_imm(insn);

        if (rd == 0U) {
            (void)snprintf(out, cap, "j 0x%" PRIx64, tgt);
        } else {
            (void)snprintf(out, cap, "jal %s, 0x%" PRIx64, rv64_abi_names[rd], tgt);
        }
        return;
    }
    case 0x67U: { /* JALR */
        int64_t imm = rv32_i_imm(insn);

        if (rd == 0U && rs1 == 1U && imm == 0) {
            (void)snprintf(out, cap, "ret");
        } else {
            (void)snprintf(out, cap, "jalr %s, %" PRId64 "(%s)",
                           rv64_abi_names[rd], imm, rv64_abi_names[rs1]);
        }
        return;
    }
    case 0x63U: { /* BRANCH */
        static const char *const br[8] = {"beq", "bne", NULL, NULL, "blt", "bge", "bltu", "bgeu"};

        if (br[f3] != NULL) {
            uint64_t tgt = pc + (uint64_t)rv32_b_imm(insn);

            (void)snprintf(out, cap, "%s %s, %s, 0x%" PRIx64,
                           br[f3], rv64_abi_names[rs1], rv64_abi_names[rs2], tgt);
            return;
        }
        break;
    }
    case 0x03U: { /* LOAD */
        static const char *const ld[8] = {"lb", "lh", "lw", "ld", "lbu", "lhu", "lwu", NULL};

        if (ld[f3] != NULL) {
            (void)snprintf(out, cap, "%s %s, %" PRId64 "(%s)",
                           ld[f3], rv64_abi_names[rd], rv32_i_imm(insn), rv64_abi_names[rs1]);
            return;
        }
        break;
    }
    case 0x23U: { /* STORE */
        static const char *const st[8] = {"sb", "sh", "sw", "sd", NULL, NULL, NULL, NULL};

        if (st[f3] != NULL) {
            (void)snprintf(out, cap, "%s %s, %" PRId64 "(%s)",
                           st[f3], rv64_abi_names[rs2], rv32_s_imm(insn), rv64_abi_names[rs1]);
            return;
        }
        break;
    }
    case 0x13U: { /* OP-IMM */
        int64_t imm = rv32_i_imm(insn);

        if (f3 == 0U && rd == 0U && rs1 == 0U && imm == 0) {
            (void)snprintf(out, cap, "nop");
            return;
        }
        if (f3 == 1U || f3 == 5U) {
            unsigned shamt = (insn >> 20) & 0x3fU;
            unsigned top6 = (insn >> 26) & 0x3fU;

            if (f3 == 1U && top6 == 0U) {
                (void)snprintf(out, cap, "slli %s, %s, %u",
                               rv64_abi_names[rd], rv64_abi_names[rs1], shamt);
                return;
            }
            if (f3 == 5U && (top6 == 0U || top6 == 0x10U)) {
                (void)snprintf(out, cap, "%s %s, %s, %u",
                               top6 == 0U ? "srli" : "srai",
                               rv64_abi_names[rd], rv64_abi_names[rs1], shamt);
                return;
            }
            break;
        }
        {
            static const char *const opi[8] = {
                "addi", NULL, "slti", "sltiu", "xori", NULL, "ori", "andi"
            };
            if (opi[f3] != NULL) {
                (void)snprintf(out, cap, "%s %s, %s, %" PRId64,
                               opi[f3], rv64_abi_names[rd], rv64_abi_names[rs1], imm);
                return;
            }
        }
        break;
    }
    case 0x1bU: { /* OP-IMM-32 */
        if (f3 == 0U) {
            (void)snprintf(out, cap, "addiw %s, %s, %" PRId64,
                           rv64_abi_names[rd], rv64_abi_names[rs1], rv32_i_imm(insn));
            return;
        }
        if (f3 == 1U && f7 == 0U) {
            (void)snprintf(out, cap, "slliw %s, %s, %u",
                           rv64_abi_names[rd], rv64_abi_names[rs1], rs2);
            return;
        }
        if (f3 == 5U && (f7 == 0U || f7 == 0x20U)) {
            (void)snprintf(out, cap, "%s %s, %s, %u",
                           f7 == 0U ? "srliw" : "sraiw",
                           rv64_abi_names[rd], rv64_abi_names[rs1], rs2);
            return;
        }
        break;
    }
    case 0x33U: { /* OP (RV64I + M) */
        const char *mn = NULL;

        if (f7 == 0x00U) {
            static const char *const ops[8] = {
                "add", "sll", "slt", "sltu", "xor", "srl", "or", "and"
            };
            mn = ops[f3];
        } else if (f7 == 0x20U) {
            if (f3 == 0U) {
                mn = "sub";
            } else if (f3 == 5U) {
                mn = "sra";
            }
        } else if (f7 == 0x01U) {
            static const char *const mops[8] = {
                "mul", "mulh", "mulhsu", "mulhu", "div", "divu", "rem", "remu"
            };
            mn = mops[f3];
        }
        if (mn != NULL) {
            (void)snprintf(out, cap, "%s %s, %s, %s",
                           mn, rv64_abi_names[rd], rv64_abi_names[rs1], rv64_abi_names[rs2]);
            return;
        }
        break;
    }
    case 0x3bU: { /* OP-32 (RV64I + M) */
        const char *mn = NULL;

        if (f7 == 0x00U) {
            if (f3 == 0U) mn = "addw";
            else if (f3 == 1U) mn = "sllw";
            else if (f3 == 5U) mn = "srlw";
        } else if (f7 == 0x20U) {
            if (f3 == 0U) mn = "subw";
            else if (f3 == 5U) mn = "sraw";
        } else if (f7 == 0x01U) {
            if (f3 == 0U) mn = "mulw";
            else if (f3 == 4U) mn = "divw";
            else if (f3 == 5U) mn = "divuw";
            else if (f3 == 6U) mn = "remw";
            else if (f3 == 7U) mn = "remuw";
        }
        if (mn != NULL) {
            (void)snprintf(out, cap, "%s %s, %s, %s",
                           mn, rv64_abi_names[rd], rv64_abi_names[rs1], rv64_abi_names[rs2]);
            return;
        }
        break;
    }
    case 0x0fU: /* MISC-MEM */
        if (f3 == 0U) {
            (void)snprintf(out, cap, "fence");
            return;
        }
        if (f3 == 1U) {
            (void)snprintf(out, cap, "fence.i");
            return;
        }
        break;
    case 0x2fU: { /* AMO (A extension) */
        if (f3 == 2U || f3 == 3U) {
            unsigned f5 = (insn >> 27) & 0x1fU;
            const char *sz = (f3 == 2U) ? "w" : "d";
            const char *aqrl = "";

            if (((insn >> 25) & 3U) == 3U) aqrl = ".aqrl";
            else if (((insn >> 25) & 2U) != 0U) aqrl = ".aq";
            else if (((insn >> 25) & 1U) != 0U) aqrl = ".rl";

            if (f5 == 0x02U && rs2 == 0U) {
                (void)snprintf(out, cap, "lr.%s%s %s, (%s)",
                               sz, aqrl, rv64_abi_names[rd], rv64_abi_names[rs1]);
                return;
            }
            const char *am = NULL;
            switch (f5) {
            case 0x03U: am = "sc"; break;
            case 0x01U: am = "amoswap"; break;
            case 0x00U: am = "amoadd"; break;
            case 0x04U: am = "amoxor"; break;
            case 0x0cU: am = "amoand"; break;
            case 0x08U: am = "amoor"; break;
            case 0x10U: am = "amomin"; break;
            case 0x14U: am = "amomax"; break;
            case 0x18U: am = "amominu"; break;
            case 0x1cU: am = "amomaxu"; break;
            default: break;
            }
            if (am != NULL) {
                (void)snprintf(out, cap, "%s.%s%s %s, %s, (%s)",
                               am, sz, aqrl, rv64_abi_names[rd],
                               rv64_abi_names[rs2], rv64_abi_names[rs1]);
                return;
            }
        }
        break;
    }
    case 0x73U: { /* SYSTEM + Zicsr */
        if (f3 == 0U) {
            if (insn == 0x00000073U) {
                (void)snprintf(out, cap, "ecall");
                return;
            }
            if (insn == 0x00100073U) {
                (void)snprintf(out, cap, "ebreak");
                return;
            }
            if (insn == 0x10200073U) {
                (void)snprintf(out, cap, "sret");
                return;
            }
            if (insn == 0x30200073U) {
                (void)snprintf(out, cap, "mret");
                return;
            }
            if (insn == 0x10500073U) {
                (void)snprintf(out, cap, "wfi");
                return;
            }
        } else {
            static const char *const csrops[8] = {
                NULL, "csrrw", "csrrs", "csrrc", NULL, "csrrwi", "csrrsi", "csrrci"
            };
            unsigned csr = (insn >> 20) & 0xfffU;

            if (csrops[f3] != NULL) {
                if (f3 < 5U) {
                    (void)snprintf(out, cap, "%s %s, 0x%03x, %s",
                                   csrops[f3], rv64_abi_names[rd], csr, rv64_abi_names[rs1]);
                } else {
                    (void)snprintf(out, cap, "%s %s, 0x%03x, %u",
                                   csrops[f3], rv64_abi_names[rd], csr, rs1);
                }
                return;
            }
        }
        break;
    }
    default:
        break;
    }
    (void)snprintf(out, cap, ".4byte 0x%08x", insn);
}

size_t dbg_rv64_disas(
    uint64_t pc,
    const uint8_t *bytes,
    size_t avail,
    char *out,
    size_t out_cap
)
{
    if (bytes == NULL || avail < 2U || out == NULL || out_cap == 0U) {
        return 0U;
    }
    uint16_t lo = dbg_r16(bytes);

    if ((lo & 3U) != 3U) {
        disas_rvc(pc, lo, out, out_cap);
        return 2U;
    }
    if (avail < 4U) {
        (void)snprintf(out, out_cap, ".2byte 0x%04x", (unsigned)lo);
        return 2U;
    }
    disas_rv32(pc, dbg_r32(bytes), out, out_cap);
    return 4U;
}

uint64_t dbg_rv64_next_pc(
    uint64_t pc,
    const uint8_t *bytes,
    size_t avail,
    const struct dbg_regs *regs
)
{
    if (bytes == NULL || avail < 2U) {
        return pc + 4U;
    }
    uint16_t lo = dbg_r16(bytes);

    if ((lo & 3U) != 3U) {
        unsigned op = lo & 3U;
        unsigned f3 = (lo >> 13) & 7U;

        if (op == 1U) {
            if (f3 == 5U) { /* c.j */
                return pc + (uint64_t)rvc_cj_imm(lo);
            }
            if (f3 == 6U || f3 == 7U) { /* c.beqz / c.bnez */
                unsigned rs1p = 8U + ((lo >> 7) & 7U);
                uint64_t v = dbg_regs_get_gpr(regs, rs1p);
                bool take = (f3 == 6U) ? (v == 0U) : (v != 0U);

                return take ? (pc + (uint64_t)rvc_cb_imm(lo)) : (pc + 2U);
            }
        } else if (op == 2U && f3 == 4U) {
            unsigned rs1 = (lo >> 7) & 31U;
            unsigned rs2 = (lo >> 2) & 31U;

            if (rs2 == 0U && rs1 != 0U) { /* c.jr / c.jalr */
                return dbg_regs_get_gpr(regs, rs1) & ~UINT64_C(1);
            }
        }
        return pc + 2U;
    }
    if (avail < 4U) {
        return pc + 2U;
    }
    uint32_t insn = dbg_r32(bytes);
    unsigned opcode = insn & 0x7fU;
    unsigned f3 = (insn >> 12) & 7U;
    unsigned rs1 = (insn >> 15) & 31U;
    unsigned rs2 = (insn >> 20) & 31U;

    if (opcode == 0x6fU) { /* JAL */
        return pc + (uint64_t)rv32_j_imm(insn);
    }
    if (opcode == 0x67U && f3 == 0U) { /* JALR */
        return (dbg_regs_get_gpr(regs, rs1) + (uint64_t)rv32_i_imm(insn)) & ~UINT64_C(1);
    }
    if (opcode == 0x63U) { /* BRANCH */
        uint64_t v1 = dbg_regs_get_gpr(regs, rs1);
        uint64_t v2 = dbg_regs_get_gpr(regs, rs2);
        bool take = false;

        switch (f3) {
        case 0U: take = (v1 == v2); break;
        case 1U: take = (v1 != v2); break;
        case 4U: take = ((int64_t)v1 < (int64_t)v2); break;
        case 5U: take = ((int64_t)v1 >= (int64_t)v2); break;
        case 6U: take = (v1 < v2); break;
        case 7U: take = (v1 >= v2); break;
        default: take = false; break;
        }
        return take ? (pc + (uint64_t)rv32_b_imm(insn)) : (pc + 4U);
    }
    return pc + 4U;
}

bool dbg_rv64_is_call(
    const uint8_t *bytes,
    size_t avail,
    size_t *insn_len_out
)
{
    if (bytes == NULL || avail < 2U) {
        return false;
    }
    uint16_t lo = dbg_r16(bytes);

    if ((lo & 3U) != 3U) {
        if (insn_len_out != NULL) *insn_len_out = 2U;
        /* c.jalr rs1 (op=2, f3=4, bit12=1, rs1!=0, rs2=0) */
        return (lo & 3U) == 2U && ((lo >> 13) & 7U) == 4U
            && ((lo >> 12) & 1U) == 1U && ((lo >> 2) & 31U) == 0U
            && ((lo >> 7) & 31U) != 0U;
    }
    if (avail < 4U) {
        return false;
    }
    if (insn_len_out != NULL) *insn_len_out = 4U;
    uint32_t insn = dbg_r32(bytes);
    unsigned opcode = insn & 0x7fU;
    unsigned rd = (insn >> 7) & 31U;
    unsigned f3 = (insn >> 12) & 7U;

    if (opcode == 0x6fU && rd == 1U) { /* jal ra, imm */
        return true;
    }
    if (opcode == 0x67U && f3 == 0U && rd == 1U) { /* jalr ra, imm(rs1) */
        return true;
    }
    return false;
}
