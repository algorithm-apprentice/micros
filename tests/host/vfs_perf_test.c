#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/perf/perf_core.h"
#include "micros/perf.h"
#include "micros/syscall_abi.h"
#include "micros/vfs.h"
#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_internal.h"
#include "tests/host/vfs_core_test_fixture.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

struct vfs_perf_harness {
    struct vfs_core_test_context vfs;
    struct micros_perf_state perf;
    struct micros_kernel_objects objs;
    struct micros_vm_stats_snapshot vm_stats;
    struct micros_vfs_io io;
    uint32_t drain_calls;
};

static struct vfs_perf_harness *g_perf_h;

static bool h_query_perf(void *ctx, struct micros_perf_snapshot *out)
{
    (void)ctx;
    return micros_perf_snapshot(&g_perf_h->perf, &g_perf_h->objs, UINT64_C(50000), out);
}

static enum micros_vfs_result h_perf_ctl(void *ctx, const struct micros_perf_control_req *req)
{
    (void)ctx;
    return micros_perf_control(&g_perf_h->perf, req)
        ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_MALFORMED;
}

static bool h_drain_perf(void *ctx, uint32_t max_s, struct micros_perf_sample_batch *out)
{
    (void)ctx;
    ++g_perf_h->drain_calls;
    if (!micros_perf_drain_peek(&g_perf_h->perf, max_s, out)) {
        return false;
    }
    if (out->count > 0U && !micros_perf_drain_commit(&g_perf_h->perf, out->count)) {
        return false;
    }
    return true;
}

static bool h_query_vm(void *ctx, struct micros_vm_stats_snapshot *out)
{
    (void)ctx;
    *out = g_perf_h->vm_stats;
    return true;
}

static bool init_harness(struct vfs_perf_harness *h)
{
    memset(h, 0, sizeof(*h));
    g_perf_h = h;
    CHECK(vfs_core_test_initialize_full(&h->vfs));
    h->io = h->vfs.fixture.io;
    h->io.query_perf_snapshot = h_query_perf;
    h->io.perf_control = h_perf_ctl;
    h->io.drain_perf_samples = h_drain_perf;
    h->io.query_vm_stats = h_query_vm;

    for (size_t i = 0U; i < 4U; ++i) {
        h->objs.harts[i].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
        h->objs.harts[i].hardware_id = i;
    }
    h->objs.threads[0].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    h->objs.threads[0].runtime_flags = 0U;
    h->objs.threads[1].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    h->objs.threads[1].runtime_flags = MICROS_THREAD_RTS_IPC_RECEIVE;

    micros_perf_initialize(&h->perf, UINT64_C(10000));
    micros_perf_record_syscall(&h->perf, 0U, MICROS_SYSCALL_ABI_CALL);
    micros_perf_record_syscall(&h->perf, 1U, MICROS_SYSCALL_ABI_VM_DYNAMIC);
    micros_perf_record_context_switch(&h->perf, 0U);
    micros_perf_record_page_fault(&h->perf, 2U);
    micros_perf_record_tlb_shootdown(&h->perf, 3U);
    micros_perf_record_ext_irq(&h->perf, 0U);
    micros_perf_record_soft_irq(&h->perf, 1U);
    micros_perf_record_timer_tick(&h->perf, 0U, 0U, 20000U, 0x40001000U, 0x40002000U, h->vfs.application_endpoint, 0U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&h->perf, 1U, 1U, 20100U, 0x80200000U, 0U, MICROS_ENDPOINT_NONE, 0U, MICROS_PERF_SAMPLE_IDLE);

    h->vm_stats.version = MICROS_VM_STATS_VERSION;
    h->vm_stats.size = MICROS_VM_STATS_SNAPSHOT_SIZE;
    h->vm_stats.total_frames = 4096U;
    h->vm_stats.free_frames = 3000U;
    h->vm_stats.wired_frames = 900U;
    h->vm_stats.dynamic_wired_frames = 180U;
    h->vm_stats.dynamic_table_frames = 16U;
    h->vm_stats.active_regions = 12U;
    h->vm_stats.resident_dynamic_pages = 180U;
    h->vm_stats.shared_objects = 3U;
    h->vm_stats.shared_object_pages = 8U;
    h->vm_stats.mmap_calls = 44U;
    h->vm_stats.munmap_calls = 19U;
    h->vm_stats.mprotect_calls = 7U;
    h->vm_stats.page_faults = 123U;
    h->vm_stats.demand_zero_pages = 95U;
    h->vm_stats.cow_splits = 14U;
    h->vm_stats.cow_promotions = 5U;
    h->vm_stats.file_fault_pages = 6U;
    h->vm_stats.shared_fault_pages = 3U;
    h->vm_stats.fault_kills = 1U;
    return true;
}

