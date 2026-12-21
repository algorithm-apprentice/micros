#include "tests/host/pm_coordinator_test_internal.h"

#include "lib/spawn/spawn_request.h"
#include "micros/rs.h"
#include "servers/rs/rs_core.h"

#define SVC_TEST_PM_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(2))
#define SVC_TEST_VM_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(1))
#define SVC_TEST_TTY_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(3))
#define SVC_TEST_BLK_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(4))
#define SVC_TEST_VFS_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(5))
#define SVC_TEST_MFS_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(6))
#define SVC_TEST_NET_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(7))
#define SVC_TEST_SCHED_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(9))
#define SVC_TEST_RS_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(10))
#define SVC_TEST_INIT_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(12))
#define SVC_TEST_ADMIN_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(13))
#define SVC_TEST_USER_EP ((UINT32_C(1) << ENDPOINT_SLOT_BITS) | UINT32_C(14))

struct svc_grant_entry {
    bool active;
    grant_t id;
    endpoint_t target;
    uintptr_t address;
    size_t length;
};

struct svc_test_env {
    struct pm_table table;
    struct pm_coordinator coordinator;
    struct rs_state rs;
    struct rs_backend rs_backend;
    uint64_t next_tx;
    uint32_t next_gen;
    grant_t next_grant;
    struct svc_grant_entry grants[16];
    uint8_t caller_buf[1024];
    size_t caller_len;
    endpoint_t ds_web_endpoint;
    bool ds_web_published;
    endpoint_t ds_blk_endpoint;
    bool ds_blk_published;
    endpoint_t ds_tty_endpoint;
    bool ds_tty_published;
    endpoint_t ds_mfs_endpoint;
    bool ds_mfs_published;
    endpoint_t ds_net_endpoint;
    bool ds_net_published;
    endpoint_t ds_sched_endpoint;
    bool ds_sched_published;
    uint32_t vm_update_blk_calls;
    endpoint_t vm_last_blk_endpoint;
    uint32_t core_reincarnate_calls;
    uint32_t rs_shutdown_calls;
    uint32_t system_shutdown_calls;
    bool fail_next_vfs_prepare;
    bool fail_next_ds_publish;
    bool defer_next_kill;
    uint32_t vfs_sync_count;
    endpoint_t last_sync_ep;
    uint32_t last_sync_flags;
    uint64_t last_sync_pgid;
    uint64_t last_sync_sid;
    uint64_t now_mono_ns;
    uint64_t armed_deadline_ns;
    uint8_t lu_tx_buf[64];
    size_t lu_tx_len;
    uint8_t lu_rx_buf[64];
    size_t lu_rx_len;
    size_t hw_apply_calls;
    size_t hw_revoke_calls;
    endpoint_t last_hw_apply_ep;
    endpoint_t last_hw_revoke_ep;
    struct rs_hw_policy last_hw_policy;
    uint32_t sig_stage_calls;
    endpoint_t last_sig_ep;
    uint32_t last_sig_no;
    struct {
        uint64_t token;
        struct ipc_message msg;
    } replies[32];
    size_t reply_count;
};

