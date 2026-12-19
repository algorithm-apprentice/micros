#ifndef KERNEL_ENDPOINT_TEST_INTERNAL_H
#define KERNEL_ENDPOINT_TEST_INTERNAL_H

#include "micros/endpoint.h"
#include "micros/grant.h"

struct endpoint_qemu_work {
    struct kernel_objects *objects;
    struct endpoint_registry *registry;
    struct grant_registry *grant_registry;
    struct grant_cancel_plan cancel_plan;
    struct grant_record grant_record;
    struct process_handle processes[2];
    struct process_handle replacement_process;
    struct thread_handle threads[2];
    struct thread_handle replacement_thread;
    endpoint_t endpoints[2];
    endpoint_t replacement_endpoint;
    grant_t read_grant;
    grant_t write_grant;
    grant_t revoked_grant;
    const struct endpoint_record *record;
    size_t baseline_processes;
    size_t baseline_threads;
    size_t baseline_harts;
};

bool endpoint_qemu_capture_baseline(struct endpoint_qemu_work *work);

bool endpoint_qemu_initialize_runtimes(struct endpoint_qemu_work *work);

bool endpoint_qemu_reserve_clients(struct endpoint_qemu_work *work);

bool endpoint_qemu_require_held_owners(struct endpoint_qemu_work *work);

bool endpoint_qemu_publish_and_check_authority(struct endpoint_qemu_work *work);

bool endpoint_qemu_prepare_grant_cancellation(struct endpoint_qemu_work *work);

bool endpoint_qemu_close_commit_and_reuse(struct endpoint_qemu_work *work);

bool endpoint_qemu_reject_stale_and_cleanup(struct endpoint_qemu_work *work);

bool endpoint_runtime_run_self_test(void);

#endif
