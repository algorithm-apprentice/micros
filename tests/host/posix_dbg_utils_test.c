#include "user/posix_dbg_utils/dbg_core.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (0)

static bool test_rv64_disas_and_next_pc(void)
{
    char buf[96];
    uint8_t b[4];
    struct dbg_regs regs;

    memset(&regs, 0, sizeof(regs));
    regs.a0 = 10U;
    regs.a1 = 10U;
    regs.s0 = 0U;
    regs.s1 = 5U;
    regs.ra = UINT64_C(0x40001020);
    regs.t0 = UINT64_C(0x40002001);

    /* 16-bit RVC instructions */
    dbg_w16(b, 0x0001U); /* c.nop */
    CHECK(dbg_rv64_disas(0x1000U, b, 2U, buf, sizeof(buf)) == 2U && strcmp(buf, "c.nop") == 0);
    CHECK(dbg_rv64_next_pc(0x1000U, b, 2U, &regs) == 0x1002U);

    dbg_w16(b, 0x9002U); /* c.ebreak */
    CHECK(dbg_rv64_disas(0x1000U, b, 2U, buf, sizeof(buf)) == 2U && strcmp(buf, "c.ebreak") == 0);

    dbg_w16(b, 0x8082U); /* c.jr ra (ret) */
    CHECK(dbg_rv64_disas(0x1000U, b, 2U, buf, sizeof(buf)) == 2U && strcmp(buf, "c.jr ra") == 0);
    CHECK(dbg_rv64_next_pc(0x1000U, b, 2U, &regs) == UINT64_C(0x40001020));

    dbg_w16(b, 0xa011U); /* c.j +4 */
    CHECK(dbg_rv64_disas(0x1000U, b, 2U, buf, sizeof(buf)) == 2U && strstr(buf, "c.j 0x1004") != NULL);
    CHECK(dbg_rv64_next_pc(0x1000U, b, 2U, &regs) == 0x1004U);

    dbg_w16(b, 0xc011U); /* c.beqz s0, +4 (s0 == 0 -> taken!) */
    CHECK(dbg_rv64_disas(0x1000U, b, 2U, buf, sizeof(buf)) == 2U && strstr(buf, "c.beqz s0, 0x1004") != NULL);
    CHECK(dbg_rv64_next_pc(0x1000U, b, 2U, &regs) == 0x1004U);

    dbg_w16(b, 0xe091U); /* c.bnez s1, +4 (s1 == 5 -> taken!) */
    CHECK(dbg_rv64_disas(0x1000U, b, 2U, buf, sizeof(buf)) == 2U && strstr(buf, "c.bnez s1, 0x1004") != NULL);
    CHECK(dbg_rv64_next_pc(0x1000U, b, 2U, &regs) == 0x1004U);

    regs.s1 = 0U;
    CHECK(dbg_rv64_next_pc(0x1000U, b, 2U, &regs) == 0x1002U);

    /* 32-bit RV64IMAC + Zicsr instructions */
    dbg_w32(b, 0x00000013U); /* nop */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strcmp(buf, "nop") == 0);
    CHECK(dbg_rv64_next_pc(0x2000U, b, 4U, &regs) == 0x2004U);

    dbg_w32(b, 0x00008067U); /* ret */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strcmp(buf, "ret") == 0);
    CHECK(dbg_rv64_next_pc(0x2000U, b, 4U, &regs) == UINT64_C(0x40001020));

    dbg_w32(b, 0x00428067U); /* jalr zero, 4(t0) -> (0x40002001 + 4) & ~1 = 0x40002004 */
    CHECK(dbg_rv64_next_pc(0x2000U, b, 4U, &regs) == UINT64_C(0x40002004));

    dbg_w32(b, 0x00b50463U); /* beq a0, a1, +8 (10 == 10 -> taken) */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strstr(buf, "beq a0, a1, 0x2008") != NULL);
    CHECK(dbg_rv64_next_pc(0x2000U, b, 4U, &regs) == 0x2008U);

    regs.a1 = 11U;
    CHECK(dbg_rv64_next_pc(0x2000U, b, 4U, &regs) == 0x2004U);

    dbg_w32(b, 0x008000efU); /* jal ra, +8 */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strstr(buf, "jal ra, 0x2008") != NULL);
    CHECK(dbg_rv64_next_pc(0x2000U, b, 4U, &regs) == 0x2008U);

    dbg_w32(b, 0x02b50533U); /* mul a0, a0, a1 */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strcmp(buf, "mul a0, a0, a1") == 0);

    dbg_w32(b, 0x06b5252fU); /* amoadd.w.aqrl a0, a1, (a0) */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U
          && strcmp(buf, "amoadd.w.aqrl a0, a1, (a0)") == 0);

    dbg_w32(b, 0x0000100fU); /* fence.i */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strcmp(buf, "fence.i") == 0);

    dbg_w32(b, 0x00000073U); /* ecall */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strcmp(buf, "ecall") == 0);

    dbg_w32(b, 0x00100073U); /* ebreak */
    CHECK(dbg_rv64_disas(0x2000U, b, 4U, buf, sizeof(buf)) == 4U && strcmp(buf, "ebreak") == 0);

    /* Register name setter/getter */
    CHECK(dbg_regs_set_by_name(&regs, "$a2", UINT64_C(0x1234)) && regs.a2 == UINT64_C(0x1234));
    CHECK(dbg_regs_set_by_name(&regs, "pc", UINT64_C(0x40000100)) && regs.sepc == UINT64_C(0x40000100));
    uint64_t gv = 0U;
    CHECK(dbg_regs_get_by_name(&regs, "$fp", &gv) && gv == regs.s0);
    CHECK(!dbg_regs_set_by_name(&regs, "$zero", 1U));
    return true;
}

/* Build a valid minimal RISC-V64 ELF64 executable with .text, .symtab, .strtab, .shstrtab */
static bool write_synthetic_elf_and_core(const char *elf_path, const char *core_path)
{
    uint8_t img[1024];

    memset(img, 0, sizeof(img));
    /* Layout:
     * 0x000..0x03f: Ehdr (64B)
     * 0x040..0x077: Phdr[0] PT_LOAD R+X vaddr=0x40001000 off=0x080 size=0x20
     * 0x080..0x09f: .text (32B):
     *   0x40001000 <caller_fn>: addi a0, a0, 1; jal ra, leaf_fn (+8 -> 0x4000100c); ret
     *   0x4000100c <leaf_fn>:   addi a0, a0, 2; ret; nop; nop
     * 0x0a0..0x0e7: .symtab (3 * 24 = 72B): NULL, caller_fn, leaf_fn
     * 0x0f0..0x10f: .strtab ("\0caller_fn\0leaf_fn\0")
     * 0x110..0x13f: .shstrtab ("\0.text\0.symtab\0.strtab\0.shstrtab\0")
     * 0x140..0x27f: 5 Shdrs (5 * 64 = 320B)
     */
    img[0] = 0x7f; img[1] = 'E'; img[2] = 'L'; img[3] = 'F';
    img[4] = 2; img[5] = 1; img[6] = 1;
    dbg_w16(img + 16, DBG_ET_EXEC);
    dbg_w16(img + 18, DBG_EM_RISCV);
    dbg_w32(img + 20, 1);
    dbg_w64(img + 24, UINT64_C(0x40001000)); /* e_entry */
    dbg_w64(img + 32, 0x40U);  /* e_phoff */
    dbg_w64(img + 40, 0x140U); /* e_shoff */
    dbg_w16(img + 52, 64);
    dbg_w16(img + 54, 56);
    dbg_w16(img + 56, 1);
    dbg_w16(img + 58, 64);
    dbg_w16(img + 60, 5);
    dbg_w16(img + 62, 4);

    /* Phdr[0] */
    dbg_w32(img + 0x40, DBG_PT_LOAD);
    dbg_w32(img + 0x44, DBG_PF_R | DBG_PF_X);
    dbg_w64(img + 0x48, 0x80U);
    dbg_w64(img + 0x50, UINT64_C(0x40001000));
    dbg_w64(img + 0x58, UINT64_C(0x40001000));
    dbg_w64(img + 0x60, 0x20U);
    dbg_w64(img + 0x68, 0x20U);
    dbg_w64(img + 0x70, 0x1000U);

    /* .text at 0x80 */
    dbg_w32(img + 0x80, 0x00150513U); /* addi a0, a0, 1 */
    dbg_w32(img + 0x84, 0x008000efU); /* jal ra, +8 (0x4000100c) */
    dbg_w32(img + 0x88, 0x00008067U); /* ret */
    dbg_w32(img + 0x8c, 0x00250513U); /* leaf_fn: addi a0, a0, 2 */
    dbg_w32(img + 0x90, 0x00008067U); /* ret */
    dbg_w32(img + 0x94, 0x00000013U); /* nop */

    /* .strtab at 0xf0 */
    static const char strtab[] = "\0caller_fn\0leaf_fn\0";
    memcpy(img + 0xf0, strtab, sizeof(strtab));

    /* .symtab at 0xa0 */
    /* sym[1]: caller_fn */
    dbg_w32(img + 0xa0 + 24, 1U);
    img[0xa0 + 24 + 4] = (1U << 4) | 2U; /* GLOBAL FUNC */
    dbg_w16(img + 0xa0 + 24 + 6, 1U);
    dbg_w64(img + 0xa0 + 24 + 8, UINT64_C(0x40001000));
    dbg_w64(img + 0xa0 + 24 + 16, 12U);
    /* sym[2]: leaf_fn */
    dbg_w32(img + 0xa0 + 48, 11U);
    img[0xa0 + 48 + 4] = (1U << 4) | 2U;
    dbg_w16(img + 0xa0 + 48 + 6, 1U);
    dbg_w64(img + 0xa0 + 48 + 8, UINT64_C(0x4000100c));
    dbg_w64(img + 0xa0 + 48 + 16, 8U);

    /* .shstrtab at 0x110 */
    static const char shstrtab[] = "\0.text\0.symtab\0.strtab\0.shstrtab\0";
    memcpy(img + 0x110, shstrtab, sizeof(shstrtab));

    /* Shdrs at 0x140 */
    /* [1] .text */
    uint8_t *s1 = img + 0x140 + 64;
    dbg_w32(s1 + 0, 1U); dbg_w32(s1 + 4, DBG_SHT_PROGBITS);
    dbg_w64(s1 + 8, DBG_SHF_ALLOC | DBG_SHF_EXECINSTR);
    dbg_w64(s1 + 16, UINT64_C(0x40001000)); dbg_w64(s1 + 24, 0x80U); dbg_w64(s1 + 32, 0x18U);
    /* [2] .symtab */
    uint8_t *s2 = img + 0x140 + 128;
    dbg_w32(s2 + 0, 7U); dbg_w32(s2 + 4, DBG_SHT_SYMTAB);
    dbg_w64(s2 + 24, 0xa0U); dbg_w64(s2 + 32, 72U); dbg_w32(s2 + 40, 3U); dbg_w64(s2 + 56, 24U);
    /* [3] .strtab */
    uint8_t *s3 = img + 0x140 + 192;
    dbg_w32(s3 + 0, 15U); dbg_w32(s3 + 4, DBG_SHT_STRTAB);
    dbg_w64(s3 + 24, 0xf0U); dbg_w64(s3 + 32, sizeof(strtab));
    /* [4] .shstrtab */
    uint8_t *s4 = img + 0x140 + 256;
    dbg_w32(s4 + 0, 23U); dbg_w32(s4 + 4, DBG_SHT_STRTAB);
    dbg_w64(s4 + 24, 0x110U); dbg_w64(s4 + 32, sizeof(shstrtab));

    FILE *f = fopen(elf_path, "wb");
    if (f == NULL || fwrite(img, 1U, 0x280U, f) != 0x280U || fclose(f) != 0) {
        return false;
    }

    /* Build matching micros ELF64 ET_CORE with NT_PRSTATUS + PT_LOAD stack! */
    uint8_t core[640];
    struct dbg_regs cregs;

    memset(core, 0, sizeof(core));
    memset(&cregs, 0, sizeof(cregs));
    cregs.sepc = UINT64_C(0x4000100c); /* crashed in leaf_fn */
    cregs.ra = UINT64_C(0x40001008);   /* return inside caller_fn */
    cregs.sp = UINT64_C(0x7fffff00);
    cregs.s0 = UINT64_C(0x7fffff20);   /* fp pointing to [saved_fp=0, saved_ra=0x40001008] */
    cregs.a0 = UINT64_C(0x2a);

    core[0] = 0x7f; core[1] = 'E'; core[2] = 'L'; core[3] = 'F';
    core[4] = 2; core[5] = 1; core[6] = 1;
    dbg_w16(core + 16, DBG_ET_CORE);
    dbg_w16(core + 18, DBG_EM_RISCV);
    dbg_w32(core + 20, 1);
    dbg_w64(core + 32, 64U);
    dbg_w16(core + 52, 64);
    dbg_w16(core + 54, 56);
    dbg_w16(core + 56, 2);

    /* Phdr[0]: PT_NOTE at 176, size 340 */
    dbg_w32(core + 64, DBG_PT_NOTE);
    dbg_w64(core + 64 + 8, 176U);
    dbg_w64(core + 64 + 32, 340U);
    dbg_w64(core + 64 + 48, 4U);

    /* Phdr[1]: PT_LOAD stack at 520, vaddr 0x7fffff00, size 64 */
    dbg_w32(core + 120, DBG_PT_LOAD);
    dbg_w32(core + 120 + 4, DBG_PF_R | DBG_PF_W);
    dbg_w64(core + 120 + 8, 520U);
    dbg_w64(core + 120 + 16, UINT64_C(0x7fffff00));
    dbg_w64(core + 120 + 32, 64U);
    dbg_w64(core + 120 + 40, 64U);
    dbg_w64(core + 120 + 48, 8U);

    /* NT_PRSTATUS note at 176 */
    dbg_w32(core + 176, 5U);
    dbg_w32(core + 180, 320U);
    dbg_w32(core + 184, DBG_NT_PRSTATUS);
    memcpy(core + 188, "CORE", 4U);
    uint8_t *desc = core + 196;
    dbg_w32(desc + 0, 1U);   /* version */
    dbg_w32(desc + 4, 11U);  /* SIGSEGV */
    dbg_w64(desc + 8, 77U);  /* pid */
    memcpy(desc + 56, &cregs, sizeof(cregs));

    /* Stack contents at 520 (vaddr 0x7fffff00):
     * 0x7fffff00: 0xdeadbeef11223344
     * 0x7fffff10 (fp-16): saved_fp = 0
     * 0x7fffff18 (fp-8):  saved_ra = 0x40001008 (caller_fn + 8 -> call_pc = caller_fn + 4)
     */
    dbg_w64(core + 520 + 0, UINT64_C(0xdeadbeef11223344));
    dbg_w64(core + 520 + 16, 0U);
    dbg_w64(core + 520 + 24, UINT64_C(0x40001008));

    f = fopen(core_path, "wb");
    if (f == NULL || fwrite(core, 1U, 584U, f) != 584U || fclose(f) != 0) {
        return false;
    }
    return true;
}

