#include "kernel/boot/init_shell_bootstrap.h"

#include "micros/net.h"
#include "micros/tty.h"

#define TARGET(profile) \
    (UINT32_C(1) << PRIVILEGE_PROFILE_##profile)

#ifdef MICROS_BUILD_FULL_OS
#define ROOT_FS_TARGETS (TARGET(MFS) | TARGET(VM))
#define ROOT_FS_PREREQUISITE (UINT64_C(1) << (INIT_SHELL_MFS_SERVICE_ID - 1))
#define VM_FILE_OPERATION KERNEL_OPERATION_VM_FILE
#define VM_FILE_NOTIFY PRIVILEGE_OPERATION_NOTIFY
#define VFS_NET_TARGET (TARGET(NET) | TARGET(DS) | TARGET(RS) | TARGET(SCHED))
#define PM_RS_TARGET TARGET(RS)
#define MFS_RECOVERY_TARGETS (TARGET(DS) | TARGET(RS))
#elif defined(MICROS_BUILD_MFS_ROOT)
#define ROOT_FS_TARGETS (TARGET(MFS) | TARGET(VM))
#define ROOT_FS_PREREQUISITE (UINT64_C(1) << (INIT_SHELL_MFS_SERVICE_ID - 1))
#define VM_FILE_OPERATION KERNEL_OPERATION_VM_FILE
#define VM_FILE_NOTIFY PRIVILEGE_OPERATION_NOTIFY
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

static const struct privilege_profile profiles[] = {
    {
        .id = PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .name = "BOOTSTRAP_LAUNCHER",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_REPLY,
        .kernel_operations =
            KERNEL_OPERATION_BOOTSTRAP_CONTROL,
    },
    {
        .id = PRIVILEGE_PROFILE_VM,
        .name = "VM",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY | VM_FILE_NOTIFY,
#ifdef MICROS_BUILD_MFS_ROOT
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK),
        .notify_targets = TARGET(VFS),
#else
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
#endif
        .kernel_operations = KERNEL_OPERATION_VM_HANDOFF | VM_FILE_OPERATION,
    },
    {
        .id = PRIVILEGE_PROFILE_PM,
        .name = "PM",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER)
            | TARGET(VM)
            | TARGET(VFS)
            | PM_RS_TARGET,
        .kernel_operations = KERNEL_OPERATION_PM_CONTROL,
    },
    {
        .id = PRIVILEGE_PROFILE_TTY,
        .name = "TTY",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .notify_targets = TARGET(VFS),
        .kernel_operations = KERNEL_OPERATION_TTY_CONTROL,
    },
#ifdef MICROS_BUILD_MFS_ROOT
    {
        .id = PRIVILEGE_PROFILE_BLK,
        .name = "BLK",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .kernel_operations =
            KERNEL_OPERATION_DEVICE_CONTROL
            | KERNEL_OPERATION_IRQ_CONTROL,
        .irq_mask = IRQ_VIRTIO_MASK,
    },
    {
        .id = PRIVILEGE_PROFILE_MFS,
        .name = "MFS",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE
            | PRIVILEGE_OPERATION_SENDA,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK) | MFS_RECOVERY_TARGETS,
        .send_targets = TARGET(VFS),
    },
#else
    {
        .id = PRIVILEGE_PROFILE_RAMFS,
        .name = "RAMFS",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
    },
#endif
    {
        .id = PRIVILEGE_PROFILE_VFS,
        .name = "VFS",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE
            | PRIVILEGE_OPERATION_NOTIFY
#ifdef MICROS_BUILD_MFS_ROOT
            | PRIVILEGE_OPERATION_SENDA
#endif
            ,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER)
            | TARGET(TTY)
            | ROOT_FS_TARGETS
            | VFS_NET_TARGET,
#ifdef MICROS_BUILD_MFS_ROOT
        .send_targets = TARGET(MFS),
#endif
        .notify_targets = TARGET(PM),
        .kernel_operations =
            KERNEL_OPERATION_PLATFORM_CONTROL
            | KERNEL_OPERATION_DEVICE_CONTROL,
    },
