#include "user/posix_dbg_utils/dbg_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool read_uleb128(const uint8_t *buf, size_t *pos, size_t end, uint64_t *out)
{
    uint64_t val = 0U;
    unsigned shift = 0U;

    while (*pos < end) {
        uint8_t b = buf[(*pos)++];
        if (shift < 64U) {
            val |= (uint64_t)(b & 0x7fU) << shift;
        }
        if ((b & 0x80U) == 0U) {
            if (out != NULL) *out = val;
            return true;
        }
        shift += 7U;
        if (shift > 70U) {
            return false;
        }
    }
    return false;
}

static bool read_sleb128(const uint8_t *buf, size_t *pos, size_t end, int64_t *out)
{
    uint64_t val = 0U;
    unsigned shift = 0U;

    while (*pos < end) {
        uint8_t b = buf[(*pos)++];
        if (shift < 64U) {
            val |= (uint64_t)(b & 0x7fU) << shift;
        }
        shift += 7U;
        if ((b & 0x80U) == 0U) {
            if (shift < 64U && (b & 0x40U) != 0U) {
                val |= (~UINT64_C(0)) << shift;
            }
            if (out != NULL) *out = (int64_t)val;
            return true;
        }
        if (shift > 70U) {
            return false;
        }
    }
    return false;
}

static bool read_cstr(const uint8_t *buf, size_t *pos, size_t end, const char **out)
{
    if (*pos >= end) return false;
    const uint8_t *start = buf + *pos;
    const void *nul = memchr(start, '\0', end - *pos);
    if (nul == NULL) return false;
    size_t slen = (size_t)((const uint8_t *)nul - start);
    *out = (const char *)start;
    *pos += slen + 1U;
    return true;
}

static bool elf_intern_dwarf_file(
    struct dbg_elf *elf,
    size_t *cap_io,
    const char *dir,
    const char *fname,
    uint32_t *idx_out
)
{
    char *joined = NULL;
    const char *full = fname;

    if (dir != NULL && dir[0] != '\0' && fname[0] != '/') {
        size_t dl = strlen(dir);
        size_t fl = strlen(fname);
        bool need_slash = (dir[dl - 1U] != '/');
        joined = (char *)malloc(dl + (need_slash ? 1U : 0U) + fl + 1U);
        if (joined == NULL) return false;
        memcpy(joined, dir, dl);
        size_t p = dl;
        if (need_slash) joined[p++] = '/';
        memcpy(joined + p, fname, fl + 1U);
        full = joined;
    }

    for (size_t i = 0U; i < elf->dwarf_file_count; ++i) {
        if (strcmp(elf->dwarf_files[i], full) == 0) {
            free(joined);
            *idx_out = (uint32_t)i;
            return true;
        }
    }
    if (elf->dwarf_file_count >= *cap_io) {
        size_t nc = *cap_io == 0U ? 16U : (*cap_io * 2U);
        char **nf = (char **)realloc(elf->dwarf_files, nc * sizeof(*nf));
        if (nf == NULL) {
            free(joined);
            return false;
        }
        elf->dwarf_files = nf;
        *cap_io = nc;
    }
    char *copy = joined != NULL ? joined : strdup(full);
    if (copy == NULL) return false;
    uint32_t idx = (uint32_t)elf->dwarf_file_count;
    elf->dwarf_files[elf->dwarf_file_count++] = copy;
    *idx_out = idx;
    return true;
}

static bool elf_push_line(
    struct dbg_elf *elf,
    size_t *cap_io,
    uint64_t addr,
    uint32_t file_idx,
    uint32_t line,
    bool is_stmt,
    bool end_seq
)
{
    if (elf->dwarf_line_count >= *cap_io) {
        size_t nc = *cap_io == 0U ? 64U : (*cap_io * 2U);
        struct dbg_line_entry *nl = (struct dbg_line_entry *)realloc(
            elf->dwarf_lines, nc * sizeof(*nl)
        );
        if (nl == NULL) return false;
        elf->dwarf_lines = nl;
        *cap_io = nc;
    }
    elf->dwarf_lines[elf->dwarf_line_count++] = (struct dbg_line_entry){
        .addr = addr,
        .file_idx = file_idx,
        .line = line,
        .is_stmt = is_stmt,
        .end_seq = end_seq,
    };
    return true;
}