static uint32_t rd_u32(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static uint64_t rd_u64(const uint8_t *b)
{
    return (uint64_t)rd_u32(b) | ((uint64_t)rd_u32(b + 4) << 32);
}

static void wr_u32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void wr_u64(uint8_t *b, uint64_t v)
{
    wr_u32(b, (uint32_t)v);
    wr_u32(b + 4, (uint32_t)(v >> 32));
}

static bool rs_copy_label_cb(
    void *ctx, endpoint_t caller, grant_t grant, uint8_t *dst, size_t len
)
{
    struct svc_test_env *env = ctx;
    (void)caller;
    for (size_t i = 0; i < 16; ++i) {
        if (env->grants[i].active && env->grants[i].id == grant && env->grants[i].length >= len) {
            memcpy(dst, (const void *)env->grants[i].address, len);
            return true;
        }
    }
    return false;
}

static bool rs_ds_pub_ep_cb(
    void *ctx, const char *key, size_t key_len, endpoint_t owner,
    endpoint_t value, bool replace_owner
)
{
    struct svc_test_env *env = ctx;
    (void)owner;
    (void)replace_owner;
    if (env->fail_next_ds_publish) {
        env->fail_next_ds_publish = false;
        return false;
    }
    if (key_len == 11 && memcmp(key, "service.web", 11) == 0) {
        env->ds_web_published = true;
        env->ds_web_endpoint = value;
    } else if (key_len == 11 && memcmp(key, "service.blk", 11) == 0) {
        env->ds_blk_published = true;
        env->ds_blk_endpoint = value;
    } else if (key_len == 11 && memcmp(key, "service.tty", 11) == 0) {
        env->ds_tty_published = true;
        env->ds_tty_endpoint = value;
    } else if (key_len == 11 && memcmp(key, "service.mfs", 11) == 0) {
        env->ds_mfs_published = true;
        env->ds_mfs_endpoint = value;
    } else if (key_len == 11 && memcmp(key, "service.net", 11) == 0) {
        env->ds_net_published = true;
        env->ds_net_endpoint = value;
    } else if (key_len == 13 && memcmp(key, "service.sched", 13) == 0) {
        env->ds_sched_published = true;
        env->ds_sched_endpoint = value;
    }
    return true;
}

static bool rs_ds_unpub_cb(void *ctx, const char *key, size_t key_len)
{
    struct svc_test_env *env = ctx;
    if (key_len == 11 && memcmp(key, "service.web", 11) == 0) {
        env->ds_web_published = false;
        env->ds_web_endpoint = 0;
    } else if (key_len == 11 && memcmp(key, "service.net", 11) == 0) {
        env->ds_net_published = false;
        env->ds_net_endpoint = 0;
    } else if (key_len == 13 && memcmp(key, "service.sched", 13) == 0) {
        env->ds_sched_published = false;
        env->ds_sched_endpoint = 0;
    }
    return true;
}

static bool rs_ds_purge_cb(void *ctx, endpoint_t owner)
{
    struct svc_test_env *env = ctx;
    if (env->ds_web_published && env->ds_web_endpoint == owner) {
        env->ds_web_published = false;
        env->ds_web_endpoint = 0;
    }
    if (env->ds_net_published && env->ds_net_endpoint == owner) {
        env->ds_net_published = false;
        env->ds_net_endpoint = 0;
    }
    if (env->ds_sched_published && env->ds_sched_endpoint == owner) {
        env->ds_sched_published = false;
        env->ds_sched_endpoint = 0;
    }
    return true;
}

static micros_runtime_result_t mock_reincarnate_core(
    void *ctx, endpoint_t old_ep, struct pm_reincarnate_result *res
)
{
    struct svc_test_env *env = ctx;
    uint32_t slot = old_ep & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);
    uint32_t gen = (old_ep >> ENDPOINT_SLOT_BITS) + 1U;

    ++env->core_reincarnate_calls;
    memset(res, 0, sizeof(*res));
    res->version = PM_REINCARNATE_RESULT_VERSION;
    res->size = PM_REINCARNATE_RESULT_SIZE;
    res->endpoint = (gen << ENDPOINT_SLOT_BITS) | slot;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_reserve(void *ctx, struct pm_reservation_result *res)
{
    struct svc_test_env *env = ctx;
    memset(res, 0, sizeof(*res));
    res->version = PM_RESERVATION_VERSION;
    res->size = PM_RESERVATION_SIZE;
    res->transaction = ++env->next_tx;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_abort(void *ctx, uint64_t tx)
{
    (void)ctx;
    (void)tx;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_prepare_exec(
    void *ctx, uint64_t tx, uint64_t load_tok, uint64_t gen,
    struct pm_prepared_result *res
)
{
    struct svc_test_env *env = ctx;
    (void)tx;
    (void)load_tok;
    (void)gen;
    memset(res, 0, sizeof(*res));
    res->version = PM_PREPARED_VERSION;
    res->size = PM_PREPARED_SIZE;
    res->prepared_token = ++env->next_tx;
    ++env->next_gen;
    {
        uint32_t slot = UINT32_C(16);

        for (uint32_t cand = UINT32_C(16); cand < UINT32_C(32); ++cand) {
            bool used = false;

            for (size_t i = 0; i < PM_PROCESS_CAPACITY; ++i) {
                if (
                    env->table.records[i].state == PM_PROCESS_RUNNING
                    && (env->table.records[i].endpoint & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U))
                        == cand
                ) {
                    used = true;
                    break;
                }
            }
            if (!used) {
                slot = cand;
                break;
            }
        }
        res->endpoint = (env->next_gen << ENDPOINT_SLOT_BITS) | slot;
    }
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_abort_prep(
    void *ctx, uint64_t tx, uint64_t l, uint64_t g, uint64_t p
)
{
    (void)ctx;
    (void)tx;
    (void)l;
    (void)g;
    (void)p;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_activate(
    void *ctx, uint64_t tx, uint64_t l, uint64_t g, uint64_t p
)
{
    (void)ctx;
    (void)tx;
    (void)l;
    (void)g;
    (void)p;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_exit_begin(
    void *ctx, endpoint_t ep, struct pm_exit_begin_result *res
)
{
    struct svc_test_env *env = ctx;
    (void)ep;
    memset(res, 0, sizeof(*res));
    res->version = PM_EXIT_BEGIN_VERSION;
    res->size = PM_EXIT_BEGIN_SIZE;
    res->exit_token = ++env->next_tx;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_kill_begin(
    void *ctx, endpoint_t ep, struct pm_exit_begin_result *res
)
{
    struct svc_test_env *env = ctx;

    if (env->defer_next_kill) {
        env->defer_next_kill = false;
        return SYSCALL_ABI_STATE;
    }
    return mock_exit_begin(ctx, ep, res);
}

static micros_runtime_result_t mock_signal_stop(
    void *ctx, endpoint_t ep, bool stop
)
{
    (void)ctx;
    (void)ep;
    (void)stop;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_clock_read(
    void *ctx, endpoint_t ep, struct pm_clock_info *res
)
{
    struct svc_test_env *env = ctx;
    (void)ep;
    memset(res, 0, sizeof(*res));
    res->version = PM_CLOCK_INFO_VERSION;
    res->size = PM_CLOCK_INFO_SIZE;
    res->monotonic_ns = env->now_mono_ns;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_timer_arm(void *ctx, uint64_t deadline_ns)
{
    struct svc_test_env *env = ctx;

    env->armed_deadline_ns = deadline_ns;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_signal_stage(
    void *ctx, endpoint_t ep, const struct pm_signal_delivery *delivery
)
{
    struct svc_test_env *env = ctx;

    ++env->sig_stage_calls;
    env->last_sig_ep = ep;
    env->last_sig_no = delivery != NULL ? delivery->signo : 0U;
    return SYSCALL_ABI_OK;
}

static bool rs_hw_apply_cb(void *ctx, endpoint_t ep, const struct rs_hw_policy *hw)
{
    struct svc_test_env *env = ctx;

    ++env->hw_apply_calls;
    env->last_hw_apply_ep = ep;
    if (hw != NULL) {
        env->last_hw_policy = *hw;
    }
    return true;
}

static void rs_hw_revoke_cb(void *ctx, endpoint_t ep, const struct rs_hw_policy *hw)
{
    struct svc_test_env *env = ctx;

    (void)hw;
    ++env->hw_revoke_calls;
    env->last_hw_revoke_ep = ep;
}

static micros_runtime_result_t mock_exit_detach(void *ctx, uint64_t tok, endpoint_t ep)
{
    (void)ctx;
    (void)tok;
    (void)ep;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_release(void *ctx, uint64_t tok)
{
    (void)ctx;
    (void)tok;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_grant_create(
    void *ctx, endpoint_t target, uintptr_t addr, size_t len, uint32_t perms,
    grant_t *out
)
{
    struct svc_test_env *env = ctx;
    (void)perms;
    for (size_t i = 0; i < 16; ++i) {
        if (!env->grants[i].active) {
            env->grants[i].active = true;
            env->grants[i].id = ++env->next_grant;
            env->grants[i].target = target;
            env->grants[i].address = addr;
            env->grants[i].length = len;
            *out = env->grants[i].id;
            return SYSCALL_ABI_OK;
        }
    }
    return SYSCALL_ABI_CAPACITY;
}

static micros_runtime_result_t mock_grant_revoke(void *ctx, grant_t g)
{
    struct svc_test_env *env = ctx;
    for (size_t i = 0; i < 16; ++i) {
        if (env->grants[i].active && env->grants[i].id == g) {
            env->grants[i].active = false;
            return SYSCALL_ABI_OK;
        }
    }
    return SYSCALL_ABI_STALE_GRANT;
}

static micros_runtime_result_t mock_grant_copy_from(
    void *ctx, endpoint_t source, grant_t grant, size_t off, uintptr_t dst, size_t len
)
{
    struct svc_test_env *env = ctx;
    (void)source;
    if (grant == 101U && off + len <= env->lu_tx_len) {
        memcpy((void *)dst, env->lu_tx_buf + off, len);
        return SYSCALL_ABI_OK;
    }
    if (grant != 99U || off + len > env->caller_len) {
        return SYSCALL_ABI_STALE_GRANT;
    }
    memcpy((void *)dst, env->caller_buf + off, len);
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_grant_copy_to(
    void *ctx, endpoint_t target, grant_t grant, size_t off, uintptr_t src, size_t len
)
{
    struct svc_test_env *env = ctx;

    (void)target;
    if (grant != 102U || off + len > sizeof(env->lu_rx_buf)) {
        return SYSCALL_ABI_STALE_GRANT;
    }
    memcpy(env->lu_rx_buf + off, (const void *)src, len);
    env->lu_rx_len = off + len;
    return SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_call(
    void *ctx, endpoint_t target, struct ipc_message *msg
)
{
    struct svc_test_env *env = ctx;

    if (target == SVC_TEST_RS_EP) {
        struct ipc_message req = *msg;
        struct ipc_message rep;

        req.source = SVC_TEST_PM_EP;
        if (req.type == RS_MESSAGE_SHUTDOWN) {
            ++env->rs_shutdown_calls;
        }
        rs_handle_request(&env->rs, &env->rs_backend, &req, &rep);
        rep.source = SVC_TEST_RS_EP;
        rep.reply_token = 0;
        *msg = rep;
        return SYSCALL_ABI_OK;
    }
    if (target == SVC_TEST_VFS_EP) {
        uint32_t cmd = rd_u32(&msg->payload[4]);
        struct ipc_message rep;

        memset(&rep, 0, sizeof(rep));
        rep.source = SVC_TEST_VFS_EP;
        rep.type = VFS_MESSAGE_PM_CONTROL_RESULT;
        wr_u32(&rep.payload[0], VFS_PROTOCOL_VERSION);
        wr_u32(&rep.payload[4], cmd);
        if (cmd == VFS_CONTROL_PREPARE_IMAGE) {
            if (env->fail_next_vfs_prepare) {
                env->fail_next_vfs_prepare = false;
                wr_u32(&rep.payload[8], (uint32_t)(int32_t)VFS_CONTROL_RESULT_NOT_FOUND);
            } else {
                uint64_t req_info = rd_u64(&msg->payload[32]);
                uint32_t req_sz = (uint32_t)(req_info >> 32);

                wr_u32(&rep.payload[8], (uint32_t)(int32_t)VFS_CONTROL_RESULT_OK);
                wr_u64(&rep.payload[16], ++env->next_tx);
                wr_u64(&rep.payload[24], (UINT64_C(4096) << 32) | 501U);
                wr_u64(&rep.payload[32], ((uint64_t)req_sz << 32) | 502U);
            }
        } else if (cmd == VFS_CONTROL_PREPARE_DESCRIPTORS) {
            wr_u32(&rep.payload[8], (uint32_t)(int32_t)VFS_CONTROL_RESULT_OK);
            wr_u64(&rep.payload[16], ++env->next_tx);
        } else if (cmd == VFS_CONTROL_SYNC_JOB_STATE) {
            uint64_t arg1 = rd_u64(&msg->payload[16]);

            ++env->vfs_sync_count;
            env->last_sync_ep = (endpoint_t)(arg1 & UINT32_MAX);
            env->last_sync_flags = (uint32_t)(arg1 >> 32);
            env->last_sync_pgid = rd_u64(&msg->payload[24]);
            env->last_sync_sid = rd_u64(&msg->payload[32]);
            wr_u32(&rep.payload[8], (uint32_t)(int32_t)VFS_CONTROL_RESULT_OK);
        } else {
            wr_u32(&rep.payload[8], (uint32_t)(int32_t)VFS_CONTROL_RESULT_OK);
        }
        *msg = rep;
        return SYSCALL_ABI_OK;
    }
    if (target == SVC_TEST_VM_EP) {
        uint32_t cmd = rd_u32(&msg->payload[4]);
        struct ipc_message rep;

        memset(&rep, 0, sizeof(rep));
        rep.source = SVC_TEST_VM_EP;
        rep.type = VM_MESSAGE_PM_CONTROL_RESULT;
        wr_u32(&rep.payload[0], VM_CONTROL_PROTOCOL_VERSION);
        wr_u32(&rep.payload[4], cmd);
        wr_u32(&rep.payload[8], (uint32_t)(int32_t)VM_CONTROL_RESULT_OK);
        if (cmd == VM_CONTROL_UPDATE_BLK) {
            ++env->vm_update_blk_calls;
            env->vm_last_blk_endpoint = (endpoint_t)rd_u64(&msg->payload[8]);
        } else if (cmd == VM_CONTROL_LOAD) {
            struct spawn_request dec;
            struct spawn_stack_layout lay;
            uint32_t req_sz = (uint32_t)(rd_u64(&msg->payload[32]) >> 32);

            if (spawn_request_decode(env->coordinator.request_bytes, req_sz, &dec)
                != SPAWN_REQUEST_OK
                || spawn_stack_layout_plan(&dec, &lay) != SPAWN_STACK_LAYOUT_OK) {
                return SYSCALL_ABI_STATE;
            }
            wr_u64(&rep.payload[16], ++env->next_tx);
            wr_u64(&rep.payload[24], ++env->next_tx);
            wr_u64(&rep.payload[32], SPAWN_APP_ENTRY);
            wr_u64(&rep.payload[40], SPAWN_APP_STACK_TOP - lay.occupied_size);
        }
        *msg = rep;
        return SYSCALL_ABI_OK;
    }
    return SYSCALL_ABI_ARGUMENT;
}

static micros_runtime_result_t mock_reply(
    void *ctx, uint64_t tok, const struct ipc_message *msg
)
{
    struct svc_test_env *env = ctx;

    if (env != NULL && msg != NULL && env->reply_count < 32U) {
        env->replies[env->reply_count].token = tok;
        env->replies[env->reply_count].msg = *msg;
        ++env->reply_count;
    }
    return SYSCALL_ABI_OK;
}

static const struct ipc_message *find_reply(const struct svc_test_env *env, uint64_t tok)
{
    for (size_t i = env->reply_count; i > 0U; --i) {
        if (env->replies[i - 1U].token == tok) {
            return &env->replies[i - 1U].msg;
        }
    }
    return NULL;
}

static micros_runtime_result_t mock_sys_shutdown(void *ctx, uint32_t mode)
{
    struct svc_test_env *env = ctx;
    (void)mode;
    ++env->system_shutdown_calls;
    return SYSCALL_ABI_OK;
}

static size_t build_up_payload(uint8_t *buf, size_t cap, const char *label, const char *path)
{
    size_t l = strlen(label);
    size_t pl = strlen(path);
    size_t cmd_len = (pl + 1U) * 2U;

    if (PM_SERVICE_UP_HEADER_SIZE + cmd_len > cap) {
        return 0;
    }
    memset(buf, 0, cap);
    memcpy(buf, label, l);
    buf[32] = (uint8_t)l;
    buf[33] = 1U;
    buf[34] = (uint8_t)cmd_len;
    buf[35] = (uint8_t)(cmd_len >> 8);
    memcpy(buf + PM_SERVICE_UP_HEADER_SIZE, path, pl + 1U);
    memcpy(buf + PM_SERVICE_UP_HEADER_SIZE + pl + 1U, path, pl + 1U);
    return PM_SERVICE_UP_HEADER_SIZE + cmd_len;
}

static uint32_t count_zombies(const struct pm_table *table)
{
    uint32_t n = 0;
    for (uint16_t i = 0; i < PM_PROCESS_CAPACITY; ++i) {
        if (table->records[i].state == PM_PROCESS_ZOMBIE) {
            ++n;
        }
    }
    return n;
}

static size_t build_up_payload_hw(
    uint8_t *buf,
    size_t cap,
    const char *label,
    const char *path,
    uint8_t lu_flags,
    const struct rs_hw_policy *hw
)
{
    size_t base = build_up_payload(buf, cap, label, path);

    if (base == 0U) {
        return 0U;
    }
    buf[37] = lu_flags;
    if (hw != NULL) {
        if (base + sizeof(*hw) > cap) {
            return 0U;
        }
        buf[36] = PM_SERVICE_UP_HW_FLAG_PRESENT;
        memcpy(buf + base, hw, sizeof(*hw));
        return base + sizeof(*hw);
    }
    return base;
}

static micros_runtime_result_t mock_signal_return(
    void *ctx, endpoint_t ep, uint64_t sp, struct pm_signal_return_result *res
)
{
    (void)ctx;
    (void)ep;
    (void)sp;
    (void)res;
    return SYSCALL_ABI_OK;
}

static bool install_sigusr2_handler(
    struct svc_test_env *env,
    const struct pm_coordinator_backend *backend,
    endpoint_t ep,
    uint32_t disp
)
{
    struct ipc_message smsg;
    struct pm_coordinator_response sresp;

    memset(&smsg, 0, sizeof(smsg));
    smsg.source = ep;
    smsg.type = PM_MESSAGE_SIGACTION;
    smsg.reply_token = 9001U;
    wr_u32(&smsg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&smsg.payload[4], KSIGUSR2);
    wr_u32(&smsg.payload[8], 0U);
    wr_u32(&smsg.payload[12], disp);
    if (disp == KSIG_CATCH) {
        wr_u64(&smsg.payload[16], UINT64_C(0x40001000));
        wr_u64(&smsg.payload[24], UINT64_C(0x40001040));
    }
    return pm_coordinator_signal_request(
        &env->coordinator, backend, env, &smsg, &sresp
    ) == PM_COORDINATOR_OK && (int32_t)rd_u32(&sresp.message.payload[8]) == PM_RESULT_OK;
}

static bool test_coordinator_service_live_update(void)
{
    struct svc_test_env env;
    struct pm_coordinator_bindings bindings = {
        .self = SVC_TEST_PM_EP,
        .vm = SVC_TEST_VM_EP,
        .vfs = SVC_TEST_VFS_EP,
        .rs = SVC_TEST_RS_EP,
    };
    const struct pm_coordinator_backend backend = {
        .reserve = mock_reserve,
        .abort_reserved = mock_abort,
        .prepare_execution = mock_prepare_exec,
        .abort_prepared = mock_abort_prep,
        .activate = mock_activate,
        .exit_begin = mock_exit_begin,
        .exit_detach = mock_exit_detach,
        .release_exited_process = mock_release,
        .signal_stage = mock_signal_stage,
        .signal_return = mock_signal_return,
        .signal_stop = mock_signal_stop,
        .kill_begin = mock_kill_begin,
        .clock_read = mock_clock_read,
        .timer_arm = mock_timer_arm,
        .grant_create = mock_grant_create,
        .grant_revoke = mock_grant_revoke,
        .grant_copy_from = mock_grant_copy_from,
        .grant_copy_to = mock_grant_copy_to,
        .call = mock_call,
        .reply = mock_reply,
        .system_shutdown = mock_sys_shutdown,
        .reincarnate_core_service = mock_reincarnate_core,
    };
    struct pm_process_handle init_h;
    struct pm_process_handle admin_h;
    struct pm_process_handle user_h;
    struct pm_command_name cmd;
    struct ipc_message msg;
    struct pm_coordinator_response resp;
    struct rs_hw_policy hw;
    endpoint_t ep1;
    endpoint_t ep2;
    endpoint_t ep3;
    uint64_t pid1;
    uint64_t pid2;
    const struct ipc_message *rep;

    memset(&env, 0, sizeof(env));
    env.next_gen = 1U;
    env.now_mono_ns = UINT64_C(1000000000);
    COORDINATOR_EXPECT(rs_state_initialize(&env.rs, SVC_TEST_RS_EP, SVC_TEST_PM_EP));
    env.rs_backend.context = &env;
    env.rs_backend.copy_label_from_caller = rs_copy_label_cb;
    env.rs_backend.ds_publish_endpoint = rs_ds_pub_ep_cb;
    env.rs_backend.ds_unpublish = rs_ds_unpub_cb;
    env.rs_backend.ds_purge_owner = rs_ds_purge_cb;
    env.rs_backend.hw_policy_apply = rs_hw_apply_cb;
    env.rs_backend.hw_policy_revoke = rs_hw_revoke_cb;

    COORDINATOR_EXPECT(pm_table_initialize(&env.table) == PM_MODEL_OK);
    COORDINATOR_EXPECT(
        pm_coordinator_initialize(&env.coordinator, &env.table, &bindings) == PM_COORDINATOR_OK
    );
    {
        struct ipc_message sealed;
        uint64_t pid = 0U;
        uint64_t tok = 0U;

        memset(&sealed, 0, sizeof(sealed));
        sealed.type = IPC_TYPE_KERNEL_NOTIFICATION;
        sealed.source = ENDPOINT_NONE;
        wr_u64(sealed.payload, KERNEL_EVENT_BOOTSTRAP_SEALED);
        COORDINATOR_EXPECT(pm_enable_runtime(&env.table, &sealed) == PM_MODEL_OK);

        memset(&cmd, 0, sizeof(cmd));
        memcpy(cmd.bytes, "init", 4U);
        cmd.length = 4U;
        COORDINATOR_EXPECT(pm_begin_init_named(&env.table, &cmd, &init_h, &pid) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_reserve_kernel(&env.table, init_h, 1U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_image(&env.table, init_h, 2U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_freeze_mappings(&env.table, init_h, 3U, 4U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_descriptors(&env.table, init_h, 5U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_execution(&env.table, init_h, 6U, SVC_TEST_INIT_EP) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_commit_hidden(&env.table, init_h, 7U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_activate(&env.table, init_h, SVC_TEST_INIT_EP, &tok) == PM_MODEL_OK);

        memset(&cmd, 0, sizeof(cmd));
        memcpy(cmd.bytes, "adm", 3U);
        cmd.length = 3U;
        COORDINATOR_EXPECT(pm_begin_spawn_named(&env.table, init_h, 11U, &cmd, &admin_h, &pid) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_reserve_kernel(&env.table, admin_h, 12U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_image(&env.table, admin_h, 13U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_freeze_mappings(&env.table, admin_h, 14U, 15U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_descriptors(&env.table, admin_h, 16U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_execution(&env.table, admin_h, 17U, SVC_TEST_ADMIN_EP) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_commit_hidden(&env.table, admin_h, 18U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_activate(&env.table, admin_h, SVC_TEST_ADMIN_EP, &tok) == PM_MODEL_OK);

        memset(&cmd, 0, sizeof(cmd));
        memcpy(cmd.bytes, "usr", 3U);
        cmd.length = 3U;
        COORDINATOR_EXPECT(pm_begin_spawn_named(&env.table, init_h, 21U, &cmd, &user_h, &pid) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_reserve_kernel(&env.table, user_h, 22U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_image(&env.table, user_h, 23U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_freeze_mappings(&env.table, user_h, 24U, 25U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_descriptors(&env.table, user_h, 26U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_prepare_execution(&env.table, user_h, 27U, SVC_TEST_USER_EP) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_commit_hidden(&env.table, user_h, 28U) == PM_MODEL_OK);
        COORDINATOR_EXPECT(pm_spawn_activate(&env.table, user_h, SVC_TEST_USER_EP, &tok) == PM_MODEL_OK);
        env.table.records[user_h.slot].ruid = 1000U;
        env.table.records[user_h.slot].euid = 1000U;
        env.table.records[user_h.slot].suid = 1000U;
    }

    /* UP dynamic hardware driver "web" with MMIO/DMA policy */
    memset(&hw, 0, sizeof(hw));
    hw.mmio_base = UINT64_C(0x10007000);
    hw.mmio_length = UINT64_C(0x1000);
    hw.quiesce_offset = UINT32_C(0x70);
    hw.max_dma_pages = 1U;
    env.caller_len = build_up_payload_hw(
        env.caller_buf, sizeof(env.caller_buf), "web", "/sbin/virtio-rngd", 0U, &hw
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2001U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid1 = rd_u64(&resp.message.payload[16]);
    ep1 = (endpoint_t)rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(env.hw_apply_calls == 1U && env.last_hw_apply_ep == ep1);
    /* Register a real SIGUSR2 handler on S_old (as sef_lu_init does). */
    COORDINATOR_EXPECT(install_sigusr2_handler(&env, &backend, ep1, KSIG_CATCH));

    /* 1. Auth & bad-binary guards */
    env.caller_len = build_up_payload_hw(
        env.caller_buf, sizeof(env.caller_buf), "web", "/sbin/virtio-rngd", 0U, NULL
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_USER_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2002U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 1000U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_ACCESS
    );

    env.fail_next_vfs_prepare = true;
    msg.source = SVC_TEST_ADMIN_EP;
    msg.reply_token = 2003U;
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_NOT_FOUND
        && rd_u32(&resp.message.payload[40]) == PM_LU_ABORT_SPAWN_FAILED
        && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
        && env.coordinator.supervised[0].last_endpoint == ep1
    );

    /* 2. Happy-path SEF Live Update: UPDATE -> LU_AWAIT -> SIGUSR2 -> LU_HANDOFF -> LU_COMMIT(1) -> S_old exit */
    env.reply_count = 0U;
    msg.reply_token = 2010U;
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_SERVICE_PENDING
        && env.coordinator.lu.phase == PM_LU_PHASE_SPAWNING
        && env.armed_deadline_ns == env.now_mono_ns + UINT64_C(1000000000)
    );
    ep2 = env.coordinator.lu.candidate_endpoint;
    pid2 = env.coordinator.lu.candidate_pid;
    COORDINATOR_EXPECT(ep2 != ep1 && pid2 != pid1);

    /* Concurrent second UPDATE rejected with BUSY */
    msg.reply_token = 2011U;
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_BUSY
    );

    /* Spoofed LU_AWAIT from unrelated process rejected with ACCESS */
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_USER_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2012U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
    wr_u32(&msg.payload[8], 102U);
    wr_u32(&msg.payload[12], 64U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_ACCESS
    );

    /* Candidate S_new calls LU_AWAIT -> parked, SIGUSR2 staged on S_old */
    msg.source = ep2;
    msg.reply_token = 2013U;
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_SERVICE_PENDING
        && env.coordinator.lu.phase == PM_LU_PHASE_QUIESCING
        && env.sig_stage_calls == 1U
        && env.last_sig_ep == ep1
        && env.last_sig_no == KSIGUSR2
    );

    /* S_old calls LU_HANDOFF -> HW transferred to ep2, state copied to ep2, ep2 woken */
    memcpy(env.lu_tx_buf, "STATE_PAYLOAD_V1", 16U);
    env.lu_tx_len = 16U;
    memset(env.lu_rx_buf, 0, sizeof(env.lu_rx_buf));
    env.lu_rx_len = 0U;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2014U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_HANDOFF);
    wr_u32(&msg.payload[8], 101U);
    wr_u32(&msg.payload[12], 16U);
    wr_u32(&msg.payload[16], 7U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_SERVICE_PENDING
        && env.coordinator.lu.phase == PM_LU_PHASE_RESTORING
        && env.last_hw_revoke_ep == ep1
        && env.last_hw_apply_ep == ep2
        && env.lu_rx_len == 16U
        && memcmp(env.lu_rx_buf, "STATE_PAYLOAD_V1", 16U) == 0
    );
    rep = find_reply(&env, 2013U);
    COORDINATOR_EXPECT(
        rep != NULL
        && (int32_t)rd_u32(&rep->payload[8]) == PM_RESULT_OK
        && rd_u32(&rep->payload[36]) == 16U
        && rd_u32(&rep->payload[40]) == 7U
    );

    /* S_new calls LU_COMMIT(1) -> DS rotated, S_new & S_old woken with COMMITTED */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2015U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_COMMIT);
    wr_u32(&msg.payload[16], 1U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_SERVICE_PENDING
        && env.ds_web_published && env.ds_web_endpoint == ep2
        && env.coordinator.lu.phase == PM_LU_PHASE_RETIRING_OLD
    );
    rep = find_reply(&env, 2015U);
    COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[36]) == PM_LU_OUTCOME_COMMITTED);
    rep = find_reply(&env, 2014U);
    COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[36]) == PM_LU_OUTCOME_COMMITTED);
    COORDINATOR_EXPECT(find_reply(&env, 2010U) == NULL);

    /* S_old exits cleanly -> silently reaped (0 zombies, 0 restarts), admin woken with OK & updates=1 */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep1;
    msg.type = PM_MESSAGE_EXIT;
    msg.reply_token = 2016U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    COORDINATOR_EXPECT(
        pm_coordinator_exit_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
        && count_zombies(&env.table) == 0U
    );
    rep = find_reply(&env, 2010U);
    COORDINATOR_EXPECT(
        rep != NULL
        && (int32_t)rd_u32(&rep->payload[8]) == PM_RESULT_OK
        && rd_u64(&rep->payload[16]) == pid2
        && rep->payload[24] == RS_STATE_RUNNING
        && rep->payload[25] == 0U /* restart_count == 0 */
        && rd_u32(&rep->payload[28]) == 2U /* instance_id == 2 */
        && (endpoint_t)rd_u32(&rep->payload[32]) == ep2
        && rd_u32(&rep->payload[36]) == 1U /* update_count == 1 */
    );
    /* Register SIGUSR2 handler on ep2 for subsequent tests. */
    COORDINATOR_EXPECT(install_sigusr2_handler(&env, &backend, ep2, KSIG_CATCH));

    /* 3. Out-of-order 4-hart race: S_old calls LU_HANDOFF BEFORE S_new calls LU_AWAIT */
    env.reply_count = 0U;
    env.caller_len = build_up_payload_hw(
        env.caller_buf, sizeof(env.caller_buf), "web", "/sbin/virtio-rngd", 0U, NULL
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2020U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_SERVICE_PENDING
    );
    ep3 = env.coordinator.lu.candidate_endpoint;
    memcpy(env.lu_tx_buf, "RACE_V2", 7U);
    env.lu_tx_len = 7U;
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2021U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_HANDOFF);
    wr_u32(&msg.payload[8], 101U);
    wr_u32(&msg.payload[12], 7U);
    wr_u32(&msg.payload[16], 9U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_SERVICE_PENDING
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2022U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
    wr_u32(&msg.payload[8], 102U);
    wr_u32(&msg.payload[12], 64U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_REPLY
        && rd_u32(&resp.message.payload[36]) == 7U
        && rd_u32(&resp.message.payload[40]) == 9U
        && memcmp(env.lu_rx_buf, "RACE_V2", 7U) == 0
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2023U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_COMMIT);
    wr_u32(&msg.payload[16], 1U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = PM_MESSAGE_EXIT;
    msg.reply_token = 2024U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    COORDINATOR_EXPECT(
        pm_coordinator_exit_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && env.coordinator.supervised[0].last_update_count == 2U
        && env.coordinator.supervised[0].last_restart_count == 0U
        && count_zombies(&env.table) == 0U
    );
    COORDINATOR_EXPECT(install_sigusr2_handler(&env, &backend, ep3, KSIG_CATCH));

    /* 4. Post-handoff candidate rejection rollback: LU_COMMIT(0) restores ep3 HW and wakes ep3 ROLLBACK */
    env.reply_count = 0U;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2030U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
    );
    {
        endpoint_t bad_ep = env.coordinator.lu.candidate_endpoint;
        memset(&msg, 0, sizeof(msg));
        msg.source = bad_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2031U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        wr_u32(&msg.payload[8], 102U);
        wr_u32(&msg.payload[12], 64U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2032U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_HANDOFF);
        wr_u32(&msg.payload[8], 101U);
        wr_u32(&msg.payload[12], 7U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = bad_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2033U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_COMMIT);
        wr_u32(&msg.payload[16], 0U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.coordinator.supervised[0].last_endpoint == ep3
            && env.coordinator.supervised[0].last_update_count == 2U
            && env.last_hw_revoke_ep == bad_ep
            && env.last_hw_apply_ep == ep3
            && count_zombies(&env.table) == 0U
        );
        COORDINATOR_EXPECT(find_reply(&env, 2033U) == NULL);
        rep = find_reply(&env, 2032U);
        COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[36]) == PM_LU_OUTCOME_ROLLBACK);
        rep = find_reply(&env, 2030U);
        COORDINATOR_EXPECT(
            rep != NULL
            && (int32_t)rd_u32(&rep->payload[8]) == PM_RESULT_STATE
            && rd_u32(&rep->payload[40]) == PM_LU_ABORT_REJECTED
        );
    }

    /* 5. Candidate crash rollback (SIGSEGV after receiving state) */
    env.reply_count = 0U;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2040U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
    );
    {
        endpoint_t crash_ep = env.coordinator.lu.candidate_endpoint;
        memset(&msg, 0, sizeof(msg));
        msg.source = crash_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2041U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        wr_u32(&msg.payload[8], 102U);
        wr_u32(&msg.payload[12], 64U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2042U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_HANDOFF);
        wr_u32(&msg.payload[8], 101U);
        wr_u32(&msg.payload[12], 7U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        COORDINATOR_EXPECT(
            pm_coordinator_fault_exit(&env.coordinator, &backend, &env, crash_ep, 13)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.last_hw_apply_ep == ep3
            && count_zombies(&env.table) == 0U
        );
        rep = find_reply(&env, 2042U);
        COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[36]) == PM_LU_OUTCOME_ROLLBACK);
        rep = find_reply(&env, 2040U);
        COORDINATOR_EXPECT(
            rep != NULL && rd_u32(&rep->payload[40]) == PM_LU_ABORT_CANDIDATE_DIED
        );
    }

    /* 6. S_old refusal (LU_REFUSE) */
    env.reply_count = 0U;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2050U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2051U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_REFUSE);
    wr_u32(&msg.payload[16], 42U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
        && count_zombies(&env.table) == 0U
    );
    rep = find_reply(&env, 2050U);
    COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[40]) == PM_LU_ABORT_REFUSED);

    /* 7. Non-SEF SIGUSR2 safety + deterministic timer-tick timeout rollback */
    env.reply_count = 0U;
    COORDINATOR_EXPECT(install_sigusr2_handler(&env, &backend, ep3, KSIG_DFL));
    {
        uint32_t sigs_before = env.sig_stage_calls;
        endpoint_t hung_ep;

        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2060U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
        wr_u32(&msg.payload[8], 99U);
        wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
        wr_u32(&msg.payload[16], 200U); /* 200 ms timeout */
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        hung_ep = env.coordinator.lu.candidate_endpoint;
        memset(&msg, 0, sizeof(msg));
        msg.source = hung_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2061U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        wr_u32(&msg.payload[8], 102U);
        wr_u32(&msg.payload[12], 64U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.sig_stage_calls == sigs_before /* non-SEF S_old NOT killed by SIGUSR2 */
        );
        env.now_mono_ns += UINT64_C(250000000);
        COORDINATOR_EXPECT(
            pm_coordinator_timer_tick(&env.coordinator, &backend, &env) == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.coordinator.supervised[0].last_endpoint == ep3
            && count_zombies(&env.table) == 0U
        );
        rep = find_reply(&env, 2060U);
        COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[40]) == PM_LU_ABORT_TIMEOUT);
    }

    /* 8. State-too-big rollback */
    env.reply_count = 0U;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2070U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
    );
    {
        endpoint_t small_ep = env.coordinator.lu.candidate_endpoint;
        memset(&msg, 0, sizeof(msg));
        msg.source = small_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2071U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        wr_u32(&msg.payload[8], 102U);
        wr_u32(&msg.payload[12], 4U); /* only 4 bytes */
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = ep3;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2072U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_HANDOFF);
        wr_u32(&msg.payload[8], 101U);
        wr_u32(&msg.payload[12], 7U); /* 7 > 4 */
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.last_hw_apply_ep == ep3
            && count_zombies(&env.table) == 0U
        );
        rep = find_reply(&env, 2072U);
        COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[36]) == PM_LU_OUTCOME_ROLLBACK);
        rep = find_reply(&env, 2070U);
        COORDINATOR_EXPECT(rep != NULL && rd_u32(&rep->payload[40]) == PM_LU_ABORT_STATE_TOO_BIG);
    }

    /* 9. Stateless Live Update: rejected on HW-policy service, succeeds on non-HW service */
    env.reply_count = 0U;
    env.caller_len = build_up_payload_hw(
        env.caller_buf, sizeof(env.caller_buf), "web", "/sbin/virtio-rngd",
        PM_SERVICE_LU_FLAG_STATELESS, NULL
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2080U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_STATE
        && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
    );

    /* Register non-HW service "logd" and perform stateless rolling Live Update */
    env.caller_len = build_up_payload_hw(
        env.caller_buf, sizeof(env.caller_buf), "logd", "/bin/syslogd", 0U, NULL
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2081U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    wr_u32(&msg.payload[20], RS_POLICY_DISCARD);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    {
        endpoint_t log_ep1 = env.coordinator.supervised[1].last_endpoint;
        endpoint_t st_ep;

        env.reply_count = 0U;
        env.caller_len = build_up_payload_hw(
            env.caller_buf, sizeof(env.caller_buf), "logd", "/bin/syslogd",
            PM_SERVICE_LU_FLAG_STATELESS, NULL
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2082U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
        wr_u32(&msg.payload[8], 99U);
        wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && resp.kind == PM_COORDINATOR_RESPONSE_SERVICE_PENDING
        );
        st_ep = env.coordinator.lu.candidate_endpoint;
        memset(&msg, 0, sizeof(msg));
        msg.source = st_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2083U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && resp.kind == PM_COORDINATOR_RESPONSE_REPLY
            && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
            && rd_u32(&resp.message.payload[36]) == 0U
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = st_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2084U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_COMMIT);
        wr_u32(&msg.payload[16], 1U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.coordinator.supervised[1].last_endpoint == st_ep
            && st_ep != log_ep1
            && env.coordinator.supervised[1].last_update_count == 1U
            && env.coordinator.supervised[1].last_restart_count == 0U
            && count_zombies(&env.table) == 0U
        );
        rep = find_reply(&env, 2082U);
        COORDINATOR_EXPECT(
            rep != NULL
            && (int32_t)rd_u32(&rep->payload[8]) == PM_RESULT_OK
            && rd_u32(&rep->payload[36]) == 1U
        );
    }

    /* 10. Containerized root & self-update authorization rejections */
    env.caller_len = build_up_payload_hw(
        env.caller_buf, sizeof(env.caller_buf), "web", "/sbin/virtio-rngd", 0U, NULL
    );
    env.table.container[admin_h.slot].pid_ns = 1U;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2090U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_ACCESS
    );
    env.table.container[admin_h.slot].pid_ns = 0U;

    /* Self-update (caller == S_old) rejected with PM_RESULT_STATE */
    memset(&msg, 0, sizeof(msg));
    msg.source = ep3;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 2091U;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && resp.kind == PM_COORDINATOR_RESPONSE_REPLY
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_STATE
    );

    /* 11. S_old crashes unexpectedly mid-update (SPAWNING, QUIESCING, RESTORING) */
    for (int phase_case = 0; phase_case < 3; ++phase_case) {
        endpoint_t cur_old = env.coordinator.supervised[0].last_endpoint;
        endpoint_t cand_ep;

        /* Ensure restart budget allows testing all 3 crash phases cleanly. */
        env.coordinator.supervised[0].max_restarts = 6U;
        env.rs.services[0].max_restarts = 6U;
        env.reply_count = 0U;
        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2100U + (uint64_t)(phase_case * 10);
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
        wr_u32(&msg.payload[8], 99U);
        wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        cand_ep = env.coordinator.lu.candidate_endpoint;
        if (phase_case >= 1) {
            memset(&msg, 0, sizeof(msg));
            msg.source = cand_ep;
            msg.type = PM_MESSAGE_SERVICE;
            msg.reply_token = 2101U + (uint64_t)(phase_case * 10);
            wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
            wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
            wr_u32(&msg.payload[8], 102U);
            wr_u32(&msg.payload[12], 64U);
            COORDINATOR_EXPECT(
                pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                    == PM_COORDINATOR_OK
            );
        }
        if (phase_case == 2) {
            memset(&msg, 0, sizeof(msg));
            msg.source = cur_old;
            msg.type = PM_MESSAGE_SERVICE;
            msg.reply_token = 2102U + (uint64_t)(phase_case * 10);
            wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
            wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_HANDOFF);
            wr_u32(&msg.payload[8], 101U);
            wr_u32(&msg.payload[12], 7U);
            COORDINATOR_EXPECT(
                pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                    == PM_COORDINATOR_OK
                && env.coordinator.lu.phase == PM_LU_PHASE_RESTORING
            );
        }
        COORDINATOR_EXPECT(
            pm_coordinator_fault_exit(&env.coordinator, &backend, &env, cur_old, 13)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.coordinator.supervised[0].active
            && env.coordinator.supervised[0].last_rs_state == RS_STATE_RUNNING
            && env.coordinator.supervised[0].last_endpoint != cur_old
            && env.coordinator.supervised[0].last_endpoint != cand_ep
            && count_zombies(&env.table) == 0U
        );
        rep = find_reply(&env, 2100U + (uint64_t)(phase_case * 10));
        COORDINATOR_EXPECT(
            rep != NULL
            && (int32_t)rd_u32(&rep->payload[8]) == PM_RESULT_STATE
            && rd_u32(&rep->payload[40]) == PM_LU_ABORT_OLD_DIED
        );
    }

    /* 12. PM_LU_PHASE_RETIRING_OLD timeout force-kills hung S_old after 500 ms */
    {
        endpoint_t cur_old = env.coordinator.supervised[0].last_endpoint;
        endpoint_t next_ep;

        env.reply_count = 0U;
        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2140U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
        wr_u32(&msg.payload[8], 99U);
        wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        next_ep = env.coordinator.lu.candidate_endpoint;
        memset(&msg, 0, sizeof(msg));
        msg.source = next_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2141U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        wr_u32(&msg.payload[8], 102U);
        wr_u32(&msg.payload[12], 64U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = cur_old;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2142U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_HANDOFF);
        wr_u32(&msg.payload[8], 101U);
        wr_u32(&msg.payload[12], 7U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = next_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2143U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_COMMIT);
        wr_u32(&msg.payload[16], 1U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_RETIRING_OLD
            && find_reply(&env, 2140U) == NULL
        );
        /* S_old ignores COMMITTED and hangs; 500 ms timer tick force-kills S_old. */
        env.now_mono_ns += UINT64_C(600000000);
        COORDINATOR_EXPECT(
            pm_coordinator_timer_tick(&env.coordinator, &backend, &env) == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.coordinator.supervised[0].last_endpoint == next_ep
            && count_zombies(&env.table) == 0U
        );
        rep = find_reply(&env, 2140U);
        COORDINATOR_EXPECT(
            rep != NULL && (int32_t)rd_u32(&rep->payload[8]) == PM_RESULT_OK
        );
    }

    /* 13. Deferred-kill retiring process survives PM_SERVICE_OP_DOWN and is reaped on exit */
    {
        endpoint_t log_old = env.coordinator.supervised[1].last_endpoint;
        endpoint_t log_new;

        env.reply_count = 0U;
        env.caller_len = build_up_payload_hw(
            env.caller_buf, sizeof(env.caller_buf), "logd", "/bin/syslogd",
            PM_SERVICE_LU_FLAG_STATELESS, NULL
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2150U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
        wr_u32(&msg.payload[8], 99U);
        wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        log_new = env.coordinator.lu.candidate_endpoint;
        memset(&msg, 0, sizeof(msg));
        msg.source = log_new;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2151U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
        );
        /* Defer both commit-time KSIGKILL and grace-timeout KSIGKILL on log_old. */
        env.defer_next_kill = true;
        memset(&msg, 0, sizeof(msg));
        msg.source = log_new;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2152U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_COMMIT);
        wr_u32(&msg.payload[16], 1U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_RETIRING_OLD
        );
        env.defer_next_kill = true;
        env.now_mono_ns += UINT64_C(600000000);
        COORDINATOR_EXPECT(
            pm_coordinator_timer_tick(&env.coordinator, &backend, &env) == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
        );
        env.defer_next_kill = false;
        /* Immediately tear down "logd" (zeroing slot[1]) while log_old is still exiting. */
        memcpy(env.caller_buf, "logd", 4U);
        env.caller_len = 4U;
        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2153U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_DOWN);
        wr_u32(&msg.payload[8], 99U);
        wr_u32(&msg.payload[12], 4U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
            && !env.coordinator.supervised[1].in_use
        );
        /* Deferred-killed log_old now exits: lu_retiring[] must reap it with zero zombies. */
        COORDINATOR_EXPECT(
            pm_coordinator_fault_exit(&env.coordinator, &backend, &env, log_old, 9)
                == PM_COORDINATOR_OK
            && count_zombies(&env.table) == 0U
        );
    }

    /* 14. PM_MESSAGE_SHUTDOWN during an active live update aborts cleanly */
    {
        endpoint_t cand_ep;
        struct pm_process_handle cand_h;

        env.reply_count = 0U;
        env.caller_len = build_up_payload_hw(
            env.caller_buf, sizeof(env.caller_buf), "web", "/sbin/virtio-rngd", 0U, NULL
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2160U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_UPDATE);
        wr_u32(&msg.payload[8], 99U);
        wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_SPAWNING
        );
        cand_ep = env.coordinator.lu.candidate_endpoint;
        cand_h = env.coordinator.lu.candidate_process;
        memset(&msg, 0, sizeof(msg));
        msg.source = cand_ep;
        msg.type = PM_MESSAGE_SERVICE;
        msg.reply_token = 2161U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SERVICE_OP_LU_AWAIT);
        wr_u32(&msg.payload[8], 102U);
        wr_u32(&msg.payload[12], 64U);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_QUIESCING
        );
        memset(&msg, 0, sizeof(msg));
        msg.source = SVC_TEST_ADMIN_EP;
        msg.type = PM_MESSAGE_SHUTDOWN;
        msg.reply_token = 2162U;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_SHUTDOWN_POWEROFF);
        wr_u32(&msg.payload[8], PM_SHUTDOWN_FLAG_IMMEDIATE);
        COORDINATOR_EXPECT(
            pm_coordinator_shutdown_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && env.coordinator.lu.phase == PM_LU_PHASE_IDLE
            && env.rs_shutdown_calls == 1U
            && env.rs.shutting_down
            && env.rs.services[0].state != RS_STATE_UPDATING
            && env.table.records[cand_h.slot].state == PM_PROCESS_FREE
        );
        rep = find_reply(&env, 2160U);
        COORDINATOR_EXPECT(
            rep != NULL
            && (int32_t)rd_u32(&rep->payload[8]) == PM_RESULT_STATE
            && rd_u32(&rep->payload[40]) == PM_LU_ABORT_SHUTDOWN
        );
    }
    return true;
}

