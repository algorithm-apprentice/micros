#include "kernel/boot/init_shell_bootstrap.h"

#include "micros/net.h"
#include "micros/tty.h"

#define TARGET(profile) \
    (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_##profile)

#ifdef MICROS_BUILD_FULL_OS
#define ROOT_FS_TARGETS (TARGET(MFS) | TARGET(VM))
#define ROOT_FS_PREREQUISITE (UINT64_C(1) << (MICROS_INIT_SHELL_MFS_SERVICE_ID - 1))
#define VM_FILE_OPERATION MICROS_KERNEL_OPERATION_VM_FILE
#define VM_FILE_NOTIFY MICROS_PRIVILEGE_OPERATION_NOTIFY
#define VFS_NET_TARGET (TARGET(NET) | TARGET(DS) | TARGET(RS) | TARGET(SCHED))
#define PM_RS_TARGET TARGET(RS)
#define MFS_RECOVERY_TARGETS (TARGET(DS) | TARGET(RS))
#elif defined(MICROS_BUILD_MFS_ROOT)
#define ROOT_FS_TARGETS (TARGET(MFS) | TARGET(VM))
#define ROOT_FS_PREREQUISITE (UINT64_C(1) << (MICROS_INIT_SHELL_MFS_SERVICE_ID - 1))
#define VM_FILE_OPERATION MICROS_KERNEL_OPERATION_VM_FILE
#define VM_FILE_NOTIFY MICROS_PRIVILEGE_OPERATION_NOTIFY
#define VFS_NET_TARGET UINT32_C(0)
#define PM_RS_TARGET UINT32_C(0)
#define MFS_RECOVERY_TARGETS UINT32_C(0)
#elif defined(MICROS_BUILD_NET_TEST)
#define ROOT_FS_TARGETS (TARGET(RAMFS) | TARGET(VM))
#define ROOT_FS_PREREQUISITE UINT64_C(16)
#define VM_FILE_OPERATION UINT64_C(0)
#define VM_FILE_NOTIFY UINT32_C(0)
#define VFS_NET_TARGET TARGET(NET)
#define PM_RS_TARGET UINT32_C(0)
#define MFS_RECOVERY_TARGETS UINT32_C(0)
#else
#define ROOT_FS_TARGETS (TARGET(RAMFS) | TARGET(VM))
#define ROOT_FS_PREREQUISITE UINT64_C(16)
#define VM_FILE_OPERATION UINT64_C(0)
#define VM_FILE_NOTIFY UINT32_C(0)
#define VFS_NET_TARGET UINT32_C(0)
#define PM_RS_TARGET UINT32_C(0)
#define MFS_RECOVERY_TARGETS UINT32_C(0)
#endif

static const struct micros_privilege_profile profiles[] = {
    {
        .id = MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .name = "BOOTSTRAP_LAUNCHER",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_REPLY,
        .kernel_operations =
            MICROS_KERNEL_OPERATION_BOOTSTRAP_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_VM,
        .name = "VM",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY | VM_FILE_NOTIFY,
#ifdef MICROS_BUILD_MFS_ROOT
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK),
        .notify_targets = TARGET(VFS),
#else
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
#endif
        .kernel_operations = MICROS_KERNEL_OPERATION_VM_HANDOFF | VM_FILE_OPERATION,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_PM,
        .name = "PM",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER)
            | TARGET(VM)
            | TARGET(VFS)
            | PM_RS_TARGET,
        .kernel_operations = MICROS_KERNEL_OPERATION_PM_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_TTY,
        .name = "TTY",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .notify_targets = TARGET(VFS),
        .kernel_operations = MICROS_KERNEL_OPERATION_TTY_CONTROL,
    },
#ifdef MICROS_BUILD_MFS_ROOT
    {
        .id = MICROS_PRIVILEGE_PROFILE_BLK,
        .name = "BLK",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .kernel_operations = MICROS_KERNEL_OPERATION_DEVICE_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_MFS,
        .name = "MFS",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK) | MFS_RECOVERY_TARGETS,
    },
#else
    {
        .id = MICROS_PRIVILEGE_PROFILE_RAMFS,
        .name = "RAMFS",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
    },
