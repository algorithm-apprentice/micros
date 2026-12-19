#include "kernel/tests/ds/ds_service_test_internal.h"

#include "kernel/tests/ds/ds_service_test_fixture.h"

static const struct privilege_profile profiles[] = {
    {
        .id = PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .name = "BOOTSTRAP_LAUNCHER",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_REPLY,
        .kernel_operations = KERNEL_OPERATION_BOOTSTRAP_CONTROL,
    },
    {
        .id = PRIVILEGE_PROFILE_VM,
        .name = "VM",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY,
        .call_targets =
            UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .kernel_operations = KERNEL_OPERATION_VM_HANDOFF,
    },
    {
        .id = PRIVILEGE_PROFILE_PM,
        .name = "PM",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_VM)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_VFS),
        .kernel_operations = KERNEL_OPERATION_PM_CONTROL,
    },
    {
        .id = PRIVILEGE_PROFILE_TTY,
        .name = "TTY",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_NOTIFY,
        .call_targets =
            UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .notify_targets = UINT32_C(1) << PRIVILEGE_PROFILE_VFS,
        .kernel_operations = KERNEL_OPERATION_TTY_CONTROL,
    },
    {
        .id = PRIVILEGE_PROFILE_RAMFS,
        .name = "RAMFS",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
    },
    {
        .id = PRIVILEGE_PROFILE_VFS,
        .name = "VFS",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_TTY)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_RAMFS)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_DS),
    },
    {
        .id = PRIVILEGE_PROFILE_APPLICATION,
        .name = "APPLICATION",
        .operations = PRIVILEGE_OPERATION_CALL,
        .call_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_PM)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_VFS),
    },
    {
        .id = PRIVILEGE_PROFILE_DS,
        .name = "DS",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE
            | PRIVILEGE_OPERATION_NOTIFY,
        .call_targets =
            UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .notify_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_VFS)
            | (UINT32_C(1) << DS_TEST_SUBSCRIBER_PROFILE_ID),
    },
    {
        .id = DS_TEST_SUBSCRIBER_PROFILE_ID,
        .name = "DS_TEST_SUBSCRIBER",
        .operations =
            PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL,
        .call_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_VFS),
    },
};

static const struct bootstrap_expected_service expected_services[] = {
    {
        .service_id = DS_TEST_LAUNCHER_SERVICE_ID,
        .image_id = 101,
        .process_slot = 0,
        .profile_id = PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .service_name = "bootstrap-launcher",
        .profile_name = "BOOTSTRAP_LAUNCHER",
        .call_targets = 0,
        .role_flags = BOOTSTRAP_ROLE_CONTROLLER,
    },
    {
        .service_id = DS_TEST_VM_SERVICE_ID,
        .image_id = 102,
        .process_slot = 1,
        .profile_id = PRIVILEGE_PROFILE_VM,
        .service_name = "vm",
        .profile_name = "VM",
        .prerequisites = UINT64_C(1),
        .call_targets =
            UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .role_flags = BOOTSTRAP_ROLE_VM,
    },
    {
        .service_id = DS_TEST_PM_SERVICE_ID,
        .image_id = 103,
        .process_slot = 2,
        .profile_id = PRIVILEGE_PROFILE_PM,
        .service_name = "pm",
        .profile_name = "PM",
        .prerequisites = UINT64_C(1) << (DS_TEST_VM_SERVICE_ID - 1),
        .call_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_VM)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_VFS),
        .role_flags = BOOTSTRAP_ROLE_PM,
    },
    {
        .service_id = DS_TEST_TTY_SERVICE_ID,
        .image_id = 104,
        .process_slot = 3,
        .profile_id = PRIVILEGE_PROFILE_TTY,
        .service_name = "tty",
        .profile_name = "TTY",
        .prerequisites = UINT64_C(1) << (DS_TEST_PM_SERVICE_ID - 1),
        .call_targets =
            UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .role_flags = BOOTSTRAP_ROLE_CONSOLE_OWNER,
        .irq_source = TTY_UART_IRQ_SOURCE,
        .device_base = TTY_UART_PHYSICAL_BASE,
        .device_length = TTY_UART_MAPPED_LENGTH,
    },
    {
        .service_id = DS_TEST_DS_SERVICE_ID,
        .image_id = 105,
        .process_slot = 4,
        .profile_id = PRIVILEGE_PROFILE_DS,
        .service_name = "ds",
        .profile_name = "DS",
        .prerequisites = UINT64_C(1) << (DS_TEST_TTY_SERVICE_ID - 1),
        .call_targets =
            UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
    },
    {
        .service_id = DS_TEST_CONTROLLER_SERVICE_ID,
        .image_id = 106,
        .process_slot = 5,
        .profile_id = PRIVILEGE_PROFILE_VFS,
        .service_name = "ds-test-controller",
        .profile_name = "VFS",
        .prerequisites = UINT64_C(1) << (DS_TEST_DS_SERVICE_ID - 1),
        .call_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_TTY)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_RAMFS)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_DS),
    },
    {
        .service_id = DS_TEST_SUBSCRIBER_SERVICE_ID,
        .image_id = 107,
        .process_slot = 6,
        .profile_id = DS_TEST_SUBSCRIBER_PROFILE_ID,
        .service_name = "ds-test-subscriber",
        .profile_name = "DS_TEST_SUBSCRIBER",
        .prerequisites =
            UINT64_C(1) << (DS_TEST_CONTROLLER_SERVICE_ID - 1),
        .call_targets =
            (UINT32_C(1) << PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_DS)
            | (UINT32_C(1) << PRIVILEGE_PROFILE_VFS),
    },
};

static const struct bootstrap_scheduler_policy policies[] = {
    {
        .service_id = DS_TEST_LAUNCHER_SERVICE_ID,
        .priority = 4,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = DS_TEST_VM_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = DS_TEST_PM_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = DS_TEST_TTY_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = DS_TEST_DS_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = DS_TEST_CONTROLLER_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = DS_TEST_SUBSCRIBER_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
};

const struct bootstrap_runtime_config ds_test_runtime_config = {
    .manifest = &ds_service_test_manifest,
    .expected_services = expected_services,
    .expected_service_count =
        sizeof(expected_services) / sizeof(expected_services[0]),
    .images = ds_service_test_images,
    .image_count = DS_TEST_SERVICE_COUNT,
    .profiles = profiles,
    .profile_count = sizeof(profiles) / sizeof(profiles[0]),
    .policies = policies,
    .policy_count = sizeof(policies) / sizeof(policies[0]),
    .scheduler_preemption_interval = UINT64_C(0x00000000000186a0),
};