static bool vfs_dispatch(
    struct vfs_perf_harness *h,
    const struct micros_vfs_request *req,
    struct micros_vfs_result_action *act
)
{
    return micros_vfs_handle_request(&h->vfs.state, req, &h->io, act)
        == MICROS_VFS_CORE_OK;
}

static bool add_grant(
    struct vfs_perf_harness *h,
    micros_endpoint_t ep,
    const void *data,
    size_t len,
    uint32_t perm,
    micros_grant_t *out
)
{
    micros_grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, ep, perm, (const uint8_t *)data, len
    );

    CHECK(g != MICROS_GRANT_NONE);
    *out = g;
    return true;
}

static bool dispatch_path_req(
    struct vfs_perf_harness *h,
    micros_endpoint_t ep,
    uint32_t msg_type,
    const char *path,
    uint32_t open_flags,
    uint32_t mode,
    struct micros_vfs_result_action *act
)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, msg_type);
    micros_grant_t g = MICROS_GRANT_NONE;
    size_t plen = strlen(path) + 1U;

    CHECK(add_grant(h, ep, path, plen, MICROS_GRANT_PERMISSION_READ, &g));
    req.source = ep;
    req.grant = g;
    req.path_length = (uint32_t)plen;
    req.open_flags = open_flags;
    req.mode = mode;
    CHECK(vfs_dispatch(h, &req, act));
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return true;
}