#if defined(MICROS_BUILD_NET_TEST) || defined(MICROS_BUILD_FULL_OS)
    {
        .id = PRIVILEGE_PROFILE_NET,
        .name = "NET",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE
            | PRIVILEGE_OPERATION_NOTIFY
            | PRIVILEGE_OPERATION_IPC_FILTER,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .notify_targets = TARGET(VFS),
        .kernel_operations =
            KERNEL_OPERATION_DEVICE_CONTROL
            | KERNEL_OPERATION_IRQ_CONTROL,
        .irq_mask = IRQ_VIRTIO_MASK,
    },
#endif
#ifdef MICROS_BUILD_FULL_OS
    {
        .id = PRIVILEGE_PROFILE_DS,
        .name = "DS",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE
            | PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        .notify_targets = TARGET(PM) | TARGET(VFS) | TARGET(SCHED) | TARGET(RS),
    },
    {
        .id = PRIVILEGE_PROFILE_SCHED,
        .name = "SCHED",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS),
        .kernel_operations = KERNEL_OPERATION_SCHED_CONTROL,
    },
    {
        .id = PRIVILEGE_PROFILE_RS,
        .name = "RS",
        .operations = PRIVILEGE_OPERATION_RECEIVE
            | PRIVILEGE_OPERATION_CALL
            | PRIVILEGE_OPERATION_REPLY
            | PRIVILEGE_OPERATION_REPLY_RECEIVE
            | PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS) | TARGET(SCHED),
        .notify_targets = TARGET(PM) | TARGET(VFS),
        .kernel_operations =
            KERNEL_OPERATION_DEVICE_POLICY
            | KERNEL_OPERATION_IRQ_POLICY,
    },
#endif
    {
        .id = PRIVILEGE_PROFILE_APPLICATION,
        .name = "APPLICATION",
        .operations = PRIVILEGE_OPERATION_CALL,
        .call_targets = TARGET(PM) | TARGET(VFS) | TARGET(VM),
    },
};

static const struct bootstrap_expected_service
    expected_services[] = {
        {
            .service_id = 1,
            .image_id = 101,
            .process_slot = 0,
            .profile_id =
                PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .service_name = "bootstrap-launcher",
            .profile_name = "BOOTSTRAP_LAUNCHER",
            .role_flags = BOOTSTRAP_ROLE_CONTROLLER,
        },
        {
            .service_id = 2,
            .image_id = 102,
            .process_slot = 1,
            .profile_id = PRIVILEGE_PROFILE_VM,
            .service_name = "vm",
            .profile_name = "VM",
            .prerequisites = UINT64_C(1),
#ifdef MICROS_BUILD_MFS_ROOT
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK),
#else
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
#endif
            .role_flags = BOOTSTRAP_ROLE_VM,
        },
        {
            .service_id = 3,
            .image_id = 103,
            .process_slot = 2,
            .profile_id = PRIVILEGE_PROFILE_PM,
            .service_name = "pm",
            .profile_name = "PM",
            .prerequisites = UINT64_C(2),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER)
                | TARGET(VM)
                | TARGET(VFS)
                | PM_RS_TARGET,
            .role_flags = BOOTSTRAP_ROLE_PM,
        },
        {
            .service_id = 4,
            .image_id = 104,
            .process_slot = 3,
            .profile_id = PRIVILEGE_PROFILE_TTY,
            .service_name = "tty",
            .profile_name = "TTY",
            .prerequisites = UINT64_C(4),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
            .role_flags = BOOTSTRAP_ROLE_CONSOLE_OWNER,
            .irq_source = TTY_UART_IRQ_SOURCE,
            .device_base = TTY_UART_PHYSICAL_BASE,
            .device_length = TTY_UART_MAPPED_LENGTH,
        },
        {
            .service_id = 5,
            .image_id = 105,
            .process_slot = 4,
#ifdef MICROS_BUILD_MFS_ROOT
            .profile_id = PRIVILEGE_PROFILE_BLK,
            .service_name = "blk",
            .profile_name = "BLK",
#else
            .profile_id = PRIVILEGE_PROFILE_RAMFS,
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
            .profile_id = PRIVILEGE_PROFILE_VFS,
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
            .service_id = INIT_SHELL_MFS_SERVICE_ID,
            .image_id = 107,
            .process_slot = 6,
            .profile_id = PRIVILEGE_PROFILE_MFS,
            .service_name = "mfs",
            .profile_name = "MFS",
            .prerequisites = UINT64_C(16),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(BLK) | MFS_RECOVERY_TARGETS,
        },
