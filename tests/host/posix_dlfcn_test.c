#include "lib/posix/posix_dlfcn_core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    for (size_t i = 0; i < 4; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xffU);
    }
}

static void put_u64(uint8_t *p, uint64_t v)
{
    for (size_t i = 0; i < 8; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xffU);
    }
}

static uint64_t get_u64(const uint8_t *p)
{
    uint64_t v = 0;

    for (size_t i = 0; i < 8; ++i) {
        v |= ((uint64_t)p[i]) << (i * 8U);
    }
    return v;
}

/*
 * Build a valid minimal RISC-V64 ELF64 ET_DYN image with:
 * - Page 0 [0x0000..0x1000): R  (ELF hdr, phdrs, .dynsym, .dynstr, .hash, .gnu.hash, .rela.dyn, .rela.plt)
 * - Page 1 [0x1000..0x2000): RX (.text)
 * - Page 2 [0x2000..0x3000): RW -> RELRO R (.dynamic, .init_array, .fini_array, .got)
 * - Page 3 [0x3000..0x4000): RW (.data, .got.plt, COPY dest)
 */
static size_t build_synthetic_so(uint8_t *buf, size_t cap, bool use_gnu_hash, bool with_bad_sym)
{
    enum {
        IMAGE_SZ = 0x4000,
        OFF_PHDR = 64,
        PHNUM = 6,
        OFF_SYMTAB = 0x200,
        OFF_STRTAB = 0x300,
        OFF_HASH = 0x400,
        OFF_GNUHASH = 0x480,
        OFF_RELA = 0x500,
        OFF_JMPREL = 0x600,
        OFF_TEXT = 0x1000,
        OFF_DYN = 0x2000,
        OFF_INIT_ARR = 0x2200,
        OFF_FINI_ARR = 0x2208,
        OFF_GOT = 0x2210,
        OFF_DATA = 0x3000,
        OFF_GOTPLT = 0x3020,
        OFF_COPY_DST = 0x3040,
    };

    if (cap < IMAGE_SZ) {
        return 0;
    }
    memset(buf, 0, IMAGE_SZ);

    /* ELF64 header */
    buf[0] = 0x7fU; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
    buf[4] = 2; /* ELFCLASS64 */
    buf[5] = 1; /* ELFDATA2LSB */
    buf[6] = 1; /* EV_CURRENT */
    put_u16(buf + 16, 3);   /* ET_DYN */
    put_u16(buf + 18, 243); /* EM_RISCV */
    put_u32(buf + 20, 1);   /* EV_CURRENT */
    put_u64(buf + 32, OFF_PHDR);
    put_u16(buf + 52, 64);
    put_u16(buf + 54, 56);
    put_u16(buf + 56, PHNUM);

    /* Program headers */
    struct {
        uint32_t type, flags;
        uint64_t off, va, filesz, memsz, align;
    } phs[PHNUM] = {
        {1, 4, 0x0000, 0x0000, 0x0700, 0x0700, 0x1000},            /* PT_LOAD R */
        {1, 5, 0x1000, 0x1000, 0x0100, 0x0100, 0x1000},            /* PT_LOAD RX */
        {1, 6, 0x2000, 0x2000, 0x0300, 0x1000, 0x1000},            /* PT_LOAD RW (RELRO) */
        {1, 6, 0x3000, 0x3000, 0x0100, 0x0200, 0x1000},            /* PT_LOAD RW */
        {2, 6, OFF_DYN, OFF_DYN, 0x0200, 0x0200, 8},               /* PT_DYNAMIC */
        {0x6474e552U, 4, 0x2000, 0x2000, 0x1000, 0x1000, 1},       /* PT_GNU_RELRO */
    };
    for (size_t i = 0; i < PHNUM; ++i) {
        uint8_t *p = buf + OFF_PHDR + i * 56U;

        put_u32(p + 0, phs[i].type);
        put_u32(p + 4, phs[i].flags);
        put_u64(p + 8, phs[i].off);
        put_u64(p + 16, phs[i].va);
        put_u64(p + 24, phs[i].va);
        put_u64(p + 32, phs[i].filesz);
        put_u64(p + 40, phs[i].memsz);
        put_u64(p + 48, phs[i].align);
    }

    /* .dynstr */
    const char *strs[] = {
        "",            /* 0 */
        "ext_fn",      /* 1 */
        "weak_undef",  /* 2 */
        "ext_copy",    /* 3 */
        "exp_func",    /* 4 */
        "exp_data",    /* 5 */
        "libdep.so",   /* 6 */
        "libsyn.so",   /* 7 */
        "/lib",        /* 8 */
        "missing_sym", /* 9 */
    };
    uint32_t soff[10];
    uint32_t pos = 0;

    for (size_t i = 0; i < 10; ++i) {
        size_t n = strlen(strs[i]) + 1U;

        soff[i] = pos;
        memcpy(buf + OFF_STRTAB + pos, strs[i], n);
        pos += (uint32_t)n;
    }

    /* .dynsym: 6 entries (0=UNDEF, 1=ext_fn UNDEF, 2=weak_undef WEAK UNDEF, 3=ext_copy UNDEF, 4=exp_func DEF, 5=exp_data DEF) */
    /* sym 1: ext_fn (GLOBAL UNDEF) */
    put_u32(buf + OFF_SYMTAB + 1 * 24 + 0, soff[with_bad_sym ? 9 : 1]);
    buf[OFF_SYMTAB + 1 * 24 + 4] = (uint8_t)((1U << 4) | 2U); /* STB_GLOBAL | STT_FUNC */
    put_u16(buf + OFF_SYMTAB + 1 * 24 + 6, 0);

    /* sym 2: weak_undef (WEAK UNDEF) */
    put_u32(buf + OFF_SYMTAB + 2 * 24 + 0, soff[2]);
    buf[OFF_SYMTAB + 2 * 24 + 4] = (uint8_t)((2U << 4) | 2U); /* STB_WEAK */
    put_u16(buf + OFF_SYMTAB + 2 * 24 + 6, 0);

    /* sym 3: ext_copy (GLOBAL UNDEF, size 8) */
    put_u32(buf + OFF_SYMTAB + 3 * 24 + 0, soff[3]);
    buf[OFF_SYMTAB + 3 * 24 + 4] = (uint8_t)((1U << 4) | 1U); /* STB_GLOBAL | STT_OBJECT */
    put_u16(buf + OFF_SYMTAB + 3 * 24 + 6, 0);
    put_u64(buf + OFF_SYMTAB + 3 * 24 + 16, 8);

    /* sym 4: exp_func (GLOBAL DEF @ 0x1010, size 16) */
    put_u32(buf + OFF_SYMTAB + 4 * 24 + 0, soff[4]);
    buf[OFF_SYMTAB + 4 * 24 + 4] = (uint8_t)((1U << 4) | 2U);
    put_u16(buf + OFF_SYMTAB + 4 * 24 + 6, 2);
    put_u64(buf + OFF_SYMTAB + 4 * 24 + 8, OFF_TEXT + 0x10);
    put_u64(buf + OFF_SYMTAB + 4 * 24 + 16, 16);

    /* sym 5: exp_data (WEAK DEF @ 0x3000, size 8) */
    put_u32(buf + OFF_SYMTAB + 5 * 24 + 0, soff[5]);
    buf[OFF_SYMTAB + 5 * 24 + 4] = (uint8_t)((2U << 4) | 1U);
    put_u16(buf + OFF_SYMTAB + 5 * 24 + 6, 4);
    put_u64(buf + OFF_SYMTAB + 5 * 24 + 8, OFF_DATA);
    put_u64(buf + OFF_SYMTAB + 5 * 24 + 16, 8);

    /* SysV .hash (nbucket=1, nchain=6; bucket[0]=4 -> chain[4]=5 -> chain[5]=0) */
    put_u32(buf + OFF_HASH + 0, 1);
    put_u32(buf + OFF_HASH + 4, 6);
    put_u32(buf + OFF_HASH + 8, 4);
    put_u32(buf + OFF_HASH + 12 + 4 * 4, 5);
    put_u32(buf + OFF_HASH + 12 + 5 * 4, 0);

    /* .gnu.hash (nbuckets=1, symoffset=4, bloom_size=1, bloom_shift=6) */
    uint32_t gh4 = micros_dl_gnu_hash("exp_func");
    uint32_t gh5 = micros_dl_gnu_hash("exp_data");
    uint64_t bloom = (UINT64_C(1) << (gh4 & 63U)) | (UINT64_C(1) << ((gh4 >> 6) & 63U))
        | (UINT64_C(1) << (gh5 & 63U)) | (UINT64_C(1) << ((gh5 >> 6) & 63U));

    put_u32(buf + OFF_GNUHASH + 0, 1);
    put_u32(buf + OFF_GNUHASH + 4, 4);
    put_u32(buf + OFF_GNUHASH + 8, 1);
    put_u32(buf + OFF_GNUHASH + 12, 6);
    put_u64(buf + OFF_GNUHASH + 16, bloom);
    put_u32(buf + OFF_GNUHASH + 24, 4);                  /* bucket[0] = 4 */
    put_u32(buf + OFF_GNUHASH + 28, gh4 & ~UINT32_C(1)); /* chain[0] (sym 4), not last */
    put_u32(buf + OFF_GNUHASH + 32, gh5 | UINT32_C(1));  /* chain[1] (sym 5), last */

    /* .rela.dyn (5 entries): RELATIVE, R_RISCV_64 weak_undef, R_RISCV_COPY, R_RISCV_NONE, R_RISCV_64 exp_func */
    /* [0] R_RISCV_RELATIVE -> OFF_INIT_ARR = load_bias + 0x1020 */
    put_u64(buf + OFF_RELA + 0 * 24 + 0, OFF_INIT_ARR);
    put_u64(buf + OFF_RELA + 0 * 24 + 8, 3); /* R_RISCV_RELATIVE */
    put_u64(buf + OFF_RELA + 0 * 24 + 16, OFF_TEXT + 0x20);
    /* [1] R_RISCV_64 weak_undef -> OFF_GOT = 0 */
    put_u64(buf + OFF_RELA + 1 * 24 + 0, OFF_GOT);
    put_u64(buf + OFF_RELA + 1 * 24 + 8, ((uint64_t)2 << 32) | 2U);
    put_u64(buf + OFF_RELA + 1 * 24 + 16, 0);
    /* [2] R_RISCV_COPY ext_copy -> OFF_COPY_DST */
    put_u64(buf + OFF_RELA + 2 * 24 + 0, OFF_COPY_DST);
    put_u64(buf + OFF_RELA + 2 * 24 + 8, ((uint64_t)3 << 32) | 4U);
    put_u64(buf + OFF_RELA + 2 * 24 + 16, 0);
    /* [3] R_RISCV_NONE */
    put_u64(buf + OFF_RELA + 3 * 24 + 0, 0);
    put_u64(buf + OFF_RELA + 3 * 24 + 8, 0);
    /* [4] R_RISCV_64 exp_func + 4 -> OFF_FINI_ARR */
    put_u64(buf + OFF_RELA + 4 * 24 + 0, OFF_FINI_ARR);
    put_u64(buf + OFF_RELA + 4 * 24 + 8, ((uint64_t)4 << 32) | 2U);
    put_u64(buf + OFF_RELA + 4 * 24 + 16, 4);

    /* .rela.plt (1 entry): R_RISCV_JUMP_SLOT ext_fn -> OFF_GOTPLT */
    put_u64(buf + OFF_JMPREL + 0, OFF_GOTPLT);
    put_u64(buf + OFF_JMPREL + 8, ((uint64_t)1 << 32) | 5U); /* R_RISCV_JUMP_SLOT */
    put_u64(buf + OFF_JMPREL + 16, 0);

    /* .dynamic */
    struct { uint64_t tag, val; } dyns[] = {
        {1, soff[6]},                         /* DT_NEEDED */
        {14, soff[7]},                        /* DT_SONAME */
        {29, soff[8]},                        /* DT_RUNPATH */
        {6, OFF_SYMTAB},                      /* DT_SYMTAB */
        {11, 24},                             /* DT_SYMENT */
        {5, OFF_STRTAB},                      /* DT_STRTAB */
        {10, pos},                            /* DT_STRSZ */
        {use_gnu_hash ? 0x6ffffef5U : 4U, use_gnu_hash ? OFF_GNUHASH : OFF_HASH},
        {7, OFF_RELA},                        /* DT_RELA */
        {8, 5 * 24},                          /* DT_RELASZ */
        {9, 24},                              /* DT_RELAENT */
        {23, OFF_JMPREL},                     /* DT_JMPREL */
        {2, 24},                              /* DT_PLTRELSZ */
        {20, 7},                              /* DT_PLTREL = DT_RELA */
        {25, OFF_INIT_ARR},                   /* DT_INIT_ARRAY */
        {27, 8},                              /* DT_INIT_ARRAYSZ */
        {26, OFF_FINI_ARR},                   /* DT_FINI_ARRAY */
        {28, 8},                              /* DT_FINI_ARRAYSZ */
        {0, 0},                               /* DT_NULL */
    };
    for (size_t i = 0; i < sizeof(dyns) / sizeof(dyns[0]); ++i) {
        put_u64(buf + OFF_DYN + i * 16U + 0, dyns[i].tag);
        put_u64(buf + OFF_DYN + i * 16U + 8, dyns[i].val);
    }

    return IMAGE_SZ;
}

