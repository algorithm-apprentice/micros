#include "user/posix_dbg_utils/dbg_core.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PERF_MAX_SYSCALLS = 32,
    PERF_MAX_HARTS = 8,
    PERF_PATH_MAX = 256,
};

struct perf_stat_snap {
    uint64_t user_ticks;
    uint64_t sys_ticks;
    uint64_t idle_ticks;
    uint64_t irq_total;
    uint64_t irq_timer;
    uint64_t irq_ext;
    uint64_t irq_soft;
    uint64_t ctxt;
    uint64_t syscalls;
    uint64_t page_faults;
    uint64_t tlb_shootdowns;
    uint64_t procs_running;
    uint64_t procs_blocked;
    uint64_t vm_pgfault;
    uint64_t vm_zero;
    uint64_t vm_cow_split;
    uint64_t vm_cow_promote;
    uint64_t vm_file_fault;
    uint64_t vm_shared_fault;
    uint64_t vm_mmap;
    uint64_t vm_munmap;
    uint64_t vm_mprotect;
    uint64_t syscall_cnt[PERF_MAX_SYSCALLS];
    char syscall_name[PERF_MAX_SYSCALLS][24];
    size_t hart_count;
    uint64_t hart_user[PERF_MAX_HARTS];
    uint64_t hart_sys[PERF_MAX_HARTS];
    uint64_t hart_idle[PERF_MAX_HARTS];
    uint32_t hart_id[PERF_MAX_HARTS];
};

struct perf_sample_rec {
    uint64_t seq;
    uint64_t ts_ns;
    uint64_t pid;
    uint32_t ep;
    uint32_t hart;
    uint32_t tid;
    char mode;
    uint64_t pc;
    uint64_t ra;
};

struct perf_sample_vec {
    struct perf_sample_rec *items;
    size_t count;
    size_t cap;
};

struct perf_caller_entry {
    char label[96];
    uint64_t count;
};

struct perf_bucket {
    char label[96];
    char mode;
    uint64_t pid;
    uint64_t count;
    struct perf_caller_entry *callers;
    size_t caller_count;
    size_t caller_cap;
};

