#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "micros/application_client.h"
#include "micros/device_control.h"
#include "micros/irq.h"
#include "micros/rs.h"

static const char *rs_state_str(uint8_t st)
{
    switch (st) {
    case RS_STATE_STARTING: return "starting";
    case RS_STATE_RUNNING: return "running";
    case RS_STATE_RESTARTING: return "restarting";
    case RS_STATE_STOPPED: return "stopped";
    case RS_STATE_FAILED: return "failed";
    case RS_STATE_UPDATING: return "updating";
    default: return "unknown";
    }
}

static const char *lu_abort_str(uint32_t reason)
{
    switch (reason) {
    case PM_LU_ABORT_SPAWN_FAILED: return "spawn failed";
    case PM_LU_ABORT_CANDIDATE_DIED: return "candidate exited or crashed";
    case PM_LU_ABORT_REFUSED: return "refused by live service";
    case PM_LU_ABORT_REJECTED: return "rejected by candidate";
    case PM_LU_ABORT_TIMEOUT: return "timeout";
    case PM_LU_ABORT_STATE_TOO_BIG: return "state too large";
    case PM_LU_ABORT_GRANT: return "grant error";
    case PM_LU_ABORT_RS_BACKEND: return "RS backend error";
    case PM_LU_ABORT_OLD_DIED: return "live service died";
    case PM_LU_ABORT_SHUTDOWN: return "system shutdown";
    default: return "rolled back";
    }
}

static const char *pm_err_str(enum pm_result r)
{
    switch (r) {
    case PM_RESULT_ACCESS: return "permission denied";
    case PM_RESULT_NOT_FOUND: return "not found";
    case PM_RESULT_NO_SPACE: return "no space";
    case PM_RESULT_STATE: return "invalid state";
    case PM_RESULT_BUSY: return "busy";
    case PM_RESULT_EXECUTABLE: return "not executable";
    case PM_RESULT_MALFORMED: return "invalid arguments";
    case PM_RESULT_TOO_BIG: return "command too long";
    default: return "operation failed";
    }
}

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static int cmd_list(void)
{
    static char buf[1536];
    int fd = open("/proc/services", O_RDONLY);
    ssize_t n;

    if (fd < 0) {
        (void)fprintf(stderr, "service: cannot open /proc/services: %s\n", strerror(errno));
        return 1;
    }
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        if (fwrite(buf, 1U, (size_t)n, stdout) != (size_t)n) {
            (void)close(fd);
            return 1;
        }
    }
    (void)close(fd);
    return n < 0 ? 1 : 0;
}

static bool parse_u64_token(const char *start, const char *end, uint64_t *out)
{
    char tmp[32];
    size_t len = (size_t)(end - start);
    char *ep = NULL;
    unsigned long long val;

    if (len == 0U || len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, start, len);
    tmp[len] = '\0';
    errno = 0;
    val = strtoull(tmp, &ep, 0);
    if (errno != 0 || ep == tmp || *ep != '\0') {
        return false;
    }
    *out = (uint64_t)val;
    return true;
}

static bool parse_mmio_spec(const char *spec, struct rs_hw_policy *hw)
{
    const char *p = spec;
    const char *c1;
    const char *c2;
    const char *c3;
    uint64_t base = 0U;
    uint64_t len = 0U;
    uint64_t qoff = DEVICE_QUIESCE_NONE;
    uint64_t qval = 0U;

    c1 = strchr(p, ':');
    if (c1 == NULL || !parse_u64_token(p, c1, &base)) {
        return false;
    }
    p = c1 + 1;
    c2 = strchr(p, ':');
    if (c2 == NULL) {
        if (!parse_u64_token(p, p + strlen(p), &len)) {
            return false;
        }
    } else {
        if (!parse_u64_token(p, c2, &len)) {
            return false;
        }
        p = c2 + 1;
        c3 = strchr(p, ':');
        if (c3 == NULL || !parse_u64_token(p, c3, &qoff)) {
            return false;
        }
        p = c3 + 1;
        if (!parse_u64_token(p, p + strlen(p), &qval) || qoff > UINT32_MAX || qval > UINT32_MAX) {
            return false;
        }
    }
    if (base == 0U || len == 0U) {
        return false;
    }
    if (hw->mmio_base == 0U) {
        hw->mmio_base = base;
        hw->mmio_length = len;
        hw->quiesce_offset = (uint32_t)qoff;
        hw->quiesce_value = (uint32_t)qval;
    } else if (hw->mmio2_base == 0U) {
        hw->mmio2_base = base;
        hw->mmio2_length = len;
        hw->quiesce2_offset = (uint32_t)qoff;
        hw->quiesce2_value = (uint32_t)qval;
    } else {
        return false;
    }
    return true;
}