#endif
#ifdef MICROS_BUILD_FULL_OS
        {
            .service_id = INIT_SHELL_FULL_OS_NET_SERVICE_ID,
            .image_id = 108,
            .process_slot = 7,
            .profile_id = PRIVILEGE_PROFILE_NET,
            .service_name = "net",
            .profile_name = "NET",
            .prerequisites = UINT64_C(32),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        },
        {
            .service_id = INIT_SHELL_FULL_OS_DS_SERVICE_ID,
            .image_id = 109,
            .process_slot = 8,
            .profile_id = PRIVILEGE_PROFILE_DS,
            .service_name = "ds",
            .profile_name = "DS",
            .prerequisites = UINT64_C(128),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        },
        {
            .service_id = INIT_SHELL_FULL_OS_SCHED_SERVICE_ID,
            .image_id = 110,
            .process_slot = 9,
            .profile_id = PRIVILEGE_PROFILE_SCHED,
            .service_name = "sched",
            .profile_name = "SCHED",
            .prerequisites = UINT64_C(256),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS),
        },
        {
            .service_id = INIT_SHELL_FULL_OS_RS_SERVICE_ID,
            .image_id = 111,
            .process_slot = 10,
            .profile_id = PRIVILEGE_PROFILE_RS,
            .service_name = "rs",
            .profile_name = "RS",
            .prerequisites = UINT64_C(256) | UINT64_C(512),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER) | TARGET(DS) | TARGET(SCHED),
        },
#elif defined(MICROS_BUILD_NET_TEST)
        {
            .service_id = NET_SERVICE_ID,
            .image_id = 107,
            .process_slot = 6,
            .profile_id = PRIVILEGE_PROFILE_NET,
            .service_name = "net",
            .profile_name = "NET",
            .prerequisites = UINT64_C(32),
            .call_targets = TARGET(BOOTSTRAP_LAUNCHER),
        },
#endif
    };

static const struct bootstrap_scheduler_policy policies[] = {
    {1, 4, true, 0, UINT64_C(1000000)},
    {2, 8, true, 0, UINT64_C(1000000)},
    {3, 8, true, 0, UINT64_C(1000000)},
    {4, 8, true, 0, UINT64_C(1000000)},
    {5, 8, true, 0, UINT64_C(1000000)},
    {6, 8, true, 0, UINT64_C(1000000)},
#ifdef MICROS_BUILD_MFS_ROOT
    {INIT_SHELL_MFS_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
#endif
#ifdef MICROS_BUILD_FULL_OS
    {INIT_SHELL_FULL_OS_NET_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
    {INIT_SHELL_FULL_OS_DS_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
    {INIT_SHELL_FULL_OS_SCHED_SERVICE_ID, 4, true, 0, UINT64_C(1000000)},
    {INIT_SHELL_FULL_OS_RS_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
#elif defined(MICROS_BUILD_NET_TEST)
    {NET_SERVICE_ID, 8, true, 0, UINT64_C(1000000)},
#endif
};

const struct bootstrap_runtime_config
    init_shell_boot_config = {
        .manifest = &init_shell_boot_manifest,
        .expected_services = expected_services,
        .expected_service_count = sizeof(expected_services) / sizeof(expected_services[0]),
        .images = init_shell_boot_images,
        .image_count = INIT_SHELL_SERVICE_COUNT,
        .profiles = profiles,
        .profile_count = sizeof(profiles) / sizeof(profiles[0]),
        .policies = policies,
        .policy_count = sizeof(policies) / sizeof(policies[0]),
        .scheduler_preemption_interval = UINT64_C(100000),
    };
