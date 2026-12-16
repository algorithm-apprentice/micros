#ifndef MICROS_POSIX_DBG_UTILS_CORE_H
#define MICROS_POSIX_DBG_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

/* ELF64 constants (self-contained, pure POSIX C17) */
#define DBG_ELFMAG0 0x7fU
#define DBG_ELFMAG1 'E'
#define DBG_ELFMAG2 'L'
#define DBG_ELFMAG3 'F'
#define DBG_ELFCLASS64 2U
#define DBG_ELFDATA2LSB 1U
#define DBG_ET_REL 1U
#define DBG_ET_EXEC 2U
#define DBG_ET_DYN 3U
#define DBG_ET_CORE 4U
#define DBG_EM_RISCV 243U

#define DBG_PT_NULL 0U
#define DBG_PT_LOAD 1U
#define DBG_PT_DYNAMIC 2U
#define DBG_PT_INTERP 3U
#define DBG_PT_NOTE 4U
#define DBG_PT_PHDR 6U
#define DBG_PT_GNU_RELRO 0x6474e552U
#define DBG_PF_X 1U
#define DBG_PF_W 2U
#define DBG_PF_R 4U

#define DBG_SHT_NULL 0U
#define DBG_SHT_PROGBITS 1U
#define DBG_SHT_SYMTAB 2U
#define DBG_SHT_STRTAB 3U
#define DBG_SHT_RELA 4U
#define DBG_SHT_HASH 5U
#define DBG_SHT_DYNAMIC 6U
#define DBG_SHT_NOTE 7U
#define DBG_SHT_NOBITS 8U
#define DBG_SHT_DYNSYM 11U
#define DBG_SHF_WRITE 1U
#define DBG_SHF_ALLOC 2U
#define DBG_SHF_EXECINSTR 4U

#define DBG_NT_PRSTATUS 1U

/* Portable RISC-V64 register set (mirrors micros struct ptrace_regs layout) */
struct dbg_regs {
    uint64_t ra;
    uint64_t sp;
    uint64_t gp;
    uint64_t tp;
    uint64_t t0;
    uint64_t t1;
    uint64_t t2;
    uint64_t s0;
    uint64_t s1;
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
    uint64_t a4;
    uint64_t a5;
    uint64_t a6;
    uint64_t a7;
    uint64_t s2;
    uint64_t s3;
    uint64_t s4;
    uint64_t s5;
    uint64_t s6;
    uint64_t s7;
    uint64_t s8;
    uint64_t s9;
    uint64_t s10;
    uint64_t s11;
    uint64_t t3;
    uint64_t t4;
    uint64_t t5;
    uint64_t t6;
    uint64_t sstatus;
    uint64_t sepc;
};

struct dbg_elf_phdr {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
};

struct dbg_elf_shdr {
    uint32_t name_off;
    uint32_t type;
    uint64_t flags;
    uint64_t addr;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t addralign;
    uint64_t entsize;
};

struct dbg_sym {
    char *name;
    uint64_t value;
    uint64_t size;
    uint8_t info;
    uint16_t shndx;
};

struct dbg_core_prstatus {
    bool valid;
    uint32_t cursig;
    uint32_t pid;
    struct dbg_regs regs;
};

struct dbg_line_entry {
    uint64_t addr;
    uint32_t file_idx; /* 0-based index into dbg_elf.dwarf_files */
    uint32_t line;
    bool is_stmt;
    bool end_seq;
};

struct dbg_elf {
    uint8_t *raw;
    size_t raw_len;
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
    struct dbg_elf_phdr *phdrs;
    struct dbg_elf_shdr *shdrs;
    struct dbg_sym *syms;
    size_t sym_count;
    char **dwarf_files;
    size_t dwarf_file_count;
    struct dbg_line_entry *dwarf_lines;
    size_t dwarf_line_count;
    struct dbg_core_prstatus core;
};

/* Target backend operations (live <sys/ptrace.h> on target, mockable in host tests) */
struct dbg_target_ops {
    void *ctx;
    int (*getregs)(void *ctx, pid_t pid, struct dbg_regs *regs);
    int (*setregs)(void *ctx, pid_t pid, const struct dbg_regs *regs);
    int (*peek)(void *ctx, pid_t pid, uint64_t addr, uint64_t *word_out, bool text);
    int (*poke)(void *ctx, pid_t pid, uint64_t addr, uint64_t word, bool text);
    int (*cont)(void *ctx, pid_t pid, int sig, bool syscall_mode);
    int (*attach)(void *ctx, pid_t pid);
    int (*detach)(void *ctx, pid_t pid, int sig);
    int (*kill_target)(void *ctx, pid_t pid);
    int (*setoptions)(void *ctx, pid_t pid, unsigned long opts);
    int (*geteventmsg)(void *ctx, pid_t pid, unsigned long *event_out);
    pid_t (*wait_stop)(void *ctx, pid_t pid, int *wstatus);
    pid_t (*spawn_traced)(void *ctx, char *const argv[]);
};

/* Little-endian helpers & file I/O */
uint16_t dbg_r16(const uint8_t *p);
uint32_t dbg_r32(const uint8_t *p);
uint64_t dbg_r64(const uint8_t *p);
void dbg_w16(uint8_t *p, uint16_t v);
void dbg_w32(uint8_t *p, uint32_t v);
void dbg_w64(uint8_t *p, uint64_t v);
uint8_t *dbg_read_file(const char *path, size_t *len_out);

