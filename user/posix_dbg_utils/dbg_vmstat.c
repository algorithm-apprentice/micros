#include "user/posix_dbg_utils/dbg_core.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    VMSTAT_MAX_HARTS = 8,
};

struct vmstat_sample {
    uint64_t r;
    uint64_t b;
    uint64_t total_pages;
    uint64_t free_pages;
    uint64_t wired_pages;
    uint64_t dynamic_pages;
    uint64_t table_pages;
    uint64_t active_regions;
    uint64_t shared_objects;
    uint64_t shared_pages;
    uint64_t pgfault;
    uint64_t pgalloc_zero;
    uint64_t pgcow_split;
    uint64_t pgcow_promote;
    uint64_t pgfault_file;
    uint64_t pgfault_shared;
    uint64_t pgfault_kill;
    uint64_t vm_mmap;
    uint64_t vm_munmap;
    uint64_t vm_mprotect;
    uint64_t irq_total;
    uint64_t irq_timer;
    uint64_t irq_ext;
    uint64_t irq_soft;
    uint64_t ctxt;
    uint64_t syscalls;
    uint64_t k_faults;
    uint64_t tlb_shootdowns;
    uint64_t cpu_user;
    uint64_t cpu_sys;
    uint64_t cpu_idle;
    size_t hart_count;
    uint32_t hart_id[VMSTAT_MAX_HARTS];
    uint64_t hart_user[VMSTAT_MAX_HARTS];
    uint64_t hart_sys[VMSTAT_MAX_HARTS];
    uint64_t hart_idle[VMSTAT_MAX_HARTS];
    uint64_t hart_ext[VMSTAT_MAX_HARTS];
    uint64_t hart_soft[VMSTAT_MAX_HARTS];
};

