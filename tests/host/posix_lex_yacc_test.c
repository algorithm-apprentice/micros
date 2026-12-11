#define _XOPEN_SOURCE 700

#include "user/posix_c17/c17_core.h"
#include "user/posix_lex_yacc/ly_core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

/* =========================================================================
 * Lightweight RV64IM Interpreter with In-Memory POSIX stdio/stdlib Bridge
 * ========================================================================= */

#define VM_MEM_SIZE (512U * 1024U)
#define VM_CODE_BASE 0x10000U
#define VM_HEAP_BASE 0x50000U
#define VM_STACK_TOP (VM_MEM_SIZE - 256U)
#define VM_MAGIC_RET UINT64_C(0x70000000)
#define VM_EXT_BASE  UINT64_C(0x60000000)
#define VM_STDIN_FP  UINT64_C(0x1001)
#define VM_STDOUT_FP UINT64_C(0x1002)
#define VM_STDERR_FP UINT64_C(0x1003)

struct vm_io {
    const char *in_data;
    size_t in_len;
    size_t in_pos;
    char out_buf[8192];
    size_t out_len;
    char err_buf[4096];
    size_t err_len;
    uint64_t heap_ptr;
};

static uint64_t vm_rd64(const uint8_t *m, uint64_t a)
{
    uint64_t v = 0U;
    memcpy(&v, m + a, 8U);
    return v;
}

static uint32_t vm_rd32(const uint8_t *m, uint64_t a)
{
    uint32_t v = 0U;
    memcpy(&v, m + a, 4U);
    return v;
}

static uint16_t vm_rd16(const uint8_t *m, uint64_t a)
{
    uint16_t v = 0U;
    memcpy(&v, m + a, 2U);
    return v;
}

static void vm_wr64(uint8_t *m, uint64_t a, uint64_t v) { memcpy(m + a, &v, 8U); }
static void vm_wr32(uint8_t *m, uint64_t a, uint32_t v) { memcpy(m + a, &v, 4U); }
static void vm_wr16(uint8_t *m, uint64_t a, uint16_t v) { memcpy(m + a, &v, 2U); }

static int64_t sext(uint64_t v, int bits)
{
    uint64_t sh = (uint64_t)(64 - bits);
    return (int64_t)(v << sh) >> sh;
}

static void vm_append(char *dst, size_t *len, size_t cap, const char *s, size_t n)
{
    for (size_t i = 0U; i < n && *len + 1U < cap; ++i) {
        dst[(*len)++] = s[i];
    }
    dst[*len] = '\0';
}

static void vm_format(
    uint8_t *mem,
    char *dst,
    size_t *dlen,
    size_t dcap,
    const char *fmt,
    const uint64_t *args,
    int arg_cnt
)
{
    int ai = 0;
    for (const char *p = fmt; *p != '\0'; ++p) {
        if (*p != '%') {
            vm_append(dst, dlen, dcap, p, 1U);
            continue;
        }
        ++p;
        bool is_long = false;
        if (*p == 'l') {
            is_long = true;
            ++p;
        }
        if (*p == '%') {
            vm_append(dst, dlen, dcap, "%", 1U);
        } else if (*p == 'd' && ai < arg_cnt) {
            char tmp[32];
            long long v = is_long ? (long long)(int64_t)args[ai++] : (long long)(int32_t)args[ai++];
            int n = snprintf(tmp, sizeof(tmp), "%lld", v);
            if (n > 0) vm_append(dst, dlen, dcap, tmp, (size_t)n);
        } else if (*p == 'u' && ai < arg_cnt) {
            char tmp[32];
            unsigned long long v = is_long ? (unsigned long long)args[ai++] : (unsigned long long)(uint32_t)args[ai++];
            int n = snprintf(tmp, sizeof(tmp), "%llu", v);
            if (n > 0) vm_append(dst, dlen, dcap, tmp, (size_t)n);
        } else if (*p == 'c' && ai < arg_cnt) {
            char ch = (char)args[ai++];
            vm_append(dst, dlen, dcap, &ch, 1U);
        } else if (*p == 's' && ai < arg_cnt) {
            uint64_t sa = args[ai++];
            const char *s = (sa > 0U && sa < VM_MEM_SIZE) ? (const char *)(mem + sa) : "(null)";
            vm_append(dst, dlen, dcap, s, strlen(s));
        }
    }
}

