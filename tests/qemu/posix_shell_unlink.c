#include "micros/application_client.h"
#include "micros/application_runtime.h"

static struct micros_application_client rmtmp_client;

int micros_application_main(int argc, char *argv[], char *envp[])
{
    (void)envp;
    for (int i = 1; i < argc; ++i) {
        struct micros_application_vfs_result res = {0};

        if (
            argv[i] == NULL
            || micros_application_unlink(&rmtmp_client, argv[i], &res)
                != MICROS_APPLICATION_CLIENT_OK
            || res.result != MICROS_VFS_RESULT_OK
        ) {
            return 1;
        }
    }
    return 0;
}