static bool test_readelf_objdump_and_core_mdb(void)
{
    char elf_path[128];
    char core_path[128];
    char out_path[128];

    (void)snprintf(elf_path, sizeof(elf_path), "/tmp/micros_dbg_%ld.elf", (long)getpid());
    (void)snprintf(core_path, sizeof(core_path), "/tmp/micros_dbg_%ld.core", (long)getpid());
    (void)snprintf(out_path, sizeof(out_path), "/tmp/micros_dbg_%ld.out", (long)getpid());
    CHECK(write_synthetic_elf_and_core(elf_path, core_path));

    /* Capture stdout of readelf -a on both elf and core */
    int saved_out = dup(STDOUT_FILENO);
    int fd = open(out_path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    CHECK(saved_out >= 0 && fd >= 0 && dup2(fd, STDOUT_FILENO) >= 0);
    close(fd);
    {
        char *argv1[] = {"readelf", "-a", elf_path, NULL};
        char *argv2[] = {"readelf", "-h", "-n", core_path, NULL};
        char *argv3[] = {"objdump", "-d", "-f", "-h", "-t", elf_path, NULL};

        CHECK(dbg_cmd_readelf(3, argv1) == 0);
        CHECK(dbg_cmd_readelf(4, argv2) == 0);
        CHECK(dbg_cmd_objdump(6, argv3) == 0);
        fflush(stdout);
    }
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    size_t olen = 0U;
    uint8_t *obuf = dbg_read_file(out_path, &olen);
    CHECK(obuf != NULL && olen > 0U);
    char *text = (char *)malloc(olen + 1U);
    CHECK(text != NULL);
    memcpy(text, obuf, olen);
    text[olen] = '\0';
    free(obuf);

    CHECK(strstr(text, "Machine:                           RISC-V") != NULL);
    CHECK(strstr(text, "EXEC (Executable file)") != NULL);
    CHECK(strstr(text, "CORE (Core file)") != NULL);
    CHECK(strstr(text, "PRSTATUS: pid=77 signal=11") != NULL);
    CHECK(strstr(text, "<caller_fn>:") != NULL);
    CHECK(strstr(text, "<leaf_fn>:") != NULL);
    CHECK(strstr(text, "addi a0, a0, 2") != NULL);
    free(text);

    /* Post-mortem mdb on synthetic ELF + ET_CORE! */
    FILE *mout = fopen(out_path, "wb+");
    CHECK(mout != NULL);
    {
        char *margv[] = {
            "mdb", "-b",
            "-ex", "regs",
            "-ex", "bt",
            "-ex", "disas leaf_fn 2",
            "-ex", "x/1xg $sp",
            elf_path, core_path, NULL
        };
        CHECK(dbg_mdb_run(NULL, 12, margv, stdin, mout) == 0);
    }
    rewind(mout);
    char mbuf[2048];
    size_t mn = fread(mbuf, 1U, sizeof(mbuf) - 1U, mout);
    mbuf[mn] = '\0';
    fclose(mout);

    CHECK(strstr(mbuf, "Core dump loaded: pid=77 signal=11") != NULL);
    CHECK(strstr(mbuf, "#0  0x000000004000100c <leaf_fn>") != NULL);
    CHECK(strstr(mbuf, "#1  0x0000000040001004 <caller_fn+0x4>") != NULL);
    CHECK(strstr(mbuf, "=> 0x000000004000100c:\taddi a0, a0, 2") != NULL);
    CHECK(strstr(mbuf, "0xdeadbeef11223344") != NULL);

    unlink(elf_path);
    unlink(core_path);
    unlink(out_path);
    return true;
}

/* Mock strace target simulating GRANT_CREATE -> VFS:OPEN -> VFS:WRITE -> PM:FORK -> VM:MMAP -> EXIT */
struct mock_strace_ctx {
    int step;
    unsigned long cur_ev;
    struct dbg_regs regs;
    uint8_t mem[4096];
    uint64_t mem_base;
    bool detached;
    bool inject_kill_sigtrap;
    int forwarded_sig;
};

static int ms_getregs(void *c, pid_t pid, struct dbg_regs *r)
{
    struct mock_strace_ctx *m = (struct mock_strace_ctx *)c;
    (void)pid;
    *r = m->regs;
    return 0;
}

static int ms_peek(void *c, pid_t pid, uint64_t addr, uint64_t *out, bool text)
{
    struct mock_strace_ctx *m = (struct mock_strace_ctx *)c;
    (void)pid; (void)text;
    if (addr < m->mem_base || addr + 8U > m->mem_base + sizeof(m->mem)) {
        return -1;
    }
    *out = dbg_r64(m->mem + (addr - m->mem_base));
    return 0;
}

static int ms_setoptions(void *c, pid_t pid, unsigned long opts)
{
    (void)c; (void)pid; (void)opts;
    return 0;
}

static int ms_geteventmsg(void *c, pid_t pid, unsigned long *ev)
{
    struct mock_strace_ctx *m = (struct mock_strace_ctx *)c;
    (void)pid;
    *ev = m->cur_ev;
    return 0;
}

static int ms_cont(void *c, pid_t pid, int sig, bool sc)
{
    struct mock_strace_ctx *m = (struct mock_strace_ctx *)c;
    (void)pid; (void)sc;
    if (sig != 0) {
        m->forwarded_sig = sig;
    }
    return 0;
}

static int ms_attach(void *c, pid_t pid) { (void)c; (void)pid; return 0; }
static int ms_detach(void *c, pid_t pid, int sig)
{
    ((struct mock_strace_ctx *)c)->detached = true;
    (void)pid; (void)sig;
    return 0;
}
static pid_t ms_spawn(void *c, char *const argv[]) { (void)c; (void)argv; return 55; }

static pid_t ms_wait(void *c, pid_t pid, int *ws)
{
    struct mock_strace_ctx *m = (struct mock_strace_ctx *)c;
    uint64_t msg_va = m->mem_base + 0x100U;
    uint64_t path_va = m->mem_base + 0x200U;
    uint64_t wr_va = m->mem_base + 0x300U;
    uint8_t *msg = m->mem + 0x100U;

    switch (m->step++) {
    case 0: /* Initial exec SIGTRAP */
        m->cur_ev = 0U;
        *ws = (SIGTRAP << 8) | 0x7f;
        return pid;
    case 1: /* GRANT_CREATE entry for "/etc/motd" */
        memcpy(m->mem + 0x200U, "/etc/motd", 10U);
        m->regs.a7 = 7U; m->regs.a0 = 5U; m->regs.a1 = path_va; m->regs.a2 = 10U; m->regs.a3 = 1U;
        m->cur_ev = 1U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 2: /* GRANT_CREATE exit -> grant token 9 */
        m->regs.a0 = 9U;
        m->cur_ev = 2U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 3: /* CALL VFS:OPEN entry */
        memset(msg, 0, 64U);
        dbg_w32(msg + 4U, 0x00040001U);
        dbg_w32(msg + 16U + 8U, 9U);
        dbg_w32(msg + 16U + 12U, 10U);
        dbg_w32(msg + 16U + 24U, 1U);
        m->regs.a7 = 3U; m->regs.a0 = 5U; m->regs.a1 = msg_va;
        m->cur_ev = 1U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 4: /* CALL VFS:OPEN exit -> fd 3 */
        dbg_w32(msg + 16U + 8U, 0U);
        dbg_w32(msg + 16U + 16U, 3U);
        m->regs.a0 = 0U;
        m->cur_ev = 2U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 5: /* GRANT_CREATE entry for "hi\n" */
        memcpy(m->mem + 0x300U, "hi\n", 3U);
        m->regs.a7 = 7U; m->regs.a0 = 5U; m->regs.a1 = wr_va; m->regs.a2 = 3U; m->regs.a3 = 1U;
        m->cur_ev = 1U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 6: /* GRANT_CREATE exit -> grant token 12 */
        m->regs.a0 = 12U;
        m->cur_ev = 2U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 7: /* CALL VFS:WRITE entry */
        memset(msg, 0, 64U);
        dbg_w32(msg + 4U, 0x00040004U);
        dbg_w32(msg + 16U + 8U, 1U);
        dbg_w32(msg + 16U + 12U, 12U);
        dbg_w32(msg + 16U + 24U, 3U);
        m->regs.a7 = 3U; m->regs.a0 = 5U; m->regs.a1 = msg_va;
        m->cur_ev = 1U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 8: /* CALL VFS:WRITE exit -> 3 bytes */
        dbg_w32(msg + 16U + 8U, 0U);
        dbg_w64(msg + 16U + 24U, 3U);
        m->regs.a0 = 0U;
        m->cur_ev = 2U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 9: /* CALL VM:MMAP entry */
        memset(msg, 0, 64U);
        dbg_w32(msg + 4U, 0x00050010U);
        dbg_w64(msg + 16U + 16U, 4096U);
        dbg_w32(msg + 16U + 24U, 3U);
        dbg_w32(msg + 16U + 28U, 3U);
        m->regs.a7 = 3U; m->regs.a0 = 2U; m->regs.a1 = msg_va;
        m->cur_ev = 1U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    case 10: /* CALL VM:MMAP exit -> 0x40200000 */
        dbg_w32(msg + 16U + 8U, 0U);
        dbg_w64(msg + 16U + 16U, UINT64_C(0x40200000));
        m->regs.a0 = 0U;
        m->cur_ev = 2U;
        *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
        return pid;
    default:
        if (m->inject_kill_sigtrap) {
            int sub = m->step - 12;

            if (sub == 0) { /* PM:KILL entry (raise(SIGTRAP)) */
                memset(msg, 0, 64U);
                dbg_w32(msg + 4U, 0x00010008U); /* PM:KILL */
                dbg_w32(msg + 16U + 4U, SIGTRAP);
                dbg_w64(msg + 16U + 8U, 55U);
                m->regs.a7 = 3U; m->regs.a0 = 1U; m->regs.a1 = msg_va;
                m->cur_ev = 1U;
                *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
                return pid;
            }
            if (sub == 1) { /* Non-exec SIGTRAP signal delivery while inside PM:KILL! */
                m->cur_ev = 0U;
                *ws = (SIGTRAP << 8) | 0x7f;
                return pid;
            }
            if (sub == 2) { /* PM:KILL exit */
                memset(msg, 0, 64U);
                m->regs.a0 = 0U;
                m->cur_ev = 2U;
                *ws = ((SIGTRAP | 0x80) << 8) | 0x7f;
                return pid;
            }
        }
        *ws = 0; /* WIFEXITED status 0 */
        return pid;
    }
}

static bool test_strace_engine(void)
{
    struct mock_strace_ctx ctx;
    struct dbg_target_ops ops = {
        .ctx = &ctx,
        .getregs = ms_getregs,
        .peek = ms_peek,
        .cont = ms_cont,
        .attach = ms_attach,
        .detach = ms_detach,
        .setoptions = ms_setoptions,
        .geteventmsg = ms_geteventmsg,
        .wait_stop = ms_wait,
        .spawn_traced = ms_spawn,
    };
    char out_path[128];

    (void)snprintf(out_path, sizeof(out_path), "/tmp/micros_strace_%ld.out", (long)getpid());

    /* 1. Full decoded trace with grant-cached strings */
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem_base = UINT64_C(0x40008000);
    FILE *f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *argv[] = {"strace", "/bin/echo", "hi", NULL};
        CHECK(dbg_strace_run(&ops, 3, argv, f) == 0);
    }
    rewind(f);
    char buf[2048];
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "VFS:OPEN(\"/etc/motd\", flags=0x1, mode=00) = 3") != NULL);
    CHECK(strstr(buf, "VFS:WRITE(fd=1, \"hi\\n\", 3) = 3") != NULL);
    CHECK(strstr(buf, "VM:MMAP(addr=0x0, len=4096, prot=0x3, flags=0x3) = 0x40200000") != NULL);
    CHECK(strstr(buf, "+++ exited with 0 +++") != NULL);

    /* 2. Filtered -e write + -c summary */
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem_base = UINT64_C(0x40008000);
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *argv[] = {"strace", "-c", "-e", "write", "/bin/echo", "hi", NULL};
        CHECK(dbg_strace_run(&ops, 6, argv, f) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "VFS:WRITE") != NULL);
    CHECK(strstr(buf, "VFS:OPEN") == NULL);
    CHECK(strstr(buf, "total") != NULL);

    /* 3. Attach -p 55 -n 2 cleanly detaches */
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem_base = UINT64_C(0x40008000);
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *argv[] = {"strace", "-p", "55", "-n", "2", NULL};
        CHECK(dbg_strace_run(&ops, 5, argv, f) == 0);
    }
    fclose(f);
    CHECK(ctx.detached);

    /* 4. Non-exec SIGTRAP inside PM:KILL (raise(SIGTRAP)) is forwarded, not mistaken for PM:EXEC! */
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem_base = UINT64_C(0x40008000);
    ctx.inject_kill_sigtrap = true;
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *argv[] = {"strace", "/bin/echo", "hi", NULL};
        CHECK(dbg_strace_run(&ops, 3, argv, f) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(ctx.forwarded_sig == SIGTRAP);
    CHECK(strstr(buf, "--- signal 5 ---") != NULL);
    CHECK(strstr(buf, "PM:KILL(target=55, sig=5) = 0") != NULL);

    unlink(out_path);
    return true;
}

