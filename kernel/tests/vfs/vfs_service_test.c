#include "kernel/tests/vfs/vfs_service_test.h"
#include "micros/stack_observation.h"
#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/platform/plic.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/memory/user_address_space_internal.h"
#include "kernel/tests/vfs/vfs_service_test_fixture.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/bootstrap.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/ramfs.h"
#include "micros/tty.h"
#include "micros/vfs.h"
#include "tests/qemu/vfs_service_protocol.h"

#define MICROS_VFS_TEST_EXCEPTION_BREAKPOINT UINT64_C(3)
#define MICROS_VFS_TEST_UART_LSR UINT8_C(5)
#define MICROS_VFS_TEST_UART_LSR_THRE UINT8_C(0x20)
#define MICROS_VFS_TEST_UART_LSR_TEMT UINT8_C(0x40)
#define MICROS_VFS_TEST_UART_DRAIN_LIMIT UINT64_C(1000000)

static const struct micros_privilege_profile profiles[] = {
    {
        .id =
            MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .name = "BOOTSTRAP_LAUNCHER",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_REPLY,
        .kernel_operations =
            MICROS_KERNEL_OPERATION_BOOTSTRAP_CONTROL,
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_VM,
        .name = "VM",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY,
        .call_targets =
            UINT32_C(1)
            << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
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
            UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
            | UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VM
            | UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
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
            UINT32_C(1)
            << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        .notify_targets =
            UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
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
            UINT32_C(1)
            << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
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
            (
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
            ) | (
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_TTY
            ) | (
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RAMFS
            ),
    },
    {
        .id = MICROS_PRIVILEGE_PROFILE_APPLICATION,
        .name = "APPLICATION",
        .operations = MICROS_PRIVILEGE_OPERATION_CALL,
        .call_targets =
            (
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_PM
            ) | (
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS
            ),
    },
    {
        .id = MICROS_VFS_TEST_APPLICATION_PROFILE_ID,
        .name = "VFS_TEST_APPLICATION",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL,
        .call_targets =
            (
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
            ) | (
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS
            ),
    },
};

static const struct micros_bootstrap_expected_service
    expected_services[] = {
        {
            .service_id = MICROS_VFS_TEST_LAUNCHER_SERVICE_ID,
            .image_id = 101,
            .process_slot = 0,
            .profile_id =
                MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .service_name = "bootstrap-launcher",
            .profile_name = "BOOTSTRAP_LAUNCHER",
            .call_targets = 0,
            .role_flags = MICROS_BOOTSTRAP_ROLE_CONTROLLER,
        },
        {
            .service_id = MICROS_VFS_TEST_VM_SERVICE_ID,
            .image_id = 102,
            .process_slot = 1,
            .profile_id = MICROS_PRIVILEGE_PROFILE_VM,
            .service_name = "vm",
            .profile_name = "VM",
            .prerequisites = UINT64_C(1),
            .call_targets =
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .role_flags = MICROS_BOOTSTRAP_ROLE_VM,
        },
        {
            .service_id = MICROS_VFS_TEST_PM_SERVICE_ID,
            .image_id = 103,
            .process_slot = 2,
            .profile_id = MICROS_PRIVILEGE_PROFILE_PM,
            .service_name = "pm",
            .profile_name = "PM",
            .prerequisites =
                UINT64_C(1)
                << (MICROS_VFS_TEST_VM_SERVICE_ID - 1),
            .call_targets =
                UINT32_C(1)
                    << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
                | UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VM
                | UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS,
            .role_flags = MICROS_BOOTSTRAP_ROLE_PM,
        },
        {
            .service_id = MICROS_VFS_TEST_TTY_SERVICE_ID,
            .image_id = 104,
            .process_slot = 3,
            .profile_id = MICROS_PRIVILEGE_PROFILE_TTY,
            .service_name = "tty",
            .profile_name = "TTY",
            .prerequisites =
                UINT64_C(1)
                << (MICROS_VFS_TEST_PM_SERVICE_ID - 1),
            .call_targets =
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .role_flags = MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER,
            .irq_source = MICROS_TTY_UART_IRQ_SOURCE,
            .device_base = MICROS_TTY_UART_PHYSICAL_BASE,
            .device_length = MICROS_TTY_UART_MAPPED_LENGTH,
        },
        {
            .service_id = MICROS_VFS_TEST_RAMFS_SERVICE_ID,
            .image_id = 105,
            .process_slot = 4,
            .profile_id = MICROS_PRIVILEGE_PROFILE_RAMFS,
            .service_name = "ramfs",
            .profile_name = "RAMFS",
            .prerequisites =
                UINT64_C(1)
                << (MICROS_VFS_TEST_TTY_SERVICE_ID - 1),
            .call_targets =
                UINT32_C(1)
                << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
        },
        {
            .service_id = MICROS_VFS_TEST_VFS_SERVICE_ID,
            .image_id = 106,
            .process_slot = 5,
            .profile_id = MICROS_PRIVILEGE_PROFILE_VFS,
            .service_name = "vfs",
            .profile_name = "VFS",
            .prerequisites =
                UINT64_C(1)
                << (MICROS_VFS_TEST_RAMFS_SERVICE_ID - 1),
            .call_targets =
                (
                    UINT32_C(1)
                    << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
                ) | (
                    UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_TTY
                ) | (
                    UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RAMFS
                ),
        },
        {
            .service_id = MICROS_VFS_TEST_APPLICATION_SERVICE_ID,
            .image_id = MICROS_VFS_TEST_APPLICATION_IMAGE_ID,
            .process_slot =
                MICROS_VFS_TEST_APPLICATION_PROCESS_SLOT,
            .profile_id =
                MICROS_VFS_TEST_APPLICATION_PROFILE_ID,
            .service_name = "vfs-test-application",
            .profile_name = "VFS_TEST_APPLICATION",
            .prerequisites =
                UINT64_C(1)
                << (MICROS_VFS_TEST_VFS_SERVICE_ID - 1),
            .call_targets =
                (
                    UINT32_C(1)
                    << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
                ) | (
                    UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS
                ),
        },
    };