static int cmd_up(int argc, char **argv)
{
    uint8_t max_restarts = 3U;
    uint8_t policy = RS_POLICY_DISCARD;
    struct rs_hw_policy hw;
    bool has_hw = false;
    int i = 2;

    memset(&hw, 0, sizeof(hw));
    hw.quiesce_offset = DEVICE_QUIESCE_NONE;
    hw.quiesce2_offset = DEVICE_QUIESCE_NONE;

    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[i + 1], &end, 10);

            if (end == argv[i + 1] || *end != '\0' || v < 0 || v > 16) {
                (void)fprintf(stderr, "service: invalid -r value (0..16)\n");
                return 2;
            }
            max_restarts = (uint8_t)v;
            i += 2;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            if (strcmp(argv[i + 1], "discard") == 0) {
                policy = RS_POLICY_DISCARD;
            } else if (strcmp(argv[i + 1], "preserve") == 0) {
                policy = RS_POLICY_PRESERVE;
            } else {
                (void)fprintf(stderr, "service: invalid -p policy (discard|preserve)\n");
                return 2;
            }
            i += 2;
        } else if (strcmp(argv[i], "-M") == 0 && i + 1 < argc) {
            if (!parse_mmio_spec(argv[i + 1], &hw)) {
                (void)fprintf(stderr, "service: invalid -M <pa>:<len>[:<qoff>:<qval>]\n");
                return 2;
            }
            has_hw = true;
            i += 2;
        } else if (strcmp(argv[i], "-D") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[i + 1], &end, 10);

            if (end == argv[i + 1] || *end != '\0' || v < 0
                || v > (long)DEVICE_MAX_DMA_PAGES_PER_ENDPOINT) {
                (void)fprintf(stderr, "service: invalid -D value (0..%u)\n",
                              (unsigned)DEVICE_MAX_DMA_PAGES_PER_ENDPOINT);
                return 2;
            }
            hw.max_dma_pages = (uint32_t)v;
            has_hw = true;
            i += 2;
        } else if (strcmp(argv[i], "-I") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[i + 1], &end, 10);

            if (end == argv[i + 1] || *end != '\0' || v < 1 || v > (long)IRQ_SOURCE_MAX) {
                (void)fprintf(stderr, "service: invalid -I irq (1..%u)\n",
                              (unsigned)IRQ_SOURCE_MAX);
                return 2;
            }
            if (v < 32) {
                hw.irq_mask |= UINT32_C(1) << (uint32_t)v;
            } else {
                hw.irq_mask_hi |= UINT32_C(1) << (uint32_t)(v - 32);
            }
            has_hw = true;
            i += 2;
        } else {
            break;
        }
    }
    if (i + 2 > argc) {
        (void)fprintf(
            stderr,
            "usage: service up [-r MAX] [-p discard|preserve] [-M pa:len[:qoff:qval]] [-D pages] [-I irq] <label> <binary> [args...]\n"
        );
        return 2;
    }
    {
        const char *label = argv[i];
        const char *bin = argv[i + 1];
        size_t sv_argc = (size_t)(argc - (i + 1));
        const char *sv_argv[PM_SERVICE_MAX_ARGC];
        struct app_service_status st;
        struct app_pm_result pm_res;
        enum app_client_error err;

        if (sv_argc > PM_SERVICE_MAX_ARGC) {
            (void)fprintf(stderr, "service: too many arguments (max %u)\n",
                          (unsigned)PM_SERVICE_MAX_ARGC);
            return 2;
        }
        for (size_t k = 0U; k < sv_argc; ++k) {
            sv_argv[k] = argv[i + 1 + (int)k];
        }
        memset(&st, 0, sizeof(st));
        memset(&pm_res, 0, sizeof(pm_res));
        err = app_service_up_hw(
            label, bin, sv_argv, sv_argc, max_restarts, policy, has_hw ? &hw : NULL, &st, &pm_res
        );
        if (err != APP_CLIENT_OK) {
            (void)fprintf(stderr, "service: up %s: client error %d\n", label, (int)err);
            return 1;
        }
        if (pm_res.result != PM_RESULT_OK) {
            (void)fprintf(stderr, "service: up %s: %s\n", label, pm_err_str(pm_res.result));
            return 1;
        }
        (void)printf(
            "service %s up pid=%llu state=%s endpoint=0x%08x instance=%u restarts=%u/%u\n",
            label,
            (unsigned long long)st.pid,
            rs_state_str(st.rs_state),
            (unsigned)st.endpoint,
            (unsigned)st.instance_id,
            (unsigned)st.restart_count,
            (unsigned)st.max_restarts
        );
        return 0;
    }
}