/* Mock live RISC-V64 CPU for mdb breakpoint + single-step + set $reg + del + continue! */
struct mock_mdb_ctx {
    struct dbg_regs regs;
    uint8_t text[64];
    uint64_t text_base;
    bool running;
    bool first_stop;
    uint32_t text_pokes;
};

static int mm_getregs(void *c, pid_t pid, struct dbg_regs *r)
{
    (void)pid;
    *r = ((struct mock_mdb_ctx *)c)->regs;
    return 0;
}

static int mm_setregs(void *c, pid_t pid, const struct dbg_regs *r)
{
    (void)pid;
    ((struct mock_mdb_ctx *)c)->regs = *r;
    return 0;
}

static int mm_peek(void *c, pid_t pid, uint64_t addr, uint64_t *out, bool text)
{
    struct mock_mdb_ctx *m = (struct mock_mdb_ctx *)c;
    (void)pid; (void)text;
    if (addr < m->text_base || addr + 8U > m->text_base + sizeof(m->text)) {
        return -1;
    }
    *out = dbg_r64(m->text + (addr - m->text_base));
    return 0;
}

static int mm_poke(void *c, pid_t pid, uint64_t addr, uint64_t word, bool text)
{
    struct mock_mdb_ctx *m = (struct mock_mdb_ctx *)c;
    (void)pid;
    if (addr < m->text_base || addr + 8U > m->text_base + sizeof(m->text)) {
        return -1;
    }
    if (text) {
        ++m->text_pokes;
    }
    dbg_w64(m->text + (addr - m->text_base), word);
    return 0;
}

static pid_t mm_spawn(void *c, char *const argv[])
{
    struct mock_mdb_ctx *m = (struct mock_mdb_ctx *)c;
    (void)argv;
    m->running = true;
    m->first_stop = true;
    m->regs.sepc = UINT64_C(0x40001000);
    m->regs.a0 = 10U;
    return 88;
}

static int mm_cont(void *c, pid_t pid, int sig, bool sc)
{
    (void)c; (void)pid; (void)sig; (void)sc;
    return 0;
}

static int mm_kill(void *c, pid_t pid)
{
    ((struct mock_mdb_ctx *)c)->running = false;
    (void)pid;
    return 0;
}

static pid_t mm_wait(void *c, pid_t pid, int *ws)
{
    struct mock_mdb_ctx *m = (struct mock_mdb_ctx *)c;

    if (!m->running) {
        *ws = 0;
        return pid;
    }
    if (m->first_stop) {
        m->first_stop = false;
        *ws = (SIGTRAP << 8) | 0x7f;
        return pid;
    }
    /* Mini RV64 interpreter executing until c.ebreak (0x9002) or end of text! */
    for (int steps = 0; steps < 32; ++steps) {
        uint64_t off = m->regs.sepc - m->text_base;

        if (off >= 24U) {
            m->running = false;
            *ws = ((int)(m->regs.a0 & 0xffU)) << 8;
            return pid;
        }
        uint16_t lo = dbg_r16(m->text + off);

        if (lo == 0x9002U) {
            *ws = (SIGTRAP << 8) | 0x7f;
            return pid;
        }
        uint32_t insn = dbg_r32(m->text + off);

        if (insn == 0x00150513U) { /* addi a0, a0, 1 */
            m->regs.a0 += 1U;
            m->regs.sepc += 4U;
        } else if (insn == 0x008000efU) { /* jal ra, +8 */
            m->regs.ra = m->regs.sepc + 4U;
            m->regs.sepc += 8U;
        } else if (insn == 0x00250513U) { /* addi a0, a0, 2 */
            m->regs.a0 += 2U;
            m->regs.sepc += 4U;
        } else if (insn == 0x00008067U) { /* ret */
            if (m->regs.ra == 0U) {
                m->running = false;
                *ws = ((int)(m->regs.a0 & 0xffU)) << 8;
                return pid;
            }
            m->regs.sepc = m->regs.ra;
            m->regs.ra = 0U;
        } else if (insn == 0x00002503U) { /* lw a0, 0(zero) -> SIGSEGV */
            *ws = (SIGSEGV << 8) | 0x7f;
            return pid;
        } else {
            m->regs.sepc += 4U;
        }
    }
    *ws = 0;
    return pid;
}

static bool test_mdb_live_breakpoints_and_singlestep(void)
{
    char elf_path[128];
    char core_path[128];
    char out_path[128];

    (void)snprintf(elf_path, sizeof(elf_path), "/tmp/micros_mdb_%ld.elf", (long)getpid());
    (void)snprintf(core_path, sizeof(core_path), "/tmp/micros_mdb_%ld.core", (long)getpid());
    (void)snprintf(out_path, sizeof(out_path), "/tmp/micros_mdb_%ld.out", (long)getpid());
    CHECK(write_synthetic_elf_and_core(elf_path, core_path));

    struct mock_mdb_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.text_base = UINT64_C(0x40001000);
    dbg_w32(ctx.text + 0x00, 0x00150513U); /* caller_fn: addi a0, a0, 1 */
    dbg_w32(ctx.text + 0x04, 0x008000efU); /* jal ra, leaf_fn */
    dbg_w32(ctx.text + 0x08, 0x00008067U); /* ret */
    dbg_w32(ctx.text + 0x0c, 0x00250513U); /* leaf_fn: addi a0, a0, 2 */
    dbg_w32(ctx.text + 0x10, 0x00008067U); /* ret */
    dbg_w32(ctx.text + 0x14, 0x00000013U); /* nop */

    struct dbg_target_ops ops = {
        .ctx = &ctx,
        .getregs = mm_getregs,
        .setregs = mm_setregs,
        .peek = mm_peek,
        .poke = mm_poke,
        .cont = mm_cont,
        .kill_target = mm_kill,
        .wait_stop = mm_wait,
        .spawn_traced = mm_spawn,
    };

    FILE *f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *argv[] = {
            "mdb", "-b",
            "-ex", "b leaf_fn",
            "-ex", "run",
            "-ex", "regs",
            "-ex", "set $a0 = 40",
            "-ex", "si",
            "-ex", "del 1",
            "-ex", "c",
            elf_path, NULL
        };
        CHECK(dbg_mdb_run(&ops, 17, argv, stdin, f) == 0);
    }
    rewind(f);
    char buf[2048];
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);

    CHECK(ctx.text_pokes >= 4U);
    CHECK(strstr(buf, "Breakpoint 1 hit at 0x000000004000100c <leaf_fn>") != NULL);
    CHECK(strstr(buf, "Stopped (signal 5) at 0x0000000040001010 <leaf_fn+0x4>: ret") != NULL);
    CHECK(strstr(buf, "Deleted breakpoint 1") != NULL);
    /* After set $a0=40 + leaf_fn addi +2 -> exits with status 42! */
    CHECK(strstr(buf, "Process 88 exited with status 42") != NULL);
    /* Original instruction bytes restored cleanly! */
    CHECK(dbg_r32(ctx.text + 0x0c) == 0x00250513U);

    /* Regression: continuing past a breakpoint whose instruction raises SIGSEGV must report
     * SIGSEGV and stop rather than swallowing the signal and looping. */
    memset(&ctx, 0, sizeof(ctx));
    ctx.text_base = UINT64_C(0x40001000);
    dbg_w32(ctx.text + 0x00, 0x00150513U); /* caller_fn */
    dbg_w32(ctx.text + 0x04, 0x008000efU); /* jal ra, leaf_fn */
    dbg_w32(ctx.text + 0x08, 0x00008067U); /* ret */
    dbg_w32(ctx.text + 0x0c, 0x00002503U); /* leaf_fn: lw a0, 0(zero) -> SIGSEGV in mock CPU */
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *argv[] = {
            "mdb", "-b",
            "-ex", "b leaf_fn",
            "-ex", "run",
            "-ex", "c",
            "-ex", "kill",
            elf_path, NULL
        };
        CHECK(dbg_mdb_run(&ops, 11, argv, stdin, f) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "Breakpoint 1 hit at 0x000000004000100c <leaf_fn>") != NULL);
    CHECK(strstr(buf, "Stopped (signal 11) at 0x000000004000100c <leaf_fn>") != NULL);

    unlink(elf_path);
    unlink(core_path);
    unlink(out_path);
    return true;
}

static bool test_zero_offset_dyn_symbol_lookup(void)
{
    struct dbg_sym syms[5];
    struct dbg_elf elf;
    uint64_t off = 99U;
    const struct dbg_sym *found;

    memset(&elf, 0, sizeof(elf));
    syms[0] = (struct dbg_sym){.name = "plug.c", .value = 0U, .size = 0U, .info = 4U, .shndx = 0xfff1U};
    syms[1] = (struct dbg_sym){.name = ".text", .value = 0U, .size = 0U, .info = 3U, .shndx = 1U};
    syms[2] = (struct dbg_sym){.name = "$x", .value = 0U, .size = 0U, .info = 0U, .shndx = 1U};
    syms[3] = (struct dbg_sym){.name = "pfn", .value = 0U, .size = 16U, .info = 0x12U, .shndx = 1U};
    syms[4] = (struct dbg_sym){.name = "helper", .value = 16U, .size = 8U, .info = 0x12U, .shndx = 1U};
    elf.syms = syms;
    elf.sym_count = 5U;

    found = dbg_elf_find_sym_addr(&elf, 0U, &off);
    CHECK(found != NULL && strcmp(found->name, "pfn") == 0 && off == 0U);
    found = dbg_elf_find_sym_addr(&elf, 4U, &off);
    CHECK(found != NULL && strcmp(found->name, "pfn") == 0 && off == 4U);
    found = dbg_elf_find_sym_addr(&elf, 16U, &off);
    CHECK(found != NULL && strcmp(found->name, "helper") == 0 && off == 0U);

    /* Also verify PT_DYNAMIC fallback symbol parsing on stripped ET_DYN (e_shnum == 0). */
    uint8_t dyn_so[512];
    struct dbg_elf parsed;

    memset(dyn_so, 0, sizeof(dyn_so));
    dyn_so[0] = 0x7f; dyn_so[1] = 'E'; dyn_so[2] = 'L'; dyn_so[3] = 'F';
    dyn_so[4] = 2; dyn_so[5] = 1; dyn_so[6] = 1;
    dbg_w16(dyn_so + 16, DBG_ET_DYN);
    dbg_w16(dyn_so + 18, DBG_EM_RISCV);
    dbg_w32(dyn_so + 20, 1U);
    dbg_w64(dyn_so + 32, 64U); /* phoff */
    dbg_w16(dyn_so + 52, 64U);
    dbg_w16(dyn_so + 54, 56U);
    dbg_w16(dyn_so + 56, 2U);  /* phnum = 2 (PT_LOAD + PT_DYNAMIC) */
    /* Phdr[0]: PT_LOAD covering [0, 512) RX */
    dbg_w32(dyn_so + 64, DBG_PT_LOAD);
    dbg_w32(dyn_so + 64 + 4, DBG_PF_R | DBG_PF_X);
    dbg_w64(dyn_so + 64 + 32, 512U);
    dbg_w64(dyn_so + 64 + 40, 512U);
    /* Phdr[1]: PT_DYNAMIC at 384, size 96 */
    dbg_w32(dyn_so + 120, DBG_PT_DYNAMIC);
    dbg_w32(dyn_so + 120 + 4, DBG_PF_R);
    dbg_w64(dyn_so + 120 + 8, 384U);
    dbg_w64(dyn_so + 120 + 16, 384U);
    dbg_w64(dyn_so + 120 + 32, 96U);
    dbg_w64(dyn_so + 120 + 40, 96U);
    /* Code at 0x100: addi a0, a0, 5; ret */
    dbg_w32(dyn_so + 0x100, 0x00550513U);
    dbg_w32(dyn_so + 0x104, 0x00008067U);
    /* .dynsym at 0x110 (2 entries = 48 bytes): null + pfn@0x100 sz=8 */
    dbg_w32(dyn_so + 0x110 + 24, 1U);
    dyn_so[0x110 + 24 + 4] = 0x12U; /* STB_GLOBAL | STT_FUNC */
    dbg_w16(dyn_so + 0x110 + 24 + 6, 1U);
    dbg_w64(dyn_so + 0x110 + 24 + 8, 0x100U);
    dbg_w64(dyn_so + 0x110 + 24 + 16, 8U);
    /* .dynstr at 0x140 (8 bytes): "\0pfn\0" */
    memcpy(dyn_so + 0x140, "\0pfn\0", 5U);
    /* .hash at 0x150: nbucket=1, nchain=2 */
    dbg_w32(dyn_so + 0x150, 1U);
    dbg_w32(dyn_so + 0x154, 2U);
    /* PT_DYNAMIC at 384 (0x180) */
    dbg_w64(dyn_so + 384 + 0, 4U);  dbg_w64(dyn_so + 384 + 8, 0x150U);  /* DT_HASH */
    dbg_w64(dyn_so + 384 + 16, 5U); dbg_w64(dyn_so + 384 + 24, 0x140U); /* DT_STRTAB */
    dbg_w64(dyn_so + 384 + 32, 6U); dbg_w64(dyn_so + 384 + 40, 0x110U); /* DT_SYMTAB */
    dbg_w64(dyn_so + 384 + 48, 10U); dbg_w64(dyn_so + 384 + 56, 8U);    /* DT_STRSZ */
    dbg_w64(dyn_so + 384 + 64, 11U); dbg_w64(dyn_so + 384 + 72, 24U);   /* DT_SYMENT */
    dbg_w64(dyn_so + 384 + 80, 0U);  dbg_w64(dyn_so + 384 + 88, 0U);    /* DT_NULL */

    CHECK(dbg_elf_parse(dyn_so, sizeof(dyn_so), &parsed));
    CHECK(parsed.sym_count == 1U);
    found = dbg_elf_find_sym_addr(&parsed, 0x100U, &off);
    CHECK(found != NULL && strcmp(found->name, "pfn") == 0 && off == 0U);
    dbg_elf_free(&parsed);

    /* Malformed ELF64 overflow regression: DT_SYMENT * nchain wrap-around and PT_LOAD offset wrap. */
    uint8_t bad_so[512];
    uint8_t probe[8];

    memcpy(bad_so, dyn_so, sizeof(bad_so));
    dbg_w32(bad_so + 0x154, 4U); /* nchain = 4 */
    dbg_w64(bad_so + 384 + 72, UINT64_C(0x4000000000000008)); /* 4 * syment wraps to 32 */
    CHECK(dbg_elf_parse(bad_so, sizeof(bad_so), &parsed));
    CHECK(parsed.sym_count == 0U);
    dbg_elf_free(&parsed);

    memcpy(bad_so, dyn_so, sizeof(bad_so));
    dbg_w64(bad_so + 64 + 8, UINT64_MAX - 15U); /* ph->offset wrap-around */
    dbg_w64(bad_so + 64 + 16, UINT64_C(0x1000));
    dbg_w64(bad_so + 64 + 32, 64U);
    CHECK(dbg_elf_parse(bad_so, sizeof(bad_so), &parsed));
    CHECK(!dbg_elf_read_vaddr(&parsed, UINT64_C(0x1010), probe, 4U));
    dbg_elf_free(&parsed);
    return true;
}

