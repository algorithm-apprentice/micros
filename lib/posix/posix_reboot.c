#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <sys/reboot.h>
#include <unistd.h>

void sync(void)
{
    struct micros_application_vfs_result vfs_res;

    (void)micros_application_sync(&vfs_res);
}

int reboot(int howto)
{
    uint32_t action = 0;
    uint32_t flags = 0;
    struct micros_application_pm_result pm_res;
    enum micros_application_client_error err;
    int mode = howto & ~RB_NOSYNC;

    if (mode == RB_AUTOBOOT) {
        action = MICROS_PM_SHUTDOWN_REBOOT;
    } else if (mode == RB_POWER_OFF) {
        action = MICROS_PM_SHUTDOWN_POWEROFF;
    } else if (mode == RB_HALT_SYSTEM) {
        action = MICROS_PM_SHUTDOWN_HALT;
    } else {
        return micros_posix_set_errno(EINVAL);
    }
    if ((howto & RB_NOSYNC) != 0) {
        flags |= MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE;
    }
    err = micros_application_shutdown(action, flags, 0, &pm_res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_set_errno(micros_posix_errno_from_client(err));
    }
    if (pm_res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_set_errno(micros_posix_errno_from_pm(pm_res.result));
    }
    return 0;
}