static uint64_t g_copy_source = UINT64_C(0x1122334455667788);

static bool mock_resolver(
    void *ctx,
    const char *name,
    bool is_copy_reloc,
    uintptr_t *addr_out,
    uint64_t *size_out
)
{
    (void)ctx;
    if (strcmp(name, "ext_fn") == 0 && !is_copy_reloc) {
        *addr_out = (uintptr_t)0xdeadbeef0000ULL;
        *size_out = 16;
        return true;
    }
    if (strcmp(name, "ext_copy") == 0 && is_copy_reloc) {
        *addr_out = (uintptr_t)&g_copy_source;
        *size_out = sizeof(g_copy_source);
        return true;
    }
    if (strcmp(name, "exp_func") == 0 && !is_copy_reloc) {
        /* Used by STV_PROTECTED test to verify protected symbols are not preempted. */
        *addr_out = (uintptr_t)0xbaadf00d0000ULL;
        *size_out = 16;
        return true;
    }
    return false;
}

static int test_hashes(void)
{
    EXPECT_TRUE(micros_dl_elf_hash("printf") == UINT32_C(0x077905a6));
    EXPECT_TRUE(micros_dl_gnu_hash("printf") == UINT32_C(0x156b2bb8));
    EXPECT_TRUE(micros_dl_elf_hash("") == 0U);
    EXPECT_TRUE(micros_dl_gnu_hash("") == UINT32_C(5381));
    return 0;
}