static void dwarf_parse_unit(
    struct dbg_elf *elf,
    const uint8_t *buf,
    size_t unit_start,
    size_t unit_end,
    size_t *fcap_io,
    size_t *lcap_io
)
{
    size_t pos = unit_start;
    if (unit_end - pos < 12U) return;

    uint16_t version = dbg_r16(buf + pos);
    pos += 2U;
    if (version < 2U || version > 4U) return;

    uint32_t hdr_len = dbg_r32(buf + pos);
    pos += 4U;
    if (hdr_len > unit_end - pos) return;
    size_t prog_start = pos + hdr_len;

    if (prog_start - pos < 6U) return;
    uint8_t min_insn_len = buf[pos++];
    uint8_t max_ops = (version >= 4U) ? buf[pos++] : 1U;
    if (pos + 4U > prog_start || min_insn_len == 0U || max_ops == 0U) return;
    uint8_t def_is_stmt = buf[pos++];
    int8_t line_base = (int8_t)buf[pos++];
    uint8_t line_range = buf[pos++];
    uint8_t opcode_base = buf[pos++];

    if (opcode_base == 0U || (size_t)(opcode_base - 1U) > prog_start - pos) return;
    const uint8_t *std_lens = buf + pos;
    pos += (size_t)(opcode_base - 1U);

    /* Include directories table */
    const char **dirs = NULL;
    size_t dir_cnt = 0U;
    size_t dir_cap = 0U;

    while (pos < prog_start) {
        const char *ds = NULL;
        if (!read_cstr(buf, &pos, prog_start, &ds)) break;
        if (ds[0] == '\0') break;
        if (dir_cnt >= dir_cap) {
            size_t nc = dir_cap == 0U ? 8U : dir_cap * 2U;
            const char **nd = (const char **)realloc(dirs, nc * sizeof(*nd));
            if (nd == NULL) { free(dirs); return; }
            dirs = nd;
            dir_cap = nc;
        }
        dirs[dir_cnt++] = ds;
    }

    /* File names table (1-based DWARF indices -> 0-based elf->dwarf_files indices) */
    uint32_t *ufiles = NULL;
    size_t ufile_cnt = 0U;
    size_t ufile_cap = 0U;

    while (pos < prog_start) {
        const char *fn = NULL;
        if (!read_cstr(buf, &pos, prog_start, &fn)) break;
        if (fn[0] == '\0') break;
        uint64_t didx = 0U, mtime = 0U, fsz = 0U;
        if (!read_uleb128(buf, &pos, prog_start, &didx)
            || !read_uleb128(buf, &pos, prog_start, &mtime)
            || !read_uleb128(buf, &pos, prog_start, &fsz)) {
            break;
        }
        const char *dstr = (didx > 0U && didx <= dir_cnt) ? dirs[didx - 1U] : NULL;
        uint32_t gidx = 0U;
        if (!elf_intern_dwarf_file(elf, fcap_io, dstr, fn, &gidx)) break;
        if (ufile_cnt >= ufile_cap) {
            size_t nc = ufile_cap == 0U ? 8U : ufile_cap * 2U;
            uint32_t *nu = (uint32_t *)realloc(ufiles, nc * sizeof(*nu));
            if (nu == NULL) break;
            ufiles = nu;
            ufile_cap = nc;
        }
        ufiles[ufile_cnt++] = gidx;
    }

    /* Execute DWARF line-number state machine */
    pos = prog_start;
    uint64_t sm_addr = 0U;
    uint32_t sm_file = 1U;
    int64_t sm_line = 1;
    bool sm_is_stmt = (def_is_stmt != 0U);

    while (pos < unit_end) {
        uint8_t op = buf[pos++];
        if (op == 0U) {
            uint64_t ext_len = 0U;
            if (!read_uleb128(buf, &pos, unit_end, &ext_len) || ext_len > unit_end - pos) {
                break;
            }
            size_t ext_end = pos + (size_t)ext_len;
            if (ext_len >= 1U) {
                uint8_t sub = buf[pos++];
                if (sub == 1U) { /* DW_LNE_end_sequence */
                    uint32_t gf = (sm_file >= 1U && sm_file <= ufile_cnt) ? ufiles[sm_file - 1U] : 0U;
                    uint32_t gl = (sm_line > 0 && sm_line <= (int64_t)UINT32_MAX) ? (uint32_t)sm_line : 1U;
                    (void)elf_push_line(elf, lcap_io, sm_addr, gf, gl, sm_is_stmt, true);
                    sm_addr = 0U;
                    sm_file = 1U;
                    sm_line = 1;
                    sm_is_stmt = (def_is_stmt != 0U);
                } else if (sub == 2U) { /* DW_LNE_set_address */
                    size_t alen = ext_end - pos;
                    if (alen == 8U) sm_addr = dbg_r64(buf + pos);
                    else if (alen == 4U) sm_addr = dbg_r32(buf + pos);
                } else if (sub == 3U) { /* DW_LNE_define_file */
                    const char *fn = NULL;
                    uint64_t didx = 0U, mt = 0U, fs = 0U;
                    if (read_cstr(buf, &pos, ext_end, &fn)
                        && read_uleb128(buf, &pos, ext_end, &didx)
                        && read_uleb128(buf, &pos, ext_end, &mt)
                        && read_uleb128(buf, &pos, ext_end, &fs)) {
                        const char *dstr = (didx > 0U && didx <= dir_cnt) ? dirs[didx - 1U] : NULL;
                        uint32_t gidx = 0U;
                        if (elf_intern_dwarf_file(elf, fcap_io, dstr, fn, &gidx)) {
                            if (ufile_cnt >= ufile_cap) {
                                size_t nc = ufile_cap == 0U ? 8U : ufile_cap * 2U;
                                uint32_t *nu = (uint32_t *)realloc(ufiles, nc * sizeof(*nu));
                                if (nu != NULL) { ufiles = nu; ufile_cap = nc; }
                            }
                            if (ufile_cnt < ufile_cap) ufiles[ufile_cnt++] = gidx;
                        }
                    }
                }
            }
            pos = ext_end;
        } else if (op < opcode_base) {
            uint64_t uval = 0U;
            int64_t sval = 0;
            switch (op) {
            case 1U: { /* DW_LNS_copy */
                if (sm_file >= 1U && sm_file <= ufile_cnt
                    && sm_line > 0 && sm_line <= (int64_t)UINT32_MAX) {
                    (void)elf_push_line(
                        elf, lcap_io, sm_addr, ufiles[sm_file - 1U],
                        (uint32_t)sm_line, sm_is_stmt, false
                    );
                }
                break;
            }
            case 2U: /* DW_LNS_advance_pc */
                if (!read_uleb128(buf, &pos, unit_end, &uval)) pos = unit_end;
                else sm_addr += uval * (uint64_t)min_insn_len;
                break;
            case 3U: /* DW_LNS_advance_line */
                if (!read_sleb128(buf, &pos, unit_end, &sval)) pos = unit_end;
                else sm_line = (int64_t)((uint64_t)sm_line + (uint64_t)sval);
                break;
            case 4U: /* DW_LNS_set_file */
                if (!read_uleb128(buf, &pos, unit_end, &uval)) pos = unit_end;
                else sm_file = (uval <= (uint64_t)UINT32_MAX) ? (uint32_t)uval : 0U;
                break;
            case 5U: /* DW_LNS_set_column */
                if (!read_uleb128(buf, &pos, unit_end, &uval)) pos = unit_end;
                break;
            case 6U: /* DW_LNS_negate_stmt */
                sm_is_stmt = !sm_is_stmt;
                break;
            case 7U: /* DW_LNS_set_basic_block */
            case 10U: /* DW_LNS_set_prologue_end */
            case 11U: /* DW_LNS_set_epilogue_begin */
                break;
            case 8U: /* DW_LNS_const_add_pc */
                if (line_range > 0U) {
                    sm_addr += (uint64_t)((255U - opcode_base) / line_range) * (uint64_t)min_insn_len;
                }
                break;
            case 9U: /* DW_LNS_fixed_advance_pc */
                if (unit_end - pos < 2U) pos = unit_end;
                else { sm_addr += dbg_r16(buf + pos); pos += 2U; }
                break;
            case 12U: /* DW_LNS_set_isa */
                if (!read_uleb128(buf, &pos, unit_end, &uval)) pos = unit_end;
                break;
            default: {
                uint8_t nops = std_lens[op - 1U];
                for (uint8_t k = 0U; k < nops; ++k) {
                    if (!read_uleb128(buf, &pos, unit_end, &uval)) {
                        pos = unit_end;
                        break;
                    }
                }
                break;
            }
            }
        } else {
            if (line_range == 0U) break;
            uint8_t adj = (uint8_t)(op - opcode_base);
            int64_t ldelta = (int64_t)line_base + (int64_t)(adj % line_range);
            sm_addr += (uint64_t)(adj / line_range) * (uint64_t)min_insn_len;
            sm_line = (int64_t)((uint64_t)sm_line + (uint64_t)ldelta);
            if (sm_file >= 1U && sm_file <= ufile_cnt
                && sm_line > 0 && sm_line <= (int64_t)UINT32_MAX) {
                (void)elf_push_line(
                    elf, lcap_io, sm_addr, ufiles[sm_file - 1U],
                    (uint32_t)sm_line, sm_is_stmt, false
                );
            }
        }
    }

    free(ufiles);
    free(dirs);
}