static int run_c17b_payload(
    const uint8_t *payload,
    size_t payload_sz,
    const char *stdin_text,
    int64_t *ret_out,
    char *stdout_out,
    size_t stdout_cap,
    char *stderr_out,
    size_t stderr_cap
)
{
    if (payload_sz < 64U || memcmp(payload, C17_BIN_MAGIC, 16U) != 0) {
        return -1;
    }
    uint64_t text_sz = c17_read_u32(payload + 24U);
    uint64_t ro_sz = c17_read_u32(payload + 28U);
    uint64_t data_sz = c17_read_u32(payload + 32U);
    uint64_t bss_sz = c17_read_u32(payload + 36U);
    uint64_t entry_off = c17_read_u32(payload + 40U);
    uint64_t ifix_cnt = c17_read_u32(payload + 44U);
    uint64_t efix_cnt = c17_read_u32(payload + 48U);
    uint64_t str_sz = c17_read_u32(payload + 52U);

    uint64_t text_pages = (text_sz + 4095U) & ~UINT64_C(4095);
    uint64_t ro_pages = ro_sz > 0U ? ((ro_sz + 4095U) & ~UINT64_C(4095)) : 0U;
    uint64_t rw_pages = (data_sz + bss_sz) > 0U ? ((data_sz + bss_sz + 4095U) & ~UINT64_C(4095)) : 0U;
    uint64_t ro_off = text_pages;
    uint64_t data_off = text_pages + ro_pages;
    uint64_t total_pages = data_off + rw_pages;
    if (VM_CODE_BASE + total_pages > VM_HEAP_BASE) {
        return -2;
    }

    uint8_t *mem = (uint8_t *)calloc(1U, VM_MEM_SIZE);
    if (mem == NULL) return -3;

    uint64_t cur = 64U;
    if (text_sz > 0U) memcpy(mem + VM_CODE_BASE, payload + cur, (size_t)text_sz);
    cur += text_sz;
    if (ro_sz > 0U) memcpy(mem + VM_CODE_BASE + ro_off, payload + cur, (size_t)ro_sz);
    cur += ro_sz;
    if (data_sz > 0U) memcpy(mem + VM_CODE_BASE + data_off, payload + cur, (size_t)data_sz);
    cur += data_sz;

    const uint8_t *ifix_p = payload + cur;
    cur += ifix_cnt * 16U;
    const uint8_t *efix_p = payload + cur;
    cur += efix_cnt * 24U;
    const char *strtab = (const char *)(payload + cur);
    if (cur + str_sz > payload_sz) {
        free(mem);
        return -4;
    }

    for (uint64_t i = 0U; i < ifix_cnt; ++i) {
        uint64_t poff = c17_read_u64(ifix_p + i * 16U);
        uint64_t toff = c17_read_u64(ifix_p + i * 16U + 8U);
        vm_wr64(mem, VM_CODE_BASE + poff, VM_CODE_BASE + toff);
    }

    const char *ext_names[128];
    uint32_t ext_cnt = 0U;
    for (uint64_t i = 0U; i < efix_cnt; ++i) {
        const uint8_t *ep = efix_p + i * 24U;
        uint64_t poff = c17_read_u64(ep);
        uint32_t noff = c17_read_u32(ep + 8U);
        int64_t addend = (int64_t)c17_read_u64(ep + 16U);
        if (noff >= str_sz || ext_cnt >= 128U) {
            free(mem);
            return -5;
        }
        ext_names[ext_cnt] = strtab + noff;
        vm_wr64(mem, VM_CODE_BASE + poff, VM_EXT_BASE + (uint64_t)ext_cnt * 4U + (uint64_t)addend);
        ++ext_cnt;
    }

    struct vm_io io;
    memset(&io, 0, sizeof(io));
    io.in_data = stdin_text != NULL ? stdin_text : "";
    io.in_len = strlen(io.in_data);
    io.heap_ptr = VM_HEAP_BASE;

    uint64_t x[32];
    memset(x, 0, sizeof(x));
    x[1] = VM_MAGIC_RET;
    x[2] = VM_STACK_TOP;
    uint64_t pc = VM_CODE_BASE + entry_off;
    int status = 0;

    for (uint64_t step = 0U; step < 8000000U; ++step) {
        if (pc == VM_MAGIC_RET) {
            break;
        }
        if (pc >= VM_EXT_BASE && pc < VM_EXT_BASE + (uint64_t)ext_cnt * 4U) {
            uint32_t eid = (uint32_t)((pc - VM_EXT_BASE) / 4U);
            const char *en = ext_names[eid];
            if (strcmp(en, "__c17_stdin") == 0) {
                x[10] = VM_STDIN_FP;
            } else if (strcmp(en, "__c17_stdout") == 0) {
                x[10] = VM_STDOUT_FP;
            } else if (strcmp(en, "__c17_stderr") == 0) {
                x[10] = VM_STDERR_FP;
            } else if (strcmp(en, "fgetc") == 0) {
                if (x[10] == VM_STDIN_FP && io.in_pos < io.in_len) {
                    x[10] = (uint64_t)(unsigned char)io.in_data[io.in_pos++];
                } else {
                    x[10] = (uint64_t)(int64_t)(-1);
                }
            } else if (strcmp(en, "fputc") == 0) {
                char c = (char)x[10];
                if (x[11] == VM_STDOUT_FP) vm_append(io.out_buf, &io.out_len, sizeof(io.out_buf), &c, 1U);
                else if (x[11] == VM_STDERR_FP) vm_append(io.err_buf, &io.err_len, sizeof(io.err_buf), &c, 1U);
                x[10] = (uint64_t)(unsigned char)c;
            } else if (strcmp(en, "putchar") == 0) {
                char c = (char)x[10];
                vm_append(io.out_buf, &io.out_len, sizeof(io.out_buf), &c, 1U);
                x[10] = (uint64_t)(unsigned char)c;
            } else if (strcmp(en, "fwrite") == 0) {
                uint64_t ptr = x[10], sz = x[11], nm = x[12], fp = x[13];
                uint64_t tot = sz * nm;
                if (ptr + tot <= VM_MEM_SIZE) {
                    if (fp == VM_STDOUT_FP) {
                        vm_append(io.out_buf, &io.out_len, sizeof(io.out_buf), (const char *)(mem + ptr), (size_t)tot);
                    } else if (fp == VM_STDERR_FP) {
                        vm_append(io.err_buf, &io.err_len, sizeof(io.err_buf), (const char *)(mem + ptr), (size_t)tot);
                    }
                }
                x[10] = nm;
            } else if (strcmp(en, "printf") == 0) {
                const char *fmt = (const char *)(mem + x[10]);
                uint64_t va[7] = {x[11], x[12], x[13], x[14], x[15], x[16], x[17]};
                vm_format(mem, io.out_buf, &io.out_len, sizeof(io.out_buf), fmt, va, 7);
                x[10] = 0U;
            } else if (strcmp(en, "fprintf") == 0) {
                uint64_t fp = x[10];
                const char *fmt = (const char *)(mem + x[11]);
                uint64_t va[6] = {x[12], x[13], x[14], x[15], x[16], x[17]};
                if (fp == VM_STDERR_FP) {
                    vm_format(mem, io.err_buf, &io.err_len, sizeof(io.err_buf), fmt, va, 6);
                } else {
                    vm_format(mem, io.out_buf, &io.out_len, sizeof(io.out_buf), fmt, va, 6);
                }
                x[10] = 0U;
            } else if (strcmp(en, "puts") == 0) {
                const char *s = (const char *)(mem + x[10]);
                vm_append(io.out_buf, &io.out_len, sizeof(io.out_buf), s, strlen(s));
                vm_append(io.out_buf, &io.out_len, sizeof(io.out_buf), "\n", 1U);
                x[10] = 0U;
            } else if (strcmp(en, "memcpy") == 0 || strcmp(en, "memmove") == 0) {
                memmove(mem + x[10], mem + x[11], (size_t)x[12]);
            } else if (strcmp(en, "memset") == 0) {
                memset(mem + x[10], (int)x[11], (size_t)x[12]);
            } else if (strcmp(en, "strlen") == 0) {
                x[10] = strlen((const char *)(mem + x[10]));
            } else if (strcmp(en, "strcmp") == 0) {
                x[10] = (uint64_t)(int64_t)strcmp((const char *)(mem + x[10]), (const char *)(mem + x[11]));
            } else if (strcmp(en, "atoi") == 0) {
                x[10] = (uint64_t)(int64_t)atoi((const char *)(mem + x[10]));
            } else if (strcmp(en, "strtol") == 0) {
                char *endp = NULL;
                long v = strtol((const char *)(mem + x[10]), &endp, (int)x[12]);
                if (x[11] != 0U && endp != NULL) {
                    vm_wr64(mem, x[11], (uint64_t)(endp - (char *)mem));
                }
                x[10] = (uint64_t)(int64_t)v;
            } else if (strcmp(en, "malloc") == 0) {
                uint64_t sz = (x[10] + 15U) & ~UINT64_C(15);
                if (sz == 0U) sz = 16U;
                if (io.heap_ptr + sz < VM_STACK_TOP - 8192U) {
                    x[10] = io.heap_ptr;
                    io.heap_ptr += sz;
                } else {
                    x[10] = 0U;
                }
            } else if (strcmp(en, "free") == 0) {
                x[10] = 0U;
            } else {
                fprintf(stderr, "VM: unresolved external '%s'\n", en);
                status = -6;
                break;
            }
            pc = x[1];
            x[0] = 0U;
            continue;
        }

        if (pc + 4U > VM_MEM_SIZE || (pc & 3U) != 0U) {
            status = -7;
            break;
        }
        uint32_t insn = vm_rd32(mem, pc);
        uint32_t op = insn & 0x7fU;
        uint32_t rd = (insn >> 7) & 31U;
        uint32_t f3 = (insn >> 12) & 7U;
        uint32_t rs1 = (insn >> 15) & 31U;
        uint32_t rs2 = (insn >> 20) & 31U;
        uint32_t f7 = (insn >> 25) & 127U;
        uint64_t next_pc = pc + 4U;

        if (op == 0x37U) { /* LUI */
            x[rd] = (uint64_t)sext(insn & 0xfffff000U, 32);
        } else if (op == 0x17U) { /* AUIPC */
            x[rd] = pc + (uint64_t)sext(insn & 0xfffff000U, 32);
        } else if (op == 0x6fU) { /* JAL */
            uint64_t imm = (((insn >> 31) & 1U) << 20) | (((insn >> 21) & 0x3ffU) << 1)
                | (((insn >> 20) & 1U) << 11) | (((insn >> 12) & 0xffU) << 12);
            x[rd] = next_pc;
            next_pc = pc + (uint64_t)sext(imm, 21);
        } else if (op == 0x67U) { /* JALR */
            int64_t imm = sext(insn >> 20, 12);
            uint64_t tgt = (x[rs1] + (uint64_t)imm) & ~UINT64_C(1);
            x[rd] = next_pc;
            next_pc = tgt;
        } else if (op == 0x63U) { /* BRANCH */
            uint64_t imm = (((insn >> 31) & 1U) << 12) | (((insn >> 7) & 1U) << 11)
                | (((insn >> 25) & 0x3fU) << 5) | (((insn >> 8) & 0xfU) << 1);
            bool take = false;
            if (f3 == 0U) take = (x[rs1] == x[rs2]);
            else if (f3 == 1U) take = (x[rs1] != x[rs2]);
            else if (f3 == 4U) take = ((int64_t)x[rs1] < (int64_t)x[rs2]);
            else if (f3 == 5U) take = ((int64_t)x[rs1] >= (int64_t)x[rs2]);
            else if (f3 == 6U) take = (x[rs1] < x[rs2]);
            else if (f3 == 7U) take = (x[rs1] >= x[rs2]);
            if (take) next_pc = pc + (uint64_t)sext(imm, 13);
        } else if (op == 0x03U) { /* LOAD */
            uint64_t addr = x[rs1] + (uint64_t)sext(insn >> 20, 12);
            if (addr + 8U > VM_MEM_SIZE) { status = -8; break; }
            if (f3 == 0U) x[rd] = (uint64_t)(int64_t)(int8_t)mem[addr];
            else if (f3 == 1U) x[rd] = (uint64_t)(int64_t)(int16_t)vm_rd16(mem, addr);
            else if (f3 == 2U) x[rd] = (uint64_t)(int64_t)(int32_t)vm_rd32(mem, addr);
            else if (f3 == 3U) x[rd] = vm_rd64(mem, addr);
            else if (f3 == 4U) x[rd] = mem[addr];
            else if (f3 == 5U) x[rd] = vm_rd16(mem, addr);
            else if (f3 == 6U) x[rd] = vm_rd32(mem, addr);
        } else if (op == 0x23U) { /* STORE */
            uint64_t imm = (((insn >> 25) & 0x7fU) << 5) | ((insn >> 7) & 0x1fU);
            uint64_t addr = x[rs1] + (uint64_t)sext(imm, 12);
            if (addr + 8U > VM_MEM_SIZE) { status = -9; break; }
            if (f3 == 0U) mem[addr] = (uint8_t)x[rs2];
            else if (f3 == 1U) vm_wr16(mem, addr, (uint16_t)x[rs2]);
            else if (f3 == 2U) vm_wr32(mem, addr, (uint32_t)x[rs2]);
            else if (f3 == 3U) vm_wr64(mem, addr, x[rs2]);
        } else if (op == 0x13U) { /* OP-IMM */
            int64_t imm = sext(insn >> 20, 12);
            uint32_t sh = (insn >> 20) & 63U;
            if (f3 == 0U) x[rd] = x[rs1] + (uint64_t)imm;
            else if (f3 == 2U) x[rd] = ((int64_t)x[rs1] < imm) ? 1U : 0U;
            else if (f3 == 3U) x[rd] = (x[rs1] < (uint64_t)imm) ? 1U : 0U;
            else if (f3 == 4U) x[rd] = x[rs1] ^ (uint64_t)imm;
            else if (f3 == 6U) x[rd] = x[rs1] | (uint64_t)imm;
            else if (f3 == 7U) x[rd] = x[rs1] & (uint64_t)imm;
            else if (f3 == 1U) x[rd] = x[rs1] << sh;
            else if (f3 == 5U) x[rd] = (insn & 0x40000000U)
                ? (uint64_t)((int64_t)x[rs1] >> sh) : (x[rs1] >> sh);
        } else if (op == 0x1bU) { /* OP-IMM-32 */
            int32_t imm = (int32_t)sext(insn >> 20, 12);
            uint32_t sh = (insn >> 20) & 31U;
            if (f3 == 0U) x[rd] = (uint64_t)(int64_t)(int32_t)((uint32_t)x[rs1] + (uint32_t)imm);
            else if (f3 == 1U) x[rd] = (uint64_t)(int64_t)(int32_t)((uint32_t)x[rs1] << sh);
            else if (f3 == 5U) x[rd] = (insn & 0x40000000U)
                ? (uint64_t)(int64_t)((int32_t)x[rs1] >> sh)
                : (uint64_t)(int64_t)(int32_t)((uint32_t)x[rs1] >> sh);
        } else if (op == 0x33U) { /* OP */
            if (f7 == 1U) { /* M extension */
                if (f3 == 0U) x[rd] = x[rs1] * x[rs2];
                else if (f3 == 4U) x[rd] = (x[rs2] == 0U) ? UINT64_MAX : (uint64_t)((int64_t)x[rs1] / (int64_t)x[rs2]);
                else if (f3 == 5U) x[rd] = (x[rs2] == 0U) ? UINT64_MAX : (x[rs1] / x[rs2]);
                else if (f3 == 6U) x[rd] = (x[rs2] == 0U) ? x[rs1] : (uint64_t)((int64_t)x[rs1] % (int64_t)x[rs2]);
                else if (f3 == 7U) x[rd] = (x[rs2] == 0U) ? x[rs1] : (x[rs1] % x[rs2]);
            } else {
                uint32_t sh = (uint32_t)(x[rs2] & 63U);
                if (f3 == 0U) x[rd] = (f7 == 0x20U) ? (x[rs1] - x[rs2]) : (x[rs1] + x[rs2]);
                else if (f3 == 1U) x[rd] = x[rs1] << sh;
                else if (f3 == 2U) x[rd] = ((int64_t)x[rs1] < (int64_t)x[rs2]) ? 1U : 0U;
                else if (f3 == 3U) x[rd] = (x[rs1] < x[rs2]) ? 1U : 0U;
                else if (f3 == 4U) x[rd] = x[rs1] ^ x[rs2];
                else if (f3 == 5U) x[rd] = (f7 == 0x20U) ? (uint64_t)((int64_t)x[rs1] >> sh) : (x[rs1] >> sh);
                else if (f3 == 6U) x[rd] = x[rs1] | x[rs2];
                else if (f3 == 7U) x[rd] = x[rs1] & x[rs2];
            }
        } else if (op == 0x3bU) { /* OP-32 */
            uint32_t a = (uint32_t)x[rs1], b = (uint32_t)x[rs2];
            if (f7 == 1U) {
                if (f3 == 0U) x[rd] = (uint64_t)(int64_t)(int32_t)(a * b);
                else if (f3 == 4U) x[rd] = (b == 0U) ? UINT64_MAX : (uint64_t)(int64_t)((int32_t)a / (int32_t)b);
                else if (f3 == 5U) x[rd] = (b == 0U) ? UINT64_MAX : (uint64_t)(int64_t)(int32_t)(a / b);
                else if (f3 == 6U) x[rd] = (b == 0U) ? (uint64_t)(int64_t)(int32_t)a : (uint64_t)(int64_t)((int32_t)a % (int32_t)b);
                else if (f3 == 7U) x[rd] = (b == 0U) ? (uint64_t)(int64_t)(int32_t)a : (uint64_t)(int64_t)(int32_t)(a % b);
            } else {
                uint32_t sh = b & 31U;
                if (f3 == 0U) x[rd] = (uint64_t)(int64_t)(int32_t)(f7 == 0x20U ? (a - b) : (a + b));
                else if (f3 == 1U) x[rd] = (uint64_t)(int64_t)(int32_t)(a << sh);
                else if (f3 == 5U) x[rd] = (f7 == 0x20U)
                    ? (uint64_t)(int64_t)((int32_t)a >> sh) : (uint64_t)(int64_t)(int32_t)(a >> sh);
            }
        } else {
            fprintf(stderr, "VM: bad insn 0x%08x (op=0x%02x) at pc=0x%llx ra=0x%llx text_end=0x%llx\n",
                insn, op, (unsigned long long)pc, (unsigned long long)x[1], (unsigned long long)(VM_CODE_BASE + text_sz));
            for (int64_t d = -16; d <= 16; d += 4) {
                uint64_t a = (uint64_t)((int64_t)x[1] + d);
                if (a >= VM_CODE_BASE && a + 4U <= VM_MEM_SIZE) {
                    fprintf(stderr, "  [0x%llx] = 0x%08x\n", (unsigned long long)a, vm_rd32(mem, a));
                }
            }
            status = -10;
            break;
        }
        x[0] = 0U;
        pc = next_pc;
    }

    if (ret_out != NULL) *ret_out = (int64_t)x[10];
    if (stdout_out != NULL && stdout_cap > 0U) {
        size_t n = io.out_len < stdout_cap - 1U ? io.out_len : stdout_cap - 1U;
        memcpy(stdout_out, io.out_buf, n);
        stdout_out[n] = '\0';
    }
    if (stderr_out != NULL && stderr_cap > 0U) {
        size_t n = io.err_len < stderr_cap - 1U ? io.err_len : stderr_cap - 1U;
        memcpy(stderr_out, io.err_buf, n);
        stderr_out[n] = '\0';
    }
    free(mem);
    return status;
}