static bool perf_parse_u64_base(const char *s, int base, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v;
    unsigned char c0;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    c0 = (unsigned char)s[0];
    if (base == 16) {
        bool ok0 = (c0 >= '0' && c0 <= '9')
            || (c0 >= 'a' && c0 <= 'f')
            || (c0 >= 'A' && c0 <= 'F');

        if (!ok0) {
            return false;
        }
    } else if (c0 < '0' || c0 > '9') {
        return false;
    }
    errno = 0;
    v = strtoull(s, &end, base);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

static bool perf_arg_is_safe(const char *s)
{
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    for (size_t i = 0U; s[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)s[i];

        if (c <= 0x20U || c >= 0x7fU) {
            return false;
        }
    }
    return true;
}

static bool perf_next_tok(const char **p, char *buf, size_t cap)
{
    const char *s = *p;
    size_t n = 0U;

    while (*s == ' ' || *s == '\t' || *s == '\r') {
        ++s;
    }
    if (*s == '\0' || *s == '\n') {
        *p = s;
        return false;
    }
    while (*s != '\0' && *s != '\n' && *s != ' ' && *s != '\t' && *s != '\r') {
        if (n + 1U < cap) {
            buf[n++] = *s;
        }
        ++s;
    }
    buf[n] = '\0';
    *p = s;
    return n > 0U;
}

static uint64_t perf_delta(uint64_t after, uint64_t before)
{
    return after >= before ? (after - before) : 0U;
}

static void perf_parse_proc_stat(const char *text, struct perf_stat_snap *out)
{
    if (text == NULL) {
        return;
    }
    const char *line = text;

    while (*line != '\0') {
        const char *nl = strchr(line, '\n');
        const char *p = line;
        char k[32];
        char v[32];

        if (perf_next_tok(&p, k, sizeof(k))) {
            if (strcmp(k, "cpu") == 0) {
                uint64_t vals[7] = {0};

                for (size_t i = 0U; i < 7U && perf_next_tok(&p, v, sizeof(v)); ++i) {
                    (void)perf_parse_u64_base(v, 10, &vals[i]);
                }
                out->user_ticks = vals[0];
                out->sys_ticks = vals[2];
                out->idle_ticks = vals[3];
            } else if (strncmp(k, "cpu", 3) == 0 && k[3] >= '0' && k[3] <= '9') {
                uint64_t hid = 0U;

                if (
                    perf_parse_u64_base(k + 3, 10, &hid)
                    && out->hart_count < PERF_MAX_HARTS
                ) {
                    uint64_t vals[7] = {0};

                    for (size_t i = 0U; i < 7U && perf_next_tok(&p, v, sizeof(v)); ++i) {
                        (void)perf_parse_u64_base(v, 10, &vals[i]);
                    }
                    size_t idx = out->hart_count++;

                    out->hart_id[idx] = (uint32_t)hid;
                    out->hart_user[idx] = vals[0];
                    out->hart_sys[idx] = vals[2];
                    out->hart_idle[idx] = vals[3];
                }
            } else if (strcmp(k, "intr") == 0) {
                uint64_t vals[4] = {0};

                for (size_t i = 0U; i < 4U && perf_next_tok(&p, v, sizeof(v)); ++i) {
                    (void)perf_parse_u64_base(v, 10, &vals[i]);
                }
                out->irq_total = vals[0];
                out->irq_timer = vals[1];
                out->irq_ext = vals[2];
                out->irq_soft = vals[3];
            } else if (strcmp(k, "ctxt") == 0 && perf_next_tok(&p, v, sizeof(v))) {
                (void)perf_parse_u64_base(v, 10, &out->ctxt);
            } else if (strcmp(k, "syscalls") == 0 && perf_next_tok(&p, v, sizeof(v))) {
                (void)perf_parse_u64_base(v, 10, &out->syscalls);
            } else if (strcmp(k, "page_faults") == 0 && perf_next_tok(&p, v, sizeof(v))) {
                (void)perf_parse_u64_base(v, 10, &out->page_faults);
            } else if (strcmp(k, "tlb_shootdowns") == 0 && perf_next_tok(&p, v, sizeof(v))) {
                (void)perf_parse_u64_base(v, 10, &out->tlb_shootdowns);
            } else if (strcmp(k, "procs_running") == 0 && perf_next_tok(&p, v, sizeof(v))) {
                (void)perf_parse_u64_base(v, 10, &out->procs_running);
            } else if (strcmp(k, "procs_blocked") == 0 && perf_next_tok(&p, v, sizeof(v))) {
                (void)perf_parse_u64_base(v, 10, &out->procs_blocked);
            }
        }
        if (nl == NULL) {
            break;
        }
        line = nl + 1;
    }
}

static void perf_parse_proc_vmstat(const char *text, struct perf_stat_snap *out)
{
    if (text == NULL) {
        return;
    }
    const char *line = text;

    while (*line != '\0') {
        const char *nl = strchr(line, '\n');
        const char *p = line;
        char k[32];
        char v[32];
        uint64_t val = 0U;

        if (
            perf_next_tok(&p, k, sizeof(k))
            && perf_next_tok(&p, v, sizeof(v))
            && perf_parse_u64_base(v, 10, &val)
        ) {
            if (strcmp(k, "pgfault") == 0) out->vm_pgfault = val;
            else if (strcmp(k, "pgalloc_zero") == 0) out->vm_zero = val;
            else if (strcmp(k, "pgcow_split") == 0) out->vm_cow_split = val;
            else if (strcmp(k, "pgcow_promote") == 0) out->vm_cow_promote = val;
            else if (strcmp(k, "pgfault_file") == 0) out->vm_file_fault = val;
            else if (strcmp(k, "pgfault_shared") == 0) out->vm_shared_fault = val;
            else if (strcmp(k, "vm_mmap") == 0) out->vm_mmap = val;
            else if (strcmp(k, "vm_munmap") == 0) out->vm_munmap = val;
            else if (strcmp(k, "vm_mprotect") == 0) out->vm_mprotect = val;
        }
        if (nl == NULL) {
            break;
        }
        line = nl + 1;
    }
}

static void perf_parse_proc_perf_stat(
    const char *text,
    struct perf_stat_snap *out,
    uint64_t *dropped_out
)
{
    if (text == NULL) {
        return;
    }
    const char *line = text;

    while (*line != '\0') {
        const char *nl = strchr(line, '\n');
        const char *p = line;
        char k[32];

        if (perf_next_tok(&p, k, sizeof(k))) {
            if (strcmp(k, "sampler") == 0 && dropped_out != NULL) {
                char kv[48];

                while (perf_next_tok(&p, kv, sizeof(kv))) {
                    if (strncmp(kv, "dropped=", 8) == 0) {
                        (void)perf_parse_u64_base(kv + 8, 10, dropped_out);
                    }
                }
            } else if (strcmp(k, "syscall") == 0 && out != NULL) {
                char op_s[16];
                char name_s[24];
                char cnt_s[32];
                uint64_t op = 0U;
                uint64_t cnt = 0U;

                if (
                    perf_next_tok(&p, op_s, sizeof(op_s))
                    && perf_next_tok(&p, name_s, sizeof(name_s))
                    && perf_next_tok(&p, cnt_s, sizeof(cnt_s))
                    && perf_parse_u64_base(op_s, 10, &op)
                    && perf_parse_u64_base(cnt_s, 10, &cnt)
                    && op < PERF_MAX_SYSCALLS
                ) {
                    out->syscall_cnt[op] = cnt;
                    (void)snprintf(
                        out->syscall_name[op],
                        sizeof(out->syscall_name[op]),
                        "%s",
                        name_s
                    );
                }
            }
        }
        if (nl == NULL) {
            break;
        }
        line = nl + 1;
    }
}

static bool perf_take_snapshot(const struct dbg_perf_ops *ops, struct perf_stat_snap *out)
{
    char *s_stat;
    char *s_vm;
    char *s_perf;

    memset(out, 0, sizeof(*out));
    s_stat = ops->read_proc(ops->ctx, "/proc/stat");
    s_vm = ops->read_proc(ops->ctx, "/proc/vmstat");
    s_perf = ops->read_proc(ops->ctx, "/proc/perf/stat");
    if (s_stat == NULL && s_vm == NULL && s_perf == NULL) {
        return false;
    }
    perf_parse_proc_stat(s_stat, out);
    perf_parse_proc_vmstat(s_vm, out);
    perf_parse_proc_perf_stat(s_perf, out, NULL);
    free(s_stat);
    free(s_vm);
    free(s_perf);
    return true;
}

static bool perf_vec_push(struct perf_sample_vec *vec, const struct perf_sample_rec *rec)
{
    if (vec->count >= vec->cap) {
        size_t ncap = vec->cap == 0U ? 64U : vec->cap * 2U;

        if (ncap < vec->cap || ncap > SIZE_MAX / sizeof(*vec->items)) {
            return false;
        }
        struct perf_sample_rec *ni =
            (struct perf_sample_rec *)realloc(vec->items, ncap * sizeof(*ni));

        if (ni == NULL) {
            return false;
        }
        vec->items = ni;
        vec->cap = ncap;
    }
    vec->items[vec->count++] = *rec;
    return true;
}

static bool perf_parse_sample_line(const char *line, struct perf_sample_rec *rec)
{
    const char *p = line;
    char t[32];
    uint64_t ep = 0U;
    uint64_t hart = 0U;
    uint64_t tid = 0U;

    memset(rec, 0, sizeof(*rec));
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 10, &rec->seq)) return false;
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 10, &rec->ts_ns)) return false;
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 10, &rec->pid)) return false;
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 16, &ep)) return false;
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 10, &hart)) return false;
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 10, &tid)) return false;
    if (!perf_next_tok(&p, t, sizeof(t)) || t[0] == '\0' || t[1] != '\0') return false;
    rec->mode = t[0];
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 16, &rec->pc)) return false;
    if (!perf_next_tok(&p, t, sizeof(t)) || !perf_parse_u64_base(t, 16, &rec->ra)) return false;
    rec->ep = (uint32_t)ep;
    rec->hart = (uint32_t)hart;
    rec->tid = (uint32_t)tid;
    return true;
}

