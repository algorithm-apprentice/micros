#include "user/posix_dbg_utils/dbg_core.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

enum {
    MDB_MAX_BP = 16,
    MDB_MAX_EX = 32,
    MDB_CEBREAK = 0x9002U,
    MDB_MAX_SRC_STEPS = 2048,
};

struct mdb_bp {
    bool active;
    bool installed;
    bool is_rel;
    uint32_t id;
    uint64_t rel_addr;
    uint64_t addr;
    uint16_t saved_insn;
};

struct mdb_state {
    const struct dbg_target_ops *ops;
    FILE *in;
    FILE *out;
    bool batch;
    bool has_prog;
    bool has_core;
    bool live;
    bool stopped;
    bool attached;
    bool pie_ready;
    pid_t pid;
    uint64_t load_bias;
    uint64_t pie_entry;
    char *prog_path;
    char **run_argv;
    struct dbg_elf prog_elf;
    struct dbg_elf core_elf;
    struct dbg_regs regs;
    struct mdb_bp bps[MDB_MAX_BP];
    uint32_t next_bp_id;
    const char *ex_cmds[MDB_MAX_EX];
    struct dbg_elf probe_elf;
    const char *list_file;
    uint32_t list_line;
    char line[256];
    char disas_buf[96];
    char src_line[256];
};

static bool mdb_read_mem(
    struct mdb_state *m,
    uint64_t addr,
    uint8_t *out,
    size_t len,
    bool hide_bps
)
{
    if (m->live && m->stopped && m->ops != NULL && m->ops->peek != NULL) {
        size_t pos = 0U;

        while (pos < len) {
            uint64_t cur = addr + pos;
            uint64_t aligned = cur & ~UINT64_C(7);
            size_t off = (size_t)(cur - aligned);
            size_t chunk = 8U - off;
            uint64_t word = 0U;

            if (chunk > len - pos) {
                chunk = len - pos;
            }
            if (m->ops->peek(m->ops->ctx, m->pid, aligned, &word, false) != 0) {
                return false;
            }
            uint8_t wb[8];

            dbg_w64(wb, word);
            memcpy(out + pos, wb + off, chunk);
            pos += chunk;
        }
        if (hide_bps) {
            for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
                if (!m->bps[i].active || !m->bps[i].installed) {
                    continue;
                }
                uint64_t ba = m->bps[i].addr;

                for (size_t b = 0U; b < 2U; ++b) {
                    if (ba + b >= addr && ba + b < addr + len) {
                        out[(ba + b) - addr] = (uint8_t)((m->bps[i].saved_insn >> (8U * b)) & 0xffU);
                    }
                }
            }
        }
        return true;
    }
    if (m->has_core && dbg_elf_read_vaddr(&m->core_elf, addr, out, len)) {
        return true;
    }
    if (m->has_prog && dbg_elf_read_vaddr(&m->prog_elf, addr, out, len)) {
        return true;
    }
    return false;
}

static bool mdb_write_u16_text(struct mdb_state *m, uint64_t addr, uint16_t val)
{
    if (!m->live || !m->stopped || m->ops == NULL || m->ops->peek == NULL
        || m->ops->poke == NULL || (addr & 1U) != 0U) {
        return false;
    }
    uint64_t aligned = addr & ~UINT64_C(7);
    size_t off = (size_t)(addr - aligned);
    uint64_t word = 0U;

    if (m->ops->peek(m->ops->ctx, m->pid, aligned, &word, true) != 0) {
        return false;
    }
    uint8_t wb[8];

    dbg_w64(wb, word);
    wb[off] = (uint8_t)(val & 0xffU);
    wb[off + 1U] = (uint8_t)((val >> 8) & 0xffU);
    return m->ops->poke(m->ops->ctx, m->pid, aligned, dbg_r64(wb), true) == 0;
}

static bool mdb_read_u16_raw(struct mdb_state *m, uint64_t addr, uint16_t *out)
{
    uint8_t b[2];

    if (!mdb_read_mem(m, addr, b, 2U, false)) {
        return false;
    }
    *out = dbg_r16(b);
    return true;
}

static struct mdb_bp *mdb_find_bp_at(struct mdb_state *m, uint64_t addr)
{
    for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
        if (m->bps[i].active && m->bps[i].addr == addr) {
            return &m->bps[i];
        }
    }
    return NULL;
}

static void mdb_install_all_bps(struct mdb_state *m)
{
    if (!m->live || !m->stopped) {
        return;
    }
    for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
        if (!m->bps[i].active || m->bps[i].installed) {
            continue;
        }
        if (m->bps[i].is_rel && !m->pie_ready) {
            continue;
        }
        bool dup_installed = false;
        for (size_t j = 0U; j < MDB_MAX_BP; ++j) {
            if (j != i && m->bps[j].active && m->bps[j].installed
                && m->bps[j].addr == m->bps[i].addr) {
                dup_installed = true;
                break;
            }
        }
        if (dup_installed) {
            continue;
        }
        uint16_t orig = 0U;

        if (mdb_read_u16_raw(m, m->bps[i].addr, &orig)
            && mdb_write_u16_text(m, m->bps[i].addr, MDB_CEBREAK)) {
            m->bps[i].saved_insn = orig;
            m->bps[i].installed = true;
        }
    }
}

static void mdb_remove_all_bps(struct mdb_state *m)
{
    if (!m->live || !m->stopped) {
        return;
    }
    for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
        if (m->bps[i].active && m->bps[i].installed) {
            (void)mdb_write_u16_text(m, m->bps[i].addr, m->bps[i].saved_insn);
            m->bps[i].installed = false;
        }
    }
}

static uint64_t mdb_to_elf_addr(const struct mdb_state *m, uint64_t live_addr)
{
    if (m->has_prog && m->prog_elf.type == DBG_ET_DYN) {
        if (!m->pie_ready) {
            return live_addr;
        }
        if (live_addr < m->load_bias) {
            return UINT64_MAX;
        }
        return live_addr - m->load_bias;
    }
    return live_addr;
}

static uint64_t mdb_to_live_addr(const struct mdb_state *m, uint64_t elf_addr)
{
    if (m->has_prog && m->prog_elf.type == DBG_ET_DYN && m->pie_ready) {
        return elf_addr + m->load_bias;
    }
    return elf_addr;
}

static void mdb_relocate_bps(struct mdb_state *m)
{
    for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
        if (m->bps[i].active && m->bps[i].is_rel) {
            m->bps[i].addr = mdb_to_live_addr(m, m->bps[i].rel_addr);
        }
    }
}

static void mdb_reset_live_state(struct mdb_state *m)
{
    m->live = false;
    m->stopped = false;
    m->attached = false;
    m->pie_ready = false;
    m->load_bias = 0U;
    m->pie_entry = 0U;
    for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
        m->bps[i].installed = false;
    }
    mdb_relocate_bps(m);
}

static bool mdb_is_pure_decimal(const char *s)
{
    if (s == NULL || s[0] == '\0') return false;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return false;
    for (const char *p = s; *p != '\0'; ++p) {
        if (!isdigit((unsigned char)*p)) return false;
    }
    return true;
}