struct mock_perf_env {
    int phase;
    int drained;
    int sleep_calls;
    int sleep_limit;
    char ctl_log[512];
};

static char *mp_read_proc(void *ctx, const char *path)
{
    struct mock_perf_env *e = (struct mock_perf_env *)ctx;
    const char *s = NULL;

    if (strcmp(path, "/proc/stat") == 0) {
        s = (e->phase == 0)
            ? "cpu  10 0 5 100 0 2 1\ncpu0 6 0 3 50 0 2 0\ncpu1 4 0 2 50 0 0 1\n"
              "intr 20 17 2 1\nctxt 50\nsyscalls 300\npage_faults 10\ntlb_shootdowns 4\n"
              "procs_running 2\nprocs_blocked 1\n"
            : "cpu  35 0 15 120 0 5 3\ncpu0 20 0 8 60 0 4 1\ncpu1 15 0 7 60 0 1 2\n"
              "intr 70 62 5 3\nctxt 140\nsyscalls 950\npage_faults 28\ntlb_shootdowns 11\n"
              "procs_running 3\nprocs_blocked 1\n";
    } else if (strcmp(path, "/proc/vmstat") == 0) {
        s = (e->phase == 0)
            ? "nr_total_pages 4096\nnr_free_pages 3000\nnr_wired_pages 900\nnr_dynamic_pages 180\n"
              "nr_page_table_pages 16\nnr_active_regions 12\nnr_shared_objects 2\nnr_shared_pages 4\n"
              "pgfault 10\npgalloc_zero 8\npgcow_split 2\npgcow_promote 1\n"
              "pgfault_file 1\npgfault_shared 0\npgfault_kill 0\nvm_mmap 10\nvm_munmap 4\nvm_mprotect 2\n"
            : "nr_total_pages 4096\nnr_free_pages 2980\nnr_wired_pages 900\nnr_dynamic_pages 200\n"
              "nr_page_table_pages 16\nnr_active_regions 15\nnr_shared_objects 2\nnr_shared_pages 4\n"
              "pgfault 28\npgalloc_zero 22\npgcow_split 6\npgcow_promote 2\n"
              "pgfault_file 2\npgfault_shared 1\npgfault_kill 0\nvm_mmap 18\nvm_munmap 7\nvm_mprotect 3\n";
    } else if (strcmp(path, "/proc/perf/stat") == 0) {
        s = (e->phase == 0)
            ? "sampler enabled=0 period=1 flags=0x00000003 target_pid=0 target_ep=0xffffffff buffered=0 total_samples=0 dropped=0 uptime_ns=1000\n"
              "syscall 3 call 200\nsyscall 19 vm_dynamic 50\n"
            : "sampler enabled=0 period=1 flags=0x00000007 target_pid=0 target_ep=0xffffffff buffered=0 total_samples=4 dropped=1 uptime_ns=2000\n"
              "syscall 3 call 700\nsyscall 19 vm_dynamic 110\n";
    } else if (strcmp(path, "/proc/perf/samples") == 0) {
        if (e->drained == 0) {
            e->drained = 1;
            /* 3 samples in leaf_fn (0x4000100c) called by caller_fn (0x40001004), 1 in kernel */
            s = "1 1000 42 0x00010005 0 1 U 0x000000004000100c 0x0000000040001004\n"
                "2 2000 42 0x00010005 1 1 U 0x0000000040001010 0x0000000040001004\n"
                "3 3000 42 0x00010005 2 1 U 0x000000004000100c 0x0000000040001004\n"
                "4 4000 0 0x00000000 3 0 K 0x0000000080200100 0x0000000080200040\n";
        } else {
            s = "";
        }
    }
    if (s == NULL) {
        return NULL;
    }
    size_t n = strlen(s);
    char *copy = (char *)malloc(n + 1U);

    if (copy != NULL) {
        memcpy(copy, s, n + 1U);
    }
    return copy;
}

static int mp_write_proc(void *ctx, const char *path, const char *data, size_t len)
{
    struct mock_perf_env *e = (struct mock_perf_env *)ctx;

    (void)path;
    size_t cur = strlen(e->ctl_log);

    if (cur + len < sizeof(e->ctl_log)) {
        memcpy(e->ctl_log + cur, data, len);
        e->ctl_log[cur + len] = '\0';
    }
    return 0;
}

static int mp_sleep_ms(void *ctx, unsigned ms)
{
    struct mock_perf_env *e = (struct mock_perf_env *)ctx;

    (void)ms;
    e->phase = 1;
    ++e->sleep_calls;
    if (e->sleep_limit > 0 && e->sleep_calls > e->sleep_limit) {
        return -1;
    }
    return 0;
}

static int mp_run_cmd(
    void *ctx,
    char *const argv[],
    int (*on_poll)(void *poll_ctx),
    void *poll_ctx,
    int *exit_status_out
)
{
    struct mock_perf_env *e = (struct mock_perf_env *)ctx;

    (void)argv;
    e->phase = 1;
    if (on_poll != NULL) {
        (void)on_poll(poll_ctx);
    }
    if (exit_status_out != NULL) {
        *exit_status_out = 0;
    }
    return 0;
}

static uint64_t mp_now_ns(void *ctx)
{
    struct mock_perf_env *e = (struct mock_perf_env *)ctx;

    return e->phase == 0 ? UINT64_C(1000000000) : UINT64_C(1125000000);
}

static bool test_perf_and_vmstat(void)
{
    char elf_path[128];
    char core_path[128];
    char data_path[128];
    char out_path[128];
    char buf[4096];

    (void)snprintf(elf_path, sizeof(elf_path), "/tmp/micros_perf_%ld.elf", (long)getpid());
    (void)snprintf(core_path, sizeof(core_path), "/tmp/micros_perf_%ld.core", (long)getpid());
    (void)snprintf(data_path, sizeof(data_path), "/tmp/micros_perf_%ld.data", (long)getpid());
    (void)snprintf(out_path, sizeof(out_path), "/tmp/micros_perf_%ld.out", (long)getpid());
    CHECK(write_synthetic_elf_and_core(elf_path, core_path));

    struct mock_perf_env env;
    struct dbg_perf_ops ops = {
        .ctx = &env,
        .read_proc = mp_read_proc,
        .write_proc = mp_write_proc,
        .sleep_ms = mp_sleep_ms,
        .run_cmd = mp_run_cmd,
        .now_ns = mp_now_ns,
    };

    /* 1. perf list */
    FILE *f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"perf", "list", NULL};
        CHECK(dbg_perf_run(&ops, 2, av, f, stderr) == 0);
    }
    rewind(f);
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "cpu-ticks/user") != NULL && strstr(buf, "vm/cow-splits") != NULL);

    /* 2. perf stat -- cmd */
    memset(&env, 0, sizeof(env));
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"perf", "stat", "--", "/bin/true", NULL};
        CHECK(dbg_perf_run(&ops, 4, av, f, stderr) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "25  cpu-ticks/user") != NULL);
    CHECK(strstr(buf, "90  context-switches") != NULL);
    CHECK(strstr(buf, "650  syscalls") != NULL);
    CHECK(strstr(buf, "4  vm/cow-splits") != NULL);
    CHECK(strstr(buf, "Per-hart ticks (u/s/i): cpu0=14/5/10 cpu1=11/5/10") != NULL);
    CHECK(strstr(buf, "Top syscalls: call=500 vm_dynamic=60") != NULL);
    CHECK(strstr(buf, "125 ms elapsed (exit=0)") != NULL);

    /* 3. perf record + perf report -g with ELF symbol resolution */
    memset(&env, 0, sizeof(env));
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"perf", "record", "-c", "2", "-e", elf_path, "-o", data_path, "--", "/bin/true", NULL};
        CHECK(dbg_perf_run(&ops, 10, av, f, stderr) == 0);
    }
    fclose(f);
    CHECK(strstr(env.ctl_log, "start period=2 pid=0 mode=all\n") != NULL);
    CHECK(strstr(env.ctl_log, "stop\n") != NULL);

    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"perf", "report", "-i", data_path, "-g", NULL};
        CHECK(dbg_perf_run(&ops, 5, av, f, stderr) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "# Samples: 4  Dropped: 1") != NULL);
    CHECK(strstr(buf, "leaf_fn") != NULL);
    CHECK(strstr(buf, "<- caller_fn+0x4") != NULL);
    CHECK(strstr(buf, "[kernel] 0x80200100") != NULL);

    /* 4. perf top */
    memset(&env, 0, sizeof(env));
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"perf", "top", "-d", "25", "-e", elf_path, "-n", "5", NULL};
        CHECK(dbg_perf_run(&ops, 8, av, f, stderr) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "leaf_fn") != NULL);

    /* 5. vmstat, vmstat 1 2, vmstat -s, vmstat -c */
    memset(&env, 0, sizeof(env));
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"vmstat", "1", "2", NULL};
        CHECK(dbg_vmstat_run(&ops, 3, av, f, stderr) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "procs -----------memory----------") != NULL);
    CHECK(strstr(buf, "12000") != NULL && strstr(buf, "11920") != NULL);

    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"vmstat", "-s", NULL};
        CHECK(dbg_vmstat_run(&ops, 2, av, f, stderr) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "16384 K total memory") != NULL && strstr(buf, "COW frame splits") != NULL);

    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"vmstat", "-c", NULL};
        CHECK(dbg_vmstat_run(&ops, 2, av, f, stderr) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "cpu0") != NULL && strstr(buf, "cpu1") != NULL);

    /* Review regressions (Finding #8 & notes): vmstat <delay> infinite loop, leading-space sign guard,
     * perf top arg/-d 0 validation, exact magic header check, and pid=0 static-service non-misattribution */
    memset(&env, 0, sizeof(env));
    env.sleep_limit = 2;
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    {
        char *av[] = {"vmstat", "1", NULL};
        CHECK(dbg_vmstat_run(&ops, 2, av, f, stderr) == 0);
    }
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(env.sleep_calls == 3 && strstr(buf, "11920") != NULL);

    {
        char *av_bad1[] = {"perf", "record", "-m", "bad mode", NULL};
        CHECK(dbg_perf_run(&ops, 4, av_bad1, stdout, stderr) == 2);
        char *av_bad2[] = {"perf", "record", "-c", "0", NULL};
        CHECK(dbg_perf_run(&ops, 4, av_bad2, stdout, stderr) == 2);
        char *av_bad3[] = {"vmstat", "0", NULL};
        CHECK(dbg_vmstat_run(&ops, 2, av_bad3, stdout, stderr) == 2);
        char *av_bad4[] = {"perf", "record", "-p", " -1", NULL};
        CHECK(dbg_perf_run(&ops, 4, av_bad4, stdout, stderr) == 2);
        char *av_bad5[] = {"vmstat", " -1", NULL};
        CHECK(dbg_vmstat_run(&ops, 2, av_bad5, stdout, stderr) == 2);
        char *av_bad6[] = {"perf", "top", "-d", "0", NULL};
        CHECK(dbg_perf_run(&ops, 4, av_bad6, stdout, stderr) == 2);
        char *av_bad7[] = {"perf", "top", "bogus", NULL};
        CHECK(dbg_perf_run(&ops, 3, av_bad7, stdout, stderr) == 2);
        char *av_bad8[] = {"perf", "top", "--", "/bin/true", NULL};
        CHECK(dbg_perf_run(&ops, 4, av_bad8, stdout, stderr) == 2);
    }

    /* Exact magic header check rejects "# MICROS_PERF_DATA 10", and pid=0 U-mode renders as [svc ...] */
    {
        FILE *df = fopen(data_path, "wb");
        CHECK(df != NULL);
        fprintf(df, "# MICROS_PERF_DATA 10\n");
        fclose(df);
        char *av_m[] = {"perf", "report", "-i", data_path, NULL};
        CHECK(dbg_perf_run(&ops, 4, av_m, stdout, stderr) == 1);

        df = fopen(data_path, "wb");
        CHECK(df != NULL);
        fprintf(df, "# MICROS_PERF_DATA 1\n# elf %s\n1 1000 0 0x00010002 0 0 U 0x000000004000100c 0x0000000040001004\n", elf_path);
        fclose(df);
        f = fopen(out_path, "wb+");
        CHECK(f != NULL);
        CHECK(dbg_perf_run(&ops, 4, av_m, f, stderr) == 0);
        rewind(f);
        n = fread(buf, 1U, sizeof(buf) - 1U, f);
        buf[n] = '\0';
        fclose(f);
        CHECK(strstr(buf, "[svc 0x00010002] 0x4000100c") != NULL);
        CHECK(strstr(buf, "leaf_fn") == NULL);
    }

    unlink(elf_path);
    unlink(core_path);
    unlink(data_path);
    unlink(out_path);
    return true;
}

