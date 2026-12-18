#include "bootstrap_manifest_test_internal.h"

#include "micros/vm_bootstrap.h"

struct topology_fixture {
    struct validation_fixture base;
    struct micros_bootstrap_manifest manifest;
    struct micros_bootstrap_manifest valid_manifest;
    struct micros_bootstrap_manifest_entry temporary;
    struct micros_bootstrap_expected_service expected[4];
    struct micros_bootstrap_expected_service valid_expected[4];
    struct micros_bootstrap_image_info images[4];
    struct micros_privilege_profile profiles[8];
    struct micros_privilege_profile valid_profiles[8];
    struct micros_bootstrap_manifest_plan plan;
    struct micros_bootstrap_manifest_plan sentinel;
    struct micros_bootstrap_diagnostic diagnostic;
};

bool test_vm_mapping_capacity(void)
{
    struct validation_fixture fixture;
    struct micros_bootstrap_manifest_plan plan;

    bootstrap_manifest_test_initialize_validation_fixture(&fixture);
    fixture.images[1].page_count = 4091;
    fixture.images[1].image_end =
        MICROS_USER_IMAGE_BASE
        + UINT64_C(4091) * MICROS_FRAME_SIZE;
    fixture.manifest.entries[0].user_page_limit = 4092;
    fixture.manifest.header.total_user_page_limit = 4096;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture.manifest,
            fixture.expected,
            2,
            fixture.images,
            2,
            fixture.profiles,
            2,
            4096,
            &plan
        ) == MICROS_BOOTSTRAP_OK
    );

    fixture.images[1].page_count = 4092;
    fixture.images[1].image_end =
        MICROS_USER_IMAGE_BASE
        + UINT64_C(4092) * MICROS_FRAME_SIZE;
    fixture.manifest.entries[0].user_page_limit = 4093;
    fixture.manifest.header.total_user_page_limit = 4097;
    EXPECT_TRUE(
        bootstrap_manifest_test_expect_validation_error(
            &fixture,
            4097,
            MICROS_BOOTSTRAP_ERROR_RANGE
        )
    );
    return true;
}

static void initialize_topology_inputs(struct topology_fixture *fixture)
{
    static const char *const profile_names[7] = {
        "BOOTSTRAP_LAUNCHER",
        "VM",
        "PM",
        "TTY",
        "RAMFS",
        "VFS",
        "APPLICATION",
    };
    size_t index;

    bootstrap_manifest_test_initialize_validation_fixture(&fixture->base);
    fixture->manifest = fixture->base.manifest;
    fixture->manifest.header.entry_count = 3;
    fixture->manifest.header.total_user_page_limit = 10;
    fixture->manifest.entries[2] =
        (struct micros_bootstrap_manifest_entry){
            .service_id = 3,
            .image_id = 103,
            .process_slot = 2,
            .stack_page_count = 1,
            .profile_id = 3,
            .prerequisites = UINT64_C(1) << 1,
            .ready_timeout_counter_ticks = 100,
            .user_page_limit = 3,
            .role_flags = MICROS_BOOTSTRAP_ROLE_PM,
        };
    bootstrap_manifest_test_set_name(fixture->manifest.entries[2].service_name, "pm");
    bootstrap_manifest_test_set_name(fixture->manifest.entries[2].profile_name, "PM");
    fixture->expected[0] = fixture->base.expected[0];
    fixture->expected[1] = fixture->base.expected[1];
    fixture->expected[2] = (struct micros_bootstrap_expected_service){
        .service_id = 3,
        .image_id = 103,
        .process_slot = 2,
        .profile_id = 3,
        .prerequisites = UINT64_C(1) << 1,
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VM)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS),
        .role_flags = MICROS_BOOTSTRAP_ROLE_PM,
    };
    bootstrap_manifest_test_set_name(fixture->expected[2].service_name, "pm");
    bootstrap_manifest_test_set_name(fixture->expected[2].profile_name, "PM");
    fixture->images[0] = fixture->base.images[0];
    fixture->images[1] = fixture->base.images[1];
    fixture->images[2] = fixture->base.images[1];
    fixture->images[2].image_id = 103;
    fixture->images[2].vm_boot_info_address = 0;
    fixture->images[2].vm_boot_info_size = 0;
    fixture->images[2].vm_boot_info_initially_zero = false;
    fixture->profiles[0] = fixture->base.profiles[0];
    fixture->profiles[1] = fixture->base.profiles[1];
    for (index = 2; index < 7; ++index) {
        fixture->profiles[index] = bootstrap_manifest_test_profile(
            (uint8_t)(index + 1),
            profile_names[index]
        );
    }
}

static bool accept_permuted_topology(struct topology_fixture *fixture)
{
    fixture->temporary = fixture->manifest.entries[2];
    fixture->manifest.entries[2] = fixture->manifest.entries[0];
    fixture->manifest.entries[0] = fixture->temporary;
    fixture->valid_manifest = fixture->manifest;
    memcpy(fixture->valid_expected, fixture->expected, sizeof(fixture->expected));
    memcpy(fixture->valid_profiles, fixture->profiles, sizeof(fixture->profiles));
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_OK
        && fixture->plan.pm_service_id == 3
        && fixture->plan.ordered_service_ids[0] == 1
        && fixture->plan.ordered_service_ids[1] == 2
        && fixture->plan.ordered_service_ids[2] == 3
    );
    return true;
}

static bool reject_application_profile_changes(struct topology_fixture *fixture)
{
    memset(&fixture->sentinel, 0xa5, sizeof(fixture->sentinel));
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->valid_manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->valid_profiles,
            6,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    fixture->profiles[6].call_targets = UINT32_C(1) << 3;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->valid_manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    memcpy(fixture->profiles, fixture->valid_profiles, sizeof(fixture->profiles));
    fixture->profiles[6].operations |= MICROS_PRIVILEGE_OPERATION_RECEIVE;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->valid_manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    return true;
}