struct dwarf_seq_span {
    size_t start;
    size_t len;
    uint64_t lo_addr;
    uint64_t hi_addr;
    size_t orig_idx;
};

static int dwarf_seq_cmp(const void *a, const void *b)
{
    const struct dwarf_seq_span *sa = (const struct dwarf_seq_span *)a;
    const struct dwarf_seq_span *sb = (const struct dwarf_seq_span *)b;
    if (sa->lo_addr != sb->lo_addr) return sa->lo_addr < sb->lo_addr ? -1 : 1;
    if (sa->hi_addr != sb->hi_addr) return sa->hi_addr < sb->hi_addr ? -1 : 1;
    if (sa->orig_idx != sb->orig_idx) return sa->orig_idx < sb->orig_idx ? -1 : 1;
    return 0;
}

static void dwarf_sort_sequences(struct dbg_elf *elf)
{
    if (elf->dwarf_line_count < 2U) return;
    size_t n = elf->dwarf_line_count;
    size_t seq_cap = 16U;
    size_t seq_cnt = 0U;
    struct dwarf_seq_span *seqs = (struct dwarf_seq_span *)malloc(seq_cap * sizeof(*seqs));
    if (seqs == NULL) return;

    size_t i = 0U;
    while (i < n) {
        size_t s = i;
        uint64_t prev = elf->dwarf_lines[i].addr;
        while (i < n) {
            if (i > s && elf->dwarf_lines[i].addr < prev) {
                break;
            }
            prev = elf->dwarf_lines[i].addr;
            bool is_end = elf->dwarf_lines[i].end_seq;
            ++i;
            if (is_end) break;
        }
        if (seq_cnt >= seq_cap) {
            size_t nc = seq_cap * 2U;
            struct dwarf_seq_span *ns = (struct dwarf_seq_span *)realloc(seqs, nc * sizeof(*ns));
            if (ns == NULL) { free(seqs); return; }
            seqs = ns;
            seq_cap = nc;
        }
        seqs[seq_cnt] = (struct dwarf_seq_span){
            .start = s,
            .len = i - s,
            .lo_addr = elf->dwarf_lines[s].addr,
            .hi_addr = elf->dwarf_lines[i - 1U].addr,
            .orig_idx = seq_cnt,
        };
        ++seq_cnt;
    }
    if (seq_cnt > 1U) {
        qsort(seqs, seq_cnt, sizeof(*seqs), dwarf_seq_cmp);
        struct dbg_line_entry *sorted = (struct dbg_line_entry *)malloc(n * sizeof(*sorted));
        if (sorted != NULL) {
            size_t out_pos = 0U;
            for (size_t k = 0U; k < seq_cnt; ++k) {
                memcpy(sorted + out_pos, elf->dwarf_lines + seqs[k].start, seqs[k].len * sizeof(*sorted));
                out_pos += seqs[k].len;
            }
            free(elf->dwarf_lines);
            elf->dwarf_lines = sorted;
        }
    }
    free(seqs);
}