static int test_valid_so(bool use_gnu_hash)
{
    uint8_t file_buf[0x4000];
    uint8_t mapped[0x4000];
    struct micros_dl_image_plan plan;
    struct micros_dl_dynamic_info dyn;
    struct micros_dl_protect_run runs[MICROS_DL_MAX_PROTECT_RUNS];
    size_t run_count = 0;
    char err[128];
    uintptr_t addr = 0;
    uint64_t sz = 0;
    uint8_t bind = 0;
    uintptr_t load_bias = (uintptr_t)0x40500000ULL;

    size_t fsz = build_synthetic_so(file_buf, sizeof(file_buf), use_gnu_hash, false);

    EXPECT_TRUE(fsz == sizeof(file_buf));
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(plan.load_count == 4);
    EXPECT_TRUE(plan.min_vaddr == 0 && plan.max_vaddr == 0x4000 && plan.map_size == 0x4000);
    EXPECT_TRUE(plan.has_dynamic && plan.has_relro);

    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    EXPECT_TRUE(dyn.needed_count == 1);
    EXPECT_TRUE(strcmp(micros_dl_dyn_string(mapped, &plan, &dyn, dyn.needed_offs[0]), "libdep.so") == 0);
    EXPECT_TRUE(strcmp(micros_dl_dyn_string(mapped, &plan, &dyn, dyn.soname_off), "libsyn.so") == 0);
    EXPECT_TRUE(strcmp(micros_dl_dyn_string(mapped, &plan, &dyn, dyn.runpath_off), "/lib") == 0);

    EXPECT_TRUE(micros_dl_lookup_symbol(mapped, &plan, &dyn, load_bias, "exp_func", &addr, &sz, &bind));
    EXPECT_TRUE(addr == load_bias + 0x1010 && sz == 16 && bind == MICROS_DL_STB_GLOBAL);
    EXPECT_TRUE(micros_dl_lookup_symbol(mapped, &plan, &dyn, load_bias, "exp_data", &addr, &sz, &bind));
    EXPECT_TRUE(addr == load_bias + 0x3000 && sz == 8 && bind == MICROS_DL_STB_WEAK);
    EXPECT_TRUE(!micros_dl_lookup_symbol(mapped, &plan, &dyn, load_bias, "ext_fn", &addr, &sz, &bind));
    EXPECT_TRUE(!micros_dl_lookup_symbol(mapped, &plan, &dyn, load_bias, "nope", &addr, &sz, &bind));

    /* dladdr reverse symbol lookup */
    {
        const char *sname = NULL;
        uintptr_t saddr = 0;

        EXPECT_TRUE(micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x1010, &sname, &saddr));
        EXPECT_TRUE(sname != NULL && strcmp(sname, "exp_func") == 0 && saddr == load_bias + 0x1010);
        EXPECT_TRUE(micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x101c, &sname, &saddr));
        EXPECT_TRUE(sname != NULL && strcmp(sname, "exp_func") == 0 && saddr == load_bias + 0x1010);
        EXPECT_TRUE(!micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x1020, &sname, &saddr));
        EXPECT_TRUE(micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x3004, &sname, &saddr));
        EXPECT_TRUE(sname != NULL && strcmp(sname, "exp_data") == 0 && saddr == load_bias + 0x3000);
        EXPECT_TRUE(!micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x0000, &sname, &saddr));
    }

    EXPECT_TRUE(micros_dl_apply_relocations(
        mapped, &plan, &dyn, load_bias, mock_resolver, NULL, err, sizeof(err)
    ));
    EXPECT_TRUE(get_u64(mapped + 0x2200) == (uint64_t)load_bias + 0x1020);
    /* exp_func is default-visibility global so mock_resolver preempts it -> 0xbaadf00d0000 + 4. */
    EXPECT_TRUE(get_u64(mapped + 0x2208) == UINT64_C(0xbaadf00d0004));
    EXPECT_TRUE(get_u64(mapped + 0x2210) == 0);
    EXPECT_TRUE(get_u64(mapped + 0x3020) == UINT64_C(0xdeadbeef0000));
    EXPECT_TRUE(get_u64(mapped + 0x3040) == g_copy_source);

    EXPECT_TRUE(micros_dl_build_protect_plan(
        &plan, runs, MICROS_DL_MAX_PROTECT_RUNS, &run_count, err, sizeof(err)
    ));
    EXPECT_TRUE(run_count == 4);
    EXPECT_TRUE(runs[0].offset == 0x0000 && runs[0].length == 0x1000 && runs[0].prot == MICROS_DL_PROT_READ);
    EXPECT_TRUE(runs[1].offset == 0x1000 && runs[1].length == 0x1000
        && runs[1].prot == (MICROS_DL_PROT_READ | MICROS_DL_PROT_EXEC));
    /* RELRO page downgraded from RW -> R */
    EXPECT_TRUE(runs[2].offset == 0x2000 && runs[2].length == 0x1000 && runs[2].prot == MICROS_DL_PROT_READ);
    EXPECT_TRUE(runs[3].offset == 0x3000 && runs[3].length == 0x1000
        && runs[3].prot == (MICROS_DL_PROT_READ | MICROS_DL_PROT_WRITE));
    return 0;
}