static bool build_synth_dyn_elf(
    const char *path,
    bool is_pie,
    const char *interp,
    const char *soname,
    const char *needed,
    const char *runpath,
    bool add_relro
)
{
    uint8_t img[8192];
    memset(img, 0, sizeof(img));

    uint16_t phnum = (uint16_t)(2U + (interp != NULL ? 1U : 0U) + (add_relro ? 1U : 0U));
    size_t interp_off = 64U + (size_t)phnum * 56U;
    size_t interp_len = interp != NULL ? (strlen(interp) + 1U) : 0U;

    /* Put strtab at 0x1000, dynamic at 0x1200 */
    char strtab[512];
    size_t str_len = 1U;
    strtab[0] = '\0';
    uint64_t so_off = 0U, need_off = 0U, rp_off = 0U;

    if (soname != NULL) {
        so_off = str_len;
        memcpy(strtab + str_len, soname, strlen(soname) + 1U);
        str_len += strlen(soname) + 1U;
    }
    if (needed != NULL) {
        need_off = str_len;
        memcpy(strtab + str_len, needed, strlen(needed) + 1U);
        str_len += strlen(needed) + 1U;
    }
    if (runpath != NULL) {
        rp_off = str_len;
        memcpy(strtab + str_len, runpath, strlen(runpath) + 1U);
        str_len += strlen(runpath) + 1U;
    }

    size_t dyn_pos = 0x1200U;
    if (needed != NULL) { dbg_w64(img + dyn_pos, 1U); dbg_w64(img + dyn_pos + 8U, need_off); dyn_pos += 16U; }
    if (soname != NULL) { dbg_w64(img + dyn_pos, 14U); dbg_w64(img + dyn_pos + 8U, so_off); dyn_pos += 16U; }
    if (runpath != NULL) { dbg_w64(img + dyn_pos, 29U); dbg_w64(img + dyn_pos + 8U, rp_off); dyn_pos += 16U; }
    dbg_w64(img + dyn_pos, 5U); dbg_w64(img + dyn_pos + 8U, 0x1000U); dyn_pos += 16U;
    dbg_w64(img + dyn_pos, 10U); dbg_w64(img + dyn_pos + 8U, str_len); dyn_pos += 16U;
    dbg_w64(img + dyn_pos, 30U); dbg_w64(img + dyn_pos + 8U, 0x8U); dyn_pos += 16U;
    dbg_w64(img + dyn_pos, 0x6ffffffbU); dbg_w64(img + dyn_pos + 8U, 0x1U | (is_pie ? 0x08000000U : 0U)); dyn_pos += 16U;
    dbg_w64(img + dyn_pos, 0U); dbg_w64(img + dyn_pos + 8U, 0U); dyn_pos += 16U;
    size_t dyn_sz = dyn_pos - 0x1200U;

    img[0] = 0x7fU; img[1] = 'E'; img[2] = 'L'; img[3] = 'F';
    img[4] = 2U; img[5] = 1U; img[6] = 1U;
    dbg_w16(img + 16U, DBG_ET_DYN);
    dbg_w16(img + 18U, DBG_EM_RISCV);
    dbg_w32(img + 20U, 1U);
    dbg_w64(img + 24U, is_pie ? 0x200U : 0U);
    dbg_w64(img + 32U, 64U);
    dbg_w16(img + 52U, 64U);
    dbg_w16(img + 54U, 56U);
    dbg_w16(img + 56U, phnum);

    size_t ph = 64U;
    /* PT_LOAD covering whole 8 KiB */
    dbg_w32(img + ph, DBG_PT_LOAD); dbg_w32(img + ph + 4U, DBG_PF_R | DBG_PF_X);
    dbg_w64(img + ph + 8U, 0U); dbg_w64(img + ph + 16U, 0U); dbg_w64(img + ph + 24U, 0U);
    dbg_w64(img + ph + 32U, sizeof(img)); dbg_w64(img + ph + 40U, sizeof(img)); dbg_w64(img + ph + 48U, 4096U);
    ph += 56U;
    /* PT_DYNAMIC */
    dbg_w32(img + ph, DBG_PT_DYNAMIC); dbg_w32(img + ph + 4U, DBG_PF_R);
    dbg_w64(img + ph + 8U, 0x1200U); dbg_w64(img + ph + 16U, 0x1200U); dbg_w64(img + ph + 24U, 0x1200U);
    dbg_w64(img + ph + 32U, dyn_sz); dbg_w64(img + ph + 40U, dyn_sz); dbg_w64(img + ph + 48U, 8U);
    ph += 56U;
    if (interp != NULL) {
        dbg_w32(img + ph, DBG_PT_INTERP); dbg_w32(img + ph + 4U, DBG_PF_R);
        dbg_w64(img + ph + 8U, interp_off); dbg_w64(img + ph + 16U, interp_off); dbg_w64(img + ph + 24U, interp_off);
        dbg_w64(img + ph + 32U, interp_len); dbg_w64(img + ph + 40U, interp_len); dbg_w64(img + ph + 48U, 1U);
        memcpy(img + interp_off, interp, interp_len);
        ph += 56U;
    }
    if (add_relro) {
        dbg_w32(img + ph, DBG_PT_GNU_RELRO); dbg_w32(img + ph + 4U, DBG_PF_R);
        dbg_w64(img + ph + 8U, 0x1000U); dbg_w64(img + ph + 16U, 0x1000U); dbg_w64(img + ph + 24U, 0x1000U);
        dbg_w64(img + ph + 32U, 4096U); dbg_w64(img + ph + 40U, 4096U); dbg_w64(img + ph + 48U, 1U);
    }
    memcpy(img + 0x1000U, strtab, str_len);

    FILE *f = fopen(path, "wb");
    if (f == NULL) return false;
    bool ok = fwrite(img, 1U, sizeof(img), f) == sizeof(img);
    fclose(f);
    return ok;
}

static bool test_ldd_and_readelf_dynamic(void)
{
    char tmpl[] = "/tmp/micros_ldd_XXXXXX";
    char *dir = mkdtemp(tmpl);
    char interp[256], libbase[256], libmid[256], pie[256], missing_pie[256], out_path[256];
    char buf[4096];

    CHECK(dir != NULL);
    snprintf(interp, sizeof(interp), "%s/ld.so", dir);
    snprintf(libbase, sizeof(libbase), "%s/libbase.so", dir);
    snprintf(libmid, sizeof(libmid), "%s/libmid.so", dir);
    snprintf(pie, sizeof(pie), "%s/app", dir);
    snprintf(missing_pie, sizeof(missing_pie), "%s/miss", dir);
    snprintf(out_path, sizeof(out_path), "%s/out.txt", dir);

    /* Fake interpreter + transitive chain: app -> libmid.so ($ORIGIN) -> libbase.so */
    FILE *fi = fopen(interp, "wb");
    CHECK(fi != NULL);
    fputs("ELF", fi);
    fclose(fi);
    CHECK(build_synth_dyn_elf(libbase, false, NULL, "libbase.so", NULL, NULL, true));
    CHECK(build_synth_dyn_elf(libmid, false, NULL, "libmid.so", "libbase.so", "$ORIGIN", true));
    CHECK(build_synth_dyn_elf(pie, true, interp, NULL, "libmid.so", dir, true));
    CHECK(build_synth_dyn_elf(missing_pie, true, interp, NULL, "libnope.so", dir, false));

    /* ldd -v resolves full transitive graph and reports PIE + RELRO + BIND_NOW */
    FILE *f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    char *av1[] = {"ldd", "-v", pie, NULL};
    CHECK(dbg_ldd_run(3, av1, f, stderr) == 0);
    rewind(f);
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "# type=PIE relro=yes bind_now=yes") != NULL);
    CHECK(strstr(buf, "libmid.so => ") != NULL);
    CHECK(strstr(buf, "libbase.so => ") != NULL);
    CHECK(strstr(buf, "ld.so => ") != NULL);

    /* ldd on missing dependency reports "not found" and returns 1 */
    f = fopen(out_path, "wb+");
    CHECK(f != NULL);
    char *av2[] = {"ldd", missing_pie, NULL};
    CHECK(dbg_ldd_run(2, av2, f, stderr) == 1);
    rewind(f);
    n = fread(buf, 1U, sizeof(buf) - 1U, f);
    buf[n] = '\0';
    fclose(f);
    CHECK(strstr(buf, "libnope.so => not found") != NULL);

    /* readelf -l -d decodes INTERP, GNU_RELRO, NEEDED, RUNPATH, FLAGS_1 */
    char *av3[] = {"readelf", "-l", "-d", pie, NULL};
    CHECK(dbg_cmd_readelf(4, av3) == 0);

    /* Regression (Finding #2): malformed DT_STRSZ = UINT64_MAX & wrapping PT_LOAD offset must NOT OOB-read */
    char bad_elf[256];
    snprintf(bad_elf, sizeof(bad_elf), "%s/bad_strsz.elf", dir);
    {
        uint8_t bad[8192];
        FILE *rf = fopen(pie, "rb");
        CHECK(rf != NULL);
        CHECK(fread(bad, 1U, sizeof(bad), rf) == sizeof(bad));
        fclose(rf);
        /* Fill [0x1300..EOF) with non-NUL bytes and point DT_STRTAB=0x1300, DT_STRSZ=UINT64_MAX,
         * DT_NEEDED=1 so any str_off+str_sz wraparound scans past heap EOF under ASan! */
        memset(bad + 0x1300U, 'B', sizeof(bad) - 0x1300U);
        dbg_w64(bad + 0x1200U, 5U);  dbg_w64(bad + 0x1208U, 0x1300U);
        dbg_w64(bad + 0x1210U, 10U); dbg_w64(bad + 0x1218U, UINT64_MAX);
        dbg_w64(bad + 0x1220U, 1U);  dbg_w64(bad + 0x1228U, 1U);
        dbg_w64(bad + 0x1230U, 0U);  dbg_w64(bad + 0x1238U, 0U);
        FILE *wf = fopen(bad_elf, "wb");
        CHECK(wf != NULL);
        CHECK(fwrite(bad, 1U, sizeof(bad), wf) == sizeof(bad));
        fclose(wf);

        char *av_re_bad[] = {"readelf", "-d", bad_elf, NULL};
        CHECK(dbg_cmd_readelf(3, av_re_bad) == 0);
        f = fopen(out_path, "wb+");
        CHECK(f != NULL);
        char *av_ldd_bad[] = {"ldd", bad_elf, NULL};
        (void)dbg_ldd_run(2, av_ldd_bad, f, stderr);
        fclose(f);

        /* Also test wrapping PT_LOAD p_offset */
        dbg_w64(bad + 64U + 8U, UINT64_MAX - 15U);
        wf = fopen(bad_elf, "wb");
        CHECK(wf != NULL);
        CHECK(fwrite(bad, 1U, sizeof(bad), wf) == sizeof(bad));
        fclose(wf);
        CHECK(dbg_cmd_readelf(3, av_re_bad) == 0);
        f = fopen(out_path, "wb+");
        CHECK(f != NULL);
        (void)dbg_ldd_run(2, av_ldd_bad, f, stderr);
        fclose(f);
        unlink(bad_elf);
    }

    unlink(interp); unlink(libbase); unlink(libmid); unlink(pie); unlink(missing_pie); unlink(out_path);
    rmdir(dir);
    return true;
}

struct mock_sb_ctx {
    bool nnp_called;
    bool locked;
    size_t unveil_count;
    char unveil_paths[8][128];
    char unveil_perms[8][8];
    char pledge_cur[128];
    char pledge_exec[128];
    char exec_path[128];
    int exec_argc;
};

static int msb_nnp(void *c) { ((struct mock_sb_ctx *)c)->nnp_called = true; return 0; }
static int msb_unveil(void *c, const char *p, const char *m)
{
    struct mock_sb_ctx *s = (struct mock_sb_ctx *)c;
    if (s->unveil_count < 8U) {
        snprintf(s->unveil_paths[s->unveil_count], 128U, "%s", p);
        snprintf(s->unveil_perms[s->unveil_count], 8U, "%s", m);
        ++s->unveil_count;
    }
    return 0;
}
static int msb_lock(void *c) { ((struct mock_sb_ctx *)c)->locked = true; return 0; }
static int msb_pledge(void *c, const char *cur, const char *ex)
{
    struct mock_sb_ctx *s = (struct mock_sb_ctx *)c;
    snprintf(s->pledge_cur, sizeof(s->pledge_cur), "%s", cur);
    snprintf(s->pledge_exec, sizeof(s->pledge_exec), "%s", ex);
    return 0;
}
static int msb_exec(void *c, const char *path, char *const argv[])
{
    struct mock_sb_ctx *s = (struct mock_sb_ctx *)c;
    snprintf(s->exec_path, sizeof(s->exec_path), "%s", path);
    int n = 0;
    while (argv[n] != NULL) ++n;
    s->exec_argc = n;
    return 0;
}