static void perf_drain_into_vec(const struct dbg_perf_ops *ops, struct perf_sample_vec *vec)
{
    char *text = ops->read_proc(ops->ctx, "/proc/perf/samples");

    if (text == NULL) {
        return;
    }
    const char *line = text;

    while (*line != '\0') {
        const char *nl = strchr(line, '\n');
        struct perf_sample_rec rec;

        if (line[0] != '#' && perf_parse_sample_line(line, &rec)) {
            (void)perf_vec_push(vec, &rec);
        }
        if (nl == NULL) {
            break;
        }
        line = nl + 1;
    }
    free(text);
}

struct perf_poll_ctx {
    const struct dbg_perf_ops *ops;
    struct perf_sample_vec *vec;
};

static int perf_poll_cb(void *ctx)
{
    struct perf_poll_ctx *pc = (struct perf_poll_ctx *)ctx;

    perf_drain_into_vec(pc->ops, pc->vec);
    return 0;
}

static void perf_format_symbol(
    const struct dbg_elf *elf,
    char mode,
    uint64_t pid,
    uint32_t ep,
    uint64_t addr,
    char *out,
    size_t cap
)
{
    if (mode == 'I') {
        (void)snprintf(out, cap, "[idle]");
        return;
    }
    if (mode == 'K') {
        (void)snprintf(out, cap, "[kernel] 0x%" PRIx64, addr);
        return;
    }
    if (pid == 0U) {
        (void)snprintf(out, cap, "[svc 0x%08" PRIx32 "] 0x%" PRIx64, ep, addr);
        return;
    }
    if (elf != NULL && elf->sym_count > 0U) {
        uint64_t off = 0U;
        const struct dbg_sym *sym = dbg_elf_find_sym_addr(elf, addr, &off);

        if (sym != NULL && off < UINT64_C(0x100000)) {
            if (off == 0U) {
                (void)snprintf(out, cap, "%s", sym->name);
            } else {
                (void)snprintf(out, cap, "%s+0x%" PRIx64, sym->name, off);
            }
            return;
        }
    }
    (void)snprintf(out, cap, "0x%" PRIx64, addr);
}

static int perf_bucket_cmp(const void *a, const void *b)
{
    const struct perf_bucket *ba = (const struct perf_bucket *)a;
    const struct perf_bucket *bb = (const struct perf_bucket *)b;

    if (ba->count != bb->count) {
        return ba->count > bb->count ? -1 : 1;
    }
    return strcmp(ba->label, bb->label);
}

static int perf_caller_cmp(const void *a, const void *b)
{
    const struct perf_caller_entry *ca = (const struct perf_caller_entry *)a;
    const struct perf_caller_entry *cb = (const struct perf_caller_entry *)b;

    if (ca->count != cb->count) {
        return ca->count > cb->count ? -1 : 1;
    }
    return strcmp(ca->label, cb->label);
}