static const struct micros_bootstrap_scheduler_policy policies[] = {
    {
        .service_id = MICROS_VFS_TEST_LAUNCHER_SERVICE_ID,
        .priority = 4,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_VFS_TEST_VM_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_VFS_TEST_PM_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_VFS_TEST_TTY_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_VFS_TEST_RAMFS_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_VFS_TEST_VFS_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
    {
        .service_id = MICROS_VFS_TEST_APPLICATION_SERVICE_ID,
        .priority = 8,
        .preemptible = true,
        .quantum_counter_ticks = UINT64_C(0x00000000000f4240),
    },
};

static const struct micros_bootstrap_runtime_config runtime_config = {
    .manifest = &micros_vfs_service_test_manifest,
    .expected_services = expected_services,
    .expected_service_count =
        sizeof(expected_services) / sizeof(expected_services[0]),
    .images = micros_vfs_service_test_images,
    .image_count = MICROS_VFS_TEST_SERVICE_COUNT,
    .profiles = profiles,
    .profile_count = sizeof(profiles) / sizeof(profiles[0]),
    .policies = policies,
    .policy_count = sizeof(policies) / sizeof(policies[0]),
    .scheduler_preemption_interval = UINT64_C(100000),
};

static _Noreturn void vfs_test_failure(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const char *reason
)
{
    MICROS_TRAP_PANIC(
        hart == NULL ? 0 : hart->hardware_id,
        reason,
        frame
    );
}

static bool vfs_test_uart_is_physically_drained(void)
{
    volatile uint8_t *uart = (volatile uint8_t *)micros_mmio_phys_to_virt(
        micros_platform_uart_physical_base()
    );
    uint64_t attempt;

    for (
        attempt = 0;
        attempt < MICROS_VFS_TEST_UART_DRAIN_LIMIT;
        ++attempt
    ) {
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        if (
            (
                uart[MICROS_VFS_TEST_UART_LSR]
                & (
                    MICROS_VFS_TEST_UART_LSR_THRE
                    | MICROS_VFS_TEST_UART_LSR_TEMT
                )
            )
            == (
                MICROS_VFS_TEST_UART_LSR_THRE
                | MICROS_VFS_TEST_UART_LSR_TEMT
            )
        ) {
            return true;
        }
    }
    return false;
}

_Noreturn void micros_vfs_service_test_launch(void)
{
    micros_bootstrap_runtime_launch(&runtime_config);
}

struct vfs_test_terminal_state {
    const struct micros_bootstrap_control_state *bootstrap;
    const struct micros_vm_handoff_state *vm;
    const struct micros_tty_handoff_runtime_state *tty;
    const struct micros_endpoint_registry *registry;
    const struct micros_grant_registry *grants;
    const struct micros_kernel_objects *objects;
    const struct micros_bootstrap_binding *application;
    struct micros_thread_handle current;
};

static bool vfs_test_match_report_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct vfs_test_terminal_state *state
)
{
    state->bootstrap = micros_bootstrap_runtime_state();
    state->vm = micros_vm_handoff_runtime_state();
    state->tty = micros_tty_handoff_runtime_state();
    state->registry = micros_ipc_runtime_registry();
    state->grants = micros_grant_runtime_registry();
    state->objects = micros_kernel_object_runtime_registry();
    return (
        hart != NULL
        && frame != NULL
        && frame->scause == MICROS_VFS_TEST_EXCEPTION_BREAKPOINT
        && frame->sepc == micros_vfs_service_test_report_address
        && state->bootstrap != NULL
        && state->objects != NULL
    );
}