static int test_negative_cases(void)
{
    uint8_t file_buf[0x4000];
    uint8_t mapped[0x4000];
    struct micros_dl_image_plan plan;
    struct micros_dl_dynamic_info dyn;
    char err[128];

    /* 1. Undefined strong symbol fails cleanly */
    size_t fsz = build_synthetic_so(file_buf, sizeof(file_buf), true, true);
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_apply_relocations(
        mapped, &plan, &dyn, 0x40500000ULL, mock_resolver, NULL, err, sizeof(err)
    ));
    EXPECT_TRUE(strstr(err, "missing_sym") != NULL);

    /* 2. W^X violation (PF_W | PF_X on PT_LOAD) rejected */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u32(file_buf + 64 + 56 + 4, 7); /* PF_R | PF_W | PF_X */
    EXPECT_TRUE(!micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(strstr(err, "W^X") != NULL);

    /* 3. Text relocation (reloc targeting RX segment) rejected */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u64(file_buf + 0x500, 0x1008); /* inside RX page 0x1000 */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_apply_relocations(
        mapped, &plan, &dyn, 0x40500000ULL, mock_resolver, NULL, err, sizeof(err)
    ));

    /* 4. Cyclic SysV hash chain terminates without hanging */
    build_synthetic_so(file_buf, sizeof(file_buf), false, false);
    put_u32(file_buf + 0x400 + 12 + 4 * 4, 5);
    put_u32(file_buf + 0x400 + 12 + 5 * 4, 4); /* 4 -> 5 -> 4 cycle */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_lookup_symbol(mapped, &plan, &dyn, 0, "does_not_exist", NULL, NULL, NULL));

    /* 5. ET_EXEC rejected */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u16(file_buf + 16, 2);
    EXPECT_TRUE(!micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));

    /* 6. Overlapping PT_LOAD page ranges rejected */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u64(file_buf + 64 + 56 + 16, 0x0500); /* overlaps page 0 */
    put_u64(file_buf + 64 + 56 + 8, 0x0500);
    EXPECT_TRUE(!micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));

    /* 7. .gnu.hash bloom_shift >= 32 and symoffset == UINT32_MAX rejected cleanly (Finding 1) */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u32(file_buf + 0x480 + 12, 32U); /* bloom_shift = 32 */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));

    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u32(file_buf + 0x480 + 4, UINT32_MAX); /* symoffset = UINT32_MAX */
    put_u32(file_buf + 0x480 + 24, UINT32_MAX); /* bucket[0] = UINT32_MAX */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));

    /* 8. R_RISCV_COPY with r_sym==0, local sym, or oversized st_size rejected (Finding 2) */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u64(file_buf + 0x500 + 2 * 24 + 8, 4U); /* R_RISCV_COPY with r_sym=0 */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_apply_relocations(
        mapped, &plan, &dyn, 0x40500000ULL, mock_resolver, NULL, err, sizeof(err)
    ));

    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    file_buf[0x200 + 3 * 24 + 4] = 1U; /* STB_LOCAL on ext_copy */
    put_u16(file_buf + 0x200 + 3 * 24 + 6, 4); /* defined local */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    /* Local defined copy target must still resolve through resolver, not synthetic load_bias. */
    EXPECT_TRUE(micros_dl_apply_relocations(
        mapped, &plan, &dyn, 0x40500000ULL, mock_resolver, NULL, err, sizeof(err)
    ));

    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u64(file_buf + 0x200 + 3 * 24 + 16, 64); /* st_size=64 > sym_size=8 */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_apply_relocations(
        mapped, &plan, &dyn, 0x40500000ULL, mock_resolver, NULL, err, sizeof(err)
    ));

    /* 9. STV_HIDDEN hidden from lookup; STV_PROTECTED not preempted; SHN_ABS ignores load_bias (Finding 5) */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    file_buf[0x200 + 5 * 24 + 5] = 2U; /* exp_data = STV_HIDDEN */
    file_buf[0x200 + 4 * 24 + 5] = 3U; /* exp_func = STV_PROTECTED */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_lookup_symbol(mapped, &plan, &dyn, 0x40500000ULL, "exp_data", NULL, NULL, NULL));
    EXPECT_TRUE(micros_dl_apply_relocations(
        mapped, &plan, &dyn, 0x40500000ULL, mock_resolver, NULL, err, sizeof(err)
    ));
    /* Protected exp_func binds locally to load_bias + 0x1010 + addend 4, NOT mock_resolver 0xbaadf00d0000. */
    EXPECT_TRUE(get_u64(mapped + 0x2208) == UINT64_C(0x40501014));

    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u16(file_buf + 0x200 + 4 * 24 + 6, 0xfff1U); /* SHN_ABS */
    put_u64(file_buf + 0x200 + 4 * 24 + 8, 0x12345678ULL);
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));
    {
        uintptr_t abs_addr = 0;

        EXPECT_TRUE(micros_dl_lookup_symbol(mapped, &plan, &dyn, 0x40500000ULL, "exp_func", &abs_addr, NULL, NULL));
        EXPECT_TRUE(abs_addr == (uintptr_t)0x12345678ULL);
    }

    /* 10. DT_INIT in non-executable RW segment and DT_REL/DT_RELR rejected (Finding 6 & Polish 1/2) */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u64(file_buf + 0x2000 + 18 * 16 + 0, 12); /* DT_INIT (replaces DT_NULL) */
    put_u64(file_buf + 0x2000 + 18 * 16 + 8, 0x3000); /* inside RW page, not RX! */
    put_u64(file_buf + 0x2000 + 19 * 16 + 0, 0);
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));

    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u64(file_buf + 0x2000 + 18 * 16 + 0, 36); /* DT_RELR */
    put_u64(file_buf + 0x2000 + 18 * 16 + 8, 0x3000);
    put_u64(file_buf + 0x2000 + 19 * 16 + 0, 35); /* DT_RELRSZ */
    put_u64(file_buf + 0x2000 + 19 * 16 + 8, 8);
    put_u64(file_buf + 0x2000 + 20 * 16 + 0, 0);
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
    EXPECT_TRUE(!micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));

    /* 11. micros_dl_lookup_addr filters STT_TLS/STT_SECTION/STT_FILE/SHN_COMMON and out-of-range st_value */
    {
        const uintptr_t load_bias = (uintptr_t)0x40500000ULL;
        const char *sname = NULL;
        uintptr_t saddr = 0;

        build_synthetic_so(file_buf, sizeof(file_buf), true, false);
        EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
        EXPECT_TRUE(micros_dl_load_segments(file_buf, fsz, &plan, mapped, sizeof(mapped), err, sizeof(err)));
        EXPECT_TRUE(micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err)));

        /* STT_TLS (type 6) with st_value == 0 must NOT match load_bias! */
        mapped[0x200 + 4 * 24 + 4] = (uint8_t)((1U << 4) | 6U);
        put_u64(mapped + 0x200 + 4 * 24 + 8, 0);
        EXPECT_TRUE(!micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias, &sname, &saddr));

        /* STT_SECTION (type 3) and STT_FILE (type 4) must NOT match! */
        mapped[0x200 + 4 * 24 + 4] = (uint8_t)((1U << 4) | 3U);
        put_u64(mapped + 0x200 + 4 * 24 + 8, 0x1010);
        EXPECT_TRUE(!micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x1010, &sname, &saddr));
        mapped[0x200 + 4 * 24 + 4] = (uint8_t)((1U << 4) | 4U);
        EXPECT_TRUE(!micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x1010, &sname, &saddr));

        /* SHN_COMMON (0xfff2 >= SHN_LORESERVE) must NOT match! */
        mapped[0x200 + 4 * 24 + 4] = (uint8_t)((1U << 4) | 2U);
        put_u16(mapped + 0x200 + 4 * 24 + 6, 0xfff2U);
        EXPECT_TRUE(!micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x1010, &sname, &saddr));

        /* Out-of-range wrapping st_value must NOT match! */
        put_u16(mapped + 0x200 + 4 * 24 + 6, 2U);
        put_u64(mapped + 0x200 + 4 * 24 + 8, UINT64_C(0xfffffffffffff000));
        put_u64(mapped + 0x200 + 4 * 24 + 16, 0x2000);
        EXPECT_TRUE(!micros_dl_lookup_addr(mapped, &plan, &dyn, load_bias, load_bias + 0x100, &sname, &saddr));
    }

    /* p_memsz == 0 && p_filesz > 0 rejected */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u64(file_buf + 64 + 3 * 56 + 40, 0); /* memsz = 0 while filesz = 0x100 */
    EXPECT_TRUE(!micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));

    /* 12. ADR-0259: RV64IMAC LP64 soft-float ABI enforcement (reject EF_RISCV_FLOAT_ABI_* / RVE). */
    build_synthetic_so(file_buf, sizeof(file_buf), true, false);
    put_u32(file_buf + 48U, 0x0U);
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    put_u32(file_buf + 48U, 0x1U); /* EF_RISCV_RVC */
    EXPECT_TRUE(micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
    {
        static const uint32_t bad_flags[5] = {0x2U, 0x3U, 0x4U, 0x6U, 0x8U};
        for (size_t i = 0U; i < 5U; ++i) {
            err[0] = '\0';
            put_u32(file_buf + 48U, bad_flags[i]);
            EXPECT_TRUE(!micros_dl_parse_elf(file_buf, fsz, &plan, err, sizeof(err)));
            EXPECT_TRUE(strstr(err, "incompatible RISC-V ABI flags") != NULL);
        }
    }
    return 0;
}