static void perf_bucket_add_caller(struct perf_bucket *b, const char *caller_lbl)
{
    for (size_t i = 0U; i < b->caller_count; ++i) {
        if (strcmp(b->callers[i].label, caller_lbl) == 0) {
            ++b->callers[i].count;
            return;
        }
    }
    if (b->caller_count >= b->caller_cap) {
        size_t ncap = b->caller_cap == 0U ? 8U : b->caller_cap * 2U;
        struct perf_caller_entry *nc = (struct perf_caller_entry *)realloc(
            b->callers, ncap * sizeof(*nc)
        );

        if (nc == NULL) {
            return;
        }
        b->callers = nc;
        b->caller_cap = ncap;
    }
    (void)snprintf(
        b->callers[b->caller_count].label,
        sizeof(b->callers[b->caller_count].label),
        "%s",
        caller_lbl
    );
    b->callers[b->caller_count].count = 1U;
    ++b->caller_count;
}

static __attribute__((noinline)) int perf_render_report(
    const struct perf_sample_vec *vec,
    const char *elf_path,
    uint64_t dropped,
    bool callgraph,
    size_t top_n,
    FILE *out_stream
)
{
    struct dbg_elf elf;
    bool has_elf = false;
    struct perf_bucket *buckets = NULL;
    size_t bcount = 0U;
    size_t bcap = 0U;

    memset(&elf, 0, sizeof(elf));
    if (elf_path != NULL && elf_path[0] != '\0') {
        has_elf = dbg_elf_load(elf_path, &elf);
    }

    for (size_t i = 0U; i < vec->count; ++i) {
        const struct perf_sample_rec *s = &vec->items[i];
        char sym_lbl[96];
        char ra_lbl[96];

        perf_format_symbol(has_elf ? &elf : NULL, s->mode, s->pid, s->ep, s->pc, sym_lbl, sizeof(sym_lbl));
        if (callgraph) {
            perf_format_symbol(has_elf ? &elf : NULL, s->mode, s->pid, s->ep, s->ra, ra_lbl, sizeof(ra_lbl));
        }

        size_t found = bcount;

        for (size_t j = 0U; j < bcount; ++j) {
            if (
                buckets[j].mode == s->mode
                && buckets[j].pid == s->pid
                && strcmp(buckets[j].label, sym_lbl) == 0
            ) {
                found = j;
                break;
            }
        }
        if (found == bcount) {
            if (bcount >= bcap) {
                size_t ncap = bcap == 0U ? 32U : bcap * 2U;
                struct perf_bucket *nb = (struct perf_bucket *)realloc(
                    buckets, ncap * sizeof(*nb)
                );

                if (nb == NULL) {
                    break;
                }
                buckets = nb;
                bcap = ncap;
            }
            memset(&buckets[bcount], 0, sizeof(buckets[bcount]));
            (void)snprintf(buckets[bcount].label, sizeof(buckets[bcount].label), "%s", sym_lbl);
            buckets[bcount].mode = s->mode;
            buckets[bcount].pid = s->pid;
            found = bcount++;
        }
        ++buckets[found].count;
        if (callgraph) {
            perf_bucket_add_caller(&buckets[found], ra_lbl);
        }
    }

    if (bcount > 1U) {
        qsort(buckets, bcount, sizeof(*buckets), perf_bucket_cmp);
    }

    fprintf(
        out_stream,
        "# Samples: %zu  Dropped: %" PRIu64 "%s%s\n",
        vec->count,
        dropped,
        has_elf ? "  ELF: " : "",
        has_elf ? elf_path : ""
    );
    fprintf(out_stream, "%-9s %-8s %-4s %-6s %s\n", "Overhead", "Samples", "Mode", "PID", "Symbol");
    size_t limit = (top_n > 0U && top_n < bcount) ? top_n : bcount;

    for (size_t i = 0U; i < limit; ++i) {
        uint64_t pct_x100 = vec->count > 0U
            ? (buckets[i].count * UINT64_C(10000)) / (uint64_t)vec->count
            : 0U;

        fprintf(
            out_stream,
            "%3" PRIu64 ".%02" PRIu64 "%%   %-8" PRIu64 " %-4c %-6" PRIu64 " %s\n",
            pct_x100 / 100U,
            pct_x100 % 100U,
            buckets[i].count,
            buckets[i].mode,
            buckets[i].pid,
            buckets[i].label
        );
        if (callgraph && buckets[i].caller_count > 0U) {
            if (buckets[i].caller_count > 1U) {
                qsort(
                    buckets[i].callers,
                    buckets[i].caller_count,
                    sizeof(*buckets[i].callers),
                    perf_caller_cmp
                );
            }
            size_t clim = buckets[i].caller_count < 3U ? buckets[i].caller_count : 3U;

            for (size_t c = 0U; c < clim; ++c) {
                uint64_t cpct = buckets[i].count > 0U
                    ? (buckets[i].callers[c].count * UINT64_C(10000)) / buckets[i].count
                    : 0U;

                fprintf(
                    out_stream,
                    "           |-- %3" PRIu64 ".%02" PRIu64 "%%  (%" PRIu64 ") <- %s\n",
                    cpct / 100U,
                    cpct % 100U,
                    buckets[i].callers[c].count,
                    buckets[i].callers[c].label
                );
            }
        }
    }

    for (size_t i = 0U; i < bcount; ++i) {
        free(buckets[i].callers);
    }
    free(buckets);
    if (has_elf) {
        dbg_elf_free(&elf);
    }
    return 0;
}