static bool test_sandbox_cli(void)
{
    struct mock_sb_ctx ctx;
    struct dbg_sandbox_ops ops = {
        .ctx = &ctx,
        .set_no_new_privs = msb_nnp,
        .unveil_exec = msb_unveil,
        .unveil_lock_exec = msb_lock,
        .pledge = msb_pledge,
        .exec_cmd = msb_exec,
    };
    char tmpl[] = "/tmp/micros_sb_XXXXXX";
    char *dir = mkdtemp(tmpl);
    char bin[128];

    CHECK(dir != NULL);
    snprintf(bin, sizeof(bin), "%s/tool", dir);
    FILE *f = fopen(bin, "wb");
    CHECK(f != NULL);
    fputs("#!/bin/sh\n", f);
    fclose(f);
    CHECK(chmod(bin, 0755) == 0);

    memset(&ctx, 0, sizeof(ctx));
    {
        char *av[] = {"sandbox", "-N", "-e", "-p", "stdio rpath", "-u", "/tmp:rwc", "--", bin, "arg1", NULL};
        CHECK(dbg_sandbox_run(&ops, 10, av, stderr) == 0);
    }
    CHECK(ctx.nnp_called && ctx.locked);
    CHECK(ctx.unveil_count == 2U); /* /tmp:rwc + auto-unveiled bin:rx */
    CHECK(strcmp(ctx.unveil_paths[0], "/tmp") == 0 && strcmp(ctx.unveil_perms[0], "rwc") == 0);
    CHECK(strcmp(ctx.unveil_paths[1], bin) == 0 && strcmp(ctx.unveil_perms[1], "rx") == 0);
    CHECK(strcmp(ctx.pledge_exec, "stdio rpath error") == 0);
    CHECK(strcmp(ctx.exec_path, bin) == 0 && ctx.exec_argc == 2);

    /* Invalid -u (missing colon) returns 2 */
    {
        char *av_bad[] = {"sandbox", "-u", "/tmp", "--", bin, NULL};
        CHECK(dbg_sandbox_run(&ops, 5, av_bad, stderr) == 2);
    }
    /* Missing command returns 2 */
    {
        char *av_empty[] = {"sandbox", "-N", NULL};
        CHECK(dbg_sandbox_run(&ops, 2, av_empty, stderr) == 2);
    }
    /* Oversized promise string (>= 256 bytes) fails closed (returns 1) */
    {
        char big_p[300];
        memset(big_p, ' ', sizeof(big_p) - 1U);
        memcpy(big_p, "stdio", 5U);
        big_p[sizeof(big_p) - 1U] = '\0';
        char *av_big[] = {"sandbox", "-p", big_p, "--", bin, NULL};
        CHECK(dbg_sandbox_run(&ops, 5, av_big, stderr) == 1);
    }

    unlink(bin);
    rmdir(dir);
    return true;
}

static uint32_t enc_j_ra(int32_t off)
{
    uint32_t u = (uint32_t)off;
    uint32_t b20 = (u >> 20) & 1U;
    uint32_t b10_1 = (u >> 1) & 0x3ffU;
    uint32_t b11 = (u >> 11) & 1U;
    uint32_t b19_12 = (u >> 12) & 0xffU;
    return (b20 << 31) | (b10_1 << 21) | (b11 << 20) | (b19_12 << 12) | (1U << 7) | 0x6fU;
}

struct mock_pie_ctx {
    struct dbg_regs regs;
    uint8_t ld_text[64];
    uint64_t ld_base;
    uint8_t pie_text[256];
    uint64_t pie_bias;
    uint64_t pie_entry;
    uint8_t stack[512];
    uint64_t stack_base;
    bool running;
    bool first_stop;
};

static uint8_t *mp_resolve(struct mock_pie_ctx *m, uint64_t addr, size_t len)
{
    if (addr >= m->ld_base && addr + len <= m->ld_base + sizeof(m->ld_text)) {
        return m->ld_text + (addr - m->ld_base);
    }
    if (addr >= m->pie_bias + 0x180U && addr + len <= m->pie_bias + 0x180U + sizeof(m->pie_text)) {
        return m->pie_text + (addr - (m->pie_bias + 0x180U));
    }
    if (addr >= m->stack_base && addr + len <= m->stack_base + sizeof(m->stack)) {
        return m->stack + (addr - m->stack_base);
    }
    return NULL;
}

static int mp_getregs(void *c, pid_t pid, struct dbg_regs *r)
{
    (void)pid;
    *r = ((struct mock_pie_ctx *)c)->regs;
    return 0;
}

static int mp_setregs(void *c, pid_t pid, const struct dbg_regs *r)
{
    (void)pid;
    ((struct mock_pie_ctx *)c)->regs = *r;
    return 0;
}

static int mp_peek(void *c, pid_t pid, uint64_t addr, uint64_t *out, bool text)
{
    (void)pid; (void)text;
    uint8_t *p = mp_resolve((struct mock_pie_ctx *)c, addr, 8U);
    if (p == NULL) return -1;
    *out = dbg_r64(p);
    return 0;
}

static int mp_poke(void *c, pid_t pid, uint64_t addr, uint64_t word, bool text)
{
    (void)pid; (void)text;
    uint8_t *p = mp_resolve((struct mock_pie_ctx *)c, addr, 8U);
    if (p == NULL) return -1;
    dbg_w64(p, word);
    return 0;
}

static pid_t mp_spawn(void *c, char *const argv[])
{
    struct mock_pie_ctx *m = (struct mock_pie_ctx *)c;
    (void)argv;
    m->running = true;
    m->first_stop = true;
    memset(&m->regs, 0, sizeof(m->regs));
    m->regs.sepc = m->ld_base;
    m->regs.sp = m->stack_base + sizeof(m->stack) - 16U;
    m->regs.s0 = m->regs.sp;
    return 99;
}

static int mp_cont(void *c, pid_t pid, int sig, bool sc)
{
    (void)c; (void)pid; (void)sig; (void)sc;
    return 0;
}

static int mp_kill(void *c, pid_t pid)
{
    (void)pid;
    ((struct mock_pie_ctx *)c)->running = false;
    return 0;
}

static pid_t mp_wait(void *c, pid_t pid, int *ws)
{
    struct mock_pie_ctx *m = (struct mock_pie_ctx *)c;
    if (!m->running) { *ws = 0; return pid; }
    if (m->first_stop) {
        m->first_stop = false;
        *ws = (SIGTRAP << 8) | 0x7f;
        return pid;
    }
    for (int steps = 0; steps < 128; ++steps) {
        uint8_t *ip = mp_resolve(m, m->regs.sepc, 4U);
        if (ip == NULL) { *ws = (SIGSEGV << 8) | 0x7f; return pid; }
        if (dbg_r16(ip) == 0x9002U) {
            *ws = (SIGTRAP << 8) | 0x7f;
            return pid;
        }
        /* Simulated ld.so _start -> calls _dl_debug_state(pie_bias, pie_entry) -> jumps to pie_entry */
        if (m->regs.sepc == m->ld_base) {
            m->regs.a0 = m->pie_bias;
            m->regs.a1 = m->pie_entry;
            m->regs.ra = m->ld_base + 12U;
            m->regs.sepc = m->ld_base + 8U;
            continue;
        }
        if (m->regs.sepc == m->ld_base + 12U) {
            m->regs.a0 = 0U;
            m->regs.ra = 0U;
            m->regs.sepc = m->pie_entry;
            continue;
        }
        uint32_t insn = dbg_r32(ip);
        uint32_t op = insn & 0x7fU;
        if (insn == 0xff010113U) { m->regs.sp -= 16U; m->regs.sepc += 4U; }
        else if (insn == 0x01010113U) { m->regs.sp += 16U; m->regs.sepc += 4U; }
        else if (insn == 0x01010413U) { m->regs.s0 = m->regs.sp + 16U; m->regs.sepc += 4U; }
        else if (insn == 0x00113423U) { /* sd ra, 8(sp) */
            uint8_t *sp = mp_resolve(m, m->regs.sp + 8U, 8U);
            if (sp == NULL) { *ws = (SIGSEGV << 8) | 0x7f; return pid; }
            dbg_w64(sp, m->regs.ra);
            m->regs.sepc += 4U;
        } else if (insn == 0x00813023U) { /* sd s0, 0(sp) */
            uint8_t *sp = mp_resolve(m, m->regs.sp, 8U);
            if (sp == NULL) { *ws = (SIGSEGV << 8) | 0x7f; return pid; }
            dbg_w64(sp, m->regs.s0);
            m->regs.sepc += 4U;
        } else if (insn == 0x00813083U) { /* ld ra, 8(sp) */
            uint8_t *sp = mp_resolve(m, m->regs.sp + 8U, 8U);
            if (sp == NULL) { *ws = (SIGSEGV << 8) | 0x7f; return pid; }
            m->regs.ra = dbg_r64(sp);
            m->regs.sepc += 4U;
        } else if (insn == 0x00013403U) { /* ld s0, 0(sp) */
            uint8_t *sp = mp_resolve(m, m->regs.sp, 8U);
            if (sp == NULL) { *ws = (SIGSEGV << 8) | 0x7f; return pid; }
            m->regs.s0 = dbg_r64(sp);
            m->regs.sepc += 4U;
        } else if (insn == 0x00150513U) { m->regs.a0 += 1U; m->regs.sepc += 4U; }
        else if (insn == 0x00250513U) { m->regs.a0 += 2U; m->regs.sepc += 4U; }
        else if (op == 0x6fU) { /* jal ra, off */
            uint32_t imm = (((insn >> 31) & 1U) << 20)
                | (((insn >> 12) & 0xffU) << 12)
                | (((insn >> 20) & 1U) << 11)
                | (((insn >> 21) & 0x3ffU) << 1);
            int64_t sext_off = (imm & (1U << 20))
                ? (int64_t)(int32_t)(imm | ~((uint32_t)0x1fffffU)) : (int64_t)imm;
            m->regs.ra = m->regs.sepc + 4U;
            m->regs.sepc = (uint64_t)((int64_t)m->regs.sepc + sext_off);
        } else if (insn == 0x00008067U) { /* ret */
            if (m->regs.ra == 0U) {
                m->running = false;
                *ws = ((int)(m->regs.a0 & 0xffU)) << 8;
                return pid;
            }
            m->regs.sepc = m->regs.ra;
        } else {
            m->regs.sepc += 4U;
        }
    }
    *ws = 0;
    return pid;
}