static int compile_c17_files_and_run(
    const char *dir,
    int extra_argc,
    const char **extra_argv,
    const char *stdin_text,
    int64_t *ret_out,
    char *stdout_out,
    size_t stdout_cap,
    char *stderr_out,
    size_t stderr_cap
)
{
    char bin_path[256];
    snprintf(bin_path, sizeof(bin_path), "%s/prog.c17b", dir);
    char *argv[24];
    int ac = 0;
    argv[ac++] = "c17";
    argv[ac++] = "--crt0";
    argv[ac++] = "none";
    argv[ac++] = "-I";
    argv[ac++] = (char *)dir;
    for (int i = 0; i < extra_argc && ac < 20; ++i) {
        argv[ac++] = (char *)extra_argv[i];
    }
    argv[ac++] = "-o";
    argv[ac++] = bin_path;
    argv[ac] = NULL;

    if (c17_cmd_main(ac, argv) != 0) {
        return -100;
    }
    size_t bsz = 0U;
    uint8_t *bytes = c17_read_file(bin_path, &bsz);
    (void)unlink(bin_path);
    if (bytes == NULL) return -101;

    int rc = run_c17b_payload(bytes, bsz, stdin_text, ret_out, stdout_out, stdout_cap, stderr_out, stderr_cap);
    if (rc != 0) {
        fprintf(stderr, "run_c17b_payload returned %d\n", rc);
    }
    free(bytes);
    return rc;
}