static const char *mdb_match_dwarf_file(const struct mdb_state *m, const char *query)
{
    if (!m->has_prog || query == NULL || query[0] == '\0') return NULL;
    size_t ql = strlen(query);
    for (size_t i = 0U; i < m->prog_elf.dwarf_file_count; ++i) {
        const char *f = m->prog_elf.dwarf_files[i];
        if (strcmp(f, query) == 0) return f;
        const char *sl = strrchr(f, '/');
        if (sl != NULL && strcmp(sl + 1, query) == 0) return f;
        size_t fl = strlen(f);
        if (fl > ql && f[fl - ql - 1U] == '/' && strcmp(f + fl - ql, query) == 0) return f;
    }
    return NULL;
}

static bool mdb_resolve_expr(struct mdb_state *m, const char *tok, uint64_t *val_out)
{
    if (tok == NULL || tok[0] == '\0') {
        return false;
    }
    if (tok[0] == '$') {
        return dbg_regs_get_by_name(&m->regs, tok, val_out);
    }
    if (m->has_prog) {
        const struct dbg_sym *s = dbg_elf_find_sym_name(&m->prog_elf, tok);

        if (s != NULL) {
            *val_out = mdb_to_live_addr(m, s->value);
            return true;
        }
    }
    char *endp = NULL;
    unsigned long long v = strtoull(tok, &endp, 0);

    if (endp != tok && *endp == '\0') {
        *val_out = (uint64_t)v;
        return true;
    }
    return false;
}