static bool reject_standard_profile_changes(struct topology_fixture *fixture)
{
    memcpy(fixture->profiles, fixture->valid_profiles, sizeof(fixture->profiles));
    bootstrap_manifest_test_set_name(fixture->profiles[3].name, "TTY_BAD");
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->valid_manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    memcpy(fixture->profiles, fixture->valid_profiles, sizeof(fixture->profiles));
    fixture->profiles[2].operations &= ~MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->valid_manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    memcpy(fixture->profiles, fixture->valid_profiles, sizeof(fixture->profiles));
    fixture->profiles[2].call_targets |=
        UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RAMFS;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->valid_manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    memcpy(fixture->profiles, fixture->valid_profiles, sizeof(fixture->profiles));
    fixture->profiles[2].kernel_operations = 0;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->valid_manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    return true;
}

static bool reject_pm_role_changes(struct topology_fixture *fixture)
{
    fixture->manifest = fixture->valid_manifest;
    memcpy(fixture->expected, fixture->valid_expected, sizeof(fixture->expected));
    fixture->manifest.entries[0].prerequisites = UINT64_C(1);
    fixture->expected[2].prerequisites = UINT64_C(1);
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->valid_profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_ROLE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    fixture->manifest = fixture->valid_manifest;
    memcpy(fixture->expected, fixture->valid_expected, sizeof(fixture->expected));
    fixture->manifest.entries[0].role_flags = 0;
    fixture->expected[2].role_flags = 0;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->valid_profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_ROLE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    fixture->manifest = fixture->valid_manifest;
    fixture->manifest.entries[0].role_flags |= MICROS_BOOTSTRAP_ROLE_VM;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->valid_expected,
            3,
            fixture->images,
            3,
            fixture->valid_profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_ROLE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    fixture->manifest = fixture->valid_manifest;
    memcpy(fixture->expected, fixture->valid_expected, sizeof(fixture->expected));
    fixture->manifest.entries[0].process_slot = 3;
    fixture->expected[2].process_slot = 3;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->valid_profiles,
            7,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_ROLE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    return true;
}

static bool reject_prerequisite_cycles(struct topology_fixture *fixture)
{
    fixture->manifest = fixture->valid_manifest;
    memcpy(fixture->expected, fixture->valid_expected, sizeof(fixture->expected));
    fixture->manifest.entries[2].prerequisites = UINT64_C(1) << 2;
    fixture->expected[1].prerequisites = UINT64_C(1) << 2;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate_detailed(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->valid_profiles,
            7,
            32,
            &fixture->plan,
            &fixture->diagnostic
        ) == MICROS_BOOTSTRAP_ERROR_TOPOLOGY
        && fixture->diagnostic.reason
            == MICROS_BOOTSTRAP_DIAGNOSTIC_MANIFEST_CYCLE
        && fixture->diagnostic.service_id == 2
        && fixture->diagnostic.endpoint == MICROS_ENDPOINT_NONE
        && fixture->diagnostic.detail == UINT64_C(6)
    );
    fixture->manifest.entries[2].prerequisites = UINT64_C(1) << 3;
    fixture->expected[1].prerequisites = UINT64_C(1) << 3;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate_detailed(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->valid_profiles,
            7,
            32,
            &fixture->plan,
            &fixture->diagnostic
        ) == MICROS_BOOTSTRAP_ERROR_TOPOLOGY
        && fixture->diagnostic.reason
            == MICROS_BOOTSTRAP_DIAGNOSTIC_MANIFEST_CYCLE
        && fixture->diagnostic.service_id == 2
        && fixture->diagnostic.detail == UINT64_C(6)
    );
    return true;
}

