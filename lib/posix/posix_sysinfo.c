#include "lib/posix/posix_core.h"
#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>

static void fixed_q16_to_ieee754_double(uint32_t fixed, double *out)
{
    uint64_t bits = micros_posix_q16_to_f64_bits(fixed);

    memcpy(out, &bits, sizeof(bits));
}

int getloadinfo(struct micros_load_info *info)
{
    struct micros_application_pm_result pm_res;
    enum micros_application_client_error err;

    if (info == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    err = micros_application_load_info(info, &pm_res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_set_errno(micros_posix_errno_from_client(err));
    }
    if (pm_res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_set_errno(micros_posix_errno_from_pm(pm_res.result));
    }
    return 0;
}

int sysinfo(struct sysinfo *info)
{
    struct micros_load_info li;

    if (info == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (getloadinfo(&li) != 0) {
        return -1;
    }
    memset(info, 0, sizeof(*info));
    info->uptime = (long)(li.uptime_ns / UINT64_C(1000000000));
    info->loads[0] = (unsigned long)li.avg_1m;
    info->loads[1] = (unsigned long)li.avg_5m;
    info->loads[2] = (unsigned long)li.avg_15m;
    info->totalram = (unsigned long)li.total_frames;
    info->freeram = (unsigned long)li.free_frames;
    info->procs = li.live_processes > UINT16_MAX
        ? UINT16_MAX : (unsigned short)li.live_processes;
    info->mem_unit = 4096U;
    return 0;
}

int getloadavg(double loadavg[], int nelem)
{
    struct micros_load_info li;
    uint32_t avgs[3];
    int count;

    if (nelem < 0 || (nelem > 0 && loadavg == NULL)) {
        return micros_posix_set_errno(EINVAL);
    }
    if (getloadinfo(&li) != 0) {
        return -1;
    }
    avgs[0] = li.avg_1m;
    avgs[1] = li.avg_5m;
    avgs[2] = li.avg_15m;
    count = nelem > 3 ? 3 : nelem;
    for (int i = 0; i < count; ++i) {
        fixed_q16_to_ieee754_double(avgs[i], &loadavg[i]);
    }
    return count;
}