#endif
    {
        .id = MICROS_PRIVILEGE_PROFILE_VFS,
        .name = "VFS",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER)
            | TARGET(TTY)
            | ROOT_FS_TARGETS
            | VFS_NET_TARGET,
        .notify_targets = TARGET(PM),
        .kernel_operations =
            MICROS_KERNEL_OPERATION_PLATFORM_CONTROL
            | MICROS_KERNEL_OPERATION_DEVICE_CONTROL,
    },
#if defined(MICROS_BUILD_NET_TEST) || defined(MICROS_BUILD_FULL_OS)
    {
        .id = MICROS_PRIVILEGE_PROFILE_NET,
        .name = "NET",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_NOTIFY
            | MICROS_PRIVILEGE_OPERATION_IPC_FILTER,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .notify_targets = TARGET(VFS),
        .kernel_operations =
            MICROS_KERNEL_OPERATION_DEVICE_CONTROL
            | MICROS_KERNEL_OPERATION_IRQ_CONTROL,
        .irq_mask = MICROS_IRQ_VIRTIO_MASK,
    },
#endif
#ifdef MICROS_BUILD_FULL_OS
    {
        .id = MICROS_PRIVILEGE_PROFILE_DS,
        .name = "DS",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .notify_targets = TARGET(PM) | TARGET(VFS) | TARGET(SCHED) | TARGET(RS),
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_SCHED,
        .name = "SCHED",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS),
        .kernel_operations = MICROS_KERNEL_OPERATION_SCHED_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_RS,
        .name = "RS",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS) | TARGET(SCHED),
        .notify_targets = TARGET(PM) | TARGET(VFS),
        .kernel_operations =
            MICROS_KERNEL_OPERATION_DEVICE_POLICY
            | MICROS_KERNEL_OPERATION_IRQ_POLICY,
    },
#endif
    {
        .id = MICROS_PRIVILEGE_PROFILE_APPLICATION,
        .name = "APPLICATION",
        .operations = MICROS_PRIVILEGE_OPERATION_CALL,
        .call_targets = TARGET(PM) | TARGET(VFS) | TARGET(VM),
    },
};

static const struct micros_bootstrap_expected_service
    expected_services[] = {
        {
            .service_id = 1,
            .image_id = 101,
            .process_slot = 0,
            .profile_id =
                MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .service_name = "bootstrap-launcher",
            .profile_name = "BOOTSTRAP_LAUNCHER",
            .role_flags = MICROS_BOOTSTRAP_ROLE_CONTROLLER,
        },
        {
            .service_id = 2,
            .image_id = 102,
            .process_slot = 1,
            .profile_id = MICROS_PRIVILEGE_PROFILE_VM,
            .service_name = "vm",
            .profile_name = "VM",
            .prerequisites = UINT64_C(1),
#ifdef MICROS_BUILD_MFS_ROOT
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK),
#else
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
#endif
            .role_flags = MICROS_BOOTSTRAP_ROLE_VM,
        },
        {
            .service_id = 3,
            .image_id = 103,
            .process_slot = 2,
            .profile_id = MICROS_PRIVILEGE_PROFILE_PM,
            .service_name = "pm",
            .profile_name = "PM",
            .prerequisites = UINT64_C(2),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER)
                | TARGET(VM)
                | TARGET(VFS)
                | PM_RS_TARGET,
            .role_flags = MICROS_BOOTSTRAP_ROLE_PM,
        },
        {
            .service_id = 4,
            .image_id = 104,
            .process_slot = 3,
            .profile_id = MICROS_PRIVILEGE_PROFILE_TTY,
            .service_name = "tty",
            .profile_name = "TTY",
            .prerequisites = UINT64_C(4),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
            .role_flags = MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER,
            .irq_source = MICROS_TTY_UART_IRQ_SOURCE,
            .device_base = MICROS_TTY_UART_PHYSICAL_BASE,
            .device_length = MICROS_TTY_UART_MAPPED_LENGTH,
        },
        {
            .service_id = 5,
            .image_id = 105,
            .process_slot = 4,
#ifdef MICROS_BUILD_MFS_ROOT
            .profile_id = MICROS_PRIVILEGE_PROFILE_BLK,
            .service_name = "blk",
            .profile_name = "BLK",
#else
            .profile_id = MICROS_PRIVILEGE_PROFILE_RAMFS,
            .service_name = "ramfs",
            .profile_name = "RAMFS",
#endif
            .prerequisites = UINT64_C(8),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        },
        {
            .service_id = 6,
            .image_id = 106,
            .process_slot = 5,
            .profile_id = MICROS_PRIVILEGE_PROFILE_VFS,
            .service_name = "vfs",
            .profile_name = "VFS",
            .prerequisites = ROOT_FS_PREREQUISITE,
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER)
                | TARGET(TTY)
                | ROOT_FS_TARGETS
                | VFS_NET_TARGET,
        },