static bool accept_probe_configuration(struct topology_fixture *fixture)
{
    fixture->manifest = fixture->valid_manifest;
    memcpy(fixture->expected, fixture->valid_expected, sizeof(fixture->expected));
    memcpy(fixture->profiles, fixture->valid_profiles, sizeof(fixture->profiles));
    fixture->manifest.header.entry_count = 4;
    fixture->manifest.header.total_user_page_limit = 13;
    fixture->manifest.entries[3] =
        (struct micros_bootstrap_manifest_entry){
            .service_id = 4,
            .image_id = 104,
            .process_slot = 3,
            .stack_page_count = 1,
            .profile_id = 24,
            .prerequisites = UINT64_C(1) << 2,
            .ready_timeout_counter_ticks = 100,
            .user_page_limit = 3,
        };
    bootstrap_manifest_test_set_name(fixture->manifest.entries[3].service_name, "probe");
    bootstrap_manifest_test_set_name(fixture->manifest.entries[3].profile_name, "PROBE");
    fixture->expected[3] = (struct micros_bootstrap_expected_service){
        .service_id = 4,
        .image_id = 104,
        .process_slot = 3,
        .profile_id = 24,
        .prerequisites = UINT64_C(1) << 2,
        .call_targets = UINT32_C(1) << 1,
    };
    bootstrap_manifest_test_set_name(fixture->expected[3].service_name, "probe");
    bootstrap_manifest_test_set_name(fixture->expected[3].profile_name, "PROBE");
    fixture->images[3] = fixture->images[2];
    fixture->images[3].image_id = 104;
    fixture->profiles[7] = bootstrap_manifest_test_profile(24, "PROBE");
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->expected,
            4,
            fixture->images,
            4,
            fixture->profiles,
            8,
            40,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_OK
        && fixture->plan.pm_service_id == 3
        && fixture->plan.ordered_service_ids[3] == 4
    );
    /* Verify canonical DS profile acceptance and malformed DS profile rejection */
    {
        struct micros_bootstrap_manifest ds_manifest = fixture->manifest;
        struct micros_bootstrap_expected_service ds_expected[4];
        struct micros_privilege_profile ds_profiles[8];

        memcpy(ds_expected, fixture->expected, sizeof(ds_expected));
        memcpy(ds_profiles, fixture->profiles, sizeof(ds_profiles));
        ds_manifest.entries[3].profile_id = MICROS_PRIVILEGE_PROFILE_DS;
        bootstrap_manifest_test_set_name(ds_manifest.entries[3].service_name, "ds");
        bootstrap_manifest_test_set_name(ds_manifest.entries[3].profile_name, "DS");
        ds_expected[3].profile_id = MICROS_PRIVILEGE_PROFILE_DS;
        bootstrap_manifest_test_set_name(ds_expected[3].service_name, "ds");
        bootstrap_manifest_test_set_name(ds_expected[3].profile_name, "DS");
        ds_profiles[7] = (struct micros_privilege_profile){
            .id = MICROS_PRIVILEGE_PROFILE_DS,
            .operations =
                MICROS_PRIVILEGE_OPERATION_RECEIVE
                | MICROS_PRIVILEGE_OPERATION_CALL
                | MICROS_PRIVILEGE_OPERATION_REPLY
                | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
                | MICROS_PRIVILEGE_OPERATION_NOTIFY,
            .call_targets =
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .notify_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_PM,
            .kernel_operations = 0,
        };
        bootstrap_manifest_test_set_name(ds_profiles[7].name, "DS");
        EXPECT_TRUE(
            micros_bootstrap_manifest_validate(
                &ds_manifest,
                ds_expected,
                4,
                fixture->images,
                4,
                ds_profiles,
                8,
                40,
                &fixture->plan
            ) == MICROS_BOOTSTRAP_OK
        );
        /* Reject DS profile notifying itself */
        ds_profiles[7].notify_targets |=
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS;
        EXPECT_TRUE(
            micros_bootstrap_manifest_validate(
                &ds_manifest,
                ds_expected,
                4,
                fixture->images,
                4,
                ds_profiles,
                8,
                40,
                &fixture->plan
            ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        );
        /* Reject DS calling a non-launcher target even on non-PM manifests */
        ds_profiles[7].notify_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_PM;
        ds_profiles[7].call_targets |=
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_PM;
        ds_expected[3].call_targets = ds_profiles[7].call_targets;
        EXPECT_TRUE(
            micros_bootstrap_manifest_validate(
                &ds_manifest,
                ds_expected,
                4,
                fixture->images,
                4,
                ds_profiles,
                8,
                40,
                &fixture->plan
            ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        );
        /* Verify TTY -> DS call_targets passes both io_service_profiles_match and validate_console_profile */
        ds_profiles[7].call_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
        ds_expected[3].call_targets = ds_profiles[7].call_targets;
        {
            struct micros_bootstrap_manifest tty_ds_manifest = ds_manifest;
            struct micros_bootstrap_expected_service tty_ds_expected[5];
            struct micros_bootstrap_image_info tty_ds_images[5];

            memcpy(tty_ds_expected, ds_expected, sizeof(ds_expected));
            memcpy(tty_ds_images, fixture->images, sizeof(fixture->images));
            tty_ds_manifest.header.entry_count = 5;
            tty_ds_manifest.header.total_user_page_limit = 16;
            /* Entry 3: TTY at required service_id=4, process_slot=3 */
            tty_ds_manifest.entries[3] = (struct micros_bootstrap_manifest_entry){
                .service_id = 4,
                .image_id = 104,
                .process_slot = 3,
                .stack_page_count = 1,
                .profile_id = MICROS_PRIVILEGE_PROFILE_TTY,
                .prerequisites = UINT64_C(1) << 2,
                .ready_timeout_counter_ticks = 100,
                .user_page_limit = 3,
                .role_flags = MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER,
                .device_base = MICROS_BOOTSTRAP_UART_BASE,
                .device_length = MICROS_BOOTSTRAP_UART_LENGTH,
                .irq_source = MICROS_BOOTSTRAP_UART_IRQ,
            };
            bootstrap_manifest_test_set_name(tty_ds_manifest.entries[3].service_name, "tty");
            bootstrap_manifest_test_set_name(tty_ds_manifest.entries[3].profile_name, "TTY");
            tty_ds_expected[3] = (struct micros_bootstrap_expected_service){
                .service_id = 4,
                .image_id = 104,
                .process_slot = 3,
                .profile_id = MICROS_PRIVILEGE_PROFILE_TTY,
                .prerequisites = UINT64_C(1) << 2,
                .call_targets =
                    (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                    | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS),
                .role_flags = MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER,
                .irq_source = MICROS_BOOTSTRAP_UART_IRQ,
                .device_base = MICROS_BOOTSTRAP_UART_BASE,
                .device_length = MICROS_BOOTSTRAP_UART_LENGTH,
            };
            bootstrap_manifest_test_set_name(tty_ds_expected[3].service_name, "tty");
            bootstrap_manifest_test_set_name(tty_ds_expected[3].profile_name, "TTY");
            /* Entry 4: DS at service_id=5, process_slot=4 */
            tty_ds_manifest.entries[4] = ds_manifest.entries[3];
            tty_ds_manifest.entries[4].service_id = 5;
            tty_ds_manifest.entries[4].image_id = 105;
            tty_ds_manifest.entries[4].process_slot = 4;
            tty_ds_manifest.entries[4].prerequisites = UINT64_C(1) << 3;
            tty_ds_expected[4] = ds_expected[3];
            tty_ds_expected[4].service_id = 5;
            tty_ds_expected[4].image_id = 105;
            tty_ds_expected[4].process_slot = 4;
            tty_ds_expected[4].prerequisites = UINT64_C(1) << 3;
            tty_ds_images[4] = fixture->images[2];
            tty_ds_images[4].image_id = 105;
            ds_profiles[3].call_targets |=
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS;
            EXPECT_TRUE(
                micros_bootstrap_manifest_validate(
                    &tty_ds_manifest,
                    tty_ds_expected,
                    5,
                    tty_ds_images,
                    5,
                    ds_profiles,
                    8,
                    40,
                    &fixture->plan
                ) == MICROS_BOOTSTRAP_OK
            );
        }
        /* Verify canonical SCHED profile acceptance and invalid SCHED rejection */
        {
            struct micros_bootstrap_manifest sched_manifest = ds_manifest;
            struct micros_bootstrap_expected_service sched_expected[5];
            struct micros_bootstrap_image_info sched_images[5];
            struct micros_privilege_profile sched_profiles[9];

            memcpy(sched_expected, ds_expected, sizeof(ds_expected));
            memcpy(sched_images, fixture->images, sizeof(fixture->images));
            memcpy(sched_profiles, ds_profiles, sizeof(ds_profiles));
            sched_profiles[3].call_targets =
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER;
            sched_manifest.header.entry_count = 5;
            sched_manifest.header.total_user_page_limit = 16;
            sched_manifest.entries[4] = ds_manifest.entries[3];
            sched_manifest.entries[4].service_id = 5;
            sched_manifest.entries[4].image_id = 105;
            sched_manifest.entries[4].process_slot = 4;
            sched_manifest.entries[4].profile_id = MICROS_PRIVILEGE_PROFILE_SCHED;
            sched_manifest.entries[4].prerequisites = UINT64_C(1) << 3;
            bootstrap_manifest_test_set_name(sched_manifest.entries[4].service_name, "sched");
            bootstrap_manifest_test_set_name(sched_manifest.entries[4].profile_name, "SCHED");
            sched_expected[4] = ds_expected[3];
            sched_expected[4].service_id = 5;
            sched_expected[4].image_id = 105;
            sched_expected[4].process_slot = 4;
            sched_expected[4].profile_id = MICROS_PRIVILEGE_PROFILE_SCHED;
            sched_expected[4].prerequisites = UINT64_C(1) << 3;
            sched_expected[4].call_targets =
                (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS);
            bootstrap_manifest_test_set_name(sched_expected[4].service_name, "sched");
            bootstrap_manifest_test_set_name(sched_expected[4].profile_name, "SCHED");
            sched_images[4] = fixture->images[2];
            sched_images[4].image_id = 105;
            sched_profiles[8] = (struct micros_privilege_profile){
                .id = MICROS_PRIVILEGE_PROFILE_SCHED,
                .operations =
                    MICROS_PRIVILEGE_OPERATION_RECEIVE
                    | MICROS_PRIVILEGE_OPERATION_CALL
                    | MICROS_PRIVILEGE_OPERATION_REPLY
                    | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
                .call_targets =
                    (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                    | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS),
                .kernel_operations = MICROS_KERNEL_OPERATION_SCHED_CONTROL,
            };
            bootstrap_manifest_test_set_name(sched_profiles[8].name, "SCHED");
            EXPECT_TRUE(
                micros_bootstrap_manifest_validate(
                    &sched_manifest,
                    sched_expected,
                    5,
                    sched_images,
                    5,
                    sched_profiles,
                    9,
                    40,
                    &fixture->plan
                ) == MICROS_BOOTSTRAP_OK
            );
            /* Reject SCHED missing SCHED_CONTROL kernel operation */
            sched_profiles[8].kernel_operations = 0;
            EXPECT_TRUE(
                micros_bootstrap_manifest_validate(
                    &sched_manifest,
                    sched_expected,
                    5,
                    sched_images,
                    5,
                    sched_profiles,
                    9,
                    40,
                    &fixture->plan
                ) == MICROS_BOOTSTRAP_ERROR_PROFILE
            );
            /* Reject SCHED calling PM */
            sched_profiles[8].kernel_operations =
                MICROS_KERNEL_OPERATION_SCHED_CONTROL;
            sched_profiles[8].call_targets |=
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_PM;
            sched_expected[4].call_targets = sched_profiles[8].call_targets;
            EXPECT_TRUE(
                micros_bootstrap_manifest_validate(
                    &sched_manifest,
                    sched_expected,
                    5,
                    sched_images,
                    5,
                    sched_profiles,
                    9,
                    40,
                    &fixture->plan
                ) == MICROS_BOOTSTRAP_ERROR_PROFILE
            );
            /* Verify canonical RS profile acceptance and invalid RS rejection */
            {
                struct micros_bootstrap_manifest rs_manifest = sched_manifest;
                struct micros_bootstrap_expected_service rs_expected[6];
                struct micros_bootstrap_image_info rs_images[6];
                struct micros_privilege_profile rs_profiles[10];

                sched_profiles[8].call_targets =
                    (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                    | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS);
                sched_expected[4].call_targets = sched_profiles[8].call_targets;
                memcpy(rs_expected, sched_expected, sizeof(sched_expected));
                memcpy(rs_images, sched_images, sizeof(sched_images));
                memcpy(rs_profiles, sched_profiles, sizeof(sched_profiles));
                rs_manifest.header.entry_count = 6;
                rs_manifest.header.total_user_page_limit = 19;
                rs_manifest.entries[5] = sched_manifest.entries[4];
                rs_manifest.entries[5].service_id = 6;
                rs_manifest.entries[5].image_id = 106;
                rs_manifest.entries[5].process_slot = 5;
                rs_manifest.entries[5].profile_id = MICROS_PRIVILEGE_PROFILE_RS;
                rs_manifest.entries[5].prerequisites = UINT64_C(1) << 4;
                bootstrap_manifest_test_set_name(
                    rs_manifest.entries[5].service_name,
                    "rs"
                );
                bootstrap_manifest_test_set_name(
                    rs_manifest.entries[5].profile_name,
                    "RS"
                );
                rs_expected[5] = sched_expected[4];
                rs_expected[5].service_id = 6;
                rs_expected[5].image_id = 106;
                rs_expected[5].process_slot = 5;
                rs_expected[5].profile_id = MICROS_PRIVILEGE_PROFILE_RS;
                rs_expected[5].prerequisites = UINT64_C(1) << 4;
                rs_expected[5].call_targets =
                    (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                    | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
                    | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED);
                bootstrap_manifest_test_set_name(
                    rs_expected[5].service_name,
                    "rs"
                );
                bootstrap_manifest_test_set_name(
                    rs_expected[5].profile_name,
                    "RS"
                );
                rs_images[5] = sched_images[4];
                rs_images[5].image_id = 106;
                rs_profiles[9] = (struct micros_privilege_profile){
                    .id = MICROS_PRIVILEGE_PROFILE_RS,
                    .operations =
                        MICROS_PRIVILEGE_OPERATION_RECEIVE
                        | MICROS_PRIVILEGE_OPERATION_CALL
                        | MICROS_PRIVILEGE_OPERATION_REPLY
                        | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
                        | MICROS_PRIVILEGE_OPERATION_NOTIFY,
                    .call_targets = rs_expected[5].call_targets,
                    .notify_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
                    .kernel_operations = 0,
                };
                bootstrap_manifest_test_set_name(rs_profiles[9].name, "RS");
                /* APPLICATION may also target installed DS and RS profiles */
                rs_profiles[6].call_targets |=
                    (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
                    | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS);
                EXPECT_TRUE(
                    micros_bootstrap_manifest_validate(
                        &rs_manifest,
                        rs_expected,
                        6,
                        rs_images,
                        6,
                        rs_profiles,
                        10,
                        40,
                        &fixture->plan
                    ) == MICROS_BOOTSTRAP_OK
                );
                /* Reject RS claiming kernel privilege */
                rs_profiles[9].kernel_operations =
                    MICROS_KERNEL_OPERATION_BOOTSTRAP_CONTROL;
                EXPECT_TRUE(
                    micros_bootstrap_manifest_validate(
                        &rs_manifest,
                        rs_expected,
                        6,
                        rs_images,
                        6,
                        rs_profiles,
                        10,
                        40,
                        &fixture->plan
                    ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                );
                /* Reject RS notifying itself */
                rs_profiles[9].kernel_operations = 0;
                rs_profiles[9].notify_targets |=
                    UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS;
                EXPECT_TRUE(
                    micros_bootstrap_manifest_validate(
                        &rs_manifest,
                        rs_expected,
                        6,
                        rs_images,
                        6,
                        rs_profiles,
                        10,
                        40,
                        &fixture->plan
                    ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                );
                /* Reject RS calling VM */
                rs_profiles[9].notify_targets =
                    UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS;
                rs_profiles[9].call_targets |=
                    UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VM;
                rs_expected[5].call_targets = rs_profiles[9].call_targets;
                EXPECT_TRUE(
                    micros_bootstrap_manifest_validate(
                        &rs_manifest,
                        rs_expected,
                        6,
                        rs_images,
                        6,
                        rs_profiles,
                        10,
                        40,
                        &fixture->plan
                    ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                );
                /* Verify canonical BLK profile acceptance and invalid BLK rejection */
                {
                    struct micros_bootstrap_manifest blk_manifest = rs_manifest;
                    struct micros_bootstrap_expected_service blk_expected[7];
                    struct micros_bootstrap_image_info blk_images[7];
                    struct micros_privilege_profile blk_profiles[11];

                    rs_profiles[9].call_targets =
                        (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                        | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
                        | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED);
                    rs_expected[5].call_targets = rs_profiles[9].call_targets;
                    memcpy(blk_expected, rs_expected, sizeof(rs_expected));
                    memcpy(blk_images, rs_images, sizeof(rs_images));
                    memcpy(blk_profiles, rs_profiles, sizeof(rs_profiles));
                    blk_manifest.header.entry_count = 7;
                    blk_manifest.header.total_user_page_limit = 22;
                    blk_manifest.entries[6] = rs_manifest.entries[5];
                    blk_manifest.entries[6].service_id = 7;
                    blk_manifest.entries[6].image_id = 107;
                    blk_manifest.entries[6].process_slot = 6;
                    blk_manifest.entries[6].profile_id = MICROS_PRIVILEGE_PROFILE_BLK;
                    blk_manifest.entries[6].prerequisites = UINT64_C(1) << 4;
                    bootstrap_manifest_test_set_name(
                        blk_manifest.entries[6].service_name,
                        "blk"
                    );
                    bootstrap_manifest_test_set_name(
                        blk_manifest.entries[6].profile_name,
                        "BLK"
                    );
                    blk_expected[6] = rs_expected[5];
                    blk_expected[6].service_id = 7;
                    blk_expected[6].image_id = 107;
                    blk_expected[6].process_slot = 6;
                    blk_expected[6].profile_id = MICROS_PRIVILEGE_PROFILE_BLK;
                    blk_expected[6].prerequisites = UINT64_C(1) << 4;
                    blk_expected[6].call_targets =
                        (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                        | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS);
                    bootstrap_manifest_test_set_name(
                        blk_expected[6].service_name,
                        "blk"
                    );
                    bootstrap_manifest_test_set_name(
                        blk_expected[6].profile_name,
                        "BLK"
                    );
                    blk_images[6] = rs_images[5];
                    blk_images[6].image_id = 107;
                    blk_profiles[10] = (struct micros_privilege_profile){
                        .id = MICROS_PRIVILEGE_PROFILE_BLK,
                        .operations =
                            MICROS_PRIVILEGE_OPERATION_RECEIVE
                            | MICROS_PRIVILEGE_OPERATION_CALL
                            | MICROS_PRIVILEGE_OPERATION_REPLY
                            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
                        .call_targets = blk_expected[6].call_targets,
                        .notify_targets = 0,
                        .kernel_operations = MICROS_KERNEL_OPERATION_DEVICE_CONTROL,
                    };
                    bootstrap_manifest_test_set_name(blk_profiles[10].name, "BLK");
                    /* VFS may target installed BLK */
                    blk_profiles[5].call_targets |=
                        UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BLK;
                    EXPECT_TRUE(
                        micros_bootstrap_manifest_validate(
                            &blk_manifest,
                            blk_expected,
                            7,
                            blk_images,
                            7,
                            blk_profiles,
                            11,
                            48,
                            &fixture->plan
                        ) == MICROS_BOOTSTRAP_OK
                    );
                    /* Verify RS IRQ_POLICY and BLK IRQ_CONTROL + VirtIO irq_mask acceptance & bounds */
                    blk_profiles[9].kernel_operations = MICROS_KERNEL_OPERATION_IRQ_POLICY;
                    blk_profiles[10].kernel_operations =
                        MICROS_KERNEL_OPERATION_DEVICE_CONTROL
                        | MICROS_KERNEL_OPERATION_IRQ_CONTROL;
                    blk_profiles[10].irq_mask = MICROS_IRQ_VIRTIO_MASK;
                    EXPECT_TRUE(
                        micros_bootstrap_manifest_validate(
                            &blk_manifest,
                            blk_expected,
                            7,
                            blk_images,
                            7,
                            blk_profiles,
                            11,
                            48,
                            &fixture->plan
                        ) == MICROS_BOOTSTRAP_OK
                    );
                    /* Reject BLK requesting IRQ outside VirtIO range (e.g. UART IRQ 10) */
                    blk_profiles[10].irq_mask = UINT32_C(1) << MICROS_BOOTSTRAP_UART_IRQ;
                    EXPECT_TRUE(
                        micros_bootstrap_manifest_validate(
                            &blk_manifest,
                            blk_expected,
                            7,
                            blk_images,
                            7,
                            blk_profiles,
                            11,
                            48,
                            &fixture->plan
                        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                    );
                    /* Restore canonical BLK/RS before continuing */
                    blk_profiles[9].kernel_operations = 0;
                    blk_profiles[10].kernel_operations = MICROS_KERNEL_OPERATION_DEVICE_CONTROL;
                    blk_profiles[10].irq_mask = 0;
                    /* Reject APPLICATION attempting to call BLK directly */
                    blk_profiles[6].call_targets |=
                        UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BLK;
                    EXPECT_TRUE(
                        micros_bootstrap_manifest_validate(
                            &blk_manifest,
                            blk_expected,
                            7,
                            blk_images,
                            7,
                            blk_profiles,
                            11,
                            48,
                            &fixture->plan
                        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                    );
                    /* Reject BLK missing BLK_CONTROL kernel operation */
                    blk_profiles[6].call_targets &=
                        ~(UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BLK);
                    blk_profiles[10].kernel_operations = 0;
                    EXPECT_TRUE(
                        micros_bootstrap_manifest_validate(
                            &blk_manifest,
                            blk_expected,
                            7,
                            blk_images,
                            7,
                            blk_profiles,
                            11,
                            48,
                            &fixture->plan
                        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                    );
                    /* Verify canonical MFS profile acceptance and invalid MFS rejection */
                    {
                        struct micros_bootstrap_manifest mfs_manifest = blk_manifest;
                        struct micros_bootstrap_expected_service mfs_expected[7];
                        struct micros_bootstrap_image_info mfs_images[7];
                        struct micros_privilege_profile mfs_profiles[12];

                        blk_profiles[10].kernel_operations =
                            MICROS_KERNEL_OPERATION_DEVICE_CONTROL;
                        memcpy(mfs_expected, blk_expected, sizeof(blk_expected));
                        memcpy(mfs_images, blk_images, sizeof(blk_images));
                        memcpy(mfs_profiles, blk_profiles, sizeof(blk_profiles));
                        /* Replace slot 5 (RS) with MFS so 7-entry manifest stays within capacity */
                        mfs_manifest.entries[5].profile_id = MICROS_PRIVILEGE_PROFILE_MFS;
                        mfs_manifest.entries[5].prerequisites = UINT64_C(1) << 6;
                        bootstrap_manifest_test_set_name(
                            mfs_manifest.entries[5].service_name,
                            "mfs"
                        );
                        bootstrap_manifest_test_set_name(
                            mfs_manifest.entries[5].profile_name,
                            "MFS"
                        );
                        mfs_expected[5].profile_id = MICROS_PRIVILEGE_PROFILE_MFS;
                        mfs_expected[5].prerequisites = UINT64_C(1) << 6;
                        mfs_expected[5].call_targets =
                            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
                            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_DS)
                            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BLK);
                        bootstrap_manifest_test_set_name(
                            mfs_expected[5].service_name,
                            "mfs"
                        );
                        bootstrap_manifest_test_set_name(
                            mfs_expected[5].profile_name,
                            "MFS"
                        );
                        mfs_profiles[11] = (struct micros_privilege_profile){
                            .id = MICROS_PRIVILEGE_PROFILE_MFS,
                            .operations =
                                MICROS_PRIVILEGE_OPERATION_RECEIVE
                                | MICROS_PRIVILEGE_OPERATION_CALL
                                | MICROS_PRIVILEGE_OPERATION_REPLY
                                | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
                            .call_targets = mfs_expected[5].call_targets,
                            .notify_targets = 0,
                            .kernel_operations = 0,
                        };
                        bootstrap_manifest_test_set_name(mfs_profiles[11].name, "MFS");
                        /* VFS may target installed MFS */
                        mfs_profiles[5].call_targets |=
                            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_MFS;
                        EXPECT_TRUE(
                            micros_bootstrap_manifest_validate(
                                &mfs_manifest,
                                mfs_expected,
                                7,
                                mfs_images,
                                7,
                                mfs_profiles,
                                12,
                                48,
                                &fixture->plan
                            ) == MICROS_BOOTSTRAP_OK
                        );
                        /* Reject APPLICATION targeting MFS directly */
                        mfs_profiles[6].call_targets |=
                            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_MFS;
                        EXPECT_TRUE(
                            micros_bootstrap_manifest_validate(
                                &mfs_manifest,
                                mfs_expected,
                                7,
                                mfs_images,
                                7,
                                mfs_profiles,
                                12,
                                48,
                                &fixture->plan
                            ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                        );
                        /* Reject MFS claiming kernel privilege */
                        mfs_profiles[6].call_targets &=
                            ~(UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_MFS);
                        {
                            uint32_t calls = mfs_profiles[11].call_targets;

                            mfs_profiles[11].call_targets &=
                                ~(UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BLK);
                            mfs_expected[5].call_targets = mfs_profiles[11].call_targets;
                            EXPECT_TRUE(
                                micros_bootstrap_manifest_validate(
                                    &mfs_manifest, mfs_expected, 7, mfs_images, 7,
                                    mfs_profiles, 12, 48, &fixture->plan
                                ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                            );
                            mfs_expected[5].call_targets = calls;
                            mfs_profiles[11].call_targets = calls;
                        }
                        mfs_profiles[11].kernel_operations =
                            MICROS_KERNEL_OPERATION_DEVICE_CONTROL;
                        EXPECT_TRUE(
                            micros_bootstrap_manifest_validate(
                                &mfs_manifest,
                                mfs_expected,
                                7,
                                mfs_images,
                                7,
                                mfs_profiles,
                                12,
                                48,
                                &fixture->plan
                            ) == MICROS_BOOTSTRAP_ERROR_PROFILE
                        );
                    }
                }
            }
        }
    }
    return true;
}

static bool reject_probe_role_and_application_profile(struct topology_fixture *fixture)
{
    {
        struct micros_bootstrap_manifest probe_manifest = fixture->manifest;
        struct micros_bootstrap_expected_service probe_expected[4];

        memcpy(probe_expected, fixture->expected, sizeof(probe_expected));
        probe_manifest.entries[3].role_flags =
            MICROS_BOOTSTRAP_ROLE_PM;
        probe_expected[3].role_flags = MICROS_BOOTSTRAP_ROLE_PM;
        fixture->plan = fixture->sentinel;
        EXPECT_TRUE(
            micros_bootstrap_manifest_validate(
                &probe_manifest,
                probe_expected,
                4,
                fixture->images,
                4,
                fixture->profiles,
                8,
                40,
                &fixture->plan
            ) == MICROS_BOOTSTRAP_ERROR_ROLE
            && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
        );
    }
    {
        struct micros_bootstrap_manifest probe_manifest = fixture->manifest;
        struct micros_bootstrap_expected_service probe_expected[4];

        memcpy(probe_expected, fixture->expected, sizeof(probe_expected));
        probe_manifest.entries[3].profile_id =
            MICROS_PRIVILEGE_PROFILE_APPLICATION;
        bootstrap_manifest_test_set_name(
            probe_manifest.entries[3].profile_name,
            "APPLICATION"
        );
        probe_expected[3].profile_id =
            MICROS_PRIVILEGE_PROFILE_APPLICATION;
        probe_expected[3].call_targets =
            (
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_PM
            ) | (
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_VFS
            );
        bootstrap_manifest_test_set_name(probe_expected[3].profile_name, "APPLICATION");
        fixture->plan = fixture->sentinel;
        EXPECT_TRUE(
            micros_bootstrap_manifest_validate(
                &probe_manifest,
                probe_expected,
                4,
                fixture->images,
                4,
                fixture->profiles,
                8,
                40,
                &fixture->plan
            ) == MICROS_BOOTSTRAP_ERROR_PROFILE
            && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
        );
    }
    return true;
}

static bool reject_probe_authority(struct topology_fixture *fixture)
{
    {
        struct micros_bootstrap_expected_service probe_expected[4];

        memcpy(probe_expected, fixture->expected, sizeof(probe_expected));
        fixture->profiles[7].call_targets |= UINT32_C(1) << 9;
        probe_expected[3].call_targets = fixture->profiles[7].call_targets;
        fixture->plan = fixture->sentinel;
        EXPECT_TRUE(
            micros_bootstrap_manifest_validate(
                &fixture->manifest,
                probe_expected,
                4,
                fixture->images,
                4,
                fixture->profiles,
                8,
                40,
                &fixture->plan
            ) == MICROS_BOOTSTRAP_ERROR_PROFILE
            && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
        );
    }
    fixture->profiles[7] = bootstrap_manifest_test_profile(24, "PROBE");
    fixture->profiles[7].kernel_operations = MICROS_KERNEL_OPERATION_PM_CONTROL;
    fixture->plan = fixture->sentinel;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->expected,
            4,
            fixture->images,
            4,
            fixture->profiles,
            8,
            40,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
        && memcmp(&fixture->plan, &fixture->sentinel, sizeof(fixture->plan)) == 0
    );
    return true;
}

static bool check_handoff_probe_configuration(struct topology_fixture *fixture)
{
    fixture->manifest = fixture->valid_manifest;
    memcpy(fixture->expected, fixture->valid_expected, sizeof(fixture->expected));
    memset(fixture->profiles, 0, sizeof(fixture->profiles));
    fixture->profiles[0] = fixture->valid_profiles[0];
    fixture->profiles[1] = fixture->valid_profiles[1];
    fixture->profiles[2] = (struct micros_privilege_profile){
        .id = 3,
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL,
        .call_targets =
            (
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
            ) | (
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_VM
            ),
    };
    bootstrap_manifest_test_set_name(fixture->profiles[2].name, "VM_HANDOFF_PROBE");
    fixture->manifest.entries[0].role_flags = 0;
    bootstrap_manifest_test_set_name(
        fixture->manifest.entries[0].service_name,
        "vm-handoff-probe"
    );
    bootstrap_manifest_test_set_name(
        fixture->manifest.entries[0].profile_name,
        "VM_HANDOFF_PROBE"
    );
    fixture->expected[2].role_flags = 0;
    fixture->expected[2].call_targets = fixture->profiles[2].call_targets;
    bootstrap_manifest_test_set_name(fixture->expected[2].service_name, "vm-handoff-probe");
    bootstrap_manifest_test_set_name(fixture->expected[2].profile_name, "VM_HANDOFF_PROBE");
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            3,
            32,
            &fixture->plan
        ) == MICROS_BOOTSTRAP_OK
        && fixture->plan.pm_service_id == 0
    );
    fixture->manifest.entries[2].prerequisites = UINT64_C(1) << 2;
    fixture->expected[1].prerequisites = UINT64_C(1) << 2;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate_detailed(
            &fixture->manifest,
            fixture->expected,
            3,
            fixture->images,
            3,
            fixture->profiles,
            3,
            32,
            &fixture->plan,
            &fixture->diagnostic
        ) == MICROS_BOOTSTRAP_ERROR_TOPOLOGY
        && fixture->diagnostic.reason
            == MICROS_BOOTSTRAP_DIAGNOSTIC_MANIFEST_CYCLE
        && fixture->diagnostic.service_id == 2
        && fixture->diagnostic.detail == UINT64_C(6)
    );
    return true;
}

static bool check_mfs_root_pm_rs_profile(struct topology_fixture *fixture)
{
    struct micros_bootstrap_manifest mfs_manifest = fixture->valid_manifest;
    struct micros_bootstrap_expected_service mfs_expected[6];
    struct micros_bootstrap_image_info mfs_images[6];
    struct micros_privilege_profile mfs_profiles[10];

    memset(mfs_expected, 0, sizeof(mfs_expected));
    memset(mfs_images, 0, sizeof(mfs_images));
    memset(mfs_profiles, 0, sizeof(mfs_profiles));

    /* Profiles: LAUNCHER(0), VM(1), PM(2), TTY(3), VFS(4), APPLICATION(5),
     * DS(6), SCHED(7), RS(8), BLK(9)... wait: omit RAMFS to select mfs_root! */
    mfs_profiles[0] = fixture->valid_profiles[0]; /* LAUNCHER */
    mfs_profiles[1] = fixture->valid_profiles[1]; /* VM */
    mfs_profiles[1].operations |= MICROS_PRIVILEGE_OPERATION_NOTIFY;
    mfs_profiles[1].notify_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS;
    mfs_profiles[1].kernel_operations |= MICROS_KERNEL_OPERATION_VM_FILE;
    mfs_profiles[2] = fixture->valid_profiles[2]; /* PM */
    mfs_profiles[2].call_targets |= UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS;
    mfs_profiles[3] = fixture->valid_profiles[3]; /* TTY */
    mfs_profiles[4] = fixture->valid_profiles[5]; /* VFS */
    mfs_profiles[4].call_targets =
        (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
        | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_TTY)
        | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_MFS)
        | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VM);
    mfs_profiles[5] = fixture->valid_profiles[6]; /* APPLICATION */
    mfs_profiles[6] = (struct micros_privilege_profile){
        .id = MICROS_PRIVILEGE_PROFILE_BLK,
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .kernel_operations = MICROS_KERNEL_OPERATION_DEVICE_CONTROL,
    };
    bootstrap_manifest_test_set_name(mfs_profiles[6].name, "BLK");
    mfs_profiles[7] = (struct micros_privilege_profile){
        .id = MICROS_PRIVILEGE_PROFILE_MFS,
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets =
            (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER)
            | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BLK),
    };
    bootstrap_manifest_test_set_name(mfs_profiles[7].name, "MFS");
    mfs_profiles[8] = (struct micros_privilege_profile){
        .id = MICROS_PRIVILEGE_PROFILE_RS,
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .notify_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
    };
    bootstrap_manifest_test_set_name(mfs_profiles[8].name, "RS");

    memcpy(mfs_expected, fixture->valid_expected, sizeof(fixture->valid_expected[0]) * 3U);
    memcpy(mfs_images, fixture->images, sizeof(fixture->images[0]) * 3U);
    mfs_expected[2].call_targets = mfs_profiles[2].call_targets;

    /* 1. Accept PM optional TARGET(RS) under mfs_root when RS profile is present */
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &mfs_manifest, mfs_expected, 3, mfs_images, 3, mfs_profiles, 9, 40, &fixture->plan
        ) == MICROS_BOOTSTRAP_OK
    );

    /* 2. Reject PM targeting non-RS optional service (e.g. MFS) under mfs_root */
    mfs_profiles[2].call_targets |= UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_MFS;
    mfs_expected[2].call_targets = mfs_profiles[2].call_targets;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &mfs_manifest, mfs_expected, 3, mfs_images, 3, mfs_profiles, 9, 40, &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
    );

    /* 3. Reject PM targeting RS under mfs_root when RS profile is absent */
    mfs_profiles[2].call_targets =
        fixture->valid_profiles[2].call_targets
        | (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS);
    mfs_expected[2].call_targets = mfs_profiles[2].call_targets;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &mfs_manifest, mfs_expected, 3, mfs_images, 3, mfs_profiles, 8, 40, &fixture->plan
        ) == MICROS_BOOTSTRAP_ERROR_PROFILE
    );

    /* 4. Accept PM without TARGET(RS) under mfs_root when RS profile is absent */
    mfs_profiles[2].call_targets = fixture->valid_profiles[2].call_targets;
    mfs_expected[2].call_targets = mfs_profiles[2].call_targets;
    EXPECT_TRUE(
        micros_bootstrap_manifest_validate(
            &mfs_manifest, mfs_expected, 3, mfs_images, 3, mfs_profiles, 8, 40, &fixture->plan
        ) == MICROS_BOOTSTRAP_OK
    );
    return true;
}

bool test_three_service_topology(void)
{
    struct topology_fixture fixture;

    memset(fixture.expected, 0, sizeof(fixture.expected));
    memset(fixture.valid_expected, 0, sizeof(fixture.valid_expected));
    memset(fixture.images, 0, sizeof(fixture.images));
    memset(fixture.profiles, 0, sizeof(fixture.profiles));
    memset(fixture.valid_profiles, 0, sizeof(fixture.valid_profiles));
    initialize_topology_inputs(&fixture);
    return (
        accept_permuted_topology(&fixture)
        && reject_application_profile_changes(&fixture)
        && reject_standard_profile_changes(&fixture)
        && reject_pm_role_changes(&fixture)
        && reject_prerequisite_cycles(&fixture)
        && accept_probe_configuration(&fixture)
        && reject_probe_role_and_application_profile(&fixture)
        && reject_probe_authority(&fixture)
        && check_handoff_probe_configuration(&fixture)
        && check_mfs_root_pm_rs_profile(&fixture)
    );
}
