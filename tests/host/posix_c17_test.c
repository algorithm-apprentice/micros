#define _XOPEN_SOURCE 700

#include "lib/posix/posix_dlfcn_core.h"
#include "user/posix_c17/c17_core.h"
#include "user/posix_tool_utils/tu_core.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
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

/* ---------- Self-Contained RV64IM Interpreter for Host End-to-End Verification ---------- */

enum {
    EMU_BASE = 0x100000U,
    EMU_MEM_SIZE = 2U * 1024U * 1024U,
    EMU_TRAP_BASE = 0x70000000U,
    EMU_HALT_RA = 0x7fff0000U,
};

struct emu_state {
    uint8_t *mem;
    uint64_t x[32];
    uint64_t pc;
    char stdout_buf[1024];
    size_t stdout_len;
    size_t heap_bump;
};

static uint64_t emu_sext(uint64_t v, unsigned bits)
{
    uint64_t m = UINT64_C(1) << (bits - 1U);
    v &= (UINT64_C(1) << bits) - 1U;
    return (v ^ m) - m;
}

static uint8_t *emu_ptr(struct emu_state *e, uint64_t addr, size_t sz)
{
    if (addr < EMU_BASE || addr - EMU_BASE + sz > EMU_MEM_SIZE) {
        return NULL;
    }
    return e->mem + (addr - EMU_BASE);
}

static double emu_u64_to_d(uint64_t u) { double d = 0.0; memcpy(&d, &u, sizeof(d)); return d; }
static uint64_t emu_d_to_u64(double d) { uint64_t u = 0U; memcpy(&u, &d, sizeof(u)); return u; }
static float emu_u32_to_f(uint64_t u) { uint32_t w = (uint32_t)u; float f = 0.0f; memcpy(&f, &w, sizeof(f)); return f; }
static uint64_t emu_f_to_u64(float f) { uint32_t w = 0U; memcpy(&w, &f, sizeof(w)); return (uint64_t)w; }

static const char *const emu_traps[] = {
    "strlen", "strcmp", "printf", "malloc", "free", "memcpy",
    "calloc", "realloc", "memset", "memcmp",
    "__adddf3", "__subdf3", "__muldf3", "__divdf3", "__negdf2",
    "__eqdf2", "__nedf2", "__ltdf2", "__ledf2", "__gtdf2", "__gedf2", "__unorddf2",
    "__fixdfsi", "__fixdfdi", "__fixunsdfsi", "__fixunsdfdi",
    "__floatsidf", "__floatdidf", "__floatunsidf", "__floatundidf",
    "__addsf3", "__subsf3", "__mulsf3", "__divsf3", "__negsf2",
    "__eqsf2", "__nesf2", "__ltsf2", "__lesf2", "__gtsf2", "__gesf2", "__unordsf2",
    "__fixsfsi", "__fixsfdi", "__fixunssfsi", "__fixunssfdi",
    "__floatsisf", "__floatdisf", "__floatunsisf", "__floatundisf",
    "__extendsfdf2", "__truncdfsf2",
    "sqrt", "sin", "cos", "pow", "fabs",
    "__micros_fpclassifyf", "__micros_fpclassifyd",
    "__micros_signbitf", "__micros_signbitd",
    "strtod",
};

static bool emu_lookup_trap(const char *name, uint64_t *addr_out)
{
    for (size_t i = 0U; i < sizeof(emu_traps) / sizeof(emu_traps[0]); ++i) {
        if (strcmp(emu_traps[i], name) == 0) {
            *addr_out = EMU_TRAP_BASE + (uint64_t)i * 4U;
            return true;
        }
    }
    return false;
}

static bool emu_handle_trap(struct emu_state *e, uint64_t addr)
{
    size_t idx = (size_t)((addr - EMU_TRAP_BASE) / 4U);
    if (idx >= sizeof(emu_traps) / sizeof(emu_traps[0])) return false;
    const char *tn = emu_traps[idx];

    if (idx == 0U) { /* strlen */
        const char *s = (const char *)emu_ptr(e, e->x[10], 1U);
        if (s == NULL) return false;
        e->x[10] = strlen(s);
    } else if (idx == 1U) { /* strcmp */
        const char *a = (const char *)emu_ptr(e, e->x[10], 1U);
        const char *b = (const char *)emu_ptr(e, e->x[11], 1U);
        if (a == NULL || b == NULL) return false;
        e->x[10] = (uint64_t)(int64_t)strcmp(a, b);
    } else if (idx == 2U) { /* printf (supports %d, %u, %ld, %s, %x, %f, %.Nf) */
        const char *fmt = (const char *)emu_ptr(e, e->x[10], 1U);
        if (fmt == NULL) return false;
        size_t ai = 1U;
        char tmp[128];

        for (const char *p = fmt; *p != '\0'; ++p) {
            if (*p == '%' && p[1] != '\0') {
                const char *spec = p;
                ++p;
                int prec = -1;
                if (*p == '.' && p[1] >= '0' && p[1] <= '9') {
                    prec = p[1] - '0';
                    p += 2;
                }
                uint64_t av = ai < 8U ? e->x[10U + ai] : 0U;
                ++ai;
                int n = 0;

                if (*p == 'd') {
                    n = snprintf(tmp, sizeof(tmp), "%d", (int)(int32_t)av);
                } else if (*p == 'u') {
                    n = snprintf(tmp, sizeof(tmp), "%u", (unsigned)(uint32_t)av);
                } else if (*p == 'x') {
                    n = snprintf(tmp, sizeof(tmp), "%x", (unsigned)(uint32_t)av);
                } else if (*p == 'l' && p[1] == 'd') {
                    ++p;
                    n = snprintf(tmp, sizeof(tmp), "%lld", (long long)(int64_t)av);
                } else if (*p == 'f') {
                    double dv = emu_u64_to_d(av);
                    n = prec >= 0 ? snprintf(tmp, sizeof(tmp), "%.*f", prec, dv)
                                  : snprintf(tmp, sizeof(tmp), "%f", dv);
                } else if (*p == 's') {
                    const char *s = (const char *)emu_ptr(e, av, 1U);
                    n = snprintf(tmp, sizeof(tmp), "%s", s != NULL ? s : "(null)");
                } else {
                    (void)spec;
                    tmp[0] = *p;
                    n = 1;
                }
                if (n > 0 && e->stdout_len + (size_t)n < sizeof(e->stdout_buf)) {
                    memcpy(e->stdout_buf + e->stdout_len, tmp, (size_t)n);
                    e->stdout_len += (size_t)n;
                    e->stdout_buf[e->stdout_len] = '\0';
                }
            } else if (e->stdout_len + 1U < sizeof(e->stdout_buf)) {
                e->stdout_buf[e->stdout_len++] = *p;
                e->stdout_buf[e->stdout_len] = '\0';
            }
        }
        e->x[10] = (uint64_t)e->stdout_len;
    } else if (idx == 3U) { /* malloc */
        size_t sz = (size_t)((e->x[10] + 15U) & ~15U);
        if (sz == 0U) sz = 16U;
        if (e->heap_bump + sz > EMU_MEM_SIZE - 32768U) {
            e->x[10] = 0U;
        } else {
            e->x[10] = EMU_BASE + e->heap_bump;
            e->heap_bump += sz;
        }
    } else if (idx == 4U) { /* free */
        /* bump allocator no-op */
    } else if (idx == 5U) { /* memcpy */
        uint8_t *d = emu_ptr(e, e->x[10], (size_t)e->x[12]);
        uint8_t *s = emu_ptr(e, e->x[11], (size_t)e->x[12]);
        if (d == NULL || s == NULL) return false;
        memcpy(d, s, (size_t)e->x[12]);
    } else if (strcmp(tn, "calloc") == 0) {
        size_t req = (size_t)(e->x[10] * e->x[11]);
        size_t sz = (req + 15U) & ~15U;
        if (sz == 0U) sz = 16U;
        if (e->heap_bump + sz > EMU_MEM_SIZE - 65536U) {
            e->x[10] = 0U;
        } else {
            e->x[10] = EMU_BASE + e->heap_bump;
            memset(e->mem + e->heap_bump, 0, sz);
            e->heap_bump += sz;
        }
    } else if (strcmp(tn, "realloc") == 0) {
        uint64_t oldp = e->x[10];
        size_t req = (size_t)e->x[11];
        size_t sz = (req + 15U) & ~15U;
        if (sz == 0U) sz = 16U;
        if (e->heap_bump + sz > EMU_MEM_SIZE - 65536U) {
            e->x[10] = 0U;
        } else {
            uint64_t np = EMU_BASE + e->heap_bump;
            memset(e->mem + e->heap_bump, 0, sz);
            if (oldp != 0U && oldp >= EMU_BASE && oldp < EMU_BASE + e->heap_bump) {
                size_t avail = (size_t)((EMU_BASE + e->heap_bump) - oldp);
                size_t cp = req < avail ? req : avail;
                memcpy(e->mem + e->heap_bump, e->mem + (oldp - EMU_BASE), cp);
            }
            e->heap_bump += sz;
            e->x[10] = np;
        }
    } else if (strcmp(tn, "memset") == 0) {
        uint8_t *d = emu_ptr(e, e->x[10], (size_t)e->x[12]);
        if (d == NULL) return false;
        memset(d, (int)(e->x[11] & 0xffU), (size_t)e->x[12]);
    } else if (strcmp(tn, "memcmp") == 0) {
        uint8_t *a = emu_ptr(e, e->x[10], (size_t)e->x[12]);
        uint8_t *b = emu_ptr(e, e->x[11], (size_t)e->x[12]);
        if (a == NULL || b == NULL) return false;
        e->x[10] = (uint64_t)(int64_t)memcmp(a, b, (size_t)e->x[12]);
    } else if (strcmp(tn, "__adddf3") == 0) {
        e->x[10] = emu_d_to_u64(emu_u64_to_d(e->x[10]) + emu_u64_to_d(e->x[11]));
    } else if (strcmp(tn, "__subdf3") == 0) {
        e->x[10] = emu_d_to_u64(emu_u64_to_d(e->x[10]) - emu_u64_to_d(e->x[11]));
    } else if (strcmp(tn, "__muldf3") == 0) {
        e->x[10] = emu_d_to_u64(emu_u64_to_d(e->x[10]) * emu_u64_to_d(e->x[11]));
    } else if (strcmp(tn, "__divdf3") == 0) {
        e->x[10] = emu_d_to_u64(emu_u64_to_d(e->x[10]) / emu_u64_to_d(e->x[11]));
    } else if (strcmp(tn, "__negdf2") == 0) {
        e->x[10] ^= UINT64_C(0x8000000000000000);
    } else if (strcmp(tn, "__eqdf2") == 0 || strcmp(tn, "__nedf2") == 0) {
        double a = emu_u64_to_d(e->x[10]), b = emu_u64_to_d(e->x[11]);
        e->x[10] = (a == b) ? 0U : 1U;
    } else if (strcmp(tn, "__ltdf2") == 0 || strcmp(tn, "__ledf2") == 0) {
        double a = emu_u64_to_d(e->x[10]), b = emu_u64_to_d(e->x[11]);
        e->x[10] = (uint64_t)(int64_t)(a < b ? -1 : (a == b ? 0 : 1));
    } else if (strcmp(tn, "__gtdf2") == 0 || strcmp(tn, "__gedf2") == 0) {
        double a = emu_u64_to_d(e->x[10]), b = emu_u64_to_d(e->x[11]);
        e->x[10] = (uint64_t)(int64_t)(a > b ? 1 : (a == b ? 0 : -1));
    } else if (strcmp(tn, "__unorddf2") == 0) {
        double a = emu_u64_to_d(e->x[10]), b = emu_u64_to_d(e->x[11]);
        e->x[10] = (isnan(a) || isnan(b)) ? 1U : 0U;
    } else if (strcmp(tn, "__fixdfsi") == 0) {
        e->x[10] = (uint64_t)(int64_t)(int32_t)emu_u64_to_d(e->x[10]);
    } else if (strcmp(tn, "__fixdfdi") == 0) {
        e->x[10] = (uint64_t)(int64_t)emu_u64_to_d(e->x[10]);
    } else if (strcmp(tn, "__fixunsdfsi") == 0) {
        e->x[10] = (uint64_t)(uint32_t)emu_u64_to_d(e->x[10]);
    } else if (strcmp(tn, "__fixunsdfdi") == 0) {
        e->x[10] = (uint64_t)emu_u64_to_d(e->x[10]);
    } else if (strcmp(tn, "__floatsidf") == 0) {
        e->x[10] = emu_d_to_u64((double)(int32_t)e->x[10]);
    } else if (strcmp(tn, "__floatdidf") == 0) {
        e->x[10] = emu_d_to_u64((double)(int64_t)e->x[10]);
    } else if (strcmp(tn, "__floatunsidf") == 0) {
        e->x[10] = emu_d_to_u64((double)(uint32_t)e->x[10]);
    } else if (strcmp(tn, "__floatundidf") == 0) {
        e->x[10] = emu_d_to_u64((double)(uint64_t)e->x[10]);
    } else if (strcmp(tn, "__addsf3") == 0) {
        e->x[10] = emu_f_to_u64(emu_u32_to_f(e->x[10]) + emu_u32_to_f(e->x[11]));
    } else if (strcmp(tn, "__subsf3") == 0) {
        e->x[10] = emu_f_to_u64(emu_u32_to_f(e->x[10]) - emu_u32_to_f(e->x[11]));
    } else if (strcmp(tn, "__mulsf3") == 0) {
        e->x[10] = emu_f_to_u64(emu_u32_to_f(e->x[10]) * emu_u32_to_f(e->x[11]));
    } else if (strcmp(tn, "__divsf3") == 0) {
        e->x[10] = emu_f_to_u64(emu_u32_to_f(e->x[10]) / emu_u32_to_f(e->x[11]));
    } else if (strcmp(tn, "__negsf2") == 0) {
        e->x[10] = (e->x[10] ^ UINT64_C(0x80000000)) & UINT64_C(0xffffffff);
    } else if (strcmp(tn, "__eqsf2") == 0 || strcmp(tn, "__nesf2") == 0) {
        float a = emu_u32_to_f(e->x[10]), b = emu_u32_to_f(e->x[11]);
        e->x[10] = (a == b) ? 0U : 1U;
    } else if (strcmp(tn, "__ltsf2") == 0 || strcmp(tn, "__lesf2") == 0) {
        float a = emu_u32_to_f(e->x[10]), b = emu_u32_to_f(e->x[11]);
        e->x[10] = (uint64_t)(int64_t)(a < b ? -1 : (a == b ? 0 : 1));
    } else if (strcmp(tn, "__gtsf2") == 0 || strcmp(tn, "__gesf2") == 0) {
        float a = emu_u32_to_f(e->x[10]), b = emu_u32_to_f(e->x[11]);
        e->x[10] = (uint64_t)(int64_t)(a > b ? 1 : (a == b ? 0 : -1));
    } else if (strcmp(tn, "__unordsf2") == 0) {
        float a = emu_u32_to_f(e->x[10]), b = emu_u32_to_f(e->x[11]);
        e->x[10] = (isnan(a) || isnan(b)) ? 1U : 0U;
    } else if (strcmp(tn, "__fixsfsi") == 0) {
        e->x[10] = (uint64_t)(int64_t)(int32_t)emu_u32_to_f(e->x[10]);
    } else if (strcmp(tn, "__fixsfdi") == 0) {
        e->x[10] = (uint64_t)(int64_t)emu_u32_to_f(e->x[10]);
    } else if (strcmp(tn, "__fixunssfsi") == 0) {
        e->x[10] = (uint64_t)(uint32_t)emu_u32_to_f(e->x[10]);
    } else if (strcmp(tn, "__fixunssfdi") == 0) {
        e->x[10] = (uint64_t)emu_u32_to_f(e->x[10]);
    } else if (strcmp(tn, "__floatsisf") == 0) {
        e->x[10] = emu_f_to_u64((float)(int32_t)e->x[10]);
    } else if (strcmp(tn, "__floatdisf") == 0) {
        e->x[10] = emu_f_to_u64((float)(int64_t)e->x[10]);
    } else if (strcmp(tn, "__floatunsisf") == 0) {
        e->x[10] = emu_f_to_u64((float)(uint32_t)e->x[10]);
    } else if (strcmp(tn, "__floatundisf") == 0) {
        e->x[10] = emu_f_to_u64((float)(uint64_t)e->x[10]);
    } else if (strcmp(tn, "__extendsfdf2") == 0) {
        e->x[10] = emu_d_to_u64((double)emu_u32_to_f(e->x[10]));
    } else if (strcmp(tn, "__truncdfsf2") == 0) {
        e->x[10] = emu_f_to_u64((float)emu_u64_to_d(e->x[10]));
    } else if (strcmp(tn, "sqrt") == 0) {
        e->x[10] = emu_d_to_u64(sqrt(emu_u64_to_d(e->x[10])));
    } else if (strcmp(tn, "sin") == 0) {
        e->x[10] = emu_d_to_u64(sin(emu_u64_to_d(e->x[10])));
    } else if (strcmp(tn, "cos") == 0) {
        e->x[10] = emu_d_to_u64(cos(emu_u64_to_d(e->x[10])));
    } else if (strcmp(tn, "pow") == 0) {
        e->x[10] = emu_d_to_u64(pow(emu_u64_to_d(e->x[10]), emu_u64_to_d(e->x[11])));
    } else if (strcmp(tn, "fabs") == 0) {
        e->x[10] = emu_d_to_u64(fabs(emu_u64_to_d(e->x[10])));
    } else if (strcmp(tn, "__micros_fpclassifyf") == 0) {
        float v = emu_u32_to_f(e->x[10]);
        e->x[10] = isnan(v) ? 0U : (isinf(v) ? 1U : (v == 0.0f ? 2U : (fpclassify(v) == FP_SUBNORMAL ? 3U : 4U)));
    } else if (strcmp(tn, "__micros_fpclassifyd") == 0) {
        double v = emu_u64_to_d(e->x[10]);
        e->x[10] = isnan(v) ? 0U : (isinf(v) ? 1U : (v == 0.0 ? 2U : (fpclassify(v) == FP_SUBNORMAL ? 3U : 4U)));
    } else if (strcmp(tn, "__micros_signbitf") == 0) {
        e->x[10] = (e->x[10] & UINT64_C(0x80000000)) != 0U ? 1U : 0U;
    } else if (strcmp(tn, "__micros_signbitd") == 0) {
        e->x[10] = (e->x[10] & UINT64_C(0x8000000000000000)) != 0U ? 1U : 0U;
    } else if (strcmp(tn, "strtod") == 0) {
        const char *s = (const char *)emu_ptr(e, e->x[10], 1U);
        if (s == NULL) return false;
        e->x[10] = emu_d_to_u64(strtod(s, NULL));
    } else {
        return false;
    }
    e->pc = e->x[1];
    return true;
}

