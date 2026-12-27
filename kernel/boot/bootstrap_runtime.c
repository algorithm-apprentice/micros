#include "kernel/boot/bootstrap_runtime_internal.h"
#include "lib/runtime/memory.h"
#include "micros/work_observation.h"
#include "tests/qemu/vm_validation_work.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/bootstrap_memory.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/platform_info.h"
#include "micros/scheduler.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"

#ifndef MICROS_ENABLE_KERNEL_VALIDATORS
#define MICROS_ENABLE_KERNEL_VALIDATORS 1
#endif

static struct bootstrap_runtime_context runtime_context;

struct bootstrap_runtime_context *bootstrap_runtime_context(void)
{
    return &runtime_context;
}

void bootstrap_runtime_set_preparation_diagnostic(
    struct bootstrap_runtime_context *runtime,
    enum bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    endpoint_t endpoint,
    uint64_t detail
)
{
    runtime->preparation_diagnostic.reason = reason;
    runtime->preparation_diagnostic.service_id = service_id;
    runtime->preparation_diagnostic.endpoint = endpoint;
    runtime->preparation_diagnostic.detail = detail;
}

void bootstrap_runtime_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

void bootstrap_runtime_copy_bytes(
    void *destination,
    const void *source,
    size_t size
)
{
    (void)micros_runtime_memcpy(destination, source, size);
}

