#ifndef MICROS_KERNEL_TTY_HANDOFF_RUNTIME_H
#define MICROS_KERNEL_TTY_HANDOFF_RUNTIME_H

#include "kernel/boot/bootstrap_control_internal.h"
#include "kernel/tty/tty_handoff_core.h"

struct micros_tty_handoff_runtime_state {
    uint32_t service_id;
    micros_endpoint_t endpoint;
    uint32_t image_id;
    uint32_t profile_id;
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    uint64_t root_physical_address;
    struct tty_handoff handoff;
};

enum tty_device_authority_status {
    TTY_DEVICE_AUTHORITY_NONE = 0,
    TTY_DEVICE_AUTHORITY_ACTIVE,
    TTY_DEVICE_AUTHORITY_INVARIANT,
};

enum tty_handoff_error tty_handoff_runtime_prepare(
    const struct micros_bootstrap_binding *binding,
    const struct micros_bootstrap_manifest_entry *entry
);

enum tty_handoff_error tty_handoff_runtime_bind_bootstrap(
    const struct micros_bootstrap_control_state *bootstrap
);

enum tty_handoff_error tty_handoff_runtime_reset(void);

void tty_handoff_runtime_prepare_reincarnate(void);

void tty_handoff_runtime_rotate_identity(
    struct micros_process_handle process,
    struct micros_thread_handle thread,
    micros_endpoint_t endpoint
);

const struct micros_tty_handoff_runtime_state *
micros_tty_handoff_runtime_state(void);

struct micros_tty_handoff_runtime_state *
tty_handoff_runtime_authoritative_state(void);

enum tty_handoff_error tty_handoff_runtime_begin(
    uint64_t now,
    uint64_t interval
);

enum tty_handoff_error
tty_handoff_runtime_prepare_begin(
    uint64_t now,
    uint64_t interval,
    struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_begin_deadline_prevalidated(
    const struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_begin_phase_prevalidated(
    const struct tty_handoff *candidate
);

enum tty_handoff_error
tty_handoff_runtime_prepare_mapped(
    struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_mapped_prevalidated(
    const struct tty_handoff *candidate
);

enum tty_handoff_error
tty_handoff_runtime_prepare_release(
    struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_release_prevalidated(
    const struct tty_handoff *candidate
);

enum tty_handoff_error
tty_handoff_runtime_prepare_commit(
    struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_console_prevalidated(
    const struct tty_handoff *candidate
);

enum tty_handoff_error
tty_handoff_runtime_prepare_claim(
    uint32_t source,
    struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_claim_prevalidated(
    const struct tty_handoff *candidate
);

enum tty_handoff_error
tty_handoff_runtime_prepare_complete(
    uint32_t source,
    struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_complete_prevalidated(
    const struct tty_handoff *candidate
);

enum tty_handoff_error
tty_handoff_runtime_prepare_ready(
    uint64_t now,
    struct tty_handoff *candidate
);

void tty_handoff_runtime_commit_ready_prevalidated(
    const struct tty_handoff *candidate
);

bool tty_handoff_runtime_role_ready(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

bool tty_handoff_runtime_deadline_expired(uint64_t now);

enum tty_handoff_error tty_handoff_runtime_panic(void);

enum tty_device_authority_status
tty_handoff_runtime_device_authority(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct tty_device_authority *authority
);

enum tty_handoff_error micros_tty_handoff_runtime_validate(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

enum tty_handoff_error
tty_handoff_runtime_validate_bootstrap_binding(
    const struct micros_bootstrap_control_state *bootstrap,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

enum tty_device_authority_status
tty_handoff_runtime_inspect_device_binding(
    const struct micros_kernel_objects *objects,
    struct tty_device_authority *binding);

#endif