static int cmd_status(const char *label)
{
    struct app_service_status st;
    struct app_pm_result pm_res;
    enum app_client_error err;

    memset(&st, 0, sizeof(st));
    memset(&pm_res, 0, sizeof(pm_res));
    err = app_service_control(PM_SERVICE_OP_QUERY, label, &st, &pm_res);
    if (err != APP_CLIENT_OK) {
        (void)fprintf(stderr, "service: status %s: client error %d\n", label, (int)err);
        return 1;
    }
    if (pm_res.result != PM_RESULT_OK) {
        (void)fprintf(stderr, "service: status %s: %s\n", label, pm_err_str(pm_res.result));
        return 1;
    }
    if (st.update_count > 0U) {
        (void)printf(
            "service %s pid=%llu state=%s endpoint=0x%08x instance=%u restarts=%u/%u updates=%u\n",
            label,
            (unsigned long long)st.pid,
            rs_state_str(st.rs_state),
            (unsigned)st.endpoint,
            (unsigned)st.instance_id,
            (unsigned)st.restart_count,
            (unsigned)st.max_restarts,
            (unsigned)st.update_count
        );
    } else {
        (void)printf(
            "service %s pid=%llu state=%s endpoint=0x%08x instance=%u restarts=%u/%u\n",
            label,
            (unsigned long long)st.pid,
            rs_state_str(st.rs_state),
            (unsigned)st.endpoint,
            (unsigned)st.instance_id,
            (unsigned)st.restart_count,
            (unsigned)st.max_restarts
        );
    }
    return 0;
}

