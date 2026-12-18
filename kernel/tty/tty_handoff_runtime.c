#include "kernel/tty/tty_handoff_runtime_internal.h"

#include <stddef.h>
#include <stdint.h>

#if defined(__riscv)
#include "arch/riscv64/interrupt.h"
#include "kernel/platform/plic.h"
#endif
#include "lib/runtime/memory.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"

static struct tty_handoff_context context_state;

struct tty_handoff_context *tty_handoff_context(void)
{
    return &context_state;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare(
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_manifest_entry *entry
)
{
    struct micros_tty_handoff_runtime_state candidate;

    if (binding == NULL || entry == NULL) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    if (context_state.tty_handoff_state.service_id != 0U) {
        return MICROS_TTY_HANDOFF_ERROR_STATE;
    }
    if (
        binding->service_id != MICROS_TTY_SERVICE_ID
        || entry->service_id != MICROS_TTY_SERVICE_ID
        || binding->process.slot != MICROS_TTY_PROCESS_SLOT
        || entry->process_slot != MICROS_TTY_PROCESS_SLOT
        || !tty_handoff_endpoint_matches_process(binding->endpoint, binding->process)
        || binding->root == 0U
        || (binding->root % MICROS_SV39_PAGE_SIZE) != 0U
        || binding->thread.slot >= MICROS_THREAD_CAPACITY
        || binding->thread.generation == 0U
        || entry->image_id == 0U
        || entry->profile_id != MICROS_PRIVILEGE_PROFILE_TTY
        || entry->role_flags != MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER
        || entry->irq_source != micros_platform_uart_irq_source()
        || entry->device_base != micros_platform_uart_physical_base()
        || entry->device_length != micros_platform_uart_mapped_length()
    ) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }

