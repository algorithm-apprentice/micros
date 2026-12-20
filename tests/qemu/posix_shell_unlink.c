#include "micros/application_client.h"
#include "micros/application_runtime.h"

static struct app_client rmtmp_client;

int micros_application_main(int argc, char *argv[], char *envp[])
{
    (void)envp;
    for (int i = 1; i < argc; ++i) {
        struct app_vfs_result res = {0};

        if (
            argv[i] == NULL
            || app_unlink(&rmtmp_client, argv[i], &res)
                != APP_CLIENT_OK
            || res.result != VFS_RESULT_OK
        ) {
            return 1;
        }
    }
    return 0;
}