static int cmd_update(int argc, char **argv)
{
    uint32_t timeout_ms = 0U;
    uint8_t lu_flags = 0U;
    struct rs_hw_policy hw;
    bool has_hw = false;
    int i = 2;

    memset(&hw, 0, sizeof(hw));
    hw.quiesce_offset = DEVICE_QUIESCE_NONE;
    hw.quiesce2_offset = DEVICE_QUIESCE_NONE;

    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[i + 1], &end, 10);

            if (
                end == argv[i + 1]
                || *end != '\0'
                || v < (long)PM_SERVICE_LU_TIMEOUT_MIN_MS
                || v > (long)PM_SERVICE_LU_TIMEOUT_MAX_MS
            ) {
                (void)fprintf(
                    stderr,
                    "service: invalid -t timeout (%u..%u ms)\n",
                    (unsigned)PM_SERVICE_LU_TIMEOUT_MIN_MS,
                    (unsigned)PM_SERVICE_LU_TIMEOUT_MAX_MS
                );
                return 2;
            }
            timeout_ms = (uint32_t)v;
            i += 2;
        } else if (strcmp(argv[i], "-s") == 0) {
            lu_flags |= PM_SERVICE_LU_FLAG_STATELESS;
            i += 1;
        } else if (strcmp(argv[i], "-M") == 0 && i + 1 < argc) {
            if (!parse_mmio_spec(argv[i + 1], &hw)) {
                (void)fprintf(stderr, "service: invalid -M <pa>:<len>[:<qoff>:<qval>]\n");
                return 2;
            }
            has_hw = true;
            i += 2;
        } else if (strcmp(argv[i], "-D") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[i + 1], &end, 10);

            if (end == argv[i + 1] || *end != '\0' || v < 0
                || v > (long)DEVICE_MAX_DMA_PAGES_PER_ENDPOINT) {
                (void)fprintf(stderr, "service: invalid -D value (0..%u)\n",
                              (unsigned)DEVICE_MAX_DMA_PAGES_PER_ENDPOINT);
                return 2;
            }
            hw.max_dma_pages = (uint32_t)v;
            has_hw = true;
            i += 2;
        } else if (strcmp(argv[i], "-I") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[i + 1], &end, 10);

            if (end == argv[i + 1] || *end != '\0' || v < 1 || v > (long)IRQ_SOURCE_MAX) {
                (void)fprintf(stderr, "service: invalid -I irq (1..%u)\n",
                              (unsigned)IRQ_SOURCE_MAX);
                return 2;
            }
            if (v < 32) {
                hw.irq_mask |= UINT32_C(1) << (uint32_t)v;
            } else {
                hw.irq_mask_hi |= UINT32_C(1) << (uint32_t)(v - 32);
            }
            has_hw = true;
            i += 2;
        } else {
            break;
        }
    }
    if (i + 2 > argc) {
        (void)fprintf(
            stderr,
            "usage: service update [-t MS] [-s] [-M pa:len[:qoff:qval]] [-D pages] [-I irq] <label> <binary> [args...]\n"
        );
        return 2;
    }
    {
        const char *label = argv[i];
        const char *bin = argv[i + 1];
        size_t sv_argc = (size_t)(argc - (i + 1));
        const char *sv_argv[PM_SERVICE_MAX_ARGC];
        struct app_service_status st;
        struct app_pm_result pm_res;
        enum app_client_error err;

        if (sv_argc > PM_SERVICE_MAX_ARGC) {
            (void)fprintf(stderr, "service: too many arguments (max %u)\n",
                          (unsigned)PM_SERVICE_MAX_ARGC);
            return 2;
        }
        for (size_t k = 0U; k < sv_argc; ++k) {
            sv_argv[k] = argv[i + 1 + (int)k];
        }
        memset(&st, 0, sizeof(st));
        memset(&pm_res, 0, sizeof(pm_res));
        err = app_service_update_hw(
            label, bin, sv_argv, sv_argc, timeout_ms, lu_flags,
            has_hw ? &hw : NULL, &st, &pm_res
        );
        if (err != APP_CLIENT_OK) {
            (void)fprintf(stderr, "service: update %s: client error %d\n", label, (int)err);
            return 1;
        }
        if (pm_res.result != PM_RESULT_OK) {
            if (st.lu_abort_reason != 0U) {
                (void)fprintf(
                    stderr,
                    "service: update %s: %s (%s; rolled back)\n",
                    label,
                    pm_err_str(pm_res.result),
                    lu_abort_str(st.lu_abort_reason)
                );
            } else {
                (void)fprintf(
                    stderr,
                    "service: update %s: %s\n",
                    label,
                    pm_err_str(pm_res.result)
                );
            }
            return 1;
        }
        (void)printf(
            "service %s updated pid=%llu state=%s endpoint=0x%08x instance=%u restarts=%u/%u updates=%u\n",
            label,
            (unsigned long long)st.pid,
            rs_state_str(st.rs_state),
            (unsigned)st.endpoint,
            (unsigned)st.instance_id,
            (unsigned)st.restart_count,
            (unsigned)st.max_restarts,
            (unsigned)st.update_count
        );
        return 0;
    }
}

