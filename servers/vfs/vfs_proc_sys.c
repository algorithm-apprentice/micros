#include "servers/vfs/vfs_virtual_internal.h"

static char vfs_perf_pending_buf[VFS_PERF_PENDING_CAP];
static struct vfs_open_file *vfs_perf_pending_owner;
static size_t vfs_perf_pending_pos;
static size_t vfs_perf_pending_len;
static uint32_t vfs_perf_pending_batches;
static bool vfs_perf_pending_final;

static bool vfs_perf_owner_is_active(const struct vfs_state *state)
{
    uintptr_t owner_addr = (uintptr_t)vfs_perf_pending_owner;
    uintptr_t lo = (uintptr_t)&state->open_files[0];
    uintptr_t hi = (uintptr_t)&state->open_files[VFS_OPEN_FILE_CAPACITY];

    return vfs_perf_pending_owner != NULL
        && owner_addr >= lo
        && owner_addr < hi
        && ((owner_addr - lo) % sizeof(state->open_files[0])) == 0U
        && vfs_perf_pending_owner->state == VFS_OPEN_FILE_ACTIVE
        && vfs_perf_pending_owner->kind == VFS_OBJECT_VIRTUAL
        && vfs_perf_pending_owner->virt_subkind == VFS_VIRT_SUB_NONE
        && vfs_perf_pending_owner->special == VFS_VIRT_PROC_PERF_SAMPLES;
}


bool vfs_proc_sys_perf_try_acquire_slot(
    const struct vfs_state *state,
    struct vfs_open_file *slot_ptr
)
{
    if (vfs_perf_owner_is_active(state)) {
        return false;
    }
    vfs_perf_pending_owner = slot_ptr;
    vfs_perf_pending_pos = 0U;
    vfs_perf_pending_len = 0U;
    vfs_perf_pending_batches = 0U;
    vfs_perf_pending_final = false;
    return true;
}

void vfs_proc_sys_perf_release_slot(const struct vfs_open_file *slot_ptr)
{
    if (slot_ptr != NULL && vfs_perf_pending_owner == slot_ptr) {
        vfs_perf_pending_owner = NULL;
        vfs_perf_pending_pos = 0U;
        vfs_perf_pending_len = 0U;
        vfs_perf_pending_batches = 0U;
        vfs_perf_pending_final = false;
    }
}

static const char *perf_syscall_name(size_t op)
{
    static const char *const names[29] = {
        "other",
        "send",
        "receive",
        "call",
        "reply",
        "reply_receive",
        "notify",
        "grant_create",
        "grant_revoke",
        "grant_copy_from",
        "grant_copy_to",
        "bootstrap_control",
        "vm_handoff",
        "pm_control",
        "tty_control",
        "grant_validate",
        "sched_control",
        "retired_17",
        "vm_file",
        "vm_dynamic",
        "irq_control",
        "sendnb",
        "senda",
        "ipc_filter",
        "grant_ext",
        "thread_control",
        "retired_26",
        "platform_control",
        "device_control",
    };

    return op < 29U ? names[op] : "other";
}

