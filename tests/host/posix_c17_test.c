#define _XOPEN_SOURCE 700

#include "lib/posix/posix_dlfcn_core.h"
#include "user/posix_c17/c17_core.h"
#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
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
    EMU_MEM_SIZE = 256U * 1024U,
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

static const char *const emu_traps[] = {
    "strlen",
    "strcmp",
    "printf",
    "malloc",
    "free",
    "memcpy",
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

    if (idx == 0U) { /* strlen */
        const char *s = (const char *)emu_ptr(e, e->x[10], 1U);
        if (s == NULL) return false;
        e->x[10] = strlen(s);
    } else if (idx == 1U) { /* strcmp */
        const char *a = (const char *)emu_ptr(e, e->x[10], 1U);
        const char *b = (const char *)emu_ptr(e, e->x[11], 1U);
        if (a == NULL || b == NULL) return false;
        e->x[10] = (uint64_t)(int64_t)strcmp(a, b);
    } else if (idx == 2U) { /* printf (supports %d, %u, %ld, %s, %x) */
        const char *fmt = (const char *)emu_ptr(e, e->x[10], 1U);
        if (fmt == NULL) return false;
        size_t ai = 1U;
        char tmp[128];

        for (const char *p = fmt; *p != '\0'; ++p) {
            if (*p == '%' && p[1] != '\0') {
                ++p;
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
                } else if (*p == 's') {
                    const char *s = (const char *)emu_ptr(e, av, 1U);
                    n = snprintf(tmp, sizeof(tmp), "%s", s != NULL ? s : "(null)");
                } else {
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
    } else {
        return false;
    }
    e->pc = e->x[1];
    return true;
}

static int emu_exec(struct emu_state *e, int64_t *ret_out, char *stdout_out, size_t stdout_cap)
{
    for (size_t steps = 0U; steps < 2000000U; ++steps) {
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
    CHECK(c17_parse("struct S { int x; }; struct S f(void) { struct S s; return s; }\n", err, sizeof(err)) == NULL);
    CHECK(c17_parse("struct S { int x; }; int f(struct S s) { return s.x; }\n", err, sizeof(err)) == NULL);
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
    (void)rmdir(dir);
    if (rc != 0) {
        return 1;
    }
    printf("posix_c17_test: PASS\n");
    return 0;
}