void dbg_dwarf_parse_lines(struct dbg_elf *elf)
{
    if (elf == NULL || elf->raw == NULL || elf->shdrs == NULL) {
        return;
    }
    const struct dbg_elf_shdr *dbg_sh = NULL;

    for (uint16_t i = 0U; i < elf->shnum; ++i) {
        if (elf->shdrs[i].type != DBG_SHT_NOBITS
            && strcmp(dbg_elf_shname(elf, elf->shdrs[i].name_off), ".debug_line") == 0) {
            dbg_sh = &elf->shdrs[i];
            break;
        }
    }
    if (dbg_sh == NULL || dbg_sh->size < 16U || dbg_sh->offset > elf->raw_len
        || dbg_sh->size > elf->raw_len - dbg_sh->offset) {
        return;
    }

    const uint8_t *buf = elf->raw + dbg_sh->offset;
    size_t sec_end = (size_t)dbg_sh->size;
    size_t pos = 0U;
    size_t fcap = 0U;
    size_t lcap = 0U;

    while (pos + 4U <= sec_end) {
        uint32_t ulen = dbg_r32(buf + pos);
        pos += 4U;
        if (ulen == 0U || ulen >= UINT32_C(0xfffffff0) || ulen > sec_end - pos) {
            break;
        }
        size_t uend = pos + ulen;
        dwarf_parse_unit(elf, buf, pos, uend, &fcap, &lcap);
        pos = uend;
    }
    dwarf_sort_sequences(elf);
}