static uint32_t lcg_next(uint32_t *state)
{
    *state = (*state) * UINT32_C(1664525) + UINT32_C(1013904223);
    return *state;
}

static int test_fuzz_corrupted_elf(void)
{
    uint8_t base_img[0x4000];
    uint8_t mut_img[0x4000];
    uint8_t *mapped = (uint8_t *)malloc(MICROS_DL_MAX_IMAGE_SIZE);
    uint32_t init_seed = UINT32_C(0x20261209);
    uint32_t seed = init_seed;
    char err[128];

    EXPECT_TRUE(mapped != NULL);
    printf("posix-dlfcn fuzz seed=0x%08x iterations=1000\n", init_seed);
    for (uint32_t iter = 0; iter < 1000U; ++iter) {
        struct micros_dl_image_plan plan;
        struct micros_dl_dynamic_info dyn;
        struct micros_dl_protect_run runs[MICROS_DL_MAX_PROTECT_RUNS];
        size_t run_count = 0;
        size_t fsz = build_synthetic_so(base_img, sizeof(base_img), (iter & 1U) != 0, false);
        size_t eff_sz = fsz;

        memcpy(mut_img, base_img, fsz);
        uint32_t flips = 1U + (lcg_next(&seed) % 12U);

        for (uint32_t f = 0; f < flips; ++f) {
            size_t pos = lcg_next(&seed) % fsz;
            mut_img[pos] ^= (uint8_t)(lcg_next(&seed) & 0xffU);
        }
        if ((lcg_next(&seed) & 7U) == 0) {
            eff_sz = lcg_next(&seed) % fsz;
        }
        if (micros_dl_parse_elf(mut_img, eff_sz, &plan, err, sizeof(err))) {
            if (micros_dl_load_segments(mut_img, eff_sz, &plan, mapped, MICROS_DL_MAX_IMAGE_SIZE, err, sizeof(err))) {
                if (micros_dl_parse_dynamic(mapped, &plan, &dyn, err, sizeof(err))) {
                    (void)micros_dl_lookup_symbol(mapped, &plan, &dyn, 0x40500000ULL, "exp_func", NULL, NULL, NULL);
                    (void)micros_dl_apply_relocations(
                        mapped, &plan, &dyn, 0x40500000ULL, mock_resolver, NULL, err, sizeof(err)
                    );
                    (void)micros_dl_build_protect_plan(
                        &plan, runs, MICROS_DL_MAX_PROTECT_RUNS, &run_count, err, sizeof(err)
                    );
                }
            }
        }
    }
    free(mapped);
    return 0;
}

