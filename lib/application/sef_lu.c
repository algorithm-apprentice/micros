#include "micros/sef.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include "micros/application_client.h"

static volatile sig_atomic_t sef_lu_pending_flag = 0;

static void sef_lu_sigusr2_handler(int signo)
{
    (void)signo;
    sef_lu_pending_flag = 1;
}

bool sef_lu_is_candidate(void)
{
    const char *v = getenv("MICROS_RS_LU");

    return v != NULL && v[0] == '1' && v[1] == '\0';
}

bool sef_lu_init(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sef_lu_sigusr2_handler;
    sigemptyset(&sa.sa_mask);
    /* Omit SA_RESTART so blocking sleep/read wakes promptly with EINTR on SIGUSR2. */
    sa.sa_flags = 0;
    sef_lu_pending_flag = 0;
    return sigaction(SIGUSR2, &sa, NULL) == 0;
}

bool sef_lu_requested(void)
{
    return sef_lu_pending_flag != 0;
}

void sef_lu_clear_request(void)
{
    sef_lu_pending_flag = 0;
}

bool sef_lu_receive_state(
    void *buf,
    size_t buf_cap,
    size_t *len_out,
    uint32_t *ver_out
)
{
    struct app_pm_result pm_res;
    uint32_t outcome = 0U;
    size_t got_len = 0U;
    uint32_t got_ver = 0U;

    memset(&pm_res, 0, sizeof(pm_res));
    if (
        app_service_lu_await(buf, buf_cap, &got_len, &got_ver, &outcome, &pm_res)
            != APP_CLIENT_OK
        || pm_res.result != PM_RESULT_OK
        || outcome == PM_LU_OUTCOME_ROLLBACK
    ) {
        return false;
    }
    if (len_out != NULL) {
        *len_out = got_len;
    }
    if (ver_out != NULL) {
        *ver_out = got_ver;
    }
    return true;
}

bool sef_lu_handoff(
    const void *state,
    size_t len,
    uint32_t version,
    enum sef_lu_outcome *outcome_out
)
{
    struct app_pm_result pm_res;
    uint32_t raw_outcome = 0U;

    memset(&pm_res, 0, sizeof(pm_res));
    if (
        app_service_lu_handoff(state, len, version, &raw_outcome, &pm_res) != APP_CLIENT_OK
        || pm_res.result != PM_RESULT_OK
    ) {
        return false;
    }
    if (outcome_out != NULL) {
        if (raw_outcome == PM_LU_OUTCOME_COMMITTED) {
            *outcome_out = SEF_LU_COMMITTED;
        } else if (raw_outcome == PM_LU_OUTCOME_ROLLBACK) {
            *outcome_out = SEF_LU_ROLLBACK;
        } else {
            *outcome_out = SEF_LU_NONE;
        }
    }
    return true;
}

bool sef_lu_refuse(uint32_t reason)
{
    struct app_pm_result pm_res;

    memset(&pm_res, 0, sizeof(pm_res));
    sef_lu_pending_flag = 0;
    return app_service_lu_refuse(reason, &pm_res) == APP_CLIENT_OK
        && pm_res.result == PM_RESULT_OK;
}

bool sef_lu_commit(bool ok, uint32_t fail_code)
{
    struct app_pm_result pm_res;
    uint32_t raw_outcome = 0U;

    memset(&pm_res, 0, sizeof(pm_res));
    if (
        app_service_lu_commit(ok, fail_code, &raw_outcome, &pm_res) != APP_CLIENT_OK
        || pm_res.result != PM_RESULT_OK
    ) {
        return false;
    }
    return ok ? (raw_outcome == PM_LU_OUTCOME_COMMITTED) : true;
}
