#include "kernel/tests/rs/rs_service_test_internal.h"

#include "kernel/tests/rs/rs_service_test_fixture.h"

static const struct micros_privilege_profile profiles[] = {
    {
        .id = MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .name = "BOOTSTRAP_LAUNCHER",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_REPLY,
        .kernel_operations = MICROS_KERNEL_OPERATION_BOOTSTRAP_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_VM,
        .name = "VM",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY,
        .call_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .kernel_operations = MICROS_KERNEL_OPERATION_VM_HANDOFF,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_PM,
        .name = "PM",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VM)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS),
        .kernel_operations = MICROS_KERNEL_OPERATION_PM_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_TTY,
        .name = "TTY",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .notify_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
        .kernel_operations = MICROS_KERNEL_OPERATION_TTY_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_RAMFS,
        .name = "RAMFS",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_VFS,
        .name = "VFS",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_TTY)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RAMFS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS),
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_APPLICATION,
        .name = "APPLICATION",
        .operations = MICROS_PRIVILEGE_OPERATION_CALL,
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_PM)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS),
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_DS,
        .name = "DS",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .notify_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_SCHED,
        .name = "SCHED",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS),
        .kernel_operations = MICROS_KERNEL_OPERATION_SCHED_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_RS,
        .name = "RS",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED),
        .notify_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
        .kernel_operations = 0,
    },
};

static const struct micros_bootstrap_expected_service expected_services[] = {
    {
        .service_id = MICROS_RS_TEST_LAUNCHER_SERVICE_ID,
        .image_id = 101,
        .process_slot = 0,
        .profile_id = MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .service_name = "bootstrap-launcher",
        .profile_name = "BOOTSTRAP_LAUNCHER",
        .call_targets = 0,
        .role_flags = MICROS_BOOTSTRAP_ROLE_CONTROLLER,
    },
    {
        .service_id = MICROS_RS_TEST_VM_SERVICE_ID,
        .image_id = 102,
        .process_slot = 1,
        .profile_id = MICROS_PRIVILEGE_PROFILE_VM,
        .service_name = "vm",
        .profile_name = "VM",
        .prerequisites = UINT64_C(1),
        .call_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .role_flags = MICROS_BOOTSTRAP_ROLE_VM,
    },
    {
        .service_id = MICROS_RS_TEST_CONTROLLER_SERVICE_ID,
        .image_id = 103,
        .process_slot = 2,
        .profile_id = MICROS_PRIVILEGE_PROFILE_PM,
        .service_name = "pm",
        .profile_name = "PM",
        .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_VM_SERVICE_ID - 1),
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VM)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS),
        .role_flags = MICROS_BOOTSTRAP_ROLE_PM,
    },
    {
        .service_id = MICROS_RS_TEST_DS_SERVICE_ID,
        .image_id = 104,
        .process_slot = 3,
        .profile_id = MICROS_PRIVILEGE_PROFILE_DS,
        .service_name = "ds",
        .profile_name = "DS",
        .prerequisites =
            UINT64_C(1) << (MICROS_RS_TEST_CONTROLLER_SERVICE_ID - 1),
        .call_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
    },
    {
        .service_id = MICROS_RS_TEST_SCHED_SERVICE_ID,
        .image_id = 105,
        .process_slot = 4,
        .profile_id = MICROS_PRIVILEGE_PROFILE_SCHED,
        .service_name = "sched",
        .profile_name = "SCHED",
        .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_DS_SERVICE_ID - 1),
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS),
    },
    {
        .service_id = MICROS_RS_TEST_DEPENDENCY_SERVICE_ID,
        .image_id = 106,
        .process_slot = 5,
        .profile_id = MICROS_PRIVILEGE_PROFILE_VFS,
        .service_name = "rs-test-dependency",
        .profile_name = "VFS",
        .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_RS_SERVICE_ID - 1),
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_TTY)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RAMFS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS),
    },
    {
        .service_id = MICROS_RS_TEST_RS_SERVICE_ID,
        .image_id = 107,
        .process_slot = 6,
        .profile_id = MICROS_PRIVILEGE_PROFILE_RS,
        .service_name = "rs",
        .profile_name = "RS",
        .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_SCHED_SERVICE_ID - 1),
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED),
    },
};

static const struct micros_bootstrap_scheduler_policy policies[] = {
    {
        .service_id = MICROS_RS_TEST_LAUNCHER_SERVICE_ID,
        .priority = 3,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_RS_TEST_VM_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_RS_TEST_CONTROLLER_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_RS_TEST_DS_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_RS_TEST_SCHED_SERVICE_ID,
        .priority = MICROS_SCHED_SERVER_PRIORITY,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_RS_TEST_DEPENDENCY_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_RS_TEST_RS_SERVICE_ID,
        .priority = 7,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
};

const struct micros_bootstrap_runtime_config rs_test_runtime_config = {
    .manifest = &micros_rs_service_test_manifest,
    .expected_services = expected_services,
    .expected_service_count =
        sizeof(expected_services) / sizeof(expected_services[0]),
    .images = micros_rs_service_test_images,
    .image_count = MICROS_RS_TEST_SERVICE_COUNT,
    .profiles = profiles,
    .profile_count = sizeof(profiles) / sizeof(profiles[0]),
    .policies = policies,
    .policy_count = sizeof(policies) / sizeof(policies[0]),
    .scheduler_preemption_interval = UINT64_C(0x00000000000186a0),
};