static int test_pie_entry_and_rpath_origin(void)
{
    struct micros_dl_image_plan plan = {0};
    char err[128] = {0};
    char out[128] = {0};

    /* $ORIGIN expansion in normal vs secure mode */
    EXPECT_TRUE(micros_dl_expand_rpath_entry("$ORIGIN", 7U, "/persist", false, out, sizeof(out)));
    EXPECT_TRUE(strcmp(out, "/persist") == 0);
    EXPECT_TRUE(micros_dl_expand_rpath_entry("$ORIGIN/../lib", 14U, "/persist/bin", false, out, sizeof(out)));
    EXPECT_TRUE(strcmp(out, "/persist/bin/../lib") == 0);
    EXPECT_TRUE(micros_dl_expand_rpath_entry("${ORIGIN}/sub", 13U, "/opt", false, out, sizeof(out)));
    EXPECT_TRUE(strcmp(out, "/opt/sub") == 0);
    EXPECT_TRUE(!micros_dl_expand_rpath_entry("$ORIGIN", 7U, "/persist", true, out, sizeof(out)));
    EXPECT_TRUE(!micros_dl_expand_rpath_entry("rel/lib", 7U, "/persist", true, out, sizeof(out)));
    EXPECT_TRUE(!micros_dl_expand_rpath_entry("", 0U, "/persist", true, out, sizeof(out)));
    EXPECT_TRUE(micros_dl_expand_rpath_entry("/usr/lib", 8U, "/persist", true, out, sizeof(out)));
    EXPECT_TRUE(strcmp(out, "/usr/lib") == 0);

    /* PIE entry validation */
    plan.min_vaddr = 0U;
    plan.max_vaddr = 0x3000U;
    plan.map_size = 0x3000U;
    plan.load_count = 2U;
    plan.loads[0] = (struct micros_dl_segment){
        .vaddr = 0U, .mem_size = 0x1000U, .prot = MICROS_DL_PROT_READ | MICROS_DL_PROT_EXEC,
    };
    plan.loads[1] = (struct micros_dl_segment){
        .vaddr = 0x1000U, .mem_size = 0x1000U, .prot = MICROS_DL_PROT_READ | MICROS_DL_PROT_WRITE,
    };
    plan.entry_vaddr = 0U;
    EXPECT_TRUE(!micros_dl_validate_pie_entry(&plan, err, sizeof(err)));
    plan.entry_vaddr = 0x1000U; /* RW data segment, not RX! */
    EXPECT_TRUE(!micros_dl_validate_pie_entry(&plan, err, sizeof(err)));
    plan.entry_vaddr = 0x1d9U; /* misaligned odd PC! */
    EXPECT_TRUE(!micros_dl_validate_pie_entry(&plan, err, sizeof(err)));
    plan.entry_vaddr = 0x1d8U;
    EXPECT_TRUE(micros_dl_validate_pie_entry(&plan, err, sizeof(err)));
    return 0;
}