static size_t format_proc_stat(
    const struct vfs_io *io,
    char *buf,
    size_t cap
)
{
    bool ok = false;
    size_t pos = 0U;

    vfs_zero_bytes(&vfs_net_snap_scratch.perf, sizeof(vfs_net_snap_scratch.perf));
    if (io != NULL && io->query_perf_snapshot != NULL) {
        ok = io->query_perf_snapshot(io->context, &vfs_net_snap_scratch.perf);
    }
    const struct perf_snapshot *s = &vfs_net_snap_scratch.perf;
    uint64_t sum_user = 0U;
    uint64_t sum_sys = 0U;
    uint64_t sum_idle = 0U;
    uint64_t sum_timer = 0U;
    uint64_t sum_ext = 0U;
    uint64_t sum_soft = 0U;
    uint64_t sum_sys_calls = 0U;
    uint64_t sum_ctxt = 0U;
    uint64_t sum_faults = 0U;
    uint64_t sum_tlb = 0U;

    if (ok) {
        for (size_t i = 0U; i < HART_CAPACITY; ++i) {
            if (s->harts[i].online == 0U) {
                continue;
            }
            sum_user += s->harts[i].user_ticks;
            sum_sys += s->harts[i].kernel_ticks;
            sum_idle += s->harts[i].idle_ticks;
            sum_timer += s->harts[i].timer_irqs;
            sum_ext += s->harts[i].ext_irqs;
            sum_soft += s->harts[i].soft_irqs;
            sum_sys_calls += s->harts[i].syscalls;
            sum_ctxt += s->harts[i].context_switches;
            sum_faults += s->harts[i].page_faults;
            sum_tlb += s->harts[i].tlb_shootdowns;
        }
    }

    pos = vfs_virt_append_str(buf, cap, pos, "cpu  ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_user);
    pos = vfs_virt_append_str(buf, cap, pos, " 0 ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_sys);
    pos = vfs_virt_append_str(buf, cap, pos, " ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_idle);
    pos = vfs_virt_append_str(buf, cap, pos, " 0 ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_ext);
    pos = vfs_virt_append_str(buf, cap, pos, " ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_soft);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");

    if (ok && s->hart_count > 0U) {
        size_t order[HART_CAPACITY];
        size_t n = 0U;

        for (size_t i = 0U; i < HART_CAPACITY; ++i) {
            if (s->harts[i].online != 0U) {
                order[n++] = i;
            }
        }
        for (size_t a = 0U; a < n; ++a) {
            for (size_t b = a + 1U; b < n; ++b) {
                if (s->harts[order[b]].hart_id < s->harts[order[a]].hart_id) {
                    size_t tmp = order[a];

                    order[a] = order[b];
                    order[b] = tmp;
                }
            }
        }
        for (size_t k = 0U; k < n; ++k) {
            size_t i = order[k];

            pos = vfs_virt_append_str(buf, cap, pos, "cpu");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].hart_id);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].user_ticks);
            pos = vfs_virt_append_str(buf, cap, pos, " 0 ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].kernel_ticks);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].idle_ticks);
            pos = vfs_virt_append_str(buf, cap, pos, " 0 ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].ext_irqs);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].soft_irqs);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
    } else {
        pos = vfs_virt_append_str(buf, cap, pos, "cpu0 0 0 0 0 0 0 0\n");
    }

    pos = vfs_virt_append_str(buf, cap, pos, "intr ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_timer + sum_ext + sum_soft);
    pos = vfs_virt_append_str(buf, cap, pos, " ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_timer);
    pos = vfs_virt_append_str(buf, cap, pos, " ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_ext);
    pos = vfs_virt_append_str(buf, cap, pos, " ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_soft);
    pos = vfs_virt_append_str(buf, cap, pos, "\nctxt ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_ctxt);
    pos = vfs_virt_append_str(buf, cap, pos, "\nsyscalls ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_sys_calls);
    pos = vfs_virt_append_str(buf, cap, pos, "\npage_faults ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_faults);
    pos = vfs_virt_append_str(buf, cap, pos, "\ntlb_shootdowns ");
    pos = vfs_virt_append_u64(buf, cap, pos, sum_tlb);
    pos = vfs_virt_append_str(buf, cap, pos, "\nprocs_running ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->runnable_threads : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nprocs_blocked ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->blocked_threads : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");
    return pos;
}

static size_t format_proc_vmstat(
    const struct vfs_io *io,
    char *buf,
    size_t cap
)
{
    bool ok = false;
    size_t pos = 0U;

    vfs_zero_bytes(&vfs_net_snap_scratch.vm_stats, sizeof(vfs_net_snap_scratch.vm_stats));
    if (io != NULL && io->query_vm_stats != NULL) {
        ok = io->query_vm_stats(io->context, &vfs_net_snap_scratch.vm_stats);
    }
    const struct vm_stats_snapshot *v = &vfs_net_snap_scratch.vm_stats;

    pos = vfs_virt_append_str(buf, cap, pos, "nr_total_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->total_frames : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_free_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->free_frames : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_wired_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->wired_frames : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_dynamic_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->dynamic_wired_frames : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_page_table_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->dynamic_table_frames : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_active_regions ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->active_regions : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_shared_objects ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->shared_objects : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_shared_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->shared_object_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgfault ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->page_faults : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgalloc_zero ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->demand_zero_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgcow_split ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->cow_splits : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgcow_promote ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->cow_promotions : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgfault_file ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->file_fault_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgfault_shared ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->shared_fault_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgfault_kill ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->fault_kills : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nvm_mmap ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->mmap_calls : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nvm_munmap ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->munmap_calls : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nvm_mprotect ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->mprotect_calls : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_swap_total ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->swap_total_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_swap_used ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->swap_used_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_mlocked_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->mlocked_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npswpin ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->swap_in_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npswpout ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->swap_out_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgscan_clock ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->clock_scans : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npgrefault_minor ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->clock_minor_faults : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\noom_kill ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->oom_kills : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\nnr_pcache_pages ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->pcache_pages : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npcache_hits ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->pcache_hits : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npcache_misses ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->pcache_misses : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npcache_reclaims ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->pcache_reclaims : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\npcache_invalidations ");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? v->pcache_invalidations : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");
    return pos;
}

static size_t format_proc_perf_stat(
    const struct vfs_state *state,
    const struct vfs_io *io,
    char *buf,
    size_t cap
)
{
    bool ok = false;
    size_t pos = 0U;

    vfs_zero_bytes(&vfs_net_snap_scratch.perf, sizeof(vfs_net_snap_scratch.perf));
    if (io != NULL && io->query_perf_snapshot != NULL) {
        ok = io->query_perf_snapshot(io->context, &vfs_net_snap_scratch.perf);
    }
    const struct perf_snapshot *s = &vfs_net_snap_scratch.perf;
    uint64_t target_pid = 0U;

    if (ok && s->sampler_target_endpoint != ENDPOINT_ANY) {
        const struct vfs_process_record *tp =
            vfs_virt_lookup_live_proc_by_endpoint(state, s->sampler_target_endpoint, NULL);

        if (tp != NULL) {
            target_pid = tp->semantic_pid;
        }
    }

    pos = vfs_virt_append_str(buf, cap, pos, "sampler enabled=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->sampler_enabled : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " period=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->sampler_period_ticks : 1U);
    pos = vfs_virt_append_str(buf, cap, pos, " flags=");
    pos = vfs_virt_append_hex32(buf, cap, pos, ok ? s->sampler_flags : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " target_pid=");
    pos = vfs_virt_append_u64(buf, cap, pos, target_pid);
    pos = vfs_virt_append_str(buf, cap, pos, " target_ep=");
    pos = vfs_virt_append_hex32(buf, cap, pos, ok ? s->sampler_target_endpoint : ENDPOINT_ANY);
    pos = vfs_virt_append_str(buf, cap, pos, " buffered=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->buffered_samples : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " total_samples=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->total_samples : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " dropped=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->dropped_samples : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, " uptime_ns=");
    pos = vfs_virt_append_u64(buf, cap, pos, ok ? s->uptime_ns : 0U);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");

    if (ok) {
        size_t order[HART_CAPACITY];
        size_t n = 0U;

        for (size_t i = 0U; i < HART_CAPACITY; ++i) {
            if (s->harts[i].online != 0U) {
                order[n++] = i;
            }
        }
        for (size_t a = 0U; a < n; ++a) {
            for (size_t b = a + 1U; b < n; ++b) {
                if (s->harts[order[b]].hart_id < s->harts[order[a]].hart_id) {
                    size_t tmp = order[a];

                    order[a] = order[b];
                    order[b] = tmp;
                }
            }
        }
        for (size_t k = 0U; k < n; ++k) {
            size_t i = order[k];

            pos = vfs_virt_append_str(buf, cap, pos, "hart ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].hart_id);
            pos = vfs_virt_append_str(buf, cap, pos, " user=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].user_ticks);
            pos = vfs_virt_append_str(buf, cap, pos, " sys=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].kernel_ticks);
            pos = vfs_virt_append_str(buf, cap, pos, " idle=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].idle_ticks);
            pos = vfs_virt_append_str(buf, cap, pos, " timer=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].timer_irqs);
            pos = vfs_virt_append_str(buf, cap, pos, " ext=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].ext_irqs);
            pos = vfs_virt_append_str(buf, cap, pos, " soft=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].soft_irqs);
            pos = vfs_virt_append_str(buf, cap, pos, " syscalls=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].syscalls);
            pos = vfs_virt_append_str(buf, cap, pos, " ctxt=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].context_switches);
            pos = vfs_virt_append_str(buf, cap, pos, " faults=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].page_faults);
            pos = vfs_virt_append_str(buf, cap, pos, " tlb=");
            pos = vfs_virt_append_u64(buf, cap, pos, s->harts[i].tlb_shootdowns);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
        for (size_t op = 1U; op <= 26U; ++op) {
            pos = vfs_virt_append_str(buf, cap, pos, "syscall ");
            pos = vfs_virt_append_u64(buf, cap, pos, op);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_str(buf, cap, pos, perf_syscall_name(op));
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->syscall_counts[op]);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
        if (s->syscall_counts[0] != 0U) {
            pos = vfs_virt_append_str(buf, cap, pos, "syscall 0 other ");
            pos = vfs_virt_append_u64(buf, cap, pos, s->syscall_counts[0]);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
    }
    return pos;
}


static size_t append_padded_col(char *dst, size_t cap, size_t pos, size_t target_col)
{
    while (pos < target_col && pos < cap) {
        dst[pos++] = ' ';
    }
    return pos;
}

static size_t append_rlimit_row(
    char *dst,
    size_t cap,
    size_t pos,
    const char *label,
    const struct vfs_rlimit_pair *pair,
    const char *units
)
{
    size_t line_start = pos;

    pos = vfs_virt_append_str(dst, cap, pos, label);
    pos = append_padded_col(dst, cap, pos, line_start + 26U);
    if (pair->cur == PM_RLIM_INFINITY) {
        pos = vfs_virt_append_str(dst, cap, pos, "unlimited");
    } else {
        pos = vfs_virt_append_u64(dst, cap, pos, pair->cur);
    }
    pos = append_padded_col(dst, cap, pos, line_start + 47U);
    if (pair->max == PM_RLIM_INFINITY) {
        pos = vfs_virt_append_str(dst, cap, pos, "unlimited");
    } else {
        pos = vfs_virt_append_u64(dst, cap, pos, pair->max);
    }
    pos = append_padded_col(dst, cap, pos, line_start + 68U);
    pos = vfs_virt_append_str(dst, cap, pos, units);
    return vfs_virt_append_str(dst, cap, pos, "\n");
}

static const char *platform_uart_kind_str(uint32_t kind)
{
    switch (kind) {
    case UART_KIND_NS16550A: return "ns16550a";
    case UART_KIND_SIFIVE: return "sifive,uart0";
    case UART_KIND_DW_APB: return "snps,dw-apb-uart";
    default: return "none";
    }
}

static const char *platform_virtio_id_str(uint32_t device_id)
{
    switch (device_id) {
    case 0U: return "empty";
    case 1U: return "net";
    case 2U: return "blk";
    case 4U: return "rng";
    case 9U: return "9p";
    case 18U: return "input";
    default: return "unknown";
    }
}

static size_t format_proc_platform(
    const struct vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    bool ok = false;

    vfs_zero_bytes(&vfs_net_snap_scratch.platform, sizeof(vfs_net_snap_scratch.platform));
    if (io != NULL && io->query_platform_info != NULL) {
        ok = io->query_platform_info(io->context, &vfs_net_snap_scratch.platform);
    }
    if (!ok) {
        pos = vfs_virt_append_str(buf, cap, pos, "source\t\t: unavailable\n");
        return pos;
    }
    const struct platform_snapshot *p = &vfs_net_snap_scratch.platform;
    uint32_t cpu_cnt = p->sv39_cpu_count <= FDT_MAX_CPUS
        ? p->sv39_cpu_count : FDT_MAX_CPUS;
    uint32_t slot_cnt = p->virtio_slot_count <= FDT_MAX_VIRTIO_SLOTS
        ? p->virtio_slot_count : FDT_MAX_VIRTIO_SLOTS;

    pos = vfs_virt_append_str(buf, cap, pos, "model\t\t: ");
    pos = vfs_virt_append_str(buf, cap, pos, p->model[0] != '\0' ? p->model : "unknown");
    pos = vfs_virt_append_str(buf, cap, pos, "\ncompatible\t: ");
    pos = vfs_virt_append_str(buf, cap, pos, p->compatible[0] != '\0' ? p->compatible : "unknown");
    pos = vfs_virt_append_str(buf, cap, pos, "\nsource\t\t: ");
    pos = vfs_virt_append_str(
        buf, cap, pos,
        (p->flags & PLATFORM_SNAPSHOT_FLAG_FROM_FDT) != 0U ? "fdt" : "default"
    );
    pos = vfs_virt_append_str(buf, cap, pos, "\ntimebase_hz\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, p->timebase_hz);
    pos = vfs_virt_append_str(buf, cap, pos, "\nmmu_mode\t: ");
    pos = vfs_virt_append_str(
        buf, cap, pos,
        (p->mmu_mode == 9U || (p->flags & PLATFORM_SNAPSHOT_FLAG_SV48_ACTIVE) != 0U)
            ? "sv48" : "sv39"
    );
    pos = vfs_virt_append_str(buf, cap, pos, "\ncbom_block_size\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, p->cbom_block_size);
    pos = vfs_virt_append_str(buf, cap, pos, "\nboot_hart\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, p->boot_hart_id);
    pos = vfs_virt_append_str(buf, cap, pos, "\nonline_harts\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, p->online_harts);
    pos = vfs_virt_append_str(buf, cap, pos, "\nsv39_cpus\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, cpu_cnt);
    if (cpu_cnt > 0U) {
        pos = vfs_virt_append_str(buf, cap, pos, " (");
        for (uint32_t i = 0U; i < cpu_cnt; ++i) {
            if (i > 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, ",");
            }
            pos = vfs_virt_append_u64(buf, cap, pos, p->sv39_hart_ids[i]);
        }
        pos = vfs_virt_append_str(buf, cap, pos, ")");
    }
    pos = vfs_virt_append_str(buf, cap, pos, "\nuart\t\t: ");
    pos = vfs_virt_append_str(buf, cap, pos, platform_uart_kind_str(p->uart_kind));
    pos = vfs_virt_append_str(buf, cap, pos, " base=0x");
    pos = vfs_virt_append_hex_addr(buf, cap, pos, p->uart_page_base);
    pos = vfs_virt_append_str(buf, cap, pos, " off=0x");
    pos = vfs_virt_append_hex_addr(buf, cap, pos, p->uart_page_offset);
    pos = vfs_virt_append_str(buf, cap, pos, " len=0x");
    pos = vfs_virt_append_hex_addr(buf, cap, pos, p->uart_mapped_length);
    pos = vfs_virt_append_str(buf, cap, pos, " irq=");
    pos = vfs_virt_append_u64(buf, cap, pos, p->uart_irq_source);
    pos = vfs_virt_append_str(buf, cap, pos, " shift=");
    pos = vfs_virt_append_u64(buf, cap, pos, p->uart_reg_shift);
    pos = vfs_virt_append_str(buf, cap, pos, " width=");
    pos = vfs_virt_append_u64(buf, cap, pos, p->uart_reg_io_width);
    pos = vfs_virt_append_str(buf, cap, pos, " clk=");
    pos = vfs_virt_append_u64(buf, cap, pos, p->uart_clock_hz);

    pos = vfs_virt_append_str(buf, cap, pos, "\nirq_controller\t: ");
    if ((p->flags & PLATFORM_SNAPSHOT_FLAG_AIA_ACTIVE) != 0U) {
        pos = vfs_virt_append_str(buf, cap, pos, "aia-aplic-imsic\naplic\t\t: base=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->plic_base);
        pos = vfs_virt_append_str(buf, cap, pos, " size=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->plic_size);
        pos = vfs_virt_append_str(buf, cap, pos, " sources=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->plic_source_count);
        pos = vfs_virt_append_str(buf, cap, pos, "\nimsic\t\t: base=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->aia_imsic_base);
        pos = vfs_virt_append_str(buf, cap, pos, " size=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->aia_imsic_size);
        pos = vfs_virt_append_str(buf, cap, pos, " ids=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->aia_imsic_num_ids);
        pos = vfs_virt_append_str(buf, cap, pos, " msi_active=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->aia_msi_active);
        pos = vfs_virt_append_str(buf, cap, pos, " msi_delivered=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->aia_msi_delivered);
    } else {
        pos = vfs_virt_append_str(buf, cap, pos, "plic\nplic\t\t: base=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->plic_base);
        pos = vfs_virt_append_str(buf, cap, pos, " size=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->plic_size);
        pos = vfs_virt_append_str(buf, cap, pos, " ctx=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->plic_context);
        pos = vfs_virt_append_str(buf, cap, pos, " ndev=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->plic_source_count);
        pos = vfs_virt_append_str(buf, cap, pos, " hart=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->plic_target_hart);
    }

    pos = vfs_virt_append_str(buf, cap, pos, "\nrtc\t\t: ");
    if ((p->flags & PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT) != 0U) {
        pos = vfs_virt_append_str(buf, cap, pos, "goldfish-rtc base=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->rtc_base);
        pos = vfs_virt_append_str(buf, cap, pos, " size=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->rtc_size);
        pos = vfs_virt_append_str(buf, cap, pos, " irq=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->rtc_irq_source);
    } else {
        pos = vfs_virt_append_str(buf, cap, pos, "none");
    }

    pos = vfs_virt_append_str(buf, cap, pos, "\nrng\t\t: ");
    if ((p->flags & PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT) != 0U) {
        pos = vfs_virt_append_str(buf, cap, pos, "virtio-rng slot=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->rng_slot_index);
        pos = vfs_virt_append_str(buf, cap, pos, " base=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->rng_mmio_base);
        pos = vfs_virt_append_str(buf, cap, pos, " irq=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->rng_irq_source);
        pos = vfs_virt_append_str(buf, cap, pos, " bytes=");
        pos = vfs_virt_append_u64(buf, cap, pos, p->rng_bytes_generated);
        if ((p->flags & PLATFORM_SNAPSHOT_FLAG_RNG_DYNAMIC) != 0U) {
            pos = vfs_virt_append_str(buf, cap, pos, " driver=virtio-rngd");
        }
    } else {
        pos = vfs_virt_append_str(buf, cap, pos, "none");
    }

    pos = vfs_virt_append_str(buf, cap, pos, "\npcie\t\t: ");
    if ((p->flags & PLATFORM_SNAPSHOT_FLAG_PCIE_PRESENT) != 0U) {
        pos = vfs_virt_append_str(buf, cap, pos, "ecam base=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->pcie_ecam_base);
        pos = vfs_virt_append_str(buf, cap, pos, " size=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->pcie_ecam_size);
        pos = vfs_virt_append_str(buf, cap, pos, " mmio32=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, p->pcie_mmio32_base);
    } else {
        pos = vfs_virt_append_str(buf, cap, pos, "none");
    }

    pos = vfs_virt_append_str(buf, cap, pos, "\nram_fdt_bytes\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, p->fdt_ram_bytes);
    pos = vfs_virt_append_str(buf, cap, pos, "\nram_managed_bytes\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, p->managed_ram_bytes);
    pos = vfs_virt_append_str(buf, cap, pos, "\nram_clamped_bytes\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, p->clamped_ram_bytes);
    pos = vfs_virt_append_str(buf, cap, pos, "\nvirtio_slots\t: ");
    pos = vfs_virt_append_u64(buf, cap, pos, slot_cnt);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");
    for (uint32_t i = 0U; i < slot_cnt; ++i) {
        const struct platform_virtio_slot_snapshot *s = &p->virtio_slots[i];
        size_t row_start = pos;

        pos = vfs_virt_append_str(buf, cap, pos, "virtio[");
        pos = vfs_virt_append_u64(buf, cap, pos, i);
        pos = vfs_virt_append_str(buf, cap, pos, "]\t: base=0x");
        pos = vfs_virt_append_hex_addr(buf, cap, pos, s->base);
        pos = vfs_virt_append_str(buf, cap, pos, " irq=");
        pos = vfs_virt_append_u64(buf, cap, pos, s->irq_source);
        pos = vfs_virt_append_str(buf, cap, pos, " ver=");
        pos = vfs_virt_append_u64(buf, cap, pos, s->version);
        pos = vfs_virt_append_str(buf, cap, pos, " id=");
        pos = vfs_virt_append_u64(buf, cap, pos, s->device_id);
        pos = vfs_virt_append_str(buf, cap, pos, " (");
        if (
            s->device_id == 0U
            && (s->flags & PLATFORM_VIRTIO_SLOT_FLAG_BOUND) != 0U
        ) {
            pos = vfs_virt_append_str(buf, cap, pos, "claimed");
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, platform_virtio_id_str(s->device_id));
        }
        pos = vfs_virt_append_str(buf, cap, pos, ")");
        if (s->tag_len != 0U && s->tag[0] != '\0') {
            pos = vfs_virt_append_str(buf, cap, pos, " tag=");
            pos = vfs_virt_append_str(buf, cap, pos, s->tag);
        }
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

size_t vfs_proc_sys_format_file(
    const struct vfs_state *state,
    size_t caller_slot,
    uint8_t subkind,
    uint16_t special,
    endpoint_t proc_endpoint,
    const struct vfs_io *io,
    char *buf,
    size_t cap
)
{
    size_t pos = 0;

    if (subkind == VFS_VIRT_SUB_PID_MAPS) {
        if (vfs_virt_lookup_live_proc_by_endpoint(state, proc_endpoint, NULL) == NULL) {
            return 0;
        }
        if (io == NULL || io->query_vm_maps == NULL
            || !io->query_vm_maps(io->context, proc_endpoint, &vfs_net_snap_scratch.vm_maps)) {
            return 0;
        }
        const struct vm_maps_snapshot *ms = &vfs_net_snap_scratch.vm_maps;

        for (uint32_t i = 0; i < ms->entry_count && i < VM_MAPS_MAX_ENTRIES; ++i) {
            const struct vm_map_entry *e = &ms->entries[i];
            char perms[5];
            const char *tag = "[anon]";

            perms[0] = (e->prot & VM_PROT_READ) != 0U ? 'r' : '-';
            perms[1] = (e->prot & VM_PROT_WRITE) != 0U ? 'w' : '-';
            perms[2] = (e->prot & VM_PROT_EXEC) != 0U ? 'x' : '-';
            perms[3] = (e->flags & VM_MAP_SHARED) != 0U ? 's' : 'p';
            perms[4] = '\0';
            if (e->kind == VM_MAP_ENTRY_KIND_IMAGE) {
                tag = "[image]";
            } else if (e->kind == VM_MAP_ENTRY_KIND_STACK) {
                tag = "[stack]";
            } else if (e->kind == VM_MAP_ENTRY_KIND_GUARD) {
                tag = "[guard]";
            } else if (e->kind == VM_MAP_ENTRY_KIND_FILE) {
                tag = "[file]";
            }
            pos = vfs_virt_append_hex_addr(buf, cap, pos, e->start);
            pos = vfs_virt_append_str(buf, cap, pos, "-");
            pos = vfs_virt_append_hex_addr(buf, cap, pos, e->end);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_str(buf, cap, pos, perms);
            pos = vfs_virt_append_str(buf, cap, pos, " ");
            pos = vfs_virt_append_hex_addr(buf, cap, pos, e->offset);
            pos = vfs_virt_append_str(buf, cap, pos, " 00:00 0          ");
            pos = vfs_virt_append_str(buf, cap, pos, tag);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
        return pos;
    }
    if (subkind == VFS_VIRT_SUB_PID_LIMITS) {
        size_t pslot = 0;

        if (vfs_virt_lookup_live_proc_by_endpoint(state, proc_endpoint, &pslot) == NULL) {
            return 0;
        }
        const struct vfs_rlimit_pair *lim = state->process_rlimits[pslot];

        pos = vfs_virt_append_str(
            buf, cap, pos,
            "Limit                     Soft Limit           Hard Limit           Units\n"
        );
        pos = append_rlimit_row(buf, cap, pos, "Max cpu time", &lim[PM_RLIMIT_CPU], "seconds");
        pos = append_rlimit_row(buf, cap, pos, "Max file size", &lim[PM_RLIMIT_FSIZE], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max data size", &lim[PM_RLIMIT_DATA], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max stack size", &lim[PM_RLIMIT_STACK], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max core file size", &lim[PM_RLIMIT_CORE], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max address space", &lim[PM_RLIMIT_AS], "bytes");
        pos = append_rlimit_row(buf, cap, pos, "Max open files", &lim[PM_RLIMIT_NOFILE], "files");
        return pos;
    }
    if (subkind == VFS_VIRT_SUB_PID_NS) {
        size_t tslot = 0U;

        if (vfs_virt_lookup_live_proc_by_endpoint(state, proc_endpoint, &tslot) == NULL) {
            return 0;
        }
        const struct vfs_container_proc *cp = &state->container[tslot];

        pos = vfs_virt_append_str(buf, cap, pos, "uts:[");
        pos = vfs_virt_append_u64(buf, cap, pos, cp->uts_ns);
        pos = vfs_virt_append_str(buf, cap, pos, "]\npid:[");
        pos = vfs_virt_append_u64(buf, cap, pos, cp->pid_ns);
        pos = vfs_virt_append_str(buf, cap, pos, "]\nmnt:[");
        pos = vfs_virt_append_u64(buf, cap, pos, cp->mnt_ns);
        pos = vfs_virt_append_str(buf, cap, pos, "]\nnet:[");
        pos = vfs_virt_append_u64(buf, cap, pos, cp->net_ns);
        pos = vfs_virt_append_str(buf, cap, pos, "]\n");
        return pos;
    }
    if (subkind == VFS_VIRT_SUB_PID_CGROUP) {
        size_t tslot = 0U;

        if (vfs_virt_lookup_live_proc_by_endpoint(state, proc_endpoint, &tslot) == NULL) {
            return 0;
        }
        uint8_t cg = state->container[tslot].cgroup_id;
        const char *name = (cg < CGROUP_CAPACITY && state->cgroups[cg].in_use != 0U)
            ? state->cgroups[cg].name : "/";

        pos = vfs_virt_append_str(buf, cap, pos, "0::");
        if (name[0] != '/') {
            pos = vfs_virt_append_str(buf, cap, pos, "/");
        }
        pos = vfs_virt_append_str(buf, cap, pos, name);
        pos = vfs_virt_append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (subkind == VFS_VIRT_SUB_PID_STATUS) {
        size_t pslot = 0U;
        const struct vfs_process_record *proc =
            vfs_virt_lookup_live_proc_by_endpoint(state, proc_endpoint, &pslot);

        if (proc == NULL) {
            return 0;
        }
        uint64_t open_fds = 0;

        for (size_t d = 0; d < VFS_DESCRIPTOR_CAPACITY; ++d) {
            open_fds += proc->descriptors[d] != 0 ? 1U : 0U;
        }
        uint64_t vis_pid = vfs_virt_visible_pid_for_caller(state, caller_slot, pslot);
        if (vis_pid == 0U) {
            return 0;
        }
        uint64_t vis_pgid = proc->pgid;
        uint64_t vis_sid = proc->sid;
        if (caller_slot < VFS_PROCESS_CAPACITY && state->container[caller_slot].pid_ns != 0U) {
            uint8_t cns = state->container[caller_slot].pid_ns;
            vis_pgid = 0U;
            vis_sid = 0U;
            for (size_t k = 0U; k < VFS_PROCESS_CAPACITY; ++k) {
                if (state->processes[k].state != VFS_PROCESS_ACTIVE
                    || state->container[k].pid_ns != cns) {
                    continue;
                }
                if (state->processes[k].semantic_pid == proc->pgid) {
                    vis_pgid = state->container[k].ns_pid != 0U
                        ? state->container[k].ns_pid : state->processes[k].semantic_pid;
                }
                if (state->processes[k].semantic_pid == proc->sid) {
                    vis_sid = state->container[k].ns_pid != 0U
                        ? state->container[k].ns_pid : state->processes[k].semantic_pid;
                }
            }
        }
        pos = vfs_virt_append_str(buf, cap, pos, "Pid:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, vis_pid);
        pos = vfs_virt_append_str(buf, cap, pos, "\nPgid:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, vis_pgid);
        pos = vfs_virt_append_str(buf, cap, pos, "\nSid:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, vis_sid);
        pos = vfs_virt_append_str(buf, cap, pos, "\nUid:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, proc->ruid);
        pos = vfs_virt_append_str(buf, cap, pos, "\t");
        pos = vfs_virt_append_u64(buf, cap, pos, proc->euid);
        pos = vfs_virt_append_str(buf, cap, pos, "\nGid:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, proc->rgid);
        pos = vfs_virt_append_str(buf, cap, pos, "\t");
        pos = vfs_virt_append_u64(buf, cap, pos, proc->egid);
        pos = vfs_virt_append_str(buf, cap, pos, "\nUmask:\t");
        pos = vfs_virt_append_octal(buf, cap, pos, proc->umask);
        pos = vfs_virt_append_str(buf, cap, pos, "\nOpenFds:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, open_fds);
        pos = vfs_virt_append_str(buf, cap, pos, "\nHasCtty:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, proc->has_ctty ? 1U : 0U);
        {
            size_t pslot = (size_t)(proc - state->processes);
            const struct vfs_sandbox_state *sb = &state->sandbox[pslot];

            pos = vfs_virt_append_str(buf, cap, pos, "\nNoNewPrivs:\t");
            pos = vfs_virt_append_u64(buf, cap, pos, (sb->flags & SANDBOX_FLAG_NO_NEW_PRIVS) != 0U ? 1U : 0U);
            pos = vfs_virt_append_str(buf, cap, pos, "\nSandbox:\tflags=");
            pos = vfs_virt_append_hex32(buf, cap, pos, sb->flags);
            pos = vfs_virt_append_str(buf, cap, pos, " pledge=");
            pos = vfs_virt_append_hex32(buf, cap, pos, sb->promises);
            pos = vfs_virt_append_str(buf, cap, pos, " unveil=");
            pos = vfs_virt_append_u64(buf, cap, pos, sb->unveil_count);
            if ((sb->flags & SANDBOX_FLAG_UNVEIL_LOCKED) != 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "/locked");
            }
            const struct vfs_container_proc *cp = &state->container[pslot];
            uint8_t cg = cp->cgroup_id < CGROUP_CAPACITY ? cp->cgroup_id : 0U;

            pos = vfs_virt_append_str(buf, cap, pos, "\nNSpid:\t");
            pos = vfs_virt_append_u64(buf, cap, pos, cp->pid_ns);
            pos = vfs_virt_append_str(buf, cap, pos, ":");
            pos = vfs_virt_append_u64(buf, cap, pos, cp->ns_pid != 0U ? cp->ns_pid : proc->semantic_pid);
            pos = vfs_virt_append_str(buf, cap, pos, "\nNSuts:\t");
            pos = vfs_virt_append_u64(buf, cap, pos, cp->uts_ns);
            pos = vfs_virt_append_str(buf, cap, pos, "\nNSmnt:\t");
            pos = vfs_virt_append_u64(buf, cap, pos, cp->mnt_ns);
            pos = vfs_virt_append_str(buf, cap, pos, "\nNSnet:\t");
            pos = vfs_virt_append_u64(buf, cap, pos, cp->net_ns);
            pos = vfs_virt_append_str(buf, cap, pos, "\nCgroup:\t");
            pos = vfs_virt_append_str(buf, cap, pos, state->cgroups[cg].in_use != 0U ? state->cgroups[cg].name : "/");
        }
        pos = vfs_virt_append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_SYS_HOSTNAME) {
        uint8_t uts_ns = caller_slot < VFS_PROCESS_CAPACITY
            ? state->container[caller_slot].uts_ns : 0U;
        const char *hn = (uts_ns < UTS_NS_CAPACITY && state->uts_hostnames[uts_ns][0] != '\0')
            ? state->uts_hostnames[uts_ns] : "micros";

        pos = vfs_virt_append_str(buf, cap, pos, hn);
        pos = vfs_virt_append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_CGROUPS) {
        bool scoped_cg = caller_slot < VFS_PROCESS_CAPACITY
            && state->container[caller_slot].pid_ns != 0U;
        uint8_t caller_cg = scoped_cg ? state->container[caller_slot].cgroup_id : 0U;

        pos = vfs_virt_append_str(buf, cap, pos, "#id\tname\tpids\tpids_max\tmem_max_k\tcpu_weight\n");
        for (size_t i = 0U; i < CGROUP_CAPACITY; ++i) {
            const struct vfs_cgroup_view *cg = &state->cgroups[i];

            if (cg->in_use == 0U || (scoped_cg && i != (size_t)caller_cg)) {
                continue;
            }
            uint64_t pids_cur = cg->pids_current;
            if (i == 0U) {
                pids_cur = 0U;
                for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
                    if (state->processes[p].state == VFS_PROCESS_ACTIVE
                        && state->container[p].cgroup_id == 0U) {
                        ++pids_cur;
                    }
                }
            }
            pos = vfs_virt_append_u64(buf, cap, pos, i);
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            pos = vfs_virt_append_str(buf, cap, pos, cg->name[0] != '\0' ? cg->name : "/");
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            pos = vfs_virt_append_u64(buf, cap, pos, pids_cur);
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            if (cg->pids_max == 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "max");
            } else {
                pos = vfs_virt_append_u64(buf, cap, pos, cg->pids_max);
            }
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            if (cg->memory_max_pages == 0U) {
                pos = vfs_virt_append_str(buf, cap, pos, "max");
            } else {
                pos = vfs_virt_append_u64(buf, cap, pos, (uint64_t)cg->memory_max_pages * 4U);
            }
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            pos = vfs_virt_append_u64(buf, cap, pos, cg->cpu_weight);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
        return pos;
    }
    if (special == VFS_VIRT_PROC_BLK) {
        return vfs_blk_format_proc_blk(state, buf, cap);
    }
    if (special == VFS_VIRT_PROC_PLATFORM) {
        return format_proc_platform(io, buf, cap);
    }
    if (special == VFS_VIRT_PROC_VT) {
        return vfs_fb_input_format_proc_vt(state, buf, cap);
    }
    if (special == VFS_VIRT_PROC_LOCKSTAT) {
        static const char *const domain_names[LOCK_DOMAIN_COUNT] = {
            "kernel", "objects", "mm", "grant", "irq", "futex", "ipc", "perf",
            "rq0", "rq1", "rq2", "rq3", "rq4", "rq5", "rq6", "rq7",
        };
        bool ok = false;

        vfs_zero_bytes(&vfs_net_snap_scratch.lockstat, sizeof(vfs_net_snap_scratch.lockstat));
        if (io != NULL && io->query_lockstat != NULL) {
            ok = io->query_lockstat(io->context, &vfs_net_snap_scratch.lockstat);
        }
        const struct lockstat_snapshot *ls = &vfs_net_snap_scratch.lockstat;
        uint32_t harts = (ok && ls->online_harts > 0U && ls->online_harts <= LOCK_DOMAIN_RQ_COUNT)
            ? ls->online_harts : 1U;

        pos = vfs_virt_append_str(buf, cap, pos, "#lock\trank\tacquisitions\tcontentions\tmax_spins\n");
        for (uint32_t d = 0U; d < LOCK_DOMAIN_COUNT; ++d) {
            if (d >= LOCK_DOMAIN_RQ_BASE && (d - LOCK_DOMAIN_RQ_BASE) >= harts) {
                continue;
            }
            pos = vfs_virt_append_str(buf, cap, pos, domain_names[d]);
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            pos = vfs_virt_append_u64(buf, cap, pos, ls->locks[d].rank);
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            pos = vfs_virt_append_u64(buf, cap, pos, ls->locks[d].acquisitions);
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            pos = vfs_virt_append_u64(buf, cap, pos, ls->locks[d].contentions);
            pos = vfs_virt_append_str(buf, cap, pos, "\t");
            pos = vfs_virt_append_u64(buf, cap, pos, ls->locks[d].max_spins);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
        pos = vfs_virt_append_str(buf, cap, pos, "bkl_bypass_syscalls ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->bkl_bypass_syscalls);
        pos = vfs_virt_append_str(buf, cap, pos, "\nbkl_bypass_timers ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->bkl_bypass_timers);
        pos = vfs_virt_append_str(buf, cap, pos, "\nbkl_bypass_futex_wakes ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->bkl_bypass_futex_wakes);
        pos = vfs_virt_append_str(buf, cap, pos, "\nbkl_bypass_grants ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->bkl_bypass_grants);
        pos = vfs_virt_append_str(buf, cap, pos, "\nbkl_bypass_ipc ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->bkl_bypass_ipc);
        pos = vfs_virt_append_str(buf, cap, pos, "\naffinity_migrations ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->affinity_migrations);
        pos = vfs_virt_append_str(buf, cap, pos, "\nsteal_successes ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->steal_successes);
        pos = vfs_virt_append_str(buf, cap, pos, "\norder_violations ");
        pos = vfs_virt_append_u64(buf, cap, pos, ls->order_violations);
        pos = vfs_virt_append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_SYS_ASLR) {
        uint32_t mode = 0U;

        if (io != NULL && io->vm_aslr_ctl != NULL) {
            (void)io->vm_aslr_ctl(io->context, VM_ASLR_CTL_GET, 0U, &mode);
        }
        pos = vfs_virt_append_u64(buf, cap, pos, mode);
        pos = vfs_virt_append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_SYS_VM_RECLAIM) {
        uint32_t limit = 0U;

        if (io != NULL && io->vm_swap_ctl != NULL) {
            (void)io->vm_swap_ctl(io->context, VM_SWAP_CTL_GET_LIMIT, NULL, 0U, &limit);
        }
        pos = vfs_virt_append_u64(buf, cap, pos, limit);
        pos = vfs_virt_append_str(buf, cap, pos, "\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_SYS_VM_DROP_CACHES) {
        pos = vfs_virt_append_str(buf, cap, pos, "0\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_SWAPS) {
        pos = vfs_virt_append_str(buf, cap, pos, "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n");
        if (state->swap_active) {
            uint64_t used_pages = 0U;

            if (io != NULL && io->query_vm_stats != NULL) {
                vfs_zero_bytes(&vfs_net_snap_scratch.vm_stats, sizeof(vfs_net_snap_scratch.vm_stats));
                if (io->query_vm_stats(io->context, &vfs_net_snap_scratch.vm_stats)) {
                    used_pages = vfs_net_snap_scratch.vm_stats.swap_used_pages;
                }
            }
            pos = vfs_virt_append_str(buf, cap, pos, state->swap_path);
            pos = vfs_virt_append_str(buf, cap, pos, "\tfile\t\t");
            pos = vfs_virt_append_u64(buf, cap, pos, (uint64_t)state->swap_pages * 4U);
            pos = vfs_virt_append_str(buf, cap, pos, "\t\t");
            pos = vfs_virt_append_u64(buf, cap, pos, used_pages * 4U);
            pos = vfs_virt_append_str(buf, cap, pos, "\t\t");
            if (state->swap_priority < 0) {
                pos = vfs_virt_append_str(buf, cap, pos, "-");
                pos = vfs_virt_append_u64(buf, cap, pos, (uint64_t)(-(int64_t)state->swap_priority));
            } else {
                pos = vfs_virt_append_u64(buf, cap, pos, (uint64_t)state->swap_priority);
            }
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        }
        return pos;
    }
    if (special == VFS_VIRT_PROC_VERSION) {
        return vfs_virt_append_str(buf, cap, pos, "micros 0.1.0 riscv64 (POSIX.1-2024 + XSI)\n");
    }
    if (special == VFS_VIRT_PROC_MOUNTS) {
        uint8_t caller_mnt = caller_slot < VFS_PROCESS_CAPACITY
            ? state->container[caller_slot].mnt_ns : 0U;

        return vfs_mount_format_proc_mounts(state, caller_mnt, buf, cap);
    }
    if (special == VFS_VIRT_PROC_UPTIME) {
        uint64_t ticks = vfs_virt_query_monotonic_ticks(io);
        /* 10 MHz RISC-V QEMU virt timer => 100000 ticks per centisecond. */
        uint64_t total_cs = ticks / UINT64_C(100000);
        uint64_t sec = total_cs / 100U;
        uint64_t cs = total_cs % 100U;

        pos = vfs_virt_append_u64(buf, cap, pos, sec);
        pos = vfs_virt_append_str(buf, cap, pos, ".");
        if (cs < 10U && pos < cap) {
            buf[pos++] = '0';
        }
        pos = vfs_virt_append_u64(buf, cap, pos, cs);
        pos = vfs_virt_append_str(buf, cap, pos, " 0.00\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_CPUINFO) {
        pos = vfs_virt_append_str(buf, cap, pos, "architecture\t: riscv64\n");
        pos = vfs_virt_append_str(buf, cap, pos, "isa\t\t: rv64imac_zicsr_zifencei\n");
        pos = vfs_virt_append_str(buf, cap, pos, "mmu\t\t: sv39\n");
        pos = vfs_virt_append_str(buf, cap, pos, "endian\t\t: little\n");
        return pos;
    }
    if (special == VFS_VIRT_PROC_MEMINFO) {
        uint64_t active_vnodes = 0;
        uint64_t active_files = 0;
        uint64_t active_procs = 0;
        uint64_t active_pipes = 0;
        uint64_t active_socks = 0;

        for (size_t i = 0; i < VFS_VNODE_CAPACITY; ++i) {
            active_vnodes += state->vnodes[i].state == VFS_VNODE_ACTIVE ? 1U : 0U;
        }
        for (size_t i = 0; i < VFS_OPEN_FILE_CAPACITY; ++i) {
            active_files += state->open_files[i].state == VFS_OPEN_FILE_ACTIVE ? 1U : 0U;
        }
        for (size_t i = 0; i < VFS_PROCESS_CAPACITY; ++i) {
            active_procs += state->processes[i].state == VFS_PROCESS_ACTIVE ? 1U : 0U;
        }
        for (size_t i = 0; i < VFS_PIPE_CAPACITY; ++i) {
            active_pipes += (state->pipes[i].reader_count != 0 || state->pipes[i].writer_count != 0) ? 1U : 0U;
        }
        for (size_t i = 0; i < VFS_SOCKET_CAPACITY; ++i) {
            active_socks += state->sockets[i].state != VFS_SOCK_FREE ? 1U : 0U;
        }
        pos = vfs_virt_append_str(buf, cap, pos, "VfsVnodesTotal:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, VFS_VNODE_CAPACITY);
        pos = vfs_virt_append_str(buf, cap, pos, "\nVfsVnodesActive:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, active_vnodes);
        pos = vfs_virt_append_str(buf, cap, pos, "\nVfsOpenFilesActive:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, active_files);
        pos = vfs_virt_append_str(buf, cap, pos, "\nVfsProcessesActive:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, active_procs);
        pos = vfs_virt_append_str(buf, cap, pos, "\nVfsPipesActive:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, active_pipes);
        pos = vfs_virt_append_str(buf, cap, pos, "\nVfsSocketsActive:\t");
        pos = vfs_virt_append_u64(buf, cap, pos, active_socks);
        pos = vfs_virt_append_str(buf, cap, pos, "\n");
        if (io != NULL && io->query_vm_stats != NULL) {
            vfs_zero_bytes(&vfs_net_snap_scratch.vm_stats, sizeof(vfs_net_snap_scratch.vm_stats));
            if (io->query_vm_stats(io->context, &vfs_net_snap_scratch.vm_stats)) {
                const struct vm_stats_snapshot *v = &vfs_net_snap_scratch.vm_stats;

                pos = vfs_virt_append_str(buf, cap, pos, "MemTotal:\t");
                pos = vfs_virt_append_u64(buf, cap, pos, v->total_frames * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\nMemFree:\t");
                pos = vfs_virt_append_u64(buf, cap, pos, v->free_frames * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\nMemWired:\t");
                pos = vfs_virt_append_u64(buf, cap, pos, v->wired_frames * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\nMemDynamic:\t");
                pos = vfs_virt_append_u64(buf, cap, pos, v->dynamic_wired_frames * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\nSwapTotal:\t");
                pos = vfs_virt_append_u64(buf, cap, pos, v->swap_total_pages * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\nSwapFree:\t");
                uint64_t swap_free = v->swap_total_pages >= v->swap_used_pages
                    ? (v->swap_total_pages - v->swap_used_pages) : 0U;
                pos = vfs_virt_append_u64(buf, cap, pos, swap_free * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\nMlocked:\t");
                pos = vfs_virt_append_u64(buf, cap, pos, v->mlocked_pages * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\nCached:\t");
                pos = vfs_virt_append_u64(buf, cap, pos, v->pcache_pages * 4U);
                pos = vfs_virt_append_str(buf, cap, pos, " kB\n");
            }
        }
        return pos;
    }
    if (special == VFS_VIRT_PROC_SERVICES) {
        struct vfs_control_plane_status cp;

        vfs_zero_bytes(&cp, sizeof(cp));
        if (io != NULL && io->query_control_plane != NULL) {
            (void)io->query_control_plane(io->context, &cp);
        }
        pos = vfs_virt_append_str(buf, cap, pos, "ds ");
        pos = vfs_virt_append_str(buf, cap, pos, cp.ds_online ? "online\n" : "offline\n");
        pos = vfs_virt_append_str(buf, cap, pos, "sched ");
        if (cp.sched_online) {
            pos = vfs_virt_append_str(buf, cap, pos, "online endpoint=");
            pos = vfs_virt_append_hex32(buf, cap, pos, cp.sched_endpoint);
            pos = vfs_virt_append_str(buf, cap, pos, " load_samples=");
            pos = vfs_virt_append_u64(buf, cap, pos, cp.sched_load_samples);
            pos = vfs_virt_append_str(buf, cap, pos, " load_runnable=");
            pos = vfs_virt_append_u64(buf, cap, pos, cp.sched_load_runnable);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, "offline\n");
        }
        pos = vfs_virt_append_str(buf, cap, pos, "rs ");
        if (cp.rs_online) {
            pos = vfs_virt_append_str(buf, cap, pos, "online endpoint=");
            pos = vfs_virt_append_hex32(buf, cap, pos, cp.rs_endpoint);
            pos = vfs_virt_append_str(buf, cap, pos, " managed=");
            pos = vfs_virt_append_u64(buf, cap, pos, cp.rs_managed_count);
            pos = vfs_virt_append_str(buf, cap, pos, "\n");
            if (cp.rs_services != NULL) {
                for (uint32_t i = 0; i < cp.rs_service_count; ++i) {
                    const struct rs_service_info *si = &cp.rs_services[i];
                    const char *st_name = "unknown";
                    size_t llen = si->label_length;

                    if (llen == 0 || llen > RS_LABEL_MAX_LENGTH) {
                        continue;
                    }
                    switch (si->state) {
                    case RS_STATE_STARTING: st_name = "starting"; break;
                    case RS_STATE_RUNNING: st_name = "running"; break;
                    case RS_STATE_RESTARTING: st_name = "restarting"; break;
                    case RS_STATE_STOPPED: st_name = "stopped"; break;
                    case RS_STATE_FAILED: st_name = "failed"; break;
                    case RS_STATE_UPDATING: st_name = "updating"; break;
                    default: break;
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, "service ");
                    for (size_t k = 0; k < llen && pos < cap; ++k) {
                        buf[pos++] = si->label[k];
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, " state=");
                    pos = vfs_virt_append_str(buf, cap, pos, st_name);
                    pos = vfs_virt_append_str(buf, cap, pos, " endpoint=");
                    pos = vfs_virt_append_hex32(buf, cap, pos, si->endpoint);
                    pos = vfs_virt_append_str(buf, cap, pos, " instance=");
                    pos = vfs_virt_append_u64(buf, cap, pos, si->instance_id);
                    pos = vfs_virt_append_str(buf, cap, pos, " restarts=");
                    pos = vfs_virt_append_u64(buf, cap, pos, si->restart_count);
                    pos = vfs_virt_append_str(buf, cap, pos, "/");
                    pos = vfs_virt_append_u64(buf, cap, pos, si->max_restarts);
                    if (si->update_count > 0U) {
                        pos = vfs_virt_append_str(buf, cap, pos, " updates=");
                        pos = vfs_virt_append_u64(buf, cap, pos, si->update_count);
                    }
                    pos = vfs_virt_append_str(buf, cap, pos, "\n");
                }
            }
        } else {
            pos = vfs_virt_append_str(buf, cap, pos, "offline\n");
        }
        return pos;
    }
    if (special == VFS_VIRT_PROC_STAT) {
        return format_proc_stat(io, buf, cap);
    }
    if (special == VFS_VIRT_PROC_VMSTAT) {
        return format_proc_vmstat(io, buf, cap);
    }
    if (special == VFS_VIRT_PROC_PERF_STAT) {
        return format_proc_perf_stat(state, io, buf, cap);
    }
    if (
        special == VFS_VIRT_PROC_NET_DEV
        || special == VFS_VIRT_PROC_NET_TCP
        || special == VFS_VIRT_PROC_NET_UDP
        || special == VFS_VIRT_PROC_NET_ARP
        || special == VFS_VIRT_PROC_NET_ROUTE
        || special == VFS_VIRT_PROC_NET_FW
        || special == VFS_VIRT_PROC_NET_CONNTRACK
        || special == VFS_VIRT_PROC_NET_WG
        || special == VFS_VIRT_PROC_NET_NETNS
        || special == VFS_VIRT_PROC_NET_NAT
        || special == VFS_VIRT_PROC_NET_BRIDGE
        || special == VFS_VIRT_PROC_NET_ROUTE6
    ) {
        uint8_t caller_net = caller_slot < VFS_PROCESS_CAPACITY
            ? state->container[caller_slot].net_ns : 0U;

        return vfs_proc_net_format(special, caller_net, io, buf, cap);
    }
    return 0;
}


static size_t format_perf_sample_batch(
    const struct vfs_state *state,
    const struct perf_sample_batch *batch,
    char *buf,
    size_t cap
)
{
    size_t pos = 0U;
    uint32_t cnt = batch->count <= PERF_DRAIN_MAX
        ? batch->count : PERF_DRAIN_MAX;

    for (uint32_t i = 0U; i < cnt; ++i) {
        const struct perf_sample *s = &batch->samples[i];
        size_t row_start = pos;
        uint64_t pid = 0U;
        const char *mode_s = "K";

        if (s->endpoint != ENDPOINT_NONE) {
            const struct vfs_process_record *pr =
                vfs_virt_lookup_live_proc_by_endpoint(state, s->endpoint, NULL);

            if (pr != NULL) {
                pid = pr->semantic_pid;
            }
        }
        if ((s->flags & PERF_SAMPLE_USER) != 0U) {
            mode_s = "U";
        } else if ((s->flags & PERF_SAMPLE_IDLE) != 0U) {
            mode_s = "I";
        }
        pos = vfs_virt_append_u64(buf, cap, pos, s->seq);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, s->timestamp_ns);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, pid);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_hex32(buf, cap, pos, s->endpoint);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, s->hart_id);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_u64(buf, cap, pos, s->thread_slot);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_str(buf, cap, pos, mode_s);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_hex64(buf, cap, pos, s->pc);
        pos = vfs_virt_append_str(buf, cap, pos, " ");
        pos = vfs_virt_append_hex64(buf, cap, pos, s->ra);
        if (pos >= cap) {
            pos = row_start;
            break;
        }
        buf[pos++] = '\n';
    }
    return pos;
}

enum vfs_core_error vfs_proc_sys_handle_perf_samples_read(
    const struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    enum vfs_result result = VFS_RESULT_OK;

    if (
        state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
    ) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (vfs_validate_application_range(
            request, io, GRANT_PERMISSION_WRITE, &result
        ) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    if (request->count == 0U || (open_file->virt_flags & VFS_VIRT_FLAG_EOF) != 0U) {
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        action->transferred_count = 0U;
        action->position = open_file->position;
        return VFS_CORE_OK;
    }
    if (vfs_perf_pending_owner != open_file) {
        vfs_perf_pending_owner = open_file;
        vfs_perf_pending_pos = 0U;
        vfs_perf_pending_len = 0U;
        vfs_perf_pending_batches = 0U;
        vfs_perf_pending_final = false;
    }
    if (vfs_perf_pending_pos >= vfs_perf_pending_len) {
        const uint32_t max_batches =
            (PERF_SAMPLE_RING_CAPACITY / PERF_DRAIN_MAX) + 1U;

        if (vfs_perf_pending_final || vfs_perf_pending_batches >= max_batches) {
            open_file->virt_flags |= VFS_VIRT_FLAG_EOF;
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            action->position = open_file->position;
            return VFS_CORE_OK;
        }
        bool ok = false;

        vfs_zero_bytes(&vfs_net_snap_scratch.perf_batch, sizeof(vfs_net_snap_scratch.perf_batch));
        if (io != NULL && io->drain_perf_samples != NULL) {
            ok = io->drain_perf_samples(
                io->context, PERF_DRAIN_MAX, &vfs_net_snap_scratch.perf_batch
            );
        }
        if (!ok || vfs_net_snap_scratch.perf_batch.count == 0U) {
            vfs_perf_pending_final = true;
            open_file->virt_flags |= VFS_VIRT_FLAG_EOF;
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            action->position = open_file->position;
            return VFS_CORE_OK;
        }
        vfs_perf_pending_len = format_perf_sample_batch(
            state, &vfs_net_snap_scratch.perf_batch,
            vfs_perf_pending_buf, sizeof(vfs_perf_pending_buf)
        );
        vfs_perf_pending_pos = 0U;
        ++vfs_perf_pending_batches;
        vfs_perf_pending_final = (vfs_net_snap_scratch.perf_batch.remaining == 0U);
        if (vfs_perf_pending_len == 0U) {
            open_file->virt_flags |= VFS_VIRT_FLAG_EOF;
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            action->position = open_file->position;
            return VFS_CORE_OK;
        }
    }

    size_t avail = vfs_perf_pending_len - vfs_perf_pending_pos;
    size_t copied = (size_t)request->count < avail ? (size_t)request->count : avail;

    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    enum vfs_client_result cr = io->client_copy(
        io->context,
        VFS_CLIENT_TO_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        (uint8_t *)(vfs_perf_pending_buf + vfs_perf_pending_pos),
        copied
    );

    if (cr == VFS_CLIENT_INVARIANT) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    vfs_perf_pending_pos += copied;
    open_file->position += (uint64_t)copied;
    if (vfs_perf_pending_pos >= vfs_perf_pending_len && vfs_perf_pending_final) {
        open_file->virt_flags |= VFS_VIRT_FLAG_EOF;
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = (uint64_t)copied;
    action->position = open_file->position;
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_proc_sys_handle_perf_ctl_write(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    enum vfs_result result = VFS_RESULT_OK;
    char cmd_buf[256];
    uint64_t target_pid = 0U;

    if (
        state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
    ) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(cmd_buf)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    enum vfs_client_result cr = io->client_copy(
        io->context, VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)cmd_buf, (size_t)request->count
    );

    if (cr == VFS_CLIENT_INVARIANT) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    if (!vfs_perf_ctl_parse(cmd_buf, (size_t)request->count, &vfs_net_snap_scratch.perf_ctl, &target_pid)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (
        vfs_net_snap_scratch.perf_ctl.op == PERF_CTL_INJECT_FAULT
        && (state->container[process_slot].pid_ns != 0U
            || state->container[process_slot].net_ns != 0U
            || state->container[process_slot].mnt_ns != 0U)
    ) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (vfs_net_snap_scratch.perf_ctl.op == PERF_CTL_START && target_pid != 0U) {
        endpoint_t target_ep = ENDPOINT_NONE;

        if (!vfs_virt_find_process_by_pid(state, process_slot, target_pid, &target_ep)) {
            vfs_prepare_result(request, VFS_RESULT_NOT_FOUND, action);
            return VFS_CORE_OK;
        }
        vfs_net_snap_scratch.perf_ctl.target_endpoint = target_ep;
    }
    if (io->perf_control == NULL) {
        vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
        return VFS_CORE_OK;
    }
    enum vfs_result pr = io->perf_control(io->context, &vfs_net_snap_scratch.perf_ctl);

    if (pr == VFS_RESULT_OK && vfs_net_snap_scratch.perf_ctl.op == PERF_CTL_RESET) {
        if (vfs_perf_owner_is_active(state)) {
            if (vfs_perf_pending_pos > 0U && vfs_perf_pending_pos < vfs_perf_pending_len) {
                vfs_perf_pending_owner->virt_flags |= VFS_VIRT_FLAG_EOF;
                vfs_perf_pending_final = true;
            } else {
                vfs_perf_pending_batches = 0U;
                vfs_perf_pending_final = false;
            }
            vfs_perf_pending_pos = 0U;
            vfs_perf_pending_len = 0U;
        } else {
            vfs_perf_pending_owner = NULL;
            vfs_perf_pending_pos = 0U;
            vfs_perf_pending_len = 0U;
            vfs_perf_pending_batches = 0U;
            vfs_perf_pending_final = false;
        }
    }
    vfs_prepare_result(request, pr, action);
    if (pr == VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_proc_sys_handle_aslr_write(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    enum vfs_result result = VFS_RESULT_OK;
    char buf[64];
    size_t start = 0U;
    size_t end;
    uint32_t mode;
    uint32_t out_mode = 0U;

    if (state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
        return VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(buf)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result)
        != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    enum vfs_client_result cr = io->client_copy(
        io->context, VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)buf, request->count
    );

    if (cr == VFS_CLIENT_INVARIANT) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (cr != VFS_CLIENT_OK) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    end = request->count;
    while (start < end && (buf[start] == ' ' || buf[start] == '\t'
                           || buf[start] == '\r' || buf[start] == '\n')) {
        ++start;
    }
    while (end > start && (buf[end - 1U] == ' ' || buf[end - 1U] == '\t'
                           || buf[end - 1U] == '\r' || buf[end - 1U] == '\n')) {
        --end;
    }
    if (end - start != 1U || buf[start] < '0' || buf[start] > '2') {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    mode = (uint32_t)(buf[start] - '0');
    if (io->vm_aslr_ctl == NULL) {
        vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
        return VFS_CORE_OK;
    }
    result = io->vm_aslr_ctl(io->context, VM_ASLR_CTL_SET, mode, &out_mode);
    vfs_prepare_result(request, result, action);
    if (result == VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_proc_sys_handle_vm_reclaim_write(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    char buf[32];
    enum vfs_result result = VFS_RESULT_OK;
    size_t start = 0U;
    size_t end = 0U;
    uint64_t val = 0U;
    uint32_t out_val = 0U;

    if (state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
        return VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(buf)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result)
        != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    enum vfs_client_result cr = io->client_copy(
        io->context, VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)buf, request->count
    );
    if (cr == VFS_CLIENT_INVARIANT) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (cr != VFS_CLIENT_OK) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    end = request->count;
    while (start < end && (buf[start] == ' ' || buf[start] == '\t'
                           || buf[start] == '\r' || buf[start] == '\n')) {
        ++start;
    }
    while (end > start && (buf[end - 1U] == ' ' || buf[end - 1U] == '\t'
                           || buf[end - 1U] == '\r' || buf[end - 1U] == '\n')) {
        --end;
    }
    if (start >= end) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    for (size_t i = start; i < end; ++i) {
        if (buf[i] < '0' || buf[i] > '9') {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        val = val * 10U + (uint64_t)(buf[i] - '0');
        if (val > 65535U) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
    }
    if (io->vm_swap_ctl == NULL) {
        vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
        return VFS_CORE_OK;
    }
    result = io->vm_swap_ctl(io->context, VM_SWAP_CTL_SET_LIMIT, NULL, (uint32_t)val, &out_val);
    vfs_prepare_result(request, result, action);
    if (result == VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_proc_sys_handle_vm_drop_caches_write(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    char buf[16];
    enum vfs_result result = VFS_RESULT_OK;
    size_t start = 0U;
    size_t end = 0U;

    if (state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
        return VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(buf)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result)
        != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    enum vfs_client_result cr = io->client_copy(
        io->context, VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, (uint8_t *)buf, request->count
    );
    if (cr == VFS_CLIENT_INVARIANT) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (cr != VFS_CLIENT_OK) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    end = request->count;
    while (start < end && (buf[start] == ' ' || buf[start] == '\t'
                           || buf[start] == '\r' || buf[start] == '\n')) {
        ++start;
    }
    while (end > start && (buf[end - 1U] == ' ' || buf[end - 1U] == '\t'
                           || buf[end - 1U] == '\r' || buf[end - 1U] == '\n')) {
        --end;
    }
    if (end != start + 1U || buf[start] < '0' || buf[start] > '3') {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (buf[start] != '0') {
        vfs_pcache_drop_clean(state, io);
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = request->count;
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_proc_sys_handle_rng_driver_read(
    const struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    enum vfs_result result = VFS_RESULT_OK;
    uint32_t need = 0U;
    uint8_t out[4];

    if (
        state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
        || state->container[process_slot].pid_ns != 0U
        || state->container[process_slot].net_ns != 0U
        || state->container[process_slot].mnt_ns != 0U
        || io == NULL
        || io->rng_driver_op == NULL
        || io->client_copy == NULL
    ) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (request->count < sizeof(out)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_WRITE, &result) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    if (!io->rng_driver_op(
            io->context, VFS_RNG_DRV_NEED, request->source, NULL, 0U, &need
        )) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    out[0] = (uint8_t)need;
    out[1] = (uint8_t)(need >> 8);
    out[2] = (uint8_t)(need >> 16);
    out[3] = (uint8_t)(need >> 24);
    enum vfs_client_result cr = io->client_copy(
        io->context, VFS_CLIENT_TO_APPLICATION,
        request->source, request->grant, request->grant_offset, out, sizeof(out)
    );
    if (cr == VFS_CLIENT_INVARIANT) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = sizeof(out);
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_proc_sys_handle_rng_driver_write(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    enum vfs_result result = VFS_RESULT_OK;
    uint8_t entropy[PLATFORM_ENTROPY_MAX_BYTES];

    if (
        state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
        || state->container[process_slot].pid_ns != 0U
        || state->container[process_slot].net_ns != 0U
        || state->container[process_slot].mnt_ns != 0U
        || io == NULL
        || io->rng_driver_op == NULL
        || io->client_copy == NULL
    ) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(entropy)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    enum vfs_client_result cr = io->client_copy(
        io->context, VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, entropy, (size_t)request->count
    );
    if (cr == VFS_CLIENT_INVARIANT) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    bool fed = io->rng_driver_op(
        io->context, VFS_RNG_DRV_FEED, request->source, entropy, (size_t)request->count, NULL
    );
    {
        volatile uint8_t *w = entropy;
        for (size_t i = 0U; i < sizeof(entropy); ++i) {
            w[i] = 0U;
        }
    }
    if (!fed) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = request->count;
    return VFS_CORE_OK;
}

static bool svc_ctl_cmd_eq(const uint8_t *buf, size_t len, const char *lit)
{
    size_t i = 0U;

    while (lit[i] != '\0') {
        if (i >= len || buf[i] != (uint8_t)lit[i]) {
            return false;
        }
        ++i;
    }
    return i == len;
}

enum vfs_core_error vfs_proc_sys_handle_service_ctl_write(
    const struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    enum vfs_result result = VFS_RESULT_OK;
    uint8_t cmd[64];
    size_t len;
    uint32_t target = 0U;

    if (
        state->processes[process_slot].euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
        || state->container[process_slot].pid_ns != 0U
        || state->container[process_slot].mnt_ns != 0U
        || state->container[process_slot].net_ns != 0U
        || io == NULL
        || io->client_copy == NULL
        || io->service_ctl == NULL
    ) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (request->count == 0U || request->count > sizeof(cmd)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (
        vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result)
            != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    {
        enum vfs_client_result cr = io->client_copy(
            io->context, VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset, cmd, (size_t)request->count
        );

        if (cr == VFS_CLIENT_INVARIANT) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (cr == VFS_CLIENT_REJECTED) {
            vfs_prepare_result(request, VFS_RESULT_GRANT, action);
            return VFS_CORE_OK;
        }
    }
    len = (size_t)request->count;
    while (len > 0U && (cmd[len - 1U] == '\n' || cmd[len - 1U] == '\r' || cmd[len - 1U] == ' ')) {
        --len;
    }
    if (svc_ctl_cmd_eq(cmd, len, "crash blk")) {
        target = VFS_SVC_CTL_CRASH_BLK;
    } else if (svc_ctl_cmd_eq(cmd, len, "crash tty")) {
        target = VFS_SVC_CTL_CRASH_TTY;
    } else if (svc_ctl_cmd_eq(cmd, len, "crash mfs")) {
        target = VFS_SVC_CTL_CRASH_MFS;
    } else if (svc_ctl_cmd_eq(cmd, len, "crash net")) {
        target = VFS_SVC_CTL_CRASH_NET;
    } else if (svc_ctl_cmd_eq(cmd, len, "crash sched")) {
        target = VFS_SVC_CTL_CRASH_SCHED;
    } else {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    result = io->service_ctl(io->context, target);
    vfs_prepare_result(request, result, action);
    if (result == VFS_RESULT_OK) {
        action->transferred_count = request->count;
    }
    return VFS_CORE_OK;
}