static bool vmstat_parse_u64(const char *s, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v;

    if (s == NULL || s[0] < '0' || s[0] > '9') {
        return false;
    }
    errno = 0;
    v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

static bool vmstat_next_tok(const char **p, char *buf, size_t cap)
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

static uint64_t vmstat_diff(uint64_t a, uint64_t b)
{
    return a >= b ? (a - b) : 0U;
}

static bool vmstat_collect(const struct dbg_perf_ops *ops, struct vmstat_sample *out)
{
    char *s_stat = ops->read_proc(ops->ctx, "/proc/stat");
    char *s_vm = ops->read_proc(ops->ctx, "/proc/vmstat");

    memset(out, 0, sizeof(*out));
    if (s_stat == NULL && s_vm == NULL) {
        return false;
    }
    if (s_stat != NULL) {
        const char *line = s_stat;

        while (*line != '\0') {
            const char *nl = strchr(line, '\n');
            const char *p = line;
            char k[32];
            char v[32];

            if (vmstat_next_tok(&p, k, sizeof(k))) {
                if (strcmp(k, "cpu") == 0) {
                    uint64_t vals[7] = {0};

                    for (size_t i = 0U; i < 7U && vmstat_next_tok(&p, v, sizeof(v)); ++i) {
                        (void)vmstat_parse_u64(v, &vals[i]);
                    }
                    out->cpu_user = vals[0];
                    out->cpu_sys = vals[2];
                    out->cpu_idle = vals[3];
                } else if (strncmp(k, "cpu", 3) == 0 && k[3] >= '0' && k[3] <= '9') {
                    uint64_t hid = 0U;

                    if (vmstat_parse_u64(k + 3, &hid) && out->hart_count < VMSTAT_MAX_HARTS) {
                        uint64_t vals[7] = {0};

                        for (size_t i = 0U; i < 7U && vmstat_next_tok(&p, v, sizeof(v)); ++i) {
                            (void)vmstat_parse_u64(v, &vals[i]);
                        }
                        size_t idx = out->hart_count++;

                        out->hart_id[idx] = (uint32_t)hid;
                        out->hart_user[idx] = vals[0];
                        out->hart_sys[idx] = vals[2];
                        out->hart_idle[idx] = vals[3];
                        out->hart_ext[idx] = vals[5];
                        out->hart_soft[idx] = vals[6];
                    }
                } else if (strcmp(k, "intr") == 0) {
                    uint64_t vals[4] = {0};

                    for (size_t i = 0U; i < 4U && vmstat_next_tok(&p, v, sizeof(v)); ++i) {
                        (void)vmstat_parse_u64(v, &vals[i]);
                    }
                    out->irq_total = vals[0];
                    out->irq_timer = vals[1];
                    out->irq_ext = vals[2];
                    out->irq_soft = vals[3];
                } else if (strcmp(k, "ctxt") == 0 && vmstat_next_tok(&p, v, sizeof(v))) {
                    (void)vmstat_parse_u64(v, &out->ctxt);
                } else if (strcmp(k, "syscalls") == 0 && vmstat_next_tok(&p, v, sizeof(v))) {
                    (void)vmstat_parse_u64(v, &out->syscalls);
                } else if (strcmp(k, "page_faults") == 0 && vmstat_next_tok(&p, v, sizeof(v))) {
                    (void)vmstat_parse_u64(v, &out->k_faults);
                } else if (strcmp(k, "tlb_shootdowns") == 0 && vmstat_next_tok(&p, v, sizeof(v))) {
                    (void)vmstat_parse_u64(v, &out->tlb_shootdowns);
                } else if (strcmp(k, "procs_running") == 0 && vmstat_next_tok(&p, v, sizeof(v))) {
                    (void)vmstat_parse_u64(v, &out->r);
                } else if (strcmp(k, "procs_blocked") == 0 && vmstat_next_tok(&p, v, sizeof(v))) {
                    (void)vmstat_parse_u64(v, &out->b);
                }
            }
            if (nl == NULL) break;
            line = nl + 1;
        }
        free(s_stat);
    }
    if (s_vm != NULL) {
        const char *line = s_vm;

        while (*line != '\0') {
            const char *nl = strchr(line, '\n');
            const char *p = line;
            char k[32];
            char v[32];
            uint64_t val = 0U;

            if (vmstat_next_tok(&p, k, sizeof(k)) && vmstat_next_tok(&p, v, sizeof(v))
                && vmstat_parse_u64(v, &val)) {
                if (strcmp(k, "nr_total_pages") == 0) out->total_pages = val;
                else if (strcmp(k, "nr_free_pages") == 0) out->free_pages = val;
                else if (strcmp(k, "nr_wired_pages") == 0) out->wired_pages = val;
                else if (strcmp(k, "nr_dynamic_pages") == 0) out->dynamic_pages = val;
                else if (strcmp(k, "nr_page_table_pages") == 0) out->table_pages = val;
                else if (strcmp(k, "nr_active_regions") == 0) out->active_regions = val;
                else if (strcmp(k, "nr_shared_objects") == 0) out->shared_objects = val;
                else if (strcmp(k, "nr_shared_pages") == 0) out->shared_pages = val;
                else if (strcmp(k, "pgfault") == 0) out->pgfault = val;
                else if (strcmp(k, "pgalloc_zero") == 0) out->pgalloc_zero = val;
                else if (strcmp(k, "pgcow_split") == 0) out->pgcow_split = val;
                else if (strcmp(k, "pgcow_promote") == 0) out->pgcow_promote = val;
                else if (strcmp(k, "pgfault_file") == 0) out->pgfault_file = val;
                else if (strcmp(k, "pgfault_shared") == 0) out->pgfault_shared = val;
                else if (strcmp(k, "pgfault_kill") == 0) out->pgfault_kill = val;
                else if (strcmp(k, "vm_mmap") == 0) out->vm_mmap = val;
                else if (strcmp(k, "vm_munmap") == 0) out->vm_munmap = val;
                else if (strcmp(k, "vm_mprotect") == 0) out->vm_mprotect = val;
            }
            if (nl == NULL) break;
            line = nl + 1;
        }
        free(s_vm);
    }
    return true;
}

static void vmstat_print_row(
    const struct vmstat_sample *cur,
    const struct vmstat_sample *prev,
    uint64_t div,
    FILE *out
)
{
    uint64_t d_flt = prev != NULL ? vmstat_diff(cur->pgfault, prev->pgfault) / div : cur->pgfault;
    uint64_t d_zero = prev != NULL ? vmstat_diff(cur->pgalloc_zero, prev->pgalloc_zero) / div : cur->pgalloc_zero;
    uint64_t d_cow = prev != NULL ? vmstat_diff(cur->pgcow_split, prev->pgcow_split) / div : cur->pgcow_split;
    uint64_t d_in = prev != NULL ? vmstat_diff(cur->irq_total, prev->irq_total) / div : cur->irq_total;
    uint64_t d_cs = prev != NULL ? vmstat_diff(cur->ctxt, prev->ctxt) / div : cur->ctxt;
    uint64_t d_sys = prev != NULL ? vmstat_diff(cur->syscalls, prev->syscalls) / div : cur->syscalls;
    uint64_t du = prev != NULL ? vmstat_diff(cur->cpu_user, prev->cpu_user) : cur->cpu_user;
    uint64_t ds = prev != NULL ? vmstat_diff(cur->cpu_sys, prev->cpu_sys) : cur->cpu_sys;
    uint64_t di = prev != NULL ? vmstat_diff(cur->cpu_idle, prev->cpu_idle) : cur->cpu_idle;
    uint64_t dtot = du + ds + di;
    uint64_t us_pct = dtot > 0U ? (du * 100U) / dtot : 0U;
    uint64_t sy_pct = dtot > 0U ? (ds * 100U) / dtot : 0U;
    uint64_t id_pct = dtot > 0U ? (di * 100U) / dtot : 0U;

    fprintf(
        out,
        "%2" PRIu64 " %2" PRIu64 " %7" PRIu64 " %7" PRIu64 " %6" PRIu64
        " %6" PRIu64 " %6" PRIu64 " %5" PRIu64
        " %7" PRIu64 " %7" PRIu64 " %7" PRIu64
        " %3" PRIu64 " %3" PRIu64 " %3" PRIu64 "\n",
        cur->r,
        cur->b,
        cur->free_pages * 4U,
        cur->wired_pages * 4U,
        cur->dynamic_pages * 4U,
        d_flt,
        d_zero,
        d_cow,
        d_in,
        d_cs,
        d_sys,
        us_pct,
        sy_pct,
        id_pct
    );
}

int dbg_vmstat_run(
    const struct dbg_perf_ops *ops,
    int argc,
    char **argv,
    FILE *out_stream,
    FILE *err_stream
)
{
    bool summary = false;
    bool per_cpu = false;
    uint64_t delay_s = 0U;
    uint64_t count = 1U;
    int pos_args = 0;

    if (out_stream == NULL) out_stream = stdout;
    if (err_stream == NULL) err_stream = stderr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-s") == 0) {
            summary = true;
        } else if (strcmp(argv[i], "-c") == 0) {
            per_cpu = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            fprintf(err_stream, "usage: vmstat [-s | -c] [delay [count]]\n");
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(err_stream, "vmstat: unknown option '%s'\n", argv[i]);
            return 2;
        } else {
            uint64_t v = 0U;

            if (!vmstat_parse_u64(argv[i], &v) || v == 0U || v > 3600U) {
                fprintf(err_stream, "vmstat: invalid numeric argument '%s'\n", argv[i]);
                return 2;
            }
            if (pos_args == 0) {
                delay_s = v;
            } else if (pos_args == 1) {
                count = v;
            } else {
                fprintf(err_stream, "vmstat: too many arguments\n");
                return 2;
            }
            ++pos_args;
        }
    }
    if (ops == NULL || ops->read_proc == NULL) {
        fprintf(err_stream, "vmstat: procfs backend unavailable\n");
        return 1;
    }

    struct vmstat_sample *cur = (struct vmstat_sample *)calloc(1U, sizeof(*cur));
    struct vmstat_sample *prev = NULL;

    if (cur == NULL) {
        fprintf(err_stream, "vmstat: out of memory\n");
        return 1;
    }
    if (!vmstat_collect(ops, cur)) {
        free(cur);
        fprintf(err_stream, "vmstat: unable to read /proc/stat or /proc/vmstat\n");
        return 1;
    }

    if (summary) {
        fprintf(out_stream, "%12" PRIu64 " K total memory\n", cur->total_pages * 4U);
        fprintf(out_stream, "%12" PRIu64 " K free memory\n", cur->free_pages * 4U);
        fprintf(out_stream, "%12" PRIu64 " K wired memory\n", cur->wired_pages * 4U);
        fprintf(out_stream, "%12" PRIu64 " K dynamic memory\n", cur->dynamic_pages * 4U);
        fprintf(out_stream, "%12" PRIu64 " K page tables\n", cur->table_pages * 4U);
        fprintf(out_stream, "%12" PRIu64 " active VM regions\n", cur->active_regions);
        fprintf(out_stream, "%12" PRIu64 " shared VM objects\n", cur->shared_objects);
        fprintf(out_stream, "%12" PRIu64 " shared VM pages\n", cur->shared_pages);
        fprintf(out_stream, "%12" PRIu64 " VM page faults\n", cur->pgfault);
        fprintf(out_stream, "%12" PRIu64 " demand-zero pages\n", cur->pgalloc_zero);
        fprintf(out_stream, "%12" PRIu64 " COW frame splits\n", cur->pgcow_split);
        fprintf(out_stream, "%12" PRIu64 " COW promotions\n", cur->pgcow_promote);
        fprintf(out_stream, "%12" PRIu64 " file-backed faults\n", cur->pgfault_file);
        fprintf(out_stream, "%12" PRIu64 " shared faults\n", cur->pgfault_shared);
        fprintf(out_stream, "%12" PRIu64 " fault kills\n", cur->pgfault_kill);
        fprintf(out_stream, "%12" PRIu64 " mmap calls\n", cur->vm_mmap);
        fprintf(out_stream, "%12" PRIu64 " munmap calls\n", cur->vm_munmap);
        fprintf(out_stream, "%12" PRIu64 " mprotect calls\n", cur->vm_mprotect);
        fprintf(out_stream, "%12" PRIu64 " user cpu ticks\n", cur->cpu_user);
        fprintf(out_stream, "%12" PRIu64 " kernel cpu ticks\n", cur->cpu_sys);
        fprintf(out_stream, "%12" PRIu64 " idle cpu ticks\n", cur->cpu_idle);
        fprintf(out_stream, "%12" PRIu64 " interrupts\n", cur->irq_total);
        fprintf(out_stream, "%12" PRIu64 " context switches\n", cur->ctxt);
        fprintf(out_stream, "%12" PRIu64 " syscalls\n", cur->syscalls);
        fprintf(out_stream, "%12" PRIu64 " TLB shootdowns\n", cur->tlb_shootdowns);
        free(cur);
        return 0;
    }

    if (per_cpu) {
        fprintf(out_stream, "%-6s %10s %10s %10s %10s %10s\n", "CPU", "user", "sys", "idle", "ext_irq", "soft_irq");
        for (size_t i = 0U; i < cur->hart_count; ++i) {
            fprintf(
                out_stream,
                "cpu%-3" PRIu32 " %10" PRIu64 " %10" PRIu64 " %10" PRIu64 " %10" PRIu64 " %10" PRIu64 "\n",
                cur->hart_id[i],
                cur->hart_user[i],
                cur->hart_sys[i],
                cur->hart_idle[i],
                cur->hart_ext[i],
                cur->hart_soft[i]
            );
        }
        free(cur);
        return 0;
    }

    fprintf(
        out_stream,
        "procs -----------memory---------- -----faults------ --------system--------- ----cpu----\n"
    );
    fprintf(
        out_stream,
        " r  b    free   wired    dyn    flt   zero   cow      in      cs     sys  us  sy  id\n"
    );
    vmstat_print_row(cur, NULL, 1U, out_stream);
    bool infinite = (pos_args == 1);

    if (delay_s == 0U || (!infinite && count <= 1U)) {
        free(cur);
        return 0;
    }
    prev = (struct vmstat_sample *)calloc(1U, sizeof(*prev));
    if (prev == NULL) {
        free(cur);
        fprintf(err_stream, "vmstat: out of memory\n");
        return 1;
    }
    *prev = *cur;

    for (uint64_t iter = 1U; infinite || iter < count; ++iter) {
        if (ops->sleep_ms != NULL && ops->sleep_ms(ops->ctx, (unsigned)(delay_s * 1000U)) != 0) {
            break;
        }
        if (!vmstat_collect(ops, cur)) {
            free(prev);
            free(cur);
            return 1;
        }
        vmstat_print_row(cur, prev, delay_s, out_stream);
        *prev = *cur;
    }
    free(prev);
    free(cur);
    return 0;
}

int dbg_cmd_vmstat(int argc, char **argv)
{
    return dbg_vmstat_run(dbg_live_perf_ops(), argc, argv, stdout, stderr);
}