static bool mdb_parse_file_line(
    const struct mdb_state *m,
    const char *tok,
    const char **file_out,
    uint32_t *line_out,
    uint64_t *elf_addr_out
)
{
    if (!m->has_prog || m->prog_elf.dwarf_line_count == 0U || tok == NULL || tok[0] == '\0') {
        return false;
    }
    const char *colon = strrchr(tok, ':');
    const char *fquery = NULL;
    const char *lstr = NULL;
    char fbuf[192];

    if (colon != NULL && colon != tok && colon[1] != '\0') {
        size_t flen = (size_t)(colon - tok);
        if (flen >= sizeof(fbuf)) return false;
        memcpy(fbuf, tok, flen);
        fbuf[flen] = '\0';
        fquery = fbuf;
        lstr = colon + 1;
    } else if (isdigit((unsigned char)tok[0])
               && !(tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X'))) {
        for (const char *p = tok; *p != '\0'; ++p) {
            if (!isdigit((unsigned char)*p)) return false;
        }
        lstr = tok;
        fquery = m->list_file;
        if (fquery == NULL && m->prog_elf.dwarf_file_count > 0U) {
            fquery = m->prog_elf.dwarf_files[0];
        }
    } else {
        return false;
    }
    if (fquery == NULL || fquery[0] == '\0') return false;
    char *endp = NULL;
    unsigned long lnum = strtoul(lstr, &endp, 10);
    if (endp == lstr || *endp != '\0' || lnum == 0UL || lnum > UINT32_MAX) {
        return false;
    }
    return dbg_elf_find_addr_by_line(
        &m->prog_elf, fquery, (uint32_t)lnum, elf_addr_out, file_out, line_out
    );
}

static bool mdb_resolve_bp_target(
    struct mdb_state *m,
    const char *tok,
    uint64_t *rel_addr_out,
    bool *is_rel_out
)
{
    if (tok == NULL || tok[0] == '\0') {
        return false;
    }
    uint64_t elf_addr = 0U;
    if (mdb_parse_file_line(m, tok, NULL, NULL, &elf_addr)) {
        *rel_addr_out = elf_addr;
        *is_rel_out = (m->prog_elf.type == DBG_ET_DYN);
        return true;
    }
    if (strchr(tok, ':') != NULL) {
        return false;
    }
    if (m->has_prog && m->prog_elf.dwarf_line_count > 0U && mdb_is_pure_decimal(tok)) {
        return false;
    }
    if (m->has_prog) {
        const struct dbg_sym *s = dbg_elf_find_sym_name(&m->prog_elf, tok);
        if (s != NULL) {
            *rel_addr_out = s->value;
            *is_rel_out = (m->prog_elf.type == DBG_ET_DYN);
            return true;
        }
    }
    uint64_t val = 0U;
    if (mdb_resolve_expr(m, tok, &val)) {
        *rel_addr_out = val;
        *is_rel_out = false;
        return true;
    }
    return false;
}

static void mdb_print_addr_sym(const struct mdb_state *m, uint64_t addr)
{
    fprintf(m->out, "0x%016" PRIx64, addr);
    if (m->has_prog) {
        uint64_t rel = mdb_to_elf_addr(m, addr);
        if (rel != UINT64_MAX) {
            uint64_t off = 0U;
            const struct dbg_sym *s = dbg_elf_find_sym_addr(&m->prog_elf, rel, &off);
            const char *file = NULL;
            uint32_t line = 0U;

            if (s != NULL) {
                if (off == 0U) {
                    fprintf(m->out, " <%s>", s->name);
                } else {
                    fprintf(m->out, " <%s+0x%" PRIx64 ">", s->name, off);
                }
            }
            if (dbg_elf_find_line_by_addr(&m->prog_elf, rel, &file, &line, NULL)) {
                fprintf(m->out, " at %s:%u", file, line);
            }
        }
    }
}

static bool mdb_print_source_line(struct mdb_state *m, const char *file, uint32_t target_line)
{
    if (file == NULL || target_line == 0U) return false;
    FILE *fp = fopen(file, "r");
    if (fp == NULL) return false;
    uint32_t cur = 0U;
    bool found = false;

    while (fgets(m->src_line, (int)sizeof(m->src_line), fp) != NULL) {
        ++cur;
        size_t len = strlen(m->src_line);
        bool has_nl = (len > 0U && m->src_line[len - 1U] == '\n');
        if (cur == target_line) {
            while (len > 0U && (m->src_line[len - 1U] == '\n' || m->src_line[len - 1U] == '\r')) {
                m->src_line[--len] = '\0';
            }
            fprintf(m->out, "%u\t%s\n", target_line, m->src_line);
            found = true;
            break;
        }
        if (!has_nl) {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {}
        }
    }
    fclose(fp);
    return found;
}

static void mdb_refresh_regs(struct mdb_state *m)
{
    if (m->live && m->stopped && m->ops != NULL && m->ops->getregs != NULL) {
        (void)m->ops->getregs(m->ops->ctx, m->pid, &m->regs);
    }
}

static void mdb_print_stop(struct mdb_state *m, int wstatus)
{
    if (WIFEXITED(wstatus)) {
        fprintf(m->out, "Process %ld exited with status %d\n", (long)m->pid, WEXITSTATUS(wstatus));
        mdb_reset_live_state(m);
        return;
    }
    if (WIFSIGNALED(wstatus)) {
        fprintf(m->out, "Process %ld killed by signal %d%s\n",
                (long)m->pid, WTERMSIG(wstatus), WCOREDUMP(wstatus) ? " (core dumped)" : "");
        mdb_reset_live_state(m);
        return;
    }
    if (WIFSTOPPED(wstatus)) {
        m->stopped = true;
        mdb_refresh_regs(m);
        struct mdb_bp *bp = mdb_find_bp_at(m, m->regs.sepc);
        uint8_t ibuf[4];

        if (WSTOPSIG(wstatus) == SIGTRAP && bp != NULL) {
            fprintf(m->out, "Breakpoint %u hit at ", bp->id);
        } else {
            fprintf(m->out, "Stopped (signal %d) at ", WSTOPSIG(wstatus));
        }
        mdb_print_addr_sym(m, m->regs.sepc);
        size_t avail = 4U;

        if (!mdb_read_mem(m, m->regs.sepc, ibuf, 4U, true)) {
            avail = mdb_read_mem(m, m->regs.sepc, ibuf, 2U, true) ? 2U : 0U;
        }
        if (avail > 0U) {
            (void)dbg_rv64_disas(m->regs.sepc, ibuf, avail, m->disas_buf, sizeof(m->disas_buf));
            fprintf(m->out, ": %s", m->disas_buf);
        }
        fputc('\n', m->out);
        if (m->has_prog) {
            uint64_t rel = mdb_to_elf_addr(m, m->regs.sepc);
            const char *file = NULL;
            uint32_t lnum = 0U;
            if (rel != UINT64_MAX && dbg_elf_find_line_by_addr(&m->prog_elf, rel, &file, &lnum, NULL)) {
                m->list_file = file;
                m->list_line = lnum;
                (void)mdb_print_source_line(m, file, lnum);
            }
        }
    }
}

/* Single-step one instruction via RV64IMAC next-PC + temporary c.ebreak */
static bool mdb_step_one(struct mdb_state *m, bool print_result)
{
    if (!m->live || !m->stopped || m->ops == NULL) {
        fprintf(m->out, "No stopped live process.\n");
        return false;
    }
    mdb_refresh_regs(m);
    uint64_t pc = m->regs.sepc;
    uint8_t ibuf[4];
    size_t avail = 4U;

    if (!mdb_read_mem(m, pc, ibuf, 4U, true)) {
        if (!mdb_read_mem(m, pc, ibuf, 2U, true)) {
            fprintf(m->out, "Cannot read instruction at 0x%" PRIx64 "\n", pc);
            return false;
        }
        avail = 2U;
    }
    uint64_t next_pc = dbg_rv64_next_pc(pc, ibuf, avail, &m->regs);
    struct mdb_bp *cur_bp = mdb_find_bp_at(m, pc);
    bool removed_cur = false;

    if (cur_bp != NULL && cur_bp->installed) {
        (void)mdb_write_u16_text(m, cur_bp->addr, cur_bp->saved_insn);
        cur_bp->installed = false;
        removed_cur = true;
    }
    bool temp_planted = false;
    uint16_t temp_saved = 0U;
    struct mdb_bp *next_bp = mdb_find_bp_at(m, next_pc);

    if (next_pc != pc && (next_bp == NULL || !next_bp->installed)) {
        if (mdb_read_u16_raw(m, next_pc, &temp_saved)
            && mdb_write_u16_text(m, next_pc, MDB_CEBREAK)) {
            temp_planted = true;
        }
    }
    m->stopped = false;
    if (m->ops->cont(m->ops->ctx, m->pid, 0, false) != 0) {
        m->stopped = true;
        if (temp_planted) {
            (void)mdb_write_u16_text(m, next_pc, temp_saved);
        }
        if (removed_cur && cur_bp->active) {
            if (mdb_write_u16_text(m, cur_bp->addr, MDB_CEBREAK)) {
                cur_bp->installed = true;
            }
        }
        fprintf(m->out, "continue failed: %s\n", strerror(errno));
        return false;
    }
    int wstatus = 0;

    if (m->ops->wait_stop(m->ops->ctx, m->pid, &wstatus) != m->pid) {
        fprintf(m->out, "wait failed\n");
        return false;
    }
    if (WIFSTOPPED(wstatus)) {
        m->stopped = true;
        if (temp_planted) {
            (void)mdb_write_u16_text(m, next_pc, temp_saved);
        }
        if (removed_cur && cur_bp->active) {
            if (mdb_write_u16_text(m, cur_bp->addr, MDB_CEBREAK)) {
                cur_bp->installed = true;
            }
        }
    }
    if (print_result) {
        mdb_print_stop(m, wstatus);
    } else if (!WIFSTOPPED(wstatus) || WSTOPSIG(wstatus) != SIGTRAP) {
        mdb_print_stop(m, wstatus);
        return false;
    }
    return WIFSTOPPED(wstatus);
}

static void mdb_cmd_regs(struct mdb_state *m)
{
    if (m->live && m->stopped) {
        mdb_refresh_regs(m);
    } else if (!m->has_core) {
        fprintf(m->out, "No registers available.\n");
        return;
    }
    fprintf(m->out, "sepc     ");
    mdb_print_addr_sym(m, m->regs.sepc);
    fprintf(m->out, "\nsstatus  0x%016" PRIx64 "\n", m->regs.sstatus);
    fprintf(m->out, "ra       ");
    mdb_print_addr_sym(m, m->regs.ra);
    fprintf(m->out, "\nsp       0x%016" PRIx64 "  gp  0x%016" PRIx64 "  tp  0x%016" PRIx64 "\n",
            m->regs.sp, m->regs.gp, m->regs.tp);
    fprintf(m->out, "s0/fp    0x%016" PRIx64 "  s1  0x%016" PRIx64 "\n",
            m->regs.s0, m->regs.s1);
    fprintf(m->out, "a0       0x%016" PRIx64 "  a1  0x%016" PRIx64 "  a2  0x%016" PRIx64 "  a3  0x%016" PRIx64 "\n",
            m->regs.a0, m->regs.a1, m->regs.a2, m->regs.a3);
    fprintf(m->out, "a4       0x%016" PRIx64 "  a5  0x%016" PRIx64 "  a6  0x%016" PRIx64 "  a7  0x%016" PRIx64 "\n",
            m->regs.a4, m->regs.a5, m->regs.a6, m->regs.a7);
    fprintf(m->out, "t0       0x%016" PRIx64 "  t1  0x%016" PRIx64 "  t2  0x%016" PRIx64 "\n",
            m->regs.t0, m->regs.t1, m->regs.t2);
}

static void mdb_cmd_bt(struct mdb_state *m)
{
    if (m->live && m->stopped) {
        mdb_refresh_regs(m);
    } else if (!m->has_core) {
        fprintf(m->out, "No active stack.\n");
        return;
    }
    uint64_t pc = m->regs.sepc;
    uint64_t fp = m->regs.s0;

    fprintf(m->out, "#0  ");
    mdb_print_addr_sym(m, pc);
    fputc('\n', m->out);

    uint64_t prev_fp = 0U;

    for (unsigned depth = 1U; depth < 16U; ++depth) {
        if (fp < 16U || (fp & 7U) != 0U || fp <= prev_fp) {
            break;
        }
        uint8_t slot[16];

        if (!mdb_read_mem(m, fp - 16U, slot, 16U, false)) {
            break;
        }
        uint64_t saved_fp = dbg_r64(slot);
        uint64_t saved_ra = dbg_r64(slot + 8U);

        if (saved_ra == 0U) {
            break;
        }
        uint64_t call_pc = saved_ra >= 4U ? saved_ra - 4U : saved_ra;

        fprintf(m->out, "#%-2u ", depth);
        mdb_print_addr_sym(m, call_pc);
        fputc('\n', m->out);
        prev_fp = fp;
        fp = saved_fp;
    }
}

static void mdb_cmd_disas(struct mdb_state *m, const char *arg1, const char *arg2)
{
    uint64_t addr = m->regs.sepc;
    unsigned count = 8U;

    if (arg1 != NULL && arg1[0] != '\0') {
        if (!mdb_resolve_expr(m, arg1, &addr)) {
            fprintf(m->out, "Cannot resolve '%s'\n", arg1);
            return;
        }
    }
    if (arg2 != NULL && arg2[0] != '\0') {
        unsigned long c = strtoul(arg2, NULL, 0);
        if (c > 0U && c <= 64U) {
            count = (unsigned)c;
        }
    }
    uint64_t pc = addr;

    for (unsigned i = 0U; i < count; ++i) {
        uint8_t ibuf[4];
        size_t avail = 4U;

        if (!mdb_read_mem(m, pc, ibuf, 4U, true)) {
            if (!mdb_read_mem(m, pc, ibuf, 2U, true)) {
                break;
            }
            avail = 2U;
        }
        size_t step = dbg_rv64_disas(pc, ibuf, avail, m->disas_buf, sizeof(m->disas_buf));

        if (step == 0U) {
            break;
        }
        const char *mark = (pc == m->regs.sepc) ? "=>" : (mdb_find_bp_at(m, pc) ? " *" : "  ");

        fprintf(m->out, "%s 0x%016" PRIx64 ":\t%s\n", mark, pc, m->disas_buf);
        pc += step;
    }
}

static void mdb_cmd_examine(struct mdb_state *m, const char *cmd, const char *arg)
{
    unsigned count = 1U;
    char fmt = 'g';
    uint64_t addr = 0U;

    if (cmd[1] == '/') {
        const char *p = cmd + 2;

        if (isdigit((unsigned char)*p)) {
            count = (unsigned)strtoul(p, (char **)&p, 10);
            if (count == 0U) count = 1U;
            if (count > 32U) count = 32U;
        }
        while (*p != '\0') {
            if (*p == 'g' || *p == 'w' || *p == 'b' || *p == 'i') {
                fmt = *p;
            }
            ++p;
        }
    }
    if (!mdb_resolve_expr(m, arg, &addr)) {
        fprintf(m->out, "Cannot resolve '%s'\n", arg != NULL ? arg : "");
        return;
    }
    if (fmt == 'i') {
        char cbuf[16];

        (void)snprintf(cbuf, sizeof(cbuf), "%u", count);
        mdb_cmd_disas(m, arg, cbuf);
        return;
    }
    size_t esz = (fmt == 'b') ? 1U : ((fmt == 'w') ? 4U : 8U);

    for (unsigned i = 0U; i < count; ++i) {
        uint8_t b[8];

        if (!mdb_read_mem(m, addr + (uint64_t)i * esz, b, esz, true)) {
            fprintf(m->out, "0x%016" PRIx64 ": <unreadable>\n", addr + (uint64_t)i * esz);
            break;
        }
        if (esz == 8U) {
            fprintf(m->out, "0x%016" PRIx64 ": 0x%016" PRIx64 "\n",
                    addr + (uint64_t)i * 8U, dbg_r64(b));
        } else if (esz == 4U) {
            fprintf(m->out, "0x%016" PRIx64 ": 0x%08x\n",
                    addr + (uint64_t)i * 4U, dbg_r32(b));
        } else {
            fprintf(m->out, "0x%016" PRIx64 ": 0x%02x\n",
                    addr + (uint64_t)i, (unsigned)b[0]);
        }
    }
}

static bool mdb_line_has_bp(const struct mdb_state *m, const char *file, uint32_t lnum)
{
    if (!m->has_prog || file == NULL || lnum == 0U) return false;
    for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
        if (!m->bps[i].active) continue;
        uint64_t rel = m->bps[i].is_rel ? m->bps[i].rel_addr : mdb_to_elf_addr(m, m->bps[i].addr);
        const char *bf = NULL;
        uint32_t bl = 0U;
        if (rel != UINT64_MAX && dbg_elf_find_line_by_addr(&m->prog_elf, rel, &bf, &bl, NULL)
            && bl == lnum && strcmp(bf, file) == 0) {
            return true;
        }
    }
    return false;
}