#ifdef MICROS_BUILD_MFS_ROOT
        {
            .service_id = MICROS_INIT_SHELL_MFS_SERVICE_ID,
            .image_id = 107,
            .process_slot = 6,
            .profile_id = MICROS_PRIVILEGE_PROFILE_MFS,
            .service_name = "mfs",
            .profile_name = "MFS",
            .prerequisites = UINT64_C(16),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK) | MFS_RECOVERY_TARGETS,
        },
#endif
#ifdef MICROS_BUILD_FULL_OS
        {
            .service_id = MICROS_INIT_SHELL_FULL_OS_NET_SERVICE_ID,
            .image_id = 108,
            .process_slot = 7,
            .profile_id = MICROS_PRIVILEGE_PROFILE_NET,
            .service_name = "net",
            .profile_name = "NET",
            .prerequisites = UINT64_C(32),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        },
        {
            .service_id = MICROS_INIT_SHELL_FULL_OS_DS_SERVICE_ID,
            .image_id = 109,
            .process_slot = 8,
            .profile_id = MICROS_PRIVILEGE_PROFILE_DS,
            .service_name = "ds",
            .profile_name = "DS",
            .prerequisites = UINT64_C(128),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        },
        {
            .service_id = MICROS_INIT_SHELL_FULL_OS_SCHED_SERVICE_ID,
            .image_id = 110,
            .process_slot = 9,
            .profile_id = MICROS_PRIVILEGE_PROFILE_SCHED,
            .service_name = "sched",
            .profile_name = "SCHED",
            .prerequisites = UINT64_C(256),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS),
        },
        {
            .service_id = MICROS_INIT_SHELL_FULL_OS_RS_SERVICE_ID,
            .image_id = 111,
            .process_slot = 10,
            .profile_id = MICROS_PRIVILEGE_PROFILE_RS,
            .service_name = "rs",
            .profile_name = "RS",
            .prerequisites = UINT64_C(256) | UINT64_C(512),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS) | TARGET(SCHED),
        },
#elif defined(MICROS_BUILD_NET_TEST)
        {
            .service_id = MICROS_NET_SERVICE_ID,
            .image_id = 107,
            .process_slot = 6,
            .profile_id = MICROS_PRIVILEGE_PROFILE_NET,
            .service_name = "net",
            .profile_name = "NET",
            .prerequisites = UINT64_C(32),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        },
#endif
    };

static const struct micros_bootstrap_scheduler_policy policies[] = {
    {1, 4, true, 0, UINT64_C(1000000)},
    {2, 8, true, 0, UINT64_C(1000000)},
    {3, 8, true, 0, UINT64_C(1000000)},
    {4, 8, true, 0, UINT64_C(1000000)},
    {5, 8, true, 0, UINT64_C(1000000)},
    {6, 8, true, 0, UINT64_C(1000000)},
#ifdef MICROS_BUILD_MFS_ROOT
    {MICROS_INIT_SHELL_MFS_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
#endif
#ifdef MICROS_BUILD_FULL_OS
    {MICROS_INIT_SHELL_FULL_OS_NET_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
    {MICROS_INIT_SHELL_FULL_OS_DS_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
    {MICROS_INIT_SHELL_FULL_OS_SCHED_SERVICE_ID, 4, true, 0, UINT64_C(1000000)},
    {MICROS_INIT_SHELL_FULL_OS_RS_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
#elif defined(MICROS_BUILD_NET_TEST)
    {MICROS_NET_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
#endif
};

const struct micros_bootstrap_runtime_config
    micros_init_shell_boot_config = {
        .manifest = &micros_init_shell_boot_manifest,
        .expected_services = expected_services,
        .expected_service_count = sizeof(expected_services) / sizeof(expected_services[0]),
        .images = micros_init_shell_boot_images,
        .image_count = MICROS_INIT_SHELL_SERVICE_COUNT,
        .profiles = profiles,
        .profile_count = sizeof(profiles) / sizeof(profiles[0]),
        .policies = policies,
        .policy_count = sizeof(policies) / sizeof(policies[0]),
        .scheduler_preemption_interval = UINT64_C(100000),
    };