void dbg_dwarf_free(struct dbg_elf *elf)
{
    if (elf == NULL) return;
    for (size_t i = 0U; i < elf->dwarf_file_count; ++i) {
        free(elf->dwarf_files[i]);
    }
    free(elf->dwarf_files);
    free(elf->dwarf_lines);
    elf->dwarf_files = NULL;
    elf->dwarf_file_count = 0U;
    elf->dwarf_lines = NULL;
    elf->dwarf_line_count = 0U;
}

bool dbg_elf_find_line_by_addr(
    const struct dbg_elf *elf,
    uint64_t addr,
    const char **file_out,
    uint32_t *line_out,
    bool *is_stmt_out
)
{
    if (elf == NULL || elf->dwarf_lines == NULL || elf->dwarf_line_count == 0U
        || elf->dwarf_files == NULL || elf->dwarf_file_count == 0U) {
        return false;
    }
    /* Upper-bound binary search for the last entry with entry.addr <= addr. */
    size_t lo = 0U;
    size_t hi = elf->dwarf_line_count;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2U;
        if (elf->dwarf_lines[mid].addr <= addr) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }
    if (lo == 0U) {
        return false;
    }
    const struct dbg_line_entry *best = &elf->dwarf_lines[lo - 1U];
    if (best->end_seq || best->file_idx >= elf->dwarf_file_count) {
        return false;
    }
    if (lo == elf->dwarf_line_count && best->addr != addr) {
        return false;
    }
    if (file_out != NULL) *file_out = elf->dwarf_files[best->file_idx];
    if (line_out != NULL) *line_out = best->line;
    if (is_stmt_out != NULL) *is_stmt_out = best->is_stmt;
    return true;
}

static bool dwarf_file_matches(const char *full, const char *query)
{
    if (full == NULL || query == NULL || query[0] == '\0') return false;
    if (strcmp(full, query) == 0) return true;
    const char *sl = strrchr(full, '/');
    if (sl != NULL && strcmp(sl + 1, query) == 0) return true;
    size_t fl = strlen(full);
    size_t ql = strlen(query);
    if (fl > ql && full[fl - ql - 1U] == '/' && strcmp(full + fl - ql, query) == 0) {
        return true;
    }
    return false;
}

bool dbg_elf_find_addr_by_line(
    const struct dbg_elf *elf,
    const char *file_query,
    uint32_t line,
    uint64_t *addr_out,
    const char **file_out,
    uint32_t *line_out
)
{
    if (elf == NULL || elf->dwarf_lines == NULL || elf->dwarf_line_count == 0U
        || elf->dwarf_files == NULL || file_query == NULL || line == 0U) {
        return false;
    }
    const struct dbg_line_entry *exact_stmt = NULL;
    const struct dbg_line_entry *exact_any = NULL;
    const struct dbg_line_entry *next_stmt = NULL;

    for (size_t i = 0U; i < elf->dwarf_line_count; ++i) {
        const struct dbg_line_entry *e = &elf->dwarf_lines[i];
        if (e->end_seq || e->file_idx >= elf->dwarf_file_count) continue;
        if (!dwarf_file_matches(elf->dwarf_files[e->file_idx], file_query)) continue;

        if (e->line == line) {
            if (e->is_stmt && exact_stmt == NULL) exact_stmt = e;
            if (exact_any == NULL) exact_any = e;
        } else if (e->line > line && e->is_stmt) {
            if (next_stmt == NULL || e->line < next_stmt->line) {
                next_stmt = e;
            }
        }
    }
    const struct dbg_line_entry *pick = exact_stmt != NULL ? exact_stmt
        : (exact_any != NULL ? exact_any : next_stmt);
    if (pick == NULL) {
        return false;
    }
    if (addr_out != NULL) *addr_out = pick->addr;
    if (file_out != NULL) *file_out = elf->dwarf_files[pick->file_idx];
    if (line_out != NULL) *line_out = pick->line;
    return true;
}