static void mdb_cmd_list(struct mdb_state *m, const char *arg)
{
    const char *file = m->list_file;
    uint32_t center = m->list_line;
    const char *cur_file = NULL;
    uint32_t cur_line = 0U;

    if (m->has_prog && (m->live || m->has_core)) {
        if (m->live && m->stopped) mdb_refresh_regs(m);
        uint64_t rel = mdb_to_elf_addr(m, m->regs.sepc);
        if (rel != UINT64_MAX) {
            (void)dbg_elf_find_line_by_addr(&m->prog_elf, rel, &cur_file, &cur_line, NULL);
        }
    }
    if (arg != NULL && arg[0] != '\0') {
        const char *rf = NULL;
        uint32_t rl = 0U;
        const char *colon = strrchr(arg, ':');

        if (colon != NULL && colon != arg && colon[1] != '\0') {
            char fbuf[192];
            size_t flen = (size_t)(colon - arg);
            char *ep = NULL;
            unsigned long lv = strtoul(colon + 1, &ep, 10);
            if (flen < sizeof(fbuf) && ep != colon + 1 && *ep == '\0'
                && lv > 0UL && lv <= UINT32_MAX) {
                memcpy(fbuf, arg, flen);
                fbuf[flen] = '\0';
                rf = mdb_match_dwarf_file(m, fbuf);
                if (rf != NULL) rl = (uint32_t)lv;
            }
        } else if (mdb_is_pure_decimal(arg)) {
            char *ep = NULL;
            unsigned long lv = strtoul(arg, &ep, 10);
            if (ep != arg && *ep == '\0' && lv > 0UL && lv <= UINT32_MAX) {
                rf = cur_file != NULL ? cur_file : file;
                if (rf == NULL && m->has_prog && m->prog_elf.dwarf_file_count > 0U) {
                    rf = m->prog_elf.dwarf_files[0];
                }
                if (rf != NULL) rl = (uint32_t)lv;
            }
        }
        if (rf != NULL && rl > 0U) {
            file = rf;
            center = rl;
        } else if (m->has_prog) {
            const struct dbg_sym *s = dbg_elf_find_sym_name(&m->prog_elf, arg);
            if (s != NULL && dbg_elf_find_line_by_addr(&m->prog_elf, s->value, &rf, &rl, NULL)) {
                file = rf;
                center = rl;
            } else {
                fprintf(m->out, "No source location for '%s'.\n", arg);
                return;
            }
        } else {
            fprintf(m->out, "No source location for '%s'.\n", arg);
            return;
        }
    } else if (file == NULL || center == 0U) {
        if (cur_file != NULL && cur_line > 0U) {
            file = cur_file;
            center = cur_line;
        } else if (m->has_prog && m->prog_elf.dwarf_file_count > 0U) {
            file = m->prog_elf.dwarf_files[0];
            center = 1U;
        }
    }
    if (file == NULL || center == 0U) {
        fprintf(m->out, "No DWARF source line information available.\n");
        return;
    }
    FILE *fp = fopen(file, "r");
    if (fp == NULL) {
        fprintf(m->out, "Cannot open source file '%s': %s\n", file, strerror(errno));
        return;
    }
    uint32_t start = center > 3U ? (center - 3U) : 1U;
    uint32_t end = start + 6U;
    uint32_t ln = 0U;

    while (fgets(m->src_line, (int)sizeof(m->src_line), fp) != NULL) {
        ++ln;
        size_t len = strlen(m->src_line);
        bool has_nl = (len > 0U && m->src_line[len - 1U] == '\n');
        if (ln >= start && ln <= end) {
            while (len > 0U && (m->src_line[len - 1U] == '\n' || m->src_line[len - 1U] == '\r')) {
                m->src_line[--len] = '\0';
            }
            const char *mark = "  ";
            if (cur_file != NULL && cur_line == ln && strcmp(cur_file, file) == 0) {
                mark = "=>";
            } else if (mdb_line_has_bp(m, file, ln)) {
                mark = " *";
            }
            fprintf(m->out, "%s %4u\t%s\n", mark, ln, m->src_line);
        }
        if (!has_nl) {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {}
        }
        if (ln >= end) break;
    }
    fclose(fp);
    m->list_file = file;
    m->list_line = end + 4U;
}