bool bootstrap_runtime_bytes_equal(
    const void *left,
    const void *right,
    size_t size
)
{
    const unsigned char *a = left;
    const unsigned char *b = right;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if ((((uintptr_t)a | (uintptr_t)b) & 7U) == 0U) {
        while (size - i >= 8U) {
            uint64_t wa;
            uint64_t wb;

            __builtin_memcpy_inline(
                &wa, (const uint64_t *)__builtin_assume_aligned(a + i, 8U), 8U
            );
            __builtin_memcpy_inline(
                &wb, (const uint64_t *)__builtin_assume_aligned(b + i, 8U), 8U
            );
            if (wa != wb) {
                return false;
            }
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

_Noreturn void bootstrap_runtime_panic_runtime(const char *reason)
{
    struct hart *hart = kernel_object_runtime_boot_hart();

    KERNEL_PANIC(hart == NULL ? 0U : hart->hardware_id, reason);
}

const struct bootstrap_control_state *
bootstrap_runtime_state(void)
{
    return runtime_context.bootstrap_state.phase == BOOTSTRAP_PHASE_UNINITIALIZED
        ? NULL
        : &runtime_context.bootstrap_state;
}

struct bootstrap_control_state *
bootstrap_runtime_authoritative_state(void)
{
    return runtime_context.bootstrap_state.phase == BOOTSTRAP_PHASE_UNINITIALIZED
        ? NULL
        : &runtime_context.bootstrap_state;
}

bool bootstrap_runtime_is_active_controller(
    struct process_handle process
)
{
    return (
        runtime_context.bootstrap_state.phase == BOOTSTRAP_PHASE_RUNNING
        && runtime_context.bootstrap_state.controller_process.slot == process.slot
        && runtime_context.bootstrap_state.controller_process.generation == process.generation
    );
}

enum bootstrap_error bootstrap_runtime_validate(void)
{
#if !MICROS_ENABLE_KERNEL_VALIDATORS
    const struct bootstrap_runtime_context *runtime = bootstrap_runtime_context();
    return runtime->bootstrap_state.phase != BOOTSTRAP_PHASE_UNINITIALIZED
        ? BOOTSTRAP_OK : BOOTSTRAP_ERROR_INVARIANT;
#else
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    TEST_WORK_HIT("boot02-runtime", WORK_OWNER_KERNEL_BOOT,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    VM01_WORK_HIT("vm01-bootstrap-runtime", WORK_OWNER_KERNEL_BOOT,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
    struct kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct endpoint_registry *registry =
        ipc_runtime_authoritative_registry();
    const struct tty_handoff_runtime_state *tty =
        tty_handoff_runtime_state();
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();

    if (
        objects == NULL
        || registry == NULL
        || runtime->bootstrap_state.phase == BOOTSTRAP_PHASE_UNINITIALIZED
        || bootstrap_control_validate(
            &runtime->bootstrap_state, registry, objects
        ) != BOOTSTRAP_OK
        || frame_ownership_runtime_validate_metadata(objects)
            != FRAME_OWNERSHIP_OK
        || grant_runtime_validate() != GRANT_OK
        || (
            runtime->bootstrap_state.plan.console_service_id == 0U
                ? tty_handoff_runtime_state() != NULL
                : tty_handoff_runtime_validate(
                    &runtime->bootstrap_state, registry, objects
                ) != TTY_HANDOFF_OK
        )
    ) {
        return BOOTSTRAP_ERROR_INVARIANT;
    }
    if (
        runtime->bootstrap_state.plan.console_service_id != 0U
        && (
            tty == NULL
            || (
                tty->handoff.console_phase == TTY_CONSOLE_EARLY
                    ? !uart_console_begin_preflight()
                    : !uart_console_handoff_is_active()
            )
        )
    ) {
        return BOOTSTRAP_ERROR_INVARIANT;
    }
    for (size_t index = 0U; index < runtime->bootstrap_state.entry_count; ++index) {
        struct user_context context;

        if (
            user_address_space_validate(
                runtime->bootstrap_state.bindings[index].process
            ) != USER_ADDRESS_SPACE_OK
            || user_execution_inspect(
                runtime->bootstrap_state.bindings[index].thread, &context
            ) != USER_EXECUTION_OK
            || user_execution_validate_context(
                runtime->bootstrap_state.bindings[index].thread, &context
            ) != USER_EXECUTION_OK
        ) {
            return BOOTSTRAP_ERROR_INVARIANT;
        }
    }
    return BOOTSTRAP_OK;
#endif
}

enum bootstrap_error
bootstrap_runtime_validate_vm_prepared(void)
{
    const struct vm_handoff_state *handoff =
        vm_handoff_runtime_state();
    struct kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct endpoint_registry *registry =
        ipc_runtime_authoritative_registry();
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();

    if (
        handoff == NULL
        || handoff->phase != VM_HANDOFF_PHASE_PREPARED
        || objects == NULL
        || registry == NULL
        || vm_handoff_runtime_validate(
            &runtime->bootstrap_state, registry, objects
        ) != VM_HANDOFF_OK
        || vm_snapshot_validate_current(
            &runtime->bootstrap_state.manifest,
            runtime->bootstrap_state.bindings,
            runtime->bootstrap_state.entry_count,
            handoff->boot_info_address,
            &handoff->summary
        ) != BOOTSTRAP_OK
    ) {
        return BOOTSTRAP_ERROR_INVARIANT;
    }
    return BOOTSTRAP_OK;
}

static struct bootstrap_manifest platform_bound_manifest;
static struct bootstrap_expected_service
    platform_bound_expected[BOOTSTRAP_SERVICE_CAPACITY];
static struct privilege_profile
    platform_bound_profiles[PRIVILEGE_PROFILE_CAPACITY];
static struct bootstrap_scheduler_policy
    platform_bound_policies[BOOTSTRAP_SERVICE_CAPACITY];
static struct bootstrap_runtime_config platform_bound_config;

static uint64_t scale_10mhz_ticks(uint64_t ticks_at_10mhz)
{
    uint64_t scaled;

    if (ticks_at_10mhz == 0U) {
        return 0U;
    }
    if (platform_timebase_hz() == (uint64_t)PLATFORM_DEFAULT_TIMEBASE_HZ) {
        return ticks_at_10mhz;
    }
    if (ticks_at_10mhz > UINT64_MAX / UINT64_C(100)) {
        return ticks_at_10mhz;
    }
    scaled = platform_ns_to_ticks_ceil(ticks_at_10mhz * UINT64_C(100));
    return scaled != 0U ? scaled : 1U;
}

static const struct bootstrap_runtime_config *bind_launch_config(
    const struct bootstrap_runtime_config *config
)
{
    uint64_t uart_base;
    uint64_t uart_len;
    uint32_t uart_irq;
    uint64_t virtio_mask;

    if (
        config == NULL
        || config->manifest == NULL
        || config->expected_services == NULL
        || config->profiles == NULL
        || config->policies == NULL
        || !platform_info()->from_fdt
        || config->expected_service_count > BOOTSTRAP_SERVICE_CAPACITY
        || config->profile_count > PRIVILEGE_PROFILE_CAPACITY
        || config->policy_count > BOOTSTRAP_SERVICE_CAPACITY
    ) {
        return config;
    }
    uart_base = platform_uart_physical_base();
    uart_len = platform_uart_mapped_length();
    uart_irq = platform_uart_irq_source();
    virtio_mask = platform_virtio_irq_mask();

    bootstrap_runtime_copy_bytes(
        &platform_bound_manifest,
        config->manifest,
        sizeof(platform_bound_manifest)
    );
    bootstrap_runtime_copy_bytes(
        platform_bound_expected,
        config->expected_services,
        config->expected_service_count * sizeof(platform_bound_expected[0])
    );
    bootstrap_runtime_copy_bytes(
        platform_bound_profiles,
        config->profiles,
        config->profile_count * sizeof(platform_bound_profiles[0])
    );
    bootstrap_runtime_copy_bytes(
        platform_bound_policies,
        config->policies,
        config->policy_count * sizeof(platform_bound_policies[0])
    );

    for (size_t i = 0; i < platform_bound_manifest.header.entry_count && i < BOOTSTRAP_SERVICE_CAPACITY; ++i) {
        struct bootstrap_manifest_entry *e = &platform_bound_manifest.entries[i];

        if (
            (e->role_flags & BOOTSTRAP_ROLE_CONSOLE_OWNER) != 0U
            && e->device_base == BOOTSTRAP_UART_BASE
            && e->device_length == BOOTSTRAP_UART_LENGTH
            && e->irq_source == BOOTSTRAP_UART_IRQ
        ) {
            e->device_base = uart_base;
            e->device_length = uart_len;
            e->irq_source = uart_irq;
        }
        if (e->ready_timeout_counter_ticks != 0U) {
            e->ready_timeout_counter_ticks =
                scale_10mhz_ticks(e->ready_timeout_counter_ticks);
        }
    }
    for (size_t i = 0; i < config->expected_service_count; ++i) {
        if (
            (platform_bound_expected[i].role_flags & BOOTSTRAP_ROLE_CONSOLE_OWNER) != 0U
            && platform_bound_expected[i].device_base == BOOTSTRAP_UART_BASE
            && platform_bound_expected[i].device_length == BOOTSTRAP_UART_LENGTH
            && platform_bound_expected[i].irq_source == BOOTSTRAP_UART_IRQ
        ) {
            platform_bound_expected[i].device_base = uart_base;
            platform_bound_expected[i].device_length = uart_len;
            platform_bound_expected[i].irq_source = uart_irq;
        }
    }
    if (virtio_mask != 0U) {
        for (size_t i = 0; i < config->profile_count; ++i) {
            if (
                (platform_bound_profiles[i].id == PRIVILEGE_PROFILE_BLK
                    || platform_bound_profiles[i].id == PRIVILEGE_PROFILE_NET)
                && platform_bound_profiles[i].irq_mask == IRQ_VIRTIO_MASK
            ) {
                platform_bound_profiles[i].irq_mask = virtio_mask;
            }
        }
    }
    for (size_t i = 0; i < config->policy_count; ++i) {
        platform_bound_policies[i].quantum_counter_ticks =
            scale_10mhz_ticks(platform_bound_policies[i].quantum_counter_ticks);
    }

    bootstrap_runtime_copy_bytes(
        &platform_bound_config,
        config,
        sizeof(platform_bound_config)
    );
    platform_bound_config.manifest = &platform_bound_manifest;
    platform_bound_config.expected_services = platform_bound_expected;
    platform_bound_config.profiles = platform_bound_profiles;
    platform_bound_config.policies = platform_bound_policies;
    platform_bound_config.scheduler_preemption_interval =
        scale_10mhz_ticks(config->scheduler_preemption_interval);
    return &platform_bound_config;
}

enum bootstrap_error bootstrap_runtime_prepare(
    const struct bootstrap_runtime_config *config
)
{
    struct bootstrap_runtime_context *runtime;
    const struct frame_allocator *allocator;
    enum bootstrap_error error;
    uintptr_t saved_status;

    if (
        config == NULL
        || config->manifest == NULL
        || config->expected_services == NULL
        || config->images == NULL
        || config->profiles == NULL
        || config->scheduler_preemption_interval == 0
    ) {
        return BOOTSTRAP_ERROR_ARGUMENT;
    }
    runtime = bootstrap_runtime_context();
    saved_status = riscv_irq_save();
    bootstrap_runtime_clear_bytes(
        &runtime->preparation_diagnostic,
        sizeof(runtime->preparation_diagnostic)
    );
    if (
        runtime->bootstrap_state.phase != BOOTSTRAP_PHASE_UNINITIALIZED
        || config->expected_service_count
            != config->manifest->header.entry_count
        || config->image_count
            != config->manifest->header.entry_count
        || config->profile_count
            < config->manifest->header.entry_count
    ) {
        error = BOOTSTRAP_ERROR_STATE;
        goto done;
    }
    error = bootstrap_preparation_reset(runtime);
    if (error != BOOTSTRAP_OK) {
        goto done;
    }
    allocator = bootstrap_frame_allocator();
    if (allocator == NULL) {
        error = BOOTSTRAP_ERROR_INVARIANT;
        goto done;
    }
    error = bootstrap_preparation_validate_configuration(
        runtime,
        config,
        allocator
    );
    if (error != BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_initialize_mechanisms(
        runtime,
        config,
        allocator
    );
    if (error != BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_prepare_services(runtime, config);
    if (error != BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_prepare_roles(runtime, config);
    if (error != BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_prepare_control_state(runtime, config);

done:
    riscv_irq_restore(saved_status);
    return error;
}

enum bootstrap_error
bootstrap_runtime_publish_controller(void)
{
    struct kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct endpoint_registry *registry =
        ipc_runtime_authoritative_registry();
    struct bootstrap_runtime_context *runtime = bootstrap_runtime_context();
    const struct bootstrap_binding *controller;
    const struct bootstrap_manifest_entry *entry;
    struct user_context context;
    struct bootstrap_runtime transition_preflight;
    enum kernel_object_error scheduler_error;
    uintptr_t saved_status;

    saved_status = riscv_irq_save();
    bootstrap_runtime_clear_bytes(
        &transition_preflight,
        sizeof(transition_preflight)
    );
    if (
        objects == NULL
        || registry == NULL
        || runtime->bootstrap_state.phase
            != BOOTSTRAP_PHASE_PREPARING
    ) {
        riscv_irq_restore(saved_status);
        return BOOTSTRAP_ERROR_STATE;
    }
    controller = bootstrap_control_find_binding(
        &runtime->bootstrap_state,
        runtime->bootstrap_state.plan.controller_service_id
    );
    if (controller == NULL) {
        riscv_irq_restore(saved_status);
        return BOOTSTRAP_ERROR_INVARIANT;
    }
    entry = &runtime->bootstrap_state.manifest.entries[
        controller->manifest_index
    ];
    if (
        bootstrap_control_validate(
            &runtime->bootstrap_state,
            registry,
            objects
        ) != BOOTSTRAP_OK
        || endpoint_preflight_publish(
            registry,
            objects,
            controller->endpoint,
            entry->profile_id
        ) != ENDPOINT_OK
        || thread_scheduler_admit_preflight(
            objects,
            kernel_object_runtime_boot_hart_handle(),
            controller->thread,
            controller->scheduler_priority,
            controller->scheduler_quantum_counter_ticks
        ) != KERNEL_OBJECT_OK
        || user_execution_inspect(
            controller->thread,
            &context
        ) != USER_EXECUTION_OK
        || user_execution_validate_context(
            controller->thread,
            &context
        ) != USER_EXECUTION_OK
        || bootstrap_runtime_initialize(
            &runtime->bootstrap_state.manifest,
            &runtime->bootstrap_state.plan,
            &transition_preflight
        ) != BOOTSTRAP_OK
        || scheduler_prepare_start_timer()
            != SCHEDULER_OK
    ) {
        bootstrap_preparation_rollback_preparation(
            runtime,
            runtime->bootstrap_state.entry_count
        );
        bootstrap_runtime_clear_bytes(
            &runtime->bootstrap_state,
            sizeof(runtime->bootstrap_state)
        );
        riscv_irq_restore(saved_status);
        return BOOTSTRAP_ERROR_STATE;
    }

    endpoint_commit_publish_prevalidated(
        registry,
        objects,
        controller->endpoint,
        entry->profile_id
    );
    scheduler_error = thread_scheduler_admit(
        objects,
        kernel_object_runtime_boot_hart_handle(),
        controller->thread,
        controller->scheduler_priority,
        controller->scheduler_quantum_counter_ticks,
        controller->scheduler_preemptible
    );
    if (
        scheduler_error != KERNEL_OBJECT_OK
        || bootstrap_control_publish_controller(
            &runtime->bootstrap_state,
            registry,
            objects
        ) != BOOTSTRAP_OK
    ) {
        bootstrap_runtime_panic_runtime("bootstrap-controller-publication");
    }
    riscv_irq_restore(saved_status);
    return BOOTSTRAP_OK;
}

_Noreturn void bootstrap_runtime_launch(
    const struct bootstrap_runtime_config *config
)
{
    uintptr_t saved_status = riscv_irq_save();
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();
    const struct bootstrap_binding *controller;
    uint32_t controller_service_id = 0;
    endpoint_t controller_endpoint = ENDPOINT_NONE;
    enum bootstrap_error error =
        bootstrap_runtime_prepare(bind_launch_config(config));

    if (error != BOOTSTRAP_OK) {
        bootstrap_runtime_fail(
            runtime->preparation_diagnostic.reason == 0
                ? BOOTSTRAP_DIAGNOSTIC_PREPARE
                : runtime->preparation_diagnostic.reason,
            runtime->preparation_diagnostic.service_id,
            runtime->preparation_diagnostic.endpoint == 0
                ? ENDPOINT_NONE
                : runtime->preparation_diagnostic.endpoint,
            runtime->preparation_diagnostic.detail
        );
    }
    controller_service_id =
        runtime->bootstrap_state.plan.controller_service_id;
    controller = bootstrap_control_find_binding(
        &runtime->bootstrap_state,
        controller_service_id
    );
    if (controller == NULL) {
        bootstrap_runtime_fail(
            BOOTSTRAP_DIAGNOSTIC_PREPARE,
            controller_service_id,
            ENDPOINT_NONE,
            0
        );
    }
    controller_endpoint = controller->endpoint;
    if (
        bootstrap_runtime_publish_controller()
            != BOOTSTRAP_OK
    ) {
        bootstrap_runtime_fail(
            BOOTSTRAP_DIAGNOSTIC_PREPARE,
            controller_service_id,
            controller_endpoint,
            0
        );
    }
    if (scheduler_start() != SCHEDULER_OK) {
        bootstrap_runtime_fail(
            BOOTSTRAP_DIAGNOSTIC_PREPARE,
            controller_service_id,
            controller_endpoint,
            0
        );
    }
    (void)saved_status;
    bootstrap_runtime_panic_runtime("bootstrap-scheduler-returned");
}