    (void)micros_runtime_memset(&candidate, 0, sizeof(candidate));
    candidate.service_id = binding->service_id;
    candidate.endpoint = binding->endpoint;
    candidate.image_id = entry->image_id;
    candidate.profile_id = entry->profile_id;
    candidate.process = binding->process;
    candidate.thread = binding->thread;
    candidate.root_physical_address = binding->root;
    if (micros_tty_handoff_initialize(&candidate.handoff) != MICROS_TTY_HANDOFF_OK) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    (void)micros_runtime_memcpy(&context_state.tty_handoff_state, &candidate, sizeof(candidate));
    return MICROS_TTY_HANDOFF_OK;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_bind_bootstrap(
    const struct micros_bootstrap_control_state *bootstrap
)
{
    if (bootstrap == NULL) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    if (
        context_state.tty_handoff_state.service_id == 0U
        || context_state.tty_bootstrap_state != NULL
    ) {
        return MICROS_TTY_HANDOFF_ERROR_STATE;
    }
    if (tty_handoff_matching_binding(&context_state, bootstrap) == NULL) {
        return MICROS_TTY_HANDOFF_ERROR_INVARIANT;
    }
    context_state.tty_bootstrap_state = bootstrap;
    return MICROS_TTY_HANDOFF_OK;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_reset(void)
{
    if (
        context_state.tty_handoff_state.service_id != 0U
        && context_state.tty_handoff_state.handoff.console_phase != MICROS_TTY_CONSOLE_EARLY
    ) {
        return MICROS_TTY_HANDOFF_ERROR_STATE;
    }
    (void)micros_runtime_memset(&context_state, 0, sizeof(context_state));
    return MICROS_TTY_HANDOFF_OK;
}

const struct micros_tty_handoff_runtime_state *micros_tty_handoff_runtime_state(void)
{
    return context_state.tty_handoff_state.service_id == 0U
        ? NULL
        : &context_state.tty_handoff_state;
}

struct micros_tty_handoff_runtime_state *micros_tty_handoff_runtime_authoritative_state(void)
{
    return context_state.tty_handoff_state.service_id == 0U
        ? NULL
        : &context_state.tty_handoff_state;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_begin(uint64_t now, uint64_t interval)
{
    struct micros_tty_handoff candidate;
    enum micros_tty_handoff_error error =
        micros_tty_handoff_runtime_prepare_begin(now, interval, &candidate);

    if (error != MICROS_TTY_HANDOFF_OK) {
        return error;
    }
    (void)micros_runtime_memcpy(
        &context_state.tty_handoff_state.handoff, &candidate, sizeof(candidate)
    );
    return MICROS_TTY_HANDOFF_OK;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare_begin(
    uint64_t now,
    uint64_t interval,
    struct micros_tty_handoff *candidate
)
{
    struct micros_tty_handoff local;
    enum micros_tty_handoff_error error;

    if (candidate == NULL || context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&local, &context_state.tty_handoff_state.handoff, sizeof(local));
    error = micros_tty_handoff_begin(&local, now, interval);
    if (error == MICROS_TTY_HANDOFF_OK) {
        (void)micros_runtime_memcpy(candidate, &local, sizeof(local));
    }
    return error;
}

void micros_tty_handoff_runtime_commit_begin_deadline_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    context_state.tty_handoff_state.handoff.deadline = candidate->deadline;
    context_state.tty_handoff_state.handoff.deadline_armed = candidate->deadline_armed;
}

void micros_tty_handoff_runtime_commit_begin_phase_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    context_state.tty_handoff_state.handoff.console_phase = candidate->console_phase;
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare_mapped(
    struct micros_tty_handoff *candidate
)
{
    struct micros_tty_handoff local;
    enum micros_tty_handoff_error error;

    if (candidate == NULL || context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&local, &context_state.tty_handoff_state.handoff, sizeof(local));
    error = micros_tty_handoff_mark_mapped(&local);
    if (error == MICROS_TTY_HANDOFF_OK) {
        (void)micros_runtime_memcpy(candidate, &local, sizeof(local));
    }
    return error;
}

void micros_tty_handoff_runtime_commit_mapped_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    (void)micros_runtime_memcpy(
        &context_state.tty_handoff_state.handoff, candidate, sizeof(*candidate)
    );
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare_release(
    struct micros_tty_handoff *candidate
)
{
    struct micros_tty_handoff local;
    enum micros_tty_handoff_error error;

    if (candidate == NULL || context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&local, &context_state.tty_handoff_state.handoff, sizeof(local));
    error = micros_tty_handoff_release(&local);
    if (error == MICROS_TTY_HANDOFF_OK) {
        (void)micros_runtime_memcpy(candidate, &local, sizeof(local));
    }
    return error;
}

void micros_tty_handoff_runtime_commit_release_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    (void)micros_runtime_memcpy(
        &context_state.tty_handoff_state.handoff, candidate, sizeof(*candidate)
    );
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare_commit(
    struct micros_tty_handoff *candidate
)
{
    struct micros_tty_handoff local;
    enum micros_tty_handoff_error error;

    if (candidate == NULL || context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&local, &context_state.tty_handoff_state.handoff, sizeof(local));
    error = micros_tty_handoff_commit(&local);
    if (error == MICROS_TTY_HANDOFF_OK) {
        (void)micros_runtime_memcpy(candidate, &local, sizeof(local));
    }
    return error;
}

void micros_tty_handoff_runtime_commit_console_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    (void)micros_runtime_memcpy(
        &context_state.tty_handoff_state.handoff, candidate, sizeof(*candidate)
    );
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare_claim(
    uint32_t source,
    struct micros_tty_handoff *candidate
)
{
    struct micros_tty_handoff local;
    enum micros_tty_handoff_error error;

    if (candidate == NULL || context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&local, &context_state.tty_handoff_state.handoff, sizeof(local));
    error = micros_tty_handoff_claim(&local, source);
    if (error == MICROS_TTY_HANDOFF_OK) {
        (void)micros_runtime_memcpy(candidate, &local, sizeof(local));
    }
    return error;
}

void micros_tty_handoff_runtime_commit_claim_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    (void)micros_runtime_memcpy(
        &context_state.tty_handoff_state.handoff, candidate, sizeof(*candidate)
    );
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare_complete(
    uint32_t source,
    struct micros_tty_handoff *candidate
)
{
    struct micros_tty_handoff local;
    enum micros_tty_handoff_error error;

    if (candidate == NULL || context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&local, &context_state.tty_handoff_state.handoff, sizeof(local));
    error = micros_tty_handoff_complete(&local, source);
    if (error == MICROS_TTY_HANDOFF_OK) {
        (void)micros_runtime_memcpy(candidate, &local, sizeof(local));
    }
    return error;
}

void micros_tty_handoff_runtime_commit_complete_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    (void)micros_runtime_memcpy(
        &context_state.tty_handoff_state.handoff, candidate, sizeof(*candidate)
    );
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_prepare_ready(
    uint64_t now,
    struct micros_tty_handoff *candidate
)
{
    struct micros_tty_handoff local;
    enum micros_tty_handoff_error error;

    if (candidate == NULL || context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memcpy(&local, &context_state.tty_handoff_state.handoff, sizeof(local));
    error = micros_tty_handoff_accept_ready(&local, now);
    if (error == MICROS_TTY_HANDOFF_OK) {
        (void)micros_runtime_memcpy(candidate, &local, sizeof(local));
    }
    return error;
}

void micros_tty_handoff_runtime_commit_ready_prevalidated(
    const struct micros_tty_handoff *candidate
)
{
    (void)micros_runtime_memcpy(
        &context_state.tty_handoff_state.handoff, candidate, sizeof(*candidate)
    );
}

bool micros_tty_handoff_runtime_deadline_expired(uint64_t now)
{
    return (
        context_state.tty_handoff_state.service_id != 0U
        && micros_tty_handoff_deadline_expired(&context_state.tty_handoff_state.handoff, now)
    );
}

enum micros_tty_handoff_error micros_tty_handoff_runtime_panic(void)
{
    if (context_state.tty_handoff_state.service_id == 0U) {
        return MICROS_TTY_HANDOFF_OK;
    }
    return micros_tty_handoff_panic(&context_state.tty_handoff_state.handoff);
}

enum micros_tty_device_authority_status
micros_tty_handoff_runtime_inspect_device_binding(
    const struct micros_kernel_objects *objects,
    struct micros_tty_device_authority *binding
)
{
    const struct micros_tty_handoff_runtime_state *state = &context_state.tty_handoff_state;
    bool active;

    (void)objects;
    if (binding == NULL) {
        return MICROS_TTY_DEVICE_AUTHORITY_INVARIANT;
    }
    if (state->service_id == 0U) {
        (void)micros_runtime_memset(binding, 0, sizeof(*binding));
        return MICROS_TTY_DEVICE_AUTHORITY_NONE;
    }
    active = (
        state->handoff.console_phase == MICROS_TTY_CONSOLE_MAPPED
        || state->handoff.console_phase == MICROS_TTY_CONSOLE_STARTING
        || state->handoff.console_phase == MICROS_TTY_CONSOLE_OWNED
    );
    binding->process = state->process;
    binding->root_physical_address = state->root_physical_address;
    binding->console_phase = state->handoff.console_phase;
    return active ? MICROS_TTY_DEVICE_AUTHORITY_ACTIVE : MICROS_TTY_DEVICE_AUTHORITY_NONE;
}

void micros_tty_handoff_runtime_prepare_reincarnate(void)
{
    struct micros_tty_handoff_runtime_state *state = &context_state.tty_handoff_state;

    if (state->service_id == 0U) {
        return;
    }
#if defined(__riscv)
    if (
        state->handoff.route_phase == MICROS_TTY_ROUTE_IN_SERVICE
        && state->handoff.claimed_source != 0U
    ) {
        (void)micros_plic_complete(state->handoff.claimed_source);
    }
    if (
        state->handoff.route_phase == MICROS_TTY_ROUTE_IDLE
        || state->handoff.route_phase == MICROS_TTY_ROUTE_IN_SERVICE
    ) {
        (void)micros_plic_disable_tty();
    }
    if (!micros_plic_has_enabled_sources()) {
        riscv_external_interrupt_disable();
    }
#endif
    state->handoff.console_phase = MICROS_TTY_CONSOLE_STARTING;
    state->handoff.route_phase = MICROS_TTY_ROUTE_DISABLED;
    state->handoff.claimed_source = 0U;
    state->handoff.deadline_armed = true;
    state->handoff.deadline = UINT64_MAX;
}

void micros_tty_handoff_runtime_rotate_identity(
    struct micros_process_handle process,
    struct micros_thread_handle thread,
    micros_endpoint_t endpoint
)
{
    struct micros_tty_handoff_runtime_state *state = &context_state.tty_handoff_state;

    if (state->service_id == 0U) {
        return;
    }
    state->process = process;
    state->thread = thread;
    state->endpoint = endpoint;
}