bool test_coordinator_service_supervision(void)
{
    struct svc_test_env env;
    struct pm_coordinator_bindings bindings = {
        .self = SVC_TEST_PM_EP,
        .vm = SVC_TEST_VM_EP,
        .vfs = SVC_TEST_VFS_EP,
        .rs = SVC_TEST_RS_EP,
    };
    const struct pm_coordinator_backend backend = {
        .reserve = mock_reserve,
        .abort_reserved = mock_abort,
        .prepare_execution = mock_prepare_exec,
        .abort_prepared = mock_abort_prep,
        .activate = mock_activate,
        .exit_begin = mock_exit_begin,
        .exit_detach = mock_exit_detach,
        .release_exited_process = mock_release,
        .signal_stop = mock_signal_stop,
        .kill_begin = mock_kill_begin,
        .clock_read = mock_clock_read,
        .timer_arm = mock_timer_arm,
        .grant_create = mock_grant_create,
        .grant_revoke = mock_grant_revoke,
        .grant_copy_from = mock_grant_copy_from,
        .call = mock_call,
        .reply = mock_reply,
        .system_shutdown = mock_sys_shutdown,
        .reincarnate_core_service = mock_reincarnate_core,
    };
    struct ipc_message sealed;
    struct pm_process_handle init_h, admin_h, user_h;
    struct pm_command_name cmd = {.length = 4, .bytes = "init"};
    uint64_t pid = 0;
    uint64_t tok = 0;
    struct ipc_message msg;
    struct pm_coordinator_response resp;
    uint64_t pid1, pid2, pid3, pid4;
    endpoint_t ep1, ep2, ep3;

    memset(&env, 0, sizeof(env));
    env.next_tx = 100;
    env.next_gen = 1;
    env.rs_backend.context = &env;
    env.rs_backend.copy_label_from_caller = rs_copy_label_cb;
    env.rs_backend.ds_publish_endpoint = rs_ds_pub_ep_cb;
    env.rs_backend.ds_unpublish = rs_ds_unpub_cb;
    env.rs_backend.ds_purge_owner = rs_ds_purge_cb;

    COORDINATOR_EXPECT(rs_state_initialize(&env.rs, SVC_TEST_RS_EP, SVC_TEST_PM_EP));
    COORDINATOR_EXPECT(pm_table_initialize(&env.table) == PM_MODEL_OK);
    COORDINATOR_EXPECT(
        pm_coordinator_initialize(&env.coordinator, &env.table, &bindings)
            == PM_COORDINATOR_OK
    );

    memset(&sealed, 0, sizeof(sealed));
    sealed.type = IPC_TYPE_KERNEL_NOTIFICATION;
    sealed.source = ENDPOINT_NONE;
    wr_u64(sealed.payload, KERNEL_EVENT_BOOTSTRAP_SEALED);
    COORDINATOR_EXPECT(pm_enable_runtime(&env.table, &sealed) == PM_MODEL_OK);

    /* Create init (PID 1), root admin (PID 2), and unprivileged user (PID 3, euid=1000). */
    COORDINATOR_EXPECT(pm_begin_init_named(&env.table, &cmd, &init_h, &pid) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_reserve_kernel(&env.table, init_h, 1) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_image(&env.table, init_h, 2) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_freeze_mappings(&env.table, init_h, 3, 4) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_descriptors(&env.table, init_h, 5) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_execution(&env.table, init_h, 6, SVC_TEST_INIT_EP) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_commit_hidden(&env.table, init_h, 7) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_activate(&env.table, init_h, SVC_TEST_INIT_EP, &tok) == PM_MODEL_OK);

    COORDINATOR_EXPECT(pm_begin_spawn_named(&env.table, init_h, 11, &cmd, &admin_h, &pid) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_reserve_kernel(&env.table, admin_h, 12) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_image(&env.table, admin_h, 13) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_freeze_mappings(&env.table, admin_h, 14, 15) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_descriptors(&env.table, admin_h, 16) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_execution(&env.table, admin_h, 17, SVC_TEST_ADMIN_EP) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_commit_hidden(&env.table, admin_h, 18) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_activate(&env.table, admin_h, SVC_TEST_ADMIN_EP, &tok) == PM_MODEL_OK);

    COORDINATOR_EXPECT(pm_begin_spawn_named(&env.table, init_h, 21, &cmd, &user_h, &pid) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_reserve_kernel(&env.table, user_h, 22) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_image(&env.table, user_h, 23) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_freeze_mappings(&env.table, user_h, 24, 25) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_descriptors(&env.table, user_h, 26) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_prepare_execution(&env.table, user_h, 27, SVC_TEST_USER_EP) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_commit_hidden(&env.table, user_h, 28) == PM_MODEL_OK);
    COORDINATOR_EXPECT(pm_spawn_activate(&env.table, user_h, SVC_TEST_USER_EP, &tok) == PM_MODEL_OK);
    env.table.records[user_h.slot].ruid = 1000;
    env.table.records[user_h.slot].euid = 1000;

    /* 1. Non-root UP rejected with ACCESS */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    COORDINATOR_EXPECT(env.caller_len > PM_SERVICE_UP_HEADER_SIZE);
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_USER_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 1001;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    wr_u32(&msg.payload[20], RS_POLICY_DISCARD);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_ACCESS
    );

    /* 2. Root UP spawns incarnation 1, registers RUNNING in RS, publishes DS */
    msg.source = SVC_TEST_ADMIN_EP;
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid1 = rd_u64(&resp.message.payload[16]);
    ep1 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid1 == 4
        && ep1 != 0
        && resp.message.payload[24] == RS_STATE_RUNNING
        && resp.message.payload[25] == 0
        && resp.message.payload[26] == 2
        && rd_u32(&resp.message.payload[28]) == 1
        && env.ds_web_published
        && env.ds_web_endpoint == ep1
        && env.vfs_sync_count == 1
        && env.last_sync_ep == ep1
        && env.last_sync_flags == 0
        && env.last_sync_pgid == pid1
        && env.last_sync_sid == pid1
    );

    /* Non-root QUERY succeeds (read-only) */
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_USER_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 1002;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && rd_u64(&resp.message.payload[16]) == pid1
    );

    /* 3. Real fault exit on ep1 automatically reaps zombie, notifies RS, respawns ep2 != ep1 */
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == PM_COORDINATOR_OK
    );
    COORDINATOR_EXPECT(count_zombies(&env.table) == 0);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid2 = rd_u64(&resp.message.payload[16]);
    ep2 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid2 != pid1
        && ep2 != ep1
        && resp.message.payload[24] == RS_STATE_RUNNING
        && resp.message.payload[25] == 1
        && rd_u32(&resp.message.payload[28]) == 2
        && env.ds_web_published
        && env.ds_web_endpoint == ep2
    );

    /* 4. Root OP_RESTART performs rolling manual restart -> incarnation 3 (restarts=2/2) */
    msg.source = SVC_TEST_ADMIN_EP;
    wr_u32(&msg.payload[4], PM_SERVICE_OP_RESTART);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid3 = rd_u64(&resp.message.payload[16]);
    ep3 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid3 != pid2
        && ep3 != ep2
        && resp.message.payload[24] == RS_STATE_RUNNING
        && resp.message.payload[25] == 2
        && rd_u32(&resp.message.payload[28]) == 3
        && env.ds_web_endpoint == ep3
        && count_zombies(&env.table) == 0
    );

    /* 5. Third fault exceeds max_restarts=2 -> FAILED circuit breaker stops respawning */
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep3, 13)
            == PM_COORDINATOR_OK
    );
    COORDINATOR_EXPECT(count_zombies(&env.table) == 0 && !env.ds_web_published);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_QUERY);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && rd_u64(&resp.message.payload[16]) == 0
        && resp.message.payload[24] == RS_STATE_FAILED
        && resp.message.payload[25] == 3
    );

    /* Re-UP on FAILED service cleanly launches incarnation 4 with restarts reset to 0 */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 1003;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    wr_u32(&msg.payload[20], RS_POLICY_DISCARD);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid4 = rd_u64(&resp.message.payload[16]);
    COORDINATOR_EXPECT(pid4 != 0 && resp.message.payload[24] == RS_STATE_RUNNING && resp.message.payload[25] == 0);

    /* 6. Root OP_DOWN stops incarnation 4, purges DS, clears PM slot */
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 1004;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_DOWN);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && !env.ds_web_published
        && count_zombies(&env.table) == 0
    );
    wr_u32(&msg.payload[4], PM_SERVICE_OP_QUERY);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_NOT_FOUND
    );

    /* 6b. OP_UP rollback on VFS prepare failure leaves PM and RS clean */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    env.fail_next_vfs_prepare = true;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 10041;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    wr_u32(&msg.payload[20], RS_POLICY_DISCARD);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_NOT_FOUND
        && !env.ds_web_published
        && count_zombies(&env.table) == 0
    );

    /* 6c. Phase-2 CRASH_REPORT backend failure calls RS DOWN so label is NOT wedged in RESTARTING */
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    ep1 = rd_u32(&resp.message.payload[32]);
    env.fail_next_ds_publish = true;
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == PM_COORDINATOR_OK
        && count_zombies(&env.table) == 0
        && !env.ds_web_published
    );
    /* Fresh OP_UP must immediately succeed (RS was cleanly moved to STOPPED, not wedged). */
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    ep1 = rd_u32(&resp.message.payload[32]);

    /* 6d. Phase-2 spawn rejection calls RS DOWN and aligns PM last_rs_state to STOPPED */
    env.fail_next_vfs_prepare = true;
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == PM_COORDINATOR_OK
        && count_zombies(&env.table) == 0
    );
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 10042;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && resp.message.payload[24] == RS_STATE_STOPPED
    );

    /* 6e. Re-UP of a FAILED label with RS UP failure + deferred kill aligns RS to STOPPED */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 10043;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 0U); /* max_restarts = 0 -> immediate FAILED on fault */
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    ep1 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == PM_COORDINATOR_OK
    );
    env.fail_next_ds_publish = true;
    env.defer_next_kill = true;
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_STATE
    );
    {
        /* Complete the deferred kill on the rolled-back child via public fault exit and verify clean re-UP. */
        struct pm_process_handle rolled = env.coordinator.supervised[0].current_process;
        endpoint_t rolled_ep = env.table.records[rolled.slot].endpoint;

        COORDINATOR_EXPECT(
            env.coordinator.supervised[0].in_use
            && env.coordinator.supervised[0].stopping
            && pm_coordinator_fault_exit(
                &env.coordinator, &backend, &env, rolled_ep, 13
            ) == PM_COORDINATOR_OK
            && !env.coordinator.supervised[0].in_use
        );
    }

    /* 6f. PTRACE_KILL and CLOCK_SETTIME SIGALRM expiry both drain pending restarts immediately */
    wr_u32(&msg.payload[16], 2U); /* max_restarts = 2 */
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid1 = rd_u64(&resp.message.payload[16]);
    ep1 = rd_u32(&resp.message.payload[32]);
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_PTRACE;
    msg.reply_token = 10044;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_PTRACE_ATTACH);
    wr_u64(&msg.payload[8], pid1);
    COORDINATOR_EXPECT(
        pm_coordinator_ptrace_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    wr_u32(&msg.payload[4], PM_PTRACE_KILL);
    COORDINATOR_EXPECT(
        pm_coordinator_ptrace_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && !env.coordinator.pending_reincarnate
    );
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 10045;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid2 = rd_u64(&resp.message.payload[16]);
    ep2 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid2 != 0 && pid2 != pid1 && ep2 != ep1
        && resp.message.payload[24] == RS_STATE_RUNNING
        && resp.message.payload[25] == 1
        && env.ds_web_endpoint == ep2
    );

    /* Arm a CLOCK_REALTIME SIGALRM timer on ep2, then jump CLOCK_REALTIME past its deadline. */
    env.now_mono_ns = UINT64_C(1000000000);
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = PM_MESSAGE_TIMER;
    msg.reply_token = 10046;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_TIMER_CREATE);
    wr_u32(&msg.payload[8], PM_CLOCK_REALTIME);
    wr_u32(&msg.payload[12], KSIGALRM);
    COORDINATOR_EXPECT(
        pm_coordinator_timer_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    {
        uint32_t tid = rd_u32(&resp.message.payload[12]);

        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = PM_MESSAGE_TIMER;
        msg.reply_token = 10047;
        wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], PM_TIMER_SETTIME);
        wr_u32(&msg.payload[8], tid);
        wr_u32(&msg.payload[12], PM_TIMER_ABSTIME);
        wr_u64(&msg.payload[16], UINT64_C(5000000000)); /* 5s realtime */
        COORDINATOR_EXPECT(
            pm_coordinator_timer_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        );
    }
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_CLOCK;
    msg.reply_token = 10048;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_CLOCK_SETTIME);
    wr_u32(&msg.payload[8], PM_CLOCK_REALTIME);
    wr_u64(&msg.payload[16], 10U); /* 10s > 5s deadline -> fires SIGALRM immediately */
    COORDINATOR_EXPECT(
        pm_coordinator_timer_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && !env.coordinator.pending_reincarnate
    );
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 10049;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    pid3 = rd_u64(&resp.message.payload[16]);
    ep3 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid3 != 0 && pid3 != pid2 && ep3 != ep2
        && resp.message.payload[24] == RS_STATE_RUNNING
        && resp.message.payload[25] == 2
        && env.ds_web_endpoint == ep3
    );
    /* Tear down before Step 7 clean shutdown test. */
    wr_u32(&msg.payload[4], PM_SERVICE_OP_DOWN);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );

    /* 6.5. Core static services (BLK, TTY, MFS, NET, SCHED): registration, fault-exit
     * reincarnation with DS endpoint rotation + PM->VM UPDATE_BLK, rolling RESTART, and DOWN refusal. */
    env.coordinator.bindings.blk = SVC_TEST_BLK_EP;
    env.coordinator.bindings.tty = SVC_TEST_TTY_EP;
    env.coordinator.bindings.mfs = SVC_TEST_MFS_EP;
    env.coordinator.bindings.net = SVC_TEST_NET_EP;
    env.coordinator.bindings.sched = SVC_TEST_SCHED_EP;
    COORDINATOR_EXPECT(
        pm_coordinator_register_core_services(&env.coordinator, &backend, &env)
            == PM_COORDINATOR_OK
        && env.ds_blk_published && env.ds_blk_endpoint == SVC_TEST_BLK_EP
        && env.ds_tty_published && env.ds_tty_endpoint == SVC_TEST_TTY_EP
        && env.ds_mfs_published && env.ds_mfs_endpoint == SVC_TEST_MFS_EP
        && env.ds_net_published && env.ds_net_endpoint == SVC_TEST_NET_EP
        && env.ds_sched_published && env.ds_sched_endpoint == SVC_TEST_SCHED_EP
    );
    /* BLK fault triggers automatic reincarnation, PM -> VM UPDATE_BLK push, and DS rotation. */
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(
            &env.coordinator, &backend, &env, SVC_TEST_BLK_EP, 15
        ) == PM_COORDINATOR_OK
        && env.core_reincarnate_calls == 1U
        && env.vm_update_blk_calls == 1U
        && env.vm_last_blk_endpoint == ((UINT32_C(2) << ENDPOINT_SLOT_BITS) | UINT32_C(4))
        && env.ds_blk_published
        && env.ds_blk_endpoint == ((UINT32_C(2) << ENDPOINT_SLOT_BITS) | UINT32_C(4))
    );
    /* Core service hardware Sv39 page fault triggers automatic RS reincarnation + DS rotation. */
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(
            &env.coordinator, &backend, &env, SVC_TEST_NET_EP, 15
        ) == PM_COORDINATOR_OK
        && env.core_reincarnate_calls == 2U
        && env.ds_net_published
        && env.ds_net_endpoint == ((UINT32_C(2) << ENDPOINT_SLOT_BITS) | UINT32_C(7))
    );
    /* Core service DOWN is refused with ACCESS. */
    memcpy(env.caller_buf, "net", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 10051;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_DOWN);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_ACCESS
    );
    /* Core service rolling RESTART rotates generation again (gen 2 -> gen 3, gen 3 -> gen 4, gen 4 -> gen 5). */
    wr_u32(&msg.payload[4], PM_SERVICE_OP_RESTART);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && resp.message.payload[24] == RS_STATE_RUNNING
        && resp.message.payload[25] == 2U
        && rd_u32(&resp.message.payload[32])
            == ((UINT32_C(3) << ENDPOINT_SLOT_BITS) | UINT32_C(7))
        && env.ds_net_endpoint == ((UINT32_C(3) << ENDPOINT_SLOT_BITS) | UINT32_C(7))
    );
    /* Reach max_restarts = 4 (restarts=3/4, then 4/4); manual OP_RESTART beyond budget is
     * refused with STATE without tripping RS to FAILED while the core service stays live. */
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && resp.message.payload[25] == 3U
    );
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
        && resp.message.payload[25] == 4U
        && env.ds_net_endpoint == ((UINT32_C(5) << ENDPOINT_SLOT_BITS) | UINT32_C(7))
    );
    {
        uint32_t calls_before = env.core_reincarnate_calls;

        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_STATE
            && env.core_reincarnate_calls == calls_before
            && env.ds_net_published
            && env.ds_net_endpoint == ((UINT32_C(5) << ENDPOINT_SLOT_BITS) | UINT32_C(7))
        );
        /* A genuine 5th hardware fault trips RS to FAILED cleanly without calling reincarnate. */
        COORDINATOR_EXPECT(
            pm_coordinator_fault_exit(
                &env.coordinator, &backend, &env,
                ((UINT32_C(5) << ENDPOINT_SLOT_BITS) | UINT32_C(7)), 15
            ) == PM_COORDINATOR_OK
            && env.core_reincarnate_calls == calls_before
            && !env.ds_net_published
        );
        wr_u32(&msg.payload[4], PM_SERVICE_OP_QUERY);
        COORDINATOR_EXPECT(
            pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == PM_COORDINATOR_OK
            && resp.message.payload[24] == RS_STATE_FAILED
            && resp.message.payload[25] == 5U
        );
    }
    /* SCHED hardware fault rotates SCHED endpoint generation cleanly. */
    COORDINATOR_EXPECT(
        pm_coordinator_fault_exit(
            &env.coordinator, &backend, &env, SVC_TEST_SCHED_EP, 15
        ) == PM_COORDINATOR_OK
        && env.ds_sched_published
        && env.ds_sched_endpoint == ((UINT32_C(2) << ENDPOINT_SLOT_BITS) | UINT32_C(9))
    );

    /* 7. Re-UP then immediate SHUTDOWN notifies RS SHUTDOWN without triggering restart storm */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SERVICE;
    msg.reply_token = 1005;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    COORDINATOR_EXPECT(
        pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == PM_RESULT_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 1006;
    wr_u32(&msg.payload[0], PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], PM_SHUTDOWN_POWEROFF);
    wr_u32(&msg.payload[8], PM_SHUTDOWN_FLAG_IMMEDIATE);
    COORDINATOR_EXPECT(
        pm_coordinator_shutdown_request(&env.coordinator, &backend, &env, &msg, &resp)
            == PM_COORDINATOR_OK
        && env.rs_shutdown_calls == 1
        && env.system_shutdown_calls == 1
        && env.rs.shutting_down
    );
    return test_coordinator_service_live_update();
}