static bool mdb_run_until_pc(
    struct mdb_state *m,
    uint64_t target_pc,
    uint64_t min_sp,
    bool *hit_user_bp_out
)
{
    if (hit_user_bp_out != NULL) *hit_user_bp_out = false;
    for (unsigned round = 0U; round < 256U; ++round) {
        bool temp_planted = false;
        uint16_t temp_saved = 0U;
        struct mdb_bp *existing = mdb_find_bp_at(m, target_pc);

        mdb_install_all_bps(m);
        if (existing == NULL || !existing->installed) {
            if (!mdb_read_u16_raw(m, target_pc, &temp_saved)
                || !mdb_write_u16_text(m, target_pc, MDB_CEBREAK)) {
                return false;
            }
            temp_planted = true;
        }
        m->stopped = false;
        if (m->ops->cont(m->ops->ctx, m->pid, 0, false) != 0) {
            m->stopped = true;
            if (temp_planted) (void)mdb_write_u16_text(m, target_pc, temp_saved);
            fprintf(m->out, "continue failed\n");
            return false;
        }
        int ws = 0;
        if (m->ops->wait_stop(m->ops->ctx, m->pid, &ws) != m->pid) {
            fprintf(m->out, "wait failed\n");
            return false;
        }
        if (WIFSTOPPED(ws)) {
            m->stopped = true;
            if (temp_planted) (void)mdb_write_u16_text(m, target_pc, temp_saved);
            mdb_refresh_regs(m);
        }
        if (!WIFSTOPPED(ws) || WSTOPSIG(ws) != SIGTRAP) {
            mdb_print_stop(m, ws);
            return false;
        }
        if (m->regs.sepc != target_pc) {
            if (hit_user_bp_out != NULL) *hit_user_bp_out = true;
            mdb_print_stop(m, ws);
            return false;
        }
        if (min_sp != 0U && m->regs.sp < min_sp) {
            /* Recursive inner call returned to target_pc; step past and continue. */
            if (!mdb_step_one(m, false)) {
                return false;
            }
            continue;
        }
        if (hit_user_bp_out != NULL && mdb_find_bp_at(m, target_pc) != NULL) {
            *hit_user_bp_out = true;
        }
        return true;
    }
    fprintf(m->out, "Step-over recursion limit reached.\n");
    mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
    return false;
}

static void mdb_cmd_source_step(struct mdb_state *m, bool step_over)
{
    if (!m->live || !m->stopped || m->ops == NULL) {
        fprintf(m->out, "No stopped live process.\n");
        return;
    }
    mdb_refresh_regs(m);
    const char *start_file = NULL;
    uint32_t start_line = 0U;
    uint64_t rel0 = mdb_to_elf_addr(m, m->regs.sepc);

    if (!m->has_prog || rel0 == UINT64_MAX
        || !dbg_elf_find_line_by_addr(&m->prog_elf, rel0, &start_file, &start_line, NULL)) {
        (void)mdb_step_one(m, true);
        return;
    }

    for (unsigned step = 0U; step < MDB_MAX_SRC_STEPS; ++step) {
        uint64_t pc = m->regs.sepc;
        uint8_t ibuf[4];
        size_t avail = 4U;

        if (!mdb_read_mem(m, pc, ibuf, 4U, true)) {
            avail = mdb_read_mem(m, pc, ibuf, 2U, true) ? 2U : 0U;
        }
        size_t insn_len = 4U;
        if (step_over && avail >= 2U && dbg_rv64_is_call(ibuf, avail, &insn_len)) {
            uint64_t caller_sp = m->regs.sp;
            uint64_t ret_pc = pc + (uint64_t)insn_len;
            if (!mdb_step_one(m, false)) {
                return;
            }
            mdb_refresh_regs(m);
            if (m->regs.sepc != ret_pc) {
                if (mdb_find_bp_at(m, m->regs.sepc) != NULL) {
                    mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
                    return;
                }
                bool hit_bp = false;
                if (!mdb_run_until_pc(m, ret_pc, caller_sp, &hit_bp)) {
                    return;
                }
                if (hit_bp) {
                    mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
                    return;
                }
            }
        } else {
            if (!mdb_step_one(m, false)) {
                return;
            }
            mdb_refresh_regs(m);
        }
        if (mdb_find_bp_at(m, m->regs.sepc) != NULL) {
            mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
            return;
        }
        uint64_t rel = mdb_to_elf_addr(m, m->regs.sepc);
        const char *cf = NULL;
        uint32_t cl = 0U;
        bool c_stmt = false;
        if (rel != UINT64_MAX
            && dbg_elf_find_line_by_addr(&m->prog_elf, rel, &cf, &cl, &c_stmt)
            && c_stmt && (cl != start_line || strcmp(cf, start_file) != 0)) {
            mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
            return;
        }
    }
    mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
}

