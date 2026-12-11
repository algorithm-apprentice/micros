#include "tests/host/vfs_service_test_fixture.h"
#include "tests/host/vfs_service_test_suites.h"

#include "micros/spawn.h"
#include "micros/init_shell_bootstrap.h"
#include "micros/vfs.h"
#include "servers/vfs/vfs_service_core.h"

#include <stdio.h>
#include <string.h>

#define EXPECT_TRUE(expression)                                                                    \
    do {                                                                                           \
        if (!(expression)) {                                                                       \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #expression);              \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

static bool production_configuration_is_exact(void) {
    struct micros_bootstrap_service_config config = vfs_service_test_production_config();
    struct micros_vfs_service_endpoints endpoints;

    EXPECT_TRUE(micros_vfs_service_validate_configuration(&config, &endpoints) &&
                endpoints.launcher == UINT32_C(0x00001000) &&
                endpoints.vm == UINT32_C(0x00001001) && endpoints.pm == UINT32_C(0x00001002) &&
                endpoints.tty == UINT32_C(0x00001003) && endpoints.ramfs == UINT32_C(0x00001004) &&
                endpoints.self == UINT32_C(0x00001005));
    config.service_count = MICROS_BOOTSTRAP_SERVICE_CAPACITY;
    EXPECT_TRUE(!micros_vfs_service_validate_configuration(&config, &endpoints));
    config = vfs_service_test_production_config();
    config.services[6].service_id = 7;
    config.services[6].endpoint = UINT32_C(0x00001006);
    EXPECT_TRUE(!micros_vfs_service_validate_configuration(&config, &endpoints));
    config = vfs_service_test_production_config();
    config.services[4].endpoint = config.services[3].endpoint;
    EXPECT_TRUE(!micros_vfs_service_validate_configuration(&config, &endpoints));
    config = vfs_service_test_production_config();
    config.reserved[0] = 1;
    EXPECT_TRUE(!micros_vfs_service_validate_configuration(&config, &endpoints));
    return true;
}

static bool test_configuration_is_exact(struct vfs_service_test_context *context) {
    struct micros_bootstrap_service_config config = vfs_service_test_config(context);
    struct micros_vfs_service_endpoints endpoints;
    micros_endpoint_t selected_application;

    EXPECT_TRUE(micros_vfs_service_validate_test_configuration(&config, &endpoints,
                                                               &selected_application) &&
                endpoints.launcher == UINT32_C(0x00001000) &&
                endpoints.vm == UINT32_C(0x00001001) && endpoints.pm == UINT32_C(0x00001002) &&
                endpoints.tty == UINT32_C(0x00001003) && endpoints.ramfs == UINT32_C(0x00001004) &&
                endpoints.self == UINT32_C(0x00001005) &&
                selected_application == context->application_endpoint &&
                !micros_vfs_service_validate_configuration(&config, &endpoints));
    config = vfs_service_test_production_config();
    EXPECT_TRUE(!micros_vfs_service_validate_test_configuration(&config, &endpoints,
                                                                &selected_application));
    config = vfs_service_test_config(context);
    config.service_count = MICROS_BOOTSTRAP_SERVICE_CAPACITY + 1;
    EXPECT_TRUE(!micros_vfs_service_validate_test_configuration(&config, &endpoints,
                                                                &selected_application));
    config = vfs_service_test_config(context);
    config.services[6].service_id = MICROS_VFS_SERVICE_ID;
    EXPECT_TRUE(!micros_vfs_service_validate_test_configuration(&config, &endpoints,
                                                                &selected_application));
    config = vfs_service_test_config(context);
    config.services[6].endpoint = config.services[5].endpoint;
    EXPECT_TRUE(!micros_vfs_service_validate_test_configuration(&config, &endpoints,
                                                                &selected_application));
    config = vfs_service_test_config(context);
    config.self_endpoint = context->application_endpoint;
    EXPECT_TRUE(!micros_vfs_service_validate_test_configuration(&config, &endpoints,
                                                                &selected_application));
    return true;
}

static bool mfs_configuration_is_exact(void) {
    struct micros_bootstrap_service_config config = vfs_service_test_production_config();
    struct micros_vfs_service_endpoints endpoints;

    EXPECT_TRUE(!micros_vfs_service_validate_mfs_configuration(&config, &endpoints));
    config.service_count = MICROS_INIT_SHELL_MFS_SERVICE_ID;
    config.services[6] = (struct micros_bootstrap_service_endpoint){
        .service_id = MICROS_INIT_SHELL_MFS_SERVICE_ID, .endpoint = UINT32_C(0x00002006),
    };
    EXPECT_TRUE(micros_vfs_service_validate_mfs_configuration(&config, &endpoints) &&
                endpoints.ramfs == UINT32_C(0x00002006) && endpoints.self == config.self_endpoint);
    config.services[6].endpoint = config.services[4].endpoint;
    EXPECT_TRUE(!micros_vfs_service_validate_mfs_configuration(&config, &endpoints));
    config.services[6].endpoint = 6; /* Generation zero. */
    EXPECT_TRUE(!micros_vfs_service_validate_mfs_configuration(&config, &endpoints));
    return true;
}

static bool full_os_configuration_is_exact(void) {
    struct micros_bootstrap_service_config config = vfs_service_test_production_config();
    struct micros_vfs_service_endpoints endpoints;

    EXPECT_TRUE(!micros_vfs_service_validate_full_os_configuration(&config, &endpoints));
    config.service_count = MICROS_INIT_SHELL_MFS_SERVICE_ID;
    config.services[6] = (struct micros_bootstrap_service_endpoint){
        .service_id = MICROS_INIT_SHELL_MFS_SERVICE_ID, .endpoint = UINT32_C(0x00002006),
    };
    EXPECT_TRUE(!micros_vfs_service_validate_full_os_configuration(&config, &endpoints));
    config.service_count = MICROS_INIT_SHELL_FULL_OS_NET_SERVICE_ID;
    config.services[7] = (struct micros_bootstrap_service_endpoint){
        .service_id = MICROS_INIT_SHELL_FULL_OS_NET_SERVICE_ID, .endpoint = UINT32_C(0x00002007),
    };
    EXPECT_TRUE(!micros_vfs_service_validate_full_os_configuration(&config, &endpoints));
    config.service_count = MICROS_INIT_SHELL_FULL_OS_RS_SERVICE_ID;
    config.services[8] = (struct micros_bootstrap_service_endpoint){
        .service_id = MICROS_INIT_SHELL_FULL_OS_DS_SERVICE_ID, .endpoint = UINT32_C(0x00002008),
    };
    config.services[9] = (struct micros_bootstrap_service_endpoint){
        .service_id = MICROS_INIT_SHELL_FULL_OS_SCHED_SERVICE_ID, .endpoint = UINT32_C(0x00002009),
    };
    config.services[10] = (struct micros_bootstrap_service_endpoint){
        .service_id = MICROS_INIT_SHELL_FULL_OS_RS_SERVICE_ID, .endpoint = UINT32_C(0x0000200a),
    };
    EXPECT_TRUE(micros_vfs_service_validate_full_os_configuration(&config, &endpoints) &&
                endpoints.ramfs == UINT32_C(0x00002006) &&
                endpoints.net == UINT32_C(0x00002007) &&
                endpoints.ds == UINT32_C(0x00002008) &&
                endpoints.rs == UINT32_C(0x0000200a) &&
                endpoints.self == config.self_endpoint);
    config.services[10].endpoint = config.services[8].endpoint;
    EXPECT_TRUE(!micros_vfs_service_validate_full_os_configuration(&config, &endpoints));
    config.services[10].endpoint = 10; /* Generation zero. */
    EXPECT_TRUE(!micros_vfs_service_validate_full_os_configuration(&config, &endpoints));
    config.services[10].endpoint = UINT32_C(0x0000200a);
    config.services[11].service_id = 12; /* Non-zero trailing slot. */
    EXPECT_TRUE(!micros_vfs_service_validate_full_os_configuration(&config, &endpoints));
    return true;
}

bool vfs_service_configuration_run(struct vfs_service_test_context *context) {
    return production_configuration_is_exact() && test_configuration_is_exact(context)
        && mfs_configuration_is_exact() && full_os_configuration_is_exact();
}