/* ELF64 loader & symbol resolution */
bool dbg_elf_parse(const uint8_t *buf, size_t len, struct dbg_elf *out);
bool dbg_elf_load(const char *path, struct dbg_elf *out);
void dbg_elf_free(struct dbg_elf *elf);
const char *dbg_elf_shname(const struct dbg_elf *elf, uint32_t name_off);
const struct dbg_sym *dbg_elf_find_sym_name(const struct dbg_elf *elf, const char *name);
const struct dbg_sym *dbg_elf_find_sym_addr(
    const struct dbg_elf *elf,
    uint64_t addr,
    uint64_t *offset_out
);
bool dbg_elf_read_vaddr(
    const struct dbg_elf *elf,
    uint64_t vaddr,
    uint8_t *out,
    size_t len
);
const char *dbg_elf_interp(const struct dbg_elf *elf);

/* DWARF v2/v3/v4 .debug_line decoder & queries */
void dbg_dwarf_parse_lines(struct dbg_elf *elf);
void dbg_dwarf_free(struct dbg_elf *elf);
bool dbg_elf_find_line_by_addr(
    const struct dbg_elf *elf,
    uint64_t addr,
    const char **file_out,
    uint32_t *line_out,
    bool *is_stmt_out
);
bool dbg_elf_find_addr_by_line(
    const struct dbg_elf *elf,
    const char *file_query,
    uint32_t line,
    uint64_t *addr_out,
    const char **file_out,
    uint32_t *line_out
);

/* RV64IMAC disassembler & next-PC evaluator */
uint64_t dbg_regs_get_gpr(const struct dbg_regs *regs, unsigned regno);
bool dbg_regs_set_by_name(struct dbg_regs *regs, const char *name, uint64_t val);
bool dbg_regs_get_by_name(const struct dbg_regs *regs, const char *name, uint64_t *val_out);
const char *dbg_rv64_reg_name(unsigned regno);
size_t dbg_rv64_disas(
    uint64_t pc,
    const uint8_t *bytes,
    size_t avail,
    char *out,
    size_t out_cap
);
uint64_t dbg_rv64_next_pc(
    uint64_t pc,
    const uint8_t *bytes,
    size_t avail,
    const struct dbg_regs *regs
);
bool dbg_rv64_is_call(
    const uint8_t *bytes,
    size_t avail,
    size_t *insn_len_out
);

/* Live ptrace ops provider (implemented in dbg_main.c) */
const struct dbg_target_ops *dbg_live_target_ops(void);

/* Perf & vmstat procfs/execution ops (live POSIX on target, mockable in host tests) */
struct dbg_perf_ops {
    void *ctx;
    char *(*read_proc)(void *ctx, const char *path);
    int (*write_proc)(void *ctx, const char *path, const char *data, size_t len);
    int (*sleep_ms)(void *ctx, unsigned ms);
    int (*run_cmd)(
        void *ctx,
        char *const argv[],
        int (*on_poll)(void *poll_ctx),
        void *poll_ctx,
        int *exit_status_out
    );
    uint64_t (*now_ns)(void *ctx);
};

const struct dbg_perf_ops *dbg_live_perf_ops(void);

/* Sandbox ops (live POSIX on target, mockable in host tests) */
struct dbg_sandbox_ops {
    void *ctx;
    int (*set_no_new_privs)(void *ctx);
    int (*unveil_exec)(void *ctx, const char *path, const char *perms);
    int (*unveil_lock_exec)(void *ctx);
    int (*pledge)(void *ctx, const char *promises, const char *execpromises);
    int (*exec_cmd)(void *ctx, const char *path, char *const argv[]);
};

/* Utility entrypoints & testable engines */
int dbg_cmd_readelf(int argc, char **argv);
int dbg_cmd_objdump(int argc, char **argv);
int dbg_cmd_strace(int argc, char **argv);
int dbg_cmd_mdb(int argc, char **argv);
int dbg_cmd_perf(int argc, char **argv);
int dbg_cmd_vmstat(int argc, char **argv);
int dbg_cmd_ldd(int argc, char **argv);
int dbg_cmd_sandbox(int argc, char **argv);
int dbg_ldd_run(int argc, char **argv, FILE *out_stream, FILE *err_stream);
int dbg_sandbox_run(
    const struct dbg_sandbox_ops *ops,
    int argc,
    char **argv,
    FILE *err_stream
);

int dbg_strace_run(
    const struct dbg_target_ops *ops,
    int argc,
    char **argv,
    FILE *out_stream
);
int dbg_mdb_run(
    const struct dbg_target_ops *ops,
    int argc,
    char **argv,
    FILE *in_stream,
    FILE *out_stream
);
int dbg_perf_run(
    const struct dbg_perf_ops *ops,
    int argc,
    char **argv,
    FILE *out_stream,
    FILE *err_stream
);
int dbg_vmstat_run(
    const struct dbg_perf_ops *ops,
    int argc,
    char **argv,
    FILE *out_stream,
    FILE *err_stream
);

#endif