static void mdb_cmd_finish(struct mdb_state *m)
{
    if (!m->live || !m->stopped || m->ops == NULL) {
        fprintf(m->out, "No stopped live process.\n");
        return;
    }
    mdb_refresh_regs(m);
    bool in_prologue = false;
    if (m->has_prog) {
        uint64_t rel = mdb_to_elf_addr(m, m->regs.sepc);
        if (rel != UINT64_MAX) {
            uint64_t sym_off = 0U;
            bool is_stmt = true;
            if (dbg_elf_find_sym_addr(&m->prog_elf, rel, &sym_off) != NULL && sym_off == 0U) {
                in_prologue = true;
            } else if (dbg_elf_find_line_by_addr(&m->prog_elf, rel, NULL, NULL, &is_stmt) && !is_stmt) {
                in_prologue = true;
            }
        }
    }
    uint64_t ret_pc = m->regs.ra;
    uint64_t caller_sp = in_prologue ? m->regs.sp : m->regs.s0;
    uint8_t slot[16];

    if (!in_prologue && m->regs.s0 >= 16U && (m->regs.s0 & 7U) == 0U && m->regs.s0 >= m->regs.sp
        && mdb_read_mem(m, m->regs.s0 - 16U, slot, 16U, false)) {
        uint64_t saved_ra = dbg_r64(slot + 8U);
        if (saved_ra != 0U && (saved_ra & 1U) == 0U) {
            ret_pc = saved_ra;
        }
    }
    if (ret_pc == 0U || (ret_pc & 1U) != 0U) {
        fprintf(m->out, "Cannot determine return address.\n");
        return;
    }
    if (mdb_find_bp_at(m, m->regs.sepc) != NULL) {
        if (!mdb_step_one(m, false)) return;
    }
    bool hit_bp = false;
    if (mdb_run_until_pc(m, ret_pc, caller_sp, &hit_bp)) {
        mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
    }
}

/* Discover randomized ASLR PIE load_bias via /lib/ld.so _dl_debug_state rendezvous. */
static bool mdb_pie_rendezvous(struct mdb_state *m, bool stop_at_entry, int init_ws)
{
    const char *interp = (m->has_prog && m->prog_elf.type == DBG_ET_DYN)
        ? dbg_elf_interp(&m->prog_elf) : NULL;

    if (interp == NULL) {
        return false;
    }
    uint64_t ds_va = 0U;
    if (dbg_elf_load(interp, &m->probe_elf)) {
        const struct dbg_sym *ds = dbg_elf_find_sym_name(&m->probe_elf, "_dl_debug_state");
        if (ds != NULL) {
            ds_va = ds->value;
        }
        dbg_elf_free(&m->probe_elf);
    }
    if (ds_va == 0U || (ds_va & 1U) != 0U) {
        (void)init_ws;
        return false;
    }
    uint16_t orig = 0U;
    if (!mdb_read_u16_raw(m, ds_va, &orig) || !mdb_write_u16_text(m, ds_va, MDB_CEBREAK)) {
        return false;
    }
    m->stopped = false;
    if (m->ops->cont(m->ops->ctx, m->pid, 0, false) != 0) {
        m->stopped = true;
        (void)mdb_write_u16_text(m, ds_va, orig);
        fprintf(m->out, "continue failed\n");
        return true;
    }
    int ws = 0;
    if (m->ops->wait_stop(m->ops->ctx, m->pid, &ws) != m->pid) {
        fprintf(m->out, "wait failed\n");
        return true;
    }
    if (!WIFSTOPPED(ws)) {
        mdb_print_stop(m, ws);
        return true;
    }
    m->stopped = true;
    (void)mdb_write_u16_text(m, ds_va, orig);
    mdb_refresh_regs(m);

    if (WSTOPSIG(ws) != SIGTRAP || m->regs.sepc != ds_va) {
        mdb_print_stop(m, ws);
        return true;
    }
    m->load_bias = m->regs.a0;
    m->pie_entry = m->regs.a1;
    m->pie_ready = true;
    mdb_relocate_bps(m);
    mdb_install_all_bps(m);

    if (stop_at_entry) {
        uint64_t stop_va = m->pie_entry;
        const struct dbg_sym *main_sym = dbg_elf_find_sym_name(&m->prog_elf, "main");
        if (main_sym != NULL && main_sym->shndx < 0xff00U
            && main_sym->value != 0U && (main_sym->value & 1U) == 0U
            && main_sym->value <= UINT64_MAX - m->load_bias) {
            stop_va = m->load_bias + main_sym->value;
        }
        if (stop_va != 0U && (stop_va & 1U) == 0U) {
            bool hit_bp = false;
            if (mdb_run_until_pc(m, stop_va, 0U, &hit_bp)) {
                mdb_print_stop(m, (SIGTRAP << 8) | 0x7f);
            }
        } else {
            fprintf(m->out, "Invalid PIE entry address 0x%" PRIx64 "\n", stop_va);
            mdb_print_stop(m, ws);
        }
        return true;
    }
    m->stopped = false;
    if (m->ops->cont(m->ops->ctx, m->pid, 0, false) != 0) {
        m->stopped = true;
        fprintf(m->out, "continue failed\n");
        return true;
    }
    if (m->ops->wait_stop(m->ops->ctx, m->pid, &ws) == m->pid) {
        mdb_print_stop(m, ws);
    }
    return true;
}

