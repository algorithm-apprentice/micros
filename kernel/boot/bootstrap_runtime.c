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

static struct bootstrap_runtime_context runtime_context;

struct bootstrap_runtime_context *bootstrap_runtime_context(void)
{
    return &runtime_context;
}

void bootstrap_runtime_set_preparation_diagnostic(
    struct bootstrap_runtime_context *runtime,
    enum micros_bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    micros_endpoint_t endpoint,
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
    struct micros_hart *hart = micros_kernel_object_runtime_boot_hart();

    MICROS_PANIC(hart == NULL ? 0U : hart->hardware_id, reason);
}

const struct micros_bootstrap_control_state *
micros_bootstrap_runtime_state(void)
{
    return runtime_context.bootstrap_state.phase == MICROS_BOOTSTRAP_PHASE_UNINITIALIZED
        ? NULL
        : &runtime_context.bootstrap_state;
}

struct micros_bootstrap_control_state *
micros_bootstrap_runtime_authoritative_state(void)
{
    return runtime_context.bootstrap_state.phase == MICROS_BOOTSTRAP_PHASE_UNINITIALIZED
        ? NULL
        : &runtime_context.bootstrap_state;
}

bool micros_bootstrap_runtime_is_active_controller(
    struct micros_process_handle process
)
{
    return (
        runtime_context.bootstrap_state.phase == MICROS_BOOTSTRAP_PHASE_RUNNING
        && runtime_context.bootstrap_state.controller_process.slot == process.slot
        && runtime_context.bootstrap_state.controller_process.generation == process.generation
    );
}