static int cmd_restart(const char *label)
{
    struct app_service_status before;
    struct app_service_status after;
    struct app_pm_result pm_res;
    enum app_client_error err;
    uint32_t prev_inst = 0U;

    memset(&before, 0, sizeof(before));
    memset(&pm_res, 0, sizeof(pm_res));
    if (
        app_service_control(PM_SERVICE_OP_QUERY, label, &before, &pm_res)
            == APP_CLIENT_OK
        && pm_res.result == PM_RESULT_OK
    ) {
        prev_inst = before.instance_id;
    }

    memset(&after, 0, sizeof(after));
    memset(&pm_res, 0, sizeof(pm_res));
    err = app_service_control(PM_SERVICE_OP_RESTART, label, &after, &pm_res);
    if (err != APP_CLIENT_OK) {
        (void)fprintf(stderr, "service: restart %s: client error %d\n", label, (int)err);
        return 1;
    }
    if (pm_res.result != PM_RESULT_OK) {
        (void)fprintf(stderr, "service: restart %s: %s\n", label, pm_err_str(pm_res.result));
        return 1;
    }

    /* If the target was killed deferred (mid-VFS call), wait briefly until RS finishes rotation. */
    for (int tries = 0; tries < 200; ++tries) {
        if (after.instance_id > prev_inst || after.rs_state == RS_STATE_FAILED) {
            break;
        }
        sleep_ms(10L);
        err = app_service_control(PM_SERVICE_OP_QUERY, label, &after, &pm_res);
        if (err != APP_CLIENT_OK || pm_res.result != PM_RESULT_OK) {
            break;
        }
    }
    (void)printf(
        "service %s restarted pid=%llu state=%s endpoint=0x%08x instance=%u restarts=%u/%u\n",
        label,
        (unsigned long long)after.pid,
        rs_state_str(after.rs_state),
        (unsigned)after.endpoint,
        (unsigned)after.instance_id,
        (unsigned)after.restart_count,
        (unsigned)after.max_restarts
    );
    return 0;
}

static int cmd_down(const char *label)
{
    struct app_service_status st;
    struct app_pm_result pm_res;
    enum app_client_error err;

    memset(&st, 0, sizeof(st));
    memset(&pm_res, 0, sizeof(pm_res));
    err = app_service_control(PM_SERVICE_OP_DOWN, label, &st, &pm_res);
    if (err != APP_CLIENT_OK) {
        (void)fprintf(stderr, "service: down %s: client error %d\n", label, (int)err);
        return 1;
    }
    if (pm_res.result != PM_RESULT_OK) {
        (void)fprintf(stderr, "service: down %s: %s\n", label, pm_err_str(pm_res.result));
        return 1;
    }

    /* Wait briefly for deferred VFS-interrupted exit & reap to complete before returning. */
    if (st.pid != 0U) {
        for (int tries = 0; tries < 200; ++tries) {
            sleep_ms(10L);
            err = app_service_control(
                PM_SERVICE_OP_QUERY, label, &st, &pm_res
            );
            if (err != APP_CLIENT_OK || pm_res.result == PM_RESULT_NOT_FOUND) {
                break;
            }
        }
    }
    (void)printf("service %s down\n", label);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        (void)fprintf(
            stderr,
            "usage: service list | up [-r MAX] [-p discard|preserve] <label> <bin> [args...] | "
            "update [-t MS] [-s] <label> <bin> [args...] | "
            "status <label> | restart <label> | down <label>\n"
        );
        return 2;
    }
    if (strcmp(argv[1], "list") == 0) {
        return cmd_list();
    }
    if (strcmp(argv[1], "up") == 0) {
        return cmd_up(argc, argv);
    }
    if (strcmp(argv[1], "update") == 0) {
        return cmd_update(argc, argv);
    }
    if (strcmp(argv[1], "status") == 0 && argc == 3) {
        return cmd_status(argv[2]);
    }
    if (strcmp(argv[1], "restart") == 0 && argc == 3) {
        return cmd_restart(argv[2]);
    }
    if (strcmp(argv[1], "down") == 0 && argc == 3) {
        return cmd_down(argv[2]);
    }
    (void)fprintf(stderr, "service: unknown or malformed subcommand '%s'\n", argv[1]);
    return 2;
}