static int perf_cmd_list(FILE *out_stream)
{
    fprintf(out_stream, "List of pre-defined events (kernel/VM/IPC telemetry):\n");
    fprintf(out_stream, "  cpu-ticks/user            [Kernel per-hart U-mode timer ticks]\n");
    fprintf(out_stream, "  cpu-ticks/kernel          [Kernel per-hart S-mode active ticks]\n");
    fprintf(out_stream, "  cpu-ticks/idle            [Kernel per-hart S-mode idle ticks]\n");
    fprintf(out_stream, "  context-switches          [Hardware thread context switches]\n");
    fprintf(out_stream, "  irq/timer                 [Supervisor/user timer interrupts]\n");
    fprintf(out_stream, "  irq/external              [PLIC external device interrupts]\n");
    fprintf(out_stream, "  irq/software              [SMP inter-processor interrupts]\n");
    fprintf(out_stream, "  tlb-shootdowns            [SMP remote SFENCE.VMA shootdowns]\n");
    fprintf(out_stream, "  syscalls                  [Kernel ABI ecall histogram (1..26)]\n");
    fprintf(out_stream, "  page-faults               [User dynamic page faults]\n");
    fprintf(out_stream, "  vm/demand-zero            [Demand-zero anonymous page allocations]\n");
    fprintf(out_stream, "  vm/cow-splits             [Copy-on-write frame splits]\n");
    fprintf(out_stream, "  vm/cow-promotions         [Copy-on-write sole-owner promotions]\n");
    fprintf(out_stream, "  vm/file-faults            [File-backed page materializations]\n");
    fprintf(out_stream, "  vm/shared-faults          [Shared-object page attachments]\n");
    fprintf(out_stream, "  sample/pc-ra              [Statistical timer-interrupt PC/RA sampler]\n");
    return 0;
}

