#include "kernel/pm/pm_control_syscall_internal.h"

enum micros_syscall_return
micros_pm_control_syscall_handle_activation(
    const struct micros_pm_control_syscall_runtime *runtime,
    const struct micros_pm_control_request *request
)
{
    struct micros_pm_control_activate_plan activate;
    enum micros_pm_control_error control_error;

    uint64_t rq_mask = micros_smp_online_slot_mask();

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_rq_lock_mask(rq_mask);
    control_error = micros_pm_control_activate_preflight(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        request->transaction,
        request->load_token,
        request->mapping_generation,
        request->prepared_token,
        &activate
    );
    if (control_error == MICROS_PM_CONTROL_ERROR_STATE) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        return micros_pm_control_syscall_return_result(
            runtime,
            MICROS_SYSCALL_ABI_STATE
        );
    }
    if (control_error != MICROS_PM_CONTROL_OK) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        micros_pm_control_syscall_fail(runtime);
    }
    micros_pm_control_activate_commit_prevalidated(
        runtime->state,
        runtime->objects,
        runtime->registry,
        runtime->handoff,
        &activate
    );
    micros_smp_rq_unlock_mask(rq_mask);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    return micros_pm_control_syscall_return_result(
        runtime,
        MICROS_SYSCALL_ABI_OK
    );
}