static int emu_exec(struct emu_state *e, int64_t *ret_out, char *stdout_out, size_t stdout_cap)
{
    for (size_t steps = 0U; steps < 10000000U; ++steps) {
        e->x[0] = 0U;
        if (e->pc == EMU_HALT_RA) {
            *ret_out = (int64_t)e->x[10];
            if (stdout_out != NULL && stdout_cap > 0U) {
                (void)snprintf(stdout_out, stdout_cap, "%s", e->stdout_buf);
            }
            return 0;
        }
        if (e->pc >= EMU_TRAP_BASE && e->pc < EMU_TRAP_BASE + 1024U) {
            if (!emu_handle_trap(e, e->pc)) {
                return 1;
            }
            continue;
        }
        uint8_t *ip = emu_ptr(e, e->pc, 4U);
        if (ip == NULL) {
            fprintf(stderr, "emu: bad pc 0x%llx\n", (unsigned long long)e->pc);
            return 1;
        }
        uint32_t insn = c17_read_u32(ip);
        uint32_t op = insn & 0x7fU;
        uint32_t rd = (insn >> 7) & 31U;
        uint32_t f3 = (insn >> 12) & 7U;
        uint32_t rs1 = (insn >> 15) & 31U;
        uint32_t rs2 = (insn >> 20) & 31U;
        uint32_t f7 = (insn >> 25) & 0x7fU;
        uint64_t next_pc = e->pc + 4U;

        if (op == 0x37U) { /* lui */
            e->x[rd] = (uint64_t)(int64_t)(int32_t)(insn & 0xfffff000U);
        } else if (op == 0x17U) { /* auipc */
            e->x[rd] = e->pc + (uint64_t)(int64_t)(int32_t)(insn & 0xfffff000U);
        } else if (op == 0x6fU) { /* jal */
            uint64_t imm = (((insn >> 31) & 1U) << 20)
                | (((insn >> 12) & 0xffU) << 12)
                | (((insn >> 20) & 1U) << 11)
                | (((insn >> 21) & 0x3ffU) << 1);
            e->x[rd] = next_pc;
            next_pc = e->pc + emu_sext(imm, 21U);
        } else if (op == 0x67U) { /* jalr */
            uint64_t imm = emu_sext(insn >> 20, 12U);
            uint64_t tgt = (e->x[rs1] + imm) & ~UINT64_C(1);
            e->x[rd] = next_pc;
            next_pc = tgt;
        } else if (op == 0x63U) { /* branch */
            uint64_t imm = (((insn >> 31) & 1U) << 12)
                | (((insn >> 7) & 1U) << 11)
                | (((insn >> 25) & 0x3fU) << 5)
                | (((insn >> 8) & 0xfU) << 1);
            bool take = false;
            if (f3 == 0U) take = e->x[rs1] == e->x[rs2];
            else if (f3 == 1U) take = e->x[rs1] != e->x[rs2];
            else if (f3 == 4U) take = (int64_t)e->x[rs1] < (int64_t)e->x[rs2];
            else if (f3 == 5U) take = (int64_t)e->x[rs1] >= (int64_t)e->x[rs2];
            else if (f3 == 6U) take = e->x[rs1] < e->x[rs2];
            else if (f3 == 7U) take = e->x[rs1] >= e->x[rs2];
            if (take) next_pc = e->pc + emu_sext(imm, 13U);
        } else if (op == 0x03U) { /* load */
            uint64_t addr = e->x[rs1] + emu_sext(insn >> 20, 12U);
            size_t sz = (f3 & 3U) == 0U ? 1U : ((f3 & 3U) == 1U ? 2U : ((f3 & 3U) == 2U ? 4U : 8U));
            uint8_t *mp = emu_ptr(e, addr, sz);
            if (mp == NULL) { fprintf(stderr, "emu: bad load 0x%llx\n", (unsigned long long)addr); return 1; }
            if (f3 == 0U) e->x[rd] = (uint64_t)(int64_t)(int8_t)mp[0];
            else if (f3 == 1U) e->x[rd] = (uint64_t)(int64_t)(int16_t)c17_read_u16(mp);
            else if (f3 == 2U) e->x[rd] = (uint64_t)(int64_t)(int32_t)c17_read_u32(mp);
            else if (f3 == 3U) e->x[rd] = c17_read_u64(mp);
            else if (f3 == 4U) e->x[rd] = (uint64_t)mp[0];
            else if (f3 == 5U) e->x[rd] = (uint64_t)c17_read_u16(mp);
            else if (f3 == 6U) e->x[rd] = (uint64_t)c17_read_u32(mp);
        } else if (op == 0x23U) { /* store */
            uint64_t imm = (((insn >> 25) & 0x7fU) << 5) | ((insn >> 7) & 0x1fU);
            uint64_t addr = e->x[rs1] + emu_sext(imm, 12U);
            size_t sz = f3 == 0U ? 1U : (f3 == 1U ? 2U : (f3 == 2U ? 4U : 8U));
            uint8_t *mp = emu_ptr(e, addr, sz);
            if (mp == NULL) { fprintf(stderr, "emu: bad store 0x%llx\n", (unsigned long long)addr); return 1; }
            if (f3 == 0U) mp[0] = (uint8_t)e->x[rs2];
            else if (f3 == 1U) c17_write_u16(mp, (uint16_t)e->x[rs2]);
            else if (f3 == 2U) c17_write_u32(mp, (uint32_t)e->x[rs2]);
            else if (f3 == 3U) c17_write_u64(mp, e->x[rs2]);
        } else if (op == 0x13U) { /* OP-IMM */
            uint64_t imm = emu_sext(insn >> 20, 12U);
            uint32_t sh = (insn >> 20) & 63U;
            if (f3 == 0U) e->x[rd] = e->x[rs1] + imm;
            else if (f3 == 2U) e->x[rd] = (int64_t)e->x[rs1] < (int64_t)imm ? 1U : 0U;
            else if (f3 == 3U) e->x[rd] = e->x[rs1] < imm ? 1U : 0U;
            else if (f3 == 4U) e->x[rd] = e->x[rs1] ^ imm;
            else if (f3 == 6U) e->x[rd] = e->x[rs1] | imm;
            else if (f3 == 7U) e->x[rd] = e->x[rs1] & imm;
            else if (f3 == 1U) e->x[rd] = e->x[rs1] << sh;
            else if (f3 == 5U) e->x[rd] = ((insn >> 30) & 1U) ? (uint64_t)((int64_t)e->x[rs1] >> sh) : (e->x[rs1] >> sh);
        } else if (op == 0x1bU) { /* OP-IMM-32 */
            uint32_t v = (uint32_t)e->x[rs1];
            uint32_t imm = (uint32_t)emu_sext(insn >> 20, 12U);
            uint32_t sh = (insn >> 20) & 31U;
            uint32_t r = 0U;
            if (f3 == 0U) r = v + imm;
            else if (f3 == 1U) r = v << sh;
            else if (f3 == 5U) r = ((insn >> 30) & 1U) ? (uint32_t)((int32_t)v >> sh) : (v >> sh);
            e->x[rd] = (uint64_t)(int64_t)(int32_t)r;
        } else if (op == 0x33U) { /* OP */
            uint64_t a = e->x[rs1], b = e->x[rs2];
            if (f7 == 0x01U) {
                if (f3 == 0U) e->x[rd] = a * b;
                else if (f3 == 4U) e->x[rd] = b == 0U ? UINT64_MAX : (uint64_t)((int64_t)a / (int64_t)b);
                else if (f3 == 5U) e->x[rd] = b == 0U ? UINT64_MAX : (a / b);
                else if (f3 == 6U) e->x[rd] = b == 0U ? a : (uint64_t)((int64_t)a % (int64_t)b);
                else if (f3 == 7U) e->x[rd] = b == 0U ? a : (a % b);
            } else {
                if (f3 == 0U) e->x[rd] = f7 == 0x20U ? (a - b) : (a + b);
                else if (f3 == 1U) e->x[rd] = a << (b & 63U);
                else if (f3 == 2U) e->x[rd] = (int64_t)a < (int64_t)b ? 1U : 0U;
                else if (f3 == 3U) e->x[rd] = a < b ? 1U : 0U;
                else if (f3 == 4U) e->x[rd] = a ^ b;
                else if (f3 == 5U) e->x[rd] = f7 == 0x20U ? (uint64_t)((int64_t)a >> (b & 63U)) : (a >> (b & 63U));
                else if (f3 == 6U) e->x[rd] = a | b;
                else if (f3 == 7U) e->x[rd] = a & b;
            }
        } else if (op == 0x3bU) { /* OP-32 */
            uint32_t a = (uint32_t)e->x[rs1], b = (uint32_t)e->x[rs2], r = 0U;
            if (f7 == 0x01U) {
                if (f3 == 0U) r = a * b;
                else if (f3 == 4U) r = b == 0U ? UINT32_MAX : (uint32_t)((int32_t)a / (int32_t)b);
                else if (f3 == 5U) r = b == 0U ? UINT32_MAX : (a / b);
                else if (f3 == 6U) r = b == 0U ? a : (uint32_t)((int32_t)a % (int32_t)b);
                else if (f3 == 7U) r = b == 0U ? a : (a % b);
            } else {
                if (f3 == 0U) r = f7 == 0x20U ? (a - b) : (a + b);
                else if (f3 == 1U) r = a << (b & 31U);
                else if (f3 == 5U) r = f7 == 0x20U ? (uint32_t)((int32_t)a >> (b & 31U)) : (a >> (b & 31U));
            }
            e->x[rd] = (uint64_t)(int64_t)(int32_t)r;
        } else {
            fprintf(stderr, "emu: illegal insn 0x%08x at 0x%llx\n", insn, (unsigned long long)e->pc);
            return 1;
        }
        e->pc = next_pc;
    }
    fprintf(stderr, "emu: step limit exceeded\n");
    return 1;
}

static int run_c17b_in_emu(
    const uint8_t *payload,
    size_t payload_sz,
    int64_t *ret_out,
    char *stdout_out,
    size_t stdout_cap
)
{
    CHECK(payload_sz >= 64U && memcmp(payload, C17_BIN_MAGIC, 16U) == 0);
    uint64_t text_sz = c17_read_u32(payload + 24U);
    uint64_t ro_sz = c17_read_u32(payload + 28U);
    uint64_t data_sz = c17_read_u32(payload + 32U);
    uint64_t bss_sz = c17_read_u32(payload + 36U);
    uint64_t entry_off = c17_read_u32(payload + 40U);
    uint64_t int_cnt = c17_read_u32(payload + 44U);
    uint64_t ext_cnt = c17_read_u32(payload + 48U);
    uint64_t str_sz = c17_read_u32(payload + 52U);

    uint64_t off_text = 64U;
    uint64_t off_ro = off_text + text_sz;
    uint64_t off_data = off_ro + ro_sz;
    uint64_t off_int = off_data + data_sz;
    uint64_t off_ext = off_int + int_cnt * 16U;
    uint64_t off_str = off_ext + ext_cnt * 24U;
    CHECK(off_str + str_sz <= payload_sz);

    uint64_t text_pages = (text_sz + 4095U) & ~UINT64_C(4095);
    uint64_t ro_pages = ro_sz > 0U ? ((ro_sz + 4095U) & ~UINT64_C(4095)) : 0U;
    uint64_t rw_pages = (data_sz + bss_sz) > 0U ? ((data_sz + bss_sz + 4095U) & ~UINT64_C(4095)) : 0U;
    uint64_t total_pages = text_pages + ro_pages + rw_pages;
    CHECK(total_pages + 65536U <= EMU_MEM_SIZE);

    struct emu_state *e = (struct emu_state *)calloc(1U, sizeof(*e));
    CHECK(e != NULL);
    e->mem = (uint8_t *)calloc(1U, EMU_MEM_SIZE);
    CHECK(e->mem != NULL);

    memcpy(e->mem, payload + off_text, (size_t)text_sz);
    if (ro_sz > 0U) memcpy(e->mem + text_pages, payload + off_ro, (size_t)ro_sz);
    if (data_sz > 0U) memcpy(e->mem + text_pages + ro_pages, payload + off_data, (size_t)data_sz);

    for (uint64_t i = 0U; i < int_cnt; ++i) {
        const uint8_t *r = payload + off_int + i * 16U;
        uint64_t po = c17_read_u64(r);
        uint64_t to = c17_read_u64(r + 8U);
        c17_write_u64(e->mem + po, EMU_BASE + to);
    }
    const char *strtab = (const char *)(payload + off_str);
    for (uint64_t i = 0U; i < ext_cnt; ++i) {
        const uint8_t *r = payload + off_ext + i * 24U;
        uint64_t po = c17_read_u64(r);
        uint32_t no = c17_read_u32(r + 8U);
        int64_t add = (int64_t)c17_read_u64(r + 16U);
        uint64_t ta = 0U;
        if (!emu_lookup_trap(strtab + no, &ta)) {
            fprintf(stderr, "emu: unknown symbol '%s'\n", strtab + no);
            free(e->mem);
            free(e);
            return 1;
        }
        c17_write_u64(e->mem + po, ta + (uint64_t)add);
    }

    e->heap_bump = (size_t)total_pages + 4096U;
    e->x[2] = EMU_BASE + EMU_MEM_SIZE - 16U; /* sp */
    e->x[1] = EMU_HALT_RA;                   /* ra */
    e->x[10] = 0U;                           /* argc */
    e->x[11] = 0U;                           /* argv */
    e->pc = EMU_BASE + entry_off;

    int rc = emu_exec(e, ret_out, stdout_out, stdout_cap);
    free(e->mem);
    free(e);
    return rc;
}

static int compile_and_run(const char *src, int64_t *ret_out, char *stdout_out, size_t stdout_cap)
{
    char err[256] = {0};
    char *pp = c17_preprocess("test.c", src, NULL, err, sizeof(err));

    if (pp == NULL) {
        fprintf(stderr, "pp fail: %s\n", err);
        return 1;
    }
    struct c17_tu *tu = c17_parse(pp, err, sizeof(err));
    free(pp);
    if (tu == NULL) {
        fprintf(stderr, "parse fail: %s\n", err);
        return 1;
    }
    struct c17_obj obj = {0};
    if (!c17_codegen(tu, &obj, NULL, err, sizeof(err))) {
        fprintf(stderr, "codegen fail: %s\n", err);
        c17_tu_free(tu);
        return 1;
    }
    c17_tu_free(tu);
    struct c17_buf payload = {0};
    if (!c17_link_payload(&obj, 1U, &payload, err, sizeof(err))) {
        fprintf(stderr, "link fail: %s\n", err);
        c17_obj_free(&obj);
        return 1;
    }
    c17_obj_free(&obj);
    int rc = run_c17b_in_emu(payload.data, payload.len, ret_out, stdout_out, stdout_cap);
    c17_buf_free(&payload);
    return rc;
}

/* ---------- Test Suites ---------- */