static __attribute__((noinline)) int perf_cmd_stat(
    const struct dbg_perf_ops *ops,
    int argc,
    char **argv,
    FILE *out_stream,
    FILE *err_stream
)
{
    int cmd_idx = argc;
    int i = 2;

    while (i < argc) {
        if (strcmp(argv[i], "--") == 0) {
            cmd_idx = i + 1;
            break;
        }
        if (argv[i][0] != '-') {
            cmd_idx = i;
            break;
        }
        fprintf(err_stream, "perf stat: unknown option '%s'\n", argv[i]);
        return 2;
    }

    struct perf_stat_snap *before = (struct perf_stat_snap *)calloc(1U, sizeof(*before));
    struct perf_stat_snap *after = (struct perf_stat_snap *)calloc(1U, sizeof(*after));
    uint64_t t0 = 0U;
    uint64_t t1 = 0U;
    int child_exit = 0;
    bool ran_cmd = (cmd_idx < argc);

    if (before == NULL || after == NULL) {
        free(before);
        free(after);
        fprintf(err_stream, "perf stat: out of memory\n");
        return 1;
    }
    if (!perf_take_snapshot(ops, before)) {
        free(before);
        free(after);
        fprintf(err_stream, "perf stat: unable to read /proc telemetry\n");
        return 1;
    }
    if (ran_cmd) {
        if (ops->now_ns != NULL) {
            t0 = ops->now_ns(ops->ctx);
        }
        if (ops->run_cmd == NULL || ops->run_cmd(ops->ctx, &argv[cmd_idx], NULL, NULL, &child_exit) != 0) {
            free(before);
            free(after);
            fprintf(err_stream, "perf stat: failed to execute '%s'\n", argv[cmd_idx]);
            return 1;
        }
        if (ops->now_ns != NULL) {
            t1 = ops->now_ns(ops->ctx);
        }
        if (!perf_take_snapshot(ops, after)) {
            free(before);
            free(after);
            fprintf(err_stream, "perf stat: unable to read post-run /proc telemetry\n");
            return 1;
        }
    } else {
        *after = *before;
        memset(before, 0, sizeof(*before));
    }

    fprintf(
        out_stream,
        "Performance counter stats for '%s':\n",
        ran_cmd ? argv[cmd_idx] : "system"
    );
    fprintf(out_stream, "  %12" PRIu64 "  cpu-ticks/user\n", perf_delta(after->user_ticks, before->user_ticks));
    fprintf(out_stream, "  %12" PRIu64 "  cpu-ticks/kernel\n", perf_delta(after->sys_ticks, before->sys_ticks));
    fprintf(out_stream, "  %12" PRIu64 "  cpu-ticks/idle\n", perf_delta(after->idle_ticks, before->idle_ticks));
    fprintf(out_stream, "  %12" PRIu64 "  context-switches\n", perf_delta(after->ctxt, before->ctxt));
    fprintf(
        out_stream,
        "  %12" PRIu64 "  interrupts (timer=%" PRIu64 " ext=%" PRIu64 " soft=%" PRIu64 ")\n",
        perf_delta(after->irq_total, before->irq_total),
        perf_delta(after->irq_timer, before->irq_timer),
        perf_delta(after->irq_ext, before->irq_ext),
        perf_delta(after->irq_soft, before->irq_soft)
    );
    fprintf(out_stream, "  %12" PRIu64 "  syscalls\n", perf_delta(after->syscalls, before->syscalls));
    fprintf(out_stream, "  %12" PRIu64 "  page-faults\n", perf_delta(after->page_faults, before->page_faults));
    fprintf(out_stream, "  %12" PRIu64 "  tlb-shootdowns\n", perf_delta(after->tlb_shootdowns, before->tlb_shootdowns));
    fprintf(out_stream, "  %12" PRIu64 "  vm/demand-zero\n", perf_delta(after->vm_zero, before->vm_zero));
    fprintf(out_stream, "  %12" PRIu64 "  vm/cow-splits\n", perf_delta(after->vm_cow_split, before->vm_cow_split));
    fprintf(out_stream, "  %12" PRIu64 "  vm/mmap\n", perf_delta(after->vm_mmap, before->vm_mmap));
    if (after->hart_count > 0U) {
        fprintf(out_stream, "Per-hart ticks (u/s/i):");
        for (size_t h = 0U; h < after->hart_count; ++h) {
            uint64_t bu = 0U;
            uint64_t bs = 0U;
            uint64_t bi = 0U;

            for (size_t bh = 0U; bh < before->hart_count; ++bh) {
                if (before->hart_id[bh] == after->hart_id[h]) {
                    bu = before->hart_user[bh];
                    bs = before->hart_sys[bh];
                    bi = before->hart_idle[bh];
                    break;
                }
            }
            fprintf(
                out_stream,
                " cpu%" PRIu32 "=%" PRIu64 "/%" PRIu64 "/%" PRIu64,
                after->hart_id[h],
                perf_delta(after->hart_user[h], bu),
                perf_delta(after->hart_sys[h], bs),
                perf_delta(after->hart_idle[h], bi)
            );
        }
        fprintf(out_stream, "\n");
    }

    struct {
        const char *name;
        uint64_t count;
    } *top_sys = calloc(PERF_MAX_SYSCALLS, sizeof(*top_sys));
    size_t nsys = 0U;

    if (top_sys != NULL) {
        for (size_t s = 0U; s < PERF_MAX_SYSCALLS; ++s) {
            uint64_t d = perf_delta(after->syscall_cnt[s], before->syscall_cnt[s]);

            if (d > 0U && after->syscall_name[s][0] != '\0') {
                top_sys[nsys].name = after->syscall_name[s];
                top_sys[nsys].count = d;
                ++nsys;
            }
        }
        for (size_t a = 0U; a < nsys; ++a) {
            for (size_t b = a + 1U; b < nsys; ++b) {
                if (top_sys[b].count > top_sys[a].count) {
                    const char *tn = top_sys[a].name;
                    uint64_t tc = top_sys[a].count;

                    top_sys[a].name = top_sys[b].name;
                    top_sys[a].count = top_sys[b].count;
                    top_sys[b].name = tn;
                    top_sys[b].count = tc;
                }
            }
        }
        if (nsys > 0U) {
            fprintf(out_stream, "Top syscalls:");
            size_t lim = nsys < 6U ? nsys : 6U;

            for (size_t k = 0U; k < lim; ++k) {
                fprintf(out_stream, " %s=%" PRIu64, top_sys[k].name, top_sys[k].count);
            }
            fprintf(out_stream, "\n");
        }
        free(top_sys);
    }
    if (ran_cmd) {
        uint64_t elapsed_ms = t1 >= t0 ? (t1 - t0) / UINT64_C(1000000) : 0U;

        fprintf(out_stream, "  %" PRIu64 " ms elapsed (exit=%d)\n", elapsed_ms, child_exit);
    }
    free(before);
    free(after);
    return ran_cmd ? child_exit : 0;
}