static bool mdb_exec_command(struct mdb_state *m, char *line)
{
    char *toks[4] = {NULL, NULL, NULL, NULL};
    size_t ntok = 0U;
    char *p = line;

    while (*p != '\0' && ntok < 4U) {
        while (*p != '\0' && isspace((unsigned char)*p)) ++p;
        if (*p == '\0' || *p == '#') break;
        toks[ntok++] = p;
        while (*p != '\0' && !isspace((unsigned char)*p)) ++p;
        if (*p != '\0') {
            *p++ = '\0';
        }
    }
    if (ntok == 0U) {
        return true;
    }
    const char *c = toks[0];

    if (strcmp(c, "q") == 0 || strcmp(c, "quit") == 0) {
        return false;
    }
    if (strcmp(c, "h") == 0 || strcmp(c, "help") == 0) {
        fprintf(m->out, "Commands: run(r), start, cont(c), si, step(s), next(n), finish(fin), list(l) [loc], b <file:line|sym|addr>, del <id>, info break, regs, set $<r>=<v>, disas [addr [n]], x[/n{g,w,b,i}] <addr>, bt, detach, kill, quit(q)\n");
        return true;
    }
    if (strcmp(c, "regs") == 0 || (strcmp(c, "info") == 0 && ntok >= 2U && toks[1][0] == 'r')
        || (strcmp(c, "i") == 0 && ntok >= 2U && toks[1][0] == 'r')) {
        mdb_cmd_regs(m);
        return true;
    }
    if (strcmp(c, "bt") == 0 || strcmp(c, "backtrace") == 0) {
        mdb_cmd_bt(m);
        return true;
    }
    if (strcmp(c, "l") == 0 || strcmp(c, "list") == 0) {
        mdb_cmd_list(m, ntok >= 2U ? toks[1] : NULL);
        return true;
    }
    if (strcmp(c, "disas") == 0 || strcmp(c, "disassemble") == 0) {
        mdb_cmd_disas(m, ntok >= 2U ? toks[1] : NULL, ntok >= 3U ? toks[2] : NULL);
        return true;
    }
    if (c[0] == 'x' && (c[1] == '\0' || c[1] == '/')) {
        if (ntok < 2U) {
            fprintf(m->out, "usage: x[/n{g,w,b,i}] <addr|sym|$reg>\n");
        } else {
            mdb_cmd_examine(m, c, toks[1]);
        }
        return true;
    }
    if (strcmp(c, "b") == 0 || strcmp(c, "break") == 0) {
        uint64_t rel_addr = 0U;
        bool is_rel = false;

        if (ntok < 2U || !mdb_resolve_bp_target(m, toks[1], &rel_addr, &is_rel)
            || (rel_addr & 1U) != 0U) {
            fprintf(m->out, "Invalid breakpoint target.\n");
            return true;
        }
        uint64_t live_addr = is_rel ? mdb_to_live_addr(m, rel_addr) : rel_addr;
        bool dup = (mdb_find_bp_at(m, live_addr) != NULL);
        if (!dup && is_rel) {
            for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
                if (m->bps[i].active && m->bps[i].is_rel && m->bps[i].rel_addr == rel_addr) {
                    dup = true;
                    break;
                }
            }
        }
        if (dup) {
            fprintf(m->out, "Breakpoint already set at 0x%" PRIx64 "\n", live_addr);
            return true;
        }
        for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
            if (!m->bps[i].active) {
                m->bps[i] = (struct mdb_bp){
                    .active = true,
                    .installed = false,
                    .is_rel = is_rel,
                    .id = ++m->next_bp_id,
                    .rel_addr = rel_addr,
                    .addr = live_addr,
                    .saved_insn = 0U,
                };
                if (m->live && m->stopped && (!is_rel || m->pie_ready)) {
                    mdb_install_all_bps(m);
                }
                fprintf(m->out, "Breakpoint %u at ", m->bps[i].id);
                mdb_print_addr_sym(m, live_addr);
                fputc('\n', m->out);
                return true;
            }
        }
        fprintf(m->out, "Breakpoint table full.\n");
        return true;
    }
    if (strcmp(c, "ib") == 0 || ((strcmp(c, "info") == 0 || strcmp(c, "i") == 0)
        && ntok >= 2U && toks[1][0] == 'b')) {
        for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
            if (m->bps[i].active) {
                fprintf(m->out, "  #%u ", m->bps[i].id);
                mdb_print_addr_sym(m, m->bps[i].addr);
                fprintf(m->out, " [%s]\n", m->bps[i].installed ? "active" : "pending");
            }
        }
        return true;
    }
    if (strcmp(c, "d") == 0 || strcmp(c, "del") == 0 || strcmp(c, "delete") == 0) {
        if (ntok < 2U) {
            fprintf(m->out, "usage: del <id>\n");
            return true;
        }
        uint32_t id = (uint32_t)strtoul(toks[1], NULL, 10);

        for (size_t i = 0U; i < MDB_MAX_BP; ++i) {
            if (m->bps[i].active && m->bps[i].id == id) {
                if (m->live && m->stopped && m->bps[i].installed) {
                    (void)mdb_write_u16_text(m, m->bps[i].addr, m->bps[i].saved_insn);
                }
                m->bps[i].active = false;
                m->bps[i].installed = false;
                fprintf(m->out, "Deleted breakpoint %u\n", id);
                return true;
            }
        }
        fprintf(m->out, "No breakpoint #%u\n", id);
        return true;
    }
    if (strcmp(c, "set") == 0 && ntok >= 2U) {
        if (!m->live || !m->stopped || m->ops == NULL) {
            fprintf(m->out, "No stopped live process.\n");
            return true;
        }
        char *eq = strchr(toks[1], '=');
        const char *rname = toks[1];
        const char *vstr = NULL;

        if (eq != NULL) {
            *eq = '\0';
            vstr = eq + 1;
        } else if (ntok >= 4U && strcmp(toks[2], "=") == 0) {
            vstr = toks[3];
        } else if (ntok >= 3U) {
            vstr = toks[2];
        }
        uint64_t val = 0U;

        if (vstr == NULL || !mdb_resolve_expr(m, vstr, &val)) {
            fprintf(m->out, "usage: set $<reg> = <value>\n");
            return true;
        }
        mdb_refresh_regs(m);
        if (!dbg_regs_set_by_name(&m->regs, rname, val)
            || m->ops->setregs(m->ops->ctx, m->pid, &m->regs) != 0) {
            fprintf(m->out, "Failed to set register '%s'\n", rname);
        }
        return true;
    }
    if (strcmp(c, "r") == 0 || strcmp(c, "run") == 0 || strcmp(c, "start") == 0) {
        bool stop_at_entry = strcmp(c, "start") == 0;

        if (m->run_argv == NULL || m->ops == NULL || m->ops->spawn_traced == NULL) {
            fprintf(m->out, "No executable configured to run.\n");
            return true;
        }
        if (m->live) {
            (void)m->ops->kill_target(m->ops->ctx, m->pid);
            int st0 = 0;
            (void)m->ops->wait_stop(m->ops->ctx, m->pid, &st0);
        }
        mdb_reset_live_state(m);
        m->pid = m->ops->spawn_traced(m->ops->ctx, m->run_argv);
        if (m->pid < 0) {
            fprintf(m->out, "Failed to start '%s': %s\n", m->run_argv[0], strerror(errno));
            return true;
        }
        int ws = 0;

        if (m->ops->wait_stop(m->ops->ctx, m->pid, &ws) != m->pid || !WIFSTOPPED(ws)) {
            mdb_print_stop(m, ws);
            return true;
        }
        m->live = true;
        m->stopped = true;
        if (mdb_pie_rendezvous(m, stop_at_entry, ws)) {
            return true;
        }
        mdb_install_all_bps(m);
        if (stop_at_entry) {
            mdb_print_stop(m, ws);
            return true;
        }
        /* Continue from initial exec SIGTRAP until first breakpoint or exit! */
        m->stopped = false;
        if (m->ops->cont(m->ops->ctx, m->pid, 0, false) != 0) {
            m->stopped = true;
            fprintf(m->out, "continue failed\n");
            return true;
        }
        if (m->ops->wait_stop(m->ops->ctx, m->pid, &ws) == m->pid) {
            mdb_print_stop(m, ws);
        }
        return true;
    }
    if (strcmp(c, "c") == 0 || strcmp(c, "cont") == 0 || strcmp(c, "continue") == 0) {
        if (!m->live || !m->stopped || m->ops == NULL) {
            fprintf(m->out, "No stopped live process.\n");
            return true;
        }
        mdb_refresh_regs(m);
        if (mdb_find_bp_at(m, m->regs.sepc) != NULL) {
            if (!mdb_step_one(m, false)) {
                return true;
            }
        }
        mdb_install_all_bps(m);
        m->stopped = false;
        if (m->ops->cont(m->ops->ctx, m->pid, 0, false) != 0) {
            m->stopped = true;
            fprintf(m->out, "continue failed\n");
            return true;
        }
        int ws = 0;

        if (m->ops->wait_stop(m->ops->ctx, m->pid, &ws) == m->pid) {
            mdb_print_stop(m, ws);
        }
        return true;
    }
    if (strcmp(c, "si") == 0 || strcmp(c, "stepi") == 0) {
        (void)mdb_step_one(m, true);
        return true;
    }
    if (strcmp(c, "s") == 0 || strcmp(c, "step") == 0) {
        mdb_cmd_source_step(m, false);
        return true;
    }
    if (strcmp(c, "n") == 0 || strcmp(c, "next") == 0) {
        mdb_cmd_source_step(m, true);
        return true;
    }
    if (strcmp(c, "fin") == 0 || strcmp(c, "finish") == 0) {
        mdb_cmd_finish(m);
        return true;
    }
    if (strcmp(c, "detach") == 0) {
        if (m->live && m->stopped && m->ops != NULL) {
            mdb_remove_all_bps(m);
            (void)m->ops->detach(m->ops->ctx, m->pid, 0);
            fprintf(m->out, "Detached from process %ld\n", (long)m->pid);
            mdb_reset_live_state(m);
        }
        return true;
    }
    if (strcmp(c, "kill") == 0) {
        if (m->live && m->ops != NULL) {
            (void)m->ops->kill_target(m->ops->ctx, m->pid);
            int ws = 0;
            (void)m->ops->wait_stop(m->ops->ctx, m->pid, &ws);
            fprintf(m->out, "Killed process %ld\n", (long)m->pid);
            mdb_reset_live_state(m);
        }
        return true;
    }
    fprintf(m->out, "Unknown command '%s'. Type 'help'.\n", c);
    return true;
}