enum micros_bootstrap_error micros_bootstrap_runtime_validate(void)
{
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    MICROS_TEST_WORK_HIT("boot02-runtime", MICROS_WORK_OWNER_KERNEL_BOOT,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    MICROS_VM01_WORK_HIT("vm01-bootstrap-runtime", MICROS_WORK_OWNER_KERNEL_BOOT,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry =
        micros_ipc_runtime_authoritative_registry();
    const struct micros_tty_handoff_runtime_state *tty =
        micros_tty_handoff_runtime_state();
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();

    if (
        objects == NULL
        || registry == NULL
        || runtime->bootstrap_state.phase == MICROS_BOOTSTRAP_PHASE_UNINITIALIZED
        || micros_bootstrap_control_validate(
            &runtime->bootstrap_state, registry, objects
        ) != MICROS_BOOTSTRAP_OK
        || micros_frame_ownership_runtime_validate_metadata(objects)
            != MICROS_FRAME_OWNERSHIP_OK
        || micros_grant_runtime_validate() != MICROS_GRANT_OK
        || (
            runtime->bootstrap_state.plan.console_service_id == 0U
                ? micros_tty_handoff_runtime_state() != NULL
                : micros_tty_handoff_runtime_validate(
                    &runtime->bootstrap_state, registry, objects
                ) != MICROS_TTY_HANDOFF_OK
        )
    ) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    if (
        runtime->bootstrap_state.plan.console_service_id != 0U
        && (
            tty == NULL
            || (
                tty->handoff.console_phase == MICROS_TTY_CONSOLE_EARLY
                    ? !uart_console_begin_preflight()
                    : !uart_console_handoff_is_active()
            )
        )
    ) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    for (size_t index = 0U; index < runtime->bootstrap_state.entry_count; ++index) {
        struct micros_user_context context;

        if (
            micros_user_address_space_validate(
                runtime->bootstrap_state.bindings[index].process
            ) != MICROS_USER_ADDRESS_SPACE_OK
            || micros_user_execution_inspect(
                runtime->bootstrap_state.bindings[index].thread, &context
            ) != MICROS_USER_EXECUTION_OK
            || micros_user_execution_validate_context(
                runtime->bootstrap_state.bindings[index].thread, &context
            ) != MICROS_USER_EXECUTION_OK
        ) {
            return MICROS_BOOTSTRAP_ERROR_INVARIANT;
        }
    }
    return MICROS_BOOTSTRAP_OK;
}

enum micros_bootstrap_error
micros_bootstrap_runtime_validate_vm_prepared(void)
{
    const struct micros_vm_handoff_state *handoff =
        micros_vm_handoff_runtime_state();
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry =
        micros_ipc_runtime_authoritative_registry();
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();

    if (
        handoff == NULL
        || handoff->phase != MICROS_VM_HANDOFF_PHASE_PREPARED
        || objects == NULL
        || registry == NULL
        || micros_vm_handoff_runtime_validate(
            &runtime->bootstrap_state, registry, objects
        ) != MICROS_VM_HANDOFF_OK
        || micros_vm_snapshot_validate_current(
            &runtime->bootstrap_state.manifest,
            runtime->bootstrap_state.bindings,
            runtime->bootstrap_state.entry_count,
            handoff->boot_info_address,
            &handoff->summary
        ) != MICROS_BOOTSTRAP_OK
    ) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    return MICROS_BOOTSTRAP_OK;
}

static struct micros_bootstrap_manifest platform_bound_manifest;
static struct micros_bootstrap_expected_service
    platform_bound_expected[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
static struct micros_privilege_profile
    platform_bound_profiles[MICROS_PRIVILEGE_PROFILE_CAPACITY];
static struct micros_bootstrap_scheduler_policy
    platform_bound_policies[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
static struct micros_bootstrap_runtime_config platform_bound_config;

static uint64_t scale_10mhz_ticks(uint64_t ticks_at_10mhz)
{
    uint64_t scaled;

    if (ticks_at_10mhz == 0U) {
        return 0U;
    }
    if (micros_platform_timebase_hz() == (uint64_t)MICROS_PLATFORM_DEFAULT_TIMEBASE_HZ) {
        return ticks_at_10mhz;
    }
    if (ticks_at_10mhz > UINT64_MAX / UINT64_C(100)) {
        return ticks_at_10mhz;
    }
    scaled = micros_platform_ns_to_ticks_ceil(ticks_at_10mhz * UINT64_C(100));
    return scaled != 0U ? scaled : 1U;
}

static const struct micros_bootstrap_runtime_config *bind_launch_config(
    const struct micros_bootstrap_runtime_config *config
)
{
    uint64_t uart_base;
    uint64_t uart_len;
    uint32_t uart_irq;
    uint32_t virtio_mask;

    if (
        config == NULL
        || config->manifest == NULL
        || config->expected_services == NULL
        || config->profiles == NULL
        || config->policies == NULL
        || !micros_platform_info()->from_fdt
        || config->expected_service_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || config->profile_count > MICROS_PRIVILEGE_PROFILE_CAPACITY
        || config->policy_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
    ) {
        return config;
    }
    uart_base = micros_platform_uart_physical_base();
    uart_len = micros_platform_uart_mapped_length();
    uart_irq = micros_platform_uart_irq_source();
    virtio_mask = micros_platform_virtio_irq_mask();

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

    for (size_t i = 0; i < platform_bound_manifest.header.entry_count && i < MICROS_BOOTSTRAP_SERVICE_CAPACITY; ++i) {
        struct micros_bootstrap_manifest_entry *e = &platform_bound_manifest.entries[i];

        if (
            (e->role_flags & MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER) != 0U
            && e->device_base == MICROS_BOOTSTRAP_UART_BASE
            && e->device_length == MICROS_BOOTSTRAP_UART_LENGTH
            && e->irq_source == MICROS_BOOTSTRAP_UART_IRQ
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
            (platform_bound_expected[i].role_flags & MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER) != 0U
            && platform_bound_expected[i].device_base == MICROS_BOOTSTRAP_UART_BASE
            && platform_bound_expected[i].device_length == MICROS_BOOTSTRAP_UART_LENGTH
            && platform_bound_expected[i].irq_source == MICROS_BOOTSTRAP_UART_IRQ
        ) {
            platform_bound_expected[i].device_base = uart_base;
            platform_bound_expected[i].device_length = uart_len;
            platform_bound_expected[i].irq_source = uart_irq;
        }
    }
    if (virtio_mask != 0U) {
        for (size_t i = 0; i < config->profile_count; ++i) {
            if (
                (platform_bound_profiles[i].id == MICROS_PRIVILEGE_PROFILE_BLK
                    || platform_bound_profiles[i].id == MICROS_PRIVILEGE_PROFILE_NET)
                && platform_bound_profiles[i].irq_mask == MICROS_IRQ_VIRTIO_MASK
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

enum micros_bootstrap_error micros_bootstrap_runtime_prepare(
    const struct micros_bootstrap_runtime_config *config
)
{
    struct bootstrap_runtime_context *runtime;
    const struct micros_frame_allocator *allocator;
    enum micros_bootstrap_error error;
    uintptr_t saved_status;

    if (
        config == NULL
        || config->manifest == NULL
        || config->expected_services == NULL
        || config->images == NULL
        || config->profiles == NULL
        || config->scheduler_preemption_interval == 0
    ) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    runtime = bootstrap_runtime_context();
    saved_status = riscv_irq_save();
    bootstrap_runtime_clear_bytes(
        &runtime->preparation_diagnostic,
        sizeof(runtime->preparation_diagnostic)
    );
    if (
        runtime->bootstrap_state.phase != MICROS_BOOTSTRAP_PHASE_UNINITIALIZED
        || config->expected_service_count
            != config->manifest->header.entry_count
        || config->image_count
            != config->manifest->header.entry_count
        || config->profile_count
            < config->manifest->header.entry_count
    ) {
        error = MICROS_BOOTSTRAP_ERROR_STATE;
        goto done;
    }
    error = bootstrap_preparation_reset(runtime);
    if (error != MICROS_BOOTSTRAP_OK) {
        goto done;
    }
    allocator = micros_bootstrap_frame_allocator();
    if (allocator == NULL) {
        error = MICROS_BOOTSTRAP_ERROR_INVARIANT;
        goto done;
    }
    error = bootstrap_preparation_validate_configuration(
        runtime,
        config,
        allocator
    );
    if (error != MICROS_BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_initialize_mechanisms(
        runtime,
        config,
        allocator
    );
    if (error != MICROS_BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_prepare_services(runtime, config);
    if (error != MICROS_BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_prepare_roles(runtime, config);
    if (error != MICROS_BOOTSTRAP_OK) {
        goto done;
    }
    error = bootstrap_preparation_prepare_control_state(runtime, config);

done:
    riscv_irq_restore(saved_status);
    return error;
}

enum micros_bootstrap_error
micros_bootstrap_runtime_publish_controller(void)
{
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry =
        micros_ipc_runtime_authoritative_registry();
    struct bootstrap_runtime_context *runtime = bootstrap_runtime_context();
    const struct micros_bootstrap_binding *controller;
    const struct micros_bootstrap_manifest_entry *entry;
    struct micros_user_context context;
    struct micros_bootstrap_runtime transition_preflight;
    enum micros_kernel_object_error scheduler_error;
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
            != MICROS_BOOTSTRAP_PHASE_PREPARING
    ) {
        riscv_irq_restore(saved_status);
        return MICROS_BOOTSTRAP_ERROR_STATE;
    }
    controller = micros_bootstrap_control_find_binding(
        &runtime->bootstrap_state,
        runtime->bootstrap_state.plan.controller_service_id
    );
    if (controller == NULL) {
        riscv_irq_restore(saved_status);
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    entry = &runtime->bootstrap_state.manifest.entries[
        controller->manifest_index
    ];
    if (
        micros_bootstrap_control_validate(
            &runtime->bootstrap_state,
            registry,
            objects
        ) != MICROS_BOOTSTRAP_OK
        || micros_endpoint_preflight_publish(
            registry,
            objects,
            controller->endpoint,
            entry->profile_id
        ) != MICROS_ENDPOINT_OK
        || micros_thread_scheduler_admit_preflight(
            objects,
            micros_kernel_object_runtime_boot_hart_handle(),
            controller->thread,
            controller->scheduler_priority,
            controller->scheduler_quantum_counter_ticks
        ) != MICROS_KERNEL_OBJECT_OK
        || micros_user_execution_inspect(
            controller->thread,
            &context
        ) != MICROS_USER_EXECUTION_OK
        || micros_user_execution_validate_context(
            controller->thread,
            &context
        ) != MICROS_USER_EXECUTION_OK
        || micros_bootstrap_runtime_initialize(
            &runtime->bootstrap_state.manifest,
            &runtime->bootstrap_state.plan,
            &transition_preflight
        ) != MICROS_BOOTSTRAP_OK
        || micros_scheduler_prepare_start_timer()
            != MICROS_SCHEDULER_OK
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
        return MICROS_BOOTSTRAP_ERROR_STATE;
    }

    micros_endpoint_commit_publish_prevalidated(
        registry,
        objects,
        controller->endpoint,
        entry->profile_id
    );
    scheduler_error = micros_thread_scheduler_admit(
        objects,
        micros_kernel_object_runtime_boot_hart_handle(),
        controller->thread,
        controller->scheduler_priority,
        controller->scheduler_quantum_counter_ticks,
        controller->scheduler_preemptible
    );
    if (
        scheduler_error != MICROS_KERNEL_OBJECT_OK
        || micros_bootstrap_control_publish_controller(
            &runtime->bootstrap_state,
            registry,
            objects
        ) != MICROS_BOOTSTRAP_OK
    ) {
        bootstrap_runtime_panic_runtime("bootstrap-controller-publication");
    }
    riscv_irq_restore(saved_status);
    return MICROS_BOOTSTRAP_OK;
}

_Noreturn void micros_bootstrap_runtime_launch(
    const struct micros_bootstrap_runtime_config *config
)
{
    uintptr_t saved_status = riscv_irq_save();
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();
    const struct micros_bootstrap_binding *controller;
    uint32_t controller_service_id = 0;
    micros_endpoint_t controller_endpoint = MICROS_ENDPOINT_NONE;
    enum micros_bootstrap_error error =
        micros_bootstrap_runtime_prepare(bind_launch_config(config));

    if (error != MICROS_BOOTSTRAP_OK) {
        micros_bootstrap_runtime_fail(
            runtime->preparation_diagnostic.reason == 0
                ? MICROS_BOOTSTRAP_DIAGNOSTIC_PREPARE
                : runtime->preparation_diagnostic.reason,
            runtime->preparation_diagnostic.service_id,
            runtime->preparation_diagnostic.endpoint == 0
                ? MICROS_ENDPOINT_NONE
                : runtime->preparation_diagnostic.endpoint,
            runtime->preparation_diagnostic.detail
        );
    }
    controller_service_id =
        runtime->bootstrap_state.plan.controller_service_id;
    controller = micros_bootstrap_control_find_binding(
        &runtime->bootstrap_state,
        controller_service_id
    );
    if (controller == NULL) {
        micros_bootstrap_runtime_fail(
            MICROS_BOOTSTRAP_DIAGNOSTIC_PREPARE,
            controller_service_id,
            MICROS_ENDPOINT_NONE,
            0
        );
    }
    controller_endpoint = controller->endpoint;
    if (
        micros_bootstrap_runtime_publish_controller()
            != MICROS_BOOTSTRAP_OK
    ) {
        micros_bootstrap_runtime_fail(
            MICROS_BOOTSTRAP_DIAGNOSTIC_PREPARE,
            controller_service_id,
            controller_endpoint,
            0
        );
    }
    if (micros_scheduler_start() != MICROS_SCHEDULER_OK) {
        micros_bootstrap_runtime_fail(
            MICROS_BOOTSTRAP_DIAGNOSTIC_PREPARE,
            controller_service_id,
            controller_endpoint,
            0
        );
    }
    (void)saved_status;
    bootstrap_runtime_panic_runtime("bootstrap-scheduler-returned");
}
