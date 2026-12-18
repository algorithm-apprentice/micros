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
#include "micros/rs.h"

static const char *rs_state_str(uint8_t st)
{
    switch (st) {
    case MICROS_RS_STATE_STARTING: return "starting";
    case MICROS_RS_STATE_RUNNING: return "running";
    case MICROS_RS_STATE_RESTARTING: return "restarting";
    case MICROS_RS_STATE_STOPPED: return "stopped";
    case MICROS_RS_STATE_FAILED: return "failed";
    default: return "unknown";
    }
}

static const char *pm_err_str(enum micros_pm_result r)
{
    switch (r) {
    case MICROS_PM_RESULT_ACCESS: return "permission denied";
    case MICROS_PM_RESULT_NOT_FOUND: return "not found";
    case MICROS_PM_RESULT_NO_SPACE: return "no space";
    case MICROS_PM_RESULT_STATE: return "invalid state";
    case MICROS_PM_RESULT_BUSY: return "busy";
    case MICROS_PM_RESULT_EXECUTABLE: return "not executable";
    case MICROS_PM_RESULT_MALFORMED: return "invalid arguments";
    case MICROS_PM_RESULT_TOO_BIG: return "command too long";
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

static bool parse_mmio_spec(const char *spec, struct micros_rs_hw_policy *hw)
{
    const char *p = spec;
    const char *c1;
    const char *c2;
    const char *c3;
    uint64_t base = 0U;
    uint64_t len = 0U;
    uint64_t qoff = MICROS_DEVICE_QUIESCE_NONE;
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
    hw->mmio_base = base;
    hw->mmio_length = len;
    hw->quiesce_offset = (uint32_t)qoff;
    hw->quiesce_value = (uint32_t)qval;
    return true;
}

static int cmd_up(int argc, char **argv)
{
    uint8_t max_restarts = 3U;
    uint8_t policy = MICROS_RS_POLICY_DISCARD;
    struct micros_rs_hw_policy hw;
    bool has_hw = false;
    int i = 2;

    memset(&hw, 0, sizeof(hw));
    hw.quiesce_offset = MICROS_DEVICE_QUIESCE_NONE;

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
                policy = MICROS_RS_POLICY_DISCARD;
            } else if (strcmp(argv[i + 1], "preserve") == 0) {
                policy = MICROS_RS_POLICY_PRESERVE;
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
                || v > (long)MICROS_DEVICE_MAX_DMA_PAGES_PER_ENDPOINT) {
                (void)fprintf(stderr, "service: invalid -D value (0..%u)\n",
                              (unsigned)MICROS_DEVICE_MAX_DMA_PAGES_PER_ENDPOINT);
                return 2;
            }
            hw.max_dma_pages = (uint32_t)v;
            has_hw = true;
            i += 2;
        } else if (strcmp(argv[i], "-I") == 0 && i + 1 < argc) {
            char *end = NULL;
            long v = strtol(argv[i + 1], &end, 10);

            if (end == argv[i + 1] || *end != '\0' || v < 1 || v > 31) {
                (void)fprintf(stderr, "service: invalid -I irq (1..31)\n");
                return 2;
            }
            hw.irq_mask |= UINT32_C(1) << (uint32_t)v;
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
        const char *sv_argv[MICROS_PM_SERVICE_MAX_ARGC];
        struct micros_application_service_status st;
        struct micros_application_pm_result pm_res;
        enum micros_application_client_error err;

        if (sv_argc > MICROS_PM_SERVICE_MAX_ARGC) {
            (void)fprintf(stderr, "service: too many arguments (max %u)\n",
                          (unsigned)MICROS_PM_SERVICE_MAX_ARGC);
            return 2;
        }
        for (size_t k = 0U; k < sv_argc; ++k) {
            sv_argv[k] = argv[i + 1 + (int)k];
        }
        memset(&st, 0, sizeof(st));
        memset(&pm_res, 0, sizeof(pm_res));
        err = micros_application_service_up_hw(
            label, bin, sv_argv, sv_argc, max_restarts, policy, has_hw ? &hw : NULL, &st, &pm_res
        );
        if (err != MICROS_APPLICATION_CLIENT_OK) {
            (void)fprintf(stderr, "service: up %s: client error %d\n", label, (int)err);
            return 1;
        }
        if (pm_res.result != MICROS_PM_RESULT_OK) {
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
    struct micros_application_service_status st;
    struct micros_application_pm_result pm_res;
    enum micros_application_client_error err;

    memset(&st, 0, sizeof(st));
    memset(&pm_res, 0, sizeof(pm_res));
    err = micros_application_service_control(MICROS_PM_SERVICE_OP_QUERY, label, &st, &pm_res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        (void)fprintf(stderr, "service: status %s: client error %d\n", label, (int)err);
        return 1;
    }
    if (pm_res.result != MICROS_PM_RESULT_OK) {
        (void)fprintf(stderr, "service: status %s: %s\n", label, pm_err_str(pm_res.result));
        return 1;
    }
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
    return 0;
}

static int cmd_restart(const char *label)
{
    struct micros_application_service_status before;
    struct micros_application_service_status after;
    struct micros_application_pm_result pm_res;
    enum micros_application_client_error err;
    uint32_t prev_inst = 0U;

    memset(&before, 0, sizeof(before));
    memset(&pm_res, 0, sizeof(pm_res));
    if (
        micros_application_service_control(MICROS_PM_SERVICE_OP_QUERY, label, &before, &pm_res)
            == MICROS_APPLICATION_CLIENT_OK
        && pm_res.result == MICROS_PM_RESULT_OK
    ) {
        prev_inst = before.instance_id;
    }

    memset(&after, 0, sizeof(after));
    memset(&pm_res, 0, sizeof(pm_res));
    err = micros_application_service_control(MICROS_PM_SERVICE_OP_RESTART, label, &after, &pm_res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        (void)fprintf(stderr, "service: restart %s: client error %d\n", label, (int)err);
        return 1;
    }
    if (pm_res.result != MICROS_PM_RESULT_OK) {
        (void)fprintf(stderr, "service: restart %s: %s\n", label, pm_err_str(pm_res.result));
        return 1;
    }

    /* If the target was killed deferred (mid-VFS call), wait briefly until RS finishes rotation. */
    for (int tries = 0; tries < 200; ++tries) {
        if (after.instance_id > prev_inst || after.rs_state == MICROS_RS_STATE_FAILED) {
            break;
        }
        sleep_ms(10L);
        err = micros_application_service_control(MICROS_PM_SERVICE_OP_QUERY, label, &after, &pm_res);
        if (err != MICROS_APPLICATION_CLIENT_OK || pm_res.result != MICROS_PM_RESULT_OK) {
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
    struct micros_application_service_status st;
    struct micros_application_pm_result pm_res;
    enum micros_application_client_error err;

    memset(&st, 0, sizeof(st));
    memset(&pm_res, 0, sizeof(pm_res));
    err = micros_application_service_control(MICROS_PM_SERVICE_OP_DOWN, label, &st, &pm_res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        (void)fprintf(stderr, "service: down %s: client error %d\n", label, (int)err);
        return 1;
    }
    if (pm_res.result != MICROS_PM_RESULT_OK) {
        (void)fprintf(stderr, "service: down %s: %s\n", label, pm_err_str(pm_res.result));
        return 1;
    }

    /* Wait briefly for deferred VFS-interrupted exit & reap to complete before returning. */
    if (st.pid != 0U) {
        for (int tries = 0; tries < 200; ++tries) {
            sleep_ms(10L);
            err = micros_application_service_control(
                MICROS_PM_SERVICE_OP_QUERY, label, &st, &pm_res
            );
            if (err != MICROS_APPLICATION_CLIENT_OK || pm_res.result == MICROS_PM_RESULT_NOT_FOUND) {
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