static __attribute__((noinline)) int perf_cmd_record_or_top(
    const struct dbg_perf_ops *ops,
    bool is_top,
    int argc,
    char **argv,
    FILE *out_stream,
    FILE *err_stream
)
{
    uint64_t period = 1U;
    uint64_t target_pid = 0U;
    uint64_t duration_ms = is_top ? 200U : 0U;
    size_t top_n = 20U;
    bool callgraph = false;
    const char *mode = "all";
    const char *out_path = "perf.data";
    const char *elf_path = NULL;
    int cmd_idx = argc;
    int i = 2;

    while (i < argc) {
        if (strcmp(argv[i], "--") == 0) {
            if (is_top) {
                fprintf(err_stream, "perf top: unexpected positional command\n");
                return 2;
            }
            cmd_idx = i + 1;
            break;
        }
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            if (!perf_parse_u64_base(argv[i + 1], 10, &period) || period < 1U || period > 1000U) {
                fprintf(err_stream, "perf: invalid period '%s'\n", argv[i + 1]);
                return 2;
            }
            i += 2;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            if (!perf_parse_u64_base(argv[i + 1], 10, &target_pid)) {
                fprintf(err_stream, "perf: invalid pid '%s'\n", argv[i + 1]);
                return 2;
            }
            i += 2;
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            if (!perf_arg_is_safe(argv[i + 1])) {
                fprintf(err_stream, "perf: invalid mode '%s'\n", argv[i + 1]);
                return 2;
            }
            mode = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            if (!perf_parse_u64_base(argv[i + 1], 10, &duration_ms) || duration_ms == 0U || duration_ms > 60000U) {
                fprintf(err_stream, "perf: invalid duration '%s'\n", argv[i + 1]);
                return 2;
            }
            i += 2;
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc && !is_top) {
            out_path = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
            elf_path = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc && is_top) {
            uint64_t n = 0U;

            if (!perf_parse_u64_base(argv[i + 1], 10, &n) || n == 0U || n > 1000U) {
                fprintf(err_stream, "perf top: invalid count '%s'\n", argv[i + 1]);
                return 2;
            }
            top_n = (size_t)n;
            i += 2;
        } else if (strcmp(argv[i], "-g") == 0 && is_top) {
            callgraph = true;
            ++i;
        } else if (argv[i][0] != '-') {
            if (is_top) {
                fprintf(err_stream, "perf top: unexpected argument '%s'\n", argv[i]);
                return 2;
            }
            cmd_idx = i;
            break;
        } else {
            fprintf(err_stream, "perf: unknown option '%s'\n", argv[i]);
            return 2;
        }
    }

    bool has_cmd = (!is_top && cmd_idx < argc);

    if (!is_top && !has_cmd && duration_ms == 0U) {
        duration_ms = 200U;
    }
    if (elf_path == NULL && has_cmd && argv[cmd_idx][0] == '/') {
        elf_path = argv[cmd_idx];
    }

    char ctl_buf[128];
    int ctl_len = snprintf(
        ctl_buf,
        sizeof(ctl_buf),
        "start period=%" PRIu64 " pid=%" PRIu64 " mode=%s\n",
        period,
        target_pid,
        mode
    );

    if (ctl_len <= 0 || ctl_len >= (int)sizeof(ctl_buf)) {
        fprintf(err_stream, "perf: control command too long\n");
        return 2;
    }

    if (ops->write_proc(ops->ctx, "/proc/perf/ctl", "stop\n", 5U) != 0) {
        fprintf(err_stream, "perf: cannot control /proc/perf/ctl: %s\n", strerror(errno));
        return 1;
    }
    if (ops->write_proc(ops->ctx, "/proc/perf/ctl", "reset\n", 6U) != 0) {
        fprintf(err_stream, "perf: cannot reset /proc/perf/ctl: %s\n", strerror(errno));
        return 1;
    }
    if (ops->write_proc(ops->ctx, "/proc/perf/ctl", ctl_buf, (size_t)ctl_len) != 0) {
        fprintf(err_stream, "perf: cannot start sampling: %s\n", strerror(errno));
        return 1;
    }

    struct perf_sample_vec vec = {0};
    struct perf_poll_ctx pctx = { .ops = ops, .vec = &vec };
    int child_exit = 0;
    int run_rc = 0;

    if (has_cmd) {
        if (ops->run_cmd == NULL) {
            run_rc = -1;
        } else {
            run_rc = ops->run_cmd(ops->ctx, &argv[cmd_idx], perf_poll_cb, &pctx, &child_exit);
        }
    } else {
        uint64_t rem = duration_ms;

        while (rem > 0U) {
            unsigned step = rem > 25U ? 25U : (unsigned)rem;

            if (ops->sleep_ms != NULL) {
                (void)ops->sleep_ms(ops->ctx, step);
            }
            perf_drain_into_vec(ops, &vec);
            rem -= step;
        }
    }

    (void)ops->write_proc(ops->ctx, "/proc/perf/ctl", "stop\n", 5U);
    perf_drain_into_vec(ops, &vec);

    uint64_t dropped = 0U;
    char *pstat = ops->read_proc(ops->ctx, "/proc/perf/stat");

    perf_parse_proc_perf_stat(pstat, NULL, &dropped);
    free(pstat);

    if (run_rc != 0) {
        free(vec.items);
        fprintf(err_stream, "perf record: failed to execute '%s'\n", argv[cmd_idx]);
        return 1;
    }

    if (is_top) {
        int rc = perf_render_report(&vec, elf_path, dropped, callgraph, top_n, out_stream);

        free(vec.items);
        return rc;
    }

    FILE *fp = fopen(out_path, "wb");

    if (fp == NULL) {
        fprintf(err_stream, "perf record: cannot open '%s': %s\n", out_path, strerror(errno));
        free(vec.items);
        return 1;
    }
    fprintf(fp, "# MICROS_PERF_DATA 1\n");
    if (elf_path != NULL && elf_path[0] != '\0') {
        fprintf(fp, "# elf %s\n", elf_path);
    }
    fprintf(fp, "# dropped %" PRIu64 "\n", dropped);
    for (size_t s = 0U; s < vec.count; ++s) {
        const struct perf_sample_rec *r = &vec.items[s];

        fprintf(
            fp,
            "%" PRIu64 " %" PRIu64 " %" PRIu64 " 0x%08" PRIx32 " %" PRIu32 " %" PRIu32 " %c 0x%016" PRIx64 " 0x%016" PRIx64 "\n",
            r->seq,
            r->ts_ns,
            r->pid,
            r->ep,
            r->hart,
            r->tid,
            r->mode,
            r->pc,
            r->ra
        );
    }
    {
        int werr = ferror(fp);
        int cerr = fclose(fp);

        if (werr != 0 || cerr != 0) {
            fprintf(err_stream, "perf record: write failed for '%s'\n", out_path);
            free(vec.items);
            return 1;
        }
    }
    fprintf(
        out_stream,
        "[ perf record: Captured %zu samples (dropped %" PRIu64 ") into %s ]\n",
        vec.count,
        dropped,
        out_path
    );
    free(vec.items);
    return has_cmd ? child_exit : 0;
}