static bool vfs_test_authenticate_reporter(
    struct vfs_test_terminal_state *state
)
{
    state->application = micros_bootstrap_control_find_binding(
        state->bootstrap,
        MICROS_VFS_TEST_APPLICATION_SERVICE_ID
    );
    return (
        state->application != NULL
        && micros_hart_current_thread(
            state->objects,
            micros_kernel_object_runtime_boot_hart_handle(),
            &state->current
        ) == MICROS_KERNEL_OBJECT_OK
        && state->current.slot == state->application->thread.slot
        && state->current.generation
            == state->application->thread.generation
    );
}

static void vfs_test_classify_report(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    switch (frame->a0) {
    case MICROS_VFS_TEST_FAILURE_CONFIGURATION:
        vfs_test_failure(hart, frame, "vfs-service-test-configuration");
    case MICROS_VFS_TEST_FAILURE_READY:
        vfs_test_failure(hart, frame, "vfs-service-test-ready");
    case MICROS_VFS_TEST_FAILURE_FILESYSTEM:
        vfs_test_failure(hart, frame, "vfs-service-test-filesystem");
    case MICROS_VFS_TEST_FAILURE_DIRECTORY:
        vfs_test_failure(hart, frame, "vfs-service-test-directory");
    case MICROS_VFS_TEST_FAILURE_CONSOLE:
        vfs_test_failure(hart, frame, "vfs-service-test-console");
    case MICROS_VFS_TEST_FAILURE_DRAIN:
        vfs_test_failure(hart, frame, "vfs-service-test-drain");
    case MICROS_VFS_TEST_REPORT_MAGIC:
        return;
    default:
        vfs_test_failure(hart, frame, "vfs-service-test-report");
    }
}

static bool vfs_test_terminal_state_is_valid(
    const struct vfs_test_terminal_state *state
)
{
    return (
        state->vm != NULL
        && state->tty != NULL
        && state->registry != NULL
        && state->grants != NULL
        && state->bootstrap->entry_count
            == MICROS_VFS_TEST_SERVICE_COUNT
        && state->bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED
        && state->vm->phase == MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        && state->tty->handoff.console_phase == MICROS_TTY_CONSOLE_OWNED
        && state->tty->handoff.route_phase == MICROS_TTY_ROUTE_IDLE
        && state->tty->handoff.claimed_source == 0
        && !state->tty->handoff.deadline_armed
        && state->tty->service_id == MICROS_VFS_TEST_TTY_SERVICE_ID
        && uart_console_handoff_is_active()
        && riscv_external_interrupt_is_enabled()
        && micros_plic_validate(MICROS_PLIC_ENABLED)
        && state->grants->active_count == 0
        && micros_bootstrap_runtime_validate() == MICROS_BOOTSTRAP_OK
        && micros_vm_handoff_runtime_validate(
            state->bootstrap,
            state->registry,
            state->objects
        ) == MICROS_VM_HANDOFF_OK
        && micros_tty_handoff_runtime_validate(
            state->bootstrap,
            state->registry,
            state->objects
        ) == MICROS_TTY_HANDOFF_OK
        && micros_user_address_space_validate_tty_uart_mapping(
            state->tty->process,
            state->tty->root_physical_address
        ) == MICROS_USER_ADDRESS_SPACE_OK
        && micros_grant_runtime_validate() == MICROS_GRANT_OK
    );
}

static bool vfs_test_all_services_are_ready(
    const struct micros_bootstrap_control_state *bootstrap
)
{
    size_t index;

    for (index = 0; index < bootstrap->entry_count; ++index) {
        if (
            bootstrap->transitions.entries[index].state
                != MICROS_BOOTSTRAP_SERVICE_READY
        ) {
            return false;
        }
    }
    return true;
}

static _Noreturn void vfs_test_shutdown(void)
{
    MICROS_TEST_STACK_REPORT(); (void)sbi_system_reset(
        SBI_RESET_TYPE_SHUTDOWN,
        SBI_RESET_REASON_NONE
    );
    for (;;) {
        __asm__ volatile("wfi");
    }
}

enum micros_vfs_service_test_trap_result
micros_vfs_service_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct vfs_test_terminal_state state;

    if (!vfs_test_match_report_trap(hart, frame, &state)) {
        return MICROS_VFS_SERVICE_TEST_TRAP_MISMATCH;
    }
    if (!vfs_test_authenticate_reporter(&state)) {
        return MICROS_VFS_SERVICE_TEST_TRAP_MISMATCH;
    }
    vfs_test_classify_report(hart, frame);
    if (!vfs_test_terminal_state_is_valid(&state)) {
        vfs_test_failure(hart, frame, "vfs-service-test-state");
    }
    if (!vfs_test_all_services_are_ready(state.bootstrap)) {
        vfs_test_failure(hart, frame, "vfs-service-test-readiness");
    }
    if (!vfs_test_uart_is_physically_drained()) {
        vfs_test_failure(hart, frame, "vfs-service-test-uart-drain");
    }
    vfs_test_shutdown();
}
