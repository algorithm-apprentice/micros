#include "tests/host/pm_coordinator_test_internal.h"

#include "lib/spawn/spawn_request.h"
#include "micros/rs.h"
#include "servers/rs/rs_core.h"

#define SVC_TEST_PM_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(2))
#define SVC_TEST_VM_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(1))
#define SVC_TEST_TTY_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(3))
#define SVC_TEST_BLK_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(4))
#define SVC_TEST_VFS_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(5))
#define SVC_TEST_MFS_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(6))
#define SVC_TEST_NET_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(7))
#define SVC_TEST_SCHED_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(9))
#define SVC_TEST_RS_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(10))
#define SVC_TEST_INIT_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(12))
#define SVC_TEST_ADMIN_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(13))
#define SVC_TEST_USER_EP ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(14))

struct svc_grant_entry {
    bool active;
    micros_grant_t id;
    micros_endpoint_t target;
    uintptr_t address;
    size_t length;
};

struct svc_test_env {
    struct micros_pm_table table;
    struct micros_pm_coordinator coordinator;
    struct micros_rs_state rs;
    struct micros_rs_backend rs_backend;
    uint64_t next_tx;
    uint32_t next_gen;
    micros_grant_t next_grant;
    struct svc_grant_entry grants[16];
    uint8_t caller_buf[1024];
    size_t caller_len;
    micros_endpoint_t ds_web_endpoint;
    bool ds_web_published;
    micros_endpoint_t ds_blk_endpoint;
    bool ds_blk_published;
    micros_endpoint_t ds_tty_endpoint;
    bool ds_tty_published;
    micros_endpoint_t ds_mfs_endpoint;
    bool ds_mfs_published;
    micros_endpoint_t ds_net_endpoint;
    bool ds_net_published;
    micros_endpoint_t ds_sched_endpoint;
    bool ds_sched_published;
    uint32_t vm_update_blk_calls;
    micros_endpoint_t vm_last_blk_endpoint;
    uint32_t core_reincarnate_calls;
    uint32_t rs_shutdown_calls;
    uint32_t system_shutdown_calls;
    bool fail_next_vfs_prepare;
    bool fail_next_ds_publish;
    bool defer_next_kill;
    uint32_t vfs_sync_count;
    micros_endpoint_t last_sync_ep;
    uint32_t last_sync_flags;
    uint64_t last_sync_pgid;
    uint64_t last_sync_sid;
    uint64_t now_mono_ns;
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
    void *ctx, micros_endpoint_t caller, micros_grant_t grant, uint8_t *dst, size_t len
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
    void *ctx, const char *key, size_t key_len, micros_endpoint_t owner,
    micros_endpoint_t value, bool replace_owner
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

static bool rs_ds_purge_cb(void *ctx, micros_endpoint_t owner)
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
    void *ctx, micros_endpoint_t old_ep, struct micros_pm_reincarnate_result *res
)
{
    struct svc_test_env *env = ctx;
    uint32_t slot = old_ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    uint32_t gen = (old_ep >> MICROS_ENDPOINT_SLOT_BITS) + 1U;

    ++env->core_reincarnate_calls;
    memset(res, 0, sizeof(*res));
    res->version = MICROS_PM_REINCARNATE_RESULT_VERSION;
    res->size = MICROS_PM_REINCARNATE_RESULT_SIZE;
    res->endpoint = (gen << MICROS_ENDPOINT_SLOT_BITS) | slot;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_reserve(void *ctx, struct micros_pm_reservation_result *res)
{
    struct svc_test_env *env = ctx;
    memset(res, 0, sizeof(*res));
    res->version = MICROS_PM_RESERVATION_VERSION;
    res->size = MICROS_PM_RESERVATION_SIZE;
    res->transaction = ++env->next_tx;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_abort(void *ctx, uint64_t tx)
{
    (void)ctx;
    (void)tx;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_prepare_exec(
    void *ctx, uint64_t tx, uint64_t load_tok, uint64_t gen,
    struct micros_pm_prepared_result *res
)
{
    struct svc_test_env *env = ctx;
    (void)tx;
    (void)load_tok;
    (void)gen;
    memset(res, 0, sizeof(*res));
    res->version = MICROS_PM_PREPARED_VERSION;
    res->size = MICROS_PM_PREPARED_SIZE;
    res->prepared_token = ++env->next_tx;
    ++env->next_gen;
    res->endpoint = (env->next_gen << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(16);
    return MICROS_SYSCALL_ABI_OK;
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
    return MICROS_SYSCALL_ABI_OK;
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
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_exit_begin(
    void *ctx, micros_endpoint_t ep, struct micros_pm_exit_begin_result *res
)
{
    struct svc_test_env *env = ctx;
    (void)ep;
    memset(res, 0, sizeof(*res));
    res->version = MICROS_PM_EXIT_BEGIN_VERSION;
    res->size = MICROS_PM_EXIT_BEGIN_SIZE;
    res->exit_token = ++env->next_tx;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_kill_begin(
    void *ctx, micros_endpoint_t ep, struct micros_pm_exit_begin_result *res
)
{
    struct svc_test_env *env = ctx;

    if (env->defer_next_kill) {
        env->defer_next_kill = false;
        return MICROS_SYSCALL_ABI_STATE;
    }
    return mock_exit_begin(ctx, ep, res);
}

static micros_runtime_result_t mock_signal_stop(
    void *ctx, micros_endpoint_t ep, bool stop
)
{
    (void)ctx;
    (void)ep;
    (void)stop;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_clock_read(
    void *ctx, micros_endpoint_t ep, struct micros_pm_clock_info *res
)
{
    struct svc_test_env *env = ctx;
    (void)ep;
    memset(res, 0, sizeof(*res));
    res->version = MICROS_PM_CLOCK_INFO_VERSION;
    res->size = MICROS_PM_CLOCK_INFO_SIZE;
    res->monotonic_ns = env->now_mono_ns;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_timer_arm(void *ctx, uint64_t deadline_ns)
{
    (void)ctx;
    (void)deadline_ns;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_exit_detach(void *ctx, uint64_t tok, micros_endpoint_t ep)
{
    (void)ctx;
    (void)tok;
    (void)ep;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_release(void *ctx, uint64_t tok)
{
    (void)ctx;
    (void)tok;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_grant_create(
    void *ctx, micros_endpoint_t target, uintptr_t addr, size_t len, uint32_t perms,
    micros_grant_t *out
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
            return MICROS_SYSCALL_ABI_OK;
        }
    }
    return MICROS_SYSCALL_ABI_CAPACITY;
}

static micros_runtime_result_t mock_grant_revoke(void *ctx, micros_grant_t g)
{
    struct svc_test_env *env = ctx;
    for (size_t i = 0; i < 16; ++i) {
        if (env->grants[i].active && env->grants[i].id == g) {
            env->grants[i].active = false;
            return MICROS_SYSCALL_ABI_OK;
        }
    }
    return MICROS_SYSCALL_ABI_STALE_GRANT;
}

static micros_runtime_result_t mock_grant_copy_from(
    void *ctx, micros_endpoint_t source, micros_grant_t grant, size_t off, uintptr_t dst, size_t len
)
{
    struct svc_test_env *env = ctx;
    (void)source;
    if (grant != 99U || off + len > env->caller_len) {
        return MICROS_SYSCALL_ABI_STALE_GRANT;
    }
    memcpy((void *)dst, env->caller_buf + off, len);
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_call(
    void *ctx, micros_endpoint_t target, struct micros_ipc_message *msg
)
{
    struct svc_test_env *env = ctx;

    if (target == SVC_TEST_RS_EP) {
        struct micros_ipc_message req = *msg;
        struct micros_ipc_message rep;

        req.source = SVC_TEST_PM_EP;
        if (req.type == MICROS_RS_MESSAGE_SHUTDOWN) {
            ++env->rs_shutdown_calls;
        }
        micros_rs_handle_request(&env->rs, &env->rs_backend, &req, &rep);
        rep.source = SVC_TEST_RS_EP;
        rep.reply_token = 0;
        *msg = rep;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (target == SVC_TEST_VFS_EP) {
        uint32_t cmd = rd_u32(&msg->payload[4]);
        struct micros_ipc_message rep;

        memset(&rep, 0, sizeof(rep));
        rep.source = SVC_TEST_VFS_EP;
        rep.type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
        wr_u32(&rep.payload[0], MICROS_VFS_PROTOCOL_VERSION);
        wr_u32(&rep.payload[4], cmd);
        if (cmd == MICROS_VFS_CONTROL_PREPARE_IMAGE) {
            if (env->fail_next_vfs_prepare) {
                env->fail_next_vfs_prepare = false;
                wr_u32(&rep.payload[8], (uint32_t)(int32_t)MICROS_VFS_CONTROL_RESULT_NOT_FOUND);
            } else {
                uint64_t req_info = rd_u64(&msg->payload[32]);
                uint32_t req_sz = (uint32_t)(req_info >> 32);

                wr_u32(&rep.payload[8], (uint32_t)(int32_t)MICROS_VFS_CONTROL_RESULT_OK);
                wr_u64(&rep.payload[16], ++env->next_tx);
                wr_u64(&rep.payload[24], (UINT64_C(4096) << 32) | 501U);
                wr_u64(&rep.payload[32], ((uint64_t)req_sz << 32) | 502U);
            }
        } else if (cmd == MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS) {
            wr_u32(&rep.payload[8], (uint32_t)(int32_t)MICROS_VFS_CONTROL_RESULT_OK);
            wr_u64(&rep.payload[16], ++env->next_tx);
        } else if (cmd == MICROS_VFS_CONTROL_SYNC_JOB_STATE) {
            uint64_t arg1 = rd_u64(&msg->payload[16]);

            ++env->vfs_sync_count;
            env->last_sync_ep = (micros_endpoint_t)(arg1 & UINT32_MAX);
            env->last_sync_flags = (uint32_t)(arg1 >> 32);
            env->last_sync_pgid = rd_u64(&msg->payload[24]);
            env->last_sync_sid = rd_u64(&msg->payload[32]);
            wr_u32(&rep.payload[8], (uint32_t)(int32_t)MICROS_VFS_CONTROL_RESULT_OK);
        } else {
            wr_u32(&rep.payload[8], (uint32_t)(int32_t)MICROS_VFS_CONTROL_RESULT_OK);
        }
        *msg = rep;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (target == SVC_TEST_VM_EP) {
        uint32_t cmd = rd_u32(&msg->payload[4]);
        struct micros_ipc_message rep;

        memset(&rep, 0, sizeof(rep));
        rep.source = SVC_TEST_VM_EP;
        rep.type = MICROS_VM_MESSAGE_PM_CONTROL_RESULT;
        wr_u32(&rep.payload[0], MICROS_VM_CONTROL_PROTOCOL_VERSION);
        wr_u32(&rep.payload[4], cmd);
        wr_u32(&rep.payload[8], (uint32_t)(int32_t)MICROS_VM_CONTROL_RESULT_OK);
        if (cmd == MICROS_VM_CONTROL_UPDATE_BLK) {
            ++env->vm_update_blk_calls;
            env->vm_last_blk_endpoint = (micros_endpoint_t)rd_u64(&msg->payload[8]);
        } else if (cmd == MICROS_VM_CONTROL_LOAD) {
            struct micros_spawn_request dec;
            struct micros_spawn_stack_layout lay;
            uint32_t req_sz = (uint32_t)(rd_u64(&msg->payload[32]) >> 32);

            if (micros_spawn_request_decode(env->coordinator.request_bytes, req_sz, &dec)
                != MICROS_SPAWN_REQUEST_OK
                || micros_spawn_stack_layout_plan(&dec, &lay) != MICROS_SPAWN_STACK_LAYOUT_OK) {
                return MICROS_SYSCALL_ABI_STATE;
            }
            wr_u64(&rep.payload[16], ++env->next_tx);
            wr_u64(&rep.payload[24], ++env->next_tx);
            wr_u64(&rep.payload[32], MICROS_APPLICATION_ENTRY);
            wr_u64(&rep.payload[40], MICROS_APPLICATION_STACK_TOP - lay.occupied_size);
        }
        *msg = rep;
        return MICROS_SYSCALL_ABI_OK;
    }
    return MICROS_SYSCALL_ABI_ARGUMENT;
}

static micros_runtime_result_t mock_reply(
    void *ctx, uint64_t tok, const struct micros_ipc_message *msg
)
{
    (void)ctx;
    (void)tok;
    (void)msg;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t mock_sys_shutdown(void *ctx, uint32_t mode)
{
    struct svc_test_env *env = ctx;
    (void)mode;
    ++env->system_shutdown_calls;
    return MICROS_SYSCALL_ABI_OK;
}

static size_t build_up_payload(uint8_t *buf, size_t cap, const char *label, const char *path)
{
    size_t l = strlen(label);
    size_t pl = strlen(path);
    size_t cmd_len = (pl + 1U) * 2U;

    if (MICROS_PM_SERVICE_UP_HEADER_SIZE + cmd_len > cap) {
        return 0;
    }
    memset(buf, 0, cap);
    memcpy(buf, label, l);
    buf[32] = (uint8_t)l;
    buf[33] = 1U;
    buf[34] = (uint8_t)cmd_len;
    buf[35] = (uint8_t)(cmd_len >> 8);
    memcpy(buf + MICROS_PM_SERVICE_UP_HEADER_SIZE, path, pl + 1U);
    memcpy(buf + MICROS_PM_SERVICE_UP_HEADER_SIZE + pl + 1U, path, pl + 1U);
    return MICROS_PM_SERVICE_UP_HEADER_SIZE + cmd_len;
}

static uint32_t count_zombies(const struct micros_pm_table *table)
{
    uint32_t n = 0;
    for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
        if (table->records[i].state == MICROS_PM_PROCESS_ZOMBIE) {
            ++n;
        }
    }
    return n;
}

bool test_coordinator_service_supervision(void)
{
    struct svc_test_env env;
    struct micros_pm_coordinator_bindings bindings = {
        .self = SVC_TEST_PM_EP,
        .vm = SVC_TEST_VM_EP,
        .vfs = SVC_TEST_VFS_EP,
        .rs = SVC_TEST_RS_EP,
    };
    const struct micros_pm_coordinator_backend backend = {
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
    struct micros_ipc_message sealed;
    struct micros_pm_process_handle init_h, admin_h, user_h;
    struct micros_pm_command_name cmd = {.length = 4, .bytes = "init"};
    uint64_t pid = 0;
    uint64_t tok = 0;
    struct micros_ipc_message msg;
    struct micros_pm_coordinator_response resp;
    uint64_t pid1, pid2, pid3, pid4;
    micros_endpoint_t ep1, ep2, ep3;

    memset(&env, 0, sizeof(env));
    env.next_tx = 100;
    env.next_gen = 1;
    env.rs_backend.context = &env;
    env.rs_backend.copy_label_from_caller = rs_copy_label_cb;
    env.rs_backend.ds_publish_endpoint = rs_ds_pub_ep_cb;
    env.rs_backend.ds_unpublish = rs_ds_unpub_cb;
    env.rs_backend.ds_purge_owner = rs_ds_purge_cb;

    COORDINATOR_EXPECT(micros_rs_state_initialize(&env.rs, SVC_TEST_RS_EP, SVC_TEST_PM_EP));
    COORDINATOR_EXPECT(micros_pm_table_initialize(&env.table) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_initialize(&env.coordinator, &env.table, &bindings)
            == MICROS_PM_COORDINATOR_OK
    );

    memset(&sealed, 0, sizeof(sealed));
    sealed.type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION;
    sealed.source = MICROS_ENDPOINT_NONE;
    wr_u64(sealed.payload, MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED);
    COORDINATOR_EXPECT(micros_pm_enable_runtime(&env.table, &sealed) == MICROS_PM_MODEL_OK);

    /* Create init (PID 1), root admin (PID 2), and unprivileged user (PID 3, euid=1000). */
    COORDINATOR_EXPECT(micros_pm_begin_init_named(&env.table, &cmd, &init_h, &pid) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_reserve_kernel(&env.table, init_h, 1) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_image(&env.table, init_h, 2) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_freeze_mappings(&env.table, init_h, 3, 4) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_descriptors(&env.table, init_h, 5) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_execution(&env.table, init_h, 6, SVC_TEST_INIT_EP) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_commit_hidden(&env.table, init_h, 7) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_activate(&env.table, init_h, SVC_TEST_INIT_EP, &tok) == MICROS_PM_MODEL_OK);

    COORDINATOR_EXPECT(micros_pm_begin_spawn_named(&env.table, init_h, 11, &cmd, &admin_h, &pid) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_reserve_kernel(&env.table, admin_h, 12) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_image(&env.table, admin_h, 13) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_freeze_mappings(&env.table, admin_h, 14, 15) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_descriptors(&env.table, admin_h, 16) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_execution(&env.table, admin_h, 17, SVC_TEST_ADMIN_EP) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_commit_hidden(&env.table, admin_h, 18) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_activate(&env.table, admin_h, SVC_TEST_ADMIN_EP, &tok) == MICROS_PM_MODEL_OK);

    COORDINATOR_EXPECT(micros_pm_begin_spawn_named(&env.table, init_h, 21, &cmd, &user_h, &pid) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_reserve_kernel(&env.table, user_h, 22) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_image(&env.table, user_h, 23) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_freeze_mappings(&env.table, user_h, 24, 25) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_descriptors(&env.table, user_h, 26) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_prepare_execution(&env.table, user_h, 27, SVC_TEST_USER_EP) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_commit_hidden(&env.table, user_h, 28) == MICROS_PM_MODEL_OK);
    COORDINATOR_EXPECT(micros_pm_spawn_activate(&env.table, user_h, SVC_TEST_USER_EP, &tok) == MICROS_PM_MODEL_OK);
    env.table.records[user_h.slot].ruid = 1000;
    env.table.records[user_h.slot].euid = 1000;

    /* 1. Non-root UP rejected with ACCESS */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    COORDINATOR_EXPECT(env.caller_len > MICROS_PM_SERVICE_UP_HEADER_SIZE);
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_USER_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 1001;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    wr_u32(&msg.payload[20], MICROS_RS_POLICY_DISCARD);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );

    /* 2. Root UP spawns incarnation 1, registers RUNNING in RS, publishes DS */
    msg.source = SVC_TEST_ADMIN_EP;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    pid1 = rd_u64(&resp.message.payload[16]);
    ep1 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid1 == 4
        && ep1 != 0
        && resp.message.payload[24] == MICROS_RS_STATE_RUNNING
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
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 1002;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && rd_u64(&resp.message.payload[16]) == pid1
    );

    /* 3. Real fault exit on ep1 automatically reaps zombie, notifies RS, respawns ep2 != ep1 */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == MICROS_PM_COORDINATOR_OK
    );
    COORDINATOR_EXPECT(count_zombies(&env.table) == 0);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    pid2 = rd_u64(&resp.message.payload[16]);
    ep2 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid2 != pid1
        && ep2 != ep1
        && resp.message.payload[24] == MICROS_RS_STATE_RUNNING
        && resp.message.payload[25] == 1
        && rd_u32(&resp.message.payload[28]) == 2
        && env.ds_web_published
        && env.ds_web_endpoint == ep2
    );

    /* 4. Root OP_RESTART performs rolling manual restart -> incarnation 3 (restarts=2/2) */
    msg.source = SVC_TEST_ADMIN_EP;
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_RESTART);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    pid3 = rd_u64(&resp.message.payload[16]);
    ep3 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid3 != pid2
        && ep3 != ep2
        && resp.message.payload[24] == MICROS_RS_STATE_RUNNING
        && resp.message.payload[25] == 2
        && rd_u32(&resp.message.payload[28]) == 3
        && env.ds_web_endpoint == ep3
        && count_zombies(&env.table) == 0
    );

    /* 5. Third fault exceeds max_restarts=2 -> FAILED circuit breaker stops respawning */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep3, 13)
            == MICROS_PM_COORDINATOR_OK
    );
    COORDINATOR_EXPECT(count_zombies(&env.table) == 0 && !env.ds_web_published);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_QUERY);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && rd_u64(&resp.message.payload[16]) == 0
        && resp.message.payload[24] == MICROS_RS_STATE_FAILED
        && resp.message.payload[25] == 3
    );

    /* Re-UP on FAILED service cleanly launches incarnation 4 with restarts reset to 0 */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 1003;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    wr_u32(&msg.payload[20], MICROS_RS_POLICY_DISCARD);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    pid4 = rd_u64(&resp.message.payload[16]);
    COORDINATOR_EXPECT(pid4 != 0 && resp.message.payload[24] == MICROS_RS_STATE_RUNNING && resp.message.payload[25] == 0);

    /* 6. Root OP_DOWN stops incarnation 4, purges DS, clears PM slot */
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 1004;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_DOWN);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && !env.ds_web_published
        && count_zombies(&env.table) == 0
    );
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_QUERY);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_NOT_FOUND
    );

    /* 6b. OP_UP rollback on VFS prepare failure leaves PM and RS clean */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    env.fail_next_vfs_prepare = true;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 10041;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    wr_u32(&msg.payload[20], MICROS_RS_POLICY_DISCARD);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_NOT_FOUND
        && !env.ds_web_published
        && count_zombies(&env.table) == 0
    );

    /* 6c. Phase-2 CRASH_REPORT backend failure calls RS DOWN so label is NOT wedged in RESTARTING */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    ep1 = rd_u32(&resp.message.payload[32]);
    env.fail_next_ds_publish = true;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == MICROS_PM_COORDINATOR_OK
        && count_zombies(&env.table) == 0
        && !env.ds_web_published
    );
    /* Fresh OP_UP must immediately succeed (RS was cleanly moved to STOPPED, not wedged). */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    ep1 = rd_u32(&resp.message.payload[32]);

    /* 6d. Phase-2 spawn rejection calls RS DOWN and aligns PM last_rs_state to STOPPED */
    env.fail_next_vfs_prepare = true;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == MICROS_PM_COORDINATOR_OK
        && count_zombies(&env.table) == 0
    );
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 10042;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && resp.message.payload[24] == MICROS_RS_STATE_STOPPED
    );

    /* 6e. Re-UP of a FAILED label with RS UP failure + deferred kill aligns RS to STOPPED */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 10043;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 0U); /* max_restarts = 0 -> immediate FAILED on fault */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    ep1 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(&env.coordinator, &backend, &env, ep1, 13)
            == MICROS_PM_COORDINATOR_OK
    );
    env.fail_next_ds_publish = true;
    env.defer_next_kill = true;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_STATE
    );
    {
        /* Complete the deferred kill on the rolled-back child via public fault exit and verify clean re-UP. */
        struct micros_pm_process_handle rolled = env.coordinator.supervised[0].current_process;
        micros_endpoint_t rolled_ep = env.table.records[rolled.slot].endpoint;

        COORDINATOR_EXPECT(
            env.coordinator.supervised[0].in_use
            && env.coordinator.supervised[0].stopping
            && micros_pm_coordinator_fault_exit(
                &env.coordinator, &backend, &env, rolled_ep, 13
            ) == MICROS_PM_COORDINATOR_OK
            && !env.coordinator.supervised[0].in_use
        );
    }

    /* 6f. PTRACE_KILL and CLOCK_SETTIME SIGALRM expiry both drain pending restarts immediately */
    wr_u32(&msg.payload[16], 2U); /* max_restarts = 2 */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    pid1 = rd_u64(&resp.message.payload[16]);
    ep1 = rd_u32(&resp.message.payload[32]);
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_PTRACE;
    msg.reply_token = 10044;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_PTRACE_ATTACH);
    wr_u64(&msg.payload[8], pid1);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    wr_u32(&msg.payload[4], MICROS_PM_PTRACE_KILL);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_ptrace_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && !env.coordinator.pending_reincarnate
    );
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 10045;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    pid2 = rd_u64(&resp.message.payload[16]);
    ep2 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid2 != 0 && pid2 != pid1 && ep2 != ep1
        && resp.message.payload[24] == MICROS_RS_STATE_RUNNING
        && resp.message.payload[25] == 1
        && env.ds_web_endpoint == ep2
    );

    /* Arm a CLOCK_REALTIME SIGALRM timer on ep2, then jump CLOCK_REALTIME past its deadline. */
    env.now_mono_ns = UINT64_C(1000000000);
    memset(&msg, 0, sizeof(msg));
    msg.source = ep2;
    msg.type = MICROS_PM_MESSAGE_TIMER;
    msg.reply_token = 10046;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_TIMER_CREATE);
    wr_u32(&msg.payload[8], MICROS_CLOCK_REALTIME);
    wr_u32(&msg.payload[12], MICROS_SIGALRM);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    {
        uint32_t tid = rd_u32(&resp.message.payload[12]);

        memset(&msg, 0, sizeof(msg));
        msg.source = ep2;
        msg.type = MICROS_PM_MESSAGE_TIMER;
        msg.reply_token = 10047;
        wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr_u32(&msg.payload[4], MICROS_PM_TIMER_SETTIME);
        wr_u32(&msg.payload[8], tid);
        wr_u32(&msg.payload[12], MICROS_TIMER_ABSTIME);
        wr_u64(&msg.payload[16], UINT64_C(5000000000)); /* 5s realtime */
        COORDINATOR_EXPECT(
            micros_pm_coordinator_timer_request(&env.coordinator, &backend, &env, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        );
    }
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_CLOCK;
    msg.reply_token = 10048;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_CLOCK_SETTIME);
    wr_u32(&msg.payload[8], MICROS_CLOCK_REALTIME);
    wr_u64(&msg.payload[16], 10U); /* 10s > 5s deadline -> fires SIGALRM immediately */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_timer_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && !env.coordinator.pending_reincarnate
    );
    memcpy(env.caller_buf, "web", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 10049;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_QUERY);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    pid3 = rd_u64(&resp.message.payload[16]);
    ep3 = rd_u32(&resp.message.payload[32]);
    COORDINATOR_EXPECT(
        pid3 != 0 && pid3 != pid2 && ep3 != ep2
        && resp.message.payload[24] == MICROS_RS_STATE_RUNNING
        && resp.message.payload[25] == 2
        && env.ds_web_endpoint == ep3
    );
    /* Tear down before Step 7 clean shutdown test. */
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_DOWN);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );

    /* 6.5. Core static services (BLK, TTY, MFS, NET, SCHED): registration, fault-exit
     * reincarnation with DS endpoint rotation + PM->VM UPDATE_BLK, rolling RESTART, and DOWN refusal. */
    env.coordinator.bindings.blk = SVC_TEST_BLK_EP;
    env.coordinator.bindings.tty = SVC_TEST_TTY_EP;
    env.coordinator.bindings.mfs = SVC_TEST_MFS_EP;
    env.coordinator.bindings.net = SVC_TEST_NET_EP;
    env.coordinator.bindings.sched = SVC_TEST_SCHED_EP;
    COORDINATOR_EXPECT(
        micros_pm_coordinator_register_core_services(&env.coordinator, &backend, &env)
            == MICROS_PM_COORDINATOR_OK
        && env.ds_blk_published && env.ds_blk_endpoint == SVC_TEST_BLK_EP
        && env.ds_tty_published && env.ds_tty_endpoint == SVC_TEST_TTY_EP
        && env.ds_mfs_published && env.ds_mfs_endpoint == SVC_TEST_MFS_EP
        && env.ds_net_published && env.ds_net_endpoint == SVC_TEST_NET_EP
        && env.ds_sched_published && env.ds_sched_endpoint == SVC_TEST_SCHED_EP
    );
    /* BLK fault triggers automatic reincarnation, PM -> VM UPDATE_BLK push, and DS rotation. */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &env.coordinator, &backend, &env, SVC_TEST_BLK_EP, 15
        ) == MICROS_PM_COORDINATOR_OK
        && env.core_reincarnate_calls == 1U
        && env.vm_update_blk_calls == 1U
        && env.vm_last_blk_endpoint == ((UINT32_C(2) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(4))
        && env.ds_blk_published
        && env.ds_blk_endpoint == ((UINT32_C(2) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(4))
    );
    /* Core service hardware Sv39 page fault triggers automatic RS reincarnation + DS rotation. */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &env.coordinator, &backend, &env, SVC_TEST_NET_EP, 15
        ) == MICROS_PM_COORDINATOR_OK
        && env.core_reincarnate_calls == 2U
        && env.ds_net_published
        && env.ds_net_endpoint == ((UINT32_C(2) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(7))
    );
    /* Core service DOWN is refused with ACCESS. */
    memcpy(env.caller_buf, "net", 3);
    env.caller_len = 3;
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 10051;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_DOWN);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], 3U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS
    );
    /* Core service rolling RESTART rotates generation again (gen 2 -> gen 3, gen 3 -> gen 4, gen 4 -> gen 5). */
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_RESTART);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && resp.message.payload[24] == MICROS_RS_STATE_RUNNING
        && resp.message.payload[25] == 2U
        && rd_u32(&resp.message.payload[32])
            == ((UINT32_C(3) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(7))
        && env.ds_net_endpoint == ((UINT32_C(3) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(7))
    );
    /* Reach max_restarts = 4 (restarts=3/4, then 4/4); manual OP_RESTART beyond budget is
     * refused with STATE without tripping RS to FAILED while the core service stays live. */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && resp.message.payload[25] == 3U
    );
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
        && resp.message.payload[25] == 4U
        && env.ds_net_endpoint == ((UINT32_C(5) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(7))
    );
    {
        uint32_t calls_before = env.core_reincarnate_calls;

        COORDINATOR_EXPECT(
            micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_STATE
            && env.core_reincarnate_calls == calls_before
            && env.ds_net_published
            && env.ds_net_endpoint == ((UINT32_C(5) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(7))
        );
        /* A genuine 5th hardware fault trips RS to FAILED cleanly without calling reincarnate. */
        COORDINATOR_EXPECT(
            micros_pm_coordinator_fault_exit(
                &env.coordinator, &backend, &env,
                ((UINT32_C(5) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(7)), 15
            ) == MICROS_PM_COORDINATOR_OK
            && env.core_reincarnate_calls == calls_before
            && !env.ds_net_published
        );
        wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_QUERY);
        COORDINATOR_EXPECT(
            micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
                == MICROS_PM_COORDINATOR_OK
            && resp.message.payload[24] == MICROS_RS_STATE_FAILED
            && resp.message.payload[25] == 5U
        );
    }
    /* SCHED hardware fault rotates SCHED endpoint generation cleanly. */
    COORDINATOR_EXPECT(
        micros_pm_coordinator_fault_exit(
            &env.coordinator, &backend, &env, SVC_TEST_SCHED_EP, 15
        ) == MICROS_PM_COORDINATOR_OK
        && env.ds_sched_published
        && env.ds_sched_endpoint == ((UINT32_C(2) << MICROS_ENDPOINT_SLOT_BITS) | UINT32_C(9))
    );

    /* 7. Re-UP then immediate SHUTDOWN notifies RS SHUTDOWN without triggering restart storm */
    env.caller_len = build_up_payload(env.caller_buf, sizeof(env.caller_buf), "web", "/bin/httpd");
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SERVICE;
    msg.reply_token = 1005;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SERVICE_OP_UP);
    wr_u32(&msg.payload[8], 99U);
    wr_u32(&msg.payload[12], (uint32_t)env.caller_len);
    wr_u32(&msg.payload[16], 2U);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_service_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && (int32_t)rd_u32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK
    );
    memset(&msg, 0, sizeof(msg));
    msg.source = SVC_TEST_ADMIN_EP;
    msg.type = MICROS_PM_MESSAGE_SHUTDOWN;
    msg.reply_token = 1006;
    wr_u32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr_u32(&msg.payload[4], MICROS_PM_SHUTDOWN_POWEROFF);
    wr_u32(&msg.payload[8], MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE);
    COORDINATOR_EXPECT(
        micros_pm_coordinator_shutdown_request(&env.coordinator, &backend, &env, &msg, &resp)
            == MICROS_PM_COORDINATOR_OK
        && env.rs_shutdown_calls == 1
        && env.system_shutdown_calls == 1
        && env.rs.shutting_down
    );
    return true;
}