static __attribute__((noinline)) int perf_cmd_report(int argc, char **argv, FILE *out_stream, FILE *err_stream)
{
    const char *in_path = "perf.data";
    const char *elf_path = NULL;
    bool callgraph = false;
    size_t top_n = 20U;
    int i = 2;

    while (i < argc) {
        if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            in_path = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
            elf_path = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "-g") == 0) {
            callgraph = true;
            ++i;
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            uint64_t n = 0U;

            if (!perf_parse_u64_base(argv[i + 1], 10, &n) || n == 0U || n > 1000U) {
                fprintf(err_stream, "perf report: invalid count '%s'\n", argv[i + 1]);
                return 2;
            }
            top_n = (size_t)n;
            i += 2;
        } else {
            fprintf(err_stream, "perf report: unknown option '%s'\n", argv[i]);
            return 2;
        }
    }

    size_t raw_len = 0U;
    uint8_t *raw = dbg_read_file(in_path, &raw_len);

    if (raw == NULL) {
        fprintf(err_stream, "perf report: cannot read '%s'\n", in_path);
        return 1;
    }
    char *text = (char *)realloc(raw, raw_len + 1U);

    if (text == NULL) {
        free(raw);
        return 1;
    }
    text[raw_len] = '\0';

    struct perf_sample_vec vec = {0};
    char header_elf[PERF_PATH_MAX] = {0};
    uint64_t dropped = 0U;
    bool saw_magic = false;
    const char *line = text;

    while (*line != '\0') {
        const char *nl = strchr(line, '\n');

        if (
            strncmp(line, "# MICROS_PERF_DATA 1", 20) == 0
            && (line[20] == '\n' || line[20] == '\r' || line[20] == '\0')
        ) {
            saw_magic = true;
        } else if (strncmp(line, "# elf ", 6) == 0) {
            size_t len = nl != NULL ? (size_t)(nl - (line + 6)) : strlen(line + 6);

            while (len > 0U && (line[6 + len - 1U] == '\r' || line[6 + len - 1U] == ' ')) {
                --len;
            }
            if (len < sizeof(header_elf)) {
                memcpy(header_elf, line + 6, len);
                header_elf[len] = '\0';
            }
        } else if (strncmp(line, "# dropped ", 10) == 0) {
            const char *p = line + 10;
            char t[32];

            if (perf_next_tok(&p, t, sizeof(t))) {
                (void)perf_parse_u64_base(t, 10, &dropped);
            }
        } else if (line[0] != '#' && line[0] != '\n' && line[0] != '\r') {
            struct perf_sample_rec rec;

            if (perf_parse_sample_line(line, &rec)) {
                (void)perf_vec_push(&vec, &rec);
            }
        }
        if (nl == NULL) {
            break;
        }
        line = nl + 1;
    }
    free(text);

    if (!saw_magic) {
        fprintf(err_stream, "perf report: '%s' is not a valid micros perf.data file\n", in_path);
        free(vec.items);
        return 1;
    }

    const char *use_elf = (elf_path != NULL && elf_path[0] != '\0') ? elf_path : header_elf;
    int rc = perf_render_report(&vec, use_elf, dropped, callgraph, top_n, out_stream);

    free(vec.items);
    return rc;
}

int dbg_perf_run(
    const struct dbg_perf_ops *ops,
    int argc,
    char **argv,
    FILE *out_stream,
    FILE *err_stream
)
{
    if (out_stream == NULL) out_stream = stdout;
    if (err_stream == NULL) err_stream = stderr;
    if (argc < 2 || strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        fprintf(
            err_stream,
            "usage: perf <list|stat|record|report|top> [options] [-- cmd args...]\n"
        );
        return argc < 2 ? 2 : 0;
    }
    if (strcmp(argv[1], "list") == 0) {
        return perf_cmd_list(out_stream);
    }
    if (strcmp(argv[1], "report") == 0) {
        return perf_cmd_report(argc, argv, out_stream, err_stream);
    }
    if (ops == NULL || ops->read_proc == NULL || ops->write_proc == NULL) {
        fprintf(err_stream, "perf: procfs backend unavailable\n");
        return 1;
    }
    if (strcmp(argv[1], "stat") == 0) {
        return perf_cmd_stat(ops, argc, argv, out_stream, err_stream);
    }
    if (strcmp(argv[1], "record") == 0) {
        return perf_cmd_record_or_top(ops, false, argc, argv, out_stream, err_stream);
    }
    if (strcmp(argv[1], "top") == 0) {
        return perf_cmd_record_or_top(ops, true, argc, argv, out_stream, err_stream);
    }
    fprintf(err_stream, "perf: unknown subcommand '%s'\n", argv[1]);
    return 2;
}

int dbg_cmd_perf(int argc, char **argv)
{
    return dbg_perf_run(dbg_live_perf_ops(), argc, argv, stdout, stderr);
}