static int test_c17_expressions_and_types(void)
{
    int64_t rv = 0;

    /* Arithmetic, precedence, 64-bit constants, signed/unsigned 32-bit comparison, shifts, bitwise. */
    CHECK(compile_and_run(
        "#include <stdint.h>\n"
        "#include <stdbool.h>\n"
        "int main(void) {\n"
        "  int a = 10, b = -3;\n"
        "  unsigned int u = 0xffffffffu;\n"
        "  bool eq = (u == -1);\n"
        "  int64_t big = 0x123456789abcdef0LL;\n"
        "  int hi = (int)((big >> 32) & 0xff);\n"
        "  int lo = (int)(big & 0xff);\n"
        "  int div_s = (-17) / 5;\n"
        "  int mod_s = (-17) % 5;\n"
        "  unsigned int div_u = 100u / 7u;\n"
        "  int c = (a > 5 && b < 0) ? (a * 3 + b) : 0;\n"
        "  if (!eq || hi != 0x78 || lo != 0xf0 || div_s != -3 || mod_s != -2 || div_u != 14) return 1;\n"
        "  return c;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 27);
    return 0;
}

static int test_c17_control_flow_and_recursion(void)
{
    int64_t rv = 0;

    CHECK(compile_and_run(
        "int fib(int n) { return n <= 1 ? n : fib(n - 1) + fib(n - 2); }\n"
        "int main(void) {\n"
        "  int sum = 0;\n"
        "  for (int i = 0; i < 10; ++i) {\n"
        "    if (i == 3) continue;\n"
        "    switch (i) {\n"
        "    case 0: sum += 1; break;\n"
        "    case 5: sum += 10; break;\n"
        "    default: sum += i; break;\n"
        "    }\n"
        "  }\n"
        "  int d = 0;\n"
        "  do { d++; } while (d < 4);\n"
        "  if (d != 4) goto bad;\n"
        "  return sum + fib(10);\n"
        "bad:\n"
        "  return -1;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    /* i=0:+1, 1:+1, 2:+2, 3:skip, 4:+4, 5:+10, 6:+6, 7:+7, 8:+8, 9:+9 = 48; fib(10)=55 => 103 */
    CHECK(rv == 103);
    return 0;
}

static int test_c17_structs_pointers_arrays_and_compound(void)
{
    int64_t rv = 0;

    CHECK(compile_and_run(
        "#include <stddef.h>\n"
        "struct Pair { char tag; int a; long b; };\n"
        "enum { BASE = 10, STEP = 5 };\n"
        "typedef struct Pair Pair;\n"
        "int g_arr[] = { 3, 7, 11 };\n"
        "const char *g_msg = \"hello\";\n"
        "static int counter(void) { static int c = 0; return ++c; }\n"
        "int main(void) {\n"
        "  Pair p1 = { 'A', BASE, 20 };\n"
        "  Pair p2;\n"
        "  p2 = p1;\n"
        "  Pair *pp = &p2;\n"
        "  pp->a += STEP;\n"
        "  int m[2][3] = { {1, 2, 3}, {4, 5, 6} };\n"
        "  int idx = 0;\n"
        "  int arr[3] = { 10, 20, 30 };\n"
        "  arr[idx++] += 5;\n"
        "  if (idx != 1 || arr[0] != 15 || arr[1] != 20) return 1;\n"
        "  int *q = &g_arr[0];\n"
        "  int v0 = *q++;\n"
        "  int v1 = *q;\n"
        "  long diff = (&g_arr[2]) - (&g_arr[0]);\n"
        "  char local_s[] = \"abc\";\n"
        "  if (sizeof(local_s) != 4 || local_s[2] != 'c' || g_msg[1] != 'e') return 2;\n"
        "  if (offsetof(Pair, a) != 4 || offsetof(Pair, b) != 8) return 3;\n"
        "  return pp->a + (int)pp->b + m[1][2] + v0 + v1 + (int)diff + counter() + counter();\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    /* 15 + 20 + 6 + 3 + 7 + 2 + 1 + 2 = 56 */
    CHECK(rv == 56);
    return 0;
}

static int test_c17_fnptr_varargs_stack_args_and_libc(void)
{
    int64_t rv = 0;
    char out[256] = {0};

    CHECK(compile_and_run(
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n"
        "#include <stdarg.h>\n"
        "#define ADD(x, y) ((x) + (y))\n"
        "#define STR(x) #x\n"
        "#define CAT(a, b) a##b\n"
        "int add2(int x, int y) { return ADD(x, y); }\n"
        "int sum10(int a, int b, int c, int d, int e, int f, int g, int h, int i, int j) {\n"
        "  return a+b+c+d+e+f+g+h+i+j;\n"
        "}\n"
        "int vsum(int count, ...) {\n"
        "  va_list ap;\n"
        "  va_start(ap, count);\n"
        "  int s = 0;\n"
        "  for (int i = 0; i < count; ++i) s += va_arg(ap, int);\n"
        "  va_end(ap);\n"
        "  return s;\n"
        "}\n"
        "int main(void) {\n"
        "  int (*fp)(int, int) = add2;\n"
        "  int CAT(r, 1) = fp(12, 30);\n"
        "  int r2 = sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10);\n"
        "  int r3 = vsum(4, 10, 20, 30, 40);\n"
        "  char *buf = (char *)malloc(32);\n"
        "  memcpy(buf, STR(ok_val), 7);\n"
        "  int sl = (int)strlen(buf);\n"
        "  int eq = (strcmp(buf, \"ok_val\") == 0);\n"
        "  printf(\"r1=%d r2=%d r3=%d s=%s\", r1, r2, r3, buf);\n"
        "  free(buf);\n"
        "  if (!eq || sl != 6) return 99;\n"
        "  return r1 + r2 + r3;\n"
        "}\n",
        &rv, out, sizeof(out)
    ) == 0);
    CHECK(rv == 42 + 55 + 100);
    CHECK(strcmp(out, "r1=42 r2=55 r3=100 s=ok_val") == 0);
    return 0;
}

static int test_c17_multifile_cli_asm_and_elf_package(const char *dir)
{
    char hpath[256], c1[256], c2[256], o1[256], o2[256], spath[256], bpath[256], epath[256], crt_path[256];

    snprintf(hpath, sizeof(hpath), "%s/util.h", dir);
    snprintf(c1, sizeof(c1), "%s/util.c", dir);
    snprintf(c2, sizeof(c2), "%s/main.c", dir);
    snprintf(o1, sizeof(o1), "%s/util.o", dir);
    snprintf(o2, sizeof(o2), "%s/main.o", dir);
    snprintf(spath, sizeof(spath), "%s/util.s", dir);
    snprintf(bpath, sizeof(bpath), "%s/prog.bin", dir);
    snprintf(epath, sizeof(epath), "%s/prog.elf", dir);
    snprintf(crt_path, sizeof(crt_path), "%s/fake_crt0.elf", dir);

    const char *h_txt = "#define SCALE 3\nextern int compute(int x);\nextern int g_bias;\n";
    const char *c1_txt =
        "#include \"util.h\"\n"
        "int g_bias = 7;\n"
        "int compute(int x) { return x * SCALE + g_bias; }\n";
    const char *c2_txt =
        "#include <stdio.h>\n"
        "#include \"util.h\"\n"
        "int main(void) {\n"
        "  int v = compute(11);\n"
        "  printf(\"v=%d\", v);\n"
        "  return v;\n"
        "}\n";
    CHECK(c17_write_file(hpath, (const uint8_t *)h_txt, strlen(h_txt), 0644));
    CHECK(c17_write_file(c1, (const uint8_t *)c1_txt, strlen(c1_txt), 0644));
    CHECK(c17_write_file(c2, (const uint8_t *)c2_txt, strlen(c2_txt), 0644));

    /* 1. Compile -S assembly output */
    char *argv_s[] = {"c17", "-S", "-I", (char *)dir, c1, "-o", spath, NULL};
    CHECK(c17_cmd_main(7, argv_s) == 0);
    size_t s_sz = 0U;
    uint8_t *s_bytes = c17_read_file(spath, &s_sz);
    CHECK(s_bytes != NULL && strstr((const char *)s_bytes, "compute:") != NULL);
    free(s_bytes);

    /* 2. Compile -c separate object files */
    char *argv_c1[] = {"c17", "-c", "-I", (char *)dir, c1, "-o", o1, NULL};
    char *argv_c2[] = {"c17", "-c", "-I", (char *)dir, c2, "-o", o2, NULL};
    CHECK(c17_cmd_main(7, argv_c1) == 0);
    CHECK(c17_cmd_main(7, argv_c2) == 0);

    /* 3. Link both .o files into raw C17B payload and run in RV64IM emulator */
    char *argv_lnk[] = {"c17", "--crt0", "none", o1, o2, "-o", bpath, NULL};
    CHECK(c17_cmd_main(7, argv_lnk) == 0);
    size_t b_sz = 0U;
    uint8_t *b_bytes = c17_read_file(bpath, &b_sz);
    CHECK(b_bytes != NULL);
    int64_t rv = 0;
    char out[128] = {0};
    CHECK(run_c17b_in_emu(b_bytes, b_sz, &rv, out, sizeof(out)) == 0);
    CHECK(rv == 40);
    CHECK(strcmp(out, "v=40") == 0);
    free(b_bytes);

    /* 4. Synthesize a valid 3-segment W^X crt0.elf (with .bss tail) and verify ELF64 packaging. */
    uint8_t *fake = (uint8_t *)calloc(1U, 3U * 4096U + 128U);
    CHECK(fake != NULL);
    fake[0] = 0x7f; fake[1] = 'E'; fake[2] = 'L'; fake[3] = 'F';
    fake[4] = 2; fake[5] = 1; fake[6] = 1;
    c17_write_u16(fake + 16, 2);   /* ET_EXEC */
    c17_write_u16(fake + 18, 243); /* EM_RISCV */
    c17_write_u32(fake + 20, 1);
    c17_write_u64(fake + 24, 0x40000000ULL);
    c17_write_u64(fake + 32, 64);  /* e_phoff */
    c17_write_u16(fake + 52, 64);
    c17_write_u16(fake + 54, 56);
    c17_write_u16(fake + 56, 3);
    /* PHDR 0: text */
    c17_write_u32(fake + 64, 1); c17_write_u32(fake + 68, 5);
    c17_write_u64(fake + 72, 4096); c17_write_u64(fake + 80, 0x40000000ULL);
    c17_write_u64(fake + 88, 0x40000000ULL); c17_write_u64(fake + 96, 4096);
    c17_write_u64(fake + 104, 4096); c17_write_u64(fake + 112, 4096);
    /* PHDR 1: rodata */
    c17_write_u32(fake + 120, 1); c17_write_u32(fake + 124, 4);
    c17_write_u64(fake + 128, 8192); c17_write_u64(fake + 136, 0x40001000ULL);
    c17_write_u64(fake + 144, 0x40001000ULL); c17_write_u64(fake + 152, 4096);
    c17_write_u64(fake + 160, 4096); c17_write_u64(fake + 168, 4096);
    /* PHDR 2: data (128 bytes file) + bss (8192 bytes memsz = 2 pages) */
    c17_write_u32(fake + 176, 1); c17_write_u32(fake + 180, 6);
    c17_write_u64(fake + 184, 12288); c17_write_u64(fake + 192, 0x40002000ULL);
    c17_write_u64(fake + 200, 0x40002000ULL); c17_write_u64(fake + 208, 128);
    c17_write_u64(fake + 216, 8192); c17_write_u64(fake + 224, 4096);
    memcpy(fake + 12288 + 32, C17_ANCHOR_MAGIC, 16U);
    CHECK(c17_write_file(crt_path, fake, 3U * 4096U + 128U, 0755));
    free(fake);

    char *argv_elf[] = {"c17", "--crt0", crt_path, o1, o2, "-o", epath, NULL};
    CHECK(c17_cmd_main(7, argv_elf) == 0);
    size_t e_sz = 0U;
    uint8_t *e_bytes = c17_read_file(epath, &e_sz);
    CHECK(e_bytes != NULL);
    /* Verify anchor patched to 0x40002000 + 8192 = 0x40004000 and payload starts at 12288 + 8192. */
    CHECK(c17_read_u64(e_bytes + 12288 + 32 + 16) == 0x40004000ULL);
    uint64_t p_sz = c17_read_u64(e_bytes + 12288 + 32 + 24);
    CHECK(p_sz >= 64U && memcmp(e_bytes + 12288 + 8192, C17_BIN_MAGIC, 16U) == 0);
    CHECK(c17_read_u64(e_bytes + 208) == 8192U + p_sz);
    CHECK((c17_read_u64(e_bytes + 216) % 4096U) == 0U);
    free(e_bytes);

    (void)unlink(hpath); (void)unlink(c1); (void)unlink(c2);
    (void)unlink(o1); (void)unlink(o2); (void)unlink(spath);
    (void)unlink(bpath); (void)unlink(epath); (void)unlink(crt_path);
    return 0;
}

static int test_c17_review_regressions(const char *dir)
{
    int64_t rv = 0;
    char err[256] = {0};

    /* 1. Variadic > 8 args (a0..a7 contiguous with stack args) + 8 fixed params + varargs. */
    CHECK(compile_and_run(
        "#include <stdarg.h>\n"
        "int vsum(int n, ...) {\n"
        "  va_list ap; va_start(ap, n);\n"
        "  int s = 0;\n"
        "  for (int i = 0; i < n; ++i) s += va_arg(ap, int);\n"
        "  va_end(ap); return s;\n"
        "}\n"
        "int vsum8(int a, int b, int c, int d, int e, int f, int g, int h, ...) {\n"
        "  va_list ap; va_start(ap, h);\n"
        "  int x = va_arg(ap, int); int y = va_arg(ap, int);\n"
        "  va_end(ap); return a+b+c+d+e+f+g+h+x+y;\n"
        "}\n"
        "int main(void) {\n"
        "  int s1 = vsum(10, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);\n"
        "  int s2 = vsum8(1, 2, 3, 4, 5, 6, 7, 8, 100, 200);\n"
        "  if (s1 != 55 || s2 != 336) return 1;\n"
        "  return 0;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 0);

    /* 2. Signed long vs uint comparison, bitwise/ternary 32-bit normalization, compound shift,
     *    hex > INT64_MAX, call arg _Bool conversion, pid_t == 8, offsetof & &g_arr[2] & &g_pair.a
     *    in constant expressions, file-scope sizeof(a++), #if signed >> and \x long escape. */
    CHECK(compile_and_run(
        "#include <stdint.h>\n"
        "#include <stdbool.h>\n"
        "#include <stddef.h>\n"
        "#include <sys/types.h>\n"
        "#include <dirent.h>\n"
        "#if ((-4) >> 1) != -2\n#error bad signed shift in #if\n#endif\n"
        "struct Pair { char tag; int a; long b; };\n"
        "enum { OFF_B = offsetof(struct Pair, b) };\n"
        "char pad_arr[offsetof(struct Pair, b)];\n"
        "int g_arr[3] = { 1, 2, 11 };\n"
        "struct Pair g_pair = { 'Z', 42, 99 };\n"
        "int *gp1 = &g_arr[2];\n"
        "int *gp2 = &g_pair.a;\n"
        "int g_inc_dummy;\n"
        "int g_sz_arr[sizeof(g_inc_dummy++)];\n"
        "int take_bool(_Bool b) { return b; }\n"
        "int main(void) {\n"
        "  long s = -1L; unsigned int u = 1U;\n"
        "  if (!(s < u)) return 1;\n"
        "  int neg1 = -1;\n"
        "  if ((long)(neg1 | u) != 4294967295L) return 2;\n"
        "  if ((neg1 | u) != 0xffffffffUL) return 3;\n"
        "  if ((long)(1 ? neg1 : u) != 4294967295L) return 4;\n"
        "  unsigned int shv = 0x80000000u;\n"
        "  shv >>= 1L;\n"
        "  if (shv != 0x40000000u) return 5;\n"
        "  if ((0xffffffffffffffff >> 1) != 0x7fffffffffffffffUL) return 6;\n"
        "  if (take_bool(42) != 1 || take_bool(0) != 0) return 7;\n"
        "  if (sizeof(pid_t) != 8) return 8;\n"
        "  if (OFF_B != 8 || sizeof(pad_arr) != 8 || sizeof(g_sz_arr) != 16) return 9;\n"
        "  if (*gp1 != 11 || *gp2 != 42) return 10;\n"
        "  int esc = '\\x123456789ab';\n"
        "  if ((esc & 0xff) != 0xab) return 11;\n"
        "  return 0;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 0);

    /* 3. Negative parser & preprocessor tests: must fail cleanly (no hang, no crash). */
    CHECK(c17_parse("} int main(void){return 0;}\n", err, sizeof(err)) == NULL);
    CHECK(c17_parse("123;\n", err, sizeof(err)) == NULL);
    CHECK(c17_parse("int a; int b = a++;\n", err, sizeof(err)) == NULL);
    {
        struct c17_tu *t1 = c17_parse("struct S { int x; }; struct S f(void) { struct S s; return s; }\n", err, sizeof(err));
        CHECK(t1 != NULL);
        c17_tu_free(t1);
        struct c17_tu *t2 = c17_parse("struct S { int x; }; int f(struct S s) { return s.x; }\n", err, sizeof(err));
        CHECK(t2 != NULL);
        c17_tu_free(t2);
    }
    CHECK(c17_preprocess("t.c", "#define ADD(a,b) ((a)+(b))\nint x = ADD(1, 2\n", NULL, err, sizeof(err)) == NULL);

    /* 4. CLI -U / -D ordering (-U FOO -D FOO=7 defines 7; -D FOO=7 -U FOO leaves FOO undefined). */
    char cpath[256], eout[256];
    snprintf(cpath, sizeof(cpath), "%s/du_order.c", dir);
    snprintf(eout, sizeof(eout), "%s/du_order.i", dir);
    const char *du_src = "#ifdef FOO\nint v = FOO;\n#else\nint v = -1;\n#endif\n";
    CHECK(c17_write_file(cpath, (const uint8_t *)du_src, strlen(du_src), 0644));
    char *argv_ud[] = {"c17", "-E", "-U", "FOO", "-D", "FOO=7", cpath, "-o", eout, NULL};
    CHECK(c17_cmd_main(9, argv_ud) == 0);
    size_t esz = 0U;
    uint8_t *eb = c17_read_file(eout, &esz);
    CHECK(eb != NULL && strstr((const char *)eb, "int v = 7;") != NULL);
    free(eb);

    char *argv_du[] = {"c17", "-E", "-D", "FOO=7", "-U", "FOO", cpath, "-o", eout, NULL};
    CHECK(c17_cmd_main(9, argv_du) == 0);
    eb = c17_read_file(eout, &esz);
    CHECK(eb != NULL && strstr((const char *)eb, "int v = -1;") != NULL);
    free(eb);
    (void)unlink(cpath);
    (void)unlink(eout);

    /* 5. Untrusted C17O relocation offset wraparound must be rejected cleanly. */
    struct c17_buf bad_obj = {0};
    CHECK(c17_buf_put_u32(&bad_obj, C17_OBJ_MAGIC));
    CHECK(c17_buf_put_u32(&bad_obj, C17_OBJ_VERSION));
    CHECK(c17_buf_put_u32(&bad_obj, 8U));  /* text_size = 8 */
    CHECK(c17_buf_put_u32(&bad_obj, 0U));  /* rodata_size */
    CHECK(c17_buf_put_u32(&bad_obj, 0U));  /* data_size */
    CHECK(c17_buf_put_u32(&bad_obj, 0U));  /* bss_size */
    CHECK(c17_buf_put_u32(&bad_obj, 1U));  /* sym_count = 1 */
    CHECK(c17_buf_put_u32(&bad_obj, 1U));  /* reloc_count = 1 */
    CHECK(c17_buf_put_u32(&bad_obj, 6U));  /* strtab_size = "\0main\0" */
    CHECK(c17_buf_put_u32(&bad_obj, 0U));
    CHECK(c17_buf_put_u64(&bad_obj, 0U));  /* 8 bytes text */
    /* 1 symbol: "main" in TEXT */
    CHECK(c17_buf_put_u32(&bad_obj, 1U));
    CHECK(c17_buf_putc(&bad_obj, C17_SEC_TEXT));
    CHECK(c17_buf_putc(&bad_obj, C17_BIND_GLOBAL));
    CHECK(c17_buf_put_u16(&bad_obj, 0U));
    CHECK(c17_buf_put_u64(&bad_obj, 0U));
    /* 1 bad reloc with offset = UINT64_MAX - 3 (would wrap offset + 8!) */
    CHECK(c17_buf_putc(&bad_obj, C17_SEC_TEXT));
    CHECK(c17_buf_putc(&bad_obj, C17_REL_ADDR_PAIR));
    CHECK(c17_buf_put_u16(&bad_obj, 0U));
    CHECK(c17_buf_put_u32(&bad_obj, 0U));
    CHECK(c17_buf_put_u64(&bad_obj, UINT64_MAX - 3U));
    CHECK(c17_buf_put_u64(&bad_obj, 0U));
    CHECK(c17_buf_append(&bad_obj, "\0main", 6U));
    struct c17_obj parsed_bad = {0};
    CHECK(!c17_obj_deserialize(bad_obj.data, bad_obj.len, &parsed_bad, err, sizeof(err)));
    c17_buf_free(&bad_obj);
    return 0;
}

static bool emu_dl_resolver(
    void *ctx,
    const char *name,
    bool skip_self,
    uintptr_t *addr_out,
    uint64_t *size_out
)
{
    (void)ctx;
    (void)skip_self;
    uint64_t addr = 0U;
    if (!emu_lookup_trap(name, &addr)) {
        return false;
    }
    *addr_out = (uintptr_t)addr;
    if (size_out != NULL) *size_out = 0U;
    return true;
}

static int test_c17_archive_linking_and_shared_elf(const char *dir)
{
    char c_add[256], c_mul[256], c_unused[256], c_app[256], c_plug[256];
    char o_add[256], o_mul[256], o_unused[256], ar_path[256], b_app[256], so_path[256];

    snprintf(c_add, sizeof(c_add), "%s/m_add.c", dir);
    snprintf(c_mul, sizeof(c_mul), "%s/m_mul.c", dir);
    snprintf(c_unused, sizeof(c_unused), "%s/m_unused.c", dir);
    snprintf(c_app, sizeof(c_app), "%s/app.c", dir);
    snprintf(c_plug, sizeof(c_plug), "%s/plug.c", dir);
    snprintf(o_add, sizeof(o_add), "%s/m_add.o", dir);
    snprintf(o_mul, sizeof(o_mul), "%s/m_mul.o", dir);
    snprintf(o_unused, sizeof(o_unused), "%s/m_unused.o", dir);
    snprintf(ar_path, sizeof(ar_path), "%s/libcalc.a", dir);
    snprintf(b_app, sizeof(b_app), "%s/app.c17b", dir);
    snprintf(so_path, sizeof(so_path), "%s/libplug.so", dir);

    const char *s_add = "int lib_add(int a, int b) { return a + b; }\n";
    /* Transitive archive dependency: lib_calc calls lib_add. */
    const char *s_mul = "extern int lib_add(int, int);\nint lib_calc(int x, int y) { return lib_add(x * y, 5); }\n";
    /* Unused member that ALSO defines main: selective archive extraction MUST NOT pull it! */
    const char *s_unused = "int main(void) { return 999; }\nint unused_fn(void) { return 1; }\n";
    const char *s_app = "extern int lib_calc(int, int);\nint main(void) { return lib_calc(6, 7); }\n";

    CHECK(c17_write_file(c_add, (const uint8_t *)s_add, strlen(s_add), 0644));
    CHECK(c17_write_file(c_mul, (const uint8_t *)s_mul, strlen(s_mul), 0644));
    CHECK(c17_write_file(c_unused, (const uint8_t *)s_unused, strlen(s_unused), 0644));
    CHECK(c17_write_file(c_app, (const uint8_t *)s_app, strlen(s_app), 0644));

    char *av_c1[] = {"c17", "-c", c_add, "-o", o_add, NULL};
    char *av_c2[] = {"c17", "-c", c_mul, "-o", o_mul, NULL};
    char *av_c3[] = {"c17", "-c", c_unused, "-o", o_unused, NULL};
    CHECK(c17_cmd_main(5, av_c1) == 0);
    CHECK(c17_cmd_main(5, av_c2) == 0);
    CHECK(c17_cmd_main(5, av_c3) == 0);

    /* Archive with m_add BEFORE m_mul (tests fixed-point pass) + conflicting unused member. */
    char *av_ar[] = {"ar", "rcs", ar_path, o_add, o_mul, o_unused, NULL};
    CHECK(tu_cmd_ar(6, av_ar) == 0);

    /* Link via -L <dir> -lcalc and execute on RV64IM emulator. */
    char *av_lk[] = {"c17", "--crt0", "none", c_app, "-L", (char *)dir, "-lcalc", "-lm", "-o", b_app, NULL};
    CHECK(c17_cmd_main(10, av_lk) == 0);
    size_t bsz = 0U;
    uint8_t *braw = c17_read_file(b_app, &bsz);
    CHECK(braw != NULL);
    int64_t rv = 0;
    CHECK(run_c17b_in_emu(braw, bsz, &rv, NULL, 0U) == 0);
    CHECK(rv == 47);
    free(braw);

    /* Unknown library name must fail cleanly. */
    char *av_badl[] = {"c17", "--crt0", "none", c_app, "-L", (char *)dir, "-lnosuchlib", "-o", b_app, NULL};
    CHECK(c17_cmd_main(9, av_badl) != 0);

    /* Compile a shared library with c17 -shared -fPIC:
     * exercises internal helper, R_RISCV_RELATIVE global string pointer, and R_RISCV_64 external strlen! */
    const char *s_plug =
        "#include <string.h>\n"
        "const char *plug_tag = \"micros_so\";\n"
        "static int mul_plus(int a, int b) { return a * b + 1; }\n"
        "int plug_compute(int x, int y) { return mul_plus(x, y) + (int)strlen(plug_tag); }\n";
    CHECK(c17_write_file(c_plug, (const uint8_t *)s_plug, strlen(s_plug), 0644));

    char *av_so[] = {"c17", "-shared", "-fPIC", c_plug, "-o", so_path, NULL};
    CHECK(c17_cmd_main(6, av_so) == 0);

    size_t so_sz = 0U;
    uint8_t *so_bytes = c17_read_file(so_path, &so_sz);
    CHECK(so_bytes != NULL && so_sz > 4096U);

    /* Validate ET_DYN shared library through the real micros dynamic loader core! */
    struct micros_dl_image_plan plan = {0};
    struct micros_dl_dynamic_info dyn = {0};
    char dl_err[128] = {0};

    CHECK(micros_dl_parse_elf(so_bytes, so_sz, &plan, dl_err, sizeof(dl_err)));
    CHECK(plan.load_count == 3U && plan.has_dynamic);
    CHECK(plan.map_size <= EMU_MEM_SIZE - 0x20000U);

    struct emu_state *e = (struct emu_state *)calloc(1U, sizeof(*e));
    CHECK(e != NULL);
    e->mem = (uint8_t *)calloc(1U, EMU_MEM_SIZE);
    CHECK(e->mem != NULL);

    const uint64_t so_off = 0x10000U; /* Non-zero relocation bias inside EMU_BASE! */
    const uintptr_t load_bias = (uintptr_t)(EMU_BASE + so_off);
    uint8_t *mapped = e->mem + so_off;

    CHECK(micros_dl_load_segments(so_bytes, so_sz, &plan, mapped, (size_t)plan.map_size, dl_err, sizeof(dl_err)));
    CHECK(micros_dl_parse_dynamic(mapped, &plan, &dyn, dl_err, sizeof(dl_err)));
    CHECK(dyn.has_symtab && dyn.has_strtab && dyn.has_hash && dyn.has_rela);
    CHECK(micros_dl_apply_relocations(mapped, &plan, &dyn, load_bias, emu_dl_resolver, NULL, dl_err, sizeof(dl_err)));

    uintptr_t fn_addr = 0U;
    uint64_t fn_sz = 0U;
    uint8_t fn_bind = 0U;
    CHECK(micros_dl_lookup_symbol(mapped, &plan, &dyn, load_bias, "plug_compute", &fn_addr, &fn_sz, &fn_bind));
    CHECK(fn_addr > load_bias && fn_bind == MICROS_DL_STB_GLOBAL);

    /* Verify dladdr reverse lookup resolves both exact entry and interior PC of plug_compute. */
    const char *rev_name = NULL;
    uintptr_t rev_addr = 0U;
    CHECK(micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, fn_addr, &rev_name, &rev_addr));
    CHECK(rev_name != NULL && strcmp(rev_name, "plug_compute") == 0 && rev_addr == fn_addr);
    CHECK(fn_sz >= 8U);
    rev_name = NULL;
    rev_addr = 0U;
    CHECK(micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, fn_addr + 4U, &rev_name, &rev_addr));
    CHECK(rev_name != NULL && strcmp(rev_name, "plug_compute") == 0 && rev_addr == fn_addr);

    /* Execute plug_compute(6, 7) on RV64IM emulator at load_bias: 6*7 + 1 + strlen("micros_so")(9) = 52! */
    e->heap_bump = (size_t)(so_off + plan.map_size + 4096U);
    e->x[2] = EMU_BASE + EMU_MEM_SIZE - 16U;
    e->x[1] = EMU_HALT_RA;
    e->x[10] = 6U;
    e->x[11] = 7U;
    e->pc = (uint64_t)fn_addr;
    rv = 0;
    CHECK(emu_exec(e, &rv, NULL, 0U) == 0);
    CHECK(rv == 52);

    free(e->mem);
    free(e);
    free(so_bytes);

    (void)unlink(c_add); (void)unlink(c_mul); (void)unlink(c_unused);
    (void)unlink(c_app); (void)unlink(c_plug);
    (void)unlink(o_add); (void)unlink(o_mul); (void)unlink(o_unused);
    (void)unlink(ar_path); (void)unlink(b_app); (void)unlink(so_path);
    return 0;
}

static int test_c17_floating_point_and_math(const char *dir)
{
    int64_t rv = 0;
    char out[256] = {0};

    /* 1. Core float/double arithmetic, literals (.5, 1e2, hex float 0x1.8p+1), casts, compound ops */
    CHECK(compile_and_run(
        "#include <stdio.h>\n"
        "double g_pi = 3.5;\n"
        "double g_neg = -2.25;\n"
        "float g_arr[2] = { .5f, 0x1.8p+1f };\n"
        "struct pt { float x; double y; } g_pt = { 1.5f, 2.0 * 3.0 + 0.25 };\n"
        "int g_trunc = (int)7.9;\n"
        "int g_cmp = (1.5 > 1.0) + (!-0.0) + (0.0 ? 10 : 1);\n"
        "double mix_fn(float a, int b, double c) { return a + b * c; }\n"
        "int main(void) {\n"
        "  float f = g_arr[0] + g_arr[1]; /* 0.5 + 3.0 = 3.5f */\n"
        "  f *= 2.0f; /* 7.0f */\n"
        "  f++; /* 8.0f */\n"
        "  double d = mix_fn(f, 3, g_pi); /* 8 + 10.5 = 18.5 */\n"
        "  d += g_neg; /* 16.25 */\n"
        "  d -= g_pt.y; /* 10.0 */\n"
        "  double q = 1.0e2 / d; /* 10.0 */\n"
        "  unsigned long ul = (unsigned long)q;\n"
        "  double back = (double)ul + (double)g_pt.x; /* 11.5 */\n"
        "  printf(\"%.2f %.2f %d %d\", f, back, g_trunc, g_cmp);\n"
        "  return (int)(back * 2.0) + g_trunc + g_cmp; /* 23 + 7 + 3 = 33 */\n"
        "}\n",
        &rv, out, sizeof(out)
    ) == 0);
    CHECK(rv == 33 && strcmp(out, "8.00 11.50 7 3") == 0);

    /* 2. IEEE-754 -0.0, NaN, Inf comparisons, truthiness, _Generic, and <math.h> */
    memset(out, 0, sizeof(out));
    CHECK(compile_and_run(
        "#include <math.h>\n"
        "#include <stdio.h>\n"
        "int main(void) {\n"
        "  double nz = -0.0;\n"
        "  double pz = 0.0;\n"
        "  double n = NAN;\n"
        "  double inf = INFINITY;\n"
        "  int ok = 1;\n"
        "  if (!(nz == pz)) ok = 0;\n"
        "  if (nz != pz) ok = 0;\n"
        "  if (nz) ok = 0;         /* -0.0 MUST be false */\n"
        "  if (!(!nz)) ok = 0;\n"
        "  if (!n) ok = 0;         /* NaN MUST be true */\n"
        "  if (n == n) ok = 0;     /* NaN == NaN is false */\n"
        "  if (!(n != n)) ok = 0;\n"
        "  if (n < 1.0 || n <= 1.0 || n > 1.0 || n >= 1.0) ok = 0;\n"
        "  if (!(inf > 1e100)) ok = 0;\n"
        "  if (!isnan(n) || !isinf(inf) || !isfinite(pz) || !signbit(nz) || signbit(pz)) ok = 0;\n"
        "  float fn = NAN;\n"
        "  if (!isnan(fn)) ok = 0;\n"
        "  double s = sqrt(2.0) * sqrt(2.0);\n"
        "  double trig = sin(0.5) * sin(0.5) + cos(0.5) * cos(0.5);\n"
        "  double pw = pow(2.0, 5.0);\n"
        "  printf(\"%.2f %.2f %.1f\", s, trig, pw);\n"
        "  return ok && fabs(s - 2.0) < 1e-9 && fabs(trig - 1.0) < 1e-9 && pw == 32.0 ? 77 : 1;\n"
        "}\n",
        &rv, out, sizeof(out)
    ) == 0);
    CHECK(rv == 77 && strcmp(out, "2.00 1.00 32.0") == 0);

    /* 3. Compile against REAL include/posix/math.h via -I include/posix */
    char cpath[256], bpath[256];
    snprintf(cpath, sizeof(cpath), "%s/real_math.c", dir);
    snprintf(bpath, sizeof(bpath), "%s/real_math.bin", dir);
    const char *rm_src =
        "#include <math.h>\n"
        "int main(void) {\n"
        "  double x = sqrt(81.0) + fabs(-3.0);\n"
        "  return isgreater(x, 11.5) && !isless(x, 12.0) ? (int)x : 1;\n"
        "}\n";
    CHECK(c17_write_file(cpath, (const uint8_t *)rm_src, strlen(rm_src), 0644));
    char *av_rm[] = {"c17", "--crt0", "none", "-I", MICROS_TEST_INCLUDE_DIR, cpath, "-lm", "-o", bpath, NULL};
    CHECK(c17_cmd_main(9, av_rm) == 0);
    size_t bsz = 0U;
    uint8_t *braw = c17_read_file(bpath, &bsz);
    CHECK(braw != NULL);
    CHECK(run_c17b_in_emu(braw, bsz, &rv, NULL, 0U) == 0 && rv == 12);
    free(braw);
    (void)unlink(cpath);
    (void)unlink(bpath);

    /* 4. Review regressions: const FP/int eval, implicit global FP->int, float comparisons/truthiness,
     *    large unsigned/negative signed int<->FP casts, int-LHS compound assign, single-eval isgreater,
     *    va_arg(ap, double) with promoted float, and single-rounded float literals. */
    memset(out, 0, sizeof(out));
    CHECK(compile_and_run(
        "#include <math.h>\n"
        "#include <stdarg.h>\n"
        "#include <stdint.h>\n"
        "#include <stdio.h>\n"
        "#include <string.h>\n"
        "double g_idiv = 1 / 2;\n"
        "double g_mix_idiv = 1.0 + (3 / 2);\n"
        "double g_neg_u32 = -1U;\n"
        "double g_not_u32 = ~0U;\n"
        "int g_imp_trunc = 7.9;\n"
        "_Bool g_imp_nz = -0.0;\n"
        "_Bool g_imp_pos = 0.5;\n"
        "unsigned int g_neg_half = -0.5;\n"
        "int g_side_cnt = 0;\n"
        "double side_fn(double v) { g_side_cnt++; return v; }\n"
        "double sum_va(int n, ...) {\n"
        "  va_list ap; double s = 0.0;\n"
        "  va_start(ap, n);\n"
        "  for (int i = 0; i < n; ++i) s += va_arg(ap, double);\n"
        "  va_end(ap);\n"
        "  return s;\n"
        "}\n"
        "int main(void) {\n"
        "  int ok = 1;\n"
        "  if (g_idiv != 0.0 || g_mix_idiv != 2.0) ok = 0;\n"
        "  if (g_neg_u32 != 4294967295.0 || g_not_u32 != 4294967295.0) ok = 0;\n"
        "  if (g_imp_trunc != 7 || g_imp_nz != 0 || g_imp_pos != 1 || g_neg_half != 0U) ok = 0;\n"
        "  /* Float comparisons, unary negation, -0.0f / NaN control flow and logical ops */\n"
        "  float fnz = -0.0f, fpz = 0.0f, fnan = NAN, fa = 1.5f, fb = -fa;\n"
        "  if (!(fnz == fpz) || (fnz != fpz) || !(fb < fa) || !(fa >= fb) || !(fb == -1.5f)) ok = 0;\n"
        "  if (fnan < 1.0f || fnan <= 1.0f || fnan > 1.0f || fnan >= 1.0f || fnan == fnan) ok = 0;\n"
        "  if (fnz || !fnan || (fnz && 1) || !(fnz || fnan)) ok = 0;\n"
        "  int wc = 0; while (fnz) { wc++; break; }\n"
        "  int fc = 0; for (; fnz; ) { fc++; break; }\n"
        "  int dc = 0; do { dc++; } while (fnz);\n"
        "  if (wc != 0 || fc != 0 || dc != 1) ok = 0;\n"
        "  if ((_Bool)fnz != 0 || (_Bool)fnan != 1) ok = 0;\n"
        "  /* High-bit uint32/uint64 and negative int32/int64 <-> float/double */\n"
        "  uint32_t u32 = 0x80000001U;\n"
        "  uint64_t u64 = 9223372036854775808ULL;\n"
        "  int32_t i32 = -12345;\n"
        "  int64_t i64 = -1000000000000LL;\n"
        "  if ((uint32_t)(double)u32 != u32 || (uint64_t)(double)u64 != u64) ok = 0;\n"
        "  if ((int32_t)(float)i32 != i32 || (int64_t)(double)i64 != i64) ok = 0;\n"
        "  /* Integer LHS compound assignment and promoted float in va_arg */\n"
        "  int ic = 5; ic += 1.5; /* 6 */\n"
        "  float vf1 = 1.25f, vf2 = 2.75f;\n"
        "  double vs = sum_va(2, vf1, vf2); /* 4.0 */\n"
        "  if (ic != 6 || vs != 4.0) ok = 0;\n"
        "  /* Single evaluation in built-in <math.h> isgreater */\n"
        "  int gt = isgreater(side_fn(3.0), side_fn(2.0));\n"
        "  if (!gt || g_side_cnt != 2) ok = 0;\n"
        "  /* Single-rounded binary32 literal (avoid double rounding through double) */\n"
        "  float sr = 1.0000000596046447753906250000001f;\n"
        "  uint32_t srb = 0U;\n"
        "  memcpy(&srb, &sr, 4U);\n"
        "  if (srb != 0x3f800001U) ok = 0;\n"
        "  return ok ? 88 : 1;\n"
        "}\n",
        &rv, out, sizeof(out)
    ) == 0);
    CHECK(rv == 88);

    /* 5. Reject invalid integer-only operators, pointer/FP mixes, non-finite const casts, and switch on FP */
    const char *bad_srcs[] = {
        "int main(void) { double a = 1.0; return (int)(a % 2.0); }\n",
        "int main(void) { double a = 1.0; return (int)(a << 1); }\n",
        "int main(void) { double a = 1.0; return (int)(a & 1); }\n",
        "int main(void) { float a = 1.0f; return (int)(~a); }\n",
        "int main(void) { double a = 1.0; a %= 2.0; return 0; }\n",
        "int main(void) { double a = 1.0; a <<= 1; return 0; }\n",
        "int main(void) { double a = 1.0; a &= 1; return 0; }\n",
        "int main(void) { double a = 1.0; switch (a) { default: return 0; } }\n",
        "int main(void) { int x = 0; int *p = &x; return (int)(p * 2.0); }\n",
        "int main(void) { int x = 0; int *p = &x; return p == 0.0; }\n",
        "int main(void) { int x = 0; int *p = &x; return (int)(1 ? p : 1.0); }\n",
        "int main(void) { int *p = 1.0; return p != 0; }\n",
        "int g_bad = (int)__builtin_nan(\"\");\n",
        "void *g_badp = (void *)1.0;\n",
        "double g_div0 = 1 / 0;\n",
    };
    for (size_t i = 0U; i < sizeof(bad_srcs) / sizeof(bad_srcs[0]); ++i) {
        char err[128] = {0};
        struct c17_tu *tu = c17_parse(bad_srcs[i], err, sizeof(err));
        CHECK(tu == NULL);
    }
    return 0;
}

static int check_sdk_headers_rec(const char *root, const char *rel, const char *tmp_dir, size_t *count_out)
{
    char dpath[512];
    if (rel[0] != '\0') snprintf(dpath, sizeof(dpath), "%s/%s", root, rel);
    else snprintf(dpath, sizeof(dpath), "%s", root);

    DIR *dp = opendir(dpath);
    CHECK(dp != NULL);
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char subrel[512];
        if (rel[0] != '\0') snprintf(subrel, sizeof(subrel), "%s/%s", rel, de->d_name);
        else snprintf(subrel, sizeof(subrel), "%s", de->d_name);
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", root, subrel);
        struct stat st;
        if (stat(full, &st) != 0) {
            (void)closedir(dp);
            return 1;
        }
        if (S_ISDIR(st.st_mode)) {
            if (check_sdk_headers_rec(root, subrel, tmp_dir, count_out) != 0) {
                (void)closedir(dp);
                return 1;
            }
        } else {
            size_t sl = strlen(subrel);
            if (sl > 2U && strcmp(subrel + sl - 2U, ".h") == 0) {
                char cpath[256], opath[256], src[512];
                snprintf(cpath, sizeof(cpath), "%s/hdr_chk.c", tmp_dir);
                snprintf(opath, sizeof(opath), "%s/hdr_chk.o", tmp_dir);
                snprintf(src, sizeof(src), "#include <%s>\nint main(void) { return 0; }\n", subrel);
                if (!c17_write_file(cpath, (const uint8_t *)src, strlen(src), 0644)) {
                    (void)closedir(dp);
                    return 1;
                }
                char inc_root[512];
                snprintf(inc_root, sizeof(inc_root), "%s/include", MICROS_TEST_ROOT_DIR);
                char *av[] = {"c17", "-c", "-I", MICROS_TEST_INCLUDE_DIR, "-I", inc_root, cpath, "-o", opath, NULL};
                if (c17_cmd_main(9, av) != 0) {
                    fprintf(stderr, "FAIL header <%s> did not compile cleanly\n", subrel);
                    (void)unlink(cpath); (void)unlink(opath);
                    (void)closedir(dp);
                    return 1;
                }
                (void)unlink(cpath);
                (void)unlink(opath);
                ++(*count_out);
            }
        }
    }
    (void)closedir(dp);
    return 0;
}

static int test_c17_full_sdk_and_self_hosting(const char *dir)
{
    int64_t rv = 0;
    char out[256] = {0};

    /* 1. C17 designated initializers, compound literals, _Static_assert, _Noreturn, __attribute__,
     *    [restrict]/[static] array params, anonymous nested struct/union, and __func__. */
    CHECK(compile_and_run(
        "#include <stdio.h>\n"
        "#include <string.h>\n"
        "#if !defined(__STDC_NO_COMPLEX__) || __STDC_NO_COMPLEX__ != 1\n"
        "#error missing __STDC_NO_COMPLEX__\n"
        "#endif\n"
        "#if !defined(__STDC_NO_THREADS__) || __STDC_NO_THREADS__ != 1\n"
        "#error missing __STDC_NO_THREADS__\n"
        "#endif\n"
        "_Static_assert(sizeof(long) == 8, \"rv64 lp64\");\n"
        "struct inner { int a; int b[3]; };\n"
        "struct rec { int tag; union { int iv; long lv; }; struct inner in; };\n"
        "struct rec g_rec = { .in.b[1] = 17, .tag = 3, .lv = 40 };\n"
        "int g_arr[5] = { [2] = 9, [4] = 11 };\n"
        "int *g_clit = (int[]){ 10, 20, 30 };\n"
        "_Noreturn void dummy_die(void);\n"
        "__attribute__((unused)) static int sum_arr(const int a[static 3], int b[restrict]) {\n"
        "  _Static_assert(sizeof(int) == 4, \"int32\");\n"
        "  return a[0] + a[1] + a[2] + b[0];\n"
        "}\n"
        "static int check_func_name(void) { return strcmp(__func__, \"check_func_name\") == 0 ? 1 : 0; }\n"
        "int main(void) {\n"
        "  struct rec loc = (struct rec){ .tag = 5, .in.a = 7, .in.b[2] = 13, .iv = 19 };\n"
        "  int x = (struct inner){ .a = 4, .b = { [1] = 6 } }.b[1];\n"
        "  int arr[3] = { [0] = 1, [2] = 3 };\n"
        "  int s = sum_arr(arr, &(int){ 2 }); /* 1 + 0 + 3 + 2 = 6 */\n"
        "  printf(\"%d %d %d %d\", loc.tag + loc.iv, loc.in.a + loc.in.b[2], g_rec.in.b[1] + g_arr[4], g_clit[1]);\n"
        "  return (x == 6 && s == 6 && check_func_name() && g_rec.lv == 40) ? 91 : 1;\n"
        "}\n",
        &rv, out, sizeof(out)
    ) == 0);
    CHECK(rv == 91 && strcmp(out, "24 20 28 20") == 0);

    /* Failing _Static_assert and Stage I1 review regressions (Findings 1-9). */
    {
        char err[128] = {0};
        struct c17_tu *bad = c17_parse("_Static_assert(0, \"boom\");\n", err, sizeof(err));
        CHECK(bad == NULL && strstr(err, "boom") != NULL);
    }
    memset(out, 0, sizeof(out));
    CHECK(compile_and_run(
        "#include <stdint.h>\n"
        "#include <stdio.h>\n"
        "#include <string.h>\n"
        "#define MY_TAG 7\n"
        "const char *g_over[2] = { \"old\", [0] = \"new\" };\n"
        "const char *g_null[2] = { \"old\", [0] = 0 };\n"
        "union u_rel { const char *p; long x; } g_urel = { .p = \"old\", .x = 42 };\n"
        "char *g_bstr = (char[]){ \"hello\" };\n"
        "struct outer_tag { struct helper_tag { int x; int y; }; struct helper_tag h; };\n"
        "struct anon_u { union { int a; int b; }; int c; };\n"
        "struct anon_u g_au1 = { 1, 2 };\n"
        "struct anon_u g_au2 = { .a = 10, 20 };\n"
        "struct anon_s { struct { int x; int y; }; int z; };\n"
        "struct anon_s g_as = { 1, 2, 3 };\n"
        "struct anon_s g_as_p = { 4, 5 };\n"
        "struct str_wrap { char s[8]; } g_sw = { .s = { \"hi\" } };\n"
        "int main(void) {\n"
        "  int ok = 1;\n"
        "  if (strcmp(g_over[0], \"new\") != 0 || g_null[0] != 0 || g_urel.x != 42) ok = 0;\n"
        "  if (strcmp(g_bstr, \"hello\") != 0 || strcmp(g_sw.s, \"hi\") != 0) ok = 0;\n"
        "  if (sizeof(struct outer_tag) != 8U) ok = 0;\n"
        "  if (g_au1.a != 1 || g_au1.c != 2 || g_au2.a != 10 || g_au2.c != 20) ok = 0;\n"
        "  if (g_as.x != 1 || g_as.y != 2 || g_as.z != 3 || g_as_p.x != 4 || g_as_p.y != 5 || g_as_p.z != 0) ok = 0;\n"
        "  struct anon_u l_au1 = { 3, 4 };\n"
        "  struct anon_u l_au2 = { .b = 30, 40 };\n"
        "  struct anon_s l_as = { 7, 8, 9 };\n"
        "  if (l_au1.a != 3 || l_au1.c != 4 || l_au2.b != 30 || l_au2.c != 40) ok = 0;\n"
        "  if (l_as.x != 7 || l_as.y != 8 || l_as.z != 9) ok = 0;\n"
        "  if (sizeof (int[]){ 1, 2, 3 } != 12U || sizeof (struct anon_u){ .c = 1 } != 8U) ok = 0;\n"
        "  char *l_bstr = (char[]){ \"world\" };\n"
        "  char l_csub[2] = { \"ab\"[0], \"ab\"[1] };\n"
        "  struct str_wrap l_sw = { .s = { \"ok\" } };\n"
        "  if (strcmp(l_bstr, \"world\") != 0 || strcmp(l_sw.s, \"ok\") != 0) ok = 0;\n"
        "  if (l_csub[0] != 'a' || l_csub[1] != 'b') ok = 0;\n"
        "  if (UINT64_C(MY_TAG) != 7UL) ok = 0;\n"
        "  return ok ? 93 : 1;\n"
        "}\n",
        &rv, out, sizeof(out)
    ) == 0);
    CHECK(rv == 93);

    /* Negative diagnostics: OOB array designators, &(x++), incompatible aggregate init, unterminated attr. */
    {
        const char *bad_i1[] = {
            "int a[2] = { [5] = 1 };\n",
            "struct s { int b[3]; int after; } g = { .b[3] = 99 };\n",
            "int main(void) { int a[2] = { [2] = 1 }; return a[0]; }\n",
            "int main(void) { struct s { int b[3]; } l = { .b[3] = 1 }; return l.b[0]; }\n",
            "int main(void) { struct a { int x; } va = { 1 }; struct b { int x; } vb = va; return vb.x; }\n",
            "__attribute__((unused\n",
            "_Alignas(8\n",
        };
        for (size_t i = 0U; i < sizeof(bad_i1) / sizeof(bad_i1[0]); ++i) {
            char err[128] = {0};
            struct c17_tu *tu = c17_parse(bad_i1[i], err, sizeof(err));
            CHECK(tu == NULL);
        }
        /* &(x++) and (x++) = 5 must be rejected at codegen as non-lvalues. */
        const char *bad_lval[] = {
            "int main(void) { int x = 1; int *p = &(x++); return *p; }\n",
            "int main(void) { int x = 1; (x++) = 5; return x; }\n",
        };
        for (size_t i = 0U; i < sizeof(bad_lval) / sizeof(bad_lval[0]); ++i) {
            char err[128] = {0};
            struct c17_tu *tu = c17_parse(bad_lval[i], err, sizeof(err));
            CHECK(tu != NULL);
            struct c17_obj obj = {0};
            bool cg_ok = c17_codegen(tu, &obj, NULL, err, sizeof(err));
            CHECK(!cg_ok);
            c17_obj_free(&obj);
            c17_tu_free(tu);
        }
    }

    /* 2. Compile EVERY SINGLE ONE of the 84 real include/posix headers cleanly! */
    size_t hdr_cnt = 0U;
    CHECK(check_sdk_headers_rec(MICROS_TEST_INCLUDE_DIR, "", dir, &hdr_cnt) == 0);
    CHECK(hdr_cnt == 84U);

    /* 3. Self-compile real production tu_deflate.c (1,120+ lines of RFC 1951 DEFLATE & CRC-32)
     *    against real include/posix headers and EXECUTE the c17-emitted RV64IM code in the emulator! */
    {
        char drv_c[256], def_c[512], bin_p[256], inc_i[512];
        snprintf(drv_c, sizeof(drv_c), "%s/def_drv.c", dir);
        snprintf(def_c, sizeof(def_c), "%s/user/posix_tool_utils/tu_deflate.c", MICROS_TEST_ROOT_DIR);
        snprintf(bin_p, sizeof(bin_p), "%s/def_s2.bin", dir);
        snprintf(inc_i, sizeof(inc_i), "%s/include", MICROS_TEST_ROOT_DIR);
        const char *drv_src =
            "#include \"user/posix_tool_utils/tu_core.h\"\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "void tu_w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }\n"
            "bool tu_buf_reserve(struct tu_buf *b, size_t extra) {\n"
            "  size_t need = b->len + extra;\n"
            "  if (need <= b->cap) return true;\n"
            "  size_t nc = b->cap == 0U ? 256U : b->cap * 2U;\n"
            "  while (nc < need) nc *= 2U;\n"
            "  uint8_t *nd = (uint8_t *)realloc(b->data, nc);\n"
            "  if (nd == NULL) return false;\n"
            "  b->data = nd; b->cap = nc; return true;\n"
            "}\n"
            "bool tu_buf_append(struct tu_buf *b, const void *s, size_t n) {\n"
            "  if (n == 0U) return true;\n"
            "  if (!tu_buf_reserve(b, n)) return false;\n"
            "  memcpy(b->data + b->len, s, n); b->len += n; return true;\n"
            "}\n"
            "bool tu_buf_putc(struct tu_buf *b, uint8_t ch) { return tu_buf_append(b, &ch, 1U); }\n"
            "void tu_buf_free(struct tu_buf *b) { free(b->data); b->data = NULL; b->len = 0U; b->cap = 0U; }\n"
            "int main(void) {\n"
            "  if (tu_crc32((const uint8_t *)\"123456789\", 9U) != UINT32_C(0xcbf43926)) return 1;\n"
            "  const char *msg = \"self-hosted c17 compiled RFC1951 DEFLATE running on RV64IM! self-hosted c17 compiled RFC1951 DEFLATE running on RV64IM!\";\n"
            "  size_t mlen = strlen(msg);\n"
            "  struct tu_buf comp = {0}, dec = {0};\n"
            "  if (!tu_deflate_compress((const uint8_t *)msg, mlen, 6, &comp)) return 2;\n"
            "  if (comp.len >= mlen) return 3;\n"
            "  if (!tu_deflate_decompress(comp.data, comp.len, NULL, &dec, 4096U)) return 4;\n"
            "  int ok = (dec.len == mlen && memcmp(dec.data, msg, mlen) == 0);\n"
            "  tu_buf_free(&comp); tu_buf_free(&dec);\n"
            "  return ok ? 95 : 5;\n"
            "}\n";
        CHECK(c17_write_file(drv_c, (const uint8_t *)drv_src, strlen(drv_src), 0644));
        char *av_def[] = {
            "c17", "--crt0", "none",
            "-I", MICROS_TEST_ROOT_DIR, "-I", MICROS_TEST_INCLUDE_DIR, "-I", inc_i,
            drv_c, def_c, "-o", bin_p, NULL
        };
        CHECK(c17_cmd_main(13, av_def) == 0);
        size_t bsz = 0U;
        uint8_t *braw = c17_read_file(bin_p, &bsz);
        CHECK(braw != NULL);
        CHECK(run_c17b_in_emu(braw, bsz, &rv, NULL, 0U) == 0 && rv == 95);
        free(braw);
        (void)unlink(drv_c);
        (void)unlink(bin_p);
    }

    /* 4. Stage-2 self-compilation: compile and link ALL 5 source files of /bin/c17 itself! */
    {
        char f1[512], f2[512], f3[512], f4[512], f5[512], inc_i[512], s2_bin[256];
        snprintf(f1, sizeof(f1), "%s/user/posix_c17/c17_pp.c", MICROS_TEST_ROOT_DIR);
        snprintf(f2, sizeof(f2), "%s/user/posix_c17/c17_lex_parse.c", MICROS_TEST_ROOT_DIR);
        snprintf(f3, sizeof(f3), "%s/user/posix_c17/c17_codegen.c", MICROS_TEST_ROOT_DIR);
        snprintf(f4, sizeof(f4), "%s/user/posix_c17/c17_link.c", MICROS_TEST_ROOT_DIR);
        snprintf(f5, sizeof(f5), "%s/user/posix_c17/c17_main.c", MICROS_TEST_ROOT_DIR);
        snprintf(inc_i, sizeof(inc_i), "%s/include", MICROS_TEST_ROOT_DIR);
        snprintf(s2_bin, sizeof(s2_bin), "%s/c17_stage2.bin", dir);
        char *av_s2[] = {
            "c17", "--crt0", "none",
            "-I", MICROS_TEST_ROOT_DIR, "-I", MICROS_TEST_INCLUDE_DIR, "-I", inc_i,
            f1, f2, f3, f4, f5, "-o", s2_bin, NULL
        };
        CHECK(c17_cmd_main(16, av_s2) == 0);
        size_t s2_sz = 0U;
        uint8_t *s2_raw = c17_read_file(s2_bin, &s2_sz);
        CHECK(s2_raw != NULL && s2_sz > 100000U && memcmp(s2_raw, C17_BIN_MAGIC, 16U) == 0);
        free(s2_raw);
        (void)unlink(s2_bin);
    }
    return 0;
}

static bool test_pie_resolve_sym(
    void *ctx,
    const char *name,
    bool is_copy_reloc,
    uintptr_t *addr_out,
    uint64_t *size_out
)
{
    (void)ctx;
    (void)is_copy_reloc;
    *size_out = 0U;
    if (strcmp(name, "mid_fn") == 0) {
        *addr_out = (uintptr_t)0x55551000U;
        return true;
    }
    if (strcmp(name, "printf") == 0) {
        *addr_out = (uintptr_t)0x55552000U;
        return true;
    }
    return false;
}

static int test_c17_pie_dt_needed_and_relro(const char *dir)
{
    char c_base[256], c_mid[256], c_app[256];
    char so_base[256], so_mid[256], pie_app[256], bad_app[256];
    char wl_rpath[300];
    char err[128] = {0};

    snprintf(c_base, sizeof(c_base), "%s/base.c", dir);
    snprintf(c_mid, sizeof(c_mid), "%s/mid.c", dir);
    snprintf(c_app, sizeof(c_app), "%s/pieapp.c", dir);
    snprintf(so_base, sizeof(so_base), "%s/libbase.so", dir);
    snprintf(so_mid, sizeof(so_mid), "%s/libmid.so", dir);
    snprintf(pie_app, sizeof(pie_app), "%s/pieapp", dir);
    snprintf(bad_app, sizeof(bad_app), "%s/badapp", dir);

    const char *base_src = "int g_b = 5; int base_fn(int x) { return x * 2 + g_b; }\n";
    const char *mid_src = "extern int base_fn(int); int mid_fn(int x) { return base_fn(x) + 10; }\n";
    const char *app_src =
        "extern int mid_fn(int);\n"
        "int g_rw = 3;\n"
        "int main(void) { g_rw += 1; return mid_fn(g_rw); }\n";

    CHECK(c17_write_file(c_base, (const uint8_t *)base_src, strlen(base_src), 0644));
    CHECK(c17_write_file(c_mid, (const uint8_t *)mid_src, strlen(mid_src), 0644));
    CHECK(c17_write_file(c_app, (const uint8_t *)app_src, strlen(app_src), 0644));

    /* 1. Build libbase.so with DT_SONAME */
    char *av_b[] = {
        "c17", "-shared", "-fPIC", "-Wl,-soname,libbase.so", c_base, "-o", so_base, NULL
    };
    CHECK(c17_cmd_main(7, av_b) == 0);

    /* 2. Build libmid.so linked against -lbase with DT_SONAME + DT_RUNPATH=$ORIGIN */
    char *av_m[] = {
        "c17", "-shared", "-fPIC", c_mid, "-L", (char *)dir, "-lbase",
        "-Wl,-soname,libmid.so,-rpath,$ORIGIN", "-o", so_mid, NULL
    };
    CHECK(c17_cmd_main(10, av_m) == 0);

    /* 3. Build PIE executable linked against -lmid with -Wl,-rpath,<dir> */
    snprintf(wl_rpath, sizeof(wl_rpath), "-Wl,-rpath,%s,-z,relro,-z,now", dir);
    char *av_p[] = {
        "c17", "-pie", c_app, "-L", (char *)dir, "-lmid", wl_rpath, "-o", pie_app, NULL
    };
    CHECK(c17_cmd_main(9, av_p) == 0);

    /* 4. -static skips .so and fails cleanly; -no-pie with direct .so fails cleanly;
     * explicit -pie overrides earlier -static AND MICROS_CRT0 env var! */
    char *av_st[] = {"c17", "-static", c_app, "-L", (char *)dir, "-lmid", "-o", bad_app, NULL};
    CHECK(c17_cmd_main(8, av_st) != 0);
    char *av_np[] = {"c17", "-no-pie", c_app, so_mid, "-o", bad_app, NULL};
    CHECK(c17_cmd_main(6, av_np) != 0);
    {
        char *av_sp[] = {
            "c17", "-static", "-pie", c_app, "-L", (char *)dir, "-lmid", wl_rpath, "-o", bad_app, NULL
        };
        CHECK(c17_cmd_main(10, av_sp) == 0);
        const char *prev_crt0 = getenv("MICROS_CRT0");
        char saved_crt0[256];
        bool had_crt0 = false;
        if (prev_crt0 != NULL) {
            snprintf(saved_crt0, sizeof(saved_crt0), "%s", prev_crt0);
            had_crt0 = true;
        }
        CHECK(setenv("MICROS_CRT0", "/nonexistent/crt0.elf", 1) == 0);
        CHECK(c17_cmd_main(9, av_p) == 0);
        if (had_crt0) {
            (void)setenv("MICROS_CRT0", saved_crt0, 1);
        } else {
            (void)unsetenv("MICROS_CRT0");
        }
    }

    /* 5. Validate pie_app through the real micros dynamic loader core! */
    size_t psz = 0U;
    uint8_t *praw = c17_read_file(pie_app, &psz);
    CHECK(praw != NULL && psz > 4096U && psz < 65536U);

    struct micros_dl_image_plan plan = {0};
    struct micros_dl_dynamic_info dyn = {0};
    struct micros_dl_protect_run runs[MICROS_DL_MAX_PROTECT_RUNS];
    size_t run_cnt = 0U;

    CHECK(micros_dl_parse_elf(praw, psz, &plan, err, sizeof(err)));
    CHECK(plan.has_interp && strcmp(plan.interp_path, "/lib/ld.so") == 0);
    CHECK(plan.has_relro && plan.relro_size == 4096U);
    CHECK(micros_dl_validate_pie_entry(&plan, err, sizeof(err)));

    uint8_t *mapped = (uint8_t *)calloc(1U, (size_t)plan.map_size);
    CHECK(mapped != NULL);
    CHECK(micros_dl_load_segments(praw, psz, &plan, mapped, (size_t)plan.map_size, err, sizeof(err)));
    CHECK(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    CHECK(dyn.is_pie && dyn.bind_now);
    CHECK(dyn.needed_count == 1U);
    const char *need0 = micros_dl_dyn_string(mapped, &plan, &dyn, dyn.needed_offs[0]);
    CHECK(need0 != NULL && strcmp(need0, "libmid.so") == 0);
    CHECK(dyn.has_runpath);
    const char *rp = micros_dl_dyn_string(mapped, &plan, &dyn, dyn.runpath_off);
    CHECK(rp != NULL && strcmp(rp, dir) == 0);

    /* Relocate at a randomized ASLR load_bias and verify Full RELRO protection plan! */
    CHECK(micros_dl_apply_relocations(
        mapped, &plan, &dyn, (uintptr_t)0x5b400000U, test_pie_resolve_sym, NULL, err, sizeof(err)
    ));
    CHECK(micros_dl_build_protect_plan(&plan, runs, MICROS_DL_MAX_PROTECT_RUNS, &run_cnt, err, sizeof(err)));
    bool saw_rx = false, saw_relro_ro = false, saw_rw = false;
    uint64_t relro_off = plan.relro_vaddr - plan.min_vaddr;
    for (size_t i = 0; i < run_cnt; ++i) {
        if (runs[i].prot == (MICROS_DL_PROT_READ | MICROS_DL_PROT_EXEC)) saw_rx = true;
        if (relro_off >= runs[i].offset
            && relro_off + plan.relro_size <= runs[i].offset + runs[i].length
            && runs[i].prot == MICROS_DL_PROT_READ) {
            saw_relro_ro = true;
        }
        if (runs[i].prot == (MICROS_DL_PROT_READ | MICROS_DL_PROT_WRITE)) saw_rw = true;
    }
    CHECK(saw_rx && saw_relro_ro && saw_rw);

    /* Also validate libmid.so's DT_NEEDED=libbase.so, DT_SONAME=libmid.so, DT_RUNPATH=$ORIGIN */
    size_t msz = 0U;
    uint8_t *mraw = c17_read_file(so_mid, &msz);
    CHECK(mraw != NULL);
    struct micros_dl_image_plan mplan = {0};
    struct micros_dl_dynamic_info mdyn = {0};
    CHECK(micros_dl_parse_elf(mraw, msz, &mplan, err, sizeof(err)));
    CHECK(!mplan.has_interp && mplan.entry_vaddr == 0U && mplan.has_relro);
    uint8_t *mmapped = (uint8_t *)calloc(1U, (size_t)mplan.map_size);
    CHECK(mmapped != NULL);
    CHECK(micros_dl_load_segments(mraw, msz, &mplan, mmapped, (size_t)mplan.map_size, err, sizeof(err)));
    CHECK(micros_dl_parse_dynamic(mmapped, &mplan, &mdyn, err, sizeof(err)));
    CHECK(!mdyn.is_pie && mdyn.has_soname && mdyn.needed_count == 1U && mdyn.has_runpath);
    CHECK(strcmp(micros_dl_dyn_string(mmapped, &mplan, &mdyn, mdyn.soname_off), "libmid.so") == 0);
    CHECK(strcmp(micros_dl_dyn_string(mmapped, &mplan, &mdyn, mdyn.needed_offs[0]), "libbase.so") == 0);
    CHECK(strcmp(micros_dl_dyn_string(mmapped, &mplan, &mdyn, mdyn.runpath_off), "$ORIGIN") == 0);

    free(mmapped);
    free(mraw);
    free(mapped);
    free(praw);
    (void)unlink(c_base); (void)unlink(c_mid); (void)unlink(c_app);
    (void)unlink(so_base); (void)unlink(so_mid); (void)unlink(pie_app);
    (void)unlink(bad_app);
    return 0;
}

static int test_c17_struct_by_value_abi(void)
{
    int64_t rv = 0;

    /* 1. All RV64 LP64 size classes: 1B, 3B, 8B, 12B, 16B, 24B (sret), 40B, union,
     *    callee mutation isolation, eval-time copy semantics, chained member access,
     *    ternary struct selection, compound literal args, indirect calls, and recursion. */
    CHECK(compile_and_run(
        "struct s1 { unsigned char c; };\n"
        "struct s3 { unsigned char a, b, c; };\n"
        "struct s8 { int q, r; };\n"
        "struct s12 { int a, b, c; };\n"
        "struct s16 { long q, r; };\n"
        "struct s24 { long a, b, c; };\n"
        "struct outer { struct s16 inner; struct s24 tail; };\n"
        "union u24 { long arr[3]; struct s12 p; };\n"
        "struct s1 f1(struct s1 x) { x.c = (unsigned char)(x.c + 5); return x; }\n"
        "struct s3 f3(struct s3 x) { x.a += 1; x.b += 2; x.c += 3; return x; }\n"
        "struct s8 my_div(int n, int d) { struct s8 res; res.q = n / d; res.r = n % d; return res; }\n"
        "struct s12 f12(struct s12 x) { x.a += 10; x.b += 20; x.c += 30; return x; }\n"
        "struct s16 f16(struct s16 x) { x.q *= 2; x.r += 7; return x; }\n"
        "struct s24 f24(struct s24 x) { x.a += 1; x.b += 2; x.c += 3; return x; }\n"
        "struct outer make_outer(long v) {\n"
        "  struct outer o = { .inner = { v, v * 2 }, .tail = { v + 1, v + 2, v + 3 } };\n"
        "  return o;\n"
        "}\n"
        "union u24 f_union(union u24 u) { u.arr[2] += 11; return u; }\n"
        "long take_two_big(struct s24 a, struct s24 b) {\n"
        "  a.a = 9999; b.a = 8888;\n"
        "  return a.b + b.b + a.c + b.c;\n"
        "}\n"
        "long snap_eval(struct s24 a, struct s24 b) { return a.a * 100 + b.a; }\n"
        "struct s16 fib_pair(int n) {\n"
        "  if (n <= 1) return (struct s16){ n, 1 };\n"
        "  struct s16 p = fib_pair(n - 1);\n"
        "  return (struct s16){ p.r, p.q + p.r };\n"
        "}\n"
        "int main(void) {\n"
        "  struct s1 a1 = { 10 }; struct s1 b1 = f1(a1);\n"
        "  if (a1.c != 10 || b1.c != 15) return 1;\n"
        "  struct s3 a3 = { 4, 5, 6 }; struct s3 b3 = f3(a3);\n"
        "  if (a3.a != 4 || b3.a != 5 || b3.b != 7 || b3.c != 9) return 2;\n"
        "  if (my_div(17, 5).q != 3 || my_div(17, 5).r != 2) return 3;\n"
        "  struct s12 a12 = { 1, 2, 3 }; struct s12 b12 = f12(a12);\n"
        "  if (a12.c != 3 || b12.a != 11 || b12.b != 22 || b12.c != 33) return 4;\n"
        "  struct s16 a16 = { 10, 20 }; struct s16 b16 = f16(a16);\n"
        "  if (a16.q != 10 || b16.q != 20 || b16.r != 27) return 5;\n"
        "  struct s24 a24 = { 10, 20, 30 }; struct s24 b24 = f24(a24);\n"
        "  if (a24.a != 10 || b24.a != 11 || b24.b != 22 || b24.c != 33) return 6;\n"
        "  if (make_outer(5).inner.r != 10 || make_outer(5).tail.c != 8) return 7;\n"
        "  union u24 u0; u0.arr[0] = 1; u0.arr[1] = 2; u0.arr[2] = 3;\n"
        "  union u24 u1 = f_union(u0);\n"
        "  if (u0.arr[2] != 3 || u1.arr[2] != 14) return 8;\n"
        "  if (take_two_big(a24, b24) != 20 + 22 + 30 + 33) return 9;\n"
        "  if (a24.a != 10 || b24.a != 11) return 10;\n"
        "  struct s24 mut = { 7, 0, 0 };\n"
        "  if (snap_eval(mut, (mut.a = 42, mut)) != 742) return 11;\n"
        "  struct s24 (*fp)(struct s24) = f24;\n"
        "  if (fp((struct s24){ 100, 200, 300 }).c != 303) return 12;\n"
        "  int cond = 1;\n"
        "  if ((cond ? f24(a24) : b24).b != 22) return 13;\n"
        "  cond = 0;\n"
        "  if ((cond ? a24 : f24(b24)).c != 36) return 14;\n"
        "  if (fib_pair(7).q != 13) return 15;\n"
        "  struct s24 dst24 = { 0, 0, 0 };\n"
        "  if ((dst24 = b24).b != 22 || dst24.c != 33) return 16;\n"
        "  return 100;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 100);

    /* 2. RV64 LP64 split-argument rule (16B struct split across a7 and 0(sp)),
     *    >8 stack-passed structs (3B/16B/24B), and variadic va_arg with sret. */
    CHECK(compile_and_run(
        "#include <stdarg.h>\n"
        "struct s3 { unsigned char x, y, z; };\n"
        "struct s8 { int q, r; };\n"
        "struct s16 { long hi, lo; };\n"
        "struct s24 { long a, b, c; };\n"
        "long split_fn(long p0, long p1, long p2, long p3, long p4, long p5, long p6,\n"
        "              struct s16 sp, struct s3 s3v, struct s24 big, long tail) {\n"
        "  return p0 + p6 + sp.hi * 10 + sp.lo + s3v.x + s3v.y + s3v.z + big.a + big.b + big.c + tail;\n"
        "}\n"
        "struct s24 var_sret(int tag, ...) {\n"
        "  va_list ap;\n"
        "  va_start(ap, tag);\n"
        "  struct s8 v8 = va_arg(ap, struct s8);\n"
        "  struct s16 v16 = va_arg(ap, struct s16);\n"
        "  struct s24 v24 = va_arg(ap, struct s24);\n"
        "  va_end(ap);\n"
        "  return (struct s24){ tag + v8.q + v8.r, v16.hi + v16.lo, v24.a + v24.b + v24.c };\n"
        "}\n"
        "long var_split(long a, long b, long c, long d, long e, long f, long g, ...) {\n"
        "  va_list ap;\n"
        "  va_start(ap, g);\n"
        "  struct s16 sp = va_arg(ap, struct s16);\n"
        "  struct s24 bg = va_arg(ap, struct s24);\n"
        "  va_end(ap);\n"
        "  return a + g + sp.hi + sp.lo + bg.a + bg.b + bg.c;\n"
        "}\n"
        "int main(void) {\n"
        "  struct s16 sp = { 12, 34 };\n"
        "  struct s3 s3v = { 1, 2, 3 };\n"
        "  struct s24 big = { 100, 200, 300 };\n"
        "  if (split_fn(1, 2, 3, 4, 5, 6, 7, sp, s3v, big, 9) != 777) return 1;\n"
        "  struct s8 v8 = { 11, 22 };\n"
        "  struct s24 vr = var_sret(7, v8, sp, big);\n"
        "  if (vr.a != 40 || vr.b != 46 || vr.c != 600) return 2;\n"
        "  if (var_split(1, 2, 3, 4, 5, 6, 7, sp, big) != 654) return 3;\n"
        "  return 200;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 200);

    /* 2b. _Alignas(16) layout + exact RV64 LP64 fixed vs variadic register/stack alignment. */
    CHECK(compile_and_run(
        "#include <stdarg.h>\n"
        "struct s16a { _Alignas(16) long x; long y; };\n"
        "struct s16_pad { _Alignas(16) int a; };\n"
        "struct s16_zero { _Alignas(0) _Alignas(double) char c; };\n"
        "_Static_assert(_Alignof(struct s16a) == 16 && sizeof(struct s16a) == 16, \"s16a\");\n"
        "_Static_assert(_Alignof(struct s16_pad) == 16 && sizeof(struct s16_pad) == 16, \"s16_pad\");\n"
        "_Static_assert(_Alignof(struct s16_zero) == 8 && sizeof(struct s16_zero) == 8, \"s16_zero\");\n"
        "int g_pad = 1;\n"
        "_Alignas(16) int g_a16 = 7;\n"
        "_Alignas(16) int g_bss16;\n"
        "struct s16a g_s16_bss;\n"
        "long fixed_odd(long a, struct s16a v, long b) { return a + v.x * 10 + v.y + b; }\n"
        "long raw4(long r0, long r1, long r2, long r3) { return r0 + r1 * 10 + r2 + r3; }\n"
        "long fixed_split16(long p0, long p1, long p2, long p3, long p4, long p5, long p6,\n"
        "                   struct s16a v, long b) { return p0 + p6 + v.x * 10 + v.y + b; }\n"
        "long fixed_stack9(long p0, long p1, long p2, long p3, long p4, long p5, long p6,\n"
        "                  long p7, long p8, struct s16a v) { return p8 + v.x * 10 + v.y; }\n"
        "long fixed_before_va(long a, struct s16a v, ...) {\n"
        "  va_list ap; va_start(ap, v); long tail = va_arg(ap, long); va_end(ap);\n"
        "  return a + v.x * 10 + v.y + tail;\n"
        "}\n"
        "long va_odd16(long a, ...) {\n"
        "  va_list ap; va_start(ap, a); struct s16a v = va_arg(ap, struct s16a); va_end(ap);\n"
        "  return a + v.x * 10 + v.y;\n"
        "}\n"
        "long va_a7_16(long p0, long p1, long p2, long p3, long p4, long p5, long p6, ...) {\n"
        "  va_list ap; va_start(ap, p6); struct s16a v = va_arg(ap, struct s16a); va_end(ap);\n"
        "  return p0 + p6 + v.x * 10 + v.y;\n"
        "}\n"
        "int main(void) {\n"
        "  _Alignas(16) int l_a16 = 9;\n"
        "  if ((((unsigned long)&g_a16) & 15UL) != 0UL || (((unsigned long)&l_a16) & 15UL) != 0UL) return 1;\n"
        "  if ((((unsigned long)&g_bss16) & 15UL) != 0UL || (((unsigned long)&g_s16_bss) & 15UL) != 0UL) return 21;\n"
        "  struct s16a av = { 5, 8 };\n"
        "  if (fixed_odd(3, av, 4) != 65) return 2;\n"
        "  long (*raw_fo)(long, long, long, long) = (long (*)(long, long, long, long))fixed_odd;\n"
        "  if (raw_fo(3, 5, 8, 4) != 65) return 3;\n"
        "  long (*agg_raw)(long, struct s16a, long) = (long (*)(long, struct s16a, long))raw4;\n"
        "  if (agg_raw(3, av, 4) != 65) return 4;\n"
        "  if (fixed_split16(1, 2, 3, 4, 5, 6, 7, av, 4) != 70) return 5;\n"
        "  long (*raw_fs)(long,long,long,long,long,long,long,long,long,long) =\n"
        "      (long (*)(long,long,long,long,long,long,long,long,long,long))fixed_split16;\n"
        "  if (raw_fs(1, 2, 3, 4, 5, 6, 7, 5, 8, 4) != 70) return 6;\n"
        "  if (fixed_stack9(0,0,0,0,0,0,0,0, 9, av) != 67) return 7;\n"
        "  long (*raw_s9)(long,long,long,long,long,long,long,long,long,long,long,long) =\n"
        "      (long (*)(long,long,long,long,long,long,long,long,long,long,long,long))fixed_stack9;\n"
        "  if (raw_s9(0,0,0,0,0,0,0,0, 9, 999, 5, 8) != 67) return 8;\n"
        "  if (fixed_before_va(3, av, 4L) != 65) return 9;\n"
        "  if (va_odd16(3, av) != 61) return 10;\n"
        "  long (*raw_vo)(long,long,long,long) = (long (*)(long,long,long,long))va_odd16;\n"
        "  if (raw_vo(3, 999, 5, 8) != 61) return 11;\n"
        "  if (va_a7_16(1, 2, 3, 4, 5, 6, 7, av) != 66) return 12;\n"
        "  long (*raw_va7)(long,long,long,long,long,long,long,long,long,long) =\n"
        "      (long (*)(long,long,long,long,long,long,long,long,long,long))va_a7_16;\n"
        "  if (raw_va7(1, 2, 3, 4, 5, 6, 7, 999, 5, 8) != 66) return 13;\n"
        "  return 201;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 201);

    /* 3. Negative diagnostics: cannot take address of returned/assigned struct or pass incompatible struct. */
    {
        char err[256] = {0};
        struct c17_tu *tu;

        tu = c17_parse("struct S { int x; }; struct S f(void) { return (struct S){1}; } int main(void) { struct S *p = &f(); return p->x; }\n", err, sizeof(err));
        CHECK(tu == NULL);

        err[0] = '\0';
        tu = c17_parse("struct S { int x; }; int main(void) { struct S a = {1}, b = {2}; struct S *p = &(a = b); return p->x; }\n", err, sizeof(err));
        CHECK(tu == NULL);

        err[0] = '\0';
        tu = c17_parse("struct A { int x; }; struct B { int x; }; int g(struct A a) { return a.x; } int main(void) { struct B b = {1}; return g(b); }\n", err, sizeof(err));
        CHECK(tu == NULL);

        err[0] = '\0';
        tu = c17_parse("struct A { int x; }; struct B { int x; }; struct A h(void) { struct B b = {1}; return b; }\n", err, sizeof(err));
        CHECK(tu == NULL);
    }
    return 0;
}

static int test_c17_bitfields_and_nested_designators(void)
{
    int64_t rv = 0;

    /* 1. C17 bitfields: RV64 LP64 layout matching Clang 18 (sizeof, alignof, :0, unnamed),
     *    signed/unsigned/_Bool/64-bit bitfields, union bitfields, assignment value conversion,
     *    compound assign & ++/-- evaluating base pointer once, and global/local initializers. */
    CHECK(compile_and_run(
        "#include <stdbool.h>\n"
        "struct bf1 { unsigned int a : 3; unsigned int b : 5; int c : 4; unsigned int : 0; unsigned int d : 7; };\n"
        "struct bf2 { unsigned char a : 3; unsigned char b : 6; };\n"
        "struct bf3 { unsigned long a : 40; unsigned long b : 24; unsigned long c : 1; };\n"
        "struct bf4 { unsigned int a : 1; unsigned int : 0; char x; };\n"
        "struct u1 { char a; unsigned int : 3; };\n"
        "struct u2 { char a; unsigned int : 0; };\n"
        "struct u3 { char a; unsigned int b : 3; };\n"
        "struct flags { unsigned int : 2; bool ok : 1; int delta : 5; unsigned int tag : 6; };\n"
        "union ubf { unsigned int raw; struct { unsigned int lo : 8; unsigned int mid : 12; int hi : 12; } f; };\n"
        "union un_bf1 { char a; unsigned int : 3; };\n"
        "union un_bf2 { char a; unsigned int : 17; };\n"
        "union ptr_bf { const char *p; unsigned int b : 5; };\n"
        "struct bf_promo { unsigned int u3 : 3; unsigned long ul3 : 3; unsigned int u32 : 32; long sl3 : 3; };\n"
        "struct anon_pad { struct { unsigned int : 3; }; int z; };\n"
        "_Static_assert(sizeof(struct bf1) == 8 && _Alignof(struct bf1) == 4, \"bf1\");\n"
        "_Static_assert(sizeof(struct bf2) == 2 && _Alignof(struct bf2) == 1, \"bf2\");\n"
        "_Static_assert(sizeof(struct bf3) == 16 && _Alignof(struct bf3) == 8, \"bf3\");\n"
        "_Static_assert(sizeof(struct bf4) == 8 && _Alignof(struct bf4) == 4, \"bf4\");\n"
        "_Static_assert(sizeof(struct u1) == 2 && _Alignof(struct u1) == 1, \"u1\");\n"
        "_Static_assert(sizeof(struct u2) == 4 && _Alignof(struct u2) == 1, \"u2\");\n"
        "_Static_assert(sizeof(struct u3) == 4 && _Alignof(struct u3) == 4, \"u3\");\n"
        "_Static_assert(sizeof(union un_bf1) == 1 && _Alignof(union un_bf1) == 1, \"un_bf1\");\n"
        "_Static_assert(sizeof(union un_bf2) == 3 && _Alignof(union un_bf2) == 1, \"un_bf2\");\n"
        "struct bf1 g_bf = { 5, 19, -3, 99 };\n"
        "struct flags g_fl = { 1, -7, 42 }; /* positional skips unnamed :2! */\n"
        "struct bf1 g_bfd = { .c = -5, 77, .a = 6 }; /* .c=-5 -> .d=77 via cursor, .a=6 */\n"
        "union ptr_bf g_pbf = { .p = \"hi\", .b = 3 }; /* bitfield override must clear ptr reloc */\n"
        "struct anon_pad g_ap = { 42 }; /* skip anon struct containing only unnamed bitfield */\n"
        "int g_calls = 0;\n"
        "struct flags *get_fl(struct flags *p) { ++g_calls; return p; }\n"
        "int main(void) {\n"
        "  if (g_bf.a != 5 || g_bf.b != 19 || g_bf.c != -3 || g_bf.d != 99) return 1;\n"
        "  if (g_fl.ok != 1 || g_fl.delta != -7 || g_fl.tag != 42) return 2;\n"
        "  if (g_bfd.a != 6 || g_bfd.b != 0 || g_bfd.c != -5 || g_bfd.d != 77) return 3;\n"
        "  if (g_pbf.b != 3) return 12;\n"
        "  if (g_ap.z != 42) return 13;\n"
        "  struct anon_pad l_ap = { 99 };\n"
        "  if (l_ap.z != 99) return 14;\n"
        "  struct bf_promo bp = { 1U, 1UL, 1U, -1L };\n"
        "  long q1 = bp.u3 - 2;\n"
        "  long q2 = bp.ul3 - 2;\n"
        "  if (!((bp.u3 - 2) < 0) || q1 != -1L || (bp.u3 < -1)) return 15;\n"
        "  if (!((bp.ul3 - 2) < 0) || q2 != -1L || sizeof(+bp.ul3) != 4) return 16;\n"
        "  if (((bp.u32 - 2U) < 0) || sizeof(+bp.sl3) != 4 || (bp.sl3 - 1) != -2) return 17;\n"
        "  struct flags lf = { 2, -1, 10 };\n"
        "  if (lf.ok != 1 || lf.delta != -1 || lf.tag != 10) return 4;\n"
        "  int av = (lf.delta = 18); /* 18 & 31 = 18 -> signed 5-bit = -14 */\n"
        "  if (av != -14 || lf.delta != -14) return 5;\n"
        "  lf.delta = -2;\n"
        "  int old = get_fl(&lf)->delta++;\n"
        "  if (old != -2 || lf.delta != -1 || g_calls != 1) return 6;\n"
        "  int nw = ++get_fl(&lf)->delta;\n"
        "  if (nw != 0 || lf.delta != 0 || g_calls != 2) return 7;\n"
        "  get_fl(&lf)->tag += 5;\n"
        "  if (lf.tag != 15 || g_calls != 3) return 8;\n"
        "  lf.tag |= 0x20;\n"
        "  if (lf.tag != 47) return 9;\n"
        "  struct bf3 b3 = { 0x123456789aUL, 0xabcdefUL, 1UL };\n"
        "  if (b3.a != 0x123456789aUL || b3.b != 0xabcdefUL || b3.c != 1UL) return 10;\n"
        "  union ubf u; u.raw = 0;\n"
        "  u.f.lo = 0x5a; u.f.mid = 0x123; u.f.hi = -1;\n"
        "  if (u.raw != 0xfff1235aU || u.f.hi != -1) return 11;\n"
        "  return 111;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 111);

    /* 2. C17 6.7.9p17-20 undesignated initializers after nested designators (both global & local,
     *    nested structs/arrays/unions/anonymous structs, incomplete outer arrays, and struct exprs). */
    CHECK(compile_and_run(
        "struct P { int x, y; };\n"
        "struct B { struct P p[2]; int z; };\n"
        "struct U { union { struct { int a, b; }; int raw; }; int tail; };\n"
        "struct B g_b = { .p[0].y = 10, 20, 30, 40 };\n"
        "int g_mat[2][3] = { [0][1] = 5, 6, 7, 8 };\n"
        "int g_inc[][2] = { [0][1] = 1, 2, 3 };\n"
        "struct U g_u = { .a = 11, 22, 33 };\n"
        "struct S1 { int x; } g_s1[2] = { [0].x = 7, 8 };\n"
        "struct StrSub { char buf[4]; };\n"
        "struct StrPtr { const char *p; } g_sp = { \"abc\" + 1 };\n"
        "_Static_assert(sizeof(g_inc) == 16, \"g_inc size\");\n"
        "int main(void) {\n"
        "  if (g_b.p[0].x != 0 || g_b.p[0].y != 10 || g_b.p[1].x != 20 || g_b.p[1].y != 30 || g_b.z != 40) return 1;\n"
        "  if (g_mat[0][0] != 0 || g_mat[0][1] != 5 || g_mat[0][2] != 6 || g_mat[1][0] != 7 || g_mat[1][1] != 8 || g_mat[1][2] != 0) return 2;\n"
        "  if (g_inc[0][0] != 0 || g_inc[0][1] != 1 || g_inc[1][0] != 2 || g_inc[1][1] != 3) return 3;\n"
        "  if (g_u.a != 11 || g_u.b != 22 || g_u.tail != 33) return 4;\n"
        "  if (g_s1[0].x != 7 || g_s1[1].x != 8) return 5;\n"
        "  if (g_sp.p[0] != 'b' || g_sp.p[1] != 'c') return 10;\n"
        "  struct StrSub l_ss = { \"xyz\"[1] };\n"
        "  if (l_ss.buf[0] != 'y' || l_ss.buf[1] != 0) return 11;\n"
        "  struct B lb = { .p[0].y = 10, 20, 30, 40 };\n"
        "  if (lb.p[0].x != 0 || lb.p[0].y != 10 || lb.p[1].x != 20 || lb.p[1].y != 30 || lb.z != 40) return 6;\n"
        "  struct P q = { 55, 66 };\n"
        "  struct B lb2 = { .p[0].y = 9, q, 77 };\n"
        "  if (lb2.p[0].y != 9 || lb2.p[1].x != 55 || lb2.p[1].y != 66 || lb2.z != 77) return 7;\n"
        "  int lmat[][3] = { [0][2] = 3, 4, 5, 6 };\n"
        "  if (sizeof(lmat) != 24 || lmat[0][2] != 3 || lmat[1][0] != 4 || lmat[1][1] != 5 || lmat[1][2] != 6) return 8;\n"
        "  struct U lu = { .a = 1, 2, 3 };\n"
        "  if (lu.a != 1 || lu.b != 2 || lu.tail != 3) return 9;\n"
        "  return 122;\n"
        "}\n",
        &rv, NULL, 0U
    ) == 0);
    CHECK(rv == 122);

    /* 3. Negative bitfield diagnostics: &s.bf, sizeof(s.bf), named :0, oversized width, float bitfield. */
    {
        const char *bad_bf[] = {
            "struct S { unsigned int a : 3; }; int main(void) { struct S s; unsigned int *p = &s.a; return (int)(long)p; }\n",
            "struct S { unsigned int a : 3; }; int main(void) { struct S s; return (int)sizeof(s.a); }\n",
            "struct S { unsigned int a : 0; };\n",
            "struct S { unsigned int a : 33; };\n",
            "struct S { double a : 4; };\n",
            "struct S { _Alignas(16) unsigned int a : 3; };\n",
            "struct S { _Alignas(1) int a; };\n",
            "struct S { _Alignas(3) int a; };\n",
        };
        for (size_t i = 0U; i < sizeof(bad_bf) / sizeof(bad_bf[0]); ++i) {
            char err[128] = {0};
            struct c17_tu *tu = c17_parse(bad_bf[i], err, sizeof(err));
            CHECK(tu == NULL);
        }
    }
    return 0;
}

static int test_c17_peephole_optimizer(const char *dir)
{
    const char *workload =
        "struct pair { int a, b; };\n"
        "struct bf { unsigned int x : 5; int y : 6; };\n"
        "unsigned int mix32(unsigned int a, unsigned int b) {\n"
        "  unsigned int acc = 0U;\n"
        "  for (unsigned int i = 0U; i < 64U; ++i) {\n"
        "    unsigned int t = ((a + 7U) * 8U) ^ ((b - 3U) >> 2U);\n"
        "    acc += (t & 0x3ffU) | ((i << 3U) & 0xffU);\n"
        "    a = a + b + 1U;\n"
        "    b = (b ^ a) - 5U;\n"
        "  }\n"
        "  return acc;\n"
        "}\n"
        "long signed_ops(int x, long y) {\n"
        "  int a = (x + 12) - 5;\n"
        "  int b = (a * 4) >> 1;\n"
        "  long c = ((y + 100L) * 16L) - (long)b;\n"
        "  struct bf f = { 9U, -11 };\n"
        "  f.x += 4U; f.y -= 2;\n"
        "  struct pair p = { a + (int)f.x, b + f.y };\n"
        "  return c + p.a + p.b;\n"
        "}\n"
        "int main(void) {\n"
        "  unsigned int m = mix32(12345U, 67890U);\n"
        "  long s = signed_ops(-25, 1000L);\n"
        "  return (int)((m ^ (unsigned int)s) & 0x7fffffffU);\n"
        "}\n";
    char err[256] = {0};
    struct c17_tu *tu = c17_parse(workload, err, sizeof(err));
    CHECK(tu != NULL);

    struct c17_obj o0 = {0}, o1 = {0};
    struct c17_buf p0 = {0}, p1 = {0};
    CHECK(c17_codegen_opt(tu, &o0, NULL, 0, err, sizeof(err)));
    CHECK(c17_codegen_opt(tu, &o1, NULL, 1, err, sizeof(err)));
    c17_tu_free(tu);

    /* -O1 must materially shrink .text (>= 30% reduction on register/immediate-heavy code). */
    CHECK(o1.text.len > 0U && o0.text.len > 0U);
    CHECK(o1.text.len * 10U <= o0.text.len * 7U);

    CHECK(c17_link_payload(&o0, 1U, &p0, err, sizeof(err)));
    CHECK(c17_link_payload(&o1, 1U, &p1, err, sizeof(err)));
    c17_obj_free(&o0);
    c17_obj_free(&o1);

    int64_t rv0 = 0, rv1 = 0;
    CHECK(run_c17b_in_emu(p0.data, p0.len, &rv0, NULL, 0U) == 0);
    CHECK(run_c17b_in_emu(p1.data, p1.len, &rv1, NULL, 0U) == 0);
    CHECK(rv0 == rv1 && rv0 != 0);
    c17_buf_free(&p0);
    c17_buf_free(&p1);

    /* Verify CLI -O0 vs -O1 object size reduction and -S -O1 direct immediate codegen. */
    char cpath[256], o0p[256], o1p[256], spath[256];
    snprintf(cpath, sizeof(cpath), "%s/optchk.c", dir);
    snprintf(o0p, sizeof(o0p), "%s/opt0.o", dir);
    snprintf(o1p, sizeof(o1p), "%s/opt1.o", dir);
    snprintf(spath, sizeof(spath), "%s/opt1.s", dir);
    const char *s_src = "int f(int a, int b) { int c = (a + 7) * 8; return (c - b) & 255; }\n";
    CHECK(c17_write_file(cpath, (const uint8_t *)s_src, strlen(s_src), 0644));
    char *av0[] = {"c17", "-O0", "-c", cpath, "-o", o0p, NULL};
    char *av1[] = {"c17", "-O1", "-c", cpath, "-o", o1p, NULL};
    char *avs[] = {"c17", "-O1", "-S", cpath, "-o", spath, NULL};
    CHECK(c17_cmd_main(6, av0) == 0);
    CHECK(c17_cmd_main(6, av1) == 0);
    CHECK(c17_cmd_main(6, avs) == 0);

    size_t sz0 = 0U, sz1 = 0U, ssz = 0U;
    uint8_t *r0 = c17_read_file(o0p, &sz0);
    uint8_t *r1 = c17_read_file(o1p, &sz1);
    uint8_t *rs = c17_read_file(spath, &ssz);
    CHECK(r0 != NULL && r1 != NULL && rs != NULL);
    CHECK(sz1 < sz0);
    CHECK(strstr((const char *)rs, "slliw a0, a0, 3") != NULL);
    CHECK(strstr((const char *)rs, "andi a0, a0, 255") != NULL);
    free(r0); free(r1); free(rs);
    (void)unlink(cpath); (void)unlink(o0p); (void)unlink(o1p); (void)unlink(spath);
    return 0;
}

static int test_c17_dwarf_debug_line(const char *dir)
{
    char hpath[256], apath[256], bpath[256], aobj[256], bobj[256], epath[256], npath[256];
    snprintf(hpath, sizeof(hpath), "%s/dbg_h.h", dir);
    snprintf(apath, sizeof(apath), "%s/dbg_a.c", dir);
    snprintf(bpath, sizeof(bpath), "%s/dbg_b.c", dir);
    snprintf(aobj, sizeof(aobj), "%s/dbg_a.o", dir);
    snprintf(bobj, sizeof(bobj), "%s/dbg_b.o", dir);
    snprintf(epath, sizeof(epath), "%s/dbg_pie", dir);
    snprintf(npath, sizeof(npath), "%s/nodbg_pie", dir);

    const char *h_src =
        "static int inc_in_hdr(int v) {\n"
        "  int t = v + 1;\n"
        "  return t;\n"
        "}\n";
    const char *a_src =
        "#include \"dbg_h.h\"\n"
        "static int local_mul(int x) {\n"
        "  int y = inc_in_hdr(x);\n"
        "  return y * 3;\n"
        "}\n"
        "int compute(int n) {\n"
        "  int r = local_mul(n);\n"
        "  return r + 2;\n"
        "}\n";
    const char *b_src =
        "extern int compute(int n);\n"
        "#line 500 \"gen_main.c\"\n"
        "int main(void) {\n"
        "  int a = compute(4);\n"
        "  return a - 17;\n"
        "}\n";

    CHECK(c17_write_file(hpath, (const uint8_t *)h_src, strlen(h_src), 0644));
    CHECK(c17_write_file(apath, (const uint8_t *)a_src, strlen(a_src), 0644));
    CHECK(c17_write_file(bpath, (const uint8_t *)b_src, strlen(b_src), 0644));

    /* Compile separately with -g -O1 (exercising C17O debug serialization + peephole remap). */
    char *av_a[] = {"c17", "-g", "-O1", "-c", apath, "-o", aobj, NULL};
    char *av_b[] = {"c17", "-g", "-O1", "-c", bpath, "-o", bobj, NULL};
    char *av_l[] = {"c17", aobj, bobj, "-o", epath, NULL};
    char *av_n[] = {"c17", "-g0", apath, bpath, "-o", npath, NULL};
    CHECK(c17_cmd_main(7, av_a) == 0);
    CHECK(c17_cmd_main(7, av_b) == 0);
    CHECK(c17_cmd_main(5, av_l) == 0);
    CHECK(c17_cmd_main(6, av_n) == 0);

    /* Inspect C17O debug flag and deserialization round-trip. */
    size_t osz = 0U;
    uint8_t *oraw = c17_read_file(aobj, &osz);
    CHECK(oraw != NULL && osz >= 40U);
    CHECK(c17_read_u32(oraw + 36U) == C17_OBJ_FLAG_DEBUG_LINE);
    struct c17_obj dobj = {0};
    char err[256] = {0};
    CHECK(c17_obj_deserialize(oraw, osz, &dobj, err, sizeof(err)));
    CHECK(dobj.debug_file_count >= 2U); /* dbg_a.c and dbg_h.h */
    CHECK(dobj.line_count >= 6U);
    c17_obj_free(&dobj);

    /* Negative: unknown C17O flag rejected; truncated debug tail rejected. */
    oraw[36] = 0x02U;
    CHECK(!c17_obj_deserialize(oraw, osz, &dobj, err, sizeof(err)));
    oraw[36] = 0x01U;
    CHECK(!c17_obj_deserialize(oraw, osz - 4U, &dobj, err, sizeof(err)));
    free(oraw);

    /* Inspect linked ELF64 PIE: must have 11 sections including .symtab (with static local_mul)
     * and valid DWARF v4 .debug_line containing dbg_a.c, dbg_h.h, and gen_main.c! */
    size_t esz = 0U;
    uint8_t *eraw = c17_read_file(epath, &esz);
    CHECK(eraw != NULL && esz > 64U);
    uint64_t shoff = c17_read_u64(eraw + 40U);
    uint16_t shnum = c17_read_u16(eraw + 60U);
    uint16_t shstrndx = c17_read_u16(eraw + 62U);
    CHECK(shoff > 0U && shnum == 11U && shstrndx == 10U);
    CHECK(shoff + (uint64_t)shnum * 64U <= esz);

    uint64_t shstr_off = c17_read_u64(eraw + shoff + (uint64_t)shstrndx * 64U + 24U);
    uint64_t shstr_sz = c17_read_u64(eraw + shoff + (uint64_t)shstrndx * 64U + 32U);
    CHECK(shstr_off + shstr_sz <= esz);

    bool found_dbg = false, found_symtab = false, found_local_mul = false, found_main = false;
    uint64_t dbg_off = 0U, dbg_sz = 0U;
    uint64_t sym_off = 0U, sym_sz = 0U, str_off = 0U, str_sz = 0U;
    uint32_t sym_info = 0U;

    for (uint16_t i = 0U; i < shnum; ++i) {
        const uint8_t *sh = eraw + shoff + (uint64_t)i * 64U;
        uint32_t noff = c17_read_u32(sh);
        CHECK(noff < shstr_sz);
        const char *sname = (const char *)(eraw + shstr_off + noff);
        if (strcmp(sname, ".debug_line") == 0) {
            found_dbg = true;
            dbg_off = c17_read_u64(sh + 24U);
            dbg_sz = c17_read_u64(sh + 32U);
        } else if (strcmp(sname, ".symtab") == 0) {
            found_symtab = true;
            sym_off = c17_read_u64(sh + 24U);
            sym_sz = c17_read_u64(sh + 32U);
            sym_info = c17_read_u32(sh + 44U);
        } else if (strcmp(sname, ".strtab") == 0) {
            str_off = c17_read_u64(sh + 24U);
            str_sz = c17_read_u64(sh + 32U);
        }
    }
    CHECK(found_dbg && found_symtab && dbg_sz >= 32U && dbg_off + dbg_sz <= esz);
    CHECK(sym_info >= 2U); /* at least NULL + static local_mul / inc_in_hdr before globals */

    for (uint64_t so = 0U; so + 24U <= sym_sz; so += 24U) {
        uint32_t noff = c17_read_u32(eraw + sym_off + so);
        uint8_t sinfo = eraw[sym_off + so + 4U];
        if (noff < str_sz) {
            const char *nm = (const char *)(eraw + str_off + noff);
            if (strcmp(nm, "local_mul") == 0 && (sinfo >> 4) == 0U) found_local_mul = true;
            if (strcmp(nm, "main") == 0 && (sinfo >> 4) == 1U) found_main = true;
        }
    }
    CHECK(found_local_mul && found_main);

    /* Check DWARF v4 .debug_line prologue & filenames. */
    const uint8_t *dl = eraw + dbg_off;
    CHECK(c17_read_u32(dl) == (uint32_t)(dbg_sz - 4U));
    CHECK(c17_read_u16(dl + 4U) == 4U);
    uint32_t hdr_len = c17_read_u32(dl + 6U);
    CHECK(10U + hdr_len < dbg_sz);
    CHECK(dl[10] == 2U && dl[11] == 1U && dl[12] == 1U && dl[15] == 13U);
    /* End of program must be DW_LNE_end_sequence (0x00, 0x01, 0x01). */
    CHECK(dl[dbg_sz - 3U] == 0U && dl[dbg_sz - 2U] == 1U && dl[dbg_sz - 1U] == 1U);
    /* Verify all 3 source filenames appear inside the header file table. */
    bool has_a = false, has_h = false, has_gen = false;
    for (size_t k = 28U; k + 8U <= 10U + hdr_len; ++k) {
        if (memcmp(dl + k, "dbg_a.c", 8U) == 0) has_a = true;
        if (memcmp(dl + k, "dbg_h.h", 8U) == 0) has_h = true;
        if (k + 11U <= 10U + hdr_len && memcmp(dl + k, "gen_main.c", 11U) == 0) has_gen = true;
    }
    CHECK(has_a && has_h && has_gen);
    free(eraw);

    /* Review regressions:
     * (a) #line changing logical filename must NOT break relative #include "...";
     * (b) unrecognized #pragma line in parser must NOT shift subsequent line numbers;
     * (c) mixed -g + non-g objects + external PLT stub must emit separate DWARF sequences
     *     and cap last function's st_size before PLT stubs;
     * (d) untrusted C17O empty filename, loff==text_sz, and odd loff must be rejected. */
    {
        char mpath[256], nopath[256], mobj[256], noobj[256], mixelf[256];
        snprintf(mpath, sizeof(mpath), "%s/dbg_mix.c", dir);
        snprintf(nopath, sizeof(nopath), "%s/dbg_nog.c", dir);
        snprintf(mobj, sizeof(mobj), "%s/dbg_mix.o", dir);
        snprintf(noobj, sizeof(noobj), "%s/dbg_nog.o", dir);
        snprintf(mixelf, sizeof(mixelf), "%s/dbg_mix_pie", dir);

        const char *mix_src =
            "#line 50 \"virtual.y\"\n"
            "#include \"dbg_h.h\"\n"
            "extern int ext_puts(const char *s);\n"
            "extern int nog_fn(int x);\n"
            "int main(void) {\n"
            "  int v = inc_in_hdr(nog_fn(2));\n"
            "  return ext_puts(\"ok\") + v;\n"
            "}\n";
        const char *nog_src = "int nog_fn(int x) { return x + 5; }\n";
        CHECK(c17_write_file(mpath, (const uint8_t *)mix_src, strlen(mix_src), 0644));
        CHECK(c17_write_file(nopath, (const uint8_t *)nog_src, strlen(nog_src), 0644));

        char *av_m[] = {"c17", "-g", "-c", mpath, "-o", mobj, NULL};
        char *av_ng[] = {"c17", "-g0", "-c", nopath, "-o", noobj, NULL};
        char *av_ml[] = {"c17", mobj, noobj, "-o", mixelf, NULL};
        CHECK(c17_cmd_main(6, av_m) == 0);
        CHECK(c17_cmd_main(6, av_ng) == 0);
        CHECK(c17_cmd_main(5, av_ml) == 0);

        /* Verify main's st_size in .symtab does NOT swallow PLT stubs (text_sz > code_end). */
        size_t msz = 0U;
        uint8_t *mraw = c17_read_file(mixelf, &msz);
        CHECK(mraw != NULL && msz > 64U);
        uint64_t m_shoff = c17_read_u64(mraw + 40U);
        uint16_t m_shnum = c17_read_u16(mraw + 60U);
        uint16_t m_shstr = c17_read_u16(mraw + 62U);
        CHECK(m_shnum == 11U);
        uint64_t m_text_va = c17_read_u64(mraw + m_shoff + 64U + 16U);
        uint64_t m_text_sz = c17_read_u64(mraw + m_shoff + 64U + 32U);
        uint64_t m_sym_off = c17_read_u64(mraw + m_shoff + 7U * 64U + 24U);
        uint64_t m_sym_sz = c17_read_u64(mraw + m_shoff + 7U * 64U + 32U);
        uint64_t m_str_off = c17_read_u64(mraw + m_shoff + 8U * 64U + 24U);
        uint64_t m_str_sz = c17_read_u64(mraw + m_shoff + 8U * 64U + 32U);
        (void)m_shstr;
        uint64_t nog_end = 0U;
        for (uint64_t so = 0U; so + 24U <= m_sym_sz; so += 24U) {
            uint32_t noff = c17_read_u32(mraw + m_sym_off + so);
            if (noff < m_str_sz && strcmp((const char *)(mraw + m_str_off + noff), "nog_fn") == 0) {
                nog_end = c17_read_u64(mraw + m_sym_off + so + 8U)
                    + c17_read_u64(mraw + m_sym_off + so + 16U);
            }
        }
        /* nog_fn is the last real function, followed by 12-byte PLT stub for ext_puts! */
        CHECK(nog_end > m_text_va && nog_end + 12U == m_text_va + m_text_sz);
        free(mraw);

        /* Unrecognized #pragma must preserve line numbering of subsequent statements. */
        struct c17_tu *ptu = c17_parse(
            "#line 1 \"p.c\"\n#pragma unused\nint f(void) {\n  return 7;\n}\n", err, sizeof(err)
        );
        CHECK(ptu != NULL && ptu->funcs != NULL && ptu->funcs->line == 2
              && ptu->funcs->body != NULL && ptu->funcs->body->body != NULL
              && ptu->funcs->body->body->line == 3);
        c17_tu_free(ptu);

        /* Untrusted C17O debug rejections: empty filename (noff=0), loff==text_sz, odd loff. */
        size_t mobj_sz = 0U;
        uint8_t *mobj_raw = c17_read_file(mobj, &mobj_sz);
        CHECK(mobj_raw != NULL && mobj_sz > 40U);
        uint32_t t_sz = c17_read_u32(mobj_raw + 8U);
        uint32_t ro_s = c17_read_u32(mobj_raw + 12U);
        uint32_t da_s = c17_read_u32(mobj_raw + 16U);
        uint32_t sy_c = c17_read_u32(mobj_raw + 24U);
        uint32_t rl_c = c17_read_u32(mobj_raw + 28U);
        uint32_t st_s = c17_read_u32(mobj_raw + 32U);
        size_t dbg_pos = 40U + t_sz + ro_s + da_s + sy_c * 16U + rl_c * 24U + st_s;
        uint32_t df_c = c17_read_u32(mobj_raw + dbg_pos);
        size_t df_pos = dbg_pos + 8U;
        size_t ln_pos = df_pos + df_c * 4U;

        uint32_t orig_df0 = c17_read_u32(mobj_raw + df_pos);
        c17_write_u32(mobj_raw + df_pos, 0U); /* empty filename at strtab[0] */
        CHECK(!c17_obj_deserialize(mobj_raw, mobj_sz, &dobj, err, sizeof(err)));
        c17_write_u32(mobj_raw + df_pos, orig_df0);

        uint64_t orig_loff = c17_read_u64(mobj_raw + ln_pos);
        c17_write_u64(mobj_raw + ln_pos, t_sz); /* loff == text_sz */
        CHECK(!c17_obj_deserialize(mobj_raw, mobj_sz, &dobj, err, sizeof(err)));
        c17_write_u64(mobj_raw + ln_pos, 1U); /* odd loff */
        CHECK(!c17_obj_deserialize(mobj_raw, mobj_sz, &dobj, err, sizeof(err)));
        c17_write_u64(mobj_raw + ln_pos, orig_loff);
        free(mobj_raw);

        (void)unlink(mpath); (void)unlink(nopath);
        (void)unlink(mobj); (void)unlink(noobj); (void)unlink(mixelf);
    }

    /* Non-debug (-g0) PIE must omit .debug_line (shnum == 10). */
    size_t nsz = 0U;
    uint8_t *nraw = c17_read_file(npath, &nsz);
    CHECK(nraw != NULL && nsz > 64U);
    CHECK(c17_read_u16(nraw + 60U) == 10U);
    free(nraw);

    (void)unlink(hpath); (void)unlink(apath); (void)unlink(bpath);
    (void)unlink(aobj); (void)unlink(bobj); (void)unlink(epath); (void)unlink(npath);
    return 0;
}

static int test_c17_multiline_macros(void)
{
    int64_t rv = 0;
    const char *src =
        "#define SUM3(a, b, c) ((a) + (b) + (c))\n"
        "#define DROP(x) ((void)0)\n"
        "#define PAIR(a, b) ((a) * 10 + (b))\n"
        "int main(void) {\n"
        "  DROP((1,\n"
        "        \"string with ( unmatched paren\",\n"
        "        '('));\n"
        "  int x = SUM3(\n"
        "      10,\n"
        "      PAIR(\n"
        "          2,\n"
        "          3),\n"
        "      4);\n"
        "  int y = PAIR\n"
        "      (5, 6);\n"
        "  int z = PAIR\n"
        "  /* comment-only line between macro name and '(' */\n"
        "\n"
        "      (7, 8);\n"
        "  int ln = __LINE__;\n"
        "  return (x == 37 && y == 56 && z == 78 && ln == 20) ? 143 : ln;\n"
        "}\n";
    CHECK(compile_and_run(src, &rv, NULL, 0U) == 0);
    CHECK(rv == 143);

    /* Unterminated multi-line macro invocation reaching EOF must still fail cleanly. */
    char err[256] = {0};
    CHECK(c17_preprocess("ml.c", "#define F(a,b) ((a)+(b))\nint z = F(1,\n  2\n", NULL, err, sizeof(err)) == NULL);
    return 0;
}

static int test_c17_self_host_and_zlib(const char *dir)
{
    /* 1. Self-compile all 5 translation units of /bin/c17 itself and link a valid RV64 PIE! */
    static const char *const c17_srcs[5] = {
        "user/posix_c17/c17_pp.c",
        "user/posix_c17/c17_lex_parse.c",
        "user/posix_c17/c17_codegen.c",
        "user/posix_c17/c17_link.c",
        "user/posix_c17/c17_main.c",
    };
    char c17_objs[5][256];
    char s2_elf[256];
    snprintf(s2_elf, sizeof(s2_elf), "%s/c17_s2", dir);

    for (size_t i = 0U; i < 5U; ++i) {
        char spath[512];
        snprintf(spath, sizeof(spath), "%s/%s", MICROS_TEST_ROOT_DIR, c17_srcs[i]);
        snprintf(c17_objs[i], sizeof(c17_objs[i]), "%s/s2_%zu.o", dir, i);
        char *av[] = {
            "c17", "-O1", "-I", MICROS_TEST_ROOT_DIR, "-I", MICROS_TEST_INCLUDE_DIR,
            "-c", spath, "-o", c17_objs[i], NULL,
        };
        CHECK(c17_cmd_main(10, av) == 0);
    }
    {
        char *av_l[] = {
            "c17", c17_objs[0], c17_objs[1], c17_objs[2], c17_objs[3], c17_objs[4],
            "-o", s2_elf, NULL,
        };
        CHECK(c17_cmd_main(8, av_l) == 0);
        size_t sz = 0U;
        uint8_t *raw = c17_read_file(s2_elf, &sz);
        CHECK(raw != NULL && sz > 100000U && raw[0] == 0x7fU && raw[1] == 'E' && c17_read_u16(raw + 16U) == 3U);
        free(raw);
    }
    for (size_t i = 0U; i < 5U; ++i) (void)unlink(c17_objs[i]);
    (void)unlink(s2_elf);

    /* 2. Compile all 15 unmodified upstream zlib 1.3.1 library files + test/example.c and link PIE! */
    static const char *const z_srcs[16] = {
        "adler32.c", "compress.c", "crc32.c", "deflate.c",
        "gzclose.c", "gzlib.c", "gzread.c", "gzwrite.c",
        "infback.c", "inffast.c", "inflate.c", "inftrees.c",
        "trees.c", "uncompr.c", "zutil.c", "test/example.c",
    };
    char zdir[512];
    snprintf(zdir, sizeof(zdir), "%s/third_party/zlib", MICROS_TEST_ROOT_DIR);
    char z_objs[16][256];
    char z_elf[256];
    snprintf(z_elf, sizeof(z_elf), "%s/zlib_example", dir);

    for (size_t i = 0U; i < 16U; ++i) {
        char spath[512];
        snprintf(spath, sizeof(spath), "%s/%s", zdir, z_srcs[i]);
        snprintf(z_objs[i], sizeof(z_objs[i]), "%s/z_%zu.o", dir, i);
        char *av[] = {
            "c17", "-O1", "-DZ_HAVE_UNISTD_H", "-I", zdir, "-I", MICROS_TEST_INCLUDE_DIR,
            "-c", spath, "-o", z_objs[i], NULL,
        };
        CHECK(c17_cmd_main(11, av) == 0);
    }
    {
        char *av_l[20];
        av_l[0] = "c17";
        for (size_t i = 0U; i < 16U; ++i) av_l[1U + i] = z_objs[i];
        av_l[17] = "-o";
        av_l[18] = z_elf;
        av_l[19] = NULL;
        CHECK(c17_cmd_main(19, av_l) == 0);
        size_t sz = 0U;
        uint8_t *raw = c17_read_file(z_elf, &sz);
        CHECK(raw != NULL && sz > 100000U && raw[0] == 0x7fU && raw[1] == 'E' && c17_read_u16(raw + 16U) == 3U);
        free(raw);
    }
    for (size_t i = 0U; i < 16U; ++i) (void)unlink(z_objs[i]);
    (void)unlink(z_elf);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_c17_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_c17_expressions_and_types() != 0) rc = 1;
    else if (test_c17_control_flow_and_recursion() != 0) rc = 1;
    else if (test_c17_structs_pointers_arrays_and_compound() != 0) rc = 1;
    else if (test_c17_fnptr_varargs_stack_args_and_libc() != 0) rc = 1;
    else if (test_c17_multifile_cli_asm_and_elf_package(dir) != 0) rc = 1;
    else if (test_c17_review_regressions(dir) != 0) rc = 1;
    else if (test_c17_archive_linking_and_shared_elf(dir) != 0) rc = 1;
    else if (test_c17_floating_point_and_math(dir) != 0) rc = 1;
    else if (test_c17_full_sdk_and_self_hosting(dir) != 0) rc = 1;
    else if (test_c17_pie_dt_needed_and_relro(dir) != 0) rc = 1;
    else if (test_c17_struct_by_value_abi() != 0) rc = 1;
    else if (test_c17_bitfields_and_nested_designators() != 0) rc = 1;
    else if (test_c17_peephole_optimizer(dir) != 0) rc = 1;
    else if (test_c17_dwarf_debug_line(dir) != 0) rc = 1;
    else if (test_c17_multiline_macros() != 0) rc = 1;
    else if (test_c17_self_host_and_zlib(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) {
        return 1;
    }
    printf("posix_c17_test: PASS\n");
    return 0;
}