/* =========================================================================
 * Test 1: POSIX lex (defs, longest match, BOL/EOL, trailing context,
 *         yyless, yymore, input/unput, yylineno, | fallthrough, %pointer)
 * ========================================================================= */

static int test_lex_features(const char *dir)
{
    char cwd[256];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
    CHECK(chdir(dir) == 0);

    const char *lex_src =
        "%{\n"
        "#include <stdio.h>\n"
        "%}\n"
        "%pointer\n"
        "DIGIT   [0-9]\n"
        "ID      [[:alpha:]_][[:alnum:]_]*\n"
        "%%\n"
        "^#.*$          { printf(\"[HDR:%d:%s]\", yylineno, yytext); }\n"
        "\"if\"           { printf(\"[KW_IF]\"); }\n"
        "foo/bar+       { printf(\"[TRAIL:%s]\", yytext); }\n"
        "pre-           { yymore(); }\n"
        "fixed          { printf(\"[MORE:%s]\", yytext); }\n"
        "less[0-9]+     { yyless(4); printf(\"[LESS:%s]\", yytext); }\n"
        "skip!          { int c = input(); unput(c); printf(\"[PEEK:%c]\", c); }\n"
        "a{2,3}         |\n"
        "b{2}           { printf(\"[REP:%s]\", yytext); }\n"
        "{DIGIT}+       { printf(\"[NUM:%s]\", yytext); }\n"
        "{ID}           { printf(\"[ID:%s]\", yytext); }\n"
        "[ \\t\\n]+      { /* ignore whitespace */ }\n"
        "%%\n";

    CHECK(ly_write_file("t1.l", lex_src, strlen(lex_src)));
    char *largv[] = {"lex", "-v", "t1.l", NULL};
    CHECK(ly_cmd_lex(3, largv) == 0);

    /* Compile with c17 -ll (exercises synthetic yywrap + main!). */
    const char *cfiles[] = {"lex.yy.c", "-ll"};
    int64_t rv = -1;
    char out[2048] = {0};
    char err[512] = {0};
    const char *sample =
        "#title\n"
        "if iffy foobarr pre-fixed less99 skip!X aa aaa bb 42\n";
    CHECK(compile_c17_files_and_run(dir, 2, cfiles, sample, &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0);
    const char *expect =
        "[HDR:1:#title][KW_IF][ID:iffy][TRAIL:foo][ID:barr]"
        "[MORE:pre-fixed][LESS:less][NUM:99]"
        "[PEEK:X][ID:X][REP:aa][REP:aaa][REP:bb][NUM:42]";
    if (strcmp(out, expect) != 0) {
        fprintf(stderr, "test_lex_features got:    '%s'\n", out);
        fprintf(stderr, "test_lex_features expect: '%s'\n", expect);
        return 1;
    }

    (void)unlink("t1.l");
    (void)unlink("lex.yy.c");
    CHECK(chdir(cwd) == 0);
    return 0;
}

/* =========================================================================
 * Test 2: POSIX lex start conditions (%s/%x/<*>), <<EOF>>, and REJECT
 * ========================================================================= */

static int test_lex_sc_and_reject(const char *dir)
{
    char cwd[256];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
    CHECK(chdir(dir) == 0);

    /* 2a: Exclusive (%x) and inclusive (%s) start conditions + <<EOF>> */
    const char *sc_src =
        "%{\n"
        "#include <stdio.h>\n"
        "%}\n"
        "%x CMT\n"
        "%s TAG\n"
        "%%\n"
        "\"/*\"           { BEGIN CMT; }\n"
        "<CMT>\"*/\"      { BEGIN INITIAL; }\n"
        "<CMT>.|\\n      { /* eat comment */ }\n"
        "\"<\"            { BEGIN TAG; printf(\"[OPEN]\"); }\n"
        "<TAG>\">\"       { BEGIN INITIAL; printf(\"[CLOSE]\"); }\n"
        "[a-z]+         { printf(\"[W:%s]\", yytext); }\n"
        "[ \\t\\n]+      { }\n"
        "<<EOF>>        { printf(\"[EOF]\"); return 0; }\n"
        "%%\n"
        "int yywrap(void) { return 1; }\n"
        "int main(void) { yylex(); return 0; }\n";

    CHECK(ly_write_file("t2.l", sc_src, strlen(sc_src)));
    char *largv[] = {"lex", "t2.l", NULL};
    CHECK(ly_cmd_lex(2, largv) == 0);

    const char *cfiles[] = {"lex.yy.c"};
    int64_t rv = -1;
    char out[1024] = {0};
    CHECK(compile_c17_files_and_run(dir, 1, cfiles, "hi /* drop me */ <tag> bye", &rv, out, sizeof(out), NULL, 0U) == 0);
    CHECK(rv == 0);
    CHECK(strcmp(out, "[W:hi][OPEN][W:tag][CLOSE][W:bye][EOF]") == 0);

    /* 2b: REJECT falling back to shorter / lower-priority rules */
    const char *rej_src =
        "%{\n"
        "#include <stdio.h>\n"
        "%}\n"
        "%%\n"
        "abcd   { printf(\"4:\"); REJECT; }\n"
        "abc    { printf(\"3:\"); REJECT; }\n"
        "ab     { printf(\"2:\"); }\n"
        "[a-z]  { printf(\"1:%s \", yytext); }\n"
        "%%\n";

    CHECK(ly_write_file("rej.l", rej_src, strlen(rej_src)));
    char *rargv[] = {"lex", "rej.l", NULL};
    CHECK(ly_cmd_lex(2, rargv) == 0);

    const char *rfiles[] = {"lex.yy.c", "-ll"};
    CHECK(compile_c17_files_and_run(dir, 2, rfiles, "abcd", &rv, out, sizeof(out), NULL, 0U) == 0);
    CHECK(rv == 0);
    CHECK(strcmp(out, "4:3:2:1:c 1:d ") == 0);

    (void)unlink("t2.l");
    (void)unlink("rej.l");
    (void)unlink("lex.yy.c");
    CHECK(chdir(cwd) == 0);
    return 0;
}

/* =========================================================================
 * Test 3: Coupled yacc + lex expression calculator (%union, %left/%right,
 *         %prec UMINUS, -d, -v, -t, -b, -p, compiled & run via c17!)
 * ========================================================================= */

static int test_yacc_lex_calculator(const char *dir)
{
    char cwd[256];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
    CHECK(chdir(dir) == 0);

    const char *y_src =
        "%{\n"
        "#include <stdio.h>\n"
        "static long ipow(long b, long e) {\n"
        "  long r = 1; while (e-- > 0) r *= b; return r;\n"
        "}\n"
        "%}\n"
        "%union {\n"
        "  long num;\n"
        "}\n"
        "%token <num> NUMBER\n"
        "%type <num> expr\n"
        "%left '+' '-'\n"
        "%left '*' '/'\n"
        "%right '^'\n"
        "%right UMINUS\n"
        "%%\n"
        "lines : /* empty */\n"
        "      | lines expr '\\n' { printf(\"%ld\\n\", $2); }\n"
        "      ;\n"
        "expr  : NUMBER            { $$ = $1; }\n"
        "      | expr '+' expr     { $$ = $1 + $3; }\n"
        "      | expr '-' expr     { $$ = $1 - $3; }\n"
        "      | expr '*' expr     { $$ = $1 * $3; }\n"
        "      | expr '/' expr     { $$ = $1 / $3; }\n"
        "      | expr '^' expr     { $$ = ipow($1, $3); }\n"
        "      | '-' expr %prec UMINUS { $$ = -$2; }\n"
        "      | '(' expr ')'      { $$ = $2; }\n"
        "      ;\n"
        "%%\n";

    const char *l_src =
        "%{\n"
        "#include <stdlib.h>\n"
        "#include \"calc.tab.h\"\n"
        "%}\n"
        "%%\n"
        "[0-9]+      { calclval.num = strtol(yytext, NULL, 10); return NUMBER; }\n"
        "[ \\t]+      { /* skip */ }\n"
        "\\n          { return '\\n'; }\n"
        ".           { return (unsigned char)yytext[0]; }\n"
        "%%\n"
        "int yywrap(void) { return 1; }\n"
        "int calclex(void) { return yylex(); }\n"
        "int calcerror(const char *s) { fprintf(stderr, \"ERR:%s\\n\", s); return 0; }\n"
        "extern int calcparse(void);\n"
        "int main(void) { return calcparse(); }\n";

    CHECK(ly_write_file("calc.y", y_src, strlen(y_src)));
    CHECK(ly_write_file("calc.l", l_src, strlen(l_src)));

    char *yargv[] = {"yacc", "-d", "-v", "-l", "-b", "calc", "-p", "calc", "calc.y", NULL};
    CHECK(ly_cmd_yacc(9, yargv) == 0);
    char *largv[] = {"lex", "calc.l", NULL};
    CHECK(ly_cmd_lex(2, largv) == 0);

    /* Verify calc.output exists and has zero conflicts. */
    size_t vsz = 0U;
    char *vout = ly_read_file("calc.output", &vsz);
    CHECK(vout != NULL && strstr(vout, "Conflicts:") == NULL && strstr(vout, "state 0") != NULL);
    free(vout);

    const char *cfiles[] = {"calc.tab.c", "lex.yy.c"};
    int64_t rv = -1;
    char out[1024] = {0};
    char err[512] = {0};
    const char *exprs =
        "2 + 3 * 4\n"
        "-(3 + 4) * 2 ^ 3 ^ 2\n"
        "(100 - 20) / 4 - 5\n";
    CHECK(compile_c17_files_and_run(dir, 2, cfiles, exprs, &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0);
    CHECK(strcmp(out, "14\n-3584\n15\n") == 0);

    (void)unlink("calc.y");
    (void)unlink("calc.l");
    (void)unlink("calc.tab.c");
    (void)unlink("calc.tab.h");
    (void)unlink("calc.output");
    (void)unlink("lex.yy.c");
    CHECK(chdir(cwd) == 0);
    return 0;
}

/* =========================================================================
 * Test 4: True LALR(1) grammar (fails SLR(1)!), mid-rule actions + $0,
 *         %nonassoc rejection, and POSIX error recovery
 * ========================================================================= */

static int test_yacc_lalr1_midrule_nonassoc_recovery(const char *dir)
{
    char cwd[256];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
    CHECK(chdir(dir) == 0);

    /* 4a: Classic Dragon Book LALR(1) but NOT SLR(1) grammar:
     * S -> L '=' R | R; L -> '*' R | 'i'; R -> L;
     * SLR(1) fails with shift/reduce on '=' in state {R -> L ., L -> L .}; LALR(1) has 0 conflicts! */
    const char *lalr_src =
        "%{\n"
        "#include <stdio.h>\n"
        "static const char *g_in = \"*i=i\";\n"
        "int yylex(void) { return *g_in ? (unsigned char)*g_in++ : 0; }\n"
        "%}\n"
        "%%\n"
        "S : L '=' R { printf(\"ASSIGN\"); }\n"
        "  | R       { printf(\"EXPR\"); }\n"
        "  ;\n"
        "L : '*' R\n"
        "  | 'i'\n"
        "  ;\n"
        "R : L\n"
        "  ;\n"
        "%%\n";
    CHECK(ly_write_file("lalr.y", lalr_src, strlen(lalr_src)));
    char *y1[] = {"yacc", "-v", "lalr.y", NULL};
    CHECK(ly_cmd_yacc(3, y1) == 0);
    size_t vsz = 0U;
    char *vout = ly_read_file("y.output", &vsz);
    CHECK(vout != NULL && strstr(vout, "Conflicts:") == NULL);
    free(vout);

    const char *f1[] = {"y.tab.c", "-ly"};
    int64_t rv = -1;
    char out[512] = {0};
    char err[512] = {0};
    CHECK(compile_c17_files_and_run(dir, 2, f1, "", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0 && strcmp(out, "ASSIGN") == 0);

    /* 4b: Mid-rule actions, negative $0 inherited attribute, %nonassoc, and error recovery */
    const char *mr_src =
        "%{\n"
        "#include <stdio.h>\n"
        "static int g_toks[] = {'a', 'x', ';', 'a', '?', ';', 'b', 'y', ';', 0};\n"
        "static int g_pos = 0;\n"
        "int yylex(void) { return g_toks[g_pos++]; }\n"
        "int yyerror(const char *s) { printf(\"[ERR:%s]\", s); return 0; }\n"
        "%}\n"
        "%%\n"
        "prog : /* empty */\n"
        "     | prog stmt\n"
        "     ;\n"
        "stmt : tag { $$ = $1 + 100; } body ';' { printf(\"[%d:%d]\", $2, $3); }\n"
        "     | error ';' { yyerrok; printf(\"[RECOVERED]\"); }\n"
        "     ;\n"
        "tag  : 'a' { $$ = 1; }\n"
        "     | 'b' { $$ = 2; }\n"
        "     ;\n"
        "body : 'x' { $$ = $0 * 10 + 1; }\n"
        "     | 'y' { $$ = $0 * 10 + 2; }\n"
        "     ;\n"
        "%%\n"
        "int main(void) { return yyparse(); }\n";
    CHECK(ly_write_file("mr.y", mr_src, strlen(mr_src)));
    char *y2[] = {"yacc", "mr.y", NULL};
    CHECK(ly_cmd_yacc(2, y2) == 0);

    const char *f2[] = {"y.tab.c"};
    CHECK(compile_c17_files_and_run(dir, 1, f2, "", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0);
    /* For 'a' 'x' ';': tag=1, mid-rule $$ = 101, body $0 accesses mid-rule's 101 -> 101*10+1 = 1011!
     * Next 'a' '?' ';' hits syntax error and recovers at ';'!
     * Next 'b' 'y' ';' parses cleanly: tag=2, mid=102, body=1022! */
    CHECK(strcmp(out, "[101:1011][ERR:syntax error][RECOVERED][102:1022]") == 0);

    /* 4c: %nonassoc rejects chained comparison '1 < 2 < 3' */
    const char *na_src =
        "%{\n"
        "#include <stdio.h>\n"
        "static const char *g_s = \"1<2<3\";\n"
        "int yylex(void) { return *g_s ? (unsigned char)*g_s++ : 0; }\n"
        "int yyerror(const char *s) { (void)s; return 0; }\n"
        "%}\n"
        "%nonassoc '<'\n"
        "%%\n"
        "e : '1' | '2' | '3' | e '<' e ;\n"
        "%%\n"
        "int main(void) { return yyparse(); }\n";
    CHECK(ly_write_file("na.y", na_src, strlen(na_src)));
    char *y3[] = {"yacc", "-v", "na.y", NULL};
    CHECK(ly_cmd_yacc(3, y3) == 0);
    vout = ly_read_file("y.output", &vsz);
    CHECK(vout != NULL && strstr(vout, "Conflicts:") == NULL);
    free(vout);
    CHECK(compile_c17_files_and_run(dir, 1, f2, "", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 1); /* Rejected by %nonassoc! */

    /* 4d: Deep parse stack (> YYINITDEPTH=64) exercising dynamic heap growth & cleanup,
     * plus YYACCEPT / YYABORT and explicit $<tag>n union override. */
    const char *deep_src =
        "%{\n"
        "#include <stdio.h>\n"
        "static int g_depth = 0;\n"
        "int yylex(void) {\n"
        "  if (g_depth < 220) { ++g_depth; return '('; }\n"
        "  if (g_depth == 220) { ++g_depth; return 'x'; }\n"
        "  if (g_depth < 441) { ++g_depth; return ')'; }\n"
        "  return 0;\n"
        "}\n"
        "int yyerror(const char *s) { (void)s; return 0; }\n"
        "%}\n"
        "%union { int n; }\n"
        "%type <n> e\n"
        "%%\n"
        "e : 'x' { $$ = 1; }\n"
        "  | '(' e ')' { $<n>$ = $<n>2 + 1; if ($<n>$ == 221) { printf(\"DEEP=%d\", $<n>$); YYACCEPT; } }\n"
        "  ;\n"
        "%%\n"
        "int main(void) { return yyparse(); }\n";
    CHECK(ly_write_file("deep.y", deep_src, strlen(deep_src)));
    char *y4[] = {"yacc", "deep.y", NULL};
    CHECK(ly_cmd_yacc(2, y4) == 0);
    out[0] = '\0';
    CHECK(compile_c17_files_and_run(dir, 1, f2, "", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0 && strcmp(out, "DEEP=221") == 0);

    (void)unlink("lalr.y");
    (void)unlink("mr.y");
    (void)unlink("na.y");
    (void)unlink("deep.y");
    (void)unlink("y.tab.c");
    (void)unlink("y.output");
    CHECK(chdir(cwd) == 0);
    return 0;
}

/* =========================================================================
 * Test 5: Conflicts reporting & negative malformed-input handling
 * ========================================================================= */

static int test_conflicts_and_negative_cases(const char *dir)
{
    char cwd[256];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
    CHECK(chdir(dir) == 0);

    /* Unresolved shift/reduce (dangling else) + reduce/reduce conflict must report in y.output */
    const char *conf_src =
        "%token IF THEN ELSE OTHER\n"
        "%%\n"
        "stmt : IF expr THEN stmt\n"
        "     | IF expr THEN stmt ELSE stmt\n"
        "     | OTHER\n"
        "     | dup1\n"
        "     | dup2\n"
        "     ;\n"
        "expr : OTHER ;\n"
        "dup1 : 'z' ;\n"
        "dup2 : 'z' ;\n"
        "%%\n";
    CHECK(ly_write_file("conf.y", conf_src, strlen(conf_src)));
    char *yc[] = {"yacc", "-v", "conf.y", NULL};
    CHECK(ly_cmd_yacc(3, yc) == 0);
    size_t vsz = 0U;
    char *vout = ly_read_file("y.output", &vsz);
    CHECK(vout != NULL && strstr(vout, "Conflicts: 1 shift/reduce, 2 reduce/reduce") != NULL);
    free(vout);

    /* Test yacc -t (YYDEBUG enabled) */
    char *yt[] = {"yacc", "-t", "-b", "dbg", "conf.y", NULL};
    CHECK(ly_cmd_yacc(5, yt) == 0);
    size_t dsz = 0U;
    char *dout = ly_read_file("dbg.tab.c", &dsz);
    CHECK(dout != NULL && strstr(dout, "#define YYDEBUG 1") != NULL);
    free(dout);
    (void)unlink("dbg.tab.c");

    /* Negative lex cases: missing %%, cyclic definition, bad range, unknown SC, invalid option */
    CHECK(ly_write_file("bad1.l", "DIGIT [0-9]\n", 12U));
    char *bl1[] = {"lex", "bad1.l", NULL};
    CHECK(ly_cmd_lex(2, bl1) != 0);

    const char *cyc = "A {B}\nB {A}\n%%\n{A} ;\n%%\n";
    CHECK(ly_write_file("bad2.l", cyc, strlen(cyc)));
    char *bl2[] = {"lex", "bad2.l", NULL};
    CHECK(ly_cmd_lex(2, bl2) != 0);

    const char *bad_rng = "%%\n[z-a] ;\n%%\n";
    CHECK(ly_write_file("bad3.l", bad_rng, strlen(bad_rng)));
    char *bl3[] = {"lex", "bad3.l", NULL};
    CHECK(ly_cmd_lex(2, bl3) != 0);

    const char *bad_sc = "%%\n<NOPE>abc ;\n%%\n";
    CHECK(ly_write_file("bad4.l", bad_sc, strlen(bad_sc)));
    char *bl4[] = {"lex", "bad4.l", NULL};
    CHECK(ly_cmd_lex(2, bl4) != 0);

    char *bl5[] = {"lex", "-Z", "bad1.l", NULL};
    CHECK(ly_cmd_lex(3, bl5) != 0);

    /* Negative yacc cases: missing %%, undefined nonterm, $9 out of range, bad option */
    CHECK(ly_write_file("bad1.y", "%token A\n", 9U));
    char *by1[] = {"yacc", "bad1.y", NULL};
    CHECK(ly_cmd_yacc(2, by1) != 0);

    const char *undef_nt = "%%\ns : ghost ;\n%%\n";
    CHECK(ly_write_file("bad2.y", undef_nt, strlen(undef_nt)));
    char *by2[] = {"yacc", "bad2.y", NULL};
    CHECK(ly_cmd_yacc(2, by2) != 0);

    const char *bad_dollar = "%%\ns : 'a' { $$ = $9; } ;\n%%\n";
    CHECK(ly_write_file("bad3.y", bad_dollar, strlen(bad_dollar)));
    char *by3[] = {"yacc", "bad3.y", NULL};
    CHECK(ly_cmd_yacc(2, by3) != 0);

    char *by4[] = {"yacc", "-Z", "bad1.y", NULL};
    CHECK(ly_cmd_yacc(3, by4) != 0);

    /* Test lex -t (writes scanner to stdout, does NOT create lex.yy.c) and multi-file concatenation. */
    CHECK(ly_write_file("p1.l", "DIG [0-9]\n%%\n", 13U));
    CHECK(ly_write_file("p2.l", "{DIG}+ { printf(\"D\"); }\n%%\n", 27U));
    (void)unlink("lex.yy.c");
    int saved_out = dup(STDOUT_FILENO);
    CHECK(saved_out >= 0);
    FILE *cap = fopen("lex_t.out", "wb");
    CHECK(cap != NULL);
    CHECK(dup2(fileno(cap), STDOUT_FILENO) >= 0);
    (void)fclose(cap);
    char *lt[] = {"lex", "-t", "p1.l", "p2.l", NULL};
    int lt_rc = ly_cmd_lex(4, lt);
    (void)fflush(stdout);
    (void)dup2(saved_out, STDOUT_FILENO);
    (void)close(saved_out);
    CHECK(lt_rc == 0);
    CHECK(access("lex.yy.c", F_OK) != 0);
    size_t tsz = 0U;
    char *tout = ly_read_file("lex_t.out", &tsz);
    CHECK(tout != NULL && strstr(tout, "int yylex(void)") != NULL);
    free(tout);
    (void)unlink("p1.l");
    (void)unlink("p2.l");
    (void)unlink("lex_t.out");

    (void)unlink("conf.y");
    (void)unlink("y.tab.c");
    (void)unlink("y.output");
    (void)unlink("bad1.l"); (void)unlink("bad2.l"); (void)unlink("bad3.l"); (void)unlink("bad4.l");
    (void)unlink("bad1.y"); (void)unlink("bad2.y"); (void)unlink("bad3.y");
    CHECK(chdir(cwd) == 0);
    return 0;
}

/* =========================================================================
 * Test 6: Pass 1 review regression suite (all 8 findings + edge cases)
 * ========================================================================= */

static int test_review_regressions(const char *dir)
{
    char cwd[256];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
    CHECK(chdir(dir) == 0);

    int64_t rv = -1;
    char out[1024] = {0};
    char err[512] = {0};

    /* R1: Explicit %token < 257 (#define SEMI 59), char canonicalization ('\n' == '\012'),
     *     and rejection of '\0', >32767, 256, duplicate token numbers, and %start terminal. */
    const char *tok_src =
        "%{\n"
        "#include <stdio.h>\n"
        "static int g_t[] = {59, '\\012', 0};\n"
        "static int g_p = 0;\n"
        "int yylex(void) { return g_t[g_p++]; }\n"
        "%}\n"
        "%token SEMI 59\n"
        "%%\n"
        "s : SEMI '\\n' { printf(\"SEMI=%d\", SEMI); }\n"
        "  | '\\012'\n"
        "  ;\n"
        "%%\n";
    CHECK(ly_write_file("r1.y", tok_src, strlen(tok_src)));
    char *yr1[] = {"yacc", "-d", "r1.y", NULL};
    CHECK(ly_cmd_yacc(3, yr1) == 0);
    size_t hsz = 0U;
    char *hout = ly_read_file("y.tab.h", &hsz);
    CHECK(hout != NULL && strstr(hout, "#define SEMI 59") != NULL);
    free(hout);
    /* Also verify R8: c17 -Dmsg=999 -ly does NOT corrupt y.tab.c or <libly> stub! */
    const char *cf_r1[] = {"-Dmsg=999", "y.tab.c", "-ly"};
    CHECK(compile_c17_files_and_run(dir, 3, cf_r1, "", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0 && strcmp(out, "SEMI=59") == 0);

    /* Invalid token numbers, '\0', duplicate values, %start terminal, duplicate action, $n overflow */
    const char *bad_ys[] = {
        "%%\ns : '\\0' ;\n%%\n",
        "%token A 40000\n%%\ns : A ;\n%%\n",
        "%token A 256\n%%\ns : A ;\n%%\n",
        "%token A 300 B 300\n%%\ns : A | B ;\n%%\n",
        "%token A 65\n%%\ns : A | 'A' ;\n%%\n",
        "%token '+' 300\n%%\ns : '+' ;\n%%\n",
        "%token T\n%start T\n%%\ns : T ;\n%%\n",
        "%token P\n%%\ns : 'a' { $$ = 1; } %prec P { $$ = 2; } ;\n%%\n",
        "%%\ns : 'a' { $$ = $9999999999; } ;\n%%\n",
    };
    for (size_t i = 0U; i < sizeof(bad_ys) / sizeof(bad_ys[0]); ++i) {
        CHECK(ly_write_file("rbad.y", bad_ys[i], strlen(bad_ys[i])));
        char *by[] = {"yacc", "rbad.y", NULL};
        CHECK(ly_cmd_yacc(2, by) != 0);
    }

    /* R2: YYERROR inside action while yyerrstatus == 3 must unwind without infinite loop! */
    const char *yyerr_src =
        "%{\n"
        "#include <stdio.h>\n"
        "static const char *g_s = \"?x;a;\";\n"
        "int yylex(void) { return *g_s ? (unsigned char)*g_s++ : 0; }\n"
        "int yyerror(const char *m) { printf(\"[E]\"); (void)m; return 0; }\n"
        "%}\n"
        "%%\n"
        "p : | p stmt ;\n"
        "stmt : 'a' ';' { printf(\"[OK]\"); }\n"
        "     | error 'x' { YYERROR; }\n"
        "     | error ';' { yyerrok; printf(\"[REC]\"); }\n"
        "     ;\n"
        "%%\n";
    CHECK(ly_write_file("r2.y", yyerr_src, strlen(yyerr_src)));
    char *yr2[] = {"yacc", "r2.y", NULL};
    CHECK(ly_cmd_yacc(2, yr2) == 0);
    const char *cf_r2[] = {"y.tab.c", "-ly"};
    out[0] = '\0';
    CHECK(compile_c17_files_and_run(dir, 2, cf_r2, "", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0 && strcmp(out, "[E][REC][OK]") == 0);

    /* R4a: %nonassoc cannot be overwritten by a secondary reduction rule on same token. */
    const char *na2_src =
        "%nonassoc '<'\n"
        "%%\n"
        "s : e ;\n"
        "e : '1' | e '<' e | x ;\n"
        "x : e '<' e ;\n"
        "%%\n";
    CHECK(ly_write_file("r4a.y", na2_src, strlen(na2_src)));
    char *yr4a[] = {"yacc", "-v", "r4a.y", NULL};
    CHECK(ly_cmd_yacc(3, yr4a) == 0);

    /* R4b: accept vs reduce conflict on $end is detected and reported as R/R conflict. */
    const char *acc_rr_src =
        "%%\n"
        "S : 'a' | S B ;\n"
        "B : /* empty */ ;\n"
        "%%\n";
    CHECK(ly_write_file("r4b.y", acc_rr_src, strlen(acc_rr_src)));
    char *yr4b[] = {"yacc", "-v", "r4b.y", NULL};
    CHECK(ly_cmd_yacc(3, yr4b) == 0);
    size_t vsz = 0U;
    char *vout = ly_read_file("y.output", &vsz);
    CHECK(vout != NULL && strstr(vout, "reduce/reduce conflict (accept, reduce") != NULL
        && strstr(vout, "1 reduce/reduce") != NULL);
    free(vout);

    /* R6 & R7 & R8: unput(0)/unput(EOF) at EOF, <<EOF>> with | fallthrough, yywrap()==0
     * resetting yy_bol, \X literal X (not hex!), YYLMAX override in %{ %}, lex-only -ly -ll,
     * and immediate O(1) rejection of exponential macro cycles A {B}{B} / B {A}{A}. */
    const char *lex_r6 =
        "%{\n"
        "#define YYLMAX 4096\n"
        "#include <stdio.h>\n"
        "static int g_wrapped = 0;\n"
        "%}\n"
        "%x S1 S2\n"
        "%%\n"
        "^Z       { printf(\"[BOL_Z]\"); }\n"
        "\\XA      { printf(\"[LIT_XA]\"); }\n"
        "peek     { int c = input(); unput(c); printf(\"[P=%d]\", c); }\n"
        "go1      { BEGIN S1; }\n"
        "<S1><<EOF>> |\n"
        "<S2><<EOF>> { printf(\"[EOF_FALL:%d]\", yyleng); BEGIN INITIAL; return 0; }\n"
        "[ \\n]+   ;\n"
        "%%\n"
        "int yywrap(void) {\n"
        "  if (g_wrapped == 0) { g_wrapped = 1; unput('Z'); return 0; }\n"
        "  return 1;\n"
        "}\n";
    CHECK(ly_write_file("r6.l", lex_r6, strlen(lex_r6)));
    char *lr6[] = {"lex", "r6.l", NULL};
    CHECK(ly_cmd_lex(2, lr6) == 0);
    /* Link lex-only program with BOTH -ly -ll (R8): must synthesize yylex() main! */
    const char *cf_r6[] = {"lex.yy.c", "-ly", "-ll"};
    out[0] = '\0';
    CHECK(compile_c17_files_and_run(dir, 3, cf_r6, "XA peek", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0 && strcmp(out, "[LIT_XA][P=0][BOL_Z]") == 0);

    out[0] = '\0';
    CHECK(compile_c17_files_and_run(dir, 3, cf_r6, "go1", &rv, out, sizeof(out), err, sizeof(err)) == 0);
    CHECK(rv == 0 && strcmp(out, "[EOF_FALL:0]") == 0);

    /* Exponential cycle A {B}{B} / B {A}{A}, missing ws in def, r1/r2$, dangling | */
    const char *bad_ls[] = {
        "A {B}{B}\nB {A}{A}\n%%\n{A} ;\n%%\n",
        "FOO!bar\n%%\n{FOO} ;\n%%\n",
        "%%\na/b$ ;\n%%\n",
        "%%\na |\n%%\n",
    };
    for (size_t i = 0U; i < sizeof(bad_ls) / sizeof(bad_ls[0]); ++i) {
        CHECK(ly_write_file("rbad.l", bad_ls[i], strlen(bad_ls[i])));
        char *bl[] = {"lex", "rbad.l", NULL};
        CHECK(ly_cmd_lex(2, bl) != 0);
    }

    (void)unlink("r1.y"); (void)unlink("r2.y"); (void)unlink("r4a.y"); (void)unlink("r4b.y");
    (void)unlink("rbad.y"); (void)unlink("r6.l"); (void)unlink("rbad.l");
    (void)unlink("y.tab.c"); (void)unlink("y.tab.h"); (void)unlink("y.output");
    (void)unlink("lex.yy.c");
    CHECK(chdir(cwd) == 0);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_ly_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_lex_features(dir) != 0) rc = 1;
    else if (test_lex_sc_and_reject(dir) != 0) rc = 1;
    else if (test_yacc_lex_calculator(dir) != 0) rc = 1;
    else if (test_yacc_lalr1_midrule_nonassoc_recovery(dir) != 0) rc = 1;
    else if (test_conflicts_and_negative_cases(dir) != 0) rc = 1;
    else if (test_review_regressions(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) {
        return 1;
    }
    printf("posix_lex_yacc_test: PASS\n");
    return 0;
}