static bool test_dwarf_and_mdb_source_debugging(void)
{
    /* 1. Verify dbg_rv64_is_call on RV64I + RVC instructions */
    {
        uint8_t b4[4], b2[2];
        size_t len = 0U;
        dbg_w32(b4, enc_j_ra(16));
        CHECK(dbg_rv64_is_call(b4, 4U, &len) && len == 4U);
        dbg_w32(b4, 0x0000006fU); /* j +0 (rd=zero) */
        CHECK(!dbg_rv64_is_call(b4, 4U, &len));
        dbg_w32(b4, 0x000300e7U); /* jalr ra, 0(t1) */
        CHECK(dbg_rv64_is_call(b4, 4U, &len) && len == 4U);
        dbg_w32(b4, 0x00008067U); /* ret (rd=zero) */
        CHECK(!dbg_rv64_is_call(b4, 4U, &len));
        dbg_w16(b2, 0x9502U); /* c.jalr a0 */
        CHECK(dbg_rv64_is_call(b2, 2U, &len) && len == 2U);
        dbg_w16(b2, 0x8082U); /* c.jr ra */
        CHECK(!dbg_rv64_is_call(b2, 2U, &len));
    }

    char tmpl[] = "/tmp/micros_dw_XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);

    char src_path[160], ld_path[160], pie_path[160], out_path[160];
    snprintf(src_path, sizeof(src_path), "%s/demo.c", dir);
    snprintf(ld_path, sizeof(ld_path), "%s/ld.so", dir);
    snprintf(pie_path, sizeof(pie_path), "%s/demo", dir);
    snprintf(out_path, sizeof(out_path), "%s/mdb.out", dir);

    /* Write source file matching our DWARF line table */
    FILE *sf = fopen(src_path, "wb");
    CHECK(sf != NULL);
    fputs("/* demo */\n"
          "static int helper(int x) {\n"
          "  int y = x + 1;\n"
          "  return y;\n"
          "}\n"
          "int main(void) {\n"
          "  int a = helper(0);\n"
          "  int b = helper(a);\n"
          "  int c = b + 2;\n"
          "  return c;\n"
          "}\n", sf);
    fclose(sf);

    /* Build synthetic mock ld.so ELF64 ET_EXEC exporting _dl_debug_state at 0x40001008 */
    {
        uint8_t ld[1024];
        memset(ld, 0, sizeof(ld));
        ld[0] = 0x7fU; ld[1] = 'E'; ld[2] = 'L'; ld[3] = 'F'; ld[4] = 2U; ld[5] = 1U; ld[6] = 1U;
        dbg_w16(ld + 16, DBG_ET_EXEC); dbg_w16(ld + 18, DBG_EM_RISCV); dbg_w32(ld + 20, 1U);
        dbg_w64(ld + 24, UINT64_C(0x40001000));
        dbg_w64(ld + 40, 0x200U); /* e_shoff */
        dbg_w16(ld + 52, 64U); dbg_w16(ld + 54, 56U); dbg_w16(ld + 56, 0U);
        dbg_w16(ld + 58, 64U); dbg_w16(ld + 60, 4U); dbg_w16(ld + 62, 3U);
        /* .symtab at 0x100 (2 entries = 48B), .strtab at 0x140, .shstrtab at 0x180 */
        dbg_w32(ld + 0x100 + 24, 1U); ld[0x100 + 24 + 4] = 0x12U; dbg_w16(ld + 0x100 + 24 + 6, 1U);
        dbg_w64(ld + 0x100 + 24 + 8, UINT64_C(0x40001008)); dbg_w64(ld + 0x100 + 24 + 16, 4U);
        memcpy(ld + 0x140, "\0_dl_debug_state\0", 17U);
        memcpy(ld + 0x180, "\0.symtab\0.strtab\0.shstrtab\0", 27U);
        /* Shdrs: [0] NULL, [1] .symtab, [2] .strtab, [3] .shstrtab */
        dbg_w32(ld + 0x240, 1U); dbg_w32(ld + 0x244, DBG_SHT_SYMTAB);
        dbg_w64(ld + 0x258, 0x100U); dbg_w64(ld + 0x260, 48U); dbg_w32(ld + 0x268, 2U); dbg_w32(ld + 0x26c, 1U); dbg_w64(ld + 0x278, 24U);
        dbg_w32(ld + 0x280, 9U); dbg_w32(ld + 0x284, DBG_SHT_STRTAB);
        dbg_w64(ld + 0x298, 0x140U); dbg_w64(ld + 0x2a0, 32U);
        dbg_w32(ld + 0x2c0, 17U); dbg_w32(ld + 0x2c4, DBG_SHT_STRTAB);
        dbg_w64(ld + 0x2d8, 0x180U); dbg_w64(ld + 0x2e0, 27U);
        FILE *lf = fopen(ld_path, "wb");
        CHECK(lf != NULL && fwrite(ld, 1U, sizeof(ld), lf) == sizeof(ld));
        fclose(lf);
    }

    /* Build synthetic PIE ET_DYN with PT_INTERP -> ld_path, .symtab (helper@0x180, main@0x200),
     * and standard DWARF v4 .debug_line with include_directories + file_names! */
    uint8_t pie[4096];
    memset(pie, 0, sizeof(pie));
    {
        size_t interp_off = 64U + 2U * 56U;
        size_t interp_len = strlen(ld_path) + 1U;
        pie[0] = 0x7fU; pie[1] = 'E'; pie[2] = 'L'; pie[3] = 'F'; pie[4] = 2U; pie[5] = 1U; pie[6] = 1U;
        dbg_w16(pie + 16, DBG_ET_DYN); dbg_w16(pie + 18, DBG_EM_RISCV); dbg_w32(pie + 20, 1U);
        dbg_w64(pie + 24, 0x200U); /* e_entry = main */
        dbg_w64(pie + 32, 64U);    /* e_phoff */
        dbg_w64(pie + 40, 0x900U); /* e_shoff */
        dbg_w16(pie + 52, 64U); dbg_w16(pie + 54, 56U); dbg_w16(pie + 56, 2U);
        dbg_w16(pie + 58, 64U); dbg_w16(pie + 60, 6U); dbg_w16(pie + 62, 5U);
        /* Phdr[0]: PT_INTERP */
        dbg_w32(pie + 64, DBG_PT_INTERP); dbg_w32(pie + 68, DBG_PF_R);
        dbg_w64(pie + 72, interp_off); dbg_w64(pie + 80, interp_off); dbg_w64(pie + 88, interp_off);
        dbg_w64(pie + 96, interp_len); dbg_w64(pie + 104, interp_len); dbg_w64(pie + 112, 1U);
        /* Phdr[1]: PT_LOAD [0, 0x400) RX */
        dbg_w32(pie + 120, DBG_PT_LOAD); dbg_w32(pie + 124, DBG_PF_R | DBG_PF_X);
        dbg_w64(pie + 152, 0x400U); dbg_w64(pie + 160, 0x400U); dbg_w64(pie + 168, 4096U);
        memcpy(pie + interp_off, ld_path, interp_len);

        /* .text: helper@0x180, main@0x200 */
        dbg_w32(pie + 0x180, 0xff010113U); /* addi sp, sp, -16 */
        dbg_w32(pie + 0x184, 0x00113423U); /* sd ra, 8(sp) */
        dbg_w32(pie + 0x188, 0x00813023U); /* sd s0, 0(sp) */
        dbg_w32(pie + 0x18c, 0x01010413U); /* addi s0, sp, 16 */
        dbg_w32(pie + 0x190, 0x00150513U); /* addi a0, a0, 1   (line 3) */
        dbg_w32(pie + 0x194, 0x00813083U); /* ld ra, 8(sp)     (line 4) */
        dbg_w32(pie + 0x198, 0x00013403U); /* ld s0, 0(sp) */
        dbg_w32(pie + 0x19c, 0x01010113U); /* addi sp, sp, 16 */
        dbg_w32(pie + 0x1a0, 0x00008067U); /* ret */
        dbg_w32(pie + 0x1fc, 0x00000013U); /* _start: nop -> falls through to main@0x200 */

        dbg_w32(pie + 0x200, 0xff010113U); /* addi sp, sp, -16 */
        dbg_w32(pie + 0x204, 0x00113423U); /* sd ra, 8(sp) */
        dbg_w32(pie + 0x208, 0x00813023U); /* sd s0, 0(sp) */
        dbg_w32(pie + 0x20c, 0x01010413U); /* addi s0, sp, 16 */
        dbg_w32(pie + 0x210, enc_j_ra(-144)); /* jal ra, helper (line 7) */
        dbg_w32(pie + 0x214, enc_j_ra(-148)); /* jal ra, helper (line 8) */
        dbg_w32(pie + 0x218, 0x00250513U); /* addi a0, a0, 2   (line 9) */
        dbg_w32(pie + 0x21c, 0x00813083U); /* ld ra, 8(sp)     (line 10) */
        dbg_w32(pie + 0x220, 0x00013403U); /* ld s0, 0(sp) */
        dbg_w32(pie + 0x224, 0x01010113U); /* addi sp, sp, 16 */
        dbg_w32(pie + 0x228, 0x00008067U); /* ret */

        /* .symtab at 0x400 (3 entries: NULL, local helper@0x180, global main@0x200) */
        dbg_w32(pie + 0x400 + 24, 1U); pie[0x400 + 24 + 4] = 0x02U; dbg_w16(pie + 0x400 + 24 + 6, 1U);
        dbg_w64(pie + 0x400 + 24 + 8, 0x180U); dbg_w64(pie + 0x400 + 24 + 16, 36U);
        dbg_w32(pie + 0x400 + 48, 8U); pie[0x400 + 48 + 4] = 0x12U; dbg_w16(pie + 0x400 + 48 + 6, 1U);
        dbg_w64(pie + 0x400 + 48 + 8, 0x200U); dbg_w64(pie + 0x400 + 48 + 16, 44U);
        memcpy(pie + 0x480, "\0helper\0main\0", 13U);

        /* DWARF v4 .debug_line at 0x500 using include_directories = {dir}, file_names = {"demo.c", dir=1} */
        uint8_t *dl = pie + 0x500;
        size_t p = 0U;
        p += 4U; /* unit_length */
        dbg_w16(dl + p, 4U); p += 2U;
        p += 4U; /* header_length */
        dl[p++] = 2U; dl[p++] = 1U; dl[p++] = 1U; dl[p++] = (uint8_t)(int8_t)-5; dl[p++] = 14U; dl[p++] = 13U;
        static const uint8_t slens[12] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
        memcpy(dl + p, slens, 12U); p += 12U;
        memcpy(dl + p, dir, strlen(dir) + 1U); p += strlen(dir) + 1U;
        dl[p++] = 0U; /* end include_directories */
        memcpy(dl + p, "demo.c", 7U); p += 7U;
        dl[p++] = 1U; dl[p++] = 0U; dl[p++] = 0U; /* dir_idx=1, mtime=0, size=0 */
        dl[p++] = 0U; /* end file_names */
        dbg_w32(dl + 6U, (uint32_t)(p - 10U));

        /* Program rows:
         * 0x180 line 2 (is_stmt=0), 0x190 line 3 (is_stmt=1), 0x194 line 4 (is_stmt=1),
         * 0x200 line 6 (is_stmt=0), 0x210 line 7 (is_stmt=1), 0x214 line 8, 0x218 line 9, 0x21c line 10, 0x22c end_seq */
        dl[p++] = 0U; dl[p++] = 9U; dl[p++] = 2U; dbg_w64(dl + p, 0x180U); p += 8U;
        dl[p++] = 6U; /* negate_stmt -> 0 */
        dl[p++] = 3U; dl[p++] = 1U; /* line += 1 -> 2 */
        dl[p++] = 1U; /* copy */
        dl[p++] = 6U; /* negate_stmt -> 1 */
        dl[p++] = 2U; dl[p++] = 8U; /* pc += 16 -> 0x190 */
        dl[p++] = 3U; dl[p++] = 1U; /* line -> 3 */
        dl[p++] = 1U;
        dl[p++] = 2U; dl[p++] = 2U; /* pc += 4 -> 0x194 */
        dl[p++] = 3U; dl[p++] = 1U; /* line -> 4 */
        dl[p++] = 1U;
        dl[p++] = 6U; /* negate_stmt -> 0 */
        dl[p++] = 9U; dbg_w16(dl + p, 0x6cU); p += 2U; /* fixed_advance_pc -> 0x200 */
        dl[p++] = 3U; dl[p++] = 2U; /* line -> 6 */
        dl[p++] = 1U;
        dl[p++] = 6U; /* negate_stmt -> 1 */
        dl[p++] = (uint8_t)(13 + (1 + 5) + 14 * 8); /* special: da=8(+16 -> 0x210), dl=+1(line 7) */
        dl[p++] = (uint8_t)(13 + (1 + 5) + 14 * 2); /* special: da=2(+4 -> 0x214), dl=+1(line 8) */
        dl[p++] = (uint8_t)(13 + (1 + 5) + 14 * 2); /* special: da=2(+4 -> 0x218), dl=+1(line 9) */
        dl[p++] = (uint8_t)(13 + (1 + 5) + 14 * 2); /* special: da=2(+4 -> 0x21c), dl=+1(line 10) */
        dl[p++] = 2U; dl[p++] = 8U; /* pc += 16 -> 0x22c */
        dl[p++] = 0U; dl[p++] = 1U; dl[p++] = 1U; /* DW_LNE_end_sequence */
        dbg_w32(dl, (uint32_t)(p - 4U));
        size_t dl_len = p;

        memcpy(pie + 0x800, "\0.text\0.symtab\0.strtab\0.debug_line\0.shstrtab\0", 46U);
        /* Section headers at 0x900: [0] NULL, [1] .text, [2] .symtab, [3] .strtab, [4] .debug_line, [5] .shstrtab */
        uint8_t *sh = pie + 0x900;
        dbg_w32(sh + 64, 1U); dbg_w32(sh + 68, DBG_SHT_PROGBITS); dbg_w64(sh + 72, 6U);
        dbg_w64(sh + 80, 0x180U); dbg_w64(sh + 88, 0x180U); dbg_w64(sh + 96, 0xacU);
        dbg_w32(sh + 128, 7U); dbg_w32(sh + 132, DBG_SHT_SYMTAB);
        dbg_w64(sh + 152, 0x400U); dbg_w64(sh + 160, 72U); dbg_w32(sh + 168, 3U); dbg_w32(sh + 172, 2U); dbg_w64(sh + 184, 24U);
        dbg_w32(sh + 192, 15U); dbg_w32(sh + 196, DBG_SHT_STRTAB);
        dbg_w64(sh + 216, 0x480U); dbg_w64(sh + 224, 16U);
        dbg_w32(sh + 256, 23U); dbg_w32(sh + 260, DBG_SHT_PROGBITS);
        dbg_w64(sh + 280, 0x500U); dbg_w64(sh + 288, dl_len);
        dbg_w32(sh + 320, 35U); dbg_w32(sh + 324, DBG_SHT_STRTAB);
        dbg_w64(sh + 344, 0x800U); dbg_w64(sh + 352, 46U);

        FILE *pf = fopen(pie_path, "wb");
        CHECK(pf != NULL && fwrite(pie, 1U, sizeof(pie), pf) == sizeof(pie));
        fclose(pf);
    }

    /* 2. Direct DWARF decoder assertions (exact, basename, next-stmt, out-of-range, malformed) */
    {
        struct dbg_elf elf;
        const char *rf = NULL;
        uint32_t rl = 0U;
        uint64_t ra = 0U;
        bool is_st = false;

        CHECK(dbg_elf_load(pie_path, &elf));
        CHECK(elf.dwarf_file_count == 1U && strcmp(elf.dwarf_files[0], src_path) == 0);
        CHECK(dbg_elf_find_line_by_addr(&elf, 0x190U, &rf, &rl, &is_st));
        CHECK(strcmp(rf, src_path) == 0 && rl == 3U && is_st);
        CHECK(dbg_elf_find_line_by_addr(&elf, 0x184U, &rf, &rl, &is_st));
        CHECK(rl == 2U && !is_st);
        CHECK(!dbg_elf_find_line_by_addr(&elf, 0x22cU, &rf, &rl, NULL)); /* at end_seq */
        CHECK(dbg_elf_find_addr_by_line(&elf, "demo.c", 3U, &ra, &rf, &rl) && ra == 0x190U && rl == 3U);
        CHECK(dbg_elf_find_addr_by_line(&elf, "demo.c", 5U, &ra, &rf, &rl) && ra == 0x210U && rl == 7U);
        dbg_elf_free(&elf);

        /* Corrupt .debug_line unit_length must fail gracefully without OOB */
        uint8_t bad_pie[sizeof(pie)];
        memcpy(bad_pie, pie, sizeof(pie));
        dbg_w32(bad_pie + 0x500, 0x7fffffffU);
        CHECK(dbg_elf_parse(bad_pie, sizeof(bad_pie), &elf));
        CHECK(elf.dwarf_line_count == 0U);
        dbg_elf_free(&elf);
    }

    /* 3. Live PIE ASLR mdb test: b demo.c:3 -> run -> bt -> list -> finish -> del 1 -> next -> c */
    struct mock_pie_ctx ctx;
    struct dbg_target_ops ops = {
        .ctx = &ctx,
        .getregs = mp_getregs,
        .setregs = mp_setregs,
        .peek = mp_peek,
        .poke = mp_poke,
        .cont = mp_cont,
        .kill_target = mp_kill,
        .wait_stop = mp_wait,
        .spawn_traced = mp_spawn,
    };
    memset(&ctx, 0, sizeof(ctx));
    ctx.ld_base = UINT64_C(0x40001000);
    dbg_w32(ctx.ld_text + 0U, 0x00000013U); /* nop */
    dbg_w32(ctx.ld_text + 8U, 0x00008067U); /* _dl_debug_state: ret */
    dbg_w32(ctx.ld_text + 12U, 0x00000013U);
    ctx.pie_bias = UINT64_C(0x40a12000);
    ctx.pie_entry = ctx.pie_bias + 0x200U;
    ctx.stack_base = UINT64_C(0x7fff0000);
    memcpy(ctx.pie_text, pie + 0x180U, 0x100U);

    FILE *of = fopen(out_path, "wb+");
    CHECK(of != NULL);
    {
        char *av[] = {
            "mdb", "-b",
            "-ex", "b demo.c:3",
            "-ex", "run",
            "-ex", "bt",
            "-ex", "list",
            "-ex", "finish",
            "-ex", "del 1",
            "-ex", "next",
            "-ex", "c",
            pie_path, NULL,
        };
        CHECK(dbg_mdb_run(&ops, 19, av, stdin, of) == 0);
    }
    rewind(of);
    char buf[4096];
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, of);
    buf[n] = '\0';
    fclose(of);

    CHECK(strstr(buf, "Breakpoint 1 hit at 0x0000000040a12190 <helper+0x10> at ") != NULL);
    CHECK(strstr(buf, "demo.c:3") != NULL);
    CHECK(strstr(buf, "#0  0x0000000040a12190 <helper+0x10> at ") != NULL);
    CHECK(strstr(buf, "#1  0x0000000040a12210 <main+0x10> at ") != NULL);
    CHECK(strstr(buf, "demo.c:7") != NULL);
    CHECK(strstr(buf, "=>    3\t  int y = x + 1;") != NULL);
    CHECK(strstr(buf, "0x0000000040a12214 <main+0x14> at ") != NULL); /* finish landed on line 8 */
    CHECK(strstr(buf, "demo.c:8") != NULL);
    CHECK(strstr(buf, "0x0000000040a12218 <main+0x18> at ") != NULL); /* next stepped over 2nd helper() to line 9 */
    CHECK(strstr(buf, "demo.c:9") != NULL);
    CHECK(strstr(buf, "Process 99 exited with status 4") != NULL);

    /* 4. Live PIE ASLR start + step into helper (skipping !is_stmt prologue!) */
    memset(ctx.stack, 0, sizeof(ctx.stack));
    memcpy(ctx.pie_text, pie + 0x180U, 0x100U);
    of = fopen(out_path, "wb+");
    CHECK(of != NULL);
    {
        char *av[] = {
            "mdb", "-b",
            "-ex", "start",
            "-ex", "step",
            "-ex", "step",
            "-ex", "c",
            pie_path, NULL,
        };
        CHECK(dbg_mdb_run(&ops, 11, av, stdin, of) == 0);
    }
    rewind(of);
    n = fread(buf, 1U, sizeof(buf) - 1U, of);
    buf[n] = '\0';
    fclose(of);
    CHECK(strstr(buf, "0x0000000040a12200 <main> at ") != NULL);       /* start stopped at PIE main */
    CHECK(strstr(buf, "0x0000000040a12210 <main+0x10> at ") != NULL);  /* 1st step -> line 7 */
    CHECK(strstr(buf, "0x0000000040a12190 <helper+0x10> at ") != NULL);/* 2nd step -> inside helper line 3 (past prologue!) */
    CHECK(strstr(buf, "Process 99 exited with status 4") != NULL);

    /* 4b. Live PIE with distinct crt0 _start (e_entry != main): `start` must stop at main. */
    memset(ctx.stack, 0, sizeof(ctx.stack));
    memcpy(ctx.pie_text, pie + 0x180U, 0x100U);
    ctx.pie_entry = ctx.pie_bias + 0x1fcU;
    of = fopen(out_path, "wb+");
    CHECK(of != NULL);
    {
        char *av[] = {"mdb", "-b", "-ex", "start", "-ex", "c", pie_path, NULL};
        CHECK(dbg_mdb_run(&ops, 7, av, stdin, of) == 0);
    }
    rewind(of);
    n = fread(buf, 1U, sizeof(buf) - 1U, of);
    buf[n] = '\0';
    fclose(of);
    ctx.pie_entry = ctx.pie_bias + 0x200U;
    CHECK(strstr(buf, "0x0000000040a12200 <main> at ") != NULL);
    CHECK(strstr(buf, "Process 99 exited with status 4") != NULL);

    /* 4c. Malformed (SHN_ABS / odd) main symbol in .symtab must fall back to m->pie_entry. */
    {
        char bad_pie_path[256];
        uint8_t bad_pie[4096];

        memcpy(bad_pie, pie, sizeof(pie));
        dbg_w16(bad_pie + 0x400 + 48 + 6, 0xfff1U); /* SHN_ABS */
        dbg_w64(bad_pie + 0x400 + 48 + 8, 0x201U);  /* odd unaligned value */
        snprintf(bad_pie_path, sizeof(bad_pie_path), "%s/bad_main_pie", dir);
        FILE *bf = fopen(bad_pie_path, "wb");
        CHECK(bf != NULL && fwrite(bad_pie, 1U, sizeof(bad_pie), bf) == sizeof(bad_pie));
        fclose(bf);

        memset(ctx.stack, 0, sizeof(ctx.stack));
        memcpy(ctx.pie_text, bad_pie + 0x180U, 0x100U);
        ctx.pie_entry = ctx.pie_bias + 0x1fcU;
        of = fopen(out_path, "wb+");
        CHECK(of != NULL);
        {
            char *av[] = {"mdb", "-b", "-ex", "start", "-ex", "c", bad_pie_path, NULL};
            CHECK(dbg_mdb_run(&ops, 7, av, stdin, of) == 0);
        }
        rewind(of);
        n = fread(buf, 1U, sizeof(buf) - 1U, of);
        buf[n] = '\0';
        fclose(of);
        (void)unlink(bad_pie_path);
        ctx.pie_entry = ctx.pie_bias + 0x200U;
        CHECK(strstr(buf, "0x0000000040a121fc") != NULL);
        CHECK(strstr(buf, "Process 99 exited with status 4") != NULL);
    }

    /* 5. Review regressions:
     *    (a) finish from function prologue (b helper -> finish lands at main line 8, NOT exit/ld.so);
     *    (b) b 999 (decimal beyond EOF) rejected instead of setting raw BP at 0x3e7;
     *    (c) list 1 displays line 1 literally;
     *    (d) post-exit reset restores pending unrelocated BPs + offline disas + clean re-run at new ASLR bias. */
    memset(ctx.stack, 0, sizeof(ctx.stack));
    memcpy(ctx.pie_text, pie + 0x180U, 0x100U);
    of = fopen(out_path, "wb+");
    CHECK(of != NULL);
    {
        char *av[] = {
            "mdb", "-b",
            "-ex", "b 999",
            "-ex", "list 1",
            "-ex", "b helper",
            "-ex", "run",
            "-ex", "finish",
            "-ex", "del 1",
            "-ex", "c",
            "-ex", "info break",
            "-ex", "b demo.c:3",
            "-ex", "disas main 2",
            pie_path, NULL,
        };
        CHECK(dbg_mdb_run(&ops, 23, av, stdin, of) == 0);
    }
    rewind(of);
    n = fread(buf, 1U, sizeof(buf) - 1U, of);
    buf[n] = '\0';
    fclose(of);
    CHECK(strstr(buf, "Invalid breakpoint target.") != NULL);
    CHECK(strstr(buf, "   1\t/* demo */") != NULL);
    CHECK(strstr(buf, "Breakpoint 1 hit at 0x0000000040a12180 <helper>") != NULL);
    CHECK(strstr(buf, "0x0000000040a12214 <main+0x14> at ") != NULL); /* finish from prologue -> main line 8! */
    CHECK(strstr(buf, "Process 99 exited with status 4") != NULL);
    CHECK(strstr(buf, "Breakpoint 2 at 0x0000000000000190 <helper+0x10>") != NULL); /* post-exit unrelocated! */
    CHECK(strstr(buf, "0x0000000000000200:\taddi sp, sp, -16") != NULL); /* offline disas works post-exit! */

    /* 6. DWARF decoder edge-case regressions: empty [A, A) end_seq must NOT match,
     *    out-of-order sequences sorted for binary search, huge SLEB128/ULEB128 safe under UBSan! */
    {
        uint8_t epie[sizeof(pie)];
        memcpy(epie, pie, sizeof(pie));
        uint8_t *dl = epie + 0x500;
        size_t p = 10U;
        dl[p++] = 2U; dl[p++] = 1U; dl[p++] = 1U; dl[p++] = (uint8_t)(int8_t)-5; dl[p++] = 14U; dl[p++] = 13U;
        static const uint8_t slens2[12] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
        memcpy(dl + p, slens2, 12U); p += 12U;
        dl[p++] = 0U;
        memcpy(dl + p, "edge.c", 7U); p += 7U;
        dl[p++] = 0U; dl[p++] = 0U; dl[p++] = 0U;
        dl[p++] = 0U;
        dbg_w32(dl + 6U, (uint32_t)(p - 10U));

        /* Seq 1 (higher addr 0x300..0x310, line 20) emitted BEFORE Seq 2 (0x100..0x110, line 10) */
        dl[p++] = 0U; dl[p++] = 9U; dl[p++] = 2U; dbg_w64(dl + p, 0x300U); p += 8U;
        dl[p++] = 3U; dl[p++] = 19U; dl[p++] = 1U;
        dl[p++] = 2U; dl[p++] = 8U;
        dl[p++] = 0U; dl[p++] = 1U; dl[p++] = 1U;

        /* Seq 2: empty [0x200, 0x200) terminated immediately at 0x200 */
        dl[p++] = 0U; dl[p++] = 9U; dl[p++] = 2U; dbg_w64(dl + p, 0x200U); p += 8U;
        dl[p++] = 1U;
        dl[p++] = 0U; dl[p++] = 1U; dl[p++] = 1U;

        /* Seq 3: lower addr 0x100..0x110, line 10 + UBSan-stress INT64_MAX line delta + uval>UINT32_MAX file */
        dl[p++] = 0U; dl[p++] = 9U; dl[p++] = 2U; dbg_w64(dl + p, 0x100U); p += 8U;
        dl[p++] = 3U; dl[p++] = 9U; dl[p++] = 1U;
        /* Huge SLEB128 (+INT64_MAX) + copy (must be safely skipped without UBSan signed overflow!) */
        dl[p++] = 3U;
        for (int k = 0; k < 9; ++k) dl[p++] = 0xffU;
        dl[p++] = 0x00U;
        dl[p++] = 1U;
        /* File index > UINT32_MAX (0x100000001 -> must NOT truncate to 1!) */
        dl[p++] = 4U; dl[p++] = 0x81U; dl[p++] = 0x80U; dl[p++] = 0x80U; dl[p++] = 0x80U; dl[p++] = 0x10U;
        dl[p++] = 3U; dl[p++] = 0U; dl[p++] = 1U;
        dl[p++] = 2U; dl[p++] = 8U;
        dl[p++] = 0U; dl[p++] = 1U; dl[p++] = 1U;

        dbg_w32(dl, (uint32_t)(p - 4U));
        dbg_w64(epie + 0x900 + 288, p);

        struct dbg_elf eelf;
        const char *ef = NULL;
        uint32_t el = 0U;
        CHECK(dbg_elf_parse(epie, sizeof(epie), &eelf));
        CHECK(dbg_elf_find_line_by_addr(&eelf, 0x104U, &ef, &el, NULL) && el == 10U);
        CHECK(!dbg_elf_find_line_by_addr(&eelf, 0x200U, &ef, &el, NULL)); /* empty [0x200,0x200) must NOT match! */
        CHECK(dbg_elf_find_line_by_addr(&eelf, 0x304U, &ef, &el, NULL) && el == 20U);
        dbg_elf_free(&eelf);
    }

    unlink(src_path);
    unlink(ld_path);
    unlink(pie_path);
    unlink(out_path);
    rmdir(dir);
    return true;
}

int main(void)
{
    if (!test_rv64_disas_and_next_pc()) {
        return 1;
    }
    if (!test_zero_offset_dyn_symbol_lookup()) {
        return 1;
    }
    if (!test_readelf_objdump_and_core_mdb()) {
        return 1;
    }
    if (!test_strace_engine()) {
        return 1;
    }
    if (!test_mdb_live_breakpoints_and_singlestep()) {
        return 1;
    }
    if (!test_perf_and_vmstat()) {
        return 1;
    }
    if (!test_ldd_and_readelf_dynamic()) {
        return 1;
    }
    if (!test_sandbox_cli()) {
        return 1;
    }
    if (!test_dwarf_and_mdb_source_debugging()) {
        return 1;
    }
    printf("posix_dbg_utils_test: PASS\n");
    return 0;
}