struct synth_stream_elf {
    uint8_t header_page[4096];
    size_t file_size;
    size_t data_offset;
    size_t data_size;
    size_t bytes_read;
};

static bool synth_stream_read_at(void *ctx, uint64_t offset, uint8_t *dst, size_t length)
{
    struct synth_stream_elf *s = (struct synth_stream_elf *)ctx;

    if (offset > s->file_size || length > s->file_size - offset) {
        return false;
    }
    s->bytes_read += length;
    for (size_t i = 0; i < length; ++i) {
        uint64_t pos = offset + i;

        if (pos < sizeof(s->header_page)) {
            dst[i] = s->header_page[pos];
        } else if (pos >= s->data_offset && pos < s->data_offset + s->data_size) {
            uint64_t rel = pos - s->data_offset;
            dst[i] = (rel == 0U) ? UINT8_C(0x5a) : ((rel == s->data_size - 1U) ? UINT8_C(0xc3) : 0U);
        } else {
            dst[i] = 0U;
        }
    }
    return true;
}

static int test_streaming_large_pie_10mib_and_32mib_bounds(void)
{
    static struct synth_stream_elf elf;
    struct micros_dl_image_plan plan;
    char err[128] = {0};
    const size_t seg_data_sz = 10U * 1024U * 1024U;
    uint8_t *mapped = NULL;

    memset(&elf, 0, sizeof(elf));
    elf.data_offset = 0x1000U;
    elf.data_size = seg_data_sz;
    elf.file_size = 0x1000U + seg_data_sz;

    /* Minimal valid RISC-V64 ET_DYN PIE with 2 PT_LOADs (4 KiB RX + 10 MiB RW) + PT_INTERP. */
    elf.header_page[0] = 0x7f; elf.header_page[1] = 'E';
    elf.header_page[2] = 'L'; elf.header_page[3] = 'F';
    elf.header_page[4] = 2; elf.header_page[5] = 1; elf.header_page[6] = 1;
    put_u16(elf.header_page + 16, 3);    /* ET_DYN */
    put_u16(elf.header_page + 18, 243);  /* EM_RISCV */
    put_u32(elf.header_page + 20, 1);
    put_u64(elf.header_page + 24, 0x200); /* e_entry */
    put_u64(elf.header_page + 32, 64);   /* e_phoff */
    put_u32(elf.header_page + 48, 1);    /* EF_RISCV_RVC */
    put_u16(elf.header_page + 54, 56);   /* e_phentsize */
    put_u16(elf.header_page + 56, 3);    /* e_phnum */

    /* PHDR 0: PT_LOAD RX [0x0, 0x1000) */
    put_u32(elf.header_page + 64 + 0, 1);
    put_u32(elf.header_page + 64 + 4, 5);
    put_u64(elf.header_page + 64 + 8, 0);
    put_u64(elf.header_page + 64 + 16, 0);
    put_u64(elf.header_page + 64 + 32, 0x1000);
    put_u64(elf.header_page + 64 + 40, 0x1000);

    /* PHDR 1: PT_LOAD RW [0x1000, 0x1000 + 10 MiB + 4 KiB bss) */
    put_u32(elf.header_page + 120 + 0, 1);
    put_u32(elf.header_page + 120 + 4, 6);
    put_u64(elf.header_page + 120 + 8, 0x1000);
    put_u64(elf.header_page + 120 + 16, 0x1000);
    put_u64(elf.header_page + 120 + 32, seg_data_sz);
    put_u64(elf.header_page + 120 + 40, seg_data_sz + 0x1000U);

    /* PHDR 2: PT_INTERP "/lib/ld.so" at offset 0x180 */
    memcpy(elf.header_page + 0x180, "/lib/ld.so", 11U);
    put_u32(elf.header_page + 176 + 0, 3);
    put_u32(elf.header_page + 176 + 4, 4);
    put_u64(elf.header_page + 176 + 8, 0x180);
    put_u64(elf.header_page + 176 + 16, 0x180);
    put_u64(elf.header_page + 176 + 32, 11U);
    put_u64(elf.header_page + 176 + 40, 11U);

    EXPECT_TRUE(micros_dl_parse_elf_stream(
        elf.file_size, synth_stream_read_at, &elf, &plan, err, sizeof(err)
    ));
    /* Header parse must NOT read the full 10 MiB file! */
    EXPECT_TRUE(elf.bytes_read <= 1024U);
    EXPECT_TRUE(plan.has_interp && strcmp(plan.interp_path, "/lib/ld.so") == 0);
    EXPECT_TRUE(plan.map_size == 0x2000U + seg_data_sz);

    mapped = (uint8_t *)calloc(1U, (size_t)plan.map_size);
    EXPECT_TRUE(mapped != NULL);
    EXPECT_TRUE(micros_dl_load_segments_stream(
        elf.file_size, synth_stream_read_at, &elf, &plan,
        mapped, (size_t)plan.map_size, true, err, sizeof(err)
    ));
    EXPECT_TRUE(mapped[0x1000U] == UINT8_C(0x5a));
    EXPECT_TRUE(mapped[0x1000U + seg_data_sz - 1U] == UINT8_C(0xc3));
    EXPECT_TRUE(mapped[0x1000U + seg_data_sz] == 0U);
    free(mapped);

    /* Image exceeding 32 MiB must be rejected cleanly. */
    put_u64(elf.header_page + 120 + 40, (uint64_t)MICROS_DL_MAX_IMAGE_SIZE + 0x1000U);
    EXPECT_TRUE(!micros_dl_parse_elf_stream(
        elf.file_size, synth_stream_read_at, &elf, &plan, err, sizeof(err)
    ));
    return 0;
}

int main(void)
{
    if (test_hashes() != 0) return 1;
    if (test_valid_so(false) != 0) return 1;
    if (test_valid_so(true) != 0) return 1;
    if (test_negative_cases() != 0) return 1;
    if (test_fuzz_corrupted_elf() != 0) return 1;
    if (test_pie_entry_and_rpath_origin() != 0) return 1;
    if (test_streaming_large_pie_10mib_and_32mib_bounds() != 0) return 1;
    printf("MICROS_POSIX_DLFCN_CORE_TEST_PASS\n");
    return 0;
}