static bool read_proc_chunks(
    struct vfs_perf_harness *h,
    micros_endpoint_t ep,
    const char *path,
    size_t chunk_size,
    char *out,
    size_t cap,
    size_t *len_out
)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;

    CHECK(dispatch_path_req(h, ep, MICROS_VFS_MESSAGE_OPEN, path, MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    uint32_t fd = act.descriptor;
    size_t off = 0U;

    for (;;) {
        micros_grant_t g = MICROS_GRANT_NONE;

        CHECK(add_grant(h, ep, NULL, chunk_size, MICROS_GRANT_PERMISSION_WRITE, &g));
        req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_READ);
        req.source = ep;
        req.descriptor = fd;
        req.grant = g;
        req.count = (uint32_t)chunk_size;
        CHECK(vfs_dispatch(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
        if (act.transferred_count > 0U) {
            uint8_t *buf = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);

            CHECK(buf != NULL && off + (size_t)act.transferred_count < cap);
            memcpy(out + off, buf, (size_t)act.transferred_count);
            off += (size_t)act.transferred_count;
        }
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
        if (act.transferred_count == 0U) {
            break;
        }
    }
    out[off] = '\0';
    if (len_out != NULL) {
        *len_out = off;
    }
    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = ep;
    req.descriptor = fd;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool write_ctl(
    struct vfs_perf_harness *h,
    micros_endpoint_t ep,
    const char *cmd,
    enum micros_vfs_result expect_res
)
{
    struct micros_vfs_request req;
    struct micros_vfs_result_action act;
    micros_grant_t g = MICROS_GRANT_NONE;
    size_t len = strlen(cmd);

    CHECK(dispatch_path_req(h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/perf/ctl", MICROS_VFS_OPEN_WRITE, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    uint32_t fd = act.descriptor;

    CHECK(add_grant(h, ep, cmd, len, MICROS_GRANT_PERMISSION_READ, &g));
    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_WRITE);
    req.source = ep;
    req.descriptor = fd;
    req.grant = g;
    req.count = (uint32_t)len;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == expect_res);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));

    req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = ep;
    req.descriptor = fd;
    CHECK(vfs_dispatch(h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool test_perf_ctl_parser(void)
{
    struct micros_perf_control_req req;
    uint64_t pid = 0U;

    CHECK(vfs_perf_ctl_parse("start\n", 6U, &req, &pid));
    CHECK(req.op == MICROS_PERF_CTL_START && req.period_ticks == 1U
          && req.flags == (MICROS_PERF_SAMPLE_USER | MICROS_PERF_SAMPLE_KERNEL)
          && pid == 0U);

    CHECK(vfs_perf_ctl_parse("start period=10 pid=42 mode=user,idle\n", 38U, &req, &pid));
    CHECK(req.op == MICROS_PERF_CTL_START && req.period_ticks == 10U
          && req.flags == (MICROS_PERF_SAMPLE_USER | MICROS_PERF_SAMPLE_IDLE)
          && pid == 42U);

    CHECK(vfs_perf_ctl_parse("start mode=all\n", 15U, &req, &pid));
    CHECK(req.flags == MICROS_PERF_SAMPLE_ALL_MASK);

    CHECK(vfs_perf_ctl_parse("stop\n", 5U, &req, &pid) && req.op == MICROS_PERF_CTL_STOP);
    CHECK(vfs_perf_ctl_parse("reset\n", 6U, &req, &pid) && req.op == MICROS_PERF_CTL_RESET);

    /* Reject malformed inputs */
    CHECK(!vfs_perf_ctl_parse("", 0U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("   \n", 4U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("stop extra\n", 11U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("reset extra\n", 12U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("start period=0\n", 15U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("start period=1001\n", 18U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("start period=2 period=3\n", 24U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("start mode=user,\n", 17U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("start mode=bogus\n", 17U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("start unknown=1\n", 16U, &req, &pid));
    CHECK(!vfs_perf_ctl_parse("start\x01\n", 7U, &req, &pid));
    return true;
}

static bool test_proc_telemetry_security_and_streaming(void)
{
    static struct vfs_perf_harness h;
    struct micros_vfs_result_action act;
    struct micros_vfs_request req;
    char text[8192];
    size_t len = 0U;
    micros_endpoint_t root_ep;
    micros_endpoint_t user_ep = (micros_endpoint_t)((1U << MICROS_ENDPOINT_SLOT_BITS) | 12U);
    enum micros_vfs_trusted_result trusted = MICROS_VFS_TRUSTED_OK;

    CHECK(init_harness(&h));
    root_ep = h.vfs.application_endpoint;
    CHECK(micros_vfs_attach_console(&h.vfs.state, user_ep, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);

    size_t root_slot = 0U;
    size_t user_slot = 0U;

    for (size_t i = 0U; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
        if (h.vfs.state.processes[i].endpoint == root_ep) {
            root_slot = i;
            h.vfs.state.processes[i].semantic_pid = 10U;
        }
        if (h.vfs.state.processes[i].endpoint == user_ep) {
            user_slot = i;
            h.vfs.state.processes[i].semantic_pid = 20U;
            h.vfs.state.processes[i].ruid = 1000U;
            h.vfs.state.processes[i].euid = 1000U;
        }
    }

    /* 1. Public telemetry readable by unprivileged user */
    CHECK(read_proc_chunks(&h, user_ep, "/proc/stat", 512U, text, sizeof(text), &len));
    CHECK(strstr(text, "cpu  1 0 0 1 0 1 1\n") != NULL);
    CHECK(strstr(text, "cpu0 1 0 0 0 0 1 0\n") != NULL);
    CHECK(strstr(text, "cpu3 ") != NULL);
    CHECK(strstr(text, "intr 4 2 1 1\n") != NULL);
    CHECK(strstr(text, "ctxt 1\n") != NULL);
    CHECK(strstr(text, "syscalls 2\n") != NULL);
    CHECK(strstr(text, "page_faults 1\n") != NULL);
    CHECK(strstr(text, "tlb_shootdowns 1\n") != NULL);

    CHECK(read_proc_chunks(&h, user_ep, "/proc/vmstat", 512U, text, sizeof(text), &len));
    CHECK(strstr(text, "nr_total_pages 4096\n") != NULL);
    CHECK(strstr(text, "nr_free_pages 3000\n") != NULL);
    CHECK(strstr(text, "pgfault 123\n") != NULL);
    CHECK(strstr(text, "pgalloc_zero 95\n") != NULL);
    CHECK(strstr(text, "pgcow_split 14\n") != NULL);
    CHECK(strstr(text, "vm_mmap 44\n") != NULL);

    CHECK(read_proc_chunks(&h, user_ep, "/proc/meminfo", 512U, text, sizeof(text), &len));
    CHECK(strstr(text, "VfsVnodesTotal:") != NULL);
    CHECK(strstr(text, "MemTotal:\t16384 kB\n") != NULL);
    CHECK(strstr(text, "MemFree:\t12000 kB\n") != NULL);

    CHECK(read_proc_chunks(&h, user_ep, "/proc/perf/stat", 512U, text, sizeof(text), &len));
    CHECK(strstr(text, "sampler enabled=0") != NULL);
    CHECK(strstr(text, "syscall 3 call 1\n") != NULL);
    CHECK(strstr(text, "syscall 19 vm_dynamic 1\n") != NULL);

    /* 2. Security: non-root denied on /proc/perf/ctl and /proc/perf/samples */
    CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/perf/ctl", MICROS_VFS_OPEN_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/perf/samples", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/perf/ctl", 0U, MICROS_VFS_W_OK, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(dispatch_path_req(&h, user_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/perf/samples", 0U, MICROS_VFS_R_OK, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/perf/ctl", 0U, MICROS_VFS_W_OK, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/perf/samples", 0U, MICROS_VFS_R_OK, &act)
          && act.result == MICROS_VFS_RESULT_OK);

    /* Root opens /proc/perf/samples, drops euid -> read must fail with EPERM */
    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/perf/samples", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    uint32_t sfd = act.descriptor;
    h.vfs.state.processes[root_slot].euid = 1000U;
    micros_grant_t g = MICROS_GRANT_NONE;

    CHECK(add_grant(&h, root_ep, NULL, 128U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_READ);
    req.source = root_ep;
    req.descriptor = sfd;
    req.grant = g;
    req.count = 128U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_PERM);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
    h.vfs.state.processes[root_slot].euid = 0U;

    /* lseek on /proc/perf/samples returns ESPIPE (MICROS_VFS_RESULT_NOT_SEEKABLE) */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_LSEEK);
    req.source = root_ep;
    req.descriptor = sfd;
    req.command = MICROS_VFS_SEEK_SET;
    req.seek_offset = 0;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SEEKABLE);

    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = root_ep;
    req.descriptor = sfd;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);

    /* 3. PID resolution and control via /proc/perf/ctl */
    CHECK(write_ctl(&h, root_ep, "start pid=9999\n", MICROS_VFS_RESULT_NOT_FOUND));
    CHECK(write_ctl(&h, root_ep, "start period=1 pid=20 mode=user\n", MICROS_VFS_RESULT_OK));
    CHECK(h.perf.sampler_enabled == 1U && h.perf.sampler_target_endpoint == user_ep);
    CHECK(write_ctl(&h, root_ep, "start period=1 pid=0 mode=all\n", MICROS_VFS_RESULT_OK));
    CHECK(h.perf.sampler_target_endpoint == MICROS_ENDPOINT_ANY);

    /* Record 50 samples (> MICROS_PERF_DRAIN_MAX=32) across 4 harts */
    for (uint32_t i = 0U; i < 50U; ++i) {
        micros_perf_record_timer_tick(
            &h.perf, i % 4U, i % 4U, 30000U + i * 100U,
            UINT64_C(0x40001000) + i * 4U,
            UINT64_C(0x40002000) + i * 4U,
            (i % 2U == 0U) ? root_ep : user_ep,
            (uint8_t)(i % 4U),
            MICROS_PERF_SAMPLE_USER
        );
    }

    /* stat("/proc/perf/samples") must NOT drain any sample */
    uint32_t drains_before = h.drain_calls;

    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_STAT, "/proc/perf/samples", 0U, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 0U);
    CHECK(h.drain_calls == drains_before && h.perf.ring_count == 50U);

    /* Streaming drain using tiny 37-byte read chunks -> ALL 50 lines intact, zero loss! */
    CHECK(read_proc_chunks(&h, root_ep, "/proc/perf/samples", 37U, text, sizeof(text), &len));
    CHECK(h.perf.ring_count == 0U);
    size_t lines = 0U;

    for (size_t i = 0U; i < len; ++i) {
        if (text[i] == '\n') {
            ++lines;
        }
    }
    CHECK(lines == 50U);
    CHECK(strstr(text, "1 2000000 10 ") != NULL);
    CHECK(strstr(text, "50 2490000 20 ") != NULL);
    CHECK(strstr(text, "0x0000000040001000 0x0000000040002000\n") != NULL);

    /* Second read on empty ring returns 0 bytes cleanly */
    CHECK(read_proc_chunks(&h, root_ep, "/proc/perf/samples", 256U, text, sizeof(text), &len));
    CHECK(len == 0U);

    /* Review regression (Finding #4): single-active-open EBUSY & mid-line RESET -> clean EOF */
    micros_perf_record_timer_tick(&h.perf, 0U, 0U, 40000U, 0x40001000U, 0x40002000U, root_ep, 0U, MICROS_PERF_SAMPLE_USER);
    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/perf/samples", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    uint32_t sfd1 = act.descriptor;

    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/perf/samples", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_BUSY);

    /* Read 10 bytes mid-line, issue reset via /proc/perf/ctl -> next read returns 0 (EOF) */
    CHECK(add_grant(&h, root_ep, NULL, 10U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_READ);
    req.source = root_ep;
    req.descriptor = sfd1;
    req.grant = g;
    req.count = 10U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 10U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    CHECK(write_ctl(&h, root_ep, "reset\n", MICROS_VFS_RESULT_OK));
    micros_perf_record_timer_tick(&h.perf, 0U, 0U, 41000U, 0x40001004U, 0x40002004U, root_ep, 0U, MICROS_PERF_SAMPLE_USER);

    CHECK(add_grant(&h, root_ep, NULL, 64U, MICROS_GRANT_PERMISSION_WRITE, &g));
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_READ);
    req.source = root_ep;
    req.descriptor = sfd1;
    req.grant = g;
    req.count = 64U;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 0U);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));

    /* Closing sfd1 releases single-open lock so next open succeeds and sees the post-reset sample */
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = root_ep;
    req.descriptor = sfd1;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(read_proc_chunks(&h, root_ep, "/proc/perf/samples", 256U, text, sizeof(text), &len));
    CHECK(strstr(text, "0x0000000040001004") != NULL);

    /* Review regression (Finding #5): R_OK denied on ctl even for root; faccessat denied via inherited dirfd in chroot */
    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/perf/ctl", 0U, MICROS_VFS_R_OK, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_ACCESS, "/proc/net/ctl", 0U, MICROS_VFS_R_OK, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);

    CHECK(dispatch_path_req(&h, root_ep, MICROS_VFS_MESSAGE_OPEN, "/proc/perf", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    uint32_t perf_dfd = act.descriptor;

    /* Chroot isolation: chrooted root cannot access /proc/perf/{ctl,samples} via path or inherited dirfd */
    uint16_t saved_root = h.vfs.state.processes[root_slot].root_vnode;

    h.vfs.state.processes[root_slot].root_vnode = 99U;
    CHECK(!vfs_virtual_path_is_selected(
        &h.vfs.state, root_slot, NULL, (const uint8_t *)"/proc/perf/ctl", 15U
    ));
    CHECK(!vfs_virtual_path_is_selected(
        &h.vfs.state, root_slot, NULL, (const uint8_t *)"/proc/perf/samples", 19U
    ));
    {
        micros_grant_t ag = MICROS_GRANT_NONE;

        CHECK(add_grant(&h, root_ep, "ctl", 4U, MICROS_GRANT_PERMISSION_READ, &ag));
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_ACCESS);
        req.source = root_ep;
        req.grant = ag;
        req.path_length = 4U;
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = perf_dfd;
        req.mode = MICROS_VFS_W_OK;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, ag));

        CHECK(add_grant(&h, root_ep, "samples", 8U, MICROS_GRANT_PERMISSION_READ, &ag));
        req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_ACCESS);
        req.source = root_ep;
        req.grant = ag;
        req.path_length = 8U;
        req.flags = MICROS_VFS_PATH_AT_DIRFD;
        req.dirfd = perf_dfd;
        req.mode = MICROS_VFS_R_OK;
        CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_ACCESS);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, ag));
    }
    h.vfs.state.processes[root_slot].root_vnode = saved_root;
    req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
    req.source = root_ep;
    req.descriptor = perf_dfd;
    CHECK(vfs_dispatch(&h, &req, &act) && act.result == MICROS_VFS_RESULT_OK);
    (void)user_slot;
    return true;
}

int main(void)
{
    if (!test_perf_ctl_parser() || !test_proc_telemetry_security_and_streaming()) {
        return 1;
    }
    printf("vfs_perf_test: ALL PASS\n");
    return 0;
}