int dbg_mdb_run(
    const struct dbg_target_ops *ops,
    int argc,
    char **argv,
    FILE *in_stream,
    FILE *out_stream
)
{
    struct mdb_state *m = (struct mdb_state *)calloc(1U, sizeof(*m));
    size_t ex_count = 0U;
    pid_t attach_pid = 0;
    int argi = 1;
    int rc = 0;

    if (m == NULL) {
        return 1;
    }
    m->ops = ops;
    m->in = in_stream != NULL ? in_stream : stdin;
    m->out = out_stream != NULL ? out_stream : stdout;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        const char *a = argv[argi];

        if (strcmp(a, "--") == 0) {
            ++argi;
            break;
        }
        if (strcmp(a, "-b") == 0 || strcmp(a, "--batch") == 0) {
            m->batch = true;
            ++argi;
        } else if ((strcmp(a, "-ex") == 0 || strcmp(a, "-x") == 0) && argi + 1 < argc) {
            if (ex_count < MDB_MAX_EX) {
                m->ex_cmds[ex_count++] = argv[argi + 1];
            }
            argi += 2;
        } else if (strcmp(a, "-p") == 0 && argi + 1 < argc) {
            char *endp = NULL;
            long p = strtol(argv[argi + 1], &endp, 10);

            if (endp == argv[argi + 1] || *endp != '\0' || p <= 0) {
                fprintf(stderr, "mdb: invalid pid '%s'\n", argv[argi + 1]);
                free(m);
                return 2;
            }
            attach_pid = (pid_t)p;
            argi += 2;
        } else {
            fprintf(stderr, "usage: mdb [-b] [-ex cmd]... [-p pid] [prog [core | args...]]\n");
            free(m);
            return 2;
        }
    }

    if (argi < argc) {
        m->prog_path = argv[argi];
        if (dbg_elf_load(m->prog_path, &m->prog_elf)) {
            m->has_prog = true;
            m->regs.sepc = m->prog_elf.entry;
        }
        /* Check if 2nd positional argument is an ELF64 ET_CORE file */
        if (attach_pid == 0 && argi + 1 < argc) {
            if (dbg_elf_load(argv[argi + 1], &m->probe_elf)) {
                if (m->probe_elf.type == DBG_ET_CORE && m->probe_elf.core.valid) {
                    m->core_elf = m->probe_elf;
                    memset(&m->probe_elf, 0, sizeof(m->probe_elf));
                    m->has_core = true;
                    m->regs = m->core_elf.core.regs;
                    fprintf(m->out, "Core dump loaded: pid=%u signal=%u sepc=",
                            m->core_elf.core.pid, m->core_elf.core.cursig);
                    mdb_print_addr_sym(m, m->regs.sepc);
                    fputc('\n', m->out);
                } else {
                    dbg_elf_free(&m->probe_elf);
                }
            }
        }
        if (!m->has_core && attach_pid == 0) {
            m->run_argv = &argv[argi];
        }
    }

    if (attach_pid != 0) {
        if (ops == NULL || ops->attach(ops->ctx, attach_pid) != 0) {
            fprintf(stderr, "mdb: attach pid %ld failed: %s\n", (long)attach_pid, strerror(errno));
            rc = 1;
            goto cleanup;
        }
        m->pid = attach_pid;
        m->attached = true;
        int ws = 0;

        if (ops->wait_stop(ops->ctx, m->pid, &ws) == m->pid && WIFSTOPPED(ws)) {
            m->live = true;
            m->stopped = true;
            fprintf(m->out, "Attached to process %ld\n", (long)m->pid);
            mdb_print_stop(m, ws);
        } else {
            rc = 1;
            goto cleanup;
        }
    }

    bool keep_going = true;

    for (size_t i = 0U; i < ex_count && keep_going; ++i) {
        (void)snprintf(m->line, sizeof(m->line), "%s", m->ex_cmds[i]);
        keep_going = mdb_exec_command(m, m->line);
    }
    while (keep_going && !m->batch) {
        if (in_stream == stdin) {
            fprintf(m->out, "(mdb) ");
            fflush(m->out);
        }
        if (fgets(m->line, (int)sizeof(m->line), m->in) == NULL) {
            break;
        }
        keep_going = mdb_exec_command(m, m->line);
    }

cleanup:
    if (m->live && m->ops != NULL) {
        if (m->stopped) {
            mdb_remove_all_bps(m);
            if (m->attached) {
                (void)m->ops->detach(m->ops->ctx, m->pid, 0);
            } else {
                (void)m->ops->kill_target(m->ops->ctx, m->pid);
                int ws = 0;
                (void)m->ops->wait_stop(m->ops->ctx, m->pid, &ws);
            }
        }
    }
    if (m->has_core) {
        dbg_elf_free(&m->core_elf);
    }
    if (m->has_prog) {
        dbg_elf_free(&m->prog_elf);
    }
    free(m);
    return rc;
}

int dbg_cmd_mdb(int argc, char **argv)
{
    return dbg_mdb_run(dbg_live_target_ops(), argc, argv, stdin, stdout);
}
